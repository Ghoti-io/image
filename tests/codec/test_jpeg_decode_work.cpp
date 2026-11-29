/**
 * @file
 *
 * How much work a JPEG decode does, against what the file spends to ask for
 * it.  The work is counted, not timed: the entropy decoders add the number of
 * 8x8 blocks they visited to a per-thread counter (gimg_jpeg_work_blocks), so
 * a result here is a fact about the file and the code, not about the host.
 *
 * Three ways a small file can be made to cost a great deal are measured, each
 * with a file assembled by hand:
 *
 *  - an arithmetic-coded scan with no entropy data at all, which the decoder
 *    must read as an endless run of zero bytes (T.81 D.2.9);
 *  - a hierarchical sequence of the full image size repeated frame after
 *    frame;
 *  - a progressive frame whose every scan is one long end-of-band run, legal,
 *    and as cheap per scan as a scan can be.
 *
 * Then, for every kind of frame the decoder reads (each process, precision
 * and coder), that its pass is charged and that the bound which holds that
 * kind to a pass is in force for it.
 *
 * Set GIMG_TEST_WORK_REPORT=1 to print the measured figures.  Frames are
 * kept small here; the cost per block was measured at the largest size the
 * default limits admit and is stated in documentation/formats/jpeg.md.
 *
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <chrono>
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
#include <initializer_list>
#include <vector>

#include "../../src/codec/jpeg/jpeg_internal.h"

namespace {

using Bytes = std::vector<uint8_t>;

static bool report() {
  const char * e = std::getenv("GIMG_TEST_WORK_REPORT");
  return e && e[0] == '1';
}

static void put(Bytes & b, std::initializer_list<int> v) {
  for (int x : v) {
    b.push_back((uint8_t)x);
  }
}

static void put16(Bytes & b, unsigned v) {
  b.push_back((uint8_t)(v >> 8));
  b.push_back((uint8_t)v);
}

static void dqt(Bytes & b) {
  put(b, {0xFF, 0xDB, 0x00, 0x43, 0x00});
  b.insert(b.end(), 64, 1);
}

/** A frame header: @p ncomp components at 1x1 sampling, quantizer 0. */
static void frame(Bytes & b, int marker, unsigned w, unsigned h, int ncomp = 1,
    int precision = 8) {
  put(b, {0xFF, marker});
  put16(b, 8 + 3 * ncomp);
  put(b, {precision});
  put16(b, h);
  put16(b, w);
  put(b, {ncomp});
  for (int c = 1; c <= ncomp; c++) {
    put(b, {c, 0x11, 0});
  }
}

/** A scan of one component (@p comp) with its entropy data. */
static void scan(Bytes & b, int comp, int ss, int se, int ahal,
    const Bytes & data = Bytes()) {
  put(b, {0xFF, 0xDA, 0x00, 0x08, 0x01, comp, 0x00, ss, se, ahal});
  b.insert(b.end(), data.begin(), data.end());
}

struct Result {
  GIMG_Result load = GIMG_OK;
  GIMG_Result decode = GIMG_OK;
  uint64_t blocks = 0;
  double ms = 0;
};

static Result run(const Bytes & jpeg, const GIMG_Limits * limits = nullptr) {
  Result res;
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory(jpeg.data(), jpeg.size(), &s) != GIMG_OK) {
    res.load = GIMG_ERR_INTERNAL;
    return res;
  }
  GIMG_Load_Options lo;
  gimg_load_options_default(&lo);
  lo.limits = limits;
  GIMG_Doc * doc = nullptr;
  res.load = gimg_doc_load(s, &lo, nullptr, &doc);
  if (res.load == GIMG_OK) {
    GIMG_Decode_Options dopt;
    gimg_decode_options_default(&dopt);
    dopt.limits = limits;
    GIMG_Raster * ras = nullptr;
    gimg_jpeg_work_reset();
    auto t0 = std::chrono::steady_clock::now();
    res.decode = gimg_item_decode(gimg_doc_item(doc, 0), &dopt, &ras);
    res.ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - t0)
                 .count();
    res.blocks = gimg_jpeg_work_blocks();
    if (ras) {
      gimg_raster_destroy(ras);
    }
  }
  if (doc) {
    gimg_doc_destroy(doc);
  }
  gimg_stream_destroy(s);
  return res;
}

static uint64_t blocks_of(unsigned w, unsigned h) {
  return (uint64_t)((w + 7) / 8) * ((h + 7) / 8);
}

/** The encoder's own file for a flat or near-flat gray image. */
static Bytes encode_gray(unsigned w, unsigned h, int mode, bool arith) {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create(w, h, &GIMG_PIXEL_GRAY8, GIMG_RASTER_OWNED,
                nullptr, 0, &r),
      GIMG_OK);
  auto * p = static_cast<uint8_t *>(gimg_raster_pixels(r));
  const size_t stride = gimg_raster_stride_bytes(r);
  uint32_t lcg = 12345;
  for (unsigned y = 0; y < h; y++) {
    for (unsigned x = 0; x < w; x++) {
      uint8_t v = 128;
      if (mode == 1) {
        v = (uint8_t)(128 + ((x + y) * 8 / (w + h)));
      }
      else if (mode == 2) {
        lcg = lcg * 1664525u + 1013904223u;
        v = (uint8_t)(128 + ((lcg >> 24) & 1));
      }
      else if (mode == 3) {
        v = (x == w / 2 && y == h / 2) ? 255 : 128;
      }
      p[y * stride + x] = v;
    }
  }
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_from_raster(r, &doc), GIMG_OK);
  gimg_raster_destroy(r);
  GIMG_Save_Options o;
  gimg_save_options_default(&o);
  o.jpeg_arithmetic = arith ? 1 : 0;
  o.jpeg_quality = 90;
  Bytes out;
  GIMG_Stream_Callbacks cb = GIMG_STREAM_CALLBACKS_INIT;
  cb.write = [](void * ctx, const void * buf, size_t n, size_t * wr) {
    auto * v = static_cast<Bytes *>(ctx);
    auto * q = static_cast<const uint8_t *>(buf);
    v->insert(v->end(), q, q + n);
    *wr = n;
    return GIMG_OK;
  };
  cb.ctx = &out;
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_callbacks(&cb, &s), GIMG_OK);
  GIMG_Save_Report rep;
  gimg_save_report_default(&rep);
  EXPECT_EQ(gimg_doc_save(doc, s, "jpeg", &o, &rep), GIMG_OK);
  gimg_stream_destroy(s);
  gimg_doc_destroy(doc);
  return out;
}

/** Bytes between the end of the last SOS header and the EOI. */
static size_t entropy_bytes(const Bytes & f) {
  size_t last_sos = 0;
  for (size_t i = 2; i + 3 < f.size();) {
    if (f[i] != 0xFF) {
      break;
    }
    int m = f[i + 1];
    size_t len = ((size_t)f[i + 2] << 8) | f[i + 3];
    if (m == 0xDA) {
      last_sos = i + 2 + len;
      break;
    }
    i += 2 + len;
  }
  return f.size() - 2 - last_sos;
}

} // namespace

// A progressive Huffman frame whose AC scans are each a run of EOBRUN symbols.
static Bytes eobrun_file(unsigned n, int ncomp, unsigned nscans) {
  Bytes f;
  put(f, {0xFF, 0xD8});
  dqt(f);
  frame(f, 0xC2, n, n, ncomp);
  // AC table 0: one symbol, 0xE0 (EOB14: a run of 2^14 plus 14 more bits),
  // with the one-bit code 0.
  put(f, {0xFF, 0xC4, 0x00, 0x14, 0x10, 1});
  f.insert(f.end(), 15, 0);
  put(f, {0xE0});
  // DC table 0: one symbol, 0, one-bit code 0.
  put(f, {0xFF, 0xC4, 0x00, 0x14, 0x00, 1});
  f.insert(f.end(), 15, 0);
  put(f, {0x00});
  uint64_t blocks = blocks_of(n, n);
  // One symbol covers a run of 2^14 + extra; extra all ones: 32767 blocks.
  uint64_t symbols = (blocks + 32766) / 32767;
  Bytes data;
  uint32_t acc = 0;
  int nb = 0;
  for (uint64_t i = 0; i < symbols; i++) {
    // code '0' then 14 one-bits
    acc = (acc << 15) | 0x3FFFu;
    nb += 15;
    while (nb >= 8) {
      uint8_t byte = (uint8_t)(acc >> (nb - 8));
      data.push_back(byte);
      if (byte == 0xFF) {
        data.push_back(0);
      }
      nb -= 8;
    }
  }
  if (nb) {
    uint8_t byte = (uint8_t)((acc << (8 - nb)) | ((1u << (8 - nb)) - 1));
    data.push_back(byte);
    if (byte == 0xFF) {
      data.push_back(0);
    }
  }
  for (unsigned i = 0; i < nscans; i++) {
    int comp = 1 + (int)(i % (unsigned)ncomp);
    unsigned k = 1 + i / (unsigned)ncomp;
    scan(f, comp, (int)k, (int)k, 0x00, data);
  }
  put(f, {0xFF, 0xD9});
  return f;
}


static void say(const char * what, const Bytes & f, const Result & r) {
  if (report()) {
    std::printf("%s: file=%zu load=%d decode=%d blocks=%llu ms=%.1f\n", what,
        f.size(), (int)r.load, (int)r.decode, (unsigned long long)r.blocks,
        r.ms);
  }
}

// An arithmetic scan with no entropy data is read as zeros (T.81 D.2.9), and
// that is exactly what a real encoder writes for a flat image: our own writer
// puts three bytes of entropy data behind a flat 8192 x 8192 frame.  So no
// floor on entropy bytes per MCU can be enforced without refusing the writer's
// own output.  What bounds the cost is that a scan visits each block once.
TEST(JpegDecodeWork, ArithmeticEmptyScanIsOnePass) {
  const unsigned n = 2048;
  Bytes f;
  put(f, {0xFF, 0xD8});
  dqt(f);
  frame(f, 0xC9, n, n);
  scan(f, 1, 0, 63, 0x00);
  put(f, {0xFF, 0xD9});
  Result r = run(f);
  say("arith-empty", f, r);
  EXPECT_EQ(r.load, GIMG_OK);
  EXPECT_EQ(r.decode, GIMG_OK);
  EXPECT_EQ(r.blocks, blocks_of(n, n));
}

TEST(JpegDecodeWork, FlatImageNeedsAlmostNoEntropyData) {
  for (unsigned n : {1024u, 4096u}) {
    Bytes f = encode_gray(n, n, 0, true);
    Result r = run(f);
    say("arith-flat", f, r);
    EXPECT_EQ(r.decode, GIMG_OK);
    EXPECT_EQ(r.blocks, blocks_of(n, n));
    // Independent of the size: the floor the rule would need is below this.
    EXPECT_LE(entropy_bytes(f), 8u) << n;
  }
}

// Frames of a hierarchical sequence, each as large as the image DHP declares.
static Bytes hier_file(unsigned n, unsigned nframes) {
  Bytes f;
  put(f, {0xFF, 0xD8});
  dqt(f);
  frame(f, 0xDE, n, n);
  for (unsigned k = 0; k < nframes; k++) {
    frame(f, k == 0 ? 0xC9 : 0xCD, n, n);
    scan(f, 1, 0, 63, 0x00);
  }
  put(f, {0xFF, 0xD9});
  return f;
}

// Eight full-size frames are within the budget and cost eight passes; a ninth,
// or the thirty-two the format counts allow, are refused at load.  Before the
// bound all of them loaded and 32 cost 32 passes from 822 bytes.
TEST(JpegDecodeWork, HierarchicalFullSizeFramesBounded) {
  const unsigned n = 1024;
  Bytes ok = hier_file(n, 8);
  Result r = run(ok);
  say("hier-8", ok, r);
  EXPECT_EQ(r.load, GIMG_OK);
  EXPECT_EQ(r.decode, GIMG_OK);
  EXPECT_EQ(r.blocks, 8u * blocks_of(n, n));
  for (unsigned frames : {9u, 32u}) {
    Bytes bad = hier_file(n, frames);
    Result q = run(bad);
    say("hier-over", bad, q);
    EXPECT_EQ(q.load, GIMG_ERR_LIMIT) << frames;
    EXPECT_EQ(q.blocks, 0u);
  }
}

// What the writer produces is a pyramid, which the bound never approaches.
TEST(JpegDecodeWork, HierarchicalPyramidStillLoads) {
  for (int arith = 0; arith < 2; arith++) {
    for (unsigned levels : {1u, 3u, 6u}) {
      GIMG_Raster * ras = nullptr;
      ASSERT_EQ(gimg_raster_create(64, 64, &GIMG_PIXEL_GRAY8,
                    GIMG_RASTER_OWNED, nullptr, 0, &ras),
          GIMG_OK);
      auto * p = static_cast<uint8_t *>(gimg_raster_pixels(ras));
      for (unsigned i = 0; i < 64 * 64; i++) {
        p[i] = (uint8_t)(i * 7);
      }
      GIMG_Doc * doc = nullptr;
      ASSERT_EQ(gimg_doc_from_raster(ras, &doc), GIMG_OK);
      gimg_raster_destroy(ras);
      GIMG_Save_Options o;
      gimg_save_options_default(&o);
      o.jpeg_hierarchical_levels = (uint8_t)levels;
      o.jpeg_arithmetic = (uint8_t)arith;
      Bytes out;
      GIMG_Stream_Callbacks cb = GIMG_STREAM_CALLBACKS_INIT;
      cb.write = [](void * ctx, const void * buf, size_t len, size_t * wr) {
        auto * v = static_cast<Bytes *>(ctx);
        auto * q = static_cast<const uint8_t *>(buf);
        v->insert(v->end(), q, q + len);
        *wr = len;
        return GIMG_OK;
      };
      cb.ctx = &out;
      GIMG_Stream * st = nullptr;
      ASSERT_EQ(gimg_stream_create_callbacks(&cb, &st), GIMG_OK);
      GIMG_Save_Report rep;
      gimg_save_report_default(&rep);
      ASSERT_EQ(gimg_doc_save(doc, st, "jpeg", &o, &rep), GIMG_OK);
      gimg_stream_destroy(st);
      gimg_doc_destroy(doc);
      Result r = run(out);
      EXPECT_EQ(r.load, GIMG_OK) << levels << " " << arith;
      EXPECT_EQ(r.decode, GIMG_OK) << levels << " " << arith;
    }
  }
}

// A legal progressive frame cannot take more than 64 scans per component, and
// each scan is a pass over that component's blocks, so the work it can ask for
// is at most 64 visits per block (whatever the coder, however cheap the scan).
// Measured at 4096 x 4096, one component: 63 Huffman scans of one EOB run each,
// 16.5 million visits in 200 ms from 2.3 kB; 64 arithmetic scans of no data,
// 16.8 million in 130 ms.  At the default limits (2^25 pixels, and pixels
// times components at most 2^29, which the loader's working-set check against
// max_memory enforces for a progressive frame) that is at most 2^29 visits,
// several seconds, against a fraction of that for the one pass a sequential
// frame of the same size costs.  That is the stated ceiling.
TEST(JpegDecodeWork, ProgressiveWorstCaseIsSixtyFourVisitsPerBlock) {
  const unsigned n = 1024;
  {
    Bytes f = eobrun_file(n, 1, 63);
    Result r = run(f);
    say("eobrun-1", f, r);
    EXPECT_EQ(r.decode, GIMG_OK);
    EXPECT_EQ(r.blocks, 63u * blocks_of(n, n));
  }
  {
    Bytes f = eobrun_file(n, 3, 63 * 3);
    Result r = run(f);
    say("eobrun-3", f, r);
    EXPECT_EQ(r.decode, GIMG_OK);
    EXPECT_EQ(r.blocks, 189u * blocks_of(n, n));
    EXPECT_LE(r.blocks, 64u * 3u * blocks_of(n, n));
  }
  {
    // 16 components reach the 1024-scan ceiling, not the per-component one.
    Bytes f = eobrun_file(n / 4, 16, 63 * 16);
    Result r = run(f);
    say("eobrun-16", f, r);
    EXPECT_EQ(r.decode, GIMG_OK);
    EXPECT_EQ(r.blocks, 1008u * blocks_of(n / 4, n / 4));
  }
  {
    Bytes f;
    put(f, {0xFF, 0xD8});
    dqt(f);
    frame(f, 0xCA, n, n);
    scan(f, 1, 0, 0, 0x00);
    for (int k = 1; k <= 63; k++) {
      scan(f, 1, k, k, 0x00);
    }
    put(f, {0xFF, 0xD9});
    Result r = run(f);
    say("arith-prog-64", f, r);
    EXPECT_EQ(r.decode, GIMG_OK);
    EXPECT_EQ(r.blocks, 64u * blocks_of(n, n));
  }
  {
    // One more scan than the bound is refused before any of it runs.
    Bytes f;
    put(f, {0xFF, 0xD8});
    dqt(f);
    frame(f, 0xCA, n, n);
    scan(f, 1, 0, 0, 0x01);
    scan(f, 1, 0, 0, 0x10);
    for (int k = 1; k <= 63; k++) {
      scan(f, 1, k, k, 0x00);
    }
    put(f, {0xFF, 0xD9});
    Result r = run(f);
    EXPECT_EQ(r.load, GIMG_ERR_LIMIT);
    EXPECT_EQ(r.blocks, 0u);
  }
}

// ---------------------------------------------------------------------------
// Every process, every precision, every coder.
//
// The cases above are the three ways found to make a small file expensive.
// What follows asks the question the other way round: for each kind of frame
// the decoder reads - sequential, progressive, lossless and hierarchical; 8,
// 12 and 2 to 16 bits; Huffman and arithmetic - is the pass the file asks for
// charged, and charged at what it costs, and is the bound that holds that kind
// to a pass (or to 64 of them) actually in force for it?  Until 2026-11-29 a
// lossless frame, alone or in a hierarchical sequence, charged nothing at all,
// so no figure here could have said what one cost.
//
// Each file is the cheapest the coder allows: no entropy data for an
// arithmetic scan (D.2.9 has the decoder read zeros), and for a Huffman scan
// tables of one one-bit code each, so that a block of a DCT frame costs two
// bits (DC difference 0, end of block) or one (a progressive DC or
// end-of-band scan), and a sample of a lossless frame costs one.
// ---------------------------------------------------------------------------

/** DHT: table @p tc_th (class << 4 | id) of one symbol, the one-bit code 0. */
static void dht1(Bytes & b, int tc_th, int symbol) {
  put(b, {0xFF, 0xC4, 0x00, 0x14, tc_th, 1});
  b.insert(b.end(), 15, 0);
  put(b, {symbol});
}

/** Entropy data of @p bits zero bits, padded with ones (T.81 F.1.2.3). */
static Bytes zero_bits(uint64_t bits) {
  Bytes d((size_t)(bits / 8), 0);
  if (bits % 8u != 0u) {
    d.push_back((uint8_t)((1u << (8u - bits % 8u)) - 1u));
  }
  return d;
}

/** A scan of components @p comps, each on DC and AC table 0. */
static void scan_of(Bytes & b, std::initializer_list<int> comps, int ss, int se,
    int ahal, const Bytes & data = Bytes()) {
  const int n = (int)comps.size();
  put(b, {0xFF, 0xDA});
  put16(b, (unsigned)(6 + 2 * n));
  put(b, {n});
  for (int c : comps) {
    put(b, {c, 0x00});
  }
  put(b, {ss, se, ahal});
  b.insert(b.end(), data.begin(), data.end());
}

enum class Coder { huffman, arithmetic };

/** The frame header markers of T.81 Table B.1. */
static int sof_marker(char process, Coder coder, bool differential) {
  const bool a = coder == Coder::arithmetic;
  switch (process) {
  case 's': // sequential (extended, so that 12 bits is legal)
    return differential ? (a ? 0xCD : 0xC5) : (a ? 0xC9 : 0xC1);
  case 'p':
    return differential ? (a ? 0xCE : 0xC6) : (a ? 0xCA : 0xC2);
  default: // 'l', lossless
    return differential ? (a ? 0xCF : 0xC7) : (a ? 0xCB : 0xC3);
  }
}

/**
 * The scans of one frame of @p process over an @p n x @p n frame of @p ncomp
 * components: one interleaved scan, or one per component when
 * @p per_component; for a progressive frame a DC scan and then one AC scan of
 * the whole band per component.  @p differential gives a lossless scan
 * predictor 0 (J.1.3.2).  @return the blocks (or, for lossless, the samples)
 * the scans visit.
 */
static uint64_t frame_scans(Bytes & f, char process, Coder coder, unsigned n,
    int ncomp, bool per_component, bool differential) {
  const bool huff = coder == Coder::huffman;
  const uint64_t blocks = blocks_of(n, n);
  const uint64_t samples = (uint64_t)n * n;
  if (process == 'l') {
    const int psv = differential ? 0 : 1;
    if (per_component) {
      for (int c = 1; c <= ncomp; c++) {
        scan_of(f, {c}, psv, 0, 0x00, huff ? zero_bits(samples) : Bytes());
      }
    }
    else {
      std::initializer_list<int> all = {1, 2, 3};
      EXPECT_TRUE(ncomp == 1 || ncomp == 3);
      if (ncomp == 1) {
        scan_of(f, {1}, psv, 0, 0x00, huff ? zero_bits(samples) : Bytes());
      }
      else {
        scan_of(f, all, psv, 0, 0x00,
            huff ? zero_bits(samples * 3u) : Bytes());
      }
    }
    return samples * (uint64_t)ncomp;
  }
  if (process == 'p') {
    // DC first, all components interleaved when there are three.
    if (ncomp == 1) {
      scan_of(f, {1}, 0, 0, 0x00, huff ? zero_bits(blocks) : Bytes());
    }
    else {
      scan_of(f, {1, 2, 3}, 0, 0, 0x00, huff ? zero_bits(blocks * 3u) : Bytes());
    }
    for (int c = 1; c <= ncomp; c++) {
      scan_of(f, {c}, 1, 63, 0x00, huff ? zero_bits(blocks) : Bytes());
    }
    return 2u * blocks * (uint64_t)ncomp;
  }
  if (per_component || ncomp == 1) {
    for (int c = 1; c <= ncomp; c++) {
      scan_of(f, {c}, 0, 63, 0x00, huff ? zero_bits(2u * blocks) : Bytes());
    }
  }
  else {
    scan_of(f, {1, 2, 3}, 0, 63, 0x00,
        huff ? zero_bits(2u * blocks * 3u) : Bytes());
  }
  return blocks * (uint64_t)ncomp;
}

/** The blocks a lossless frame's @p samples are charged as. */
static uint64_t sample_blocks(uint64_t samples) {
  return (samples + 63u) / 64u;
}

/** The tables a Huffman file of this shape needs, before its first frame. */
static void huffman_tables(Bytes & f, char process) {
  if (process == 'p') {
    dht1(f, 0x00, 0x00); // DC: difference 0
    dht1(f, 0x10, 0x00); // AC: EOB0, a band of one block
  }
  else if (process == 'l') {
    dht1(f, 0x00, 0x00); // difference 0
  }
  else {
    dht1(f, 0x00, 0x00);
    dht1(f, 0x10, 0x00); // EOB
  }
}

struct Kind {
  const char * name;
  char process;
  Coder coder;
  int precision;
  int ncomp;
  bool per_component;
};

/** One frame of @p k, n x n, as a whole file. @return the work expected. */
static uint64_t single_frame_file(const Kind & k, unsigned n, Bytes * out) {
  Bytes f;
  put(f, {0xFF, 0xD8});
  if (k.process != 'l') {
    dqt(f);
  }
  if (k.coder == Coder::huffman) {
    huffman_tables(f, k.process);
  }
  frame(f, sof_marker(k.process, k.coder, false), n, n, k.ncomp, k.precision);
  uint64_t visits =
      frame_scans(f, k.process, k.coder, n, k.ncomp, k.per_component, false);
  put(f, {0xFF, 0xD9});
  *out = f;
  if (k.process == 'l') {
    return k.per_component || k.ncomp == 1
        ? (uint64_t)k.ncomp * sample_blocks((uint64_t)n * n)
        : sample_blocks(visits);
  }
  return visits;
}

static const Kind kinds[] = {
    {"sequential, Huffman, 8 bits", 's', Coder::huffman, 8, 1, false},
    {"sequential, Huffman, 12 bits", 's', Coder::huffman, 12, 1, false},
    {"sequential, arithmetic, 8 bits", 's', Coder::arithmetic, 8, 1, false},
    {"sequential, arithmetic, 12 bits", 's', Coder::arithmetic, 12, 1, false},
    {"sequential, Huffman, 8 bits, 3 interleaved", 's', Coder::huffman, 8, 3,
        false},
    {"sequential, Huffman, 12 bits, a scan per component", 's', Coder::huffman,
        12, 3, true},
    {"sequential, arithmetic, 12 bits, a scan per component", 's',
        Coder::arithmetic, 12, 3, true},
    {"progressive, Huffman, 8 bits", 'p', Coder::huffman, 8, 1, false},
    {"progressive, Huffman, 12 bits", 'p', Coder::huffman, 12, 3, false},
    {"progressive, arithmetic, 8 bits", 'p', Coder::arithmetic, 8, 1, false},
    {"progressive, arithmetic, 12 bits", 'p', Coder::arithmetic, 12, 3, false},
    {"lossless, Huffman, 2 bits", 'l', Coder::huffman, 2, 1, false},
    {"lossless, Huffman, 8 bits", 'l', Coder::huffman, 8, 1, false},
    {"lossless, Huffman, 12 bits", 'l', Coder::huffman, 12, 1, false},
    {"lossless, Huffman, 16 bits", 'l', Coder::huffman, 16, 1, false},
    {"lossless, Huffman, 12 bits, 3 interleaved", 'l', Coder::huffman, 12, 3,
        false},
    {"lossless, Huffman, 16 bits, a scan per component", 'l', Coder::huffman,
        16, 3, true},
    {"lossless, arithmetic, 2 bits", 'l', Coder::arithmetic, 2, 1, false},
    {"lossless, arithmetic, 8 bits", 'l', Coder::arithmetic, 8, 1, false},
    {"lossless, arithmetic, 12 bits", 'l', Coder::arithmetic, 12, 1, false},
    {"lossless, arithmetic, 16 bits", 'l', Coder::arithmetic, 16, 1, false},
    {"lossless, arithmetic, 16 bits, 3 interleaved", 'l', Coder::arithmetic,
        16, 3, false},
    {"lossless, arithmetic, 12 bits, a scan per component", 'l',
        Coder::arithmetic, 12, 3, true},
};

// Each kind's pass is charged, and at one visit per block (or per 64 samples)
// of each component it codes.  Before 2026-11-29 every lossless kind here
// charged 0.
TEST(JpegDecodeWork, EveryKindOfFrameChargesItsPass) {
  const unsigned n = 256;
  for (const Kind & k : kinds) {
    Bytes f;
    const uint64_t want = single_frame_file(k, n, &f);
    Result r = run(f);
    say(k.name, f, r);
    ASSERT_EQ(r.load, GIMG_OK) << k.name;
    EXPECT_EQ(r.decode, GIMG_OK) << k.name;
    EXPECT_EQ(r.blocks, want) << k.name;
    EXPECT_GT(r.blocks, 0u) << k.name;
  }
}

// A lossless frame is charged by samples, rounded up to whole blocks per scan:
// 17 x 9 is 153 samples, three blocks' worth, not two and not zero.
TEST(JpegDecodeWork, LosslessChargeRoundsUpPerScan) {
  for (Coder c : {Coder::huffman, Coder::arithmetic}) {
    Bytes f;
    put(f, {0xFF, 0xD8});
    if (c == Coder::huffman) {
      dht1(f, 0x00, 0x00);
    }
    frame(f, sof_marker('l', c, false), 17, 9, 2, 8);
    for (int comp = 1; comp <= 2; comp++) {
      scan_of(f, {comp}, 1, 0, 0x00,
          c == Coder::huffman ? zero_bits(153) : Bytes());
    }
    put(f, {0xFF, 0xD9});
    Result r = run(f);
    EXPECT_EQ(r.decode, GIMG_OK);
    EXPECT_EQ(r.blocks, 2u * 3u);
  }
}

/**
 * A hierarchical sequence of @p nframes frames of @p process, each the full
 * size DHP declares: one non-differential frame and then differential ones.
 * @return the work expected.
 */
static uint64_t hier_kind_file(char process, Coder coder, int precision,
    unsigned n, unsigned nframes, Bytes * out) {
  Bytes f;
  put(f, {0xFF, 0xD8});
  if (process != 'l') {
    dqt(f);
  }
  if (coder == Coder::huffman) {
    huffman_tables(f, process);
  }
  frame(f, 0xDE, n, n, 1, precision);
  uint64_t want = 0;
  for (unsigned k = 0; k < nframes; k++) {
    frame(f, sof_marker(process, coder, k > 0), n, n, 1, precision);
    const uint64_t v = frame_scans(f, process, coder, n, 1, false, k > 0);
    want += process == 'l' ? sample_blocks(v) : v;
  }
  put(f, {0xFF, 0xD9});
  *out = f;
  return want;
}

struct Hier_kind {
  const char * name;
  char process;
  Coder coder;
  int precision;
};

static const Hier_kind hier_kinds[] = {
    {"hierarchical sequential, Huffman, 8 bits", 's', Coder::huffman, 8},
    {"hierarchical sequential, arithmetic, 12 bits", 's', Coder::arithmetic,
        12},
    {"hierarchical progressive, Huffman, 12 bits", 'p', Coder::huffman, 12},
    {"hierarchical progressive, arithmetic, 8 bits", 'p', Coder::arithmetic,
        8},
    {"hierarchical lossless, Huffman, 8 bits", 'l', Coder::huffman, 8},
    {"hierarchical lossless, Huffman, 16 bits", 'l', Coder::huffman, 16},
    {"hierarchical lossless, arithmetic, 12 bits", 'l', Coder::arithmetic, 12},
};

// Every frame of a hierarchical sequence is charged, whatever its process; and
// the bound on the frames' summed area (eight times the image DHP declares)
// holds for each process: eight full-size frames load and cost eight passes, a
// ninth is refused at load before any of them is decoded.
TEST(JpegDecodeWork, EveryHierarchicalKindIsChargedAndBounded) {
  const unsigned n = 128;
  for (const Hier_kind & k : hier_kinds) {
    Bytes f;
    uint64_t want = hier_kind_file(k.process, k.coder, k.precision, n, 2, &f);
    Result r = run(f);
    say(k.name, f, r);
    ASSERT_EQ(r.load, GIMG_OK) << k.name;
    EXPECT_EQ(r.decode, GIMG_OK) << k.name;
    EXPECT_EQ(r.blocks, want) << k.name;
    EXPECT_GT(r.blocks, 0u) << k.name;

    want = hier_kind_file(k.process, k.coder, k.precision, n, 8, &f);
    r = run(f);
    EXPECT_EQ(r.load, GIMG_OK) << k.name << ", 8 frames";
    EXPECT_EQ(r.blocks, want) << k.name << ", 8 frames";

    (void)hier_kind_file(k.process, k.coder, k.precision, n, 9, &f);
    r = run(f);
    EXPECT_EQ(r.load, GIMG_ERR_LIMIT) << k.name << ", 9 frames";
    EXPECT_EQ(r.blocks, 0u) << k.name << ", 9 frames";
  }
}

// A sequential or lossless frame codes each component once (T.81 A.2.3), and
// that rule is the whole of what holds it to one pass: a second scan of a
// component is a second pass, and nothing else would stop a thousand of them.
// Refused at load, in every precision and with either coder.
TEST(JpegDecodeWork, SequentialAndLosslessCodeAComponentOnce) {
  for (const Kind & k : kinds) {
    if (k.process == 'p' || k.ncomp != 1) {
      continue;
    }
    Bytes f;
    put(f, {0xFF, 0xD8});
    if (k.process != 'l') {
      dqt(f);
    }
    if (k.coder == Coder::huffman) {
      huffman_tables(f, k.process);
    }
    // Two components, so that the first scan is not an interleaved one that
    // carried them all (refused by a rule of its own); the second scan codes
    // component 1 again.
    frame(f, sof_marker(k.process, k.coder, false), 64, 64, 2, k.precision);
    for (int rep = 0; rep < 2; rep++) {
      (void)frame_scans(f, k.process, k.coder, 64, 1, false, false);
    }
    put(f, {0xFF, 0xD9});
    Result r = run(f);
    EXPECT_EQ(r.load, GIMG_ERR_FORMAT) << k.name;
    EXPECT_EQ(r.blocks, 0u) << k.name;
  }
}

// A progressive frame is held to 64 scans a component in every precision and
// with either coder: the 64 a legal script can use load and cost 64 passes,
// the 65th is refused at load.
TEST(JpegDecodeWork, ProgressiveScanBoundHoldsInEveryPrecisionAndCoder) {
  const unsigned n = 64;
  for (Coder c : {Coder::huffman, Coder::arithmetic}) {
    for (int precision : {8, 12}) {
      for (bool over : {false, true}) {
        Bytes f;
        put(f, {0xFF, 0xD8});
        dqt(f);
        if (c == Coder::huffman) {
          huffman_tables(f, 'p');
        }
        frame(f, sof_marker('p', c, false), n, n, 1, precision);
        const bool huff = c == Coder::huffman;
        const uint64_t blocks = blocks_of(n, n);
        if (over) {
          // DC sent at Al 1 and refined, then 63 bands: 65 legal scans.
          scan_of(f, {1}, 0, 0, 0x01, huff ? zero_bits(blocks) : Bytes());
          scan_of(f, {1}, 0, 0, 0x10, huff ? zero_bits(blocks) : Bytes());
        }
        else {
          scan_of(f, {1}, 0, 0, 0x00, huff ? zero_bits(blocks) : Bytes());
        }
        for (int k = 1; k <= 63; k++) {
          scan_of(f, {1}, k, k, 0x00, huff ? zero_bits(blocks) : Bytes());
        }
        put(f, {0xFF, 0xD9});
        Result r = run(f);
        const char * what = huff ? "Huffman" : "arithmetic";
        if (over) {
          EXPECT_EQ(r.load, GIMG_ERR_LIMIT) << what << " " << precision;
          EXPECT_EQ(r.blocks, 0u) << what << " " << precision;
        }
        else {
          EXPECT_EQ(r.load, GIMG_OK) << what << " " << precision;
          EXPECT_EQ(r.decode, GIMG_OK) << what << " " << precision;
          EXPECT_EQ(r.blocks, 64u * blocks) << what << " " << precision;
        }
      }
    }
  }
}

// What one pass may cover is the caller's: the pixel cap and the working-set
// check against max_memory refuse the frame at load, before any entropy data
// is read, for every kind.  The working set is what the loader estimates
// (pixels x components x the bytes a sample takes in the decoder's buffers);
// a cap one byte below it refuses, and that check is the one that stops a
// 255-component lossless frame of a few hundred bytes from asking for
// gigabytes of planes.
TEST(JpegDecodeWork, EveryKindIsHeldToThePixelAndMemoryCaps) {
  const unsigned n = 256;
  for (const Kind & k : kinds) {
    Bytes f;
    (void)single_frame_file(k, n, &f);
    GIMG_Limits pixels = GIMG_LIMITS_INIT;
    pixels.max_decoded_pixels = (size_t)n * n - 1u;
    Result r = run(f, &pixels);
    EXPECT_EQ(r.load, GIMG_ERR_LIMIT) << k.name << ": pixels";
    EXPECT_EQ(r.blocks, 0u) << k.name << ": pixels";

    // Every kind here but an 8-bit single-scan sequential frame takes four
    // bytes a sample (the loader's estimate); that one takes one.
    const bool one_byte = k.process == 's' && k.precision == 8 &&
        !k.per_component;
    GIMG_Limits memory = GIMG_LIMITS_INIT;
    memory.max_memory = (size_t)n * n * (size_t)k.ncomp * (one_byte ? 1u : 4u) - 1u;
    r = run(f, &memory);
    EXPECT_EQ(r.load, GIMG_ERR_LIMIT) << k.name << ": memory";
    EXPECT_EQ(r.blocks, 0u) << k.name << ": memory";
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
