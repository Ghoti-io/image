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
 * What it costs to walk a GIF, an APNG or an animated WebP, and that the
 * cheaper way gives the same pixels.
 *
 * A frame of these formats is drawn on the canvas the frames before it left,
 * so decoding frame N used to decode frames 0 to N-1 first: an N-frame file
 * cost N(N+1)/2 frame decodes to walk once.  The document keeps the canvas
 * the last decode ended on (a forward walk draws one frame a decode) and
 * checkpoints every k = ceil(sqrt(N)) frames, taken by decodes that draw
 * through them (any other order draws at most k frames a decode once they
 * exist).  The cost is counted in allocation calls rather than seconds,
 * because every frame decode makes the same handful of them and a count does
 * not wobble with the machine.  The bounds are relative to what decoding only
 * the last frame from a cold document costs, which is about N frame decodes:
 * a forward walk may cost a few times that, a reverse walk about k/2 + 1
 * times, and a quadratic decoder is N/2 times it.
 *
 * Output must not depend on the order frames are asked for in, so every order
 * is compared, byte for byte, with a decode of that frame from a document
 * nothing else has been decoded from.  The tests that look inside the cache
 * (how many checkpoints it holds, and one planted wrong) are compiled only
 * where the cache's header exists, so that this file also builds against a
 * tree without checkpoints, where the cost bounds are seen to fail.
 */

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <string>
#include <utility>
#include <vector>

#include "../../src/codec/codec_internal.h"
#include "../failing_allocator.h"
#if __has_include("../../src/codec/anim_cache_internal.h")
#include "../../src/codec/anim_cache_internal.h"
#define GIMG_TEST_CHECKPOINTS 1
#endif

using gimg_test::Failing;

namespace {

constexpr uint32_t kSide = 16;

uint32_t next_rand(uint32_t & s) {
  s = s * 1664525u + 1013904223u;
  return s >> 8;
}

/** ceil(sqrt(n)): the checkpoint interval the decoders use, computed here
 * rather than read from them so that the bounds do not trust the code they
 * bound. */
size_t interval_for(size_t n) {
  size_t k = 1;
  while (k * k < n) { ++k; }
  return k;
}


uint32_t crc32_of(const uint8_t * p, size_t n) {
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; ++i) {
    c ^= p[i];
    for (int k = 0; k < 8; ++k) { c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u))); }
  }
  return ~c;
}

void put32(std::vector<uint8_t> & v, uint32_t x) {
  for (int s = 24; s >= 0; s -= 8) { v.push_back((uint8_t)(x >> s)); }
}

void chunk(std::vector<uint8_t> & out, const char * type,
    const std::vector<uint8_t> & body) {
  put32(out, (uint32_t)body.size());
  std::vector<uint8_t> t(type, type + 4);
  t.insert(t.end(), body.begin(), body.end());
  out.insert(out.end(), t.begin(), t.end());
  put32(out, crc32_of(t.data(), t.size()));
}

/** zlib stream of stored blocks: no compressor needed to make a fixture. */
std::vector<uint8_t> zlib_stored(const std::vector<uint8_t> & raw) {
  std::vector<uint8_t> z = { 0x78, 0x01 };
  size_t off = 0;
  do {
    const size_t n = std::min<size_t>(raw.size() - off, 65535);
    const bool last = off + n == raw.size();
    z.push_back(last ? 1 : 0);
    z.push_back((uint8_t)n); z.push_back((uint8_t)(n >> 8));
    z.push_back((uint8_t)~n); z.push_back((uint8_t)(~n >> 8));
    z.insert(z.end(), raw.begin() + off, raw.begin() + off + n);
    off += n;
  } while (off < raw.size());
  uint32_t a = 1, b = 0;
  for (uint8_t x : raw) { a = (a + x) % 65521u; b = (b + a) % 65521u; }
  put32(z, (b << 16) | a);
  return z;
}

/**
 * A hand-built APNG: the library's own writer emits whole-canvas frames only,
 * which leaves offsets, blend OVER and dispose-to-previous unexercised.  Each
 * frame here is a random rectangle of random RGBA with a random dispose and
 * blend, so a frame that is wrong shows in every frame after it.
 */
std::vector<uint8_t> build_apng(size_t frames, bool oriented) {
  // The oriented one is a single row: turned a quarter it becomes a single
  // column, whose rows are padded to 16 bytes, so the turned copy is four
  // times the canvas and is the decode's last and largest allocation.
  const uint32_t cw = oriented ? 64u : kSide;
  const uint32_t ch = oriented ? 1u : kSide;
  uint32_t seed = 777u;
  std::vector<uint8_t> f;
  const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
  f.insert(f.end(), sig, sig + 8);
  std::vector<uint8_t> b;
  put32(b, cw); put32(b, ch);
  b.push_back(8); b.push_back(6); b.push_back(0); b.push_back(0); b.push_back(0);
  chunk(f, "IHDR", b);
  if (oriented) {
    // Exif orientation 6 (turn a quarter clockwise to display), which every
    // decode applies to the raster before it returns it.
    chunk(f, "eXIf", { 'I', 'I', 42, 0, 8, 0, 0, 0, 1, 0, 0x12, 0x01, 3, 0,
                         1, 0, 0, 0, 6, 0, 0, 0, 0, 0, 0, 0 });
  }
  b.clear();
  put32(b, (uint32_t)frames); put32(b, 0);
  chunk(f, "acTL", b);
  uint32_t seq = 0;
  for (size_t k = 0; k < frames; ++k) {
    uint32_t x = 0, y = 0, w = cw, h = ch;
    if (k > 0) {
      w = 1 + next_rand(seed) % cw;
      h = 1 + next_rand(seed) % ch;
      x = next_rand(seed) % (cw - w + 1);
      y = next_rand(seed) % (ch - h + 1);
    }
    b.clear();
    put32(b, seq++); put32(b, w); put32(b, h); put32(b, x); put32(b, y);
    b.push_back(0); b.push_back(10); b.push_back(0); b.push_back(100);
    b.push_back((uint8_t)(next_rand(seed) % 3)); // dispose_op
    b.push_back((uint8_t)(next_rand(seed) % 2)); // blend_op
    chunk(f, "fcTL", b);
    std::vector<uint8_t> raw;
    const uint8_t alphas[4] = { 0, 90, 200, 255 };
    for (uint32_t r = 0; r < h; ++r) {
      raw.push_back(0);
      for (uint32_t c = 0; c < w; ++c) {
        raw.push_back((uint8_t)next_rand(seed));
        raw.push_back((uint8_t)next_rand(seed));
        raw.push_back((uint8_t)next_rand(seed));
        raw.push_back(alphas[next_rand(seed) % 4]);
      }
    }
    std::vector<uint8_t> z = zlib_stored(raw);
    if (k == 0) {
      chunk(f, "IDAT", z);
    }
    else {
      b.clear();
      put32(b, seq++);
      b.insert(b.end(), z.begin(), z.end());
      chunk(f, "fdAT", b);
    }
  }
  chunk(f, "IEND", {});
  return f;
}

/**
 * LZW for GIF without a compressor: every pixel a literal code, nine bits
 * wide, with a clear code before each 128 of them so that the table the
 * decoder builds never grows past nine-bit codes.
 */
std::vector<uint8_t> lzw_literals(
    const std::vector<uint8_t> & indices, bool end_code) {
  std::vector<uint8_t> out;
  uint32_t acc = 0;
  int nbits = 0;
  auto put = [&](uint32_t code) {
    acc |= code << nbits;
    nbits += 9;
    while (nbits >= 8) {
      out.push_back((uint8_t)acc);
      acc >>= 8;
      nbits -= 8;
    }
  };
  for (size_t i = 0; i < indices.size(); ++i) {
    if (i % 128 == 0) { put(256); } // clear
    put(indices[i]);
  }
  if (end_code) { put(257); } // end of information
  if (nbits > 0) { out.push_back((uint8_t)acc); }
  return out;
}

void le16(std::vector<uint8_t> & v, uint32_t x) {
  v.push_back((uint8_t)x);
  v.push_back((uint8_t)(x >> 8));
}

/**
 * A hand-built GIF: the library's writer turns every frame into whatever
 * makes the screen equal the picture it was given, so its frames do not
 * depend on the canvas a decode starts from, and a wrong starting canvas
 * would not show.  Here every frame after the first is a small patch over
 * what is there, some of its pixels the transparent index (the canvas shows
 * through), with a random disposal of the three, so a frame that is wrong
 * shows in the frames after it.  With @p recovering, every frame after the
 * first stops without its end code, which the decoder reports as a recovery,
 * so a decode of a later frame has recoveries to replay and to hand the
 * caller: one for each frame under it.
 */
std::vector<uint8_t> build_gif(size_t frames, bool recovering = false) {
  uint32_t seed = 4321u;
  std::vector<uint8_t> f = { 'G', 'I', 'F', '8', '9', 'a' };
  le16(f, kSide);
  le16(f, kSide);
  f.push_back(0xF7); // a global table of 256 entries
  f.push_back(0);    // background index
  f.push_back(0);    // aspect
  for (int i = 0; i < 256 * 3; ++i) { f.push_back((uint8_t)next_rand(seed)); }
  for (size_t k = 0; k < frames; ++k) {
    uint32_t x = 0, y = 0, w = kSide, h = kSide;
    if (k > 0) {
      w = 1 + next_rand(seed) % 6;
      h = 1 + next_rand(seed) % 6;
      x = next_rand(seed) % (kSide - w + 1);
      y = next_rand(seed) % (kSide - h + 1);
    }
    const uint8_t disposal = (uint8_t)(1 + next_rand(seed) % 3); // 1, 2, 3
    const uint8_t gce[8] = { 0x21, 0xF9, 4, (uint8_t)((disposal << 2) | 1),
                             10, 0, 0, 0 }; // transparent index 0
    f.insert(f.end(), gce, gce + 8);
    f.push_back(0x2C);
    le16(f, x);
    le16(f, y);
    le16(f, w);
    le16(f, h);
    f.push_back(0);
    std::vector<uint8_t> px;
    for (uint32_t i = 0; i < w * h; ++i) {
      const uint32_t r = next_rand(seed);
      px.push_back(k > 0 && r % 4 == 0 ? 0 : (uint8_t)(1 + r % 255));
    }
    f.push_back(8); // LZW minimum code size
    const std::vector<uint8_t> lzw = lzw_literals(px, !(recovering && k > 0));
    for (size_t off = 0; off < lzw.size(); off += 255) {
      const size_t n = std::min<size_t>(255, lzw.size() - off);
      f.push_back((uint8_t)n);
      f.insert(f.end(), lzw.begin() + off, lzw.begin() + off + n);
    }
    f.push_back(0);
  }
  f.push_back(0x3B);
  return f;
}

/**
 * An animation whose frames are each the previous canvas with a moving patch
 * of translucent pixels on it, so that blend, dispose and sub-rectangles all
 * change what a later frame looks like.
 */
std::vector<uint8_t> build_animation(const char * format, size_t frames,
    bool allow_previous, bool lossy, bool oriented = false) {
  if (!strcmp(format, "png")) {
    return build_apng(frames, oriented);
  }
  if (!strcmp(format, "gif")) {
    return build_gif(frames);
  }
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_create(&doc), GIMG_OK);
  EXPECT_EQ(gimg_doc_set_item_count(doc, frames), GIMG_OK);
  uint32_t seed = 12345u;
  std::vector<uint8_t> canvas((size_t)kSide * kSide * 4u);
  for (auto & b : canvas) { b = (uint8_t)next_rand(seed); }
  for (size_t k = 0; k < frames; ++k) {
    // A patch of a few pixels: position, size and alpha all vary.
    const uint32_t px = next_rand(seed) % (kSide - 4);
    const uint32_t py = next_rand(seed) % (kSide - 4);
    const uint8_t alphas[3] = { 0, 128, 255 };
    for (uint32_t y = py; y < py + 4; ++y) {
      for (uint32_t x = px; x < px + 4; ++x) {
        uint8_t * p = &canvas[((size_t)y * kSide + x) * 4u];
        p[0] = (uint8_t)next_rand(seed);
        p[1] = (uint8_t)next_rand(seed);
        p[2] = (uint8_t)next_rand(seed);
        p[3] = alphas[next_rand(seed) % 3];
      }
    }
    GIMG_Raster * r = nullptr;
    EXPECT_EQ(gimg_raster_create(kSide, kSide, &GIMG_PIXEL_RGBA8,
                  GIMG_RASTER_OWNED, nullptr, 0, &r),
        GIMG_OK);
    uint8_t * dst = static_cast<uint8_t *>(gimg_raster_pixels(r));
    const size_t stride = gimg_raster_stride_bytes(r);
    for (uint32_t y = 0; y < kSide; ++y) {
      memcpy(dst + y * stride, &canvas[(size_t)y * kSide * 4u], kSide * 4u);
    }
    GIMG_Item * item = gimg_doc_item(doc, k);
    EXPECT_EQ(GIMG_OK, gimg_item_set_raster(item, r));
    EXPECT_EQ(GIMG_OK, gimg_item_set_frame_delay(item, 40, 1000));
    const uint32_t d = next_rand(seed) % (allow_previous ? 3u : 2u);
    EXPECT_EQ(GIMG_OK, gimg_item_set_dispose_op(item,
        d == 0 ? GIMG_DISPOSE_NONE
               : d == 1 ? GIMG_DISPOSE_BACKGROUND : GIMG_DISPOSE_PREVIOUS));
  }
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  if (lossy) {
    opts.webp_lossless = GIMG_WEBP_COMPRESS_LOSSY;
  }
  opts.webp_effort = 1;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  const GIMG_Result saved = gimg_doc_save(doc, out, format, &opts, &report);
  EXPECT_EQ(saved, GIMG_OK) << format;
  const void * bytes = nullptr;
  size_t n = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &bytes, &n));
  std::vector<uint8_t> v;
  if (saved == GIMG_OK) {
    v.assign(static_cast<const uint8_t *>(bytes),
        static_cast<const uint8_t *>(bytes) + n);
  }
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
  return v;
}

std::vector<uint8_t> raster_bytes(GIMG_Raster * r) {
  const size_t w = gimg_raster_width(r);
  const size_t h = gimg_raster_height(r);
  const size_t bpp = gimg_raster_bytes_per_pixel(gimg_raster_format(r));
  const size_t stride = gimg_raster_stride_bytes(r);
  const uint8_t * px = static_cast<const uint8_t *>(gimg_raster_pixels(r));
  std::vector<uint8_t> v;
  for (size_t y = 0; y < h; ++y) {
    v.insert(v.end(), px + y * stride, px + y * stride + w * bpp);
  }
  return v;
}

/** One document loaded and decoded under a counting allocator. */
struct Walk {
  const char * codec_name;
  GIMG_Codec * codec;
  const GIMG_Allocator * saved;
  Failing counter;
  GIMG_Stream * in = nullptr;
  GIMG_Doc * doc = nullptr;
  long load_attempts = 0;

  Walk(const char * name, const std::vector<uint8_t> & bytes)
      : codec_name(name) {
    gimg_test::init(counter);
    codec = gimg_codec_by_name(name);
    saved = codec->allocator;
    codec->allocator = &counter.a;
    EXPECT_EQ(gimg_stream_create_memory(bytes.data(), bytes.size(), &in),
        GIMG_OK);
    EXPECT_EQ(gimg_doc_load(in, nullptr, nullptr, &doc), GIMG_OK);
    load_attempts = counter.attempts;
  }
  ~Walk() {
    // The document is freed through the allocator it was built with, so the
    // codec keeps the counter until the document is gone.
    gimg_doc_destroy(doc);
    gimg_stream_destroy(in);
    codec->allocator = saved;
  }
  size_t frames() const { return gimg_doc_item_count(doc); }
  /** Allocation calls made by decodes so far. */
  long cost() const { return counter.attempts - load_attempts; }
  std::vector<uint8_t> decode(size_t i, const GIMG_Decode_Options * o = nullptr) {
    GIMG_Raster * r = nullptr;
    EXPECT_EQ(gimg_item_decode(gimg_doc_item(doc, i), o, &r), GIMG_OK) << i;
    std::vector<uint8_t> v;
    if (r) {
      v = raster_bytes(r);
      gimg_raster_destroy(r);
    }
    return v;
  }
};

struct Case {
  const char * format;
  bool previous;
  bool lossy;
  const char * label;
  /** An Exif orientation the decode turns every frame by (APNG only): the
   * turn's copy is made in the decode's call after the cache has kept its
   * canvases, under the same cap. */
  bool oriented;
};

const Case kCases[] = {
  { "gif", true, false, "gif", false },
  { "png", true, false, "apng", false },
  { "png", true, false, "apng_oriented", true },
  { "webp", false, false, "webp_lossless", false },
  { "webp", false, true, "webp_lossy", false },
};

class AnimCost : public ::testing::TestWithParam<Case> {};

std::vector<size_t> order_of(const char * kind, size_t n) {
  std::vector<size_t> o;
  if (!strcmp(kind, "sequential")) {
    for (size_t i = 0; i < n; ++i) { o.push_back(i); }
  }
  else if (!strcmp(kind, "reverse")) {
    for (size_t i = n; i-- > 0;) { o.push_back(i); }
  }
  else if (!strcmp(kind, "random")) {
    uint32_t s = 99u;
    for (size_t i = 0; i < 3 * n; ++i) { o.push_back(next_rand(s) % n); }
  }
  else if (!strcmp(kind, "backward")) {
    // Steps of one to five frames back, starting over near the end when the
    // walk passes the start: a scrubber dragged backwards.
    uint32_t s = 7u;
    size_t i = n - 1;
    for (size_t step = 0; step < 3 * n; ++step) {
      o.push_back(i);
      const size_t back = 1 + next_rand(s) % 5;
      i = i >= back ? i - back : n - 1 - next_rand(s) % 3;
    }
  }
  else { // "loop": forward twice, then a stride, as a looping player does
    for (size_t pass = 0; pass < 2; ++pass) {
      for (size_t i = 0; i < n; ++i) { o.push_back(i); }
    }
    for (size_t i = 0; i < n; i += 3) { o.push_back(i); }
  }
  return o;
}

} // namespace

TEST_P(AnimCost, EveryOrderGivesTheColdDecode) {
  const Case c = GetParam();
  const size_t n = 24;
  const std::vector<uint8_t> bytes =
      build_animation(c.format, n, c.previous, c.lossy, c.oriented);
  ASSERT_FALSE(bytes.empty());
  std::vector<std::vector<uint8_t>> cold;
  for (size_t i = 0; i < n; ++i) {
    Walk fresh(c.format, bytes);
    ASSERT_EQ(fresh.frames(), n);
    cold.push_back(fresh.decode(i));
    ASSERT_FALSE(cold.back().empty());
  }
  for (const char * kind :
      { "sequential", "reverse", "random", "backward", "loop" }) {
    Walk w(c.format, bytes);
    for (size_t i : order_of(kind, n)) {
      EXPECT_EQ(w.decode(i), cold[i]) << c.label << " " << kind << " " << i;
    }
  }
}

TEST_P(AnimCost, WalkingTheFileIsLinear) {
  const Case c = GetParam();
  const size_t n = 48;
  const std::vector<uint8_t> bytes =
      build_animation(c.format, n, c.previous, c.lossy, c.oriented);
  ASSERT_FALSE(bytes.empty());

  long cold_last = 0;
  {
    Walk fresh(c.format, bytes);
    fresh.decode(n - 1);
    cold_last = fresh.cost();
  }
  Walk once(c.format, bytes);
  for (size_t i = 0; i < n; ++i) { once.decode(i); }
  const long one_pass = once.cost();
  // A second pass is a looping player's: it starts over at frame 0.
  for (size_t i = 0; i < n; ++i) { once.decode(i); }
  const long two_passes = once.cost();

  std::printf("[cost] %s frames=%zu cold_last=%ld walk=%ld two_walks=%ld\n",
      c.label, n, cold_last, one_pass, two_passes);
  // Cold last frame costs about n frame decodes; a quadratic walk about n/2
  // times that, a linear one about once.  Three leaves room for the cache's
  // own allocations and none for a quadratic.
  EXPECT_LE(one_pass, 3 * cold_last) << c.label;
  EXPECT_LE(two_passes, 6 * cold_last) << c.label;
}

TEST_P(AnimCost, CacheRespectsTheMemoryCap) {
  const Case c = GetParam();
  const size_t n = 12;
  const std::vector<uint8_t> bytes =
      build_animation(c.format, n, c.previous, c.lossy, c.oriented);
  ASSERT_FALSE(bytes.empty());
  GIMG_Limits limits = GIMG_LIMITS_INIT;
  limits.max_memory = 4u << 20; // every allocation here fits
  GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
  o.limits = &limits;
  Walk w(c.format, bytes);
  Walk ref(c.format, bytes);
  for (size_t i = 0; i < n; ++i) {
    EXPECT_EQ(w.decode(i, &o), ref.decode(i)) << i;
  }
  // A cap below the canvas refuses, as it always did, cached or not.
  limits.max_memory = 64;
  GIMG_Raster * r = nullptr;
  EXPECT_NE(gimg_item_decode(gimg_doc_item(w.doc, n - 1), &o, &r), GIMG_OK);
  if (r) { gimg_raster_destroy(r); }
}

namespace {

/** Every frame of @p bytes, each decoded from a document of its own. */
std::vector<std::vector<uint8_t>> cold_frames(
    const Case & c, const std::vector<uint8_t> & bytes, size_t n) {
  std::vector<std::vector<uint8_t>> cold;
  for (size_t i = 0; i < n; ++i) {
    Walk fresh(c.format, bytes);
    cold.push_back(fresh.decode(i));
  }
  return cold;
}

} // namespace

TEST_P(AnimCost, WalkingBackwardsCostsSqrtNFramesADecode) {
  const Case c = GetParam();
  const size_t n = 100;
  const size_t k = interval_for(n);
  const std::vector<uint8_t> bytes =
      build_animation(c.format, n, c.previous, c.lossy, c.oriented);
  ASSERT_FALSE(bytes.empty());
  long cold_last = 0;
  {
    Walk fresh(c.format, bytes);
    fresh.decode(n - 1);
    cold_last = fresh.cost();
  }
  // Reverse: the first decode is the cold one and leaves the checkpoints; each
  // after it draws from the checkpoint at or below its frame.
  Walk rev(c.format, bytes);
  long first = 0;
  long step_max = 0;
  for (size_t i = n; i-- > 0;) {
    const long before = rev.cost();
    rev.decode(i);
    const long step = rev.cost() - before;
    if (i == n - 1) {
      first = step;
    }
    else {
      step_max = std::max(step_max, step);
    }
  }
  const long reverse = rev.cost();
  // Backward random: steps of one to five frames back, wrapping at the start.
  Walk back(c.format, bytes);
  const std::vector<size_t> order = order_of("backward", n);
  long back_first = 0;
  for (size_t j = 0; j < order.size(); ++j) {
    back.decode(order[j]);
    if (j == 0) {
      back_first = back.cost();
    }
  }
  const long backward = back.cost();
  std::printf("[cost] %s frames=%zu k=%zu cold_last=%ld reverse=%ld "
      "(first=%ld, most after=%ld) backward=%ld over %zu decodes\n",
      c.label, n, k, cold_last, reverse, first, step_max, backward,
      order.size());
  // A decode that draws j frames costs about j/n of cold_last, plus a few
  // calls of its own (its raster, its diagnostics, a checkpoint's copy).  With
  // checkpoints every k frames no decode after the first draws more than k,
  // so each costs at most about k/n of cold_last; twice that and 32 calls is
  // the bound.  Replayed from frame 0 instead, frame i costs i/n of it, and
  // the decodes just under the end cost all of it.
  const long per_decode = 2 * (long)(k + 1) * cold_last / (long)n + 32;
  EXPECT_LE(step_max, per_decode) << c.label;
  // So the whole reverse walk is the first decode plus at most n of those:
  // about (k/2 + 1) times cold_last (6.5 for n = 100) where replaying from
  // the start is n/2 times it (50).
  EXPECT_LE(reverse, first + (long)n * per_decode) << c.label;
  EXPECT_LE(reverse, (long)(k + 2) * cold_last) << c.label;
  EXPECT_LE(backward, back_first + (long)order.size() * per_decode) << c.label;
}

TEST_P(AnimCost, ACapAtTheColdDecodesFloorStillDecodesEveryOrder) {
  const Case c = GetParam();
  const size_t n = 48;
  const std::vector<uint8_t> bytes =
      build_animation(c.format, n, c.previous, c.lossy, c.oriented);
  ASSERT_FALSE(bytes.empty());
  const std::vector<std::vector<uint8_t>> cold = cold_frames(c, bytes, n);
  // The smallest max_memory a cold decode of the last frame succeeds under,
  // found by asking the cap.  At it the decode's own working set fills the
  // cap, so a checkpoint either finds no room or is what an allocation after
  // it is refused for; the decode must succeed all the same, because a
  // checkpoint may only ever cost speed.
  auto decodes_under = [&](size_t cap, bool checkpoints, uint8_t mode) {
    GIMG_Limits limits = GIMG_LIMITS_INIT;
    limits.max_memory = cap;
    GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
    o.limits = &limits;
    o.anim_backward = mode;
    // A list of the caller's, which a decode fills inside the same cap
    // after the frames are drawn (these fixtures recover from nothing; see
    // AnimRecoveries for one that does).
    GIMG_Diagnostics list = GIMG_DIAGNOSTICS_INIT;
    o.diagnostics = &list;
    Walk w(c.format, bytes);
    if (!w.doc) {
      ADD_FAILURE() << c.label << ": the fixture does not load";
      return false;
    }
#ifdef GIMG_TEST_CHECKPOINTS
    if (!checkpoints) {
      // The same document with its cache turned off (a one-frame document
      // has none): what the decode needs when it can keep nothing.
      gimg_anim_cache_of(w.doc)->frame_count = 1;
    }
#else
    (void)checkpoints;
#endif
    GIMG_Raster * r = nullptr;
    const GIMG_Result res =
        gimg_item_decode(gimg_doc_item(w.doc, n - 1), &o, &r);
    bool same = false;
    if (r) {
      same = raster_bytes(r) == cold[n - 1];
      gimg_raster_destroy(r);
    }
    EXPECT_TRUE(res == GIMG_OK || res == GIMG_ERR_LIMIT) << cap << " " << res;
    EXPECT_TRUE(res != GIMG_OK || same) << cap;
    gimg_diagnostics_destroy(&list);
    return res == GIMG_OK;
  };
  auto floor_of = [&](bool checkpoints, uint8_t mode) {
    size_t lo = 1;
    size_t hi = (size_t)64 << 20;
    EXPECT_TRUE(decodes_under(hi, checkpoints, mode));
    while (lo < hi) {
      const size_t mid = lo + (hi - lo) / 2;
      if (decodes_under(mid, checkpoints, mode)) {
        hi = mid;
      }
      else {
        lo = mid + 1;
      }
    }
    return lo;
  };
  // Under either way of serving a backward step: the window's canvases are
  // as optional as the checkpoints.
  for (const uint8_t mode : {(uint8_t)GIMG_ANIM_BACKWARD_BOUNDED,
           (uint8_t)GIMG_ANIM_BACKWARD_WINDOW}) {
  const char * mode_name =
      mode == GIMG_ANIM_BACKWARD_WINDOW ? "window" : "bounded";
  const size_t floor = floor_of(true, mode);
  std::printf("[cap] %s %s frames=%zu cold decode of the last frame needs "
      "max_memory=%zu\n", c.label, mode_name, n, floor);
#ifdef GIMG_TEST_CHECKPOINTS
  // The cache costs the decode nothing it needs: the floor is the floor of
  // the same decode with no cache at all.  A checkpoint that made an
  // allocation after it fail without the decode being made again would raise
  // it, and so would canvases that left the orientation's turn no room.
  const size_t plain = floor_of(false, mode);
  std::printf("[cap] %s %s without the cache: max_memory=%zu\n", c.label,
      mode_name, plain);
  EXPECT_EQ(floor, plain) << c.label << " " << mode_name;
#endif
  // At the floor, and at caps a little and a lot above it where some
  // checkpoints fit and others do not: every order gives the cold decode.
  // Each of these decodes needs at most what the cold decode of the last
  // frame does (no more frames, the same canvases), whatever the cache holds.
  for (const size_t cap : { floor, floor + floor / 4, 2 * floor, 8 * floor }) {
    GIMG_Limits limits = GIMG_LIMITS_INIT;
    limits.max_memory = cap;
    GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
    o.limits = &limits;
    o.anim_backward = mode;
    for (const char * kind : { "reverse", "backward", "random" }) {
      Walk w(c.format, bytes);
      for (size_t i : order_of(kind, n)) {
        EXPECT_EQ(w.decode(i, &o), cold[i]) << c.label << " " << mode_name
            << " cap " << cap << " " << kind << " " << i;
      }
#ifdef GIMG_TEST_CHECKPOINTS
      size_t kept = 0, held = 0, head = 0, win = 0, win_held = 0;
      gimg_anim_cache_stats(gimg_anim_cache_of(w.doc), &kept, &held, &head);
      gimg_anim_cache_window_stats(gimg_anim_cache_of(w.doc), &win, &win_held);
      std::printf("[cap] %s %s max_memory=%zu %s: %zu of %zu checkpoints "
          "kept, %zu bytes; window %zu, %zu bytes\n", c.label, mode_name,
          cap, kind, kept, (n - 1) / interval_for(n), held, win, win_held);
      // The checkpoints and the window never hold more than a quarter of
      // the cap, and the window at most k - 1 canvases.
      EXPECT_LE(held + win_held, cap / 4) << c.label << " " << kind;
      EXPECT_LE(win, interval_for(n) - 1) << c.label << " " << kind;
      if (mode == GIMG_ANIM_BACKWARD_BOUNDED) {
        EXPECT_EQ(win, 0u) << c.label << " " << kind;
      }
      if (cap == 8 * floor) {
        // With room, a walk that is not forward keeps them.
        EXPECT_GT(kept, 0u) << c.label << " " << kind;
      }
#endif
    }
  }
  }
}


namespace {

/** Decode options asking for backward mode @p mode and share @p keep, under
 * @p limits (or none). */
GIMG_Decode_Options anim_options(
    uint8_t mode, uint8_t keep, const GIMG_Limits * limits = nullptr) {
  GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
  o.limits = limits;
  o.anim_backward = mode;
  o.anim_keep = keep;
  return o;
}

} // namespace

/** The window gives the pixels a cold decode gives, in every order, and so
 * does a walk that changes between the two modes as it goes. */
TEST_P(AnimCost, TheWindowGivesTheColdDecodeInEveryOrder) {
  const Case c = GetParam();
  const size_t n = 24;
  const std::vector<uint8_t> bytes =
      build_animation(c.format, n, c.previous, c.lossy, c.oriented);
  ASSERT_FALSE(bytes.empty());
  const std::vector<std::vector<uint8_t>> cold = cold_frames(c, bytes, n);
  const GIMG_Decode_Options window =
      anim_options(GIMG_ANIM_BACKWARD_WINDOW, GIMG_ANIM_KEEP_DEFAULT);
  const GIMG_Decode_Options bounded =
      anim_options(GIMG_ANIM_BACKWARD_BOUNDED, GIMG_ANIM_KEEP_DEFAULT);
  for (const char * kind :
      { "sequential", "reverse", "random", "backward", "loop" }) {
    Walk w(c.format, bytes);
    Walk mixed(c.format, bytes);
    size_t step = 0;
    for (size_t i : order_of(kind, n)) {
      EXPECT_EQ(w.decode(i, &window), cold[i])
          << c.label << " window " << kind << " " << i;
      EXPECT_EQ(mixed.decode(i, step++ % 3 == 0 ? &bounded : &window), cold[i])
          << c.label << " mixed " << kind << " " << i;
#ifdef GIMG_TEST_CHECKPOINTS
      // The window serves the stretch between checkpoints the last decode's
      // frame is in, and holds nothing of another.
      const gimg_anim_cache_t * cache = gimg_anim_cache_of(w.doc);
      const size_t k = interval_for(n);
      for (size_t e = 0; e < cache->window_count; e++) {
        const size_t next = cache->window[e].next;
        if (next) {
          EXPECT_EQ(next / k, i / k) << c.label << " " << kind << " after " << i;
          EXPECT_EQ(next, i / k * k + e + 1) << c.label << " " << kind;
        }
      }
#endif
    }
  }
}

/** A reverse walk under the window draws about 2N frames, against about
 * N(k+1)/2 bounded: each decode after one that draws up from a checkpoint
 * finds the input to its frame in the window and draws one frame. */
TEST_P(AnimCost, AReverseWalkWithTheWindowIsLinear) {
  const Case c = GetParam();
  const size_t n = 400;
  const size_t k = interval_for(n);
  const std::vector<uint8_t> bytes =
      build_animation(c.format, n, c.previous, c.lossy, c.oriented);
  ASSERT_FALSE(bytes.empty());
  long forward = 0;
  {
    // A forward walk draws one frame a decode: the cost of drawing every
    // frame once, with each decode's own calls.
    Walk fwd(c.format, bytes);
    for (size_t i = 0; i < n; ++i) {
      fwd.decode(i);
    }
    forward = fwd.cost();
  }
  auto reverse_walk = [&](uint8_t mode, long * first, long * most) {
    const GIMG_Decode_Options o = anim_options(mode, GIMG_ANIM_KEEP_DEFAULT);
    Walk rev(c.format, bytes);
    *most = 0;
    for (size_t i = n; i-- > 0;) {
      const long before = rev.cost();
      rev.decode(i, &o);
      const long step = rev.cost() - before;
      if (i == n - 1) {
        *first = step;
      }
      else {
        *most = std::max(*most, step);
      }
    }
    return rev.cost();
  };
  long first_b = 0, most_b = 0, first_w = 0, most_w = 0;
  const long bounded = reverse_walk(GIMG_ANIM_BACKWARD_BOUNDED, &first_b,
      &most_b);
  const long window = reverse_walk(GIMG_ANIM_BACKWARD_WINDOW, &first_w,
      &most_w);
  std::printf("[cost] %s frames=%zu k=%zu forward=%ld reverse bounded=%ld "
      "(first=%ld, most after=%ld) window=%ld (first=%ld, most after=%ld)\n",
      c.label, n, k, forward, bounded, first_b, most_b, window, first_w,
      most_w);
  // The first decode is the cold one under either mode.  After it, the window
  // walk draws each frame about twice - once filling the window from the
  // checkpoint below, once to return it - and keeps a copy of each: three
  // forward walks bound it, where the bounded walk costs about (k+1)/2 of
  // them (10.5 for 400 frames).
  EXPECT_LE(window, first_w + 3 * forward) << c.label;
  EXPECT_LT(2 * window, bounded) << c.label;
  // No decode under the window draws more than a bounded one does.
  EXPECT_LE(most_w, most_b + most_b / 4) << c.label;
}

#ifdef GIMG_TEST_CHECKPOINTS
/** The ceiling is the caller's share of max_memory: a quarter by default
 * (exactly the old max_memory / 4), any percentage from 1 to 100, or nothing;
 * what is kept never passes it, more room keeps more, and the pixels do not
 * change. */
TEST_P(AnimCost, TheKeptShareIsTheCallersCeiling) {
  const Case c = GetParam();
  const size_t n = 48;
  const std::vector<uint8_t> bytes =
      build_animation(c.format, n, c.previous, c.lossy, c.oriented);
  ASSERT_FALSE(bytes.empty());
  const std::vector<std::vector<uint8_t>> cold = cold_frames(c, bytes, n);
  // The share's arithmetic, at the edges.
  for (const size_t m : {(size_t)0, (size_t)1, (size_t)3, (size_t)4,
           (size_t)99, (size_t)101, (size_t)1 << 20, (size_t)12345679,
           GIMG_DEFAULT_MAX_MEMORY, GIMG_LIMIT_NONE - 1}) {
    EXPECT_EQ(gimg_anim_keep_cap(m, GIMG_ANIM_KEEP_DEFAULT), m / 4) << m;
    EXPECT_EQ(gimg_anim_keep_cap(m, 100u), m) << m;
    EXPECT_EQ(gimg_anim_keep_cap(m, 50u), m / 2) << m;
    EXPECT_EQ(gimg_anim_keep_cap(m, GIMG_ANIM_KEEP_NONE), 0u) << m;
  }
  EXPECT_EQ(gimg_anim_keep_cap(GIMG_LIMIT_NONE, 1u), GIMG_LIMIT_NONE);
  EXPECT_EQ(gimg_anim_keep_cap(GIMG_LIMIT_NONE, GIMG_ANIM_KEEP_NONE), 0u);
  EXPECT_EQ(gimg_anim_keep_cap(1000u, 1u), 10u);
  EXPECT_EQ(gimg_anim_keep_cap(1099u, 1u), 10u);
  EXPECT_EQ(gimg_anim_keep_cap(GIMG_LIMIT_NONE - 1, 100u), GIMG_LIMIT_NONE - 1);

  // A cap with room for a few checkpoints at a quarter and for more at a
  // half: the canvas is 16 x 16 RGBA, 1024 bytes, and every format here
  // decodes under 64 KiB.
  const size_t canvas = kSide * kSide * 4u;
  GIMG_Limits limits = GIMG_LIMITS_INIT;
  limits.max_memory = (size_t)64 << 10;
  size_t prev_kept = 0;
  long none_cost = 0, default_cost = 0;
  for (const uint8_t keep : {(uint8_t)GIMG_ANIM_KEEP_NONE, (uint8_t)1u,
           (uint8_t)GIMG_ANIM_KEEP_DEFAULT, (uint8_t)50u, (uint8_t)100u}) {
    for (const uint8_t mode : {(uint8_t)GIMG_ANIM_BACKWARD_BOUNDED,
             (uint8_t)GIMG_ANIM_BACKWARD_WINDOW}) {
      const GIMG_Decode_Options o = anim_options(mode, keep, &limits);
      const size_t share = gimg_anim_keep_cap(limits.max_memory, keep);
      Walk w(c.format, bytes);
      size_t most = 0, most_win = 0;
      for (size_t i : order_of("reverse", n)) {
        EXPECT_EQ(w.decode(i, &o), cold[i])
            << c.label << " keep " << (unsigned)keep << " " << i;
        size_t kept = 0, held = 0, head = 0, win = 0, win_held = 0;
        gimg_anim_cache_stats(gimg_anim_cache_of(w.doc), &kept, &held, &head);
        gimg_anim_cache_window_stats(
            gimg_anim_cache_of(w.doc), &win, &win_held);
        EXPECT_LE(held + win_held, share)
            << c.label << " keep " << (unsigned)keep << " after " << i;
        most = std::max(most, kept);
        most_win = std::max(most_win, win);
      }
      std::printf("[keep] %s keep=%u %s share=%zu: at most %zu checkpoints, "
          "%zu window entries; cost %ld\n", c.label, (unsigned)keep,
          mode == GIMG_ANIM_BACKWARD_WINDOW ? "window" : "bounded", share,
          most, most_win, w.cost());
      if (keep == GIMG_ANIM_KEEP_NONE) {
        EXPECT_EQ(most, 0u) << c.label;
        EXPECT_EQ(most_win, 0u) << c.label;
        if (mode == GIMG_ANIM_BACKWARD_BOUNDED) {
          none_cost = w.cost();
        }
      }
      else if (mode == GIMG_ANIM_BACKWARD_BOUNDED) {
        // More room keeps at least as much.
        EXPECT_GE(most, prev_kept) << c.label << " keep " << (unsigned)keep;
        prev_kept = most;
        if (keep == GIMG_ANIM_KEEP_DEFAULT) {
          default_cost = w.cost();
          // A quarter of 64 KiB holds every checkpoint of 48 frames here.
          EXPECT_EQ(most, (n - 1) / interval_for(n)) << c.label;
        }
        if (keep == 1u) {
          // 1% of 64 KiB is 655 bytes: less than one 16 x 16 canvas, and two
          // of the one-row APNG's 64 x 1. Fewer than all of them either way.
          EXPECT_LT(share, canvas);
          EXPECT_LT(most, (n - 1) / interval_for(n)) << c.label;
        }
      }
    }
  }
  // Keeping nothing costs time and only time.
  EXPECT_GT(none_cost, default_cost) << c.label;
}
#endif

namespace {

/** A diagnostic list as text, every field, in order. */
std::vector<std::string> diag_lines(const GIMG_Diagnostics & d) {
  std::vector<std::string> v;
  for (size_t i = 0; i < d.count; ++i) {
    const GIMG_Diagnostic & e = d.items[i];
    char buf[512];
    std::snprintf(buf, sizeof(buf), "%s item=%u part=%u off=%zu id=%u sev=%d %s",
        e.codec_name ? e.codec_name : "-", e.item_index, e.part_index,
        e.offset, e.chunk_or_tag_id, (int)e.severity,
        e.recommended_action ? e.recommended_action : "-");
    v.push_back(buf);
  }
  return v;
}

/** Decode frame @p i of @p doc with @p o and a list of its own; the pixels,
 * and the list as text. */
std::pair<std::vector<uint8_t>, std::vector<std::string>> decode_reporting(
    GIMG_Doc * doc, size_t i, GIMG_Decode_Options o, GIMG_Result * out = nullptr) {
  GIMG_Diagnostics list = GIMG_DIAGNOSTICS_INIT;
  o.diagnostics = &list;
  GIMG_Raster * r = nullptr;
  const GIMG_Result res = gimg_item_decode(gimg_doc_item(doc, i), &o, &r);
  if (out) {
    *out = res;
  }
  else {
    EXPECT_EQ(res, GIMG_OK) << i;
  }
  std::vector<uint8_t> px;
  if (r) {
    px = raster_bytes(r);
    gimg_raster_destroy(r);
  }
  std::vector<std::string> lines = diag_lines(list);
  gimg_diagnostics_destroy(&list);
  return { px, lines };
}

} // namespace

TEST(AnimRecoveries, EveryOrderReportsWhatAColdDecodeReports) {
  // Every frame after the first recovers, so a decode of frame i reports i
  // recoveries, those of the frames under a checkpoint from the cache's log
  // and the rest as it draws them.  The pixels and the list, every field in
  // order, must be what a decode from nothing gives.
  const size_t n = 48;
  const std::vector<uint8_t> bytes = build_gif(n, true);
  std::vector<std::pair<std::vector<uint8_t>, std::vector<std::string>>> cold;
  for (size_t i = 0; i < n; ++i) {
    Walk fresh("gif", bytes);
    cold.push_back(decode_reporting(fresh.doc, i, GIMG_DECODE_OPTIONS_INIT));
    ASSERT_EQ(cold.back().second.size(), i) << i;
  }
  for (const char * kind : { "reverse", "backward", "random", "loop" }) {
    Walk w("gif", bytes);
    for (size_t i : order_of(kind, n)) {
      EXPECT_EQ(decode_reporting(w.doc, i, GIMG_DECODE_OPTIONS_INIT), cold[i])
          << kind << " " << i;
    }
  }
  // Under strict, the first recovery under the frame refuses it, from a
  // checkpoint as from nothing.
  GIMG_Decode_Options strict = GIMG_DECODE_OPTIONS_INIT;
  strict.strict = 1;
  Walk w("gif", bytes);
  w.decode(n - 1);
  for (size_t i = n - 1; i-- > 1;) {
    GIMG_Result res = GIMG_OK;
    const auto got = decode_reporting(w.doc, i, strict, &res);
    EXPECT_EQ(res, GIMG_ERR_CORRUPT) << i;
    EXPECT_TRUE(got.first.empty()) << i;
    ASSERT_EQ(got.second.size(), 1u) << i;
  }
}

TEST(AnimRecoveries, ACapAtTheFloorStillFillsTheCallersList) {
  // A decode of the last frame hands the caller 47 recoveries after the
  // frames are drawn, so filling the caller's list is the decode's last and
  // largest need: checkpoints the frames took with room to spare could leave
  // it none.  The floor must be the floor with no cache.
  const size_t n = 48;
  const std::vector<uint8_t> bytes = build_gif(n, true);
  std::vector<uint8_t> cold;
  {
    Walk fresh("gif", bytes);
    cold = fresh.decode(n - 1);
  }
  auto decodes_under = [&](size_t cap, bool cache) {
    GIMG_Limits limits = GIMG_LIMITS_INIT;
    limits.max_memory = cap;
    GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
    o.limits = &limits;
    Walk w("gif", bytes);
    if (!w.doc) {
      ADD_FAILURE() << "the fixture does not load";
      return false;
    }
#ifdef GIMG_TEST_CHECKPOINTS
    if (!cache) {
      gimg_anim_cache_of(w.doc)->frame_count = 1;
    }
#else
    (void)cache;
#endif
    GIMG_Result res = GIMG_OK;
    const auto got = decode_reporting(w.doc, n - 1, o, &res);
    EXPECT_TRUE(res == GIMG_OK || res == GIMG_ERR_LIMIT) << cap << " " << res;
    if (res == GIMG_OK) {
      EXPECT_EQ(got.first, cold) << cap;
      EXPECT_EQ(got.second.size(), n - 1) << cap;
    }
    return res == GIMG_OK;
  };
  auto floor_of = [&](bool cache) {
    size_t lo = 1;
    size_t hi = (size_t)64 << 20;
    EXPECT_TRUE(decodes_under(hi, cache));
    while (lo < hi) {
      const size_t mid = lo + (hi - lo) / 2;
      if (decodes_under(mid, cache)) {
        hi = mid;
      }
      else {
        lo = mid + 1;
      }
    }
    return lo;
  };
  const size_t floor = floor_of(true);
  std::printf("[cap] gif, every frame recovering: max_memory=%zu\n", floor);
#ifdef GIMG_TEST_CHECKPOINTS
  const size_t plain = floor_of(false);
  std::printf("[cap] gif, every frame recovering, without the cache: "
      "max_memory=%zu\n", plain);
  EXPECT_EQ(floor, plain);
#endif
}

#ifdef GIMG_TEST_CHECKPOINTS

TEST_P(AnimCost, CheckpointsAreFewerThanSqrtNAndHoldOnlyCanvases) {
  const Case c = GetParam();
  const size_t n = 100;
  const size_t k = interval_for(n);
  const std::vector<uint8_t> bytes =
      build_animation(c.format, n, c.previous, c.lossy, c.oriented);
  ASSERT_FALSE(bytes.empty());
  // A forward walk draws one frame a decode and passes through no checkpoint's
  // frame: a player pays nothing for them.
  {
    Walk fwd(c.format, bytes);
    for (size_t i = 0; i < n; ++i) { fwd.decode(i); }
    size_t kept = 1, held = 1, head = 0;
    gimg_anim_cache_stats(gimg_anim_cache_of(fwd.doc), &kept, &held, &head);
    EXPECT_EQ(kept, 0u) << c.label;
    EXPECT_EQ(held, 0u) << c.label;
    EXPECT_EQ(head, n) << c.label;
  }
  Walk w(c.format, bytes);
  w.decode(n - 1);
  gimg_anim_cache_t * cache = gimg_anim_cache_of(w.doc);
  ASSERT_NE(cache, nullptr);
  ASSERT_GT(cache->slot_count, 0u);
  // The cache's canvas, which for the oriented APNG is the file's row and
  // not the turned raster a decode returns.
  const size_t canvas = cache->slots[0].canvas_bytes;
  size_t kept = 0, held = 0, head = 0;
  gimg_anim_cache_stats(cache, &kept, &held, &head);
  std::printf("[mem] %s frames=%zu k=%zu checkpoints=%zu held=%zu canvas=%zu\n",
      c.label, n, k, kept, held, canvas);
  // One for each of frames k, 2k, ... below n, and below sqrt(n) in number.
  EXPECT_EQ(kept, (n - 1) / k) << c.label;
  EXPECT_LT(kept * kept, n) << c.label;
  // Each is a canvas, and for APNG at most the saved rectangle beside it;
  // these files' lossy WebP frames are key frames, which need no VP8 state.
  const size_t per = !strcmp(c.format, "png") ? 2 * canvas : canvas;
  EXPECT_GE(held, kept * canvas) << c.label;
  EXPECT_LE(held, kept * per) << c.label;
  // The rest of a walk adds none: every checkpoint there is was taken.
  for (size_t i = n; i-- > 0;) { w.decode(i); }
  size_t kept2 = 0, held2 = 0;
  gimg_anim_cache_stats(gimg_anim_cache_of(w.doc), &kept2, &held2, nullptr);
  EXPECT_EQ(kept2, kept) << c.label;
  EXPECT_EQ(held2, held) << c.label;
}

TEST_P(AnimCost, AWrongCheckpointIsCaughtByTheByteComparison) {
  // The control for every byte comparison above: checkpoints restored with
  // each other's canvases (each frame then starts k frames off) must give
  // pixels that differ.  A one-frame shift is not enough: a frame that
  // disposes to what was under it leaves the input to the next frame what it
  // was, and such a shift could pass unseen.
  const Case c = GetParam();
  const size_t n = 24;
  const size_t k = interval_for(n);
  const std::vector<uint8_t> bytes =
      build_animation(c.format, n, c.previous, c.lossy, c.oriented);
  ASSERT_FALSE(bytes.empty());
  const std::vector<std::vector<uint8_t>> cold = cold_frames(c, bytes, n);
  Walk w(c.format, bytes);
  w.decode(n - 1);
  gimg_anim_cache_t * cache = gimg_anim_cache_of(w.doc);
  ASSERT_NE(cache, nullptr);
  ASSERT_EQ(cache->interval, k);
  ASSERT_GE(cache->slot_count, 2u);
  size_t right = 0;
  for (size_t i = k; i < n - 1; ++i) {
    right += w.decode(i) == cold[i];
  }
  EXPECT_EQ(right, n - 1 - k) << c.label << ": untouched, every frame agrees";
  for (size_t j = 0; j < cache->slot_count; ++j) {
    ASSERT_EQ(cache->slots[j].next, (j + 1) * k);
  }
  // Each checkpoint takes the next one's canvas, the last the first's.
  unsigned char * first = cache->slots[0].canvas;
  for (size_t j = 0; j + 1 < cache->slot_count; ++j) {
    cache->slots[j].canvas = cache->slots[j + 1].canvas;
  }
  cache->slots[cache->slot_count - 1].canvas = first;
  size_t wrong = 0;
  for (size_t i = k; i < n - 1; ++i) {
    wrong += w.decode(i) != cold[i];
  }
  std::printf("[planted] %s: %zu of %zu frames differ from the cold decode\n",
      c.label, wrong, n - 1 - k);
  // Not every frame: a frame that covers what differs (or, in a GIF, a
  // disposal that clears it) can land on the right pixels from the wrong
  // start.  A quarter of them is far above what a correct restore gives,
  // which is none.
  EXPECT_GE(wrong, (n - 1 - k) / 4) << c.label;
  EXPECT_GT(wrong, 0u) << c.label;
}

#endif // GIMG_TEST_CHECKPOINTS

INSTANTIATE_TEST_SUITE_P(Formats, AnimCost, ::testing::ValuesIn(kCases),
    [](const ::testing::TestParamInfo<Case> & i) {
      return std::string(i.param.label);
    });

int main(int argc, char ** argv) {
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
