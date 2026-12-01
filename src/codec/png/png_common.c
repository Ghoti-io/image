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
 * PNG common: Adam7 interlace and row-bytes used by both decode and save.
 * Single place for pass table and dimensions, and for row-byte calculation
 * (all color types 0, 2, 3, 4, 6) so behavior is identical.
 *
 * References: W3C PNG DataRep §2.6 Interlaced data order (Adam7);
 * PNG §3.2 Image layout (sample depth, row bytes).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <ghoti.io/compress/adler32.h>
#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/options.h>
#include <ghoti.io/compress/stream.h>
#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/core.h>

#include "../../core/alloc_internal.h"
#include "../../core/safe_math_internal.h"
#include "../shared/inflate_internal.h"
#include "png_internal.h"

/** Max decoded text size for zTXt/iTXt (bomb protection). */
#define GIMG_PNG_TEXT_MAX_DECODED (1024u * 1024u)

//
// Adam7 interlace (W3C PNG-DataRep §2.6). Seven passes with fixed x/y offset
// and step; pass_dims computes pass width/height as ceil((image - offset) /
// step) so decode and save use identical dimensions and row-byte counts.
//
const gimg_png_adam7_pass_t gimg_png_adam7_passes[7] = {
    {0, 0, 8, 8},
    {4, 0, 8, 8},
    {0, 4, 4, 8},
    {2, 0, 4, 4},
    {0, 2, 2, 4},
    {1, 0, 2, 2},
    {0, 1, 1, 2},
};

void gimg_png_adam7_pass_dims(uint32_t image_width, uint32_t image_height,
    unsigned int pass_index, uint32_t * out_pass_width,
    uint32_t * out_pass_height) {
  const gimg_png_adam7_pass_t * p = &gimg_png_adam7_passes[pass_index];
  *out_pass_width = (image_width > p->x_offset)
      ? (uint32_t)((image_width - p->x_offset + p->x_step - 1) / p->x_step)
      : 0;
  *out_pass_height = (image_height > p->y_offset)
      ? (uint32_t)((image_height - p->y_offset + p->y_step - 1) / p->y_step)
      : 0;
}

//
// Row bytes (PNG §3.2): samples per row from color_type and width, then
// bits per sample; result is (samples * bit_depth + 7) / 8. Used by both
// decode (buffer sizing, raw layout) and save (IDAT row layout).
//
size_t gimg_png_row_bytes(
    uint8_t color_type, uint8_t bit_depth, uint32_t width) {
  size_t samples_per_row = 0;
  switch (color_type) {
  case 0:
    samples_per_row = (size_t)width;
    break;
  case 2:
    samples_per_row = (size_t)width * 3u;
    break;
  case 3:
    samples_per_row = (size_t)width;
    break;
  case 4:
    samples_per_row = (size_t)width * 2u;
    break;
  case 6:
    samples_per_row = (size_t)width * 4u;
    break;
  default:
    return 0;
  }
  return (samples_per_row * (size_t)bit_depth + 7u) / 8u;
}

size_t gimg_png_row_bytes_from_ihdr(
    const gimg_png_ihdr_t * ihdr, uint32_t width) {
  if (!ihdr) {
    return 0;
  }
  return gimg_png_row_bytes(ihdr->color_type, ihdr->bit_depth, width);
}

//
// zlib decode options: single helper so decode paths (single-frame and APNG)
// use the same limit handling (max_output_bytes from raw size). Avoids
// repeated create/set/destroy and ensures GCOMP_ERR_LIMIT is mapped
// consistently to GIMG_ERR_LIMIT.
//
GIMG_NODISCARD GIMG_Result gimg_png_zlib_options_for_decode(gimg_gcomp_t * g,
    size_t max_output_bytes, gcomp_options_t ** out_opts) {
  if (!g || !out_opts) {
    return GIMG_ERR_INTERNAL;
  }
  *out_opts = NULL;
  gcomp_options_t * opts = NULL;
  GIMG_Result r = gimg_gcomp_options(g, &opts);
  if (r != GIMG_OK) {
    return r;
  }
  // Setting a value copies it into the options, which can be refused.
  gcomp_status_t gs = gcomp_options_set_uint64(
      opts, "limits.max_output_bytes", (uint64_t)max_output_bytes);
  if (gs != GCOMP_OK) {
    gcomp_options_destroy(opts);
    return gs == GCOMP_ERR_MEMORY ? GIMG_ERR_OOM : GIMG_ERR_INTERNAL;
  }

  // Turn the expansion-ratio limit off, deliberately.
  //
  // It is a sensible default for a caller decompressing something of unknown
  // size, and the zlib method sets it to 1000 for that reason.  Here the size
  // is not unknown: max_output_bytes above is the exact number of bytes IHDR
  // says the filtered rows come to, so the output is already bounded by the
  // thing the ratio is a proxy for.
  //
  // Leaving both on would reject legitimate images.  A 4096x4096 image of one
  // colour is 67,112,960 bytes of filtered rows and 65,141 bytes of zlib -
  // 1030:1, over the default, and a flat image only gets flatter as it gets
  // bigger.  The raw deflate path this replaced had no ratio limit at all, so
  // this keeps the behaviour those files already relied on.
  gs = gcomp_options_set_uint64(opts, "limits.max_expansion_ratio", 0);
  if (gs != GCOMP_OK) {
    gcomp_options_destroy(opts);
    return gs == GCOMP_ERR_MEMORY ? GIMG_ERR_OOM : GIMG_ERR_INTERNAL;
  }

  *out_opts = opts;
  return GIMG_OK;
}

bool gimg_png_adam7_raw_size(uint32_t width, uint32_t height, uint8_t color_type,
    uint8_t bit_depth, size_t * out_size) {
  size_t total = 0;
  for (int pass = 0; pass < 7; pass++) {
    uint32_t pw = 0;
    uint32_t ph = 0;
    gimg_png_adam7_pass_dims(width, height, (unsigned int)pass, &pw, &ph);
    if (pw == 0 || ph == 0) {
      continue;
    }
    size_t row_bytes = gimg_png_row_bytes(color_type, bit_depth, pw);
    size_t pass_row_stride = 1u + row_bytes;
    size_t pass_size = 0;
    if (!gcu_safe_mul_size((size_t)ph, pass_row_stride, &pass_size) ||
        !gcu_safe_add_size(total, pass_size, &total)) {
      return false;
    }
  }
  *out_size = total;
  return true;
}

//
// zlib wrapper handling (PNG 10.3, RFC 1950).
//
// PNG stores IDAT, fdAT, zTXt, iTXt and iCCP payloads as a zlib stream: two
// header bytes, the DEFLATE data, and a four-byte Adler-32 of the
// *uncompressed* bytes.  Both of PNG's integrity checks matter - the chunk CRC
// catches damage to the stored bytes, the Adler-32 catches a stream that
// inflates without complaint but to the wrong thing - so neither the header
// nor the trailer is taken on trust here.
//
// This used to parse CMF and FLG by hand and carry its own Adler-32, because
// the compress library had raw deflate and gzip and nothing in between.  It
// has a zlib method now, so the container is its job and what is left here is
// only what PNG adds on top of RFC 1950.
//

/**
 * Whether @p zlib_data begins a zlib stream PNG accepts (10.3: method 8, no
 * preset dictionary): GIMG_OK, or GIMG_ERR_FORMAT. See gimg_png_scan_data()
 * for why this is asked before the data is handed to the decoder.
 */
GIMG_NODISCARD static GIMG_Result png_zlib_header_ok(
    const unsigned char * zlib_data, size_t zlib_size) {
  gcomp_zlib_header_info_t zinfo;
  if (gcomp_zlib_peek_header(zlib_data, zlib_size, &zinfo) != GCOMP_OK) {
    return GIMG_ERR_FORMAT;
  }
  if (zinfo.has_dictionary) {
    return GIMG_ERR_FORMAT;
  }
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_png_data_layout(const gimg_png_ihdr_t * ihdr,
    uint32_t w, uint32_t h, gimg_png_data_layout_t * out) {
  if (!ihdr || !out) {
    return GIMG_ERR_INTERNAL;
  }
  memset(out, 0, sizeof(*out));
  const bool interlaced = ihdr->interlace_method != 0;
  for (int pass = 0; pass < (interlaced ? 7 : 1); pass++) {
    uint32_t pw = w, ph = h;
    if (interlaced) {
      gimg_png_adam7_pass_dims(w, h, (unsigned int)pass, &pw, &ph);
      if (pw == 0 || ph == 0) {
        continue;
      }
    }
    const size_t row_bytes = gimg_png_row_bytes_from_ihdr(ihdr, pw);
    if (row_bytes == 0) {
      return GIMG_ERR_FORMAT;
    }
    size_t pass_size = 0;
    if (!gcu_safe_mul_size((size_t)ph, row_bytes + 1u, &pass_size) ||
        !gcu_safe_add_size(out->size, pass_size, &out->size)) {
      return GIMG_ERR_LIMIT;
    }
    out->pass[out->passes].rows = ph;
    out->pass[out->passes].stride = row_bytes + 1u;
    out->passes++;
  }
  return GIMG_OK;
}

/** Where a scan of image data has got to in its rows. */
typedef struct {
  const gimg_png_data_layout_t * layout;
  size_t produced; ///< Bytes of rows so far.
  size_t good;     ///< The end of the last whole row with a known filter.
  size_t start;    ///< Where the row being filled begins.
  unsigned int pass;
  size_t row;
  bool bad_filter; ///< A filter byte above 4; nothing past it is good.
} png_rows_t;

/** Account for @p n more bytes of rows at @p p. */
static void png_rows_take(png_rows_t * w, const unsigned char * p, size_t n) {
  const size_t from = w->produced;
  w->produced += n;
  while (!w->bad_filter && w->pass < w->layout->passes) {
    // 9.2, Table 9.1 lists filter types 0 to 4 and nothing else.
    if (w->start >= from && w->start < w->produced && p[w->start - from] > 4) {
      w->bad_filter = true;
      return;
    }
    const size_t end = w->start + w->layout->pass[w->pass].stride;
    if (end > w->produced) {
      return;
    }
    w->good = end;
    w->start = end;
    if (++w->row == w->layout->pass[w->pass].rows) {
      w->row = 0;
      w->pass++;
    }
  }
}

/** The window a scan that keeps nothing inflates through. */
#define PNG_SCAN_WINDOW 16384u

static GIMG_Result png_scan_status(gcomp_status_t s) {
  return s == GCOMP_ERR_MEMORY ? GIMG_ERR_OOM : GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_png_scan_data(const GIMG_Allocator * alloc,
    const unsigned char * zlib_data, size_t zlib_size,
    const gimg_png_data_layout_t * layout, unsigned char * raw,
    gimg_png_data_t * out) {
  if (!layout || !out) {
    return GIMG_ERR_INTERNAL;
  }
  memset(out, 0, sizeof(*out));
  out->header = GIMG_OK;
  // Two header bytes are what makes it a zlib stream.  Nothing more is asked
  // of its length: a stream that has lost its Adler-32 can still hold every row
  // in fewer than the six bytes a whole one needs.
  if (!zlib_data || zlib_size < 2u) {
    out->header = GIMG_ERR_CORRUPT;
    return GIMG_OK;
  }
  // PNG is stricter than RFC 1950: 10.3 permits only compression method 8 and
  // forbids a preset dictionary.  A file that is not a PNG zlib stream is a
  // format error; one that is, but whose bytes have been altered, is
  // corruption, and the two are told apart here.
  out->header = png_zlib_header_ok(zlib_data, zlib_size);
  if (out->header != GIMG_OK) {
    // Bytes too few to be a whole stream, and with no header either, are
    // damage rather than another format.
    if (zlib_size < GIMG_PNG_ZLIB_MIN_BYTES) {
      out->header = GIMG_ERR_CORRUPT;
    }
    return GIMG_OK;
  }

  const GIMG_Allocator * a = gimg_alloc_or_default(alloc);
  unsigned char * window = NULL;
  if (!raw) {
    window = (unsigned char *)gimg_malloc(a, PNG_SCAN_WINDOW);
    if (!window) {
      return GIMG_ERR_OOM;
    }
  }
  // The decoder's own blocks come from the caller's allocator, like the
  // rows' (gcomp_alloc_internal.h).  The DEFLATE data is inflated here and the
  // Adler-32 checked here, so that rows a stream with a wrong or missing check
  // holds can be told from rows that are not there, and from DEFLATE data that
  // is itself damaged.
  gimg_gcomp_t g;
  GIMG_Result r = gimg_gcomp_open(&g, alloc, "deflate");
  if (r != GIMG_OK) {
    gimg_free(a, window);
    return r;
  }
  gcomp_options_t * opts = NULL;
  gcomp_decoder_t * dec = NULL;
  // The rows' size bounds what is kept, and the loop stops at the first byte
  // past it; the method's limit is only kept out of the way.
  const size_t most = layout->size <= (size_t)-1 - 2u * PNG_SCAN_WINDOW
      ? layout->size + 2u * PNG_SCAN_WINDOW
      : (size_t)-1;
  r = gimg_png_zlib_options_for_decode(&g, most, &opts);
  if (r == GIMG_OK) {
    const gcomp_status_t s =
        gcomp_decoder_create(g.registry, "deflate", opts, &dec);
    r = s == GCOMP_OK && dec ? GIMG_OK
        : s == GCOMP_ERR_MEMORY ? GIMG_ERR_OOM
                                : GIMG_ERR_INTERNAL;
  }

  png_rows_t rows = {layout, 0, 0, 0, 0, 0, false};
  uint32_t adler = GCOMP_ADLER32_INIT;
  gcomp_buffer_t input = {zlib_data + 2, zlib_size - 2u, 0};
  bool ended = false;
  bool finishing = false;
  unsigned char spare[64];
  while (r == GIMG_OK && !ended && !out->surplus) {
    const size_t left = layout->size - rows.produced;
    unsigned char * to = spare;
    size_t room = sizeof spare;
    if (left != 0) {
      to = raw ? raw + rows.produced : window;
      room = raw || left < PNG_SCAN_WINDOW ? left : PNG_SCAN_WINDOW;
    }
    gcomp_buffer_t output = {to, room, 0};
    const size_t before = input.used;
    const gcomp_status_t s = finishing
        ? gcomp_decoder_finish(dec, &output)
        : gcomp_decoder_update(dec, &input, &output);
    if (left != 0 && output.used != 0) {
      adler = gcomp_adler32_update(adler, to, output.used);
      png_rows_take(&rows, to, output.used);
    }
    else if (left == 0 && output.used != 0) {
      out->surplus = true;
    }
    r = png_scan_status(s);
    if (!finishing) {
      if (s != GCOMP_OK) {
        out->broken = true; // Damaged here: what came out is what there is.
        break;
      }
      finishing = output.used == 0 && input.used == before;
    }
    else if (s == GCOMP_OK) {
      ended = true;
    }
    else if (s != GCOMP_ERR_LIMIT || output.used == 0) {
      break; // The input ran out part way through the stream.
    }
  }

  out->good = rows.good;
  if (r == GIMG_OK && rows.good == layout->size && !out->surplus &&
      !out->broken) {
    if (!ended) {
      out->unchecked = true;
    }
    else {
      // The Adler-32 follows: first what the decoder read ahead, then the
      // rest of the input.
      const uint8_t * held = NULL;
      size_t held_size = 0;
      if (gcomp_decoder_unconsumed(dec, &held, &held_size) != GCOMP_OK) {
        r = GIMG_ERR_INTERNAL;
      }
      const size_t rest = input.size - input.used;
      uint32_t stored = 0;
      for (size_t i = 0; i < 4u && i < held_size + rest; i++) {
        stored = (stored << 8) |
            (i < held_size
                    ? held[i]
                    : ((const uint8_t *)input.data)[input.used + i -
                          held_size]);
      }
      if (held_size + rest < 4u || stored != adler) {
        out->unchecked = true;
        out->wrong_check = held_size + rest >= 4u;
      }
      else if (held_size + rest > 4u) {
        out->surplus = true;
      }
    }
  }
  if (dec) {
    gcomp_decoder_destroy(dec);
  }
  if (opts) {
    gcomp_options_destroy(opts);
  }
  gimg_gcomp_close(&g);
  gimg_free(a, window);
  return r;
}

GIMG_NODISCARD GIMG_Result gimg_png_zlib_decode_grow(
    const unsigned char * zlib_data, size_t zlib_size, size_t max_out,
    const GIMG_Allocator * alloc, unsigned char ** out, size_t * out_len) {
  if (!zlib_data || !alloc || !out || !out_len) {
    return GIMG_ERR_INTERNAL;
  }
  *out = NULL;
  *out_len = 0;
  if (zlib_size < GIMG_PNG_ZLIB_MIN_BYTES) {
    return GIMG_ERR_FORMAT;
  }
  GIMG_Result r = png_zlib_header_ok(zlib_data, zlib_size);
  if (r != GIMG_OK) {
    return r;
  }
  gimg_gcomp_t g;
  r = gimg_gcomp_open(&g, alloc, "zlib");
  if (r != GIMG_OK) {
    return r;
  }
  gcomp_options_t * opts = NULL;
  r = gimg_png_zlib_options_for_decode(&g, max_out, &opts);
  if (r == GIMG_OK) {
    r = gimg_inflate_grow(
        &g, "zlib", opts, zlib_data, zlib_size, max_out, out, out_len);
    gcomp_options_destroy(opts);
  }
  gimg_gcomp_close(&g);
  return r;
}

//
// Sub-byte sample access (PNG 7.2).
//
// Depths 1, 2 and 4 pack several samples into a byte, most significant bits
// first: for depth 1 pixel 0 is bit 7, for depth 2 it is bits 7-6, for depth 4
// it is bits 7-4. A scanline is padded to a whole byte. Anything that moves
// samples between scanlines - the Adam7 reassembly on decode, the row packing
// on save - has to address them by bit, because at these depths a pixel index
// is not a byte offset.
//

uint8_t gimg_png_get_sample_bits(
    const unsigned char * row, uint32_t x, uint8_t depth) {
  unsigned int per_byte = 8u / (unsigned int)depth;
  size_t byte_index = (size_t)(x / per_byte);
  unsigned int within = (unsigned int)(x % per_byte);
  unsigned int shift = 8u - (unsigned int)depth * (within + 1u);
  return (uint8_t)((row[byte_index] >> shift) & ((1u << depth) - 1u));
}

void gimg_png_set_sample_bits(
    unsigned char * row, uint32_t x, uint8_t depth, uint8_t value) {
  unsigned int per_byte = 8u / (unsigned int)depth;
  size_t byte_index = (size_t)(x / per_byte);
  unsigned int within = (unsigned int)(x % per_byte);
  unsigned int shift = 8u - (unsigned int)depth * (within + 1u);
  unsigned int mask = ((1u << depth) - 1u) << shift;
  unsigned int bits = ((unsigned int)value << shift) & mask;
  row[byte_index] = (unsigned char)((row[byte_index] & ~mask) | bits);
}

//
// Physical pixel dimensions (PNG 11.3.4.3)
//
// pHYs states pixels per meter; the common metadata carries dots per inch,
// which is what JFIF and Exif state and so what the JPEG codec already reads
// and writes. An inch is exactly 0.0254 m, so both directions are integer
// arithmetic with explicit rounding rather than a float round trip - 5000/127
// and 127/5000. The intermediate is 64-bit because dpi * 5000 leaves the
// 32-bit range at about 859,000 dpi, which no sane file states but a hostile
// one may.
//

//
// Text chunk decode (tEXt/zTXt/iTXt) for meta_common description.
//
GIMG_NODISCARD GIMG_Result gimg_png_text_chunk_decode(gimg_png_chunk_type_t type,
    const unsigned char * payload, size_t payload_size,
    const GIMG_Allocator * alloc, size_t * out_keyword_len, char ** out_text) {
  if (!payload || payload_size == 0 || !alloc || !out_keyword_len ||
      !out_text) {
    return GIMG_ERR_INTERNAL;
  }
  *out_keyword_len = 0;
  *out_text = NULL;
  size_t kw_len = 0;
  while (kw_len < payload_size && payload[kw_len] != 0) {
    kw_len++;
  }
  if (kw_len >= payload_size) {
    return GIMG_ERR_FORMAT;
  }
  *out_keyword_len = kw_len;

  if (type == GIMG_PNG_tEXt) {
    size_t text_len = payload_size - kw_len - 1u;
    if (text_len > GIMG_PNG_TEXT_MAX_DECODED) {
      return GIMG_ERR_LIMIT;
    }
    char * text = (char *)gimg_malloc(alloc, text_len + 1u);
    if (!text) {
      return GIMG_ERR_OOM;
    }
    memcpy(text, payload + kw_len + 1u, text_len);
    text[text_len] = '\0';
    *out_text = text;
    return GIMG_OK;
  }

  if (type == GIMG_PNG_zTXt) {
    if (payload_size < kw_len + 3u) {
      return GIMG_ERR_FORMAT;
    }
    uint8_t comp = payload[kw_len + 1u];
    if (comp != 0) {
      // 11.3.3 defines compression method 0 and nothing else, so this is a
      // malformed chunk rather than a feature this library has not got round
      // to - which is what the iTXt path below already said about the same
      // byte. The caller skips a text chunk it cannot decode, so either way
      // the image still loads; the distinction is about what is true.
      return GIMG_ERR_FORMAT;
    }
    const unsigned char * zlib_src = payload + kw_len + 2u;
    size_t zlib_len = payload_size - kw_len - 2u;
    if (zlib_len <= 6u) {
      return GIMG_ERR_FORMAT;
    }
    // Inflated into a buffer that grows with the text, up to the cap, rather
    // than into the cap itself: a megabyte taken for every compressed
    // comment was the whole cap for a chunk of a dozen bytes.
    unsigned char * decoded = NULL;
    size_t out_len = 0;
    GIMG_Result r = gimg_png_zlib_decode_grow(zlib_src, zlib_len,
        GIMG_PNG_TEXT_MAX_DECODED, alloc, &decoded, &out_len);
    if (r != GIMG_OK) {
      return r;
    }
    char * text = (char *)gimg_realloc(alloc, decoded, out_len + 1u);
    if (!text) {
      gimg_free(alloc, decoded);
      return GIMG_ERR_OOM;
    }
    text[out_len] = '\0';
    *out_text = text;
    return GIMG_OK;
  }

  if (type == GIMG_PNG_iTXt) {
    if (payload_size < kw_len + 5u) {
      return GIMG_ERR_FORMAT;
    }
    uint8_t comp_flag = payload[kw_len + 1u];
    uint8_t comp_method = payload[kw_len + 2u];
    size_t pos = kw_len + 3u;
    while (pos < payload_size && payload[pos] != 0) {
      pos++;
    }
    if (pos >= payload_size) {
      return GIMG_ERR_FORMAT;
    }
    pos++;
    while (pos < payload_size && payload[pos] != 0) {
      pos++;
    }
    if (pos >= payload_size) {
      return GIMG_ERR_FORMAT;
    }
    pos++;
    size_t text_src_len = payload_size - pos;
    if (comp_flag == 0) {
      if (text_src_len > GIMG_PNG_TEXT_MAX_DECODED) {
        return GIMG_ERR_LIMIT;
      }
      char * text = (char *)gimg_malloc(alloc, text_src_len + 1u);
      if (!text) {
        return GIMG_ERR_OOM;
      }
      memcpy(text, payload + pos, text_src_len);
      text[text_src_len] = '\0';
      *out_text = text;
      return GIMG_OK;
    }
    if (comp_method != 0 || text_src_len <= 6u) {
      return GIMG_ERR_FORMAT;
    }
    // As for zTXt: grown with the text, not set aside at the cap.
    unsigned char * decoded = NULL;
    size_t out_len = 0;
    GIMG_Result r = gimg_png_zlib_decode_grow(payload + pos, text_src_len,
        GIMG_PNG_TEXT_MAX_DECODED, alloc, &decoded, &out_len);
    if (r != GIMG_OK) {
      return r;
    }
    char * text = (char *)gimg_realloc(alloc, decoded, out_len + 1u);
    if (!text) {
      gimg_free(alloc, decoded);
      return GIMG_ERR_OOM;
    }
    text[out_len] = '\0';
    *out_text = text;
    return GIMG_OK;
  }

  return GIMG_ERR_INTERNAL;
}

//
// bKGD (11.3.4.1) as a colour
// ===========================
//
// bKGD is not self-describing: what its payload means is a function of the
// color type in the IHDR beside it. One byte is a palette index, two bytes a
// gray level, six bytes three 16-bit samples - and in every case only the low
// `bit_depth` bits of each sample carry data.
//
// Both sides of the codec need the same answer to "what colour is this".
// Load reports it through gimg_doc_background_color(), which is RGBA because
// by then the palette an index referred to is gone; save compares the colour a
// preserved chunk states against the one the document now states, to tell a
// document nobody edited from one where a caller changed the background.
// Two readings of one chunk that could drift apart is exactly the bug this
// avoids, so there is one reading and it lives here.
//

/**
 * @brief Resolve a bKGD payload to 8-bit RGBA (11.3.4.1).
 *
 * The alpha is always 255: bKGD names a colour to put *behind* the image, and
 * a background that is itself transparent would say nothing.
 *
 * @return true when the payload is a well-formed bKGD for @a color_type and
 *         names a colour; false when its length is wrong for the color type,
 *         or when it is a palette index the PLTE does not have.
 */
bool gimg_png_bkgd_to_rgba(const unsigned char * payload, size_t payload_size,
    uint8_t color_type, uint8_t bit_depth, const unsigned char * plte,
    size_t plte_size, uint8_t * out_rgba) {
  if (!payload || !out_rgba) {
    return false;
  }
  uint32_t r = 0u, g = 0u, b = 0u;
  uint8_t depth = bit_depth;
  if (color_type == 3) {
    // A palette index, and the PLTE entries are three 8-bit samples whatever
    // the bit depth of the indices (11.2.2).
    if (payload_size != 1u || !plte) {
      return false;
    }
    const size_t entries = plte_size / 3u;
    if ((size_t)payload[0] >= entries) {
      return false;
    }
    const unsigned char * e = plte + (size_t)payload[0] * 3u;
    r = e[0];
    g = e[1];
    b = e[2];
    depth = 8u;
  }
  else if (color_type == 0 || color_type == 4) {
    if (payload_size != 2u) {
      return false;
    }
    r = g = b = ((uint32_t)payload[0] << 8) | (uint32_t)payload[1];
  }
  else if (color_type == 2 || color_type == 6) {
    if (payload_size != 6u) {
      return false;
    }
    r = ((uint32_t)payload[0] << 8) | (uint32_t)payload[1];
    g = ((uint32_t)payload[2] << 8) | (uint32_t)payload[3];
    b = ((uint32_t)payload[4] << 8) | (uint32_t)payload[5];
  }
  else {
    return false;
  }
  // A sample deeper or shallower than eight bits is brought to eight by the
  // rule decoding uses on the pixels beside it (13.12), so the background
  // matches an image area painted the same value.
  if (depth == 0u || depth > 16u) {
    return false;
  }
  const uint32_t from_max = (depth >= 16u) ? 0xFFFFu : ((1u << depth) - 1u);
  if (from_max == 0u) {
    return false;
  }
  out_rgba[0] = (uint8_t)(((uint64_t)r * 255u + from_max / 2u) / from_max);
  out_rgba[1] = (uint8_t)(((uint64_t)g * 255u + from_max / 2u) / from_max);
  out_rgba[2] = (uint8_t)(((uint64_t)b * 255u + from_max / 2u) / from_max);
  out_rgba[3] = 255u;
  return true;
}

/**
 * @brief Build a bKGD payload (11.3.4.1) stating @a rgba, for the color type
 *        and depth actually being written.
 *
 * Colour type 3 gets no payload here: a palette index is only meaningful
 * against a particular PLTE, so the caller that owns the palette resolves it.
 * Gray types get one only when the three samples already agree, because no
 * gray level says any other colour - the same rule the retargeting of a
 * preserved chunk follows, for the same reason.
 *
 * @return true when @a out_buf (6 bytes) and @a out_size were filled.
 */
bool gimg_png_build_bkgd(const uint8_t * rgba, uint8_t color_type,
    uint8_t bit_depth, unsigned char * out_buf, size_t * out_size) {
  if (!rgba || !out_buf || !out_size || bit_depth == 0u || bit_depth > 16u) {
    return false;
  }
  const uint32_t to_max =
      (bit_depth >= 16u) ? 0xFFFFu : ((1u << bit_depth) - 1u);
  if (color_type == 0 || color_type == 4) {
    if (rgba[0] != rgba[1] || rgba[1] != rgba[2]) {
      return false;
    }
    const uint16_t v =
        (uint16_t)(((uint32_t)rgba[0] * to_max + 127u) / 255u);
    out_buf[0] = (unsigned char)(v >> 8);
    out_buf[1] = (unsigned char)(v & 0xFFu);
    *out_size = 2u;
    return true;
  }
  if (color_type == 2 || color_type == 6) {
    for (int i = 0; i < 3; i++) {
      const uint16_t v =
          (uint16_t)(((uint32_t)rgba[i] * to_max + 127u) / 255u);
      out_buf[i * 2] = (unsigned char)(v >> 8);
      out_buf[i * 2 + 1] = (unsigned char)(v & 0xFFu);
    }
    *out_size = 6u;
    return true;
  }
  return false;
}
