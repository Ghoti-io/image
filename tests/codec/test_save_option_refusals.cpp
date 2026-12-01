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
 * A save refused for its options says which option, and writes nothing.
 *
 * GIMG_Save_Report.diagnostics documents that a refused save appends one
 * GIMG_DIAG_ERROR saying why (api-options.md, "Why a save was refused"). Two
 * kinds of refusal are here:
 *
 * - **A value outside the field's defined set or documented range** -
 *   `png_interlaced` 2, `jpeg_quality` 101, `webp_effort` 10, a flag of 2.
 *   GIMG_ERR_INVALID for every format, before any writer runs. Until
 *   2026-11 most of these were accepted and read as something else: an
 *   interlace of 2 as Adam7, a BMP wrapper of 3 as PNG, a GIF threshold of
 *   256 as "every partial pixel transparent", a quality of 101 clamped to
 *   100, an effort of 10 to 9; the few that were refused were
 *   GIMG_ERR_UNSUPPORTED, and only by the writer that read them.
 * - **Values each defined, that a writer cannot honour together or for this
 *   raster** - a top-down RLE bitmap, a hierarchical sequence at 12 bits.
 *   GIMG_ERR_UNSUPPORTED from that writer.
 *
 * Every field of GIMG_Save_Options that has a defined set or range has a
 * case: its first value out of range is refused, and its nearest valid value
 * is accepted on the same document, so a pass is not the writer refusing the
 * document. A field whose set is not a range (metadata_policy,
 * exif_thumbnail_format, jpeg_precision, jpeg_cmyk_transform) is swept over
 * every value its type holds. Each requires the result, exactly one
 * diagnostic, an error from the named format's codec about no item, a
 * sentence that names the option and the value refused, and a stream never
 * written to; an out-of-range value is also refused, the same way, when the
 * save is to each of the other six formats.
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
  EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, 0), r));
  return doc;
}

/** The document each case saves. */
enum class Source {
  Gray8,       ///< 16x16 gray, 8 bits.
  Rgba8,       ///< 16x16 RGBA, 8 bits, opaque: every writer takes it.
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
  case Source::Rgba8:
    return doc_of(make(16, 16, &GIMG_PIXEL_RGBA8));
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
    EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &p, &n));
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
      EXPECT_EQ(GIMG_OK,
          gimg_item_set_raster(gimg_doc_item(doc, 0), make(64, 64, &GIMG_PIXEL_RGBA8)));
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

const GIMG_Result kInvalid = GIMG_ERR_INVALID;
const GIMG_Result kUnsupported = GIMG_ERR_UNSUPPORTED;

const Case k_cases[] = {
    // Every format: fields more than one writer reads
    {"CmykUnstatedAbove1", "tiff", Source::Gray8,
        SET(o->cmyk_unstated = 2u),
        SET(o->cmyk_unstated = GIMG_CMYK_UNSTATED_FULL_INK), kInvalid,
        "cmyk_unstated", "above 1"},
    {"ReservedByteSet", "png", Source::Gray8,
        SET(o->_reserved[sizeof o->_reserved - 1u] = 1u),
        SET(o->_reserved[sizeof o->_reserved - 1u] = 0u), kInvalid,
        "_reserved", "not zero"},
    {"MetadataPolicyPastTheLast", "png", Source::Gray8,
        SET(o->metadata_policy = GIMG_META_POLICY_COUNT),
        SET(o->metadata_policy = GIMG_META_KEEP_COMMON_ONLY), kInvalid,
        "metadata_policy", "not a GIMG_Meta_Policy"},
    {"ExifThumbnailQualityAbove100", "jpeg", Source::Gray8,
        SET(o->exif_thumbnail_quality = 101u),
        SET(o->exif_thumbnail_quality = 100u), kInvalid,
        "exif_thumbnail_quality", "above 100"},
    {"ExifThumbnailFormatTwo", "jpeg", Source::Gray8,
        SET(o->exif_thumbnail_format = 2u),
        SET(o->exif_thumbnail_format = GIMG_EXIF_THUMB_FORMAT_UNCOMPRESSED),
        kInvalid, "exif_thumbnail_format", "not 0, 1 or 6"},
    // TIFF TechNote 2's JPEG (Compression 7): Exif 2.3 4.6.5 defines 1 and 6
    // for IFD1, and ExifTool's -validate calls a 7 there invalid. Until
    // 2026-11-30 the writer wrote it.
    {"ExifThumbnailFormatTechNote2", "jpeg", Source::Gray8,
        SET(o->exif_thumbnail_format = 7u),
        SET(o->exif_thumbnail_format = GIMG_EXIF_THUMB_FORMAT_JPEG), kInvalid,
        "exif_thumbnail_format", "Exif 2.3 does not define"},
    // TIFF
    {"TiffCompressionAbove3", "tiff", Source::Gray8,
        SET(o->tiff_compression = 4u), SET(o->tiff_compression = 3u),
        kInvalid, "tiff_compression", "above 3"},
    {"TiffPredictorAbove2", "tiff", Source::Gray8,
        SET(o->tiff_compression = GIMG_TIFF_COMPRESS_DEFLATE;
            o->tiff_predictor = 3u),
        SET(o->tiff_compression = GIMG_TIFF_COMPRESS_DEFLATE;
            o->tiff_predictor = 2u),
        kInvalid, "tiff_predictor", "above 2"},
    {"TiffBigEndianAbove1", "tiff", Source::Gray8,
        SET(o->tiff_big_endian = 2u), SET(o->tiff_big_endian = 1u), kInvalid,
        "tiff_big_endian", "above 1"},
    {"TiffBigtiffAbove2", "tiff", Source::Gray8, SET(o->tiff_bigtiff = 3u),
        SET(o->tiff_bigtiff = GIMG_TIFF_BIG_CLASSIC), kInvalid,
        "tiff_bigtiff", "above 2"},
    // PNG
    {"PngInterlacedAbove1", "png", Source::Gray8, SET(o->png_interlaced = 2u),
        SET(o->png_interlaced = 1u), kInvalid, "png_interlaced", "above 1"},
    {"PngFilterAbove5", "png", Source::Gray8, SET(o->png_filter = 6u),
        SET(o->png_filter = GIMG_PNG_FILTER_PAETH), kInvalid,
        "png_filter", "above 5"},
    {"PngPaletteAbove2", "png", Source::Gray8, SET(o->png_palette = 3u),
        SET(o->png_palette = GIMG_PNG_PALETTE_KEEP), kInvalid,
        "png_palette", "above 2"},
    {"PngPaletteKeptThatTheImageHasLeft", "png", Source::LeftPalette,
        SET(o->png_palette = GIMG_PNG_PALETTE_KEEP),
        SET(o->png_palette = GIMG_PNG_PALETTE_AUTO), kUnsupported,
        "png_palette", "GIMG_PNG_PALETTE_KEEP"},
    // BMP
    {"BmpPaletteAbove1", "bmp", Source::Gray8, SET(o->bmp_palette = 2u),
        SET(o->bmp_palette = GIMG_BMP_PALETTE_NEVER), kInvalid,
        "bmp_palette", "above 1"},
    {"BmpRleAbove1", "bmp", Source::Gray8, SET(o->bmp_rle = 2u),
        SET(o->bmp_rle = GIMG_BMP_RLE_AUTO), kInvalid, "bmp_rle", "above 1"},
    {"BmpAllow2BitAbove1", "bmp", Source::Gray8, SET(o->bmp_allow_2bit = 2u),
        SET(o->bmp_allow_2bit = 1u), kInvalid, "bmp_allow_2bit", "above 1"},
    {"BmpAllowRle24Above1", "bmp", Source::Gray8,
        SET(o->bmp_rle = GIMG_BMP_RLE_AUTO; o->bmp_allow_rle24 = 2u),
        SET(o->bmp_rle = GIMG_BMP_RLE_AUTO; o->bmp_allow_rle24 = 1u),
        kInvalid, "bmp_allow_rle24", "above 1"},
    {"BmpAllowHuffmanAbove1", "bmp", Source::Gray8,
        SET(o->bmp_rle = GIMG_BMP_RLE_AUTO; o->bmp_allow_huffman = 2u),
        SET(o->bmp_rle = GIMG_BMP_RLE_AUTO; o->bmp_allow_huffman = 1u),
        kInvalid, "bmp_allow_huffman", "above 1"},
    {"BmpWrapperAbove2", "bmp", Source::Gray8, SET(o->bmp_wrapper = 3u),
        SET(o->bmp_wrapper = GIMG_BMP_WRAPPER_PNG), kInvalid, "bmp_wrapper",
        "above 2"},
    {"BmpTopDownAbove1", "bmp", Source::Gray8, SET(o->bmp_top_down = 2u),
        SET(o->bmp_top_down = 1u), kInvalid, "bmp_top_down", "above 1"},
    {"BmpTopDownWithRle", "bmp", Source::Gray8,
        SET(o->bmp_top_down = 1u; o->bmp_rle = GIMG_BMP_RLE_AUTO),
        SET(o->bmp_top_down = 1u), kUnsupported, "bmp_top_down",
        "bmp_rle GIMG_BMP_RLE_AUTO"},
    // GIF
    {"GifInterlaceAbove1", "gif", Source::Rgba8, SET(o->gif_interlace = 2u),
        SET(o->gif_interlace = 1u), kInvalid, "gif_interlace", "above 1"},
    {"GifAlphaThresholdAbove255", "gif", Source::Translucent,
        SET(o->gif_alpha_threshold = 256u),
        SET(o->gif_alpha_threshold = 255u), kInvalid, "gif_alpha_threshold",
        "above 255"},
    {"GifNoThresholdForPartialAlpha", "gif", Source::Translucent,
        SET(o->gif_alpha_threshold = 0u), SET(o->gif_alpha_threshold = 128u),
        kUnsupported, "gif_alpha_threshold", "is 0"},
    // ICO
    {"IcoPayloadAbove2", "ico", Source::Rgba8, SET(o->ico_payload = 3u),
        SET(o->ico_payload = GIMG_ICO_PAYLOAD_PNG), kInvalid, "ico_payload",
        "above 2"},
    // WebP
    {"WebpLosslessAbove1", "webp", Source::Rgba8, SET(o->webp_lossless = 2u),
        SET(o->webp_lossless = GIMG_WEBP_COMPRESS_LOSSY), kInvalid,
        "webp_lossless", "above 1"},
    {"WebpEffortAbove9", "webp", Source::Rgba8, SET(o->webp_effort = 10u),
        SET(o->webp_effort = 9u), kInvalid, "webp_effort", "above 9"},
    {"WebpExactAbove1", "webp", Source::Rgba8, SET(o->webp_exact = 2u),
        SET(o->webp_exact = 1u), kInvalid, "webp_exact", "above 1"},
    // JPEG: one value each
    {"JpegQualityAbove100", "jpeg", Source::Gray8, SET(o->jpeg_quality = 101u),
        SET(o->jpeg_quality = 100u), kInvalid, "jpeg_quality", "above 100"},
    {"JpegChromaSubsamplingAbove2", "jpeg", Source::Rgba8,
        SET(o->jpeg_chroma_subsampling = 3u),
        SET(o->jpeg_chroma_subsampling = GIMG_JPEG_CHROMA_444), kInvalid,
        "jpeg_chroma_subsampling", "above 2"},
    {"JpegFdctMethodAbove1", "jpeg", Source::Gray8,
        SET(o->jpeg_fdct_method = 2u),
        SET(o->jpeg_fdct_method = GIMG_JPEG_FDCT_REF), kInvalid,
        "jpeg_fdct_method", "above 1"},
    {"JpegQuantMethodAbove1", "jpeg", Source::Gray8,
        SET(o->jpeg_quant_method = 2u),
        SET(o->jpeg_quant_method = GIMG_JPEG_QUANT_DIV), kInvalid,
        "jpeg_quant_method", "above 1"},
    {"JpegProgressiveAbove1", "jpeg", Source::Gray8,
        SET(o->jpeg_progressive = 2u), SET(o->jpeg_progressive = 1u),
        kInvalid, "jpeg_progressive", "above 1"},
    {"JpegPrecisionSeventeen", "jpeg", Source::Gray8,
        SET(o->jpeg_lossless_predictor = 1u; o->jpeg_precision = 17u),
        SET(o->jpeg_lossless_predictor = 1u; o->jpeg_precision = 16u),
        kInvalid, "jpeg_precision", "not 0, 8, 12 or 16"},
    {"JpegArithmeticAbove1", "jpeg", Source::Gray8,
        SET(o->jpeg_arithmetic = 2u), SET(o->jpeg_arithmetic = 1u), kInvalid,
        "jpeg_arithmetic", "above 1"},
    {"JpegNonInterleavedAbove1", "jpeg", Source::Rgba8,
        SET(o->jpeg_non_interleaved = 2u), SET(o->jpeg_non_interleaved = 1u),
        kInvalid, "jpeg_non_interleaved", "above 1"},
    {"JpegCmykTransformOtherThan0Or2", "jpeg", Source::Gray8,
        SET(o->jpeg_cmyk_transform = 1u), SET(o->jpeg_cmyk_transform = 2u),
        kInvalid, "jpeg_cmyk_transform", "neither 0"},
    {"JpegAbbreviatedAbove2", "jpeg", Source::Gray8,
        SET(o->jpeg_abbreviated = 3u), SET(o->jpeg_abbreviated = 2u),
        kInvalid, "jpeg_abbreviated", "above 2"},
    {"JpegLosslessPredictorAbove7", "jpeg", Source::Gray8,
        SET(o->jpeg_lossless_predictor = 8u),
        SET(o->jpeg_lossless_predictor = 7u), kInvalid,
        "jpeg_lossless_predictor", "above 7"},
    {"JpegHierarchicalLevelsAbove31", "jpeg", Source::Gray8,
        SET(o->jpeg_hierarchical_levels = 32u),
        SET(o->jpeg_hierarchical_levels = 31u), kInvalid,
        "jpeg_hierarchical_levels", "above 31"},
    // JPEG: arithmetic conditioning (T.81 B.2.4.3)
    {"JpegArithDcLAbove15", "jpeg", Source::Gray8,
        SET(o->jpeg_arithmetic = 1u; o->jpeg_arith_dc_l = 16u;
            o->jpeg_arith_dc_u = 15u),
        SET(o->jpeg_arithmetic = 1u; o->jpeg_arith_dc_l = 15u;
            o->jpeg_arith_dc_u = 15u),
        kInvalid, "jpeg_arith_dc_l", "above 15"},
    {"JpegArithDcUAbove15", "jpeg", Source::Gray8,
        SET(o->jpeg_arithmetic = 1u; o->jpeg_arith_dc_u = 16u),
        SET(o->jpeg_arithmetic = 1u; o->jpeg_arith_dc_u = 15u),
        kInvalid, "jpeg_arith_dc_u", "above 15"},
    {"JpegArithDcLAboveU", "jpeg", Source::Gray8,
        SET(o->jpeg_arithmetic = 1u; o->jpeg_arith_dc_l = 3u;
            o->jpeg_arith_dc_u = 2u),
        SET(o->jpeg_arithmetic = 1u; o->jpeg_arith_dc_l = 2u;
            o->jpeg_arith_dc_u = 2u),
        kInvalid, "jpeg_arith_dc_l",
        "above jpeg_arith_dc_u"},
    {"JpegArithAcKAbove63", "jpeg", Source::Gray8,
        SET(o->jpeg_arithmetic = 1u; o->jpeg_arith_ac_k = 64u),
        SET(o->jpeg_arithmetic = 1u; o->jpeg_arith_ac_k = 63u),
        kInvalid, "jpeg_arith_ac_k", "above 63"},
    // JPEG: defined values the writer will not combine, or not for this raster
    {"JpegHierarchicalAt12Bits", "jpeg", Source::Gray8,
        SET(o->jpeg_hierarchical_levels = 1u; o->jpeg_precision = 12u),
        SET(o->jpeg_hierarchical_levels = 1u; o->jpeg_precision = 8u),
        kUnsupported, "jpeg_hierarchical_levels",
        "jpeg_precision other than 0 or 8"},
    {"JpegHierarchicalOfASixteenBitRaster", "jpeg", Source::Gray16,
        SET(o->jpeg_hierarchical_levels = 1u),
        SET(o->jpeg_hierarchical_levels = 0u), kUnsupported,
        "jpeg_hierarchical_levels", "not 8-bit"},
    {"JpegHierarchicalOfFiveComponents", "jpeg", Source::Wide,
        SET(o->jpeg_hierarchical_levels = 1u),
        SET(o->jpeg_hierarchical_levels = 0u), kUnsupported,
        "jpeg_hierarchical_levels", "at most four components"},
    {"JpegNonInterleavedLossless", "jpeg", Source::Gray8,
        SET(o->jpeg_non_interleaved = 1u; o->jpeg_lossless_predictor = 1u),
        SET(o->jpeg_lossless_predictor = 1u), kUnsupported,
        "jpeg_non_interleaved", "jpeg_lossless_predictor"},
    {"JpegNonInterleavedHierarchical", "jpeg", Source::Gray8,
        SET(o->jpeg_non_interleaved = 1u; o->jpeg_hierarchical_levels = 1u),
        SET(o->jpeg_hierarchical_levels = 1u), kUnsupported,
        "jpeg_non_interleaved", "jpeg_hierarchical_levels"},
    {"JpegNonInterleavedProgressive", "jpeg", Source::Gray8,
        SET(o->jpeg_non_interleaved = 1u; o->jpeg_progressive = 1u),
        SET(o->jpeg_progressive = 1u), kUnsupported,
        "jpeg_non_interleaved", "jpeg_progressive"},
    {"JpegSixteenBitDctFrame", "jpeg", Source::Gray8,
        SET(o->jpeg_precision = 16u), SET(o->jpeg_precision = 12u),
        kUnsupported, "jpeg_precision", "16"},
    {"JpegAbbreviatedHierarchical", "jpeg", Source::Gray8,
        SET(o->jpeg_abbreviated = 1u; o->jpeg_hierarchical_levels = 1u),
        SET(o->jpeg_hierarchical_levels = 1u), kUnsupported,
        "jpeg_abbreviated", "jpeg_hierarchical_levels"},
    {"JpegAbbreviatedLossless", "jpeg", Source::Gray8,
        SET(o->jpeg_abbreviated = 1u; o->jpeg_lossless_predictor = 1u),
        SET(o->jpeg_lossless_predictor = 1u), kUnsupported,
        "jpeg_abbreviated", "jpeg_lossless_predictor"},
    {"JpegLosslessProgressive", "jpeg", Source::Gray8,
        SET(o->jpeg_lossless_predictor = 1u; o->jpeg_progressive = 1u),
        SET(o->jpeg_lossless_predictor = 1u), kUnsupported,
        "jpeg_progressive", "jpeg_lossless_predictor"},
    // JPEG: the progressive scan script (T.81 G.1.1.1)
    {"JpegScriptOfTooManyScans", "jpeg", Source::Gray8,
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_too_many),
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_plain),
        kInvalid, "jpeg_progressive_config", "above 1024"},
    {"JpegScriptWithNoScans", "jpeg", Source::Gray8,
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_no_scans),
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_plain),
        kInvalid, "jpeg_progressive_config", "no scans"},
    {"JpegScriptBandPast63", "jpeg", Source::Gray8,
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_band),
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_plain),
        kInvalid, "jpeg_progressive_config", "above 63"},
    {"JpegScriptPointTransformAbove15", "jpeg", Source::Gray8,
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_al_16),
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_plain),
        kInvalid, "jpeg_progressive_config", "above 15"},
    {"JpegScriptRefinesTwoBitsAtOnce", "jpeg", Source::Gray8,
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_skips),
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_refined),
        kInvalid, "jpeg_progressive_config",
        "Al other than its Ah minus one"},
    {"JpegScriptSendsACoefficientTwice", "jpeg", Source::Gray8,
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_twice),
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_plain),
        kInvalid, "jpeg_progressive_config", "two first scans"},
    {"JpegScriptRefinesABitNotHeldBack", "jpeg", Source::Gray8,
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_nothing),
        SET(o->jpeg_progressive = 1u;
            o->jpeg_progressive_config = &k_cfg_refined),
        kInvalid, "jpeg_progressive_config",
        "no earlier scan held back"},
};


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


const char * const k_formats[] = {
    "bmp", "gif", "ico", "jpeg", "png", "tiff", "webp"};

/** An out-of-range value is refused for every format, not only the one that
 * reads it: the same options are valid or not whichever writer they are for,
 * and "ignored for non-PNG" means a valid value changes no other file. */
TEST(SaveOptionValues, AValueOutOfRangeIsRefusedForEveryFormat) {
  GIMG_Doc * doc = build(Source::Rgba8);
  ASSERT_NE(doc, nullptr);
  for (const char * f : k_formats) {
    const Saved ok = save(doc, f, GIMG_SAVE_OPTIONS_INIT);
    ASSERT_EQ(ok.result, GIMG_OK) << f << " should save the control document";
  }
  size_t checked = 0;
  for (const Case & c : k_cases) {
    if (c.expect != GIMG_ERR_INVALID) {
      continue;
    }
    for (const char * f : k_formats) {
      SCOPED_TRACE(std::string(c.name) + " saved as " + f);
      GIMG_Save_Options bad = GIMG_SAVE_OPTIONS_INIT;
      c.refused(&bad);
      const Saved got = save(doc, f, bad);
      EXPECT_EQ(got.result, GIMG_ERR_INVALID);
      EXPECT_EQ(got.write_calls, 0u);
      ASSERT_EQ(got.diags.size(), 1u);
      EXPECT_EQ(got.diags[0].severity, GIMG_DIAG_ERROR);
      ASSERT_NE(got.diags[0].codec_name, nullptr);
      EXPECT_STREQ(got.diags[0].codec_name, f);
      EXPECT_NE(got.texts[0].find(c.option), std::string::npos)
          << got.texts[0];
      checked++;
    }
  }
  // 7 formats times every out-of-range case: a filter that matched nothing
  // would pass having looked at nothing.
  EXPECT_GE(checked, 7u * 40u);
  gimg_doc_destroy(doc);
}

/** What a save of @p doc as @p format does with one field set to each value
 * its type holds: GIMG_OK or GIMG_ERR_INVALID, and which values gave each. */
struct Sweep {
  std::vector<unsigned> accepted, refused, other;
};

Sweep sweep(GIMG_Doc * doc, const char * format, unsigned count,
    void (*set)(GIMG_Save_Options *, unsigned)) {
  Sweep out;
  for (unsigned v = 0; v < count; v++) {
    GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
    set(&o, v);
    const Saved got = save(doc, format, o);
    if (got.result == GIMG_OK) {
      out.accepted.push_back(v);
    } else if (got.result == GIMG_ERR_INVALID && got.write_calls == 0u &&
        got.diags.size() == 1u) {
      out.refused.push_back(v);
    } else {
      out.other.push_back(v);
    }
  }
  return out;
}

using Values = std::vector<unsigned>;

/** The fields whose defined values are a set rather than a range, swept over
 * every value their type holds: exactly the defined ones are accepted. */
TEST(SaveOptionValues, ASetValuedFieldAcceptsItsValuesAndNoOther) {
  GIMG_Doc * gray = build(Source::Gray8);
  ASSERT_NE(gray, nullptr);

  const Sweep policy = sweep(gray, "png", 256u,
      [](GIMG_Save_Options * o, unsigned v) {
        o->metadata_policy = static_cast<GIMG_Meta_Policy>(v);
      });
  Values policies;
  for (unsigned v = 0; v < (unsigned)GIMG_META_POLICY_COUNT; v++) {
    policies.push_back(v);
  }
  EXPECT_EQ(policy.accepted, policies);
  EXPECT_EQ(policy.refused.size(), 256u - policies.size());

  const Sweep thumb = sweep(gray, "jpeg", 256u,
      [](GIMG_Save_Options * o, unsigned v) {
        o->exif_thumbnail_format = static_cast<uint8_t>(v);
      });
  EXPECT_EQ(thumb.accepted, (Values{0u, 1u, 6u}));
  EXPECT_EQ(thumb.refused.size(), 253u);

  // 16 is defined for a lossless frame; a DCT frame refuses it as the
  // combination it is, which the next sweep shows.
  const Sweep lossless = sweep(gray, "jpeg", 256u,
      [](GIMG_Save_Options * o, unsigned v) {
        o->jpeg_lossless_predictor = 1u;
        o->jpeg_precision = static_cast<uint8_t>(v);
      });
  EXPECT_EQ(lossless.accepted, (Values{0u, 8u, 12u, 16u}));
  EXPECT_EQ(lossless.refused.size(), 252u);
  const Sweep dct = sweep(gray, "jpeg", 256u,
      [](GIMG_Save_Options * o, unsigned v) {
        o->jpeg_precision = static_cast<uint8_t>(v);
      });
  EXPECT_EQ(dct.accepted, (Values{0u, 8u, 12u}));
  EXPECT_EQ(dct.other, (Values{16u})) << "16 in a DCT frame is UNSUPPORTED";
  EXPECT_EQ(dct.refused.size(), 252u);

  // Refused whatever the raster: a gray image has no use for the Adobe
  // transform, and a value the field does not define is refused all the same.
  const Sweep cmyk = sweep(gray, "jpeg", 256u,
      [](GIMG_Save_Options * o, unsigned v) {
        o->jpeg_cmyk_transform = static_cast<uint8_t>(v);
      });
  EXPECT_EQ(cmyk.accepted, (Values{0u, 2u}));
  EXPECT_EQ(cmyk.refused.size(), 254u);
  gimg_doc_destroy(gray);

  GIMG_Raster * ink = make(16, 16, &GIMG_PIXEL_CMYK8);
  ASSERT_NE(ink, nullptr);
  GIMG_Doc * cmyk_doc = doc_of(ink);
  const Sweep on_cmyk = sweep(cmyk_doc, "jpeg", 256u,
      [](GIMG_Save_Options * o, unsigned v) {
        o->jpeg_cmyk_transform = static_cast<uint8_t>(v);
      });
  EXPECT_EQ(on_cmyk.accepted, (Values{0u, 2u}));
  EXPECT_EQ(on_cmyk.refused.size(), 254u);
  gimg_doc_destroy(cmyk_doc);
}

/** A range swept whole: everything up to the last defined value accepted,
 * everything past it refused - no clamp at the boundary, no wrap above it. */
TEST(SaveOptionValues, ARangeIsAcceptedWholeAndRefusedPastItsEnd) {
  GIMG_Doc * gray = build(Source::Gray8);
  GIMG_Doc * rgba = build(Source::Rgba8);
  GIMG_Doc * translucent = build(Source::Translucent);
  ASSERT_NE(gray, nullptr);
  ASSERT_NE(rgba, nullptr);
  ASSERT_NE(translucent, nullptr);
  auto upto = [](unsigned last) {
    Values v;
    for (unsigned i = 0; i <= last; i++) {
      v.push_back(i);
    }
    return v;
  };

  const Sweep quality = sweep(gray, "jpeg", 256u,
      [](GIMG_Save_Options * o, unsigned v) { o->jpeg_quality = v; });
  EXPECT_EQ(quality.accepted, upto(100u));
  EXPECT_EQ(quality.refused.size(), 155u);

  const Sweep effort = sweep(rgba, "webp", 256u,
      [](GIMG_Save_Options * o, unsigned v) {
        o->webp_effort = static_cast<uint8_t>(v);
      });
  EXPECT_EQ(effort.accepted, upto(9u));
  EXPECT_EQ(effort.refused.size(), 246u);

  // Past 255 the threshold is a uint16_t's; 0 is the defined refusal of a
  // partly transparent pixel, which is not this sweep's to count.
  const Sweep threshold = sweep(translucent, "gif", 300u,
      [](GIMG_Save_Options * o, unsigned v) {
        o->gif_alpha_threshold = static_cast<uint16_t>(v);
      });
  Values thresholds = upto(255u);
  thresholds.erase(thresholds.begin());
  EXPECT_EQ(threshold.accepted, thresholds);
  EXPECT_EQ(threshold.other, (Values{0u}));
  EXPECT_EQ(threshold.refused.size(), 300u - 256u);

  const Sweep interlaced = sweep(gray, "png", 256u,
      [](GIMG_Save_Options * o, unsigned v) { o->png_interlaced = v; });
  EXPECT_EQ(interlaced.accepted, upto(1u));
  EXPECT_EQ(interlaced.refused.size(), 254u);

  const Sweep wrapper = sweep(gray, "bmp", 256u,
      [](GIMG_Save_Options * o, unsigned v) {
        o->bmp_wrapper = static_cast<uint8_t>(v);
      });
  EXPECT_EQ(wrapper.accepted, upto(2u));
  EXPECT_EQ(wrapper.refused.size(), 253u);

  const Sweep payload = sweep(rgba, "ico", 256u,
      [](GIMG_Save_Options * o, unsigned v) {
        o->ico_payload = static_cast<uint8_t>(v);
      });
  EXPECT_EQ(payload.accepted, upto(2u));
  EXPECT_EQ(payload.refused.size(), 253u);

  const Sweep chroma = sweep(rgba, "jpeg", 256u,
      [](GIMG_Save_Options * o, unsigned v) {
        o->jpeg_chroma_subsampling = static_cast<uint8_t>(v);
      });
  EXPECT_EQ(chroma.accepted, upto(2u));
  EXPECT_EQ(chroma.refused.size(), 253u);

  gimg_doc_destroy(gray);
  gimg_doc_destroy(rgba);
  gimg_doc_destroy(translucent);
}

/** A value in range is honoured as itself: the boundary values do something
 * of their own rather than standing in for a neighbour. */
TEST(SaveOptionValues, TheLastValueOfARangeIsNotItsNeighbour) {
  GIMG_Doc * rgba = build(Source::Rgba8);
  ASSERT_NE(rgba, nullptr);
  auto bytes = [&](const char * f, void (*set)(GIMG_Save_Options *)) {
    GIMG_Stream * out = nullptr;
    EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
    GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
    set(&o);
    EXPECT_EQ(gimg_doc_save(rgba, out, f, &o, nullptr), GIMG_OK);
    const void * p = nullptr;
    size_t n = 0;
    EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &p, &n));
    Bytes b(static_cast<const uint8_t *>(p), static_cast<const uint8_t *>(p) + n);
    gimg_stream_destroy(out);
    return b;
  };
  EXPECT_NE(bytes("jpeg", SET(o->jpeg_quality = 100u)),
      bytes("jpeg", SET(o->jpeg_quality = 99u)));
  EXPECT_NE(bytes("png", SET(o->png_interlaced = 1u)),
      bytes("png", SET(o->png_interlaced = 0u)));
  EXPECT_NE(bytes("bmp", SET(o->bmp_wrapper = GIMG_BMP_WRAPPER_PNG)),
      bytes("bmp", SET(o->bmp_wrapper = GIMG_BMP_WRAPPER_JPEG)));
  gimg_doc_destroy(rgba);
}

#undef SET

} // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
