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
 * The save report's last silences: a document's background color and pixel
 * aspect ratio, an item's dispose and blend operations, a JPEG written without
 * a JFIF header, and the limits of one format that a writer used to meet by
 * leaving something out without a word.
 *
 * Every warning here is checked word for word, and every one against the file
 * it is about: what the warning says is gone is read back and is gone, and the
 * case beside it where the limit is not reached carries the value and warns of
 * nothing.  tests/codec/test_meta_loss_report.cpp holds the same kinds to the
 * sweep over every writer and policy.
 */

#include <cstdint>
#include <cstring>
#include <ghoti.io/color/color.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <string>
#include <vector>

#include "tiff_walk.h"

namespace {

using Bytes = std::vector<uint8_t>;
using Strings = std::vector<std::string>;

/** @p colors distinct colors, in order, or scattered (which keeps a deflated
 *  truecolor image from being as small as the palette form). */
GIMG_Raster * raster(uint32_t w, uint32_t h, const GIMG_Pixel_Format * fmt,
    uint32_t colors = 4, bool scatter = false) {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create(w, h, fmt, GIMG_RASTER_OWNED, nullptr, 0, &r),
      GIMG_OK);
  uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r));
  const size_t stride = gimg_raster_stride_bytes(r);
  const unsigned ch = fmt->channel_count;
  for (uint32_t y = 0; y < h; y++) {
    for (uint32_t x = 0; x < w; x++) {
      const uint32_t at = y * w + x;
      const uint32_t c =
          (scatter ? (uint32_t)((at * 2654435761u) >> 11) : at) % colors;
      // Distinct in the first channel alone, so `colors` is the count.
      for (unsigned k = 0; k < ch; k++) {
        const uint32_t v = k == 0 ? c : k == 1 ? c * 7u : k == 2 ? 255u - c
            : fmt == &GIMG_PIXEL_CMYK8 ? c * 3u : 255u;
        px[y * stride + x * ch + k] = static_cast<uint8_t>(v & 0xFFu);
      }
    }
  }
  return r;
}

GIMG_Doc * doc_of(std::vector<GIMG_Raster *> rasters) {
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_create(&doc), GIMG_OK);
  EXPECT_EQ(gimg_doc_set_item_count(doc, rasters.size()), GIMG_OK);
  for (size_t i = 0; i < rasters.size(); i++) {
    EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, i), rasters[i]));
  }
  return doc;
}

void set_dpi(GIMG_Doc * doc, uint32_t x, uint32_t y) {
  GIMG_Meta_Common * c = nullptr;
  ASSERT_EQ(gimg_doc_ensure_meta_common(doc, &c), GIMG_OK);
  ASSERT_EQ(GIMG_OK, gimg_meta_common_set_dpi(c, x, y));
}

struct Saved {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  Bytes bytes;
  Strings warnings;
};

Saved save(const GIMG_Doc * doc, const char * format,
    GIMG_Meta_Policy policy = GIMG_META_PRESERVE_ALL,
    uint8_t png_palette = GIMG_PNG_PALETTE_AUTO) {
  Saved s;
  GIMG_Save_Options opts;
  gimg_save_options_default(&opts);
  opts.metadata_policy = policy;
  opts.png_palette = png_palette;
  GIMG_Limits limits;
  gimg_limits_default(&limits);
  limits.max_memory = GIMG_LIMIT_NONE;
  opts.limits = &limits;
  GIMG_Diagnostics diag = GIMG_DIAGNOSTICS_INIT;
  GIMG_Save_Report report;
  gimg_save_report_default(&report);
  report.diagnostics = &diag;
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  s.result = gimg_doc_save(doc, out, format, &opts, &report);
  const void * p = nullptr;
  size_t n = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &p, &n));
  if (n) {
    s.bytes.assign(static_cast<const uint8_t *>(p),
        static_cast<const uint8_t *>(p) + n);
  }
  gimg_stream_destroy(out);
  for (size_t i = 0; i < diag.count; i++) {
    s.warnings.push_back(diag.items[i].recommended_action);
  }
  gimg_diagnostics_destroy(&diag);
  return s;
}

/** A loaded copy of @p file; the caller destroys both. */
struct Loaded {
  GIMG_Stream * stream = nullptr;
  GIMG_Doc * doc = nullptr;
  explicit Loaded(const Bytes & file) {
    EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &stream),
        GIMG_OK);
    EXPECT_EQ(gimg_doc_load(stream, nullptr, nullptr, &doc), GIMG_OK);
  }
  ~Loaded() {
    if (doc) {
      gimg_doc_destroy(doc);
    }
    if (stream) {
      gimg_stream_destroy(stream);
    }
  }
};

bool contains(const Bytes & b, const Bytes & needle) {
  if (needle.empty() || b.size() < needle.size()) {
    return false;
  }
  for (size_t i = 0; i + needle.size() <= b.size(); i++) {
    if (std::memcmp(&b[i], needle.data(), needle.size()) == 0) {
      return true;
    }
  }
  return false;
}

/** How many JPEG segments with this marker the file holds before its SOS. */
size_t jpeg_segments(const Bytes & f, uint8_t marker) {
  size_t n = 0;
  for (size_t i = 2; i + 4 <= f.size() && f[i] == 0xFF;) {
    const uint8_t m = f[i + 1];
    if (m == 0xDA) {
      break;
    }
    const size_t len = (size_t(f[i + 2]) << 8) | f[i + 3];
    if (m == marker) {
      n++;
    }
    i += 2 + len;
  }
  return n;
}

// ---------------------------------------------------------------------------
// JPEG
// ---------------------------------------------------------------------------

TEST(MetaLossLimits, AJpegWithoutAJfifHeaderLosesItsDensityAndSaysSo) {
  GIMG_Doc * cmyk = doc_of({raster(8, 8, &GIMG_PIXEL_CMYK8)});
  set_dpi(cmyk, 300, 300);
  Saved s = save(cmyk, "jpeg");
  ASSERT_EQ(s.result, GIMG_OK);
  EXPECT_EQ(s.warnings,
      (Strings{"Resolution dropped: a JPEG of this color model or coding is "
               "written without a JFIF header, which is where the JPEG "
               "writer states the density"}));
  EXPECT_EQ(jpeg_segments(s.bytes, 0xE0), 0u) << "no APP0 at all";
  {
    Loaded l(s.bytes);
    uint32_t x = 0, y = 0;
    if (GIMG_Meta_Common * c = gimg_doc_meta_common(l.doc)) {
      ASSERT_EQ(GIMG_OK, gimg_meta_common_dpi(c, &x, &y));
    }
    EXPECT_EQ(x, 0u);
  }
  // A ratio goes the same way.
  ASSERT_EQ(GIMG_OK, gimg_doc_set_pixel_aspect_ratio(cmyk, 2, 1));
  set_dpi(cmyk, 0, 0);
  s = save(cmyk, "jpeg");
  EXPECT_EQ(s.warnings,
      (Strings{"Pixel aspect ratio dropped: a JPEG of this color model or "
               "coding is written without a JFIF header, which is where the "
               "JPEG writer states it"}));
  // The policies that drop the resolution and the ratio are not warned of.
  set_dpi(cmyk, 300, 300);
  EXPECT_TRUE(save(cmyk, "jpeg", GIMG_META_DROP_ALL).warnings.empty());
  gimg_doc_destroy(cmyk);

  // The control: the same document in color has its JFIF header and says
  // nothing.
  GIMG_Doc * rgb = doc_of({raster(8, 8, &GIMG_PIXEL_RGBA8)});
  set_dpi(rgb, 300, 300);
  s = save(rgb, "jpeg");
  EXPECT_TRUE(s.warnings.empty());
  EXPECT_EQ(jpeg_segments(s.bytes, 0xE0), 1u);
  gimg_doc_destroy(rgb);
}

TEST(MetaLossLimits, AJpegRatioBesideAResolutionOrPastSixteenBitsIsReported) {
  GIMG_Doc * doc = doc_of({raster(8, 8, &GIMG_PIXEL_RGBA8)});
  ASSERT_EQ(GIMG_OK, gimg_doc_set_pixel_aspect_ratio(doc, 2, 1));
  Saved s = save(doc, "jpeg");
  EXPECT_TRUE(s.warnings.empty()) << "the control: a ratio alone is written";
  {
    Loaded l(s.bytes);
    uint32_t n = 0, d = 0;
    EXPECT_TRUE(gimg_doc_pixel_aspect_ratio(l.doc, &n, &d));
    EXPECT_EQ(n * 1u, 2u * d);
  }
  set_dpi(doc, 300, 300);
  EXPECT_EQ(save(doc, "jpeg").warnings,
      (Strings{"Pixel aspect ratio dropped: the JFIF density states the "
               "resolution, which takes the ratio's place"}));
  set_dpi(doc, 0, 0);
  ASSERT_EQ(GIMG_OK, gimg_doc_set_pixel_aspect_ratio(doc, 70000, 1));
  EXPECT_EQ(save(doc, "jpeg").warnings,
      (Strings{"Pixel aspect ratio dropped: a term is past the 16 bits of a "
               "JFIF density field"}));
  gimg_doc_destroy(doc);
}

TEST(MetaLossLimits, AJpegDescriptionLongerThanOneCommentIsLeftOutAndSaidSo) {
  GIMG_Doc * doc = doc_of({raster(8, 8, &GIMG_PIXEL_RGBA8)});
  GIMG_Meta_Common * c = nullptr;
  ASSERT_EQ(gimg_doc_ensure_meta_common(doc, &c), GIMG_OK);
  for (size_t len : {size_t(65533), size_t(65534), size_t(65535),
           size_t(70000)}) {
    SCOPED_TRACE(len);
    const std::string desc(len, 'd');
    ASSERT_EQ(gimg_meta_common_set_description(c, desc.c_str()), GIMG_OK);
    const Saved s = save(doc, "jpeg");
    // 65,534 and 65,535 used to fail the save with GIMG_ERR_LIMIT, and
    // anything longer was left out without a word.
    ASSERT_EQ(s.result, GIMG_OK);
    if (len <= 65533u) {
      EXPECT_TRUE(s.warnings.empty());
      EXPECT_EQ(jpeg_segments(s.bytes, 0xFE), 1u);
    }
    else {
      EXPECT_EQ(s.warnings,
          (Strings{"Description dropped: longer than the 65,533 bytes one "
                   "JPEG comment segment holds"}));
      EXPECT_EQ(jpeg_segments(s.bytes, 0xFE), 0u);
    }
  }
  gimg_doc_destroy(doc);
}

TEST(MetaLossLimits, AJpegCommentBlockThatDoesNotAddUpIsReported) {
  GIMG_Doc * doc = doc_of({raster(8, 8, &GIMG_PIXEL_RGBA8)});
  GIMG_Meta_Raw * raw = nullptr;
  ASSERT_EQ(gimg_doc_ensure_meta_raw(doc, &raw), GIMG_OK);
  // One framed comment, then a length that runs past the end.
  const Bytes block = {0, 3, 'o', 'n', 'e', 0, 40, 't', 'w', 'o'};
  ASSERT_EQ(gimg_meta_raw_attach(raw, "jpeg", 0xFEu, block.data(), block.size()),
      GIMG_OK);
  const Saved s = save(doc, "jpeg");
  ASSERT_EQ(s.result, GIMG_OK);
  EXPECT_EQ(s.warnings,
      (Strings{"Additional comments dropped: the JPEG comment block's lengths "
               "run past its end, so the rest of it was not written"}));
  EXPECT_EQ(jpeg_segments(s.bytes, 0xFE), 1u) << "what did add up is written";
  gimg_doc_destroy(doc);
}

TEST(MetaLossLimits, AProfileTooLargeForTheFormatIsReported) {
  // 255 APP2 segments of 65,519 bytes is the most a JPEG can carry, and the
  // BMP writer embeds at most 4 MiB.
  const size_t jpeg_max = 255u * 65519u;
  for (size_t size : {size_t(4u * 1024u * 1024u + 2u), jpeg_max + 2u}) {
    SCOPED_TRACE(size);
    Bytes prof(size, 0);
    prof[0] = static_cast<uint8_t>(size >> 24);
    prof[1] = static_cast<uint8_t>(size >> 16);
    prof[2] = static_cast<uint8_t>(size >> 8);
    prof[3] = static_cast<uint8_t>(size);
    std::memcpy(prof.data() + 36, "acsp", 4);
    GIMG_Raster * r = raster(8, 8, &GIMG_PIXEL_RGBA8);
    GCOL_Color_Info ci;
    gcol_color_info_default(&ci);
    ci.icc_bytes = prof.data();
    ci.icc_size = prof.size();
    ASSERT_EQ(gimg_raster_set_color_info(r, &ci), GIMG_OK);
    GIMG_Doc * doc = doc_of({r});
    const Saved bmp = save(doc, "bmp");
    ASSERT_EQ(bmp.result, GIMG_OK);
    EXPECT_EQ(bmp.warnings,
        (Strings{"ICC profile dropped: larger than the 4 MiB the BMP writer "
                 "embeds"}));
    EXPECT_LT(bmp.bytes.size(), size_t(1024u * 1024u));
    const Saved jpeg = save(doc, "jpeg");
    ASSERT_EQ(jpeg.result, GIMG_OK);
    if (size > jpeg_max) {
      EXPECT_EQ(jpeg.warnings,
          (Strings{"ICC profile dropped: larger than the 255 APP2 segments "
                   "of 65,519 bytes a JPEG can split one across"}));
      EXPECT_EQ(jpeg_segments(jpeg.bytes, 0xE2), 0u);
    }
    else {
      EXPECT_TRUE(jpeg.warnings.empty()) << "split, not dropped";
      EXPECT_EQ(jpeg_segments(jpeg.bytes, 0xE2), (size + 65518u) / 65519u);
    }
    gimg_doc_destroy(doc);
  }
}

// ---------------------------------------------------------------------------
// PNG and GIF: a background or ratio the image's own fields cannot state
// ---------------------------------------------------------------------------

TEST(MetaLossLimits, APngBackgroundItsImageCannotNameIsReported) {
  const uint8_t bg[4] = {10, 200, 30, 255};
  auto stated = [](const Bytes & file, const uint8_t * want) {
    Loaded l(file);
    uint8_t got[4] = {0, 0, 0, 0};
    return gimg_doc_background_color(l.doc, got) &&
        std::memcmp(got, want, 3) == 0;
  };
  // Truecolor: bKGD states any color.
  GIMG_Doc * rgb = doc_of({raster(64, 64, &GIMG_PIXEL_RGBA8, 64, true)});
  ASSERT_EQ(GIMG_OK, gimg_doc_set_background_color(rgb, bg));
  Saved s = save(rgb, "png", GIMG_META_PRESERVE_ALL, GIMG_PNG_PALETTE_NEVER);
  ASSERT_EQ(s.result, GIMG_OK);
  EXPECT_TRUE(s.warnings.empty());
  EXPECT_TRUE(stated(s.bytes, bg));
  // A palette image names its background by index, and this palette does not
  // hold it.
  s = save(rgb, "png");
  ASSERT_EQ(s.result, GIMG_OK);
  ASSERT_GT(s.bytes.size(), 25u);
  ASSERT_EQ(s.bytes[25], 3u) << "IHDR color type: the writer chose a palette";
  EXPECT_EQ(s.warnings,
      (Strings{"Background color dropped: a palette PNG states its "
               "background as an index, and the palette does not hold this "
               "color"}));
  EXPECT_FALSE(stated(s.bytes, bg));
  gimg_doc_destroy(rgb);

  // Grayscale: only a gray can be stated.
  GIMG_Doc * gray = doc_of({raster(8, 8, &GIMG_PIXEL_GRAY8, 256)});
  ASSERT_EQ(GIMG_OK, gimg_doc_set_background_color(gray, bg));
  s = save(gray, "png", GIMG_META_PRESERVE_ALL, GIMG_PNG_PALETTE_NEVER);
  ASSERT_EQ(s.result, GIMG_OK);
  EXPECT_EQ(s.warnings,
      (Strings{"Background color dropped: a grayscale PNG can state only a "
               "gray background"}));
  EXPECT_FALSE(stated(s.bytes, bg));
  const uint8_t grey[4] = {90, 90, 90, 255};
  ASSERT_EQ(GIMG_OK, gimg_doc_set_background_color(gray, grey));
  s = save(gray, "png", GIMG_META_PRESERVE_ALL, GIMG_PNG_PALETTE_NEVER);
  EXPECT_TRUE(s.warnings.empty()) << "a gray is stated";
  EXPECT_TRUE(stated(s.bytes, grey));
  // Alpha 0 is "nothing behind this", which is nothing to lose.
  const uint8_t none[4] = {10, 200, 30, 0};
  ASSERT_EQ(GIMG_OK, gimg_doc_set_background_color(gray, none));
  EXPECT_TRUE(save(gray, "png", GIMG_META_PRESERVE_ALL, GIMG_PNG_PALETTE_NEVER)
                  .warnings.empty());
  // The policies that drop it are not warned of.
  ASSERT_EQ(GIMG_OK, gimg_doc_set_background_color(gray, bg));
  EXPECT_TRUE(save(gray, "png", GIMG_META_KEEP_COMMON_ONLY,
      GIMG_PNG_PALETTE_NEVER).warnings.empty());
  gimg_doc_destroy(gray);
}

TEST(MetaLossLimits, APngRatioBesideAResolutionIsReported) {
  GIMG_Doc * doc = doc_of({raster(8, 8, &GIMG_PIXEL_RGBA8)});
  ASSERT_EQ(GIMG_OK, gimg_doc_set_pixel_aspect_ratio(doc, 3, 2));
  EXPECT_TRUE(save(doc, "png").warnings.empty());
  set_dpi(doc, 72, 72);
  EXPECT_EQ(save(doc, "png").warnings,
      (Strings{"Pixel aspect ratio dropped: the pHYs chunk states the "
               "resolution, which takes the ratio's place"}));
  // Square is what a file says by saying nothing, so it is not a loss.
  ASSERT_EQ(GIMG_OK, gimg_doc_set_pixel_aspect_ratio(doc, 5, 5));
  EXPECT_TRUE(save(doc, "png").warnings.empty());
  gimg_doc_destroy(doc);
}

TEST(MetaLossLimits, AGifRatioOutsideItsByteIsReported) {
  GIMG_Doc * doc = doc_of({raster(8, 8, &GIMG_PIXEL_RGBA8)});
  ASSERT_EQ(GIMG_OK, gimg_doc_set_pixel_aspect_ratio(doc, 2, 1));
  Saved s = save(doc, "gif");
  ASSERT_EQ(s.result, GIMG_OK);
  EXPECT_TRUE(s.warnings.empty());
  {
    Loaded l(s.bytes);
    uint32_t n = 0, d = 0;
    ASSERT_TRUE(gimg_doc_pixel_aspect_ratio(l.doc, &n, &d));
    EXPECT_EQ(n, 2u * d);
  }
  ASSERT_EQ(GIMG_OK, gimg_doc_set_pixel_aspect_ratio(doc, 10, 1));
  s = save(doc, "gif");
  EXPECT_EQ(s.warnings,
      (Strings{"Pixel aspect ratio dropped: outside the 16/64 to 270/64 a "
               "GIF's Pixel Aspect Ratio byte holds"}));
  {
    Loaded l(s.bytes);
    uint32_t n = 0, d = 0;
    EXPECT_FALSE(gimg_doc_pixel_aspect_ratio(l.doc, &n, &d));
  }
  EXPECT_TRUE(save(doc, "gif", GIMG_META_DROP_ALL).warnings.empty());
  gimg_doc_destroy(doc);
}

TEST(MetaLossLimits, AGifBackgroundWithNoTableEntryForItIsReported) {
  const uint8_t bg[4] = {1, 2, 3, 255};
  auto stated = [&](const Bytes & file) {
    Loaded l(file);
    uint8_t got[4] = {0, 0, 0, 0};
    return gimg_doc_background_color(l.doc, got) && got[3] != 0 &&
        std::memcmp(got, bg, 3) == 0;
  };
  // A still GIF is written with a Local Color Table only, so the Background
  // Color Index has nothing to name.
  GIMG_Doc * still = doc_of({raster(8, 8, &GIMG_PIXEL_RGBA8, 4)});
  ASSERT_EQ(GIMG_OK, gimg_doc_set_background_color(still, bg));
  Saved s = save(still, "gif");
  ASSERT_EQ(s.result, GIMG_OK);
  EXPECT_EQ(s.warnings,
      (Strings{"Background color dropped: the GIF has no Global Color Table "
               "to name it in"}));
  EXPECT_FALSE(stated(s.bytes));
  gimg_doc_destroy(still);

  // An animation shares one table, and with room in it the color is added.
  GIMG_Doc * few = doc_of({raster(8, 8, &GIMG_PIXEL_RGBA8, 4),
      raster(8, 8, &GIMG_PIXEL_RGBA8, 4)});
  ASSERT_EQ(GIMG_OK, gimg_doc_set_background_color(few, bg));
  s = save(few, "gif");
  ASSERT_EQ(s.result, GIMG_OK);
  EXPECT_TRUE(s.warnings.empty());
  EXPECT_TRUE(stated(s.bytes));
  gimg_doc_destroy(few);

  // 255 colors fill it (index 0 is the transparent entry).
  GIMG_Doc * full = doc_of({raster(16, 16, &GIMG_PIXEL_RGBA8, 255),
      raster(16, 16, &GIMG_PIXEL_RGBA8, 255)});
  ASSERT_EQ(GIMG_OK, gimg_doc_set_background_color(full, bg));
  s = save(full, "gif");
  ASSERT_EQ(s.result, GIMG_OK);
  EXPECT_EQ(s.warnings,
      (Strings{"Background color dropped: the GIF's Global Color Table has no "
               "room left to name it"}));
  EXPECT_FALSE(stated(s.bytes));
  gimg_doc_destroy(full);
}

TEST(MetaLossLimits, AGifCommentBlockThatDoesNotAddUpIsReported) {
  GIMG_Doc * doc = doc_of({raster(8, 8, &GIMG_PIXEL_RGBA8)});
  GIMG_Meta_Raw * raw = nullptr;
  ASSERT_EQ(gimg_doc_ensure_meta_raw(doc, &raw), GIMG_OK);
  const Bytes block = {0, 0, 0, 3, 'o', 'n', 'e', 0, 0, 0, 40, 't', 'w', 'o'};
  ASSERT_EQ(gimg_meta_raw_attach(raw, "gif", 0xFEu, block.data(), block.size()),
      GIMG_OK);
  const Saved s = save(doc, "gif");
  ASSERT_EQ(s.result, GIMG_OK);
  EXPECT_EQ(s.warnings,
      (Strings{"Additional comments dropped: the GIF comment block's lengths "
               "run past its end, so the rest of it was not written"}));
  EXPECT_TRUE(contains(s.bytes, {'o', 'n', 'e'}));
  // A comment of any length is a chain of sub-blocks, and is written whole.
  // 100,000 bytes, framed by a four-byte big-endian length.
  Bytes big(4u + 100000u, 'c');
  big[0] = 0x00;
  big[1] = 0x01;
  big[2] = 0x86;
  big[3] = 0xA0;
  GIMG_Doc * doc2 = doc_of({raster(8, 8, &GIMG_PIXEL_RGBA8)});
  ASSERT_EQ(gimg_doc_ensure_meta_raw(doc2, &raw), GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(raw, "gif", 0xFEu, big.data(), big.size()),
      GIMG_OK);
  const Saved whole = save(doc2, "gif");
  ASSERT_EQ(whole.result, GIMG_OK);
  EXPECT_TRUE(whole.warnings.empty());
  EXPECT_GT(whole.bytes.size(), size_t(100000));
  gimg_doc_destroy(doc2);
  gimg_doc_destroy(doc);
}

// ---------------------------------------------------------------------------
// TIFF: the ratio goes in ResolutionUnit 1
// ---------------------------------------------------------------------------

TEST(MetaLossLimits, ATiffStatesARatioAsAUnitlessResolution) {
  GIMG_Doc * doc = doc_of({raster(8, 8, &GIMG_PIXEL_RGBA8)});
  ASSERT_EQ(GIMG_OK, gimg_doc_set_pixel_aspect_ratio(doc, 2, 1));
  Saved s = save(doc, "tiff");
  ASSERT_EQ(s.result, GIMG_OK);
  EXPECT_TRUE(s.warnings.empty());
  tiff_walk::File t = tiff_walk::walk(s.bytes);
  ASSERT_TRUE(t.ok);
  // A pixel twice as wide as it is tall has half the pixels per unit across.
  EXPECT_EQ(t.pages[0].dir.value(296), 1u);
  EXPECT_EQ(t.pages[0].dir.value(282, 0), 1u);
  EXPECT_EQ(t.pages[0].dir.value(283, 0), 2u);
  // Under the policies that drop it, a 1/1 says nothing.
  s = save(doc, "tiff", GIMG_META_KEEP_COMMON_ONLY);
  EXPECT_TRUE(s.warnings.empty());
  t = tiff_walk::walk(s.bytes);
  EXPECT_EQ(t.pages[0].dir.value(282, 0), 1u);
  EXPECT_EQ(t.pages[0].dir.value(283, 0), 1u);
  // Beside a DPI, the DPI is written and the ratio reported.
  set_dpi(doc, 200, 200);
  s = save(doc, "tiff");
  EXPECT_EQ(s.warnings,
      (Strings{"Pixel aspect ratio dropped: XResolution and YResolution state "
               "the resolution, which takes the ratio's place"}));
  t = tiff_walk::walk(s.bytes);
  EXPECT_EQ(t.pages[0].dir.value(296), 2u);
  EXPECT_EQ(t.pages[0].dir.value(282, 0), 200u);
  gimg_doc_destroy(doc);
}

// ---------------------------------------------------------------------------
// Frame operations
// ---------------------------------------------------------------------------

TEST(MetaLossLimits, BlendAndDisposalAreReportedWhereTheFileDoesNotCarryThem) {
  GIMG_Doc * doc = doc_of({raster(8, 8, &GIMG_PIXEL_RGBA8, 3),
      raster(8, 8, &GIMG_PIXEL_RGBA8, 5)});
  ASSERT_EQ(GIMG_OK, gimg_item_set_frame_delay(gimg_doc_item(doc, 0), 1, 10));
  ASSERT_EQ(GIMG_OK, gimg_item_set_frame_delay(gimg_doc_item(doc, 1), 1, 10));
  ASSERT_EQ(GIMG_OK,
      gimg_item_set_blend_op(gimg_doc_item(doc, 1), GIMG_BLEND_OVER));
  ASSERT_EQ(GIMG_OK,
      gimg_item_set_dispose_op(gimg_doc_item(doc, 0), GIMG_DISPOSE_BACKGROUND));
  // APNG writes the item's disposal and always replaces.
  Saved s = save(doc, "png");
  ASSERT_EQ(s.result, GIMG_OK);
  EXPECT_EQ(s.warnings,
      (Strings{"Frame blending dropped: the PNG writer writes every frame as "
               "the whole composited canvas, which replaces "
               "(APNG_BLEND_OP_SOURCE)"}));
  {
    Loaded l(s.bytes);
    ASSERT_EQ(gimg_doc_item_count(l.doc), 2u);
    EXPECT_EQ(gimg_item_dispose_op(gimg_doc_item(l.doc, 0)),
        GIMG_DISPOSE_BACKGROUND);
    EXPECT_EQ(gimg_item_blend_op(gimg_doc_item(l.doc, 1)), GIMG_BLEND_SOURCE);
  }
  s = save(doc, "webp");
  ASSERT_EQ(s.result, GIMG_OK);
  EXPECT_EQ(s.warnings,
      (Strings{"Frame blending dropped: the WebP writer writes every frame as "
               "the composited picture, which replaces (no blending)"}));
  // A still format has no place for either.
  s = save(doc, "tiff");
  ASSERT_EQ(s.result, GIMG_OK);
  EXPECT_EQ(s.warnings,
      (Strings{"Frame delays dropped: the TIFF format has no frame delays",
          "Frame disposal dropped: the TIFF format has no frame disposal",
          "Frame blending dropped: the TIFF format has no frame blending"}));
  gimg_doc_destroy(doc);

  // GIF: disposal "restore to previous" on a frame the writer gives its own.
  GIMG_Doc * gif = doc_of({raster(8, 8, &GIMG_PIXEL_RGBA8, 3),
      raster(8, 8, &GIMG_PIXEL_RGBA8, 5)});
  ASSERT_EQ(GIMG_OK,
      gimg_item_set_dispose_op(gimg_doc_item(gif, 0), GIMG_DISPOSE_PREVIOUS));
  s = save(gif, "gif");
  ASSERT_EQ(s.result, GIMG_OK);
  EXPECT_EQ(s.warnings,
      (Strings{"Frame disposal dropped: the GIF writer chooses each frame's "
               "disposal for the rectangles it writes"}));
  {
    Loaded l(s.bytes);
    EXPECT_NE(gimg_item_dispose_op(gimg_doc_item(l.doc, 0)),
        GIMG_DISPOSE_PREVIOUS);
  }
  gimg_doc_destroy(gif);
}

} // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
