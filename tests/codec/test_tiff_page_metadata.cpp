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
 * A multi-page TIFF's metadata is each page's own.
 *
 * The TIFF writer wrote the document's metadata onto every page, and so a
 * page could carry only the first page's description, resolution, XMP,
 * informational strings and ink names. It now writes each page's: an item's
 * own metadata when it has some, and the document's, which is the first
 * page's, when it shares it. What one page cannot carry is reported under the
 * kind it is, as for a document's.
 *
 * The reader is the other half. A later page used to give the document
 * nothing - its tags were read, checked against the retained-memory budget
 * and dropped - so a multi-page TIFF came back with the first page's
 * metadata only. Each directory's kept tags now reach its item: shared with
 * the document when they are the first page's, the item's own when they are
 * anything else.
 *
 * What a written file says is read with tests/codec/tiff_walk.h, not with the
 * library's loader, which is the other half of every round trip, and the
 * source file and the written one are both read by libtiff as well (its
 * TIFFGetField, through tests/tools/tiff-oracle's --tags), which is what says
 * the tags are where TIFF puts them.
 */

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ghoti.io/color/color.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <map>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include "../../src/codec/codec_internal.h"
#include "../failing_allocator.h"
#include "../oracle_gate.h"
#include "../save_cases.h"
#include "tiff_walk.h"

namespace {

using Bytes = std::vector<uint8_t>;

struct Saved {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  Bytes file;
  std::vector<std::string> warnings;
};

Saved save(const GIMG_Doc * doc,
    GIMG_Meta_Policy policy = GIMG_META_PRESERVE_ALL, const char * format = "tiff") {
  Saved out;
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&s), GIMG_OK);
  GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
  o.metadata_policy = policy;
  GIMG_Save_Report rep = GIMG_SAVE_REPORT_INIT;
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  rep.diagnostics = &d;
  out.result = gimg_doc_save(doc, s, format, &o, &rep);
  const void * buf = nullptr;
  size_t size = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(s, &buf, &size));
  out.file.assign((const uint8_t *)buf, (const uint8_t *)buf + size);
  for (size_t i = 0; i < d.count; i++) {
    out.warnings.push_back(
        d.items[i].recommended_action ? d.items[i].recommended_action : "");
  }
  gimg_diagnostics_destroy(&d);
  gimg_stream_destroy(s);
  return out;
}

std::string all(const Saved & s) {
  std::string out;
  for (const std::string & w : s.warnings) {
    out += (out.empty() ? "" : " | ") + w;
  }
  return out.empty() ? "(none)" : out;
}

/** The first warning that begins with @p kind, or "". */
std::string warned(const Saved & s, const char * kind) {
  for (const std::string & w : s.warnings) {
    if (w.rfind(kind, 0) == 0) {
      return w;
    }
  }
  return "";
}

/** A tag's value bytes as the file holds them, or "(absent)". */
std::string bytes_of(
    const Bytes & file, const tiff_walk::Directory & d, uint16_t tag) {
  auto it = d.tags.find(tag);
  if (it == d.tags.end()) {
    return "(absent)";
  }
  return std::string(file.begin() + (std::ptrdiff_t)it->second.value_at,
      file.begin() + (std::ptrdiff_t)(it->second.value_at +
                         it->second.value_size));
}

/** An ASCII value as written: the text and its terminating NUL. */
std::string z(const char * s) { return std::string(s, std::strlen(s) + 1u); }

/** A W x H raster of @p n inks at 8 bits, stating coverage polarity. */
GIMG_Raster * ink_raster(uint8_t n) {
  GIMG_Pixel_Format f;
  EXPECT_EQ(gimg_pixel_format_multichannel(n, 8, &f), GIMG_OK);
  f.channel_model = GIMG_CHANNEL_UNKNOWN;
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create(4, 3, &f, GIMG_RASTER_OWNED, nullptr, 0, &r),
      GIMG_OK);
  if (!r) {
    return nullptr;
  }
  unsigned char * px = (unsigned char *)gimg_raster_pixels(r);
  for (size_t i = 0; i < gimg_raster_stride_bytes(r) * 3u; i++) {
    px[i] = (unsigned char)(i * 37u + 11u);
  }
  GCOL_Color_Info ci;
  gcol_color_info_default(&ci);
  ci.cmyk_polarity = GCOL_CMYK_POLARITY_REFLECTION;
  EXPECT_EQ(gimg_raster_set_color_info(r, &ci), GIMG_OK);
  return r;
}

GIMG_Doc * pages(size_t n) {
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_create(&doc), GIMG_OK);
  EXPECT_EQ(gimg_doc_set_item_count(doc, n), GIMG_OK);
  for (size_t i = 0; i < n; i++) {
    EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, i),
        gimg_test::make_raster(GIMG_PIXEL_RGBA8, 6, 4, 0u)));
  }
  return doc;
}

const char kXmp0[] = "<x:xmpmeta>page zero</x:xmpmeta>";

/** The document's metadata, which is the first page's. */
void first_page_metadata(GIMG_Doc * doc) {
  GIMG_Meta_Common * c = nullptr;
  ASSERT_EQ(gimg_doc_ensure_meta_common(doc, &c), GIMG_OK);
  ASSERT_EQ(gimg_meta_common_set_description(c, "first page"), GIMG_OK);
  ASSERT_EQ(GIMG_OK, gimg_meta_common_set_dpi(c, 300u, 300u));
  GIMG_Meta_Raw * r = nullptr;
  ASSERT_EQ(gimg_doc_ensure_meta_raw(doc, &r), GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(r, "tiff", 700u, kXmp0, sizeof(kXmp0) - 1u),
      GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(r, "tiff", 315u, "Artist A", 9u), GIMG_OK);
}

} // namespace

TEST(TiffPageMetadata, EachPageWritesItsOwnMetadata) {
  GIMG_Doc * doc = pages(3);
  ASSERT_NE(doc, nullptr);
  first_page_metadata(doc);
  // The second page: its own description, resolution and Artist, a Software
  // string the first page has not, and no XMP.
  GIMG_Meta_Raw * r = nullptr;
  GIMG_Meta_Common * c = nullptr;
  ASSERT_EQ(gimg_item_ensure_own_meta(gimg_doc_item(doc, 1), &r, &c), GIMG_OK);
  ASSERT_EQ(gimg_meta_common_set_description(c, "second page"), GIMG_OK);
  ASSERT_EQ(GIMG_OK, gimg_meta_common_set_dpi(c, 72u, 144u));
  ASSERT_EQ(gimg_meta_raw_remove(r, "tiff", 700u), GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_remove(r, "tiff", 315u), GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(r, "tiff", 315u, "Artist B", 9u), GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(r, "tiff", 305u, "Software", 9u), GIMG_OK);
  // The third shares the first's.
  const Saved t = save(doc);
  ASSERT_EQ(t.result, GIMG_OK) << all(t);
  EXPECT_TRUE(t.warnings.empty()) << all(t);
  const tiff_walk::File f = tiff_walk::walk(t.file);
  ASSERT_TRUE(f.ok);
  ASSERT_EQ(f.pages.size(), 3u);
  for (size_t p : {0u, 2u}) {
    SCOPED_TRACE(p);
    const tiff_walk::Directory & d = f.pages[p].dir;
    EXPECT_EQ(bytes_of(t.file, d, 270), z("first page"));
    EXPECT_EQ(bytes_of(t.file, d, 315), z("Artist A"));
    EXPECT_EQ(bytes_of(t.file, d, 305), "(absent)");
    EXPECT_EQ(bytes_of(t.file, d, 700), std::string(kXmp0));
    EXPECT_EQ(d.value(282, 0), 300u);
    EXPECT_EQ(d.value(282, 1), 1u);
    EXPECT_EQ(d.value(296), 2u);
  }
  const tiff_walk::Directory & d = f.pages[1].dir;
  EXPECT_EQ(bytes_of(t.file, d, 270), z("second page"));
  EXPECT_EQ(bytes_of(t.file, d, 315), z("Artist B"));
  EXPECT_EQ(bytes_of(t.file, d, 305), z("Software"));
  EXPECT_EQ(bytes_of(t.file, d, 700), "(absent)");
  EXPECT_EQ(d.value(282, 0), 72u);
  EXPECT_EQ(d.value(283, 0), 144u);
  gimg_doc_destroy(doc);
}

TEST(TiffPageMetadata, APageWithEmptyMetadataOfItsOwnCarriesNone) {
  GIMG_Doc * doc = pages(2);
  ASSERT_NE(doc, nullptr);
  first_page_metadata(doc);
  GIMG_Meta_Raw * r = nullptr;
  GIMG_Meta_Common * c = nullptr;
  ASSERT_EQ(gimg_item_ensure_own_meta(gimg_doc_item(doc, 1), &r, &c), GIMG_OK);
  ASSERT_EQ(gimg_meta_common_set_description(c, nullptr), GIMG_OK);
  ASSERT_EQ(GIMG_OK, gimg_meta_common_set_dpi(c, 0u, 0u));
  ASSERT_EQ(gimg_meta_raw_remove(r, "tiff", 700u), GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_remove(r, "tiff", 315u), GIMG_OK);
  const Saved t = save(doc);
  ASSERT_EQ(t.result, GIMG_OK) << all(t);
  EXPECT_TRUE(t.warnings.empty()) << all(t);
  const tiff_walk::File f = tiff_walk::walk(t.file);
  ASSERT_EQ(f.pages.size(), 2u);
  const tiff_walk::Directory & d = f.pages[1].dir;
  for (uint16_t tag : {270, 315, 700}) {
    EXPECT_EQ(bytes_of(t.file, d, tag), "(absent)") << tag;
  }
  // Baseline's resolution, saying nothing: 1/1, no unit.
  EXPECT_EQ(d.value(282, 0), 1u);
  EXPECT_EQ(d.value(296), 1u);
  gimg_doc_destroy(doc);
}

TEST(TiffPageMetadata, EachInkPageWritesTheNamesThatDescribeIt) {
  // The first page is RGBA; the second and third are pages of three and two
  // inks, each with names of its own; the fourth is three inks sharing the
  // document's names, which name three inks.
  GIMG_Doc * doc = pages(4);
  ASSERT_NE(doc, nullptr);
  ASSERT_EQ(GIMG_OK,
      gimg_item_set_raster(gimg_doc_item(doc, 1), ink_raster(3)));
  ASSERT_EQ(GIMG_OK,
      gimg_item_set_raster(gimg_doc_item(doc, 2), ink_raster(2)));
  ASSERT_EQ(GIMG_OK,
      gimg_item_set_raster(gimg_doc_item(doc, 3), ink_raster(3)));
  const std::string shared("Red\0Green\0Blue\0", 15);
  const std::string three("Gold\0Silver\0Bronze\0", 19);
  const std::string two("Spot 1\0Spot 2\0", 14);
  GIMG_Meta_Raw * r = nullptr;
  ASSERT_EQ(gimg_item_ensure_own_meta(gimg_doc_item(doc, 1), &r, nullptr),
      GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(r, "tiff", 333u, three.data(), three.size()),
      GIMG_OK);
  ASSERT_EQ(gimg_item_ensure_own_meta(gimg_doc_item(doc, 2), &r, nullptr),
      GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(r, "tiff", 333u, two.data(), two.size()),
      GIMG_OK);
  // The first page cannot carry the document's names, and it is reported.
  ASSERT_EQ(gimg_doc_ensure_meta_raw(doc, &r), GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(r, "tiff", 333u, shared.data(), shared.size()),
      GIMG_OK);
  const Saved t = save(doc);
  ASSERT_EQ(t.result, GIMG_OK) << all(t);
  EXPECT_NE(warned(t, "Format-specific metadata dropped: InkNames are written "
                      "on an InkSet 2 page"),
      "")
      << all(t);
  const tiff_walk::File f = tiff_walk::walk(t.file);
  ASSERT_EQ(f.pages.size(), 4u);
  EXPECT_EQ(bytes_of(t.file, f.pages[0].dir, 333), "(absent)");
  EXPECT_EQ(bytes_of(t.file, f.pages[1].dir, 333), three);
  EXPECT_EQ(bytes_of(t.file, f.pages[2].dir, 333), two);
  EXPECT_EQ(bytes_of(t.file, f.pages[3].dir, 333), shared);
  EXPECT_EQ(f.pages[2].dir.value(334), 2u);
  gimg_doc_destroy(doc);
}

TEST(TiffPageMetadata, WhatAPageCannotCarryIsReported) {
  struct Case {
    const char * name;
    const char * id;
    uint32_t tag;
    const char * kind;
  };
  const Case cases[] = {
      {"a JPEG's Exif", "jpeg", 0xE100u, "Exif dropped: the TIFF writer"},
      {"a TIFF tag this writer does not write", "tiff", 37724u,
          "Format-specific metadata dropped"},
      {"another format's text", "x-test", 1u, "Format-specific metadata dropped"},
      {"names on a page that is not inks", "tiff", 333u,
          "Format-specific metadata dropped: InkNames"},
  };
  for (const Case & k : cases) {
    SCOPED_TRACE(k.name);
    GIMG_Doc * doc = pages(2);
    ASSERT_NE(doc, nullptr);
    GIMG_Meta_Raw * r = nullptr;
    ASSERT_EQ(gimg_item_ensure_own_meta(gimg_doc_item(doc, 1), &r, nullptr),
        GIMG_OK);
    ASSERT_EQ(gimg_meta_raw_attach(r, k.id, k.tag, "A\0", 2u), GIMG_OK);
    Saved t = save(doc);
    ASSERT_EQ(t.result, GIMG_OK) << all(t);
    EXPECT_NE(warned(t, k.kind), "") << all(t);
    EXPECT_EQ(warned(t, "Item metadata"), "") << all(t);
    // Removed as asked is not lost.
    t = save(doc, GIMG_META_DROP_ALL);
    ASSERT_EQ(t.result, GIMG_OK) << all(t);
    EXPECT_TRUE(t.warnings.empty()) << all(t);
    t = save(doc, GIMG_META_KEEP_COMMON_ONLY);
    ASSERT_EQ(t.result, GIMG_OK) << all(t);
    EXPECT_TRUE(t.warnings.empty()) << all(t);
    gimg_doc_destroy(doc);
  }
}

TEST(TiffPageMetadata, EachPagesMetadataFollowsThePolicy) {
  GIMG_Doc * doc = pages(2);
  ASSERT_NE(doc, nullptr);
  GIMG_Meta_Raw * r = nullptr;
  GIMG_Meta_Common * c = nullptr;
  ASSERT_EQ(gimg_item_ensure_own_meta(gimg_doc_item(doc, 1), &r, &c), GIMG_OK);
  ASSERT_EQ(gimg_meta_common_set_description(c, "second page"), GIMG_OK);
  ASSERT_EQ(GIMG_OK, gimg_meta_common_set_dpi(c, 72u, 72u));
  ASSERT_EQ(gimg_meta_raw_attach(r, "tiff", 700u, "<x/>", 4u), GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(r, "tiff", 315u, "B", 2u), GIMG_OK);
  struct Policy {
    GIMG_Meta_Policy policy;
    bool description, resolution, xmp, artist;
  };
  const Policy policies[] = {
      {GIMG_META_PRESERVE_ALL, true, true, true, true},
      {GIMG_META_DROP_ALL, false, false, false, false},
      {GIMG_META_STRIP_GPS, true, true, false, true},
      {GIMG_META_NORMALIZE_EXIF, true, true, true, true},
      {GIMG_META_KEEP_RAW_ONLY, false, false, true, true},
      {GIMG_META_KEEP_COMMON_ONLY, true, true, false, false},
  };
  for (const Policy & p : policies) {
    SCOPED_TRACE((int)p.policy);
    const Saved t = save(doc, p.policy);
    ASSERT_EQ(t.result, GIMG_OK) << all(t);
    EXPECT_TRUE(t.warnings.empty()) << all(t);
    const tiff_walk::File f = tiff_walk::walk(t.file);
    ASSERT_EQ(f.pages.size(), 2u);
    const tiff_walk::Directory & d = f.pages[1].dir;
    EXPECT_EQ(d.has(270), p.description);
    EXPECT_EQ(d.value(296) == 2u, p.resolution);
    EXPECT_EQ(d.has(700), p.xmp);
    EXPECT_EQ(d.has(315), p.artist);
    // The first page has nothing, under every policy.
    EXPECT_FALSE(f.pages[0].dir.has(270) || f.pages[0].dir.has(700) ||
        f.pages[0].dir.has(315));
  }
  gimg_doc_destroy(doc);
}

// ---------------------------------------------------------------------------
// The reader: a multi-page file built byte by byte
// ---------------------------------------------------------------------------

namespace {

void put16(Bytes & b, uint32_t v) {
  b.push_back((uint8_t)v);
  b.push_back((uint8_t)(v >> 8));
}

void put32(Bytes & b, uint32_t v) {
  put16(b, v & 0xFFFFu);
  put16(b, v >> 16);
}

/** One directory entry of a source file: little-endian values. */
struct Ent {
  uint16_t tag;
  uint16_t type;
  uint32_t count;
  Bytes raw;
};

Ent shorts(uint16_t tag, const std::vector<uint32_t> & v) {
  Ent e{tag, 3u, (uint32_t)v.size(), {}};
  for (uint32_t x : v) {
    put16(e.raw, x);
  }
  return e;
}

Ent longs(uint16_t tag, const std::vector<uint32_t> & v) {
  Ent e{tag, 4u, (uint32_t)v.size(), {}};
  for (uint32_t x : v) {
    put32(e.raw, x);
  }
  return e;
}

Ent rational(uint16_t tag, uint32_t num, uint32_t den) {
  Ent e{tag, 5u, 1u, {}};
  put32(e.raw, num);
  put32(e.raw, den);
  return e;
}

/** An ASCII entry: @p s as given, which carries its own NULs. */
Ent ascii(uint16_t tag, const std::string & s) {
  return Ent{tag, 2u, (uint32_t)s.size(), Bytes(s.begin(), s.end())};
}

Ent bytes(uint16_t tag, const std::string & s) {
  return Ent{tag, 1u, (uint32_t)s.size(), Bytes(s.begin(), s.end())};
}

/** One page of a source file: 4 x 3 at 8 bits, RGB (photometric 2) or
 * separated (5) with @p samples inks, one strip. */
struct PageSpec {
  uint32_t photometric;
  uint32_t samples;
  std::vector<Ent> extra;
  uint8_t seed;
};

const uint32_t kW = 4, kH = 3;

/** A classic little-endian TIFF of these pages in one chain: every strip
 * first, then each directory followed by its own values. */
Bytes tiff_of(const std::vector<PageSpec> & pages) {
  Bytes f = {'I', 'I', 42, 0, 0, 0, 0, 0};
  std::vector<uint32_t> strip_at;
  for (const PageSpec & p : pages) {
    strip_at.push_back((uint32_t)f.size());
    for (uint32_t i = 0; i < kW * kH * p.samples; i++) {
      f.push_back((uint8_t)(i * 29u + p.seed));
    }
    if (f.size() & 1u) {
      f.push_back(0u);
    }
  }
  std::vector<size_t> next_field;
  for (size_t k = 0; k < pages.size(); k++) {
    const PageSpec & p = pages[k];
    std::vector<Ent> ents = {longs(256, {kW}), longs(257, {kH}),
        shorts(258, std::vector<uint32_t>(p.samples, 8u)), shorts(259, {1}),
        shorts(262, {p.photometric}), longs(273, {strip_at[k]}),
        shorts(277, {p.samples}), longs(278, {kH}),
        longs(279, {kW * kH * p.samples}), shorts(284, {1})};
    for (const Ent & x : p.extra) {
      ents.push_back(x);
    }
    std::sort(ents.begin(), ents.end(),
        [](const Ent & a, const Ent & b) { return a.tag < b.tag; });
    const size_t dir_at = f.size();
    if (k == 0) {
      f[4] = (uint8_t)dir_at;
      f[5] = (uint8_t)(dir_at >> 8);
      f[6] = (uint8_t)(dir_at >> 16);
      f[7] = (uint8_t)(dir_at >> 24);
    }
    else {
      const size_t at = next_field.back();
      for (int b = 0; b < 4; b++) {
        f[at + (size_t)b] = (uint8_t)(dir_at >> (8 * b));
      }
    }
    size_t pool_at = dir_at + 2u + ents.size() * 12u + 4u;
    Bytes pool;
    put16(f, (uint32_t)ents.size());
    for (const Ent & e : ents) {
      put16(f, e.tag);
      put16(f, e.type);
      put32(f, e.count);
      if (e.raw.size() <= 4u) {
        Bytes v = e.raw;
        v.resize(4u, 0u);
        f.insert(f.end(), v.begin(), v.end());
      }
      else {
        put32(f, (uint32_t)(pool_at + pool.size()));
        pool.insert(pool.end(), e.raw.begin(), e.raw.end());
        if (pool.size() & 1u) {
          pool.push_back(0u);
        }
      }
    }
    next_field.push_back(f.size());
    put32(f, 0u);
    f.insert(f.end(), pool.begin(), pool.end());
  }
  return f;
}

const char kXmpA[] = "<x:xmpmeta>the first page's packet</x:xmpmeta>";
const std::string kThree("Gold\0Silver\0Bronze\0", 19);
const std::string kTwo("Spot 1\0Spot 2\0", 14);

/** The source every reader test starts from, and what each page keeps. */
std::vector<PageSpec> source_pages() {
  const std::vector<Ent> first = {ascii(270, z("first page")),
      ascii(305, z("A Writer")), ascii(315, z("Artist A")),
      bytes(700, kXmpA), shorts(296, {2}), rational(282, 300, 1),
      rational(283, 300, 1)};
  return {
      // 0: RGB, the document's metadata.
      {2u, 3u, first, 1u},
      // 1: three inks with their names, another description and Artist, no
      // XMP and no Software, a resolution in centimetres.
      {5u, 3u,
          {ascii(270, z("second page")), ascii(315, z("Artist B")),
              shorts(332, {2}), ascii(333, kThree), shorts(334, {3}),
              shorts(296, {3}), rational(282, 100, 1), rational(283, 50, 1)},
          2u},
      // 2: RGB, keeping exactly the first page's tags (other pixels).
      {2u, 3u, first, 3u},
      // 3: two inks and their names, nothing else.
      {5u, 2u, {shorts(332, {2}), ascii(333, kTwo)}, 4u},
      // 4: RGB, the first page's description and resolution, and only
      // another Artist: its common fields are the first page's, its raw
      // blocks are not.
      {2u, 3u,
          {ascii(270, z("first page")), ascii(315, z("Artist C")),
              shorts(296, {2}), rational(282, 300, 1), rational(283, 300, 1)},
          6u},
      // 5: RGB with no metadata, and pixels twice as wide as they are tall,
      // beside the first page's square ones: a ratio of the page's own.
      {2u, 3u, {shorts(296, {1}), rational(282, 1, 1), rational(283, 2, 1)},
          5u},
  };
}

struct Load {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  Bytes keep;
  GIMG_Doc * doc = nullptr;
  std::vector<GIMG_Diagnostic> diags;
  Load() = default;
  Load(const Load &) = delete;
  Load & operator=(const Load &) = delete;
  ~Load() { gimg_doc_destroy(doc); }
};

void load(const Bytes & file, Load & l, int strict = 0) {
  l.keep = file;
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(l.keep.data(), l.keep.size(), &s),
      GIMG_OK);
  GIMG_Load_Options lo = GIMG_LOAD_OPTIONS_INIT;
  lo.strict = (uint8_t)strict;
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  l.result = gimg_doc_load(s, &lo, &d, &l.doc);
  for (size_t i = 0; i < d.count; i++) {
    l.diags.push_back(d.items[i]);
  }
  gimg_diagnostics_destroy(&d);
  gimg_stream_destroy(s);
}

std::string raw_block(const GIMG_Meta_Raw * raw, uint32_t tag) {
  size_t n = 0;
  if (!raw || gimg_meta_raw_get(raw, "tiff", tag, nullptr, &n) != GIMG_OK) {
    return "(absent)";
  }
  std::string out(n, '\0');
  EXPECT_EQ(gimg_meta_raw_get(raw, "tiff", tag, out.data(), &n), GIMG_OK);
  return out;
}

/** What describes one item, as text: the description, the resolution and
 * each kept tag. Two items say the same thing when these are equal. */
std::string item_says(const GIMG_Item * item) {
  std::ostringstream o;
  const GIMG_Meta_Common * c = gimg_item_meta_common(item);
  const char * desc = gimg_meta_common_description(c);
  uint32_t x = 0, y = 0;
  EXPECT_EQ(GIMG_OK, gimg_meta_common_dpi(c, &x, &y));
  o << "270=" << (desc ? desc : "(none)") << " dpi=" << x << "x" << y;
  const GIMG_Meta_Raw * r = gimg_item_meta_raw(item);
  for (uint32_t tag : {700u, 269u, 271u, 272u, 285u, 305u, 306u, 315u, 316u,
           33432u, 333u}) {
    const std::string b = raw_block(r, tag);
    if (b != "(absent)") {
      o << " " << tag << "=";
      for (unsigned char ch : b) {
        o << (ch ? (char)ch : '|');
      }
    }
  }
  return o.str();
}

/** What each page of the source keeps, as item_says() spells it. */
std::vector<std::string> source_says() {
  const std::string first = "270=first page dpi=300x300 700=" +
      std::string(kXmpA) + " 305=A Writer| 315=Artist A|";
  return {first,
      // 100 and 50 dots per centimetre, rounded to whole dots per inch.
      "270=second page dpi=254x127 315=Artist B| 333=Gold|Silver|Bronze|",
      first, "270=(none) dpi=0x0 333=Spot 1|Spot 2|",
      "270=first page dpi=300x300 315=Artist C|", "270=(none) dpi=0x0"};
}

} // namespace

TEST(TiffPageMetadata, EachPageKeepsItsOwnMetadataOnLoad) {
  Load l;
  load(tiff_of(source_pages()), l);
  ASSERT_EQ(l.result, GIMG_OK);
  ASSERT_EQ(gimg_doc_item_count(l.doc), 6u);
  const std::vector<std::string> want = source_says();
  for (size_t i = 0; i < 6; i++) {
    EXPECT_EQ(item_says(gimg_doc_item(l.doc, i)), want[i]) << "page " << i;
  }
  // The document's is the first page's; the third page shares it and the
  // rest have their own.
  EXPECT_EQ(gimg_item_meta_raw(gimg_doc_item(l.doc, 0)), gimg_doc_meta_raw(l.doc));
  const int own[] = {0, 1, 0, 1, 1, 1};
  for (size_t i = 0; i < 6; i++) {
    EXPECT_EQ(gimg_item_has_own_meta(gimg_doc_item(l.doc, i)), own[i])
        << "page " << i;
  }
  // The pixel aspect ratio is each page's too: the last page's 2:1 is its
  // own, and every other page shares the first page's, which is none (a
  // resolution in inches or centimetres states none). Nothing is lost, so
  // nothing is said.
  EXPECT_TRUE(l.diags.empty());
  EXPECT_EQ(gimg_doc_pixel_aspect_ratio(l.doc, nullptr, nullptr), 0);
  for (size_t i = 0; i < 5; i++) {
    EXPECT_EQ(gimg_item_has_own_pixel_aspect_ratio(gimg_doc_item(l.doc, i)), 0)
        << "page " << i;
    EXPECT_EQ(gimg_item_pixel_aspect_ratio(gimg_doc_item(l.doc, i), nullptr,
                  nullptr),
        0)
        << "page " << i;
  }
  uint32_t num = 0, den = 0;
  EXPECT_EQ(gimg_item_has_own_pixel_aspect_ratio(gimg_doc_item(l.doc, 5)), 1);
  ASSERT_EQ(gimg_item_pixel_aspect_ratio(gimg_doc_item(l.doc, 5), &num, &den),
      1);
  EXPECT_EQ(num, 2u);
  EXPECT_EQ(den, 1u);
}

TEST(TiffPageMetadata, AFileWhosePagesAgreeLoadsAsBefore) {
  // The control: pages that keep the same tags all share the document's, and
  // a single page is the document.
  std::vector<PageSpec> p = source_pages();
  p[1] = p[0];
  p[3] = p[0];
  p[4] = p[0];
  p[5] = p[0];
  Load l;
  load(tiff_of(p), l);
  ASSERT_EQ(l.result, GIMG_OK);
  EXPECT_TRUE(l.diags.empty());
  for (size_t i = 0; i < 6; i++) {
    EXPECT_EQ(gimg_item_has_own_meta(gimg_doc_item(l.doc, i)), 0) << i;
    EXPECT_EQ(item_says(gimg_doc_item(l.doc, i)), source_says()[0]) << i;
  }
}

TEST(TiffPageMetadata, AStrictLoadKeepsEachPagesRatio) {
  // A page whose ratio is not the first page's was refused under strict
  // while the document kept one ratio: it is a valid file, and now one the
  // model holds.
  Load l;
  load(tiff_of(source_pages()), l, 1);
  ASSERT_EQ(l.result, GIMG_OK);
  EXPECT_TRUE(l.diags.empty());
  uint32_t num = 0, den = 0;
  ASSERT_EQ(gimg_item_pixel_aspect_ratio(gimg_doc_item(l.doc, 5), &num, &den),
      1);
  EXPECT_EQ(num, 2u);
  EXPECT_EQ(den, 1u);
}

TEST(TiffPageMetadata, EachPagesRatioIsItsOwnWhenTheFirstPageHasOne) {
  // A first page of 2:1 pixels; then a page of the same, one of 1:3, one of
  // square pixels, one with no resolution at all, and one in inches. The
  // second shares the document's; the third states its own; the last three
  // state "none", which is not the document's 2:1.
  std::vector<PageSpec> p = source_pages();
  const std::vector<Ent> two_to_one = {
      shorts(296, {1}), rational(282, 1, 1), rational(283, 2, 1)};
  p[0].extra = two_to_one;
  p[1] = p[5];
  p[1].extra = two_to_one;
  p[2].extra = {shorts(296, {1}), rational(282, 3, 1), rational(283, 1, 1)};
  p[3] = p[5];
  p[3].extra = {shorts(296, {1}), rational(282, 5, 1), rational(283, 5, 1)};
  p[4].extra = {};
  p[5].extra = {shorts(296, {2}), rational(282, 72, 1), rational(283, 72, 1)};
  Load l;
  load(tiff_of(p), l, 1);
  ASSERT_EQ(l.result, GIMG_OK);
  EXPECT_TRUE(l.diags.empty());
  const int own[] = {0, 0, 1, 1, 1, 1};
  const int has[] = {1, 1, 1, 0, 0, 0};
  const uint32_t want_num[] = {2, 2, 1, 0, 0, 0};
  const uint32_t want_den[] = {1, 1, 3, 0, 0, 0};
  for (size_t i = 0; i < 6; i++) {
    const GIMG_Item * item = gimg_doc_item(l.doc, i);
    uint32_t num = 0, den = 0;
    EXPECT_EQ(gimg_item_has_own_pixel_aspect_ratio(item), own[i]) << i;
    EXPECT_EQ(gimg_item_pixel_aspect_ratio(item, &num, &den), has[i]) << i;
    EXPECT_EQ(num, want_num[i]) << i;
    EXPECT_EQ(den, want_den[i]) << i;
  }
  // Written and read back, each page states what it stated.
  const Saved t = save(l.doc);
  ASSERT_EQ(t.result, GIMG_OK) << all(t);
  EXPECT_TRUE(t.warnings.empty()) << all(t);
  const tiff_walk::File f = tiff_walk::walk(t.file);
  ASSERT_EQ(f.pages.size(), 6u);
  EXPECT_EQ(f.pages[1].dir.value(283, 0), 2u);
  EXPECT_EQ(f.pages[2].dir.value(282, 0), 3u);
  EXPECT_EQ(f.pages[2].dir.value(283, 0), 1u);
  Load back;
  load(t.file, back, 1);
  ASSERT_EQ(back.result, GIMG_OK);
  for (size_t i = 0; i < 6; i++) {
    const GIMG_Item * item = gimg_doc_item(back.doc, i);
    uint32_t num = 0, den = 0;
    EXPECT_EQ(gimg_item_has_own_pixel_aspect_ratio(item), own[i]) << i;
    EXPECT_EQ(gimg_item_pixel_aspect_ratio(item, &num, &den), has[i]) << i;
    EXPECT_EQ(num, want_num[i]) << i;
    EXPECT_EQ(den, want_den[i]) << i;
  }
}

TEST(TiffPageMetadata, ARoundTripKeepsEveryPagesMetadata) {
  Load src;
  load(tiff_of(source_pages()), src);
  ASSERT_EQ(src.result, GIMG_OK);
  const Saved t = save(src.doc);
  ASSERT_EQ(t.result, GIMG_OK) << all(t);
  EXPECT_TRUE(t.warnings.empty()) << all(t);
  // What the file says, read without the library.
  const tiff_walk::File f = tiff_walk::walk(t.file);
  ASSERT_TRUE(f.ok);
  ASSERT_EQ(f.pages.size(), 6u);
  EXPECT_EQ(bytes_of(t.file, f.pages[1].dir, 333), kThree);
  EXPECT_EQ(bytes_of(t.file, f.pages[3].dir, 333), kTwo);
  EXPECT_EQ(bytes_of(t.file, f.pages[2].dir, 700), std::string(kXmpA));
  EXPECT_EQ(bytes_of(t.file, f.pages[1].dir, 700), "(absent)");
  EXPECT_EQ(bytes_of(t.file, f.pages[5].dir, 270), "(absent)");
  EXPECT_EQ(bytes_of(t.file, f.pages[4].dir, 315), z("Artist C"));
  EXPECT_EQ(bytes_of(t.file, f.pages[4].dir, 305), "(absent)");
  // And what the library reads back: the same pages, the same sharing.
  Load back;
  load(t.file, back);
  ASSERT_EQ(back.result, GIMG_OK);
  ASSERT_EQ(gimg_doc_item_count(back.doc), 6u);
  const std::vector<std::string> want = source_says();
  for (size_t i = 0; i < 6; i++) {
    EXPECT_EQ(item_says(gimg_doc_item(back.doc, i)), want[i]) << "page " << i;
    EXPECT_EQ(gimg_item_has_own_meta(gimg_doc_item(back.doc, i)),
        gimg_item_has_own_meta(gimg_doc_item(src.doc, i)))
        << "page " << i;
  }
  // The last page's own ratio is in the written file, and read back as its
  // own; a second round trip says nothing new.
  EXPECT_EQ(f.pages[5].dir.value(296), 1u);
  EXPECT_EQ(f.pages[5].dir.value(282, 0), 1u);
  EXPECT_EQ(f.pages[5].dir.value(283, 0), 2u);
  EXPECT_EQ(
      gimg_item_has_own_pixel_aspect_ratio(gimg_doc_item(back.doc, 5)), 1);
  EXPECT_TRUE(back.diags.empty());
  const Saved again = save(back.doc);
  ASSERT_EQ(again.result, GIMG_OK);
  EXPECT_TRUE(again.file == t.file) << "the second write differs";
}

TEST(TiffPageMetadata, TheRatioGoesOnThePagesWithoutAResolution) {
  // A first page stating a 2:1 pixel and a later page stating 300 dpi: the
  // ratio is the first page's, and the second page states none (its
  // resolution is in inches), and nothing is lost either way.
  std::vector<PageSpec> p = source_pages();
  p[0].extra = {shorts(296, {1}), rational(282, 1, 1), rational(283, 2, 1)};
  p[1].extra = {shorts(296, {2}), rational(282, 300, 1), rational(283, 300, 1)};
  p.resize(2);
  p[1].photometric = 2u;
  Load l;
  load(tiff_of(p), l);
  ASSERT_EQ(l.result, GIMG_OK);
  EXPECT_TRUE(l.diags.empty());
  uint32_t num = 0, den = 0;
  ASSERT_EQ(gimg_doc_pixel_aspect_ratio(l.doc, &num, &den), 1);
  EXPECT_EQ(num, 2u);
  EXPECT_EQ(den, 1u);
  EXPECT_EQ(item_says(gimg_doc_item(l.doc, 1)), "270=(none) dpi=300x300");
  EXPECT_EQ(gimg_item_pixel_aspect_ratio(gimg_doc_item(l.doc, 1), nullptr,
                nullptr),
      0);
  const Saved t = save(l.doc);
  ASSERT_EQ(t.result, GIMG_OK) << all(t);
  EXPECT_TRUE(t.warnings.empty()) << all(t);
  const tiff_walk::File f = tiff_walk::walk(t.file);
  ASSERT_EQ(f.pages.size(), 2u);
  EXPECT_EQ(f.pages[0].dir.value(296), 1u);
  EXPECT_EQ(f.pages[0].dir.value(282, 0), 1u);
  EXPECT_EQ(f.pages[0].dir.value(283, 0), 2u);
  EXPECT_EQ(f.pages[1].dir.value(296), 2u);
  EXPECT_EQ(f.pages[1].dir.value(282, 0), 300u);
  // The control: when the first page states a resolution too, it has no
  // room for its ratio, and that is reported.
  GIMG_Meta_Common * c = nullptr;
  ASSERT_EQ(gimg_doc_ensure_meta_common(l.doc, &c), GIMG_OK);
  ASSERT_EQ(GIMG_OK, gimg_meta_common_set_dpi(c, 72u, 72u));
  const Saved u = save(l.doc);
  ASSERT_EQ(u.result, GIMG_OK) << all(u);
  EXPECT_NE(warned(u, "Pixel aspect ratio dropped"), "") << all(u);
}

TEST(TiffPageMetadata, AnotherFormatSaysItCannotCarryThePages) {
  Load src;
  load(tiff_of(source_pages()), src);
  ASSERT_EQ(src.result, GIMG_OK);
  // PNG writes the pages as frames of RGBA, so the ink pages are replaced.
  for (size_t i : {1u, 3u}) {
    ASSERT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(src.doc, i),
        gimg_test::make_raster(GIMG_PIXEL_RGBA8, kW, kH, 0u)));
  }
  for (size_t i : {0u, 2u, 4u, 5u}) {
    GIMG_Raster * r = nullptr;
    ASSERT_EQ(gimg_item_decode(gimg_doc_item(src.doc, i), nullptr, &r), GIMG_OK);
    GIMG_Raster * rgba = nullptr;
    ASSERT_EQ(gimg_raster_create(kW, kH, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED,
                  nullptr, 0, &rgba),
        GIMG_OK);
    gimg_raster_destroy(r);
    std::memset(gimg_raster_pixels(rgba), 0x40 + (int)i,
        gimg_raster_stride_bytes(rgba) * kH);
    ASSERT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(src.doc, i), rgba));
  }
  const Saved t = save(src.doc, GIMG_META_PRESERVE_ALL, "png");
  ASSERT_EQ(t.result, GIMG_OK) << all(t);
  EXPECT_NE(warned(t, "Item metadata dropped: the PNG writer"), "") << all(t);
}

TEST(TiffPageMetadata, AFailedAllocationOnLoadRefusesTheFile) {
  // Every allocation the load makes, failed in turn: the load either refuses
  // with GIMG_ERR_OOM, leaving nothing allocated, or reads every page's
  // metadata. A document missing a page's metadata would say the page had
  // none.
  const Bytes file = tiff_of(source_pages());
  GIMG_Codec * codec = gimg_codec_by_name("tiff");
  ASSERT_NE(codec, nullptr);
  const GIMG_Allocator * saved = codec->allocator;
  auto run = [&](gimg_test::Failing & f, std::vector<std::string> & says) {
    codec->allocator = &f.a;
    GIMG_Stream * s = nullptr;
    EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
    GIMG_Doc * doc = nullptr;
    const GIMG_Result r = gimg_doc_load(s, nullptr, nullptr, &doc);
    says.clear();
    for (size_t i = 0; doc && i < gimg_doc_item_count(doc); i++) {
      says.push_back(item_says(gimg_doc_item(doc, i)));
    }
    gimg_doc_destroy(doc);
    gimg_stream_destroy(s);
    codec->allocator = saved;
    return r;
  };
  gimg_test::Failing probe;
  gimg_test::init(probe);
  std::vector<std::string> clean;
  ASSERT_EQ(run(probe, clean), GIMG_OK);
  ASSERT_EQ(clean, source_says());
  const long total = probe.attempts;
  ASSERT_GT(total, 20);
  long refused = 0;
  for (long n = 1; n <= total; n++) {
    gimg_test::Failing f;
    gimg_test::init(f);
    f.fail_at = n;
    std::vector<std::string> got;
    const GIMG_Result r = run(f, got);
    EXPECT_EQ(f.outstanding, 0) << "allocation " << n;
    if (r != GIMG_OK) {
      refused++;
      EXPECT_EQ(r, GIMG_ERR_OOM) << "allocation " << n;
      continue;
    }
    EXPECT_EQ(got, clean) << "allocation " << n << " of " << total;
  }
  EXPECT_GT(refused, 0);
}

// ---------------------------------------------------------------------------
// libtiff's reading of the source and of what was written
// ---------------------------------------------------------------------------

namespace {

std::string out_dir() {
  return (std::filesystem::path(GIMG_TEST_OUT_PNG).parent_path() /
      "tiff-page-metadata")
      .string();
}

/** libtiff's --tags lines for each file: name -> one tag map per page. */
using PageTags = std::vector<std::map<std::string, std::string>>;

std::map<std::string, PageTags> ask_libtiff(
    const std::vector<std::string> & names) {
  std::map<std::string, PageTags> out;
  const std::string root = oracle_gate::repo_root();
  if (root.empty()) {
    return out;
  }
  const std::string list = out_dir() + "/tags.list";
  {
    std::ofstream f(list, std::ios::binary);
    for (const std::string & n : names) {
      f << n << "\n";
    }
  }
  const std::string answers = out_dir() + "/tags.answers";
  oracle_gate::Call call;
  call.reference = "libtiff";
  call.scratch = {out_dir()};
  call.argv = {root + "/tests/tools/tiff-oracle/build/dump_tiff_pixels_libtiff",
      "--tags", out_dir() + "/written"};
  for (const std::string & n : names) {
    call.inputs.push_back(out_dir() + "/written/" + n);
  }
  call.stdin_path = list;
  call.stdout_path = answers;
  if (oracle_gate::run(call) != 0) {
    return out;
  }
  std::ifstream f(answers);
  std::string line;
  std::map<std::string, PageTags> pending;
  while (std::getline(f, line)) {
    std::vector<std::string> fields;
    std::stringstream ss(line);
    std::string field;
    while (std::getline(ss, field, '\t')) {
      fields.push_back(field);
    }
    if (fields.size() < 2u) {
      continue;
    }
    if (fields[1] == "status=ok") {
      out[fields[0]] = pending[fields[0]];
      continue;
    }
    if (fields[1].rfind("page=", 0) != 0) {
      continue;
    }
    std::map<std::string, std::string> tags;
    for (size_t i = 2; i < fields.size(); i++) {
      const size_t eq = fields[i].find('=');
      if (eq != std::string::npos) {
        tags[fields[i].substr(0, eq)] = fields[i].substr(eq + 1u);
      }
    }
    pending[fields[0]].push_back(tags);
  }
  return out;
}

std::string hex(const std::string & s) {
  static const char digits[] = "0123456789abcdef";
  std::string out;
  for (unsigned char c : s) {
    out.push_back(digits[c >> 4]);
    out.push_back(digits[c & 15u]);
  }
  return out;
}

/** What libtiff must say of a page, from what the library says describes the
 * item: each kept tag's bytes (an ASCII tag up to its NUL), InkSet 2 and
 * NumberOfInks beside names. The resolution is compared on its own. */
std::map<std::string, std::string> expected_tags(const GIMG_Item * item,
    bool ink_page, uint32_t inks) {
  std::map<std::string, std::string> want;
  const GIMG_Meta_Common * c = gimg_item_meta_common(item);
  const char * desc = gimg_meta_common_description(c);
  if (desc && desc[0]) {
    want["270"] = hex(desc);
  }
  const GIMG_Meta_Raw * r = gimg_item_meta_raw(item);
  for (uint32_t tag :
      {269u, 271u, 272u, 285u, 305u, 306u, 315u, 316u, 33432u}) {
    const std::string b = raw_block(r, tag);
    if (b != "(absent)") {
      want[std::to_string(tag)] = hex(std::string(b.c_str()));
    }
  }
  const std::string x = raw_block(r, 700u);
  if (x != "(absent)") {
    want["700"] = hex(x);
  }
  const std::string n = raw_block(r, 333u);
  if (n != "(absent)") {
    want["333"] = hex(n);
  }
  if (ink_page) {
    want["332"] = "2";
    want["334"] = std::to_string(inks);
  }
  return want;
}

/** libtiff's page minus the resolution, which is compared on its own. */
std::map<std::string, std::string> without_resolution(
    std::map<std::string, std::string> m) {
  m.erase("282");
  m.erase("283");
  m.erase("296");
  return m;
}

} // namespace

ORACLE_SENTINEL(TiffPageMetadata, libtiff)

TEST(TiffPageMetadata, LibtiffReadsEachPagesTagsWhereTheLibraryDoes) {
  if (!oracle_gate::reachable("libtiff")) {
    GTEST_SKIP() << "the sentinel above has already failed the run";
  }
  {
    std::error_code ec;
    std::filesystem::remove_all(out_dir(), ec);
    ASSERT_TRUE(std::filesystem::create_directories(out_dir() + "/written", ec))
        << out_dir();
  }
  const Bytes source = tiff_of(source_pages());
  Load src;
  load(source, src);
  ASSERT_EQ(src.result, GIMG_OK);
  const Saved t = save(src.doc);
  ASSERT_EQ(t.result, GIMG_OK) << all(t);
  GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
  o.tiff_big_endian = 1;
  o.tiff_bigtiff = GIMG_TIFF_BIG_FORCE;
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&s), GIMG_OK);
  ASSERT_EQ(gimg_doc_save(src.doc, s, "tiff", &o, nullptr), GIMG_OK);
  const void * buf = nullptr;
  size_t size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(s, &buf, &size));
  const Bytes big((const uint8_t *)buf, (const uint8_t *)buf + size);
  gimg_stream_destroy(s);
  const std::map<std::string, const Bytes *> files = {{"source.tif", &source},
      {"written.tif", &t.file}, {"written-bigtiff-be.tif", &big}};
  std::vector<std::string> names;
  for (const auto & kv : files) {
    std::ofstream(out_dir() + "/written/" + kv.first, std::ios::binary)
        .write((const char *)kv.second->data(),
            (std::streamsize)kv.second->size());
    names.push_back(kv.first);
  }
  const std::map<std::string, PageTags> got = ask_libtiff(names);
  const bool ink[] = {false, true, false, true, false, false};
  const uint32_t inks[] = {0u, 3u, 0u, 2u, 0u, 0u};
  for (const std::string & n : names) {
    SCOPED_TRACE(n);
    const auto it = got.find(n);
    ASSERT_NE(it, got.end()) << "libtiff would not read it";
    ASSERT_EQ(it->second.size(), 6u);
    for (size_t p = 0; p < 6; p++) {
      SCOPED_TRACE(p);
      EXPECT_EQ(without_resolution(it->second[p]),
          expected_tags(gimg_doc_item(src.doc, p), ink[p], inks[p]));
    }
    // The resolution: inches on the first and third pages, and on the second
    // the centimetres of the source or the inches written for them.
    for (size_t p : {0u, 2u, 4u}) {
      EXPECT_EQ(it->second[p].at("296"), "2");
      EXPECT_EQ(it->second[p].at("282"), "300.0000");
    }
    // The last page's own 2:1 pixel, under ResolutionUnit 1.
    EXPECT_EQ(it->second[5].at("296"), "1");
    EXPECT_EQ(it->second[5].at("282"), "1.0000");
    EXPECT_EQ(it->second[5].at("283"), "2.0000");
    if (n == "source.tif") {
      EXPECT_EQ(it->second[1].at("296"), "3");
      EXPECT_EQ(it->second[1].at("282"), "100.0000");
      EXPECT_EQ(it->second[1].at("283"), "50.0000");
    }
    else {
      EXPECT_EQ(it->second[1].at("296"), "2");
      EXPECT_EQ(it->second[1].at("282"), "254.0000");
      EXPECT_EQ(it->second[1].at("283"), "127.0000");
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
