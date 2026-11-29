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
 * Entropy-coded data left after an arithmetic scan's last decision.
 *
 * A Huffman scan's leftovers were reported, an arithmetic scan's were not,
 * because the arithmetic decoder reads ahead and is fed zeros past the end of
 * its segment (T.81 D.2.9). Worked through from D.1.6, D.1.8 and D.2.7 (see
 * jpeg_arith_left_over()), a decoder that has made a scan's last decision has
 * read every byte an encoder following Annex D wrote, save at most one; so a
 * nonzero byte after the first unread one is data no decision claims, and is
 * reported like the Huffman case. One unread byte, and any number of zero
 * bytes, are not: they cannot be told from what a conforming encoder leaves.
 *
 * The controls are what make the rule sound in practice as well as on paper:
 * every arithmetic fixture in the tree (libjpeg's, Thomas Richter's, this
 * library's) and every arithmetic configuration this library's writer has,
 * decoded, report nothing - save the one fixture that is known not to be a
 * correct file, which is the one that reports it.
 */

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

const char * kLeftOver = "entropy-coded data is left after the scan's last decision";

bool read_file(const std::string & path, Bytes & out) {
  FILE * fp = fopen(path.c_str(), "rb");
  if (!fp) return false;
  fseek(fp, 0, SEEK_END);
  long n = ftell(fp);
  fseek(fp, 0, SEEK_SET);
  out.resize(n > 0 ? (size_t)n : 0u);
  const bool ok = n >= 0 && fread(out.data(), 1u, out.size(), fp) == out.size();
  fclose(fp);
  return ok;
}

/** Whether the file has an arithmetic frame header (SOF9-11, SOF13-15). */
bool is_arithmetic(const Bytes & b) {
  size_t p = 2;
  while (p + 4 <= b.size() && b[p] == 0xFF) {
    const uint8_t m = b[p + 1];
    if (m == 0xDA || m == 0xD9) return false;
    if (m == 0xC9 || m == 0xCA || m == 0xCB || m == 0xCD || m == 0xCE ||
        m == 0xCF) {
      return true;
    }
    p += 2u + (((size_t)b[p + 2] << 8) | b[p + 3]);
  }
  return false;
}

struct Result {
  GIMG_Result load = GIMG_ERR_INTERNAL;
  GIMG_Result decode = GIMG_ERR_INTERNAL;
  size_t left_over = 0; ///< Diagnostics that say data was left over.
  size_t count = 0;     ///< All diagnostics.
};

Result decode(const Bytes & file, uint8_t strict) {
  Result res;
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  res.load = gimg_doc_load(s, nullptr, nullptr, &doc);
  if (res.load == GIMG_OK) {
    GIMG_Diagnostics d;
    std::memset(&d, 0, sizeof d);
    gimg_diagnostics_init(&d, nullptr);
    GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
    o.diagnostics = &d;
    o.strict = strict;
    GIMG_Raster * r = nullptr;
    res.decode = gimg_item_decode(gimg_doc_item(doc, 0), &o, &r);
    gimg_raster_destroy(r);
    for (size_t i = 0; i < d.count; i++) {
      const char * a = d.items[i].recommended_action;
      if (a && std::strncmp(a, kLeftOver, std::strlen(kLeftOver)) == 0) {
        res.left_over++;
      }
    }
    res.count = d.count;
    gimg_diagnostics_destroy(&d);
  }
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
  return res;
}

/** @p file with @p extra inserted in front of its final EOI. */
Bytes before_eoi(Bytes file, const Bytes & extra) {
  EXPECT_GE(file.size(), 2u);
  EXPECT_EQ(file[file.size() - 2], 0xFF);
  EXPECT_EQ(file[file.size() - 1], 0xD9);
  file.insert(file.end() - 2, extra.begin(), extra.end());
  return file;
}

Bytes fixture(const char * name) {
  Bytes b;
  EXPECT_TRUE(read_file(std::string(GIMG_TEST_DATA_JPEG) + "/" + name, b))
      << name;
  return b;
}

/** A gradient saved by this library's writer under @p opts. */
Bytes saved(const GIMG_Pixel_Format & fmt, uint32_t w, uint32_t h,
    const GIMG_Save_Options & opts) {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(
      gimg_raster_create(w, h, &fmt, GIMG_RASTER_OWNED, nullptr, 0, &r),
      GIMG_OK);
  uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r));
  const size_t stride = gimg_raster_stride_bytes(r);
  for (uint32_t y = 0; y < h; y++) {
    for (size_t x = 0; x < stride; x++) {
      px[y * stride + x] = (uint8_t)(x * 5u + y * 11u + (x * y) % 7u);
    }
  }
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_from_raster(r, &doc), GIMG_OK);
  gimg_raster_destroy(r);
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  EXPECT_EQ(gimg_doc_save(doc, out, "jpeg", &opts, nullptr), GIMG_OK);
  const void * data = nullptr;
  size_t size = 0;
  gimg_stream_output_buffer(out, &data, &size);
  Bytes b(static_cast<const uint8_t *>(data),
      static_cast<const uint8_t *>(data) + size);
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
  return b;
}

} // namespace

TEST(ArithLeftOver, NoArithmeticFixtureReportsDataLeftOver) {
  DIR * dp = opendir(GIMG_TEST_DATA_JPEG);
  ASSERT_NE(dp, nullptr);
  std::vector<std::string> names;
  while (struct dirent * e = readdir(dp)) {
    const std::string n = e->d_name;
    if (n.size() > 4 && n.compare(n.size() - 4, 4, ".jpg") == 0) {
      names.push_back(n);
    }
  }
  closedir(dp);
  size_t checked = 0;
  for (const std::string & n : names) {
    Bytes b;
    ASSERT_TRUE(read_file(std::string(GIMG_TEST_DATA_JPEG) + "/" + n, b));
    if (!is_arithmetic(b)) continue;
    const Result r = decode(b, 0);
    if (r.load != GIMG_OK || r.decode != GIMG_OK) continue;
    checked++;
    // The one arithmetic fixture that is not a correct file (README.md,
    // "Lossless frames with sampling factors above one": its own encoder's
    // decoder does not read it back) is the one that has data left over.
    const size_t want = n == "lossless_arith_subsampled.jpg" ? 1u : 0u;
    EXPECT_EQ(r.left_over, want) << n;
  }
  std::printf("  %zu arithmetic fixtures decoded\n", checked);
  EXPECT_GE(checked, 20u);
}

TEST(ArithLeftOver, NoArithmeticFileThisLibraryWritesReportsDataLeftOver) {
  struct Case {
    const char * name;
    const GIMG_Pixel_Format * fmt;
    void (*set)(GIMG_Save_Options &);
  } cases[] = {
      {"sequential gray", &GIMG_PIXEL_GRAY8, [](GIMG_Save_Options &) {}},
      {"sequential rgb", &GIMG_PIXEL_RGBA8, [](GIMG_Save_Options &) {}},
      {"sequential 12-bit", &GIMG_PIXEL_GRAY16,
          [](GIMG_Save_Options & o) { o.jpeg_precision = 12; }},
      {"restart every MCU", &GIMG_PIXEL_RGBA8,
          [](GIMG_Save_Options & o) { o.jpeg_restart_interval = 1; }},
      {"restart every 3", &GIMG_PIXEL_GRAY8,
          [](GIMG_Save_Options & o) { o.jpeg_restart_interval = 3; }},
      {"progressive", &GIMG_PIXEL_RGBA8,
          [](GIMG_Save_Options & o) { o.jpeg_progressive = 1; }},
      {"lossless", &GIMG_PIXEL_GRAY8,
          [](GIMG_Save_Options & o) { o.jpeg_lossless_predictor = 4; }},
      {"lossless 16-bit", &GIMG_PIXEL_GRAY16,
          [](GIMG_Save_Options & o) { o.jpeg_lossless_predictor = 7; }},
      {"hierarchical", &GIMG_PIXEL_RGBA8,
          [](GIMG_Save_Options & o) { o.jpeg_hierarchical_levels = 2; }},
      {"non-interleaved", &GIMG_PIXEL_RGBA8,
          [](GIMG_Save_Options & o) { o.jpeg_non_interleaved = 1; }},
  };
  size_t checked = 0;
  for (const Case & c : cases) {
    for (uint32_t side : {7u, 16u, 33u, 64u}) {
      for (unsigned q : {10u, 75u, 100u}) {
        GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
        o.jpeg_arithmetic = 1;
        o.jpeg_quality = q;
        c.set(o);
        const Bytes b = saved(*c.fmt, side, side + 3u, o);
        ASSERT_TRUE(is_arithmetic(b)) << c.name;
        const Result r = decode(b, 0);
        ASSERT_EQ(r.load, GIMG_OK) << c.name;
        ASSERT_EQ(r.decode, GIMG_OK) << c.name;
        EXPECT_EQ(r.left_over, 0u)
            << c.name << " " << side << " q" << q << " reports data left over";
        checked++;
      }
    }
  }
  std::printf("  %zu files written and decoded\n", checked);
}

TEST(ArithLeftOver, DataAfterTheLastDecisionIsReported) {
  for (const char * name : {"arith_rgb_64x64_420.jpg", "arith_gray_64x64.jpg",
           "arith_progressive_33x33_422.jpg", "lossless_arith_gray.jpg"}) {
    SCOPED_TRACE(name);
    const Bytes clean = fixture(name);
    const Result control = decode(clean, 0);
    ASSERT_EQ(control.decode, GIMG_OK);
    ASSERT_EQ(control.left_over, 0u);

    const Bytes junk = before_eoi(clean, {0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
        0x55, 0x55});
    const Result got = decode(junk, 0);
    EXPECT_EQ(got.decode, GIMG_OK) << "a recovery, not a refusal";
    EXPECT_EQ(got.left_over, 1u);
    const Result strict = decode(junk, 1);
    EXPECT_EQ(strict.decode, GIMG_ERR_CORRUPT);
    EXPECT_EQ(strict.left_over, 1u);

    // A stuffed 0xFF and a stray restart marker are data like any other.
    const Bytes ff = before_eoi(clean, {0x55, 0x55, 0xFF, 0x00, 0xFF, 0x00,
        0x55, 0x55});
    EXPECT_EQ(decode(ff, 0).left_over, 1u);
    const Bytes rst = before_eoi(clean, {0x55, 0x55, 0x55, 0x55, 0xFF, 0xD0,
        0x12, 0x34});
    EXPECT_EQ(decode(rst, 0).left_over, 1u);
  }
}

TEST(ArithLeftOver, WhatAConformingEncoderCouldLeaveIsNotReported) {
  // Zeros: the decoder is fed them past the end of the segment anyway, so
  // trailing ones are the same file. One nonzero byte: FLUSH may leave one
  // byte the decoder never reads, so a lone byte is not evidence. Both are
  // documented in jpeg.md as what this cannot see.
  const Bytes clean = fixture("arith_rgb_64x64_420.jpg");
  const Result zeros = decode(before_eoi(clean, Bytes(16, 0x00)), 0);
  EXPECT_EQ(zeros.decode, GIMG_OK);
  EXPECT_EQ(zeros.left_over, 0u);
  // The lone byte may be read as part of the decoder's lookahead or left
  // unread; either way it is not called left over.
  const Result one = decode(before_eoi(clean, {0x5A}), 0);
  EXPECT_EQ(one.load, GIMG_OK);
  EXPECT_EQ(one.left_over, 0u);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
