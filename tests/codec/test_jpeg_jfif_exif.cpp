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
 * And every thumbnail such a file holds is an item of its own: Exif's IFD1
 * one, JFIF's, and each JFXX one (JFIF 1.02 allows any number of JFXX
 * segments behind the JFIF APP0, each with a thumbnail - a JPEG, a palette
 * and one byte a pixel, or three bytes a pixel). ExifTool lists every one of
 * them, in that order. Until 2026-11-30 the document held one thumbnail and
 * left the rest out, which a strict load refused as GIMG_ERR_UNSUPPORTED.
 *
 * Anywhere else each is damage (JpegSegmentPlacement below): behind a
 * segment that is not an APP segment, a second of either, a JFXX not
 * directly behind the JFIF APP0 or behind one older than 1.02. Each is read
 * as the other readers read it, said, and refused under strict.
 *
 * Every file here is built by hand: SOI, the segments in the order under
 * test, and the rest of a JPEG the library's own writer made, its APP0
 * removed.
 */

#include <algorithm>
#include <cmath>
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

Bytes written_jpeg() {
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
  return b;
}

Base base_jpeg() {
  const Bytes b = written_jpeg();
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

/** A JFXX APP0 of extension code @p code and @p data. */
Bytes jfxx(uint8_t code, const Bytes & data) {
  Bytes p = {'J', 'F', 'X', 'X', 0, code};
  p.insert(p.end(), data.begin(), data.end());
  return seg(0xE0, p);
}

/** An item's raster as read, as RGB triples (gray repeated three times). */
std::vector<uint32_t> rgb_of(const GIMG_Raster * r) {
  std::vector<uint32_t> out;
  const GIMG_Pixel_Format * f = gimg_raster_format(r);
  const uint32_t w = gimg_raster_width(r), h = gimg_raster_height(r);
  const uint8_t * px = static_cast<const uint8_t *>(gimg_raster_pixels_const(r));
  const size_t stride = gimg_raster_stride_bytes(r);
  const size_t n = f->channel_count;
  for (uint32_t y = 0; y < h; y++) {
    for (uint32_t x = 0; x < w; x++) {
      const uint8_t * p = px + (size_t)y * stride + (size_t)x * n;
      out.push_back(n >= 3 ? (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2]
                           : (uint32_t)p[0] * 0x010101u);
    }
  }
  return out;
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

namespace {

/** The thumbnails of the file below, as each segment states them. */
struct Thumbs {
  Bytes exif_strip; ///< 4 x 2 RGB
  Bytes jfif_rgb;   ///< 2 x 2 RGB
  Bytes jpeg;       ///< a whole 16 x 16 gray JPEG, no APPn
  Bytes palette;    ///< 256 RGB entries
  Bytes indices;    ///< 3 x 2
  Bytes rgb3;       ///< 3 x 2 RGB
  Thumbs() {
    for (uint32_t i = 0; i < 24u; i++) {
      exif_strip.push_back((uint8_t)(17u * i + 3u));
    }
    jfif_rgb = {255, 0, 0, 0, 255, 0, 0, 0, 255, 250, 251, 252};
    const Base b = base_jpeg();
    jpeg = b.soi;
    jpeg.insert(jpeg.end(), b.rest.begin(), b.rest.end());
    for (uint32_t i = 0; i < 256u; i++) {
      palette.push_back((uint8_t)i);
      palette.push_back((uint8_t)(255u - i));
      palette.push_back((uint8_t)(i * 7u));
    }
    indices = {0, 1, 2, 250, 251, 252};
    for (uint32_t i = 0; i < 18u; i++) {
      rgb3.push_back((uint8_t)(10u * i + 10u));
    }
  }
  Bytes jfif_seg() const { return jfif(72, 72, 2, 2, jfif_rgb); }
  Bytes jfxx10() const { return jfxx(0x10, jpeg); }
  Bytes jfxx11() const {
    Bytes d = {3, 2};
    d.insert(d.end(), palette.begin(), palette.end());
    d.insert(d.end(), indices.begin(), indices.end());
    return jfxx(0x11, d);
  }
  Bytes jfxx13() const {
    Bytes d = {3, 2};
    d.insert(d.end(), rgb3.begin(), rgb3.end());
    return jfxx(0x13, d);
  }
  Bytes exif_seg() const {
    return exif(ifd0(1), rgb_ifd1(4, 2), {exif_strip});
  }
};

std::vector<uint32_t> triples(const Bytes & b) {
  std::vector<uint32_t> out;
  for (size_t i = 0; i + 2 < b.size(); i += 3) {
    out.push_back((uint32_t)b[i] << 16 | (uint32_t)b[i + 1] << 8 | b[i + 2]);
  }
  return out;
}

/** Each thumbnail item's expected size and pixels; an empty pixel list is
 * checked for its size only (a JPEG's are its decoder's). */
struct Want {
  uint32_t w, h;
  std::vector<uint32_t> rgb;
};

void expect_items(const Loaded & l, const std::vector<Want> & want) {
  ASSERT_EQ(l.items(), want.size() + 1u);
  for (size_t i = 0; i < want.size(); i++) {
    SCOPED_TRACE("item " + std::to_string(i + 1));
    const GIMG_Item * item = gimg_doc_item(l.doc, i + 1);
    EXPECT_EQ(gimg_item_role(item), GIMG_ITEM_THUMBNAIL);
    EXPECT_EQ(gimg_item_role_subject(item), 0u);
    GIMG_Decode_Options o;
    gimg_decode_options_default(&o);
    o.strict = 1u;
    GIMG_Raster * r = nullptr;
    ASSERT_EQ(gimg_item_decode(item, &o, &r), GIMG_OK);
    EXPECT_EQ(gimg_raster_width(r), want[i].w);
    EXPECT_EQ(gimg_raster_height(r), want[i].h);
    if (!want[i].rgb.empty()) {
      EXPECT_EQ(rgb_of(r), want[i].rgb);
    }
    gimg_raster_destroy(r);
  }
}

} // namespace

/**
 * A JFIF thumbnail, a JFXX one of each of the three forms and an Exif one:
 * five thumbnails, five items, each a thumbnail of item 0, in the order
 * Exif, JFIF, then the JFXX ones as the file gives them - with the Exif APP1
 * first and with it after the JFXX segments. A strict load takes the file and
 * says nothing, and each item decodes under strict to what its segment
 * states. The controls take one thumbnail at a time, and a file of JFXX ones
 * only.
 */
TEST(JpegJfifExif, EveryThumbnailIsAnItemOfItsOwn) {
  const Base base = base_jpeg();
  const Thumbs t;
  std::vector<uint32_t> pal;
  for (uint8_t i : t.indices) {
    pal.push_back((uint32_t)t.palette[i * 3u] << 16 |
        (uint32_t)t.palette[i * 3u + 1u] << 8 | t.palette[i * 3u + 2u]);
  }
  const Want exif_w = {4, 2, triples(t.exif_strip)};
  const Want jfif_w = {2, 2, triples(t.jfif_rgb)};
  const Want jpeg_w = {16, 16, std::vector<uint32_t>(256, 90u * 0x010101u)};
  const Want pal_w = {3, 2, pal};
  const Want rgb_w = {3, 2, triples(t.rgb3)};
  const struct {
    const char * name;
    Bytes file;
    std::vector<Want> want;
  } cases[] = {
      {"Exif, JFIF, three JFXX",
          file_of(base, {t.exif_seg(), t.jfif_seg(), t.jfxx10(), t.jfxx11(),
                            t.jfxx13()}),
          {exif_w, jfif_w, jpeg_w, pal_w, rgb_w}},
      {"JFIF, three JFXX, Exif",
          file_of(base, {t.jfif_seg(), t.jfxx13(), t.jfxx10(), t.jfxx11(),
                            t.exif_seg()}),
          {exif_w, jfif_w, rgb_w, jpeg_w, pal_w}},
      {"JFIF without a thumbnail, two JFXX",
          file_of(base, {jfif(72, 72), t.jfxx11(), t.jfxx13()}),
          {pal_w, rgb_w}},
      {"JFIF and Exif", file_of(base, {t.jfif_seg(), t.exif_seg()}),
          {exif_w, jfif_w}},
      {"control: Exif alone", file_of(base, {t.exif_seg()}), {exif_w}},
      {"control: JFIF alone", file_of(base, {t.jfif_seg()}), {jfif_w}},
      {"control: JFXX JPEG alone", file_of(base, {jfif(72, 72), t.jfxx10()}),
          {jpeg_w}},
  };
  for (const auto & c : cases) {
    SCOPED_TRACE(c.name);
    for (const bool strict : {false, true}) {
      SCOPED_TRACE(strict ? "strict" : "lenient");
      Loaded l;
      load(c.file, strict, l);
      ASSERT_EQ(l.load, GIMG_OK);
      EXPECT_TRUE(l.said.empty()) << (l.said.empty() ? "" : l.said[0]);
      expect_items(l, c.want);
    }
  }
}

/**
 * A JPEG save of such a document writes every thumbnail again - Exif's into
 * IFD1 (rebuilt from item 1), and the JFIF and JFXX segments as they came, each JFXX one (a later
 * JFXX segment used to replace the one before it at load, and only the one
 * left was written) - so the file read back has the same items, and the
 * save reports no item dropped.
 */
TEST(JpegJfifExif, AJpegSaveWritesEveryThumbnailAgain) {
  const Base base = base_jpeg();
  const Thumbs t;
  const Bytes file = file_of(base,
      {t.jfif_seg(), t.jfxx13(), t.jfxx11(), t.jfxx10(), t.exif_seg()});
  Loaded first;
  load(file, true, first);
  ASSERT_EQ(first.load, GIMG_OK);
  ASSERT_EQ(first.items(), 6u);

  GIMG_Stream * out = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
  // Exif's is rebuilt from item 1, uncompressed so it reads back exactly.
  o.exif_thumbnail_format = GIMG_EXIF_THUMB_FORMAT_UNCOMPRESSED;
  GIMG_Diagnostics said = GIMG_DIAGNOSTICS_INIT;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  report.diagnostics = &said;
  ASSERT_EQ(gimg_doc_save(first.doc, out, "jpeg", &o, &report), GIMG_OK);
  for (size_t i = 0; i < said.count; i++) {
    const std::string s =
        said.items[i].recommended_action ? said.items[i].recommended_action : "";
    EXPECT_EQ(s.find("Items dropped"), std::string::npos) << s;
  }
  gimg_diagnostics_destroy(&said);
  const void * data = nullptr;
  size_t size = 0;
  ASSERT_EQ(gimg_stream_output_buffer(out, &data, &size), GIMG_OK);
  const Bytes again(static_cast<const uint8_t *>(data),
      static_cast<const uint8_t *>(data) + size);
  gimg_stream_destroy(out);

  Loaded second;
  load(again, true, second);
  ASSERT_EQ(second.load, GIMG_OK);
  EXPECT_TRUE(second.said.empty());
  ASSERT_EQ(second.items(), first.items());
  for (size_t i = 1; i < first.items(); i++) {
    SCOPED_TRACE("item " + std::to_string(i));
    GIMG_Raster * a = nullptr;
    GIMG_Raster * b = nullptr;
    ASSERT_EQ(gimg_item_decode(gimg_doc_item(first.doc, i), nullptr, &a), GIMG_OK);
    ASSERT_EQ(gimg_item_decode(gimg_doc_item(second.doc, i), nullptr, &b), GIMG_OK);
    EXPECT_EQ(rgb_of(a), rgb_of(b));
    gimg_raster_destroy(a);
    gimg_raster_destroy(b);
  }
}

/**
 * What a thumbnail's own decode recovered from belongs to that thumbnail's
 * item. A JFXX JPEG thumbnail with data left after its scan (a decode
 * recovery) beside a clean Exif one: the load says it once, as of the JFXX
 * item, and a strict load refuses the file; a lenient load's document then
 * refuses a strict decode of that item, and of no other.
 */
TEST(JpegJfifExif, EachThumbnailReportsItsOwnRecoveries) {
  const Base base = base_jpeg();
  const Thumbs t;
  Bytes damaged = t.jpeg;
  ASSERT_GE(damaged.size(), 2u);
  ASSERT_EQ(damaged[damaged.size() - 2], 0xFF);
  ASSERT_EQ(damaged[damaged.size() - 1], 0xD9);
  damaged.insert(damaged.end() - 2, {0x55, 0x55, 0x55, 0x55});
  const Bytes file = file_of(
      base, {t.jfif_seg(), jfxx(0x10, damaged), t.jfxx13(), t.exif_seg()});

  Loaded strict;
  load(file, true, strict);
  EXPECT_EQ(strict.load, GIMG_ERR_CORRUPT);

  Loaded l;
  load(file, false, l);
  ASSERT_EQ(l.load, GIMG_OK);
  ASSERT_EQ(l.items(), 5u) << "Exif's, JFIF's, the damaged JFXX one, JFXX 0x13";
  ASSERT_EQ(l.said.size(), 1u);
  for (size_t i = 1; i < l.items(); i++) {
    SCOPED_TRACE("item " + std::to_string(i));
    GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
    GIMG_Decode_Options o;
    gimg_decode_options_default(&o);
    o.strict = 1u;
    o.diagnostics = &d;
    GIMG_Raster * r = nullptr;
    const GIMG_Result got = gimg_item_decode(gimg_doc_item(l.doc, i), &o, &r);
    gimg_raster_destroy(r);
    if (i == 3u) {
      EXPECT_EQ(got, GIMG_ERR_CORRUPT);
      ASSERT_EQ(d.count, 1u);
      EXPECT_EQ(d.items[0].item_index, 3u);
    }
    else {
      EXPECT_EQ(got, GIMG_OK);
      EXPECT_EQ(d.count, 0u);
    }
    gimg_diagnostics_destroy(&d);
  }
}

namespace {

/**
 * One picture in TIFF 6.0 YCbCr: luma per pixel, chroma per h x v unit, and
 * the parameters a directory states. Its expected RGB is computed here from
 * sections 20 and 21: ReferenceBlackWhite expands each code to a full-range
 * value, (code - black) * range / (white - black) with range 255 for Y and
 * 127 for Cb and Cr, and then R = Y + (2 - 2 LumaRed) Cr,
 * B = Y + (2 - 2 LumaBlue) Cb, G = (Y - LumaBlue B - LumaRed R) / LumaGreen,
 * each rounded to the nearest code and clamped. The chroma of a unit is
 * every one of its pixels' (the reconstruction that does not depend on
 * YCbCrPositioning).
 */
struct Ycc {
  uint32_t w, h, sh, sv;
  std::vector<std::vector<uint8_t>> y, cb, cr; ///< cb, cr per unit
  double luma[3] = {0.299, 0.587, 0.114};
  double rbw[6] = {0, 255, 128, 255, 128, 255};

  Ycc(uint32_t w_, uint32_t h_, uint32_t sh_, uint32_t sv_, uint32_t seed)
      : w(w_), h(h_), sh(sh_), sv(sv_) {
    const uint32_t ua = (w + sh - 1) / sh, ud = (h + sv - 1) / sv;
    for (uint32_t r = 0; r < h; r++) {
      y.emplace_back();
      for (uint32_t c = 0; c < w; c++) {
        y.back().push_back((uint8_t)((16 + 37 * c + 53 * r + seed) % 256));
      }
    }
    for (uint32_t r = 0; r < ud; r++) {
      cb.emplace_back();
      cr.emplace_back();
      for (uint32_t c = 0; c < ua; c++) {
        cb.back().push_back((uint8_t)((90 + 41 * c + 23 * r + seed) % 256));
        cr.back().push_back((uint8_t)((170 + 29 * c + 61 * r + seed) % 256));
      }
    }
  }

  static uint32_t code(double v) {
    const double r = std::floor(v + 0.5);
    return r < 0 ? 0u : r > 255 ? 255u : (uint32_t)r;
  }

  std::vector<uint32_t> rgb() const {
    std::vector<uint32_t> out;
    for (uint32_t r = 0; r < h; r++) {
      for (uint32_t c = 0; c < w; c++) {
        const double ey = (y[r][c] - rbw[0]) * 255.0 / (rbw[1] - rbw[0]);
        const double eb =
            (cb[r / sv][c / sh] - rbw[2]) * 127.0 / (rbw[3] - rbw[2]);
        const double er =
            (cr[r / sv][c / sh] - rbw[4]) * 127.0 / (rbw[5] - rbw[4]);
        const double R = ey + (2 - 2 * luma[0]) * er;
        const double B = ey + (2 - 2 * luma[2]) * eb;
        const double G = (ey - luma[2] * B - luma[0] * R) / luma[1];
        out.push_back(code(R) << 16 | code(G) << 8 | code(B));
      }
    }
    return out;
  }

  /** Chunky data units, one strip a @p rps rows. */
  std::vector<Bytes> chunky(uint32_t rps) const {
    std::vector<Bytes> strips;
    const uint32_t ua = (w + sh - 1) / sh;
    for (uint32_t s0 = 0; s0 < h; s0 += rps) {
      Bytes b;
      const uint32_t rows = std::min(rps, h - s0);
      for (uint32_t uy = s0 / sv; uy < (s0 + rows + sv - 1) / sv; uy++) {
        for (uint32_t ux = 0; ux < ua; ux++) {
          for (uint32_t iy = 0; iy < sv; iy++) {
            for (uint32_t ix = 0; ix < sh; ix++) {
              const uint32_t r = uy * sv + iy, c = ux * sh + ix;
              b.push_back(r < h && c < w ? y[r][c] : 0); // padding
            }
          }
          b.push_back(cb[uy][ux]);
          b.push_back(cr[uy][ux]);
        }
      }
      strips.push_back(b);
    }
    return strips;
  }

  /** Planar: the Y strips, then Cb's, then Cr's, @p rps image rows each. */
  std::vector<Bytes> planar(uint32_t rps) const {
    std::vector<Bytes> strips;
    for (const auto * plane : {&y, &cb, &cr}) {
      const uint32_t step = plane == &y ? rps : rps / sv;
      for (uint32_t r0 = 0; r0 < plane->size(); r0 += step) {
        Bytes b;
        for (uint32_t r = r0; r < std::min<size_t>(r0 + step, plane->size());
             r++) {
          b.insert(b.end(), (*plane)[r].begin(), (*plane)[r].end());
        }
        strips.push_back(b);
      }
    }
    return strips;
  }
};

/** An IFD1 of an uncompressed thumbnail: @p photometric, @p planar (0:
 * no tag), strips @p strips as blobs, @p rps rows each, and @p extra. */
std::vector<Entry> uncompressed_ifd1(uint32_t w, uint32_t h,
    uint32_t photometric, uint32_t planar, const std::vector<Bytes> & strips,
    uint32_t rps, const std::vector<Entry> & extra) {
  Entry offsets = {0x0111, LONG, {}};
  Entry counts = {0x0117, LONG, {}};
  for (uint32_t i = 0; i < strips.size(); i++) {
    offsets.values.push_back(kBlob + i);
    counts.values.push_back((uint32_t)strips[i].size());
  }
  std::vector<Entry> d = {{0x0100, SHORT, {w}}, {0x0101, SHORT, {h}},
      {0x0102, SHORT, {8, 8, 8}}, {0x0103, SHORT, {1}},
      {0x0106, SHORT, {photometric}}, offsets, {0x0115, SHORT, {3}},
      {0x0116, SHORT, {rps}}, counts, {0x011A, RATIONAL, {72, 1}},
      {0x011B, RATIONAL, {72, 1}}, {0x0128, SHORT, {2}}};
  if (planar) {
    d.push_back({0x011C, SHORT, {planar}});
  }
  d.insert(d.end(), extra.begin(), extra.end());
  std::sort(d.begin(), d.end(),
      [](const Entry & a, const Entry & b) { return a.tag < b.tag; });
  return d;
}

/** A JPEG whose only APP segment is an Exif one with @p ifd1 and @p strips. */
Bytes with_ifd1(const Base & base, const std::vector<Entry> & ifd1,
    const std::vector<Bytes> & strips) {
  return file_of(base, {exif(ifd0(1), ifd1, strips)});
}

std::vector<uint32_t> rgb_triples(const Bytes & r, const Bytes & g,
    const Bytes & b) {
  std::vector<uint32_t> out;
  for (size_t i = 0; i < r.size(); i++) {
    out.push_back((uint32_t)r[i] << 16 | (uint32_t)g[i] << 8 | b[i]);
  }
  return out;
}

const char * const kOffSpec =
    "the Exif thumbnail breaks a rule of Exif 2.3 or TIFF 6.0 that leaves it "
    "a reading (a YCbCr subsampling or positioning Exif does not list, no "
    "YCbCrSubSampling, a size that is not a whole number of subsampling "
    "units, or YCbCrCoefficients or ReferenceBlackWhite that are not a "
    "conversion), and was read that way";

} // namespace

/**
 * Exif 2.3 4.5.8 and Table 21 allow an uncompressed thumbnail as baseline
 * TIFF RGB, chunky or planar, or as TIFF 6.0 YCbCr - which Table 21 lets be
 * planar too - with YCbCrSubSampling 2, 1 or 2, 2 and either positioning.
 * Each is read: a strict load takes the file, says nothing, and item 1 holds
 * the picture sections 20 and 21 make of its samples. Until 2026-11-30 the
 * YCbCr and planar RGB forms were dropped as a form not read.
 *
 * No other reader decodes these from a JPEG (ExifTool extracts only
 * compressed thumbnails), so the expected pixels are computed here from the
 * specification. libtiff, given the same directory as a TIFF of its own,
 * reads the chunky forms to the same pixels with the full-range reference
 * levels, and within two codes of them with headroom (it rounds each
 * expanded value first); it does not read planar YCbCr.
 */
TEST(JpegJfifExif, EveryUncompressedFormExifAllowsIsRead) {
  const Base base = base_jpeg();
  struct Form {
    std::string name;
    Bytes file;
    uint32_t w, h;
    std::vector<uint32_t> want;
  };
  std::vector<Form> forms;
  {
    Ycc p(4, 2, 2, 1, 0);
    forms.push_back({"YCbCr 4:2:2 co-sited",
        with_ifd1(base,
            uncompressed_ifd1(4, 2, 6, 0, p.chunky(2), 2,
                {{0x0212, SHORT, {2, 1}}, {0x0213, SHORT, {2}}}),
            p.chunky(2)),
        4, 2, p.rgb()});
  }
  {
    Ycc p(4, 4, 2, 2, 0);
    forms.push_back({"YCbCr 4:2:0 centered, two strips",
        with_ifd1(base,
            uncompressed_ifd1(4, 4, 6, 1, p.chunky(2), 2,
                {{0x0212, SHORT, {2, 2}}, {0x0213, SHORT, {1}}}),
            p.chunky(2)),
        4, 4, p.rgb()});
  }
  {
    Ycc p(6, 3, 2, 1, 7);
    forms.push_back({"YCbCr 4:2:2, no YCbCrPositioning (centered)",
        with_ifd1(base,
            uncompressed_ifd1(
                6, 3, 6, 0, p.chunky(3), 3, {{0x0212, SHORT, {2, 1}}}),
            p.chunky(3)),
        6, 3, p.rgb()});
  }
  {
    Ycc p(4, 4, 2, 2, 3);
    forms.push_back({"YCbCr 4:2:0 planar",
        with_ifd1(base,
            uncompressed_ifd1(
                4, 4, 6, 2, p.planar(4), 4, {{0x0212, SHORT, {2, 2}}}),
            p.planar(4)),
        4, 4, p.rgb()});
  }
  {
    Ycc p(4, 4, 2, 2, 11);
    forms.push_back({"YCbCr 4:2:0 planar, two strips a plane",
        with_ifd1(base,
            uncompressed_ifd1(
                4, 4, 6, 2, p.planar(2), 2, {{0x0212, SHORT, {2, 2}}}),
            p.planar(2)),
        4, 4, p.rgb()});
  }
  {
    // Stated coefficients (ITU-R BT.709) and CCIR 601.1's headroom.
    Ycc p(4, 2, 2, 1, 9);
    p.luma[0] = 0.2125;
    p.luma[1] = 0.7154;
    p.luma[2] = 0.0721;
    const double r[6] = {15, 235, 128, 240, 128, 240};
    std::copy(r, r + 6, p.rbw);
    forms.push_back({"YCbCr 4:2:2, BT.709 coefficients, 601 headroom",
        with_ifd1(base,
            uncompressed_ifd1(4, 2, 6, 0, p.chunky(2), 2,
                {{0x0211, RATIONAL, {2125, 10000, 7154, 10000, 721, 10000}},
                    {0x0212, SHORT, {2, 1}},
                    {0x0214, RATIONAL,
                        {15, 1, 235, 1, 128, 1, 240, 1, 128, 1, 240, 1}}}),
            p.chunky(2)),
        4, 2, p.rgb()});
  }
  {
    const Bytes r = {0, 40, 80, 7, 47, 87}, g = {3, 14, 25, 93, 104, 115},
                b = {200, 170, 140, 150, 120, 90};
    std::vector<Bytes> strips = {{r.begin(), r.begin() + 3},
        {r.begin() + 3, r.end()}, {g.begin(), g.begin() + 3},
        {g.begin() + 3, g.end()}, {b.begin(), b.begin() + 3},
        {b.begin() + 3, b.end()}};
    forms.push_back({"RGB planar, a strip a row",
        with_ifd1(base, uncompressed_ifd1(3, 2, 2, 2, strips, 1, {}), strips),
        3, 2, rgb_triples(r, g, b)});
    std::vector<Bytes> one = {r, g, b};
    forms.push_back({"RGB planar, one strip a plane",
        with_ifd1(base, uncompressed_ifd1(3, 2, 2, 2, one, 2, {}), one), 3, 2,
        rgb_triples(r, g, b)});
  }
  for (const Form & f : forms) {
    SCOPED_TRACE(f.name);
    for (const bool strict : {false, true}) {
      SCOPED_TRACE(strict ? "strict" : "lenient");
      Loaded l;
      load(f.file, strict, l);
      ASSERT_EQ(l.load, GIMG_OK);
      EXPECT_TRUE(l.said.empty()) << (l.said.empty() ? "" : l.said[0]);
      expect_items(l, {{f.w, f.h, f.want}});
    }
  }
}

/**
 * A YCbCr thumbnail that breaks a rule of Exif 2.3 or TIFF 6.0 but leaves a
 * reading is read that way and said, as damage: a lenient load has it as
 * item 1 with one warning; a strict load refuses the file
 * (GIMG_ERR_CORRUPT). Absent YCbCrSubSampling, which Table 21 makes
 * mandatory, is read as TIFF's default of 2, 2; a subsampling Exif reserves
 * by section 21's layout; a width that is not a whole number of units,
 * padded; a positioning Exif reserves; coefficients and reference levels
 * that are not a conversion, as their defaults.
 */
TEST(JpegJfifExif, AYcbcrThumbnailOffItsRulesIsReadAndSaid) {
  const Base base = base_jpeg();
  struct Form {
    std::string name;
    Bytes file;
    uint32_t w, h;
    std::vector<uint32_t> want;
  };
  std::vector<Form> forms;
  {
    Ycc p(4, 4, 2, 2, 1);
    forms.push_back({"no YCbCrSubSampling",
        with_ifd1(base, uncompressed_ifd1(4, 4, 6, 0, p.chunky(4), 4, {}),
            p.chunky(4)),
        4, 4, p.rgb()});
  }
  {
    Ycc p(4, 2, 1, 1, 2);
    forms.push_back({"subsampling 1, 1",
        with_ifd1(base,
            uncompressed_ifd1(
                4, 2, 6, 0, p.chunky(2), 2, {{0x0212, SHORT, {1, 1}}}),
            p.chunky(2)),
        4, 2, p.rgb()});
  }
  {
    Ycc p(8, 2, 4, 2, 4);
    forms.push_back({"subsampling 4, 2",
        with_ifd1(base,
            uncompressed_ifd1(
                8, 2, 6, 0, p.chunky(2), 2, {{0x0212, SHORT, {4, 2}}}),
            p.chunky(2)),
        8, 2, p.rgb()});
  }
  {
    Ycc p(5, 2, 2, 1, 6);
    forms.push_back({"five wide at 2, 1",
        with_ifd1(base,
            uncompressed_ifd1(
                5, 2, 6, 0, p.chunky(2), 2, {{0x0212, SHORT, {2, 1}}}),
            p.chunky(2)),
        5, 2, p.rgb()});
  }
  {
    Ycc p(4, 2, 2, 1, 8);
    forms.push_back({"YCbCrPositioning 3",
        with_ifd1(base,
            uncompressed_ifd1(4, 2, 6, 0, p.chunky(2), 2,
                {{0x0212, SHORT, {2, 1}}, {0x0213, SHORT, {3}}}),
            p.chunky(2)),
        4, 2, p.rgb()});
  }
  {
    Ycc p(4, 2, 2, 1, 10);
    forms.push_back({"coefficients with a zero denominator",
        with_ifd1(base,
            uncompressed_ifd1(4, 2, 6, 0, p.chunky(2), 2,
                {{0x0211, RATIONAL, {299, 0, 587, 1000, 114, 1000}},
                    {0x0212, SHORT, {2, 1}}}),
            p.chunky(2)),
        4, 2, p.rgb()});
  }
  {
    Ycc p(4, 2, 2, 1, 12);
    forms.push_back({"reference white below black",
        with_ifd1(base,
            uncompressed_ifd1(4, 2, 6, 0, p.chunky(2), 2,
                {{0x0212, SHORT, {2, 1}},
                    {0x0214, RATIONAL,
                        {255, 1, 0, 1, 128, 1, 255, 1, 128, 1, 255, 1}}}),
            p.chunky(2)),
        4, 2, p.rgb()});
  }
  for (const Form & f : forms) {
    SCOPED_TRACE(f.name);
    Loaded l;
    load(f.file, false, l);
    ASSERT_EQ(l.load, GIMG_OK);
    ASSERT_EQ(l.said.size(), 1u);
    EXPECT_EQ(l.said[0], kOffSpec);
    EXPECT_EQ(l.cause[0], GIMG_DIAG_CAUSE_DAMAGE);
    ASSERT_EQ(l.items(), 2u);
    const GIMG_Raster * t = gimg_item_raster(gimg_doc_item(l.doc, 1));
    ASSERT_NE(t, nullptr);
    EXPECT_EQ(gimg_raster_width(t), f.w);
    EXPECT_EQ(gimg_raster_height(t), f.h);
    EXPECT_EQ(rgb_of(t), f.want);
    Loaded s;
    load(f.file, true, s);
    EXPECT_EQ(s.load, GIMG_ERR_CORRUPT);
    ASSERT_FALSE(s.said.empty());
    EXPECT_EQ(s.said.back(), kOffSpec);
  }
}

/** The markers of @p file's segments before its first frame header. */
std::vector<uint8_t> markers_before_frame(const Bytes & file) {
  std::vector<uint8_t> out;
  size_t i = 2;
  while (i + 4 <= file.size() && file[i] == 0xFF) {
    const uint8_t m = file[i + 1];
    if ((m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) ||
        m == 0xDA) {
      break;
    }
    out.push_back(m);
    i += 2 + (((size_t)file[i + 2] << 8) | file[i + 3]);
  }
  return out;
}

/**
 * A JPEG save writes its JFIF APP0 and Exif APP1 directly after SOI, as JFIF
 * 1.02 and Exif 2.3 each require (one of the two first, the other behind it,
 * which every reader takes), and a comment after every APP segment. Until
 * 2026-11-30 the comment came first, so every file the writer gave a
 * description broke both placement rules.
 */
TEST(JpegJfifExif, AJpegSaveWritesTheCommentAfterEveryAppSegment) {
  const Base base = base_jpeg();
  const Bytes com = seg(0xFE, {'a', ' ', 'n', 'o', 't', 'e'});
  const Bytes loaded = file_of(base, {jfif(72, 72), exif(ifd0(1), {}), com});
  Loaded l;
  load(loaded, true, l);
  ASSERT_EQ(l.load, GIMG_OK);
  GIMG_Raster * r = nullptr;
  ASSERT_EQ(gimg_raster_create(8, 8, &GIMG_PIXEL_GRAY8, GIMG_RASTER_OWNED,
                nullptr, 0, &r),
      GIMG_OK);
  memset(gimg_raster_pixels(r), 40, gimg_raster_stride_bytes(r) * 8u);
  GIMG_Doc * built = nullptr;
  ASSERT_EQ(gimg_doc_from_raster(r, &built), GIMG_OK);
  gimg_raster_destroy(r);
  GIMG_Meta_Common * common = nullptr;
  ASSERT_EQ(gimg_doc_ensure_meta_common(built, &common), GIMG_OK);
  ASSERT_EQ(gimg_meta_common_set_description(common, "a description"), GIMG_OK);
  for (const GIMG_Doc * doc : {(const GIMG_Doc *)l.doc, (const GIMG_Doc *)built}) {
    GIMG_Stream * out = nullptr;
    ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
    GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
    ASSERT_EQ(gimg_doc_save(doc, out, "jpeg", &o, nullptr), GIMG_OK);
    const void * data = nullptr;
    size_t size = 0;
    ASSERT_EQ(gimg_stream_output_buffer(out, &data, &size), GIMG_OK);
    const Bytes file(static_cast<const uint8_t *>(data),
        static_cast<const uint8_t *>(data) + size);
    gimg_stream_destroy(out);
    const std::vector<uint8_t> m = markers_before_frame(file);
    ASSERT_FALSE(m.empty());
    EXPECT_EQ(m[0], 0xE0) << "the JFIF APP0 directly after SOI";
    const auto com_at = std::find(m.begin(), m.end(), 0xFE);
    ASSERT_NE(com_at, m.end()) << "the comment is written";
    for (auto it = com_at; it != m.end(); ++it) {
      EXPECT_FALSE(*it >= 0xE0 && *it <= 0xEF) << "an APP segment after COM";
    }
    if (doc == l.doc) {
      ASSERT_GE(m.size(), 2u);
      EXPECT_EQ(m[1], 0xE1) << "the Exif APP1 directly behind it";
    }
    Loaded again;
    load(file, true, again);
    EXPECT_EQ(again.load, GIMG_OK);
  }
  gimg_doc_destroy(built);
}

namespace {

/**
 * Where JFIF 1.02 and Exif 2.3 place their segments, and what this loader
 * does with one placed elsewhere. Both put theirs directly after SOI
 * (above: in either order every reader reads both); JFIF puts every JFXX
 * segment directly behind its APP0, and only for version 1.02 and later.
 * Each file's segments are built by hand; base.rest is the writer's tables,
 * frame and one scan.
 */

/** A JFIF APP0 of version @p major.@p minor, @p dpi dots per inch, and a
 * thumbnail of @p tw x @p th of @p rgb. */
Bytes jfif_v(uint8_t major, uint8_t minor, uint16_t dpi, uint8_t tw = 0,
    uint8_t th = 0, const Bytes & rgb = {}) {
  Bytes p = {'J', 'F', 'I', 'F', 0, major, minor, 1, (uint8_t)(dpi >> 8),
      (uint8_t)dpi, (uint8_t)(dpi >> 8), (uint8_t)dpi, tw, th};
  p.insert(p.end(), rgb.begin(), rgb.end());
  return seg(0xE0, p);
}

/** The segments of @p rest (a JPEG after SOI), each with any scan data
 * behind it, up to and including EOI. */
std::vector<Bytes> segments_of(const Bytes & rest) {
  std::vector<Bytes> out;
  size_t i = 0;
  while (i + 1 < rest.size()) {
    EXPECT_EQ(rest[i], 0xFF);
    const uint8_t m = rest[i + 1];
    if (m == 0xD9) {
      out.emplace_back(rest.begin() + (long)i, rest.begin() + (long)i + 2);
      break;
    }
    size_t j = i + 2 + (((size_t)rest[i + 2] << 8) | rest[i + 3]);
    if (m == 0xDA) {
      while (j + 1 < rest.size() &&
             !(rest[j] == 0xFF && rest[j + 1] != 0x00 &&
                 !(rest[j + 1] >= 0xD0 && rest[j + 1] <= 0xD7))) {
        j++;
      }
    }
    out.emplace_back(rest.begin() + (long)i, rest.begin() + (long)j);
    i = j;
  }
  return out;
}

/** SOI, @p head, then base.rest with @p extra placed behind its first
 * segment of marker @p after (0: none placed). */
Bytes placed(const Base & base, const std::vector<Bytes> & head, uint8_t after,
    const Bytes & extra = {}) {
  Bytes f = base.soi;
  for (const Bytes & h : head) {
    f.insert(f.end(), h.begin(), h.end());
  }
  bool done = false;
  for (const Bytes & sg : segments_of(base.rest)) {
    f.insert(f.end(), sg.begin(), sg.end());
    if (!done && after != 0 && sg[1] == after) {
      f.insert(f.end(), extra.begin(), extra.end());
      done = true;
    }
  }
  EXPECT_TRUE(after == 0 || done) << "no segment of marker " << (int)after;
  return f;
}

void load_with(const Bytes & file, const GIMG_Load_Options & opts,
    Loaded & out) {
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Load_Options o = opts;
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

uint32_t dpi_of(const GIMG_Doc * doc) {
  uint32_t x = 0, y = 0;
  const GIMG_Meta_Common * c = gimg_doc_meta_common(doc);
  return c && gimg_meta_common_dpi(c, &x, &y) == GIMG_OK ? x : 0u;
}

GIMG_Orientation orientation_of(const GIMG_Doc * doc) {
  const GIMG_Meta_Common * c = gimg_doc_meta_common(doc);
  return c ? gimg_meta_common_orientation(c) : GIMG_ORIENTATION_UNKNOWN;
}

/** Every raw block of @p id, in order. */
std::vector<Bytes> raw_blocks(const GIMG_Doc * doc, uint32_t id) {
  std::vector<Bytes> out;
  const GIMG_Meta_Raw * raw = gimg_doc_meta_raw(doc);
  for (size_t i = 0; i < gimg_meta_raw_count(raw, "jpeg", id); i++) {
    size_t n = 0;
    EXPECT_EQ(gimg_meta_raw_get_at(raw, "jpeg", id, i, nullptr, &n), GIMG_OK);
    Bytes b(n);
    EXPECT_EQ(gimg_meta_raw_get_at(raw, "jpeg", id, i, b.data(), &n), GIMG_OK);
    out.push_back(b);
  }
  return out;
}

/** A segment's payload: what a raw block holds. */
Bytes payload_of(const Bytes & segment) {
  return Bytes(segment.begin() + 4, segment.end());
}

const char * const kJfxxNoJfif =
    "a JFXX APP0 with no JFIF APP0 before it, where JFIF 1.02 puts it "
    "directly behind one; it was read anyway";
const char * const kJfxxNotBehind =
    "a JFXX APP0 that does not directly follow the JFIF APP0 (or a JFXX "
    "behind it), where JFIF 1.02 puts it; it was read there";
const char * const kJfxxOld =
    "a JFXX APP0 behind a JFIF APP0 older than version 1.02, which is the "
    "version that defines JFXX; it was read anyway";
const char * const kJfifTwiceFirst =
    "a second JFIF APP0, where JFIF has one; the first is the document's, "
    "and this one is kept beside it";
const char * const kJfifTwiceLast =
    "a second JFIF APP0, where JFIF has one; the last is the document's, and "
    "each earlier one is kept beside it";
const char * const kExifTwice =
    "a second Exif APP1, where Exif has one; the first is the document's, "
    "and this one is kept beside it";
const char * const kJfifLate =
    "a JFIF APP0 after a segment that is not an APP segment, where JFIF 1.02 "
    "puts it directly after SOI; it was read there";
const char * const kExifLate =
    "an Exif APP1 after a segment that is not an APP segment, where Exif 2.3 "
    "puts it directly after SOI; it was read there";
const char * const kJfifAfterScanOut =
    "a JFIF APP0 after a scan, where JFIF does not allow one, was left out "
    "(jpeg_app_after_scan)";
const char * const kExifAfterScanOut =
    "an Exif APP1 after a scan, where Exif does not allow one, was left out "
    "(jpeg_app_after_scan)";

/** A load says exactly @p said (each damage) and keeps going; a strict
 * load refuses the file as damage naming the first. With @p said empty
 * the file conforms: nothing said, strict loads it. */
void expect_said(const Bytes & file, const std::vector<std::string> & said,
    const GIMG_Load_Options & base_opts) {
  Loaded l;
  load_with(file, base_opts, l);
  ASSERT_EQ(l.load, GIMG_OK);
  EXPECT_EQ(l.said, said);
  for (GIMG_Diag_Cause c : l.cause) {
    EXPECT_EQ(c, GIMG_DIAG_CAUSE_DAMAGE);
  }
  GIMG_Load_Options so = base_opts;
  so.strict = 1;
  Loaded s;
  load_with(file, so, s);
  if (said.empty()) {
    EXPECT_EQ(s.load, GIMG_OK);
    EXPECT_TRUE(s.said.empty());
  }
  else {
    EXPECT_EQ(s.load, GIMG_ERR_CORRUPT);
    ASSERT_EQ(s.said.size(), 1u);
    EXPECT_EQ(s.said[0], said[0]);
  }
}

} // namespace

/**
 * A JFXX segment with no JFIF APP0, not directly behind one (behind an
 * Exif APP1, a comment or a table), or behind a JFIF older than 1.02 is
 * damage: it is read where it stands - djpeg traces it and ExifTool lists
 * its thumbnail in every one of these files, neither with a word - said,
 * and refused under strict. Until 2026-11-30 nothing was said, and a 1- or
 * 3-byte one with no JFIF APP0 at all was dropped. The controls conform:
 * JFXX directly behind a JFIF 1.02 or 1.03 APP0, and a second JFXX behind
 * the first.
 */
TEST(JpegSegmentPlacement, AMisplacedJfxxIsReadSaidAndRefusedUnderStrict) {
  const Base base = base_jpeg();
  const Thumbs t;
  const Bytes j = jfif_v(1, 2, 72);
  const Bytes x13 = t.jfxx13();
  const Bytes x10 = t.jfxx10();
  const Bytes e = exif(ifd0(1), {});
  const Bytes com = seg(0xFE, {'h', 'i'});
  GIMG_Load_Options o = GIMG_LOAD_OPTIONS_INIT;
  const struct {
    const char * name;
    Bytes file;
    std::vector<std::string> said;
    size_t items;
  } cases[] = {
      {"JFXX 3 bytes a pixel, no JFIF", file_of(base, {x13}), {kJfxxNoJfif}, 2},
      {"JFXX JPEG, no JFIF", file_of(base, {x10}), {kJfxxNoJfif}, 2},
      {"JFXX, then JFIF", file_of(base, {x13, j}), {kJfxxNoJfif}, 2},
      {"JFIF, Exif, JFXX", file_of(base, {j, e, x13}), {kJfxxNotBehind}, 2},
      {"JFIF, COM, JFXX", file_of(base, {j, com, x13}), {kJfxxNotBehind}, 2},
      {"JFIF, DQT, JFXX", placed(base, {j}, 0xDB, x13), {kJfxxNotBehind}, 2},
      {"JFIF 1.01, JFXX", file_of(base, {jfif_v(1, 1, 72), x13}), {kJfxxOld}, 2},
      {"JFIF 1.00, JFXX, JFXX", file_of(base, {jfif_v(1, 0, 72), x10, x13}),
          {kJfxxOld, kJfxxOld}, 3},
      {"control: JFIF 1.02, JFXX, JFXX", file_of(base, {j, x13, x10}), {}, 3},
      {"control: JFIF 1.03, JFXX", file_of(base, {jfif_v(1, 3, 72), x13}), {}, 2},
      {"control: JFIF, JFXX, then Exif", file_of(base, {j, x13, e}), {}, 2},
  };
  for (const auto & c : cases) {
    SCOPED_TRACE(c.name);
    expect_said(c.file, c.said, o);
    Loaded l;
    load_with(c.file, o, l);
    ASSERT_EQ(l.load, GIMG_OK);
    EXPECT_EQ(l.items(), c.items) << "each JFXX thumbnail is read";
    const GIMG_Raster * r = gimg_item_raster(gimg_doc_item(l.doc, 1));
    ASSERT_NE(r, nullptr);
  }
}

/**
 * A second JFIF APP0 or Exif APP1 is damage (each format has one). Both
 * readings stay available: every one is a raw block, the document's first
 * (gimg_meta_raw_get()) and the rest behind it in file order. For Exif the
 * first is the document's, as Pillow and ImageMagick read it (ExifTool lists
 * both and warns "Duplicate EXIF"). For JFIF no specification says which a
 * reader takes, and libjpeg-turbo 3.0.4's djpeg (the density its BMP
 * carries), Pillow 11.1.0 (jfif_density) and ImageMagick 7.1.1-43
 * (Resolution) all take the last, of two and of a JFIF behind a table,
 * while ExifTool 13.25 lists both and its -validate says nothing: so the
 * last is the default, and
 * GIMG_JPEG_DUPLICATE_JFIF_FIRST gives the first. Until 2026-11-30 the later
 * segment replaced the earlier without a word, so the first was lost.
 */
TEST(JpegSegmentPlacement, ASecondJfifOrExifIsDamageAndBothAreKept) {
  const Base base = base_jpeg();
  const Bytes rgb = {9, 8, 7};
  const Bytes j72 = jfif_v(1, 2, 72);
  const Bytes j300 = jfif_v(1, 2, 300, 1, 1, rgb);
  const Bytes e6 = exif(ifd0(6), {});
  const Bytes e3 = exif(ifd0(3), {});
  const GIMG_Load_Options first = [] {
    GIMG_Load_Options o = GIMG_LOAD_OPTIONS_INIT;
    o.jpeg_duplicate_jfif = GIMG_JPEG_DUPLICATE_JFIF_FIRST;
    return o;
  }();
  // The default is the oracles' reading, the last; it is not spelled here,
  // so that a default that drifts from it fails.
  const GIMG_Load_Options last = GIMG_LOAD_OPTIONS_INIT;
  static_assert(GIMG_JPEG_DUPLICATE_JFIF_LAST == 0,
      "the zeroed field is the default");

  const Bytes jj = file_of(base, {j72, j300});
  expect_said(jj, {kJfifTwiceFirst}, first);
  expect_said(jj, {kJfifTwiceLast}, last);
  {
    // With no options at all, too.
    GIMG_Stream * st = nullptr;
    ASSERT_EQ(gimg_stream_create_memory(jj.data(), jj.size(), &st), GIMG_OK);
    GIMG_Doc * doc = nullptr;
    ASSERT_EQ(gimg_doc_load(st, nullptr, nullptr, &doc), GIMG_OK);
    EXPECT_EQ(dpi_of(doc), 300u) << "NULL options take the last";
    gimg_doc_destroy(doc);
    gimg_stream_destroy(st);
  }
  {
    Loaded l;
    load_with(jj, first, l);
    ASSERT_EQ(l.load, GIMG_OK);
    EXPECT_EQ(dpi_of(l.doc), 72u) << "the first is the document's";
    EXPECT_EQ(l.items(), 1u) << "the first holds no thumbnail";
    EXPECT_EQ(raw_blocks(l.doc, GIMG_JPEG_RAW_APP0),
        (std::vector<Bytes>{payload_of(j72), payload_of(j300)}));
  }
  {
    Loaded l;
    load_with(jj, last, l);
    ASSERT_EQ(l.load, GIMG_OK);
    EXPECT_EQ(dpi_of(l.doc), 300u) << "the last is the document's";
    ASSERT_EQ(l.items(), 2u) << "the last's thumbnail";
    EXPECT_EQ(rgb_of(gimg_item_raster(gimg_doc_item(l.doc, 1))),
        (std::vector<uint32_t>{0x090807u}));
    EXPECT_EQ(raw_blocks(l.doc, GIMG_JPEG_RAW_APP0),
        (std::vector<Bytes>{payload_of(j300), payload_of(j72)}))
        << "the document's first, then the rest in file order";
  }
  // Three: the last of them, and the two before it in their order.
  {
    const Bytes j150 = jfif_v(1, 2, 150);
    const Bytes jjj = file_of(base, {j72, j150, j300});
    expect_said(jjj, {kJfifTwiceLast, kJfifTwiceLast}, last);
    Loaded l;
    load_with(jjj, last, l);
    ASSERT_EQ(l.load, GIMG_OK);
    EXPECT_EQ(dpi_of(l.doc), 300u);
    EXPECT_EQ(raw_blocks(l.doc, GIMG_JPEG_RAW_APP0),
        (std::vector<Bytes>{payload_of(j300), payload_of(j72), payload_of(j150)}));
  }

  const Bytes ee = file_of(base, {e6, e3});
  for (const GIMG_Load_Options * o : {&first, &last}) {
    expect_said(ee, {kExifTwice}, *o);
    Loaded l;
    load_with(ee, *o, l);
    ASSERT_EQ(l.load, GIMG_OK);
    EXPECT_EQ(orientation_of(l.doc), GIMG_ORIENTATION_ROTATE_90_CW)
        << "the first is the document's, whatever the JFIF option";
    EXPECT_EQ(raw_blocks(l.doc, GIMG_JPEG_RAW_APP1_EXIF),
        (std::vector<Bytes>{payload_of(e6), payload_of(e3)}));
  }
  // The thumbnail is the document's Exif's.
  {
    Bytes strip(2u * 2u * 3u, 77);
    const Bytes et = exif(ifd0(1), rgb_ifd1(2, 2), {strip});
    const Bytes f = file_of(base, {et, e3});
    expect_said(f, {kExifTwice}, first);
    Loaded l;
    load_with(f, first, l);
    ASSERT_EQ(l.load, GIMG_OK);
    EXPECT_EQ(orientation_of(l.doc), GIMG_ORIENTATION_NORMAL);
    EXPECT_EQ(l.items(), 2u);
  }
  // Controls: one of each, and a JFIF beside an Exif.
  expect_said(file_of(base, {j72}), {}, first);
  expect_said(file_of(base, {j72}), {}, last);
  expect_said(file_of(base, {e6}), {}, first);
  expect_said(file_of(base, {j72, e6}), {}, last);
}

/** What saving @p doc as JPEG said, and the file. */
std::vector<std::string> save_said(const GIMG_Doc * doc, Bytes * file) {
  std::vector<std::string> out;
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&s), GIMG_OK);
  GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
  GIMG_Diagnostics said = GIMG_DIAGNOSTICS_INIT;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  report.diagnostics = &said;
  EXPECT_EQ(gimg_doc_save(doc, s, "jpeg", &o, &report), GIMG_OK);
  for (size_t i = 0; i < said.count; i++) {
    out.push_back(
        said.items[i].recommended_action ? said.items[i].recommended_action : "");
  }
  gimg_diagnostics_destroy(&said);
  const void * data = nullptr;
  size_t size = 0;
  EXPECT_EQ(gimg_stream_output_buffer(s, &data, &size), GIMG_OK);
  file->assign(static_cast<const uint8_t *>(data),
      static_cast<const uint8_t *>(data) + size);
  gimg_stream_destroy(s);
  return out;
}

/**
 * A JPEG has one JFIF APP0 and one Exif APP1, so a save of a document that
 * kept a damaged file's two writes the document's of each and says the rest
 * were dropped; the file it writes loads under strict. The control, one of
 * each, says nothing.
 */
TEST(JpegSegmentPlacement, ASaveWritesTheDocumentsJfifAndExifAndSaysTheRest) {
  const Base base = base_jpeg();
  const Bytes j72 = jfif_v(1, 2, 72);
  const Bytes j300 = jfif_v(1, 2, 300);
  const Bytes e6 = exif(ifd0(6), {});
  const Bytes e3 = exif(ifd0(3), {});
  const std::string jfif_dropped =
      "Format-specific metadata dropped: the document holds more than one "
      "JFIF APP0, as a damaged file can, and a JPEG has one; the JPEG writer "
      "writes the document's (the first raw block)";
  const std::string exif_dropped =
      "Exif dropped: the document holds more than one Exif APP1, as a damaged "
      "file can, and a JPEG has one; the JPEG writer writes the document's "
      "(the first raw block)";
  const GIMG_Load_Options last = GIMG_LOAD_OPTIONS_INIT; // the default
  // The control: one of each says nothing, and its Exif as written (a save
  // writes the orientation it applied as 1) is what the other must write.
  Bytes control_exif;
  {
    Loaded l;
    load(file_of(base, {j300, e6}), true, l);
    ASSERT_EQ(l.load, GIMG_OK);
    Bytes file;
    EXPECT_TRUE(save_said(l.doc, &file).empty());
    Loaded again;
    load(file, true, again);
    const std::vector<Bytes> ex = raw_blocks(again.doc, GIMG_JPEG_RAW_APP1_EXIF);
    ASSERT_EQ(ex.size(), 1u);
    control_exif = ex[0];
  }
  {
    Loaded l;
    load_with(file_of(base, {j72, j300, e6, e3}), last, l);
    ASSERT_EQ(l.load, GIMG_OK);
    Bytes file;
    EXPECT_EQ(save_said(l.doc, &file),
        (std::vector<std::string>{exif_dropped, jfif_dropped}));
    Loaded again;
    load(file, true, again);
    ASSERT_EQ(again.load, GIMG_OK);
    EXPECT_EQ(dpi_of(again.doc), 300u) << "the document's JFIF";
    EXPECT_EQ(raw_blocks(again.doc, GIMG_JPEG_RAW_APP0).size(), 1u);
    const std::vector<Bytes> ex = raw_blocks(again.doc, GIMG_JPEG_RAW_APP1_EXIF);
    ASSERT_EQ(ex.size(), 1u);
    EXPECT_EQ(ex[0], control_exif) << "the document's Exif, the first";
  }
}

/**
 * A JFIF APP0 or Exif APP1 after a segment that is not an APPn - a table,
 * a frame header, a comment - breaks both specifications, which put each
 * directly after SOI: damage, said and refused under strict. Every reader
 * still reads it there before the first scan (djpeg, ExifTool, Pillow and
 * ImageMagick give its density or orientation), and so does this. Until
 * 2026-11-30 it was read without a word. Behind another APP segment it is
 * read without a word (the order of JFIF and Exif, above).
 */
TEST(JpegSegmentPlacement, AJfifOrExifAfterANonAppSegmentIsReadAndSaid) {
  const Base base = base_jpeg();
  const Bytes j = jfif_v(1, 2, 300);
  const Bytes e = exif(ifd0(6), {});
  const Bytes com = seg(0xFE, {'h', 'i'});
  const Bytes icc_like = seg(0xE2, {'X', 'Y', 'Z', 0});
  GIMG_Load_Options o = GIMG_LOAD_OPTIONS_INIT;
  const struct {
    const char * name;
    Bytes file;
    std::vector<std::string> said;
    bool jfif_read, exif_read;
  } cases[] = {
      {"DQT, JFIF", placed(base, {}, 0xDB, j), {kJfifLate}, true, false},
      {"SOF, JFIF", placed(base, {}, 0xC0, j), {kJfifLate}, true, false},
      {"COM, JFIF", file_of(base, {com, j}), {kJfifLate}, true, false},
      {"DQT, Exif", placed(base, {}, 0xDB, e), {kExifLate}, false, true},
      {"SOF, Exif", placed(base, {}, 0xC0, e), {kExifLate}, false, true},
      {"COM, Exif", file_of(base, {com, e}), {kExifLate}, false, true},
      // The second, late one is the document's: djpeg, Pillow and
      // ImageMagick each give its density.
      {"JFIF, DQT, JFIF: late and a second",
          placed(base, {jfif_v(1, 2, 72)}, 0xDB, j),
          {kJfifLate, kJfifTwiceLast}, true, false},
      {"control: JFIF, COM", file_of(base, {j, com}), {}, true, false},
      {"control: APP2, JFIF, Exif", file_of(base, {icc_like, j, e}), {}, true,
          true},
      {"control: Exif, APP2, JFIF", file_of(base, {e, icc_like, j}), {}, true,
          true},
  };
  for (const auto & c : cases) {
    SCOPED_TRACE(c.name);
    expect_said(c.file, c.said, o);
    Loaded l;
    load_with(c.file, o, l);
    ASSERT_EQ(l.load, GIMG_OK);
    if (c.jfif_read) {
      EXPECT_EQ(dpi_of(l.doc), 300u);
    }
    if (c.exif_read) {
      EXPECT_EQ(orientation_of(l.doc), GIMG_ORIENTATION_ROTATE_90_CW);
    }
  }
  // The JFIF option for a segment after a scan does not reach one before it.
  GIMG_Load_Options ignore = GIMG_LOAD_OPTIONS_INIT;
  ignore.jpeg_app_after_scan = GIMG_JPEG_APP_AFTER_SCAN_IGNORE;
  expect_said(placed(base, {}, 0xC0, j), {kJfifLate}, ignore);
  Loaded l;
  load_with(placed(base, {}, 0xC0, j), ignore, l);
  EXPECT_EQ(dpi_of(l.doc), 300u);
}

/**
 * After a scan the readers part: djpeg and ExifTool read a JFIF APP0 there,
 * ExifTool and ImageMagick an Exif APP1, and Pillow neither (ImageMagick
 * leaves the JFIF one out). Damage either way. By default it is read; with
 * GIMG_JPEG_APP_AFTER_SCAN_IGNORE it is left out, said, and kept nowhere.
 */
TEST(JpegSegmentPlacement, AJfifOrExifAfterAScanIsReadOrLeftOutAsAsked) {
  const Base base = base_jpeg();
  const Bytes j = jfif_v(1, 2, 300);
  const Bytes e = exif(ifd0(6), {});
  GIMG_Load_Options read = GIMG_LOAD_OPTIONS_INIT;
  GIMG_Load_Options ignore = GIMG_LOAD_OPTIONS_INIT;
  ignore.jpeg_app_after_scan = GIMG_JPEG_APP_AFTER_SCAN_IGNORE;
  const Bytes fj = placed(base, {}, 0xDA, j);
  const Bytes fe = placed(base, {}, 0xDA, e);
  expect_said(fj, {kJfifLate}, read);
  expect_said(fe, {kExifLate}, read);
  expect_said(fj, {kJfifAfterScanOut}, ignore);
  expect_said(fe, {kExifAfterScanOut}, ignore);
  {
    Loaded l;
    load_with(fj, read, l);
    EXPECT_EQ(dpi_of(l.doc), 300u);
    EXPECT_EQ(raw_blocks(l.doc, GIMG_JPEG_RAW_APP0).size(), 1u);
    Loaded i;
    load_with(fj, ignore, i);
    EXPECT_EQ(dpi_of(i.doc), 0u);
    EXPECT_TRUE(raw_blocks(i.doc, GIMG_JPEG_RAW_APP0).empty());
  }
  {
    Loaded l;
    load_with(fe, read, l);
    EXPECT_EQ(orientation_of(l.doc), GIMG_ORIENTATION_ROTATE_90_CW);
    Loaded i;
    load_with(fe, ignore, i);
    EXPECT_NE(orientation_of(i.doc), GIMG_ORIENTATION_ROTATE_90_CW);
    EXPECT_TRUE(raw_blocks(i.doc, GIMG_JPEG_RAW_APP1_EXIF).empty());
  }
  // The same segments before the frame: read, nothing said, either way.
  expect_said(file_of(base, {j, e}), {}, ignore);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
