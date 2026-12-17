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
 * BMP color management: the BITMAPV4HEADER and BITMAPV5HEADER color fields.
 *
 * --- Internal algorithms and design ---
 *
 * A V4 header adds a color space type, three CIE endpoints and a gamma per
 * channel; a V5 header adds a rendering intent and, for PROFILE_EMBEDDED, an
 * ICC profile stored elsewhere in the file.  All of it used to be skipped, so
 * a V5 file with a real profile decoded as untagged and lost it.
 *
 * What is translated is only what GCOL_Color_Info can hold, which is the same
 * rule the PNG codec applies to cICP: a color space this model cannot state
 * is left unknown rather than rounded to the nearest thing it can say, since
 * that would be a claim about the pixels the file did not make.
 *
 * LCS_CALIBRATED_RGB means the endpoints and gammas describe the space.  The
 * endpoints are declared as CIEXYZ but every writer in reach puts xyY
 * chromaticities there instead, normalized so the triple sums to one -
 * bmpsuite's g/pal8v4.bmp carries exactly the sRGB primaries that way.  They
 * are matched against the two gamuts this model names and left unknown
 * otherwise.
 *
 * PROFILE_LINKED is deliberately not followed.  The "profile" is a file path,
 * and opening a path an image file names is acting on data: it is the shape
 * of a directory traversal, and on some platforms of a network fetch.  The
 * color is left unknown and a diagnostic says why.
 */

#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/color/color.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/stream.h>
#include <string.h>

#include "../../core/alloc_internal.h"
#include "../../core/color_desc_internal.h"
#include "../../core/color_save_internal.h"
#include "../../core/diagnostics_internal.h"
#include "../../core/limits_internal.h"
#include "bmp_internal.h"

/** @name bV5Intent values (wingdi.h LCS_GM_*).
 * @{ */
#define GIMG_BMP_LCS_GM_BUSINESS 1u         ///< Saturation.
#define GIMG_BMP_LCS_GM_GRAPHICS 2u         ///< Relative colorimetric.
#define GIMG_BMP_LCS_GM_IMAGES 4u           ///< Perceptual.
#define GIMG_BMP_LCS_GM_ABS_COLORIMETRIC 8u ///< Absolute colorimetric.
/** @} */

/**
 * @name Chromaticity encoding
 *
 * A chromaticity is an FXPT2DOT30 - a signed fixed-point value with 30
 * fractional bits.  The tolerance is no longer used to compare a gamut
 * against a table: the endpoints are carried through exactly and
 * gcol_gamut_identify() does any naming.  What is left of it here is the
 * sanity check that a triple of endpoints sums to something near one, which
 * is what says they are chromaticities at all rather than the CIEXYZ the
 * field is nominally declared as.
 * @{
 */
#define GIMG_BMP_FXPT2DOT30_ONE (INT32_C(1) << 30) ///< 1.0 in FXPT2DOT30.
#define GIMG_BMP_CHROMA_TOLERANCE (GIMG_BMP_FXPT2DOT30_ONE / 1000) ///< 0.001.
/** @} */

/**
 * Read the nine endpoint values into a gamut.
 *
 * The fields are declared CIEXYZ and every writer in reach puts xyY
 * chromaticities there instead, normalized so each triple sums to one, so
 * only the first two of each triple say anything.  A triple summing to
 * something far from one is not chromaticities at all and is refused.
 *
 * There is no white point here: a V4 header carries three endpoints and
 * nowhere to state one.  GCOL_Gamut.white is left {0, 0} rather than filled
 * with D65, which would be this library asserting something the file did not.
 */
static bool bmp_gamut_from_endpoints(
    const int32_t endpoints[9], GCOL_Gamut * out_gamut) {
  for (unsigned int channel = 0; channel < 3; channel++) {
    int64_t sum = (int64_t)endpoints[channel * 3] +
        (int64_t)endpoints[(channel * 3) + 1] +
        (int64_t)endpoints[(channel * 3) + 2];
    int64_t off = sum - GIMG_BMP_FXPT2DOT30_ONE;
    if (off < 0) {
      off = -off;
    }
    if (off > (int64_t)GIMG_BMP_CHROMA_TOLERANCE * 10) {
      return false;
    }
  }
  const double one = (double)GIMG_BMP_FXPT2DOT30_ONE;
  out_gamut->white.x = 0.0;
  out_gamut->white.y = 0.0;
  out_gamut->red.x = (double)endpoints[0] / one;
  out_gamut->red.y = (double)endpoints[1] / one;
  out_gamut->green.x = (double)endpoints[3] / one;
  out_gamut->green.y = (double)endpoints[4] / one;
  out_gamut->blue.x = (double)endpoints[6] / one;
  out_gamut->blue.y = (double)endpoints[7] / one;
  return true;
}

/** Map a rendering intent back onto bV5Intent. */
static uint32_t bmp_intent_to_v5(GCOL_Rendering_Intent intent) {
  switch (intent) {
    case GCOL_INTENT_SATURATION:
      return GIMG_BMP_LCS_GM_BUSINESS;
    case GCOL_INTENT_RELATIVE_COLORIMETRIC:
      return GIMG_BMP_LCS_GM_GRAPHICS;
    case GCOL_INTENT_ABSOLUTE_COLORIMETRIC:
      return GIMG_BMP_LCS_GM_ABS_COLORIMETRIC;
    case GCOL_INTENT_PERCEPTUAL:
    default:
      return GIMG_BMP_LCS_GM_IMAGES;
  }
}

/** Map bV5Intent onto the rendering intents this model names. */
static GCOL_Rendering_Intent bmp_intent_from_v5(uint32_t intent) {
  switch (intent) {
    case GIMG_BMP_LCS_GM_BUSINESS:
      return GCOL_INTENT_SATURATION;
    case GIMG_BMP_LCS_GM_GRAPHICS:
      return GCOL_INTENT_RELATIVE_COLORIMETRIC;
    case GIMG_BMP_LCS_GM_ABS_COLORIMETRIC:
      return GCOL_INTENT_ABSOLUTE_COLORIMETRIC;
    case GIMG_BMP_LCS_GM_IMAGES:
    default:
      // Perceptual is the enum's zero, so an intent the header did not state
      // and one it stated as LCS_GM_IMAGES are the same value here.  ICC
      // treats perceptual as the default too, so nothing is lost by it, but
      // the two cannot be told apart through this struct.
      return GCOL_INTENT_PERCEPTUAL;
  }
}

void gimg_bmp_color_from_header(
    const gimg_bmp_header_t * header, GCOL_Color_Info * out_info) {
  gcol_color_info_default(out_info);
  if (header->header_size < GIMG_BMP_V4HEADER_SIZE || header->os2_v2) {
    // Before V4 there is nothing in the header about color at all.  An
    // untagged BMP is overwhelmingly an sRGB one, but the file does not say
    // so and neither will this.
    return;
  }

  switch (header->cs_type) {
    case GIMG_BMP_LCS_sRGB:
    case GIMG_BMP_LCS_WINDOWS_COLOR_SPACE:
      (void)gcol_color_info_set_gamut(out_info, GCOL_PRIMARIES_SRGB);
      out_info->transfer = GCOL_TRANSFER_SRGB;
      break;

    case GIMG_BMP_LCS_CALIBRATED_RGB: {
      GCOL_Gamut gamut;
      if (bmp_gamut_from_endpoints(header->endpoints, &gamut)) {
        // Three endpoints and no white point: the format has nowhere to
        // state one, so white_stated stays false.
        out_info->gamut = gamut;
        out_info->primaries_stated = true;
      }
      // One transfer function, so three disagreeing gammas describe a space
      // this cannot hold and are left unsaid rather than averaged.
      if (header->gamma[0] && header->gamma[0] == header->gamma[1] &&
          header->gamma[1] == header->gamma[2]) {
        double gamma = (double)header->gamma[0] / 65536.0;
        if (gamma > 0.999 && gamma < 1.001) {
          out_info->transfer = GCOL_TRANSFER_LINEAR;
        }
        else {
          out_info->transfer = GCOL_TRANSFER_GAMMA;
          out_info->gamma_value = gamma;
        }
      }
      break;
    }

    case GIMG_BMP_PROFILE_EMBEDDED:
      // The profile itself is attached by the loader, which is where the
      // stream is; the intent below still applies.
      break;

    case GIMG_BMP_PROFILE_LINKED:
    default:
      // PROFILE_LINKED names a file, which is not followed - see the file
      // comment.  An unknown type is left alone for the same reason a cICP
      // this model cannot state is: saying nothing beats saying the wrong
      // thing.
      return;
  }

  if (header->header_size >= GIMG_BMP_V5HEADER_SIZE) {
    out_info->intent = bmp_intent_from_v5(header->intent);
  }
}

/** A profile or path the header names, dropped: the image stays untagged and
 * the load goes on, which is a recovery from @p cause. */
static void bmp_color_dropped_as(GIMG_Diagnostics * diagnostics, size_t at,
    GIMG_Diag_Cause cause, const char * what) {
  gimg_diag_recovery(diagnostics, "bmp", 0u, GIMG_DIAG_NO_INDEX, at, 0u,
      cause, what);
}

/** bmp_color_dropped_as() for damage: bytes the header points at that are
 * not there, or are not what it says. */
static void bmp_color_dropped(
    GIMG_Diagnostics * diagnostics, size_t at, const char * what) {
  bmp_color_dropped_as(diagnostics, at, GIMG_DIAG_CAUSE_DAMAGE, what);
}

GIMG_NODISCARD GIMG_Result gimg_bmp_read_profile(GIMG_Stream * stream,
    const gimg_bmp_header_t * header, const GIMG_Limits * limits,
    const GIMG_Allocator * alloc, GIMG_Diagnostics * diagnostics,
    void ** out_profile, size_t * out_size) {
  *out_profile = NULL;
  *out_size = 0;

  if (header->header_size < GIMG_BMP_V5HEADER_SIZE ||
      header->cs_type != GIMG_BMP_PROFILE_EMBEDDED || !header->profile_size) {
    return GIMG_OK;
  }

  // bV5ProfileData is measured from the start of the DIB header: 14 bytes
  // into a BM file, 0 in an icon's bare DIB, 28 into the entry of an array.
  size_t at = header->dib_offset + (size_t)header->profile_offset;
  size_t size = (size_t)header->profile_size;

  size_t stream_size = gimg_stream_size(stream);
  if (stream_size != GIMG_STREAM_SIZE_UNKNOWN &&
      (at > stream_size || size > stream_size - at)) {
    // A profile that runs off the end of the file is not one.  This is not
    // fatal to the image, which decodes perfectly well untagged.
    bmp_color_dropped(diagnostics, at,
        "the embedded ICC profile runs past the end of the file; the image "
        "is untagged");
    return GIMG_OK;
  }
  {
    // Past what any real profile is, so the file is describing something
    // other than its own color.  Untagged, for the same reason a profile
    // running off the end of the file is: the picture is not wrong.  A cap the
    // caller set is different: they asked to be told.  Both readings are
    // gimg_metadata_verdict()'s now, so that every codec's answer to "how big
    // is too big for a thing that is not pixels" is one decision.
    const gimg_metadata_verdict_t v = gimg_metadata_verdict(limits, size);
    if (v == GIMG_METADATA_REFUSED) {
      return GIMG_ERR_LIMIT;
    }
    if (v == GIMG_METADATA_IMPLAUSIBLE) {
      // The default of max_metadata_size, which the caller did not set.
      bmp_color_dropped_as(diagnostics, at, GIMG_DIAG_CAUSE_LIMIT,
          "the embedded ICC profile is implausibly large; the image is "
          "untagged");
      return GIMG_OK;
    }
  }
  if (limits && limits->max_memory && size > limits->max_memory) {
    // max_memory is BMP's own cap on the whole decode and still applies.
    return GIMG_ERR_LIMIT;
  }

  size_t resume = gimg_stream_tell(stream);
  GIMG_Result r = gimg_stream_seek(stream, at);
  if (r != GIMG_OK) {
    // Unreadable, so untagged; not a reason to refuse a file.
    bmp_color_dropped(diagnostics, at,
        "the embedded ICC profile could not be read; the image is untagged");
    return GIMG_OK;
  }

  // The load fails on GIMG_ERR_OOM whatever the position, so going back is
  // only tried; on every other path a position that cannot be restored would
  // have the rest of the header read from the profile, and fails the load.
  void * profile = gimg_malloc(alloc, size);
  if (!profile) {
    const GIMG_Result back = gimg_stream_seek(stream, resume);
    (void)back;
    return GIMG_ERR_OOM;
  }
  r = gimg_stream_read_exact(stream, profile, size);
  const GIMG_Result back = gimg_stream_seek(stream, resume);
  if (back != GIMG_OK) {
    gimg_free(alloc, profile);
    return back;
  }
  if (r != GIMG_OK) {
    gimg_free(alloc, profile);
    bmp_color_dropped(diagnostics, at,
        "the embedded ICC profile could not be read; the image is untagged");
    return GIMG_OK;
  }
  // Bytes that are not a profile, or one describing nothing a transform
  // could use, are left out as one past the end of the file is. They used to
  // be attached, and the transform answered GIMG_ERR_UNSUPPORTED for them.
  const char * why = NULL;
  r = gimg_color_profile_check(alloc, profile, size, &why);
  if (r != GIMG_OK || why) {
    gimg_free(alloc, profile);
    if (why) {
      bmp_color_dropped_as(diagnostics, at, gimg_color_msg_cause(why), why);
    }
    return r;
  }

  *out_profile = profile;
  *out_size = size;
  return GIMG_OK;
}

/**
 * Write the nine endpoint values a gamut spells, as the header stores them.
 *
 * The fields are declared CIEXYZ and written by every writer in reach as xyY
 * chromaticities normalized so each triple sums to one, which is what the
 * reader above expects, so that is what goes out: x, y, and one minus the two
 * of them.
 */
static void bmp_endpoints_from_gamut(
    const GCOL_Gamut * gamut, unsigned char * out) {
  const GCOL_Chromaticity * point[3] = {
      &gamut->red, &gamut->green, &gamut->blue};
  for (unsigned int channel = 0; channel < 3; channel++) {
    double x = point[channel]->x;
    double y = point[channel]->y;
    double triple[3] = {x, y, 1.0 - x - y};
    for (unsigned int i = 0; i < 3; i++) {
      // FXPT2DOT30 holds -2 up to just under 2.  A chromaticity from a hostile
      // file (or NaN) is out of that range, and converting a double that is
      // out of range to an integer is undefined.  Rounded to nearest, ties
      // away from zero.
      double scaled = triple[i] * (double)GIMG_BMP_FXPT2DOT30_ONE;
      if (!(scaled > -2147483648.0)) {
        scaled = -2147483648.0;
      }
      else if (scaled > 2147483647.0) {
        scaled = 2147483647.0;
      }
      int32_t fixed = (int32_t)(scaled < 0.0 ? scaled - 0.5 : scaled + 0.5);
      gimg_bmp_write_u32(
          out + (((channel * 3) + i) * 4), (uint32_t)fixed);
    }
  }
}

uint32_t gimg_bmp_color_to_header(
    const GCOL_Color_Info * info, unsigned char * tail) {
  memset(tail, 0, GIMG_BMP_V5HEADER_SIZE - GIMG_BMP_V4_TAIL_AT);

  if (!info) {
    return 0;
  }

  // An embedded profile is the most specific thing a BMP can say, and only a
  // V5 header has the two fields that locate one.  The caller fills them in,
  // because where the profile lands depends on how much pixel data precedes
  // it.
  if (info->icc_bytes && info->icc_size > 0 &&
      info->icc_size <= GIMG_METADATA_SIZE_DEFAULT) {
    gimg_bmp_write_u32(tail + GIMG_BMP_V4_CS_TYPE_AT, GIMG_BMP_PROFILE_EMBEDDED);
    gimg_bmp_write_u32(
        tail + GIMG_BMP_V5_INTENT_AT, bmp_intent_to_v5(info->intent));
    return GIMG_BMP_V5HEADER_SIZE;
  }

  bool said_something = false;
  if (gimg_color_is_srgb(info)) {
    // LCS_sRGB asserts the whole of sRGB: its primaries, its white and its
    // curve - the same rule the PNG writer applies to its sRGB chunk. A file
    // naming sRGB's primaries with some other curve is not an sRGB image, and
    // neither is Display P3 or BT.2020 with the sRGB curve, which this used
    // to write as LCS_sRGB because it asked only for the curve.
    gimg_bmp_write_u32(tail + GIMG_BMP_V4_CS_TYPE_AT, GIMG_BMP_LCS_sRGB);
    said_something = true;
  }
  else {
    // LCS_CALIBRATED_RGB, which means the endpoints and gammas below describe
    // the space.  Either half may be left at zero: a triple of zeros does not
    // sum to one and so reads back as an unnamed gamut, and a gamma of zero
    // reads back as no transfer stated.  Saying only the half that is known
    // beats inventing the other.
    // The gamut goes out as the file spells it, with no table in between:
    // a space this library has no name for round-trips exactly like one it
    // does, which is the point of storing coordinates rather than a name.
    if (info->primaries_stated) {
      bmp_endpoints_from_gamut(&info->gamut, tail + GIMG_BMP_V4_ENDPOINTS_AT);
      said_something = true;
    }
    double gamma = 0.0;
    if (info->transfer == GCOL_TRANSFER_LINEAR) {
      gamma = 1.0;
    }
    else if (info->transfer == GCOL_TRANSFER_GAMMA &&
        gimg_color_gamma_usable(info->gamma_value)) {
      gamma = info->gamma_value;
    }
    // A gamma outside 0.01 to 100 is one this codec's reader leaves out, and
    // goes unsaid here, as it does in the PNG writer; the 16.16 field holds
    // every one inside (it reaches 65535, and converting a value past that
    // would be undefined behaviour rather than a large number).
    if (gamma > 0.0) {
      double scaled = (gamma * 65536.0) + 0.5;
      uint32_t fixed = (uint32_t)scaled;
      if ((double)fixed / 65536.0 < GIMG_COLOR_GAMMA_MIN) {
        // 0.01 is no 16.16 value, and rounding takes it to one below the
        // range the reader keeps; the next one up is inside it.
        fixed++;
      }
      gimg_bmp_write_u32(tail + GIMG_BMP_V4_GAMMA_AT, fixed);
      gimg_bmp_write_u32(tail + GIMG_BMP_V4_GAMMA_AT + 4, fixed);
      gimg_bmp_write_u32(tail + GIMG_BMP_V4_GAMMA_AT + 8, fixed);
      said_something = true;
    }
  }

  if (!said_something) {
    return 0;
  }
  if (info->intent != GCOL_INTENT_PERCEPTUAL) {
    // Only a V5 header has bV5Intent, so an intent other than the one both
    // this model and ICC treat as the default is what makes the difference
    // between the two header versions here.
    gimg_bmp_write_u32(
        tail + GIMG_BMP_V5_INTENT_AT, bmp_intent_to_v5(info->intent));
    return GIMG_BMP_V5HEADER_SIZE;
  }
  return GIMG_BMP_V4HEADER_SIZE;
}

/** Whether a calibrated header's endpoints and one gamma state all of @p
 * info: a gamut whose white the reader can take back from its name (the
 * endpoints carry none), and a power curve or none. */
static bool bmp_calibrated_says_all(const GCOL_Color_Info * info) {
  bool gamut = !info->primaries_stated && !info->white_stated;
  if (info->primaries_stated) {
    // Primaries alone are what the endpoints hold. With a white, the white
    // goes unwritten and comes back only from the space the primaries name;
    // gcol_gamut_identify() compares a stated white too, so a white that is
    // not that space's names nothing.
    gamut = !info->white_stated ||
        gcol_gamut_identify(&info->gamut, GCOL_GAMUT_TOLERANCE_DEFAULT) !=
            GCOL_PRIMARIES_UNKNOWN;
  }
  const bool curve = info->transfer == GCOL_TRANSFER_UNKNOWN ||
      info->transfer == GCOL_TRANSFER_LINEAR ||
      (info->transfer == GCOL_TRANSFER_GAMMA &&
          gimg_color_gamma_usable(info->gamma_value));
  return gamut && curve;
}

GIMG_NODISCARD GIMG_Result gimg_bmp_color_plan(const GCOL_Color_Info * info,
    const GIMG_Allocator * alloc, unsigned char * tail,
    gimg_bmp_color_plan_t * out) {
  memset(out, 0, sizeof(*out));
  memset(tail, 0, GIMG_BMP_V5HEADER_SIZE - GIMG_BMP_V4_TAIL_AT);
  if (!info) {
    return GIMG_OK;
  }
  if (info->icc_bytes && info->icc_size > 0) {
    out->dib_size = gimg_bmp_color_to_header(info, tail);
    if (info->icc_size <= GIMG_METADATA_SIZE_DEFAULT) {
      out->profile = info->icc_bytes;
      out->profile_size = info->icc_size;
    }
    // Past it, the caller reports the profile; what else the description
    // states is said below it as a calibrated header would.
    return GIMG_OK;
  }
  if (!gimg_color_states_model(info) || gimg_color_is_srgb(info) ||
      bmp_calibrated_says_all(info)) {
    out->dib_size = gimg_bmp_color_to_header(info, tail);
    return GIMG_OK;
  }
  void * built = NULL;
  size_t built_size = 0;
  const GIMG_Result r =
      gimg_color_icc_synthesize(alloc, info, false, &built, &built_size);
  if (r != GIMG_OK) {
    return r;
  }
  if (built) {
    GCOL_Color_Info with = *info;
    with.icc_bytes = built;
    with.icc_size = built_size;
    out->dib_size = gimg_bmp_color_to_header(&with, tail);
    out->profile = built;
    out->profile_size = built_size;
    out->built = built;
    return GIMG_OK;
  }
  // What the endpoints and the gamma can say, and the rest reported.
  out->dib_size = gimg_bmp_color_to_header(info, tail);
  out->dropped = true;
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_bmp_read_linked_path(GIMG_Stream * stream,
    const gimg_bmp_header_t * header, const GIMG_Allocator * alloc,
    GIMG_Diagnostics * diagnostics, char ** out_path) {
  *out_path = NULL;

  if (header->header_size < GIMG_BMP_V5HEADER_SIZE ||
      header->cs_type != GIMG_BMP_PROFILE_LINKED || !header->profile_size) {
    return GIMG_OK;
  }

  // bV5ProfileData is measured from the start of the DIB header, the same as
  // an embedded profile's.
  size_t at = header->dib_offset + (size_t)header->profile_offset;
  size_t size = (size_t)header->profile_size;

  // A path is a path.  Anything longer than this is not one, and is not worth
  // allocating on the say-so of a header field.
  if (size > GIMG_BMP_LINKED_PATH_MAX) {
    bmp_color_dropped(diagnostics, at,
        "the linked ICC profile's path is implausibly long and was dropped");
    return GIMG_OK;
  }
  size_t stream_size = gimg_stream_size(stream);
  if (stream_size != GIMG_STREAM_SIZE_UNKNOWN &&
      (at > stream_size || size > stream_size - at)) {
    bmp_color_dropped(diagnostics, at,
        "the linked ICC profile's path runs past the end of the file and was "
        "dropped");
    return GIMG_OK;
  }

  size_t resume = gimg_stream_tell(stream);
  if (gimg_stream_seek(stream, at) != GIMG_OK) {
    bmp_color_dropped(diagnostics, at,
        "the linked ICC profile's path could not be read and was dropped");
    return GIMG_OK;
  }
  // As for the embedded profile above: restoring the position is only tried
  // on the way out of an OOM, and required on every other path.
  char * path = (char *)gimg_malloc(alloc, size + 1u);
  if (!path) {
    const GIMG_Result back = gimg_stream_seek(stream, resume);
    (void)back;
    return GIMG_ERR_OOM;
  }
  GIMG_Result r = gimg_stream_read_exact(stream, path, size);
  const GIMG_Result back = gimg_stream_seek(stream, resume);
  if (back != GIMG_OK) {
    gimg_free(alloc, path);
    return back;
  }
  if (r != GIMG_OK) {
    gimg_free(alloc, path);
    bmp_color_dropped(diagnostics, at,
        "the linked ICC profile's path could not be read and was dropped");
    return GIMG_OK;
  }
  // The stored bytes may or may not include their own terminator; terminating
  // here means the caller is handed a C string either way, and a path holding
  // an interior NUL ends where that NUL says rather than running on.
  path[size] = '\0';
  if (path[0] == '\0') {
    gimg_free(alloc, path);
    bmp_color_dropped(diagnostics, at,
        "the linked ICC profile's path is empty and was dropped");
    return GIMG_OK;
  }
  *out_path = path;
  return GIMG_OK;
}
