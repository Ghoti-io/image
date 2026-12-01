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
 * jpeg_requantized PER_SCAN on color, interleaved, subsampled, 12-bit and
 * successive-approximation progressive frames.
 *
 * Every file is built here from stated quantized coefficients (T.81 Annex G,
 * flat Huffman codes), with quantization tables redefined between the scans.
 * For each reading of such a file there is the same picture as a file nothing
 * is wrong with: the dequantized coefficients that reading gives, over tables
 * of ones. So no inverse DCT or color conversion is under test.
 *
 * ffmpeg 7.1.5 was asked about files of these shapes as a black box (its own
 * decode of the changed file against its own decode of each table-of-ones
 * file) and reads every one as PER_SCAN does: gray, YCbCr 4:4:4, 4:2:2, 4:2:0,
 * 4:4:0 and 4:1:1, RGB, CMYK and YCCK, at 8 and 12 bits, with 8- and 16-bit
 * table elements, interleaved DC scans, restart intervals and up to three
 * bit positions. It refuses arithmetic coding and the differential frames of a
 * hierarchical sequence, so no reference reads PER_SCAN for those.
 */

#include <cstdint>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;
using Table = std::vector<int>;          // 64 entries, in zigzag order.
using Tables = std::map<int, Table>;     // By destination.
using Block = std::vector<int>;          // 64 coefficients, in zigzag order.
using Planes = std::vector<std::vector<Block>>; // By component, then block.

void add(Bytes & b, const Bytes & more) {
  b.insert(b.end(), more.begin(), more.end());
}

void segment(Bytes & f, uint8_t marker, const Bytes & body) {
  add(f,
      {0xFF, marker, (uint8_t)((body.size() + 2) >> 8),
          (uint8_t)(body.size() + 2)});
  add(f, body);
}

void dqt(Bytes & f, int tq, const Table & t, bool wide) {
  Bytes body = {(uint8_t)(((wide ? 1 : 0) << 4) | tq)};
  for (int v : t) {
    if (wide) {
      body.push_back((uint8_t)(v >> 8));
    }
    body.push_back((uint8_t)v);
  }
  segment(f, 0xDB, body);
}

// DC categories 0..15 as five-bit codes; the AC symbols as eight-bit ones.
std::vector<int> ac_symbols() {
  std::vector<int> s = {0x00, 0xF0};
  for (int run = 0; run < 16; run++) {
    for (int size = 1; size < 15; size++) {
      s.push_back((run << 4) | size);
    }
  }
  return s;
}

void huffman_tables(Bytes & f) {
  const std::vector<int> ac = ac_symbols();
  Bytes dc_body(17, 0), ac_body(17, 0);
  dc_body[5] = 16;
  for (int i = 0; i < 16; i++) {
    dc_body.push_back((uint8_t)i);
  }
  ac_body[0] = 0x10;
  ac_body[8] = (uint8_t)ac.size();
  for (int v : ac) {
    ac_body.push_back((uint8_t)v);
  }
  segment(f, 0xC4, dc_body);
  segment(f, 0xC4, ac_body);
}

struct Bits {
  Bytes out;
  unsigned acc = 0;
  int n = 0;
  void put(unsigned v, int count) {
    for (int i = count - 1; i >= 0; i--) {
      acc = (acc << 1) | ((v >> i) & 1u);
      if (++n == 8) {
        out.push_back((uint8_t)acc);
        if (acc == 0xFF) {
          out.push_back(0);
        }
        acc = 0;
        n = 0;
      }
    }
  }
  void flush() {
    while (n != 0) {
      put(1, 1);
    }
  }
  static int category(int v) {
    int c = 0;
    for (unsigned a = (unsigned)(v < 0 ? -v : v); a != 0; a >>= 1) {
      c++;
    }
    return c;
  }
  void value(int v) {
    const int c = category(v);
    put((unsigned)(v >= 0 ? v : v + (1 << c) - 1), c);
  }
  void dc(int diff) {
    put((unsigned)category(diff), 5);
    value(diff);
  }
  void ac(int symbol) {
    static const std::vector<int> symbols = ac_symbols();
    for (size_t i = 0; i < symbols.size(); i++) {
      if (symbols[i] == symbol) {
        put((unsigned)i, 8);
        return;
      }
    }
    ADD_FAILURE() << "no code for " << symbol;
  }
};

struct Component {
  int id, h, v, tq;
};

struct Frame {
  int width, height;
  std::vector<Component> comps;
  int precision = 8;
  int adobe = -1; ///< An APP14 transform, or none.

  int h_max() const {
    int m = 1;
    for (const Component & c : comps) {
      m = c.h > m ? c.h : m;
    }
    return m;
  }
  int v_max() const {
    int m = 1;
    for (const Component & c : comps) {
      m = c.v > m ? c.v : m;
    }
    return m;
  }
  static int up(int a, int b) {
    return (a + b - 1) / b;
  }
  /** The blocks holding samples of a component (A.2.2). */
  int real_x(size_t c) const {
    return up(up(width * comps[c].h, h_max()), 8);
  }
  int real_y(size_t c) const {
    return up(up(height * comps[c].v, v_max()), 8);
  }
  /** The blocks an interleaved scan walks (A.2.3). */
  int grid_x(size_t c) const {
    return comps.size() == 1 ? real_x(c)
                             : up(width, 8 * h_max()) * comps[c].h;
  }
  int grid_y(size_t c) const {
    return comps.size() == 1 ? real_y(c)
                             : up(height, 8 * v_max()) * comps[c].v;
  }
};

struct Scan {
  std::vector<int> comps;
  int ss, se, ah, al;
  Tables changes; ///< Defined just ahead of this scan.
};

/** The data units of a scan in coding order: (component, block), with a
 * component of -1 where a restart interval ends. */
std::vector<std::pair<int, int>> units(
    const Frame & f, const Scan & s, int restart) {
  std::vector<std::vector<std::pair<int, int>>> mcus;
  if (s.comps.size() == 1) {
    const int c = s.comps[0];
    for (int y = 0; y < f.real_y((size_t)c); y++) {
      for (int x = 0; x < f.real_x((size_t)c); x++) {
        mcus.push_back({{c, y * f.grid_x((size_t)c) + x}});
      }
    }
  }
  else {
    for (int my = 0; my < Frame::up(f.height, 8 * f.v_max()); my++) {
      for (int mx = 0; mx < Frame::up(f.width, 8 * f.h_max()); mx++) {
        std::vector<std::pair<int, int>> m;
        for (int c : s.comps) {
          const Component & k = f.comps[(size_t)c];
          for (int v = 0; v < k.v; v++) {
            for (int h = 0; h < k.h; h++) {
              m.push_back({c,
                  (my * k.v + v) * f.grid_x((size_t)c) + mx * k.h + h});
            }
          }
        }
        mcus.push_back(m);
      }
    }
  }
  std::vector<std::pair<int, int>> out;
  for (size_t i = 0; i < mcus.size(); i++) {
    if (restart != 0 && i != 0 && i % (size_t)restart == 0) {
      out.push_back({-1, 0});
    }
    out.insert(out.end(), mcus[i].begin(), mcus[i].end());
  }
  return out;
}

/** What is known of coefficient @p k once its bit @p al has been coded
 * (G.1.2: DC by an arithmetic shift, AC by magnitude). */
int known(int v, int k, int al) {
  if (k == 0) {
    return (v >> al) * (1 << al);
  }
  const int m = ((v < 0 ? -v : v) >> al) * (1 << al);
  return v < 0 ? -m : m;
}

Bytes scan_data(const Frame & f, const Planes & coef, const Scan & s,
    int restart) {
  Bits b;
  std::map<int, int> pred;
  int next_restart = 0;
  for (const auto & u : units(f, s, restart)) {
    if (u.first < 0) {
      b.flush();
      add(b.out, {0xFF, (uint8_t)(0xD0 + next_restart)});
      next_restart = (next_restart + 1) % 8;
      pred.clear();
      continue;
    }
    const Block & block = coef[(size_t)u.first][(size_t)u.second];
    if (s.ss == 0) {
      if (s.ah == 0) {
        const int v = block[0] >> s.al;
        b.dc(v - pred[u.first]);
        pred[u.first] = v;
      }
      else {
        b.put((unsigned)(block[0] >> s.al) & 1u, 1);
      }
    }
    if (s.se == 0) {
      continue;
    }
    const int low = s.ss > 1 ? s.ss : 1;
    auto magnitude = [&](int k) {
      return (block[(size_t)k] < 0 ? -block[(size_t)k] : block[(size_t)k]) >>
          s.al;
    };
    int run = 0;
    if (s.ah == 0) {
      for (int k = low; k <= s.se; k++) {
        const int m = magnitude(k);
        if (m == 0) {
          run++;
          continue;
        }
        for (; run > 15; run -= 16) {
          b.ac(0xF0);
        }
        const int v = block[(size_t)k] < 0 ? -m : m;
        b.ac((run << 4) | Bits::category(v));
        b.value(v);
        run = 0;
      }
      if (run != 0) {
        b.ac(0);
      }
      continue;
    }
    // G.1.2.3.
    int last_new = 0;
    for (int k = low; k <= s.se; k++) {
      if (magnitude(k) == 1) {
        last_new = k;
      }
    }
    std::vector<int> corrections;
    auto put_corrections = [&]() {
      for (int bit : corrections) {
        b.put((unsigned)bit, 1);
      }
      corrections.clear();
    };
    for (int k = low; k <= s.se; k++) {
      const int m = magnitude(k);
      if (m > 1) {
        corrections.push_back(m & 1);
        continue;
      }
      if (m == 0) {
        if (++run == 16 && k < last_new) {
          b.ac(0xF0);
          put_corrections();
          run = 0;
        }
        continue;
      }
      b.ac((run << 4) | 1);
      b.put(block[(size_t)k] > 0 ? 1u : 0u, 1);
      put_corrections();
      run = 0;
    }
    if (run != 0 || !corrections.empty()) {
      b.ac(0);
      put_corrections();
    }
  }
  b.flush();
  return b.out;
}

Bytes jpeg(const Frame & f, const Planes & coef, const std::vector<Scan> & script,
    const Tables & tables, int restart, bool wide) {
  Bytes out = {0xFF, 0xD8};
  if (f.adobe >= 0) {
    segment(out, 0xEE,
        {'A', 'd', 'o', 'b', 'e', 0, 100, 0, 0, 0, 0, (uint8_t)f.adobe});
  }
  for (const auto & t : tables) {
    dqt(out, t.first, t.second, wide);
  }
  Bytes sof = {(uint8_t)f.precision, (uint8_t)(f.height >> 8),
      (uint8_t)f.height, (uint8_t)(f.width >> 8), (uint8_t)f.width,
      (uint8_t)f.comps.size()};
  for (const Component & c : f.comps) {
    add(sof, {(uint8_t)c.id, (uint8_t)((c.h << 4) | c.v), (uint8_t)c.tq});
  }
  segment(out, 0xC2, sof);
  huffman_tables(out);
  if (restart != 0) {
    segment(out, 0xDD, {(uint8_t)(restart >> 8), (uint8_t)restart});
  }
  for (const Scan & s : script) {
    for (const auto & t : s.changes) {
      dqt(out, t.first, t.second, wide);
    }
    Bytes head = {(uint8_t)s.comps.size()};
    for (int c : s.comps) {
      add(head, {(uint8_t)f.comps[(size_t)c].id, 0});
    }
    add(head,
        {(uint8_t)s.ss, (uint8_t)s.se, (uint8_t)((s.ah << 4) | s.al)});
    segment(out, 0xDA, head);
    add(out, scan_data(f, coef, s, restart));
  }
  add(out, {0xFF, 0xD9});
  return out;
}

enum Reading { kFirst, kLast, kPerScan };

/** The dequantized coefficients @p reading gives. */
Planes dequantized(const Frame & f, const Planes & coef,
    const std::vector<Scan> & script, Tables tables, Reading reading) {
  Planes per = coef, seen = coef;
  for (size_t c = 0; c < coef.size(); c++) {
    for (size_t i = 0; i < coef[c].size(); i++) {
      per[c][i].assign(64, 0);
      seen[c][i].assign(64, 0);
    }
  }
  std::map<int, Table> first, last;
  for (const Scan & s : script) {
    for (const auto & t : s.changes) {
      tables[t.first] = t.second;
    }
    for (int c : s.comps) {
      const Table & t = tables[f.comps[(size_t)c].tq];
      first.emplace(c, t);
      last[c] = t;
    }
    for (const auto & u : units(f, s, 0)) {
      const size_t c = (size_t)u.first, i = (size_t)u.second;
      for (int k = s.ss; k <= s.se; k++) {
        const int now = known(coef[c][i][(size_t)k], k, s.al);
        per[c][i][(size_t)k] += (now - seen[c][i][(size_t)k]) *
            tables[f.comps[c].tq][(size_t)k];
        seen[c][i][(size_t)k] = now;
      }
    }
  }
  if (reading == kPerScan) {
    return per;
  }
  Planes out = coef;
  for (size_t c = 0; c < coef.size(); c++) {
    const Table & t = reading == kFirst ? first[(int)c] : last[(int)c];
    for (Block & b : out[c]) {
      for (size_t k = 0; k < 64; k++) {
        b[k] *= t[k];
      }
    }
  }
  return out;
}

/** The same script over tables of ones, with nothing changed. */
Bytes plain(const Frame & f, const Planes & values, std::vector<Scan> script,
    const Tables & tables) {
  Tables ones;
  for (const auto & t : tables) {
    ones[t.first] = Table(64, 1);
  }
  for (Scan & s : script) {
    s.changes.clear();
  }
  return jpeg(f, values, script, ones, 0, false);
}

uint32_t next(uint32_t & x) {
  x = x * 1664525u + 1013904223u;
  return x >> 16;
}

Table table(uint32_t & x, int low, int high) {
  Table t;
  for (int i = 0; i < 64; i++) {
    t.push_back(low + (int)(next(x) % (uint32_t)(high - low + 1)));
  }
  return t;
}

Planes coefficients(const Frame & f, uint32_t & x, int most) {
  Planes out;
  for (size_t c = 0; c < f.comps.size(); c++) {
    std::vector<Block> blocks;
    for (int i = 0; i < f.grid_x(c) * f.grid_y(c); i++) {
      Block b(64, 0);
      auto value = [&](int limit) {
        return (int)(next(x) % (uint32_t)(2 * limit + 1)) - limit;
      };
      for (int k : {0, 1, 2, 3}) {
        b[(size_t)k] = value(most);
      }
      for (int k : {5, 9, 14}) {
        b[(size_t)k] = value(most / 3);
      }
      if (next(x) % 4 == 0) {
        b[40] = next(x) % 2 ? 2 : -1; // Past a run of sixteen zeros.
      }
      blocks.push_back(b);
    }
    out.push_back(blocks);
  }
  return out;
}

/** The scripts: one with a DC refinement and two spectral bands; the two
 * chroma interleaved apart from luma; three bit positions. */
std::vector<Scan> script(const std::string & kind, int n) {
  std::vector<int> all;
  for (int c = 0; c < n; c++) {
    all.push_back(c);
  }
  std::vector<Scan> s;
  auto each = [&](int ss, int se, int ah, int al) {
    for (int c = 0; c < n; c++) {
      s.push_back({{c}, ss, se, ah, al, {}});
    }
  };
  if (kind == "bands") {
    s.push_back({all, 0, 0, 0, 1, {}});
    each(1, 5, 0, 1);
    each(6, 63, 0, 0);
    s.push_back({all, 0, 0, 1, 0, {}});
    each(1, 5, 1, 0);
  }
  else if (kind == "pairs") {
    s.push_back({{0}, 0, 0, 0, 1, {}});
    s.push_back({{1, 2}, 0, 0, 0, 1, {}});
    each(1, 63, 0, 1);
    s.push_back({{1, 2}, 0, 0, 1, 0, {}});
    s.push_back({{0}, 0, 0, 1, 0, {}});
    each(1, 63, 1, 0);
  }
  else {
    s.push_back({all, 0, 0, 0, 2, {}});
    each(1, 9, 0, 2);
    each(1, 9, 2, 1);
    s.push_back({all, 0, 0, 2, 1, {}});
    each(10, 63, 0, 1);
    each(1, 9, 1, 0);
    s.push_back({all, 0, 0, 1, 0, {}});
    each(10, 63, 1, 0);
  }
  return s;
}

struct Decoded {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  Bytes pixels;
};

Decoded decode(const Bytes & file, uint8_t requantized, bool strict) {
  Decoded out;
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory(file.data(), file.size(), &s) != GIMG_OK) {
    return out;
  }
  GIMG_Doc * doc = nullptr;
  out.result = gimg_doc_load(s, nullptr, nullptr, &doc);
  gimg_stream_destroy(s);
  if (out.result != GIMG_OK) {
    return out;
  }
  GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
  o.jpeg_requantized = requantized;
  o.strict = strict ? 1 : 0;
  GIMG_Raster * r = nullptr;
  out.result = gimg_item_decode(gimg_doc_item(doc, 0), &o, &r);
  if (r) {
    const size_t row = gimg_raster_stride_bytes(r);
    const uint8_t * p = (const uint8_t *)gimg_raster_pixels_const(r);
    out.pixels.assign(p, p + row * gimg_raster_height(r));
    gimg_raster_destroy(r);
  }
  gimg_doc_destroy(doc);
  return out;
}

struct Shape {
  const char * name;
  Frame frame;
  bool wide = false; ///< Sixteen-bit table elements.
};

std::vector<Shape> shapes() {
  auto gray = [](int w, int h, int p) {
    return Frame{w, h, {{1, 1, 1, 0}}, p, -1};
  };
  auto ycc = [](int w, int h, int hs, int vs, int p, int cb = 1, int cr = 1) {
    return Frame{w, h, {{1, hs, vs, 0}, {2, 1, 1, cb}, {3, 1, 1, cr}}, p, -1};
  };
  return {{"gray", gray(21, 13, 8)}, {"gray 12-bit", gray(16, 8, 12)},
      {"gray 12-bit, wide tables", gray(16, 8, 12), true},
      {"4:4:4", ycc(16, 16, 1, 1, 8)}, {"4:2:2", ycc(32, 16, 2, 1, 8)},
      {"4:2:0 with part MCUs", ycc(21, 13, 2, 2, 8)},
      {"4:4:0", ycc(16, 32, 1, 2, 8)}, {"4:1:1", ycc(32, 8, 4, 1, 8)},
      {"4:2:0, one table", ycc(32, 32, 2, 2, 8, 0, 0)},
      {"4:2:0, three tables", ycc(32, 32, 2, 2, 8, 1, 2)},
      {"RGB",
          Frame{16, 16, {{82, 1, 1, 0}, {71, 1, 1, 1}, {66, 1, 1, 1}}, 8, 0}},
      {"CMYK",
          Frame{16, 16,
              {{1, 1, 1, 0}, {2, 1, 1, 0}, {3, 1, 1, 1}, {4, 1, 1, 1}}, 8, 0}},
      {"YCCK",
          Frame{16, 16,
              {{1, 2, 2, 0}, {2, 1, 1, 1}, {3, 1, 1, 1}, {4, 2, 2, 0}}, 8, 2}},
      {"4:4:4 12-bit", ycc(16, 16, 1, 1, 12)},
      {"4:2:0 12-bit", ycc(32, 32, 2, 2, 12)},
      {"4:2:2 12-bit, wide tables", ycc(32, 16, 2, 1, 12), true}};
}

} // namespace

TEST(JpegPerScan, EveryShapeFfmpegReadsIsReadItsWay) {
  uint32_t seed = 7;
  for (const Shape & shape : shapes()) {
    const Frame & f = shape.frame;
    const int n = (int)f.comps.size();
    const int low = shape.wide ? 256 : 8;
    const int high = shape.wide ? 300 : 20;
    for (const char * kind : {"bands", "pairs", "three bits"}) {
      if (std::string(kind) == "pairs" && n != 3) {
        continue;
      }
      for (int restart : {0, 3}) {
        SCOPED_TRACE(std::string(shape.name) + ", " + kind + ", restart " +
            std::to_string(restart));
        Tables tables;
        for (const Component & c : f.comps) {
          tables[c.tq] = table(seed, low, high);
        }
        std::vector<Scan> s = script(kind, n);
        for (size_t i = 1; i < s.size(); i++) {
          for (const auto & t : tables) {
            s[i].changes[t.first] = table(seed, low, high);
          }
        }
        const Planes coef = coefficients(f, seed, 21);
        const Bytes file = jpeg(f, coef, s, tables, restart, shape.wide);
        std::map<int, Bytes> read;
        for (const auto & r :
            {std::pair<Reading, uint8_t>{kFirst, GIMG_JPEG_REQUANTIZED_FIRST},
                {kLast, GIMG_JPEG_REQUANTIZED_LAST},
                {kPerScan, GIMG_JPEG_REQUANTIZED_PER_SCAN}}) {
          const Decoded want = decode(
              plain(f, dequantized(f, coef, s, tables, r.first), s, tables),
              GIMG_JPEG_REQUANTIZED_FIRST, true);
          ASSERT_EQ(want.result, GIMG_OK) << "control";
          const Decoded got = decode(file, r.second, false);
          ASSERT_EQ(got.result, GIMG_OK);
          EXPECT_EQ(got.pixels, want.pixels) << "reading " << (int)r.second;
          read[r.first] = got.pixels;
        }
        // The file separates the three, and is damage.
        EXPECT_NE(read[kPerScan], read[kFirst]);
        EXPECT_NE(read[kPerScan], read[kLast]);
        EXPECT_EQ(decode(file, GIMG_JPEG_REQUANTIZED_PER_SCAN, true).result,
            GIMG_ERR_CORRUPT);
      }
    }
  }
}

/** One table redefined between two components' scans: for the component whose
 * own scans straddle it, and no other, the readings differ. */
TEST(JpegPerScan, ATableChangedBetweenOtherComponentsScansIsPerComponent) {
  uint32_t seed = 11;
  const Frame f{16, 16, {{1, 1, 1, 0}, {2, 1, 1, 1}, {3, 1, 1, 1}}, 8, -1};
  const Tables tables = {{0, table(seed, 8, 20)}, {1, table(seed, 8, 20)}};
  std::vector<Scan> s = script("bands", 3);
  s[2].changes[1] = table(seed, 21, 40); // Between Y's and Cb's first AC.
  const Planes coef = coefficients(f, seed, 9);
  const Decoded got = decode(jpeg(f, coef, s, tables, 0, false),
      GIMG_JPEG_REQUANTIZED_PER_SCAN, false);
  ASSERT_EQ(got.result, GIMG_OK);
  const Decoded want = decode(
      plain(f, dequantized(f, coef, s, tables, kPerScan), s, tables),
      GIMG_JPEG_REQUANTIZED_FIRST, true);
  ASSERT_EQ(want.result, GIMG_OK);
  EXPECT_EQ(got.pixels, want.pixels);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
