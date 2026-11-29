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
 * The tests' pixel hash: FNV-1a 64 over a raster's samples by value.
 *
 * A raster holds a sample wider than a byte (a 12- or 16-bit integer, a
 * 32-bit float) as a host-order value, so hashing its bytes as they lie gives
 * a big-endian host a different hash for the same picture, and every golden
 * hash in the tests was taken on a little-endian one.  This hashes each such
 * sample low byte first, which is the bytes as they lie on a little-endian
 * host: a golden taken there is unchanged, and the same values hash the same
 * everywhere.  An 8-bit sample is one byte either way.  A format whose channels
 * differ in width is hashed byte by byte, because there is no single sample
 * width to read it by; none of the library's formats is like that.
 *
 * Only pixel data is hashed, row-major, width * bytes-per-pixel per row; the
 * stride padding is not.  Header-only so that every test helper uses the one
 * definition: the PNG and JPEG helpers each had their own, and only the PNG
 * one had been made independent of byte order.
 */

#ifndef GIMG_TESTS_PIXEL_HASH_H
#define GIMG_TESTS_PIXEL_HASH_H

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ghoti.io/image/raster.h>

namespace gimg_test {

constexpr uint64_t kFnv1aOffsetBasis = 0xcbf29ce484222325ULL;
constexpr uint64_t kFnv1aPrime = 0x100000001b3ULL;

/**
 * Bytes one sample of @p fmt is stored in, when that is 2 or 4 and the same
 * for every channel, else 1 (hash byte by byte).  It is the storage that
 * matters, not the depth: a 12-bit sample is a 16-bit host-order integer.
 * Channel depths are read through gimg_pixel_format_channel_bits(), because
 * bits_per_channel has eight entries and a channel past the eighth takes the
 * depth of the first.
 */
inline size_t pixel_hash_sample_bytes(const GIMG_Pixel_Format * fmt) {
  const size_t bpp = gimg_raster_bytes_per_pixel(fmt);
  const size_t count = fmt->channel_count;
  if (count == 0 || bpp % count != 0) {
    return 1;
  }
  const size_t sample = bpp / count;
  if (sample != 2 && sample != 4) {
    return 1;
  }
  for (size_t c = 0; c < count; c++) {
    const unsigned bits =
        gimg_pixel_format_channel_bits(fmt, static_cast<uint8_t>(c));
    if (bits <= 8u * (sample / 2u) || bits > 8u * sample) {
      return 1;
    }
  }
  return sample;
}

/** FNV-1a 64 over @p raster's samples, each wider than a byte taken low byte
 * first; 0 for a NULL raster or one with no pixel format. */
inline uint64_t pixel_hash(const GIMG_Raster * raster) {
  if (!raster) {
    return 0;
  }
  const GIMG_Pixel_Format * fmt = gimg_raster_format(raster);
  const size_t bpp = fmt ? gimg_raster_bytes_per_pixel(fmt) : 0;
  if (bpp == 0) {
    return 0;
  }
  const uint32_t w = gimg_raster_width(raster);
  const uint32_t h = gimg_raster_height(raster);
  const size_t row_bytes = static_cast<size_t>(w) * bpp;
  const unsigned char * pixels =
      static_cast<const unsigned char *>(gimg_raster_pixels_const(raster));
  const size_t stride = gimg_raster_stride_bytes(raster);
  if (!pixels || stride < row_bytes) {
    return 0;
  }
  const size_t sample = pixel_hash_sample_bytes(fmt);
  uint64_t hval = kFnv1aOffsetBasis;
  for (uint32_t y = 0; y < h; y++) {
    const unsigned char * row = pixels + static_cast<size_t>(y) * stride;
    for (size_t i = 0; i < row_bytes; i += sample) {
      uint32_t v = 0;
      if (sample == 2) {
        uint16_t v16 = 0;
        std::memcpy(&v16, row + i, 2);
        v = v16;
      }
      else if (sample == 4) {
        std::memcpy(&v, row + i, 4);
      }
      else {
        v = row[i];
      }
      for (size_t b = 0; b < sample; b++) {
        hval ^= static_cast<uint64_t>((v >> (8u * b)) & 0xFFu);
        hval *= kFnv1aPrime;
      }
    }
  }
  return hval;
}

} // namespace gimg_test

#endif // GIMG_TESTS_PIXEL_HASH_H
