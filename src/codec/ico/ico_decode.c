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
 * ICO/CUR decode: PNG payloads via nested PNG load; DIB via gimg_bmp_load_dib
 * plus AND-mask alpha.
 */

#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/ops.h>
#include <string.h>

#include "../../container/doc_internal.h"
#include "../../core/alloc_internal.h"
#include "../../core/limits_internal.h"
#include "../bmp/bmp_internal.h"
#include "../codec_internal.h"
#include "ico_internal.h"

static uint32_t ico_u32(const unsigned char * p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
      ((uint32_t)p[3] << 24);
}

static int32_t ico_i32(const unsigned char * p) {
  uint32_t raw = ico_u32(p);
  if (raw & 0x80000000u) {
    return (int32_t)(raw - 0x100000000ull);
  }
  return (int32_t)raw;
}

/** The diagnostics a decode reports to, or NULL. */
static GIMG_Diagnostics * ico_diag(const GIMG_Decode_Options * options) {
  return options ? options->diagnostics : NULL;
}

/**
 * Hand on what a payload's own load reported, restated at @p at and as of
 * item @p index.  That load runs inside this decode, so a recovery it made is
 * this decode's: each warning goes through gimg_decode_replay(), which
 * refuses it under strict with the result its cause names; anything else (the reasons a load failed) is
 * passed on as it is.
 */
GIMG_NODISCARD static GIMG_Result ico_forward_nested_load(const GIMG_Decode_Options * options,
    GIMG_Diagnostics * nested, size_t at, uint32_t index) {
  gimg_diag_rebase(nested, 0u, at, index);
  for (size_t i = 0; i < nested->count; i++) {
    const GIMG_Diagnostic * e = &nested->items[i];
    GIMG_Result r = GIMG_OK;
    if (e->severity == GIMG_DIAG_WARNING) {
      r = gimg_decode_replay(options, e, e->item_index, e->offset);
    }
    else if (ico_diag(options)) {
      GIMG_Diagnostics one;
      gimg_diagnostics_default(&one);
      one.items = (GIMG_Diagnostic *)e;
      one.count = 1u;
      one.capacity = 1u;
      r = gimg_diag_forward(ico_diag(options), &one);
    }
    if (r != GIMG_OK) {
      return r;
    }
  }
  return GIMG_OK;
}

/**
 * A PNG payload.  Its load and its decode both report to the caller's
 * diagnostics - what a nested load recovers from is part of this decode - and
 * everything they append is restated at @p at, the payload's offset in the
 * icon, and as of item @p index.
 */
GIMG_NODISCARD static GIMG_Result ico_decode_png(const unsigned char * bytes, size_t size,
    size_t at, uint32_t index, const GIMG_Load_Options * loaded_with,
    const GIMG_Decode_Options * options, GIMG_Raster ** out_raster) {
  GIMG_Codec * png = gimg_codec_by_name("png");
  if (!png || !png->load_cb || !png->decode_cb) {
    return GIMG_ERR_UNSUPPORTED;
  }
  // The stream and the nested load's list are the PNG codec's, as everything
  // that load takes is; they were on the default allocator, past every sweep
  // that refuses an allocation to see what the decoder does.
  GIMG_Stream * stream = NULL;
  GIMG_Result r = gimg_stream_create_memory_with_allocator(
      png->allocator, bytes, size, &stream);
  if (r != GIMG_OK) {
    return r;
  }
  // Nested load must see the same pixel ceiling as the outer decode: a PNG
  // payload can name any canvas in a few header bytes.
  // The icon's load options, its strictness aside: a decode's strict is the
  // decode's, applied to what is replayed.
  GIMG_Load_Options load_opts = *loaded_with;
  load_opts.strict = 0;
  load_opts.limits = options ? options->limits : NULL;
  GIMG_Diagnostics * diag = ico_diag(options);
  GIMG_Diagnostics nested;
  gimg_diagnostics_default(&nested);
  nested.allocator = png->allocator;
  GIMG_Doc * doc = NULL;
  r = png->load_cb(png, stream, &load_opts, &nested, &doc);
  gimg_stream_destroy(stream);
  GIMG_Result fr = ico_forward_nested_load(options, &nested, at, index);
  gimg_diagnostics_destroy(&nested);
  if (r == GIMG_OK && fr != GIMG_OK) {
    r = fr;
  }
  if (r != GIMG_OK || !doc || gimg_doc_item_count(doc) == 0) {
    if (doc) {
      gimg_doc_destroy(doc);
    }
    return r != GIMG_OK ? r : GIMG_ERR_CORRUPT;
  }
  const size_t mark = diag ? diag->count : 0u;
  // An APNG in an icon is the picture a reader without APNG shows.
  r = png->decode_cb(
      png, gimg_doc_item(doc, gimg_doc_static_item(doc)), options, out_raster);
  // The codec's decode does not turn the picture; gimg_item_decode() does,
  // from the item's own metadata, and an icon's item has none.
  if (r == GIMG_OK &&
      loaded_with->ico_png_orientation == GIMG_ICO_PNG_ORIENTATION_APPLY) {
    GIMG_Meta_Common * meta = gimg_doc_meta_common(doc);
    const GIMG_Orientation orient = meta ? gimg_meta_common_orientation(meta)
                                         : GIMG_ORIENTATION_UNKNOWN;
    if (orient != GIMG_ORIENTATION_UNKNOWN &&
        orient != GIMG_ORIENTATION_NORMAL) {
      r = gimg_ops_apply_orientation(*out_raster, orient);
    }
  }
  gimg_doc_destroy(doc);
  gimg_diag_rebase(diag, mark, at, index);
  if (r != GIMG_OK && *out_raster) {
    gimg_raster_destroy(*out_raster);
    *out_raster = NULL;
  }
  return r;
}

/** An icc_resolver that answers with what the caller's gave at load. */
static GIMG_Result ico_replay_profile(void * user, const char * path,
    const void ** out_profile, size_t * out_size) {
  (void)path;
  const gimg_ico_entry_t * entry = (const gimg_ico_entry_t *)user;
  *out_profile = entry->linked_icc;
  *out_size = entry->linked_icc_size;
  return GIMG_OK;
}

/**
 * Whether a DIB payload is one this codec loads, and the height of its XOR
 * bitmap.
 */
GIMG_NODISCARD static GIMG_Result ico_dib_height(const gimg_ico_entry_t * entry,
    const unsigned char * bytes, size_t size, uint32_t * out_height) {
  if (size < 40u) {
    return GIMG_ERR_CORRUPT;
  }
  uint32_t header_size = ico_u32(bytes);
  if (header_size < 40u || header_size > size) {
    return GIMG_ERR_CORRUPT;
  }
  int32_t bi_height = ico_i32(bytes + 8);
  // Unsigned abs: signed negation of INT_MIN is undefined.
  uint32_t abs_height = bi_height < 0 ? (0u - (uint32_t)bi_height)
                                       : (uint32_t)bi_height;
  // ICO DIB height is XOR + AND; real height is half (when even and > 0).
  uint32_t real_height = abs_height;
  if (abs_height >= 2u && (abs_height % 2u) == 0u) {
    real_height = abs_height / 2u;
  }
  // Prefer the directory when it names a plausible height that matches half.
  uint32_t dir_h = gimg_ico_dir_dim(entry->dir_height);
  if (dir_h != 0u && dir_h == real_height) {
    // already agreed
  }
  else if (dir_h != 0u && dir_h * 2u == abs_height) {
    real_height = dir_h;
  }
  else if (dir_h != 0u && dir_h == abs_height &&
      gimg_ico_dir_dim(entry->dir_width) == ico_u32(bytes + 4)) {
    // A writer that stored the real height instead of twice it.  The
    // directory names the same width and height, so the bitmap is the whole picture
    // and halving it would drop the lower half without a word.
    real_height = abs_height;
  }

  uint32_t compression = ico_u32(bytes + 16);
  // BI_RLE8=1, BI_RLE4=2 — refused for icon payloads.
  if (compression == 1u || compression == 2u) {
    return GIMG_ERR_UNSUPPORTED;
  }
  // BI_JPEG and BI_PNG (4, 5) wrap another codec's stream; an icon entry that
  // is one is refused here, before that codec runs on the payload.
  if (compression == 4u || compression == 5u) {
    return GIMG_ERR_UNSUPPORTED;
  }
  // Compression 3/4 mean BI_BITFIELDS / BI_JPEG on a Windows header, but
  // Huffman 1D / RLE24 on an OS/2 BITMAPCOREHEADER2. Icons never carry the
  // OS/2 spellings; refuse them before BMP expands a Huffman stream into an
  // attacker-sized buffer. Windows sizes are the ones bmp_header_size_windows
  // accepts (40/52/56/108/124); anything else with 3 or 4 is OS/2.
  if ((compression == 3u || compression == 4u) &&
      header_size != 40u && header_size != 52u && header_size != 56u &&
      header_size != 108u && header_size != 124u) {
    return GIMG_ERR_UNSUPPORTED;
  }
  *out_height = real_height;
  return GIMG_OK;
}

/**
 * A DIB payload.  As for a PNG one, the nested BMP load and decode report to
 * the caller's diagnostics, restated at the entry's offset and as of item
 * @p index; then this reports its own recoveries with the mask.
 */
GIMG_NODISCARD static GIMG_Result ico_decode_dib(const gimg_ico_entry_t * entry,
    uint32_t index, const unsigned char * bytes, size_t size,
    GIMG_Codec * bmp_codec, const GIMG_Load_Options * loaded_with,
    const GIMG_Decode_Options * options, GIMG_Raster ** out_raster) {
  GIMG_Diagnostics * diag = ico_diag(options);
  uint32_t real_height = 0;
  const GIMG_Result lr = ico_dib_height(entry, bytes, size, &real_height);
  if (lr != GIMG_OK) {
    return lr;
  }

  // On the BMP codec's allocator, as the nested load is (see ico_decode_png).
  GIMG_Stream * stream = NULL;
  GIMG_Result r = gimg_stream_create_memory_with_allocator(
      bmp_codec->allocator, bytes, size, &stream);
  if (r != GIMG_OK) {
    return r;
  }
  // Forward decode limits into the nested DIB load so max_decoded_pixels
  // refuses a header that names a multi-gigabyte raster before any expand.
  GIMG_Load_Options load_opts = *loaded_with;
  load_opts.strict = 0;
  load_opts.limits = options ? options->limits : NULL;
  if (entry->linked_icc) {
    load_opts.icc_resolver = ico_replay_profile;
    load_opts.icc_resolver_user = (void *)entry;
  }
  GIMG_Doc * dib_doc = NULL;
  GIMG_Diagnostics nested;
  gimg_diagnostics_default(&nested);
  nested.allocator = bmp_codec->allocator;
  r = gimg_bmp_load_dib(
      bmp_codec, stream, real_height, &load_opts, &nested, &dib_doc);
  size_t after_xor = gimg_stream_tell(stream);
  {
    GIMG_Result fr = ico_forward_nested_load(
        options, &nested, (size_t)entry->offset, index);
    gimg_diagnostics_destroy(&nested);
    if (r == GIMG_OK && fr != GIMG_OK) {
      r = fr;
    }
  }
  if (r != GIMG_OK || !dib_doc) {
    gimg_stream_destroy(stream);
    if (dib_doc) {
      gimg_doc_destroy(dib_doc);
    }
    return r;
  }

  gimg_bmp_doc_state_t * bmp_state =
      (gimg_bmp_doc_state_t *)dib_doc->codec_private;
  if (bmp_state &&
      (gimg_bmp_is_rle(bmp_state->header.compression) ||
          bmp_state->header.compression == GIMG_BMP_COMP_HUFFMAN1D ||
          gimg_bmp_is_embedded(bmp_state->header.compression))) {
    gimg_doc_destroy(dib_doc);
    gimg_stream_destroy(stream);
    return GIMG_ERR_UNSUPPORTED;
  }
  uint16_t bit_count = bmp_state ? bmp_state->header.bit_count : 0u;
  int top_down = bmp_state && bmp_state->header.top_down;
  // Whether the XOR bitmap carries an alpha channel: a 32-bpp BI_RGB entry
  // keeps it in the fourth byte (which the BMP codec ignores), and a
  // BI_BITFIELDS or V4/V5 entry says where in its alpha mask.
  int xor_alpha = bmp_state && bit_count == 32u &&
      (bmp_state->header.compression == GIMG_BMP_COMP_RGB ||
          bmp_state->header.alpha.mask != 0u);
  int raw_alpha = bmp_state && bit_count == 32u &&
      bmp_state->header.compression == GIMG_BMP_COMP_RGB;

  GIMG_Raster * raster = NULL;
  const size_t mark = diag ? diag->count : 0u;
  r = bmp_codec->decode_cb
      ? bmp_codec->decode_cb(bmp_codec, gimg_doc_item(dib_doc, 0), options,
            &raster)
      : GIMG_ERR_UNSUPPORTED;
  gimg_doc_destroy(dib_doc);
  dib_doc = NULL;
  bmp_state = NULL;
  gimg_diag_rebase(diag, mark, (size_t)entry->offset, index);
  if (r != GIMG_OK || !raster) {
    gimg_stream_destroy(stream);
    return r != GIMG_OK ? r : GIMG_ERR_CORRUPT;
  }

  // AND mask follows the XOR bitmap in the entry.
  size_t mask_avail = after_xor < size ? size - after_xor : 0u;

  // A 32-bpp ICO DIB stores alpha in the fourth byte even under BI_RGB, which
  // the BMP codec ignores by default (every desktop BMP reader does). Restore
  // those bytes so the identically-zero alpha fallback in §5.3 can see them.
  if (raw_alpha && raster) {
    uint32_t w = gimg_raster_width(raster);
    uint32_t h = gimg_raster_height(raster);
    size_t xor_stride = ((size_t)w * 4u + 3u) & ~(size_t)3u;
    size_t xor_bytes = xor_stride * (size_t)h;
    // XOR starts after the DIB header and any palette; after_xor is past it.
    if (after_xor >= xor_bytes) {
      const unsigned char * xor_base = bytes + (after_xor - xor_bytes);
      uint8_t * dest = (uint8_t *)gimg_raster_pixels(raster);
      size_t dest_stride = gimg_raster_stride_bytes(raster);
      for (uint32_t y = 0; y < h; y++) {
        // XOR is bottom-up unless the DIB is top-down; raster is top-down.
        const unsigned char * srow = xor_base +
            (size_t)(top_down ? y : (h - 1u - y)) * xor_stride;
        uint8_t * drow = dest + (size_t)y * dest_stride;
        for (uint32_t x = 0; x < w; x++) {
          drow[x * 4u + 3u] = srow[x * 4u + 3u];
        }
      }
    }
  }

  // Where the AND mask is, or would be, in the icon.
  const size_t mask_at = (size_t)entry->offset + after_xor;
  if (xor_alpha || mask_avail > 0u) {
    // No alpha channel: the AND mask is the transparency (absent means
    // opaque).  With one: the mask is used only when the alpha channel is
    // identically zero (§5.3), and then only if it is complete.
    int force = !xor_alpha;
    int made_opaque = 0;
    r = gimg_ico_apply_and_mask(raster,
        mask_avail > 0u ? bytes + after_xor : NULL, mask_avail, force,
        top_down, &made_opaque);
    if (r == GIMG_OK && made_opaque) {
      r = gimg_decode_recovered(options, "ico", index, GIMG_DIAG_NO_INDEX,
          mask_at, 0u,
          "a 32-bit entry's alpha is all zero and its AND mask is missing or "
          "short; the icon was made opaque");
    }
    if (r != GIMG_OK) {
      gimg_raster_destroy(raster);
      gimg_stream_destroy(stream);
      return r;
    }
  }
  else {
    // No alpha channel and no AND mask at all, which every DIB entry is
    // meant to carry: nothing says which pixels are transparent, so the
    // icon is opaque.
    r = gimg_decode_recovered(options, "ico", index, GIMG_DIAG_NO_INDEX,
        mask_at, 0u,
        "the entry has no AND mask; the icon was made opaque");
    if (r != GIMG_OK) {
      gimg_raster_destroy(raster);
      gimg_stream_destroy(stream);
      return r;
    }
  }
  gimg_stream_destroy(stream);
  *out_raster = raster;
  return GIMG_OK;
}

/** The caller's resolver, and a copy of its answer for later decodes. */
typedef struct {
  const GIMG_Load_Options * caller;
  const GIMG_Allocator * allocator;
  gimg_ico_entry_t * entry;
  bool out_of_memory;
} ico_resolution_t;

static GIMG_Result ico_keep_profile(void * user, const char * path,
    const void ** out_profile, size_t * out_size) {
  ico_resolution_t * res = (ico_resolution_t *)user;
  const GIMG_Result r = res->caller->icc_resolver(
      res->caller->icc_resolver_user, path, out_profile, out_size);
  // A profile past the metadata cap is refused by the load that asked, and
  // is not worth keeping.
  if (r == GIMG_OK && *out_profile && *out_size &&
      !res->entry->linked_icc &&
      gimg_metadata_verdict(res->caller->limits, *out_size) ==
          GIMG_METADATA_KEEP) {
    res->entry->linked_icc =
        (unsigned char *)gimg_malloc(res->allocator, *out_size);
    if (!res->entry->linked_icc) {
      res->out_of_memory = true;
      return GIMG_ERR_OOM;
    }
    memcpy(res->entry->linked_icc, *out_profile, *out_size);
    res->entry->linked_icc_size = *out_size;
  }
  return r;
}

GIMG_NODISCARD GIMG_Result gimg_ico_probe_payload(gimg_ico_doc_state_t * state,
    size_t index, const GIMG_Load_Options * options,
    GIMG_Diagnostics * diagnostics) {
  gimg_ico_entry_t * entry = &state->entries[index];
  const unsigned char * bytes = state->file_bytes + entry->offset;
  const bool png = entry->kind == GIMG_ICO_PAYLOAD_KIND_PNG;
  GIMG_Codec * codec = gimg_codec_by_name(png ? "png" : "bmp");
  uint32_t height = 0;
  if (!codec || !codec->load_cb ||
      (png ? !options->strict
           : ico_dib_height(entry, bytes, entry->size, &height) != GIMG_OK)) {
    return GIMG_OK; // Nothing to ask, or nothing that could answer.
  }
  GIMG_Stream * stream = NULL;
  GIMG_Result r = gimg_stream_create_memory_with_allocator(
      codec->allocator, bytes, entry->size, &stream);
  if (r != GIMG_OK) {
    return r;
  }
  ico_resolution_t res = {options, state->allocator, entry, false};
  GIMG_Load_Options o = *options;
  o.strict = 0;
  o.jpeg_tables = NULL;
  if (options->icc_resolver) {
    o.icc_resolver = ico_keep_profile;
    o.icc_resolver_user = &res;
  }
  GIMG_Diagnostics nested;
  gimg_diagnostics_default(&nested);
  nested.allocator = codec->allocator;
  GIMG_Doc * doc = NULL;
  r = png ? codec->load_cb(codec, stream, &o, &nested, &doc)
          : gimg_bmp_load_dib(codec, stream, height, &o, &nested, &doc);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(stream);
  if (res.out_of_memory || r == GIMG_ERR_OOM) {
    r = GIMG_ERR_OOM;
  }
  else {
    r = GIMG_OK;
    if (options->strict && diagnostics) {
      gimg_diag_rebase(&nested, 0u, (size_t)entry->offset, (uint32_t)index);
      for (size_t i = 0; i < nested.count && r == GIMG_OK; i++) {
        if (nested.items[i].severity == GIMG_DIAG_WARNING) {
          GIMG_Diagnostics one = nested;
          one.items = &nested.items[i];
          one.count = 1u;
          one.capacity = 1u;
          r = gimg_diag_forward(diagnostics, &one);
        }
      }
    }
  }
  gimg_diagnostics_destroy(&nested);
  return r;
}

GIMG_NODISCARD GIMG_Result gimg_ico_decode(GIMG_Codec * codec, const GIMG_Item * item,
    const GIMG_Decode_Options * options, GIMG_Raster ** out_raster) {
  if (!codec || !item || !out_raster || !item->doc) {
    return GIMG_ERR_INTERNAL;
  }
  *out_raster = NULL;

  GIMG_Doc * doc = item->doc;
  if (doc->loaded_by_codec != codec || !doc->codec_private) {
    return GIMG_ERR_INTERNAL;
  }
  gimg_ico_doc_state_t * state = (gimg_ico_doc_state_t *)doc->codec_private;
  size_t index = item->index;
  if (index >= state->entry_count) {
    return GIMG_ERR_INTERNAL;
  }
  const gimg_ico_entry_t * entry = &state->entries[index];
  if ((size_t)entry->offset + (size_t)entry->size > state->file_size) {
    return GIMG_ERR_CORRUPT;
  }
  const unsigned char * payload = state->file_bytes + entry->offset;

  if (entry->kind == GIMG_ICO_PAYLOAD_KIND_PNG) {
    return ico_decode_png(payload, entry->size, (size_t)entry->offset,
        (uint32_t)index, &state->load, options, out_raster);
  }

  GIMG_Codec * bmp = gimg_codec_by_name("bmp");
  if (!bmp) {
    return GIMG_ERR_UNSUPPORTED;
  }
  // A directory that disagrees with the payload is reported at load; the
  // payload is the picture, so a decode has nothing to recover from there.
  return ico_decode_dib(entry, (uint32_t)index, payload, entry->size, bmp,
      &state->load, options, out_raster);
}
