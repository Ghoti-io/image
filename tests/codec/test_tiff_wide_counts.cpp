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
 * TIFF counts, offsets and sizes past 32 bits, on every host.
 *
 * BigTIFF stores an entry's count, and a directory's entry count, in 64 bits.
 * The reader held the first in 32, so a value whose count passed 2^32 was
 * reported as unreadable whatever it was, and capped the second at 65,535,
 * one short of a directory holding every tag number. With a 32-bit size_t,
 * the bits of one row of a wide page wrapped, and the row converter read a
 * whole row of samples out of the few bytes the wrapped size asked a strip
 * for.
 *
 * Nothing here writes a large file or holds one: a file past 4 GiB is a
 * stream whose bytes are zero except where the test put a header and a strip
 * (SparseFile), and the loader's copy of it is the only large allocation. The
 * tests that need such a file skip where a size_t cannot address it; the
 * refusals that replace them there run everywhere.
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
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

void put16(Bytes & b, uint32_t v) {
  b.push_back((uint8_t)v);
  b.push_back((uint8_t)(v >> 8));
}

void put32(Bytes & b, uint32_t v) {
  put16(b, v & 0xFFFFu);
  put16(b, v >> 16);
}

void put64(Bytes & b, uint64_t v) {
  put32(b, (uint32_t)v);
  put32(b, (uint32_t)(v >> 32));
}

/** A BigTIFF entry whose value fits in its eight bytes, given as a number. */
void big_entry(Bytes & b, uint16_t tag, uint16_t type, uint64_t count,
    uint64_t value) {
  put16(b, tag);
  put16(b, type);
  put64(b, count);
  put64(b, value);
}

/** The 16-byte little-endian BigTIFF header, its first IFD at 16. */
Bytes big_header() {
  Bytes b = {'I', 'I'};
  put16(b, 43);
  put16(b, 8);
  put16(b, 0);
  put64(b, 16);
  return b;
}

/**
 * A stream of @p size bytes that are zero except for @p head at 0 and
 * @p tail at @p tail_at. Reads fill the caller's buffer; nothing of the
 * stream's length is ever held.
 */
struct SparseFile {
  const Bytes * head;
  const Bytes * tail;
  uint64_t tail_at;
  uint64_t size;
  uint64_t pos;
};

void overlay(uint8_t * out, uint64_t pos, size_t n, const Bytes & src,
    uint64_t at) {
  const uint64_t lo = pos > at ? pos : at;
  const uint64_t end_a = pos + n;
  const uint64_t end_b = at + src.size();
  const uint64_t hi = end_a < end_b ? end_a : end_b;
  if (lo < hi) {
    std::memcpy(out + (lo - pos), src.data() + (lo - at), (size_t)(hi - lo));
  }
}

GIMG_Result sparse_read(void * ctx, void * buffer, size_t n, size_t * got) {
  SparseFile * f = static_cast<SparseFile *>(ctx);
  const uint64_t left = f->size - f->pos;
  const size_t take = (uint64_t)n < left ? n : (size_t)left;
  uint8_t * out = static_cast<uint8_t *>(buffer);
  std::memset(out, 0, take);
  overlay(out, f->pos, take, *f->head, 0u);
  overlay(out, f->pos, take, *f->tail, f->tail_at);
  f->pos += take;
  *got = take;
  return GIMG_OK;
}

GIMG_Result sparse_seek(void * ctx, size_t offset) {
  SparseFile * f = static_cast<SparseFile *>(ctx);
  if ((uint64_t)offset > f->size) {
    return GIMG_ERR_INVALID;
  }
  f->pos = offset;
  return GIMG_OK;
}

size_t sparse_size(void * ctx) {
  return (size_t) static_cast<SparseFile *>(ctx)->size;
}

/** A load, its diagnostics, and the document if it loaded. */
struct Loaded {
  GIMG_Result r = GIMG_ERR_INTERNAL;
  std::vector<GIMG_Diagnostic> diags;
  GIMG_Doc * doc = nullptr;
  Loaded() = default;
  Loaded(const Loaded &) = delete;
  Loaded & operator=(const Loaded &) = delete;
  ~Loaded() {
    if (doc) {
      gimg_doc_destroy(doc);
    }
  }
};

void load_stream(GIMG_Stream * s, const GIMG_Limits * limits, Loaded & l) {
  GIMG_Load_Options lo = GIMG_LOAD_OPTIONS_INIT;
  lo.limits = limits;
  GIMG_Diagnostics diag = GIMG_DIAGNOSTICS_INIT;
  l.r = gimg_doc_load(s, &lo, &diag, &l.doc);
  for (size_t i = 0; i < diag.count; i++) {
    l.diags.push_back(diag.items[i]);
  }
  gimg_diagnostics_destroy(&diag);
}

void load_bytes(const Bytes & file, const GIMG_Limits * limits, Loaded & l) {
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  load_stream(s, limits, l);
  gimg_stream_destroy(s);
}

/** Load a sparse stream of @p size bytes: @p head at 0, @p tail at the end. */
void load_sparse(const Bytes & head, const Bytes & tail, uint64_t size,
    const GIMG_Limits * limits, Loaded & l) {
  SparseFile f = {&head, &tail, size - tail.size(), size, 0u};
  GIMG_Stream_Callbacks cb = GIMG_STREAM_CALLBACKS_INIT;
  cb.read = sparse_read;
  cb.seek = sparse_seek;
  cb.size = sparse_size;
  cb.ctx = &f;
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_callbacks(&cb, &s), GIMG_OK);
  load_stream(s, limits, l);
  gimg_stream_destroy(s);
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

bool says(const std::vector<GIMG_Diagnostic> & d, const char * text) {
  for (const GIMG_Diagnostic & x : d) {
    if (x.recommended_action &&
        std::string(x.recommended_action).find(text) != std::string::npos) {
      return true;
    }
  }
  return false;
}

/** The first page decoded, or nullptr. */
GIMG_Raster * decode0(const GIMG_Doc * doc, const GIMG_Limits * limits,
    GIMG_Result * out_r, std::vector<GIMG_Diagnostic> * out_diags = nullptr) {
  GIMG_Diagnostics diag = GIMG_DIAGNOSTICS_INIT;
  GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
  o.limits = limits;
  o.diagnostics = &diag;
  GIMG_Raster * r = nullptr;
  *out_r = gimg_item_decode(gimg_doc_item(doc, 0), &o, &r);
  if (out_diags) {
    for (size_t i = 0; i < diag.count; i++) {
      out_diags->push_back(diag.items[i]);
    }
  }
  gimg_diagnostics_destroy(&diag);
  return r;
}

GIMG_Limits no_memory_cap() {
  GIMG_Limits l;
  gimg_limits_default(&l);
  l.max_memory = GIMG_LIMIT_NONE;
  return l;
}

constexpr bool kWideSize = SIZE_MAX > UINT32_MAX;

} // namespace

// ---------------------------------------------------------------------------
// A directory's entry count
// ---------------------------------------------------------------------------

TEST(TiffWideCounts, ABigTiffDirectoryMayHoldEveryTagNumber) {
  // 65,536 entries, tags 0 to 65535 in order, each once - which classic TIFF
  // cannot count and BigTIFF can. The tags this codec reads say a 2 x 2 gray
  // page in one 16 x 16 tile; the rest are one BYTE of 0.
  const uint64_t ifd_at = 16;
  const uint64_t data_at = ifd_at + 8u + (65536u * 20u) + 8u;
  Bytes b = big_header();
  put64(b, 65536u);
  for (uint32_t tag = 0; tag < 65536u; tag++) {
    switch (tag) {
    case 256: case 257: big_entry(b, (uint16_t)tag, 4, 1, 2); break;
    case 258: big_entry(b, 258, 3, 1, 8); break;
    case 259: case 284: case 317: case 339:
      big_entry(b, (uint16_t)tag, 3, 1, 1);
      break;
    case 262: big_entry(b, 262, 3, 1, 1); break;
    case 277: big_entry(b, 277, 3, 1, 1); break;
    case 278: big_entry(b, 278, 4, 1, 2); break;
    case 273: case 324: big_entry(b, (uint16_t)tag, 16, 1, data_at); break;
    case 279: case 325: big_entry(b, (uint16_t)tag, 16, 1, 256); break;
    case 322: case 323: big_entry(b, (uint16_t)tag, 3, 1, 16); break;
    default: big_entry(b, (uint16_t)tag, 1, 1, 0); break;
    }
  }
  put64(b, 0);
  ASSERT_EQ(b.size(), data_at);
  Bytes tile(256, 0);
  tile[0] = 11;
  tile[1] = 22;
  tile[16] = 33;
  tile[17] = 44;
  b.insert(b.end(), tile.begin(), tile.end());

  Loaded l;
  load_bytes(b, nullptr, l);
  ASSERT_EQ(l.r, GIMG_OK) << diag_text(l.diags);
  for (const GIMG_Diagnostic & d : l.diags) {
    EXPECT_EQ(d.severity, GIMG_DIAG_WARNING) << diag_text(l.diags);
  }
  GIMG_Result dr = GIMG_ERR_INTERNAL;
  GIMG_Raster * r = decode0(l.doc, nullptr, &dr);
  ASSERT_EQ(dr, GIMG_OK);
  const unsigned char * px = (const unsigned char *)gimg_raster_pixels_const(r);
  const size_t stride = gimg_raster_stride_bytes(r);
  EXPECT_EQ(px[0], 11u);
  EXPECT_EQ(px[1], 22u);
  EXPECT_EQ(px[stride], 33u);
  EXPECT_EQ(px[stride + 1u], 44u);
  gimg_raster_destroy(r);
}

TEST(TiffWideCounts, MoreEntriesThanTagNumbersAreRefusedAndNotCutDown) {
  // One more entry than there are tag numbers repeats a tag; 2^32 + 1 is the
  // count a 32-bit narrowing would read as 1, and 2^64 - 1 the largest the
  // field holds. Each is the directory refused as damaged, at its offset.
  for (const uint64_t n : {(uint64_t)65537u, ((uint64_t)1u << 32) + 1u,
           UINT64_MAX}) {
    SCOPED_TRACE(n);
    Bytes b = big_header();
    put64(b, n);
    big_entry(b, 256, 4, 1, 1);
    put64(b, 0);
    Loaded l;
    load_bytes(b, nullptr, l);
    EXPECT_EQ(l.r, GIMG_ERR_CORRUPT);
    ASSERT_FALSE(l.diags.empty());
    EXPECT_TRUE(says(l.diags, "more entries than there are tag numbers"))
        << diag_text(l.diags);
    EXPECT_EQ(l.diags.back().offset, 16u);
  }
}

// ---------------------------------------------------------------------------
// An entry's count
// ---------------------------------------------------------------------------

namespace {

/** A 2 x 2 gray BigTIFF page, its strip at @p strip_at, with @p extra
 * entries (each 20 bytes) after its own seven. */
Bytes big_gray_page(uint64_t strip_at, const Bytes & extra, size_t n_extra) {
  Bytes b = big_header();
  put64(b, 6u + n_extra);
  big_entry(b, 256, 4, 1, 2);
  big_entry(b, 257, 4, 1, 2);
  big_entry(b, 258, 3, 1, 8);
  big_entry(b, 262, 3, 1, 1);
  big_entry(b, 273, 16, 1, strip_at);
  big_entry(b, 279, 16, 1, 4);
  b.insert(b.end(), extra.begin(), extra.end());
  put64(b, 0);
  return b;
}

const Bytes kStrip = {0x10, 0x20, 0x30, 0x40};

} // namespace

TEST(TiffWideCounts, ACountPastThirtyTwoBitsIsNeverCutDown) {
  // XMP with a count of 2^32 + 4. Cut to 32 bits it is 4, which fits in the
  // entry, and the entry's eight bytes would be read as the XMP. It is a
  // value past 4 GiB, outside this small file, and skipped as one. The same
  // for a DOUBLE count whose byte size passes 2^64, which a 64-bit product
  // would wrap.
  for (const auto & c : {std::pair<uint16_t, uint64_t>{7, ((uint64_t)1u << 32) + 4u},
           std::pair<uint16_t, uint64_t>{12, (uint64_t)1u << 61},
           std::pair<uint16_t, uint64_t>{12, ((uint64_t)1u << 61) - 1u}}) {
    SCOPED_TRACE(c.second);
    Bytes extra;
    put16(extra, 700);
    put16(extra, c.first);
    put64(extra, c.second);
    extra.insert(extra.end(), {'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H'});
    const uint64_t strip_at = 16u + 8u + (7u * 20u) + 8u;
    Bytes b = big_gray_page(strip_at, extra, 1);
    const size_t entry_at = 16u + 8u + (6u * 20u);
    b.insert(b.end(), kStrip.begin(), kStrip.end());
    Loaded l;
    load_bytes(b, nullptr, l);
    ASSERT_EQ(l.r, GIMG_OK) << diag_text(l.diags);
    ASSERT_EQ(l.diags.size(), 1u) << diag_text(l.diags);
    EXPECT_EQ(l.diags[0].chunk_or_tag_id, 700u);
    EXPECT_EQ(l.diags[0].offset, entry_at);
    EXPECT_TRUE(says(l.diags, "values outside the file")) << diag_text(l.diags);
    const GIMG_Meta_Raw * raw = gimg_doc_meta_raw(l.doc);
    size_t n = 0;
    EXPECT_TRUE(!raw ||
        gimg_meta_raw_get(raw, "tiff", 700u, nullptr, &n) != GIMG_OK);
  }
}

TEST(TiffWideCounts, AValuePastFourGigabytesGoesThroughTheMetadataLimits) {
  // An XMP packet of 2^32 + 16 bytes, which is a value whose count a 32-bit
  // field cannot hold, inside a BigTIFF of 4 GiB and 8 KiB. Read, it is far
  // past any real packet: dropped with a warning saying so, and refused when
  // the caller set max_metadata_size, as an XMP of any size is. Before, it
  // was reported as unreadable, and the caller's cap never saw it.
  if (!kWideSize) {
    GTEST_SKIP() << "a stream past 4 GiB cannot be addressed with a 32-bit "
                    "size_t; ACountPastThirtyTwoBitsIsNeverCutDown is the "
                    "case that runs here";
  }
  const uint64_t size = ((uint64_t)1u << 32) + 8192u;
  const uint64_t strip_at = size - kStrip.size();
  const uint64_t xmp_at = 4096u;
  const uint64_t xmp_count = ((uint64_t)1u << 32) + 16u;
  ASSERT_LE(xmp_at + xmp_count, strip_at);
  Bytes extra;
  put16(extra, 700);
  put16(extra, 7);
  put64(extra, xmp_count);
  put64(extra, xmp_at);
  const Bytes head = big_gray_page(strip_at, extra, 1);
  const size_t entry_at = 16u + 8u + (6u * 20u);

  {
    // The caller set no metadata cap: the built-in guard drops it.
    GIMG_Limits lim = no_memory_cap();
    Loaded l;
    load_sparse(head, kStrip, size, &lim, l);
    ASSERT_EQ(l.r, GIMG_OK) << diag_text(l.diags);
    ASSERT_EQ(l.diags.size(), 1u) << diag_text(l.diags);
    EXPECT_EQ(l.diags[0].severity, GIMG_DIAG_WARNING);
    EXPECT_EQ(l.diags[0].chunk_or_tag_id, 700u);
    EXPECT_EQ(l.diags[0].offset, entry_at);
    EXPECT_TRUE(says(l.diags, "larger than any real one"))
        << diag_text(l.diags);
    const GIMG_Meta_Raw * raw = gimg_doc_meta_raw(l.doc);
    size_t n = 0;
    EXPECT_TRUE(!raw ||
        gimg_meta_raw_get(raw, "tiff", 700u, nullptr, &n) != GIMG_OK);
    GIMG_Result dr = GIMG_ERR_INTERNAL;
    GIMG_Raster * r = decode0(l.doc, &lim, &dr);
    ASSERT_EQ(dr, GIMG_OK);
    const unsigned char * px =
        (const unsigned char *)gimg_raster_pixels_const(r);
    const size_t stride = gimg_raster_stride_bytes(r);
    EXPECT_EQ(px[0], 0x10u);
    EXPECT_EQ(px[1], 0x20u);
    EXPECT_EQ(px[stride], 0x30u);
    EXPECT_EQ(px[stride + 1u], 0x40u);
    gimg_raster_destroy(r);
  }
  {
    // A cap the caller set refuses it, and says which.
    GIMG_Limits lim = no_memory_cap();
    lim.max_metadata_size = (size_t)1u << 20;
    Loaded l;
    load_sparse(head, kStrip, size, &lim, l);
    EXPECT_EQ(l.r, GIMG_ERR_LIMIT);
    EXPECT_TRUE(says(l.diags, "increase max_metadata_size"))
        << diag_text(l.diags);
  }
}

TEST(TiffWideCounts, ABlockTableTheBudgetRefusesIsNeverAllocated) {
  // A StripOffsets of 2^25 + 1 BYTEs is 32 MiB of file and, as the 64-bit
  // offsets this codec keeps, 256 MiB and 8 bytes of array: past the 256 MiB
  // the directories may hold. It is refused by that budget before the array
  // is made. Under a memory cap with room for the file and not for the
  // array, that is what can tell the two apart: had the array been
  // allocated, the cap would have refused it first.
  const uint32_t n = (1u << 25) + 1u;
  const uint32_t values_at = 4096u;
  Bytes head = {'I', 'I', 42, 0};
  put32(head, 8);
  put16(head, 7);
  auto entry = [&](uint16_t tag, uint16_t type, uint32_t count,
                   uint32_t value) {
    put16(head, tag);
    put16(head, type);
    put32(head, count);
    put32(head, value);
  };
  entry(256, 4, 1, 1);
  entry(257, 4, 1, n);
  entry(258, 3, 1, 8);
  entry(262, 3, 1, 1);
  entry(273, 1, n, values_at);
  entry(278, 4, 1, 1);
  entry(279, 1, n, values_at);
  put32(head, 0);
  const size_t entry_at = 8u + 2u + (4u * 12u);
  const Bytes tail = {0};
  GIMG_Limits lim;
  gimg_limits_default(&lim);
  lim.max_memory = (size_t)160u << 20;
  lim.max_decoded_pixels = GIMG_LIMIT_NONE;
  Loaded l;
  load_sparse(head, tail, (uint64_t)values_at + n + 1u, &lim, l);
  EXPECT_EQ(l.r, GIMG_ERR_LIMIT);
  EXPECT_TRUE(says(l.diags, "more metadata than this codec keeps"))
      << diag_text(l.diags);
  ASSERT_FALSE(l.diags.empty());
  EXPECT_EQ(l.diags.back().offset, entry_at);
}

// ---------------------------------------------------------------------------
// Rows and blocks with a 32-bit size_t
// ---------------------------------------------------------------------------

namespace {

/** A classic little-endian one-strip page of @p entries (tag, type, value),
 * StripOffsets and StripByteCounts added for @p strip. */
Bytes classic_page(
    std::vector<std::tuple<uint16_t, uint16_t, uint32_t>> entries,
    const Bytes & strip, size_t * out_ifd_at = nullptr) {
  entries.push_back({273, 4, 8});
  entries.push_back({279, 4, (uint32_t)strip.size()});
  std::sort(entries.begin(), entries.end());
  Bytes b = {'I', 'I', 42, 0};
  const uint32_t ifd_at = (uint32_t)(8u + strip.size() + (strip.size() & 1u));
  put32(b, ifd_at);
  b.insert(b.end(), strip.begin(), strip.end());
  if (strip.size() & 1u) {
    b.push_back(0);
  }
  put16(b, (uint32_t)entries.size());
  for (const auto & e : entries) {
    put16(b, std::get<0>(e));
    put16(b, std::get<1>(e));
    put32(b, 1);
    if (std::get<1>(e) == 3) {
      put16(b, std::get<2>(e));
      put16(b, 0);
    }
    else {
      put32(b, std::get<2>(e));
    }
  }
  put32(b, 0);
  if (out_ifd_at) {
    *out_ifd_at = ifd_at;
  }
  return b;
}

} // namespace

TEST(TiffWideCounts, ARowOfMoreThanFourGigabitsReadsOnlyTheSamplesItHas) {
  // RGBA at 32 bits a sample, 2^25 + 1 pixels across: one row is 2^32 + 128
  // bits, 512 MiB and 16 bytes. The strip holds 16 bytes - one pixel - so the
  // row is incomplete and stays zero, which is reported as a short strip.
  // With a 32-bit size_t the bits wrapped to 128, the 16 bytes passed for a
  // whole row, and 2^25 + 1 pixels were converted out of them.
  const uint32_t w = (1u << 25) + 1u;
  Bytes strip;
  for (uint32_t k = 0; k < 4; k++) {
    put32(strip, 0xFFFFFFFFu);
  }
  const Bytes file = classic_page({{256, 4, w}, {257, 4, 1}, {258, 3, 32},
                                       {262, 3, 2}, {277, 3, 4}, {278, 4, 1},
                                       {338, 3, 2}},
      strip);
  GIMG_Limits lim;
  gimg_limits_default(&lim);
  lim.max_memory = GIMG_LIMIT_NONE;
  lim.max_decoded_pixels = GIMG_LIMIT_NONE;
  Loaded l;
  load_bytes(file, &lim, l);
  ASSERT_EQ(l.r, GIMG_OK) << diag_text(l.diags);
  GIMG_Result dr = GIMG_ERR_INTERNAL;
  std::vector<GIMG_Diagnostic> dd;
  GIMG_Raster * r = decode0(l.doc, &lim, &dr, &dd);
  ASSERT_EQ(dr, GIMG_OK);
  ASSERT_NE(r, nullptr);
  EXPECT_EQ(gimg_raster_width(r), w);
  ASSERT_EQ(dd.size(), 1u) << diag_text(dd);
  EXPECT_TRUE(says(dd, "fewer rows than its geometry says")) << diag_text(dd);
  EXPECT_EQ(dd[0].part_index, 0u);
  const uint16_t * px = (const uint16_t *)gimg_raster_pixels_const(r);
  for (const size_t x : {(size_t)0u, (size_t)1u, (size_t)w - 1u}) {
    for (size_t k = 0; k < 4; k++) {
      EXPECT_EQ(px[(x * 4u) + k], 0u) << "pixel " << x << " channel " << k;
    }
  }
  gimg_raster_destroy(r);
}

TEST(TiffWideCounts, ABlockLargerThanTheHostAddressesIsRefusedAtLoad) {
  // Sixteen-bit gray, 65,536 x 65,535 in one strip: 2^32 - 2^16 pixels,
  // which a 32-bit size_t counts, in 8 GiB of rows, which it does not. That
  // host refuses the page at load, naming why; a 64-bit one loads it (and is
  // not asked to decode it here).
  size_t ifd_at = 0;
  const Bytes file = classic_page({{256, 4, 65536u}, {257, 4, 65535u},
                                       {258, 3, 16}, {262, 3, 1},
                                       {278, 4, 65535u}},
      Bytes(2, 0), &ifd_at);
  GIMG_Limits lim;
  gimg_limits_default(&lim);
  lim.max_decoded_pixels = GIMG_LIMIT_NONE;
  Loaded l;
  load_bytes(file, &lim, l);
  if (kWideSize) {
    EXPECT_EQ(l.r, GIMG_OK) << diag_text(l.diags);
    EXPECT_TRUE(l.diags.empty()) << diag_text(l.diags);
    return;
  }
  EXPECT_EQ(l.r, GIMG_ERR_LIMIT);
  EXPECT_TRUE(says(l.diags, "larger than this host can address"))
      << diag_text(l.diags);
  ASSERT_FALSE(l.diags.empty());
  EXPECT_EQ(l.diags.back().offset, ifd_at);
}

TEST(TiffWideCounts, BlocksAreCountedWithoutAWrappedSum) {
  // How many strips or tiles a page has is a dimension plus a block size,
  // rounded up. With a 32-bit size_t that sum wrapped for the largest
  // dimensions: a page one pixel wide and 2^32 - 1 tall in one strip counted
  // no strips, and a page 2^32 - 16 wide in two tiles of 2^31 counted no
  // tiles, so each was refused there as naming the wrong number of blocks
  // and loaded on a 64-bit host. The strips and the one-row tiles load
  // everywhere now; nothing here is decoded (the raster would be 4 GiB).
  // Tiles of 16 rows, the least section 15 allows, are 2^35 pixels each,
  // more than a 32-bit size_t counts: that host refuses them as it refuses a
  // page whose pixel count it cannot count, with every limit lifted.
  GIMG_Limits lim;
  gimg_limits_default(&lim);
  lim.max_decoded_pixels = GIMG_LIMIT_NONE;
  {
    SCOPED_TRACE("one strip of 2^32 - 1 rows");
    const Bytes file = classic_page(
        {{256, 4, 1}, {257, 4, 0xFFFFFFFFu}, {258, 3, 8}, {262, 3, 1}},
        Bytes(2, 0));
    Loaded l;
    load_bytes(file, &lim, l);
    EXPECT_EQ(l.r, GIMG_OK) << diag_text(l.diags);
    EXPECT_TRUE(l.diags.empty()) << diag_text(l.diags);
  }
  // One row is not a multiple of 16, so that page carries section 15's
  // warning; it is the one whose tiles a 32-bit host counts.
  for (const uint32_t tile_length : {1u, 16u}) {
    SCOPED_TRACE("two tiles of 2^31 across 2^32 - 16");
    SCOPED_TRACE(tile_length);
    Bytes b = {'I', 'I', 42, 0};
    put32(b, 8);
    const uint32_t pool = 8u + 2u + (8u * 12u) + 4u;
    put16(b, 8);
    auto entry = [&](uint16_t tag, uint16_t type, uint32_t count,
                     uint32_t value) {
      put16(b, tag);
      put16(b, type);
      put32(b, count);
      if (type == 3) {
        put16(b, value);
        put16(b, 0);
      }
      else {
        put32(b, value);
      }
    };
    entry(256, 4, 1, 0xFFFFFFF0u);
    entry(257, 4, 1, 1);
    entry(258, 3, 1, 8);
    entry(262, 3, 1, 1);
    entry(322, 4, 1, 0x80000000u);
    entry(323, 4, 1, tile_length); // the page uses one row of it
    entry(324, 4, 2, pool);
    entry(325, 4, 2, pool + 8u);
    put32(b, 0);
    ASSERT_EQ(b.size(), pool);
    put32(b, pool + 16u); // the two tiles' offsets
    put32(b, pool + 17u);
    put32(b, 1);          // and their byte counts
    put32(b, 1);
    b.push_back(0);
    b.push_back(0);
    Loaded l;
    load_bytes(b, &lim, l);
    if (tile_length == 1u) {
      EXPECT_EQ(l.r, GIMG_OK) << diag_text(l.diags);
      EXPECT_EQ(l.diags.size(), 1u) << diag_text(l.diags);
      EXPECT_TRUE(says(l.diags, "not a multiple of 16"))
          << diag_text(l.diags);
    }
    else if (kWideSize) {
      EXPECT_EQ(l.r, GIMG_OK) << diag_text(l.diags);
      EXPECT_TRUE(l.diags.empty()) << diag_text(l.diags);
    }
    else {
      EXPECT_EQ(l.r, GIMG_ERR_LIMIT) << diag_text(l.diags);
      EXPECT_TRUE(says(l.diags, "a tile is larger than the pixel limit"))
          << diag_text(l.diags);
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
