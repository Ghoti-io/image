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
 * A colour description put on a raster behind gimg_raster_set_color_info()'s
 * back, for a test of what a consumer does with one the setter refuses.
 *
 * The setter judges every description by the rule the consumers read one
 * with, so a raster cannot hold one that cannot be a description, and each
 * consumer's own check is an invariant kept as defence: a failure there is
 * GIMG_ERR_INTERNAL. The only way to see that defence answer is to break the
 * invariant, which is what this does, through the raster's internal struct.
 *
 * The description is stored as given and owns nothing: profile bytes and a
 * linked path it points at must outlive the raster, and the raster frees only
 * what it owned before (which it still holds, unreferenced).
 */

#ifndef GHOTI_IO_GIMG_TESTS_RASTER_BACKDOOR_H
#define GHOTI_IO_GIMG_TESTS_RASTER_BACKDOOR_H

#include <cstring>
#include <ghoti.io/color/color.h>
#include <ghoti.io/image/raster.h>

#include "../src/raster/raster_internal.h"

inline void store_color_info_unchecked(
    GIMG_Raster * raster, const GCOL_Color_Info & info) {
  raster->color_info = info;
}

/** Two descriptions say the same, field by field (not by memcmp, which reads
 * the padding between the flags and the doubles). Profile bytes are compared
 * by content. */
inline bool same_color_info(const GCOL_Color_Info & a, const GCOL_Color_Info & b) {
  const GCOL_Chromaticity pa[4] = {a.gamut.white, a.gamut.red, a.gamut.green, a.gamut.blue};
  const GCOL_Chromaticity pb[4] = {b.gamut.white, b.gamut.red, b.gamut.green, b.gamut.blue};
  for (int i = 0; i < 4; i++) {
    if (!(pa[i].x == pb[i].x) || !(pa[i].y == pb[i].y)) {
      return false;
    }
  }
  for (int i = 0; i < GCOL_TRANSFER_PARAM_COUNT; i++) {
    if (!(a.transfer_params[i] == b.transfer_params[i])) {
      return false;
    }
  }
  if (a.icc_size != b.icc_size || (a.icc_bytes == nullptr) != (b.icc_bytes == nullptr) ||
      (a.icc_size && std::memcmp(a.icc_bytes, b.icc_bytes, a.icc_size) != 0)) {
    return false;
  }
  return a.primaries_stated == b.primaries_stated && a.white_stated == b.white_stated &&
      a.transfer == b.transfer && a.gamma_value == b.gamma_value && a.reference == b.reference &&
      a.sample_scale == b.sample_scale && a.white_luminance == b.white_luminance &&
      a.black_luminance == b.black_luminance && a.intent == b.intent &&
      a.cmyk_polarity == b.cmyk_polarity &&
      std::memcmp(a._reserved, b._reserved, sizeof a._reserved) == 0;
}

#endif // GHOTI_IO_GIMG_TESTS_RASTER_BACKDOOR_H
