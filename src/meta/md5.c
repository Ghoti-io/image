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
 * MD5 as RFC 1321 section 3 defines it: the message padded with one bit, zeros
 * and its length in bits (little-endian) to a multiple of 512 bits, then four
 * rounds of sixteen operations per 512-bit block over four 32-bit words.
 * T[i] is the integer part of 2^32 * |sin(i + 1)|, as section 3.4 defines the
 * table, computed from that definition and checked by the section A.5 test
 * suite in the unit tests.
 */

#include <ghoti.io/image/macros.h>

#include <string.h>

#include "md5_internal.h"

static const uint32_t md5_t[64] = {
    0xD76AA478u, 0xE8C7B756u, 0x242070DBu, 0xC1BDCEEEu,
    0xF57C0FAFu, 0x4787C62Au, 0xA8304613u, 0xFD469501u,
    0x698098D8u, 0x8B44F7AFu, 0xFFFF5BB1u, 0x895CD7BEu,
    0x6B901122u, 0xFD987193u, 0xA679438Eu, 0x49B40821u,
    0xF61E2562u, 0xC040B340u, 0x265E5A51u, 0xE9B6C7AAu,
    0xD62F105Du, 0x02441453u, 0xD8A1E681u, 0xE7D3FBC8u,
    0x21E1CDE6u, 0xC33707D6u, 0xF4D50D87u, 0x455A14EDu,
    0xA9E3E905u, 0xFCEFA3F8u, 0x676F02D9u, 0x8D2A4C8Au,
    0xFFFA3942u, 0x8771F681u, 0x6D9D6122u, 0xFDE5380Cu,
    0xA4BEEA44u, 0x4BDECFA9u, 0xF6BB4B60u, 0xBEBFBC70u,
    0x289B7EC6u, 0xEAA127FAu, 0xD4EF3085u, 0x04881D05u,
    0xD9D4D039u, 0xE6DB99E5u, 0x1FA27CF8u, 0xC4AC5665u,
    0xF4292244u, 0x432AFF97u, 0xAB9423A7u, 0xFC93A039u,
    0x655B59C3u, 0x8F0CCC92u, 0xFFEFF47Du, 0x85845DD1u,
    0x6FA87E4Fu, 0xFE2CE6E0u, 0xA3014314u, 0x4E0811A1u,
    0xF7537E82u, 0xBD3AF235u, 0x2AD7D2BBu, 0xEB86D391u,
};

/** The left rotations of section 3.4, four per round. */
static const uint8_t md5_s[4][4] = {
    {7, 12, 17, 22}, {5, 9, 14, 20}, {4, 11, 16, 23}, {6, 10, 15, 21}};

static uint32_t md5_rotl(uint32_t x, unsigned n) {
  return (x << n) | (x >> (32u - n));
}

/** One 64-byte block into the state @p h (A, B, C, D). */
static void md5_block(uint32_t h[4], const uint8_t * p) {
  uint32_t x[16];
  for (unsigned i = 0; i < 16; i++) {
    x[i] = (uint32_t)p[4 * i] | ((uint32_t)p[4 * i + 1] << 8) |
        ((uint32_t)p[4 * i + 2] << 16) | ((uint32_t)p[4 * i + 3] << 24);
  }
  uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
  for (unsigned i = 0; i < 64; i++) {
    uint32_t f;
    unsigned k;
    switch (i / 16u) {
    case 0: // F(X,Y,Z) = XY v not(X) Z
      f = (b & c) | (~b & d);
      k = i;
      break;
    case 1: // G(X,Y,Z) = XZ v Y not(Z)
      f = (b & d) | (c & ~d);
      k = (5u * i + 1u) % 16u;
      break;
    case 2: // H(X,Y,Z) = X xor Y xor Z
      f = b ^ c ^ d;
      k = (3u * i + 5u) % 16u;
      break;
    default: // I(X,Y,Z) = Y xor (X v not(Z))
      f = c ^ (b | ~d);
      k = (7u * i) % 16u;
      break;
    }
    const uint32_t t = d;
    d = c;
    c = b;
    b = b + md5_rotl(a + f + md5_t[i] + x[k], md5_s[i / 16u][i % 4u]);
    a = t;
  }
  h[0] += a;
  h[1] += b;
  h[2] += c;
  h[3] += d;
}

void gimg_md5(const void * data, size_t len, uint8_t out[16]) {
  uint32_t h[4] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u};
  const uint8_t * p = (const uint8_t *)data;
  size_t left = len;
  while (left >= 64u) {
    md5_block(h, p);
    p += 64;
    left -= 64u;
  }
  // The last part, the 1 bit, zeros to 56 bytes mod 64, the bit length.
  uint8_t tail[128];
  memset(tail, 0, sizeof tail);
  if (left > 0u) {
    memcpy(tail, p, left);
  }
  tail[left] = 0x80u;
  const size_t n = left < 56u ? 64u : 128u;
  const uint64_t bits = (uint64_t)len * 8u;
  for (unsigned i = 0; i < 8; i++) {
    tail[n - 8u + i] = (uint8_t)(bits >> (8u * i));
  }
  md5_block(h, tail);
  if (n == 128u) {
    md5_block(h, tail + 64);
  }
  for (unsigned i = 0; i < 4; i++) {
    for (unsigned j = 0; j < 4; j++) {
      out[4 * i + j] = (uint8_t)(h[i] >> (8u * j));
    }
  }
}

void gimg_md5_hex(const void * data, size_t len, char out[33]) {
  static const char digits[] = "0123456789ABCDEF";
  uint8_t d[16];
  gimg_md5(data, len, d);
  for (unsigned i = 0; i < 16; i++) {
    out[2 * i] = digits[d[i] >> 4];
    out[2 * i + 1] = digits[d[i] & 15u];
  }
  out[32] = '\0';
}
