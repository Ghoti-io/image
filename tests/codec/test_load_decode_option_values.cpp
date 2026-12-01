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
 * A load or decode option outside its field's defined values is
 * GIMG_ERR_INVALID, before anything is read or decoded, whatever the format.
 *
 * Every field of GIMG_Load_Options and GIMG_Decode_Options that has a defined
 * set is swept over every value its type holds, on a file of each format the
 * field could reach and of one it does not: exactly the defined values are
 * accepted, and every other one returns GIMG_ERR_INVALID with no document or
 * raster and nothing appended to the diagnostics. Until 2026-11 only the two
 * `strict` fields and `jpeg_zero_fill_truncated_scans` were checked:
 * `bmp_rgb32_alpha`, `jpeg_chroma_upsampling` and `gif_background` read any
 * other value as one of theirs, and `jpeg_precision` was refused with
 * GIMG_ERR_UNSUPPORTED by the JPEG decoder alone, after the whole frame had
 * been decoded, and read by no other.
 */

#include <cstdint>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;
using Values = std::vector<unsigned>;

/** A 16x16 RGBA picture of distinct opaque colors, saved as @p format. */
Bytes file_of(const char * format) {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create(16, 16, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED,
                nullptr, 0, &r),
      GIMG_OK);
  if (!r) {
    return {};
  }
  auto * px = static_cast<uint8_t *>(gimg_raster_pixels(r));
  const size_t stride = gimg_raster_stride_bytes(r);
  for (uint32_t y = 0; y < 16; y++) {
    for (uint32_t x = 0; x < 16; x++) {
      uint8_t * p = px + (size_t)y * stride + (size_t)x * 4u;
      p[0] = static_cast<uint8_t>(x * 16u);
      p[1] = static_cast<uint8_t>(y * 16u);
      p[2] = static_cast<uint8_t>((x + y) * 8u);
      p[3] = 255u;
    }
  }
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_create(&doc), GIMG_OK);
  EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, 0), r));
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  EXPECT_EQ(gimg_doc_save(doc, out, format, nullptr, nullptr), GIMG_OK)
      << format;
  const void * p = nullptr;
  size_t n = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &p, &n));
  Bytes b(static_cast<const uint8_t *>(p), static_cast<const uint8_t *>(p) + n);
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
  return b;
}

const char * const k_formats[] = {"bmp", "gif", "jpeg", "png", "tiff", "webp"};

/** What a load of @p file did with options @p set made. */
struct Loaded {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  bool doc = false;
  size_t diags = 0;
};

Loaded load(const Bytes & file, void (*set)(GIMG_Load_Options *, unsigned),
    unsigned v) {
  Loaded out;
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Load_Options o = GIMG_LOAD_OPTIONS_INIT;
  set(&o, v);
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  GIMG_Doc * doc = nullptr;
  out.result = gimg_doc_load(s, &o, &d, &doc);
  out.doc = doc != nullptr;
  out.diags = d.count;
  gimg_doc_destroy(doc);
  gimg_diagnostics_destroy(&d);
  gimg_stream_destroy(s);
  return out;
}

/** Every value of a uint8_t field, loaded: which were accepted. Each other
 * value must be GIMG_ERR_INVALID with no document and no diagnostic. */
Values sweep_load(
    const Bytes & file, void (*set)(GIMG_Load_Options *, unsigned)) {
  Values accepted;
  for (unsigned v = 0; v < 256u; v++) {
    const Loaded l = load(file, set, v);
    if (l.result == GIMG_OK) {
      accepted.push_back(v);
      continue;
    }
    EXPECT_EQ(l.result, GIMG_ERR_INVALID) << "value " << v;
    EXPECT_FALSE(l.doc) << "value " << v;
    EXPECT_EQ(l.diags, 0u) << "value " << v << ": nothing should be read";
  }
  return accepted;
}

TEST(LoadOptionValues, EachFieldAcceptsItsValuesAndRefusesTheRest) {
  size_t files = 0;
  for (const char * f : k_formats) {
    SCOPED_TRACE(f);
    const Bytes file = file_of(f);
    ASSERT_FALSE(file.empty());
    EXPECT_EQ(sweep_load(file,
                  [](GIMG_Load_Options * o, unsigned v) {
                    o->strict = static_cast<uint8_t>(v);
                  }),
        (Values{0u, 1u}));
    EXPECT_EQ(sweep_load(file,
                  [](GIMG_Load_Options * o, unsigned v) {
                    o->bmp_rgb32_alpha = static_cast<uint8_t>(v);
                  }),
        (Values{GIMG_BMP_RGB32_ALPHA_IGNORE, GIMG_BMP_RGB32_ALPHA_HEURISTIC}));
    EXPECT_EQ(sweep_load(file,
                  [](GIMG_Load_Options * o, unsigned v) {
                    o->tiff_narrowing = static_cast<uint8_t>(v);
                  }),
        (Values{GIMG_TIFF_NARROW_ROUND, GIMG_TIFF_NARROW_TRUNCATE}));
    EXPECT_EQ(sweep_load(file,
                  [](GIMG_Load_Options * o, unsigned v) {
                    o->webp_late_alph = static_cast<uint8_t>(v);
                  }),
        (Values{GIMG_WEBP_LATE_ALPH_IGNORE, GIMG_WEBP_LATE_ALPH_APPLY}));
    EXPECT_EQ(sweep_load(file,
                  [](GIMG_Load_Options * o, unsigned v) {
                    o->jpeg_duplicate_jfif = static_cast<uint8_t>(v);
                  }),
        (Values{GIMG_JPEG_DUPLICATE_JFIF_LAST, GIMG_JPEG_DUPLICATE_JFIF_FIRST}));
    EXPECT_EQ(sweep_load(file,
                  [](GIMG_Load_Options * o, unsigned v) {
                    o->jpeg_app_after_scan = static_cast<uint8_t>(v);
                  }),
        (Values{GIMG_JPEG_APP_AFTER_SCAN_READ, GIMG_JPEG_APP_AFTER_SCAN_IGNORE}));
    EXPECT_EQ(sweep_load(file,
                  [](GIMG_Load_Options * o, unsigned v) {
                    o->png_apng_errors = static_cast<uint8_t>(v);
                  }),
        (Values{GIMG_PNG_APNG_ERRORS_STATIC,
            GIMG_PNG_APNG_ERRORS_IGNORE_EXTRA, GIMG_PNG_APNG_ERRORS_PLAY}));
    EXPECT_EQ(sweep_load(file,
                  [](GIMG_Load_Options * o, unsigned v) {
                    o->png_bad_data = static_cast<uint8_t>(v);
                  }),
        (Values{GIMG_PNG_BAD_DATA_STATIC, GIMG_PNG_BAD_DATA_SKIP,
            GIMG_PNG_BAD_DATA_READ}));
    EXPECT_EQ(sweep_load(file,
                  [](GIMG_Load_Options * o, unsigned v) {
                    o->ico_png_orientation = static_cast<uint8_t>(v);
                  }),
        (Values{GIMG_ICO_PNG_ORIENTATION_IGNORE,
            GIMG_ICO_PNG_ORIENTATION_APPLY}));
    files++;
  }
  EXPECT_EQ(files, 6u);
}

/** What a decode of item 0 of @p file did with options @p set made. */
struct Decoded {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  bool raster = false;
  size_t diags = 0;
};

Values sweep_decode(
    const Bytes & file, void (*set)(GIMG_Decode_Options *, unsigned)) {
  Values accepted;
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_load(s, nullptr, nullptr, &doc), GIMG_OK);
  if (!doc) {
    gimg_stream_destroy(s);
    return accepted;
  }
  for (unsigned v = 0; v < 256u; v++) {
    GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
    GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
    o.diagnostics = &d;
    set(&o, v);
    GIMG_Raster * r = nullptr;
    const GIMG_Result got = gimg_item_decode(gimg_doc_item(doc, 0), &o, &r);
    if (got == GIMG_OK) {
      accepted.push_back(v);
    } else {
      EXPECT_EQ(got, GIMG_ERR_INVALID) << "value " << v;
      EXPECT_EQ(r, nullptr) << "value " << v;
      EXPECT_EQ(d.count, 0u) << "value " << v << ": nothing should be decoded";
    }
    gimg_raster_destroy(r);
    gimg_diagnostics_destroy(&d);
  }
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
  return accepted;
}

TEST(DecodeOptionValues, EachFieldAcceptsItsValuesAndRefusesTheRest) {
  size_t files = 0;
  for (const char * f : k_formats) {
    SCOPED_TRACE(f);
    const Bytes file = file_of(f);
    ASSERT_FALSE(file.empty());
    EXPECT_EQ(sweep_decode(file,
                  [](GIMG_Decode_Options * o, unsigned v) {
                    o->strict = static_cast<uint8_t>(v);
                  }),
        (Values{0u, 1u}));
    EXPECT_EQ(sweep_decode(file,
                  [](GIMG_Decode_Options * o, unsigned v) {
                    o->jpeg_zero_fill_truncated_scans = static_cast<uint8_t>(v);
                  }),
        (Values{0u, 1u}));
    EXPECT_EQ(sweep_decode(file,
                  [](GIMG_Decode_Options * o, unsigned v) {
                    o->jpeg_hierarchical_unclamped = static_cast<uint8_t>(v);
                  }),
        (Values{0u, 1u}));
    EXPECT_EQ(sweep_decode(file,
                  [](GIMG_Decode_Options * o, unsigned v) {
                    o->jpeg_requantized = static_cast<uint8_t>(v);
                  }),
        (Values{GIMG_JPEG_REQUANTIZED_FIRST, GIMG_JPEG_REQUANTIZED_LAST,
            GIMG_JPEG_REQUANTIZED_PER_SCAN}));
    EXPECT_EQ(sweep_decode(file,
                  [](GIMG_Decode_Options * o, unsigned v) {
                    o->jpeg_chroma_upsampling = static_cast<uint8_t>(v);
                  }),
        (Values{GIMG_JPEG_CHROMA_UPSAMPLE_DEFAULT,
            GIMG_JPEG_CHROMA_UPSAMPLE_FANCY, GIMG_JPEG_CHROMA_UPSAMPLE_SIMPLE}));
    EXPECT_EQ(sweep_decode(file,
                  [](GIMG_Decode_Options * o, unsigned v) {
                    o->jpeg_precision = static_cast<uint8_t>(v);
                  }),
        (Values{0u, 8u, 12u, 16u}));
    EXPECT_EQ(sweep_decode(file,
                  [](GIMG_Decode_Options * o, unsigned v) {
                    o->gif_background = static_cast<uint8_t>(v);
                  }),
        (Values{GIMG_GIF_BACKGROUND_TRANSPARENT, GIMG_GIF_BACKGROUND_PAINT}));
    // The share of max_memory an animation keeps: the default (0), a
    // percentage from 1 to 100, or none (255); 101 to 254 are no share.
    Values keep;
    for (unsigned v = 0; v <= GIMG_ANIM_KEEP_MAX_PERCENT; v++) {
      keep.push_back(v);
    }
    keep.push_back(GIMG_ANIM_KEEP_NONE);
    EXPECT_EQ(sweep_decode(file,
                  [](GIMG_Decode_Options * o, unsigned v) {
                    o->anim_keep = static_cast<uint8_t>(v);
                  }),
        keep);
    EXPECT_EQ(sweep_decode(file,
                  [](GIMG_Decode_Options * o, unsigned v) {
                    o->anim_backward = static_cast<uint8_t>(v);
                  }),
        (Values{GIMG_ANIM_BACKWARD_BOUNDED, GIMG_ANIM_BACKWARD_WINDOW}));
    EXPECT_EQ(sweep_decode(file,
                  [](GIMG_Decode_Options * o, unsigned v) {
                    o->png_gray_canvas = static_cast<uint8_t>(v);
                  }),
        (Values{GIMG_PNG_GRAY_CANVAS_ALPHA, GIMG_PNG_GRAY_CANVAS_OPAQUE}));
    EXPECT_EQ(sweep_decode(file,
                  [](GIMG_Decode_Options * o, unsigned v) {
                    o->png_srgb_chrm_gama = static_cast<uint8_t>(v);
                  }),
        (Values{GIMG_PNG_SRGB_CHRM_GAMA_IGNORE, GIMG_PNG_SRGB_CHRM_GAMA_APPLY}));
    files++;
  }
  EXPECT_EQ(files, 6u);
}

/** The JPEG precision is refused before the frame is decoded, not after: a
 * decode the limits refuse fails for the option, not for the limit it never
 * reached. */
TEST(DecodeOptionValues, AJpegPrecisionIsRefusedBeforeTheFrameIsDecoded) {
  const Bytes file = file_of("jpeg");
  ASSERT_FALSE(file.empty());
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(s, nullptr, nullptr, &doc), GIMG_OK);
  GIMG_Limits limits = GIMG_LIMITS_INIT;
  limits.max_decoded_pixels = 1u;
  GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
  o.limits = &limits;
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), &o, &r), GIMG_ERR_LIMIT)
      << "the control: a 16x16 frame is past a one-pixel limit";
  gimg_raster_destroy(r);
  r = nullptr;
  o.jpeg_precision = 10u;
  EXPECT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), &o, &r), GIMG_ERR_INVALID);
  EXPECT_EQ(r, nullptr);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
}

} // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
