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
 *   horizontal), with the default YCbCrCoefficients and with ITU-R BT.709's,
 *   and the default ReferenceBlackWhite (which leaves Y as stored and Cb, Cr
 *   less 128). Each pixel takes the chroma of the data unit it is in. Its RGB
 *   is section 21's formula in double precision, R = Y + (2 - 2 LumaRed) Cr,
 *   B = Y + (2 - 2 LumaBlue) Cb, G = (Y - LumaBlue B - LumaRed R) / LumaGreen,
 *   rounded and clamped to 0..255. The decoder evaluates the same formula
 *   with its four multipliers fixed at 16 fractional bits, as TIFF readers
 *   do, which can put a sample one away from the double-precision answer
 *   where that answer is within the multipliers' error of a half: at most
 *   (|Cb| + |Cr|) * 2^-17 <= 2^-9 of one, so a sample may differ by one, and
 *   no more than 1% of samples may (twice that margin is 0.4%; the ceiling
 *   leaves room for samples that are not spread evenly). The count is
 *   printed. Section 21 constrains ImageWidth and ImageLength to multiples of
 *   the subsampling; the sizes here that are not (13x7, 1x1, 33x18) are the
 *   library's reading of such a file, the last unit padded as libtiff writes
 *   it, and not something the section states.
 * - **YCbCr with headroom and footroom** (section 20, ReferenceBlackWhite):
 *   CCIR 601.1's [15, 235, 128, 240, 128, 240], which section 20 lists, and
 *   sets with fractional levels, a wider range and a narrower one. Section
 *   20's expansion, FullRangeValue = (code - ReferenceBlack) * CodingRange /
 *   (ReferenceWhite - ReferenceBlack) with CodingRange 255 for Y and 127 for
 *   Cb and Cr, comes before the formula, in real numbers; the bound is the
 *   one above with the expanded values in place of the codes, which can be
 *   larger, and the ceiling stays 1% (5 of 36,864 measured). The
 *   transcription is calibrated first: its slopes are JFIF's published
 *   multipliers for the full range and BT.601's published studio-range ones
 *   for [16, 235, 128, 240, 128, 240], the latter less the 127/127.5 by which
 *   section 20's CodingRange differs from BT.601's.
 *   Reference levels and coefficients that every check at load lets through
 *   but no writer produces (a range a sliver of one code wide, a LumaGreen of
 *   almost nothing) take the formula past what sixteen fractional bits hold.
 * - **Gray and RGB from 17 to 32 bits** in both byte orders, chunky and
 *   planar, BlackIsZero and WhiteIsZero, and RGB with an unassociated alpha.
 *   Compression 1 stores 16- and 32-bit samples as SHORTs and LONGs in the
 *   file's byte order and packs every other depth into bytes most
 *   significant bit first; 24 bits is the exception practice makes (pack()
 *   says which). A sample is the fraction v / (2^n - 1), which a sixteen-bit
 *   raster holds to within one code; which code is the library's documented
 *   choice, floor(v * 65535 / (2^n - 1)), and both are checked.
 * - **Horizontal differencing (section 14) at every depth from 1 to 32**,
 *   gray and RGB, chunky and planar, both byte orders, under Compression 8
 *   in stored blocks; and under YCbCr, where at 1x1 a data unit is a pixel
 *   and section 14 applies as written, and subsampled, where a data unit is
 *   not a pixel, neither section says what a sample is differenced against,
 *   and the file is refused by name under LZW and Deflate (under none and
 *   PackBits, which apply no predictor, the tag has no effect and is ignored
 *   without a report).
 * - **SampleFormat 4**, "undefined", read as unsigned as section 19 advises.
 * - **What is refused at 17 to 32 bits**, each by name: a palette, YCbCr,
 *   separated, CIELab and ICCLab; and depths past 32, and SampleFormat 2
 *   and 3.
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
#include <cstddef>
#include <cstring>
#include <ghoti.io/color/color.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <string>
#include <utility>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

void put16(Bytes & b, uint32_t v, bool be = false) {
  if (be) {
    b.push_back((uint8_t)(v >> 8));
    b.push_back((uint8_t)v);
  } else {
    b.push_back((uint8_t)v);
    b.push_back((uint8_t)(v >> 8));
  }
}

void put32(Bytes & b, uint32_t v, bool be = false) {
  put16(b, be ? v >> 16 : v & 0xFFFFu, be);
  put16(b, be ? v & 0xFFFFu : v >> 16, be);
}

/** A directory entry, kept as values and encoded in the file's byte order
 * when the file is built. A RATIONAL's values are numerator, denominator. */
struct Ent {
  uint16_t tag, type;
  std::vector<uint32_t> vals;

  uint32_t count() const { return (uint32_t)(type == 5u ? vals.size() / 2u : vals.size()); }

  Bytes raw(bool be) const {
    Bytes r;
    for (uint32_t x : vals) {
      if (type == 3u) {
        put16(r, x, be);
      } else {
        put32(r, x, be);
      }
    }
    return r;
  }
};

Ent shorts(uint16_t tag, const std::vector<uint32_t> & v) { return Ent{tag, 3, v}; }

Ent longs(uint16_t tag, const std::vector<uint32_t> & v) { return Ent{tag, 4, v}; }

Ent rationals(uint16_t tag, const std::vector<std::pair<uint32_t, uint32_t>> & v) {
  Ent e{tag, 5, {}};
  for (const auto & x : v) {
    e.vals.push_back(x.first);
    e.vals.push_back(x.second);
  }
  return e;
}

/** A classic TIFF of one directory and these blocks, little-endian ("II") or
 * big-endian ("MM"), with the blocks' offsets and byte counts filled in under
 * @p offsets_tag and @p counts_tag. */
Bytes build_blocks(std::vector<Ent> ents, const std::vector<Bytes> & strips, bool be,
    uint16_t offsets_tag, uint16_t counts_tag) {
  std::vector<uint32_t> offsets, counts;
  Bytes data;
  for (const Bytes & s : strips) {
    offsets.push_back((uint32_t)(8u + data.size()));
    counts.push_back((uint32_t)s.size());
    data.insert(data.end(), s.begin(), s.end());
    if (data.size() & 1u) { data.push_back(0); }
  }
  ents.push_back(longs(offsets_tag, offsets));
  ents.push_back(longs(counts_tag, counts));
  std::sort(ents.begin(), ents.end(), [](const Ent & a, const Ent & b) { return a.tag < b.tag; });
  Bytes pool;
  std::vector<uint32_t> where(ents.size(), 0u);
  for (size_t i = 0; i < ents.size(); i++) {
    const Bytes r = ents[i].raw(be);
    if (r.size() > 4u) {
      where[i] = (uint32_t)(8u + data.size() + pool.size());
      pool.insert(pool.end(), r.begin(), r.end());
      if (pool.size() & 1u) { pool.push_back(0); }
    }
  }
  Bytes f = {(uint8_t)(be ? 'M' : 'I'), (uint8_t)(be ? 'M' : 'I')};
  put16(f, 42, be);
  put32(f, (uint32_t)(8u + data.size() + pool.size()), be);
  f.insert(f.end(), data.begin(), data.end());
  f.insert(f.end(), pool.begin(), pool.end());
  put16(f, (uint32_t)ents.size(), be);
  for (size_t i = 0; i < ents.size(); i++) {
    put16(f, ents[i].tag, be);
    put16(f, ents[i].type, be);
    put32(f, ents[i].count(), be);
    Bytes r = ents[i].raw(be);
    if (r.size() <= 4u) {
      // A value that fits sits in the entry, left-justified (section 2).
      r.resize(4u, 0u);
      f.insert(f.end(), r.begin(), r.end());
    } else {
      put32(f, where[i], be);
    }
  }
  put32(f, 0, be);
  return f;
}

/** build_blocks() with StripOffsets and StripByteCounts. */
Bytes build(std::vector<Ent> ents, const std::vector<Bytes> & strips, bool be = false) {
  return build_blocks(std::move(ents), strips, be, 273, 279);
}

/** build_blocks() with TileOffsets and TileByteCounts. */
Bytes build_tiled(std::vector<Ent> ents, const std::vector<Bytes> & tiles, bool be = false) {
  return build_blocks(std::move(ents), tiles, be, 324, 325);
}

/** Rows of n-bit samples, each row starting on a byte (section 3's rule for
 * every depth). Compression 1's layout (TIFF 6.0, the Compression field):
 * sixteen- and thirty-two-bit samples are SHORTs and LONGs in the file's
 * byte order, and every other depth is packed into BYTEs "as tightly as
 * possible", most significant bit first, which is a byte order of its own.
 * Twenty-four bits is the one depth where practice parts from that text:
 * the spec's BYTE rule reads a sample's bytes most significant first in
 * either kind of file, while libtiff writes them in the file's byte order
 * (it swaps them as triples for a host of the other order) and readers
 * read them so. This packs twenty-four bits in the file's order, which is
 * the same bytes as the spec's reading in a big-endian file and the
 * practice in a little-endian one; @p per_row samples a row. */
Bytes pack(const std::vector<uint32_t> & s, unsigned bits, size_t per_row, bool be = false) {
  Bytes out;
  for (size_t r = 0; r * per_row < s.size(); r++) {
    if (bits == 16u || bits == 24u || bits == 32u) {
      for (size_t i = 0; i < per_row; i++) {
        const uint32_t v = s[r * per_row + i];
        for (unsigned k = 0; k < bits / 8u; k++) {
          const unsigned byte = be ? bits / 8u - 1u - k : k;
          out.push_back((uint8_t)(v >> (8u * byte)));
        }
      }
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

/** Section 14's horizontal differencing, on samples before they are packed:
 * each sample after the first @p stride of a row less the one @p stride
 * before it, modulo 2^bits. */
std::vector<uint32_t> difference(const std::vector<uint32_t> & s, unsigned bits,
    size_t per_row, size_t stride) {
  const uint64_t mod = (uint64_t)1 << bits;
  std::vector<uint32_t> d = s;
  for (size_t r = 0; r * per_row < s.size(); r++) {
    for (size_t i = stride; i < per_row; i++) {
      const size_t at = r * per_row + i;
      d[at] = (uint32_t)(((uint64_t)s[at] + mod - s[at - stride]) % mod);
    }
  }
  return d;
}

/** A zlib stream (RFC 1950) of stored Deflate blocks (RFC 1951 3.2.4), for
 * Compression 8: no compression to get wrong, and the predictor's output
 * still has to pass through a decompressor to be undone. */
Bytes zlib_stored(const Bytes & in) {
  Bytes out = {0x78, 0x01};
  size_t at = 0;
  do {
    const size_t n = std::min<size_t>(65535u, in.size() - at);
    out.push_back(at + n == in.size() ? 1u : 0u);
    put16(out, (uint32_t)n);
    put16(out, (uint32_t)(~n & 0xFFFFu));
    out.insert(out.end(), in.begin() + (std::ptrdiff_t)at, in.begin() + (std::ptrdiff_t)(at + n));
    at += n;
  } while (at < in.size());
  uint32_t a = 1, b = 0;
  for (uint8_t c : in) {
    a = (a + c) % 65521u;
    b = (b + a) % 65521u;
  }
  put32(out, (b << 16) | a, true);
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
  GIMG_Result result = GIMG_OK;  ///< Of the load, or of the decode after it.
  std::string first_error;       ///< The first GIMG_DIAG_ERROR's text, if any.
  /** The load's diagnostics, when the caller said it expects some: text and
   * tag of each. */
  std::vector<std::pair<std::string, uint32_t>> load_said;
  uint32_t w = 0, h = 0, channels = 0, bits = 0;
  GIMG_Channel_Model model = GIMG_CHANNEL_UNKNOWN;
  std::vector<uint32_t> v;
};

Decoded decode(const Bytes & file, uint8_t narrowing = GIMG_TIFF_NARROW_ROUND,
    bool load_may_warn = false, uint8_t strict = 0) {
  Decoded d;
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory(file.data(), file.size(), &s) != GIMG_OK) {
    d.why = "no stream";
    return d;
  }
  GIMG_Doc * doc = nullptr;
  GIMG_Diagnostics ld = GIMG_DIAGNOSTICS_INIT, dd = GIMG_DIAGNOSTICS_INIT;
  GIMG_Load_Options lo = GIMG_LOAD_OPTIONS_INIT;
  lo.tiff_narrowing = narrowing;
  lo.strict = strict;
  GIMG_Result r = gimg_doc_load(s, &lo, &ld, &doc);
  for (size_t i = 0; i < ld.count; i++) {
    d.load_said.emplace_back(
        ld.items[i].recommended_action ? ld.items[i].recommended_action : "?",
        ld.items[i].chunk_or_tag_id);
  }
  GIMG_Raster * raster = nullptr;
  if (r == GIMG_OK) {
    GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
    o.diagnostics = &dd;
    r = gimg_item_decode(gimg_doc_item(doc, 0), &o, &raster);
  }
  d.result = r;
  for (const GIMG_Diagnostics * g : {&ld, &dd}) {
    for (size_t i = 0; i < g->count && d.first_error.empty(); i++) {
      if (g->items[i].severity == GIMG_DIAG_ERROR && g->items[i].recommended_action) {
        d.first_error = g->items[i].recommended_action;
      }
    }
  }
  if (r != GIMG_OK) {
    d.why = gimg_result_string(r);
  } else if ((ld.count && !load_may_warn) || dd.count) {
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

} // namespace

namespace {

/** One ReferenceBlackWhite, as the six RATIONALs of tag 532 and as the
 * values they state. */
struct RefBlackWhite {
  std::vector<std::pair<uint32_t, uint32_t>> raw;
  double v[6];
};

RefBlackWhite ref_black_white(const std::vector<std::pair<uint32_t, uint32_t>> & raw) {
  RefBlackWhite r{raw, {}};
  for (size_t k = 0; k < 6u; k++) { r.v[k] = (double)raw[k].first / (double)raw[k].second; }
  return r;
}

/** Section 20's coding range expansion, then section 21's formula, in double
 * precision (ycbcr_real), then rounded and clamped (ycbcr_reference). FullRangeValue = (code - ReferenceBlack) *
 * CodingRange / (ReferenceWhite - ReferenceBlack), with CodingRange
 * 2^BitsPerSample - 1 = 255 for Y and 127 for Cb and Cr. */
void ycbcr_real(const Luma & l, const RefBlackWhite & rbw, double y, double cb,
    double cr, double v[3]) {
  const double yy = (y - rbw.v[0]) * 255.0 / (rbw.v[1] - rbw.v[0]);
  const double c_b = (cb - rbw.v[2]) * 127.0 / (rbw.v[3] - rbw.v[2]);
  const double c_r = (cr - rbw.v[4]) * 127.0 / (rbw.v[5] - rbw.v[4]);
  const double r = yy + (2.0 - 2.0 * l.red) * c_r;
  const double b = yy + (2.0 - 2.0 * l.blue) * c_b;
  const double g = (yy - l.blue * b - l.red * r) / l.green;
  v[0] = r;
  v[1] = g;
  v[2] = b;
}

void ycbcr_reference(const Luma & l, const RefBlackWhite & rbw, double y, double cb,
    double cr, uint32_t out[3]) {
  double v[3];
  ycbcr_real(l, rbw, y, cb, cr, v);
  for (int k = 0; k < 3; k++) {
    const double x = std::floor(v[k] + 0.5);
    out[k] = x <= 0.0 ? 0u : x >= 255.0 ? 255u : (uint32_t)x;
  }
}

const Luma kDefault{0.299, 0.587, 0.114, {299, 1000}, {587, 1000}, {114, 1000}};
const Luma kBt709{0.2126, 0.7152, 0.0722, {2126, 10000}, {7152, 10000}, {722, 10000}};

/** Samples compared, and of those one away and two or more away. */
struct YccCount {
  size_t samples = 0, off_by_one = 0, worst = 0;
};

/** One YCbCr page of these dimensions, coefficients and reference levels,
 * random samples, every pixel against ycbcr_reference(). */
/** Section 14's differencing of 8-bit samples, @p stride apart, along rows
 * of @p row bytes. Declared here, defined with the predictor's tests. */
Bytes difference8(const Bytes & b, size_t row, size_t stride);

/** What the load says of a YCbCr size section 21 does not allow. */
const char k_ycbcr_partial[] =
    "ImageWidth or ImageLength (or a tile's) is not a multiple of the YCbCr "
    "subsampling, which TIFF 6.0 section 21 requires; the last data units "
    "were read padded";

/** With @p predictor 2 the strip is differenced along rows of 3 * w bytes at
 * a stride of three and stored as Compression 8, which is section 14 as
 * written only when a data unit is one pixel (1x1). */
void ycbcr_case(const Luma & l, const RefBlackWhite & rbw, uint32_t hs, uint32_t vs,
    uint32_t w, uint32_t h, uint32_t seed, YccCount & count, uint32_t predictor = 1) {
  // Data units (section 21): hs * vs luma samples in row order, then one Cb
  // and one Cr. A size that is not a multiple of the subsampling, which
  // section 21 does not allow, is padded to whole units.
  const uint32_t uw = (w + hs - 1u) / hs, uh = (h + vs - 1u) / vs;
  std::vector<uint32_t> ys((size_t)uw * hs * uh * vs), cbs((size_t)uw * uh), crs((size_t)uw * uh);
  for (auto & x : ys) { x = lcg(seed) % 256u; }
  for (auto & x : cbs) { x = lcg(seed) % 256u; }
  for (auto & x : crs) { x = lcg(seed) % 256u; }
  // Both ends of every component, so footroom and headroom codes are there.
  ys[0] = 0u;
  if (ys.size() > 1u) { ys[1] = 255u; }
  cbs[0] = 0u;
  crs[0] = 255u;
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
  e.push_back(rationals(529, {l.r, l.g, l.b}));
  e.push_back(rationals(532, rbw.raw));
  if (predictor == 2u) {
    e[3] = shorts(259, {8});
    e.push_back(shorts(317, {2}));
    strip = zlib_stored(difference8(strip, (size_t)w * 3u, 3u));
  }
  const Decoded d = decode(build(e, {strip}), GIMG_TIFF_NARROW_ROUND, true);
  ASSERT_TRUE(d.ok) << d.why;
  // A size section 21 does not allow is read, padded, and said; one it
  // allows is read in silence.
  if (w % hs != 0u || h % vs != 0u) {
    ASSERT_EQ(d.load_said.size(), 1u);
    EXPECT_EQ(d.load_said[0].first, k_ycbcr_partial);
    EXPECT_EQ(d.load_said[0].second, 530u);
  } else {
    EXPECT_TRUE(d.load_said.empty()) << d.load_said[0].first;
  }
  ASSERT_EQ(d.w, w);
  ASSERT_EQ(d.h, h);
  ASSERT_EQ(d.channels, 4u);
  ASSERT_EQ(d.bits, 8u);
  for (uint32_t y = 0; y < h; y++) {
    for (uint32_t x = 0; x < w; x++) {
      uint32_t want[3];
      const size_t unit = (size_t)(y / vs) * uw + x / hs;
      ycbcr_reference(l, rbw, ys[(size_t)y * uw * hs + x], cbs[unit], crs[unit], want);
      for (unsigned c = 0; c < 3u; c++) {
        const uint32_t got = d.v[((size_t)y * w + x) * 4u + c];
        const uint32_t delta = got > want[c] ? got - want[c] : want[c] - got;
        count.samples++;
        if (delta == 1u) { count.off_by_one++; }
        count.worst = std::max(count.worst, (size_t)delta);
        ASSERT_LE(delta, 1u) << "channel " << c << " of " << x << "," << y << " (Y "
                             << ys[(size_t)y * uw * hs + x] << ", Cb " << cbs[unit]
                             << ", Cr " << crs[unit] << "): " << got
                             << ", sections 20 and 21 give " << want[c];
      }
      ASSERT_EQ(d.v[((size_t)y * w + x) * 4u + 3u], 255u);
    }
  }
}

} // namespace

TEST(TiffPhotometricSpec, YCbCrAtEverySubsampling) {
  const RefBlackWhite full =
      ref_black_white({{0, 1}, {255, 1}, {128, 1}, {255, 1}, {128, 1}, {255, 1}});
  const std::pair<uint32_t, uint32_t> subs[] = {{1, 1}, {2, 1}, {2, 2}, {4, 1}, {4, 2}, {4, 4}};
  YccCount count;
  for (const Luma * l : {&kDefault, &kBt709}) {
    for (const auto & sub : subs) {
      for (const auto & size : {std::pair<uint32_t, uint32_t>{8, 8},
               std::pair<uint32_t, uint32_t>{13, 7}, std::pair<uint32_t, uint32_t>{1, 1},
               std::pair<uint32_t, uint32_t>{33, 18}}) {
        const uint32_t hs = sub.first, vs = sub.second, w = size.first, h = size.second;
        SCOPED_TRACE("YCbCrSubSampling " + std::to_string(hs) + "," + std::to_string(vs) +
            ", " + std::to_string(w) + "x" + std::to_string(h) +
            (l == &kDefault ? ", default coefficients" : ", BT.709 coefficients"));
        ycbcr_case(*l, full, hs, vs, w, h, hs * 100u + vs * 10u + w + (l == &kDefault ? 0u : 7u),
            count);
        if (HasFatalFailure()) { return; }
      }
    }
  }
  std::printf("YCbCr: %zu of %zu samples one away from the double-precision "
      "formula (ceiling 1%%)\n", count.off_by_one, count.samples);
  EXPECT_LE(count.off_by_one * 100u, count.samples)
      << "more samples one away than the multipliers' error allows";
}

TEST(TiffPhotometricSpec, AStrictLoadRefusesAYCbCrSizeSectionTwentyOneDoesNotAllow) {
  // Section 21: "ImageWidth and ImageLength are constrained to be integer
  // multiples of YCbCrSubsampleHoriz and YCbCrSubsampleVert respectively.
  // TileWidth and TileLength have the same constraints." The default load
  // reads such a file padded, with a warning (above); a strict load refuses
  // it as a file the section does not allow, and reads every size it does.
  struct Case {
    uint32_t hs, vs, w, h;
    bool allowed;
  };
  const Case cases[] = {{2, 1, 13, 7, false}, {2, 1, 14, 7, true},
      {2, 2, 14, 7, false}, {2, 2, 14, 8, true}, {4, 2, 30, 8, false},
      {4, 4, 32, 15, false}, {4, 4, 32, 16, true}, {1, 1, 13, 7, true}};
  for (const Case & c : cases) {
    SCOPED_TRACE(std::to_string(c.hs) + "x" + std::to_string(c.vs) + " at " +
        std::to_string(c.w) + "x" + std::to_string(c.h));
    const uint32_t uw = (c.w + c.hs - 1u) / c.hs, uh = (c.h + c.vs - 1u) / c.vs;
    const Bytes strip((size_t)uw * uh * (c.hs * c.vs + 2u), 128u);
    std::vector<Ent> e = page(c.w, c.h, {8, 8, 8}, 6);
    e[6] = longs(278, {uh * c.vs});
    e.push_back(shorts(530, {c.hs, c.vs}));
    const Bytes file = build(e, {strip});
    const Decoded lenient = decode(file, GIMG_TIFF_NARROW_ROUND, true);
    ASSERT_TRUE(lenient.ok) << lenient.why;
    EXPECT_EQ(lenient.load_said.size(), c.allowed ? 0u : 1u);
    const Decoded strict = decode(file, GIMG_TIFF_NARROW_ROUND, false, 1);
    if (c.allowed) {
      EXPECT_TRUE(strict.ok) << strict.why;
    } else {
      EXPECT_EQ(strict.result, GIMG_ERR_CORRUPT);
      EXPECT_EQ(strict.first_error, k_ycbcr_partial);
    }
  }
  // JPEG compression is not judged: the subsampling there is the JPEG's own,
  // and a JPEG frame of any size is whole. A 13x7 picture saved by this
  // library's JPEG writer, as one compression-7 strip of a YCbCr page.
  {
    SCOPED_TRACE("compression 7");
    GIMG_Raster * r = nullptr;
    ASSERT_EQ(gimg_raster_create(13, 7, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED,
                  nullptr, 0, &r),
        GIMG_OK);
    uint8_t * px = (uint8_t *)gimg_raster_pixels(r);
    for (size_t i = 0; i < gimg_raster_stride_bytes(r) * 7u; i++) {
      px[i] = (i % 4u) == 3u ? 255u : 0x60u; // Opaque: the writer keeps no alpha.
    }
    GIMG_Doc * jd = nullptr;
    ASSERT_EQ(gimg_doc_from_raster(r, &jd), GIMG_OK);
    gimg_raster_destroy(r);
    GIMG_Stream * out = nullptr;
    ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
    ASSERT_EQ(gimg_doc_save(jd, out, "jpeg", nullptr, nullptr), GIMG_OK);
    const void * buf = nullptr;
    size_t size = 0;
    ASSERT_EQ(gimg_stream_output_buffer(out, &buf, &size), GIMG_OK);
    const Bytes jpeg((const uint8_t *)buf, (const uint8_t *)buf + size);
    gimg_stream_destroy(out);
    gimg_doc_destroy(jd);
    std::vector<Ent> e = page(13, 7, {8, 8, 8}, 6);
    e[3] = shorts(259, {7});
    e.push_back(shorts(530, {2, 2}));
    const Decoded strict = decode(build(e, {jpeg}), GIMG_TIFF_NARROW_ROUND, false, 1);
    EXPECT_TRUE(strict.ok) << strict.why;
  }
  // Tiles: a TileWidth that is not a multiple of the subsampling is outside
  // the section too, where the image itself is whole units. (Every such
  // width is also not a multiple of 16, which section 15 refuses on its own
  // account, later in the load: the first damage named is this one.)
  for (const bool whole : {true, false}) {
    SCOPED_TRACE(whole ? "tiles of whole units" : "tiles of a part unit");
    const uint32_t tw = whole ? 16u : 18u, tl = 16u, w = 32u, h = 16u;
    const uint32_t across = (w + tw - 1u) / tw;
    // At 4x2 a data unit is four luma samples wide: 18 holds four and a half.
    const Bytes tile((size_t)((tw + 3u) / 4u) * (tl / 2u) * 10u, 128u);
    std::vector<Ent> e = {longs(256, {w}), longs(257, {h}), shorts(258, {8, 8, 8}),
        shorts(259, {1}), shorts(262, {6}), shorts(277, {3}), shorts(284, {1}),
        longs(322, {tw}), longs(323, {tl}), shorts(530, {4, 2})};
    const Decoded strict = decode(build_tiled(e, std::vector<Bytes>(across, tile)),
        GIMG_TIFF_NARROW_ROUND, false, 1);
    if (whole) {
      EXPECT_TRUE(strict.ok) << strict.why;
    } else {
      EXPECT_EQ(strict.result, GIMG_ERR_CORRUPT);
      EXPECT_EQ(strict.first_error, k_ycbcr_partial);
    }
  }
}

namespace {

/** What the load says of YCbCrSubsampleVert greater than ...Horiz. */
const char k_ycbcr_vert[] =
    "YCbCrSubsampleVert is greater than YCbCrSubsampleHoriz, which TIFF 6.0 "
    "section 21 does not allow; the page was read with the subsampling it "
    "states";

/** What the load says of a tile size section 15 does not allow. */
const char k_tile_size[] =
    "TileWidth or TileLength is not a multiple of 16, which TIFF 6.0 section "
    "15 requires; the tiles were read as stored";

} // namespace

TEST(TiffPhotometricSpec, AYCbCrSubsamplingTallerThanWideIsReadAndRefusedWhenStrict) {
  // Section 21: "YCbCrSubsampleVert shall always be less than or equal to
  // YCbCrSubsampleHoriz." Its data units - h*v luma samples in rows of h,
  // then Cb and Cr, a row of units spanning v image rows - are as defined at
  // 1x2, 1x4 and 2x4 as at 2x1, so the default load reads them so, with a
  // warning (tag 530, at the directory); a strict load refuses the file as
  // damage. Each luma sample is a different value and the chroma is neutral,
  // so every pixel names the sample the reader put there, which is checked
  // against the section's layout, computed here. The controls are the
  // subsamplings the section allows, read in silence and strict.
  struct Case {
    uint32_t hs, vs;
    bool allowed;
  };
  const Case cases[] = {{1, 2, false}, {1, 4, false}, {2, 4, false},
      {1, 1, true}, {2, 1, true}, {2, 2, true}, {4, 2, true}, {4, 4, true}};
  for (const Case & c : cases) {
    SCOPED_TRACE(std::to_string(c.hs) + "x" + std::to_string(c.vs));
    const uint32_t w = 8, h = 8, uw = w / c.hs, uh = h / c.vs;
    Bytes strip;
    std::vector<uint32_t> want(w * h, 0u);
    uint32_t k = 1;
    for (uint32_t uy = 0; uy < uh; uy++) {
      for (uint32_t ux = 0; ux < uw; ux++) {
        for (uint32_t i = 0; i < c.hs * c.vs; i++) {
          strip.push_back((uint8_t)k);
          want[(uy * c.vs + i / c.hs) * w + ux * c.hs + i % c.hs] = k;
          k = k % 254u + 1u;
        }
        strip.push_back(128u);
        strip.push_back(128u);
      }
    }
    std::vector<Ent> e = page(w, h, {8, 8, 8}, 6);
    e.push_back(shorts(530, {c.hs, c.vs}));
    const Bytes file = build(e, {strip});
    const Decoded lenient = decode(file, GIMG_TIFF_NARROW_ROUND, true);
    ASSERT_TRUE(lenient.ok) << lenient.why;
    if (c.allowed) {
      EXPECT_TRUE(lenient.load_said.empty()) << lenient.load_said[0].first;
    } else {
      ASSERT_EQ(lenient.load_said.size(), 1u);
      EXPECT_EQ(lenient.load_said[0].first, k_ycbcr_vert);
      EXPECT_EQ(lenient.load_said[0].second, 530u);
    }
    ASSERT_EQ(lenient.w, w);
    ASSERT_EQ(lenient.h, h);
    for (uint32_t i = 0; i < w * h; i++) {
      for (unsigned ch = 0; ch < 3u; ch++) {
        ASSERT_EQ(lenient.v[i * 4u + ch], want[i])
            << "pixel " << i % w << "," << i / w << " channel " << ch;
      }
    }
    const Decoded strict = decode(file, GIMG_TIFF_NARROW_ROUND, false, 1);
    if (c.allowed) {
      EXPECT_TRUE(strict.ok) << strict.why;
    } else {
      EXPECT_EQ(strict.result, GIMG_ERR_CORRUPT);
      EXPECT_EQ(strict.first_error, k_ycbcr_vert);
    }
  }
}

namespace {

/** What the load says of a YCbCr subsampling of 3. */
const char k_ycbcr_three[] =
    "a YCbCr subsampling of 3, which TIFF 6.0 section 21 does not define "
    "(it allows 1, 2 and 4); the page was read with the data units the "
    "section lays out for it";

} // namespace

TEST(TiffPhotometricSpec, AYCbCrSubsamplingOfThreeIsReadAndRefusedWhenStrict) {
  // Section 21 gives 1, 2 and 4 as the values of YCbCrSubsampleHoriz and
  // YCbCrSubsampleVert; 3 is a value the format does not define, which is
  // damage. Its data units - h*v luma samples in rows of h, then Cb and Cr,
  // a unit row spanning v image rows - are as defined as the others', so the
  // default load reads them so, with a warning (tag 530, at the directory),
  // and a strict load refuses the file. Each luma sample is a different value
  // and the chroma neutral, so every pixel names the sample the reader put
  // there, checked against that layout. libtiff refuses every one of these
  // (TiffOracle.TileSizesSectionFifteenDoesNotAllowReadAsLibtiffReadsThem).
  // 1x3 and 2x3 are also taller than wide, said second. The controls are the
  // subsamplings the section allows, read in silence and strict; zero and
  // values past 4 are refused by both loads.
  struct Case {
    uint32_t hs, vs;
    std::vector<const char *> said;
  };
  const std::vector<Case> cases = {{3, 1, {k_ycbcr_three}},
      {3, 3, {k_ycbcr_three}}, {3, 2, {k_ycbcr_three}}, {4, 3, {k_ycbcr_three}},
      {1, 3, {k_ycbcr_three, k_ycbcr_vert}}, {2, 3, {k_ycbcr_three, k_ycbcr_vert}},
      {2, 2, {}}, {4, 4, {}}, {4, 1, {}}};
  for (const Case & c : cases) {
    SCOPED_TRACE(std::to_string(c.hs) + "x" + std::to_string(c.vs));
    const uint32_t w = 12, h = 12, uw = w / c.hs, uh = h / c.vs;
    Bytes strip;
    std::vector<uint32_t> want(w * h, 0u);
    uint32_t k = 1;
    for (uint32_t uy = 0; uy < uh; uy++) {
      for (uint32_t ux = 0; ux < uw; ux++) {
        for (uint32_t i = 0; i < c.hs * c.vs; i++) {
          strip.push_back((uint8_t)k);
          want[(uy * c.vs + i / c.hs) * w + ux * c.hs + i % c.hs] = k;
          k = k % 254u + 1u;
        }
        strip.push_back(128u);
        strip.push_back(128u);
      }
    }
    std::vector<Ent> e = page(w, h, {8, 8, 8}, 6);
    e.push_back(shorts(530, {c.hs, c.vs}));
    const Bytes file = build(e, {strip});
    const Decoded lenient = decode(file, GIMG_TIFF_NARROW_ROUND, true);
    ASSERT_TRUE(lenient.ok) << lenient.why;
    ASSERT_EQ(lenient.load_said.size(), c.said.size());
    for (size_t i = 0; i < c.said.size(); i++) {
      EXPECT_EQ(lenient.load_said[i].first, c.said[i]);
      EXPECT_EQ(lenient.load_said[i].second, 530u);
    }
    ASSERT_EQ(lenient.w, w);
    ASSERT_EQ(lenient.h, h);
    for (uint32_t i = 0; i < w * h; i++) {
      for (unsigned ch = 0; ch < 3u; ch++) {
        ASSERT_EQ(lenient.v[i * 4u + ch], want[i])
            << "pixel " << i % w << "," << i / w << " channel " << ch;
      }
    }
    const Decoded strict = decode(file, GIMG_TIFF_NARROW_ROUND, false, 1);
    if (c.said.empty()) {
      EXPECT_TRUE(strict.ok) << strict.why;
    } else {
      EXPECT_EQ(strict.result, GIMG_ERR_CORRUPT);
      EXPECT_EQ(strict.first_error, k_ycbcr_three);
    }
  }
  for (const auto & sub : {std::pair<uint32_t, uint32_t>{0, 2},
           std::pair<uint32_t, uint32_t>{5, 1}, std::pair<uint32_t, uint32_t>{8, 8}}) {
    SCOPED_TRACE(std::to_string(sub.first) + "x" + std::to_string(sub.second));
    std::vector<Ent> e = page(40, 40, {8, 8, 8}, 6);
    e.push_back(shorts(530, {sub.first, sub.second}));
    const Bytes file = build(e, {Bytes(40u * 40u * 3u, 128u)});
    for (const uint8_t strict : {(uint8_t)0, (uint8_t)1}) {
      const Decoded d = decode(file, GIMG_TIFF_NARROW_ROUND, false, strict);
      EXPECT_EQ(d.result, GIMG_ERR_CORRUPT) << (int)strict;
    }
  }
}

TEST(TiffPhotometricSpec, ATileSizeSectionFifteenDoesNotAllowIsReadAndRefusedWhenStrict) {
  // Section 15: "TileWidth must be a multiple of 16" and "TileLength must be
  // a multiple of 16". A tile of another size is still a rectangle of pixels
  // at an offset: the default load reads it as stored, with one warning at
  // the directory naming TileWidth (322) when that is at fault and
  // TileLength (323) otherwise, and a strict load refuses the file as damage.
  // Every tile is checked against the same picture stored in one strip; the
  // controls are sizes the section allows, read in silence and strict.
  // libtiff reads every one of these as this codec does
  // (TiffOracle.TileSizesSectionFifteenDoesNotAllowReadAsLibtiffReadsThem).
  struct Case {
    uint32_t tw, tl;
    uint32_t tag; ///< 0 for a size the section allows.
  };
  const Case cases[] = {{16, 16, 0}, {32, 16, 0}, {16, 48, 0}, {8, 8, 322},
      {16, 8, 323}, {8, 16, 322}, {24, 32, 322}, {20, 20, 322}, {32, 20, 323},
      {1, 1, 322}};
  const uint32_t w = 40, h = 36;
  Bytes picture(w * h);
  for (uint32_t i = 0; i < w * h; i++) {
    picture[i] = (uint8_t)((7u * (i % w) + 13u * (i / w)) % 251u);
  }
  const Decoded stripped = decode(build(page(w, h, {8}, 1), {picture}));
  ASSERT_TRUE(stripped.ok) << stripped.why;
  for (const Case & c : cases) {
    SCOPED_TRACE(std::to_string(c.tw) + "x" + std::to_string(c.tl));
    std::vector<Bytes> tiles;
    for (uint32_t ty = 0; ty < h; ty += c.tl) {
      for (uint32_t tx = 0; tx < w; tx += c.tw) {
        Bytes t(c.tw * c.tl, 0u);
        for (uint32_t y = 0; y < c.tl && ty + y < h; y++) {
          for (uint32_t x = 0; x < c.tw && tx + x < w; x++) {
            t[y * c.tw + x] = picture[(ty + y) * w + tx + x];
          }
        }
        tiles.push_back(t);
      }
    }
    const std::vector<Ent> e = {longs(256, {w}), longs(257, {h}), shorts(258, {8}),
        shorts(259, {1}), shorts(262, {1}), shorts(277, {1}), shorts(284, {1}),
        longs(322, {c.tw}), longs(323, {c.tl})};
    const Bytes file = build_tiled(e, tiles);
    const Decoded lenient = decode(file, GIMG_TIFF_NARROW_ROUND, true);
    ASSERT_TRUE(lenient.ok) << lenient.why;
    EXPECT_EQ(lenient.v, stripped.v) << "a tile is a storage layout";
    if (c.tag == 0u) {
      EXPECT_TRUE(lenient.load_said.empty()) << lenient.load_said[0].first;
    } else {
      ASSERT_EQ(lenient.load_said.size(), 1u);
      EXPECT_EQ(lenient.load_said[0].first, k_tile_size);
      EXPECT_EQ(lenient.load_said[0].second, c.tag);
    }
    const Decoded strict = decode(file, GIMG_TIFF_NARROW_ROUND, false, 1);
    if (c.tag == 0u) {
      EXPECT_TRUE(strict.ok) << strict.why;
      EXPECT_EQ(strict.v, stripped.v);
    } else {
      EXPECT_EQ(strict.result, GIMG_ERR_CORRUPT);
      EXPECT_EQ(strict.first_error, k_tile_size);
    }
  }
}

TEST(TiffPhotometricSpec, YCbCrWithHeadroomAndFootroom) {
  // Section 20's two "useful" sets are the full range above and CCIR 601.1's
  // [15, 235, 128, 240, 128, 240]; then reference levels that are not whole
  // codes and differ between Cb and Cr, a range wider than the codes (which
  // compresses), and a narrow one (which expands until most samples clamp).
  const RefBlackWhite sets[] = {
      ref_black_white({{15, 1}, {235, 1}, {128, 1}, {240, 1}, {128, 1}, {240, 1}}),
      ref_black_white({{33, 2}, {471, 2}, {255, 2}, {961, 4}, {513, 4}, {1919, 8}}),
      ref_black_white({{0, 1}, {510, 1}, {128, 1}, {382, 1}, {64, 1}, {320, 1}}),
      ref_black_white({{64, 1}, {192, 1}, {128, 1}, {160, 1}, {120, 1}, {136, 1}}),
  };
  const std::pair<uint32_t, uint32_t> subs[] = {{1, 1}, {2, 2}, {4, 2}};
  YccCount count;
  int which = 0;
  for (const RefBlackWhite & rbw : sets) {
    for (const Luma * l : {&kDefault, &kBt709}) {
      for (const auto & sub : subs) {
        SCOPED_TRACE("ReferenceBlackWhite set " + std::to_string(which) +
            ", YCbCrSubSampling " + std::to_string(sub.first) + "," +
            std::to_string(sub.second) +
            (l == &kDefault ? ", default coefficients" : ", BT.709 coefficients"));
        ycbcr_case(*l, rbw, sub.first, sub.second, 32, 16,
            (uint32_t)which * 1000u + sub.first * 10u + sub.second + (l == &kDefault ? 0u : 5u),
            count);
        if (HasFatalFailure()) { return; }
      }
    }
    which++;
  }
  std::printf("YCbCr with ReferenceBlackWhite: %zu of %zu samples one away from "
      "the double-precision formula (ceiling 1%%)\n", count.off_by_one, count.samples);
  EXPECT_LE(count.off_by_one * 100u, count.samples)
      << "more samples one away than the multipliers' error allows";
}

TEST(TiffPhotometricSpec, TheReferenceFormulaAgreesWithPublishedMatrices) {
  // The transcription of sections 20 and 21 above, checked against the
  // published YCbCr-to-RGB multipliers it should reduce to: the slope of
  // each output in each input, by differences, since the formula is linear.
  struct Published {
    const char * what;
    RefBlackWhite rbw;
    double chroma_scale;  ///< Published chroma range over section 20's 127.
    double y, r_cr, g_cr, g_cb, b_cb;
  };
  const Published cases[] = {
      // JFIF 1.02 section 7 (full range): R = Y + 1.402 (Cr - 128),
      // G = Y - 0.34414 (Cb - 128) - 0.71414 (Cr - 128), B = Y + 1.772 (Cb - 128).
      {"full range, as JFIF", ref_black_white({{0, 1}, {255, 1}, {128, 1}, {255, 1}, {128, 1}, {255, 1}}),
          1.0, 1.0, 1.402, -0.71414, -0.34414, 1.772},
      // ITU-R BT.601's studio range, Y 16..235 and Cb, Cr 16..240 about 128,
      // as the conversion is usually published: R = 1.164 (Y - 16) + 1.596
      // (Cr - 128), G = 1.164 (Y - 16) - 0.813 (Cr - 128) - 0.392 (Cb - 128),
      // B = 1.164 (Y - 16) + 2.017 (Cb - 128). Those chroma multipliers
      // scale 112 codes to 127.5; section 20 states a CodingRange of 127, so
      // its slopes are 127/127.5 of the published ones, and they are compared
      // with that ratio taken out.
      {"BT.601 studio range", ref_black_white({{16, 1}, {235, 1}, {128, 1}, {240, 1}, {128, 1}, {240, 1}}),
          127.5 / 127.0, 1.164, 1.596, -0.813, -0.392, 2.017},
  };
  for (const Published & p : cases) {
    SCOPED_TRACE(p.what);
    double base[3], dy[3], dcb[3], dcr[3];
    ycbcr_real(kDefault, p.rbw, 100.0, 128.0, 128.0, base);
    ycbcr_real(kDefault, p.rbw, 101.0, 128.0, 128.0, dy);
    ycbcr_real(kDefault, p.rbw, 100.0, 129.0, 128.0, dcb);
    ycbcr_real(kDefault, p.rbw, 100.0, 128.0, 129.0, dcr);
    for (int c = 0; c < 3; c++) {
      EXPECT_NEAR(dy[c] - base[c], p.y, 0.0005) << "Y's slope in channel " << c;
    }
    EXPECT_NEAR((dcr[0] - base[0]) * p.chroma_scale, p.r_cr, 0.0005);
    EXPECT_NEAR((dcr[1] - base[1]) * p.chroma_scale, p.g_cr, 0.0005);
    EXPECT_NEAR((dcb[1] - base[1]) * p.chroma_scale, p.g_cb, 0.0005);
    EXPECT_NEAR((dcb[2] - base[2]) * p.chroma_scale, p.b_cb, 0.0005);
    EXPECT_NEAR(dcb[0] - base[0], 0.0, 1e-9) << "Cb moved red";
    EXPECT_NEAR(dcr[2] - base[2], 0.0, 1e-9) << "Cr moved blue";
    // The reference codes themselves: black and white, and no chroma.
    double black[3], white[3];
    ycbcr_real(kDefault, p.rbw, p.rbw.v[0], p.rbw.v[2], p.rbw.v[4], black);
    ycbcr_real(kDefault, p.rbw, p.rbw.v[1], p.rbw.v[2], p.rbw.v[4], white);
    for (int c = 0; c < 3; c++) {
      EXPECT_NEAR(black[c], 0.0, 1e-9);
      EXPECT_NEAR(white[c], 255.0, 1e-9);
    }
  }
}

TEST(TiffPhotometricSpec, YCbCrWhoseArithmeticLeavesSixteenBits) {
  // Values every check at load lets through and no writer produces for a
  // picture: a reference range a sliver of one code wide, which expands Y
  // past anything a 32-bit integer holds, and a LumaGreen of almost nothing,
  // whose green multipliers do the same. Every sample is still section 21's
  // formula, rounded and clamped.
  YccCount count;
  const RefBlackWhite sliver =
      ref_black_white({{0, 1}, {1, 4294967295u}, {128, 1}, {255, 1}, {128, 1}, {255, 1}});
  const RefBlackWhite full =
      ref_black_white({{0, 1}, {255, 1}, {128, 1}, {255, 1}, {128, 1}, {255, 1}});
  const Luma thin_green{0.299, 1.0 / 4294967295.0, 0.114, {299, 1000}, {1, 4294967295u}, {114, 1000}};
  {
    SCOPED_TRACE("Y's range one 4294967295th of a code");
    ycbcr_case(kDefault, sliver, 1, 1, 13, 7, 41, count);
  }
  {
    SCOPED_TRACE("LumaGreen 1/4294967295");
    ycbcr_case(thin_green, full, 2, 2, 13, 7, 43, count);
  }
  EXPECT_EQ(count.off_by_one, 0u) << "these are evaluated in double precision";
}

namespace {

/** The largest sample of @p bits bits, for every depth up to 32. */
uint32_t max_of(unsigned bits) { return bits >= 32u ? 0xFFFFFFFFu : (1u << bits) - 1u; }

/** The depth a sample of 1 to 32 bits comes back at. */
unsigned out_depth(unsigned bits) { return bits <= 16u ? out_bits(bits) : 16u; }

/**
 * A sample of 1 to 32 bits as the raster holds it. Up to sixteen bits that is
 * widen(). Above, the specification fixes the fraction, v / (2^n - 1), which
 * a sixteen-bit raster cannot hold exactly; by default the library takes the
 * nearest code, floor(v * 65535 / (2^n - 1) + 1/2), and with
 * GIMG_TIFF_NARROW_TRUNCATE the code at or below it, floor(v * 65535 /
 * (2^n - 1)), which is ImageMagick's reading. Callers also check the
 * specification's own claim against each - the nearest code within half a
 * code of the fraction, the truncated one within one - so that the choice
 * and the fraction are tested apart.
 */
uint32_t sample_out(uint32_t v, unsigned bits, bool truncate = false) {
  if (bits <= 16u) { return widen(v, bits); }
  const uint64_t max = max_of(bits);
  if (truncate) { return (uint32_t)(((uint64_t)v * 65535u) / max); }
  return (uint32_t)((2u * (uint64_t)v * 65535u + max) / (2u * max));
}

/** |code - fraction * 65535| < 1, the fraction being @p num / max_of(bits). */
bool within_one_code(uint32_t code, uint64_t num, unsigned bits) {
  // code - num * 65535 / max in (-1, 1), times max.
  const int64_t max = (int64_t)max_of(bits);
  const int64_t diff = (int64_t)code * max - (int64_t)num * 65535;
  return diff > -max && diff < max;
}

/** |code - fraction * 65535| < 1/2: the nearest code, which never ties. */
bool within_half_a_code(uint32_t code, uint64_t num, unsigned bits) {
  const int64_t max = (int64_t)max_of(bits);
  const int64_t diff = 2 * ((int64_t)code * max - (int64_t)num * 65535);
  return diff > -max && diff < max;
}

/** The two readings of a deep sample, each checked against what it claims
 * of the fraction. */
struct Narrowing {
  uint8_t option;
  bool truncate;
  const char * name;
};
const Narrowing k_narrowings[] = {
    {GIMG_TIFF_NARROW_ROUND, false, "rounded (the default)"},
    {GIMG_TIFF_NARROW_TRUNCATE, true, "truncated"},
};

bool claims_hold(uint32_t code, uint64_t num, unsigned bits, bool truncate) {
  return truncate ? within_one_code(code, num, bits)
                  : within_half_a_code(code, num, bits);
}

/** Random samples of @p bits bits, with both ends and their neighbours. */
std::vector<uint32_t> deep_samples(size_t n, unsigned bits, uint32_t seed) {
  const uint32_t max = max_of(bits);
  std::vector<uint32_t> s;
  for (size_t i = 0; i < n; i++) {
    const uint32_t r = (lcg(seed) << 8) ^ lcg(seed);
    s.push_back(i == 0 ? 0u : i == 1 ? max : i == 2 ? 1u : i == 3 ? max - 1u : r & max);
  }
  return s;
}

const char * order_name(bool be) { return be ? "MM" : "II"; }

} // namespace

TEST(TiffPhotometricSpec, GrayFromSeventeenToThirtyTwoBits) {
  for (const Narrowing & n : k_narrowings) {
  for (unsigned bits = 17; bits <= 32u; bits++) {
    for (bool be : {false, true}) {
      for (uint32_t photometric : {1u, 0u}) {
        SCOPED_TRACE(std::to_string(bits) + " bits, " + order_name(be) + ", " +
            (photometric ? "BlackIsZero" : "WhiteIsZero") + ", " + n.name);
        const uint32_t w = 13, h = 3, max = max_of(bits);
        const std::vector<uint32_t> s = deep_samples(w * h, bits, bits * 4u + photometric + (be ? 2u : 0u));
        std::vector<uint32_t> want;
        for (uint32_t v : s) {
          // WhiteIsZero is complemented in the raster's width, as below sixteen.
          const uint32_t code = photometric ? sample_out(v, bits, n.truncate)
                                            : 65535u - sample_out(v, bits, n.truncate);
          ASSERT_TRUE(claims_hold(code, photometric ? v : (uint64_t)max - v, bits, n.truncate))
              << "the expectation itself, for " << v;
          want.push_back(code);
        }
        expect_samples(decode(build(page(w, h, {bits}, photometric), {pack(s, bits, w, be)}, be),
                           n.option),
            want, w, h, 1, 16);
      }
    }
  }
  }
}

TEST(TiffPhotometricSpec, TheTwoNarrowingsDifferAndOnlyAboveSixteenBits) {
  // The control for the pair above: at every depth from 17 to 32 the two
  // readings part on some sample of the fixture, by one code and in the
  // direction each claims; at 16 bits and below the option changes nothing.
  for (unsigned bits = 1; bits <= 32u; bits++) {
    SCOPED_TRACE(std::to_string(bits) + " bits");
    const uint32_t w = 13, h = 3;
    const std::vector<uint32_t> s = deep_samples(w * h, bits, bits * 4u + 1u);
    const Bytes file = build(page(w, h, {bits}, 1), {pack(s, bits, w)});
    const Decoded r = decode(file, GIMG_TIFF_NARROW_ROUND);
    const Decoded t = decode(file, GIMG_TIFF_NARROW_TRUNCATE);
    ASSERT_TRUE(r.ok) << r.why;
    ASSERT_TRUE(t.ok) << t.why;
    ASSERT_EQ(r.v.size(), t.v.size());
    size_t differ = 0;
    for (size_t i = 0; i < r.v.size(); i++) {
      if (r.v[i] != t.v[i]) {
        differ++;
        EXPECT_EQ(r.v[i], t.v[i] + 1u) << "sample " << i;
      }
    }
    if (bits <= 16u) {
      EXPECT_EQ(differ, 0u);
    } else {
      EXPECT_GT(differ, 0u);
    }
  }
}

TEST(TiffPhotometricSpec, RgbFromSeventeenToThirtyTwoBitsChunkyAndPlanar) {
  for (unsigned bits = 17; bits <= 32u; bits++) {
    for (bool be : {false, true}) {
      for (uint32_t planar : {1u, 2u}) {
        SCOPED_TRACE(std::to_string(bits) + " bits, " + order_name(be) +
            ", PlanarConfiguration " + std::to_string(planar));
        const uint32_t w = 7, h = 4;
        const std::vector<uint32_t> s = deep_samples(w * h * 3u, bits, bits * 9u + planar + (be ? 1u : 0u));
        std::vector<Bytes> strips;
        if (planar == 1u) {
          strips.push_back(pack(s, bits, (size_t)w * 3u, be));
        } else {
          for (unsigned c = 0; c < 3u; c++) {
            std::vector<uint32_t> plane;
            for (uint32_t i = 0; i < w * h; i++) { plane.push_back(s[3u * i + c]); }
            strips.push_back(pack(plane, bits, w, be));
          }
        }
        for (const Narrowing & n : k_narrowings) {
          SCOPED_TRACE(n.name);
          std::vector<uint32_t> want;
          for (uint32_t i = 0; i < w * h; i++) {
            for (unsigned c = 0; c < 3u; c++) {
              want.push_back(sample_out(s[3u * i + c], bits, n.truncate));
              ASSERT_TRUE(claims_hold(want.back(), s[3u * i + c], bits, n.truncate));
            }
            want.push_back(65535u);
          }
          expect_samples(decode(build(page(w, h, {bits, bits, bits}, 2, planar), strips, be),
                             n.option),
              want, w, h, 4, 16);
        }
      }
    }
  }
}

TEST(TiffPhotometricSpec, RgbWithAnUnassociatedAlphaAboveSixteenBits) {
  for (unsigned bits : {17u, 24u, 31u, 32u}) {
    for (bool be : {false, true}) {
      for (uint32_t planar : {1u, 2u}) {
        SCOPED_TRACE(std::to_string(bits) + " bits, " + order_name(be) +
            ", PlanarConfiguration " + std::to_string(planar));
        const uint32_t w = 5, h = 3;
        const std::vector<uint32_t> s = deep_samples(w * h * 4u, bits, bits + planar * 3u + (be ? 7u : 0u));
        std::vector<Bytes> strips;
        if (planar == 1u) {
          strips.push_back(pack(s, bits, (size_t)w * 4u, be));
        } else {
          for (unsigned c = 0; c < 4u; c++) {
            std::vector<uint32_t> plane;
            for (uint32_t i = 0; i < w * h; i++) { plane.push_back(s[4u * i + c]); }
            strips.push_back(pack(plane, bits, w, be));
          }
        }
        std::vector<Ent> e = page(w, h, {bits, bits, bits, bits}, 2, planar);
        e.push_back(shorts(338, {2}));
        for (const Narrowing & n : k_narrowings) {
          SCOPED_TRACE(n.name);
          std::vector<uint32_t> want;
          for (uint32_t v : s) { want.push_back(sample_out(v, bits, n.truncate)); }
          expect_samples(decode(build(e, strips, be), n.option), want, w, h, 4, 16);
        }
      }
    }
  }
}

TEST(TiffPhotometricSpec, SampleFormatUndefinedIsReadAsUnsigned) {
  // Section 19: "A reader would typically treat an image with 'undefined'
  // data as if the field were not present (i.e. as unsigned integer data)."
  for (unsigned bits : {8u, 12u, 24u, 32u}) {
    SCOPED_TRACE(std::to_string(bits) + " bits");
    const uint32_t w = 6, h = 2;
    const std::vector<uint32_t> s = deep_samples(w * h, bits, bits);
    std::vector<Ent> e = page(w, h, {bits}, 1);
    e.push_back(shorts(339, {4}));
    std::vector<uint32_t> want;
    for (uint32_t v : s) { want.push_back(sample_out(v, bits)); }
    expect_samples(decode(build(e, {pack(s, bits, w)})), want, w, h, 1, out_depth(bits));
  }
}

TEST(TiffPhotometricSpec, TheDeflateFramingIsRfc1950s) {
  // Adler-32 of "Wikipedia", the value RFC 1950's checksum is usually
  // published with, and a stored stream's framing byte for byte.
  const Bytes wiki = {'W', 'i', 'k', 'i', 'p', 'e', 'd', 'i', 'a'};
  const Bytes z = zlib_stored(wiki);
  const Bytes want = {0x78, 0x01, 0x01, 0x09, 0x00, 0xF6, 0xFF, 'W', 'i', 'k', 'i', 'p', 'e',
      'd', 'i', 'a', 0x11, 0xE6, 0x03, 0x98};
  EXPECT_EQ(z, want);
  EXPECT_EQ((0x78u * 256u + 0x01u) % 31u, 0u) << "FCHECK";
}

TEST(TiffPhotometricSpec, HorizontalDifferencingAtEveryDepth) {
  // Section 14 defines the predictor for any depth - its own worked case is
  // four-bit samples - as differences along a row in each channel, modulo the
  // sample width. Compression 8 with stored blocks, so that the block passes
  // through a decompressor and the differences through the predictor.
  for (unsigned bits = 1; bits <= 32u; bits++) {
    for (bool be : {false, true}) {
      for (int layout = 0; layout < 3; layout++) {
        // 0: gray; 1: RGB, chunky (a stride of three); 2: RGB, planar.
        SCOPED_TRACE(std::to_string(bits) + " bits, " + order_name(be) + ", " +
            (layout == 0 ? "gray" : layout == 1 ? "RGB chunky" : "RGB planar"));
        const uint32_t w = 11, h = 3, spp = layout == 0 ? 1u : 3u;
        const std::vector<uint32_t> s = deep_samples(w * h * spp, bits, bits * 13u + (uint32_t)layout + (be ? 5u : 0u));
        std::vector<Bytes> strips;
        if (layout != 2) {
          strips.push_back(zlib_stored(pack(difference(s, bits, (size_t)w * spp, spp), bits, (size_t)w * spp, be)));
        } else {
          for (unsigned c = 0; c < 3u; c++) {
            std::vector<uint32_t> plane;
            for (uint32_t i = 0; i < w * h; i++) { plane.push_back(s[3u * i + c]); }
            strips.push_back(zlib_stored(pack(difference(plane, bits, w, 1), bits, w, be)));
          }
        }
        std::vector<Ent> e = page(w, h, std::vector<uint32_t>(spp, bits), layout == 0 ? 1u : 2u,
            layout == 2 ? 2u : 1u);
        e[3] = shorts(259, {8});
        e.push_back(shorts(317, {2}));
        std::vector<uint32_t> want;
        const unsigned depth = out_depth(bits);
        for (uint32_t i = 0; i < w * h; i++) {
          for (unsigned c = 0; c < spp; c++) { want.push_back(sample_out(s[spp * i + c], bits)); }
          if (spp == 3u) { want.push_back(depth == 8u ? 255u : 65535u); }
        }
        expect_samples(decode(build(e, strips, be)), want, w, h, spp == 3u ? 4u : 1u, depth);
      }
    }
  }
}

namespace {

Bytes difference8(const Bytes & b, size_t row, size_t stride) {
  Bytes d = b;
  for (size_t r = 0; r < b.size(); r += row) {
    for (size_t i = r + stride; i < std::min(r + row, b.size()); i++) {
      d[i] = (uint8_t)(b[i] - b[i - stride]);
    }
  }
  return d;
}

} // namespace

TEST(TiffPhotometricSpec, HorizontalDifferencingUnderYCbCr) {
  // Section 14 differences each sample against the one SamplesPerPixel
  // before it in a row of pixels. YCbCr at 1x1 is stored as pixels (a data
  // unit is one Y, one Cb and one Cr, section 21), so the section applies as
  // written, and every pixel must be section 21's formula of the samples
  // before they were differenced.
  const RefBlackWhite full =
      ref_black_white({{0, 1}, {255, 1}, {128, 1}, {255, 1}, {128, 1}, {255, 1}});
  YccCount count;
  for (const Luma * l : {&kDefault, &kBt709}) {
    for (const auto & size : {std::pair<uint32_t, uint32_t>{8, 8},
             std::pair<uint32_t, uint32_t>{13, 7}, std::pair<uint32_t, uint32_t>{1, 1}}) {
      SCOPED_TRACE("1x1, " + std::to_string(size.first) + "x" + std::to_string(size.second) +
          (l == &kDefault ? ", default coefficients" : ", BT.709 coefficients"));
      ycbcr_case(*l, full, 1, 1, size.first, size.second,
          size.first * 31u + size.second + (l == &kDefault ? 0u : 3u), count, 2);
      if (HasFatalFailure()) { return; }
    }
  }
  EXPECT_LE(count.off_by_one * 100u, count.samples);
  // Subsampled, a data unit is h*v luma samples and a Cb and a Cr, a unit row
  // spans v image rows, and neither section says what a sample is
  // differenced against: there is no row of pixels and no SamplesPerPixel
  // stride through a unit. Refused, by name, under every compression the
  // predictor is undone for - LZW and Deflate, the only ones it applies
  // under. The strip is the data units differenced along rows of 3 * w
  // bytes, which is what the decoder did before it refused and which
  // decodes without complaint to the wrong picture.
  const std::pair<uint32_t, uint32_t> subs[] = {{2, 1}, {2, 2}, {4, 1}, {4, 2}, {4, 4}};
  for (const auto & sub : subs) {
    for (uint32_t compression : {5u, 8u, 32946u}) {
      SCOPED_TRACE("YCbCrSubSampling " + std::to_string(sub.first) + "," +
          std::to_string(sub.second) + ", Compression " + std::to_string(compression));
      const uint32_t w = 16, h = 8;
      const size_t unit = (size_t)sub.first * sub.second + 2u;
      Bytes strip((size_t)(w / sub.first) * (h / sub.second) * unit);
      uint32_t seed = sub.first * 10u + sub.second;
      for (auto & x : strip) { x = (uint8_t)lcg(seed); }
      strip = difference8(strip, (size_t)w * 3u, 3u);
      if (compression == 8u || compression == 32946u) {
        strip = zlib_stored(strip);
      }
      // LZW's strip is left as it is: the refusal comes before a block is
      // read.
      std::vector<Ent> e = page(w, h, {8, 8, 8}, 6);
      e[3] = shorts(259, {compression});
      e.push_back(shorts(317, {2}));
      e.push_back(shorts(530, {sub.first, sub.second}));
      const Decoded d = decode(build(e, {strip}));
      EXPECT_FALSE(d.ok);
      EXPECT_EQ(d.result, GIMG_ERR_UNSUPPORTED) << d.why;
      EXPECT_EQ(d.first_error,
          "horizontal differencing on subsampled YCbCr, whose data units TIFF 6.0 "
          "does not say how to difference (sections 14 and 21)");
    }
  }
  // Under no compression and PackBits a predictor applies to nothing, so the
  // tag has no effect: it is ignored, nothing is reported, and the units are
  // read as stored -
  // the same picture as with Predictor 1 - rather than refused: there is no
  // differencing to be undefined.
  for (const auto & sub : subs) {
    for (uint32_t compression : {1u, 32773u}) {
      SCOPED_TRACE("Ignored: YCbCrSubSampling " + std::to_string(sub.first) + "," +
          std::to_string(sub.second) + ", Compression " + std::to_string(compression));
      const uint32_t w = 16, h = 8;
      Bytes strip((size_t)(w / sub.first) * (h / sub.second) * (sub.first * sub.second + 2u));
      uint32_t seed = sub.first * 10u + sub.second + 1u;
      for (auto & x : strip) { x = (uint8_t)lcg(seed); }
      if (compression == 32773u) {
        Bytes p;
        for (size_t at = 0; at < strip.size(); at += 128u) {
          const size_t n = std::min<size_t>(128u, strip.size() - at);
          p.push_back((uint8_t)(n - 1u));
          p.insert(p.end(), strip.begin() + (std::ptrdiff_t)at,
              strip.begin() + (std::ptrdiff_t)(at + n));
        }
        strip = p;
      }
      std::vector<Ent> e = page(w, h, {8, 8, 8}, 6);
      e[3] = shorts(259, {compression});
      e.push_back(shorts(530, {sub.first, sub.second}));
      const Decoded plain = decode(build(e, {strip}));
      e.push_back(shorts(317, {2}));
      const Decoded tagged = decode(build(e, {strip}));
      ASSERT_TRUE(plain.ok) << plain.why;
      EXPECT_EQ(tagged.result, GIMG_OK) << tagged.why;
      ASSERT_TRUE(tagged.ok) << tagged.why;
      EXPECT_EQ(tagged.v, plain.v);
    }
  }
  // The same subsampled units with Predictor 1 still decode: what is refused
  // is the predictor, not the subsampling or the compression.
  for (const auto & sub : subs) {
    SCOPED_TRACE("Predictor 1, YCbCrSubSampling " + std::to_string(sub.first) + "," +
        std::to_string(sub.second));
    const uint32_t w = 16, h = 8;
    Bytes strip((size_t)(w / sub.first) * (h / sub.second) * (sub.first * sub.second + 2u), 128u);
    std::vector<Ent> e = page(w, h, {8, 8, 8}, 6);
    e[3] = shorts(259, {8});
    e.push_back(shorts(530, {sub.first, sub.second}));
    const Decoded d = decode(build(e, {zlib_stored(strip)}));
    EXPECT_TRUE(d.ok) << d.why;
  }
}

TEST(TiffPhotometricSpec, WhatIsRefusedAboveSixteenBitsIsRefusedByName) {
  // Every photometric interpretation the decoder does not read at these
  // depths, each refused as unsupported and named, at every depth from 17
  // to 32; and the depths past 32 and the sample formats that are not
  // unsigned integers, at the depths those occur at.
  struct Refusal {
    const char * what;
    uint32_t photometric, spp;
    const char * says;
  };
  const Refusal refusals[] = {
      {"a palette", 3, 1, "a palette deeper than sixteen bits; not read yet"},
      {"YCbCr", 6, 3, "YCbCr at a depth other than eight bits"},
      {"separated", 5, 4, "a separated image at a depth other than 8 or 16 bits; not read yet"},
      {"CIELab", 8, 3, "Lab at a depth other than eight or sixteen bits"},
      {"ICCLab", 9, 3, "Lab at a depth other than eight or sixteen bits"},
  };
  for (unsigned bits = 17; bits <= 32u; bits++) {
    for (const Refusal & r : refusals) {
      SCOPED_TRACE(std::string(r.what) + " at " + std::to_string(bits) + " bits");
      const uint32_t w = 3, h = 2;
      const std::vector<uint32_t> s = deep_samples(w * h * r.spp, bits, bits);
      std::vector<Ent> e = page(w, h, std::vector<uint32_t>(r.spp, bits), r.photometric);
      if (r.photometric == 3u) {
        // Not 3 * 2^bits entries, which no file holds; the depth is refused
        // before the map's length is read.
        e.push_back(shorts(320, std::vector<uint32_t>(3u * 256u, 0u)));
      }
      const Decoded d = decode(build(e, {pack(s, bits, (size_t)w * r.spp)}));
      EXPECT_FALSE(d.ok);
      EXPECT_EQ(d.result, GIMG_ERR_UNSUPPORTED) << d.why;
      EXPECT_EQ(d.first_error, r.says);
    }
  }
  for (unsigned bits : {33u, 48u, 64u}) {
    SCOPED_TRACE(std::to_string(bits) + " bits");
    // The samples' bytes as if they were there; the depth is refused first.
    const Decoded d = decode(build(page(2, 1, {bits}, 1), {Bytes((size_t)bits / 4u + 1u, 0x5Au)}));
    EXPECT_EQ(d.result, GIMG_ERR_UNSUPPORTED) << d.why;
    EXPECT_EQ(d.first_error, "a bit depth above thirty-two; not read yet");
  }
  for (unsigned bits : {24u, 32u}) {
    for (uint32_t format : {2u, 3u}) {
      SCOPED_TRACE(std::to_string(bits) + " bits, SampleFormat " + std::to_string(format));
      std::vector<Ent> e = page(2, 1, {bits}, 1);
      e.push_back(shorts(339, {format}));
      const Decoded d = decode(build(e, {pack({1u, 2u}, bits, 2)}));
      EXPECT_EQ(d.result, GIMG_ERR_UNSUPPORTED) << d.why;
      EXPECT_EQ(d.first_error, "SampleFormat names something other than an unsigned integer");
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
