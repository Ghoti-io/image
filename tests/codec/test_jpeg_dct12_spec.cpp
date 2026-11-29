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
 * Twelve-bit DCT JPEG (T.81 extended sequential, SOF1 at P = 12), which no
 * second reference decodes, on files written here by a Huffman encoder built
 * from T.81 itself, with eight-bit SOF0 and SOF1 frames through the same
 * encoder as the control that the twelve-bit result is not an artefact of
 * the encoder.
 *
 * The test chooses the quantized coefficients, so the file holds exactly what
 * the test says and the expected samples are T.81's reconstruction of them,
 * computed here in double precision: dequantization (F.2.1.4: the coefficient
 * times its quantization value), the inverse DCT as A.3.3 defines it,
 *
 *   s(y,x) = 1/4 sum_u sum_v C(u) C(v) S(v,u) cos((2x+1)u pi/16) cos((2y+1)v pi/16),
 *   C(0) = 1/sqrt(2), C(w) = 1 otherwise,
 *
 * the level shift by 2^(P-1) and the clamp to 0..2^P - 1 (A.3.1), rounded to
 * nearest. T.81 leaves the integer approximation of the inverse DCT to the
 * decoder, so a decoded sample may be one away from that; IEEE Std 1180-1990,
 * the published accuracy for an 8x8 inverse DCT, allows a mean square error
 * of 0.06 at any position, which with a peak error of one is the share of
 * outputs off by one: so no more than 6% of a file's samples may be, and none
 * by more. Both counts are printed, and they are what the second-reference
 * sweep's ceiling assumes of a decoder.
 *
 * Covered: gray and three-component frames (an Adobe APP14 with transform 0,
 * so the components are the samples and no color conversion applies),
 * interleaved MCUs at 4:4:4 and with the first component sampled 2x2 and
 * 2x1 (A.2.3), and one component per scan (non-interleaved, A.2.2), sizes
 * that are not whole blocks (the decoder must crop the padding, A.2.4),
 * restart intervals (B.2.4.4, F.1.2.3, with the DC predictions reset), the
 * full range of 12-bit DC differences and AC values (categories up to 15
 * and 14, F.1.2.1, F.1.2.2) and quantization tables of 16-bit entries
 * (B.2.4.1, Pq = 1). The Huffman tables are built per file from the symbols
 * it uses (Annex C), and the code builder is calibrated against T.81 Table
 * K.3, whose codes the specification prints.
 */

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "jpeg_spec_common.h"

namespace {

using namespace jpeg_spec;

/** Annex C: the codes of a table given BITS (codes of each length) and
 * HUFFVAL, as (length, code) per value. */
std::map<int, std::pair<int, uint32_t>> codes_of(const int bits[16],
    const std::vector<int> & vals) {
  std::map<int, std::pair<int, uint32_t>> out;
  uint32_t code = 0;
  size_t k = 0;
  for (int len = 1; len <= 16; len++) {
    for (int i = 0; i < bits[len - 1]; i++) {
      out[vals[k++]] = {len, code++};
    }
    code <<= 1;
  }
  return out;
}

/** A table for exactly the symbols @p used: every one at the same length,
 * the shortest that leaves the all-ones code unused (C.2's rule). */
struct Table {
  int bits[16] = {};
  std::vector<int> vals;
  std::map<int, std::pair<int, uint32_t>> code;
};

Table table_for(const std::set<int> & used) {
  Table t;
  t.vals.assign(used.begin(), used.end());
  int len = 1;
  while ((1u << len) <= t.vals.size()) { len++; }
  t.bits[len - 1] = (int)t.vals.size();
  t.code = codes_of(t.bits, t.vals);
  return t;
}

/** Bits out, most significant first, 0xFF followed by a stuffed 0x00 (F.1.2.3). */
struct BitOut {
  Bytes b;
  uint32_t acc = 0;
  int n = 0;
  void put(uint32_t v, int len) {
    for (int i = len - 1; i >= 0; i--) {
      acc = (acc << 1) | ((v >> i) & 1u);
      if (++n == 8) {
        b.push_back((uint8_t)acc);
        if ((uint8_t)acc == 0xFF) { b.push_back(0x00); }
        acc = 0;
        n = 0;
      }
    }
  }
  void flush() {  // pad with one bits to the byte
    while (n) { put(1, 1); }
  }
};

/** SSSS of a value (F.1.2.1): the bits its magnitude needs. */
int category(int v) {
  int m = v < 0 ? -v : v, s = 0;
  while (m) { s++; m >>= 1; }
  return s;
}

/** The low bits that follow a category: v, or v - 1 for a negative v. */
uint32_t extra(int v, int s) {
  return (uint32_t)(v >= 0 ? v : v + (1 << s) - 1) & ((1u << s) - 1u);
}

/** One block's Huffman symbols, as (dc or ac, symbol, extra, extra length). */
struct Sym {
  bool ac;
  int symbol;
  uint32_t bits;
  int len;
};

void block_symbols(const int * blk, int pred, std::vector<Sym> * out) {
  const int diff = blk[0] - pred;
  const int s = category(diff);
  out->push_back({false, s, extra(diff, s), s});
  int run = 0;
  for (int k = 1; k < 64; k++) {
    const int v = blk[kZigzag[k]];
    if (v == 0) {
      run++;
      continue;
    }
    while (run > 15) {
      out->push_back({true, 0xF0, 0, 0});
      run -= 16;
    }
    const int c = category(v);
    out->push_back({true, (run << 4) | c, extra(v, c), c});
    run = 0;
  }
  if (run) { out->push_back({true, 0x00, 0, 0}); }
}

/** The Huffman table slot of component @p ci in @p scan: its position in
 * the scan, except that a baseline frame (SOF0) has two slots (B.2.4.2,
 * Table B.5's note), so components after the first share slot 1. */
int slot_of(const Frame & f, const std::vector<size_t> & scan, size_t ci) {
  const size_t pos = (size_t)(std::find(scan.begin(), scan.end(), ci) - scan.begin());
  return f.sof == 0xC0 ? (int)std::min<size_t>(pos, 1u) : (int)pos;
}

Bytes encode(const Frame & f) {
  Bytes out = {0xFF, 0xD8};
  if (f.adobe_rgb) {
    Bytes a = {'A', 'd', 'o', 'b', 'e', 0x00, 0x64, 0, 0, 0, 0, 0};
    segment(out, 0xEE, a);
  }
  for (size_t t = 0; t < f.quant.size(); t++) {
    Bytes q;
    const bool wide = f.precision > 8;
    q.push_back((uint8_t)(((wide ? 1 : 0) << 4) | (int)t));
    for (int k = 0; k < 64; k++) {
      const int v = f.quant[t][kZigzag[k]];
      if (wide) { be16(q, (uint32_t)v); } else { q.push_back((uint8_t)v); }
    }
    segment(out, 0xDB, q);
  }
  Bytes sof;
  sof.push_back((uint8_t)f.precision);
  be16(sof, f.height);
  be16(sof, f.width);
  sof.push_back((uint8_t)f.comps.size());
  for (const Component & c : f.comps) {
    sof.insert(sof.end(), {(uint8_t)c.id, (uint8_t)((c.h << 4) | c.v), (uint8_t)c.tq});
  }
  segment(out, f.sof, sof);
  if (f.restart) {
    Bytes dri;
    be16(dri, f.restart);
    segment(out, 0xDD, dri);
  }
  std::vector<std::vector<size_t>> scans;
  if (f.interleaved) {
    std::vector<size_t> all;
    for (size_t i = 0; i < f.comps.size(); i++) { all.push_back(i); }
    scans.push_back(all);
  } else {
    for (size_t i = 0; i < f.comps.size(); i++) { scans.push_back({i}); }
  }
  for (const auto & scan : scans) {
    // The symbols first, to build the tables from what they use.
    const auto units = mcus(f, scan);
    std::vector<int> pred(f.comps.size(), 0);
    std::vector<std::vector<Sym>> per_mcu;
    for (size_t m = 0; m < units.size(); m++) {
      if (f.restart && m && m % f.restart == 0u) {
        std::fill(pred.begin(), pred.end(), 0);  // F.1.2.1.2... reset at RSTm
      }
      std::vector<Sym> s;
      for (const Unit & u : units[m]) {
        const int * blk = &f.comps[u.comp].coef[u.block * 64u];
        std::vector<Sym> b;
        block_symbols(blk, pred[u.comp], &b);
        pred[u.comp] = blk[0];
        for (Sym & x : b) { x.symbol |= slot_of(f, scan, u.comp) << 16; }
        s.insert(s.end(), b.begin(), b.end());
      }
      per_mcu.push_back(s);
    }
    // One DC and one AC table per table slot the scan uses, built from the
    // symbols coded through it.
    std::map<int, Table> dc, ac;
    std::set<int> slots;
    for (size_t ci : scan) { slots.insert(slot_of(f, scan, ci)); }
    for (int slot : slots) {
      std::set<int> du, au;
      for (const auto & m : per_mcu) {
        for (const Sym & x : m) {
          if ((x.symbol >> 16) != slot) { continue; }
          (x.ac ? au : du).insert(x.symbol & 0xFFFF);
        }
      }
      if (au.empty()) { au.insert(0); }
      dc[slot] = table_for(du);
      ac[slot] = table_for(au);
      for (int tc = 0; tc < 2; tc++) {
        const Table & t = tc ? ac[slot] : dc[slot];
        Bytes h;
        h.push_back((uint8_t)((tc << 4) | slot));
        for (int l = 0; l < 16; l++) { h.push_back((uint8_t)t.bits[l]); }
        for (int v : t.vals) { h.push_back((uint8_t)v); }
        segment(out, 0xC4, h);
      }
    }
    Bytes sos;
    sos.push_back((uint8_t)scan.size());
    for (size_t ci : scan) {
      const int slot = slot_of(f, scan, ci);
      sos.push_back((uint8_t)f.comps[ci].id);
      sos.push_back((uint8_t)((slot << 4) | slot));
    }
    sos.insert(sos.end(), {0, 63, 0});
    segment(out, 0xDA, sos);
    BitOut bo;
    for (size_t m = 0; m < per_mcu.size(); m++) {
      if (f.restart && m && m % f.restart == 0u) {
        bo.flush();
        bo.b.push_back(0xFF);
        bo.b.push_back((uint8_t)(0xD0 + ((m / f.restart - 1u) % 8u)));
      }
      for (const Sym & x : per_mcu[m]) {
        const Table & t = x.ac ? ac[x.symbol >> 16] : dc[x.symbol >> 16];
        const auto & c = t.code.at(x.symbol & 0xFFFF);
        bo.put(c.second, c.first);
        bo.put(x.bits, x.len);
      }
    }
    bo.flush();
    out.insert(out.end(), bo.b.begin(), bo.b.end());
  }
  out.push_back(0xFF);
  out.push_back(0xD9);
  return out;
}

/** Write @p f with the Huffman encoder above and check its decode. */
void check_encoded(const Frame & f, Result * r) { check(encode(f), f, r); }

} // namespace

TEST(JpegDctSpecCalibration, TheCodeBuilderGivesTableK3sCodes) {
  // T.81 Table K.3, the luminance DC table: BITS 0 1 5 1 1 1 1 1 1 0..., and
  // the codes the specification prints for categories 0 to 11.
  const int bits[16] = {0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
  const std::vector<int> vals = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
  const char * printed[12] = {"00", "010", "011", "100", "101", "110", "1110",
      "11110", "111110", "1111110", "11111110", "111111110"};
  const auto c = codes_of(bits, vals);
  for (int v = 0; v < 12; v++) {
    std::string s;
    for (int i = c.at(v).first - 1; i >= 0; i--) { s += ((c.at(v).second >> i) & 1u) ? '1' : '0'; }
    EXPECT_EQ(s, printed[v]) << "category " << v;
  }
}

TEST(JpegDctSpec, TwelveBitSequentialIsT81sReconstruction) {
  Result r;
  struct Case {
    const char * what;
    uint32_t w, h;
    std::vector<std::pair<int, int>> sampling;
    bool interleaved;
    uint32_t restart;
  };
  const Case cases[] = {
      {"gray 64x48", 64, 48, {{1, 1}}, true, 0},
      {"gray 37x21, not whole blocks", 37, 21, {{1, 1}}, true, 0},
      {"gray 40x40, restart every 3 blocks", 40, 40, {{1, 1}}, true, 3},
      {"RGB 4:4:4 24x16", 24, 16, {{1, 1}, {1, 1}, {1, 1}}, true, 0},
      {"RGB, first component 2x2, 35x19", 35, 19, {{2, 2}, {1, 1}, {1, 1}}, true, 0},
      {"RGB, first component 2x1, restart every 2 MCUs", 33, 17, {{2, 1}, {1, 1}, {1, 1}}, true, 2},
      {"RGB, one component a scan, 2x2, 29x23", 29, 23, {{2, 2}, {1, 1}, {1, 1}}, false, 0},
  };
  uint32_t seed = 1;
  for (const Case & c : cases) {
    SCOPED_TRACE(std::string("P = 12, ") + c.what);
    check_encoded(frame(12, 0xC1, c.w, c.h, c.sampling, c.interleaved, c.restart, seed++), &r);
  }
  std::printf("12-bit: %zu of %zu samples one away from T.81's reconstruction, "
      "none further (ceiling 6%%)\n", r.off, r.samples);
  EXPECT_LE(r.worst, 1u);
  EXPECT_LE(r.off * 100u, r.samples * 6u) << "more samples off by one than IEEE 1180 allows";
}

TEST(JpegDctSpec, EightBitThroughTheSameEncoderIsTheControl) {
  // The same encoder at P = 8, as baseline (SOF0) and extended (SOF1): what
  // passes here and fails at twelve bits is the twelve-bit path.
  Result r;
  uint32_t seed = 100;
  for (uint8_t sof : {(uint8_t)0xC0, (uint8_t)0xC1}) {
    SCOPED_TRACE(sof == 0xC0 ? "SOF0" : "SOF1");
    check_encoded(frame(8, sof, 64, 48, {{1, 1}}, true, 0, seed++), &r);
    check_encoded(frame(8, sof, 35, 19, {{2, 2}, {1, 1}, {1, 1}}, true, 0, seed++), &r);
    check_encoded(frame(8, sof, 29, 23, {{2, 1}, {1, 1}, {1, 1}}, false, 0, seed++), &r);
  }
  std::printf("8-bit: %zu of %zu samples one away from T.81's reconstruction\n",
      r.off, r.samples);
  EXPECT_LE(r.off * 100u, r.samples * 6u);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
