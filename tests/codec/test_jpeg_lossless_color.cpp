/**
 * @file
 *
 * A lossless JPEG frame comes back with the same color statement as every
 * other kind of frame: a four-component frame says its samples are ink
 * (GCOL_CMYK_POLARITY_INK, the Adobe convention the format is written in), and
 * an APP2 profile is attached.
 *
 * The lossless path (T.81 Annex H, Huffman or arithmetic) attached neither, so
 * a CMYK raster saved lossless came back with its samples in the file's
 * convention - complemented, when the raster had said 0 is no ink - and with
 * nothing saying which way round they were; a conversion read it as unknown.
 * The fuzz corpus replay found it once its seeds were listed in name order.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <cstdint>
#include <cstring>
#include <fstream>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <iterator>
#include <string>
#include <vector>

namespace {

constexpr uint32_t kW = 5;
constexpr uint32_t kH = 3;

uint8_t sample(uint32_t x, uint32_t y, uint32_t c) {
  return (uint8_t)((x * 53u + y * 31u + c * 71u + 9u) & 0xffu);
}

std::vector<uint8_t> profile() {
  std::ifstream f(std::string(GIMG_TEST_DATA_ROOT) + "/icc/cmyk_mft2.icc", std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

struct Back {
  GIMG_Result save = GIMG_ERR_INTERNAL;
  GIMG_Result decode = GIMG_ERR_INTERNAL;
  GIMG_Raster * raster = nullptr;
};

/** Save a CMYK8 picture stating @p polarity (and @p icc, when not empty) as
 * JPEG under @p opts, and decode it back. */
Back round_trip(GCOL_CMYK_Polarity polarity, const std::vector<uint8_t> & icc,
    const GIMG_Save_Options & opts) {
  Back b;
  GIMG_Doc * doc = nullptr;
  GIMG_Raster * r = nullptr;
  if (gimg_doc_create(&doc) != GIMG_OK ||
      gimg_raster_create(kW, kH, &GIMG_PIXEL_CMYK8, GIMG_RASTER_OWNED, nullptr, 0, &r) != GIMG_OK) {
    return b;
  }
  uint8_t * px = (uint8_t *)gimg_raster_pixels(r);
  for (uint32_t y = 0; y < kH; y++) {
    for (uint32_t x = 0; x < kW; x++) {
      for (uint32_t c = 0; c < 4; c++) {
        px[(size_t)y * gimg_raster_stride_bytes(r) + x * 4u + c] = sample(x, y, c);
      }
    }
  }
  GCOL_Color_Info ci;
  gcol_color_info_default(&ci);
  ci.cmyk_polarity = polarity;
  ci.icc_bytes = icc.empty() ? nullptr : icc.data();
  ci.icc_size = icc.size();
  EXPECT_EQ(gimg_raster_set_color_info(r, &ci), GIMG_OK);
  EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, 0), r));
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  b.save = gimg_doc_save(doc, out, "jpeg", &opts, &report);
  gimg_doc_destroy(doc);
  if (b.save == GIMG_OK) {
    const void * buf = nullptr;
    size_t n = 0;
    EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &buf, &n));
    GIMG_Stream * in = nullptr;
    GIMG_Doc * back = nullptr;
    if (gimg_stream_create_memory(buf, n, &in) == GIMG_OK &&
        gimg_doc_load(in, nullptr, nullptr, &back) == GIMG_OK) {
      b.decode = gimg_item_decode(gimg_doc_item(back, 0), nullptr, &b.raster);
      gimg_doc_destroy(back);
    }
    gimg_stream_destroy(in);
  }
  gimg_stream_destroy(out);
  return b;
}

/** The decoded raster says ink, holds the picture in that convention, and
 * carries @p icc. */
void expect_ink(const Back & b, bool complemented, const std::vector<uint8_t> & icc) {
  ASSERT_EQ(b.save, GIMG_OK);
  ASSERT_EQ(b.decode, GIMG_OK);
  ASSERT_NE(b.raster, nullptr);
  // By what the format says, not by its address: the lossless path builds
  // its format for the frame's component count and precision.
  const GIMG_Pixel_Format * f = gimg_raster_format(b.raster);
  ASSERT_NE(f, nullptr);
  ASSERT_EQ(f->channel_model, GIMG_CHANNEL_CMYK);
  ASSERT_EQ(f->channel_count, 4u);
  ASSERT_EQ(f->layout, GIMG_LAYOUT_INTERLEAVED);
  ASSERT_EQ(f->bits_per_channel[0], 8u);
  ASSERT_EQ(gimg_raster_bytes_per_pixel(f), 4u);
  const GCOL_Color_Info * ci = gimg_raster_color_info_const(b.raster);
  ASSERT_NE(ci, nullptr);
  EXPECT_EQ(ci->cmyk_polarity, GCOL_CMYK_POLARITY_INK);
  // With no profile on the raster the writer may synthesize one, so only a
  // profile the raster carried is held to its bytes.
  if (!icc.empty()) {
    ASSERT_EQ(ci->icc_size, icc.size());
    EXPECT_EQ(std::memcmp(ci->icc_bytes, icc.data(), icc.size()), 0);
  }
  const uint8_t * px = (const uint8_t *)gimg_raster_pixels_const(b.raster);
  for (uint32_t y = 0; y < kH; y++) {
    for (uint32_t x = 0; x < kW; x++) {
      for (uint32_t c = 0; c < 4; c++) {
        const uint8_t want = complemented ? (uint8_t)(255u - sample(x, y, c)) : sample(x, y, c);
        ASSERT_EQ(px[(size_t)y * gimg_raster_stride_bytes(b.raster) + x * 4u + c], want)
            << "x " << x << " y " << y << " c " << c;
      }
    }
  }
}

}  // namespace

TEST(JpegLosslessColor, ACmykFrameSaysItsSamplesAreInk) {
  const std::vector<uint8_t> icc = profile();
  ASSERT_FALSE(icc.empty()) << "tests/data/icc/cmyk_mft2.icc";
  for (uint8_t arithmetic = 0; arithmetic <= 1; arithmetic++) {
    for (uint8_t predictor = 1; predictor <= 7; predictor++) {
      for (bool with_icc : {false, true}) {
        SCOPED_TRACE("arithmetic " + std::to_string(arithmetic) + " predictor " +
            std::to_string(predictor) + (with_icc ? " with a profile" : ""));
        GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
        opts.jpeg_lossless_predictor = predictor;
        opts.jpeg_arithmetic = arithmetic;
        opts.metadata_policy = GIMG_META_PRESERVE_ALL;
        const std::vector<uint8_t> none;
        const std::vector<uint8_t> & p = with_icc ? icc : none;
        // Stated as ink: written as it stands, read back as it stands.
        Back a = round_trip(GCOL_CMYK_POLARITY_INK, p, opts);
        expect_ink(a, false, p);
        gimg_raster_destroy(a.raster);
        // Stated as 0-is-no-ink: the writer turns it into the file's
        // convention, so the samples come back complemented, and say so.
        Back b = round_trip(GCOL_CMYK_POLARITY_REFLECTION, p, opts);
        expect_ink(b, true, p);
        gimg_raster_destroy(b.raster);
      }
    }
  }
}

/* The control: a DCT frame of the same picture already said so, which is the
 * statement the lossless one now agrees with. */
TEST(JpegLosslessColor, ADctFrameSaidSoAlready) {
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.jpeg_quality = 90;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  Back b = round_trip(GCOL_CMYK_POLARITY_INK, {}, opts);
  ASSERT_EQ(b.decode, GIMG_OK);
  ASSERT_NE(b.raster, nullptr);
  EXPECT_EQ(gimg_raster_color_info_const(b.raster)->cmyk_polarity, GCOL_CMYK_POLARITY_INK);
  gimg_raster_destroy(b.raster);
}

int main(int argc, char ** argv) {
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
