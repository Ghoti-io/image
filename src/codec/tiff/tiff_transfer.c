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
 * TransferFunction (301), written from a transfer function this library
 * names and read back as one.
 *
 * --- Internal algorithms and design ---
 *
 * TIFF 6.0 section 20 states a transfer function as a table: 2^BitsPerSample
 * sixteen-bit entries, entry i the linear light (0 to 65535) of encoded value
 * i. GCOL_Transfer holds named and parametric curves, and fitting a curve to a
 * table would be inventing a function the file did not state, which is why the
 * tag used to be ignored. Recognising one is different: a table is the named
 * curve when every entry is within one of that curve's own table, which is
 * what the writer below puts in a file and what any writer rounding the same
 * function to sixteen bits does. A power curve is found by bisection on the
 * middle entry, then checked against every entry the same way; the exponent
 * is then the table's to the precision sixteen bits give it.
 *
 * The curves are evaluated by libs/color (gcol_transfer_decode()), so the
 * writer and the reader use one definition of each, and nothing here needs
 * libm.
 */

#include <ghoti.io/image/macros.h>
#include <ghoti.io/color/color.h>
#include <ghoti.io/color/math.h>
#include <string.h>

#include "../../core/color_desc_internal.h"
#include "tiff_internal.h"

/** Entry i of @p info's table of @p count entries. */
static uint16_t tiff_transfer_entry(
    const GCOL_Color_Info * info, size_t i, size_t count) {
  const double v =
      gcol_transfer_decode(info, (double)i / (double)(count - 1u));
  // A curve's linear light is 0 to 1 here (PQ normalised to 10000 cd/m^2);
  // anything past is clamped rather than wrapped, and NaN is 0.
  if (!(v > 0.0)) {
    return 0u;
  }
  if (v >= 1.0) {
    return 65535u;
  }
  return (uint16_t)((v * 65535.0) + 0.5);
}

bool gimg_tiff_transfer_tabulable(const GCOL_Color_Info * info) {
  switch (info->transfer) {
  case GCOL_TRANSFER_LINEAR:
  case GCOL_TRANSFER_SRGB:
  case GCOL_TRANSFER_PQ:
  case GCOL_TRANSFER_HLG:
    return true;
  case GCOL_TRANSFER_GAMMA:
    return gimg_color_gamma_usable(info->gamma_value);
  default:
    // BT.709's curve and BT.1886 and other parametric curves would tabulate,
    // but the reader names only the curves below, and a table it would read
    // back as no curve is a statement no reader of this library could check.
    return false;
  }
}

void gimg_tiff_transfer_table(
    const GCOL_Color_Info * info, uint16_t * table, size_t count) {
  for (size_t i = 0; i < count; i++) {
    table[i] = tiff_transfer_entry(info, i, count);
  }
}

/** Whether every entry of @p table is within one of @p info's own. */
static bool tiff_table_is(
    const uint16_t * table, size_t count, const GCOL_Color_Info * info) {
  for (size_t i = 0; i < count; i++) {
    const int d = (int)table[i] - (int)tiff_transfer_entry(info, i, count);
    if (d > 1 || d < -1) {
      return false;
    }
  }
  return true;
}

bool gimg_tiff_transfer_from_table(
    const uint16_t * table, size_t count, GCOL_Color_Info * out) {
  if (!table || count < 4u) {
    return false; // Too few points to tell one curve from another.
  }
  static const GCOL_Transfer named[] = {GCOL_TRANSFER_LINEAR,
      GCOL_TRANSFER_SRGB, GCOL_TRANSFER_PQ, GCOL_TRANSFER_HLG};
  GCOL_Color_Info c;
  for (size_t k = 0; k < sizeof(named) / sizeof(named[0]); k++) {
    gcol_color_info_default(&c);
    c.transfer = named[k];
    if (tiff_table_is(table, count, &c)) {
      out->transfer = c.transfer;
      (void)gcol_transfer_conventions(out->transfer, &out->reference,
          &out->sample_scale, &out->white_luminance);
      return true;
    }
  }
  // A power curve: decode(x) = x^g falls as g rises for 0 < x < 1, so the
  // exponent whose middle entry is the table's is found by halving.
  const size_t mid = count / 2u;
  const double x = (double)mid / (double)(count - 1u);
  const double want = (double)table[mid] / 65535.0;
  if (!(want > 0.0 && want < 1.0)) {
    return false;
  }
  gcol_color_info_default(&c);
  c.transfer = GCOL_TRANSFER_GAMMA;
  double lo = GIMG_COLOR_GAMMA_MIN, hi = GIMG_COLOR_GAMMA_MAX;
  for (int step = 0; step < 100; step++) {
    c.gamma_value = (lo + hi) / 2.0;
    if (gcol_transfer_decode(&c, x) > want) {
      lo = c.gamma_value; // Too bright: a larger exponent.
    }
    else {
      hi = c.gamma_value;
    }
  }
  c.gamma_value = (lo + hi) / 2.0;
  if (!gimg_color_gamma_usable(c.gamma_value) ||
      !tiff_table_is(table, count, &c)) {
    return false;
  }
  out->transfer = GCOL_TRANSFER_GAMMA;
  out->gamma_value = c.gamma_value;
  return true;
}
