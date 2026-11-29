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
 * The OS/2 bitmap variants no second reference reads, on files built here
 * from pixel values the test chooses, by encoders written in this file from
 * the structures' definitions: the OS/2 1.x BITMAPCOREHEADER (12 bytes, 16-bit
 * dimensions, three-byte palette entries); the OS/2 2.x BITMAPCOREHEADER2 at
 * every size the format allows, 16 to 64 bytes in steps of four, with the
 * fields it stops short of taken as zero; its two compressions, RLE24 (4) and
 * Huffman 1D (3, ITU-T T.4's modified Huffman code, one-dimensional); RLE8
 * and RLE4 under it; and the 'BA' bitmap array, whose entries are bitmaps in
 * their own right and whose bfOffBits count from the start of the array.
 * Every pixel is compared exactly with the one the test put there.
 *
 * Two things here are not in any specification and are calibrated rather
 * than assumed:
 *
 * - **The T.4 code tables**, Tables 1 and 2 and the extended makeup codes,
 *   are typed in below. They are checked to be prefix-free with the Kraft
 *   sum they must share, and then used to decode bmpsuite's
 *   q/pal1huffmsb.bmp - written by an encoder that is not this library's -
 *   which must come out as its uncompressed twin g/pal1.bmp, pixel for pixel.
 *   That also settles which palette index T.4's "white" is (0) and "black"
 *   (1), which no BMP document says.
 * - **RLE24's syntax**, read by a decoder written here, must consume
 *   bmpsuite's q/rgb24rle24.bmp exactly, with one end-of-line for every row
 *   but the last and one end-of-bitmap; and this library must decode that
 *   file to the same pixels as that decoder.
 * - **RLE24's pixels**: that file is dithered rather than a twin of an
 *   uncompressed one, so it says how the stream is read and not which color
 *   a triple is. So every RLE24 picture here is also written as an
 *   uncompressed 24-bit BI_RGB twin, whose pixel order every reader of BMP
 *   agrees on, and the two must decode alike; and bmplib, a reader that is
 *   not this library, must read both as the picture the test chose, which
 *   it can only do if this file's RLE24 encoder writes what RLE24 means.
 *
 * A delta escape, and an end-of-line or end-of-bitmap before the picture is
 * covered, leave pixels the stream never defines, which this library reads
 * as transparent black by its own documented choice. One fixture has all
 * three, and compares its defined pixels with the twin and the rest with
 * that choice; every other fixture defines every pixel.
 */

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "../oracle_gate.h"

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

void set32(Bytes & b, size_t at, uint32_t v) {
  for (int k = 0; k < 4; k++) {
    b[at + (size_t)k] = (uint8_t)(v >> (8 * k));
  }
}

Bytes slurp(const std::string & path) {
  std::ifstream f(path, std::ios::binary);
  return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

std::string bmpsuite(const char * rel) {
  return std::string(GIMG_TEST_DATA_ROOT) + "/../../third_party/bmpsuite/" + rel;
}

struct Rgb {
  uint8_t r, g, b;
};

/** A picture as the test states it: one index (or color) per pixel, top row
 * first, and the palette its indices name. */
struct Picture {
  uint32_t w = 0, h = 0;
  unsigned bpp = 8;
  std::vector<uint32_t> index;  ///< for bpp <= 8
  std::vector<Rgb> color;       ///< for 24 bpp, and the palette otherwise
  /** What the decode must give: RGBA8, top row first. */
  Bytes expect() const {
    Bytes out;
    for (size_t i = 0; i < (size_t)w * h; i++) {
      const Rgb c = bpp == 24u ? color[i] : color[index[i]];
      out.push_back(c.r);
      out.push_back(c.g);
      out.push_back(c.b);
      out.push_back(255u);
    }
    return out;
  }
};

/** A palette of @p n entries, each distinct in every channel's first use. */
std::vector<Rgb> palette(size_t n, uint32_t salt) {
  std::vector<Rgb> p;
  for (size_t i = 0; i < n; i++) {
    p.push_back(Rgb{(uint8_t)((i * 251u / (n > 1 ? n - 1 : 1)) ^ (salt & 1u)),
        (uint8_t)(37u * i + 91u + salt), (uint8_t)(255u - (11u * i + salt) % 256u)});
  }
  return p;
}

uint32_t lcg(uint32_t & x) {
  x = 1664525u * x + 1013904223u;
  return x >> 16;
}

Picture indexed(uint32_t w, uint32_t h, unsigned bpp, uint32_t seed,
    size_t colors = 0) {
  Picture p;
  p.w = w;
  p.h = h;
  p.bpp = bpp;
  const size_t n = colors ? colors : ((size_t)1 << bpp);
  p.color = palette(n, seed);
  uint32_t s = seed;
  for (size_t i = 0; i < (size_t)w * h; i++) {
    p.index.push_back(lcg(s) % (uint32_t)n);
  }
  return p;
}

Picture truecolor(uint32_t w, uint32_t h, uint32_t seed, bool runs) {
  Picture p;
  p.w = w;
  p.h = h;
  p.bpp = 24;
  uint32_t s = seed;
  Rgb c{0, 0, 0};
  for (size_t i = 0; i < (size_t)w * h; i++) {
    // With runs, a pixel repeats the one before it two times in three, so
    // an encoder has both runs and literals to write.
    if (!runs || i == 0 || lcg(s) % 3u == 0u) {
      c = Rgb{(uint8_t)lcg(s), (uint8_t)lcg(s), (uint8_t)lcg(s)};
    }
    p.color.push_back(c);
  }
  return p;
}

/** The rows of @p p as stored uncompressed: bottom row first, each padded
 * to four bytes (the DIB row rule both OS/2 headers share). */
Bytes stored_rows(const Picture & p) {
  Bytes out;
  const size_t stride = (((size_t)p.w * p.bpp + 31u) / 32u) * 4u;
  for (uint32_t r = 0; r < p.h; r++) {
    const uint32_t y = p.h - 1u - r;
    Bytes row(stride, 0);
    for (uint32_t x = 0; x < p.w; x++) {
      const size_t i = (size_t)y * p.w + x;
      if (p.bpp == 24u) {
        row[3u * x] = p.color[i].b;
        row[3u * x + 1u] = p.color[i].g;
        row[3u * x + 2u] = p.color[i].r;
      } else {
        const size_t bit = (size_t)x * p.bpp;
        row[bit / 8u] |= (uint8_t)(p.index[i] << (8u - p.bpp - bit % 8u));
      }
    }
    out.insert(out.end(), row.begin(), row.end());
  }
  return out;
}

/** BITMAPFILEHEADER, with bfSize and bfOffBits filled in later. */
Bytes file_header() {
  Bytes b = {'B', 'M'};
  put32(b, 0);
  put32(b, 0);
  put32(b, 0);
  return b;
}

void finish(Bytes & b, size_t pixels_at, size_t base = 0) {
  set32(b, base + 2u, (uint32_t)(b.size() - base));
  set32(b, base + 10u, (uint32_t)pixels_at);
}

/** An OS/2 1.x bitmap: BITMAPCOREHEADER and RGBTRIPLE palette. */
Bytes core_file(const Picture & p) {
  Bytes b = file_header();
  put32(b, 12);
  put16(b, p.w);
  put16(b, p.h);
  put16(b, 1);
  put16(b, p.bpp);
  if (p.bpp <= 8u) {
    for (size_t i = 0; i < ((size_t)1 << p.bpp); i++) {
      const Rgb c = i < p.color.size() ? p.color[i] : Rgb{0, 0, 0};
      b.push_back(c.b);
      b.push_back(c.g);
      b.push_back(c.r);
    }
  }
  const size_t at = b.size();
  const Bytes rows = stored_rows(p);
  b.insert(b.end(), rows.begin(), rows.end());
  finish(b, at);
  return b;
}

/**
 * An OS/2 2.x bitmap: a BITMAPCOREHEADER2 of @p size bytes (16 to 64), the
 * fields past it absent; four-byte palette entries, as many as cclrUsed says
 * (when the header reaches it, and 2^bpp when it is zero or absent).
 */
Bytes os2v2_file(const Picture & p, uint32_t size, uint32_t compression,
    const Bytes & pixels, uint32_t clr_used = 0) {
  Bytes h;
  put32(h, size);
  put32(h, p.w);
  put32(h, p.h);
  put16(h, 1);
  put16(h, p.bpp);
  put32(h, compression);       // 16: ulCompression
  put32(h, (uint32_t)pixels.size());  // 20: cbImage
  put32(h, 2835);              // 24: cxResolution
  put32(h, 2835);              // 28: cyResolution
  put32(h, clr_used);          // 32: cclrUsed
  put32(h, 0);                 // 36: cclrImportant
  put16(h, 0);                 // 40: usUnits (pels per meter)
  put16(h, 0);                 // 42: usReserved
  put16(h, 0);                 // 44: usRecording (bottom up)
  put16(h, 0);                 // 46: usRendering (no halftoning)
  put32(h, 0);                 // 48: cSize1
  put32(h, 0);                 // 52: cSize2
  put32(h, 0);                 // 56: ulColorEncoding (RGB)
  put32(h, 0);                 // 60: ulIdentifier
  h.resize(size);
  EXPECT_TRUE(clr_used == 0u || size >= 36u);
  Bytes b = file_header();
  b.insert(b.end(), h.begin(), h.end());
  if (p.bpp <= 8u) {
    const size_t n = clr_used ? clr_used : ((size_t)1 << p.bpp);
    for (size_t i = 0; i < n; i++) {
      const Rgb c = i < p.color.size() ? p.color[i] : Rgb{0, 0, 0};
      b.push_back(c.b);
      b.push_back(c.g);
      b.push_back(c.r);
      b.push_back(0);
    }
  }
  const size_t at = b.size();
  b.insert(b.end(), pixels.begin(), pixels.end());
  finish(b, at);
  return b;
}

// ---------------------------------------------------------------------------
// RLE8, RLE4 and RLE24: encoded runs, absolute runs padded to sixteen bits,
// end of line, end of bitmap.
// ---------------------------------------------------------------------------

/** The value of pixel x of stored row r (bottom first) as one key. */
uint32_t key(const Picture & p, uint32_t x, uint32_t r) {
  const size_t i = (size_t)(p.h - 1u - r) * p.w + x;
  if (p.bpp == 24u) {
    return ((uint32_t)p.color[i].r << 16) | ((uint32_t)p.color[i].g << 8) | p.color[i].b;
  }
  return p.index[i];
}

void put_pixels(Bytes & b, const Picture & p, uint32_t r, uint32_t x0, uint32_t n) {
  if (p.bpp == 24u) {
    for (uint32_t x = x0; x < x0 + n; x++) {
      const uint32_t k = key(p, x, r);
      b.push_back((uint8_t)k);
      b.push_back((uint8_t)(k >> 8));
      b.push_back((uint8_t)(k >> 16));
    }
  } else if (p.bpp == 8u) {
    for (uint32_t x = x0; x < x0 + n; x++) {
      b.push_back((uint8_t)key(p, x, r));
    }
  } else {
    for (uint32_t x = x0; x < x0 + n; x += 2u) {
      const uint32_t hi = key(p, x, r);
      const uint32_t lo = x + 1u < x0 + n ? key(p, x + 1u, r) : 0u;
      b.push_back((uint8_t)((hi << 4) | lo));
    }
  }
}

/** RLE as the OS/2 and Windows bitmap documentation describes it: a run of
 * two or more equal pixels is encoded (RLE4 alternates the two nibbles of the
 * byte, so a run of equal pixels there needs both nibbles equal); three or
 * more pixels that do not repeat are an absolute run; one or two left over
 * are short encoded runs. */
void rle_span(Bytes & b, const Picture & p, uint32_t r, uint32_t x0, uint32_t x1) {
  const uint32_t limit = 255u;
  uint32_t x = x0;
  while (x < x1) {
    uint32_t run = 1;
    while (x + run < x1 && run < limit && key(p, x + run, r) == key(p, x, r)) {
      run++;
    }
    if (run >= 2u) {
      b.push_back((uint8_t)run);
      if (p.bpp == 24u) {
        put_pixels(b, p, r, x, 1);
      } else if (p.bpp == 8u) {
        b.push_back((uint8_t)key(p, x, r));
      } else {
        b.push_back((uint8_t)((key(p, x, r) << 4) | key(p, x, r)));
      }
      x += run;
      continue;
    }
    // Literals until the next pair of equal pixels.
    uint32_t lit = 1;
    while (x + lit < x1 && lit < limit &&
           !(x + lit + 1u < x1 && key(p, x + lit, r) == key(p, x + lit + 1u, r))) {
      lit++;
    }
    if (lit >= 3u) {
      b.push_back(0);
      b.push_back((uint8_t)lit);
      const size_t before = b.size();
      put_pixels(b, p, r, x, lit);
      if ((b.size() - before) & 1u) {
        b.push_back(0);  // absolute runs end on a sixteen-bit boundary
      }
      x += lit;
    } else {
      for (uint32_t k = 0; k < lit; k++) {
        b.push_back(1);
        if (p.bpp == 24u) {
          put_pixels(b, p, r, x + k, 1);
        } else if (p.bpp == 8u) {
          b.push_back((uint8_t)key(p, x + k, r));
        } else {
          b.push_back((uint8_t)(key(p, x + k, r) << 4));
        }
      }
      x += lit;
    }
  }
}

Bytes rle(const Picture & p) {
  Bytes b;
  for (uint32_t r = 0; r < p.h; r++) {
    rle_span(b, p, r, 0, p.w);
    b.push_back(0);
    b.push_back(r + 1u < p.h ? 0 : 1);  // end of line, or end of bitmap
  }
  return b;
}

/** A span of stored row @p r, pixels [x0, x1), that an RLE stream defines. */
struct Span {
  uint32_t r, x0, x1;
};

/**
 * An RLE stream that defines only @p spans, in stream order (rows bottom
 * first, left to right), getting from one to the next with the two escapes
 * that leave pixels undefined: end of line, which moves to the start of the
 * next row, and delta (0, 2, dx, dy), which moves dx right and dy rows on.
 * @p defined is set for every pixel the stream writes, top row first.
 */
Bytes rle_spans(const Picture & p, const std::vector<Span> & spans, std::vector<bool> * defined) {
  Bytes b;
  defined->assign((size_t)p.w * p.h, false);
  uint32_t x = 0, r = 0;
  for (const Span & s : spans) {
    EXPECT_TRUE(s.r > r || (s.r == r && s.x0 >= x)) << "spans out of stream order";
    while (r < s.r && !(s.x0 >= x && s.r - r <= 255u && s.x0 - x <= 255u)) {
      b.push_back(0);
      b.push_back(0);  // end of line
      r++;
      x = 0;
    }
    if (s.r != r || s.x0 != x) {
      b.push_back(0);
      b.push_back(2);
      b.push_back((uint8_t)(s.x0 - x));
      b.push_back((uint8_t)(s.r - r));
      r = s.r;
      x = s.x0;
    }
    rle_span(b, p, r, s.x0, s.x1);
    for (uint32_t k = s.x0; k < s.x1; k++) {
      (*defined)[(size_t)(p.h - 1u - r) * p.w + k] = true;
    }
    x = s.x1;
  }
  b.push_back(0);
  b.push_back(1);  // end of bitmap
  return b;
}

// ---------------------------------------------------------------------------
// ITU-T T.4 modified Huffman (one-dimensional) code
// ---------------------------------------------------------------------------

// Table 1 (terminating codes, run lengths 0 to 63), Table 2 (makeup codes,
// 64 to 1728) and the extended makeup codes (1792 to 2560) both colors share.
const char * const kWhiteTerm[64] = {"00110101", "000111", "0111", "1000",
    "1011", "1100", "1110", "1111", "10011", "10100", "00111", "01000",
    "001000", "000011", "110100", "110101", "101010", "101011", "0100111",
    "0001100", "0001000", "0010111", "0000011", "0000100", "0101000",
    "0101011", "0010011", "0100100", "0011000", "00000010", "00000011",
    "00011010", "00011011", "00010010", "00010011", "00010100", "00010101",
    "00010110", "00010111", "00101000", "00101001", "00101010", "00101011",
    "00101100", "00101101", "00000100", "00000101", "00001010", "00001011",
    "01010010", "01010011", "01010100", "01010101", "00100100", "00100101",
    "01011000", "01011001", "01011010", "01011011", "01001010", "01001011",
    "00110010", "00110011", "00110100"};
const char * const kBlackTerm[64] = {"0000110111", "010", "11", "10", "011",
    "0011", "0010", "00011", "000101", "000100", "0000100", "0000101",
    "0000111", "00000100", "00000111", "000011000", "0000010111",
    "0000011000", "0000001000", "00001100111", "00001101000", "00001101100",
    "00000110111", "00000101000", "00000010111", "00000011000",
    "000011001010", "000011001011", "000011001100", "000011001101",
    "000001101000", "000001101001", "000001101010", "000001101011",
    "000011010010", "000011010011", "000011010100", "000011010101",
    "000011010110", "000011010111", "000001101100", "000001101101",
    "000011011010", "000011011011", "000001010100", "000001010101",
    "000001010110", "000001010111", "000001100100", "000001100101",
    "000001010010", "000001010011", "000000100100", "000000110111",
    "000000111000", "000000100111", "000000101000", "000001011000",
    "000001011001", "000000101011", "000000101100", "000001011010",
    "000001100110", "000001100111"};
const char * const kWhiteMakeup[27] = {"11011", "10010", "010111", "0110111",
    "00110110", "00110111", "01100100", "01100101", "01101000", "01100111",
    "011001100", "011001101", "011010010", "011010011", "011010100",
    "011010101", "011010110", "011010111", "011011000", "011011001",
    "011011010", "011011011", "010011000", "010011001", "010011010",
    "011000", "010011011"};
const char * const kBlackMakeup[27] = {"0000001111", "000011001000",
    "000011001001", "000001011011", "000000110011", "000000110100",
    "000000110101", "0000001101100", "0000001101101", "0000001001010",
    "0000001001011", "0000001001100", "0000001001101", "0000001110010",
    "0000001110011", "0000001110100", "0000001110101", "0000001110110",
    "0000001110111", "0000001010010", "0000001010011", "0000001010100",
    "0000001010101", "0000001011010", "0000001011011", "0000001100100",
    "0000001100101"};
const char * const kExtendedMakeup[13] = {"00000001000", "00000001100",
    "00000001101", "000000010010", "000000010011", "000000010100",
    "000000010101", "000000010110", "000000010111", "000000011100",
    "000000011101", "000000011110", "000000011111"};
const char * const kEol = "000000000001";

/** Every code of one color, run length to code. */
std::map<uint32_t, std::string> codes(bool black) {
  std::map<uint32_t, std::string> m;
  for (uint32_t i = 0; i < 64u; i++) {
    m[i] = black ? kBlackTerm[i] : kWhiteTerm[i];
  }
  for (uint32_t i = 0; i < 27u; i++) {
    m[64u * (i + 1u)] = black ? kBlackMakeup[i] : kWhiteMakeup[i];
  }
  for (uint32_t i = 0; i < 13u; i++) {
    m[1792u + 64u * i] = kExtendedMakeup[i];
  }
  return m;
}

struct Bits {
  std::string s;
  void add(const std::string & c) { s += c; }
  Bytes bytes() const {  // most significant bit first, zero-filled
    Bytes out((s.size() + 7u) / 8u, 0);
    for (size_t i = 0; i < s.size(); i++) {
      if (s[i] == '1') {
        out[i / 8u] |= (uint8_t)(0x80u >> (i % 8u));
      }
    }
    return out;
  }
};

/** One run of @p len in a color: makeup codes of 2560 while more than 2560
 * remain past the last multiple of 64, then the makeup for that multiple,
 * then the terminating code (T.4 4.1.1). */
void run(Bits & out, const std::map<uint32_t, std::string> & t, uint32_t len) {
  while (len >= 2560u + 64u) {
    out.add(t.at(2560u));
    len -= 2560u;
  }
  if (len >= 64u) {
    out.add(t.at(len / 64u * 64u));
    len %= 64u;
  }
  out.add(t.at(len));
}

/** A 1-bit picture coded as T.4 one-dimensional lines, stored bottom row
 * first: an EOL before every line, white first (a line opening on black opens
 * with a white run of zero), white index 0 and black index 1, and six EOLs
 * (T.4's return to control) at the end. */
Bytes huffman(const Picture & p) {
  const auto white = codes(false), black = codes(true);
  Bits b;
  for (uint32_t r = 0; r < p.h; r++) {
    b.add(kEol);
    uint32_t x = 0;
    uint32_t color = 0;
    while (x < p.w) {
      uint32_t len = 0;
      while (x + len < p.w && key(p, x + len, r) == color) {
        len++;
      }
      run(b, color ? black : white, len);
      x += len;
      color ^= 1u;
    }
  }
  for (int k = 0; k < 6; k++) {
    b.add(kEol);
  }
  return b.bytes();
}

/** Decode T.4 one-dimensional lines (EOLs, with any fill before them,
 * skipped between lines) into rows of 0 (white) and 1 (black), stored order.
 * Returns false, with @p why, if a code matches nothing. */
bool unhuffman(const Bytes & data, uint32_t w, uint32_t h,
    std::vector<std::vector<uint8_t>> * rows, std::set<std::string> * used,
    size_t * eols, std::string * why) {
  std::string s;
  for (uint8_t byte : data) {
    for (int k = 7; k >= 0; k--) {
      s += ((byte >> k) & 1) ? '1' : '0';
    }
  }
  std::map<std::string, uint32_t> tw, tb;
  for (const auto & e : codes(false)) { tw[e.second] = e.first; }
  for (const auto & e : codes(true)) { tb[e.second] = e.first; }
  size_t i = 0;
  *eols = 0;
  for (uint32_t r = 0; r < h; r++) {
    // Fill bits are zeros before an EOL; an EOL is eleven zeros and a one.
    for (;;) {
      size_t z = i;
      while (z < s.size() && s[z] == '0') {
        z++;
      }
      if (z - i >= 11u && z < s.size()) {
        i = z + 1u;
        (*eols)++;
        continue;
      }
      break;
    }
    std::vector<uint8_t> row;
    uint8_t color = 0;
    while (row.size() < w) {
      const auto & t = color ? tb : tw;
      uint32_t len = 0;
      for (;;) {
        size_t l = 2;
        for (; l <= 13u; l++) {
          if (i + l <= s.size() && t.count(s.substr(i, l))) {
            break;
          }
        }
        if (l > 13u) {
          *why = "no code at bit " + std::to_string(i) + " of row " + std::to_string(r);
          return false;
        }
        const std::string c = s.substr(i, l);
        used->insert(std::string(color ? "b" : "w") + c);
        i += l;
        len += t.at(c);
        if (t.at(c) < 64u) {
          break;
        }
      }
      row.insert(row.end(), len, color);
      color ^= 1u;
    }
    if (row.size() != w) {
      *why = "row " + std::to_string(r) + " runs past the width";
      return false;
    }
    rows->push_back(row);
  }
  return true;
}

// ---------------------------------------------------------------------------
// Decoding with this library
// ---------------------------------------------------------------------------

/** Every item of @p file decoded to RGBA8, top row first; an empty result
 * with @p why on failure. */
std::vector<Bytes> decode(const Bytes & file, std::string * why) {
  std::vector<Bytes> out;
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory(file.data(), file.size(), &s) != GIMG_OK) {
    *why = "no stream";
    return out;
  }
  GIMG_Doc * doc = nullptr;
  GIMG_Diagnostics diag = GIMG_DIAGNOSTICS_INIT;
  GIMG_Result r = gimg_doc_load(s, nullptr, &diag, &doc);
  if (r != GIMG_OK) {
    *why = std::string("load: ") + gimg_result_string(r);
  } else if (diag.count) {
    *why = std::string("load reported: ") +
        (diag.items[0].recommended_action ? diag.items[0].recommended_action : "?");
    r = GIMG_ERR_CORRUPT;
  }
  gimg_diagnostics_destroy(&diag);
  for (size_t k = 0; r == GIMG_OK && k < gimg_doc_item_count(doc); k++) {
    GIMG_Raster * raster = nullptr;
    GIMG_Diagnostics dd = GIMG_DIAGNOSTICS_INIT;
    GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
    o.diagnostics = &dd;
    r = gimg_item_decode(gimg_doc_item(doc, k), &o, &raster);
    if (r == GIMG_OK && dd.count) {
      *why = "decode reported a recovery";
      r = GIMG_ERR_CORRUPT;
    }
    gimg_diagnostics_destroy(&dd);
    if (r != GIMG_OK) {
      if (why->empty()) {
        *why = std::string("decode: ") + gimg_result_string(r);
      }
      gimg_raster_destroy(raster);
      break;
    }
    const GIMG_Pixel_Format * f = gimg_raster_format(raster);
    Bytes px;
    if (f->channel_count != 4u || f->bits_per_channel[0] != 8u) {
      *why = "not RGBA8";
      r = GIMG_ERR_UNSUPPORTED;
    } else {
      const uint8_t * p = (const uint8_t *)gimg_raster_pixels_const(raster);
      for (uint32_t y = 0; y < gimg_raster_height(raster); y++) {
        const uint8_t * row = p + (size_t)y * gimg_raster_stride_bytes(raster);
        px.insert(px.end(), row, row + (size_t)gimg_raster_width(raster) * 4u);
      }
      out.push_back(px);
    }
    gimg_raster_destroy(raster);
  }
  if (doc) {
    gimg_doc_destroy(doc);
  }
  gimg_stream_destroy(s);
  if (r != GIMG_OK) {
    out.clear();
  }
  return out;
}

/** @p file decodes to one item equal to @p want. */
void expect_decodes_to(const Bytes & file, const Bytes & want, uint32_t w) {
  std::string why;
  const std::vector<Bytes> got = decode(file, &why);
  ASSERT_EQ(got.size(), 1u) << why;
  ASSERT_EQ(got[0].size(), want.size());
  for (size_t i = 0; i < want.size(); i += 4u) {
    if (std::memcmp(&got[0][i], &want[i], 4) != 0) {
      ADD_FAILURE() << "pixel " << (i / 4u) % w << "," << (i / 4u) / w << " is "
                    << (unsigned)got[0][i] << " " << (unsigned)got[0][i + 1u] << " "
                    << (unsigned)got[0][i + 2u] << " " << (unsigned)got[0][i + 3u]
                    << ", the file says " << (unsigned)want[i] << " "
                    << (unsigned)want[i + 1u] << " " << (unsigned)want[i + 2u]
                    << " " << (unsigned)want[i + 3u];
      return;
    }
  }
}

} // namespace

// ---------------------------------------------------------------------------
// Calibration
// ---------------------------------------------------------------------------

TEST(BmpOs2Calibration, TheT4TablesAreTwoPrefixFreeCodesOfOneKraftSum) {
  // Typed in, so checked: no code of one color is a prefix of another (EOL
  // included), and the sum of 2^-length over each color's codes and EOL is
  // the same for both - 1 - 15/4096, the space T.4 leaves unassigned. A
  // code typed one bit long or short, or a digit swapped into a prefix of
  // its neighbour, breaks one or the other.
  for (bool black : {false, true}) {
    SCOPED_TRACE(black ? "black" : "white");
    std::vector<std::string> all;
    for (const auto & e : codes(black)) {
      all.push_back(e.second);
    }
    all.push_back(kEol);
    EXPECT_EQ(all.size(), 64u + 27u + 13u + 1u);
    double kraft = 0.0;
    for (const std::string & a : all) {
      kraft += 1.0 / (double)(1ull << a.size());
      for (const std::string & b : all) {
        if (&a != &b) {
          EXPECT_FALSE(b.compare(0, a.size(), a) == 0) << a << " is a prefix of " << b;
        }
      }
    }
    EXPECT_DOUBLE_EQ(kraft, 1.0 - 15.0 / 4096.0);
  }
}

TEST(BmpOs2Calibration, BmpsuitesHuffmanFileDecodesByTheseTablesToItsUncompressedTwin) {
  const Bytes q = slurp(bmpsuite("q/pal1huffmsb.bmp"));
  const Bytes g = slurp(bmpsuite("g/pal1.bmp"));
  ASSERT_GT(q.size(), 100u) << "bmpsuite is not fetched (tools/oracle/fetch.sh)";
  ASSERT_GT(g.size(), 100u);
  auto u32 = [](const Bytes & b, size_t at) {
    return (uint32_t)b[at] | ((uint32_t)b[at + 1] << 8) | ((uint32_t)b[at + 2] << 16) |
        ((uint32_t)b[at + 3] << 24);
  };
  const uint32_t w = u32(q, 18), h = u32(q, 22);
  ASSERT_EQ(u32(q, 30), 3u) << "not compression 3";
  ASSERT_EQ(u32(q, 14), 64u) << "not an OS/2 2.x header";
  std::vector<std::vector<uint8_t>> rows;
  std::set<std::string> used;
  size_t eols = 0;
  std::string why;
  ASSERT_TRUE(unhuffman(Bytes(q.begin() + u32(q, 10), q.end()), w, h, &rows, &used,
      &eols, &why)) << why;
  // q's palette is white then black; g's is black then white. Compared as
  // colors, through each file's own palette, the two must be one picture.
  const size_t qpal = 14u + 64u, gpal = 14u + u32(g, 14);
  const size_t stride = ((w + 31u) / 32u) * 4u;
  const uint32_t goff = u32(g, 10);
  size_t wrong = 0;
  for (uint32_t r = 0; r < h; r++) {
    for (uint32_t x = 0; x < w; x++) {
      const uint32_t gi = (g[goff + r * stride + x / 8u] >> (7u - x % 8u)) & 1u;
      if (std::memcmp(&q[qpal + 4u * rows[r][x]], &g[gpal + 4u * gi], 3) != 0) {
        wrong++;
      }
    }
  }
  EXPECT_EQ(wrong, 0u) << "of " << (size_t)w * h << " pixels";
  EXPECT_EQ(eols, (size_t)h) << "one EOL before every line";
  std::printf("bmpsuite q/pal1huffmsb.bmp (%ux%u) read by these tables as "
      "g/pal1.bmp, using %zu distinct codes, white index 0 and black index 1\n",
      w, h, used.size());
  // And this library reads it the same.
  std::vector<Bytes> ours = decode(q, &why);
  ASSERT_EQ(ours.size(), 1u) << why;
  wrong = 0;
  for (uint32_t r = 0; r < h; r++) {
    const uint32_t y = h - 1u - r;  // stored bottom row first
    for (uint32_t x = 0; x < w; x++) {
      const uint8_t * mine = &ours[0][((size_t)y * w + x) * 4u];
      const uint8_t * entry = &q[qpal + 4u * rows[r][x]];  // B, G, R
      if (mine[0] != entry[2] || mine[1] != entry[1] || mine[2] != entry[0] ||
          mine[3] != 255u) {
        wrong++;
      }
    }
  }
  EXPECT_EQ(wrong, 0u) << "this library and these tables read the file differently";
}

TEST(BmpOs2Calibration, BmpsuitesRle24FileIsReadByTheSyntaxAsThisLibraryReadsIt) {
  const Bytes q = slurp(bmpsuite("q/rgb24rle24.bmp"));
  ASSERT_GT(q.size(), 100u) << "bmpsuite is not fetched (tools/oracle/fetch.sh)";
  auto u32 = [&](size_t at) {
    return (uint32_t)q[at] | ((uint32_t)q[at + 1] << 8) | ((uint32_t)q[at + 2] << 16) |
        ((uint32_t)q[at + 3] << 24);
  };
  const uint32_t w = u32(18), h = u32(22);
  ASSERT_EQ(u32(30), 4u);
  ASSERT_EQ(u32(14), 64u);
  const size_t off = u32(10);
  std::vector<Rgb> img((size_t)w * h, Rgb{0, 0, 0});
  std::vector<bool> set((size_t)w * h, false);
  size_t i = off, eol = 0, eob = 0, deltas = 0;
  uint32_t x = 0, r = 0;
  auto put = [&](Rgb c) {
    if (x < w && r < h) {
      img[(size_t)(h - 1u - r) * w + x] = c;
      set[(size_t)(h - 1u - r) * w + x] = true;
    }
    x++;
  };
  while (i + 1u < q.size() && eob == 0u) {
    const uint8_t n = q[i], c = q[i + 1];
    if (n) {
      ASSERT_LE(i + 4u, q.size());
      const Rgb v{q[i + 3], q[i + 2], q[i + 1]};
      for (unsigned k = 0; k < n; k++) { put(v); }
      i += 4u;
      continue;
    }
    i += 2u;
    if (c == 0u) { x = 0; r++; eol++; }
    else if (c == 1u) { eob++; }
    else if (c == 2u) { deltas++; i += 2u; }
    else {
      for (unsigned k = 0; k < c; k++, i += 3u) { put(Rgb{q[i + 2], q[i + 1], q[i]}); }
      if ((c * 3u) & 1u) { i++; }
    }
  }
  EXPECT_EQ(i, q.size()) << "the stream is not consumed exactly";
  EXPECT_EQ(eol, (size_t)h - 1u);
  EXPECT_EQ(eob, 1u);
  EXPECT_EQ(deltas, 0u);
  for (bool b : set) { ASSERT_TRUE(b) << "a pixel the stream does not define"; }
  std::string why;
  const std::vector<Bytes> ours = decode(q, &why);
  ASSERT_EQ(ours.size(), 1u) << why;
  size_t wrong = 0;
  for (size_t k = 0; k < img.size(); k++) {
    if (ours[0][4u * k] != img[k].r || ours[0][4u * k + 1u] != img[k].g ||
        ours[0][4u * k + 2u] != img[k].b || ours[0][4u * k + 3u] != 255u) {
      wrong++;
    }
  }
  EXPECT_EQ(wrong, 0u) << "of " << img.size();
}

// ---------------------------------------------------------------------------
// Fixtures
// ---------------------------------------------------------------------------

TEST(BmpOs2Spec, CoreHeaderAtEveryDepthAndRowPadding) {
  for (unsigned bpp : {1u, 4u, 8u, 24u}) {
    for (uint32_t w : {1u, 2u, 3u, 5u, 8u, 9u, 17u, 33u}) {
      for (uint32_t h : {1u, 3u}) {
        SCOPED_TRACE("core header, " + std::to_string(bpp) + " bpp, " +
            std::to_string(w) + "x" + std::to_string(h));
        const Picture p = bpp == 24u ? truecolor(w, h, w * 31u + h, false)
                                     : indexed(w, h, bpp, w * 7u + h + bpp);
        expect_decodes_to(core_file(p), p.expect(), w);
      }
    }
  }
}

TEST(BmpOs2Spec, Os2v2HeaderAtEverySizeFromSixteenToSixtyFour) {
  const Picture p = indexed(7, 5, 8, 99);
  for (uint32_t size = 16; size <= 64; size += 4) {
    SCOPED_TRACE("BITMAPCOREHEADER2 of " + std::to_string(size) + " bytes");
    expect_decodes_to(os2v2_file(p, size, 0, stored_rows(p)), p.expect(), p.w);
  }
}

TEST(BmpOs2Spec, Os2v2HeaderAtEveryDepthAndAShortPalette) {
  for (unsigned bpp : {1u, 4u, 8u, 24u}) {
    for (uint32_t size : {16u, 24u, 64u}) {
      SCOPED_TRACE(std::to_string(bpp) + " bpp, header " + std::to_string(size));
      const Picture p = bpp == 24u ? truecolor(13, 4, bpp + size, false)
                                   : indexed(13, 4, bpp, bpp + size);
      expect_decodes_to(os2v2_file(p, size, 0, stored_rows(p)), p.expect(), p.w);
    }
  }
  // cclrUsed of 20: a palette of 20 four-byte entries, and the pixels after
  // them, every index under 20.
  const Picture p = indexed(11, 6, 8, 5, 20);
  expect_decodes_to(os2v2_file(p, 64, 0, stored_rows(p), 20), p.expect(), p.w);
}

TEST(BmpOs2Spec, Rle24) {
  for (uint32_t w : {1u, 2u, 3u, 4u, 7u, 40u, 300u}) {
    for (bool runs : {false, true}) {
      for (uint32_t size : {20u, 44u, 64u}) {
        SCOPED_TRACE("RLE24, " + std::to_string(w) + " wide, " +
            (runs ? "runs" : "literals") + ", header " + std::to_string(size));
        const Picture p = truecolor(w, 5, w + (runs ? 1000u : 0u), runs);
        expect_decodes_to(os2v2_file(p, size, 4, rle(p)), p.expect(), p.w);
      }
    }
  }
}

TEST(BmpOs2Spec, Rle8AndRle4UnderAnOs2v2Header) {
  for (unsigned bpp : {4u, 8u}) {
    for (uint32_t w : {1u, 3u, 6u, 31u, 300u}) {
      SCOPED_TRACE("RLE" + std::to_string(bpp) + ", " + std::to_string(w) + " wide");
      Picture p = indexed(w, 4, bpp, w * 3u + bpp);
      // Runs: copy a pixel onto its right neighbour two times in three.
      uint32_t s = w;
      for (size_t i = 1; i < p.index.size(); i++) {
        if (i % w && lcg(s) % 3u) { p.index[i] = p.index[i - 1u]; }
      }
      expect_decodes_to(os2v2_file(p, 64, bpp == 8u ? 1u : 2u, rle(p)), p.expect(), p.w);
    }
  }
}

TEST(BmpOs2Spec, Huffman1D) {
  // Widths across the code's boundaries: under one makeup (63), one makeup
  // exactly (64), the last Table 2 makeup (1728), the first extended one
  // (1792), the last (2560) and past it, where a run takes 2560 and more.
  for (uint32_t w : {1u, 8u, 63u, 64u, 65u, 127u, 1728u, 1792u, 2560u, 2561u, 2700u, 5200u}) {
    SCOPED_TRACE("Huffman 1D, " + std::to_string(w) + " wide");
    Picture p;
    p.w = w;
    p.h = 4;
    p.bpp = 1;
    p.color = {Rgb{250, 10, 20}, Rgb{5, 30, 240}};
    uint32_t s = w;
    for (uint32_t y = 0; y < p.h; y++) {
      for (uint32_t x = 0; x < w; x++) {
        // Row 0 all white; row 1 opens black; rows 2 and 3 random runs.
        uint32_t v = 0;
        if (y == 1) { v = x < w / 2u + 1u ? 1u : 0u; }
        if (y >= 2) { v = (lcg(s) % (y == 2 ? 97u : 5u)) == 0u ? 1u - (x ? p.index.back() : 0u) : (x ? p.index.back() : 0u); }
        p.index.push_back(v);
      }
    }
    expect_decodes_to(os2v2_file(p, 64, 3, huffman(p)), p.expect(), p.w);
  }
}

TEST(BmpOs2Spec, ABitmapArrayIsAsManyItemsAsItHasEntries) {
  // Three renderings of one size of picture, each a bitmap in its own right:
  // an OS/2 1.x 8-bit, an OS/2 2.x 24-bit RLE24 under a 64-byte header, and
  // an OS/2 2.x 4-bit under a 16-byte one. Each entry's bfOffBits counts from
  // the start of the array.
  const Picture a = indexed(9, 6, 8, 1);
  const Picture b = truecolor(9, 6, 2, true);
  const Picture c = indexed(9, 6, 4, 3);
  const std::vector<Bytes> entries = {core_file(a), os2v2_file(b, 64, 4, rle(b)),
      os2v2_file(c, 16, 0, stored_rows(c))};
  Bytes file;
  for (size_t k = 0; k < entries.size(); k++) {
    const size_t at = file.size();
    file.push_back('B');
    file.push_back('A');
    put32(file, 14);  // cbSize
    put32(file, 0);   // offNext, below
    put16(file, 0);   // cxDisplay
    put16(file, 0);   // cyDisplay
    const size_t base = file.size();
    file.insert(file.end(), entries[k].begin(), entries[k].end());
    // The entry's bfOffBits, restated from the start of the array.
    const uint32_t off = (uint32_t)entries[k][10] | ((uint32_t)entries[k][11] << 8) |
        ((uint32_t)entries[k][12] << 16) | ((uint32_t)entries[k][13] << 24);
    set32(file, base + 10u, (uint32_t)(base + off));
    if (k + 1u < entries.size()) {
      set32(file, at + 6u, (uint32_t)file.size());
    }
  }
  std::string why;
  const std::vector<Bytes> got = decode(file, &why);
  ASSERT_EQ(got.size(), 3u) << why;
  EXPECT_EQ(got[0], a.expect());
  EXPECT_EQ(got[1], b.expect());
  EXPECT_EQ(got[2], c.expect());
}

// ---------------------------------------------------------------------------
// RLE24 against an uncompressed rendering of the same picture
// ---------------------------------------------------------------------------

namespace {

/** tests/out/bmp-os2-spec, spelled without a ".." so that a recorded
 * question names the same path however it is keyed. */
std::string rle24_out_dir() {
  return (std::filesystem::path(GIMG_TEST_OUT_PNG).parent_path() / "bmp-os2-spec").string();
}

/** What bmplib, a decoder that is not this library, makes of @p path: RGBA8,
 * top row first, or empty with @p why when it would not read it. */
Bytes ask_bmplib(const std::string & path, uint32_t w, uint32_t h, std::string * why) {
  const std::string root = oracle_gate::repo_root();
  oracle_gate::Call call;
  call.reference = "bmplib";
  call.scratch = {rle24_out_dir()};
  call.argv = {root + "/tests/tools/bmp-oracle/build/dump_bmp_pixels_bmplib", path};
  call.stdout_path = path + ".bmplib";
  call.stderr_path = path + ".bmplib.err";
  if (oracle_gate::run(call, why) != 0) {
    if (why->empty()) { *why = std::string((std::istreambuf_iterator<char>(std::ifstream(call.stderr_path).rdbuf())), {}); }
    return {};
  }
  const Bytes blob = slurp(call.stdout_path);
  auto u32 = [&](size_t at) {
    return (uint32_t)blob[at] | ((uint32_t)blob[at + 1] << 8) | ((uint32_t)blob[at + 2] << 16) |
        ((uint32_t)blob[at + 3] << 24);
  };
  if (blob.size() < 12u || std::memcmp(blob.data(), "BMPO", 4) != 0 || u32(4) != w ||
      u32(8) != h || blob.size() != 12u + (size_t)w * h * 4u) {
    *why = "bmplib wrote no raster of the file's size";
    return {};
  }
  return Bytes(blob.begin() + 12, blob.end());
}

/** One RLE24 case: the picture, the stream, and which pixels it defines. */
struct Rle24Case {
  std::string name;
  Picture p;
  Bytes rle24;   ///< under a 64-byte BITMAPCOREHEADER2, ulCompression 4
  Bytes twin;    ///< the same picture, BI_RGB, under a 40-byte header
  std::vector<bool> defined;
};

std::vector<Rle24Case> rle24_cases() {
  std::vector<Rle24Case> out;
  for (uint32_t w : {1u, 2u, 3u, 4u, 7u, 40u, 300u}) {
    for (bool runs : {false, true}) {
      Rle24Case c;
      c.name = "rle24_" + std::to_string(w) + (runs ? "_runs" : "_literals");
      c.p = truecolor(w, 5, w * 7u + (runs ? 1u : 0u), runs);
      c.rle24 = os2v2_file(c.p, 64, 4, rle(c.p));
      c.defined.assign((size_t)w * c.p.h, true);
      out.push_back(c);
    }
  }
  // Undefined pixels: a row ended early by an end of line, a delta along a
  // row, a delta onto a later row, and the rows an end of bitmap never
  // reaches. Stored rows count from the bottom.
  {
    Rle24Case c;
    c.name = "rle24_gaps";
    c.p = truecolor(23, 7, 77, true);
    c.rle24 = os2v2_file(c.p, 64, 4,
        rle_spans(c.p, {{0, 0, 23}, {1, 0, 9}, {2, 0, 5}, {2, 12, 23}, {3, 0, 17}, {4, 20, 23}, {5, 3, 11}},
            &c.defined));
    out.push_back(c);
  }
  for (Rle24Case & c : out) {
    // Header 40 with BI_RGB is the Windows BITMAPINFOHEADER: the first forty
    // bytes of BITMAPCOREHEADER2 are laid out the same way.
    c.twin = os2v2_file(c.p, 40, 0, stored_rows(c.p));
  }
  return out;
}

} // namespace

ORACLE_SENTINEL(BmpOs2Spec, bmplib)

TEST(BmpOs2Spec, Rle24DecodesAsItsUncompressedTwin) {
  // The pixels of an RLE24 run or absolute run are stored as an uncompressed
  // 24-bit pixel is, blue, green, red (the RGB2 order of the OS/2 2.x bitmap
  // structures, which BITMAPINFOHEADER's 24-bit rows share): the same
  // picture written both ways must decode to the same pixels, every pixel
  // the stream defines. The ones it does not define keep the raster's
  // zeroed value, this library's documented choice (bmp.md, the deviations
  // table), and are transparent black.
  for (const Rle24Case & c : rle24_cases()) {
    SCOPED_TRACE(c.name);
    std::string why;
    const std::vector<Bytes> a = decode(c.rle24, &why);
    ASSERT_EQ(a.size(), 1u) << why;
    const std::vector<Bytes> b = decode(c.twin, &why);
    ASSERT_EQ(b.size(), 1u) << why;
    ASSERT_EQ(b[0], c.p.expect()) << "the uncompressed twin";
    const Bytes want = c.p.expect();
    size_t defined = 0;
    for (size_t i = 0; i < c.defined.size(); i++) {
      if (c.defined[i]) {
        defined++;
        ASSERT_EQ(0, std::memcmp(&a[0][4u * i], &b[0][4u * i], 4))
            << "pixel " << i % c.p.w << "," << i / c.p.w << " differs from the twin";
      } else {
        const uint8_t zero[4] = {0, 0, 0, 0};
        ASSERT_EQ(0, std::memcmp(&a[0][4u * i], zero, 4))
            << "pixel " << i % c.p.w << "," << i / c.p.w << " is not in the stream";
      }
    }
    if (c.name == "rle24_gaps") {
      EXPECT_EQ(defined, 23u + 9u + 5u + 11u + 17u + 3u + 8u);
    }
  }
}

TEST(BmpOs2Spec, BmplibReadsTheseRle24FilesAsTheirTwins) {
  // The encoder above, judged by a reader that is not this library: bmplib
  // must read each RLE24 file as the picture the test chose, and each twin
  // likewise, so the stream's pixel order and the twin's are not merely
  // agreeing with each other.
  if (!oracle_gate::reachable("bmplib")) {
    GTEST_SKIP() << "the sentinel above has already failed the run";
  }
  {
    std::error_code ec;
    std::filesystem::remove_all(rle24_out_dir(), ec);
    ASSERT_TRUE(std::filesystem::create_directories(rle24_out_dir(), ec)) << rle24_out_dir();
  }
  size_t files = 0, pixels = 0;
  for (const Rle24Case & c : rle24_cases()) {
    SCOPED_TRACE(c.name);
    const Bytes want = c.p.expect();
    for (int which = 0; which < 2; which++) {
      const std::string path = rle24_out_dir() + "/" + c.name + (which ? "_twin.bmp" : ".bmp");
      const Bytes & file = which ? c.twin : c.rle24;
      std::ofstream(path, std::ios::binary).write((const char *)file.data(), (std::streamsize)file.size());
      std::string why;
      const Bytes got = ask_bmplib(path, c.p.w, c.p.h, &why);
      ASSERT_FALSE(got.empty()) << path << ": " << why;
      files++;
      for (size_t i = 0; i < c.defined.size(); i++) {
        if (which == 0 && !c.defined[i]) {
          // bmplib leaves an undefined pixel alone over a zeroed buffer
          // (the dumper's default); its alpha says nothing for a 24-bit file.
          EXPECT_TRUE(got[4u * i] == 0u && got[4u * i + 1u] == 0u && got[4u * i + 2u] == 0u)
              << "bmplib wrote pixel " << i % c.p.w << "," << i / c.p.w;
          continue;
        }
        pixels++;
        ASSERT_EQ(0, std::memcmp(&got[4u * i], &want[4u * i], 4))
            << (which ? "twin" : "RLE24") << " pixel " << i % c.p.w << "," << i / c.p.w
            << ": bmplib reads " << (unsigned)got[4u * i] << " " << (unsigned)got[4u * i + 1u]
            << " " << (unsigned)got[4u * i + 2u] << ", the test chose "
            << (unsigned)want[4u * i] << " " << (unsigned)want[4u * i + 1u] << " "
            << (unsigned)want[4u * i + 2u];
      }
    }
  }
  std::printf("bmplib: %zu files, %zu pixels as chosen\n  %s\n", files, pixels,
      oracle_gate::provenance("bmplib").c_str());
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
