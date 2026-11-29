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
 * A writer that refuses a save option, or a combination of them, says which.
 *
 * GIMG_Save_Report.diagnostics documents that a writer refusing a save
 * appends one GIMG_DIAG_ERROR saying why (api-options.md, "Why a save was
 * refused"). For a raster a format has no form for, every writer did; for an
 * option value or a pair of options a writer will not combine, most returned
 * the result alone, and a caller holding GIMG_ERR_UNSUPPORTED could not tell
 * which of a dozen fields to change.
 *
 * Each case is one such refusal, in every writer that has one: TIFF, PNG,
 * BMP, GIF and JPEG (the ICO and WebP writers refuse no option value; they
 * read every value they are given). It requires the result, exactly one
 * diagnostic, an error from the writer's own codec about no item, a sentence
 * that names the option and the value refused, and a stream never written
 * to. Each first saves the same document with the nearest options that are
 * accepted, so a pass is not the writer refusing the document.
 *
 * The TIFF writer's refusal of GIMG_TIFF_BIG_CLASSIC for a file past 4 GiB is
 * tested beside the 4 GiB write it needs, in test_tiff_encode.cpp, and its
 * refusal of Predictor 2 under none and PackBits beside the predictor tests.
 */

#include <cstdint>
#include <cstring>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <ostream>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

/** A sink that remembers whether it was ever written to. */
struct Recorder {
  size_t calls = 0;
};

GIMG_Result record_write(
    void * ctx, const void *, size_t size, size_t * out_written) {
  static_cast<Recorder *>(ctx)->calls++;
  *out_written = size;
  return GIMG_OK;
}

/** What one save did. */
struct Saved {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  size_t write_calls = 0;
  size_t bytes_written = 0;
  std::vector<GIMG_Diagnostic> diags;
  std::vector<std::string> texts;
};

Saved save(const GIMG_Doc * doc, const char * format,
    const GIMG_Save_Options & opts) {
  Saved out;
  Recorder rec;
  GIMG_Stream_Callbacks cb = GIMG_STREAM_CALLBACKS_INIT;
  cb.write = record_write;
  cb.ctx = &rec;
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_callbacks(&cb, &s), GIMG_OK);
  if (!s) {
    return out;
  }
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  report.diagnostics = &d;
  out.result = gimg_doc_save(doc, s, format, &opts, &report);
  out.write_calls = rec.calls;
  out.bytes_written = report.bytes_written;
  for (size_t i = 0; i < d.count; i++) {
    out.diags.push_back(d.items[i]);
    out.texts.push_back(
        d.items[i].recommended_action ? d.items[i].recommended_action : "");
  }
  gimg_diagnostics_destroy(&d);
  gimg_stream_destroy(s);
  return out;
}

/** A W x H raster of @p fmt with distinct, opaque content. */
GIMG_Raster * make(uint32_t w, uint32_t h, const GIMG_Pixel_Format * fmt) {
  GIMG_Raster * r = nullptr;
  if (gimg_raster_create(w, h, fmt, GIMG_RASTER_OWNED, nullptr, 0, &r) !=
      GIMG_OK) {
    return nullptr;
  }
  auto * base = static_cast<uint8_t *>(gimg_raster_pixels(r));
  const size_t stride = gimg_raster_stride_bytes(r);
  const size_t bpp = gimg_raster_bytes_per_pixel(fmt);
  for (uint32_t y = 0; y < h; y++) {
    for (uint32_t x = 0; x < w; x++) {
      uint8_t * p = base + (size_t)y * stride + (size_t)x * bpp;
      for (size_t c = 0; c < bpp; c++) {
        p[c] = static_cast<uint8_t>(32u + ((x * 9u + y * 5u + c * 41u) % 190u));
      }
      if (fmt->channel_model == GIMG_CHANNEL_RGBA && bpp == 4u) {
        p[3] = 255u;
      }
    }
  }
  return r;
}

GIMG_Doc * doc_of(GIMG_Raster * r) {
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_create(&doc), GIMG_OK);
  if (!doc || !r) {
    gimg_raster_destroy(r);
    return doc;
  }
  gimg_item_set_raster(gimg_doc_item(doc, 0), r);
  return doc;
}

/** The document each case saves. */
enum class Source {
  Gray8,       ///< 16x16 gray, 8 bits.
  Gray16,      ///< 16x16 gray, 16 bits.
  Translucent, ///< 16x16 RGBA8 with one pixel at alpha 128.
  Wide,        ///< 16x16, five 8-bit channels of no stated meaning.
  LeftPalette, ///< A paletted PNG, loaded, whose raster has left its palette.
};

/** The bytes a LeftPalette document was loaded from; kept for its life. */
Bytes g_paletted;

GIMG_Doc * build(Source source) {
  switch (source) {
  case Source::Gray8:
    return doc_of(make(16, 16, &GIMG_PIXEL_GRAY8));
  case Source::Gray16:
    return doc_of(make(16, 16, &GIMG_PIXEL_GRAY16));
  case Source::Translucent: {
    GIMG_Raster * r = make(16, 16, &GIMG_PIXEL_RGBA8);
    if (r) {
      static_cast<uint8_t *>(gimg_raster_pixels(r))[3] = 128u;
    }
    return doc_of(r);
  }
  case Source::Wide: {
    GIMG_Pixel_Format f;
    EXPECT_EQ(gimg_pixel_format_multichannel(5, 8, &f), GIMG_OK);
    EXPECT_EQ(f.channel_model, GIMG_CHANNEL_UNKNOWN);
    return doc_of(make(16, 16, &f));
  }
  case Source::LeftPalette: {
    // Four colors in 4x4 blocks: lossless as a palette and smaller than
    // truecolor, so the writer stores color type 3 and the loaded document
    // keeps that palette. Then a raster of many colors takes its place.
    GIMG_Raster * blocks = make(64, 64, &GIMG_PIXEL_RGBA8);
    if (!blocks) {
      return nullptr;
    }
    auto * px = static_cast<uint8_t *>(gimg_raster_pixels(blocks));
    const size_t stride = gimg_raster_stride_bytes(blocks);
    for (uint32_t y = 0; y < 64; y++) {
      for (uint32_t x = 0; x < 64; x++) {
        uint8_t * p = px + (size_t)y * stride + (size_t)x * 4u;
        const uint8_t v = static_cast<uint8_t>(((x / 4u + y / 4u) % 4u) * 60u);
        p[0] = v;
        p[1] = v;
        p[2] = 200u;
        p[3] = 255u;
      }
    }
    GIMG_Doc * src = doc_of(blocks);
    GIMG_Stream * out = nullptr;
    EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
    EXPECT_EQ(gimg_doc_save(src, out, "png", nullptr, nullptr), GIMG_OK);
    const void * p = nullptr;
    size_t n = 0;
    gimg_stream_output_buffer(out, &p, &n);
    g_paletted.assign(static_cast<const uint8_t *>(p),
        static_cast<const uint8_t *>(p) + n);
    gimg_stream_destroy(out);
    gimg_doc_destroy(src);
    // IHDR's color type, the 26th byte after the signature and chunk header.
    EXPECT_GT(g_paletted.size(), 25u);
    EXPECT_EQ(g_paletted.size() > 25u ? g_paletted[25] : 0u, 3u)
        << "the fixture should have been written paletted";
    GIMG_Stream * in = nullptr;
    EXPECT_EQ(gimg_stream_create_memory(
                  g_paletted.data(), g_paletted.size(), &in),
        GIMG_OK);
    GIMG_Doc * doc = nullptr;
    EXPECT_EQ(gimg_doc_load(in, nullptr, nullptr, &doc), GIMG_OK);
    gimg_stream_destroy(in);
    if (doc) {
      gimg_item_set_raster(gimg_doc_item(doc, 0), make(64, 64, &GIMG_PIXEL_RGBA8));
    }
    return doc;
  }
  }
  return nullptr;
}

// Progressive scan scripts (T.81 G.1.1.1): {Ss, Se, Ah, Al}.
const GIMG_JPEG_Progressive_Scan k_plain[] = {{0, 0, 0, 0}, {1, 63, 0, 0}};
const GIMG_JPEG_Progressive_Scan k_refined[] = {
    {0, 0, 0, 1}, {0, 0, 1, 0}, {1, 63, 0, 0}};
const GIMG_JPEG_Progressive_Scan k_band_past_63[] = {
    {0, 0, 0, 0}, {1, 64, 0, 0}};
const GIMG_JPEG_Progressive_Scan k_al_16[] = {{0, 0, 0, 0}, {1, 63, 0, 16}};
const GIMG_JPEG_Progressive_Scan k_al_skips_a_bit[] = {
    {0, 0, 0, 2}, {0, 0, 2, 0}, {1, 63, 0, 0}};
const GIMG_JPEG_Progressive_Scan k_sent_twice[] = {
    {0, 0, 0, 0}, {1, 63, 0, 0}, {1, 10, 0, 0}};
const GIMG_JPEG_Progressive_Scan k_refines_nothing[] = {
    {0, 0, 0, 0}, {0, 0, 1, 0}, {1, 63, 0, 0}};
// One scan more than the writer writes; read only for its count.
const std::vector<GIMG_JPEG_Progressive_Scan> k_too_many(1025u,
    GIMG_JPEG_Progressive_Scan{0, 0, 0, 0});

const GIMG_JPEG_Progressive_Config k_cfg_plain = {2u, k_plain};
const GIMG_JPEG_Progressive_Config k_cfg_refined = {3u, k_refined};
const GIMG_JPEG_Progressive_Config k_cfg_band = {2u, k_band_past_63};
const GIMG_JPEG_Progressive_Config k_cfg_al_16 = {2u, k_al_16};
const GIMG_JPEG_Progressive_Config k_cfg_skips = {3u, k_al_skips_a_bit};
const GIMG_JPEG_Progressive_Config k_cfg_twice = {3u, k_sent_twice};
const GIMG_JPEG_Progressive_Config k_cfg_nothing = {3u, k_refines_nothing};
const GIMG_JPEG_Progressive_Config k_cfg_no_scans = {2u, nullptr};
const GIMG_JPEG_Progressive_Config k_cfg_too_many = {1025u, k_too_many.data()};

using Set = void (*)(GIMG_Save_Options *);

struct Case {
  const char * name;   ///< The test's name.
  const char * format; ///< The writer, which is also the codec name it reports.
  Source source;
  Set refused;         ///< Options the writer refuses.
  Set accepted;        ///< The nearest options it accepts, on the same document.
  GIMG_Result expect;
  const char * option; ///< Words the sentence must hold: the option...
  const char * value;  ///< ...and the value or the combination refused.
};

#define SET(body) [](GIMG_Save_Options * o) { body; }

const Case k_cases[] = {
    // TIFF
    {"TiffCompressionAbove3", "tiff", Source::Gray8,
        SET(o->tiff_compression = 4u), SET(o->tiff_compression = 3u),
        GIMG_ERR_UNSUPPORTED, "tiff_compression", "above 3"},
    {"TiffPredictorAbove2", "tiff", Source::Gray8,
        SET(o->tiff_predictor = 3u), SET(o->tiff_predictor = 1u),
        GIMG_ERR_UNSUPPORTED, "tiff_predictor", "above 2"},
    {"TiffBigtiffAbove2", "tiff", Source::Gray8, SET(o->tiff_bigtiff = 3u),
        SET(o->tiff_bigtiff = GIMG_TIFF_BIG_CLASSIC), GIMG_ERR_UNSUPPORTED,
        "tiff_bigtiff", "above 2"},
    // PNG
    {"PngFilterAbove5", "png", Source::Gray8, SET(o->png_filter = 6u),
        SET(o->png_filter = GIMG_PNG_FILTER_PAETH), GIMG_ERR_UNSUPPORTED,
        "png_filter", "above 5"},
    {"PngPaletteKeptThatTheImageHasLeft", "png", Source::LeftPalette,
        SET(o->png_palette = GIMG_PNG_PALETTE_KEEP),
        SET(o->png_palette = GIMG_PNG_PALETTE_AUTO), GIMG_ERR_UNSUPPORTED,
        "png_palette", "GIMG_PNG_PALETTE_KEEP"},
    // BMP
    {"BmpTopDownWithRle", "bmp", Source::Gray8,
        SET(o->bmp_top_down = 1u; o->bmp_rle = GIMG_BMP_RLE_AUTO),
        SET(o->bmp_top_down = 1u), GIMG_ERR_UNSUPPORTED, "bmp_top_down",
        "bmp_rle GIMG_BMP_RLE_AUTO"},
    // GIF
    {"GifNoThresholdForPartialAlpha", "gif", Source::Translucent,
        SET(o->gif_alpha_threshold = 0u), SET(o->gif_alpha_threshold = 128u),
        GIMG_ERR_UNSUPPORTED, "gif_alpha_threshold", "is 0"},
    // JPEG: arithmetic conditioning (T.81 B.2.4.3)
    {"JpegArithDcLAbove15", "jpeg", Source::Gray8,
        SET(o->jpeg_arithmetic = 1u; o->jpeg_arith_dc_l = 16u;
            o->jpeg_arith_dc_u = 15u),
        SET(o->jpeg_arithmetic = 1u; o->jpeg_arith_dc_l = 15u;
            o->jpeg_arith_dc_u = 15u),
        GIMG_ERR_UNSUPPORTED, "jpeg_arith_dc_l", "above 15"},
    {"JpegArithDcUAbove15", "jpeg", Source::Gray8,
        SET(o->jpeg_arithmetic = 1u; o->jpeg_arith_dc_u = 16u),
        SET(o->jpeg_arithmetic = 1u; o->jpeg_arith_dc_u = 15u),
        GIMG_ERR_UNSUPPORTED, "jpeg_arith_dc_u", "above 15"},
    {"JpegArithDcLAboveU", "jpeg", Source::Gray8,
        SET(o->jpeg_arithmetic = 1u; o->jpeg_arith_dc_l = 3u;
            o->jpeg_arith_dc_u = 2u),
        SET(o->jpeg_arithmetic = 1u; o->jpeg_arith_dc_l = 2u;
            o->jpeg_arith_dc_u = 2u),
        GIMG_ERR_UNSUPPORTED, "jpeg_arith_dc_l",
        "above jpeg_arith_dc_u"},
    {"JpegArithAcKAbove63", "jpeg", Source::Gray8,
        SET(o->jpeg_arithmetic = 1u; o->jpeg_arith_ac_k = 64u),
        SET(o->jpeg_arithmetic = 1u; o->jpeg_arith_ac_k = 63u),
        GIMG_ERR_UNSUPPORTED, "jpeg_arith_ac_k", "above 63"},
    // JPEG: precision, processes and their combinations
    {"JpegHierarchicalAt12Bits", "jpeg", Source::Gray8,
        SET(o->jpeg_hierarchical_levels = 1u; o->jpeg_precision = 12u),
        SET(o->jpeg_hierarchical_levels = 1u; o->jpeg_precision = 8u),
        GIMG_ERR_UNSUPPORTED, "jpeg_hierarchical_levels",
        "jpeg_precision other than 0 or 8"},
    {"JpegHierarchicalLevelsAbove31", "jpeg", Source::Gray8,
        SET(o->jpeg_hierarchical_levels = 32u),
        SET(o->jpeg_hierarchical_levels = 1u), GIMG_ERR_UNSUPPORTED,
        "jpeg_hierarchical_levels", "above 31"},
    {"JpegHierarchicalOfASixteenBitRaster", "jpeg", Source::Gray16,
        SET(o->jpeg_hierarchical_levels = 1u),
        SET(o->jpeg_hierarchical_levels = 0u), GIMG_ERR_UNSUPPORTED,
        "jpeg_hierarchical_levels", "not 8-bit"},
    {"JpegHierarchicalOfFiveComponents", "jpeg", Source::Wide,
        SET(o->jpeg_hierarchical_levels = 1u),
        SET(o->jpeg_hierarchical_levels = 0u), GIMG_ERR_UNSUPPORTED,
        "jpeg_hierarchical_levels", "at most four components"},
    {"JpegNonInterleavedLossless", "jpeg", Source::Gray8,
        SET(o->jpeg_non_interleaved = 1u; o->jpeg_lossless_predictor = 1u),
        SET(o->jpeg_lossless_predictor = 1u), GIMG_ERR_UNSUPPORTED,
        "jpeg_non_interleaved", "jpeg_lossless_predictor"},
    {"JpegNonInterleavedHierarchical", "jpeg", Source::Gray8,
        SET(o->jpeg_non_interleaved = 1u; o->jpeg_hierarchical_levels = 1u),
        SET(o->jpeg_hierarchical_levels = 1u), GIMG_ERR_UNSUPPORTED,
        "jpeg_non_interleaved", "jpeg_hierarchical_levels"},
    {"JpegNonInterleavedProgressive", "jpeg", Source::Gray8,
        SET(o->jpeg_non_interleaved = 1u; o->jpeg_progressive = 1u),
        SET(o->jpeg_progressive = 1u), GIMG_ERR_UNSUPPORTED,
        "jpeg_non_interleaved", "jpeg_progressive"},
    {"JpegSixteenBitDctFrame", "jpeg", Source::Gray8,
        SET(o->jpeg_precision = 16u), SET(o->jpeg_precision = 12u),
        GIMG_ERR_UNSUPPORTED, "jpeg_precision", "16"},
    {"JpegCmykTransformOtherThan0Or2", "jpeg", Source::Gray8,
        SET(o->jpeg_cmyk_transform = 1u), SET(o->jpeg_cmyk_transform = 2u),
        GIMG_ERR_UNSUPPORTED, "jpeg_cmyk_transform", "neither 0"},
    {"JpegAbbreviatedAbove2", "jpeg", Source::Gray8,
        SET(o->jpeg_abbreviated = 3u), SET(o->jpeg_abbreviated = 2u),
        GIMG_ERR_UNSUPPORTED, "jpeg_abbreviated", "above 2"},
    {"JpegAbbreviatedHierarchical", "jpeg", Source::Gray8,
        SET(o->jpeg_abbreviated = 1u; o->jpeg_hierarchical_levels = 1u),
        SET(o->jpeg_hierarchical_levels = 1u), GIMG_ERR_UNSUPPORTED,
        "jpeg_abbreviated", "jpeg_hierarchical_levels"},
    {"JpegAbbreviatedLossless", "jpeg", Source::Gray8,
        SET(o->jpeg_abbreviated = 1u; o->jpeg_lossless_predictor = 1u),
        SET(o->jpeg_lossless_predictor = 1u), GIMG_ERR_UNSUPPORTED,
        "jpeg_abbreviated", "jpeg_lossless_predictor"},
    {"JpegLosslessPredictorAbove7", "jpeg", Source::Gray8,
        SET(o->jpeg_lossless_predictor = 8u),
        SET(o->jpeg_lossless_predictor = 7u), GIMG_ERR_UNSUPPORTED,
        "jpeg_lossless_predictor", "above 7"},
    {"JpegLosslessProgressive", "jpeg", Source::Gray8,
        SET(o->jpeg_lossless_predictor = 1u; o->jpeg_progressive = 1u),
        SET(o->jpeg_lossless_predictor = 1u), GIMG_ERR_UNSUPPORTED,
        "jpeg_progressive", "jpeg_lossless_predictor"},
    // JPEG: the progressive scan script (T.81 G.1.1.1)
    {"JpegScriptOfTooManyScans", "jpeg", Source::Gray8,
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_too_many),
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_plain),
        GIMG_ERR_UNSUPPORTED, "jpeg_progressive_config", "above 1024"},
    {"JpegScriptWithNoScans", "jpeg", Source::Gray8,
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_no_scans),
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_plain),
        GIMG_ERR_FORMAT, "jpeg_progressive_config", "no scans"},
    {"JpegScriptBandPast63", "jpeg", Source::Gray8,
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_band),
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_plain),
        GIMG_ERR_UNSUPPORTED, "jpeg_progressive_config", "above 63"},
    {"JpegScriptPointTransformAbove15", "jpeg", Source::Gray8,
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_al_16),
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_plain),
        GIMG_ERR_UNSUPPORTED, "jpeg_progressive_config", "above 15"},
    {"JpegScriptRefinesTwoBitsAtOnce", "jpeg", Source::Gray8,
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_skips),
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_refined),
        GIMG_ERR_UNSUPPORTED, "jpeg_progressive_config",
        "Al other than its Ah minus one"},
    {"JpegScriptSendsACoefficientTwice", "jpeg", Source::Gray8,
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_twice),
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_plain),
        GIMG_ERR_UNSUPPORTED, "jpeg_progressive_config", "two first scans"},
    {"JpegScriptRefinesABitNotHeldBack", "jpeg", Source::Gray8,
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_nothing),
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_refined),
        GIMG_ERR_UNSUPPORTED, "jpeg_progressive_config",
        "no earlier scan held back"},
};

#undef SET

/** A case's name for gtest's messages, in place of its bytes. */
void PrintTo(const Case & c, std::ostream * os) { *os << c.name; }

class SaveOptionRefusal : public ::testing::TestWithParam<Case> {};

TEST_P(SaveOptionRefusal, SaysWhichOptionAndWritesNothing) {
  const Case & c = GetParam();
  GIMG_Doc * doc = build(c.source);
  ASSERT_NE(doc, nullptr);

  GIMG_Save_Options fine = GIMG_SAVE_OPTIONS_INIT;
  c.accepted(&fine);
  const Saved ok = save(doc, c.format, fine);
  EXPECT_EQ(ok.result, GIMG_OK)
      << "the control options should be accepted on the same document";
  EXPECT_GT(ok.write_calls, 0u);

  GIMG_Save_Options bad = GIMG_SAVE_OPTIONS_INIT;
  c.refused(&bad);
  const Saved got = save(doc, c.format, bad);
  EXPECT_EQ(got.result, c.expect);
  EXPECT_EQ(got.write_calls, 0u) << "the stream was written to";
  EXPECT_EQ(got.bytes_written, 0u);
  ASSERT_EQ(got.diags.size(), 1u) << "one error saying why, and nothing else";
  const GIMG_Diagnostic & d = got.diags[0];
  EXPECT_EQ(d.severity, GIMG_DIAG_ERROR);
  ASSERT_NE(d.codec_name, nullptr);
  EXPECT_STREQ(d.codec_name, c.format);
  EXPECT_EQ(d.item_index, GIMG_DIAG_NO_INDEX);
  EXPECT_EQ(d.part_index, GIMG_DIAG_NO_INDEX);
  EXPECT_NE(got.texts[0].find(c.option), std::string::npos)
      << "the sentence should name " << c.option << ": " << got.texts[0];
  EXPECT_NE(got.texts[0].find(c.value), std::string::npos)
      << "the sentence should say \"" << c.value << "\": " << got.texts[0];
  gimg_doc_destroy(doc);
}

INSTANTIATE_TEST_SUITE_P(EveryWriter, SaveOptionRefusal,
    ::testing::ValuesIn(k_cases),
    [](const ::testing::TestParamInfo<Case> & info) {
      return std::string(info.param.name);
    });

/** No two cases share a name or a sentence: each refusal says its own thing. */
TEST(SaveOptionRefusals, EachRefusalHasItsOwnSentence) {
  std::vector<std::string> seen;
  for (const Case & c : k_cases) {
    GIMG_Doc * doc = build(c.source);
    ASSERT_NE(doc, nullptr);
    GIMG_Save_Options bad = GIMG_SAVE_OPTIONS_INIT;
    c.refused(&bad);
    const Saved got = save(doc, c.format, bad);
    gimg_doc_destroy(doc);
    ASSERT_EQ(got.texts.size(), 1u) << c.name;
    for (const std::string & s : seen) {
      EXPECT_NE(s, got.texts[0]) << c.name << " repeats another case's sentence";
    }
    seen.push_back(got.texts[0]);
  }
}

} // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
