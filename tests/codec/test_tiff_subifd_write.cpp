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
 * A pyramid level is written as a SubIFD of its page.
 *
 * The writer used to put a `GIMG_ITEM_LEVEL` item into the main chain with
 * NewSubfileType bit 0, which this library's reader takes as a level but a
 * reader that knows nothing of pyramids takes as one more page.  Now every
 * level hangs off its page's SubIFDs entry (330) and the chain holds pages
 * only.
 *
 * Two witnesses: the file's own structure, read by an independent walker
 * (tiff_walk.h), and the library's reader, which must give back the same page
 * count, level count, level order, roles and pixels - for classic and
 * BigTIFF, both byte orders, one page and several, and every compression the
 * writer has.
 */

#include <cstdint>
#include <cstring>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <string>
#include <vector>

#include "tiff_walk.h"

namespace {

using Bytes = std::vector<uint8_t>;

constexpr uint16_t TAG_NEW_SUBFILE_TYPE = 254;
constexpr uint16_t TAG_WIDTH = 256;
constexpr uint16_t TAG_SUB_IFDS = 330;

/** One item of a document to build: its size, role and subject. */
struct ItemSpec {
  uint32_t w, h;
  bool level;
  size_t subject;
};

/** Pixels that differ in every item, row and column, so that a level read
 *  back in the wrong place or order cannot match. */
uint16_t sample(size_t item, uint32_t x, uint32_t y, unsigned c) {
  return static_cast<uint16_t>(
      (item * 4099u + y * 257u + x * 31u + c * 77u) & 0xFFFFu);
}

/**
 * Make item @p i of @p doc a level whose subject is @p subject, which names
 * nothing in @p doc: the item itself, or an index past its end.
 * gimg_item_set_role() refuses both, so the item is copied from one that is
 * a level of @p subject in a document that has it - gimg_item_copy() keeps a
 * subject as it stands, which is one of the two ways such a subject arises
 * (shrinking the document is the other). Before the raster is attached:
 * the copy replaces it.
 */
void make_level_of_nothing(GIMG_Doc * doc, size_t i, size_t subject) {
  GIMG_Doc * from = nullptr;
  ASSERT_EQ(GIMG_OK, gimg_doc_create(&from));
  const size_t k = subject == 0u ? 1u : 0u;
  ASSERT_EQ(GIMG_OK,
      gimg_doc_set_item_count(from, (subject > k ? subject : k) + 1u));
  ASSERT_EQ(GIMG_OK,
      gimg_item_set_role(gimg_doc_item(from, k), GIMG_ITEM_LEVEL, subject));
  EXPECT_EQ(GIMG_OK, gimg_item_copy(gimg_doc_item(from, k), gimg_doc_item(doc, i)));
  EXPECT_EQ(GIMG_ITEM_LEVEL, gimg_item_role(gimg_doc_item(doc, i)));
  EXPECT_EQ(subject, gimg_item_role_subject(gimg_doc_item(doc, i)));
  gimg_doc_destroy(from);
}

GIMG_Doc * make_doc(const std::vector<ItemSpec> & items,
    const GIMG_Pixel_Format * fmt) {
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_create(&doc), GIMG_OK);
  EXPECT_EQ(gimg_doc_set_item_count(doc, items.size()), GIMG_OK);
  const bool wide = fmt->bits_per_channel[0] == 16u;
  for (size_t i = 0; i < items.size(); i++) {
    GIMG_Raster * r = nullptr;
    EXPECT_EQ(gimg_raster_create(items[i].w, items[i].h, fmt,
                  GIMG_RASTER_OWNED, nullptr, 0, &r),
        GIMG_OK);
    uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r));
    const size_t stride = gimg_raster_stride_bytes(r);
    for (uint32_t y = 0; y < items[i].h; y++) {
      for (uint32_t x = 0; x < items[i].w; x++) {
        for (unsigned c = 0; c < fmt->channel_count; c++) {
          const uint16_t v = sample(i, x, y, c);
          if (wide) {
            uint16_t * p = reinterpret_cast<uint16_t *>(px + y * stride);
            p[x * fmt->channel_count + c] = v;
          }
          else {
            px[y * stride + x * fmt->channel_count + c] =
                static_cast<uint8_t>(v);
          }
        }
      }
    }
    const bool nowhere = items[i].level &&
        (items[i].subject == i || items[i].subject >= items.size());
    if (nowhere) {
      make_level_of_nothing(doc, i, items[i].subject);
    }
    EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, i), r));
    if (items[i].level && !nowhere) {
      EXPECT_EQ(GIMG_OK, gimg_item_set_role(
          gimg_doc_item(doc, i), GIMG_ITEM_LEVEL, items[i].subject));
    }
  }
  return doc;
}

struct Mode {
  const char * name;
  uint8_t compression, predictor, big_endian, bigtiff;
};

const Mode modes[] = {
    {"stored", 0, 0, 0, 0},
    {"packbits", 1, 0, 0, 0},
    {"lzw", 2, 0, 0, 0},
    {"lzw-predictor", 2, 2, 0, 0},
    {"deflate", 3, 0, 0, 0},
    {"deflate-predictor", 3, 2, 0, 0},
    {"big-endian-lzw", 2, 2, 1, 0},
    {"bigtiff", 0, 0, 0, GIMG_TIFF_BIG_FORCE},
    {"bigtiff-deflate", 3, 2, 0, GIMG_TIFF_BIG_FORCE},
    {"bigtiff-big-endian-packbits", 1, 0, 1, GIMG_TIFF_BIG_FORCE},
};

Bytes save(const GIMG_Doc * doc, const Mode & m) {
  GIMG_Save_Options opts;
  gimg_save_options_default(&opts);
  opts.tiff_compression = m.compression;
  opts.tiff_predictor = m.predictor;
  opts.tiff_big_endian = m.big_endian;
  opts.tiff_bigtiff = m.bigtiff;
  // Small strips, so a page has several and its offsets go in the pool.
  opts.tiff_rows_per_strip = 2;
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  EXPECT_EQ(gimg_doc_save(doc, out, "tiff", &opts, nullptr), GIMG_OK);
  const void * p = nullptr;
  size_t n = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &p, &n));
  Bytes b(static_cast<const uint8_t *>(p), static_cast<const uint8_t *>(p) + n);
  gimg_stream_destroy(out);
  return b;
}

/** What the file should hold: the pages, and for each its levels' items. */
struct Expect {
  std::vector<size_t> pages;               ///< Source item of each page.
  std::vector<std::vector<size_t>> levels; ///< Source items of its levels.
};

/** The structure in the file, read without the library. */
void check_structure(const Bytes & file, const Mode & m,
    const std::vector<ItemSpec> & items, const Expect & want) {
  const tiff_walk::File t = tiff_walk::walk(file);
  ASSERT_TRUE(t.ok);
  EXPECT_EQ(t.bigtiff, m.bigtiff == GIMG_TIFF_BIG_FORCE);
  EXPECT_EQ(t.big_endian, m.big_endian != 0);
  ASSERT_EQ(t.pages.size(), want.pages.size())
      << "the main chain holds the pages and nothing else";
  for (size_t p = 0; p < t.pages.size(); p++) {
    const tiff_walk::Page & page = t.pages[p];
    EXPECT_EQ(page.dir.value(TAG_NEW_SUBFILE_TYPE) & 1u, 0u);
    EXPECT_EQ(page.dir.value(TAG_WIDTH), items[want.pages[p]].w);
    ASSERT_EQ(page.levels.size(), want.levels[p].size()) << "page " << p;
    if (want.levels[p].empty()) {
      EXPECT_FALSE(page.dir.has(TAG_SUB_IFDS));
      continue;
    }
    const tiff_walk::Entry & sub = page.dir.tags.at(TAG_SUB_IFDS);
    EXPECT_EQ(sub.type, t.bigtiff ? 18u : 13u);
    EXPECT_EQ(sub.count, want.levels[p].size());
    for (size_t k = 0; k < page.levels.size(); k++) {
      const tiff_walk::Directory & level = page.levels[k];
      EXPECT_EQ(level.value(TAG_NEW_SUBFILE_TYPE), 1u);
      EXPECT_EQ(level.value(TAG_WIDTH), items[want.levels[p][k]].w);
      EXPECT_EQ(level.next, 0u) << "a level does not continue the chain";
      for (const tiff_walk::Page & other : t.pages) {
        EXPECT_NE(other.dir.offset, level.offset);
      }
    }
  }
}

/** What the library reads back: every page then its levels, exact pixels. */
void check_reload(const Bytes & file, const GIMG_Doc * source,
    const Expect & want) {
  GIMG_Stream * in = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(file.data(), file.size(), &in), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(in, nullptr, nullptr, &doc), GIMG_OK);
  std::vector<size_t> order;      // Source item of each reloaded item.
  std::vector<size_t> subject_of; // Expected subject (reloaded index) or npos.
  for (size_t p = 0; p < want.pages.size(); p++) {
    const size_t page_index = order.size();
    order.push_back(want.pages[p]);
    subject_of.push_back(SIZE_MAX);
    for (size_t src : want.levels[p]) {
      order.push_back(src);
      subject_of.push_back(page_index);
    }
  }
  ASSERT_EQ(gimg_doc_item_count(doc), order.size());
  for (size_t i = 0; i < order.size(); i++) {
    SCOPED_TRACE("reloaded item " + std::to_string(i));
    const GIMG_Item * item = gimg_doc_item(doc, i);
    if (subject_of[i] == SIZE_MAX) {
      EXPECT_EQ(gimg_item_role(item), GIMG_ITEM_IMAGE);
    }
    else {
      EXPECT_EQ(gimg_item_role(item), GIMG_ITEM_LEVEL);
      EXPECT_EQ(gimg_item_role_subject(item), subject_of[i]);
    }
    GIMG_Raster * got = nullptr;
    ASSERT_EQ(gimg_item_decode(item, nullptr, &got), GIMG_OK);
    const GIMG_Raster * want_r =
        gimg_item_raster(gimg_doc_item(source, order[i]));
    ASSERT_EQ(gimg_raster_width(got), gimg_raster_width(want_r));
    ASSERT_EQ(gimg_raster_height(got), gimg_raster_height(want_r));
    const size_t row = gimg_raster_width(want_r) *
        gimg_raster_format(want_r)->channel_count *
        (gimg_raster_format(want_r)->bits_per_channel[0] / 8u);
    ASSERT_EQ(gimg_raster_format(got)->channel_count,
        gimg_raster_format(want_r)->channel_count);
    ASSERT_EQ(gimg_raster_format(got)->bits_per_channel[0],
        gimg_raster_format(want_r)->bits_per_channel[0]);
    const uint8_t * a = static_cast<const uint8_t *>(gimg_raster_pixels_const(got));
    const uint8_t * b =
        static_cast<const uint8_t *>(gimg_raster_pixels_const(want_r));
    for (uint32_t y = 0; y < gimg_raster_height(want_r); y++) {
      ASSERT_EQ(std::memcmp(a + y * gimg_raster_stride_bytes(got),
                    b + y * gimg_raster_stride_bytes(want_r), row),
          0)
          << "row " << y;
    }
    gimg_raster_destroy(got);
  }
  gimg_doc_destroy(doc);
  gimg_stream_destroy(in);
}

void round_trip(const std::vector<ItemSpec> & items, const Expect & want,
    const GIMG_Pixel_Format * fmt) {
  GIMG_Doc * doc = make_doc(items, fmt);
  for (const Mode & m : modes) {
    SCOPED_TRACE(m.name);
    const Bytes file = save(doc, m);
    check_structure(file, m, items, want);
    check_reload(file, doc, want);
  }
  gimg_doc_destroy(doc);
}

TEST(TiffSubIfdWrite, OnePageAndItsLevels) {
  const std::vector<ItemSpec> items = {
      {16, 12, false, 0}, {8, 6, true, 0}, {4, 3, true, 0}};
  round_trip(items, {{0}, {{1, 2}}}, &GIMG_PIXEL_RGBA8);
  round_trip(items, {{0}, {{1, 2}}}, &GIMG_PIXEL_GRAY16);
}

TEST(TiffSubIfdWrite, SeveralPagesEachWithItsOwnLevels) {
  const std::vector<ItemSpec> items = {{16, 12, false, 0}, {8, 6, true, 0},
      {4, 3, true, 0}, {10, 10, false, 0}, {11, 7, false, 0},
      {5, 5, true, 4}};
  const Expect want = {{0, 3, 4}, {{1, 2}, {}, {5}}};
  round_trip(items, want, &GIMG_PIXEL_RGBA8);
  round_trip(items, want, &GIMG_PIXEL_RGBA16);
}

TEST(TiffSubIfdWrite, ALevelHangsOffItsSubjectNotTheItemBeforeIt) {
  // Item 2 is a level of item 0, after an unrelated page. The main-chain
  // spelling could only make it a level of item 1; a SubIFD of page 0 says
  // what the document said, and a reload puts it after its page.
  const std::vector<ItemSpec> items = {
      {12, 12, false, 0}, {9, 9, false, 0}, {6, 6, true, 0}};
  round_trip(items, {{0, 1}, {{2}, {}}}, &GIMG_PIXEL_RGBA8);
}

TEST(TiffSubIfdWrite, ALevelOfALevelBelongsToTheSamePage) {
  const std::vector<ItemSpec> items = {{12, 12, false, 0}, {9, 9, false, 0},
      {6, 6, true, 1}, {3, 3, true, 2}};
  round_trip(items, {{0, 1}, {{}, {2, 3}}}, &GIMG_PIXEL_RGBA8);
}

TEST(TiffSubIfdWrite, ASubjectThatLeadsNowhereMeansThePageBefore) {
  // Out of range, itself, and a loop between two levels.
  const std::vector<ItemSpec> items = {{12, 12, false, 0}, {6, 6, true, 99},
      {9, 9, false, 0}, {5, 5, true, 3}, {4, 4, true, 4}, {3, 3, true, 6},
      {2, 2, true, 5}};
  round_trip(items, {{0, 2}, {{1}, {3, 4, 5, 6}}}, &GIMG_PIXEL_RGBA8);
}

TEST(TiffSubIfdWrite, ADocumentWithoutLevelsHasNoSubIfds) {
  const std::vector<ItemSpec> items = {{12, 12, false, 0}, {9, 9, false, 0}};
  round_trip(items, {{0, 1}, {{}, {}}}, &GIMG_PIXEL_RGBA8);
}

TEST(TiffSubIfdWrite, ManyLevelsPutTheirOffsetsInThePool) {
  // Two levels no longer fit in a classic entry, and two in a BigTIFF one
  // do not either; nine make sure the pool, not the entry, holds them.
  std::vector<ItemSpec> items = {{40, 40, false, 0}};
  std::vector<size_t> levels;
  for (uint32_t k = 1; k <= 9; k++) {
    items.push_back({40u - 4u * k, 40u - 4u * k, true, 0});
    levels.push_back(k);
  }
  round_trip(items, {{0}, {levels}}, &GIMG_PIXEL_GRAY8);
}

} // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
