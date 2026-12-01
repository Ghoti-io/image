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
 * What a writer may say about a raster's colour description; see
 * color_save_internal.h.
 *
 * --- Internal algorithms and design ---
 *
 * No libm: every comparison is a difference against a bound, and the one
 * curve this file evaluates is evaluated by libs/color.
 *
 * A synthesized profile is parsed back before it is used because the builder
 * was measured (2026-11-30, libs/color ef88910) answering two different ways
 * for a model it does not hold: no bytes for a gamut without tabulated
 * colorants, and a profile with the sRGB curve for BT.709's curve, BT.1886, PQ
 * and HLG. The first is easy to see; the second is a profile that states a
 * different picture, and the only way to see it is to read it.
 */

#include <ghoti.io/color/icc.h>
#include <string.h>

#include "alloc_internal.h"
#include "color_desc_internal.h"
#include "color_save_internal.h"
#include "../container/doc_internal.h"

/** |a - b| <= bound, without fabs. */
static bool gimg_cs_near(double a, double b, double bound) {
  const double d = a - b;
  return d <= bound && -d <= bound;
}

/** The precision of an ICC curve's single gamma (u8Fixed8Number). */
#define GIMG_CS_ICC_GAMMA_STEP (1.0 / 256.0)

/** How far a transfer term may be from a code point's own and still be it:
 * far below any difference between two curves anybody uses, far above the
 * rounding of computing the same constant two ways. */
#define GIMG_CS_TERM_EPSILON 1e-9

bool gimg_color_states_model(const GCOL_Color_Info * info) {
  return info &&
      (info->primaries_stated || info->white_stated ||
          info->transfer != GCOL_TRANSFER_UNKNOWN);
}

bool gimg_color_states_anything(const GCOL_Color_Info * info) {
  return info &&
      ((info->icc_bytes && info->icc_size > 0u) || info->icc_linked_path ||
          gimg_color_states_model(info));
}

static bool same_point(GCOL_Chromaticity a, GCOL_Chromaticity b) {
  return a.x == b.x && a.y == b.y;
}

bool gimg_color_info_same(
    const GCOL_Color_Info * a, const GCOL_Color_Info * b) {
  if (!a || !b) {
    return a == b;
  }
  // Field by field: padding says nothing.
  if (a->primaries_stated != b->primaries_stated ||
      a->white_stated != b->white_stated || a->transfer != b->transfer ||
      a->reference != b->reference || a->sample_scale != b->sample_scale ||
      a->intent != b->intent || a->white_luminance != b->white_luminance ||
      a->black_luminance != b->black_luminance || a->icc_size != b->icc_size) {
    return false;
  }
  if (a->primaries_stated &&
      (!same_point(a->gamut.red, b->gamut.red) ||
          !same_point(a->gamut.green, b->gamut.green) ||
          !same_point(a->gamut.blue, b->gamut.blue))) {
    return false;
  }
  if (a->white_stated && !same_point(a->gamut.white, b->gamut.white)) {
    return false;
  }
  if (a->transfer == GCOL_TRANSFER_GAMMA && a->gamma_value != b->gamma_value) {
    return false;
  }
  if (a->transfer == GCOL_TRANSFER_PARAMETRIC) {
    for (size_t i = 0; i < GCOL_TRANSFER_PARAM_COUNT; i++) {
      if (a->transfer_params[i] != b->transfer_params[i]) {
        return false;
      }
    }
  }
  if (a->icc_size > 0u &&
      (!a->icc_bytes || !b->icc_bytes ||
          memcmp(a->icc_bytes, b->icc_bytes, a->icc_size) != 0)) {
    return false;
  }
  if ((a->icc_linked_path == NULL) != (b->icc_linked_path == NULL)) {
    return false;
  }
  return !a->icc_linked_path ||
      strcmp(a->icc_linked_path, b->icc_linked_path) == 0;
}

GIMG_NODISCARD GIMG_Result gimg_color_profile_is(const GIMG_Allocator * alloc,
    const void * profile, size_t size, const GCOL_Color_Info * info,
    bool * out) {
  *out = false;
  const char * why = NULL;
  if (profile && size > 0u) {
    const GIMG_Result r = gimg_color_profile_check(alloc, profile, size, &why);
    if (r != GIMG_OK) {
      return r;
    }
  }
  if (!profile || size == 0u || why) {
    *out = !gimg_color_states_anything(info);
  }
  else {
    *out = info->icc_bytes && info->icc_size == size &&
        memcmp(info->icc_bytes, profile, size) == 0;
  }
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_color_profile_stale(
    const GIMG_Allocator * alloc, const GIMG_Item * item, const void * profile,
    size_t size, const GCOL_Color_Info * info, bool * out_stale) {
  *out_stale = false;
  if (!gimg_item_color_edited(item)) {
    return GIMG_OK;
  }
  bool same = false;
  const GIMG_Result r =
      gimg_color_profile_is(alloc, profile, size, info, &same);
  if (r == GIMG_OK && !same) {
    *out_stale =
        gimg_color_states_anything(info) || item->doc->load_serial != 0u;
  }
  return r;
}

bool gimg_color_stated_gamut(const GCOL_Color_Info * info, GCOL_Gamut * out) {
  if (!info || !info->primaries_stated) {
    return false;
  }
  *out = info->gamut;
  if (info->white_stated) {
    return true;
  }
  // gcol_gamut_identify() compares primaries alone for a white of {0, 0}.
  GCOL_Gamut primaries = info->gamut;
  primaries.white.x = 0.0;
  primaries.white.y = 0.0;
  GCOL_Gamut named;
  if (!gcol_gamut_named(
          gcol_gamut_identify(&primaries, GCOL_GAMUT_TOLERANCE_DEFAULT),
          &named)) {
    return false;
  }
  out->white = named.white;
  return true;
}

bool gimg_color_is_srgb(const GCOL_Color_Info * info) {
  GCOL_Gamut gamut;
  return info && info->transfer == GCOL_TRANSFER_SRGB &&
      gimg_color_stated_gamut(info, &gamut) &&
      gcol_gamut_identify(&gamut, GCOL_GAMUT_TOLERANCE_DEFAULT) ==
      GCOL_PRIMARIES_SRGB;
}

/** BT.709's curve as libs/color holds H.273 code 1 (cicp.c): the decoding
 * function's parametricCurveType terms g, a, b, c, d. */
static bool gimg_cs_is_bt709_curve(const GCOL_Color_Info * info) {
  const double want[GCOL_TRANSFER_PARAM_COUNT] = {
      1.0 / 0.45, 1.0 / 1.099, 0.099 / 1.099, 1.0 / 4.5, 0.081, 0.0, 0.0};
  for (size_t i = 0; i < GCOL_TRANSFER_PARAM_COUNT; i++) {
    if (!gimg_cs_near(info->transfer_params[i], want[i], GIMG_CS_TERM_EPSILON)) {
      return false;
    }
  }
  return true;
}

bool gimg_color_cicp_codes(const GCOL_Color_Info * info,
    uint8_t * out_primaries, uint8_t * out_transfer) {
  if (!info || !out_primaries || !out_transfer) {
    return false;
  }
  uint8_t primaries = 2u; // Unspecified.
  if (info->primaries_stated || info->white_stated) {
    // A code point names primaries and a white together, so a white with no
    // primaries has none.
    GCOL_Gamut gamut;
    if (!gimg_color_stated_gamut(info, &gamut)) {
      return false;
    }
    switch (gcol_gamut_identify(&gamut, GCOL_GAMUT_TOLERANCE_DEFAULT)) {
    case GCOL_PRIMARIES_SRGB:
      primaries = 1u;
      break;
    case GCOL_PRIMARIES_BT2020:
      primaries = 9u;
      break;
    case GCOL_PRIMARIES_DISPLAY_P3:
      primaries = 12u;
      break;
    default:
      return false;
    }
  }
  uint8_t transfer = 2u; // Unspecified.
  switch (info->transfer) {
  case GCOL_TRANSFER_UNKNOWN:
    break;
  case GCOL_TRANSFER_LINEAR:
    transfer = 8u;
    break;
  case GCOL_TRANSFER_SRGB:
    transfer = 13u;
    break;
  case GCOL_TRANSFER_GAMMA:
    if (gimg_cs_near(info->gamma_value, 2.2, GIMG_CS_TERM_EPSILON)) {
      transfer = 4u;
    }
    else if (gimg_cs_near(info->gamma_value, 2.8, GIMG_CS_TERM_EPSILON)) {
      transfer = 5u;
    }
    else {
      return false;
    }
    break;
  case GCOL_TRANSFER_PARAMETRIC:
    if (!gimg_cs_is_bt709_curve(info)) {
      return false;
    }
    transfer = 1u;
    break;
  case GCOL_TRANSFER_PQ:
    transfer = 16u;
    break;
  case GCOL_TRANSFER_HLG:
    transfer = 18u;
    break;
  default:
    // BT.1886 is a display's curve; H.273 has no code point for it apart
    // from BT.709's camera curve, which is a different function.
    return false;
  }
  if (primaries == 2u && transfer == 2u) {
    return false;
  }
  *out_primaries = primaries;
  *out_transfer = transfer;
  return true;
}

/** The exponent of a pure power curve (linear is 1), or 0 for any other. */
static double gimg_cs_power(const GCOL_Color_Info * info) {
  return info->transfer == GCOL_TRANSFER_LINEAR ? 1.0
      : info->transfer == GCOL_TRANSFER_GAMMA   ? info->gamma_value
                                                : 0.0;
}

/** Whether the description @p got, read back from a built profile, states
 * the gamut @p gamut and @p want's transfer function. */
static bool gimg_cs_profile_says(const GCOL_Gamut * gamut,
    const GCOL_Color_Info * want, const GCOL_Color_Info * got) {
  if (!got->primaries_stated || !got->white_stated) {
    return false;
  }
  const GCOL_Chromaticity * a[4] = {
      &gamut->white, &gamut->red, &gamut->green, &gamut->blue};
  const GCOL_Chromaticity * b[4] = {&got->gamut.white, &got->gamut.red,
      &got->gamut.green, &got->gamut.blue};
  for (size_t i = 0; i < 4; i++) {
    if (!gimg_cs_near(a[i]->x, b[i]->x, GCOL_GAMUT_TOLERANCE_DEFAULT) ||
        !gimg_cs_near(a[i]->y, b[i]->y, GCOL_GAMUT_TOLERANCE_DEFAULT)) {
      return false;
    }
  }
  // A power curve is one function whatever it is called: a gamma of 1 is
  // written as the one-point curve libs/color reads back as linear.
  const double p_want = gimg_cs_power(want);
  const double p_got = gimg_cs_power(got);
  if (p_want > 0.0 || p_got > 0.0) {
    return p_want > 0.0 && p_got > 0.0 &&
        gimg_cs_near(p_got, p_want, GIMG_CS_ICC_GAMMA_STEP);
  }
  return got->transfer == want->transfer;
}

GIMG_NODISCARD GIMG_Result gimg_color_icc_synthesize(const GIMG_Allocator * alloc,
    const GCOL_Color_Info * info, void ** out_bytes, size_t * out_size) {
  *out_bytes = NULL;
  *out_size = 0;
  GCOL_Gamut gamut;
  if (!info || info->transfer == GCOL_TRANSFER_UNKNOWN ||
      !gimg_color_stated_gamut(info, &gamut)) {
    return GIMG_OK; // Not a whole model: no profile says half of one.
  }
  gimg_gcol_allocator a;
  gimg_gcol_allocator_init(&a, alloc);
  void * bytes = NULL;
  size_t size = 0;
  GCOL_Result cr = gcol_icc_write(&a.self, info, &bytes, &size);
  if (cr != GCOL_OK) {
    gimg_free(a.inner, bytes);
    return cr == GCOL_ERR_OOM ? GIMG_ERR_OOM : GIMG_ERR_INTERNAL;
  }
  if (!bytes || size == 0u) {
    gimg_free(a.inner, bytes);
    return GIMG_OK; // OK with nothing: libs/color built no profile.
  }
  GCOL_ICC_Profile * profile = NULL;
  cr = gcol_icc_parse(&a.self, NULL, bytes, size, &profile);
  if (cr == GCOL_ERR_OOM) {
    gimg_free(a.inner, bytes);
    return GIMG_ERR_OOM;
  }
  bool says = false;
  if (cr == GCOL_OK) {
    GCOL_Color_Info back;
    gcol_color_info_default(&back);
    cr = gcol_icc_to_color_info(profile, &back);
    gcol_icc_free(profile);
    if (cr == GCOL_ERR_OOM) {
      gimg_free(a.inner, bytes);
      return GIMG_ERR_OOM;
    }
    says = cr == GCOL_OK && gimg_cs_profile_says(&gamut, info, &back);
  }
  if (!says) {
    // A profile that does not read back as the raster's model states a
    // different picture; none is the true answer.
    gimg_free(a.inner, bytes);
    return GIMG_OK;
  }
  *out_bytes = bytes;
  *out_size = size;
  return GIMG_OK;
}
