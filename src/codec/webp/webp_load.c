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
 * WebP Phase A load: RIFF walk, VP8X canvas, ICCP/EXIF/XMP carriage.
 * Phase B: decode simple VP8L and VP8X+VP8L (alpha inside VP8L).
 * Phase C/D: VP8 lossy (+ optional ALPH plane).
 * Phase E: ANIM/ANMF items and composited frame decode.
 */

#include <ghoti.io/color/color.h>
#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/raster.h>
#include <string.h>

#include "../../container/doc_internal.h"
#include "../../core/alloc_internal.h"
#include "../../core/color_desc_internal.h"
#include "../../core/diagnostics_internal.h"
#include "../../core/limits_internal.h"
#include "../../meta/exif_internal.h"
#include "../../raster/raster_internal.h"
#include "../codec_internal.h"
#include "webp_internal.h"
#include "../../core/result_internal.h"

static void webp_load_diag(GIMG_Diagnostics * d, size_t offset,
    GIMG_Diag_Severity severity, const char * action) {
  if (!d) {
    return;
  }
  gimg_diag_add(d, "webp", GIMG_DIAG_NO_INDEX, GIMG_DIAG_NO_INDEX, offset, 0u, severity, action);
}

/** A load-time recovery, located: what the load adjusted or set aside and
 * went on without.  @p fourcc is the chunk's type as the file spells it. */
static void webp_load_warn_as(GIMG_Diagnostics * d, uint32_t item,
    size_t offset, uint32_t fourcc, GIMG_Diag_Cause cause, const char * what) {
  if (!d) {
    return;
  }
  // The chunk id as PNG states its chunk types: the four letters read as a
  // big-endian number, so 'ANMF' is 0x414E4D46.
  const uint32_t id = ((fourcc & 0xFFu) << 24) | ((fourcc & 0xFF00u) << 8) |
      ((fourcc >> 8) & 0xFF00u) | (fourcc >> 24);
  gimg_diag_recovery(d, "webp", item, GIMG_DIAG_NO_INDEX, offset, id, cause,
      what);
}

/** webp_load_warn_as() for damage: a chunk the container specification does
 * not allow where it is, or bytes that are no chunk. */
static void webp_load_warn(GIMG_Diagnostics * d, uint32_t item, size_t offset,
    uint32_t fourcc, const char * what) {
  webp_load_warn_as(d, item, offset, fourcc, GIMG_DIAG_CAUSE_DAMAGE, what);
}

static uint32_t webp_u32(const unsigned char * p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
      ((uint32_t)p[3] << 24);
}

static uint32_t webp_u24(const unsigned char * p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
}

GIMG_NODISCARD static GIMG_Result webp_push_chunk(gimg_webp_doc_state_t * st, uint32_t fourcc,
    size_t header_offset, uint32_t size, const GIMG_Limits * limits,
    GIMG_Diagnostics * diagnostics) {
  // A RIFF file is nothing but length-prefixed chunks, which is the one
  // structure max_chunk_size was written for, and this codec did not read it
  // until 2026-10-02: a one-byte cap refused a PNG, a JPEG and a GIF and let
  // every WebP fixture through.  The check lives here rather than in either
  // walk because both walks push through this function - the top-level RIFF
  // loop and the nested one inside an ANMF payload - and a cap enforced in
  // only one of them is a cap an animation steps around.  The bound is the
  // declared payload length, which is what png_chunk.c and the JPEG segment
  // reader compare against as well.
  if (limits && limits->max_chunk_size != 0u &&
      (size_t)size > limits->max_chunk_size) {
    webp_load_diag(diagnostics, header_offset, GIMG_DIAG_ERROR,
        "chunk exceeds max_chunk_size");
    return GIMG_ERR_LIMIT;
  }
  if (st->chunk_count >= GIMG_WEBP_MAX_CHUNKS) {
    webp_load_diag(diagnostics, header_offset, GIMG_DIAG_ERROR,
        "too many chunks");
    return GIMG_ERR_LIMIT;
  }
  st->chunks[st->chunk_count].fourcc = fourcc;
  st->chunks[st->chunk_count].offset = header_offset;
  st->chunks[st->chunk_count].payload_size = size;
  st->chunks[st->chunk_count].size = size + 8u + (size & 1u);
  st->chunk_count++;
  return GIMG_OK;
}

/**
 * An ALPH chunk beside a VP8L bitstream, in a still image or in a frame.
 *
 * RFC 9649 section 2.7.1.2: "A frame containing a 'VP8L' Chunk SHOULD NOT
 * contain this chunk", because "the transparency information is already part
 * of the 'VP8L' Chunk". SHOULD NOT, so a file that has one where an ALPH may
 * stand - after VP8X, before the bitstream - is a valid file, and its ALPH
 * says nothing the VP8L does not: it is ignored, and nothing is reported,
 * because nothing was left out and nothing is damaged. Measured as black
 * boxes (2026-11-30): dwebp 1.5.0 and image-rs's image-webp read such a still
 * image exactly as they read it without the ALPH, and webpmux takes such a
 * frame out without it; libwebp's demuxer, behind Pillow and webpinfo,
 * refuses both, and image-rs refuses the frame, which are no other reading.
 * (Until 2026-11-30 it was reported as damage, and a strict load refused
 * it.)
 *
 * Where an ALPH may not stand it is still ignored, and is damage: in a file
 * without VP8X (the simple format has no ALPH; dwebp and image-rs refuse
 * such a file) or after the bitstream (out of the order section 2.7
 * requires).
 */
static const char webp_msg_alph_misplaced[] =
    "an ALPH chunk beside a VP8L bitstream, where the container does not "
    "allow one (without VP8X, or after the bitstream), was ignored; VP8L "
    "carries its own alpha";

/**
 * An ALPH chunk after a VP8 (lossy) bitstream, in a still image or a frame.
 *
 * RFC 9649 section 2.7 gives the chunks of the extended format in an order
 * that MUST be kept, ALPH before the bitstream it is the alpha of, and the
 * simple format has no ALPH at all; one after the bitstream is damage. The
 * references, run as black boxes (2026-11-30), read it two ways and refuse
 * it a third:
 *   - dwebp 1.5.0 ignores it: the still image decodes opaque, as without it;
 *   - image-rs's image-webp applies it to a still image whose VP8X declares
 *     alpha, and ignores it in a frame, in the simple format and under a
 *     VP8X without the alpha flag;
 *   - libwebp's demuxer (Pillow, webpinfo, webpmux) refuses the still image
 *     with VP8X and the frame, and ignores it in the simple format.
 * Every reference that reads such a file ignores the ALPH except image-rs's
 * still image with VP8X alpha, so ignoring it is the default, and
 * GIMG_Load_Options.webp_late_alph = GIMG_WEBP_LATE_ALPH_APPLY gives
 * image-rs's reading there. Either way it is reported as damage, and a
 * strict load refuses it. (Until 2026-11-30 it was applied everywhere,
 * without a report.)
 */
static const char webp_msg_alph_after_vp8[] =
    "an ALPH chunk after the VP8 bitstream, out of the order RFC 9649 "
    "section 2.7 requires, was ignored";
static const char webp_msg_alph_after_vp8_applied[] =
    "an ALPH chunk after the VP8 bitstream, out of the order RFC 9649 "
    "section 2.7 requires, was applied (GIMG_WEBP_LATE_ALPH_APPLY)";

/**
 * An ALPH chunk before the VP8 (lossy) bitstream of a file without VP8X.
 *
 * RFC 9649 section 2.5: the simple (lossy) format is the RIFF header and one
 * 'VP8 ' chunk, and ALPH belongs to the extended format (section 2.7), whose
 * VP8X says the file has alpha. So an ALPH in a file without VP8X is damage,
 * wherever it stands. Every reference refuses such a file (measured as black
 * boxes, 2026-11-30): dwebp 1.5.0, libwebp's demuxer behind Pillow 11.1, and
 * image-rs's image-webp. A refusal is no other reading, so there is no flag:
 * it is ignored, as an ALPH after the bitstream is by default, the picture
 * decodes opaque from the VP8 alone, and it is reported as damage, which a
 * strict load refuses. (Until 2026-11-30 it was applied without a report.)
 */
static const char webp_msg_alph_simple[] =
    "an ALPH chunk in a file without VP8X (the simple format, which has no "
    "ALPH) was ignored";

/**
 * List nested bitstream chunks inside an ANMF payload the way webpinfo does:
 * after the 16-byte ANMF header, optional ALPH then VP8 / VP8L.
 * When @a frame is non-NULL, also records payload spans on that frame.
 */
GIMG_NODISCARD static GIMG_Result webp_walk_anmf_payload(gimg_webp_doc_state_t * st,
    size_t anmf_payload_off, uint32_t anmf_payload_size,
    gimg_webp_frame_t * frame, const GIMG_Limits * limits,
    GIMG_Diagnostics * diagnostics) {
  if (anmf_payload_size < GIMG_WEBP_ANMF_HEADER_SIZE) {
    webp_load_diag(diagnostics, anmf_payload_off, GIMG_DIAG_ERROR,
        "ANMF shorter than its header");
    return GIMG_ERR_CORRUPT;
  }
  if (frame) {
    GIMG_Result hr = gimg_webp_parse_anmf_header(
        st->file_bytes + anmf_payload_off, frame);
    if (hr != GIMG_OK) {
      webp_load_diag(diagnostics, anmf_payload_off, GIMG_DIAG_ERROR,
          "ANMF header rejected");
      return hr;
    }
  }
  size_t off = anmf_payload_off + GIMG_WEBP_ANMF_HEADER_SIZE;
  size_t end = anmf_payload_off + (size_t)anmf_payload_size;
  while (off + 8u <= end) {
    const unsigned char * p = st->file_bytes + off;
    uint32_t fourcc = webp_u32(p);
    uint32_t size = webp_u32(p + 4);
    size_t payload = off + 8u;
    if (size > end - payload) {
      webp_load_diag(diagnostics, off, GIMG_DIAG_ERROR,
          "nested chunk size past ANMF end");
      return GIMG_ERR_CORRUPT;
    }
    if (fourcc != GIMG_WEBP_ALPH && fourcc != GIMG_WEBP_VP8 &&
        fourcc != GIMG_WEBP_VP8L) {
      // Unknown nested fourcc: stop rather than invent inventory webpinfo
      // would not show as a top-level Chunk line.
      break;
    }
    GIMG_Result r =
        webp_push_chunk(st, fourcc, off, size, limits, diagnostics);
    if (r != GIMG_OK) {
      return r;
    }
    if (fourcc == GIMG_WEBP_ALPH) {
      st->has_alpha = 1;
      if (frame) {
        frame->alph_payload_off = payload;
        frame->alph_payload_size = size;
      }
    }
    else if (fourcc == GIMG_WEBP_VP8) {
      st->is_lossy = 1;
      if (frame) {
        frame->vp8_payload_off = payload;
        frame->vp8_payload_size = size;
      }
    }
    else if (fourcc == GIMG_WEBP_VP8L) {
      st->is_lossless = 1;
      if (frame) {
        frame->vp8l_payload_off = payload;
        frame->vp8l_payload_size = size;
      }
      int alpha = 0;
      uint32_t w = 0, h = 0;
      if (gimg_webp_peek_vp8l_dims(
              st->file_bytes + payload, size, &w, &h, &alpha) &&
          alpha) {
        st->has_alpha = 1;
      }
    }
    size_t step = 8u + (size_t)size + ((size & 1u) ? 1u : 0u);
    if (step > end - off) {
      break;
    }
    off += step;
  }
  if (frame && frame->alph_payload_size > 0u && frame->vp8l_payload_size > 0u) {
    // ALPH is the alpha of a VP8 bitstream; a VP8L one carries its own, and
    // the frame's ALPH is ignored (see webp_msg_alph_misplaced). Where the
    // container allows one - before the bitstream - that is the whole of
    // it; after the bitstream it is out of the order RFC 9649 section 2.7
    // requires, which is damage.
    if (frame->alph_payload_off > frame->vp8l_payload_off) {
      webp_load_warn(diagnostics, (uint32_t)st->frame_count,
          frame->alph_payload_off - 8u, GIMG_WEBP_ALPH,
          webp_msg_alph_misplaced);
    }
  }
  if (frame && frame->alph_payload_size > 0u && frame->vp8_payload_size > 0u &&
      frame->alph_payload_off > frame->vp8_payload_off) {
    // Out of order (webp_msg_alph_after_vp8): ignored, under either value of
    // webp_late_alph, since no reference applies one in a frame. Forgotten
    // here, so the frame is opaque to every later reader of it, the
    // keyframe test included, and not only to its decode.
    webp_load_warn(diagnostics, (uint32_t)st->frame_count,
        frame->alph_payload_off - 8u, GIMG_WEBP_ALPH, webp_msg_alph_after_vp8);
    frame->alph_payload_off = 0u;
    frame->alph_payload_size = 0u;
  }
  return GIMG_OK;
}

GIMG_NODISCARD static GIMG_Result webp_push_frame(gimg_webp_doc_state_t * st,
    const gimg_webp_frame_t * frame, size_t max_frames,
    GIMG_Diagnostics * diagnostics, size_t diag_off) {
  if (st->frame_count >= max_frames) {
    webp_load_diag(diagnostics, diag_off, GIMG_DIAG_ERROR,
        "ANMF count exceeds max_frame_count");
    return GIMG_ERR_LIMIT;
  }
  gimg_webp_frame_t * grown = (gimg_webp_frame_t *)gimg_realloc(st->allocator,
      st->frames, (st->frame_count + 1u) * sizeof(gimg_webp_frame_t));
  if (!grown) {
    return GIMG_ERR_OOM;
  }
  st->frames = grown;
  st->frames[st->frame_count] = *frame;
  st->frame_count++;
  return GIMG_OK;
}

/* How the animation cache keeps a VP8 sequence state. */
static void webp_seq_destroy(const GIMG_Allocator * alloc, void * seq) {
  gimg_vp8_seq_destroy(alloc, (gimg_vp8_seq *)seq);
}
GIMG_NODISCARD static GIMG_Result webp_seq_clone(
    const GIMG_Allocator * alloc, const void * seq, void ** out) {
  gimg_vp8_seq * copy = NULL;
  const GIMG_Result r =
      gimg_vp8_seq_clone(alloc, (const gimg_vp8_seq *)seq, &copy);
  *out = copy;
  return r;
}
static size_t webp_seq_bytes(const void * seq) {
  return gimg_vp8_seq_bytes((const gimg_vp8_seq *)seq);
}
static const gimg_anim_seq_ops_t webp_seq_ops = {
    webp_seq_destroy, webp_seq_clone, webp_seq_bytes};

void gimg_webp_free_doc_state(GIMG_Codec * codec, void * codec_private) {
  (void)codec;
  gimg_webp_doc_state_t * state = (gimg_webp_doc_state_t *)codec_private;
  if (!state) {
    return;
  }
  const GIMG_Allocator * alloc = state->allocator;
  gimg_free(alloc, state->chunks);
  gimg_free(alloc, state->frames);
  gimg_free(alloc, state->file_bytes);
  gimg_anim_cache_free(&state->cache);
  gimg_free(alloc, state);
}

GIMG_NODISCARD GIMG_Result gimg_webp_load(GIMG_Codec * codec, GIMG_Stream * stream,
    const GIMG_Load_Options * options, GIMG_Diagnostics * diagnostics,
    GIMG_Doc ** out_doc) {
  if (!codec || !stream || !out_doc) {
    return GIMG_ERR_INTERNAL;
  }
  *out_doc = NULL;

  const GIMG_Allocator * alloc = gimg_alloc_or_default(codec->allocator);
  const GIMG_Limits * limits = options ? options->limits : NULL;
  size_t max_frames = GIMG_WEBP_DEFAULT_MAX_FRAMES;
  if (limits && limits->max_frame_count > 0u) {
    max_frames = limits->max_frame_count;
  }
  size_t file_size = gimg_stream_size(stream);
  if (file_size == GIMG_STREAM_SIZE_UNKNOWN) {
    webp_load_diag(diagnostics, 0u, GIMG_DIAG_ERROR,
        "WebP load requires a sized stream");
    return GIMG_ERR_UNSUPPORTED;
  }
  if (file_size < GIMG_WEBP_SIGNATURE_LEN + 8u) {
    webp_load_diag(diagnostics, 0u, GIMG_DIAG_ERROR, "truncated RIFF header");
    return GIMG_ERR_CORRUPT;
  }

  unsigned char * bytes = (unsigned char *)gimg_malloc(alloc, file_size);
  if (!bytes) {
    return GIMG_ERR_OOM;
  }
  GIMG_Result r = gimg_stream_seek(stream, 0u);
  if (r == GIMG_OK) {
    size_t got = 0;
    r = gimg_stream_read(stream, bytes, file_size, &got);
    if (r == GIMG_OK && got != file_size) {
      r = GIMG_ERR_IO;
    }
  }
  if (r != GIMG_OK) {
    gimg_free(alloc, bytes);
    return r;
  }

  if (memcmp(bytes, "RIFF", 4) != 0 || memcmp(bytes + 8, "WEBP", 4) != 0) {
    gimg_free(alloc, bytes);
    webp_load_diag(diagnostics, 0u, GIMG_DIAG_ERROR, "not a WebP RIFF");
    return GIMG_ERR_CORRUPT;
  }
  uint32_t riff_size = webp_u32(bytes + 4);
  // riff_size counts bytes after the size field: form type (4) + chunks.
  // File length must be at least 8 + riff_size (RIFF + size + payload).
  if ((size_t)riff_size + 8u < 12u || (size_t)riff_size + 8u > file_size) {
    gimg_free(alloc, bytes);
    webp_load_diag(diagnostics, 4u, GIMG_DIAG_ERROR, "RIFF size past EOF");
    return GIMG_ERR_CORRUPT;
  }
  size_t riff_end = 8u + (size_t)riff_size;

  gimg_webp_doc_state_t * state =
      (gimg_webp_doc_state_t *)gimg_calloc(alloc, 1u, sizeof(*state));
  if (!state) {
    gimg_free(alloc, bytes);
    return GIMG_ERR_OOM;
  }
  state->allocator = alloc;
  // Created with the state so that the teardown has one rule.  Failing to
  // make it costs the canvas cache and nothing else.
  gimg_anim_cache_init(&state->cache, alloc, &webp_seq_ops);
  state->file_bytes = bytes;
  state->file_size = file_size;
  state->chunks = (gimg_webp_chunk_t *)gimg_calloc(
      alloc, GIMG_WEBP_MAX_CHUNKS, sizeof(gimg_webp_chunk_t));
  if (!state->chunks) {
    gimg_webp_free_doc_state(codec, state);
    return GIMG_ERR_OOM;
  }

  size_t off = 12u;
  // Top-level bitstream chunks seen so far, for the ones a still image
  // ignores: every one after the first of its kind, and an ALPH beside VP8L.
  size_t top_vp8 = 0u, top_vp8l = 0u, top_alph = 0u;
  size_t first_alph_off = 0u;
  // Whether the first ALPH stood where the container allows one beside a
  // VP8L: after VP8X and before the bitstream (webp_msg_alph_misplaced).
  int first_alph_placed = 0;
  // Whether the first ALPH came after the first VP8 (webp_msg_alph_after_vp8).
  int first_alph_late = 0;
  int pad_missing = 0;
  while (off + 8u <= riff_end) {
    const unsigned char * p = bytes + off;
    uint32_t fourcc = webp_u32(p);
    uint32_t size = webp_u32(p + 4);
    size_t payload = off + 8u;
    if (size > riff_end - payload) {
      webp_load_diag(diagnostics, off, GIMG_DIAG_ERROR,
          "chunk size past RIFF end");
      gimg_webp_free_doc_state(codec, state);
      return GIMG_ERR_CORRUPT;
    }
    r = webp_push_chunk(state, fourcc, off, size, limits, diagnostics);
    if (r != GIMG_OK) {
      gimg_webp_free_doc_state(codec, state);
      return r;
    }

    if (fourcc == GIMG_WEBP_VP8X) {
      if (size < 10u) {
        webp_load_diag(diagnostics, payload, GIMG_DIAG_ERROR,
            "VP8X shorter than 10 bytes");
        gimg_webp_free_doc_state(codec, state);
        return GIMG_ERR_CORRUPT;
      }
      state->has_vp8x = 1;
      state->vp8x_flags = bytes[payload];
      state->canvas_width = webp_u24(bytes + payload + 4) + 1u;
      state->canvas_height = webp_u24(bytes + payload + 7) + 1u;
      if (state->vp8x_flags & GIMG_WEBP_VP8X_ALPHA) {
        state->has_alpha = 1;
      }
      if (state->vp8x_flags & GIMG_WEBP_VP8X_ANIMATION) {
        state->is_animation = 1;
      }
    }
    else if (fourcc == GIMG_WEBP_VP8) {
      state->is_lossy = 1;
      if (top_vp8++ > 0u) {
        webp_load_warn(diagnostics, 0u, off, fourcc,
            "a second VP8 chunk was ignored; only the first is decoded");
      }
      if (!state->has_vp8x) {
        uint32_t w = 0, h = 0;
        if (gimg_webp_peek_vp8_dims(bytes + payload, size, &w, &h)) {
          state->canvas_width = w;
          state->canvas_height = h;
        }
      }
    }
    else if (fourcc == GIMG_WEBP_VP8L) {
      state->is_lossless = 1;
      if (top_vp8l++ > 0u) {
        webp_load_warn(diagnostics, 0u, off, fourcc,
            "a second VP8L chunk was ignored; only the first is decoded");
      }
      int alpha = 0;
      uint32_t w = 0, h = 0;
      if (gimg_webp_peek_vp8l_dims(bytes + payload, size, &w, &h, &alpha)) {
        if (!state->has_vp8x) {
          state->canvas_width = w;
          state->canvas_height = h;
        }
        if (alpha) {
          state->has_alpha = 1;
        }
      }
    }
    else if (fourcc == GIMG_WEBP_ALPH) {
      state->has_alpha = 1;
      if (top_alph++ > 0u) {
        webp_load_warn(diagnostics, 0u, off, fourcc,
            "a second ALPH chunk was ignored; only the first is used");
      }
      else {
        first_alph_off = off;
        first_alph_placed = state->has_vp8x && top_vp8l == 0u;
        first_alph_late = top_vp8 > 0u;
      }
    }
    else if (fourcc == GIMG_WEBP_ANIM) {
      state->is_animation = 1;
      if (size < 6u) {
        webp_load_diag(diagnostics, payload, GIMG_DIAG_ERROR,
            "ANIM shorter than 6 bytes");
        gimg_webp_free_doc_state(codec, state);
        return GIMG_ERR_CORRUPT;
      }
      // ANIM stores bgcolor as BGRA; the document background is RGBA.
      state->bgcolor_rgba[0] = bytes[payload + 2];
      state->bgcolor_rgba[1] = bytes[payload + 1];
      state->bgcolor_rgba[2] = bytes[payload + 0];
      state->bgcolor_rgba[3] = bytes[payload + 3];
      state->loop_count = (uint16_t)(bytes[payload + 4] |
          ((uint16_t)bytes[payload + 5] << 8));
      state->has_anim_chunk = 1;
    }
    else if (fourcc == GIMG_WEBP_ANMF) {
      state->is_animation = 1;
      gimg_webp_frame_t frame;
      memset(&frame, 0, sizeof(frame));
      r = webp_walk_anmf_payload(
          state, payload, size, &frame, limits, diagnostics);
      frame.anmf_offset = off;
      if (r != GIMG_OK) {
        gimg_webp_free_doc_state(codec, state);
        return r;
      }
      if ((uint64_t)frame.x + frame.width > state->canvas_width ||
          (uint64_t)frame.y + frame.height > state->canvas_height) {
        // Canvas may not be known yet if VP8X was missing; reject only when
        // we have dimensions.
        if (state->canvas_width > 0u && state->canvas_height > 0u) {
          webp_load_diag(diagnostics, payload, GIMG_DIAG_ERROR,
              "ANMF rectangle outside canvas");
          gimg_webp_free_doc_state(codec, state);
          return GIMG_ERR_CORRUPT;
        }
      }
      r = webp_push_frame(state, &frame, max_frames, diagnostics, payload);
      if (r != GIMG_OK) {
        gimg_webp_free_doc_state(codec, state);
        return r;
      }
    }
    else if (fourcc == GIMG_WEBP_ICCP || fourcc == GIMG_WEBP_EXIF ||
             fourcc == GIMG_WEBP_XMP) {
      // The one cap every other codec in this library reads, and the one this
      // codec did not until 2026-10-02. ICCP, EXIF and XMP are the chunks
      // max_metadata_size is for, and before this they were bounded only by
      // the length of the file.
      //
      // Dropped rather than refused when merely implausible, which is what
      // PNG, JPEG, BMP, GIF and TIFF all do and for the same reason: an
      // oversized profile or Exif block says nothing about whether the
      // picture decodes. A cap the caller set is different - they asked to be
      // told, so that is GIMG_ERR_LIMIT.
      const gimg_metadata_verdict_t v =
          gimg_metadata_verdict(limits, (size_t)size);
      if (v == GIMG_METADATA_REFUSED) {
        webp_load_diag(diagnostics, payload, GIMG_DIAG_ERROR,
            "metadata chunk exceeds max_metadata_size");
        gimg_webp_free_doc_state(codec, state);
        return GIMG_ERR_LIMIT;
      }
      if (v == GIMG_METADATA_KEEP) {
        if (fourcc == GIMG_WEBP_ICCP) {
          state->iccp = bytes + payload;
          state->iccp_size = size;
          state->iccp_offset = payload;
        }
        else if (fourcc == GIMG_WEBP_EXIF) {
          state->exif = bytes + payload;
          state->exif_size = size;
        }
        else {
          state->xmp = bytes + payload;
          state->xmp_size = size;
        }
      }
      else {
        // The default of max_metadata_size, which the caller did not set.
        gimg_diag_recovery(diagnostics, "webp", GIMG_DIAG_NO_INDEX,
            GIMG_DIAG_NO_INDEX, payload, 0u, GIMG_DIAG_CAUSE_LIMIT,
            "metadata chunk past the built-in guard; dropped");
      }
    }

    size_t step = 8u + (size_t)size + ((size & 1u) ? 1u : 0u);
    if (step > riff_end - off) {
      // Only the pad byte after an odd-sized last chunk is missing: the
      // chunk itself is whole, so nothing is lost.
      pad_missing = 1;
      break;
    }
    off += step;
  }
  if (!pad_missing && off < riff_end) {
    // One to seven bytes inside the RIFF payload that cannot hold even a
    // chunk header.
    webp_load_warn(diagnostics, GIMG_DIAG_NO_INDEX, off, 0u,
        "bytes at the end of the RIFF payload do not form a chunk and were "
        "ignored");
  }
  if (state->frame_count == 0u && top_alph > 0u && top_vp8l > 0u &&
      top_vp8 == 0u && !first_alph_placed) {
    // Ignored either way (the decode reads the VP8L alone); reported only
    // where the ALPH stands somewhere the container does not allow one.
    webp_load_warn(diagnostics, 0u, first_alph_off, GIMG_WEBP_ALPH,
        webp_msg_alph_misplaced);
  }
  if (state->frame_count == 0u && top_alph > 0u && !first_alph_late &&
      top_vp8 > 0u && top_vp8l == 0u && !state->has_vp8x) {
    // The decode applies no ALPH in a file without VP8X
    // (webp_msg_alph_simple).
    webp_load_warn(diagnostics, 0u, first_alph_off, GIMG_WEBP_ALPH,
        webp_msg_alph_simple);
  }
  if (state->frame_count == 0u && first_alph_late && top_vp8l == 0u) {
    // The decode reads the first ALPH only when it comes before the VP8, or
    // when this is set (webp_msg_alph_after_vp8).
    state->apply_late_alph = options &&
        options->webp_late_alph == GIMG_WEBP_LATE_ALPH_APPLY &&
        state->has_vp8x && (state->vp8x_flags & GIMG_WEBP_VP8X_ALPHA);
    webp_load_warn(diagnostics, 0u, first_alph_off, GIMG_WEBP_ALPH,
        state->apply_late_alph ? webp_msg_alph_after_vp8_applied
                               : webp_msg_alph_after_vp8);
  }

  if (state->canvas_width == 0u || state->canvas_height == 0u) {
    webp_load_diag(diagnostics, 0u, GIMG_DIAG_ERROR,
        "could not determine canvas size");
    gimg_webp_free_doc_state(codec, state);
    return GIMG_ERR_CORRUPT;
  }
  if (options && options->limits &&
      options->limits->max_decoded_pixels > 0u) {
    uint64_t pixels = (uint64_t)state->canvas_width * state->canvas_height;
    if (pixels > options->limits->max_decoded_pixels) {
      webp_load_diag(diagnostics, 0u, GIMG_DIAG_ERROR,
          "canvas exceeds max_decoded_pixels");
      gimg_webp_free_doc_state(codec, state);
      return GIMG_ERR_LIMIT;
    }
  }

  GIMG_Doc * doc = NULL;
  r = gimg_doc_create_with_allocator(alloc, &doc);
  const size_t item_count =
      (state->frame_count > 0u) ? state->frame_count : 1u;
  if (r == GIMG_OK) {
    r = gimg_doc_set_item_count(doc, item_count);
  }
  if (r != GIMG_OK) {
    if (doc) {
      gimg_doc_destroy(doc);
    }
    gimg_webp_free_doc_state(codec, state);
    return r;
  }

  GIMG_Result set = GIMG_OK;
  if (state->has_anim_chunk) {
    set = gimg_doc_set_loop_count(doc, state->loop_count);
    if (set == GIMG_OK) {
      set = gimg_doc_set_background_color(doc, state->bgcolor_rgba);
    }
  }
  for (size_t i = 0; i < state->frame_count && set == GIMG_OK; ++i) {
    const gimg_webp_frame_t * fr = &state->frames[i];
    GIMG_Item * item = gimg_doc_item(doc, i);
    if (!item) {
      gimg_doc_destroy(doc);
      gimg_webp_free_doc_state(codec, state);
      return GIMG_ERR_INTERNAL;
    }
    set = gimg_item_set_role(item,
        state->frame_count > 1u ? GIMG_ITEM_FRAME : GIMG_ITEM_IMAGE, i);
    if (set == GIMG_OK) {
      // Item delay is uint16/uint16; ANMF duration is 24-bit ms. Cap rather
      // than lose the denominator (1000) when a frame is longer than ~65s.
      const uint16_t num = (fr->duration_ms > 65535u)
          ? (uint16_t)65535u
          : (uint16_t)fr->duration_ms;
      if (fr->duration_ms > 65535u) {
        // ANMF's Frame Duration is 24 bits; an item's delay holds 16. A
        // valid duration this library cannot hold.
        webp_load_warn_as(diagnostics, (uint32_t)i, fr->anmf_offset,
            GIMG_WEBP_ANMF, GIMG_DIAG_CAUSE_UNREPRESENTABLE,
            "a frame duration over 65535 ms was clamped to 65535 ms");
      }
      set = gimg_item_set_frame_delay(item, num, 1000u);
    }
    if (set == GIMG_OK) {
      set = gimg_item_set_dispose_op(item,
          fr->dispose_background ? GIMG_DISPOSE_BACKGROUND
                                 : GIMG_DISPOSE_NONE);
    }
    if (set == GIMG_OK) {
      set = gimg_item_set_blend_op(
          item, fr->blend_source ? GIMG_BLEND_SOURCE : GIMG_BLEND_OVER);
    }
  }
  if (set != GIMG_OK) {
    gimg_doc_destroy(doc);
    gimg_webp_free_doc_state(codec, state);
    return gimg_own_call(set);
  }

  if (state->exif && state->exif_size > 0u) {
    GIMG_Meta_Raw * raw = NULL;
    r = gimg_doc_ensure_meta_raw(doc, &raw);
    if (r == GIMG_OK) {
      r = gimg_meta_raw_attach(
          raw, "webp", GIMG_WEBP_EXIF, state->exif, state->exif_size);
    }
    if (r != GIMG_OK) {
      goto meta_failed;
    }
    // Orientation: payload may start with "Exif\0\0" or be raw TIFF.
    const unsigned char * tiff = state->exif;
    size_t tiff_size = state->exif_size;
    if (tiff_size >= 6u && memcmp(tiff, "Exif\0\0", 6) == 0) {
      tiff += 6;
      tiff_size -= 6u;
    }
    GIMG_Orientation orient = GIMG_ORIENTATION_UNKNOWN;
    if (gimg_exif_parse_orientation(tiff, tiff_size, &orient) == GIMG_OK &&
        orient != GIMG_ORIENTATION_UNKNOWN) {
      GIMG_Meta_Common * common = NULL;
      r = gimg_doc_ensure_meta_common(doc, &common);
      if (r != GIMG_OK) {
        goto meta_failed;
      }
      r = gimg_own_call(gimg_meta_common_set_orientation(common, orient));
      if (r != GIMG_OK) {
        goto meta_failed;
      }
    }
  }
  if (state->xmp && state->xmp_size > 0u) {
    GIMG_Meta_Raw * raw = NULL;
    r = gimg_doc_ensure_meta_raw(doc, &raw);
    if (r == GIMG_OK) {
      r = gimg_meta_raw_attach(
          raw, "webp", GIMG_WEBP_XMP, state->xmp, state->xmp_size);
    }
    if (r != GIMG_OK) {
      goto meta_failed;
    }
  }
  if (state->iccp && state->iccp_size > 0u) {
    GIMG_Meta_Raw * raw = NULL;
    r = gimg_doc_ensure_meta_raw(doc, &raw);
    if (r == GIMG_OK) {
      r = gimg_meta_raw_attach(
          raw, "webp", GIMG_WEBP_ICCP, state->iccp, state->iccp_size);
    }
    if (r != GIMG_OK) {
      goto meta_failed;
    }
    // A profile that is not one, or one describing nothing a transform
    // could use, stays in the raw blocks and is left out of the colour
    // description every decode attaches, with a warning a strict load
    // refuses. It used to be attached, and the transform answered
    // GIMG_ERR_UNSUPPORTED for it.
    const char * why = NULL;
    r = gimg_color_profile_check(
        alloc, state->iccp, state->iccp_size, &why);
    if (r != GIMG_OK) {
      goto meta_failed;
    }
    if (why) {
      webp_load_warn_as(diagnostics, GIMG_DIAG_NO_INDEX, state->iccp_offset,
          GIMG_WEBP_ICCP, gimg_color_msg_cause(why), why);
      state->iccp_unusable = true;
    }
  }

  // The animation canvas cache's checkpoints, sized now that the frame count
  // is known.  Failing to take their table costs only the head start they
  // give.
  if (state->is_animation) {
    gimg_anim_cache_plan(&state->cache, state->frame_count);
  }

  doc->loaded_by_codec = codec;
  doc->codec_private = state;
  *out_doc = doc;
  return GIMG_OK;

meta_failed:
  // A copy of a metadata chunk was refused. The document is not returned
  // without it: one missing its Exif, XMP or profile would say the file had
  // none.
  gimg_doc_destroy(doc);
  gimg_webp_free_doc_state(codec, state);
  return r;
}

GIMG_NODISCARD GIMG_Result gimg_webp_check_bitstream_size(const unsigned char * vp8,
    size_t vp8_size, const unsigned char * vp8l, size_t vp8l_size,
    uint32_t want_w, uint32_t want_h) {
  uint32_t w = 0, h = 0;
  int alpha = 0;
  if (vp8l) {
    if (!gimg_webp_peek_vp8l_dims(vp8l, vp8l_size, &w, &h, &alpha)) {
      return GIMG_ERR_CORRUPT;
    }
  }
  else if (vp8) {
    if (!gimg_webp_peek_vp8_dims(vp8, vp8_size, &w, &h)) {
      return GIMG_OK; // not a key frame: no size of its own to compare
    }
  }
  else {
    return GIMG_OK;
  }
  return (w == want_w && h == want_h) ? GIMG_OK : GIMG_ERR_CORRUPT;
}

GIMG_NODISCARD static GIMG_Result webp_decode_picture_or_frame(GIMG_Codec * codec,
    const GIMG_Item * item, const GIMG_Decode_Options * options,
    GIMG_Raster ** out_raster);

/**
 * Put the file's ICCP profile on a raster this file produced, the way the PNG,
 * JPEG and TIFF decoders put theirs on theirs, so that a save into any format
 * that reads the profile from the raster carries it.  The chunk stays in the
 * document's raw blocks as well, which is what a WebP save reads.  The profile
 * is copied by the raster; a copy that is refused fails the decode, as it does
 * in those decoders, rather than return the picture without its profile.
 */
GIMG_NODISCARD static GIMG_Result webp_attach_profile(
    const gimg_webp_doc_state_t * st, GIMG_Raster * raster) {
  if (!raster || !st->iccp || st->iccp_size == 0u || st->iccp_unusable) {
    return GIMG_OK;
  }
  GCOL_Color_Info info;
  gcol_color_info_default(&info);
  const GCOL_Color_Info * existing = gimg_raster_color_info_const(raster);
  if (existing) {
    info = *existing;
  }
  info.icc_bytes = st->iccp;
  info.icc_size = st->iccp_size;
  return gimg_raster_set_color_info_own(raster, &info);
}

GIMG_NODISCARD GIMG_Result gimg_webp_decode(GIMG_Codec * codec, const GIMG_Item * item,
    const GIMG_Decode_Options * options, GIMG_Raster ** out_raster) {
  GIMG_Result r =
      webp_decode_picture_or_frame(codec, item, options, out_raster);
  if (r == GIMG_OK && out_raster && item && item->doc &&
      item->doc->codec_private) {
    gimg_webp_doc_state_t * st =
        (gimg_webp_doc_state_t *)item->doc->codec_private;
    const bool refused_before = gimg_budget_refused();
    r = webp_attach_profile(st, *out_raster);
    // An animation's decode has just kept canvases in its cache, inside this
    // call's cap, and the profile is copied after it.  They are optional, and
    // a copy they left no room for is made again without them, as
    // gimg_item_decode() does for an orientation: the cache must never
    // decide whether a decode succeeds.  This failed the decode with
    // GIMG_ERR_OOM while the cache kept what had crowded it out.  A failed
    // copy leaves the raster as it was.
    if (r != GIMG_OK && st->frame_count > 0u &&
        (r == GIMG_ERR_OOM || (gimg_budget_refused() && !refused_before)) &&
        gimg_anim_cache_clear(&st->cache)) {
      gimg_budget_set_refused(refused_before);
      r = webp_attach_profile(st, *out_raster);
    }
    if (r != GIMG_OK) {
      gimg_raster_destroy(*out_raster);
      *out_raster = NULL;
    }
  }
  return r;
}

GIMG_NODISCARD static GIMG_Result webp_decode_picture_or_frame(GIMG_Codec * codec,
    const GIMG_Item * item, const GIMG_Decode_Options * options,
    GIMG_Raster ** out_raster) {
  if (out_raster) {
    *out_raster = NULL;
  }
  if (!codec || !item || !out_raster || !item->doc) {
    return GIMG_ERR_INTERNAL;
  }

  GIMG_Doc * doc = item->doc;
  if (!doc->codec_private) {
    return GIMG_ERR_INTERNAL;
  }
  const gimg_webp_doc_state_t * st =
      (const gimg_webp_doc_state_t *)doc->codec_private;

  if (st->frame_count > 0u) {
    return gimg_webp_decode_animation_frame(
        st, item->index, options, out_raster);
  }

  const gimg_webp_chunk_t * vp8 = NULL;
  const gimg_webp_chunk_t * vp8l = NULL;
  const gimg_webp_chunk_t * alph = NULL;
  for (size_t i = 0; i < st->chunk_count; ++i) {
    const gimg_webp_chunk_t * c = &st->chunks[i];
    if (c->fourcc == GIMG_WEBP_ALPH && !alph) {
      // The chunks are in file order, so a VP8 already found means this ALPH
      // is after it: ignored unless the load asked otherwise
      // (webp_msg_alph_after_vp8). Any ALPH after that one is after the VP8
      // too, and is ignored the same way. Without VP8X there is no ALPH to
      // apply, before the VP8 or after it (webp_msg_alph_simple).
      if (st->has_vp8x && (!vp8 || st->apply_late_alph)) {
        alph = c;
      }
    }
    else if (c->fourcc == GIMG_WEBP_VP8 && !vp8) {
      vp8 = c;
    }
    else if (c->fourcc == GIMG_WEBP_VP8L && !vp8l) {
      vp8l = c;
    }
  }

  const unsigned char * vp8p = NULL;
  size_t vp8_size = 0;
  const unsigned char * vp8lp = NULL;
  size_t vp8l_size = 0;
  const unsigned char * alphp = NULL;
  size_t alph_size = 0;
  if (vp8) {
    const size_t payload_off = vp8->offset + 8u;
    if (payload_off + (size_t)vp8->payload_size > st->file_size) {
      return GIMG_ERR_CORRUPT;
    }
    vp8p = st->file_bytes + payload_off;
    vp8_size = vp8->payload_size;
  }
  if (vp8l) {
    const size_t payload_off = vp8l->offset + 8u;
    if (payload_off + (size_t)vp8l->payload_size > st->file_size) {
      return GIMG_ERR_CORRUPT;
    }
    vp8lp = st->file_bytes + payload_off;
    vp8l_size = vp8l->payload_size;
  }
  if (alph) {
    const size_t alph_off = alph->offset + 8u;
    if (alph_off + (size_t)alph->payload_size > st->file_size) {
      return GIMG_ERR_CORRUPT;
    }
    alphp = st->file_bytes + alph_off;
    alph_size = alph->payload_size;
  }

  // Still image: VP8L alone, or VP8 with optional ALPH. Not both bitstreams.
  if ((vp8lp != NULL) != (vp8p != NULL)) {
    const GIMG_Result sr = gimg_webp_check_bitstream_size(
        vp8p, vp8_size, vp8lp, vp8l_size, st->canvas_width, st->canvas_height);
    if (sr != GIMG_OK) {
      return sr;
    }
  }
  if (vp8lp && !vp8p) {
    return gimg_webp_decode_picture(NULL, 0u, vp8lp, vp8l_size, NULL, 0u,
        st->allocator, NULL, NULL, out_raster);
  }
  if (vp8p && !vp8lp) {
    gimg_webp_vp8_dry_t dry;
    GIMG_Result r = gimg_webp_decode_picture(vp8p, vp8_size, NULL, 0u, alphp,
        alph_size, st->allocator, NULL, &dry, out_raster);
    if (r == GIMG_OK) {
      r = gimg_webp_report_dry(options, 0u, vp8->offset + 8u, &dry);
      if (r != GIMG_OK) {
        gimg_raster_destroy(*out_raster);
        *out_raster = NULL;
      }
    }
    return r;
  }

  return GIMG_ERR_UNSUPPORTED;
}
