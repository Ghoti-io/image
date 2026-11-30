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
 * and H.1.2.3), which no second reference decodes, on files written here by an
 * encoder built from T.81: the QM coder of Annex D (its Table D.2
 * probability estimation, conditional exchange, carry resolution with
 * stacked 0xFF bytes, and byte stuffing), the DC and AC models of F.1.4
 * (conditioning on the previous DC difference through DAC's L and U, the
 * Kx split of the AC magnitude contexts, the AC sign at a fixed probability)
 * and the lossless model of H.1.2.3 (conditioning on the differences to the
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

#include "jpeg_spec_arith.h"
#include "jpeg_spec_common.h"

namespace {

using namespace jpeg_spec;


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
