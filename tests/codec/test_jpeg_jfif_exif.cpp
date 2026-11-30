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
 * Every file here is built by hand: SOI, the segments in the order under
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

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
