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
 * A save to a format with no alpha channel says so when there is alpha to lose.
 *
 * JPEG stores color samples only, so a picture with a see-through pixel loses
 * its transparency in the save, and the save used to return GIMG_OK with
 * nothing in the report to show for it.  Now the report names it ("Alpha
 * dropped: ...") - and only when some pixel is not fully opaque, because a
 * raster that merely has the channel loses nothing.
 *
 * What is held here: the exact sentence and the codec; the boundary of
 * "opaque" at every depth (one pixel in a large picture, 254 of 255, 4094 of
 * 4095, 65534 of 65535, alpha 0); that the save's result and bytes are what
 * they were without a report; that no metadata policy silences it; that a
 * premultiplied raster is judged by its alpha; that the first item is the one
 * judged; the BMP writer's BI_JPEG wrapper (which is a JPEG) against its plain
 * and BI_PNG forms (which keep alpha); and that every other writer that
 * stores alpha says nothing and keeps the alpha it was given, which is what
 * makes the warning mean something.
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
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

const char * const JPEG_SENTENCE =
    "Alpha dropped: the JPEG format has no alpha channel, so the picture's "
    "transparency is not stored and every pixel keeps its color samples as "
    "they are; composite the picture over a background with "
    "gimg_ops_composite before saving it";

const char * const BMP_SENTENCE =
    "Alpha dropped: the BMP writer's BI_JPEG payload is a JPEG, which has no "
    "alpha channel, so the picture's transparency is not stored and every "
    "pixel keeps its color samples as they are; write the BMP without the "
    "wrapper, or composite the picture over a background with "
    "gimg_ops_composite before saving it";

struct Saved {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  Bytes bytes;
  std::vector<std::string> messages;
  std::vector<std::string> codecs;
  std::vector<GIMG_Diag_Severity> severities;
  size_t alpha_count() const {
    size_t n = 0;
    for (const std::string & m : messages) {
      if (m.rfind("Alpha dropped", 0) == 0) {
        n++;
      }
    }
    return n;
  }
};

Saved save(const GIMG_Doc * doc, const char * format, bool with_diagnostics,
    GIMG_Meta_Policy policy = GIMG_META_PRESERVE_ALL,
    const GIMG_Save_Options * base = nullptr) {
  Saved s;
  GIMG_Save_Options opts;
  gimg_save_options_default(&opts);
  if (base) {
    opts = *base;
  }
  opts.metadata_policy = policy;
  GIMG_Save_Report report;
  gimg_save_report_default(&report);
  GIMG_Diagnostics diag = GIMG_DIAGNOSTICS_INIT;
  if (with_diagnostics) {
    report.diagnostics = &diag;
  }
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  s.result = gimg_doc_save(doc, out, format, &opts, &report);
  if (s.result == GIMG_OK) {
    const void * p = nullptr;
    size_t n = 0;
    EXPECT_EQ(gimg_stream_output_buffer(out, &p, &n), GIMG_OK);
    s.bytes.assign(static_cast<const uint8_t *>(p),
        static_cast<const uint8_t *>(p) + n);
  }
  gimg_stream_destroy(out);
  for (size_t i = 0; i < diag.count; i++) {
    s.messages.push_back(diag.items[i].recommended_action);
    s.codecs.push_back(diag.items[i].codec_name);
    s.severities.push_back(diag.items[i].severity);
  }
  gimg_diagnostics_destroy(&diag);
  return s;
}

/** A raster of @p fmt whose samples are @p color and whose alpha is @p alpha,
 * made by @p fill so that the 16- and 12-bit forms are written in one place. */
GIMG_Raster * make_raster(uint32_t w, uint32_t h, const GIMG_Pixel_Format & fmt,
    uint32_t alpha_full, uint32_t alpha) {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(
      gimg_raster_create(w, h, &fmt, GIMG_RASTER_OWNED, nullptr, 0, &r),
      GIMG_OK);
  const size_t stride = gimg_raster_stride_bytes(r);
  uint8_t * base = static_cast<uint8_t *>(gimg_raster_pixels(r));
  const bool wide = fmt.bits_per_channel[0] != 8;
  for (uint32_t y = 0; y < h; y++) {
    for (uint32_t x = 0; x < w; x++) {
      const uint32_t c[4] = {(x * 7u + 20u) & 0xFFu, (y * 5u + 40u) & 0xFFu,
          (x + y + 60u) & 0xFFu, alpha};
      (void)alpha_full;
      for (int k = 0; k < 4; k++) {
        if (wide) {
          uint16_t v = static_cast<uint16_t>(k == 3 ? c[k] : c[k] << 4);
          std::memcpy(base + y * stride + (x * 4u + k) * 2u, &v, 2);
        }
        else {
          base[y * stride + x * 4u + k] = static_cast<uint8_t>(c[k]);
        }
      }
    }
  }
  return r;
}

/** Set pixel (x, y)'s alpha to @p alpha. */
void set_alpha(GIMG_Raster * r, uint32_t x, uint32_t y, uint32_t alpha) {
  const GIMG_Pixel_Format * f = gimg_raster_format(r);
  const size_t stride = gimg_raster_stride_bytes(r);
  uint8_t * base = static_cast<uint8_t *>(gimg_raster_pixels(r));
  if (f->bits_per_channel[0] == 8) {
    base[y * stride + x * 4u + 3u] = static_cast<uint8_t>(alpha);
  }
  else {
    uint16_t v = static_cast<uint16_t>(alpha);
    std::memcpy(base + y * stride + (x * 4u + 3u) * 2u, &v, 2);
  }
}

struct Doc {
  GIMG_Doc * doc = nullptr;
  explicit Doc(const GIMG_Raster * raster) {
    EXPECT_EQ(gimg_doc_from_raster(raster, &doc), GIMG_OK);
  }
  Doc(const Doc &) = delete;
  Doc & operator=(const Doc &) = delete;
  ~Doc() { gimg_doc_destroy(doc); }
};

/** The raster a file decodes to, or null. */
GIMG_Raster * decode(const Bytes & bytes) {
  GIMG_Stream * in = nullptr;
  if (gimg_stream_create_memory(bytes.data(), bytes.size(), &in) != GIMG_OK) {
    return nullptr;
  }
  GIMG_Doc * doc = nullptr;
  GIMG_Raster * raster = nullptr;
  if (gimg_doc_load(in, nullptr, nullptr, &doc) == GIMG_OK) {
    EXPECT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &raster),
        GIMG_OK);
  }
  if (doc) {
    gimg_doc_destroy(doc);
  }
  gimg_stream_destroy(in);
  return raster;
}

uint8_t alpha_at(const GIMG_Raster * r, uint32_t x, uint32_t y) {
  const uint8_t * base = static_cast<const uint8_t *>(gimg_raster_pixels_const(r));
  return base[y * gimg_raster_stride_bytes(r) + x * 4u + 3u];
}

// ---------------------------------------------------------------------------
// JPEG
// ---------------------------------------------------------------------------

TEST(SaveAlphaDropped, ARasterWithTransparencyIsReportedOnceAndStillSaves) {
  GIMG_Raster * r = make_raster(16, 16, GIMG_PIXEL_RGBA8, 255, 128);
  Doc d(r);
  const Saved with = save(d.doc, "jpeg", true);
  ASSERT_EQ(with.result, GIMG_OK);
  ASSERT_EQ(with.messages.size(), 1u);
  EXPECT_EQ(with.messages[0], JPEG_SENTENCE);
  EXPECT_EQ(with.codecs[0], "jpeg");
  // A warning, never an error, so no caller that treats an error as failure
  // is affected, and the file is the one a save without a report writes.
  EXPECT_EQ(with.severities[0], GIMG_DIAG_WARNING);
  const Saved without = save(d.doc, "jpeg", false);
  ASSERT_EQ(without.result, GIMG_OK);
  EXPECT_EQ(with.bytes, without.bytes);
  EXPECT_FALSE(with.bytes.empty());
  gimg_raster_destroy(r);
}

TEST(SaveAlphaDropped, AnOpaqueRasterSaysNothing) {
  GIMG_Raster * r = make_raster(64, 64, GIMG_PIXEL_RGBA8, 255, 255);
  Doc d(r);
  const Saved s = save(d.doc, "jpeg", true);
  ASSERT_EQ(s.result, GIMG_OK);
  EXPECT_TRUE(s.messages.empty());
  gimg_raster_destroy(r);
}

TEST(SaveAlphaDropped, OneNonOpaquePixelInALargePictureIsFound) {
  // First, last and a middle pixel of a picture too large for a sample to
  // find it: the scan reads every pixel.
  const uint32_t w = 777, h = 513;
  const uint32_t at[][2] = {{0, 0}, {w - 1, h - 1}, {w / 2, h / 2}, {w - 1, 0},
      {0, h - 1}};
  for (const auto & p : at) {
    SCOPED_TRACE(std::to_string(p[0]) + "," + std::to_string(p[1]));
    GIMG_Raster * r = make_raster(w, h, GIMG_PIXEL_RGBA8, 255, 255);
    set_alpha(r, p[0], p[1], 254);
    Doc d(r);
    const Saved s = save(d.doc, "jpeg", true);
    ASSERT_EQ(s.result, GIMG_OK);
    ASSERT_EQ(s.messages.size(), 1u);
    EXPECT_EQ(s.messages[0], JPEG_SENTENCE);
    gimg_raster_destroy(r);
  }
}

TEST(SaveAlphaDropped, TheBoundaryOfOpaqueAtEveryDepth) {
  struct Case {
    const char * name;
    const GIMG_Pixel_Format * fmt;
    uint32_t full;
  };
  const Case cases[] = {{"8 bits", &GIMG_PIXEL_RGBA8, 255u},
      {"12 bits", &GIMG_PIXEL_RGBA12, 4095u},
      {"16 bits", &GIMG_PIXEL_RGBA16, 65535u}};
  for (const Case & c : cases) {
    SCOPED_TRACE(c.name);
    for (uint32_t alpha : {c.full, c.full - 1u, 1u, 0u}) {
      SCOPED_TRACE(alpha);
      GIMG_Raster * r = make_raster(8, 8, *c.fmt, c.full, c.full);
      set_alpha(r, 3, 5, alpha);
      Doc d(r);
      const Saved s = save(d.doc, "jpeg", true);
      ASSERT_EQ(s.result, GIMG_OK);
      if (alpha == c.full) {
        EXPECT_TRUE(s.messages.empty());
      }
      else {
        ASSERT_EQ(s.messages.size(), 1u);
        EXPECT_EQ(s.messages[0], JPEG_SENTENCE);
      }
      gimg_raster_destroy(r);
    }
  }
}

TEST(SaveAlphaDropped, ASixteenBitAlphaIsJudgedBeforeTheWriterNarrowsIt) {
  // 65534 of 65535 rounds to 255 of 255 once the raster is narrowed, so a
  // judgment made after the conversion would call the picture opaque. It is
  // judged as given, under every route the writer has to its precision.
  GIMG_Raster * r = make_raster(8, 8, GIMG_PIXEL_RGBA16, 65535, 65535);
  set_alpha(r, 7, 7, 65534);
  Doc d(r);
  GIMG_Save_Options o;
  gimg_save_options_default(&o);
  EXPECT_EQ(save(d.doc, "jpeg", true).alpha_count(), 1u);
  o.jpeg_precision = 8;
  EXPECT_EQ(save(d.doc, "jpeg", true, GIMG_META_PRESERVE_ALL, &o).alpha_count(), 1u);
  o.jpeg_precision = 12;
  EXPECT_EQ(save(d.doc, "jpeg", true, GIMG_META_PRESERVE_ALL, &o).alpha_count(), 1u);
  gimg_save_options_default(&o);
  o.jpeg_lossless_predictor = 1;
  const Saved lossless = save(d.doc, "jpeg", true, GIMG_META_PRESERVE_ALL, &o);
  ASSERT_EQ(lossless.result, GIMG_OK);
  EXPECT_EQ(lossless.alpha_count(), 1u);
  gimg_raster_destroy(r);

  GIMG_Raster * opaque = make_raster(8, 8, GIMG_PIXEL_RGBA16, 65535, 65535);
  Doc d2(opaque);
  EXPECT_EQ(save(d2.doc, "jpeg", true).messages.size(), 0u);
  gimg_save_options_default(&o);
  o.jpeg_lossless_predictor = 1;
  EXPECT_EQ(save(d2.doc, "jpeg", true, GIMG_META_PRESERVE_ALL, &o).messages.size(), 0u);
  gimg_raster_destroy(opaque);
}

TEST(SaveAlphaDropped, EveryJpegProcessSaysIt) {
  GIMG_Raster * r = make_raster(24, 24, GIMG_PIXEL_RGBA8, 255, 0);
  Doc d(r);
  GIMG_Save_Options o;
  const char * const names[] = {"baseline", "progressive", "arithmetic",
      "lossless", "hierarchical", "non-interleaved"};
  for (int i = 0; i < 6; i++) {
    SCOPED_TRACE(names[i]);
    gimg_save_options_default(&o);
    switch (i) {
    case 1: o.jpeg_progressive = 1; break;
    case 2: o.jpeg_arithmetic = 1; break;
    case 3: o.jpeg_lossless_predictor = 1; break;
    case 4: o.jpeg_hierarchical_levels = 2; break;
    case 5: o.jpeg_non_interleaved = 1; break;
    default: break;
    }
    const Saved s = save(d.doc, "jpeg", true, GIMG_META_PRESERVE_ALL, &o);
    ASSERT_EQ(s.result, GIMG_OK);
    ASSERT_EQ(s.messages.size(), 1u);
    EXPECT_EQ(s.messages[0], JPEG_SENTENCE);
  }
  gimg_raster_destroy(r);
}

TEST(SaveAlphaDropped, NoMetadataPolicyRemovesIt) {
  GIMG_Raster * r = make_raster(8, 8, GIMG_PIXEL_RGBA8, 255, 7);
  Doc d(r);
  const GIMG_Meta_Policy policies[] = {GIMG_META_PRESERVE_ALL,
      GIMG_META_DROP_ALL, GIMG_META_STRIP_GPS, GIMG_META_NORMALIZE_EXIF,
      GIMG_META_KEEP_RAW_ONLY, GIMG_META_KEEP_COMMON_ONLY};
  for (GIMG_Meta_Policy p : policies) {
    SCOPED_TRACE(static_cast<int>(p));
    const Saved s = save(d.doc, "jpeg", true, p);
    ASSERT_EQ(s.result, GIMG_OK);
    ASSERT_EQ(s.messages.size(), 1u);
    EXPECT_EQ(s.messages[0], JPEG_SENTENCE);
  }
  gimg_raster_destroy(r);
}

TEST(SaveAlphaDropped, ThePixelsWrittenAreTheColorSamplesAsTheyAre) {
  // What the sentence promises: a fully transparent pixel keeps its color, so
  // the file shows it, and is not composited over black or white.
  GIMG_Raster * r = make_raster(8, 8, GIMG_PIXEL_RGBA8, 255, 0);
  uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r));
  const size_t stride = gimg_raster_stride_bytes(r);
  for (uint32_t y = 0; y < 8; y++) {
    for (uint32_t x = 0; x < 8; x++) {
      px[y * stride + x * 4u + 0u] = 200;
      px[y * stride + x * 4u + 1u] = 100;
      px[y * stride + x * 4u + 2u] = 50;
    }
  }
  Doc d(r);
  GIMG_Save_Options o;
  gimg_save_options_default(&o);
  o.jpeg_quality = 100;
  const Saved s = save(d.doc, "jpeg", true, GIMG_META_PRESERVE_ALL, &o);
  ASSERT_EQ(s.result, GIMG_OK);
  EXPECT_EQ(s.alpha_count(), 1u);
  GIMG_Raster * back = decode(s.bytes);
  ASSERT_NE(back, nullptr);
  const uint8_t * b = static_cast<const uint8_t *>(gimg_raster_pixels_const(back));
  const int expect[3] = {200, 100, 50};
  for (int k = 0; k < 3; k++) {
    EXPECT_NEAR(b[3 * 4 + k], expect[k], 3) << k;
  }
  EXPECT_EQ(alpha_at(back, 3, 3), 255u); // The file's pixels are opaque.
  gimg_raster_destroy(back);
  gimg_raster_destroy(r);
}

TEST(SaveAlphaDropped, PremultipliedRastersAreJudgedByTheirAlpha) {
  GIMG_Pixel_Format pre = GIMG_PIXEL_RGBA8;
  pre.alpha_form = GIMG_ALPHA_PREMULTIPLIED;
  {
    GIMG_Raster * r = make_raster(8, 8, pre, 255, 255);
    Doc d(r);
    EXPECT_TRUE(save(d.doc, "jpeg", true).messages.empty());
    gimg_raster_destroy(r);
  }
  {
    GIMG_Raster * r = make_raster(8, 8, pre, 255, 255);
    set_alpha(r, 2, 2, 254);
    Doc d(r);
    const Saved s = save(d.doc, "jpeg", true);
    ASSERT_EQ(s.result, GIMG_OK);
    ASSERT_EQ(s.messages.size(), 1u);
    EXPECT_EQ(s.messages[0], JPEG_SENTENCE);
    gimg_raster_destroy(r);
  }
  {
    GIMG_Raster * r = make_raster(8, 8, pre, 255, 0); // All clear.
    Doc d(r);
    EXPECT_EQ(save(d.doc, "jpeg", true).alpha_count(), 1u);
    gimg_raster_destroy(r);
  }
}

TEST(SaveAlphaDropped, ASignedSampleIsOpaqueOnlyAtItsLargestPositiveValue) {
  GIMG_Pixel_Format sf = GIMG_PIXEL_RGBA8;
  sf.channel_type = GIMG_CHANNEL_SNORM;
  for (int alpha : {127, 126, 0}) {
    SCOPED_TRACE(alpha);
    GIMG_Raster * r = nullptr;
    ASSERT_EQ(gimg_raster_create(4, 4, &sf, GIMG_RASTER_OWNED, nullptr, 0, &r),
        GIMG_OK);
    uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r));
    const size_t stride = gimg_raster_stride_bytes(r);
    for (uint32_t y = 0; y < 4; y++) {
      for (uint32_t x = 0; x < 4; x++) {
        px[y * stride + x * 4u + 3u] = 127;
      }
    }
    px[2 * stride + 2 * 4u + 3u] = static_cast<uint8_t>(alpha);
    Doc d(r);
    const Saved s = save(d.doc, "jpeg", true);
    ASSERT_EQ(s.result, GIMG_OK);
    EXPECT_EQ(s.alpha_count(), alpha == 127 ? 0u : 1u);
    gimg_raster_destroy(r);
  }
}

TEST(SaveAlphaDropped, RastersWithNoAlphaChannelSayNothing) {
  GIMG_Raster * gray = nullptr;
  ASSERT_EQ(gimg_raster_create(8, 8, &GIMG_PIXEL_GRAY8, GIMG_RASTER_OWNED,
                nullptr, 0, &gray),
      GIMG_OK);
  Doc g(gray);
  EXPECT_TRUE(save(g.doc, "jpeg", true).messages.empty());
  gimg_raster_destroy(gray);
  GIMG_Raster * cmyk = nullptr;
  ASSERT_EQ(gimg_raster_create(8, 8, &GIMG_PIXEL_CMYK8, GIMG_RASTER_OWNED,
                nullptr, 0, &cmyk),
      GIMG_OK);
  Doc c(cmyk);
  const Saved s = save(c.doc, "jpeg", true);
  ASSERT_EQ(s.result, GIMG_OK);
  EXPECT_EQ(s.alpha_count(), 0u);
  gimg_raster_destroy(cmyk);
}

TEST(SaveAlphaDropped, ARefusedSaveReportsNoAlphaAndTheSameResult) {
  // A 32-bit float raster is one the JPEG writer refuses; a refused save
  // appends only the error that says why.
  GIMG_Raster * r = nullptr;
  ASSERT_EQ(gimg_raster_create(4, 4, &GIMG_PIXEL_RGBAF32, GIMG_RASTER_OWNED,
                nullptr, 0, &r),
      GIMG_OK);
  Doc d(r);
  const Saved with = save(d.doc, "jpeg", true);
  const Saved without = save(d.doc, "jpeg", false);
  EXPECT_NE(with.result, GIMG_OK);
  EXPECT_EQ(with.result, without.result);
  EXPECT_EQ(with.alpha_count(), 0u);
  gimg_raster_destroy(r);
}

TEST(SaveAlphaDropped, OnlyTheItemThatIsWrittenIsJudged) {
  GIMG_Raster * clear = make_raster(8, 8, GIMG_PIXEL_RGBA8, 255, 0);
  GIMG_Raster * opaque = make_raster(8, 8, GIMG_PIXEL_RGBA8, 255, 255);
  for (int first_is_clear = 0; first_is_clear < 2; first_is_clear++) {
    SCOPED_TRACE(first_is_clear);
    GIMG_Doc * doc = nullptr;
    ASSERT_EQ(gimg_doc_create(&doc), GIMG_OK);
    ASSERT_EQ(gimg_doc_set_item_count(doc, 2), GIMG_OK);
    GIMG_Raster * a = nullptr;
    GIMG_Raster * b = nullptr;
    ASSERT_EQ(gimg_raster_copy(first_is_clear ? clear : opaque, &a), GIMG_OK);
    ASSERT_EQ(gimg_raster_copy(first_is_clear ? opaque : clear, &b), GIMG_OK);
    ASSERT_EQ(gimg_item_set_raster(gimg_doc_item(doc, 0), a), GIMG_OK);
    ASSERT_EQ(gimg_item_set_raster(gimg_doc_item(doc, 1), b), GIMG_OK);
    const Saved s = save(doc, "jpeg", true);
    ASSERT_EQ(s.result, GIMG_OK);
    // The second item is not written (it is reported under Items); alpha is
    // reported for the first only.
    EXPECT_EQ(s.alpha_count(), first_is_clear ? 1u : 0u);
    gimg_doc_destroy(doc);
  }
  gimg_raster_destroy(clear);
  gimg_raster_destroy(opaque);
}

// ---------------------------------------------------------------------------
// BMP
// ---------------------------------------------------------------------------

TEST(SaveAlphaDropped, ABmpJpegWrapperIsAJpegAndSaysSo) {
  GIMG_Save_Options o;
  gimg_save_options_default(&o);
  o.bmp_wrapper = GIMG_BMP_WRAPPER_JPEG;
  {
    GIMG_Raster * r = make_raster(16, 16, GIMG_PIXEL_RGBA8, 255, 100);
    Doc d(r);
    const Saved s = save(d.doc, "bmp", true, GIMG_META_PRESERVE_ALL, &o);
    ASSERT_EQ(s.result, GIMG_OK);
    ASSERT_EQ(s.messages.size(), 1u);
    EXPECT_EQ(s.messages[0], BMP_SENTENCE);
    EXPECT_EQ(s.codecs[0], "bmp");
    EXPECT_EQ(s.severities[0], GIMG_DIAG_WARNING);
    gimg_raster_destroy(r);
  }
  {
    GIMG_Raster * r = make_raster(16, 16, GIMG_PIXEL_RGBA8, 255, 255);
    Doc d(r);
    EXPECT_TRUE(save(d.doc, "bmp", true, GIMG_META_PRESERVE_ALL, &o).messages.empty());
    gimg_raster_destroy(r);
  }
  {
    // Narrowed to eight bits before the payload is made, which would call
    // 65534 opaque; judged as given.
    GIMG_Raster * r = make_raster(8, 8, GIMG_PIXEL_RGBA16, 65535, 65535);
    set_alpha(r, 1, 1, 65534);
    Doc d(r);
    const Saved s = save(d.doc, "bmp", true, GIMG_META_PRESERVE_ALL, &o);
    ASSERT_EQ(s.result, GIMG_OK);
    ASSERT_EQ(s.messages.size(), 1u);
    EXPECT_EQ(s.messages[0], BMP_SENTENCE);
    gimg_raster_destroy(r);
  }
}

TEST(SaveAlphaDropped, ThePlainBmpAndThePngWrapperKeepAlpha) {
  GIMG_Raster * r = make_raster(16, 16, GIMG_PIXEL_RGBA8, 255, 100);
  Doc d(r);
  GIMG_Save_Options o;
  gimg_save_options_default(&o);
  const Saved plain = save(d.doc, "bmp", true, GIMG_META_PRESERVE_ALL, &o);
  ASSERT_EQ(plain.result, GIMG_OK);
  EXPECT_TRUE(plain.messages.empty());
  GIMG_Raster * back = decode(plain.bytes);
  ASSERT_NE(back, nullptr);
  EXPECT_EQ(alpha_at(back, 5, 5), 100u);
  gimg_raster_destroy(back);

  o.bmp_wrapper = GIMG_BMP_WRAPPER_PNG;
  const Saved png = save(d.doc, "bmp", true, GIMG_META_PRESERVE_ALL, &o);
  ASSERT_EQ(png.result, GIMG_OK);
  EXPECT_TRUE(png.messages.empty());
  back = decode(png.bytes);
  ASSERT_NE(back, nullptr);
  EXPECT_EQ(alpha_at(back, 5, 5), 100u);
  gimg_raster_destroy(back);
  gimg_raster_destroy(r);
}

// ---------------------------------------------------------------------------
// The writers that store alpha
// ---------------------------------------------------------------------------

TEST(SaveAlphaDropped, EveryOtherWriterKeepsTheAlphaItIsGivenAndSaysNothing) {
  // Alpha is 0 or 255 here so that GIF's one bit can state it too.
  GIMG_Raster * r = make_raster(16, 16, GIMG_PIXEL_RGBA8, 255, 255);
  for (uint32_t i = 0; i < 16; i++) {
    set_alpha(r, i, i, 0);
  }
  Doc d(r);
  const char * const formats[] = {"png", "tiff", "webp", "bmp", "ico", "gif"};
  for (const char * f : formats) {
    SCOPED_TRACE(f);
    const Saved s = save(d.doc, f, true);
    ASSERT_EQ(s.result, GIMG_OK);
    EXPECT_EQ(s.alpha_count(), 0u);
    GIMG_Raster * back = decode(s.bytes);
    ASSERT_NE(back, nullptr);
    EXPECT_EQ(alpha_at(back, 3, 3), 0u);
    EXPECT_EQ(alpha_at(back, 3, 4), 255u);
    gimg_raster_destroy(back);
  }
  gimg_raster_destroy(r);
}

TEST(SaveAlphaDropped, ASemiTransparentPixelIsKeptByTheFormatsThatCanAndRefusedByGif) {
  GIMG_Raster * r = make_raster(16, 16, GIMG_PIXEL_RGBA8, 255, 255);
  set_alpha(r, 4, 4, 128);
  Doc d(r);
  for (const char * f : {"png", "tiff", "webp", "bmp", "ico"}) {
    SCOPED_TRACE(f);
    const Saved s = save(d.doc, f, true);
    ASSERT_EQ(s.result, GIMG_OK);
    EXPECT_EQ(s.alpha_count(), 0u);
    GIMG_Raster * back = decode(s.bytes);
    ASSERT_NE(back, nullptr);
    EXPECT_EQ(alpha_at(back, 4, 4), 128u);
    gimg_raster_destroy(back);
  }
  // GIF has one bit: it says no rather than choose, unless the caller chose.
  const Saved gif = save(d.doc, "gif", true);
  EXPECT_EQ(gif.result, GIMG_ERR_UNSUPPORTED);
  EXPECT_EQ(gif.alpha_count(), 0u);
  gimg_raster_destroy(r);
}

TEST(SaveAlphaDropped, ASaveWithNoReportAskedForIsUnchanged) {
  GIMG_Raster * r = make_raster(8, 8, GIMG_PIXEL_RGBA8, 255, 3);
  Doc d(r);
  GIMG_Stream * out = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  EXPECT_EQ(gimg_doc_save(d.doc, out, "jpeg", nullptr, nullptr), GIMG_OK);
  GIMG_Save_Report report;
  gimg_save_report_default(&report);
  GIMG_Stream * out2 = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&out2), GIMG_OK);
  EXPECT_EQ(gimg_doc_save(d.doc, out2, "jpeg", nullptr, &report), GIMG_OK);
  EXPECT_GT(report.bytes_written, 0u);
  gimg_stream_destroy(out);
  gimg_stream_destroy(out2);
  gimg_raster_destroy(r);
}

} // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
