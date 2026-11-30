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
 * One pixel shape, every format: a pixel twice as wide as it is tall.
 *
 * gimg_doc_pixel_aspect_ratio() is the pixel's width over its height, so that
 * pixel is 2/1.  GIF's byte states the quotient itself, (N + 15) / 64 (89a
 * 18), so it is N = 113.  PNG pHYs with unit 0 (11.3.4.3), JFIF with units 0
 * and TIFF with ResolutionUnit 1 (6.0 section 8) state pixels per unit along
 * X and along Y, so a pixel is 1/X wide and 1/Y tall: the same pixel is X 1,
 * Y 2 in all three.  BMP states only a resolution in pixels per metre, which
 * reaches the DPI and never the ratio, with X across: a pixel twice as wide
 * is half the pixels per metre across.
 *
 * Every file here is built by hand (the JPEG is this library's own output
 * with the JFIF density bytes set by hand), and every expectation is the
 * bytes of the field, so a reader and a writer that are each other's inverse
 * cannot pass by agreeing.  The PNG and JPEG reader and writer took X over Y
 * until 2026-11-28, the inverse of GIF; TIFF did not read the ratio at all.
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

#include "tiff_walk.h"

namespace {

using Bytes = std::vector<uint8_t>;

void be32(Bytes & b, uint32_t v) {
  b.push_back((uint8_t)(v >> 24));
  b.push_back((uint8_t)(v >> 16));
  b.push_back((uint8_t)(v >> 8));
  b.push_back((uint8_t)v);
}

void le16(Bytes & b, uint32_t v) {
  b.push_back((uint8_t)v);
  b.push_back((uint8_t)(v >> 8));
}

void le32(Bytes & b, uint32_t v) {
  le16(b, v & 0xFFFFu);
  le16(b, v >> 16);
}

uint32_t crc32(const uint8_t * p, size_t n) {
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; i++) {
    c ^= p[i];
    for (int k = 0; k < 8; k++) {
      c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
  }
  return c ^ 0xFFFFFFFFu;
}

void png_chunk(Bytes & b, const char * type, const Bytes & data) {
  be32(b, (uint32_t)data.size());
  Bytes body(type, type + 4);
  body.insert(body.end(), data.begin(), data.end());
  b.insert(b.end(), body.begin(), body.end());
  be32(b, crc32(body.data(), body.size()));
}

/** A 1x1 8-bit grayscale PNG with a pHYs of @p x, @p y and @p unit. */
Bytes png_with_phys(uint32_t x, uint32_t y, uint8_t unit) {
  Bytes b = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  Bytes ihdr;
  be32(ihdr, 1);
  be32(ihdr, 1);
  ihdr.insert(ihdr.end(), {8, 0, 0, 0, 0});
  png_chunk(b, "IHDR", ihdr);
  Bytes phys;
  be32(phys, x);
  be32(phys, y);
  phys.push_back(unit);
  png_chunk(b, "pHYs", phys);
  // zlib, one stored block holding the filter byte and the sample.
  const Bytes raw = {0x00, 0x80};
  Bytes z = {0x78, 0x01, 0x01, 0x02, 0x00, 0xFD, 0xFF};
  z.insert(z.end(), raw.begin(), raw.end());
  uint32_t a = 1, s = 0;
  for (uint8_t c : raw) {
    a = (a + c) % 65521u;
    s = (s + a) % 65521u;
  }
  be32(z, (s << 16) | a);
  png_chunk(b, "IDAT", z);
  png_chunk(b, "IEND", Bytes());
  return b;
}

/** A 1x1 GIF whose Pixel Aspect Ratio byte is @p aspect. */
Bytes gif_with_aspect(uint8_t aspect) {
  Bytes b = {'G', 'I', 'F', '8', '9', 'a'};
  le16(b, 1);
  le16(b, 1);
  b.insert(b.end(), {0x80, 0x00, aspect, 0, 0, 0, 255, 255, 255});
  b.push_back(0x2C);
  le16(b, 0);
  le16(b, 0);
  le16(b, 1);
  le16(b, 1);
  b.push_back(0x00);
  b.insert(b.end(), {0x02, 0x02, 0x44, 0x01, 0x00, 0x3B});
  return b;
}

/** A 1x1 8-bit grayscale little-endian TIFF stating XResolution
 * @p xn/@p xd, YResolution @p yn/@p yd and ResolutionUnit @p unit. */
Bytes tiff_with_resolution(
    uint32_t xn, uint32_t xd, uint32_t yn, uint32_t yd, uint16_t unit) {
  struct E {
    uint16_t tag, type;
    uint32_t value;
  };
  const uint32_t n = 11;
  const uint32_t data = 8 + 2 + n * 12 + 4;
  const E e[n] = {{256, 3, 1}, {257, 3, 1}, {258, 3, 8}, {259, 3, 1},
      {262, 3, 1}, {273, 4, data + 16}, {278, 3, 1}, {279, 4, 1},
      {282, 5, data}, {283, 5, data + 8}, {296, 3, unit}};
  Bytes b = {'I', 'I', 42, 0};
  le32(b, 8);
  le16(b, n);
  for (const E & x : e) {
    le16(b, x.tag);
    le16(b, x.type);
    le32(b, 1);
    if (x.type == 3) {
      le16(b, x.value);
      le16(b, 0);
    }
    else {
      le32(b, x.value);
    }
  }
  le32(b, 0);
  le32(b, xn);
  le32(b, xd);
  le32(b, yn);
  le32(b, yd);
  b.push_back(0x80);
  return b;
}

/** A 1x1 24-bit BMP with @p x_ppm and @p y_ppm. */
Bytes bmp_with_ppm(uint32_t x_ppm, uint32_t y_ppm) {
  Bytes b = {'B', 'M'};
  le32(b, 14 + 40 + 4);
  le32(b, 0);
  le32(b, 14 + 40);
  le32(b, 40);
  le32(b, 1);
  le32(b, 1);
  le16(b, 1);
  le16(b, 24);
  le32(b, 0);
  le32(b, 4);
  le32(b, x_ppm);
  le32(b, y_ppm);
  le32(b, 0);
  le32(b, 0);
  b.insert(b.end(), {0x10, 0x20, 0x30, 0x00});
  return b;
}

struct Loaded {
  GIMG_Stream * stream = nullptr;
  GIMG_Doc * doc = nullptr;
  GIMG_Result result = GIMG_ERR_INTERNAL;
  explicit Loaded(const Bytes & file) {
    EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &stream),
        GIMG_OK);
    result = gimg_doc_load(stream, nullptr, nullptr, &doc);
  }
  ~Loaded() {
    if (doc) {
      gimg_doc_destroy(doc);
    }
    if (stream) {
      gimg_stream_destroy(stream);
    }
  }
  /** The ratio as stated, or {0, 0} when none is declared. */
  std::pair<uint32_t, uint32_t> ratio() const {
    uint32_t n = 0, d = 0;
    if (!doc || !gimg_doc_pixel_aspect_ratio(doc, &n, &d)) {
      return {0u, 0u};
    }
    return {n, d};
  }
  std::pair<uint32_t, uint32_t> dpi() const {
    uint32_t x = 0, y = 0;
    if (doc) {
      if (const GIMG_Meta_Common * c = gimg_doc_meta_common(doc)) {
        EXPECT_EQ(GIMG_OK, gimg_meta_common_dpi(c, &x, &y));
      }
    }
    return {x, y};
  }
};

/** True when @p r is the ratio @p n / @p d in any terms. */
bool same_ratio(std::pair<uint32_t, uint32_t> r, uint32_t n, uint32_t d) {
  return r.second != 0u && (uint64_t)r.first * d == (uint64_t)n * r.second;
}

GIMG_Doc * doc_8x8(uint32_t w = 8, uint32_t h = 8) {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create(w, h, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED,
                nullptr, 0, &r),
      GIMG_OK);
  uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r));
  const size_t stride = gimg_raster_stride_bytes(r);
  for (uint32_t y = 0; y < h; y++) {
    for (uint32_t x = 0; x < w; x++) {
      uint8_t * p = px + y * stride + x * 4u;
      p[0] = p[1] = p[2] = (uint8_t)(x * 16u + y);
      p[3] = 255;
    }
  }
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_create(&doc), GIMG_OK);
  EXPECT_EQ(gimg_doc_set_item_count(doc, 1), GIMG_OK);
  EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, 0), r));
  return doc;
}

Bytes save(const GIMG_Doc * doc, const char * format) {
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Report report;
  gimg_save_report_default(&report);
  EXPECT_EQ(gimg_doc_save(doc, out, format, nullptr, &report), GIMG_OK)
      << format;
  const void * p = nullptr;
  size_t n = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &p, &n));
  Bytes b(static_cast<const uint8_t *>(p), static_cast<const uint8_t *>(p) + n);
  gimg_stream_destroy(out);
  return b;
}

/** The nine pHYs payload bytes of a PNG, or empty without one. */
Bytes phys_of(const Bytes & png) {
  size_t at = 8;
  while (at + 12 <= png.size()) {
    const uint32_t len = ((uint32_t)png[at] << 24) |
        ((uint32_t)png[at + 1] << 16) | ((uint32_t)png[at + 2] << 8) |
        png[at + 3];
    if (std::memcmp(&png[at + 4], "pHYs", 4) == 0 && len == 9 &&
        at + 8 + 9 <= png.size()) {
      return Bytes(png.begin() + (long)at + 8, png.begin() + (long)at + 17);
    }
    at += 12u + len;
  }
  return Bytes();
}

/** Units, Xdensity and Ydensity (five bytes) of the first JFIF APP0, or
 * empty without one. */
Bytes jfif_density_of(const Bytes & jpg) {
  for (size_t i = 2; i + 18 <= jpg.size(); i++) {
    if (jpg[i] == 0xFF && jpg[i + 1] == 0xE0 &&
        std::memcmp(&jpg[i + 4], "JFIF\0", 5) == 0) {
      return Bytes(jpg.begin() + (long)i + 11, jpg.begin() + (long)i + 16);
    }
  }
  return Bytes();
}

/** Set the first JFIF APP0's units and densities. */
void set_jfif_density(Bytes & jpg, uint8_t units, uint16_t x, uint16_t y) {
  for (size_t i = 2; i + 18 <= jpg.size(); i++) {
    if (jpg[i] == 0xFF && jpg[i + 1] == 0xE0 &&
        std::memcmp(&jpg[i + 4], "JFIF\0", 5) == 0) {
      jpg[i + 11] = units;
      jpg[i + 12] = (uint8_t)(x >> 8);
      jpg[i + 13] = (uint8_t)x;
      jpg[i + 14] = (uint8_t)(y >> 8);
      jpg[i + 15] = (uint8_t)y;
      return;
    }
  }
  ADD_FAILURE() << "no JFIF APP0 to set";
}

/** XResolution, YResolution (numerator and denominator each) and
 * ResolutionUnit of a TIFF's first page. */
std::vector<uint64_t> tiff_resolution_of(const Bytes & tif) {
  const tiff_walk::File f = tiff_walk::walk(tif);
  if (!f.ok || f.pages.empty()) {
    return {};
  }
  const tiff_walk::Directory & d = f.pages[0].dir;
  return {d.value(282, 0), d.value(282, 1), d.value(283, 0), d.value(283, 1),
      d.value(296)};
}

} // namespace

// ---------------------------------------------------------------------------
// Reading: the same pixel, stated by hand in each format
// ---------------------------------------------------------------------------

TEST(PixelAspectConvention, GifByteIsWidthOverHeight) {
  Loaded l(gif_with_aspect(113)); // (113 + 15) / 64 = 2.
  ASSERT_EQ(l.result, GIMG_OK);
  EXPECT_EQ(l.ratio(), std::make_pair(128u, 64u));
  Loaded tall(gif_with_aspect(17)); // (17 + 15) / 64 = 1/2.
  EXPECT_EQ(tall.ratio(), std::make_pair(32u, 64u));
}

TEST(PixelAspectConvention, PngPhysUnitZeroIsYOverX) {
  Loaded wide(png_with_phys(1, 2, 0));
  ASSERT_EQ(wide.result, GIMG_OK);
  EXPECT_EQ(wide.ratio(), std::make_pair(2u, 1u))
      << "1 pixel per unit across and 2 down: twice as wide as tall";
  Loaded tall(png_with_phys(2, 1, 0));
  EXPECT_EQ(tall.ratio(), std::make_pair(1u, 2u));
  EXPECT_EQ(tall.dpi(), std::make_pair(0u, 0u));
}

TEST(PixelAspectConvention, JfifUnitsZeroIsYdensityOverXdensity) {
  GIMG_Doc * doc = doc_8x8();
  Bytes jpg = save(doc, "jpeg");
  gimg_doc_destroy(doc);
  ASSERT_EQ(jfif_density_of(jpg), (Bytes{0, 0, 1, 0, 1}))
      << "the control: the encoder's own header says 1:1 with no unit";
  {
    Loaded square(jpg);
    EXPECT_EQ(square.ratio(), std::make_pair(0u, 0u))
        << "1:1 is the boilerplate, not a statement";
  }
  set_jfif_density(jpg, 0, 1, 2);
  {
    Loaded wide(jpg);
    ASSERT_EQ(wide.result, GIMG_OK);
    EXPECT_EQ(wide.ratio(), std::make_pair(2u, 1u));
    EXPECT_EQ(wide.dpi(), std::make_pair(0u, 0u));
  }
  set_jfif_density(jpg, 0, 2, 1);
  {
    Loaded tall(jpg);
    EXPECT_EQ(tall.ratio(), std::make_pair(1u, 2u));
  }
  // Units 1 is a resolution, X across: no ratio, and the densities in order.
  set_jfif_density(jpg, 1, 36, 72);
  {
    Loaded dpi(jpg);
    EXPECT_EQ(dpi.ratio(), std::make_pair(0u, 0u));
    EXPECT_EQ(dpi.dpi(), std::make_pair(36u, 72u));
  }
}

TEST(PixelAspectConvention, TiffResolutionUnitOneIsYOverX) {
  Loaded wide(tiff_with_resolution(1, 1, 2, 1, 1));
  ASSERT_EQ(wide.result, GIMG_OK);
  EXPECT_EQ(wide.ratio(), std::make_pair(2u, 1u))
      << "ResolutionUnit 1 was not read back as a ratio";
  EXPECT_EQ(wide.dpi(), std::make_pair(0u, 0u));
  // Rationals that are not integers, reduced: (3/4) across, (9/8) down is a
  // pixel (9/8) / (3/4) = 3/2 as wide as tall.
  Loaded odd(tiff_with_resolution(3, 4, 9, 8, 1));
  EXPECT_EQ(odd.ratio(), std::make_pair(3u, 2u));
  Loaded tall(tiff_with_resolution(2, 1, 1, 1, 1));
  EXPECT_EQ(tall.ratio(), std::make_pair(1u, 2u));
  // Equal resolutions are the writer's own "nothing to say".
  Loaded square(tiff_with_resolution(7, 1, 7, 1, 1));
  EXPECT_EQ(square.ratio(), std::make_pair(0u, 0u));
  // Inches are a resolution, X across, and no ratio.
  Loaded inches(tiff_with_resolution(36, 1, 72, 1, 2));
  EXPECT_EQ(inches.ratio(), std::make_pair(0u, 0u));
  EXPECT_EQ(inches.dpi(), std::make_pair(36u, 72u));
}

TEST(PixelAspectConvention, TiffRatioPastThirtyTwoBitsIsIgnoredAndSaidSo) {
  // 4294967291 and 4294967279 are primes, so (1/4294967279) across and
  // 4294967291 down is a ratio whose lowest terms need 64 bits.
  const Bytes f = tiff_with_resolution(1, 4294967279u, 4294967291u, 1, 1);
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(f.data(), f.size(), &s), GIMG_OK);
  GIMG_Diagnostics diag = GIMG_DIAGNOSTICS_INIT;
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(s, nullptr, &diag, &doc), GIMG_OK);
  EXPECT_EQ(gimg_doc_pixel_aspect_ratio(doc, nullptr, nullptr), 0);
  ASSERT_EQ(diag.count, 1u);
  EXPECT_EQ(diag.items[0].severity, GIMG_DIAG_WARNING);
  EXPECT_EQ(diag.items[0].chunk_or_tag_id, 283u);
  EXPECT_STREQ(diag.items[0].recommended_action,
      "the pixel aspect ratio XResolution and YResolution state under "
      "ResolutionUnit 1 has a term past 32 bits in lowest terms; it was "
      "ignored");
  gimg_diagnostics_destroy(&diag);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
}

TEST(PixelAspectConvention, BmpPixelsPerMetreAreAResolutionXAcross) {
  // 1000 per metre across and 2000 down: a pixel twice as wide as tall,
  // which BMP states only as a resolution (25.4 and 50.8 dpi, rounded).
  Loaded l(bmp_with_ppm(1000, 2000));
  ASSERT_EQ(l.result, GIMG_OK);
  EXPECT_EQ(l.dpi(), std::make_pair(25u, 51u));
  EXPECT_EQ(l.ratio(), std::make_pair(0u, 0u));
}

// ---------------------------------------------------------------------------
// Writing: the field bytes, then the ratio read back
// ---------------------------------------------------------------------------

TEST(PixelAspectConvention, ATwiceAsWidePixelIsWrittenAsEachFormatSaysIt) {
  GIMG_Doc * doc = doc_8x8();
  ASSERT_EQ(GIMG_OK, gimg_doc_set_pixel_aspect_ratio(doc, 2, 1));

  const Bytes gif = save(doc, "gif");
  ASSERT_GT(gif.size(), 13u);
  EXPECT_EQ(gif[12], 113u) << "(113 + 15) / 64 = 2";

  const Bytes png = save(doc, "png");
  EXPECT_EQ(phys_of(png), (Bytes{0, 0, 0, 1, 0, 0, 0, 2, 0}))
      << "X 1 per unit, Y 2 per unit, unit 0";

  const Bytes jpg = save(doc, "jpeg");
  EXPECT_EQ(jfif_density_of(jpg), (Bytes{0, 0, 1, 0, 2}))
      << "units 0, Xdensity 1, Ydensity 2";

  const Bytes tif = save(doc, "tiff");
  EXPECT_EQ(tiff_resolution_of(tif), (std::vector<uint64_t>{1, 1, 2, 1, 1}))
      << "XResolution 1/1, YResolution 2/1, ResolutionUnit 1";

  for (const Bytes * f : {&gif, &png, &jpg, &tif}) {
    Loaded l(*f);
    ASSERT_EQ(l.result, GIMG_OK);
    EXPECT_TRUE(same_ratio(l.ratio(), 2, 1))
        << l.ratio().first << "/" << l.ratio().second;
  }
  gimg_doc_destroy(doc);
}

TEST(PixelAspectConvention, ATwiceAsTallPixelIsTheMirrorImage) {
  GIMG_Doc * doc = doc_8x8();
  ASSERT_EQ(GIMG_OK, gimg_doc_set_pixel_aspect_ratio(doc, 1, 2));
  const Bytes gif = save(doc, "gif");
  EXPECT_EQ(gif[12], 17u) << "(17 + 15) / 64 = 1/2";
  const Bytes png = save(doc, "png");
  EXPECT_EQ(phys_of(png), (Bytes{0, 0, 0, 2, 0, 0, 0, 1, 0}));
  const Bytes jpg = save(doc, "jpeg");
  EXPECT_EQ(jfif_density_of(jpg), (Bytes{0, 0, 2, 0, 1}));
  const Bytes tif = save(doc, "tiff");
  EXPECT_EQ(tiff_resolution_of(tif), (std::vector<uint64_t>{2, 1, 1, 1, 1}));
  for (const Bytes * f : {&gif, &png, &jpg, &tif}) {
    Loaded l(*f);
    EXPECT_TRUE(same_ratio(l.ratio(), 1, 2))
        << l.ratio().first << "/" << l.ratio().second;
  }
  gimg_doc_destroy(doc);
}

TEST(PixelAspectConvention, AResolutionIsWrittenXAcrossInEveryFormat) {
  // The other way a file says a pixel is twice as wide: half the density
  // across.  36 dpi across and 72 down.
  GIMG_Doc * doc = doc_8x8();
  GIMG_Meta_Common * c = nullptr;
  ASSERT_EQ(gimg_doc_ensure_meta_common(doc, &c), GIMG_OK);
  ASSERT_EQ(GIMG_OK, gimg_meta_common_set_dpi(c, 36, 72));
  const Bytes png = save(doc, "png");
  // 36 dpi is 1417.3 per metre and 72 is 2834.6.
  EXPECT_EQ(phys_of(png), (Bytes{0, 0, 0x05, 0x89, 0, 0, 0x0B, 0x13, 1}));
  const Bytes jpg = save(doc, "jpeg");
  EXPECT_EQ(jfif_density_of(jpg), (Bytes{1, 0, 36, 0, 72}));
  const Bytes tif = save(doc, "tiff");
  EXPECT_EQ(tiff_resolution_of(tif), (std::vector<uint64_t>{36, 1, 72, 1, 2}));
  const Bytes bmp = save(doc, "bmp");
  ASSERT_GE(bmp.size(), 46u);
  const uint32_t bx = bmp[38] | (bmp[39] << 8) | (bmp[40] << 16) |
      ((uint32_t)bmp[41] << 24);
  const uint32_t by = bmp[42] | (bmp[43] << 8) | (bmp[44] << 16) |
      ((uint32_t)bmp[45] << 24);
  EXPECT_EQ(bx, 1417u);
  EXPECT_EQ(by, 2835u);
  for (const Bytes * f : {&png, &jpg, &tif, &bmp}) {
    Loaded l(*f);
    EXPECT_EQ(l.dpi(), std::make_pair(36u, 72u));
  }
  gimg_doc_destroy(doc);
}

TEST(PixelAspectConvention, TheRatioCrossesFormatsAsTheSameShape) {
  // Read from each hand-built file, written into each other format, read
  // back: always twice as wide.
  const Bytes sources[] = {gif_with_aspect(113), png_with_phys(1, 2, 0),
      tiff_with_resolution(1, 1, 2, 1, 1)};
  for (const Bytes & src : sources) {
    Loaded l(src);
    ASSERT_EQ(l.result, GIMG_OK);
    ASSERT_EQ(gimg_item_ensure_decoded(gimg_doc_item(l.doc, 0), nullptr),
        GIMG_OK);
    // RGBA, so that every writer takes it (GIF refuses grayscale); the
    // document, and so its ratio, is the one loaded.
    GIMG_Raster * rgba = nullptr;
    ASSERT_EQ(gimg_ops_convert_pixel_format(gimg_item_raster(gimg_doc_item(
                                                l.doc, 0)),
                  &GIMG_PIXEL_RGBA8, &rgba),
        GIMG_OK);
    ASSERT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(l.doc, 0), rgba));
    for (const char * to : {"gif", "png", "jpeg", "tiff"}) {
      Loaded back(save(l.doc, to));
      EXPECT_TRUE(same_ratio(back.ratio(), 2, 1))
          << "to " << to << ": " << back.ratio().first << "/"
          << back.ratio().second;
    }
  }
}

TEST(PixelAspectConvention, WebpCannotCarryARatioAndSaysSo) {
  GIMG_Doc * doc = doc_8x8();
  ASSERT_EQ(GIMG_OK, gimg_doc_set_pixel_aspect_ratio(doc, 2, 1));
  GIMG_Stream * out = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Diagnostics diag = GIMG_DIAGNOSTICS_INIT;
  GIMG_Save_Report report;
  gimg_save_report_default(&report);
  report.diagnostics = &diag;
  ASSERT_EQ(gimg_doc_save(doc, out, "webp", nullptr, &report), GIMG_OK);
  bool said = false;
  for (size_t i = 0; i < diag.count; i++) {
    said = said ||
        std::string(diag.items[i].recommended_action).find("aspect") !=
            std::string::npos;
  }
  EXPECT_TRUE(said);
  const void * p = nullptr;
  size_t n = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &p, &n));
  Loaded back(Bytes(static_cast<const uint8_t *>(p),
      static_cast<const uint8_t *>(p) + n));
  EXPECT_EQ(back.ratio(), std::make_pair(0u, 0u));
  gimg_diagnostics_destroy(&diag);
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
