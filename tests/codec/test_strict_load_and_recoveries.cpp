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
 * A strict load, and the decode recoveries that went unreported or were
 * refused where the rest of their kind are recovered.
 *
 * Before this: GIMG_Load_Options carried a GIMG_Strictness no codec read, so a
 * load recovered whatever it was asked; a JPEG scan's entropy-coded data left
 * over after its last block was ignored without a word; the EOB-run length of
 * a refinement scan's last block, cut short, refused the scan where every
 * other shortfall in a last block is recovered; a VP8 partition shorter than
 * the two bytes the decoder loads first was allowed two more zero bytes than
 * any other before it was refused; a PNG iCCP the decoder had no memory to
 * inflate, and a cICP whose code points the colour library cannot describe,
 * left the image untagged without a word.
 */

#include <cstdint>
#include <cstring>
#include <ghoti.io/compress/compress.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <string>
#include <vector>

#include "../../src/codec/jpeg/jpeg_internal.h"
#include "../icc_profile.h"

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

uint32_t get_le32(const Bytes & b, size_t at) {
  return (uint32_t)b[at] | ((uint32_t)b[at + 1] << 8) |
      ((uint32_t)b[at + 2] << 16) | ((uint32_t)b[at + 3] << 24);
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

/** A 1x1 RGB PNG of (10, 20, 30) with @p extra chunks before IDAT. */
Bytes png_rgb(const std::vector<std::pair<const char *, Bytes>> & extra) {
  Bytes b = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  Bytes ihdr;
  be32(ihdr, 1);
  be32(ihdr, 1);
  ihdr.insert(ihdr.end(), {8, 2, 0, 0, 0});
  png_chunk(b, "IHDR", ihdr);
  for (const auto & c : extra) {
    png_chunk(b, c.first, c.second);
  }
  const Bytes raw = {0x00, 10, 20, 30};
  Bytes z = {0x78, 0x01, 0x01, 0x04, 0x00, 0xFB, 0xFF};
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

/** A 1x1 GIF; @p trailer false leaves the 0x3B off. */
Bytes gif_1x1(bool trailer) {
  Bytes b = {'G', 'I', 'F', '8', '9', 'a'};
  le16(b, 1);
  le16(b, 1);
  b.insert(b.end(), {0x80, 0x00, 0x00, 0, 0, 0, 255, 255, 255});
  b.push_back(0x2C);
  le16(b, 0);
  le16(b, 0);
  le16(b, 1);
  le16(b, 1);
  b.push_back(0x00);
  b.insert(b.end(), {0x02, 0x02, 0x44, 0x01, 0x00});
  if (trailer) {
    b.push_back(0x3B);
  }
  return b;
}

GIMG_Raster * rgba(uint32_t w, uint32_t h, uint32_t seed) {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create(
                w, h, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0, &r),
      GIMG_OK);
  uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r));
  const size_t stride = gimg_raster_stride_bytes(r);
  uint32_t v = seed * 2654435761u + 1u;
  for (uint32_t y = 0; y < h; y++) {
    for (uint32_t x = 0; x < w; x++) {
      uint8_t * p = px + y * stride + x * 4u;
      v = v * 1103515245u + 12345u;
      p[0] = (uint8_t)(v >> 16);
      p[1] = (uint8_t)(x * 7u + y * 3u);
      p[2] = (uint8_t)(v >> 24);
      p[3] = 255;
    }
  }
  return r;
}

Bytes save(GIMG_Raster * r, const char * format, const GIMG_Save_Options * o) {
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_create(&doc), GIMG_OK);
  EXPECT_EQ(gimg_doc_set_item_count(doc, 1), GIMG_OK);
  EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, 0), r));
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Report report;
  gimg_save_report_default(&report);
  EXPECT_EQ(gimg_doc_save(doc, out, format, o, &report), GIMG_OK) << format;
  const void * p = nullptr;
  size_t n = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &p, &n));
  Bytes b(static_cast<const uint8_t *>(p), static_cast<const uint8_t *>(p) + n);
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
  return b;
}

/** One load: its result, whether a document came back, and its list. */
struct Load {
  GIMG_Result r = GIMG_ERR_INTERNAL;
  bool doc = false;
  std::vector<GIMG_Diagnostic> diags;
};

/** Load @p file with @p strict, into a list holding one entry already when
 * @p list, into none otherwise. */
Load load(const Bytes & file, uint8_t strict, bool list = true) {
  Load out;
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Load_Options o;
  gimg_load_options_default(&o);
  o.strict = strict;
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  EXPECT_EQ(gimg_diagnostics_append(&d, "caller", 7u, 9u, GIMG_DIAG_WARNING,
                "already there"),
      GIMG_OK);
  GIMG_Doc * doc = nullptr;
  out.r = gimg_doc_load(s, &o, list ? &d : nullptr, &doc);
  out.doc = doc != nullptr;
  if (list) {
    EXPECT_GE(d.count, 1u);
    EXPECT_STREQ(d.items[0].codec_name, "caller") << "the caller's entry";
    for (size_t i = 1; i < d.count; i++) {
      out.diags.push_back(d.items[i]);
    }
  }
  gimg_diagnostics_destroy(&d);
  if (doc) {
    gimg_doc_destroy(doc);
  }
  gimg_stream_destroy(s);
  return out;
}

/** The strict contract for a file whose load recovers: default succeeds and
 * warns; strict refuses with one error that is the first warning; strict with
 * no list refuses too. */
void expect_strict_refuses(const Bytes & file, const char * what) {
  SCOPED_TRACE(what);
  const Load lenient = load(file, 0);
  ASSERT_EQ(lenient.r, GIMG_OK);
  ASSERT_TRUE(lenient.doc);
  ASSERT_FALSE(lenient.diags.empty()) << "the case is not a recovery";
  for (const GIMG_Diagnostic & g : lenient.diags) {
    EXPECT_EQ(g.severity, GIMG_DIAG_WARNING);
  }
  const Load strict = load(file, 1);
  EXPECT_EQ(strict.r, GIMG_ERR_CORRUPT) << "strict was not honoured";
  EXPECT_FALSE(strict.doc);
  ASSERT_EQ(strict.diags.size(), 1u);
  const GIMG_Diagnostic & first = lenient.diags[0];
  EXPECT_EQ(strict.diags[0].severity, GIMG_DIAG_ERROR);
  EXPECT_STREQ(strict.diags[0].codec_name, first.codec_name);
  EXPECT_EQ(strict.diags[0].offset, first.offset);
  EXPECT_EQ(strict.diags[0].chunk_or_tag_id, first.chunk_or_tag_id);
  EXPECT_EQ(strict.diags[0].item_index, first.item_index);
  EXPECT_STREQ(
      strict.diags[0].recommended_action, first.recommended_action);
  const Load bare = load(file, 1, false);
  EXPECT_EQ(bare.r, GIMG_ERR_CORRUPT) << "strict needs no list to refuse";
  EXPECT_FALSE(bare.doc);
}

void expect_strict_passes(const Bytes & file, const char * what) {
  SCOPED_TRACE(what);
  const Load l = load(file, 1);
  EXPECT_EQ(l.r, GIMG_OK);
  EXPECT_TRUE(l.doc);
  EXPECT_TRUE(l.diags.empty());
}

/** A JPEG from this library: baseline, or progressive with refinement. */
Bytes jpeg(uint32_t w, uint32_t h, bool progressive) {
  GIMG_Save_Options o;
  gimg_save_options_default(&o);
  o.jpeg_quality = 90;
  o.jpeg_progressive = progressive ? 1u : 0u;
  return save(rgba(w, h, 3), "jpeg", &o);
}

struct Decoded {
  GIMG_Result r = GIMG_ERR_INTERNAL;
  Bytes px;
  std::vector<GIMG_Diagnostic> diags;
};

Decoded decode(const Bytes & file, uint8_t strict) {
  Decoded out;
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_load(s, nullptr, nullptr, &doc), GIMG_OK);
  if (!doc) {
    gimg_stream_destroy(s);
    return out;
  }
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  GIMG_Decode_Options o;
  gimg_decode_options_default(&o);
  o.strict = strict;
  o.diagnostics = &d;
  GIMG_Raster * r = nullptr;
  out.r = gimg_item_decode(gimg_doc_item(doc, 0), &o, &r);
  if (r) {
    const uint8_t * p = static_cast<const uint8_t *>(gimg_raster_pixels(r));
    out.px.assign(p, p + gimg_raster_stride_bytes(r) * gimg_raster_height(r));
    gimg_raster_destroy(r);
  }
  for (size_t i = 0; i < d.count; i++) {
    out.diags.push_back(d.items[i]);
  }
  gimg_diagnostics_destroy(&d);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
  return out;
}

const char kLeftOver[] =
    "entropy-coded data is left after the scan's last block; it was not "
    "decoded";

} // namespace

// ---------------------------------------------------------------------------
// GIMG_Load_Options.strict
// ---------------------------------------------------------------------------

TEST(StrictLoad, AValuePastOneIsRefused) {
  const Load l = load(gif_1x1(true), 2);
  EXPECT_EQ(l.r, GIMG_ERR_INVALID);
  EXPECT_FALSE(l.doc);
  EXPECT_TRUE(l.diags.empty());
}

TEST(StrictLoad, UndamagedFilesLoadUnderStrict) {
  expect_strict_passes(gif_1x1(true), "gif");
  expect_strict_passes(png_rgb({}), "png");
  expect_strict_passes(jpeg(16, 16, false), "jpeg");
}

TEST(StrictLoad, AGifWithoutItsTrailerIsRefused) {
  expect_strict_refuses(gif_1x1(false), "gif");
}

TEST(StrictLoad, OnlyThePngsFirstRecoveryIsReported) {
  // A bKGD of the wrong size for the colour type, then a pHYs naming unit
  // 5: two load recoveries, and strict keeps the first.
  const Bytes file = png_rgb(
      {{"bKGD", {0, 1}}, {"pHYs", {0, 0, 0, 1, 0, 0, 0, 2, 5}}});
  const Load lenient = load(file, 0);
  ASSERT_EQ(lenient.diags.size(), 2u);
  expect_strict_refuses(file, "png");
}

TEST(StrictLoad, AJpegWithBytesBeforeAMarkerIsRefused) {
  Bytes f = jpeg(16, 16, false);
  ASSERT_EQ(f[2], 0xFFu);
  ASSERT_EQ(f[3], 0xE0u);
  const size_t after_app0 = 4u + (((size_t)f[4] << 8) | f[5]);
  f.insert(f.begin() + (long)after_app0, {0x12, 0x34});
  expect_strict_refuses(f, "jpeg");
}

TEST(StrictLoad, ATiffWithAZeroDenominatorIsRefused) {
  // A 1x1 grayscale TIFF whose XResolution is 72/0.
  struct E {
    uint16_t tag, type;
    uint32_t value;
  };
  const uint32_t n = 10;
  const uint32_t data = 8 + 2 + n * 12 + 4;
  const E e[n] = {{256, 3, 1}, {257, 3, 1}, {258, 3, 8}, {259, 3, 1},
      {262, 3, 1}, {273, 4, data + 16}, {278, 3, 1}, {279, 4, 1},
      {282, 5, data}, {283, 5, data + 8}};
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
  le32(b, 72);
  le32(b, 0);
  le32(b, 72);
  le32(b, 1);
  b.push_back(0x80);
  expect_strict_refuses(b, "tiff");
}

// ---------------------------------------------------------------------------
// A resolution or pixel aspect ratio the file states and the loader cannot
// use: a zero term, a unit the format does not define, a negative field, one
// axis without the other. Each was dropped without a word until 2026-11-29
// (a PNG pHYs of unit 0 with a zero term, a JFIF density of zero or units
// past 2, a TIFF resolution of zero, a ResolutionUnit past 3 or one of the
// two resolutions alone, a BMP's negative or one-axis biXPelsPerMeter), or
// became a resolution with that axis at 0. Each is now a load warning that
// strict refuses, and the document states neither.
// ---------------------------------------------------------------------------

namespace {

/** What a lenient load of @p file left in the document. */
struct Stated {
  bool loaded = false;
  bool has_dpi = false;
  uint32_t dpi_x = 0, dpi_y = 0;
  bool has_aspect = false;
  uint32_t aspect_num = 0, aspect_den = 0;
};

Stated stated(const Bytes & file) {
  Stated out;
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  if (gimg_doc_load(s, nullptr, nullptr, &doc) == GIMG_OK && doc) {
    out.loaded = true;
    const GIMG_Meta_Common * m = gimg_doc_meta_common(doc);
    if (m && gimg_meta_common_dpi(m, &out.dpi_x, &out.dpi_y) == GIMG_OK) {
      out.has_dpi = out.dpi_x != 0u || out.dpi_y != 0u;
    }
    out.has_aspect = gimg_doc_pixel_aspect_ratio(
                         doc, &out.aspect_num, &out.aspect_den) != 0;
    gimg_doc_destroy(doc);
  }
  gimg_stream_destroy(s);
  return out;
}

/** The contract for a file whose resolution cannot be used: strict refuses
 *  it with the one warning, and a lenient load states neither a resolution
 *  nor a ratio. */
void expect_unusable(const Bytes & file, const char * codec, const char * what) {
  SCOPED_TRACE(what);
  expect_strict_refuses(file, codec);
  const Load lenient = load(file, 0);
  ASSERT_EQ(lenient.diags.size(), 1u) << "one warning, for the resolution";
  EXPECT_STREQ(lenient.diags[0].codec_name, codec);
  const Stated st = stated(file);
  ASSERT_TRUE(st.loaded);
  EXPECT_FALSE(st.has_dpi) << st.dpi_x << " x " << st.dpi_y;
  EXPECT_FALSE(st.has_aspect) << st.aspect_num << ":" << st.aspect_den;
}

Bytes phys(uint32_t x, uint32_t y, uint8_t unit) {
  Bytes b;
  be32(b, x);
  be32(b, y);
  b.push_back(unit);
  return b;
}

/** This library's JPEG with its JFIF APP0's units and densities replaced. */
Bytes jpeg_jfif(uint8_t units, uint16_t xd, uint16_t yd) {
  Bytes f = jpeg(16, 16, false);
  EXPECT_EQ(f[3], 0xE0u);
  EXPECT_EQ(0, memcmp(&f[6], "JFIF", 5));
  f[13] = units;
  f[14] = (uint8_t)(xd >> 8);
  f[15] = (uint8_t)xd;
  f[16] = (uint8_t)(yd >> 8);
  f[17] = (uint8_t)yd;
  return f;
}

/** A 1x1 grayscale TIFF. @p x_res and @p y_res are numerators over 1, each
 *  left out when its @p with_ flag is false; @p unit is ResolutionUnit, left
 *  out when 0. */
Bytes tiff_res(bool with_x, uint32_t x_res, bool with_y, uint32_t y_res,
    uint16_t unit) {
  struct E {
    uint16_t tag, type;
    uint32_t value;
  };
  std::vector<E> e = {{256, 3, 1}, {257, 3, 1}, {258, 3, 8}, {259, 3, 1},
      {262, 3, 1}, {273, 4, 0}, {278, 3, 1}, {279, 4, 1}};
  if (with_x) {
    e.push_back({282, 5, 0});
  }
  if (with_y) {
    e.push_back({283, 5, 0});
  }
  if (unit != 0u) {
    e.push_back({296, 3, unit});
  }
  const uint32_t n = (uint32_t)e.size();
  const uint32_t data = 8 + 2 + n * 12 + 4;
  // Rationals at data and data + 8, the pixel after them.
  for (E & x : e) {
    if (x.tag == 273) {
      x.value = data + 16;
    }
    else if (x.tag == 282) {
      x.value = data;
    }
    else if (x.tag == 283) {
      x.value = data + 8;
    }
  }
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
  le32(b, x_res);
  le32(b, 1);
  le32(b, y_res);
  le32(b, 1);
  b.push_back(0x80);
  return b;
}

/** A 1x1 24-bit BMP with the given biXPelsPerMeter and biYPelsPerMeter. */
Bytes bmp_ppm(int32_t x_ppm, int32_t y_ppm) {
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
  le32(b, (uint32_t)x_ppm);
  le32(b, (uint32_t)y_ppm);
  le32(b, 0);
  le32(b, 0);
  b.insert(b.end(), {30, 20, 10, 0});
  return b;
}

} // namespace

TEST(UnusableResolution, APngPhysWithAZeroTermIsReported) {
  expect_unusable(png_rgb({{"pHYs", phys(0, 3, 0)}}), "png", "unit 0, x 0");
  expect_unusable(png_rgb({{"pHYs", phys(3, 0, 0)}}), "png", "unit 0, y 0");
  expect_unusable(png_rgb({{"pHYs", phys(0, 0, 0)}}), "png", "unit 0, both 0");
  expect_unusable(png_rgb({{"pHYs", phys(0, 2835, 1)}}), "png", "unit 1, x 0");
  expect_unusable(png_rgb({{"pHYs", phys(2835, 0, 1)}}), "png", "unit 1, y 0");
}

TEST(UnusableResolution, AJfifDensityOfZeroOrAnUndefinedUnitIsReported) {
  expect_unusable(jpeg_jfif(0, 0, 1), "jpeg", "units 0, x 0");
  expect_unusable(jpeg_jfif(0, 0, 0), "jpeg", "units 0, both 0");
  expect_unusable(jpeg_jfif(1, 72, 0), "jpeg", "units 1, y 0");
  expect_unusable(jpeg_jfif(2, 0, 28), "jpeg", "units 2, x 0");
  expect_unusable(jpeg_jfif(3, 72, 72), "jpeg", "units 3");
  expect_unusable(jpeg_jfif(255, 1, 2), "jpeg", "units 255");
}

TEST(UnusableResolution, ATiffResolutionOfZeroOrHalfOrAnUndefinedUnitIsReported) {
  expect_unusable(tiff_res(true, 0, true, 72, 2), "tiff", "inches, x 0");
  expect_unusable(tiff_res(true, 72, true, 0, 3), "tiff", "centimetres, y 0");
  expect_unusable(tiff_res(true, 0, true, 2, 1), "tiff", "unit 1, x 0");
  expect_unusable(tiff_res(true, 72, true, 72, 4), "tiff", "unit 4");
  expect_unusable(tiff_res(true, 1, true, 2, 9), "tiff", "unit 9, a ratio");
  expect_unusable(tiff_res(true, 72, false, 0, 2), "tiff", "x alone");
  expect_unusable(tiff_res(false, 0, true, 72, 0), "tiff", "y alone, unit absent");
}

TEST(UnusableResolution, ABmpNegativeOrOneAxisResolutionIsReported) {
  expect_unusable(bmp_ppm(-2835, 2835), "bmp", "x negative");
  expect_unusable(bmp_ppm(2835, -1), "bmp", "y negative");
  expect_unusable(bmp_ppm(2835, 0), "bmp", "x alone");
  expect_unusable(bmp_ppm(0, 2835), "bmp", "y alone");
}

TEST(UnusableResolution, EveryUsableOneLoadsUnderStrictAndIsKept) {
  // The controls: the same builders, stating something usable, load under
  // strict without a word and give the value - so the rows above fail on
  // what they vary and not on the file around it.
  struct Case {
    Bytes file;
    const char * codec;
    bool dpi;
    uint32_t a, b;
  };
  const Case cases[] = {
      {png_rgb({{"pHYs", phys(1, 2, 0)}}), "png", false, 2, 1},
      {png_rgb({{"pHYs", phys(2835, 5670, 1)}}), "png", true, 72, 144},
      {png_rgb({}), "png", false, 0, 0},
      {jpeg_jfif(0, 1, 2), "jpeg", false, 2, 1},
      {jpeg_jfif(0, 1, 1), "jpeg", false, 0, 0},
      {jpeg_jfif(1, 72, 96), "jpeg", true, 72, 96},
      {jpeg_jfif(2, 28, 28), "jpeg", true, 71, 71},
      {tiff_res(true, 72, true, 96, 2), "tiff", true, 72, 96},
      {tiff_res(true, 72, true, 72, 0), "tiff", true, 72, 72},
      {tiff_res(true, 1, true, 2, 1), "tiff", false, 2, 1},
      {tiff_res(false, 0, false, 0, 2), "tiff", false, 0, 0},
      {bmp_ppm(2835, 5670), "bmp", true, 72, 144},
      {bmp_ppm(0, 0), "bmp", false, 0, 0},
  };
  size_t i = 0;
  for (const Case & c : cases) {
    SCOPED_TRACE(std::string(c.codec) + " case " + std::to_string(i++));
    expect_strict_passes(c.file, c.codec);
    const Stated st = stated(c.file);
    ASSERT_TRUE(st.loaded);
    if (c.dpi) {
      EXPECT_TRUE(st.has_dpi);
      EXPECT_EQ(st.dpi_x, c.a);
      EXPECT_EQ(st.dpi_y, c.b);
      EXPECT_FALSE(st.has_aspect);
    }
    else if (c.a != 0u) {
      EXPECT_FALSE(st.has_dpi);
      ASSERT_TRUE(st.has_aspect);
      EXPECT_EQ(st.aspect_num, c.a);
      EXPECT_EQ(st.aspect_den, c.b);
    }
    else {
      EXPECT_FALSE(st.has_dpi);
      EXPECT_FALSE(st.has_aspect);
    }
  }
}

// ---------------------------------------------------------------------------
// JPEG: data left after a scan's last block
// ---------------------------------------------------------------------------

TEST(JpegLeftOver, DataAfterTheLastBlockIsReportedAndStrictRefusesIt) {
  for (bool progressive : {false, true}) {
    SCOPED_TRACE(progressive ? "progressive" : "baseline");
    const Bytes whole = jpeg(24, 16, progressive);
    ASSERT_GE(whole.size(), 4u);
    ASSERT_EQ(whole[whole.size() - 2], 0xFFu);
    ASSERT_EQ(whole[whole.size() - 1], 0xD9u);
    const Decoded clean = decode(whole, 0);
    ASSERT_EQ(clean.r, GIMG_OK);
    EXPECT_TRUE(clean.diags.empty()) << "the control: the encoder's own "
                                        "scans end with their last block";
    const size_t eoi = whole.size() - 2;
    Bytes f = whole;
    f.insert(f.begin() + (long)eoi, {0x5A, 0xA5, 0x00});
    const Decoded d = decode(f, 0);
    ASSERT_EQ(d.r, GIMG_OK);
    EXPECT_EQ(d.px, clean.px) << "the extra bytes are not decoded";
    ASSERT_EQ(d.diags.size(), 1u) << "left-over data used to go unreported";
    EXPECT_EQ(d.diags[0].severity, GIMG_DIAG_WARNING);
    EXPECT_STREQ(d.diags[0].codec_name, "jpeg");
    EXPECT_EQ(d.diags[0].chunk_or_tag_id, 0xDAu);
    EXPECT_EQ(d.diags[0].offset, eoi) << "where the data left over starts";
    EXPECT_STREQ(d.diags[0].recommended_action, kLeftOver);
    const Decoded s = decode(f, 1);
    EXPECT_EQ(s.r, GIMG_ERR_CORRUPT);
    EXPECT_TRUE(s.px.empty());
    ASSERT_EQ(s.diags.size(), 1u);
    EXPECT_EQ(s.diags[0].severity, GIMG_DIAG_ERROR);
  }
}

// ---------------------------------------------------------------------------
// JPEG: a refinement scan's EOB-run length cut short in the last block
// ---------------------------------------------------------------------------

TEST(JpegRefineEobRun, AnEobRunCutShortInTheLastBlockIsRecovered) {
  // One code, eight bits long: 0x00 is symbol 0x10, an EOB run whose length
  // takes one more bit (T.81 G.1.2.3).  The data is that one byte.
  Bytes dht = {0x10, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0x10};
  gimg_jpeg_huff_table_t tbl;
  std::memset(&tbl, 0, sizeof(tbl));
  ASSERT_EQ(jpeg_build_huff_table(dht.data(), dht.size(), &tbl), 0);
  const unsigned char data[1] = {0x00};
  for (int last : {0, 1}) {
    gimg_jpeg_bitstream_t bs;
    jpeg_bitstream_init(&bs, data, sizeof(data));
    int16_t block[64] = {0};
    unsigned int eobrun = 0;
    const GIMG_Result r = jpeg_decode_block_progressive_ac_refine(
        &bs, &tbl, block, 1, 63, 0, &eobrun, last);
    if (!last) {
      EXPECT_EQ(r, GIMG_ERR_CORRUPT) << "short of a block that is not last";
      continue;
    }
    EXPECT_EQ(r, GIMG_OK) << "the last block's tolerance used to stop here";
    EXPECT_EQ(bs.ran_short, 1);
    for (int k = 0; k < 64; k++) {
      EXPECT_EQ(block[k], 0);
    }
    // Reported as the other last-block shortfalls are, and refused under
    // strict.
    gimg_jpeg_scan_t scan;
    std::memset(&scan, 0, sizeof(scan));
    scan.data_size = sizeof(data);
    scan.file_offset = 100u;
    scan.file_end = 101u;
    scan.file_index = 2u;
    GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
    GIMG_Decode_Options o;
    gimg_decode_options_default(&o);
    o.diagnostics = &d;
    EXPECT_EQ(jpeg_report_scan(&o, &scan, &bs, nullptr), GIMG_OK);
    ASSERT_EQ(d.count, 1u);
    EXPECT_EQ(d.items[0].severity, GIMG_DIAG_WARNING);
    EXPECT_EQ(d.items[0].part_index, 2u);
    EXPECT_EQ(d.items[0].offset, 101u);
    EXPECT_STREQ(d.items[0].recommended_action,
        "the scan's entropy-coded data ends inside its last block; the rest "
        "of that block was decoded as zero");
    o.strict = 1;
    EXPECT_EQ(jpeg_report_scan(&o, &scan, &bs, nullptr), GIMG_ERR_CORRUPT);
    gimg_diagnostics_destroy(&d);
  }
}

// ---------------------------------------------------------------------------
// VP8: a partition shorter than its two warm-up bytes
// ---------------------------------------------------------------------------

namespace {

/** A lossy WebP of a @p w x @p h gradient, as its VP8 payload.  A smooth
 * picture asks little of its token partition once that holds only zeros,
 * which is what puts the bytes it wants (N below) in reach of the warm-up. */
Bytes vp8_payload(uint32_t w, uint32_t h) {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create(
                w, h, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0, &r),
      GIMG_OK);
  uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r));
  const size_t stride = gimg_raster_stride_bytes(r);
  for (uint32_t y = 0; y < h; y++) {
    for (uint32_t x = 0; x < w; x++) {
      uint8_t * q = px + y * stride + x * 4u;
      q[0] = (uint8_t)(x * 8u);
      q[1] = (uint8_t)(y * 8u);
      q[2] = 64u;
      q[3] = 255u;
    }
  }
  GIMG_Save_Options o;
  gimg_save_options_default(&o);
  o.webp_lossless = GIMG_WEBP_COMPRESS_LOSSY;
  const Bytes file = save(r, "webp", &o);
  size_t pos = 12;
  while (pos + 8 <= file.size()) {
    const uint32_t size = get_le32(file, pos + 4);
    if (std::memcmp(&file[pos], "VP8 ", 4) == 0) {
      return Bytes(
          file.begin() + (long)pos + 8, file.begin() + (long)(pos + 8 + size));
    }
    pos += 8 + size + (size & 1u);
  }
  return Bytes();
}

Bytes riff_vp8(const Bytes & payload) {
  Bytes b = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'E', 'B', 'P', 'V', 'P',
      '8', ' '};
  le32(b, (uint32_t)payload.size());
  b.insert(b.end(), payload.begin(), payload.end());
  if (payload.size() & 1u) {
    b.push_back(0);
  }
  const uint32_t riff = (uint32_t)(b.size() - 8u);
  b[4] = (uint8_t)riff;
  b[5] = (uint8_t)(riff >> 8);
  b[6] = (uint8_t)(riff >> 16);
  b[7] = (uint8_t)(riff >> 24);
  return b;
}

enum Verdict { CLEAN, DRY, REFUSED };

} // namespace

TEST(Vp8WarmUp, APartitionShorterThanTwoBytesCountsWhatItLacks) {
  // Each variant keeps the frame header and first partition and replaces the
  // one token partition with k zero bytes.  The decoder reads the same bits
  // whichever way the zeros arrive - present, supplied by the warm-up of a
  // partition under two bytes, or read past the end - so it wants the same
  // number of bytes N in every variant, and what it lacks is N - k.  The
  // verdict is therefore a function of N - k alone: no warning from k = N,
  // a dry partition within the allowance of two for N - 2 <= k < N, refused
  // below that - k = 0 and k = 1, whose missing bytes partly come from the
  // warm-up, included.  Before the warm-up's bytes counted, k = 0 was refused
  // only past N = 4 and k = 1 only past N = 3.  (Measured: 32 x 32, 48 x 32
  // and 80 x 32 want N = 3, and 64 x 32 wants 4.)
  int discriminating = 0;
  int sizes = 0;
  for (uint32_t i = 0; i < 32; i++) {
    const uint32_t w = 16u * (1u + i / 2u), h = (i & 1u) ? 32u : 16u;
    const Bytes p = vp8_payload(w, h);
    ASSERT_GE(p.size(), 10u);
    ASSERT_TRUE((p[0] & 1u) == 0u) << "a key frame";
    const uint32_t first = ((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                               ((uint32_t)p[2] << 16)) >> 5;
    const size_t tokens = 10u + first;
    ASSERT_LE(tokens, p.size());
    std::vector<Verdict> v;
    std::vector<Bytes> pixels;
    int clean_at = -1;
    for (size_t k = 0; k <= 40 && clean_at < 0; k++) {
      Bytes q(p.begin(), p.begin() + (long)tokens);
      q.insert(q.end(), k, 0);
      const Decoded d = decode(riff_vp8(q), 0);
      if (d.r != GIMG_OK) {
        EXPECT_EQ(d.r, GIMG_ERR_CORRUPT) << w << "x" << h << " k " << k;
        v.push_back(REFUSED);
      }
      else {
        EXPECT_LE(d.diags.size(), 1u);
        v.push_back(d.diags.empty() ? CLEAN : DRY);
        if (d.diags.empty()) {
          clean_at = (int)k;
        }
      }
      pixels.push_back(d.px);
    }
    if (clean_at < 0) {
      continue; // Wants more than 40 bytes: not a short partition.
    }
    sizes++;
    const int n = clean_at;
    for (int k = 0; k < n; k++) {
      const Verdict want = (k >= n - 2) ? DRY : REFUSED;
      EXPECT_EQ(v[(size_t)k], want)
          << w << "x" << h << ": N " << n << ", k " << k;
      if (want == DRY) {
        EXPECT_EQ(pixels[(size_t)k], pixels[(size_t)n]) << w << "x" << h;
      }
    }
    if (n == 3 || n == 4) {
      discriminating++;
    }
  }
  EXPECT_GT(sizes, 0);
  EXPECT_GT(discriminating, 0)
      << "no size wanted three or four bytes of its token partition, so the "
         "case the warm-up decides was not reached";
}

// ---------------------------------------------------------------------------
// PNG: colour chunks that left the image untagged without a word
// ---------------------------------------------------------------------------

namespace {

GIMG_Result decode_png_color(const Bytes & file, uint8_t strict,
    const GIMG_Limits * limits, std::vector<GIMG_Diagnostic> * diags,
    GCOL_Color_Info * color) {
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_load(s, nullptr, nullptr, &doc), GIMG_OK);
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  GIMG_Decode_Options o;
  gimg_decode_options_default(&o);
  o.strict = strict;
  o.diagnostics = &d;
  o.limits = limits;
  GIMG_Raster * r = nullptr;
  const GIMG_Result res = gimg_item_decode(gimg_doc_item(doc, 0), &o, &r);
  if (r) {
    if (color) {
      *color = *gimg_raster_color_info_const(r);
    }
    gimg_raster_destroy(r);
  }
  for (size_t i = 0; i < d.count; i++) {
    diags->push_back(d.items[i]);
  }
  gimg_diagnostics_destroy(&d);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
  return res;
}

} // namespace

TEST(PngColorRecoveries, ACicpTheColourLibraryCannotDescribeIsReported) {
  const char * said =
      "cICP names colour primaries or a transfer function this library has "
      "no description for; that part of the image's colour description is "
      "left unsaid";
  struct Case {
    uint8_t primaries, transfer;
    bool reported, primaries_kept, transfer_kept;
  } cases[] = {
      {1, 13, false, true, true},  // sRGB: the control.
      {2, 2, false, false, false}, // Unspecified twice: the file says nothing.
      {1, 2, false, true, false},  // Transfer unspecified.
      {4, 7, false, true, true},   // BT.470 M, SMPTE 240M: both described.
      {3, 13, true, false, true},  // Reserved primaries: no description.
      {1, 3, true, true, false},   // Reserved transfer: no description.
      {0, 19, true, false, false}, // Neither: the image comes out untagged.
  };
  for (const Case & c : cases) {
    SCOPED_TRACE(std::to_string(c.primaries) + "/" + std::to_string(c.transfer));
    const Bytes file = png_rgb({{"cICP", {c.primaries, c.transfer, 0, 1}}});
    std::vector<GIMG_Diagnostic> diags;
    GCOL_Color_Info color;
    ASSERT_EQ(decode_png_color(file, 0, nullptr, &diags, &color), GIMG_OK);
    EXPECT_EQ(color.primaries_stated, c.primaries_kept);
    EXPECT_EQ(color.transfer != GCOL_TRANSFER_UNKNOWN, c.transfer_kept);
    if (!c.reported) {
      EXPECT_TRUE(diags.empty());
      continue;
    }
    ASSERT_EQ(diags.size(), 1u) << "this used to say nothing";
    EXPECT_STREQ(diags[0].recommended_action, said);
    EXPECT_EQ(diags[0].chunk_or_tag_id, 0x63494350u); // 'cICP'
    EXPECT_EQ(diags[0].offset, 33u) << "the chunk, after the IHDR";
    // A code point reserved for future use (H.273) is a valid file the
    // library has no description for: refused as unsupported, not damaged.
    EXPECT_EQ(diags[0].cause, GIMG_DIAG_CAUSE_UNREPRESENTABLE);
    std::vector<GIMG_Diagnostic> strict;
    EXPECT_EQ(decode_png_color(file, 1, nullptr, &strict, nullptr),
        GIMG_ERR_UNSUPPORTED);
    ASSERT_EQ(strict.size(), 1u);
    EXPECT_EQ(strict[0].severity, GIMG_DIAG_ERROR);
    EXPECT_EQ(strict[0].cause, GIMG_DIAG_CAUSE_UNREPRESENTABLE);
  }
}

TEST(PngColorRecoveries, AnIccpWithNoMemoryToInflateIntoIsReported) {
  // A profile that inflates to more than max_memory leaves the decoder no room
  // for it: the image comes out untagged, as for a profile that does not
  // inflate, and says so.  (This used to be reached by any profile at all,
  // because the decoder took the whole four-mebibyte metadata cap before it
  // knew the profile's size; it grows the buffer with the profile now, so it
  // takes a profile that really is too big.)
  // A real profile, padded: the decode leaves out bytes that are not one.
  const Bytes profile = test_icc_profile((size_t)3 << 20);
  Bytes z(profile.size() / 2u + 1024u);
  size_t zn = 0;
  ASSERT_EQ(gcomp_encode_buffer(gcomp_registry_default(), "zlib", nullptr,
                profile.data(), profile.size(), z.data(), z.size(), &zn),
      GCOMP_OK);
  z.resize(zn);
  // Byte by byte: GCC 16 reads a range insert into a vector this size as an
  // overrun (-Warray-bounds), which it is not.
  Bytes iccp = {'p', 0, 0};
  for (uint8_t b : z) {
    iccp.push_back(b);
  }
  const Bytes file = png_rgb({{"iCCP", iccp}});
  GIMG_Limits limits;
  gimg_limits_default(&limits);
  limits.max_memory = 1u << 20;
  limits.max_metadata_size = 0; // The built-in guard, four mebibytes.
  std::vector<GIMG_Diagnostic> diags;
  GCOL_Color_Info color;
  ASSERT_EQ(decode_png_color(file, 0, &limits, &diags, &color), GIMG_OK);
  EXPECT_EQ(color.icc_size, 0u);
  ASSERT_EQ(diags.size(), 1u) << "this used to say nothing";
  EXPECT_STREQ(diags[0].recommended_action,
      "no memory to inflate the iCCP profile into; the image is left without "
      "a colour description");
  EXPECT_EQ(diags[0].chunk_or_tag_id, 0x69434350u); // 'iCCP'
  // Strict refuses it; the cause of the refusal is the memory cap, which is
  // what the decode reports for any allocation max_memory refused.
  std::vector<GIMG_Diagnostic> strict;
  EXPECT_EQ(decode_png_color(file, 1, &limits, &strict, nullptr),
      GIMG_ERR_LIMIT);
  ASSERT_FALSE(strict.empty());
  EXPECT_EQ(strict[0].severity, GIMG_DIAG_ERROR);
  // The control: with the room to inflate, the profile is there.
  std::vector<GIMG_Diagnostic> roomy;
  ASSERT_EQ(decode_png_color(file, 0, nullptr, &roomy, &color), GIMG_OK);
  EXPECT_TRUE(roomy.empty());
  EXPECT_EQ(color.icc_size, profile.size());
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
