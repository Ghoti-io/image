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
 * Per-item metadata: an item shares the document's metadata, which is its
 * first item's, or has metadata of its own that replaces it for that item.
 *
 * Before items could have their own, a document held one set of metadata, and
 * a multi-page TIFF whose pages carried different tags lost every page's but
 * the first's on load. What is checked here is the model itself - sharing,
 * detaching, copying, freeing - and that a writer which writes only the
 * document's metadata says so when an item has its own.
 */

#include <cstdint>
#include <cstring>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/ops.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <string>
#include <vector>

#include "../failing_allocator.h"
#include "../save_cases.h"

namespace {

using Bytes = std::vector<uint8_t>;

std::string block(const GIMG_Meta_Raw * raw, const char * id, uint32_t tag) {
  size_t n = 0;
  if (!raw || gimg_meta_raw_get(raw, id, tag, nullptr, &n) != GIMG_OK) {
    return "(absent)";
  }
  std::string s(n, '\0');
  EXPECT_EQ(gimg_meta_raw_get(raw, id, tag, s.data(), &n), GIMG_OK);
  return s;
}

std::string description(const GIMG_Meta_Common * c) {
  const char * d = gimg_meta_common_description(c);
  return d ? d : "(none)";
}

/** A document of @p items RGBA8 rasters, 8 x 8, each a different pattern. */
GIMG_Doc * doc_of(size_t items, const GIMG_Allocator * a = nullptr) {
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_create_with_allocator(a, &doc), GIMG_OK);
  if (!doc) {
    return nullptr;
  }
  EXPECT_EQ(gimg_doc_set_item_count(doc, items), GIMG_OK);
  for (size_t i = 0; i < items; i++) {
    EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, i),
        gimg_test::make_raster(GIMG_PIXEL_RGBA8, 8, 8, 16u + (unsigned)i)));
  }
  return doc;
}

/** The document's own metadata: a description, a resolution, an orientation
 * and two raw blocks. */
void decorate(GIMG_Doc * doc) {
  GIMG_Meta_Common * c = nullptr;
  ASSERT_EQ(gimg_doc_ensure_meta_common(doc, &c), GIMG_OK);
  ASSERT_EQ(gimg_meta_common_set_description(c, "the document"), GIMG_OK);
  ASSERT_EQ(GIMG_OK, gimg_meta_common_set_dpi(c, 300u, 200u));
  ASSERT_EQ(GIMG_OK,
      gimg_meta_common_set_orientation(c, GIMG_ORIENTATION_NORMAL));
  GIMG_Meta_Raw * r = nullptr;
  ASSERT_EQ(gimg_doc_ensure_meta_raw(doc, &r), GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(r, "tiff", 315u, "Artist", 7u), GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(r, "x-test", 1u, "one", 3u), GIMG_OK);
}

} // namespace

TEST(ItemMeta, TheFirstItemsMetadataIsTheDocuments) {
  GIMG_Doc * doc = doc_of(2);
  ASSERT_NE(doc, nullptr);
  GIMG_Item * first = gimg_doc_item(doc, 0);
  EXPECT_EQ(gimg_item_meta_raw(first), nullptr);
  EXPECT_EQ(gimg_item_meta_common(first), nullptr);
  decorate(doc);
  EXPECT_EQ(gimg_item_meta_raw(first), gimg_doc_meta_raw(doc));
  EXPECT_EQ(gimg_item_meta_common(first), gimg_doc_meta_common(doc));
  EXPECT_EQ(gimg_item_has_own_meta(first), 0);
  // Asking the first item for metadata of its own hands back the document's.
  GIMG_Meta_Raw * r = nullptr;
  GIMG_Meta_Common * c = nullptr;
  ASSERT_EQ(gimg_item_ensure_own_meta(first, &r, &c), GIMG_OK);
  EXPECT_EQ(r, gimg_doc_meta_raw(doc));
  EXPECT_EQ(c, gimg_doc_meta_common(doc));
  EXPECT_EQ(gimg_item_has_own_meta(first), 0);
  ASSERT_EQ(GIMG_OK, gimg_item_share_doc_meta(first)); // A no-op for the first item.
  EXPECT_EQ(gimg_doc_meta_raw(doc), r);
  // And it makes the document's containers when there are none.
  GIMG_Doc * bare = doc_of(1);
  ASSERT_NE(bare, nullptr);
  ASSERT_EQ(gimg_item_ensure_own_meta(gimg_doc_item(bare, 0), &r, nullptr),
      GIMG_OK);
  EXPECT_NE(r, nullptr);
  EXPECT_EQ(r, gimg_doc_meta_raw(bare));
  EXPECT_NE(gimg_doc_meta_common(bare), nullptr);
  gimg_doc_destroy(bare);
  gimg_doc_destroy(doc);
}

TEST(ItemMeta, ALaterItemSharesUntilItIsGivenItsOwn) {
  GIMG_Doc * doc = doc_of(3);
  ASSERT_NE(doc, nullptr);
  decorate(doc);
  GIMG_Item * second = gimg_doc_item(doc, 1);
  EXPECT_EQ(gimg_item_has_own_meta(second), 0);
  EXPECT_EQ(gimg_item_meta_raw(second), gimg_doc_meta_raw(doc));
  EXPECT_EQ(gimg_item_meta_common(second), gimg_doc_meta_common(doc));

  GIMG_Meta_Raw * r = nullptr;
  GIMG_Meta_Common * c = nullptr;
  ASSERT_EQ(gimg_item_ensure_own_meta(second, &r, &c), GIMG_OK);
  EXPECT_EQ(gimg_item_has_own_meta(second), 1);
  ASSERT_NE(r, nullptr);
  ASSERT_NE(c, nullptr);
  EXPECT_NE(r, gimg_doc_meta_raw(doc));
  EXPECT_NE(c, gimg_doc_meta_common(doc));
  EXPECT_EQ(gimg_item_meta_raw(second), r);
  EXPECT_EQ(gimg_item_meta_common(second), c);
  // A copy of what it shared: nothing it carries changed.
  EXPECT_EQ(description(c), "the document");
  uint32_t x = 0, y = 0;
  ASSERT_EQ(GIMG_OK, gimg_meta_common_dpi(c, &x, &y));
  EXPECT_EQ(x, 300u);
  EXPECT_EQ(y, 200u);
  EXPECT_EQ(gimg_meta_common_orientation(c), GIMG_ORIENTATION_NORMAL);
  EXPECT_EQ(block(r, "tiff", 315u), std::string("Artist", 7u));
  EXPECT_EQ(block(r, "x-test", 1u), "one");

  // A change is the item's alone.
  ASSERT_EQ(gimg_meta_common_set_description(c, "the second"), GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_remove(r, "tiff", 315u), GIMG_OK);
  EXPECT_EQ(description(gimg_doc_meta_common(doc)), "the document");
  EXPECT_EQ(block(gimg_doc_meta_raw(doc), "tiff", 315u),
      std::string("Artist", 7u));
  EXPECT_EQ(block(gimg_item_meta_raw(second), "tiff", 315u), "(absent)");
  // The third item still shares the document's.
  EXPECT_EQ(description(gimg_item_meta_common(gimg_doc_item(doc, 2))),
      "the document");
  // Asked again, it keeps what it has.
  GIMG_Meta_Raw * again = nullptr;
  ASSERT_EQ(gimg_item_ensure_own_meta(second, &again, nullptr), GIMG_OK);
  EXPECT_EQ(again, r);

  // Back to sharing.
  ASSERT_EQ(GIMG_OK, gimg_item_share_doc_meta(second));
  EXPECT_EQ(gimg_item_has_own_meta(second), 0);
  EXPECT_EQ(description(gimg_item_meta_common(second)), "the document");

  // An item of a document with no metadata is given empty containers.
  GIMG_Doc * bare = doc_of(2);
  ASSERT_NE(bare, nullptr);
  ASSERT_EQ(
      gimg_item_ensure_own_meta(gimg_doc_item(bare, 1), &r, &c), GIMG_OK);
  ASSERT_NE(r, nullptr);
  ASSERT_NE(c, nullptr);
  EXPECT_EQ(gimg_meta_common_description(c), nullptr);
  EXPECT_EQ(gimg_doc_meta_raw(bare), nullptr) << "the document gained one";
  gimg_doc_destroy(bare);
  gimg_doc_destroy(doc);
}

TEST(ItemMeta, NullAndOrphanArgumentsAreAnswered) {
  EXPECT_EQ(gimg_item_meta_raw(nullptr), nullptr);
  EXPECT_EQ(gimg_item_meta_common(nullptr), nullptr);
  EXPECT_EQ(gimg_item_has_own_meta(nullptr), 0);
  GIMG_Meta_Raw * r = reinterpret_cast<GIMG_Meta_Raw *>(1);
  GIMG_Meta_Common * c = reinterpret_cast<GIMG_Meta_Common *>(1);
  EXPECT_EQ(gimg_item_ensure_own_meta(nullptr, &r, &c), GIMG_ERR_INVALID);
  EXPECT_EQ(r, nullptr);
  EXPECT_EQ(c, nullptr);
  EXPECT_EQ(GIMG_ERR_INVALID, gimg_item_share_doc_meta(nullptr));
}

TEST(ItemMeta, RemoveTakesEveryBlockOfTheId) {
  GIMG_Meta_Raw * raw = nullptr;
  ASSERT_EQ(gimg_meta_raw_create(&raw), GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(raw, "tiff", 305u, "first", 5u), GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(raw, "tiff", 306u, "kept", 4u), GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(raw, "tiff", 305u, "second", 6u), GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(raw, "png", 305u, "other id", 8u), GIMG_OK);
  EXPECT_EQ(block(raw, "tiff", 305u), "first");
  EXPECT_EQ(gimg_meta_raw_remove(raw, "tiff", 305u), GIMG_OK);
  // Both went: removing the first would have brought the second into view.
  EXPECT_EQ(block(raw, "tiff", 305u), "(absent)");
  EXPECT_EQ(block(raw, "tiff", 306u), "kept");
  EXPECT_EQ(block(raw, "png", 305u), "other id");
  EXPECT_EQ(gimg_meta_raw_remove(raw, "tiff", 305u), GIMG_ERR_UNSUPPORTED);
  EXPECT_EQ(gimg_meta_raw_remove(nullptr, "tiff", 305u), GIMG_ERR_INVALID);
  EXPECT_EQ(gimg_meta_raw_remove(raw, nullptr, 305u), GIMG_ERR_INVALID);
  // Replacing a block is a removal and an attach.
  ASSERT_EQ(gimg_meta_raw_attach(raw, "tiff", 306u, "new", 3u), GIMG_OK);
  EXPECT_EQ(block(raw, "tiff", 306u), "kept");
  ASSERT_EQ(gimg_meta_raw_remove(raw, "tiff", 306u), GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(raw, "tiff", 306u, "new", 3u), GIMG_OK);
  EXPECT_EQ(block(raw, "tiff", 306u), "new");
  gimg_meta_raw_destroy(raw);
}

TEST(ItemMeta, CommonCopyCopiesEveryField) {
  GIMG_Meta_Common * out = reinterpret_cast<GIMG_Meta_Common *>(1);
  EXPECT_EQ(gimg_meta_common_copy(nullptr, &out), GIMG_OK);
  EXPECT_EQ(out, nullptr);
  EXPECT_EQ(gimg_meta_common_copy(nullptr, nullptr), GIMG_ERR_INVALID);
  GIMG_Meta_Common * src = nullptr;
  ASSERT_EQ(gimg_meta_common_create(&src), GIMG_OK);
  ASSERT_EQ(GIMG_OK,
      gimg_meta_common_set_orientation(src, GIMG_ORIENTATION_ROTATE_90_CW));
  ASSERT_EQ(GIMG_OK, gimg_meta_common_set_dpi(src, 72u, 96u));
  ASSERT_EQ(gimg_meta_common_set_description(src, "words"), GIMG_OK);
  ASSERT_EQ(gimg_meta_common_copy(src, &out), GIMG_OK);
  ASSERT_NE(out, nullptr);
  EXPECT_EQ(gimg_meta_common_orientation(out), GIMG_ORIENTATION_ROTATE_90_CW);
  uint32_t x = 0, y = 0;
  ASSERT_EQ(GIMG_OK, gimg_meta_common_dpi(out, &x, &y));
  EXPECT_EQ(x, 72u);
  EXPECT_EQ(y, 96u);
  EXPECT_EQ(description(out), "words");
  EXPECT_NE(gimg_meta_common_description(out),
      gimg_meta_common_description(src));
  gimg_meta_common_destroy(out);
  gimg_meta_common_destroy(src);
}

TEST(ItemMeta, ADocumentCopyCarriesEachItemsOwnMetadata) {
  GIMG_Doc * doc = doc_of(3);
  ASSERT_NE(doc, nullptr);
  decorate(doc);
  GIMG_Meta_Common * c = nullptr;
  ASSERT_EQ(gimg_item_ensure_own_meta(gimg_doc_item(doc, 1), nullptr, &c),
      GIMG_OK);
  ASSERT_EQ(gimg_meta_common_set_description(c, "the second"), GIMG_OK);
  GIMG_Doc * copy = nullptr;
  ASSERT_EQ(gimg_doc_copy(doc, &copy), GIMG_OK);
  EXPECT_EQ(description(gimg_doc_meta_common(copy)), "the document");
  GIMG_Item * c1 = gimg_doc_item(copy, 1);
  EXPECT_EQ(gimg_item_has_own_meta(c1), 1);
  EXPECT_EQ(description(gimg_item_meta_common(c1)), "the second");
  EXPECT_NE(gimg_item_meta_common(c1), c) << "the copy shares the source's";
  EXPECT_EQ(block(gimg_item_meta_raw(c1), "x-test", 1u), "one");
  GIMG_Item * c2 = gimg_doc_item(copy, 2);
  EXPECT_EQ(gimg_item_has_own_meta(c2), 0);
  EXPECT_EQ(gimg_item_meta_common(c2), gimg_doc_meta_common(copy));
  gimg_doc_destroy(copy);

  // An item copy carries the relationship: own metadata is copied, shared
  // metadata stays shared, and a first item keeps its document's.
  GIMG_Doc * other = doc_of(3);
  ASSERT_NE(other, nullptr);
  ASSERT_EQ(gimg_item_ensure_own_meta(gimg_doc_item(other, 2), nullptr, &c),
      GIMG_OK);
  ASSERT_EQ(gimg_meta_common_set_description(c, "to be replaced"), GIMG_OK);
  ASSERT_EQ(gimg_item_copy(gimg_doc_item(doc, 1), gimg_doc_item(other, 1)),
      GIMG_OK);
  EXPECT_EQ(description(gimg_item_meta_common(gimg_doc_item(other, 1))),
      "the second");
  ASSERT_EQ(gimg_item_copy(gimg_doc_item(doc, 2), gimg_doc_item(other, 2)),
      GIMG_OK);
  EXPECT_EQ(gimg_item_has_own_meta(gimg_doc_item(other, 2)), 0)
      << "a source that shares leaves the destination sharing";
  ASSERT_EQ(gimg_item_copy(gimg_doc_item(doc, 1), gimg_doc_item(other, 0)),
      GIMG_OK);
  EXPECT_EQ(gimg_doc_meta_common(other), nullptr)
      << "an item copy replaced a document's metadata";
  // An item copied onto itself keeps what it had.
  ASSERT_EQ(gimg_item_copy(gimg_doc_item(other, 1), gimg_doc_item(other, 1)),
      GIMG_OK);
  EXPECT_EQ(description(gimg_item_meta_common(gimg_doc_item(other, 1))),
      "the second");
  gimg_doc_destroy(other);
  gimg_doc_destroy(doc);
}

TEST(ItemMeta, ShrinkingADocumentFreesTheItemsItDrops) {
  gimg_test::Failing f;
  gimg_test::init(f);
  GIMG_Doc * doc = doc_of(4, &f.a);
  ASSERT_NE(doc, nullptr);
  for (size_t i = 1; i < 4; i++) {
    GIMG_Meta_Raw * r = nullptr;
    ASSERT_EQ(gimg_item_ensure_own_meta(gimg_doc_item(doc, i), &r, nullptr),
        GIMG_OK);
    ASSERT_EQ(gimg_meta_raw_attach(r, "tiff", 305u, "s", 1u), GIMG_OK);
  }
  ASSERT_EQ(gimg_doc_set_item_count(doc, 2), GIMG_OK);
  EXPECT_EQ(gimg_item_has_own_meta(gimg_doc_item(doc, 1)), 1);
  ASSERT_EQ(gimg_doc_set_item_count(doc, 5), GIMG_OK);
  EXPECT_EQ(gimg_item_has_own_meta(gimg_doc_item(doc, 1)), 1);
  EXPECT_EQ(gimg_item_has_own_meta(gimg_doc_item(doc, 2)), 0)
      << "a new item shares";
  gimg_doc_destroy(doc);
  EXPECT_EQ(f.outstanding, 0) << "blocks left allocated";
}

TEST(ItemMeta, AFailedAllocationLeavesTheItemAsItWas) {
  gimg_test::Failing probe;
  gimg_test::init(probe);
  GIMG_Doc * doc = doc_of(2, &probe.a);
  ASSERT_NE(doc, nullptr);
  decorate(doc);
  const long before = probe.attempts;
  ASSERT_EQ(gimg_item_ensure_own_meta(gimg_doc_item(doc, 1), nullptr, nullptr),
      GIMG_OK);
  const long needed = probe.attempts - before;
  ASSERT_GT(needed, 3);
  gimg_doc_destroy(doc);
  for (long n = 1; n <= needed; n++) {
    gimg_test::Failing f;
    gimg_test::init(f);
    GIMG_Doc * d = doc_of(2, &f.a);
    ASSERT_NE(d, nullptr);
    decorate(d);
    f.fail_at = f.attempts + n;
    GIMG_Meta_Raw * r = reinterpret_cast<GIMG_Meta_Raw *>(1);
    EXPECT_EQ(gimg_item_ensure_own_meta(gimg_doc_item(d, 1), &r, nullptr),
        GIMG_ERR_OOM)
        << "allocation " << n;
    EXPECT_EQ(r, nullptr);
    EXPECT_EQ(gimg_item_has_own_meta(gimg_doc_item(d, 1)), 0)
        << "allocation " << n;
    gimg_doc_destroy(d);
    EXPECT_EQ(f.outstanding, 0) << "allocation " << n;
  }
}

namespace {

struct Saved {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  Bytes file;
  std::vector<std::string> warnings;
};

Saved save(const GIMG_Doc * doc, const char * format,
    GIMG_Meta_Policy policy = GIMG_META_PRESERVE_ALL) {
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

bool reports_item_metadata(const Saved & s) {
  for (const std::string & w : s.warnings) {
    if (w.rfind("Item metadata dropped:", 0) == 0) {
      return true;
    }
  }
  return false;
}

std::string all(const Saved & s) {
  std::string out;
  for (const std::string & w : s.warnings) {
    out += (out.empty() ? "" : " | ") + w;
  }
  return out.empty() ? "(none)" : out;
}

} // namespace

TEST(ItemMeta, AWriterOfTheDocumentsMetadataOnlySaysWhenAnItemHasItsOwn) {
  // GIF, PNG and WebP write every item, as frames; JPEG, BMP and ICO write
  // the first (and ICO every image). None has a place for a second item's
  // metadata of its own.
  const char * const writers[] = {"png", "jpeg", "webp", "gif", "bmp", "ico"};
  for (const char * w : writers) {
    SCOPED_TRACE(w);
    GIMG_Doc * doc = doc_of(2);
    ASSERT_NE(doc, nullptr);
    if (std::strcmp(w, "gif") == 0) {
      // GIF writes RGBA8 of few colours and no partial alpha.
      for (size_t i = 0; i < 2; i++) {
        ASSERT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, i),
            gimg_test::make_raster(GIMG_PIXEL_RGBA8, 8, 8, 6u)));
      }
    }
    // No own metadata: nothing to say.
    Saved t = save(doc, w);
    ASSERT_EQ(t.result, GIMG_OK) << all(t);
    EXPECT_FALSE(reports_item_metadata(t)) << all(t);
    // An own container holding nothing: nothing to lose either.
    ASSERT_EQ(gimg_item_ensure_own_meta(gimg_doc_item(doc, 1), nullptr,
                  nullptr),
        GIMG_OK);
    t = save(doc, w);
    ASSERT_EQ(t.result, GIMG_OK) << all(t);
    EXPECT_FALSE(reports_item_metadata(t)) << all(t);
    // A description of its own: reported, unless the policy drops it.
    GIMG_Meta_Common * c = gimg_item_meta_common(gimg_doc_item(doc, 1));
    ASSERT_EQ(gimg_meta_common_set_description(c, "the second"), GIMG_OK);
    t = save(doc, w);
    ASSERT_EQ(t.result, GIMG_OK) << all(t);
    EXPECT_TRUE(reports_item_metadata(t)) << all(t);
    for (GIMG_Meta_Policy p : {GIMG_META_DROP_ALL, GIMG_META_KEEP_RAW_ONLY}) {
      t = save(doc, w, p);
      ASSERT_EQ(t.result, GIMG_OK) << all(t);
      EXPECT_FALSE(reports_item_metadata(t)) << (int)p << ": " << all(t);
    }
    t = save(doc, w, GIMG_META_KEEP_COMMON_ONLY);
    EXPECT_TRUE(reports_item_metadata(t)) << all(t);
    // A raw block of its own: kept by KEEP_RAW_ONLY, removed by
    // KEEP_COMMON_ONLY.
    ASSERT_EQ(gimg_meta_common_set_description(c, nullptr), GIMG_OK);
    GIMG_Meta_Raw * r = gimg_item_meta_raw(gimg_doc_item(doc, 1));
    ASSERT_EQ(gimg_meta_raw_attach(r, "x-test", 7u, "b", 1u), GIMG_OK);
    t = save(doc, w, GIMG_META_KEEP_RAW_ONLY);
    EXPECT_TRUE(reports_item_metadata(t)) << all(t);
    t = save(doc, w, GIMG_META_KEEP_COMMON_ONLY);
    EXPECT_FALSE(reports_item_metadata(t)) << all(t);
    gimg_doc_destroy(doc);
  }
}

TEST(ItemMeta, TheTiffWriterDoesNotReportWhatItWrites) {
  // The control beside the test above: the one writer that writes each
  // item's own metadata does not call it dropped.
  GIMG_Doc * doc = doc_of(2);
  ASSERT_NE(doc, nullptr);
  GIMG_Meta_Common * c = nullptr;
  ASSERT_EQ(gimg_item_ensure_own_meta(gimg_doc_item(doc, 1), nullptr, &c),
      GIMG_OK);
  ASSERT_EQ(gimg_meta_common_set_description(c, "the second"), GIMG_OK);
  const Saved t = save(doc, "tiff");
  ASSERT_EQ(t.result, GIMG_OK) << all(t);
  EXPECT_TRUE(t.warnings.empty()) << all(t);
  gimg_doc_destroy(doc);
}

TEST(ItemMeta, ADecodedItemIsTurnedByItsOwnOrientation) {
  // gimg_item_decode turns what it decodes by the orientation that describes
  // the item, which is the item's own when it has some.
  GIMG_Doc * src = doc_of(2);
  ASSERT_NE(src, nullptr);
  const Saved t = save(src, "tiff");
  ASSERT_EQ(t.result, GIMG_OK);
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(t.file.data(), t.file.size(), &s),
      GIMG_OK);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(s, nullptr, nullptr, &doc), GIMG_OK);
  ASSERT_EQ(gimg_doc_item_count(doc), 2u);
  GIMG_Meta_Common * c = nullptr;
  ASSERT_EQ(gimg_item_ensure_own_meta(gimg_doc_item(doc, 1), nullptr, &c),
      GIMG_OK);
  ASSERT_EQ(GIMG_OK,
      gimg_meta_common_set_orientation(c, GIMG_ORIENTATION_ROTATE_180));
  GIMG_Raster * first = nullptr;
  GIMG_Raster * second = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &first), GIMG_OK);
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(doc, 1), nullptr, &second),
      GIMG_OK);
  // The first is as written; the second is turned half a turn.
  GIMG_Raster * want = nullptr;
  ASSERT_EQ(gimg_raster_copy(gimg_item_raster(gimg_doc_item(src, 1)), &want),
      GIMG_OK);
  ASSERT_EQ(gimg_ops_apply_orientation(want, GIMG_ORIENTATION_ROTATE_180),
      GIMG_OK);
  const GIMG_Raster * w0 = gimg_item_raster(gimg_doc_item(src, 0));
  auto same = [](const GIMG_Raster * a, const GIMG_Raster * b) {
    if (gimg_raster_width(a) != gimg_raster_width(b) ||
        gimg_raster_height(a) != gimg_raster_height(b)) {
      return false;
    }
    for (uint32_t y = 0; y < gimg_raster_height(a); y++) {
      const unsigned char * ra = (const unsigned char *)gimg_raster_pixels_const(a) +
          (size_t)y * gimg_raster_stride_bytes(a);
      const unsigned char * rb = (const unsigned char *)gimg_raster_pixels_const(b) +
          (size_t)y * gimg_raster_stride_bytes(b);
      if (std::memcmp(ra, rb, (size_t)gimg_raster_width(a) * 4u) != 0) {
        return false;
      }
    }
    return true;
  };
  EXPECT_TRUE(same(first, w0));
  EXPECT_TRUE(same(second, want)) << "the item's own orientation was not used";
  gimg_raster_destroy(want);
  gimg_raster_destroy(second);
  gimg_raster_destroy(first);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
  gimg_doc_destroy(src);
}

// ---------------------------------------------------------------------------
// Per-item pixel aspect ratio: the same model as the metadata above. The
// document's ratio is its first item's; a later item shares it or states its
// own, a ratio or "none".
// ---------------------------------------------------------------------------

namespace {

/** What the item says: "none", or "N/D", and whether it is its own. */
std::string ratio_of(const GIMG_Item * item) {
  uint32_t n = 0, d = 0;
  std::string out = gimg_item_pixel_aspect_ratio(item, &n, &d)
      ? std::to_string(n) + "/" + std::to_string(d)
      : "none";
  return out + (gimg_item_has_own_pixel_aspect_ratio(item) ? " own" : "");
}

bool reports_ratio(const Saved & s, const char * start) {
  for (const std::string & w : s.warnings) {
    if (w.rfind(start, 0) == 0) {
      return true;
    }
  }
  return false;
}

} // namespace

TEST(ItemAspect, ALaterItemSharesTheDocumentsRatioUntilItStatesItsOwn) {
  GIMG_Doc * doc = doc_of(3);
  ASSERT_NE(doc, nullptr);
  GIMG_Item * first = gimg_doc_item(doc, 0);
  GIMG_Item * second = gimg_doc_item(doc, 1);
  GIMG_Item * third = gimg_doc_item(doc, 2);
  EXPECT_EQ(ratio_of(second), "none");
  ASSERT_EQ(gimg_doc_set_pixel_aspect_ratio(doc, 2, 1), GIMG_OK);
  EXPECT_EQ(ratio_of(first), "2/1");
  EXPECT_EQ(ratio_of(second), "2/1") << "a later item shares the document's";
  // The first item's ratio is the document's, whichever call sets it.
  ASSERT_EQ(gimg_item_set_pixel_aspect_ratio(first, 4, 3), GIMG_OK);
  uint32_t n = 0, d = 0;
  ASSERT_EQ(gimg_doc_pixel_aspect_ratio(doc, &n, &d), 1);
  EXPECT_EQ(n * 10u + d, 43u);
  EXPECT_EQ(ratio_of(first), "4/3");
  EXPECT_EQ(ratio_of(third), "4/3");
  // An own ratio, and an own "none", which is not the document's 4/3.
  ASSERT_EQ(gimg_item_set_pixel_aspect_ratio(second, 1, 2), GIMG_OK);
  ASSERT_EQ(gimg_item_clear_pixel_aspect_ratio(third), GIMG_OK);
  EXPECT_EQ(ratio_of(second), "1/2 own");
  EXPECT_EQ(ratio_of(third), "none own");
  EXPECT_EQ(ratio_of(first), "4/3") << "an item's own touched the document's";
  // A refused set leaves what the item stated.
  EXPECT_EQ(gimg_item_set_pixel_aspect_ratio(second, 0, 2), GIMG_ERR_INVALID);
  EXPECT_EQ(gimg_item_set_pixel_aspect_ratio(second, 3, 0), GIMG_ERR_INVALID);
  EXPECT_EQ(ratio_of(second), "1/2 own");
  // Sharing again follows the document.
  ASSERT_EQ(gimg_item_share_doc_pixel_aspect_ratio(third), GIMG_OK);
  EXPECT_EQ(ratio_of(third), "4/3");
  ASSERT_EQ(gimg_item_clear_pixel_aspect_ratio(first), GIMG_OK);
  EXPECT_EQ(gimg_doc_pixel_aspect_ratio(doc, nullptr, nullptr), 0);
  EXPECT_EQ(ratio_of(third), "none");
  EXPECT_EQ(ratio_of(second), "1/2 own");
  // The first item never has its own, and sharing it is nothing to do.
  ASSERT_EQ(gimg_item_share_doc_pixel_aspect_ratio(first), GIMG_OK);
  EXPECT_EQ(gimg_item_has_own_pixel_aspect_ratio(first), 0);
  // Growing the document keeps each item's statement; a new item shares.
  ASSERT_EQ(gimg_doc_set_item_count(doc, 5), GIMG_OK);
  EXPECT_EQ(ratio_of(gimg_doc_item(doc, 1)), "1/2 own");
  EXPECT_EQ(ratio_of(gimg_doc_item(doc, 4)), "none");
  gimg_doc_destroy(doc);
}

TEST(ItemAspect, NullArgumentsAreAnswered) {
  uint32_t n = 7, d = 7;
  EXPECT_EQ(gimg_item_pixel_aspect_ratio(nullptr, &n, &d), 0);
  EXPECT_EQ(n + d, 14u) << "the outputs were written for a NULL item";
  EXPECT_EQ(gimg_item_has_own_pixel_aspect_ratio(nullptr), 0);
  EXPECT_EQ(gimg_item_set_pixel_aspect_ratio(nullptr, 1, 2), GIMG_ERR_INVALID);
  EXPECT_EQ(gimg_item_clear_pixel_aspect_ratio(nullptr), GIMG_ERR_INVALID);
  EXPECT_EQ(gimg_item_share_doc_pixel_aspect_ratio(nullptr), GIMG_ERR_INVALID);
  // An item stating "none" leaves the outputs alone too.
  GIMG_Doc * doc = doc_of(2);
  ASSERT_NE(doc, nullptr);
  ASSERT_EQ(gimg_doc_set_pixel_aspect_ratio(doc, 2, 1), GIMG_OK);
  ASSERT_EQ(gimg_item_clear_pixel_aspect_ratio(gimg_doc_item(doc, 1)),
      GIMG_OK);
  EXPECT_EQ(gimg_item_pixel_aspect_ratio(gimg_doc_item(doc, 1), &n, &d), 0);
  EXPECT_EQ(n + d, 14u);
  gimg_doc_destroy(doc);
}

TEST(ItemAspect, CopiesCarryEachItemsOwnRatio) {
  GIMG_Doc * doc = doc_of(3);
  ASSERT_NE(doc, nullptr);
  ASSERT_EQ(gimg_doc_set_pixel_aspect_ratio(doc, 2, 1), GIMG_OK);
  ASSERT_EQ(gimg_item_set_pixel_aspect_ratio(gimg_doc_item(doc, 1), 1, 3),
      GIMG_OK);
  GIMG_Doc * copy = nullptr;
  ASSERT_EQ(gimg_doc_copy(doc, &copy), GIMG_OK);
  EXPECT_EQ(ratio_of(gimg_doc_item(copy, 0)), "2/1");
  EXPECT_EQ(ratio_of(gimg_doc_item(copy, 1)), "1/3 own");
  EXPECT_EQ(ratio_of(gimg_doc_item(copy, 2)), "2/1");
  gimg_doc_destroy(copy);

  // An item copy carries the relationship: an own ratio is copied, a shared
  // one stays shared (with the destination's document), and a first item
  // keeps its document's.
  GIMG_Doc * other = doc_of(3);
  ASSERT_NE(other, nullptr);
  ASSERT_EQ(gimg_doc_set_pixel_aspect_ratio(other, 5, 4), GIMG_OK);
  ASSERT_EQ(gimg_item_clear_pixel_aspect_ratio(gimg_doc_item(other, 2)),
      GIMG_OK);
  ASSERT_EQ(gimg_item_copy(gimg_doc_item(doc, 1), gimg_doc_item(other, 1)),
      GIMG_OK);
  EXPECT_EQ(ratio_of(gimg_doc_item(other, 1)), "1/3 own");
  ASSERT_EQ(gimg_item_copy(gimg_doc_item(doc, 2), gimg_doc_item(other, 2)),
      GIMG_OK);
  EXPECT_EQ(ratio_of(gimg_doc_item(other, 2)), "5/4")
      << "a source that shares leaves the destination sharing";
  ASSERT_EQ(gimg_item_copy(gimg_doc_item(doc, 0), gimg_doc_item(other, 2)),
      GIMG_OK);
  EXPECT_EQ(ratio_of(gimg_doc_item(other, 2)), "5/4")
      << "a first item, whose ratio is its document's, shares";
  ASSERT_EQ(gimg_item_copy(gimg_doc_item(doc, 1), gimg_doc_item(other, 0)),
      GIMG_OK);
  EXPECT_EQ(ratio_of(gimg_doc_item(other, 0)), "5/4")
      << "an item copy replaced a document's ratio";
  gimg_doc_destroy(other);
  gimg_doc_destroy(doc);
}

TEST(ItemAspect, AWriterOfOneRatioSaysWhenAnItemStatesAnother) {
  // GIF, PNG and JPEG state one ratio for the file, the document's. GIF and
  // PNG write every item as a frame, and JPEG its second as the thumbnail.
  for (const char * w : {"png", "gif", "jpeg"}) {
    SCOPED_TRACE(w);
    GIMG_Doc * doc = doc_of(2);
    ASSERT_NE(doc, nullptr);
    if (std::strcmp(w, "gif") == 0) {
      for (size_t i = 0; i < 2; i++) {
        ASSERT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, i),
            gimg_test::make_raster(GIMG_PIXEL_RGBA8, 8, 8, 6u)));
      }
    }
    ASSERT_EQ(gimg_doc_set_pixel_aspect_ratio(doc, 2, 1), GIMG_OK);
    const char * lost = "Pixel aspect ratio dropped: the ";
    // The control: sharing, or an own ratio equal to the document's.
    Saved t = save(doc, w);
    ASSERT_EQ(t.result, GIMG_OK) << all(t);
    EXPECT_FALSE(reports_ratio(t, lost)) << all(t);
    ASSERT_EQ(gimg_item_set_pixel_aspect_ratio(gimg_doc_item(doc, 1), 4, 2),
        GIMG_OK);
    t = save(doc, w);
    EXPECT_FALSE(reports_ratio(t, lost)) << all(t);
    // Another ratio, and "none" beside a document's 2:1, are lost.
    ASSERT_EQ(gimg_item_set_pixel_aspect_ratio(gimg_doc_item(doc, 1), 1, 2),
        GIMG_OK);
    t = save(doc, w);
    ASSERT_EQ(t.result, GIMG_OK) << all(t);
    EXPECT_TRUE(reports_ratio(t, lost)) << all(t);
    ASSERT_EQ(gimg_item_clear_pixel_aspect_ratio(gimg_doc_item(doc, 1)),
        GIMG_OK);
    t = save(doc, w);
    EXPECT_TRUE(reports_ratio(t, lost)) << all(t);
    // "None" beside a document with none says the same thing.
    ASSERT_EQ(gimg_doc_clear_pixel_aspect_ratio(doc), GIMG_OK);
    t = save(doc, w);
    EXPECT_FALSE(reports_ratio(t, "Pixel aspect ratio dropped")) << all(t);
    gimg_doc_destroy(doc);
  }
}

TEST(ItemAspect, AWriterWithNoPlaceLosesAnItemsOwnRatio) {
  // BMP, ICO and WebP state no ratio at all: an item's own is lost as the
  // document's would be, and the control of none is silent.
  for (const char * w : {"bmp", "ico", "webp"}) {
    SCOPED_TRACE(w);
    GIMG_Doc * doc = doc_of(2);
    ASSERT_NE(doc, nullptr);
    Saved t = save(doc, w);
    ASSERT_EQ(t.result, GIMG_OK) << all(t);
    EXPECT_FALSE(reports_ratio(t, "Pixel aspect ratio dropped")) << all(t);
    ASSERT_EQ(gimg_item_set_pixel_aspect_ratio(gimg_doc_item(doc, 1), 3, 1),
        GIMG_OK);
    t = save(doc, w);
    ASSERT_EQ(t.result, GIMG_OK) << all(t);
    EXPECT_TRUE(reports_ratio(t, "Pixel aspect ratio dropped")) << all(t);
    gimg_doc_destroy(doc);
  }
}

TEST(ItemAspect, TheTiffWriterStatesEachPagesRatio) {
  GIMG_Doc * doc = doc_of(3);
  ASSERT_NE(doc, nullptr);
  ASSERT_EQ(gimg_doc_set_pixel_aspect_ratio(doc, 2, 1), GIMG_OK);
  ASSERT_EQ(gimg_item_set_pixel_aspect_ratio(gimg_doc_item(doc, 1), 1, 3),
      GIMG_OK);
  ASSERT_EQ(gimg_item_clear_pixel_aspect_ratio(gimg_doc_item(doc, 2)),
      GIMG_OK);
  const Saved t = save(doc, "tiff");
  ASSERT_EQ(t.result, GIMG_OK) << all(t);
  EXPECT_TRUE(t.warnings.empty()) << all(t);
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(t.file.data(), t.file.size(), &s),
      GIMG_OK);
  GIMG_Doc * back = nullptr;
  ASSERT_EQ(gimg_doc_load(s, nullptr, nullptr, &back), GIMG_OK);
  EXPECT_EQ(ratio_of(gimg_doc_item(back, 0)), "2/1");
  EXPECT_EQ(ratio_of(gimg_doc_item(back, 1)), "1/3 own");
  EXPECT_EQ(ratio_of(gimg_doc_item(back, 2)), "none own");
  gimg_doc_destroy(back);
  gimg_stream_destroy(s);
  gimg_doc_destroy(doc);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
