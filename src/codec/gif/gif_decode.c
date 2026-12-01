/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Image.
 *
 * Ghoti.io Image is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io Image is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 *
 * GIF decode: expand one frame's LZW codes to palette indices, then composite
 * that frame and every frame before it onto the logical screen.
 *
 * A GIF frame is not a picture on its own.  It is a patch at some position on
 * a canvas, and what the viewer sees depends on the frames that came before
 * and on how each of those was disposed of afterwards (89a 23).  Decoding
 * item N therefore replays items 0 through N rather than reading N alone -
 * the same arrangement the APNG path uses, for the same reason.
 *
 * See documentation/formats/gif.md.
 */

#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <string.h>

#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/options.h>
#include <ghoti.io/compress/registry.h>

#include "../../container/doc_internal.h"
#include "../../core/alloc_internal.h"
#include "../../core/safe_math_internal.h"
#include "../../raster/raster_internal.h"
#include "../codec_internal.h"
#include "../shared/gcomp_alloc_internal.h"
#include "gif_internal.h"

// ---------------------------------------------------------------------------
// LZW
// ---------------------------------------------------------------------------

/**
 * The four interlace passes: the first row each one starts at, and the gap
 * between its rows (89a 20).
 */
static const struct {
  uint16_t start;
  uint16_t step;
} gif_interlace_passes[4] = {{0u, 8u}, {4u, 8u}, {2u, 4u}, {1u, 2u}};

GIMG_NODISCARD GIMG_Result gimg_gif_expand_lzw(const gimg_gif_frame_t * frame,
    const GIMG_Allocator * alloc, unsigned char * out, size_t out_size,
    bool * out_damaged_tail) {
  if (out_damaged_tail) {
    *out_damaged_tail = false;
  }
  if (!frame || !out) {
    return GIMG_ERR_INTERNAL;
  }
  size_t pixels = 0;
  if (!gcu_safe_mul_size((size_t)frame->width, (size_t)frame->height,
          &pixels) ||
      pixels != out_size) {
    return GIMG_ERR_INTERNAL;
  }
  if (!frame->lzw || frame->lzw_size == 0u) {
    return GIMG_ERR_CORRUPT;
  }

  // The decoder's own blocks come from this decode's allocator, like the
  // frame's (gcomp_alloc_internal.h).
  gimg_gcomp_t lzw;
  GIMG_Result r = gimg_gcomp_open(&lzw, alloc, "lzw");
  if (r != GIMG_OK) {
    return r;
  }
  gcomp_options_t * opts = NULL;
  r = gimg_gcomp_options(&lzw, &opts);
  if (r != GIMG_OK) {
    gimg_gcomp_close(&lzw);
    return r;
  }
  // Setting a value copies it into the options, which can be refused too.
  gcomp_status_t set = gcomp_options_set_string(opts, "lzw.format", "gif");
  if (set == GCOMP_OK) {
    set = gcomp_options_set_uint64(
        opts, "lzw.lit_width", frame->lzw_min_code_size);
  }
  if (set != GCOMP_OK) {
    gcomp_options_destroy(opts);
    gimg_gcomp_close(&lzw);
    return set == GCOMP_ERR_MEMORY ? GIMG_ERR_OOM : GIMG_ERR_INTERNAL;
  }

  // The scratch buffer is one byte longer than the pixels asked for, for two
  // separate reasons.  A GIF may carry more codes than the image has pixels,
  // and the extra byte is what makes that visible as a length rather than
  // being silently truncated to a correct-looking count.  It is also what the
  // LZW method needs: handed a buffer of exactly the output size it returns
  // GCOMP_ERR_LIMIT even though the data fits, which zlib, deflate, rle and
  // zstd in the same library do not do.
  size_t capacity = 0;
  if (!gcu_safe_add_size(pixels, 1u, &capacity)) {
    gcomp_options_destroy(opts);
    gimg_gcomp_close(&lzw);
    return GIMG_ERR_LIMIT;
  }
  unsigned char * raw = (unsigned char *)gimg_malloc(alloc, capacity);
  if (!raw) {
    gcomp_options_destroy(opts);
    gimg_gcomp_close(&lzw);
    return GIMG_ERR_OOM;
  }

  size_t written = 0;
  gcomp_status_t gs = gcomp_decode_buffer(lzw.registry, "lzw", opts,
      frame->lzw, frame->lzw_size, raw, capacity, &written);
  gcomp_options_destroy(opts);
  gimg_gcomp_close(&lzw);

  // A decoder that could not have the memory it needed says nothing about
  // the file, however much it had written: GIMG_ERR_OOM, which is also what
  // lets an animation's decode give its checkpoints back and try again
  // (gimg_anim_pass_retry()).  It used to come out as GIMG_ERR_CORRUPT.
  if (gs == GCOMP_ERR_MEMORY) {
    gimg_free(alloc, raw);
    return GIMG_ERR_OOM;
  }
  // A stream that runs out early is corrupt.  One that carries more than the
  // image needs is not: writers pad, and every decoder stops at the pixel
  // count the descriptor gave.  Only a shortfall is refused.
  if (gs != GCOMP_OK && written < pixels) {
    gimg_free(alloc, raw);
    return GIMG_ERR_CORRUPT;
  }
  if (written < pixels) {
    gimg_free(alloc, raw);
    return GIMG_ERR_CORRUPT;
  }
  // Filled, and then the stream went wrong: an invalid code, or the data
  // ending with no end code.  The pixels are all here and are used; that the
  // rest of the stream was ignored is the recovery.  A stream that simply
  // carries more codes than the image has pixels fills the spare byte and
  // stops with GCOMP_ERR_LIMIT, which is padding and not damage.
  if (gs == GCOMP_ERR_CORRUPT && out_damaged_tail) {
    *out_damaged_tail = true;
  }

  if (!frame->interlaced) {
    memcpy(out, raw, pixels);
    gimg_free(alloc, raw);
    return GIMG_OK;
  }

  // Interlaced rows arrive in pass order; they are put where they belong here
  // so that nothing downstream has to know the frame was interlaced at all.
  size_t src_row = 0;
  for (size_t pass = 0; pass < 4u; pass++) {
    for (uint32_t y = gif_interlace_passes[pass].start; y < frame->height;
         y += gif_interlace_passes[pass].step) {
      memcpy(out + (size_t)y * frame->width,
          raw + src_row * frame->width, frame->width);
      src_row++;
    }
  }
  gimg_free(alloc, raw);
  return GIMG_OK;
}

// ---------------------------------------------------------------------------
// Compositing
// ---------------------------------------------------------------------------

/** Paint one frame's pixels onto the canvas, honouring its transparency.
 * @return true when an index named no entry of the frame's colour table, so
 *   that the pixel was left showing what was under it. */
static bool gif_paint(const gimg_gif_doc_state_t * state,
    const gimg_gif_frame_t * frame, const unsigned char * indices,
    uint8_t * canvas, size_t stride) {
  bool missing = false;
  for (uint32_t y = 0; y < frame->height; y++) {
    uint32_t cy = (uint32_t)frame->top + y;
    if (cy >= state->canvas_height) {
      break;
    }
    uint8_t * row = canvas + (size_t)cy * stride;
    for (uint32_t x = 0; x < frame->width; x++) {
      uint32_t cx = (uint32_t)frame->left + x;
      if (cx >= state->canvas_width) {
        break;
      }
      uint8_t index = indices[(size_t)y * frame->width + x];
      if (frame->has_transparency && index == frame->transparent_index) {
        // Transparent means "leave what is already here", which is what the
        // canvas already holds - so the pixel is skipped, not written clear.
        continue;
      }
      uint8_t * px = row + (size_t)cx * 4u;
      if (index >= frame->palette_count) {
        // The code stream can name an index the colour table does not have:
        // the code width is set independently of the table size, so a 4-entry
        // table and an 8-bit code size can produce 255.  There is no colour to
        // draw, so nothing is drawn.  Refusing the file instead would reject
        // images every other decoder displays.  The caller reports it.
        missing = true;
        continue;
      }
      px[0] = frame->palette[index].r;
      px[1] = frame->palette[index].g;
      px[2] = frame->palette[index].b;
      px[3] = 0xFFu;
    }
  }
  return missing;
}

/** Restore a frame's rectangle to the background (disposal 2): the colour
 * the Background Color Index names when painting it and there is one, and
 * transparent otherwise - with no colour to paint, painting has no effect and
 * the rectangle is cleared exactly as it is when not painting. */
static void gif_clear_rect(const gimg_gif_doc_state_t * state,
    const gimg_gif_frame_t * frame, uint8_t * canvas, size_t stride,
    uint8_t background) {
  if (background == GIMG_GIF_BACKGROUND_PAINT &&
      gimg_gif_paint_background(state, canvas, stride, frame->left, frame->top,
          frame->width, frame->height)) {
    return;
  }
  for (uint32_t y = 0; y < frame->height; y++) {
    uint32_t cy = (uint32_t)frame->top + y;
    if (cy >= state->canvas_height) {
      break;
    }
    uint8_t * row = canvas + (size_t)cy * stride;
    for (uint32_t x = 0; x < frame->width; x++) {
      uint32_t cx = (uint32_t)frame->left + x;
      if (cx >= state->canvas_width) {
        break;
      }
      memset(row + (size_t)cx * 4u, 0, 4u);
    }
  }
}

/**
 * Fill a rectangle with the colour the Background Color Index names (89a 18).
 *
 * A file with no Global Color Table is left alone: 89a 18 says the index is
 * then to be ignored, so there is no colour to paint, and the same holds for
 * an index past the table. Returns whether it painted; a caller that needed
 * the rectangle cleared clears it to transparent when it did not.
 */
bool gimg_gif_paint_background(const gimg_gif_doc_state_t * state,
    uint8_t * canvas, size_t stride, uint32_t left, uint32_t top,
    uint32_t width, uint32_t height) {
  if (!state->has_global_palette ||
      state->background_index >= state->global_palette_count) {
    return false;
  }
  const gimg_gif_rgb_t bg = state->global_palette[state->background_index];
  for (uint32_t y = 0; y < height; y++) {
    const uint32_t cy = top + y;
    if (cy >= state->canvas_height) {
      break;
    }
    uint8_t * row = canvas + (size_t)cy * stride;
    for (uint32_t x = 0; x < width; x++) {
      const uint32_t cx = left + x;
      if (cx >= state->canvas_width) {
        break;
      }
      uint8_t * px = row + (size_t)cx * 4u;
      px[0] = bg.r;
      px[1] = bg.g;
      px[2] = bg.b;
      px[3] = 255u;
    }
  }
  return true;
}

/**
 * Apply a frame's disposal, which is what turns the canvas the frame was
 * drawn on into the canvas the next frame starts from (89a 23).
 *
 * `saved` is the canvas as it stood before this frame was painted, and is
 * only consulted for GIMG_GIF_DISPOSAL_PREVIOUS.
 */
static void gif_dispose(const gimg_gif_doc_state_t * state,
    const gimg_gif_frame_t * frame, uint8_t * canvas, size_t stride,
    const uint8_t * saved, size_t canvas_bytes, uint8_t background) {
  if (frame->disposal == GIMG_GIF_DISPOSAL_BACKGROUND) {
    gif_clear_rect(state, frame, canvas, stride, background);
  }
  else if (frame->disposal == GIMG_GIF_DISPOSAL_PREVIOUS && saved) {
    memcpy(canvas, saved, canvas_bytes);
  }
}

/** What the head is made from: the canvas the frame was returned on, with
 * that frame's disposal applied to the copy. */
typedef struct {
  const gimg_gif_doc_state_t * state;
  const gimg_gif_frame_t * frame;
  size_t stride;
  const uint8_t * saved;
  size_t canvas_bytes;
  uint8_t background;
} gif_head_ctx_t;

/**
 * The raster handed back to the caller holds the canvas *before* disposal,
 * because that is the picture the frame describes; the next frame starts from
 * the canvas *after* it.  The two differ, so the head is a copy that gets
 * disposed of rather than the raster itself.
 */
static void gif_dispose_copy(void * ctx, unsigned char * copy) {
  const gif_head_ctx_t * c = (const gif_head_ctx_t *)ctx;
  gif_dispose(c->state, c->frame, copy, c->stride, c->saved, c->canvas_bytes,
      c->background);
}

/**
 * Forget the head of the cache, so the next decode does not start from it.
 *
 * The head only ever moves forward (frame 0 aside), which is what stops two
 * walks in opposite directions from dragging it back and forth.  The GIF
 * writer reads every frame once to see whether they share a palette, then
 * again to encode them, and says so rather than relying on the frame-0 rule.
 * Without the head start the second walk was quadratic: re-encoding a
 * 358-frame animation took 110 seconds instead of 4.3.  The checkpoints are
 * kept; they are as good for the second walk as for the first.
 */
void gimg_gif_cache_reset(gimg_gif_doc_state_t * state) {
  if (state) {
    gimg_anim_cache_forget_head(&state->cache);
  }
}

/**
 * Draw frames up to @p index on @p raster's canvas: from the latest canvas
 * the cache holds at or below it, or from an empty screen.  Takes the
 * checkpoints it draws through when @p pass may.  @p lopt collects the
 * recoveries.  On GIMG_OK, @p *out_saved is the canvas as it stood before
 * the last frame was painted, when that frame disposes to it (NULL
 * otherwise), which the head needs; the caller frees it.
 */
GIMG_NODISCARD static GIMG_Result gif_draw(const gimg_gif_doc_state_t * state,
    gimg_anim_pass_t * pass, const GIMG_Allocator * alloc, size_t index,
    uint8_t background, GIMG_Raster * raster,
    const GIMG_Decode_Options * lopt, uint8_t ** out_saved) {
  *out_saved = NULL;
  uint8_t * canvas = (uint8_t *)gimg_raster_pixels(raster);
  const size_t stride = gimg_raster_stride_bytes(raster);
  const size_t canvas_bytes = stride * (size_t)state->canvas_height;

  // The background is painted from the screen's own index, so a decode that
  // asks for it is told, every time, when that index names no colour.  It is
  // about this decode's setting, not a frame, so it carries no frame's index
  // and the cache's log passes over it.
  GIMG_Result r = GIMG_OK;
  if (background == GIMG_GIF_BACKGROUND_PAINT &&
      state->has_global_palette &&
      state->background_index >= state->global_palette_count) {
    r = gimg_decode_recovered(lopt, "gif", GIMG_DIAG_NO_INDEX,
        GIMG_DIAG_NO_INDEX, GIMG_GIF_HEADER_LEN + 5u, 0u,
        "the background colour index is past the global colour table; no "
        "background was painted");
  }
  if (r != GIMG_OK) {
    return r;
  }

  const gimg_anim_view_t view = {canvas, canvas_bytes, stride, NULL,
      background, NULL, NULL};
  size_t start = 0;
  int flag = 0;
  void * no_seq = NULL;
  r = gimg_anim_cache_resume(
      pass, index, &view, lopt, &start, &flag, &no_seq);
  if (r != GIMG_OK) {
    return r;
  }

  if (start == 0u) {
    // The logical screen starts empty rather than filled with the background
    // colour.  89a 18 says that colour covers the pixels no image covers, and
    // this is a deliberate deviation from it, so it is worth being exact about
    // who does what: browsers start transparent, and so does ImageMagick and
    // Pillow *when the file declares a transparent index anywhere*.  For a
    // file that never mentions transparency, ImageMagick paints the declared
    // background and Pillow paints an opaque colour of its own choosing.  That
    // narrow case is the only one where this codec's answer differs from
    // theirs.
    //
    // The reason to differ there is that the two mistakes are not equal.
    // Painting it makes every such GIF opaque and a caller who wanted the
    // alpha cannot get it back.  Not painting it loses nothing: the colour is
    // reported by gimg_doc_background_color(), resolved against the Global
    // Color Table, and compositing over it is one line in the caller.  The
    // recoverable direction is the one to take.
    for (uint32_t y = 0; y < state->canvas_height; y++) {
      memset(canvas + (size_t)y * stride, 0, (size_t)state->canvas_width * 4u);
    }
    if (background == GIMG_GIF_BACKGROUND_PAINT) {
      // Nothing to paint leaves the screen as cleared just above.
      (void)gimg_gif_paint_background(state, canvas, stride, 0u, 0u,
          state->canvas_width, state->canvas_height);
    }
  }

  uint8_t * saved = NULL;
  unsigned char * indices = NULL;

  for (size_t i = start; r == GIMG_OK && i <= index; i++) {
    const gimg_gif_frame_t * frame = &state->frames[i];
    size_t pixels = (size_t)frame->width * (size_t)frame->height;

    // The canvas here is the input to frame i: frame i - 1 was drawn and
    // disposed of.  At a checkpoint's frame it is worth keeping, for a later
    // decode that wants a frame at or after this one and not the head.
    if (i > start && gimg_anim_cache_wants(pass, i, &view, canvas_bytes)) {
      gimg_anim_cache_checkpoint(pass, i, 0, &view, false, NULL);
    }

    unsigned char * grown =
        (unsigned char *)gimg_realloc(alloc, indices, pixels);
    if (!grown) {
      r = GIMG_ERR_OOM;
      break;
    }
    indices = grown;

    bool damaged_tail = false;
    r = gimg_gif_expand_lzw(frame, alloc, indices, pixels, &damaged_tail);
    if (r == GIMG_OK && damaged_tail) {
      r = gimg_decode_recovered(lopt, "gif", (uint32_t)i, GIMG_DIAG_NO_INDEX,
          frame->offset, GIMG_GIF_BLOCK_IMAGE,
          "the image's LZW data goes wrong after the last pixel (an invalid "
          "code, or no end code); the rest of it was ignored");
    }
    if (r != GIMG_OK) {
      break;
    }

    // Only a frame that says it is to be replaced by what was under it needs
    // keeping, so the copy is made here rather than for every frame.  The
    // last frame is copied too, even though its disposal does not apply to
    // the picture being returned, because the head is the canvas after that
    // disposal.
    if (frame->disposal == GIMG_GIF_DISPOSAL_PREVIOUS) {
      if (!saved) {
        saved = (uint8_t *)gimg_malloc(alloc, canvas_bytes);
        if (!saved) {
          r = GIMG_ERR_OOM;
          break;
        }
      }
      memcpy(saved, canvas, canvas_bytes);
    }

    if (gif_paint(state, frame, indices, canvas, stride)) {
      r = gimg_decode_recovered(lopt, "gif", (uint32_t)i, GIMG_DIAG_NO_INDEX,
          frame->offset, GIMG_GIF_BLOCK_IMAGE,
          frame->palette_count == 0u
              ? "the image has no colour table, local or global; none of its "
                "pixels were drawn"
              : "a pixel names an index past the image's colour table; such "
                "pixels were not drawn");
      if (r != GIMG_OK) {
        break;
      }
    }

    if (i < index) {
      gif_dispose(
          state, frame, canvas, stride, saved, canvas_bytes, background);
    }
  }

  gimg_free(alloc, indices);
  if (r != GIMG_OK) {
    gimg_free(alloc, saved);
    return r;
  }
  *out_saved = saved;
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_gif_decode(GIMG_Codec * codec, const GIMG_Item * item,
    const GIMG_Decode_Options * options, GIMG_Raster ** out_raster) {
  if (!codec || !item || !out_raster) {
    return GIMG_ERR_INTERNAL;
  }
  *out_raster = NULL;

  const GIMG_Doc * doc = item->doc;
  if (!doc || !doc->codec_private) {
    return GIMG_ERR_INTERNAL;
  }
  const gimg_gif_doc_state_t * state =
      (const gimg_gif_doc_state_t *)doc->codec_private;
  size_t index = (size_t)item->index;
  if (index >= state->frame_count) {
    return GIMG_ERR_INTERNAL;
  }

  const GIMG_Limits * limits = options ? options->limits : NULL;
  const uint8_t background = (options &&
      options->gif_background == GIMG_GIF_BACKGROUND_PAINT)
      ? (uint8_t)GIMG_GIF_BACKGROUND_PAINT
      : (uint8_t)GIMG_GIF_BACKGROUND_TRANSPARENT;
  size_t canvas_pixels = 0;
  if (!gcu_safe_mul_size((size_t)state->canvas_width,
          (size_t)state->canvas_height, &canvas_pixels)) {
    return GIMG_ERR_LIMIT;
  }
  if (limits && limits->max_decoded_pixels &&
      canvas_pixels > limits->max_decoded_pixels) {
    return GIMG_ERR_LIMIT;
  }

  const GIMG_Allocator * alloc = gimg_alloc_or_default(codec->allocator);

  // The cache is the one mutable thing in the document state, and decode is
  // handed the document as const.  `codec_private` is a plain `void *`, so
  // reading it back gives a pointer that was never const to begin with - the
  // const is on the caller's view of the document, not on the state - and the
  // cache's mutex is what makes writing through it safe.  A single-image GIF
  // uses none: there is no second frame to give a head start to (the cache
  // was planned for one frame and the pass comes back without it).
  gimg_gif_doc_state_t * cache_state =
      (gimg_gif_doc_state_t *)doc->codec_private;
  gimg_anim_pass_t pass;
  gimg_anim_pass_begin(&pass, &cache_state->cache, options);

  // Recoveries are gathered here whatever the caller asked for: those made
  // drawing the frames go into the cache's log, and the caller's list
  // receives the lot at the end.
  GIMG_Diagnostics local;
  GIMG_Raster * raster = NULL;
  uint8_t * saved = NULL;
  GIMG_Result r;
  for (;;) {
    gimg_diagnostics_default(&local);
    local.allocator = alloc;
    GIMG_Decode_Options lopt;
    if (options) {
      lopt = *options;
    }
    else {
      gimg_decode_options_default(&lopt);
    }
    lopt.diagnostics = &local;

    r = gimg_raster_create_with_allocator(alloc, state->canvas_width,
        state->canvas_height, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, NULL, 0,
        &raster);
    if (r == GIMG_OK) {
      size_t canvas_bytes = 0;
      if (!gcu_safe_mul_size(gimg_raster_stride_bytes(raster),
              (size_t)state->canvas_height, &canvas_bytes)) {
        r = GIMG_ERR_LIMIT;
      }
      else {
        r = gif_draw(state, &pass, alloc, index, background, raster, &lopt,
            &saved);
      }
    }
    if (r == GIMG_OK || !gimg_anim_pass_retry(&pass, r)) {
      break;
    }
    // The checkpoints this attempt took may be what it ran out of memory
    // for; they are gone now, and the decode is made again without them.
    gimg_raster_destroy(raster);
    raster = NULL;
    gimg_diagnostics_destroy(&local);
  }

  // The caller's list gets what this decode gathered, refusal included; a
  // list that cannot take it fails the decode, as anywhere else.
  if (options && options->diagnostics &&
      gimg_anim_pass_forward(&pass, options->diagnostics, &local) !=
          GIMG_OK &&
      r == GIMG_OK) {
    r = GIMG_ERR_OOM;
  }

  // Last, once nothing can fail: the log and the head.
  if (r == GIMG_OK) {
    const size_t stride = gimg_raster_stride_bytes(raster);
    const size_t canvas_bytes = stride * (size_t)state->canvas_height;
    gif_head_ctx_t hc = {state, &state->frames[index], stride, saved,
        canvas_bytes, background};
    const gimg_anim_view_t view = {(unsigned char *)gimg_raster_pixels(raster),
        canvas_bytes, stride, NULL, background, NULL, NULL};
    gimg_anim_cache_finish(&pass, index, 0, &view, false, gif_dispose_copy,
        &hc, NULL, &local);
  }
  gimg_free(alloc, saved);
  gimg_diagnostics_destroy(&local);

  if (r == GIMG_OK && state->icc) {
    // The file's ICC profile describes every frame (ICC.1:2010 Annex B.5).
    GCOL_Color_Info info;
    gcol_color_info_default(&info);
    info.icc_bytes = state->icc;
    info.icc_size = state->icc_size;
    r = gimg_raster_set_color_info_own(raster, &info);
  }
  if (r != GIMG_OK) {
    gimg_raster_destroy(raster);
    return r;
  }

  *out_raster = raster;
  return GIMG_OK;
}
