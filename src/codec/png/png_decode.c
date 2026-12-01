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
 * PNG decode: DEFLATE decompress IDAT, apply filters, produce raster.
 *
 * Specification references:
 * - W3C PNG: https://www.w3.org/TR/PNG/ (Recommendation 10 Nov 2003)
 * - W3C Data representation (filtering, interlace):
 * https://www.w3.org/TR/PNG-DataRep.html
 * - W3C Filter algorithms: https://www.w3.org/TR/PNG-Filters.html
 * - ISO/IEC 15948:2004 (PNG — Portable Network Graphics)
 * - Interlaced data order (Adam7): W3C §2.6
 *   https://www.w3.org/TR/PNG-DataRep.html#DR.Interlaced-data-order
 *
 * --- Internal algorithms and design ---
 *
 * Pipeline: (1) Decompress concatenated IDAT payload (zlib: skip 2-byte header
 * and 4-byte Adler-32, feed middle bytes to DEFLATE). (2) Apply row filters in
 * reverse (None, Sub, Up, Average, Paeth per W3C PNG-Filters). (3) Convert
 * raw samples to raster (grayscale/palette/RGBA, 8/16-bit, scale 1/2/4-bit to
 * 8-bit). For interlaced (Adam7), step (2) is applied per pass; then we
 * reassemble into a single raster by writing each pass into the correct
 * pixel positions (x = x_offset + i*x_step, y = y_offset + j*y_step).
 *
 * Color chunk priority: PNG Third Edition 4.3 Table 1 ranks cICP (1), iCCP
 * (2), sRGB (3), then cHRM and gAMA (4); the highest-ranked chunk the decoder
 * understands is the description and the others are ignored.
 * gimg_png_fill_color_info_from_ancillary() implements this; iCCP payload is
 * decompressed (DEFLATE) with a max size limit (bomb protection) and the
 * decompressed ICC bytes are attached to the raster.
 *
 * Limits: GIMG_Decode_Options.limits (max_decoded_pixels) is enforced before
 * allocating the raster. The compress library DEFLATE decoder is given
 * limits.max_output_bytes (from the same or default limits) to cap decompressed
 * IDAT size.
 *
 * APNG frame assembly: For multi-frame (APNG) we produce a full composited
 * canvas at IHDR dimensions. For each frame index we iterate from 0 to that
 * index: (1) Apply previous frame's dispose (BACKGROUND = clear rect to
 * transparent black; PREVIOUS = restore rect from a saved copy of the canvas
 * before that frame was drawn). (2) If current frame has PREVIOUS, save the
 * current canvas rect before drawing. (3) Decode this frame's raw pixels
 * (DEFLATE + filters), then blend onto canvas: SOURCE = replace rect;
 * OVER = alpha-blend. The returned raster is the canvas after the requested
 * frame. prev_rect is used only to restore for DISPOSE_PREVIOUS.
 */

#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/color/color.h>
#include <ghoti.io/color/cicp.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/options.h>

#include "../../core/color_save_internal.h"
#include "../../container/doc_internal.h"
#include "../../core/alloc_internal.h"
#include "../../core/color_desc_internal.h"
#include "../../core/limits_internal.h"
#include "../../core/safe_math_internal.h"
#include "../../raster/raster_internal.h"
#include "../codec_internal.h"
#include "png_internal.h"

/**
 * @name cHRM
 *
 * cHRM (PNG 11.3.2.1) states the white point and the three primaries as x,y
 * chromaticities, each stored as the value times 100000.  It says nothing
 * about the transfer function, which is gAMA's job; the two are a pair, and a
 * file carrying gAMA alone leaves its gamut to the reader's assumption -
 * which is sRGB's.
 *
 * The payload is carried through exactly.  GCOL_Color_Info stores
 * coordinates rather than a name, so a gamut this library has no name for is
 * still the gamut the file stated; gcol_gamut_identify() is what puts a name
 * to the ones it recognises, and answering "no name" there costs the caller
 * nothing it was given.
 * @{
 */

/**
 * Read a cHRM payload into a gamut.
 *
 * cHRM states all four points, so the result is exact and needs no table.
 * Naming it is gcol_gamut_identify()'s job and is a separate question from
 * carrying it: a gamut with no name here still reaches the caller intact.
 */
static bool gimg_png_gamut_from_chrm(
    const unsigned char * p, size_t len, GCOL_Gamut * out_gamut) {
  if (!p || len < GIMG_PNG_cHRM_LEN) {
    return false;
  }
  double value[8];
  for (unsigned int i = 0; i < 8; i++) {
    uint32_t raw = ((uint32_t)p[i * 4] << 24) |
        ((uint32_t)p[(i * 4) + 1] << 16) | ((uint32_t)p[(i * 4) + 2] << 8) |
        (uint32_t)p[(i * 4) + 3];
    value[i] = (double)raw / GIMG_PNG_cHRM_SCALE;
  }
  out_gamut->white.x = value[0];
  out_gamut->white.y = value[1];
  out_gamut->red.x = value[2];
  out_gamut->red.y = value[3];
  out_gamut->green.x = value[4];
  out_gamut->green.y = value[5];
  out_gamut->blue.x = value[6];
  out_gamut->blue.y = value[7];
  return true;
}
/** @} */

/** @name Colour description from ancillary chunks
 *
 * Priority is PNG Third Edition 4.3 Table 1's: cICP (1), iCCP (2), sRGB (3),
 * cHRM and gAMA (4). "The chunk with the lowest Priority number should take
 * precedence and any higher-numbered chunk types should be ignored", and each
 * chunk "is ignored unless it is the highest-precedence color chunk
 * understood by the decoder" (11.3.2), so one that cannot be read - an iCCP
 * that does not inflate or is not a profile - is reported and the next one
 * down speaks. Until 2026-11-30 sRGB outranked iCCP, so a file carrying both
 * was read as sRGB whatever its profile said; every reference that applies a
 * profile (ImageMagick through libpng, in either chunk order) uses the iCCP.
 *
 * ImageMagick also lets cHRM and gAMA state their halves over an sRGB chunk,
 * against Table 1; GIMG_Decode_Options.png_srgb_chrm_gama =
 * GIMG_PNG_SRGB_CHRM_GAMA_APPLY gives that reading (png_srgb_with_chrm_gama()).
 * Container parsing stays here; H.273 code-point meaning is
 * ::gcol_cicp_to_color_info in libs/color.
 * @{
 */
/** Report a colour chunk this decode could not use: the raster's colour
 * description then comes from the next chunk in priority, or is left unsaid.
 * @p cause is what the chunk is: damaged, or valid and stating what this
 * library cannot hold. Sets *@p fail and returns false when the recovery is
 * refused. */
static bool png_color_recovered(const GIMG_Decode_Options * options,
    uint32_t item_index, const gimg_png_ancillary_t * chunk,
    GIMG_Diag_Cause cause, const char * what, GIMG_Result * fail) {
  GIMG_Result r = gimg_decode_recovered_as(options, cause, "png", item_index,
      GIMG_DIAG_NO_INDEX, chunk->offset, (uint32_t)chunk->type, what);
  if (r != GIMG_OK) {
    *fail = r;
    return false;
  }
  return true;
}

/** What cHRM and gAMA state, read for a description of rank 4 or for an sRGB
 * chunk under GIMG_PNG_SRGB_CHRM_GAMA_APPLY. */
typedef struct {
  GCOL_Gamut gamut;
  bool have_gamut;
  double gamma;    ///< The decoding exponent, light = sample^gamma.
  uint32_t gama;   ///< gAMA's own value (the encoding exponent x 100000).
  bool have_gamma;
} png_chrm_gama_t;

/**
 * Read the first cHRM and gAMA of @p state into @p out, reporting either
 * when it cannot be used (and leaving it out). Returns false when a strict
 * decode refuses that recovery, with *@p fail set.
 */
static bool png_read_chrm_gama(const gimg_png_doc_state_t * state,
    size_t first_chrm, size_t first_gama, const GIMG_Decode_Options * options,
    uint32_t item_index, png_chrm_gama_t * out, GIMG_Result * fail) {
  memset(out, 0, sizeof *out);
  if (first_chrm != (size_t)-1) {
    out->have_gamut =
        gimg_png_gamut_from_chrm(state->ancillary[first_chrm].payload,
            state->ancillary[first_chrm].payload_size, &out->gamut);
    // A white or primary with y of zero, or a gamut with no inverse, is no
    // gamut a transform could use. It used to be kept, and the transform
    // then called the caller's argument invalid.
    if (out->have_gamut && !gimg_color_gamut_usable(&out->gamut)) {
      out->have_gamut = false;
      if (!png_color_recovered(options, item_index,
              &state->ancillary[first_chrm], GIMG_DIAG_CAUSE_DAMAGE,
              gimg_color_msg_chromaticities,
              fail)) {
        return false;
      }
    }
  }
  if (first_gama != (size_t)-1) {
    const unsigned char * p = state->ancillary[first_gama].payload;
    size_t len = state->ancillary[first_gama].payload_size;
    if (len >= 4) {
      uint32_t gama_val = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
          (uint32_t)p[2] << 8 | (uint32_t)p[3];
      // gAMA is the encoding exponent, sample = light^gamma (11.3.2.2: "a
      // gamma of 1/2.2 would be stored as 45455"), and GCOL_TRANSFER_GAMMA's
      // gamma_value the decoding one, light = sample^gamma_value, as libs/color
      // applies it and as a BMP's bV4Gamma states it. Until 2026-11 the chunk's
      // value was stored as it stood, so a gAMA of 45455 decoded as an
      // exponent of 0.45 - a transform into sRGB took a mid-grey 128 to 222 -
      // and the writer, its mirror, wrote 220000 for a gamma of 2.2.
      const double gamma = gama_val > 0
          ? (double)GIMG_PNG_GAMA_SCALE / (double)gama_val
          : 0.0;
      if (gama_val > 0 && gimg_color_gamma_usable(gamma)) {
        out->gamma = gamma;
        out->gama = gama_val;
        out->have_gamma = true;
      }
      else if (gama_val == 0) {
        if (!png_color_recovered(options, item_index,
                &state->ancillary[first_gama], GIMG_DIAG_CAUSE_DAMAGE,
                "gAMA is zero, which PNG does not allow; it was ignored",
                fail)) {
          return false;
        }
      }
      // Past 2^31 - 1, which a PNG four-byte integer may not be (5.1), or a
      // gamma no transform applies (libpng applies none outside 0.01 to 100,
      // which is 1000 to 10000000 here). It used to be kept whatever it was.
      else if (!png_color_recovered(options, item_index,
                   &state->ancillary[first_gama],
                   GIMG_DIAG_CAUSE_UNREPRESENTABLE, gimg_color_msg_gamma,
                   fail)) {
        return false;
      }
    }
  }
  return true;
}

/** gAMA's value beside an sRGB chunk that says the same curve (PNG 11.3.2.5
 * Table 17). */
#define GIMG_PNG_SRGB_GAMA 45455u

/**
 * The sRGB chunk's description in @p out, with what cHRM and gAMA say over it
 * under GIMG_PNG_SRGB_CHRM_GAMA_APPLY: ImageMagick's reading, which Table 1
 * does not give (there sRGB outranks both, and they are ignored). A cHRM
 * naming sRGB's own primaries and white, and the gAMA of 45455 Table 17 pairs
 * with sRGB, agree with the chunk and leave it whole; anything else replaces
 * its half - a gamma of 1.0 beside sRGB reads as linear light, as
 * ImageMagick takes it ("RGB" with gamma 1). Returns false when a strict
 * decode refuses a recovery in either chunk.
 */
static bool png_srgb_with_chrm_gama(const gimg_png_doc_state_t * state,
    size_t first_chrm, size_t first_gama, const GIMG_Decode_Options * options,
    uint32_t item_index, GCOL_Color_Info * out, GIMG_Result * fail) {
  if (!options || options->png_srgb_chrm_gama != GIMG_PNG_SRGB_CHRM_GAMA_APPLY) {
    return true;
  }
  png_chrm_gama_t cg;
  if (!png_read_chrm_gama(
          state, first_chrm, first_gama, options, item_index, &cg, fail)) {
    return false;
  }
  if (cg.have_gamut &&
      gcol_gamut_identify(&cg.gamut, GCOL_GAMUT_TOLERANCE_DEFAULT) !=
          GCOL_PRIMARIES_SRGB) {
    out->gamut = cg.gamut;
    out->primaries_stated = true;
    out->white_stated = true;
  }
  if (cg.have_gamma && cg.gama != GIMG_PNG_SRGB_GAMA) {
    out->transfer = GCOL_TRANSFER_GAMMA;
    out->gamma_value = cg.gamma;
  }
  return true;
}

/*
 * @p out_no_memory, when not NULL, is set when the profile was left out
 * because the memory to inflate it was refused and the decode goes on
 * (lenient).  An animation's decode reads it: the checkpoints its frames
 * took may be what the profile had no room for, and a transient shortage is
 * not to be the picture it returns while they can be given back.
 */
static bool gimg_png_fill_color_info_from_ancillary(
    const gimg_png_doc_state_t * state, const GIMG_Allocator * alloc,
    const GIMG_Limits * limits, GCOL_Color_Info * out_info,
    void ** out_icc_owned, size_t * out_icc_size, bool * out_refused,
    bool * out_no_memory, const GIMG_Decode_Options * options,
    uint32_t item_index, GIMG_Result * fail) {
  *fail = GIMG_OK;
  if (out_refused) {
    *out_refused = false;
  }
  if (out_no_memory) {
    *out_no_memory = false;
  }
  gcol_color_info_default(out_info);
  *out_icc_owned = NULL;
  *out_icc_size = 0;

  size_t first_srgb = (size_t)-1, first_iccp = (size_t)-1,
         first_gama = (size_t)-1, first_cicp = (size_t)-1,
         first_chrm = (size_t)-1;
  for (size_t i = 0; i < state->ancillary_count; i++) {
    gimg_png_chunk_type_t t = state->ancillary[i].type;
    if (t == GIMG_PNG_cICP && first_cicp == (size_t)-1) {
      first_cicp = i;
    }
    else if (t == GIMG_PNG_sRGB && first_srgb == (size_t)-1) {
      first_srgb = i;
    }
    else if (t == GIMG_PNG_iCCP && first_iccp == (size_t)-1) {
      first_iccp = i;
    }
    else if (t == GIMG_PNG_cHRM && first_chrm == (size_t)-1) {
      first_chrm = i;
    }
    else if (t == GIMG_PNG_gAMA && first_gama == (size_t)-1) {
      first_gama = i;
    }
  }

  // PNG Third Edition adds cICP and puts it ahead of everything else: when a
  // frame carries coding-independent code points, they say what the samples
  // mean and the other color chunks do not get a say.
  //
  // What is translated is whatever GCOL_Color_Info can now state, which since
  // the gamut became coordinates is most of what H.273 names. A code point
  // H.273 does not map is left unsaid rather than rounded to a neighbour, and
  // the chunk is kept either way, so nothing is lost.
  if (first_cicp != (size_t)-1) {
    const unsigned char * p = state->ancillary[first_cicp].payload;
    size_t len = state->ancillary[first_cicp].payload_size;
    if (len >= GIMG_PNG_cICP_LEN) {
      unsigned int primaries = p[0];
      unsigned int transfer = p[1];
      unsigned int matrix = p[2];
      unsigned int full_range = p[3];
      // PNG 3rd ed. requires matrix 0 (identity) of an RGB image, and its
      // full-range flag is 0 or 1 (11.3.2.6).  A narrow range is valid, but
      // this decoder does not rescale it, so that chunk and a damaged one are
      // both not understood and the next one down speaks (11.3.2: each is
      // "ignored unless it is the highest-precedence color chunk understood
      // by the decoder"); they differ in what a strict decode calls them.
      // Until 2026-11-30 it left the image without a description whatever
      // else the file carried, and then called a narrow range damage.
      if (matrix != 0u || full_range != 1u) {
        const bool damaged = matrix != 0u || full_range > 1u;
        if (!png_color_recovered(options, item_index,
                &state->ancillary[first_cicp],
                damaged ? GIMG_DIAG_CAUSE_DAMAGE
                        : GIMG_DIAG_CAUSE_UNREPRESENTABLE,
                damaged
                    ? "cICP names a matrix other than identity or a range "
                      "flag past 1, which PNG does not allow; it was ignored, "
                      "and the color chunks below it in precedence speak "
                      "instead"
                    : "cICP states a narrow range, which this library does "
                      "not decode; it was ignored, and the color chunks "
                      "below it in precedence speak instead",
                fail)) {
          return false;
        }
      }
      else {
      // H.273 code point 2 is "unspecified": the file saying nothing, not
      // a value to report.  Any other code the colour library has no
      // mapping for (it names three gamuts and the common transfers) leaves
      // that half of the description unsaid, which used to happen without
      // a word - and with both halves unmapped, an untagged image.
      const bool said = gcol_cicp_to_color_info(primaries, transfer, out_info);
      const bool primaries_lost = primaries != 2u && !out_info->primaries_stated;
      const bool transfer_lost =
          transfer != 2u && out_info->transfer == GCOL_TRANSFER_UNKNOWN;
      if ((primaries_lost || transfer_lost) &&
          !png_color_recovered(options, item_index,
              &state->ancillary[first_cicp],
              GIMG_DIAG_CAUSE_UNREPRESENTABLE,
              "cICP names colour primaries or a transfer function this "
              "library has no description for; that part of the image's "
              "colour description is left unsaid",
              fail)) {
        return false;
      }
      return said;
      }
    }
  }

  if (first_iccp != (size_t)-1) {
    const unsigned char * payload = state->ancillary[first_iccp].payload;
    size_t payload_len = state->ancillary[first_iccp].payload_size;
    const unsigned char * name_end =
        (const unsigned char *)memchr(payload, 0, payload_len);
    bool unusable = false; // A profile read whole and left out, said above.
    if (name_end && name_end - payload + 2 < (ptrdiff_t)payload_len) {
      size_t name_len = (size_t)(name_end - payload);
      uint8_t comp = payload[name_len + 1];
      const unsigned char * zlib_start = payload + name_len + 2;
      size_t zlib_len = payload_len - name_len - 2;
      if (comp == 0 && zlib_len > 6) {
        // The cap on the *decompressed* profile, which is what a zlib bomb in
        // an iCCP chunk would grow into: max_chunk_size bounds the chunk as it
        // sits in the file and says nothing about what it expands to.
        //
        // A caller's cap and the built-in guard part company here as they do
        // everywhere else. The decode simply fails against either, so which
        // one was in force is what decides whether the file is refused or the
        // image comes back untagged, and out_refused is how that reaches the
        // caller.
        //
        // The profile is inflated into a buffer that grows with it, up to the
        // cap. It used to be inflated into the cap itself, taken before its
        // size was known: four mebibytes, or whatever the caller set, for a
        // profile of a few hundred bytes.
        const bool caller_capped = (limits && limits->max_metadata_size != 0u);
        size_t max_out = caller_capped ? limits->max_metadata_size
                                       : GIMG_METADATA_SIZE_DEFAULT;
        unsigned char * decoded = NULL;
        size_t out_len = 0;
        // PNG 11.3.2.3: the profile is a zlib stream like any other, so the
        // same wrapper and Adler-32 checks apply.
        const GIMG_Result zr = gimg_png_zlib_decode_grow(
            zlib_start, zlib_len, max_out, alloc, &decoded, &out_len);
        if (zr == GIMG_ERR_OOM) {
          // The image goes on untagged, as for a profile that does not
          // inflate; it used to without a word. Not a recovery from damage,
          // so a strict decode fails with GIMG_ERR_OOM rather than calling
          // the file corrupt (gimg_left_out()).
          *fail = gimg_decode_left_out(options, GIMG_ERR_OOM, "png",
              item_index, GIMG_DIAG_NO_INDEX, state->ancillary[first_iccp].offset,
              (uint32_t)state->ancillary[first_iccp].type,
              "no memory to inflate the iCCP profile into; the image is left "
              "without a colour description");
          if (out_no_memory) {
            *out_no_memory = *fail == GIMG_OK;
          }
          return false;
        }
        if (zr != GIMG_OK) {
          // Past the cap the caller set is a refusal; anything else - past
          // the built-in guard, or a stream that does not inflate - leaves
          // the image untagged, which is a recovery.
          if (zr == GIMG_ERR_LIMIT && caller_capped && out_refused) {
            *out_refused = true;
            return false;
          }
          // A profile that does not inflate is no profile understood, so
          // the chunks below it speak (until 2026-11-30 the image was left
          // untagged whatever they said).
          if (!png_color_recovered(options, item_index,
                  &state->ancillary[first_iccp],
                  zr == GIMG_ERR_LIMIT ? GIMG_DIAG_CAUSE_LIMIT
                                       : GIMG_DIAG_CAUSE_DAMAGE,
                  "the iCCP profile could not be inflated; it was ignored, "
                  "and the color chunks below it in precedence speak "
                  "instead",
                  fail)) {
            return false;
          }
          unusable = true;
        }
        else {
          // A profile that is not one, or whose matrix and curves describe
          // nothing a transform could use, is left out as a malformed chunk
          // is, and the chunks below it speak instead. It used to be attached,
          // and the transform answered GIMG_ERR_UNSUPPORTED for it.
          const char * why = NULL;
          const GIMG_Result pr =
              gimg_color_profile_check(alloc, decoded, out_len, &why);
          if (pr == GIMG_ERR_OOM) {
            gimg_free(alloc, decoded);
            *fail = gimg_decode_left_out(options, GIMG_ERR_OOM, "png",
                item_index, GIMG_DIAG_NO_INDEX, state->ancillary[first_iccp].offset,
                (uint32_t)state->ancillary[first_iccp].type,
                "no memory to read the iCCP profile; the image is left without "
                "a colour description");
            if (out_no_memory) {
              *out_no_memory = *fail == GIMG_OK;
            }
            return false;
          }
          if (pr != GIMG_OK) {
            gimg_free(alloc, decoded);
            *fail = pr;
            return false;
          }
          if (!why) {
            out_info->primaries_stated = false;
            out_info->white_stated = false;
            out_info->transfer = GCOL_TRANSFER_UNKNOWN;
            out_info->icc_bytes = decoded;
            out_info->icc_size = out_len;
            *out_icc_owned = decoded;
            *out_icc_size = out_len;
            return true;
          }
          gimg_free(alloc, decoded);
          if (!png_color_recovered(options, item_index,
                  &state->ancillary[first_iccp], gimg_color_msg_cause(why), why,
                  fail)) {
            return false;
          }
          unusable = true;
        }
      }
    }
    // No keyword terminator, a compression method other than 0, or no room
    // for a zlib stream: there is no profile to read.  The chunks below it
    // in priority (sRGB, then cHRM and gAMA) speak instead.
    if (!unusable && !png_color_recovered(options, item_index,
            &state->ancillary[first_iccp], GIMG_DIAG_CAUSE_DAMAGE,
            "the iCCP chunk is malformed; it was ignored for the image's "
            "colour description",
            fail)) {
      return false;
    }
  }
  // Rank 3: sRGB, when no cICP or iCCP was understood.
  if (first_srgb != (size_t)-1) {
    const unsigned char * p = state->ancillary[first_srgb].payload;
    size_t len = state->ancillary[first_srgb].payload_size;
    if (len >= 1) {
      unsigned int intent = (unsigned int)p[0];
      if (intent > 3) {
        if (!png_color_recovered(options, item_index,
                &state->ancillary[first_srgb], GIMG_DIAG_CAUSE_DAMAGE,
                "sRGB names a rendering intent past 3; perceptual (0) was used",
                fail)) {
          return false;
        }
        intent = 0;
      }
      (void)gcol_color_info_set_gamut(out_info, GCOL_PRIMARIES_SRGB);
      out_info->transfer = GCOL_TRANSFER_SRGB;
      out_info->intent = (GCOL_Rendering_Intent)intent;
      return png_srgb_with_chrm_gama(state, first_chrm, first_gama, options,
          item_index, out_info, fail);
    }
  }
  // Rank 4: gAMA and cHRM, a pair rather than alternatives: one states the
  // transfer and the other the gamut, and a file may carry either or both.
  // Read whichever is there and say nothing about the half that is absent - a
  // gamma with no cHRM leaves the gamut to the reader's assumption.
  png_chrm_gama_t cg;
  if (!png_read_chrm_gama(
          state, first_chrm, first_gama, options, item_index, &cg, fail)) {
    return false;
  }
  bool said_something = false;
  if (cg.have_gamma) {
    out_info->transfer = GCOL_TRANSFER_GAMMA;
    out_info->gamma_value = cg.gamma;
    said_something = true;
  }
  if (cg.have_gamut) {
    // cHRM states all four points, so both halves are present.
    out_info->gamut = cg.gamut;
    out_info->primaries_stated = true;
    out_info->white_stated = true;
    said_something = true;
  }
  return said_something;
}
/** @} */

GIMG_NODISCARD GIMG_Result gimg_png_color_chunks_say(
    const gimg_png_doc_state_t * state, const GIMG_Allocator * alloc,
    const GIMG_Limits * limits, const GCOL_Color_Info * info, bool * out) {
  *out = false;
  const uint8_t readings[2] = {GIMG_PNG_SRGB_CHRM_GAMA_IGNORE,
      GIMG_PNG_SRGB_CHRM_GAMA_APPLY};
  for (size_t i = 0; i < 2u && !*out; i++) {
    GIMG_Decode_Options o;
    gimg_decode_options_default(&o);
    o.png_srgb_chrm_gama = readings[i];
    GCOL_Color_Info said;
    void * icc_owned = NULL;
    size_t icc_size = 0;
    bool refused = false;
    bool no_memory = false;
    GIMG_Result fail = GIMG_OK;
    const bool something = gimg_png_fill_color_info_from_ancillary(state,
        alloc, limits, &said, &icc_owned, &icc_size, &refused, &no_memory, &o,
        0u, &fail);
    if (!something) {
      gcol_color_info_default(&said);
    }
    *out = fail == GIMG_OK && !no_memory && gimg_color_info_same(&said, info);
    gimg_free(alloc, icc_owned);
    if (no_memory) {
      return GIMG_ERR_OOM;
    }
    if (fail != GIMG_OK) {
      return fail;
    }
  }
  return GIMG_OK;
}

/** The palette-index recovery (PNG 11.2.3), shared by the two decode paths. */
static const char * const kPngBadIndex =
    "a palette index is past the PLTE entries; those pixels were decoded as "
    "opaque black";

/** APNG frame compositing: blend frame rectangle onto canvas at (fx,fy).
 * SOURCE (blend_op 0): replace canvas region with frame pixels.
 * OVER (blend_op 1): Porter-Duff over operator (non-premultiplied). RGBA8 uses
 * 8-bit alpha; RGBA16 uses 64-bit intermediates (sc*sa + dc*inv_sa) and
 * divides by 65535 to avoid overflow. Grayscale/gray+alpha without alpha
 * channel are treated as replace. Order: caller must apply dispose (NONE/
 * BACKGROUND/PREVIOUS) to the canvas before calling this; then this blends
 * the decoded frame. See APNG spec and formats/png.md. */
static void gimg_png_apng_blend_frame(unsigned char * canvas,
    size_t canvas_stride, uint32_t canvas_w, uint32_t canvas_h,
    const unsigned char * frame_pixels, size_t frame_stride, uint32_t fx,
    uint32_t fy, uint32_t fw, uint32_t fh, size_t bpp, int blend_over) {
  // The loader refuses a frame that does not fit the canvas, so this should
  // never have anything to clip. It clips anyway: every loop below writes to
  // canvas + (fy + y) * stride + fx * bpp, so a frame rectangle that reaches
  // past the edge is a heap write past the end of the canvas - which is what
  // this used to do, for any file that declared one.
  //
  // The first sentence is a claim about another function, so it was checked
  // rather than assumed: png_apng_frame_outside_canvas.png and
  // png_apng_frame_zero_size.png both come back GIMG_ERR_FORMAT from the
  // load, while png_apng_frame_inside_canvas.png loads and decodes both its
  // frames. That is why these three tests never fire, and it is also why they
  // stay - they are what stands between a future loosening there and a heap
  // overflow here.
  if (fx >= canvas_w || fy >= canvas_h) {
    return;
  }
  if (fw > canvas_w - fx) {
    fw = canvas_w - fx;
  }
  if (fh > canvas_h - fy) {
    fh = canvas_h - fy;
  }
  if (bpp == 1 || bpp == 2) {
    // Grayscale at 8 or 16 bits.  Neither carries alpha, so BLEND_OP_OVER has
    // nothing to blend and both replace; the two were written out separately
    // and were identical line for line, which only gave them somewhere to
    // drift apart.  The `bpp` multiplier is what distinguishes them.
    for (uint32_t y = 0; y < fh; y++) {
      unsigned char * dst =
          canvas + (size_t)(fy + y) * canvas_stride + (size_t)fx * bpp;
      const unsigned char * src = frame_pixels + (size_t)y * frame_stride;
      memcpy(dst, src, (size_t)fw * bpp);
    }
    return;
  }
  if (bpp == 4) {
    // RGBA8
    for (uint32_t y = 0; y < fh; y++) {
      unsigned char * dst =
          canvas + (size_t)(fy + y) * canvas_stride + (size_t)fx * 4u;
      const unsigned char * src = frame_pixels + (size_t)y * frame_stride;
      for (uint32_t x = 0; x < fw; x++) {
        unsigned int sa = (unsigned int)src[3];
        if (!blend_over || sa == 255) {
          dst[0] = src[0];
          dst[1] = src[1];
          dst[2] = src[2];
          dst[3] = src[3];
        }
        else if (sa != 0) {
          // Porter-Duff Over, non-premultiplied (PNG "Alpha Channel
          // Processing", which APNG's BLEND_OP_OVER refers to):
          //   Ao = As + Ad*(1-As)
          //   Co = (Cs*As + Cd*Ad*(1-As)) / Ao
          // The destination's own alpha weights its colour, and the result is
          // divided by the composite alpha.  Dropping both - which is what
          // this did - is only correct when the destination is opaque, and
          // the error is not subtle: over a fully transparent pixel the
          // spec says the destination contributes nothing, while the
          // simplified form mixes in the colour stored behind its zero
          // alpha.  A canvas is transparent wherever no frame has painted
          // yet, so that is the common case, not a corner.
          //
          // Scaled to integers: with As = sa/255, Ad = da/255 and
          // (1-As) = inv_sa/255, both sides carry 255^2, leaving
          //   Co = (Cs*sa*255 + Cd*da*inv_sa) / (sa*255 + da*inv_sa)
          //   Ao = (sa*255 + da*inv_sa) / 255
          // The widest intermediate is 255*255*255, well inside uint32.
          const unsigned int inv_sa = 255u - sa;
          const unsigned int da = (unsigned int)dst[3];
          const unsigned int ao = sa * 255u + da * inv_sa; // never 0: sa > 0
          dst[0] = (unsigned char)(
              ((unsigned int)src[0] * sa * 255u + (unsigned int)dst[0] * da * inv_sa) / ao);
          dst[1] = (unsigned char)(
              ((unsigned int)src[1] * sa * 255u + (unsigned int)dst[1] * da * inv_sa) / ao);
          dst[2] = (unsigned char)(
              ((unsigned int)src[2] * sa * 255u + (unsigned int)dst[2] * da * inv_sa) / ao);
          dst[3] = (unsigned char)(ao / 255u);
        }
        src += 4;
        dst += 4;
      }
    }
    return;
  }
  if (bpp == 8) {
    // RGBA16: Porter-Duff Over (non-premultiplied). Per APNG / compositing:
    //   Co = (Cs*As + Cd*Ad*(1-As))/(Ao), Ao = As + Ad*(1-As).
    // For opaque destination (Ad=65535): Ao=65535, Co = (Cs*As + Cd*(65535-As))/65535.
    // 64-bit intermediates to avoid overflow (sc*sa + dc*inv_sa can exceed 2^32).
    for (uint32_t y = 0; y < fh; y++) {
      unsigned char * dst =
          canvas + (size_t)(fy + y) * canvas_stride + (size_t)fx * 8u;
      const unsigned char * src = frame_pixels + (size_t)y * frame_stride;
      if (!blend_over) {
        memcpy(dst, src, (size_t)fw * 8u);
      }
      else {
        for (uint32_t x = 0; x < fw; x++) {
          uint16_t sa = gimg_png_ld16(src + 6);
          if (sa == 65535) {
            memcpy(dst, src, 8);
          }
          else if (sa != 0) {
            const uint32_t inv_sa = 65535u - (uint32_t)sa;
            const uint32_t da =
                (uint32_t)gimg_png_ld16(dst + 6);
            // See the eight-bit branch: the destination's alpha weights its
            // colour and the result is divided by the composite alpha.  This
            // used the opaque-destination simplification its own comment
            // described, which is wrong wherever the canvas is not yet fully
            // painted.
            const uint64_t ao =
                (uint64_t)sa * 65535u + (uint64_t)da * inv_sa; // sa > 0
            for (int c = 0; c < 4; c++) {
              uint16_t sc = gimg_png_ld16(src + c * 2);
              uint16_t dc = gimg_png_ld16(dst + c * 2);
              uint32_t v;
              if (c < 3) {
                const uint64_t sum = (uint64_t)sc * (uint64_t)sa * 65535u +
                    (uint64_t)dc * (uint64_t)da * inv_sa;
                v = (uint32_t)(sum / ao);
              }
              else {
                v = (uint32_t)(ao / 65535u);
              }
              if (v > 65535u) {
                v = 65535u;
              }
              gimg_png_st16(dst + c * 2, (uint16_t)v);
            }
          }
          src += 8;
          dst += 8;
        }
      }
    }
  }
}

/** The rectangle of @p fctl on a @p canvas_w x @p canvas_h canvas, clipped
 * to it: the frames' own writes go through it, so a rectangle past the edge
 * would be a write past the end of the buffer.  The loader refuses such a
 * frame; this is the second line of that defense and not a substitute. */
static void apng_clip(const gimg_png_fctl_t * fctl, uint32_t canvas_w,
    uint32_t canvas_h, uint32_t * x, uint32_t * y, uint32_t * w,
    uint32_t * h) {
  *x = fctl->x_offset;
  *y = fctl->y_offset;
  *w = fctl->width;
  *h = fctl->height;
  if (*x >= canvas_w || *y >= canvas_h) {
    *w = *h = 0;
    return;
  }
  if (*w > canvas_w - *x) {
    *w = canvas_w - *x;
  }
  if (*h > canvas_h - *y) {
    *h = canvas_h - *y;
  }
}

/** Whether frame @p b's clipped rectangle holds all of frame @p a's. */
static bool apng_rect_covers(const gimg_png_doc_state_t * state, size_t b,
    size_t a) {
  uint32_t ax, ay, aw, ah, bx, by, bw, bh;
  apng_clip(&state->frames[a].fctl, state->ihdr.width, state->ihdr.height,
      &ax, &ay, &aw, &ah);
  apng_clip(&state->frames[b].fctl, state->ihdr.width, state->ihdr.height,
      &bx, &by, &bw, &bh);
  if (aw == 0u || ah == 0u) {
    return true;
  }
  return bx <= ax && by <= ay && (uint64_t)bx + bw >= (uint64_t)ax + aw &&
      (uint64_t)by + bh >= (uint64_t)ay + ah;
}

/**
 * Whether some frame of the animation can show the transparent black the
 * APNG extension's output buffer starts as. In a colour type with no alpha a
 * frame's own rectangle is opaque, so transparency enters only where the
 * first frame does not cover the canvas, where a frame before the last is
 * disposed to the background, and where one is disposed to the previous
 * content while that content can hold some: the first frame's (the empty
 * buffer), or one after a frame disposed to the background or the previous
 * content. The last two show only where the next frame does not draw over
 * the disposed rectangle; when it does, the canvas is opaque again, which is
 * why each is judged against the next frame alone. A PREVIOUS after a frame
 * disposed to NONE restores what that frame drew over an opaque canvas.
 * Decided from the frame control blocks alone, so every frame of one file is
 * one format; it can say a file may show transparency that a PREVIOUS then
 * restores as opaque (such a file decodes to opaque RGBA), never the reverse.
 */
static bool apng_canvas_can_be_transparent(const gimg_png_doc_state_t * state) {
  const size_t n = state->frame_count;
  if (!state->frames || n == 0u) {
    return false;
  }
  uint32_t x, y, w, h;
  apng_clip(&state->frames[0].fctl, state->ihdr.width, state->ihdr.height, &x,
      &y, &w, &h);
  if (x != 0u || y != 0u || w != state->ihdr.width ||
      h != state->ihdr.height) {
    return true;
  }
  for (size_t i = 0; i + 1u < n; i++) {
    const uint8_t d = state->frames[i].fctl.dispose_op;
    const uint8_t before = i > 0u ? state->frames[i - 1u].fctl.dispose_op : 0u;
    const bool clears = d == 1u ||
        (d == 2u && (i == 0u || before == 1u || before == 2u));
    if (clears && !apng_rect_covers(state, i + 1u, i)) {
      return true;
    }
  }
  return false;
}

/**
 * Draw APNG frames up to @p index on @p view's canvas: from the latest canvas
 * the cache holds at or below it, or from transparent black.  `view->aux` is
 * the saved rectangle for DISPOSE_PREVIOUS.  What a kept canvas is: the
 * canvas as frame `next - 1` left it, *before* that frame's own disposal,
 * which is applied at the top of the next iteration from the frame's control
 * block alone, with the rectangle that frame saved when it disposes to the
 * previous content (only that frame's rectangle is ever read back).  The
 * checkpoints this decode draws through are taken when @p pass may.
 */
GIMG_NODISCARD static GIMG_Result apng_draw(gimg_png_doc_state_t * state,
    gimg_anim_pass_t * pass, const GIMG_Allocator * a, const GIMG_Limits * lim,
    size_t index, const GIMG_Pixel_Format * fmt, size_t bpp_out,
    const gimg_anim_view_t * view, const GIMG_Decode_Options * lopt) {
  const gimg_png_ihdr_t * ihdr = &state->ihdr;
  const uint32_t canvas_w = ihdr->width;
  const uint32_t canvas_h = ihdr->height;
  unsigned char * canvas = view->canvas;
  unsigned char * prev_rect = view->aux;
  const size_t canvas_stride = view->stride;
  const size_t canvas_bytes = view->canvas_bytes;
  memset(canvas, 0, canvas_bytes);
  memset(prev_rect, 0, canvas_bytes);
  size_t start = 0;
  int flag = 0;
  void * no_seq = NULL;
  GIMG_Result ar =
      gimg_anim_cache_resume(pass, index, view, lopt, &start, &flag, &no_seq);
  if (ar != GIMG_OK) {
    return ar;
  }
  // APNG canvas loop: for each frame up to the requested index, apply
  // previous frame's dispose (BACKGROUND or PREVIOUS), then save rect for
  // PREVIOUS if needed, decode this frame, and blend onto canvas.
  for (size_t i = start; i <= index; i++) {
    const gimg_png_fctl_t * fctl = &state->frames[i].fctl;
    if (i > start) {
      // The input to frame i: worth keeping at a checkpoint's frame, with the
      // rectangle frame i - 1 saved when it disposes to it.
      const bool with_rect = state->frames[i - 1].fctl.dispose_op == 2;
      if (gimg_anim_cache_wants(pass, i, view,
              with_rect ? 2u * canvas_bytes : canvas_bytes)) {
        gimg_anim_cache_checkpoint(pass, i, 0, view, with_rect, NULL);
      }
    }
    uint32_t fx, fy, fw, fh;
    apng_clip(fctl, canvas_w, canvas_h, &fx, &fy, &fw, &fh);
    if (i > 0) {
      const gimg_png_fctl_t * prev_fctl = &state->frames[i - 1].fctl;
      uint32_t px, py, pw, ph;
      apng_clip(prev_fctl, canvas_w, canvas_h, &px, &py, &pw, &ph);
      if (prev_fctl->dispose_op == 1) {
        // BACKGROUND: clear previous frame rect to transparent black.
        for (uint32_t y = 0; y < ph; y++) {
          unsigned char * row = canvas + (size_t)(py + y) * canvas_stride +
              (size_t)px * bpp_out;
          memset(row, 0, (size_t)pw * bpp_out);
        }
      }
      else if (prev_fctl->dispose_op == 2) {
        // PREVIOUS: restore previous frame rect from prev_rect.
        for (uint32_t y = 0; y < ph; y++) {
          unsigned char * dst = canvas + (size_t)(py + y) * canvas_stride +
              (size_t)px * bpp_out;
          const unsigned char * src = prev_rect +
              (size_t)(py + y) * canvas_stride + (size_t)px * bpp_out;
          memcpy(dst, src, (size_t)pw * bpp_out);
        }
      }
    }
    if (fctl->dispose_op == 2) {
      // Save current canvas content at this frame's rect before we draw.
      for (uint32_t y = 0; y < fh; y++) {
        const unsigned char * src = canvas +
            (size_t)(fy + y) * canvas_stride + (size_t)fx * bpp_out;
        unsigned char * dst = prev_rect + (size_t)(fy + y) * canvas_stride +
            (size_t)fx * bpp_out;
        memcpy(dst, src, (size_t)fw * bpp_out);
      }
    }
    void * frame_pixels = NULL;
    size_t frame_stride = 0;
    uint32_t dec_fw = 0, dec_fh = 0;
    bool bad_index = false;
    const char * damage = NULL;
    GIMG_Result dr = gimg_png_decode_one_apng_frame(state, ihdr, i, fmt, a,
        lim, &frame_pixels, &frame_stride, &dec_fw, &dec_fh, &bad_index,
        &damage);
    if (dr == GIMG_OK && damage) {
      dr = gimg_decode_recovered(lopt, "png", (uint32_t)i, GIMG_DIAG_NO_INDEX,
          state->frames[i].data_offset, (uint32_t)state->frames[i].data_type,
          damage);
      if (dr != GIMG_OK) {
        gimg_free(a, frame_pixels);
        return dr;
      }
    }
    if (dr == GIMG_OK && bad_index) {
      dr = gimg_decode_recovered(lopt, "png", (uint32_t)i, GIMG_DIAG_NO_INDEX,
          state->frames[i].data_offset, (uint32_t)state->frames[i].data_type,
          kPngBadIndex);
      if (dr != GIMG_OK) {
        gimg_free(a, frame_pixels);
      }
    }
    if (dr != GIMG_OK) {
      return dr;
    }
    gimg_png_apng_blend_frame(canvas, canvas_stride, canvas_w, canvas_h,
        (const unsigned char *)frame_pixels, frame_stride, fx, fy, dec_fw,
        dec_fh, bpp_out, (state->frames[i].fctl.blend_op == 1) ? 1 : 0);
    gimg_free(a, frame_pixels);
  }
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_png_decode(GIMG_Codec * codec, const GIMG_Item * item,
    const GIMG_Decode_Options * options, GIMG_Raster ** out_raster) {
  if (!codec || !item || !out_raster) {
    return GIMG_ERR_INTERNAL;
  }
  *out_raster = NULL;

  const GIMG_Doc * doc = item->doc;
  if (!doc || !doc->codec_private) {
    return GIMG_ERR_UNSUPPORTED;
  }
  // Allow decode when the codec that loaded the doc is the same as the one
  // requesting decode (pointer match), or when they match by name (handles
  // save path where codec comes from gimg_codec_by_name and may differ by
  // pointer from doc->loaded_by_codec in some link scenarios).
  const GIMG_Codec * doc_codec = doc->loaded_by_codec;
  if (!doc_codec ||
      (doc_codec != codec &&
          (!gimg_codec_name(doc_codec) || !gimg_codec_name(codec) ||
              strcmp(gimg_codec_name(doc_codec), gimg_codec_name(codec)) !=
                  0))) {
    return GIMG_ERR_UNSUPPORTED;
  }

  gimg_png_doc_state_t * state = (gimg_png_doc_state_t *)doc->codec_private;

  const gimg_png_ihdr_t * ihdr = &state->ihdr;
  uint32_t frame_width = ihdr->width;
  uint32_t frame_height = ihdr->height;
  const unsigned char * idat_ptr = state->idat;
  size_t idat_len = state->idat_size;

  // The static image that is not a frame is the item after the last frame,
  // and is decoded as a still PNG is.
  const bool static_item =
      state->has_static && item->index == state->frame_count;
  if (state->is_apng && state->frames && !static_item) {
    if (item->index >= state->frame_count) {
      return GIMG_ERR_UNSUPPORTED;
    }
    // APNG: return full composited canvas (IHDR dimensions) with dispose/blend
    // applied.
    {
      const GIMG_Allocator * a = gimg_alloc_or_default(codec->allocator);
      const GIMG_Limits * lim = options ? options->limits : NULL;
      uint32_t canvas_w = ihdr->width;
      uint32_t canvas_h = ihdr->height;
      size_t canvas_pixels = 0;
      if (gimg_safe_pixel_count(canvas_w, canvas_h, &canvas_pixels) !=
          GIMG_OK) {
        return GIMG_ERR_LIMIT;
      }
      size_t max_px = (lim && lim->max_decoded_pixels != 0)
          ? lim->max_decoded_pixels
          : canvas_pixels;
      if (canvas_pixels > max_px) {
        return GIMG_ERR_LIMIT;
      }
      bool use_trns = (state->trns && state->trns_size > 0);
      // The APNG extension's output buffer starts fully transparent black,
      // and dispose_op BACKGROUND clears to it, whatever the colour type: a
      // grayscale animation whose frames can leave the canvas transparent is
      // gray with alpha, which this library holds as RGBA
      // (apng_canvas_can_be_transparent). GIMG_PNG_GRAY_CANVAS_OPAQUE keeps
      // Pillow's reading, a canvas with no alpha. A tRNS key already gives
      // the frames alpha, and one whose frames always cover the canvas stays
      // gray.
      const bool gray_opaque = (options &&
              options->png_gray_canvas == GIMG_PNG_GRAY_CANVAS_OPAQUE) ||
          !apng_canvas_can_be_transparent(state);
      const GIMG_Pixel_Format * fmt = NULL;
      switch (ihdr->color_type) {
      case 0:
        fmt = (ihdr->bit_depth <= 8)
            ? (use_trns || !gray_opaque ? &GIMG_PIXEL_RGBA8 : &GIMG_PIXEL_GRAY8)
            : (use_trns || !gray_opaque ? &GIMG_PIXEL_RGBA16
                                        : &GIMG_PIXEL_GRAY16);
        break;
      case 2:
        fmt = (ihdr->bit_depth <= 8) ? &GIMG_PIXEL_RGBA8 : &GIMG_PIXEL_RGBA16;
        break;
      case 3:
        fmt = &GIMG_PIXEL_RGBA8;
        break;
      case 4:
        fmt = (ihdr->bit_depth <= 8) ? &GIMG_PIXEL_RGBA8 : &GIMG_PIXEL_RGBA16;
        break;
      case 6:
        fmt = (ihdr->bit_depth <= 8) ? &GIMG_PIXEL_RGBA8 : &GIMG_PIXEL_RGBA16;
        break;
      default:
        return GIMG_ERR_FORMAT;
      }
      size_t bpp_out = gimg_raster_bytes_per_pixel(fmt);
      // The canvas is the IHDR's, and both of its dimensions are the file's
      // to choose.  A byte size that wraps would give a small canvas that
      // every frame is then clipped against the large one for.
      size_t canvas_stride = 0;
      size_t canvas_bytes = 0;
      if (!gcu_safe_mul_size((size_t)canvas_w, bpp_out, &canvas_stride) ||
          canvas_stride > SIZE_MAX - (GIMG_DEFAULT_STRIDE_ALIGNMENT - 1)) {
        return GIMG_ERR_LIMIT;
      }
      if (canvas_stride % GIMG_DEFAULT_STRIDE_ALIGNMENT) {
        canvas_stride = (canvas_stride + GIMG_DEFAULT_STRIDE_ALIGNMENT - 1) &
            ~(size_t)(GIMG_DEFAULT_STRIDE_ALIGNMENT - 1);
      }
      if (!gcu_safe_mul_size(canvas_stride, (size_t)canvas_h, &canvas_bytes)) {
        return GIMG_ERR_LIMIT;
      }
      // Recoveries are gathered here whatever the caller asked for: the
      // ones made drawing the frames go into the cache's log, and the
      // caller's list receives the lot at the end.
      GIMG_Diagnostics local;
      GIMG_Decode_Options lopt;
      gimg_decode_options_default(&lopt);
      unsigned char * canvas = NULL;
      unsigned char * prev_rect = NULL;
      // The cache is consulted only for a document with a second frame,
      // because a one-frame animation has nobody to hand a head start to
      // (the pass comes back without a cache).
      gimg_anim_pass_t pass;
      gimg_anim_pass_begin(&pass, &state->cache, options);
      gimg_anim_view_t view;
      memset(&view, 0, sizeof(view));
      size_t frames_recovered = 0;
      bool icc_no_memory = false;
      GIMG_Result ar;
      // One attempt is everything that can fail: the frames, the raster and
      // its colour description (an iCCP is inflated for it).  The checkpoints
      // the frames took could be what any of it runs out of memory for.
      for (;;) {
        gimg_diagnostics_default(&local);
        local.allocator = a;
        if (options) {
          lopt = *options;
        }
        else {
          gimg_decode_options_default(&lopt);
        }
        lopt.diagnostics = &local;
        icc_no_memory = false;
        canvas = (unsigned char *)gimg_malloc(a, canvas_bytes);
        // prev_rect: for DISPOSE_PREVIOUS the frame rect is saved before
        // drawing.
        prev_rect = canvas ? (unsigned char *)gimg_malloc(a, canvas_bytes)
                           : NULL;
        if (!prev_rect) {
          ar = GIMG_ERR_OOM;
        }
        else {
          // The key keeps a canvas kept under one reading of a gray file
          // from starting a decode under the other.
          const gimg_anim_view_t v = {canvas, canvas_bytes, canvas_stride,
              prev_rect, fmt == &GIMG_PIXEL_GRAY8 || fmt == &GIMG_PIXEL_GRAY16
                  ? 1u
                  : 0u,
              NULL, NULL};
          view = v;
          ar = apng_draw(state, &pass, a, lim, item->index, fmt, bpp_out,
              &view, &lopt);
        }
        if (ar == GIMG_OK) {
          // What the frames recovered from, for the cache's log; what
          // follows is about the raster, not a frame, and stays out of it.
          frames_recovered = local.count;
          ar = gimg_raster_create_with_allocator(a, canvas_w, canvas_h, fmt,
              GIMG_RASTER_OWNED, canvas, canvas_stride, out_raster);
          if (ar == GIMG_OK) {
            canvas = NULL; // the raster's now
            GCOL_Color_Info color_info;
            void * icc_owned = NULL;
            size_t icc_size = 0;
            bool icc_refused = false;
            GIMG_Result cr = GIMG_OK;
            if (gimg_png_fill_color_info_from_ancillary(state, a,
                    options ? options->limits : NULL, &color_info, &icc_owned,
                    &icc_size, &icc_refused, &icc_no_memory, &lopt,
                    (uint32_t)item->index, &cr)) {
              // As for a still image: a canvas whose description could not
              // be attached (the profile's copy refused) is not returned
              // without it.
              ar = gimg_raster_set_color_info_own(*out_raster, &color_info);
              if (icc_owned) {
                gimg_free(a, icc_owned);
              }
              if (ar != GIMG_OK) {
                gimg_raster_destroy(*out_raster);
                *out_raster = NULL;
              }
            }
            else if (icc_refused || cr != GIMG_OK) {
              // The raster owns the canvas by now; freeing the canvas here
              // as well was a double free once the caller destroyed the
              // raster.
              gimg_raster_destroy(*out_raster);
              *out_raster = NULL;
              ar = icc_refused ? GIMG_ERR_LIMIT : cr;
            }
          }
        }
        // A profile a lenient decode left out for want of memory is an
        // attempt that ran out of memory like any other: while the
        // checkpoints it took can be given back, it is made again without
        // them, rather than returning the canvas untagged (with a warning
        // about memory the cache was holding) as it used to.
        bool again = false;
        if (ar != GIMG_OK) {
          again = gimg_anim_pass_retry(&pass, ar);
        }
        else if (icc_no_memory && gimg_anim_pass_retry(&pass, GIMG_ERR_OOM)) {
          gimg_raster_destroy(*out_raster);
          *out_raster = NULL;
          again = true;
        }
        if (!again) {
          break;
        }
        // The checkpoints this attempt took may be what it ran out of
        // memory for; they are gone now, and it is made again without them.
        gimg_free(a, prev_rect);
        gimg_free(a, canvas);
        prev_rect = NULL;
        canvas = NULL;
        gimg_diagnostics_destroy(&local);
      }
      if (ar != GIMG_OK) {
        gimg_free(a, canvas);
        canvas = NULL;
      }
      // The caller's list gets what this decode gathered, refusal included;
      // a list that cannot take it fails the decode, as anywhere else.
      if (options && options->diagnostics &&
          gimg_anim_pass_forward(&pass, options->diagnostics, &local) !=
              GIMG_OK &&
          ar == GIMG_OK) {
        gimg_raster_destroy(*out_raster);
        *out_raster = NULL;
        ar = GIMG_ERR_OOM;
      }
      // Last, once nothing can fail: the log and the head.  The raster's
      // pixels are the canvas the loop ended on.
      if (ar == GIMG_OK) {
        GIMG_Diagnostics frames = local;
        frames.count = frames_recovered;
        view.canvas = (unsigned char *)gimg_raster_pixels(*out_raster);
        gimg_anim_cache_finish(&pass, item->index, 0, &view,
            state->frames[item->index].fctl.dispose_op == 2, NULL, NULL, NULL,
            &frames);
      }
      gimg_free(a, prev_rect);
      gimg_diagnostics_destroy(&local);
      return ar;
    }
  }
  else if (!static_item && item->index >= 1) {
    return GIMG_ERR_UNSUPPORTED;  // Single-frame only for non-APNG.
  }

  if (ihdr->interlace_method > 1) {
    return GIMG_ERR_UNSUPPORTED;
  }

  if (!idat_ptr) {
    return GIMG_ERR_FORMAT;
  }
  const GIMG_Allocator * alloc = codec->allocator;
  alloc = gimg_alloc_or_default(alloc);
  const GIMG_Limits * limits = options ? options->limits : NULL;

  // Select output format and whether we need alpha from tRNS.
  bool use_trns = (state->trns && state->trns_size > 0);
  const GIMG_Pixel_Format * format = NULL;
  switch (ihdr->color_type) {
  case 0:
    if (ihdr->bit_depth <= 8) {
      format = use_trns ? &GIMG_PIXEL_RGBA8 : &GIMG_PIXEL_GRAY8;
    }
    else {
      format = use_trns ? &GIMG_PIXEL_RGBA16 : &GIMG_PIXEL_GRAY16;
    }
    break;
  case 2:
    format = (ihdr->bit_depth <= 8) ? &GIMG_PIXEL_RGBA8 : &GIMG_PIXEL_RGBA16;
    break;
  case 3:
    format = &GIMG_PIXEL_RGBA8; // Palette always expanded to RGBA8 (+ tRNS).
    break;
  case 4:
    format = (ihdr->bit_depth <= 8) ? &GIMG_PIXEL_RGBA8 : &GIMG_PIXEL_RGBA16;
    break;
  case 6:
    format = (ihdr->bit_depth <= 8) ? &GIMG_PIXEL_RGBA8 : &GIMG_PIXEL_RGBA16;
    break;
  default:
    return GIMG_ERR_FORMAT;
  }
  if (ihdr->color_type == 3 && (!state->plte || state->plte_size == 0)) {
    return GIMG_ERR_FORMAT;
  }

  void * pixels = NULL;
  size_t stride = 0;
  bool bad_index = false;
  const char * damage = NULL;
  GIMG_Result r = gimg_png_decode_idat_to_pixels(state, ihdr, idat_ptr,
      idat_len, frame_width, frame_height, format, alloc, limits, false,
      &pixels, &stride, &bad_index, &damage);
  if (r != GIMG_OK) {
    return r;
  }
  if (damage) {
    r = gimg_decode_recovered(options, "png", (uint32_t)item->index,
        GIMG_DIAG_NO_INDEX, state->idat_offset, (uint32_t)GIMG_PNG_IDAT,
        damage);
    if (r != GIMG_OK) {
      gimg_free(alloc, pixels);
      return r;
    }
  }
  if (bad_index) {
    r = gimg_decode_recovered(options, "png", 0u, GIMG_DIAG_NO_INDEX,
        state->idat_offset, (uint32_t)GIMG_PNG_IDAT, kPngBadIndex);
    if (r != GIMG_OK) {
      gimg_free(alloc, pixels);
      return r;
    }
  }
  r = gimg_raster_create_with_allocator(alloc, frame_width,
      frame_height, format, GIMG_RASTER_OWNED, pixels, stride, out_raster);
  if (r != GIMG_OK) {
    gimg_free(alloc, pixels);
    return r;
  }

  // Apply color chunks (cICP > iCCP > sRGB > cHRM/gAMA); store in raster color_info.
  {
    GCOL_Color_Info color_info;
    void * icc_owned = NULL;
    size_t icc_size = 0;
    bool icc_refused = false;
    GIMG_Result cr = GIMG_OK;
    if (gimg_png_fill_color_info_from_ancillary(state, alloc, limits,
            &color_info, &icc_owned, &icc_size, &icc_refused, NULL, options,
            (uint32_t)item->index, &cr)) {
      r = gimg_raster_set_color_info_own(*out_raster, &color_info);
      if (icc_owned) {
        gimg_free(alloc, icc_owned);
      }
      if (r != GIMG_OK) {
        gimg_raster_destroy(*out_raster);
        *out_raster = NULL;
        return r;
      }
    }
    else if (icc_refused || cr != GIMG_OK) {
      gimg_raster_destroy(*out_raster);
      *out_raster = NULL;
      return icc_refused ? GIMG_ERR_LIMIT : cr;
    }
  }

  return GIMG_OK;
}
