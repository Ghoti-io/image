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
 * A scan that reads a Huffman table no DHT installed before it.
 *
 * T.81 B.2.3 has each table a scan reads "installed in this destination ...
 * by the time the decoder is ready to decode the current scan", and 4.8 says
 * "No default values for Huffman tables are specified". Motion-JPEG frames
 * are written with no DHT at all and read with T.81 Annex K's tables by class
 * and number - DC 0 Table K.3, DC 1 Table K.4, AC 0 Table K.5, AC 1 Table
 * K.6 - and djpeg reads a sequential frame so. This library does the same in
 * every DCT walk (one interleaved scan, a sequential frame of several scans,
 * twelve bits, a hierarchical frame, and a progressive frame, where djpeg
 * refuses: a refusal is not a reading), reports each such table as damage
 * and refuses it under strict. A lossless frame takes them too, as
 * libavcodec reads one (djpeg refuses it).
 *
 * A table 0 or 1 defined only after the scan that reads it is not used: the
 * scan takes Annex K's, as djpeg reads a sequential one and libavcodec any
 * (none of the decoders compared with uses the later definition). Numbers 2
 * and 3 have no convention, and none of them reads one: refused where never
 * defined, read with the later definition where the scan's frame has one.
 *
 * Every fixture is built here byte by byte - frame, scans and entropy-coded
 * data, coded with the tables T.81 Annex K lists (transcribed below from the
 * W3C copy, checked byte for byte) - so each table that matters to a scan
 * codes different bits, and reading it with the wrong one gives other
 * pixels. djpeg (libjpeg-turbo 3.0.4's djpeg-static) reads them as a black
 * box.
 */

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <sstream>
#include <string>
#include <vector>

#include "../../src/codec/jpeg/jpeg_huffman_tables_internal.h"
#include "../../src/codec/jpeg/jpeg_internal.h"
#include "../oracle_gate.h"

namespace {

using Bytes = std::vector<uint8_t>;

// ---------------------------------------------------------------------------
// T.81 Annex K, K.3.3.1 and K.3.3.2 (W3C copy of T.81, 09/92), each as a DHT
// segment carries it: Tc/Th as the motion-JPEG convention numbers it, the 16
// counts of codes of each length, the values. Typed from the standard, not
// from the library.
// ---------------------------------------------------------------------------

const Bytes kK3 = {0x00, // Table K.3, luminance DC
    0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B};
const Bytes kK4 = {0x01, // Table K.4, chrominance DC
    0x00, 0x03, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00,
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B};
const Bytes kK5 = {0x10, // Table K.5, luminance AC
    0x00, 0x02, 0x01, 0x03, 0x03, 0x02, 0x04, 0x03, 0x05, 0x05, 0x04, 0x04,
    0x00, 0x00, 0x01, 0x7D,
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06,
    0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xA1, 0x08,
    0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0, 0x24, 0x33, 0x62, 0x72,
    0x82, 0x09, 0x0A, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28,
    0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45,
    0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
    0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75,
    0x76, 0x77, 0x78, 0x79, 0x7A, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
    0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3,
    0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6,
    0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9,
    0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2,
    0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1, 0xF2, 0xF3, 0xF4,
    0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA};
const Bytes kK6 = {0x11, // Table K.6, chrominance AC
    0x00, 0x02, 0x01, 0x02, 0x04, 0x04, 0x03, 0x04, 0x07, 0x05, 0x04, 0x04,
    0x00, 0x01, 0x02, 0x77,
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41,
    0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91,
    0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0, 0x15, 0x62, 0x72, 0xD1,
    0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26,
    0x27, 0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44,
    0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58,
    0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74,
    0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
    0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A,
    0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4,
    0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7,
    0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA,
    0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4,
    0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA};

/** Table K.5 with symbols 0x21 and 0x51 (a run of 2 or of 5, then one extra
 * bit either way) exchanged: the same codes, other coefficients. */
Bytes k5_exchanged() {
  Bytes t = kK5;
  const auto a = std::find(t.begin() + 17, t.end(), 0x21);
  const auto b = std::find(t.begin() + 17, t.end(), 0x51);
  std::iter_swap(a, b);
  return t;
}
const Bytes kK5x = k5_exchanged();

/** Annex K's table for class @p c, number @p n by the convention (K.3, K.4,
 * K.5, K.6 for DC 0, DC 1, AC 0, AC 1). */
const Bytes & annex_k(unsigned c, unsigned n) {
  static const Bytes * const t[2][2] = {{&kK3, &kK4}, {&kK5, &kK6}};
  return *t[c][n];
}

// ---------------------------------------------------------------------------
// A Huffman encoder (T.81 Annex C's code assignment) and a bit writer
// ---------------------------------------------------------------------------

struct Huff {
  uint16_t code[256] = {};
  uint8_t size[256] = {};
};

/** The codes of the table @p t (Tc/Th, counts, values), as C.2 assigns them. */
Huff huff_of(const Bytes & t) {
  Huff h;
  size_t k = 17;
  uint32_t code = 0;
  for (unsigned len = 1; len <= 16; len++) {
    for (unsigned i = 0; i < t[len]; i++) {
      const uint8_t sym = t[k++];
      h.code[sym] = (uint16_t)code;
      h.size[sym] = (uint8_t)len;
      code++;
    }
    code <<= 1;
  }
  return h;
}

struct BitWriter {
  Bytes out;
  uint32_t acc = 0;
  int n = 0;
  void put(uint32_t v, int len) {
    for (int i = len - 1; i >= 0; i--) {
      acc = (acc << 1) | ((v >> i) & 1u);
      if (++n == 8) {
        out.push_back((uint8_t)acc);
        if (acc == 0xFFu) {
          out.push_back(0x00); // B.1.1.5
        }
        acc = 0;
        n = 0;
      }
    }
  }
  void sym(const Huff & h, unsigned s) {
    EXPECT_NE(h.size[s], 0u) << "symbol " << s << " not in the table";
    put(h.code[s], h.size[s]);
  }
  Bytes done() {
    while (n != 0) {
      put(1, 1); // F.1.2.3: padded with 1-bits
    }
    return out;
  }
};

unsigned category(int v) {
  unsigned c = 0;
  for (unsigned a = (unsigned)(v < 0 ? -v : v); a; a >>= 1) {
    c++;
  }
  return c;
}

/** A value's category and its extra bits (F.1.2.1). */
void put_value(BitWriter & w, const Huff & h, unsigned run, int v) {
  const unsigned c = category(v);
  w.sym(h, (run << 4) | c);
  if (c) {
    w.put((uint32_t)(v > 0 ? v : v + (1 << c) - 1), (int)c);
  }
}

void put_dc(BitWriter & w, const Huff & h, int diff) {
  const unsigned c = category(diff);
  w.sym(h, c);
  if (c) {
    w.put((uint32_t)(diff > 0 ? diff : diff + (1 << c) - 1), (int)c);
  }
}

/** Coefficients @p ss..@p se of @p zz, run-length coded (F.1.2.2; with an
 * EOB, which in a progressive first AC scan is EOB0, a run of one block). */
void put_ac(BitWriter & w, const Huff & h, const int * zz, int ss, int se) {
  unsigned run = 0;
  for (int k = ss; k <= se; k++) {
    if (zz[k] == 0) {
      run++;
      continue;
    }
    while (run > 15) {
      w.sym(h, 0xF0); // ZRL
      run -= 16;
    }
    put_value(w, h, run, zz[k]);
    run = 0;
  }
  if (run) {
    w.sym(h, 0x00);
  }
}

// ---------------------------------------------------------------------------
// The picture: 16 x 8, so two 8 x 8 blocks per component (4:4:4), every
// quantization step 1, and coefficients that reach several DC categories,
// AC runs past 15 and both signs - so every table a scan reads codes bits of
// its own.
// ---------------------------------------------------------------------------

/** Coefficient @p k (zig-zag order) of block @p b of component @p c. */
void block_of(unsigned c, unsigned b, int * zz) {
  std::fill(zz, zz + 64, 0);
  static const struct {
    int dc;
    int at[4];
    int v[4];
  } k[3][2] = {
      {{48, {1, 2, 5, 20}, {6, -3, 1, 2}}, {-32, {1, 3, 9, 40}, {-5, 4, -1, 1}}},
      {{24, {1, 4, 0, 0}, {3, -2, 0, 0}}, {16, {2, 17, 0, 0}, {1, -3, 0, 0}}},
      {{-20, {1, 6, 0, 0}, {-4, 2, 0, 0}}, {12, {1, 33, 0, 0}, {1, 1, 0, 0}}},
  };
  zz[0] = k[c][b].dc;
  for (int i = 0; i < 4; i++) {
    if (k[c][b].at[i]) {
      zz[k[c][b].at[i]] = k[c][b].v[i];
    }
  }
}

void segment(Bytes & b, uint8_t marker, const Bytes & payload) {
  b.push_back(0xFF);
  b.push_back(marker);
  b.push_back((uint8_t)((payload.size() + 2) >> 8));
  b.push_back((uint8_t)((payload.size() + 2) & 0xFF));
  b.insert(b.end(), payload.begin(), payload.end());
}

/** Where a table's DHT stands: before the scans, behind the last one, both
 * (the late one a decoy), behind the first scan only, or in front of a second
 * frame's header. */
enum Where { kNone = 0, kFront, kLate, kFrontAndLate, kBetween, kNextFrame };
enum Process { kOneScan = 0, kScanPerComponent, kProgressive };

/** How to build a frame by hand. */
struct Spec {
  unsigned precision = 8;
  unsigned comps = 3;          ///< 1 or 3
  Process process = kOneScan;
  bool hierarchical = false;   ///< A one-frame hierarchical sequence (DHP).
  /** With hierarchical: a differential frame of zeros (SOF5) follows, its
   * scan reading tables 0, so it changes no sample. */
  bool second_frame = false;
  /** What a DHT behind a scan holds in place of @c coded, when set. */
  const Bytes * late_table[2][4] = {};
  /** The table numbers component c reads: td[c] for DC, ta[c] for AC. */
  unsigned td[3] = {0, 1, 1};
  unsigned ta[3] = {0, 1, 1};
  /** What table number n of class c codes with (by default Annex K's for
   * that number), and where its DHT stands. Numbers not used stand nowhere. */
  const Bytes * coded[2][4] = {{&kK3, &kK4, &kK3, &kK3}, {&kK5, &kK6, &kK5, &kK5}};
  Where where[2][4] = {{kFront, kFront, kNone, kNone}, {kFront, kFront, kNone, kNone}};
  /** A progressive frame's DC scan is coded with Al = 1 and refined by a scan
   * naming this DC table (which it never reads) when not negative. */
  int dc_refine_td = -1;
  /** The DC table a progressive AC scan names and the AC table its DC scan
   * names: neither is read. */
  unsigned unread = 0;
};

/** The file, and where each scan's entropy-coded data starts. */
struct Built {
  Bytes file;
  std::vector<size_t> data_at;
};

Bytes dht_of(unsigned c, unsigned n, const Bytes & table) {
  Bytes p = table;
  p[0] = (uint8_t)((c << 4) | n);
  return p;
}

/** A DHT the same class and number, but another table: Annex K's other one of
 * that class, a decoy that codes the same symbols differently. */
const Bytes & decoy_of(const Bytes & t) {
  return (&t == &kK3) ? kK4 : (&t == &kK4) ? kK3 : (&t == &kK5) ? kK6 : kK5;
}

Built build(const Spec & s) {
  Built out;
  Bytes & b = out.file;
  b = {0xFF, 0xD8};
  {
    Bytes q = {0x00};
    q.insert(q.end(), 64, 1);
    segment(b, 0xDB, q);
  }
  Bytes sof;
  sof.push_back((uint8_t)s.precision);
  sof.insert(sof.end(), {0x00, 0x08, 0x00, 0x10, (uint8_t)s.comps});
  for (unsigned c = 0; c < s.comps; c++) {
    sof.insert(sof.end(), {(uint8_t)(c + 1), 0x11, 0x00});
  }
  if (s.hierarchical) {
    segment(b, 0xDE, sof); // B.3.2: DHP, with Tq 0 (already)
  }
  const uint8_t sof_marker = s.process == kProgressive
      ? 0xC2
      : (s.precision == 8 ? 0xC0 : 0xC1);
  segment(b, sof_marker, sof);
  for (unsigned c = 0; c < 2; c++) {
    for (unsigned n = 0; n < 4; n++) {
      if (s.where[c][n] == kFront || s.where[c][n] == kFrontAndLate) {
        segment(b, 0xC4, dht_of(c, n, *s.coded[c][n]));
      }
    }
  }
  Huff dc[4], ac[4];
  for (unsigned n = 0; n < 4; n++) {
    dc[n] = huff_of(*s.coded[0][n]);
    ac[n] = huff_of(*s.coded[1][n]);
  }
  int zz[3][2][64];
  for (unsigned c = 0; c < s.comps; c++) {
    for (unsigned k = 0; k < 2; k++) {
      block_of(c, k, zz[c][k]);
    }
  }
  auto late_of = [&](unsigned c, unsigned n) -> const Bytes & {
    return s.late_table[c][n] ? *s.late_table[c][n] : *s.coded[c][n];
  };
  auto emit = [&](Where at) {
    for (unsigned c = 0; c < 2; c++) {
      for (unsigned n = 0; n < 4; n++) {
        if (s.where[c][n] == at) {
          segment(b, 0xC4, dht_of(c, n, late_of(c, n)));
        }
      }
    }
  };
  auto scan = [&](const std::vector<unsigned> & comps, unsigned ss,
                  unsigned se, unsigned ah, unsigned al,
                  const std::vector<std::pair<unsigned, unsigned>> & tables,
                  const Bytes & data) {
    Bytes h = {(uint8_t)comps.size()};
    for (size_t i = 0; i < comps.size(); i++) {
      h.push_back((uint8_t)(comps[i] + 1));
      h.push_back((uint8_t)((tables[i].first << 4) | tables[i].second));
    }
    h.insert(h.end(), {(uint8_t)ss, (uint8_t)se, (uint8_t)((ah << 4) | al)});
    segment(b, 0xDA, h);
    out.data_at.push_back(b.size());
    b.insert(b.end(), data.begin(), data.end());
    if (out.data_at.size() == 1) {
      emit(kBetween);
    }
  };
  std::vector<unsigned> all;
  std::vector<std::pair<unsigned, unsigned>> all_t;
  for (unsigned c = 0; c < s.comps; c++) {
    all.push_back(c);
    all_t.push_back({s.td[c], s.ta[c]});
  }
  if (s.process == kOneScan) {
    BitWriter w;
    int pred[3] = {0, 0, 0};
    for (unsigned k = 0; k < 2; k++) {
      for (unsigned c = 0; c < s.comps; c++) {
        put_dc(w, dc[s.td[c]], zz[c][k][0] - pred[c]);
        pred[c] = zz[c][k][0];
        put_ac(w, ac[s.ta[c]], zz[c][k], 1, 63);
      }
    }
    scan(all, 0, 63, 0, 0, all_t, w.done());
  }
  else if (s.process == kScanPerComponent) {
    for (unsigned c = 0; c < s.comps; c++) {
      BitWriter w;
      int pred = 0;
      for (unsigned k = 0; k < 2; k++) {
        put_dc(w, dc[s.td[c]], zz[c][k][0] - pred);
        pred = zz[c][k][0];
        put_ac(w, ac[s.ta[c]], zz[c][k], 1, 63);
      }
      scan({c}, 0, 63, 0, 0, {{s.td[c], s.ta[c]}}, w.done());
    }
  }
  else {
    // G.1.1.1.1: a DC scan (here interleaved), then each component's AC
    // band; the DC scan names AC table s.unread and each AC scan DC table
    // s.unread, which none of them reads.
    const unsigned al = s.dc_refine_td >= 0 ? 1 : 0;
    {
      BitWriter w;
      int pred[3] = {0, 0, 0};
      for (unsigned k = 0; k < 2; k++) {
        for (unsigned c = 0; c < s.comps; c++) {
          const int v = zz[c][k][0] >> al; // G.1.2.1: arithmetic shift
          put_dc(w, dc[s.td[c]], v - pred[c]);
          pred[c] = v;
        }
      }
      std::vector<std::pair<unsigned, unsigned>> t;
      for (unsigned c = 0; c < s.comps; c++) {
        t.push_back({s.td[c], s.unread});
      }
      scan(all, 0, 0, 0, al, t, w.done());
    }
    for (unsigned c = 0; c < s.comps; c++) {
      BitWriter w;
      for (unsigned k = 0; k < 2; k++) {
        put_ac(w, ac[s.ta[c]], zz[c][k], 1, 63);
      }
      scan({c}, 1, 63, 0, 0, {{s.unread, s.ta[c]}}, w.done());
    }
    if (s.dc_refine_td >= 0) {
      // G.1.2.1: the bit below, raw; no table is read.
      BitWriter w;
      for (unsigned k = 0; k < 2; k++) {
        for (unsigned c = 0; c < s.comps; c++) {
          w.put((uint32_t)zz[c][k][0] & 1u, 1);
        }
      }
      std::vector<std::pair<unsigned, unsigned>> t;
      for (unsigned c = 0; c < s.comps; c++) {
        t.push_back({(unsigned)s.dc_refine_td, s.unread});
      }
      scan(all, 0, 0, 1, 0, t, w.done());
    }
  }
  if (s.second_frame) {
    // J.2.3.1: a differential frame's DC is coded directly; every difference
    // is zero, so each block is a zero DC and an EOB.
    emit(kNextFrame);
    segment(b, 0xC5, sof);
    BitWriter w;
    for (unsigned k = 0; k < 2; k++) {
      for (unsigned c = 0; c < s.comps; c++) {
        put_dc(w, dc[0], 0);
        w.sym(ac[0], 0x00);
      }
    }
    std::vector<std::pair<unsigned, unsigned>> t(s.comps, {0u, 0u});
    scan(all, 0, 63, 0, 0, t, w.done());
  }
  emit(kLate);
  for (unsigned c = 0; c < 2; c++) {
    for (unsigned n = 0; n < 4; n++) {
      if (s.where[c][n] == kFrontAndLate) {
        segment(b, 0xC4, dht_of(c, n, decoy_of(*s.coded[c][n])));
      }
    }
  }
  b.push_back(0xFF);
  b.push_back(0xD9);
  return out;
}

// ---------------------------------------------------------------------------
// Reading
// ---------------------------------------------------------------------------

struct Read {
  GIMG_Result load = GIMG_ERR_INTERNAL;
  GIMG_Result decode = GIMG_ERR_INTERNAL;
  Bytes px;
  std::vector<GIMG_Diagnostic> diags;
  std::vector<std::string> said;
};

/** Load @p file and decode its first item, with a diagnostics list when
 * @p with_diags, under @p strict. */
Read read(const Bytes & file, bool strict = false, bool with_diags = true) {
  Read d;
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory(file.data(), file.size(), &s) != GIMG_OK) {
    return d;
  }
  GIMG_Doc * doc = nullptr;
  d.load = gimg_doc_load(s, nullptr, nullptr, &doc);
  gimg_stream_destroy(s);
  if (d.load != GIMG_OK) {
    return d;
  }
  GIMG_Diagnostics dd = GIMG_DIAGNOSTICS_INIT;
  GIMG_Decode_Options o;
  gimg_decode_options_default(&o);
  o.strict = strict ? 1 : 0;
  o.diagnostics = with_diags ? &dd : nullptr;
  GIMG_Raster * r = nullptr;
  GIMG_Item * it = gimg_doc_item(doc, 0);
  d.decode = it ? gimg_item_decode(it, &o, &r) : GIMG_ERR_INTERNAL;
  if (r) {
    const GIMG_Pixel_Format * fmt = gimg_raster_format(r);
    const size_t row = (size_t)gimg_raster_width(r) * fmt->channel_count *
        (gimg_pixel_format_channel_bits(fmt, 0) / 8u);
    const uint8_t * p = (const uint8_t *)gimg_raster_pixels(r);
    const size_t stride = gimg_raster_stride_bytes(r);
    for (uint32_t y = 0; y < gimg_raster_height(r); y++) {
      d.px.insert(d.px.end(), p + y * stride, p + y * stride + row);
    }
    gimg_raster_destroy(r);
  }
  for (size_t i = 0; i < dd.count; i++) {
    d.diags.push_back(dd.items[i]);
    d.said.push_back(dd.items[i].recommended_action
            ? dd.items[i].recommended_action
            : "");
  }
  gimg_diagnostics_destroy(&dd);
  gimg_doc_destroy(doc);
  return d;
}

const char * k_name(unsigned c, unsigned n) {
  static const char * const t[2][2] = {
      {"Table K.3", "Table K.4"}, {"Table K.5", "Table K.6"}};
  return t[c][n];
}

/** A table taken from Annex K, as a recovery is reported: a warning, damage,
 * at the scan's data, DHT's tag. */
void expect_annex_k(const GIMG_Diagnostic & d, const std::string & said,
    unsigned c, unsigned n, size_t at) {
  EXPECT_EQ(d.severity, GIMG_DIAG_WARNING);
  EXPECT_EQ(d.cause, (uint8_t)GIMG_DIAG_CAUSE_DAMAGE);
  EXPECT_EQ(d.chunk_or_tag_id, 0xC4u);
  EXPECT_EQ(d.offset, at);
  EXPECT_NE(said.find(k_name(c, n)), std::string::npos) << said;
  EXPECT_NE(said.find(c == 0 ? "DC Huffman table " : "AC Huffman table "),
      std::string::npos) << said;
  EXPECT_NE(said.find("no DHT defined"), std::string::npos) << said;
}

/** The three ways round a recovery: the pixels @p want with the report,
 * the same without a list, refused under strict. */
void expect_read_as(const Bytes & file, const Bytes & want, size_t reports,
    const char * what) {
  SCOPED_TRACE(what);
  const Read told = read(file);
  ASSERT_EQ(told.load, GIMG_OK);
  ASSERT_EQ(told.decode, GIMG_OK);
  EXPECT_EQ(told.px, want) << "the pixels it was coded to";
  EXPECT_EQ(told.diags.size(), reports);
  const Read quiet = read(file, false, false);
  EXPECT_EQ(quiet.decode, GIMG_OK);
  EXPECT_EQ(quiet.px, want) << "asking for diagnostics changes no pixel";
  const Read strict = read(file, true);
  EXPECT_EQ(strict.decode, GIMG_ERR_CORRUPT) << "strict refuses the recovery";
  ASSERT_FALSE(strict.diags.empty());
  EXPECT_EQ(strict.diags[0].severity, GIMG_DIAG_ERROR);
}

Spec without(Spec s, unsigned c, unsigned n) {
  s.where[c][n] = kNone;
  return s;
}

Spec no_dht(Spec s) {
  for (auto & row : s.where) {
    for (auto & w : row) {
      w = kNone;
    }
  }
  return s;
}

} // namespace

/**
 * The library's Annex K tables are T.81's, byte for byte, numbered as the
 * convention numbers them, and the encoder's are the same bytes; numbers 2
 * and 3 have none.
 */
TEST(JpegDefaultTables, AnnexKTablesAreT81sByteForByte) {
  for (unsigned c = 0; c < 2; c++) {
    for (unsigned n = 0; n < 2; n++) {
      size_t len = 0;
      const unsigned char * t = gimg_jpeg_annex_k_table(c, n, &len);
      ASSERT_NE(t, nullptr) << c << n;
      EXPECT_EQ(Bytes(t, t + len), annex_k(c, n)) << k_name(c, n);
    }
    for (unsigned n = 2; n < 5; n++) {
      size_t len = 7;
      EXPECT_EQ(gimg_jpeg_annex_k_table(c, n, &len), nullptr);
      EXPECT_EQ(len, 0u);
    }
  }
  size_t len = 0;
  EXPECT_EQ(gimg_jpeg_annex_k_table(2, 0, &len), nullptr);
  // The encoder and the DHT writer read the same copy.
  EXPECT_EQ(Bytes(gimg_jpeg_std_dc_lum_bits, gimg_jpeg_std_dc_lum_bits + kK3.size() - 1),
      Bytes(kK3.begin() + 1, kK3.end()));
  EXPECT_EQ(Bytes(gimg_jpeg_std_dc_chr_bits, gimg_jpeg_std_dc_chr_bits + kK4.size() - 1),
      Bytes(kK4.begin() + 1, kK4.end()));
  EXPECT_EQ(Bytes(gimg_jpeg_std_ac_lum_bits, gimg_jpeg_std_ac_lum_bits + kK5.size() - 1),
      Bytes(kK5.begin() + 1, kK5.end()));
  EXPECT_EQ(Bytes(gimg_jpeg_std_ac_chr_bits, gimg_jpeg_std_ac_chr_bits + kK6.size() - 1),
      Bytes(kK6.begin() + 1, kK6.end()));
}

/**
 * One interleaved scan (the single-scan walk; the motion-JPEG case): each of
 * the four tables left out in turn is read as Annex K's by its class and
 * number - and only that one reported, at the scan's data, as damage that
 * strict refuses; all four left out, and a gray frame with none, the same.
 * Until 2026-11-30 the walk refused each. The numbering decides, not the
 * component: a frame whose luminance reads tables 1 and its chrominance 0,
 * coded so, reads right with no DHT. Numbers 2 and 3 have no table: refused,
 * and a refusal is no recovery.
 */
TEST(JpegDefaultTables, ABaselineScanReadsEachMissingTableAsAnnexKByClassAndNumber) {
  const Spec color;
  const Built full = build(color);
  const Read whole = read(full.file);
  ASSERT_EQ(whole.decode, GIMG_OK);
  ASSERT_TRUE(whole.diags.empty()) << whole.said[0];
  ASSERT_FALSE(whole.px.empty());
  for (unsigned c = 0; c < 2; c++) {
    for (unsigned n = 0; n < 2; n++) {
      const Built b = build(without(color, c, n));
      const std::string tag = std::string("without ") + k_name(c, n);
      expect_read_as(b.file, whole.px, 1u, tag.c_str());
      const Read r = read(b.file);
      ASSERT_EQ(r.diags.size(), 1u) << tag;
      expect_annex_k(r.diags[0], r.said[0], c, n, b.data_at[0]);
    }
  }
  {
    const Built b = build(no_dht(color));
    expect_read_as(b.file, whole.px, 4u, "no DHT");
    const Read r = read(b.file);
    ASSERT_EQ(r.diags.size(), 4u);
    // Component by component: Y's DC and AC, then Cb's (Cr's are the same).
    expect_annex_k(r.diags[0], r.said[0], 0, 0, b.data_at[0]);
    expect_annex_k(r.diags[1], r.said[1], 1, 0, b.data_at[0]);
    expect_annex_k(r.diags[2], r.said[2], 0, 1, b.data_at[0]);
    expect_annex_k(r.diags[3], r.said[3], 1, 1, b.data_at[0]);
  }
  {
    Spec gray;
    gray.comps = 1;
    const Read g = read(build(gray).file);
    ASSERT_EQ(g.decode, GIMG_OK);
    ASSERT_TRUE(g.diags.empty());
    expect_read_as(build(no_dht(gray)).file, g.px, 2u, "gray, no DHT");
  }
  {
    // Luminance on tables 1 (coded with K.4 and K.6, what 1 means), the
    // chrominance on 0 (K.3, K.5).
    Spec swapped;
    swapped.td[0] = swapped.ta[0] = 1;
    swapped.td[1] = swapped.ta[1] = swapped.td[2] = swapped.ta[2] = 0;
    const Read s = read(build(swapped).file);
    ASSERT_EQ(s.decode, GIMG_OK);
    ASSERT_TRUE(s.diags.empty());
    expect_read_as(build(no_dht(swapped)).file, s.px, 4u, "numbered the other way");
  }
  {
    // Table number 2, coded with K.3: read where defined, refused where not.
    Spec two;
    two.td[0] = 2;
    two.where[0][2] = kFront;
    const Read t = read(build(two).file);
    EXPECT_EQ(t.decode, GIMG_OK) << "control: defined, it reads";
    EXPECT_EQ(t.px, whole.px);
    const Read u = read(build(without(two, 0, 2)).file);
    EXPECT_EQ(u.decode, GIMG_ERR_CORRUPT) << "no convention gives table 2";
    EXPECT_TRUE(u.diags.empty()) << "a refusal is not a recovery";
  }
}

/**
 * Every other DCT walk takes the same rule: a sequential frame coded one scan
 * per component (the coefficient walk; each scan reports the tables it read),
 * a twelve-bit frame (SOF1), and a one-frame hierarchical sequence (DHP).
 */
TEST(JpegDefaultTables, EveryDctWalkTakesTheSameRule) {
  {
    Spec s;
    s.process = kScanPerComponent;
    const Read whole = read(build(s).file);
    ASSERT_EQ(whole.decode, GIMG_OK);
    ASSERT_TRUE(whole.diags.empty());
    const Built b = build(no_dht(s));
    expect_read_as(b.file, whole.px, 6u, "a scan per component");
    const Read r = read(b.file);
    ASSERT_EQ(r.diags.size(), 6u);
    for (unsigned k = 0; k < 3; k++) {
      const unsigned n = k == 0 ? 0 : 1;
      expect_annex_k(r.diags[2 * k], r.said[2 * k], 0, n, b.data_at[k]);
      expect_annex_k(r.diags[2 * k + 1], r.said[2 * k + 1], 1, n, b.data_at[k]);
    }
    expect_read_as(build(without(s, 1, 1)).file, whole.px, 2u,
        "a scan per component, AC table 1 left out: Cb's scan and Cr's");
  }
  {
    Spec s;
    s.precision = 12;
    const Read whole = read(build(s).file);
    ASSERT_EQ(whole.decode, GIMG_OK);
    ASSERT_TRUE(whole.diags.empty());
    ASSERT_FALSE(whole.px.empty());
    expect_read_as(build(no_dht(s)).file, whole.px, 4u, "twelve bits");
  }
  {
    Spec s;
    s.hierarchical = true;
    const Read whole = read(build(s).file);
    ASSERT_EQ(whole.decode, GIMG_OK);
    ASSERT_TRUE(whole.diags.empty());
    EXPECT_EQ(whole.px, read(build(Spec()).file).px);
    expect_read_as(build(no_dht(s)).file, whole.px, 4u, "hierarchical");
  }
}

/**
 * A progressive frame recovers the same way, DC tables included (until
 * 2026-11-30 only AC tables, and with Table K.5 for every number), though
 * djpeg refuses such a stream: a refusal is not a reading. A table a scan
 * does not read - the AC table a DC scan names, the DC table an AC scan or a
 * DC refinement names - is neither wanted nor reported, defined or not (the
 * fixture names table 3, which nothing defines, in each; they were refused
 * before).
 */
TEST(JpegDefaultTables, AProgressiveFrameRecoversByClassAndNumberToo) {
  Spec s;
  s.process = kProgressive;
  s.dc_refine_td = 3;
  s.unread = 3;
  const Built full = build(s);
  const Read whole = read(full.file);
  ASSERT_EQ(whole.decode, GIMG_OK) << "the tables it does not read are not wanted";
  ASSERT_TRUE(whole.diags.empty()) << whole.said[0];
  EXPECT_EQ(whole.px, read(build(Spec()).file).px)
      << "the same coefficients as the sequential frame";
  const Built b = build(no_dht(s));
  expect_read_as(b.file, whole.px, 5u, "progressive, no DHT");
  const Read r = read(b.file);
  ASSERT_EQ(r.diags.size(), 5u);
  expect_annex_k(r.diags[0], r.said[0], 0, 0, b.data_at[0]); // the DC scan
  expect_annex_k(r.diags[1], r.said[1], 0, 1, b.data_at[0]);
  expect_annex_k(r.diags[2], r.said[2], 1, 0, b.data_at[1]); // Y's AC scan
  expect_annex_k(r.diags[3], r.said[3], 1, 1, b.data_at[2]); // Cb's
  expect_annex_k(r.diags[4], r.said[4], 1, 1, b.data_at[3]); // Cr's
  for (unsigned c = 0; c < 2; c++) {
    for (unsigned n = 0; n < 2; n++) {
      expect_read_as(build(without(s, c, n)).file, whole.px,
          c == 1 && n == 1 ? 2u : 1u, k_name(c, n));
    }
  }
}

/**
 * A table 0 or 1 defined only after the scan that reads it (B.2.3 wants it
 * before) is not used: the scan reads Annex K's, as djpeg and libavcodec do,
 * and says so as damage - in every walk. The late definition is another table
 * with the same codes (K.5 with two symbols exchanged), so the two readings
 * give different pixels from the same bits; the control installs it before
 * the scan and gets the other ones. Data coded with it and defined late reads
 * as if no DHT stood anywhere. Until 2026-11-30 the later definition was
 * used. A table installed before the scan and defined again after it is read
 * as installed (B.2.4.2), with no report.
 */
TEST(JpegDefaultTables, ATableZeroOrOneDefinedOnlyAfterItsScanReadsAsAnnexKs) {
  const struct {
    const char * name;
    Process process;
    unsigned precision;
    bool hierarchical;
  } walks[] = {{"one scan", kOneScan, 8, false},
      {"a scan per component", kScanPerComponent, 8, false},
      {"progressive", kProgressive, 8, false},
      {"twelve bits", kOneScan, 12, false},
      {"hierarchical", kOneScan, 8, true}};
  for (const auto & walk : walks) {
    SCOPED_TRACE(walk.name);
    Spec s;
    s.process = walk.process;
    s.precision = walk.precision;
    s.hierarchical = walk.hierarchical;
    const Read whole = read(build(s).file);
    ASSERT_EQ(whole.decode, GIMG_OK);
    ASSERT_TRUE(whole.diags.empty());

    Spec late = s; // coded with K.5; the exchanged table behind the scans
    late.where[1][0] = kLate;
    late.late_table[1][0] = &kK5x;
    const Built b = build(late);
    expect_read_as(b.file, whole.px, 1u, "AC table 0 after the scans");
    const Read r = read(b.file);
    ASSERT_EQ(r.diags.size(), 1u);
    expect_annex_k(r.diags[0], r.said[0], 1, 0,
        b.data_at[walk.process == kProgressive ? 1 : 0]);

    Spec installed = s;
    installed.coded[1][0] = &kK5x;
    const Read mine = read(build(installed).file);
    ASSERT_EQ(mine.decode, GIMG_OK);
    ASSERT_TRUE(mine.diags.empty());
    EXPECT_EQ(mine.px, whole.px) << "coded and read with the exchanged table";
    // K.5-coded data with the exchanged table installed in front of it.
    Bytes swapped_in = build(s).file;
    const auto at = std::search(
        swapped_in.begin(), swapped_in.end(), kK5.begin(), kK5.end());
    ASSERT_NE(at, swapped_in.end());
    std::copy(kK5x.begin(), kK5x.end(), at);
    const Read control = read(swapped_in);
    ASSERT_EQ(control.decode, GIMG_OK);
    EXPECT_NE(control.px, whole.px) << "control: the two readings differ";

    Spec coded = installed; // coded with the exchanged table, defined late
    coded.where[1][0] = kLate;
    const Read as_k = read(build(coded).file);
    ASSERT_EQ(as_k.decode, GIMG_OK);
    EXPECT_EQ(as_k.px, read(build(without(installed, 1, 0)).file).px)
        << "as if no DHT stood anywhere";
    EXPECT_NE(as_k.px, whole.px);

    Spec twice = s;
    twice.where[1][0] = kFrontAndLate; // K.5 before, K.6 after
    const Read t = read(build(twice).file);
    ASSERT_EQ(t.decode, GIMG_OK);
    EXPECT_TRUE(t.diags.empty()) << "installed before the scan: no recovery";
    EXPECT_EQ(t.px, whole.px) << "the one installed";
  }
}

/**
 * Numbers 2 and 3, which no convention gives a table: one defined only after
 * its scan, in the scan's frame, is read with that definition and reported -
 * behind the only scan, or between a frame's scans.
 */
TEST(JpegDefaultTables, ATableTwoOrThreeDefinedAfterItsScanInItsFrameIsRead) {
  for (unsigned n : {2u, 3u}) {
    for (bool hierarchical : {false, true}) {
      SCOPED_TRACE(std::string("table ") + std::to_string(n) +
          (hierarchical ? ", hierarchical" : ""));
      Spec s;
      s.hierarchical = hierarchical;
      s.td[0] = n; // coded with K.3, what coded[0][n] holds
      s.where[0][n] = kFront;
      const Read whole = read(build(s).file);
      ASSERT_EQ(whole.decode, GIMG_OK);
      ASSERT_TRUE(whole.diags.empty());
      Spec late = s;
      late.where[0][n] = kLate;
      const Built b = build(late);
      expect_read_as(b.file, whole.px, 1u, "behind the scan");
      const Read r = read(b.file);
      ASSERT_EQ(r.diags.size(), 1u);
      EXPECT_EQ(r.diags[0].offset, b.data_at[0]);
      EXPECT_NE(r.said[0].find("the definition after it was used"),
          std::string::npos)
          << r.said[0];
      Spec between = s; // Y's scan reads it; its DHT stands before Cb's
      between.process = kScanPerComponent;
      between.where[0][n] = kBetween;
      expect_read_as(build(between).file, whole.px, 1u, "between the scans");
    }
  }
}

/**
 * In a hierarchical sequence a table segment ahead of a later frame's header
 * is that frame's (T.81 B.2.1, B.3.1), and a definition serves the scans
 * after it (B.2.4.2): it is none of an earlier frame's. The first frame's
 * scan, left with a table only the second's segments define, is refused;
 * until 2026-11-30 it read with that later frame's table. What the first
 * frame defines between its own scans it still reads, and the last frame
 * reads a definition behind its scan.
 */
TEST(JpegDefaultTables, ALaterFramesTableIsNoneOfAnEarlierFrames) {
  Spec s;
  s.hierarchical = true;
  s.second_frame = true;
  s.td[0] = 2;
  s.where[0][2] = kFront;
  const Read whole = read(build(s).file);
  ASSERT_EQ(whole.decode, GIMG_OK);
  ASSERT_TRUE(whole.diags.empty());
  Spec one = s;
  one.second_frame = false;
  EXPECT_EQ(read(build(one).file).px, whole.px)
      << "control: the second frame's differences are zero";

  for (Where at : {kNextFrame, kLate}) {
    SCOPED_TRACE(at == kNextFrame ? "ahead of the second frame's header"
                                  : "behind the second frame's scan");
    Spec later = s;
    later.where[0][2] = at;
    const Read r = read(build(later).file);
    EXPECT_EQ(r.load, GIMG_OK);
    EXPECT_EQ(r.decode, GIMG_ERR_CORRUPT);
    EXPECT_TRUE(r.diags.empty()) << "a refusal is not a recovery";
  }
  {
    Spec between = s;
    between.process = kScanPerComponent;
    between.where[0][2] = kBetween;
    expect_read_as(build(between).file, whole.px, 1u,
        "between the first frame's scans");
  }
}

/**
 * gimg_jpeg_supply_tables() writes before each scan what the decoder read it
 * with, by the same rule: Annex K's tables numbered as the scan numbers
 * them (a later definition of one of those is not what was read), a later
 * definition of table 2 moved ahead of the scan. The result is an
 * interchange stream that reads to the same pixels with no recovery, and
 * its DHTs are T.81's bytes.
 */
TEST(JpegDefaultTables, TheTableSupplierStatesWhatTheDecoderRead) {
  auto supply = [](const Bytes & in, Bytes * out, bool * supplied) {
    unsigned char * o = nullptr;
    size_t n = 0;
    const GIMG_Result r =
        gimg_jpeg_supply_tables(nullptr, in.data(), in.size(), &o, &n, supplied);
    out->assign(o, o + n);
    gimg_allocator_default()->free_fn(gimg_allocator_default()->ctx, o);
    return r;
  };
  auto has = [](const Bytes & h, const Bytes & n) {
    return std::search(h.begin(), h.end(), n.begin(), n.end()) != h.end();
  };
  Spec late_prog;
  late_prog.process = kProgressive;
  late_prog.where[1][0] = kLate;
  late_prog.late_table[1][0] = &kK5x;
  Spec late_two;
  late_two.td[0] = 2;
  late_two.where[0][2] = kLate;
  Spec swapped;
  swapped.td[0] = swapped.ta[0] = 1;
  swapped.td[1] = swapped.ta[1] = swapped.td[2] = swapped.ta[2] = 0;
  const struct {
    const char * name;
    Spec spec;
  } cases[] = {
      {"one scan, no DHT", no_dht(Spec())},
      {"numbered the other way, no DHT", no_dht(swapped)},
      {"a scan per component, no DHT", [] {
         Spec s;
         s.process = kScanPerComponent;
         return no_dht(s);
       }()},
      {"progressive, no DHT", [] {
         Spec s;
         s.process = kProgressive;
         return no_dht(s);
       }()},
      {"progressive, another AC 0 after its scan", late_prog},
      {"DC table 2 after its scan", late_two},
  };
  for (const auto & c : cases) {
    SCOPED_TRACE(c.name);
    const Bytes in = build(c.spec).file;
    const Read before = read(in);
    ASSERT_EQ(before.decode, GIMG_OK);
    ASSERT_FALSE(before.diags.empty());
    Bytes out;
    bool supplied = false;
    ASSERT_EQ(supply(in, &out, &supplied), GIMG_OK);
    EXPECT_TRUE(supplied);
    EXPECT_TRUE(gimg_jpeg_is_interchange_stream(out.data(), out.size(), nullptr));
    const Read after = read(out, true);
    ASSERT_EQ(after.decode, GIMG_OK) << "strict: nothing left to a reader";
    EXPECT_TRUE(after.diags.empty());
    EXPECT_EQ(after.px, before.px) << "what was read";
  }
  Bytes out;
  bool supplied = false;
  ASSERT_EQ(supply(build(no_dht(Spec())).file, &out, &supplied), GIMG_OK);
  for (unsigned c = 0; c < 2; c++) {
    for (unsigned n = 0; n < 2; n++) {
      EXPECT_TRUE(has(out, annex_k(c, n))) << k_name(c, n) << " as T.81 has it";
    }
  }
  // Table 2 has no convention: the decoder refuses, so nothing is supplied.
  Spec two;
  two.td[0] = 2;
  EXPECT_EQ(supply(build(two).file, &out, &supplied), GIMG_ERR_CORRUPT);
}

namespace {

/** @p jpeg with its DHT segments moved behind the last scan, or (@p drop)
 * taken out. */
Bytes dht_moved(const Bytes & jpeg, bool drop) {
  Bytes out = {0xFF, 0xD8};
  Bytes dhts;
  size_t at = 2;
  while (at + 4 <= jpeg.size()) {
    const uint8_t m = jpeg[at + 1];
    if (m == 0xD9) {
      break;
    }
    const size_t len = 2 + ((size_t)jpeg[at + 2] << 8 | jpeg[at + 3]);
    size_t end = at + len;
    if (m == 0xDA) {
      while (end + 1 < jpeg.size() &&
          !(jpeg[end] == 0xFF && jpeg[end + 1] != 0x00 &&
              !(jpeg[end + 1] >= 0xD0 && jpeg[end + 1] <= 0xD7))) {
        end++;
      }
    }
    Bytes & to = m == 0xC4 ? dhts : out;
    to.insert(to.end(), jpeg.begin() + (long)at, jpeg.begin() + (long)end);
    at = end;
  }
  if (!drop) {
    out.insert(out.end(), dhts.begin(), dhts.end());
  }
  out.push_back(0xFF);
  out.push_back(0xD9);
  return out;
}

Bytes lossless_jpeg() {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create(16, 8, &GIMG_PIXEL_GRAY8, GIMG_RASTER_OWNED,
                nullptr, 0, &r),
      GIMG_OK);
  uint8_t * p = static_cast<uint8_t *>(gimg_raster_pixels(r));
  for (uint32_t y = 0; y < 8; y++) {
    for (uint32_t x = 0; x < 16; x++) {
      p[y * gimg_raster_stride_bytes(r) + x] = (uint8_t)(x * 13 + y * 29);
    }
  }
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_from_raster(r, &doc), GIMG_OK);
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
  o.jpeg_lossless_predictor = 1;
  EXPECT_EQ(gimg_doc_save(doc, out, "jpeg", &o, nullptr), GIMG_OK);
  const void * data = nullptr;
  size_t size = 0;
  EXPECT_EQ(gimg_stream_output_buffer(out, &data, &size), GIMG_OK);
  Bytes b(static_cast<const uint8_t *>(data),
      static_cast<const uint8_t *>(data) + size);
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
  gimg_raster_destroy(r);
  return b;
}

} // namespace

namespace {

/** A lossless frame built by hand (T.81 Annex H, predictor 1), 16 x 8 at 8
 * bits, gray or three components: component 0 reads DC table @p td0, the
 * others 1, coded with K.3 and K.4 (numbers 2 and 3 as K.3). */
struct Lossless {
  unsigned comps = 3;
  unsigned td0 = 0;
  Where where = kFront;   ///< Where every DHT stands (kFront, kLate, kNone).
  const Bytes * late0 = nullptr; ///< What a late DHT for td0 holds instead.
};

Bytes lossless_by_hand(const Lossless & s) {
  Bytes b = {0xFF, 0xD8};
  Bytes sof = {8, 0x00, 0x08, 0x00, 0x10, (uint8_t)s.comps};
  Bytes sos = {(uint8_t)s.comps};
  for (unsigned c = 0; c < s.comps; c++) {
    sof.insert(sof.end(), {(uint8_t)(c + 1), 0x11, 0x00});
    sos.insert(sos.end(),
        {(uint8_t)(c + 1), (uint8_t)((c ? 1u : s.td0) << 4)});
  }
  sos.insert(sos.end(), {1, 0, 0}); // predictor 1, no point transform
  segment(b, 0xC3, sof);
  auto emit = [&](Where at) {
    if (s.where != at) {
      return;
    }
    segment(b, 0xC4,
        dht_of(0, s.td0, at == kLate && s.late0 ? *s.late0 : kK3));
    if (s.comps == 3) {
      segment(b, 0xC4, dht_of(0, 1, kK4));
    }
  };
  emit(kFront);
  segment(b, 0xDA, sos);
  const Huff h[2] = {huff_of(kK3), huff_of(kK4)};
  auto sample = [](unsigned c, unsigned x, unsigned y) {
    return (int)((x * (3 + c) + y * 7 + (x * y) % 5 + 40 * c) & 255);
  };
  BitWriter w;
  for (unsigned y = 0; y < 8; y++) {
    for (unsigned x = 0; x < 16; x++) {
      for (unsigned c = 0; c < s.comps; c++) {
        const int predicted = x ? sample(c, x - 1, y)
            : y                 ? sample(c, x, y - 1)
                                : 128;
        put_dc(w, h[c ? 1 : 0], sample(c, x, y) - predicted);
      }
    }
  }
  const Bytes data = w.done();
  b.insert(b.end(), data.begin(), data.end());
  emit(kLate);
  b.push_back(0xFF);
  b.push_back(0xD9);
  return b;
}

} // namespace

/**
 * A lossless frame takes the same rule: with no DHT, or with its tables only
 * after the scan, DC 0 is Table K.3 and DC 1 Table K.4 - as libavcodec reads
 * one; djpeg refuses it. Until 2026-11-30 the first was refused and the
 * second read the later definition. Tables 2 and 3 keep their later
 * definition, and are refused where never defined.
 */
TEST(JpegDefaultTables, ALosslessFrameTakesTheSameRule) {
  for (unsigned comps : {1u, 3u}) {
    SCOPED_TRACE(std::to_string(comps) + " components");
    Lossless s;
    s.comps = comps;
    const Read whole = read(lossless_by_hand(s));
    ASSERT_EQ(whole.decode, GIMG_OK);
    ASSERT_TRUE(whole.diags.empty()) << whole.said[0];
    if (comps == 1) {
      ASSERT_EQ(whole.px.size(), 16u * 8u);
      EXPECT_EQ(whole.px[16 + 5], 5 * 3 + 7 + 0) << "the sample coded";
    }
    const size_t reports = comps == 1 ? 1u : 2u;
    for (Where where : {kNone, kLate}) {
      Lossless d = s;
      d.where = where;
      expect_read_as(lossless_by_hand(d), whole.px, reports,
          where == kNone ? "no DHT" : "the DHTs after the scan");
      const Read r = read(lossless_by_hand(d));
      ASSERT_EQ(r.diags.size(), reports);
      EXPECT_NE(r.said[0].find("Table K.3"), std::string::npos) << r.said[0];
    }
  }
  Lossless two;
  two.comps = 1;
  two.td0 = 2;
  const Read whole = read(lossless_by_hand(two));
  ASSERT_EQ(whole.decode, GIMG_OK);
  two.where = kLate;
  expect_read_as(lossless_by_hand(two), whole.px, 1u, "table 2 after the scan");
  two.where = kNone;
  const Read none = read(lossless_by_hand(two));
  EXPECT_EQ(none.decode, GIMG_ERR_CORRUPT);
  EXPECT_TRUE(none.diags.empty());

  // The writer's own lossless files carry a table made from their
  // differences: left to a reader they do not read as coded.
  const Bytes ours = lossless_jpeg();
  const Read full = read(ours);
  ASSERT_EQ(full.decode, GIMG_OK);
  const Read moved = read(dht_moved(ours, false));
  const Read dropped = read(dht_moved(ours, true));
  EXPECT_EQ(moved.decode, dropped.decode);
  EXPECT_EQ(moved.px, dropped.px) << "the later definition is not used";
}

// ---------------------------------------------------------------------------
// djpeg, a decoder that is not this library, as a black box
// ---------------------------------------------------------------------------

ORACLE_SENTINEL(JpegDefaultTables, libjpeg12)

namespace {

std::string out_dir() {
  return (std::filesystem::path(GIMG_TEST_OUT_PNG).parent_path() /
      "jpeg-default-tables")
      .string();
}

std::string put(const std::string & name, const Bytes & file) {
  std::error_code ec;
  std::filesystem::create_directories(out_dir(), ec);
  const std::string path = out_dir() + "/" + name;
  std::ofstream(path, std::ios::binary)
      .write((const char *)file.data(), (std::streamsize)file.size());
  return path;
}

std::string slurp(const std::string & path) {
  std::ifstream f(path, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

/** A PNM's samples (P5 or P6, one or two bytes each), or none. */
Bytes pnm_samples(const std::string & pnm) {
  std::istringstream in(pnm);
  std::string magic;
  int w = 0, h = 0, max = 0;
  in >> magic >> w >> h >> max;
  in.get();
  if ((magic != "P5" && magic != "P6") || w <= 0 || h <= 0 || max <= 0 ||
      max > 65535) {
    return {};
  }
  const size_t n = (size_t)w * (size_t)h * (magic == "P6" ? 3u : 1u) *
      (max > 255 ? 2u : 1u);
  const std::string rest = pnm.substr((size_t)in.tellg());
  return rest.size() == n ? Bytes(rest.begin(), rest.end()) : Bytes();
}

struct Djpeg {
  int status = -1;
  Bytes px;
  std::string err;
};

Djpeg djpeg(const Bytes & jpeg, const std::string & name) {
  Djpeg d;
  const std::string in = put(name + ".jpg", jpeg);
  const std::string out = out_dir() + "/" + name + ".pnm";
  oracle_gate::Call call;
  call.reference = "libjpeg12";
  call.scratch = {out_dir()};
  call.argv = {"/opt/libjpeg-turbo/bin/djpeg-static", "-pnm", "-outfile", out, in};
  call.inputs = {in};
  call.stderr_path = out_dir() + "/" + name + ".djpeg.err";
  d.status = oracle_gate::run(call);
  d.px = d.status == 0 ? pnm_samples(slurp(out)) : Bytes();
  d.err = slurp(call.stderr_path);
  return d;
}

} // namespace

/**
 * djpeg reads every sequential fixture with a table left out to the samples
 * it reads the complete one to, with no warning: each of the four tables by
 * its class and number, all four, the frame numbered the other way, a scan
 * per component, twelve bits - the convention this library follows. It reads
 * a table 0 or 1 defined only after a sequential scan the same way, and so
 * does this library. It refuses table 2 (never defined, or defined after the
 * scan, where this library reads the later definition), and a progressive or
 * lossless frame left without a table (which this library reads; a refusal
 * is not a reading).
 */
TEST(JpegDefaultTables, DjpegReadsAMissingTableAsAnnexKsByClassAndNumber) {
  if (!oracle_gate::reachable("libjpeg12")) {
    GTEST_SKIP() << "the sentinel for libjpeg12 has failed the run";
  }
  auto clean = [](const Djpeg & d, const std::string & what) {
    EXPECT_EQ(d.status, 0) << what << ": " << d.err;
    for (const char * w : {"Corrupt", "Premature", "Bogus", "Invalid",
             "not defined", "arning"}) {
      EXPECT_EQ(d.err.find(w), std::string::npos) << what << ": " << d.err;
    }
    EXPECT_FALSE(d.px.empty()) << what;
  };
  Spec swapped;
  swapped.td[0] = swapped.ta[0] = 1;
  swapped.td[1] = swapped.ta[1] = swapped.td[2] = swapped.ta[2] = 0;
  Spec gray;
  gray.comps = 1;
  Spec per;
  per.process = kScanPerComponent;
  Spec twelve;
  twelve.precision = 12;
  const struct {
    const char * name;
    Spec whole;
  } frames[] = {{"color", Spec()}, {"gray", gray}, {"swapped", swapped},
      {"per_component", per}, {"twelve", twelve}};
  std::vector<Bytes> complete; // djpeg's samples of each complete frame
  for (const auto & f : frames) {
    const Djpeg whole = djpeg(build(f.whole).file, std::string(f.name) + "_whole");
    clean(whole, std::string(f.name) + " whole");
    complete.push_back(whole.px);
    std::vector<std::pair<std::string, Spec>> damaged = {
        {"none", no_dht(f.whole)}};
    for (unsigned c = 0; c < 2; c++) {
      for (unsigned n = 0; n < (f.whole.comps == 3 ? 2u : 1u); n++) {
        damaged.push_back({std::string("no_") + (c ? "ac" : "dc") +
                std::to_string(n),
            without(f.whole, c, n)});
      }
    }
    for (const auto & d : damaged) {
      const std::string tag = std::string(f.name) + "_" + d.first;
      const Djpeg r = djpeg(build(d.second).file, tag);
      clean(r, tag);
      EXPECT_EQ(r.px, whole.px) << tag << ": djpeg reads the complete stream's samples";
      const Read ours = read(build(d.second).file);
      EXPECT_EQ(ours.decode, GIMG_OK) << tag << ": and so does this library";
      EXPECT_EQ(ours.px, read(build(f.whole).file).px) << tag;
    }
  }
  {
    Spec two;
    two.td[0] = 2;
    const Djpeg r = djpeg(build(two).file, "table_two_none");
    EXPECT_NE(r.status, 0);
    EXPECT_NE(r.err.find("Huffman table 0x02 was not defined"), std::string::npos)
        << r.err;
  }
  {
    Spec p;
    p.process = kProgressive;
    const Djpeg r = djpeg(build(no_dht(p)).file, "progressive_none");
    EXPECT_NE(r.status, 0) << "djpeg makes no recovery in a progressive frame";
    EXPECT_NE(r.err.find("was not defined"), std::string::npos) << r.err;
    EXPECT_EQ(read(build(no_dht(p)).file).decode, GIMG_OK) << "this library does";
  }
  {
    Lossless s;
    s.comps = 1;
    const Djpeg whole = djpeg(lossless_by_hand(s), "lossless_whole");
    clean(whole, "lossless, complete");
    EXPECT_EQ(whole.px, read(lossless_by_hand(s)).px) << "coded right";
    for (Where where : {kNone, kLate}) {
      s.where = where;
      const Djpeg r = djpeg(lossless_by_hand(s),
          where == kNone ? "lossless_none" : "lossless_late");
      EXPECT_NE(r.status, 0);
      EXPECT_NE(r.err.find("was not defined"), std::string::npos) << r.err;
    }
  }
  // Another AC table 0 (the same codes) defined only after the scan: djpeg
  // reads Annex K's, and so does this library.
  for (size_t i = 0; i < complete.size(); i++) {
    const auto & f = frames[i];
    if (std::string(f.name) == "swapped") {
      continue; // its AC table 0 is the chrominance's, which codes neither symbol
    }
    Spec late = f.whole;
    late.where[1][0] = kLate;
    late.late_table[1][0] = &kK5x;
    const std::string tag = std::string(f.name) + "_late";
    const Djpeg r = djpeg(build(late).file, tag);
    EXPECT_EQ(r.status, 0) << tag << ": " << r.err;
    EXPECT_FALSE(r.px.empty()) << tag;
    EXPECT_EQ(r.px, complete[i]) << tag << ": djpeg does not use the later one";
    const Read ours = read(build(late).file);
    EXPECT_EQ(ours.decode, GIMG_OK) << tag;
    EXPECT_EQ(ours.px, read(build(f.whole).file).px) << tag << ": nor do we";
    Spec installed = f.whole;
    installed.coded[1][0] = &kK5x;
    installed.where[1][0] = kLate;
    Spec none = without(installed, 1, 0);
    const Djpeg coded = djpeg(build(installed).file, tag + "_coded");
    const Djpeg bare = djpeg(build(none).file, tag + "_coded_removed");
    EXPECT_NE(coded.px, complete[i]) << tag << ": data coded with the late table";
    EXPECT_EQ(coded.px, bare.px) << tag << ": reads as with no DHT";
    EXPECT_EQ(read(build(installed).file).px, read(build(none).file).px) << tag;
  }
  {
    Spec two;
    two.td[0] = 2;
    two.where[0][2] = kLate;
    const Djpeg r = djpeg(build(two).file, "table_two_late");
    EXPECT_NE(r.status, 0);
    EXPECT_NE(r.err.find("Huffman table 0x02 was not defined"), std::string::npos)
        << r.err;
    EXPECT_EQ(read(build(two).file).decode, GIMG_OK);
  }
  {
    // What the supplier wrote reads in djpeg as the stream it was cut from.
    unsigned char * o = nullptr;
    size_t n = 0;
    bool supplied = false;
    const Bytes in = build(no_dht(Spec())).file;
    ASSERT_EQ(gimg_jpeg_supply_tables(nullptr, in.data(), in.size(), &o, &n,
                  &supplied),
        GIMG_OK);
    const Bytes out(o, o + n);
    gimg_allocator_default()->free_fn(gimg_allocator_default()->ctx, o);
    const Djpeg r = djpeg(out, "supplied");
    clean(r, "supplied");
    EXPECT_EQ(r.px, djpeg(build(Spec()).file, "supplied_whole").px);
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
