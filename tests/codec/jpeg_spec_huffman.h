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
 * The Huffman side of the tests that write JPEG frames from T.81 itself
 * (test_jpeg_dct12_spec.cpp, test_jpeg_hier_spec.cpp): Annex C's code
 * construction, a table built for exactly the symbols a scan uses, the bit
 * writer of F.1.2.3 with its byte stuffing, and the symbols of F.1.2.1 and
 * F.1.2.2 for one block.
 */

#ifndef GIMG_TESTS_CODEC_JPEG_SPEC_HUFFMAN_H
#define GIMG_TESTS_CODEC_JPEG_SPEC_HUFFMAN_H

#include <cstdint>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "jpeg_spec_common.h"

namespace jpeg_spec {

/** Annex C: the codes of a table given BITS (codes of each length) and
 * HUFFVAL, as (length, code) per value. */
inline std::map<int, std::pair<int, uint32_t>> codes_of(const int bits[16],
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

inline Table table_for(const std::set<int> & used) {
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
inline int category(int v) {
  int m = v < 0 ? -v : v, s = 0;
  while (m) { s++; m >>= 1; }
  return s;
}

/** The low bits that follow a category: v, or v - 1 for a negative v. */
inline uint32_t extra(int v, int s) {
  return (uint32_t)(v >= 0 ? v : v + (1 << s) - 1) & ((1u << s) - 1u);
}

/** One block's Huffman symbols, as (dc or ac, symbol, extra, extra length). */
struct Sym {
  bool ac;
  int symbol;
  uint32_t bits;
  int len;
};

inline void block_symbols(const int * blk, int pred, std::vector<Sym> * out) {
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

} // namespace jpeg_spec

#endif // GIMG_TESTS_CODEC_JPEG_SPEC_HUFFMAN_H
