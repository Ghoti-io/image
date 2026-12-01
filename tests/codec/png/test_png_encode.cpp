/**
 * @file
 *
 * PNG encode/save tests: round-trip, save to stream, metadata policy.
 * Loads reference files from tests/data/png/ and writes encoded PNGs to
 * tests/out/png/ for verification (e.g. by
 * tests/data/png/verify_png_output.py).
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <cstdint>
#include <cstring>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/color/color.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <functional>
#include <gtest/gtest.h>
#include <vector>

#include "png_test_utils.h"
#include "../../icc_profile.h"
#include "../../raster_backdoor.h"
#include "../../exif_test_utils.h"
#include "../../oracle_gate.h"

// Reaches gimg_png_retarget_ancillary(), which is internal: the rules it
// encodes are per-color-type and there are more of them than an end-to-end
// fixture per case would be a sensible way to cover.
#include "../../../src/codec/png/png_internal.h"
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <set>
#include <algorithm>
#include <string>

TEST(PngEncode, SaveNullDocReturnsInvalid) {
  GIMG_Stream * out_s = nullptr;
  GIMG_Result r = gimg_stream_create_memory_output(&out_s);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(out_s, nullptr);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(nullptr, out_s, "png", &opts, &report);
  EXPECT_EQ(r, GIMG_ERR_INVALID);
  gimg_stream_destroy(out_s);
}

TEST(PngEncode, SaveNullStreamReturnsInvalid) {
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_create(&doc), GIMG_OK);
  ASSERT_NE(doc, nullptr);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  GIMG_Result r = gimg_doc_save(doc, nullptr, "png", &opts, &report);
  EXPECT_EQ(r, GIMG_ERR_INVALID);
  gimg_doc_destroy(doc);
}

TEST(PngEncode, SaveNullFormatReturnsInvalid) {
  GIMG_Doc * doc = nullptr;
  GIMG_Stream * out_s = nullptr;
  ASSERT_EQ(gimg_doc_create(&doc), GIMG_OK);
  ASSERT_EQ(gimg_stream_create_memory_output(&out_s), GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  GIMG_Result r = gimg_doc_save(doc, out_s, nullptr, &opts, &report);
  EXPECT_EQ(r, GIMG_ERR_INVALID);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(out_s);
}

namespace {

/** Save a raster of @p fmt as PNG and return what the writer said. */
GIMG_Result save_raster_as_png(const GIMG_Pixel_Format * fmt) {
  GIMG_Doc * doc = nullptr;
  if (gimg_doc_create(&doc) != GIMG_OK) { return GIMG_ERR_INTERNAL; }
  GIMG_Raster * raster = nullptr;
  if (gimg_raster_create(4, 3, fmt, GIMG_RASTER_OWNED, nullptr, 0, &raster) !=
      GIMG_OK) {
    gimg_doc_destroy(doc);
    return GIMG_ERR_INTERNAL;
  }
  memset(gimg_raster_pixels(raster), 0,
      gimg_raster_stride_bytes(raster) * 3u);
  EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, 0), raster));
  GIMG_Stream * sink = nullptr;
  if (gimg_stream_create_memory_output(&sink) != GIMG_OK) {
    gimg_doc_destroy(doc);
    return GIMG_ERR_INTERNAL;
  }
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  GIMG_Result r = gimg_doc_save(doc, sink, "png", &opts, &report);
  gimg_stream_destroy(sink);
  gimg_doc_destroy(doc);
  return r;
}

} // namespace

/**
 * A twelve-bit raster is refused rather than written at some other depth.
 *
 * PNG 11.2.2 has five depths and twelve is not one of them, so a GRAY12 or
 * RGBA12 raster has nothing to be written as. The writer picks the output
 * depth from the raster's own, and the arms that say "this one has no
 * spelling" are these.
 *
 * No fixture reaches them, and the reason is worth recording: a twelve-bit
 * JPEG decodes to a sixteen-bit raster, not a twelve-bit one, so the
 * conversion sweep converts every twelve-bit file in the tree without ever
 * handing the PNG writer a twelve-bit raster. Only a caller building one
 * directly can.
 *
 * The controls are the eight- and sixteen-bit forms of the same two models,
 * which must be written: without them this would pass equally well if the
 * writer refused every raster it was given.
 */
TEST(PngEncode, ATwelveBitRasterHasNoPngDepthAndIsRefused) {
  EXPECT_EQ(save_raster_as_png(&GIMG_PIXEL_GRAY8), GIMG_OK)
      << "control: eight-bit gray is writable";
  EXPECT_EQ(save_raster_as_png(&GIMG_PIXEL_GRAY16), GIMG_OK)
      << "control: sixteen-bit gray is writable";
  EXPECT_EQ(save_raster_as_png(&GIMG_PIXEL_RGBA8), GIMG_OK)
      << "control: eight-bit RGBA is writable";
  EXPECT_EQ(save_raster_as_png(&GIMG_PIXEL_RGBA16), GIMG_OK)
      << "control: sixteen-bit RGBA is writable";

  EXPECT_EQ(save_raster_as_png(&GIMG_PIXEL_GRAY12), GIMG_ERR_UNSUPPORTED)
      << "PNG 11.2.2 has no twelve-bit grayscale";
  EXPECT_EQ(save_raster_as_png(&GIMG_PIXEL_RGBA12), GIMG_ERR_UNSUPPORTED)
      << "PNG 11.2.2 has no twelve-bit truecolor";
}

TEST(PngEncode, SaveOfADocumentWithNoPixelsReturnsInvalid) {
  // An item with no raster and nothing coded behind it: the caller's
  // document is missing what the save needs (GIMG_ERR_UNSUPPORTED from the
  // JPEG writer until 2026-11).
  GIMG_Doc * doc = nullptr;
  GIMG_Stream * out_s = nullptr;
  ASSERT_EQ(gimg_doc_create(&doc), GIMG_OK);
  ASSERT_EQ(gimg_stream_create_memory_output(&out_s), GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  GIMG_Result r = gimg_doc_save(doc, out_s, "jpeg", &opts, &report);
  EXPECT_EQ(r, GIMG_ERR_INVALID);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(out_s);
}

TEST(PngEncode, MetaCommonDescriptionWrittenAndReadAsText) {
  // Programmatic doc: set meta_common description, save as PNG, re-load and
  // verify description (written as tEXt "Description" when not in ancillary).
  GIMG_Raster * raster = nullptr;
  ASSERT_EQ(gimg_raster_create(8, 8, &GIMG_PIXEL_GRAY8, GIMG_RASTER_OWNED,
                nullptr, 0, &raster),
      GIMG_OK);
  ASSERT_NE(raster, nullptr);
  memset(gimg_raster_pixels(raster), 128, 8 * 8);

  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_from_raster(raster, &doc), GIMG_OK);
  ASSERT_NE(doc, nullptr);
  gimg_raster_destroy(raster);
  raster = nullptr;
  GIMG_Meta_Common * meta = nullptr;
  ASSERT_EQ(gimg_doc_ensure_meta_common(doc, &meta), GIMG_OK);
  ASSERT_EQ(gimg_meta_common_set_description(meta, "Image caption"), GIMG_OK);

  GIMG_Stream * out_s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&out_s), GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  ASSERT_EQ(gimg_doc_save(doc, out_s, "png", &opts, &report), GIMG_OK);
  gimg_doc_destroy(doc);

  const void * out_data = nullptr;
  size_t out_size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &out_data, &out_size));
  std::vector<uint8_t> saved(out_size, 0);
  if (out_size)
    memcpy(saved.data(), out_data, out_size);
  gimg_stream_destroy(out_s);

  GIMG_Stream * in_s = nullptr;
  ASSERT_EQ(
      gimg_stream_create_memory(saved.data(), saved.size(), &in_s), GIMG_OK);
  doc = nullptr;
  ASSERT_EQ(gimg_doc_load(in_s, nullptr, nullptr, &doc), GIMG_OK);
  meta = gimg_doc_meta_common(doc);
  ASSERT_NE(meta, nullptr);
  const char * desc = gimg_meta_common_description(meta);
  ASSERT_NE(desc, nullptr);
  EXPECT_STREQ(desc, "Image caption");
  gimg_doc_destroy(doc);
  gimg_stream_destroy(in_s);
}

namespace {

/** Save a document as PNG and load the result back.  Returns the bytes. */
std::vector<uint8_t> png_round_trip(GIMG_Doc * doc, GIMG_Doc ** out_doc,
    GIMG_Stream ** keep_stream) {
  GIMG_Stream * out_s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out_s), GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  EXPECT_EQ(gimg_doc_save(doc, out_s, "png", &opts, &report), GIMG_OK);
  const void * data = nullptr;
  size_t size = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &data, &size));
  std::vector<uint8_t> saved(static_cast<const uint8_t *>(data),
      static_cast<const uint8_t *>(data) + size);
  gimg_stream_destroy(out_s);
  EXPECT_EQ(gimg_stream_create_memory(saved.data(), saved.size(), keep_stream),
      GIMG_OK);
  EXPECT_EQ(gimg_doc_load(*keep_stream, nullptr, nullptr, out_doc), GIMG_OK);
  return saved;
}

GIMG_Doc * png_gray_doc() {
  GIMG_Raster * raster = nullptr;
  if (gimg_raster_create(8, 8, &GIMG_PIXEL_GRAY8, GIMG_RASTER_OWNED, nullptr, 0,
          &raster) != GIMG_OK) {
    return nullptr;
  }
  memset(gimg_raster_pixels(raster), 128, 8 * 8);
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_from_raster(raster, &doc), GIMG_OK);
  gimg_raster_destroy(raster);
  return doc;
}

} // namespace

TEST(PngEncode, APixelAspectRatioIsWrittenAsAUnitZeroPhys) {
  // PNG 11.3.4.3: pHYs with unit 0 states a ratio and no physical size, which
  // is what gimg_doc_pixel_aspect_ratio() carries.  Before this the writer
  // only ever emitted unit 1, so a ratio a caller set was never written at
  // all - the accessor reported it and the file did not have it.
  GIMG_Doc * doc = png_gray_doc();
  ASSERT_NE(doc, nullptr);
  ASSERT_EQ(GIMG_OK, gimg_doc_set_pixel_aspect_ratio(doc, 2u, 1u));

  GIMG_Doc * back = nullptr;
  GIMG_Stream * keep = nullptr;
  png_round_trip(doc, &back, &keep);
  gimg_doc_destroy(doc);

  uint32_t num = 0, den = 0;
  const int said = gimg_doc_pixel_aspect_ratio(back, &num, &den);
  EXPECT_EQ(said, 1);
  EXPECT_EQ(num, 2u);
  EXPECT_EQ(den, 1u);
  gimg_doc_destroy(back);
  gimg_stream_destroy(keep);
}

TEST(PngEncode, ASetAspectRatioBeatsThePhysTheFileArrivedWith) {
  // The update half of CRUD, and the one that was silently broken: a pHYs the
  // file came with was preserved verbatim, so setting a new ratio changed what
  // the accessor reported and not what was written.  A caller saw success and
  // got the old value back on the next load.
  std::vector<uint8_t> file;
  ASSERT_TRUE(png_test::load_png_file("png_phys_aspect_4_3.png", file));
  GIMG_Stream * in_s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(file.data(), file.size(), &in_s),
      GIMG_OK);
  GIMG_Doc * source = nullptr;
  ASSERT_EQ(gimg_doc_load(in_s, nullptr, nullptr, &source), GIMG_OK);
  uint32_t num = 0, den = 0;
  ASSERT_EQ(gimg_doc_pixel_aspect_ratio(source, &num, &den), 1);
  ASSERT_EQ(num, 3u);
  ASSERT_EQ(den, 4u);

  ASSERT_EQ(GIMG_OK, gimg_doc_set_pixel_aspect_ratio(source, 5u, 2u));
  GIMG_Doc * back = nullptr;
  GIMG_Stream * keep = nullptr;
  png_round_trip(source, &back, &keep);
  gimg_doc_destroy(source);
  gimg_stream_destroy(in_s);

  uint32_t rn = 0, rd = 0;
  EXPECT_EQ(gimg_doc_pixel_aspect_ratio(back, &rn, &rd), 1);
  EXPECT_EQ(rn, 5u) << "the preserved chunk won and the new ratio was lost";
  EXPECT_EQ(rd, 2u);
  gimg_doc_destroy(back);
  gimg_stream_destroy(keep);
}

TEST(PngEncode, ClearingAnAspectRatioRemovesTheChunkTheFileArrivedWith) {
  // The delete half.  A cleared ratio has to stop being written, or "remove
  // this" means "keep it".
  std::vector<uint8_t> file;
  ASSERT_TRUE(png_test::load_png_file("png_phys_aspect_4_3.png", file));
  GIMG_Stream * in_s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(file.data(), file.size(), &in_s),
      GIMG_OK);
  GIMG_Doc * source = nullptr;
  ASSERT_EQ(gimg_doc_load(in_s, nullptr, nullptr, &source), GIMG_OK);
  ASSERT_EQ(gimg_doc_pixel_aspect_ratio(source, nullptr, nullptr), 1);
  ASSERT_EQ(GIMG_OK, gimg_doc_clear_pixel_aspect_ratio(source));

  GIMG_Doc * back = nullptr;
  GIMG_Stream * keep = nullptr;
  png_round_trip(source, &back, &keep);
  gimg_doc_destroy(source);
  gimg_stream_destroy(in_s);
  uint32_t rn = 9, rd = 9;
  EXPECT_EQ(gimg_doc_pixel_aspect_ratio(back, &rn, &rd), 0);
  EXPECT_EQ(rn, 9u);
  gimg_doc_destroy(back);
  gimg_stream_destroy(keep);
}

TEST(PngEncode, APhysicalResolutionWinsOverAPixelAspectRatio) {
  // The two share one chunk and cannot both be written.  A resolution says
  // everything a ratio says and a size as well, so it is the one kept.
  GIMG_Doc * doc = png_gray_doc();
  ASSERT_NE(doc, nullptr);
  GIMG_Meta_Common * meta = nullptr;
  ASSERT_EQ(gimg_doc_ensure_meta_common(doc, &meta), GIMG_OK);
  ASSERT_EQ(GIMG_OK, gimg_meta_common_set_dpi(meta, 300u, 300u));
  ASSERT_EQ(GIMG_OK, gimg_doc_set_pixel_aspect_ratio(doc, 2u, 1u));

  GIMG_Doc * back = nullptr;
  GIMG_Stream * keep = nullptr;
  png_round_trip(doc, &back, &keep);
  gimg_doc_destroy(doc);

  uint32_t x_dpi = 0, y_dpi = 0;
  GIMG_Meta_Common * rm = gimg_doc_meta_common(back);
  ASSERT_NE(rm, nullptr);
  ASSERT_EQ(GIMG_OK, gimg_meta_common_dpi(rm, &x_dpi, &y_dpi));
  EXPECT_EQ(x_dpi, 300u);
  EXPECT_EQ(y_dpi, 300u);
  // The ratio is not reported, because a unit 1 pHYs is a resolution.
  EXPECT_EQ(gimg_doc_pixel_aspect_ratio(back, nullptr, nullptr), 0);
  gimg_doc_destroy(back);
  gimg_stream_destroy(keep);
}

TEST(PngEncode, SaveToMemoryOutputSucceeds) {
  std::vector<uint8_t> buf;
  ASSERT_TRUE(png_test::load_png_file("png_1x1_gray.png", buf))
      << "Run tests/data/png/generate.py";
  GIMG_Stream * in_s = nullptr;
  GIMG_Result r = gimg_stream_create_memory(buf.data(), buf.size(), &in_s);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(in_s, nullptr);

  GIMG_Doc * doc = nullptr;
  r = gimg_doc_load(in_s, nullptr, nullptr, &doc);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc, nullptr);
  gimg_stream_destroy(in_s);
  in_s = nullptr;

  GIMG_Stream * out_s = nullptr;
  r = gimg_stream_create_memory_output(&out_s);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(out_s, nullptr);

  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(doc, out_s, "png", &opts, &report);
  ASSERT_EQ(r, GIMG_OK) << "save (1x1 gray)";
  EXPECT_GT(report.bytes_written, 0u);
  gimg_doc_destroy(doc);
  doc = nullptr;

  const void * out_data = nullptr;
  size_t out_size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &out_data, &out_size));
  EXPECT_GT(out_size, 8u);
  if (out_size >= 8u && out_data) {
    const unsigned char * sig = static_cast<const unsigned char *>(out_data);
    EXPECT_EQ(sig[0], 0x89);
    EXPECT_EQ(sig[1], 0x50);
    EXPECT_EQ(sig[2], 0x4E);
    EXPECT_EQ(sig[3], 0x47);
  }
  gimg_stream_destroy(out_s);
}

TEST(PngEncode, RoundTrip1x1Gray) {
  std::vector<uint8_t> buf;
  ASSERT_TRUE(png_test::load_png_file("png_1x1_gray.png", buf))
      << "Run tests/data/png/generate.py";

  GIMG_Stream * s = nullptr;
  GIMG_Result r = gimg_stream_create_memory(buf.data(), buf.size(), &s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc = nullptr;
  r = gimg_doc_load(s, nullptr, nullptr, &doc);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc, nullptr);
  gimg_stream_destroy(s);
  s = nullptr;

  GIMG_Stream * out_s = nullptr;
  r = gimg_stream_create_memory_output(&out_s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(doc, out_s, "png", &opts, &report);
  /* A refusal here used to be a skip, which made this test pass against the
   * one defect it exists to catch: a file this library has just read and
   * cannot write back. There is nothing conditional about a 1x1 grayscale
   * PNG. */
  ASSERT_EQ(r, GIMG_OK) << "this library read this PNG and will not write it";
  EXPECT_GT(report.bytes_written, 0u);

  const void * out_ptr = nullptr;
  size_t saved_size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &out_ptr, &saved_size));
  std::vector<uint8_t> saved_data(static_cast<const uint8_t *>(out_ptr),
      static_cast<const uint8_t *>(out_ptr) + saved_size);
  gimg_stream_destroy(out_s);
  out_s = nullptr;
  png_test::write_png_output(
      "roundtrip_1x1_gray.png", saved_data.data(), saved_data.size());

  // Re-load from saved buffer
  GIMG_Stream * s2 = nullptr;
  r = gimg_stream_create_memory(saved_data.data(), saved_data.size(), &s2);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc2 = nullptr;
  r = gimg_doc_load(s2, nullptr, nullptr, &doc2);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc2, nullptr);
  gimg_stream_destroy(s2);

  // Decode both and compare
  GIMG_Raster * orig = nullptr;
  r = gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &orig);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(orig, nullptr);

  GIMG_Raster * decoded = nullptr;
  r = gimg_item_decode(gimg_doc_item(doc2, 0), nullptr, &decoded);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(decoded, nullptr);

  EXPECT_TRUE(png_test::rasters_equal(orig, decoded))
      << "Round-trip pixel data must match";

  // Golden encode test: re-decoded pixels must match canonical decode hash.
  EXPECT_EQ(png_test::raster_pixel_hash(decoded), 12638153115695167455ULL)
      << "Round-trip decode hash must match golden 1x1 gray";

  gimg_raster_destroy(decoded);
  gimg_raster_destroy(orig);
  gimg_doc_destroy(doc2);
  gimg_doc_destroy(doc);
}

TEST(PngEncode, RoundTrip1x1Rgba) {
  std::vector<uint8_t> buf;
  ASSERT_TRUE(png_test::load_png_file("png_1x1_rgba.png", buf))
      << "Run tests/data/png/generate.py";

  GIMG_Stream * s = nullptr;
  GIMG_Result r = gimg_stream_create_memory(buf.data(), buf.size(), &s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc = nullptr;
  r = gimg_doc_load(s, nullptr, nullptr, &doc);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc, nullptr);
  gimg_stream_destroy(s);
  s = nullptr;

  GIMG_Stream * out_s = nullptr;
  r = gimg_stream_create_memory_output(&out_s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(doc, out_s, "png", &opts, &report);
  /* See RoundTrip1x1Gray: a refusal is the finding, not a reason to stop. */
  ASSERT_EQ(r, GIMG_OK) << "this library read this PNG and will not write it";

  const void * out_ptr = nullptr;
  size_t saved_size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &out_ptr, &saved_size));
  std::vector<uint8_t> saved_data(static_cast<const uint8_t *>(out_ptr),
      static_cast<const uint8_t *>(out_ptr) + saved_size);
  gimg_stream_destroy(out_s);
  out_s = nullptr;
  png_test::write_png_output(
      "roundtrip_1x1_rgba.png", saved_data.data(), saved_data.size());

  GIMG_Stream * s2 = nullptr;
  r = gimg_stream_create_memory(saved_data.data(), saved_data.size(), &s2);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc2 = nullptr;
  r = gimg_doc_load(s2, nullptr, nullptr, &doc2);
  ASSERT_EQ(r, GIMG_OK);
  gimg_stream_destroy(s2);

  GIMG_Raster * orig = nullptr;
  r = gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &orig);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(orig, nullptr);

  GIMG_Raster * decoded = nullptr;
  r = gimg_item_decode(gimg_doc_item(doc2, 0), nullptr, &decoded);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(decoded, nullptr);

  EXPECT_TRUE(png_test::rasters_equal(orig, decoded))
      << "Round-trip RGBA pixel data must match";

  gimg_raster_destroy(decoded);
  gimg_raster_destroy(orig);
  gimg_doc_destroy(doc2);
  gimg_doc_destroy(doc);
}

TEST(PngEncode, RoundTrip16BitGray) {
  std::vector<uint8_t> buf;
  ASSERT_TRUE(png_test::load_png_file("png_16bit_gray.png", buf))
      << "Run tests/data/png/generate.py";

  GIMG_Stream * s = nullptr;
  GIMG_Result r = gimg_stream_create_memory(buf.data(), buf.size(), &s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc = nullptr;
  r = gimg_doc_load(s, nullptr, nullptr, &doc);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc, nullptr);
  gimg_stream_destroy(s);
  s = nullptr;

  GIMG_Stream * out_s = nullptr;
  r = gimg_stream_create_memory_output(&out_s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(doc, out_s, "png", &opts, &report);
  ASSERT_EQ(r, GIMG_OK) << "save 16-bit grayscale";
  EXPECT_GT(report.bytes_written, 0u);

  const void * out_ptr = nullptr;
  size_t saved_size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &out_ptr, &saved_size));
  std::vector<uint8_t> saved_data(static_cast<const uint8_t *>(out_ptr),
      static_cast<const uint8_t *>(out_ptr) + saved_size);
  gimg_stream_destroy(out_s);
  out_s = nullptr;

  GIMG_Stream * s2 = nullptr;
  r = gimg_stream_create_memory(saved_data.data(), saved_data.size(), &s2);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc2 = nullptr;
  r = gimg_doc_load(s2, nullptr, nullptr, &doc2);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc2, nullptr);
  gimg_stream_destroy(s2);

  GIMG_Raster * orig = nullptr;
  r = gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &orig);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(orig, nullptr);
  GIMG_Raster * decoded = nullptr;
  r = gimg_item_decode(gimg_doc_item(doc2, 0), nullptr, &decoded);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(decoded, nullptr);

  EXPECT_TRUE(png_test::rasters_equal(orig, decoded))
      << "Round-trip 16-bit grayscale pixel data must match";

  gimg_raster_destroy(decoded);
  gimg_raster_destroy(orig);
  gimg_doc_destroy(doc2);
  gimg_doc_destroy(doc);
}

TEST(PngEncode, RoundTrip16BitRgba) {
  std::vector<uint8_t> buf;
  ASSERT_TRUE(png_test::load_png_file("png_16bit_rgba.png", buf))
      << "Run tests/data/png/generate.py";

  GIMG_Stream * s = nullptr;
  GIMG_Result r = gimg_stream_create_memory(buf.data(), buf.size(), &s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc = nullptr;
  r = gimg_doc_load(s, nullptr, nullptr, &doc);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc, nullptr);
  gimg_stream_destroy(s);
  s = nullptr;

  GIMG_Stream * out_s = nullptr;
  r = gimg_stream_create_memory_output(&out_s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(doc, out_s, "png", &opts, &report);
  ASSERT_EQ(r, GIMG_OK) << "save 16-bit RGBA";
  EXPECT_GT(report.bytes_written, 0u);

  const void * out_ptr = nullptr;
  size_t saved_size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &out_ptr, &saved_size));
  std::vector<uint8_t> saved_data(static_cast<const uint8_t *>(out_ptr),
      static_cast<const uint8_t *>(out_ptr) + saved_size);
  gimg_stream_destroy(out_s);
  out_s = nullptr;

  GIMG_Stream * s2 = nullptr;
  r = gimg_stream_create_memory(saved_data.data(), saved_data.size(), &s2);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc2 = nullptr;
  r = gimg_doc_load(s2, nullptr, nullptr, &doc2);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc2, nullptr);
  gimg_stream_destroy(s2);

  GIMG_Raster * orig = nullptr;
  r = gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &orig);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(orig, nullptr);
  GIMG_Raster * decoded = nullptr;
  r = gimg_item_decode(gimg_doc_item(doc2, 0), nullptr, &decoded);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(decoded, nullptr);

  EXPECT_TRUE(png_test::rasters_equal(orig, decoded))
      << "Round-trip 16-bit RGBA pixel data must match";

  gimg_raster_destroy(decoded);
  gimg_raster_destroy(orig);
  gimg_doc_destroy(doc2);
  gimg_doc_destroy(doc);
}

TEST(PngEncode, RoundTrip1x1Rgb) {
  std::vector<uint8_t> buf;
  ASSERT_TRUE(png_test::load_png_file("png_1x1_rgb.png", buf))
      << "Run tests/data/png/generate.py";

  GIMG_Stream * s = nullptr;
  GIMG_Result r = gimg_stream_create_memory(buf.data(), buf.size(), &s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc = nullptr;
  r = gimg_doc_load(s, nullptr, nullptr, &doc);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc, nullptr);
  gimg_stream_destroy(s);
  s = nullptr;

  GIMG_Stream * out_s = nullptr;
  r = gimg_stream_create_memory_output(&out_s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(doc, out_s, "png", &opts, &report);
  ASSERT_EQ(r, GIMG_OK) << "save RGB (color_type 2) round-trip";
  EXPECT_GT(report.bytes_written, 0u);

  const void * out_ptr = nullptr;
  size_t saved_size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &out_ptr, &saved_size));
  std::vector<uint8_t> saved_data(static_cast<const uint8_t *>(out_ptr),
      static_cast<const uint8_t *>(out_ptr) + saved_size);
  gimg_stream_destroy(out_s);
  out_s = nullptr;
  png_test::write_png_output(
      "roundtrip_1x1_rgb.png", saved_data.data(), saved_data.size());

  GIMG_Stream * s2 = nullptr;
  r = gimg_stream_create_memory(saved_data.data(), saved_data.size(), &s2);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc2 = nullptr;
  r = gimg_doc_load(s2, nullptr, nullptr, &doc2);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc2, nullptr);
  gimg_stream_destroy(s2);

  GIMG_Raster * orig = nullptr;
  r = gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &orig);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(orig, nullptr);
  GIMG_Raster * decoded = nullptr;
  r = gimg_item_decode(gimg_doc_item(doc2, 0), nullptr, &decoded);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(decoded, nullptr);

  EXPECT_TRUE(png_test::rasters_equal(orig, decoded))
      << "Round-trip RGB (color_type 2) pixel data must match";

  gimg_raster_destroy(decoded);
  gimg_raster_destroy(orig);
  gimg_doc_destroy(doc2);
  gimg_doc_destroy(doc);
}

TEST(PngEncode, RoundTrip16BitRgb) {
  std::vector<uint8_t> buf;
  ASSERT_TRUE(png_test::load_png_file("png_16bit_rgb.png", buf))
      << "Run tests/data/png/generate.py";

  GIMG_Stream * s = nullptr;
  GIMG_Result r = gimg_stream_create_memory(buf.data(), buf.size(), &s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc = nullptr;
  r = gimg_doc_load(s, nullptr, nullptr, &doc);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc, nullptr);
  gimg_stream_destroy(s);
  s = nullptr;

  GIMG_Stream * out_s = nullptr;
  r = gimg_stream_create_memory_output(&out_s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(doc, out_s, "png", &opts, &report);
  ASSERT_EQ(r, GIMG_OK) << "save 16-bit RGB round-trip";
  EXPECT_GT(report.bytes_written, 0u);

  const void * out_ptr = nullptr;
  size_t saved_size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &out_ptr, &saved_size));
  std::vector<uint8_t> saved_data(static_cast<const uint8_t *>(out_ptr),
      static_cast<const uint8_t *>(out_ptr) + saved_size);
  gimg_stream_destroy(out_s);
  out_s = nullptr;

  GIMG_Stream * s2 = nullptr;
  r = gimg_stream_create_memory(saved_data.data(), saved_data.size(), &s2);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc2 = nullptr;
  r = gimg_doc_load(s2, nullptr, nullptr, &doc2);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc2, nullptr);
  gimg_stream_destroy(s2);

  GIMG_Raster * orig = nullptr;
  r = gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &orig);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(orig, nullptr);
  GIMG_Raster * decoded = nullptr;
  r = gimg_item_decode(gimg_doc_item(doc2, 0), nullptr, &decoded);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(decoded, nullptr);

  EXPECT_TRUE(png_test::rasters_equal(orig, decoded))
      << "Round-trip 16-bit RGB pixel data must match";

  gimg_raster_destroy(decoded);
  gimg_raster_destroy(orig);
  gimg_doc_destroy(doc2);
  gimg_doc_destroy(doc);
}

TEST(PngEncode, RoundTrip1x1Grayalpha) {
  std::vector<uint8_t> buf;
  ASSERT_TRUE(png_test::load_png_file("png_1x1_grayalpha.png", buf))
      << "Run tests/data/png/generate.py";

  GIMG_Stream * s = nullptr;
  GIMG_Result r = gimg_stream_create_memory(buf.data(), buf.size(), &s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc = nullptr;
  r = gimg_doc_load(s, nullptr, nullptr, &doc);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc, nullptr);
  gimg_stream_destroy(s);
  s = nullptr;

  GIMG_Stream * out_s = nullptr;
  r = gimg_stream_create_memory_output(&out_s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(doc, out_s, "png", &opts, &report);
  ASSERT_EQ(r, GIMG_OK) << "save grayscale+alpha (color_type 4) round-trip";
  EXPECT_GT(report.bytes_written, 0u);

  const void * out_ptr = nullptr;
  size_t saved_size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &out_ptr, &saved_size));
  std::vector<uint8_t> saved_data(static_cast<const uint8_t *>(out_ptr),
      static_cast<const uint8_t *>(out_ptr) + saved_size);
  gimg_stream_destroy(out_s);
  out_s = nullptr;
  png_test::write_png_output(
      "roundtrip_1x1_grayalpha.png", saved_data.data(), saved_data.size());

  GIMG_Stream * s2 = nullptr;
  r = gimg_stream_create_memory(saved_data.data(), saved_data.size(), &s2);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc2 = nullptr;
  r = gimg_doc_load(s2, nullptr, nullptr, &doc2);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc2, nullptr);
  gimg_stream_destroy(s2);

  GIMG_Raster * orig = nullptr;
  r = gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &orig);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(orig, nullptr);
  GIMG_Raster * decoded = nullptr;
  r = gimg_item_decode(gimg_doc_item(doc2, 0), nullptr, &decoded);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(decoded, nullptr);

  EXPECT_TRUE(png_test::rasters_equal(orig, decoded))
      << "Round-trip grayscale+alpha (color_type 4) pixel data must match";

  gimg_raster_destroy(decoded);
  gimg_raster_destroy(orig);
  gimg_doc_destroy(doc2);
  gimg_doc_destroy(doc);
}

TEST(PngEncode, RoundTrip16BitGrayalpha) {
  std::vector<uint8_t> buf;
  ASSERT_TRUE(png_test::load_png_file("png_16bit_grayalpha.png", buf))
      << "Run tests/data/png/generate.py";

  GIMG_Stream * s = nullptr;
  GIMG_Result r = gimg_stream_create_memory(buf.data(), buf.size(), &s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc = nullptr;
  r = gimg_doc_load(s, nullptr, nullptr, &doc);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc, nullptr);
  gimg_stream_destroy(s);
  s = nullptr;

  GIMG_Stream * out_s = nullptr;
  r = gimg_stream_create_memory_output(&out_s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(doc, out_s, "png", &opts, &report);
  ASSERT_EQ(r, GIMG_OK) << "save 16-bit grayscale+alpha round-trip";
  EXPECT_GT(report.bytes_written, 0u);

  const void * out_ptr = nullptr;
  size_t saved_size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &out_ptr, &saved_size));
  std::vector<uint8_t> saved_data(static_cast<const uint8_t *>(out_ptr),
      static_cast<const uint8_t *>(out_ptr) + saved_size);
  gimg_stream_destroy(out_s);
  out_s = nullptr;

  GIMG_Stream * s2 = nullptr;
  r = gimg_stream_create_memory(saved_data.data(), saved_data.size(), &s2);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc2 = nullptr;
  r = gimg_doc_load(s2, nullptr, nullptr, &doc2);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc2, nullptr);
  gimg_stream_destroy(s2);

  GIMG_Raster * orig = nullptr;
  r = gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &orig);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(orig, nullptr);
  GIMG_Raster * decoded = nullptr;
  r = gimg_item_decode(gimg_doc_item(doc2, 0), nullptr, &decoded);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(decoded, nullptr);

  EXPECT_TRUE(png_test::rasters_equal(orig, decoded))
      << "Round-trip 16-bit grayscale+alpha pixel data must match";

  gimg_raster_destroy(decoded);
  gimg_raster_destroy(orig);
  gimg_doc_destroy(doc2);
  gimg_doc_destroy(doc);
}

TEST(PngEncode, RoundTripPalette) {
  std::vector<uint8_t> buf;
  ASSERT_TRUE(png_test::load_png_file("png_1x1_palette.png", buf))
      << "Run tests/data/png/generate.py";

  GIMG_Stream * s = nullptr;
  GIMG_Result r = gimg_stream_create_memory(buf.data(), buf.size(), &s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc = nullptr;
  r = gimg_doc_load(s, nullptr, nullptr, &doc);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc, nullptr);
  gimg_stream_destroy(s);
  s = nullptr;

  GIMG_Stream * out_s = nullptr;
  r = gimg_stream_create_memory_output(&out_s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(doc, out_s, "png", &opts, &report);
  ASSERT_EQ(r, GIMG_OK) << "save palette (PLTE + tRNS)";
  EXPECT_GT(report.bytes_written, 0u);

  const void * out_ptr = nullptr;
  size_t saved_size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &out_ptr, &saved_size));
  std::vector<uint8_t> saved_data(static_cast<const uint8_t *>(out_ptr),
      static_cast<const uint8_t *>(out_ptr) + saved_size);
  gimg_stream_destroy(out_s);
  out_s = nullptr;

  GIMG_Stream * s2 = nullptr;
  r = gimg_stream_create_memory(saved_data.data(), saved_data.size(), &s2);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc2 = nullptr;
  r = gimg_doc_load(s2, nullptr, nullptr, &doc2);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc2, nullptr);
  gimg_stream_destroy(s2);

  GIMG_Raster * orig = nullptr;
  r = gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &orig);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(orig, nullptr);
  GIMG_Raster * decoded = nullptr;
  r = gimg_item_decode(gimg_doc_item(doc2, 0), nullptr, &decoded);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(decoded, nullptr);

  EXPECT_TRUE(png_test::rasters_equal(orig, decoded))
      << "Round-trip palette + tRNS pixel data must match";

  gimg_raster_destroy(decoded);
  gimg_raster_destroy(orig);
  gimg_doc_destroy(doc2);
  gimg_doc_destroy(doc);
}

TEST(PngEncode, SaveWithPreserveAllKeepsExif) {
  std::vector<uint8_t> buf;
  ASSERT_TRUE(png_test::load_png_file("png_exif.png", buf))
      << "Run tests/data/png/generate.py";

  GIMG_Stream * s = nullptr;
  GIMG_Result r = gimg_stream_create_memory(buf.data(), buf.size(), &s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc = nullptr;
  r = gimg_doc_load(s, nullptr, nullptr, &doc);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc, nullptr);
  gimg_stream_destroy(s);
  s = nullptr;

  GIMG_Stream * out_s = nullptr;
  r = gimg_stream_create_memory_output(&out_s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(doc, out_s, "png", &opts, &report);
  /* See RoundTrip1x1Gray. A save that refuses under PRESERVE_ALL is exactly
   * what this test is for. */
  ASSERT_EQ(r, GIMG_OK) << "this library read this PNG and will not write it";

  const void * out_ptr = nullptr;
  size_t saved_size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &out_ptr, &saved_size));
  std::vector<uint8_t> saved_data(static_cast<const uint8_t *>(out_ptr),
      static_cast<const uint8_t *>(out_ptr) + saved_size);
  gimg_stream_destroy(out_s);
  out_s = nullptr;
  png_test::write_png_output(
      "preserve_exif.png", saved_data.data(), saved_data.size());
  gimg_doc_destroy(doc);

  // Re-load and verify eXIf is present
  GIMG_Stream * s2 = nullptr;
  r = gimg_stream_create_memory(saved_data.data(), saved_data.size(), &s2);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc2 = nullptr;
  r = gimg_doc_load(s2, nullptr, nullptr, &doc2);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc2, nullptr);
  gimg_stream_destroy(s2);

  GIMG_Meta_Raw * raw = gimg_doc_meta_raw(doc2);
  ASSERT_NE(raw, nullptr);
  size_t exif_size = 0;
  r = gimg_meta_raw_get(raw, "png", 0x65584966u, nullptr, &exif_size);
  EXPECT_EQ(r, GIMG_OK);
  EXPECT_EQ(exif_size, 6u) << "eXIf preserved after save with PRESERVE_ALL";

  gimg_doc_destroy(doc2);
}

TEST(PngEncode, SaveWithDropAllStripsMetadata) {
  std::vector<uint8_t> buf;
  ASSERT_TRUE(png_test::load_png_file("png_exif.png", buf))
      << "Run tests/data/png/generate.py";

  GIMG_Stream * s = nullptr;
  GIMG_Result r = gimg_stream_create_memory(buf.data(), buf.size(), &s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc = nullptr;
  r = gimg_doc_load(s, nullptr, nullptr, &doc);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc, nullptr);
  gimg_stream_destroy(s);
  s = nullptr;

  GIMG_Stream * out_s = nullptr;
  r = gimg_stream_create_memory_output(&out_s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_DROP_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(doc, out_s, "png", &opts, &report);
  ASSERT_EQ(r, GIMG_OK);
  gimg_doc_destroy(doc);

  const void * out_ptr = nullptr;
  size_t saved_size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &out_ptr, &saved_size));
  std::vector<uint8_t> saved_data(static_cast<const uint8_t *>(out_ptr),
      static_cast<const uint8_t *>(out_ptr) + saved_size);
  gimg_stream_destroy(out_s);

  // Re-load: eXIf must not be present (stripped by DROP_ALL).
  GIMG_Stream * s2 = nullptr;
  r = gimg_stream_create_memory(saved_data.data(), saved_data.size(), &s2);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc2 = nullptr;
  r = gimg_doc_load(s2, nullptr, nullptr, &doc2);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc2, nullptr);
  gimg_stream_destroy(s2);

  GIMG_Meta_Raw * raw = gimg_doc_meta_raw(doc2);
  // With DROP_ALL, either no meta_raw or no eXIf in it.
  if (raw) {
    size_t exif_size = 0;
    r = gimg_meta_raw_get(raw, "png", 0x65584966u, nullptr, &exif_size);
    EXPECT_NE(r, GIMG_OK);
    EXPECT_EQ(exif_size, 0u)
        << "eXIf must be stripped when saving with DROP_ALL";
  }
  gimg_doc_destroy(doc2);
}

namespace {

using exif_test::exif_has_gps_tag;
using exif_test::exif_ifd0_entry_count;
using exif_test::make_exif_with_gps;
using exif_test::replace_exif_chunk;

/** Load png_exif.png, swap in `exif`, save under `policy`, return the eXIf. */
bool round_trip_exif(const std::vector<uint8_t> & exif,
    GIMG_Meta_Policy policy, std::vector<uint8_t> & out_exif) {
  std::vector<uint8_t> file;
  if (!png_test::load_png_file("png_exif.png", file)) { return false; }
  if (!replace_exif_chunk(file, exif)) { return false; }

  GIMG_Stream * in = nullptr;
  if (gimg_stream_create_memory(file.data(), file.size(), &in) != GIMG_OK) {
    return false;
  }
  GIMG_Doc * doc = nullptr;
  GIMG_Result r = gimg_doc_load(in, nullptr, nullptr, &doc);
  gimg_stream_destroy(in);
  if (r != GIMG_OK || !doc) { return false; }

  GIMG_Stream * out = nullptr;
  if (gimg_stream_create_memory_output(&out) != GIMG_OK) {
    gimg_doc_destroy(doc);
    return false;
  }
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = policy;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(doc, out, "png", &opts, &report);
  gimg_doc_destroy(doc);
  if (r != GIMG_OK) { gimg_stream_destroy(out); return false; }

  const void * p = nullptr;
  size_t n = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &p, &n));
  std::vector<uint8_t> saved((const uint8_t *)p, (const uint8_t *)p + n);
  gimg_stream_destroy(out);

  GIMG_Stream * in2 = nullptr;
  if (gimg_stream_create_memory(saved.data(), saved.size(), &in2) != GIMG_OK) {
    return false;
  }
  GIMG_Doc * doc2 = nullptr;
  r = gimg_doc_load(in2, nullptr, nullptr, &doc2);
  gimg_stream_destroy(in2);
  if (r != GIMG_OK || !doc2) { return false; }
  GIMG_Meta_Raw * raw = gimg_doc_meta_raw(doc2);
  size_t sz = 0;
  if (!raw || gimg_meta_raw_get(raw, "png", 0x65584966u, nullptr, &sz) !=
          GIMG_OK) {
    gimg_doc_destroy(doc2);
    return false;
  }
  out_exif.assign(sz, 0);
  r = gimg_meta_raw_get(raw, "png", 0x65584966u, out_exif.data(), &sz);
  out_exif.resize(sz);
  gimg_doc_destroy(doc2);
  return r == GIMG_OK;
}

} // namespace

namespace {
/** Build a doc in memory, attach `exif` as its eXIf, save PNG under `policy`,
 * and return the eXIf chunk payload the writer emitted (empty if none). */
bool fresh_doc_exif(const std::vector<uint8_t> & exif, GIMG_Meta_Policy policy,
    std::vector<uint8_t> & out_exif, GIMG_Result * out_save) {
  out_exif.clear();
  GIMG_Doc * doc = nullptr;
  if (gimg_doc_create(&doc) != GIMG_OK) { return false; }
  GIMG_Raster * raster = nullptr;
  if (gimg_raster_create(4, 3, &GIMG_PIXEL_GRAY8, GIMG_RASTER_OWNED, NULL, 0,
          &raster) != GIMG_OK) {
    gimg_doc_destroy(doc);
    return false;
  }
  memset(gimg_raster_pixels(raster), 0x55,
      gimg_raster_stride_bytes(raster) * 3u);
  EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, 0), raster));
  // A fresh doc has no raw-metadata block until something asks for one;
  // gimg_doc_meta_raw only reports what is there.
  GIMG_Meta_Raw * raw = nullptr;
  if (gimg_doc_ensure_meta_raw(doc, &raw) != GIMG_OK || !raw) {
    gimg_doc_destroy(doc);
    return false;
  }
  if (gimg_meta_raw_attach(raw, "png", 0x65584966u, exif.data(), exif.size()) !=
      GIMG_OK) {
    gimg_doc_destroy(doc);
    return false;
  }
  GIMG_Stream * out = nullptr;
  if (gimg_stream_create_memory_output(&out) != GIMG_OK) {
    gimg_doc_destroy(doc);
    return false;
  }
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = policy;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  const GIMG_Result sr = gimg_doc_save(doc, out, "png", &opts, &report);
  if (out_save) { *out_save = sr; }
  gimg_doc_destroy(doc);
  if (sr != GIMG_OK) { gimg_stream_destroy(out); return true; }
  const void * p = nullptr;
  size_t n = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &p, &n));
  const std::vector<uint8_t> saved(
      (const uint8_t *)p, (const uint8_t *)p + n);
  gimg_stream_destroy(out);
  for (size_t i = 8; i + 8 < saved.size();) {
    const unsigned len = ((unsigned)saved[i] << 24) |
        ((unsigned)saved[i + 1] << 16) | ((unsigned)saved[i + 2] << 8) |
        (unsigned)saved[i + 3];
    if (memcmp(&saved[i + 4], "eXIf", 4) == 0) {
      out_exif.assign(saved.begin() + (long)i + 8,
          saved.begin() + (long)i + 8 + (long)len);
      break;
    }
    i += 12u + len;
  }
  return true;
}
} // namespace

// A document built in memory rather than loaded from a PNG still carries Exif
// through a save: gimg_doc_meta_raw is public and gimg_meta_raw_attach fills
// it, which is how a caller who made an image attaches Exif to it.  The writer
// takes a different branch for that case - there is no gimg_png_doc_state_t to
// read the chunk back out of - and every existing Exif test here loads
// png_exif.png first, so that branch and the two Exif policies inside it had
// never run.
TEST(PngEncode, ExifAttachedToADocumentBuiltInMemoryIsWrittenAndFiltered) {
  const std::vector<uint8_t> exif = make_exif_with_gps();
  ASSERT_TRUE(exif_has_gps_tag(exif)) << "the fixture must start with GPS";

  // The control: the chunk is written at all, and keeps its GPS.
  std::vector<uint8_t> kept;
  GIMG_Result sr = GIMG_ERR_INTERNAL;
  ASSERT_TRUE(fresh_doc_exif(exif, GIMG_META_PRESERVE_ALL, kept, &sr));
  ASSERT_EQ(sr, GIMG_OK);
  ASSERT_FALSE(kept.empty())
      << "no eXIf chunk: a doc built in memory lost its Exif on save";
  EXPECT_TRUE(exif_has_gps_tag(kept));
  EXPECT_EQ(exif_ifd0_entry_count(kept), 3);

  // The policy is applied on this branch too.
  std::vector<uint8_t> stripped;
  ASSERT_TRUE(fresh_doc_exif(exif, GIMG_META_STRIP_GPS, stripped, &sr));
  ASSERT_EQ(sr, GIMG_OK);
  ASSERT_FALSE(stripped.empty()) << "STRIP_GPS removes GPS, not all Exif";
  EXPECT_FALSE(exif_has_gps_tag(stripped)) << "STRIP_GPS left tag 0x8825";
  EXPECT_EQ(exif_ifd0_entry_count(stripped), 2);
  EXPECT_LT(stripped.size(), kept.size());

  // NORMALIZE_EXIF rewrites rather than drops.
  std::vector<uint8_t> normalized;
  ASSERT_TRUE(fresh_doc_exif(exif, GIMG_META_NORMALIZE_EXIF, normalized, &sr));
  ASSERT_EQ(sr, GIMG_OK);
  EXPECT_FALSE(normalized.empty())
      << "NORMALIZE_EXIF dropped the chunk instead of rewriting it";
}

// gimg_doc_copy is documented as not copying codec_private - "the result is a
// synthetic document" - while deep-copying meta_raw.  So copying a PNG that
// carries Exif and saving the copy is the ordinary route into the same
// stateless branch, and is exactly the "save variants" use the copy function
// names.  The Exif has to survive that, or copying a document quietly loses
// metadata it says it copied.
TEST(PngEncode, ACopiedDocumentKeepsTheExifItsOriginalCarried) {
  std::vector<uint8_t> file;
  ASSERT_TRUE(png_test::load_png_file("png_exif.png", file));
  const std::vector<uint8_t> exif = make_exif_with_gps();
  ASSERT_TRUE(replace_exif_chunk(file, exif));

  GIMG_Stream * in = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(file.data(), file.size(), &in), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(in, nullptr, nullptr, &doc), GIMG_OK);
  gimg_stream_destroy(in);
  // The raster has to be decoded before the copy: a copy takes attached
  // rasters, and an item that was loaded but never decoded copies as an item
  // with no raster.
  ASSERT_EQ(gimg_item_ensure_decoded(gimg_doc_item(doc, 0), nullptr), GIMG_OK);

  GIMG_Doc * copy = nullptr;
  ASSERT_EQ(gimg_doc_copy(doc, &copy), GIMG_OK);
  gimg_doc_destroy(doc);
  ASSERT_NE(copy, nullptr);

  GIMG_Stream * out = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  ASSERT_EQ(gimg_doc_save(copy, out, "png", &opts, &report), GIMG_OK);
  gimg_doc_destroy(copy);
  const void * p = nullptr;
  size_t n = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &p, &n));
  const std::vector<uint8_t> saved(
      (const uint8_t *)p, (const uint8_t *)p + n);
  gimg_stream_destroy(out);

  std::vector<uint8_t> got;
  for (size_t i = 8; i + 8 < saved.size();) {
    const unsigned len = ((unsigned)saved[i] << 24) |
        ((unsigned)saved[i + 1] << 16) | ((unsigned)saved[i + 2] << 8) |
        (unsigned)saved[i + 3];
    if (memcmp(&saved[i + 4], "eXIf", 4) == 0) {
      got.assign(saved.begin() + (long)i + 8,
          saved.begin() + (long)i + 8 + (long)len);
      break;
    }
    i += 12u + len;
  }
  ASSERT_FALSE(got.empty()) << "the copy was saved without its eXIf chunk";
  EXPECT_TRUE(exif_has_gps_tag(got));
  EXPECT_EQ(exif_ifd0_entry_count(got), 3);
}

/**
 * The control: without the policy, the GPS pointer survives a save.
 *
 * Without this, "no GPS after STRIP_GPS" is satisfied by a writer that drops
 * Exif altogether, or by one that never had it - which is exactly how the
 * previous test passed against a six-byte payload.
 */
TEST(PngEncode, PreserveAllKeepsTheGpsPointer) {
  const std::vector<uint8_t> exif = make_exif_with_gps();
  ASSERT_TRUE(exif_has_gps_tag(exif)) << "the fixture must start with GPS";
  ASSERT_EQ(exif_ifd0_entry_count(exif), 3);

  std::vector<uint8_t> got;
  ASSERT_TRUE(round_trip_exif(exif, GIMG_META_PRESERVE_ALL, got));
  EXPECT_TRUE(exif_has_gps_tag(got))
      << "PRESERVE_ALL must not remove the GPS IFD pointer";
  EXPECT_EQ(exif_ifd0_entry_count(got), 3);
}

/** STRIP_GPS removes the GPS pointer and leaves the other two tags. */
TEST(PngEncode, StripGpsRemovesTheGpsIfdAndKeepsTheRest) {
  const std::vector<uint8_t> exif = make_exif_with_gps();
  std::vector<uint8_t> got;
  ASSERT_TRUE(round_trip_exif(exif, GIMG_META_STRIP_GPS, got));

  EXPECT_FALSE(exif_has_gps_tag(got))
      << "STRIP_GPS left tag 0x8825 in IFD0";
  EXPECT_EQ(exif_ifd0_entry_count(got), 2)
      << "STRIP_GPS must remove exactly the GPS entry, leaving Orientation "
         "and ResolutionUnit";
  EXPECT_LT(got.size(), exif.size())
      << "the GPS IFD and its rational payload should be gone too";
}

/**
 * Exif this library cannot parse makes an Exif policy fail the save.
 *
 * png_exif.png carries a six-byte eXIf payload of 00 01 02 03 04 05, which is
 * below GIMG_EXIF_MIN_SIZE.  The policy asks for GPS to be removed and there
 * is no way to honour that on bytes we cannot read, so the save reports
 * GIMG_ERR_CORRUPT.  The two alternatives were both worse: writing the
 * payload through hands back exactly what the caller asked to have removed,
 * and dropping the chunk destroys metadata whose only fault is that we did
 * not understand it.  Neither is something the caller can detect.
 *
 * This test previously asserted the opposite - that the save succeeded and
 * the payload survived - under the name SaveWithStripGpsStripsOnlyGps, and it
 * passed because gimg_exif_strip_gps() refused the payload on entry and the
 * writer silently kept the original.
 */
TEST(PngEncode, AnExifPolicyFailsOnExifItCannotParse) {
  std::vector<uint8_t> buf;
  ASSERT_TRUE(png_test::load_png_file("png_exif.png", buf))
      << "Run tests/data/png/generate.py";
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(buf.data(), buf.size(), &s), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(s, nullptr, nullptr, &doc), GIMG_OK);
  ASSERT_NE(doc, nullptr);
  gimg_stream_destroy(s);

  for (const GIMG_Meta_Policy policy :
      {GIMG_META_STRIP_GPS, GIMG_META_NORMALIZE_EXIF}) {
    GIMG_Stream * out = nullptr;
    ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
    GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
    opts.metadata_policy = policy;
    GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
    EXPECT_EQ(gimg_doc_save(doc, out, "png", &opts, &report), GIMG_ERR_CORRUPT)
        << "policy " << (int)policy
        << " must report that it could not be applied";
    gimg_stream_destroy(out);
  }

  // The control: the same document saves cleanly when nothing is asked of the
  // Exif, and the payload it could not parse is still there afterwards.  The
  // refusal above is a refusal to act, not a refusal to save.
  GIMG_Stream * out = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Options keep = GIMG_SAVE_OPTIONS_INIT;
  keep.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  ASSERT_EQ(gimg_doc_save(doc, out, "png", &keep, &report), GIMG_OK);
  const void * p = nullptr;
  size_t n = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &p, &n));
  std::vector<uint8_t> saved((const uint8_t *)p, (const uint8_t *)p + n);
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);

  GIMG_Stream * s2 = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(saved.data(), saved.size(), &s2), GIMG_OK);
  GIMG_Doc * doc2 = nullptr;
  ASSERT_EQ(gimg_doc_load(s2, nullptr, nullptr, &doc2), GIMG_OK);
  gimg_stream_destroy(s2);
  GIMG_Meta_Raw * raw = gimg_doc_meta_raw(doc2);
  ASSERT_NE(raw, nullptr);
  size_t exif_size = 0;
  EXPECT_EQ(gimg_meta_raw_get(raw, "png", 0x65584966u, nullptr, &exif_size),
      GIMG_OK)
      << "PRESERVE_ALL must keep the payload it cannot parse";
  EXPECT_EQ(exif_size, 6u);
  gimg_doc_destroy(doc2);
}

/**
 * NORMALIZE_EXIF keeps the Exif and resets Orientation to 1.
 *
 * This replaces a test of the same name that ran against png_exif.png's
 * six-byte payload and asserted only that six bytes came back.  It could not
 * see what normalizing does, because gimg_exif_normalize() refused the input
 * before doing any of it.  The blob here carries Orientation 6 (rotate 90),
 * which is the value the policy exists to rewrite.
 */
TEST(PngEncode, NormalizeExifResetsOrientationAndKeepsTheRest) {
  std::vector<uint8_t> exif = make_exif_with_gps();
  // Orientation is IFD0's first entry; set its inline value to 6.
  const size_t orientation_value = 8u + 2u + 8u;
  ASSERT_EQ(exif[8u + 2u], 0x12);      // tag 0x0112, little-endian low byte
  ASSERT_EQ(exif[orientation_value], 1);
  exif[orientation_value] = 6;

  std::vector<uint8_t> got;
  ASSERT_TRUE(round_trip_exif(exif, GIMG_META_NORMALIZE_EXIF, got));
  ASSERT_EQ(got.size(), exif.size())
      << "NORMALIZE_EXIF edits in place; it must not resize the blob";
  EXPECT_EQ(got[orientation_value], 1)
      << "Orientation must be normalized to 1";
  EXPECT_TRUE(exif_has_gps_tag(got))
      << "NORMALIZE_EXIF is not STRIP_GPS; the GPS pointer stays";
  EXPECT_EQ(exif_ifd0_entry_count(got), 3);
}

TEST(PngEncode, SaveWithKeepRawOnlyOmitsKnownSemantic) {
  std::vector<uint8_t> buf;
  ASSERT_TRUE(png_test::load_png_file("png_exif.png", buf))
      << "Run tests/data/png/generate.py";
  GIMG_Stream * s = nullptr;
  GIMG_Result r = gimg_stream_create_memory(buf.data(), buf.size(), &s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc = nullptr;
  r = gimg_doc_load(s, nullptr, nullptr, &doc);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc, nullptr);
  gimg_stream_destroy(s);
  s = nullptr;

  GIMG_Stream * out_s = nullptr;
  r = gimg_stream_create_memory_output(&out_s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_KEEP_RAW_ONLY;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(doc, out_s, "png", &opts, &report);
  ASSERT_EQ(r, GIMG_OK);
  gimg_doc_destroy(doc);

  const void * out_ptr = nullptr;
  size_t saved_size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &out_ptr, &saved_size));
  std::vector<uint8_t> saved_data(static_cast<const uint8_t *>(out_ptr),
      static_cast<const uint8_t *>(out_ptr) + saved_size);
  gimg_stream_destroy(out_s);

  GIMG_Stream * s2 = nullptr;
  r = gimg_stream_create_memory(saved_data.data(), saved_data.size(), &s2);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc2 = nullptr;
  r = gimg_doc_load(s2, nullptr, nullptr, &doc2);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc2, nullptr);
  gimg_stream_destroy(s2);

  GIMG_Meta_Raw * raw = gimg_doc_meta_raw(doc2);
  if (raw) {
    size_t exif_size = 0;
    r = gimg_meta_raw_get(raw, "png", 0x65584966u, nullptr, &exif_size);
    EXPECT_NE(r, GIMG_OK);
    EXPECT_EQ(exif_size, 0u)
        << "eXIf (known semantic) must be omitted with KEEP_RAW_ONLY";
  }
  gimg_doc_destroy(doc2);
}

TEST(PngEncode, SaveWithKeepCommonOnlyRoundTripsColorOnly) {
  std::vector<uint8_t> buf;
  ASSERT_TRUE(png_test::load_png_file("png_srgb.png", buf))
      << "Run tests/data/png/generate.py";
  GIMG_Stream * s = nullptr;
  GIMG_Result r = gimg_stream_create_memory(buf.data(), buf.size(), &s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc = nullptr;
  r = gimg_doc_load(s, nullptr, nullptr, &doc);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc, nullptr);
  gimg_stream_destroy(s);
  s = nullptr;

  GIMG_Stream * out_s = nullptr;
  r = gimg_stream_create_memory_output(&out_s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_KEEP_COMMON_ONLY;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(doc, out_s, "png", &opts, &report);
  ASSERT_EQ(r, GIMG_OK);
  gimg_doc_destroy(doc);

  const void * out_ptr = nullptr;
  size_t saved_size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &out_ptr, &saved_size));
  std::vector<uint8_t> saved_data(static_cast<const uint8_t *>(out_ptr),
      static_cast<const uint8_t *>(out_ptr) + saved_size);
  gimg_stream_destroy(out_s);

  GIMG_Stream * s2 = nullptr;
  r = gimg_stream_create_memory(saved_data.data(), saved_data.size(), &s2);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc2 = nullptr;
  r = gimg_doc_load(s2, nullptr, nullptr, &doc2);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc2, nullptr);
  gimg_stream_destroy(s2);

  GIMG_Raster * raster = nullptr;
  r = gimg_item_decode(gimg_doc_item((GIMG_Doc *)doc2, 0), nullptr, &raster);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(raster, nullptr);
  const GCOL_Color_Info * info = gimg_raster_color_info_const(raster);
  EXPECT_NE(info, nullptr);
  if (info) {
    EXPECT_EQ(info->transfer, GCOL_TRANSFER_SRGB)
        << "KEEP_COMMON_ONLY should preserve sRGB from raster";
  }
  gimg_raster_destroy(raster);
  gimg_doc_destroy(doc2);
}

TEST(PngEncode, SaveInterlacedRoundTrip) {
  std::vector<uint8_t> buf;
  ASSERT_TRUE(png_test::load_png_file("png_1x1_rgba.png", buf))
      << "Run tests/data/png/generate.py";
  GIMG_Stream * s = nullptr;
  GIMG_Result r = gimg_stream_create_memory(buf.data(), buf.size(), &s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc = nullptr;
  r = gimg_doc_load(s, nullptr, nullptr, &doc);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc, nullptr);
  gimg_stream_destroy(s);
  s = nullptr;

  GIMG_Raster * ref_raster = nullptr;
  r = gimg_item_decode(gimg_doc_item((GIMG_Doc *)doc, 0), nullptr, &ref_raster);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(ref_raster, nullptr);

  GIMG_Stream * out_s = nullptr;
  r = gimg_stream_create_memory_output(&out_s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  opts.png_interlaced = 1;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(doc, out_s, "png", &opts, &report);
  ASSERT_EQ(r, GIMG_OK);
  gimg_doc_destroy(doc);

  const void * out_ptr = nullptr;
  size_t saved_size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &out_ptr, &saved_size));
  std::vector<uint8_t> saved_data(static_cast<const uint8_t *>(out_ptr),
      static_cast<const uint8_t *>(out_ptr) + saved_size);
  gimg_stream_destroy(out_s);

  GIMG_Stream * s2 = nullptr;
  r = gimg_stream_create_memory(saved_data.data(), saved_data.size(), &s2);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc2 = nullptr;
  r = gimg_doc_load(s2, nullptr, nullptr, &doc2);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc2, nullptr);
  gimg_stream_destroy(s2);

  GIMG_Raster * decoded = nullptr;
  r = gimg_item_decode(gimg_doc_item((GIMG_Doc *)doc2, 0), nullptr, &decoded);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(decoded, nullptr);
  EXPECT_TRUE(png_test::rasters_equal(ref_raster, decoded))
      << "Interlaced save round-trip should match original pixels";
  gimg_raster_destroy(ref_raster);
  gimg_raster_destroy(decoded);
  gimg_doc_destroy(doc2);
  png_test::write_png_output(
      "interlaced_roundtrip.png", saved_data.data(), saved_data.size());
}

/** Every fcTL/fdAT sequence number in stream order, and the fdAT count per
 * frame.  APNG numbers those two chunk types from one counter; IDAT carries no
 * number, because frame 0's data is the default image. */
struct ApngSequence {
  std::vector<uint32_t> numbers;
  size_t most_fdat_in_one_frame = 0;
};

ApngSequence ReadApngSequence(const std::vector<uint8_t> & png) {
  ApngSequence out;
  size_t i = 8, in_frame = 0;
  while (i + 8 <= png.size()) {
    const uint32_t len = (static_cast<uint32_t>(png[i]) << 24) |
        (static_cast<uint32_t>(png[i + 1]) << 16) |
        (static_cast<uint32_t>(png[i + 2]) << 8) |
        static_cast<uint32_t>(png[i + 3]);
    const std::string type(reinterpret_cast<const char *>(&png[i + 4]), 4);
    if ((type == "fcTL" || type == "fdAT") && i + 12 <= png.size()) {
      out.numbers.push_back((static_cast<uint32_t>(png[i + 8]) << 24) |
          (static_cast<uint32_t>(png[i + 9]) << 16) |
          (static_cast<uint32_t>(png[i + 10]) << 8) |
          static_cast<uint32_t>(png[i + 11]));
      if (type == "fcTL") {
        in_frame = 0;
      }
      else {
        in_frame++;
        if (in_frame > out.most_fdat_in_one_frame) {
          out.most_fdat_in_one_frame = in_frame;
        }
      }
    }
    if (type == "IEND") {
      break;
    }
    i += 12u + static_cast<size_t>(len);
  }
  return out;
}

/** A raster of incompressible noise, so its zlib stream does not fit one
 * chunk.  A gradient or a flat colour compresses to a few hundred bytes and
 * would never reach the 32 KiB split this test is about. */
GIMG_Raster * NoiseRaster(uint32_t w, uint32_t h, uint32_t seed) {
  GIMG_Raster * raster = nullptr;
  if (gimg_raster_create(w, h, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0,
          &raster) != GIMG_OK) {
    return nullptr;
  }
  auto * base = static_cast<uint8_t *>(gimg_raster_pixels(raster));
  const size_t stride = gimg_raster_stride_bytes(raster);
  uint32_t x32 = seed * 2654435761u + 1u;
  for (uint32_t y = 0; y < h; y++) {
    uint8_t * row = base + y * stride;
    for (uint32_t x = 0; x < w * 4u; x++) {
      x32 ^= x32 << 13;
      x32 ^= x32 >> 17;
      x32 ^= x32 << 5;
      row[x] = static_cast<uint8_t>(x32 & 0xFFu);
    }
  }
  return raster;
}

TEST(PngEncode, ApngSequenceNumbersSurviveAFrameSplitAcrossChunks) {
  // APNG numbers every fcTL and every fdAT from one counter, starting at 0.
  // The writer used to compute those from the frame index - 2*i-1 for an fcTL
  // and 2*i for its fdAT - which is only right when each frame's data fits in
  // a single fdAT.  The writer splits at 32 KiB, so the first frame larger
  // than that shifted every number after it: a 39-frame animation came out
  // with frame 2's fcTL numbered 3 where it should have been 7.
  //
  // This codec's own loader refused such a file, which is how it was found.
  // Pillow and ImageMagick both read it, because neither checks the numbering;
  // that leniency is why a round trip through an outside decoder did not
  // notice, and why the assertion here is on the numbers themselves rather
  // than only on whether the file loads.
  std::vector<GIMG_Raster *> frames;
  for (uint32_t i = 0; i < 3; i++) {
    GIMG_Raster * raster = NoiseRaster(128, 128, i + 1u);
    ASSERT_NE(raster, nullptr);
    frames.push_back(raster);
  }

  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_create(&doc), GIMG_OK);
  ASSERT_EQ(gimg_doc_set_item_count(doc, frames.size()), GIMG_OK);
  for (size_t i = 0; i < frames.size(); i++) {
    ASSERT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, i), frames[i]));
    ASSERT_EQ(GIMG_OK,
        gimg_item_set_frame_delay(gimg_doc_item(doc, i), 5, 100));
  }

  GIMG_Stream * out_s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&out_s), GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  ASSERT_EQ(gimg_doc_save(doc, out_s, "png", &opts, &report), GIMG_OK);
  const void * out_ptr = nullptr;
  size_t out_size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &out_ptr, &out_size));
  std::vector<uint8_t> saved(static_cast<const uint8_t *>(out_ptr),
      static_cast<const uint8_t *>(out_ptr) + out_size);
  gimg_stream_destroy(out_s);
  gimg_doc_destroy(doc);

  const ApngSequence seq = ReadApngSequence(saved);

  // Without this the test proves nothing: a frame that fits one fdAT is
  // numbered correctly by the old arithmetic too, so a quieter fixture would
  // pass against the bug.
  ASSERT_GT(seq.most_fdat_in_one_frame, 1u)
      << "the noise frames did not split across chunks, so this test is not "
         "exercising the case it exists for";

  ASSERT_FALSE(seq.numbers.empty());
  for (size_t i = 0; i < seq.numbers.size(); i++) {
    EXPECT_EQ(seq.numbers[i], static_cast<uint32_t>(i))
        << "fcTL/fdAT number " << i << " out of sequence";
  }

  // And the file this codec wrote is one it can read.
  GIMG_Stream * back = nullptr;
  ASSERT_EQ(
      gimg_stream_create_memory(saved.data(), saved.size(), &back), GIMG_OK);
  GIMG_Doc * reloaded = nullptr;
  EXPECT_EQ(gimg_doc_load(back, nullptr, nullptr, &reloaded), GIMG_OK);
  if (reloaded) {
    EXPECT_EQ(gimg_doc_item_count(reloaded), 3u);
    gimg_doc_destroy(reloaded);
  }
  gimg_stream_destroy(back);
}

TEST(PngEncode, ApngRoundTrip) {
  std::vector<uint8_t> buf;
  ASSERT_TRUE(png_test::load_png_file("png_apng_2frame.png", buf))
      << "Run tests/data/png/generate.py";

  GIMG_Stream * s = nullptr;
  GIMG_Result r = gimg_stream_create_memory(buf.data(), buf.size(), &s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc = nullptr;
  r = gimg_doc_load(s, nullptr, nullptr, &doc);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc, nullptr);
  EXPECT_EQ(gimg_doc_item_count(doc), 2u);
  gimg_stream_destroy(s);
  s = nullptr;

  GIMG_Stream * out_s = nullptr;
  r = gimg_stream_create_memory_output(&out_s);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(doc, out_s, "png", &opts, &report);
  ASSERT_EQ(r, GIMG_OK) << "APNG save";
  EXPECT_GT(report.bytes_written, 0u);

  const void * out_ptr = nullptr;
  size_t saved_size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &out_ptr, &saved_size));
  std::vector<uint8_t> saved_data(static_cast<const uint8_t *>(out_ptr),
      static_cast<const uint8_t *>(out_ptr) + saved_size);
  gimg_stream_destroy(out_s);
  gimg_doc_destroy(doc);

  // Re-load and verify frame count, timing, dispose/blend, and pixels.
  GIMG_Stream * s2 = nullptr;
  r = gimg_stream_create_memory(saved_data.data(), saved_data.size(), &s2);
  ASSERT_EQ(r, GIMG_OK);
  GIMG_Doc * doc2 = nullptr;
  r = gimg_doc_load(s2, nullptr, nullptr, &doc2);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(doc2, nullptr);
  EXPECT_EQ(gimg_doc_item_count(doc2), 2u);
  gimg_stream_destroy(s2);

  GIMG_Item * item0 = gimg_doc_item((GIMG_Doc *)doc2, 0);
  GIMG_Item * item1 = gimg_doc_item((GIMG_Doc *)doc2, 1);
  ASSERT_NE(item0, nullptr);
  ASSERT_NE(item1, nullptr);

  uint16_t num = 0, den = 0;
  ASSERT_EQ(GIMG_OK, gimg_item_frame_delay(item0, &num, &den));
  EXPECT_EQ(num, 50u);
  EXPECT_EQ(den, 100u);
  EXPECT_EQ(gimg_item_dispose_op(item0), GIMG_DISPOSE_NONE);
  EXPECT_EQ(gimg_item_blend_op(item0), GIMG_BLEND_SOURCE);

  ASSERT_EQ(GIMG_OK, gimg_item_frame_delay(item1, &num, &den));
  EXPECT_EQ(num, 25u);
  EXPECT_EQ(den, 100u);
  EXPECT_EQ(gimg_item_dispose_op(item1), GIMG_DISPOSE_BACKGROUND);
  EXPECT_EQ(gimg_item_blend_op(item1), GIMG_BLEND_SOURCE)
      << "the file said OVER, and the writer says SOURCE on purpose: the "
         "frames it writes are finished canvases, so OVER would composite "
         "them a second time. See AFrameAlreadyCompositedIsNotCompositedAgain";

  GIMG_Raster * r0 = nullptr;
  GIMG_Raster * r1 = nullptr;
  r = gimg_item_decode(item0, nullptr, &r0);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(r0, nullptr);
  r = gimg_item_decode(item1, nullptr, &r1);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(r1, nullptr);

  const unsigned char * px0 =
      static_cast<const unsigned char *>(gimg_raster_pixels_const(r0));
  const unsigned char * px1 =
      static_cast<const unsigned char *>(gimg_raster_pixels_const(r1));
  ASSERT_NE(px0, nullptr);
  ASSERT_NE(px1, nullptr);
  EXPECT_EQ(px0[0], 0) << "frame 0 gray";
  EXPECT_EQ(px1[0], 0x80) << "frame 1 gray";

  gimg_raster_destroy(r0);
  gimg_raster_destroy(r1);
  gimg_doc_destroy(doc2);
  png_test::write_png_output(
      "apng_2frame_roundtrip.png", saved_data.data(), saved_data.size());
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

// ---------------------------------------------------------------------------
// Saving at sample depths below 8 bits (palette and grayscale).
//
// PNG 7.2 packs samples of depth 1, 2 and 4 several to a byte, so a scanline
// is (width * bit_depth + 7) / 8 bytes and not width. A writer that stores one
// byte per pixel overruns every row it writes and declares a bit depth in IHDR
// that its own IDAT does not use.
//
// The fixtures are the interlaced/non-interlaced pairs from
// tests/data/png/generate.py; each is loaded, saved, and loaded again, and the
// pixels must survive. The saved files land in tests/out/png/ where
// verify_png_output.py reads them back with an independent decoder.
// ---------------------------------------------------------------------------

namespace {

struct SubByteSaveCase {
  const char * filename;
  uint8_t expect_bit_depth;  ///< IHDR byte 8 the writer should emit.
  uint8_t expect_color_type; ///< IHDR byte 9.
};

const SubByteSaveCase kSubByteSaveCases[] = {
    {"png_pal1_32x8.png", 1, 3},
    {"png_pal2_32x8.png", 2, 3},
    {"png_pal4_32x8.png", 4, 3},
    {"png_pal1_33x9.png", 1, 3},
    {"png_pal2_33x9.png", 2, 3},
    {"png_pal4_33x9.png", 4, 3},
    {"png_pal4_32x8_interlaced.png", 4, 3},
    {"png_pal2_33x9_interlaced.png", 2, 3},
    // Grayscale at the same depths. A frame that arrived below 8 bits goes
    // back out that way when every sample survives the rescaling of PNG 13.12
    // in both directions; widening it to 8 would be lossless but would make
    // the file several times larger for no reason.
    {"png_gray1_32x8.png", 1, 0},
    {"png_gray2_32x8.png", 2, 0},
    {"png_gray4_32x8.png", 4, 0},
    {"png_gray1_33x9.png", 1, 0},
    {"png_gray4_33x9.png", 4, 0},
    {"png_gray2_32x8_interlaced.png", 2, 0},
    {"png_gray4_33x9_interlaced.png", 4, 0},
};

} // namespace

TEST(PngEncode, SamplesBelowEightBitsRoundTripAndKeepTheirDepth) {
  for (const SubByteSaveCase & c : kSubByteSaveCases) {
    std::vector<uint8_t> buf;
    ASSERT_TRUE(png_test::load_png_file(c.filename, buf))
        << c.filename << " missing; run tests/data/png/generate.py";

    GIMG_Stream * s = nullptr;
    ASSERT_EQ(gimg_stream_create_memory(buf.data(), buf.size(), &s), GIMG_OK);
    GIMG_Doc * doc = nullptr;
    ASSERT_EQ(gimg_doc_load(s, nullptr, nullptr, &doc), GIMG_OK) << c.filename;
    gimg_stream_destroy(s);

    GIMG_Stream * out_s = nullptr;
    ASSERT_EQ(gimg_stream_create_memory_output(&out_s), GIMG_OK);
    GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
    opts.metadata_policy = GIMG_META_PRESERVE_ALL;
    GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
    ASSERT_EQ(gimg_doc_save(doc, out_s, "png", &opts, &report), GIMG_OK)
        << "save " << c.filename;

    const void * out_ptr = nullptr;
    size_t saved_size = 0;
    ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &out_ptr, &saved_size));
    std::vector<uint8_t> saved(static_cast<const uint8_t *>(out_ptr),
        static_cast<const uint8_t *>(out_ptr) + saved_size);
    gimg_stream_destroy(out_s);

    // IHDR payload starts at signature (8) + length (4) + type (4) = 16;
    // bit depth is byte 8 of the payload and color type byte 9. PNG 11.2.1.
    ASSERT_GT(saved.size(), 26u) << c.filename;
    EXPECT_EQ(saved[24], c.expect_bit_depth)
        << c.filename << ": IHDR bit depth";
    EXPECT_EQ(saved[25], c.expect_color_type)
        << c.filename << ": IHDR color type";

    GIMG_Stream * s2 = nullptr;
    ASSERT_EQ(gimg_stream_create_memory(saved.data(), saved.size(), &s2),
        GIMG_OK);
    GIMG_Doc * doc2 = nullptr;
    ASSERT_EQ(gimg_doc_load(s2, nullptr, nullptr, &doc2), GIMG_OK)
        << "reload " << c.filename;
    gimg_stream_destroy(s2);

    GIMG_Raster * orig = nullptr;
    ASSERT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &orig), GIMG_OK);
    GIMG_Raster * again = nullptr;
    ASSERT_EQ(gimg_item_decode(gimg_doc_item(doc2, 0), nullptr, &again),
        GIMG_OK);
    EXPECT_TRUE(png_test::rasters_equal(orig, again))
        << c.filename << ": pixels must survive a save at its own bit depth";

    std::string out_name = std::string("subbyte_") + c.filename;
    png_test::write_png_output(out_name.c_str(), saved.data(), saved.size());

    gimg_raster_destroy(again);
    gimg_raster_destroy(orig);
    gimg_doc_destroy(doc2);
    gimg_doc_destroy(doc);
  }
}

// ---------------------------------------------------------------------------
// Row filters (PNG 9, filter method 0).
//
// Every row carries a filter type byte, and the five types subtract a
// prediction drawn from the byte above, the byte to the left, both, or the
// Paeth choice among them. The encoder wrote type 0 on every row and no other,
// so four of the five had no producer at all and the sizes showed it.
//
// GIMG_Save_Options.png_filter pins one filter for testing; the default is the
// per-row choice PNG 12.8 recommends.
// ---------------------------------------------------------------------------

namespace {

/** Load, save with the given filter setting, and return the encoded bytes. */
std::vector<uint8_t> SaveWithFilter(
    const char * fixture, uint8_t filter, GIMG_Result * out_result) {
  std::vector<uint8_t> buf;
  if (!png_test::load_png_file(fixture, buf)) {
    *out_result = GIMG_ERR_IO;
    return {};
  }
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory(buf.data(), buf.size(), &s) != GIMG_OK) {
    *out_result = GIMG_ERR_INTERNAL;
    return {};
  }
  GIMG_Doc * doc = nullptr;
  GIMG_Result r = gimg_doc_load(s, nullptr, nullptr, &doc);
  gimg_stream_destroy(s);
  if (r != GIMG_OK) {
    *out_result = r;
    return {};
  }
  GIMG_Stream * out_s = nullptr;
  if (gimg_stream_create_memory_output(&out_s) != GIMG_OK) {
    gimg_doc_destroy(doc);
    *out_result = GIMG_ERR_INTERNAL;
    return {};
  }
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  opts.png_filter = filter;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(doc, out_s, "png", &opts, &report);
  std::vector<uint8_t> saved;
  if (r == GIMG_OK) {
    const void * p = nullptr;
    size_t n = 0;
    EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &p, &n));
    saved.assign(static_cast<const uint8_t *>(p),
        static_cast<const uint8_t *>(p) + n);
  }
  gimg_stream_destroy(out_s);
  gimg_doc_destroy(doc);
  *out_result = r;
  return saved;
}

/** Decode encoded PNG bytes to a flat pixel vector. */
std::vector<uint8_t> DecodeBytes(const std::vector<uint8_t> & data) {
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory(data.data(), data.size(), &s) != GIMG_OK) {
    return {};
  }
  GIMG_Doc * doc = nullptr;
  if (gimg_doc_load(s, nullptr, nullptr, &doc) != GIMG_OK) {
    gimg_stream_destroy(s);
    return {};
  }
  GIMG_Raster * raster = nullptr;
  if (gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &raster) != GIMG_OK) {
    gimg_doc_destroy(doc);
    gimg_stream_destroy(s);
    return {};
  }
  const GIMG_Pixel_Format * fmt = gimg_raster_format(raster);
  size_t bpp = gimg_raster_bytes_per_pixel(fmt);
  uint32_t w = gimg_raster_width(raster);
  uint32_t h = gimg_raster_height(raster);
  size_t stride = gimg_raster_stride_bytes(raster);
  const unsigned char * px =
      static_cast<const unsigned char *>(gimg_raster_pixels_const(raster));
  std::vector<uint8_t> out;
  for (uint32_t y = 0; y < h; y++) {
    out.insert(out.end(), px + static_cast<size_t>(y) * stride,
        px + static_cast<size_t>(y) * stride + static_cast<size_t>(w) * bpp);
  }
  gimg_raster_destroy(raster);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
  return out;
}

} // namespace

TEST(PngEncode, EveryRowFilterReconstructsTheSamePixels) {
  const char * kFixture = "png_gradient_64x64_rgb.png";
  const uint8_t filters[] = {GIMG_PNG_FILTER_ADAPTIVE, GIMG_PNG_FILTER_NONE,
      GIMG_PNG_FILTER_SUB, GIMG_PNG_FILTER_UP, GIMG_PNG_FILTER_AVERAGE,
      GIMG_PNG_FILTER_PAETH};
  const char * names[] = {
      "adaptive", "none", "sub", "up", "average", "paeth"};

  std::vector<uint8_t> reference;
  std::vector<std::vector<uint8_t>> encodings;
  for (size_t i = 0; i < sizeof(filters) / sizeof(filters[0]); i++) {
    GIMG_Result r = GIMG_OK;
    std::vector<uint8_t> saved = SaveWithFilter(kFixture, filters[i], &r);
    ASSERT_EQ(r, GIMG_OK) << "save with filter " << names[i];
    ASSERT_FALSE(saved.empty()) << names[i];
    std::vector<uint8_t> pixels = DecodeBytes(saved);
    ASSERT_FALSE(pixels.empty()) << "decode " << names[i];
    if (reference.empty()) {
      reference = pixels;
    }
    else {
      EXPECT_EQ(pixels, reference)
          << "filter " << names[i] << " does not reconstruct the same image";
    }
    encodings.push_back(std::move(saved));
    std::string out_name = std::string("filter_") + names[i] + ".png";
    png_test::write_png_output(
        out_name.c_str(), encodings.back().data(), encodings.back().size());
  }

  // Each setting must actually change what is written; otherwise a filter that
  // was silently never applied would pass the round-trip check above.
  for (size_t i = 1; i < encodings.size(); i++) {
    for (size_t j = i + 1; j < encodings.size(); j++) {
      EXPECT_NE(encodings[i], encodings[j])
          << names[i] << " and " << names[j] << " produced identical files";
    }
  }
}

TEST(PngEncode, ChoosingAFilterPerRowBeatsForcingNoneOnAll) {
  // PNG 12.8's reason for choosing per row: on data a predictor fits, the
  // filtered bytes are small and DEFLATE codes them in fewer bits. A gradient
  // is the clearest case, and filter None is what the encoder used to write.
  GIMG_Result r = GIMG_OK;
  std::vector<uint8_t> adaptive =
      SaveWithFilter("png_gradient_64x64_rgb.png", GIMG_PNG_FILTER_ADAPTIVE, &r);
  ASSERT_EQ(r, GIMG_OK);
  std::vector<uint8_t> none =
      SaveWithFilter("png_gradient_64x64_rgb.png", GIMG_PNG_FILTER_NONE, &r);
  ASSERT_EQ(r, GIMG_OK);
  EXPECT_LT(adaptive.size(), none.size())
      << "adaptive " << adaptive.size() << " bytes, none " << none.size();
}

TEST(PngEncode, AnUnknownFilterSettingIsRefused) {
  GIMG_Result r = GIMG_OK;
  (void)SaveWithFilter("png_gradient_64x64_rgb.png", 99, &r);
  EXPECT_EQ(r, GIMG_ERR_INVALID);
}

// ---------------------------------------------------------------------------
// Color-type-dependent ancillary chunks on save
//
// bKGD, sBIT and hIST are laid out according to the color type in the IHDR
// beside them (PNG 11.3.4.1, 11.3.2.4, 11.3.4.2). The writer does not always
// emit the color type a frame arrived as, so copying them across unchanged
// produces a chunk whose length contradicts the header in the same file -
// which is what saving the conformance suite's tbbn0g04.png used to do, and
// what libpng called "bKGD: invalid".
// ---------------------------------------------------------------------------

namespace {

/** A doc state standing in for a loaded file, for the retargeting rules. */
struct SourceImage {
  gimg_png_doc_state_t state {};
  std::vector<unsigned char> palette;

  SourceImage(uint8_t color_type, uint8_t bit_depth) {
    state.ihdr.color_type = color_type;
    state.ihdr.bit_depth = bit_depth;
  }
  void set_palette(std::initializer_list<unsigned char> rgb) {
    palette.assign(rgb);
    state.plte = palette.data();
    state.plte_size = palette.size();
  }
};

struct Retargeted {
  gimg_png_retarget_t what;
  std::vector<unsigned char> payload; // only meaningful when REPLACE
};

Retargeted Retarget(gimg_png_chunk_type_t type,
    const std::vector<unsigned char> & payload, SourceImage & src,
    uint8_t out_color_type, uint8_t out_bit_depth) {
  unsigned char buf[6] = {};
  size_t n = 0;
  gimg_png_retarget_t what = gimg_png_retarget_ancillary(type, payload.data(),
      payload.size(), &src.state, out_color_type, out_bit_depth, buf, &n);
  return {what, std::vector<unsigned char>(buf, buf + n)};
}

} // namespace

/** Find one chunk in an encoded PNG. Returns false when it is not there. */
bool FindChunk(const std::vector<uint8_t> & png, const char (&type)[5],
    std::vector<uint8_t> & payload) {
  size_t i = 8; // past the signature
  while (i + 8 <= png.size()) {
    uint32_t len = ((uint32_t)png[i] << 24) | ((uint32_t)png[i + 1] << 16) |
        ((uint32_t)png[i + 2] << 8) | (uint32_t)png[i + 3];
    if (i + 12 + (size_t)len > png.size()) {
      return false;
    }
    if (std::memcmp(&png[i + 4], type, 4) == 0) {
      payload.assign(png.begin() + (long)i + 8,
          png.begin() + (long)i + 8 + (long)len);
      return true;
    }
    i += 12 + (size_t)len;
  }
  return false;
}

/** color type and bit depth out of an encoded PNG's IHDR. */
void ReadIhdr(const std::vector<uint8_t> & png, uint8_t * color_type,
    uint8_t * bit_depth) {
  std::vector<uint8_t> ihdr;
  ASSERT_TRUE(FindChunk(png, "IHDR", ihdr));
  ASSERT_EQ(ihdr.size(), 13u);
  *bit_depth = ihdr[8];
  *color_type = ihdr[9];
}

/** Load a fixture, save it whole, and hand back the encoded bytes. */
std::vector<uint8_t> LoadAndSave(const char * fixture) {
  GIMG_Result r = GIMG_OK;
  return SaveWithFilter(fixture, GIMG_PNG_FILTER_ADAPTIVE, &r);
}

/**
 * Load a fixture, let `prepare` change the document, save it.
 *
 * The hook is what separates "the accessor says so" from "the file says so":
 * a setter whose value the writer ignores reports success either way, and only
 * reading the bytes back out catches it.
 */
std::vector<uint8_t> LoadEditSave(
    const char * fixture, const std::function<void(GIMG_Doc *)> & prepare) {
  std::vector<uint8_t> buf;
  if (!png_test::load_png_file(fixture, buf)) {
    return {};
  }
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory(buf.data(), buf.size(), &s) != GIMG_OK) {
    return {};
  }
  GIMG_Doc * doc = nullptr;
  GIMG_Result r = gimg_doc_load(s, nullptr, nullptr, &doc);
  gimg_stream_destroy(s);
  if (r != GIMG_OK) {
    return {};
  }
  if (prepare) {
    prepare(doc);
  }
  GIMG_Stream * out_s = nullptr;
  if (gimg_stream_create_memory_output(&out_s) != GIMG_OK) {
    gimg_doc_destroy(doc);
    return {};
  }
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  opts.png_filter = GIMG_PNG_FILTER_ADAPTIVE;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(doc, out_s, "png", &opts, &report);
  std::vector<uint8_t> saved;
  if (r == GIMG_OK) {
    const void * p = nullptr;
    size_t n = 0;
    EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &p, &n));
    saved.assign(static_cast<const uint8_t *>(p),
        static_cast<const uint8_t *>(p) + n);
  }
  gimg_stream_destroy(out_s);
  gimg_doc_destroy(doc);
  return saved;
}

// -- bKGD -------------------------------------------------------------------

TEST(PngAncillaryRetarget, AGrayBackgroundBecomesThreeEqualSamples) {
  // 4-bit grayscale promoted to color type 6 at 8 bits, which is what happens
  // when a tRNS has to become an alpha channel. Gray 7 of 15 rescales to 119
  // by 13.12 - round(7 * 255 / 15) - a value that is not 7, not 112 and not
  // 127, so every plausible way of getting the rescaling wrong is visible.
  SourceImage src(0, 4);
  Retargeted got = Retarget(GIMG_PNG_bKGD, {0x00, 0x07}, src, 6, 8);
  EXPECT_EQ(got.what, GIMG_PNG_RETARGET_REPLACE);
  ASSERT_EQ(got.payload.size(), 6u);
  const std::vector<unsigned char> want = {0, 119, 0, 119, 0, 119};
  EXPECT_EQ(got.payload, want);
}

TEST(PngAncillaryRetarget, AnUnchangedColorTypeAndDepthKeepsTheChunk) {
  // The control. A writer that rewrote unconditionally would pass the test
  // above and fail this one.
  SourceImage src(0, 8);
  EXPECT_EQ(Retarget(GIMG_PNG_bKGD, {0x00, 0x80}, src, 0, 8).what,
      GIMG_PNG_RETARGET_KEEP);
}

TEST(PngAncillaryRetarget, APaletteIndexBecomesTheColorItNames) {
  SourceImage src(3, 8);
  src.set_palette({0xFF, 0x00, 0x00, 0x20, 0x40, 0x60, 0x00, 0xFF, 0x00});
  Retargeted got = Retarget(GIMG_PNG_bKGD, {1}, src, 6, 8);
  EXPECT_EQ(got.what, GIMG_PNG_RETARGET_REPLACE);
  const std::vector<unsigned char> want = {0, 0x20, 0, 0x40, 0, 0x60};
  EXPECT_EQ(got.payload, want);
}

TEST(PngAncillaryRetarget, APaletteIndexPastTheEndOfThePaletteIsDropped) {
  SourceImage src(3, 8);
  src.set_palette({0xFF, 0x00, 0x00, 0x20, 0x40, 0x60});
  EXPECT_EQ(Retarget(GIMG_PNG_bKGD, {7}, src, 6, 8).what,
      GIMG_PNG_RETARGET_DROP);
}

TEST(PngAncillaryRetarget, AColorBackgroundSurvivesOnlyIfItIsAlreadyGray) {
  SourceImage color(2, 8);
  // Three different samples: no gray level says this, so it goes.
  EXPECT_EQ(
      Retarget(GIMG_PNG_bKGD, {0, 0x20, 0, 0x40, 0, 0x60}, color, 0, 8).what,
      GIMG_PNG_RETARGET_DROP);
  // Three equal samples: the gray level is exactly that.
  Retargeted got =
      Retarget(GIMG_PNG_bKGD, {0, 0x44, 0, 0x44, 0, 0x44}, color, 0, 8);
  EXPECT_EQ(got.what, GIMG_PNG_RETARGET_REPLACE);
  const std::vector<unsigned char> want = {0, 0x44};
  EXPECT_EQ(got.payload, want);
}

TEST(PngAncillaryRetarget, ABackgroundOfTheWrongLengthIsNotCarriedForward) {
  // Three bytes where color type 0 calls for two. The file was already
  // malformed; that is not a reason to write another one.
  SourceImage src(0, 8);
  EXPECT_EQ(Retarget(GIMG_PNG_bKGD, {0x00, 0x80, 0x00}, src, 6, 8).what,
      GIMG_PNG_RETARGET_DROP);
}

TEST(PngAncillaryRetarget, SixteenBitBackgroundsRescaleDownToEight) {
  SourceImage src(2, 16);
  Retargeted got = Retarget(
      GIMG_PNG_bKGD, {0xFF, 0xFF, 0x80, 0x00, 0x00, 0x00}, src, 2, 8);
  EXPECT_EQ(got.what, GIMG_PNG_RETARGET_REPLACE);
  // 65535 -> 255, 32768 -> 128, 0 -> 0.
  const std::vector<unsigned char> want = {0, 255, 0, 128, 0, 0};
  EXPECT_EQ(got.payload, want);
}

// -- sBIT -------------------------------------------------------------------

TEST(PngAncillaryRetarget, SignificantBitsDoNotSurviveAChangeOfDepth) {
  // Rescaling by 13.12 spreads a 4-bit value across all 8 bits of the new
  // sample, so a count taken before that would tell a decoder to shift data
  // that has already been scaled. Unlike a background color, this cannot be
  // translated - only dropped.
  SourceImage src(0, 4);
  EXPECT_EQ(Retarget(GIMG_PNG_sBIT, {3}, src, 6, 8).what,
      GIMG_PNG_RETARGET_DROP);
}

TEST(PngAncillaryRetarget, SignificantBitsSurviveAChangeOfChannelCount) {
  // Same depth, more channels: a gray level repeated into R, G and B is
  // significant in each to exactly the same degree, and the alpha channel the
  // writer is adding is significant in all of its bits.
  SourceImage src(0, 8);
  Retargeted got = Retarget(GIMG_PNG_sBIT, {5}, src, 6, 8);
  EXPECT_EQ(got.what, GIMG_PNG_RETARGET_REPLACE);
  const std::vector<unsigned char> want = {5, 5, 5, 8};
  EXPECT_EQ(got.payload, want);
}

TEST(PngAncillaryRetarget, AnAlphaChannelAlreadyPresentKeepsItsOwnCount) {
  SourceImage src(4, 8); // gray + alpha
  Retargeted got = Retarget(GIMG_PNG_sBIT, {5, 6}, src, 6, 8);
  EXPECT_EQ(got.what, GIMG_PNG_RETARGET_REPLACE);
  const std::vector<unsigned char> want = {5, 5, 5, 6};
  EXPECT_EQ(got.payload, want);
}

TEST(PngAncillaryRetarget, SignificantBitsOutsideTheirLegalRangeAreDropped) {
  // 11.3.2.4: each value is at least 1 and no more than the sample depth.
  SourceImage src(0, 8);
  EXPECT_EQ(
      Retarget(GIMG_PNG_sBIT, {0}, src, 6, 8).what, GIMG_PNG_RETARGET_DROP);
  EXPECT_EQ(
      Retarget(GIMG_PNG_sBIT, {9}, src, 6, 8).what, GIMG_PNG_RETARGET_DROP);
}

TEST(PngAncillaryRetarget, UnequalColorCountsCannotBecomeOneGrayCount) {
  SourceImage src(2, 8);
  EXPECT_EQ(Retarget(GIMG_PNG_sBIT, {5, 6, 7}, src, 0, 8).what,
      GIMG_PNG_RETARGET_DROP);
}

TEST(PngAncillaryRetarget, PaletteSignificantBitsDescribeEightBitSamples) {
  // 11.3.2.4: for color type 3 the three values describe the palette's
  // samples, which are always 8-bit, whatever the depth of the indices.
  SourceImage src(3, 4);
  Retargeted got = Retarget(GIMG_PNG_sBIT, {5, 6, 7}, src, 2, 8);
  EXPECT_EQ(got.what, GIMG_PNG_RETARGET_REPLACE);
  const std::vector<unsigned char> want = {5, 6, 7};
  EXPECT_EQ(got.payload, want);
}

TEST(PngAncillaryRetarget, EqualColorCountsBecomeTheOneGrayCount) {
  // The other side of UnequalColorCountsCannotBecomeOneGrayCount: when the
  // three counts do agree, one gray count says exactly the same thing, so the
  // chunk is rewritten rather than dropped. Without this case the "counts
  // disagree" rule is the only one on the path and the rewrite never runs.
  SourceImage src(2, 8);
  Retargeted got = Retarget(GIMG_PNG_sBIT, {5, 5, 5}, src, 0, 8);
  EXPECT_EQ(got.what, GIMG_PNG_RETARGET_REPLACE);
  const std::vector<unsigned char> want = {5};
  EXPECT_EQ(got.payload, want);
}

TEST(PngAncillaryRetarget, AGrayTargetWithAlphaKeepsBothCounts) {
  // Color type 4 carries a gray count and an alpha count, and the source's
  // alpha count is the one that applies - the writer is not adding a channel
  // here, it is keeping one.
  SourceImage src(6, 8); // R, G, B, A
  Retargeted got = Retarget(GIMG_PNG_sBIT, {5, 5, 5, 6}, src, 4, 8);
  EXPECT_EQ(got.what, GIMG_PNG_RETARGET_REPLACE);
  const std::vector<unsigned char> want = {5, 6};
  EXPECT_EQ(got.payload, want);
}

TEST(PngAncillaryRetarget, ATruecolorTargetDropsTheAlphaCount) {
  SourceImage src(6, 8);
  Retargeted got = Retarget(GIMG_PNG_sBIT, {5, 6, 7, 8}, src, 2, 8);
  EXPECT_EQ(got.what, GIMG_PNG_RETARGET_REPLACE);
  const std::vector<unsigned char> want = {5, 6, 7};
  EXPECT_EQ(got.payload, want);
}

TEST(PngAncillaryRetarget, SignificantBitsForAPaletteNeedThePaletteToStay) {
  // 11.3.2.4 makes the three values describe PLTE's samples. A frame arriving
  // as anything else has no palette those counts were taken from, so they
  // cannot be made to describe the one the writer would build.
  SourceImage from_truecolor(2, 8);
  EXPECT_EQ(Retarget(GIMG_PNG_sBIT, {5, 6, 7}, from_truecolor, 3, 8).what,
      GIMG_PNG_RETARGET_DROP);
  SourceImage from_palette(3, 8);
  EXPECT_EQ(Retarget(GIMG_PNG_sBIT, {5, 6, 7}, from_palette, 3, 4).what,
      GIMG_PNG_RETARGET_KEEP);
}

TEST(PngAncillaryRetarget, AnSbitOfTheWrongLengthIsNotReadAtAll) {
  // The payload length is fixed by the SOURCE color type (11.3.2.4): one
  // value for type 0, two for 4, three for 2 and 3, four for 6. A file
  // carrying any other length is not describing this image, and reading it
  // anyway would mean indexing past what it holds.
  SourceImage src(2, 8); // three values expected
  EXPECT_EQ(Retarget(GIMG_PNG_sBIT, {5}, src, 6, 8).what,
      GIMG_PNG_RETARGET_DROP);
  EXPECT_EQ(Retarget(GIMG_PNG_sBIT, {5, 6, 7, 8}, src, 6, 8).what,
      GIMG_PNG_RETARGET_DROP);
}

// -- hIST -------------------------------------------------------------------

TEST(PngAncillaryRetarget, AHistogramWithoutItsPaletteIsDropped) {
  // 11.3.4.2: one frequency per palette entry, and "shall not appear unless a
  // PLTE chunk appears". A truecolor image has no palette for it to be about,
  // and there is nothing to translate it into.
  SourceImage src(3, 8);
  src.set_palette({0xFF, 0, 0, 0x20, 0x40, 0x60});
  EXPECT_EQ(Retarget(GIMG_PNG_hIST, {0, 100, 0, 50}, src, 6, 8).what,
      GIMG_PNG_RETARGET_DROP);
}

TEST(PngAncillaryRetarget, AHistogramThatStillMatchesItsPaletteIsKept) {
  SourceImage src(3, 8);
  src.set_palette({0xFF, 0, 0, 0x20, 0x40, 0x60});
  EXPECT_EQ(Retarget(GIMG_PNG_hIST, {0, 100, 0, 50}, src, 3, 8).what,
      GIMG_PNG_RETARGET_KEEP);
}

TEST(PngAncillaryRetarget, AHistogramOfTheWrongLengthIsDropped) {
  SourceImage src(3, 8);
  src.set_palette({0xFF, 0, 0, 0x20, 0x40, 0x60}); // two entries
  EXPECT_EQ(Retarget(GIMG_PNG_hIST, {0, 100, 0, 50, 0, 25}, src, 3, 8).what,
      GIMG_PNG_RETARGET_DROP);
}

// -- everything else --------------------------------------------------------

// -- end to end -------------------------------------------------------------
//
// The rules above, reached the way a caller reaches them: load a file, save
// it, and read the chunks back out of what was written.

TEST(PngAncillaryRetarget, APromotedGrayscaleFileGetsABackgroundThatFitsIt) {
  // 4-bit grayscale with tRNS. The transparent gray level cannot survive as a
  // tRNS against an 8-bit raster, so this is written as color type 6 - and a
  // 2-byte bKGD is not a bKGD for color type 6.
  std::vector<uint8_t> saved = LoadAndSave("png_gray4_trns_bkgd_sbit.png");
  ASSERT_FALSE(saved.empty());

  uint8_t ct = 0, bd = 0;
  ReadIhdr(saved, &ct, &bd);
  ASSERT_EQ(ct, 6) << "the fixture is meant to be promoted; it was not";
  ASSERT_EQ(bd, 8);

  std::vector<uint8_t> bkgd;
  ASSERT_TRUE(FindChunk(saved, "bKGD", bkgd));
  const std::vector<uint8_t> want = {0, 119, 0, 119, 0, 119};
  EXPECT_EQ(bkgd, want) << "gray 7 of 15 rescales to 119 at 8 bits (13.12)";

  // sBIT counted bits in 4-bit samples; the samples are 8-bit now.
  std::vector<uint8_t> sbit;
  EXPECT_FALSE(FindChunk(saved, "sBIT", sbit));
}

TEST(PngAncillaryRetarget, AFileThatKeepsItsColorTypeKeepsItsChunksVerbatim) {
  // The control for the test above. No tRNS, nothing forces a change, so both
  // chunks must come back byte for byte.
  std::vector<uint8_t> saved = LoadAndSave("png_gray8_bkgd_sbit.png");
  ASSERT_FALSE(saved.empty());

  uint8_t ct = 0, bd = 0;
  ReadIhdr(saved, &ct, &bd);
  ASSERT_EQ(ct, 0);
  ASSERT_EQ(bd, 8);

  std::vector<uint8_t> bkgd, sbit;
  ASSERT_TRUE(FindChunk(saved, "bKGD", bkgd));
  const std::vector<uint8_t> want_bkgd = {0x00, 0x80};
  EXPECT_EQ(bkgd, want_bkgd);
  ASSERT_TRUE(FindChunk(saved, "sBIT", sbit));
  const std::vector<uint8_t> want_sbit = {5};
  EXPECT_EQ(sbit, want_sbit);
}

TEST(PngAncillaryRetarget, AMalformedBackgroundIsNotCopiedIntoTheNewFile) {
  std::vector<uint8_t> saved = LoadAndSave("png_gray8_bad_bkgd.png");
  ASSERT_FALSE(saved.empty());
  std::vector<uint8_t> bkgd;
  EXPECT_FALSE(FindChunk(saved, "bKGD", bkgd))
      << "a three-byte bKGD is wrong for every color type";
}

TEST(PngAncillaryRetarget, APaletteThatStaysAPaletteKeepsItsHistogram) {
  std::vector<uint8_t> saved = LoadAndSave("png_palette_trns_bkgd_hist.png");
  ASSERT_FALSE(saved.empty());
  uint8_t ct = 0, bd = 0;
  ReadIhdr(saved, &ct, &bd);
  ASSERT_EQ(ct, 3) << "a palette frame is written back as one";

  std::vector<uint8_t> bkgd, hist;
  ASSERT_TRUE(FindChunk(saved, "bKGD", bkgd));
  const std::vector<uint8_t> want_bkgd = {1};
  EXPECT_EQ(bkgd, want_bkgd);
  ASSERT_TRUE(FindChunk(saved, "hIST", hist));
  EXPECT_EQ(hist.size(), 8u) << "one 16-bit frequency per palette entry";
}

TEST(PngBackground, ChangingItChangesTheFileAndNotJustTheAccessor) {
  // The file's own bKGD used to be copied across untouched, which made
  // gimg_doc_set_background_color() a no-op that reported success: the
  // accessor gave the new colour, the file kept the old one, and only a round
  // trip showed the difference.  So this asks the bytes.
  //
  // The fixture is a palette image, where a background is an *index*, so the
  // new colour also has to be found in the PLTE being written rather than
  // written as a colour that color type cannot hold.  Entry 2 is pure green.
  std::vector<uint8_t> saved =
      LoadEditSave("png_palette_trns_bkgd_hist.png", [](GIMG_Doc * doc) {
        const uint8_t green[4] = {0x00, 0xFF, 0x00, 0xFF};
        ASSERT_EQ(GIMG_OK, gimg_doc_set_background_color(doc, green));
      });
  ASSERT_FALSE(saved.empty());
  uint8_t ct = 0, bd = 0;
  ReadIhdr(saved, &ct, &bd);
  ASSERT_EQ(ct, 3) << "a palette frame is written back as one";

  std::vector<uint8_t> bkgd;
  ASSERT_TRUE(FindChunk(saved, "bKGD", bkgd));
  const std::vector<uint8_t> want = {2};
  EXPECT_EQ(bkgd, want) << "PLTE entry 2 is the green that was asked for; the "
                           "fixture arrived naming entry 1";
}

TEST(PngBackground, ClearingItRemovesTheChunk) {
  // "Say nothing" is a different output from any colour, and the only way to
  // say it in PNG is to write no bKGD at all.  A writer that kept the file's
  // own chunk turned a deletion into a no-op.
  std::vector<uint8_t> saved =
      LoadEditSave("png_gray8_bkgd_sbit.png", [](GIMG_Doc * doc) {
        ASSERT_EQ(GIMG_OK, gimg_doc_clear_background_color(doc));
      });
  ASSERT_FALSE(saved.empty());
  std::vector<uint8_t> bkgd;
  EXPECT_FALSE(FindChunk(saved, "bKGD", bkgd))
      << "the document declares no background, so the file must not";

  // And the chunk beside it is untouched, so this is a deletion and not a
  // policy that dropped everything.
  std::vector<uint8_t> sbit;
  EXPECT_TRUE(FindChunk(saved, "sBIT", sbit));
}

TEST(PngBackground, AnUnchangedBackgroundKeepsTheOriginalBytes) {
  // The document holds eight bits a sample and this file's bKGD holds sixteen,
  // so a writer that rebuilt the chunk from the document every time would turn
  // 1234 5678 9abc into 1212 5656 9a9a - a quiet loss of precision on a round
  // trip that changed nothing.
  //
  // The rule is that the file's own bytes go back when they still state what
  // the document states; the tests above are what happens when they do not.
  std::vector<uint8_t> saved = LoadAndSave("png_rgb16_bkgd.png");
  ASSERT_FALSE(saved.empty());
  uint8_t ct = 0, bd = 0;
  ReadIhdr(saved, &ct, &bd);
  ASSERT_EQ(ct, 2);
  ASSERT_EQ(bd, 16);

  std::vector<uint8_t> bkgd;
  ASSERT_TRUE(FindChunk(saved, "bKGD", bkgd));
  const std::vector<uint8_t> want = {
      0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC};
  EXPECT_EQ(bkgd, want) << "sixteen bits a sample, not eight doubled";
}

TEST(PngBackground, AGrayImageStatesNoBackgroundItCannotHold) {
  // Color types 0 and 4 state a background as one gray level, and no gray
  // level is this green.  Writing the red channel, or a luminance, would put a
  // colour in the file that the caller never asked for and could not tell
  // apart from one they did - so nothing is written.
  //
  // ImageMagick makes the other trade: asked for a lime background on a
  // grayscale PNG it promotes the image to truecolor and says it cannot write
  // the gray that was requested.  Growing the pixels to carry an advisory
  // chunk is the wrong way round for a library; the pixels are the payload.
  std::vector<uint8_t> saved =
      LoadEditSave("png_gray8_bkgd_sbit.png", [](GIMG_Doc * doc) {
        const uint8_t green[4] = {0x00, 0xFF, 0x00, 0xFF};
        ASSERT_EQ(GIMG_OK, gimg_doc_set_background_color(doc, green));
      });
  ASSERT_FALSE(saved.empty());
  uint8_t ct = 0, bd = 0;
  ReadIhdr(saved, &ct, &bd);
  EXPECT_EQ(ct, 0) << "the image stays gray; it is not grown to fit a hint";
  std::vector<uint8_t> bkgd;
  EXPECT_FALSE(FindChunk(saved, "bKGD", bkgd));

  // A gray the type *can* hold is written, so this is a refusal and not a
  // writer that lost the ability to state one.
  std::vector<uint8_t> gray =
      LoadEditSave("png_gray8_bkgd_sbit.png", [](GIMG_Doc * doc) {
        const uint8_t v[4] = {0xC8, 0xC8, 0xC8, 0xFF};
        ASSERT_EQ(GIMG_OK, gimg_doc_set_background_color(doc, v));
      });
  ASSERT_FALSE(gray.empty());
  ASSERT_TRUE(FindChunk(gray, "bKGD", bkgd));
  const std::vector<uint8_t> want = {0x00, 0xC8};
  EXPECT_EQ(bkgd, want);
}

TEST(PngBackground, APaletteCannotStateAColourItDoesNotHold) {
  // A palette image names its background by index, so the only colours it can
  // state are the ones in its PLTE.  A nearest entry would be a colour nobody
  // asked for, and an absent advisory chunk is a smaller lie than a wrong one.
  std::vector<uint8_t> saved =
      LoadEditSave("png_palette_trns_bkgd_hist.png", [](GIMG_Doc * doc) {
        const uint8_t odd[4] = {0x01, 0x02, 0x03, 0xFF};
        ASSERT_EQ(GIMG_OK, gimg_doc_set_background_color(doc, odd));
      });
  ASSERT_FALSE(saved.empty());
  uint8_t ct = 0, bd = 0;
  ReadIhdr(saved, &ct, &bd);
  ASSERT_EQ(ct, 3);
  std::vector<uint8_t> bkgd;
  EXPECT_FALSE(FindChunk(saved, "bKGD", bkgd))
      << "no palette entry is this colour";
}

// -- acTL num_plays ---------------------------------------------------------

/** num_plays out of an acTL payload (APNG: num_frames then num_plays). */
uint32_t ActlPlays(const std::vector<uint8_t> & png) {
  std::vector<uint8_t> actl;
  if (!FindChunk(png, "acTL", actl) || actl.size() != 8u) {
    return 0xFFFFFFFFu;
  }
  return ((uint32_t)actl[4] << 24) | ((uint32_t)actl[5] << 16) |
      ((uint32_t)actl[6] << 8) | (uint32_t)actl[7];
}

TEST(PngLoopCount, SettingItReachesTheFileAndNotJustTheAccessor) {
  // The writer took num_plays from the codec's own state, which made
  // gimg_doc_set_loop_count() a no-op that reported success on an APNG: the
  // accessor gave the new count and the file kept the old one.  It also meant
  // a count carried in from a GIF was dropped, because a document that did not
  // come from an APNG had no state to take it from and got zero.
  std::vector<uint8_t> saved =
      LoadEditSave("png_apng_3plays.png", [](GIMG_Doc * doc) {
        ASSERT_EQ(GIMG_OK, gimg_doc_set_loop_count(doc, 7u));
      });
  ASSERT_FALSE(saved.empty());
  EXPECT_EQ(ActlPlays(saved), 7u) << "the fixture arrived declaring 3";
}

TEST(PngLoopCount, ClearingItWritesForeverBecauseAPNGCannotSayNothing) {
  // acTL is what makes a PNG an APNG and it always carries a num_plays, so
  // unlike GIF there is no way to leave the count out.  A document declaring
  // none gets zero - the format's own word for "repeat for ever" and what
  // every encoder writes with nothing to say.
  //
  // What must *not* happen is a fall back to the loaded file's own num_plays.
  // The loader put that value in the document, so a document that now declares
  // none is one a caller cleared on purpose, and reaching back past them for
  // the old number would make gimg_doc_clear_loop_count() a no-op.
  std::vector<uint8_t> saved =
      LoadEditSave("png_apng_3plays.png", [](GIMG_Doc * doc) {
        ASSERT_EQ(GIMG_OK, gimg_doc_clear_loop_count(doc));
      });
  ASSERT_FALSE(saved.empty());
  EXPECT_EQ(ActlPlays(saved), 0u) << "the fixture arrived declaring 3";
}

TEST(PngLoopCount, AnUntouchedAPNGKeepsTheCountItArrivedWith) {
  // The control.  A writer that ignored the document in the other direction -
  // always writing zero - would pass the test above and fail this one.
  std::vector<uint8_t> saved = LoadAndSave("png_apng_3plays.png");
  ASSERT_FALSE(saved.empty());
  EXPECT_EQ(ActlPlays(saved), 3u);
}

TEST(PngAncillaryRetarget, ChunksThatDoNotDependOnTheColorTypeAreUntouched) {
  // pHYs, tIME, gAMA, text, and anything unknown mean the same thing whatever
  // the color type, so a change of color type must not disturb them.
  SourceImage src(0, 4);
  const gimg_png_chunk_type_t independent[] = {
      GIMG_PNG_gAMA, GIMG_PNG_tEXt, GIMG_PNG_iCCP, GIMG_PNG_eXIf};
  for (gimg_png_chunk_type_t t : independent) {
    EXPECT_EQ(Retarget(t, {1, 2, 3, 4}, src, 6, 8).what,
        GIMG_PNG_RETARGET_KEEP);
  }
}

// ---------------------------------------------------------------------------
// Building a palette (PNG 11.2.2, color type 3)
//
// A palette is not built by choosing which colors to keep - that is
// quantization, an image-processing decision. It is built when there is
// nothing to choose: at 256 colors or fewer exactly one palette reproduces
// the image, so writing one is a storage decision of the same kind as picking
// a row filter. It is used only when it is the smaller file, which is
// measured and not guessed.
// ---------------------------------------------------------------------------

namespace {

/** Save an RGBA8 raster built from a per-pixel function. */
template <typename Fn>
std::vector<uint8_t> SaveRgba(
    uint32_t w, uint32_t h, Fn color_at, uint8_t palette_option) {
  GIMG_Raster * raster = nullptr;
  if (gimg_raster_create(w, h, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0,
          &raster) != GIMG_OK) {
    return {};
  }
  size_t stride = gimg_raster_stride_bytes(raster);
  auto * px = static_cast<unsigned char *>(gimg_raster_pixels(raster));
  for (uint32_t y = 0; y < h; y++) {
    for (uint32_t x = 0; x < w; x++) {
      uint32_t rgba = color_at(x, y);
      unsigned char * p = px + (size_t)y * stride + (size_t)x * 4;
      p[0] = (unsigned char)(rgba >> 24);
      p[1] = (unsigned char)((rgba >> 16) & 0xFF);
      p[2] = (unsigned char)((rgba >> 8) & 0xFF);
      p[3] = (unsigned char)(rgba & 0xFF);
    }
  }
  GIMG_Doc * doc = nullptr;
  if (gimg_doc_from_raster(raster, &doc) != GIMG_OK) {
    gimg_raster_destroy(raster);
    return {};
  }
  gimg_raster_destroy(raster);

  GIMG_Stream * out_s = nullptr;
  if (gimg_stream_create_memory_output(&out_s) != GIMG_OK) {
    gimg_doc_destroy(doc);
    return {};
  }
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  opts.png_palette = palette_option;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  std::vector<uint8_t> saved;
  if (gimg_doc_save(doc, out_s, "png", &opts, &report) == GIMG_OK) {
    const void * p = nullptr;
    size_t n = 0;
    EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &p, &n));
    saved.assign(static_cast<const uint8_t *>(p),
        static_cast<const uint8_t *>(p) + n);
  }
  gimg_stream_destroy(out_s);
  gimg_doc_destroy(doc);
  return saved;
}

/** Decode to RGBA8 bytes, so two encodings can be compared pixel for pixel. */
std::vector<uint8_t> DecodeToRgba(const std::vector<uint8_t> & png) {
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory(png.data(), png.size(), &s) != GIMG_OK) {
    return {};
  }
  GIMG_Doc * doc = nullptr;
  GIMG_Result r = gimg_doc_load(s, nullptr, nullptr, &doc);
  gimg_stream_destroy(s);
  if (r != GIMG_OK) {
    return {};
  }
  GIMG_Raster * raster = nullptr;
  if (gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &raster) != GIMG_OK) {
    gimg_doc_destroy(doc);
    return {};
  }
  uint32_t w = gimg_raster_width(raster);
  uint32_t h = gimg_raster_height(raster);
  size_t stride = gimg_raster_stride_bytes(raster);
  const auto * px =
      static_cast<const unsigned char *>(gimg_raster_pixels_const(raster));
  const GIMG_Pixel_Format * fmt = gimg_raster_format(raster);
  size_t bpp = fmt ? (size_t)fmt->channel_count : 0;
  std::vector<uint8_t> out;
  for (uint32_t y = 0; y < h; y++) {
    for (uint32_t x = 0; x < w; x++) {
      const unsigned char * p = px + (size_t)y * stride + (size_t)x * bpp;
      // Normalize whatever came back to RGBA so the comparison is about
      // pixels and not about which color type they arrived in.
      if (bpp == 4) {
        out.insert(out.end(), p, p + 4);
      }
      else if (bpp == 3) {
        out.insert(out.end(), {p[0], p[1], p[2], 255});
      }
      else if (bpp == 2) {
        out.insert(out.end(), {p[0], p[0], p[0], p[1]});
      }
      else {
        out.insert(out.end(), {p[0], p[0], p[0], 255});
      }
    }
  }
  gimg_raster_destroy(raster);
  gimg_doc_destroy(doc);
  return out;
}

} // namespace

TEST(PngPalette, FewColorsBecomeAPaletteAndComeBackUnchanged) {
  // 48 colors over 128x128: the shape of a screenshot or a diagram, where a
  // palette is a large saving and a lossless one.
  auto color = [](uint32_t x, uint32_t y) -> uint32_t {
    static const uint32_t table[48] = {};
    (void)table;
    uint32_t i = ((x / 8u) + (y / 6u) * 3u) % 48u;
    return ((30u + (i % 5u) * 50u) << 24) | ((20u + (i % 4u) * 60u) << 16) |
        ((40u + (i % 3u) * 70u) << 8) | 0xFFu;
  };
  std::vector<uint8_t> with = SaveRgba(128, 128, color, GIMG_PNG_PALETTE_AUTO);
  std::vector<uint8_t> without =
      SaveRgba(128, 128, color, GIMG_PNG_PALETTE_NEVER);
  ASSERT_FALSE(with.empty());
  ASSERT_FALSE(without.empty());

  uint8_t ct = 0, bd = 0;
  ReadIhdr(with, &ct, &bd);
  EXPECT_EQ(ct, 3) << "few enough colors to store as a palette";

  ReadIhdr(without, &ct, &bd);
  EXPECT_EQ(ct, 6) << "PALETTE_NEVER must leave it truecolor";

  EXPECT_LT(with.size(), without.size()) << "the palette is the point";

  // Lossless: both forms decode to the same pixels.
  EXPECT_EQ(DecodeToRgba(with), DecodeToRgba(without));
}

TEST(PngPalette, TheBitDepthIsTheSmallestThatHoldsTheIndices) {
  // 11.2.2 allows 1, 2, 4 and 8 bits of index. Two colors need one bit.
  auto two = [](uint32_t x, uint32_t y) -> uint32_t {
    return ((x + y) % 2u) ? 0xFF0000FFu : 0x0000FFFFu;
  };
  std::vector<uint8_t> saved = SaveRgba(64, 64, two, GIMG_PNG_PALETTE_AUTO);
  ASSERT_FALSE(saved.empty());
  uint8_t ct = 0, bd = 0;
  ReadIhdr(saved, &ct, &bd);
  EXPECT_EQ(ct, 3);
  EXPECT_EQ(bd, 1) << "two entries fit in one bit";

  std::vector<uint8_t> plte;
  ASSERT_TRUE(FindChunk(saved, "PLTE", plte));
  EXPECT_EQ(plte.size(), 6u) << "two entries, three bytes each";
}

TEST(PngPalette, TransparentEntriesComeFirstSoTheTrnsChunkCanBeShort) {
  // 11.3.2.1 lets tRNS be shorter than the palette, every entry past its end
  // being opaque. Putting the non-opaque entries first is what makes that
  // saving available - and it is only available if the order is deliberate.
  auto colors = [](uint32_t x, uint32_t y) -> uint32_t {
    static const uint32_t table[6] = {
        0xFF0000FFu, 0x00FF00FFu, 0x0000FFFFu, // opaque
        0xFF000000u, 0x00FF0080u, 0x0000FF40u, // not
    };
    return table[(x + y * 3u) % 6u];
  };
  std::vector<uint8_t> saved = SaveRgba(64, 64, colors, GIMG_PNG_PALETTE_AUTO);
  ASSERT_FALSE(saved.empty());
  uint8_t ct = 0, bd = 0;
  ReadIhdr(saved, &ct, &bd);
  ASSERT_EQ(ct, 3);

  std::vector<uint8_t> plte, trns;
  ASSERT_TRUE(FindChunk(saved, "PLTE", plte));
  ASSERT_TRUE(FindChunk(saved, "tRNS", trns));
  EXPECT_EQ(plte.size(), 18u) << "six entries";
  EXPECT_EQ(trns.size(), 3u)
      << "only the three non-opaque entries need an alpha";
  for (uint8_t a : trns) {
    EXPECT_NE(a, 255) << "an opaque entry inside tRNS is wasted space";
  }
}

TEST(PngPalette, MoreThanTwoHundredAndFiftySixColorsStaysTruecolor) {
  // Reducing these would be quantization, and this writer does not do that.
  auto many = [](uint32_t x, uint32_t y) -> uint32_t {
    return (((x * 2u) % 256u) << 24) | (((y * 2u) % 256u) << 16) |
        (((x + y) % 256u) << 8) | 0xFFu;
  };
  std::vector<uint8_t> saved = SaveRgba(64, 64, many, GIMG_PNG_PALETTE_AUTO);
  ASSERT_FALSE(saved.empty());
  uint8_t ct = 0, bd = 0;
  ReadIhdr(saved, &ct, &bd);
  EXPECT_NE(ct, 3);
}

TEST(PngPalette, ExactlyTwoHundredAndFiftySixColorsStillFits) {
  // The boundary: 256 is a palette, and the 257th is what stops it.
  auto exact = [](uint32_t x, uint32_t y) -> uint32_t {
    uint32_t i = (y * 16u + x) % 256u;
    return (i << 24) | (i << 16) | (i << 8) | 0xFFu;
  };
  std::vector<uint8_t> saved = SaveRgba(16, 16, exact, GIMG_PNG_PALETTE_AUTO);
  ASSERT_FALSE(saved.empty());
  std::vector<uint8_t> plte;
  if (FindChunk(saved, "PLTE", plte)) {
    EXPECT_EQ(plte.size(), 256u * 3u);
  }
  // Whether it is chosen depends on which form is smaller at this size; what
  // must hold either way is that the pixels survive.
  auto never = SaveRgba(16, 16, exact, GIMG_PNG_PALETTE_NEVER);
  EXPECT_EQ(DecodeToRgba(saved), DecodeToRgba(never));
}

TEST(PngPalette, APaletteIsNeverTheLargerFile) {
  // The choice is measured, not assumed: both forms are encoded and the loser
  // is discarded. A small image can spend more on PLTE than it saves.
  struct Case {
    uint32_t w, h, colors;
  };
  const Case cases[] = {{4, 4, 4}, {8, 8, 16}, {16, 16, 64}, {64, 64, 200},
      {128, 128, 7}, {200, 137, 33}};
  for (const Case & c : cases) {
    auto color = [&c](uint32_t x, uint32_t y) -> uint32_t {
      uint32_t i = (x + y * 7u) % c.colors;
      return ((i * 7u) << 24) | ((i * 13u) << 16) | ((i * 29u) << 8) | 0xFFu;
    };
    std::vector<uint8_t> with =
        SaveRgba(c.w, c.h, color, GIMG_PNG_PALETTE_AUTO);
    std::vector<uint8_t> without =
        SaveRgba(c.w, c.h, color, GIMG_PNG_PALETTE_NEVER);
    ASSERT_FALSE(with.empty());
    ASSERT_FALSE(without.empty());
    EXPECT_LE(with.size(), without.size())
        << c.w << "x" << c.h << " with " << c.colors << " colors";
    EXPECT_EQ(DecodeToRgba(with), DecodeToRgba(without))
        << "whichever form wins, the pixels are the same";
  }
}

TEST(PngAncillaryRetarget, TheBackgroundAndHistogramComeAfterThePalette) {
  // PNG 5.6, Table 5.3: bKGD and hIST come after PLTE and before IDAT. They
  // are in the ancillary list in the order the file had them - after PLTE
  // there - but this writer emits PLTE itself, after the list, so writing them
  // where they are found puts them in front of it. libpng then reports
  // "bKGD: out of place" and "hIST: invalid", the second because it cannot
  // check the entry count against a palette it has not read yet, and drops it.
  std::vector<uint8_t> saved = LoadAndSave("png_palette_trns_bkgd_hist.png");
  ASSERT_FALSE(saved.empty());

  // Walk the chunks once and record where each type landed.
  std::vector<std::string> order;
  size_t i = 8;
  while (i + 8 <= saved.size()) {
    uint32_t len = ((uint32_t)saved[i] << 24) | ((uint32_t)saved[i + 1] << 16) |
        ((uint32_t)saved[i + 2] << 8) | (uint32_t)saved[i + 3];
    order.emplace_back(reinterpret_cast<const char *>(&saved[i + 4]), 4);
    if (i + 12 + (size_t)len > saved.size()) {
      break;
    }
    i += 12 + (size_t)len;
  }
  auto at = [&order](const char * t) -> long {
    for (size_t k = 0; k < order.size(); k++) {
      if (order[k] == t) {
        return (long)k;
      }
    }
    return -1;
  };
  ASSERT_GE(at("PLTE"), 0);
  ASSERT_GE(at("bKGD"), 0);
  ASSERT_GE(at("hIST"), 0);
  ASSERT_GE(at("IDAT"), 0);
  EXPECT_GT(at("bKGD"), at("PLTE")) << "Table 5.3: bKGD is after PLTE";
  EXPECT_GT(at("hIST"), at("PLTE")) << "Table 5.3: hIST is after PLTE";
  EXPECT_LT(at("bKGD"), at("IDAT")) << "Table 5.3: and before IDAT";
  EXPECT_LT(at("hIST"), at("IDAT"));
}

TEST(PngPalette, AnImageThatArrivedAsAPaletteIsStillWrittenAsOne) {
  // PALETTE_NEVER is about creating a palette, not about discarding one. A
  // frame that came with a palette goes back out with it either way.
  std::vector<uint8_t> buf;
  ASSERT_TRUE(png_test::load_png_file("png_palette_trns_bkgd_hist.png", buf));
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(buf.data(), buf.size(), &s), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(s, nullptr, nullptr, &doc), GIMG_OK);
  gimg_stream_destroy(s);

  GIMG_Stream * out_s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&out_s), GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  opts.png_palette = GIMG_PNG_PALETTE_NEVER;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  ASSERT_EQ(gimg_doc_save(doc, out_s, "png", &opts, &report), GIMG_OK);
  const void * p = nullptr;
  size_t n = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &p, &n));
  std::vector<uint8_t> saved(static_cast<const uint8_t *>(p),
      static_cast<const uint8_t *>(p) + n);
  gimg_stream_destroy(out_s);
  gimg_doc_destroy(doc);

  uint8_t ct = 0, bd = 0;
  ReadIhdr(saved, &ct, &bd);
  EXPECT_EQ(ct, 3);
}

// ---------------------------------------------------------------------------
// Round-trip matrix
//
// Every test above checks one thing on one image. This checks the product:
// pixel format against image shape against interlace against row filter
// against palette creation, and asserts that what comes back is what went in.
//
// The combinations are the point. A writer can be right about interlace and
// right about sub-byte depths and still be wrong about a sub-byte depth inside
// an Adam7 pass; it can be right about the palette and right about tRNS and
// wrong about a palette whose transparency lands in the last pass of a
// seven-pixel-wide image. The shapes below are chosen to make Adam7 awkward -
// 1x1 has six empty passes, 1x7 and 7x1 have several, and 33x17 has a partial
// row in most of them.
// ---------------------------------------------------------------------------

namespace {

struct RoundTripCase {
  const GIMG_Pixel_Format * format;
  const char * format_name;
};

/** Fill a raster with a pattern that is not flat, not random, and not gray. */
void FillPattern(GIMG_Raster * raster, unsigned int colors) {
  const GIMG_Pixel_Format * fmt = gimg_raster_format(raster);
  uint32_t w = gimg_raster_width(raster);
  uint32_t h = gimg_raster_height(raster);
  size_t stride = gimg_raster_stride_bytes(raster);
  size_t bpp = gimg_raster_bytes_per_pixel(fmt);
  auto * px = static_cast<unsigned char *>(gimg_raster_pixels(raster));
  const bool sixteen = fmt->bits_per_channel[0] == 16;
  for (uint32_t y = 0; y < h; y++) {
    for (uint32_t x = 0; x < w; x++) {
      unsigned char * p = px + (size_t)y * stride + (size_t)x * bpp;
      // A small repeating set of values, so "few colors" cases really are few
      // and the palette path is reached where it should be.
      unsigned int i = (x * 3u + y * 5u) % colors;
      unsigned int v = (i * 251u) % 256u;
      for (size_t c = 0; c < (size_t)fmt->channel_count; c++) {
        unsigned int cv = (v + (unsigned int)c * 37u) % 256u;
        // Alpha is left opaque except on a few pixels, so tRNS and the alpha
        // channel are both exercised without making every case transparent.
        const bool is_alpha = (fmt->channel_model == GIMG_CHANNEL_RGBA && c == 3);
        if (is_alpha) {
          cv = ((x + y) % 7u == 3u) ? 0u : 255u;
        }
        if (sixteen) {
          p[c * 2] = (unsigned char)cv;
          p[c * 2 + 1] = (unsigned char)((cv * 7u) % 256u);
        }
        else {
          p[c] = (unsigned char)cv;
        }
      }
    }
  }
}

/** Save a raster with the given options and reload it. */
::testing::AssertionResult RoundTrip(const GIMG_Pixel_Format * fmt, uint32_t w,
    uint32_t h, unsigned int colors, int interlaced, uint8_t filter,
    uint8_t palette, uint8_t * out_color_type = nullptr,
    uint8_t * out_bit_depth = nullptr) {
  GIMG_Raster * raster = nullptr;
  if (gimg_raster_create(w, h, fmt, GIMG_RASTER_OWNED, nullptr, 0, &raster) !=
      GIMG_OK) {
    return ::testing::AssertionFailure() << "raster_create";
  }
  FillPattern(raster, colors);
  std::vector<uint8_t> before(
      (size_t)gimg_raster_height(raster) * gimg_raster_stride_bytes(raster));
  memcpy(before.data(), gimg_raster_pixels_const(raster), before.size());
  const size_t stride_in = gimg_raster_stride_bytes(raster);
  const size_t bpp_in = gimg_raster_bytes_per_pixel(fmt);

  GIMG_Doc * doc = nullptr;
  if (gimg_doc_from_raster(raster, &doc) != GIMG_OK) {
    gimg_raster_destroy(raster);
    return ::testing::AssertionFailure() << "doc_from_raster";
  }
  gimg_raster_destroy(raster);

  GIMG_Stream * out_s = nullptr;
  if (gimg_stream_create_memory_output(&out_s) != GIMG_OK) {
    gimg_doc_destroy(doc);
    return ::testing::AssertionFailure() << "output stream";
  }
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  opts.png_interlaced = (uint8_t)interlaced;
  opts.png_filter = filter;
  opts.png_palette = palette;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  GIMG_Result sr = gimg_doc_save(doc, out_s, "png", &opts, &report);
  gimg_doc_destroy(doc);
  if (sr != GIMG_OK) {
    gimg_stream_destroy(out_s);
    return ::testing::AssertionFailure() << "save: " << (int)sr;
  }
  const void * p = nullptr;
  size_t n = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &p, &n));
  std::vector<uint8_t> png(static_cast<const uint8_t *>(p),
      static_cast<const uint8_t *>(p) + n);
  gimg_stream_destroy(out_s);
  if (png.size() > 26) {
    if (out_bit_depth) {
      *out_bit_depth = png[24];
    }
    if (out_color_type) {
      *out_color_type = png[25];
    }
  }

  GIMG_Stream * in_s = nullptr;
  if (gimg_stream_create_memory(png.data(), png.size(), &in_s) != GIMG_OK) {
    return ::testing::AssertionFailure() << "input stream";
  }
  GIMG_Doc * doc2 = nullptr;
  GIMG_Result lr = gimg_doc_load(in_s, nullptr, nullptr, &doc2);
  if (lr != GIMG_OK) {
    gimg_stream_destroy(in_s);
    return ::testing::AssertionFailure() << "reload: " << (int)lr;
  }
  GIMG_Raster * back = nullptr;
  GIMG_Result dr = gimg_item_decode(gimg_doc_item(doc2, 0), nullptr, &back);
  if (dr != GIMG_OK) {
    gimg_doc_destroy(doc2);
    gimg_stream_destroy(in_s);
    return ::testing::AssertionFailure() << "decode: " << (int)dr;
  }

  ::testing::AssertionResult result = ::testing::AssertionSuccess();
  if (gimg_raster_width(back) != w || gimg_raster_height(back) != h) {
    result = ::testing::AssertionFailure()
        << "size " << gimg_raster_width(back) << "x" << gimg_raster_height(back)
        << " not " << w << "x" << h;
  }
  else {
    const GIMG_Pixel_Format * bf = gimg_raster_format(back);
    size_t bpp_out = gimg_raster_bytes_per_pixel(bf);
    size_t stride_out = gimg_raster_stride_bytes(back);
    const auto * bp =
        static_cast<const unsigned char *>(gimg_raster_pixels_const(back));
    // The decoder may widen a format - a grayscale image with tRNS comes back
    // as RGBA - so compare the channels that mean the same thing rather than
    // insisting the formats match.
    for (uint32_t y = 0; y < h && result; y++) {
      for (uint32_t x = 0; x < w && result; x++) {
        const unsigned char * a = before.data() + (size_t)y * stride_in +
            (size_t)x * bpp_in;
        const unsigned char * b = bp + (size_t)y * stride_out + (size_t)x * bpp_out;
        size_t common = bpp_in < bpp_out ? bpp_in : bpp_out;
        if (bf->channel_count == fmt->channel_count &&
            bf->bits_per_channel[0] == fmt->bits_per_channel[0]) {
          if (memcmp(a, b, common) != 0) {
            result = ::testing::AssertionFailure()
                << "pixel (" << x << "," << y << ") changed";
          }
        }
        else if (fmt->channel_model == GIMG_CHANNEL_GRAY &&
            bf->channel_model == GIMG_CHANNEL_RGBA &&
            fmt->bits_per_channel[0] == bf->bits_per_channel[0]) {
          // gray -> RGBA: the gray level in all three color channels.
          size_t step = fmt->bits_per_channel[0] == 16 ? 2u : 1u;
          for (int c = 0; c < 3 && result; c++) {
            if (memcmp(a, b + (size_t)c * step, step) != 0) {
              result = ::testing::AssertionFailure()
                  << "pixel (" << x << "," << y << ") channel " << c
                  << " changed when widened to RGBA";
            }
          }
        }
      }
    }
  }
  gimg_raster_destroy(back);
  gimg_doc_destroy(doc2);
  gimg_stream_destroy(in_s);
  return result;
}

} // namespace

TEST(PngRoundTripMatrix, EveryCombinationOfShapeInterlaceFilterAndPalette) {
  const RoundTripCase formats[] = {
      {&GIMG_PIXEL_GRAY8, "gray8"},
      {&GIMG_PIXEL_GRAY16, "gray16"},
      {&GIMG_PIXEL_RGBA8, "rgba8"},
      {&GIMG_PIXEL_RGBA16, "rgba16"},
  };
  // 1x1 leaves six Adam7 passes empty; 1x7 and 7x1 leave several; 33x17 has a
  // partial row in most of them. 8x8 is the case where nothing is awkward.
  const struct {
    uint32_t w, h;
  } shapes[] = {{1, 1}, {1, 7}, {7, 1}, {8, 8}, {33, 17}, {64, 64}};
  const uint8_t filters[] = {GIMG_PNG_FILTER_ADAPTIVE, GIMG_PNG_FILTER_NONE,
      GIMG_PNG_FILTER_SUB, GIMG_PNG_FILTER_UP, GIMG_PNG_FILTER_AVERAGE,
      GIMG_PNG_FILTER_PAETH};
  const uint8_t palettes[] = {GIMG_PNG_PALETTE_AUTO, GIMG_PNG_PALETTE_NEVER};
  // Few colors reaches the palette path; many does not.
  const unsigned int color_counts[] = {3u, 200u};

  int cases = 0;
  // What the writer actually chose, so this can assert it reached the paths it
  // exists to cover rather than only that it did not crash.
  std::set<int> color_types;
  std::set<int> bit_depths;
  for (const RoundTripCase & f : formats) {
    for (const auto & s : shapes) {
      for (int interlaced = 0; interlaced <= 1; interlaced++) {
        for (uint8_t filter : filters) {
          for (uint8_t palette : palettes) {
            for (unsigned int colors : color_counts) {
              cases++;
              uint8_t ct = 0, bd = 0;
              EXPECT_TRUE(RoundTrip(f.format, s.w, s.h, colors, interlaced,
                  filter, palette, &ct, &bd))
                  << f.format_name << " " << s.w << "x" << s.h
                  << " interlaced=" << interlaced << " filter=" << (int)filter
                  << " palette=" << (int)palette << " colors=" << colors;
              color_types.insert(ct);
              bit_depths.insert(bd);
            }
          }
        }
      }
    }
  }
  EXPECT_EQ(cases, 4 * 6 * 2 * 6 * 2 * 2);

  // A matrix that never reached anything interesting would pass too. These say
  // which of the writer's choices it actually made.
  EXPECT_TRUE(color_types.count(0)) << "grayscale was never written";
  EXPECT_TRUE(color_types.count(3))
      << "no case produced a palette, so PALETTE_AUTO went untested here";
  EXPECT_TRUE(color_types.count(6)) << "truecolor with alpha was never written";
  EXPECT_TRUE(bit_depths.count(8));
  EXPECT_TRUE(bit_depths.count(16));
  EXPECT_TRUE(bit_depths.count(4)) << "no palette was small enough to pack";

  // Color types 2 and 4 are reached only by preserving what a frame arrived
  // as - a raster with no PNG history and an alpha channel is written as 6 by
  // design - so they are not expected here. The conformance round trip covers
  // them: all 162 images of the published suite, every color type among them.
  EXPECT_FALSE(color_types.count(2)) << "unexpected here; see the comment";
  EXPECT_FALSE(color_types.count(4)) << "unexpected here; see the comment";
}

// ---------------------------------------------------------------------------
// Color from the raster, for a document that did not arrive as a PNG
// ---------------------------------------------------------------------------

namespace {

/** Every color chunk type present in a PNG, space separated, in file order. */
std::string color_chunks_of(const std::vector<uint8_t> & png) {
  std::string found;
  for (size_t at = 8; at + 12 <= png.size();) {
    uint32_t length = ((uint32_t)png[at] << 24) | ((uint32_t)png[at + 1] << 16) |
        ((uint32_t)png[at + 2] << 8) | (uint32_t)png[at + 3];
    std::string type((const char *)&png[at + 4], 4);
    if (type == "iCCP" || type == "sRGB" || type == "gAMA" || type == "cHRM" ||
        type == "cICP") {
      if (!found.empty()) {
        found += " ";
      }
      found += type;
    }
    if (length > png.size()) {
      break;
    }
    at += 12 + length;
    if (type == "IEND") {
      break;
    }
  }
  return found;
}

/** A 2x2 opaque raster carrying the given color info. */
GIMG_Raster * raster_with_color(const GCOL_Color_Info & color) {
  GIMG_Raster * raster = nullptr;
  if (gimg_raster_create(2, 2, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0,
          &raster) != GIMG_OK) {
    return nullptr;
  }
  uint8_t * pixels = static_cast<uint8_t *>(gimg_raster_pixels(raster));
  size_t stride = gimg_raster_stride_bytes(raster);
  for (uint32_t y = 0; y < 2; y++) {
    for (uint32_t x = 0; x < 2; x++) {
      uint8_t * px = pixels + (y * stride) + (x * 4u);
      px[0] = (uint8_t)(x * 90u);
      px[1] = (uint8_t)(y * 90u);
      px[2] = 40;
      px[3] = 255;
    }
  }
  if (gimg_raster_set_color_info(raster, &color) != GIMG_OK) {
    gimg_raster_destroy(raster);
    return nullptr;
  }
  return raster;
}

/** raster_with_color() for a description gimg_raster_set_color_info()
 * refuses: it must refuse it, and the description is then put on the raster
 * behind its back, to see what the writer's own check (defence) does with
 * one. Profile bytes it points at must outlive the raster. */
GIMG_Raster * raster_with_refused_color(const GCOL_Color_Info & color) {
  GCOL_Color_Info none;
  gcol_color_info_default(&none);
  GIMG_Raster * raster = raster_with_color(none);
  if (!raster) {
    return nullptr;
  }
  EXPECT_EQ(gimg_raster_set_color_info(raster, &color), GIMG_ERR_INVALID);
  store_color_info_unchecked(raster, color);
  return raster;
}

/** Save a raster the document takes ownership of, as PNG. */
GIMG_Result save_png(GIMG_Raster * raster, GIMG_Meta_Policy policy,
    std::vector<uint8_t> & out) {
  GIMG_Doc * doc = nullptr;
  GIMG_Result r = gimg_doc_create(&doc);
  if (r != GIMG_OK) {
    return r;
  }
  if ((r = gimg_doc_set_item_count(doc, 1)) != GIMG_OK) {
    gimg_doc_destroy(doc);
    return r;
  }
  EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, 0), raster));

  GIMG_Stream * stream = nullptr;
  if ((r = gimg_stream_create_memory_output(&stream)) != GIMG_OK) {
    gimg_doc_destroy(doc);
    return r;
  }
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = policy;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(doc, stream, "png", &opts, &report);
  if (r == GIMG_OK) {
    const void * buffer = nullptr;
    size_t size = 0;
    EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(stream, &buffer, &size));
    const uint8_t * bytes = static_cast<const uint8_t *>(buffer);
    out.assign(bytes, bytes + size);
  }
  gimg_stream_destroy(stream);
  gimg_doc_destroy(doc);
  return r;
}

} // namespace

TEST(PngEncode, EmbeddedProfileOnTheRasterIsWrittenAsICCP) {
  // A document that did not arrive as a PNG has no ancillary chunks to
  // preserve, so without this its color was lost entirely: a BMP with a V5
  // embedded profile, saved as a PNG, came out untagged and the profile was
  // read only to be dropped.
  // A real profile: the decode leaves out one that is not.
  std::vector<uint8_t> profile = test_icc_profile();

  GCOL_Color_Info color;
  gcol_color_info_default(&color);
  color.icc_bytes = profile.data();
  color.icc_size = profile.size();

  GIMG_Raster * raster = raster_with_color(color);
  ASSERT_NE(raster, nullptr);

  std::vector<uint8_t> png;
  ASSERT_EQ(save_png(raster, GIMG_META_PRESERVE_ALL, png), GIMG_OK);
  EXPECT_EQ(color_chunks_of(png), "iCCP");

  // And every byte of it comes back.
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(png.data(), png.size(), &s), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(s, nullptr, nullptr, &doc), GIMG_OK);
  GIMG_Raster * back = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &back), GIMG_OK);
  const GCOL_Color_Info * read = gimg_raster_color_info_const(back);
  ASSERT_NE(read, nullptr);
  ASSERT_EQ(read->icc_size, profile.size());
  EXPECT_EQ(std::memcmp(read->icc_bytes, profile.data(), profile.size()), 0);
  gimg_raster_destroy(back);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
}

TEST(PngEncode, SrgbTransferOnTheRasterIsWrittenAsSrgb) {
  GCOL_Color_Info color;
  gcol_color_info_default(&color);
  (void)gcol_color_info_set_gamut(&color, GCOL_PRIMARIES_SRGB);
  color.transfer = GCOL_TRANSFER_SRGB;

  GIMG_Raster * raster = raster_with_color(color);
  ASSERT_NE(raster, nullptr);

  std::vector<uint8_t> png;
  ASSERT_EQ(save_png(raster, GIMG_META_PRESERVE_ALL, png), GIMG_OK);
  // With the gAMA and cHRM 11.3.2.5 recommends beside it
  // (TheWholeOfSrgbIsWrittenWithTable17sGamaAndChrm).
  EXPECT_EQ(color_chunks_of(png), "sRGB gAMA cHRM");
}

namespace {

/** Every color chunk of @p png whole - length, type, payload and CRC - one
 * after another in file order. */
std::vector<uint8_t> color_chunk_bytes(const std::vector<uint8_t> & png) {
  std::vector<uint8_t> found;
  for (size_t at = 8; at + 12 <= png.size();) {
    const uint32_t length = ((uint32_t)png[at] << 24) |
        ((uint32_t)png[at + 1] << 16) | ((uint32_t)png[at + 2] << 8) |
        (uint32_t)png[at + 3];
    const std::string type((const char *)&png[at + 4], 4);
    if (length > png.size() - at - 12) {
      break;
    }
    if (type == "iCCP" || type == "sRGB" || type == "gAMA" || type == "cHRM" ||
        type == "cICP") {
      found.insert(found.end(), png.begin() + (std::ptrdiff_t)at,
          png.begin() + (std::ptrdiff_t)(at + 12 + length));
    }
    at += 12 + length;
    if (type == "IEND") {
      break;
    }
  }
  return found;
}

/** @p png with every gAMA and cHRM chunk taken out, whole. */
std::vector<uint8_t> without_gama_and_chrm(const std::vector<uint8_t> & png) {
  std::vector<uint8_t> out(png.begin(), png.begin() + 8);
  for (size_t at = 8; at + 12 <= png.size();) {
    const uint32_t length = ((uint32_t)png[at] << 24) |
        ((uint32_t)png[at + 1] << 16) | ((uint32_t)png[at + 2] << 8) |
        (uint32_t)png[at + 3];
    const std::string type((const char *)&png[at + 4], 4);
    if (length > png.size() - at - 12) {
      break;
    }
    if (type != "gAMA" && type != "cHRM") {
      out.insert(out.end(), png.begin() + (std::ptrdiff_t)at,
          png.begin() + (std::ptrdiff_t)(at + 12 + length));
    }
    at += 12 + length;
  }
  return out;
}

/**
 * The color chunks PNG Third Edition 11.3.2.5 has an encoder write for the
 * whole of sRGB, as this writer writes them, CRCs included: the sRGB chunk
 * with @p intent, then the gAMA and the cHRM that "Only the following values
 * shall be used" fixes (Table 17) - gAMA 45455 (0x0000B18F), cHRM 31270
 * 32900 64000 33000 30000 60000 15000 6000. Every CRC was computed apart from
 * this library (Python's zlib.crc32 over type and payload), and pngcheck
 * 3.0.3 reads these bytes without an error.
 */
std::vector<uint8_t> srgb_chunks(uint8_t intent) {
  static const uint8_t srgb[4][13] = {
      {0x00, 0x00, 0x00, 0x01, 's', 'R', 'G', 'B', 0x00, 0xAE, 0xCE, 0x1C, 0xE9},
      {0x00, 0x00, 0x00, 0x01, 's', 'R', 'G', 'B', 0x01, 0xD9, 0xC9, 0x2C, 0x7F},
      {0x00, 0x00, 0x00, 0x01, 's', 'R', 'G', 'B', 0x02, 0x40, 0xC0, 0x7D, 0xC5},
      {0x00, 0x00, 0x00, 0x01, 's', 'R', 'G', 'B', 0x03, 0x37, 0xC7, 0x4D, 0x53},
  };
  static const uint8_t gama_chrm[] = {
      0x00, 0x00, 0x00, 0x04, 'g', 'A', 'M', 'A', 0x00, 0x00, 0xB1, 0x8F,
      0x0B, 0xFC, 0x61, 0x05,
      0x00, 0x00, 0x00, 0x20, 'c', 'H', 'R', 'M',
      0x00, 0x00, 0x7A, 0x26, 0x00, 0x00, 0x80, 0x84,  // white 31270 32900
      0x00, 0x00, 0xFA, 0x00, 0x00, 0x00, 0x80, 0xE8,  // red   64000 33000
      0x00, 0x00, 0x75, 0x30, 0x00, 0x00, 0xEA, 0x60,  // green 30000 60000
      0x00, 0x00, 0x3A, 0x98, 0x00, 0x00, 0x17, 0x70,  // blue  15000  6000
      0x9C, 0xBA, 0x51, 0x3C,
  };
  std::vector<uint8_t> out(srgb[intent & 3u], srgb[intent & 3u] + 13);
  out.insert(out.end(), gama_chrm, gama_chrm + sizeof(gama_chrm));
  return out;
}

/** A 2x2 raster of @p format carrying @p color: raster_with_color() for a
 * format other than RGBA8. */
GIMG_Raster * raster_of_format_with_color(
    const GIMG_Pixel_Format * format, const GCOL_Color_Info & color) {
  GIMG_Raster * raster = nullptr;
  if (gimg_raster_create(2, 2, format, GIMG_RASTER_OWNED, nullptr, 0,
          &raster) != GIMG_OK) {
    return nullptr;
  }
  std::memset(gimg_raster_pixels(raster), 0x60,
      gimg_raster_stride_bytes(raster) * 2u);
  if (gimg_raster_set_color_info(raster, &color) != GIMG_OK) {
    gimg_raster_destroy(raster);
    return nullptr;
  }
  return raster;
}

/** The whole of sRGB with @p intent. */
GCOL_Color_Info whole_srgb(uint8_t intent) {
  GCOL_Color_Info color;
  gcol_color_info_default(&color);
  (void)gcol_color_info_set_gamut(&color, GCOL_PRIMARIES_SRGB);
  color.transfer = GCOL_TRANSFER_SRGB;
  (void)gcol_transfer_conventions(color.transfer, &color.reference,
      &color.sample_scale, &color.white_luminance);
  color.intent = (GCOL_Rendering_Intent)intent;
  return color;
}

/** What one decode of @p png read as its color, and what it reported. */
struct ColorRead {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  GCOL_Color_Info info{};
  size_t diagnostics = 0;
};

ColorRead read_color(const std::vector<uint8_t> & png, uint8_t srgb_chrm_gama) {
  ColorRead out;
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory(png.data(), png.size(), &s) != GIMG_OK) {
    return out;
  }
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  GIMG_Doc * doc = nullptr;
  out.result = gimg_doc_load(s, nullptr, &d, &doc);
  if (out.result == GIMG_OK) {
    GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
    o.png_srgb_chrm_gama = srgb_chrm_gama;
    o.diagnostics = &d;
    GIMG_Raster * r = nullptr;
    out.result = gimg_item_decode(gimg_doc_item(doc, 0), &o, &r);
    if (r) {
      out.info = *gimg_raster_color_info_const(r);
      out.info.icc_bytes = nullptr;
      gimg_raster_destroy(r);
    }
    gimg_doc_destroy(doc);
  }
  out.diagnostics = d.count;
  gimg_diagnostics_destroy(&d);
  gimg_stream_destroy(s);
  return out;
}

/** Load @p png, decode it, and save it again as PNG under @p policy. */
std::vector<uint8_t> resave(
    const std::vector<uint8_t> & png, GIMG_Meta_Policy policy) {
  std::vector<uint8_t> out;
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory(png.data(), png.size(), &s) != GIMG_OK) {
    return out;
  }
  GIMG_Doc * doc = nullptr;
  GIMG_Stream * w = nullptr;
  if (gimg_doc_load(s, nullptr, nullptr, &doc) == GIMG_OK &&
      gimg_item_ensure_decoded(gimg_doc_item(doc, 0), nullptr) == GIMG_OK &&
      gimg_stream_create_memory_output(&w) == GIMG_OK) {
    GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
    opts.metadata_policy = policy;
    GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
    const void * buffer = nullptr;
    size_t size = 0;
    if (gimg_doc_save(doc, w, "png", &opts, &report) == GIMG_OK &&
        gimg_stream_output_buffer(w, &buffer, &size) == GIMG_OK) {
      out.assign(static_cast<const uint8_t *>(buffer),
          static_cast<const uint8_t *>(buffer) + size);
    }
  }
  gimg_stream_destroy(w);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
  return out;
}

} // namespace

/**
 * PNG Third Edition 11.3.2.5: "It is recommended that a PNG encoder that
 * writes the sRGB chunk also write a gAMA chunk (and optionally a cHRM chunk)
 * for compatibility with decoders that do not use the sRGB chunk. Only the
 * following values shall be used" - Table 17's. Until 2026-11-30 the sRGB
 * chunk was written alone, so a reader that knows only gAMA and cHRM was told
 * nothing. Now the three come in that order, byte for byte, for every
 * rendering intent, for gray as for color (the recommendation names no color
 * type; pngcheck reads both without an error), and with Table 17's constants
 * rather than the raster's own coordinates, which gimg_color_is_srgb() lets
 * differ from sRGB's by up to 0.001: a raster 0.0005 off still gets 64000
 * and 32900 exactly.
 */
TEST(PngEncode, TheWholeOfSrgbIsWrittenWithTable17sGamaAndChrm) {
  for (uint8_t intent = 0; intent < 4; intent++) {
    SCOPED_TRACE((int)intent);
    std::vector<uint8_t> png;
    ASSERT_EQ(save_png(raster_with_color(whole_srgb(intent)),
                  GIMG_META_PRESERVE_ALL, png),
        GIMG_OK);
    EXPECT_EQ(color_chunks_of(png), "sRGB gAMA cHRM");
    EXPECT_EQ(color_chunk_bytes(png), srgb_chunks(intent));

    std::vector<uint8_t> common;
    ASSERT_EQ(save_png(raster_with_color(whole_srgb(intent)),
                  GIMG_META_KEEP_COMMON_ONLY, common),
        GIMG_OK);
    EXPECT_EQ(color_chunk_bytes(common), srgb_chunks(intent))
        << "KEEP_COMMON_ONLY writes the same three";

    for (const GIMG_Pixel_Format * gray : {&GIMG_PIXEL_GRAY8, &GIMG_PIXEL_GRAY16}) {
      std::vector<uint8_t> g;
      ASSERT_EQ(save_png(raster_of_format_with_color(gray, whole_srgb(intent)),
                    GIMG_META_PRESERVE_ALL, g),
          GIMG_OK);
      EXPECT_EQ(color_chunk_bytes(g), srgb_chunks(intent)) << "gray";
    }
  }

  GCOL_Color_Info near = whole_srgb(1);
  near.gamut.red.x += 0.0005;
  near.gamut.white.y -= 0.0005;
  std::vector<uint8_t> png;
  ASSERT_EQ(save_png(raster_with_color(near), GIMG_META_PRESERVE_ALL, png),
      GIMG_OK);
  EXPECT_EQ(color_chunk_bytes(png), srgb_chunks(1))
      << "Table 17's values, not the raster's coordinates";

  // The controls: what is not the whole of sRGB gets no sRGB chunk, and so
  // none of its companions.
  GCOL_Color_Info gamma = whole_srgb(0);
  gamma.transfer = GCOL_TRANSFER_GAMMA;
  gamma.gamma_value = 2.2;
  ASSERT_EQ(save_png(raster_with_color(gamma), GIMG_META_PRESERVE_ALL, png),
      GIMG_OK);
  EXPECT_EQ(color_chunks_of(png), "cHRM gAMA");
  GCOL_Color_Info none;
  gcol_color_info_default(&none);
  ASSERT_EQ(save_png(raster_with_color(none), GIMG_META_PRESERVE_ALL, png),
      GIMG_OK);
  EXPECT_EQ(color_chunks_of(png), "");
}

/**
 * What the companions change for this library's own reader: nothing. Under
 * GIMG_PNG_SRGB_CHRM_GAMA_IGNORE (Table 1: sRGB outranks both) they are not
 * consulted; under GIMG_PNG_SRGB_CHRM_GAMA_APPLY (ImageMagick's reading) a
 * cHRM naming sRGB's primaries and white and a gAMA of 45455 agree with the
 * sRGB chunk and leave it whole. So under both the file reads as the sRGB
 * chunk alone reads - the same file with the two taken out, the control -
 * field for field: sRGB's gamut, its curve, and the rendering intent the
 * raster stated, with nothing reported.
 */
TEST(PngEncode, TheSrgbChunksCompanionsReadAsTheSrgbChunkAlone) {
  for (uint8_t intent = 0; intent < 4; intent++) {
    std::vector<uint8_t> png;
    ASSERT_EQ(save_png(raster_with_color(whole_srgb(intent)),
                  GIMG_META_PRESERVE_ALL, png),
        GIMG_OK);
    const std::vector<uint8_t> alone = without_gama_and_chrm(png);
    ASSERT_EQ(color_chunks_of(alone), "sRGB");
    for (uint8_t mode :
        {(uint8_t)GIMG_PNG_SRGB_CHRM_GAMA_IGNORE, (uint8_t)GIMG_PNG_SRGB_CHRM_GAMA_APPLY}) {
      SCOPED_TRACE(::testing::Message() << "intent " << (int)intent
                                        << ", png_srgb_chrm_gama " << (int)mode);
      const ColorRead with = read_color(png, mode);
      const ColorRead without = read_color(alone, mode);
      ASSERT_EQ(with.result, GIMG_OK);
      ASSERT_EQ(without.result, GIMG_OK);
      EXPECT_EQ(with.diagnostics, 0u);
      EXPECT_TRUE(with.info.primaries_stated);
      EXPECT_TRUE(with.info.white_stated);
      EXPECT_EQ(gcol_gamut_identify(&with.info.gamut, 0), GCOL_PRIMARIES_SRGB);
      EXPECT_EQ(with.info.transfer, GCOL_TRANSFER_SRGB);
      EXPECT_EQ((int)with.info.intent, (int)intent);
      EXPECT_EQ(with.info.icc_size, 0u);
      // Field for field with the sRGB chunk alone.
      EXPECT_EQ(with.info.primaries_stated, without.info.primaries_stated);
      EXPECT_EQ(with.info.white_stated, without.info.white_stated);
      const double a[8] = {with.info.gamut.white.x, with.info.gamut.white.y,
          with.info.gamut.red.x, with.info.gamut.red.y, with.info.gamut.green.x,
          with.info.gamut.green.y, with.info.gamut.blue.x, with.info.gamut.blue.y};
      const double b[8] = {without.info.gamut.white.x,
          without.info.gamut.white.y, without.info.gamut.red.x,
          without.info.gamut.red.y, without.info.gamut.green.x,
          without.info.gamut.green.y, without.info.gamut.blue.x,
          without.info.gamut.blue.y};
      for (int i = 0; i < 8; i++) {
        EXPECT_EQ(a[i], b[i]) << "coordinate " << i;
      }
      EXPECT_EQ(with.info.transfer, without.info.transfer);
      EXPECT_EQ(with.info.gamma_value, without.info.gamma_value);
      EXPECT_EQ(with.info.intent, without.info.intent);
      EXPECT_EQ(with.info.reference, without.info.reference);
      EXPECT_EQ(with.info.sample_scale, without.info.sample_scale);
      EXPECT_EQ(with.info.white_luminance, without.info.white_luminance);
      EXPECT_EQ(with.info.cmyk_polarity, without.info.cmyk_polarity);
    }
  }
}

/**
 * The three come back in the order they were written. A PNG loaded and saved
 * again keeps the chunks the file came with, verbatim and in file order (the
 * chunk the file came with wins), so a re-save is the same sRGB, gAMA and
 * cHRM bytes; a re-save under KEEP_COMMON_ONLY, which writes from the
 * raster's description, writes them the same way.
 */
TEST(PngEncode, TheSrgbChunkAndItsCompanionsComeBackInTheirOrder) {
  for (uint8_t intent = 0; intent < 4; intent++) {
    SCOPED_TRACE((int)intent);
    std::vector<uint8_t> png;
    ASSERT_EQ(save_png(raster_with_color(whole_srgb(intent)),
                  GIMG_META_PRESERVE_ALL, png),
        GIMG_OK);
    for (GIMG_Meta_Policy policy :
        {GIMG_META_PRESERVE_ALL, GIMG_META_KEEP_COMMON_ONLY}) {
      const std::vector<uint8_t> again = resave(png, policy);
      ASSERT_FALSE(again.empty()) << (int)policy;
      EXPECT_EQ(color_chunks_of(again), "sRGB gAMA cHRM") << (int)policy;
      EXPECT_EQ(color_chunk_bytes(again), srgb_chunks(intent)) << (int)policy;
    }
  }
}

TEST(PngEncode, SrgbPrimariesWithAGammaAreWrittenAsGamaNotSrgb) {
  // The sRGB chunk asserts the whole of sRGB, its transfer curve included.
  // Matching on the primaries alone was too loose: a BMP with a calibrated V4
  // header naming sRGB's primaries and a gamma of 2.2 is not an sRGB image,
  // and writing sRGB for it threw the gamma away and claimed a curve the file
  // never stated.  bmpsuite's g/pal8v4.bmp is exactly that file.  The
  // primaries go in cHRM beside the gamma (TheGamutAReaderAlreadyAssumes...).
  GCOL_Color_Info color;
  gcol_color_info_default(&color);
  (void)gcol_color_info_set_gamut(&color, GCOL_PRIMARIES_SRGB);
  color.transfer = GCOL_TRANSFER_GAMMA;
  color.gamma_value = 2.2;

  GIMG_Raster * raster = raster_with_color(color);
  ASSERT_NE(raster, nullptr);

  std::vector<uint8_t> png;
  ASSERT_EQ(save_png(raster, GIMG_META_PRESERVE_ALL, png), GIMG_OK);
  EXPECT_EQ(color_chunks_of(png), "cHRM gAMA");
}

TEST(PngEncode, ColorInfoWithNothingToSayWritesNoColorChunk) {
  GCOL_Color_Info color;
  gcol_color_info_default(&color);

  GIMG_Raster * raster = raster_with_color(color);
  ASSERT_NE(raster, nullptr);

  std::vector<uint8_t> png;
  ASSERT_EQ(save_png(raster, GIMG_META_PRESERVE_ALL, png), GIMG_OK);
  EXPECT_EQ(color_chunks_of(png), "");
}

TEST(PngEncode, DropAllDropsTheColorFromTheRasterToo) {
  GCOL_Color_Info color;
  gcol_color_info_default(&color);
  color.transfer = GCOL_TRANSFER_SRGB;

  GIMG_Raster * raster = raster_with_color(color);
  ASSERT_NE(raster, nullptr);

  std::vector<uint8_t> png;
  ASSERT_EQ(save_png(raster, GIMG_META_DROP_ALL, png), GIMG_OK);
  EXPECT_EQ(color_chunks_of(png), "");
}

TEST(PngEncode, TheChunkAPngArrivedWithWinsOverTheRastersColorInfo) {
  // png_srgb.png carries an sRGB chunk.  Preserving what was actually there
  // and then adding a second statement from the color info would put two
  // color chunks in one file, which PNG 11.3.3.3 does not want.
  std::vector<uint8_t> bytes;
  ASSERT_TRUE(png_test::load_png_file("png_srgb.png", bytes));

  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(bytes.data(), bytes.size(), &s), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(s, nullptr, nullptr, &doc), GIMG_OK);
  ASSERT_EQ(gimg_item_ensure_decoded(gimg_doc_item(doc, 0), nullptr), GIMG_OK);

  GIMG_Stream * out = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  ASSERT_EQ(gimg_doc_save(doc, out, "png", &opts, &report), GIMG_OK);

  const void * buffer = nullptr;
  size_t size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &buffer, &size));
  const uint8_t * p = static_cast<const uint8_t *>(buffer);
  std::vector<uint8_t> written(p, p + size);
  EXPECT_EQ(color_chunks_of(written), "sRGB") << "exactly one, and the file's";

  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
}

TEST(PngEncode, AGammaGamaCannotHoldGoesUnsaid) {
  // gAMA states gamma x 100000 in four bytes, so it cannot hold a gamma above
  // about 42949.  A BMP's V4 gamma is 16.16 fixed point and reaches 65535,
  // and converting one of those to uint32_t is undefined behaviour rather
  // than a large number - UBSan caught it at 4.98588e+09 while fuzzing the
  // PNG round trip.  Such a gamma is now left unsaid, which is what this
  // writer does with everything else it cannot state; it is past 100 as
  // well, which the writer leaves unsaid for the reason below. The setter
  // now refuses such a gamma, so this is the writer's defence.
  GCOL_Color_Info color;
  gcol_color_info_default(&color);
  color.transfer = GCOL_TRANSFER_GAMMA;
  color.gamma_value = 65535.9;

  GIMG_Raster * raster = raster_with_refused_color(color);
  ASSERT_NE(raster, nullptr);

  std::vector<uint8_t> png;
  ASSERT_EQ(save_png(raster, GIMG_META_PRESERVE_ALL, png), GIMG_OK);
  EXPECT_EQ(color_chunks_of(png), "");
}

// A gamma outside 0.01 to 100 is one the reader leaves out of what it loads,
// so the writer leaves it unsaid rather than write a gAMA its own reader
// drops; each end of the range is written. Until 2026-11 a gamma of 150 was
// written as gAMA 15000000. The setter refuses one outside the range, so for
// those rows the description is put there behind its back and the writer's
// check is defence.
TEST(PngEncode, AGammaOutsideWhatATransformAppliesGoesUnsaid) {
  const struct {
    double gamma;
    const char * chunks;
  } rows[] = {{0.0099, ""}, {0.01, "gAMA"}, {100.0, "gAMA"}, {100.5, ""},
      {150.0, ""}};
  for (const auto & row : rows) {
    SCOPED_TRACE(row.gamma);
    GCOL_Color_Info color;
    gcol_color_info_default(&color);
    color.transfer = GCOL_TRANSFER_GAMMA;
    color.gamma_value = row.gamma;
    const bool in_range = row.gamma >= 0.01 && row.gamma <= 100.0;
    GIMG_Raster * raster = in_range ? raster_with_color(color)
                                    : raster_with_refused_color(color);
    ASSERT_NE(raster, nullptr);
    std::vector<uint8_t> png;
    ASSERT_EQ(save_png(raster, GIMG_META_PRESERVE_ALL, png), GIMG_OK);
    EXPECT_EQ(color_chunks_of(png), row.chunks);
  }
}

/** The payload of @p png's gAMA chunk as a number, or 0 with none. */
uint32_t gama_of(const std::vector<uint8_t> & png) {
  for (size_t at = 8; at + 12 <= png.size();) {
    const uint32_t length = ((uint32_t)png[at] << 24) |
        ((uint32_t)png[at + 1] << 16) | ((uint32_t)png[at + 2] << 8) |
        (uint32_t)png[at + 3];
    if (length > png.size() - at - 12) {
      break;
    }
    if (std::memcmp(&png[at + 4], "gAMA", 4) == 0 && length == 4u) {
      return ((uint32_t)png[at + 8] << 24) | ((uint32_t)png[at + 9] << 16) |
          ((uint32_t)png[at + 10] << 8) | (uint32_t)png[at + 11];
    }
    at += 12 + length;
  }
  return 0u;
}

// gAMA states the encoding exponent (11.3.2.2: "a gamma of 1/2.2 would be
// stored as 45455"), and gamma_value is the decoding one, as libs/color
// applies it: each is the other's reciprocal, both ways. Until 2026-11 a
// gamma of 2.2 was written as 220000 and 45455 read back as 0.45455, a round
// trip that agreed with itself and with no other reader.
TEST(PngEncode, GamaStatesTheReciprocalOfTheDecodingExponent) {
  const struct {
    double gamma;
    uint32_t gama;
  } rows[] = {{2.2, 45455u}, {1.8, 55556u}, {2.4, 41667u}, {0.01, 10000000u},
      {100.0, 1000u}};
  for (const auto & row : rows) {
    SCOPED_TRACE(row.gamma);
    GCOL_Color_Info color;
    gcol_color_info_default(&color);
    color.transfer = GCOL_TRANSFER_GAMMA;
    color.gamma_value = row.gamma;
    GIMG_Raster * raster = raster_with_color(color);
    ASSERT_NE(raster, nullptr);
    std::vector<uint8_t> png;
    ASSERT_EQ(save_png(raster, GIMG_META_PRESERVE_ALL, png), GIMG_OK);
    EXPECT_EQ(gama_of(png), row.gama);

    GIMG_Stream * s = nullptr;
    ASSERT_EQ(gimg_stream_create_memory(png.data(), png.size(), &s), GIMG_OK);
    GIMG_Doc * doc = nullptr;
    ASSERT_EQ(gimg_doc_load(s, nullptr, nullptr, &doc), GIMG_OK);
    GIMG_Raster * back = nullptr;
    ASSERT_EQ(
        gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &back), GIMG_OK);
    const GCOL_Color_Info * read = gimg_raster_color_info_const(back);
    ASSERT_NE(read, nullptr);
    EXPECT_EQ(read->transfer, GCOL_TRANSFER_GAMMA);
    EXPECT_NEAR(read->gamma_value, 100000.0 / row.gama, 1e-9);
    gimg_raster_destroy(back);
    gimg_doc_destroy(doc);
    gimg_stream_destroy(s);
  }
}

TEST(PngEncode, LinearTransferIsWrittenAsAGammaOfOne) {
  GCOL_Color_Info color;
  gcol_color_info_default(&color);
  color.transfer = GCOL_TRANSFER_LINEAR;

  GIMG_Raster * raster = raster_with_color(color);
  ASSERT_NE(raster, nullptr);

  std::vector<uint8_t> png;
  ASSERT_EQ(save_png(raster, GIMG_META_PRESERVE_ALL, png), GIMG_OK);
  EXPECT_EQ(color_chunks_of(png), "gAMA");

  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(png.data(), png.size(), &s), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(s, nullptr, nullptr, &doc), GIMG_OK);
  GIMG_Raster * back = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &back), GIMG_OK);
  const GCOL_Color_Info * read = gimg_raster_color_info_const(back);
  ASSERT_NE(read, nullptr);
  EXPECT_NEAR(read->gamma_value, 1.0, 0.0001);
  gimg_raster_destroy(back);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
}

TEST(PngEncode, SavingFromADocumentWhoseRasterTheSaveOwnsReadsNoFreedColor) {
  // color_info_for_save is a copy of the struct, but its icc_bytes points into
  // the raster, and the raster is destroyed as soon as the image data is
  // deflated - well before the colour chunk is written.  When the save had
  // decoded the raster itself, the iCCP branch read freed memory and wrote
  // whatever was there into the file.  The JPEG writer had the same defect,
  // found by ASan; this one is reachable the same way and was not, because
  // every test of the colour path attached the raster to the document.
  //
  // Run under `make test-asan` for the assertion that matters.  The profile
  // check below is the visible half: the bytes must be the ones that went in.
  // A real profile, padded so that its bytes are not every other test's.
  std::vector<uint8_t> profile = test_icc_profile(600, 11);

  // A BMP carries the profile in a V5 header, so loading one gives a document
  // with a profile and no raster on its item.
  GCOL_Color_Info color;
  gcol_color_info_default(&color);
  color.icc_bytes = profile.data();
  color.icc_size = profile.size();
  GIMG_Raster * raster = raster_with_color(color);
  ASSERT_NE(raster, nullptr);

  GIMG_Doc * src = nullptr;
  ASSERT_EQ(gimg_doc_create(&src), GIMG_OK);
  ASSERT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(src, 0), raster));
  GIMG_Stream * bmp_out = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&bmp_out), GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  ASSERT_EQ(gimg_doc_save(src, bmp_out, "bmp", &opts, &report), GIMG_OK);
  const void * bmp_bytes = nullptr;
  size_t bmp_size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(bmp_out, &bmp_bytes, &bmp_size));
  std::vector<uint8_t> bmp(static_cast<const uint8_t *>(bmp_bytes),
      static_cast<const uint8_t *>(bmp_bytes) + bmp_size);
  gimg_stream_destroy(bmp_out);
  gimg_doc_destroy(src);

  GIMG_Stream * in = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(bmp.data(), bmp.size(), &in), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(in, nullptr, nullptr, &doc), GIMG_OK);
  ASSERT_EQ(gimg_item_raster(gimg_doc_item(doc, 0)), nullptr)
      << "the save must decode for itself, or this tests nothing";

  GIMG_Stream * out = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  ASSERT_EQ(gimg_doc_save(doc, out, "png", &opts, &report), GIMG_OK);
  const void * bytes = nullptr;
  size_t size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &bytes, &size));
  std::vector<uint8_t> png(static_cast<const uint8_t *>(bytes),
      static_cast<const uint8_t *>(bytes) + size);
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(in);

  EXPECT_EQ(color_chunks_of(png), "iCCP");

  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(png.data(), png.size(), &s), GIMG_OK);
  GIMG_Doc * back_doc = nullptr;
  ASSERT_EQ(gimg_doc_load(s, nullptr, nullptr, &back_doc), GIMG_OK);
  GIMG_Raster * back = nullptr;
  ASSERT_EQ(
      gimg_item_decode(gimg_doc_item(back_doc, 0), nullptr, &back), GIMG_OK);
  const GCOL_Color_Info * read = gimg_raster_color_info_const(back);
  ASSERT_NE(read, nullptr);
  ASSERT_EQ(read->icc_size, profile.size());
  EXPECT_EQ(std::memcmp(read->icc_bytes, profile.data(), profile.size()), 0)
      << "the profile written must be the one that went in, not whatever the "
         "freed raster's memory happened to hold";
  gimg_raster_destroy(back);
  gimg_doc_destroy(back_doc);
  gimg_stream_destroy(s);
}

TEST(PngEncode, AGamutAReaderWouldNotAssumeIsWrittenAsChrm) {
  // gAMA states the transfer and says nothing about the gamut, so a PNG
  // carrying it alone means sRGB's primaries - which is what a reader
  // assumes when nothing says otherwise. That costs nothing for an sRGB
  // image and loses everything for an Adobe RGB one: a BMP with a calibrated
  // V4 header naming Adobe RGB came out of a save as PNG with its gamma and
  // not its gamut. cHRM (11.3.2.1) is the chunk that says it, and it goes
  // beside gAMA rather than instead of it.
  GCOL_Color_Info color;
  gcol_color_info_default(&color);
  (void)gcol_color_info_set_gamut(&color, GCOL_PRIMARIES_ADOBE_RGB);
  color.transfer = GCOL_TRANSFER_GAMMA;
  color.gamma_value = 2.2;

  std::vector<uint8_t> png;
  ASSERT_EQ(save_png(raster_with_color(color), GIMG_META_PRESERVE_ALL, png),
      GIMG_OK);
  EXPECT_EQ(color_chunks_of(png), "cHRM gAMA");

  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(png.data(), png.size(), &s), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(s, nullptr, nullptr, &doc), GIMG_OK);
  GIMG_Raster * back = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &back), GIMG_OK);
  const GCOL_Color_Info * read = gimg_raster_color_info_const(back);
  ASSERT_NE(read, nullptr);
  EXPECT_EQ(gcol_gamut_identify(&read->gamut, GCOL_GAMUT_TOLERANCE_DEFAULT),
      GCOL_PRIMARIES_ADOBE_RGB);
  EXPECT_EQ(read->transfer, GCOL_TRANSFER_GAMMA);
  EXPECT_NEAR(read->gamma_value, 2.2, 0.0001);
  gimg_raster_destroy(back);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
}

TEST(PngEncode, SrgbsPrimariesBesideAGammaAreWrittenAsChrm) {
  // They used to be left out, on the reasoning that sRGB's primaries are what
  // a PNG with no cHRM means. PNG does not make that a statement: BT.709's
  // primaries are only what 13.14 suggests a decoder assume when no cHRM says
  // otherwise, and 12.2 strongly encourages an encoder that knows the
  // primaries to write cHRM. This library's own reader read the file back with
  // no gamut at all, so the primaries were lost in silence. 44 bytes now state
  // them.
  GCOL_Color_Info color;
  gcol_color_info_default(&color);
  (void)gcol_color_info_set_gamut(&color, GCOL_PRIMARIES_SRGB);
  color.transfer = GCOL_TRANSFER_GAMMA;
  color.gamma_value = 1.8;

  std::vector<uint8_t> png;
  ASSERT_EQ(save_png(raster_with_color(color), GIMG_META_PRESERVE_ALL, png),
      GIMG_OK);
  EXPECT_EQ(color_chunks_of(png), "cHRM gAMA");
}

TEST(PngEncode, AWhitePointWithNoPrimariesWritesNoChrm) {
  // A regression, and the reason GCOL_Color_Info has two flags rather than
  // one.  A TIFF may carry WhitePoint (318) without PrimaryChromaticities
  // (319); with a single "gamut_stated" flag that file set it, and saving as
  // PNG wrote a cHRM whose three primaries were all (0, 0) - a chunk stating
  // a gamut no colour is inside.  Three primaries are what make a gamut, so
  // that is what the writer tests.
  GCOL_Color_Info color;
  gcol_color_info_default(&color);
  color.gamut.white.x = 0.3127;
  color.gamut.white.y = 0.3290;
  color.white_stated = true;
  color.transfer = GCOL_TRANSFER_GAMMA;
  color.gamma_value = 2.2;

  std::vector<uint8_t> png;
  ASSERT_EQ(save_png(raster_with_color(color), GIMG_META_PRESERVE_ALL, png),
      GIMG_OK);
  EXPECT_EQ(color_chunks_of(png), "gAMA")
      << "the curve is still written; only the half-gamut is not";
}

TEST(PngEncode, ChrmIsNotWrittenBesideAProfile) {
  // The profile is the more specific statement and supersedes it; 11.3.3.3
  // does not want the two of them disagreeing in one file.
  const std::vector<uint8_t> profile = test_icc_profile();
  GCOL_Color_Info color;
  gcol_color_info_default(&color);
  (void)gcol_color_info_set_gamut(&color, GCOL_PRIMARIES_ADOBE_RGB);
  color.icc_bytes = profile.data();
  color.icc_size = profile.size();

  std::vector<uint8_t> png;
  ASSERT_EQ(save_png(raster_with_color(color), GIMG_META_PRESERVE_ALL, png),
      GIMG_OK);
  EXPECT_EQ(color_chunks_of(png), "iCCP");
}

TEST(PngEncode, AGamutWithNoTransferIsStillWritten) {
  // Either half of the pair may be absent. A gamut with no curve is written
  // as cHRM alone, the same way a BMP's calibrated header leaves its gamma at
  // zero when nothing stated one.
  GCOL_Color_Info color;
  gcol_color_info_default(&color);
  (void)gcol_color_info_set_gamut(&color, GCOL_PRIMARIES_ADOBE_RGB);

  std::vector<uint8_t> png;
  ASSERT_EQ(save_png(raster_with_color(color), GIMG_META_PRESERVE_ALL, png),
      GIMG_OK);
  EXPECT_EQ(color_chunks_of(png), "cHRM");

  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(png.data(), png.size(), &s), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(s, nullptr, nullptr, &doc), GIMG_OK);
  GIMG_Raster * back = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &back), GIMG_OK);
  const GCOL_Color_Info * read = gimg_raster_color_info_const(back);
  ASSERT_NE(read, nullptr);
  EXPECT_EQ(gcol_gamut_identify(&read->gamut, GCOL_GAMUT_TOLERANCE_DEFAULT),
      GCOL_PRIMARIES_ADOBE_RGB);
  EXPECT_EQ(read->transfer, GCOL_TRANSFER_UNKNOWN)
      << "the file stated no curve, so neither does the raster";
  gimg_raster_destroy(back);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
}

namespace {

/** A file loaded, re-saved with the given options, and decoded again. */
struct ResavedPng {
  std::vector<uint8_t> bytes;
  std::vector<uint8_t> pixels; ///< Decoded, row-major, no stride padding.
  uint32_t width = 0;
  uint32_t height = 0;
  uint8_t channels = 0;
  uint8_t bits = 0;
  uint8_t color_type = 0;
  uint8_t bit_depth = 0;
  uint8_t interlace = 0;
};

/** Flatten a raster's pixels, dropping the stride padding. */
void flatten(const GIMG_Raster * r, ResavedPng & out) {
  const GIMG_Pixel_Format * fmt = gimg_raster_format(r);
  out.width = gimg_raster_width(r);
  out.height = gimg_raster_height(r);
  out.channels = fmt->channel_count;
  out.bits = fmt->bits_per_channel[0];
  const size_t row = (size_t)out.width * gimg_raster_bytes_per_pixel(fmt);
  const size_t stride = gimg_raster_stride_bytes(r);
  const auto * p = (const unsigned char *)gimg_raster_pixels_const(r);
  out.pixels.resize(row * out.height);
  for (uint32_t y = 0; y < out.height; y++) {
    memcpy(out.pixels.data() + (size_t)y * row, p + (size_t)y * stride, row);
  }
}

/** Load a fixture, save it again with @p interlaced, and decode the result. */
::testing::AssertionResult resave(
    const char * fixture, int interlaced, ResavedPng & out) {
  std::vector<uint8_t> file;
  if (!png_test::load_png_file(fixture, file)) {
    return ::testing::AssertionFailure() << "missing fixture " << fixture;
  }
  GIMG_Stream * in_s = nullptr;
  if (gimg_stream_create_memory(file.data(), file.size(), &in_s) != GIMG_OK) {
    return ::testing::AssertionFailure() << "input stream";
  }
  GIMG_Doc * doc = nullptr;
  GIMG_Result r = gimg_doc_load(in_s, nullptr, nullptr, &doc);
  if (r != GIMG_OK) {
    gimg_stream_destroy(in_s);
    return ::testing::AssertionFailure() << "load: " << (int)r;
  }
  GIMG_Stream * out_s = nullptr;
  if (gimg_stream_create_memory_output(&out_s) != GIMG_OK) {
    gimg_doc_destroy(doc);
    gimg_stream_destroy(in_s);
    return ::testing::AssertionFailure() << "output stream";
  }
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  opts.png_interlaced = (unsigned int)interlaced;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(doc, out_s, "png", &opts, &report);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(in_s);
  if (r != GIMG_OK) {
    gimg_stream_destroy(out_s);
    return ::testing::AssertionFailure() << "save: " << (int)r;
  }
  const void * p = nullptr;
  size_t n = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &p, &n));
  out.bytes.assign((const uint8_t *)p, (const uint8_t *)p + n);
  gimg_stream_destroy(out_s);
  if (out.bytes.size() < 34u) {
    return ::testing::AssertionFailure() << "output too short to hold an IHDR";
  }
  out.bit_depth = out.bytes[24];
  out.color_type = out.bytes[25];
  out.interlace = out.bytes[28];

  GIMG_Stream * back_s = nullptr;
  if (gimg_stream_create_memory(out.bytes.data(), out.bytes.size(), &back_s)
      != GIMG_OK) {
    return ::testing::AssertionFailure() << "reload stream";
  }
  GIMG_Doc * back = nullptr;
  r = gimg_doc_load(back_s, nullptr, nullptr, &back);
  if (r != GIMG_OK) {
    gimg_stream_destroy(back_s);
    return ::testing::AssertionFailure() << "reload: " << (int)r;
  }
  GIMG_Raster * raster = nullptr;
  r = gimg_item_decode(gimg_doc_item(back, 0), nullptr, &raster);
  if (r != GIMG_OK) {
    gimg_doc_destroy(back);
    gimg_stream_destroy(back_s);
    return ::testing::AssertionFailure() << "decode: " << (int)r;
  }
  flatten(raster, out);
  gimg_raster_destroy(raster);
  gimg_doc_destroy(back);
  gimg_stream_destroy(back_s);
  return ::testing::AssertionSuccess();
}

} // namespace

/**
 * Adam7 is a reordering: the interlaced save is the same picture.
 *
 * The property needs no reference decoder. PNG 8.2 splits the image into
 * seven passes and writes each as its own little image; nothing about the
 * samples changes, so a file saved interlaced and the same file saved
 * progressively must decode to identical pixels, and to the same colour type
 * and bit depth. Anything else is the writer scattering a pass to the wrong
 * place.
 *
 * It is run over files rather than over rasters built in the test, and that
 * is the point. A document assembled in memory has no PNG behind it, so the
 * writer picks the colour type from the raster's format alone and picks 0 or
 * 6 every time. Colour types 2 and 4 are only ever written when the document
 * *came from* a PNG that used them - which meant the interlaced writer's
 * per-pixel path for both, at 8 and at 16 bits, had never run: four branches,
 * uncovered, in a function whose other half was exercised constantly.
 *
 * The interlace byte of each output is checked too. Without that a writer
 * that ignored the option entirely would pass every other assertion here, by
 * writing the same progressive file twice.
 */
TEST(PngEncode, AnInterlacedSaveIsTheSamePictureAsAProgressiveOne) {
  const char * fixtures[] = {
      // Colour type 2, at both depths and at a size with seven live passes.
      "png_gradient_64x64_rgb.png",
      "png_rgb_no_palette.png",
      "png_rgb16_bkgd.png",
      // Colour type 4, which nothing but a type 4 file can make the writer
      // emit.
      "png_grayalpha8_16x16.png",
      "png_grayalpha16_16x16.png",
      "png_1x1_grayalpha.png",
      "png_16bit_grayalpha.png",
      // And the types the synthetic round-trips already reach, so that a
      // change breaking one of them says so here as well.
      "png_gray1_33x9.png",
      "png_gray4_32x8.png",
      "png_pal4_33x9.png",
      "png_16bit_gray.png",
      "png_16bit_rgba.png",
      "png_palette_trns_bkgd_hist.png",
      "png_gray4_trns_bkgd_sbit.png",
  };

  for (const char * fixture : fixtures) {
    SCOPED_TRACE(fixture);
    ResavedPng plain, woven;
    ASSERT_TRUE(resave(fixture, 0, plain));
    ASSERT_TRUE(resave(fixture, 1, woven));

    EXPECT_EQ(plain.interlace, 0u) << "asked for a progressive file";
    EXPECT_EQ(woven.interlace, 1u)
        << "asked for an interlaced file and got a progressive one, so "
           "everything below is comparing a file with itself";
    EXPECT_EQ(woven.color_type, plain.color_type)
        << "interlacing changed the colour type";
    EXPECT_EQ(woven.bit_depth, plain.bit_depth)
        << "interlacing changed the bit depth";
    ASSERT_EQ(woven.width, plain.width);
    ASSERT_EQ(woven.height, plain.height);
    ASSERT_EQ(woven.channels, plain.channels);
    ASSERT_EQ(woven.bits, plain.bits);
    ASSERT_EQ(woven.pixels.size(), plain.pixels.size());
    for (size_t i = 0; i < plain.pixels.size(); i++) {
      if (woven.pixels[i] != plain.pixels[i]) {
        const size_t per_pixel =
            (size_t)plain.channels * (plain.bits == 16 ? 2u : 1u);
        const size_t pixel = i / per_pixel;
        FAIL() << "pixel (" << pixel % plain.width << ","
               << pixel / plain.width << ") byte " << i % per_pixel
               << ": interlaced " << (int)woven.pixels[i] << ", progressive "
               << (int)plain.pixels[i];
      }
    }
  }
}

namespace {

/** Append a chunk of @p type carrying @p payload, with its CRC. */
void append_chunk(std::vector<uint8_t> & out, const char * type,
    const std::vector<uint8_t> & payload) {
  const uint32_t n = (uint32_t)payload.size();
  out.push_back((uint8_t)(n >> 24));
  out.push_back((uint8_t)(n >> 16));
  out.push_back((uint8_t)(n >> 8));
  out.push_back((uint8_t)n);
  std::vector<uint8_t> body(type, type + 4);
  body.insert(body.end(), payload.begin(), payload.end());
  out.insert(out.end(), body.begin(), body.end());
  const uint32_t crc = exif_test::png_crc(body.data(), body.size());
  out.push_back((uint8_t)(crc >> 24));
  out.push_back((uint8_t)(crc >> 16));
  out.push_back((uint8_t)(crc >> 8));
  out.push_back((uint8_t)crc);
}

/** A copy of @p base with @p type carrying @p payload inserted after IHDR. */
std::vector<uint8_t> with_chunk_after_ihdr(const std::vector<uint8_t> & base,
    const char * type, const std::vector<uint8_t> & payload) {
  const size_t after_ihdr = 8u + 4u + 4u + 13u + 4u;
  std::vector<uint8_t> chunk;
  append_chunk(chunk, type, payload);
  std::vector<uint8_t> out(base.begin(), base.begin() + (long)after_ihdr);
  out.insert(out.end(), chunk.begin(), chunk.end());
  out.insert(out.end(), base.begin() + (long)after_ihdr, base.end());
  return out;
}

/** The payload of the first chunk of @p type in @p png, empty if absent. */
std::vector<uint8_t> chunk_payload(
    const std::vector<uint8_t> & png, const char * type) {
  size_t i = 8;
  while (i + 12 <= png.size()) {
    const uint32_t n = ((uint32_t)png[i] << 24) | ((uint32_t)png[i + 1] << 16) |
        ((uint32_t)png[i + 2] << 8) | (uint32_t)png[i + 3];
    if (memcmp(&png[i + 4], type, 4) == 0 && i + 12 + n <= png.size()) {
      return std::vector<uint8_t>(
          png.begin() + (long)(i + 8), png.begin() + (long)(i + 8 + n));
    }
    if (memcmp(&png[i + 4], "IEND", 4) == 0) { break; }
    i += 12u + (size_t)n;
  }
  return {};
}

/** A copy of @p base with one tEXt chunk inserted straight after the IHDR. */
std::vector<uint8_t> with_text_chunk(const std::vector<uint8_t> & base,
    const std::string & keyword, const std::string & text) {
  // signature (8) + length (4) + type (4) + IHDR payload (13) + CRC (4).
  const size_t after_ihdr = 8u + 4u + 4u + 13u + 4u;
  std::vector<uint8_t> payload(keyword.begin(), keyword.end());
  payload.push_back(0);
  payload.insert(payload.end(), text.begin(), text.end());
  std::vector<uint8_t> chunk;
  append_chunk(chunk, "tEXt", payload);
  std::vector<uint8_t> out(base.begin(), base.begin() + (long)after_ihdr);
  out.insert(out.end(), chunk.begin(), chunk.end());
  out.insert(out.end(), base.begin() + (long)after_ihdr, base.end());
  return out;
}

/** The keywords of every tEXt chunk in @p png, in file order. */
std::vector<std::string> text_keywords(const std::vector<uint8_t> & png) {
  std::vector<std::string> out;
  size_t i = 8;
  while (i + 8 <= png.size()) {
    const uint32_t n = ((uint32_t)png[i] << 24) | ((uint32_t)png[i + 1] << 16) |
        ((uint32_t)png[i + 2] << 8) | (uint32_t)png[i + 3];
    const std::string type((const char *)&png[i + 4], 4);
    if (type == "tEXt" && i + 8 + n <= png.size()) {
      const uint8_t * p = &png[i + 8];
      size_t kw = 0;
      while (kw < n && p[kw] != 0) {
        kw++;
      }
      out.push_back(std::string((const char *)p, kw));
    }
    if (type == "IEND") {
      break;
    }
    i += 12u + (size_t)n;
  }
  return out;
}

/** Save @p png's document again under @p policy and hand back the bytes. */
::testing::AssertionResult resave_with_policy(const std::vector<uint8_t> & png,
    GIMG_Meta_Policy policy, std::vector<uint8_t> & out) {
  GIMG_Stream * in_s = nullptr;
  if (gimg_stream_create_memory(png.data(), png.size(), &in_s) != GIMG_OK) {
    return ::testing::AssertionFailure() << "input stream";
  }
  GIMG_Doc * doc = nullptr;
  GIMG_Result r = gimg_doc_load(in_s, nullptr, nullptr, &doc);
  if (r != GIMG_OK) {
    gimg_stream_destroy(in_s);
    return ::testing::AssertionFailure() << "load: " << (int)r;
  }
  GIMG_Stream * out_s = nullptr;
  if (gimg_stream_create_memory_output(&out_s) != GIMG_OK) {
    gimg_doc_destroy(doc);
    gimg_stream_destroy(in_s);
    return ::testing::AssertionFailure() << "output stream";
  }
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = policy;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(doc, out_s, "png", &opts, &report);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(in_s);
  if (r != GIMG_OK) {
    gimg_stream_destroy(out_s);
    return ::testing::AssertionFailure() << "save: " << (int)r;
  }
  const void * p = nullptr;
  size_t n = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &p, &n));
  out.assign((const uint8_t *)p, (const uint8_t *)p + n);
  gimg_stream_destroy(out_s);
  return ::testing::AssertionSuccess();
}

} // namespace

namespace {

/**
 * Save @p png again, optionally replacing its raster with an opaque colour
 * one of the same size and depth. Returns the bytes written.
 */
::testing::AssertionResult resave_recolored_to(
    const std::vector<uint8_t> & png, const GIMG_Pixel_Format * recolor_to,
    GIMG_Meta_Policy policy, std::vector<uint8_t> & out) {
  GIMG_Stream * in_s = nullptr;
  if (gimg_stream_create_memory(png.data(), png.size(), &in_s) != GIMG_OK) {
    return ::testing::AssertionFailure() << "input stream";
  }
  GIMG_Doc * doc = nullptr;
  GIMG_Result r = gimg_doc_load(in_s, nullptr, nullptr, &doc);
  if (r != GIMG_OK) {
    gimg_stream_destroy(in_s);
    return ::testing::AssertionFailure() << "load: " << (int)r;
  }
  GIMG_Item * item = gimg_doc_item(doc, 0);
  if (recolor_to) {
    GIMG_Raster * gray = nullptr;
    r = gimg_item_decode(item, nullptr, &gray);
    if (r != GIMG_OK) {
      gimg_doc_destroy(doc);
      gimg_stream_destroy(in_s);
      return ::testing::AssertionFailure() << "decode: " << (int)r;
    }
    GIMG_Raster * rgba = nullptr;
    r = gimg_raster_create(gimg_raster_width(gray), gimg_raster_height(gray),
        recolor_to, GIMG_RASTER_OWNED, nullptr, 0, &rgba);
    if (r == GIMG_OK) {
      // Opaque, and a colour rather than a gray: a gray raster with alpha is
      // written as gray with alpha (colour type 4) since 2026-11-30, and
      // what the callers here want is a frame that changes colour type to
      // truecolour. (This filled every byte with 0x40, a gray at a quarter
      // alpha, which went to colour type 6 only because the writer had no
      // gray with alpha to offer.)
      const GIMG_Pixel_Format * f = gimg_raster_format(rgba);
      const bool wide = f->bits_per_channel[0] == 16;
      for (uint32_t y = 0; y < gimg_raster_height(rgba); y++) {
        uint8_t * p = (uint8_t *)gimg_raster_pixels(rgba) +
            (size_t)y * gimg_raster_stride_bytes(rgba);
        for (uint32_t x = 0; x < gimg_raster_width(rgba); x++) {
          const uint16_t px[4] = {0x40u, 0x50u, 0x60u, (uint16_t)(wide ? 0xFFFFu : 0xFFu)};
          for (int c = 0; c < 4; c++) {
            if (wide) {
              const uint16_t v = c < 3 ? (uint16_t)(px[c] * 257u) : px[c];
              std::memcpy(p + ((size_t)x * 4u + (size_t)c) * 2u, &v, 2u);
            }
            else {
              p[(size_t)x * 4u + (size_t)c] = (uint8_t)px[c];
            }
          }
        }
      }
      EXPECT_EQ(GIMG_OK, gimg_item_set_raster(item, rgba));
    }
    gimg_raster_destroy(gray);
    if (r != GIMG_OK) {
      gimg_doc_destroy(doc);
      gimg_stream_destroy(in_s);
      return ::testing::AssertionFailure() << "raster: " << (int)r;
    }
  }
  GIMG_Stream * out_s = nullptr;
  if (gimg_stream_create_memory_output(&out_s) != GIMG_OK) {
    gimg_doc_destroy(doc);
    gimg_stream_destroy(in_s);
    return ::testing::AssertionFailure() << "output stream";
  }
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = policy;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  r = gimg_doc_save(doc, out_s, "png", &opts, &report);
  if (r == GIMG_OK) {
    const void * p = nullptr;
    size_t n = 0;
    EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out_s, &p, &n));
    out.assign((const uint8_t *)p, (const uint8_t *)p + n);
  }
  gimg_stream_destroy(out_s);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(in_s);
  return r == GIMG_OK ? ::testing::AssertionSuccess()
                      : ::testing::AssertionFailure() << "save: " << (int)r;
}

/** The PRESERVE_ALL case, which is what every caller of this wanted. */
::testing::AssertionResult resave_maybe_recolored(
    const std::vector<uint8_t> & png, bool recolor,
    std::vector<uint8_t> & out) {
  return resave_recolored_to(
      png, recolor ? &GIMG_PIXEL_RGBA8 : nullptr, GIMG_META_PRESERVE_ALL, out);
}

/** Every chunk type in @p png, in the order written. */
std::vector<std::string> chunk_types(const std::vector<uint8_t> & png) {
  std::vector<std::string> out;
  size_t i = 8;
  while (i + 12 <= png.size()) {
    const uint32_t n = ((uint32_t)png[i] << 24) | ((uint32_t)png[i + 1] << 16) |
        ((uint32_t)png[i + 2] << 8) | (uint32_t)png[i + 3];
    out.push_back(std::string((const char *)&png[i + 4], 4));
    if (out.back() == "IEND") { break; }
    if (i + 12u + (size_t)n < i) { break; }
    i += 12u + (size_t)n;
  }
  return out;
}

bool has_chunk(const std::vector<uint8_t> & png, const char * type) {
  const std::vector<std::string> ts = chunk_types(png);
  return std::find(ts.begin(), ts.end(), std::string(type)) != ts.end();
}

} // namespace

/**
 * A policy that edits Exif rewrites the chunk and frees what it built.
 *
 * STRIP_GPS and NORMALIZE_EXIF both hand the eXIf payload to the Exif code and
 * write back whatever comes out, which means a buffer allocated per chunk and
 * released after it is written. PRESERVE_ALL edits nothing and writes the
 * original bytes straight through, so it allocates nothing - and that is the
 * control: it tells the two editing policies apart from a save that simply
 * copies everything.
 *
 * The distinguishing assertion is on the bytes. A normalized payload differs
 * from the one the file arrived with; a preserved one does not. Whether the
 * temporary is freed is the ASan build's question, and this is the input that
 * puts it on that path.
 */
TEST(PngEncode, AnEditingPolicyRewritesTheExifChunkItWasGiven) {
  std::vector<uint8_t> file;
  ASSERT_TRUE(png_test::load_png_file("png_exif_orientation.png", file));
  const std::vector<uint8_t> original = chunk_payload(file, "eXIf");
  ASSERT_FALSE(original.empty()) << "fixture must carry an eXIf chunk";

  std::vector<uint8_t> preserved;
  ASSERT_TRUE(resave_with_policy(file, GIMG_META_PRESERVE_ALL, preserved));
  // PRESERVE_ALL keeps every tag, but the pixels were turned upright when
  // the picture was decoded, so the Orientation it carries goes out as 1:
  // only that field differs from what the file arrived with.
  {
    const std::vector<uint8_t> kept = chunk_payload(preserved, "eXIf");
    ASSERT_EQ(kept.size(), original.size());
    size_t differing = 0;
    for (size_t i = 0; i < kept.size(); i++) {
      differing += kept[i] != original[i];
    }
    EXPECT_LE(differing, 2u)
        << "control: PRESERVE_ALL changes only the orientation value";
  }

  std::vector<uint8_t> normalized;
  ASSERT_TRUE(
      resave_with_policy(file, GIMG_META_NORMALIZE_EXIF, normalized));
  const std::vector<uint8_t> after = chunk_payload(normalized, "eXIf");
  EXPECT_FALSE(after.empty())
      << "normalizing must rewrite the chunk, not drop it";
  if (original != chunk_payload(preserved, "eXIf")) {
    EXPECT_EQ(after, chunk_payload(preserved, "eXIf"))
        << "both policies put the orientation out as 1";
  }
}

/**
 * An sBIT is rewritten, not copied, when the frame changes channel count.
 *
 * sBIT says how many bits of each stored sample carry real data, and it is
 * laid out by colour type: one count for grayscale, three for truecolour.
 * A frame that arrives grayscale and is written as truecolour therefore needs
 * a different chunk, not the one it came with - PNG 11.3.2.4 fixes the length
 * by colour type, so copying it through would produce a chunk a decoder must
 * reject.
 *
 * No fixture reaches this. Every PNG in the tree round-trips at the colour
 * type and depth it arrived as: splicing an sBIT into all 79 of them and
 * saving produced 87 keeps, 2 drops and no rewrites. The rewrite needs the
 * raster to change between load and save, which is the documented
 * load-modify-set_raster-save path, and only a caller can do that.
 *
 * The depth is deliberately unchanged. sBIT does not survive a change of
 * depth at all - a count taken before 13.12 rescaling would tell a decoder to
 * shift data that has already been scaled - so narrowing to 8 bits drops the
 * chunk instead of rewriting it, which was the first thing this test tried.
 */
TEST(PngEncode, AnSBitIsRewrittenWhenTheFrameChangesChannelCount) {
  std::vector<uint8_t> base;
  ASSERT_TRUE(png_test::load_png_file("png_2x2_gray.png", base));
  // Four significant bits of the eight stored: small enough to still be legal
  // once the channel count changes, which a count of 8 would also be - the
  // point is only that it is a value we can recognise on the way out.
  const std::vector<uint8_t> sbit_gray{4};
  const std::vector<uint8_t> with_sbit =
      with_chunk_after_ihdr(base, "sBIT", sbit_gray);

  std::vector<uint8_t> kept;
  ASSERT_TRUE(resave_maybe_recolored(with_sbit, false, kept));
  EXPECT_EQ(chunk_payload(kept, "sBIT"), sbit_gray)
      << "control: written as grayscale again, the chunk is carried through "
         "unchanged - if this already differed, the comparison below would "
         "not be about the channel count";

  std::vector<uint8_t> rewritten;
  ASSERT_TRUE(resave_maybe_recolored(with_sbit, true, rewritten));
  const std::vector<uint8_t> out_sbit = chunk_payload(rewritten, "sBIT");
  ASSERT_FALSE(out_sbit.empty()) << "the chunk must be rewritten, not dropped";
  ASSERT_GE(out_sbit.size(), 3u)
      << "truecolour states a count per colour channel (PNG 11.3.2.4)";
  for (size_t i = 0; i < 3; i++) {
    EXPECT_EQ(out_sbit[i], 4u)
        << "channel " << i
        << ": a gray level repeated into R, G and B is significant in each to "
           "exactly the same degree";
  }
  if (out_sbit.size() == 4u) {
    // The writer added this channel; every bit of it is its own. Asserting 4
    // here was the first version of this test, and the code was right: an
    // alpha the source never had cannot inherit the source's count.
    EXPECT_EQ(out_sbit[3], 8u)
        << "a synthesized alpha channel is significant in all of its bits";
  }
}


/**
 * STRIP_GPS drops the text chunks that carry a location and keeps the rest.
 *
 * PNG has no GPS chunk. What a location looks like in a PNG is a tEXt, zTXt or
 * iTXt keyword - "GPS Latitude", ImageMagick's "exif:GPSLatitude" - and
 * deciding which keywords mean that is a rule written out in the saver. The
 * rule was never exercised: the policy tests all work on eXIf blobs, and no
 * fixture in the suite carries a text chunk at all, so the whole predicate was
 * dead code that looked live.
 *
 * Each keyword is asserted both ways. Under STRIP_GPS a location keyword must
 * go and every other keyword must stay - a policy that dropped all text would
 * pass a one-sided test - and under PRESERVE_ALL every one of them, location
 * or not, must survive, because that policy is a promise not to touch
 * anything.
 *
 * The keywords either side of the boundary are the point: "GPS" and
 * "GPS Latitude" are locations, "GPSish" is a word that starts with the same
 * three letters, and "exif:GPSLatitude" is a location only because of the
 * prefix rule that "exif:Orientation" is not caught by.
 */
TEST(PngEncode, StrippingGpsDropsTheTextChunksThatCarryALocation) {
  std::vector<uint8_t> base;
  ASSERT_TRUE(png_test::load_png_file("png_2x2_gray.png", base));

  struct Case {
    const char * keyword;
    bool is_location;
  };
  const Case cases[] = {
      {"GPS", true},
      {"GPS Latitude", true},
      {"gps longitude", true},
      {"EXIF:GPSLatitude", true},
      {"exif:gpsaltitude", true},
      // Not locations, and each is next to one that is.
      {"GPSish", false},
      {"GP", false},
      {"exif:Orientation", false},
      {"Comment", false},
      {"Description", false},
      {"Author", false},
  };

  for (const Case & c : cases) {
    SCOPED_TRACE(c.keyword);
    const std::vector<uint8_t> png =
        with_text_chunk(base, c.keyword, "a value that does not matter");
    ASSERT_EQ(text_keywords(png).size(), 1u)
        << "the fixture must carry exactly the one chunk under test";

    std::vector<uint8_t> stripped, preserved;
    ASSERT_TRUE(resave_with_policy(png, GIMG_META_STRIP_GPS, stripped));
    ASSERT_TRUE(resave_with_policy(png, GIMG_META_PRESERVE_ALL, preserved));

    const std::vector<std::string> after_strip = text_keywords(stripped);
    const std::vector<std::string> after_preserve = text_keywords(preserved);

    if (c.is_location) {
      EXPECT_TRUE(after_strip.empty())
          << "STRIP_GPS kept a location keyword: " << after_strip[0];
    }
    else {
      ASSERT_EQ(after_strip.size(), 1u)
          << "STRIP_GPS dropped a keyword that names no location";
      EXPECT_EQ(after_strip[0], c.keyword);
    }
    ASSERT_EQ(after_preserve.size(), 1u)
        << "PRESERVE_ALL is a promise not to touch anything";
    EXPECT_EQ(after_preserve[0], c.keyword);
  }
}

namespace {

/** One pixel of an RGBA raster, whatever its depth, widened to 16 bits. */
void narrow_get(
    const GIMG_Raster * r, uint32_t x, uint32_t y, uint16_t out[4]) {
  const GIMG_Pixel_Format * f = gimg_raster_format(r);
  const auto * p = (const unsigned char *)gimg_raster_pixels_const(r);
  const unsigned char * q = p + (size_t)y * gimg_raster_stride_bytes(r) +
      (size_t)x * gimg_raster_bytes_per_pixel(f);
  if (f->bits_per_channel[0] == 16) {
    const auto * u = (const uint16_t *)(const void *)q;
    for (int k = 0; k < 4; k++) { out[k] = u[k]; }
  }
  else {
    for (int k = 0; k < 4; k++) { out[k] = q[k]; }
  }
}

void narrow_put(GIMG_Raster * r, uint32_t x, uint32_t y, const uint16_t v[4]) {
  const GIMG_Pixel_Format * f = gimg_raster_format(r);
  auto * p = (unsigned char *)gimg_raster_pixels(r);
  unsigned char * q = p + (size_t)y * gimg_raster_stride_bytes(r) +
      (size_t)x * gimg_raster_bytes_per_pixel(f);
  if (f->bits_per_channel[0] == 16) {
    auto * u = (uint16_t *)(void *)q;
    for (int k = 0; k < 4; k++) { u[k] = v[k]; }
  }
  else {
    for (int k = 0; k < 4; k++) { q[k] = (unsigned char)v[k]; }
  }
}

/** Every pixel of a decoded raster, stride padding removed. */
std::vector<uint8_t> narrow_pixels(const GIMG_Raster * r) {
  const GIMG_Pixel_Format * f = gimg_raster_format(r);
  const size_t row =
      (size_t)gimg_raster_width(r) * gimg_raster_bytes_per_pixel(f);
  const size_t stride = gimg_raster_stride_bytes(r);
  const auto * p = (const unsigned char *)gimg_raster_pixels_const(r);
  std::vector<uint8_t> out(row * gimg_raster_height(r));
  for (uint32_t y = 0; y < gimg_raster_height(r); y++) {
    memcpy(out.data() + (size_t)y * row, p + (size_t)y * stride, row);
  }
  return out;
}

/** The colour type and bit depth of a PNG's IHDR, and its tRNS length. */
struct PngHead {
  int color_type = -1;
  int bit_depth = -1;
  int trns_size = -1; ///< -1 when the file carries no tRNS chunk.
};

PngHead png_head(const std::vector<uint8_t> & b) {
  PngHead h;
  for (size_t i = 8; i + 8 < b.size();) {
    const unsigned len = ((unsigned)b[i] << 24) | ((unsigned)b[i + 1] << 16) |
        ((unsigned)b[i + 2] << 8) | (unsigned)b[i + 3];
    const std::string type((const char *)&b[i + 4], 4);
    if (type == "IHDR") {
      h.bit_depth = b[i + 16];
      h.color_type = b[i + 17];
    }
    else if (type == "tRNS") {
      h.trns_size = (int)len;
    }
    i += 12u + len;
    if (type == "IEND") { break; }
  }
  return h;
}

/**
 * Load @p file, run @p edit over the decoded raster, save as PNG, and report
 * what the writer chose and whether the edit came back.
 */
struct NarrowResult {
  PngHead head;
  bool survived = false;
  std::vector<uint8_t> wrote, read_back;
};

NarrowResult save_after_editing(
    const char * file, const std::function<void(GIMG_Raster *)> & edit) {
  NarrowResult nr;
  std::vector<uint8_t> bytes;
  if (!png_test::load_png_file(file, bytes)) { return nr; }
  GIMG_Stream * in = nullptr;
  if (gimg_stream_create_memory(bytes.data(), bytes.size(), &in) != GIMG_OK) {
    return nr;
  }
  GIMG_Doc * doc = nullptr;
  if (gimg_doc_load(in, nullptr, nullptr, &doc) != GIMG_OK) {
    gimg_stream_destroy(in);
    return nr;
  }
  GIMG_Item * item = gimg_doc_item(doc, 0);
  EXPECT_EQ(gimg_item_ensure_decoded(item, nullptr), GIMG_OK);
  GIMG_Raster * raster = gimg_item_raster(item);
  if (raster) {
    edit(raster);
    nr.wrote = narrow_pixels(raster);
  }
  GIMG_Stream * sink = nullptr;
  std::vector<uint8_t> out;
  if (gimg_stream_create_memory_output(&sink) == GIMG_OK) {
    GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
    opts.jpeg_quality = 95;
    GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
    if (gimg_doc_save(doc, sink, "png", &opts, &report) == GIMG_OK) {
      const void * p = nullptr;
      size_t n = 0;
      EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(sink, &p, &n));
      out.assign((const uint8_t *)p, (const uint8_t *)p + n);
    }
    gimg_stream_destroy(sink);
  }
  gimg_doc_destroy(doc);
  gimg_stream_destroy(in);
  if (out.empty()) { return nr; }
  nr.head = png_head(out);

  GIMG_Stream * back = nullptr;
  if (gimg_stream_create_memory(out.data(), out.size(), &back) != GIMG_OK) {
    return nr;
  }
  GIMG_Doc * doc2 = nullptr;
  if (gimg_doc_load(back, nullptr, nullptr, &doc2) == GIMG_OK) {
    GIMG_Raster * r2 = nullptr;
    if (gimg_item_decode(gimg_doc_item(doc2, 0), nullptr, &r2) == GIMG_OK &&
        r2) {
      nr.read_back = narrow_pixels(r2);
      gimg_raster_destroy(r2);
    }
    gimg_doc_destroy(doc2);
  }
  gimg_stream_destroy(back);
  nr.survived = !nr.read_back.empty() && nr.read_back == nr.wrote;
  return nr;
}

const uint16_t OPAQUE16 = 0xFFFFu;

} // namespace

/**
 * A grayscale or truecolour PNG with a tRNS key decodes to RGBA, and the
 * writer puts it back the narrow way when the decoded raster still obeys
 * PNG 11.3.2.1: one fully transparent key colour, nothing partial, and no
 * opaque pixel wearing that colour.
 *
 * The rule matters because a caller's edit can break it, and the failure is
 * silent: if the writer narrowed anyway, an opaque pixel painted the key
 * colour would come back transparent - a valid PNG of the wrong picture.
 *
 * So each case edits one pixel, saves, and asks two questions: which colour
 * type the writer chose, and whether the pixels survived. The control is the
 * case that keeps the rule - without it, a writer that simply never narrowed
 * would pass every other case here.
 *
 * These run at 16 bits because the check reads the raster two bytes at a time
 * for a 16-bit frame and one byte at a time otherwise, and no fixture carried
 * a tRNS chunk at 16 bits, so the wide half had never executed.
 */
// A grayscale frame that arrived at 1, 2 or 4 bits is written back at that
// depth only when every sample could have come from it: PNG 13.12 rescales a
// sample of depth d to 8 bits as round(s * 255 / (2^d-1)), and reversing that
// is exact only for the values the rescaling can produce.  At depth 1 those
// are 0 and 255, at depth 2 they are 0, 85, 170 and 255, and at depth 4 the
// multiples of 17.
//
// gimg_png_gray_fits_depth says which, and its "no" had never been taken:
// every fixture reaching it was a picture that had come from that depth, so
// nothing had asked the writer to notice a sample that had not.  A broken
// check would narrow anyway and quietly round the sample away, and the loaded
// picture would still match the fixture it came from.  Both answers are
// asserted here, so the narrowing cannot pass by never happening or by
// always happening.
TEST(PngEncode, AGraySampleThatCannotSurviveTheNarrowDepthKeepsEightBits) {
  struct Case {
    const char * file;
    int depth;
    int representable; ///< A value that depth can hold exactly.
  };
  // 136 is 8*255/15 and 170 is 2*255/3; both are exactly what reversing the
  // rescale gives, so they narrow.  128 is not reachable at any of the three.
  const Case cases[] = {
      {"png_gray1_32x8.png", 1, 255},
      {"png_gray2_32x8.png", 2, 170},
      {"png_gray4_32x8.png", 4, 136},
  };
  const uint16_t breaks = 128;
  for (const Case & c : cases) {
    SCOPED_TRACE(std::string(c.file) + " at depth " + std::to_string(c.depth));
    auto set00 = [](GIMG_Raster * r, unsigned value) {
      const GIMG_Pixel_Format * f = gimg_raster_format(r);
      // These decode to one 8-bit channel; writing four would run off the
      // pixel.
      ASSERT_EQ(f->channel_count, 1u);
      ASSERT_EQ(f->bits_per_channel[0], 8u);
      ((unsigned char *)gimg_raster_pixels(r))[0] = (unsigned char)value;
    };

    // Untouched, the frame goes back out at the depth it came in at.  Without
    // this the two edits below could both pass on a writer that never narrows.
    const NarrowResult plain =
        save_after_editing(c.file, [](GIMG_Raster *) {});
    ASSERT_FALSE(plain.wrote.empty()) << "fixture did not load";
    EXPECT_EQ(plain.head.color_type, 0);
    EXPECT_EQ(plain.head.bit_depth, c.depth)
        << "the writer stopped narrowing a frame that never changed";
    EXPECT_TRUE(plain.survived);

    // A sample that depth can hold: still narrowed.
    const NarrowResult ok = save_after_editing(
        c.file, [&](GIMG_Raster * r) { set00(r, (unsigned)c.representable); });
    ASSERT_FALSE(ok.wrote.empty());
    EXPECT_EQ(ok.head.bit_depth, c.depth)
        << "a sample this depth can hold should not have forced 8 bits";
    EXPECT_TRUE(ok.survived) << "the representable sample did not come back";

    // A sample it cannot: 8 bits, and the sample survives rather than being
    // rounded to the nearest one the narrow depth could have held.
    const NarrowResult wide =
        save_after_editing(c.file, [&](GIMG_Raster * r) { set00(r, breaks); });
    ASSERT_FALSE(wide.wrote.empty());
    EXPECT_EQ(wide.head.color_type, 0);
    EXPECT_EQ(wide.head.bit_depth, 8)
        << "a sample outside the depth was narrowed into it anyway";
    EXPECT_TRUE(wide.survived) << "the sample was rounded away";
    ASSERT_FALSE(wide.read_back.empty());
    EXPECT_EQ((unsigned)wide.read_back[0], (unsigned)breaks);
  }
}

TEST(PngEncode, AnEditThatBreaksTheTrnsRuleStopsTheNarrowing) {
  struct Case {
    const char * file;
    const char * what;
    std::function<void(GIMG_Raster *)> edit;
    int want_color_type; ///< What the writer must choose after the edit.
  };

  // The key colour is read out of the fixture rather than written in here, so
  // a change to the fixture cannot quietly make a case stop testing anything.
  auto key_of = [](GIMG_Raster * r, uint16_t key[4]) -> bool {
    for (uint32_t y = 0; y < gimg_raster_height(r); y++) {
      for (uint32_t x = 0; x < gimg_raster_width(r); x++) {
        uint16_t v[4];
        narrow_get(r, x, y, v);
        if (v[3] == 0) {
          memcpy(key, v, sizeof(uint16_t) * 4);
          return true;
        }
      }
    }
    return false;
  };

  // A grayscale frame whose transparency no key can hold stays grayscale,
  // with an alpha channel: colour type 4, which PNG gives gray with alpha
  // (it was 6 until 2026-11-30, when the writer had no gray with alpha to
  // offer a frame that arrived as colour type 0).
  const std::vector<Case> cases = {
      {"png_gray16_trns_4x2.png", "one pixel half transparent",
          [](GIMG_Raster * r) {
            uint16_t v[4];
            narrow_get(r, 0, 0, v);
            v[3] = 0x8000u;
            narrow_put(r, 0, 0, v);
          },
          4},
      {"png_rgb16_trns_4x2.png", "one pixel half transparent",
          [](GIMG_Raster * r) {
            uint16_t v[4];
            narrow_get(r, 0, 0, v);
            v[3] = 0x8000u;
            narrow_put(r, 0, 0, v);
          },
          6},
      // Half-transparency on a pixel that ALREADY wears the key colour. The
      // obvious "make some pixel half transparent" case does not test this
      // rule on its own: that pixel becomes the first non-opaque one, so it
      // becomes the key, and the genuinely transparent pixels then trip the
      // "more than one transparent colour" rule instead. Deleting the partial
      // check left the test green. Breaking one rule at a time is the only
      // way either check is on the hook for its own answer.
      {"png_gray16_trns_4x2.png", "the key pixel made half transparent",
          [key_of](GIMG_Raster * r) {
            uint16_t key[4];
            if (!key_of(r, key)) { return; }
            const uint16_t v[4] = {key[0], key[1], key[2], 0x8000u};
            narrow_put(r, 1, 0, v);
          },
          4},
      {"png_rgb16_trns_4x2.png", "the key pixel made half transparent",
          [key_of](GIMG_Raster * r) {
            uint16_t key[4];
            if (!key_of(r, key)) { return; }
            const uint16_t v[4] = {key[0], key[1], key[2], 0x8000u};
            narrow_put(r, 1, 0, v);
          },
          6},
      {"png_gray16_trns_4x2.png", "a second transparent colour",
          [](GIMG_Raster * r) {
            const uint16_t v[4] = {0x7777u, 0x7777u, 0x7777u, 0};
            narrow_put(r, 3, 1, v);
          },
          4},
      {"png_rgb16_trns_4x2.png", "a second transparent colour",
          [](GIMG_Raster * r) {
            const uint16_t v[4] = {0x7777u, 0x8888u, 0x9999u, 0};
            narrow_put(r, 3, 1, v);
          },
          6},
      {"png_gray16_trns_4x2.png", "an opaque pixel wearing the key",
          [key_of](GIMG_Raster * r) {
            uint16_t key[4];
            if (!key_of(r, key)) { return; }
            const uint16_t v[4] = {key[0], key[1], key[2], OPAQUE16};
            narrow_put(r, 2, 0, v);
          },
          4},
      {"png_rgb16_trns_4x2.png", "an opaque pixel wearing the key",
          [key_of](GIMG_Raster * r) {
            uint16_t key[4];
            if (!key_of(r, key)) { return; }
            const uint16_t v[4] = {key[0], key[1], key[2], OPAQUE16};
            narrow_put(r, 2, 0, v);
          },
          6},
      {"png_gray16_trns_4x2.png", "a grey pixel given a colour cast",
          [](GIMG_Raster * r) {
            uint16_t v[4];
            narrow_get(r, 3, 0, v);
            v[0] = 0xF00Fu;
            narrow_put(r, 3, 0, v);
          },
          // Colour type 2 is not on offer here: this writer only writes
          // types 2 and 4 for a document that arrived as one, so a frame
          // that came in grayscale and stopped being grayscale goes to 6.
          6},
      // The controls: an edit that keeps every rule must still narrow, or the
      // cases above would pass against a writer that never narrows at all.
      {"png_gray16_trns_4x2.png", "control: a different grey, still narrowable",
          [](GIMG_Raster * r) {
            const uint16_t v[4] = {0x2222u, 0x2222u, 0x2222u, OPAQUE16};
            narrow_put(r, 1, 1, v);
          },
          0},
      {"png_rgb16_trns_4x2.png", "control: a different colour, still narrowable",
          [](GIMG_Raster * r) {
            const uint16_t v[4] = {0x2222u, 0x3333u, 0x4444u, OPAQUE16};
            narrow_put(r, 1, 1, v);
          },
          2},
  };

  for (const Case & c : cases) {
    SCOPED_TRACE(std::string(c.file) + ": " + c.what);
    const NarrowResult nr = save_after_editing(c.file, c.edit);
    ASSERT_FALSE(nr.wrote.empty()) << "the fixture did not decode";
    ASSERT_EQ(nr.head.bit_depth, 16) << "a 16-bit raster must stay 16-bit";
    EXPECT_EQ(nr.head.color_type, c.want_color_type);
    EXPECT_TRUE(nr.survived)
        << "the pixels the caller wrote are not the pixels that came back";
    if (c.want_color_type == 0 || c.want_color_type == 2) {
      EXPECT_EQ(nr.head.trns_size, c.want_color_type == 0 ? 2 : 6)
          << "a narrowed frame carries the key as a tRNS chunk";
    }
    else {
      EXPECT_EQ(nr.head.trns_size, -1)
          << "colour type 6 has an alpha channel and needs no tRNS";
    }
  }
}

// Every metadata policy, over a file carrying every kind of ancillary chunk.
//
// The saver writes ancillary chunks from four separate loops, one per policy
// family, and each loop decides again - on its own - whether a chunk is
// semantic, whether it still applies after a change of color type, and whether
// it must be deferred until after PLTE.  That is the same set of decisions
// written four times, and only two of the four had ever run over a file with
// anything in it to decide about: the KEEP_RAW_ONLY loop's whole body, the one
// that retargets and defers an unknown chunk, was at zero hits.
//
// The fixture carries one of each kind at once - a private chunk with no
// meaning to anybody (prVt), a known semantic one (gAMA), one whose payload
// depends on the color type (bKGD), one that must follow PLTE (hIST), and one
// that the policies disagree about (tEXt) - so each policy is asked the same
// question and answers for itself.  A palette source is used because that is
// what makes bKGD and hIST meaningful and deferral real.
TEST(PngEncode, EachMetadataPolicyDecidesEveryAncillaryChunkForItself) {
  std::vector<uint8_t> base;
  ASSERT_TRUE(png_test::load_png_file("png_palette_trns_bkgd_hist.png", base))
      << "Run tests/data/png/generate.py";
  ASSERT_TRUE(has_chunk(base, "PLTE")) << "the source must be a palette image";
  ASSERT_TRUE(has_chunk(base, "bKGD")) << "it must arrive carrying bKGD";
  ASSERT_TRUE(has_chunk(base, "hIST")) << "and hIST";

  // A private chunk: lowercase third letter would make it "safe to copy", so
  // the reserved bit is left clear and the name is simply unknown.
  const std::vector<uint8_t> priv = {'h', 'e', 'l', 'l', 'o'};
  std::vector<uint8_t> png = with_chunk_after_ihdr(base, "prVt", priv);
  // gAMA: known semantic, four bytes of 100000 (gamma 1/2.2 * 100000).
  png = with_chunk_after_ihdr(png, "gAMA", {0x00, 0x00, 0xB1, 0x8F});
  // tEXt: known semantic, and the policies disagree about it.
  {
    std::vector<uint8_t> t = {'C', 'o', 'm', 'm', 'e', 'n', 't', 0};
    for (char c : std::string("policy sweep")) { t.push_back((uint8_t)c); }
    png = with_chunk_after_ihdr(png, "tEXt", t);
  }

  // What each policy is for, read off the four chunks that separate them:
  // prVt is something only the file knows, gAMA is semantic metadata that the
  // document model also carries as a common field, tEXt is semantic metadata
  // that it does not, and bKGD/hIST are semantic metadata tied to the palette.
  struct P {
    GIMG_Meta_Policy policy;
    const char * name;
    bool keeps_private;   ///< prVt: a chunk with no meaning to this library.
    bool keeps_common;    ///< gAMA: semantic, and a common field as well.
    bool keeps_semantic;  ///< tEXt: semantic and nothing more.
    /**
     * bKGD and hIST.  gimg_png_chunk_is_known_semantic() names eight chunks -
     * iCCP, sRGB, gAMA, cHRM, eXIf, tEXt, zTXt, iTXt - and bKGD and hIST are
     * not among them, so KEEP_RAW_ONLY treats them as content the file came
     * with rather than metadata about it and keeps them, while
     * KEEP_COMMON_ONLY, which keeps only what the document model carries,
     * does not.  That is the one place the two "keep some" policies disagree
     * in the other direction, and it is why they need separate columns.
     */
    bool keeps_palette_tied;
  };
  const P policies[] = {
      {GIMG_META_PRESERVE_ALL, "PRESERVE_ALL", true, true, true, true},
      {GIMG_META_DROP_ALL, "DROP_ALL", false, false, false, false},
      // The two Exif policies edit one chunk and pass everything else
      // through, so on a file with no eXIf they must match PRESERVE_ALL
      // exactly - which is what makes them a control for it.
      {GIMG_META_STRIP_GPS, "STRIP_GPS", true, true, true, true},
      {GIMG_META_NORMALIZE_EXIF, "NORMALIZE_EXIF", true, true, true, true},
      {GIMG_META_KEEP_RAW_ONLY, "KEEP_RAW_ONLY", true, false, false, true},
      {GIMG_META_KEEP_COMMON_ONLY, "KEEP_COMMON_ONLY", false, true, false,
          false},
  };
  static_assert(sizeof(policies) / sizeof(policies[0]) ==
          (size_t)GIMG_META_POLICY_COUNT,
      "a policy was added and this sweep did not notice");

  // Twice: once with the palette left alone, and once with the raster
  // replaced by a grayscale one.  The second is what makes the retargeting
  // real - a bKGD for a palette image is one byte, an index, and for a
  // grayscale one it is a two-byte level, so the saver must rewrite it or
  // drop it rather than copy a byte that now means something else.  hIST has
  // no grayscale form at all and must go.
  for (const GIMG_Pixel_Format * recolor : {(const GIMG_Pixel_Format *)nullptr,
           &GIMG_PIXEL_GRAY8}) {
    for (const P & p : policies) {
      SCOPED_TRACE(std::string(p.name) +
          (recolor ? ", recolored to grayscale" : ", palette kept"));
      std::vector<uint8_t> out;
      ASSERT_TRUE(resave_recolored_to(png, recolor, p.policy, out));
      std::string got;
      for (const std::string & t : chunk_types(out)) { got += t + " "; }
      std::printf("  %-18s %-12s %s\n", p.name,
          recolor ? "grayscale" : "palette", got.c_str());
      const bool palette_kept = !recolor;

      EXPECT_EQ(has_chunk(out, "prVt"), p.keeps_private)
          << "a private chunk is exactly what separates the policies that "
             "keep what the file came with from the ones that do not";
      // KEEP_COMMON_ONLY writes the document's own common metadata rather
      // than the chunks the file arrived with, and that metadata lives on the
      // raster's color info - so replacing the raster replaces it, and there
      // is no gamma left to write.  Every other policy that keeps gAMA keeps
      // the chunk itself and is unaffected.
      const bool gama_expected =
          p.keeps_common && (palette_kept || p.policy != GIMG_META_KEEP_COMMON_ONLY);
      EXPECT_EQ(has_chunk(out, "gAMA"), gama_expected)
          << "gAMA is semantic metadata that is also a common color field";
      EXPECT_EQ(has_chunk(out, "tEXt"), p.keeps_semantic)
          << "tEXt is semantic and nothing the document model carries, so it "
             "goes only where all semantic metadata goes";
      // This fixture's palette holds no neutral entry, and a background that
      // is not a shade of gray has no grayscale bKGD to become (PNG 11.3.5.1
      // gives color type 0 a single level).  So on the recolored half it is
      // dropped by every policy, which is the retargeting working rather than
      // the policy changing its mind; the test below asks the retarget
      // directly, with a background that can translate.
      EXPECT_EQ(has_chunk(out, "bKGD"), p.keeps_palette_tied && palette_kept)
          << "bKGD is not one of the eight chunks this library calls known "
             "semantic metadata, so KEEP_RAW_ONLY keeps it and "
             "KEEP_COMMON_ONLY does not";
      EXPECT_EQ(has_chunk(out, "hIST"), p.keeps_palette_tied && palette_kept)
          << "hIST is one frequency per palette entry (PNG 11.3.2.4), so it "
             "cannot survive a frame that has no palette";
      EXPECT_EQ(has_chunk(out, "PLTE"), palette_kept)
          << "PLTE is the picture, not metadata about it";
      EXPECT_EQ(has_chunk(out, "tRNS"), palette_kept)
          << "so is tRNS, which is this image's alpha";
      if (has_chunk(out, "bKGD")) {
        EXPECT_EQ(chunk_payload(out, "bKGD").size(), 1u)
            << "bKGD is a single palette index for a palette image";
      }

      // PNG 11.3.3.3 and 11.3.2.4: bKGD and hIST refer to palette entries, so
      // where they survive they must follow PLTE.  This is the deferral the
      // saver does in every one of its four loops.
      const std::vector<std::string> ts = chunk_types(out);
      const auto plte = std::find(ts.begin(), ts.end(), std::string("PLTE"));
      for (const char * after : {"bKGD", "hIST"}) {
        const auto at = std::find(ts.begin(), ts.end(), std::string(after));
        if (at == ts.end()) { continue; }
        ASSERT_NE(plte, ts.end())
            << after << " was written but there is no PLTE for it to index";
        EXPECT_LT(plte - ts.begin(), at - ts.begin())
            << after << " must come after PLTE";
      }

      EXPECT_TRUE(has_chunk(out, "IHDR"));
      EXPECT_TRUE(has_chunk(out, "IEND"));
    }
  }
}

// PNG 11.3.5.1: bKGD says what color to show the image against, and the shape
// of that statement depends on the color type - one palette index, one gray
// level, or three samples.  So a save that changes the color type must
// rewrite the chunk, or drop it when the new color type cannot say the same
// thing, rather than carry bytes forward that now mean something else.
//
// All three outcomes, named: kept when nothing changed, rewritten when the
// background translates, dropped when it does not.  The rewritten case is
// also the only one that exercises the saver's deferral buffer, because a
// rewritten payload lives in a local that goes out of scope before the chunk
// is written after PLTE - so it has to be copied, and until now nothing had
// made it copy anything.
TEST(PngEncode, ABackgroundIsRewrittenOrDroppedWhenTheColourTypeChanges) {
  std::vector<uint8_t> gray;
  ASSERT_TRUE(png_test::load_png_file("png_2x2_gray.png", gray))
      << "Run tests/data/png/generate.py";

  struct Case {
    const char * what;
    std::vector<uint8_t> bkgd;         ///< Payload for an 8-bit gray source.
    const GIMG_Pixel_Format * to;      ///< nullptr keeps the color type.
    bool survives;
    size_t out_size;
  };
  const Case cases[] = {
      {"gray to gray: nothing to translate", {0x00, 0x80}, nullptr, true, 2u},
      // A gray background is R=G=B in truecolor, so it always translates.
      {"gray to RGBA: one level becomes three samples", {0x00, 0x80},
          &GIMG_PIXEL_RGBA8, true, 6u},
      {"gray to RGBA, black", {0x00, 0x00}, &GIMG_PIXEL_RGBA8, true, 6u},
      {"gray to RGBA, white", {0x00, 0xFF}, &GIMG_PIXEL_RGBA8, true, 6u},
      // PNG 11.3.5.1 gives a grayscale bKGD two bytes; one is not that chunk
      // and is not carried into a new file.
      {"a payload the source's own color type never had", {0x80}, nullptr,
          false, 0u},
  };

  // Both policy families, because the saver writes ancillary chunks from one
  // loop per family and each does this same work over again - including its
  // own copy of the deferral buffer.
  const struct {
    GIMG_Meta_Policy policy;
    const char * name;
  } policies[] = {{GIMG_META_PRESERVE_ALL, "PRESERVE_ALL"},
      {GIMG_META_KEEP_RAW_ONLY, "KEEP_RAW_ONLY"}};

  for (const auto & pol : policies) {
    for (const Case & c : cases) {
      SCOPED_TRACE(std::string(pol.name) + ": " + c.what);
      const std::vector<uint8_t> png =
          with_chunk_after_ihdr(gray, "bKGD", c.bkgd);
      std::vector<uint8_t> out;
      ASSERT_TRUE(resave_recolored_to(png, c.to, pol.policy, out));
      ASSERT_EQ(has_chunk(out, "bKGD"), c.survives);
      if (!c.survives) { continue; }
      const std::vector<uint8_t> got = chunk_payload(out, "bKGD");
      EXPECT_EQ(got.size(), c.out_size);
      if (c.to == &GIMG_PIXEL_RGBA8 && got.size() == 6u) {
        EXPECT_EQ(got[0], c.bkgd[0]);
        EXPECT_EQ(got[1], c.bkgd[1]);
        EXPECT_EQ(got[2], c.bkgd[0]);
        EXPECT_EQ(got[3], c.bkgd[1]);
        EXPECT_EQ(got[4], c.bkgd[0]);
        EXPECT_EQ(got[5], c.bkgd[1]) << "a gray background is R = G = B";
      }
      if (!c.to) {
        EXPECT_EQ(got, c.bkgd)
            << "nothing changed, so the bytes must be the ones that arrived";
      }
    }
  }
}

// What happens when a palette image's raster is replaced by one whose colors
// are not in the palette.
//
// gimg_png_save keeps the source's PLTE whenever the document came from a
// palette file and the raster is RGBA8 - which is exactly what decoding a
// palette PNG hands back, so the ordinary edit-a-pixel-and-save round trip
// lands here.  Every pixel must then name a palette entry, and one that does
// not makes the save fail with GIMG_ERR_UNSUPPORTED.
//
// That is a deliberate refusal rather than a wrong picture, and this pins it
// so it cannot become one silently.  It is not obviously the right refusal:
// the writer could re-derive a palette, or fall back to truecolor, and either
// would change what existing callers get, so the choice is not one to make
// from inside a test.  What the test does say is that the refusal is total -
// a single pixel off the palette is enough - and that it is the only thing
// standing between a caller and a picture drawn from the wrong colors.
namespace {

/**
 * Every frame of a PNG, decoded and laid end to end.
 *
 * Each frame contributes its shape and its pixels, so two vectors compare
 * equal only when the files describe the same animation pixel for pixel.
 * Empty when anything fails, which the caller checks against a control.
 */
std::vector<uint8_t> decoded_frames(const std::vector<uint8_t> & png) {
  std::vector<uint8_t> flat;
  GIMG_Stream * in = nullptr;
  if (gimg_stream_create_memory(png.data(), png.size(), &in) != GIMG_OK) {
    return {};
  }
  GIMG_Doc * doc = nullptr;
  if (gimg_doc_load(in, nullptr, nullptr, &doc) != GIMG_OK) {
    gimg_stream_destroy(in);
    return {};
  }
  size_t count = gimg_doc_item_count(doc);
  for (size_t i = 0; i < count; i++) {
    GIMG_Item * item = gimg_doc_item(doc, i);
    GIMG_Raster * raster = nullptr;
    if (!item || gimg_item_decode(item, nullptr, &raster) != GIMG_OK) {
      gimg_doc_destroy(doc);
      gimg_stream_destroy(in);
      return {};
    }
    uint32_t w = gimg_raster_width(raster);
    uint32_t h = gimg_raster_height(raster);
    const GIMG_Pixel_Format * fmt = gimg_raster_format(raster);
    size_t bpp = (size_t)fmt->channel_count *
        (gimg_pixel_format_channel_bits(fmt, 0) / 8u);
    size_t stride = gimg_raster_stride_bytes(raster);
    const auto * px =
        static_cast<const uint8_t *>(gimg_raster_pixels_const(raster));
    for (uint8_t byte : {(uint8_t)(w & 0xFFu), (uint8_t)(w >> 8),
             (uint8_t)(h & 0xFFu), (uint8_t)(h >> 8), (uint8_t)bpp}) {
      flat.push_back(byte);
    }
    for (uint32_t y = 0; y < h; y++) {
      flat.insert(flat.end(), px + (size_t)y * stride,
          px + (size_t)y * stride + (size_t)w * bpp);
    }
    gimg_raster_destroy(raster);
  }
  gimg_doc_destroy(doc);
  gimg_stream_destroy(in);
  return flat;
}

/** Load, save with @a options, and hand back what was written. */
bool resave_with(const std::vector<uint8_t> & png,
    const GIMG_Save_Options * options, GIMG_Result * out_result,
    std::vector<uint8_t> & out) {
  GIMG_Stream * in = nullptr;
  if (gimg_stream_create_memory(png.data(), png.size(), &in) != GIMG_OK) {
    return false;
  }
  GIMG_Doc * doc = nullptr;
  if (gimg_doc_load(in, nullptr, nullptr, &doc) != GIMG_OK) {
    gimg_stream_destroy(in);
    return false;
  }
  GIMG_Stream * os = nullptr;
  if (gimg_stream_create_memory_output(&os) != GIMG_OK) {
    gimg_doc_destroy(doc);
    gimg_stream_destroy(in);
    return false;
  }
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  *out_result = gimg_doc_save(doc, os, "png", options, &report);
  const void * buf = nullptr;
  size_t size = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(os, &buf, &size));
  out.assign(static_cast<const uint8_t *>(buf),
      static_cast<const uint8_t *>(buf) + size);
  gimg_stream_destroy(os);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(in);
  return true;
}

} // namespace

// An APNG frame is composited onto the canvas before it becomes a raster, so
// the frames a document holds are finished pictures. Writing them back with
// the blend operation the file carried asks a decoder to composite them a
// second time, and a partly transparent frame comes back more opaque than it
// went in - 0x80 became 0xBF, and would keep climbing over more frames.
//
// The three files here are the same animation shape with the alpha moved
// around, which is what decides whether the second composite is visible:
// partial alpha shows it, opaque pixels hide it, and a frame that disposes to
// background hides it because OVER then lands on transparency.
TEST(PngEncode, AFrameAlreadyCompositedIsNotCompositedAgain) {
  for (const char * name : {"png_apng_blend_over_partial.png",
           "png_apng_ct4.png", "png_apng_2frame.png"}) {
    SCOPED_TRACE(name);
    std::vector<uint8_t> src;
    ASSERT_TRUE(png_test::load_png_file(name, src))
        << "Run tests/data/png/generate.py";
    std::vector<uint8_t> want = decoded_frames(src);
    ASSERT_FALSE(want.empty()) << "the fixture itself must decode";

    GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
    GIMG_Result r = GIMG_ERR_INTERNAL;
    std::vector<uint8_t> saved;
    ASSERT_TRUE(resave_with(src, &opts, &r, saved));
    ASSERT_EQ(r, GIMG_OK);
    EXPECT_EQ(decoded_frames(saved), want)
        << "every frame must come back the color it went in as";
  }
}

// A palette PNG whose picture has left its palette.
//
// Two ways in. One is an edit: paint a pixel a color the table does not hold.
// The other needs no edit at all - an APNG frame is composited before it
// becomes a raster, and compositing a partly transparent palette entry onto
// another one makes a color that is in no palette, so a color-type-3 APNG can
// have frames its own PLTE cannot spell the moment it is read.
//
// The palette is a way of storing the picture, so by default the writer picks
// another way: a palette built from the raster, or truecolor. Both are exact.
// GIMG_PNG_PALETTE_KEEP is for the caller who means the indices instead, and
// refuses - before writing anything, which is the part that was wrong when
// refusing was the only behavior.
TEST(PngEncode, APaletteThePictureHasLeftIsReplacedUnlessTheCallerKeepsIt) {
  std::vector<uint8_t> base;
  ASSERT_TRUE(png_test::load_png_file("png_palette_trns_bkgd_hist.png", base))
      << "Run tests/data/png/generate.py";

  // Control: untouched, it saves through its own palette.
  {
    GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
    GIMG_Result r = GIMG_ERR_INTERNAL;
    std::vector<uint8_t> saved;
    ASSERT_TRUE(resave_with(base, &opts, &r, saved));
    ASSERT_EQ(r, GIMG_OK);
    EXPECT_TRUE(has_chunk(saved, "PLTE"))
        << "nothing has changed, so the entries and their order are kept";
    EXPECT_EQ(decoded_frames(saved), decoded_frames(base));
  }

  // One pixel painted off the palette, under each setting.
  struct Case {
    uint8_t palette_option;
    const char * label;
    GIMG_Result expect;
  };
  const Case cases[] = {
      {GIMG_PNG_PALETTE_AUTO, "AUTO", GIMG_OK},
      {GIMG_PNG_PALETTE_NEVER, "NEVER", GIMG_OK},
      {GIMG_PNG_PALETTE_KEEP, "KEEP", GIMG_ERR_UNSUPPORTED},
  };
  for (const Case & c : cases) {
    for (bool interlaced : {false, true}) {
      SCOPED_TRACE(std::string(c.label) +
          (interlaced ? " interlaced" : " not interlaced"));
      GIMG_Stream * in_s = nullptr;
      ASSERT_EQ(gimg_stream_create_memory(base.data(), base.size(), &in_s),
          GIMG_OK);
      GIMG_Doc * doc = nullptr;
      ASSERT_EQ(gimg_doc_load(in_s, nullptr, nullptr, &doc), GIMG_OK);
      GIMG_Item * item = gimg_doc_item(doc, 0);
      GIMG_Raster * ras = nullptr;
      ASSERT_EQ(gimg_item_decode(item, nullptr, &ras), GIMG_OK);
      const GIMG_Pixel_Format * fmt = gimg_raster_format(ras);
      ASSERT_EQ(fmt->channel_count, 4)
          << "a palette PNG decodes to RGBA8, which is the format the saver "
             "reuses the palette for";
      auto * px = (unsigned char *)gimg_raster_pixels(ras);
      px[0] = 0x11;  // no entry of this palette is 0x11,0x22,0x33
      px[1] = 0x22;
      px[2] = 0x33;
      px[3] = 0xFF;
      ASSERT_EQ(GIMG_OK, gimg_item_set_raster(item, ras));

      GIMG_Stream * os = nullptr;
      ASSERT_EQ(gimg_stream_create_memory_output(&os), GIMG_OK);
      GIMG_Save_Options so = GIMG_SAVE_OPTIONS_INIT;
      so.metadata_policy = GIMG_META_PRESERVE_ALL;
      so.png_interlaced = interlaced ? 1 : 0;
      so.png_palette = c.palette_option;
      GIMG_Save_Report rep = GIMG_SAVE_REPORT_INIT;
      EXPECT_EQ(gimg_doc_save(doc, os, "png", &so, &rep), c.expect);

      const void * buf = nullptr;
      size_t size = 0;
      ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(os, &buf, &size));
      if (c.expect == GIMG_OK) {
        std::vector<uint8_t> saved(static_cast<const uint8_t *>(buf),
            static_cast<const uint8_t *>(buf) + size);
        std::vector<uint8_t> back = decoded_frames(saved);
        ASSERT_FALSE(back.empty());
        EXPECT_EQ(back[5], 0x11);
        EXPECT_EQ(back[6], 0x22);
        EXPECT_EQ(back[7], 0x33)
            << "whichever color type it chose, the new color must survive";
        if (c.palette_option == GIMG_PNG_PALETTE_NEVER) {
          EXPECT_FALSE(has_chunk(saved, "PLTE")) << "NEVER means truecolor";
        }
        // AUTO is free to build a palette that does fit, and for a six-pixel
        // fixture it measures that one as the larger file and writes
        // truecolor instead - which is AUTO's documented rule and not this
        // test's subject. What matters here is that neither setting kept the
        // palette the picture had left.
        else if (has_chunk(saved, "PLTE")) {
          EXPECT_NE(chunk_payload(saved, "PLTE"), chunk_payload(base, "PLTE"))
              << "a palette it built, not the one that no longer fits";
        }
      }
      else {
        EXPECT_EQ(size, 0u)
            << "a refusal decided before the signature leaves no file behind";
        EXPECT_EQ(rep.bytes_written, 0u);
      }
      gimg_stream_destroy(os);
      gimg_doc_destroy(doc);
      gimg_stream_destroy(in_s);
    }
  }
}

// The APNG half of the same question, which no edit is needed to reach: this
// file is a valid color-type-3 animation, and the writer could not save what
// it had just read. It got as far as the IDAT before a pixel of frame 1 had no
// index, so it left a truncated PNG on the stream and returned a result code
// after it.
TEST(PngEncode, APaletteAnimationCompositingHasLeftIsStillSaved) {
  std::vector<uint8_t> src;
  ASSERT_TRUE(png_test::load_png_file("png_apng_ct3_trns.png", src))
      << "Run tests/data/png/generate.py";
  std::vector<uint8_t> want = decoded_frames(src);
  ASSERT_FALSE(want.empty());

  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  GIMG_Result r = GIMG_ERR_INTERNAL;
  std::vector<uint8_t> saved;
  ASSERT_TRUE(resave_with(src, &opts, &r, saved));
  EXPECT_EQ(r, GIMG_OK) << "a file this library read, it can write";
  EXPECT_EQ(decoded_frames(saved), want);
  EXPECT_FALSE(has_chunk(saved, "PLTE"))
      << "an animation gets truecolor rather than a palette per frame: every "
         "APNG frame shares one color type";

  // KEEP says the palette is the point, so it refuses - and writes nothing.
  GIMG_Save_Options keep = GIMG_SAVE_OPTIONS_INIT;
  keep.png_palette = GIMG_PNG_PALETTE_KEEP;
  std::vector<uint8_t> refused;
  ASSERT_TRUE(resave_with(src, &keep, &r, refused));
  EXPECT_EQ(r, GIMG_ERR_UNSUPPORTED);
  EXPECT_EQ(refused.size(), 0u);
}

// ---------------------------------------------------------------------------
// Grayscale APNGs with alpha, and one colour type for every frame
// ---------------------------------------------------------------------------

namespace {

/** A document loaded from @p bytes, which it keeps. */
struct GrayDoc {
  std::vector<uint8_t> bytes;
  GIMG_Doc * doc = nullptr;
  explicit GrayDoc(std::vector<uint8_t> b) : bytes(std::move(b)) {
    GIMG_Stream * s = nullptr;
    EXPECT_EQ(gimg_stream_create_memory(bytes.data(), bytes.size(), &s),
        GIMG_OK);
    EXPECT_EQ(gimg_doc_load(s, nullptr, nullptr, &doc), GIMG_OK);
    gimg_stream_destroy(s);
  }
  GrayDoc(const GrayDoc &) = delete;
  GrayDoc & operator=(const GrayDoc &) = delete;
  ~GrayDoc() { gimg_doc_destroy(doc); }
};

/** Each frame of @p doc, decoded with the defaults, as its bytes row by row. */
std::vector<std::vector<uint8_t>> frames_of(GIMG_Doc * doc) {
  std::vector<std::vector<uint8_t>> out;
  for (size_t i = 0; doc && i < gimg_doc_item_count(doc); i++) {
    GIMG_Raster * r = nullptr;
    EXPECT_EQ(gimg_item_decode(gimg_doc_item(doc, i), nullptr, &r), GIMG_OK);
    if (!r) {
      continue;
    }
    const size_t row = gimg_raster_bytes_per_pixel(gimg_raster_format(r)) *
        gimg_raster_width(r);
    std::vector<uint8_t> v;
    for (uint32_t y = 0; y < gimg_raster_height(r); y++) {
      const uint8_t * p = (const uint8_t *)gimg_raster_pixels_const(r) +
          (size_t)y * gimg_raster_stride_bytes(r);
      v.insert(v.end(), p, p + row);
    }
    out.push_back(v);
    gimg_raster_destroy(r);
  }
  return out;
}

/** @p doc saved as PNG with the defaults. */
std::vector<uint8_t> saved_png(const GIMG_Doc * doc) {
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&s), GIMG_OK);
  EXPECT_EQ(gimg_doc_save(doc, s, "png", nullptr, nullptr), GIMG_OK);
  const void * b = nullptr;
  size_t n = 0;
  EXPECT_EQ(gimg_stream_output_buffer(s, &b, &n), GIMG_OK);
  std::vector<uint8_t> out((const uint8_t *)b, (const uint8_t *)b + n);
  gimg_stream_destroy(s);
  return out;
}

} // namespace

// A grayscale APNG whose canvas the extension leaves transparent in places
// decodes to gray with alpha, and is written back as gray with alpha, colour
// type 4, at its own depth: a tRNS key cannot stand for its transparency,
// because frame 1 holds an opaque black and the cleared canvas is
// transparent black. The reload is the same frames. Before 2026-11-30 the
// decoder gave the file no alpha, so it went back as colour type 0, opaque.
// tests/codec/test_second_reference.cpp asks image-rs, Pillow and libpng
// (through ImageMagick) about the written file.
TEST(PngEncode, AGrayscaleApngWithTransparencyIsWrittenAsGrayWithAlpha) {
  for (const char * name : {"png_apng_ct0_canvas.png", "png_apng_ct0_canvas16.png"}) {
    SCOPED_TRACE(name);
    std::vector<uint8_t> file;
    ASSERT_TRUE(png_test::load_png_file(name, file));
    GrayDoc src(file);
    ASSERT_NE(src.doc, nullptr);
    const std::vector<uint8_t> out = saved_png(src.doc);
    const PngHead h = png_head(out);
    EXPECT_EQ(h.color_type, 4);
    EXPECT_EQ(h.bit_depth, std::string(name).find("16") != std::string::npos ? 16 : 8);
    EXPECT_EQ(h.trns_size, -1);
    GrayDoc back(out);
    EXPECT_EQ(frames_of(back.doc), frames_of(src.doc));
  }
}

// Three readers that are not this library, asked about the gray-with-alpha
// APNG the writer makes of png_apng_ct0_canvas.png: libpng (through
// ImageMagick's PNG coder, which reads with it and reports the IHDR it
// read) that it is colour type 4 at 8 bits, and Pillow that its frames are
// the frames this library decoded from the source. image-rs is asked too,
// by SecondReference.GrayApngsThisLibraryWritesAgreeWithImageRs.
ORACLE_SENTINEL(PngEncodeGrayAlpha, pillow)
ORACLE_SENTINEL(PngEncodeGrayAlpha, imagemagick)

TEST(PngEncodeGrayAlpha, LibpngAndPillowReadTheWrittenFileAsItsFrames) {
  if (!oracle_gate::reachable("pillow") ||
      !oracle_gate::reachable("imagemagick")) {
    GTEST_SKIP() << "the sentinels above have already failed the run";
  }
  std::vector<uint8_t> file;
  ASSERT_TRUE(png_test::load_png_file("png_apng_ct0_canvas.png", file));
  GrayDoc src(file);
  ASSERT_NE(src.doc, nullptr);
  const std::vector<uint8_t> out = saved_png(src.doc);
  ASSERT_EQ(png_head(out).color_type, 4);
  const std::string dir =
      oracle_gate::repo_root() + "/tests/out/png-gray-alpha";
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  const std::string path = dir + "/gray_alpha_apng.png";
  std::ofstream(path, std::ios::binary)
      .write((const char *)out.data(), (std::streamsize)out.size());

  auto ask = [&](const char * reference, std::vector<std::string> argv,
                 const std::string & answer) {
    oracle_gate::Call call;
    call.reference = reference;
    call.scratch = {dir};
    call.argv = std::move(argv);
    call.inputs = {path};
    call.stdout_path = answer;
    EXPECT_EQ(oracle_gate::run(call), 0) << reference;
    std::ifstream f(answer);
    return std::string((std::istreambuf_iterator<char>(f)),
        std::istreambuf_iterator<char>());
  };
  const std::string im = ask("imagemagick",
      {"magick", "identify", "-verbose", path}, dir + "/identify.out");
  EXPECT_NE(im.find("png:IHDR.color_type: 4 (GrayAlpha)"), std::string::npos)
      << im.substr(0, 400);
  EXPECT_NE(im.find("png:IHDR.bit_depth: 8"), std::string::npos);
  EXPECT_EQ(im.find("rror"), std::string::npos) << "libpng objected";

  const std::string pil = ask("pillow",
      {"python3", std::string(GIMG_TEST_DATA_PNG) + "/read_apng_frames.py",
          path},
      dir + "/pillow.out");
  const std::vector<std::vector<uint8_t>> mine = frames_of(src.doc);
  std::istringstream lines(pil);
  std::string line;
  size_t k = 0;
  while (std::getline(lines, line)) {
    std::istringstream w(line);
    size_t index = 0, width = 0, height = 0;
    std::string mode, hex;
    w >> index >> mode >> width >> height >> hex;
    ASSERT_LT(k, mine.size()) << "Pillow read more frames than were written";
    EXPECT_EQ(index, k);
    EXPECT_EQ(mode, "LA") << "frame " << k;
    std::vector<uint8_t> v;
    for (size_t i = 0; i + 1u < hex.size(); i += 2u) {
      v.push_back((uint8_t)std::stoul(hex.substr(i, 2), nullptr, 16));
    }
    EXPECT_EQ(v, mine[k]) << "frame " << k;
    k++;
  }
  EXPECT_EQ(k, mine.size()) << pil;
}

// A grayscale APNG whose frames cover the canvas has no transparency, and is
// written back as it came, colour type 0 with no tRNS.
TEST(PngEncode, AnOpaqueGrayscaleApngIsWrittenBackAsGray) {
  std::vector<uint8_t> file;
  ASSERT_TRUE(png_test::load_png_file("png_apng_2frame_gray16.png", file));
  GrayDoc src(file);
  ASSERT_NE(src.doc, nullptr);
  const std::vector<uint8_t> out = saved_png(src.doc);
  const PngHead h = png_head(out);
  EXPECT_EQ(h.color_type, 0);
  EXPECT_EQ(h.bit_depth, 16);
  EXPECT_EQ(h.trns_size, -1);
  GrayDoc back(out);
  EXPECT_EQ(frames_of(back.doc), frames_of(src.doc));
}

// One IHDR and one tRNS govern every frame, so the colour type comes from all
// of them. Here frame 0 is opaque and frames 1 and 2 are transparent where the
// canvas was cleared, with no opaque black anywhere: one tRNS key (black)
// holds it all, so colour type 0 with a two-byte tRNS. Until 2026-11-30
// frame 0 alone decided - colour type 0 and no tRNS - and the later frames'
// transparency was written as opaque black without a word.
TEST(PngEncode, EveryFrameOfAnApngDecidesItsColourTypeAndItsTrns) {
  std::vector<uint8_t> file;
  ASSERT_TRUE(png_test::load_png_file("png_apng_ct0_canvas.png", file));
  GrayDoc src(file);
  ASSERT_NE(src.doc, nullptr);
  const size_t n = gimg_doc_item_count(src.doc);
  ASSERT_EQ(n, 3u);
  // Each frame as a raster of its own, its one opaque black made 1. What the
  // reload must give back is these rasters (an item's own raster is what a
  // save writes; a decode of the item reads the file).
  std::vector<std::vector<uint8_t>> want;
  for (size_t i = 0; i < n; i++) {
    GIMG_Raster * r = nullptr;
    ASSERT_EQ(gimg_item_decode(gimg_doc_item(src.doc, i), nullptr, &r), GIMG_OK);
    ASSERT_EQ(gimg_raster_format(r)->channel_model, GIMG_CHANNEL_RGBA);
    for (uint32_t y = 0; y < gimg_raster_height(r); y++) {
      uint8_t * p = (uint8_t *)gimg_raster_pixels(r) +
          (size_t)y * gimg_raster_stride_bytes(r);
      for (uint32_t x = 0; x < gimg_raster_width(r); x++, p += 4) {
        if (p[3] == 255u && p[0] == 0u) {
          p[0] = p[1] = p[2] = 1u;
        }
      }
    }
    std::vector<uint8_t> v;
    for (uint32_t y = 0; y < gimg_raster_height(r); y++) {
      const uint8_t * p = (const uint8_t *)gimg_raster_pixels_const(r) +
          (size_t)y * gimg_raster_stride_bytes(r);
      v.insert(v.end(), p, p + 4u * gimg_raster_width(r));
    }
    want.push_back(v);
    ASSERT_EQ(gimg_item_set_raster(gimg_doc_item(src.doc, i), r), GIMG_OK);
  }
  const std::vector<uint8_t> out = saved_png(src.doc);
  const PngHead h = png_head(out);
  EXPECT_EQ(h.color_type, 0);
  EXPECT_EQ(h.trns_size, 2);
  GrayDoc back(out);
  EXPECT_EQ(frames_of(back.doc), want)
      << "the later frames' transparency came back";
}

// A frame that arrived as gray with alpha and has gained colour is written as
// truecolour with alpha: colour type 4 holds one sample, and keeping it wrote
// the red channel as the gray. Before 2026-11-30 the writer kept colour
// type 4 whatever the pixels held.
TEST(PngEncode, AGrayAlphaFrameThatGainedColourIsWrittenInColour) {
  std::vector<uint8_t> file;
  ASSERT_TRUE(png_test::load_png_file("png_apng_ct4.png", file));
  GrayDoc src(file);
  ASSERT_NE(src.doc, nullptr);
  GIMG_Raster * r = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(src.doc, 0), nullptr, &r), GIMG_OK);
  uint8_t * p = (uint8_t *)gimg_raster_pixels(r);
  p[0] = 200u;
  p[1] = 10u;
  p[2] = 90u;
  p[3] = 255u;
  std::vector<std::vector<uint8_t>> want = frames_of(src.doc);
  ASSERT_FALSE(want.empty());
  for (uint32_t y = 0; y < gimg_raster_height(r); y++) {
    std::memcpy(want[0].data() + (size_t)y * 4u * gimg_raster_width(r),
        (const uint8_t *)gimg_raster_pixels_const(r) +
            (size_t)y * gimg_raster_stride_bytes(r),
        4u * gimg_raster_width(r));
  }
  ASSERT_EQ(gimg_item_set_raster(gimg_doc_item(src.doc, 0), r), GIMG_OK);
  const std::vector<uint8_t> out = saved_png(src.doc);
  EXPECT_EQ(png_head(out).color_type, 6);
  GrayDoc back(out);
  EXPECT_EQ(frames_of(back.doc), want) << "the colour came back";
}

// PNG Third Edition 11.3.2.7 and 11.3.2.8 name the HDR chunks mDCV and cLLI.
// Their fourth letters are upper case, which makes them unsafe to copy (5.4,
// Table 6) to an editor that does not know them; the drafts' mDCv and cLLi,
// which this library used to know instead, are other chunk types, and safe to
// copy.  So a conforming file's two were dropped by a re-encode in silence.
// sPLT, unsafe to copy too, was missing from the same list.  And
// KEEP_RAW_ONLY copied unknown unsafe chunks, which 14.2 forbids.
TEST(PngEncode, EveryPolicyCopiesTheChunksItKnowsAndOnlySafeUnknownOnes) {
  std::vector<uint8_t> png;
  ASSERT_TRUE(png_test::load_png_file("png_mdcv_clli.png", png))
      << "Run tests/data/png/generate.py";
  struct Extra {
    const char * type;
    std::vector<uint8_t> payload;
    bool copied; ///< By the policies that keep what a file came with.
  };
  const Extra extras[] = {
      // The draft spellings: unknown, safe to copy, so kept under their own
      // names, at any length, beside the Third Edition's.
      {"mDCv", std::vector<uint8_t>(24, 0x11), true},
      {"cLLi", std::vector<uint8_t>(3, 0x22), true},
      // A one-entry suggested palette: name, depth 8, RGBA and frequency.
      {"sPLT", {'p', 0, 8, 1, 2, 3, 255, 0, 1}, true},
      {"prVt", {1, 2, 3}, true},  // Unknown, safe to copy.
      {"prVT", {4, 5, 6}, false}, // Unknown, unsafe to copy.
  };
  for (const Extra & e : extras) {
    png = with_chunk_after_ihdr(png, e.type, e.payload);
  }
  const std::vector<uint8_t> mdcv = chunk_payload(png, "mDCV");
  const std::vector<uint8_t> clli = chunk_payload(png, "cLLI");
  ASSERT_EQ(mdcv.size(), 24u);
  ASSERT_EQ(clli.size(), 8u);

  const struct {
    GIMG_Meta_Policy policy;
    const char * name;
    bool keeps;
  } policies[] = {{GIMG_META_PRESERVE_ALL, "PRESERVE_ALL", true},
      {GIMG_META_DROP_ALL, "DROP_ALL", false},
      {GIMG_META_STRIP_GPS, "STRIP_GPS", true},
      {GIMG_META_NORMALIZE_EXIF, "NORMALIZE_EXIF", true},
      {GIMG_META_KEEP_RAW_ONLY, "KEEP_RAW_ONLY", true},
      {GIMG_META_KEEP_COMMON_ONLY, "KEEP_COMMON_ONLY", false}};
  static_assert(sizeof(policies) / sizeof(policies[0]) ==
          (size_t)GIMG_META_POLICY_COUNT,
      "a policy was added and this sweep did not notice");

  for (const auto & p : policies) {
    SCOPED_TRACE(p.name);
    std::vector<uint8_t> out;
    ASSERT_TRUE(resave_recolored_to(png, nullptr, p.policy, out));
    EXPECT_EQ(chunk_payload(out, "mDCV"),
        p.keeps ? mdcv : std::vector<uint8_t>());
    EXPECT_EQ(chunk_payload(out, "cLLI"),
        p.keeps ? clli : std::vector<uint8_t>());
    for (const Extra & e : extras) {
      SCOPED_TRACE(e.type);
      const bool expected = p.keeps && e.copied;
      EXPECT_EQ(has_chunk(out, e.type), expected);
      if (expected) {
        EXPECT_EQ(chunk_payload(out, e.type), e.payload);
      }
    }
    if (p.keeps) {
      // 11.3.2.7: a cICP accompanies mDCV; 5.6: all three precede IDAT.
      const std::vector<std::string> ts = chunk_types(out);
      const auto idat = std::find(ts.begin(), ts.end(), std::string("IDAT"));
      for (const char * before : {"cICP", "mDCV", "cLLI", "sPLT"}) {
        EXPECT_LT(std::find(ts.begin(), ts.end(), std::string(before)), idat)
            << before;
      }
    }
  }
}

// 11.3.6.1: num_plays is a PNG four-byte unsigned integer, at most 2^31-1
// (7.1).  The document's count is 32 bits.
TEST(PngEncode, ALoopCountPastAPngIntegerIsWrittenAsTheLargestOne) {
  std::vector<uint8_t> file;
  ASSERT_TRUE(png_test::load_png_file("png_apng_2frame.png", file));
  const struct {
    uint32_t set;
    uint32_t written;
  } cases[] = {{0u, 0u}, {5u, 5u}, {0x7FFFFFFFu, 0x7FFFFFFFu},
      {0x80000000u, 0x7FFFFFFFu}, {0xFFFFFFFFu, 0x7FFFFFFFu}};
  for (const auto & c : cases) {
    SCOPED_TRACE(c.set);
    GIMG_Stream * in = nullptr;
    ASSERT_EQ(
        gimg_stream_create_memory(file.data(), file.size(), &in), GIMG_OK);
    GIMG_Doc * doc = nullptr;
    ASSERT_EQ(gimg_doc_load(in, nullptr, nullptr, &doc), GIMG_OK);
    ASSERT_EQ(gimg_doc_set_loop_count(doc, c.set), GIMG_OK);
    GIMG_Stream * out_s = nullptr;
    ASSERT_EQ(gimg_stream_create_memory_output(&out_s), GIMG_OK);
    GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
    ASSERT_EQ(gimg_doc_save(doc, out_s, "png", nullptr, &report), GIMG_OK);
    const void * p = nullptr;
    size_t n = 0;
    ASSERT_EQ(gimg_stream_output_buffer(out_s, &p, &n), GIMG_OK);
    const std::vector<uint8_t> out(static_cast<const uint8_t *>(p),
        static_cast<const uint8_t *>(p) + n);
    const std::vector<uint8_t> actl = chunk_payload(out, "acTL");
    ASSERT_EQ(actl.size(), 8u);
    EXPECT_EQ(((uint32_t)actl[4] << 24) | ((uint32_t)actl[5] << 16) |
            ((uint32_t)actl[6] << 8) | (uint32_t)actl[7],
        c.written);
    gimg_stream_destroy(out_s);
    gimg_doc_destroy(doc);
    gimg_stream_destroy(in);
  }
}
