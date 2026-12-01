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
 * PNG image data that does not decode, and the readings of a broken APNG that
 * are not PNG 13.1's static image.
 *
 * The readings pinned here were measured on files of the same shapes, as black
 * boxes, with libpng 1.6.48, Pillow 11.1.0, image-rs, Go image/png, ffmpeg
 * 7.1, Chrome 156 and Firefox 158:
 *
 * - data past the image's rows or past the zlib stream: every one reads the
 *   image (Go refuses further rows);
 * - every row there and the Adler-32 wrong: Chrome and image-rs read the rows,
 *   libpng, Go, Pillow and ffmpeg refuse (ffmpeg leaves an APNG frame out);
 * - every row there and the Adler-32 missing, part missing, or the DEFLATE
 *   data never ended: Chrome and image-rs read the rows, as do Pillow and
 *   ffmpeg for most of these shapes, and libpng and Go refuse;
 * - every row there and then damaged DEFLATE data: none of them reads it;
 * - data that stops short: Pillow and ffmpeg read the rows there are;
 * - a frame that does not inflate: ffmpeg leaves it out and plays on;
 * - errors in the animation's chunks: ffmpeg does not check sequence numbers,
 *   plays the frames the file has, reads a dispose operation past 2 as none,
 *   leaves out a frame with no area, no data or a blend operation past 1, and
 *   stops before a rectangle past the canvas, a wrong-length fcTL or an fcTL
 *   with no fdAT.
 *
 * Every file here is built by hand with the library's own chunk writer.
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

#include "../../src/codec/png/png_internal.h"

namespace {

using Bytes = std::vector<uint8_t>;

struct Chunk {
  std::string type;
  Bytes data;
};
using Chunks = std::vector<Chunk>;

void be32(Bytes & b, uint32_t v) {
  for (int s = 24; s >= 0; s -= 8) {
    b.push_back((uint8_t)(v >> s));
  }
}

Bytes png(const Chunks & chunks) {
  Bytes out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  for (const Chunk & c : chunks) {
    GIMG_Stream * s = nullptr;
    EXPECT_EQ(gimg_stream_create_memory_output(&s), GIMG_OK);
    const uint32_t id = ((uint32_t)(uint8_t)c.type[0] << 24) |
        ((uint32_t)(uint8_t)c.type[1] << 16) |
        ((uint32_t)(uint8_t)c.type[2] << 8) | (uint32_t)(uint8_t)c.type[3];
    EXPECT_EQ(gimg_png_write_chunk(
                  s, id, c.data.empty() ? nullptr : c.data.data(),
                  c.data.size()),
        GIMG_OK);
    const void * p = nullptr;
    size_t n = 0;
    EXPECT_EQ(gimg_stream_output_buffer(s, &p, &n), GIMG_OK);
    out.insert(out.end(), (const uint8_t *)p, (const uint8_t *)p + n);
    gimg_stream_destroy(s);
  }
  return out;
}

/** A zlib stream of stored blocks. */
Bytes zlib_stored(const Bytes & raw) {
  Bytes z = {0x78, 0x01};
  size_t at = 0;
  do {
    const size_t n = raw.size() - at > 65535u ? 65535u : raw.size() - at;
    z.push_back(at + n == raw.size() ? 1 : 0);
    z.push_back((uint8_t)n);
    z.push_back((uint8_t)(n >> 8));
    z.push_back((uint8_t)~n);
    z.push_back((uint8_t)(~n >> 8));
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

struct Rgb {
  uint8_t r, g, b;
};
const Rgb kRed = {200, 0, 0}, kGreen = {0, 200, 0}, kBlue = {0, 0, 200},
          kWhite = {200, 200, 200};

/** @a rows filtered rows (filter None) of @a w pixels of @a c. */
Bytes rows_of(Rgb c, uint32_t w, uint32_t rows) {
  Bytes raw;
  for (uint32_t y = 0; y < rows; y++) {
    raw.push_back(0);
    for (uint32_t x = 0; x < w; x++) {
      raw.insert(raw.end(), {c.r, c.g, c.b});
    }
  }
  return raw;
}

Bytes good(Rgb c, uint32_t w = 4, uint32_t h = 4) {
  return zlib_stored(rows_of(c, w, h));
}

/** The ways a 4 x 4 image's data goes wrong. `rows` is how many of its rows a
 * read of what there is still gives; -1 for data no reading gives rows of and
 * which a still image therefore never reads. */
struct Bad {
  const char * name;
  int rows;
  GIMG_Result refused; ///< What a decode without READ answers.
};
const std::vector<Bad> kBad = {
    {"damaged DEFLATE data after the last row", 4, GIMG_ERR_CORRUPT},
    {"the stream cut in its third row", 2, GIMG_ERR_CORRUPT},
    {"a whole stream of two rows", 2, GIMG_ERR_CORRUPT},
    {"a filter type of 7 in the third row", 2, GIMG_ERR_CORRUPT},
    {"a block type DEFLATE does not define", -1, GIMG_ERR_CORRUPT},
    {"a header whose method is not 8", -1, GIMG_ERR_FORMAT},
    {"a preset dictionary", -1, GIMG_ERR_FORMAT},
    {"three bytes", -1, GIMG_ERR_CORRUPT},
    {"nothing but the header", -1, GIMG_ERR_CORRUPT},
};

Bytes bad(size_t kind, Rgb c) {
  Bytes z = good(c);
  const size_t row = 1 + 4 * 3;
  switch (kind) {
  case 0:
    // The block is not the last, and the next one is of the type DEFLATE
    // reserves.
    z[2] = 0;
    z.resize(z.size() - 4);
    z.insert(z.end(), {0x07, 0, 0, 0, 0});
    break;
  case 1:
    z.resize(2 + 5 + 2 * row + 5);
    break;
  case 2:
    z = zlib_stored(rows_of(c, 4, 2));
    break;
  case 3: {
    Bytes raw = rows_of(c, 4, 4);
    raw[2 * row] = 7;
    z = zlib_stored(raw);
    break;
  }
  case 4:
    z[2] = 0x07;
    break;
  case 5:
    z[0] = 0x79;
    z[1] = 0x9C;
    break;
  case 6:
    z = {0x78, 0xBB, 0, 0, 0, 1, 3, 0, 0, 0, 0, 1};
    break;
  case 7:
    z.resize(3);
    break;
  default:
    z = {0x78, 0x01, 0, 0, 0, 0};
    break;
  }
  return z;
}

Chunk ihdr(uint32_t w = 4, uint32_t h = 4, uint8_t interlace = 0) {
  Bytes d;
  be32(d, w);
  be32(d, h);
  d.insert(d.end(), {8, 2, 0, 0, interlace});
  return {"IHDR", d};
}

Chunk actl(uint32_t frames) {
  Bytes d;
  be32(d, frames);
  be32(d, 0);
  return {"acTL", d};
}

Chunk fctl(uint32_t sequence, uint32_t w = 4, uint32_t h = 4, uint32_t x = 0,
    uint32_t y = 0, uint8_t dispose = 0, uint8_t blend = 0) {
  Bytes d;
  for (uint32_t v : {sequence, w, h, x, y}) {
    be32(d, v);
  }
  d.insert(d.end(), {0, 1, 0, 10, dispose, blend});
  return {"fcTL", d};
}

Chunk fdat(uint32_t sequence, const Bytes & data) {
  Bytes d;
  be32(d, sequence);
  d.insert(d.end(), data.begin(), data.end());
  return {"fdAT", d};
}

const Chunk kIend = {"IEND", {}};

/** A red static image that is not a frame, and three frames. */
Bytes apart(const Bytes & a, const Bytes & b, const Bytes & c,
    const Bytes & still = good(kRed)) {
  return png({ihdr(), actl(3), {"IDAT", still}, fctl(0), fdat(1, a), fctl(2),
      fdat(3, b), fctl(4), fdat(5, c), kIend});
}

/** Three frames, the first of them the IDAT image. */
Bytes shown(const Bytes & a, const Bytes & b, const Bytes & c) {
  return png({ihdr(), actl(3), fctl(0), {"IDAT", a}, fctl(1), fdat(2, b),
      fctl(3), fdat(4, c), kIend});
}

struct Loaded {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  GIMG_Doc * doc = nullptr;
  std::vector<GIMG_Diagnostic> said;
  Loaded() = default;
  Loaded(const Loaded &) = delete;
  Loaded(Loaded && o) noexcept
      : result(o.result), doc(o.doc), said(std::move(o.said)) {
    o.doc = nullptr;
  }
  ~Loaded() {
    gimg_doc_destroy(doc);
  }
};

struct How {
  uint8_t data = GIMG_PNG_BAD_DATA_STATIC;
  uint8_t errors = GIMG_PNG_APNG_ERRORS_STATIC;
  uint8_t strict = 0;
};

Loaded load(const Bytes & file, How how = How()) {
  Loaded out;
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Load_Options o = GIMG_LOAD_OPTIONS_INIT;
  o.png_bad_data = how.data;
  o.png_apng_errors = how.errors;
  o.strict = how.strict;
  GIMG_Diagnostics d;
  gimg_diagnostics_default(&d);
  out.result = gimg_doc_load(s, &o, &d, &out.doc);
  out.said.assign(d.items, d.items + d.count);
  gimg_diagnostics_destroy(&d);
  gimg_stream_destroy(s);
  return out;
}

struct Decoded {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  size_t warnings = 0;
  /** One letter a row, from each row's first pixel: R G B W, k for black, ?
   * for anything else. */
  std::string rows;
};

Decoded decode(const GIMG_Doc * doc, size_t item = 0, uint8_t strict = 0) {
  Decoded out;
  GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
  GIMG_Diagnostics d;
  gimg_diagnostics_default(&d);
  o.diagnostics = &d;
  o.strict = strict;
  GIMG_Raster * r = nullptr;
  out.result = gimg_item_decode(
      gimg_doc_item((GIMG_Doc *)doc, item), &o, &r);
  for (size_t i = 0; i < d.count; i++) {
    out.warnings += d.items[i].severity == GIMG_DIAG_WARNING &&
            d.items[i].cause == GIMG_DIAG_CAUSE_DAMAGE
        ? 1u
        : 0u;
  }
  gimg_diagnostics_destroy(&d);
  if (out.result != GIMG_OK) {
    return out;
  }
  const uint8_t * p = (const uint8_t *)gimg_raster_pixels_const(r);
  for (uint32_t y = 0; y < gimg_raster_height(r); y++) {
    const uint8_t * q = p + y * gimg_raster_stride_bytes(r);
    const char * name = "?";
    for (const auto & c : {std::pair<Rgb, const char *>{kRed, "R"},
             {kGreen, "G"}, {kBlue, "B"}, {kWhite, "W"}, {{0, 0, 0}, "k"}}) {
      if (q[0] == c.first.r && q[1] == c.first.g && q[2] == c.first.b) {
        name = c.second;
      }
    }
    out.rows += name;
  }
  gimg_raster_destroy(r);
  return out;
}

/** Every item's rows, spaced; "!" for one that does not decode. */
std::string items(const Loaded & l) {
  std::string out;
  if (l.result != GIMG_OK) {
    return "no load";
  }
  for (size_t i = 0; i < gimg_doc_item_count(l.doc); i++) {
    const Decoded d = decode(l.doc, i);
    out += (i ? " " : "") + (d.result == GIMG_OK ? d.rows : "!");
  }
  return out;
}

bool all_damage(const Loaded & l) {
  for (const GIMG_Diagnostic & d : l.said) {
    if (d.severity != GIMG_DIAG_WARNING || d.cause != GIMG_DIAG_CAUSE_DAMAGE) {
      return false;
    }
  }
  return !l.said.empty();
}

std::string read_as(int rows, const char * colour) {
  std::string s;
  for (int y = 0; y < 4; y++) {
    s += y < rows ? colour : "k";
  }
  return s;
}

void expect_refused_when_strict(const Bytes & f, How how) {
  how.strict = 1;
  const Loaded l = load(f, how);
  EXPECT_EQ(l.result, GIMG_ERR_CORRUPT);
  EXPECT_EQ(l.doc, nullptr);
}

} // namespace

TEST(PngBadData, TheControlsAreClean) {
  How strict;
  strict.strict = 1;
  for (const Bytes & f : {apart(good(kGreen), good(kBlue), good(kWhite)),
           shown(good(kGreen), good(kBlue), good(kWhite))}) {
    const Loaded l = load(f, strict);
    ASSERT_EQ(l.result, GIMG_OK);
    EXPECT_TRUE(l.said.empty());
    for (size_t i = 0; i < gimg_doc_item_count(l.doc); i++) {
      const Decoded d = decode(l.doc, i, 1);
      EXPECT_EQ(d.result, GIMG_OK);
      EXPECT_EQ(d.warnings, 0u);
    }
  }
}

TEST(PngBadData, AFrameThatDoesNotDecodeReadsTheStaticImage) {
  for (size_t k = 0; k < kBad.size(); k++) {
    SCOPED_TRACE(kBad[k].name);
    const Bytes a = apart(good(kGreen), bad(k, kBlue), good(kWhite));
    const Bytes s = shown(good(kGreen), bad(k, kBlue), good(kWhite));
    for (const auto & c : {std::pair<const Bytes *, const char *>{&a, "RRRR"},
             {&s, "GGGG"}}) {
      const Loaded l = load(*c.first);
      ASSERT_EQ(l.result, GIMG_OK);
      EXPECT_TRUE(all_damage(l));
      ASSERT_EQ(gimg_doc_item_count(l.doc), 1u);
      EXPECT_FALSE(gimg_doc_loop_count(l.doc, nullptr));
      EXPECT_EQ(items(l), c.second);
      expect_refused_when_strict(*c.first, How());
    }
  }
}

TEST(PngBadData, AFirstFrameThatIsTheStaticImageLeavesOneItemThatFails) {
  for (size_t k = 0; k < kBad.size(); k++) {
    SCOPED_TRACE(kBad[k].name);
    const Bytes f = shown(bad(k, kGreen), good(kBlue), good(kWhite));
    const Loaded l = load(f);
    ASSERT_EQ(l.result, GIMG_OK);
    EXPECT_TRUE(all_damage(l));
    ASSERT_EQ(gimg_doc_item_count(l.doc), 1u);
    EXPECT_EQ(decode(l.doc).result, kBad[k].refused);
  }
}

TEST(PngBadData, AStaticImageApartThatDoesNotDecodeLeavesTheAnimation) {
  const Bytes f =
      apart(good(kGreen), good(kBlue), good(kWhite), bad(0, kRed));
  How strict;
  strict.strict = 1;
  const Loaded l = load(f, strict);
  ASSERT_EQ(l.result, GIMG_OK);
  EXPECT_EQ(items(l), "GGGG BBBB WWWW !");
}

TEST(PngBadData, SkipLeavesTheFrameOut) {
  How how;
  how.data = GIMG_PNG_BAD_DATA_SKIP;
  for (size_t k = 0; k < kBad.size(); k++) {
    SCOPED_TRACE(kBad[k].name);
    const Loaded a =
        load(apart(good(kGreen), bad(k, kBlue), good(kWhite)), how);
    EXPECT_TRUE(all_damage(a));
    EXPECT_EQ(items(a), "GGGG WWWW RRRR");
    EXPECT_EQ(items(load(
                  shown(good(kGreen), bad(k, kBlue), good(kWhite)), how)),
        "GGGG WWWW");
    // The IDAT image goes with the frame it was.
    EXPECT_EQ(items(load(
                  shown(bad(k, kGreen), good(kBlue), good(kWhite)), how)),
        "BBBB WWWW");
    expect_refused_when_strict(
        apart(good(kGreen), bad(k, kBlue), good(kWhite)), how);
    // With no frame left, the static image.
    const Loaded none =
        load(apart(bad(k, kGreen), bad(k, kBlue), bad(k, kWhite)), how);
    EXPECT_EQ(items(none), "RRRR");
    EXPECT_FALSE(gimg_doc_loop_count(none.doc, nullptr));
  }
}

TEST(PngBadData, ReadTakesWhatTheDataGives) {
  How how;
  how.data = GIMG_PNG_BAD_DATA_READ;
  for (size_t k = 0; k < kBad.size(); k++) {
    SCOPED_TRACE(kBad[k].name);
    const int rows = kBad[k].rows < 0 ? 0 : kBad[k].rows;
    const Loaded a =
        load(apart(good(kGreen), bad(k, kBlue), good(kWhite)), how);
    ASSERT_EQ(a.result, GIMG_OK);
    EXPECT_TRUE(all_damage(a));
    EXPECT_EQ(items(a), "GGGG " + read_as(rows, "B") + " WWWW RRRR");
    EXPECT_EQ(decode(a.doc, 1).warnings, 1u);
    EXPECT_EQ(decode(a.doc, 1, 1).result, GIMG_ERR_CORRUPT);
    expect_refused_when_strict(
        apart(good(kGreen), bad(k, kBlue), good(kWhite)), how);

    // A still image: the same, but one that gives no row is still refused.
    const Loaded still =
        load(png({ihdr(), {"IDAT", bad(k, kBlue)}, kIend}), how);
    ASSERT_EQ(still.result, GIMG_OK);
    const Decoded d = decode(still.doc);
    if (kBad[k].rows < 0) {
      EXPECT_EQ(d.result, kBad[k].refused);
    }
    else {
      ASSERT_EQ(d.result, GIMG_OK);
      EXPECT_EQ(d.rows, read_as(rows, "B"));
      EXPECT_EQ(d.warnings, 1u);
      EXPECT_EQ(decode(still.doc, 0, 1).result, GIMG_ERR_CORRUPT);
    }
    // And without the option it is refused as it was.
    const Loaded plain = load(png({ihdr(), {"IDAT", bad(k, kBlue)}, kIend}));
    ASSERT_EQ(plain.result, GIMG_OK);
    EXPECT_EQ(decode(plain.doc).result, kBad[k].refused);
  }
}

/** Every row of a 4 x 4 image there, under a stream with no Adler-32 that
 * agrees with them. */
std::vector<std::pair<const char *, Bytes>> unchecked(Rgb c) {
  const Bytes z = good(c);
  Bytes wrong = z;
  wrong.back() ^= 1;
  Bytes wrong_and_more = wrong;
  wrong_and_more.insert(wrong_and_more.end(), {'j', 'u', 'n', 'k'});
  Bytes unended(z.begin(), z.end() - 4);
  unended[2] = 0; // The one stored block is not the last.
  auto less = [&](size_t n) { return Bytes(z.begin(), z.end() - (long)n); };
  return {{"a wrong Adler-32", wrong},
      {"a wrong Adler-32 and bytes after it", wrong_and_more},
      {"no Adler-32", less(4)},
      {"one byte of the Adler-32", less(3)},
      {"three bytes of the Adler-32", less(1)},
      {"DEFLATE data with no last block", unended}};
}

/** Whether ffmpeg, which GIMG_PNG_BAD_DATA_SKIP follows, leaves such a frame
 * out: an Adler-32 that is there and wrong. */
bool wrong_check(const char * name) {
  return std::string(name).rfind("a wrong", 0) == 0;
}

TEST(PngBadData, RowsUnderAWrongOrMissingAdler32AreReadAndReported) {
  for (const uint8_t mode :
      {GIMG_PNG_BAD_DATA_STATIC, GIMG_PNG_BAD_DATA_SKIP,
          GIMG_PNG_BAD_DATA_READ}) {
    SCOPED_TRACE((int)mode);
    How how;
    how.data = mode;
    How strict = how;
    strict.strict = 1;
    for (const auto & c : unchecked(kBlue)) {
      SCOPED_TRACE(c.first);
      // A still image: the load does not inflate it, so the decode says it.
      const Bytes f = png({ihdr(), {"IDAT", c.second}, kIend});
      const Loaded still = load(f, how);
      ASSERT_EQ(still.result, GIMG_OK);
      EXPECT_TRUE(still.said.empty());
      const Decoded d = decode(still.doc);
      ASSERT_EQ(d.result, GIMG_OK);
      EXPECT_EQ(d.rows, "BBBB");
      EXPECT_EQ(d.warnings, 1u);
      EXPECT_EQ(decode(still.doc, 0, 1).result, GIMG_ERR_CORRUPT);
      // A strict load's decodes are strict.
      const Loaded strictly = load(f, strict);
      ASSERT_EQ(strictly.result, GIMG_OK);
      EXPECT_EQ(decode(strictly.doc, 0, 1).result, GIMG_ERR_CORRUPT);

      // A frame of an animation: it plays, and the load says it too.
      const Bytes a = apart(good(kGreen), c.second, good(kWhite));
      const bool skipped =
          mode == GIMG_PNG_BAD_DATA_SKIP && wrong_check(c.first);
      const Loaded l = load(a, how);
      ASSERT_EQ(l.result, GIMG_OK);
      EXPECT_TRUE(all_damage(l));
      EXPECT_EQ(items(l), skipped ? "GGGG WWWW RRRR" : "GGGG BBBB WWWW RRRR");
      if (!skipped) {
        EXPECT_EQ(l.said.size(), 1u);
        EXPECT_EQ(decode(l.doc, 1).warnings, 1u);
        EXPECT_EQ(decode(l.doc, 1, 1).result, GIMG_ERR_CORRUPT);
        EXPECT_EQ(decode(l.doc, 0, 1).result, GIMG_OK);
      }
      expect_refused_when_strict(a, how);
      // The IDAT image as the first frame.
      const Loaded first =
          load(shown(c.second, good(kGreen), good(kWhite)), how);
      EXPECT_EQ(items(first), skipped ? "GGGG WWWW" : "BBBB GGGG WWWW");
    }
  }
}

TEST(PngBadData, AStreamShorterThanSixBytesCanHoldEveryRow) {
  // One gray pixel: two bytes of rows, three of DEFLATE data in a fixed block
  // that never ends, and the two of the header.
  const Chunk header = {"IHDR", {0, 0, 0, 1, 0, 0, 0, 1, 8, 0, 0, 0, 0}};
  const Loaded l =
      load(png({header, {"IDAT", {0x78, 0x01, 0x62, 0x60, 0x00}}, kIend}));
  ASSERT_EQ(l.result, GIMG_OK);
  const Decoded d = decode(l.doc);
  EXPECT_EQ(d.result, GIMG_OK);
  EXPECT_EQ(d.warnings, 1u);
}

TEST(PngBadData, DataPastTheImageIsIgnoredAndReported) {
  Bytes tail = good(kBlue);
  tail.insert(tail.end(), {'j', 'u', 'n', 'k'});
  Bytes one = good(kBlue);
  one.push_back(0);
  const std::vector<std::pair<const char *, Bytes>> cases = {
      {"two rows too many", zlib_stored(rows_of(kBlue, 4, 6))},
      {"one byte too many", zlib_stored([] {
         Bytes r = rows_of(kBlue, 4, 4);
         r.push_back(9);
         return r;
       }())},
      {"bytes after the stream", tail},
      {"one byte after the stream", one},
  };
  for (const auto & c : cases) {
    SCOPED_TRACE(c.first);
    const Loaded still = load(png({ihdr(), {"IDAT", c.second}, kIend}));
    ASSERT_EQ(still.result, GIMG_OK);
    Decoded d = decode(still.doc);
    EXPECT_EQ(d.rows, "BBBB");
    EXPECT_EQ(d.warnings, 1u);
    EXPECT_EQ(decode(still.doc, 0, 1).result, GIMG_ERR_CORRUPT);
    // A frame: the animation plays, and the load has nothing to say.
    How strict;
    strict.strict = 1;
    const Loaded a =
        load(apart(good(kGreen), c.second, good(kWhite)), strict);
    ASSERT_EQ(a.result, GIMG_OK);
    ASSERT_EQ(gimg_doc_item_count(a.doc), 4u);
    d = decode(a.doc, 1);
    EXPECT_EQ(d.rows, "BBBB");
    EXPECT_EQ(d.warnings, 1u);
    EXPECT_EQ(decode(a.doc, 1, 1).result, GIMG_ERR_CORRUPT);
  }
}

TEST(PngBadData, AnInterlacedImageIsReadByItsPasses) {
  // 4 x 4 Adam7: passes 1, 4, 5, 6 and 7 (2 and 3 are empty at this size; 2
  // starts at column 4).
  Bytes raw;
  for (const auto & pass : {std::pair<uint32_t, uint32_t>{1, 1}, {1, 1},
           {2, 1}, {2, 2}, {4, 2}}) {
    const Bytes r = rows_of(kBlue, pass.first, pass.second);
    raw.insert(raw.end(), r.begin(), r.end());
  }
  const Bytes whole = zlib_stored(raw);
  How how;
  how.data = GIMG_PNG_BAD_DATA_READ;
  const Loaded l =
      load(png({ihdr(4, 4, 1), {"IDAT", whole}, kIend}), how);
  EXPECT_EQ(items(l), "BBBB");
  // Cut before the last pass, which holds rows 1 and 3.
  Bytes first(raw.begin(), raw.end() - 2 * 13);
  const Loaded cut =
      load(png({ihdr(4, 4, 1), {"IDAT", zlib_stored(first)}, kIend}), how);
  EXPECT_EQ(items(cut), "BkBk");
}

TEST(PngBadData, AFrameLargerThanTheLoadsWindowIsJudgedWhole) {
  // 64 x 200 is 38,600 bytes of rows, more than twice the 16 KiB the load
  // inflates through; the filter byte and the Adler-32 that are wrong lie past
  // the first window.
  const uint32_t w = 64, h = 200;
  const Bytes rows = rows_of(kBlue, w, h);
  Bytes filter = rows;
  filter[150 * (1 + w * 3)] = 5;
  Bytes adler = zlib_stored(rows);
  adler.back() ^= 1;
  auto file = [&](const Bytes & second) {
    return png({ihdr(w, h), actl(2), fctl(0, w, h),
        {"IDAT", zlib_stored(rows_of(kGreen, w, h))}, fctl(1, w, h),
        fdat(2, second), kIend});
  };
  const Loaded fine = load(file(zlib_stored(rows)));
  ASSERT_EQ(fine.result, GIMG_OK);
  EXPECT_TRUE(fine.said.empty());
  EXPECT_EQ(gimg_doc_item_count(fine.doc), 2u);
  const Loaded bad_filter = load(file(zlib_stored(filter)));
  ASSERT_EQ(bad_filter.result, GIMG_OK);
  EXPECT_TRUE(all_damage(bad_filter));
  EXPECT_EQ(gimg_doc_item_count(bad_filter.doc), 1u);
  const Loaded bad_adler = load(file(adler));
  ASSERT_EQ(bad_adler.result, GIMG_OK);
  EXPECT_TRUE(all_damage(bad_adler));
  EXPECT_EQ(gimg_doc_item_count(bad_adler.doc), 2u);
}

TEST(PngBadData, ValuesNoFieldDefinesAreRefused) {
  const Bytes f = apart(good(kGreen), good(kBlue), good(kWhite));
  How how;
  how.data = GIMG_PNG_BAD_DATA_READ + 1;
  EXPECT_EQ(load(f, how).result, GIMG_ERR_INVALID);
  how = How();
  how.errors = GIMG_PNG_APNG_ERRORS_PLAY + 1;
  EXPECT_EQ(load(f, how).result, GIMG_ERR_INVALID);
}

// ---------------------------------------------------------------------------
// GIMG_PNG_APNG_ERRORS_PLAY: ffmpeg's reading of errors in the chunks.
// ---------------------------------------------------------------------------

TEST(PngApngPlay, EachErrorIsReadAsFfmpegReadsIt) {
  const Chunk red = {"IDAT", good(kRed)};
  const Bytes g = good(kGreen), b = good(kBlue), w = good(kWhite);
  // Green, then a second frame that has something wrong with it, then white.
  auto with = [&](const Chunks & second, uint32_t declared = 3) {
    Chunks c = {ihdr(), actl(declared), red, fctl(0), fdat(1, g)};
    c.insert(c.end(), second.begin(), second.end());
    c.push_back(fctl(4));
    c.push_back(fdat(5, w));
    c.push_back(kIend);
    return png(c);
  };
  struct Case {
    const char * what;
    Bytes file;
    const char * played;
  };
  const char * all = "GGGG BBBB WWWW RRRR";
  const char * left_out = "GGGG WWWW RRRR";
  const char * ended = "GGGG RRRR";
  Chunk short_fctl = fctl(2);
  short_fctl.data.pop_back();
  const std::vector<Case> cases = {
      {"sequence numbers that jump", with({fctl(9), fdat(7, b)}), all},
      {"sequence numbers repeated", with({fctl(0), fdat(0, b)}), all},
      {"more frames declared", with({fctl(2), fdat(3, b)}, 7), all},
      {"far more frames declared", with({fctl(2), fdat(3, b)}, 60000), all},
      {"fewer frames declared", with({fctl(2), fdat(3, b)}, 1), all},
      {"a dispose operation of 7",
          with({fctl(2, 4, 4, 0, 0, 7), fdat(3, b)}), all},
      {"a blend operation of 2",
          with({fctl(2, 4, 4, 0, 0, 0, 2), fdat(3, b)}), left_out},
      {"a rectangle of no area", with({fctl(2, 0, 4), fdat(3, b)}), left_out},
      {"an fdAT with no room for its number",
          with({fctl(2), {"fdAT", {0, 0}}}), left_out},
      {"an fdAT with no data", with({fctl(2), fdat(3, Bytes())}), left_out},
      {"a rectangle past the canvas",
          with({fctl(2, 5, 4), fdat(3, b)}), ended},
      {"a short fcTL", with({short_fctl, fdat(3, b)}), ended},
      {"an fcTL with no fdAT", with({fctl(2)}), ended},
  };
  How play;
  play.errors = GIMG_PNG_APNG_ERRORS_PLAY;
  for (const Case & c : cases) {
    SCOPED_TRACE(c.what);
    const Loaded l = load(c.file, play);
    ASSERT_EQ(l.result, GIMG_OK);
    EXPECT_TRUE(all_damage(l));
    EXPECT_EQ(items(l), c.played);
    expect_refused_when_strict(c.file, play);
    // The default: the static image.
    EXPECT_EQ(items(load(c.file)), "RRRR");
  }
}

TEST(PngApngPlay, AnErrorInTheFirstFrameStillReadsTheStaticImage) {
  const Chunk red = {"IDAT", good(kRed)};
  const Bytes g = good(kGreen);
  How play;
  play.errors = GIMG_PNG_APNG_ERRORS_PLAY;
  Chunk short_fctl = fctl(0);
  short_fctl.data.pop_back();
  const std::vector<std::pair<const char *, Bytes>> cases = {
      {"no acTL frames", png({ihdr(), actl(0), red, kIend})},
      {"a first frame short of the canvas",
          png({ihdr(), actl(1), fctl(0, 2, 2), red, kIend})},
      {"a first IDAT frame with a blend operation of 2",
          png({ihdr(), actl(1), fctl(0, 4, 4, 0, 0, 0, 2), red, kIend})},
      {"a short first fcTL",
          png({ihdr(), actl(1), red, short_fctl, fdat(1, g), kIend})},
      {"a first rectangle past the canvas",
          png({ihdr(), actl(1), red, fctl(0, 5, 4), fdat(1, g), kIend})},
      {"a first fcTL with no fdAT",
          png({ihdr(), actl(1), red, fctl(0), kIend})},
      {"an fdAT before any fcTL",
          png({ihdr(), actl(1), red, fdat(0, g), kIend})},
  };
  for (const auto & c : cases) {
    SCOPED_TRACE(c.first);
    const Loaded l = load(c.second, play);
    ASSERT_EQ(l.result, GIMG_OK);
    EXPECT_TRUE(all_damage(l));
    EXPECT_EQ(items(l), "RRRR");
    EXPECT_FALSE(gimg_doc_loop_count(l.doc, nullptr));
  }
}

TEST(PngApngPlay, ItIsHeldToTheFrameCountLimit) {
  Chunks c = {ihdr(), actl(1), {"IDAT", good(kRed)}};
  uint32_t seq = 0;
  for (int i = 0; i < 5; i++) {
    c.push_back(fctl(seq++));
    c.push_back(fdat(seq++, good(kGreen)));
  }
  c.push_back(kIend);
  const Bytes f = png(c);
  for (size_t most : {4u, 5u}) {
    GIMG_Stream * s = nullptr;
    ASSERT_EQ(gimg_stream_create_memory(f.data(), f.size(), &s), GIMG_OK);
    GIMG_Limits limits;
    gimg_limits_default(&limits);
    limits.max_frame_count = most;
    GIMG_Load_Options o = GIMG_LOAD_OPTIONS_INIT;
    o.png_apng_errors = GIMG_PNG_APNG_ERRORS_PLAY;
    o.limits = &limits;
    GIMG_Doc * doc = nullptr;
    EXPECT_EQ(gimg_doc_load(s, &o, nullptr, &doc),
        most == 4u ? GIMG_ERR_LIMIT : GIMG_OK);
    if (doc) {
      EXPECT_EQ(gimg_doc_item_count(doc), 6u);
    }
    gimg_doc_destroy(doc);
    gimg_stream_destroy(s);
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
