/**
 * @file
 *
 * ICO/CUR load, decode, and structure tests.
 *
 * Encode cases that leave files in GIMG_TEST_OUT_ICO are the input to
 * tests/data/ico/verify_ico_output.py: outside readers must open them and
 * match the sidecars. A self round trip alone is not that evidence.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "ico_internal.h"
#include "../../icc_profile.h"

namespace {

std::string data_path(const char * name) {
  return std::string(GIMG_TEST_DATA_ICO) + "/" + name;
}

/**
 * Pack a raster's visible pixels tightly (no row padding) for a sidecar.
 */
std::vector<uint8_t> packed_rgba(const GIMG_Raster * raster) {
  const uint32_t w = gimg_raster_width(raster);
  const uint32_t h = gimg_raster_height(raster);
  const size_t stride = gimg_raster_stride_bytes(raster);
  const uint8_t * pixels =
      static_cast<const uint8_t *>(gimg_raster_pixels_const(raster));
  std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4u);
  for (uint32_t y = 0; y < h; y++) {
    std::memcpy(out.data() + static_cast<size_t>(y) * w * 4u,
        pixels + static_cast<size_t>(y) * stride, static_cast<size_t>(w) * 4u);
  }
  return out;
}

/**
 * Leave a saved icon in GIMG_TEST_OUT_ICO with per-entry RGBA sidecars for
 * verify_ico_output.py.
 */
void publish_for_verification(const char * name,
    const std::vector<uint8_t> & bytes, GIMG_Doc * source) {
  const std::string dir = GIMG_TEST_OUT_ICO;
  const std::string path = dir + "/" + name;
  std::ofstream out(path, std::ios::binary);
  ASSERT_TRUE(out) << "cannot write " << path;
  out.write(reinterpret_cast<const char *>(bytes.data()),
      static_cast<std::streamsize>(bytes.size()));
  out.close();

  const size_t count = gimg_doc_item_count(source);
  for (size_t i = 0; i < count; i++) {
    GIMG_Raster * raster = gimg_item_raster(gimg_doc_item(source, i));
    ASSERT_NE(raster, nullptr) << "entry " << i << " has no attached raster";
    const uint32_t w = gimg_raster_width(raster);
    const uint32_t h = gimg_raster_height(raster);
    const std::vector<uint8_t> rgba = packed_rgba(raster);
    const std::string side =
        path + ".expected." + std::to_string(i) + ".rgba";
    std::ofstream expected(side, std::ios::binary);
    ASSERT_TRUE(expected) << "cannot write " << side;
    expected.write(reinterpret_cast<const char *>(rgba.data()),
        static_cast<std::streamsize>(rgba.size()));
    expected.close();
    const std::string size_path =
        path + ".expected." + std::to_string(i) + ".size";
    std::ofstream size_out(size_path);
    ASSERT_TRUE(size_out) << "cannot write " << size_path;
    size_out << w << " " << h << "\n";
  }
}

GIMG_Doc * doc_from_solid(uint32_t w, uint32_t h, uint8_t r, uint8_t g,
    uint8_t b, uint8_t a) {
  GIMG_Doc * doc = nullptr;
  if (gimg_doc_create(&doc) != GIMG_OK ||
      gimg_doc_set_item_count(doc, 1) != GIMG_OK) {
    if (doc) {
      gimg_doc_destroy(doc);
    }
    return nullptr;
  }
  GIMG_Raster * raster = nullptr;
  if (gimg_raster_create(w, h, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0,
          &raster) != GIMG_OK ||
      !raster) {
    gimg_doc_destroy(doc);
    return nullptr;
  }
  uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(raster));
  const size_t stride = gimg_raster_stride_bytes(raster);
  for (uint32_t y = 0; y < h; y++) {
    for (uint32_t x = 0; x < w; x++) {
      uint8_t * p = px + static_cast<size_t>(y) * stride + x * 4u;
      p[0] = r;
      p[1] = g;
      p[2] = b;
      p[3] = a;
    }
  }
  EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, 0), raster));
  return doc;
}

bool load_file(const char * name, std::vector<uint8_t> & out) {
  std::ifstream in(data_path(name), std::ios::binary);
  if (!in) {
    return false;
  }
  out.assign(std::istreambuf_iterator<char>(in),
      std::istreambuf_iterator<char>());
  return !out.empty();
}

GIMG_Result load_doc(const char * name, GIMG_Doc ** out,
    GIMG_Diagnostics * diag = nullptr) {
  std::vector<uint8_t> bytes;
  if (!load_file(name, bytes)) {
    return GIMG_ERR_IO;
  }
  GIMG_Stream * s = nullptr;
  GIMG_Result r =
      gimg_stream_create_memory(bytes.data(), bytes.size(), &s);
  if (r != GIMG_OK) {
    return r;
  }
  r = gimg_doc_load(s, nullptr, diag, out);
  gimg_stream_destroy(s);
  return r;
}

} // namespace

TEST(Ico, ProbeIcoAndCur) {
  std::vector<uint8_t> bytes;
  ASSERT_TRUE(load_file("ico_16_dib_32.ico", bytes));
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(bytes.data(), bytes.size(), &s), GIMG_OK);
  GIMG_Probe_Result pr = {};
  ASSERT_EQ(gimg_probe(s, &pr), GIMG_OK);
  EXPECT_STREQ(pr.format_name, "ico");
  gimg_stream_destroy(s);

  ASSERT_TRUE(load_file("cur_hotspot.cur", bytes));
  ASSERT_EQ(gimg_stream_create_memory(bytes.data(), bytes.size(), &s), GIMG_OK);
  pr = {};
  ASSERT_EQ(gimg_probe(s, &pr), GIMG_OK);
  EXPECT_STREQ(pr.format_name, "ico");
  gimg_stream_destroy(s);
}

TEST(Ico, ProbeDeclinesCountZero) {
  std::vector<uint8_t> bytes;
  ASSERT_TRUE(load_file("ico_corrupt_count0.ico", bytes));
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(bytes.data(), bytes.size(), &s), GIMG_OK);
  GIMG_Probe_Result pr = {};
  ASSERT_EQ(gimg_probe(s, &pr), GIMG_OK);
  EXPECT_EQ(pr.confidence, 0u);
  gimg_stream_destroy(s);
}

TEST(Ico, LoadAlternateRoles) {
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(load_doc("ico_multi_dib.ico", &doc), GIMG_OK);
  ASSERT_EQ(gimg_doc_item_count(doc), 2u);
  EXPECT_EQ(gimg_item_role(gimg_doc_item(doc, 0)), GIMG_ITEM_IMAGE);
  EXPECT_EQ(gimg_item_role(gimg_doc_item(doc, 1)), GIMG_ITEM_ALTERNATE);
  EXPECT_EQ(gimg_item_role_subject(gimg_doc_item(doc, 1)), 0u);
  gimg_doc_destroy(doc);
}

TEST(Ico, DecodeDibAndPng) {
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(load_doc("ico_16_dib_32.ico", &doc), GIMG_OK);
  GIMG_Raster * r = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &r), GIMG_OK);
  EXPECT_EQ(gimg_raster_width(r), 16u);
  EXPECT_EQ(gimg_raster_height(r), 16u);
  const uint8_t * px =
      static_cast<const uint8_t *>(gimg_raster_pixels_const(r));
  EXPECT_EQ(px[0], 255);
  EXPECT_EQ(px[1], 0);
  EXPECT_EQ(px[2], 0);
  gimg_raster_destroy(r);
  gimg_doc_destroy(doc);

  ASSERT_EQ(load_doc("ico_png_32.ico", &doc), GIMG_OK);
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &r), GIMG_OK);
  EXPECT_EQ(gimg_raster_width(r), 32u);
  gimg_raster_destroy(r);
  gimg_doc_destroy(doc);
}

TEST(Ico, ZeroAlphaFallsBackToAndMask) {
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(load_doc("ico_zero_alpha_and.ico", &doc), GIMG_OK);
  GIMG_Raster * r = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &r), GIMG_OK);
  // Checkerboard AND: (0,0) opaque (mask bit clear), (1,0) transparent.
  const uint8_t * px =
      static_cast<const uint8_t *>(gimg_raster_pixels_const(r));
  EXPECT_EQ(px[3], 255);
  EXPECT_EQ(px[4 + 3], 0);
  gimg_raster_destroy(r);
  gimg_doc_destroy(doc);
}

TEST(Ico, CurHotspot) {
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(load_doc("cur_hotspot.cur", &doc), GIMG_OK);
  uint16_t x = 0, y = 0;
  ASSERT_EQ(GIMG_OK, gimg_item_hotspot(gimg_doc_item(doc, 0), &x, &y));
  EXPECT_EQ(x, 3u);
  EXPECT_EQ(y, 5u);
  gimg_doc_destroy(doc);
}

TEST(Ico, DirMismatchStillLoads) {
  GIMG_Diagnostics diag = GIMG_DIAGNOSTICS_INIT;
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(load_doc("ico_dir_mismatch.ico", &doc, &diag), GIMG_OK);
  EXPECT_GE(diag.count, 1u);
  GIMG_Raster * r = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &r), GIMG_OK);
  EXPECT_EQ(gimg_raster_width(r), 8u);
  EXPECT_EQ(gimg_raster_height(r), 8u);
  gimg_raster_destroy(r);
  gimg_doc_destroy(doc);
  gimg_diagnostics_destroy(&diag);
}

TEST(Ico, CorruptOverflowRefused) {
  GIMG_Doc * doc = nullptr;
  EXPECT_NE(load_doc("ico_corrupt_overflow.ico", &doc), GIMG_OK);
  EXPECT_EQ(doc, nullptr);
}

TEST(Ico, SaveRoundTrip) {
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(load_doc("ico_16_dib_32.ico", &doc), GIMG_OK);
  GIMG_Raster * r = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &r), GIMG_OK);
  ASSERT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, 0), r));
  // raster ownership transferred? set_raster takes ownership — decode gave us
  // ownership, so this is correct.
  r = nullptr;

  GIMG_Stream * out = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.ico_payload = GIMG_ICO_PAYLOAD_DIB;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  ASSERT_EQ(gimg_doc_save(doc, out, "ico", &opts, &report), GIMG_OK);
  EXPECT_GT(report.bytes_written, 0u);

  const void * data = nullptr;
  size_t size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &data, &size));
  GIMG_Stream * back = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(data, size, &back), GIMG_OK);
  GIMG_Doc * round = nullptr;
  ASSERT_EQ(gimg_doc_load(back, nullptr, nullptr, &round), GIMG_OK);
  GIMG_Raster * r2 = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(round, 0), nullptr, &r2), GIMG_OK);
  EXPECT_EQ(gimg_raster_width(r2), 16u);
  gimg_raster_destroy(r2);
  gimg_doc_destroy(round);
  gimg_stream_destroy(back);
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
}

TEST(Ico, SaveRefusesFrames) {
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_create(&doc), GIMG_OK);
  ASSERT_EQ(gimg_doc_set_item_count(doc, 2), GIMG_OK);
  ASSERT_EQ(GIMG_OK,
      gimg_item_set_role(gimg_doc_item(doc, 0), GIMG_ITEM_FRAME, 0));
  ASSERT_EQ(GIMG_OK,
      gimg_item_set_role(gimg_doc_item(doc, 1), GIMG_ITEM_FRAME, 0));
  GIMG_Stream * out = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  EXPECT_EQ(gimg_doc_save(doc, out, "ico", nullptr, &report),
      GIMG_ERR_UNSUPPORTED);
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
}

/**
 * Publish an opaque DIB icon for outside readers. GdkPixbuf refuses PNG
 * payloads; this file is the one every reader must open.
 */
TEST(Ico, SavePublishOpaqueDib) {
  GIMG_Doc * doc = doc_from_solid(16, 16, 200, 40, 40, 255);
  ASSERT_NE(doc, nullptr);
  GIMG_Stream * out = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.ico_payload = GIMG_ICO_PAYLOAD_DIB;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  ASSERT_EQ(gimg_doc_save(doc, out, "ico", &opts, &report), GIMG_OK);
  const void * data = nullptr;
  size_t size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &data, &size));
  std::vector<uint8_t> bytes(static_cast<const uint8_t *>(data),
      static_cast<const uint8_t *>(data) + size);
  publish_for_verification("save_opaque_dib.ico", bytes, doc);
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
}

/** Publish a PNG-payload icon; Pillow and ImageMagick must accept it. */
TEST(Ico, SavePublishPng) {
  GIMG_Doc * doc = doc_from_solid(32, 32, 40, 120, 200, 255);
  ASSERT_NE(doc, nullptr);
  GIMG_Stream * out = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.ico_payload = GIMG_ICO_PAYLOAD_PNG;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  ASSERT_EQ(gimg_doc_save(doc, out, "ico", &opts, &report), GIMG_OK);
  const void * data = nullptr;
  size_t size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &data, &size));
  std::vector<uint8_t> bytes(static_cast<const uint8_t *>(data),
      static_cast<const uint8_t *>(data) + size);
  publish_for_verification("save_png.ico", bytes, doc);
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
}

/** Two opaque DIB alternates — ImageMagick must see both; Gdk picks one. */
TEST(Ico, SavePublishMultiDib) {
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_create(&doc), GIMG_OK);
  ASSERT_EQ(gimg_doc_set_item_count(doc, 2), GIMG_OK);
  ASSERT_EQ(GIMG_OK,
      gimg_item_set_role(gimg_doc_item(doc, 0), GIMG_ITEM_IMAGE, 0));
  ASSERT_EQ(GIMG_OK,
      gimg_item_set_role(gimg_doc_item(doc, 1), GIMG_ITEM_ALTERNATE, 0));

  GIMG_Raster * r16 = nullptr;
  ASSERT_EQ(gimg_raster_create(16, 16, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED,
                   nullptr, 0, &r16),
      GIMG_OK);
  {
    uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r16));
    size_t stride = gimg_raster_stride_bytes(r16);
    for (uint32_t y = 0; y < 16; y++) {
      for (uint32_t x = 0; x < 16; x++) {
        uint8_t * p = px + y * stride + x * 4u;
        p[0] = 255;
        p[1] = 0;
        p[2] = 0;
        p[3] = 255;
      }
    }
  }
  ASSERT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, 0), r16));

  GIMG_Raster * r32 = nullptr;
  ASSERT_EQ(gimg_raster_create(32, 32, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED,
                   nullptr, 0, &r32),
      GIMG_OK);
  {
    uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r32));
    size_t stride = gimg_raster_stride_bytes(r32);
    for (uint32_t y = 0; y < 32; y++) {
      for (uint32_t x = 0; x < 32; x++) {
        uint8_t * p = px + y * stride + x * 4u;
        p[0] = 0;
        p[1] = 255;
        p[2] = 0;
        p[3] = 255;
      }
    }
  }
  ASSERT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, 1), r32));

  GIMG_Stream * out = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.ico_payload = GIMG_ICO_PAYLOAD_DIB;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  ASSERT_EQ(gimg_doc_save(doc, out, "ico", &opts, &report), GIMG_OK);
  const void * data = nullptr;
  size_t size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &data, &size));
  std::vector<uint8_t> bytes(static_cast<const uint8_t *>(data),
      static_cast<const uint8_t *>(data) + size);
  publish_for_verification("save_multi_dib.ico", bytes, doc);
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
}


void put16(std::vector<uint8_t> & b, uint16_t v) {
  b.push_back((uint8_t)(v & 0xFFu));
  b.push_back((uint8_t)(v >> 8));
}
void put32(std::vector<uint8_t> & b, uint32_t v) {
  put16(b, (uint16_t)(v & 0xFFFFu));
  put16(b, (uint16_t)(v >> 16));
}

/** One 1 x 1 icon whose DIB has a header of @p header_size bytes, the
 * compression @p compression, and @p extra bytes after the pixels. */
std::vector<uint8_t> one_pixel_icon(uint32_t header_size,
    uint32_t compression, const std::vector<uint8_t> & extra,
    uint32_t cs_type, uint32_t profile_offset, uint32_t profile_size) {
  std::vector<uint8_t> dib;
  put32(dib, header_size);
  put32(dib, 1);
  put32(dib, 2); // XOR rows plus AND rows
  put16(dib, 1);
  put16(dib, 32);
  put32(dib, compression);
  put32(dib, 8);
  put32(dib, 0);
  put32(dib, 0);
  put32(dib, 0);
  put32(dib, 0);
  dib.resize(header_size, 0);
  if (header_size >= 124) {
    for (int k = 0; k < 4; k++) {
      dib[56 + k] = (uint8_t)(cs_type >> (8 * k));
      dib[112 + k] = (uint8_t)(profile_offset >> (8 * k));
      dib[116 + k] = (uint8_t)(profile_size >> (8 * k));
    }
  }
  const uint8_t pixel[4] = {10, 20, 30, 255};
  dib.insert(dib.end(), pixel, pixel + 4);
  dib.insert(dib.end(), 4, 0); // AND mask
  dib.insert(dib.end(), extra.begin(), extra.end());

  std::vector<uint8_t> f;
  put16(f, 0);
  put16(f, 1);
  put16(f, 1);
  f.push_back(1);
  f.push_back(1);
  f.push_back(0);
  f.push_back(0);
  put16(f, 1);
  put16(f, 32);
  put32(f, (uint32_t)dib.size());
  put32(f, 22);
  f.insert(f.end(), dib.begin(), dib.end());
  return f;
}

GIMG_Result decode_icon(const std::vector<uint8_t> & f, GIMG_Raster ** out) {
  *out = nullptr;
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory(f.data(), f.size(), &s) != GIMG_OK) {
    return GIMG_ERR_INTERNAL;
  }
  GIMG_Doc * doc = nullptr;
  GIMG_Result r = gimg_doc_load(s, nullptr, nullptr, &doc);
  if (r == GIMG_OK) {
    r = gimg_item_decode(gimg_doc_item(doc, 0), nullptr, out);
  }
  if (doc) {
    gimg_doc_destroy(doc);
  }
  gimg_stream_destroy(s);
  return r;
}

TEST(Ico, AnEntryThatIsAJpegOrPngWrapperIsUnsupported) {
  GIMG_Raster * r = nullptr;
  ASSERT_EQ(decode_icon(one_pixel_icon(40, 0, {}, 0, 0, 0), &r), GIMG_OK)
      << "control";
  gimg_raster_destroy(r);
  for (uint32_t c : {4u, 5u}) {
    SCOPED_TRACE(c);
    EXPECT_EQ(decode_icon(one_pixel_icon(40, c, {'x', 'y'}, 0, 0, 0), &r),
        GIMG_ERR_UNSUPPORTED);
  }
}

TEST(Ico, AV5IconsProfileIsReadFromItsOwnHeaderNotFromByteFourteen) {
  // bV5ProfileData counts from the start of the DIB header, which is byte 0
  // of an icon entry and not byte 14 as it is in a BM file.
  // A real profile: the load leaves out one that is not.
  const std::vector<uint8_t> profile = test_icc_profile();
  // The pixel (4) and mask (4) follow the 124-byte header; the profile is next.
  GIMG_Raster * r = nullptr;
  ASSERT_EQ(decode_icon(one_pixel_icon(124, 0, profile, 0x4D424544u, 132,
                (uint32_t)profile.size()),
                &r),
      GIMG_OK);
  const GCOL_Color_Info * ci = gimg_raster_color_info_const(r);
  ASSERT_NE(ci, nullptr);
  ASSERT_EQ(ci->icc_size, profile.size());
  EXPECT_EQ(memcmp(ci->icc_bytes, profile.data(), profile.size()), 0);
  gimg_raster_destroy(r);
}

TEST(Ico, ACursorWhoseHotspotIsTheTopLeftPixelIsStillWrittenAsACursor) {
  std::vector<uint8_t> f = one_pixel_icon(40, 0, {}, 0, 0, 0);
  f[2] = 2; // type: cursor
  f[10] = f[11] = f[12] = f[13] = 0; // the entry's hotspot is (0, 0)
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(f.data(), f.size(), &s), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(s, nullptr, nullptr, &doc), GIMG_OK);
  GIMG_Stream * out = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.ico_payload = GIMG_ICO_PAYLOAD_DIB;
  GIMG_Save_Report rep = GIMG_SAVE_REPORT_INIT;
  ASSERT_EQ(gimg_doc_save(doc, out, "ico", &opts, &rep), GIMG_OK);
  const void * data = nullptr;
  size_t size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &data, &size));
  ASSERT_GE(size, 6u);
  EXPECT_EQ(static_cast<const uint8_t *>(data)[2], 2) << "type 2 is a cursor";
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
}

TEST(Ico, ASixteenBitRasterIsNarrowedAndWritten) {
  for (int payload : {GIMG_ICO_PAYLOAD_DIB, GIMG_ICO_PAYLOAD_PNG,
           GIMG_ICO_PAYLOAD_AUTO}) {
    SCOPED_TRACE(payload);
    GIMG_Doc * doc = nullptr;
    ASSERT_EQ(gimg_doc_create(&doc), GIMG_OK);
    ASSERT_EQ(gimg_doc_set_item_count(doc, 1), GIMG_OK);
    GIMG_Raster * ras = nullptr;
    ASSERT_EQ(gimg_raster_create(4, 4, &GIMG_PIXEL_RGBA16, GIMG_RASTER_OWNED,
                  nullptr, 0, &ras),
        GIMG_OK);
    uint16_t * px = static_cast<uint16_t *>(gimg_raster_pixels(ras));
    for (size_t k = 0; k < 4u * 4u * 4u; k++) {
      px[k] = (k % 4u == 3u) ? 65535u : 40000u;
    }
    ASSERT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, 0), ras));
    GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
    opts.ico_payload = payload;
    GIMG_Save_Report rep = GIMG_SAVE_REPORT_INIT;
    GIMG_Stream * out = nullptr;
    ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
    EXPECT_EQ(gimg_doc_save(doc, out, "ico", &opts, &rep), GIMG_OK);
    gimg_stream_destroy(out);
    gimg_doc_destroy(doc);
  }
}

TEST(Ico, TheWriterRefusesASizeADirectoryEntryCannotState) {
  for (int payload : {GIMG_ICO_PAYLOAD_DIB, GIMG_ICO_PAYLOAD_PNG}) {
    GIMG_Doc * ok = doc_from_solid(256, 1, 1, 2, 3, 255);
    GIMG_Doc * big = doc_from_solid(257, 1, 1, 2, 3, 255);
    ASSERT_NE(ok, nullptr);
    ASSERT_NE(big, nullptr);
    GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
    GIMG_Save_Report rep = GIMG_SAVE_REPORT_INIT;
    opts.ico_payload = payload;
    GIMG_Stream * out = nullptr;
    ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
    EXPECT_EQ(gimg_doc_save(ok, out, "ico", &opts, &rep), GIMG_OK)
        << "control: 256 is the largest an entry states";
    gimg_stream_destroy(out);
    ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
    EXPECT_EQ(gimg_doc_save(big, out, "ico", &opts, &rep),
        GIMG_ERR_UNSUPPORTED);
    gimg_stream_destroy(out);
    gimg_doc_destroy(ok);
    gimg_doc_destroy(big);
  }
}

// ---------------------------------------------------------------------------
// The icon's load options reach the payload inside it.
// ---------------------------------------------------------------------------

namespace {

using Bytes = std::vector<uint8_t>;

Bytes png_chunk(const char * type, const Bytes & data) {
  Bytes out;
  auto be = [&out](uint32_t v) {
    for (int k = 3; k >= 0; k--) {
      out.push_back((uint8_t)(v >> (8 * k)));
    }
  };
  be((uint32_t)data.size());
  out.insert(out.end(), type, type + 4);
  out.insert(out.end(), data.begin(), data.end());
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 4; i < out.size(); i++) {
    c ^= out[i];
    for (int k = 0; k < 8; k++) {
      c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
  }
  be(c ^ 0xFFFFFFFFu);
  return out;
}

/** A gAMA stating the encoding exponent @p value / 100000. */
Bytes gama(uint32_t value) {
  return png_chunk("gAMA",
      {(uint8_t)(value >> 24), (uint8_t)(value >> 16), (uint8_t)(value >> 8),
          (uint8_t)value});
}

/** A 2x2 PNG with @p before ahead of its IDAT and @p after behind it. */
Bytes png_with(const Bytes & before, const Bytes & after = Bytes()) {
  GIMG_Doc * doc = doc_from_solid(2, 2, 1, 2, 3, 255);
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&s), GIMG_OK);
  GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
  o.metadata_policy = GIMG_META_DROP_ALL;
  EXPECT_EQ(gimg_doc_save(doc, s, "png", &o, nullptr), GIMG_OK);
  const void * p = nullptr;
  size_t n = 0;
  EXPECT_EQ(gimg_stream_output_buffer(s, &p, &n), GIMG_OK);
  Bytes png((const uint8_t *)p, (const uint8_t *)p + n);
  gimg_stream_destroy(s);
  gimg_doc_destroy(doc);
  png.insert(png.end() - 12, after.begin(), after.end()); // Before IEND.
  png.insert(png.begin() + 33, before.begin(), before.end()); // After IHDR.
  return png;
}

/** An icon of one entry of @p side pixels. */
Bytes icon_of(const Bytes & payload, uint8_t side, uint16_t bpp) {
  Bytes b = {0, 0, 1, 0, 1, 0, side, side, 0, 0, 1, 0, (uint8_t)bpp, 0};
  for (uint32_t v : {(uint32_t)payload.size(), 22u}) {
    for (int k = 0; k < 4; k++) {
      b.push_back((uint8_t)(v >> (8 * k)));
    }
  }
  b.insert(b.end(), payload.begin(), payload.end());
  return b;
}

struct Decoded {
  GIMG_Result load = GIMG_ERR_INTERNAL;
  GIMG_Result decode = GIMG_ERR_INTERNAL;
  double gamma = 0.0;
  size_t icc = 0;
};

Decoded decode_with(const Bytes & file, const GIMG_Load_Options * load) {
  Decoded out;
  GIMG_Stream * s = nullptr;
  GIMG_Doc * doc = nullptr;
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  out.load = gimg_doc_load(s, load, nullptr, &doc);
  if (out.load == GIMG_OK) {
    out.decode = gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &r);
    if (r) {
      out.gamma = gimg_raster_color_info_const(r)->gamma_value;
      out.icc = gimg_raster_color_info_const(r)->icc_size;
    }
  }
  gimg_raster_destroy(r);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
  return out;
}

struct LinkedProfile {
  std::vector<uint8_t> profile = test_icc_profile();
  int calls = 0;
};

GIMG_Result linked_resolver(void * user, const char *, const void ** out,
    size_t * out_size) {
  LinkedProfile * st = static_cast<LinkedProfile *>(user);
  st->calls++;
  *out = st->profile.data();
  *out_size = st->profile.size();
  return GIMG_OK;
}

} // namespace

TEST(IcoNested, ThePngLoadOptionsReachAPngEntry) {
  Bytes twice = gama(100000);
  const Bytes second = gama(50000);
  twice.insert(twice.end(), second.begin(), second.end());
  const Bytes doubled = icon_of(png_with(twice), 2, 32);
  const Bytes late = icon_of(png_with(Bytes(), gama(50000)), 2, 32);
  const Bytes clean = icon_of(png_with(gama(100000)), 2, 32);

  GIMG_Load_Options o = GIMG_LOAD_OPTIONS_INIT;
  EXPECT_DOUBLE_EQ(decode_with(doubled, &o).gamma, 1.0);
  o.png_duplicate_chunk = GIMG_PNG_DUPLICATE_CHUNK_LAST;
  EXPECT_DOUBLE_EQ(decode_with(doubled, &o).gamma, 2.0);

  o = GIMG_LOAD_OPTIONS_INIT;
  EXPECT_DOUBLE_EQ(decode_with(late, &o).gamma, 0.0);
  o.png_misplaced_chunk = GIMG_PNG_MISPLACED_CHUNK_APPLY;
  EXPECT_DOUBLE_EQ(decode_with(late, &o).gamma, 2.0);

  // A strict load refuses what the payload's load recovers from, as it
  // refuses the icon's own.
  o = GIMG_LOAD_OPTIONS_INIT;
  o.strict = 1;
  EXPECT_EQ(decode_with(doubled, &o).load, GIMG_ERR_CORRUPT);
  EXPECT_EQ(decode_with(late, &o).load, GIMG_ERR_CORRUPT);
  const Decoded fine = decode_with(clean, &o);
  EXPECT_EQ(fine.load, GIMG_OK);
  EXPECT_EQ(fine.decode, GIMG_OK);
  o.strict = 0;
  EXPECT_EQ(decode_with(doubled, &o).load, GIMG_OK);
}

TEST(IcoNested, ABmpWrappersPayloadAlreadyHadTheLoadOptions) {
  Bytes twice = gama(100000);
  const Bytes second = gama(50000);
  twice.insert(twice.end(), second.begin(), second.end());
  const Bytes png = png_with(twice);
  Bytes bmp = {'B', 'M'};
  auto le = [&bmp](uint32_t v, int n) {
    for (int k = 0; k < n; k++) {
      bmp.push_back((uint8_t)(v >> (8 * k)));
    }
  };
  for (uint32_t v : {54u + (uint32_t)png.size(), 0u, 54u, 40u, 2u, 2u}) {
    le(v, 4);
  }
  le(1, 2);
  le(0, 2);
  le(5, 4); // BI_PNG
  le((uint32_t)png.size(), 4);
  for (int k = 0; k < 4; k++) {
    le(0, 4);
  }
  bmp.insert(bmp.end(), png.begin(), png.end());
  GIMG_Load_Options o = GIMG_LOAD_OPTIONS_INIT;
  EXPECT_DOUBLE_EQ(decode_with(bmp, &o).gamma, 1.0);
  o.png_duplicate_chunk = GIMG_PNG_DUPLICATE_CHUNK_LAST;
  EXPECT_DOUBLE_EQ(decode_with(bmp, &o).gamma, 2.0);
  o.strict = 1;
  EXPECT_EQ(decode_with(bmp, &o).load, GIMG_ERR_CORRUPT);
}

TEST(IcoNested, TheResolverIsAskedAtTheLoadForADibsLinkedProfile) {
  // A V5 DIB naming a profile: the BMP fixture without its file header.
  std::ifstream in(std::string(GIMG_TEST_DATA_ICO) +
          "/../bmp/bmp_4x4_v5_linked_profile.bmp",
      std::ios::binary);
  ASSERT_TRUE(in);
  Bytes bmp((std::istreambuf_iterator<char>(in)),
      std::istreambuf_iterator<char>());
  const Bytes icon =
      icon_of(Bytes(bmp.begin() + 14, bmp.end()), 4, bmp[14 + 14]);
  LinkedProfile st;
  GIMG_Load_Options o = GIMG_LOAD_OPTIONS_INIT;
  const Decoded bare = decode_with(icon, &o);
  ASSERT_EQ(bare.load, GIMG_OK);
  ASSERT_EQ(bare.decode, GIMG_OK);
  EXPECT_EQ(bare.icc, 0u);
  o.icc_resolver = linked_resolver;
  o.icc_resolver_user = &st;
  const Decoded with = decode_with(icon, &o);
  ASSERT_EQ(with.decode, GIMG_OK);
  EXPECT_EQ(with.icc, st.profile.size());
  // Once, at the load: the pointers are not kept for the decode.
  EXPECT_EQ(st.calls, 1);
}

// A PNG entry's eXIf orientation: Pillow and Chrome show the stored samples,
// ImageMagick and Firefox turn them, so the option offers both.
TEST(IcoNested, APngEntrysOrientationIsAppliedWhenAsked) {
  // 2 x 1, red then blue, with eXIf Orientation 6 (rotate 90 clockwise) and 3.
  for (const uint8_t orientation : {(uint8_t)3, (uint8_t)6}) {
    SCOPED_TRACE((int)orientation);
    GIMG_Doc * doc = doc_from_solid(2, 1, 200, 0, 0, 255);
    GIMG_Raster * r = gimg_item_raster(gimg_doc_item(doc, 0));
    uint8_t * px = (uint8_t *)gimg_raster_pixels(r);
    px[4] = 0;
    px[6] = 200;
    GIMG_Stream * s = nullptr;
    ASSERT_EQ(gimg_stream_create_memory_output(&s), GIMG_OK);
    GIMG_Save_Options so = GIMG_SAVE_OPTIONS_INIT;
    so.metadata_policy = GIMG_META_DROP_ALL;
    ASSERT_EQ(gimg_doc_save(doc, s, "png", &so, nullptr), GIMG_OK);
    const void * p = nullptr;
    size_t n = 0;
    ASSERT_EQ(gimg_stream_output_buffer(s, &p, &n), GIMG_OK);
    Bytes png((const uint8_t *)p, (const uint8_t *)p + n);
    gimg_stream_destroy(s);
    gimg_doc_destroy(doc);
    const Bytes exif = png_chunk("eXIf",
        {'M', 'M', 0, 42, 0, 0, 0, 8, 0, 1, 1, 0x12, 0, 3, 0, 0, 0, 1, 0,
            orientation, 0, 0, 0, 0, 0, 0});
    png.insert(png.begin() + 33, exif.begin(), exif.end());
    Bytes icon = icon_of(png, 2, 32);
    icon[7] = 1; // 2 x 1

    // "WxH first-pixel-red".
    auto decoded = [](const Bytes & file, uint8_t option) {
      GIMG_Stream * in = nullptr;
      GIMG_Doc * d = nullptr;
      GIMG_Raster * out = nullptr;
      EXPECT_EQ(
          gimg_stream_create_memory(file.data(), file.size(), &in), GIMG_OK);
      GIMG_Load_Options o = GIMG_LOAD_OPTIONS_INIT;
      o.ico_png_orientation = option;
      std::string said = "no load";
      if (gimg_doc_load(in, &o, nullptr, &d) == GIMG_OK &&
          gimg_item_decode(gimg_doc_item(d, 0), nullptr, &out) == GIMG_OK) {
        said = std::to_string(gimg_raster_width(out)) + "x" +
            std::to_string(gimg_raster_height(out)) + " " +
            std::to_string(
                ((const uint8_t *)gimg_raster_pixels_const(out))[0]);
      }
      gimg_raster_destroy(out);
      gimg_doc_destroy(d);
      gimg_stream_destroy(in);
      return said;
    };
    EXPECT_EQ(decoded(icon, GIMG_ICO_PNG_ORIENTATION_IGNORE), "2x1 200");
    EXPECT_EQ(decoded(icon, GIMG_ICO_PNG_ORIENTATION_APPLY),
        orientation == 3 ? "2x1 0" : "1x2 200");
    // The PNG as a file of its own is turned whatever the option says.
    const std::string alone = orientation == 3 ? "2x1 0" : "1x2 200";
    EXPECT_EQ(decoded(png, GIMG_ICO_PNG_ORIENTATION_IGNORE), alone);
    EXPECT_EQ(decoded(png, GIMG_ICO_PNG_ORIENTATION_APPLY), alone);
    EXPECT_EQ(decoded(icon, GIMG_ICO_PNG_ORIENTATION_APPLY + 1), "no load");
  }
}

int main(int argc, char ** argv) {
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
