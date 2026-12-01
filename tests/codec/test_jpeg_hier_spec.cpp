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
 * Hierarchical JPEG (T.81 Annex J, with the syntax of B.3) on files written
 * here from the specification: a DHP segment, non-differential frames (SOF1,
 * SOF2, SOF3, SOF9, SOF10, SOF11), differential frames of every kind (SOF5,
 * SOF6, SOF7, SOF13, SOF14, SOF15), and EXP segments asking for every
 * expansion (B.3.3: horizontal, vertical, both, and none for a frame that
 * refines at the same resolution). The entropy coders are the ones the other
 * spec-derived tests calibrate (jpeg_spec_huffman.h, jpeg_spec_arith.h).
 *
 * The expected components are T.81's, computed here:
 *
 * - a non-differential DCT frame is the reconstruction of A.3.3 in double
 *   precision, level shifted and clamped to 0..2^P - 1 (A.3.1 and F.2.1.5:
 *   "After a non-differential frame decoding process computes the IDCT ...
 *   an inverse level shift shall restore the samples ... and clamping the
 *   results to the range 0 to 2^P - 1");
 * - a differential DCT frame is the same transform without the level shift,
 *   its DC coded directly (J.2.3.1), and so without the clamp, since what it
 *   gives is a difference; AC values of category 15 (Table J.2) are coded;
 * - a lossless frame is its samples, a differential one its differences
 *   coded directly with the prediction selection value 0 (J.1.3.2), and a
 *   point transform multiplies either (J.2.3.2, A.4);
 * - an EXP doubles the reference components of the frame it precedes by
 *   J.1.1.2's filter, Px = (Ra + Rb) / 2 truncated, the right column and
 *   bottom line replicated, horizontally first; a reference an odd row or
 *   column larger than the frame is trimmed to it;
 * - the differential components are added to the reference (J.2.1). At P =
 *   16 that sum is taken modulo 2^16 at once (J.1.1: "the reconstructed
 *   components ... are also calculated modulo 2^16"), so a sum that wraps is
 *   expanded as the sample it is;
 * - the completed components become samples by the same bound as A.3.1.
 *
 * T.81 does not settle every step, and where it does not the reading taken
 * is written beside the step and in documentation/formats/jpeg.md (below
 * 16 bits, a sum outside 0..2^P - 1 between frames is kept signed). T.83,
 * the compliance tests and their bitstreams, is not available here, so
 * nothing is checked against its test data.
 *
 * A DCT frame's decoded samples may each be one away from the double
 * precision reconstruction (IEEE 1180, as test_jpeg_dct12_spec.cpp says), so
 * a sequence of n DCT frames is held within n; a sequence whose DCT frames
 * are DC-only, with DC times its quantizer a multiple of eight, transforms
 * exactly in any decoder and is held exact, which is what lets the lossless
 * frame that ends it, and the A.3.1 clamp before it, be checked exactly.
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

#include "jpeg_spec_arith.h"
#include "jpeg_spec_common.h"
#include "jpeg_spec_huffman.h"

namespace {

using namespace jpeg_spec;

using Plane = std::vector<long>;

enum class Kind { Sequential, Progressive, Lossless };

/** One frame of a sequence. */
struct HFrame {
  Kind kind = Kind::Sequential;
  bool differential = false;
  bool eh = false, ev = false;  ///< EXP before it (B.3.3)
  std::vector<size_t> comps;    ///< which of the DHP's components it codes
  Frame dct;                    ///< a DCT frame: size, components, coefficients
  Lossless ll;                  ///< a lossless frame: size, samples or differences
  /** Progressive: the AC bands after the DC scan, (Ss, Se) each. */
  std::vector<std::pair<int, int>> bands;
};

struct Seq {
  int precision = 8;
  uint32_t w = 0, h = 0;
  std::vector<std::pair<int, int>> sampling;  ///< per DHP component
  bool arith = false;
  int L = 0, U = 1, kx = 5;
  std::vector<HFrame> frames;
};

uint8_t sof_of(const Seq & q, const HFrame & f) {
  const uint8_t base = f.kind == Kind::Sequential ? 0xC1 : f.kind == Kind::Progressive ? 0xC2 : 0xC3;
  return (uint8_t)(base + (f.differential ? 4 : 0) + (q.arith ? 8 : 0));
}

/** A component's size in a frame of @p w by @p h (A.1.1). */
void comp_dims(uint32_t w, uint32_t h, const std::vector<std::pair<int, int>> & s, size_t i,
    uint32_t * cw, uint32_t * ch) {
  int hmax = 1, vmax = 1;
  for (const auto & p : s) {
    hmax = std::max(hmax, p.first);
    vmax = std::max(vmax, p.second);
  }
  *cw = (w * (uint32_t)s[i].first + (uint32_t)hmax - 1u) / (uint32_t)hmax;
  *ch = (h * (uint32_t)s[i].second + (uint32_t)vmax - 1u) / (uint32_t)vmax;
}

/** What one frame decodes to, component by component (its frame order), at
 * each component's size; @p unclamped leaves out A.3.1's clamp. */
std::vector<Plane> frame_output(const Seq & q, const HFrame & f, bool unclamped,
    std::vector<std::pair<uint32_t, uint32_t>> * dims) {
  std::vector<Plane> out;
  dims->clear();
  if (f.kind == Kind::Lossless) {
    for (int k = 0; k < f.ll.comps; k++) {
      Plane p((size_t)f.ll.w * f.ll.h);
      for (size_t i = 0; i < p.size(); i++) {
        p[i] = (long)f.ll.s[i * (size_t)f.ll.comps + (size_t)k] * (1L << f.ll.pt);
      }
      out.push_back(p);
      dims->push_back({f.ll.w, f.ll.h});
    }
    return out;
  }
  std::vector<std::pair<int, int>> s;
  for (const Component & c : f.dct.comps) { s.push_back({c.h, c.v}); }
  for (size_t i = 0; i < f.dct.comps.size(); i++) {
    uint32_t pw = 0, cw = 0, ch = 0;
    const std::vector<int> r = reconstruct(f.dct, f.dct.comps[i], &pw, f.differential, !unclamped);
    comp_dims(f.dct.width, f.dct.height, s, i, &cw, &ch);
    Plane p((size_t)cw * ch);
    for (uint32_t y = 0; y < ch; y++) {
      for (uint32_t x = 0; x < cw; x++) { p[(size_t)y * cw + x] = r[(size_t)y * pw + x]; }
    }
    out.push_back(p);
    dims->push_back({cw, ch});
  }
  (void)q;
  return out;
}

/** J.1.1.2, horizontally then vertically. */
void expand(Plane & p, uint32_t & w, uint32_t & h, bool eh, bool ev) {
  if (eh) {
    Plane o((size_t)w * 2u * h);
    for (uint32_t y = 0; y < h; y++) {
      for (uint32_t x = 0; x < w; x++) {
        const long a = p[(size_t)y * w + x], b = p[(size_t)y * w + std::min(x + 1u, w - 1u)];
        o[(size_t)y * 2u * w + 2u * x] = a;
        o[(size_t)y * 2u * w + 2u * x + 1u] = (a + b) / 2;
      }
    }
    p = o;
    w *= 2u;
  }
  if (ev) {
    Plane o((size_t)w * h * 2u);
    for (uint32_t y = 0; y < h; y++) {
      for (uint32_t x = 0; x < w; x++) {
        const long a = p[(size_t)y * w + x], b = p[(size_t)std::min(y + 1u, h - 1u) * w + x];
        o[(size_t)(2u * y) * w + x] = a;
        o[(size_t)(2u * y + 1u) * w + x] = (a + b) / 2;
      }
    }
    p = o;
    h *= 2u;
  }
}

/** The reference components as T.81 builds them, frame by frame. */
struct Model {
  std::vector<Plane> ref;
  std::vector<std::pair<uint32_t, uint32_t>> dim;
  bool ok = true;

  explicit Model(size_t n) : ref(n), dim(n, {0u, 0u}) {}

  /** The reference @p f is differenced against: expanded by its EXP and
   * trimmed to its size. */
  Plane reference_for(const HFrame & f, size_t i, uint32_t cw, uint32_t ch) const {
    Plane p = ref[f.comps[i]];
    uint32_t w = dim[f.comps[i]].first, h = dim[f.comps[i]].second;
    expand(p, w, h, f.eh, f.ev);
    Plane o((size_t)cw * ch, 0);
    if (w < cw || h < ch) { return Plane(); }
    for (uint32_t y = 0; y < ch; y++) {
      for (uint32_t x = 0; x < cw; x++) { o[(size_t)y * cw + x] = p[(size_t)y * w + x]; }
    }
    return o;
  }

  void apply(const Seq & q, const HFrame & f, bool unclamped) {
    std::vector<std::pair<uint32_t, uint32_t>> d;
    const std::vector<Plane> cur = frame_output(q, f, unclamped, &d);
    for (size_t i = 0; i < f.comps.size(); i++) {
      const size_t g = f.comps[i];
      if (!f.differential) {
        ref[g] = cur[i];
        dim[g] = d[i];
        continue;
      }
      Plane r = reference_for(f, i, d[i].first, d[i].second);
      if (r.empty()) {
        ok = false;
        return;
      }
      for (size_t k = 0; k < r.size(); k++) {
        r[k] += cur[i][k];
        if (q.precision == 16) { r[k] &= 0xFFFF; }
      }
      ref[g] = r;
      dim[g] = d[i];
    }
  }
};

Model model_of(const Seq & q, bool unclamped) {
  Model m(q.sampling.size());
  for (const HFrame & f : q.frames) { m.apply(q, f, unclamped); }
  return m;
}

// ---------------------------------------------------------------------------
// Writing the file
// ---------------------------------------------------------------------------

void header_segment(Bytes & out, uint8_t marker, int precision, uint32_t w, uint32_t h,
    const std::vector<int> & ids, const std::vector<std::pair<int, int>> & s,
    const std::vector<int> & tq) {
  Bytes b = {(uint8_t)precision};
  be16(b, h);
  be16(b, w);
  b.push_back((uint8_t)ids.size());
  for (size_t i = 0; i < ids.size(); i++) {
    b.insert(b.end(), {(uint8_t)ids[i], (uint8_t)((s[i].first << 4) | s[i].second), (uint8_t)tq[i]});
  }
  segment(out, marker, b);
}

void dht(Bytes & out, int tc, int slot, const Table & t) {
  Bytes h;
  h.push_back((uint8_t)((tc << 4) | slot));
  for (int l = 0; l < 16; l++) { h.push_back((uint8_t)t.bits[l]); }
  for (int v : t.vals) { h.push_back((uint8_t)v); }
  segment(out, 0xC4, h);
}

/** One Huffman-coded unit: a symbol through a table, then its extra bits. */
struct HSym {
  int table;  ///< 0..3 DC, 4..7 AC
  int symbol;
  uint32_t bits;
  int len;
};

/** Code @p units (one vector per MCU) with tables built from them, restart
 * markers every @p restart MCUs; the DHT segments go to @p out first. */
void huffman_scan(Bytes & out, const Bytes & sos, const std::vector<std::vector<HSym>> & units,
    uint32_t restart) {
  std::map<int, std::set<int>> used;
  for (const auto & m : units) {
    for (const HSym & s : m) { used[s.table].insert(s.symbol); }
  }
  std::map<int, Table> tables;
  for (const auto & u : used) {
    tables[u.first] = table_for(u.second);
    dht(out, u.first >= 4 ? 1 : 0, u.first & 3, tables[u.first]);
  }
  segment(out, 0xDA, sos);
  BitOut bo;
  for (size_t m = 0; m < units.size(); m++) {
    if (restart && m && m % restart == 0u) {
      bo.flush();
      bo.b.push_back(0xFF);
      bo.b.push_back((uint8_t)(0xD0 + ((m / restart - 1u) % 8u)));
    }
    for (const HSym & s : units[m]) {
      const auto & c = tables[s.table].code.at(s.symbol);
      bo.put(c.second, c.first);
      bo.put(s.bits, s.len);
    }
  }
  bo.flush();
  out.insert(out.end(), bo.b.begin(), bo.b.end());
}

/** A value's category and extra bits as DC and lossless differences take
 * them (F.1.2.1, H.1.2.2: category 16, the difference 32768, has none). */
HSym dc_sym(int table, int v) {
  const int s = category(v);
  return {table, s, s == 16 ? 0u : extra(v, s), s == 16 ? 0 : s};
}

/** The AC symbols of coefficients @p ss..@p se of a block (F.1.2.2; in a
 * band of a progressive scan, G.1.2.2 with EOBRUN 1 for every block that
 * ends before the band does). */
void ac_syms(int table, const int * blk, int ss, int se, std::vector<HSym> * out) {
  int run = 0;
  for (int k = ss; k <= se; k++) {
    const int v = blk[kZigzag[k]];
    if (v == 0) {
      run++;
      continue;
    }
    while (run > 15) {
      out->push_back({table, 0xF0, 0, 0});
      run -= 16;
    }
    const int c = category(v);
    out->push_back({table, (run << 4) | c, extra(v, c), c});
    run = 0;
  }
  if (run) { out->push_back({table, 0x00, 0, 0}); }
}

void dqt(Bytes & out, const Frame & f) {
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
}

Bytes sos_of(const Frame & f, const std::vector<size_t> & scan, int ss, int se, int al,
    bool arith) {
  Bytes sos = {(uint8_t)scan.size()};
  for (size_t i = 0; i < scan.size(); i++) {
    // Huffman: a table slot per position in the scan; arithmetic: the
    // conditioning table of the component (0 for the first, 1 for the rest).
    const uint8_t t = arith ? (scan[i] == 0 ? 0 : 1) : (uint8_t)i;
    sos.insert(sos.end(), {(uint8_t)f.comps[scan[i]].id, (uint8_t)((t << 4) | t)});
  }
  sos.insert(sos.end(), {(uint8_t)ss, (uint8_t)se, (uint8_t)al});
  return sos;
}

/** The arithmetic AC decisions of a band (F.1.4.2 with Kmin = Ss, G.1.3.2). */
void code_band(Coder & c, DctStats & s, int kx, const int * blk, int ss, int se) {
  int last = ss - 1;
  for (int k = ss; k <= se; k++) {
    if (blk[kZigzag[k]]) { last = k; }
  }
  int k = ss;
  while (k <= se) {
    if (c.bit(s.ac[3u * (size_t)(k - 1)], k > last)) { break; }
    while (!c.bit(s.ac[3u * (size_t)(k - 1) + 1u], blk[kZigzag[k]] != 0)) { k++; }
    const int v = blk[kZigzag[k]];
    c.bit(s.sign, v < 0, true);
    const int sp = 3 * (k - 1) + 2;
    magnitude(c, s.ac, sp, sp, k <= kx ? 189 : 217, (v < 0 ? -v : v) - 1);
    k++;
  }
}

void write_dct_frame(Bytes & out, const Seq & q, const HFrame & hf) {
  const Frame & f = hf.dct;
  dqt(out, f);
  if (q.arith) {
    Bytes dac;
    for (int t = 0; t < 2; t++) {
      dac.insert(dac.end(), {(uint8_t)t, (uint8_t)((q.U << 4) | q.L), (uint8_t)(0x10 | t), (uint8_t)q.kx});
    }
    segment(out, 0xCC, dac);
  }
  Bytes dri;
  be16(dri, f.restart);
  segment(out, 0xDD, dri);
  if (hf.eh || hf.ev) { segment(out, 0xDF, {(uint8_t)(((hf.eh ? 1 : 0) << 4) | (hf.ev ? 1 : 0))}); }
  std::vector<int> ids, tq;
  std::vector<std::pair<int, int>> s;
  for (const Component & c : f.comps) {
    ids.push_back(c.id);
    s.push_back({c.h, c.v});
    tq.push_back(c.tq);
  }
  header_segment(out, sof_of(q, hf), f.precision, f.width, f.height, ids, s, tq);

  std::vector<size_t> all;
  for (size_t i = 0; i < f.comps.size(); i++) { all.push_back(i); }
  // J.2.3.1: a differential frame's DC is coded directly, so its prediction
  // is zero for every block; otherwise the previous block's DC (F.1.2.1).
  const bool diff = hf.differential;

  if (hf.kind == Kind::Sequential) {
    std::vector<std::vector<size_t>> scans;
    if (f.interleaved) {
      scans.push_back(all);
    } else {
      for (size_t i : all) { scans.push_back({i}); }
    }
    for (const auto & scan : scans) {
      const auto units = mcus(f, scan);
      if (!q.arith) {
        std::vector<int> pred(f.comps.size(), 0);
        std::vector<std::vector<HSym>> coded;
        for (size_t m = 0; m < units.size(); m++) {
          if (f.restart && m && m % f.restart == 0u) { std::fill(pred.begin(), pred.end(), 0); }
          std::vector<HSym> v;
          for (const Unit & u : units[m]) {
            const int slot = (int)(std::find(scan.begin(), scan.end(), u.comp) - scan.begin());
            const int * blk = &f.comps[u.comp].coef[u.block * 64u];
            v.push_back(dc_sym(slot, blk[0] - (diff ? 0 : pred[u.comp])));
            pred[u.comp] = blk[0];
            ac_syms(4 + slot, blk, 1, 63, &v);
          }
          coded.push_back(v);
        }
        huffman_scan(out, sos_of(f, scan, 0, 63, 0, false), coded, f.restart);
        continue;
      }
      segment(out, 0xDA, sos_of(f, scan, 0, 63, 0, true));
      DctStats stats[2];
      std::vector<int> ctx(f.comps.size(), 0), pred(f.comps.size(), 0);
      std::vector<Component> comps = f.comps;
      std::unique_ptr<QmEncoder> enc(new QmEncoder());
      for (size_t m = 0; m < units.size(); m++) {
        if (f.restart && m && m % f.restart == 0u) {
          const Bytes seg = enc->finish();
          out.insert(out.end(), seg.begin(), seg.end());
          out.push_back(0xFF);
          out.push_back((uint8_t)(0xD0 + ((m / f.restart - 1u) % 8u)));
          enc.reset(new QmEncoder());
          stats[0] = DctStats();
          stats[1] = DctStats();
          std::fill(ctx.begin(), ctx.end(), 0);
          std::fill(pred.begin(), pred.end(), 0);
        }
        Coder c;
        c.enc = enc.get();
        for (const Unit & u : units[m]) {
          if (diff) { pred[u.comp] = 0; }
          int * blk = &comps[u.comp].coef[u.block * 64u];
          EXPECT_TRUE(code_block(c, stats[u.comp == 0 ? 0 : 1], ctx[u.comp], q.L, q.U, q.kx, blk,
              pred[u.comp]));
        }
      }
      const Bytes seg = enc->finish();
      out.insert(out.end(), seg.begin(), seg.end());
    }
    return;
  }

  // Progressive, spectral selection only (Annex G with Ah = Al = 0): the DC
  // of every component in one scan, then each band of each component in a
  // scan of its own (G.1.1.1.1: an AC scan has one component).
  {
    const auto units = mcus(f, all);
    if (!q.arith) {
      std::vector<int> pred(f.comps.size(), 0);
      std::vector<std::vector<HSym>> coded;
      for (const auto & m : units) {
        std::vector<HSym> v;
        for (const Unit & u : m) {
          const int slot = (int)u.comp;
          const int * blk = &f.comps[u.comp].coef[u.block * 64u];
          v.push_back(dc_sym(slot, blk[0] - (diff ? 0 : pred[u.comp])));
          pred[u.comp] = blk[0];
        }
        coded.push_back(v);
      }
      huffman_scan(out, sos_of(f, all, 0, 0, 0, false), coded, 0);
    } else {
      segment(out, 0xDA, sos_of(f, all, 0, 0, 0, true));
      DctStats stats[2];
      std::vector<int> ctx(f.comps.size(), 0), pred(f.comps.size(), 0);
      QmEncoder enc;
      Coder c;
      c.enc = &enc;
      for (const auto & m : units) {
        for (const Unit & u : m) {
          if (diff) { pred[u.comp] = 0; }
          const int v = f.comps[u.comp].coef[u.block * 64u] - pred[u.comp];
          const int d = dc_value(c, stats[u.comp == 0 ? 0 : 1].dc, ctx[u.comp], 20, v);
          ctx[u.comp] = 4 * category(d, q.L, q.U);
          pred[u.comp] = f.comps[u.comp].coef[u.block * 64u];
        }
      }
      const Bytes seg = enc.finish();
      out.insert(out.end(), seg.begin(), seg.end());
    }
  }
  for (const auto & band : hf.bands) {
    for (size_t ci : all) {
      const std::vector<size_t> one = {ci};
      const auto units = mcus(f, one);
      if (!q.arith) {
        std::vector<std::vector<HSym>> coded;
        for (const auto & m : units) {
          std::vector<HSym> v;
          ac_syms(4, &f.comps[ci].coef[m[0].block * 64u], band.first, band.second, &v);
          coded.push_back(v);
        }
        huffman_scan(out, sos_of(f, one, band.first, band.second, 0, false), coded, 0);
        continue;
      }
      segment(out, 0xDA, sos_of(f, one, band.first, band.second, 0, true));
      DctStats st;
      QmEncoder enc;
      Coder c;
      c.enc = &enc;
      for (const auto & m : units) {
        code_band(c, st, q.kx, &f.comps[ci].coef[m[0].block * 64u], band.first, band.second);
      }
      const Bytes seg = enc.finish();
      out.insert(out.end(), seg.begin(), seg.end());
    }
  }
}

void write_lossless_frame(Bytes & out, const Seq & q, const HFrame & hf) {
  Lossless f = hf.ll;
  std::vector<Bytes> segs;
  std::vector<std::vector<int>> coded;
  EXPECT_TRUE(code_lossless(f, segs, true, &coded));
  if (q.arith) { segment(out, 0xCC, {0x00, (uint8_t)((f.U << 4) | f.L)}); }
  Bytes dri;
  be16(dri, f.restart);
  segment(out, 0xDD, dri);
  if (hf.eh || hf.ev) { segment(out, 0xDF, {(uint8_t)(((hf.eh ? 1 : 0) << 4) | (hf.ev ? 1 : 0))}); }
  std::vector<int> ids, tq;
  std::vector<std::pair<int, int>> s;
  for (size_t g : hf.comps) {
    ids.push_back((int)g + 1);
    s.push_back({1, 1});
    tq.push_back(0);
  }
  header_segment(out, sof_of(q, hf), f.precision, f.w, f.h, ids, s, tq);
  Bytes sos = {(uint8_t)hf.comps.size()};
  for (size_t g : hf.comps) { sos.insert(sos.end(), {(uint8_t)(g + 1), 0x00}); }
  sos.insert(sos.end(), {(uint8_t)f.predictor, 0, (uint8_t)f.pt});
  if (q.arith) {
    segment(out, 0xDA, sos);
    for (size_t k = 0; k < segs.size(); k++) {
      if (k) {
        out.push_back(0xFF);
        out.push_back((uint8_t)(0xD0 + (k - 1u) % 8u));
      }
      out.insert(out.end(), segs[k].begin(), segs[k].end());
    }
    return;
  }
  // H.1.2.2: the same differences, Huffman coded as DC differences are, one
  // MCU (a sample of each component) at a time.
  std::vector<std::vector<HSym>> units;
  const size_t nc = hf.comps.size();
  for (const auto & interval : coded) {
    for (size_t i = 0; i < interval.size(); i += nc) {
      std::vector<HSym> m;
      for (size_t k = 0; k < nc; k++) { m.push_back(dc_sym(0, interval[i + k])); }
      units.push_back(m);
    }
  }
  huffman_scan(out, sos, units, f.restart);
}

Bytes write(const Seq & q) {
  Bytes out = {0xFF, 0xD8};
  if (q.sampling.size() == 3u) {
    // Adobe, transform 0: the components are the samples (no YCbCr).
    segment(out, 0xEE, {'A', 'd', 'o', 'b', 'e', 0x00, 0x64, 0, 0, 0, 0, 0});
  }
  std::vector<int> ids, tq(q.sampling.size(), 0);
  for (size_t i = 0; i < q.sampling.size(); i++) { ids.push_back((int)i + 1); }
  header_segment(out, 0xDE, q.precision, q.w, q.h, ids, q.sampling, tq);  // DHP, B.3.2
  for (const HFrame & f : q.frames) {
    if (f.kind == Kind::Lossless) {
      write_lossless_frame(out, q, f);
    } else {
      write_dct_frame(out, q, f);
    }
  }
  out.push_back(0xFF);
  out.push_back(0xD9);
  return out;
}

// ---------------------------------------------------------------------------
// Building sequences
// ---------------------------------------------------------------------------

/** A DCT frame of the sequence's components @p comps at @p w x @p h. */
HFrame dct_frame(const Seq & q, Kind kind, bool differential, bool eh, bool ev,
    std::vector<size_t> comps, uint32_t w, uint32_t h, uint32_t seed, uint32_t restart = 0,
    bool interleaved = true) {
  HFrame f;
  f.kind = kind;
  f.differential = differential;
  f.eh = eh;
  f.ev = ev;
  f.comps = comps;
  std::vector<std::pair<int, int>> s;
  for (size_t g : comps) { s.push_back(q.sampling[g]); }
  f.dct = frame(q.precision, 0, w, h, s, interleaved, restart, seed);
  for (size_t i = 0; i < comps.size(); i++) { f.dct.comps[i].id = (int)comps[i] + 1; }
  if (kind == Kind::Progressive) { f.bands = {{1, 5}, {6, 63}}; }
  return f;
}

/** Make every block of @p f DC only, with a quantizer of 8 for DC so that any
 * decoder's inverse transform is exact (the block is the DC over 8), and DC
 * values that put some blocks outside 0..2^P - 1, where A.3.1 clamps. */
void dc_only(HFrame & f, int precision, uint32_t seed) {
  for (auto & qt : f.dct.quant) { qt[0] = 8; }
  const int top = (1 << precision) - 1, shift = 1 << (precision - 1);
  for (Component & c : f.dct.comps) {
    for (size_t b = 0; b < (size_t)c.bw * c.bh; b++) {
      std::fill(c.coef.begin() + (long)b * 64, c.coef.begin() + (long)b * 64 + 64, 0);
      // A block value from -20 to top + 20, the first two at the two ends.
      int v = (int)(lcg(seed) % (uint32_t)(top + 41)) - 20;
      if (b < 2u) { v = b == 0u ? -20 : top + 20; }
      c.coef[b * 64u] = v - shift;
    }
  }
}

/** A target picture of @p comps components, smooth with noise and jumps. */
std::vector<Plane> picture(size_t comps, uint32_t w, uint32_t h, int precision, uint32_t seed) {
  const long top = (1L << precision) - 1;
  std::vector<Plane> out(comps, Plane((size_t)w * h));
  for (size_t c = 0; c < comps; c++) {
    for (uint32_t y = 0; y < h; y++) {
      for (uint32_t x = 0; x < w; x++) {
        long v = (long)((x * 9u + y * 5u + (uint32_t)c * 31u) % 64u) * (top / 63);
        v += (long)(lcg(seed) % 9u) - 4;
        if (lcg(seed) % 23u == 0u) { v = (long)(lcg(seed) % (uint32_t)(top + 1)); }
        out[c][(size_t)y * w + x] = std::min(std::max(v, 0L), top);
      }
    }
  }
  return out;
}

/** A lossless frame coding @p target (its components in @p comps order): the
 * samples themselves, or, differential, their differences from the reference
 * T.81 has at that point, modulo 2^16 at P = 16; either way through the point
 * transform (A.4: an arithmetic shift right by Pt). */
HFrame lossless_frame(const Seq & q, bool differential, bool eh, bool ev,
    std::vector<size_t> comps, uint32_t w, uint32_t h, const std::vector<Plane> & target,
    int predictor, int pt, uint32_t restart = 0) {
  HFrame f;
  f.kind = Kind::Lossless;
  f.differential = differential;
  f.eh = eh;
  f.ev = ev;
  f.comps = comps;
  f.ll.precision = q.precision;
  f.ll.predictor = differential ? 0 : predictor;
  f.ll.pt = pt;
  f.ll.L = q.L;
  f.ll.U = q.U;
  f.ll.w = w;
  f.ll.h = h;
  f.ll.restart = restart;
  f.ll.comps = (int)comps.size();
  const Model m = model_of(q, false);
  std::vector<Plane> ref;
  for (size_t i = 0; i < comps.size(); i++) {
    ref.push_back(differential ? m.reference_for(f, i, w, h) : Plane((size_t)w * h, 0));
    EXPECT_EQ(ref.back().size(), (size_t)w * h) << "no reference of that size";
  }
  for (size_t p = 0; p < (size_t)w * h; p++) {
    for (size_t i = 0; i < comps.size(); i++) {
      long v = target[i][p] - (differential ? ref[i][p] : 0);
      if (q.precision == 16 || !differential) {
        v &= 0xFFFF;
        if (differential && v >= 32768) { v -= 65536; }
      }
      f.ll.s.push_back((int)(v >> pt));  // >> of a negative is arithmetic
    }
  }
  return f;
}

// ---------------------------------------------------------------------------
// Checking this library's decode
// ---------------------------------------------------------------------------

struct Stats {
  size_t samples = 0, off = 0, worst = 0;
};

enum class Reading { T81, Unclamped };

/** Decode @p file and compare every sample with T.81's components of @p q,
 * within @p tolerance. */
void check(const Bytes & file, const Seq & q, Reading reading, size_t tolerance, Stats * st) {
  const Model m = model_of(q, reading == Reading::Unclamped);
  ASSERT_TRUE(m.ok) << "the sequence asks for a difference of two sizes";
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  GIMG_Diagnostics ld = GIMG_DIAGNOSTICS_INIT;
  GIMG_Result lr = gimg_doc_load(s, nullptr, &ld, &doc);
  EXPECT_EQ(ld.count, 0u) << (ld.count ? ld.items[0].recommended_action : "");
  gimg_diagnostics_destroy(&ld);
  if (lr != GIMG_OK) {
    gimg_stream_destroy(s);
    FAIL() << "load: " << gimg_result_string(lr);
  }
  GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
  o.jpeg_chroma_upsampling = GIMG_JPEG_CHROMA_UPSAMPLE_SIMPLE;
  o.jpeg_hierarchical_unclamped = reading == Reading::Unclamped ? 1u : 0u;
  GIMG_Diagnostics dd = GIMG_DIAGNOSTICS_INIT;
  o.diagnostics = &dd;
  GIMG_Raster * r = nullptr;
  const GIMG_Result dr = gimg_item_decode(gimg_doc_item(doc, 0), &o, &r);
  EXPECT_EQ(dd.count, 0u) << (dd.count ? dd.items[0].recommended_action : "");
  gimg_diagnostics_destroy(&dd);
  if (dr != GIMG_OK) {
    gimg_doc_destroy(doc);
    gimg_stream_destroy(s);
    FAIL() << "decode: " << gimg_result_string(dr);
  }
  const GIMG_Pixel_Format * pf = gimg_raster_format(r);
  EXPECT_EQ(gimg_raster_width(r), q.w);
  EXPECT_EQ(gimg_raster_height(r), q.h);
  const unsigned bits = pf->bits_per_channel[0], n = pf->channel_count;
  const unsigned drop = bits - (unsigned)q.precision;
  EXPECT_EQ(n, q.sampling.size() == 1u ? 1u : 4u);
  int hmax = 1, vmax = 1;
  for (const auto & p : q.sampling) {
    hmax = std::max(hmax, p.first);
    vmax = std::max(vmax, p.second);
  }
  const long top = (1L << q.precision) - 1;
  const uint8_t * px = (const uint8_t *)gimg_raster_pixels_const(r);
  bool failed = false;
  for (uint32_t y = 0; y < q.h && !failed; y++) {
    const uint8_t * row = px + (size_t)y * gimg_raster_stride_bytes(r);
    for (uint32_t x = 0; x < q.w && !failed; x++) {
      for (size_t ci = 0; ci < q.sampling.size(); ci++) {
        uint32_t cw = 0, ch = 0;
        comp_dims(q.w, q.h, q.sampling, ci, &cw, &ch);
        ASSERT_EQ(m.dim[ci].first, cw) << "component " << ci << " never reached its DHP width";
        ASSERT_EQ(m.dim[ci].second, ch);
        const uint32_t cx = x * (uint32_t)q.sampling[ci].first / (uint32_t)hmax;
        const uint32_t cy = y * (uint32_t)q.sampling[ci].second / (uint32_t)vmax;
        // The completed component becomes a sample by A.3.1's bound; at 16
        // bits it was reduced modulo 2^16 as it was summed.
        long want = m.ref[ci][(size_t)cy * cw + cx];
        want = std::min(std::max(want, 0L), top);
        long got;
        if (bits == 8u) {
          got = row[(size_t)x * n + ci];
        } else {
          uint16_t v;
          std::memcpy(&v, row + ((size_t)x * n + ci) * 2u, 2);
          got = v >> drop;
        }
        const size_t d = (size_t)(got > want ? got - want : want - got);
        st->samples++;
        if (d) { st->off++; }
        st->worst = std::max(st->worst, d);
        if (d > tolerance) {
          ADD_FAILURE() << "component " << ci << " at " << x << "," << y << ": " << got
                        << (reading == Reading::T81 ? ", T.81 gives " : ", the unclamped reading gives ") << want;
          failed = true;
          break;
        }
      }
    }
  }
  gimg_raster_destroy(r);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
}

uint32_t half(uint32_t v) { return (v + 1u) / 2u; }

} // namespace

TEST(JpegHierSpec, DctSequencesAreT81sComponents) {
  // Each DCT frame may put a sample one away from the double precision
  // transform, so a sequence of two is held within two.
  Stats st;
  uint32_t seed = 900;
  struct Case {
    const char * what;
    int precision;
    bool arith;
    Kind kind;
    std::vector<std::pair<int, int>> sampling;
    uint32_t w, h;
    bool eh, ev;
    uint32_t restart;
  };
  const Case cases[] = {
      {"SOF1 + EXP(1,1) + SOF5, gray 37x23, restart every 2 MCUs in the differential frame", 8,
          false, Kind::Sequential, {{1, 1}}, 37, 23, true, true, 2},
      {"SOF1 + EXP(1,1) + SOF5, three components 2x2/1x1/1x1, 35x19", 8, false, Kind::Sequential,
          {{2, 2}, {1, 1}, {1, 1}}, 35, 19, true, true, 0},
      {"SOF1 + EXP(1,0) + SOF5, P = 12, gray 40x17", 12, false, Kind::Sequential, {{1, 1}}, 40, 17,
          true, false, 0},
      {"SOF9 + EXP(1,1) + SOF13, three components 4:4:4, 33x17, restart 3", 8, true,
          Kind::Sequential, {{1, 1}, {1, 1}, {1, 1}}, 33, 17, true, true, 3},
      {"SOF9 + EXP(0,1) + SOF13, P = 12, gray 24x31", 12, true, Kind::Sequential, {{1, 1}}, 24, 31,
          false, true, 0},
      {"SOF2 + EXP(1,0) + SOF6, gray 41x16, DC then bands 1-5 and 6-63", 8, false,
          Kind::Progressive, {{1, 1}}, 41, 16, true, false, 0},
      {"SOF2 + EXP(1,1) + SOF6, three components 4:4:4, 25x18", 8, false, Kind::Progressive,
          {{1, 1}, {1, 1}, {1, 1}}, 25, 18, true, true, 0},
      {"SOF10 + EXP(0,1) + SOF14, gray 16x33", 8, true, Kind::Progressive, {{1, 1}}, 16, 33, false,
          true, 0},
      {"SOF10 + EXP(1,1) + SOF14, three components 2x1/1x1/1x1, 34x20", 8, true,
          Kind::Progressive, {{2, 1}, {1, 1}, {1, 1}}, 34, 20, true, true, 0},
      {"SOF1 + SOF5 with no EXP: a frame refining at the same resolution", 8, false,
          Kind::Sequential, {{1, 1}}, 30, 14, false, false, 0},
  };
  for (const Case & c : cases) {
    SCOPED_TRACE(c.what);
    Seq q;
    q.precision = c.precision;
    q.arith = c.arith;
    q.sampling = c.sampling;
    q.w = c.w;
    q.h = c.h;
    if (c.arith) {
      q.L = 1;
      q.U = 3;
      q.kx = 9;
    }
    std::vector<size_t> all;
    for (size_t i = 0; i < c.sampling.size(); i++) { all.push_back(i); }
    const uint32_t bw = c.eh ? half(c.w) : c.w, bh = c.ev ? half(c.h) : c.h;
    q.frames.push_back(dct_frame(q, c.kind, false, false, false, all, bw, bh, seed++));
    q.frames.push_back(
        dct_frame(q, c.kind, true, c.eh, c.ev, all, c.w, c.h, seed++, c.kind == Kind::Progressive ? 0 : c.restart));
    check(write(q), q, Reading::T81, 2, &st);
  }
  std::printf("hierarchical DCT: %zu of %zu samples away from T.81's components, at most %zu\n",
      st.off, st.samples, st.worst);
}

TEST(JpegHierSpec, ADifferentialFrameCodesTableJ2sSixteenBitAcCategory) {
  // J.1.4 and Table J.2: an AC coefficient of a differential frame needs one
  // more bit than F.1.2.2 gives, category 15 (16,384 to 32,767 in magnitude).
  Seq q;
  q.precision = 8;
  q.sampling = {{1, 1}};
  q.w = 24;
  q.h = 16;
  q.frames.push_back(dct_frame(q, Kind::Sequential, false, false, false, {0}, 24, 16, 77));
  HFrame d = dct_frame(q, Kind::Sequential, true, false, false, {0}, 24, 16, 78);
  d.dct.quant[0][1] = 1;
  d.dct.quant[0][8] = 1;
  d.dct.comps[0].coef[1] = 20000;      // block 0, (0,1): category 15
  d.dct.comps[0].coef[64 + 8] = -32767; // block 1, (1,0): category 15
  q.frames.push_back(d);
  Stats st;
  check(write(q), q, Reading::T81, 2, &st);
}

TEST(JpegHierSpec, LosslessSequencesAreExact) {
  Stats st;
  {
    SCOPED_TRACE("SOF3 + EXP(1,1) + SOF7 + EXP(1,0) + SOF7 (Pt 1), gray 8-bit, 29x13");
    Seq q;
    q.precision = 8;
    q.sampling = {{1, 1}};
    q.w = 29;
    q.h = 13;
    const auto full = picture(1, 29, 13, 8, 31);
    const auto mid = picture(1, 15, 13, 8, 32);
    const auto low = picture(1, 8, 7, 8, 33);
    q.frames.push_back(lossless_frame(q, false, false, false, {0}, 8, 7, low, 4, 0, 8));
    q.frames.push_back(lossless_frame(q, true, true, true, {0}, 15, 13, mid, 0, 0, 0));
    q.frames.push_back(lossless_frame(q, true, true, false, {0}, 29, 13, full, 0, 1, 29));
    check(write(q), q, Reading::T81, 0, &st);
  }
  {
    SCOPED_TRACE("SOF11 + EXP(1,1) + SOF15, three components, L 1 U 4, restart");
    Seq q;
    q.precision = 12;
    q.arith = true;
    q.L = 1;
    q.U = 4;
    q.sampling = {{1, 1}, {1, 1}, {1, 1}};
    q.w = 21;
    q.h = 11;
    const auto full = picture(3, 21, 11, 12, 41);
    const auto low = picture(3, 11, 6, 12, 42);
    q.frames.push_back(lossless_frame(q, false, false, false, {0, 1, 2}, 11, 6, low, 6, 0, 0));
    q.frames.push_back(lossless_frame(q, true, true, true, {0, 1, 2}, 21, 11, full, 0, 0, 21));
    check(write(q), q, Reading::T81, 0, &st);
  }
  {
    SCOPED_TRACE("SOF11 + EXP(1,1) + SOF15 + SOF15 of the second component alone");
    Seq q;
    q.precision = 8;
    q.arith = true;
    q.sampling = {{1, 1}, {1, 1}, {1, 1}};
    q.w = 18;
    q.h = 10;
    const auto full = picture(3, 18, 10, 8, 51);
    const auto low = picture(3, 9, 5, 8, 52);
    const auto again = picture(1, 18, 10, 8, 53);
    q.frames.push_back(lossless_frame(q, false, false, false, {0, 1, 2}, 9, 5, low, 1, 0, 0));
    q.frames.push_back(lossless_frame(q, true, true, true, {0, 1, 2}, 18, 10, full, 0, 2, 0));
    q.frames.push_back(lossless_frame(q, true, false, false, {1}, 18, 10, again, 0, 0, 0));
    check(write(q), q, Reading::T81, 0, &st);
  }
  std::printf("hierarchical lossless: %zu samples, %zu off\n", st.samples, st.off);
}

TEST(JpegHierSpec, SixteenBitSumsWrapBeforeTheyAreExpanded) {
  // J.1.1: at P = 16 "the reconstructed components ... are also calculated
  // modulo 2^16". A base near the top of the range and a target whose
  // samples alternate between the bottom and the top give differences whose
  // sums pass 65535 at every other sample; the next EXP averages the samples
  // those sums are, not the sums. (Where both neighbours wrap, the mean of
  // the sums and of the samples agree modulo 2^16, so it is the alternation
  // that tells the two apart.)
  Seq q;
  q.precision = 16;
  q.arith = true;
  q.sampling = {{1, 1}};
  q.w = 20;
  q.h = 12;
  std::vector<Plane> low = {Plane(5u * 3u)}, mid = {Plane(10u * 6u)};
  for (size_t i = 0; i < low[0].size(); i++) { low[0][i] = 65000 + (long)(i * 37u % 530u); }
  for (size_t i = 0; i < mid[0].size(); i++) {
    mid[0][i] = (i + i / 10u) % 2u ? 65300 + (long)(i % 200u) : (long)(i * 13u % 300u);
  }
  const auto full = picture(1, 20, 12, 16, 61);
  q.frames.push_back(lossless_frame(q, false, false, false, {0}, 5, 3, low, 1, 0));
  q.frames.push_back(lossless_frame(q, true, true, true, {0}, 10, 6, mid, 0, 0));
  q.frames.push_back(lossless_frame(q, true, true, true, {0}, 20, 12, full, 0, 0));
  Stats st;
  check(write(q), q, Reading::T81, 0, &st);
  // The control: the same frames, with the middle sums not reduced, would
  // have given another picture, so this sequence does tell the two apart.
  Seq wide = q;
  wide.precision = 17;  // the model reduces at 16 only
  const Model unreduced = model_of(wide, false);
  const Model reduced = model_of(q, false);
  EXPECT_NE(unreduced.ref[0], reduced.ref[0]);
}

TEST(JpegHierSpec, ANonDifferentialDctFrameIsClampedBeforeItIsAReference) {
  // A.3.1 and F.2.1.5 clamp what a non-differential DCT frame reconstructs,
  // and J says such a frame is decoded by Annex F or G. A base whose blocks
  // lie past 0..255, then a lossless frame that ends the sequence (J allows
  // one after DCT frames), differenced against the clamped base: exact under
  // T.81, and another picture under the reading that keeps the base
  // unclamped, which the option offers.
  Stats st;
  for (bool arith : {false, true}) {
    SCOPED_TRACE(arith ? "SOF9 + EXP(1,1) + SOF15" : "SOF1 + EXP(1,1) + SOF7");
    Seq q;
    q.precision = 8;
    q.arith = arith;
    q.sampling = {{1, 1}, {1, 1}, {1, 1}};
    q.w = 31;
    q.h = 19;
    HFrame base = dct_frame(q, Kind::Sequential, false, false, false, {0, 1, 2}, 16, 10, 300);
    dc_only(base, 8, 301);
    q.frames.push_back(base);
    const auto full = picture(3, 31, 19, 8, 302);
    q.frames.push_back(lossless_frame(q, true, true, true, {0, 1, 2}, 31, 19, full, 0, 0, 0));
    const Bytes file = write(q);
    check(file, q, Reading::T81, 0, &st);
    // Under T.81 the sequence gives back the target exactly.
    const Model m = model_of(q, false);
    EXPECT_EQ(m.ref[0], full[0]);
    // The other reading gives another picture from the same file, and the
    // option reproduces it exactly.
    const Model u = model_of(q, true);
    EXPECT_NE(u.ref[0], m.ref[0]) << "the base never left the range: no control";
    check(file, q, Reading::Unclamped, 0, &st);
  }
}

namespace {

/** A little-endian, one-strip TIFF of 8-bit gray whose strip is @p jpeg. */
Bytes tiff_of_jpeg(const Bytes & jpeg, uint32_t w, uint32_t h) {
  const size_t entries = 9;
  const uint32_t strip_at = 8u + 2u + 12u * entries + 4u;
  Bytes t = {'I', 'I', 42, 0, 8, 0, 0, 0};
  auto le = [&t](uint32_t v, int n) {
    for (int k = 0; k < n; k++) { t.push_back((uint8_t)(v >> (8 * k))); }
  };
  auto tag = [&](uint16_t id, uint16_t type, uint32_t value) {
    le(id, 2); le(type, 2); le(1, 4); le(value, 4);
  };
  le(entries, 2);
  tag(256, 4, w);
  tag(257, 4, h);
  tag(258, 3, 8);
  tag(259, 3, 7);
  tag(262, 3, 1);
  tag(273, 4, strip_at);
  tag(277, 3, 1);
  tag(278, 4, h);
  tag(279, 4, (uint32_t)jpeg.size());
  le(0, 4);
  t.insert(t.end(), jpeg.begin(), jpeg.end());
  return t;
}

/** The first channel of item 0 of @p file under @p unclamped. */
std::vector<uint8_t> first_channel(const Bytes & file, uint8_t unclamped) {
  std::vector<uint8_t> out;
  GIMG_Stream * s = nullptr;
  GIMG_Doc * doc = nullptr;
  GIMG_Raster * r = nullptr;
  GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
  o.jpeg_hierarchical_unclamped = unclamped;
  if (gimg_stream_create_memory(file.data(), file.size(), &s) == GIMG_OK &&
      gimg_doc_load(s, nullptr, nullptr, &doc) == GIMG_OK &&
      gimg_item_decode(gimg_doc_item(doc, 0), &o, &r) == GIMG_OK) {
    const size_t n = gimg_raster_format(r)->channel_count;
    const uint8_t * px = (const uint8_t *)gimg_raster_pixels_const(r);
    for (uint32_t y = 0; y < gimg_raster_height(r); y++) {
      for (uint32_t x = 0; x < gimg_raster_width(r); x++) {
        out.push_back(px[y * gimg_raster_stride_bytes(r) + x * n]);
      }
    }
  }
  gimg_raster_destroy(r);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
  return out;
}

} // namespace

TEST(JpegHierSpec, ATiffStripsDecodeTakesTheUnclampedOption) {
  // The option reaches the JPEG inside a TIFF as it reaches one on its own.
  // Until 2026-12-01 a strip was always decoded with the default.
  Seq q;
  q.precision = 8;
  q.sampling = {{1, 1}};
  q.w = 31;
  q.h = 19;
  HFrame base = dct_frame(q, Kind::Sequential, false, false, false, {0}, 16, 10, 300);
  dc_only(base, 8, 301);
  q.frames.push_back(base);
  const auto full = picture(1, 31, 19, 8, 302);
  q.frames.push_back(lossless_frame(q, true, true, true, {0}, 31, 19, full, 0, 0, 0));
  const Bytes jpeg = write(q);
  const std::vector<uint8_t> clamped = first_channel(jpeg, 0);
  const std::vector<uint8_t> unclamped = first_channel(jpeg, 1);
  ASSERT_EQ(clamped.size(), 31u * 19u);
  ASSERT_NE(clamped, unclamped) << "the base never left the range: no control";
  const Bytes tiff = tiff_of_jpeg(jpeg, 31, 19);
  EXPECT_EQ(first_channel(tiff, 0), clamped);
  EXPECT_EQ(first_channel(tiff, 1), unclamped);
}

TEST(JpegHierSpec, TheContextRuleOfH1232ConditionsMagnitudesOnALargeDifferenceAbove) {
  // H.1.2.3.2: X1_Context(Db) is 100 when the difference above is zero or
  // small, and 129 when it is large, positive or negative. With L
  // = 0 and U = 1 a difference of magnitude 2 above is small and 3 large; a
  // picture whose rows alternate the two, coded by the models of
  // jpeg_spec_arith.h, decodes exactly only if the decoder picks the same
  // bins. (test_jpeg_arith_spec.cpp's fixtures reach this too; this one is
  // written to need it.)
  Seq q;
  q.precision = 8;
  q.arith = true;
  q.sampling = {{1, 1}};
  q.w = 24;
  q.h = 12;
  std::vector<Plane> pic = {Plane(24u * 12u)};
  for (uint32_t y = 0; y < 12; y++) {
    for (uint32_t x = 0; x < 24; x++) {
      pic[0][(size_t)y * 24 + x] = 100 + (long)((x * (y % 2 ? 2u : 3u) + y * 7u) % 60u);
    }
  }
  q.frames.push_back(lossless_frame(q, false, false, false, {0}, 24, 12, pic, 1, 0));
  Stats st;
  check(write(q), q, Reading::T81, 0, &st);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
