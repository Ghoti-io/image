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
 * Arithmetic-coded JPEG (T.81 Annex D, with the statistical models of F.1.4
 * and H.1.4), which no second reference decodes, on files written here by an
 * encoder built from T.81: the QM coder of Annex D (its Table D.2
 * probability estimation, conditional exchange, carry resolution with
 * stacked 0xFF bytes, and byte stuffing), the DC and AC models of F.1.4
 * (conditioning on the previous DC difference through DAC's L and U, the
 * Kx split of the AC magnitude contexts, the AC sign at a fixed probability)
 * and the lossless model of H.1.4 (conditioning on the differences to the
 * left and above).
 *
 * Calibration, before anything is asked of this library:
 *
 * - the coder reproduces the code string T.81 prints for its own test sequence
 *   (Annex K, K.4.1) from its 256 decisions;
 * - a decoder written beside the encoder, sharing its models, reads files
 *   written by encoders that are not this library's: lossless_arith_gray.jpg,
 *   from the ISO reference codec, must decode to that codec's decode of it
 *   exactly, and re-encoding those samples must give its entropy-coded
 *   segment byte for byte; arith_gray_64x64.jpg and arith_gray12_64x64.jpg,
 *   from libjpeg-turbo, must decode to coefficients whose T.81
 *   reconstruction is within one of this library's decode (which the
 *   libjpeg-turbo comparison checks), and re-encoding those coefficients must
 *   give their entropy-coded segments byte for byte.
 *
 * Then the fixtures: lossless frames (SOF11) at precisions 2, 8, 12 and 16,
 * every predictor 1 to 7, point transforms, restart intervals, gray and
 * three components, which must decode exactly; and sequential DCT frames
 * (SOF9) at 8 and 12 bits, gray and three components, with restart
 * intervals, whose expected samples are T.81's reconstruction of the
 * coefficients the test chose, in double precision (A.3.3), with the
 * tolerance of test_jpeg_dct12_spec.cpp: one, on no more than 6% of samples.
 */

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "jpeg_spec_common.h"

namespace {

using jpeg_spec::Bytes;

// ---------------------------------------------------------------------------
// The QM coder (T.81 Annex D)
// ---------------------------------------------------------------------------

/** Table D.2: Qe, the next index after an MPS and after an LPS, and whether
 * an LPS switches the sense of the MPS. */
struct QeRow {
  uint16_t qe;
  uint8_t nmps, nlps, sw;
};
const QeRow kQe[113] = {{0x5A1D, 1, 1, 1}, {0x2586, 2, 14, 0}, {0x1114, 3, 16, 0},
    {0x080B, 4, 18, 0}, {0x03D8, 5, 20, 0}, {0x01DA, 6, 23, 0}, {0x00E5, 7, 25, 0},
    {0x006F, 8, 28, 0}, {0x0036, 9, 30, 0}, {0x001A, 10, 33, 0}, {0x000D, 11, 35, 0},
    {0x0006, 12, 9, 0}, {0x0003, 13, 10, 0}, {0x0001, 13, 12, 0}, {0x5A7F, 15, 15, 1},
    {0x3F25, 16, 36, 0}, {0x2CF2, 17, 38, 0}, {0x207C, 18, 39, 0}, {0x17B9, 19, 40, 0},
    {0x1182, 20, 42, 0}, {0x0CEF, 21, 43, 0}, {0x09A1, 22, 45, 0}, {0x072F, 23, 46, 0},
    {0x055C, 24, 48, 0}, {0x0406, 25, 49, 0}, {0x0303, 26, 51, 0}, {0x0240, 27, 52, 0},
    {0x01B1, 28, 54, 0}, {0x0144, 29, 56, 0}, {0x00F5, 30, 57, 0}, {0x00B7, 31, 59, 0},
    {0x008A, 32, 60, 0}, {0x0068, 33, 62, 0}, {0x004E, 34, 63, 0}, {0x003B, 35, 32, 0},
    {0x002C, 9, 33, 0}, {0x5AE1, 37, 37, 1}, {0x484C, 38, 64, 0}, {0x3A0D, 39, 65, 0},
    {0x2EF1, 40, 67, 0}, {0x261F, 41, 68, 0}, {0x1F33, 42, 69, 0}, {0x19A8, 43, 70, 0},
    {0x1518, 44, 72, 0}, {0x1177, 45, 73, 0}, {0x0E74, 46, 74, 0}, {0x0BFB, 47, 75, 0},
    {0x09F8, 48, 77, 0}, {0x0861, 49, 78, 0}, {0x0706, 50, 79, 0}, {0x05CD, 51, 48, 0},
    {0x04DE, 52, 50, 0}, {0x040F, 53, 50, 0}, {0x0363, 54, 51, 0}, {0x02D4, 55, 52, 0},
    {0x025C, 56, 53, 0}, {0x01F8, 57, 54, 0}, {0x01A4, 58, 55, 0}, {0x0160, 59, 56, 0},
    {0x0125, 60, 57, 0}, {0x00F6, 61, 58, 0}, {0x00CB, 62, 59, 0}, {0x00AB, 63, 61, 0},
    {0x008F, 32, 61, 0}, {0x5B12, 65, 65, 1}, {0x4D04, 66, 80, 0}, {0x412C, 67, 81, 0},
    {0x37D8, 68, 82, 0}, {0x2FE8, 69, 83, 0}, {0x293C, 70, 84, 0}, {0x2379, 71, 86, 0},
    {0x1EDF, 72, 87, 0}, {0x1AA9, 73, 87, 0}, {0x174E, 74, 72, 0}, {0x1424, 75, 72, 0},
    {0x119C, 76, 74, 0}, {0x0F6B, 77, 74, 0}, {0x0D51, 78, 75, 0}, {0x0BB6, 79, 77, 0},
    {0x0A40, 48, 77, 0}, {0x5832, 81, 80, 1}, {0x4D1C, 82, 88, 0}, {0x438E, 83, 89, 0},
    {0x3BDD, 84, 90, 0}, {0x34EE, 85, 91, 0}, {0x2EAE, 86, 92, 0}, {0x299A, 87, 93, 0},
    {0x2516, 71, 86, 0}, {0x5570, 89, 88, 1}, {0x4CA9, 90, 95, 0}, {0x44D9, 91, 96, 0},
    {0x3E22, 92, 97, 0}, {0x3824, 93, 99, 0}, {0x32B4, 94, 99, 0}, {0x2E17, 86, 93, 0},
    {0x56A8, 96, 95, 1}, {0x4F46, 97, 101, 0}, {0x47E5, 98, 102, 0}, {0x41CF, 99, 103, 0},
    {0x3C3D, 100, 104, 0}, {0x375E, 93, 99, 0}, {0x5231, 102, 105, 0}, {0x4C0F, 103, 106, 0},
    {0x4639, 104, 107, 0}, {0x415E, 99, 103, 0}, {0x5627, 106, 105, 1}, {0x50E7, 107, 108, 0},
    {0x4B85, 103, 109, 0}, {0x5597, 109, 110, 0}, {0x504F, 107, 111, 0}, {0x5A10, 111, 110, 1},
    {0x5522, 109, 112, 0}, {0x59EB, 111, 112, 1}};

/** One statistics bin: an index into Table D.2 and the sense of the MPS. A
 * fixed bin keeps Qe = 0x5A1D and never adapts (F.1.4.4.2's AC sign). */
struct Bin {
  uint8_t index = 0;
  uint8_t mps = 0;
};

class QmEncoder {
public:
  QmEncoder() : a_(0x10000u), c_(0), ct_(11), st_(0) {}

  void code(Bin & s, int d, bool fixed = false) {
    const uint32_t qe = kQe[s.index].qe;
    a_ -= qe;
    if (d != s.mps) {  // Code_LPS (D.1.4)
      if (a_ >= qe) {
        c_ += a_;
        a_ = qe;
      }
      if (!fixed) {
        if (kQe[s.index].sw) { s.mps = (uint8_t)(1 - s.mps); }
        s.index = kQe[s.index].nlps;
      }
      renorm();
    } else if (a_ < 0x8000u) {  // Code_MPS (D.1.5), when it renormalizes
      if (a_ < qe) {
        c_ += a_;
        a_ = qe;
      }
      if (!fixed) { s.index = kQe[s.index].nmps; }
      renorm();
    }
  }

  /** Flush (D.1.8): the final bits cleared, the last bytes out, and the
   * trailing zero bytes dropped, since a decoder reads zeros past the end. */
  Bytes finish() {
    uint32_t t = c_ + a_ - 1u;
    t &= 0xFFFF0000u;
    if (t < c_) { t += 0x8000u; }
    c_ = t;
    c_ <<= ct_;
    byte_out();
    c_ <<= 8;
    byte_out();
    // Stacked 0xFF bytes still pending end in a marker-free zero region and
    // are written out as such.
    while (st_) {
      out_.push_back(0xFF);
      out_.push_back(0x00);
      st_--;
    }
    while (!out_.empty() && out_.back() == 0x00 &&
           !(out_.size() >= 2u && out_[out_.size() - 2u] == 0xFF)) {
      out_.pop_back();
    }
    return out_;
  }

private:
  void renorm() {
    do {
      a_ <<= 1;
      c_ <<= 1;
      if (--ct_ == 0) {
        byte_out();
        ct_ = 8;
      }
    } while (a_ < 0x8000u);
  }

  /** Byte_out (D.1.6): a carry into the bytes already written, 0xFF bytes
   * held back until it is known whether a carry reaches them. */
  void byte_out() {
    const uint32_t t = c_ >> 19;
    if (t > 0xFFu) {
      EXPECT_FALSE(out_.empty()) << "a carry with no byte to take it";
      if (!out_.empty()) {
        out_.back()++;
        if (out_.back() == 0xFF) { out_.push_back(0x00); }  // Stuff_0
      }
      while (st_) {  // the stacked 0xFFs became 0x00 under the carry
        out_.push_back(0x00);
        st_--;
      }
      EXPECT_NE(t & 0xFFu, 0xFFu) << "a byte that could take a later carry";
      out_.push_back((uint8_t)t);
    } else if (t == 0xFFu) {
      st_++;
    } else {
      while (st_) {
        out_.push_back(0xFF);
        out_.push_back(0x00);
        st_--;
      }
      out_.push_back((uint8_t)t);
    }
    c_ &= 0x7FFFFu;
  }

  uint32_t a_, c_;
  int ct_;
  uint32_t st_;
  Bytes out_;
};

class QmDecoder {
public:
  explicit QmDecoder(const Bytes & data) : d_(data) {
    // Initdec (D.2.7): two bytes into C's upper half.
    c_ = 0;
    byte_in();
    c_ <<= 8;
    byte_in();
    c_ <<= 8;
    ct_ = 0;
    a_ = 0x10000u;
  }

  int decode(Bin & s, bool fixed = false) {
    const uint32_t qe = kQe[s.index].qe;
    a_ -= qe;
    int d;
    if ((c_ >> 16) < a_) {
      if (a_ >= 0x8000u) { return s.mps; }
      // MPS_exchange
      if (a_ < qe) {
        d = 1 - s.mps;
        lps(s, fixed);
      } else {
        d = s.mps;
        if (!fixed) { s.index = kQe[s.index].nmps; }
      }
    } else {
      // LPS_exchange
      c_ -= a_ << 16;
      if (a_ < qe) {
        d = s.mps;
        if (!fixed) { s.index = kQe[s.index].nmps; }
      } else {
        d = 1 - s.mps;
        lps(s, fixed);
      }
      a_ = qe;
    }
    do {  // Renorm_d
      if (ct_ == 0) {
        byte_in();
        ct_ = 8;
      }
      a_ <<= 1;
      c_ <<= 1;
      ct_--;
    } while (a_ < 0x8000u);
    return d;
  }

  size_t consumed() const { return at_; }

private:
  void lps(Bin & s, bool fixed) {
    if (fixed) { return; }
    if (kQe[s.index].sw) { s.mps = (uint8_t)(1 - s.mps); }
    s.index = kQe[s.index].nlps;
  }

  /** Byte_in (D.2.9): a stuffed zero is skipped; at a marker, or past the
   * data, zeros are read. */
  void byte_in() {
    uint32_t b = 0;
    if (at_ < d_.size()) {
      b = d_[at_];
      if (b == 0xFF) {
        if (at_ + 1u < d_.size() && d_[at_ + 1u] == 0x00) {
          at_ += 2u;
        } else {
          b = 0;  // a marker: stay on it and read zeros
        }
      } else {
        at_++;
      }
    }
    c_ += b << 8;
  }

  const Bytes & d_;
  size_t at_ = 0;
  uint32_t c_ = 0, a_ = 0;
  int ct_ = 0;
};

// ---------------------------------------------------------------------------
// The models (F.1.4.4, H.1.4.3), one routine each for both directions
// ---------------------------------------------------------------------------

/** Encodes or decodes each decision; the models below are written once, so
 * the decoder that reads other encoders' files is the encoder's own model. */
struct Coder {
  QmEncoder * enc = nullptr;
  QmDecoder * dec = nullptr;
  int bit(Bin & s, int d, bool fixed = false) {
    if (enc) {
      enc->code(s, d, fixed);
      return d;
    }
    return dec->decode(s, fixed);
  }
};

/** The conditioning category of a previous difference (F.1.4.4.1.2), from
 * DAC's L and U: 0 zero (up to 2^(L-1) in magnitude, exactly zero when L is
 * 0), 1 and 2 small positive and negative (up to 2^U), 3 and 4 large. */
int category(int v, int L, int U) {
  const int m = v < 0 ? -v : v;
  const int zero = L == 0 ? 0 : 1 << (L - 1);
  if (m <= zero) { return 0; }
  if (m <= (1 << U)) { return v > 0 ? 1 : 2; }
  return v > 0 ? 3 : 4;
}

/**
 * The magnitude of a nonzero value less one, Sz (F.1.4.4.1.3 and .2): its
 * first decision (Sz > 0) at @p at; then the magnitude category, one
 * decision per power of two, the first at X1 = @p x1 and the rest at X2 =
 * @p x2 onwards; then the bits below the leading one, each at the context
 * that ended the category plus 14 (the M contexts). DC has X1 = 20, X2 = 21;
 * AC has X1 at its own SP bin and X2 at 189 or 217 (Table F.5); lossless
 * coding has DC's shape at 100 or 129 (H.1.4.3).
 */
int magnitude(Coder & c, std::vector<Bin> & st, int at, int x1, int x2, int sz) {
  if (c.bit(st[(size_t)at], sz > 0) == 0) { return 0; }
  int m = 1, x = x1;
  while (c.bit(st[(size_t)x], (sz >> 1) >= m)) {
    m <<= 1;
    x = x == x1 ? x2 : x + 1;
  }
  int v = m;
  for (int b = m >> 1; b; b >>= 1) {
    if (c.bit(st[(size_t)x + 14u], (sz & b) != 0)) { v |= b; }
  }
  return v;
}

/** A difference as F.1.4.4.1 codes it (DC, and lossless samples): zero at
 * S0 = @p s0, the sign at S0 + 1, then the magnitude from SP = S0 + 2 or
 * SN = S0 + 3. */
int dc_value(Coder & c, std::vector<Bin> & st, int s0, int x1, int v) {
  if (c.bit(st[(size_t)s0], v != 0) == 0) { return 0; }
  const int neg = c.bit(st[(size_t)s0 + 1u], v < 0);
  const int sz = magnitude(c, st, neg ? s0 + 3 : s0 + 2, x1, x1 + 1, (v < 0 ? -v : v) - 1);
  return neg ? -(sz + 1) : sz + 1;
}

/** The statistics of one conditioning table of a DCT frame, and the DC
 * conditioning state of each component that uses it. */
struct DctStats {
  std::vector<Bin> dc = std::vector<Bin>(64), ac = std::vector<Bin>(256);
  Bin sign;  ///< the fixed-probability bin
};

/** One 8x8 block (natural order in @p blk): the DC difference against
 * @p pred, conditioned on @p dc_ctx, and the AC coefficients (F.1.4.1,
 * F.1.4.2): at each run's start the end-of-block decision at SE = 3(k-1),
 * each zero at S0 = SE + 1, a nonzero's sign at a fixed 0.5, and its
 * magnitude from SP = SE + 2. Returns false for a stream that runs past
 * coefficient 63. */
bool code_block(Coder & c, DctStats & s, int & dc_ctx, int L, int U, int kx,
    int * blk, int & pred) {
  int diff = c.enc ? blk[0] - pred : 0;
  diff = dc_value(c, s.dc, dc_ctx, 20, diff);
  dc_ctx = 4 * category(diff, L, U);
  blk[0] = pred + diff;
  pred = blk[0];
  int last = 0;
  if (c.enc) {
    for (int k = 1; k < 64; k++) {
      if (blk[jpeg_spec::kZigzag[k]]) { last = k; }
    }
  }
  int k = 1;
  while (k <= 63) {
    if (c.bit(s.ac[3u * (size_t)(k - 1)], c.enc ? (k > last) : 0)) {
      for (; k <= 63; k++) { blk[jpeg_spec::kZigzag[k]] = 0; }
      break;
    }
    while (!c.bit(s.ac[3u * (size_t)(k - 1) + 1u], c.enc ? (blk[jpeg_spec::kZigzag[k]] != 0) : 0)) {
      blk[jpeg_spec::kZigzag[k]] = 0;
      if (++k > 63) { return false; }
    }
    const int v = c.enc ? blk[jpeg_spec::kZigzag[k]] : 0;
    const int neg = c.bit(s.sign, v < 0, true);
    const int sp = 3 * (k - 1) + 2;
    const int sz = magnitude(c, s.ac, sp, sp, k <= kx ? 189 : 217, (v < 0 ? -v : v) - 1);
    blk[jpeg_spec::kZigzag[k]] = neg ? -(sz + 1) : sz + 1;
    k++;
  }
  return true;
}

/** Lossless prediction (H.1.2.1, Table H.1). */
int predict(int sel, int ra, int rb, int rc) {
  switch (sel) {
  case 1: return ra;
  case 2: return rb;
  case 3: return rc;
  case 4: return ra + rb - rc;
  case 5: return ra + ((rb - rc) >> 1);
  case 6: return rb + ((ra - rc) >> 1);
  default: return (ra + rb) / 2;
  }
}

/** A lossless frame's samples, interleaved components with H = V = 1
 * (A.2.3's MCU of one sample each), at their stored precision (already
 * shifted right by the point transform). */
struct Lossless {
  int precision = 8, predictor = 1, pt = 0, L = 0, U = 1;
  uint32_t w = 0, h = 0, restart = 0;  ///< restart in MCUs (samples)
  int comps = 1;
  std::vector<int> s;  ///< w * h * comps, row order, components interleaved
};

/**
 * Code every sample of @p f (H.1.2, H.1.4.3): each predicted by Table H.1
 * from the reconstructed neighbors, the first line of the image and of each
 * restart interval by the one to the left and its first sample by
 * 2^(P - Pt - 1), the first sample of other lines by the one above; the
 * difference, modulo 2^16, coded as a DC difference with S0 conditioned on
 * the differences to the left (Da) and above (Db), 4 x (5 Ca + Cb), and the
 * magnitude categories at 100, or at 129 when Db is large. Da and Db outside
 * the image, or above the first line of a restart interval, are zero. All
 * components share conditioning table 0, so one statistics area.
 * @p segments receives (encoding) or supplies (decoding) one entropy-coded
 * segment per restart interval.
 */
bool code_lossless(Lossless & f, std::vector<Bytes> & segments, bool encode) {
  const uint32_t W = f.w, H = f.h;
  const int nc = f.comps;
  std::vector<int> diff((size_t)W * H * (size_t)nc, 0);
  std::vector<int> rec((size_t)W * H * (size_t)nc, 0);
  std::vector<Bin> st(158);
  size_t seg = 0;
  std::unique_ptr<QmEncoder> enc;
  std::unique_ptr<QmDecoder> dec;
  auto start = [&]() {
    st.assign(158, Bin());
    if (encode) {
      enc.reset(new QmEncoder());
    } else {
      if (seg >= segments.size()) { return false; }
      dec.reset(new QmDecoder(segments[seg]));
    }
    return true;
  };
  if (!start()) { return false; }
  uint32_t interval_row = 0;  // the first line of the current interval
  uint64_t mcu = 0;
  const int mask = 0xFFFF;
  for (uint32_t y = 0; y < H; y++) {
    for (uint32_t x = 0; x < W; x++, mcu++) {
      if (f.restart && mcu && mcu % f.restart == 0u) {
        if (encode) {
          segments.push_back(enc->finish());
        }
        seg++;
        if (!start()) { return false; }
        interval_row = y;
      }
      const bool interval_first = f.restart ? (mcu % f.restart == 0u) : (mcu == 0u);
      const bool first_line = y == interval_row;
      Coder c;
      c.enc = enc.get();
      c.dec = dec.get();
      for (int k = 0; k < nc; k++) {
        auto at = [&](uint32_t yy, uint32_t xx) { return ((size_t)yy * W + xx) * (size_t)nc + (size_t)k; };
        int px;
        if (interval_first) {
          px = 1 << (f.precision - f.pt - 1);
        } else if (first_line) {
          px = rec[at(y, x - 1u)];
        } else if (x == 0) {
          px = rec[at(y - 1u, x)];
        } else {
          px = predict(f.predictor, rec[at(y, x - 1u)], rec[at(y - 1u, x)], rec[at(y - 1u, x - 1u)]);
        }
        const int da = x ? diff[at(y, x - 1u)] : 0;
        const int db = (y && !first_line) ? diff[at(y - 1u, x)] : 0;
        const int ca = category(da, f.L, f.U), cb = category(db, f.L, f.U);
        int d = 0;
        if (encode) {
          d = (f.s[at(y, x)] - px) & mask;
          if (d >= 32768) { d -= 65536; }
        }
        d = dc_value(c, st, 4 * (5 * ca + cb), cb >= 3 ? 129 : 100, d);
        diff[at(y, x)] = d;
        rec[at(y, x)] = (px + d) & mask;
        if (!encode) { f.s[at(y, x)] = rec[at(y, x)]; }
      }
    }
  }
  if (encode) { segments.push_back(enc->finish()); }
  return true;
}

/** The parts of a JPEG file the calibration reads. */
struct Parsed {
  int precision = 0, comps = 0, ss = 0, al = 0, L = 0, U = 1, kx = 5;
  uint32_t w = 0, h = 0, restart = 0;
  int quant[64] = {};
  std::vector<Bytes> segments;  ///< entropy-coded, split at RSTm
};

Parsed parse(const Bytes & b) {
  Parsed p;
  size_t i = 2;
  while (i + 4u <= b.size()) {
    if (b[i] != 0xFF) { i++; continue; }
    const int m = b[i + 1u];
    if (m == 0xD8 || m == 0xD9) { i += 2u; continue; }
    const size_t len = ((size_t)b[i + 2u] << 8) | b[i + 3u];
    const uint8_t * s = &b[i + 4u];
    if (m == 0xC9 || m == 0xCB) {
      p.precision = s[0];
      p.h = ((uint32_t)s[1] << 8) | s[2];
      p.w = ((uint32_t)s[3] << 8) | s[4];
      p.comps = s[5];
    } else if (m == 0xCC) {
      for (size_t k = 0; k + 1u < len - 2u; k += 2u) {
        if ((s[k] >> 4) == 0) {
          p.L = s[k + 1u] & 15;
          p.U = s[k + 1u] >> 4;
        } else {
          p.kx = s[k + 1u];
        }
      }
    } else if (m == 0xDD) {
      p.restart = ((uint32_t)s[0] << 8) | s[1];
    } else if (m == 0xDB) {
      const bool wide = (s[0] >> 4) != 0;
      for (int k = 0; k < 64; k++) {
        p.quant[jpeg_spec::kZigzag[k]] = wide ? ((s[1 + 2 * k] << 8) | s[2 + 2 * k]) : s[1 + k];
      }
    } else if (m == 0xDA) {
      const int ns = s[0];
      p.ss = s[1 + 2 * ns];
      p.al = s[3 + 2 * ns] & 15;
      size_t k = i + 2u + len;
      p.segments.emplace_back();
      while (k + 1u < b.size()) {
        if (b[k] == 0xFF && b[k + 1u] >= 0xD0 && b[k + 1u] <= 0xD7) {
          p.segments.emplace_back();
          k += 2u;
          continue;
        }
        if (b[k] == 0xFF && b[k + 1u] != 0x00) { break; }
        p.segments.back().push_back(b[k]);
        if (b[k] == 0xFF) {
          p.segments.back().push_back(0x00);
          k++;
        }
        k++;
      }
      i = k;
      continue;
    }
    i += 2u + len;
  }
  return p;
}

Bytes slurp(const std::string & path) {
  std::ifstream f(path, std::ios::binary);
  return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

std::string jpeg_dir() { return std::string(GIMG_TEST_DATA_JPEG); }

/** @p b without the zero bytes at its end that a decoder supplies anyway. */
Bytes trimmed(Bytes b) {
  while (!b.empty() && b.back() == 0x00 && !(b.size() >= 2u && b[b.size() - 2u] == 0xFF)) {
    b.pop_back();
  }
  return b;
}

/** A PNM's samples, most significant byte first above 8 bits. */
std::vector<int> pnm_samples(const Bytes & b, int precision) {
  size_t p = 0;
  int lines = 0;
  while (lines < 3 && p < b.size()) {
    if (b[p++] == '\n') { lines++; }
  }
  std::vector<int> out;
  for (; p < b.size(); p += precision > 8 ? 2u : 1u) {
    out.push_back(precision > 8 ? (b[p] << 8) | b[p + 1u] : b[p]);
  }
  return out;
}

} // namespace

TEST(JpegArithCalibration, TheQeTableIsWhatTableD2Shows) {
  // The structure Table D.2 has, which a transcription slip breaks: every
  // next index is a row, the MPS steps are mostly to the next row, exactly
  // these rows switch the MPS sense, and they are the ones whose Qe is near
  // one half.
  const int switches[] = {0, 14, 36, 64, 80, 88, 95, 105, 110, 112};
  int k = 0;
  for (int i = 0; i < 113; i++) {
    EXPECT_LT(kQe[i].nmps, 113);
    EXPECT_LT(kQe[i].nlps, 113);
    const bool sw = k < 10 && switches[k] == i;
    if (sw) { k++; }
    EXPECT_EQ(kQe[i].sw != 0, sw) << "row " << i;
    if (sw) { EXPECT_GE(kQe[i].qe, 0x5500u) << "row " << i; }
  }
}

TEST(JpegArithCalibration, TheCoderReproducesTheTestSequenceOfAnnexK) {
  // T.81 K.4.1: 256 decisions, all in one bin starting at Qe index 0 with MPS
  // 0, given as 32 bytes read most significant bit first; and the code string
  // the specification prints for them.
  const uint8_t in[32] = {0x00, 0x02, 0x00, 0x51, 0x00, 0x00, 0x00, 0xC0, 0x03,
      0x52, 0x87, 0x2A, 0xAA, 0xAA, 0xAA, 0xAA, 0x82, 0xC0, 0x20, 0x00, 0xFC, 0xD7,
      0x9E, 0xF6, 0x74, 0xEA, 0xAB, 0xF7, 0x69, 0x7E, 0xE7, 0x4C};
  const uint8_t printed[] = {0x65, 0x5B, 0x51, 0x44, 0xF7, 0x96, 0x9D, 0x51, 0x78,
      0x55, 0xBF, 0xFF, 0x00, 0xFC, 0x51, 0x84, 0xC7, 0xCE, 0xF9, 0x39, 0x00, 0x28,
      0x7D, 0x46, 0x70, 0x8E, 0xCB, 0xC0, 0xF6};
  QmEncoder e;
  Bin s;
  for (int i = 0; i < 256; i++) { e.code(s, (in[i / 8] >> (7 - i % 8)) & 1); }
  const Bytes got = e.finish();
  std::string hex;
  for (uint8_t b : got) {
    char t[4];
    std::snprintf(t, sizeof t, "%02X", b);
    hex += t;
  }
  ASSERT_GE(got.size(), sizeof printed) << hex;
  EXPECT_TRUE(std::equal(printed, printed + sizeof printed, got.begin()))
      << "the code string is " << hex;
  // And the decoder reads the decisions back from it.
  QmDecoder d(got);
  Bin r;
  for (int i = 0; i < 256; i++) {
    ASSERT_EQ(d.decode(r), (in[i / 8] >> (7 - i % 8)) & 1) << "decision " << i;
  }
}

namespace {

/** Write a lossless arithmetic frame (SOF11) of @p f. */
Bytes write_sof11(Lossless f) {
  std::vector<Bytes> segs;
  EXPECT_TRUE(code_lossless(f, segs, true));
  Bytes out = {0xFF, 0xD8};
  if (f.comps == 3) {
    jpeg_spec::segment(out, 0xEE, {'A', 'd', 'o', 'b', 'e', 0x00, 0x64, 0, 0, 0, 0, 0});
  }
  Bytes sof = {(uint8_t)f.precision};
  jpeg_spec::be16(sof, f.h);
  jpeg_spec::be16(sof, f.w);
  sof.push_back((uint8_t)f.comps);
  for (int k = 0; k < f.comps; k++) { sof.insert(sof.end(), {(uint8_t)(k + 1), 0x11, 0}); }
  jpeg_spec::segment(out, 0xCB, sof);
  jpeg_spec::segment(out, 0xCC, {0x00, (uint8_t)((f.U << 4) | f.L)});
  if (f.restart) {
    Bytes dri;
    jpeg_spec::be16(dri, f.restart);
    jpeg_spec::segment(out, 0xDD, dri);
  }
  Bytes sos = {(uint8_t)f.comps};
  for (int k = 0; k < f.comps; k++) { sos.insert(sos.end(), {(uint8_t)(k + 1), 0x00}); }
  sos.insert(sos.end(), {(uint8_t)f.predictor, 0, (uint8_t)f.pt});
  jpeg_spec::segment(out, 0xDA, sos);
  for (size_t k = 0; k < segs.size(); k++) {
    if (k) {
      out.push_back(0xFF);
      out.push_back((uint8_t)(0xD0 + (k - 1u) % 8u));
    }
    out.insert(out.end(), segs[k].begin(), segs[k].end());
  }
  out.push_back(0xFF);
  out.push_back(0xD9);
  return out;
}

/** This library's decode of @p file as samples at @p precision (the top
 * @p precision bits of each raster value), components interleaved. */
std::vector<int> library_samples(const Bytes & file, int precision, int comps, std::string * why) {
  std::vector<int> out;
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory(file.data(), file.size(), &s) != GIMG_OK) { return out; }
  GIMG_Doc * doc = nullptr;
  GIMG_Raster * r = nullptr;
  GIMG_Diagnostics ld = GIMG_DIAGNOSTICS_INIT, dd = GIMG_DIAGNOSTICS_INIT;
  GIMG_Result res = gimg_doc_load(s, nullptr, &ld, &doc);
  if (res == GIMG_OK) {
    GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
    o.diagnostics = &dd;
    res = gimg_item_decode(gimg_doc_item(doc, 0), &o, &r);
  }
  if (res != GIMG_OK) {
    *why = gimg_result_string(res);
  } else if (ld.count || dd.count) {
    *why = "a diagnostic was reported";
  } else {
    const GIMG_Pixel_Format * pf = gimg_raster_format(r);
    const unsigned bits = pf->bits_per_channel[0], n = pf->channel_count;
    const int drop = (int)bits - precision;
    const uint8_t * px = (const uint8_t *)gimg_raster_pixels_const(r);
    for (uint32_t y = 0; y < gimg_raster_height(r); y++) {
      const uint8_t * row = px + (size_t)y * gimg_raster_stride_bytes(r);
      for (uint32_t x = 0; x < gimg_raster_width(r); x++) {
        for (int k = 0; k < comps; k++) {
          uint32_t v;
          if (bits == 8u) {
            v = row[(size_t)x * n + (size_t)k];
          } else {
            uint16_t w;
            std::memcpy(&w, row + ((size_t)x * n + (size_t)k) * 2u, 2);
            v = w;
          }
          out.push_back(drop >= 0 ? (int)(v >> drop) : -1);
        }
      }
    }
  }
  gimg_raster_destroy(r);
  gimg_diagnostics_destroy(&ld);
  gimg_diagnostics_destroy(&dd);
  if (doc) { gimg_doc_destroy(doc); }
  gimg_stream_destroy(s);
  return out;
}

/** Write a sequential arithmetic DCT frame (SOF9) of @p f: one statistics
 * area per conditioning table, statistics and DC predictions reset at each
 * restart (F.1.4.4.1, D.1.8 at the end of each interval). */
Bytes write_sof9(const jpeg_spec::Frame & f, int L, int U, int kx) {
  Bytes out = {0xFF, 0xD8};
  if (f.adobe_rgb) {
    jpeg_spec::segment(out, 0xEE, {'A', 'd', 'o', 'b', 'e', 0x00, 0x64, 0, 0, 0, 0, 0});
  }
  for (size_t t = 0; t < f.quant.size(); t++) {
    Bytes q;
    const bool wide = f.precision > 8;
    q.push_back((uint8_t)(((wide ? 1 : 0) << 4) | (int)t));
    for (int k = 0; k < 64; k++) {
      const int v = f.quant[t][jpeg_spec::kZigzag[k]];
      if (wide) { jpeg_spec::be16(q, (uint32_t)v); } else { q.push_back((uint8_t)v); }
    }
    jpeg_spec::segment(out, 0xDB, q);
  }
  Bytes sof = {(uint8_t)f.precision};
  jpeg_spec::be16(sof, f.height);
  jpeg_spec::be16(sof, f.width);
  sof.push_back((uint8_t)f.comps.size());
  for (const jpeg_spec::Component & c : f.comps) {
    sof.insert(sof.end(), {(uint8_t)c.id, (uint8_t)((c.h << 4) | c.v), (uint8_t)c.tq});
  }
  jpeg_spec::segment(out, 0xC9, sof);
  // Conditioning tables 0 and 1, DC and AC: the first component's table is
  // 0, the others' 1.
  Bytes dac;
  for (int t = 0; t < 2; t++) {
    dac.insert(dac.end(), {(uint8_t)t, (uint8_t)((U << 4) | L), (uint8_t)(0x10 | t), (uint8_t)kx});
  }
  jpeg_spec::segment(out, 0xCC, dac);
  if (f.restart) {
    Bytes dri;
    jpeg_spec::be16(dri, f.restart);
    jpeg_spec::segment(out, 0xDD, dri);
  }
  std::vector<std::vector<size_t>> scans;
  if (f.interleaved) {
    std::vector<size_t> all;
    for (size_t i = 0; i < f.comps.size(); i++) { all.push_back(i); }
    scans.push_back(all);
  } else {
    for (size_t i = 0; i < f.comps.size(); i++) { scans.push_back({i}); }
  }
  std::vector<jpeg_spec::Component> comps = f.comps;
  for (const auto & scan : scans) {
    Bytes sos = {(uint8_t)scan.size()};
    for (size_t ci : scan) {
      const uint8_t t = ci == 0 ? 0 : 1;
      sos.insert(sos.end(), {(uint8_t)f.comps[ci].id, (uint8_t)((t << 4) | t)});
    }
    sos.insert(sos.end(), {0, 63, 0});
    jpeg_spec::segment(out, 0xDA, sos);
    const auto units = jpeg_spec::mcus(f, scan);
    DctStats stats[2];
    std::vector<int> ctx(f.comps.size(), 0), pred(f.comps.size(), 0);
    std::unique_ptr<QmEncoder> enc(new QmEncoder());
    for (size_t m = 0; m < units.size(); m++) {
      if (f.restart && m && m % f.restart == 0u) {
        const Bytes seg = enc->finish();
        out.insert(out.end(), seg.begin(), seg.end());
        out.push_back(0xFF);
        out.push_back((uint8_t)(0xD0 + ((m / f.restart - 1u) % 8u)));
        enc.reset(new QmEncoder());
        stats[0] = DctStats();
        stats[1] = DctStats();
        std::fill(ctx.begin(), ctx.end(), 0);
        std::fill(pred.begin(), pred.end(), 0);
      }
      Coder c;
      c.enc = enc.get();
      for (const jpeg_spec::Unit & u : units[m]) {
        int * blk = &comps[u.comp].coef[u.block * 64u];
        EXPECT_TRUE(code_block(c, stats[u.comp == 0 ? 0 : 1], ctx[u.comp], L, U, kx, blk, pred[u.comp]));
      }
    }
    const Bytes seg = enc->finish();
    out.insert(out.end(), seg.begin(), seg.end());
  }
  out.push_back(0xFF);
  out.push_back(0xD9);
  return out;
}

} // namespace

TEST(JpegArithCalibration, TheIsoReferenceCodecsLosslessFilesAreReadAndWrittenByTheseModels) {
  // Files the ISO group's reference codec wrote (tests/data/jpeg/README.md
  // says how), each beside that codec's decode of it.
  struct File {
    const char * name;
    const char * pnm;
  };
  const File files[] = {{"lossless_arith_gray", ".pgm"}, {"lossless_arith_rgb", ".ppm"},
      {"lossless_arith_restart", ".pgm"}, {"lossless_arith_gray12", ".pgm"},
      {"lossless_arith_gray16", ".pgm"}};
  for (const File & fl : files) {
    SCOPED_TRACE(fl.name);
    const Bytes file = slurp(jpeg_dir() + "/" + fl.name + ".jpg");
    ASSERT_GT(file.size(), 0u);
    const Parsed p = parse(file);
    Lossless f;
    f.precision = p.precision;
    f.predictor = p.ss;
    f.pt = p.al;
    f.L = p.L;
    f.U = p.U;
    f.w = p.w;
    f.h = p.h;
    f.restart = p.restart;
    f.comps = p.comps;
    f.s.assign((size_t)f.w * f.h * (size_t)f.comps, 0);
    std::vector<Bytes> segs = p.segments;
    ASSERT_TRUE(code_lossless(f, segs, false));
    const std::vector<int> want = pnm_samples(slurp(jpeg_dir() + "/" + fl.name + fl.pnm), p.precision);
    ASSERT_EQ(want.size(), f.s.size());
    size_t wrong = 0;
    for (size_t i = 0; i < want.size(); i++) {
      if ((f.s[i] << f.pt) != want[i]) { wrong++; }
    }
    EXPECT_EQ(wrong, 0u) << "samples the models decode differently from the reference codec";
    // And the samples, coded again, are the reference encoder's bytes.
    std::vector<Bytes> again;
    ASSERT_TRUE(code_lossless(f, again, true));
    ASSERT_EQ(again.size(), p.segments.size());
    for (size_t k = 0; k < again.size(); k++) {
      EXPECT_EQ(trimmed(again[k]), trimmed(p.segments[k])) << "segment " << k;
    }
  }
}

TEST(JpegArithCalibration, LibjpegTurbosSof9FilesAreReadAndWrittenByTheseModels) {
  // cjpeg -arithmetic's output (tests/data/jpeg/README.md): decoded by the
  // models here into coefficients whose T.81 reconstruction this library's
  // decode is within one of - its decode being what the libjpeg-turbo
  // comparison holds exact - and coded again into the same bytes.
  for (const char * name : {"arith_gray_64x64", "arith_gray12_64x64"}) {
    SCOPED_TRACE(name);
    const Bytes file = slurp(jpeg_dir() + "/" + name + ".jpg");
    ASSERT_GT(file.size(), 0u);
    const Parsed p = parse(file);
    ASSERT_EQ(p.comps, 1);
    ASSERT_EQ(p.segments.size(), 1u);
    jpeg_spec::Frame f;
    f.precision = p.precision;
    f.sof = 0xC9;
    f.width = p.w;
    f.height = p.h;
    f.quant = {std::vector<int>(p.quant, p.quant + 64)};
    jpeg_spec::Component c;
    c.id = 1;
    c.h = c.v = 1;
    c.tq = 0;
    c.bw = (p.w + 7u) / 8u;
    c.bh = (p.h + 7u) / 8u;
    c.coef.assign((size_t)c.bw * c.bh * 64u, 0);
    QmDecoder dec(p.segments[0]);
    Coder cd;
    cd.dec = &dec;
    DctStats st;
    int ctx = 0, pred = 0;
    for (size_t b = 0; b < (size_t)c.bw * c.bh; b++) {
      ASSERT_TRUE(code_block(cd, st, ctx, p.L, p.U, p.kx, &c.coef[b * 64u], pred)) << "block " << b;
    }
    EXPECT_EQ(dec.consumed(), p.segments[0].size());
    f.comps = {c};
    jpeg_spec::Result r;
    jpeg_spec::check(file, f, &r);
    EXPECT_LE(r.worst, 1u);
    std::printf("%s: %zu of %zu samples one away from T.81's reconstruction of the "
        "coefficients read here\n", name, r.off, r.samples);
    QmEncoder enc;
    Coder ce;
    ce.enc = &enc;
    DctStats st2;
    int ctx2 = 0, pred2 = 0;
    std::vector<int> coef = c.coef;
    for (size_t b = 0; b < (size_t)c.bw * c.bh; b++) {
      code_block(ce, st2, ctx2, p.L, p.U, p.kx, &coef[b * 64u], pred2);
    }
    EXPECT_EQ(trimmed(enc.finish()), trimmed(p.segments[0]));
  }
}

TEST(JpegArithSpec, LosslessFramesDecodeToTheirSamplesExactly) {
  size_t samples = 0;
  uint32_t seed = 7;
  struct Case {
    int precision, predictor, pt, comps, L, U;
    uint32_t w, h, restart;
  };
  std::vector<Case> cases;
  for (int pred = 1; pred <= 7; pred++) {
    cases.push_back({8, pred, 0, 1, 0, 1, 23, 17, 0});
    cases.push_back({12, pred, 0, 1, 1, 3, 19, 13, 0});
  }
  cases.push_back({2, 4, 0, 1, 0, 1, 31, 9, 0});
  cases.push_back({16, 4, 0, 1, 0, 1, 21, 11, 0});
  cases.push_back({16, 7, 0, 1, 2, 5, 21, 11, 0});
  cases.push_back({8, 4, 2, 1, 0, 1, 20, 10, 0});
  cases.push_back({12, 6, 3, 1, 0, 1, 20, 10, 0});
  cases.push_back({8, 4, 0, 1, 0, 1, 16, 12, 16});
  cases.push_back({8, 5, 0, 1, 0, 1, 16, 12, 48});
  cases.push_back({8, 4, 0, 3, 0, 1, 17, 9, 0});
  cases.push_back({8, 1, 0, 3, 1, 2, 17, 9, 34});
  for (const Case & k : cases) {
    SCOPED_TRACE("P " + std::to_string(k.precision) + ", predictor " + std::to_string(k.predictor) +
        ", Pt " + std::to_string(k.pt) + ", " + std::to_string(k.comps) + " component(s), L " +
        std::to_string(k.L) + " U " + std::to_string(k.U) + ", restart " + std::to_string(k.restart));
    Lossless f;
    f.precision = k.precision;
    f.predictor = k.predictor;
    f.pt = k.pt;
    f.comps = k.comps;
    f.L = k.L;
    f.U = k.U;
    f.w = k.w;
    f.h = k.h;
    f.restart = k.restart;
    // Smooth with noise and a few jumps, so differences are small, large and
    // of both signs, and the conditioning categories are all reached.
    const int top = (1 << k.precision) - 1;
    for (uint32_t y = 0; y < f.h; y++) {
      for (uint32_t x = 0; x < f.w; x++) {
        for (int c = 0; c < f.comps; c++) {
          int v = (int)((x * 7u + y * 5u + (uint32_t)c * 11u) * (uint32_t)(top / 60 + 1)) % (top + 1);
          v += (int)(jpeg_spec::lcg(seed) % 7u) - 3;
          if (jpeg_spec::lcg(seed) % 29u == 0u) { v = (int)(jpeg_spec::lcg(seed) % (uint32_t)(top + 1)); }
          v = std::min(std::max(v, 0), top);
          f.s.push_back(v >> k.pt);
        }
      }
    }
    const Bytes file = write_sof11(f);
    std::string why;
    const std::vector<int> got = library_samples(file, k.precision, k.comps, &why);
    ASSERT_EQ(got.size(), f.s.size()) << why;
    for (size_t i = 0; i < got.size(); i++) {
      ASSERT_EQ(got[i], f.s[i] << k.pt) << "sample " << i;
    }
    samples += got.size();
  }
  std::printf("lossless arithmetic: %zu samples in %zu frames, all exact\n", samples, cases.size());
}

TEST(JpegArithSpec, SequentialDctFramesAreT81sReconstruction) {
  jpeg_spec::Result r;
  struct Case {
    const char * what;
    int precision, L, U, kx;
    uint32_t w, h;
    std::vector<std::pair<int, int>> sampling;
    bool interleaved;
    uint32_t restart;
  };
  const Case cases[] = {
      {"8-bit gray 64x48", 8, 0, 1, 5, 64, 48, {{1, 1}}, true, 0},
      {"8-bit gray, L 2 U 4 Kx 20, restart 5", 8, 2, 4, 20, 40, 40, {{1, 1}}, true, 5},
      {"8-bit RGB, first component 2x2, 35x19", 8, 0, 1, 5, 35, 19, {{2, 2}, {1, 1}, {1, 1}}, true, 0},
      {"8-bit RGB one component a scan, 2x1", 8, 1, 2, 2, 29, 23, {{2, 1}, {1, 1}, {1, 1}}, false, 0},
      {"12-bit gray 37x21", 12, 0, 1, 5, 37, 21, {{1, 1}}, true, 0},
      {"12-bit gray, L 0 U 6 Kx 63, restart 2", 12, 0, 6, 63, 40, 24, {{1, 1}}, true, 2},
      {"12-bit RGB 4:4:4, restart 3", 12, 0, 1, 5, 24, 16, {{1, 1}, {1, 1}, {1, 1}}, true, 3},
  };
  uint32_t seed = 500;
  for (const Case & c : cases) {
    SCOPED_TRACE(c.what);
    const jpeg_spec::Frame f = jpeg_spec::frame(c.precision, 0xC9, c.w, c.h, c.sampling,
        c.interleaved, c.restart, seed++);
    jpeg_spec::check(write_sof9(f, c.L, c.U, c.kx), f, &r);
  }
  std::printf("arithmetic DCT: %zu of %zu samples one away from T.81's reconstruction, "
      "none further (ceiling 6%%)\n", r.off, r.samples);
  EXPECT_LE(r.worst, 1u);
  EXPECT_LE(r.off * 100u, r.samples * 6u);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
