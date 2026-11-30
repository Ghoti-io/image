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
 * The resolution a file is written with is the document's, under the policy
 * asked for - not whatever the file it was loaded from said.
 *
 * Before this: the JPEG writer put the document's DPI into JFIF under
 * GIMG_META_DROP_ALL (every other writer drops it); a JFIF APP0 preserved from
 * the source kept its own density over a DPI the caller had set or cleared,
 * and so did a PNG's unit 1 pHYs; a JPEG DPI past 16 bits was written cut to
 * its low 16 bits; JFIF units 2 and TIFF ResolutionUnit 3 (centimetres) were
 * not read; TIFF inches were truncated; a pHYs naming an undefined unit was
 * read as a ratio.  Every expectation is the bytes of the field.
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
#include <string>
#include <utility>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;
using Strings = std::vector<std::string>;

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

/** A 1x1 8-bit grayscale PNG with @p phys as its pHYs payload. */
Bytes png_with_phys(const Bytes & phys) {
  Bytes b = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  Bytes ihdr;
  be32(ihdr, 1);
  be32(ihdr, 1);
  ihdr.insert(ihdr.end(), {8, 0, 0, 0, 0});
  png_chunk(b, "IHDR", ihdr);
  png_chunk(b, "pHYs", phys);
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

Bytes phys(uint32_t x, uint32_t y, uint8_t unit) {
  Bytes p;
  be32(p, x);
  be32(p, y);
  p.push_back(unit);
  return p;
}

/** A 1x1 8-bit grayscale TIFF with the given resolution. */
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

struct Loaded {
  GIMG_Stream * stream = nullptr;
  GIMG_Doc * doc = nullptr;
  GIMG_Result result = GIMG_ERR_INTERNAL;
  Strings warnings;
  explicit Loaded(const Bytes & file) {
    EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &stream),
        GIMG_OK);
    GIMG_Diagnostics diag = GIMG_DIAGNOSTICS_INIT;
    result = gimg_doc_load(stream, nullptr, &diag, &doc);
    for (size_t i = 0; i < diag.count; i++) {
      warnings.push_back(diag.items[i].recommended_action
              ? diag.items[i].recommended_action
              : "");
    }
    gimg_diagnostics_destroy(&diag);
    if (doc) {
      EXPECT_EQ(
          gimg_item_ensure_decoded(gimg_doc_item(doc, 0), nullptr), GIMG_OK);
    }
  }
  ~Loaded() {
    if (doc) {
      gimg_doc_destroy(doc);
    }
    if (stream) {
      gimg_stream_destroy(stream);
    }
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
  void set_dpi(uint32_t x, uint32_t y) {
    GIMG_Meta_Common * c = nullptr;
    ASSERT_EQ(gimg_doc_ensure_meta_common(doc, &c), GIMG_OK);
    ASSERT_EQ(GIMG_OK, gimg_meta_common_set_dpi(c, x, y));
  }
};

GIMG_Doc * doc_8x8() {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create(8, 8, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED,
                nullptr, 0, &r),
      GIMG_OK);
  uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r));
  const size_t stride = gimg_raster_stride_bytes(r);
  for (uint32_t y = 0; y < 8; y++) {
    for (uint32_t x = 0; x < 8; x++) {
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

void set_dpi(GIMG_Doc * doc, uint32_t x, uint32_t y) {
  GIMG_Meta_Common * c = nullptr;
  ASSERT_EQ(gimg_doc_ensure_meta_common(doc, &c), GIMG_OK);
  ASSERT_EQ(GIMG_OK, gimg_meta_common_set_dpi(c, x, y));
}

struct Saved {
  Bytes bytes;
  Strings warnings;
};

Saved save(const GIMG_Doc * doc, const char * format,
    GIMG_Meta_Policy policy = GIMG_META_PRESERVE_ALL) {
  Saved s;
  GIMG_Save_Options opts;
  gimg_save_options_default(&opts);
  opts.metadata_policy = policy;
  GIMG_Diagnostics diag = GIMG_DIAGNOSTICS_INIT;
  GIMG_Save_Report report;
  gimg_save_report_default(&report);
  report.diagnostics = &diag;
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  EXPECT_EQ(gimg_doc_save(doc, out, format, &opts, &report), GIMG_OK)
      << format;
  const void * p = nullptr;
  size_t n = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &p, &n));
  s.bytes.assign(
      static_cast<const uint8_t *>(p), static_cast<const uint8_t *>(p) + n);
  gimg_stream_destroy(out);
  for (size_t i = 0; i < diag.count; i++) {
    s.warnings.push_back(diag.items[i].recommended_action);
  }
  gimg_diagnostics_destroy(&diag);
  return s;
}

/** Offset of the first JFIF APP0 marker, or 0 without one. */
size_t jfif_at(const Bytes & jpg) {
  for (size_t i = 2; i + 18 <= jpg.size(); i++) {
    if (jpg[i] == 0xFF && jpg[i + 1] == 0xE0 &&
        std::memcmp(&jpg[i + 4], "JFIF\0", 5) == 0) {
      return i;
    }
  }
  return 0;
}

/** Version, units, Xdensity and Ydensity of the JFIF APP0 (seven bytes). */
Bytes jfif_fields(const Bytes & jpg) {
  const size_t i = jfif_at(jpg);
  return i ? Bytes(jpg.begin() + (long)i + 9, jpg.begin() + (long)i + 16)
           : Bytes();
}

/** A JPEG from this library with its JFIF version, units and densities set. */
Bytes jpeg_with(uint8_t minor, uint8_t units, uint16_t x, uint16_t y) {
  GIMG_Doc * doc = doc_8x8();
  Bytes jpg = save(doc, "jpeg").bytes;
  gimg_doc_destroy(doc);
  const size_t i = jfif_at(jpg);
  EXPECT_NE(i, 0u);
  if (i) {
    jpg[i + 10] = minor;
    jpg[i + 11] = units;
    jpg[i + 12] = (uint8_t)(x >> 8);
    jpg[i + 13] = (uint8_t)x;
    jpg[i + 14] = (uint8_t)(y >> 8);
    jpg[i + 15] = (uint8_t)y;
  }
  return jpg;
}

Bytes phys_of(const Bytes & png) {
  size_t at = 8;
  while (at + 12 <= png.size()) {
    const uint32_t len = ((uint32_t)png[at] << 24) |
        ((uint32_t)png[at + 1] << 16) | ((uint32_t)png[at + 2] << 8) |
        png[at + 3];
    if (std::memcmp(&png[at + 4], "pHYs", 4) == 0) {
      return Bytes(png.begin() + (long)at + 8,
          png.begin() + (long)at + 8 + (long)len);
    }
    at += 12u + len;
  }
  return Bytes();
}

} // namespace

// ---------------------------------------------------------------------------
// JPEG
// ---------------------------------------------------------------------------

TEST(DensityFollowsDocument, JpegDropAllAndKeepRawOnlyWriteNoResolution) {
  GIMG_Doc * doc = doc_8x8();
  set_dpi(doc, 300, 300);
  ASSERT_EQ(GIMG_OK, gimg_doc_set_pixel_aspect_ratio(doc, 2, 1));
  EXPECT_EQ(jfif_fields(save(doc, "jpeg").bytes),
      (Bytes{1, 1, 1, 0x01, 0x2C, 0x01, 0x2C}))
      << "the control: PRESERVE_ALL writes 300 dpi";
  for (GIMG_Meta_Policy p : {GIMG_META_DROP_ALL, GIMG_META_KEEP_RAW_ONLY}) {
    const Saved s = save(doc, "jpeg", p);
    EXPECT_EQ(jfif_fields(s.bytes), (Bytes{1, 1, 0, 0, 1, 0, 1}))
        << "policy " << p << ": units 0, 1:1 - no information";
    EXPECT_TRUE(s.warnings.empty()) << "the policy removed it";
  }
  gimg_doc_destroy(doc);
}

TEST(DensityFollowsDocument, JpegKeepCommonOnlyWritesTheResolutionNotTheRatio) {
  GIMG_Doc * doc = doc_8x8();
  ASSERT_EQ(GIMG_OK, gimg_doc_set_pixel_aspect_ratio(doc, 2, 1));
  EXPECT_EQ(jfif_fields(save(doc, "jpeg", GIMG_META_KEEP_COMMON_ONLY).bytes),
      (Bytes{1, 1, 0, 0, 1, 0, 1}));
  set_dpi(doc, 96, 48);
  EXPECT_EQ(jfif_fields(save(doc, "jpeg", GIMG_META_KEEP_COMMON_ONLY).bytes),
      (Bytes{1, 1, 1, 0, 96, 0, 48}));
  gimg_doc_destroy(doc);
}

TEST(DensityFollowsDocument, AnEditedDpiBeatsThePreservedApp0) {
  Loaded l(jpeg_with(2, 1, 72, 72));
  ASSERT_EQ(l.result, GIMG_OK);
  ASSERT_EQ(l.dpi(), std::make_pair(72u, 72u));
  EXPECT_EQ(jfif_fields(save(l.doc, "jpeg").bytes),
      (Bytes{1, 2, 1, 0, 72, 0, 72}))
      << "the control: untouched, the segment is the file's own";
  l.set_dpi(300, 150);
  EXPECT_EQ(jfif_fields(save(l.doc, "jpeg").bytes),
      (Bytes{1, 2, 1, 0x01, 0x2C, 0, 150}))
      << "the preserved APP0 kept 72 dpi over the edited 300 x 150";
  l.set_dpi(0, 0);
  EXPECT_EQ(jfif_fields(save(l.doc, "jpeg").bytes),
      (Bytes{1, 2, 0, 0, 1, 0, 1}))
      << "a cleared resolution stayed in the file";
  // KEEP_RAW_ONLY keeps the segment (its version here) and not the density.
  l.set_dpi(72, 72);
  EXPECT_EQ(jfif_fields(save(l.doc, "jpeg", GIMG_META_KEEP_RAW_ONLY).bytes),
      (Bytes{1, 2, 0, 0, 1, 0, 1}));
}

TEST(DensityFollowsDocument, JfifUnitsTwoIsReadAndAnUntouchedSegmentKeepsIt) {
  // 28 dots per centimetre is 71.12 dpi, and 40 is 101.6.
  const Bytes src = jpeg_with(2, 2, 28, 40);
  Loaded l(src);
  ASSERT_EQ(l.result, GIMG_OK);
  EXPECT_EQ(l.dpi(), std::make_pair(71u, 102u))
      << "units 2 used to be ignored";
  EXPECT_EQ(jfif_fields(save(l.doc, "jpeg").bytes),
      (Bytes{1, 2, 2, 0, 28, 0, 40}))
      << "a document nobody edited writes the segment it came with";
  l.set_dpi(72, 72);
  EXPECT_EQ(jfif_fields(save(l.doc, "jpeg").bytes),
      (Bytes{1, 2, 1, 0, 72, 0, 72}));
}

TEST(DensityFollowsDocument, AJpegResolutionPastSixteenBitsIsLeftOutAndSaidSo) {
  GIMG_Doc * doc = doc_8x8();
  set_dpi(doc, 70000, 300);
  const Saved s = save(doc, "jpeg");
  EXPECT_EQ(jfif_fields(s.bytes), (Bytes{1, 1, 0, 0, 1, 0, 1}))
      << "it used to be written as 70000 & 0xFFFF = 4464";
  EXPECT_EQ(s.warnings,
      (Strings{"Resolution dropped: a term is past the 16 bits of a JFIF "
               "density field"}));
  // With the resolution left out, a ratio takes the fields, and is not
  // reported as displaced by it.
  ASSERT_EQ(GIMG_OK, gimg_doc_set_pixel_aspect_ratio(doc, 2, 1));
  const Saved r = save(doc, "jpeg");
  EXPECT_EQ(jfif_fields(r.bytes), (Bytes{1, 1, 0, 0, 1, 0, 2}));
  EXPECT_EQ(r.warnings,
      (Strings{"Resolution dropped: a term is past the 16 bits of a JFIF "
               "density field"}));
  gimg_doc_destroy(doc);
}

// ---------------------------------------------------------------------------
// PNG
// ---------------------------------------------------------------------------

TEST(DensityFollowsDocument, AnEditedDpiBeatsThePngPhysTheFileCameWith) {
  // 2834 per metre is 71.98 dpi: an untouched document writes those bytes
  // back, not the 2835 that 72 dpi converts to.
  Loaded l(png_with_phys(phys(2834, 2834, 1)));
  ASSERT_EQ(l.result, GIMG_OK);
  ASSERT_EQ(l.dpi(), std::make_pair(72u, 72u));
  EXPECT_EQ(phys_of(save(l.doc, "png").bytes), phys(2834, 2834, 1))
      << "the control: untouched, the chunk is the file's own";
  l.set_dpi(300, 150);
  EXPECT_EQ(phys_of(save(l.doc, "png").bytes), phys(11811, 5906, 1))
      << "the preserved pHYs kept 72 dpi over the edited 300 x 150";
  l.set_dpi(0, 0);
  EXPECT_EQ(phys_of(save(l.doc, "png").bytes), Bytes())
      << "a cleared resolution stayed in the file";
}

TEST(DensityFollowsDocument, AMalformedPhysIsIgnoredAndSaidSo) {
  const char * said =
      "the pHYs chunk names a unit other than 0 or 1; no resolution or pixel "
      "aspect ratio is reported";
  {
    Loaded l(png_with_phys(phys(1, 2, 2)));
    ASSERT_EQ(l.result, GIMG_OK);
    EXPECT_EQ(gimg_doc_pixel_aspect_ratio(l.doc, nullptr, nullptr), 0)
        << "unit 2 used to be read as a ratio";
    EXPECT_EQ(l.dpi(), std::make_pair(0u, 0u));
    EXPECT_EQ(l.warnings, (Strings{said}));
    EXPECT_EQ(phys_of(save(l.doc, "png").bytes), Bytes())
        << "and it is not written back";
  }
  {
    // The wrong length is not this: it is refused when the chunk is read.
    Bytes eight = phys(2835, 2835, 1);
    eight.pop_back();
    GIMG_Stream * s = nullptr;
    const Bytes f = png_with_phys(eight);
    ASSERT_EQ(gimg_stream_create_memory(f.data(), f.size(), &s), GIMG_OK);
    GIMG_Doc * doc = nullptr;
    EXPECT_EQ(gimg_doc_load(s, nullptr, nullptr, &doc), GIMG_ERR_FORMAT);
    EXPECT_EQ(doc, nullptr);
    gimg_stream_destroy(s);
  }
}

// ---------------------------------------------------------------------------
// TIFF
// ---------------------------------------------------------------------------

TEST(DensityFollowsDocument, TiffCentimetresAreReadAndInchesRounded) {
  {
    Loaded cm(tiff_with_resolution(100, 1, 40, 1, 3));
    ASSERT_EQ(cm.result, GIMG_OK);
    EXPECT_EQ(cm.dpi(), std::make_pair(254u, 102u))
        << "ResolutionUnit 3 used to be dropped";
  }
  {
    Loaded in(tiff_with_resolution(2999, 10, 725, 10, 2));
    EXPECT_EQ(in.dpi(), std::make_pair(300u, 73u))
        << "299.9 and 72.5 dpi used to be truncated to 299 and 72";
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
