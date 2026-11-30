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
 * A strict load or decode tells a damaged file from a valid one this
 * library's model cannot hold.
 *
 * Every recovery carries a GIMG_Diagnostic.cause: damage (the file breaks its
 * specification) is refused under strict with GIMG_ERR_CORRUPT, a valid file
 * stating what the model cannot hold with GIMG_ERR_UNSUPPORTED, and what was
 * left out for the default of a limit with GIMG_ERR_LIMIT. Until 2026-11-30
 * every one was GIMG_ERR_CORRUPT, which called a good file bad.
 *
 * Checked here: one valid-but-unrepresentable case and one damage case for
 * each codec that has the first kind, the warning and the error carrying the
 * same cause; a strict load that holds both kinds refusing for the damage
 * whichever came first; a nested payload's recovery keeping its cause when
 * the icon that holds it replays it; and, over every committed fixture, that
 * every recovery says what it was from and that a strict load refuses with
 * the result that says.
 */

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <dirent.h>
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

#if defined(_WIN32)
#include <sys/stat.h>
#endif

namespace {

using Bytes = std::vector<uint8_t>;

// ---------------------------------------------------------------------------
// Loading and decoding
// ---------------------------------------------------------------------------

/** What a load and a decode of item @p item said, with or without strict. */
struct Outcome {
  GIMG_Result load = GIMG_ERR_INTERNAL;
  GIMG_Result decode = GIMG_ERR_INTERNAL; ///< Of @p item, when the load worked.
  size_t items = 0;
  std::vector<GIMG_Diagnostic> load_said, decode_said;
};

Outcome run(const Bytes & file, bool strict_load, bool strict_decode,
    size_t item = 0, const GIMG_Limits * limits = nullptr) {
  Outcome out;
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Load_Options lo = GIMG_LOAD_OPTIONS_INIT;
  lo.strict = strict_load ? 1u : 0u;
  lo.limits = limits;
  GIMG_Diagnostics ld = GIMG_DIAGNOSTICS_INIT, dd = GIMG_DIAGNOSTICS_INIT;
  GIMG_Doc * doc = nullptr;
  out.load = gimg_doc_load(s, &lo, &ld, &doc);
  if (out.load == GIMG_OK) {
    out.items = gimg_doc_item_count(doc);
    GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
    o.strict = strict_decode ? 1u : 0u;
    o.diagnostics = &dd;
    GIMG_Raster * r = nullptr;
    out.decode = gimg_item_decode(gimg_doc_item(doc, item), &o, &r);
    gimg_raster_destroy(r);
  }
  out.load_said.assign(ld.items, ld.items + ld.count);
  out.decode_said.assign(dd.items, dd.items + dd.count);
  gimg_diagnostics_destroy(&ld);
  gimg_diagnostics_destroy(&dd);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
  return out;
}

std::string text(const GIMG_Diagnostic & d) {
  return d.recommended_action ? d.recommended_action : "(none)";
}

std::string all(const std::vector<GIMG_Diagnostic> & v) {
  std::string out;
  for (const GIMG_Diagnostic & d : v) {
    out += (out.empty() ? "" : " | ") + text(d) + " [cause " +
        std::to_string(d.cause) + "]";
  }
  return out.empty() ? "(nothing)" : out;
}

GIMG_Result refusal_of(uint8_t cause) {
  switch (cause) {
  case GIMG_DIAG_CAUSE_UNREPRESENTABLE: return GIMG_ERR_UNSUPPORTED;
  case GIMG_DIAG_CAUSE_MEMORY: return GIMG_ERR_OOM;
  case GIMG_DIAG_CAUSE_LIMIT: return GIMG_ERR_LIMIT;
  default: return GIMG_ERR_CORRUPT;
  }
}

/**
 * A load-time recovery: leniently exactly @p n warnings, the first of
 * @p cause and saying @p says (when not empty); under strict the load is
 * refused with @p refused and one error of that cause.
 */
void expect_load_recovery(const Bytes & file, size_t n, uint8_t cause,
    GIMG_Result refused, const std::string & says = "") {
  const Outcome lenient = run(file, false, false);
  ASSERT_EQ(lenient.load, GIMG_OK) << all(lenient.load_said);
  ASSERT_EQ(lenient.load_said.size(), n) << all(lenient.load_said);
  EXPECT_EQ(lenient.load_said[0].severity, GIMG_DIAG_WARNING);
  EXPECT_EQ(lenient.load_said[0].cause, cause) << all(lenient.load_said);
  if (!says.empty()) {
    EXPECT_NE(text(lenient.load_said[0]).find(says), std::string::npos)
        << text(lenient.load_said[0]);
  }
  const Outcome strict = run(file, true, false);
  EXPECT_EQ(strict.load, refused) << all(strict.load_said);
  ASSERT_EQ(strict.load_said.size(), 1u) << all(strict.load_said);
  EXPECT_EQ(strict.load_said[0].severity, GIMG_DIAG_ERROR);
  EXPECT_EQ(strict.load_said[0].cause, cause);
}

/** A decode-time recovery, as expect_load_recovery() for a load. */
void expect_decode_recovery(const Bytes & file, size_t item, uint8_t cause,
    GIMG_Result refused, const std::string & says) {
  const Outcome lenient = run(file, false, false, item);
  ASSERT_EQ(lenient.load, GIMG_OK) << all(lenient.load_said);
  ASSERT_EQ(lenient.decode, GIMG_OK) << all(lenient.decode_said);
  ASSERT_EQ(lenient.decode_said.size(), 1u) << all(lenient.decode_said);
  EXPECT_EQ(lenient.decode_said[0].severity, GIMG_DIAG_WARNING);
  EXPECT_EQ(lenient.decode_said[0].cause, cause);
  EXPECT_NE(text(lenient.decode_said[0]).find(says), std::string::npos)
      << text(lenient.decode_said[0]);
  const Outcome strict = run(file, false, true, item);
  ASSERT_EQ(strict.load, GIMG_OK);
  EXPECT_EQ(strict.decode, refused) << all(strict.decode_said);
  ASSERT_EQ(strict.decode_said.size(), 1u) << all(strict.decode_said);
  EXPECT_EQ(strict.decode_said[0].severity, GIMG_DIAG_ERROR);
  EXPECT_EQ(strict.decode_said[0].cause, cause);
}

// ---------------------------------------------------------------------------
// Byte builders
// ---------------------------------------------------------------------------

void put16(Bytes & b, uint32_t v) {
  b.push_back((uint8_t)v);
  b.push_back((uint8_t)(v >> 8));
}

void put32(Bytes & b, uint32_t v) {
  for (int i = 0; i < 4; i++) {
    b.push_back((uint8_t)(v >> (8 * i)));
  }
}

void put32be(Bytes & b, uint32_t v) {
  for (int i = 3; i >= 0; i--) {
    b.push_back((uint8_t)(v >> (8 * i)));
  }
}

/** One TIFF directory entry: SHORT (3), LONG (4) or RATIONAL (5) values. */
struct Ent {
  uint16_t tag, type;
  std::vector<uint32_t> v; ///< RATIONALs as numerator, denominator pairs.
};

/** A little-endian classic TIFF of one directory per page, each page a 2x2
 * eight-bit gray strip of its own, with the entries @p pages give beside the
 * baseline ones, and each page's SubIFDs pointing at the pages @p levels
 * names (whose directories are not chained). */
Bytes tiff(const std::vector<std::vector<Ent>> & pages,
    const std::vector<std::vector<size_t>> & levels = {}) {
  Bytes f = {'I', 'I'};
  put16(f, 42);
  put32(f, 0); // First directory, patched.
  std::vector<uint32_t> strip_at;
  for (size_t p = 0; p < pages.size(); p++) {
    strip_at.push_back((uint32_t)f.size());
    for (int i = 0; i < 4; i++) {
      f.push_back((uint8_t)(16 * p + 40 * i));
    }
  }
  std::vector<size_t> dir_at(pages.size()), next_at(pages.size()), sub_at(pages.size(), 0);
  for (size_t p = 0; p < pages.size(); p++) {
    std::vector<Ent> e = {{256, 4, {2}}, {257, 4, {2}}, {258, 3, {8}},
        {259, 3, {1}}, {262, 3, {1}}, {273, 4, {strip_at[p]}}, {277, 3, {1}},
        {278, 4, {2}}, {279, 4, {4}}};
    // A page's own entry replaces the baseline one of its tag.
    for (const Ent & x : pages[p]) {
      e.erase(std::remove_if(e.begin(), e.end(),
                  [&](const Ent & y) { return y.tag == x.tag; }),
          e.end());
      e.push_back(x);
    }
    const bool has_levels = p < levels.size() && !levels[p].empty();
    if (has_levels) {
      e.push_back({330, 4, std::vector<uint32_t>(levels[p].size(), 0u)});
    }
    std::sort(e.begin(), e.end(),
        [](const Ent & a, const Ent & b) { return a.tag < b.tag; });
    // The values that do not fit in an entry go before the directory.
    std::vector<uint32_t> value_at(e.size(), 0u);
    for (size_t i = 0; i < e.size(); i++) {
      const size_t bytes = e[i].type == 3 ? 2u * e[i].v.size() : 4u * e[i].v.size();
      if (bytes > 4u) {
        if (f.size() & 1u) { f.push_back(0); }
        value_at[i] = (uint32_t)f.size();
        if (e[i].tag == 330) { sub_at[p] = f.size(); }
        for (uint32_t x : e[i].v) {
          if (e[i].type == 3) { put16(f, x); } else { put32(f, x); }
        }
      }
    }
    if (f.size() & 1u) { f.push_back(0); }
    dir_at[p] = f.size();
    put16(f, (uint32_t)e.size());
    for (size_t i = 0; i < e.size(); i++) {
      put16(f, e[i].tag);
      put16(f, e[i].type);
      put32(f, e[i].type == 5 ? (uint32_t)e[i].v.size() / 2u : (uint32_t)e[i].v.size());
      const size_t bytes = e[i].type == 3 ? 2u * e[i].v.size() : 4u * e[i].v.size();
      if (bytes > 4u) {
        put32(f, value_at[i]);
      } else {
        Bytes inl;
        for (uint32_t x : e[i].v) {
          if (e[i].type == 3) { put16(inl, x); } else { put32(inl, x); }
        }
        inl.resize(4, 0);
        f.insert(f.end(), inl.begin(), inl.end());
        if (e[i].tag == 330) { sub_at[p] = f.size() - 4u; }
      }
    }
    next_at[p] = f.size();
    put32(f, 0);
  }
  auto patch = [&](size_t at, uint32_t v) {
    for (int i = 0; i < 4; i++) { f[at + i] = (uint8_t)(v >> (8 * i)); }
  };
  // Chain every page that is nobody's level; point each SubIFDs at its own.
  std::vector<bool> is_level(pages.size(), false);
  for (size_t p = 0; p < levels.size(); p++) {
    for (size_t l = 0; l < levels[p].size(); l++) {
      is_level[levels[p][l]] = true;
      patch(sub_at[p] + 4u * l, (uint32_t)dir_at[levels[p][l]]);
    }
  }
  size_t prev = 4;
  for (size_t p = 0; p < pages.size(); p++) {
    if (is_level[p]) { continue; }
    patch(prev, (uint32_t)dir_at[p]);
    prev = next_at[p];
  }
  return f;
}

Ent rational(uint16_t tag, uint32_t num, uint32_t den) { return {tag, 5, {num, den}}; }

/** A pixel aspect ratio whose lowest terms pass 32 bits: XResolution
 * 1/4294967294 and YResolution 4294967295, so the ratio is 4294967295 x
 * 4294967294 to 1. A valid file. */
std::vector<Ent> too_wide_a_ratio() {
  return {{296, 3, {1}}, rational(282, 1, 4294967294u),
      rational(283, 4294967295u, 1)};
}

/** A ResolutionUnit TIFF 6.0 does not define: damage. */
std::vector<Ent> undefined_unit() {
  return {{296, 3, {9}}, rational(282, 72, 1), rational(283, 72, 1)};
}

Bytes read_file(const std::string & path) {
  std::ifstream f(path, std::ios::binary);
  return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

std::string data_root() { return std::string(GIMG_TEST_DATA_JPEG) + "/.."; }

/** PNG chunk of @p type around @p data, with its CRC. */
Bytes png_chunk(const char * type, const Bytes & data) {
  static uint32_t table[256];
  static bool made = false;
  if (!made) {
    for (uint32_t n = 0; n < 256; n++) {
      uint32_t c = n;
      for (int k = 0; k < 8; k++) { c = (c & 1u) ? 0xEDB88320u ^ (c >> 1) : c >> 1; }
      table[n] = c;
    }
    made = true;
  }
  Bytes out;
  put32be(out, (uint32_t)data.size());
  Bytes body(type, type + 4);
  body.insert(body.end(), data.begin(), data.end());
  uint32_t crc = 0xFFFFFFFFu;
  for (uint8_t b : body) { crc = table[(crc ^ b) & 0xFFu] ^ (crc >> 8); }
  out.insert(out.end(), body.begin(), body.end());
  put32be(out, crc ^ 0xFFFFFFFFu);
  return out;
}

/** A text chunk's payload: the keyword "Description", its NUL, and @p n
 * bytes of text. Made whole at its size, which GCC's -Warray-bounds reads a
 * resize of an initializer list wrongly for. */
Bytes description_of(size_t n) {
  static const char kw[] = "Description";
  Bytes b(sizeof kw + n, 'x');
  std::memcpy(b.data(), kw, sizeof kw);
  return b;
}

/** A PNG of one gray pixel whose ancillary chunks before IDAT are @p extra. */
Bytes png_gray(const std::vector<Bytes> & extra) {
  Bytes f = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  Bytes ihdr;
  put32be(ihdr, 1);
  put32be(ihdr, 1);
  ihdr.insert(ihdr.end(), {8, 0, 0, 0, 0});
  const Bytes c = png_chunk("IHDR", ihdr);
  f.insert(f.end(), c.begin(), c.end());
  for (const Bytes & e : extra) { f.insert(f.end(), e.begin(), e.end()); }
  // zlib stored block of the one row: filter 0, sample 0x80.
  const Bytes idat = {0x78, 0x01, 0x01, 0x02, 0x00, 0xFD, 0xFF, 0x00, 0x80,
      0x00, 0x82, 0x00, 0x81};
  const Bytes d = png_chunk("IDAT", idat);
  f.insert(f.end(), d.begin(), d.end());
  const Bytes end = png_chunk("IEND", {});
  f.insert(f.end(), end.begin(), end.end());
  return f;
}

} // namespace

// ---------------------------------------------------------------------------
// TIFF
// ---------------------------------------------------------------------------

TEST(StrictCause, ATiffRatioTooWideForThirtyTwoBitsIsUnsupportedNotCorrupt) {
  expect_load_recovery(tiff({too_wide_a_ratio()}), 1u,
      GIMG_DIAG_CAUSE_UNREPRESENTABLE, GIMG_ERR_UNSUPPORTED, "past 32 bits");
}

TEST(StrictCause, AnUndefinedTiffResolutionUnitIsDamage) {
  // The control beside the one above: the same tags, one of them a value
  // the specification does not define.
  expect_load_recovery(tiff({undefined_unit()}), 1u, GIMG_DIAG_CAUSE_DAMAGE,
      GIMG_ERR_CORRUPT, "ResolutionUnit");
}

TEST(StrictCause, ATiffLevelInAFormThisCodecDoesNotReadIsUnsupported) {
  // A reduced-resolution SubIFD of 2-sample gray (gray and alpha, which this
  // codec does not read): dropped, and the page loads; a valid file the
  // model cannot hold. The refusals it gave on the way become warnings of
  // that cause, as does the one that says it was dropped.
  const Bytes file = tiff({{}, {{277, 3, {2}}, {258, 3, {8, 8}}, {338, 3, {2}}}},
      {{1}});
  const Outcome lenient = run(file, false, false);
  ASSERT_EQ(lenient.load, GIMG_OK) << all(lenient.load_said);
  ASSERT_FALSE(lenient.load_said.empty());
  for (const GIMG_Diagnostic & d : lenient.load_said) {
    EXPECT_EQ(d.severity, GIMG_DIAG_WARNING);
    EXPECT_EQ(d.cause, GIMG_DIAG_CAUSE_UNREPRESENTABLE) << text(d);
  }
  const Outcome strict = run(file, true, false);
  EXPECT_EQ(strict.load, GIMG_ERR_UNSUPPORTED) << all(strict.load_said);
  ASSERT_EQ(strict.load_said.size(), 1u);
  EXPECT_EQ(strict.load_said[0].cause, GIMG_DIAG_CAUSE_UNREPRESENTABLE);
}

TEST(StrictCause, AStrictLoadRefusesDamageWhereverItComesInTheFile) {
  // The level's recovery (unrepresentable) is said first, while page 0 is
  // read; page 1's damage after it. A file with damage is not a valid one,
  // so strict refuses it as damage, naming the damage, in the place of the
  // first recovery.
  const std::vector<Ent> level = {{277, 3, {2}}, {258, 3, {8, 8}}, {338, 3, {2}}};
  const Bytes file = tiff({{}, level, undefined_unit()}, {{1}});
  const Outcome lenient = run(file, false, false);
  ASSERT_EQ(lenient.load, GIMG_OK);
  ASSERT_GE(lenient.load_said.size(), 2u) << all(lenient.load_said);
  EXPECT_EQ(lenient.load_said.front().cause, GIMG_DIAG_CAUSE_UNREPRESENTABLE)
      << "the fixture no longer says the unrepresentable first";
  EXPECT_EQ(lenient.load_said.back().cause, GIMG_DIAG_CAUSE_DAMAGE);
  const Outcome strict = run(file, true, false);
  EXPECT_EQ(strict.load, GIMG_ERR_CORRUPT) << all(strict.load_said);
  ASSERT_EQ(strict.load_said.size(), 1u) << all(strict.load_said);
  EXPECT_EQ(strict.load_said[0].severity, GIMG_DIAG_ERROR);
  EXPECT_EQ(strict.load_said[0].cause, GIMG_DIAG_CAUSE_DAMAGE);
  EXPECT_NE(text(strict.load_said[0]).find("ResolutionUnit"), std::string::npos)
      << text(strict.load_said[0]);
  // And the other order: the damage first, then a page whose ratio is too
  // wide. Damage again.
  const Bytes other = tiff({undefined_unit(), too_wide_a_ratio()});
  const Outcome s2 = run(other, true, false);
  EXPECT_EQ(s2.load, GIMG_ERR_CORRUPT) << all(s2.load_said);
  ASSERT_EQ(s2.load_said.size(), 1u);
  EXPECT_EQ(s2.load_said[0].cause, GIMG_DIAG_CAUSE_DAMAGE);
}

TEST(StrictCause, TiffMetadataPastTheDefaultGuardIsALimit) {
  // An ImageDescription past the default of max_metadata_size, with no limit
  // set: dropped, and said as left out for a limit; strict is
  // GIMG_ERR_LIMIT. With the limit set high enough it is kept and nothing is
  // said.
  Bytes desc(4u * 1024u * 1024u + 2u, 'a');
  desc.back() = 0;
  // One page with the description in a pool after the strip.
  Bytes g = {'I', 'I'};
  put16(g, 42);
  put32(g, 8);
  const uint32_t strip = 8u + 2u + 10u * 12u + 4u;
  const uint32_t text_at = strip + 4u;
  put16(g, 10);
  const Ent ents[] = {{256, 4, {2}}, {257, 4, {2}}, {258, 3, {8}}, {259, 3, {1}},
      {262, 3, {1}}, {270, 2, {(uint32_t)desc.size(), text_at}},
      {273, 4, {strip}}, {277, 3, {1}}, {278, 4, {2}}, {279, 4, {4}}};
  for (const Ent & e : ents) {
    put16(g, e.tag);
    put16(g, e.type);
    if (e.type == 2) {
      put32(g, e.v[0]);
      put32(g, e.v[1]);
      continue;
    }
    put32(g, 1);
    if (e.type == 3) { put16(g, e.v[0]); put16(g, 0); } else { put32(g, e.v[0]); }
  }
  put32(g, 0);
  ASSERT_EQ(g.size(), strip);
  g.insert(g.end(), {0, 64, 128, 255});
  g.insert(g.end(), desc.begin(), desc.end());
  expect_load_recovery(g, 1u, GIMG_DIAG_CAUSE_LIMIT, GIMG_ERR_LIMIT,
      "larger than any real one");
  GIMG_Limits limits = GIMG_LIMITS_INIT;
  limits.max_metadata_size = 8u * 1024u * 1024u;
  const Outcome raised = run(g, true, false, 0, &limits);
  EXPECT_EQ(raised.load, GIMG_OK) << all(raised.load_said);
  EXPECT_TRUE(raised.load_said.empty());
}

// ---------------------------------------------------------------------------
// PNG, BMP and the colour descriptions are in test_color_description_load.cpp
// (a gamma outside 0.01 to 100 is unsupported, a white point or primaries
// that are no colour space are damage). Here: a load's text chunk.
// ---------------------------------------------------------------------------

TEST(StrictCause, APngDescriptionLongerThanTheCodecReadsIsUnsupported) {
  const Bytes text = description_of(1024u * 1024u + 1u);
  expect_load_recovery(png_gray({png_chunk("tEXt", text)}), 1u,
      GIMG_DIAG_CAUSE_UNREPRESENTABLE, GIMG_ERR_UNSUPPORTED,
      "could not be decoded");
}

TEST(StrictCause, APngDescriptionWithACompressionPngDoesNotDefineIsDamage) {
  // zTXt names compression method 0 only (PNG 11.3.3.3); 1 is no method.
  Bytes z = {'D', 'e', 's', 'c', 'r', 'i', 'p', 't', 'i', 'o', 'n', 0, 1,
      0x78, 0x01, 0x03, 0x00, 0x00, 0x00, 0x00, 0x01};
  expect_load_recovery(png_gray({png_chunk("zTXt", z)}), 1u,
      GIMG_DIAG_CAUSE_DAMAGE, GIMG_ERR_CORRUPT, "could not be decoded");
}

TEST(StrictCause, AProfileWhoseCurvesPassAGammaOfOneHundredIsUnsupported) {
  // The control profile's three TRCs are each one gamma, 2.2 (0x0233 as
  // u8Fixed8). Patched to 200 the profile is still a valid ICC profile, and
  // one whose curves this library does not apply; a profile whose colorants
  // describe no colour space (jpeg_profile_zero_red.jpg, in
  // test_color_description_load.cpp) is damage.
  Bytes f = read_file(data_root() + "/color/jpeg_control_profile.jpg");
  ASSERT_FALSE(f.empty());
  const Outcome control = run(f, true, true);
  ASSERT_EQ(control.load, GIMG_OK) << all(control.load_said);
  ASSERT_TRUE(control.load_said.empty());
  size_t patched = 0;
  for (size_t i = 0; i + 14u <= f.size(); i++) {
    if (std::memcmp(&f[i], "curv", 4) == 0 && f[i + 8] == 0 && f[i + 9] == 0 &&
        f[i + 10] == 0 && f[i + 11] == 1) {
      f[i + 12] = 0xC8; // 200.0
      f[i + 13] = 0x00;
      patched++;
    }
  }
  ASSERT_EQ(patched, 3u);
  expect_load_recovery(f, 1u, GIMG_DIAG_CAUSE_UNREPRESENTABLE,
      GIMG_ERR_UNSUPPORTED, "exponent outside 0.01 to 100");
}

// ---------------------------------------------------------------------------
// ICO: a payload's own recovery keeps its cause through the icon
// ---------------------------------------------------------------------------

TEST(StrictCause, AnIconPayloadsUnrepresentableRecoveryKeepsItsCause) {
  // The PNG of a gAMA outside 0.01 to 100 as the icon's one entry: the PNG
  // decode's recovery, replayed by the icon's, is still unsupported rather
  // than damage.
  const Bytes png = read_file(data_root() + "/color/png_gama_too_high.png");
  ASSERT_FALSE(png.empty());
  // The PNG's own size, for the directory.
  const uint32_t w = (uint32_t)png[16] << 24 | (uint32_t)png[17] << 16 |
      (uint32_t)png[18] << 8 | png[19];
  const uint32_t h = (uint32_t)png[20] << 24 | (uint32_t)png[21] << 16 |
      (uint32_t)png[22] << 8 | png[23];
  ASSERT_LE(w, 256u);
  ASSERT_LE(h, 256u);
  Bytes ico;
  put16(ico, 0);
  put16(ico, 1);
  put16(ico, 1);
  ico.push_back((uint8_t)(w & 0xFFu));
  ico.push_back((uint8_t)(h & 0xFFu));
  ico.insert(ico.end(), {0, 0});
  put16(ico, 1);
  put16(ico, 32);
  put32(ico, (uint32_t)png.size());
  put32(ico, 22);
  ico.insert(ico.end(), png.begin(), png.end());
  expect_decode_recovery(ico, 0, GIMG_DIAG_CAUSE_UNREPRESENTABLE,
      GIMG_ERR_UNSUPPORTED, "gamma");
}

TEST(StrictCause, AnIconPayloadsLoadRecoveryIsReplayedWithItsCause) {
  // A PNG entry whose Description is longer than the PNG codec reads: its
  // load's recovery, unrepresentable, is replayed by the icon's decode, and
  // a strict decode refuses it as unsupported, not damaged. And a PNG entry
  // whose Description names a compression PNG does not define, the control:
  // damage.
  for (const bool valid : {true, false}) {
    SCOPED_TRACE(valid ? "too long" : "no such compression");
    Bytes chunk = description_of(valid ? 1024u * 1024u + 1u : 0u);
    if (!valid) {
      chunk.insert(chunk.end(), {1, 0x78, 0x01, 0x03, 0x00, 0x00, 0x00, 0x00, 0x01});
    }
    const Bytes png = png_gray({png_chunk(valid ? "tEXt" : "zTXt", chunk)});
    Bytes ico;
    put16(ico, 0);
    put16(ico, 1);
    put16(ico, 1);
    ico.insert(ico.end(), {1, 1, 0, 0});
    put16(ico, 1);
    put16(ico, 32);
    put32(ico, (uint32_t)png.size());
    put32(ico, 22);
    ico.insert(ico.end(), png.begin(), png.end());
    expect_decode_recovery(ico, 0,
        valid ? GIMG_DIAG_CAUSE_UNREPRESENTABLE : GIMG_DIAG_CAUSE_DAMAGE,
        valid ? GIMG_ERR_UNSUPPORTED : GIMG_ERR_CORRUPT, "could not be decoded");
  }
}

// ---------------------------------------------------------------------------
// WebP: a frame duration past what an item holds
// ---------------------------------------------------------------------------

namespace {

/** A two-frame animated WebP from this library's writer. */
Bytes webp_animation() {
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_create(&doc), GIMG_OK);
  EXPECT_EQ(gimg_doc_set_item_count(doc, 2), GIMG_OK);
  for (size_t i = 0; i < 2; i++) {
    GIMG_Raster * r = nullptr;
    EXPECT_EQ(gimg_raster_create(4, 4, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED,
                  nullptr, 0, &r),
        GIMG_OK);
    uint8_t * p = (uint8_t *)gimg_raster_pixels(r);
    for (size_t k = 0; k < gimg_raster_stride_bytes(r) * 4u; k++) {
      p[k] = (k % 4u) == 3u ? 255u : (uint8_t)(40u * i + k);
    }
    EXPECT_EQ(gimg_item_set_raster(gimg_doc_item(doc, i), r), GIMG_OK);
    EXPECT_EQ(gimg_item_set_frame_delay(gimg_doc_item(doc, i), 100, 1000),
        GIMG_OK);
  }
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&s), GIMG_OK);
  GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
  o.webp_lossless = 1;
  EXPECT_EQ(gimg_doc_save(doc, s, "webp", &o, nullptr), GIMG_OK);
  const void * buf = nullptr;
  size_t size = 0;
  EXPECT_EQ(gimg_stream_output_buffer(s, &buf, &size), GIMG_OK);
  Bytes out((const uint8_t *)buf, (const uint8_t *)buf + size);
  gimg_stream_destroy(s);
  gimg_doc_destroy(doc);
  return out;
}

/** Set the Frame Duration of the @p n th ANMF chunk (24 bits, at payload
 * offset 12) to @p ms. False when there is no such chunk. */
bool set_duration(Bytes & f, size_t n, uint32_t ms) {
  size_t at = 12, seen = 0;
  while (at + 8u <= f.size()) {
    const uint32_t size = f[at + 4] | (uint32_t)f[at + 5] << 8 |
        (uint32_t)f[at + 6] << 16 | (uint32_t)f[at + 7] << 24;
    if (std::memcmp(&f[at], "ANMF", 4) == 0) {
      if (seen++ == n) {
        f[at + 8 + 12] = (uint8_t)ms;
        f[at + 8 + 13] = (uint8_t)(ms >> 8);
        f[at + 8 + 14] = (uint8_t)(ms >> 16);
        return true;
      }
    }
    at += 8u + size + (size & 1u);
  }
  return false;
}

} // namespace

TEST(StrictCause, AWebpFrameDurationPastWhatAnItemHoldsIsUnsupported) {
  Bytes f = webp_animation();
  ASSERT_FALSE(f.empty());
  const Outcome control = run(f, true, true);
  ASSERT_EQ(control.load, GIMG_OK) << all(control.load_said);
  ASSERT_TRUE(control.load_said.empty()) << all(control.load_said);
  ASSERT_TRUE(set_duration(f, 1, 70000u));
  expect_load_recovery(f, 1u, GIMG_DIAG_CAUSE_UNREPRESENTABLE,
      GIMG_ERR_UNSUPPORTED, "frame duration");
}

TEST(StrictCause, WebpBytesThatFormNoChunkAreDamage) {
  Bytes f = webp_animation();
  ASSERT_FALSE(f.empty());
  // Three bytes past the last chunk, counted in the RIFF size.
  f.insert(f.end(), {1, 2, 3});
  const uint32_t riff = (uint32_t)f.size() - 8u;
  for (int i = 0; i < 4; i++) { f[4 + i] = (uint8_t)(riff >> (8 * i)); }
  expect_load_recovery(f, 1u, GIMG_DIAG_CAUSE_DAMAGE, GIMG_ERR_CORRUPT,
      "do not form a chunk");
}

// ---------------------------------------------------------------------------
// Every committed fixture
// ---------------------------------------------------------------------------

namespace {

bool is_directory(const std::string & dir, const struct dirent * e) {
#if defined(_WIN32)
  struct stat st;
  return stat((dir + "/" + e->d_name).c_str(), &st) == 0 && S_ISDIR(st.st_mode);
#else
  (void)dir;
  return e->d_type == DT_DIR;
#endif
}

void collect(const std::string & dir, std::vector<std::string> * out) {
  DIR * d = opendir(dir.c_str());
  if (!d) { return; }
  while (struct dirent * e = readdir(d)) {
    const std::string n = e->d_name;
    if (n == "." || n == "..") { continue; }
    if (is_directory(dir, e)) {
      collect(dir + "/" + n, out);
      continue;
    }
    for (const char * ext : {".jpg", ".png", ".bmp", ".gif", ".tif", ".ico",
             ".cur", ".webp"}) {
      const size_t el = std::strlen(ext);
      if (n.size() > el && n.compare(n.size() - el, el, ext) == 0) {
        out->push_back(dir + "/" + n);
      }
    }
  }
  closedir(d);
}

} // namespace

TEST(StrictCause, EveryFixtureSaysWhatEachRecoveryWasFromAndStrictAgrees) {
  std::vector<std::string> files;
  // The committed fixtures, and the ones `make oracle-tools` writes or
  // fetches beside them (the libtiff sample set, the fax and LogLuv files),
  // where they are there.
  for (const char * sub : {"jpeg", "png", "bmp", "gif", "tiff", "ico", "webp",
           "color", "tiff-corpus", "tiff-fax", "tiff-logluv", "tiff-depth"}) {
    collect(data_root() + "/" + sub, &files);
  }
  std::sort(files.begin(), files.end());
  ASSERT_GT(files.size(), 200u) << "the fixtures were not found under "
                                << data_root();
  size_t loaded = 0, load_recoveries = 0, decode_recoveries = 0;
  size_t by_cause[GIMG_DIAG_CAUSE_COUNT] = {};
  for (const std::string & path : files) {
    SCOPED_TRACE(path);
    const Bytes bytes = read_file(path);
    const Outcome lenient = run(bytes, false, false);
    if (lenient.load != GIMG_OK) {
      continue; // Refused outright: no recovery to classify.
    }
    loaded++;
    bool damage = false;
    const GIMG_Diagnostic * first = nullptr;
    for (const GIMG_Diagnostic & d : lenient.load_said) {
      if (d.severity != GIMG_DIAG_WARNING) { continue; }
      load_recoveries++;
      ASSERT_GT(d.cause, GIMG_DIAG_CAUSE_NONE) << "a load recovery with no cause: " << text(d);
      ASSERT_LT(d.cause, GIMG_DIAG_CAUSE_COUNT) << text(d);
      by_cause[d.cause]++;
      damage = damage || d.cause == GIMG_DIAG_CAUSE_DAMAGE;
      if (!first) { first = &d; }
    }
    for (const GIMG_Diagnostic & d : lenient.decode_said) {
      if (d.severity != GIMG_DIAG_WARNING) { continue; }
      decode_recoveries++;
      ASSERT_GT(d.cause, GIMG_DIAG_CAUSE_NONE) << "a decode recovery with no cause: " << text(d);
      ASSERT_LT(d.cause, GIMG_DIAG_CAUSE_COUNT) << text(d);
      by_cause[d.cause]++;
    }
    const Outcome strict = run(bytes, true, false);
    if (!first) {
      EXPECT_EQ(strict.load, GIMG_OK) << all(strict.load_said);
      continue;
    }
    const GIMG_Result want = damage ? GIMG_ERR_CORRUPT : refusal_of(first->cause);
    EXPECT_EQ(strict.load, want) << all(lenient.load_said);
    ASSERT_FALSE(strict.load_said.empty());
    EXPECT_EQ(strict.load_said.back().severity, GIMG_DIAG_ERROR);
    EXPECT_EQ(refusal_of(strict.load_said.back().cause), want);
  }
  std::printf("  %zu fixtures loaded of %zu; %zu load and %zu decode recoveries: "
              "%zu damage, %zu unrepresentable, %zu memory, %zu limit\n",
      loaded, files.size(), load_recoveries, decode_recoveries,
      by_cause[GIMG_DIAG_CAUSE_DAMAGE], by_cause[GIMG_DIAG_CAUSE_UNREPRESENTABLE],
      by_cause[GIMG_DIAG_CAUSE_MEMORY], by_cause[GIMG_DIAG_CAUSE_LIMIT]);
  EXPECT_GT(by_cause[GIMG_DIAG_CAUSE_DAMAGE], 0u);
  EXPECT_GT(by_cause[GIMG_DIAG_CAUSE_UNREPRESENTABLE], 0u);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
