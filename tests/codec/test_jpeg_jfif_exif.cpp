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
 * A JPEG that holds both a JFIF APP0 and an Exif APP1, in either order.
 *
 * JFIF 1.02 puts its APP0 directly after SOI, and Exif 2.3 (4.5.4) puts its
 * APP1 directly after SOI, so a file holding both breaks one of the two
 * placement rules whichever comes first. The two specifications contradict
 * each other there, and the readings of other decoders decide: libjpeg-turbo's
 * djpeg, ExifTool (its -validate included), Pillow, ImageMagick and the two
 * second references read both orders the same - the same pixels, the JFIF
 * fields and the Exif fields, no warning and no validation complaint. So
 * neither order is damage: a strict load takes both and says nothing, each
 * file being a conforming file of the format whose segment comes first.
 *
 * Every file here is built by hand: SOI, the two segments in the order under
 * test, and the rest of a JPEG the library's own writer made, its APP0
 * removed.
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

#include "../../src/codec/jpeg/jpeg_internal.h"

namespace {

using Bytes = std::vector<uint8_t>;

/** A 16 x 16 gray JPEG from the library's writer, split into SOI and what
 * follows its APPn segments. */
struct Base {
  Bytes soi, rest;
};

Base base_jpeg() {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create(16, 16, &GIMG_PIXEL_GRAY8, GIMG_RASTER_OWNED,
                nullptr, 0, &r),
      GIMG_OK);
  memset(gimg_raster_pixels(r), 90, gimg_raster_stride_bytes(r) * 16u);
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_from_raster(r, &doc), GIMG_OK);
  gimg_raster_destroy(r);
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
  EXPECT_EQ(gimg_doc_save(doc, out, "jpeg", &o, nullptr), GIMG_OK);
  const void * data = nullptr;
  size_t size = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &data, &size));
  const Bytes b(static_cast<const uint8_t *>(data),
      static_cast<const uint8_t *>(data) + size);
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
  size_t at = 2;
  while (at + 4 <= b.size() && b[at] == 0xFF && b[at + 1] >= 0xE0 &&
         b[at + 1] <= 0xEF) {
    at += 2 + (((size_t)b[at + 2] << 8) | b[at + 3]);
  }
  Base out_base;
  out_base.soi.assign(b.begin(), b.begin() + 2);
  out_base.rest.assign(b.begin() + (long)at, b.end());
  return out_base;
}

/** A marker segment: FF, @p marker, the length, @p payload. */
Bytes seg(uint8_t marker, const Bytes & payload) {
  Bytes s = {0xFF, marker, (uint8_t)((payload.size() + 2) >> 8),
      (uint8_t)(payload.size() + 2)};
  s.insert(s.end(), payload.begin(), payload.end());
  return s;
}

/** SOI, @p segments in order, then the base's tables, frame and scan. */
Bytes file_of(const Base & base, const std::vector<Bytes> & segments) {
  Bytes f = base.soi;
  for (const Bytes & s : segments) {
    f.insert(f.end(), s.begin(), s.end());
  }
  f.insert(f.end(), base.rest.begin(), base.rest.end());
  return f;
}

/**
 * A JFIF 1.02 APP0: dots per inch @p xd by @p yd, and a thumbnail of
 * @p tw x @p th whose RGB is @p rgb (none when both are zero).
 */
Bytes jfif(uint16_t xd, uint16_t yd, uint8_t tw = 0, uint8_t th = 0,
    const Bytes & rgb = {}) {
  Bytes p = {'J', 'F', 'I', 'F', 0, 1, 2, 1, (uint8_t)(xd >> 8), (uint8_t)xd,
      (uint8_t)(yd >> 8), (uint8_t)yd, tw, th};
  p.insert(p.end(), rgb.begin(), rgb.end());
  return seg(0xE0, p);
}

void le16(Bytes & b, uint32_t v) {
  b.push_back((uint8_t)v);
  b.push_back((uint8_t)(v >> 8));
}
void le32(Bytes & b, uint32_t v) {
  le16(b, v & 0xFFFFu);
  le16(b, v >> 16);
}

const uint16_t SHORT = 3, LONG = 4, RATIONAL = 5;

/**
 * One TIFF directory entry. @p values are SHORTs, LONGs, or numerator and
 * denominator pairs for RATIONAL; a value of kBlob + n is replaced by the
 * offset of blob n.
 */
struct Entry {
  uint16_t tag, type;
  std::vector<uint32_t> values;
};
const uint32_t kBlob = 0xB10B0000u;

/**
 * A little-endian Exif APP1: "Exif\0\0", the TIFF header, IFD0 of @p ifd0,
 * IFD1 of @p ifd1 when it is not empty, then @p blobs. Each directory's
 * values that do not fit its entries follow it.
 */
Bytes exif(const std::vector<Entry> & ifd0, const std::vector<Entry> & ifd1,
    const std::vector<Bytes> & blobs = {}) {
  auto unit = [](uint16_t type) { return type == RATIONAL ? 8u : type == LONG ? 4u : 2u; };
  auto count = [](const Entry & e) {
    return (uint32_t)(e.type == RATIONAL ? e.values.size() / 2 : e.values.size());
  };
  auto dir_size = [&](const std::vector<Entry> & d) {
    uint32_t n = 2u + 12u * (uint32_t)d.size() + 4u;
    for (const Entry & e : d) {
      const uint32_t bytes = unit(e.type) * count(e);
      if (bytes > 4u) {
        n += bytes;
      }
    }
    return n;
  };
  const uint32_t ifd0_at = 8u;
  const uint32_t ifd1_at = ifd1.empty() ? 0u : ifd0_at + dir_size(ifd0);
  uint32_t blob_at = (ifd1.empty() ? ifd0_at + dir_size(ifd0)
                                   : ifd1_at + dir_size(ifd1));
  std::vector<uint32_t> blob_offsets;
  for (const Bytes & b : blobs) {
    blob_offsets.push_back(blob_at);
    blob_at += (uint32_t)b.size();
  }
  auto emit = [&](Bytes & t, const std::vector<Entry> & d, uint32_t at,
                  uint32_t next) {
    le16(t, (uint32_t)d.size());
    Bytes extra;
    uint32_t extra_at = at + 2u + 12u * (uint32_t)d.size() + 4u;
    for (const Entry & e : d) {
      Bytes v;
      for (uint32_t x : e.values) {
        if ((x & 0xFFFF0000u) == kBlob) {
          x = blob_offsets.at(x - kBlob);
        }
        if (e.type == SHORT) {
          le16(v, x);
        }
        else {
          le32(v, x);
        }
      }
      le16(t, e.tag);
      le16(t, e.type);
      le32(t, count(e));
      if (v.size() <= 4u) {
        v.resize(4u, 0);
        t.insert(t.end(), v.begin(), v.end());
      }
      else {
        le32(t, extra_at + (uint32_t)extra.size());
        extra.insert(extra.end(), v.begin(), v.end());
      }
    }
    le32(t, next);
    t.insert(t.end(), extra.begin(), extra.end());
  };
  Bytes t = {'I', 'I', 42, 0};
  le32(t, ifd0_at);
  emit(t, ifd0, ifd0_at, ifd1_at);
  if (!ifd1.empty()) {
    emit(t, ifd1, ifd1_at, 0u);
  }
  for (const Bytes & b : blobs) {
    t.insert(t.end(), b.begin(), b.end());
  }
  Bytes p = {'E', 'x', 'i', 'f', 0, 0};
  p.insert(p.end(), t.begin(), t.end());
  return seg(0xE1, p);
}

/** IFD0 as a camera writes it for a JPEG: orientation @p orientation,
 * YCbCrPositioning (Exif 2.3 Table 17 makes it mandatory there). */
std::vector<Entry> ifd0(uint32_t orientation) {
  return {{0x0112, SHORT, {orientation}}, {0x011A, RATIONAL, {72, 1}},
      {0x011B, RATIONAL, {72, 1}}, {0x0128, SHORT, {2}},
      {0x0213, SHORT, {1}}};
}

/** IFD1 of an uncompressed chunky RGB thumbnail, @p w x @p h, its strip
 * blob 0. */
std::vector<Entry> rgb_ifd1(uint32_t w, uint32_t h) {
  return {{0x0100, SHORT, {w}}, {0x0101, SHORT, {h}},
      {0x0102, SHORT, {8, 8, 8}}, {0x0103, SHORT, {1}}, {0x0106, SHORT, {2}},
      {0x0111, LONG, {kBlob + 0}}, {0x0115, SHORT, {3}},
      {0x0116, SHORT, {h}}, {0x0117, LONG, {w * h * 3u}},
      {0x011A, RATIONAL, {72, 1}}, {0x011B, RATIONAL, {72, 1}},
      {0x0128, SHORT, {2}}};
}

/** What a load gave: its result, its items and what it said. */
struct Loaded {
  GIMG_Result load = GIMG_ERR_INTERNAL;
  GIMG_Doc * doc = nullptr;
  std::vector<std::string> said;
  std::vector<GIMG_Diag_Cause> cause;
  Loaded() = default;
  Loaded(const Loaded &) = delete;
  Loaded & operator=(const Loaded &) = delete;
  ~Loaded() { gimg_doc_destroy(doc); }
  size_t items() const { return doc ? gimg_doc_item_count(doc) : 0u; }
};

void load(const Bytes & file, bool strict, Loaded & out) {
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Load_Options o = GIMG_LOAD_OPTIONS_INIT;
  o.strict = strict ? 1u : 0u;
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  out.load = gimg_doc_load(s, &o, &d, &out.doc);
  for (size_t i = 0; i < d.count; i++) {
    out.said.push_back(
        d.items[i].recommended_action ? d.items[i].recommended_action : "");
    out.cause.push_back(static_cast<GIMG_Diag_Cause>(d.items[i].cause));
  }
  gimg_diagnostics_destroy(&d);
  gimg_stream_destroy(s);
}

bool has_raw(const GIMG_Doc * doc, uint32_t id) {
  size_t size = 0;
  return gimg_meta_raw_get(gimg_doc_meta_raw(doc), "jpeg", id, nullptr,
             &size) == GIMG_OK &&
      size > 0u;
}

} // namespace

/**
 * Both orders load under strict, say nothing, and keep what each segment
 * says: the JFIF density as the resolution, the Exif orientation, the Exif
 * thumbnail as item 1, and both segments among the raw blocks. The controls
 * are each segment alone, so a failure here is about the pair and not about
 * either segment.
 */
TEST(JpegJfifExif, EitherOrderIsReadUnderStrictAndSaysNothing) {
  const Base base = base_jpeg();
  Bytes strip(4u * 2u * 3u);
  for (size_t i = 0; i < strip.size(); i++) {
    strip[i] = (uint8_t)(17u * i + 3u);
  }
  const Bytes j = jfif(300, 150);
  const Bytes e = exif(ifd0(6), rgb_ifd1(4, 2), {strip});
  const struct {
    const char * name;
    Bytes file;
    bool has_jfif, has_exif;
  } cases[] = {
      {"JFIF, then Exif", file_of(base, {j, e}), true, true},
      {"Exif, then JFIF", file_of(base, {e, j}), true, true},
      {"control: JFIF alone", file_of(base, {j}), true, false},
      {"control: Exif alone", file_of(base, {e}), false, true},
  };
  for (const auto & c : cases) {
    SCOPED_TRACE(c.name);
    for (const bool strict : {false, true}) {
      SCOPED_TRACE(strict ? "strict" : "lenient");
      Loaded l;
      load(c.file, strict, l);
      ASSERT_EQ(l.load, GIMG_OK);
      EXPECT_TRUE(l.said.empty())
          << "the order of the two segments is not damage: "
          << (l.said.empty() ? "" : l.said[0]);
      const GIMG_Meta_Common * common = gimg_doc_meta_common(l.doc);
      uint32_t x = 0, y = 0;
      if (c.has_jfif) {
        ASSERT_NE(common, nullptr);
        ASSERT_EQ(gimg_meta_common_dpi(common, &x, &y), GIMG_OK);
        EXPECT_EQ(x, 300u);
        EXPECT_EQ(y, 150u);
        EXPECT_TRUE(has_raw(l.doc, GIMG_JPEG_RAW_APP0));
      }
      if (c.has_exif) {
        ASSERT_NE(common, nullptr);
        EXPECT_EQ(gimg_meta_common_orientation(common),
            GIMG_ORIENTATION_ROTATE_90_CW);
        EXPECT_TRUE(has_raw(l.doc, GIMG_JPEG_RAW_APP1_EXIF));
        ASSERT_EQ(l.items(), 2u) << "the Exif thumbnail";
        // The thumbnail as read (a decode turns it by the orientation).
        const GIMG_Raster * t = gimg_item_raster(gimg_doc_item(l.doc, 1));
        ASSERT_NE(t, nullptr);
        EXPECT_EQ(gimg_raster_width(t), 4u);
        EXPECT_EQ(gimg_raster_height(t), 2u);
        const uint8_t * px =
            static_cast<const uint8_t *>(gimg_raster_pixels_const(t));
        EXPECT_EQ(px[0], strip[0]);
        EXPECT_EQ(px[1], strip[1]);
        EXPECT_EQ(px[2], strip[2]);
      }
      else {
        EXPECT_EQ(l.items(), 1u);
      }
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
