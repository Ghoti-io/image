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
 * What the tests that write DCT JPEG frames from T.81 share, whatever their
 * entropy coder: the frame and component model with quantized coefficients
 * the test chooses, the MCU order of Annex A, T.81's reconstruction of those
 * coefficients in double precision (A.3.3, F.2.1.4), and the comparison of
 * this library's decode with it (one apart at most, and at most 6% of
 * samples, the IEEE 1180 figure the files using this header justify).
 */

#ifndef GIMG_TESTS_CODEC_JPEG_SPEC_COMMON_H
#define GIMG_TESTS_CODEC_JPEG_SPEC_COMMON_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <string>
#include <utility>
#include <vector>

namespace jpeg_spec {

using Bytes = std::vector<uint8_t>;

/** Zigzag order (Figure A.6): the natural (row-major) index of the k-th. */
inline constexpr int kZigzag[64] = {0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28, 35, 42, 49,
    56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31,
    39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

inline void be16(Bytes & b, uint32_t v) {
  b.push_back((uint8_t)(v >> 8));
  b.push_back((uint8_t)v);
}

inline void segment(Bytes & f, uint8_t marker, const Bytes & body) {
  f.push_back(0xFF);
  f.push_back(marker);
  be16(f, (uint32_t)body.size() + 2u);
  f.insert(f.end(), body.begin(), body.end());
}

struct Component {
  int id, h, v, tq;
  /** Quantized coefficients, natural order, one block per 64, in the
   * component's block raster (padded to whole MCUs for the frame). */
  std::vector<int> coef;
  uint32_t bw = 0, bh = 0;  ///< blocks across and down, padded
};

struct Frame {
  int precision = 12;
  uint8_t sof = 0xC1;
  uint32_t width = 0, height = 0;
  std::vector<Component> comps;
  std::vector<std::vector<int>> quant;  ///< natural order, 64 each
  bool adobe_rgb = false;
  bool interleaved = true;
  uint32_t restart = 0;  ///< MCUs per restart interval, 0 for none
};

/** The blocks of one MCU of the scan's components, in A.2.3 order: for each
 * component, its H x V blocks row by row. Non-interleaved: one block. */
struct Unit {
  size_t comp, block;
};

inline std::vector<std::vector<Unit>> mcus(const Frame & f, const std::vector<size_t> & scan) {
  std::vector<std::vector<Unit>> out;
  if (scan.size() == 1u) {
    // A.2.2: a component alone is coded in its own block raster, only the
    // blocks the image covers (ceil of its size over 8), not the padding.
    const Component & c = f.comps[scan[0]];
    const int hmax = std::max_element(f.comps.begin(), f.comps.end(),
        [](const Component & a, const Component & b) { return a.h < b.h; })->h;
    const int vmax = std::max_element(f.comps.begin(), f.comps.end(),
        [](const Component & a, const Component & b) { return a.v < b.v; })->v;
    const uint32_t cw = (f.width * (uint32_t)c.h + (uint32_t)hmax - 1u) / (uint32_t)hmax;
    const uint32_t ch = (f.height * (uint32_t)c.v + (uint32_t)vmax - 1u) / (uint32_t)vmax;
    for (uint32_t by = 0; by < (ch + 7u) / 8u; by++) {
      for (uint32_t bx = 0; bx < (cw + 7u) / 8u; bx++) {
        out.push_back({Unit{scan[0], (size_t)by * c.bw + bx}});
      }
    }
    return out;
  }
  const Component & c0 = f.comps[scan[0]];
  const uint32_t mx = c0.bw / (uint32_t)c0.h, my = c0.bh / (uint32_t)c0.v;
  for (uint32_t y = 0; y < my; y++) {
    for (uint32_t x = 0; x < mx; x++) {
      std::vector<Unit> m;
      for (size_t ci : scan) {
        const Component & c = f.comps[ci];
        for (int v = 0; v < c.v; v++) {
          for (int h = 0; h < c.h; h++) {
            m.push_back({ci, (size_t)(y * (uint32_t)c.v + (uint32_t)v) * c.bw + x * (uint32_t)c.h + (uint32_t)h});
          }
        }
      }
      out.push_back(m);
    }
  }
  return out;
}

/** T.81's reconstruction of one component, in double precision, rounded.
 * A differential frame's (J.2.3.1) is taken without the level shift and,
 * being a difference, without the clamp; @p clamp false leaves out A.3.1's
 * clamp of a non-differential frame as well. */
inline std::vector<int> reconstruct(const Frame & f, const Component & c, uint32_t * pw,
    bool differential = false, bool clamp = true) {
  const uint32_t w = c.bw * 8u, h = c.bh * 8u;
  std::vector<int> out((size_t)w * h);
  const double pi = std::acos(-1.0);
  double cosine[8][8];
  for (int x = 0; x < 8; x++) {
    for (int u = 0; u < 8; u++) { cosine[x][u] = std::cos((2 * x + 1) * u * pi / 16.0); }
  }
  const int top = (1 << f.precision) - 1, shift = differential ? 0 : 1 << (f.precision - 1);
  const bool limit = clamp && !differential;
  for (uint32_t b = 0; b < c.bw * c.bh; b++) {
    double s[64];
    for (int k = 0; k < 64; k++) { s[k] = (double)c.coef[b * 64u + (uint32_t)k] * f.quant[(size_t)c.tq][k]; }
    for (int y = 0; y < 8; y++) {
      for (int x = 0; x < 8; x++) {
        double sum = 0.0;
        for (int v = 0; v < 8; v++) {
          for (int u = 0; u < 8; u++) {
            const double cu = u ? 1.0 : std::sqrt(0.5), cv = v ? 1.0 : std::sqrt(0.5);
            sum += cu * cv * s[v * 8 + u] * cosine[x][u] * cosine[y][v];
          }
        }
        const double val = std::floor(sum / 4.0 + shift + 0.5);
        const int iv = !limit ? (int)val : val < 0.0 ? 0 : val > top ? top : (int)val;
        out[(size_t)((b / c.bw) * 8u + (uint32_t)y) * w + (b % c.bw) * 8u + (uint32_t)x] = iv;
      }
    }
  }
  *pw = w;
  return out;
}

inline uint32_t lcg(uint32_t & x) {
  x = 1664525u * x + 1013904223u;
  return x >> 8;
}

/** Random quantized coefficients: most AC zero, some at the extremes the
 * precision allows (after dequantization the DCT input stays in range). */
inline void fill(Component & c, int precision, const std::vector<int> & q, uint32_t seed) {
  c.coef.assign((size_t)c.bw * c.bh * 64u, 0);
  const int amp = precision == 12 ? 16383 : 1023;  // |coefficient * Q| bound
  for (size_t b = 0; b < (size_t)c.bw * c.bh; b++) {
    int * blk = &c.coef[b * 64u];
    // DC near the extremes in some blocks, so DC differences span the range.
    const uint32_t r = lcg(seed) % 4u;
    const int dc_amp = (precision == 12 ? 2047 * 8 : 127 * 8) / q[0];
    blk[0] = r == 0 ? dc_amp : r == 1 ? -dc_amp : (int)(lcg(seed) % (uint32_t)(2 * dc_amp + 1)) - dc_amp;
    const int nonzero = (int)(lcg(seed) % 20u);
    for (int i = 0; i < nonzero; i++) {
      const int k = 1 + (int)(lcg(seed) % 63u);
      const int m = std::max(1, amp / 8 / q[k]);
      int v = (int)(lcg(seed) % (uint32_t)(2 * m + 1)) - m;
      if (i == 0 && b % 7 == 0) {
        // The extreme the precision allows at this position (category 14 at
        // twelve bits and 10 at eight where the quantization value is 1).
        const int e = amp / q[k];
        v = (lcg(seed) & 1u) ? e : -e;
      }
      blk[k] = v;
    }
  }
}

inline std::vector<int> quant_table(int precision, uint32_t seed) {
  std::vector<int> q(64);
  for (int k = 0; k < 64; k++) {
    q[k] = 1 + (int)((k * 3 + (int)(lcg(seed) % 5u)) % (precision == 12 ? 40 : 30));
  }
  q[0] = 1 + (int)(lcg(seed) % 4u);
  return q;
}

struct Result {
  size_t samples = 0, off = 0, worst = 0;
};

/** Decode @p f's file with this library and compare every sample of every
 * component with T.81's reconstruction. */
inline void check(const Bytes & file, const Frame & f, Result * res) {
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  GIMG_Diagnostics ld = GIMG_DIAGNOSTICS_INIT;
  ASSERT_EQ(gimg_doc_load(s, nullptr, &ld, &doc), GIMG_OK);
  EXPECT_EQ(ld.count, 0u);
  gimg_diagnostics_destroy(&ld);
  GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
  o.jpeg_chroma_upsampling = GIMG_JPEG_CHROMA_UPSAMPLE_SIMPLE;
  GIMG_Diagnostics dd = GIMG_DIAGNOSTICS_INIT;
  o.diagnostics = &dd;
  GIMG_Raster * r = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), &o, &r), GIMG_OK);
  EXPECT_EQ(dd.count, 0u) << (dd.count ? dd.items[0].recommended_action : "");
  gimg_diagnostics_destroy(&dd);
  const GIMG_Pixel_Format * pf = gimg_raster_format(r);
  ASSERT_EQ(gimg_raster_width(r), f.width);
  ASSERT_EQ(gimg_raster_height(r), f.height);
  // An 8-bit frame comes back at 8 bits; a 12-bit one at 12 or held in a
  // 16-bit raster, and then its sample is the raster value's top 12 bits
  // (left-justified, or widened by replicating them). The comparison is of
  // those P bits: the rest carry nothing a P-bit sample holds.
  const unsigned bits = pf->bits_per_channel[0];
  if (f.precision == 8) {
    ASSERT_EQ(bits, 8u);
  } else {
    ASSERT_TRUE(bits == 12u || bits == 16u) << bits << " bits";
  }
  const unsigned drop = bits - (unsigned)f.precision;
  const unsigned n = pf->channel_count;
  ASSERT_EQ(n, f.comps.size() == 1u ? 1u : 4u);
  const int hmax = std::max_element(f.comps.begin(), f.comps.end(),
      [](const Component & a, const Component & b) { return a.h < b.h; })->h;
  const int vmax = std::max_element(f.comps.begin(), f.comps.end(),
      [](const Component & a, const Component & b) { return a.v < b.v; })->v;
  std::vector<std::vector<int>> planes;
  std::vector<uint32_t> pw(f.comps.size());
  for (size_t ci = 0; ci < f.comps.size(); ci++) {
    planes.push_back(reconstruct(f, f.comps[ci], &pw[ci]));
  }
  const uint8_t * px = (const uint8_t *)gimg_raster_pixels_const(r);
  for (uint32_t y = 0; y < f.height; y++) {
    const uint8_t * row = px + (size_t)y * gimg_raster_stride_bytes(r);
    for (uint32_t x = 0; x < f.width; x++) {
      for (size_t ci = 0; ci < f.comps.size(); ci++) {
        const Component & c = f.comps[ci];
        // Each sample of a component covers hmax / h by vmax / v pixels; the
        // SIMPLE upsampling this decode asks for repeats it over them.
        const uint32_t cx = x * (uint32_t)c.h / (uint32_t)hmax;
        const uint32_t cy = y * (uint32_t)c.v / (uint32_t)vmax;
        const int want = planes[ci][(size_t)cy * pw[ci] + cx];
        int got;
        if (bits == 8u) {
          got = row[(size_t)x * n + ci];
        } else {
          uint16_t v;
          std::memcpy(&v, row + ((size_t)x * n + ci) * 2u, 2);
          got = v >> drop;
        }
        const int d = got > want ? got - want : want - got;
        res->samples++;
        if (d) { res->off++; }
        res->worst = std::max(res->worst, (size_t)d);
        if (d > 1) {
          ADD_FAILURE() << "component " << ci << " at " << x << "," << y << ": " << got
                        << ", T.81 reconstructs " << want;
          gimg_raster_destroy(r);
          gimg_doc_destroy(doc);
          gimg_stream_destroy(s);
          return;
        }
      }
      if (n == 4u) {
        uint32_t a;
        if (bits == 8u) {
          a = row[(size_t)x * 4u + 3u];
        } else {
          uint16_t v;
          std::memcpy(&v, row + ((size_t)x * 4u + 3u) * 2u, 2);
          a = v;
        }
        EXPECT_EQ(a, bits == 8u ? 255u : bits == 12u ? 4095u : 65535u);
      }
    }
  }
  gimg_raster_destroy(r);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
}

inline Frame frame(int precision, uint8_t sof, uint32_t w, uint32_t h,
    std::vector<std::pair<int, int>> sampling, bool interleaved, uint32_t restart,
    uint32_t seed) {
  Frame f;
  f.precision = precision;
  f.sof = sof;
  f.width = w;
  f.height = h;
  f.adobe_rgb = sampling.size() == 3u;
  f.interleaved = interleaved;
  f.restart = restart;
  f.quant = {quant_table(precision, seed), quant_table(precision, seed + 1u)};
  int hmax = 1, vmax = 1;
  for (const auto & s : sampling) {
    hmax = std::max(hmax, s.first);
    vmax = std::max(vmax, s.second);
  }
  const uint32_t mx = (w + 8u * (uint32_t)hmax - 1u) / (8u * (uint32_t)hmax);
  const uint32_t my = (h + 8u * (uint32_t)vmax - 1u) / (8u * (uint32_t)vmax);
  for (size_t i = 0; i < sampling.size(); i++) {
    Component c;
    c.id = (int)i + 1;
    c.h = sampling[i].first;
    c.v = sampling[i].second;
    c.tq = i == 0 ? 0 : 1;
    // Padded to whole MCUs (A.2.4): the interleaved raster.
    c.bw = mx * (uint32_t)c.h;
    c.bh = my * (uint32_t)c.v;
    fill(c, precision, f.quant[(size_t)c.tq], seed * 31u + (uint32_t)i);
    f.comps.push_back(c);
  }
  return f;
}


} // namespace jpeg_spec

#endif // GIMG_TESTS_CODEC_JPEG_SPEC_COMMON_H
