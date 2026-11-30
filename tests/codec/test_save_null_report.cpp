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
 * gimg_doc_save() takes a NULL report from every writer alike.
 *
 * The report used to be a per-writer decision, and the writers did not agree:
 * ICO and WebP accepted a NULL one, while BMP, GIF, JPEG, PNG and TIFF
 * returned GIMG_ERR_INTERNAL for exactly the same call.  The report is now
 * optional at the one entry point, so every writer saves a NULL-report call,
 * and the file it writes is the one a zeroed report would have got - under a
 * memory cap (which stages BMP, JPEG and TIFF through memory) and without one.
 */

#include <cstdint>
#include <cstring>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

const char * const writers[] = {
    "bmp", "gif", "ico", "jpeg", "png", "tiff", "webp"};

/** An 8x8 RGBA document with a description, which several writers drop. */
GIMG_Doc * make_doc() {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create(
                8, 8, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0, &r),
      GIMG_OK);
  uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r));
  const size_t stride = gimg_raster_stride_bytes(r);
  for (uint32_t y = 0; y < 8; y++) {
    for (uint32_t x = 0; x < 8; x++) {
      uint8_t * p = px + y * stride + x * 4u;
      p[0] = static_cast<uint8_t>(x * 31u);
      p[1] = static_cast<uint8_t>(y * 31u);
      p[2] = 90u;
      p[3] = 255u;
    }
  }
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_create(&doc), GIMG_OK);
  EXPECT_EQ(gimg_doc_set_item_count(doc, 1), GIMG_OK);
  EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, 0), r));
  GIMG_Meta_Common * common = nullptr;
  EXPECT_EQ(gimg_doc_ensure_meta_common(doc, &common), GIMG_OK);
  EXPECT_EQ(gimg_meta_common_set_description(common, "null report"), GIMG_OK);
  return doc;
}

struct Saved {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  Bytes bytes;
  size_t reported = 0;
};

Saved save(const GIMG_Doc * doc, const char * format,
    const GIMG_Save_Options * opts, bool with_report) {
  Saved s;
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Report report;
  gimg_save_report_default(&report);
  s.result = gimg_doc_save(doc, out, format, opts, with_report ? &report : nullptr);
  const void * p = nullptr;
  size_t n = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &p, &n));
  if (n > 0) {
    s.bytes.assign(static_cast<const uint8_t *>(p),
        static_cast<const uint8_t *>(p) + n);
  }
  s.reported = report.bytes_written;
  gimg_stream_destroy(out);
  return s;
}

TEST(SaveNullReport, EveryWriterSavesWithoutAReport) {
  GIMG_Doc * doc = make_doc();
  for (const char * w : writers) {
    const Saved with = save(doc, w, nullptr, true);
    const Saved without = save(doc, w, nullptr, false);
    ASSERT_EQ(with.result, GIMG_OK) << w;
    EXPECT_EQ(without.result, GIMG_OK) << w;
    EXPECT_FALSE(without.bytes.empty()) << w;
    EXPECT_EQ(with.bytes, without.bytes) << w;
    EXPECT_EQ(with.reported, with.bytes.size()) << w;
  }
  gimg_doc_destroy(doc);
}

TEST(SaveNullReport, CappedAndUncappedSavesAgree) {
  // A cap makes BMP, JPEG and TIFF compose the file in memory and hand it
  // over whole, which is a second code path that also writes the report.
  GIMG_Doc * doc = make_doc();
  GIMG_Limits uncapped;
  gimg_limits_default(&uncapped);
  uncapped.max_memory = GIMG_LIMIT_NONE;
  GIMG_Limits capped;
  gimg_limits_default(&capped);
  capped.max_memory = 64u * 1024u * 1024u;
  for (const GIMG_Limits * limits : {&uncapped, &capped}) {
    GIMG_Save_Options opts;
    gimg_save_options_default(&opts);
    opts.limits = limits;
    // Everything the writer can be told to drop, so the loss report runs too.
    opts.metadata_policy = GIMG_META_PRESERVE_ALL;
    for (const char * w : writers) {
      const Saved with = save(doc, w, &opts, true);
      const Saved without = save(doc, w, &opts, false);
      ASSERT_EQ(with.result, GIMG_OK) << w;
      EXPECT_EQ(without.result, GIMG_OK) << w;
      EXPECT_EQ(with.bytes, without.bytes) << w;
    }
  }
  gimg_doc_destroy(doc);
}

TEST(SaveNullReport, ARefusedSaveStillSaysWhy) {
  // A NULL report changes nothing about refusals: a raster the writer has no
  // form for is GIMG_ERR_UNSUPPORTED with or without one.
  GIMG_Raster * r = nullptr;
  ASSERT_EQ(gimg_raster_create(
                4, 4, &GIMG_PIXEL_RGBAF32, GIMG_RASTER_OWNED, nullptr, 0, &r),
      GIMG_OK);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_create(&doc), GIMG_OK);
  ASSERT_EQ(gimg_doc_set_item_count(doc, 1), GIMG_OK);
  ASSERT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, 0), r));
  for (const char * w : {"bmp", "tiff"}) {
    const Saved with = save(doc, w, nullptr, true);
    const Saved without = save(doc, w, nullptr, false);
    EXPECT_NE(with.result, GIMG_OK) << w;
    EXPECT_EQ(with.result, without.result) << w;
  }
  // The arguments that are still required are still refused.
  GIMG_Stream * out = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  EXPECT_EQ(gimg_doc_save(nullptr, out, "png", nullptr, nullptr),
      GIMG_ERR_INVALID);
  EXPECT_EQ(gimg_doc_save(doc, nullptr, "png", nullptr, nullptr),
      GIMG_ERR_INVALID);
  EXPECT_EQ(gimg_doc_save(doc, out, nullptr, nullptr, nullptr),
      GIMG_ERR_INVALID);
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
}

} // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
