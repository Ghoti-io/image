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
 * Everything a load or a decode hands back, written out as text, so that two
 * results can be compared whole and a difference read in the failure message:
 * the document's items and their timing, roles and rasters, its common
 * metadata, every raw metadata block byte for byte (through the internal
 * struct, since the public API looks blocks up by id and cannot list them),
 * and a raster's format, samples and colour description, profile included.
 *
 * Used by the allocation-failure sweeps that hold a call to "a success means
 * nothing was left out".
 */

#ifndef GHOTI_IO_GIMG_TESTS_SWEEP_SUMMARY_H
#define GHOTI_IO_GIMG_TESTS_SWEEP_SUMMARY_H

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ghoti.io/color/color.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/raster.h>
#include <string>

#include "../src/meta/meta_internal.h"

namespace gimg_test {

inline uint64_t fnv(const void * p, size_t n) {
  uint64_t h = 1469598103934665603ull;
  const unsigned char * b = static_cast<const unsigned char *>(p);
  for (size_t i = 0; i < n; i++) {
    h = (h ^ b[i]) * 1099511628211ull;
  }
  return h;
}

inline std::string hexs(uint64_t v) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "%016llx", (unsigned long long)v);
  return buf;
}

/** A raster: geometry, format, the samples, and its colour description. */
inline std::string raster_summary(const GIMG_Raster * r) {
  if (!r) {
    return "raster: none\n";
  }
  std::string s = "raster ";
  const GIMG_Pixel_Format * f = gimg_raster_format(r);
  s += std::to_string(gimg_raster_width(r)) + "x" +
      std::to_string(gimg_raster_height(r)) + " model " +
      std::to_string((int)f->channel_model) + " type " +
      std::to_string((int)f->channel_type) + " ch " +
      std::to_string(f->channel_count) + " bits " +
      std::to_string(f->bits_per_channel[0]) + " alpha " +
      std::to_string((int)f->alpha_form) + "\n";
  // Row by row, so that padding past the samples (which nothing promises)
  // does not count.
  const size_t row = gimg_raster_bytes_per_pixel(f) * gimg_raster_width(r);
  const unsigned char * px =
      static_cast<const unsigned char *>(gimg_raster_pixels_const(r));
  uint64_t h = 1469598103934665603ull;
  for (uint32_t y = 0; y < gimg_raster_height(r); y++) {
    const unsigned char * p = px + (size_t)y * gimg_raster_stride_bytes(r);
    for (size_t i = 0; i < row; i++) {
      h = (h ^ p[i]) * 1099511628211ull;
    }
  }
  s += "  samples " + hexs(h) + "\n";
  const GCOL_Color_Info * c = gimg_raster_color_info_const(r);
  if (c) {
    s += "  colour transfer " + std::to_string((int)c->transfer) +
        " primaries_stated " + std::to_string((int)c->primaries_stated) +
        " white_stated " + std::to_string((int)c->white_stated) +
        " polarity " + std::to_string((int)c->cmyk_polarity) + " icc " +
        std::to_string(c->icc_size) + " " +
        hexs(c->icc_bytes ? fnv(c->icc_bytes, c->icc_size) : 0u) +
        " linked " + (c->icc_linked_path ? c->icc_linked_path : "-") + "\n";
  }
  return s;
}

/** A document as a load leaves it. */
inline std::string doc_summary(const GIMG_Doc * doc) {
  if (!doc) {
    return "doc: none\n";
  }
  std::string s = "items " + std::to_string(gimg_doc_item_count(doc)) + "\n";
  for (size_t i = 0; i < gimg_doc_item_count(doc); i++) {
    const GIMG_Item * it = gimg_doc_item(doc, i);
    uint16_t num = 0, den = 0, hx = 0, hy = 0;
    EXPECT_EQ(GIMG_OK, gimg_item_frame_delay(it, &num, &den));
    EXPECT_EQ(GIMG_OK, gimg_item_hotspot(it, &hx, &hy));
    s += "item " + std::to_string(i) + " role " +
        std::to_string((int)gimg_item_role(it)) + " delay " +
        std::to_string(num) + "/" + std::to_string(den) + " dispose " +
        std::to_string((int)gimg_item_dispose_op(it)) + " blend " +
        std::to_string((int)gimg_item_blend_op(it)) + " hotspot " +
        std::to_string(hx) + "," + std::to_string(hy) + "\n";
    if (gimg_item_raster(it)) {
      s += "  attached " + raster_summary(gimg_item_raster(it));
    }
  }
  uint32_t loop = 0, an = 0, ad = 0;
  uint8_t bg[4] = {0, 0, 0, 0};
  const int has_loop = gimg_doc_loop_count(doc, &loop);
  const int has_bg = gimg_doc_background_color(doc, bg);
  const int has_aspect = gimg_doc_pixel_aspect_ratio(doc, &an, &ad);
  s += "loop " + std::to_string(has_loop) + ":" + std::to_string(loop) +
      " background " + std::to_string(has_bg) + ":" + std::to_string(bg[0]) +
      "," + std::to_string(bg[1]) + "," + std::to_string(bg[2]) + "," +
      std::to_string(bg[3]) + " aspect " + std::to_string(has_aspect) + ":" +
      std::to_string(an) + "/" + std::to_string(ad) + "\n";
  const GIMG_Meta_Common * mc = gimg_doc_meta_common(doc);
  if (mc) {
    uint32_t x = 0, y = 0;
    EXPECT_EQ(GIMG_OK, gimg_meta_common_dpi(mc, &x, &y));
    const char * d = gimg_meta_common_description(mc);
    s += "common orientation " +
        std::to_string((int)gimg_meta_common_orientation(mc)) + " dpi " +
        std::to_string(x) + "x" + std::to_string(y) + " description " +
        (d ? hexs(fnv(d, std::strlen(d))) : std::string("-")) + "\n";
  }
  const GIMG_Meta_Raw * raw = gimg_doc_meta_raw(doc);
  if (raw) {
    for (size_t i = 0; i < raw->count; i++) {
      const gimg_meta_raw_block_t & b = raw->blocks[i];
      s += std::string("raw ") + b.format_id + " " +
          std::to_string(b.tag_or_chunk_id) + " " + std::to_string(b.size) +
          " " + hexs(b.data ? fnv(b.data, b.size) : 0u) + "\n";
    }
  }
  return s;
}

/** The diagnostics a call left, one per line. */
inline std::string diag_summary(const GIMG_Diagnostics & d) {
  std::string s;
  for (size_t i = 0; i < d.count; i++) {
    const GIMG_Diagnostic & e = d.items[i];
    s += std::string(e.codec_name ? e.codec_name : "-") + " " +
        std::to_string((int)e.severity) + " " + std::to_string(e.offset) +
        " " + std::to_string(e.item_index) + " " +
        (e.recommended_action ? e.recommended_action : "-") + "\n";
  }
  return s;
}

/** How many entries of @p d are warnings. */
inline size_t warning_count(const GIMG_Diagnostics & d) {
  size_t n = 0;
  for (size_t i = 0; i < d.count; i++) {
    n += d.items[i].severity == GIMG_DIAG_WARNING ? 1u : 0u;
  }
  return n;
}

} // namespace gimg_test

#endif // GHOTI_IO_GIMG_TESTS_SWEEP_SUMMARY_H
