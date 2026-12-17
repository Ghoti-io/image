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
 * Whether a colour description can be used; see color_desc_internal.h.
 *
 * --- Internal algorithms and design ---
 *
 * The geometric half is asked of libs/color itself where it can answer: a
 * gamut is usable when gcol_xyz_to_gamut() inverts it, which is the inverse
 * every transform to or from it needs, and a white when gcol_chromatic_adapt()
 * takes it to the connection space's D50, as the relative intent does, so a
 * description this calls usable is one the transform constructors accept.
 *
 * Except for degeneracy. libs/color calls a matrix singular when its
 * determinant is below an absolute 1e-18, and three primaries on one line, or
 * a white on the line through two, come out near 1e-16 from rounding alone,
 * so it builds a transform with coefficients of 1e16 from them. Here they are
 * tested by relative measures (GIMG_CD_DEGENERATE): the volume the three
 * primaries' unit directions span, and each primary's share of the white.
 * Three primaries with no white (a BMP V4 header has nowhere to put one) are
 * tested by the first alone.
 */

#include <ghoti.io/color/icc.h>
#include <ghoti.io/color/math.h>
#include <ghoti.io/math/basic.h>
#include <float.h>

#include "alloc_internal.h"
#include "color_desc_internal.h"
#include "struct_header_internal.h"

/* Not isfinite: the Windows headers' macro converts its argument to float on
 * one path, which -Wfloat-conversion refuses. libs/color says the same. */
#define gimg_cd_finite(x) (gmath_fabs((double)(x)) <= DBL_MAX)

/**
 * Below this, a quantity that is zero for a degenerate gamut is taken to be
 * zero. libs/color's own test is an absolute 1e-18 on a determinant, which
 * three primaries on one line miss by rounding (their determinant comes out
 * near 1e-16) and then invert into coefficients of 1e16. The quantities here
 * are relative, of order 0.1 for any real gamut, and a triangle thin enough
 * to fall below this is no colour space a file can mean.
 */
#define GIMG_CD_DEGENERATE 1e-9

/** The ICC connection space's white, as libs/color adapts to it. */
static const GCOL_Chromaticity gimg_cd_d50 = {0.3457, 0.3585};

const char gimg_color_msg_white[] =
    "the white point is not a usable chromaticity (y must be above zero and "
    "both coordinates finite); it was left out of the image's colour "
    "description";
const char gimg_color_msg_primaries[] =
    "the primaries are not usable chromaticities (each y must be above zero, "
    "and the three must not lie on one line); they were left out of the "
    "image's colour description";
const char gimg_color_msg_gamut[] =
    "the primaries and the white point together have no inverse (the white "
    "lies on a line through two primaries); the primaries were left out of "
    "the image's colour description";
const char gimg_color_msg_chromaticities[] =
    "the chromaticities are not a usable white point and primaries (a y of "
    "zero, three primaries on one line, or a white on a line through two); "
    "they were left out of the image's colour description";

const char gimg_color_msg_gamma[] =
    "the gamma is outside 0.01 to 100, the exponents a transfer curve is "
    "applied with; it was left out of the image's colour description";

static const char gimg_color_msg_not_profile[] =
    "the ICC profile is not one (too short, or no 'acsp' signature); it was "
    "left out of the image's colour description";
static const char gimg_color_msg_damaged_profile[] =
    "the ICC profile is damaged (a size or a tag that does not fit); it was "
    "left out of the image's colour description";
static const char gimg_color_msg_empty_profile[] =
    "the ICC profile's matrix and curves describe no usable colour space (a "
    "white or primary with y of zero, or colorants with no inverse); it was "
    "left out of the image's colour description";
static const char gimg_color_msg_profile_gamma[] =
    "the ICC profile's curves have an exponent outside 0.01 to 100, the "
    "exponents a transfer curve is applied with; it was left out of the "
    "image's colour description";

GIMG_Diag_Cause gimg_color_msg_cause(const char * what) {
  // By identity: each message is one object, and every caller passes the
  // one it was given.
  return what == gimg_color_msg_gamma || what == gimg_color_msg_profile_gamma
      ? GIMG_DIAG_CAUSE_UNREPRESENTABLE
      : GIMG_DIAG_CAUSE_DAMAGE;
}

static void * gimg_gcol_malloc(void * ctx, size_t n) {
  return gimg_malloc((const GIMG_Allocator *)ctx, n);
}

static void * gimg_gcol_calloc(void * ctx, size_t n, size_t size) {
  return gimg_calloc((const GIMG_Allocator *)ctx, n, size);
}

static void * gimg_gcol_realloc(void * ctx, void * p, size_t n) {
  return gimg_realloc((const GIMG_Allocator *)ctx, p, n);
}

static void gimg_gcol_free(void * ctx, void * p) {
  gimg_free((const GIMG_Allocator *)ctx, p);
}

void gimg_gcol_allocator_init(
    gimg_gcol_allocator * a, const GIMG_Allocator * inner) {
  a->inner = gimg_alloc_or_default(inner);
  a->self.ctx = (void *)a->inner;
  a->self.malloc_fn = gimg_gcol_malloc;
  a->self.calloc_fn = gimg_gcol_calloc;
  a->self.realloc_fn = gimg_gcol_realloc;
  a->self.free_fn = gimg_gcol_free;
}

static bool gimg_cd_chroma_ok(GCOL_Chromaticity c) {
  // Only y == 0 has no XYZ; ACES AP0 has a negative one.
  return gimg_cd_finite(c.x) && gimg_cd_finite(c.y) && c.y != 0.0;
}

bool gimg_color_white_usable(GCOL_Chromaticity white) {
  if (!gimg_cd_chroma_ok(white)) {
    return false;
  }
  double m[9];
  return gcol_chromatic_adapt(white, gimg_cd_d50, GCOL_CAT_BRADFORD, m) ==
      GCOL_OK;
}

/** XYZ at Y = 1 of a chromaticity gimg_cd_chroma_ok() accepted. */
static void gimg_cd_xyz(GCOL_Chromaticity c, double out[3]) {
  out[0] = c.x / c.y;
  out[1] = 1.0;
  out[2] = (1.0 - c.x - c.y) / c.y;
}

static double gimg_cd_det3(const double a[3], const double b[3],
    const double c[3]) {
  return a[0] * (b[1] * c[2] - b[2] * c[1]) -
      b[0] * (a[1] * c[2] - a[2] * c[1]) + c[0] * (a[1] * b[2] - a[2] * b[1]);
}

static double gimg_cd_norm(const double v[3]) {
  return gmath_sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

bool gimg_color_primaries_usable(const GCOL_Gamut * gamut) {
  if (!gamut || !gimg_cd_chroma_ok(gamut->red) ||
      !gimg_cd_chroma_ok(gamut->green) || !gimg_cd_chroma_ok(gamut->blue)) {
    return false;
  }
  double r[3], g[3], b[3];
  gimg_cd_xyz(gamut->red, r);
  gimg_cd_xyz(gamut->green, g);
  gimg_cd_xyz(gamut->blue, b);
  // The volume the three unit directions span, which is 0 for three on one
  // line and does not depend on how far from the origin they sit.
  const double n = gimg_cd_norm(r) * gimg_cd_norm(g) * gimg_cd_norm(b);
  const double v = gimg_cd_det3(r, g, b) / n;
  return gimg_cd_finite(n) && gimg_cd_finite(v) &&
      gmath_fabs(v) > GIMG_CD_DEGENERATE;
}

bool gimg_color_gamut_usable(const GCOL_Gamut * gamut) {
  if (!gamut || !gimg_color_white_usable(gamut->white) ||
      !gimg_color_primaries_usable(gamut)) {
    return false;
  }
  // How much of each primary the white is (Cramer's rule): one at zero puts
  // the white on the line through the other two, and the gamut's matrix has
  // no inverse.
  double r[3], g[3], b[3], w[3];
  gimg_cd_xyz(gamut->red, r);
  gimg_cd_xyz(gamut->green, g);
  gimg_cd_xyz(gamut->blue, b);
  gimg_cd_xyz(gamut->white, w);
  const double d = gimg_cd_det3(r, g, b);
  const double s[3] = {gimg_cd_det3(w, g, b) / d, gimg_cd_det3(r, w, b) / d,
      gimg_cd_det3(r, g, w) / d};
  double big = 0.0;
  for (int i = 0; i < 3; i++) {
    if (!gimg_cd_finite(s[i])) {
      return false;
    }
    big = gmath_fabs(s[i]) > big ? gmath_fabs(s[i]) : big;
  }
  for (int i = 0; i < 3; i++) {
    if (!(gmath_fabs(s[i]) > GIMG_CD_DEGENERATE * big)) {
      return false;
    }
  }
  double m[9];
  return gcol_xyz_to_gamut(gamut, m) == GCOL_OK;
}

bool gimg_color_gamma_usable(double gamma) {
  // Also false for a NaN, which no comparison holds for.
  return gamma >= GIMG_COLOR_GAMMA_MIN && gamma <= GIMG_COLOR_GAMMA_MAX;
}

/** Whether one curve's numbers are ones a curve can be applied with. */
static bool gimg_cd_terms_usable(
    GCOL_Transfer transfer, double gamma, const double * params) {
  if (transfer == GCOL_TRANSFER_GAMMA) {
    return gimg_color_gamma_usable(gamma);
  }
  if (transfer == GCOL_TRANSFER_PARAMETRIC) {
    for (int i = 0; i < GCOL_TRANSFER_PARAM_COUNT; i++) {
      if (!gimg_cd_finite(params[i])) {
        return false;
      }
    }
    return gimg_color_gamma_usable(params[0]);
  }
  return true;
}

bool gimg_color_transfer_usable(const GCOL_Color_Info * info) {
  if (!info || (unsigned)info->transfer >= (unsigned)GCOL_TRANSFER_COUNT) {
    return false;
  }
  if (info->transfer == GCOL_TRANSFER_SAMPLED ||
      info->transfer == GCOL_TRANSFER_PER_CHANNEL) {
    for (unsigned c = 0; c < 3u; c++) {
      GCOL_Curve curve;
      if (gcol_color_info_curve(info, c, &curve) != GCOL_OK ||
          !gimg_cd_terms_usable(
              curve.transfer, curve.gamma_value, curve.transfer_params)) {
        return false;
      }
    }
    return true;
  }
  return gimg_cd_terms_usable(
      info->transfer, info->gamma_value, info->transfer_params);
}

/** Every number @p info holds is finite, whether or not a flag or the
 * transfer says it is read: no field has a value that is not. */
static bool gimg_cd_all_finite(const GCOL_Color_Info * info) {
  const GCOL_Chromaticity points[4] = {info->gamut.white, info->gamut.red,
      info->gamut.green, info->gamut.blue};
  for (int i = 0; i < 4; i++) {
    if (!gimg_cd_finite(points[i].x) || !gimg_cd_finite(points[i].y)) {
      return false;
    }
  }
  for (int i = 0; i < GCOL_TRANSFER_PARAM_COUNT; i++) {
    if (!gimg_cd_finite(info->transfer_params[i])) {
      return false;
    }
  }
  for (int c = 0; c < 3; c++) {
    const GCOL_Curve * curve = &info->channel_curves[c];
    if (!gimg_cd_finite(curve->gamma_value) ||
        !gimg_cd_finite(curve->black_level)) {
      return false;
    }
    for (int i = 0; i < GCOL_TRANSFER_PARAM_COUNT; i++) {
      if (!gimg_cd_finite(curve->transfer_params[i])) {
        return false;
      }
    }
  }
  return gimg_cd_finite(info->gamma_value) &&
      gimg_cd_finite(info->white_luminance) &&
      gimg_cd_finite(info->black_luminance);
}

bool gimg_color_info_usable(const GCOL_Color_Info * info) {
  if (!info || !gimg_cd_all_finite(info)) {
    return false;
  }
  // Each enum within its values, whatever path reads it: a reference or a
  // sample scale only the tone map reads, an intent only a profile reads, a
  // polarity only CMYK reads.
  if ((unsigned)info->reference >= (unsigned)GCOL_REFERENCE_COUNT ||
      (unsigned)info->sample_scale >= (unsigned)GCOL_SAMPLE_SCALE_COUNT ||
      (unsigned)info->intent >= (unsigned)GCOL_INTENT_COUNT ||
      (unsigned)info->cmyk_polarity >= (unsigned)GCOL_CMYK_POLARITY_COUNT) {
    return false;
  }
  // A profile is bytes and their length together: either without the other
  // says nothing a reader can act on.
  if ((info->icc_bytes == NULL) != (info->icc_size == 0u)) {
    return false;
  }
  if (info->white_stated && !gimg_color_white_usable(info->gamut.white)) {
    return false;
  }
  if (info->primaries_stated && !gimg_color_primaries_usable(&info->gamut)) {
    return false;
  }
  if (info->white_stated && info->primaries_stated &&
      !gimg_color_gamut_usable(&info->gamut)) {
    return false;
  }
  if (!gimg_color_transfer_usable(info)) {
    return false;
  }
  if (!(info->white_luminance >= 0.0) || !(info->black_luminance >= 0.0)) {
    return false;
  }
  // Zero is "unstated" for each; two stated luminances put black below
  // white, or there is no range between them (black point compensation
  // divides by white).
  return info->white_luminance == 0.0 || info->black_luminance == 0.0 ||
      info->black_luminance < info->white_luminance;
}

GIMG_NODISCARD GIMG_Result gimg_color_info_check(
    const GIMG_Allocator * allocator, const GCOL_Color_Info * info,
    bool * out_ok) {
  *out_ok = false;
  // A caller's `_reserved` byte is a field this build does not have.
  if (!GIMG_RESERVED_ZERO(info) || !gimg_color_info_usable(info)) {
    return GIMG_OK;
  }
  if (!info->icc_bytes) {
    *out_ok = true;
    return GIMG_OK;
  }
  const char * why = NULL;
  const GIMG_Result r = gimg_color_profile_check(
      allocator, info->icc_bytes, info->icc_size, &why);
  if (r != GIMG_OK) {
    return r;
  }
  *out_ok = why == NULL;
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_color_profile_check(
    const GIMG_Allocator * allocator, const void * bytes, size_t size,
    const char ** out_why) {
  *out_why = NULL;
  if (!bytes || size == 0u) {
    return GIMG_ERR_INTERNAL;
  }
  gimg_gcol_allocator a;
  gimg_gcol_allocator_init(&a, allocator);
  // The limits gimg_ops_transform_color() parses with, so that a profile kept
  // here is one the transform reads the same way.
  GCOL_ICC_Profile * profile = NULL;
  GCOL_Result cr = gcol_icc_parse(&a.self, NULL, bytes, size, &profile);
  switch (cr) {
  case GCOL_OK:
    break;
  case GCOL_ERR_FORMAT:
    *out_why = gimg_color_msg_not_profile;
    return GIMG_OK;
  case GCOL_ERR_CORRUPT:
    *out_why = gimg_color_msg_damaged_profile;
    return GIMG_OK;
  case GCOL_ERR_UNSUPPORTED:
  case GCOL_ERR_LIMIT:
    // A profile libs/color does not implement, or larger than it reads: still
    // a profile, and the transform says so when asked.
    return GIMG_OK;
  case GCOL_ERR_OOM:
    return GIMG_ERR_OOM;
  default:
    return GIMG_ERR_INTERNAL;
  }
  GIMG_Result r = GIMG_OK;
  if (gcol_icc_is_matrix_trc(profile)) {
    GCOL_Color_Info info;
    cr = gcol_icc_to_color_info(profile, &info);
    if (cr == GCOL_OK) {
      if (!gimg_color_info_usable(&info)) {
        // A profile whose colorants describe a colour space and whose only
        // fault is an exponent past the range a curve is applied with is a
        // valid profile this library cannot apply; one whose colorants
        // describe none is not.
        GCOL_Color_Info colorants = info;
        colorants.transfer = GCOL_TRANSFER_UNKNOWN;
        *out_why = gimg_color_info_usable(&colorants) &&
                !gimg_color_transfer_usable(&info)
            ? gimg_color_msg_profile_gamma
            : gimg_color_msg_empty_profile;
      }
    }
    else if (cr == GCOL_ERR_CORRUPT) {
      *out_why = gimg_color_msg_damaged_profile;
    }
    else if (cr == GCOL_ERR_OOM) {
      r = GIMG_ERR_OOM;
    }
    else if (cr != GCOL_ERR_UNSUPPORTED && cr != GCOL_ERR_LIMIT) {
      r = GIMG_ERR_INTERNAL;
    }
  }
  gcol_icc_free(profile);
  return r;
}
