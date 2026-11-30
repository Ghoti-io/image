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
 * A separated TIFF page's ink tags (TIFF 6.0 section 16): InkSet (332),
 * InkNames (333), NumberOfInks (334) and DotRange (336), on files built here
 * byte by byte.
 *
 * - InkSet 1, and an absent InkSet, are CMYK: a CMYK8 or CMYK16 raster.
 * - InkSet 2 is not CMYK: a GIMG_CHANNEL_UNKNOWN raster of one channel per
 *   ink, at the file's depth and in its order, any number of inks from 1 to
 *   255, with InkNames in the document's raw metadata.
 * - Both say GCOL_CMYK_POLARITY_REFLECTION: 0 is no ink.
 * - DotRange is read: the samples come back as coverage, 0 for the 0% dot
 *   and full scale for the 100% dot, whichever values the file gave them.
 * - Contradictions are recoveries (a warning naming the tag, and a strict
 *   load refuses): an InkSet the specification does not define, InkSet 1 on
 *   a page without four inks, a NumberOfInks or InkNames that disagrees with
 *   the samples, and a malformed DotRange.
 * - A sample outside its ink's DotRange, which the map clamps to an end, is
 *   a decode recovery: one warning for the page at the DotRange entry, and a
 *   strict decode refuses the page.
 *
 * Before this none of the four tags was read: every separated page was CMYK
 * with its samples as stored, a page of other than four samples was refused,
 * and a page of four samples with an alpha among them was decoded as CMYK.
 */

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

constexpr uint16_t kByte = 1, kAscii = 2, kShort = 3, kLong = 4,
                   kRational = 5;

void put16(Bytes & b, uint32_t v) {
  b.push_back((uint8_t)v);
  b.push_back((uint8_t)(v >> 8));
}

void put32(Bytes & b, uint32_t v) {
  put16(b, v & 0xFFFFu);
  put16(b, v >> 16);
}

/** One directory entry: its values as the little-endian bytes the file
 * holds, and how many there are. */
struct Ent {
  uint16_t tag;
  uint16_t type;
  uint32_t count;
  Bytes raw;
};

Ent shorts(uint16_t tag, std::vector<uint32_t> v) {
  Ent e{tag, kShort, (uint32_t)v.size(), {}};
  for (uint32_t x : v) {
    put16(e.raw, x);
  }
  return e;
}

Ent longs(uint16_t tag, std::vector<uint32_t> v) {
  Ent e{tag, kLong, (uint32_t)v.size(), {}};
  for (uint32_t x : v) {
    put32(e.raw, x);
  }
  return e;
}

Ent bytes_of(uint16_t tag, std::vector<uint32_t> v) {
  Ent e{tag, kByte, (uint32_t)v.size(), {}};
  for (uint32_t x : v) {
    e.raw.push_back((uint8_t)x);
  }
  return e;
}

/** A string of every byte of literal @p s but the terminator C++ adds, so
 * that the NULs written into it are counted by the compiler and not by hand. */
template <size_t N> std::string nuls(const char (&s)[N]) {
  return std::string(s, N - 1u);
}

/** An ASCII entry of exactly these bytes, NULs included as written. */
Ent ascii(uint16_t tag, const std::string & s) {
  return Ent{tag, kAscii, (uint32_t)s.size(), Bytes(s.begin(), s.end())};
}

/** A file, and where each of its entries is (what a warning names). */
struct Built {
  Bytes file;
  std::map<uint16_t, size_t> entry_at;
  size_t ifd_at = 0;
};

/**
 * A classic little-endian TIFF of one directory: the header, the strips, the
 * values too long for an entry, then the directory. StripOffsets is filled in
 * here from @p strips, which are laid out one after another.
 */
Built build(std::vector<Ent> ents, const std::vector<Bytes> & strips) {
  std::vector<uint32_t> offsets, counts;
  uint32_t at = 8;
  Bytes data;
  for (const Bytes & s : strips) {
    offsets.push_back(at);
    counts.push_back((uint32_t)s.size());
    data.insert(data.end(), s.begin(), s.end());
    at += (uint32_t)s.size();
  }
  ents.push_back(longs(273, offsets));
  ents.push_back(longs(279, counts));
  std::sort(ents.begin(), ents.end(),
      [](const Ent & a, const Ent & b) { return a.tag < b.tag; });
  Bytes pool;
  std::vector<uint32_t> where(ents.size(), 0u);
  for (size_t i = 0; i < ents.size(); i++) {
    if (ents[i].raw.size() > 4u) {
      where[i] = (uint32_t)(8u + data.size() + pool.size());
      pool.insert(pool.end(), ents[i].raw.begin(), ents[i].raw.end());
      if (pool.size() & 1u) {
        pool.push_back(0u);
      }
    }
  }
  Built b;
  b.ifd_at = 8u + data.size() + pool.size();
  b.file = {'I', 'I', 42, 0};
  put32(b.file, (uint32_t)b.ifd_at);
  b.file.insert(b.file.end(), data.begin(), data.end());
  b.file.insert(b.file.end(), pool.begin(), pool.end());
  put16(b.file, (uint32_t)ents.size());
  for (size_t i = 0; i < ents.size(); i++) {
    b.entry_at[ents[i].tag] = b.file.size();
    put16(b.file, ents[i].tag);
    put16(b.file, ents[i].type);
    put32(b.file, ents[i].count);
    if (ents[i].raw.size() <= 4u) {
      Bytes v = ents[i].raw;
      v.resize(4u, 0u);
      b.file.insert(b.file.end(), v.begin(), v.end());
    }
    else {
      put32(b.file, where[i]);
    }
  }
  put32(b.file, 0u);
  return b;
}

/** The entries of a W x H separated page of @p inks samples at @p bits,
 * stored in one strip, chunky. */
std::vector<Ent> separated(uint32_t w, uint32_t h, uint32_t inks,
    uint32_t bits, std::vector<Ent> extra = {}) {
  std::vector<Ent> e = {
      longs(256, {w}),
      longs(257, {h}),
      shorts(258, std::vector<uint32_t>(inks, bits)),
      shorts(259, {1}),
      shorts(262, {5}),
      shorts(277, {inks}),
      longs(278, {h}),
      shorts(284, {1}),
  };
  for (const Ent & x : extra) {
    bool replaced = false;
    for (Ent & have : e) {
      if (have.tag == x.tag) {
        have = x;
        replaced = true;
      }
    }
    if (!replaced) {
      e.push_back(x);
    }
  }
  return e;
}

/** @p samples as an 8-bit strip, or as a 16-bit little-endian one. */
Bytes strip_of(const std::vector<uint32_t> & samples, uint32_t bits) {
  Bytes s;
  for (uint32_t v : samples) {
    if (bits == 16u) {
      put16(s, v);
    }
    else {
      s.push_back((uint8_t)v);
    }
  }
  return s;
}

/** A load and the decode of its first page, with what each reported. */
struct Decoded {
  GIMG_Result load = GIMG_ERR_INTERNAL;
  GIMG_Result decode = GIMG_ERR_INTERNAL;
  std::vector<GIMG_Diagnostic> load_diags;
  /** What the decode of page 0 appended to GIMG_Decode_Options.diagnostics. */
  std::vector<GIMG_Diagnostic> decode_diags;
  GIMG_Doc * doc = nullptr;
  GIMG_Raster * raster = nullptr;
  Bytes keep;
  Decoded() = default;
  Decoded(const Decoded &) = delete;
  Decoded & operator=(const Decoded &) = delete;
  ~Decoded() {
    gimg_raster_destroy(raster);
    if (doc) {
      gimg_doc_destroy(doc);
    }
  }
};

void load_and_decode(const Bytes & file, Decoded & d, bool strict = false,
    bool decode_strict = false, bool decode_diagnostics = true) {
  d.keep = file;
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(d.keep.data(), d.keep.size(), &s),
      GIMG_OK);
  GIMG_Load_Options lo = GIMG_LOAD_OPTIONS_INIT;
  lo.strict = strict ? 1u : 0u;
  GIMG_Diagnostics diag = GIMG_DIAGNOSTICS_INIT;
  d.load = gimg_doc_load(s, &lo, &diag, &d.doc);
  for (size_t i = 0; i < diag.count; i++) {
    d.load_diags.push_back(diag.items[i]);
  }
  gimg_diagnostics_destroy(&diag);
  gimg_stream_destroy(s);
  if (d.load != GIMG_OK) {
    return;
  }
  GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
  o.strict = decode_strict ? 1u : 0u;
  GIMG_Diagnostics dd = GIMG_DIAGNOSTICS_INIT;
  o.diagnostics = decode_diagnostics ? &dd : nullptr;
  d.decode = gimg_item_decode(gimg_doc_item(d.doc, 0), &o, &d.raster);
  for (size_t i = 0; i < dd.count; i++) {
    d.decode_diags.push_back(dd.items[i]);
  }
  gimg_diagnostics_destroy(&dd);
}

std::string diag_text(const std::vector<GIMG_Diagnostic> & d) {
  std::string s;
  for (const GIMG_Diagnostic & x : d) {
    s += std::string(s.empty() ? "" : " | ") + "[" +
        std::to_string(x.chunk_or_tag_id) + " @" + std::to_string(x.offset) +
        "] " + (x.recommended_action ? x.recommended_action : "(null)");
  }
  return s.empty() ? "(none)" : s;
}

/** Sample @p k of pixel @p x, row @p y, at the raster's depth. */
uint32_t sample(const GIMG_Raster * r, uint32_t x, uint32_t y, uint32_t k) {
  const GIMG_Pixel_Format * f = gimg_raster_format(r);
  const unsigned char * row = (const unsigned char *)gimg_raster_pixels_const(r) +
      ((size_t)y * gimg_raster_stride_bytes(r));
  const size_t at = ((size_t)x * f->channel_count) + k;
  if (gimg_pixel_format_channel_bits(f, 0) == 16u) {
    uint16_t v;
    std::memcpy(&v, row + (at * 2u), sizeof v);
    return v;
  }
  return row[at];
}

/** Every sample of a W x 1 raster, pixel by pixel. */
std::vector<uint32_t> samples_of(const GIMG_Raster * r) {
  std::vector<uint32_t> out;
  const GIMG_Pixel_Format * f = gimg_raster_format(r);
  for (uint32_t y = 0; y < gimg_raster_height(r); y++) {
    for (uint32_t x = 0; x < gimg_raster_width(r); x++) {
      for (uint32_t k = 0; k < f->channel_count; k++) {
        out.push_back(sample(r, x, y, k));
      }
    }
  }
  return out;
}

GCOL_CMYK_Polarity polarity(const GIMG_Raster * r) {
  const GCOL_Color_Info * ci = gimg_raster_color_info_const(r);
  return ci ? ci->cmyk_polarity : GCOL_CMYK_POLARITY_UNKNOWN;
}

/** The InkNames raw block of a document, or "(absent)". */
std::string ink_names_raw(const GIMG_Doc * doc) {
  const GIMG_Meta_Raw * raw = gimg_doc_meta_raw(doc);
  size_t n = 0;
  if (!raw || gimg_meta_raw_get(raw, "tiff", 333u, nullptr, &n) != GIMG_OK) {
    return "(absent)";
  }
  std::string s(n, '\0');
  EXPECT_EQ(gimg_meta_raw_get(raw, "tiff", 333u, s.data(), &n), GIMG_OK);
  return s;
}

/** The load warning about @p tag, or nullptr; EXPECTs there is at most one. */
const GIMG_Diagnostic * warning_for(const Decoded & d, uint16_t tag) {
  const GIMG_Diagnostic * found = nullptr;
  for (const GIMG_Diagnostic & x : d.load_diags) {
    if (x.chunk_or_tag_id == tag) {
      EXPECT_EQ(found, nullptr) << "two diagnostics about tag " << tag;
      found = &x;
    }
  }
  return found;
}

/** A strict load of @p file is refused, and its one error names @p tag. */
void expect_strict_refusal(const Bytes & file, uint16_t tag) {
  Decoded d;
  load_and_decode(file, d, true);
  EXPECT_EQ(d.load, GIMG_ERR_CORRUPT);
  ASSERT_EQ(d.load_diags.size(), 1u) << diag_text(d.load_diags);
  EXPECT_EQ(d.load_diags[0].severity, GIMG_DIAG_ERROR);
  EXPECT_EQ(d.load_diags[0].chunk_or_tag_id, tag);
}

const std::vector<uint32_t> kFour = {0, 64, 128, 255, 10, 20, 30, 40};

} // namespace

// ---------------------------------------------------------------------------
// InkSet
// ---------------------------------------------------------------------------

TEST(TiffInks, AnAbsentInkSetIsCmyk) {
  // The control for every case below: the same page with none of the four
  // tags, which reads as it did before they were.
  Decoded d;
  load_and_decode(build(separated(2, 1, 4, 8), {strip_of(kFour, 8)}).file, d);
  ASSERT_EQ(d.load, GIMG_OK) << diag_text(d.load_diags);
  ASSERT_EQ(d.decode, GIMG_OK);
  EXPECT_TRUE(d.load_diags.empty()) << diag_text(d.load_diags);
  const GIMG_Pixel_Format * f = gimg_raster_format(d.raster);
  EXPECT_EQ(f->channel_model, GIMG_CHANNEL_CMYK);
  EXPECT_EQ(f->channel_count, 4u);
  EXPECT_EQ(polarity(d.raster), GCOL_CMYK_POLARITY_REFLECTION);
  EXPECT_EQ(samples_of(d.raster), kFour);
  EXPECT_EQ(ink_names_raw(d.doc), "(absent)");
}

TEST(TiffInks, InkSetOneIsCmyk) {
  Decoded d;
  load_and_decode(build(separated(2, 1, 4, 8,
                            {shorts(332, {1}), shorts(334, {4})}),
                      {strip_of(kFour, 8)})
                      .file,
      d);
  ASSERT_EQ(d.load, GIMG_OK) << diag_text(d.load_diags);
  ASSERT_EQ(d.decode, GIMG_OK);
  EXPECT_TRUE(d.load_diags.empty()) << diag_text(d.load_diags);
  EXPECT_EQ(gimg_raster_format(d.raster)->channel_model, GIMG_CHANNEL_CMYK);
  EXPECT_EQ(samples_of(d.raster), kFour);
}

TEST(TiffInks, InkSetTwoIsNotCmyk) {
  // Four inks, and the four that happen to be named like CMYK's are not
  // taken for them: InkSet 2 says they are not.
  const std::string names = nuls("Cyan\0Orange\0Green\0Black\0");
  const Built b = build(separated(2, 1, 4, 8,
                            {shorts(332, {2}), ascii(333, names),
                                shorts(334, {4})}),
      {strip_of(kFour, 8)});
  Decoded d;
  load_and_decode(b.file, d);
  ASSERT_EQ(d.load, GIMG_OK) << diag_text(d.load_diags);
  ASSERT_EQ(d.decode, GIMG_OK);
  EXPECT_TRUE(d.load_diags.empty()) << diag_text(d.load_diags);
  const GIMG_Pixel_Format * f = gimg_raster_format(d.raster);
  EXPECT_EQ(f->channel_model, GIMG_CHANNEL_UNKNOWN);
  EXPECT_EQ(f->channel_count, 4u);
  EXPECT_EQ(f->channel_type, GIMG_CHANNEL_UNORM);
  EXPECT_EQ(gimg_pixel_format_channel_bits(f, 0), 8u);
  EXPECT_EQ(polarity(d.raster), GCOL_CMYK_POLARITY_REFLECTION);
  EXPECT_EQ(samples_of(d.raster), kFour);
  EXPECT_EQ(ink_names_raw(d.doc), names);
  // A strict load has nothing to refuse.
  Decoded s;
  load_and_decode(b.file, s, true);
  EXPECT_EQ(s.load, GIMG_OK) << diag_text(s.load_diags);
}

TEST(TiffInks, SixInksAtSixteenBits) {
  // Hexachrome-shaped: more inks than CMYK has channels, which used to be
  // refused as "other than four inks".
  std::vector<uint32_t> px;
  for (uint32_t i = 0; i < 18; i++) {
    px.push_back((i * 3851u) & 0xFFFFu);
  }
  const std::string names =
      nuls("C\0M\0Y\0K\0Orange\0Green\0");
  Decoded d;
  load_and_decode(build(separated(3, 1, 6, 16,
                            {shorts(332, {2}), ascii(333, names)}),
                      {strip_of(px, 16)})
                      .file,
      d);
  ASSERT_EQ(d.load, GIMG_OK) << diag_text(d.load_diags);
  ASSERT_EQ(d.decode, GIMG_OK);
  EXPECT_TRUE(d.load_diags.empty()) << diag_text(d.load_diags);
  const GIMG_Pixel_Format * f = gimg_raster_format(d.raster);
  EXPECT_EQ(f->channel_model, GIMG_CHANNEL_UNKNOWN);
  EXPECT_EQ(f->channel_count, 6u);
  EXPECT_EQ(gimg_pixel_format_channel_bits(f, 0), 16u);
  EXPECT_EQ(samples_of(d.raster), px);
  EXPECT_EQ(ink_names_raw(d.doc), names);
}

TEST(TiffInks, OneInkIsAnInkNotAGray) {
  Decoded d;
  load_and_decode(build(separated(4, 1, 1, 8, {shorts(332, {2})}),
                      {strip_of({0, 1, 200, 255}, 8)})
                      .file,
      d);
  ASSERT_EQ(d.load, GIMG_OK) << diag_text(d.load_diags);
  ASSERT_EQ(d.decode, GIMG_OK);
  const GIMG_Pixel_Format * f = gimg_raster_format(d.raster);
  EXPECT_EQ(f->channel_model, GIMG_CHANNEL_UNKNOWN);
  EXPECT_EQ(f->channel_count, 1u);
  EXPECT_EQ(samples_of(d.raster), (std::vector<uint32_t>{0, 1, 200, 255}));
}

TEST(TiffInks, PlanarInksMatchTheirChunkyTwin) {
  // Three inks, one plane each: the same raster as the interleaved page.
  const std::vector<uint32_t> chunky = {1, 2, 3, 4, 5, 6};
  Decoded a;
  load_and_decode(build(separated(2, 1, 3, 8, {shorts(332, {2})}),
                      {strip_of(chunky, 8)})
                      .file,
      a);
  Decoded b;
  load_and_decode(build(separated(2, 1, 3, 8,
                            {shorts(332, {2}), shorts(284, {2})}),
                      {strip_of({1, 4}, 8), strip_of({2, 5}, 8),
                          strip_of({3, 6}, 8)})
                      .file,
      b);
  ASSERT_EQ(a.decode, GIMG_OK) << diag_text(a.load_diags);
  ASSERT_EQ(b.decode, GIMG_OK) << diag_text(b.load_diags);
  EXPECT_EQ(samples_of(a.raster), chunky);
  EXPECT_EQ(samples_of(b.raster), chunky);
  EXPECT_EQ(gimg_raster_format(b.raster)->channel_model, GIMG_CHANNEL_UNKNOWN);
}

TEST(TiffInks, AnInkSetTheSpecificationDoesNotDefineIsReadAsNotCmyk) {
  const Built b = build(separated(2, 1, 4, 8, {shorts(332, {3})}),
      {strip_of(kFour, 8)});
  Decoded d;
  load_and_decode(b.file, d);
  ASSERT_EQ(d.load, GIMG_OK) << diag_text(d.load_diags);
  ASSERT_EQ(d.decode, GIMG_OK);
  const GIMG_Diagnostic * w = warning_for(d, 332);
  ASSERT_NE(w, nullptr) << diag_text(d.load_diags);
  EXPECT_EQ(w->severity, GIMG_DIAG_WARNING);
  EXPECT_EQ(w->offset, b.entry_at.at(332));
  EXPECT_EQ(w->item_index, 0u);
  EXPECT_NE(std::string(w->recommended_action).find("does not define"),
      std::string::npos);
  EXPECT_EQ(d.load_diags.size(), 1u) << diag_text(d.load_diags);
  EXPECT_EQ(gimg_raster_format(d.raster)->channel_model, GIMG_CHANNEL_UNKNOWN);
  EXPECT_EQ(samples_of(d.raster), kFour);
  expect_strict_refusal(b.file, 332);
}

TEST(TiffInks, CmykWithoutFourInksIsReadAsNotCmyk) {
  // No InkSet means InkSet 1, which is four inks; this page has three. The
  // warning is at the directory, there being no entry to name.
  const Built b =
      build(separated(2, 1, 3, 8), {strip_of({1, 2, 3, 4, 5, 6}, 8)});
  Decoded d;
  load_and_decode(b.file, d);
  ASSERT_EQ(d.load, GIMG_OK) << diag_text(d.load_diags);
  ASSERT_EQ(d.decode, GIMG_OK);
  const GIMG_Diagnostic * w = warning_for(d, 332);
  ASSERT_NE(w, nullptr) << diag_text(d.load_diags);
  EXPECT_EQ(w->offset, b.ifd_at);
  EXPECT_EQ(d.load_diags.size(), 1u) << diag_text(d.load_diags);
  const GIMG_Pixel_Format * f = gimg_raster_format(d.raster);
  EXPECT_EQ(f->channel_model, GIMG_CHANNEL_UNKNOWN);
  EXPECT_EQ(f->channel_count, 3u);
  EXPECT_EQ(samples_of(d.raster), (std::vector<uint32_t>{1, 2, 3, 4, 5, 6}));
  expect_strict_refusal(b.file, 332);

  // And with InkSet 1 said outright, the warning names its entry.
  const Built c = build(separated(2, 1, 3, 8, {shorts(332, {1})}),
      {strip_of({1, 2, 3, 4, 5, 6}, 8)});
  Decoded e;
  load_and_decode(c.file, e);
  ASSERT_EQ(e.load, GIMG_OK);
  const GIMG_Diagnostic * we = warning_for(e, 332);
  ASSERT_NE(we, nullptr) << diag_text(e.load_diags);
  EXPECT_EQ(we->offset, c.entry_at.at(332));
}

TEST(TiffInks, NumberOfInksThatDisagreesIsIgnored) {
  const Built b = build(separated(2, 1, 4, 8,
                            {shorts(332, {2}), shorts(334, {3})}),
      {strip_of(kFour, 8)});
  Decoded d;
  load_and_decode(b.file, d);
  ASSERT_EQ(d.load, GIMG_OK) << diag_text(d.load_diags);
  ASSERT_EQ(d.decode, GIMG_OK);
  const GIMG_Diagnostic * w = warning_for(d, 334);
  ASSERT_NE(w, nullptr) << diag_text(d.load_diags);
  EXPECT_EQ(w->offset, b.entry_at.at(334));
  EXPECT_EQ(d.load_diags.size(), 1u) << diag_text(d.load_diags);
  EXPECT_EQ(gimg_raster_format(d.raster)->channel_count, 4u);
  EXPECT_EQ(samples_of(d.raster), kFour);
  expect_strict_refusal(b.file, 334);
}

TEST(TiffInks, InkNamesThatDoNotNameEveryInkAreDropped) {
  const Built b = build(separated(2, 1, 4, 8,
                            {shorts(332, {2}),
                                ascii(333, nuls("A\0B\0C\0"))}),
      {strip_of(kFour, 8)});
  Decoded d;
  load_and_decode(b.file, d);
  ASSERT_EQ(d.load, GIMG_OK) << diag_text(d.load_diags);
  ASSERT_EQ(d.decode, GIMG_OK);
  const GIMG_Diagnostic * w = warning_for(d, 333);
  ASSERT_NE(w, nullptr) << diag_text(d.load_diags);
  EXPECT_EQ(w->offset, b.entry_at.at(333));
  EXPECT_EQ(d.load_diags.size(), 1u) << diag_text(d.load_diags);
  EXPECT_EQ(ink_names_raw(d.doc), "(absent)");
  EXPECT_EQ(gimg_raster_format(d.raster)->channel_model, GIMG_CHANNEL_UNKNOWN);
  expect_strict_refusal(b.file, 333);

  // Five names for four inks is the same disagreement.
  Decoded e;
  load_and_decode(build(separated(2, 1, 4, 8,
                            {shorts(332, {2}),
                                ascii(333, nuls("A\0B\0C\0D\0E\0"))}),
                      {strip_of(kFour, 8)})
                      .file,
      e);
  ASSERT_EQ(e.load, GIMG_OK);
  EXPECT_NE(warning_for(e, 333), nullptr) << diag_text(e.load_diags);
  EXPECT_EQ(ink_names_raw(e.doc), "(absent)");
}

TEST(TiffInks, InkNamesMissingTheirLastNulStillNameEveryInk) {
  // A writer that leaves the final terminator off has still named four inks;
  // the copy gains the terminator, as every ASCII tag here does.
  Decoded d;
  load_and_decode(build(separated(2, 1, 4, 8,
                            {shorts(332, {2}),
                                ascii(333, nuls("A\0B\0C\0D"))}),
                      {strip_of(kFour, 8)})
                      .file,
      d);
  ASSERT_EQ(d.load, GIMG_OK) << diag_text(d.load_diags);
  EXPECT_TRUE(d.load_diags.empty()) << diag_text(d.load_diags);
  EXPECT_EQ(ink_names_raw(d.doc), nuls("A\0B\0C\0D\0"));
}

TEST(TiffInks, CmykInkNamesAreKept) {
  // InkSet 1 needs no names, and section 16 says they should not be there;
  // a file that has them has said nothing wrong, and they are kept.
  const std::string names = nuls("Cyan\0Magenta\0Yellow\0Black\0");
  Decoded d;
  load_and_decode(build(separated(2, 1, 4, 8,
                            {shorts(332, {1}), ascii(333, names)}),
                      {strip_of(kFour, 8)})
                      .file,
      d);
  ASSERT_EQ(d.load, GIMG_OK) << diag_text(d.load_diags);
  EXPECT_TRUE(d.load_diags.empty()) << diag_text(d.load_diags);
  EXPECT_EQ(ink_names_raw(d.doc), names);
  ASSERT_EQ(d.decode, GIMG_OK);
  EXPECT_EQ(gimg_raster_format(d.raster)->channel_model, GIMG_CHANNEL_CMYK);

  // No writer reads tag 333, so a save that drops it says so rather than
  // losing it in silence.
  GIMG_Save_Options opts;
  gimg_save_options_default(&opts);
  GIMG_Save_Report report;
  gimg_save_report_default(&report);
  GIMG_Diagnostics sd = GIMG_DIAGNOSTICS_INIT;
  report.diagnostics = &sd;
  GIMG_Stream * out = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  EXPECT_EQ(gimg_doc_save(d.doc, out, "tiff", &opts, &report), GIMG_OK);
  bool reported = false;
  for (size_t i = 0; i < sd.count; i++) {
    reported = reported || (sd.items[i].recommended_action &&
                               std::string(sd.items[i].recommended_action)
                                       .find("Format-specific metadata") !=
                                   std::string::npos);
  }
  EXPECT_TRUE(reported);
  gimg_diagnostics_destroy(&sd);
  gimg_stream_destroy(out);
}

TEST(TiffInks, InksBesideAnAlphaAreRefusedByName) {
  // Four samples, one of them an alpha: three inks and an alpha, which no
  // raster here carries. This used to be decoded as CMYK, the alpha read as
  // black ink.
  Decoded d;
  load_and_decode(build(separated(2, 1, 4, 8, {shorts(338, {2})}),
                      {strip_of(kFour, 8)})
                      .file,
      d);
  EXPECT_EQ(d.load, GIMG_ERR_UNSUPPORTED);
  bool named = false;
  for (const GIMG_Diagnostic & x : d.load_diags) {
    named = named || std::string(x.recommended_action ? x.recommended_action : "")
                             .find("extra samples beside its inks") !=
            std::string::npos;
  }
  EXPECT_TRUE(named) << diag_text(d.load_diags);
}

TEST(TiffInks, MoreInksThanARasterHasChannelsAreRefused) {
  Decoded d;
  load_and_decode(build(separated(1, 1, 256, 8, {shorts(332, {2})}),
                      {Bytes(256, 7)})
                      .file,
      d);
  EXPECT_EQ(d.load, GIMG_ERR_UNSUPPORTED);
  bool named = false;
  for (const GIMG_Diagnostic & x : d.load_diags) {
    named = named || std::string(x.recommended_action ? x.recommended_action : "")
                             .find("more inks than a raster has channels") !=
            std::string::npos;
  }
  EXPECT_TRUE(named) << diag_text(d.load_diags);

  // 255 is the most there is, and is read.
  Decoded e;
  load_and_decode(build(separated(1, 1, 255, 8, {shorts(332, {2})}),
                      {Bytes(255, 7)})
                      .file,
      e);
  ASSERT_EQ(e.load, GIMG_OK) << diag_text(e.load_diags);
  ASSERT_EQ(e.decode, GIMG_OK);
  EXPECT_EQ(gimg_raster_format(e.raster)->channel_count, 255u);
  EXPECT_EQ(sample(e.raster, 0, 0, 254), 7u);
}

TEST(TiffInks, JpegOfOtherThanFourInksIsRefusedByName) {
  // The JPEG decoder would read a three-component frame as YCbCr and turn it
  // into RGB; inks are not colour channels. Refused at load, before any
  // strip is read, so the strip need not be a JPEG.
  Decoded d;
  load_and_decode(build(separated(2, 1, 3, 8,
                            {shorts(332, {2}), shorts(259, {7})}),
                      {Bytes(6, 0)})
                      .file,
      d);
  EXPECT_EQ(d.load, GIMG_ERR_UNSUPPORTED);
  bool named = false;
  for (const GIMG_Diagnostic & x : d.load_diags) {
    named = named || std::string(x.recommended_action ? x.recommended_action : "")
                             .find("JPEG-compressed separated image of other "
                                   "than four inks") != std::string::npos;
  }
  EXPECT_TRUE(named) << diag_text(d.load_diags);
}

TEST(TiffInks, TheTagsMeanNothingOffASeparatedPage) {
  // Section 16's tags describe inks. On an RGB page they are ignored, and
  // say nothing about the raster and nothing in the diagnostics.
  std::vector<Ent> e = {
      longs(256, {1}), longs(257, {1}), shorts(258, {8, 8, 8}),
      shorts(259, {1}), shorts(262, {2}), shorts(277, {3}), longs(278, {1}),
      shorts(284, {1}), shorts(332, {7}), shorts(334, {9}),
      ascii(333, nuls("X\0")), shorts(336, {16, 240}),
  };
  Decoded d;
  load_and_decode(build(e, {strip_of({100, 150, 200}, 8)}).file, d);
  ASSERT_EQ(d.load, GIMG_OK) << diag_text(d.load_diags);
  ASSERT_EQ(d.decode, GIMG_OK);
  EXPECT_TRUE(d.load_diags.empty()) << diag_text(d.load_diags);
  EXPECT_EQ(sample(d.raster, 0, 0, 0), 100u);
  EXPECT_EQ(sample(d.raster, 0, 0, 2), 200u);
  EXPECT_EQ(ink_names_raw(d.doc), "(absent)");
}

// ---------------------------------------------------------------------------
// DotRange
// ---------------------------------------------------------------------------

namespace {

/** One 8-bit CMYK page holding every value of @p values in each of its four
 * channels (pixel i is values[i] four times), with @p extra entries. */
Decoded * cmyk_ramp(const std::vector<uint32_t> & values,
    std::vector<Ent> extra, Built * out_built = nullptr) {
  std::vector<uint32_t> px;
  for (uint32_t v : values) {
    for (int k = 0; k < 4; k++) {
      px.push_back(v);
    }
  }
  const Built b = build(
      separated((uint32_t)values.size(), 1, 4, 8, std::move(extra)),
      {strip_of(px, 8)});
  if (out_built) {
    *out_built = b;
  }
  Decoded * d = new Decoded;
  load_and_decode(b.file, *d);
  return d;
}

} // namespace

TEST(TiffInks, DotRangeReadsSamplesAsCoverage) {
  // 16 is the 0% dot and 240 the 100% dot. Each expectation is the straight
  // line through those two ends at 255 codes, rounded to nearest:
  // 17 -> 255/224 = 1.14 -> 1; 128 -> 112*255/224 = 127.5, which rounds up
  // to 128; 239 -> 223*255/224 = 253.86 -> 254. Below 16 and above 240 are
  // the footroom and headroom, read as no ink and full ink.
  const std::vector<uint32_t> in = {0, 15, 16, 17, 128, 239, 240, 241, 255};
  const std::vector<uint32_t> want = {0, 0, 0, 1, 128, 254, 255, 255, 255};
  std::unique_ptr<Decoded> d(cmyk_ramp(in, {shorts(336, {16, 240})}));
  ASSERT_EQ(d->load, GIMG_OK) << diag_text(d->load_diags);
  ASSERT_EQ(d->decode, GIMG_OK);
  EXPECT_TRUE(d->load_diags.empty()) << diag_text(d->load_diags);
  // 0, 15, 241 and 255 are clamped, which the decode reports once.
  EXPECT_EQ(d->decode_diags.size(), 1u) << diag_text(d->decode_diags);
  EXPECT_EQ(polarity(d->raster), GCOL_CMYK_POLARITY_REFLECTION);
  for (size_t i = 0; i < in.size(); i++) {
    for (uint32_t k = 0; k < 4; k++) {
      EXPECT_EQ(sample(d->raster, (uint32_t)i, 0, k), want[i])
          << "sample " << in[i] << " ink " << k;
    }
  }
}

TEST(TiffInks, DotRangeOfBytesIsTheSame) {
  // Section 16 allows BYTE as well as SHORT.
  std::unique_ptr<Decoded> d(
      cmyk_ramp({16, 128, 240}, {bytes_of(336, {16, 240})}));
  ASSERT_EQ(d->decode, GIMG_OK) << diag_text(d->load_diags);
  EXPECT_EQ(sample(d->raster, 0, 0, 0), 0u);
  EXPECT_EQ(sample(d->raster, 1, 0, 1), 128u);
  EXPECT_EQ(sample(d->raster, 2, 0, 3), 255u);
}

TEST(TiffInks, AReversedFullDotRangeIsTheComplementExactly) {
  // DotRange 255, 0: more ink at smaller values. Every one of the 256 codes
  // comes back as 255 - v, which nothing is lost to.
  std::vector<uint32_t> all;
  for (uint32_t v = 0; v < 256u; v++) {
    all.push_back(v);
  }
  std::unique_ptr<Decoded> d(cmyk_ramp(all, {shorts(336, {255, 0})}));
  ASSERT_EQ(d->decode, GIMG_OK) << diag_text(d->load_diags);
  EXPECT_TRUE(d->load_diags.empty()) << diag_text(d->load_diags);
  EXPECT_TRUE(d->decode_diags.empty()) << diag_text(d->decode_diags);
  for (uint32_t v = 0; v < 256u; v++) {
    for (uint32_t k = 0; k < 4; k++) {
      ASSERT_EQ(sample(d->raster, v, 0, k), 255u - v) << v << " " << k;
    }
  }
}

TEST(TiffInks, ANarrowDotRangeKeepsEveryValueInsideItApart) {
  // 224 codes spread over 256: no two samples inside the range land on the
  // same code, so nothing the file distinguishes is merged.
  std::vector<uint32_t> inside;
  for (uint32_t v = 16; v <= 240u; v++) {
    inside.push_back(v);
  }
  std::unique_ptr<Decoded> d(cmyk_ramp(inside, {shorts(336, {16, 240})}));
  ASSERT_EQ(d->decode, GIMG_OK) << diag_text(d->load_diags);
  // Both ends are inside the range, so nothing was clamped and nothing is
  // reported.
  EXPECT_TRUE(d->decode_diags.empty()) << diag_text(d->decode_diags);
  for (size_t i = 1; i < inside.size(); i++) {
    ASSERT_LT(sample(d->raster, (uint32_t)(i - 1), 0, 0),
        sample(d->raster, (uint32_t)i, 0, 0))
        << inside[i - 1] << " and " << inside[i];
  }
  EXPECT_EQ(sample(d->raster, 0, 0, 0), 0u);
  EXPECT_EQ(sample(d->raster, (uint32_t)inside.size() - 1u, 0, 0), 255u);
}

TEST(TiffInks, ADotRangePairPerInkReadsEachInkByItsOwn) {
  // Cyan the default, magenta reversed, yellow 0..127, black 100..200.
  std::unique_ptr<Decoded> d(cmyk_ramp({0, 50, 100, 127, 150, 200, 255},
      {shorts(336, {0, 255, 255, 0, 0, 127, 100, 200})}));
  ASSERT_EQ(d->load, GIMG_OK) << diag_text(d->load_diags);
  ASSERT_EQ(d->decode, GIMG_OK);
  EXPECT_TRUE(d->load_diags.empty()) << diag_text(d->load_diags);
  const std::vector<uint32_t> in = {0, 50, 100, 127, 150, 200, 255};
  for (size_t i = 0; i < in.size(); i++) {
    const uint32_t v = in[i];
    const uint32_t y = v >= 127u ? 255u : (v * 255u + 63u) / 127u;
    const uint32_t k = v <= 100u ? 0u
        : v >= 200u            ? 255u
                               : ((v - 100u) * 255u + 50u) / 100u;
    EXPECT_EQ(sample(d->raster, (uint32_t)i, 0, 0), v) << v;
    EXPECT_EQ(sample(d->raster, (uint32_t)i, 0, 1), 255u - v) << v;
    EXPECT_EQ(sample(d->raster, (uint32_t)i, 0, 2), y) << v;
    EXPECT_EQ(sample(d->raster, (uint32_t)i, 0, 3), k) << v;
  }
  // Spot checks of the formula above, worked by hand: 50 on 0..127 is
  // 100.39 -> 100; 150 on 100..200 is 127.5 -> 128.
  EXPECT_EQ(sample(d->raster, 1, 0, 2), 100u);
  EXPECT_EQ(sample(d->raster, 4, 0, 3), 128u);
}

TEST(TiffInks, DotRangeAtSixteenBits) {
  // 4096 .. 61440: 32768 is the middle (28672 of 57344), which is 32767.5 of
  // 65535 and rounds up.
  const std::vector<uint32_t> in = {0, 4096, 32768, 61440, 65535};
  std::vector<uint32_t> px;
  for (uint32_t v : in) {
    for (int k = 0; k < 4; k++) {
      px.push_back(v);
    }
  }
  Decoded d;
  load_and_decode(build(separated(5, 1, 4, 16, {shorts(336, {4096, 61440})}),
                      {strip_of(px, 16)})
                      .file,
      d);
  ASSERT_EQ(d.load, GIMG_OK) << diag_text(d.load_diags);
  ASSERT_EQ(d.decode, GIMG_OK);
  EXPECT_EQ(gimg_raster_format(d.raster)->channel_model, GIMG_CHANNEL_CMYK);
  const std::vector<uint32_t> want = {0, 0, 32768, 65535, 65535};
  for (size_t i = 0; i < in.size(); i++) {
    EXPECT_EQ(sample(d.raster, (uint32_t)i, 0, 2), want[i]) << in[i];
  }
}

TEST(TiffInks, DotRangeOnInksThatAreNotCmyk) {
  // Two inks, each with its own range, planar: the map runs over the
  // finished raster, so it meets each ink however the blocks carried it.
  Decoded d;
  load_and_decode(build(separated(2, 1, 2, 8,
                            {shorts(332, {2}), shorts(284, {2}),
                                shorts(336, {255, 0, 0, 100})}),
                      {strip_of({0, 200}, 8), strip_of({50, 100}, 8)})
                      .file,
      d);
  ASSERT_EQ(d.load, GIMG_OK) << diag_text(d.load_diags);
  ASSERT_EQ(d.decode, GIMG_OK);
  EXPECT_EQ(gimg_raster_format(d.raster)->channel_model, GIMG_CHANNEL_UNKNOWN);
  EXPECT_EQ(samples_of(d.raster),
      (std::vector<uint32_t>{255, 128, 55, 255}));
}

TEST(TiffInks, TheDefaultDotRangeStatedChangesNothing) {
  std::unique_ptr<Decoded> d(
      cmyk_ramp({0, 1, 128, 254, 255}, {shorts(336, {0, 255})}));
  ASSERT_EQ(d->decode, GIMG_OK) << diag_text(d->load_diags);
  EXPECT_TRUE(d->load_diags.empty()) << diag_text(d->load_diags);
  EXPECT_EQ(sample(d->raster, 2, 0, 0), 128u);
  EXPECT_EQ(sample(d->raster, 4, 0, 3), 255u);
}

// ---------------------------------------------------------------------------
// DotRange: a sample outside the range is a recovery
// ---------------------------------------------------------------------------
//
// A sample past the 0% end is read as no ink and one past the 100% end as full
// ink, which no later reader can undo. That is a recovery like the others a
// page decode makes: one GIMG_DIAG_WARNING for the page (codec "tiff", the
// page's item, no part, the DotRange entry's offset, tag 336), and under
// GIMG_Decode_Options.strict the page is refused with one GIMG_DIAG_ERROR at
// the same place. Before this the clamp was silent. The refusal is
// GIMG_ERR_UNSUPPORTED (GIMG_DIAG_CAUSE_UNREPRESENTABLE), not GIMG_ERR_CORRUPT
// as it was until 2026-11-30: section 16 calls such samples "application-
// dependent", so the file is valid and the raster has no headroom for them.

namespace {

/** The decode reported exactly one recovery, the DotRange clamp, at @p b's
 * DotRange entry, with @p severity. */
void expect_one_clamp(const Decoded & d, const Built & b,
    GIMG_Diag_Severity severity) {
  ASSERT_EQ(d.decode_diags.size(), 1u) << diag_text(d.decode_diags);
  const GIMG_Diagnostic & w = d.decode_diags[0];
  EXPECT_EQ(w.severity, severity);
  EXPECT_STREQ(w.codec_name, "tiff");
  EXPECT_EQ(w.item_index, 0u);
  EXPECT_EQ(w.part_index, GIMG_DIAG_NO_INDEX);
  EXPECT_EQ(w.offset, b.entry_at.at(336));
  EXPECT_EQ(w.chunk_or_tag_id, 336u);
  ASSERT_NE(w.recommended_action, nullptr);
  EXPECT_EQ(w.cause, GIMG_DIAG_CAUSE_UNREPRESENTABLE);
  EXPECT_NE(std::string(w.recommended_action).find("outside its DotRange"),
      std::string::npos)
      << w.recommended_action;
}

/** @p b decodes leniently with exactly the clamp reported and @p want as its
 * first ink, with the same pixels when no diagnostics are asked for, and a
 * strict decode refuses it, with diagnostics and without: as a valid file
 * the raster cannot hold (section 16 leaves samples past the dots
 * "application-dependent"), GIMG_ERR_UNSUPPORTED, not as damage. */
void expect_clamp_recovery(const Built & b, const std::vector<uint32_t> & want) {
  Decoded lenient;
  load_and_decode(b.file, lenient);
  ASSERT_EQ(lenient.load, GIMG_OK) << diag_text(lenient.load_diags);
  EXPECT_TRUE(lenient.load_diags.empty()) << diag_text(lenient.load_diags);
  ASSERT_EQ(lenient.decode, GIMG_OK) << diag_text(lenient.decode_diags);
  expect_one_clamp(lenient, b, GIMG_DIAG_WARNING);
  for (size_t i = 0; i < want.size(); i++) {
    EXPECT_EQ(sample(lenient.raster, (uint32_t)i, 0, 0), want[i]) << "pixel " << i;
  }

  Decoded quiet;
  load_and_decode(b.file, quiet, false, false, false);
  ASSERT_EQ(quiet.decode, GIMG_OK);
  EXPECT_EQ(samples_of(quiet.raster), samples_of(lenient.raster))
      << "the pixels depend on whether diagnostics were asked for";

  Decoded strict;
  load_and_decode(b.file, strict, false, true);
  ASSERT_EQ(strict.load, GIMG_OK);
  EXPECT_EQ(strict.decode, GIMG_ERR_UNSUPPORTED);
  EXPECT_EQ(strict.raster, nullptr);
  expect_one_clamp(strict, b, GIMG_DIAG_ERROR);

  Decoded strict_quiet;
  load_and_decode(b.file, strict_quiet, false, true, false);
  EXPECT_EQ(strict_quiet.decode, GIMG_ERR_UNSUPPORTED);
  EXPECT_EQ(strict_quiet.raster, nullptr);
}

/** One 8-bit four-ink page of the samples @p values (each in every ink). */
Built cmyk_ramp_file(const std::vector<uint32_t> & values, std::vector<Ent> extra) {
  std::vector<uint32_t> px;
  for (uint32_t v : values) {
    for (int k = 0; k < 4; k++) {
      px.push_back(v);
    }
  }
  return build(separated((uint32_t)values.size(), 1, 4, 8, std::move(extra)),
      {strip_of(px, 8)});
}

} // namespace

TEST(TiffInks, ASampleBelowTheZeroDotIsAReportedRecovery) {
  // 15 is one code of footroom under a 0% dot of 16.
  expect_clamp_recovery(cmyk_ramp_file({15, 16, 128, 240}, {shorts(336, {16, 240})}),
      {0, 0, 128, 255});
}

TEST(TiffInks, ASampleBeyondTheFullDotIsAReportedRecovery) {
  // 241 is one code of headroom over a 100% dot of 240.
  expect_clamp_recovery(cmyk_ramp_file({16, 128, 240, 241}, {shorts(336, {16, 240})}),
      {0, 128, 255, 255});
}

TEST(TiffInks, ASampleOutsideAReversedRangeIsAReportedRecovery) {
  // 0% dot 200, 100% dot 50: 201 is past the 0% end, 49 past the 100% end.
  // 125 is the middle: 75 * 255 / 150 = 127.5, which rounds up.
  expect_clamp_recovery(cmyk_ramp_file({201, 200, 125, 50}, {shorts(336, {200, 50})}),
      {0, 0, 128, 255});
  expect_clamp_recovery(cmyk_ramp_file({200, 125, 50, 49}, {shorts(336, {200, 50})}),
      {0, 128, 255, 255});
}

TEST(TiffInks, OneInkOutsideItsOwnPairIsEnoughAndIsReportedOnce) {
  // Pairs per ink; only black has a sample outside its range (99 under 100),
  // and two pixels have one: still one report for the page.
  std::vector<uint32_t> px = {0, 0, 0, 100, 10, 10, 10, 99, 20, 20, 20, 99};
  const Built b = build(separated(3, 1, 4, 8, {shorts(336, {0, 255, 0, 255, 0, 255, 100, 200})}),
      {strip_of(px, 8)});
  Decoded d;
  load_and_decode(b.file, d);
  ASSERT_EQ(d.decode, GIMG_OK) << diag_text(d.load_diags);
  expect_one_clamp(d, b, GIMG_DIAG_WARNING);
  EXPECT_EQ(sample(d.raster, 1, 0, 3), 0u);
  EXPECT_EQ(sample(d.raster, 1, 0, 0), 10u);
  Decoded strict;
  load_and_decode(b.file, strict, false, true);
  EXPECT_EQ(strict.decode, GIMG_ERR_UNSUPPORTED);
  expect_one_clamp(strict, b, GIMG_DIAG_ERROR);
}

TEST(TiffInks, ASixteenBitSampleOutsideTheRangeIsAReportedRecovery) {
  const std::vector<uint32_t> in = {4095, 4096, 61440, 61441};
  std::vector<uint32_t> px;
  for (uint32_t v : in) {
    for (int k = 0; k < 4; k++) {
      px.push_back(v);
    }
  }
  const Built b = build(separated(4, 1, 4, 16, {shorts(336, {4096, 61440})}),
      {strip_of(px, 16)});
  expect_clamp_recovery(b, {0, 0, 65535, 65535});
}

TEST(TiffInks, InksNotCmykOutsideTheirRangeAreAReportedRecovery) {
  // InkSet 2, two inks, planar: the check reads the finished raster, as the
  // map does, so it meets the inks however the blocks carried them.
  const Built b = build(separated(2, 1, 2, 8,
                            {shorts(332, {2}), shorts(284, {2}),
                                shorts(336, {10, 200, 10, 200})}),
      {strip_of({9, 200}, 8), strip_of({10, 100}, 8)});
  expect_clamp_recovery(b, {0, 255});
}

TEST(TiffInks, SamplesOnTheEndsOfTheRangeAreNotClamped) {
  // Exactly the 0% and the 100% dot, and everything between: mapped, not
  // clamped, and so nothing is reported even under strict.
  const Built b = cmyk_ramp_file({16, 17, 128, 239, 240}, {shorts(336, {16, 240})});
  Decoded d;
  load_and_decode(b.file, d, false, true);
  ASSERT_EQ(d.decode, GIMG_OK) << diag_text(d.decode_diags);
  EXPECT_TRUE(d.decode_diags.empty()) << diag_text(d.decode_diags);
  EXPECT_EQ(samples_of(d.raster).front(), 0u);
  EXPECT_EQ(sample(d.raster, 4, 0, 0), 255u);
}

TEST(TiffInks, TheDefaultRangeHasNothingToClamp) {
  // Stated or not, 0..255 holds every code: no report, strict or not.
  std::vector<uint32_t> all;
  for (uint32_t v = 0; v < 256u; v++) {
    all.push_back(v);
  }
  for (const std::vector<Ent> & extra :
      {std::vector<Ent>{}, std::vector<Ent>{shorts(336, {0, 255})}}) {
    Decoded d;
    load_and_decode(cmyk_ramp_file(all, extra).file, d, false, true);
    ASSERT_EQ(d.decode, GIMG_OK) << diag_text(d.decode_diags);
    EXPECT_TRUE(d.decode_diags.empty()) << diag_text(d.decode_diags);
  }
}

TEST(TiffInks, AMalformedDotRangeIsIgnored) {
  struct Bad {
    const char * what;
    Ent e;
  };
  const std::vector<Bad> bad = {
      {"three values", shorts(336, {16, 240, 7})},
      {"one value", shorts(336, {16})},
      {"a value past eight bits", shorts(336, {16, 300})},
      {"both dots one value", shorts(336, {128, 128})},
      {"one pair of four equal", shorts(336, {0, 255, 9, 9, 0, 255, 0, 255})},
      {"a RATIONAL", Ent{336, kRational, 2, Bytes(16, 1)}},
  };
  const std::vector<uint32_t> in = {0, 16, 128, 240, 255};
  for (const Bad & c : bad) {
    SCOPED_TRACE(c.what);
    Built b;
    std::unique_ptr<Decoded> d(cmyk_ramp(in, {c.e}, &b));
    ASSERT_EQ(d->load, GIMG_OK) << diag_text(d->load_diags);
    ASSERT_EQ(d->decode, GIMG_OK);
    const GIMG_Diagnostic * w = warning_for(*d, 336);
    ASSERT_NE(w, nullptr) << diag_text(d->load_diags);
    EXPECT_EQ(w->severity, GIMG_DIAG_WARNING);
    EXPECT_EQ(w->offset, b.entry_at.at(336));
    EXPECT_EQ(d->load_diags.size(), 1u) << diag_text(d->load_diags);
    // The default range: the samples as stored.
    for (size_t i = 0; i < in.size(); i++) {
      EXPECT_EQ(sample(d->raster, (uint32_t)i, 0, 0), in[i]);
    }
    expect_strict_refusal(b.file, 336);
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
