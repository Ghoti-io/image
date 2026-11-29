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
#include "../codec_internal.h"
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

GIMG_Result gimg_gif_expand_lzw(const gimg_gif_frame_t * frame,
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

  gcomp_options_t * opts = NULL;
  if (gcomp_options_create(&opts) != GCOMP_OK) {
    return GIMG_ERR_OOM;
  }
  if (gcomp_options_set_string(opts, "lzw.format", "gif") != GCOMP_OK ||
      gcomp_options_set_uint64(
          opts, "lzw.lit_width", frame->lzw_min_code_size) != GCOMP_OK) {
    gcomp_options_destroy(opts);
    return GIMG_ERR_INTERNAL;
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
    return GIMG_ERR_LIMIT;
  }
  unsigned char * raw = (unsigned char *)gimg_malloc(alloc, capacity);
  if (!raw) {
    gcomp_options_destroy(opts);
    return GIMG_ERR_OOM;
  }

  size_t written = 0;
  gcomp_status_t gs = gcomp_decode_buffer(gcomp_registry_default(), "lzw",
      opts, frame->lzw, frame->lzw_size, raw, capacity, &written);
  gcomp_options_destroy(opts);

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

/** Clear a frame's rectangle back to transparent (the disposal case). */
static void gif_clear_rect(const gimg_gif_doc_state_t * state,
    const gimg_gif_frame_t * frame, uint8_t * canvas, size_t stride,
    uint8_t background) {
  if (background == GIMG_GIF_BACKGROUND_PAINT) {
    gimg_gif_paint_background(state, canvas, stride, frame->left, frame->top,
        frame->width, frame->height);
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
 * then to be ignored, so there is no colour to paint and the rectangle keeps
 * whatever the transparent path put there.
 */
void gimg_gif_paint_background(const gimg_gif_doc_state_t * state,
    uint8_t * canvas, size_t stride, uint32_t left, uint32_t top,
    uint32_t width, uint32_t height) {
  if (!state->has_global_palette ||
      state->background_index >= state->global_palette_count) {
    return;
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

/**
 * Record the canvas the frame after `index` starts from.
 *
 * The raster handed back to the caller holds the canvas *before* disposal,
 * because that is the picture the frame describes; the next frame starts from
 * the canvas *after* it.  The two differ, so the snapshot is a copy that gets
 * disposed of rather than the raster itself.
 *
 * Failing to take the snapshot is not a decode failure - the answer is
 * already computed and correct, and all that is lost is the head start for
 * the next frame.
 */
static void gif_cache_store(gimg_gif_doc_state_t * state,
    const GIMG_Allocator * alloc, size_t index, const uint8_t * canvas,
    size_t stride, size_t canvas_bytes, const uint8_t * saved,
    uint8_t background, const GIMG_Diagnostics * recovered) {
  // Asked first, because the answer is usually no and the work below is a
  // canvas-sized copy.  A walk in reverse replaces nothing at all, and paying
  // that copy for every frame of it would be most of an animation's worth of
  // memory moved for nothing.  The check is made again below, under the same
  // lock as the write, so this one racing is only ever wasted work.
  //
  // A canvas cached under the other `gif_background` setting counts as stale
  // rather than as "further along": it holds different pixels everywhere no
  // frame has drawn, so it can neither be used nor be worth keeping in
  // preference to this one.
  GCU_MUTEX_LOCK(state->cache_lock);
  // Frame 0 is always worth taking: it is where a looping player starts over,
  // and a cache left at the end of the last pass made every frame of the next
  // one replay all those before it - N^2/2 expansions a loop, for ever.
  const bool worth_taking = !state->cache_canvas ||
      state->cache_background != background || state->cache_next <= index ||
      index == 0u;
  GCU_MUTEX_UNLOCK(state->cache_lock);
  if (!worth_taking) {
    return;
  }

  uint8_t * snapshot = (uint8_t *)gimg_malloc(alloc, canvas_bytes);
  if (!snapshot) {
    return;
  }
  memcpy(snapshot, canvas, canvas_bytes);
  gif_dispose(state, &state->frames[index], snapshot, stride, saved,
      canvas_bytes, background);
  // A canvas is only as good as the account of how it was drawn: without its
  // recoveries a decode from it would report less than one from nothing.
  gimg_recovery_log_t log = {NULL, 0};
  if (gimg_recovery_log_set(&log, alloc, recovered, 0u) != GIMG_OK) {
    gimg_free(alloc, snapshot);
    return;
  }

  GCU_MUTEX_LOCK(state->cache_lock);
  // A cache already further along is left where it is.  Two threads walking
  // the same document in opposite directions would otherwise take turns
  // dragging the cache backwards, and neither would ever get a head start.
  // This is the test that counts: another thread may have moved the cache on
  // since the one above.
  if (!state->cache_canvas || state->cache_background != background ||
      state->cache_next <= index || index == 0u) {
    gimg_free(alloc, state->cache_canvas);
    gimg_recovery_log_free(&state->cache_log, alloc);
    state->cache_canvas = snapshot;
    state->cache_log = log;
    state->cache_stride = stride;
    state->cache_bytes = canvas_bytes;
    state->cache_next = index + 1u;
    state->cache_background = background;
    snapshot = NULL;
    log.items = NULL;
    log.count = 0;
  }
  GCU_MUTEX_UNLOCK(state->cache_lock);
  gimg_free(alloc, snapshot);
  gimg_recovery_log_free(&log, alloc);
}

/**
 * Forget the cached canvas, so the next decode starts from an empty screen.
 *
 * The cache only ever moves forward (see gif_cache_store), which is what stops
 * two walks in opposite directions from dragging it back and forth.  The cost
 * is that a *second* forward walk over the same document finds the cache
 * parked at the end, where it helps nothing, and replays every frame from the
 * beginning - turning a linear walk quadratic.
 *
 * The GIF writer makes exactly that second walk: it reads every frame once to
 * see whether they share a palette, then again to encode them.  Without this,
 * re-encoding a 358-frame animation took 110 seconds instead of 4.3.  Rather
 * than weaken the forward-only rule, which earns its keep everywhere else, the
 * one caller that knowingly starts over says so.
 */
void gimg_gif_cache_reset(gimg_gif_doc_state_t * state) {
  if (!state || !state->cache_lock_ready) {
    return;
  }
  GCU_MUTEX_LOCK(state->cache_lock);
  uint8_t * stale = state->cache_canvas;
  gimg_recovery_log_t stale_log = state->cache_log;
  state->cache_canvas = NULL;
  state->cache_log.items = NULL;
  state->cache_log.count = 0;
  state->cache_next = 0u;
  state->cache_bytes = 0u;
  state->cache_stride = 0u;
  GCU_MUTEX_UNLOCK(state->cache_lock);
  gimg_free(state->allocator, stale);
  gimg_recovery_log_free(&stale_log, state->allocator);
}

GIMG_Result gimg_gif_decode(GIMG_Codec * codec, const GIMG_Item * item,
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
  GIMG_Raster * raster = NULL;
  GIMG_Result r = gimg_raster_create_with_allocator(alloc, state->canvas_width,
      state->canvas_height, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, NULL, 0,
      &raster);
  if (r != GIMG_OK) {
    return r;
  }

  uint8_t * canvas = (uint8_t *)gimg_raster_pixels(raster);
  size_t stride = gimg_raster_stride_bytes(raster);
  size_t canvas_bytes = 0;
  if (!gcu_safe_mul_size(stride, (size_t)state->canvas_height,
          &canvas_bytes)) {
    gimg_raster_destroy(raster);
    return GIMG_ERR_LIMIT;
  }

  // The cache is the one mutable thing in the document state, and decode is
  // handed the document as const.  `codec_private` is a plain `void *`, so
  // reading it back gives a pointer that was never const to begin with - the
  // const is on the caller's view of the document, not on the state - and the
  // mutex is what makes writing through it safe.  A single-image GIF is left
  // out: there is no second frame to give a head start to, so the cache would
  // be a canvas-sized allocation that nothing ever reads.
  gimg_gif_doc_state_t * cache_state =
      (state->frame_count > 1u && state->cache_lock_ready)
      ? (gimg_gif_doc_state_t *)doc->codec_private
      : NULL;

  // Recoveries are gathered here whatever the caller asked for: those made
  // drawing the frames go into the cache with the canvas, and the caller's
  // list receives the lot at the end.
  GIMG_Diagnostics local;
  memset(&local, 0, sizeof(local));
  gimg_diagnostics_init(&local, alloc);
  GIMG_Decode_Options lopt;
  if (options) {
    lopt = *options;
  }
  else {
    memset(&lopt, 0, sizeof(lopt));
  }
  lopt.diagnostics = &local;

  // The background is painted from the screen's own index, so a decode that
  // asks for it is told, every time, when that index names no colour.  Not
  // kept in the cache log: it is about this decode's setting, not a frame.
  if (background == GIMG_GIF_BACKGROUND_PAINT &&
      state->has_global_palette &&
      state->background_index >= state->global_palette_count) {
    r = gimg_decode_recovered(&lopt, "gif", GIMG_DIAG_NO_INDEX,
        GIMG_DIAG_NO_INDEX, GIMG_GIF_HEADER_LEN + 5u, 0u,
        "the background colour index is past the global colour table; no "
        "background was painted");
  }

  size_t start = 0;
  bool seeded = false;
  if (r == GIMG_OK && cache_state) {
    GCU_MUTEX_LOCK(cache_state->cache_lock);
    if (cache_state->cache_canvas && cache_state->cache_next <= index &&
        cache_state->cache_background == background &&
        cache_state->cache_stride == stride &&
        cache_state->cache_bytes == canvas_bytes) {
      memcpy(canvas, cache_state->cache_canvas, canvas_bytes);
      start = cache_state->cache_next;
      seeded = true;
      r = gimg_recovery_log_replay(
          &lopt, &cache_state->cache_log, GIMG_DIAG_NO_INDEX);
    }
    GCU_MUTEX_UNLOCK(cache_state->cache_lock);
  }

  if (r == GIMG_OK && !seeded) {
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
      gimg_gif_paint_background(state, canvas, stride, 0u, 0u,
          state->canvas_width, state->canvas_height);
    }
  }

  uint8_t * saved = NULL;
  unsigned char * indices = NULL;

  for (size_t i = start; r == GIMG_OK && i <= index; i++) {
    const gimg_gif_frame_t * frame = &state->frames[i];
    size_t pixels = (size_t)frame->width * (size_t)frame->height;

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
      r = gimg_decode_recovered(&lopt, "gif", (uint32_t)i, GIMG_DIAG_NO_INDEX,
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
    // the picture being returned, because the cache records the canvas after
    // that disposal.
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
      r = gimg_decode_recovered(&lopt, "gif", (uint32_t)i, GIMG_DIAG_NO_INDEX,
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

  if (r == GIMG_OK && cache_state) {
    // The background report is the first entry when there is one, and is
    // not the canvas's: it is left out of what the cache keeps.
    GIMG_Diagnostics frames_only = local;
    if (background == GIMG_GIF_BACKGROUND_PAINT &&
        state->has_global_palette &&
        state->background_index >= state->global_palette_count &&
        local.count > 0u) {
      frames_only.items = local.items + 1;
      frames_only.count = local.count - 1u;
    }
    gif_cache_store(cache_state, alloc, index, canvas, stride, canvas_bytes,
        saved, background, &frames_only);
  }

  gimg_free(alloc, indices);
  gimg_free(alloc, saved);

  // The caller's list gets what this decode gathered, refusal included; a
  // list that cannot take it fails the decode, as anywhere else.
  if (options && options->diagnostics &&
      gimg_diag_forward(options->diagnostics, &local) != GIMG_OK &&
      r == GIMG_OK) {
    r = GIMG_ERR_OOM;
  }
  gimg_diagnostics_destroy(&local);

  if (r != GIMG_OK) {
    gimg_raster_destroy(raster);
    return r;
  }

  *out_raster = raster;
  return GIMG_OK;
}
