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
 * A compressed block whose expanded size the file does not state - a PNG
 * iCCP profile, a zTXt or iTXt text - is inflated into a buffer that grows
 * with the output and never past the cap, not into one of the cap's size
 * taken before the size is known.
 *
 * Before, the iCCP decode took the whole metadata cap (four mebibytes, or
 * the caller's max_metadata_size) for a profile of a few hundred bytes: under
 * a max_memory below that the profile was dropped for want of memory it did
 * not need, and with max_metadata_size = GIMG_LIMIT_NONE the request was for
 * SIZE_MAX bytes and the profile was always dropped. Each text chunk took a
 * mebibyte. The tests watch the largest single request the codec's allocator
 * sees, and the result.
 */

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ghoti.io/color/color.h>
#include <ghoti.io/compress/compress.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <string>
#include <vector>

#include "../../src/codec/codec_internal.h"
#include "../icc_profile.h"

namespace {

using Bytes = std::vector<uint8_t>;

/** An allocator that remembers the largest request it was asked for. */
struct Watch {
  GIMG_Allocator a{};
  size_t largest = 0;
};
void * w_malloc(void * ctx, size_t n) {
  Watch * w = static_cast<Watch *>(ctx);
  if (n > w->largest) w->largest = n;
  return std::malloc(n ? n : 1u);
}
void * w_calloc(void * ctx, size_t c, size_t n) {
  Watch * w = static_cast<Watch *>(ctx);
  if (c != 0 && n > (size_t)-1 / c) return nullptr;
  if (c * n > w->largest) w->largest = c * n;
  return std::calloc(c ? c : 1u, n ? n : 1u);
}
void * w_realloc(void * ctx, void * p, size_t n) {
  Watch * w = static_cast<Watch *>(ctx);
  if (n > w->largest) w->largest = n;
  return std::realloc(p, n ? n : 1u);
}
void w_free(void *, void * p) { std::free(p); }
void watch_init(Watch & w) {
  w.a.ctx = &w;
  w.a.malloc_fn = w_malloc;
  w.a.calloc_fn = w_calloc;
  w.a.realloc_fn = w_realloc;
  w.a.free_fn = w_free;
}

uint32_t crc32(const uint8_t * p, size_t n) {
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; i++) {
    c ^= p[i];
    for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
  }
  return c ^ 0xFFFFFFFFu;
}

void be32(Bytes & b, uint32_t v) {
  b.push_back((uint8_t)(v >> 24));
  b.push_back((uint8_t)(v >> 16));
  b.push_back((uint8_t)(v >> 8));
  b.push_back((uint8_t)v);
}

/** @p type + @p data as a framed chunk. */
Bytes chunk(const char * type, const Bytes & data) {
  Bytes body(type, type + 4);
  body.insert(body.end(), data.begin(), data.end());
  Bytes out;
  be32(out, (uint32_t)data.size());
  out.insert(out.end(), body.begin(), body.end());
  be32(out, crc32(body.data(), body.size()));
  return out;
}

Bytes zlib(const Bytes & raw) {
  Bytes out(raw.size() + raw.size() / 2u + 64u);
  size_t n = 0;
  EXPECT_EQ(gcomp_encode_buffer(gcomp_registry_default(), "zlib", nullptr,
                raw.data(), raw.size(), out.data(), out.size(), &n),
      GCOMP_OK);
  out.resize(n);
  return out;
}

/** A 4x3 RGBA PNG saved by the library, with @p extra chunks after IHDR. */
Bytes png_with(const std::vector<Bytes> & extra) {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create(4, 3, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED,
                nullptr, 0, &r),
      GIMG_OK);
  std::memset(gimg_raster_pixels(r), 0x5A, gimg_raster_stride_bytes(r) * 3u);
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_from_raster(r, &doc), GIMG_OK);
  gimg_raster_destroy(r);
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  EXPECT_EQ(gimg_doc_save(doc, out, "png", nullptr, nullptr), GIMG_OK);
  const void * data = nullptr;
  size_t size = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &data, &size));
  Bytes png(static_cast<const uint8_t *>(data),
      static_cast<const uint8_t *>(data) + size);
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
  size_t at = 33; // signature + IHDR
  for (const Bytes & c : extra) {
    png.insert(png.begin() + (std::ptrdiff_t)at, c.begin(), c.end());
    at += c.size();
  }
  return png;
}

/** An iCCP chunk holding @p profile. */
Bytes iccp(const Bytes & profile) {
  Bytes d = {'p', 'r', 'o', 'f', 0, 0};
  const Bytes z = zlib(profile);
  d.insert(d.end(), z.begin(), z.end());
  return chunk("iCCP", d);
}

/** A profile of @p n bytes: a real one, padded, since the decode leaves out
 * an iCCP that is not a profile. */
Bytes profile_of(size_t n) { return test_icc_profile(n, 7u); }

struct Decoded {
  GIMG_Result load = GIMG_ERR_INTERNAL;
  GIMG_Result decode = GIMG_ERR_INTERNAL;
  Bytes icc;
  size_t warnings = 0;
  size_t largest = 0;
  std::string description;
};

/** Load and decode @p file with the PNG codec's allocator watched. */
Decoded decode(const Bytes & file, const GIMG_Limits * limits) {
  Decoded d;
  GIMG_Codec * png = gimg_codec_by_name("png");
  const GIMG_Allocator * saved = png->allocator;
  Watch w;
  watch_init(w);
  png->allocator = &w.a;
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Load_Options lo = GIMG_LOAD_OPTIONS_INIT;
  lo.limits = limits;
  GIMG_Doc * doc = nullptr;
  d.load = gimg_doc_load(s, &lo, nullptr, &doc);
  if (d.load == GIMG_OK) {
    const GIMG_Meta_Common * mc = gimg_doc_meta_common(doc);
    if (mc && gimg_meta_common_description(mc)) {
      d.description = gimg_meta_common_description(mc);
    }
    GIMG_Diagnostics diag = GIMG_DIAGNOSTICS_INIT;
    GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
    o.limits = limits;
    o.diagnostics = &diag;
    GIMG_Raster * r = nullptr;
    d.decode = gimg_item_decode(gimg_doc_item(doc, 0), &o, &r);
    if (r) {
      const GCOL_Color_Info * c = gimg_raster_color_info_const(r);
      if (c && c->icc_bytes) {
        const uint8_t * p = static_cast<const uint8_t *>(c->icc_bytes);
        d.icc.assign(p, p + c->icc_size);
      }
      gimg_raster_destroy(r);
    }
    d.warnings = diag.count;
    gimg_diagnostics_destroy(&diag);
  }
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
  png->allocator = saved;
  d.largest = w.largest;
  return d;
}

} // namespace

TEST(InflateGrows, AnIccpProfileTakesItsOwnSizeNotTheCap) {
  const Bytes profile = profile_of(700);
  const Bytes file = png_with({iccp(profile)});
  const Decoded d = decode(file, nullptr);
  ASSERT_EQ(d.load, GIMG_OK);
  ASSERT_EQ(d.decode, GIMG_OK);
  EXPECT_EQ(d.icc, profile);
  EXPECT_EQ(d.warnings, 0u);
  // The raster is 48 bytes; nothing the decode needs is near a mebibyte.
  EXPECT_LT(d.largest, (size_t)64 * 1024u)
      << "the decode asked for " << d.largest
      << " bytes at once: the cap, not the profile";
}

TEST(InflateGrows, AProfileDecodesUnderAMemoryCapBelowTheMetadataCap) {
  // Before, the four-mebibyte request was turned down by a one-mebibyte
  // max_memory, and the profile dropped with a warning.
  const Bytes profile = profile_of(3000);
  const Bytes file = png_with({iccp(profile)});
  GIMG_Limits l = GIMG_LIMITS_INIT;
  l.max_memory = 1u << 20;
  const Decoded d = decode(file, &l);
  ASSERT_EQ(d.load, GIMG_OK);
  ASSERT_EQ(d.decode, GIMG_OK);
  EXPECT_EQ(d.icc, profile);
  EXPECT_EQ(d.warnings, 0u) << "the profile was dropped";
}

TEST(InflateGrows, NoMetadataCapIsNotARequestForEverything) {
  // max_metadata_size = GIMG_LIMIT_NONE made the request SIZE_MAX bytes, which
  // never succeeds, so the profile was always dropped.
  const Bytes profile = profile_of(2048);
  const Bytes file = png_with({iccp(profile)});
  GIMG_Limits l = GIMG_LIMITS_INIT;
  l.max_metadata_size = GIMG_LIMIT_NONE;
  const Decoded d = decode(file, &l);
  ASSERT_EQ(d.load, GIMG_OK);
  ASSERT_EQ(d.decode, GIMG_OK);
  EXPECT_EQ(d.icc, profile);
  EXPECT_EQ(d.warnings, 0u);
}

TEST(InflateGrows, TheCapIsExactAndTheBufferNeverPassesIt) {
  // A profile of exactly the cap is kept, one byte more is refused (a cap the
  // caller set) - and the buffer that finds out is never more than a byte
  // past the cap, however far the stream would expand.
  //
  // The cap is above 32 KiB because the Deflate decoder's window (RFC 1951's
  // largest distance) comes from the same allocator, since the compress
  // library was given it, and is the largest block below a cap of 20,000
  // whatever the output buffer does. Above the window, the largest request
  // is the output buffer's again, which is the one this is about.
  const size_t cap = 40000;
  for (size_t extra : {0u, 1u, 1000000u}) {
    SCOPED_TRACE(extra);
    const Bytes profile = test_icc_profile(cap + extra, 0x11u);
    const Bytes file = png_with({iccp(profile)});
    GIMG_Limits l = GIMG_LIMITS_INIT;
    l.max_metadata_size = cap;
    const Decoded d = decode(file, &l);
    ASSERT_EQ(d.load, GIMG_OK);
    if (extra == 0u) {
      EXPECT_EQ(d.decode, GIMG_OK);
      EXPECT_EQ(d.icc, profile);
    }
    else {
      EXPECT_EQ(d.decode, GIMG_ERR_LIMIT);
    }
    EXPECT_LE(d.largest, cap + 1u) << "the buffer passed the cap";
  }
  // Without a cap of the caller's, past the built-in guard the image is
  // returned untagged and says so, and the buffer stops at the guard.
  const Bytes bomb((size_t)5 << 20, 0x22);
  const Decoded d = decode(png_with({iccp(bomb)}), nullptr);
  ASSERT_EQ(d.load, GIMG_OK);
  EXPECT_EQ(d.decode, GIMG_OK);
  EXPECT_TRUE(d.icc.empty());
  EXPECT_EQ(d.warnings, 1u);
  EXPECT_LE(d.largest, ((size_t)4 << 20) + 1u);
}

TEST(InflateGrows, ACorruptProfileUnderACapIsARecoveryNotARefusal) {
  // Every inflate failure under a caller's cap used to be the cap's refusal,
  // a damaged stream included. Only an overrun is the cap's now.
  Bytes d = {'p', 0, 0, 0x78, 0x9C};
  for (int i = 0; i < 12; i++) d.push_back(0xFF);
  const Bytes file = png_with({chunk("iCCP", d)});
  GIMG_Limits l = GIMG_LIMITS_INIT;
  l.max_metadata_size = 1u << 20;
  const Decoded got = decode(file, &l);
  ASSERT_EQ(got.load, GIMG_OK);
  EXPECT_EQ(got.decode, GIMG_OK);
  EXPECT_TRUE(got.icc.empty());
  EXPECT_EQ(got.warnings, 1u);
}

TEST(InflateGrows, CompressedTextTakesItsOwnSize) {
  // zTXt and iTXt each took a mebibyte before inflating a word of text.
  const std::string text = "a description held compressed";
  const Bytes raw(text.begin(), text.end());
  Bytes z = {'D', 'e', 's', 'c', 'r', 'i', 'p', 't', 'i', 'o', 'n', 0, 0};
  const Bytes zt = zlib(raw);
  z.insert(z.end(), zt.begin(), zt.end());
  Bytes it = {'D', 'e', 's', 'c', 'r', 'i', 'p', 't', 'i', 'o', 'n', 0, 1, 0,
      0, 0};
  it.insert(it.end(), zt.begin(), zt.end());
  for (const Bytes & c : {chunk("zTXt", z), chunk("iTXt", it)}) {
    const Decoded d = decode(png_with({c}), nullptr);
    ASSERT_EQ(d.load, GIMG_OK);
    EXPECT_EQ(d.description, text);
    EXPECT_LT(d.largest, (size_t)64 * 1024u)
        << "the load asked for " << d.largest << " bytes at once";
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
