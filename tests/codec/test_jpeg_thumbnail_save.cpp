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
 * What a JPEG save writes for a document's thumbnails once the caller has
 * touched them.
 *
 * A loaded JPEG's thumbnail items (Exif's IFD1 one, the JFIF APP0's, each
 * JFXX APP0's) each come from a segment the document keeps as a raw block.
 * Until 2026-11-30 the writer wrote the JFIF and JFXX blocks as they came,
 * whatever had become of the items: a caller who replaced a thumbnail, drew
 * on it, or removed it got the old one back in the file. And it rebuilt the
 * Exif one into an Exif made afresh from the orientation alone, dropping
 * every other tag (the camera, the dates, the GPS IFD) from every such
 * save, and re-encoding an untouched thumbnail each time.
 *
 * Now an item that still holds the raster its segment's bytes hold has those
 * bytes written again; one given another raster, or whose raster was written
 * to (a writable pointer, a colour change), is written from the raster - in
 * its segment's own form when that holds it, in another valid form when not,
 * and left out and said when none does; one that is gone takes its thumbnail
 * out of the file. The Exif keeps every tag either way.
 */

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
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
#include "../oracle_gate.h"

namespace {

using Bytes = std::vector<uint8_t>;

/** A raster of @p w x @p h in @p fmt, each byte from @p seed. */
GIMG_Raster * raster_of(uint32_t w, uint32_t h, const GIMG_Pixel_Format * fmt,
    uint32_t seed) {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create(w, h, fmt, GIMG_RASTER_OWNED, nullptr, 0, &r),
      GIMG_OK);
  uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r));
  const size_t n = gimg_raster_stride_bytes(r) * h;
  uint32_t x = seed * 2654435761u + 1u;
  for (size_t i = 0; i < n; i++) {
    x = x * 1103515245u + 12345u;
    px[i] = (uint8_t)(x >> 16);
  }
  if (fmt == &GIMG_PIXEL_RGBA8) {
    for (size_t i = 3; i < n; i += 4) {
      px[i] = 255;
    }
  }
  return r;
}

/** A smooth picture of @p w x @p h (a JPEG of it stays close to it). */
GIMG_Raster * smooth_of(uint32_t w, uint32_t h, uint32_t seed) {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create(w, h, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED,
                nullptr, 0, &r),
      GIMG_OK);
  uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r));
  for (uint32_t y = 0; y < h; y++) {
    for (uint32_t x = 0; x < w; x++) {
      uint8_t * p = px + (size_t)y * gimg_raster_stride_bytes(r) + 4u * x;
      p[0] = (uint8_t)(seed * 37u + x * 255u / (w > 1 ? w - 1 : 1));
      p[1] = (uint8_t)(seed * 11u + y * 255u / (h > 1 ? h - 1 : 1));
      p[2] = (uint8_t)(128u + seed);
      p[3] = 255;
    }
  }
  return r;
}

Bytes saved(const GIMG_Doc * doc, const GIMG_Save_Options * o,
    std::vector<std::string> * said = nullptr) {
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  report.diagnostics = &d;
  GIMG_Save_Options dflt = GIMG_SAVE_OPTIONS_INIT;
  EXPECT_EQ(gimg_doc_save(doc, out, "jpeg", o ? o : &dflt, &report), GIMG_OK);
  for (size_t i = 0; said && i < d.count; i++) {
    said->push_back(d.items[i].recommended_action ? d.items[i].recommended_action
                                                  : "");
  }
  gimg_diagnostics_destroy(&d);
  const void * data = nullptr;
  size_t size = 0;
  EXPECT_EQ(gimg_stream_output_buffer(out, &data, &size), GIMG_OK);
  Bytes b(static_cast<const uint8_t *>(data),
      static_cast<const uint8_t *>(data) + size);
  gimg_stream_destroy(out);
  return b;
}

/** A whole JPEG of @p r, from the library's own writer, its APP0 removed. */
Bytes jpeg_of(const GIMG_Raster * r) {
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_from_raster(r, &doc), GIMG_OK);
  const Bytes b = saved(doc, nullptr);
  gimg_doc_destroy(doc);
  size_t at = 2;
  while (at + 4 <= b.size() && b[at] == 0xFF && b[at + 1] >= 0xE0 &&
         b[at + 1] <= 0xEF) {
    at += 2 + (((size_t)b[at + 2] << 8) | b[at + 3]);
  }
  Bytes out(b.begin(), b.begin() + 2);
  out.insert(out.end(), b.begin() + (long)at, b.end());
  return out;
}

Bytes seg(uint8_t marker, const Bytes & payload) {
  Bytes s = {0xFF, marker, (uint8_t)((payload.size() + 2) >> 8),
      (uint8_t)(payload.size() + 2)};
  s.insert(s.end(), payload.begin(), payload.end());
  return s;
}

void be16(Bytes & b, uint32_t v) {
  b.push_back((uint8_t)(v >> 8));
  b.push_back((uint8_t)v);
}
void be32(Bytes & b, uint32_t v) {
  be16(b, v >> 16);
  be16(b, v & 0xFFFFu);
}

/** One big-endian TIFF entry: its tag, type, count and the value bytes
 * (inline when four or fewer, else laid out after the directory). */
struct Ent {
  uint16_t tag, type;
  uint32_t count;
  Bytes value;
};
Ent shrt(uint16_t tag, uint16_t v) { return {tag, 3, 1, {(uint8_t)(v >> 8), (uint8_t)v}}; }
Ent lng(uint16_t tag, uint32_t v) {
  return {tag, 4, 1, {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v}};
}
Ent ascii(uint16_t tag, const std::string & s) {
  Bytes v(s.begin(), s.end());
  v.push_back(0);
  return {tag, 2, (uint32_t)v.size(), v};
}
Ent rational(uint16_t tag, uint32_t n, uint32_t d) {
  Ent e{tag, 5, 1, {}};
  be32(e.value, n);
  be32(e.value, d);
  return e;
}

/** Lay out @p dirs (each a directory, chained as given by @p link: -1 none,
 * else the index of the directory IFD0's next field names) from offset
 * @p at. A LONG entry whose value is 0xD100 + k is replaced by directory k's
 * offset, 0xB10B is replaced by @p tail's offset. Returns the bytes and puts
 * each directory's offset in @p offs. */
Bytes lay_out(const std::vector<std::vector<Ent>> & dirs, int link,
    const Bytes & tail, uint32_t at, std::vector<uint32_t> & offs) {
  offs.assign(dirs.size(), 0);
  uint32_t cur = at;
  for (size_t d = 0; d < dirs.size(); d++) {
    offs[d] = cur;
    cur += 2 + 12 * (uint32_t)dirs[d].size() + 4;
    for (const Ent & e : dirs[d]) {
      if (e.value.size() > 4) {
        cur += (uint32_t)e.value.size() + (e.value.size() & 1);
      }
    }
  }
  const uint32_t tail_at = cur;
  Bytes out;
  for (size_t d = 0; d < dirs.size(); d++) {
    be16(out, (uint32_t)dirs[d].size());
    Bytes extra;
    uint32_t extra_at = offs[d] + 2 + 12 * (uint32_t)dirs[d].size() + 4;
    for (Ent e : dirs[d]) {
      if (e.type == 4 && e.value.size() == 4) {
        const uint32_t v = (uint32_t)e.value[0] << 24 | (uint32_t)e.value[1] << 16 |
            (uint32_t)e.value[2] << 8 | e.value[3];
        if (v >= 0xD100 && v < 0xD100 + dirs.size()) {
          e = lng(e.tag, offs[v - 0xD100]);
        }
        else if (v == 0xB10B) {
          e = lng(e.tag, tail_at);
        }
      }
      be16(out, e.tag);
      be16(out, e.type);
      be32(out, e.count);
      if (e.value.size() <= 4) {
        Bytes v = e.value;
        v.resize(4, 0);
        out.insert(out.end(), v.begin(), v.end());
      }
      else {
        be32(out, extra_at + (uint32_t)extra.size());
        extra.insert(extra.end(), e.value.begin(), e.value.end());
        if (e.value.size() & 1) {
          extra.push_back(0);
        }
      }
    }
    be32(out, d == 0 && link >= 0 ? offs[(size_t)link] : 0u);
    out.insert(out.end(), extra.begin(), extra.end());
  }
  out.insert(out.end(), tail.begin(), tail.end());
  return out;
}

/** A big-endian Exif APP1 a camera might write: IFD0 with the make, the
 * model and the date, an Exif IFD with the tags Exif 2.3 requires of a JPEG,
 * a GPS IFD, and IFD1 holding @p thumb as its JPEG thumbnail (ExifTool's
 * -validate finds nothing to say about it). */
Bytes camera_exif(const Bytes & thumb) {
  std::vector<std::vector<Ent>> dirs = {
      {ascii(0x010F, "Ghoti Test Camera"), ascii(0x0110, "Model Seven"),
          shrt(0x0112, 1), rational(0x011A, 72, 1), rational(0x011B, 72, 1),
          shrt(0x0128, 2), ascii(0x0132, "2026:11:30 12:00:00"),
          shrt(0x0213, 1), lng(0x8769, 0xD101), lng(0x8825, 0xD102)},
      {rational(0x829A, 1, 250), {0x9000, 7, 4, {'0', '2', '3', '0'}},
          ascii(0x9003, "2026:11:30 11:59:58"), {0x9101, 7, 4, {1, 2, 3, 0}},
          shrt(0xA001, 1), shrt(0xA002, 32), shrt(0xA003, 16)},
      {{0x0000, 1, 4, {2, 3, 0, 0}}, ascii(0x0001, "N")},
      {shrt(0x0103, 6), rational(0x011A, 72, 1), rational(0x011B, 72, 1),
          shrt(0x0128, 2), lng(0x0201, 0xB10B),
          lng(0x0202, (uint32_t)thumb.size())},
  };
  std::vector<uint32_t> offs;
  const Bytes body = lay_out(dirs, 3, thumb, 8, offs);
  Bytes p = {'E', 'x', 'i', 'f', 0, 0, 'M', 'M', 0, 42, 0, 0, 0, 8};
  p.insert(p.end(), body.begin(), body.end());
  return seg(0xE1, p);
}

/** The pieces of the file the tests here start from. */
struct Source {
  Bytes jfif_rgb, rgb3, palette, idx, jfxx_jpeg, exif_jpeg;
  Bytes file;
  Source() {
    for (int i = 0; i < 12; i++) jfif_rgb.push_back((uint8_t)(20 * i + 7));
    for (int i = 0; i < 18; i++) rgb3.push_back((uint8_t)(13 * i + 5));
    for (int i = 0; i < 256; i++) {
      palette.push_back((uint8_t)i);
      palette.push_back((uint8_t)(255 - i));
      palette.push_back((uint8_t)(3 * i));
    }
    idx = {0, 9, 99, 250, 251, 252};
    GIMG_Raster * a = raster_of(16, 8, &GIMG_PIXEL_RGBA8, 1);
    GIMG_Raster * b = raster_of(8, 8, &GIMG_PIXEL_RGBA8, 2);
    jfxx_jpeg = jpeg_of(a);
    exif_jpeg = jpeg_of(b);
    gimg_raster_destroy(a);
    gimg_raster_destroy(b);
    GIMG_Raster * m = raster_of(32, 16, &GIMG_PIXEL_RGBA8, 3);
    const Bytes main = jpeg_of(m);
    gimg_raster_destroy(m);
    Bytes jfif = {'J', 'F', 'I', 'F', 0, 1, 2, 1, 0, 72, 0, 72, 2, 2};
    jfif.insert(jfif.end(), jfif_rgb.begin(), jfif_rgb.end());
    Bytes x13 = {'J', 'F', 'X', 'X', 0, 0x13, 3, 2};
    x13.insert(x13.end(), rgb3.begin(), rgb3.end());
    Bytes x11 = {'J', 'F', 'X', 'X', 0, 0x11, 3, 2};
    x11.insert(x11.end(), palette.begin(), palette.end());
    x11.insert(x11.end(), idx.begin(), idx.end());
    Bytes x10 = {'J', 'F', 'X', 'X', 0, 0x10};
    x10.insert(x10.end(), jfxx_jpeg.begin(), jfxx_jpeg.end());
    file = {0xFF, 0xD8};
    for (const Bytes & s : {seg(0xE0, jfif), seg(0xE0, x13), seg(0xE0, x11),
             seg(0xE0, x10), camera_exif(exif_jpeg)}) {
      file.insert(file.end(), s.begin(), s.end());
    }
    file.insert(file.end(), main.begin() + 2, main.end());
  }
};

// Items in a load of Source::file: Exif's first, then JFIF's, then each JFXX.
enum { EXIF = 1, JFIF = 2, X13 = 3, X11 = 4, X10 = 5, ITEMS = 6 };

GIMG_Doc * load(const Bytes & file, bool strict = true,
    std::vector<std::string> * said = nullptr) {
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Load_Options o = GIMG_LOAD_OPTIONS_INIT;
  o.strict = strict ? 1 : 0;
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_load(s, &o, &d, &doc), GIMG_OK);
  for (size_t i = 0; said && i < d.count; i++) {
    said->push_back(d.items[i].recommended_action ? d.items[i].recommended_action
                                                  : "");
  }
  gimg_diagnostics_destroy(&d);
  gimg_stream_destroy(s);
  return doc;
}

std::vector<Bytes> blocks(const GIMG_Doc * doc, uint32_t id) {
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

/** An item's pixels as RGB triples (alpha left out). */
std::vector<uint32_t> rgb_of(const GIMG_Raster * r) {
  std::vector<uint32_t> out;
  const GIMG_Pixel_Format * f = gimg_raster_format(r);
  const uint8_t * px = static_cast<const uint8_t *>(gimg_raster_pixels_const(r));
  const size_t n = f->channel_count;
  for (uint32_t y = 0; y < gimg_raster_height(r); y++) {
    for (uint32_t x = 0; x < gimg_raster_width(r); x++) {
      const uint8_t * p = px + (size_t)y * gimg_raster_stride_bytes(r) + x * n;
      out.push_back(n >= 3 ? (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2]
                           : (uint32_t)p[0] * 0x010101u);
    }
  }
  return out;
}

std::vector<uint32_t> item_rgb(const GIMG_Doc * doc, size_t i) {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_item_decode(gimg_doc_item(doc, i), nullptr, &r), GIMG_OK);
  std::vector<uint32_t> out = r ? rgb_of(r) : std::vector<uint32_t>();
  gimg_raster_destroy(r);
  return out;
}

/** The largest difference of any sample between two pictures. */
int max_diff(const std::vector<uint32_t> & a, const std::vector<uint32_t> & b) {
  int m = a.size() == b.size() ? 0 : 999;
  for (size_t i = 0; i < a.size() && i < b.size(); i++) {
    for (int s = 0; s < 24; s += 8) {
      m = std::max(m, std::abs((int)((a[i] >> s) & 255) - (int)((b[i] >> s) & 255)));
    }
  }
  return m;
}

bool has(const Bytes & hay, const Bytes & needle) {
  return std::search(hay.begin(), hay.end(), needle.begin(), needle.end()) !=
      hay.end();
}
bool has(const Bytes & hay, const std::string & needle) {
  return has(hay, Bytes(needle.begin(), needle.end()));
}

const char * const kTags[] = {"Ghoti Test Camera", "Model Seven",
    "2026:11:30 12:00:00", "2026:11:30 11:59:58"};

} // namespace

/**
 * Untouched, every thumbnail goes back as it came: each JFIF and JFXX block
 * byte for byte, and the Exif APP1 byte for byte (its orientation is
 * already 1), its JPEG thumbnail not re-encoded and every tag kept. Until
 * 2026-11-30 the Exif was rebuilt from the orientation and a re-encoded
 * thumbnail, and the make, model, dates and GPS IFD were dropped.
 */
TEST(JpegThumbnailSave, AnUntouchedThumbnailGoesBackAsItCame) {
  const Source src;
  GIMG_Doc * doc = load(src.file);
  ASSERT_NE(doc, nullptr);
  ASSERT_EQ(gimg_doc_item_count(doc), (size_t)ITEMS);
  std::vector<std::string> said;
  const Bytes out = saved(doc, nullptr, &said);
  EXPECT_TRUE(said.empty()) << said[0];
  GIMG_Doc * again = load(out);
  ASSERT_NE(again, nullptr);
  for (uint32_t id : {GIMG_JPEG_RAW_APP0, GIMG_JPEG_RAW_APP0_JFXX,
           GIMG_JPEG_RAW_APP1_EXIF}) {
    SCOPED_TRACE(id);
    EXPECT_EQ(blocks(again, id), blocks(doc, id));
  }
  EXPECT_TRUE(has(out, src.exif_jpeg)) << "the Exif thumbnail's own bytes";
  for (const char * t : kTags) {
    EXPECT_TRUE(has(out, t)) << t;
  }
  for (size_t i = 1; i < ITEMS; i++) {
    EXPECT_EQ(item_rgb(again, i), item_rgb(doc, i)) << i;
  }
  gimg_doc_destroy(again);
  gimg_doc_destroy(doc);
}

/**
 * A thumbnail given another raster is written from it, in its segment's own
 * form - JFIF three bytes a pixel, JFXX 0x13, a palette JFXX as 0x13 (the
 * same pixels), JFXX and Exif as a JPEG - and the others go back as they
 * came. The Exif keeps its tags.
 */
TEST(JpegThumbnailSave, AReplacedThumbnailIsWrittenFromItsRaster) {
  const Source src;
  for (size_t which = 1; which < ITEMS; which++) {
    SCOPED_TRACE("item " + std::to_string(which));
    GIMG_Doc * doc = load(src.file);
    ASSERT_NE(doc, nullptr);
    GIMG_Raster * fresh = which == EXIF || which == X10
        ? smooth_of(16, 8, 40 + (uint32_t)which)
        : raster_of(5, 4, &GIMG_PIXEL_RGBA8, 40 + (uint32_t)which);
    const std::vector<uint32_t> want = rgb_of(fresh);
    ASSERT_EQ(gimg_item_set_raster(gimg_doc_item(doc, which), fresh), GIMG_OK);
    std::vector<std::string> said;
    const Bytes out = saved(doc, nullptr, &said);
    EXPECT_TRUE(said.empty()) << said[0];
    GIMG_Doc * again = load(out);
    ASSERT_NE(again, nullptr);
    ASSERT_EQ(gimg_doc_item_count(again), (size_t)ITEMS);
    const std::vector<uint32_t> got = item_rgb(again, which);
    if (which == EXIF || which == X10) {
      EXPECT_LE(max_diff(got, want), 12) << "a JPEG of the new raster";
      EXPECT_EQ(got.size(), want.size());
    }
    else {
      EXPECT_EQ(got, want) << "three bytes a pixel, exactly";
    }
    for (size_t i = 1; i < ITEMS; i++) {
      if (i != which) {
        EXPECT_EQ(item_rgb(again, i), item_rgb(doc, i)) << "item " << i;
      }
    }
    if (which == X11) {
      const std::vector<Bytes> x = blocks(again, GIMG_JPEG_RAW_APP0_JFXX);
      ASSERT_EQ(x.size(), 3u);
      EXPECT_EQ(x[1][5], 0x13) << "a palette one is written three bytes a pixel";
    }
    if (which != EXIF) {
      EXPECT_EQ(blocks(again, GIMG_JPEG_RAW_APP1_EXIF),
          blocks(doc, GIMG_JPEG_RAW_APP1_EXIF));
    }
    for (const char * t : kTags) {
      EXPECT_TRUE(has(out, t)) << t;
    }
    gimg_doc_destroy(again);
    gimg_doc_destroy(doc);
  }
}

/**
 * Written to in place through gimg_raster_pixels(), or given another colour
 * description, a thumbnail is written from its raster too: the library
 * cannot see what a writable pointer did, so asking for one is a change.
 * Read through gimg_raster_pixels_const(), it goes back as it came.
 */
TEST(JpegThumbnailSave, AThumbnailWrittenToInPlaceIsWrittenFromItsRaster) {
  const Source src;
  {
    GIMG_Doc * doc = load(src.file);
    GIMG_Raster * r = gimg_item_raster(gimg_doc_item(doc, X13));
    ASSERT_NE(r, nullptr);
    uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r));
    px[0] = 255;
    px[1] = 0;
    px[2] = 128;
    const std::vector<uint32_t> want = rgb_of(r);
    const Bytes out = saved(doc, nullptr);
    GIMG_Doc * again = load(out);
    EXPECT_EQ(item_rgb(again, X13), want);
    EXPECT_EQ(item_rgb(again, X13)[0], 0xFF0080u);
    gimg_doc_destroy(again);
    gimg_doc_destroy(doc);
  }
  {
    GIMG_Doc * doc = load(src.file);
    GIMG_Raster * r = gimg_item_raster(gimg_doc_item(doc, X10));
    GCOL_Color_Info info = *gimg_raster_color_info_const(r);
    ASSERT_EQ(gimg_raster_set_color_info(r, &info), GIMG_OK);
    const Bytes out = saved(doc, nullptr);
    GIMG_Doc * again = load(out);
    EXPECT_NE(blocks(again, GIMG_JPEG_RAW_APP0_JFXX)[2],
        blocks(doc, GIMG_JPEG_RAW_APP0_JFXX)[2])
        << "re-encoded from the raster";
    gimg_doc_destroy(again);
    gimg_doc_destroy(doc);
  }
  {
    GIMG_Doc * doc = load(src.file);
    for (size_t i = 1; i < ITEMS; i++) {
      (void)gimg_raster_pixels_const(gimg_item_raster(gimg_doc_item(doc, i)));
    }
    const Bytes out = saved(doc, nullptr);
    GIMG_Doc * again = load(out);
    EXPECT_EQ(blocks(again, GIMG_JPEG_RAW_APP0_JFXX),
        blocks(doc, GIMG_JPEG_RAW_APP0_JFXX));
    EXPECT_EQ(blocks(again, GIMG_JPEG_RAW_APP1_EXIF),
        blocks(doc, GIMG_JPEG_RAW_APP1_EXIF));
    gimg_doc_destroy(again);
    gimg_doc_destroy(doc);
  }
}

/**
 * Removed, a thumbnail leaves the file: the JFIF APP0 is written without
 * one, the JFXX segments are not written, and the Exif keeps its tags and
 * loses IFD1 - its old thumbnail's bytes are not left behind in it either.
 * Nothing is reported: the caller removed them.
 */
TEST(JpegThumbnailSave, ARemovedThumbnailLeavesTheFile) {
  const Source src;
  GIMG_Doc * doc = load(src.file);
  ASSERT_EQ(gimg_doc_set_item_count(doc, 1), GIMG_OK);
  std::vector<std::string> said;
  const Bytes out = saved(doc, nullptr, &said);
  EXPECT_TRUE(said.empty()) << said[0];
  GIMG_Doc * again = load(out);
  ASSERT_NE(again, nullptr);
  EXPECT_EQ(gimg_doc_item_count(again), 1u);
  EXPECT_TRUE(blocks(again, GIMG_JPEG_RAW_APP0_JFXX).empty());
  const std::vector<Bytes> j = blocks(again, GIMG_JPEG_RAW_APP0);
  ASSERT_EQ(j.size(), 1u);
  EXPECT_EQ(j[0].size(), 14u);
  EXPECT_FALSE(has(out, Bytes(src.exif_jpeg.begin() + 2, src.exif_jpeg.end())))
      << "the old Exif thumbnail is not in the file";
  for (const char * t : kTags) {
    EXPECT_TRUE(has(out, t)) << t;
  }
  gimg_doc_destroy(again);
  gimg_doc_destroy(doc);
}

/**
 * A thumbnail no form of its segment holds: a JFIF one past 255 wide moves
 * into a JFXX JPEG behind the JFIF APP0 (JFIF 1.02's place for it); one no
 * form holds - noise at quality 100, past 65,533 bytes as a JPEG and past 255
 * as three bytes a pixel - is left out and said, the others written; the
 * Exif one too large for its APP1 leaves the Exif without IFD1, its tags
 * kept, and is said.
 */
TEST(JpegThumbnailSave, AThumbnailNoFormHoldsMovesOrIsLeftOutAndSaid) {
  const Source src;
  GIMG_Save_Options q100 = GIMG_SAVE_OPTIONS_INIT;
  q100.exif_thumbnail_quality = 100;
  {
    GIMG_Doc * doc = load(src.file);
    GIMG_Raster * wide = smooth_of(300, 2, 7);
    const std::vector<uint32_t> want = rgb_of(wide);
    ASSERT_EQ(gimg_item_set_raster(gimg_doc_item(doc, JFIF), wide), GIMG_OK);
    std::vector<std::string> said;
    const Bytes out = saved(doc, nullptr, &said);
    EXPECT_TRUE(said.empty()) << said[0];
    GIMG_Doc * again = load(out);
    ASSERT_NE(again, nullptr);
    ASSERT_EQ(gimg_doc_item_count(again), (size_t)ITEMS);
    EXPECT_EQ(blocks(again, GIMG_JPEG_RAW_APP0)[0].size(), 14u);
    const std::vector<Bytes> x = blocks(again, GIMG_JPEG_RAW_APP0_JFXX);
    ASSERT_EQ(x.size(), 4u);
    EXPECT_EQ(x[0][5], 0x10) << "the moved one first, directly behind JFIF";
    // Items: Exif, then each JFXX in file order (the JFIF APP0 holds none).
    EXPECT_LE(max_diff(item_rgb(again, 2), want), 12);
    gimg_doc_destroy(again);
    gimg_doc_destroy(doc);
  }
  const std::string jfxx_said =
      "Items dropped: a thumbnail no JFIF or JFXX segment can hold (past "
      "65,533 bytes in every form JFIF 1.02 gives, or in a pixel format none "
      "of them takes) was left out";
  const std::string exif_said =
      "Items dropped: a thumbnail Exif's IFD1 cannot hold (with it the Exif "
      "APP1 would pass 65,533 bytes, or its raster is in a form the Exif "
      "thumbnail writer does not take) was left out";
  for (size_t which : {(size_t)X13, (size_t)EXIF}) {
    SCOPED_TRACE("item " + std::to_string(which));
    GIMG_Doc * doc = load(src.file);
    ASSERT_EQ(gimg_item_set_raster(gimg_doc_item(doc, which),
                  raster_of(255, 255, &GIMG_PIXEL_RGBA8, 9)),
        GIMG_OK);
    std::vector<std::string> said;
    const Bytes out = saved(doc, &q100, &said);
    EXPECT_EQ(said, std::vector<std::string>{which == EXIF ? exif_said : jfxx_said});
    GIMG_Doc * again = load(out);
    ASSERT_NE(again, nullptr);
    EXPECT_EQ(gimg_doc_item_count(again), (size_t)ITEMS - 1u);
    for (const char * t : kTags) {
      EXPECT_TRUE(has(out, t)) << t;
    }
    gimg_doc_destroy(again);
    gimg_doc_destroy(doc);
  }
}

/**
 * A copy of the document carries what the original does: its thumbnails go
 * back as they came, and the save is the original's byte for byte.
 */
TEST(JpegThumbnailSave, ACopyWritesWhatTheOriginalWrites) {
  const Source src;
  GIMG_Doc * doc = load(src.file);
  // The copy is of what the document holds, so the picture is attached first.
  GIMG_Raster * main = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &main), GIMG_OK);
  ASSERT_EQ(gimg_item_set_raster(gimg_doc_item(doc, 0), main), GIMG_OK);
  GIMG_Doc * copy = nullptr;
  ASSERT_EQ(gimg_doc_copy(doc, &copy), GIMG_OK);
  EXPECT_EQ(saved(copy, nullptr), saved(doc, nullptr));
  gimg_doc_destroy(copy);
  gimg_doc_destroy(doc);
}

/**
 * A thumbnail a caller adds to a JPEG whose Exif had none goes into that
 * Exif's IFD1, its tags kept; one past the second has no place and is said.
 */
TEST(JpegThumbnailSave, AnAddedThumbnailGoesIntoTheDocumentsExif) {
  const Source src;
  GIMG_Raster * m = raster_of(16, 16, &GIMG_PIXEL_RGBA8, 11);
  Bytes main = jpeg_of(m);
  gimg_raster_destroy(m);
  // SOI, the camera's Exif without IFD1 (its IFD0's link cleared), the rest.
  Bytes e = camera_exif(src.exif_jpeg);
  GIMG_Doc * probe = nullptr;
  {
    Bytes f = {0xFF, 0xD8};
    f.insert(f.end(), e.begin(), e.end());
    f.insert(f.end(), main.begin() + 2, main.end());
    probe = load(f);
    ASSERT_EQ(gimg_doc_set_item_count(probe, 1), GIMG_OK);
  }
  const Bytes no_thumb = saved(probe, nullptr);
  gimg_doc_destroy(probe);
  GIMG_Doc * doc = load(no_thumb);
  ASSERT_EQ(gimg_doc_item_count(doc), 1u);
  ASSERT_EQ(gimg_doc_set_item_count(doc, 2), GIMG_OK);
  GIMG_Raster * t = raster_of(6, 4, &GIMG_PIXEL_RGBA8, 12);
  const std::vector<uint32_t> want = rgb_of(t);
  ASSERT_EQ(gimg_item_set_raster(gimg_doc_item(doc, 1), t), GIMG_OK);
  ASSERT_EQ(gimg_item_set_role(gimg_doc_item(doc, 1), GIMG_ITEM_THUMBNAIL, 0),
      GIMG_OK);
  GIMG_Save_Options unc = GIMG_SAVE_OPTIONS_INIT;
  unc.exif_thumbnail_format = GIMG_EXIF_THUMB_FORMAT_UNCOMPRESSED;
  std::vector<std::string> said;
  const Bytes out = saved(doc, &unc, &said);
  EXPECT_TRUE(said.empty()) << said[0];
  GIMG_Doc * again = load(out);
  ASSERT_EQ(gimg_doc_item_count(again), 2u);
  EXPECT_EQ(item_rgb(again, 1), want);
  for (const char * tag : kTags) {
    EXPECT_TRUE(has(out, tag)) << tag;
  }
  gimg_doc_destroy(again);
  gimg_doc_destroy(doc);
}

/**
 * JFXX is JFIF 1.02's, so a save that writes a JFXX segment writes a JFIF
 * APP0 of 1.02 or later in front of it: a document whose JFIF APP0 said
 * 1.01 (damage, reported at load), or that had none, saves a file a strict
 * load takes without a word.
 */
TEST(JpegThumbnailSave, AJfxxSegmentIsWrittenBehindAJfifOfVersion102) {
  const Source src;
  GIMG_Raster * m = raster_of(16, 16, &GIMG_PIXEL_RGBA8, 21);
  const Bytes main = jpeg_of(m);
  gimg_raster_destroy(m);
  Bytes x13 = {'J', 'F', 'X', 'X', 0, 0x13, 3, 2};
  x13.insert(x13.end(), src.rgb3.begin(), src.rgb3.end());
  const Bytes j101 = {'J', 'F', 'I', 'F', 0, 1, 1, 1, 0, 72, 0, 72, 0, 0};
  for (bool with_jfif : {true, false}) {
    SCOPED_TRACE(with_jfif ? "JFIF 1.01, JFXX" : "JFXX alone");
    Bytes f = {0xFF, 0xD8};
    if (with_jfif) {
      const Bytes s = seg(0xE0, j101);
      f.insert(f.end(), s.begin(), s.end());
    }
    const Bytes s = seg(0xE0, x13);
    f.insert(f.end(), s.begin(), s.end());
    f.insert(f.end(), main.begin() + 2, main.end());
    std::vector<std::string> load_said;
    GIMG_Doc * doc = load(f, false, &load_said);
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(load_said.size(), 1u) << "the JFXX's place is damage";
    ASSERT_EQ(gimg_doc_item_count(doc), 2u);
    const Bytes out = saved(doc, nullptr);
    std::vector<std::string> said;
    GIMG_Doc * again = load(out, true, &said);
    ASSERT_NE(again, nullptr) << (said.empty() ? "" : said[0]);
    EXPECT_TRUE(said.empty());
    const std::vector<Bytes> j = blocks(again, GIMG_JPEG_RAW_APP0);
    ASSERT_EQ(j.size(), 1u);
    EXPECT_EQ(j[0][5], 1);
    EXPECT_EQ(j[0][6], 2);
    EXPECT_EQ(item_rgb(again, 1), item_rgb(doc, 1));
    gimg_doc_destroy(again);
    gimg_doc_destroy(doc);
  }
}

/**
 * A JPEG written without a JFIF header (CMYK here, with its Adobe marker)
 * has no place for a JFIF or JFXX thumbnail - a JFXX segment stands behind
 * the JFIF APP0 - so they are left out and said, and the file loads under
 * strict; the Exif one is written.
 */
TEST(JpegThumbnailSave, WithoutAJfifHeaderTheJfifAndJfxxThumbnailsAreSaid) {
  const Source src;
  GIMG_Doc * doc = load(src.file);
  ASSERT_EQ(gimg_item_set_raster(gimg_doc_item(doc, 0),
                raster_of(16, 16, &GIMG_PIXEL_CMYK8, 5)),
      GIMG_OK);
  std::vector<std::string> said;
  const Bytes out = saved(doc, nullptr, &said);
  EXPECT_NE(std::find(said.begin(), said.end(),
                "Items dropped: a JPEG of this color model or coding is "
                "written without a JFIF header, and the JFIF and JFXX "
                "thumbnails stand in one"),
      said.end());
  std::vector<std::string> load_said;
  GIMG_Doc * again = load(out, true, &load_said);
  ASSERT_NE(again, nullptr) << (load_said.empty() ? "" : load_said[0]);
  EXPECT_TRUE(blocks(again, GIMG_JPEG_RAW_APP0).empty());
  EXPECT_TRUE(blocks(again, GIMG_JPEG_RAW_APP0_JFXX).empty());
  EXPECT_EQ(gimg_doc_item_count(again), 2u) << "the Exif thumbnail";
  gimg_doc_destroy(again);
  gimg_doc_destroy(doc);
}

namespace {

/** IFD1 of an Exif APP1 payload ("Exif\0\0" and a TIFF header): the first
 * value of each SHORT or LONG entry, each RATIONAL, and the TIFF bytes. */
struct Ifd1 {
  bool found = false;
  std::map<uint16_t, uint32_t> value;
  std::map<uint16_t, std::pair<uint32_t, uint32_t>> rational;
  Bytes tiff;
};

Ifd1 ifd1_of(const Bytes & app1) {
  Ifd1 d;
  if (app1.size() < 14 || std::memcmp(app1.data(), "Exif\0\0", 6) != 0) {
    return d;
  }
  d.tiff.assign(app1.begin() + 6, app1.end());
  const Bytes & t = d.tiff;
  const bool le = t[0] == 'I';
  auto u16 = [&](size_t o) -> uint32_t {
    return o + 2 > t.size() ? 0u
        : le ? (uint32_t)t[o] | (uint32_t)t[o + 1] << 8
             : (uint32_t)t[o] << 8 | t[o + 1];
  };
  auto u32 = [&](size_t o) -> uint32_t {
    return le ? u16(o) | u16(o + 2) << 16 : u16(o) << 16 | u16(o + 2);
  };
  const uint32_t ifd0 = u32(4);
  const uint32_t ifd1 = u32(ifd0 + 2 + 12 * u16(ifd0));
  if (ifd1 == 0 || ifd1 + 2 > t.size()) {
    return d;
  }
  d.found = true;
  for (uint32_t i = 0; i < u16(ifd1); i++) {
    const size_t e = ifd1 + 2 + 12 * (size_t)i;
    const uint16_t tag = (uint16_t)u16(e);
    const uint32_t type = u16(e + 2);
    if (type == 3) {
      d.value[tag] = u16(e + 8);
    }
    else if (type == 4) {
      d.value[tag] = u32(e + 8);
    }
    else if (type == 5) {
      const uint32_t at = u32(e + 8);
      d.rational[tag] = {u32(at), u32(at + 4)};
    }
  }
  return d;
}

/** IFD1's Compression in an Exif APP1 payload, or 0 when it has no IFD1 or
 * none can be read. */
uint16_t ifd1_compression(const Bytes & app1) {
  const Ifd1 d = ifd1_of(app1);
  const auto it = d.value.find(0x0103);
  return it == d.value.end() ? 0u : (uint16_t)it->second;
}

/** The bytes IFD1's JPEGInterchangeFormat and its length name, or none. */
Bytes ifd1_jpeg(const Bytes & app1) {
  const Ifd1 d = ifd1_of(app1);
  const auto at = d.value.find(0x0201);
  const auto n = d.value.find(0x0202);
  if (at == d.value.end() || n == d.value.end() ||
      (size_t)at->second + n->second > d.tiff.size()) {
    return {};
  }
  return Bytes(d.tiff.begin() + at->second,
      d.tiff.begin() + at->second + n->second);
}

/** A JPEG of @p r as jpeg_of() makes one, with @p o's options. */
Bytes jpeg_with(const GIMG_Raster * r, const GIMG_Save_Options & o) {
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_from_raster(r, &doc), GIMG_OK);
  const Bytes b = saved(doc, &o);
  gimg_doc_destroy(doc);
  return b;
}

/** @p jpeg cut as TIFF TechNote 2 stores a JPEG strip whose tables are
 * hoisted out: its DQT and DHT segments as a table-specification stream
 * (SOI, tables, EOI) for JPEGTables, and the rest - SOI, the frame header
 * and the scan - as the strip, an abbreviated stream (T.81 B.4). */
void split_tables(const Bytes & jpeg, Bytes * tables, Bytes * strip) {
  *tables = {0xFF, 0xD8};
  *strip = {0xFF, 0xD8};
  size_t at = 2;
  while (at + 4 <= jpeg.size() && jpeg[at] == 0xFF && jpeg[at + 1] != 0xDA) {
    const size_t len = 2 + ((size_t)jpeg[at + 2] << 8 | jpeg[at + 3]);
    Bytes & to = jpeg[at + 1] == 0xDB || jpeg[at + 1] == 0xC4 ? *tables : *strip;
    to.insert(to.end(), jpeg.begin() + (long)at, jpeg.begin() + (long)(at + len));
    at += len;
  }
  strip->insert(strip->end(), jpeg.begin() + (long)at, jpeg.end());
  tables->push_back(0xFF);
  tables->push_back(0xD9);
}

/** @p jpeg with every AC table taken out of its DHT segments: a stream that
 * leans on a reader's default (Annex K) tables, as motion-JPEG frames do.
 * This library's writer codes with Annex K's tables, so a gray picture's
 * stream still decodes to the same pixels with the default put back. */
Bytes without_ac_tables(const Bytes & jpeg) {
  Bytes out = {0xFF, 0xD8};
  size_t at = 2;
  while (at + 4 <= jpeg.size() && jpeg[at] == 0xFF && jpeg[at + 1] != 0xDA) {
    const size_t len = 2 + ((size_t)jpeg[at + 2] << 8 | jpeg[at + 3]);
    if (jpeg[at + 1] != 0xC4) {
      out.insert(out.end(), jpeg.begin() + (long)at, jpeg.begin() + (long)(at + len));
    }
    else {
      Bytes keep;
      size_t k = at + 4;
      while (k + 17 <= at + len) {
        size_t codes = 0;
        for (size_t i = 1; i <= 16; i++) {
          codes += jpeg[k + i];
        }
        if ((jpeg[k] >> 4) == 0) {
          keep.insert(keep.end(), jpeg.begin() + (long)k,
              jpeg.begin() + (long)(k + 17 + codes));
        }
        k += 17 + codes;
      }
      if (!keep.empty()) {
        const Bytes s = seg(0xC4, keep);
        out.insert(out.end(), s.begin(), s.end());
      }
    }
    at += len;
  }
  out.insert(out.end(), jpeg.begin() + (long)at, jpeg.end());
  return out;
}

/** @p jpeg from its SOS marker on: the entropy-coded data, which a stream
 * not re-encoded carries unchanged. */
Bytes scan_of(const Bytes & jpeg) {
  size_t at = 2;
  while (at + 4 <= jpeg.size() && jpeg[at] == 0xFF && jpeg[at + 1] != 0xDA) {
    at += 2 + ((size_t)jpeg[at + 2] << 8 | jpeg[at + 3]);
  }
  return Bytes(jpeg.begin() + (long)at, jpeg.end());
}

/** A file whose Exif IFD1 holds a TIFF TechNote 2 thumbnail: Compression 7,
 * @p strips (one or several), @p tables as JPEGTables when not empty, and a
 * resolution of 300 dots per inch; IFD0 names a camera, and it and the Exif
 * IFD hold what Exif requires. *@p payload (when given) is the APP1
 * payload. */
Bytes tn2_file(const Bytes & tables, const std::vector<Bytes> & strips,
    Bytes * payload = nullptr, const std::vector<Ent> & extra = {}) {
  Bytes tail;
  std::vector<uint32_t> at;
  for (const Bytes & s : strips) {
    at.push_back((uint32_t)tail.size());
    tail.insert(tail.end(), s.begin(), s.end());
  }
  auto dirs_at = [&](uint32_t tail_at) {
    std::vector<Ent> ifd1;
    for (const Ent & e : extra) {
      if (e.tag < 0x0103) {
        ifd1.push_back(e); // ImageWidth, ImageLength: before Compression
      }
    }
    ifd1.push_back(shrt(0x0103, 7));
    if (strips.size() == 1) {
      ifd1.push_back(lng(0x0111, 0xB10B));
      ifd1.push_back(lng(0x0117, (uint32_t)strips[0].size()));
    }
    else {
      Ent off{0x0111, 4, (uint32_t)strips.size(), {}};
      Ent len{0x0117, 4, (uint32_t)strips.size(), {}};
      for (size_t i = 0; i < strips.size(); i++) {
        be32(off.value, tail_at + at[i]);
        be32(len.value, (uint32_t)strips[i].size());
      }
      ifd1.push_back(off);
      ifd1.push_back(len);
    }
    for (const Ent & e : extra) {
      if (e.tag > 0x0111 && e.tag < 0x0117) {
        ifd1.push_back(e); // RowsPerStrip, between the strip tags
      }
    }
    std::sort(ifd1.begin(), ifd1.end(),
        [](const Ent & a, const Ent & b) { return a.tag < b.tag; });
    ifd1.push_back(rational(0x011A, 300, 1));
    ifd1.push_back(rational(0x011B, 300, 1));
    ifd1.push_back(shrt(0x0128, 2));
    if (!tables.empty()) {
      ifd1.push_back({0x015B, 7, (uint32_t)tables.size(), tables});
    }
    // IFD0 and the Exif IFD as camera_exif() has them (every tag Exif 2.3
    // requires of a JPEG), so ExifTool's -validate has only IFD1 to judge.
    return std::vector<std::vector<Ent>>{
        {ascii(0x010F, "Ghoti Test Camera"), ascii(0x0110, "Model Seven"),
            shrt(0x0112, 1), rational(0x011A, 72, 1), rational(0x011B, 72, 1),
            shrt(0x0128, 2), ascii(0x0132, "2026:11:30 12:00:00"),
            shrt(0x0213, 1), lng(0x8769, 0xD101)},
        {rational(0x829A, 1, 250), {0x9000, 7, 4, {'0', '2', '3', '0'}},
            ascii(0x9003, "2026:11:30 11:59:58"), {0x9101, 7, 4, {1, 2, 3, 0}},
            shrt(0xA001, 1), shrt(0xA002, 32), shrt(0xA003, 16)},
        ifd1,
    };
  };
  std::vector<uint32_t> offs;
  // Laid out twice: the second time with the strips' offsets, which the
  // first gives (nothing before the tail depends on them).
  const Bytes first = lay_out(dirs_at(0), 2, tail, 8, offs);
  const Bytes body = lay_out(
      dirs_at(8u + (uint32_t)(first.size() - tail.size())), 2, tail, 8, offs);
  Bytes p = {'E', 'x', 'i', 'f', 0, 0, 'M', 'M', 0, 42, 0, 0, 0, 8};
  p.insert(p.end(), body.begin(), body.end());
  if (payload) {
    *payload = p;
  }
  GIMG_Raster * m = raster_of(32, 16, &GIMG_PIXEL_RGBA8, 3);
  const Bytes main = jpeg_of(m);
  gimg_raster_destroy(m);
  Bytes file = {0xFF, 0xD8};
  const Bytes app1 = seg(0xE1, p);
  file.insert(file.end(), app1.begin(), app1.end());
  file.insert(file.end(), main.begin() + 2, main.end());
  return file;
}

/** A load's result, what it said (warnings and errors), and each one's
 * cause. */
struct Loaded {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  GIMG_Doc * doc = nullptr;
  std::vector<std::string> said;
  std::vector<uint8_t> cause;
  ~Loaded() { gimg_doc_destroy(doc); }
  /** Whether a diagnostic says @p what. */
  bool says(const std::string & what) const {
    for (const std::string & s : said) {
      if (s.find(what) != std::string::npos) {
        return true;
      }
    }
    return false;
  }
};

void try_load(const Bytes & file, bool strict, Loaded * out) {
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Load_Options o = GIMG_LOAD_OPTIONS_INIT;
  o.strict = strict ? 1 : 0;
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  out->result = gimg_doc_load(s, &o, &d, &out->doc);
  for (size_t i = 0; i < d.count; i++) {
    out->said.push_back(d.items[i].recommended_action
            ? d.items[i].recommended_action
            : "");
    out->cause.push_back(d.items[i].cause);
  }
  gimg_diagnostics_destroy(&d);
  gimg_stream_destroy(s);
}

/** Whether one of @p said contains @p what. */
bool any_says(const std::vector<std::string> & said, const std::string & what) {
  for (const std::string & s : said) {
    if (s.find(what) != std::string::npos) {
      return true;
    }
  }
  return false;
}

const char * const kTn2Read = "TIFF TechNote 2's form (IFD1 Compression 7)";
const char * const kRelabelled = "from the same JPEG data, not re-encoded, so "
                                 "no pixel of it changed";
const char * const kReencoded = "it was re-encoded as Exif's JPEG";
const char * const kSupplied = "(T.81 Annex K's for tables 0 and 1), were "
                               "supplied in it";
const char * const kJoined = "its strips were joined into one JPEG stream, a "
                             "restart marker at each seam";

/** Every segment of @p j after SOI, in order, each with its marker and
 * length; an SOS with its entropy-coded data; EOI last. */
std::vector<std::pair<uint8_t, Bytes>> walk(const Bytes & j) {
  std::vector<std::pair<uint8_t, Bytes>> out;
  size_t at = 2;
  while (at + 2 <= j.size() && j[at] == 0xFF) {
    const uint8_t m = j[at + 1];
    if (m == 0xD9) {
      out.push_back({m, Bytes(j.begin() + (long)at, j.begin() + (long)at + 2)});
      break;
    }
    if (at + 4 > j.size()) {
      break;
    }
    size_t end = at + 2 + ((size_t)j[at + 2] << 8 | j[at + 3]);
    if (m == 0xDA) {
      while (end + 1 < j.size() &&
             !(j[end] == 0xFF && j[end + 1] != 0x00 &&
                 (j[end + 1] < 0xD0 || j[end + 1] > 0xD7))) {
        end++;
      }
    }
    end = std::min(end, j.size());
    out.push_back({m, Bytes(j.begin() + (long)at, j.begin() + (long)end)});
    at = end;
  }
  return out;
}

/** @p j with every DHT segment taken out, wherever it stands. */
Bytes without_dht(const Bytes & j) {
  Bytes out(j.begin(), j.begin() + 2);
  for (const auto & s : walk(j)) {
    if (s.first != 0xC4) {
      out.insert(out.end(), s.second.begin(), s.second.end());
    }
  }
  return out;
}

/** How many segments of @p j have marker @p m. */
size_t count_marker(const Bytes & j, uint8_t m) {
  size_t n = 0;
  for (const auto & s : walk(j)) {
    n += s.first == m ? 1u : 0u;
  }
  return n;
}

/** @p j with its APPn segments taken out (a strip a TIFF writer makes has
 * none). */
Bytes bare(const Bytes & j) {
  Bytes out(j.begin(), j.begin() + 2);
  for (const auto & s : walk(j)) {
    if (s.first < 0xE0 || s.first > 0xEF) {
      out.insert(out.end(), s.second.begin(), s.second.end());
    }
  }
  return out;
}

/** Rows [@p y0, @p y0 + @p n) of @p r as a raster of their own. */
GIMG_Raster * rows_of(const GIMG_Raster * r, uint32_t y0, uint32_t n) {
  GIMG_Raster * out = nullptr;
  EXPECT_EQ(gimg_raster_create(gimg_raster_width(r), n, gimg_raster_format(r),
                GIMG_RASTER_OWNED, nullptr, 0, &out),
      GIMG_OK);
  const size_t stride = gimg_raster_stride_bytes(r);
  for (uint32_t y = 0; y < n; y++) {
    std::memcpy(static_cast<uint8_t *>(gimg_raster_pixels(out)) +
            (size_t)y * gimg_raster_stride_bytes(out),
        static_cast<const uint8_t *>(gimg_raster_pixels_const(r)) +
            (size_t)(y0 + y) * stride,
        std::min(stride, gimg_raster_stride_bytes(out)));
  }
  return out;
}

/** @p r cut into strips of @p rows rows, each coded as a JPEG of its own
 * with @p o, as a TIFF writer codes a TechNote 2 strip. */
std::vector<Bytes> strip_jpegs(const GIMG_Raster * r, uint32_t rows,
    const GIMG_Save_Options & o) {
  std::vector<Bytes> out;
  for (uint32_t y = 0; y < gimg_raster_height(r); y += rows) {
    GIMG_Raster * part =
        rows_of(r, y, std::min(rows, gimg_raster_height(r) - y));
    out.push_back(bare(jpeg_with(part, o)));
    gimg_raster_destroy(part);
  }
  return out;
}

/** Each JPEG of @p jpegs decoded by this library and stacked top to bottom:
 * TechNote 2's picture of a thumbnail in those strips. */
std::vector<uint32_t> stacked_rgb(const std::vector<Bytes> & jpegs) {
  std::vector<uint32_t> out;
  for (const Bytes & j : jpegs) {
    GIMG_Doc * d = load(j);
    EXPECT_NE(d, nullptr);
    if (!d) {
      return {};
    }
    const std::vector<uint32_t> p = item_rgb(d, 0);
    out.insert(out.end(), p.begin(), p.end());
    gimg_doc_destroy(d);
  }
  return out;
}

/** IFD1's ImageWidth, ImageLength and RowsPerStrip. */
std::vector<Ent> geometry(uint16_t w, uint16_t h, uint16_t rows) {
  return {shrt(0x0100, w), shrt(0x0101, h), shrt(0x0116, rows)};
}

/** The strips of @p jpegs with their tables hoisted into one JPEGTables (the
 * first strip's; every strip here is coded with the same ones). */
void hoist(const std::vector<Bytes> & jpegs, Bytes * tables,
    std::vector<Bytes> * strips) {
  strips->clear();
  for (const Bytes & j : jpegs) {
    Bytes t, s;
    split_tables(j, &t, &s);
    if (strips->empty()) {
      *tables = t;
    }
    EXPECT_EQ(t, *tables) << "strips coded with the same tables";
    strips->push_back(s);
  }
}

} // namespace

/**
 * The structural test a TechNote 2 thumbnail's stream must pass to be
 * written as Exif's JPEG without re-encoding: one complete interchange
 * stream, every table its scans read defined in it. Each of this writer's
 * processes passes (sequential, progressive, arithmetic, lossless); each
 * half of a stream cut as TechNote 2 cuts it, a stream with no AC tables, a
 * truncated one and a tables-only one do not. What follows EOI is not part
 * of it.
 */
TEST(JpegThumbnailSave, AnInterchangeStreamHoldsEveryTableItsScansRead) {
  GIMG_Raster * r = smooth_of(24, 16, 4);
  const Bytes base = jpeg_of(r);
  size_t end = 0;
  EXPECT_TRUE(gimg_jpeg_is_interchange_stream(base.data(), base.size(), &end));
  EXPECT_EQ(end, base.size());
  for (int k = 0; k < 3; k++) {
    GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
    if (k == 0) {
      o.jpeg_progressive = 1;
    }
    else if (k == 1) {
      o.jpeg_arithmetic = 1;
    }
    else {
      o.jpeg_lossless_predictor = 1;
    }
    const Bytes j = jpeg_with(r, o);
    EXPECT_TRUE(gimg_jpeg_is_interchange_stream(j.data(), j.size(), nullptr))
        << "process " << k;
  }
  gimg_raster_destroy(r);

  Bytes trailing = base;
  trailing.insert(trailing.end(), {0x00, 0x11, 0x22});
  EXPECT_TRUE(gimg_jpeg_is_interchange_stream(
      trailing.data(), trailing.size(), &end));
  EXPECT_EQ(end, base.size()) << "up to and including EOI";

  Bytes tables, strip;
  split_tables(base, &tables, &strip);
  EXPECT_FALSE(gimg_jpeg_is_interchange_stream(tables.data(), tables.size(), nullptr))
      << "tables only: no frame";
  EXPECT_FALSE(gimg_jpeg_is_interchange_stream(strip.data(), strip.size(), nullptr))
      << "abbreviated: no tables";
  const Bytes no_ac = without_ac_tables(base);
  EXPECT_FALSE(gimg_jpeg_is_interchange_stream(no_ac.data(), no_ac.size(), nullptr))
      << "no AC tables";
  const Bytes cut(base.begin(), base.end() - 2);
  EXPECT_FALSE(gimg_jpeg_is_interchange_stream(cut.data(), cut.size(), nullptr))
      << "no EOI";
}

/**
 * Exif 2.3 defines Compression 1 and 6 for IFD1 (4.6.5); TIFF TechNote 2's 7
 * is neither, so a file's Compression 7 thumbnail is damage. The default
 * load still reads it, as TechNote 2 has it, and says so; a strict load
 * refuses it as GIMG_ERR_CORRUPT. Until 2026-11-30 it was read without a
 * word. The control, the same thumbnail as Compression 6, is clean under
 * strict.
 */
TEST(JpegThumbnailSave, ATechNote2ThumbnailIsDamage) {
  const Source src;
  const Bytes file = tn2_file({}, {src.exif_jpeg});
  {
    Loaded l;
    try_load(file, false, &l);
    ASSERT_EQ(l.result, GIMG_OK);
    EXPECT_EQ(gimg_doc_item_count(l.doc), 2u) << "read";
    bool damage = false;
    for (size_t i = 0; i < l.said.size(); i++) {
      damage = damage ||
          (l.said[i].find(kTn2Read) != std::string::npos &&
              l.cause[i] == GIMG_DIAG_CAUSE_DAMAGE);
    }
    EXPECT_TRUE(damage) << "said, as damage";
  }
  {
    Loaded l;
    try_load(file, true, &l);
    EXPECT_EQ(l.result, GIMG_ERR_CORRUPT);
    EXPECT_EQ(l.doc, nullptr);
    EXPECT_TRUE(l.says(kTn2Read));
  }
  {
    GIMG_Raster * m = raster_of(32, 16, &GIMG_PIXEL_RGBA8, 3);
    const Bytes main = jpeg_of(m);
    gimg_raster_destroy(m);
    Bytes control = {0xFF, 0xD8};
    const Bytes app1 = camera_exif(src.exif_jpeg);
    control.insert(control.end(), app1.begin(), app1.end());
    control.insert(control.end(), main.begin() + 2, main.end());
    Loaded l;
    try_load(control, true, &l);
    EXPECT_EQ(l.result, GIMG_OK) << "Compression 6: clean";
    EXPECT_TRUE(l.said.empty());
  }
}

/**
 * An untouched TechNote 2 thumbnail whose one strip is a whole JPEG goes
 * back as Exif's JPEG, Compression 6, JPEGInterchangeFormat pointing at the
 * strip's own bytes: not re-encoded, so nothing about its pixels changes,
 * and the save report says the form changed and that. IFD1's resolution
 * goes with it, and the rest of the Exif stays. Every policy that writes the
 * Exif does this. Until 2026-11-30 it went back as it came, Compression 7.
 */
TEST(JpegThumbnailSave, AnUntouchedTechNote2ThumbnailIsWrittenAsExifJpegFromItsOwnData) {
  const Source src;
  const Bytes file = tn2_file({}, {src.exif_jpeg});
  Loaded in;
  try_load(file, false, &in);
  ASSERT_EQ(in.result, GIMG_OK);
  ASSERT_EQ(gimg_doc_item_count(in.doc), 2u);
  const std::vector<uint32_t> thumb = item_rgb(in.doc, 1);
  for (GIMG_Meta_Policy policy : {GIMG_META_PRESERVE_ALL, GIMG_META_STRIP_GPS,
           GIMG_META_NORMALIZE_EXIF, GIMG_META_KEEP_RAW_ONLY}) {
    GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
    o.metadata_policy = policy;
    std::vector<std::string> said;
    const Bytes out = saved(in.doc, &o, &said);
    EXPECT_TRUE(any_says(said, "Thumbnail form changed")) << policy;
    EXPECT_TRUE(any_says(said, kRelabelled)) << policy;
    Loaded back;
    try_load(out, true, &back);
    ASSERT_EQ(back.result, GIMG_OK) << policy << ": a clean file";
    const std::vector<Bytes> ex = blocks(back.doc, GIMG_JPEG_RAW_APP1_EXIF);
    ASSERT_EQ(ex.size(), 1u);
    const Ifd1 d = ifd1_of(ex[0]);
    EXPECT_EQ(d.value.count(0x0103) ? d.value.at(0x0103) : 0u, 6u) << policy;
    EXPECT_EQ(ifd1_jpeg(ex[0]), src.exif_jpeg)
        << policy << ": the strip's own bytes";
    for (uint16_t tag : {0x0111, 0x0117, 0x015B}) {
      EXPECT_EQ(d.value.count(tag), 0u) << policy << ": no strip tags";
    }
    EXPECT_EQ(d.rational.count(0x011A) ? d.rational.at(0x011A).first : 0u, 300u);
    EXPECT_EQ(d.value.count(0x0128) ? d.value.at(0x0128) : 0u, 2u);
    EXPECT_TRUE(has(out, std::string("Ghoti Test Camera"))) << policy;
    EXPECT_EQ(item_rgb(back.doc, 1), thumb) << policy << ": the same pixels";
  }
  {
    // Nothing of the Exif written, nothing to say about its thumbnail.
    GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
    o.metadata_policy = GIMG_META_DROP_ALL;
    std::vector<std::string> said;
    (void)saved(in.doc, &o, &said);
    EXPECT_FALSE(any_says(said, "Thumbnail form changed"));
  }
}

/**
 * An abbreviated strip - its tables hoisted into JPEGTables, as TechNote 2
 * allows - is joined to them the way a reader joins them (SOI, the tables,
 * the frame and the scan), which is one complete interchange stream: written
 * as Compression 6, the entropy-coded data unchanged, the pixels the same.
 */
TEST(JpegThumbnailSave, AnAbbreviatedTechNote2ThumbnailIsJoinedToItsTablesNotReencoded) {
  const Source src;
  Bytes tables, strip;
  split_tables(src.exif_jpeg, &tables, &strip);
  Loaded in;
  try_load(tn2_file(tables, {strip}), false, &in);
  ASSERT_EQ(in.result, GIMG_OK);
  ASSERT_EQ(gimg_doc_item_count(in.doc), 2u);
  const std::vector<uint32_t> thumb = item_rgb(in.doc, 1);
  std::vector<std::string> said;
  const Bytes out = saved(in.doc, nullptr, &said);
  EXPECT_TRUE(any_says(said, kRelabelled));
  Loaded back;
  try_load(out, true, &back);
  ASSERT_EQ(back.result, GIMG_OK);
  const std::vector<Bytes> ex = blocks(back.doc, GIMG_JPEG_RAW_APP1_EXIF);
  ASSERT_EQ(ex.size(), 1u);
  EXPECT_EQ(ifd1_compression(ex[0]), 6u);
  Bytes joined(tables.begin(), tables.end() - 2);
  joined.insert(joined.end(), strip.begin() + 2, strip.end());
  const Bytes written = ifd1_jpeg(ex[0]);
  EXPECT_EQ(written, joined);
  EXPECT_EQ(scan_of(written), scan_of(src.exif_jpeg)) << "not re-encoded";
  EXPECT_EQ(item_rgb(back.doc, 1), thumb);
}

/**
 * A stream that leans on a reader's default Huffman tables - here one with no
 * AC tables, which the decoder reads with Table K.5 in their place (said as a
 * recovery; a progressive frame, where it may) - is not re-encoded: the
 * tables it was read with go into it, before the scans that read them, and
 * it is written as Exif's JPEG from its own entropy-coded data, which no
 * byte of changes, and the report says the tables were supplied. Until
 * 2026-11-30 it was re-encoded from its pixels. A gray picture: this
 * library's writer codes with Annex K's tables, so the reading is the
 * picture's.
 */
TEST(JpegThumbnailSave, ATechNote2ThumbnailOnDefaultTablesGetsThemNotAReencode) {
  GIMG_Raster * g = raster_of(8, 8, &GIMG_PIXEL_GRAY8, 5);
  GIMG_Save_Options po = GIMG_SAVE_OPTIONS_INIT;
  po.jpeg_progressive = 1;
  const Bytes gray = jpeg_with(g, po);
  gimg_raster_destroy(g);
  const Bytes strip = without_ac_tables(gray);
  ASSERT_FALSE(gimg_jpeg_is_interchange_stream(strip.data(), strip.size(), nullptr));
  Loaded in;
  try_load(tn2_file({}, {strip}), false, &in);
  ASSERT_EQ(in.result, GIMG_OK);
  ASSERT_EQ(gimg_doc_item_count(in.doc), 2u) << "read, with Annex K's table";
  EXPECT_TRUE(in.says("no DHT defined")) << "a recovery";
  const std::vector<uint32_t> thumb = item_rgb(in.doc, 1);
  {
    Loaded whole;
    try_load(gray, true, &whole);
    ASSERT_EQ(whole.result, GIMG_OK);
    EXPECT_EQ(item_rgb(whole.doc, 0), thumb) << "the picture it was coded from";
  }
  std::vector<std::string> said;
  const Bytes out = saved(in.doc, nullptr, &said);
  EXPECT_TRUE(any_says(said, kRelabelled));
  EXPECT_TRUE(any_says(said, kSupplied));
  EXPECT_FALSE(any_says(said, kReencoded));
  Loaded back;
  try_load(out, true, &back);
  ASSERT_EQ(back.result, GIMG_OK) << (back.said.empty() ? "" : back.said[0]);
  EXPECT_FALSE(back.says("no DHT defined")) << "nothing left to a default";
  const std::vector<Bytes> ex = blocks(back.doc, GIMG_JPEG_RAW_APP1_EXIF);
  ASSERT_EQ(ex.size(), 1u);
  EXPECT_EQ(ifd1_compression(ex[0]), 6u);
  const Bytes written = ifd1_jpeg(ex[0]);
  EXPECT_TRUE(gimg_jpeg_is_interchange_stream(written.data(), written.size(), nullptr));
  EXPECT_EQ(without_dht(written), without_dht(strip))
      << "the strip's own bytes but for the tables";
  EXPECT_EQ(without_dht(written), without_dht(gray)) << "not re-encoded";
  EXPECT_EQ(item_rgb(back.doc, 1), thumb) << "no pixel changed";
}

/**
 * A baseline TechNote 2 thumbnail with no DHT at all - the motion-JPEG form,
 * leaning on Annex K's tables by class and number - is read (until
 * 2026-11-30 the single-scan walk refused it, so the thumbnail was dropped
 * as damage) and written back as Exif's JPEG with those tables supplied:
 * relabelled, not re-encoded, not dropped. Gray (tables 0) and color
 * (tables 0 for luminance, 1 for chrominance: K.4 and K.6).
 */
TEST(JpegThumbnailSave, ABaselineTechNote2ThumbnailWithNoTablesIsRelabelledNotDropped) {
  GIMG_Raster * g = raster_of(8, 8, &GIMG_PIXEL_GRAY8, 5);
  GIMG_Raster * c = smooth_of(16, 16, 9);
  const Bytes jpegs[2] = {jpeg_of(g), jpeg_of(c)};
  gimg_raster_destroy(g);
  gimg_raster_destroy(c);
  for (const Bytes & coded : jpegs) {
    const Bytes strip = without_dht(coded);
    ASSERT_EQ(count_marker(strip, 0xC4), 0u);
    ASSERT_EQ(count_marker(strip, 0xDA), 1u) << "one scan: the single-scan walk";
    Loaded in;
    try_load(tn2_file({}, {strip}), false, &in);
    ASSERT_EQ(in.result, GIMG_OK);
    ASSERT_EQ(gimg_doc_item_count(in.doc), 2u) << "read, not dropped";
    EXPECT_TRUE(in.says("Table K.3")) << "a recovery";
    const std::vector<uint32_t> thumb = item_rgb(in.doc, 1);
    {
      Loaded whole;
      try_load(coded, true, &whole);
      ASSERT_EQ(whole.result, GIMG_OK);
      EXPECT_EQ(item_rgb(whole.doc, 0), thumb) << "the picture it was coded from";
    }
    std::vector<std::string> said;
    const Bytes out = saved(in.doc, nullptr, &said);
    EXPECT_TRUE(any_says(said, kRelabelled));
    EXPECT_TRUE(any_says(said, kSupplied));
    EXPECT_FALSE(any_says(said, kReencoded));
    EXPECT_FALSE(any_says(said, "Items dropped"));
    Loaded back;
    try_load(out, true, &back);
    ASSERT_EQ(back.result, GIMG_OK) << (back.said.empty() ? "" : back.said[0]);
    EXPECT_FALSE(back.says("no DHT defined")) << "nothing left to a default";
    const std::vector<Bytes> ex = blocks(back.doc, GIMG_JPEG_RAW_APP1_EXIF);
    ASSERT_EQ(ex.size(), 1u);
    EXPECT_EQ(ifd1_compression(ex[0]), 6u);
    const Bytes written = ifd1_jpeg(ex[0]);
    EXPECT_TRUE(gimg_jpeg_is_interchange_stream(written.data(), written.size(), nullptr));
    EXPECT_EQ(without_dht(written), strip) << "the strip's own bytes but for the tables";
    EXPECT_EQ(item_rgb(back.doc, 1), thumb) << "no pixel changed";
  }
}

/**
 * gimg_jpeg_supply_tables() writes into a stream the Huffman tables the
 * decoder read each scan with, where the stream does not define them before
 * the scan, by the decoder's own rule for its frame:
 *
 *  - a stream that defines everything comes back as it was;
 *  - a progressive frame with no AC tables gets Table K.5 (the recovery's)
 *    for each AC table a scan reads, numbered as the scan numbers it, and
 *    nothing for a DC-only scan; the result reads as the original did, and
 *    with no recovery;
 *  - a single-scan frame whose DHT stands after its scan (the decoder reads
 *    Annex K's tables, which are the ones this stream was coded with, and
 *    reports it) gets them before the scan;
 *  - a single-scan frame with no AC table at all (the decoder reads Annex
 *    K's by class and number since 2026-11-30; it used to refuse it) gets
 *    Table K.5 numbered 0, and reads as it did, with no recovery.
 * (test_jpeg_default_tables.cpp holds the rule's every case.)
 */
TEST(JpegThumbnailSave, TheTablesAScanWasReadWithAreSupplied) {
  GIMG_Raster * g = raster_of(16, 16, &GIMG_PIXEL_GRAY8, 6);
  const Bytes base = jpeg_of(g);
  GIMG_Save_Options po = GIMG_SAVE_OPTIONS_INIT;
  po.jpeg_progressive = 1;
  const Bytes prog = jpeg_with(g, po);
  gimg_raster_destroy(g);
  auto supply = [](const Bytes & in, Bytes * out) {
    unsigned char * o = nullptr;
    size_t n = 0;
    bool supplied = false;
    const GIMG_Result r =
        gimg_jpeg_supply_tables(nullptr, in.data(), in.size(), &o, &n, &supplied);
    out->assign(o, o + n);
    gimg_allocator_default()->free_fn(gimg_allocator_default()->ctx, o);
    return std::make_pair(r, supplied);
  };
  auto pixels = [](const Bytes & j, bool * recovered) {
    Loaded l;
    try_load(j, false, &l);
    std::vector<uint32_t> p;
    if (l.result == GIMG_OK && l.doc) {
      GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
      GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
      o.diagnostics = &d;
      GIMG_Raster * r = nullptr;
      if (gimg_item_decode(gimg_doc_item(l.doc, 0), &o, &r) == GIMG_OK) {
        p = rgb_of(r);
      }
      gimg_raster_destroy(r);
      *recovered = d.count > 0;
      gimg_diagnostics_destroy(&d);
    }
    return p;
  };
  Bytes out;
  {
    const auto r = supply(base, &out);
    EXPECT_EQ(r.first, GIMG_OK);
    EXPECT_FALSE(r.second);
    EXPECT_EQ(out, base) << "complete: unchanged";
  }
  {
    const Bytes no_ac = without_ac_tables(prog);
    const auto r = supply(no_ac, &out);
    ASSERT_EQ(r.first, GIMG_OK);
    EXPECT_TRUE(r.second);
    EXPECT_TRUE(gimg_jpeg_is_interchange_stream(out.data(), out.size(), nullptr));
    EXPECT_EQ(without_dht(out), without_dht(no_ac));
    const Bytes k5 = {0x10, 0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 125,
        0x01, 0x02, 0x03, 0x00, 0x04, 0x11};
    EXPECT_TRUE(has(out, k5)) << "Table K.5, numbered 0";
    // A DHT before every scan that reads AC coefficients, none before a DC
    // scan (it reads no AC table) that follows the first.
    size_t dht_before_ac = 0, ac_scans = 0;
    const auto segs = walk(out);
    for (size_t i = 0; i < segs.size(); i++) {
      if (segs[i].first != 0xDA) {
        continue;
      }
      const Bytes & sos = segs[i].second;
      const size_t ns = sos[4];
      const bool ac = sos[5 + 2 * ns + 1] > 0; // Se
      ac_scans += ac ? 1u : 0u;
      dht_before_ac += ac && i > 0 && segs[i - 1].first == 0xC4 ? 1u : 0u;
    }
    EXPECT_GT(ac_scans, 0u);
    bool rec_in = false, rec_out = true;
    const std::vector<uint32_t> a = pixels(no_ac, &rec_in);
    const std::vector<uint32_t> b = pixels(out, &rec_out);
    EXPECT_TRUE(rec_in) << "the original was read by a recovery";
    EXPECT_FALSE(rec_out) << "the supplied one needs none";
    EXPECT_FALSE(a.empty());
    EXPECT_EQ(a, b) << "read the same";
    EXPECT_GE(dht_before_ac, 1u);
  }
  {
    // The DHT moved behind the scan, before EOI.
    Bytes late(base.begin(), base.begin() + 2);
    Bytes dht;
    for (const auto & sg : walk(base)) {
      if (sg.first == 0xC4) {
        dht.insert(dht.end(), sg.second.begin(), sg.second.end());
      }
      else if (sg.first == 0xD9) {
        late.insert(late.end(), dht.begin(), dht.end());
        late.insert(late.end(), sg.second.begin(), sg.second.end());
      }
      else {
        late.insert(late.end(), sg.second.begin(), sg.second.end());
      }
    }
    ASSERT_FALSE(gimg_jpeg_is_interchange_stream(late.data(), late.size(), nullptr));
    bool rec = false;
    const std::vector<uint32_t> want = pixels(base, &rec);
    EXPECT_FALSE(rec);
    EXPECT_EQ(pixels(late, &rec), want) << "the decoder reads Annex K's, which these are";
    EXPECT_TRUE(rec) << "and says so: B.2.3 wants it before the scan";
    const auto r = supply(late, &out);
    ASSERT_EQ(r.first, GIMG_OK);
    EXPECT_TRUE(r.second);
    EXPECT_TRUE(gimg_jpeg_is_interchange_stream(out.data(), out.size(), nullptr));
    EXPECT_EQ(pixels(out, &rec), want);
  }
  {
    const Bytes no_ac = without_ac_tables(base);
    bool rec = false;
    const std::vector<uint32_t> a = pixels(no_ac, &rec);
    EXPECT_FALSE(a.empty()) << "the decoder reads it with Table K.5";
    EXPECT_TRUE(rec);
    const auto r = supply(no_ac, &out);
    ASSERT_EQ(r.first, GIMG_OK);
    EXPECT_TRUE(r.second);
    EXPECT_TRUE(gimg_jpeg_is_interchange_stream(out.data(), out.size(), nullptr));
    const Bytes k5 = {0x10, 0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 125,
        0x01, 0x02, 0x03, 0x00, 0x04, 0x11};
    EXPECT_TRUE(has(out, k5)) << "Table K.5, numbered 0";
    EXPECT_EQ(pixels(out, &rec), a);
    EXPECT_FALSE(rec) << "nothing left to a reader";
  }
}

/**
 * A TechNote 2 thumbnail split across strips is read as TechNote 2 has it:
 * each strip its own JPEG stream (behind JPEGTables where its tables are
 * hoisted there), decoded, the strips stacked. Until 2026-11-30 it was not
 * read. Saved, the strips - one frame in all but height, the same tables, no
 * restarts of their own, each a whole number of MCU rows - are joined into
 * one stream, a restart marker at each seam, and written as Exif's JPEG with
 * no coefficient changed (Huffman or arithmetic coded); for a gray picture
 * and an unsubsampled color one
 * that is no pixel changed, and for a subsampled one the report says the
 * rows beside a seam may read a little differently through an interpolating
 * upsampler (this library's is one; at most a few levels there, the same
 * elsewhere).
 */
TEST(JpegThumbnailSave, ATechNote2ThumbnailInStripsIsReadAndJoined) {
  GIMG_Raster * gray = raster_of(24, 40, &GIMG_PIXEL_GRAY8, 7);
  GIMG_Raster * color = smooth_of(24, 40, 8);
  const struct {
    const char * name;
    GIMG_Raster * r;
    uint8_t chroma;
    uint32_t rows;
    bool tables; ///< hoisted into JPEGTables
    bool arithmetic = false;
  } cases[] = {
      {"gray", gray, GIMG_JPEG_CHROMA_444, 8, true},
      {"gray, whole strips", gray, GIMG_JPEG_CHROMA_444, 16, false},
      {"4:4:4", color, GIMG_JPEG_CHROMA_444, 8, true},
      {"4:2:0", color, GIMG_JPEG_CHROMA_420, 16, true},
      {"arithmetic", color, GIMG_JPEG_CHROMA_444, 8, true, true},
  };
  for (const auto & c : cases) {
    GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
    o.jpeg_chroma_subsampling = c.chroma;
    o.jpeg_arithmetic = c.arithmetic ? 1u : 0u;
    const std::vector<Bytes> jpegs = strip_jpegs(c.r, c.rows, o);
    ASSERT_GE(jpegs.size(), 3u);
    Bytes tables;
    std::vector<Bytes> strips = jpegs;
    if (c.tables) {
      hoist(jpegs, &tables, &strips);
    }
    const Bytes file = tn2_file(tables, strips, nullptr,
        geometry(24, 40, (uint16_t)c.rows));
    Loaded in;
    try_load(file, false, &in);
    ASSERT_EQ(in.result, GIMG_OK) << c.name;
    EXPECT_TRUE(in.says(kTn2Read)) << c.name << ": still damage";
    ASSERT_EQ(gimg_doc_item_count(in.doc), 2u) << c.name << ": read" << ::testing::PrintToString(in.said);
    const std::vector<uint32_t> thumb = item_rgb(in.doc, 1);
    EXPECT_EQ(thumb, stacked_rgb(jpegs)) << c.name << ": the strips, stacked";
    EXPECT_EQ(thumb.size(), 24u * 40u) << c.name;

    std::vector<std::string> said;
    const Bytes out = saved(in.doc, nullptr, &said);
    EXPECT_TRUE(any_says(said, kJoined)) << c.name;
    EXPECT_FALSE(any_says(said, kReencoded)) << c.name;
    const bool sub = c.chroma == GIMG_JPEG_CHROMA_420;
    EXPECT_EQ(any_says(said, kRelabelled), !sub) << c.name;
    EXPECT_EQ(any_says(said, "may read the rows beside a seam"), sub) << c.name;
    Loaded back;
    try_load(out, true, &back);
    ASSERT_EQ(back.result, GIMG_OK)
        << c.name << ": " << (back.said.empty() ? "" : back.said[0]);
    const std::vector<Bytes> ex = blocks(back.doc, GIMG_JPEG_RAW_APP1_EXIF);
    ASSERT_EQ(ex.size(), 1u);
    EXPECT_EQ(ifd1_compression(ex[0]), 6u) << c.name;
    const Bytes written = ifd1_jpeg(ex[0]);
    EXPECT_TRUE(gimg_jpeg_is_interchange_stream(written.data(), written.size(), nullptr));
    EXPECT_EQ(count_marker(written, 0xDD), 1u) << c.name << ": one DRI";
    EXPECT_EQ(count_marker(written, 0xDA), 1u) << c.name << ": one scan";
    // Each strip's entropy-coded data, in order, behind RST0, RST1, ...
    Bytes ecs;
    for (size_t k = 0; k < jpegs.size(); k++) {
      if (k > 0) {
        ecs.push_back(0xFF);
        ecs.push_back((uint8_t)(0xD0 + ((k - 1) & 7)));
      }
      const Bytes sos = walk(jpegs[k]).back().first == 0xD9
          ? walk(jpegs[k])[walk(jpegs[k]).size() - 2].second
          : Bytes();
      const size_t hdr = 2 + ((size_t)sos[2] << 8 | sos[3]);
      ecs.insert(ecs.end(), sos.begin() + (long)hdr, sos.end());
    }
    EXPECT_TRUE(has(written, ecs)) << c.name << ": the strips' own data";
    const std::vector<uint32_t> again = item_rgb(back.doc, 1);
    ASSERT_EQ(again.size(), thumb.size()) << c.name;
    if (!sub) {
      EXPECT_EQ(again, thumb) << c.name << ": no pixel changed";
    }
    else {
      int far = 0;
      for (uint32_t y = 0; y < 40; y++) {
        if (y % c.rows < 2 || y % c.rows >= c.rows - 2) {
          continue; // beside a seam
        }
        for (uint32_t x = 0; x < 24; x++) {
          far = std::max(far,
              max_diff({again[y * 24 + x]}, {thumb[y * 24 + x]}));
        }
      }
      EXPECT_EQ(far, 0) << c.name << ": away from the seams, the same";
      EXPECT_LE(max_diff(again, thumb), 8) << c.name << ": beside them, close";
    }
  }
  gimg_raster_destroy(gray);
  gimg_raster_destroy(color);
}

/**
 * Strips that are read but cannot be joined - progressive frames, whose
 * scans a restart marker cannot splice; strips coded with different tables;
 * subsampled strips whose seams fall inside an MCU row - are re-encoded as
 * Exif's JPEG from the picture read, as any thumbnail no stream can be made
 * of is; and strips
 * whose frame headers disagree with IFD1 (a strip taller than RowsPerStrip)
 * do not make a picture, so the thumbnail is damage, not read, and left out
 * on save.
 */
TEST(JpegThumbnailSave, ATechNote2ThumbnailInStripsThatCannotBeJoinedIsReencodedOrDropped) {
  GIMG_Raster * gray = raster_of(16, 24, &GIMG_PIXEL_GRAY8, 9);
  GIMG_Raster * color = smooth_of(16, 48, 3);
  // Strips coded at two qualities: their quantization tables differ.
  std::vector<Bytes> mixed;
  for (uint32_t k = 0; k < 3; k++) {
    GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
    o.jpeg_quality = k == 1 ? 50u : 90u;
    GIMG_Raster * part = rows_of(gray, 8 * k, 8);
    mixed.push_back(bare(jpeg_with(part, o)));
    gimg_raster_destroy(part);
  }
  GIMG_Save_Options prog = GIMG_SAVE_OPTIONS_INIT;
  prog.jpeg_progressive = 1;
  GIMG_Save_Options c420 = GIMG_SAVE_OPTIONS_INIT;
  c420.jpeg_chroma_subsampling = GIMG_JPEG_CHROMA_420;
  const struct {
    const char * name;
    std::vector<Bytes> jpegs;
    uint16_t height, rows;
  } cases[] = {
      {"progressive", strip_jpegs(gray, 8, prog), 24, 8},
      {"tables differ", mixed, 24, 8},
      // 4:2:0 in strips of 24 rows: TechNote 2 asks for a multiple of 16, and
      // a seam inside an MCU row cannot be spliced.
      {"seam inside an MCU row", strip_jpegs(color, 24, c420), 48, 24},
  };
  for (const auto & c : cases) {
    Loaded in;
    try_load(tn2_file({}, c.jpegs, nullptr, geometry(16, c.height, c.rows)),
        false, &in);
    ASSERT_EQ(in.result, GIMG_OK) << c.name;
    ASSERT_EQ(gimg_doc_item_count(in.doc), 2u) << c.name << ": read";
    EXPECT_EQ(item_rgb(in.doc, 1), stacked_rgb(c.jpegs)) << c.name;
    std::vector<std::string> said;
    const Bytes out = saved(in.doc, nullptr, &said);
    EXPECT_TRUE(any_says(said, kReencoded)) << c.name;
    EXPECT_FALSE(any_says(said, kJoined)) << c.name;
    Loaded back;
    try_load(out, true, &back);
    ASSERT_EQ(back.result, GIMG_OK) << c.name;
    EXPECT_EQ(ifd1_compression(blocks(back.doc, GIMG_JPEG_RAW_APP1_EXIF)[0]), 6u)
        << c.name;
  }
  gimg_raster_destroy(color);
  {
    GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
    const std::vector<Bytes> jpegs = strip_jpegs(gray, 8, o);
    // RowsPerStrip says 4; the frames say 8.
    Loaded in;
    try_load(tn2_file({}, jpegs, nullptr, geometry(16, 24, 4)), false, &in);
    ASSERT_EQ(in.result, GIMG_OK);
    EXPECT_EQ(gimg_doc_item_count(in.doc), 1u) << "not one picture";
    EXPECT_TRUE(in.says("could not be read and was dropped"));
    std::vector<std::string> said;
    const Bytes out = saved(in.doc, nullptr, &said);
    EXPECT_TRUE(any_says(said, "Items dropped: the Exif thumbnail was in TIFF "
                               "TechNote 2's form"));
    // The control: the geometry the frames have reads.
    Loaded good;
    try_load(tn2_file({}, jpegs, nullptr, geometry(16, 24, 8)), false, &good);
    EXPECT_EQ(gimg_doc_item_count(good.doc), 2u);
  }
  gimg_raster_destroy(gray);
}

/**
 * A TechNote 2 thumbnail whose strips are not JPEG streams (here one stream
 * cut in two) is not read, so there is no picture to re-encode and no
 * stream to relabel: the save leaves IFD1 out of the Exif, keeps the rest,
 * and says so. Until 2026-11-30 it went back as it came, Compression 7.
 */
TEST(JpegThumbnailSave, ATechNote2ThumbnailThatCannotBeWrittenIsLeftOutAndSaid) {
  const Source src;
  Bytes tables, strip;
  split_tables(src.exif_jpeg, &tables, &strip);
  const size_t half = strip.size() / 2;
  const Bytes a(strip.begin(), strip.begin() + (long)half);
  const Bytes b(strip.begin() + (long)half, strip.end());
  Loaded in;
  try_load(tn2_file(tables, {a, b}), false, &in);
  ASSERT_EQ(in.result, GIMG_OK);
  ASSERT_EQ(gimg_doc_item_count(in.doc), 1u) << "not read: no strip is a stream";
  std::vector<std::string> said;
  const Bytes out = saved(in.doc, nullptr, &said);
  EXPECT_TRUE(any_says(said, "Items dropped: the Exif thumbnail was in TIFF "
                             "TechNote 2's form"));
  Loaded back;
  try_load(out, true, &back);
  ASSERT_EQ(back.result, GIMG_OK) << (back.said.empty() ? "" : back.said[0]);
  const std::vector<Bytes> ex = blocks(back.doc, GIMG_JPEG_RAW_APP1_EXIF);
  ASSERT_EQ(ex.size(), 1u);
  EXPECT_FALSE(ifd1_of(ex[0]).found) << "IFD1 left out";
  EXPECT_TRUE(has(out, std::string("Ghoti Test Camera")));
}

/**
 * Changed, or with a thumbnail form asked for, a TechNote 2 thumbnail is
 * written from its raster as Compression 6, as any Exif thumbnail is; asking
 * for 7 is refused before anything is written. Until 2026-11-30
 * `exif_thumbnail_format` = 7 wrote it.
 */
TEST(JpegThumbnailSave, ATechNote2ThumbnailIsReadAndRewrittenAsExifJpeg) {
  const Source src;
  Bytes p;
  const Bytes file = tn2_file({}, {src.exif_jpeg}, &p);
  ASSERT_EQ(ifd1_compression(p), 7u) << "the fixture";

  Loaded in;
  try_load(file, false, &in);
  ASSERT_EQ(in.result, GIMG_OK);
  GIMG_Doc * doc = in.doc;
  ASSERT_EQ(gimg_doc_item_count(doc), 2u) << "the TechNote 2 thumbnail is read";
  const std::vector<uint32_t> thumb = item_rgb(doc, 1);
  EXPECT_EQ(thumb.size(), 64u) << "8 x 8";
  {
    // A thumbnail form asked for re-encodes it: JPEG, Compression 6.
    GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
    o.exif_thumbnail_quality = 90;
    std::vector<std::string> said;
    const Bytes out = saved(doc, &o, &said);
    EXPECT_FALSE(any_says(said, "Thumbnail form changed"))
        << "the caller asked for the re-encode";
    GIMG_Doc * again = load(out);
    ASSERT_NE(again, nullptr);
    const std::vector<Bytes> ex = blocks(again, GIMG_JPEG_RAW_APP1_EXIF);
    ASSERT_EQ(ex.size(), 1u);
    EXPECT_EQ(ifd1_compression(ex[0]), 6u);
    EXPECT_EQ(item_rgb(again, 1).size(), thumb.size()) << "the same 8 x 8";
    EXPECT_TRUE(has(out, std::string("Ghoti Test Camera")));
    gimg_doc_destroy(again);
  }
  {
    // Changed in place: written from the raster, as Compression 6.
    GIMG_Raster * r = gimg_item_raster(gimg_doc_item(doc, 1));
    ASSERT_NE(r, nullptr);
    static_cast<uint8_t *>(gimg_raster_pixels(r))[0] ^= 0x40;
    const Bytes out = saved(doc, nullptr);
    GIMG_Doc * again = load(out);
    ASSERT_NE(again, nullptr);
    const std::vector<Bytes> ex = blocks(again, GIMG_JPEG_RAW_APP1_EXIF);
    ASSERT_EQ(ex.size(), 1u);
    EXPECT_EQ(ifd1_compression(ex[0]), 6u);
    EXPECT_EQ(gimg_doc_item_count(again), 2u);
    gimg_doc_destroy(again);
  }
  {
    // Asking for 7 is refused, with the reason, and writes nothing.
    GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
    o.exif_thumbnail_format = 7u;
    GIMG_Stream * out = nullptr;
    ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
    GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
    GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
    report.diagnostics = &d;
    EXPECT_EQ(gimg_doc_save(doc, out, "jpeg", &o, &report), GIMG_ERR_INVALID);
    ASSERT_EQ(d.count, 1u);
    EXPECT_NE(std::string(d.items[0].recommended_action)
                  .find("Exif 2.3 does not define"),
        std::string::npos)
        << d.items[0].recommended_action;
    const void * data = nullptr;
    size_t size = 0;
    EXPECT_EQ(gimg_stream_output_buffer(out, &data, &size), GIMG_OK);
    EXPECT_EQ(size, 0u);
    gimg_diagnostics_destroy(&d);
    gimg_stream_destroy(out);
  }
}

/**
 * A caller's Exif block with no "Exif\0\0" identifier - a bare TIFF
 * structure - is not parsed, and PRESERVE_ALL and KEEP_RAW_ONLY write it as
 * it is; but the writer never emits a Compression 7 IFD1, and such a block
 * can hold one. Its IFD1 is rewritten as a document's is (here from the
 * strip's own bytes) and reported the same way; the rest of the block, and
 * its want of an identifier, stay. It has no item to re-encode from, so a
 * thumbnail that cannot be relabelled (strips that are not streams) is left
 * out of it and said. Until 2026-11-30 it went out as it came. The control:
 * a block that is no TIFF structure goes out byte for byte, without a word.
 */
TEST(JpegThumbnailSave, ACallersBareExifBlockNeverCarriesCompression7Out) {
  const Source src;
  auto bare_tiff = [](const Bytes & tables, const std::vector<Bytes> & strips) {
    Bytes p;
    (void)tn2_file(tables, strips, &p);
    return Bytes(p.begin() + 6, p.end());
  };
  auto save_with = [](const Bytes & block, GIMG_Meta_Policy policy,
                       std::vector<std::string> * said) {
    GIMG_Raster * m = raster_of(32, 16, &GIMG_PIXEL_RGBA8, 3);
    GIMG_Doc * doc = nullptr;
    EXPECT_EQ(gimg_doc_from_raster(m, &doc), GIMG_OK);
    gimg_raster_destroy(m);
    GIMG_Meta_Raw * raw = nullptr;
    EXPECT_EQ(gimg_doc_ensure_meta_raw(doc, &raw), GIMG_OK);
    EXPECT_EQ(gimg_meta_raw_attach(raw, "jpeg", GIMG_JPEG_RAW_APP1_EXIF,
                  block.data(), block.size()),
        GIMG_OK);
    GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
    o.metadata_policy = policy;
    const Bytes out = saved(doc, &o, said);
    gimg_doc_destroy(doc);
    std::vector<Bytes> app1;
    for (const auto & sg : walk(out)) {
      if (sg.first == 0xE1) {
        app1.emplace_back(sg.second.begin() + 4, sg.second.end());
      }
    }
    return app1;
  };
  auto as_exif = [](const Bytes & bare) {
    Bytes p = {'E', 'x', 'i', 'f', 0, 0};
    p.insert(p.end(), bare.begin(), bare.end());
    return p;
  };
  const Bytes whole = bare_tiff({}, {src.exif_jpeg});
  ASSERT_EQ(ifd1_compression(as_exif(whole)), 7u) << "the fixture";
  for (GIMG_Meta_Policy policy :
       {GIMG_META_PRESERVE_ALL, GIMG_META_KEEP_RAW_ONLY}) {
    std::vector<std::string> said;
    const std::vector<Bytes> app1 = save_with(whole, policy, &said);
    ASSERT_EQ(app1.size(), 1u) << policy;
    EXPECT_EQ(Bytes(app1[0].begin(), app1[0].begin() + 4),
        Bytes({'M', 'M', 0, 42}))
        << policy << ": still without the identifier";
    const Bytes e = as_exif(app1[0]);
    EXPECT_EQ(ifd1_compression(e), 6u) << policy;
    EXPECT_EQ(ifd1_jpeg(e), src.exif_jpeg) << policy << ": the strip's own bytes";
    EXPECT_TRUE(has(app1[0], std::string("Ghoti Test Camera"))) << policy;
    EXPECT_TRUE(any_says(said, kRelabelled)) << policy;
  }
  {
    // Strips that are no stream: IFD1 left out of the block, and said.
    Bytes tables, strip;
    split_tables(src.exif_jpeg, &tables, &strip);
    const size_t half = strip.size() / 2;
    const Bytes cut = bare_tiff(tables,
        {Bytes(strip.begin(), strip.begin() + (long)half),
            Bytes(strip.begin() + (long)half, strip.end())});
    std::vector<std::string> said;
    const std::vector<Bytes> app1 = save_with(cut, GIMG_META_PRESERVE_ALL, &said);
    ASSERT_EQ(app1.size(), 1u);
    EXPECT_FALSE(ifd1_of(as_exif(app1[0])).found) << "IFD1 left out";
    EXPECT_TRUE(has(app1[0], std::string("Ghoti Test Camera")));
    EXPECT_TRUE(any_says(said, "Items dropped: the Exif thumbnail was in TIFF "
                               "TechNote 2's form"));
  }
  {
    const Bytes other = {'n', 'o', 't', ' ', 'a', ' ', 'T', 'I', 'F', 'F'};
    std::vector<std::string> said;
    const std::vector<Bytes> app1 = save_with(other, GIMG_META_PRESERVE_ALL, &said);
    ASSERT_EQ(app1.size(), 1u);
    EXPECT_EQ(app1[0], other) << "the control: as it is";
    EXPECT_FALSE(any_says(said, "Thumbnail form changed"));
  }
}

// ---------------------------------------------------------------------------
// What ExifTool, a reader that is not this library, makes of it
// ---------------------------------------------------------------------------

ORACLE_SENTINEL(JpegThumbnailSave, exiftool)

namespace {

/** tests/out/jpeg-thumbnail-save, spelled without ".." so a recording keys
 * it the same way however it is reached. */
std::string out_dir() {
  return (std::filesystem::path(GIMG_TEST_OUT_PNG).parent_path() /
      "jpeg-thumbnail-save")
      .string();
}

std::string put(const std::string & name, const Bytes & file) {
  std::error_code ec;
  std::filesystem::create_directories(out_dir(), ec);
  const std::string path = out_dir() + "/" + name;
  std::ofstream(path, std::ios::binary)
      .write((const char *)file.data(), (std::streamsize)file.size());
  return path;
}

std::string slurp(const std::string & path) {
  std::ifstream f(path, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

/** ExifTool's standard output for @p argv, or "" when it did not run. */
std::string exiftool(const std::vector<std::string> & argv,
    const std::vector<std::string> & inputs, const std::string & tag) {
  const std::string answer = out_dir() + "/" + tag + ".exiftool.out";
  oracle_gate::Call call;
  call.reference = "exiftool";
  call.scratch = {out_dir()};
  call.argv = argv;
  call.inputs = inputs;
  call.stdout_path = answer;
  return oracle_gate::run(call) == 0 ? slurp(answer) : std::string();
}

/** ExifTool's -validate verdict on each file, by base name: its Validate
 * line's value ("OK", or how many warnings and errors). */
std::map<std::string, std::string> validate(
    const std::vector<std::string> & paths, std::string * raw) {
  std::vector<std::string> argv = {"exiftool", "-validate", "-warning", "-a",
      "-s", "-s"};
  argv.insert(argv.end(), paths.begin(), paths.end());
  *raw = exiftool(argv, paths, "validate");
  std::map<std::string, std::string> out;
  std::istringstream in(*raw);
  std::string line, key = paths.size() == 1
      ? std::filesystem::path(paths[0]).filename().string()
      : std::string();
  while (std::getline(in, line)) {
    if (line.rfind("======== ", 0) == 0) {
      key = std::filesystem::path(line.substr(9)).filename().string();
    }
    else if (line.rfind("Validate: ", 0) == 0) {
      out[key] = line.substr(10);
    }
  }
  return out;
}

} // namespace

/**
 * ExifTool's -validate objects to every TechNote 2 file here (Compression 7
 * is not Exif's) and to nothing this writer made of them; the thumbnail it
 * extracts from each written file is the JPEG IFD1 names, byte for byte - for
 * the relabelled ones, the file's own strip, or the strip joined to its
 * tables, with the tables a reader's default stood for, or the strips joined
 * into one stream. A file that keeps no thumbnail (one whose strips are no
 * streams) validates too.
 */
TEST(JpegThumbnailSave, ExifToolValidatesWhatATechNote2SaveWrote) {
  if (!oracle_gate::reachable("exiftool")) {
    GTEST_SKIP() << "the sentinel for exiftool has failed the run";
  }
  const Source src;
  Bytes tables, strip;
  split_tables(src.exif_jpeg, &tables, &strip);
  GIMG_Raster * g = raster_of(8, 8, &GIMG_PIXEL_GRAY8, 5);
  GIMG_Save_Options po = GIMG_SAVE_OPTIONS_INIT;
  po.jpeg_progressive = 1;
  const Bytes gray = jpeg_with(g, po);
  const Bytes no_ac = without_ac_tables(gray);
  gimg_raster_destroy(g);
  (void)put("gray_source.jpeg", gray);
  GIMG_Raster * sg = raster_of(24, 40, &GIMG_PIXEL_GRAY8, 7);
  Bytes strip_tables;
  std::vector<Bytes> strips;
  const GIMG_Save_Options so = GIMG_SAVE_OPTIONS_INIT;
  hoist(strip_jpegs(sg, 8, so), &strip_tables, &strips);
  gimg_raster_destroy(sg);
  const size_t half = strip.size() / 2;
  const struct {
    const char * name;
    Bytes file;
    bool kept; ///< The written file keeps a thumbnail.
  } cases[] = {
      {"tn2_whole", tn2_file({}, {src.exif_jpeg}), true},
      {"tn2_tables", tn2_file(tables, {strip}), true},
      {"tn2_default_tables", tn2_file({}, {no_ac}), true},
      {"tn2_strips",
          tn2_file(strip_tables, strips, nullptr, geometry(24, 40, 8)), true},
      {"tn2_split",
          tn2_file(tables,
              {Bytes(strip.begin(), strip.begin() + (long)half),
                  Bytes(strip.begin() + (long)half, strip.end())}),
          false},
  };
  std::vector<std::string> paths;
  std::map<std::string, Bytes> written_thumb;
  // The JPEG the first two were cut from, for a decoder to compare against
  // what was written (the batch's djpeg probe reads this directory).
  (void)put("source_thumb.jpeg", src.exif_jpeg);
  for (const auto & c : cases) {
    Loaded in;
    try_load(c.file, false, &in);
    ASSERT_EQ(in.result, GIMG_OK) << c.name;
    const Bytes out = saved(in.doc, nullptr);
    Loaded back;
    try_load(out, true, &back);
    ASSERT_EQ(back.result, GIMG_OK) << c.name;
    const std::vector<Bytes> ex = blocks(back.doc, GIMG_JPEG_RAW_APP1_EXIF);
    ASSERT_EQ(ex.size(), 1u) << c.name;
    written_thumb[std::string(c.name) + "_saved.jpg"] = ifd1_jpeg(ex[0]);
    EXPECT_EQ(ifd1_jpeg(ex[0]).empty(), !c.kept) << c.name;
    paths.push_back(put(std::string(c.name) + ".jpg", c.file));
    paths.push_back(put(std::string(c.name) + "_saved.jpg", out));
  }
  std::string raw;
  const std::map<std::string, std::string> verdict = validate(paths, &raw);
  ASSERT_EQ(verdict.size(), paths.size()) << raw;
  for (const auto & c : cases) {
    const std::string in = std::string(c.name) + ".jpg";
    const std::string out = std::string(c.name) + "_saved.jpg";
    EXPECT_NE(verdict.at(in), "OK")
        << in << ": the control, a Compression 7 IFD1\n" << raw;
    EXPECT_EQ(verdict.at(out), "OK") << out << "\n" << raw;
    if (!c.kept) {
      continue;
    }
    const std::string thumb = exiftool(
        {"exiftool", "-b", "-ThumbnailImage", out_dir() + "/" + out},
        {out_dir() + "/" + out}, std::string(c.name) + "_thumb");
    const Bytes & ours = written_thumb.at(out);
    EXPECT_EQ(Bytes(thumb.begin(), thumb.end()), ours)
        << out << ": ExifTool extracts the JPEG IFD1 names";
  }
  // The relabelled thumbnails are the file's own JPEG data.
  EXPECT_EQ(written_thumb.at("tn2_whole_saved.jpg"), src.exif_jpeg);
  EXPECT_EQ(scan_of(written_thumb.at("tn2_tables_saved.jpg")),
      scan_of(src.exif_jpeg));
}

// ---------------------------------------------------------------------------
// What djpeg (libjpeg-turbo 3.0.4's djpeg-static, a decoder that is not
// this library) makes of what was written
// ---------------------------------------------------------------------------

ORACLE_SENTINEL(JpegThumbnailSave, libjpeg12)

namespace {

/** A PNM's samples (P5 or P6), or none. */
Bytes pnm_samples(const std::string & pnm) {
  std::istringstream in(pnm);
  std::string magic;
  int w = 0, h = 0, max = 0;
  in >> magic >> w >> h >> max;
  in.get();
  if ((magic != "P5" && magic != "P6") || w <= 0 || h <= 0 || max != 255) {
    return {};
  }
  const size_t n = (size_t)w * (size_t)h * (magic == "P6" ? 3u : 1u);
  const std::string rest = pnm.substr((size_t)in.tellg());
  return rest.size() == n ? Bytes(rest.begin(), rest.end()) : Bytes();
}

/** djpeg's decode of @p jpeg (with @p flags before the file), its exit
 * status in *@p status. */
Bytes djpeg(const Bytes & jpeg, const std::string & name,
    const std::vector<std::string> & flags, int * status) {
  const std::string in = put(name + ".jpg", jpeg);
  const std::string out = out_dir() + "/" + name + ".pnm";
  oracle_gate::Call call;
  call.reference = "libjpeg12";
  call.scratch = {out_dir()};
  call.argv = {"/opt/libjpeg-turbo/bin/djpeg-static", "-pnm"};
  call.argv.insert(call.argv.end(), flags.begin(), flags.end());
  call.argv.insert(call.argv.end(), {"-outfile", out, in});
  call.inputs = {in};
  call.stderr_path = out_dir() + "/" + name + ".djpeg.err";
  *status = oracle_gate::run(call);
  return *status == 0 ? pnm_samples(slurp(out)) : Bytes();
}

} // namespace

/**
 * djpeg, as a black box, reads the stream a split TechNote 2 thumbnail was
 * joined into as the strips themselves: the joined stream decodes to the
 * strips' own decodes stacked, sample for sample, for a gray picture and an
 * unsubsampled color one, Huffman or arithmetic coded; for 4:2:0 it does with its box upsampler
 * (-nosmooth), and with its default, interpolating one only the rows beside
 * a seam differ (by a few levels), which is the report's caveat. And a
 * stream that leaned on a reader's default tables reads
 * with Table K.5 written into it as the stream it was cut from (coded with
 * Annex K's tables) - while djpeg itself refuses the stream that leaned on
 * them, a recovery it does not make in a progressive frame.
 */
TEST(JpegThumbnailSave, DjpegReadsAJoinedTechNote2ThumbnailAsItsStrips) {
  if (!oracle_gate::reachable("libjpeg12")) {
    GTEST_SKIP() << "the sentinel for libjpeg12 has failed the run";
  }
  GIMG_Raster * gray = raster_of(24, 40, &GIMG_PIXEL_GRAY8, 7);
  GIMG_Raster * color = smooth_of(24, 40, 8);
  const struct {
    const char * name;
    GIMG_Raster * r;
    uint8_t chroma;
    uint32_t rows;
    bool arithmetic = false;
  } cases[] = {
      {"gray", gray, GIMG_JPEG_CHROMA_444, 8},
      {"c444", color, GIMG_JPEG_CHROMA_444, 8},
      {"c420", color, GIMG_JPEG_CHROMA_420, 16},
      {"arith", color, GIMG_JPEG_CHROMA_444, 8, true},
  };
  for (const auto & c : cases) {
    GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
    o.jpeg_chroma_subsampling = c.chroma;
    o.jpeg_arithmetic = c.arithmetic ? 1u : 0u;
    const std::vector<Bytes> jpegs = strip_jpegs(c.r, c.rows, o);
    Bytes tables;
    std::vector<Bytes> strips;
    hoist(jpegs, &tables, &strips);
    Loaded in;
    try_load(tn2_file(tables, strips, nullptr, geometry(24, 40, (uint16_t)c.rows)),
        false, &in);
    ASSERT_EQ(in.result, GIMG_OK) << c.name;
    const Bytes out = saved(in.doc, nullptr);
    (void)put(std::string("strips_") + c.name + "_saved.jpg", out);
    Loaded back;
    try_load(out, true, &back);
    ASSERT_EQ(back.result, GIMG_OK) << c.name;
    const Bytes joined = ifd1_jpeg(blocks(back.doc, GIMG_JPEG_RAW_APP1_EXIF)[0]);
    ASSERT_FALSE(joined.empty()) << c.name;
    const bool sub = c.chroma == GIMG_JPEG_CHROMA_420;
    for (int smooth = 0; smooth < (sub ? 2 : 1); smooth++) {
      const std::vector<std::string> flags =
          smooth == 0 && sub ? std::vector<std::string>{"-nosmooth"}
                             : std::vector<std::string>{};
      const std::string tag = std::string(c.name) + (flags.empty() ? "" : "_box");
      int st = -1;
      Bytes stacked;
      for (size_t k = 0; k < jpegs.size(); k++) {
        const Bytes px = djpeg(jpegs[k], tag + "_strip" + std::to_string(k), flags, &st);
        ASSERT_EQ(st, 0) << tag << " strip " << k;
        stacked.insert(stacked.end(), px.begin(), px.end());
      }
      const Bytes whole = djpeg(joined, tag + "_joined", flags, &st);
      ASSERT_EQ(st, 0) << tag << ": djpeg reads the joined stream";
      const std::string err = slurp(out_dir() + "/" + tag + "_joined.djpeg.err");
      for (const char * w : {"Corrupt", "Premature", "Bogus", "Invalid",
               "not defined", "arning"}) {
        EXPECT_EQ(err.find(w), std::string::npos)
            << tag << ": djpeg objects: " << err;
      }
      ASSERT_EQ(whole.size(), stacked.size()) << tag;
      if (!sub || !flags.empty()) {
        EXPECT_EQ(whole, stacked) << tag << ": the strips, sample for sample";
        continue;
      }
      // Interpolated: only the rows beside a seam may differ.
      const size_t row = 24u * 3u;
      int seam = 0, far = 0;
      for (size_t y = 0; y < 40; y++) {
        const bool beside = y % c.rows < 2 || y % c.rows >= c.rows - 2;
        for (size_t i = 0; i < row; i++) {
          const int d = std::abs((int)whole[y * row + i] - (int)stacked[y * row + i]);
          (beside ? seam : far) = std::max(beside ? seam : far, d);
        }
      }
      EXPECT_EQ(far, 0) << tag << ": away from the seams, the same";
      EXPECT_LE(seam, 8) << tag << ": beside them, close";
    }
  }
  gimg_raster_destroy(gray);
  gimg_raster_destroy(color);

  // Default tables. djpeg makes no such recovery in a progressive frame (it
  // refuses the stream that leaned on them), and reads the stream with Table
  // K.5 supplied to the samples of the stream it was cut from, which this
  // library's writer coded with Annex K's tables.
  GIMG_Raster * g = raster_of(8, 8, &GIMG_PIXEL_GRAY8, 5);
  GIMG_Save_Options po = GIMG_SAVE_OPTIONS_INIT;
  po.jpeg_progressive = 1;
  const Bytes coded = jpeg_with(g, po);
  const Bytes no_ac = without_ac_tables(coded);
  gimg_raster_destroy(g);
  Loaded in;
  try_load(tn2_file({}, {no_ac}), false, &in);
  ASSERT_EQ(in.result, GIMG_OK);
  const Bytes out = saved(in.doc, nullptr);
  Loaded back;
  try_load(out, true, &back);
  ASSERT_EQ(back.result, GIMG_OK);
  const Bytes supplied = ifd1_jpeg(blocks(back.doc, GIMG_JPEG_RAW_APP1_EXIF)[0]);
  int st = -1;
  (void)djpeg(no_ac, "default_tables_source", {}, &st);
  EXPECT_NE(st, 0) << "djpeg refuses a progressive stream with no AC tables";
  EXPECT_NE(slurp(out_dir() + "/default_tables_source.djpeg.err")
                .find("was not defined"),
      std::string::npos);
  const Bytes theirs = djpeg(coded, "default_tables_coded", {}, &st);
  ASSERT_EQ(st, 0);
  const Bytes ours = djpeg(supplied, "default_tables_supplied", {}, &st);
  ASSERT_EQ(st, 0) << "djpeg reads it with the tables supplied";
  EXPECT_FALSE(theirs.empty());
  EXPECT_EQ(ours, theirs) << "to the samples it was coded from";

  // A baseline thumbnail with no DHT: djpeg reads the stream as it came and
  // as relabelled with Annex K's tables to the samples it was coded from.
  GIMG_Raster * col = smooth_of(16, 16, 9);
  const Bytes bcoded = jpeg_of(col);
  gimg_raster_destroy(col);
  const Bytes bare = without_dht(bcoded);
  Loaded bin;
  try_load(tn2_file({}, {bare}), false, &bin);
  ASSERT_EQ(bin.result, GIMG_OK);
  Loaded bback;
  try_load(saved(bin.doc, nullptr), true, &bback);
  ASSERT_EQ(bback.result, GIMG_OK);
  const Bytes relabelled =
      ifd1_jpeg(blocks(bback.doc, GIMG_JPEG_RAW_APP1_EXIF)[0]);
  const Bytes bwant = djpeg(bcoded, "baseline_coded", {}, &st);
  ASSERT_EQ(st, 0);
  EXPECT_EQ(djpeg(bare, "baseline_bare", {}, &st), bwant)
      << "djpeg reads the bare stream by Annex K's tables";
  EXPECT_EQ(st, 0);
  EXPECT_EQ(djpeg(relabelled, "baseline_relabelled", {}, &st), bwant)
      << "and the relabelled one to the same samples";
  EXPECT_EQ(st, 0);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
