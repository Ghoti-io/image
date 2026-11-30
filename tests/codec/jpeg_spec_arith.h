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
 * The arithmetic side of the tests that write JPEG frames from T.81 itself
 * (test_jpeg_arith_spec.cpp, test_jpeg_hier_spec.cpp): the QM coder of Annex
 * D and the statistical models of F.1.4 (DCT) and H.1.2.3 (lossless), each
 * written once for both directions.
 */

#ifndef GIMG_TESTS_CODEC_JPEG_SPEC_ARITH_H
#define GIMG_TESTS_CODEC_JPEG_SPEC_ARITH_H

#include <cstdint>
#include <memory>
#include <vector>

#include "jpeg_spec_common.h"

namespace jpeg_spec {

// ---------------------------------------------------------------------------
// The QM coder (T.81 Annex D)
// ---------------------------------------------------------------------------

/** Table D.2: Qe, the next index after an MPS and after an LPS, and whether
 * an LPS switches the sense of the MPS. */
struct QeRow {
  uint16_t qe;
  uint8_t nmps, nlps, sw;
};
inline constexpr QeRow kQe[113] = {{0x5A1D, 1, 1, 1}, {0x2586, 2, 14, 0}, {0x1114, 3, 16, 0},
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
// The models (F.1.4.4, H.1.2.3), one routine each for both directions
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
inline int category(int v, int L, int U) {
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
 * coding has DC's shape at 100 or 129 (H.1.2.3.2, X1_Context(Db)).
 */
inline int magnitude(Coder & c, std::vector<Bin> & st, int at, int x1, int x2, int sz) {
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
inline int dc_value(Coder & c, std::vector<Bin> & st, int s0, int x1, int v) {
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
inline bool code_block(Coder & c, DctStats & s, int & dc_ctx, int L, int U, int kx,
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
inline int predict(int sel, int ra, int rb, int rc) {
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
 * shifted right by the point transform). A predictor of 0 is a differential
 * frame's (Table H.1, J.1.3.2): @ref s then holds the differences, signed. */
struct Lossless {
  int precision = 8, predictor = 1, pt = 0, L = 0, U = 1;
  uint32_t w = 0, h = 0, restart = 0;  ///< restart in MCUs (samples)
  int comps = 1;
  std::vector<int> s;  ///< w * h * comps, row order, components interleaved
};

/**
 * Code every sample of @p f (H.1.2.1, H.1.2.3): each predicted by Table H.1
 * from the reconstructed neighbors, the first line of the image and of each
 * restart interval by the one to the left and its first sample by
 * 2^(P - Pt - 1), the first sample of other lines by the one above; the
 * difference, modulo 2^16, coded as a DC difference with S0 conditioned on
 * the differences to the left (Da) and above (Db), 4 x (5 Ca + Cb), and the
 * magnitude categories at 100, or at 129 when Db is large. Da and Db outside
 * the image, or above the first line of a restart interval, are zero. All
 * components share conditioning table 0, so one statistics area.
 * @p segments receives (encoding) or supplies (decoding) one entropy-coded
 * segment per restart interval. @p coded, when given, receives the
 * differences of each interval in the order they are coded, which is what a
 * Huffman writer codes (H.1.2.2) from the same prediction.
 */
inline bool code_lossless(Lossless & f, std::vector<Bytes> & segments, bool encode,
    std::vector<std::vector<int>> * coded = nullptr) {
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
  if (coded) { coded->assign(1, {}); }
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
        if (coded) { coded->emplace_back(); }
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
        if (f.predictor == 0) {
          px = 0; // J.1.3.2: a differential frame's difference is coded directly
        } else if (interval_first) {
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
        if (coded) { coded->back().push_back(d); }
        diff[at(y, x)] = d;
        rec[at(y, x)] = (px + d) & mask;
        if (!encode) { f.s[at(y, x)] = rec[at(y, x)]; }
      }
    }
  }
  if (encode) { segments.push_back(enc->finish()); }
  return true;
}

} // namespace jpeg_spec

#endif // GIMG_TESTS_CODEC_JPEG_SPEC_ARITH_H
