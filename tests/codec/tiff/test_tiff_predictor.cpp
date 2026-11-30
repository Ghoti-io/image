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
 * The Predictor (317) under every compression this codec reads and writes.
 *
 * TIFF 6.0 section 14: "Currently this field is used only with LZW
 * (Compression=5)". libtiff applies it under LZW and Deflate and ignores the
 * tag under every other compression, at any value; test_tiff_oracle.cpp
 * measures that on files of every compression and holds this codec to it.
 * This file holds the codec to the rule without the oracle:
 *
 * - **Read, LZW and Deflate (8 and 32946):** Predictor 2 is undone; any
 *   value but 1 and 2 is refused by name.
 * - **Read, every other compression** - none, the three CCITT codings,
 *   old-style JPEG, JPEG, PackBits, ThunderScan, SGILog and SGILog24: any
 *   Predictor is ignored and the samples are read as stored, which is the
 *   same raster the file gives with Predictor 1. There the field has no
 *   effect, so at a value a specification defines (2, and Technical Note
 *   3's 3) the file is a valid one and nothing is reported: no load warning,
 *   and a strict load reads it. (Until 2026-11-30 one warning named tag 317,
 *   as damage, and a strict load refused the file.) A value no
 *   specification defines (0, 7) is damage whatever the compression: one
 *   load warning naming tag 317 at its entry, and a strict load refuses the
 *   file with that one error.
 * - **Read, an entry that cannot be read** - a type this codec cannot size,
 *   values outside the file, or a value wider than the 16 bits the field has:
 *   the same rule, since whether the value would decide anything depends on
 *   the compression. Under the ignoring ones it is ignored with one warning
 *   of its own at the entry, and a strict load refuses it; under LZW and
 *   Deflate, and under a compression this codec does not read, the page is
 *   refused as any damaged tag that decides how the samples are read is.
 * - **Write:** Predictor 2 is written with LZW and Deflate, and refused with
 *   none and PackBits, with one error in the save report and no bytes.
 *
 * The files under the ignoring compressions are built here (stored, PackBits,
 * CCITT and SGILog strips) or taken from the codec's own fixtures (JPEG,
 * old-style JPEG, ThunderScan) and given a Predictor by rewriting their
 * directory, so the strips are byte for byte the ones that decode with
 * Predictor 1. Each is chosen so that undoing a predictor over it would change
 * the picture, and that is asserted too, so none of them passes for want of
 * anything to difference.
 */

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <iterator>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

const char kUndefinedIgnored[] =
    "a Predictor of a value no specification defines (TIFF 6.0 section 14 "
    "defines 1 and 2, and Technical Note 3 adds 3), under a compression other "
    "than LZW or Deflate, where the field has no effect; it was ignored";
const char kNotRead[] = "a Predictor other than 1 or 2; not read yet";
const char kUndefinedRefused[] =
    "a Predictor of a value no specification defines (TIFF 6.0 section 14 "
    "defines 1 and 2, and Technical Note 3 adds 3)";
const char kFloatOnIntegers[] =
    "the floating-point Predictor (3, Technical Note 3) on samples that are "
    "not floating point (TIFF 6.0 section 19)";
const char kDamagedIgnored[] =
    "a Predictor that cannot be read (a type this codec cannot size, values "
    "outside the file, or a value larger than its field) under a compression "
    "other than LZW or Deflate, where readers apply none (TIFF 6.0 section "
    "14); it was ignored";
const char kDecisiveDamaged[] =
    "a tag that decides how the samples are read is damaged or lies outside "
    "the file";
const char kDecisiveWide[] =
    "a tag that decides how the samples are read holds a value larger than "
    "its field";

Bytes slurp(const std::string & name) {
  std::ifstream f(std::string(GIMG_TEST_DATA_TIFF) + "/" + name,
      std::ios::binary);
  return Bytes((std::istreambuf_iterator<char>(f)),
      std::istreambuf_iterator<char>());
}

void put16(Bytes & b, uint32_t v) {
  b.push_back((uint8_t)v);
  b.push_back((uint8_t)(v >> 8));
}

void put32(Bytes & b, uint32_t v) {
  put16(b, v & 0xFFFFu);
  put16(b, v >> 16);
}

uint32_t get16(const Bytes & b, size_t at, bool be) {
  return be ? ((uint32_t)b[at] << 8) | b[at + 1u]
            : ((uint32_t)b[at + 1u] << 8) | b[at];
}

uint32_t get32(const Bytes & b, size_t at, bool be) {
  return be ? (get16(b, at, true) << 16) | get16(b, at + 2u, true)
            : (get16(b, at + 2u, false) << 16) | get16(b, at, false);
}

/** A directory entry; SHORT (3) or LONG (4) values. */
struct Ent {
  uint16_t tag, type;
  std::vector<uint32_t> vals;
};

/** A little-endian classic TIFF of one directory and one strip, with
 * StripOffsets and StripByteCounts filled in, and Predictor @p pred - no
 * entry when @p pred is negative, since 0 is a value a file can hold. */
Bytes build(std::vector<Ent> ents, const Bytes & strip, int pred) {
  Bytes data = strip;
  if (data.size() & 1u) { data.push_back(0); }
  ents.push_back({273, 4, {8u}});
  ents.push_back({279, 4, {(uint32_t)strip.size()}});
  if (pred >= 0) { ents.push_back({317, 3, {(uint32_t)pred}}); }
  std::sort(ents.begin(), ents.end(),
      [](const Ent & a, const Ent & b) { return a.tag < b.tag; });
  Bytes pool;
  std::vector<uint32_t> where(ents.size(), 0u);
  auto raw = [](const Ent & e) {
    Bytes r;
    for (uint32_t v : e.vals) {
      if (e.type == 3u) { put16(r, v); } else { put32(r, v); }
    }
    return r;
  };
  for (size_t i = 0; i < ents.size(); i++) {
    const Bytes r = raw(ents[i]);
    if (r.size() > 4u) {
      where[i] = (uint32_t)(8u + data.size() + pool.size());
      pool.insert(pool.end(), r.begin(), r.end());
    }
  }
  Bytes f = {'I', 'I'};
  put16(f, 42);
  put32(f, (uint32_t)(8u + data.size() + pool.size()));
  f.insert(f.end(), data.begin(), data.end());
  f.insert(f.end(), pool.begin(), pool.end());
  put16(f, (uint32_t)ents.size());
  for (size_t i = 0; i < ents.size(); i++) {
    put16(f, ents[i].tag);
    put16(f, ents[i].type);
    put32(f, (uint32_t)ents[i].vals.size());
    Bytes r = raw(ents[i]);
    if (r.size() <= 4u) {
      r.resize(4u, 0u);
      f.insert(f.end(), r.begin(), r.end());
    } else {
      put32(f, where[i]);
    }
  }
  put32(f, 0);
  return f;
}

/** @p file with its first directory copied to the end and given Predictor
 * @p pred (replacing any it had), the header pointed at the copy and the
 * copy's chain ended. Every value outside the directory stays where it was,
 * so the strips are the same bytes. Classic TIFF, either byte order. */
Bytes with_predictor(const Bytes & file, uint32_t pred) {
  const bool be = file[0] == 'M';
  EXPECT_EQ(get16(file, 2, be), 42u) << "classic TIFF only";
  const size_t ifd = get32(file, 4, be);
  const size_t n = get16(file, ifd, be);
  std::vector<Bytes> ents;
  for (size_t i = 0; i < n; i++) {
    const size_t at = ifd + 2u + (12u * i);
    if (get16(file, at, be) == 317u) { continue; }
    ents.emplace_back(file.begin() + (std::ptrdiff_t)at,
        file.begin() + (std::ptrdiff_t)(at + 12u));
  }
  Bytes p(12u, 0u);
  if (be) {
    p[0] = 0x01; p[1] = 0x3D; p[3] = 3; p[7] = 1;
    p[8] = (uint8_t)(pred >> 8); p[9] = (uint8_t)pred;
  } else {
    p[0] = 0x3D; p[1] = 0x01; p[2] = 3; p[4] = 1;
    p[8] = (uint8_t)pred; p[9] = (uint8_t)(pred >> 8);
  }
  ents.push_back(p);
  std::sort(ents.begin(), ents.end(), [be](const Bytes & a, const Bytes & b) {
    return get16(a, 0, be) < get16(b, 0, be);
  });
  Bytes out = file;
  if (out.size() & 1u) { out.push_back(0); }
  const uint32_t at = (uint32_t)out.size();
  out.push_back(be ? (uint8_t)(ents.size() >> 8) : (uint8_t)ents.size());
  out.push_back(be ? (uint8_t)ents.size() : (uint8_t)(ents.size() >> 8));
  for (const Bytes & e : ents) { out.insert(out.end(), e.begin(), e.end()); }
  out.insert(out.end(), 4u, 0u);
  for (unsigned k = 0; k < 4u; k++) {
    out[4u + k] = (uint8_t)(at >> (be ? 8u * (3u - k) : 8u * k));
  }
  return out;
}

/** Where the Predictor entry of @p file's first directory is, or 0. */
size_t predictor_entry(const Bytes & file) {
  const bool be = file[0] == 'M';
  const size_t ifd = get32(file, 4, be);
  const size_t n = get16(file, ifd, be);
  for (size_t i = 0; i < n; i++) {
    const size_t at = ifd + 2u + (12u * i);
    if (get16(file, at, be) == 317u) { return at; }
  }
  return 0;
}

/** The ways a Predictor entry can be unreadable. */
enum class Damage {
  UnknownType, ///< Type 99, which no TIFF version defines.
  OutsideFile, ///< Three SHORTs, so stored apart, at an offset past the end.
  TooWide,     ///< A LONG of 65538, which the 16-bit field cannot hold.
};

const Damage kDamages[] = {
    Damage::UnknownType, Damage::OutsideFile, Damage::TooWide};

const char * damage_name(Damage d) {
  return d == Damage::UnknownType ? "an unknown type"
      : d == Damage::OutsideFile  ? "values outside the file"
                                  : "a value wider than its field";
}

/** @p file (classic TIFF, either byte order) with its first directory's
 * Predictor entry, which it must have, damaged as @p d says. */
Bytes with_damaged_predictor(Bytes file, Damage d) {
  const bool be = file[0] == 'M';
  const size_t at = predictor_entry(file);
  EXPECT_NE(at, 0u);
  auto set16 = [&](size_t i, uint32_t v) {
    file[i] = (uint8_t)(be ? v >> 8 : v);
    file[i + 1u] = (uint8_t)(be ? v : v >> 8);
  };
  auto set32 = [&](size_t i, uint32_t v) {
    set16(i, be ? v >> 16 : v & 0xFFFFu);
    set16(i + 2u, be ? v & 0xFFFFu : v >> 16);
  };
  switch (d) {
  case Damage::UnknownType:
    set16(at + 2u, 99u);
    break;
  case Damage::OutsideFile:
    set16(at + 2u, 3u);
    set32(at + 4u, 3u);
    set32(at + 8u, 0xFFFFFF00u);
    break;
  case Damage::TooWide:
    set16(at + 2u, 4u);
    set32(at + 4u, 1u);
    set32(at + 8u, 65538u);
    break;
  }
  return file;
}

struct Diag {
  GIMG_Diag_Severity severity;
  uint32_t tag, item;
  size_t offset;
  std::string codec, text;
};

/** A load of @p file, lenient or strict, and a decode of item 0. */
struct Read {
  GIMG_Result load = GIMG_ERR_INTERNAL;
  GIMG_Result decode = GIMG_ERR_INTERNAL;
  std::vector<Diag> load_diags;
  size_t decode_diags = 0;
  uint32_t w = 0, h = 0;
  GIMG_Channel_Model model = GIMG_CHANNEL_UNKNOWN;
  unsigned channels = 0;
  Bytes pixels;  ///< Every row's bytes, the stride taken out.
};

Read read(const Bytes & file, bool strict = false,
    const GIMG_Limits * limits = nullptr) {
  Read out;
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory(file.data(), file.size(), &s) != GIMG_OK) {
    return out;
  }
  GIMG_Load_Options lo = GIMG_LOAD_OPTIONS_INIT;
  lo.strict = strict ? 1u : 0u;
  lo.limits = limits;
  GIMG_Diagnostics ld = GIMG_DIAGNOSTICS_INIT, dd = GIMG_DIAGNOSTICS_INIT;
  GIMG_Doc * doc = nullptr;
  out.load = gimg_doc_load(s, &lo, &ld, &doc);
  for (size_t i = 0; i < ld.count; i++) {
    const GIMG_Diagnostic & d = ld.items[i];
    out.load_diags.push_back({d.severity, d.chunk_or_tag_id, d.item_index,
        d.offset, d.codec_name ? d.codec_name : "",
        d.recommended_action ? d.recommended_action : ""});
  }
  if (out.load == GIMG_OK) {
    GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
    o.diagnostics = &dd;
    GIMG_Raster * r = nullptr;
    out.decode = gimg_item_decode(gimg_doc_item(doc, 0), &o, &r);
    out.decode_diags = dd.count;
    if (out.decode == GIMG_OK && r) {
      const GIMG_Pixel_Format * f = gimg_raster_format(r);
      out.w = gimg_raster_width(r);
      out.h = gimg_raster_height(r);
      out.model = f->channel_model;
      out.channels = f->channel_count;
      const size_t row = (size_t)out.w * gimg_raster_bytes_per_pixel(f);
      const uint8_t * p = (const uint8_t *)gimg_raster_pixels_const(r);
      for (uint32_t y = 0; y < out.h; y++) {
        const uint8_t * at = p + ((size_t)y * gimg_raster_stride_bytes(r));
        out.pixels.insert(out.pixels.end(), at, at + row);
      }
    }
    gimg_raster_destroy(r);
  }
  gimg_diagnostics_destroy(&ld);
  gimg_diagnostics_destroy(&dd);
  if (doc) { gimg_doc_destroy(doc); }
  gimg_stream_destroy(s);
  return out;
}

std::string listed(const std::vector<Diag> & ds) {
  std::string out;
  for (const Diag & d : ds) {
    out += (out.empty() ? "" : " | ") + d.text;
  }
  return out.empty() ? "(none)" : out;
}

/** A file whose Predictor the codec must ignore. */
struct Ignored {
  std::string name;
  Bytes base;  ///< The file with Predictor 1.
};

std::vector<Ent> page(uint32_t w, uint32_t h, std::vector<uint32_t> bits,
    uint32_t compression, uint32_t photometric) {
  return {{256, 4, {w}}, {257, 4, {h}}, {258, 3, bits}, {259, 3, {compression}},
      {262, 3, {photometric}}, {277, 3, {(uint32_t)bits.size()}},
      {278, 4, {h}}, {284, 3, {1u}}};
}

/** PackBits (section 9) of @p b as literal runs of at most 128 bytes. */
Bytes packbits(const Bytes & b) {
  Bytes o;
  for (size_t at = 0; at < b.size(); at += 128u) {
    const size_t n = std::min<size_t>(128u, b.size() - at);
    o.push_back((uint8_t)(n - 1u));
    o.insert(o.end(), b.begin() + (std::ptrdiff_t)at,
        b.begin() + (std::ptrdiff_t)(at + n));
  }
  return o;
}

/** A zlib stream (RFC 1950) of one stored Deflate block (RFC 1951 3.2.4). */
Bytes zlib_stored(const Bytes & in) {
  Bytes out = {0x78, 0x01, 0x01};
  put16(out, (uint32_t)in.size());
  put16(out, (uint32_t)(~in.size() & 0xFFFFu));
  out.insert(out.end(), in.begin(), in.end());
  uint32_t a = 1, b = 0;
  for (uint8_t c : in) {
    a = (a + c) % 65521u;
    b = (b + a) % 65521u;
  }
  const uint32_t adler = (b << 16) | a;
  for (int k = 3; k >= 0; k--) { out.push_back((uint8_t)(adler >> (8 * k))); }
  return out;
}

/** Section 14 over rows of @p row bytes, eight-bit samples @p stride apart. */
Bytes difference8(const Bytes & b, size_t row, size_t stride) {
  Bytes d = b;
  for (size_t r = 0; r < b.size(); r += row) {
    for (size_t i = r + stride; i < std::min(r + row, b.size()); i++) {
      d[i] = (uint8_t)(b[i] - b[i - stride]);
    }
  }
  return d;
}

/** Eight-bit samples no two neighbours of which are equal. */
Bytes samples(size_t n, uint32_t seed) {
  Bytes b(n);
  for (size_t i = 0; i < n; i++) {
    seed = 1664525u * seed + 1013904223u;
    b[i] = (uint8_t)(seed >> 24);
  }
  return b;
}

/** An 8x2 WhiteIsZero bilevel page: row 0 white, row 1 three white, two
 * black, three white. */
std::vector<Ent> bilevel(uint32_t compression) {
  return page(8, 2, {1u}, compression, 0u);
}

std::vector<Ignored> ignored_cases() {
  std::vector<Ignored> c;
  const Bytes gray = samples(6u * 3u, 11u);
  const Bytes rgb = samples(5u * 2u * 3u, 23u);
  c.push_back({"Compression 1, gray8", build(page(6, 3, {8u}, 1u, 1u), gray, 1)});
  c.push_back({"Compression 1, RGB8",
      build(page(5, 2, {8u, 8u, 8u}, 1u, 2u), rgb, 1)});
  c.push_back({"Compression 32773 (PackBits), gray8",
      build(page(6, 3, {8u}, 32773u, 1u), packbits(gray), 1)});
  c.push_back({"Compression 32773 (PackBits), RGB8",
      build(page(5, 2, {8u, 8u, 8u}, 32773u, 2u), packbits(rgb), 1)});
  // The CCITT strips code the 8x2 page bilevel() describes (T.4 Table 2 and
  // 3, and T.6's modes): modified Huffman rows on byte boundaries; one
  // dimensional Group 3 rows each after an EOL; Group 4, V0 for the white row
  // and horizontal mode then V0 for the other, and EOFB.
  c.push_back({"Compression 2 (CCITT modified Huffman)",
      build(bilevel(2u), {0x98, 0x8E, 0x00}, 1)});
  c.push_back({"Compression 3 (CCITT Group 3, one-dimensional)",
      build(bilevel(3u), {0x00, 0x19, 0x80, 0x0C, 0x70}, 1)});
  c.push_back({"Compression 4 (CCITT Group 4)",
      build(bilevel(4u), {0x98, 0xE0, 0x02, 0x00, 0x20}, 1)});
  c.push_back({"Compression 6 (old-style JPEG)",
      with_predictor(slurp("tiff_ojpeg_gray.tif"), 1)});
  c.push_back({"Compression 7 (JPEG)",
      with_predictor(slurp("tiff_jpeg_gray.tif"), 1)});
  c.push_back({"Compression 32809 (ThunderScan)",
      with_predictor(slurp("tiff_thunderscan.tif"), 1)});
  // SGILog: 2x2 LogL, row 0 two literal runs, row 1 two runs of two (the
  // codes TiffLogLuvBytes decodes), and one SGILog24 pixel pair.
  {
    std::vector<Ent> e = page(2, 2, {16u}, 34676u, 32844u);
    e.push_back({339, 3, {2u}});
    c.push_back({"Compression 34676 (SGILog), LogL",
        build(e, {0x02, 0x00, 0x40, 0x02, 0x00, 0x00, 0x80, 0xC1, 0x80, 0x23},
            1)});
  }
  {
    std::vector<Ent> e = page(2, 1, {32u, 32u, 32u}, 34677u, 32845u);
    e.push_back({339, 3, {3u, 3u, 3u}});
    c.push_back({"Compression 34677 (SGILog24), LogLuv",
        build(e, {0xC0, 0x3F, 0xFB, 0x5F, 0x1F, 0x40}, 1)});
  }
  return c;
}

/** Whether undoing horizontal differencing over @p r's decoded bytes, a
 * pixel's bytes apart, would change them: it leaves a row as it is only when
 * every byte but the last pixel's is zero. A stand-in at the raster's depth
 * for "the file has something a predictor would change"; that the codec's
 * own reading at the file's depth changes it is what the parent of the
 * change this test came with shows by failing. */
bool undoing_would_change(const Read & r) {
  if (r.w < 2u || r.h == 0u) { return false; }
  const size_t row = r.pixels.size() / r.h;
  const size_t px = row / r.w;
  for (uint32_t y = 0; y < r.h; y++) {
    for (size_t i = 0; i + px < row; i++) {
      if (r.pixels[(y * row) + i] != 0u) { return true; }
    }
  }
  return false;
}

} // namespace

TEST(TiffPredictor, EveryBaseFileReadsCleanlyAndCouldBeMisread) {
  // The controls the next test leans on: each file reads with Predictor 1,
  // with no diagnostic, and holds samples a predictor would change.
  for (const Ignored & c : ignored_cases()) {
    SCOPED_TRACE(c.name);
    ASSERT_FALSE(c.base.empty());
    const Read r = read(c.base);
    ASSERT_EQ(r.load, GIMG_OK) << listed(r.load_diags);
    ASSERT_EQ(r.decode, GIMG_OK);
    EXPECT_TRUE(r.load_diags.empty()) << listed(r.load_diags);
    EXPECT_EQ(r.decode_diags, 0u);
    EXPECT_TRUE(undoing_would_change(r));
  }
  // The CCITT strips are checked against the page they were coded from, so
  // that a wrong bit in them could not pass as two equally wrong pictures.
  const Bytes want = {255, 255, 255, 255, 255, 255, 255, 255,
      255, 255, 255, 0, 0, 255, 255, 255};
  int ccitt = 0;
  for (const Ignored & c : ignored_cases()) {
    if (c.name.rfind("Compression 2 (", 0) != 0 &&
        c.name.rfind("Compression 3 (", 0) != 0 &&
        c.name.rfind("Compression 4 (", 0) != 0) {
      continue;
    }
    SCOPED_TRACE(c.name);
    const Read r = read(c.base);
    ASSERT_EQ(r.channels, 1u);
    EXPECT_EQ(r.pixels, want);
    ccitt++;
  }
  EXPECT_EQ(ccitt, 3);
}

TEST(TiffPredictor, IsIgnoredWhereNoReaderAppliesOneAndReportedOnlyWhenUndefined) {
  for (const Ignored & c : ignored_cases()) {
    const Read base = read(c.base);
    ASSERT_EQ(base.decode, GIMG_OK) << c.name;
    // 2 and 3 are the values the format defines; 0 and 7 are not values at
    // all: they mean nothing under these compressions either, and are
    // damage.
    for (uint32_t pred : {2u, 3u, 0u, 7u}) {
      SCOPED_TRACE(c.name + ", Predictor " + std::to_string(pred));
      const Bytes file = with_predictor(c.base, pred);
      const size_t entry = predictor_entry(file);
      ASSERT_NE(entry, 0u);
      const Read r = read(file);
      ASSERT_EQ(r.load, GIMG_OK) << listed(r.load_diags);
      ASSERT_EQ(r.decode, GIMG_OK);
      EXPECT_EQ(r.pixels, base.pixels) << "the samples were not read as stored";
      EXPECT_EQ(r.model, base.model);
      EXPECT_EQ(r.decode_diags, 0u);
      const Read s = read(file, true);
      if (pred == 2u || pred == 3u) {
        // The field has no effect here, so the file is valid and nothing
        // was left out: no report, and a strict load reads the same picture.
        EXPECT_TRUE(r.load_diags.empty()) << listed(r.load_diags);
        ASSERT_EQ(s.load, GIMG_OK) << listed(s.load_diags);
        ASSERT_EQ(s.decode, GIMG_OK);
        EXPECT_TRUE(s.load_diags.empty()) << listed(s.load_diags);
        EXPECT_EQ(s.pixels, base.pixels);
        continue;
      }
      // A value no specification defines is damage whatever the
      // compression: one warning at the entry, refused when strict.
      ASSERT_EQ(r.load_diags.size(), 1u) << listed(r.load_diags);
      const Diag & d = r.load_diags[0];
      EXPECT_EQ(d.severity, GIMG_DIAG_WARNING);
      EXPECT_EQ(d.tag, 317u);
      EXPECT_EQ(d.offset, entry);
      EXPECT_EQ(d.item, 0u);
      EXPECT_EQ(d.codec, "tiff");
      EXPECT_EQ(d.text, kUndefinedIgnored);
      EXPECT_EQ(s.load, GIMG_ERR_CORRUPT);
      ASSERT_EQ(s.load_diags.size(), 1u) << listed(s.load_diags);
      EXPECT_EQ(s.load_diags[0].severity, GIMG_DIAG_ERROR);
      EXPECT_EQ(s.load_diags[0].text, kUndefinedIgnored);
    }
  }
}

TEST(TiffPredictor, DifferencedStripsUnderNoneAndPackBitsReadAsTheirDifferences) {
  // The case a reader could get wrong in the other direction: a writer that
  // differenced under a compression that applies none. Every reader measured
  // reads the differences, so this codec does, rather than a picture the next
  // reader would not show.
  const Bytes gray = samples(6u * 3u, 5u);
  const Bytes diff = difference8(gray, 6u, 1u);
  for (uint32_t compression : {1u, 32773u}) {
    SCOPED_TRACE("Compression " + std::to_string(compression));
    auto strip = [compression](const Bytes & b) {
      return compression == 1u ? b : packbits(b);
    };
    const Read differences =
        read(build(page(6, 3, {8u}, compression, 1u), strip(diff), 1));
    const Read tagged =
        read(build(page(6, 3, {8u}, compression, 1u), strip(diff), 2));
    ASSERT_EQ(tagged.decode, GIMG_OK);
    EXPECT_EQ(tagged.pixels, diff);
    EXPECT_EQ(tagged.pixels, differences.pixels);
    EXPECT_NE(tagged.pixels, gray);
    EXPECT_TRUE(tagged.load_diags.empty()) << listed(tagged.load_diags);
  }
}

TEST(TiffPredictor, IsUndoneUnderLzwAndDeflateAndOtherwiseRefusedThere) {
  const Bytes gray = samples(6u * 3u, 7u);
  const Bytes rgb = samples(5u * 2u * 3u, 9u);
  for (uint32_t compression : {8u, 32946u}) {
    for (int spp : {1, 3}) {
      SCOPED_TRACE("Compression " + std::to_string(compression) +
          (spp == 1 ? ", gray8" : ", RGB8"));
      const Bytes & s = spp == 1 ? gray : rgb;
      const std::vector<Ent> e = spp == 1
          ? page(6, 3, {8u}, compression, 1u)
          : page(5, 2, {8u, 8u, 8u}, compression, 2u);
      const size_t row = spp == 1 ? 6u : 15u;
      const Read plain = read(build(e, zlib_stored(s), 1));
      const Read undone = read(build(
          e, zlib_stored(difference8(s, row, (size_t)spp)), 2));
      ASSERT_EQ(plain.decode, GIMG_OK);
      ASSERT_EQ(undone.decode, GIMG_OK) << listed(undone.load_diags);
      EXPECT_EQ(undone.pixels, plain.pixels);
      EXPECT_TRUE(undone.load_diags.empty()) << listed(undone.load_diags);
      // A value no specification defines is damage, refused as CORRUPT by
      // either load; so is Technical Note 3's floating-point predictor on
      // integer samples, which contradicts the SampleFormat. (Until
      // 2026-11-30 all three were UNSUPPORTED, "not read yet".)
      for (uint32_t pred : {3u, 0u, 7u, 4u, 65535u}) {
        for (const bool strict : {false, true}) {
          const Read r = read(build(e, zlib_stored(s), (int)pred), strict);
          EXPECT_EQ(r.load, GIMG_ERR_CORRUPT) << pred;
          ASSERT_EQ(r.load_diags.size(), 1u) << pred;
          EXPECT_EQ(r.load_diags[0].severity, GIMG_DIAG_ERROR) << pred;
          EXPECT_EQ(r.load_diags[0].text,
              pred == 3u ? kFloatOnIntegers : kUndefinedRefused)
              << pred;
          EXPECT_EQ(r.load_diags[0].tag, 0u) << pred;
        }
      }
      // On floating-point samples the 3 is the note's own and the file a
      // valid one this codec does not undo: UNSUPPORTED, before the
      // SampleFormat's own refusal, which the control at Predictor 1 shows.
      std::vector<Ent> f = e;
      f[2].vals.assign((size_t)spp, 32u);
      f.push_back({339, 3, std::vector<uint32_t>((size_t)spp, 3u)});
      const Bytes floats = zlib_stored(samples(s.size() * 4u, 11u));
      const Read fp3 = read(build(f, floats, 3));
      EXPECT_EQ(fp3.load, GIMG_ERR_UNSUPPORTED);
      ASSERT_EQ(fp3.load_diags.size(), 1u);
      EXPECT_EQ(fp3.load_diags[0].text, kNotRead);
      const Read fp1 = read(build(f, floats, 1));
      EXPECT_EQ(fp1.load, GIMG_ERR_UNSUPPORTED);
      ASSERT_EQ(fp1.load_diags.size(), 1u);
      EXPECT_NE(fp1.load_diags[0].text, kNotRead);
    }
  }
  // LZW, from the fixtures: the same picture with and without the predictor,
  // and the undifferenced strips tagged 2 read as something else, undone.
  const Read lzw = read(slurp("tiff_16x8_lzw.tif"));
  const Read lzw2 = read(slurp("tiff_16x8_lzw_predictor.tif"));
  ASSERT_EQ(lzw.decode, GIMG_OK);
  ASSERT_EQ(lzw2.decode, GIMG_OK);
  EXPECT_EQ(lzw2.pixels, lzw.pixels);
  EXPECT_TRUE(lzw2.load_diags.empty()) << listed(lzw2.load_diags);
  const Read tagged = read(with_predictor(slurp("tiff_16x8_lzw.tif"), 2));
  ASSERT_EQ(tagged.decode, GIMG_OK);
  EXPECT_NE(tagged.pixels, lzw.pixels) << "the predictor was not undone";
  EXPECT_TRUE(tagged.load_diags.empty()) << listed(tagged.load_diags);
  const Read three = read(with_predictor(slurp("tiff_16x8_lzw.tif"), 3));
  EXPECT_EQ(three.load, GIMG_ERR_CORRUPT);
  for (uint32_t pred : {0u, 7u}) {
    const Read r = read(with_predictor(slurp("tiff_16x8_lzw.tif"), pred));
    EXPECT_EQ(r.load, GIMG_ERR_CORRUPT) << pred;
    ASSERT_EQ(r.load_diags.size(), 1u) << pred;
    EXPECT_EQ(r.load_diags[0].text, kUndefinedRefused) << pred;
  }
}

TEST(TiffPredictor, ADamagedEntryIsIgnoredWithAWarningWhereNoReaderAppliesOne) {
  // A damaged Predictor used to refuse the whole page under every
  // compression, as a tag that decides how the samples are read; under these
  // it decides nothing, since its value would be ignored whatever it was.
  for (const Ignored & c : ignored_cases()) {
    const Read base = read(c.base);
    ASSERT_EQ(base.decode, GIMG_OK) << c.name;
    for (Damage dmg : kDamages) {
      SCOPED_TRACE(c.name + ", " + damage_name(dmg));
      const Bytes file = with_damaged_predictor(with_predictor(c.base, 2), dmg);
      const size_t entry = predictor_entry(file);
      const Read r = read(file);
      ASSERT_EQ(r.load, GIMG_OK) << listed(r.load_diags);
      ASSERT_EQ(r.decode, GIMG_OK);
      EXPECT_EQ(r.pixels, base.pixels) << "the samples were not read as stored";
      EXPECT_EQ(r.model, base.model);
      EXPECT_EQ(r.decode_diags, 0u);
      ASSERT_EQ(r.load_diags.size(), 1u) << listed(r.load_diags);
      const Diag & d = r.load_diags[0];
      EXPECT_EQ(d.severity, GIMG_DIAG_WARNING);
      EXPECT_EQ(d.tag, 317u);
      EXPECT_EQ(d.offset, entry);
      EXPECT_EQ(d.item, 0u);
      EXPECT_EQ(d.codec, "tiff");
      EXPECT_EQ(d.text, kDamagedIgnored);

      const Read s = read(file, true);
      EXPECT_EQ(s.load, GIMG_ERR_CORRUPT);
      ASSERT_EQ(s.load_diags.size(), 1u) << listed(s.load_diags);
      EXPECT_EQ(s.load_diags[0].severity, GIMG_DIAG_ERROR);
      EXPECT_EQ(s.load_diags[0].text, kDamagedIgnored);
    }
  }
}

TEST(TiffPredictor, ADamagedEntryRefusesThePageWhereAReaderAppliesOne) {
  // Under LZW and Deflate the value decides how the samples are read, and a
  // page whose differencing cannot be known is refused as before: the
  // directory's offset for an entry that cannot be read, the entry's for a
  // value too wide. So is it under a compression this codec does not read,
  // which says nothing about whether a predictor applies.
  const Bytes gray = samples(6u * 3u, 7u);
  std::vector<std::pair<std::string, Bytes>> files;
  for (uint32_t compression : {8u, 32946u}) {
    files.push_back({"Compression " + std::to_string(compression),
        build(page(6, 3, {8u}, compression, 1u), zlib_stored(gray), 2)});
  }
  files.push_back({"Compression 5 (LZW), from the fixtures",
      slurp("tiff_16x8_lzw_predictor.tif")});
  files.push_back({"Compression 99, which this codec does not read",
      build(page(6, 3, {8u}, 99u, 1u), gray, 2)});
  for (const auto & f : files) {
    ASSERT_FALSE(f.second.empty()) << f.first;
    for (Damage dmg : kDamages) {
      SCOPED_TRACE(f.first + ", " + damage_name(dmg));
      const Bytes file = with_damaged_predictor(
          with_predictor(f.second, 2), dmg);
      const bool be = file[0] == 'M';
      for (bool strict : {false, true}) {
        const Read r = read(file, strict);
        EXPECT_EQ(r.load, GIMG_ERR_CORRUPT);
        ASSERT_EQ(r.load_diags.size(), 1u) << listed(r.load_diags);
        const Diag & d = r.load_diags[0];
        EXPECT_EQ(d.severity, GIMG_DIAG_ERROR);
        EXPECT_EQ(d.item, 0u);
        if (dmg == Damage::TooWide) {
          EXPECT_EQ(d.text, kDecisiveWide);
          EXPECT_EQ(d.offset, predictor_entry(file));
        } else {
          EXPECT_EQ(d.text, kDecisiveDamaged);
          EXPECT_EQ(d.offset, (size_t)get32(file, 4, be));
        }
      }
    }
  }
}

namespace {

/** Where the entry for @p tag is in @p file's first directory, or 0. */
size_t entry_of(const Bytes & file, uint32_t tag) {
  const bool be = file[0] == 'M';
  const size_t ifd = get32(file, 4, be);
  const size_t n = get16(file, ifd, be);
  for (size_t i = 0; i < n; i++) {
    const size_t at = ifd + 2u + (12u * i);
    if (get16(file, at, be) == tag) { return at; }
  }
  return 0;
}

/** @p file (little-endian, from build()) with the entry for @p tag given
 * @p type and @p count, its value or value offset left as it was. */
Bytes with_type(Bytes file, uint32_t tag, uint32_t type, uint32_t count) {
  const size_t at = entry_of(file, tag);
  EXPECT_NE(at, 0u) << "no entry " << tag;
  if (at == 0u) { return file; }
  file[at + 2u] = (uint8_t)type;
  file[at + 3u] = (uint8_t)(type >> 8);
  for (unsigned k = 0; k < 4u; k++) {
    file[at + 4u + k] = (uint8_t)(count >> (8u * k));
  }
  return file;
}

/** As with_type(), and the four value bytes set to @p value. */
Bytes with_entry(Bytes file, uint32_t tag, uint32_t type, uint32_t count,
    uint32_t value) {
  file = with_type(file, tag, type, count);
  const size_t at = entry_of(file, tag);
  for (unsigned k = 0; at != 0u && k < 4u; k++) {
    file[at + 8u + k] = (uint8_t)(value >> (8u * k));
  }
  return file;
}

const char kUnreadable[] =
    "a tag has a type this codec cannot size or values outside the file; "
    "it was skipped";

} // namespace

/*
 * Which refusal a damaged Predictor under LZW or Deflate yields to.
 *
 * Since 6bc128eb such an entry is judged once the whole directory has been
 * read, because the Compression that decides whether a Predictor applies may
 * come after it. So every later entry is read first, and what one of them
 * says comes before it. That order is the rule rather than a side effect: the
 * directory's own refusals - a damaged tag that decides how the samples are
 * read, a value past a limit - refuse the page whatever its Predictor says,
 * while the Predictor's damage refuses it only under LZW and Deflate. The
 * refusal that holds unconditionally is the one reported, wherever its entry
 * stands, before the Predictor's or after it; and the warnings of the entries
 * read on the way are kept, ahead of the Predictor's refusal. Before 6bc128eb
 * the first damaged entry in directory order refused the page on the spot.
 */
TEST(TiffPredictor, ADamagedEntryUnderDeflateYieldsToWhatTheDirectoryRefuses) {
  const Bytes gray = samples(6u * 3u, 11u);
  auto file_with = [&](std::vector<Ent> extra) {
    std::vector<Ent> e = page(6, 3, {8u}, 8u, 1u);
    e.insert(e.end(), extra.begin(), extra.end());
    return with_damaged_predictor(build(e, zlib_stored(gray), 2),
        Damage::UnknownType);
  };
  const Bytes alone = file_with({});
  const size_t directory = get32(alone, 4, false);

  // The control: the damaged Predictor alone refuses the page, as
  // ADamagedEntryRefusesThePageWhereAReaderAppliesOne shows.
  for (bool strict : {false, true}) {
    const Read r = read(alone, strict);
    EXPECT_EQ(r.load, GIMG_ERR_CORRUPT);
    ASSERT_EQ(r.load_diags.size(), 1u) << listed(r.load_diags);
    EXPECT_EQ(r.load_diags[0].text, kDecisiveDamaged);
    EXPECT_EQ(r.load_diags[0].offset, directory);
  }

  // A SampleFormat (339, after 317) holding a value wider than its field: a
  // tag that decides how the samples are read, refused whatever the
  // Predictor. Its refusal, at its entry, is the one reported.
  {
    const Bytes file = with_entry(file_with({{339, 3, {1u}}}), 339, 4u, 1u,
        65538u);
    for (bool strict : {false, true}) {
      SCOPED_TRACE(strict ? "SampleFormat, strict" : "SampleFormat");
      const Read r = read(file, strict);
      EXPECT_EQ(r.load, GIMG_ERR_CORRUPT);
      ASSERT_EQ(r.load_diags.size(), 1u) << listed(r.load_diags);
      EXPECT_EQ(r.load_diags[0].severity, GIMG_DIAG_ERROR);
      EXPECT_EQ(r.load_diags[0].text, kDecisiveWide);
      EXPECT_EQ(r.load_diags[0].offset, entry_of(file, 339));
    }
  }

  // The same damage in BitsPerSample (258, before 317): the same answer, so
  // where the entry stands does not decide which refusal is reported.
  {
    const Bytes file = with_entry(file_with({}), 258, 4u, 1u, 65538u);
    for (bool strict : {false, true}) {
      SCOPED_TRACE(strict ? "BitsPerSample, strict" : "BitsPerSample");
      const Read r = read(file, strict);
      EXPECT_EQ(r.load, GIMG_ERR_CORRUPT);
      ASSERT_EQ(r.load_diags.size(), 1u) << listed(r.load_diags);
      EXPECT_EQ(r.load_diags[0].text, kDecisiveWide);
      EXPECT_EQ(r.load_diags[0].offset, entry_of(file, 258));
    }
  }

  // A Copyright (33432, after 317) of sixteen bytes under a four-byte
  // max_metadata_size: GIMG_ERR_LIMIT at its entry, not the Predictor's
  // GIMG_ERR_CORRUPT.
  {
    // Four LONGs are sixteen bytes in the value pool; read as ASCII they
    // are a sixteen-byte notice.
    const Bytes fixed = with_type(
        file_with({{33432, 4, {0x6c6c6f50u, 0x6c6c6f50u, 0x6c6c6f50u, 0x6c6fu}}}),
        33432, 2u, 16u);
    GIMG_Limits limits = GIMG_LIMITS_INIT;
    limits.max_metadata_size = 4u;
    const Read plain = read(fixed);
    EXPECT_EQ(plain.load, GIMG_ERR_CORRUPT)
        << "without the limit the Predictor refuses the page";
    for (bool strict : {false, true}) {
      SCOPED_TRACE(strict ? "metadata limit, strict" : "metadata limit");
      const Read r = read(fixed, strict, &limits);
      EXPECT_EQ(r.load, GIMG_ERR_LIMIT);
      ASSERT_EQ(r.load_diags.size(), 1u) << listed(r.load_diags);
      EXPECT_EQ(r.load_diags[0].severity, GIMG_DIAG_ERROR);
      EXPECT_EQ(r.load_diags[0].text, "increase max_metadata_size");
      EXPECT_EQ(r.load_diags[0].offset, entry_of(fixed, 33432));
    }
  }

  // A Copyright that cannot be read (type 99): skipped with a warning, which
  // comes first, and then the Predictor refuses the page.
  {
    const Bytes file = with_entry(file_with({{33432, 4, {7u}}}), 33432, 99u,
        1u, 7u);
    for (bool strict : {false, true}) {
      SCOPED_TRACE(strict ? "unreadable Copyright, strict"
                          : "unreadable Copyright");
      const Read r = read(file, strict);
      EXPECT_EQ(r.load, GIMG_ERR_CORRUPT);
      ASSERT_EQ(r.load_diags.size(), 2u) << listed(r.load_diags);
      EXPECT_EQ(r.load_diags[0].severity, GIMG_DIAG_WARNING);
      EXPECT_EQ(r.load_diags[0].tag, 33432u);
      EXPECT_EQ(r.load_diags[0].text, kUnreadable);
      EXPECT_EQ(r.load_diags[0].offset, entry_of(file, 33432));
      EXPECT_EQ(r.load_diags[1].severity, GIMG_DIAG_ERROR);
      EXPECT_EQ(r.load_diags[1].text, kDecisiveDamaged);
      EXPECT_EQ(r.load_diags[1].offset, directory);
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
