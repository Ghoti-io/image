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
 * The tests' pixel hash hashes sample values, not the host's bytes.
 *
 * The PNG and JPEG test helpers compare decodes with golden hashes taken on a
 * little-endian host.  The JPEG helper hashed a raster's bytes as they lie,
 * which for a 12- or 16-bit raster is host order; its goldens all happen to
 * be of 8-bit rasters, which is why it passed on a big-endian target, but a
 * golden of a wider raster would have been one only a little-endian host
 * could meet.  Both helpers now call gimg_test::pixel_hash(); these tests pin
 * what it hashes, with every expected value computed here from the sample
 * values and never from the raster's memory.
 */

#include <cstdint>
#include <cstring>
#include <ghoti.io/image/raster.h>
#include <gtest/gtest.h>
#include <vector>

#include "../pixel_hash.h"

namespace {

uint64_t fnv(const std::vector<uint8_t> & bytes) {
  uint64_t h = gimg_test::kFnv1aOffsetBasis;
  for (uint8_t b : bytes) {
    h ^= b;
    h *= gimg_test::kFnv1aPrime;
  }
  return h;
}

/** FNV-1a over @p values, each as @p width bytes low byte first. */
uint64_t fnv_values(const std::vector<uint32_t> & values, size_t width) {
  std::vector<uint8_t> bytes;
  for (uint32_t v : values) {
    for (size_t b = 0; b < width; b++) {
      bytes.push_back(static_cast<uint8_t>(v >> (8 * b)));
    }
  }
  return fnv(bytes);
}

/** FNV-1a over the raster's pixel bytes as they lie in memory. */
uint64_t fnv_memory(const GIMG_Raster * r) {
  const size_t bpp = gimg_raster_bytes_per_pixel(gimg_raster_format(r));
  const uint8_t * px =
      static_cast<const uint8_t *>(gimg_raster_pixels_const(r));
  std::vector<uint8_t> bytes;
  for (uint32_t y = 0; y < gimg_raster_height(r); y++) {
    const uint8_t * row = px + y * gimg_raster_stride_bytes(r);
    bytes.insert(bytes.end(), row, row + gimg_raster_width(r) * bpp);
  }
  return fnv(bytes);
}

bool little_endian_host() {
  const uint16_t one = 1;
  uint8_t first;
  std::memcpy(&first, &one, 1);
  return first == 1;
}

/** A w x h raster of @p fmt whose samples are @p values, by value. */
GIMG_Raster * filled(uint32_t w, uint32_t h, const GIMG_Pixel_Format * fmt,
    const std::vector<uint32_t> & values) {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create(w, h, fmt, GIMG_RASTER_OWNED, nullptr, 0, &r),
      GIMG_OK);
  if (!r) {
    return nullptr;
  }
  const size_t count = fmt->channel_count;
  const size_t sample = gimg_raster_bytes_per_pixel(fmt) / count;
  uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r));
  size_t k = 0;
  for (uint32_t y = 0; y < h; y++) {
    uint8_t * row = px + y * gimg_raster_stride_bytes(r);
    for (size_t i = 0; i < w * count; i++, k++) {
      const uint32_t v = values[k];
      if (sample == 1) {
        row[i] = static_cast<uint8_t>(v);
      }
      else if (sample == 2) {
        const uint16_t v16 = static_cast<uint16_t>(v);
        std::memcpy(row + i * 2, &v16, 2);
      }
      else {
        std::memcpy(row + i * 4, &v, 4);
      }
    }
  }
  return r;
}

std::vector<uint32_t> ramp(size_t n, uint32_t mul, uint32_t mask) {
  std::vector<uint32_t> v(n);
  for (size_t i = 0; i < n; i++) {
    v[i] = (static_cast<uint32_t>(i) * mul + 0x0102u) & mask;
  }
  return v;
}

/**
 * The hash of @p values in @p fmt is the hash of the values low byte first;
 * on a little-endian host that is also the bytes in memory (so the goldens
 * taken there are unchanged), and on a big-endian one it is not (so the hash
 * is not of the host's byte order).
 */
void expect_by_value(const GIMG_Pixel_Format * fmt, uint32_t w, uint32_t h,
    uint32_t mask, const char * what) {
  const size_t width = gimg_raster_bytes_per_pixel(fmt) / fmt->channel_count;
  const std::vector<uint32_t> values =
      ramp(static_cast<size_t>(w) * h * fmt->channel_count, 0x0101u, mask);
  GIMG_Raster * r = filled(w, h, fmt, values);
  ASSERT_NE(r, nullptr) << what;
  EXPECT_EQ(gimg_test::pixel_hash(r), fnv_values(values, width)) << what;
  if (little_endian_host()) {
    EXPECT_EQ(gimg_test::pixel_hash(r), fnv_memory(r))
        << what << ": a little-endian host's goldens changed";
  }
  else {
    EXPECT_NE(gimg_test::pixel_hash(r), fnv_memory(r))
        << what << ": the hash read the host's byte order";
  }
  gimg_raster_destroy(r);
}

TEST(PixelHash, EightBitSamplesAreTheirBytes) {
  const std::vector<uint32_t> values = ramp(5 * 3 * 4, 37u, 0xFFu);
  GIMG_Raster * r = filled(5, 3, &GIMG_PIXEL_RGBA8, values);
  ASSERT_NE(r, nullptr);
  EXPECT_EQ(gimg_test::pixel_hash(r), fnv_values(values, 1));
  EXPECT_EQ(gimg_test::pixel_hash(r), fnv_memory(r));
  gimg_raster_destroy(r);
}

TEST(PixelHash, WideSamplesAreHashedByValueLowByteFirst) {
  expect_by_value(&GIMG_PIXEL_RGBA16, 5, 3, 0xFFFFu, "RGBA16");
  expect_by_value(&GIMG_PIXEL_GRAY16, 7, 2, 0xFFFFu, "GRAY16");
  expect_by_value(&GIMG_PIXEL_CMYK16, 3, 3, 0xFFFFu, "CMYK16");
  // Twelve bits are stored in a uint16_t: the storage, not the depth, is what
  // has a byte order.
  expect_by_value(&GIMG_PIXEL_RGBA12, 5, 3, 0x0FFFu, "RGBA12");
  expect_by_value(&GIMG_PIXEL_GRAY12, 4, 4, 0x0FFFu, "GRAY12");
  // A 32-bit float is hashed as its bit pattern, low byte first.
  expect_by_value(&GIMG_PIXEL_GRAYF32, 4, 3, 0x7F7FFFFFu, "GRAYF32");
  expect_by_value(&GIMG_PIXEL_RGBAF32, 3, 2, 0x7F7FFFFFu, "RGBAF32");
}

TEST(PixelHash, AFormatOfMoreThanEightChannelsIsHashedByValue) {
  // Past eight channels the array cannot name every channel's depth, and
  // the format's documentation says to read it through
  // gimg_pixel_format_channel_bits(), which the hash does.
  GIMG_Pixel_Format f;
  ASSERT_EQ(gimg_pixel_format_multichannel(10, 16, &f), GIMG_OK);
  ASSERT_EQ(f.channel_count, 10u);
  expect_by_value(&f, 3, 2, 0xFFFFu, "ten 16-bit channels");
  ASSERT_EQ(gimg_pixel_format_multichannel(5, 12, &f), GIMG_OK);
  expect_by_value(&f, 3, 2, 0x0FFFu, "five 12-bit channels");
}

TEST(PixelHash, StridePaddingIsNotHashed) {
  const std::vector<uint32_t> values = ramp(3 * 2 * 4, 0x0101u, 0xFFFFu);
  std::vector<uint16_t> buffer(64, 0xABCDu); // rows of 32 bytes, 24 used
  for (size_t y = 0; y < 2; y++) {
    for (size_t i = 0; i < 12; i++) {
      buffer[y * 16 + i] = static_cast<uint16_t>(values[y * 12 + i]);
    }
  }
  GIMG_Raster * r = nullptr;
  ASSERT_EQ(gimg_raster_create(3, 2, &GIMG_PIXEL_RGBA16, GIMG_RASTER_BORROWED,
                buffer.data(), 32, &r),
      GIMG_OK);
  EXPECT_EQ(gimg_test::pixel_hash(r), fnv_values(values, 2));
  gimg_raster_destroy(r);
}

TEST(PixelHash, NoRasterHashesToZero) {
  EXPECT_EQ(gimg_test::pixel_hash(nullptr), 0u);
}

} // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
