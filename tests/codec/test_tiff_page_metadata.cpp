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
 * What the file says is read with tests/codec/tiff_walk.h, not with the
 * library's loader, which is the other half of every round trip.
 */

#include <cstdint>
#include <cstring>
#include <ghoti.io/color/color.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <string>
#include <vector>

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
  GIMG_Diagnostics d;
  std::memset(&d, 0, sizeof d);
  gimg_diagnostics_init(&d, nullptr);
  rep.diagnostics = &d;
  out.result = gimg_doc_save(doc, s, format, &o, &rep);
  const void * buf = nullptr;
  size_t size = 0;
  gimg_stream_output_buffer(s, &buf, &size);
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
    gimg_item_set_raster(gimg_doc_item(doc, i),
        gimg_test::make_raster(GIMG_PIXEL_RGBA8, 6, 4, 0u));
  }
  return doc;
}

const char kXmp0[] = "<x:xmpmeta>page zero</x:xmpmeta>";

/** The document's metadata, which is the first page's. */
void first_page_metadata(GIMG_Doc * doc) {
  GIMG_Meta_Common * c = nullptr;
  ASSERT_EQ(gimg_doc_ensure_meta_common(doc, &c), GIMG_OK);
  ASSERT_EQ(gimg_meta_common_set_description(c, "first page"), GIMG_OK);
  gimg_meta_common_set_dpi(c, 300u, 300u);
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
  gimg_meta_common_set_dpi(c, 72u, 144u);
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
  gimg_meta_common_set_dpi(c, 0u, 0u);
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
  gimg_item_set_raster(gimg_doc_item(doc, 1), ink_raster(3));
  gimg_item_set_raster(gimg_doc_item(doc, 2), ink_raster(2));
  gimg_item_set_raster(gimg_doc_item(doc, 3), ink_raster(3));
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
  gimg_meta_common_set_dpi(c, 72u, 72u);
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

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
