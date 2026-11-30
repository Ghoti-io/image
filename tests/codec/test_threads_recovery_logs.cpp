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
 * The recovery logs the animation caches keep, under contention.
 *
 * The GIF, APNG and WebP decoders keep the canvas a decode composited on the
 * document, so the next frame starts from it, and beside it the recoveries
 * the frames under it made, so a decode that starts from the canvas reports
 * them as one that composites from nothing does.  One loaded document is
 * decoded here from several threads at once, in random order, each with its
 * own diagnostics list, and every decode must give the pixels and the
 * recoveries a decode of that frame gives alone, in a document of its own.
 * The undamaged twin of each animation is the control: it reports nothing.
 *
 * Self-contained (every file is built here) so that `make test-tsan` runs it
 * as it is under ThreadSanitizer, which is the point of it; `make test` runs
 * it too.
 */

#include <atomic>
#include <barrier>
#include <cstdint>
#include <cstring>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <string>
#include <thread>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

constexpr int kThreads = 8;

template <typename F>
void run_together(int n, F fn) {
  std::barrier<> start(n);
  std::vector<std::thread> threads;
  for (int i = 0; i < n; i++) {
    threads.emplace_back([&start, &fn, i]() {
      start.arrive_and_wait();
      fn(i);
    });
  }
  for (auto & t : threads) {
    t.join();
  }
}

uint32_t next_random(uint32_t & s) {
  s = s * 1664525u + 1013904223u;
  return s >> 8;
}

void be32(Bytes & b, uint32_t v) {
  b.push_back((uint8_t)(v >> 24));
  b.push_back((uint8_t)(v >> 16));
  b.push_back((uint8_t)(v >> 8));
  b.push_back((uint8_t)v);
}

void be16(Bytes & b, uint32_t v) {
  b.push_back((uint8_t)(v >> 8));
  b.push_back((uint8_t)v);
}

void le16(Bytes & b, uint32_t v) {
  b.push_back((uint8_t)v);
  b.push_back((uint8_t)(v >> 8));
}

void le32(Bytes & b, uint32_t v) {
  le16(b, v & 0xFFFFu);
  le16(b, v >> 16);
}

uint32_t get_le32(const Bytes & b, size_t at) {
  return (uint32_t)b[at] | ((uint32_t)b[at + 1] << 8) |
      ((uint32_t)b[at + 2] << 16) | ((uint32_t)b[at + 3] << 24);
}

uint32_t crc32(const uint8_t * p, size_t n) {
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; i++) {
    c ^= p[i];
    for (int k = 0; k < 8; k++) {
      c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
  }
  return c ^ 0xFFFFFFFFu;
}

void png_chunk(Bytes & b, const char * type, const Bytes & data) {
  be32(b, (uint32_t)data.size());
  Bytes body(type, type + 4);
  body.insert(body.end(), data.begin(), data.end());
  b.insert(b.end(), body.begin(), body.end());
  be32(b, crc32(body.data(), body.size()));
}

/** A zlib stream holding @p raw in one stored block. */
Bytes zlib_stored(const Bytes & raw) {
  Bytes z = {0x78, 0x01, 0x01};
  le16(z, (uint32_t)raw.size());
  le16(z, (uint32_t)(~raw.size() & 0xFFFFu));
  z.insert(z.end(), raw.begin(), raw.end());
  uint32_t a = 1, s = 0;
  for (uint8_t c : raw) {
    a = (a + c) % 65521u;
    s = (s + a) % 65521u;
  }
  be32(z, (s << 16) | a);
  return z;
}

/** 2x2 palette rows, filter byte 0 each. */
Bytes rows(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
  return Bytes{0, a, b, 0, c, d};
}

/**
 * A three-frame 2x2 APNG with a two-entry palette.  With @p damaged, frame 0
 * names index 3, past the palette: the pixel is opaque black, a recovery.
 * Frame 1 covers the left column only, so frame 2 is drawn over frame 0.
 */
Bytes apng(bool damaged) {
  Bytes b = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  Bytes ihdr;
  be32(ihdr, 2);
  be32(ihdr, 2);
  ihdr.insert(ihdr.end(), {8, 3, 0, 0, 0});
  png_chunk(b, "IHDR", ihdr);
  Bytes actl;
  be32(actl, 3);
  be32(actl, 0);
  png_chunk(b, "acTL", actl);
  png_chunk(b, "PLTE", Bytes{200, 10, 10, 10, 200, 10});
  uint32_t seq = 0;
  auto fctl = [&](uint32_t w, uint32_t h, uint32_t x, uint32_t y) {
    Bytes f;
    be32(f, seq++);
    be32(f, w);
    be32(f, h);
    be32(f, x);
    be32(f, y);
    be16(f, 1);
    be16(f, 10);
    f.push_back(0); // APNG_DISPOSE_OP_NONE
    f.push_back(0); // APNG_BLEND_OP_SOURCE
    png_chunk(b, "fcTL", f);
  };
  auto fdat = [&](const Bytes & raw) {
    Bytes f;
    be32(f, seq++);
    const Bytes z = zlib_stored(raw);
    f.insert(f.end(), z.begin(), z.end());
    png_chunk(b, "fdAT", f);
  };
  fctl(2, 2, 0, 0);
  png_chunk(b, "IDAT", zlib_stored(rows(damaged ? 3 : 1, 0, 0, 1)));
  fctl(1, 2, 0, 0);
  fdat(Bytes{0, 1, 0, 0});
  fctl(1, 1, 1, 1);
  fdat(Bytes{0, 0});
  png_chunk(b, "IEND", Bytes());
  return b;
}

/** LZW for a GIF of minimum code size 2: a Clear before every index, so each
 * code is three bits and the table never grows. */
Bytes lzw(const std::vector<uint8_t> & indices) {
  std::vector<uint32_t> codes;
  for (uint8_t i : indices) {
    codes.push_back(4u);
    codes.push_back(i);
  }
  codes.push_back(5u);
  Bytes out;
  uint32_t acc = 0, bits = 0;
  for (uint32_t c : codes) {
    acc |= c << bits;
    bits += 3;
    while (bits >= 8) {
      out.push_back((uint8_t)acc);
      acc >>= 8;
      bits -= 8;
    }
  }
  if (bits) {
    out.push_back((uint8_t)acc);
  }
  return out;
}

void gif_frame(Bytes & b, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
    const std::vector<uint8_t> & indices) {
  b.insert(b.end(), {0x21, 0xF9, 4, 0x04, 10, 0, 0, 0}); // Dispose: none.
  b.push_back(0x2C);
  le16(b, x);
  le16(b, y);
  le16(b, w);
  le16(b, h);
  b.push_back(0x00);
  b.push_back(2);
  const Bytes data = lzw(indices);
  b.push_back((uint8_t)data.size());
  b.insert(b.end(), data.begin(), data.end());
  b.push_back(0);
}

/** The same shape as apng(): a 2x2 GIF of three frames with a two-entry
 * table, whose frame 0 names index 3 when @p damaged (the pixel is not
 * drawn, a recovery). */
Bytes gif(bool damaged) {
  Bytes b = {'G', 'I', 'F', '8', '9', 'a'};
  le16(b, 2);
  le16(b, 2);
  b.insert(b.end(), {0x80, 0x00, 0x00, 200, 10, 10, 10, 200, 10});
  b.insert(b.end(), {0x21, 0xFF, 11, 'N', 'E', 'T', 'S', 'C', 'A', 'P', 'E',
      '2', '.', '0', 3, 1, 0, 0, 0});
  gif_frame(b, 0, 0, 2, 2, {(uint8_t)(damaged ? 3 : 1), 0, 0, 1});
  gif_frame(b, 0, 0, 1, 2, {1, 0});
  gif_frame(b, 1, 1, 1, 1, {0});
  b.push_back(0x3B);
  return b;
}

// --- WebP --------------------------------------------------------------------

struct Chunk {
  std::string fourcc;
  Bytes payload; ///< For ANMF: the 16-byte header only.
  std::vector<Chunk> sub;
};

void put_chunk(Bytes & out, const std::string & fourcc, const Bytes & payload) {
  out.insert(out.end(), fourcc.begin(), fourcc.end());
  le32(out, (uint32_t)payload.size());
  out.insert(out.end(), payload.begin(), payload.end());
  if (payload.size() & 1u) {
    out.push_back(0);
  }
}

std::vector<Chunk> parse(const Bytes & b, size_t at, size_t end) {
  std::vector<Chunk> out;
  while (at + 8 <= end) {
    Chunk c;
    c.fourcc.assign(b.begin() + (long)at, b.begin() + (long)at + 4);
    const uint32_t size = get_le32(b, at + 4);
    const size_t body = at + 8;
    if (c.fourcc == "ANMF") {
      c.payload.assign(b.begin() + (long)body, b.begin() + (long)body + 16);
      c.sub = parse(b, body + 16, body + size);
    }
    else {
      c.payload.assign(
          b.begin() + (long)body, b.begin() + (long)(body + size));
    }
    out.push_back(c);
    at = body + size + (size & 1u);
  }
  return out;
}

Bytes serialize(const std::vector<Chunk> & chunks) {
  Bytes out;
  for (const Chunk & c : chunks) {
    if (c.fourcc == "ANMF") {
      Bytes p = c.payload;
      const Bytes inner = serialize(c.sub);
      p.insert(p.end(), inner.begin(), inner.end());
      put_chunk(out, c.fourcc, p);
    }
    else {
      put_chunk(out, c.fourcc, c.payload);
    }
  }
  return out;
}

Bytes riff(const std::vector<Chunk> & chunks) {
  Bytes body = {'W', 'E', 'B', 'P'};
  const Bytes s = serialize(chunks);
  body.insert(body.end(), s.begin(), s.end());
  Bytes out = {'R', 'I', 'F', 'F'};
  le32(out, (uint32_t)body.size());
  out.insert(out.end(), body.begin(), body.end());
  return out;
}

GIMG_Raster * noise(uint32_t w, uint32_t h, uint32_t seed) {
  GIMG_Raster * r = nullptr;
  if (gimg_raster_create(w, h, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr,
          0, &r) != GIMG_OK) {
    return nullptr;
  }
  uint8_t * p = static_cast<uint8_t *>(gimg_raster_pixels(r));
  const size_t stride = gimg_raster_stride_bytes(r);
  for (uint32_t y = 0; y < h; y++) {
    for (uint32_t x = 0; x < w; x++) {
      uint8_t * px = p + y * stride + x * 4u;
      px[0] = (uint8_t)(seed * 40u + x * 9u);
      px[1] = (uint8_t)(y * 30u + seed * 7u);
      px[2] = (uint8_t)(200u - x * 5u - y);
      px[3] = 255u;
    }
  }
  return r;
}

/** A three-frame lossy WebP animation from this library's writer. */
Bytes webp_animation() {
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_create(&doc), GIMG_OK);
  EXPECT_EQ(gimg_doc_set_item_count(doc, 3), GIMG_OK);
  for (size_t i = 0; i < 3; i++) {
    EXPECT_EQ(GIMG_OK,
        gimg_item_set_raster(gimg_doc_item(doc, i), noise(8, 6, (uint32_t)i + 1)));
    EXPECT_EQ(GIMG_OK,
        gimg_item_set_frame_delay(gimg_doc_item(doc, i), 100, 1000));
  }
  GIMG_Save_Options o;
  gimg_save_options_default(&o);
  o.webp_lossless = GIMG_WEBP_COMPRESS_LOSSY;
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Report rep;
  gimg_save_report_default(&rep);
  EXPECT_EQ(gimg_doc_save(doc, out, "webp", &o, &rep), GIMG_OK);
  const void * p = nullptr;
  size_t n = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &p, &n));
  Bytes b(static_cast<const uint8_t *>(p), static_cast<const uint8_t *>(p) + n);
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
  return b;
}

// --- Decoding ----------------------------------------------------------------

struct Result {
  GIMG_Result r = GIMG_ERR_INTERNAL;
  uint64_t hash = 0;
  /** Each diagnostic as codec, item, part, offset, id, severity, text. */
  std::vector<std::string> diags;
  bool operator==(const Result & o) const {
    return r == o.r && hash == o.hash && diags == o.diags;
  }
};

GIMG_Doc * load(const Bytes & file, GIMG_Stream ** keep) {
  EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), keep), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_load(*keep, nullptr, nullptr, &doc), GIMG_OK);
  return doc;
}

Result decode(const GIMG_Doc * doc, size_t item) {
  Result out;
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  GIMG_Decode_Options o;
  gimg_decode_options_default(&o);
  o.diagnostics = &d;
  GIMG_Raster * r = nullptr;
  out.r = gimg_item_decode(gimg_doc_item(doc, item), &o, &r);
  if (r) {
    uint64_t h = 1469598103934665603ull;
    const uint8_t * p = static_cast<const uint8_t *>(gimg_raster_pixels(r));
    const size_t n = gimg_raster_stride_bytes(r) * gimg_raster_height(r);
    for (size_t i = 0; i < n; i++) {
      h = (h ^ p[i]) * 1099511628211ull;
    }
    out.hash = h;
    gimg_raster_destroy(r);
  }
  for (size_t i = 0; i < d.count; i++) {
    const GIMG_Diagnostic & g = d.items[i];
    out.diags.push_back(std::string(g.codec_name ? g.codec_name : "") + " " +
        std::to_string(g.item_index) + " " + std::to_string(g.part_index) +
        " " + std::to_string(g.offset) + " " +
        std::to_string(g.chunk_or_tag_id) + " " + std::to_string(g.severity) +
        " " + (g.recommended_action ? g.recommended_action : ""));
  }
  gimg_diagnostics_destroy(&d);
  return out;
}

/** Each frame decoded alone, in a document of its own. */
std::vector<Result> alone(const Bytes & file) {
  std::vector<Result> out;
  GIMG_Stream * s = nullptr;
  GIMG_Doc * probe = load(file, &s);
  const size_t n = probe ? gimg_doc_item_count(probe) : 0u;
  gimg_doc_destroy(probe);
  gimg_stream_destroy(s);
  for (size_t i = 0; i < n; i++) {
    GIMG_Stream * k = nullptr;
    GIMG_Doc * doc = load(file, &k);
    out.push_back(decode(doc, i));
    gimg_doc_destroy(doc);
    gimg_stream_destroy(k);
  }
  return out;
}

/** Decode @p file's frames from kThreads threads at once out of one loaded
 * document; the number of decodes that differ from @p expect. */
int contended(const Bytes & file, const std::vector<Result> & expect) {
  GIMG_Stream * s = nullptr;
  GIMG_Doc * shared = load(file, &s);
  std::atomic<int> wrong{0};
  run_together(kThreads, [&](int t) {
    uint32_t rng = 0x9E3779B9u * (uint32_t)(t + 1);
    for (int iter = 0; iter < 40; iter++) {
      const size_t i = next_random(rng) % expect.size();
      if (!(decode(shared, i) == expect[i])) {
        wrong++;
      }
    }
  });
  gimg_doc_destroy(shared);
  gimg_stream_destroy(s);
  return wrong.load();
}

void check(const Bytes & damaged, const Bytes & clean, const char * what) {
  SCOPED_TRACE(what);
  const std::vector<Result> want = alone(damaged);
  ASSERT_EQ(want.size(), 3u);
  for (size_t i = 0; i < want.size(); i++) {
    ASSERT_EQ(want[i].r, GIMG_OK) << "frame " << i;
    ASSERT_FALSE(want[i].diags.empty())
        << "frame " << i << " is drawn over frame 0, so it reports frame 0's "
                            "recovery";
  }
  EXPECT_EQ(contended(damaged, want), 0)
      << "a frame decoded differently, or reported different recoveries, "
         "under contention";
  const std::vector<Result> control = alone(clean);
  ASSERT_EQ(control.size(), 3u);
  for (const Result & r : control) {
    EXPECT_TRUE(r.diags.empty());
  }
  EXPECT_EQ(contended(clean, control), 0);
}

} // namespace

TEST(ThreadsRecoveryLogs, Gif) {
  check(gif(true), gif(false), "gif");
}

TEST(ThreadsRecoveryLogs, Apng) {
  check(apng(true), apng(false), "apng");
}

TEST(ThreadsRecoveryLogs, Webp) {
  const Bytes file = webp_animation();
  std::vector<Chunk> chunks = parse(file, 12, file.size());
  size_t anmf = 0;
  while (anmf < chunks.size() && chunks[anmf].fourcc != "ANMF") {
    anmf++;
  }
  ASSERT_LT(anmf, chunks.size()) << "the writer did not write an animation";
  // The writer marks every frame "do not blend", and a full-canvas frame
  // that does not blend is a key frame, drawn over nothing.  Frames 1 and 2
  // are made to blend (they are opaque, so the pixels are the same), which
  // puts them over frame 0 and its recovery.
  for (size_t i = anmf + 1; i < chunks.size(); i++) {
    if (chunks[i].fourcc == "ANMF") {
      chunks[i].payload[15] = (uint8_t)(chunks[i].payload[15] & ~2u);
    }
  }
  size_t vp8 = 0;
  std::vector<Chunk> & sub = chunks[anmf].sub;
  while (vp8 < sub.size() && sub[vp8].fourcc != "VP8 ") {
    vp8++;
  }
  ASSERT_LT(vp8, sub.size()) << "frame 0 is not lossy";
  const Bytes whole = riff(chunks);
  // The first cut of frame 0's bitstream that leaves a partition dry within
  // the allowance: it decodes, and says so.
  Bytes damaged;
  const Bytes original = sub[vp8].payload;
  for (size_t cut = 1; cut <= 32 && cut < original.size(); cut++) {
    sub[vp8].payload.assign(original.begin(), original.end() - (long)cut);
    const Bytes f = riff(chunks);
    GIMG_Stream * s = nullptr;
    GIMG_Doc * doc = load(f, &s);
    const Result r = decode(doc, 0);
    gimg_doc_destroy(doc);
    gimg_stream_destroy(s);
    if (r.r == GIMG_OK && !r.diags.empty()) {
      damaged = f;
      break;
    }
  }
  ASSERT_FALSE(damaged.empty()) << "no cut stayed within the allowance";
  check(damaged, whole, "webp");
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
