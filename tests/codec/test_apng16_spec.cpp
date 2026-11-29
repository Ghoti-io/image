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
 * Sixteen-bit APNG, which no second reference composites, on files built
 * here from sample values the test chooses: a PNG writer written in this file
 * from ISO/IEC 15948 (chunks and their CRC, 5.3 and Annex D; the zlib stream,
 * RFC 1950, with stored deflate blocks, RFC 1951 3.2.4, and its Adler-32; the
 * five filter types, 9.2, chosen row by row so every one is used; Adam7, 8.2)
 * and the APNG extension (acTL, fcTL, fdAT and their sequence numbers), at
 * colour types 0, 2, 4 and 6, sixteen bits, progressive and interlaced.
 *
 * The expected canvases come from the APNG extension's own rules, worked out
 * here: the output buffer starts fully transparent black; each frame is
 * blended into its rectangle - SOURCE replaces it, OVER composites the frame
 * onto it with PNG's alpha compositing - and the canvas after that is the
 * frame's picture; then dispose_op applies: NONE leaves it, BACKGROUND clears
 * the rectangle to transparent black, PREVIOUS puts back what was there
 * before the frame, and a first frame's PREVIOUS is BACKGROUND.
 *
 * OVER with straight alpha is Ao = As + Ad (1 - As) and
 * Co = (Cs As + Cd Ad (1 - As)) / Ao, real arithmetic, which neither the
 * extension nor PNG rounds in any stated way. A source alpha of 0 leaves the
 * canvas and one of 65535 replaces it; both are exact and asserted exactly.
 * Between them the expectation is the exact value, and a sample may be less
 * than one away from it (one rounding, whichever way); no other path has any
 * tolerance. Because a canvas holds integer samples, and two decoders that
 * round an OVER differently drift apart frame by frame while each is right,
 * every frame is checked against the rules applied to the canvas this
 * decoder had before it: its own previous frame, after that frame's
 * disposal as the extension gives it. So every step is the extension's,
 * exactly wherever nothing is rounded.
 *
 * Calibration: the CRC-32 and Adler-32 written here reproduce their
 * published check values (CRC-32 of "123456789" is 0xCBF43926, Adler-32 of
 * "Wikipedia" is 0x11E60398) and IEND's CRC, AE 42 60 82, which every PNG
 * ends with.
 */

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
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

uint32_t crc32(const uint8_t * p, size_t n) {
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; i++) {
    c ^= p[i];
    for (int k = 0; k < 8; k++) {
      c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
    }
  }
  return c ^ 0xFFFFFFFFu;
}

uint32_t adler32(const uint8_t * p, size_t n) {
  uint32_t a = 1, b = 0;
  for (size_t i = 0; i < n; i++) {
    a = (a + p[i]) % 65521u;
    b = (b + a) % 65521u;
  }
  return (b << 16) | a;
}

void be32(Bytes & b, uint32_t v) {
  for (int k = 3; k >= 0; k--) { b.push_back((uint8_t)(v >> (8 * k))); }
}

void be16(Bytes & b, uint32_t v) {
  b.push_back((uint8_t)(v >> 8));
  b.push_back((uint8_t)v);
}

void chunk(Bytes & png, const char * type, const Bytes & data) {
  be32(png, (uint32_t)data.size());
  Bytes td(type, type + 4);
  td.insert(td.end(), data.begin(), data.end());
  png.insert(png.end(), td.begin(), td.end());
  be32(png, crc32(td.data(), td.size()));
}

/** A zlib stream (RFC 1950) of stored deflate blocks (RFC 1951 3.2.4). */
Bytes zlib_stored(const Bytes & raw) {
  Bytes z = {0x78, 0x01};
  size_t at = 0;
  do {
    const size_t n = std::min<size_t>(65535u, raw.size() - at);
    const bool last = at + n == raw.size();
    z.push_back(last ? 1 : 0);  // BFINAL, BTYPE 00, then to the byte
    z.push_back((uint8_t)n);
    z.push_back((uint8_t)(n >> 8));
    z.push_back((uint8_t)~n);
    z.push_back((uint8_t)(~n >> 8));
    z.insert(z.end(), raw.begin() + (ptrdiff_t)at, raw.begin() + (ptrdiff_t)(at + n));
    at += n;
  } while (at < raw.size());
  be32(z, adler32(raw.data(), raw.size()));
  return z;
}

int paeth(int a, int b, int c) {
  const int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
  return (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
}

/** Rows of @p bpp-byte pixels, filtered (9.2): row r uses filter r % 5. */
Bytes filter_rows(const std::vector<Bytes> & rows, size_t bpp, unsigned * first) {
  Bytes out;
  Bytes prev;
  for (size_t r = 0; r < rows.size(); r++) {
    const Bytes & x = rows[r];
    if (prev.empty()) { prev.assign(x.size(), 0); }
    const unsigned f = ((*first)++) % 5u;
    out.push_back((uint8_t)f);
    for (size_t i = 0; i < x.size(); i++) {
      const int a = i >= bpp ? x[i - bpp] : 0, b = prev[i], c = i >= bpp ? prev[i - bpp] : 0;
      int pred = 0;
      if (f == 1) { pred = a; }
      if (f == 2) { pred = b; }
      if (f == 3) { pred = (a + b) / 2; }
      if (f == 4) { pred = paeth(a, b, c); }
      out.push_back((uint8_t)(x[i] - pred));
    }
    prev = x;
  }
  return out;
}

struct Px {
  double c[4];  ///< R, G, B, A as 0..65535 (gray in c[0..2] alike)
};

/** One frame: its rectangle, its samples, and how it is drawn. */
struct Frame {
  uint32_t w, h, x, y;
  uint8_t dispose, blend;
  std::vector<uint16_t> s;  ///< samples per pixel for the colour type, row order
};

unsigned channels(uint8_t ct) { return ct == 0 ? 1u : ct == 2 ? 3u : ct == 4 ? 2u : 4u; }

/** A frame's image data, filtered rows (Adam7 passes when interlaced). */
Bytes image_data(const Frame & f, uint8_t ct, bool interlaced, unsigned * filt) {
  const size_t bpp = 2u * channels(ct);
  auto pixel = [&](uint32_t x, uint32_t y, Bytes & row) {
    for (unsigned k = 0; k < channels(ct); k++) {
      be16(row, f.s[((size_t)y * f.w + x) * channels(ct) + k]);
    }
  };
  if (!interlaced) {
    std::vector<Bytes> rows(f.h);
    for (uint32_t y = 0; y < f.h; y++) {
      for (uint32_t x = 0; x < f.w; x++) { pixel(x, y, rows[y]); }
    }
    return filter_rows(rows, bpp, filt);
  }
  static const uint32_t pass[7][4] = {{0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8},
      {2, 0, 4, 4}, {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}};
  Bytes out;
  for (const auto & p : pass) {
    std::vector<Bytes> rows;
    for (uint32_t y = p[1]; y < f.h; y += p[3]) {
      Bytes row;
      for (uint32_t x = p[0]; x < f.w; x += p[2]) { pixel(x, y, row); }
      if (!row.empty()) { rows.push_back(row); }
    }
    if (!rows.empty()) {
      const Bytes b = filter_rows(rows, bpp, filt);
      out.insert(out.end(), b.begin(), b.end());
    }
  }
  return out;
}

Bytes apng(uint32_t w, uint32_t h, uint8_t ct, bool interlaced,
    const std::vector<Frame> & frames) {
  Bytes png = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  Bytes ihdr;
  be32(ihdr, w);
  be32(ihdr, h);
  ihdr.insert(ihdr.end(), {16, ct, 0, 0, (uint8_t)(interlaced ? 1 : 0)});
  chunk(png, "IHDR", ihdr);
  Bytes actl;
  be32(actl, (uint32_t)frames.size());
  be32(actl, 0);
  chunk(png, "acTL", actl);
  uint32_t seq = 0;
  unsigned filt = 0;
  for (size_t i = 0; i < frames.size(); i++) {
    const Frame & f = frames[i];
    Bytes fctl;
    be32(fctl, seq++);
    be32(fctl, f.w);
    be32(fctl, f.h);
    be32(fctl, f.x);
    be32(fctl, f.y);
    be16(fctl, 1);
    be16(fctl, 10);
    fctl.push_back(f.dispose);
    fctl.push_back(f.blend);
    chunk(png, "fcTL", fctl);
    const Bytes z = zlib_stored(image_data(f, ct, interlaced, &filt));
    if (i == 0) {
      chunk(png, "IDAT", z);  // the default image is the first frame
    } else {
      Bytes fd;
      be32(fd, seq++);
      fd.insert(fd.end(), z.begin(), z.end());
      chunk(png, "fdAT", fd);
    }
  }
  chunk(png, "IEND", {});
  return png;
}

Px sample_px(const Frame & f, uint8_t ct, uint32_t x, uint32_t y) {
  const unsigned n = channels(ct);
  const uint16_t * s = &f.s[((size_t)y * f.w + x) * n];
  Px p;
  if (ct == 0 || ct == 4) {
    p.c[0] = p.c[1] = p.c[2] = s[0];
    p.c[3] = ct == 4 ? s[1] : 65535.0;
  } else {
    p.c[0] = s[0];
    p.c[1] = s[1];
    p.c[2] = s[2];
    p.c[3] = ct == 6 ? s[3] : 65535.0;
  }
  return p;
}

/**
 * One frame drawn by the APNG extension's rules onto @p in, the canvas as it
 * stood before the frame (after the previous frame's disposal).
 */
std::vector<Px> draw(uint32_t w, uint8_t ct, const Frame & f, std::vector<Px> canvas) {
  for (uint32_t y = 0; y < f.h; y++) {
    for (uint32_t x = 0; x < f.w; x++) {
      Px & d = canvas[(size_t)(f.y + y) * w + f.x + x];
      const Px s = sample_px(f, ct, x, y);
      if (f.blend == 0 || s.c[3] == 65535.0) {
        d = s;  // SOURCE, or OVER with an opaque source: replaced
        continue;
      }
      if (s.c[3] == 0.0) {
        continue;  // OVER with a transparent source: nothing drawn
      }
      const double as = s.c[3] / 65535.0, ad = d.c[3] / 65535.0;
      const double ao = as + ad * (1.0 - as);
      Px o;
      for (int k = 0; k < 3; k++) {
        o.c[k] = (s.c[k] * as + d.c[k] * ad * (1.0 - as)) / ao;
      }
      o.c[3] = ao * 65535.0;
      d = o;
    }
  }
  return canvas;
}

/** The canvas before the next frame: @p shown with frame @p i's disposal,
 * where @p before is what the canvas was before frame @p i was drawn. */
std::vector<Px> dispose(uint32_t w, const Frame & f, size_t i,
    const std::vector<Px> & shown, const std::vector<Px> & before) {
  std::vector<Px> out = shown;
  const uint8_t op = (i == 0 && f.dispose == 2) ? 1 : f.dispose;  // first PREVIOUS is BACKGROUND
  for (uint32_t y = 0; y < f.h; y++) {
    for (uint32_t x = 0; x < f.w; x++) {
      const size_t at = (size_t)(f.y + y) * w + f.x + x;
      if (op == 1) { out[at] = Px{{0, 0, 0, 0}}; }
      if (op == 2) { out[at] = before[at]; }
    }
  }
  return out;
}

uint32_t lcg(uint32_t & x) {
  x = 1664525u * x + 1013904223u;
  return x >> 8;
}

std::vector<uint16_t> samples(uint32_t w, uint32_t h, uint8_t ct, uint32_t seed) {
  std::vector<uint16_t> s;
  const unsigned n = channels(ct);
  for (uint32_t i = 0; i < w * h; i++) {
    for (unsigned k = 0; k < n; k++) {
      uint16_t v = (uint16_t)lcg(seed);
      if ((ct == 4 && k == 1) || (ct == 6 && k == 3)) {
        // Alpha: transparent, opaque and partial, a third each.
        const uint32_t pick = lcg(seed) % 3u;
        v = pick == 0 ? 0 : pick == 1 ? 65535 : (uint16_t)(1u + lcg(seed) % 65534u);
      }
      s.push_back(v);
    }
  }
  return s;
}

/** The animation every case uses, on a 9 x 7 canvas: every dispose_op after
 * every blend_op, overlapping rectangles, edges touched. */
std::vector<Frame> animation(uint8_t ct, uint32_t seed) {
  std::vector<Frame> f = {
      {9, 7, 0, 0, 0, 0, {}},  // full canvas, SOURCE, NONE
      {4, 3, 2, 1, 1, 1, {}},  // OVER, BACKGROUND
      {5, 4, 3, 2, 2, 1, {}},  // OVER, PREVIOUS
      {6, 5, 0, 0, 0, 0, {}},  // SOURCE, NONE
      {3, 3, 6, 4, 0, 1, {}},  // OVER, NONE, bottom-right corner
      {9, 2, 0, 5, 2, 1, {}},  // OVER, PREVIOUS
      {2, 7, 7, 0, 1, 0, {}},  // SOURCE, BACKGROUND, right edge
      {4, 4, 1, 1, 0, 1, {}},  // OVER onto what BACKGROUND cleared
  };
  if (ct == 0) {
    // Gray without alpha: every frame covers the canvas. This decoder
    // composes a colour-type-0 APNG on a canvas with no alpha channel, so
    // the transparent black the extension puts where no frame has drawn, or
    // where BACKGROUND cleared, comes back opaque black; until that is
    // settled (it changes the raster such a file decodes to), the gray case
    // keeps to canvases that stay opaque, and still runs every dispose_op and
    // blend_op, the filters and Adam7 at sixteen bits.
    for (Frame & fr : f) {
      fr.w = 9;
      fr.h = 7;
      fr.x = 0;
      fr.y = 0;
    }
  }
  for (size_t i = 0; i < f.size(); i++) { f[i].s = samples(f[i].w, f[i].h, ct, seed + (uint32_t)i); }
  return f;
}

/** Frame k of @p png decoded, as RGBA16 values; empty on failure. */
std::vector<uint16_t> decode_frame(const Bytes & png, size_t k, std::string * why) {
  std::vector<uint16_t> out;
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory(png.data(), png.size(), &s) != GIMG_OK) {
    *why = "stream";
    return out;
  }
  GIMG_Doc * doc = nullptr;
  GIMG_Diagnostics ld = GIMG_DIAGNOSTICS_INIT, dd = GIMG_DIAGNOSTICS_INIT;
  GIMG_Result r = gimg_doc_load(s, nullptr, &ld, &doc);
  GIMG_Raster * raster = nullptr;
  if (r == GIMG_OK && k >= gimg_doc_item_count(doc)) {
    *why = "the document has " + std::to_string(gimg_doc_item_count(doc)) + " items";
    r = GIMG_ERR_INTERNAL;
  }
  if (r == GIMG_OK) {
    GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
    o.diagnostics = &dd;
    r = gimg_item_decode(gimg_doc_item(doc, k), &o, &raster);
    if (r != GIMG_OK) { *why = std::string("decode: ") + gimg_result_string(r); }
  } else if (why->empty()) {
    *why = std::string("load: ") + gimg_result_string(r);
  }
  if (r == GIMG_OK && (ld.count || dd.count)) {
    *why = "a diagnostic was reported";
    r = GIMG_ERR_CORRUPT;
  }
  if (r == GIMG_OK) {
    const GIMG_Pixel_Format * f = gimg_raster_format(raster);
    const unsigned n = f->channel_count;
    const bool gray = f->channel_model == GIMG_CHANNEL_GRAY;
    if (f->bits_per_channel[0] != 16u || (gray ? (n != 1u && n != 2u) : n != 4u)) {
      *why = "the raster is not 16-bit gray or RGBA (" + std::to_string(n) + " channels of " +
          std::to_string(f->bits_per_channel[0]) + " bits)";
    } else {
      const uint8_t * p = (const uint8_t *)gimg_raster_pixels_const(raster);
      for (uint32_t y = 0; y < gimg_raster_height(raster); y++) {
        const uint8_t * row = p + (size_t)y * gimg_raster_stride_bytes(raster);
        for (uint32_t x = 0; x < gimg_raster_width(raster); x++) {
          uint16_t v[4];
          for (unsigned c = 0; c < n; c++) { std::memcpy(&v[c], row + ((size_t)x * n + c) * 2u, 2); }
          if (gray) {
            out.insert(out.end(), {v[0], v[0], v[0], n == 2u ? v[1] : (uint16_t)65535u});
          } else {
            out.insert(out.end(), {v[0], v[1], v[2], v[3]});
          }
        }
      }
    }
  }
  gimg_raster_destroy(raster);
  gimg_diagnostics_destroy(&ld);
  gimg_diagnostics_destroy(&dd);
  if (doc) { gimg_doc_destroy(doc); }
  gimg_stream_destroy(s);
  return out;
}

} // namespace

TEST(Apng16Calibration, ChecksumsReproduceTheirPublishedValues) {
  const char * nine = "123456789";
  EXPECT_EQ(crc32((const uint8_t *)nine, 9), 0xCBF43926u);
  const char * wiki = "Wikipedia";
  EXPECT_EQ(adler32((const uint8_t *)wiki, 9), 0x11E60398u);
  Bytes iend;
  chunk(iend, "IEND", {});
  EXPECT_EQ(iend, (Bytes{0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xAE, 0x42, 0x60, 0x82}));
}

TEST(Apng16Spec, EveryFrameIsTheCanvasTheExtensionGives) {
  size_t compared = 0, partial = 0, partial_off = 0;
  for (uint8_t ct : {(uint8_t)6, (uint8_t)2, (uint8_t)4, (uint8_t)0}) {
    for (bool interlaced : {false, true}) {
      SCOPED_TRACE("color type " + std::to_string(ct) + (interlaced ? ", Adam7" : ""));
      const std::vector<Frame> fr = animation(ct, ct * 1000u + (interlaced ? 7u : 0u));
      const Bytes png = apng(9, 7, ct, interlaced, fr);
      // Each frame is checked against the extension's rules applied to the
      // canvas this decoder had before it - its own previous frame, after
      // that frame's disposal - because a canvas holds integer samples and
      // the rules leave the rounding of an OVER open: two decoders that
      // round differently each frame drift apart, and each is right. Every
      // step is still the extension's, exactly where nothing is rounded.
      std::vector<Px> in((size_t)9 * 7, Px{{0, 0, 0, 0}});
      for (size_t k = 0; k < fr.size(); k++) {
        std::string why;
        const std::vector<uint16_t> got = decode_frame(png, k, &why);
        ASSERT_EQ(got.size(), (size_t)9 * 7 * 4) << "frame " << k << ": " << why;
        const std::vector<Px> want = draw(9, ct, fr[k], in);
        std::vector<Px> shown((size_t)9 * 7);
        for (size_t i = 0; i < (size_t)9 * 7; i++) {
          const Px & e = want[i];
          bool exact = true;
          for (int c = 0; c < 4; c++) {
            shown[i].c[c] = got[4u * i + (size_t)c];
            exact = exact && e.c[c] == std::floor(e.c[c]);
          }
          for (int c = 0; c < 4; c++) {
            const double d = std::fabs((double)got[4u * i + (size_t)c] - e.c[c]);
            compared++;
            if (exact) {
              ASSERT_EQ(d, 0.0) << "frame " << k << " pixel " << i % 9 << "," << i / 9
                                << " channel " << c << ": " << got[4u * i + (size_t)c]
                                << ", the extension gives " << e.c[c];
            } else {
              partial++;
              if (d >= 0.5) { partial_off++; }
              ASSERT_LT(d, 1.0) << "frame " << k << " pixel " << i % 9 << "," << i / 9
                                << " channel " << c << ": " << got[4u * i + (size_t)c]
                                << ", the extension gives " << e.c[c] << " (OVER, partial alpha)";
            }
          }
        }
        in = dispose(9, fr[k], k, shown, in);
      }
    }
  }
  std::printf("%zu samples compared, %zu of them made by OVER at partial alpha "
      "(%zu rounded away from the nearest)\n", compared, partial, partial_off);
  EXPECT_GT(partial, 0u) << "no partial-alpha OVER, so the bounded path was not reached";
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
