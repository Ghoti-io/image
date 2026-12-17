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
 * PNG save: encode raster to PNG (signature, IHDR, ancillary, IDAT, IEND).
 * Uses DEFLATE via compress library; zlib-wraps for IDAT (2-byte header +
 * raw DEFLATE + 4-byte Adler-32 per RFC 1950).
 *
 * --- Internal algorithms and design ---
 *
 * Chunk order: We emit chunks in PNG spec order (see formats/png.md):
 * signature, IHDR, ancillary (per GIMG_Meta_Policy), PLTE/tRNS if palette,
 * IDAT (one or multiple), IEND. Ancillary is written in the order stored
 * during load (read order) when policy is
 * PRESERVE_ALL/STRIP_GPS/NORMALIZE_EXIF.
 *
 * Filter: All rows use filter type 0 (None). A heuristic (e.g. Sub/Up/Average/
 * Paeth) could be added later to improve compression; raw bytes are passed to
 * DEFLATE as-is.
 *
 * Compression: We use the compress library's "zlib" method (RFC 1950) with
 * strategy "lazy" passed through to the DEFLATE underneath. The raw image
 * buffer (filter byte + row data per row, or Adam7 pass order when
 * interlaced) is compressed in one shot, straight into the container: two
 * header bytes, the DEFLATE data, and a big-endian Adler-32 of the
 * uncompressed bytes.
 *
 * Those six bytes used to be assembled here by hand -- a literal 0x78 0x9C, a
 * local Adler-32, and a second allocation to concatenate them around the
 * DEFLATE output -- because the compress library had raw deflate and gzip and
 * nothing in between. It has the container now, so this no longer keeps a
 * private copy of a format somebody else already implements.
 *
 * IDAT splitting: The zlib payload is written as one or more IDAT chunks with
 * a maximum of 32 KiB per chunk. Some decoders expect smaller IDATs; splitting
 * avoids compatibility issues while keeping chunk count low.
 *
 * Palette round-trip: When the doc was loaded from a palette PNG (state has
 * PLTE/tRNS), we encode as palette if the raster is RGBA8 and every pixel
 * matches a PLTE entry (and tRNS alpha when present). Matching is exact; no
 * quantization. If any pixel has no match we fall back to unsupported (caller
 * would need to requantize or use RGB).
 *
 * Interlace (Adam7): When options->png_interlaced is set, we fill raw rows in
 * Adam7 pass order (seven passes per W3C §2.6), each row prefixed with filter
 * byte 0, then DEFLATE the entire interlaced buffer.
 */

#include <ctype.h>
#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/color/cicp.h>
#include <ghoti.io/color/color.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/ops.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <stddef.h>
#include <stdint.h>
#include <limits.h>
#include <string.h>

#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/options.h>

#include "../../container/doc_internal.h"
#include "../../core/alloc_internal.h"
#include "../../core/color_desc_internal.h"
#include "../../core/color_save_internal.h"
#include "../../core/safe_math_internal.h"
#include "../../meta/exif_internal.h"
#include "../../meta/meta_loss.h"
#include "../../meta/xmp_internal.h"
#include "../../raster/raster_internal.h"
#include "../codec_internal.h"
#include "../shared/gcomp_alloc_internal.h"
#include "../../core/resolution_internal.h"
#include "png_internal.h"
#include "../../core/result_internal.h"

/**
 * Map raster format to PNG color_type and bit_depth.
 * Returns 1 on success, 0 on unsupported. Does not handle palette (caller uses
 * doc state for that). When @a state is non-NULL and state->ihdr.color_type is
 * 2 (RGB) or 4 (grayscale+alpha), and the raster is RGBA with matching bit
 * depth, that color_type is used so round-trip preserves format.
 */
/**
 * Would every sample of this grayscale raster survive being written at
 * @a bit_depth and read back?
 *
 * PNG 13.12 rescales a sample of depth d to 8 bits as round(s * 255 / (2^d-1)),
 * and only the values that rescaling can produce come back unchanged when the
 * writer reverses it. A raster whose samples all came from that depth passes;
 * one carrying any other value does not, and is written at 8 bits instead so
 * nothing is quietly rounded away.
 */
/** Whether this library gives the chunk type a meaning of its own. */
static bool png_chunk_is_known(gimg_png_chunk_type_t t) {
  switch (t) {
  case GIMG_PNG_IHDR:
  case GIMG_PNG_PLTE:
  case GIMG_PNG_IDAT:
  case GIMG_PNG_IEND:
  case GIMG_PNG_tRNS:
  case GIMG_PNG_tEXt:
  case GIMG_PNG_zTXt:
  case GIMG_PNG_iTXt:
  case GIMG_PNG_iCCP:
  case GIMG_PNG_sRGB:
  case GIMG_PNG_gAMA:
  case GIMG_PNG_cHRM:
  case GIMG_PNG_eXIf:
  case GIMG_PNG_sBIT:
  case GIMG_PNG_bKGD:
  case GIMG_PNG_hIST:
  case GIMG_PNG_pHYs:
  case GIMG_PNG_tIME:
  case GIMG_PNG_cICP:
  case GIMG_PNG_mDCV:
  case GIMG_PNG_cLLI:
  case GIMG_PNG_sPLT:
  case GIMG_PNG_acTL:
  case GIMG_PNG_fcTL:
  case GIMG_PNG_fdAT:
    return true;
  default:
    return false;
  }
}

/**
 * Whether a chunk preserved from a loaded PNG may go into a re-encoded one.
 * PNG 14.2: an unrecognized chunk that is unsafe to copy (bit 5 of its fourth
 * byte clear) depends on the image data and shall not be copied once a
 * critical chunk has changed, which this writer, re-encoding, always does.  A
 * recognized chunk and a safe-to-copy one may be.
 */
static bool png_chunk_may_be_copied(gimg_png_chunk_type_t t) {
  return png_chunk_is_known(t) || (t & 0x20u) != 0u;
}

static bool gimg_png_gray_fits_depth(
    const GIMG_Raster * raster, uint8_t bit_depth) {
  uint32_t w = gimg_raster_width(raster);
  uint32_t h = gimg_raster_height(raster);
  size_t stride = gimg_raster_stride_bytes(raster);
  const unsigned char * pixels =
      (const unsigned char *)gimg_raster_pixels_const(raster);
  unsigned int max_val = (1u << bit_depth) - 1u;
  for (uint32_t y = 0; y < h; y++) {
    const unsigned char * row = pixels + (size_t)y * stride;
    for (uint32_t x = 0; x < w; x++) {
      unsigned int v = row[x];
      unsigned int packed = (v * max_val + 127u) / 255u;
      if ((packed * 255u + max_val / 2u) / max_val != v) {
        return false;
      }
    }
  }
  return true;
}

/** One RGBA pixel's four samples at @p bit_depth (8 or 16). */
static void gimg_png_rgba_at(const unsigned char * row, uint32_t x,
    uint8_t bit_depth, uint16_t c[4]) {
  if (bit_depth == 16) {
    const unsigned char * p = row + (size_t)x * 8u;
    c[0] = gimg_png_ld16(p);
    c[1] = gimg_png_ld16(p + 2);
    c[2] = gimg_png_ld16(p + 4);
    c[3] = gimg_png_ld16(p + 6);
  }
  else {
    const unsigned char * p = row + (size_t)x * 4u;
    c[0] = p[0];
    c[1] = p[1];
    c[2] = p[2];
    c[3] = p[3];
  }
}

/**
 * What the color types without an alpha channel would need to hold one or
 * more RGBA rasters - every frame of an APNG, which one IHDR governs.
 *
 * `gray`: every pixel's three colour samples agree, so color types 0 and 4
 * hold the colour. `alpha`: 0 when every pixel is opaque; 1 when every pixel
 * is opaque or fully transparent and the transparent ones share one colour,
 * `key` (PNG 11.3.2.1: a tRNS beside color type 0 or 2 makes pixels of
 * exactly that value fully transparent and every other pixel opaque); 2
 * otherwise, which needs an alpha channel. A key is usable only when no
 * opaque pixel of any frame has its value (gimg_png_key_clear()).
 */
typedef struct {
  bool gray;
  int alpha;
  uint16_t key[3];
} gimg_png_alpha_survey_t;

static void gimg_png_survey_init(gimg_png_alpha_survey_t * s) {
  s->gray = true;
  s->alpha = 0;
  s->key[0] = s->key[1] = s->key[2] = 0u;
}

/** Add @p raster (RGBA at @p bit_depth) to @p s. */
static void gimg_png_survey_add(gimg_png_alpha_survey_t * s,
    const GIMG_Raster * raster, uint8_t bit_depth) {
  const uint32_t w = gimg_raster_width(raster);
  const uint32_t h = gimg_raster_height(raster);
  const size_t stride = gimg_raster_stride_bytes(raster);
  const unsigned char * pixels =
      (const unsigned char *)gimg_raster_pixels_const(raster);
  const unsigned int opaque = (bit_depth == 16) ? 65535u : 255u;
  for (uint32_t y = 0; y < h; y++) {
    const unsigned char * row = pixels + (size_t)y * stride;
    for (uint32_t x = 0; x < w; x++) {
      uint16_t c[4];
      gimg_png_rgba_at(row, x, bit_depth, c);
      if (c[0] != c[1] || c[1] != c[2]) {
        s->gray = false;
      }
      if (c[3] == opaque || s->alpha == 2) {
        continue;
      }
      if (c[3] != 0u) {
        s->alpha = 2; // partial transparency needs a real alpha channel
      }
      else if (s->alpha == 0) {
        s->alpha = 1;
        s->key[0] = c[0];
        s->key[1] = c[1];
        s->key[2] = c[2];
      }
      else if (c[0] != s->key[0] || c[1] != s->key[1] || c[2] != s->key[2]) {
        s->alpha = 2; // more than one transparent colour
      }
    }
  }
}

/** No opaque pixel of @p raster (RGBA at @p bit_depth) has the colour
 * @p key, which a tRNS chunk would make transparent. */
static bool gimg_png_key_clear(const GIMG_Raster * raster, uint8_t bit_depth,
    const uint16_t key[3]) {
  const uint32_t w = gimg_raster_width(raster);
  const uint32_t h = gimg_raster_height(raster);
  const size_t stride = gimg_raster_stride_bytes(raster);
  const unsigned char * pixels =
      (const unsigned char *)gimg_raster_pixels_const(raster);
  const unsigned int opaque = (bit_depth == 16) ? 65535u : 255u;
  for (uint32_t y = 0; y < h; y++) {
    const unsigned char * row = pixels + (size_t)y * stride;
    for (uint32_t x = 0; x < w; x++) {
      uint16_t c[4];
      gimg_png_rgba_at(row, x, bit_depth, c);
      if (c[3] == opaque && c[0] == key[0] && c[1] == key[1] &&
          c[2] == key[2]) {
        return false;
      }
    }
  }
  return true;
}

/**
 * The color type for RGBA rasters a @p survey describes, given the color
 * type and depth they arrived as (@p state, NULL for none) and whether the
 * survey's key is clear of every opaque pixel; and the tRNS payload when one
 * is needed (PNG 11.3.2.1 stores each sample as two bytes whatever the
 * depth: one for color type 0, three for 2).
 *
 * A frame keeps the form it arrived in when that form still holds it:
 * grayscale (0) while the colour channels agree and the transparency is one
 * key or none, and otherwise grayscale with alpha (4) while they agree - the
 * form the PNG specification gives gray with alpha, and the one a grayscale
 * APNG's canvas needs, since the extension's output buffer starts
 * transparent; a frame that arrived as 4 stays 4 while they agree; and
 * truecolour (2) stays 2 while the transparency is one key or none.
 * Anything else, and every raster with no PNG history, is truecolour with
 * alpha (6), which holds everything.
 */
static uint8_t gimg_png_rgba_color_type(const gimg_png_alpha_survey_t * s,
    bool key_clear, const gimg_png_doc_state_t * state, uint8_t bit_depth,
    unsigned char * out_trns, size_t * out_trns_size) {
  *out_trns_size = 0;
  const bool key_ok = s->alpha == 0 || (s->alpha == 1 && key_clear);
  const bool same_depth = state && state->ihdr.bit_depth == bit_depth;
  const uint8_t arrived = state ? state->ihdr.color_type : 255u;
  uint8_t ct = 6;
  if (same_depth && (arrived == 0 || arrived == 4) && s->gray) {
    ct = (arrived == 0 && key_ok) ? 0 : 4;
  }
  else if (same_depth && arrived == 2 && key_ok) {
    ct = 2;
  }
  if ((ct == 0 || ct == 2) && s->alpha == 1) {
    const int samples = (ct == 0) ? 1 : 3;
    for (int i = 0; i < samples; i++) {
      out_trns[i * 2] = (unsigned char)(s->key[i] >> 8);
      out_trns[i * 2 + 1] = (unsigned char)(s->key[i] & 0xFFu);
    }
    *out_trns_size = (size_t)samples * 2u;
  }
  return ct;
}

static bool gimg_png_raster_to_ihdr(const GIMG_Raster * raster,
    const gimg_png_doc_state_t * state, uint8_t * color_type,
    uint8_t * bit_depth, unsigned char * out_trns, size_t * out_trns_size) {
  *out_trns_size = 0;
  const GIMG_Pixel_Format * fmt = gimg_raster_format(raster);
  if (!fmt || fmt->layout != GIMG_LAYOUT_INTERLEAVED) {
    return false;
  }
  // One channel: gray has one. A raster of another count under the gray
  // model is not one gimg_raster_create() makes, and its second channel would
  // have no meaning to write (PNG's gray with alpha is color type 4, which a
  // gray raster never is here).
  if (fmt->channel_model == GIMG_CHANNEL_GRAY && fmt->channel_count == 1) {
    if (fmt->bits_per_channel[0] == 8) {
      // A frame that arrived at 1, 2 or 4 bits goes back out at that depth
      // when every sample still survives the trip (PNG 13.12 rescales on the
      // way in, and the way back is only exact for values that came from that
      // depth). Otherwise 8 bits, which always holds what the raster holds.
      if (state && state->ihdr.color_type == 0 &&
          (state->ihdr.bit_depth == 1 || state->ihdr.bit_depth == 2 ||
              state->ihdr.bit_depth == 4) &&
          gimg_png_gray_fits_depth(raster, state->ihdr.bit_depth)) {
        *color_type = 0;
        *bit_depth = state->ihdr.bit_depth;
        return true;
      }
      *color_type = 0;
      *bit_depth = 8;
      return true;
    }
    if (fmt->bits_per_channel[0] == 16) {
      *color_type = 0;
      *bit_depth = 16;
      return true;
    }
    return false;
  }
  if (fmt->channel_model == GIMG_CHANNEL_RGBA && fmt->channel_count == 4) {
    uint8_t bd = 0;
    if (fmt->bits_per_channel[0] == 8) {
      bd = 8;
    }
    else if (fmt->bits_per_channel[0] == 16) {
      bd = 16;
    }
    else {
      return false;
    }
    // A grayscale frame decodes to RGBA once tRNS gives it an alpha channel,
    // and a grayscale APNG's frames always do (its canvas starts
    // transparent); a truecolour one with tRNS too. Each goes back in the
    // form the pixels still fit (gimg_png_rgba_color_type()). Color type 4
    // used to be kept whatever the pixels held, which wrote the red channel
    // of a frame that had gained colour as its gray.
    gimg_png_alpha_survey_t survey;
    gimg_png_survey_init(&survey);
    gimg_png_survey_add(&survey, raster, bd);
    const bool key_clear =
        survey.alpha != 1 || gimg_png_key_clear(raster, bd, survey.key);
    *color_type = gimg_png_rgba_color_type(
        &survey, key_clear, state, bd, out_trns, out_trns_size);
    *bit_depth = bd;
    return true;
  }
  return false;
}

/**
 * Build a pHYs payload (9 bytes): two axis values, then the unit specifier
 * (11.3.4.3).
 *
 * Unit 1 makes the values pixels per metre - a physical size.  Unit 0 makes
 * them a ratio and no size at all, which is how PNG states a non-square pixel
 * without claiming to know how big it is, and is what
 * gimg_doc_pixel_aspect_ratio() reports for such a file.
 */
static void gimg_png_build_phys_unit(
    unsigned char * out, uint32_t x, uint32_t y, uint8_t unit) {
  out[0] = (unsigned char)(x >> 24);
  out[1] = (unsigned char)(x >> 16);
  out[2] = (unsigned char)(x >> 8);
  out[3] = (unsigned char)(x & 0xFFu);
  out[4] = (unsigned char)(y >> 24);
  out[5] = (unsigned char)(y >> 16);
  out[6] = (unsigned char)(y >> 8);
  out[7] = (unsigned char)(y & 0xFFu);
  out[8] = (unsigned char)unit;
}

/** A physical resolution, in pixels per metre (unit 1). */
static void gimg_png_build_phys(
    unsigned char * out, uint32_t x_ppm, uint32_t y_ppm) {
  gimg_png_build_phys_unit(out, x_ppm, y_ppm, GIMG_PNG_PHYS_UNIT_METER);
}

/** Build IHDR payload (13 bytes). @a interlace_method 0 or 1 (Adam7). */
static void gimg_png_build_ihdr(unsigned char * out, uint32_t width,
    uint32_t height, uint8_t bit_depth, uint8_t color_type,
    uint8_t interlace_method) {
  out[0] = (unsigned char)(width >> 24);
  out[1] = (unsigned char)(width >> 16);
  out[2] = (unsigned char)(width >> 8);
  out[3] = (unsigned char)(width & 0xFF);
  out[4] = (unsigned char)(height >> 24);
  out[5] = (unsigned char)(height >> 16);
  out[6] = (unsigned char)(height >> 8);
  out[7] = (unsigned char)(height & 0xFF);
  out[8] = bit_depth;
  out[9] = color_type;
  out[10] = 0; // compression_method
  out[11] = 0; // filter_method
  out[12] = interlace_method;
}

/** Build acTL payload (8 bytes): num_frames, num_plays (big-endian). */
static void gimg_png_build_actl(
    unsigned char * out, uint32_t num_frames, uint32_t num_plays) {
  out[0] = (unsigned char)(num_frames >> 24);
  out[1] = (unsigned char)(num_frames >> 16);
  out[2] = (unsigned char)(num_frames >> 8);
  out[3] = (unsigned char)(num_frames & 0xFFu);
  out[4] = (unsigned char)(num_plays >> 24);
  out[5] = (unsigned char)(num_plays >> 16);
  out[6] = (unsigned char)(num_plays >> 8);
  out[7] = (unsigned char)(num_plays & 0xFFu);
}

/** Build fcTL payload (26 bytes) from frame dimensions and item timing. */
static void gimg_png_build_fctl(unsigned char * out, uint32_t sequence_number,
    uint32_t width, uint32_t height, uint32_t x_offset, uint32_t y_offset,
    uint16_t delay_num, uint16_t delay_den, uint8_t dispose_op,
    uint8_t blend_op) {
  out[0] = (unsigned char)(sequence_number >> 24);
  out[1] = (unsigned char)(sequence_number >> 16);
  out[2] = (unsigned char)(sequence_number >> 8);
  out[3] = (unsigned char)(sequence_number & 0xFFu);
  out[4] = (unsigned char)(width >> 24);
  out[5] = (unsigned char)(width >> 16);
  out[6] = (unsigned char)(width >> 8);
  out[7] = (unsigned char)(width & 0xFFu);
  out[8] = (unsigned char)(height >> 24);
  out[9] = (unsigned char)(height >> 16);
  out[10] = (unsigned char)(height >> 8);
  out[11] = (unsigned char)(height & 0xFFu);
  out[12] = (unsigned char)(x_offset >> 24);
  out[13] = (unsigned char)(x_offset >> 16);
  out[14] = (unsigned char)(x_offset >> 8);
  out[15] = (unsigned char)(x_offset & 0xFFu);
  out[16] = (unsigned char)(y_offset >> 24);
  out[17] = (unsigned char)(y_offset >> 16);
  out[18] = (unsigned char)(y_offset >> 8);
  out[19] = (unsigned char)(y_offset & 0xFFu);
  out[20] = (unsigned char)(delay_num >> 8);
  out[21] = (unsigned char)(delay_num & 0xFFu);
  out[22] = (unsigned char)(delay_den >> 8);
  out[23] = (unsigned char)(delay_den & 0xFFu);
  out[24] = dispose_op;
  out[25] = blend_op;
}

/** Return true if chunk type is known semantic metadata (color, Exif, text). */
//
// Ancillary chunks whose shape depends on the color type
// =======================================================
//
// bKGD, sBIT and hIST are not self-describing: their length and meaning are a
// function of the color type in the IHDR beside them (11.3.4.1, 11.3.2.4,
// 11.3.4.2). The writer does not always emit the color type a frame arrived
// as - a grayscale image whose tRNS cannot be expressed against an alpha
// channel is promoted to truecolor with alpha, for one - and copying these
// three across unchanged then produces a chunk whose length contradicts the
// header in the same file.
//
// That is not a theoretical complaint. Saving the conformance suite's
// tbbn0g04.png - 4-bit grayscale, tRNS, a 2-byte bKGD - correctly wrote
// color type 6 and kept the 2-byte bKGD, which needs 6 bytes there, and
// libpng said so: "libpng warning: bKGD: invalid".
//
// So each is either translated, kept, or dropped. Translation is only done
// where it is exact; where it would be a guess the chunk is dropped, because
// an absent advisory chunk is a smaller lie than a wrong one.
//

/** Payload length bKGD must have for a color type (11.3.4.1). */
static size_t gimg_png_bkgd_len(uint8_t color_type) {
  if (color_type == 3) {
    return 1u; // a palette index
  }
  if (color_type == 0 || color_type == 4) {
    return 2u; // one gray level
  }
  return 6u; // three 16-bit samples, color types 2 and 6
}

/** Payload length sBIT must have for a color type (11.3.2.4). */
static size_t gimg_png_sbit_len(uint8_t color_type) {
  switch (color_type) {
  case 0:
    return 1u; // gray
  case 2:
  case 3:
    return 3u; // R, G, B - for color type 3 these describe the palette
  case 4:
    return 2u; // gray, alpha
  default:
    return 4u; // R, G, B, alpha
  }
}

/**
 * The depth of the samples a chunk's values are expressed in. For color type
 * 3 that is the palette's 8 bits, whatever the bit depth of the indices
 * (11.2.2: PLTE entries are always three 8-bit samples).
 */
static uint8_t gimg_png_sample_depth(uint8_t color_type, uint8_t bit_depth) {
  return (color_type == 3) ? 8u : bit_depth;
}

/**
 * Rescale one sample between depths, by the rule decoding uses in the other
 * direction (PNG 13.12): round(v * (2^to - 1) / (2^from - 1)).
 */
static uint16_t gimg_png_rescale_sample(
    uint32_t v, uint8_t from_depth, uint8_t to_depth) {
  if (from_depth == to_depth) {
    return (uint16_t)v;
  }
  uint32_t from_max = (1u << from_depth) - 1u;
  uint32_t to_max = (1u << to_depth) - 1u;
  if (from_max == 0u) {
    return 0u;
  }
  return (uint16_t)(
      ((uint64_t)v * (uint64_t)to_max + (uint64_t)from_max / 2u) / from_max);
}

/** Read a big-endian 16-bit value. */
static uint32_t gimg_png_be16(const unsigned char * p) {
  return ((uint32_t)p[0] << 8) | (uint32_t)p[1];
}

/** Write a big-endian 16-bit value. */
static void gimg_png_put_be16(unsigned char * p, uint16_t v) {
  p[0] = (unsigned char)(v >> 8);
  p[1] = (unsigned char)(v & 0xFFu);
}

/**
 * bKGD (11.3.4.1) from the color type the frame arrived as to the one being
 * written.
 *
 * The background is a color, so it translates whenever the destination can
 * hold it: gray becomes R=G=B, a palette index becomes the color it names,
 * and a color becomes gray only when its three samples already agree. A
 * change of bit depth rescales by 13.12, the same rule the pixels took.
 */
static gimg_png_retarget_t gimg_png_retarget_bkgd(const unsigned char * payload,
    size_t payload_size, const gimg_png_doc_state_t * state,
    uint8_t out_color_type, uint8_t out_bit_depth, unsigned char * out_buf,
    size_t * out_size) {
  uint8_t src_ct = state->ihdr.color_type;
  uint8_t src_bd = state->ihdr.bit_depth;

  // A chunk that was already the wrong length for the file it came from is not
  // something to carry forward into a new one.
  if (payload_size != gimg_png_bkgd_len(src_ct)) {
    return GIMG_PNG_RETARGET_DROP;
  }
  if (src_ct == out_color_type && src_bd == out_bit_depth) {
    return GIMG_PNG_RETARGET_KEEP;
  }

  // Resolve to R, G, B at whatever depth the source samples were in.
  uint32_t r = 0, g = 0, b = 0;
  uint8_t src_depth = gimg_png_sample_depth(src_ct, src_bd);
  if (src_ct == 0 || src_ct == 4) {
    r = g = b = gimg_png_be16(payload);
  }
  else if (src_ct == 2 || src_ct == 6) {
    r = gimg_png_be16(payload);
    g = gimg_png_be16(payload + 2);
    b = gimg_png_be16(payload + 4);
  }
  else { // color type 3: the byte is an index into PLTE
    if (!state->plte || state->plte_size < 3u) {
      return GIMG_PNG_RETARGET_DROP;
    }
    size_t entries = state->plte_size / 3u;
    if ((size_t)payload[0] >= entries) {
      return GIMG_PNG_RETARGET_DROP;
    }
    const unsigned char * e = state->plte + (size_t)payload[0] * 3u;
    r = e[0];
    g = e[1];
    b = e[2];
  }

  if (out_color_type == 3) {
    // Writing a palette means the frame arrived as one, so the index is still
    // an index into the same palette; any other source has no index to give.
    return (src_ct == 3) ? GIMG_PNG_RETARGET_KEEP : GIMG_PNG_RETARGET_DROP;
  }
  if (out_color_type == 0 || out_color_type == 4) {
    if (r != g || g != b) {
      return GIMG_PNG_RETARGET_DROP; // no gray level says this color
    }
    gimg_png_put_be16(
        out_buf, gimg_png_rescale_sample(r, src_depth, out_bit_depth));
    *out_size = 2u;
    return GIMG_PNG_RETARGET_REPLACE;
  }
  gimg_png_put_be16(
      out_buf, gimg_png_rescale_sample(r, src_depth, out_bit_depth));
  gimg_png_put_be16(
      out_buf + 2, gimg_png_rescale_sample(g, src_depth, out_bit_depth));
  gimg_png_put_be16(
      out_buf + 4, gimg_png_rescale_sample(b, src_depth, out_bit_depth));
  *out_size = 6u;
  return GIMG_PNG_RETARGET_REPLACE;
}

/**
 * sBIT (11.3.2.4) from the color type the frame arrived as to the one being
 * written.
 *
 * sBIT counts how many of the bits in each stored sample carry the original
 * data, so unlike bKGD it does not survive a change of depth: rescaling by
 * 13.12 spreads the original value across the whole of the new sample, and a
 * count taken before that would tell a decoder to shift data that has already
 * been scaled. Those are dropped. A change of channel count at the same depth
 * is exact - a gray level repeated into R, G and B is significant in each to
 * exactly the same degree - and an alpha channel this writer synthesized is
 * significant in all of its bits.
 */
static gimg_png_retarget_t gimg_png_retarget_sbit(const unsigned char * payload,
    size_t payload_size, const gimg_png_doc_state_t * state,
    uint8_t out_color_type, uint8_t out_bit_depth, unsigned char * out_buf,
    size_t * out_size) {
  uint8_t src_ct = state->ihdr.color_type;
  uint8_t src_bd = state->ihdr.bit_depth;

  if (payload_size != gimg_png_sbit_len(src_ct)) {
    return GIMG_PNG_RETARGET_DROP;
  }
  if (src_ct == out_color_type && src_bd == out_bit_depth) {
    return GIMG_PNG_RETARGET_KEEP;
  }
  if (out_color_type == 3) {
    return (src_ct == 3) ? GIMG_PNG_RETARGET_KEEP : GIMG_PNG_RETARGET_DROP;
  }

  uint8_t src_depth = gimg_png_sample_depth(src_ct, src_bd);
  uint8_t out_depth = gimg_png_sample_depth(out_color_type, out_bit_depth);
  if (src_depth != out_depth) {
    return GIMG_PNG_RETARGET_DROP;
  }

  // Unpack to R, G, B, A significant-bit counts. Where the source had no alpha
  // the writer is adding one, and what it adds is fully significant.
  unsigned int sr, sg, sb, sa = out_depth;
  switch (src_ct) {
  case 0:
    sr = sg = sb = payload[0];
    break;
  case 4:
    sr = sg = sb = payload[0];
    sa = payload[1];
    break;
  case 2:
  case 3:
    sr = payload[0];
    sg = payload[1];
    sb = payload[2];
    break;
  default: // 6
    sr = payload[0];
    sg = payload[1];
    sb = payload[2];
    sa = payload[3];
    break;
  }

  // 11.3.2.4: each value is at least 1 and no more than the sample depth.
  // A source that already broke that is not carried forward.
  if (sr == 0u || sg == 0u || sb == 0u || sa == 0u || sr > out_depth ||
      sg > out_depth || sb > out_depth || sa > out_depth) {
    return GIMG_PNG_RETARGET_DROP;
  }

  if (out_color_type == 0 || out_color_type == 4) {
    if (sr != sg || sg != sb) {
      return GIMG_PNG_RETARGET_DROP; // no single gray count says this
    }
    out_buf[0] = (unsigned char)sr;
    *out_size = 1u;
    if (out_color_type == 4) {
      out_buf[1] = (unsigned char)sa;
      *out_size = 2u;
    }
    return GIMG_PNG_RETARGET_REPLACE;
  }
  out_buf[0] = (unsigned char)sr;
  out_buf[1] = (unsigned char)sg;
  out_buf[2] = (unsigned char)sb;
  *out_size = 3u;
  if (out_color_type == 6) {
    out_buf[3] = (unsigned char)sa;
    *out_size = 4u;
  }
  return GIMG_PNG_RETARGET_REPLACE;
}

/**
 * hIST (11.3.4.2) carries one 16-bit frequency per palette entry and, by the
 * same clause, "shall not appear unless a PLTE chunk appears". There is
 * nothing to translate it into: a truecolor image has no palette for its
 * entries to be about.
 */
static gimg_png_retarget_t gimg_png_retarget_hist(size_t payload_size,
    const gimg_png_doc_state_t * state, uint8_t out_color_type) {
  if (out_color_type != 3 || !state->plte || state->plte_size < 3u) {
    return GIMG_PNG_RETARGET_DROP;
  }
  if (payload_size != (state->plte_size / 3u) * 2u) {
    return GIMG_PNG_RETARGET_DROP; // one entry per palette entry, or nothing
  }
  return GIMG_PNG_RETARGET_KEEP;
}

/**
 * Decide what to do with one preserved ancillary chunk, given the color type
 * and depth the image is actually being written as.
 *
 * @param out_buf Receives a rewritten payload when REPLACE is returned. Must
 *                have room for at least 6 bytes, the longest any of these
 *                produces.
 * @return KEEP for every chunk whose meaning does not depend on the color
 *         type, which is most of them.
 */
gimg_png_retarget_t gimg_png_retarget_ancillary(
    gimg_png_chunk_type_t type, const unsigned char * payload,
    size_t payload_size, const gimg_png_doc_state_t * state,
    uint8_t out_color_type, uint8_t out_bit_depth, unsigned char * out_buf,
    size_t * out_size) {
  if (!state || !payload || payload_size == 0) {
    return GIMG_PNG_RETARGET_KEEP;
  }
  if (type == GIMG_PNG_bKGD) {
    return gimg_png_retarget_bkgd(payload, payload_size, state, out_color_type,
        out_bit_depth, out_buf, out_size);
  }
  if (type == GIMG_PNG_sBIT) {
    return gimg_png_retarget_sbit(payload, payload_size, state, out_color_type,
        out_bit_depth, out_buf, out_size);
  }
  if (type == GIMG_PNG_hIST) {
    return gimg_png_retarget_hist(payload_size, state, out_color_type);
  }
  return GIMG_PNG_RETARGET_KEEP;
}

//
// Building a palette (PNG 11.2.2, color type 3)
// ==============================================
//
// A palette is not written for an arbitrary raster, because choosing which
// colors to keep is quantization - an image-processing decision, and not a
// codec's. But when an image already has 256 colors or fewer there is nothing
// to choose: exactly one palette reproduces it, up to the order of its
// entries. That is not quantization, it is a way of storing what is already
// there, and it is the same kind of decision as picking a row filter.
//
// So a palette is built only when it is lossless, and used only when it is
// smaller. Screenshots, diagrams, icons and line art land here; photographs
// exceed 256 colors in their first few hundred pixels and never do.
//

/** Pack an RGBA8 pixel into one comparable value. */
static uint32_t gimg_png_rgba_key(const unsigned char * p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
      ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/** Slots in the color lookup: twice the largest palette, so it stays sparse. */
#define GIMG_PNG_LUT_SLOTS 512u

/**
 * Open-addressed map from an RGBA8 color to a palette index.
 *
 * The writer needs a pixel's index for every pixel, and a palette holds up to
 * 256 entries, so the obvious linear scan is 256 comparisons per pixel - a
 * megapixel image spends a quarter of a billion comparisons deciding what it
 * already knows. A `used` array rather than a sentinel key, because fully
 * transparent black is a real color and would make a poor "empty".
 */
typedef struct {
  uint32_t key[GIMG_PNG_LUT_SLOTS];
  uint8_t value[GIMG_PNG_LUT_SLOTS];
  uint8_t used[GIMG_PNG_LUT_SLOTS];
  size_t count;
} gimg_png_color_lut_t;

static void gimg_png_lut_init(gimg_png_color_lut_t * lut) {
  memset(lut->used, 0, sizeof(lut->used));
  lut->count = 0;
}

/** Fibonacci hashing: one multiply, then take the high bits. */
static size_t gimg_png_lut_slot(uint32_t key) {
  return (size_t)((key * UINT32_C(2654435761)) >> 23) & (GIMG_PNG_LUT_SLOTS - 1u);
}

// Neither probe loop below can run to completion, and it is the two constants
// that say so: a put refuses at GIMG_PNG_PLTE_MAX_ENTRIES (256), so at most
// half of the GIMG_PNG_LUT_SLOTS (512) are ever occupied and every probe
// sequence meets a free slot within 256 steps.  The returns after the loops
// are what a linear-probing table owes its own shape; no input reaches them.
static bool gimg_png_lut_get(
    const gimg_png_color_lut_t * lut, uint32_t key, uint8_t * out_value) {
  size_t i = gimg_png_lut_slot(key);
  for (size_t probe = 0; probe < GIMG_PNG_LUT_SLOTS; probe++) {
    if (!lut->used[i]) {
      return false;
    }
    if (lut->key[i] == key) {
      *out_value = lut->value[i];
      return true;
    }
    i = (i + 1u) & (GIMG_PNG_LUT_SLOTS - 1u);
  }
  return false;
}

/**
 * Insert, or leave an existing entry alone. False when the table is full.
 *
 * Two of the arms here are unreachable rather than untested. The count check
 * is shadowed by both callers: gimg_png_build_palette() tests `n >= 256` and
 * returns before calling, and gimg_png_build_index_lut() clamps its loop to
 * 256 entries. And the early return for a key already present cannot be
 * reached by the first caller, which does a get() first, nor observed through
 * the second: it happens for a PLTE with a duplicate colour, where the
 * existing index and the one not inserted name the same RGBA, so the image
 * written is identical either way.
 */
static bool gimg_png_lut_put(
    gimg_png_color_lut_t * lut, uint32_t key, uint8_t value) {
  size_t i = gimg_png_lut_slot(key);
  for (size_t probe = 0; probe < GIMG_PNG_LUT_SLOTS; probe++) {
    if (!lut->used[i]) {
      if (lut->count >= GIMG_PNG_PLTE_MAX_ENTRIES) {
        return false;
      }
      lut->used[i] = 1;
      lut->key[i] = key;
      lut->value[i] = value;
      lut->count++;
      return true;
    }
    if (lut->key[i] == key) {
      return true;
    }
    i = (i + 1u) & (GIMG_PNG_LUT_SLOTS - 1u);
  }
  return false;
}

/**
 * Collect the distinct colors of an 8-bit RGBA raster into a palette, giving
 * up as soon as a 257th appears.
 *
 * Entries with alpha below 255 are placed first. PNG 11.3.2.1 lets tRNS be
 * shorter than the palette, every entry past its end being opaque, so putting
 * the transparent ones first is what makes that saving available - and an
 * image with no transparency then needs no tRNS at all.
 *
 * @param out_plte      Receives up to 256 RGB triples.
 * @param out_trns      Receives the alpha of the leading non-opaque entries.
 * @return false when the image has more than 256 colors, or is not RGBA8.
 */
static bool gimg_png_build_palette(const GIMG_Raster * raster,
    unsigned char * out_plte, size_t * out_plte_size, unsigned char * out_trns,
    size_t * out_trns_size) {
  const GIMG_Pixel_Format * fmt = gimg_raster_format(raster);
  if (!fmt || fmt->layout != GIMG_LAYOUT_INTERLEAVED ||
      fmt->channel_model != GIMG_CHANNEL_RGBA || fmt->channel_count != 4 ||
      fmt->bits_per_channel[0] != 8) {
    return false;
  }
  uint32_t w = gimg_raster_width(raster);
  uint32_t h = gimg_raster_height(raster);
  if (w == 0 || h == 0) {
    return false;
  }
  size_t stride = gimg_raster_stride_bytes(raster);
  const unsigned char * pixels =
      (const unsigned char *)gimg_raster_pixels_const(raster);

  // First pass: the distinct colors, in the order they first appear.
  gimg_png_color_lut_t seen;
  gimg_png_lut_init(&seen);
  uint32_t colors[GIMG_PNG_PLTE_MAX_ENTRIES];
  size_t n = 0;
  for (uint32_t y = 0; y < h; y++) {
    const unsigned char * row = pixels + (size_t)y * stride;
    for (uint32_t x = 0; x < w; x++) {
      uint32_t key = gimg_png_rgba_key(row + (size_t)x * 4u);
      uint8_t ignored = 0;
      if (gimg_png_lut_get(&seen, key, &ignored)) {
        continue;
      }
      if (n >= GIMG_PNG_PLTE_MAX_ENTRIES ||
          !gimg_png_lut_put(&seen, key, (uint8_t)n)) {
        return false; // a 257th color: not a palette image
      }
      colors[n++] = key;
    }
  }

  // Second pass: the non-opaque entries first, each group keeping the order it
  // was found in, so the result is deterministic.
  size_t out = 0;
  size_t non_opaque = 0;
  for (int opaque = 0; opaque <= 1; opaque++) {
    for (size_t i = 0; i < n; i++) {
      unsigned char a = (unsigned char)(colors[i] & 0xFFu);
      if ((a == 255u) != (opaque != 0)) {
        continue;
      }
      out_plte[out * 3u] = (unsigned char)(colors[i] >> 24);
      out_plte[out * 3u + 1u] = (unsigned char)((colors[i] >> 16) & 0xFFu);
      out_plte[out * 3u + 2u] = (unsigned char)((colors[i] >> 8) & 0xFFu);
      if (opaque == 0) {
        out_trns[out] = a;
        non_opaque = out + 1u;
      }
      out++;
    }
  }
  *out_plte_size = out * 3u;
  *out_trns_size = non_opaque;
  return true;
}

/** Smallest bit depth color type 3 allows for @a entries indices (11.2.2). */
static uint8_t gimg_png_palette_bit_depth(size_t entries) {
  if (entries <= 2u) {
    return 1u;
  }
  if (entries <= 4u) {
    return 2u;
  }
  if (entries <= 16u) {
    return 4u;
  }
  return 8u;
}

/**
 * True for the chunks that say what the samples mean.
 *
 * A file that brought any of these has already said something about its color,
 * and what it said wins over what the raster's GCOL_Color_Info was reduced to
 * on the way in - the chunk is what was actually there.  cICP is included even
 * though this writer never generates one, because a file that carried one has
 * said the most specific thing of all.
 */
static bool gimg_png_chunk_is_color(gimg_png_chunk_type_t t) {
  return t == GIMG_PNG_iCCP || t == GIMG_PNG_sRGB || t == GIMG_PNG_gAMA ||
      t == GIMG_PNG_cHRM || t == GIMG_PNG_cICP;
}

/** An unknown chunk the file had after IDAT, which keeps that side of it
 * (PNG 14.2: an editor "shall not move the chunk from before IDAT to after
 * IDAT or vice versa" when it is safe to copy; an unsafe one is not copied at
 * all). A chunk this library knows is placed by its own rule. */
static bool png_chunk_stays_after_idat(const gimg_png_ancillary_t * chunk) {
  return chunk->after_idat && !png_chunk_is_known(chunk->type) &&
      png_chunk_may_be_copied(chunk->type);
}

/**
 * Whether the document's pixels are still those of the file it was loaded
 * from: the frames it had, each with no raster or with a decode of itself that
 * nothing has changed since.
 */
static bool png_pixels_as_loaded(
    const GIMG_Doc * doc, const gimg_png_doc_state_t * state) {
  const size_t loaded = state->is_apng
      ? state->frame_count + (state->has_static ? 1u : 0u)
      : 1u;
  const size_t count = gimg_doc_item_count(doc);
  if (count != loaded) {
    return false;
  }
  for (size_t i = 0; i < count; i++) {
    if (!gimg_item_holds_decode(gimg_doc_item((GIMG_Doc *)doc, i))) {
      return false;
    }
  }
  return true;
}

/** The save report's sentence for a cLLI not copied. */
static const char * const png_msg_clli_stale =
    "Format-specific metadata dropped: cLLI states the light levels of the "
    "pixels the file arrived with, and the pixels or their color description "
    "have been changed or may have been";

/** The first chunk of @p type in @p state's list, or NULL. */
static const gimg_png_ancillary_t * png_chunk_of(
    const gimg_png_doc_state_t * state, gimg_png_chunk_type_t type) {
  for (size_t i = 0; state && i < state->ancillary_count; i++) {
    if (state->ancillary[i].type == type) {
      return &state->ancillary[i];
    }
  }
  return NULL;
}

/** The save report's sentence for a cLLI and an mDCV both left out. */
static const char * const png_msg_hdr_both =
    "Format-specific metadata dropped: cLLI states the light levels of pixels "
    "or a color description since changed, and mDCV has no cICP of the file's "
    "to go beside";

/** The save report's sentence for an mDCV left out with the cICP it was
 * beside. */
static const char * const png_msg_mdcv_stale =
    "Format-specific metadata dropped: mDCV belongs to the cICP the file "
    "arrived with, and the color description has been changed";

/** The save report's sentence for an mDCV with no cICP to go beside. */
static const char * const png_msg_mdcv_alone =
    "Format-specific metadata dropped: mDCV is not written without the cICP "
    "that PNG requires beside it";

static bool gimg_png_chunk_is_known_semantic(gimg_png_chunk_type_t t) {
  return t == GIMG_PNG_iCCP || t == GIMG_PNG_sRGB || t == GIMG_PNG_gAMA ||
      t == GIMG_PNG_cHRM || t == GIMG_PNG_eXIf || t == GIMG_PNG_tEXt ||
      t == GIMG_PNG_zTXt || t == GIMG_PNG_iTXt;
}

/**
 * Return true if the text chunk payload has keyword "Description" or "Comment"
 * (case-sensitive; keyword is the first null-terminated string).
 */
static bool gimg_png_text_keyword_is_description_or_comment(
    const unsigned char * payload, size_t payload_size) {
  if (!payload || payload_size == 0) {
    return false;
  }
  size_t kw_len = 0;
  while (kw_len < payload_size && payload[kw_len] != 0) {
    kw_len++;
  }
  if (kw_len >= payload_size) {
    return false;
  }
  if (kw_len == 11 && memcmp(payload, "Description", 11) == 0) {
    return true;
  }
  if (kw_len == 7 && memcmp(payload, "Comment", 7) == 0) {
    return true;
  }
  return false;
}

/**
 * Return true if the text chunk payload has a GPS-related keyword (tEXt/zTXt/iTXt:
 * keyword is the first null-terminated string). STRIP_GPS skips such chunks.
 */
static unsigned char png_ascii_lower(unsigned char c) {
  // Not tolower(): that follows LC_CTYPE, and in a Turkish single-byte locale
  // 'I' does not lower to 'i', so "EXIF:GPS" stopped matching.
  return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + ('a' - 'A')) : c;
}

/** Whether the keyword begins with @p prefix, ignoring ASCII case. */
static bool png_keyword_starts(const unsigned char * kw, size_t kw_len,
    const char * prefix) {
  const size_t n = strlen(prefix);
  if (kw_len < n) {
    return false;
  }
  for (size_t i = 0; i < n; i++) {
    if (png_ascii_lower(kw[i]) != (unsigned char)prefix[i]) {
      return false;
    }
  }
  return true;
}

/**
 * Whether a text chunk may carry a location, by its keyword.
 *
 * "GPS" and "EXIF:GPS..." name one outright.  The other two are the places a
 * location is far more often found: the XMP packet (exif:GPSLatitude lives in
 * it) and the ImageMagick-style "Raw profile type ..." chunks, which are a
 * hex dump of an Exif, IPTC or XMP block.  Neither is parsed, so under
 * STRIP_GPS they are dropped whole, as the WebP and TIFF writers drop XMP.  A
 * raw ICC profile is colour, not a location, and stays.
 */
static bool gimg_png_text_keyword_is_gps(
    const unsigned char * payload, size_t payload_size) {
  if (!payload || payload_size == 0) {
    return false;
  }
  size_t kw_len = 0;
  while (kw_len < payload_size && payload[kw_len] != 0) {
    kw_len++;
  }
  if (kw_len == 0) {
    return false;
  }
  if (kw_len >= 3 && png_keyword_starts(payload, kw_len, "gps") &&
      (kw_len == 3 || payload[3] == ' ')) {
    return true;
  }
  if (png_keyword_starts(payload, kw_len, "exif:gps")) {
    return true;
  }
  if (kw_len == 17 && png_keyword_starts(payload, kw_len, "xml:com.adobe.xmp")) {
    return true;
  }
  if (png_keyword_starts(payload, kw_len, "raw profile type ") &&
      !png_keyword_starts(payload, kw_len, "raw profile type icc") &&
      !png_keyword_starts(payload, kw_len, "raw profile type icm")) {
    return true;
  }
  return false;
}

/** Whether a PNG-loaded document's chunk list holds an XMP packet: a text
 * chunk of keyword XML:com.adobe.xmp (Part 3 names iTXt; a tEXt or zTXt of
 * that keyword is counted too, as the save report counts it). */
static bool gimg_png_state_has_xmp(const gimg_png_doc_state_t * state) {
  for (size_t i = 0; state && state->ancillary && i < state->ancillary_count;
       i++) {
    const gimg_png_chunk_type_t t = state->ancillary[i].type;
    const unsigned char * payload = state->ancillary[i].payload;
    const size_t size = state->ancillary[i].payload_size;
    if ((t == GIMG_PNG_tEXt || t == GIMG_PNG_zTXt || t == GIMG_PNG_iTXt) &&
        payload && size >= 18u && memcmp(payload, "XML:com.adobe.xmp", 18) == 0) {
      return true;
    }
  }
  return false;
}

/** Write a 16-bit sample (host order) to buffer in PNG big-endian order. */
static void gimg_png_write_be16(unsigned char * out, uint16_t value) {
  out[0] = (unsigned char)(value >> 8);
  out[1] = (unsigned char)(value & 0xFFu);
}

/** Fill raw image rows (filter byte + row data) from raster. Caller allocates
 * raw_size = height * (1 + row_bytes). For palette (color_type 3), @a state
 * must be non-NULL with plte/trns; raster must be RGBA8. */
//
// Row filtering (PNG 9: filter method 0, types 0-4).
//
// Filtering works on bytes, not pixels (PNG 9.2), with bpp the number of bytes
// in a complete pixel rounded up to one, so at depths below 8 the "pixel to
// the left" is the byte to the left. Each filter subtracts a prediction from
// the raw byte, modulo 256; the decoder adds it back.
//
// Rows are filtered in place from the last to the first, and within a row from
// the last byte to the first. Every predictor reads only the bytes above
// (a previous row, not yet filtered because we are moving upwards) and to the
// left (a lower index, not yet filtered because we are moving leftwards), so
// no copy of the unfiltered data is needed.
//

/** Paeth predictor (PNG 9.4). Same function the decoder reconstructs with. */
static unsigned char gimg_png_paeth_predictor(int a, int b, int c) {
  int p = a + b - c;
  int pa = p > a ? p - a : a - p;
  int pb = p > b ? p - b : b - p;
  int pc = p > c ? p - c : c - p;
  if (pa <= pb && pa <= pc) {
    return (unsigned char)a;
  }
  if (pb <= pc) {
    return (unsigned char)b;
  }
  return (unsigned char)c;
}

/** The value filter @a type subtracts from raw byte @a i. PNG 9.3, Table 9.1. */
static unsigned int gimg_png_filter_prediction(unsigned int type,
    const unsigned char * raw, const unsigned char * prior, size_t i,
    unsigned int bpp) {
  unsigned int left = (i >= (size_t)bpp) ? raw[i - bpp] : 0u;
  unsigned int up = prior ? prior[i] : 0u;
  switch (type) {
  case 0: // None
    return 0u;
  case 1: // Sub
    return left;
  case 2: // Up
    return up;
  case 3: // Average
    return (left + up) / 2u;
  case 4: // Paeth
  {
    unsigned int up_left = (prior && i >= (size_t)bpp) ? prior[i - bpp] : 0u;
    return gimg_png_paeth_predictor((int)left, (int)up, (int)up_left);
  }
  default:
    return 0u;
  }
}

/**
 * Cost of filtering a row with @a type, as PNG 12.8 defines it: the sum of the
 * absolute values of the filtered bytes read as signed. The smallest sum tends
 * to leave the most for DEFLATE to work with, which is the whole point of
 * choosing per row.
 */
static unsigned long gimg_png_filter_cost(unsigned int type,
    const unsigned char * raw, const unsigned char * prior, size_t row_bytes,
    unsigned int bpp) {
  unsigned long sum = 0;
  for (size_t i = 0; i < row_bytes; i++) {
    unsigned int pred = gimg_png_filter_prediction(type, raw, prior, i, bpp);
    unsigned char out = (unsigned char)((unsigned int)raw[i] - pred);
    sum += (out < 128u) ? out : (unsigned long)(256u - out);
  }
  return sum;
}

/** Apply filter @a type to a row in place, right to left. PNG 9.3. */
static void gimg_png_apply_filter(unsigned int type, unsigned char * raw,
    const unsigned char * prior, size_t row_bytes, unsigned int bpp) {
  if (type == 0) {
    return;
  }
  for (size_t i = row_bytes; i-- > 0;) {
    unsigned int pred = gimg_png_filter_prediction(type, raw, prior, i, bpp);
    raw[i] = (unsigned char)((unsigned int)raw[i] - pred);
  }
}

/**
 * Filter @a row_count consecutive rows laid out as a filter byte followed by
 * @a row_bytes of data, which is how both a whole non-interlaced image and one
 * Adam7 pass are stored. @a filter_choice is a GIMG_PNG_FILTER_* value.
 */
static void gimg_png_filter_rows(unsigned char * rows, size_t row_count,
    size_t row_bytes, unsigned int bpp, unsigned int filter_choice) {
  if (row_count == 0 || row_bytes == 0) {
    return;
  }
  size_t row_stride = 1u + row_bytes;
  for (size_t y = row_count; y-- > 0;) {
    unsigned char * row = rows + y * row_stride;
    // PNG 9.2: the row above the first one in a pass is treated as all zeroes.
    const unsigned char * prior =
        (y == 0) ? NULL : (rows + (y - 1u) * row_stride + 1u);
    unsigned int chosen = 0;
    if (filter_choice == GIMG_PNG_FILTER_ADAPTIVE) {
      unsigned long best = ULONG_MAX;
      for (unsigned int type = 0; type <= 4; type++) {
        unsigned long cost =
            gimg_png_filter_cost(type, row + 1, prior, row_bytes, bpp);
        if (cost < best) {
          best = cost;
          chosen = type;
        }
      }
    }
    else {
      chosen = filter_choice - 1u; // NONE == 1 maps to filter type 0.
    }
    gimg_png_apply_filter(chosen, row + 1, prior, row_bytes, bpp);
    row[0] = (unsigned char)chosen;
  }
}

/** Bytes per complete pixel, rounded up to one (PNG 9.2). */
static unsigned int gimg_png_save_bpp(uint8_t color_type, uint8_t bit_depth) {
  unsigned int channels;
  switch (color_type) {
  case 0:
  case 3:
    channels = 1u;
    break;
  case 2:
    channels = 3u;
    break;
  case 4:
    channels = 2u;
    break;
  case 6:
    channels = 4u;
    break;
  default:
    return 1u;
  }
  unsigned int bits = channels * (unsigned int)bit_depth;
  return (bits + 7u) / 8u;
}

/** Palette index for a raster pixel; false when no entry matches. PNG 11.2.2. */
static bool gimg_png_palette_index_at(const GIMG_Raster * raster,
    const gimg_png_doc_state_t * state, uint32_t x, uint32_t y,
    uint8_t * out_index);

/** Color-to-index map for a palette, built once per image. */
static void gimg_png_palette_lut_build(
    const gimg_png_doc_state_t * state, gimg_png_color_lut_t * lut);
static bool gimg_png_palette_index_lut(const GIMG_Raster * raster,
    const gimg_png_color_lut_t * lut, uint32_t x, uint32_t y,
    uint8_t * out_index);

/** One sample at a bit depth below 8 (palette index or grayscale level). */
static bool gimg_png_sub_byte_sample_at(const GIMG_Raster * raster,
    uint8_t color_type, uint8_t bit_depth, const gimg_png_doc_state_t * state,
    uint32_t x, uint32_t y, uint8_t * out_sample);

GIMG_NODISCARD static GIMG_Result gimg_png_raster_to_raw_rows(const GIMG_Raster * raster,
    uint8_t color_type, uint8_t bit_depth, const gimg_png_doc_state_t * state,
    unsigned char * raw, size_t raw_size, unsigned int filter_choice) {
  uint32_t w = gimg_raster_width(raster);
  uint32_t h = gimg_raster_height(raster);
  size_t row_bytes = gimg_png_row_bytes(color_type, bit_depth, w);
  if (row_bytes == 0) {
    return GIMG_ERR_FORMAT;
  }
  if (raw_size < (size_t)h * (1u + row_bytes)) {
    return GIMG_ERR_INTERNAL;
  }
  size_t stride = gimg_raster_stride_bytes(raster);
  const unsigned char * pixels =
      (const unsigned char *)gimg_raster_pixels_const(raster);
  const GIMG_Pixel_Format * src_fmt = gimg_raster_format(raster);
  bool gray_source =
      src_fmt && src_fmt->channel_model == GIMG_CHANNEL_GRAY;

  if (color_type == 3) {
    if (!state || !state->plte || state->plte_size == 0) {
      return GIMG_ERR_FORMAT;
    }
    // Built once for the whole image rather than once per pixel: this is the
    // inner loop of writing a palette image.
    gimg_png_color_lut_t lut;
    gimg_png_palette_lut_build(state, &lut);
    for (uint32_t y = 0; y < h; y++) {
      unsigned char * row = raw + (size_t)y * (1u + row_bytes);
      row[0] = 0;
      // PNG 7.2: at depth 1, 2 or 4 several indices share a byte, so the row
      // is row_bytes long and not w. Clear it first because packing writes
      // single samples into shared bytes and leaves the row's padding bits.
      memset(row + 1, 0, row_bytes);
      for (uint32_t x = 0; x < w; x++) {
        uint8_t index = 0;
        if (!gimg_png_palette_index_lut(raster, &lut, x, y, &index)) {
          return GIMG_ERR_UNSUPPORTED;
        }
        if (bit_depth < 8) {
          gimg_png_set_sample_bits(row + 1, x, bit_depth, index);
        }
        else {
          row[1u + (size_t)x] = (unsigned char)index;
        }
      }
    }
    gimg_png_filter_rows(raw, (size_t)h, row_bytes,
        gimg_png_save_bpp(color_type, bit_depth), filter_choice);
    return GIMG_OK;
  }

  for (uint32_t y = 0; y < h; y++) {
    unsigned char * row = raw + (size_t)y * (1u + row_bytes);
    row[0] = 0;
    const unsigned char * src = pixels + (size_t)y * stride;
    if (color_type == 0) {
      // The source is a GRAY raster, or an RGBA one whose color channels
      // agree - which is how a grayscale frame comes back when tRNS gave it an
      // alpha channel on the way in (PNG 11.3.2.1). Either way only the first
      // channel is written.
      if (bit_depth < 8) {
        // PNG 7.2: several samples to a byte, so the row is shorter than w and
        // the samples are placed by bit. Cleared first because packing writes
        // into shared bytes and leaves the row's padding bits.
        memset(row + 1, 0, row_bytes);
        for (uint32_t x = 0; x < w; x++) {
          uint8_t sample = 0;
          if (!gimg_png_sub_byte_sample_at(
                  raster, color_type, bit_depth, state, x, y, &sample)) {
            return GIMG_ERR_UNSUPPORTED;
          }
          gimg_png_set_sample_bits(row + 1, x, bit_depth, sample);
        }
        continue;
      }
      size_t src_pixel_bytes = gray_source ? (bit_depth == 8 ? 1u : 2u)
                                           : (bit_depth == 8 ? 4u : 8u);
      if (bit_depth == 8) {
        if (gray_source) {
          memcpy(row + 1, src, row_bytes);
        }
        else {
          for (uint32_t x = 0; x < w; x++) {
            row[1u + (size_t)x] = src[(size_t)x * src_pixel_bytes];
          }
        }
      }
      else {
        for (uint32_t x = 0; x < w; x++) {
          const unsigned char * p = src + (size_t)x * src_pixel_bytes;
          gimg_png_write_be16(
              row + 1 + (size_t)x * 2u, gimg_png_ld16(p + 0));
        }
      }
    }
    else if (color_type == 2) {
      if (bit_depth == 8) {
        for (uint32_t x = 0; x < w; x++) {
          row[1u + (size_t)x * 3u + 0u] = src[0];
          row[1u + (size_t)x * 3u + 1u] = src[1];
          row[1u + (size_t)x * 3u + 2u] = src[2];
          src += 4;
        }
      }
      else {
        for (uint32_t x = 0; x < w; x++) {
          gimg_png_write_be16(row + 1 + 6u * (size_t)x + 0u,
              gimg_png_ld16(src + 0));
          gimg_png_write_be16(row + 1 + 6u * (size_t)x + 2u,
              gimg_png_ld16(src + 2));
          gimg_png_write_be16(row + 1 + 6u * (size_t)x + 4u,
              gimg_png_ld16(src + 4));
          src += 8;
        }
      }
    }
    else if (color_type == 4) {
      if (bit_depth == 8) {
        for (uint32_t x = 0; x < w; x++) {
          row[1u + (size_t)x * 2u + 0u] = src[0];
          row[1u + (size_t)x * 2u + 1u] = src[3];
          src += 4;
        }
      }
      else {
        for (uint32_t x = 0; x < w; x++) {
          gimg_png_write_be16(row + 1 + 4u * (size_t)x + 0u,
              gimg_png_ld16(src + 0));
          gimg_png_write_be16(row + 1 + 4u * (size_t)x + 2u,
              gimg_png_ld16(src + 6));
          src += 8;
        }
      }
    }
    else if (color_type == 6) {
      if (bit_depth == 8) {
        memcpy(row + 1, src, row_bytes);
      }
      else {
        for (uint32_t x = 0; x < w; x++) {
          gimg_png_write_be16(row + 1 + 8u * (size_t)x + 0u,
              gimg_png_ld16(src + 0));
          gimg_png_write_be16(row + 1 + 8u * (size_t)x + 2u,
              gimg_png_ld16(src + 2));
          gimg_png_write_be16(row + 1 + 8u * (size_t)x + 4u,
              gimg_png_ld16(src + 4));
          gimg_png_write_be16(row + 1 + 8u * (size_t)x + 6u,
              gimg_png_ld16(src + 6));
          src += 8;
        }
      }
    }
  }
  gimg_png_filter_rows(raw, (size_t)h, row_bytes,
      gimg_png_save_bpp(color_type, bit_depth), filter_choice);
  return GIMG_OK;
}

/**
 * Write one pixel from raster at (x,y) to dest in PNG sample order (BE for
 * 16-bit). Returns number of bytes written (1/2 for gray, 1 for palette, 4/8
 * for RGBA).
 */
/**
 * Build the color-to-index map for a palette.
 *
 * PNG 11.3.2.1: tRNS gives the alpha of the leading entries and every entry
 * past its end is opaque, so an entry's color is its RGB together with that
 * alpha - two entries with the same RGB and different alpha are different
 * colors, and a pixel matches only one of them.
 *
 * A palette may legitimately hold the same color twice. The first index wins,
 * which is what a linear scan did as well.
 */
static void gimg_png_palette_lut_build(
    const gimg_png_doc_state_t * state, gimg_png_color_lut_t * lut) {
  gimg_png_lut_init(lut);
  if (!state || !state->plte || state->plte_size == 0) {
    return;
  }
  size_t entries = state->plte_size / 3u;
  if (entries > GIMG_PNG_PLTE_MAX_ENTRIES) {
    entries = GIMG_PNG_PLTE_MAX_ENTRIES;
  }
  size_t trns_count = state->trns ? state->trns_size : 0;
  for (size_t i = 0; i < entries; i++) {
    unsigned char rgba[4] = {state->plte[i * 3u], state->plte[i * 3u + 1u],
        state->plte[i * 3u + 2u],
        (i < trns_count) ? state->trns[i] : (unsigned char)255};
    (void)gimg_png_lut_put(lut, gimg_png_rgba_key(rgba), (uint8_t)i);
  }
}

/** One pixel's palette index, through a map built by the caller. */
static bool gimg_png_palette_index_lut(const GIMG_Raster * raster,
    const gimg_png_color_lut_t * lut, uint32_t x, uint32_t y,
    uint8_t * out_index) {
  size_t stride = gimg_raster_stride_bytes(raster);
  const unsigned char * pixels =
      (const unsigned char *)gimg_raster_pixels_const(raster);
  return gimg_png_lut_get(
      lut, gimg_png_rgba_key(pixels + (size_t)y * stride + (size_t)x * 4u),
      out_index);
}

static bool gimg_png_palette_index_at(const GIMG_Raster * raster,
    const gimg_png_doc_state_t * state, uint32_t x, uint32_t y,
    uint8_t * out_index) {
  if (!state || !state->plte || state->plte_size == 0) {
    return false;
  }
  gimg_png_color_lut_t lut;
  gimg_png_palette_lut_build(state, &lut);
  return gimg_png_palette_index_lut(raster, &lut, x, y, out_index);
}

/**
 * Sample value for one pixel at a bit depth below 8: a palette index for
 * color type 3, or a grayscale level for color type 0, rescaled from the
 * raster's 8 bits by the inverse of the rescaling decode applies (PNG 13.12).
 * Returns false when no palette entry matches the pixel.
 */
static bool gimg_png_sub_byte_sample_at(const GIMG_Raster * raster,
    uint8_t color_type, uint8_t bit_depth, const gimg_png_doc_state_t * state,
    uint32_t x, uint32_t y, uint8_t * out_sample) {
  if (color_type == 3) {
    return gimg_png_palette_index_at(raster, state, x, y, out_sample);
  }
  if (color_type != 0) {
    return false;
  }
  size_t stride = gimg_raster_stride_bytes(raster);
  const unsigned char * pixels =
      (const unsigned char *)gimg_raster_pixels_const(raster);
  unsigned int gray = pixels[(size_t)y * stride + (size_t)x];
  unsigned int max_val = (1u << bit_depth) - 1u;
  *out_sample = (uint8_t)((gray * max_val + 127u) / 255u);
  return true;
}

static size_t gimg_png_write_pixel_at(const GIMG_Raster * raster,
    uint8_t color_type, uint8_t bit_depth, const gimg_png_doc_state_t * state,
    uint32_t x, uint32_t y, unsigned char * dest) {
  size_t stride = gimg_raster_stride_bytes(raster);
  const unsigned char * pixels =
      (const unsigned char *)gimg_raster_pixels_const(raster);
  const unsigned char * src = pixels + (size_t)y * stride;

  if (color_type == 3) {
    uint8_t index = 0;
    if (!gimg_png_palette_index_at(raster, state, x, y, &index)) {
      return 0;  // no palette match
    }
    dest[0] = (unsigned char)index;
    return 1;
  }

  if (color_type == 0) {
    // As in the non-interlaced filler: the source may be GRAY, or RGBA whose
    // color channels agree because tRNS gave the frame an alpha channel.
    const GIMG_Pixel_Format * src_fmt = gimg_raster_format(raster);
    bool gray_source = src_fmt && src_fmt->channel_model == GIMG_CHANNEL_GRAY;
    size_t src_pixel_bytes = gray_source ? (bit_depth == 8 ? 1u : 2u)
                                         : (bit_depth == 8 ? 4u : 8u);
    const unsigned char * p = src + (size_t)x * src_pixel_bytes;
    if (bit_depth == 8) {
      dest[0] = p[0];
      return 1;
    }
    gimg_png_write_be16(dest, gimg_png_ld16(p + 0));
    return 2;
  }
  if (color_type == 2) {
    const unsigned char * p = src + (size_t)x * (bit_depth == 8 ? 4u : 8u);
    if (bit_depth == 8) {
      dest[0] = p[0];
      dest[1] = p[1];
      dest[2] = p[2];
      return 3;
    }
    gimg_png_write_be16(dest + 0, gimg_png_ld16(p + 0));
    gimg_png_write_be16(dest + 2, gimg_png_ld16(p + 2));
    gimg_png_write_be16(dest + 4, gimg_png_ld16(p + 4));
    return 6;
  }
  if (color_type == 4) {
    const unsigned char * p = src + (size_t)x * (bit_depth == 8 ? 4u : 8u);
    if (bit_depth == 8) {
      dest[0] = p[0];
      dest[1] = p[3];
      return 2;
    }
    gimg_png_write_be16(dest + 0, gimg_png_ld16(p + 0));
    gimg_png_write_be16(dest + 2, gimg_png_ld16(p + 6));
    return 4;
  }
  if (color_type == 6) {
    if (bit_depth == 8) {
      memcpy(dest, src + (size_t)x * 4u, 4);
      return 4;
    }
    const unsigned char * p = src + (size_t)x * 8u;
    gimg_png_write_be16(dest + 0, gimg_png_ld16(p + 0));
    gimg_png_write_be16(dest + 2, gimg_png_ld16(p + 2));
    gimg_png_write_be16(dest + 4, gimg_png_ld16(p + 4));
    gimg_png_write_be16(dest + 6, gimg_png_ld16(p + 6));
    return 8;
  }
  return 0;
}

/** Fill raw buffer with Adam7 pass-ordered rows (filter byte + row per pass
 * row). */
GIMG_NODISCARD static GIMG_Result gimg_png_raster_to_raw_rows_adam7(const GIMG_Raster * raster,
    uint8_t color_type, uint8_t bit_depth, const gimg_png_doc_state_t * state,
    unsigned char * raw, size_t raw_size, unsigned int filter_choice) {
  uint32_t w = gimg_raster_width(raster);
  uint32_t h = gimg_raster_height(raster);
  size_t expected = 0;
  if (!gimg_png_adam7_raw_size(w, h, color_type, bit_depth, &expected)) {
    return GIMG_ERR_LIMIT;
  }
  if (raw_size < expected) {
    return GIMG_ERR_INTERNAL;
  }
  size_t raw_off = 0;
  for (int pass = 0; pass < 7; pass++) {
    uint32_t pw = 0;
    uint32_t ph = 0;
    gimg_png_adam7_pass_dims(w, h, (unsigned int)pass, &pw, &ph);
    if (pw == 0 || ph == 0) {
      continue;
    }
    const gimg_png_adam7_pass_t * ap = &gimg_png_adam7_passes[pass];

    // Each pass is its own image as far as PNG 7.2 is concerned: pw pixels a
    // row, padded to a whole byte independently of the other passes.
    size_t pass_row_bytes = gimg_png_row_bytes(color_type, bit_depth, pw);
    if (pass_row_bytes == 0) {
      return GIMG_ERR_FORMAT;
    }
    size_t pass_start = raw_off;
    for (uint32_t j = 0; j < ph; j++) {
      unsigned char * row = raw + raw_off;
      row[0] = 0;  // filter byte
      memset(row + 1, 0, pass_row_bytes);
      uint32_t y = ap->y_offset + j * ap->y_step;
      size_t off = 0;
      for (uint32_t i = 0; i < pw; i++) {
        uint32_t x = ap->x_offset + i * ap->x_step;
        if (bit_depth < 8) {
          uint8_t sample = 0;
          if (!gimg_png_sub_byte_sample_at(
                  raster, color_type, bit_depth, state, x, y, &sample)) {
            return GIMG_ERR_UNSUPPORTED;
          }
          // The sample's place in the pass row is i, not x: the pass is
          // packed densely and only scattered to x on decode.
          gimg_png_set_sample_bits(row + 1, i, bit_depth, sample);
        }
        else {
          size_t n = gimg_png_write_pixel_at(
              raster, color_type, bit_depth, state, x, y, row + 1 + off);
          if (n == 0) {
            return GIMG_ERR_UNSUPPORTED;
          }
          off += n;
        }
      }
      raw_off += 1u + pass_row_bytes;
    }
    // PNG 9.2: each pass is filtered as its own image, so the row above the
    // first row of a pass is all zeroes rather than the last row of the
    // previous pass.
    gimg_png_filter_rows(raw + pass_start, (size_t)ph, pass_row_bytes,
        gimg_png_save_bpp(color_type, bit_depth), filter_choice);
  }
  return GIMG_OK;
}


/** A PNG chunk of @p size payload bytes, counted into the report. */
GIMG_NODISCARD static GIMG_Result gimg_png_color_chunk(GIMG_Stream * stream,
    gimg_png_chunk_type_t type, const unsigned char * payload, size_t size,
    GIMG_Save_Report * report) {
  const GIMG_Result r = gimg_png_write_chunk(stream, type, payload, size);
  if (r == GIMG_OK) {
    report->bytes_written += 8 + size + 4;
  }
  return r;
}

/** The decoding exponent gAMA would hold for @p info; 0 for none. Linear is
 * a gamma of 1. */
static double png_gama_of(const GCOL_Color_Info * info) {
  return info->transfer == GCOL_TRANSFER_LINEAR ? 1.0
      : info->transfer == GCOL_TRANSFER_GAMMA   ? info->gamma_value
                                                : 0.0;
}

/** cHRM for @p gamut: white, then red, green and blue, each x and y times
 * 100000 (11.3.2.1). */
GIMG_NODISCARD static GIMG_Result gimg_png_write_chrm(GIMG_Stream * stream,
    const GCOL_Gamut * gamut, GIMG_Save_Report * report) {
  const double coord[8] = {gamut->white.x, gamut->white.y, gamut->red.x,
      gamut->red.y, gamut->green.x, gamut->green.y, gamut->blue.x,
      gamut->blue.y};
  unsigned char chrm[32];
  for (unsigned int i = 0; i < 8; i++) {
    double scaled = (coord[i] * GIMG_PNG_cHRM_SCALE) + 0.5;
    // cHRM is unsigned, so a coordinate outside 0..1 has nowhere to go; it
    // is clamped rather than wrapped. The setter refuses a y not above zero,
    // and gimg_png_chrm_states() keeps a negative x from reaching here.
    uint32_t v =
        (scaled > 0.0 && scaled <= 4294967295.0) ? (uint32_t)scaled : 0u;
    chrm[i * 4] = (unsigned char)(v >> 24);
    chrm[(i * 4) + 1] = (unsigned char)(v >> 16);
    chrm[(i * 4) + 2] = (unsigned char)(v >> 8);
    chrm[(i * 4) + 3] = (unsigned char)(v & 0xFFu);
  }
  return gimg_png_color_chunk(stream, GIMG_PNG_cHRM, chrm, sizeof(chrm), report);
}

/** Whether cHRM can state @p gamut: every coordinate inside what four
 * unsigned bytes of x 100000 hold. */
static bool gimg_png_chrm_states(const GCOL_Gamut * gamut) {
  const double coord[8] = {gamut->white.x, gamut->white.y, gamut->red.x,
      gamut->red.y, gamut->green.x, gamut->green.y, gamut->blue.x,
      gamut->blue.y};
  for (unsigned int i = 0; i < 8; i++) {
    if (!(coord[i] >= 0.0 && coord[i] <= 42949.0)) {
      return false;
    }
  }
  return true;
}

/**
 * The cICP that gimg_png_write_color_from_info() writes for @p info, if it
 * writes one: for a model cHRM and gAMA cannot state and H.273 names.
 */
static bool png_cicp_for(const GCOL_Color_Info * info, unsigned char out[4]) {
  if (gimg_color_is_srgb(info) || (info->icc_bytes && info->icc_size > 0) ||
      !gimg_color_states_model(info)) {
    return false;
  }
  GCOL_Gamut gamut;
  const bool chrm =
      gimg_color_stated_gamut(info, &gamut) && gimg_png_chrm_states(&gamut);
  const double gamma = png_gama_of(info);
  const bool gama = gamma > 0.0 && gimg_color_gamma_usable(gamma);
  const bool gamut_said =
      chrm || (!info->primaries_stated && !info->white_stated);
  const bool curve_said = gama || info->transfer == GCOL_TRANSFER_UNKNOWN;
  // cICP has the gamut and the curve from the code points, so it is written
  // only when they name what the raster states.
  unsigned primaries = 0, transfer = 0;
  if ((gamut_said && curve_said) ||
      !gcol_color_info_to_cicp(info, &primaries, &transfer)) {
    return false;
  }
  // Matrix 0 (RGB) and full range, the only values 11.3.2.6 allows an image
  // of this library's to carry.
  out[0] = (unsigned char)primaries;
  out[1] = (unsigned char)transfer;
  out[2] = 0u;
  out[3] = 1u;
  return true;
}

/** gAMA for a decoding exponent @p gamma, which the chunk holds as its
 * reciprocal times 100000 (11.3.2.2; see the reader). */
GIMG_NODISCARD static GIMG_Result gimg_png_write_gama(GIMG_Stream * stream,
    double gamma, GIMG_Save_Report * report) {
  const double scaled = ((double)GIMG_PNG_GAMA_SCALE / gamma) + 0.5;
  const uint32_t gama_val = (uint32_t)scaled;
  unsigned char gama[4];
  gama[0] = (unsigned char)(gama_val >> 24);
  gama[1] = (unsigned char)(gama_val >> 16);
  gama[2] = (unsigned char)(gama_val >> 8);
  gama[3] = (unsigned char)(gama_val & 0xFFu);
  return gimg_png_color_chunk(stream, GIMG_PNG_gAMA, gama, 4, report);
}

/** gAMA's value for an sRGB image, PNG 11.3.2.5 Table 17 (1/2.2 x 100000). */
#define GIMG_PNG_SRGB_GAMA_VALUE 45455u

/** cHRM's values for an sRGB image, PNG 11.3.2.5 Table 17, in the chunk's
 * order: white x, y, then red, green and blue, each x and y times 100000. */
static const uint32_t gimg_png_srgb_chrm_values[8] = {
    31270u, 32900u, 64000u, 33000u, 30000u, 60000u, 15000u, 6000u};

/**
 * The sRGB chunk with @p intent, then the gAMA and the cHRM that PNG Third
 * Edition 11.3.2.5 recommends beside it "for compatibility with decoders that
 * do not use the sRGB chunk", holding exactly the values of its Table 17
 * ("Only the following values shall be used"): gAMA 45455, cHRM 31270 32900
 * 64000 33000 30000 60000 15000 6000. They are the constants, not the
 * raster's own coordinates, which gimg_color_is_srgb() lets differ from
 * sRGB's by up to 0.001.
 *
 * A decoder that reads sRGB ignores both (11.3.2, Table 1), and one that
 * lets them speak over the chunk (ImageMagick; this library's
 * GIMG_PNG_SRGB_CHRM_GAMA_APPLY) finds them agreeing with it, so every
 * reader reaches the whole of sRGB. Until 2026-11-30 the sRGB chunk was
 * written alone, and a reader that does not use it - one that knows only
 * gAMA and cHRM - was told nothing about the image's color.
 */
GIMG_NODISCARD static GIMG_Result gimg_png_write_srgb(GIMG_Stream * stream,
    unsigned int intent, GIMG_Save_Report * report) {
  const unsigned char srgb_byte = (unsigned char)(intent & 3u);
  GIMG_Result r =
      gimg_png_color_chunk(stream, GIMG_PNG_sRGB, &srgb_byte, 1, report);
  if (r != GIMG_OK) {
    return r;
  }
  const unsigned char gama[4] = {
      (unsigned char)(GIMG_PNG_SRGB_GAMA_VALUE >> 24),
      (unsigned char)(GIMG_PNG_SRGB_GAMA_VALUE >> 16),
      (unsigned char)(GIMG_PNG_SRGB_GAMA_VALUE >> 8),
      (unsigned char)(GIMG_PNG_SRGB_GAMA_VALUE & 0xFFu)};
  r = gimg_png_color_chunk(stream, GIMG_PNG_gAMA, gama, sizeof(gama), report);
  if (r != GIMG_OK) {
    return r;
  }
  unsigned char chrm[32];
  for (unsigned int i = 0; i < 8; i++) {
    const uint32_t v = gimg_png_srgb_chrm_values[i];
    chrm[i * 4] = (unsigned char)(v >> 24);
    chrm[(i * 4) + 1] = (unsigned char)(v >> 16);
    chrm[(i * 4) + 2] = (unsigned char)(v >> 8);
    chrm[(i * 4) + 3] = (unsigned char)(v & 0xFFu);
  }
  return gimg_png_color_chunk(stream, GIMG_PNG_cHRM, chrm, sizeof(chrm), report);
}

/** iCCP for @p icc_size bytes of profile at @p icc_bytes. */
GIMG_NODISCARD static GIMG_Result gimg_png_write_iccp(GIMG_Stream * stream,
    const void * icc_bytes, size_t icc_size, const GIMG_Allocator * alloc,
    GIMG_Save_Report * report) {
  GIMG_Result r = GIMG_OK;
  // iCCP is "ICC Profile\0", a compression-method byte, then the profile
  // as a zlib stream (PNG 11.3.3.3).  Encoded straight into place after
  // that 13-byte prefix, so the container never has to be assembled by
  // hand.
  size_t icc_prefix = 13;  // "ICC Profile" + NUL + compression method
  size_t icc_cap = icc_size +
      (icc_size / 2) + 64 + GIMG_PNG_ZLIB_MIN_BYTES;
  //
  // Every step either writes the chunk or fails the save: a profile left out
  // because a buffer or the compressor's state could not be had would be a
  // file that silently lost its colour space.
  unsigned char * iccp_buf = (unsigned char *)gimg_malloc(
      alloc, icc_prefix + icc_cap);
  if (!iccp_buf) {
    return GIMG_ERR_OOM;
  }
  memcpy(iccp_buf, "ICC Profile", 11);
  iccp_buf[11] = 0;
  iccp_buf[12] = 0;  // compression method: zlib, the only one PNG has
  // The compressor's own blocks come from the save's allocator
  // (gcomp_alloc_internal.h).
  gimg_gcomp_t g;
  gcomp_status_t gs = GCOMP_OK;
  size_t icc_len = 0;
  GIMG_Result gr = gimg_gcomp_open(&g, alloc, "zlib");
  if (gr == GIMG_OK) {
    gcomp_options_t * gopts_icc = NULL;
    gr = gimg_gcomp_options(&g, &gopts_icc);
    if (gr == GIMG_OK) {
      gs = gcomp_encode_buffer(g.registry, "zlib", gopts_icc,
          (const unsigned char *)icc_bytes, icc_size,
          iccp_buf + icc_prefix, icc_cap, &icc_len);
      gcomp_options_destroy(gopts_icc);
      // A profile compressed less well for want of memory is not the
      // chunk this save writes when nothing fails (gimg_gcomp_refused()).
      gr = gimg_gcomp_refused(&g, gr);
    }
    gimg_gcomp_close(&g);
  }
  if (gr != GIMG_OK) {
    gs = gr == GIMG_ERR_OOM ? GCOMP_ERR_MEMORY : GCOMP_ERR_INTERNAL;
  }
  if (gs != GCOMP_OK || icc_len == 0) {
    gimg_free(alloc, iccp_buf);
    // The buffer is the size deflate needs for any input, so a refusal is
    // the compressor's memory, or a defect.
    return gs == GCOMP_ERR_MEMORY ? GIMG_ERR_OOM
        : gs == GCOMP_ERR_LIMIT  ? GIMG_ERR_LIMIT
                                 : GIMG_ERR_INTERNAL;
  }
  r = gimg_png_write_chunk(
      stream, GIMG_PNG_iCCP, iccp_buf, icc_prefix + icc_len);
  gimg_free(alloc, iccp_buf);
  if (r != GIMG_OK) {
    return r;
  }
  report->bytes_written += 8 + (icc_prefix + icc_len) + 4;
  return r;
}

/** The sentence for a description a PNG states in part or not at all. */
#define GIMG_PNG_COLOR_DROPPED                                                \
  "Color description dropped: a PNG states a gamut as cHRM (primaries and a " \
  "white point) or as cICP (a gamut H.273 names), a transfer function as "   \
  "gAMA (a power curve) or cICP (a curve H.273 names), or the whole as an "  \
  "ICC profile, and none of these could state all the raster says"

/**
 * Write the color chunks that the raster's GCOL_Color_Info calls for, and
 * report what none of them can state.
 *
 * Every chunk written says what the raster says, and nothing it does not:
 *
 * - **sRGB** only for the whole of sRGB (gimg_color_is_srgb()): the chunk
 *   asserts IEC 61966-2-1's primaries, white and curve (11.3.2.5). It used to
 *   be written for any raster whose transfer was sRGB's, so a Display P3 or
 *   BT.2020 raster - Display P3's own transfer is the sRGB curve - was saved
 *   as sRGB and read back as sRGB, without a word. Beside it go the gAMA and
 *   cHRM 11.3.2.5 recommends, with Table 17's values (gimg_png_write_srgb()).
 * - **iCCP** for a profile the raster carries: the profile is the statement.
 * - **cHRM and gAMA** when together they state everything (12.2: an encoder
 *   that knows the primaries is "strongly encouraged" to write cHRM, so it is
 *   written for sRGB's primaries too, which used to be left to a reader's
 *   assumption and read back as no gamut at all; a gamma is a power curve).
 * - **cICP** (PNG Third Edition 11.3.2.6, the highest-precedence colour chunk)
 *   when H.273 code points name the gamut and the curve
 *   (gcol_color_info_to_cicp()): Display P3 or BT.2020 with the sRGB curve,
 *   PQ, HLG. Beside it go the chunks a reader without cICP falls back to, which
 *   11.3.2.6 ranks below it: cHRM for the gamut, and for the sRGB curve the
 *   gAMA 45455 that 11.3.2.5 Table 17 gives that curve.
 * - **iCCP** synthesized (gimg_color_icc_synthesize()) for a model no chunk
 *   names but libs/color can build a profile for: an RGB profile, or for a
 *   gray image a gray one, with cHRM beside it for primaries it cannot hold.
 * - Otherwise what can be said (cHRM, gAMA) and one warning, under the ICC
 *   profile row of the save report, for the rest.
 *
 * At most one of sRGB and iCCP is written (11.3.2.3: "at most one embedded
 * profile", unless cICP is present). Wanted twice: for
 * GIMG_META_KEEP_COMMON_ONLY, which writes nothing else, and as the fallback
 * for the other policies when the document has no colour chunks of its own.
 *
 * @param stream Destination.
 * @param info The raster's color info.
 * @param color_type The IHDR colour type, which says whether a built profile
 *   is gray (types 0 and 4) or RGB (2, 3 and 6), as 11.3.2.3 requires.
 * @param alloc Allocator for the iCCP compression buffer and a built profile.
 * @param report Byte count is added to.
 * @return GIMG_OK, or a write error.
 */
GIMG_NODISCARD static GIMG_Result gimg_png_write_color_from_info(
    GIMG_Stream * stream, const GCOL_Color_Info * info, uint8_t color_type,
    const GIMG_Allocator * alloc, GIMG_Save_Report * report) {
  if (gimg_color_is_srgb(info)) {
    return gimg_png_write_srgb(stream, (unsigned int)info->intent, report);
  }
  if (info->icc_bytes && info->icc_size > 0) {
    return gimg_png_write_iccp(
        stream, info->icc_bytes, info->icc_size, alloc, report);
  }
  if (!gimg_color_states_model(info)) {
    return GIMG_OK;
  }

  GCOL_Gamut gamut;
  const bool chrm =
      gimg_color_stated_gamut(info, &gamut) && gimg_png_chrm_states(&gamut);
  // A gamma outside 0.01 to 100 is one the reader leaves out (libpng applies
  // none there); the setter refuses one, so this is defence. Linear is a
  // gamma of 1.
  const double gamma = png_gama_of(info);
  const bool gama = gamma > 0.0 && gimg_color_gamma_usable(gamma);
  const bool gamut_said = chrm || (!info->primaries_stated && !info->white_stated);
  const bool curve_said = gama || info->transfer == GCOL_TRANSFER_UNKNOWN;

  GIMG_Result r = GIMG_OK;
  unsigned char cicp[GIMG_PNG_cICP_LEN];
  if (gamut_said && curve_said) {
    // The classic pair states it all.
  }
  else if (png_cicp_for(info, cicp)) {
    r = gimg_png_color_chunk(stream, GIMG_PNG_cICP, cicp, sizeof(cicp), report);
    if (r == GIMG_OK && chrm) {
      r = gimg_png_write_chrm(stream, &gamut, report);
    }
    if (r == GIMG_OK && info->transfer == GCOL_TRANSFER_SRGB) {
      // 11.3.2.5 Table 17: the gAMA an sRGB-encoded image carries for a
      // reader that does not act on the chunk above it.
      r = gimg_png_write_gama(stream, 1.0 / 0.45455, report);
    }
    else if (r == GIMG_OK && gama) {
      r = gimg_png_write_gama(stream, gamma, report);
    }
    return r;
  }
  else {
    // 11.3.2.3: an iCCP profile is in the image's color space, so a gray
    // image (types 0 and 4) takes a gray profile.
    const bool gray = color_type == 0u || color_type == 4u;
    void * built = NULL;
    size_t built_size = 0;
    r = gimg_color_icc_synthesize(alloc, info, gray, &built, &built_size);
    if (r != GIMG_OK) {
      return r;
    }
    if (built) {
      r = gimg_png_write_iccp(stream, built, built_size, alloc, report);
      gimg_free(alloc, built);
      // A gray profile states no primaries, and a reader that acts on iCCP
      // passes over cHRM (4.3): cHRM holds them for one that does not, and
      // they are reported as not carried.
      if (r == GIMG_OK && gray && info->primaries_stated) {
        if (chrm) {
          r = gimg_png_write_chrm(stream, &gamut, report);
        }
        gimg_save_loss_note_reason(GIMG_LOSS_ICC, GIMG_PNG_COLOR_DROPPED);
      }
      return r;
    }
  }

  if (chrm) {
    r = gimg_png_write_chrm(stream, &gamut, report);
  }
  if (r == GIMG_OK && gama) {
    r = gimg_png_write_gama(stream, gamma, report);
  }
  if (r == GIMG_OK && !(gamut_said && curve_said)) {
    // Something the raster states went into no chunk.
    gimg_save_loss_note_reason(GIMG_LOSS_ICC, GIMG_PNG_COLOR_DROPPED);
  }
  return r;
}

/**
 * Whether every pixel of @a raster is an entry of @a state's palette.
 *
 * A palette only stores an image if each of its pixels names an entry; the
 * writer has no other way to turn a color into an index, and inventing one
 * would be quantization (11.2.2).  Asking first is what lets the caller fall
 * back to a palette of its own, or to truecolor, instead of encoding until a
 * pixel fails.
 *
 * The map is built once and used for the whole raster, as the encoder does.
 */
static bool gimg_png_raster_fits_palette(const GIMG_Raster * raster,
    const gimg_png_doc_state_t * state) {
  if (!raster || !state || !state->plte || state->plte_size == 0) {
    return false;
  }
  const GIMG_Pixel_Format * fmt = gimg_raster_format(raster);
  if (!fmt || fmt->channel_model != GIMG_CHANNEL_RGBA ||
      fmt->channel_count != 4 || fmt->bits_per_channel[0] != 8) {
    return false;
  }
  gimg_png_color_lut_t lut;
  gimg_png_palette_lut_build(state, &lut);
  uint32_t w = gimg_raster_width(raster);
  uint32_t h = gimg_raster_height(raster);
  for (uint32_t y = 0; y < h; y++) {
    for (uint32_t x = 0; x < w; x++) {
      uint8_t index = 0;
      if (!gimg_png_palette_index_lut(raster, &lut, x, y, &index)) {
        return false;
      }
    }
  }
  return true;
}

/**
 * Which items of a document are the animation's frames, and which its static
 * image that is not one (GIMG_ITEM_STATIC_IMAGE).
 */
typedef struct {
  size_t frames;     ///< How many frames the file has.
  size_t first;      ///< The item of the first frame.
  size_t still;      ///< The static image's item, or SIZE_MAX for none.
  /** The raster the static image is written from; NULL for none. */
  const GIMG_Raster * still_raster;
} gimg_png_roles_t;

/** Sort @p doc's items: the first static image item beside at least one other
 * item is the file's IDAT image, and every item that is not of that role is a
 * frame.  A document of static images alone has frames and no static image. */
static void gimg_png_roles_of(const GIMG_Doc * doc, gimg_png_roles_t * out) {
  const size_t count = gimg_doc_item_count(doc);
  memset(out, 0, sizeof(*out));
  out->still = SIZE_MAX;
  out->first = SIZE_MAX;
  for (size_t i = 0; i < count; i++) {
    if (gimg_item_role(gimg_doc_item((GIMG_Doc *)doc, i)) ==
        GIMG_ITEM_STATIC_IMAGE) {
      if (out->still == SIZE_MAX) {
        out->still = i;
      }
    }
    else {
      if (out->first == SIZE_MAX) {
        out->first = i;
      }
      out->frames++;
    }
  }
  if (out->first == SIZE_MAX) {
    out->first = 0u;
    out->still = SIZE_MAX;
    out->frames = count;
  }
}

/** Whether item @p i is written as a frame. */
static bool gimg_png_is_frame(
    const GIMG_Doc * doc, const gimg_png_roles_t * roles, size_t i) {
  return roles->still == SIZE_MAX ||
      gimg_item_role(gimg_doc_item((GIMG_Doc *)doc, i)) !=
          GIMG_ITEM_STATIC_IMAGE;
}

/** Whether item @p i's data is written at all: a frame, or the static image. */
static bool gimg_png_is_written(
    const GIMG_Doc * doc, const gimg_png_roles_t * roles, size_t i) {
  return i == roles->still || gimg_png_is_frame(doc, roles, i);
}

/**
 * The color type for an APNG whose frames are RGBA at @p bit_depth, from
 * every frame and not frame 0 alone: one IHDR governs them all, and one tRNS.
 * Frame 0 is @p frame0; the rest are the document's items, decoded where no
 * raster is attached (their reading of a decode that gives nothing is the
 * frame loop's). A frame of another format is left for the frame loop to
 * refuse. Until 2026-11-30 frame 0 decided alone, so a later frame with
 * transparency where frame 0 had none was written without it, and one that
 * needed another color type refused the save.
 */
GIMG_NODISCARD static GIMG_Result gimg_png_doc_rgba_color_type(
    const GIMG_Doc * doc, const gimg_png_roles_t * roles,
    const GIMG_Raster * frame0,
    const gimg_png_doc_state_t * state, uint8_t bit_depth,
    uint8_t * out_color_type, unsigned char * out_trns,
    size_t * out_trns_size) {
  const GIMG_Pixel_Format * f0 = gimg_raster_format(frame0);
  const size_t count = gimg_doc_item_count(doc);
  gimg_png_alpha_survey_t survey;
  gimg_png_survey_init(&survey);
  bool key_clear = true;
  // Two passes over the frames: the survey, and when it found one
  // transparent colour, whether any opaque pixel of any frame has it.
  for (int pass = 0; pass < 2; pass++) {
    if (pass == 1 && survey.alpha != 1) {
      break;
    }
    for (size_t i = 0; i < count && key_clear; i++) {
      GIMG_Raster * owned = NULL;
      const GIMG_Raster * r = frame0;
      if (!gimg_png_is_written(doc, roles, i)) {
        continue;
      }
      if (i == roles->still) {
        r = roles->still_raster;
      }
      else if (i != roles->first) {
        GIMG_Item * item = gimg_doc_item((GIMG_Doc *)doc, i);
        if (!item) {
          return GIMG_ERR_INTERNAL;
        }
        r = gimg_item_raster(item);
        if (!r) {
          const GIMG_Result dr = gimg_item_decode(item, NULL, &owned);
          if (dr != GIMG_OK) {
            return dr;
          }
          if (!owned) {
            return GIMG_ERR_INTERNAL; // A decode that succeeds returns one.
          }
          r = owned;
        }
      }
      const GIMG_Pixel_Format * f = gimg_raster_format(r);
      const bool same = f && f->channel_model == f0->channel_model &&
          f->channel_count == f0->channel_count &&
          f->bits_per_channel[0] == f0->bits_per_channel[0] &&
          f->layout == f0->layout &&
          gimg_raster_width(r) == gimg_raster_width(frame0) &&
          gimg_raster_height(r) == gimg_raster_height(frame0);
      if (same) {
        if (pass == 0) {
          gimg_png_survey_add(&survey, r, bit_depth);
        }
        else {
          key_clear = gimg_png_key_clear(r, bit_depth, survey.key);
        }
      }
      gimg_raster_destroy(owned);
    }
  }
  *out_color_type = gimg_png_rgba_color_type(
      &survey, key_clear, state, bit_depth, out_trns, out_trns_size);
  return GIMG_OK;
}

/**
 * Whether the palette the file arrived with still describes every frame.
 *
 * Frame 0 is passed in because the caller already holds it; the rest are asked
 * of the document. A frame that will not decode fails the save here with the
 * decode's own result, as the frame loop would: taken for a frame that does
 * not fit, an allocation that failed was refused under GIMG_PNG_PALETTE_KEEP
 * as an image that had left its palette, and under the other settings turned
 * the file into truecolor when the frame loop's second decode succeeded.
 * *out_fits is set only when this returns GIMG_OK.
 *
 * An animation has to ask about all of its frames, and for a reason that has
 * nothing to do with editing: an APNG frame is composited onto the canvas
 * before it becomes a raster, and compositing a partly transparent palette
 * entry over another one produces a color that is in no palette.  So a
 * perfectly good color-type-3 APNG can have frames its own PLTE cannot spell,
 * and a writer that assumed otherwise could not save a file it had just read.
 */
GIMG_NODISCARD static GIMG_Result gimg_png_doc_fits_palette(const GIMG_Doc * doc,
    const gimg_png_roles_t * roles, const GIMG_Raster * frame0,
    const gimg_png_doc_state_t * state, bool * out_fits) {
  *out_fits = false;
  if (!gimg_png_raster_fits_palette(frame0, state) ||
      (roles->still_raster &&
          !gimg_png_raster_fits_palette(roles->still_raster, state))) {
    return GIMG_OK;
  }
  size_t count = gimg_doc_item_count(doc);
  for (size_t i = 0; i < count; i++) {
    if (i == roles->first || i == roles->still ||
        !gimg_png_is_frame(doc, roles, i)) {
      continue;
    }
    GIMG_Item * item = gimg_doc_item((GIMG_Doc *)doc, i);
    if (!item) {
      return GIMG_ERR_INTERNAL;
    }
    GIMG_Raster * raster = gimg_item_raster(item);
    if (raster) {
      if (!gimg_png_raster_fits_palette(raster, state)) {
        return GIMG_OK;
      }
      continue;
    }
    // The frame loop's own reading of a decode that gave nothing.
    const GIMG_Result dr = gimg_item_decode(item, NULL, &raster);
    if (dr != GIMG_OK) {
      return dr;
    }
    if (!raster) {
      return GIMG_ERR_INTERNAL; // A decode that succeeds returns a raster.
    }
    bool fits = gimg_png_raster_fits_palette(raster, state);
    gimg_raster_destroy(raster);
    if (!fits) {
      return GIMG_OK;
    }
  }
  *out_fits = true;
  return GIMG_OK;
}

/**
 * Encode one raster to zlib-wrapped DEFLATE (same format as IDAT/fdAT).
 * On success, *out_zlib is allocated and must be freed by caller.
 */
GIMG_NODISCARD static GIMG_Result gimg_png_raster_to_zlib(const GIMG_Raster * raster,
    uint8_t color_type, uint8_t bit_depth, const gimg_png_doc_state_t * state,
    int do_interlaced, unsigned int filter_choice,
    const GIMG_Allocator * allocator,
    unsigned char ** out_zlib, size_t * out_zlib_len) {
  uint32_t width = gimg_raster_width(raster);
  uint32_t height = gimg_raster_height(raster);
  size_t row_bytes = gimg_png_row_bytes(color_type, bit_depth, width);
  if (row_bytes == 0) {
    return GIMG_ERR_FORMAT;
  }
  size_t raw_size = 0;
  if (do_interlaced) {
    if (!gimg_png_adam7_raw_size(
            width, height, color_type, bit_depth, &raw_size)) {
      return GIMG_ERR_LIMIT;
    }
  }
  else {
    size_t row_stride = 1u + row_bytes;
    if (!gcu_safe_mul_size((size_t)height, row_stride, &raw_size)) {
      return GIMG_ERR_LIMIT;
    }
  }
  unsigned char * raw =
      (unsigned char *)gimg_malloc(gimg_alloc_or_default(allocator), raw_size);
  if (!raw) {
    return GIMG_ERR_OOM;
  }
  GIMG_Result r;
  if (do_interlaced) {
    r = gimg_png_raster_to_raw_rows_adam7(
        raster, color_type, bit_depth, state, raw, raw_size, filter_choice);
  }
  else {
    r = gimg_png_raster_to_raw_rows(
        raster, color_type, bit_depth, state, raw, raw_size, filter_choice);
  }
  if (r != GIMG_OK) {
    gimg_free(gimg_alloc_or_default(allocator), raw);
    return r;
  }
  // Room for the compressed rows plus the six bytes RFC 1950 wraps them in.
  // The zlib method writes the whole container, so this is the only buffer:
  // the header bytes and the Adler-32 used to be assembled here by hand, into
  // a second allocation, after a separate deflate pass.
  size_t zlib_cap = raw_size + (raw_size / 2) + 64 + GIMG_PNG_ZLIB_MIN_BYTES;
  if (zlib_cap < raw_size) {
    gimg_free(gimg_alloc_or_default(allocator), raw);
    return GIMG_ERR_OOM;
  }
  unsigned char * zlib_buf = (unsigned char *)gimg_malloc(
      gimg_alloc_or_default(allocator), zlib_cap);
  if (!zlib_buf) {
    gimg_free(gimg_alloc_or_default(allocator), raw);
    return GIMG_ERR_OOM;
  }
  // The compressor's own blocks come from the save's allocator
  // (gcomp_alloc_internal.h).
  gimg_gcomp_t g;
  r = gimg_gcomp_open(&g, allocator, "zlib");
  gcomp_options_t * gopts = NULL;
  if (r == GIMG_OK) {
    r = gimg_gcomp_options(&g, &gopts);
    if (r != GIMG_OK) {
      gimg_gcomp_close(&g);
    }
  }
  if (r != GIMG_OK) {
    gimg_free(gimg_alloc_or_default(allocator), zlib_buf);
    gimg_free(gimg_alloc_or_default(allocator), raw);
    return r;
  }
  // Ask for deferred matching by name.
  //
  // At the compression level used here this is identical to "default" - the
  // compress library defers matches from level 4 up, and this strategy
  // differs from the default only at levels 1 to 3, where it defers and the
  // default does not.  It is set anyway, as a statement of what this codec
  // wants rather than a reliance on where that library happens to draw the
  // line, and so that dropping to a fast level for speed would keep the
  // deferral rather than silently lose it.
  //
  // The strategy used to be spelled "filtered" and used to be measurably
  // different here - over six images and the published conformance suite it
  // was 9.0% smaller on a gradient, 1.25% smaller across PngSuite, and 9.3%
  // larger on a photograph, at about 3.5x the time.  None of that holds any
  // more.  Two things changed in the compress library: the strategy stopped
  // searching four times as deep as the default, which was measured to be
  // worth 0.1 points against deferral's 1.7; and the default started
  // deferring from level 4.  What is left is a name that says what it does.
  gcomp_status_t gs =
      gcomp_options_set_string(gopts, "deflate.strategy", "lazy");
  if (gs != GCOMP_OK) {
    gcomp_options_destroy(gopts);
    gimg_gcomp_close(&g);
    gimg_free(gimg_alloc_or_default(allocator), zlib_buf);
    gimg_free(gimg_alloc_or_default(allocator), raw);
    // Setting a value copies it, which can be refused.
    return gs == GCOMP_ERR_MEMORY ? GIMG_ERR_OOM : GIMG_ERR_INTERNAL;
  }
  size_t zlib_len = 0;
  gs = gcomp_encode_buffer(g.registry, "zlib", gopts, raw, raw_size, zlib_buf,
      zlib_cap, &zlib_len);
  gcomp_options_destroy(gopts);
  // Rows compressed less well for want of memory are not the stream this
  // save writes when nothing fails (gimg_gcomp_refused()).
  if (gs == GCOMP_OK && gimg_gcomp_refused(&g, GIMG_OK) != GIMG_OK) {
    gs = GCOMP_ERR_MEMORY;
  }
  gimg_gcomp_close(&g);
  gimg_free(gimg_alloc_or_default(allocator), raw);
  if (gs != GCOMP_OK) {
    gimg_free(gimg_alloc_or_default(allocator), zlib_buf);
    if (gs == GCOMP_ERR_MEMORY) {
      return GIMG_ERR_OOM;
    }
    if (gs == GCOMP_ERR_LIMIT) {
      return GIMG_ERR_LIMIT;
    }
    return GIMG_ERR_FORMAT;
  }
  *out_zlib = zlib_buf;
  *out_zlib_len = zlib_len;
  return GIMG_OK;
}

GIMG_NODISCARD static GIMG_Result png_save_body(GIMG_Codec * codec, const GIMG_Doc * doc,
    GIMG_Stream * stream, const char * format_name,
    const GIMG_Save_Options * options, GIMG_Save_Report * report,
    void ** out_icc_copy, GIMG_Raster ** out_still) {
  (void)format_name;
  if (!codec || !doc || !stream || !report) {
    return GIMG_ERR_INTERNAL;
  }
  report->bytes_written = 0;
  // PNG 12.8 recommends choosing a filter per row; that is the default. A
  // caller may pin one instead, which is how the tests reach each of the five.
  // A value above GIMG_PNG_FILTER_PAETH was refused before the writer ran
  // (gimg_save_options_refusal).
  unsigned int filter_choice =
      options ? (unsigned int)options->png_filter : GIMG_PNG_FILTER_ADAPTIVE;
  if (gimg_doc_item_count(doc) == 0) {
    return GIMG_ERR_FORMAT;
  }
  gimg_png_roles_t roles;
  gimg_png_roles_of(doc, &roles);
  GIMG_Item * item = gimg_doc_item((GIMG_Doc *)doc, roles.first);
  if (!item) {
    return GIMG_ERR_INTERNAL;
  }
  // Prefer attached raster (e.g. load -> modify -> set_raster -> save); else decode
  // or raster from synthetic doc. When attached, doc owns it; when from decode we own.
  GIMG_Raster * raster = NULL;
  int raster_owned = 0;
  GIMG_Result r = GIMG_OK;
  raster = gimg_item_raster(item);
  if (raster) {
    raster_owned = 0;
  }
  else {
    // The decode's own answer: an item with no pixels and nothing coded
    // behind it is GIMG_ERR_INVALID there. Until 2026-11 the decode called it
    // GIMG_ERR_UNSUPPORTED and this turned that, and every other UNSUPPORTED
    // decode, into GIMG_ERR_FORMAT, as the frame loop below already does not.
    r = gimg_item_decode(item, NULL, &raster);
    if (r != GIMG_OK) {
      return r;
    }
    if (!raster) {
      return GIMG_ERR_INTERNAL; // A decode that succeeds returns a raster.
    }
    raster_owned = 1;
  }
  // codec_private belongs to whichever codec loaded this document, and the type
  // is that codec's.  Saving a document that some other codec loaded - a JPEG
  // re-saved as PNG, say - used to cast that codec's state to this one's and
  // walk its ancillary-chunk list, reading unrelated fields as a pointer.
  // Fuzzing reached it in the seed corpus: the crash was a read through
  // 0x3000300030003.  The document records which codec owns the state, so
  // consult it.
  gimg_png_doc_state_t * state =
      (doc->loaded_by_codec == (struct GIMG_Codec *)codec)
      ? (gimg_png_doc_state_t *)doc->codec_private
      : NULL;
  // The colour is captured here because the raster does not live long enough
  // to be asked later: it is destroyed as soon as the image data is deflated,
  // and every chunk - the signature included - is written after that.  The
  // struct is values apart from the profile, which points into the raster, so
  // that one field is copied and owned by gimg_png_save, which frees it
  // however this returns.  Without the copy the iCCP branch read freed memory
  // and wrote whatever was in it into the file; the JPEG writer had the same
  // defect, and ASan found that one.
  GCOL_Color_Info color_info_for_save;
  const GCOL_Color_Info * rci = gimg_raster_color_info_const(raster);
  if (rci) {
    color_info_for_save = *rci;
    if (rci->icc_bytes && rci->icc_size > 0) {
      const GIMG_Allocator * icc_alloc = gimg_alloc_or_default(codec->allocator);
      void * copy = gimg_malloc(icc_alloc, rci->icc_size);
      if (!copy) {
        if (raster_owned) {
          gimg_raster_destroy(raster);
        }
        return GIMG_ERR_OOM;
      }
      memcpy(copy, rci->icc_bytes, rci->icc_size);
      *out_icc_copy = copy;
      color_info_for_save.icc_bytes = copy;
    }
  }
  else {
    gcol_color_info_default(&color_info_for_save);
  }
  // The static image that is not a frame, in the frames' own form.  A raster
  // this makes is *out_still, which the caller of this body frees however it
  // returns.
  if (roles.still != SIZE_MAX) {
    GIMG_Item * si = gimg_doc_item((GIMG_Doc *)doc, roles.still);
    const GIMG_Raster * sr = gimg_item_raster(si);
    if (!sr) {
      r = gimg_item_decode(si, NULL, out_still);
      if (r == GIMG_OK && !*out_still) {
        r = GIMG_ERR_INTERNAL;
      }
      sr = *out_still;
    }
    if (r == GIMG_OK &&
        (gimg_raster_width(sr) != gimg_raster_width(raster) ||
            gimg_raster_height(sr) != gimg_raster_height(raster))) {
      r = GIMG_ERR_UNSUPPORTED; // One IHDR sizes them all.
    }
    // A gray static image beside frames that are RGBA - which is how a gray
    // animation whose canvas can be transparent decodes - is written as them.
    if (r == GIMG_OK) {
      const GIMG_Pixel_Format * ff = gimg_raster_format(raster);
      const GIMG_Pixel_Format * sf = gimg_raster_format(sr);
      if (ff->channel_model == GIMG_CHANNEL_RGBA &&
          sf->channel_model == GIMG_CHANNEL_GRAY &&
          ff->bits_per_channel[0] == sf->bits_per_channel[0] &&
          (sf->bits_per_channel[0] == 8 || sf->bits_per_channel[0] == 16)) {
        GIMG_Raster * wide = NULL;
        r = gimg_ops_convert_pixel_format(sr,
            sf->bits_per_channel[0] == 8 ? &GIMG_PIXEL_RGBA8
                                         : &GIMG_PIXEL_RGBA16,
            &wide);
        if (r == GIMG_OK) {
          gimg_raster_destroy(*out_still);
          *out_still = wide;
          sr = wide;
        }
      }
    }
    if (r != GIMG_OK) {
      if (raster_owned) {
        gimg_raster_destroy(raster);
      }
      return r;
    }
    roles.still_raster = sr;
  }
  const bool color_edited = gimg_item_color_edited(item);
  // One description for the whole file: a frame or static image whose own
  // was changed to something else is not what the file says of it.
  for (size_t i = 0; i < gimg_doc_item_count(doc); i++) {
    GIMG_Item * other = gimg_doc_item((GIMG_Doc *)doc, i);
    const GIMG_Raster * fr = gimg_item_raster(other);
    if (i != roles.first && fr && gimg_png_is_written(doc, &roles, i) &&
        gimg_item_color_edited(other) &&
        gimg_color_states_anything(gimg_raster_color_info_const(fr)) &&
        !gimg_color_info_same(
            gimg_raster_color_info_const(fr), &color_info_for_save)) {
      gimg_save_loss_note_reason(GIMG_LOSS_ICC,
          "Color description dropped: a PNG has one for all its images, the "
          "first frame's, and another states its own");
      break;
    }
  }
  uint8_t color_type = 0;
  uint8_t bit_depth = 0;
  bool use_palette = false;
  if (state && state->plte && state->plte_size > 0 &&
      state->ihdr.color_type == 3) {
    const GIMG_Pixel_Format * fmt = gimg_raster_format(raster);
    if (fmt && fmt->channel_model == GIMG_CHANNEL_RGBA &&
        fmt->channel_count == 4 && fmt->bits_per_channel[0] == 8) {
      use_palette = true;
      color_type = 3;
      bit_depth = state->ihdr.bit_depth;
      if (bit_depth != 1 && bit_depth != 2 && bit_depth != 4 &&
          bit_depth != 8) {
        bit_depth = 8;
      }
    }
  }
  // The palette a file arrived with describes the pixels it arrived with, and
  // the document may no longer hold those: one edited pixel is enough, and an
  // APNG needs no edit at all, because compositing a partly transparent entry
  // makes a color the palette never held.
  //
  // So it is a question and not an assumption, and it is asked here, before
  // anything reaches the stream. Asked later - by encoding until a pixel has
  // no index - it produced a truncated file with a result code after it.
  //
  // GIMG_PNG_PALETTE_KEEP is for the caller who means the palette as a
  // constraint: that the indices are what matters, and an image that has left
  // them should be refused rather than silently rewritten in another color
  // type. Every other setting treats it as what it is, a way of storing the
  // picture, and falls back to a palette built from the raster or to
  // truecolor. Neither fallback loses anything: both are exact.
  bool palette_fits = false;
  if (use_palette) {
    const GIMG_Result fr =
        gimg_png_doc_fits_palette(doc, &roles, raster, state, &palette_fits);
    if (fr != GIMG_OK) {
      if (raster_owned) {
        gimg_raster_destroy(raster);
      }
      return fr;
    }
  }
  if (use_palette && !palette_fits) {
    if (options && options->png_palette == GIMG_PNG_PALETTE_KEEP) {
      gimg_save_refuse(GIMG_ERR_UNSUPPORTED,
          "png_palette is GIMG_PNG_PALETTE_KEEP, and the image holds a color "
          "the palette it arrived with does not: save it with "
          "GIMG_PNG_PALETTE_AUTO, which builds a palette that fits, or "
          "GIMG_PNG_PALETTE_NEVER for truecolor");
      if (raster_owned) {
        gimg_raster_destroy(raster);
      }
      return GIMG_ERR_UNSUPPORTED;
    }
    use_palette = false;
    color_type = 0;
    bit_depth = 0;
  }
  // A tRNS the writer derives from the raster's alpha, when color type 2 can
  // carry it (PNG 11.3.2.1). Empty when the image needs no transparency, or
  // needs more than one transparent color and so gets an alpha channel.
  unsigned char derived_trns[6];
  size_t derived_trns_size = 0;
  if (!use_palette &&
      !gimg_png_raster_to_ihdr(raster, state, &color_type, &bit_depth,
          derived_trns, &derived_trns_size)) {
    gimg_save_refuse_color_model(gimg_raster_format(raster));
    if (raster_owned) {
      gimg_raster_destroy(raster);
    }
    return GIMG_ERR_UNSUPPORTED;
  }
  uint32_t width = gimg_raster_width(raster);
  uint32_t height = gimg_raster_height(raster);
  int do_interlaced = options && options->png_interlaced;
  const size_t num_items = gimg_doc_item_count(doc);
  const int is_apng = roles.still != SIZE_MAX || roles.frames > 1u;
  for (size_t i = 0; i < num_items; i++) {
    if (!gimg_png_is_written(doc, &roles, i)) {
      gimg_save_loss_note_reason(GIMG_LOSS_ITEMS,
          "Items dropped: a PNG holds one static image beside the frames of "
          "its animation, and the first is the one written");
      break;
    }
  }
  // An APNG of RGBA frames takes the color type every frame fits, not frame
  // 0's alone (gimg_png_doc_rgba_color_type).
  const bool rgba_frames = !use_palette &&
      gimg_raster_format(raster)->channel_model == GIMG_CHANNEL_RGBA;
  if (is_apng && rgba_frames) {
    const GIMG_Result cr = gimg_png_doc_rgba_color_type(doc, &roles, raster,
        state, bit_depth, &color_type, derived_trns, &derived_trns_size);
    if (cr != GIMG_OK) {
      if (raster_owned) {
        gimg_raster_destroy(raster);
      }
      return cr;
    }
  }
  // Frames that cannot share the canvas are refused before a byte is written:
  // found after frame 0, this left a truncated APNG on the caller's stream
  // with an error after it.  Only rasters already attached can be measured
  // without decoding; the rest come from one codec and share its size.
  for (size_t i = 0; i < num_items && is_apng; i++) {
    if (!gimg_png_is_frame(doc, &roles, i)) {
      continue;
    }
    const GIMG_Raster * fr = gimg_item_raster(gimg_doc_item((GIMG_Doc *)doc, i));
    if (fr &&
        (gimg_raster_width(fr) != width || gimg_raster_height(fr) != height)) {
      if (raster_owned) {
        gimg_raster_destroy(raster);
      }
      return GIMG_ERR_UNSUPPORTED;
    }
  }

  // A static image that is not RGBA, and not in a palette, must be the form
  // the frames are, as a frame must.
  if (roles.still_raster && !use_palette && !rgba_frames) {
    uint8_t ct = 0;
    uint8_t bd = 0;
    unsigned char still_trns[6];
    size_t still_trns_size = 0;
    if (!gimg_png_raster_to_ihdr(roles.still_raster, state, &ct, &bd,
            still_trns, &still_trns_size) ||
        ct != color_type || bd != bit_depth) {
      gimg_save_refuse_color_model(gimg_raster_format(roles.still_raster));
      if (raster_owned) {
        gimg_raster_destroy(raster);
      }
      return GIMG_ERR_UNSUPPORTED;
    }
  }

  // The palette to write, which is the frame's own when it arrived with one.
  const gimg_png_doc_state_t * palette_state = use_palette ? state : NULL;
  gimg_png_doc_state_t built_state;
  unsigned char built_plte[GIMG_PNG_PLTE_MAX_ENTRIES * 3u];
  unsigned char built_trns[GIMG_PNG_PLTE_MAX_ENTRIES];

  // Encode frame 0 raster to zlib (used for IDAT or first APNG frame).
  unsigned char * zlib_buf = NULL;
  size_t zlib_len = 0;

  //
  // A palette for a raster that did not arrive with one (11.2.2).
  //
  // Only when it is lossless - 256 colors or fewer, so there is nothing to
  // choose - and only when it is the smaller file, which is measured rather
  // than guessed: both forms are encoded and the loser is discarded. DEFLATE
  // makes the arithmetic hard to predict, and a small image can spend more on
  // PLTE than it saves on pixels.
  //
  // Not attempted for an animation: every APNG frame must share one color
  // type, and a palette that suits frame 0 need not suit the rest.
  //
  bool try_palette = !use_palette && !is_apng &&
      !(options && options->png_palette == GIMG_PNG_PALETTE_NEVER);
  if (try_palette) {
    size_t built_plte_size = 0;
    size_t built_trns_size = 0;
    if (gimg_png_build_palette(
            raster, built_plte, &built_plte_size, built_trns,
            &built_trns_size) &&
        built_plte_size > 0) {
      if (state) {
        built_state = *state;
      }
      else {
        memset(&built_state, 0, sizeof(built_state));
      }
      built_state.plte = built_plte;
      built_state.plte_size = built_plte_size;
      built_state.trns = built_trns_size > 0 ? built_trns : NULL;
      built_state.trns_size = built_trns_size;

      uint8_t pal_depth =
          gimg_png_palette_bit_depth(built_plte_size / 3u);
      unsigned char * pal_buf = NULL;
      size_t pal_len = 0;
      GIMG_Result pr = gimg_png_raster_to_zlib(raster, 3, pal_depth,
          &built_state, do_interlaced, filter_choice, codec->allocator,
          &pal_buf, &pal_len);
      // Which form is written is decided by the two sizes, so neither
      // encoding may be dropped for want of memory: the save would then write
      // the other form, a different file for the same document. A refused
      // allocation fails the save instead.
      if (pr == GIMG_ERR_OOM || pr == GIMG_ERR_LIMIT) {
        if (raster_owned) {
          gimg_raster_destroy(raster);
        }
        return pr;
      }
      if (pr == GIMG_OK) {
        unsigned char * dir_buf = NULL;
        size_t dir_len = 0;
        GIMG_Result dr = gimg_png_raster_to_zlib(raster, color_type, bit_depth,
            NULL, do_interlaced, filter_choice, codec->allocator, &dir_buf,
            &dir_len);
        if (dr == GIMG_ERR_OOM || dr == GIMG_ERR_LIMIT) {
          gimg_free(gimg_alloc_or_default(codec->allocator), pal_buf);
          if (raster_owned) {
            gimg_raster_destroy(raster);
          }
          return dr;
        }
        // Chunk overhead is 12 bytes each: length, type and CRC (5.3).
        size_t pal_total = pal_len + 12u + built_plte_size +
            (built_trns_size > 0 ? 12u + built_trns_size : 0u);
        size_t dir_total =
            dir_len + (derived_trns_size > 0 ? 12u + derived_trns_size : 0u);
        if (dr != GIMG_OK || pal_total < dir_total) {
          gimg_free(gimg_alloc_or_default(codec->allocator), dir_buf);
          color_type = 3;
          bit_depth = pal_depth;
          use_palette = true;
          palette_state = &built_state;
          derived_trns_size = 0;
          zlib_buf = pal_buf;
          zlib_len = pal_len;
        }
        else {
          gimg_free(gimg_alloc_or_default(codec->allocator), pal_buf);
          zlib_buf = dir_buf;
          zlib_len = dir_len;
        }
      }
    }
  }

  if (!zlib_buf) {
    r = gimg_png_raster_to_zlib(
        roles.still_raster ? roles.still_raster : raster, color_type, bit_depth,
        palette_state, do_interlaced, filter_choice, codec->allocator,
        &zlib_buf, &zlib_len);
  }
  if (raster_owned) {
    gimg_raster_destroy(raster);
  }
  raster = NULL;
  if (r != GIMG_OK) {
    return r;
  }

  // Write signature.
  size_t n = 0;
  r = gimg_stream_write(stream, gimg_png_signature, GIMG_PNG_SIGNATURE_LEN, &n);
  if (r != GIMG_OK || n != GIMG_PNG_SIGNATURE_LEN) {
    gimg_free(gimg_alloc_or_default(codec->allocator), zlib_buf);
    return r != GIMG_OK ? r : GIMG_ERR_IO;
  }
  report->bytes_written += GIMG_PNG_SIGNATURE_LEN;

  // IHDR
  unsigned char ihdr[GIMG_PNG_IHDR_LEN];
  gimg_png_build_ihdr(ihdr, width, height, bit_depth, color_type,
      (uint8_t)(do_interlaced ? 1 : 0));
  r = gimg_png_write_chunk(stream, GIMG_PNG_IHDR, ihdr, sizeof(ihdr));
  if (r != GIMG_OK) {
    gimg_free(gimg_alloc_or_default(codec->allocator), zlib_buf);
    return r;
  }
  report->bytes_written += 8 + GIMG_PNG_IHDR_LEN + 4;

  // Ancillary before IDAT (per metadata policy).
  //
  // PNG 5.6, Table 5.3: bKGD and hIST come *after* PLTE and before IDAT.
  //
  // They sit in the ancillary list in the order the file had them, which for a
  // palette image is already after its PLTE - but this writer emits PLTE
  // itself, after the whole list, so writing them where they are found puts
  // them in front of it. libpng then says "bKGD: out of place" and, for the
  // histogram, "hIST: invalid", because it cannot check the entry count
  // against a palette it has not seen yet - so the chunk is lost.
  //
  // Every other ancillary type this writer emits is allowed before PLTE:
  // cHRM, gAMA, iCCP, sBIT, sRGB, cICP, mDCV and cLLI must be, pHYs, sPLT and
  // eXIf only have to precede IDAT, and the text and time chunks may appear
  // anywhere.
  //
  // So these two are held back and written after the palette. Eight is more
  // than a conforming file can have - one of each - and the cap only matters
  // for a file that already broke that rule.
  //
  typedef struct {
    gimg_png_chunk_type_t type;
    const unsigned char * payload;
    size_t size;
    unsigned char inline_buf[6]; ///< Holds a rewritten bKGD, which is short.
  } gimg_png_deferred_t;
  gimg_png_deferred_t deferred[8];
  size_t deferred_count = 0;

  // The bKGD the file arrived with, kept so the writer can put those exact
  // bytes back when nothing about the background has changed.  Rebuilding it
  // from the document would be a lossy way of saying the same thing: the
  // document holds eight bits a sample and a 16-bit file's bKGD holds sixteen.
  const unsigned char * src_bkgd = NULL;
  size_t src_bkgd_size = 0;
  for (size_t i = 0; state && state->ancillary && i < state->ancillary_count;
      i++) {
    if (state->ancillary[i].type == GIMG_PNG_bKGD) {
      src_bkgd = (const unsigned char *)state->ancillary[i].payload;
      src_bkgd_size = state->ancillary[i].payload_size;
      break;
    }
  }

  GIMG_Meta_Policy policy =
      options ? options->metadata_policy : GIMG_META_PRESERVE_ALL;
  const bool pixels_as_loaded = state && png_pixels_as_loaded(doc, state);
  // The color chunks the file arrived with speak for it while the raster's
  // description is still theirs.  Once it is not, they are stale: all of them
  // are left out and the raster's own description is written.
  bool file_has_color = false;
  for (size_t i = 0; state && i < state->ancillary_count; i++) {
    file_has_color =
        file_has_color || gimg_png_chunk_is_color(state->ancillary[i].type);
  }
  bool color_stale = false;
  if (file_has_color && color_edited) {
    bool same = false;
    r = gimg_png_color_chunks_say(state,
        gimg_alloc_or_default(codec->allocator),
        doc->has_load_limits ? &doc->load_limits : NULL, &color_info_for_save,
        &same);
    if (r != GIMG_OK) {
      gimg_free(gimg_alloc_or_default(codec->allocator), zlib_buf);
      return r;
    }
    color_stale = !same;
  }
  // Exif says what the colour is too (ColorSpace), so a description changed
  // from what the file's data means restates it, whether or not the file had
  // colour chunks.  A document no PNG was loaded into is judged as a JPEG's
  // with no profile is.
  bool exif_color_changed = false;
  if (color_edited) {
    if (state) {
      bool same = false;
      r = gimg_png_color_chunks_say(state,
          gimg_alloc_or_default(codec->allocator),
          doc->has_load_limits ? &doc->load_limits : NULL,
          &color_info_for_save, &same);
      exif_color_changed = !same;
    }
    else {
      r = gimg_color_profile_stale(gimg_alloc_or_default(codec->allocator),
          item, NULL, 0u, &color_info_for_save, &exif_color_changed);
    }
    if (r != GIMG_OK) {
      gimg_free(gimg_alloc_or_default(codec->allocator), zlib_buf);
      return r;
    }
  }
  const bool exif_srgb = gimg_color_is_srgb(&color_info_for_save);
  // mDCV goes only beside a cICP (11.3.2.7), and describes the content that
  // cICP does: it stays while the file's cICP is what is written.
  const gimg_png_ancillary_t * cicp_in = png_chunk_of(state, GIMG_PNG_cICP);
  bool keep_mdcv = cicp_in != NULL;
  if (keep_mdcv && color_stale) {
    unsigned char now[GIMG_PNG_cICP_LEN];
    keep_mdcv = png_cicp_for(&color_info_for_save, now) &&
        cicp_in->payload_size == sizeof(now) &&
        memcmp(cicp_in->payload, now, sizeof(now)) == 0;
  }
  // One warning of the kind is all the report has room for, so when both HDR
  // chunks are left out the one sentence names both.
  const bool both = !keep_mdcv && !pixels_as_loaded &&
      png_chunk_of(state, GIMG_PNG_mDCV) && png_chunk_of(state, GIMG_PNG_cLLI);
  const char * const mdcv_why = both ? png_msg_hdr_both
      : cicp_in                      ? png_msg_mdcv_stale
                                     : png_msg_mdcv_alone;
  const char * const clli_why = both ? png_msg_hdr_both : png_msg_clli_stale;
  // Nothing takes the stale chunks' place when the raster states nothing.
  if (color_stale && policy != GIMG_META_DROP_ALL &&
      !gimg_color_states_anything(&color_info_for_save)) {
    gimg_save_loss_note_reason(GIMG_LOSS_ICC, GIMG_COLOR_STALE_DROPPED);
  }

  if (policy == GIMG_META_KEEP_COMMON_ONLY) {
    // A resolution is common metadata, so this policy keeps it (11.3.4.3).
    GIMG_Meta_Common * common_meta = gimg_doc_meta_common(doc);
    if (common_meta) {
      uint32_t x_dpi = 0, y_dpi = 0;
      if (gimg_meta_common_dpi(common_meta, &x_dpi, &y_dpi) == GIMG_OK &&
          x_dpi > 0 && y_dpi > 0) {
        unsigned char phys[9];
        gimg_png_build_phys(phys, gimg_dpi_to_pixels_per_meter(x_dpi),
            gimg_dpi_to_pixels_per_meter(y_dpi));
        r = gimg_png_write_chunk(stream, GIMG_PNG_pHYs, phys, sizeof(phys));
        if (r != GIMG_OK) {
          gimg_free(gimg_alloc_or_default(codec->allocator), zlib_buf);
          return r;
        }
        report->bytes_written += 8 + sizeof(phys) + 4;
      }
    }
    // Emit only color-related metadata from raster's color info.
    r = gimg_png_write_color_from_info(stream, &color_info_for_save, color_type,
        gimg_alloc_or_default(codec->allocator), report);
    if (r != GIMG_OK) {
      gimg_free(gimg_alloc_or_default(codec->allocator), zlib_buf);
      return r;
    }
  }
  else if (policy != GIMG_META_DROP_ALL && policy != GIMG_META_KEEP_RAW_ONLY) {
    const GIMG_Allocator * alloc = gimg_alloc_or_default(codec->allocator);
    GIMG_Meta_Common * meta_common = gimg_doc_meta_common(doc);
    bool have_description_or_comment_from_ancillary = false;
    bool have_phys_from_ancillary = false;
    bool have_color_from_ancillary = false;
    // PRESERVE_ALL, STRIP_GPS, or NORMALIZE_EXIF: emit ancillary from state.
    if (state && state->ancillary) {
      for (size_t i = 0; i < state->ancillary_count; i++) {
        gimg_png_chunk_type_t t = state->ancillary[i].type;
        if (t == GIMG_PNG_PLTE || t == GIMG_PNG_tRNS) {
          continue;
        }
        if (gimg_png_chunk_is_color(t)) {
          if (color_stale) {
            continue;
          }
          have_color_from_ancillary = true;
        }
        if (t == GIMG_PNG_IHDR || t == GIMG_PNG_IDAT || t == GIMG_PNG_IEND) {
          continue;
        }
        if (!png_chunk_may_be_copied(t) ||
            png_chunk_stays_after_idat(&state->ancillary[i])) {
          continue;
        }
        if (t == GIMG_PNG_mDCV && !keep_mdcv) {
          gimg_save_loss_note_reason(GIMG_LOSS_NATIVE, mdcv_why);
          continue;
        }
        // cLLI is measured from the pixels (11.3.2.8), so one an edit has
        // outrun would state levels the image does not have. mDCV describes
        // the mastering display, which no edit changes.
        if (t == GIMG_PNG_cLLI && !pixels_as_loaded) {
          gimg_save_loss_note_reason(GIMG_LOSS_NATIVE, clli_why);
          continue;
        }
        if (policy == GIMG_META_STRIP_GPS &&
            (t == GIMG_PNG_tEXt || t == GIMG_PNG_zTXt || t == GIMG_PNG_iTXt) &&
            state->ancillary[i].payload &&
            state->ancillary[i].payload_size > 0) {
          if (gimg_png_text_keyword_is_gps(state->ancillary[i].payload,
                  state->ancillary[i].payload_size)) {
            continue;
          }
        }
        if ((t == GIMG_PNG_tEXt || t == GIMG_PNG_zTXt || t == GIMG_PNG_iTXt) &&
            state->ancillary[i].payload && state->ancillary[i].payload_size > 0 &&
            gimg_png_text_keyword_is_description_or_comment(
                state->ancillary[i].payload, state->ancillary[i].payload_size)) {
          have_description_or_comment_from_ancillary = true;
        }
        if (t == GIMG_PNG_bKGD) {
          // The document owns the background colour, for the same reason it
          // owns a unit 0 pHYs below: the loader put the file's bKGD there,
          // and a caller who has since set or cleared it must be able to make
          // that stick.  Writing the chunk the file arrived with would make
          // gimg_doc_set_background_color() a no-op that reports success -
          // the accessor would give the new colour and the file would keep the
          // old one, which only a round trip reveals.
          //
          // So it is dropped here and re-made after PLTE, where the palette it
          // may have to index into has been written.  For a document nobody
          // edited that re-make is the same bytes: the original payload is put
          // back verbatim when it still states what the document states.
          continue;
        }
        if (t == GIMG_PNG_pHYs) {
          // A pHYs stating unit 0 is a pixel aspect ratio, and the document
          // owns that: the loader put it there, and a caller who has since
          // set or cleared it must be able to make that stick.  Writing the
          // chunk the file arrived with would make
          // gimg_doc_set_pixel_aspect_ratio() a no-op that reports success -
          // the accessor would give the new value and the file would keep the
          // old one, which is only visible after a round trip.  So the chunk
          // is dropped here and re-made below from whatever the document now
          // says, which for a document nobody edited is the same nine bytes.
          //
          // A pHYs stating unit 1 is a physical resolution, which the
          // document owns the same way through its DPI.  It is kept, byte for
          // byte, only while it still states the document's DPI - which is
          // the case for a document nobody edited, the loader having read
          // that DPI from it.  It used to be kept whatever the document said,
          // so a DPI the caller set or cleared never reached the file.  Any
          // other pHYs (the wrong size, a unit 11.3.4.3 does not define, a
          // second one) is not written either.
          const unsigned char * pp =
              (const unsigned char *)state->ancillary[i].payload;
          uint32_t doc_x = 0u, doc_y = 0u;
          if (!meta_common ||
              gimg_meta_common_dpi(meta_common, &doc_x, &doc_y) != GIMG_OK) {
            doc_x = doc_y = 0u; // No common metadata, no resolution.
          }
          if (have_phys_from_ancillary || !pp ||
              state->ancillary[i].payload_size != 9u ||
              pp[8] != GIMG_PNG_PHYS_UNIT_METER || doc_x == 0u ||
              doc_y == 0u ||
              gimg_pixels_per_meter_to_dpi(((uint32_t)pp[0] << 24) |
                  ((uint32_t)pp[1] << 16) | ((uint32_t)pp[2] << 8) |
                  (uint32_t)pp[3]) != doc_x ||
              gimg_pixels_per_meter_to_dpi(((uint32_t)pp[4] << 24) |
                  ((uint32_t)pp[5] << 16) | ((uint32_t)pp[6] << 8) |
                  (uint32_t)pp[7]) != doc_y) {
            continue;
          }
          have_phys_from_ancillary = true;
        }
        const void * chunk_payload = state->ancillary[i].payload;
        size_t chunk_size = state->ancillary[i].payload_size;
        // bKGD, sBIT and hIST are laid out according to the color type, and
        // the one being written is not always the one the frame arrived as.
        unsigned char retargeted[6];
        size_t retargeted_size = 0;
        gimg_png_retarget_t what = gimg_png_retarget_ancillary(t,
            state->ancillary[i].payload, state->ancillary[i].payload_size,
            state, color_type, bit_depth, retargeted, &retargeted_size);
        if (what == GIMG_PNG_RETARGET_DROP) {
          continue;
        }
        if (what == GIMG_PNG_RETARGET_REPLACE) {
          chunk_payload = retargeted;
          chunk_size = retargeted_size;
        }
        void * modified = NULL;
        size_t modified_size = 0;
        if (t == GIMG_PNG_eXIf && chunk_payload && chunk_size > 0) {
          // A policy that edits Exif can only be honoured on Exif this
          // library can parse.  When it cannot, the save fails: writing the
          // original through would hand back the very data the caller asked
          // to have removed, and dropping the chunk would destroy metadata
          // whose only fault is that we did not understand it.
          GIMG_Result mr = GIMG_OK;
          mr = gimg_exif_for_save(codec->allocator, policy, chunk_payload,
              chunk_size, &modified, &modified_size);
          if (mr != GIMG_OK) {
            gimg_free(alloc, zlib_buf);
            return mr;
          }
          if (modified) {
            chunk_payload = modified;
            chunk_size = modified_size;
          }
          if (exif_color_changed) {
            // Asked of a copy only when there is something to write.
            if (!modified) {
              modified = gimg_malloc(alloc, chunk_size);
              if (!modified) {
                gimg_free(alloc, zlib_buf);
                return GIMG_ERR_OOM;
              }
              memcpy(modified, chunk_payload, chunk_size);
              modified_size = chunk_size;
              chunk_payload = modified;
            }
            if (gimg_exif_color_space(modified, chunk_size, exif_srgb, true) <
                0) {
              gimg_save_loss_note_reason(
                  GIMG_LOSS_EXIF, GIMG_EXIF_COLOR_SPACE_UNREAD);
            }
          }
        }
        // Only hIST reaches this in this loop: bKGD was continued above,
        // because here the document owns the background and the chunk is
        // re-made after PLTE from what the document says.  That makes two of
        // the arms below unreachable from this loop and measured to be so -
        // hIST's retarget answers KEEP or DROP and never REPLACE, so
        // chunk_payload is never the rewritten buffer; and `modified` is set
        // only for eXIf, which is not a chunk that defers.  They are kept
        // because this block is the same code as the one in the
        // KEEP_RAW_ONLY loop, where bKGD does arrive and both arms do run,
        // and two copies that have quietly diverged are worse than one arm
        // that costs nothing.
        if ((t == GIMG_PNG_bKGD || t == GIMG_PNG_hIST) &&
            deferred_count < sizeof(deferred) / sizeof(deferred[0])) {
          gimg_png_deferred_t * d = &deferred[deferred_count++];
          d->type = t;
          d->size = chunk_size;
          if (chunk_payload == retargeted && chunk_size <= sizeof(d->inline_buf)) {
            // The rewritten payload lives in a buffer that goes out of scope
            // with this iteration, so it is copied rather than pointed at.
            memcpy(d->inline_buf, chunk_payload, chunk_size);
            d->payload = d->inline_buf;
          }
          else {
            d->payload = (const unsigned char *)chunk_payload;
          }
          if (modified) {
            gimg_free(alloc, modified);
          }
          continue;
        }
        r = gimg_png_write_chunk(stream, t, chunk_payload, chunk_size);
        if (modified) {
          gimg_free(alloc, modified);
        }
        if (r != GIMG_OK) {
          gimg_free(alloc, zlib_buf);
          return r;
        }
        report->bytes_written += 8 + chunk_size + 4;
      }
    }
    // A color the raster carries but the file did not.  The chunk the file
    // came with wins, the same way the resolution below does; this is only a
    // way of not losing a color space that arrived from somewhere else.
    //
    // Without it a document that did not arrive as a PNG had no ancillary
    // chunks to preserve and so lost its color entirely: a BMP with a V5
    // embedded ICC profile, saved as a PNG, came out untagged, and the profile
    // was read only to be dropped.  The machinery to write one was already
    // here and reachable from GIMG_META_KEEP_COMMON_ONLY alone.
    if (!have_color_from_ancillary) {
      r = gimg_png_write_color_from_info(
          stream, &color_info_for_save, color_type, alloc, report);
      if (r != GIMG_OK) {
        gimg_free(alloc, zlib_buf);
        return r;
      }
    }

    // The document's resolution as pHYs (11.3.4.3), unless the chunk the file
    // came with was kept above because it states exactly that.  This is also
    // what carries a resolution that arrived from somewhere else, such as a
    // JPEG's JFIF density.
    if (!have_phys_from_ancillary && meta_common) {
      uint32_t x_dpi = 0, y_dpi = 0;
      if (gimg_meta_common_dpi(meta_common, &x_dpi, &y_dpi) == GIMG_OK &&
          x_dpi > 0 && y_dpi > 0) {
        unsigned char phys[9];
        gimg_png_build_phys(phys, gimg_dpi_to_pixels_per_meter(x_dpi),
            gimg_dpi_to_pixels_per_meter(y_dpi));
        r = gimg_png_write_chunk(stream, GIMG_PNG_pHYs, phys, sizeof(phys));
        if (r != GIMG_OK) {
          gimg_free(alloc, zlib_buf);
          return r;
        }
        report->bytes_written += 8 + sizeof(phys) + 4;
      }
    }
    // A pixel aspect ratio the document declares, as a unit 0 pHYs
    // (11.3.4.3).  Only when no physical resolution was written: the two
    // share one chunk, and a size says more than a ratio does.
    if (have_phys_from_ancillary &&
        gimg_save_loss_nonsquare_aspect(doc, NULL, NULL)) {
      gimg_save_loss_note_reason(GIMG_LOSS_ASPECT,
          "Pixel aspect ratio dropped: the pHYs chunk states the resolution, "
          "which takes the ratio's place");
    }
    if (!have_phys_from_ancillary) {
      uint32_t x_dpi = 0, y_dpi = 0;
      if (!meta_common ||
          gimg_meta_common_dpi(meta_common, &x_dpi, &y_dpi) != GIMG_OK) {
        x_dpi = y_dpi = 0u; // No common metadata, no resolution.
      }
      uint32_t par_x = 0, par_y = 0;
      if ((x_dpi > 0 && y_dpi > 0) &&
          gimg_save_loss_nonsquare_aspect(doc, NULL, NULL)) {
        gimg_save_loss_note_reason(GIMG_LOSS_ASPECT,
            "Pixel aspect ratio dropped: the pHYs chunk states the "
            "resolution, which takes the ratio's place");
      }
      if (!(x_dpi > 0 && y_dpi > 0) &&
          gimg_doc_pixel_aspect_ratio(doc, &par_x, &par_y) && par_x > 0u &&
          par_y > 0u) {
        // Pixels per unit along X and Y: a pixel par_x wide and par_y tall
        // is par_y per unit across and par_x per unit down (11.3.4.3), the
        // inverse of the loader's reading.
        unsigned char phys[9];
        gimg_png_build_phys_unit(
            phys, par_y, par_x, GIMG_PNG_PHYS_UNIT_UNKNOWN);
        r = gimg_png_write_chunk(stream, GIMG_PNG_pHYs, phys, sizeof(phys));
        if (r != GIMG_OK) {
          gimg_free(alloc, zlib_buf);
          return r;
        }
        report->bytes_written += 8 + sizeof(phys) + 4;
      }
    }
    // If meta_common has description and we did not write one from ancillary,
    // emit one tEXt "Description\0" + description.
    if (!have_description_or_comment_from_ancillary && meta_common) {
      const char * desc = gimg_meta_common_description(meta_common);
      if (desc) {
        size_t dlen = strlen(desc);
        size_t kw_len = 11;  // "Description"
        if (dlen > GIMG_PNG_CHUNK_LENGTH_MAX - kw_len - 1u) {
          // Too long for a chunk's 31-bit length: refuse rather than drop it.
          gimg_free(alloc, zlib_buf);
          return GIMG_ERR_LIMIT;
        }
        {
          size_t total = kw_len + 1u + dlen;
          unsigned char * tEXt_payload =
              (unsigned char *)gimg_malloc(alloc, total);
          if (!tEXt_payload) {
            // Not left out of the file for want of a buffer.
            gimg_free(alloc, zlib_buf);
            return GIMG_ERR_OOM;
          }
          {
            memcpy(tEXt_payload, "Description", 11);
            tEXt_payload[11] = 0;
            memcpy(tEXt_payload + 12, desc, dlen);
            r = gimg_png_write_chunk(
                stream, GIMG_PNG_tEXt, tEXt_payload, total);
            gimg_free(alloc, tEXt_payload);
            if (r == GIMG_OK) {
              report->bytes_written += 8 + total + 4;
            }
            else {
              gimg_free(alloc, zlib_buf);
              return r;
            }
          }
        }
      }
    }
    // eXIf from doc meta_raw when doc was not loaded from PNG (no state).
    if (!state) {
      GIMG_Meta_Raw * meta_raw = gimg_doc_meta_raw(doc);
      if (meta_raw) {
        size_t exif_size = 0;
        r = gimg_meta_raw_get(
            meta_raw, "png", (uint32_t)GIMG_PNG_eXIf, NULL, &exif_size);
        if (r == GIMG_OK && exif_size > 0) {
          unsigned char * exif_buf =
              (unsigned char *)gimg_malloc(alloc, exif_size);
          if (!exif_buf) {
            // Not left out of the file for want of a buffer.
            r = GIMG_ERR_OOM;
          }
          else {
            r = gimg_meta_raw_get(
                meta_raw, "png", (uint32_t)GIMG_PNG_eXIf, exif_buf, &exif_size);
            if (r == GIMG_OK) {
              void * to_write = exif_buf;
              size_t to_write_size = exif_size;
              void * modified = NULL;
              size_t modified_size = 0;
              // See the ancillary loop above: an Exif policy we cannot
              // apply fails the save rather than silently not applying it.
              r = gimg_exif_for_save(codec->allocator, policy, exif_buf,
                  exif_size, &modified, &modified_size);
              if (r == GIMG_OK) {
                if (modified) {
                  to_write = modified;
                  to_write_size = modified_size;
                }
                // Both buffers are this save's own.
                if (exif_color_changed &&
                    gimg_exif_color_space(
                        to_write, to_write_size, exif_srgb, true) < 0) {
                  gimg_save_loss_note_reason(
                      GIMG_LOSS_EXIF, GIMG_EXIF_COLOR_SPACE_UNREAD);
                }
                r = gimg_png_write_chunk(
                    stream, GIMG_PNG_eXIf, to_write, to_write_size);
                report->bytes_written += 8 + to_write_size + 4;
              }
              if (modified) {
                gimg_free(alloc, modified);
              }
            }
            gimg_free(alloc, exif_buf);
          }
          if (r != GIMG_OK) {
            gimg_free(alloc, zlib_buf);
            return r;
          }
        }
      }
    }
    // The document's XMP, when its own chunk list does not hold it: a packet
    // that arrived in another format (a JPEG's main and extended parts
    // joined), written as Part 3 has a PNG carry one - an iTXt chunk of
    // keyword XML:com.adobe.xmp, uncompressed, with no language tag or
    // translated keyword. STRIP_GPS leaves XMP out, as for the chunk list.
    if (policy != GIMG_META_STRIP_GPS && !gimg_png_state_has_xmp(state)) {
      unsigned char * xmp = NULL;
      size_t xmp_size = 0;
      r = gimg_meta_raw_xmp_copy(
          alloc, gimg_doc_meta_raw(doc), "png", &xmp, &xmp_size);
      if (r == GIMG_OK) {
        static const unsigned char head[] = "XML:com.adobe.xmp\0\0\0\0\0";
        const size_t head_size = sizeof(head) - 1u; // keyword, NUL, flag,
                                                    // method, two empty fields
        unsigned char * itxt = NULL;
        if (xmp_size <= SIZE_MAX - head_size) {
          itxt = (unsigned char *)gimg_malloc(alloc, head_size + xmp_size);
        }
        if (!itxt) {
          r = GIMG_ERR_OOM;
        }
        else {
          memcpy(itxt, head, head_size);
          memcpy(itxt + head_size, xmp, xmp_size);
          r = gimg_png_write_chunk(
              stream, GIMG_PNG_iTXt, itxt, head_size + xmp_size);
          if (r == GIMG_OK) {
            report->bytes_written += 8 + head_size + xmp_size + 4;
          }
          gimg_free(alloc, itxt);
        }
        gimg_free(alloc, xmp);
      }
      else if (r == GIMG_ERR_CORRUPT) {
        gimg_save_loss_note_reason(GIMG_LOSS_XMP, GIMG_XMP_UNJOINABLE);
        r = GIMG_OK;
      }
      else if (r == GIMG_ERR_UNSUPPORTED) {
        r = GIMG_OK;
      }
      if (r != GIMG_OK) {
        gimg_free(alloc, zlib_buf);
        return r;
      }
    }
  }
  else if (policy == GIMG_META_KEEP_RAW_ONLY && state && state->ancillary) {
    // Emit only ancillary chunks that are not known semantic (raw/unknown
    // only).
    for (size_t i = 0; i < state->ancillary_count; i++) {
      gimg_png_chunk_type_t t = state->ancillary[i].type;
      if (t == GIMG_PNG_PLTE || t == GIMG_PNG_tRNS) {
        continue;
      }
      if (t == GIMG_PNG_IHDR || t == GIMG_PNG_IDAT || t == GIMG_PNG_IEND) {
        continue;
      }
      if (gimg_png_chunk_is_known_semantic(t) || !png_chunk_may_be_copied(t) ||
          png_chunk_stays_after_idat(&state->ancillary[i]) ||
          (color_stale && gimg_png_chunk_is_color(t))) {
        continue;
      }
      if (t == GIMG_PNG_mDCV && !keep_mdcv) {
        gimg_save_loss_note_reason(GIMG_LOSS_NATIVE, mdcv_why);
        continue;
      }
      if (t == GIMG_PNG_cLLI && !pixels_as_loaded) {
        gimg_save_loss_note_reason(GIMG_LOSS_NATIVE, clli_why);
        continue;
      }
      // Same color-type dependence as above: these three reach this policy
      // too, because none of them is semantic metadata in the sense
      // gimg_png_chunk_is_known_semantic() means.
      const void * raw_payload = state->ancillary[i].payload;
      size_t raw_size = state->ancillary[i].payload_size;
      unsigned char retargeted[6];
      size_t retargeted_size = 0;
      gimg_png_retarget_t what = gimg_png_retarget_ancillary(t,
          state->ancillary[i].payload, state->ancillary[i].payload_size, state,
          color_type, bit_depth, retargeted, &retargeted_size);
      if (what == GIMG_PNG_RETARGET_DROP) {
        continue;
      }
      if (what == GIMG_PNG_RETARGET_REPLACE) {
        raw_payload = retargeted;
        raw_size = retargeted_size;
      }
      if ((t == GIMG_PNG_bKGD || t == GIMG_PNG_hIST) &&
          deferred_count < sizeof(deferred) / sizeof(deferred[0])) {
        gimg_png_deferred_t * d = &deferred[deferred_count++];
        d->type = t;
        d->size = raw_size;
        if (raw_payload == retargeted && raw_size <= sizeof(d->inline_buf)) {
          memcpy(d->inline_buf, raw_payload, raw_size);
          d->payload = d->inline_buf;
        }
        else {
          d->payload = (const unsigned char *)raw_payload;
        }
        continue;
      }
      r = gimg_png_write_chunk(
          stream, state->ancillary[i].type, raw_payload, raw_size);
      if (r != GIMG_OK) {
        gimg_free(gimg_alloc_or_default(codec->allocator), zlib_buf);
        return r;
      }
      report->bytes_written += 8 + raw_size + 4;
    }
    // This policy keeps the file's cICP. A stale one is replaced by what the
    // raster states, as every policy that writes color replaces it.
    if (color_stale && cicp_in) {
      r = gimg_png_write_color_from_info(stream, &color_info_for_save,
          color_type, gimg_alloc_or_default(codec->allocator), report);
      if (r != GIMG_OK) {
        gimg_free(gimg_alloc_or_default(codec->allocator), zlib_buf);
        return r;
      }
    }
  }
  // DROP_ALL: no ancillary (already skipped above).

  // PNG 11.2.2 also lets a truecolor frame carry PLTE as a suggested palette.
  // It plays no part in decoding, but it is content the file came with, so the
  // policies that keep what was there keep it too.
  if (color_type != 3 && state && state->plte && state->plte_size > 0 &&
      state->plte_is_suggested && policy != GIMG_META_DROP_ALL &&
      policy != GIMG_META_KEEP_COMMON_ONLY) {
    r = gimg_png_write_chunk(
        stream, GIMG_PNG_PLTE, state->plte, state->plte_size);
    if (r != GIMG_OK) {
      gimg_free(gimg_alloc_or_default(codec->allocator), zlib_buf);
      return r;
    }
    report->bytes_written += 8 + state->plte_size + 4;
  }

  // A truecolor image whose alpha is one fully transparent color keeps it in
  // tRNS rather than growing an alpha channel (PNG 11.3.2.1). Written whatever
  // the metadata policy: it is part of the image, not metadata about it.
  if ((color_type == 2 || color_type == 0) && derived_trns_size > 0) {
    r = gimg_png_write_chunk(
        stream, GIMG_PNG_tRNS, derived_trns, derived_trns_size);
    if (r != GIMG_OK) {
      gimg_free(gimg_alloc_or_default(codec->allocator), zlib_buf);
      return r;
    }
    report->bytes_written += 8 + derived_trns_size + 4;
  }

  // Palette: PLTE and tRNS before IDAT per PNG spec. This is the palette that
  // was actually used - the frame's own, or one built for it here.
  if (color_type == 3 && palette_state && palette_state->plte &&
      palette_state->plte_size > 0) {
    r = gimg_png_write_chunk(
        stream, GIMG_PNG_PLTE, palette_state->plte, palette_state->plte_size);
    if (r != GIMG_OK) {
      gimg_free(gimg_alloc_or_default(codec->allocator), zlib_buf);
      return r;
    }
    report->bytes_written += 8 + palette_state->plte_size + 4;
    if (palette_state->trns && palette_state->trns_size > 0) {
      r = gimg_png_write_chunk(
          stream, GIMG_PNG_tRNS, palette_state->trns, palette_state->trns_size);
      if (r != GIMG_OK) {
        gimg_free(gimg_alloc_or_default(codec->allocator), zlib_buf);
        return r;
      }
      report->bytes_written += 8 + palette_state->trns_size + 4;
    }
  }

  // The chunks held back above, now that PLTE is behind them (5.6, Table 5.3).
  for (size_t i = 0; i < deferred_count; i++) {
    r = gimg_png_write_chunk(
        stream, deferred[i].type, deferred[i].payload, deferred[i].size);
    if (r != GIMG_OK) {
      gimg_free(gimg_alloc_or_default(codec->allocator), zlib_buf);
      return r;
    }
    report->bytes_written += 8 + deferred[i].size + 4;
  }

  // The background colour the document declares, as bKGD (11.3.4.1).  Here
  // rather than with the other ancillary chunks because 5.6 Table 5.3 puts it
  // after PLTE, and because for a palette image it *is* an index into that
  // PLTE and cannot be written before the palette is known.
  //
  // Not written under the policies that mean "say nothing of your own":
  // DROP_ALL keeps no ancillary at all, KEEP_RAW_ONLY passes the file's own
  // chunks through untouched above, and a background colour is not one of the
  // fields GIMG_Meta_Common calls common.
  if (policy != GIMG_META_DROP_ALL && policy != GIMG_META_KEEP_RAW_ONLY &&
      policy != GIMG_META_KEEP_COMMON_ONLY) {
    uint8_t bg[4];
    if (gimg_doc_background_color(doc, bg)) {
      const unsigned char * bkgd = NULL;
      size_t bkgd_size = 0;
      unsigned char built[6];
      unsigned char index_buf[1];

      // Unchanged and going back out as the same color type: the bytes the
      // file came with are both exactly right and more precise than anything
      // rebuilt from eight-bit RGBA could be.
      uint8_t was[4];
      if (src_bkgd && state && color_type == state->ihdr.color_type &&
          bit_depth == state->ihdr.bit_depth &&
          gimg_png_bkgd_to_rgba(src_bkgd, src_bkgd_size,
              state->ihdr.color_type, state->ihdr.bit_depth, state->plte,
              state->plte_size, was) &&
          memcmp(was, bg, 4) == 0) {
        bkgd = src_bkgd;
        bkgd_size = src_bkgd_size;
      }
      else if (color_type == 3) {
        // A palette image states its background as an index, so it can only
        // state a colour its palette already holds.  One that is not in there
        // is not written: a nearest entry would be a colour the caller never
        // asked for, and an absent advisory chunk is a smaller lie.
        const unsigned char * plte =
            (palette_state && palette_state->plte) ? palette_state->plte : NULL;
        const size_t entries =
            plte ? palette_state->plte_size / 3u : (size_t)0u;
        for (size_t e = 0; e < entries && e < 256u; e++) {
          if (plte[e * 3u] == bg[0] && plte[e * 3u + 1u] == bg[1] &&
              plte[e * 3u + 2u] == bg[2]) {
            index_buf[0] = (unsigned char)e;
            bkgd = index_buf;
            bkgd_size = 1u;
            break;
          }
        }
      }
      else if (gimg_png_build_bkgd(bg, color_type, bit_depth, built,
                   &bkgd_size)) {
        // A gray image can only state a gray background; build refuses any
        // other colour rather than picking a luminance the caller did not ask
        // for.
        bkgd = built;
      }

      if (bkgd && bkgd_size > 0) {
        r = gimg_png_write_chunk(stream, GIMG_PNG_bKGD, bkgd, bkgd_size);
        if (r != GIMG_OK) {
          gimg_free(gimg_alloc_or_default(codec->allocator), zlib_buf);
          return r;
        }
        report->bytes_written += 8 + bkgd_size + 4;
      }
      else if (bg[3] != 0u) {
        // At alpha 0 the document said "nothing behind this", which no
        // bKGD says either; anything else was a color this image's bKGD
        // could not name.
        gimg_save_loss_note_reason(GIMG_LOSS_BACKGROUND,
            color_type == 3
                ? "Background color dropped: a palette PNG states its "
                  "background as an index, and the palette does not hold "
                  "this color"
                : "Background color dropped: a grayscale PNG can state only "
                  "a gray background");
      }
    }
  }

  // APNG: acTL (num_frames, num_plays) before first fcTL per spec.
  //
  // The count comes from the document, which is where the loader put the
  // acTL's own num_plays.  Taking it from the codec state instead - which is
  // what this did - made gimg_doc_set_loop_count() a no-op that reported
  // success on an APNG and wrote zero on anything else, so a loop count
  // carried in from a GIF was lost and one the caller set was ignored.
  //
  // Unlike GIF, APNG has no way to say nothing: acTL is what makes a PNG an
  // APNG and it always carries a num_plays.  A document that declares no count
  // therefore gets zero, which is the format's own word for "repeat forever"
  // and what every encoder writes with nothing to say.  A GIF with no
  // NETSCAPE2.0 block converted to APNG cannot keep "said nothing"; that is a
  // limit of the destination, not a choice made here.
  if (is_apng) {
    // Nothing falls back to the loaded file's own num_plays here.  The loader
    // put that value in the document, so a document that now declares none is
    // one a caller cleared on purpose, and reaching back past them for the old
    // number would make gimg_doc_clear_loop_count() a no-op.
    uint32_t num_plays = 0u;
    (void)gimg_doc_loop_count(doc, &num_plays);
    // num_plays is a PNG four-byte unsigned integer (11.3.6.1), so at most
    // 2^31-1.  A larger count is written as that, as the GIF writer clamps to
    // its field: either is past any player's patience, and neither is 0.
    if (num_plays > GIMG_PNG_UINT31_MAX) {
      num_plays = GIMG_PNG_UINT31_MAX;
    }
    unsigned char actl[GIMG_PNG_acTL_LEN];
    gimg_png_build_actl(actl, (uint32_t)roles.frames, num_plays);
    r = gimg_png_write_chunk(stream, GIMG_PNG_acTL, actl, sizeof(actl));
    if (r != GIMG_OK) {
      gimg_free(gimg_alloc_or_default(codec->allocator), zlib_buf);
      return r;
    }
    report->bytes_written += 8 + GIMG_PNG_acTL_LEN + 4;
  }

  // APNG's sequence numbers are one counter shared by every fcTL and every
  // fdAT, starting at 0 and incrementing by one per chunk.  IDAT carries none:
  // frame 0's data is the default image and is not numbered.
  //
  // It has to be a running counter rather than a formula.  This used to
  // compute `2 * frame_index - 1` for an fcTL and `2 * frame_index` for its
  // fdAT, which is only right when each frame's data fits in a single fdAT -
  // and the writer splits at 32 KiB, so any frame bigger than that shifted
  // every number after it.  A 39-frame animation came out with frame 2's fcTL
  // numbered 3 where it should have been 7, and this codec's own loader
  // refused the file.
  uint32_t apng_sequence = 0u;

  // fcTL for the first frame, before IDAT when IDAT is that frame (APNG
  // only).  With a static image of its own, IDAT has none and every frame is
  // in fdAT.
  if (is_apng && roles.still == SIZE_MAX) {
    GIMG_Item * frame_item = gimg_doc_item((GIMG_Doc *)doc, roles.first);
    uint16_t delay_num = 0, delay_den = 0;
    r = gimg_own_call(
        gimg_item_frame_delay(frame_item, &delay_num, &delay_den));
    if (r != GIMG_OK) {
      gimg_free(gimg_alloc_or_default(codec->allocator), zlib_buf);
      return r;
    }
    if (delay_den == 0) {
      delay_den = 100;
    }
    uint8_t dispose_op = (uint8_t)gimg_item_dispose_op(frame_item);
    //
    // WHY THE BLEND OPERATION IS NOT THE ITEM'S
    //
    // Every frame this writer emits is the whole canvas as it should look -
    // full size, at 0,0 - because that is what a document item holds: the
    // frame already composited onto what came before it.
    //
    // APNG_BLEND_OP_OVER asks the decoder to composite the frame onto the
    // canvas.  Echoing the source's OVER for pixels that have already been
    // composited asks for it a second time: a frame the file drew at alpha
    // 0x80 came back at 0xBF, and would keep climbing over more frames.
    //
    // It went unnoticed because the second composite is the identity whenever
    // the frame is opaque, or the frame before it disposed to background so
    // that OVER lands on transparency - which covers most real animations and
    // all but two of this repository's fixtures.
    //
    // A whole canvas wants APNG_BLEND_OP_SOURCE, which replaces.  The item's
    // own blend_op is what the file said, and load still reports it; it is not
    // a description of the pixels the document is holding.
    //
    // Disposal needs no such correction: whatever it does to the canvas, the
    // next frame covers all of it, and the one after the last frame is what
    // the animation loops onto.
    //
    uint8_t blend_op = 0u;
    unsigned char fctl[GIMG_PNG_fcTL_LEN];
    gimg_png_build_fctl(fctl, apng_sequence++, width, height, 0u, 0u,
        delay_num, delay_den, dispose_op, blend_op);
    r = gimg_png_write_chunk(stream, GIMG_PNG_fcTL, fctl, sizeof(fctl));
    if (r != GIMG_OK) {
      gimg_free(gimg_alloc_or_default(codec->allocator), zlib_buf);
      return r;
    }
    report->bytes_written += 8 + GIMG_PNG_fcTL_LEN + 4;
  }

  // IDAT (frame 0 image data; single or multiple chunks when > 32 KiB).
  {
    size_t idat_chunk_max = GIMG_PNG_IDAT_CHUNK_MAX;
    size_t idat_offset = 0;
    while (idat_offset < zlib_len) {
      size_t chunk_len = zlib_len - idat_offset;
      if (chunk_len > idat_chunk_max) {
        chunk_len = idat_chunk_max;
      }
      r = gimg_png_write_chunk(
          stream, GIMG_PNG_IDAT, zlib_buf + idat_offset, chunk_len);
      if (r != GIMG_OK) {
        gimg_free(gimg_alloc_or_default(codec->allocator), zlib_buf);
        return r;
      }
      report->bytes_written += 8 + chunk_len + 4;
      idat_offset += chunk_len;
    }
  }
  gimg_free(gimg_alloc_or_default(codec->allocator), zlib_buf);
  zlib_buf = NULL;

  // APNG: fcTL + fdAT for every frame not written as IDAT. Sequence numbers
  // are a single increasing run: fcTL 0, fcTL 1, fdAT 2, fdAT 3, ... (see
  // APNG spec).
  for (size_t frame_index = 0; frame_index < num_items && is_apng;
       frame_index++) {
    if (!gimg_png_is_frame(doc, &roles, frame_index) ||
        (roles.still == SIZE_MAX && frame_index == roles.first)) {
      continue;
    }
    GIMG_Item * frame_item = gimg_doc_item((GIMG_Doc *)doc, frame_index);
    if (!frame_item) {
      return GIMG_ERR_INTERNAL;
    }
    GIMG_Raster * frame_raster = NULL;
    int frame_raster_owned = 0;
    frame_raster = gimg_item_raster(frame_item);
    if (frame_raster) {
      frame_raster_owned = 0;
    }
    else {
      // Passed through rather than turned into GIMG_ERR_FORMAT. A frame this
      // library cannot decode is not a malformed document: FORMAT says the
      // bytes are broken, and here the bytes are fine and the codec is short
      // (UNSUPPORTED), or the frame has nothing coded behind it (INVALID).
      r = gimg_item_decode(frame_item, NULL, &frame_raster);
      if (r != GIMG_OK) {
        return r;
      }
      if (!frame_raster) {
        return GIMG_ERR_INTERNAL; // A decode that succeeds returns a raster.
      }
      frame_raster_owned = 1;
    }
    if (gimg_raster_width(frame_raster) != width ||
        gimg_raster_height(frame_raster) != height) {
      if (frame_raster_owned) {
        gimg_raster_destroy(frame_raster);
      }
      // UNSUPPORTED, not FORMAT.
      //
      // APNG gives every frame an offset and a size in its fcTL, so a smaller
      // frame is legal in the format; this writer does not place them and
      // requires the canvas size. Either way the document is *askable* and
      // this writer cannot express it, which is what UNSUPPORTED means -
      // FORMAT says the input is broken data, and it is not.
      //
      // Found by the conversion matrix the day a JPEG carrying an EXIF
      // thumbnail joined the corpus: that is a two-item document whose items
      // are 8x8 and 4x4, and until then nothing in tests/data/ held one whose
      // items differ in size. Every other refusal in that sweep already said
      // UNSUPPORTED.
      return GIMG_ERR_UNSUPPORTED;
    }
    if (!use_palette) {
      uint8_t ct = 0;
      uint8_t bd = 0;
      unsigned char frame_trns[6];
      size_t frame_trns_size = 0;
      // RGBA frames share the color type chosen from all of them above, so
      // only their format is checked here; a frame of another model must
      // come out in frame 0's form.
      const GIMG_Pixel_Format * ff = gimg_raster_format(frame_raster);
      const bool fits = rgba_frames
          ? ff->channel_model == GIMG_CHANNEL_RGBA && ff->channel_count == 4u &&
              ff->bits_per_channel[0] == bit_depth
          : gimg_png_raster_to_ihdr(frame_raster, state, &ct, &bd,
                frame_trns, &frame_trns_size) &&
              ct == color_type && bd == bit_depth;
      if (!fits) {
        gimg_save_refuse_color_model(gimg_raster_format(frame_raster));
        if (frame_raster_owned) {
          gimg_raster_destroy(frame_raster);
        }
        // Also UNSUPPORTED, for the reason above: one IHDR governs every
        // frame of an APNG, so frames that do not share a colour type and bit
        // depth are a document this writer cannot express rather than a
        // broken one.
        return GIMG_ERR_UNSUPPORTED;
      }
    }
    uint16_t delay_num = 0, delay_den = 0;
    r = gimg_own_call(
        gimg_item_frame_delay(frame_item, &delay_num, &delay_den));
    if (r != GIMG_OK) {
      if (frame_raster_owned) {
        gimg_raster_destroy(frame_raster);
      }
      return r;
    }
    if (delay_den == 0) {
      delay_den = 100;
    }
    uint8_t dispose_op = (uint8_t)gimg_item_dispose_op(frame_item);
    // SOURCE, for the reason spelled out at frame 0's fcTL above: this frame
    // is the finished canvas, so OVER would composite it a second time.
    uint8_t blend_op = 0u;
    unsigned char fctl[GIMG_PNG_fcTL_LEN];
    gimg_png_build_fctl(fctl, apng_sequence++, width, height, 0u, 0u,
        delay_num, delay_den, dispose_op, blend_op);
    r = gimg_png_write_chunk(stream, GIMG_PNG_fcTL, fctl, sizeof(fctl));
    if (r != GIMG_OK) {
      if (frame_raster_owned) {
        gimg_raster_destroy(frame_raster);
      }
      return r;
    }
    report->bytes_written += 8 + GIMG_PNG_fcTL_LEN + 4;

    unsigned char * frame_zlib = NULL;
    size_t frame_zlib_len = 0;
    r = gimg_png_raster_to_zlib(frame_raster, color_type, bit_depth,
        use_palette ? state : NULL, do_interlaced, filter_choice,
        codec->allocator, &frame_zlib, &frame_zlib_len);
    if (frame_raster_owned) {
      gimg_raster_destroy(frame_raster);
    }
    if (r != GIMG_OK) {
      return r;
    }
    // Every fdAT fragment takes the next number, however many a frame needs.
    size_t fdat_chunk_max = GIMG_PNG_IDAT_CHUNK_MAX;
    size_t fdat_offset = 0;
    while (fdat_offset < frame_zlib_len) {
      size_t frag_len = frame_zlib_len - fdat_offset;
      if (frag_len > fdat_chunk_max) {
        frag_len = fdat_chunk_max;
      }
      size_t payload_len = 4u + frag_len;
      unsigned char * fdat_payload = (unsigned char *)gimg_malloc(
          gimg_alloc_or_default(codec->allocator), payload_len);
      if (!fdat_payload) {
        gimg_free(gimg_alloc_or_default(codec->allocator), frame_zlib);
        return GIMG_ERR_OOM;
      }
      fdat_payload[0] = (unsigned char)(apng_sequence >> 24);
      fdat_payload[1] = (unsigned char)(apng_sequence >> 16);
      fdat_payload[2] = (unsigned char)(apng_sequence >> 8);
      fdat_payload[3] = (unsigned char)(apng_sequence & 0xFFu);
      memcpy(fdat_payload + 4, frame_zlib + fdat_offset, frag_len);
      r = gimg_png_write_chunk(
          stream, GIMG_PNG_fdAT, fdat_payload, payload_len);
      gimg_free(gimg_alloc_or_default(codec->allocator), fdat_payload);
      if (r != GIMG_OK) {
        gimg_free(gimg_alloc_or_default(codec->allocator), frame_zlib);
        return r;
      }
      report->bytes_written += 8 + payload_len + 4;
      fdat_offset += frag_len;
      apng_sequence++;
    }
    gimg_free(gimg_alloc_or_default(codec->allocator), frame_zlib);
  }

  // The unknown safe-to-copy chunks the file had after IDAT, in their order,
  // behind every IDAT and fdAT.  The policies that write unknown chunks
  // before IDAT write these here.
  for (size_t i = 0; state && i < state->ancillary_count &&
       policy != GIMG_META_DROP_ALL && policy != GIMG_META_KEEP_COMMON_ONLY;
       i++) {
    const gimg_png_ancillary_t * chunk = &state->ancillary[i];
    if (!png_chunk_stays_after_idat(chunk)) {
      continue;
    }
    r = gimg_png_write_chunk(
        stream, chunk->type, chunk->payload, chunk->payload_size);
    if (r != GIMG_OK) {
      return r;
    }
    report->bytes_written += 8 + chunk->payload_size + 4;
  }

  // IEND
  r = gimg_png_write_chunk(stream, GIMG_PNG_IEND, NULL, 0);
  if (r != GIMG_OK) {
    return r;
  }
  report->bytes_written += 12;
  return GIMG_OK;
}

/**
 * Write what a finished save produced to the caller's stream.
 *
 * The save is composed in memory and handed over only once it has succeeded,
 * so a refusal - a frame that cannot be expressed, a failure found only when a
 * later frame is encoded, metadata that cannot be written - leaves the caller's
 * stream exactly as it was, however deep into the document it was found.  Only
 * a failing sink can still leave a partial file, and that is reported as the
 * error it is.
 */
GIMG_NODISCARD static GIMG_Result png_flush(
    GIMG_Stream * stream, const unsigned char * data, size_t size) {
  size_t done = 0;
  while (done < size) {
    size_t written = 0;
    const GIMG_Result r =
        gimg_stream_write(stream, data + done, size - done, &written);
    if (r != GIMG_OK) {
      return r;
    }
    if (written == 0u) {
      return GIMG_ERR_IO;
    }
    done += written;
  }
  return GIMG_OK;
}

/**
 * Save a document as a PNG.
 *
 * A thin owner around png_save_body: the colour the chunk writer states has
 * to outlive the raster it came from, because the raster is destroyed as soon
 * as the image data is deflated and every chunk is written after that.  The
 * body hands back the one allocation behind the captured profile, which is
 * freed here however the body returned.
 */
GIMG_NODISCARD GIMG_Result gimg_png_save(GIMG_Codec * codec, const GIMG_Doc * doc,
    GIMG_Stream * stream, const char * format_name,
    const GIMG_Save_Options * options, GIMG_Save_Report * report) {
  if (!codec || !doc || !stream || !report) {
    return GIMG_ERR_INTERNAL;
  }
  GIMG_Stream * staged = NULL;
  GIMG_Result r = gimg_stream_create_memory_output_with_allocator(
      codec->allocator, &staged);
  if (r != GIMG_OK) {
    return r;
  }
  void * icc_copy = NULL;
  GIMG_Raster * still = NULL;
  GIMG_Save_Report staged_report;
  gimg_save_report_default(&staged_report);
  r = png_save_body(
      codec, doc, staged, format_name, options, &staged_report, &icc_copy,
      &still);
  gimg_raster_destroy(still);
  gimg_free(gimg_alloc_or_default(codec->allocator), icc_copy);
  if (r == GIMG_OK) {
    const void * data = NULL;
    size_t size = 0;
    r = gimg_own_call(gimg_stream_output_buffer(staged, &data, &size));
    if (r == GIMG_OK) {
      r = png_flush(stream, (const unsigned char *)data, size);
    }
    if (r == GIMG_OK) {
      report->bytes_written = size;
    }
  }
  gimg_stream_destroy(staged);
  return r;
}

/**
 * The kinds of metadata a PNG-loaded document's chunk list holds, as a bit per
 * gimg_loss_kind_t, for the save report.  The chunks a PNG writer carries
 * across (and no other writer does) are the text chunks, the XMP packet in its
 * iTXt, and the private and informational chunks that are neither colour,
 * resolution, background nor structure.  A text chunk that names the
 * description or a comment is the description, which the common metadata holds.
 * A chunk this library does not know and whose fourth letter is upper case is
 * unsafe to copy (PNG 14.2) and is not written even by this writer, so it is
 * not counted.
 */
uint32_t gimg_png_doc_loss_kinds(const GIMG_Doc * doc) {
  if (!doc || !doc->loaded_by_codec || !doc->codec_private ||
      !doc->loaded_by_codec->name ||
      strcmp(doc->loaded_by_codec->name, "png") != 0) {
    return 0u;
  }
  const gimg_png_doc_state_t * state =
      (const gimg_png_doc_state_t *)doc->codec_private;
  uint32_t kinds = 0u;
  for (size_t i = 0; state->ancillary && i < state->ancillary_count; i++) {
    const gimg_png_chunk_type_t t = state->ancillary[i].type;
    const unsigned char * payload = state->ancillary[i].payload;
    const size_t size = state->ancillary[i].payload_size;
    if (t == GIMG_PNG_tEXt || t == GIMG_PNG_zTXt || t == GIMG_PNG_iTXt) {
      size_t kw = 0;
      while (payload && kw < size && payload[kw] != 0) {
        kw++;
      }
      if (kw == 17 && png_keyword_starts(payload, kw, "xml:com.adobe.xmp")) {
        kinds |= UINT32_C(1) << GIMG_LOSS_XMP;
      }
      else if (!gimg_png_text_keyword_is_description_or_comment(payload, size)) {
        kinds |= UINT32_C(1) << GIMG_LOSS_TEXT;
      }
      continue;
    }
    switch (t) {
    case GIMG_PNG_IHDR:
    case GIMG_PNG_PLTE:
    case GIMG_PNG_IDAT:
    case GIMG_PNG_IEND:
    case GIMG_PNG_tRNS:
    case GIMG_PNG_iCCP:
    case GIMG_PNG_sRGB:
    case GIMG_PNG_gAMA:
    case GIMG_PNG_cHRM:
    case GIMG_PNG_cICP:
    case GIMG_PNG_bKGD:
    case GIMG_PNG_pHYs:
    case GIMG_PNG_acTL:
    case GIMG_PNG_fcTL:
    case GIMG_PNG_fdAT:
      break;
    case GIMG_PNG_eXIf:
      kinds |= UINT32_C(1) << GIMG_LOSS_EXIF;
      break;
    default:
      if (png_chunk_may_be_copied(t)) {
        kinds |= UINT32_C(1) << GIMG_LOSS_NATIVE;
      }
      break;
    }
  }
  return kinds;
}
