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
 * PNG's rules about how often a chunk may appear and where (PNG 5.6, Table 7),
 * where a PNG editor puts what it copies (14.2), and what an edit makes of
 * cLLI.
 *
 * The readings pinned here were measured on files of the same shapes with
 * libpng 1.6.48 (through ImageMagick 7.1.1-43 and netpbm), image-rs and
 * Pillow 11.1.0:
 *
 * - of two copies of a chunk allowed once, libpng and image-rs use the first
 *   and Pillow the last;
 * - a chunk out of its place is ignored by libpng (and, for tRNS, image-rs)
 *   and read by Pillow, except an eXIf after IDAT, which all of them read;
 * - for APNG chunks out of order no reference animates the file as it stands:
 *   libpng and Go read the static image, image-rs and Pillow mostly refuse.
 *   PNG 13.1 has a decoder display the static image.
 *
 * pngcheck 3.0.3 refuses each of these files (it does not know APNG's order).
 * Every file here is built by hand with the library's own chunk writer.
 */

#include <cstdint>
#include <cstring>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/ops.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <string>
#include <vector>

#include "../../src/codec/png/png_internal.h"

namespace {

using Bytes = std::vector<uint8_t>;

struct Chunk {
  std::string type;
  Bytes data;
  bool operator==(const Chunk & o) const {
    return type == o.type && data == o.data;
  }
};
using Chunks = std::vector<Chunk>;

uint32_t type_id(const std::string & t) {
  return ((uint32_t)(uint8_t)t[0] << 24) | ((uint32_t)(uint8_t)t[1] << 16) |
      ((uint32_t)(uint8_t)t[2] << 8) | (uint32_t)(uint8_t)t[3];
}

void be32(Bytes & b, uint32_t v) {
  b.push_back((uint8_t)(v >> 24));
  b.push_back((uint8_t)(v >> 16));
  b.push_back((uint8_t)(v >> 8));
  b.push_back((uint8_t)v);
}

void be16(Bytes & b, uint16_t v) {
  b.push_back((uint8_t)(v >> 8));
  b.push_back((uint8_t)v);
}

Bytes words(std::initializer_list<uint32_t> v) {
  Bytes b;
  for (uint32_t w : v) {
    be32(b, w);
  }
  return b;
}

Bytes halves(std::initializer_list<uint16_t> v) {
  Bytes b;
  for (uint16_t w : v) {
    be16(b, w);
  }
  return b;
}

Bytes text(const char * s, size_t n) {
  return Bytes((const uint8_t *)s, (const uint8_t *)s + n);
}

Bytes png(const Chunks & chunks) {
  Bytes out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  for (const Chunk & c : chunks) {
    GIMG_Stream * s = nullptr;
    EXPECT_EQ(gimg_stream_create_memory_output(&s), GIMG_OK);
    EXPECT_EQ(gimg_png_write_chunk(s, type_id(c.type),
                  c.data.empty() ? nullptr : c.data.data(), c.data.size()),
        GIMG_OK);
    const void * p = nullptr;
    size_t n = 0;
    EXPECT_EQ(gimg_stream_output_buffer(s, &p, &n), GIMG_OK);
    out.insert(out.end(), (const uint8_t *)p, (const uint8_t *)p + n);
    gimg_stream_destroy(s);
  }
  return out;
}

Chunks chunks_of(const Bytes & file) {
  Chunks out;
  for (size_t i = 8; i + 12 <= file.size();) {
    const size_t n = ((size_t)file[i] << 24) | ((size_t)file[i + 1] << 16) |
        ((size_t)file[i + 2] << 8) | file[i + 3];
    out.push_back({std::string((const char *)&file[i + 4], 4),
        Bytes(file.begin() + (long)i + 8, file.begin() + (long)(i + 8 + n))});
    i += 12 + n;
  }
  return out;
}

std::string types(const Chunks & chunks) {
  std::string s;
  for (const Chunk & c : chunks) {
    s += (s.empty() ? "" : " ") + c.type;
  }
  return s;
}

std::vector<Bytes> all_of(const Chunks & chunks, const std::string & type) {
  std::vector<Bytes> out;
  for (const Chunk & c : chunks) {
    if (c.type == type) {
      out.push_back(c.data);
    }
  }
  return out;
}

/** A zlib stream of one stored block, which is all a 2 x 2 image needs. */
Bytes zlib_stored(const Bytes & raw) {
  Bytes z = {0x78, 0x01, 0x01};
  z.push_back((uint8_t)raw.size());
  z.push_back((uint8_t)(raw.size() >> 8));
  z.push_back((uint8_t)~raw.size());
  z.push_back((uint8_t)(~raw.size() >> 8));
  z.insert(z.end(), raw.begin(), raw.end());
  uint32_t a = 1, b = 0;
  for (uint8_t v : raw) {
    a = (a + v) % 65521u;
    b = (b + a) % 65521u;
  }
  be32(z, (b << 16) | a);
  return z;
}

Chunk ihdr(uint8_t color_type) {
  Bytes d = words({2, 2});
  const Bytes rest = {8, color_type, 0, 0, 0};
  d.insert(d.end(), rest.begin(), rest.end());
  return {"IHDR", d};
}

/** 2 x 2 truecolor, every pixel (64, 128, 192). */
Bytes rgb_data(uint8_t r = 64, uint8_t g = 128, uint8_t b = 192) {
  Bytes raw;
  for (int y = 0; y < 2; y++) {
    raw.push_back(0);
    for (int x = 0; x < 2; x++) {
      raw.insert(raw.end(), {r, g, b});
    }
  }
  return zlib_stored(raw);
}

const Chunk kRgbIdat = {"IDAT", rgb_data()};
const Chunk kPalIdat = {"IDAT", zlib_stored({0, 0, 1, 0, 2, 0})};
const Chunk kPlte = {"PLTE", {200, 0, 0, 0, 200, 0, 0, 0, 200}};
const Chunk kIend = {"IEND", {}};

Bytes exif_orientation(uint16_t o) {
  Bytes b = {'M', 'M', 0, 42};
  be32(b, 8);
  be16(b, 1);
  be16(b, 0x0112);
  be16(b, 3);
  be32(b, 1);
  be16(b, o);
  be16(b, 0);
  be32(b, 0);
  return b;
}

/** An Exif block whose one tag is ImageWidth. */
Bytes exif_width(uint16_t w) {
  Bytes b = exif_orientation(w);
  b[10] = 0x01;
  b[11] = 0x00;
  return b;
}

Chunk cicp(uint8_t primaries, uint8_t transfer) {
  return {"cICP", {primaries, transfer, 0, 1}};
}

Chunk mdcv(uint32_t max_luminance) {
  Bytes d = halves({35400, 14600, 8500, 39850, 6550, 2300, 15635, 16450});
  be32(d, max_luminance);
  be32(d, 5);
  return {"mDCV", d};
}

Chunk clli(uint32_t max_cll) {
  return {"cLLI", words({max_cll, max_cll / 4})};
}

Chunk iccp(char name) {
  Bytes d = {(uint8_t)name, 0, 0};
  const Bytes z = zlib_stored({1, 2, 3, 4});
  d.insert(d.end(), z.begin(), z.end());
  return {"iCCP", d};
}

Chunk splt(char name, uint8_t red) {
  return {"sPLT", {(uint8_t)name, 0, 8, red, 0, 0, 255, 0, 1}};
}

Chunk phys(uint32_t per_metre) {
  Bytes d = words({per_metre, per_metre});
  d.push_back(1);
  return {"pHYs", d};
}

Chunk actl(uint32_t frames) {
  return {"acTL", words({frames, 0})};
}

Chunk fctl(uint32_t sequence) {
  Bytes d = words({sequence, 2, 2, 0, 0});
  const Bytes rest = {0, 1, 0, 10, 0, 0};
  d.insert(d.end(), rest.begin(), rest.end());
  return {"fcTL", d};
}

Chunk fdat(uint32_t sequence, const Bytes & data) {
  Bytes d = words({sequence});
  d.insert(d.end(), data.begin(), data.end());
  return {"fdAT", d};
}

struct Loaded {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  GIMG_Doc * doc = nullptr;
  std::vector<GIMG_Diagnostic> said;
  Loaded() = default;
  Loaded(const Loaded &) = delete;
  Loaded(Loaded && o) noexcept
      : result(o.result), doc(o.doc), said(std::move(o.said)) {
    o.doc = nullptr;
  }
  ~Loaded() {
    gimg_doc_destroy(doc);
  }
};

struct How {
  uint8_t strict = 0;
  uint8_t duplicate = GIMG_PNG_DUPLICATE_CHUNK_FIRST;
  uint8_t misplaced = GIMG_PNG_MISPLACED_CHUNK_IGNORE;
  uint8_t extra = GIMG_PNG_APNG_ERRORS_STATIC;
};

Loaded load(const Bytes & file, How how = How()) {
  Loaded out;
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Load_Options o = GIMG_LOAD_OPTIONS_INIT;
  o.strict = how.strict;
  o.png_duplicate_chunk = how.duplicate;
  o.png_misplaced_chunk = how.misplaced;
  o.png_apng_errors = how.extra;
  GIMG_Diagnostics d;
  gimg_diagnostics_default(&d);
  out.result = gimg_doc_load(s, &o, &d, &out.doc);
  out.said.assign(d.items, d.items + d.count);
  gimg_diagnostics_destroy(&d);
  gimg_stream_destroy(s);
  return out;
}

struct Saved {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  Chunks chunks;
  std::vector<std::string> said;
};

Saved save(const GIMG_Doc * doc, GIMG_Meta_Policy policy = GIMG_META_PRESERVE_ALL) {
  Saved out;
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&s), GIMG_OK);
  GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
  o.metadata_policy = policy;
  GIMG_Save_Report report;
  gimg_save_report_default(&report);
  GIMG_Diagnostics d;
  gimg_diagnostics_default(&d);
  report.diagnostics = &d;
  out.result = gimg_doc_save(doc, s, "png", &o, &report);
  if (out.result == GIMG_OK) {
    const void * p = nullptr;
    size_t n = 0;
    EXPECT_EQ(gimg_stream_output_buffer(s, &p, &n), GIMG_OK);
    out.chunks =
        chunks_of(Bytes((const uint8_t *)p, (const uint8_t *)p + n));
  }
  for (size_t i = 0; i < d.count; i++) {
    out.said.push_back(d.items[i].recommended_action);
  }
  gimg_diagnostics_destroy(&d);
  gimg_stream_destroy(s);
  return out;
}

/** The first pixel of item @p index, as RRGGBBAA. */
std::string pixel(const GIMG_Doc * doc, size_t index = 0) {
  GIMG_Raster * r = nullptr;
  if (gimg_item_decode(gimg_doc_item((GIMG_Doc *)doc, index), nullptr, &r) !=
      GIMG_OK) {
    return "no decode";
  }
  const uint8_t * p = (const uint8_t *)gimg_raster_pixels_const(r);
  char s[9];
  snprintf(s, sizeof s, "%02x%02x%02x%02x", p[0], p[1], p[2], p[3]);
  gimg_raster_destroy(r);
  return s;
}

/** The decoded raster's colour description. */
GCOL_Color_Info color_of(const GIMG_Doc * doc) {
  GCOL_Color_Info info;
  gcol_color_info_default(&info);
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_item_decode(gimg_doc_item((GIMG_Doc *)doc, 0), nullptr, &r),
      GIMG_OK);
  if (r) {
    info = *gimg_raster_color_info_const(r);
    info.icc_bytes = nullptr;
    info.icc_linked_path = nullptr;
    gimg_raster_destroy(r);
  }
  return info;
}

GIMG_Raster * decoded(GIMG_Doc * doc, size_t i) {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_item_decode(gimg_doc_item(doc, i), nullptr, &r), GIMG_OK);
  return r;
}

void attach(GIMG_Doc * doc, size_t i, GIMG_Raster * r) {
  EXPECT_EQ(gimg_item_set_raster(gimg_doc_item(doc, i), r), GIMG_OK);
}

/** Every diagnostic of a default load of damage is a warning caused by damage,
 * naming @p type; a strict load refuses the file as corrupt. */
void expect_damage(const Bytes & file, const std::string & type,
    How how = How()) {
  const Loaded lenient = load(file, how);
  ASSERT_EQ(lenient.result, GIMG_OK);
  ASSERT_FALSE(lenient.said.empty());
  bool named = false;
  for (const GIMG_Diagnostic & d : lenient.said) {
    EXPECT_EQ(d.severity, GIMG_DIAG_WARNING);
    EXPECT_EQ(d.cause, GIMG_DIAG_CAUSE_DAMAGE);
    named = named || d.chunk_or_tag_id == type_id(type);
  }
  EXPECT_TRUE(named) << "no diagnostic names " << type;
  how.strict = 1;
  const Loaded strict = load(file, how);
  EXPECT_EQ(strict.result, GIMG_ERR_CORRUPT);
  EXPECT_EQ(strict.doc, nullptr);
}

void expect_clean(const Bytes & file) {
  How how;
  how.strict = 1;
  const Loaded l = load(file, how);
  EXPECT_EQ(l.result, GIMG_OK);
  EXPECT_TRUE(l.said.empty())
      << (l.said.empty() ? "" : l.said[0].recommended_action);
}

} // namespace

// ---------------------------------------------------------------------------
// A chunk PNG allows once, twice.
// ---------------------------------------------------------------------------

struct Twice {
  const char * name;
  uint8_t color_type;
  Chunks before; ///< Between IHDR and the pair.
  Chunk first, second;
};

std::vector<Twice> twice_cases() {
  const uint32_t srgb[8] = {31270, 32900, 64000, 33000, 30000, 60000, 15000,
      6000};
  Bytes chrm_a, chrm_b;
  for (int i = 0; i < 8; i++) {
    be32(chrm_a, srgb[i]);
    be32(chrm_b, i == 4 ? 21000 : i == 5 ? 71000 : srgb[i]);
  }
  return {
      {"cHRM", 2, {}, {"cHRM", chrm_a}, {"cHRM", chrm_b}},
      {"cICP", 2, {}, cicp(9, 16), cicp(1, 13)},
      {"gAMA", 2, {}, {"gAMA", words({45455})}, {"gAMA", words({100000})}},
      {"iCCP", 2, {}, iccp('a'), iccp('b')},
      {"mDCV", 2, {cicp(9, 16)}, mdcv(40000000), mdcv(10000000)},
      {"cLLI", 2, {}, clli(10000000), clli(5000000)},
      {"sBIT", 2, {}, {"sBIT", {5, 5, 5}}, {"sBIT", {3, 3, 3}}},
      {"sRGB", 2, {}, {"sRGB", {0}}, {"sRGB", {3}}},
      {"bKGD", 2, {}, {"bKGD", halves({255, 0, 0})},
          {"bKGD", halves({0, 0, 255})}},
      {"hIST", 3, {kPlte}, {"hIST", halves({1, 2, 3})},
          {"hIST", halves({7, 8, 9})}},
      // Two blocks told apart by a width; both upright, so that a save's
      // normalization leaves each as it is.
      {"eXIf", 2, {}, {"eXIf", exif_width(1)}, {"eXIf", exif_width(2)}},
      {"pHYs", 2, {}, phys(3780), phys(11811)},
      {"tIME", 2, {}, {"tIME", {7, 209, 1, 2, 3, 4, 5}},
          {"tIME", {7, 219, 6, 7, 8, 9, 10}}},
      {"sPLT", 2, {}, splt('p', 10), splt('p', 20)},
      {"tRNS", 2, {}, {"tRNS", halves({64, 128, 192})},
          {"tRNS", halves({1, 1, 1})}},
      {"PLTE", 2, {}, {"PLTE", {1, 2, 3}}, {"PLTE", {4, 5, 6}}},
  };
}

Bytes twice_file(const Twice & t, bool with_first, bool with_second) {
  Chunks c = {ihdr(t.color_type)};
  c.insert(c.end(), t.before.begin(), t.before.end());
  if (with_first) {
    c.push_back(t.first);
  }
  if (with_second) {
    c.push_back(t.second);
  }
  c.push_back(t.color_type == 3 ? kPalIdat : kRgbIdat);
  c.push_back(kIend);
  return png(c);
}

TEST(PngChunkRules, ASecondCopyIsDamageAndOneIsWritten) {
  for (const Twice & t : twice_cases()) {
    SCOPED_TRACE(t.name);
    // The controls: each copy alone loads strict and is written as it came.
    for (int which = 0; which < 2; which++) {
      const Bytes one = twice_file(t, which == 0, which == 1);
      expect_clean(one);
      const Loaded l = load(one);
      ASSERT_EQ(l.result, GIMG_OK);
      const Saved s = save(l.doc);
      ASSERT_EQ(s.result, GIMG_OK);
      const std::vector<Bytes> w = all_of(s.chunks, t.name);
      if (std::string(t.name) == "tRNS" && which == 1) {
        // The writer states transparency from the pixels, and none has the
        // second copy's color.
        EXPECT_TRUE(w.empty());
        continue;
      }
      ASSERT_EQ(w.size(), 1u);
      EXPECT_EQ(w[0], which == 0 ? t.first.data : t.second.data);
    }
    const Bytes both = twice_file(t, true, true);
    for (uint8_t last = 0; last < 2; last++) {
      SCOPED_TRACE(last ? "the last" : "the first");
      How how;
      how.duplicate = last;
      expect_damage(both, t.name, how);
      const Loaded l = load(both, how);
      ASSERT_EQ(l.result, GIMG_OK);
      const Saved s = save(l.doc);
      ASSERT_EQ(s.result, GIMG_OK);
      const std::vector<Bytes> w = all_of(s.chunks, t.name);
      if (std::string(t.name) == "tRNS" && last) {
        EXPECT_TRUE(w.empty()) << types(s.chunks);
        continue;
      }
      ASSERT_EQ(w.size(), 1u) << types(s.chunks);
      EXPECT_EQ(w[0], last ? t.second.data : t.first.data);
    }
  }
}

TEST(PngChunkRules, TheCopyUsedIsTheOneRead) {
  How first, last;
  last.duplicate = GIMG_PNG_DUPLICATE_CHUNK_LAST;
  const Bytes gamma = png({ihdr(2), {"gAMA", words({45455})},
      {"gAMA", words({100000})}, kRgbIdat, kIend});
  EXPECT_NEAR(color_of(load(gamma, first).doc).gamma_value, 2.2, 0.001);
  EXPECT_NEAR(color_of(load(gamma, last).doc).gamma_value, 1.0, 0.001);

  const Bytes orient = png({ihdr(2), {"eXIf", exif_orientation(6)},
      {"eXIf", exif_orientation(3)}, kRgbIdat, kIend});
  EXPECT_EQ(gimg_meta_common_orientation(
                gimg_doc_meta_common(load(orient, first).doc)),
      GIMG_ORIENTATION_ROTATE_90_CW);
  EXPECT_EQ(gimg_meta_common_orientation(
                gimg_doc_meta_common(load(orient, last).doc)),
      GIMG_ORIENTATION_ROTATE_180);

  // libpng and image-rs make the first tRNS's color transparent, Pillow the
  // last's.
  const Bytes trns = png({ihdr(2), {"tRNS", halves({64, 128, 192})},
      {"tRNS", halves({1, 1, 1})}, kRgbIdat, kIend});
  EXPECT_EQ(pixel(load(trns, first).doc), "4080c000");
  EXPECT_EQ(pixel(load(trns, last).doc), "4080c0ff");
}

TEST(PngChunkRules, PalettesOfDifferentNamesAreBothKept) {
  const Bytes f = png({ihdr(2), splt('p', 10), splt('q', 20), splt('p', 30),
      kRgbIdat, kIend});
  const Loaded l = load(f);
  const Saved s = save(l.doc);
  const std::vector<Bytes> w = all_of(s.chunks, "sPLT");
  ASSERT_EQ(w.size(), 2u);
  EXPECT_EQ(w[0], splt('p', 10).data);
  EXPECT_EQ(w[1], splt('q', 20).data);
  expect_clean(png({ihdr(2), splt('p', 10), splt('q', 20), kRgbIdat, kIend}));
}

TEST(PngChunkRules, ASecondAcTlIsDroppedAndTheFirstUsed) {
  const Bytes f = png({ihdr(2), actl(2), actl(2), fctl(0), kRgbIdat, fctl(1),
      fdat(2, rgb_data(0, 255, 0)), kIend});
  for (uint8_t last = 0; last < 2; last++) {
    How how;
    how.duplicate = last;
    expect_damage(f, "acTL", how);
    const Loaded l = load(f, how);
    ASSERT_EQ(gimg_doc_item_count(l.doc), 2u);
    EXPECT_EQ(all_of(save(l.doc).chunks, "acTL").size(), 1u);
  }
}

// The critical duplicates the references refuse stay refused, under either.
TEST(PngChunkRules, ASecondIhdrOrIndexPaletteIsRefused) {
  for (uint8_t last = 0; last < 2; last++) {
    How how;
    how.duplicate = last;
    EXPECT_EQ(load(png({ihdr(2), ihdr(2), kRgbIdat, kIend}), how).result,
        GIMG_ERR_FORMAT);
    EXPECT_EQ(load(png({ihdr(3), kPlte, kPlte, kPalIdat, kIend}), how).result,
        GIMG_ERR_FORMAT);
  }
}

// ---------------------------------------------------------------------------
// A chunk out of its place.
// ---------------------------------------------------------------------------

struct Placed {
  const char * name;  ///< The case.
  const char * type;  ///< The chunk out of place.
  Chunks file;        ///< Misplaced.
  Chunks in_place;    ///< The same chunk where it belongs: the control.
  const char * order; ///< What APPLY writes.
};

std::vector<Placed> placed_cases() {
  std::vector<Placed> out;
  struct Before {
    const char * type;
    Chunk chunk;
    Chunks with;
  };
  const Bytes chrm = words(
      {31270, 32900, 64000, 33000, 21000, 71000, 15000, 6000});
  const std::vector<Before> before = {
      {"cHRM", {"cHRM", chrm}, {}},
      {"cICP", cicp(9, 16), {}},
      {"gAMA", {"gAMA", words({100000})}, {}},
      {"iCCP", iccp('a'), {}},
      {"mDCV", mdcv(40000000), {cicp(9, 16)}},
      {"cLLI", clli(10000000), {}},
      {"sBIT", {"sBIT", {5, 5, 5}}, {}},
      {"sRGB", {"sRGB", {3}}, {}},
  };
  for (const Before & b : before) {
    for (int where = 0; where < 2; where++) {
      Placed p;
      p.name = where == 0 ? "after PLTE" : "after IDAT";
      p.type = b.type;
      Chunks head = {ihdr(3)};
      head.insert(head.end(), b.with.begin(), b.with.end());
      p.in_place = head;
      p.in_place.insert(
          p.in_place.end(), {b.chunk, kPlte, kPalIdat, kIend});
      p.file = head;
      if (where == 0) {
        p.file.insert(p.file.end(), {kPlte, b.chunk, kPalIdat, kIend});
      }
      else {
        p.file.insert(p.file.end(), {kPlte, kPalIdat, b.chunk, kIend});
      }
      p.order = b.with.empty() ? "" : "cICP ";
      out.push_back(p);
    }
  }
  const Chunk bkgd = {"bKGD", {2}};
  const Chunk hist = {"hIST", halves({1, 2, 3})};
  out.push_back({"bKGD before PLTE", "bKGD",
      {ihdr(3), bkgd, kPlte, kPalIdat, kIend},
      {ihdr(3), kPlte, bkgd, kPalIdat, kIend}, "PLTE "});
  out.push_back({"bKGD after IDAT", "bKGD",
      {ihdr(3), kPlte, kPalIdat, bkgd, kIend},
      {ihdr(3), kPlte, bkgd, kPalIdat, kIend}, "PLTE "});
  out.push_back({"hIST before PLTE", "hIST",
      {ihdr(3), hist, kPlte, kPalIdat, kIend},
      {ihdr(3), kPlte, hist, kPalIdat, kIend}, "PLTE "});
  out.push_back({"hIST after IDAT", "hIST",
      {ihdr(3), kPlte, kPalIdat, hist, kIend},
      {ihdr(3), kPlte, hist, kPalIdat, kIend}, "PLTE "});
  out.push_back({"pHYs after IDAT", "pHYs",
      {ihdr(2), kRgbIdat, phys(3780), kIend},
      {ihdr(2), phys(3780), kRgbIdat, kIend}, ""});
  out.push_back({"sPLT after IDAT", "sPLT",
      {ihdr(2), kRgbIdat, splt('p', 1), kIend},
      {ihdr(2), splt('p', 1), kRgbIdat, kIend}, ""});
  return out;
}

TEST(PngChunkRules, AChunkOutOfPlaceIsDamage) {
  for (const Placed & p : placed_cases()) {
    SCOPED_TRACE(std::string(p.type) + " " + p.name);
    expect_clean(png(p.in_place));
    const Bytes f = png(p.file);
    for (uint8_t apply = 0; apply < 2; apply++) {
      SCOPED_TRACE(apply ? "applied" : "ignored");
      How how;
      how.misplaced = apply;
      expect_damage(f, p.type, how);
      const Loaded l = load(f, how);
      ASSERT_EQ(l.result, GIMG_OK);
      const Saved s = save(l.doc);
      ASSERT_EQ(s.result, GIMG_OK);
      if (!apply) {
        EXPECT_TRUE(all_of(s.chunks, p.type).empty()) << types(s.chunks);
        continue;
      }
      // Read, and written back where the table puts it.
      const std::vector<Bytes> w = all_of(s.chunks, p.type);
      ASSERT_EQ(w.size(), 1u) << types(s.chunks);
      const std::string order = types(s.chunks);
      const size_t at = order.find(p.type);
      EXPECT_LT(at, order.find("IDAT")) << order;
      if (std::string(p.type) == "bKGD" || std::string(p.type) == "hIST") {
        EXPECT_GT(at, order.find("PLTE")) << order;
      }
      else if (order.find("PLTE") != std::string::npos) {
        EXPECT_LT(at, order.find("PLTE")) << order;
      }
    }
  }
}

TEST(PngChunkRules, AChunkWhereTheTableAllowsItIsNotDamage) {
  expect_clean(png({ihdr(3), kPlte, phys(3780), kPalIdat, kIend}));
  expect_clean(png({ihdr(3), kPlte, splt('p', 1), kPalIdat, kIend}));
  expect_clean(png({ihdr(3), kPlte, {"eXIf", exif_orientation(3)}, kPalIdat,
      kIend}));
  expect_clean(
      png({ihdr(2), kRgbIdat, {"tIME", {7, 209, 1, 2, 3, 4, 5}}, kIend}));
  expect_clean(png({ihdr(2), kRgbIdat, {"tEXt", text("k\0v", 3)}, kIend}));
}

// Every reference reads an eXIf after IDAT, so it is read under either.
TEST(PngChunkRules, AnExifAfterIdatIsReadUnderEither) {
  const Bytes f =
      png({ihdr(2), kRgbIdat, {"eXIf", exif_orientation(3)}, kIend});
  for (uint8_t apply = 0; apply < 2; apply++) {
    How how;
    how.misplaced = apply;
    expect_damage(f, "eXIf", how);
    const Loaded l = load(f, how);
    EXPECT_EQ(
        gimg_meta_common_orientation(gimg_doc_meta_common(l.doc)),
        GIMG_ORIENTATION_ROTATE_180);
    EXPECT_EQ(types(save(l.doc).chunks), "IHDR eXIf IDAT IEND");
  }
}

TEST(PngChunkRules, WhatAMisplacedChunkSaysIsReadOnlyWhenApplied) {
  How ignore, apply;
  apply.misplaced = GIMG_PNG_MISPLACED_CHUNK_APPLY;
  const Bytes gamma =
      png({ihdr(3), kPlte, {"gAMA", words({100000})}, kPalIdat, kIend});
  EXPECT_NE(color_of(load(gamma, ignore).doc).transfer, GCOL_TRANSFER_GAMMA);
  EXPECT_EQ(color_of(load(gamma, apply).doc).transfer, GCOL_TRANSFER_GAMMA);

  const Bytes late =
      png({ihdr(2), kRgbIdat, {"tRNS", halves({64, 128, 192})}, kIend});
  expect_damage(late, "tRNS");
  expect_damage(late, "tRNS", apply);
  EXPECT_EQ(pixel(load(late, ignore).doc), "4080c0ff");
  EXPECT_EQ(pixel(load(late, apply).doc), "4080c000");

  const Bytes early = png({ihdr(3), {"tRNS", {0x10}}, kPlte, kPalIdat, kIend});
  expect_damage(early, "tRNS");
  EXPECT_EQ(pixel(load(early, ignore).doc), "c80000ff");
  EXPECT_EQ(pixel(load(early, apply).doc), "c8000010");

  // A tRNS read before its palette is still held to its size.
  const Bytes over =
      png({ihdr(3), {"tRNS", {1, 2, 3, 4}}, kPlte, kPalIdat, kIend});
  expect_damage(over, "tRNS", apply);
  EXPECT_EQ(pixel(load(over, apply).doc), "c80000ff");
  // Both of its warnings name where the chunk is: after the 8-byte signature
  // and IHDR's 25.
  for (const GIMG_Diagnostic & d : load(over, apply).said) {
    EXPECT_EQ(d.offset, 33u) << d.recommended_action;
  }
}

// libpng takes the first copy that is in its place.
TEST(PngChunkRules, AMisplacedCopyDoesNotStandForTheOneInPlace) {
  const Bytes f = png({ihdr(3), {"bKGD", {0}}, kPlte, {"bKGD", {2}}, kPalIdat,
      kIend});
  expect_damage(f, "bKGD");
  const Loaded l = load(f);
  uint8_t rgba[4] = {0};
  ASSERT_TRUE(gimg_doc_background_color(l.doc, rgba));
  EXPECT_EQ(rgba[2], 200);
  EXPECT_EQ(rgba[0], 0);
}

// A truecolor image's suggested palette decides no pixel: a late one is
// damage to recover from, where it used to be refused or read without a word.
TEST(PngChunkRules, ALateSuggestedPaletteIsDamage) {
  const Chunk suggested = {"PLTE", {1, 2, 3}};
  const Chunk trns = {"tRNS", halves({64, 128, 192})};
  const Chunk bkgd = {"bKGD", halves({255, 0, 0})};
  for (const Chunks & c : {Chunks{ihdr(2), trns, suggested, kRgbIdat, kIend},
           Chunks{ihdr(2), bkgd, suggested, kRgbIdat, kIend},
           Chunks{ihdr(2), kRgbIdat, suggested, kIend}}) {
    SCOPED_TRACE(types(c));
    const Bytes f = png(c);
    expect_damage(f, "PLTE");
    EXPECT_TRUE(all_of(save(load(f).doc).chunks, "PLTE").empty());
    How apply;
    apply.misplaced = GIMG_PNG_MISPLACED_CHUNK_APPLY;
    const Saved s = save(load(f, apply).doc);
    ASSERT_EQ(all_of(s.chunks, "PLTE").size(), 1u);
    EXPECT_LT(types(s.chunks).find("PLTE"), types(s.chunks).find("IDAT"));
  }
  expect_clean(png({ihdr(2), suggested, trns, kRgbIdat, kIend}));
}

// ---------------------------------------------------------------------------
// APNG chunks out of order.
// ---------------------------------------------------------------------------

TEST(PngChunkRules, AnAnimationOutOfOrderIsReadAsItsStaticImage) {
  const Chunk red = {"IDAT", rgb_data(255, 0, 0)};
  const Bytes green = rgb_data(0, 255, 0);
  struct Case {
    const char * what;
    const char * type;
    Chunks chunks;
  };
  const std::vector<Case> cases = {
      {"an fdAT before IDAT", "fdAT",
          {ihdr(2), actl(1), fctl(0), fdat(1, green), red, kIend}},
      {"a whole second frame before IDAT", "fcTL",
          {ihdr(2), actl(2), fctl(0), fctl(1), fdat(2, green), red, kIend}},
      {"a second fcTL before IDAT", "fcTL",
          {ihdr(2), actl(2), fctl(0), fctl(1), red, fdat(2, green), kIend}},
      {"an fdAT before IDAT and before any fcTL", "fdAT",
          {ihdr(2), actl(1), fdat(0, green), red, fctl(1), kIend}},
      {"an acTL after IDAT", "acTL",
          {ihdr(2), fctl(0), red, actl(2), fctl(1), fdat(2, green), kIend}},
      {"an acTL after IDAT and nothing else", "acTL",
          {ihdr(2), red, actl(1), kIend}},
      {"an acTL after its fcTL", "acTL",
          {ihdr(2), fctl(0), actl(1), red, kIend}},
      {"an fcTL with no acTL", "fcTL",
          {ihdr(2), fctl(0), red, fctl(1), fdat(2, green), kIend}},
      {"an fdAT with no acTL", "fdAT",
          {ihdr(2), red, fdat(0, green), kIend}},
  };
  for (const Case & c : cases) {
    SCOPED_TRACE(c.what);
    const Bytes f = png(c.chunks);
    expect_damage(f, c.type);
    How apply;
    apply.misplaced = GIMG_PNG_MISPLACED_CHUNK_APPLY;
    for (const How & how : {How(), apply}) {
      const Loaded l = load(f, how);
      ASSERT_EQ(l.result, GIMG_OK);
      ASSERT_EQ(gimg_doc_item_count(l.doc), 1u);
      EXPECT_FALSE(gimg_doc_loop_count(l.doc, nullptr));
      EXPECT_EQ(pixel(l.doc), "ff0000ff");
      EXPECT_EQ(types(save(l.doc).chunks), "IHDR IDAT IEND");
    }
  }
  // The controls: an animation in order, with the static image as its first
  // frame and without.
  expect_clean(png({ihdr(2), actl(2), fctl(0), red, fctl(1), fdat(2, green),
      kIend}));
  expect_clean(png({ihdr(2), actl(1), red, fctl(0), fdat(1, green), kIend}));
}

// ---------------------------------------------------------------------------
// An error in the animation: PNG 13.1 has the static image displayed.
// ---------------------------------------------------------------------------

namespace {

/** An fcTL of any rectangle and operations. */
Chunk fctl_of(uint32_t sequence, uint32_t w, uint32_t h, uint8_t dispose) {
  Bytes d = words({sequence, w, h, 0, 0});
  const Bytes rest = {0, 1, 0, 10, dispose, 0};
  d.insert(d.end(), rest.begin(), rest.end());
  return {"fcTL", d};
}

} // namespace

TEST(PngChunkRules, AnErrorInTheAnimationReadsTheStaticImage) {
  // Measured on files of these shapes: libpng, Go and ImageMagick read the
  // static image of each; image-rs refuses the sequence and rectangle errors;
  // Pillow shows the frames before the error and then fails.
  const Chunk red = {"IDAT", rgb_data(255, 0, 0)};
  const Bytes green = rgb_data(0, 255, 0);
  struct Case {
    const char * what;
    const char * type;
    Chunks chunks;
  };
  const std::vector<Case> cases = {
      {"a first fcTL numbered 1, the static image a frame", "fcTL",
          {ihdr(2), actl(2), fctl(1), red, fctl(2), fdat(3, green), kIend}},
      {"a first fcTL numbered 1, the static image apart", "fcTL",
          {ihdr(2), actl(1), red, fctl(1), fdat(2, green), kIend}},
      {"a later fcTL out of sequence", "fcTL",
          {ihdr(2), actl(2), red, fctl(0), fdat(1, green), fctl(7),
              fdat(3, green), kIend}},
      {"a repeated sequence number", "fcTL",
          {ihdr(2), actl(2), red, fctl(0), fdat(1, green), fctl(1),
              fdat(2, green), kIend}},
      {"an fdAT out of sequence", "fdAT",
          {ihdr(2), actl(2), fctl(0), red, fctl(1), fdat(5, green), kIend}},
      {"fewer frames than declared", "acTL",
          {ihdr(2), actl(3), fctl(0), red, fctl(1), fdat(2, green), kIend}},
      {"far fewer frames than declared", "acTL",
          {ihdr(2), actl(1000), fctl(0), red, kIend}},
      {"more frames than declared", "fcTL",
          {ihdr(2), actl(1), fctl(0), red, fctl(1), fdat(2, green), kIend}},
      {"more frames than the first of two acTL declared", "fcTL",
          {ihdr(2), actl(1), actl(2), fctl(0), red, fctl(1), fdat(2, green),
              kIend}},
      {"an acTL declaring no frames", "acTL",
          {ihdr(2), actl(0), red, kIend}},
      {"a short acTL", "acTL",
          {ihdr(2), {"acTL", words({1})}, red, kIend}},
      {"a short fcTL", "fcTL",
          {ihdr(2), actl(2), fctl(0), red, {"fcTL", words({1})},
              fdat(2, green), kIend}},
      {"a dispose operation APNG does not define", "fcTL",
          {ihdr(2), actl(2), fctl(0), red, fctl_of(1, 2, 2, 7),
              fdat(2, green), kIend}},
      {"a frame past the canvas", "fcTL",
          {ihdr(2), actl(2), fctl(0), red, fctl_of(1, 3, 3, 0),
              fdat(2, green), kIend}},
      {"a first frame that does not cover the canvas", "fcTL",
          {ihdr(2), actl(1), fctl_of(0, 1, 1, 0), red, kIend}},
      {"an fdAT with no fcTL before it", "fdAT",
          {ihdr(2), actl(1), red, fdat(0, green), kIend}},
      {"an fdAT with no room for its number", "fdAT",
          {ihdr(2), actl(2), fctl(0), red, fctl(1), {"fdAT", {0, 0}},
              kIend}},
      {"a frame with no data", "fcTL",
          {ihdr(2), actl(2), fctl(0), red, fctl(1), kIend}},
  };
  for (const Case & c : cases) {
    SCOPED_TRACE(c.what);
    const Bytes f = png(c.chunks);
    expect_damage(f, c.type);
    const Loaded l = load(f);
    ASSERT_EQ(l.result, GIMG_OK);
    ASSERT_EQ(gimg_doc_item_count(l.doc), 1u);
    EXPECT_EQ(gimg_item_role(gimg_doc_item(l.doc, 0)), GIMG_ITEM_IMAGE);
    EXPECT_FALSE(gimg_doc_loop_count(l.doc, nullptr));
    EXPECT_EQ(pixel(l.doc), "ff0000ff");
    EXPECT_EQ(types(save(l.doc).chunks), "IHDR IDAT IEND");
  }
  // Nothing to fall back on is a refusal.
  EXPECT_EQ(load(png({ihdr(2), actl(1), fctl(5), kIend})).result,
      GIMG_ERR_CORRUPT);
}

TEST(PngChunkRules, FramesPastTheDeclaredCountCanBeIgnored) {
  // Pillow and image-rs play the declared count.
  const Chunk red = {"IDAT", rgb_data(255, 0, 0)};
  const Bytes green = rgb_data(0, 255, 0);
  const Bytes blue = rgb_data(0, 0, 255);
  const Bytes f = png({ihdr(2), actl(2), fctl(0), red, fctl(1),
      fdat(2, green), fctl(3), fdat(4, blue), kIend});
  How how;
  how.extra = GIMG_PNG_APNG_ERRORS_IGNORE_EXTRA;
  expect_damage(f, "fcTL", how);
  const Loaded l = load(f, how);
  ASSERT_EQ(l.result, GIMG_OK);
  ASSERT_EQ(gimg_doc_item_count(l.doc), 2u);
  EXPECT_EQ(pixel(l.doc, 0), "ff0000ff");
  EXPECT_EQ(pixel(l.doc, 1), "00ff00ff");
  // The default: the static image.
  const Loaded d = load(f);
  ASSERT_EQ(d.result, GIMG_OK);
  EXPECT_EQ(gimg_doc_item_count(d.doc), 1u);
}

// ---------------------------------------------------------------------------
// APNG's static image that is not a frame.
// ---------------------------------------------------------------------------

namespace {

/** Red in IDAT, with green and blue frames of their own. */
Bytes apng_with_static(uint32_t frames = 2) {
  Chunks c = {ihdr(2), actl(frames), {"IDAT", rgb_data(255, 0, 0)}, fctl(0),
      fdat(1, rgb_data(0, 255, 0))};
  if (frames == 2) {
    c.push_back(fctl(2));
    c.push_back(fdat(3, rgb_data(0, 0, 255)));
  }
  c.push_back(kIend);
  return png(c);
}

Bytes bytes_of(const GIMG_Doc * doc, const char * format,
    std::vector<std::string> * said = nullptr) {
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&s), GIMG_OK);
  GIMG_Save_Report report;
  gimg_save_report_default(&report);
  GIMG_Diagnostics d;
  gimg_diagnostics_default(&d);
  report.diagnostics = &d;
  Bytes out;
  const GIMG_Result r = gimg_doc_save(doc, s, format, nullptr, &report);
  EXPECT_EQ(r, GIMG_OK) << format;
  if (r == GIMG_OK) {
    const void * p = nullptr;
    size_t n = 0;
    EXPECT_EQ(gimg_stream_output_buffer(s, &p, &n), GIMG_OK);
    out.assign((const uint8_t *)p, (const uint8_t *)p + n);
  }
  for (size_t i = 0; said && i < d.count; i++) {
    said->push_back(d.items[i].recommended_action);
  }
  gimg_diagnostics_destroy(&d);
  gimg_stream_destroy(s);
  return out;
}

bool mentions(const std::vector<std::string> & said, const char * what) {
  for (const std::string & s : said) {
    if (s.find(what) != std::string::npos) {
      return true;
    }
  }
  return false;
}

} // namespace

TEST(PngStaticImage, ItIsAnItemAfterTheFrames) {
  for (uint32_t frames : {1u, 2u}) {
    SCOPED_TRACE(frames);
    const Bytes f = apng_with_static(frames);
    expect_clean(f);
    const Loaded l = load(f);
    ASSERT_EQ(l.result, GIMG_OK);
    ASSERT_EQ(gimg_doc_item_count(l.doc), frames + 1u);
    for (size_t i = 0; i < frames; i++) {
      EXPECT_EQ(
          gimg_item_role(gimg_doc_item(l.doc, i)), GIMG_ITEM_FRAME);
    }
    const GIMG_Item * still = gimg_doc_item(l.doc, frames);
    EXPECT_EQ(gimg_item_role(still), GIMG_ITEM_STATIC_IMAGE);
    EXPECT_EQ(gimg_item_role_subject(still), 0u);
    EXPECT_EQ(pixel(l.doc, 0), "00ff00ff");
    EXPECT_EQ(pixel(l.doc, frames), "ff0000ff");
  }
  // A control: an IDAT that is a frame is no item of its own.
  const Loaded l = load(png({ihdr(2), actl(2), fctl(0), kRgbIdat, fctl(1),
      fdat(2, rgb_data(0, 255, 0)), kIend}));
  EXPECT_EQ(gimg_doc_item_count(l.doc), 2u);
}

TEST(PngStaticImage, ASaveWritesItBackAsIdat) {
  for (uint32_t frames : {1u, 2u}) {
    SCOPED_TRACE(frames);
    const Loaded l = load(apng_with_static(frames));
    const Saved s = save(l.doc);
    ASSERT_EQ(s.result, GIMG_OK);
    EXPECT_EQ(types(s.chunks),
        frames == 2 ? "IHDR acTL IDAT fcTL fdAT fcTL fdAT IEND"
                    : "IHDR acTL IDAT fcTL fdAT IEND");
    EXPECT_EQ(all_of(s.chunks, "acTL"),
        std::vector<Bytes>{actl(frames).data});
    EXPECT_TRUE(s.said.empty()) << s.said[0];
    const Loaded again = load(png(s.chunks));
    ASSERT_EQ(again.result, GIMG_OK);
    EXPECT_TRUE(again.said.empty());
    ASSERT_EQ(gimg_doc_item_count(again.doc), frames + 1u);
    EXPECT_EQ(pixel(again.doc, frames), "ff0000ff");
    EXPECT_EQ(pixel(again.doc, 0), "00ff00ff");
  }
  // An edit of the static image is the one written.
  Loaded l = load(apng_with_static());
  GIMG_Raster * r = decoded(l.doc, 2);
  ASSERT_NE(r, nullptr);
  uint8_t * p = (uint8_t *)gimg_raster_pixels(r);
  p[0] = 1;
  p[1] = 2;
  p[2] = 3;
  attach(l.doc, 2, r);
  const Loaded again = load(png(save(l.doc).chunks));
  EXPECT_EQ(pixel(again.doc, 2), "010203ff");
}

TEST(PngStaticImage, OtherWritersLeaveItOutAndSaySo) {
  const Loaded l = load(apng_with_static());
  ASSERT_EQ(l.result, GIMG_OK);
  for (const char * format : {"gif", "webp", "jpeg", "bmp"}) {
    SCOPED_TRACE(format);
    std::vector<std::string> said;
    const Bytes f = bytes_of(l.doc, format, &said);
    EXPECT_TRUE(mentions(said, "static image"));
    const Loaded back = load(f);
    ASSERT_EQ(back.result, GIMG_OK);
    const bool animated =
        std::string(format) == "gif" || std::string(format) == "webp";
    EXPECT_EQ(gimg_doc_item_count(back.doc), animated ? 2u : 1u);
  }
  // One frame and a static image: a still WebP of the frame, and the loop
  // count it cannot hold said to be lost.
  const Loaded one = load(apng_with_static(1));
  std::vector<std::string> said;
  const Loaded back = load(bytes_of(one.doc, "webp", &said));
  EXPECT_EQ(gimg_doc_item_count(back.doc), 1u);
  EXPECT_TRUE(mentions(said, "static image"));
  EXPECT_TRUE(mentions(said, "Loop count"));
  // A TIFF holds it as a page, and says it keeps no such role.
  said.clear();
  const Loaded tiff = load(bytes_of(l.doc, "tiff", &said));
  ASSERT_EQ(tiff.result, GIMG_OK);
  EXPECT_EQ(gimg_doc_item_count(tiff.doc), 3u);
  EXPECT_TRUE(mentions(said, "Item roles dropped"));
}

TEST(PngStaticImage, AGrayOneBesideFramesWithAlphaIsKept) {
  // A grayscale animation whose first frame leaves part of the canvas
  // transparent decodes to RGBA frames; its static image is GRAY8.
  const Bytes gray = zlib_stored({0, 10, 20, 0, 30, 40});
  Bytes small = words({0, 1, 1, 0, 0});
  const Bytes rest = {0, 1, 0, 10, 0, 0};
  small.insert(small.end(), rest.begin(), rest.end());
  const Bytes f = png({ihdr(0), actl(1), {"IDAT", gray}, {"fcTL", small},
      fdat(1, zlib_stored({0, 99})), kIend});
  const Loaded l = load(f);
  ASSERT_EQ(l.result, GIMG_OK);
  ASSERT_EQ(gimg_doc_item_count(l.doc), 2u);
  EXPECT_EQ(pixel(l.doc, 0), "636363ff");
  const Saved s = save(l.doc);
  ASSERT_EQ(s.result, GIMG_OK);
  const Loaded again = load(png(s.chunks));
  ASSERT_EQ(again.result, GIMG_OK);
  ASSERT_EQ(gimg_doc_item_count(again.doc), 2u);
  GIMG_Raster * a = decoded(l.doc, 1);
  GIMG_Raster * b = decoded(again.doc, 1);
  ASSERT_NE(a, nullptr);
  ASSERT_NE(b, nullptr);
  const uint8_t * pa = (const uint8_t *)gimg_raster_pixels_const(a);
  const uint8_t * pb = (const uint8_t *)gimg_raster_pixels_const(b);
  // Gray in the first, gray or gray as RGBA in the second.
  EXPECT_EQ(pa[0], 10);
  EXPECT_EQ(pb[0], 10);
  gimg_raster_destroy(a);
  gimg_raster_destroy(b);
}

TEST(PngStaticImage, APaletteOneIsKept) {
  const Bytes red_index = zlib_stored({0, 0, 0, 0, 0, 0});
  const Bytes green_index = zlib_stored({0, 1, 1, 0, 1, 1});
  const Bytes f = png({ihdr(3), kPlte, actl(1), {"IDAT", red_index}, fctl(0),
      fdat(1, green_index), kIend});
  const Loaded l = load(f);
  ASSERT_EQ(l.result, GIMG_OK);
  const Loaded again = load(png(save(l.doc).chunks));
  ASSERT_EQ(again.result, GIMG_OK);
  ASSERT_EQ(gimg_doc_item_count(again.doc), 2u);
  EXPECT_EQ(pixel(again.doc, 0), "00c800ff");
  EXPECT_EQ(pixel(again.doc, 1), "c80000ff");
}

TEST(PngStaticImage, ABuiltDocumentWritesTheItemOfThatRole) {
  const Loaded l = load(apng_with_static());
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_copy(l.doc, &doc), GIMG_OK);
  for (size_t i = 0; i < 3; i++) {
    GIMG_Raster * r = decoded(l.doc, i);
    attach(doc, i, r);
  }
  EXPECT_EQ(gimg_item_role(gimg_doc_item(doc, 2)), GIMG_ITEM_STATIC_IMAGE);
  Saved s = save(doc);
  EXPECT_EQ(types(s.chunks), "IHDR acTL IDAT fcTL fdAT fcTL fdAT IEND");
  // A second item of the role has no place, and is said.
  ASSERT_EQ(gimg_item_set_role(
                gimg_doc_item(doc, 1), GIMG_ITEM_STATIC_IMAGE, 0),
      GIMG_OK);
  s = save(doc);
  EXPECT_TRUE(mentions(s.said, "Items dropped"));
  gimg_doc_destroy(doc);
}

TEST(PngStaticImage, AnIconAndABmpWrapperShowIt) {
  const Bytes apng = apng_with_static();
  // An ICO of one PNG entry.
  Bytes ico = {0, 0, 1, 0, 1, 0, 2, 2, 0, 0, 1, 0, 32, 0};
  for (uint32_t v : {(uint32_t)apng.size(), 22u}) {
    for (int k = 0; k < 4; k++) {
      ico.push_back((uint8_t)(v >> (8 * k)));
    }
  }
  ico.insert(ico.end(), apng.begin(), apng.end());
  // A BI_PNG BMP: a file header, a 40-byte info header, the PNG.
  Bytes bmp = {'B', 'M'};
  auto le = [&bmp](uint32_t v, int n) {
    for (int k = 0; k < n; k++) {
      bmp.push_back((uint8_t)(v >> (8 * k)));
    }
  };
  le(54u + (uint32_t)apng.size(), 4);
  le(0, 4);
  le(54, 4);
  le(40, 4);
  le(2, 4);
  le(2, 4);
  le(1, 2);
  le(0, 2);
  le(5, 4); // BI_PNG
  le((uint32_t)apng.size(), 4);
  for (int k = 0; k < 4; k++) {
    le(0, 4);
  }
  bmp.insert(bmp.end(), apng.begin(), apng.end());
  for (const Bytes & f : {ico, bmp}) {
    const Loaded l = load(f);
    ASSERT_EQ(l.result, GIMG_OK);
    EXPECT_EQ(pixel(l.doc, 0), "ff0000ff");
  }
}

// ---------------------------------------------------------------------------
// After IEND, and chunks that need another.
// ---------------------------------------------------------------------------

TEST(PngChunkRules, DataAfterIendIsDamage) {
  // libpng, ImageMagick, Pillow, image-rs and Go read past it.
  const Bytes good = png({ihdr(2), kRgbIdat, kIend});
  expect_clean(good);
  for (const Bytes & tail :
      {Bytes{0}, Bytes{'j', 'u', 'n', 'k'},
          Bytes(good.begin() + 8, good.end())}) {
    Bytes f = good;
    f.insert(f.end(), tail.begin(), tail.end());
    expect_damage(f, "IEND");
    const Loaded l = load(f);
    ASSERT_EQ(l.result, GIMG_OK);
    EXPECT_EQ(pixel(l.doc), "4080c0ff");
    EXPECT_EQ(types(save(l.doc).chunks), "IHDR IDAT IEND");
  }
}

TEST(PngChunkRules, AnMdcvWithoutItsCicpIsDamageAndIsNotWritten) {
  const Bytes f = png({ihdr(2), mdcv(40000000), kRgbIdat, kIend});
  expect_damage(f, "mDCV");
  expect_clean(png({ihdr(2), cicp(9, 16), mdcv(40000000), kRgbIdat, kIend}));
  const Loaded l = load(f);
  ASSERT_EQ(l.result, GIMG_OK);
  for (GIMG_Meta_Policy policy :
      {GIMG_META_PRESERVE_ALL, GIMG_META_KEEP_RAW_ONLY}) {
    const Saved s = save(l.doc, policy);
    ASSERT_EQ(s.result, GIMG_OK);
    EXPECT_TRUE(all_of(s.chunks, "mDCV").empty()) << types(s.chunks);
    EXPECT_TRUE(mentions(s.said, "mDCV"));
  }
  // iCCP beside sRGB is a "should not" (11.3.2.3, Table 7), not damage: the
  // higher-ranked iCCP speaks and both are kept.
  expect_clean(png({ihdr(2), iccp('a'), {"sRGB", {0}}, kRgbIdat, kIend}));
}

// ---------------------------------------------------------------------------
// PNG 14.2: an unknown safe-to-copy chunk keeps its side of IDAT.
// ---------------------------------------------------------------------------

TEST(PngChunkRules, AnUnknownChunkStaysOnItsSideOfIdat) {
  const Chunk early = {"prVt", {1}};
  const Chunk late = {"poSt", {2}};
  const Chunk later = {"laTe", {}};
  const Chunk unsafe = {"poST", {3}};
  const Chunk comment = {"tEXt", text("k\0v", 3)};
  const Bytes f = png(
      {ihdr(2), early, kRgbIdat, late, unsafe, comment, later, kIend});
  const Loaded l = load(f);
  for (GIMG_Meta_Policy policy :
      {GIMG_META_PRESERVE_ALL, GIMG_META_STRIP_GPS, GIMG_META_NORMALIZE_EXIF,
          GIMG_META_KEEP_RAW_ONLY}) {
    SCOPED_TRACE((int)policy);
    const Saved s = save(l.doc, policy);
    ASSERT_EQ(s.result, GIMG_OK);
    const std::string order = types(s.chunks);
    EXPECT_LT(order.find("prVt"), order.find("IDAT")) << order;
    EXPECT_NE(order.find("IDAT poSt laTe IEND"), std::string::npos) << order;
    EXPECT_EQ(order.find("poST"), std::string::npos) << order;
    EXPECT_EQ(all_of(s.chunks, "poSt"), std::vector<Bytes>{late.data});
    EXPECT_EQ(all_of(s.chunks, "prVt"), std::vector<Bytes>{early.data});
  }
  for (GIMG_Meta_Policy policy :
      {GIMG_META_DROP_ALL, GIMG_META_KEEP_COMMON_ONLY}) {
    const std::string order = types(save(l.doc, policy).chunks);
    EXPECT_EQ(order.find("poSt"), std::string::npos) << order;
    EXPECT_EQ(order.find("prVt"), std::string::npos) << order;
  }
}

TEST(PngChunkRules, AnUnknownChunkStaysAfterIdatInAnAnimation) {
  const Bytes f = png({ihdr(2), {"prVt", {1}}, actl(2), fctl(0), kRgbIdat,
      {"miDd", {2}}, fctl(1), fdat(2, rgb_data(0, 255, 0)), {"poSt", {3}},
      kIend});
  expect_clean(f);
  const Loaded l = load(f);
  const std::string order = types(save(l.doc).chunks);
  EXPECT_EQ(order, "IHDR prVt acTL fcTL IDAT fcTL fdAT miDd poSt IEND");
}

// ---------------------------------------------------------------------------
// cLLI states what the pixels are (11.3.2.8); mDCV what they were made on.
// ---------------------------------------------------------------------------

namespace {

const Chunk kCicp = cicp(9, 16);

Bytes hdr_still() {
  return png({ihdr(2), kCicp, mdcv(40000000), clli(10000000), kRgbIdat,
      kIend});
}

Bytes hdr_animation() {
  return png({ihdr(2), kCicp, mdcv(40000000), clli(10000000), actl(2),
      fctl(0), kRgbIdat, fctl(1), fdat(2, rgb_data(0, 255, 0)), kIend});
}

void expect_kept(const GIMG_Doc * doc) {
  for (GIMG_Meta_Policy policy :
      {GIMG_META_PRESERVE_ALL, GIMG_META_KEEP_RAW_ONLY}) {
    const Saved s = save(doc, policy);
    ASSERT_EQ(s.result, GIMG_OK);
    EXPECT_EQ(all_of(s.chunks, "cLLI"),
        std::vector<Bytes>{clli(10000000).data});
    EXPECT_EQ(
        all_of(s.chunks, "mDCV"), std::vector<Bytes>{mdcv(40000000).data});
    for (const std::string & said : s.said) {
      EXPECT_EQ(said.find("cLLI"), std::string::npos) << said;
    }
  }
}

void expect_dropped(const GIMG_Doc * doc) {
  for (GIMG_Meta_Policy policy : {GIMG_META_PRESERVE_ALL,
           GIMG_META_STRIP_GPS, GIMG_META_NORMALIZE_EXIF,
           GIMG_META_KEEP_RAW_ONLY}) {
    SCOPED_TRACE((int)policy);
    const Saved s = save(doc, policy);
    ASSERT_EQ(s.result, GIMG_OK);
    EXPECT_TRUE(all_of(s.chunks, "cLLI").empty()) << types(s.chunks);
    EXPECT_EQ(
        all_of(s.chunks, "mDCV"), std::vector<Bytes>{mdcv(40000000).data});
    size_t reported = 0;
    for (const std::string & said : s.said) {
      reported += said.find("Format-specific metadata dropped: cLLI") == 0;
    }
    EXPECT_EQ(reported, 1u);
  }
}


} // namespace

TEST(PngContentLight, UnchangedPixelsKeepIt) {
  expect_kept(load(hdr_still()).doc);
  expect_kept(load(hdr_animation()).doc);
  {
    const Loaded l = load(hdr_still());
    ASSERT_EQ(gimg_item_ensure_decoded(gimg_doc_item(l.doc, 0), nullptr),
        GIMG_OK);
    // Reading the pixels changes nothing, and neither does saving.
    ASSERT_NE(gimg_raster_pixels_const(
                  gimg_item_raster(gimg_doc_item(l.doc, 0))),
        nullptr);
    expect_kept(l.doc);
    expect_kept(l.doc);
  }
  {
    const Loaded l = load(hdr_animation());
    for (size_t i = 0; i < 2; i++) {
      attach(l.doc, i, decoded(l.doc, i));
    }
    expect_kept(l.doc);
  }
}

TEST(PngContentLight, ChangedPixelsDropIt) {
  {
    SCOPED_TRACE("written through the raster the item holds");
    const Loaded l = load(hdr_still());
    ASSERT_EQ(gimg_item_ensure_decoded(gimg_doc_item(l.doc, 0), nullptr),
        GIMG_OK);
    *(uint8_t *)gimg_raster_pixels(
        gimg_item_raster(gimg_doc_item(l.doc, 0))) = 1;
    expect_dropped(l.doc);
  }
  {
    SCOPED_TRACE("edited between the decode and the attach");
    const Loaded l = load(hdr_still());
    GIMG_Raster * r = decoded(l.doc, 0);
    *(uint8_t *)gimg_raster_pixels(r) = 1;
    attach(l.doc, 0, r);
    expect_dropped(l.doc);
  }
  {
    SCOPED_TRACE("another color description over the same samples");
    const Loaded l = load(hdr_still());
    GIMG_Raster * r = decoded(l.doc, 0);
    GCOL_Color_Info info = *gimg_raster_color_info_const(r);
    info.transfer = GCOL_TRANSFER_SRGB;
    ASSERT_EQ(gimg_raster_set_color_info(r, &info), GIMG_OK);
    attach(l.doc, 0, r);
    // Another cICP is written, and neither HDR chunk goes with it.
    const Saved s = save(l.doc);
    EXPECT_TRUE(all_of(s.chunks, "cLLI").empty()) << types(s.chunks);
    EXPECT_TRUE(all_of(s.chunks, "mDCV").empty()) << types(s.chunks);
    EXPECT_TRUE(mentions(s.said,
        "Format-specific metadata dropped: cLLI"));
    EXPECT_TRUE(mentions(s.said, "and mDCV"));
  }
  {
    SCOPED_TRACE("a raster of the caller's own");
    const Loaded l = load(hdr_still());
    GIMG_Raster * from = decoded(l.doc, 0);
    GIMG_Raster * mine = nullptr;
    ASSERT_EQ(gimg_raster_copy(from, &mine), GIMG_OK);
    gimg_raster_destroy(from);
    attach(l.doc, 0, mine);
    expect_dropped(l.doc);
  }
  {
    SCOPED_TRACE("another document's decode");
    const Loaded other = load(hdr_still());
    const Loaded l = load(hdr_still());
    attach(l.doc, 0, decoded(other.doc, 0));
    expect_dropped(l.doc);
  }
  {
    SCOPED_TRACE("one frame of two changed");
    const Loaded l = load(hdr_animation());
    GIMG_Raster * r = decoded(l.doc, 1);
    *(uint8_t *)gimg_raster_pixels(r) = 1;
    attach(l.doc, 1, r);
    expect_dropped(l.doc);
  }
  {
    SCOPED_TRACE("a frame showing another frame");
    const Loaded l = load(hdr_animation());
    attach(l.doc, 0, decoded(l.doc, 1));
    expect_dropped(l.doc);
  }
  {
    SCOPED_TRACE("a frame removed");
    const Loaded l = load(hdr_animation());
    ASSERT_EQ(gimg_doc_set_item_count(l.doc, 1), GIMG_OK);
    expect_dropped(l.doc);
  }
  {
    SCOPED_TRACE("premultiplied");
    const Bytes f = png({ihdr(6), kCicp, mdcv(40000000), clli(10000000),
        {"IDAT", zlib_stored({0, 9, 9, 9, 128, 9, 9, 9, 128, 0, 9, 9, 9, 128,
                     9, 9, 9, 128})},
        kIend});
    const Loaded l = load(f);
    ASSERT_EQ(gimg_item_ensure_decoded(gimg_doc_item(l.doc, 0), nullptr),
        GIMG_OK);
    ASSERT_EQ(gimg_alpha_premultiply(
                  gimg_item_raster(gimg_doc_item(l.doc, 0))),
        GIMG_OK);
    expect_dropped(l.doc);
  }
}

TEST(PngChunkRules, ValuesNoFieldDefinesAreRefused) {
  const Bytes f = png({ihdr(2), kRgbIdat, kIend});
  How how;
  how.duplicate = 2;
  EXPECT_EQ(load(f, how).result, GIMG_ERR_INVALID);
  how = How();
  how.misplaced = 2;
  EXPECT_EQ(load(f, how).result, GIMG_ERR_INVALID);
  how = How();
  how.extra = GIMG_PNG_APNG_ERRORS_PLAY + 1;
  EXPECT_EQ(load(f, how).result, GIMG_ERR_INVALID);
}

// ---------------------------------------------------------------------------
// A color description changed after the load.
// ---------------------------------------------------------------------------

namespace {

/** Set item 0's description to @p change applied to what the file gave it. */
template <typename F> void recolor(GIMG_Doc * doc, F change) {
  GIMG_Item * item = gimg_doc_item(doc, 0);
  ASSERT_EQ(gimg_item_ensure_decoded(item, nullptr), GIMG_OK);
  GIMG_Raster * r = gimg_item_raster(item);
  GCOL_Color_Info info = *gimg_raster_color_info_const(r);
  change(info);
  ASSERT_EQ(gimg_raster_set_color_info(r, &info), GIMG_OK);
}

void to_linear_srgb(GCOL_Color_Info & ci) {
  gcol_color_info_default(&ci);
  (void)gcol_color_info_set_gamut(&ci, GCOL_PRIMARIES_SRGB);
  ci.transfer = GCOL_TRANSFER_LINEAR;
}

} // namespace

TEST(PngColorEdit, EveryStaleColorChunkIsReplaced) {
  const Chunk gama = {"gAMA", words({45455})};
  const Chunk chrm = {"cHRM",
      words({31270, 32900, 64000, 33000, 30000, 60000, 15000, 6000})};
  const Chunk srgb = {"sRGB", {1}};
  const Bytes f = png({ihdr(2), cicp(9, 16), mdcv(40000000), iccp('a'), srgb,
      gama, chrm, kRgbIdat, kIend});
  const Loaded l = load(f);
  ASSERT_EQ(l.result, GIMG_OK);
  // Unedited: every color chunk byte for byte.
  Saved s = save(l.doc);
  for (const char * type : {"cICP", "mDCV", "iCCP", "sRGB", "gAMA", "cHRM"}) {
    EXPECT_EQ(all_of(s.chunks, type), all_of(chunks_of(f), type)) << type;
  }
  recolor(l.doc, to_linear_srgb);
  s = save(l.doc);
  ASSERT_EQ(s.result, GIMG_OK);
  EXPECT_EQ(types(s.chunks), "IHDR cHRM gAMA IDAT IEND");
  EXPECT_EQ(all_of(s.chunks, "gAMA"), std::vector<Bytes>{words({100000})});
  EXPECT_TRUE(mentions(s.said, "mDCV belongs to the cICP"));
  // KEEP_RAW_ONLY keeps a cICP, so what takes its place is written.
  s = save(l.doc, GIMG_META_KEEP_RAW_ONLY);
  EXPECT_EQ(types(s.chunks), "IHDR cHRM gAMA IDAT IEND");
  // A raster that states nothing: no color chunk, and said.
  recolor(l.doc, [](GCOL_Color_Info & ci) { gcol_color_info_default(&ci); });
  s = save(l.doc);
  EXPECT_EQ(types(s.chunks), "IHDR IDAT IEND");
  EXPECT_TRUE(mentions(s.said, "the raster's description was changed"));
}

TEST(PngColorEdit, MdcvStaysWithItsCicp) {
  const Bytes f =
      png({ihdr(2), cicp(9, 16), mdcv(40000000), kRgbIdat, kIend});
  // A change that leaves the cICP as it was: the rendering intent.
  {
    const Loaded l = load(f);
    recolor(l.doc, [](GCOL_Color_Info & ci) {
      ci.intent = GCOL_INTENT_SATURATION;
    });
    const Saved s = save(l.doc);
    EXPECT_EQ(all_of(s.chunks, "cICP"),
        std::vector<Bytes>{cicp(9, 16).data})
        << types(s.chunks);
    EXPECT_EQ(
        all_of(s.chunks, "mDCV"), std::vector<Bytes>{mdcv(40000000).data});
  }
  // Another cICP: the mDCV goes with the old one.
  {
    const Loaded l = load(f);
    recolor(l.doc, [](GCOL_Color_Info & ci) {
      ci.transfer = GCOL_TRANSFER_HLG;
    });
    const Saved s = save(l.doc);
    EXPECT_EQ(all_of(s.chunks, "cICP"),
        std::vector<Bytes>{cicp(9, 18).data})
        << types(s.chunks);
    EXPECT_TRUE(all_of(s.chunks, "mDCV").empty());
    EXPECT_TRUE(mentions(s.said, "mDCV"));
  }
}

TEST(PngColorEdit, ADescriptionNotChangedKeepsItsChunks) {
  // An iCCP the decoder cannot use is not part of the description, and stays.
  const Bytes f = png({ihdr(2), iccp('a'), kRgbIdat, kIend});
  for (int how = 0; how < 3; how++) {
    SCOPED_TRACE(how);
    const Loaded l = load(f);
    ASSERT_EQ(l.result, GIMG_OK);
    GIMG_Raster * r = decoded(l.doc, 0);
    ASSERT_NE(r, nullptr);
    if (how == 1) {
      static_cast<uint8_t *>(gimg_raster_pixels(r))[0] = 7;
    }
    if (how == 2) {
      GIMG_Raster * copy = nullptr;
      ASSERT_EQ(gimg_raster_copy(r, &copy), GIMG_OK);
      gimg_raster_destroy(r);
      r = copy;
    }
    attach(l.doc, 0, r);
    EXPECT_EQ(
        all_of(save(l.doc).chunks, "iCCP"), std::vector<Bytes>{iccp('a').data});
  }
  // The reading of sRGB beside gAMA that applies the gAMA is the file's too.
  const Bytes g = png({ihdr(2), {"sRGB", {0}}, {"gAMA", words({100000})},
      kRgbIdat, kIend});
  const Loaded l = load(g);
  GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
  o.png_srgb_chrm_gama = GIMG_PNG_SRGB_CHRM_GAMA_APPLY;
  GIMG_Raster * r = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(l.doc, 0), &o, &r), GIMG_OK);
  GIMG_Raster * copy = nullptr;
  ASSERT_EQ(gimg_raster_copy(r, &copy), GIMG_OK);
  gimg_raster_destroy(r);
  attach(l.doc, 0, copy);
  EXPECT_EQ(types(save(l.doc).chunks), "IHDR sRGB gAMA IDAT IEND");
}

TEST(PngColorEdit, AnAnimationsDescriptionIsItsFirstFrames) {
  const Bytes f = png({ihdr(2), {"sRGB", {0}}, actl(2), fctl(0), kRgbIdat,
      fctl(1), fdat(2, rgb_data(0, 255, 0)), kIend});
  {
    const Loaded l = load(f);
    recolor(l.doc, to_linear_srgb);
    const Saved s = save(l.doc);
    EXPECT_TRUE(all_of(s.chunks, "sRGB").empty()) << types(s.chunks);
    EXPECT_EQ(all_of(s.chunks, "gAMA"), std::vector<Bytes>{words({100000})});
  }
  // Only a later frame changed: the file's chunks stay, and it is said.
  const Loaded l = load(f);
  GIMG_Raster * r = decoded(l.doc, 1);
  GCOL_Color_Info linear;
  to_linear_srgb(linear);
  ASSERT_EQ(gimg_raster_set_color_info(r, &linear), GIMG_OK);
  attach(l.doc, 1, r);
  const Saved s = save(l.doc);
  EXPECT_EQ(all_of(s.chunks, "sRGB"), std::vector<Bytes>{Bytes{0}});
  EXPECT_TRUE(mentions(s.said, "states its own"));
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
