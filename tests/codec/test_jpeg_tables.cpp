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

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
