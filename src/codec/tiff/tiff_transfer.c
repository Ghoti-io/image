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
 * TransferFunction (301), written from a transfer function and read back as
 * one.
 *
 * --- Internal algorithms and design ---
 *
 * TIFF 6.0 section 20 states a transfer function as a table: 2^BitsPerSample
 * sixteen-bit entries, entry i the linear light (0 to 65535) of encoded value
 * i, one table for every channel or three, red, green and blue.  That is the
 * shape of a GCOL_TRANSFER_SAMPLED curve, so every table is carried as it is
 * stored.  A table is also *named*, when every entry is within one of a named
 * curve's own table, which is what the writer below puts in a file and what
 * any writer rounding the same function to sixteen bits does; a power curve
 * is found by bisection on the middle entry, then checked against every entry
 * the same way, and the exponent is then the table's to the precision sixteen
 * bits give it.  Recognising a curve is not fitting one: a table that is no
 * named curve's stays the table.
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

/** Entry i of channel @p channel's table of @p count entries. */
static uint16_t tiff_transfer_entry(
    const GCOL_Color_Info * info, unsigned channel, size_t i, size_t count) {
  const double v = gcol_transfer_decode_channel(
      info, channel, (double)i / (double)(count - 1u));
  // A curve's linear light is 0 to 1 here (PQ normalised to 10000 cd/m^2);
  // the clamp takes up the last rounding, and NaN is 0.
  if (!(v > 0.0)) {
    return 0u;
  }
  if (v >= 1.0) {
    return 65535u;
  }
  return (uint16_t)((v * 65535.0) + 0.5);
}

bool gimg_tiff_transfer_tabulable(const GCOL_Color_Info * info) {
  if (info->transfer == GCOL_TRANSFER_UNKNOWN ||
      !gimg_color_transfer_usable(info)) {
    return false;
  }
  // The entries are linear light from 0 to 1.  A curve that leaves that range
  // (a parametric one may) is not one a table states.
  const double slack = 1.0 / 65535.0;
  for (unsigned c = 0; c < 3u; c++) {
    for (int i = 0; i <= 256; i++) {
      const double v =
          gcol_transfer_decode_channel(info, c, (double)i / 256.0);
      if (!(v >= -slack && v <= 1.0 + slack)) {
        return false;
      }
    }
  }
  return true;
}

unsigned gimg_tiff_transfer_table_count(const GCOL_Color_Info * info) {
  if (info->transfer != GCOL_TRANSFER_PER_CHANNEL) {
    return 1u;
  }
  GCOL_Curve c[3];
  for (unsigned i = 0; i < 3u; i++) {
    if (gcol_color_info_curve(info, i, &c[i]) != GCOL_OK) {
      return 1u;
    }
  }
  for (unsigned i = 1; i < 3u; i++) {
    if (c[i].transfer != c[0].transfer ||
        c[i].gamma_value != c[0].gamma_value ||
        c[i].black_level != c[0].black_level ||
        c[i].samples != c[0].samples ||
        c[i].sample_count != c[0].sample_count ||
        memcmp(c[i].transfer_params, c[0].transfer_params,
            sizeof(c[0].transfer_params)) != 0) {
      return 3u;
    }
  }
  return 1u;
}

void gimg_tiff_transfer_table(const GCOL_Color_Info * info, unsigned channel,
    uint16_t * table, size_t count) {
  GCOL_Curve curve;
  if (gcol_color_info_curve(info, channel, &curve) == GCOL_OK &&
      curve.transfer == GCOL_TRANSFER_SAMPLED && curve.samples &&
      curve.sample_count == count) {
    memcpy(table, curve.samples, count * sizeof(uint16_t));
    return;
  }
  for (size_t i = 0; i < count; i++) {
    table[i] = tiff_transfer_entry(info, channel, i, count);
  }
}

/** Whether every entry of @p table is within one of @p info's own. */
static bool tiff_table_is(
    const uint16_t * table, size_t count, const GCOL_Color_Info * info) {
  for (size_t i = 0; i < count; i++) {
    const int d =
        (int)table[i] - (int)tiff_transfer_entry(info, 0u, i, count);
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
