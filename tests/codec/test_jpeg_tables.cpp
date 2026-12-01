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
 * Which quantization table a component is dequantized with.
 *
 * T.81 B.2.1 lets table segments stand ahead of a frame header and ahead of
 * every scan header; B.2.4 has a definition serve "the remaining scans"; B.2.2
 * has a component's table installed by the time its scan is decoded and left
 * alone "until all scans containing Ci have been completed"; B.3.1 gives a
 * hierarchical frame the same structure. So each component takes what its
 * destination holds at its own scan, in every frame.
 *
 * Every file is built here byte by byte, with flat 4-bit Huffman codes. An
 * expected picture is either the same coefficients in a plain file with its
 * tables in front (so no IDCT is being tested), or, for DC-only blocks, the
 * value T.81 gives by hand: 128 + DC * Q0 / 8. djpeg (libjpeg-turbo 3.0.4's
 * djpeg-static) reads the non-hierarchical files as a black box; no decoder
 * at hand reads a hierarchical one.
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
#include <initializer_list>
#include <sstream>
#include <string>
#include <vector>

#include "../../src/codec/jpeg/jpeg_internal.h"
#include "../oracle_gate.h"

namespace {

using Bytes = std::vector<uint8_t>;

Bytes operator+(Bytes a, const Bytes & b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

Bytes seg(uint8_t marker, const Bytes & p) {
  Bytes b = {0xFF, marker, (uint8_t)((p.size() + 2) >> 8),
      (uint8_t)((p.size() + 2) & 0xFF)};
  return b + p;
}

/** A table: @p dc for the DC coefficient, @p ac for the other 63. */
struct Q {
  uint16_t dc, ac;
};
const Q kA = {8, 10};
const Q kB = {24, 30};
const Q kC = {40, 4};

Bytes dqt(unsigned tq, Q q, unsigned pq = 0) {
  Bytes p = {(uint8_t)((pq << 4) | tq)};
  for (int i = 0; i < 64; i++) {
    const uint16_t v = i == 0 ? q.dc : q.ac;
    if (pq) {
      p.push_back((uint8_t)(v >> 8));
    }
    p.push_back((uint8_t)v);
  }
  return seg(0xDB, p);
}

// Every code four bits: DC categories 0..11, and the AC symbols used here.
const Bytes kDcSyms = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
const Bytes kAcSyms = {0x00, 0x01, 0x02, 0x03, 0x11, 0x21};

Bytes dht(unsigned tc, unsigned th, const Bytes & syms) {
  Bytes p = {(uint8_t)((tc << 4) | th), 0, 0, 0, (uint8_t)syms.size()};
  p.resize(17, 0);
  return seg(0xC4, p + syms);
}
const Bytes kHuff = dht(0, 0, kDcSyms) + dht(1, 0, kAcSyms);

struct Bits {
  std::vector<int> b;
  void put(unsigned v, unsigned n) {
    for (unsigned i = n; i-- > 0;) {
      b.push_back((v >> i) & 1u);
    }
  }
  void code(const Bytes & syms, uint8_t s) {
    for (size_t i = 0; i < syms.size(); i++) {
      if (syms[i] == s) {
        put((unsigned)i, 4);
        return;
      }
    }
    ADD_FAILURE() << "no code for " << (int)s;
  }
  static unsigned category(int v) {
    unsigned n = 0;
    for (unsigned a = (unsigned)(v < 0 ? -v : v); a; a >>= 1) {
      n++;
    }
    return n;
  }
  void value(int v) {
    const unsigned n = category(v);
    if (n) {
      put((unsigned)(v >= 0 ? v : v + (1 << n) - 1), n);
    }
  }
  void dc(int diff) {
    code(kDcSyms, (uint8_t)category(diff));
    value(diff);
  }
  /** Coefficients 1 and 2, then end of block. */
  void ac(int one, int two) {
    for (int v : {one, two}) {
      if (v) {
        code(kAcSyms, (uint8_t)category(v));
        value(v);
      }
    }
    code(kAcSyms, 0x00);
  }
  Bytes done() {
    while (b.size() % 8) {
      b.push_back(1);
    }
    Bytes out;
    for (size_t i = 0; i < b.size(); i += 8) {
      unsigned x = 0;
      for (int k = 0; k < 8; k++) {
        x = (x << 1) | (unsigned)b[i + (size_t)k];
      }
      out.push_back((uint8_t)x);
      if (x == 0xFF) {
        out.push_back(0);
      }
    }
    return out;
  }
};

/** One 8x8 block of one component: DC, and coefficients 1 and 2. */
struct Block {
  int dc, one, two;
};
const Block kBlock = {5, 3, -2};
const Block kChroma = {8, 3, -2};

Bytes frame_header(uint8_t marker, unsigned ncomp,
    std::initializer_list<unsigned> tq, unsigned precision = 8) {
  Bytes p = {(uint8_t)precision, 0, 8, 0, 8, (uint8_t)ncomp};
  auto t = tq.begin();
  for (unsigned c = 0; c < ncomp; c++) {
    p.push_back((uint8_t)(c + 1));
    p.push_back(0x11);
    p.push_back((uint8_t)(marker == 0xDE ? 0 : *t++));
  }
  return seg(marker, p);
}

Bytes sos(unsigned id, unsigned ss = 0, unsigned se = 63, unsigned ahal = 0) {
  return seg(0xDA,
      {1, (uint8_t)id, 0x00, (uint8_t)ss, (uint8_t)se, (uint8_t)ahal});
}

Bytes seq_scan(unsigned id, Block k) {
  Bits b;
  b.dc(k.dc);
  b.ac(k.one, k.two);
  return sos(id) + b.done();
}
Bytes dc_scan(unsigned id, Block k) {
  Bits b;
  b.dc(k.dc);
  return sos(id, 0, 0) + b.done();
}
Bytes ac_scan(unsigned id, Block k) {
  Bits b;
  b.ac(k.one, k.two);
  return sos(id, 1, 63) + b.done();
}

const Bytes kSoi = {0xFF, 0xD8};
const Bytes kEoi = {0xFF, 0xD9};

/** A one-component frame, as the file it is or as the only frame of a
 * hierarchical sequence, with room for segments at each legal place. */
struct Gray {
  bool progressive = false;
  bool hierarchical = false;
  unsigned precision = 8;
  Bytes front;   ///< After SOI.
  Bytes dhp_sof; ///< Between DHP and the frame header.
  Bytes sof_sos; ///< Between the frame header and the first scan header.
  Bytes between; ///< Between the two scans of a progressive frame.
  Bytes tail;    ///< After the last scan.
};

Bytes gray(const Gray & g) {
  const uint8_t sof =
      g.progressive ? 0xC2 : g.precision == 8 ? 0xC0 : 0xC1;
  Bytes f = kSoi + g.front;
  if (g.hierarchical) {
    f = f + frame_header(0xDE, 1, {0}, g.precision) + g.dhp_sof;
  }
  f = f + frame_header(sof, 1, {0}, g.precision) + g.sof_sos + kHuff;
  if (g.progressive) {
    f = f + dc_scan(1, kBlock) + g.between + ac_scan(1, kBlock);
  }
  else {
    f = f + seq_scan(1, kBlock);
  }
  return f + g.tail + kEoi;
}

/** The plain file a table reads as: @p q in front of an ordinary frame. */
Bytes plain(Q q, bool progressive = false, unsigned precision = 8) {
  Gray g;
  g.progressive = progressive;
  g.precision = precision;
  g.front = dqt(0, q);
  return gray(g);
}

struct Read {
  GIMG_Result load = GIMG_ERR_INTERNAL;
  GIMG_Result decode = GIMG_ERR_INTERNAL;
  Bytes px;
  std::vector<std::string> said;
  std::vector<GIMG_Diagnostic> diags;
};

Read read(const Bytes & file, bool strict = false,
    unsigned requantized = GIMG_JPEG_REQUANTIZED_FIRST) {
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
  o.jpeg_requantized = (uint8_t)requantized;
  o.diagnostics = &dd;
  GIMG_Raster * r = nullptr;
  d.decode = gimg_item_decode(gimg_doc_item(doc, 0), &o, &r);
  if (r) {
    const GIMG_Pixel_Format * fmt = gimg_raster_format(r);
    const size_t row = (size_t)gimg_raster_width(r) * fmt->channel_count *
        (gimg_pixel_format_channel_bits(fmt, 0) / 8u);
    const uint8_t * p = (const uint8_t *)gimg_raster_pixels(r);
    for (uint32_t y = 0; y < gimg_raster_height(r); y++) {
      const uint8_t * at = p + y * gimg_raster_stride_bytes(r);
      d.px.insert(d.px.end(), at, at + row);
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

/** The pixels of a file nothing is wrong with, read under strict. */
Bytes clean(const Bytes & file) {
  const Read r = read(file, true);
  EXPECT_EQ(r.load, GIMG_OK);
  EXPECT_EQ(r.decode, GIMG_OK) << (r.said.empty() ? "" : r.said[0]);
  EXPECT_TRUE(r.diags.empty());
  return r.px;
}

/** @p file reads as @p want with one report holding @p words, as damage, and
 * strict refuses it. */
void damaged(const Bytes & file, const Bytes & want, const char * words,
    unsigned requantized = GIMG_JPEG_REQUANTIZED_FIRST) {
  const Read r = read(file, false, requantized);
  ASSERT_EQ(r.decode, GIMG_OK);
  EXPECT_EQ(r.px, want);
  ASSERT_EQ(r.diags.size(), 1u);
  EXPECT_EQ(r.diags[0].severity, GIMG_DIAG_WARNING);
  EXPECT_EQ(r.diags[0].cause, (uint8_t)GIMG_DIAG_CAUSE_DAMAGE);
  EXPECT_EQ(r.diags[0].chunk_or_tag_id, 0xDBu);
  EXPECT_NE(r.said[0].find(words), std::string::npos) << r.said[0];
  EXPECT_EQ(read(file, true, requantized).decode, GIMG_ERR_CORRUPT);
}

/** Three components, one scan each, all of one frame. Cb and Cr name
 * destination 1, Y destination 0. */
struct Color {
  bool progressive = false;
  bool hierarchical = false;
  Bytes front, sof_sos, y_cb, cb_cr, tail;
};

Bytes color(const Color & c) {
  Bytes f = kSoi + c.front;
  if (c.hierarchical) {
    f = f + frame_header(0xDE, 3, {});
  }
  f = f + frame_header(c.progressive ? 0xC2 : 0xC0, 3, {0, 1, 1}) + c.sof_sos +
      kHuff;
  if (c.progressive) {
    f = f + dc_scan(1, kBlock) + ac_scan(1, kBlock) + c.y_cb +
        dc_scan(2, kChroma) + ac_scan(2, kChroma) + c.cb_cr +
        dc_scan(3, kChroma) + ac_scan(3, kChroma);
  }
  else {
    f = f + seq_scan(1, kBlock) + c.y_cb + seq_scan(2, kChroma) + c.cb_cr +
        seq_scan(3, kChroma);
  }
  return f + c.tail + kEoi;
}

/** The plain three-component file where Cb and Cr have destinations of their
 * own, holding what each was to take. */
Bytes color_ref(Q cb, Q cr, bool progressive = false) {
  Bytes f = kSoi + dqt(0, kA) + dqt(1, cb) + dqt(2, cr) +
      frame_header(progressive ? 0xC2 : 0xC0, 3, {0, 1, 2}) + kHuff;
  for (unsigned c = 1; c <= 3; c++) {
    const Block k = c == 1 ? kBlock : kChroma;
    f = progressive ? f + dc_scan(c, k) + ac_scan(c, k) : f + seq_scan(c, k);
  }
  return f + kEoi;
}

} // namespace

/**
 * A table behind the frame header is as good as one ahead of it, in a
 * hierarchical frame as in any other: it replaces the one installed before,
 * or is the only one. Until 2026-12-01 a hierarchical frame took what stood
 * at its frame header, so the first gave the old table's picture without a
 * word and the second was refused.
 */
TEST(JpegTables, ATableMayStandAnywhereBeforeTheScanInEveryFrame) {
  ASSERT_NE(clean(plain(kA)), clean(plain(kB))) << "control";
  for (unsigned precision : {8u, 12u}) {
    for (bool progressive : {false, true}) {
      const Bytes want = clean(plain(kB, progressive, precision));
      for (bool hierarchical : {false, true}) {
        SCOPED_TRACE(std::to_string(precision) + " bits, progressive " +
            std::to_string(progressive) + ", hierarchical " +
            std::to_string(hierarchical));
        Gray g;
        g.precision = precision;
        g.progressive = progressive;
        g.hierarchical = hierarchical;
        Gray replaced = g;
        replaced.front = dqt(0, kA);
        replaced.sof_sos = dqt(0, kB);
        EXPECT_EQ(clean(gray(replaced)), want) << "redefined behind SOF";
        Gray only = g;
        only.sof_sos = dqt(0, kB);
        EXPECT_EQ(clean(gray(only)), want) << "defined only behind SOF";
        if (hierarchical) {
          Gray mid = g;
          mid.front = dqt(0, kA);
          mid.dhp_sof = dqt(0, kB);
          EXPECT_EQ(clean(gray(mid)), want) << "between DHP and SOF";
        }
        // After the scans that use it, a destination is free again.
        Gray after = g;
        after.front = dqt(0, kB);
        after.tail = dqt(0, kA);
        EXPECT_EQ(clean(gray(after)), want) << "redefined after the scan";
      }
    }
  }
}

/**
 * A destination redefined between the scans of different components (legal:
 * every scan of the earlier one is done) gives each what it held at its own
 * scan: sequential and progressive, ordinary frame and hierarchical one. And
 * one defined only between the first component's scan and the second's.
 */
TEST(JpegTables, EachComponentTakesTheTableInForceAtItsOwnScans) {
  for (bool progressive : {false, true}) {
    const Bytes bound = clean(color_ref(kB, kC, progressive));
    ASSERT_NE(bound, clean(color_ref(kB, kB, progressive))) << "control";
    ASSERT_NE(bound, clean(color_ref(kC, kC, progressive))) << "control";
    for (bool hierarchical : {false, true}) {
      SCOPED_TRACE(std::to_string(progressive) + std::to_string(hierarchical));
      Color c;
      c.progressive = progressive;
      c.hierarchical = hierarchical;
      c.front = dqt(0, kA) + dqt(1, kB);
      c.cb_cr = dqt(1, kC);
      EXPECT_EQ(clean(color(c)), bound);
      Color late = c;
      late.front = dqt(0, kA);
      late.y_cb = dqt(1, kB);
      EXPECT_EQ(clean(color(late)), bound) << "installed just in time";
    }
  }
}

/**
 * Two frames of a hierarchical sequence, DC-only, so the picture is by hand:
 * the first gives 128 + 4 * Q1 / 8, the second adds 3 * Q2 / 8. A table the
 * second frame defines, ahead of its header or behind it, is its own and not
 * the first's.
 */
TEST(JpegTables, EachFrameOfASequenceTakesItsOwnTables) {
  const auto dc_only = [](uint8_t marker, int dc, const Bytes & sof_sos) {
    Bits b;
    b.dc(dc);
    b.ac(0, 0);
    return frame_header(marker, 1, {0}) + sof_sos + kHuff + sos(1) + b.done();
  };
  const auto two = [&](const Bytes & front, const Bytes & sof1,
                       const Bytes & between, const Bytes & sof2) {
    return kSoi + front + frame_header(0xDE, 1, {0}) +
        dc_only(0xC0, 4, sof1) + between + dc_only(0xC5, 3, sof2) + kEoi;
  };
  const Bytes q8 = dqt(0, {8, 8}), q16 = dqt(0, {16, 16}),
              q40 = dqt(0, {40, 40});
  const auto flat = [](int v) { return Bytes(64, (uint8_t)v); };
  // 128 + 4 + 3.
  EXPECT_EQ(clean(two(q8, {}, {}, {})), flat(135));
  // The second frame's own table, before and behind its header: 132 + 6, 132 + 15.
  EXPECT_EQ(clean(two(q8, {}, q16, {})), flat(138));
  EXPECT_EQ(clean(two(q8, {}, {}, q16)), flat(138));
  EXPECT_EQ(clean(two(q8, {}, q16, q40)), flat(147));
  // The first frame's table behind its header, which the second inherits:
  // 136 + 6.
  EXPECT_EQ(clean(two(q8, q16, {}, {})), flat(142));
  // And behind the header of the first, replaced for the second: 136 + 15.
  EXPECT_EQ(clean(two({}, q16, {}, q40)), flat(151));
}

/**
 * A table changed between two scans of one component is forbidden (B.2.2,
 * B.2.4). The component takes its first scan's, as libjpeg does, or under
 * jpeg_requantized its last scan's, as stb_image, Go and image-rs do; damage
 * either way. A segment that repeats the same table changes nothing.
 */
TEST(JpegTables, ATableChangedBetweenAComponentsScansIsDamageReadEitherWay) {
  const Bytes first = clean(plain(kA, true)), last = clean(plain(kB, true));
  ASSERT_NE(first, last) << "control";
  for (bool hierarchical : {false, true}) {
    SCOPED_TRACE(hierarchical);
    Gray g;
    g.progressive = true;
    g.hierarchical = hierarchical;
    g.front = dqt(0, kA);
    g.between = dqt(0, kB);
    damaged(gray(g), first, "first scan was used");
    damaged(gray(g), last, "last scan was used", GIMG_JPEG_REQUANTIZED_LAST);
    Gray same = g;
    same.between = dqt(0, kA);
    EXPECT_EQ(clean(gray(same)), first);
    Gray after = g;
    after.between.clear();
    after.tail = dqt(0, kB);
    EXPECT_EQ(clean(gray(after)), first) << "legal after the last scan";
    EXPECT_EQ(read(gray(after), true, GIMG_JPEG_REQUANTIZED_LAST).px, first);
  }
}

/**
 * No definition ahead of the scan: the one the frame has later is used, and
 * reported; none at all is refused. In a sequence, a table behind a frame
 * that another follows is the later frame's, not this one's.
 */
TEST(JpegTables, ATableDefinedOnlyAfterTheScanIsDamage) {
  for (bool progressive : {false, true}) {
    for (bool hierarchical : {false, true}) {
      SCOPED_TRACE(std::to_string(progressive) + std::to_string(hierarchical));
      Gray g;
      g.progressive = progressive;
      g.hierarchical = hierarchical;
      EXPECT_EQ(read(gray(g)).load, GIMG_OK);
      EXPECT_NE(read(gray(g)).decode, GIMG_OK) << "never defined";
      Gray late = g;
      late.tail = dqt(0, kB);
      damaged(gray(late), clean(plain(kB, progressive)), "after it was used");
      if (progressive) {
        Gray mid = g;
        mid.between = dqt(0, kB);
        damaged(gray(mid), clean(plain(kB, true)), "after it was used");
      }
    }
  }
  const auto frame = [](uint8_t marker) {
    Bits b;
    b.dc(4);
    b.ac(0, 0);
    return frame_header(marker, 1, {0}) + kHuff + sos(1) + b.done();
  };
  const Bytes f = kSoi + frame_header(0xDE, 1, {0}) + frame(0xC0) +
      dqt(0, kB) + frame(0xC5) + kEoi;
  EXPECT_EQ(read(f).load, GIMG_OK);
  EXPECT_EQ(read(f).decode, GIMG_ERR_CORRUPT);
}

/**
 * B.2.4.1 has Pq zero at 8-bit precision, wherever the segment stands. Every
 * decoder compared with reads such a table as written, and so does this:
 * damage. Until 2026-12-01 one ahead of the frame header passed without a
 * word and one behind it failed the load, strict or not. At 12 bits it is
 * what the standard allows.
 */
TEST(JpegTables, SixteenBitElementsInAnEightBitFrameAreDamageWhereverTheyStand) {
  for (bool hierarchical : {false, true}) {
    SCOPED_TRACE(hierarchical);
    Gray front;
    front.hierarchical = hierarchical;
    front.front = dqt(0, kB, 1);
    damaged(gray(front), clean(plain(kB)), "16-bit elements");
    Gray behind;
    behind.hierarchical = hierarchical;
    behind.sof_sos = dqt(0, kB, 1);
    damaged(gray(behind), clean(plain(kB)), "16-bit elements");
    // 12-bit: legal.
    Gray twelve;
    twelve.precision = 12;
    twelve.hierarchical = hierarchical;
    twelve.front = dqt(0, kB, 1);
    EXPECT_EQ(clean(gray(twelve)), clean(plain(kB, false, 12)));
  }
}

/**
 * A thumbnail stream is copied into an Exif block only where a reader has
 * nothing to recover from in it: a table changed between a component's scans,
 * or of 16-bit elements in an 8-bit frame, makes it one to re-encode.
 */
TEST(JpegTables, AStreamWithTablesAReaderWouldRecoverFromIsNotCopied) {
  const auto copied = [](const Bytes & f) {
    size_t end = 0;
    return gimg_jpeg_is_interchange_stream(f.data(), f.size(), &end);
  };
  for (bool progressive : {false, true}) {
    EXPECT_TRUE(copied(plain(kA, progressive))) << progressive;
  }
  EXPECT_TRUE(copied(plain(kA, false, 12)));
  Gray changed;
  changed.progressive = true;
  changed.front = dqt(0, kA);
  changed.between = dqt(0, kB);
  EXPECT_FALSE(copied(gray(changed)));
  changed.between = dqt(0, kA);
  EXPECT_TRUE(copied(gray(changed))) << "the same table again";
  Gray wide;
  wide.front = dqt(0, kA, 1);
  EXPECT_FALSE(copied(gray(wide)));
  wide.precision = 12;
  EXPECT_TRUE(copied(gray(wide)));
  Color c;
  c.front = dqt(0, kA) + dqt(1, kB);
  c.cb_cr = dqt(1, kC);
  EXPECT_TRUE(copied(color(c))) << "legal between components";
}

namespace {

/** @p raster saved as JPEG under @p so, or empty where the save refuses. */
Bytes saved(GIMG_Raster * raster, const GIMG_Save_Options & so) {
  Bytes out;
  GIMG_Doc * doc = nullptr;
  GIMG_Stream * s = nullptr;
  GIMG_Raster * copy = nullptr;
  if (gimg_doc_create(&doc) != GIMG_OK ||
      gimg_stream_create_memory_output(&s) != GIMG_OK ||
      gimg_raster_create(gimg_raster_width(raster),
          gimg_raster_height(raster), gimg_raster_format(raster),
          GIMG_RASTER_OWNED, nullptr, 0, &copy) != GIMG_OK) {
    return out;
  }
  memcpy(gimg_raster_pixels(copy), gimg_raster_pixels(raster),
      gimg_raster_stride_bytes(raster) * gimg_raster_height(raster));
  EXPECT_EQ(gimg_item_set_raster(gimg_doc_item(doc, 0), copy), GIMG_OK);
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  if (gimg_doc_save(doc, s, "jpeg", &so, &report) == GIMG_OK) {
    const void * data = nullptr;
    size_t size = 0;
    EXPECT_EQ(gimg_stream_output_buffer(s, &data, &size), GIMG_OK);
    out.assign((const uint8_t *)data, (const uint8_t *)data + size);
  }
  gimg_stream_destroy(s);
  gimg_doc_destroy(doc);
  return out;
}

} // namespace

/**
 * Nothing the writer emits is read by any of the recoveries above: every
 * process, at both ends of the quality scale, at 8 and 12 bits and as a
 * hierarchical sequence, decodes under strict with nothing to report.
 */
TEST(JpegTables, TheWritersFilesDecodeUnderStrict) {
  GIMG_Raster * rgb = nullptr;
  ASSERT_EQ(gimg_raster_create(24, 17, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED,
                nullptr, 0, &rgb),
      GIMG_OK);
  uint8_t * px = (uint8_t *)gimg_raster_pixels(rgb);
  const size_t bytes = gimg_raster_stride_bytes(rgb) * 17;
  for (size_t i = 0; i < bytes; i++) {
    px[i] = (uint8_t)(i % 4 == 3 ? 255 : (i * 37 + (i >> 5) * 11));
  }
  size_t files = 0;
  for (unsigned quality : {1u, 20u, 100u}) {
    for (unsigned precision : {8u, 12u}) {
      for (unsigned kind = 0; kind < 4; kind++) { // seq, prog, split, hier
        for (unsigned arithmetic = 0; arithmetic < 2; arithmetic++) {
          for (unsigned levels = 0; levels < 3; levels++) {
            if ((kind == 3) != (levels != 0) && !(kind == 1 && levels != 0)) {
              continue;
            }
            GIMG_Save_Options so = GIMG_SAVE_OPTIONS_INIT;
            so.jpeg_quality = quality;
            so.jpeg_precision = (uint8_t)precision;
            so.jpeg_progressive = kind == 1;
            so.jpeg_non_interleaved = kind == 2;
            so.jpeg_hierarchical_levels = (uint8_t)levels;
            so.jpeg_arithmetic = (uint8_t)arithmetic;
            so.jpeg_restart_interval = (uint16_t)(arithmetic ? 3 : 0);
            const Bytes f = saved(rgb, so);
            if (f.empty()) {
              continue; // A combination the writer refuses.
            }
            files++;
            SCOPED_TRACE("quality " + std::to_string(quality) + " bits " +
                std::to_string(precision) + " kind " + std::to_string(kind) +
                " arithmetic " + std::to_string(arithmetic) + " levels " +
                std::to_string(levels));
            const Read r = read(f, true);
            EXPECT_EQ(r.load, GIMG_OK);
            EXPECT_EQ(r.decode, GIMG_OK) << (r.said.empty() ? "" : r.said[0]);
            EXPECT_TRUE(r.diags.empty());
          }
        }
      }
    }
  }
  // 8-bit: seq, prog, split and hierarchical (sequential and progressive, one
  // and two levels), each in both codings; 12-bit without the hierarchical.
  EXPECT_GE(files, 3u * (7u + 3u) * 2u);
  gimg_raster_destroy(rgb);
}

// ---------------------------------------------------------------------------
// The segments themselves, wherever they stand
// ---------------------------------------------------------------------------

namespace {

struct Loaded {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  std::vector<size_t> at;
  std::vector<std::string> said;
};

Loaded load(const Bytes & file, bool strict = false, size_t max_chunk = 0) {
  Loaded l;
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory(file.data(), file.size(), &s) != GIMG_OK) {
    return l;
  }
  GIMG_Load_Options o;
  gimg_load_options_default(&o);
  o.strict = strict ? 1 : 0;
  GIMG_Limits limits;
  gimg_limits_default(&limits);
  if (max_chunk) {
    limits.max_chunk_size = max_chunk;
    o.limits = &limits;
  }
  GIMG_Diagnostics dd = GIMG_DIAGNOSTICS_INIT;
  GIMG_Doc * doc = nullptr;
  l.result = gimg_doc_load(s, &o, &dd, &doc);
  for (size_t i = 0; i < dd.count; i++) {
    l.at.push_back(dd.items[i].offset);
    l.said.push_back(dd.items[i].recommended_action
            ? dd.items[i].recommended_action
            : "");
  }
  gimg_diagnostics_destroy(&dd);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
  return l;
}

/** @p file loads and decodes to @p want with one load warning holding
 * @p words at offset @p at, and a strict load refuses it. */
void warned(const Bytes & file, const Bytes & want, const char * words,
    size_t at) {
  const Loaded l = load(file);
  ASSERT_EQ(l.result, GIMG_OK);
  ASSERT_EQ(l.said.size(), 1u);
  EXPECT_NE(l.said[0].find(words), std::string::npos) << l.said[0];
  EXPECT_EQ(l.at[0], at);
  EXPECT_EQ(read(file).px, want);
  EXPECT_EQ(load(file, true).result, GIMG_ERR_CORRUPT);
}

/** Where @p part first stands in @p file. */
size_t where(const Bytes & file, const Bytes & part) {
  return (size_t)(std::search(file.begin(), file.end(), part.begin(),
                      part.end()) -
      file.begin());
}

} // namespace

/**
 * A DHT segment holding something that is not a table is refused, as a DQT
 * one is and as djpeg refuses it: until 2026-12-01 the segment ended there
 * without a word, and the scan was read with the table before it. Bytes
 * after the last table, too few to start one, are said.
 */
TEST(JpegTables, ADhtOrDqtThatDoesNotHoldItsTablesIsNotReadPastInSilence) {
  const Bytes want = clean(plain(kA));
  const auto with = [](const Bytes & segment) {
    Gray g;
    g.front = dqt(0, kA);
    g.tail = segment;
    return gray(g);
  };
  const auto bad = [](uint8_t tcth, uint8_t count, size_t values) {
    Bytes p(17 + values, 1);
    std::fill(p.begin(), p.begin() + 17, (uint8_t)0);
    p[0] = tcth;
    p[4] = count;
    return seg(0xC4, p);
  };
  EXPECT_EQ(load(with(bad(0x20, 1, 1))).result, GIMG_ERR_FORMAT) << "Tc 2";
  EXPECT_EQ(load(with(bad(0x04, 1, 1))).result, GIMG_ERR_FORMAT) << "Th 4";
  EXPECT_EQ(load(with(bad(0x00, 12, 2))).result, GIMG_ERR_FORMAT) << "short";
  EXPECT_EQ(load(with(bad(0x00, 1, 1))).result, GIMG_OK) << "control";
  for (uint8_t marker : {uint8_t(0xC4), uint8_t(0xDB)}) {
    // A DHT of one 4-bit code, or a DQT of ones, and one byte more.
    Bytes p(marker == 0xC4 ? 19 : 66, marker == 0xC4 ? 0 : 1);
    p[0] = 0x01;
    if (marker == 0xC4) {
      p[4] = 1;
    }
    else {
      p[65] = 0;
    }
    const Bytes s = seg(marker, p);
    Gray g;
    g.front = dqt(0, kA);
    g.tail = s;
    const Bytes f = gray(g);
    warned(f, want, marker == 0xC4 ? "after a DHT segment" : "after a DQT segment",
        where(f, s));
  }
}

/**
 * A segment between two scans is read as the same segment anywhere else is:
 * its length is checked and the load's limits hold. Until 2026-12-01 an empty
 * DRI there was passed over (djpeg refuses it) and max_chunk_size did not
 * apply.
 */
TEST(JpegTables, ASegmentBetweenScansIsReadLikeAnyOther) {
  Gray g;
  g.progressive = true;
  g.front = dqt(0, kA);
  g.between = seg(0xDD, {0, 0});
  EXPECT_EQ(load(gray(g)).result, GIMG_OK);
  g.between = seg(0xDD, {});
  EXPECT_EQ(load(gray(g)).result, GIMG_ERR_FORMAT);
  // A DAC of no entries defines nothing (La = 2 + 2n, n = 0): the ISO
  // reference codec writes one and djpeg reads it.
  g.between = seg(0xCC, {});
  EXPECT_EQ(load(gray(g), true).result, GIMG_OK);
  Gray empty_dac = g;
  empty_dac.between.clear();
  empty_dac.sof_sos = seg(0xCC, {});
  EXPECT_EQ(load(gray(empty_dac), true).result, GIMG_OK);
  Bytes tables;
  for (int i = 0; i < 8; i++) {
    const Bytes one = dht(0, 1, kDcSyms);
    tables.insert(tables.end(), one.begin() + 4, one.end());
  }
  g.between = seg(0xC4, tables);
  EXPECT_EQ(load(gray(g)).result, GIMG_OK);
  EXPECT_EQ(load(gray(g), false, 100).result, GIMG_ERR_LIMIT);
}

/**
 * B.3.3: EXP precedes a frame header. Ahead of a scan header it would
 * silently expand the reference for the frame after the one it stands in, and
 * is refused; ahead of a non-differential frame, or of no frame, it does
 * nothing and is said.
 */
TEST(JpegTables, ExpStandsOnlyAheadOfAFrameHeader) {
  const Bytes exp = seg(0xDF, {0x11});
  Gray g;
  g.hierarchical = true;
  g.front = dqt(0, kA);
  const Bytes want = clean(gray(g));
  Gray scan = g;
  scan.sof_sos = exp;
  EXPECT_EQ(load(gray(scan)).result, GIMG_ERR_FORMAT);
  Gray between = g;
  between.progressive = true;
  between.between = exp;
  EXPECT_EQ(load(gray(between)).result, GIMG_ERR_FORMAT);
  Gray last = g;
  last.tail = exp;
  {
    const Bytes f = gray(last);
    warned(f, want, "no frame after it", where(f, kEoi));
  }
  Gray first = g;
  first.dhp_sof = exp;
  {
    const Bytes f = gray(first);
    warned(f, want, "non-differential frame",
        where(f, frame_header(0xC0, 1, {0})));
  }
}

/**
 * B.2.5: DNL follows the first scan of a frame, and a hierarchical frame has
 * the ordinary structure (B.3.1). Until 2026-12-01 any DNL in a sequence was
 * refused as standing before the first scan.
 */
TEST(JpegTables, DnlBelongsToTheFrameItStandsIn) {
  Gray g;
  g.hierarchical = true;
  g.front = dqt(0, kA);
  const Bytes want = clean(gray(g));
  Gray dnl = g;
  dnl.tail = seg(0xDC, {0, 8});
  EXPECT_EQ(clean(gray(dnl)), want);
  // A frame header with no height of its own takes DNL's.
  Bytes f = gray(dnl);
  const size_t y = where(f, frame_header(0xC0, 1, {0})) + 6;
  ASSERT_EQ(f[y], 8);
  f[y] = 0;
  EXPECT_EQ(clean(f), want);
  f[where(f, dnl.tail) + 5] = 9; // taller than DHP declares (B.3.1)
  EXPECT_EQ(load(f).result, GIMG_ERR_FORMAT);
  dnl.tail = seg(0xDC, {0, 9});
  EXPECT_EQ(load(gray(dnl)).result, GIMG_ERR_FORMAT) << "disagrees with SOF";
}

namespace {

/** The segments of @p file with marker @p marker taken out, and the first of
 * them in @p first. */
Bytes without(const Bytes & file, uint8_t marker, Bytes * first) {
  Bytes out(file.begin(), file.begin() + 2);
  size_t i = 2;
  while (i + 1 < file.size()) {
    const uint8_t m = file[i + 1];
    size_t end = i + 2;
    if (file[i] == 0xFF && m != 0x00 && m != 0xFF &&
        !(m >= 0xD0 && m <= 0xD9)) {
      end = i + 2 + (((size_t)file[i + 2] << 8) | file[i + 3]);
    }
    else if (!(file[i] == 0xFF && m >= 0xD0 && m <= 0xD9)) {
      end = i + 1; // a byte of entropy-coded data
    }
    if (file[i] != 0xFF || m != marker) {
      out.insert(out.end(), file.begin() + i, file.begin() + end);
    }
    else if (first && first->empty()) {
      first->assign(file.begin() + i, file.begin() + end);
    }
    i = end;
  }
  out.insert(out.end(), file.begin() + i, file.end());
  return out;
}

Bytes inserted(Bytes file, size_t at, const Bytes & segment) {
  file.insert(file.begin() + at, segment.begin(), segment.end());
  return file;
}

} // namespace

/**
 * A DRI (B.2.4.4) and a DAC (B.2.4.3) serve the scans after them until
 * replaced, across the frames of a sequence: the writer's arithmetic
 * sequence, which states both in every frame, reads the same with each stated
 * once ahead of DHP, behind a decoy. Without them it does not.
 */
TEST(JpegTables, RestartIntervalAndConditioningServeEveryLaterFrame) {
  GIMG_Raster * gray = nullptr;
  ASSERT_EQ(gimg_raster_create(32, 24, &GIMG_PIXEL_GRAY8, GIMG_RASTER_OWNED,
                nullptr, 0, &gray),
      GIMG_OK);
  uint8_t * px = (uint8_t *)gimg_raster_pixels(gray);
  for (size_t i = 0; i < gimg_raster_stride_bytes(gray) * 24; i++) {
    px[i] = (uint8_t)(i * 53 + (i >> 4) * 29);
  }
  GIMG_Save_Options so = GIMG_SAVE_OPTIONS_INIT;
  so.jpeg_quality = 95;
  so.jpeg_hierarchical_levels = 1;
  so.jpeg_arithmetic = 1;
  so.jpeg_restart_interval = 2;
  so.jpeg_arith_dc_l = 3;
  so.jpeg_arith_dc_u = 5;
  so.jpeg_arith_ac_k = 40;
  const Bytes f = saved(gray, so);
  gimg_raster_destroy(gray);
  ASSERT_FALSE(f.empty());
  const Bytes want = clean(f);
  const struct {
    uint8_t marker;
    Bytes decoy;
  } kinds[] = {
      {0xDD, seg(0xDD, {0, 5})},
      {0xCC, seg(0xCC, {0x00, 0x10, 0x10, 5})},
  };
  for (const auto & k : kinds) {
    SCOPED_TRACE((int)k.marker);
    Bytes stated;
    const Bytes bare = without(f, k.marker, &stated);
    ASSERT_FALSE(stated.empty());
    EXPECT_NE(read(bare).px, want) << "control: it matters";
    EXPECT_NE(read(inserted(bare, 2, k.decoy)).px, want) << "control: decoy";
    EXPECT_EQ(clean(inserted(bare, 2, k.decoy + stated)), want);
  }
}

// ---------------------------------------------------------------------------
// djpeg, a decoder that is not this library, as a black box
// ---------------------------------------------------------------------------

ORACLE_SENTINEL(JpegTables, libjpeg12)

namespace {

std::string out_dir() {
  return (std::filesystem::path(GIMG_TEST_OUT_PNG).parent_path() /
      "jpeg-tables")
      .string();
}

/** djpeg's samples of @p jpeg, or none. */
Bytes djpeg(const Bytes & jpeg, const std::string & name, int * status) {
  std::error_code ec;
  std::filesystem::create_directories(out_dir(), ec);
  const std::string in = out_dir() + "/" + name + ".jpg";
  const std::string out = out_dir() + "/" + name + ".pnm";
  std::ofstream(in, std::ios::binary)
      .write((const char *)jpeg.data(), (std::streamsize)jpeg.size());
  oracle_gate::Call call;
  call.reference = "libjpeg12";
  call.scratch = {out_dir()};
  call.argv = {"/opt/libjpeg-turbo/bin/djpeg-static", "-pnm", "-outfile", out, in};
  call.inputs = {in};
  call.stderr_path = out_dir() + "/" + name + ".djpeg.err";
  *status = oracle_gate::run(call);
  if (*status != 0) {
    return {};
  }
  std::ifstream f(out, std::ios::binary);
  std::string magic;
  int w = 0, h = 0, max = 0;
  f >> magic >> w >> h >> max;
  f.get();
  std::stringstream rest;
  rest << f.rdbuf();
  const std::string s = rest.str();
  return Bytes(s.begin(), s.end());
}

/** djpeg's samples of @p a and of @p b are the same ones. */
void same_in_djpeg(const Bytes & a, const Bytes & b, const std::string & name) {
  int sa = -1, sb = -1;
  const Bytes pa = djpeg(a, name + "_a", &sa);
  const Bytes pb = djpeg(b, name + "_b", &sb);
  EXPECT_EQ(sa, 0) << name;
  EXPECT_EQ(sb, 0) << name;
  EXPECT_FALSE(pa.empty()) << name;
  EXPECT_EQ(pa, pb) << name;
}

} // namespace

/**
 * djpeg reads the non-hierarchical files the same way: each component's
 * table from its own scans, the first scan's where the file changes one
 * between them, a 16-bit table in an 8-bit frame as written; and refuses a
 * table that only follows the scan (a refusal is not a reading).
 */
TEST(JpegTables, DjpegBindsTheSameTables) {
  if (!oracle_gate::reachable("libjpeg12")) {
    GTEST_SKIP() << "libjpeg12 is not reachable";
  }
  for (bool progressive : {false, true}) {
    const std::string p = progressive ? "prog" : "seq";
    Color c;
    c.progressive = progressive;
    c.front = dqt(0, kA) + dqt(1, kB);
    c.cb_cr = dqt(1, kC);
    same_in_djpeg(color(c), color_ref(kB, kC, progressive), p + "_per_scan");
  }
  Gray g;
  g.progressive = true;
  g.front = dqt(0, kA);
  g.between = dqt(0, kB);
  same_in_djpeg(gray(g), plain(kA, true), "requantized_first");
  Gray w;
  w.sof_sos = dqt(0, kB, 1);
  same_in_djpeg(gray(w), plain(kB), "wide");
  Gray late;
  late.tail = dqt(0, kB);
  int status = 0;
  djpeg(gray(late), "late", &status);
  EXPECT_NE(status, 0);
}

/**
 * jpeg_requantized PER_SCAN, libavcodec's reading (measured as a black box,
 * ffmpeg 7.1.5, on these shapes: equal sample for sample): what each scan
 * codes of a coefficient is multiplied by the table in force at that scan,
 * successive approximation included. The expected pictures are files with a
 * table of ones whose coefficients are those products.
 */
TEST(JpegTables, EachScansPartCanBeDequantizedByItsOwnTable) {
  // DC 5 as 4 (first, Al = 1) then 1; coefficient 1, 3 as 2 then 1;
  // coefficient 2, -2 as -2 then 0; coefficient 3, 1 from the refinement.
  auto scans = [](const std::vector<Q> & q) {
    Bits first_dc;
    first_dc.dc(2);
    Bits refine_dc;
    refine_dc.put(1, 1);
    Bits first_ac;
    first_ac.ac(1, -1);
    Bits refine_ac;
    refine_ac.code(kAcSyms, 0x01);
    refine_ac.put(1, 1); // the sign of coefficient 3
    refine_ac.put(1, 1); // coefficient 1's correction
    refine_ac.put(0, 1); // coefficient 2's
    refine_ac.code(kAcSyms, 0x00);
    const Bytes s[4] = {sos(1, 0, 0, 0x01) + first_dc.done(),
        sos(1, 0, 0, 0x10) + refine_dc.done(),
        sos(1, 1, 63, 0x01) + first_ac.done(),
        sos(1, 1, 63, 0x10) + refine_ac.done()};
    Bytes f = kSoi + dqt(0, q[0]) + frame_header(0xC2, 1, {0}) + kHuff;
    for (int i = 0; i < 4; i++) {
      if (i != 0) {
        f = f + dqt(0, q[i]);
      }
      f = f + s[i];
    }
    return f + kEoi;
  };
  // The same coefficients already multiplied out, over a table of ones.
  auto flat_file = [](int dc, int one, int two, int three) {
    const Bytes syms = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    Bits b;
    b.dc(dc);
    for (int v : {one, two, three}) {
      b.code(syms, (uint8_t)Bits::category(v));
      b.value(v);
    }
    b.code(syms, 0);
    return kSoi + dqt(0, {1, 1}) + frame_header(0xC0, 1, {0}) +
        dht(0, 0, kDcSyms) + dht(1, 0, syms) + sos(1) + b.done() + kEoi;
  };
  const std::vector<std::vector<Q>> cases = {
      {kA, kB, kC, kA}, {kA, kA, kB, kB}, {kA, kB, kB, kB}, {kA, kA, kA, kB}};
  for (const std::vector<Q> & q : cases) {
    SCOPED_TRACE(std::to_string(q[1].dc) + " " + std::to_string(q[2].ac) +
        " " + std::to_string(q[3].ac));
    const Bytes file = scans(q);
    const Bytes want = clean(flat_file(4 * q[0].dc + q[1].dc,
        2 * q[2].ac + q[3].ac, -2 * q[2].ac, q[3].ac));
    damaged(file, want, "by the one in force at it",
        GIMG_JPEG_REQUANTIZED_PER_SCAN);
    // The other two readings are the whole coefficients by one table.
    EXPECT_EQ(read(file).px,
        clean(flat_file(5 * q[0].dc, 3 * q[0].ac, -2 * q[0].ac, q[0].ac)));
    EXPECT_EQ(read(file, false, GIMG_JPEG_REQUANTIZED_LAST).px,
        clean(flat_file(5 * q[3].dc, 3 * q[3].ac, -2 * q[3].ac, q[3].ac)));
  }
  // A table that never changes reads the same under all three.
  const Bytes same = scans({kA, kA, kA, kA});
  EXPECT_EQ(read(same, true, GIMG_JPEG_REQUANTIZED_PER_SCAN).px, clean(same));
  EXPECT_EQ(clean(same), clean(flat_file(5 * kA.dc, 3 * kA.ac, -2 * kA.ac,
                             kA.ac)));
  // A value no field defines.
  EXPECT_EQ(read(same, false, GIMG_JPEG_REQUANTIZED_PER_SCAN + 1).decode,
      GIMG_ERR_INVALID);
}

/** PER_SCAN in the frame of a hierarchical sequence, and over two scans of a
 * progressive frame with no refinement. */
TEST(JpegTables, PerScanReadsEveryProgressiveFrame) {
  for (bool hierarchical : {false, true}) {
    SCOPED_TRACE(hierarchical);
    Gray g;
    g.progressive = true;
    g.hierarchical = hierarchical;
    g.front = dqt(0, kA);
    g.between = dqt(0, kB);
    // DC from the first table, the other coefficients from the second.
    Gray mixed;
    mixed.progressive = true;
    mixed.front = dqt(0, {kA.dc, kB.ac});
    damaged(gray(g), clean(gray(mixed)), "by the one in force at it",
        GIMG_JPEG_REQUANTIZED_PER_SCAN);
  }
}

/**
 * A DQT with no table in it, which djpeg reads past: ignored and reported,
 * and strict refuses. Until 2026-12-01 the load refused it.
 */
TEST(JpegTables, AnEmptyDqtIsDamageAndIgnored) {
  const Bytes empty = seg(0xDB, Bytes());
  const Bytes want = clean(plain(kA));
  for (int place = 0; place < 3; place++) {
    SCOPED_TRACE(place);
    Gray g;
    g.front = dqt(0, kA);
    (place == 0 ? g.front : place == 1 ? g.sof_sos : g.tail) =
        place == 0 ? empty + dqt(0, kA) : empty;
    const Bytes f = gray(g);
    GIMG_Stream * s = nullptr;
    ASSERT_EQ(gimg_stream_create_memory(f.data(), f.size(), &s), GIMG_OK);
    GIMG_Doc * doc = nullptr;
    GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
    ASSERT_EQ(gimg_doc_load(s, nullptr, &d, &doc), GIMG_OK);
    ASSERT_EQ(d.count, 1u);
    EXPECT_EQ(d.items[0].severity, GIMG_DIAG_WARNING);
    EXPECT_EQ(d.items[0].cause, (uint8_t)GIMG_DIAG_CAUSE_DAMAGE);
    EXPECT_EQ(d.items[0].chunk_or_tag_id, 0xDBu);
    gimg_diagnostics_destroy(&d);
    gimg_doc_destroy(doc);
    gimg_stream_destroy(s);
    EXPECT_EQ(read(f).px, want);
    ASSERT_EQ(gimg_stream_create_memory(f.data(), f.size(), &s), GIMG_OK);
    GIMG_Load_Options strict = GIMG_LOAD_OPTIONS_INIT;
    strict.strict = 1;
    doc = nullptr;
    EXPECT_EQ(
        gimg_doc_load(s, &strict, nullptr, &doc), GIMG_ERR_CORRUPT);
    gimg_doc_destroy(doc);
    gimg_stream_destroy(s);
  }
  if (oracle_gate::reachable("libjpeg12")) {
    Gray g;
    g.front = dqt(0, kA);
    g.sof_sos = empty;
    same_in_djpeg(gray(g), plain(kA), "empty_dqt");
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
