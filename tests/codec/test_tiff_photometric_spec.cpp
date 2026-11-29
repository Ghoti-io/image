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
 * TIFF photometric interpretations and layouts no second reference decodes,
 * on files built here byte by byte from sample values the test chooses, with
 * the expected pixels worked out from TIFF 6.0 itself:
 *
 * - **Grayscale at every depth from 1 to 16** (sections 4 and 8): BlackIsZero
 *   and WhiteIsZero, rows packed from the most significant bit and starting
 *   on a byte. A sample v of n bits is the fraction v / (2^n - 1) of white;
 *   it comes back at 8 bits where 255 is a multiple of 2^n - 1 (1, 2, 4 and
 *   8 bits, where the map is exact) and at 16 otherwise, as
 *   floor(v * 65535 / (2^n - 1) + 1/2), the rounding PNG 13.12 states and
 *   this library uses for every widening. WhiteIsZero is 2^n - 1 - v first.
 * - **RGB at every depth from 1 to 16**, chunky and planar (section 6,
 *   PlanarConfiguration 1 and 2), and with an unassociated alpha
 *   (ExtraSamples 2), which passes through.
 * - **Palette at 1, 2, 4 and 8 bits** (section 5), with a ColorMap whose
 *   entries are each k * 257: TIFF's 0..65535 scale says that is k of 255,
 *   and every narrowing to eight bits that keeps 0 and 65535 at the ends
 *   says the same, so the expectation does not depend on how a reader
 *   narrows.
 * - **Separated (section 16), planar**, CMYK at 8 and 16 bits, the inks in
 *   four planes.
 * - **YCbCr (section 21)** at every subsampling the section allows
 *   (horizontal 1, 2 or 4, vertical 1, 2 or 4 and not more than the
 *   horizontal), at sizes that are and are not a whole number of units, with
 *   the default YCbCrCoefficients and with ITU-R BT.709's, and the default
 *   ReferenceBlackWhite (which leaves Y as stored and Cb, Cr less 128). Each
 *   pixel takes the chroma of the data unit it is in. Its RGB is section 21's
 *   formula in double precision, R = Y + (2 - 2 LumaRed) Cr,
 *   B = Y + (2 - 2 LumaBlue) Cb, G = (Y - LumaBlue B - LumaRed R) / LumaGreen,
 *   rounded and clamped to 0..255. The decoder evaluates the same formula
 *   with its four multipliers fixed at 16 fractional bits, as TIFF readers
 *   do, which can put a sample one away from the double-precision answer
 *   where that answer is within the multipliers' error of a half: at most
 *   (|Cb| + |Cr|) * 2^-17 <= 2^-9 of one, so a sample may differ by one, and
 *   no more than 1% of samples may (twice that margin is 0.4%; the ceiling
 *   leaves room for samples that are not spread evenly). The count is
 *   printed.
 *
 * L*a*b* (sections 23 and the ICCLab note) is not here: what RGB a Lab
 * sample is depends on a reference white and a conversion the specification
 * does not give, and the library documents its own choice, which the
 * libtiff comparison already checks.
 */

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ghoti.io/color/color.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

void put16(Bytes & b, uint32_t v) {
  b.push_back((uint8_t)v);
  b.push_back((uint8_t)(v >> 8));
}

void put32(Bytes & b, uint32_t v) {
  put16(b, v & 0xFFFFu);
  put16(b, v >> 16);
}

struct Ent {
  uint16_t tag, type;
  uint32_t count;
  Bytes raw;
};

Ent shorts(uint16_t tag, const std::vector<uint32_t> & v) {
  Ent e{tag, 3, (uint32_t)v.size(), {}};
  for (uint32_t x : v) { put16(e.raw, x); }
  return e;
}

Ent longs(uint16_t tag, const std::vector<uint32_t> & v) {
  Ent e{tag, 4, (uint32_t)v.size(), {}};
  for (uint32_t x : v) { put32(e.raw, x); }
  return e;
}

Ent rationals(uint16_t tag, const std::vector<std::pair<uint32_t, uint32_t>> & v) {
  Ent e{tag, 5, (uint32_t)v.size(), {}};
  for (const auto & x : v) {
    put32(e.raw, x.first);
    put32(e.raw, x.second);
  }
  return e;
}

/** A classic little-endian TIFF of one directory and these strips, with
 * StripOffsets and StripByteCounts filled in. */
Bytes build(std::vector<Ent> ents, const std::vector<Bytes> & strips) {
  std::vector<uint32_t> offsets, counts;
  Bytes data;
  for (const Bytes & s : strips) {
    offsets.push_back((uint32_t)(8u + data.size()));
    counts.push_back((uint32_t)s.size());
    data.insert(data.end(), s.begin(), s.end());
    if (data.size() & 1u) { data.push_back(0); }
  }
  ents.push_back(longs(273, offsets));
  ents.push_back(longs(279, counts));
  std::sort(ents.begin(), ents.end(), [](const Ent & a, const Ent & b) { return a.tag < b.tag; });
  Bytes pool;
  std::vector<uint32_t> where(ents.size(), 0u);
  for (size_t i = 0; i < ents.size(); i++) {
    if (ents[i].raw.size() > 4u) {
      where[i] = (uint32_t)(8u + data.size() + pool.size());
      pool.insert(pool.end(), ents[i].raw.begin(), ents[i].raw.end());
      if (pool.size() & 1u) { pool.push_back(0); }
    }
  }
  Bytes f = {'I', 'I', 42, 0};
  put32(f, (uint32_t)(8u + data.size() + pool.size()));
  f.insert(f.end(), data.begin(), data.end());
  f.insert(f.end(), pool.begin(), pool.end());
  put16(f, (uint32_t)ents.size());
  for (size_t i = 0; i < ents.size(); i++) {
    put16(f, ents[i].tag);
    put16(f, ents[i].type);
    put32(f, ents[i].count);
    if (ents[i].raw.size() <= 4u) {
      Bytes v = ents[i].raw;
      v.resize(4u, 0u);
      f.insert(f.end(), v.begin(), v.end());
    } else {
      put32(f, where[i]);
    }
  }
  put32(f, 0);
  return f;
}

/** Rows of n-bit samples, most significant bit first, each row starting on
 * a byte (section 3's rule for every depth). @p per_row samples a row. */
Bytes pack(const std::vector<uint32_t> & s, unsigned bits, size_t per_row) {
  Bytes out;
  for (size_t r = 0; r * per_row < s.size(); r++) {
    if (bits == 16u) {
      for (size_t i = 0; i < per_row; i++) { put16(out, s[r * per_row + i]); }
      continue;
    }
    uint64_t acc = 0;
    unsigned n = 0;
    for (size_t i = 0; i < per_row; i++) {
      acc = (acc << bits) | s[r * per_row + i];
      n += bits;
      while (n >= 8u) {
        out.push_back((uint8_t)(acc >> (n - 8u)));
        n -= 8u;
      }
    }
    if (n) { out.push_back((uint8_t)(acc << (8u - n))); }
  }
  return out;
}

uint32_t lcg(uint32_t & x) {
  x = 1664525u * x + 1013904223u;
  return x >> 8;
}

/** A decode of page 0: its samples, at its depth, interleaved. */
struct Decoded {
  bool ok = false;
  std::string why;
  uint32_t w = 0, h = 0, channels = 0, bits = 0;
  GIMG_Channel_Model model = GIMG_CHANNEL_UNKNOWN;
  std::vector<uint32_t> v;
};

Decoded decode(const Bytes & file) {
  Decoded d;
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory(file.data(), file.size(), &s) != GIMG_OK) {
    d.why = "no stream";
    return d;
  }
  GIMG_Doc * doc = nullptr;
  GIMG_Diagnostics ld = GIMG_DIAGNOSTICS_INIT, dd = GIMG_DIAGNOSTICS_INIT;
  GIMG_Result r = gimg_doc_load(s, nullptr, &ld, &doc);
  GIMG_Raster * raster = nullptr;
  if (r == GIMG_OK) {
    GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
    o.diagnostics = &dd;
    r = gimg_item_decode(gimg_doc_item(doc, 0), &o, &raster);
  }
  if (r != GIMG_OK) {
    d.why = gimg_result_string(r);
  } else if (ld.count || dd.count) {
    d.why = std::string("a diagnostic: ") +
        ((ld.count ? ld.items[0] : dd.items[0]).recommended_action
                ? (ld.count ? ld.items[0] : dd.items[0]).recommended_action
                : "?");
  } else {
    const GIMG_Pixel_Format * f = gimg_raster_format(raster);
    d.w = gimg_raster_width(raster);
    d.h = gimg_raster_height(raster);
    d.channels = f->channel_count;
    d.bits = f->bits_per_channel[0];
    d.model = f->channel_model;
    const uint8_t * p = (const uint8_t *)gimg_raster_pixels_const(raster);
    for (uint32_t y = 0; y < d.h; y++) {
      const uint8_t * row = p + (size_t)y * gimg_raster_stride_bytes(raster);
      for (size_t i = 0; i < (size_t)d.w * d.channels; i++) {
        if (d.bits == 16u) {
          uint16_t x;
          std::memcpy(&x, row + 2u * i, 2);
          d.v.push_back(x);
        } else {
          d.v.push_back(row[i]);
        }
      }
    }
    d.ok = true;
  }
  gimg_raster_destroy(raster);
  gimg_diagnostics_destroy(&ld);
  gimg_diagnostics_destroy(&dd);
  if (doc) { gimg_doc_destroy(doc); }
  gimg_stream_destroy(s);
  return d;
}

/** The depth a sample of @p bits comes back at, and its value there. */
unsigned out_bits(unsigned bits) { return (255u % ((1u << bits) - 1u)) == 0u ? 8u : 16u; }

uint32_t widen(uint32_t v, unsigned bits) {
  const uint64_t max = ((uint64_t)1 << bits) - 1u;
  const uint64_t top = out_bits(bits) == 8u ? 255u : 65535u;
  // floor(v * top / max + 1/2), in integers.
  return (uint32_t)((2u * (uint64_t)v * top + max) / (2u * max));
}

void expect_samples(const Decoded & d, const std::vector<uint32_t> & want,
    uint32_t w, uint32_t h, uint32_t channels, unsigned bits) {
  ASSERT_TRUE(d.ok) << d.why;
  ASSERT_EQ(d.w, w);
  ASSERT_EQ(d.h, h);
  ASSERT_EQ(d.channels, channels);
  ASSERT_EQ(d.bits, bits);
  ASSERT_EQ(d.v.size(), want.size());
  for (size_t i = 0; i < want.size(); i++) {
    if (d.v[i] != want[i]) {
      ADD_FAILURE() << "sample " << i % channels << " of pixel " << (i / channels) % w
                    << "," << (i / channels) / w << " is " << d.v[i]
                    << ", the file says " << want[i];
      return;
    }
  }
}

std::vector<Ent> page(uint32_t w, uint32_t h, std::vector<uint32_t> bits,
    uint32_t photometric, uint32_t planar = 1) {
  return {longs(256, {w}), longs(257, {h}), shorts(258, bits), shorts(259, {1}),
      shorts(262, {photometric}), shorts(277, {(uint32_t)bits.size()}),
      longs(278, {h}), shorts(284, {planar})};
}

} // namespace

TEST(TiffPhotometricSpec, GrayAtEveryDepthFromOneToSixteen) {
  for (unsigned bits = 1; bits <= 16u; bits++) {
    for (uint32_t photometric : {1u, 0u}) {
      SCOPED_TRACE(std::to_string(bits) + " bits, " +
          (photometric ? "BlackIsZero" : "WhiteIsZero"));
      const uint32_t w = 13, h = 3, max = (1u << bits) - 1u;
      std::vector<uint32_t> s;
      uint32_t seed = bits * 2u + photometric;
      for (uint32_t i = 0; i < w * h; i++) {
        // The two ends, then values spread over the range.
        s.push_back(i == 0 ? 0u : i == 1 ? max : lcg(seed) % (max + 1u));
      }
      std::vector<uint32_t> want;
      for (uint32_t v : s) { want.push_back(widen(photometric ? v : max - v, bits)); }
      expect_samples(decode(build(page(w, h, {bits}, photometric), {pack(s, bits, w)})),
          want, w, h, 1, out_bits(bits));
    }
  }
}

TEST(TiffPhotometricSpec, RgbAtEveryDepthChunkyAndPlanar) {
  for (unsigned bits = 1; bits <= 16u; bits++) {
    for (uint32_t planar : {1u, 2u}) {
      SCOPED_TRACE(std::to_string(bits) + " bits, PlanarConfiguration " +
          std::to_string(planar));
      const uint32_t w = 7, h = 4, max = (1u << bits) - 1u;
      std::vector<uint32_t> s;
      uint32_t seed = bits * 5u + planar;
      for (uint32_t i = 0; i < w * h * 3u; i++) { s.push_back(lcg(seed) % (max + 1u)); }
      s[0] = 0;
      s[1] = max;
      std::vector<Bytes> strips;
      if (planar == 1u) {
        strips.push_back(pack(s, bits, (size_t)w * 3u));
      } else {
        for (unsigned c = 0; c < 3u; c++) {
          std::vector<uint32_t> plane;
          for (uint32_t i = 0; i < w * h; i++) { plane.push_back(s[3u * i + c]); }
          strips.push_back(pack(plane, bits, w));
        }
      }
      // Planar: one strip per plane, which StripOffsets lists in order.
      const std::vector<Ent> e = page(w, h, {bits, bits, bits}, 2, planar);
      std::vector<uint32_t> want;
      for (uint32_t i = 0; i < w * h; i++) {
        for (unsigned c = 0; c < 3u; c++) { want.push_back(widen(s[3u * i + c], bits)); }
        want.push_back(out_bits(bits) == 8u ? 255u : 65535u);
      }
      expect_samples(decode(build(e, strips)), want, w, h, 4, out_bits(bits));
    }
  }
}

TEST(TiffPhotometricSpec, RgbWithAnUnassociatedAlphaPlanar) {
  for (unsigned bits : {8u, 16u}) {
    SCOPED_TRACE(std::to_string(bits) + " bits");
    const uint32_t w = 5, h = 3, max = (1u << bits) - 1u;
    std::vector<std::vector<uint32_t>> planes(4);
    uint32_t seed = bits;
    for (auto & p : planes) {
      for (uint32_t i = 0; i < w * h; i++) { p.push_back(lcg(seed) % (max + 1u)); }
    }
    std::vector<Ent> e = page(w, h, {bits, bits, bits, bits}, 2, 2);
    e.push_back(shorts(338, {2}));
    std::vector<Bytes> strips;
    for (const auto & p : planes) { strips.push_back(pack(p, bits, w)); }
    std::vector<uint32_t> want;
    for (uint32_t i = 0; i < w * h; i++) {
      for (unsigned c = 0; c < 4u; c++) { want.push_back(planes[c][i]); }
    }
    expect_samples(decode(build(e, strips)), want, w, h, 4, bits);
  }
}

TEST(TiffPhotometricSpec, PaletteAtOneTwoFourAndEightBits) {
  for (unsigned bits : {1u, 2u, 4u, 8u}) {
    SCOPED_TRACE(std::to_string(bits) + " bits");
    const uint32_t n = 1u << bits, w = 11, h = 3;
    // Entry i is (k_r, k_g, k_b) of 255, stored as k * 257 out of 65535.
    std::vector<uint32_t> r, g, b;
    for (uint32_t i = 0; i < n; i++) {
      r.push_back(((i * 97u + 13u) % 256u));
      g.push_back(((i * 31u + 200u) % 256u));
      b.push_back(((255u - i * 7u) % 256u));
    }
    // An entry of 255 (stored 65535), so the map cannot be taken for one of
    // eight-bit values, which a reader may guess when every entry is under
    // 256; and one of 0.
    r[0] = 255u;
    g[0] = 0u;
    std::vector<uint32_t> map;
    for (const auto * c : {&r, &g, &b}) {
      for (uint32_t k : *c) { map.push_back(k * 257u); }
    }
    std::vector<uint32_t> idx;
    uint32_t seed = bits;
    for (uint32_t i = 0; i < w * h; i++) { idx.push_back(i < n ? i : lcg(seed) % n); }
    std::vector<Ent> e = page(w, h, {bits}, 3);
    e.push_back(shorts(320, map));
    std::vector<uint32_t> want;
    for (uint32_t i : idx) {
      want.push_back(r[i]);
      want.push_back(g[i]);
      want.push_back(b[i]);
      want.push_back(255u);
    }
    expect_samples(decode(build(e, {pack(idx, bits, w)})), want, w, h, 4, 8);
  }
}

TEST(TiffPhotometricSpec, SeparatedPlanarAtEightAndSixteenBits) {
  for (unsigned bits : {8u, 16u}) {
    SCOPED_TRACE(std::to_string(bits) + " bits");
    const uint32_t w = 6, h = 4, max = (1u << bits) - 1u;
    std::vector<std::vector<uint32_t>> inks(4);
    uint32_t seed = bits * 3u;
    for (auto & p : inks) {
      for (uint32_t i = 0; i < w * h; i++) { p.push_back(lcg(seed) % (max + 1u)); }
      p[0] = 0;
      p[1] = max;
    }
    std::vector<Bytes> strips;
    for (const auto & p : inks) { strips.push_back(pack(p, bits, w)); }
    std::vector<uint32_t> want;
    for (uint32_t i = 0; i < w * h; i++) {
      for (unsigned c = 0; c < 4u; c++) { want.push_back(inks[c][i]); }
    }
    const Decoded d = decode(build(page(w, h, {bits, bits, bits, bits}, 5, 2), strips));
    expect_samples(d, want, w, h, 4, bits);
    EXPECT_EQ(d.model, GIMG_CHANNEL_CMYK);
  }
}

namespace {

struct Luma {
  double red, green, blue;
  std::pair<uint32_t, uint32_t> r, g, b;  ///< As the RATIONALs of tag 529.
};

/** Section 21's formula in double precision, rounded and clamped. */
void ycbcr_reference(const Luma & l, double y, double cb, double cr, uint32_t out[3]) {
  const double c_b = cb - 128.0, c_r = cr - 128.0;
  const double r = y + (2.0 - 2.0 * l.red) * c_r;
  const double b = y + (2.0 - 2.0 * l.blue) * c_b;
  const double g = (y - l.blue * b - l.red * r) / l.green;
  const double v[3] = {r, g, b};
  for (int k = 0; k < 3; k++) {
    const double x = std::floor(v[k] + 0.5);
    out[k] = x <= 0.0 ? 0u : x >= 255.0 ? 255u : (uint32_t)x;
  }
}

} // namespace

TEST(TiffPhotometricSpec, YCbCrAtEverySubsampling) {
  const Luma kDefault{0.299, 0.587, 0.114, {299, 1000}, {587, 1000}, {114, 1000}};
  const Luma kBt709{0.2126, 0.7152, 0.0722, {2126, 10000}, {7152, 10000}, {722, 10000}};
  const std::pair<uint32_t, uint32_t> subs[] = {{1, 1}, {2, 1}, {2, 2}, {4, 1}, {4, 2}, {4, 4}};
  size_t samples = 0, off_by_one = 0;
  for (const Luma * l : {&kDefault, &kBt709}) {
    for (const auto & sub : subs) {
      for (const auto & size : {std::pair<uint32_t, uint32_t>{8, 8},
               std::pair<uint32_t, uint32_t>{13, 7}, std::pair<uint32_t, uint32_t>{1, 1},
               std::pair<uint32_t, uint32_t>{33, 18}}) {
        const uint32_t hs = sub.first, vs = sub.second, w = size.first, h = size.second;
        SCOPED_TRACE("YCbCrSubSampling " + std::to_string(hs) + "," + std::to_string(vs) +
            ", " + std::to_string(w) + "x" + std::to_string(h) +
            (l == &kDefault ? ", default coefficients" : ", BT.709 coefficients"));
        // Data units cover the picture padded to whole units (section 21):
        // hs * vs luma samples in row order, then one Cb and one Cr.
        const uint32_t uw = (w + hs - 1u) / hs, uh = (h + vs - 1u) / vs;
        std::vector<uint32_t> ys((size_t)uw * hs * uh * vs), cbs((size_t)uw * uh), crs((size_t)uw * uh);
        uint32_t seed = hs * 100u + vs * 10u + w + (l == &kDefault ? 0u : 7u);
        for (auto & x : ys) { x = lcg(seed) % 256u; }
        for (auto & x : cbs) { x = lcg(seed) % 256u; }
        for (auto & x : crs) { x = lcg(seed) % 256u; }
        Bytes strip;
        for (uint32_t uy = 0; uy < uh; uy++) {
          for (uint32_t ux = 0; ux < uw; ux++) {
            for (uint32_t iy = 0; iy < vs; iy++) {
              for (uint32_t ix = 0; ix < hs; ix++) {
                strip.push_back((uint8_t)ys[((size_t)(uy * vs + iy) * uw * hs) + ux * hs + ix]);
              }
            }
            strip.push_back((uint8_t)cbs[(size_t)uy * uw + ux]);
            strip.push_back((uint8_t)crs[(size_t)uy * uw + ux]);
          }
        }
        std::vector<Ent> e = page(w, h, {8, 8, 8}, 6);
        e[6] = longs(278, {uh * vs});
        e.push_back(shorts(530, {hs, vs}));
        e.push_back(rationals(529, {l->r, l->g, l->b}));
        e.push_back(rationals(532, {{0, 1}, {255, 1}, {128, 1}, {255, 1}, {128, 1}, {255, 1}}));
        const Decoded d = decode(build(e, {strip}));
        ASSERT_TRUE(d.ok) << d.why;
        ASSERT_EQ(d.w, w);
        ASSERT_EQ(d.h, h);
        ASSERT_EQ(d.channels, 4u);
        ASSERT_EQ(d.bits, 8u);
        for (uint32_t y = 0; y < h; y++) {
          for (uint32_t x = 0; x < w; x++) {
            uint32_t want[3];
            const size_t unit = (size_t)(y / vs) * uw + x / hs;
            ycbcr_reference(*l, ys[(size_t)y * uw * hs + x], cbs[unit], crs[unit], want);
            for (unsigned c = 0; c < 3u; c++) {
              const uint32_t got = d.v[((size_t)y * w + x) * 4u + c];
              const uint32_t delta = got > want[c] ? got - want[c] : want[c] - got;
              samples++;
              if (delta == 1u) { off_by_one++; }
              ASSERT_LE(delta, 1u) << "channel " << c << " of " << x << "," << y
                                   << ": " << got << ", section 21 gives " << want[c];
            }
            ASSERT_EQ(d.v[((size_t)y * w + x) * 4u + 3u], 255u);
          }
        }
      }
    }
  }
  std::printf("YCbCr: %zu of %zu samples one away from the double-precision "
      "formula (ceiling 1%%)\n", off_by_one, samples);
  EXPECT_LE(off_by_one * 100u, samples) << "more samples one away than the multipliers' error allows";
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
