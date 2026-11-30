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
 * Every thumbnail a JPEG holds and its document does not is said.
 *
 * A thumbnail is optional: the main image does not depend on it, so a lenient
 * load that cannot read one goes on without it. Until 2026-11-29 most of the
 * ways that happens went on without a word - an Exif IFD1 the parser calls
 * corrupt, an uncompressed thumbnail whose strips are short, overlapping or
 * of a depth or photometric interpretation not read here, a compression none
 * of the readers takes, a JFIF or JFXX thumbnail whose segment is shorter
 * than its pixels - and the caller got a document of one item and GIMG_OK, as
 * for a file with no thumbnail at all. Each is built here by hand and must
 * now come back with one warning, and be refused under strict as a recovery
 * (GIMG_ERR_CORRUPT); files that hold no thumbnail must still say nothing.
 */

#include <cstdint>
#include <cstring>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

const char * const unread =
    "an embedded thumbnail could not be read and was dropped";
const char * const unfindable =
    "the Exif directories could not be read, so a thumbnail they hold was "
    "not looked for";

/** A 16 x 16 gray JPEG from the library's writer, JFIF APP0 and all. */
Bytes base_jpeg() {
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
  Bytes b(static_cast<const uint8_t *>(data),
      static_cast<const uint8_t *>(data) + size);
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
  return b;
}

/**
 * @p jpeg with an APPn segment of @p payload added after the segments it
 * opens with (SOI, then its APP0s), so that a JFIF APP0 added here is the
 * last one the loader sees and the one it keeps.
 */
Bytes with_segment(const Bytes & jpeg, uint8_t marker, const Bytes & payload) {
  size_t at = 2;
  while (at + 4 <= jpeg.size() && jpeg[at] == 0xFF && jpeg[at + 1] == 0xE0) {
    at += 2 + (((size_t)jpeg[at + 2] << 8) | jpeg[at + 3]);
  }
  Bytes seg = {0xFF, marker, (uint8_t)((payload.size() + 2) >> 8),
      (uint8_t)(payload.size() + 2)};
  seg.insert(seg.end(), payload.begin(), payload.end());
  Bytes out(jpeg.begin(), jpeg.begin() + (long)at);
  out.insert(out.end(), seg.begin(), seg.end());
  out.insert(out.end(), jpeg.begin() + (long)at, jpeg.end());
  return out;
}

/** One little-endian TIFF directory entry with its value inline. */
struct Entry {
  uint16_t tag, type;
  uint32_t count, value;
};

void le16(Bytes & b, uint32_t v) {
  b.push_back((uint8_t)v);
  b.push_back((uint8_t)(v >> 8));
}
void le32(Bytes & b, uint32_t v) {
  le16(b, v & 0xFFFFu);
  le16(b, v >> 16);
}

/**
 * An Exif APP1 payload: "Exif\0\0", a little-endian TIFF header, an empty
 * IFD0 that links to an IFD1 of @p ifd1 (at @p ifd1_at when nonzero, else
 * straight after IFD0), and @p tail after the directories. Offsets in
 * @p ifd1's values are from the TIFF header, and data_at() says where the
 * tail starts.
 */
struct Exif {
  std::vector<Entry> ifd1;
  Bytes tail;
  uint32_t ifd1_at = 0;  ///< Override for the link (0: the real place).
  bool cut_table = false; ///< End the blob inside IFD1's entry table.

  uint32_t real_ifd1() const { return 8u + 2u + 4u; }
  uint32_t data_at() const {
    return real_ifd1() + 2u + 12u * (uint32_t)ifd1.size() + 4u;
  }
  Bytes payload() const {
    Bytes t = {'I', 'I', 42, 0};
    le32(t, 8);
    le16(t, 0); // IFD0: no entries
    le32(t, ifd1_at ? ifd1_at : real_ifd1());
    le16(t, (uint32_t)ifd1.size());
    for (const Entry & e : ifd1) {
      le16(t, e.tag);
      le16(t, e.type);
      le32(t, e.count);
      if (e.type == 3 && e.count == 1) {
        le16(t, e.value);
        le16(t, 0);
      }
      else {
        le32(t, e.value);
      }
    }
    le32(t, 0);
    t.insert(t.end(), tail.begin(), tail.end());
    if (cut_table) {
      t.resize(real_ifd1() + 2u + 6u);
    }
    Bytes p = {'E', 'x', 'i', 'f', 0, 0};
    p.insert(p.end(), t.begin(), t.end());
    return p;
  }
};

const uint16_t SHORT = 3, LONG = 4;
const uint16_t WIDTH = 0x100, LENGTH = 0x101, BITS = 0x102, COMPRESSION = 0x103,
               PHOTOMETRIC = 0x106, STRIP_OFFSETS = 0x111, PLANAR = 0x11C,
               STRIP_BYTES = 0x117, JIF = 0x201, JIF_LENGTH = 0x202;

/** An uncompressed IFD1: @p w x @p h, @p bits, @p photometric, one strip. */
Exif uncompressed(uint32_t w, uint32_t h, uint32_t bits, uint32_t photometric,
    uint32_t strip_bytes, uint32_t strip_bytes_held) {
  Exif e;
  e.ifd1 = {{WIDTH, SHORT, 1, w}, {LENGTH, SHORT, 1, h}, {BITS, SHORT, 1, bits},
      {COMPRESSION, SHORT, 1, 1}, {PHOTOMETRIC, SHORT, 1, photometric},
      {STRIP_OFFSETS, LONG, 1, 0}, {STRIP_BYTES, LONG, 1, strip_bytes}};
  e.ifd1[5].value = e.data_at();
  e.tail.assign(strip_bytes_held, 0x55);
  return e;
}

struct Loaded {
  GIMG_Result load = GIMG_ERR_INTERNAL;
  size_t items = 0;
  std::vector<std::string> said;     ///< Every diagnostic's sentence.
  std::vector<GIMG_Diag_Severity> severity;
  std::vector<size_t> offset;
  std::vector<GIMG_Diag_Cause> cause;
};

Loaded load(const Bytes & file, bool strict) {
  Loaded out;
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Load_Options o = GIMG_LOAD_OPTIONS_INIT;
  o.strict = strict ? 1u : 0u;
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  GIMG_Doc * doc = nullptr;
  out.load = gimg_doc_load(s, &o, &d, &doc);
  out.items = doc ? gimg_doc_item_count(doc) : 0u;
  for (size_t i = 0; i < d.count; i++) {
    out.said.push_back(d.items[i].recommended_action
            ? d.items[i].recommended_action
            : "");
    out.severity.push_back(d.items[i].severity);
    out.offset.push_back(d.items[i].offset);
    out.cause.push_back(static_cast<GIMG_Diag_Cause>(d.items[i].cause));
  }
  gimg_diagnostics_destroy(&d);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
  return out;
}

struct Case {
  const char * name;
  Bytes file;
  const char * said; ///< The one warning expected, or NULL for none.
  bool nested = false; ///< A nested JPEG load reports first.
};

std::vector<Case> cases() {
  const Bytes base = base_jpeg();
  std::vector<Case> out;
  auto exif = [&](const char * name, const Exif & e, const char * said) {
    out.push_back({name, with_segment(base, 0xE1, e.payload()), said});
  };
  // Uncompressed thumbnails the reader cannot take.
  exif("uncompressed, strip shorter than its pixels",
      uncompressed(4, 4, 8, 2, 48, 47), unread);
  exif("uncompressed, strip that says it is longer than the block",
      uncompressed(4, 4, 8, 2, 4000, 48), unread);
  exif("uncompressed, 4 bits a sample", uncompressed(4, 4, 4, 1, 8, 8), unread);
  exif("uncompressed, RGB at 16 bits", uncompressed(4, 4, 16, 2, 96, 96),
      unread);
  exif("uncompressed, photometric 5 (separated)",
      uncompressed(4, 4, 8, 5, 64, 64), unread);
  exif("uncompressed, more pixels than a thumbnail may have",
      uncompressed(300, 300, 8, 1, 64, 64), unread);
  {
    Exif e = uncompressed(4, 4, 8, 1, 16, 16);
    e.ifd1.erase(e.ifd1.begin() + 2); // no BitsPerSample
    e.ifd1[4].value = e.data_at();
    exif("uncompressed, no BitsPerSample", e, unread);
  }
  // A JPEG (Compression 6) thumbnail whose bytes lie past the block, and one
  // whose length is zero.
  {
    Exif e;
    e.ifd1 = {{COMPRESSION, SHORT, 1, 6}, {JIF, LONG, 1, 0},
        {JIF_LENGTH, LONG, 1, 5000}};
    e.ifd1[1].value = e.data_at();
    e.tail.assign(16, 0xFF);
    exif("jpeg, past the block", e, unread);
    e.ifd1[2].value = 0;
    exif("jpeg, no length", e, unread);
    e.ifd1[2].value = 16;
    out.push_back({"jpeg, bytes that are not a JPEG",
        with_segment(base, 0xE1, e.payload()), unread, true});
  }
  // A TechNote 2 (Compression 7) strip past the block.
  {
    Exif e;
    e.ifd1 = {{COMPRESSION, SHORT, 1, 7}, {STRIP_OFFSETS, LONG, 1, 0},
        {STRIP_BYTES, LONG, 1, 9000}};
    e.ifd1[1].value = e.data_at();
    e.tail.assign(16, 0);
    exif("technote 2, past the block", e, unread);
  }
  // A compression none of the three readers takes.
  {
    Exif e = uncompressed(4, 4, 8, 1, 16, 16);
    e.ifd1[3].value = 8; // Deflate
    exif("compression 8", e, unread);
  }
  // IFD1 the directory walk calls corrupt.
  {
    Exif e = uncompressed(4, 4, 8, 1, 16, 16);
    e.ifd1_at = 60000;
    exif("IFD1 past the block", e, unfindable);
    Exif c = uncompressed(4, 4, 8, 1, 16, 16);
    c.cut_table = true;
    exif("IFD1's table cut short", c, unfindable);
  }
  // Controls: an IFD1 that holds no thumbnail, no IFD1, and a good thumbnail.
  {
    Exif e;
    e.ifd1 = {{0x11A, LONG, 1, 0}}; // XResolution only (value unread)
    exif("control: IFD1 without a thumbnail", e, nullptr);
    Exif none;
    none.ifd1 = {};
    Bytes p = none.payload();
    p[6 + 8 + 2] = 0; // IFD0's link: no IFD1
    p[6 + 8 + 3] = 0;
    p[6 + 8 + 4] = 0;
    p[6 + 8 + 5] = 0;
    out.push_back({"control: no IFD1", with_segment(base, 0xE1, p), nullptr});
  }
  // JFIF and JFXX thumbnails the segment cannot hold.
  {
    Bytes jfif = {'J', 'F', 'I', 'F', 0, 1, 2, 0, 0, 1, 0, 1, 4, 4};
    jfif.insert(jfif.end(), 15, 7); // 4 x 4 needs 48 (or 16, as gray)
    out.push_back({"jfif, shorter than its pixels",
        with_segment(base, 0xE0, jfif), unread});
    Bytes jfxx = {'J', 'F', 'X', 'X', 0, 0x13, 4, 4};
    jfxx.insert(jfxx.end(), 20, 7);
    out.push_back({"jfxx 3 bytes a pixel, short",
        with_segment(base, 0xE0, jfxx), unread});
    Bytes pal = {'J', 'F', 'X', 'X', 0, 0x11, 2, 2};
    pal.insert(pal.end(), 700, 1); // a palette is 768
    out.push_back({"jfxx 1 byte a pixel, short palette",
        with_segment(base, 0xE0, pal), unread});
    Bytes zero = {'J', 'F', 'X', 'X', 0, 0x13, 0, 4};
    out.push_back({"jfxx, zero wide", with_segment(base, 0xE0, zero), unread});
    Bytes code = {'J', 'F', 'X', 'X', 0, 0x12, 2, 2, 1, 2, 3, 4};
    out.push_back({"jfxx, extension code 0x12",
        with_segment(base, 0xE0, code), unread});
    Bytes empty = {'J', 'F', 'X', 'X', 0, 0x10};
    out.push_back({"jfxx JPEG, no bytes", with_segment(base, 0xE0, empty),
        unread});
  }
  return out;
}

} // namespace

TEST(JpegThumbnailDrops, EveryDroppedThumbnailIsSaid) {
  for (const Case & c : cases()) {
    SCOPED_TRACE(c.name);
    const Loaded lenient = load(c.file, false);
    ASSERT_EQ(lenient.load, GIMG_OK);
    EXPECT_EQ(lenient.items, 1u) << "nothing here is a readable thumbnail";
    if (!c.said) {
      EXPECT_TRUE(lenient.said.empty());
      const Loaded strict = load(c.file, true);
      EXPECT_EQ(strict.load, GIMG_OK);
      continue;
    }
    // Said once, last. A thumbnail the nested JPEG load could not read also
    // carries what that load said, before it, as warnings.
    if (lenient.said.empty()) {
      ADD_FAILURE() << "this used to say nothing";
      continue;
    }
    EXPECT_EQ(lenient.said.back(), c.said);
    size_t times = 0;
    for (size_t i = 0; i < lenient.said.size(); i++) {
      times += lenient.said[i] == c.said ? 1u : 0u;
      EXPECT_EQ(lenient.severity[i], GIMG_DIAG_WARNING);
    }
    EXPECT_EQ(times, 1u);
    EXPECT_EQ(lenient.said.size() > 1u, c.nested) << "only a nested load says more";
    EXPECT_GT(lenient.offset.back(), 0u) << "at the segment that holds it";
    // Every one of these breaks what Exif (or JFIF) says of its thumbnail:
    // damage, which strict refuses as CORRUPT.
    if (!c.nested && c.said == unread) {
      EXPECT_EQ(lenient.cause.back(), GIMG_DIAG_CAUSE_DAMAGE);
    }
    // Damage in the file: strict refuses it as a recovery, at the first one
    // said (for a nested load, what that load said), which becomes the one
    // error.
    const Loaded strict = load(c.file, true);
    EXPECT_EQ(strict.load, GIMG_ERR_CORRUPT);
    if (strict.said.empty()) {
      ADD_FAILURE() << "strict refused nothing";
      continue;
    }
    EXPECT_EQ(strict.said.back(), lenient.said.front());
    EXPECT_EQ(strict.severity.back(), GIMG_DIAG_ERROR);
    if (!c.nested) {
      EXPECT_EQ(strict.said.size(), 1u);
    }
  }
}

// The same blocks with the thumbnail made good load with it and say nothing,
// so the cases above fail for the defect each plants and not for the way the
// file was put together.
TEST(JpegThumbnailDrops, TheSameShapesMadeGoodLoadTheirThumbnail) {
  const Bytes base = base_jpeg();
  const Exif shapes[] = {
      uncompressed(4, 4, 8, 2, 48, 48),
      uncompressed(4, 4, 8, 1, 16, 16),
      uncompressed(4, 4, 16, 1, 32, 32),
  };
  for (const Exif & e : shapes) {
    const Loaded l = load(with_segment(base, 0xE1, e.payload()), true);
    EXPECT_EQ(l.load, GIMG_OK);
    EXPECT_EQ(l.items, 2u);
    EXPECT_TRUE(l.said.empty());
  }
  Bytes jfif = {'J', 'F', 'I', 'F', 0, 1, 2, 0, 0, 1, 0, 1, 4, 4};
  jfif.insert(jfif.end(), 48, 7);
  const Loaded j = load(with_segment(base, 0xE0, jfif), true);
  EXPECT_EQ(j.load, GIMG_OK);
  EXPECT_EQ(j.items, 2u);
  Bytes jfxx = {'J', 'F', 'X', 'X', 0, 0x13, 4, 4};
  jfxx.insert(jfxx.end(), 48, 7);
  const Loaded x = load(with_segment(base, 0xE0, jfxx), true);
  EXPECT_EQ(x.load, GIMG_OK);
  EXPECT_EQ(x.items, 2u);
}

/**
 * A thumbnail behind the one the document took is said.
 *
 * The document holds one thumbnail, item 1, and takes the first the file
 * gives: Exif's, then JFIF's, then JFXX's.  One behind it was left out
 * without a word, which is the silent drop f90c698e set out to end and left
 * here.  A lenient load says each once, at its APP0, as a warning.  A strict
 * load fails with GIMG_ERR_UNSUPPORTED, that sentence its error: the file is
 * not damaged (GIMG_ERR_CORRUPT, which a warning under strict would have
 * become) and no memory or limit was refused; what is missing is a document
 * that holds two.  The bytes stay in the raw APP0 either way, and a JPEG save
 * writes them again.  Every thumbnail here reads on its own
 * (TheSameShapesMadeGoodLoadTheirThumbnail).
 */
TEST(JpegThumbnailDrops, AThumbnailBehindTheOneTakenIsSaid) {
  const char * const behind =
      "an embedded thumbnail was left out: the document holds one, and an "
      "earlier one in the file was taken (Exif before JFIF before JFXX); its "
      "bytes are kept with the APP0 segment";
  const Bytes base = base_jpeg();
  const Bytes exif = uncompressed(4, 4, 8, 2, 48, 48).payload();
  Bytes jfif = {'J', 'F', 'I', 'F', 0, 1, 2, 0, 0, 1, 0, 1, 4, 4};
  jfif.insert(jfif.end(), 48, 7);
  Bytes jfxx = {'J', 'F', 'X', 'X', 0, 0x13, 4, 4};
  jfxx.insert(jfxx.end(), 48, 9);
  const struct {
    const char * name;
    Bytes file;
    size_t times;
  } cases[] = {
      {"exif, then jfif", with_segment(with_segment(base, 0xE0, jfif), 0xE1,
                              exif),
          1u},
      {"exif, then jfxx", with_segment(with_segment(base, 0xE0, jfxx), 0xE1,
                              exif),
          1u},
      {"jfif, then jfxx", with_segment(with_segment(base, 0xE0, jfif), 0xE0,
                              jfxx),
          1u},
      {"exif, then jfif and jfxx",
          with_segment(
              with_segment(with_segment(base, 0xE0, jfif), 0xE0, jfxx), 0xE1,
              exif),
          2u},
      {"control: exif alone", with_segment(base, 0xE1, exif), 0u},
  };
  for (const auto & c : cases) {
    SCOPED_TRACE(c.name);
    const Loaded l = load(c.file, false);
    ASSERT_EQ(l.load, GIMG_OK);
    EXPECT_EQ(l.items, 2u);
    EXPECT_EQ(l.said.size(), c.times);
    for (size_t i = 0; i < l.said.size(); i++) {
      EXPECT_EQ(l.said[i], behind) << "nothing else is wrong with the file";
      EXPECT_EQ(l.severity[i], GIMG_DIAG_WARNING);
      EXPECT_GT(l.offset[i], 0u) << "at the APP0 that holds it";
    }
    const Loaded s = load(c.file, true);
    if (c.times == 0u) {
      EXPECT_EQ(s.load, GIMG_OK);
      EXPECT_TRUE(s.said.empty());
      continue;
    }
    EXPECT_EQ(s.load, GIMG_ERR_UNSUPPORTED);
    ASSERT_EQ(s.said.size(), 1u) << "refused at the first";
    EXPECT_EQ(s.said[0], behind);
    EXPECT_EQ(s.severity[0], GIMG_DIAG_ERROR);
    EXPECT_EQ(s.offset[0], l.offset[0]);
  }
}

// Exif 2.3 4.5.8 allows an uncompressed thumbnail as baseline TIFF RGB or as
// TIFF 6.0 YCbCr, chunky or planar (Table 21). This library reads RGB (and
// gray) chunky. A YCbCr or planar RGB one is a valid file whose thumbnail the
// document cannot hold: said, its cause UNREPRESENTABLE, and refused by a
// strict load as GIMG_ERR_UNSUPPORTED, not as damage. A planar one used to
// be read as though it were chunky, a thumbnail of the wrong colours said
// nowhere. The controls: a PlanarConfiguration the TIFF field does not
// define is damage, and a planar gray thumbnail (one sample a pixel, so the
// same bytes either way) is read.
TEST(JpegThumbnailDrops, AThumbnailExifAllowsInAFormNotReadIsUnrepresentable) {
  const Bytes base = base_jpeg();
  struct Form {
    const char * name;
    Exif e;
    GIMG_Diag_Cause cause; ///< NONE: read, as item 1
  };
  std::vector<Form> forms;
  {
    Exif y = uncompressed(4, 4, 8, 6, 48, 48); // YCbCr, 4:4:4 bytes
    forms.push_back({"YCbCr", y, GIMG_DIAG_CAUSE_UNREPRESENTABLE});
    Exif p = uncompressed(4, 4, 8, 2, 48, 48);
    p.ifd1.push_back({PLANAR, SHORT, 1, 2});
    p.ifd1[5].value = p.data_at();
    forms.push_back({"planar RGB", p, GIMG_DIAG_CAUSE_UNREPRESENTABLE});
    Exif q = uncompressed(4, 4, 8, 2, 48, 48);
    q.ifd1.push_back({PLANAR, SHORT, 1, 3});
    q.ifd1[5].value = q.data_at();
    forms.push_back({"control: PlanarConfiguration 3", q, GIMG_DIAG_CAUSE_DAMAGE});
    Exif g = uncompressed(4, 4, 8, 1, 16, 16);
    g.ifd1.push_back({PLANAR, SHORT, 1, 2});
    g.ifd1[5].value = g.data_at();
    forms.push_back({"control: planar gray", g, GIMG_DIAG_CAUSE_NONE});
    Exif c = uncompressed(4, 4, 8, 2, 48, 48);
    forms.push_back({"control: chunky RGB", c, GIMG_DIAG_CAUSE_NONE});
  }
  for (const Form & f : forms) {
    SCOPED_TRACE(f.name);
    const Bytes file = with_segment(base, 0xE1, f.e.payload());
    const Loaded lenient = load(file, false);
    ASSERT_EQ(lenient.load, GIMG_OK);
    const Loaded strict = load(file, true);
    if (f.cause == GIMG_DIAG_CAUSE_NONE) {
      EXPECT_EQ(lenient.items, 2u);
      EXPECT_TRUE(lenient.said.empty());
      EXPECT_EQ(strict.load, GIMG_OK);
      continue;
    }
    EXPECT_EQ(lenient.items, 1u) << "a thumbnail read in a form not read";
    ASSERT_EQ(lenient.said.size(), 1u);
    EXPECT_EQ(lenient.said[0], unread);
    EXPECT_EQ(lenient.severity[0], GIMG_DIAG_WARNING);
    EXPECT_EQ(lenient.cause[0], f.cause);
    EXPECT_EQ(strict.load, f.cause == GIMG_DIAG_CAUSE_DAMAGE ? GIMG_ERR_CORRUPT
                                                              : GIMG_ERR_UNSUPPORTED);
    ASSERT_FALSE(strict.said.empty());
    EXPECT_EQ(strict.severity.back(), GIMG_DIAG_ERROR);
    EXPECT_EQ(strict.cause.back(), f.cause);
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
