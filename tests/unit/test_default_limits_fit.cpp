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
 * The two default limits agree with each other.
 *
 * GIMG_DEFAULT_MAX_DECODED_PIXELS says how large a picture a caller who sets
 * nothing will decode, and GIMG_DEFAULT_MAX_MEMORY how many bytes the call
 * may hold at once. If some picture under the first needed more than the
 * second, the pixel default would be a promise the memory default breaks: a
 * file the documentation says decodes would come back GIMG_ERR_LIMIT, and
 * only for some formats and some shapes. Until this file existed it did: the
 * pixel default was 2^28, and a square 16-bit PNG of that many pixels needs
 * four gibibytes to decode, a progressive JPEG three. This file holds every
 * main load and decode path of every codec to the rule that it does not.
 *
 * Nothing here allocates anything near the defaults. Each path's peak - the
 * smallest max_memory its load, and its decode, succeed under, found by
 * asking the cap itself, so that a codec refusing on an estimate before it
 * allocates (the JPEG loader) is measured by what it refuses - is taken at
 * seven sizes from 2^16 to 2^18 pixels in three shapes: square, and the
 * widest and the tallest the format allows at the pixel cap (one row and one
 * column for PNG, TIFF and BMP, whose rasters are padded to 16 bytes a row,
 * so that a column of RGBA8 pixels costs 16 bytes a pixel in its raster
 * alone). The bound for the path is its largest peak per pixel over the
 * larger sizes, fixed costs included, times a margin of 2^(1/3) where the
 * peak grows in steps (a buffer that doubles), and it has to fit the memory
 * default at the pixel default.
 *
 * The table in paths() states, for each path, the bytes per pixel the bound
 * may not exceed and where they go, so a change that grows a working set
 * fails here, and says which path, before it is a file that stops decoding.
 * Every ceiling in the table fits the memory default at the pixel default
 * too, so the table cannot be raised past what the defaults promise.
 *
 * Outside the rule, and said so where the defaults are documented: a JPEG
 * frame of five or more components (its working set grows with the count,
 * and its loader refuses one past max_memory), and what a load holds of a
 * file larger than its picture (frames of an animation, pages of a TIFF,
 * tiles that are mostly padding: a load holds the file's coded data).
 *
 * GIMG_TEST_MEM_REPORT=1 prints every measurement.
 */

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/registry.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <string>
#include <thread>
#include <vector>

#include "../../src/codec/codec_internal.h"
// The CCITT tables are C, and their header does not say so for C++.
extern "C" {
#include "../../src/codec/shared/ccitt.h"
}

namespace {

using Bytes = std::vector<uint8_t>;

/** An allocator that knows the size of every live block and the high-water
 * mark of their sum. */
struct Track {
  GIMG_Allocator a{};
  size_t live = 0;
  size_t peak = 0;
  static constexpr size_t kHead = 16;

  static void * m(void * ctx, size_t n) {
    Track * t = static_cast<Track *>(ctx);
    uint8_t * p = static_cast<uint8_t *>(std::malloc(n + kHead));
    if (!p) {
      return nullptr;
    }
    std::memcpy(p, &n, sizeof(n));
    t->live += n;
    if (t->live > t->peak) {
      t->peak = t->live;
    }
    return p + kHead;
  }
  static void * c(void * ctx, size_t n, size_t sz) {
    if (sz != 0 && n > SIZE_MAX / sz) {
      return nullptr;
    }
    void * p = m(ctx, n * sz);
    if (p) {
      std::memset(p, 0, n * sz);
    }
    return p;
  }
  static void f(void * ctx, void * p) {
    if (!p) {
      return;
    }
    Track * t = static_cast<Track *>(ctx);
    uint8_t * base = static_cast<uint8_t *>(p) - kHead;
    size_t n;
    std::memcpy(&n, base, sizeof(n));
    t->live -= n;
    std::free(base);
  }
  static void * r(void * ctx, void * p, size_t n) {
    if (!p) {
      return m(ctx, n);
    }
    Track * t = static_cast<Track *>(ctx);
    uint8_t * base = static_cast<uint8_t *>(p) - kHead;
    size_t old;
    std::memcpy(&old, base, sizeof(old));
    uint8_t * q = static_cast<uint8_t *>(std::realloc(base, n + kHead));
    if (!q) {
      return nullptr;
    }
    std::memcpy(q, &n, sizeof(n));
    t->live = t->live - old + n;
    if (t->live > t->peak) {
      t->peak = t->live;
    }
    return q + kHead;
  }
  Track() {
    a.ctx = this;
    a.malloc_fn = m;
    a.calloc_fn = c;
    a.realloc_fn = r;
    a.free_fn = f;
  }
};

/** Swaps a tracker into one codec for the life of the object. */
struct Installed {
  GIMG_Codec * codec;
  const GIMG_Allocator * saved;
  Installed(const char * name, Track & t) : codec(gimg_codec_by_name(name)) {
    saved = codec ? codec->allocator : nullptr;
    if (codec) {
      codec->allocator = &t.a;
    }
  }
  ~Installed() {
    if (codec) {
      codec->allocator = saved;
    }
  }
};

// ---------------------------------------------------------------------------
// Pictures and files
// ---------------------------------------------------------------------------

/** What a test picture looks like: content decides how well it compresses,
 * and so how large the file and the decoder's working set are. */
enum class Content {
  kNoise,      ///< Opaque, every sample noisy: compresses as badly as it can.
  kNoiseAlpha, ///< The same with a noisy alpha channel.
  kPalette,    ///< 200 colours, any pixel any of them: an indexed picture.
  kRuns,       ///< 200 colours in runs, which RLE8 is chosen for.
};

struct Rng {
  uint32_t s;
  explicit Rng(uint32_t seed) : s(seed) {
  }
  uint32_t next() {
    s = s * 1664525u + 1013904223u;
    return s >> 8;
  }
};

/** RGBA8 samples for a @p w x @p h picture. */
Bytes rgba8(uint32_t w, uint32_t h, Content content) {
  Bytes v(static_cast<size_t>(w) * h * 4u);
  Rng rng(w * 7919u + h);
  uint32_t run = 0;
  uint32_t colour = 0;
  for (size_t px = 0; px < static_cast<size_t>(w) * h; ++px) {
    uint8_t * p = &v[px * 4u];
    if (content == Content::kPalette || content == Content::kRuns) {
      if (content == Content::kPalette || run == 0) {
        colour = rng.next() % 200u;
        run = 1u + rng.next() % 40u;
      }
      run--;
      p[0] = static_cast<uint8_t>(colour * 37u);
      p[1] = static_cast<uint8_t>(colour * 11u + 5u);
      p[2] = static_cast<uint8_t>(colour);
      p[3] = 255;
      continue;
    }
    for (int c = 0; c < 4; c++) {
      p[c] = static_cast<uint8_t>(rng.next());
    }
    if (content == Content::kNoise) {
      p[3] = 255;
    }
  }
  return v;
}

GIMG_Raster * raster_of(
    uint32_t w, uint32_t h, const GIMG_Pixel_Format * pf, Content content) {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(
      gimg_raster_create(w, h, pf, GIMG_RASTER_OWNED, nullptr, 0, &r), GIMG_OK);
  if (!r) {
    return nullptr;
  }
  uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r));
  const size_t stride = gimg_raster_stride_bytes(r);
  const size_t bpp = gimg_raster_bytes_per_pixel(pf);
  const Bytes src = rgba8(w, h, content);
  Rng rng(h * 104729u + w);
  for (uint32_t y = 0; y < h; y++) {
    for (uint32_t x = 0; x < w; x++) {
      const uint8_t * s = &src[(static_cast<size_t>(y) * w + x) * 4u];
      uint8_t * d = px + y * stride + x * bpp;
      if (pf == &GIMG_PIXEL_RGBA8 || pf == &GIMG_PIXEL_CMYK8) {
        std::memcpy(d, s, 4);
      }
      else if (pf == &GIMG_PIXEL_GRAY8) {
        d[0] = s[0];
      }
      else if (pf == &GIMG_PIXEL_RGBA16) {
        uint16_t v[4];
        for (int c = 0; c < 4; c++) {
          v[c] = static_cast<uint16_t>((s[c] << 8) | (rng.next() & 0xFFu));
        }
        if (content == Content::kNoise) {
          v[3] = 0xFFFFu;
        }
        std::memcpy(d, v, sizeof v);
      }
      else if (pf == &GIMG_PIXEL_GRAY16) {
        const uint16_t v =
            static_cast<uint16_t>((s[0] << 8) | (rng.next() & 0xFFu));
        std::memcpy(d, &v, sizeof v);
      }
    }
  }
  return r;
}

/** Save a document of @p frames copies of one picture. */
Bytes save(const char * format, uint32_t w, uint32_t h,
    const GIMG_Pixel_Format * pf, Content content,
    const GIMG_Save_Options * opts, size_t frames = 1) {
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_create(&doc), GIMG_OK);
  EXPECT_EQ(gimg_doc_set_item_count(doc, frames), GIMG_OK);
  for (size_t i = 0; i < frames; i++) {
    EXPECT_EQ(GIMG_OK,
        gimg_item_set_raster(gimg_doc_item(doc, i), raster_of(w, h, pf, content)));
  }
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
  if (opts) {
    o = *opts;
  }
  GIMG_Limits none = GIMG_LIMITS_INIT;
  none.max_memory = GIMG_LIMIT_NONE;
  o.limits = &none;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  const GIMG_Result r = gimg_doc_save(doc, out, format, &o, &report);
  EXPECT_EQ(r, GIMG_OK) << format << " " << w << "x" << h;
  const void * b = nullptr;
  size_t n = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &b, &n));
  Bytes file;
  if (r == GIMG_OK) {
    file.assign(
        static_cast<const uint8_t *>(b), static_cast<const uint8_t *>(b) + n);
  }
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
  return file;
}

// A classic little-endian TIFF assembled from tags and blocks. The block
// offsets and byte counts are filled in here, as tags 273/279 for strips or
// 324/325 for tiles.

struct Tag {
  uint16_t tag;
  uint16_t type; // 3 SHORT, 4 LONG
  std::vector<uint32_t> v;
};

void put16(Bytes & b, size_t at, uint32_t v) {
  b[at] = static_cast<uint8_t>(v);
  b[at + 1] = static_cast<uint8_t>(v >> 8);
}
void put32(Bytes & b, size_t at, uint32_t v) {
  put16(b, at, v & 0xFFFFu);
  put16(b, at + 2, v >> 16);
}

Bytes tiff_file(
    std::vector<Tag> tags, const std::vector<Bytes> & blocks, bool tiled) {
  const uint16_t off_tag = tiled ? 324 : 273;
  const uint16_t cnt_tag = tiled ? 325 : 279;
  std::vector<uint32_t> zeros(blocks.size(), 0u);
  tags.push_back({off_tag, 4, zeros});
  std::vector<uint32_t> counts;
  for (const Bytes & blk : blocks) {
    counts.push_back(static_cast<uint32_t>(blk.size()));
  }
  tags.push_back({cnt_tag, 4, counts});
  std::sort(tags.begin(), tags.end(),
      [](const Tag & x, const Tag & y) { return x.tag < y.tag; });
  const size_t ifd = 8;
  const size_t pool0 = ifd + 2 + tags.size() * 12 + 4;
  Bytes f(pool0, 0);
  f[0] = 'I';
  f[1] = 'I';
  put16(f, 2, 42);
  put32(f, 4, static_cast<uint32_t>(ifd));
  put16(f, ifd, static_cast<uint32_t>(tags.size()));
  size_t offsets_at = 0; // where the block offsets are written
  bool offsets_inline = false;
  for (size_t i = 0; i < tags.size(); i++) {
    const Tag & t = tags[i];
    const size_t e = ifd + 2 + i * 12;
    const size_t unit = t.type == 3 ? 2 : 4;
    put16(f, e, t.tag);
    put16(f, e + 2, t.type);
    put32(f, e + 4, static_cast<uint32_t>(t.v.size()));
    size_t at = e + 8;
    if (t.v.size() * unit > 4) {
      while (f.size() % 2) {
        f.push_back(0);
      }
      at = f.size();
      put32(f, e + 8, static_cast<uint32_t>(at));
      f.resize(f.size() + t.v.size() * unit, 0);
    }
    if (t.tag == off_tag) {
      offsets_at = at;
      offsets_inline = t.v.size() * unit <= 4;
    }
    for (size_t k = 0; k < t.v.size(); k++) {
      if (unit == 2) {
        put16(f, at + k * 2, t.v[k]);
      }
      else {
        put32(f, at + k * 4, t.v[k]);
      }
    }
  }
  (void)offsets_inline;
  for (size_t k = 0; k < blocks.size(); k++) {
    put32(f, offsets_at + k * 4, static_cast<uint32_t>(f.size()));
    f.insert(f.end(), blocks[k].begin(), blocks[k].end());
  }
  return f;
}

Bytes zlib(const Bytes & raw) {
  Bytes out(raw.size() + raw.size() / 8 + 1024);
  size_t n = 0;
  EXPECT_EQ(gcomp_encode_buffer(gcomp_registry_default(), "zlib", nullptr,
                raw.data(), raw.size(), out.data(), out.size(), &n),
      GCOMP_OK);
  out.resize(n);
  return out;
}

/** Noise of @p n bytes. */
Bytes noise(size_t n, uint32_t seed) {
  Bytes v(n);
  Rng rng(seed);
  for (uint8_t & b : v) {
    b = static_cast<uint8_t>(rng.next());
  }
  return v;
}

std::vector<Tag> tiff_base(uint32_t w, uint32_t h, std::vector<uint32_t> bps,
    uint32_t compression, uint32_t photometric) {
  return {
      {256, 4, {w}},
      {257, 4, {h}},
      {258, 3, bps},
      {259, 3, {compression}},
      {262, 3, {photometric}},
      {277, 3, {static_cast<uint32_t>(bps.size())}},
  };
}

/** One strip holding the whole picture: the expansion buffer is the whole
 * picture's samples, the largest it can be. */
Bytes tiff_one_strip(uint32_t w, uint32_t h, std::vector<uint32_t> bps,
    uint32_t compression, uint32_t photometric, const Bytes & data,
    std::vector<Tag> extra = {}) {
  std::vector<Tag> tags = tiff_base(w, h, bps, compression, photometric);
  tags.push_back({278, 4, {h}});
  for (Tag & t : extra) {
    tags.push_back(t);
  }
  return tiff_file(tags, {data}, false);
}

Bytes tiff_rgba32_deflate(uint32_t w, uint32_t h) {
  const Bytes raw = noise(static_cast<size_t>(w) * h * 16u, w + h);
  return tiff_one_strip(
      w, h, {32, 32, 32, 32}, 8, 2, zlib(raw), {{338, 3, {2}}});
}

Bytes tiff_rgb8_planar_deflate(uint32_t w, uint32_t h) {
  std::vector<Tag> tags = tiff_base(w, h, {8, 8, 8}, 8, 2);
  tags.push_back({278, 4, {h}});
  tags.push_back({284, 3, {2}});
  std::vector<Bytes> planes;
  for (uint32_t p = 0; p < 3; p++) {
    planes.push_back(zlib(noise(static_cast<size_t>(w) * h, w * 3 + p)));
  }
  return tiff_file(tags, planes, false);
}

Bytes tiff_lab8_planar(uint32_t w, uint32_t h) {
  std::vector<Tag> tags = tiff_base(w, h, {8, 8, 8, 8}, 8, 8);
  tags.push_back({278, 4, {h}});
  tags.push_back({284, 3, {2}});
  tags.push_back({338, 3, {2}});
  std::vector<Bytes> planes;
  for (uint32_t p = 0; p < 4; p++) {
    planes.push_back(zlib(noise(static_cast<size_t>(w) * h, w * 5 + p)));
  }
  return tiff_file(tags, planes, false);
}

Bytes tiff_ycbcr22_deflate(uint32_t w, uint32_t h) {
  const size_t units = ((w + 1) / 2) * static_cast<size_t>((h + 1) / 2);
  return tiff_one_strip(
      w, h, {8, 8, 8}, 8, 6, zlib(noise(units * 6u, w)), {{530, 3, {2, 2}}});
}

Bytes tiff_tiled_rgba8(uint32_t w, uint32_t h, bool deflate) {
  const uint32_t tw = 64, th = 64;
  std::vector<Tag> tags = tiff_base(w, h, {8, 8, 8, 8}, deflate ? 8 : 1, 2);
  tags.push_back({322, 4, {tw}});
  tags.push_back({323, 4, {th}});
  tags.push_back({338, 3, {2}});
  std::vector<Bytes> tiles;
  const uint32_t across = (w + tw - 1) / tw, down = (h + th - 1) / th;
  for (uint32_t i = 0; i < across * down; i++) {
    Bytes t = noise(static_cast<size_t>(tw) * th * 4u, i + w);
    tiles.push_back(deflate ? zlib(t) : t);
  }
  return tiff_file(tags, tiles, true);
}

Bytes tiff_logluv24(uint32_t w, uint32_t h) {
  // 24-bit codes stored plainly, three bytes a pixel. A luminance index in
  // the top ten bits and a chroma index in the low fourteen; any value is a
  // code, and the decoder's cost does not depend on which.
  Bytes raw = noise(static_cast<size_t>(w) * h * 3u, h);
  return tiff_one_strip(
      w, h, {32, 32, 32}, 34677, 32845, raw, {{339, 3, {3, 3, 3}}});
}

Bytes tiff_logluv32_rle(uint32_t w, uint32_t h) {
  // SGILog: each row is four byte planes, each a sequence of runs. Literal
  // runs of up to 127 bytes, which is the encoding's worst case.
  Bytes data;
  Rng rng(w ^ h);
  for (uint32_t y = 0; y < h; y++) {
    for (int plane = 0; plane < 4; plane++) {
      uint32_t x = 0;
      while (x < w) {
        const uint32_t n = std::min<uint32_t>(127u, w - x);
        data.push_back(static_cast<uint8_t>(n));
        for (uint32_t k = 0; k < n; k++) {
          data.push_back(static_cast<uint8_t>(rng.next()));
        }
        x += n;
      }
    }
  }
  return tiff_one_strip(
      w, h, {16, 16, 16}, 34676, 32845, data, {{339, 3, {2, 2, 2}}});
}

/** CCITT modified Huffman (compression 2): each row byte-aligned, runs of
 * alternating colour starting with white. */
Bytes tiff_ccitt_rle(uint32_t w, uint32_t h) {
  Bytes data;
  Rng rng(w * 31u + h);
  for (uint32_t y = 0; y < h; y++) {
    uint32_t acc = 0;
    int nbits = 0;
    auto emit = [&](const gimg_ccitt_code_t * c) {
      for (int i = c->bits - 1; i >= 0; i--) {
        acc = (acc << 1) | ((c->code >> i) & 1u);
        if (++nbits == 8) {
          data.push_back(static_cast<uint8_t>(acc));
          acc = 0;
          nbits = 0;
        }
      }
    };
    auto run = [&](bool white, uint32_t n) {
      while (n >= 2560) {
        emit(gimg_ccitt_code_for(white, 2560));
        n -= 2560;
      }
      if (n >= 64) {
        emit(gimg_ccitt_code_for(white, n / 64 * 64));
        n %= 64;
      }
      emit(gimg_ccitt_code_for(white, n));
    };
    uint32_t x = 0;
    bool white = true;
    while (x < w) {
      const uint32_t n = std::min<uint32_t>(1u + rng.next() % 6u, w - x);
      run(white, n);
      x += n;
      white = !white;
    }
    if (nbits) {
      data.push_back(static_cast<uint8_t>(acc << (8 - nbits)));
    }
  }
  return tiff_one_strip(w, h, {1}, 2, 0, data);
}

/** ThunderScan 4-bit: one raw-value code per pixel. */
Bytes tiff_thunderscan(uint32_t w, uint32_t h) {
  Bytes data;
  Rng rng(w + 3u * h);
  for (size_t i = 0; i < static_cast<size_t>(w) * h; i++) {
    data.push_back(static_cast<uint8_t>(0xC0u | (rng.next() & 15u)));
  }
  return tiff_one_strip(w, h, {4}, 32809, 1, data);
}

/** Compression 7: one strip holding a whole JPEG datastream, tables and all. */
Bytes tiff_jpeg(uint32_t w, uint32_t h) {
  GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
  o.jpeg_quality = 95;
  o.jpeg_chroma_subsampling = GIMG_JPEG_CHROMA_444;
  const Bytes jpeg = save("jpeg", w, h, &GIMG_PIXEL_RGBA8, Content::kNoise, &o);
  return tiff_one_strip(w, h, {8, 8, 8}, 7, 6, jpeg, {{530, 3, {1, 1}}});
}

// ---------------------------------------------------------------------------
// Measurement
// ---------------------------------------------------------------------------

GIMG_Limits memory_cap(size_t cap) {
  GIMG_Limits l = GIMG_LIMITS_INIT;
  l.max_memory = cap;
  return l;
}

/**
 * The smallest max_memory under which @p ok holds, found from @p hint (the
 * tracker's peak, which is usually the answer): the cap's own verdict is the
 * instrument, so a codec that refuses on an estimate before allocating, as
 * the JPEG loader does, is measured by what it refuses and not by what it
 * would have taken. To within 1/1024 when the hint is not exact, rounded up.
 */
size_t min_cap(const std::function<bool(size_t)> & ok, size_t hint) {
  if (hint == 0) {
    hint = 1;
  }
  size_t lo = 0; // fails (0 is never tried: it means the default)
  size_t hi = 0; // passes
  if (ok(hint)) {
    if (hint == 1 || !ok(hint - 1)) {
      return hint;
    }
    hi = hint - 1;
    lo = hi / 2;
    while (lo > 0 && ok(lo)) {
      hi = lo;
      lo /= 2;
    }
  }
  else {
    lo = hint;
    hi = hint * 2;
    while (!ok(hi)) {
      lo = hi;
      hi *= 2;
    }
  }
  while (hi - lo > 1 && hi - lo > hi / 1024) {
    const size_t mid = lo + (hi - lo) / 2;
    if (ok(mid)) {
      hi = mid;
    }
    else {
      lo = mid;
    }
  }
  return hi;
}

struct Peaks {
  bool ok = false;
  std::string why;
  size_t load = 0;   ///< Smallest max_memory the load succeeds under.
  size_t decode = 0; ///< ...and the decode of the last item.
};

/** Load @p file under a memory cap of @p cap and the default pixel cap. */
GIMG_Result load(const char * codec, const Bytes & file, size_t cap, Track & t,
    GIMG_Doc ** out_doc) {
  Installed inst(codec, t);
  GIMG_Stream * in = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &in), GIMG_OK);
  GIMG_Limits ll = memory_cap(cap);
  GIMG_Load_Options lo = GIMG_LOAD_OPTIONS_INIT;
  lo.limits = &ll;
  *out_doc = nullptr;
  const GIMG_Result r = gimg_doc_load(in, &lo, nullptr, out_doc);
  gimg_stream_destroy(in);
  return r;
}

Peaks measure(const char * codec, const Bytes & file, GIMG_Orientation turn) {
  Peaks p;
  if (file.empty()) {
    p.why = "no file";
    return p;
  }
  Track t;
  GIMG_Doc * doc = nullptr;
  t.peak = 0;
  GIMG_Result r = load(codec, file, GIMG_LIMIT_NONE, t, &doc);
  if (r != GIMG_OK) {
    p.why = "load " + std::to_string(r);
    return p;
  }
  const size_t load_hint = t.peak;
  if (turn != GIMG_ORIENTATION_UNKNOWN) {
    GIMG_Meta_Common * meta = nullptr;
    if (gimg_doc_ensure_meta_common(doc, &meta) != GIMG_OK || !meta) {
      gimg_doc_destroy(doc);
      p.why = "no metadata to carry an orientation";
      return p;
    }
    EXPECT_EQ(GIMG_OK, gimg_meta_common_set_orientation(meta, turn));
  }
  GIMG_Item * item = gimg_doc_item(doc, gimg_doc_item_count(doc) - 1);
  auto decode_ok = [&](size_t cap, bool * other) {
    Installed inst(codec, t);
    GIMG_Limits dl = memory_cap(cap);
    GIMG_Decode_Options dopt = GIMG_DECODE_OPTIONS_INIT;
    dopt.limits = &dl;
    GIMG_Raster * raster = nullptr;
    const GIMG_Result dr = gimg_item_decode(item, &dopt, &raster);
    gimg_raster_destroy(raster);
    if (other && dr != GIMG_OK && dr != GIMG_ERR_LIMIT) {
      *other = true;
    }
    return dr == GIMG_OK;
  };
  const size_t base = t.live;
  t.peak = t.live;
  bool odd = false;
  if (!decode_ok(GIMG_LIMIT_NONE, &odd)) {
    gimg_doc_destroy(doc);
    p.why = "decode failed with no memory cap";
    return p;
  }
  const size_t decode_hint = t.peak - base;
  p.decode =
      min_cap([&](size_t cap) { return decode_ok(cap, &odd); }, decode_hint);
  gimg_doc_destroy(doc);
  p.load = min_cap(
      [&](size_t cap) {
        Track lt;
        GIMG_Doc * d = nullptr;
        const GIMG_Result lr = load(codec, file, cap, lt, &d);
        gimg_doc_destroy(d);
        if (lr != GIMG_OK && lr != GIMG_ERR_LIMIT) {
          odd = true;
        }
        return lr == GIMG_OK;
      },
      load_hint);
  if (odd) {
    p.why = "a capped call failed with something other than GIMG_ERR_LIMIT";
    return p;
  }
  p.ok = true;
  return p;
}

// ---------------------------------------------------------------------------
// The paths
// ---------------------------------------------------------------------------

struct Path {
  const char * label;
  const char * codec;
  std::function<Bytes(uint32_t, uint32_t)> make;
  GIMG_Orientation turn;
  double wmax; ///< The format's widest picture.
  double hmax; ///< ...and its tallest.
  /** Bytes per pixel at the cap that the worst shape may cost, load or
   * decode, and the reason. */
  double ceiling;
  const char * why;
  /** Widths and heights are multiples of this: a tiled picture's file holds
   * whole tiles, so a shape narrower than a tile is mostly padding and is a
   * question about the file's size, not the decoder's working set. */
  uint32_t unit = 1;
};

std::function<Bytes(uint32_t, uint32_t)> saver(const char * format,
    const GIMG_Pixel_Format * pf, Content content,
    std::function<void(GIMG_Save_Options &)> set = nullptr, size_t frames = 1) {
  return [=](uint32_t w, uint32_t h) {
    GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
    if (set) {
      set(o);
    }
    return save(format, w, h, pf, content, &o, frames);
  };
}

constexpr double kJpegMax = 65535;
constexpr double kPngMax = 2147483647.0;
constexpr double kTiffMax = 4294967295.0;
constexpr double kGifMax = 65535;
constexpr double kBmpMax = 2147483647.0;
constexpr GIMG_Orientation kNone = GIMG_ORIENTATION_UNKNOWN;
constexpr GIMG_Orientation kTurn = GIMG_ORIENTATION_ROTATE_90_CW;

std::vector<Path> paths() {
  using O = GIMG_Save_Options;
  std::vector<Path> v;
  // JPEG
  v.push_back({"jpeg baseline 4:2:0", "jpeg",
      saver("jpeg", &GIMG_PIXEL_RGBA8, Content::kNoise), kNone, kJpegMax,
      kJpegMax, 9,
      "7.3 measured: RGBA8 raster 4, component planes 1.5 (Y and two quarter "
      "chroma planes), x1.26 for a step"});
  v.push_back({"jpeg baseline 4:4:4", "jpeg",
      saver("jpeg", &GIMG_PIXEL_RGBA8, Content::kNoise,
          [](O & o) { o.jpeg_chroma_subsampling = GIMG_JPEG_CHROMA_444; }),
      kNone, kJpegMax, kJpegMax, 11,
      "9.2: raster 4, three full planes 3, x1.26"});
  v.push_back({"jpeg baseline gray", "jpeg",
      saver("jpeg", &GIMG_PIXEL_GRAY8, Content::kNoise), kNone, kJpegMax,
      kJpegMax, 5, "3.6: GRAY8 raster 1 and its plane 1, tables, x1.26"});
  v.push_back({"jpeg baseline cmyk", "jpeg",
      saver("jpeg", &GIMG_PIXEL_CMYK8, Content::kNoise), kNone, kJpegMax,
      kJpegMax, 12, "10.4: CMYK8 raster 4, four planes 4, x1.26"});
  v.push_back({"jpeg progressive 4:2:0", "jpeg",
      saver("jpeg", &GIMG_PIXEL_RGBA8, Content::kNoise,
          [](O & o) { o.jpeg_progressive = 1; }),
      kNone, kJpegMax, kJpegMax, 14,
      "12.0: the loader's working-set check, 4 bytes a sample for three "
      "components; the decode is less (coefficients 3, planes 1.5, raster 4)"});
  v.push_back({"jpeg progressive 4:4:4", "jpeg",
      saver("jpeg", &GIMG_PIXEL_RGBA8, Content::kNoise,
          [](O & o) {
            o.jpeg_progressive = 1;
            o.jpeg_chroma_subsampling = GIMG_JPEG_CHROMA_444;
          }),
      kNone, kJpegMax, kJpegMax, 15,
      "13.3: coefficients 6 (16-bit, three components), planes 3, raster 4"});
  v.push_back({"jpeg progressive cmyk", "jpeg",
      saver("jpeg", &GIMG_PIXEL_CMYK8, Content::kNoise,
          [](O & o) { o.jpeg_progressive = 1; }),
      kNone, kJpegMax, kJpegMax, 24,
      "21.3: coefficients 8, planes 4, raster 4, x1.26"});
  v.push_back({"jpeg arithmetic", "jpeg",
      saver("jpeg", &GIMG_PIXEL_RGBA8, Content::kNoise,
          [](O & o) { o.jpeg_arithmetic = 1; }),
      kNone, kJpegMax, kJpegMax, 9,
      "7.3: as baseline 4:2:0, the coder changes nothing held"});
  v.push_back({"jpeg arithmetic progressive", "jpeg",
      saver("jpeg", &GIMG_PIXEL_RGBA8, Content::kNoise,
          [](O & o) {
            o.jpeg_arithmetic = 1;
            o.jpeg_progressive = 1;
          }),
      kNone, kJpegMax, kJpegMax, 14,
      "12.0: the loader's check, as progressive 4:2:0"});
  v.push_back({"jpeg 12-bit baseline", "jpeg",
      saver("jpeg", &GIMG_PIXEL_RGBA16, Content::kNoise,
          [](O & o) { o.jpeg_precision = 12; }),
      kNone, kJpegMax, kJpegMax, 14,
      "12.0: the loader's check (4 bytes a sample past 8 bits); decode 11.2: "
      "RGBA16 raster 8, 16-bit planes 3"});
  v.push_back({"jpeg 12-bit progressive 4:4:4", "jpeg",
      saver("jpeg", &GIMG_PIXEL_RGBA16, Content::kNoise,
          [](O & o) {
            o.jpeg_precision = 12;
            o.jpeg_progressive = 1;
            o.jpeg_chroma_subsampling = GIMG_JPEG_CHROMA_444;
          }),
      kNone, kJpegMax, kJpegMax, 16,
      "14.2: RGBA16 raster 8 and 16-bit planes 6"});
  v.push_back({"jpeg lossless 8-bit", "jpeg",
      saver("jpeg", &GIMG_PIXEL_RGBA8, Content::kNoise,
          [](O & o) { o.jpeg_lossless_predictor = 1; }),
      kNone, kJpegMax, kJpegMax, 14,
      "12.0: the loader's check (4 bytes a sample for a lossless frame)"});
  v.push_back({"jpeg lossless 16-bit", "jpeg",
      saver("jpeg", &GIMG_PIXEL_RGBA16, Content::kNoise,
          [](O & o) {
            o.jpeg_lossless_predictor = 1;
            o.jpeg_precision = 16;
          }),
      kNone, kJpegMax, kJpegMax, 16,
      "14.3: RGBA16 raster 8 and 16-bit planes 6"});
  v.push_back({"jpeg hierarchical", "jpeg",
      saver("jpeg", &GIMG_PIXEL_RGBA8, Content::kNoise,
          [](O & o) { o.jpeg_hierarchical_levels = 2; }),
      kNone, kJpegMax, kJpegMax, 27,
      "24.3: the loader's check, 8 bytes a sample for three components"});
  v.push_back({"jpeg baseline, turned", "jpeg",
      saver("jpeg", &GIMG_PIXEL_RGBA8, Content::kNoise), kTurn, kJpegMax,
      kJpegMax, 12,
      "10.4: the turn holds the raster twice (8) beside nothing else, x1.26"});
  v.push_back({"jpeg 12-bit progressive, turned", "jpeg",
      saver("jpeg", &GIMG_PIXEL_RGBA16, Content::kNoise,
          [](O & o) {
            o.jpeg_precision = 12;
            o.jpeg_progressive = 1;
            o.jpeg_chroma_subsampling = GIMG_JPEG_CHROMA_444;
          }),
      kTurn, kJpegMax, kJpegMax, 18,
      "16.2: the turn holds the RGBA16 raster twice"});
  // PNG
  v.push_back({"png rgba8", "png",
      saver("png", &GIMG_PIXEL_RGBA8, Content::kNoiseAlpha), kNone, kPngMax,
      kPngMax, 22,
      "20.0 at one column: raster 16 (a row padded to 16 bytes) and scanlines "
      "4; 8 square"});
  v.push_back({"png rgba16", "png",
      saver("png", &GIMG_PIXEL_RGBA16, Content::kNoiseAlpha), kNone, kPngMax,
      kPngMax, 26, "24.0 at one column: raster 16 and scanlines 8"});
  v.push_back({"png gray8", "png",
      saver("png", &GIMG_PIXEL_GRAY8, Content::kNoise), kNone, kPngMax, kPngMax,
      19, "17.0 at one column: raster 16 and scanlines 1"});
  v.push_back(
      {"png palette", "png", saver("png", &GIMG_PIXEL_RGBA8, Content::kPalette),
          kNone, kPngMax, kPngMax, 19,
          "17.0 at one column: an indexed picture decodes to GRAY8 or RGBA8 "
          "rows, as gray8"});
  v.push_back({"png adam7 rgba8", "png",
      saver("png", &GIMG_PIXEL_RGBA8, Content::kNoiseAlpha,
          [](O & o) { o.png_interlaced = 1; }),
      kNone, kPngMax, kPngMax, 22,
      "20.0 at one column, as rgba8: the passes are deinterlaced into the "
      "raster"});
  v.push_back({"png adam7 rgba16", "png",
      saver("png", &GIMG_PIXEL_RGBA16, Content::kNoiseAlpha,
          [](O & o) { o.png_interlaced = 1; }),
      kNone, kPngMax, kPngMax, 26, "24.0 at one column, as rgba16"});
  v.push_back({"png apng rgba8, 3 frames", "png",
      saver("png", &GIMG_PIXEL_RGBA8, Content::kNoiseAlpha, nullptr, 3), kNone,
      kPngMax, kPngMax, 56,
      "52.0 at one column: the canvas, the saved canvas and the frame, 16 "
      "each, and scanlines 4; 16 square. The costliest path"});
  v.push_back({"png adam7 rgba16, turned", "png",
      saver("png", &GIMG_PIXEL_RGBA16, Content::kNoiseAlpha,
          [](O & o) { o.png_interlaced = 1; }),
      kTurn, kPngMax, kPngMax, 26,
      "24.0 at one column: raster 16 and the turned raster 8, which needs no "
      "padding"});
  // TIFF
  v.push_back({"tiff rgba8 strips", "tiff",
      saver("tiff", &GIMG_PIXEL_RGBA8, Content::kNoiseAlpha), kNone, kTiffMax,
      kTiffMax, 18,
      "16.0 at one column: raster 16; stored strips are read where they lie"});
  v.push_back({"tiff rgba8 deflate one strip", "tiff",
      saver("tiff", &GIMG_PIXEL_RGBA8, Content::kNoiseAlpha,
          [](O & o) {
            o.tiff_compression = GIMG_TIFF_COMPRESS_DEFLATE;
            o.tiff_rows_per_strip = 0xFFFFFFFFu;
          }),
      kNone, kTiffMax, kTiffMax, 22,
      "20.3 at one column: raster 16, the expanded strip 4 and the Deflate "
      "decoder's own 41 KiB"});
  v.push_back({"tiff rgba16 lzw one strip", "tiff",
      saver("tiff", &GIMG_PIXEL_RGBA16, Content::kNoiseAlpha,
          [](O & o) {
            o.tiff_compression = GIMG_TIFF_COMPRESS_LZW;
            o.tiff_rows_per_strip = 0xFFFFFFFFu;
          }),
      kNone, kTiffMax, kTiffMax, 26,
      "24.1 at one column: raster 16, the expanded strip 8 and the LZW "
      "decoder's dictionary; load 11.1 x1.26 (LZW makes noise larger)"});
  v.push_back({"tiff rgba16 packbits strips", "tiff",
      saver("tiff", &GIMG_PIXEL_RGBA16, Content::kNoiseAlpha,
          [](O & o) { o.tiff_compression = GIMG_TIFF_COMPRESS_PACKBITS; }),
      kNone, kTiffMax, kTiffMax, 18,
      "16.1 at one column: raster 16 and one strip at a time"});
  v.push_back({"tiff rgba32 deflate one strip", "tiff", tiff_rgba32_deflate,
      kNone, kTiffMax, kTiffMax, 35,
      "32.3 at one column: RGBA16 raster 16, the expanded 32-bit strip 16 "
      "and the Deflate decoder's own 41 KiB"});
  v.push_back({"tiff rgb8 planar deflate", "tiff", tiff_rgb8_planar_deflate,
      kNone, kTiffMax, kTiffMax, 22,
      "17.3 at one column: raster 16, one expanded plane 1, and the Deflate "
      "decoder's own 41 KiB, a fixed cost the step margin is applied to"});
  v.push_back({"tiff lab8+alpha planar", "tiff", tiff_lab8_planar, kNone,
      kTiffMax, kTiffMax, 28,
      "25.1 at one column: raster 16, the planes gathered at 16 bits (8) and "
      "one plane 1"});
  v.push_back({"tiff ycbcr 2x2 deflate", "tiff", tiff_ycbcr22_deflate, kNone,
      kTiffMax, kTiffMax, 25,
      "19.3 at one column: raster 16, the expanded units 3 (6 bytes a 2x2 "
      "unit, padded), and the Deflate decoder's own 41 KiB, a fixed cost the "
      "step margin is applied to"});
  {
    Path t{"tiff tiled rgba8", "tiff",
        [](uint32_t w, uint32_t h) { return tiff_tiled_rgba8(w, h, false); },
        kNone, kTiffMax, kTiffMax, 5,
        "4.0: raster 4, tiles read where they lie; shapes in whole tiles"};
    t.unit = 64;
    v.push_back(t);
  }
  {
    Path t{"tiff tiled rgba8 deflate", "tiff",
        [](uint32_t w, uint32_t h) { return tiff_tiled_rgba8(w, h, true); },
        kNone, kTiffMax, kTiffMax, 6,
        "4.4: raster 4, one expanded tile, and the Deflate decoder's own "
        "41 KiB, a fixed cost the step margin is applied to"};
    t.unit = 64;
    v.push_back(t);
  }
  v.push_back({"tiff logluv24", "tiff", tiff_logluv24, kNone, kTiffMax,
      kTiffMax, 22, "20.0: RGBAF32 raster 16 and the block's codes 4"});
  v.push_back({"tiff logluv32 rle", "tiff", tiff_logluv32_rle, kNone, kTiffMax,
      kTiffMax, 22, "20.0: as logluv24"});
  v.push_back({"tiff logluv24, turned", "tiff", tiff_logluv24, kTurn, kTiffMax,
      kTiffMax, 35, "32.0: the turn holds the RGBAF32 raster twice"});
  v.push_back({"tiff ccitt rle", "tiff", tiff_ccitt_rle, kNone, kTiffMax,
      kTiffMax, 19,
      "17.0 at one column: GRAY8 raster 16 and the expanded bilevel strip"});
  v.push_back({"tiff thunderscan", "tiff", tiff_thunderscan, kNone, kTiffMax,
      kTiffMax, 19,
      "17.0 at one column: GRAY8 raster 16 and the expanded 4-bit strip"});
  v.push_back({"tiff jpeg", "tiff", tiff_jpeg, kNone, kJpegMax, kJpegMax, 24,
      "21.2: the page's RGBA8 raster 4, the strip's own JPEG decode beside it "
      "(raster 4, planes 3), x1.26"});
  v.push_back({"tiff rgba32 deflate, turned", "tiff", tiff_rgba32_deflate,
      kTurn, kTiffMax, kTiffMax, 35,
      "32.3, as unturned: at one column the turned raster, 8, fits beside the "
      "freed strip"});
  // WebP
  v.push_back({"webp lossy", "webp",
      saver("webp", &GIMG_PIXEL_RGBA8, Content::kNoise,
          [](O & o) { o.webp_lossless = GIMG_WEBP_COMPRESS_LOSSY; }),
      kNone, 16383, 16383, 9,
      "7.2: RGBA8 raster 4 and the YUV planes 1.5, x1.26"});
  v.push_back({"webp lossy+alpha", "webp",
      saver("webp", &GIMG_PIXEL_RGBA8, Content::kNoiseAlpha,
          [](O & o) { o.webp_lossless = GIMG_WEBP_COMPRESS_LOSSY; }),
      kNone, 16383, 16383, 10, "8.5: as lossy and the alpha plane 1, x1.26"});
  v.push_back({"webp lossless", "webp",
      saver("webp", &GIMG_PIXEL_RGBA8, Content::kNoiseAlpha,
          [](O & o) { o.webp_effort = 1; }),
      kNone, 16384, 16384, 7,
      "5.7: ARGB image 4 and the raster built from it, freed in turn, x1.26"});
  v.push_back({"webp animated lossy, 3 frames", "webp",
      saver(
          "webp", &GIMG_PIXEL_RGBA8, Content::kNoiseAlpha,
          [](O & o) { o.webp_lossless = GIMG_WEBP_COMPRESS_LOSSY; }, 3),
      kNone, 16383, 16383, 13,
      "10.8: the canvas 4, the frame's raster 4 and its YUV planes"});
  v.push_back({"webp animated lossless, 3 frames", "webp",
      saver(
          "webp", &GIMG_PIXEL_RGBA8, Content::kNoiseAlpha,
          [](O & o) { o.webp_effort = 1; }, 3),
      kNone, 16384, 16384, 13, "10.7: the canvas and the frame, x1.26"});
  v.push_back({"webp lossy+alpha, turned", "webp",
      saver("webp", &GIMG_PIXEL_RGBA8, Content::kNoiseAlpha,
          [](O & o) { o.webp_lossless = GIMG_WEBP_COMPRESS_LOSSY; }),
      kTurn, 16383, 16383, 10, "8.1: the turn holds the raster twice"});
  // GIF
  v.push_back({"gif", "gif", saver("gif", &GIMG_PIXEL_RGBA8, Content::kPalette),
      kNone, kGifMax, kGifMax, 9,
      "7.9: RGBA8 raster 4, the index plane 1 and the canvas, x1.26"});
  v.push_back({"gif interlaced", "gif",
      saver("gif", &GIMG_PIXEL_RGBA8, Content::kPalette,
          [](O & o) { o.gif_interlace = 1; }),
      kNone, kGifMax, kGifMax, 9, "7.9: as gif"});
  v.push_back({"gif animated, 3 frames", "gif",
      saver("gif", &GIMG_PIXEL_RGBA8, Content::kPalette, nullptr, 3), kNone,
      kGifMax, kGifMax, 9,
      "7.9: as gif: the canvas carries from frame to frame"});
  // BMP
  v.push_back({"bmp 32-bit", "bmp",
      saver("bmp", &GIMG_PIXEL_RGBA8, Content::kNoiseAlpha), kNone, kBmpMax,
      kBmpMax, 18,
      "16.0 at one column: raster 16; the rows are read where they lie"});
  v.push_back(
      {"bmp 24-bit", "bmp", saver("bmp", &GIMG_PIXEL_RGBA8, Content::kNoise),
          kNone, kBmpMax, kBmpMax, 18, "16.0 at one column, as 32-bit"});
  v.push_back({"bmp 8-bit palette", "bmp",
      saver("bmp", &GIMG_PIXEL_RGBA8, Content::kPalette), kNone, kBmpMax,
      kBmpMax, 18, "16.0 at one column, as 32-bit"});
  v.push_back({"bmp rle8", "bmp",
      saver("bmp", &GIMG_PIXEL_RGBA8, Content::kRuns,
          [](O & o) { o.bmp_rle = GIMG_BMP_RLE_AUTO; }),
      kNone, kBmpMax, kBmpMax, 18, "16.0 at one column, as 32-bit"});
  // ICO: no entry is larger than 256 x 256.
  Path ico_png{"ico png payload", "ico",
      saver("ico", &GIMG_PIXEL_RGBA8, Content::kNoiseAlpha,
          [](O & o) { o.ico_payload = GIMG_ICO_PAYLOAD_PNG; }),
      kNone, 256, 256, 205,
      "202 at 256 x 1 or 1 x 256: the PNG decode and the icon's own copy "
      "(38.8), and the Deflate decoder's own 41 KiB, which over the 256 "
      "pixels of the narrowest entry is 163 a pixel; 13 MB at most"};
  v.push_back(ico_png);
  Path ico_dib{"ico dib payload", "ico",
      saver("ico", &GIMG_PIXEL_RGBA8, Content::kNoiseAlpha,
          [](O & o) { o.ico_payload = GIMG_ICO_PAYLOAD_DIB; }),
      kNone, 256, 256, 28,
      "27.25 at 1 x 256: the DIB decode and the AND mask, and the color "
      "descriptions, a few hundred bytes each, over 256 pixels; for 65536 "
      "pixels at most"};
  v.push_back(ico_dib);
  return v;
}

struct Verdict {
  bool ok = false;
  std::string why;
  std::string report;    ///< What GIMG_TEST_MEM_REPORT prints for the path.
  double load_ratio = 0; ///< Largest peak per pixel, over the larger sizes.
  double decode_ratio = 0;
  double load_margin = 1; ///< For a working set that grows in steps.
  double decode_margin = 1;
  double pixels = 0;    ///< The most pixels the format can reach at the cap.
  double per_pixel = 0; ///< Bytes a pixel the worst picture is bounded by.
};

/**
 * The sizes a path is measured at: three shapes, square and the two extremes
 * the format can reach at the cap (one row and one column where the format
 * allows a picture that wide or tall; otherwise the aspect of its widest and
 * tallest picture of that many pixels), each at seven sizes from 2^16 to 2^18
 * pixels, a third of an octave apart. Square first, then wide, then tall, at
 * each size.
 */
std::vector<std::pair<uint32_t, uint32_t>> sizes(const Path & p, double cap) {
  std::vector<std::pair<uint32_t, uint32_t>> v;
  if (p.wmax * p.hmax <= 262144.0) {
    // A format whose largest picture is small (an icon) is measured at its
    // largest, and its extreme shapes, directly.
    v.push_back({(uint32_t)p.wmax, (uint32_t)p.hmax});
    v.push_back({(uint32_t)p.wmax, 1});
    v.push_back({1, (uint32_t)p.hmax});
    return v;
  }
  const double wide = std::min(p.wmax, cap) / std::max(1.0, cap / p.wmax);
  const double tall = std::min(p.hmax, cap) / std::max(1.0, cap / p.hmax);
  const double u = p.unit;
  auto at = [&](double w, double h) {
    w = std::max(u, std::ceil(w / u) * u);
    h = std::max(u, std::ceil(h / u) * u);
    v.push_back({(uint32_t)w, (uint32_t)h});
  };
  for (int k = 0; k <= 6; k++) {
    const double n = std::pow(2.0, 16.0 + k / 3.0);
    const double s = std::sqrt(n);
    at(std::round(s), std::round(s));
    const double ww = std::min(std::sqrt(n * wide), n / u);
    at(std::round(ww), std::max(1.0, std::round(n / ww)));
    const double th = std::min(std::sqrt(n * tall), n / u);
    at(std::max(1.0, std::round(n / th)), std::round(th));
  }
  return v;
}

/**
 * The bound for one path: its largest peak per pixel over the three larger
 * sizes of every shape, fixed costs and all (which a larger picture spreads
 * thinner, so the figure is an over-estimate there and never an under-one),
 * times a margin where the peak grows in steps.
 */
Verdict judge(const Path & p) {
  Verdict out;
  const double cap = static_cast<double>(GIMG_DEFAULT_MAX_DECODED_PIXELS);
  const auto all = sizes(p, cap);
  const bool icon = all.size() == 3;
  std::vector<double> lr, dr;
  char line[256];
  for (const auto & s : all) {
    const Peaks pk = measure(p.codec, p.make(s.first, s.second), p.turn);
    if (!pk.ok) {
      out.why = "at " + std::to_string(s.first) + "x" +
          std::to_string(s.second) + ": " + pk.why;
      return out;
    }
    const double n = static_cast<double>(s.first) * s.second;
    lr.push_back(static_cast<double>(pk.load) / n);
    dr.push_back(static_cast<double>(pk.decode) / n);
    std::snprintf(line, sizeof line,
        "    %-34s %6ux%-6u load %10zu (%6.2f/px) decode %10zu (%6.2f/px)\n",
        p.label, s.first, s.second, pk.load, lr.back(), pk.decode, dr.back());
    out.report += line;
  }
  out.pixels = std::min(cap, p.wmax * p.hmax);
  const size_t from = icon ? 0 : 4 * 3; // the three larger sizes
  out.load_ratio = *std::max_element(lr.begin() + from, lr.end());
  out.decode_ratio = *std::max_element(dr.begin() + from, dr.end());
  if (!icon) {
    // A buffer that grows by doubling costs between one and two times what
    // it holds, in a cycle an octave long, and the samples are a third of an
    // octave apart: the largest sample can sit up to 2^(1/3) below the
    // cycle's top. Where a call's peak per pixel at one shape varies by more
    // than 3% across its four larger sizes it has such a step, and its figure
    // carries that margin. (Fixed costs also make the figure fall with size,
    // and are given the margin too; it only ever over-estimates.)
    for (int call = 0; call < 2; call++) {
      const std::vector<double> & r = call ? dr : lr;
      double & m = call ? out.decode_margin : out.load_margin;
      for (size_t shape = 0; shape < 3; shape++) {
        double hi = 0, lo = 1e300;
        for (size_t k = 3; k <= 6; k++) {
          hi = std::max(hi, r[k * 3 + shape]);
          lo = std::min(lo, r[k * 3 + shape]);
        }
        if (hi > 1.03 * lo) {
          m = std::cbrt(2.0);
        }
      }
    }
  }
  out.per_pixel = std::max(
      out.load_ratio * out.load_margin, out.decode_ratio * out.decode_margin);
  std::snprintf(line, sizeof line,
      "  %-34s load %.2f x %.2f, decode %.2f x %.2f: %.2f B/px, %.0f bytes "
      "at %.0f px\n",
      p.label, out.load_ratio, out.load_margin, out.decode_ratio,
      out.decode_margin, out.per_pixel, out.per_pixel * out.pixels, out.pixels);
  out.report += line;
  out.ok = true;
  return out;
}

/**
 * Paths grouped so that no two groups use one codec at once: the measurement
 * swaps a codec's allocator. A TIFF whose strips are JPEG runs the JPEG codec
 * inside the TIFF one, so it is in no group and is measured after them; an
 * icon runs the PNG and BMP codecs, so the three share one.
 */
constexpr int kGroups = 5;
int group_of(const Path & p) {
  const std::string c = p.codec;
  if (std::string(p.label) == "tiff jpeg") {
    return -1;
  }
  if (c == "jpeg") {
    return 0;
  }
  if (c == "tiff") {
    return 1;
  }
  if (c == "png" || c == "bmp" || c == "ico") {
    return 2;
  }
  return c == "webp" ? 3 : 4;
}

} // namespace

TEST(DefaultLimitsFit, EveryPathFitsTheMemoryDefaultAtThePixelDefault) {
  const double memory = static_cast<double>(GIMG_DEFAULT_MAX_MEMORY);
  const std::vector<Path> all = paths();
  for (const char * name :
      {"jpeg", "png", "tiff", "webp", "gif", "bmp", "ico"}) {
    ASSERT_NE(gimg_codec_by_name(name), nullptr) << name;
  }
  // The groups run at once, each on its own thread; a path's verdict is
  // judged here afterwards, in the table's order.
  std::vector<Verdict> verdicts(all.size());
  std::vector<std::thread> workers;
  for (int g = 0; g < kGroups; g++) {
    workers.emplace_back([&, g] {
      for (size_t i = 0; i < all.size(); i++) {
        if (group_of(all[i]) == g) {
          verdicts[i] = judge(all[i]);
        }
      }
    });
  }
  for (std::thread & t : workers) {
    t.join();
  }
  for (size_t i = 0; i < all.size(); i++) {
    if (group_of(all[i]) < 0) {
      verdicts[i] = judge(all[i]);
    }
  }
  const bool report = std::getenv("GIMG_TEST_MEM_REPORT") != nullptr;
  for (size_t i = 0; i < all.size(); i++) {
    const Path & p = all[i];
    const Verdict & v = verdicts[i];
    if (report) {
      std::fputs(v.report.c_str(), stdout);
    }
    if (!v.ok) {
      ADD_FAILURE() << p.label << ": " << v.why;
      continue;
    }
    EXPECT_LE(v.per_pixel, p.ceiling)
        << p.label << ": the worst picture under the pixel cap costs "
        << v.per_pixel << " bytes a pixel, more than the " << p.ceiling
        << " this path is allowed (" << p.why << ")";
    EXPECT_LE(v.per_pixel * v.pixels, memory)
        << p.label << ": the worst picture under the default pixel cap needs "
        << (long long)(v.per_pixel * v.pixels)
        << " bytes, past the memory default";
    // The table itself keeps the defaults' promise: every ceiling, at the
    // pixel cap, fits the memory cap.
    EXPECT_LE(p.ceiling * v.pixels, memory) << p.label;
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
