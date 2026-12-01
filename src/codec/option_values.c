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
 * Whether every field of a load, decode or save options struct holds a value
 * its documentation defines.
 *
 * One rule for all three, and one place that applies it: a value outside a
 * field's defined set or documented range is GIMG_ERR_INVALID, before anything
 * else is done, whatever format the call reaches. Nothing is clamped and
 * nothing is read as its nearest neighbour. Before this the writers each
 * decided, and they did not agree: TIFF refused a compression above 3 with
 * GIMG_ERR_UNSUPPORTED, PNG wrote an interlace of 7 as Adam7, BMP wrote a
 * wrapper of 9 as PNG, JPEG clamped a quality of 250 to 100 and read a chroma
 * subsampling of 3 as 4:2:0, and WebP clamped an effort of 200 to 9. A caller
 * who wrote one of those had a misunderstanding the file did not show them.
 *
 * "Ignored for non-PNG" in a field's documentation means the value has no
 * effect on another format's file, not that it goes unread: a value no
 * format defines is refused for every format, so that the same options are
 * either valid or not, whichever writer they are handed to.
 */

#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/meta.h>
#include <stddef.h>

#include "../core/struct_header_internal.h"
#include "codec_internal.h"
#include "jpeg/jpeg_internal.h"

bool gimg_load_options_in_range(const GIMG_Load_Options * options) {
  if (!options) {
    return true;
  }
  return GIMG_RESERVED_ZERO(options) && options->strict <= 1u &&
      options->bmp_rgb32_alpha <= GIMG_BMP_RGB32_ALPHA_HEURISTIC &&
      options->tiff_narrowing <= GIMG_TIFF_NARROW_TRUNCATE &&
      options->webp_late_alph <= GIMG_WEBP_LATE_ALPH_APPLY &&
      options->jpeg_duplicate_jfif <= GIMG_JPEG_DUPLICATE_JFIF_FIRST &&
      options->jpeg_app_after_scan <= GIMG_JPEG_APP_AFTER_SCAN_IGNORE &&
      options->png_duplicate_chunk <= GIMG_PNG_DUPLICATE_CHUNK_LAST &&
      options->png_misplaced_chunk <= GIMG_PNG_MISPLACED_CHUNK_APPLY &&
      options->png_apng_errors <= GIMG_PNG_APNG_ERRORS_PLAY &&
      options->png_bad_data <= GIMG_PNG_BAD_DATA_READ &&
      options->ico_png_orientation <= GIMG_ICO_PNG_ORIENTATION_APPLY;
}

bool gimg_decode_options_in_range(const GIMG_Decode_Options * options) {
  if (!options) {
    return true;
  }
  const uint8_t p = options->jpeg_precision;
  return GIMG_RESERVED_ZERO(options) && options->strict <= 1u &&
      options->jpeg_zero_fill_truncated_scans <= 1u &&
      options->jpeg_hierarchical_unclamped <= 1u &&
      options->jpeg_requantized <= GIMG_JPEG_REQUANTIZED_PER_SCAN &&
      options->jpeg_chroma_upsampling <= GIMG_JPEG_CHROMA_UPSAMPLE_SIMPLE &&
      (p == 0u || p == 8u || p == 12u || p == 16u) &&
      options->gif_background <= GIMG_GIF_BACKGROUND_PAINT &&
      (options->anim_keep <= GIMG_ANIM_KEEP_MAX_PERCENT ||
          options->anim_keep == GIMG_ANIM_KEEP_NONE) &&
      options->anim_backward <= GIMG_ANIM_BACKWARD_WINDOW &&
      options->png_gray_canvas <= GIMG_PNG_GRAY_CANVAS_OPAQUE &&
      options->png_srgb_chrm_gama <= GIMG_PNG_SRGB_CHRM_GAMA_APPLY;
}

/** The sentence for the first JPEG field out of range, or NULL. */
static const char * gimg_save_jpeg_refusal(const GIMG_Save_Options * o) {
  const uint8_t p = o->jpeg_precision;
  // B.2.4.3: 0 <= L <= U <= 15 and 1 <= Kx <= 63, with 0 meaning U = 1 and
  // Kx = 5.
  const unsigned arith_u = o->jpeg_arith_dc_u != 0u ? o->jpeg_arith_dc_u : 1u;
  return o->jpeg_quality > 100u
      ? "jpeg_quality is above 100: the JPEG quality runs from 1 to 100, and "
        "0 asks for the default of 85"
      : o->jpeg_chroma_subsampling > GIMG_JPEG_CHROMA_444
      ? "jpeg_chroma_subsampling is above 2: it is GIMG_JPEG_CHROMA_420 (0), "
        "GIMG_JPEG_CHROMA_422 (1) or GIMG_JPEG_CHROMA_444 (2)"
      : o->jpeg_fdct_method > GIMG_JPEG_FDCT_REF
      ? "jpeg_fdct_method is above 1: it is GIMG_JPEG_FDCT_LOEFFLER (0) or "
        "GIMG_JPEG_FDCT_REF (1)"
      : o->jpeg_quant_method > GIMG_JPEG_QUANT_DIV
      ? "jpeg_quant_method is above 1: it is GIMG_JPEG_QUANT_RECIP (0) or "
        "GIMG_JPEG_QUANT_DIV (1)"
      : o->jpeg_progressive > 1u
      ? "jpeg_progressive is above 1: 0 writes a baseline frame and 1 a "
        "progressive one"
      : !(p == 0u || p == 8u || p == 12u || p == 16u)
      ? "jpeg_precision is not 0, 8, 12 or 16: 0 follows the raster, and T.81 "
        "Table B.2 has no other sample precision this writer writes"
      : o->jpeg_arithmetic > 1u
      ? "jpeg_arithmetic is above 1: 0 writes Huffman coding and 1 "
        "arithmetic coding"
      : o->jpeg_lossless_predictor > 7u
      ? "jpeg_lossless_predictor is above 7: T.81 Table H.1 defines "
        "predictors 1 to 7, and 0 writes a DCT-based frame"
      : o->jpeg_hierarchical_levels + 1u > GIMG_JPEG_MAX_FRAMES
      ? "jpeg_hierarchical_levels is above 31: the JPEG writer builds a "
        "sequence of at most 32 frames"
      : o->jpeg_non_interleaved > 1u
      ? "jpeg_non_interleaved is above 1: 0 writes one interleaved scan and "
        "1 one scan per component"
      : o->jpeg_cmyk_transform != 0u && o->jpeg_cmyk_transform != 2u
      ? "jpeg_cmyk_transform is neither 0 (CMYK) nor 2 (YCCK), the two Adobe "
        "APP14 transforms a four-component frame can state"
      : o->jpeg_abbreviated > 2u
      ? "jpeg_abbreviated is above 2: T.81 B.4 has two abbreviated formats, "
        "1 (the image without its tables) and 2 (the tables alone)"
      : o->jpeg_arith_dc_l > 15u
      ? "jpeg_arith_dc_l is above 15, the largest DC conditioning bound L "
        "T.81 B.2.4.3 allows"
      : o->jpeg_arith_dc_u > 15u
      ? "jpeg_arith_dc_u is above 15, the largest DC conditioning bound U "
        "T.81 B.2.4.3 allows"
      : o->jpeg_arith_dc_l > arith_u
      ? "jpeg_arith_dc_l is above jpeg_arith_dc_u (whose 0 means 1): T.81 "
        "B.2.4.3 requires L to be no larger than U"
      : o->jpeg_arith_ac_k > 63u
      ? "jpeg_arith_ac_k is above 63: T.81 B.2.4.3 bounds the AC "
        "conditioning Kx by the 63 AC coefficients of a block"
      : o->jpeg_progressive == 1u
      ? gimg_jpeg_script_refusal(o->jpeg_progressive_config)
      : NULL;
}

GCOL_CMYK_Polarity gimg_save_cmyk_polarity(
    const GCOL_Color_Info * info, const GIMG_Save_Options * options) {
  if (info && (info->cmyk_polarity == GCOL_CMYK_POLARITY_INK ||
                  info->cmyk_polarity == GCOL_CMYK_POLARITY_REFLECTION)) {
    return info->cmyk_polarity;
  }
  return options && options->cmyk_unstated == GIMG_CMYK_UNSTATED_FULL_INK
      ? GCOL_CMYK_POLARITY_INK
      : GCOL_CMYK_POLARITY_REFLECTION;
}

const char * gimg_save_options_refusal(const GIMG_Save_Options * o) {
  if (!o) {
    return NULL;
  }
  const uint8_t t = o->exif_thumbnail_format;
  const char * why = !GIMG_RESERVED_ZERO(o)
      ? "_reserved is not zero: it is the room a later field takes, and a "
        "byte set there is a field this library does not have; initialise "
        "the options with GIMG_SAVE_OPTIONS_INIT or gimg_save_options_init"
      : (unsigned)o->metadata_policy >=
          (unsigned)GIMG_META_POLICY_COUNT
      ? "metadata_policy is not a GIMG_Meta_Policy: it is one of "
        "GIMG_META_PRESERVE_ALL to GIMG_META_KEEP_COMMON_ONLY"
      : t == 7u
      ? "exif_thumbnail_format is 7, TIFF TechNote 2's JPEG, which Exif 2.3 "
        "does not define for a thumbnail: IFD1 is uncompressed (1) or JPEG "
        "(6, also the default, 0)"
      : !(t == GIMG_EXIF_THUMB_FORMAT_DEFAULT ||
            t == GIMG_EXIF_THUMB_FORMAT_UNCOMPRESSED ||
            t == GIMG_EXIF_THUMB_FORMAT_JPEG)
      ? "exif_thumbnail_format is not 0, 1 or 6: the Exif thumbnail is the "
        "default (0, which is 6), uncompressed (1) or JPEG (6), the two "
        "compressions Exif 2.3 defines for IFD1"
      : o->exif_thumbnail_quality > 100u
      ? "exif_thumbnail_quality is above 100: the thumbnail's JPEG quality "
        "runs from 1 to 100, and 0 asks for the default of 85"
      : NULL;
  if (why) {
    return why;
  }
  why = gimg_save_jpeg_refusal(o);
  if (why) {
    return why;
  }
  return o->png_interlaced > 1u
      ? "png_interlaced is above 1: 0 writes the rows in order and 1 in "
        "Adam7's seven passes, the only interlace method PNG defines"
      : o->png_filter > GIMG_PNG_FILTER_PAETH
      ? "png_filter is above 5 (GIMG_PNG_FILTER_PAETH): PNG filter method 0 "
        "has five filter types, pinned with GIMG_PNG_FILTER_NONE, SUB, UP, "
        "AVERAGE or PAETH, or chosen per row with GIMG_PNG_FILTER_ADAPTIVE"
      : o->png_palette > GIMG_PNG_PALETTE_KEEP
      ? "png_palette is above 2: it is GIMG_PNG_PALETTE_AUTO (0), "
        "GIMG_PNG_PALETTE_NEVER (1) or GIMG_PNG_PALETTE_KEEP (2)"
      : o->bmp_palette > GIMG_BMP_PALETTE_NEVER
      ? "bmp_palette is above 1: it is GIMG_BMP_PALETTE_AUTO (0) or "
        "GIMG_BMP_PALETTE_NEVER (1)"
      : o->bmp_rle > GIMG_BMP_RLE_AUTO
      ? "bmp_rle is above 1: it is GIMG_BMP_RLE_NEVER (0) or "
        "GIMG_BMP_RLE_AUTO (1)"
      : o->bmp_allow_2bit > 1u
      ? "bmp_allow_2bit is above 1: 0 writes 1, 4 or 8 bits an index and 1 "
        "allows 2 as well"
      : o->bmp_allow_rle24 > 1u
      ? "bmp_allow_rle24 is above 1: 0 never writes OS/2 RLE24 and 1 allows "
        "it"
      : o->bmp_allow_huffman > 1u
      ? "bmp_allow_huffman is above 1: 0 never writes OS/2 Huffman 1D and 1 "
        "allows it"
      : o->bmp_wrapper > GIMG_BMP_WRAPPER_PNG
      ? "bmp_wrapper is above 2: it is GIMG_BMP_WRAPPER_NONE (0), "
        "GIMG_BMP_WRAPPER_JPEG (1) or GIMG_BMP_WRAPPER_PNG (2)"
      : o->bmp_top_down > 1u
      ? "bmp_top_down is above 1: 0 writes the rows bottom-up and 1 top-down"
      : o->gif_interlace > 1u
      ? "gif_interlace is above 1: 0 writes the rows in order and 1 in the "
        "four-pass interlaced order (89a 20)"
      : o->gif_alpha_threshold > 255u
      ? "gif_alpha_threshold is above 255: a threshold is an alpha from 1 to "
        "255, and 0 refuses pixels neither opaque nor transparent"
      : o->tiff_compression > GIMG_TIFF_COMPRESS_DEFLATE
      ? "tiff_compression is above 3 (GIMG_TIFF_COMPRESS_DEFLATE), and the "
        "TIFF writer has no method by any other number: choose "
        "GIMG_TIFF_COMPRESS_NONE, PACKBITS, LZW or DEFLATE"
      : o->tiff_predictor > 2u
      ? "tiff_predictor is above 2: the TIFF writer applies no predictor (0 "
        "or 1) or horizontal differencing (2), and writes no floating-point "
        "samples for Predictor 3 to difference"
      : o->tiff_big_endian > 1u
      ? "tiff_big_endian is above 1: 0 writes \"II\" and 1 writes \"MM\""
      : o->tiff_bigtiff > GIMG_TIFF_BIG_CLASSIC
      ? "tiff_bigtiff is above 2 (GIMG_TIFF_BIG_CLASSIC): the TIFF writer "
        "writes GIMG_TIFF_BIG_AUTO, GIMG_TIFF_BIG_FORCE or "
        "GIMG_TIFF_BIG_CLASSIC only"
      : o->ico_payload > GIMG_ICO_PAYLOAD_PNG
      ? "ico_payload is above 2: it is GIMG_ICO_PAYLOAD_AUTO (0), "
        "GIMG_ICO_PAYLOAD_DIB (1) or GIMG_ICO_PAYLOAD_PNG (2)"
      : o->webp_lossless > GIMG_WEBP_COMPRESS_LOSSY
      ? "webp_lossless is above 1: it is GIMG_WEBP_COMPRESS_LOSSLESS (0) or "
        "GIMG_WEBP_COMPRESS_LOSSY (1)"
      : o->webp_effort > 9u
      ? "webp_effort is above 9: the WebP encoder's effort runs from 0 to 9"
      : o->webp_exact > 1u
      ? "webp_exact is above 1: 0 clears the color under fully transparent "
        "pixels and 1 keeps it"
      : o->cmyk_unstated > GIMG_CMYK_UNSTATED_FULL_INK
      ? "cmyk_unstated is above 1: an unstated CMYK polarity is read as "
        "GIMG_CMYK_UNSTATED_NO_INK (0, 0 is no ink) or "
        "GIMG_CMYK_UNSTATED_FULL_INK (1, 0 is full ink)"
      : NULL;
}
