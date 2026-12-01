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
 * What a decode recovers from is reported, and a strict decode refuses it;
 * what a load goes on without is reported as a warning.
 *
 * Every damaged file is built here beside an undamaged twin (or cut from a
 * fixture), and the twin decodes with no diagnostics at all, which is what
 * says that a warning is the damage's.  For each decode recovery:
 *
 * - with diagnostics, the decode succeeds, its pixels are those of a decode
 *   without diagnostics and are what the recovery says they are, and exactly
 *   the expected GIMG_DIAG_WARNING is appended - codec, item, part, offset in
 *   the file and chunk, tag or marker;
 * - with GIMG_Decode_Options.strict, it is refused with GIMG_ERR_CORRUPT and
 *   no raster, with one GIMG_DIAG_ERROR at the same place, and refused
 *   without diagnostics too;
 * - without diagnostics, it succeeds with the same pixels.
 *
 * Sections, one namespace each: the options and the list themselves and JPEG
 * (jpeg_diag), TIFF (tiff_diag), PNG and GIF (pnggif_diag), WebP, BMP and ICO
 * (wbi_diag).
 */

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <map>
#include <string>
#include <vector>
#include <ghoti.io/color/color.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>

#ifndef GIMG_TEST_DATA_ROOT
#error "GIMG_TEST_DATA_ROOT must be defined"
#endif

namespace jpeg_diag {

using Bytes = std::vector<uint8_t>;

// T.81 Annex K: Table K.3 (DC luminance) and Table K.5 (AC luminance).  With
// these, the code for DC category 0 is "00" and the AC end of block is
// "1010", so a block whose DC difference is zero and whose AC are all zero
// is the six bits 001010 - which is all the entropy data below is made of.
const uint8_t kDcBits[16] = {0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
const uint8_t kDcVals[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
const uint8_t kAcBits[16] = {0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 125};
const uint8_t kAcVals[162] = {0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12,
    0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32,
    0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0,
    0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a,
    0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39,
    0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55,
    0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
    0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85,
    0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98,
    0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2,
    0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5,
    0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8,
    0xd9, 0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea,
    0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa};

void put16(Bytes & b, unsigned v) {
  b.push_back((uint8_t)(v >> 8));
  b.push_back((uint8_t)(v & 0xFFu));
}

void segment(Bytes & b, uint8_t marker, const Bytes & payload) {
  b.push_back(0xFF);
  b.push_back(marker);
  put16(b, (unsigned)payload.size() + 2u);
  b.insert(b.end(), payload.begin(), payload.end());
}

Bytes dht(uint8_t tc_th, const uint8_t * bits, const uint8_t * vals, size_t n) {
  Bytes p;
  p.push_back(tc_th);
  p.insert(p.end(), bits, bits + 16);
  p.insert(p.end(), vals, vals + n);
  return p;
}

/** How to build a sequential JPEG by hand. */
struct Spec {
  unsigned width = 16, height = 8;
  unsigned components = 1;      ///< 1, or 3 with one scan of component 1.
  uint8_t sampling = 0x11;      ///< Of component 1.
  bool ac_table = true;         ///< Write the DHT for AC table 0.
  unsigned restart_interval = 0;
  Bytes data;                   ///< The scan's entropy-coded data.
};

/** The file, and where its scan's data starts. */
struct Built {
  Bytes file;
  size_t data_at = 0;
};

Built build(const Spec & s) {
  Built out;
  Bytes & b = out.file;
  b.push_back(0xFF);
  b.push_back(0xD8);
  {
    Bytes q;
    q.push_back(0x00);
    for (int i = 0; i < 64; i++) {
      q.push_back(1);
    }
    segment(b, 0xDB, q);
  }
  {
    Bytes f;
    f.push_back(8);
    put16(f, s.height);
    put16(f, s.width);
    f.push_back((uint8_t)s.components);
    for (unsigned c = 0; c < s.components; c++) {
      f.push_back((uint8_t)(c + 1));
      f.push_back(c == 0 ? s.sampling : 0x11);
      f.push_back(0);
    }
    segment(b, 0xC0, f);
  }
  segment(b, 0xC4, dht(0x00, kDcBits, kDcVals, sizeof(kDcVals)));
  if (s.ac_table) {
    segment(b, 0xC4, dht(0x10, kAcBits, kAcVals, sizeof(kAcVals)));
  }
  if (s.restart_interval) {
    Bytes d;
    put16(d, s.restart_interval);
    segment(b, 0xDD, d);
  }
  segment(b, 0xDA, Bytes{0x01, 0x01, 0x00, 0x00, 0x3F, 0x00});
  out.data_at = b.size();
  b.insert(b.end(), s.data.begin(), s.data.end());
  b.push_back(0xFF);
  b.push_back(0xD9);
  return out;
}

/** A recovery as the tests expect to find it. */
struct Want {
  uint32_t item;
  uint32_t part;
  size_t offset;
  uint32_t id;
};

struct Decoded {
  GIMG_Result load = GIMG_ERR_INTERNAL;
  GIMG_Result decode = GIMG_ERR_INTERNAL;
  bool raster = false;
  uint32_t w = 0, h = 0;
  Bytes pixels;
  std::vector<GIMG_Diagnostic> load_diags;
  std::vector<GIMG_Diagnostic> diags;
};

/** Load @p file and decode @p item with @p strict and @p zero_fill, with a
 * diagnostics list when @p with_diags. */
Decoded decode(const Bytes & file, bool with_diags, bool strict = false,
    bool zero_fill = false, size_t item = 0) {
  Decoded d;
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory(file.data(), file.size(), &s) != GIMG_OK) {
    return d;
  }
  GIMG_Diagnostics ld = GIMG_DIAGNOSTICS_INIT;
  GIMG_Doc * doc = nullptr;
  d.load = gimg_doc_load(s, nullptr, &ld, &doc);
  gimg_stream_destroy(s);
  for (size_t i = 0; i < ld.count; i++) {
    d.load_diags.push_back(ld.items[i]);
  }
  gimg_diagnostics_destroy(&ld);
  if (d.load != GIMG_OK) {
    return d;
  }
  GIMG_Diagnostics dd = GIMG_DIAGNOSTICS_INIT;
  GIMG_Decode_Options o;
  gimg_decode_options_default(&o);
  o.strict = strict ? 1 : 0;
  o.jpeg_zero_fill_truncated_scans = zero_fill ? 1 : 0;
  o.diagnostics = with_diags ? &dd : nullptr;
  GIMG_Raster * r = nullptr;
  GIMG_Item * it = gimg_doc_item(doc, item);
  d.decode = it ? gimg_item_decode(it, &o, &r) : GIMG_ERR_INTERNAL;
  d.raster = r != nullptr;
  if (r) {
    d.w = gimg_raster_width(r);
    d.h = gimg_raster_height(r);
    // The rows only, without the padding a stride may add to each.
    const GIMG_Pixel_Format * fmt = gimg_raster_format(r);
    const size_t row = (size_t)d.w * fmt->channel_count *
        (gimg_pixel_format_channel_bits(fmt, 0) / 8u);
    const uint8_t * px = (const uint8_t *)gimg_raster_pixels(r);
    const size_t stride = gimg_raster_stride_bytes(r);
    for (uint32_t y = 0; y < d.h; y++) {
      d.pixels.insert(d.pixels.end(), px + y * stride, px + y * stride + row);
    }
    gimg_raster_destroy(r);
  }
  for (size_t i = 0; i < dd.count; i++) {
    d.diags.push_back(dd.items[i]);
  }
  gimg_diagnostics_destroy(&dd);
  gimg_doc_destroy(doc);
  return d;
}

void expect_one(const std::vector<GIMG_Diagnostic> & got,
    GIMG_Diag_Severity sev, const Want & w) {
  ASSERT_EQ(got.size(), 1u);
  const GIMG_Diagnostic & e = got[0];
  EXPECT_STREQ(e.codec_name, "jpeg");
  EXPECT_EQ(e.severity, sev);
  EXPECT_EQ(e.item_index, w.item);
  EXPECT_EQ(e.part_index, w.part);
  EXPECT_EQ(e.offset, w.offset);
  EXPECT_EQ(e.chunk_or_tag_id, w.id);
  EXPECT_NE(e.recommended_action, nullptr);
}

/** The three ways round every recovery is held to: reported by default with
 * the pixels it always had, refused under strict (with and without a list),
 * and unchanged when nothing is asked for.  @p expect_pixel is the value of
 * every byte of the recovered raster's colour channels, or -1 to skip. */
void expect_recovery(const Bytes & damaged, const Want & w, int expect_pixel,
    bool zero_fill = false) {
  const Decoded quiet = decode(damaged, false, false, zero_fill);
  ASSERT_EQ(quiet.load, GIMG_OK);
  ASSERT_EQ(quiet.decode, GIMG_OK);
  const Decoded told = decode(damaged, true, false, zero_fill);
  ASSERT_EQ(told.decode, GIMG_OK);
  EXPECT_EQ(told.pixels, quiet.pixels)
      << "asking for diagnostics must not change a pixel";
  expect_one(told.diags, GIMG_DIAG_WARNING, w);
  EXPECT_TRUE(told.load_diags.empty());
  if (expect_pixel >= 0) {
    ASSERT_FALSE(told.pixels.empty());
    for (size_t i = 0; i < told.pixels.size(); i++) {
      // Gray8 is one byte a pixel; RGBA8 carries an opaque alpha every fourth.
      if (told.pixels.size() == (size_t)told.w * told.h * 4u && i % 4u == 3u) {
        EXPECT_EQ(told.pixels[i], 255u) << i;
        continue;
      }
      EXPECT_EQ(told.pixels[i], (uint8_t)expect_pixel) << "byte " << i;
    }
  }
  const Decoded refused = decode(damaged, true, true, zero_fill);
  EXPECT_EQ(refused.decode, GIMG_ERR_CORRUPT);
  EXPECT_FALSE(refused.raster);
  expect_one(refused.diags, GIMG_DIAG_ERROR, w);
  const Decoded refused_quiet = decode(damaged, false, true, zero_fill);
  EXPECT_EQ(refused_quiet.decode, GIMG_ERR_CORRUPT);
  EXPECT_FALSE(refused_quiet.raster);
}

/** An undamaged file: nothing reported, strict changes nothing. */
void expect_clean(const Bytes & file, int expect_pixel) {
  const Decoded told = decode(file, true);
  ASSERT_EQ(told.load, GIMG_OK);
  ASSERT_EQ(told.decode, GIMG_OK);
  EXPECT_TRUE(told.diags.empty());
  EXPECT_TRUE(told.load_diags.empty());
  const Decoded strict = decode(file, true, true);
  EXPECT_EQ(strict.decode, GIMG_OK);
  EXPECT_EQ(strict.pixels, told.pixels);
  if (expect_pixel >= 0) {
    for (size_t i = 0; i < told.pixels.size(); i++) {
      if (told.pixels.size() == (size_t)told.w * told.h * 4u && i % 4u == 3u) {
        continue;
      }
      EXPECT_EQ(told.pixels[i], (uint8_t)expect_pixel) << "byte " << i;
    }
  }
}


TEST(DecodeDiagCore, OptionValuesOutOfRangeAreRefused) {
  jpeg_diag::Spec s;
  s.data = {0x28, 0xAF}; // two zero blocks
  const jpeg_diag::Built b = jpeg_diag::build(s);
  GIMG_Stream * st = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(b.file.data(), b.file.size(), &st),
      GIMG_OK);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(st, nullptr, nullptr, &doc), GIMG_OK);
  gimg_stream_destroy(st);
  for (int field = 0; field < 2; field++) {
    GIMG_Decode_Options o;
    gimg_decode_options_default(&o);
    if (field == 0) {
      o.strict = 2;
    }
    else {
      o.jpeg_zero_fill_truncated_scans = 2;
    }
    GIMG_Raster * r = reinterpret_cast<GIMG_Raster *>(&o);
    EXPECT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), &o, &r), GIMG_ERR_INVALID)
        << field;
    EXPECT_EQ(r, nullptr);
  }
  gimg_doc_destroy(doc);
}

TEST(DecodeDiagCore, AnAppendedDiagnosticNamesNoItemOrPart) {
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  ASSERT_EQ(gimg_diagnostics_append(&d, "x", 7, 9, GIMG_DIAG_WARNING, "y"),
      GIMG_OK);
  ASSERT_EQ(d.count, 1u);
  EXPECT_EQ(d.items[0].item_index, GIMG_DIAG_NO_INDEX);
  EXPECT_EQ(d.items[0].part_index, GIMG_DIAG_NO_INDEX);
  for (uint8_t v : d.items[0]._reserved) {
    EXPECT_EQ(v, 0u);
  }
  gimg_diagnostics_destroy(&d);
}

TEST(DecodeDiagCore, ADecodeAppendsAfterWhatTheListHolds) {
  jpeg_diag::Spec s;
  s.data = {0x28}; // the second block's AC are cut
  const jpeg_diag::Built b = jpeg_diag::build(s);
  GIMG_Stream * st = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(b.file.data(), b.file.size(), &st),
      GIMG_OK);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(st, nullptr, nullptr, &doc), GIMG_OK);
  gimg_stream_destroy(st);
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  ASSERT_EQ(gimg_diagnostics_append(&d, "mine", 1, 2, GIMG_DIAG_ERROR, "kept"),
      GIMG_OK);
  GIMG_Decode_Options o;
  gimg_decode_options_default(&o);
  o.diagnostics = &d;
  GIMG_Raster * r = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), &o, &r), GIMG_OK);
  gimg_raster_destroy(r);
  ASSERT_EQ(d.count, 2u);
  EXPECT_STREQ(d.items[0].codec_name, "mine");
  EXPECT_STREQ(d.items[0].recommended_action, "kept");
  EXPECT_STREQ(d.items[1].codec_name, "jpeg");
  gimg_diagnostics_destroy(&d);
  gimg_doc_destroy(doc);
}


void * refuse_alloc(void *, size_t) { return nullptr; }
void * refuse_calloc(void *, size_t, size_t) { return nullptr; }
void * refuse_realloc(void *, void *, size_t) { return nullptr; }
void free_nothing(void *, void *) {}


TEST(DecodeDiagCore, AListThatCannotGrowFailsTheDecode) {
  jpeg_diag::Spec s;
  s.data = {0x28};
  const jpeg_diag::Built b = jpeg_diag::build(s);
  GIMG_Stream * st = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(b.file.data(), b.file.size(), &st),
      GIMG_OK);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(st, nullptr, nullptr, &doc), GIMG_OK);
  gimg_stream_destroy(st);
  GIMG_Allocator refusing;
  memset(&refusing, 0, sizeof(refusing));
  refusing.malloc_fn = jpeg_diag::refuse_alloc;
  refusing.calloc_fn = jpeg_diag::refuse_calloc;
  refusing.realloc_fn = jpeg_diag::refuse_realloc;
  refusing.free_fn = jpeg_diag::free_nothing;
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  d.allocator = &refusing;
  GIMG_Decode_Options o;
  gimg_decode_options_default(&o);
  o.diagnostics = &d;
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), &o, &r), GIMG_ERR_OOM);
  EXPECT_EQ(r, nullptr);
  EXPECT_EQ(d.count, 0u);
  gimg_diagnostics_destroy(&d);
  gimg_doc_destroy(doc);
}

// The scan's data ends inside its last block: the AC of block 1 are gone.
//   intact   00101000 10101111   28 AF  (block 0, then block 1's DC "00" in
//                                         the first byte and its EOB after)
//   damaged  00101000            28
TEST(DecodeDiagJpeg, AScanThatEndsInsideItsLastBlock) {
  jpeg_diag::Spec s;
  s.data = {0x28, 0xAF};
  jpeg_diag::expect_clean(jpeg_diag::build(s).file, 128);
  s.data = {0x28};
  const jpeg_diag::Built b = jpeg_diag::build(s);
  // Where the data ran out: the EOI that ends it.
  jpeg_diag::expect_recovery(
      b.file, {0u, 0u, b.file.size() - 2u, 0xDAu}, 128);
}

// Restart interval 4 over eight blocks: four blocks are 24 bits, so each
// interval fills three bytes exactly and the marker follows on a boundary.
//   001010 001010 001010 001010 = 28 A2 8A
TEST(DecodeDiagJpeg, ARestartMarkerMissingWhereAnIntervalEnds) {
  jpeg_diag::Spec s;
  s.width = 64;
  s.restart_interval = 4;
  s.data = {0x28, 0xA2, 0x8A, 0xFF, 0xD0, 0x28, 0xA2, 0x8A};
  jpeg_diag::expect_clean(jpeg_diag::build(s).file, 128);
  s.data = {0x28, 0xA2, 0x8A, 0x28, 0xA2, 0x8A};
  const jpeg_diag::Built b = jpeg_diag::build(s);
  jpeg_diag::expect_recovery(b.file, {0u, 0u, b.data_at + 3u, 0xD0u}, 128);
}

TEST(DecodeDiagJpeg, ARestartMarkerOutOfTurn) {
  jpeg_diag::Spec s;
  s.width = 64;
  s.restart_interval = 4;
  s.data = {0x28, 0xA2, 0x8A, 0xFF, 0xD3, 0x28, 0xA2, 0x8A};
  const jpeg_diag::Built b = jpeg_diag::build(s);
  jpeg_diag::expect_recovery(b.file, {0u, 0u, b.data_at + 3u, 0xD0u}, 128);
}

// One component sampled 2x2 is read in the order of its own blocks (A.2.2),
// which takes the coefficient-buffer decoder; with no DHT for its AC table,
// that decoder uses Annex K's - the very table these blocks were coded with.
TEST(DecodeDiagJpeg, AnAcTableNoDhtDefined) {
  jpeg_diag::Spec s;
  s.sampling = 0x22;
  s.data = {0x28, 0xAF};
  jpeg_diag::expect_clean(jpeg_diag::build(s).file, 128);
  s.ac_table = false;
  const jpeg_diag::Built b = jpeg_diag::build(s);
  jpeg_diag::expect_recovery(b.file, {0u, 0u, b.data_at, 0xC4u}, 128);
}

// Three blocks, cut after the first byte: block 1 runs out before its EOB and
// is not the last, so this is refused - unless zero-filling is asked for.
//   intact   00101000 10100010 10101111   28 A2 AF
TEST(DecodeDiagJpeg, ZeroFillingIsOptInAndReported) {
  jpeg_diag::Spec s;
  s.sampling = 0x22;
  s.width = 24;
  s.data = {0x28, 0xA2, 0xAF};
  jpeg_diag::expect_clean(jpeg_diag::build(s).file, 128);
  s.data = {0x28};
  const jpeg_diag::Built b = jpeg_diag::build(s);
  const jpeg_diag::Decoded plain = jpeg_diag::decode(b.file, true);
  EXPECT_EQ(plain.decode, GIMG_ERR_CORRUPT)
      << "without the option a scan that runs out early is refused";
  EXPECT_TRUE(plain.diags.empty()) << "and a refusal is not a recovery";
  jpeg_diag::expect_recovery(
      b.file, {0u, 0u, b.file.size() - 2u, 0xDAu}, -1, true);
  const jpeg_diag::Decoded filled = jpeg_diag::decode(b.file, true, false, true);
  ASSERT_EQ(filled.w, 24u);
  ASSERT_EQ(filled.h, 8u);
  ASSERT_NE(std::string(filled.diags[0].recommended_action)
                .find("jpeg_zero_fill_truncated_scans"),
      std::string::npos);
}

// Three components and a single scan that codes only the first.
//   one block 001010 + 11 padding = 2B
// The single-scan decoder keeps samples, so the two components no scan codes
// stay at sample 0: Y 128 with Cb = Cr = 0 is (0, 255, 0) after the clamps of
// the YCbCr conversion - the pixels this file always decoded to.
TEST(DecodeDiagJpeg, AComponentNoScanCodes) {
  jpeg_diag::Spec s;
  s.width = 8;
  s.components = 3;
  s.data = {0x2B};
  const jpeg_diag::Built b = jpeg_diag::build(s);
  jpeg_diag::expect_recovery(
      b.file, {0u, GIMG_DIAG_NO_INDEX, 0u, 0u}, -1);
  const jpeg_diag::Decoded d = jpeg_diag::decode(b.file, true);
  ASSERT_EQ(d.pixels.size(), 8u * 8u * 4u);
  for (size_t i = 0; i < d.pixels.size(); i += 4) {
    EXPECT_EQ(d.pixels[i + 0], 0u) << i;
    EXPECT_EQ(d.pixels[i + 1], 255u) << i;
    EXPECT_EQ(d.pixels[i + 2], 0u) << i;
    EXPECT_EQ(d.pixels[i + 3], 255u) << i;
  }
}

TEST(DecodeDiagJpeg, LoadSkipsBytesThatAreNoMarker) {
  jpeg_diag::Spec s;
  s.data = {0x28, 0xAF};
  Bytes f = jpeg_diag::build(s).file;
  const Bytes intact = f;
  // Before the frame header, which is the third segment: SOI 2 + DQT 69.
  const size_t at = 2u + 69u;
  ASSERT_EQ(f[at], 0xFF);
  ASSERT_EQ(f[at + 1], 0xC0);
  f.insert(f.begin() + (long)at, {0x00, 0x11, 0x22});
  const jpeg_diag::Decoded d = jpeg_diag::decode(f, true);
  ASSERT_EQ(d.load, GIMG_OK);
  ASSERT_EQ(d.load_diags.size(), 1u);
  EXPECT_STREQ(d.load_diags[0].codec_name, "jpeg");
  EXPECT_EQ(d.load_diags[0].severity, GIMG_DIAG_WARNING);
  EXPECT_EQ(d.load_diags[0].offset, at);
  EXPECT_EQ(d.load_diags[0].chunk_or_tag_id, 0xC0u);
  EXPECT_EQ(d.load_diags[0].item_index, GIMG_DIAG_NO_INDEX);
  EXPECT_EQ(d.decode, GIMG_OK);
  EXPECT_TRUE(d.diags.empty());
  EXPECT_EQ(d.pixels, jpeg_diag::decode(intact, false).pixels);
}

TEST(DecodeDiagJpeg, LoadIgnoresARestartMarkerOutsideAScan) {
  jpeg_diag::Spec s;
  s.data = {0x28, 0xAF};
  Bytes f = jpeg_diag::build(s).file;
  const size_t at = 2u + 69u;
  f.insert(f.begin() + (long)at, {0xFF, 0xD0});
  const jpeg_diag::Decoded d = jpeg_diag::decode(f, true);
  ASSERT_EQ(d.load, GIMG_OK);
  ASSERT_EQ(d.load_diags.size(), 1u);
  EXPECT_EQ(d.load_diags[0].severity, GIMG_DIAG_WARNING);
  EXPECT_EQ(d.load_diags[0].offset, at);
  EXPECT_EQ(d.load_diags[0].chunk_or_tag_id, 0xD0u);
  EXPECT_EQ(d.decode, GIMG_OK);
}

TEST(DecodeDiagJpeg, ASegmentLengthBelowTwoAfterAScanIsRefused) {
  jpeg_diag::Spec s;
  s.data = {0x28, 0xAF};
  Bytes f = jpeg_diag::build(s).file;
  f.insert(f.end() - 2, {0xFF, 0xC4, 0x00, 0x01});
  const jpeg_diag::Decoded d = jpeg_diag::decode(f, true);
  EXPECT_EQ(d.load, GIMG_ERR_FORMAT);
  ASSERT_FALSE(d.load_diags.empty());
  EXPECT_EQ(d.load_diags.back().severity, GIMG_DIAG_ERROR);
  EXPECT_STREQ(d.load_diags.back().recommended_action, "invalid segment length");
}


void le16(Bytes & b, unsigned v) {
  b.push_back((uint8_t)(v & 0xFFu));
  b.push_back((uint8_t)(v >> 8));
}

void le32(Bytes & b, uint32_t v) {
  le16(b, v & 0xFFFFu);
  le16(b, v >> 16);
}

/** @p main with an APP1 Exif segment right after SOI whose IFD1 holds
 * @p thumb as a JPEG thumbnail (Compression 6).  The thumbnail starts at
 * offset 68 of the TIFF data, which is file offset 2 + 4 + 6 + 68 = 80. */
Bytes with_thumbnail(const Bytes & main, const Bytes & thumb) {
  Bytes t;
  t.insert(t.end(), {0x49, 0x49, 0x2A, 0x00});
  le32(t, 8);
  le16(t, 0);  // IFD0: no entries
  le32(t, 14); // next IFD
  le16(t, 3);  // IFD1 at 14: three entries
  le16(t, 0x0103);
  le16(t, 3);
  le32(t, 1);
  le32(t, 6);
  le16(t, 0x0201);
  le16(t, 4);
  le32(t, 1);
  le32(t, 68);
  le16(t, 0x0202);
  le16(t, 4);
  le32(t, 1);
  le32(t, (uint32_t)thumb.size());
  le32(t, 0);
  while (t.size() < 68u) {
    t.push_back(0);
  }
  t.insert(t.end(), thumb.begin(), thumb.end());
  Bytes app1 = {'E', 'x', 'i', 'f', 0, 0};
  app1.insert(app1.end(), t.begin(), t.end());
  Bytes out(main.begin(), main.begin() + 2);
  segment(out, 0xE1, app1);
  out.insert(out.end(), main.begin() + 2, main.end());
  return out;
}


TEST(DecodeDiagJpeg, AThumbnailsRecoveryIsReportedAtLoadAndAtEachDecode) {
  jpeg_diag::Spec s;
  s.data = {0x28, 0xAF};
  const Bytes main = jpeg_diag::build(s).file;
  s.data = {0x28};
  const Bytes thumb = jpeg_diag::build(s).file;
  const Bytes f = jpeg_diag::with_thumbnail(main, thumb);
  const size_t at = 80u + thumb.size() - 2u;
  ASSERT_EQ(f[80], 0xFF);
  ASSERT_EQ(f[81], 0xD8);

  const jpeg_diag::Decoded d = jpeg_diag::decode(f, true, false, false, 1);
  ASSERT_EQ(d.load, GIMG_OK);
  // The recovery was made at load, where the thumbnail is decoded...
  ASSERT_EQ(d.load_diags.size(), 1u);
  EXPECT_EQ(d.load_diags[0].severity, GIMG_DIAG_WARNING);
  EXPECT_EQ(d.load_diags[0].item_index, 1u);
  EXPECT_EQ(d.load_diags[0].part_index, 0u);
  EXPECT_EQ(d.load_diags[0].offset, at);
  EXPECT_EQ(d.load_diags[0].chunk_or_tag_id, 0xDAu);
  // ...and every decode of item 1 says so again, and strict refuses it.
  ASSERT_EQ(d.decode, GIMG_OK);
  jpeg_diag::expect_one(d.diags, GIMG_DIAG_WARNING, {1u, 0u, at, 0xDAu});
  const jpeg_diag::Decoded strict = jpeg_diag::decode(f, true, true, false, 1);
  EXPECT_EQ(strict.decode, GIMG_ERR_CORRUPT);
  EXPECT_FALSE(strict.raster);
  jpeg_diag::expect_one(strict.diags, GIMG_DIAG_ERROR, {1u, 0u, at, 0xDAu});
  // The main image is not the thumbnail's.
  const jpeg_diag::Decoded main_strict = jpeg_diag::decode(f, true, true);
  EXPECT_EQ(main_strict.decode, GIMG_OK);
  EXPECT_TRUE(main_strict.diags.empty());
}

TEST(DecodeDiagJpeg, AThumbnailThatCannotBeReadIsDroppedWithAWarning) {
  jpeg_diag::Spec s;
  s.data = {0x28, 0xAF};
  const Bytes main = jpeg_diag::build(s).file;
  Bytes thumb = main;
  thumb.resize(thumb.size() - 2); // no EOI: its load is refused
  const Bytes f = jpeg_diag::with_thumbnail(main, thumb);
  GIMG_Stream * st = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(f.data(), f.size(), &st), GIMG_OK);
  GIMG_Diagnostics ld = GIMG_DIAGNOSTICS_INIT;
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(st, nullptr, &ld, &doc), GIMG_OK);
  gimg_stream_destroy(st);
  EXPECT_EQ(gimg_doc_item_count(doc), 1u);
  ASSERT_GE(ld.count, 2u);
  for (size_t i = 0; i < ld.count; i++) {
    EXPECT_EQ(ld.items[i].severity, GIMG_DIAG_WARNING)
        << "the load succeeded, so nothing it reports is an error: " << i;
  }
  EXPECT_EQ(ld.items[ld.count - 1].offset, 80u);
  gimg_diagnostics_destroy(&ld);
  gimg_doc_destroy(doc);
}


bool read_fixture(const std::string & name, Bytes & out) {
  const std::string path = std::string(GIMG_TEST_DATA_JPEG) + "/" + name;
  FILE * f = fopen(path.c_str(), "rb");
  if (!f) {
    return false;
  }
  out.clear();
  uint8_t buf[4096];
  size_t n;
  while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
    out.insert(out.end(), buf, buf + n);
  }
  fclose(f);
  return !out.empty();
}

/** Where the last scan's entropy-coded data ends: the 0xFF of the marker
 * after it.  0 when the walk finds no scan. */
size_t last_scan_end(const Bytes & f) {
  size_t i = 2, end = 0;
  while (i + 4 <= f.size() && f[i] == 0xFF) {
    const uint8_t m = f[i + 1];
    if (m == 0xD9) {
      break;
    }
    const size_t len = ((size_t)f[i + 2] << 8) | f[i + 3];
    i += 2 + len;
    if (m != 0xDA) {
      continue;
    }
    while (i + 1 < f.size()) {
      if (f[i] == 0xFF && f[i + 1] != 0x00 &&
          !(f[i + 1] >= 0xD0 && f[i + 1] <= 0xD7)) {
        break;
      }
      i += (f[i] == 0xFF) ? 2 : 1;
    }
    end = i;
  }
  return end;
}

std::vector<std::string> fixture_names() {
  std::vector<std::string> out;
  DIR * d = opendir(GIMG_TEST_DATA_JPEG);
  if (!d) {
    return out;
  }
  while (struct dirent * e = readdir(d)) {
    const std::string n = e->d_name;
    if (n.size() > 4 && n.compare(n.size() - 4, 4, ".jpg") == 0) {
      out.push_back(n);
    }
  }
  closedir(d);
  std::sort(out.begin(), out.end());
  return out;
}


// The magnitude bits of a lossless difference were read without a check, so
// a scan cut inside the last sample's bits decoded a wrong value and said
// GIMG_OK.  The last byte of a scan always holds data bits (padding never
// fills a whole byte), so cutting it loses part of the last difference.
TEST(DecodeDiagJpeg, ALosslessScanCutInsideItsLastSampleIsRefused) {
  for (const char * name : {"lossless_gray_psv1.jpg", "lossless_gray16_psv1.jpg"}) {
    SCOPED_TRACE(name);
    Bytes f;
    ASSERT_TRUE(jpeg_diag::read_fixture(name, f));
    ASSERT_EQ(jpeg_diag::decode(f, false).decode, GIMG_OK);
    const size_t end = jpeg_diag::last_scan_end(f);
    ASSERT_GT(end, 0u);
    f.erase(f.begin() + (long)end - 1);
    const jpeg_diag::Decoded d = jpeg_diag::decode(f, true);
    ASSERT_EQ(d.load, GIMG_OK);
    EXPECT_EQ(d.decode, GIMG_ERR_CORRUPT);
    EXPECT_FALSE(d.raster);
  }
}

// The control for every arm above, at the scale of the corpus: a file this
// suite treats as sound reports nothing at load or at decode.  The few that
// are damaged on purpose are named, each with the recovery it makes.
TEST(DecodeDiagJpeg, TheFixturesSayNothingUnlessDamaged) {
  // The fixtures made damaged, and what each must say.  The hierarchical
  // sequence is a fuzzer's: its one frame names 9x5 pixels, one MCU, and its
  // scan carries 132 bytes - a DHT payload among them - of which that MCU
  // needs a few; it is reported as data left after the scan's last block.
  const std::map<std::string, std::string> damaged = {
      {"hier_truncated_sequence.jpg",
          " decode:entropy-coded data is left after the scan's last block; it "
          "was not decoded"},
      // Not a correct file: the reference codec that wrote it does not read
      // it back (tests/data/jpeg/README.md, "Lossless frames with sampling
      // factors above one"), and the MCUs A.2.2 and H.1.1 give it use less
      // data than its encoder wrote.
      {"lossless_arith_subsampled.jpg",
          " decode:entropy-coded data is left after the scan's last decision; "
          "it was not decoded"},
      // Its APP2 payload is a 128-byte header with no tag table, which is
      // not a profile, and the load leaves it out.
      {"jpeg_with_icc.jpg",
          " load:the ICC profile is not one (too short, or no 'acsp' "
          "signature); it was left out of the image's colour description"},
  };
  int decoded = 0;
  size_t seen_damaged = 0;
  for (const std::string & name : jpeg_diag::fixture_names()) {
    Bytes f;
    if (!jpeg_diag::read_fixture(name, f)) {
      continue;
    }
    const jpeg_diag::Decoded d = jpeg_diag::decode(f, true);
    if (d.load != GIMG_OK || d.decode != GIMG_OK) {
      continue;
    }
    decoded++;
    std::string said;
    for (const GIMG_Diagnostic & e : d.load_diags) {
      said += std::string(" load:") +
          (e.recommended_action ? e.recommended_action : "?");
    }
    for (const GIMG_Diagnostic & e : d.diags) {
      said += std::string(" decode:") +
          (e.recommended_action ? e.recommended_action : "?");
    }
    const auto it = damaged.find(name);
    if (it != damaged.end()) {
      seen_damaged++;
    }
    EXPECT_EQ(said, it == damaged.end() ? std::string() : it->second)
        << name;
  }
  EXPECT_EQ(seen_damaged, damaged.size()) << "a damaged fixture went undecoded";
  EXPECT_GT(decoded, 100) << "the sweep must reach the corpus to mean anything";
}

} // namespace jpeg_diag

namespace tiff_diag {

using Bytes = std::vector<uint8_t>;

void p16(Bytes & b, uint16_t v) {
  b.push_back((uint8_t)(v & 0xFFu));
  b.push_back((uint8_t)(v >> 8));
}
void p32(Bytes & b, uint32_t v) {
  p16(b, (uint16_t)(v & 0xFFFFu));
  p16(b, (uint16_t)(v >> 16));
}
void put32(Bytes & b, size_t at, uint32_t v) {
  for (int i = 0; i < 4; i++) {
    b[at + (size_t)i] = (uint8_t)(v >> (8 * i));
  }
}

constexpr uint16_t kByte = 1, kAscii = 2, kShort = 3, kLong = 4,
                   kRational = 5;

/** One directory entry: its values as the file stores them. */
struct Entry {
  uint16_t tag;
  uint16_t type;
  uint32_t count;
  Bytes data;
};

Entry shorts(uint16_t tag, std::vector<uint16_t> v) {
  Entry e{tag, kShort, (uint32_t)v.size(), {}};
  for (uint16_t x : v) {
    p16(e.data, x);
  }
  return e;
}
Entry sh(uint16_t tag, uint16_t v) { return shorts(tag, {v}); }
Entry longs(uint16_t tag, std::vector<uint32_t> v) {
  Entry e{tag, kLong, (uint32_t)v.size(), {}};
  for (uint32_t x : v) {
    p32(e.data, x);
  }
  return e;
}
Entry lg(uint16_t tag, uint32_t v) { return longs(tag, {v}); }
Entry rationals(uint16_t tag, std::vector<uint32_t> nd) {
  Entry e{tag, kRational, (uint32_t)(nd.size() / 2u), {}};
  for (uint32_t x : nd) {
    p32(e.data, x);
  }
  return e;
}

/** One page: its entries (without the block tags), its blocks, and how the
 * block tags are to be written. */
struct Page {
  std::vector<Entry> entries;
  std::vector<Bytes> blocks;
  bool tiled = false;
  /** Blocks written as offset 0, count 0 - the sparse convention. */
  std::vector<bool> sparse;
  /** The next-IFD word, when not the following page. */
  bool next_set = false;
  uint32_t next = 0;
};

Page mk(std::vector<Entry> entries, std::vector<Bytes> blocks) {
  Page p;
  p.entries = std::move(entries);
  p.blocks = std::move(blocks);
  return p;
}

/** A file and where its pieces landed. */
struct Built {
  Bytes file;
  std::vector<uint32_t> ifd_off;
  std::vector<std::vector<uint32_t>> block_off;
  /** Offset of each entry of each page, in the order written (sorted by
   * tag, so a repeated tag has two). */
  std::vector<std::vector<std::pair<uint16_t, uint32_t>>> entry_off;

  uint32_t entry_at(size_t page, uint16_t tag, size_t nth = 0) const {
    for (const auto & e : entry_off[page]) {
      if (e.first == tag && nth-- == 0u) {
        return e.second;
      }
    }
    ADD_FAILURE() << "no entry " << tag;
    return 0;
  }
};

/** Little-endian classic TIFF: each page's blocks, then the values that do
 * not fit in an entry, then its directory. */
Built build(const std::vector<Page> & pages) {
  Built out;
  Bytes & f = out.file;
  f = {'I', 'I', 42, 0, 0, 0, 0, 0};
  std::vector<size_t> next_word;
  for (size_t pi = 0; pi < pages.size(); pi++) {
    const Page & pg = pages[pi];
    std::vector<uint32_t> offs, counts;
    for (size_t b = 0; b < pg.blocks.size(); b++) {
      const bool sp = b < pg.sparse.size() && pg.sparse[b];
      if (sp) {
        offs.push_back(0);
        counts.push_back(0);
        continue;
      }
      offs.push_back((uint32_t)f.size());
      counts.push_back((uint32_t)pg.blocks[b].size());
      f.insert(f.end(), pg.blocks[b].begin(), pg.blocks[b].end());
      if (f.size() & 1u) {
        f.push_back(0);
      }
    }
    out.block_off.push_back(offs);
    std::vector<Entry> all = pg.entries;
    if (!pg.blocks.empty()) {
      all.push_back(longs(pg.tiled ? 324 : 273, offs));
      all.push_back(longs(pg.tiled ? 325 : 279, counts));
    }
    std::stable_sort(all.begin(), all.end(),
        [](const Entry & a, const Entry & b) { return a.tag < b.tag; });
    // Out-of-line values.
    std::vector<uint32_t> value_at(all.size(), 0);
    for (size_t i = 0; i < all.size(); i++) {
      if (all[i].data.size() > 4u) {
        value_at[i] = (uint32_t)f.size();
        f.insert(f.end(), all[i].data.begin(), all[i].data.end());
        if (f.size() & 1u) {
          f.push_back(0);
        }
      }
    }
    const uint32_t ifd = (uint32_t)f.size();
    out.ifd_off.push_back(ifd);
    if (pi == 0) {
      put32(f, 4, ifd);
    }
    else {
      put32(f, next_word.back(), ifd);
    }
    p16(f, (uint16_t)all.size());
    std::vector<std::pair<uint16_t, uint32_t>> eo;
    for (size_t i = 0; i < all.size(); i++) {
      eo.push_back({all[i].tag, (uint32_t)f.size()});
      p16(f, all[i].tag);
      p16(f, all[i].type);
      p32(f, all[i].count);
      if (all[i].data.size() > 4u) {
        p32(f, value_at[i]);
      }
      else {
        Bytes v = all[i].data;
        v.resize(4, 0);
        f.insert(f.end(), v.begin(), v.end());
      }
    }
    out.entry_off.push_back(eo);
    next_word.push_back(f.size());
    p32(f, pg.next_set ? pg.next : 0u);
  }
  // A page whose next word was left 0 but is followed by another was patched
  // above; one with next_set keeps its value.
  for (size_t pi = 0; pi + 1 < pages.size(); pi++) {
    if (pages[pi].next_set) {
      put32(f, next_word[pi], pages[pi].next);
    }
  }
  return out;
}

/** The entries of a plain chunky page. */
std::vector<Entry> basic(uint32_t w, uint32_t h, std::vector<uint16_t> bps,
    uint16_t compression, uint16_t photometric, uint32_t rows_per_strip) {
  std::vector<Entry> e = {lg(256, w), lg(257, h), shorts(258, bps),
      sh(259, compression), sh(262, photometric),
      sh(277, (uint16_t)bps.size())};
  if (rows_per_strip) {
    e.push_back(lg(278, rows_per_strip));
  }
  return e;
}

/** A decode and what it reported. */
struct Decoded {
  GIMG_Result load = GIMG_ERR_INTERNAL;
  GIMG_Result result = GIMG_ERR_INTERNAL;
  bool raster = false;
  Bytes pixels;
  size_t stride = 0;
  size_t bpp = 0;
  uint32_t w = 0, h = 0;
  std::vector<GIMG_Diagnostic> diag;
  std::vector<GIMG_Diagnostic> load_diag;
};

enum Mode { kPlain, kWithDiag, kStrictDiag, kStrict };

Decoded decode(const Bytes & file, size_t item, Mode mode,
    uint8_t chroma = 0) {
  Decoded d;
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory(file.data(), file.size(), &s) != GIMG_OK) {
    return d;
  }
  GIMG_Diagnostics ld = GIMG_DIAGNOSTICS_INIT;
  GIMG_Doc * doc = nullptr;
  d.load = gimg_doc_load(s, nullptr, &ld, &doc);
  for (size_t i = 0; i < ld.count; i++) {
    d.load_diag.push_back(ld.items[i]);
  }
  gimg_diagnostics_destroy(&ld);
  if (d.load == GIMG_OK) {
    GIMG_Diagnostics dd = GIMG_DIAGNOSTICS_INIT;
    GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
    o.jpeg_chroma_upsampling = chroma;
    o.strict = (mode == kStrictDiag || mode == kStrict) ? 1 : 0;
    o.diagnostics = (mode == kWithDiag || mode == kStrictDiag) ? &dd : nullptr;
    GIMG_Raster * r = nullptr;
    d.result = gimg_item_decode(gimg_doc_item(doc, item), &o, &r);
    d.raster = r != nullptr;
    if (r) {
      d.w = gimg_raster_width(r);
      d.h = gimg_raster_height(r);
      d.stride = gimg_raster_stride_bytes(r);
      d.bpp = gimg_raster_bytes_per_pixel(gimg_raster_format(r));
      const uint8_t * p = (const uint8_t *)gimg_raster_pixels(r);
      for (uint32_t y = 0; y < d.h; y++) {
        d.pixels.insert(d.pixels.end(), p + (size_t)y * d.stride,
            p + (size_t)y * d.stride + (size_t)d.w * d.bpp);
      }
      gimg_raster_destroy(r);
    }
    for (size_t i = 0; i < dd.count; i++) {
      d.diag.push_back(dd.items[i]);
    }
    gimg_diagnostics_destroy(&dd);
    gimg_doc_destroy(doc);
  }
  gimg_stream_destroy(s);
  return d;
}

/** Where a recovery is expected to be reported. */
struct Where {
  const char * codec;
  uint32_t item;
  uint32_t part;
  size_t offset;
  uint32_t id;
};

void expect_one(const std::vector<GIMG_Diagnostic> & d, const Where & w,
    GIMG_Diag_Severity sev) {
  ASSERT_EQ(d.size(), 1u);
  EXPECT_STREQ(d[0].codec_name, w.codec);
  EXPECT_EQ(d[0].severity, sev);
  EXPECT_EQ(d[0].item_index, w.item);
  EXPECT_EQ(d[0].part_index, w.part);
  EXPECT_EQ(d[0].offset, w.offset);
  EXPECT_EQ(d[0].chunk_or_tag_id, w.id);
  ASSERT_NE(d[0].recommended_action, nullptr);
  EXPECT_GT(std::strlen(d[0].recommended_action), 10u);
}

/**
 * The whole contract for one decode recovery.  @p expected is the picture
 * the recovery makes, stated by the caller rather than read off the decoder.
 */
void check_recovery(const Bytes & damaged, const Bytes & twin, size_t item,
    const Where & w, const Bytes & expected) {
  SCOPED_TRACE(w.codec);
  const Decoded control = decode(twin, item, kWithDiag);
  ASSERT_EQ(control.load, GIMG_OK);
  ASSERT_EQ(control.result, GIMG_OK);
  EXPECT_TRUE(control.load_diag.empty());
  EXPECT_TRUE(control.diag.empty())
      << "the undamaged twin reports " << control.diag.size()
      << (control.diag.empty() ? "" : control.diag[0].recommended_action);

  const Decoded plain = decode(damaged, item, kPlain);
  ASSERT_EQ(plain.load, GIMG_OK);
  ASSERT_EQ(plain.result, GIMG_OK);
  ASSERT_TRUE(plain.raster);
  EXPECT_EQ(plain.pixels, expected) << "the recovery is not the one stated";

  const Decoded with = decode(damaged, item, kWithDiag);
  ASSERT_EQ(with.result, GIMG_OK);
  EXPECT_EQ(with.pixels, plain.pixels)
      << "supplying diagnostics changed the pixels";
  EXPECT_TRUE(with.load_diag.empty());
  expect_one(with.diag, w, GIMG_DIAG_WARNING);

  const Decoded strict = decode(damaged, item, kStrictDiag);
  EXPECT_EQ(strict.result, GIMG_ERR_CORRUPT);
  EXPECT_FALSE(strict.raster);
  expect_one(strict.diag, w, GIMG_DIAG_ERROR);

  const Decoded quiet = decode(damaged, item, kStrict);
  EXPECT_EQ(quiet.result, GIMG_ERR_CORRUPT);
  EXPECT_FALSE(quiet.raster);

  // The twin is not refused under strict: it is the damage that is.
  const Decoded twin_strict = decode(twin, item, kStrictDiag);
  EXPECT_EQ(twin_strict.result, GIMG_OK);
  EXPECT_TRUE(twin_strict.diag.empty());
}

/** The twin's pixels with rows [from, to) replaced by @p missing pixels. */
Bytes rows_replaced(const Bytes & twin_file, size_t item, uint32_t from,
    uint32_t to, const Bytes & missing) {
  Decoded t = decode(twin_file, item, kPlain);
  EXPECT_EQ(t.result, GIMG_OK);
  const size_t row = (size_t)t.w * t.bpp;
  EXPECT_EQ(missing.size(), t.bpp);
  for (uint32_t y = from; y < to && y < t.h; y++) {
    for (uint32_t x = 0; x < t.w; x++) {
      std::memcpy(&t.pixels[(size_t)y * row + (size_t)x * t.bpp],
          missing.data(), t.bpp);
    }
  }
  return t.pixels;
}

// ---------------------------------------------------------------------------
// Decode recoveries
// ---------------------------------------------------------------------------

TEST(DecodeDiagTiff, UncompressedStripShortOfItsRows) {
  // 4 x 2 gray, one strip of two rows; the damaged one holds one.
  Page whole = mk(basic(4, 2, {8}, 1, 1, 2), {{10, 20, 30, 40, 50, 60, 70, 80}});
  Page cut = mk(basic(4, 2, {8}, 1, 1, 2), {{10, 20, 30, 40}});
  const Built b = build({cut});
  const Bytes expect = rows_replaced(build({whole}).file, 0, 1, 2, {0});
  EXPECT_EQ(expect, (Bytes{10, 20, 30, 40, 0, 0, 0, 0}));
  check_recovery(b.file, build({whole}).file, 0,
      {"tiff", 0, 0, b.block_off[0][0], 273}, expect);
}

TEST(DecodeDiagTiff, PackBitsStripThatExpandsShort) {
  // PackBits: a literal run of four bytes, where the strip needs eight.
  Page whole = mk(basic(4, 2, {8}, 32773, 1, 2),
      {{7, 10, 20, 30, 40, 50, 60, 70, 80}});
  Page cut = mk(basic(4, 2, {8}, 32773, 1, 2), {{3, 10, 20, 30, 40}});
  const Built b = build({cut});
  const Bytes expect = rows_replaced(build({whole}).file, 0, 1, 2, {0});
  check_recovery(b.file, build({whole}).file, 0,
      {"tiff", 0, 0, b.block_off[0][0], 273}, expect);
}

TEST(DecodeDiagTiff, SparseStripIsReportedAsSuch) {
  // Two one-row strips; the second is offset 0, count 0.
  Page whole = mk(basic(4, 2, {8}, 1, 1, 1), {{1, 2, 3, 4}, {5, 6, 7, 8}});
  Page sparse = whole;
  sparse.sparse = {false, true};
  const Built b = build({sparse});
  const Bytes expect = rows_replaced(build({whole}).file, 0, 1, 2, {0});
  EXPECT_EQ(expect, (Bytes{1, 2, 3, 4, 0, 0, 0, 0}));
  check_recovery(b.file, build({whole}).file, 0, {"tiff", 0, 1, 0, 273},
      expect);
  // The message says sparse, not short.
  const Decoded d = decode(b.file, 0, kWithDiag);
  ASSERT_EQ(d.diag.size(), 1u);
  EXPECT_NE(std::string(d.diag[0].recommended_action).find("sparse"),
      std::string::npos);
}

TEST(DecodeDiagTiff, TileShortOfItsRows) {
  // One 16 x 16 tile over a 16 x 16 image; the damaged tile holds 8 rows.
  std::vector<Entry> e = basic(16, 16, {8}, 1, 1, 0);
  e.push_back(lg(322, 16));
  e.push_back(lg(323, 16));
  Bytes full(256), half(128);
  for (size_t i = 0; i < full.size(); i++) {
    full[i] = (uint8_t)(i * 7u + 1u);
  }
  std::copy(full.begin(), full.begin() + 128, half.begin());
  Page whole = mk(e, {full});
  whole.tiled = true;
  Page cut = mk(e, {half});
  cut.tiled = true;
  const Built b = build({cut});
  const Bytes expect = rows_replaced(build({whole}).file, 0, 8, 16, {0});
  check_recovery(b.file, build({whole}).file, 0,
      {"tiff", 0, 0, b.block_off[0][0], 324}, expect);
}

TEST(DecodeDiagTiff, CcittStripThatEndsEarly) {
  // Compression 2, 8 x 2, WhiteIsZero: each row is a white run of 0
  // (00110101) and a black run of 8 (000101), byte-aligned - an all-black
  // row.  The damaged strip holds one row.
  Page whole = mk(basic(8, 2, {1}, 2, 0, 2), {{0x35, 0x14, 0x35, 0x14}});
  Page cut = mk(basic(8, 2, {1}, 2, 0, 2), {{0x35, 0x14}});
  const Built b = build({cut});
  // The block expands to its full size before conversion, so the missing
  // row is zero *samples*, which on a WhiteIsZero page is white.
  const Decoded t = decode(build({whole}).file, 0, kPlain);
  ASSERT_EQ(t.result, GIMG_OK);
  ASSERT_EQ(t.bpp, 1u);
  const Bytes expect = rows_replaced(build({whole}).file, 0, 1, 2, {255});
  EXPECT_EQ(expect,
      (Bytes{0, 0, 0, 0, 0, 0, 0, 0, 255, 255, 255, 255, 255, 255, 255, 255}));
  check_recovery(b.file, build({whole}).file, 0,
      {"tiff", 0, 0, b.block_off[0][0], 273}, expect);
}

TEST(DecodeDiagTiff, ThunderScanStripThatEndsEarly) {
  // Four-bit gray, 2 x 2, raw codes (0xC0 | value).  One row arrives.
  Page whole = mk(basic(2, 2, {4}, 32809, 1, 2), {{0xCF, 0xC5, 0xC3, 0xCA}});
  Page cut = mk(basic(2, 2, {4}, 32809, 1, 2), {{0xCF, 0xC5}});
  const Built b = build({cut});
  const Decoded t = decode(build({whole}).file, 0, kPlain);
  ASSERT_EQ(t.result, GIMG_OK);
  const Bytes expect =
      rows_replaced(build({whole}).file, 0, 1, 2, Bytes(t.bpp, 0));
  check_recovery(b.file, build({whole}).file, 0,
      {"tiff", 0, 0, b.block_off[0][0], 273}, expect);
}

TEST(DecodeDiagTiff, LogLStripThatEndsEarly) {
  // SGILog, LogL, 2 x 2: each row is two byte planes, each a literal run of
  // two.  One row arrives.
  std::vector<Entry> e = basic(2, 2, {16}, 34676, 32844, 2);
  Page whole = mk(e, {{2, 0x40, 0x41, 2, 0x10, 0x20, 2, 0x42, 0x43, 2, 0x30, 0x40}});
  Page cut = mk(e, {{2, 0x40, 0x41, 2, 0x10, 0x20}});
  const Built b = build({cut});
  const Decoded t = decode(build({whole}).file, 0, kPlain);
  ASSERT_EQ(t.result, GIMG_OK);
  const Bytes expect =
      rows_replaced(build({whole}).file, 0, 1, 2, Bytes(t.bpp, 0));
  check_recovery(b.file, build({whole}).file, 0,
      {"tiff", 0, 0, b.block_off[0][0], 273}, expect);
}

TEST(DecodeDiagTiff, YCbCrStripShortOfItsUnitRows) {
  // YCbCr 1x1, 2 x 2: white (255, 128, 128).  One unit row arrives; the
  // other row is opaque black.
  std::vector<Entry> e = basic(2, 2, {8, 8, 8}, 1, 6, 2);
  e.push_back(shorts(530, {1, 1}));
  Page whole = mk(e, {{255, 128, 128, 255, 128, 128, 255, 128, 128, 255, 128, 128}});
  Page cut = mk(e, {{255, 128, 128, 255, 128, 128}});
  const Built b = build({cut});
  const Bytes expect =
      rows_replaced(build({whole}).file, 0, 1, 2, Bytes{0, 0, 0, 255});
  EXPECT_EQ(expect,
      (Bytes{255, 255, 255, 255, 255, 255, 255, 255, 0, 0, 0, 255, 0, 0, 0,
          255}));
  check_recovery(b.file, build({whole}).file, 0,
      {"tiff", 0, 0, b.block_off[0][0], 273}, expect);
}

// ---------------------------------------------------------------------------
// JPEG inside TIFF
// ---------------------------------------------------------------------------

/** A gray JPEG of @p w x @p h from this library's own writer. */
Bytes gray_jpeg(uint32_t w, uint32_t h) {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create(w, h, &GIMG_PIXEL_GRAY8, GIMG_RASTER_OWNED,
                nullptr, 0, &r),
      GIMG_OK);
  uint8_t * p = (uint8_t *)gimg_raster_pixels(r);
  const size_t stride = gimg_raster_stride_bytes(r);
  for (uint32_t y = 0; y < h; y++) {
    for (uint32_t x = 0; x < w; x++) {
      p[y * stride + x] = (uint8_t)((x * 37u + y * 91u + (x * y) * 13u) & 0xFFu);
    }
  }
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_from_raster(r, &doc), GIMG_OK);
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&s), GIMG_OK);
  GIMG_Save_Report rep = GIMG_SAVE_REPORT_INIT;
  EXPECT_EQ(gimg_doc_save(doc, s, "jpeg", nullptr, &rep), GIMG_OK);
  const void * data = nullptr;
  size_t n = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(s, &data, &n));
  Bytes out((const uint8_t *)data, (const uint8_t *)data + n);
  gimg_stream_destroy(s);
  gimg_doc_destroy(doc);
  gimg_raster_destroy(r);
  return out;
}

/** The pixels of a stand-alone JPEG. */
Bytes jpeg_pixels(const Bytes & jpeg) {
  Decoded d = decode(jpeg, 0, kPlain);
  EXPECT_EQ(d.result, GIMG_OK);
  return d.pixels;
}

/** A page holding @p jpeg as its only strip, declared @p w x @p h. */
Page jpeg_page(const Bytes & jpeg, uint32_t w, uint32_t h) {
  return mk(basic(w, h, {8}, 7, 1, h), {jpeg});
}

TEST(DecodeDiagTiff, JpegStripSmallerThanItsBlock) {
  const Bytes small = gray_jpeg(8, 4);
  const Bytes big = gray_jpeg(8, 8);
  const Built b = build({jpeg_page(small, 8, 8)});
  Bytes expect = jpeg_pixels(small);
  expect.resize(64, 0); // Rows 4 to 7 stay zero.
  check_recovery(b.file, build({jpeg_page(big, 8, 8)}).file, 0,
      {"tiff", 0, 0, b.block_off[0][0], 273}, expect);
}

TEST(DecodeDiagTiff, JpegStripLoadRecoveryIsRestatedInTheFile) {
  // Two bytes that belong to no segment, just after the strip's SOI: the
  // JPEG loader skips them, which is a recovery in decoding page 1.  The
  // diagnostic is the JPEG codec's, about page 1, at the bytes' offset in the
  // TIFF.
  const Bytes clean = gray_jpeg(8, 8);
  Bytes dirty = clean;
  dirty.insert(dirty.begin() + 2, {0x12, 0x34});
  Page first = mk(basic(1, 1, {8}, 1, 1, 1), {{77}});
  const Built b = build({first, jpeg_page(dirty, 8, 8)});
  const Built twin = build({first, jpeg_page(clean, 8, 8)});
  check_recovery(b.file, twin.file, 1,
      {"jpeg", 1, GIMG_DIAG_NO_INDEX, b.block_off[1][0] + 2u, clean[3]},
      jpeg_pixels(clean));
}

TEST(DecodeDiagTiff, JpegStripDecodeRecoveryIsRestatedInTheFile) {
  // The strip's scan cut inside its last block, which the JPEG decoder
  // finishes with zeros and reports.  Found by cutting back from the end
  // until a cut lands there: the writer is this library's, so the search is
  // the same every run.
  const Bytes clean = gray_jpeg(16, 16);
  ASSERT_GE(clean.size(), 8u);
  ASSERT_EQ(clean[clean.size() - 2], 0xFF);
  ASSERT_EQ(clean[clean.size() - 1], 0xD9);
  Bytes cut;
  for (size_t back = 1; back <= 6 && cut.empty(); back++) {
    Bytes c(clean.begin(), clean.end() - 2 - (long)back);
    if (c.back() == 0xFF) {
      continue;
    }
    c.push_back(0xFF);
    c.push_back(0xD9);
    Decoded d = decode(c, 0, kWithDiag);
    if (d.result == GIMG_OK && d.diag.size() == 1u &&
        d.diag[0].chunk_or_tag_id == 0xDAu &&
        d.diag[0].offset == c.size() - 2u) {
      cut = c;
    }
  }
  ASSERT_FALSE(cut.empty()) << "no cut landed inside the last block";
  Page first = mk(basic(1, 1, {8}, 1, 1, 1), {{77}});
  const Built b = build({first, jpeg_page(cut, 16, 16)});
  const Built twin = build({first, jpeg_page(clean, 16, 16)});
  check_recovery(b.file, twin.file, 1,
      {"jpeg", 1, 0, b.block_off[1][0] + cut.size() - 2u, 0xDA},
      jpeg_pixels(cut));
}

/** The pieces of a baseline gray JPEG an old-style (compression 6) TIFF
 * points at with tags: the quantization table, the two Huffman tables, and
 * the entropy-coded data. */
struct JpegParts {
  Bytes q, dc, ac, scan;
};

JpegParts split(const Bytes & j) {
  JpegParts p;
  size_t i = 2;
  while (i + 4 <= j.size()) {
    EXPECT_EQ(j[i], 0xFF);
    const uint8_t m = j[i + 1];
    const size_t len = ((size_t)j[i + 2] << 8) | j[i + 3];
    const uint8_t * pay = &j[i + 4];
    if (m == 0xDB) {
      // Eight-bit tables, 65 bytes each; the one numbered 0 is the gray
      // component's.
      for (size_t k = 0; k + 65 <= len - 2; k += 65) {
        if ((pay[k] & 0x0Fu) == 0u) {
          p.q.assign(pay + k + 1, pay + k + 65);
        }
      }
    }
    else if (m == 0xC4) {
      size_t k = 0;
      while (k < len - 2) {
        const uint8_t tc = pay[k] >> 4;
        size_t total = 0;
        for (int n = 0; n < 16; n++) {
          total += pay[k + 1 + (size_t)n];
        }
        Bytes t(pay + k + 1, pay + k + 17 + total);
        if ((pay[k] & 0x0Fu) == 0u) {
          (tc == 0 ? p.dc : p.ac) = t;
        }
        k += 17 + total;
      }
    }
    else if (m == 0xDA) {
      p.scan.assign(j.begin() + (long)(i + 2 + len), j.end() - 2);
      break;
    }
    i += 2 + len;
  }
  return p;
}

TEST(DecodeDiagTiff, OldJpegInterchangeThatIsNotThereFallsBackToStrips) {
  const Bytes jpeg = gray_jpeg(8, 8);
  const JpegParts parts = split(jpeg);
  ASSERT_EQ(parts.q.size(), 64u);
  ASSERT_FALSE(parts.dc.empty());
  ASSERT_FALSE(parts.ac.empty());
  ASSERT_FALSE(parts.scan.empty());
  // Tables first, at known offsets, as blocks of a dummy page are not: put
  // them in a leading byte array and point the tags into it.
  auto make = [&](bool interchange_bad) {
    Bytes f = {'I', 'I', 42, 0, 0, 0, 0, 0};
    const uint32_t q_at = (uint32_t)f.size();
    f.insert(f.end(), parts.q.begin(), parts.q.end());
    const uint32_t dc_at = (uint32_t)f.size();
    f.insert(f.end(), parts.dc.begin(), parts.dc.end());
    const uint32_t ac_at = (uint32_t)f.size();
    f.insert(f.end(), parts.ac.begin(), parts.ac.end());
    const uint32_t strip_at = (uint32_t)f.size();
    f.insert(f.end(), parts.scan.begin(), parts.scan.end());
    if (f.size() & 1u) {
      f.push_back(0);
    }
    std::vector<Entry> e = basic(8, 8, {8}, 6, 1, 8);
    e.push_back(lg(273, strip_at));
    e.push_back(lg(279, (uint32_t)parts.scan.size()));
    e.push_back(sh(512, 1));
    if (interchange_bad) {
      e.push_back(lg(513, 8));
      e.push_back(lg(514, 0x7FFFFFFFu));
    }
    e.push_back(lg(519, q_at));
    e.push_back(lg(520, dc_at));
    e.push_back(lg(521, ac_at));
    std::stable_sort(e.begin(), e.end(),
        [](const Entry & a, const Entry & b) { return a.tag < b.tag; });
    const uint32_t ifd = (uint32_t)f.size();
    put32(f, 4, ifd);
    p16(f, (uint16_t)e.size());
    for (const Entry & x : e) {
      p16(f, x.tag);
      p16(f, x.type);
      p32(f, x.count);
      Bytes v = x.data;
      v.resize(4, 0);
      f.insert(f.end(), v.begin(), v.end());
    }
    p32(f, 0);
    return f;
  };
  check_recovery(make(true), make(false), 0,
      {"tiff", 0, GIMG_DIAG_NO_INDEX, 8, 513}, jpeg_pixels(jpeg));
}

TEST(DecodeDiagTiff, ChromaUpsamplingReachesTheStrip) {
  // The caller's chroma choice used to be dropped on the way into a
  // strip's JPEG decode.  A gray strip has no chroma, so all this can show
  // is that SIMPLE is accepted there and changes nothing for gray.
  const Bytes jpeg = gray_jpeg(8, 8);
  const Built b = build({jpeg_page(jpeg, 8, 8)});
  const Decoded fancy = decode(b.file, 0, kWithDiag, 0);
  const Decoded simple = decode(b.file, 0, kWithDiag, 2);
  ASSERT_EQ(fancy.result, GIMG_OK);
  ASSERT_EQ(simple.result, GIMG_OK);
  EXPECT_EQ(fancy.pixels, simple.pixels);
  EXPECT_TRUE(simple.diag.empty());
}

// ---------------------------------------------------------------------------
// Load recoveries
// ---------------------------------------------------------------------------

/** Load @p file and return its diagnostics (and the result). */
std::vector<GIMG_Diagnostic> load_diag(const Bytes & file, GIMG_Result * r,
    size_t * pages = nullptr) {
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  GIMG_Doc * doc = nullptr;
  *r = gimg_doc_load(s, nullptr, &d, &doc);
  std::vector<GIMG_Diagnostic> out(d.items, d.items + d.count);
  if (pages) {
    *pages = doc ? gimg_doc_item_count(doc) : 0u;
  }
  gimg_diagnostics_destroy(&d);
  if (doc) {
    gimg_doc_destroy(doc);
  }
  gimg_stream_destroy(s);
  return out;
}

/** A 2 x 1 gray page carrying @p extra entries, and the warning it should
 * give for tag @p tag (the @p nth entry of that tag). */
void expect_load_warning(std::vector<Entry> extra, uint16_t tag,
    size_t nth = 0, const char * word = nullptr) {
  SCOPED_TRACE(tag);
  std::vector<Entry> e = basic(2, 1, {8}, 1, 1, 1);
  e.insert(e.end(), extra.begin(), extra.end());
  const Built b = build({mk(e, {{9, 8}})});
  GIMG_Result r = GIMG_ERR_INTERNAL;
  const std::vector<GIMG_Diagnostic> d = load_diag(b.file, &r);
  ASSERT_EQ(r, GIMG_OK);
  expect_one(d, {"tiff", 0, GIMG_DIAG_NO_INDEX, b.entry_at(0, tag, nth), tag},
      GIMG_DIAG_WARNING);
  if (word && !d.empty()) {
    EXPECT_NE(std::string(d[0].recommended_action).find(word),
        std::string::npos)
        << d[0].recommended_action;
  }
  // The pixels are the page's whatever was dropped.
  const Decoded p = decode(b.file, 0, kWithDiag);
  EXPECT_EQ(p.result, GIMG_OK);
  EXPECT_EQ(p.pixels, (Bytes{9, 8}));
  EXPECT_TRUE(p.diag.empty());
}

TEST(DecodeDiagTiff, LoadControlPageReportsNothing) {
  const Built b = build({mk(basic(2, 1, {8}, 1, 1, 1), {{9, 8}})});
  GIMG_Result r = GIMG_ERR_INTERNAL;
  EXPECT_TRUE(load_diag(b.file, &r).empty());
  EXPECT_EQ(r, GIMG_OK);
}

TEST(DecodeDiagTiff, LoadSkipsAnUnreadableTag) {
  expect_load_warning({Entry{305, 99, 1, {'x', 0, 0, 0}}}, 305, 0, "skipped");
}

TEST(DecodeDiagTiff, LoadSkipsAnEntryWithNoValues) {
  expect_load_warning({Entry{306, kAscii, 0, {}}}, 306, 0, "no values");
}

TEST(DecodeDiagTiff, LoadKeepsTheFirstOfARepeatedTag) {
  expect_load_warning({sh(274, 1), sh(274, 3)}, 274, 1, "first");
}

TEST(DecodeDiagTiff, LoadIgnoresAResolutionWithAZeroDenominator) {
  expect_load_warning({rationals(282, {72, 0})}, 282, 0, "denominator");
}

TEST(DecodeDiagTiff, LoadRevertsYCbCrCoefficientsOutOfRange) {
  expect_load_warning({rationals(529, {2, 1, 1, 2, 1, 2})}, 529, 0, "default");
}

TEST(DecodeDiagTiff, LoadRevertsAReferenceBlackWhiteOutOfRange) {
  expect_load_warning(
      {rationals(532, {255, 1, 0, 1, 128, 1, 255, 1, 128, 1, 255, 1})}, 532, 0,
      "default");
}

TEST(DecodeDiagTiff, LoadIgnoresJpegTablesPastTheComponentCap) {
  expect_load_warning({longs(519, {8, 8, 8, 8, 8})}, 519, 0, "extra");
}

TEST(DecodeDiagTiff, LoadSkipsANonDecisiveValueTooLargeForItsField) {
  expect_load_warning({lg(274, 65537u)}, 274, 0, "larger");
}

TEST(DecodeDiagTiff, LoadDropsMetadataLargerThanAnyRealOne) {
  Entry xmp{700, kByte, 4u * 1024u * 1024u + 1u, {}};
  xmp.data.assign(xmp.count, 'x');
  expect_load_warning({xmp}, 700, 0, "dropped");
}

TEST(DecodeDiagTiff, LoadRefusesADecisiveValueTooLargeForItsField) {
  // A LONG Compression of 65537 used to be cut down to 1, uncompressed.
  std::vector<Entry> e = {lg(256, 2), lg(257, 1), sh(258, 8), lg(259, 65537u),
      sh(262, 1), sh(277, 1), lg(278, 1)};
  const Built b = build({mk(e, {{9, 8}})});
  GIMG_Result r = GIMG_OK;
  const std::vector<GIMG_Diagnostic> d = load_diag(b.file, &r);
  EXPECT_EQ(r, GIMG_ERR_CORRUPT);
  ASSERT_GE(d.size(), 1u);
  EXPECT_EQ(d[0].severity, GIMG_DIAG_ERROR);
  EXPECT_EQ(d[0].item_index, 0u);
  EXPECT_EQ(d[0].offset, b.entry_at(0, 259));
}

TEST(DecodeDiagTiff, LoadRefusalNamesTheDirectoryNotItsIndex) {
  // A page of zero width: refused, at the directory's offset, as page 0.
  // The offset used to be the page's index.
  const Built b = build({mk(basic(0, 1, {8}, 1, 1, 1), {{9}})});
  GIMG_Result r = GIMG_OK;
  const std::vector<GIMG_Diagnostic> d = load_diag(b.file, &r);
  EXPECT_NE(r, GIMG_OK);
  ASSERT_GE(d.size(), 1u);
  EXPECT_EQ(d.back().severity, GIMG_DIAG_ERROR);
  EXPECT_EQ(d.back().item_index, 0u);
  EXPECT_EQ(d.back().offset, b.ifd_off[0]);
  EXPECT_NE(d.back().offset, 0u);
}

TEST(DecodeDiagTiff, DroppedLaterDirectoryNamesThePageItWouldHaveBeen) {
  Page one = mk(basic(2, 1, {8}, 1, 1, 1), {{9, 8}});
  one.next_set = true;
  one.next = 0x00FFFFF0u; // Past the end of the file.
  const Built b = build({one});
  GIMG_Result r = GIMG_ERR_INTERNAL;
  size_t pages = 0;
  const std::vector<GIMG_Diagnostic> d = load_diag(b.file, &r, &pages);
  ASSERT_EQ(r, GIMG_OK);
  EXPECT_EQ(pages, 1u);
  ASSERT_GE(d.size(), 1u);
  for (const GIMG_Diagnostic & x : d) {
    EXPECT_EQ(x.severity, GIMG_DIAG_WARNING);
    EXPECT_EQ(x.item_index, 1u) << x.recommended_action;
    EXPECT_STREQ(x.codec_name, "tiff");
  }
  EXPECT_EQ(d.back().offset, 0x00FFFFF0u);
  EXPECT_EQ(d.back().part_index, GIMG_DIAG_NO_INDEX);
}

TEST(DecodeDiagTiff, DroppedReducedResolutionDirectoryNamesItsPage) {
  std::vector<Entry> e = basic(2, 1, {8}, 1, 1, 1);
  e.push_back(lg(330, 0x00FFFFF0u)); // A SubIFD past the end of the file.
  const Built b = build({mk(e, {{9, 8}})});
  GIMG_Result r = GIMG_ERR_INTERNAL;
  size_t pages = 0;
  const std::vector<GIMG_Diagnostic> d = load_diag(b.file, &r, &pages);
  ASSERT_EQ(r, GIMG_OK);
  EXPECT_EQ(pages, 1u);
  ASSERT_GE(d.size(), 1u);
  for (const GIMG_Diagnostic & x : d) {
    EXPECT_EQ(x.severity, GIMG_DIAG_WARNING);
    EXPECT_EQ(x.item_index, 0u) << x.recommended_action;
  }
  EXPECT_EQ(d.back().offset, 0x00FFFFF0u);
}

} // namespace tiff_diag

namespace pnggif_diag {

using Bytes = std::vector<uint8_t>;

void be32(Bytes & b, uint32_t v) {
  b.push_back((uint8_t)(v >> 24));
  b.push_back((uint8_t)(v >> 16));
  b.push_back((uint8_t)(v >> 8));
  b.push_back((uint8_t)v);
}

void le16(Bytes & b, unsigned v) {
  b.push_back((uint8_t)(v & 255u));
  b.push_back((uint8_t)((v >> 8) & 255u));
}

uint32_t crc32(const uint8_t * p, size_t n, uint32_t c = 0xFFFFFFFFu) {
  for (size_t i = 0; i < n; i++) {
    c ^= p[i];
    for (int k = 0; k < 8; k++) {
      c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
  }
  return c;
}

/** A zlib stream of stored blocks (RFC 1950/1951), so no compressor is
 * needed to know what it holds. */
Bytes zlib_stored(const Bytes & raw) {
  Bytes z = {0x78, 0x01};
  size_t at = 0;
  do {
    size_t n = raw.size() - at;
    if (n > 65535u) {
      n = 65535u;
    }
    const bool last = at + n == raw.size();
    z.push_back(last ? 1u : 0u);
    le16(z, (unsigned)n);
    le16(z, (unsigned)(~n & 0xFFFFu));
    z.insert(z.end(), raw.begin() + (long)at, raw.begin() + (long)(at + n));
    at += n;
  } while (at < raw.size());
  uint32_t a = 1, b = 0;
  for (uint8_t v : raw) {
    a = (a + v) % 65521u;
    b = (b + a) % 65521u;
  }
  be32(z, (b << 16) | a);
  return z;
}

constexpr uint32_t fourcc(const char * t) {
  return ((uint32_t)(uint8_t)t[0] << 24) | ((uint32_t)(uint8_t)t[1] << 16) |
      ((uint32_t)(uint8_t)t[2] << 8) | (uint32_t)(uint8_t)t[3];
}

/** A PNG under construction, remembering where each chunk landed. */
struct Png {
  Bytes b = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  /** Append a chunk; returns its offset (its length field). */
  size_t chunk(const char * type, const Bytes & payload) {
    const size_t at = b.size();
    be32(b, (uint32_t)payload.size());
    Bytes body(type, type + 4);
    body.insert(body.end(), payload.begin(), payload.end());
    b.insert(b.end(), body.begin(), body.end());
    be32(b, crc32(body.data(), body.size()) ^ 0xFFFFFFFFu);
    return at;
  }
  void ihdr(uint32_t w, uint32_t h, uint8_t depth, uint8_t color) {
    Bytes p;
    be32(p, w);
    be32(p, h);
    p.insert(p.end(), {depth, color, 0, 0, 0});
    chunk("IHDR", p);
  }
};

/** Raw scanlines with filter 0, one byte per sample. */
Bytes rows(const std::vector<Bytes> & lines) {
  Bytes r;
  for (const Bytes & l : lines) {
    r.push_back(0);
    r.insert(r.end(), l.begin(), l.end());
  }
  return r;
}

/** What one decode returned. */
struct Decoded {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  bool has_raster = false;
  uint32_t w = 0, h = 0;
  Bytes px; ///< Rows packed tight (stride padding dropped).
  GCOL_Color_Info color{};
  std::vector<GIMG_Diagnostic> diags;
};

/** A loaded document and the load's diagnostics. */
struct Loaded {
  GIMG_Stream * stream = nullptr;
  GIMG_Doc * doc = nullptr;
  GIMG_Result result = GIMG_ERR_INTERNAL;
  std::vector<GIMG_Diagnostic> diags;
  Loaded() = default;
  Loaded(const Loaded &) = delete;
  Loaded & operator=(const Loaded &) = delete;
  ~Loaded() {
    if (doc) {
      gimg_doc_destroy(doc);
    }
    if (stream) {
      gimg_stream_destroy(stream);
    }
  }
};

void load(const Bytes & file, Loaded & out) {
  ASSERT_EQ(gimg_stream_create_memory(file.data(), file.size(), &out.stream),
      GIMG_OK);
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  out.result = gimg_doc_load(out.stream, nullptr, &d, &out.doc);
  out.diags.assign(d.items, d.items + d.count);
  gimg_diagnostics_destroy(&d);
}

enum class Mode { kNoDiagnostics, kDiagnostics, kStrict, kStrictNoDiagnostics };

Decoded decode(const GIMG_Doc * doc, size_t item, Mode mode,
    uint8_t gif_background = GIMG_GIF_BACKGROUND_TRANSPARENT) {
  Decoded out;
  GIMG_Decode_Options o;
  gimg_decode_options_default(&o);
  o.gif_background = gif_background;
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  if (mode == Mode::kDiagnostics || mode == Mode::kStrict) {
    o.diagnostics = &d;
  }
  if (mode == Mode::kStrict || mode == Mode::kStrictNoDiagnostics) {
    o.strict = 1;
  }
  GIMG_Raster * r = nullptr;
  out.result = gimg_item_decode(gimg_doc_item(doc, item), &o, &r);
  out.diags.assign(d.items, d.items + d.count);
  gimg_diagnostics_destroy(&d);
  if (r) {
    out.has_raster = true;
    out.w = gimg_raster_width(r);
    out.h = gimg_raster_height(r);
    const size_t bpp = gimg_raster_bytes_per_pixel(gimg_raster_format(r));
    const uint8_t * p = (const uint8_t *)gimg_raster_pixels_const(r);
    const size_t stride = gimg_raster_stride_bytes(r);
    for (uint32_t y = 0; y < out.h; y++) {
      out.px.insert(out.px.end(), p + y * stride, p + y * stride + out.w * bpp);
    }
    out.color = *gimg_raster_color_info_const(r);
    gimg_raster_destroy(r);
  }
  return out;
}

/** Where a recovery is expected to be reported. */
struct Where {
  const char * codec;
  uint32_t item;
  uint32_t part;
  size_t offset;
  uint32_t id;
};

void expect_one(const std::vector<GIMG_Diagnostic> & diags, const Where & w,
    GIMG_Diag_Severity sev) {
  ASSERT_EQ(diags.size(), 1u);
  const GIMG_Diagnostic & g = diags[0];
  EXPECT_STREQ(g.codec_name, w.codec);
  EXPECT_EQ(g.severity, sev);
  EXPECT_EQ(g.item_index, w.item);
  EXPECT_EQ(g.part_index, w.part);
  EXPECT_EQ(g.offset, w.offset);
  EXPECT_EQ(g.chunk_or_tag_id, w.id);
  ASSERT_NE(g.recommended_action, nullptr);
  EXPECT_GT(std::strlen(g.recommended_action), 10u);
}

/**
 * The three-way contract for one damaged file and the decode of one item:
 * with diagnostics it succeeds with @p pixels and exactly one warning at
 * @p w; without them it succeeds with the same pixels; under strict it fails
 * with GIMG_ERR_CORRUPT and no raster, with or without diagnostics, and with
 * them says where.
 */
Decoded expect_recovery(const Bytes & file, size_t item, const Where & w,
    const Bytes & pixels,
    uint8_t gif_background = GIMG_GIF_BACKGROUND_TRANSPARENT) {
  Decoded warned;
  {
    Loaded l;
    load(file, l);
    EXPECT_EQ(l.result, GIMG_OK);
    if (l.result != GIMG_OK) {
      return warned;
    }
    warned = decode(l.doc, item, Mode::kDiagnostics, gif_background);
    EXPECT_EQ(warned.result, GIMG_OK);
    EXPECT_EQ(warned.px, pixels);
    expect_one(warned.diags, w, GIMG_DIAG_WARNING);
  }
  {
    Loaded l;
    load(file, l);
    const Decoded plain = decode(l.doc, item, Mode::kNoDiagnostics,
        gif_background);
    EXPECT_EQ(plain.result, GIMG_OK);
    EXPECT_EQ(plain.px, warned.px);
  }
  {
    Loaded l;
    load(file, l);
    const Decoded strict = decode(l.doc, item, Mode::kStrict, gif_background);
    EXPECT_EQ(strict.result, GIMG_ERR_CORRUPT);
    EXPECT_FALSE(strict.has_raster);
    expect_one(strict.diags, w, GIMG_DIAG_ERROR);
  }
  {
    Loaded l;
    load(file, l);
    const Decoded strict =
        decode(l.doc, item, Mode::kStrictNoDiagnostics, gif_background);
    EXPECT_EQ(strict.result, GIMG_ERR_CORRUPT);
    EXPECT_FALSE(strict.has_raster);
  }
  return warned;
}

/** An undamaged file decodes with nothing to say, under strict as well. */
void expect_clean(const Bytes & file, size_t item,
    uint8_t gif_background = GIMG_GIF_BACKGROUND_TRANSPARENT) {
  Loaded l;
  load(file, l);
  ASSERT_EQ(l.result, GIMG_OK);
  EXPECT_TRUE(l.diags.empty());
  const Decoded d = decode(l.doc, item, Mode::kStrict, gif_background);
  EXPECT_EQ(d.result, GIMG_OK);
  EXPECT_TRUE(d.diags.empty());
}

// ---------------------------------------------------------------------------
// PNG
// ---------------------------------------------------------------------------

/** 2x1 palette image, one PLTE entry (red); @p second is pixel 1's index. */
Bytes png_palette(uint8_t second, size_t * idat_at) {
  Png p;
  p.ihdr(2, 1, 8, 3);
  p.chunk("PLTE", {255, 0, 0});
  *idat_at = p.chunk("IDAT", zlib_stored(rows({{0, second}})));
  p.chunk("IEND", {});
  return p.b;
}

/** 1x1 RGB image with @p extra ancillary chunks before IDAT; the offset of
 * the first of them is returned through @p first_at. */
Bytes png_rgb_with(const std::vector<std::pair<const char *, Bytes>> & extra,
    size_t * first_at) {
  Png p;
  p.ihdr(1, 1, 8, 2);
  bool first = true;
  for (const auto & c : extra) {
    const size_t at = p.chunk(c.first, c.second);
    if (first && first_at) {
      *first_at = at;
    }
    first = false;
  }
  p.chunk("IDAT", zlib_stored(rows({{10, 20, 30}})));
  p.chunk("IEND", {});
  return p.b;
}

const Bytes kRgbPixel = {10, 20, 30, 255};

TEST(DecodeDiagPng, PaletteIndexPastPlteIsOpaqueBlackAndReported) {
  size_t idat = 0;
  const Bytes file = png_palette(5, &idat);
  expect_recovery(file, 0,
      {"png", 0u, GIMG_DIAG_NO_INDEX, idat, fourcc("IDAT")},
      {255, 0, 0, 255, 0, 0, 0, 255});
  expect_clean(png_palette(0, &idat), 0);
}

TEST(DecodeDiagPng, SrgbIntentPastThreeIsPerceptualAndReported) {
  size_t at = 0;
  const Bytes file = png_rgb_with({{"sRGB", {7}}}, &at);
  const Decoded d = expect_recovery(
      file, 0, {"png", 0u, GIMG_DIAG_NO_INDEX, at, fourcc("sRGB")}, kRgbPixel);
  EXPECT_EQ(d.color.transfer, GCOL_TRANSFER_SRGB);
  EXPECT_EQ((int)d.color.intent, 0);
  expect_clean(png_rgb_with({{"sRGB", {1}}}, &at), 0);
}

TEST(DecodeDiagPng, ZeroGammaIsIgnoredAndReported) {
  size_t at = 0;
  const Bytes file = png_rgb_with({{"gAMA", {0, 0, 0, 0}}}, &at);
  const Decoded d = expect_recovery(
      file, 0, {"png", 0u, GIMG_DIAG_NO_INDEX, at, fourcc("gAMA")}, kRgbPixel);
  EXPECT_EQ(d.color.transfer, GCOL_TRANSFER_UNKNOWN);
  expect_clean(png_rgb_with({{"gAMA", {0, 0, 0xB1, 0x8F}}}, &at), 0);
}

TEST(DecodeDiagPng, CicpWithANonIdentityMatrixHandsOverToTheNextChunk) {
  size_t at = 0;
  // BT.709 primaries and transfer, matrix 1, full range: not allowed in PNG.
  const Bytes file = png_rgb_with(
      {{"cICP", {1, 1, 1, 1}}, {"sRGB", {0}}}, &at);
  const Decoded d = expect_recovery(
      file, 0, {"png", 0u, GIMG_DIAG_NO_INDEX, at, fourcc("cICP")}, kRgbPixel);
  // A chunk not understood is ignored, and the highest-precedence one that
  // is speaks (PNG Third Edition 11.3.2): the sRGB chunk. Until 2026-11-30
  // the image was left untagged.
  EXPECT_EQ(d.color.transfer, GCOL_TRANSFER_SRGB);
}

TEST(DecodeDiagPng, MalformedIccpFallsThroughToGamma) {
  size_t at = 0;
  // No keyword terminator anywhere in the payload.
  const Bytes file = png_rgb_with(
      {{"iCCP", {'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i'}},
          {"gAMA", {0, 0, 0xB1, 0x8F}}},
      &at);
  const Decoded d = expect_recovery(
      file, 0, {"png", 0u, GIMG_DIAG_NO_INDEX, at, fourcc("iCCP")}, kRgbPixel);
  EXPECT_EQ(d.color.transfer, GCOL_TRANSFER_GAMMA);
  // 45455 is the encoding exponent 1/2.2; the description holds the decoding
  // one (it held 0.45455 until 2026-11).
  EXPECT_NEAR(d.color.gamma_value, 100000.0 / 45455.0, 1e-9);
}

TEST(DecodeDiagPng, IccpThatDoesNotInflateLeavesTheImageUntagged) {
  size_t at = 0;
  Bytes payload = {'p', 0, 0};
  // A zlib header and then bytes that are no DEFLATE stream at all.
  const Bytes junk = {0x78, 0x9C, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  payload.insert(payload.end(), junk.begin(), junk.end());
  const Bytes file = png_rgb_with({{"iCCP", payload}}, &at);
  const Decoded d = expect_recovery(
      file, 0, {"png", 0u, GIMG_DIAG_NO_INDEX, at, fourcc("iCCP")}, kRgbPixel);
  EXPECT_EQ(d.color.icc_size, 0u);
  EXPECT_EQ(d.color.transfer, GCOL_TRANSFER_UNKNOWN);
}

TEST(DecodeDiagPng, AnIdatThatEndsEarlyIsRefusedNotRecovered) {
  Png p;
  p.ihdr(2, 2, 8, 0);
  // One row of two where the header asks for two.
  p.chunk("IDAT", zlib_stored(rows({{1, 2}})));
  p.chunk("IEND", {});
  Loaded l;
  load(p.b, l);
  ASSERT_EQ(l.result, GIMG_OK);
  const Decoded d = decode(l.doc, 0, Mode::kDiagnostics);
  EXPECT_EQ(d.result, GIMG_ERR_CORRUPT);
  EXPECT_FALSE(d.has_raster);
  EXPECT_TRUE(d.diags.empty()) << "a refusal is not a recovery";
}

/** acTL + three fcTL: frame 0 is the 2x1 IDAT image, frames 1 and 2 are 1x1
 * at the origin, so frame 0's second pixel shows through to the end. */
Bytes apng(uint8_t frame0_second, size_t * idat_at) {
  Png p;
  p.ihdr(2, 1, 8, 3);
  p.chunk("PLTE", {255, 0, 0, 0, 255, 0});
  Bytes actl;
  be32(actl, 3);
  be32(actl, 0);
  p.chunk("acTL", actl);
  uint32_t seq = 0;
  auto fctl = [&](uint32_t w, uint32_t h) {
    Bytes f;
    be32(f, seq++);
    be32(f, w);
    be32(f, h);
    be32(f, 0);
    be32(f, 0);
    f.insert(f.end(), {0, 1, 0, 10, 0, 0});
    p.chunk("fcTL", f);
  };
  fctl(2, 1);
  *idat_at = p.chunk("IDAT", zlib_stored(rows({{0, frame0_second}})));
  for (int k = 0; k < 2; k++) {
    fctl(1, 1);
    Bytes fd;
    be32(fd, seq++);
    const Bytes z = zlib_stored(rows({{1}}));
    fd.insert(fd.end(), z.begin(), z.end());
    p.chunk("fdAT", fd);
  }
  p.chunk("IEND", {});
  return p.b;
}

TEST(DecodeDiagPng, AnEarlierFramesRecoveryIsReportedWhetherOrNotCached) {
  size_t idat = 0;
  const Bytes file = apng(9, &idat);
  const Where w = {"png", 0u, GIMG_DIAG_NO_INDEX, idat, fourcc("IDAT")};
  const Bytes want = {0, 255, 0, 255, 0, 0, 0, 255};
  // Cold: frame 2 replays 0 and 1.
  expect_recovery(file, 2, w, want);
  // Warm: frame 1 first leaves a cached canvas that frame 2 starts from.
  {
    Loaded l;
    load(file, l);
    ASSERT_EQ(l.result, GIMG_OK);
    const Decoded one = decode(l.doc, 1, Mode::kNoDiagnostics);
    ASSERT_EQ(one.result, GIMG_OK);
    const Decoded two = decode(l.doc, 2, Mode::kDiagnostics);
    EXPECT_EQ(two.result, GIMG_OK);
    EXPECT_EQ(two.px, want);
    expect_one(two.diags, w, GIMG_DIAG_WARNING);
    const Decoded strict = decode(l.doc, 2, Mode::kStrict);
    EXPECT_EQ(strict.result, GIMG_ERR_CORRUPT);
    EXPECT_FALSE(strict.has_raster);
    expect_one(strict.diags, w, GIMG_DIAG_ERROR);
  }
  expect_clean(apng(1, &idat), 2);
}

TEST(DecodeDiagPng, LoadReportsAnInvalidBkgdAndAnUnreadableExif) {
  Png p;
  p.ihdr(1, 1, 8, 2);
  // bKGD of an RGB image is six bytes; two is the grey form.
  const size_t bkgd = p.chunk("bKGD", {0, 1});
  const size_t exif = p.chunk("eXIf", {'n', 'o', 't', ' ', 'e', 'x', 'i', 'f'});
  p.chunk("IDAT", zlib_stored(rows({{10, 20, 30}})));
  p.chunk("IEND", {});
  Loaded l;
  load(p.b, l);
  ASSERT_EQ(l.result, GIMG_OK);
  ASSERT_EQ(l.diags.size(), 2u);
  // Reported in the order the loader reads them: eXIf, then bKGD.
  EXPECT_EQ(l.diags[0].chunk_or_tag_id, fourcc("eXIf"));
  EXPECT_EQ(l.diags[0].offset, exif);
  EXPECT_EQ(l.diags[1].chunk_or_tag_id, fourcc("bKGD"));
  EXPECT_EQ(l.diags[1].offset, bkgd);
  for (const GIMG_Diagnostic & g : l.diags) {
    EXPECT_EQ(g.severity, GIMG_DIAG_WARNING);
    EXPECT_STREQ(g.codec_name, "png");
    EXPECT_EQ(g.item_index, GIMG_DIAG_NO_INDEX);
    EXPECT_EQ(g.part_index, GIMG_DIAG_NO_INDEX);
  }
  uint8_t rgba[4] = {1, 1, 1, 1};
  EXPECT_EQ(gimg_doc_background_color(l.doc, rgba), 0);
  // The image itself is untouched by either.
  EXPECT_EQ(decode(l.doc, 0, Mode::kStrict).result, GIMG_OK);
}

TEST(DecodeDiagPng, LoadReportsADescriptionThatDoesNotDecode) {
  Png p;
  p.ihdr(1, 1, 8, 2);
  // zTXt "Description", method 0, and a body that does not inflate.
  Bytes z = {'D', 'e', 's', 'c', 'r', 'i', 'p', 't', 'i', 'o', 'n', 0, 0};
  z.insert(z.end(), {0x78, 0x9C, 0xFF, 0xFF, 0xFF, 0xFF});
  const size_t at = p.chunk("zTXt", z);
  p.chunk("IDAT", zlib_stored(rows({{10, 20, 30}})));
  p.chunk("IEND", {});
  Loaded l;
  load(p.b, l);
  ASSERT_EQ(l.result, GIMG_OK);
  ASSERT_EQ(l.diags.size(), 1u);
  EXPECT_EQ(l.diags[0].severity, GIMG_DIAG_WARNING);
  EXPECT_EQ(l.diags[0].chunk_or_tag_id, fourcc("zTXt"));
  EXPECT_EQ(l.diags[0].offset, at);
}

// ---------------------------------------------------------------------------
// GIF
// ---------------------------------------------------------------------------

/** A GIF under construction. */
struct Gif {
  Bytes b;
  /** Header and screen; @p gct_entries 0 for no Global Color Table, else 2. */
  Gif(unsigned w, unsigned h, bool gct, uint8_t bg_index = 0) {
    const char * sig = "GIF89a";
    b.assign(sig, sig + 6);
    le16(b, w);
    le16(b, h);
    b.push_back(gct ? 0x80u : 0x00u); // two entries when present
    b.push_back(bg_index);
    b.push_back(0);
    if (gct) {
      b.insert(b.end(), {255, 0, 0, 0, 0, 255}); // red, blue
    }
  }
  size_t gce(uint8_t disposal, bool transparent = false, uint8_t index = 0) {
    const size_t at = b.size();
    b.insert(b.end(), {0x21, 0xF9, 4,
                          (uint8_t)((disposal << 2) | (transparent ? 1 : 0)),
                          10, 0, index, 0});
    return at;
  }
  /** An image whose LZW data (min code size 2) is @p lzw. */
  size_t image(unsigned l, unsigned t, unsigned w, unsigned h,
      const Bytes & lzw) {
    const size_t at = b.size();
    b.push_back(0x2C);
    le16(b, l);
    le16(b, t);
    le16(b, w);
    le16(b, h);
    b.push_back(0);
    b.push_back(2);
    if (!lzw.empty()) {
      b.push_back((uint8_t)lzw.size());
      b.insert(b.end(), lzw.begin(), lzw.end());
    }
    b.push_back(0);
    return at;
  }
  void end() { b.push_back(0x3B); }
};

/** Three-bit codes, least significant first: CLEAR, the indices, then EOI
 * unless @p with_eoi is false.  Up to three literals keep the width at
 * three bits. */
Bytes lzw3(const std::vector<unsigned> & indices, bool with_eoi = true) {
  std::vector<unsigned> codes = {4};
  codes.insert(codes.end(), indices.begin(), indices.end());
  if (with_eoi) {
    codes.push_back(5);
  }
  Bytes out;
  uint32_t acc = 0;
  unsigned bits = 0;
  for (unsigned c : codes) {
    acc |= c << bits;
    bits += 3;
    while (bits >= 8) {
      out.push_back((uint8_t)acc);
      acc >>= 8;
      bits -= 8;
    }
  }
  if (bits) {
    out.push_back((uint8_t)acc);
  }
  return out;
}

const size_t kGifFirstBlock = 6 + 7 + 6; // header, screen, two-entry table

TEST(DecodeDiagGif, AnIndexPastTheTableLeavesThePixelUndrawn) {
  Gif g(2, 1, true);
  const size_t img = g.image(0, 0, 2, 1, lzw3({0, 3}));
  g.end();
  ASSERT_EQ(img, kGifFirstBlock);
  expect_recovery(g.b, 0, {"gif", 0u, GIMG_DIAG_NO_INDEX, img, 0x2Cu},
      {255, 0, 0, 255, 0, 0, 0, 0});
  Gif ok(2, 1, true);
  ok.image(0, 0, 2, 1, lzw3({0, 1}));
  ok.end();
  expect_clean(ok.b, 0);
}

TEST(DecodeDiagGif, AFrameWithNoColourTableDrawsNothing) {
  Gif g(2, 1, false);
  const size_t img = g.image(0, 0, 2, 1, lzw3({0, 1}));
  g.end();
  expect_recovery(g.b, 0, {"gif", 0u, GIMG_DIAG_NO_INDEX, img, 0x2Cu},
      Bytes(8, 0));
}

TEST(DecodeDiagGif, LzwDataWithNoEndCodeAfterTheLastPixelIsReported) {
  // One pixel: CLEAR and a literal fill six bits of one byte, and the two
  // bits left are too few to be read as another code.
  Gif g(1, 1, true);
  const size_t img = g.image(0, 0, 1, 1, lzw3({1}, false));
  g.end();
  expect_recovery(g.b, 0, {"gif", 0u, GIMG_DIAG_NO_INDEX, img, 0x2Cu},
      {0, 0, 255, 255});
}

TEST(DecodeDiagGif, AFrameWithoutItsDataIsRefusedNotRecovered) {
  Gif g(2, 1, true);
  g.image(0, 0, 2, 1, {});
  g.end();
  Loaded l;
  load(g.b, l);
  ASSERT_EQ(l.result, GIMG_OK);
  const Decoded d = decode(l.doc, 0, Mode::kDiagnostics);
  EXPECT_EQ(d.result, GIMG_ERR_CORRUPT);
  EXPECT_TRUE(d.diags.empty()) << "a refusal is not a recovery";
  // Nor is LZW data that stops before the frame is full.
  Gif s(2, 1, true);
  s.image(0, 0, 2, 1, lzw3({0}));
  s.end();
  Loaded m;
  load(s.b, m);
  ASSERT_EQ(m.result, GIMG_OK);
  const Decoded e = decode(m.doc, 0, Mode::kDiagnostics);
  EXPECT_EQ(e.result, GIMG_ERR_CORRUPT);
  EXPECT_TRUE(e.diags.empty());
}

TEST(DecodeDiagGif, PaintingABackgroundIndexPastTheTableIsReported) {
  Gif g(2, 1, true, 7);
  // A transparent first pixel shows the background, where one is painted.
  g.gce(0, true, 0);
  g.image(0, 0, 2, 1, lzw3({0, 1}));
  g.end();
  {
    Loaded l;
    load(g.b, l);
    ASSERT_EQ(l.result, GIMG_OK);
    ASSERT_EQ(l.diags.size(), 1u) << "and at load, the colour not reported";
    EXPECT_EQ(l.diags[0].severity, GIMG_DIAG_WARNING);
    EXPECT_EQ(l.diags[0].offset, 11u);
    EXPECT_EQ(l.diags[0].item_index, GIMG_DIAG_NO_INDEX);
    // The transparent setting paints nothing, so has nothing to report.
    const Decoded t = decode(l.doc, 0, Mode::kStrict);
    EXPECT_EQ(t.result, GIMG_OK);
    EXPECT_TRUE(t.diags.empty());
  }
  expect_recovery(g.b, 0, {"gif", GIMG_DIAG_NO_INDEX, GIMG_DIAG_NO_INDEX, 11u, 0u},
      {0, 0, 0, 0, 0, 0, 255, 255}, GIMG_GIF_BACKGROUND_PAINT);
}

/** Frame 0 is 2x1 with an index past the table at pixel 1; frames 1 and 2
 * redraw pixel 0 only. */
Bytes gif_anim(unsigned frame0_second, size_t * frame0) {
  Gif g(2, 1, true);
  g.gce(1);
  *frame0 = g.image(0, 0, 2, 1, lzw3({0, frame0_second}));
  g.gce(1);
  g.image(0, 0, 1, 1, lzw3({1}));
  g.gce(1);
  g.image(0, 0, 1, 1, lzw3({0}));
  g.end();
  return g.b;
}

TEST(DecodeDiagGif, AnEarlierFramesRecoveryIsReportedWhetherOrNotCached) {
  size_t f0 = 0;
  const Bytes file = gif_anim(3, &f0);
  const Where w = {"gif", 0u, GIMG_DIAG_NO_INDEX, f0, 0x2Cu};
  const Bytes want = {255, 0, 0, 255, 0, 0, 0, 0};
  expect_recovery(file, 2, w, want);
  {
    Loaded l;
    load(file, l);
    ASSERT_EQ(l.result, GIMG_OK);
    ASSERT_EQ(decode(l.doc, 1, Mode::kNoDiagnostics).result, GIMG_OK);
    const Decoded two = decode(l.doc, 2, Mode::kDiagnostics);
    EXPECT_EQ(two.result, GIMG_OK);
    EXPECT_EQ(two.px, want);
    expect_one(two.diags, w, GIMG_DIAG_WARNING);
    const Decoded strict = decode(l.doc, 2, Mode::kStrict);
    EXPECT_EQ(strict.result, GIMG_ERR_CORRUPT);
    EXPECT_FALSE(strict.has_raster);
    expect_one(strict.diags, w, GIMG_DIAG_ERROR);
  }
  expect_clean(gif_anim(1, &f0), 2);
}

TEST(DecodeDiagGif, LoadReportsAReservedDisposalAndASecondControlBlock) {
  Gif g(2, 1, true);
  const size_t first = g.gce(1);
  const size_t second = g.gce(5);
  g.image(0, 0, 2, 1, lzw3({0, 1}));
  g.end();
  Loaded l;
  load(g.b, l);
  ASSERT_EQ(l.result, GIMG_OK);
  ASSERT_EQ(l.diags.size(), 2u);
  EXPECT_EQ(l.diags[0].chunk_or_tag_id, 0x21F9u);
  EXPECT_EQ(l.diags[0].offset, first);
  EXPECT_EQ(l.diags[0].item_index, GIMG_DIAG_NO_INDEX);
  EXPECT_EQ(l.diags[1].chunk_or_tag_id, 0x21F9u);
  EXPECT_EQ(l.diags[1].offset, second);
  EXPECT_EQ(l.diags[1].item_index, 0u);
  for (const GIMG_Diagnostic & d : l.diags) {
    EXPECT_EQ(d.severity, GIMG_DIAG_WARNING);
    EXPECT_STREQ(d.codec_name, "gif");
  }
  EXPECT_EQ(gimg_item_dispose_op(gimg_doc_item(l.doc, 0)), GIMG_DISPOSE_NONE);
}

TEST(DecodeDiagGif, LoadReportsAFramePastTheScreenAndAMissingTrailer) {
  Gif g(1, 1, true);
  const size_t img = g.image(0, 0, 2, 1, lzw3({0, 1}));
  // No trailer.
  Loaded l;
  load(g.b, l);
  ASSERT_EQ(l.result, GIMG_OK);
  ASSERT_EQ(l.diags.size(), 2u);
  EXPECT_EQ(l.diags[0].chunk_or_tag_id, 0x3Bu);
  EXPECT_EQ(l.diags[0].offset, g.b.size());
  EXPECT_EQ(l.diags[1].chunk_or_tag_id, 0x2Cu);
  EXPECT_EQ(l.diags[1].offset, img);
  EXPECT_EQ(l.diags[1].item_index, 0u);
  for (const GIMG_Diagnostic & d : l.diags) {
    EXPECT_EQ(d.severity, GIMG_DIAG_WARNING);
  }
  const Decoded d = decode(l.doc, 0, Mode::kStrict);
  EXPECT_EQ(d.result, GIMG_OK);
  EXPECT_EQ(d.w, 2u);
}

TEST(DecodeDiagGif, LoadReportsACommentPastTheGuard) {
  Gif g(1, 1, true);
  const size_t at = g.b.size();
  g.b.insert(g.b.end(), {0x21, 0xFE});
  const size_t want = 4u * 1024u * 1024u + 1024u;
  for (size_t done = 0; done < want; done += 255u) {
    g.b.push_back(255);
    g.b.insert(g.b.end(), 255, (uint8_t)'x');
  }
  g.b.push_back(0);
  g.image(0, 0, 1, 1, lzw3({0}));
  g.end();
  Loaded l;
  load(g.b, l);
  ASSERT_EQ(l.result, GIMG_OK);
  ASSERT_EQ(l.diags.size(), 1u);
  EXPECT_EQ(l.diags[0].severity, GIMG_DIAG_WARNING);
  EXPECT_EQ(l.diags[0].chunk_or_tag_id, 0x21FEu);
  EXPECT_EQ(l.diags[0].offset, at);
}

} // namespace pnggif_diag

namespace wbi_diag {

using Bytes = std::vector<uint8_t>;

void le(Bytes & b, uint32_t v, int n) {
  for (int i = 0; i < n; ++i) {
    b.push_back(static_cast<uint8_t>(v >> (8 * i)));
  }
}

void put_le(Bytes & b, size_t at, uint32_t v, int n) {
  for (int i = 0; i < n; ++i) {
    b[at + static_cast<size_t>(i)] = static_cast<uint8_t>(v >> (8 * i));
  }
}

uint32_t get_le(const Bytes & b, size_t at, int n) {
  uint32_t v = 0;
  for (int i = 0; i < n; ++i) {
    v |= static_cast<uint32_t>(b[at + static_cast<size_t>(i)]) << (8 * i);
  }
  return v;
}

void append(Bytes & b, const Bytes & more) {
  b.insert(b.end(), more.begin(), more.end());
}

bool read_file(const std::string & path, Bytes & out) {
  FILE * f = std::fopen(path.c_str(), "rb");
  if (!f) {
    return false;
  }
  unsigned char buf[4096];
  size_t n;
  out.clear();
  while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
    out.insert(out.end(), buf, buf + n);
  }
  std::fclose(f);
  return true;
}

/** Owns a list of diagnostics for the length of a test. */
struct Diags {
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  Diags() = default;
  ~Diags() { gimg_diagnostics_destroy(&d); }
  Diags(const Diags &) = delete;
  Diags & operator=(const Diags &) = delete;
  std::vector<GIMG_Diagnostic> list() const {
    return std::vector<GIMG_Diagnostic>(d.items, d.items + d.count);
  }
};

struct Loaded {
  GIMG_Result r = GIMG_ERR_INTERNAL;
  GIMG_Doc * doc = nullptr;
  std::vector<GIMG_Diagnostic> diags;
  Loaded() = default;
  Loaded(const Loaded &) = delete;
  Loaded & operator=(const Loaded &) = delete;
  ~Loaded() {
    if (doc) {
      gimg_doc_destroy(doc);
    }
  }
};

/** Diagnostics hold their messages by reference, to string literals in the
 * library, so a copy of the list outlives the GIMG_Diagnostics it came from. */
void load(const Bytes & file, Loaded & out,
    const GIMG_Load_Options * opts = nullptr) {
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  Diags d;
  out.r = gimg_doc_load(s, opts, &d.d, &out.doc);
  out.diags = d.list();
  gimg_stream_destroy(s);
}

enum Mode { kNoOptions, kOptionsNoDiag, kDiag, kStrictDiag, kStrictNoDiag };

struct Decoded {
  GIMG_Result r = GIMG_ERR_INTERNAL;
  bool raster = false;
  uint32_t w = 0, h = 0;
  Bytes px;
  std::vector<GIMG_Diagnostic> diags;
};

Decoded decode_item(const GIMG_Doc * doc, size_t item, Mode mode) {
  Decoded out;
  Diags d;
  GIMG_Decode_Options o;
  gimg_decode_options_default(&o);
  o.strict = (mode == kStrictDiag || mode == kStrictNoDiag) ? 1 : 0;
  o.diagnostics = (mode == kDiag || mode == kStrictDiag) ? &d.d : nullptr;
  GIMG_Raster * r = nullptr;
  out.r = gimg_item_decode(gimg_doc_item(doc, item),
      mode == kNoOptions ? nullptr : &o, &r);
  out.diags = d.list();
  if (r) {
    out.raster = true;
    out.w = gimg_raster_width(r);
    out.h = gimg_raster_height(r);
    const size_t stride = gimg_raster_stride_bytes(r);
    const size_t row = static_cast<size_t>(out.w) * 4u;
    const uint8_t * p = static_cast<const uint8_t *>(gimg_raster_pixels(r));
    for (uint32_t y = 0; y < out.h; ++y) {
      out.px.insert(out.px.end(), p + y * stride, p + y * stride + row);
    }
    gimg_raster_destroy(r);
  }
  return out;
}

/** Decode @p item of a fresh load of @p file. */
Decoded decode(const Bytes & file, size_t item, Mode mode) {
  Loaded l;
  load(file, l);
  EXPECT_EQ(l.r, GIMG_OK);
  if (l.r != GIMG_OK) {
    return Decoded();
  }
  return decode_item(l.doc, item, mode);
}

struct Want {
  const char * codec;
  uint32_t item;
  uint32_t part;
  size_t offset;
  uint32_t id;
};

void expect_at(const GIMG_Diagnostic & d, const Want & w,
    GIMG_Diag_Severity sev) {
  ASSERT_NE(d.codec_name, nullptr);
  EXPECT_STREQ(d.codec_name, w.codec);
  EXPECT_EQ(d.severity, sev);
  EXPECT_EQ(d.item_index, w.item);
  EXPECT_EQ(d.part_index, w.part);
  EXPECT_EQ(d.offset, w.offset);
  EXPECT_EQ(d.chunk_or_tag_id, w.id);
  EXPECT_NE(d.recommended_action, nullptr);
}

/**
 * The four decodes of a damaged file.  @p expected_px, when given, is the
 * picture the recovery makes, stated independently of the decoder.
 */
void expect_recovery(const Bytes & file, size_t item, const Want & w,
    const Bytes * expected_px = nullptr) {
  const Decoded plain = decode(file, item, kNoOptions);
  ASSERT_EQ(plain.r, GIMG_OK) << "the recovery has to succeed by default";
  if (expected_px) {
    EXPECT_EQ(plain.px, *expected_px);
  }

  const Decoded diag = decode(file, item, kDiag);
  ASSERT_EQ(diag.r, GIMG_OK);
  EXPECT_EQ(diag.px, plain.px) << "diagnostics must not change the pixels";
  ASSERT_EQ(diag.diags.size(), 1u);
  expect_at(diag.diags[0], w, GIMG_DIAG_WARNING);

  const Decoded quiet = decode(file, item, kOptionsNoDiag);
  ASSERT_EQ(quiet.r, GIMG_OK);
  EXPECT_EQ(quiet.px, plain.px);

  const Decoded strict = decode(file, item, kStrictDiag);
  EXPECT_EQ(strict.r, GIMG_ERR_CORRUPT);
  EXPECT_FALSE(strict.raster);
  ASSERT_EQ(strict.diags.size(), 1u);
  expect_at(strict.diags[0], w, GIMG_DIAG_ERROR);

  const Decoded strict_quiet = decode(file, item, kStrictNoDiag);
  EXPECT_EQ(strict_quiet.r, GIMG_ERR_CORRUPT);
  EXPECT_FALSE(strict_quiet.raster);
}

/** The undamaged twin: decodes, strict too, with nothing to report. */
void expect_clean(const Bytes & file, size_t item,
    const Bytes * expected_px = nullptr) {
  Loaded l;
  load(file, l);
  ASSERT_EQ(l.r, GIMG_OK);
  EXPECT_TRUE(l.diags.empty());
  const Decoded diag = decode_item(l.doc, item, kDiag);
  ASSERT_EQ(diag.r, GIMG_OK);
  EXPECT_TRUE(diag.diags.empty());
  if (expected_px) {
    EXPECT_EQ(diag.px, *expected_px);
  }
  const Decoded strict = decode_item(l.doc, item, kStrictDiag);
  EXPECT_EQ(strict.r, GIMG_OK);
  EXPECT_TRUE(strict.diags.empty());
}

/** Exactly one load diagnostic, a warning at @p w. */
void expect_load_warning(const Loaded & l, const Want & w) {
  ASSERT_EQ(l.r, GIMG_OK);
  ASSERT_EQ(l.diags.size(), 1u);
  expect_at(l.diags[0], w, GIMG_DIAG_WARNING);
}

Bytes rgba(std::initializer_list<uint8_t> v) { return Bytes(v); }

// ---------------------------------------------------------------------------
// BMP
// ---------------------------------------------------------------------------

/** BITMAPFILEHEADER + BITMAPINFOHEADER for an image whose palette (4 bytes an
 * entry) and data follow.  Height positive: rows bottom-up. */
Bytes bmp_file(uint32_t w, uint32_t h, uint16_t bpp, uint32_t compression,
    const Bytes & palette, const Bytes & data, uint32_t clr_used = 0) {
  Bytes b = {'B', 'M'};
  const uint32_t off = 14u + 40u + static_cast<uint32_t>(palette.size());
  le(b, off + static_cast<uint32_t>(data.size()), 4);
  le(b, 0, 4);
  le(b, off, 4);
  le(b, 40, 4);
  le(b, w, 4);
  le(b, h, 4);
  le(b, 1, 2);
  le(b, bpp, 2);
  le(b, compression, 4);
  le(b, static_cast<uint32_t>(data.size()), 4);
  le(b, 2835, 4);
  le(b, 2835, 4);
  le(b, clr_used, 4);
  le(b, 0, 4);
  append(b, palette);
  append(b, data);
  return b;
}

/** Entry 0 black, entry 1 (10, 20, 30); stored BGR0. */
Bytes two_colours() { return {0, 0, 0, 0, 30, 20, 10, 0}; }

constexpr uint32_t kRle8 = 1u;

TEST(DecodeDiagBmp, RleThatEndsWithoutEndOfBitmapLeavesTheRestTransparent) {
  // 2x2 RLE8: the bottom row is two pixels of entry 1, then an end of line,
  // and then the data stops - no row 1, no end-of-bitmap.
  const Bytes data = {0x02, 0x01, 0x00, 0x00};
  const Bytes file = bmp_file(2, 2, 8, kRle8, two_colours(), data, 2);
  // Top row never reached (transparent); bottom row entry 1, opaque.
  const Bytes px = rgba({0, 0, 0, 0, 0, 0, 0, 0, 10, 20, 30, 255, 10, 20, 30,
      255});
  expect_recovery(
      file, 0, {"bmp", 0u, GIMG_DIAG_NO_INDEX, file.size(), 0u}, &px);

  // An end-of-bitmap says the rest is meant to be empty: same picture.
  Bytes ended = data;
  ended.push_back(0x00);
  ended.push_back(0x01);
  expect_clean(bmp_file(2, 2, 8, kRle8, two_colours(), ended, 2), 0, &px);
}

// A run that overhangs its row is what encoders write (an RLE4 run counts
// pixels in pairs), so it is clipped and is not a recovery: nothing is
// reported, and strict decodes it.
TEST(DecodeDiagBmp, RleRunPastTheEdgeIsClippedAndNotReported) {
  // 2x1: a run of three where the row holds two.
  const Bytes data = {0x03, 0x01, 0x00, 0x01};
  const Bytes file = bmp_file(2, 1, 8, kRle8, two_colours(), data, 2);
  const Bytes px = rgba({10, 20, 30, 255, 10, 20, 30, 255});
  expect_clean(file, 0, &px);
}

/** An OS/2 bitmap array of the given BM files, each entry's bfOffBits
 * restated from the start of the container. */
Bytes bmp_array(const std::vector<Bytes> & files) {
  Bytes out;
  for (size_t i = 0; i < files.size(); ++i) {
    const size_t start = out.size();
    const size_t next = start + 14u + files[i].size();
    out.push_back('B');
    out.push_back('A');
    le(out, 14, 4); // cbSize
    le(out, i + 1 < files.size() ? static_cast<uint32_t>(next) : 0u, 4);
    le(out, 0, 4); // cxScreen, cyScreen
    Bytes f = files[i];
    put_le(f, 10, get_le(f, 10, 4) + static_cast<uint32_t>(start + 14u), 4);
    append(out, f);
  }
  return out;
}

TEST(DecodeDiagBmp, AnArrayEntryIsReportedAsItsOwnItemAtItsPlaceInTheFile) {
  const Bytes good = bmp_file(2, 1, 8, kRle8, two_colours(),
      {0x02, 0x01, 0x00, 0x01}, 2);
  const Bytes cut = bmp_file(2, 1, 8, kRle8, two_colours(), {0x02, 0x01}, 2);
  const Bytes file = bmp_array({good, cut});
  const Bytes px = rgba({10, 20, 30, 255, 10, 20, 30, 255});
  expect_recovery(
      file, 1, {"bmp", 1u, GIMG_DIAG_NO_INDEX, file.size(), 0u}, &px);
  expect_clean(file, 0, &px);
}

TEST(DecodeDiagBmp, AnOversizedPaletteCountIsReportedAtLoad) {
  // 1 bpp can index two entries; biClrUsed says three.
  Bytes palette = two_colours();
  le(palette, 0x00FF00FFu, 4);
  const Bytes file =
      bmp_file(2, 1, 1, 0u, palette, {0x40, 0x00, 0x00, 0x00}, 3);
  Loaded l;
  load(file, l);
  expect_load_warning(l, {"bmp", 0u, GIMG_DIAG_NO_INDEX, 14u, 0u});
  const Decoded d = decode_item(l.doc, 0, kStrictDiag);
  EXPECT_EQ(d.r, GIMG_OK) << "strict is a decode option; a load recovery "
                             "does not make the decode fail";
  EXPECT_EQ(d.px, rgba({0, 0, 0, 255, 10, 20, 30, 255}));
}

/** BITMAPV5HEADER image, 1x1 24-bit, with cs_type and the profile fields. */
Bytes bmp_v5(uint32_t cs_type, uint32_t profile_offset, uint32_t profile_size,
    const Bytes & tail = Bytes()) {
  Bytes b = {'B', 'M'};
  const uint32_t off = 14u + 124u;
  const Bytes data = {1, 2, 3, 0};
  le(b, off + 4u + static_cast<uint32_t>(tail.size()), 4);
  le(b, 0, 4);
  le(b, off, 4);
  le(b, 124, 4);
  le(b, 1, 4);
  le(b, 1, 4);
  le(b, 1, 2);
  le(b, 24, 2);
  le(b, 0, 4);
  le(b, 4, 4);
  le(b, 2835, 4);
  le(b, 2835, 4);
  le(b, 0, 4);
  le(b, 0, 4);
  for (int i = 0; i < 4; ++i) {
    le(b, 0, 4); // masks
  }
  le(b, cs_type, 4);
  for (int i = 0; i < 12; ++i) {
    le(b, 0, 4); // endpoints and gammas
  }
  le(b, 4, 4); // intent: LCS_GM_IMAGES
  le(b, profile_offset, 4);
  le(b, profile_size, 4);
  le(b, 0, 4);
  append(b, data);
  append(b, tail);
  return b;
}

constexpr uint32_t kProfileEmbedded = 0x4D424544u; // 'MBED'
constexpr uint32_t kProfileLinked = 0x4C494E4Bu;   // 'LINK'

TEST(DecodeDiagBmp, AnEmbeddedProfileOutsideTheFileIsReportedAtLoad) {
  const Bytes file = bmp_v5(kProfileEmbedded, 1000u, 100u);
  Loaded l;
  load(file, l);
  expect_load_warning(l, {"bmp", 0u, GIMG_DIAG_NO_INDEX, 14u + 1000u, 0u});
}

TEST(DecodeDiagBmp, AnEmptyLinkedProfilePathIsReportedAtLoad) {
  // The path the header names sits after the pixels and is one NUL.
  const Bytes file = bmp_v5(kProfileLinked, 124u + 4u, 1u, {0});
  Loaded l;
  load(file, l);
  expect_load_warning(
      l, {"bmp", 0u, GIMG_DIAG_NO_INDEX, 14u + 124u + 4u, 0u});
}

const unsigned char kBigProfile[64] = {0};

GIMG_Result big_resolver(
    void *, const char *, const void ** out, size_t * out_size) {
  *out = kBigProfile;
  *out_size = sizeof(kBigProfile);
  return GIMG_OK;
}

TEST(DecodeDiagBmp, AResolvedProfileOverTheCapIsAWarningNotAnError) {
  // The load succeeds untagged, so this is a recovery: it used to be
  // reported as GIMG_DIAG_ERROR beside GIMG_OK.
  const Bytes file = bmp_v5(kProfileLinked, 124u + 4u, 2u, {'a', 0});
  GIMG_Limits limits;
  gimg_limits_default(&limits);
  limits.max_metadata_size = 16u;
  GIMG_Load_Options o;
  gimg_load_options_default(&o);
  o.limits = &limits;
  o.icc_resolver = big_resolver;
  Loaded l;
  load(file, l, &o);
  expect_load_warning(l, {"bmp", 0u, GIMG_DIAG_NO_INDEX, 0u, 0u});
}

/** OS/2 BITMAPCOREHEADER2 (64 bytes), 1x1, 1 bpp, Huffman 1D. */
Bytes bmp_huffman(uint8_t code) {
  Bytes b = {'B', 'M'};
  const uint32_t off = 14u + 64u + 8u;
  le(b, off + 1u, 4);
  le(b, 0, 4);
  le(b, off, 4);
  le(b, 64, 4);
  le(b, 1, 4);
  le(b, 1, 4);
  le(b, 1, 2);
  le(b, 1, 2);
  le(b, 3, 4); // Huffman 1D under an OS/2 2.x header
  le(b, 1, 4);
  while (b.size() < 14u + 64u) {
    b.push_back(0);
  }
  append(b, two_colours());
  b.push_back(code);
  return b;
}

TEST(DecodeDiagBmp, AHuffmanRunPastTheLineIsReportedAtLoad) {
  // 0111: a white run of two on a line one pixel wide.
  const Bytes file = bmp_huffman(0x70);
  Loaded l;
  load(file, l);
  expect_load_warning(l, {"bmp", 0u, GIMG_DIAG_NO_INDEX, 14u + 64u + 8u, 0u});
  EXPECT_EQ(decode_item(l.doc, 0, kDiag).px, rgba({0, 0, 0, 255}));
  // 000111: a white run of one, which fits.
  expect_clean(bmp_huffman(0x1C), 0, nullptr);
}

TEST(DecodeDiagBmp, AnEmbeddedStreamIsReportedAtItsPlaceInTheFile) {
  Bytes wrapper;
  ASSERT_TRUE(read_file(std::string(GIMG_TEST_DATA_ROOT) +
          "/bmp/bmp_4x4_embedded_jpeg.bmp",
      wrapper));
  // A restart marker between the JPEG's SOI and its first segment, which the
  // JPEG loader skips and reports.
  const size_t payload = get_le(wrapper, 10, 4);
  ASSERT_EQ(wrapper[payload], 0xFF);
  ASSERT_EQ(wrapper[payload + 1], 0xD8);
  wrapper.insert(wrapper.begin() + static_cast<long>(payload) + 2, {0xFF, 0xD0});
  put_le(wrapper, 2, static_cast<uint32_t>(wrapper.size()), 4);
  put_le(wrapper, 34, get_le(wrapper, 34, 4) + 2u, 4);
  Loaded l;
  load(wrapper, l);
  expect_load_warning(l, {"jpeg", 0u, GIMG_DIAG_NO_INDEX, payload + 2u, 0xD0u});
}

TEST(DecodeDiagBmp, ShortUncompressedPixelDataIsRefusedNotRecovered) {
  Bytes file = bmp_file(2, 2, 24, 0u, Bytes(), Bytes(16, 7));
  file.resize(file.size() - 3);
  Loaded l;
  load(file, l);
  EXPECT_EQ(l.r, GIMG_ERR_CORRUPT);
}

/** Every fixture that loads and decodes says nothing, except the ones whose
 * damage is the point. */
std::vector<std::string> list_dir(const std::string & dir, const char * ext) {
  std::vector<std::string> out;
  DIR * d = opendir(dir.c_str());
  if (!d) {
    return out;
  }
  while (struct dirent * e = readdir(d)) {
    const std::string n = e->d_name;
    if (n.size() > std::strlen(ext) &&
        n.compare(n.size() - std::strlen(ext), std::strlen(ext), ext) == 0) {
      out.push_back(n);
    }
  }
  closedir(d);
  std::sort(out.begin(), out.end());
  return out;
}

struct CorpusCount {
  int decoded = 0;
  std::vector<std::string> warned;
};

CorpusCount sweep_corpus(const std::string & dir, const char * ext) {
  CorpusCount c;
  for (const std::string & name : list_dir(dir, ext)) {
    Bytes f;
    if (!read_file(dir + "/" + name, f)) {
      continue;
    }
    Loaded l;
    load(f, l);
    if (l.r != GIMG_OK) {
      continue;
    }
    bool warned = !l.diags.empty();
    for (size_t i = 0; i < gimg_doc_item_count(l.doc); ++i) {
      const Decoded d = decode_item(l.doc, i, kDiag);
      if (d.r == GIMG_OK) {
        c.decoded++;
      }
      warned = warned || !d.diags.empty();
    }
    if (warned) {
      c.warned.push_back(name);
    }
  }
  return c;
}

TEST(DecodeDiagBmp, TheFixturesSayNothingUnlessDamaged) {
  const CorpusCount c =
      sweep_corpus(std::string(GIMG_TEST_DATA_ROOT) + "/bmp", ".bmp");
  EXPECT_GT(c.decoded, 30);
  // Fixtures made damaged on purpose, each for one of the recoveries above.
  // bmp_4x4_v5_icc.bmp's payload is not a profile (128 bytes, no tag table),
  // and the load leaves it out. bmp_4x4_v4_huge_gamma.bmp's gamma is the top
  // of the 16.16 field, past the 100 a transfer curve is applied with, and
  // the load leaves it out too.
  const std::vector<std::string> expected = {"bmp_4x1_oversize_palette.bmp",
      "bmp_4x4_v4_huge_gamma.bmp", "bmp_4x4_v5_icc.bmp",
      "bmp_4x4_v5_icc_past_eof.bmp"};
  std::string got;
  for (const std::string & n : c.warned) {
    got += n + " ";
  }
  EXPECT_EQ(c.warned, expected) << got;
}

// ---------------------------------------------------------------------------
// ICO
// ---------------------------------------------------------------------------

/** An icon of the given entries (bytes, directory width and height). */
struct IcoEntry {
  Bytes payload;
  uint8_t w, h;
  uint16_t bpp;
};

Bytes ico(const std::vector<IcoEntry> & entries) {
  Bytes b;
  le(b, 0, 2);
  le(b, 1, 2);
  le(b, static_cast<uint32_t>(entries.size()), 2);
  uint32_t off = 6u + 16u * static_cast<uint32_t>(entries.size());
  for (const IcoEntry & e : entries) {
    b.push_back(e.w);
    b.push_back(e.h);
    b.push_back(0);
    b.push_back(0);
    le(b, 1, 2);
    le(b, e.bpp, 2);
    le(b, static_cast<uint32_t>(e.payload.size()), 4);
    le(b, off, 4);
    off += static_cast<uint32_t>(e.payload.size());
  }
  for (const IcoEntry & e : entries) {
    append(b, e.payload);
  }
  return b;
}

/** A bare DIB header (height doubled for XOR + AND). */
Bytes dib_header(uint32_t w, uint32_t h, uint16_t bpp, uint32_t clr_used = 0) {
  Bytes b;
  le(b, 40, 4);
  le(b, w, 4);
  le(b, h * 2u, 4);
  le(b, 1, 2);
  le(b, bpp, 2);
  le(b, 0, 4);
  le(b, 0, 4);
  le(b, 0, 4);
  le(b, 0, 4);
  le(b, clr_used, 4);
  le(b, 0, 4);
  return b;
}

/** 2x2 24-bit XOR: bottom row (1,2,3)(4,5,6), top row (7,8,9)(10,11,12). */
Bytes xor24() {
  return {3, 2, 1, 6, 5, 4, 0, 0, 9, 8, 7, 12, 11, 10, 0, 0};
}

TEST(DecodeDiagIco, ADibWithNoAndMaskComesOutOpaque) {
  Bytes dib = dib_header(2, 2, 24);
  append(dib, xor24());
  const Bytes file = ico({{dib, 2, 2, 24}});
  const Bytes px = rgba({7, 8, 9, 255, 10, 11, 12, 255, 1, 2, 3, 255, 4, 5, 6,
      255});
  expect_recovery(file, 0,
      {"ico", 0u, GIMG_DIAG_NO_INDEX, 22u + dib.size(), 0u}, &px);
  Bytes masked = dib;
  append(masked, Bytes(8, 0));
  expect_clean(ico({{masked, 2, 2, 24}}), 0, &px);
}

TEST(DecodeDiagIco, AZeroAlphaWithNoMaskComesOutOpaque) {
  Bytes dib = dib_header(2, 2, 32);
  append(dib, {3, 2, 1, 0, 6, 5, 4, 0, 9, 8, 7, 0, 12, 11, 10, 0});
  const Bytes file = ico({{dib, 2, 2, 32}});
  const Bytes px = rgba({7, 8, 9, 255, 10, 11, 12, 255, 1, 2, 3, 255, 4, 5, 6,
      255});
  expect_recovery(file, 0,
      {"ico", 0u, GIMG_DIAG_NO_INDEX, 22u + dib.size(), 0u}, &px);
  // With a complete mask of zeros the same picture is what the mask says.
  Bytes masked = dib;
  append(masked, Bytes(8, 0));
  expect_clean(ico({{masked, 2, 2, 32}}), 0, &px);
}

TEST(DecodeDiagIco, APayloadsOwnLoadRecoveryIsTheDecodesAndStrictRefusesIt) {
  // Entry 1 is a 1-bit DIB whose biClrUsed names three entries; the BMP
  // load that reads it inside the decode reports the clamp.
  Bytes good = dib_header(2, 2, 24);
  append(good, xor24());
  append(good, Bytes(8, 0));
  Bytes odd = dib_header(2, 2, 1, 3);
  append(odd, two_colours());
  le(odd, 0x00FF00FFu, 4);
  append(odd, {0x40, 0, 0, 0, 0x80, 0, 0, 0}); // XOR rows
  append(odd, Bytes(8, 0));                    // AND rows
  const Bytes file = ico({{good, 2, 2, 24}, {odd, 2, 2, 1}});
  const size_t entry1 = 6u + 32u + good.size();
  const Bytes px = rgba({10, 20, 30, 255, 0, 0, 0, 255, 0, 0, 0, 255, 10, 20,
      30, 255});
  expect_recovery(file, 1, {"bmp", 1u, GIMG_DIAG_NO_INDEX, entry1, 0u}, &px);
  expect_clean(file, 0, nullptr);
}

TEST(DecodeDiagIco, ADirectoryThatDisagreesNamesItsEntry) {
  Bytes masked = dib_header(2, 2, 24);
  append(masked, xor24());
  append(masked, Bytes(8, 0));
  Bytes fine = masked;
  const Bytes file = ico({{fine, 2, 2, 24}, {masked, 3, 2, 24}});
  Loaded l;
  load(file, l);
  expect_load_warning(l,
      {"ico", 1u, GIMG_DIAG_NO_INDEX, 6u + 32u + fine.size(), 0u});
}

// ---------------------------------------------------------------------------
// WebP
// ---------------------------------------------------------------------------

constexpr uint32_t kW = 8;
constexpr uint32_t kH = 6;

Bytes save_webp(const GIMG_Doc * doc, uint8_t compress) {
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Options opts;
  gimg_save_options_default(&opts);
  opts.webp_lossless = compress;
  GIMG_Save_Report rep;
  gimg_save_report_default(&rep);
  EXPECT_EQ(gimg_doc_save(doc, out, "webp", &opts, &rep), GIMG_OK);
  const void * b = nullptr;
  size_t n = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &b, &n));
  Bytes file(
      static_cast<const uint8_t *>(b), static_cast<const uint8_t *>(b) + n);
  gimg_stream_destroy(out);
  return file;
}

GIMG_Raster * picture(uint32_t seed, uint32_t w = kW, uint32_t h = kH) {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create(
                w, h, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0, &r),
      GIMG_OK);
  uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r));
  const size_t stride = gimg_raster_stride_bytes(r);
  for (uint32_t y = 0; y < h; ++y) {
    for (uint32_t x = 0; x < w; ++x) {
      uint8_t * p = px + y * stride + x * 4u;
      p[0] = static_cast<uint8_t>(seed * 40u + x * 9u);
      p[1] = static_cast<uint8_t>(y * 30u + seed * 7u);
      p[2] = static_cast<uint8_t>(200u - x * 5u - y);
      p[3] = 255u;
    }
  }
  return r;
}

/** The payload of the first chunk named @p fourcc in a RIFF file. */
Bytes chunk_payload(const Bytes & file, const char * fourcc) {
  size_t pos = 12;
  while (pos + 8 <= file.size()) {
    const uint32_t size = get_le(file, pos + 4, 4);
    if (std::memcmp(&file[pos], fourcc, 4) == 0) {
      return Bytes(file.begin() + static_cast<long>(pos) + 8,
          file.begin() + static_cast<long>(pos + 8 + size));
    }
    pos += 8 + size + (size & 1u);
  }
  return Bytes();
}

/** A still picture saved through the library, as its bitstream payload:
 * VP8L for GIMG_WEBP_COMPRESS_LOSSLESS (0), VP8 for ..._LOSSY (1). */
Bytes bitstream(uint32_t seed, uint8_t compress) {
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_create(&doc), GIMG_OK);
  EXPECT_EQ(gimg_doc_set_item_count(doc, 1), GIMG_OK);
  EXPECT_EQ(GIMG_OK,
      gimg_item_set_raster(gimg_doc_item(doc, 0), picture(seed)));
  const Bytes file = save_webp(doc, compress);
  gimg_doc_destroy(doc);
  return chunk_payload(file, compress ? "VP8 " : "VP8L");
}

void put_chunk(Bytes & out, const char * fourcc, const Bytes & payload) {
  out.insert(out.end(), fourcc, fourcc + 4);
  le(out, static_cast<uint32_t>(payload.size()), 4);
  append(out, payload);
  if (payload.size() & 1u) {
    out.push_back(0);
  }
}

/** RIFF around @p body (which starts with "WEBP"). */
Bytes riff(const Bytes & body) {
  Bytes f = {'R', 'I', 'F', 'F'};
  le(f, static_cast<uint32_t>(body.size()), 4);
  append(f, body);
  return f;
}

struct Frame {
  Bytes alph;
  const char * kind; ///< "VP8 " or "VP8L"
  Bytes bits;
  uint32_t duration_ms;
  /** The ALPH after the bitstream, out of the order RFC 9649 section 2.7
   * requires, rather than before it. */
  bool alph_after = false;
};

/** An animation of full-canvas frames that replace the canvas. Records where
 * each ANMF chunk and each frame's bitstream payload landed. */
Bytes animation(const std::vector<Frame> & frames,
    std::vector<size_t> * anmf_at = nullptr,
    std::vector<size_t> * alph_at = nullptr,
    std::vector<size_t> * bits_at = nullptr) {
  Bytes body = {'W', 'E', 'B', 'P'};
  Bytes vp8x;
  vp8x.push_back(0x02 | 0x10);
  le(vp8x, 0, 3);
  le(vp8x, kW - 1, 3);
  le(vp8x, kH - 1, 3);
  put_chunk(body, "VP8X", vp8x);
  Bytes anim;
  le(anim, 0, 4);
  le(anim, 0, 2);
  put_chunk(body, "ANIM", anim);
  for (const Frame & f : frames) {
    Bytes anmf;
    le(anmf, 0, 3);
    le(anmf, 0, 3);
    le(anmf, kW - 1, 3);
    le(anmf, kH - 1, 3);
    le(anmf, f.duration_ms, 3);
    anmf.push_back(0x02); // do not blend
    const size_t anmf_pos = 12u + body.size() - 4u;
    if (anmf_at) {
      anmf_at->push_back(anmf_pos);
    }
    if (!f.alph.empty() && !f.alph_after) {
      if (alph_at) {
        alph_at->push_back(anmf_pos + 8u + anmf.size());
      }
      put_chunk(anmf, "ALPH", f.alph);
    }
    if (bits_at) {
      bits_at->push_back(anmf_pos + 8u + anmf.size() + 8u);
    }
    put_chunk(anmf, f.kind, f.bits);
    if (!f.alph.empty() && f.alph_after) {
      if (alph_at) {
        alph_at->push_back(anmf_pos + 8u + anmf.size());
      }
      put_chunk(anmf, "ALPH", f.alph);
    }
    put_chunk(body, "ANMF", anmf);
  }
  return riff(body);
}

constexpr uint32_t kAnmf = 0x414E4D46u;
constexpr uint32_t kAlph = 0x414C5048u;
constexpr uint32_t kVp8l = 0x5650384Cu;
constexpr uint32_t kVp8 = 0x56503820u;

TEST(DecodeDiagWebp, AFrameDurationOverTheItemsRangeIsClampedAndReported) {
  const Bytes a = bitstream(1, 0), b = bitstream(2, 0), c = bitstream(3, 0);
  std::vector<size_t> at;
  const Bytes file = animation(
      {{{}, "VP8L", a, 100}, {{}, "VP8L", b, 70000}, {{}, "VP8L", c, 100}},
      &at);
  Loaded l;
  load(file, l);
  expect_load_warning(l, {"webp", 1u, GIMG_DIAG_NO_INDEX, at[1], kAnmf});
  uint16_t num = 0, den = 0;
  ASSERT_EQ(GIMG_OK,
      gimg_item_frame_delay(gimg_doc_item(l.doc, 1), &num, &den));
  EXPECT_EQ(num, 65535u);
  EXPECT_EQ(den, 1000u);
  Loaded fine;
  load(animation({{{}, "VP8L", a, 100}, {{}, "VP8L", b, 65535},
           {{}, "VP8L", c, 100}}),
      fine);
  ASSERT_EQ(fine.r, GIMG_OK);
  EXPECT_TRUE(fine.diags.empty());
}

/** An uncompressed ALPH of all zeros: a frame that used it would be fully
 * transparent. */
Bytes clear_alph() {
  Bytes a = {0};
  a.resize(1u + kW * kH, 0);
  return a;
}

/** A strict load of @p file: the result and its diagnostics. */
void load_strict(const Bytes & file, Loaded & out) {
  GIMG_Load_Options o = GIMG_LOAD_OPTIONS_INIT;
  o.strict = 1;
  load(file, out, &o);
}

/**
 * RFC 9649 section 2.7.1.2 says only that a frame containing VP8L "SHOULD
 * NOT" contain an ALPH, because VP8L carries its own alpha. So a frame that
 * has one where an ALPH stands - before the bitstream - is valid: the ALPH
 * is ignored (it used to be applied, and made the frame transparent), and
 * nothing is reported, strict or not (it used to be reported as damage).
 */
TEST(DecodeDiagWebp, AnAlphBeforeVp8lInAFrameIsIgnoredAndNotReported) {
  const Bytes bits = bitstream(4, 0);
  const Bytes with = animation(
      {{clear_alph(), "VP8L", bits, 100}, {{}, "VP8L", bits, 100}});
  const Bytes without =
      animation({{{}, "VP8L", bits, 100}, {{}, "VP8L", bits, 100}});
  Loaded l;
  load(with, l);
  ASSERT_EQ(l.r, GIMG_OK);
  EXPECT_TRUE(l.diags.empty());
  const Decoded got = decode_item(l.doc, 0, kStrictDiag);
  ASSERT_EQ(got.r, GIMG_OK);
  EXPECT_TRUE(got.diags.empty());
  const Decoded want = decode(without, 0, kNoOptions);
  ASSERT_EQ(want.r, GIMG_OK);
  EXPECT_EQ(got.px, want.px);
  EXPECT_EQ(got.px[3], 255u);
  Loaded strict;
  load_strict(with, strict);
  EXPECT_EQ(strict.r, GIMG_OK);
  EXPECT_TRUE(strict.diags.empty());
  // The control: the same frames without the ALPH, the same answers.
  Loaded control;
  load_strict(without, control);
  EXPECT_EQ(control.r, GIMG_OK);
  EXPECT_TRUE(control.diags.empty());
}

/** After the bitstream an ALPH is out of the order section 2.7 requires:
 * still ignored, and reported as damage, which a strict load refuses. */
TEST(DecodeDiagWebp, AnAlphAfterVp8lInAFrameIsIgnoredAndReportedAsDamage) {
  const Bytes bits = bitstream(4, 0);
  std::vector<size_t> alph_at;
  Frame late = {clear_alph(), "VP8L", bits, 100};
  late.alph_after = true;
  const Bytes file =
      animation({late, {{}, "VP8L", bits, 100}}, nullptr, &alph_at);
  Loaded l;
  load(file, l);
  expect_load_warning(l, {"webp", 0u, GIMG_DIAG_NO_INDEX, alph_at[0], kAlph});
  ASSERT_EQ(l.diags.size(), 1u);
  EXPECT_EQ(l.diags[0].cause, GIMG_DIAG_CAUSE_DAMAGE);
  const Decoded got = decode_item(l.doc, 0, kDiag);
  ASSERT_EQ(got.r, GIMG_OK);
  EXPECT_EQ(got.px,
      decode(animation({{{}, "VP8L", bits, 100}, {{}, "VP8L", bits, 100}}), 0,
          kNoOptions)
          .px);
  Loaded strict;
  load_strict(file, strict);
  EXPECT_EQ(strict.r, GIMG_ERR_CORRUPT);
  ASSERT_EQ(strict.diags.size(), 1u);
  expect_at(strict.diags[0], {"webp", 0u, GIMG_DIAG_NO_INDEX, alph_at[0], kAlph},
      GIMG_DIAG_ERROR);
}

/** VP8X (with the alpha flag) at offset 12, for a still image of kW x kH. */
Bytes still_vp8x() {
  Bytes vp8x;
  vp8x.push_back(0x10);
  le(vp8x, 0, 3);
  le(vp8x, kW - 1, 3);
  le(vp8x, kH - 1, 3);
  return vp8x;
}

/**
 * The still image: VP8X, an ALPH, then VP8L is a valid file (SHOULD NOT), and
 * its ALPH is ignored without a report, strict or not. dwebp 1.5.0 and
 * image-rs read such a file exactly as they read it without the ALPH
 * (measured as black boxes, 2026-11-30).
 */
TEST(DecodeDiagWebp, AStillImagesAlphBeforeVp8lIsIgnoredAndNotReported) {
  const Bytes bits = bitstream(5, 0);
  Bytes body = {'W', 'E', 'B', 'P'};
  put_chunk(body, "VP8X", still_vp8x());
  put_chunk(body, "ALPH", clear_alph());
  put_chunk(body, "VP8L", bits);
  Bytes control = {'W', 'E', 'B', 'P'};
  put_chunk(control, "VP8X", still_vp8x());
  put_chunk(control, "VP8L", bits);
  for (const Bytes * f : {&body, &control}) {
    SCOPED_TRACE(f == &body ? "with the ALPH" : "the control");
    Loaded l;
    load(riff(*f), l);
    ASSERT_EQ(l.r, GIMG_OK);
    EXPECT_TRUE(l.diags.empty());
    Loaded strict;
    load_strict(riff(*f), strict);
    ASSERT_EQ(strict.r, GIMG_OK);
    EXPECT_TRUE(strict.diags.empty());
    const Decoded d = decode_item(strict.doc, 0, kStrictDiag);
    ASSERT_EQ(d.r, GIMG_OK);
    EXPECT_EQ(d.px, decode(riff(control), 0, kNoOptions).px);
    EXPECT_EQ(d.px[3], 255u);
  }
}

/**
 * Where an ALPH may not stand beside a VP8L it is still ignored, and is
 * damage: in a file without VP8X (the simple format has none; dwebp and
 * image-rs refuse such a file) and after the bitstream.
 */
TEST(DecodeDiagWebp, AStillImagesMisplacedAlphBesideVp8lIsReportedAsDamage) {
  const Bytes bits = bitstream(5, 0);
  Bytes simple = {'W', 'E', 'B', 'P'};
  put_chunk(simple, "ALPH", clear_alph());
  put_chunk(simple, "VP8L", bits);
  Bytes after = {'W', 'E', 'B', 'P'};
  put_chunk(after, "VP8X", still_vp8x());
  put_chunk(after, "VP8L", bits);
  const size_t after_at = 12u + after.size() - 4u;
  put_chunk(after, "ALPH", clear_alph());
  Bytes control = {'W', 'E', 'B', 'P'};
  put_chunk(control, "VP8X", still_vp8x());
  put_chunk(control, "VP8L", bits);
  const std::pair<const Bytes *, size_t> cases[] = {
      {&simple, 12u}, {&after, after_at}};
  for (const auto & c : cases) {
    SCOPED_TRACE(c.first == &simple ? "without VP8X" : "after the VP8L");
    Loaded l;
    load(riff(*c.first), l);
    expect_load_warning(l, {"webp", 0u, GIMG_DIAG_NO_INDEX, c.second, kAlph});
    ASSERT_EQ(l.diags.size(), 1u);
    EXPECT_EQ(l.diags[0].cause, GIMG_DIAG_CAUSE_DAMAGE);
    const Decoded d = decode_item(l.doc, 0, kStrictDiag);
    EXPECT_EQ(d.r, GIMG_OK);
    EXPECT_EQ(d.px, decode(riff(control), 0, kNoOptions).px);
    Loaded strict;
    load_strict(riff(*c.first), strict);
    EXPECT_EQ(strict.r, GIMG_ERR_CORRUPT);
    ASSERT_EQ(strict.diags.size(), 1u);
    expect_at(strict.diags[0],
        {"webp", 0u, GIMG_DIAG_NO_INDEX, c.second, kAlph}, GIMG_DIAG_ERROR);
  }
}

/** An uncompressed ALPH whose every sample differs, so a picture that used
 * it shows it. */
Bytes ramp_alph() {
  Bytes a = {0};
  for (uint32_t i = 0; i < kW * kH; i++) {
    a.push_back(static_cast<uint8_t>(i * 5u + 3u));
  }
  return a;
}

/** Whether @p d says the late ALPH was applied rather than ignored. */
bool said_applied(const GIMG_Diagnostic & d) {
  return d.recommended_action &&
      std::strstr(d.recommended_action, "was applied") != nullptr;
}

/** A load of @p file with GIMG_Load_Options.webp_late_alph @p late and
 * strict @p strict. */
void load_late(const Bytes & file, Loaded & out, uint8_t late, bool strict) {
  GIMG_Load_Options o = GIMG_LOAD_OPTIONS_INIT;
  o.webp_late_alph = late;
  o.strict = strict ? 1u : 0u;
  load(file, out, &o);
}

/**
 * RFC 9649 section 2.7 orders the chunks of the extended format, ALPH before
 * the bitstream, as a MUST, and the simple format has no ALPH: an ALPH after
 * a VP8 bitstream is damage. dwebp 1.5.0 ignores it (the picture is opaque),
 * image-rs applies it to a still image whose VP8X declares alpha and ignores
 * it in the simple format and under a VP8X without the alpha flag, and
 * libwebp's demuxer refuses the first (measured as black boxes, 2026-11-30).
 * By default it is ignored and reported as damage, which a strict load
 * refuses; GIMG_WEBP_LATE_ALPH_APPLY applies it where image-rs does and
 * nowhere else, still reporting it. The controls: the same ALPH before the
 * VP8, applied and not reported, and the files without it.
 */
TEST(DecodeDiagWebp, AStillImagesAlphAfterVp8IsDamageIgnoredUnlessAsked) {
  const Bytes bits = bitstream(6, 1);
  ASSERT_FALSE(bits.empty());
  Bytes vp8x_noflag = still_vp8x();
  vp8x_noflag[0] = 0x00;
  struct Case {
    const char * name;
    const Bytes * vp8x;   ///< nullptr: the simple format.
    bool image_rs_applies;
  };
  const Bytes flagged = still_vp8x();
  const Case cases[] = {{"VP8X with the alpha flag", &flagged, true},
      {"VP8X without the alpha flag", &vp8x_noflag, false},
      {"the simple format", nullptr, false}};
  // The valid order, whose picture the applied reading must give.
  Bytes before = {'W', 'E', 'B', 'P'};
  put_chunk(before, "VP8X", flagged);
  put_chunk(before, "ALPH", ramp_alph());
  put_chunk(before, "VP8 ", bits);
  Loaded valid;
  load_late(riff(before), valid, GIMG_WEBP_LATE_ALPH_IGNORE, true);
  ASSERT_EQ(valid.r, GIMG_OK);
  EXPECT_TRUE(valid.diags.empty());
  const Decoded applied = decode_item(valid.doc, 0, kStrictDiag);
  ASSERT_EQ(applied.r, GIMG_OK);
  ASSERT_EQ(applied.px.size(), static_cast<size_t>(kW) * kH * 4u);
  EXPECT_EQ(applied.px[3], ramp_alph()[1]);
  for (const Case & c : cases) {
    SCOPED_TRACE(c.name);
    Bytes body = {'W', 'E', 'B', 'P'};
    if (c.vp8x) {
      put_chunk(body, "VP8X", *c.vp8x);
    }
    put_chunk(body, "VP8 ", bits);
    Bytes control = body;
    const size_t alph_at = 12u + body.size() - 4u;
    put_chunk(body, "ALPH", ramp_alph());
    const Bytes file = riff(body);
    const Decoded opaque = decode(riff(control), 0, kNoOptions);
    ASSERT_EQ(opaque.r, GIMG_OK);
    ASSERT_EQ(opaque.px.size(), applied.px.size());
    EXPECT_EQ(opaque.px[3], 255u);
    for (const uint8_t late :
        {(uint8_t)GIMG_WEBP_LATE_ALPH_IGNORE, (uint8_t)GIMG_WEBP_LATE_ALPH_APPLY}) {
      SCOPED_TRACE(late == GIMG_WEBP_LATE_ALPH_APPLY ? "asked to apply"
                                                     : "the default");
      const bool applies = late == GIMG_WEBP_LATE_ALPH_APPLY && c.image_rs_applies;
      Loaded l;
      load_late(file, l, late, false);
      ASSERT_EQ(l.r, GIMG_OK);
      expect_load_warning(l, {"webp", 0u, GIMG_DIAG_NO_INDEX, alph_at, kAlph});
      ASSERT_EQ(l.diags.size(), 1u);
      EXPECT_EQ(l.diags[0].cause, GIMG_DIAG_CAUSE_DAMAGE);
      EXPECT_EQ(said_applied(l.diags[0]), applies);
      const Decoded d = decode_item(l.doc, 0, kStrictDiag);
      ASSERT_EQ(d.r, GIMG_OK);
      EXPECT_EQ(d.px, applies ? applied.px : opaque.px);
      Loaded strict;
      load_late(file, strict, late, true);
      EXPECT_EQ(strict.r, GIMG_ERR_CORRUPT);
      ASSERT_EQ(strict.diags.size(), 1u);
      expect_at(strict.diags[0],
          {"webp", 0u, GIMG_DIAG_NO_INDEX, alph_at, kAlph}, GIMG_DIAG_ERROR);
    }
    Loaded clean;
    load_late(riff(control), clean, GIMG_WEBP_LATE_ALPH_APPLY, true);
    EXPECT_EQ(clean.r, GIMG_OK);
    EXPECT_TRUE(clean.diags.empty());
  }
}

/**
 * The simple format (RFC 9649 section 2.5) is one VP8 chunk; ALPH belongs to
 * the extended format, whose VP8X says the file has alpha. So an ALPH before
 * the VP8 of a file without VP8X is damage too, and every reference refuses
 * the file (dwebp 1.5.0, libwebp's demuxer behind Pillow 11.1, image-rs;
 * measured as black boxes, 2026-11-30). A refusal is no other reading: it is
 * ignored under either value of webp_late_alph, the picture is the VP8's
 * alone, and it is reported as damage, which a strict load refuses. The
 * control: the same ALPH and VP8 under a VP8X with the alpha flag, applied and
 * not reported.
 */
TEST(DecodeDiagWebp, AnAlphInTheSimpleFormatIsDamageAndIgnored) {
  const Bytes bits = bitstream(6, 1);
  ASSERT_FALSE(bits.empty());
  Bytes body = {'W', 'E', 'B', 'P'};
  put_chunk(body, "ALPH", ramp_alph());
  put_chunk(body, "VP8 ", bits);
  const Bytes file = riff(body);
  Bytes control = {'W', 'E', 'B', 'P'};
  put_chunk(control, "VP8 ", bits);
  const Decoded opaque = decode(riff(control), 0, kNoOptions);
  ASSERT_EQ(opaque.r, GIMG_OK);
  ASSERT_EQ(opaque.px.size(), static_cast<size_t>(kW) * kH * 4u);
  for (size_t i = 3; i < opaque.px.size(); i += 4) {
    ASSERT_EQ(opaque.px[i], 255u) << "pixel " << i / 4u;
  }
  Bytes extended = {'W', 'E', 'B', 'P'};
  put_chunk(extended, "VP8X", still_vp8x());
  put_chunk(extended, "ALPH", ramp_alph());
  put_chunk(extended, "VP8 ", bits);
  Loaded valid;
  load_late(riff(extended), valid, GIMG_WEBP_LATE_ALPH_IGNORE, true);
  ASSERT_EQ(valid.r, GIMG_OK);
  EXPECT_TRUE(valid.diags.empty());
  const Decoded applied = decode_item(valid.doc, 0, kStrictDiag);
  ASSERT_EQ(applied.r, GIMG_OK);
  ASSERT_EQ(applied.px.size(), opaque.px.size());
  EXPECT_NE(applied.px, opaque.px);
  for (const uint8_t late :
      {(uint8_t)GIMG_WEBP_LATE_ALPH_IGNORE, (uint8_t)GIMG_WEBP_LATE_ALPH_APPLY}) {
    SCOPED_TRACE(late == GIMG_WEBP_LATE_ALPH_APPLY ? "asked to apply late ones"
                                                   : "the default");
    Loaded l;
    load_late(file, l, late, false);
    ASSERT_EQ(l.r, GIMG_OK);
    ASSERT_EQ(l.diags.size(), 1u);
    expect_load_warning(l, {"webp", 0u, GIMG_DIAG_NO_INDEX, 12u, kAlph});
    EXPECT_EQ(l.diags[0].cause, GIMG_DIAG_CAUSE_DAMAGE);
    EXPECT_FALSE(said_applied(l.diags[0]));
    ASSERT_NE(l.diags[0].recommended_action, nullptr);
    EXPECT_NE(std::strstr(l.diags[0].recommended_action, "without VP8X"),
        nullptr);
    const Decoded d = decode_item(l.doc, 0, kStrictDiag);
    ASSERT_EQ(d.r, GIMG_OK);
    EXPECT_EQ(d.px, opaque.px);
    Loaded strict;
    load_late(file, strict, late, true);
    EXPECT_EQ(strict.r, GIMG_ERR_CORRUPT);
    ASSERT_EQ(strict.diags.size(), 1u);
    expect_at(strict.diags[0], {"webp", 0u, GIMG_DIAG_NO_INDEX, 12u, kAlph},
        GIMG_DIAG_ERROR);
  }
}

/** In a frame no reference that reads the file applies an ALPH after the VP8
 * (image-rs ignores it; libwebp's demuxer and webpmux refuse the file), so it
 * is ignored under either value of webp_late_alph, and reported as damage. */
TEST(DecodeDiagWebp, AnAlphAfterVp8InAFrameIsDamageAndIgnored) {
  const Bytes bits = bitstream(6, 1);
  ASSERT_FALSE(bits.empty());
  std::vector<size_t> alph_at;
  Frame late = {ramp_alph(), "VP8 ", bits, 100};
  late.alph_after = true;
  const Bytes file =
      animation({late, {{}, "VP8 ", bits, 100}}, nullptr, &alph_at);
  const Bytes without =
      animation({{{}, "VP8 ", bits, 100}, {{}, "VP8 ", bits, 100}});
  const Bytes before =
      animation({{ramp_alph(), "VP8 ", bits, 100}, {{}, "VP8 ", bits, 100}});
  const Decoded opaque = decode(without, 0, kNoOptions);
  ASSERT_EQ(opaque.r, GIMG_OK);
  for (const uint8_t mode :
      {(uint8_t)GIMG_WEBP_LATE_ALPH_IGNORE, (uint8_t)GIMG_WEBP_LATE_ALPH_APPLY}) {
    SCOPED_TRACE(mode == GIMG_WEBP_LATE_ALPH_APPLY ? "asked to apply"
                                                   : "the default");
    Loaded l;
    load_late(file, l, mode, false);
    ASSERT_EQ(l.r, GIMG_OK);
    ASSERT_FALSE(alph_at.empty());
    expect_load_warning(l, {"webp", 0u, GIMG_DIAG_NO_INDEX, alph_at[0], kAlph});
    ASSERT_EQ(l.diags.size(), 1u);
    EXPECT_EQ(l.diags[0].cause, GIMG_DIAG_CAUSE_DAMAGE);
    EXPECT_FALSE(said_applied(l.diags[0]));
    const Decoded got = decode_item(l.doc, 0, kDiag);
    ASSERT_EQ(got.r, GIMG_OK);
    EXPECT_EQ(got.px, opaque.px);
    Loaded strict;
    load_late(file, strict, mode, true);
    EXPECT_EQ(strict.r, GIMG_ERR_CORRUPT);
    ASSERT_EQ(strict.diags.size(), 1u);
    expect_at(strict.diags[0],
        {"webp", 0u, GIMG_DIAG_NO_INDEX, alph_at[0], kAlph}, GIMG_DIAG_ERROR);
  }
  // The control: before the VP8 the same ALPH is the frame's alpha, read in
  // silence and strict.
  Loaded valid;
  load_late(before, valid, GIMG_WEBP_LATE_ALPH_IGNORE, true);
  ASSERT_EQ(valid.r, GIMG_OK);
  EXPECT_TRUE(valid.diags.empty());
  const Decoded shown = decode_item(valid.doc, 0, kStrictDiag);
  ASSERT_EQ(shown.r, GIMG_OK);
  EXPECT_NE(shown.px, opaque.px) << "the control's ALPH was not applied";
}

TEST(DecodeDiagWebp, ASecondBitstreamIsIgnoredAndReported) {
  const Bytes first = bitstream(6, 0);
  Bytes body = {'W', 'E', 'B', 'P'};
  put_chunk(body, "VP8L", first);
  const size_t second = 12u + body.size() - 4u;
  put_chunk(body, "VP8L", bitstream(7, 0));
  Loaded l;
  load(riff(body), l);
  expect_load_warning(l, {"webp", 0u, GIMG_DIAG_NO_INDEX, second, kVp8l});
  Bytes alone = {'W', 'E', 'B', 'P'};
  put_chunk(alone, "VP8L", first);
  EXPECT_EQ(decode_item(l.doc, 0, kDiag).px,
      decode(riff(alone), 0, kNoOptions).px);
}

TEST(DecodeDiagWebp, BytesThatFormNoChunkAreReported) {
  Bytes body = {'W', 'E', 'B', 'P'};
  put_chunk(body, "VP8L", bitstream(8, 0));
  const size_t junk = 12u + body.size() - 4u;
  append(body, {1, 2, 3, 4});
  Loaded l;
  load(riff(body), l);
  expect_load_warning(l, {"webp", GIMG_DIAG_NO_INDEX, GIMG_DIAG_NO_INDEX,
      junk, 0u});
}

TEST(DecodeDiagWebp, AVp8lStreamCutInsideItsLastCopyIsRefused) {
  // A picture of repeats, which the encoder codes with backward references,
  // cut a byte at a time.  Each cut is refused or, where it removed only
  // padding, decodes to the same picture: never to a different one.
  GIMG_Raster * r = nullptr;
  ASSERT_EQ(gimg_raster_create(
                64, 4, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0, &r),
      GIMG_OK);
  uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r));
  const size_t stride = gimg_raster_stride_bytes(r);
  for (uint32_t y = 0; y < 4; ++y) {
    for (uint32_t x = 0; x < 64; ++x) {
      uint8_t * p = px + y * stride + x * 4u;
      const uint32_t k = (x % 5u) + y;
      p[0] = static_cast<uint8_t>(k * 50u);
      p[1] = static_cast<uint8_t>(255u - k * 31u);
      p[2] = static_cast<uint8_t>(k * 17u);
      p[3] = 255u;
    }
  }
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_create(&doc), GIMG_OK);
  ASSERT_EQ(gimg_doc_set_item_count(doc, 1), GIMG_OK);
  ASSERT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, 0), r));
  const Bytes bits = chunk_payload(save_webp(doc, 0), "VP8L");
  gimg_doc_destroy(doc);
  ASSERT_GT(bits.size(), 8u);
  Bytes whole_body = {'W', 'E', 'B', 'P'};
  put_chunk(whole_body, "VP8L", bits);
  const Decoded whole = decode(riff(whole_body), 0, kNoOptions);
  ASSERT_EQ(whole.r, GIMG_OK);
  int refused = 0;
  for (size_t cut = 1; cut + 5 < bits.size(); ++cut) {
    Bytes body = {'W', 'E', 'B', 'P'};
    put_chunk(body, "VP8L", Bytes(bits.begin(), bits.end() - static_cast<long>(cut)));
    GIMG_Stream * s = nullptr;
    const Bytes f = riff(body);
    ASSERT_EQ(gimg_stream_create_memory(f.data(), f.size(), &s), GIMG_OK);
    GIMG_Doc * d = nullptr;
    GIMG_Result lr = gimg_doc_load(s, nullptr, nullptr, &d);
    gimg_stream_destroy(s);
    if (lr != GIMG_OK) {
      refused++;
      continue;
    }
    const Decoded got = decode_item(d, 0, kDiag);
    gimg_doc_destroy(d);
    if (got.r != GIMG_OK) {
      refused++;
      EXPECT_EQ(got.r, GIMG_ERR_CORRUPT) << "cut " << cut;
      continue;
    }
    EXPECT_EQ(got.px, whole.px) << "cut " << cut
                                << " decoded to a different picture";
    EXPECT_TRUE(got.diags.empty());
  }
  EXPECT_GT(refused, 0);
}

/** @p file with the payload of its first "VP8 " chunk (at @p at) cut by
 * @p cut bytes, the chunk and RIFF sizes (and an enclosing ANMF's, when
 * @p anmf is not 0) restated. */
Bytes cut_vp8(const Bytes & file, size_t at, size_t cut, size_t anmf = 0) {
  Bytes f = file;
  const uint32_t size = get_le(f, at - 4, 4);
  const size_t end = at + size;
  const size_t padded = size & 1u ? end + 1 : end;
  const uint32_t nsize = size - static_cast<uint32_t>(cut);
  f.erase(f.begin() + static_cast<long>(end - cut),
      f.begin() + static_cast<long>(padded));
  if (nsize & 1u) {
    f.insert(f.begin() + static_cast<long>(at + nsize), 0);
  }
  const long delta = static_cast<long>(padded - at) -
      static_cast<long>(nsize + (nsize & 1u));
  put_le(f, at - 4, nsize, 4);
  if (anmf) {
    put_le(f, anmf + 4,
        static_cast<uint32_t>(static_cast<long>(get_le(f, anmf + 4, 4)) -
            delta),
        4);
  }
  put_le(f, 4, static_cast<uint32_t>(f.size() - 8u), 4);
  return f;
}

/**
 * The first cut of @p file's VP8 payload (at @p at, inside the ANMF at
 * @p anmf when that is not 0) that leaves a partition dry but within the
 * allowance: it decodes, with one warning.  A cut that decodes with nothing
 * to say removed only bytes the decoder never reads, and must give the
 * uncut picture.  Returns 0 when no cut does.
 */
size_t dry_cut(const Bytes & file, size_t item, size_t at, size_t anmf = 0) {
  const Decoded whole = decode(file, item, kNoOptions);
  EXPECT_EQ(whole.r, GIMG_OK);
  for (size_t cut = 1; cut <= 32; ++cut) {
    const Bytes f = cut_vp8(file, at, cut, anmf);
    const Decoded d = decode(f, item, kDiag);
    if (d.r != GIMG_OK) {
      EXPECT_EQ(d.r, GIMG_ERR_CORRUPT) << "cut " << cut;
      continue;
    }
    if (d.diags.empty()) {
      EXPECT_EQ(d.px, whole.px) << "cut " << cut;
      continue;
    }
    return cut;
  }
  return 0;
}

TEST(DecodeDiagWebp, AVp8PartitionThatRunsDryIsReported) {
  Bytes file;
  ASSERT_TRUE(
      read_file(std::string(GIMG_TEST_DATA_ROOT) + "/webp/simple_lossy.webp",
          file));
  size_t at = 12;
  while (std::memcmp(&file[at], "VP8 ", 4) != 0) {
    at += 8 + get_le(file, at + 4, 4) + (get_le(file, at + 4, 4) & 1u);
  }
  const size_t size = get_le(file, at + 4, 4);
  at += 8;
  expect_clean(file, 0, nullptr);
  const size_t cut = dry_cut(file, 0, at);
  ASSERT_GT(cut, 0u) << "no cut stayed within the allowance; the case is "
                        "not reached";
  // A single token partition, so the last one: partition 1, ending where the
  // cut payload does.
  expect_recovery(cut_vp8(file, at, cut), 0,
      {"webp", 0u, 1u, at + size - cut, kVp8}, nullptr);
}

TEST(DecodeDiagWebp, NoFixtureRunsDry) {
  // The evidence that a partition running dry is damage and not the ordinary
  // end of a sound stream: none of the files libwebp or this library wrote
  // asks for a byte past a partition.
  const CorpusCount c =
      sweep_corpus(std::string(GIMG_TEST_DATA_ROOT) + "/webp", ".webp");
  EXPECT_GT(c.decoded, 15);
  std::string got;
  for (const std::string & n : c.warned) {
    got += n + " ";
  }
  EXPECT_TRUE(c.warned.empty()) << got;
  for (uint32_t seed = 0; seed < 6; ++seed) {
    Bytes body = {'W', 'E', 'B', 'P'};
    put_chunk(body, "VP8 ", bitstream(seed, 1));
    expect_clean(riff(body), 0, nullptr);
  }
}

/** A lossy three-frame animation whose frame 0 runs dry, with where that
 * frame's bitstream ends; or none when no cut stays within the allowance. */
bool damaged_animation(Bytes & out, size_t & end) {
  const Bytes a = bitstream(1, 1), b = bitstream(2, 1), c = bitstream(3, 1);
  std::vector<size_t> anmf, bits;
  const Bytes file = animation(
      {{{}, "VP8 ", a, 100}, {{}, "VP8 ", b, 100}, {{}, "VP8 ", c, 100}},
      &anmf, nullptr, &bits);
  const size_t cut = dry_cut(file, 0, bits[0], anmf[0]);
  if (!cut) {
    return false;
  }
  out = cut_vp8(file, bits[0], cut, anmf[0]);
  end = bits[0] + a.size() - cut;
  return true;
}

TEST(DecodeDiagWebp, AnEarlierFramesRecoveryIsReportedWhetherReplayedOrCached) {
  Bytes file;
  size_t end = 0;
  ASSERT_TRUE(damaged_animation(file, end));
  const Want w = {"webp", 0u, 1u, end, kVp8};

  // Cold: frame 2 is drawn after frames 0 and 1.
  expect_recovery(file, 2, w, nullptr);

  // After frame 1 has been decoded, frame 2 starts from the cached canvas,
  // which carries frame 0's recovery with it.
  Loaded l;
  load(file, l);
  ASSERT_EQ(l.r, GIMG_OK);
  const Decoded one = decode_item(l.doc, 1, kDiag);
  ASSERT_EQ(one.r, GIMG_OK);
  ASSERT_EQ(one.diags.size(), 1u);
  expect_at(one.diags[0], w, GIMG_DIAG_WARNING);
  const Decoded cached = decode_item(l.doc, 2, kDiag);
  ASSERT_EQ(cached.r, GIMG_OK);
  ASSERT_EQ(cached.diags.size(), 1u);
  expect_at(cached.diags[0], w, GIMG_DIAG_WARNING);
  EXPECT_EQ(cached.px, decode(file, 2, kNoOptions).px);

  Loaded l2;
  load(file, l2);
  ASSERT_EQ(decode_item(l2.doc, 1, kNoOptions).r, GIMG_OK);
  const Decoded strict = decode_item(l2.doc, 2, kStrictDiag);
  EXPECT_EQ(strict.r, GIMG_ERR_CORRUPT);
  EXPECT_FALSE(strict.raster);
  ASSERT_EQ(strict.diags.size(), 1u);
  expect_at(strict.diags[0], w, GIMG_DIAG_ERROR);
  EXPECT_EQ(decode_item(l2.doc, 2, kStrictNoDiag).r, GIMG_ERR_CORRUPT);
}

} // namespace wbi_diag

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
