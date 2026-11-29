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
 * Frames as wide and as tall as T.81 allows: X and Y are sixteen bits
 * (B.2.2), so 65535.
 *
 * Every process writes and reads a picture 65535 samples wide, and a few
 * write one 65535 tall. What is checked is the decode, not only the result:
 * the picture repeats every 32 columns (or rows), which every MCU size and
 * every hierarchical level divides, so an index that wrapped, a block placed
 * in the wrong column or an MCU counted short shows as a column that does not
 * repeat; and a period of columns near the start must equal the same
 * columns of the same picture written 640 wide, which the rest of the suite checks against
 * the references. A lossless frame must give the samples back exactly.
 *
 * Both directions used to stop at 32768, a cap of this library's own: the
 * writer refused a wider raster with GIMG_ERR_UNSUPPORTED and no reason,
 * whatever the process (which is why the default-limits measurement could not
 * make its 65535 x 512 progressive CMYK and hierarchical files), and the
 * reader refused such a frame with GIMG_ERR_LIMIT whatever the limits said.
 * A raster past 65535 is refused, saying why.
 */

#include <cstdint>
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

constexpr uint32_t kMax = 65535u;
constexpr uint32_t kPeriod = 32u;
/** How far from either end a column is left alone: padding, edge
 * replication and the last partial MCU reach this far, and in a hierarchical
 * sequence of three levels an edge block of the smallest frame covers 64
 * columns of the largest before its filters spread it further. */
constexpr uint32_t kMargin = 256u;
/** The narrow twin's width: twice the margin, and a period between. */
constexpr uint32_t kNarrow = 2u * kMargin + 4u * kPeriod;

struct Saved {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  Bytes file;
  std::vector<GIMG_Diagnostic> diags;
};

Saved save(const GIMG_Doc * doc, const GIMG_Save_Options * opts) {
  Saved out;
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory_output(&s) != GIMG_OK) {
    ADD_FAILURE() << "no output stream";
    return out;
  }
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  GIMG_Diagnostics d;
  std::memset(&d, 0, sizeof d);
  gimg_diagnostics_init(&d, nullptr);
  report.diagnostics = &d;
  out.result = gimg_doc_save(doc, s, "jpeg", opts, &report);
  const void * buf = nullptr;
  size_t size = 0;
  gimg_stream_output_buffer(s, &buf, &size);
  out.file.assign((const uint8_t *)buf, (const uint8_t *)buf + size);
  for (size_t i = 0; i < d.count; i++) {
    out.diags.push_back(d.items[i]);
  }
  gimg_diagnostics_destroy(&d);
  gimg_stream_destroy(s);
  return out;
}

/** The decode of a file, or a null raster with the result that stopped it. */
struct Decoded {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  GIMG_Raster * raster = nullptr;
  Decoded() = default;
  Decoded(const Decoded &) = delete;
  Decoded & operator=(const Decoded &) = delete;
  ~Decoded() { gimg_raster_destroy(raster); }
};

void decode(const Bytes & file, Decoded & out) {
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Load_Options lo = GIMG_LOAD_OPTIONS_INIT;
  GIMG_Doc * doc = nullptr;
  out.result = gimg_doc_load(s, &lo, nullptr, &doc);
  if (out.result == GIMG_OK) {
    GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
    out.result = gimg_item_decode(gimg_doc_item(doc, 0), &o, &out.raster);
    gimg_doc_destroy(doc);
  }
  gimg_stream_destroy(s);
}

/** A W x H raster of @p fmt whose content repeats every kPeriod columns and
 * rows: smooth inside a period, different in every channel. */
GIMG_Raster * periodic(uint32_t w, uint32_t h, const GIMG_Pixel_Format * fmt) {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(
      gimg_raster_create(w, h, fmt, GIMG_RASTER_OWNED, nullptr, 0, &r), GIMG_OK);
  if (!r) {
    return nullptr;
  }
  const unsigned bits = gimg_pixel_format_channel_bits(fmt, 0);
  const uint32_t n = fmt->channel_count;
  unsigned char * base = (unsigned char *)gimg_raster_pixels(r);
  for (uint32_t y = 0; y < h; y++) {
    unsigned char * row = base + (size_t)y * gimg_raster_stride_bytes(r);
    const uint32_t py = y % kPeriod;
    for (uint32_t x = 0; x < w; x++) {
      const uint32_t px = x % kPeriod;
      for (uint32_t c = 0; c < n; c++) {
        uint32_t v = 40u + px * 4u + py * 2u + c * 23u; // 40..243
        if (fmt->channel_model == GIMG_CHANNEL_RGBA && c == 3u) {
          v = 255u;
        }
        const size_t at = (size_t)x * n + c;
        if (bits == 16u) {
          const uint16_t s16 = (uint16_t)(v * 257u);
          std::memcpy(row + at * 2u, &s16, sizeof s16);
        }
        else if (bits == 12u) {
          const uint16_t s12 = (uint16_t)(v * 16u);
          std::memcpy(row + at * 2u, &s12, sizeof s12);
        }
        else {
          row[at] = (unsigned char)v;
        }
      }
    }
  }
  return r;
}

/** Sample @p c of pixel (x, y), at the raster's depth. */
uint32_t at(const GIMG_Raster * r, uint32_t x, uint32_t y, uint32_t c) {
  const GIMG_Pixel_Format * f = gimg_raster_format(r);
  const unsigned char * row =
      (const unsigned char *)gimg_raster_pixels_const(r) +
      (size_t)y * gimg_raster_stride_bytes(r);
  const size_t i = (size_t)x * f->channel_count + c;
  if (gimg_pixel_format_channel_bits(f, 0) > 8u) {
    uint16_t v;
    std::memcpy(&v, row + i * 2u, sizeof v);
    return v;
  }
  return row[i];
}

struct Process {
  const char * name;
  const GIMG_Pixel_Format * fmt;
  void (*set)(GIMG_Save_Options &);
  bool lossless;
};

GIMG_Pixel_Format five_components() {
  GIMG_Pixel_Format f;
  EXPECT_EQ(gimg_pixel_format_multichannel(5, 8, &f), GIMG_OK);
  return f;
}
const GIMG_Pixel_Format kFive = five_components();

const Process kProcesses[] = {
    {"baseline 4:2:0", &GIMG_PIXEL_RGBA8, [](GIMG_Save_Options &) {}, false},
    {"baseline 4:2:2", &GIMG_PIXEL_RGBA8,
        [](GIMG_Save_Options & o) {
          o.jpeg_chroma_subsampling = GIMG_JPEG_CHROMA_422;
        },
        false},
    {"baseline 4:4:4", &GIMG_PIXEL_RGBA8,
        [](GIMG_Save_Options & o) {
          o.jpeg_chroma_subsampling = GIMG_JPEG_CHROMA_444;
        },
        false},
    {"baseline gray", &GIMG_PIXEL_GRAY8, [](GIMG_Save_Options &) {}, false},
    {"baseline cmyk", &GIMG_PIXEL_CMYK8, [](GIMG_Save_Options &) {}, false},
    {"ycck", &GIMG_PIXEL_CMYK8,
        [](GIMG_Save_Options & o) { o.jpeg_cmyk_transform = 2; }, false},
    {"restart every MCU", &GIMG_PIXEL_RGBA8,
        [](GIMG_Save_Options & o) { o.jpeg_restart_interval = 1; }, false},
    {"non-interleaved", &GIMG_PIXEL_RGBA8,
        [](GIMG_Save_Options & o) { o.jpeg_non_interleaved = 1; }, false},
    {"five components", &kFive, [](GIMG_Save_Options &) {}, false},
    {"progressive 4:2:0", &GIMG_PIXEL_RGBA8,
        [](GIMG_Save_Options & o) { o.jpeg_progressive = 1; }, false},
    {"progressive cmyk", &GIMG_PIXEL_CMYK8,
        [](GIMG_Save_Options & o) { o.jpeg_progressive = 1; }, false},
    {"arithmetic", &GIMG_PIXEL_RGBA8,
        [](GIMG_Save_Options & o) { o.jpeg_arithmetic = 1; }, false},
    {"arithmetic progressive", &GIMG_PIXEL_RGBA8,
        [](GIMG_Save_Options & o) {
          o.jpeg_arithmetic = 1;
          o.jpeg_progressive = 1;
        },
        false},
    {"12-bit", &GIMG_PIXEL_RGBA16,
        [](GIMG_Save_Options & o) { o.jpeg_precision = 12; }, false},
    {"12-bit progressive cmyk", &GIMG_PIXEL_CMYK16,
        [](GIMG_Save_Options & o) {
          o.jpeg_precision = 12;
          o.jpeg_progressive = 1;
        },
        false},
    {"lossless 8-bit", &GIMG_PIXEL_RGBA8,
        [](GIMG_Save_Options & o) { o.jpeg_lossless_predictor = 4; }, true},
    {"lossless 16-bit", &GIMG_PIXEL_RGBA16,
        [](GIMG_Save_Options & o) {
          o.jpeg_lossless_predictor = 7;
          o.jpeg_precision = 16;
        },
        true},
    {"lossless arithmetic", &GIMG_PIXEL_GRAY8,
        [](GIMG_Save_Options & o) {
          o.jpeg_lossless_predictor = 1;
          o.jpeg_arithmetic = 1;
        },
        true},
    {"hierarchical, 2 levels", &GIMG_PIXEL_RGBA8,
        [](GIMG_Save_Options & o) { o.jpeg_hierarchical_levels = 2; }, false},
    {"hierarchical, 3 levels, progressive", &GIMG_PIXEL_RGBA8,
        [](GIMG_Save_Options & o) {
          o.jpeg_hierarchical_levels = 3;
          o.jpeg_progressive = 1;
        },
        false},
    {"hierarchical cmyk", &GIMG_PIXEL_CMYK8,
        [](GIMG_Save_Options & o) { o.jpeg_hierarchical_levels = 1; }, false},
    {"hierarchical lossless", &GIMG_PIXEL_RGBA8,
        [](GIMG_Save_Options & o) {
          o.jpeg_hierarchical_levels = 2;
          o.jpeg_lossless_predictor = 1;
        },
        true},
};

/** Write @p fmt at W x H with @p p and decode it. */
void write_and_read(const Process & p, uint32_t w, uint32_t h,
    GIMG_Raster ** src_out, Decoded & out) {
  GIMG_Raster * src = periodic(w, h, p.fmt);
  ASSERT_NE(src, nullptr);
  *src_out = src;
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_from_raster(src, &doc), GIMG_OK);
  GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
  p.set(o);
  // The picture is 1 to 3 million samples; the default memory cap holds the
  // save, and the decode under the default limits is part of what is shown.
  const Saved s = save(doc, &o);
  gimg_doc_destroy(doc);
  ASSERT_EQ(s.result, GIMG_OK);
  decode(s.file, out);
  ASSERT_EQ(out.result, GIMG_OK);
  ASSERT_EQ(gimg_raster_width(out.raster), w);
  ASSERT_EQ(gimg_raster_height(out.raster), h);
}

/**
 * Check one decode along one axis: the samples at @p from.. repeat every
 * kPeriod along that axis, and the first ones equal @p narrow's.
 */
void check(const Process & p, const GIMG_Raster * src, const GIMG_Raster * got,
    const GIMG_Raster * narrow, bool across) {
  const uint32_t w = gimg_raster_width(got), h = gimg_raster_height(got);
  const uint32_t n = gimg_raster_format(got)->channel_count;
  const uint32_t len = across ? w : h, other = across ? h : w;
  auto sample = [&](const GIMG_Raster * r, uint32_t along, uint32_t o,
                    uint32_t c) {
    return across ? at(r, along, o, c) : at(r, o, along, c);
  };
  const uint32_t lo = kMargin, hi = len - kMargin;
  size_t not_repeating = 0, first_bad = 0;
  for (uint32_t i = lo + kPeriod; i < hi; i++) {
    const uint32_t ref = lo + (i - lo) % kPeriod;
    for (uint32_t o = 0; o < other; o++) {
      for (uint32_t c = 0; c < n; c++) {
        if (sample(got, i, o, c) != sample(got, ref, o, c)) {
          if (not_repeating++ == 0u) {
            first_bad = i;
          }
        }
      }
    }
  }
  EXPECT_EQ(not_repeating, 0u)
      << p.name << ": first at " << (across ? "column " : "row ")
      << first_bad;
  size_t unlike_narrow = 0;
  for (uint32_t i = kMargin; i < kMargin + kPeriod; i++) {
    for (uint32_t o = 0; o < other; o++) {
      for (uint32_t c = 0; c < n; c++) {
        unlike_narrow += sample(got, i, o, c) != sample(narrow, i, o, c);
      }
    }
  }
  EXPECT_EQ(unlike_narrow, 0u)
      << p.name << ": the wide frame's early " << (across ? "columns" : "rows")
      << " are not the narrow frame's";
  if (p.lossless) {
    size_t wrong = 0;
    for (uint32_t i = 0; i < len; i++) {
      for (uint32_t o = 0; o < other; o++) {
        for (uint32_t c = 0; c < n; c++) {
          wrong += sample(got, i, o, c) != sample(src, i, o, c);
        }
      }
    }
    EXPECT_EQ(wrong, 0u) << p.name << ": a lossless frame changed samples";
  }
}

TEST(JpegWideFrames, EveryProcessWritesAndReadsA65535WideFrame) {
  const uint32_t h = 16;
  for (const Process & p : kProcesses) {
    SCOPED_TRACE(p.name);
    GIMG_Raster * src = nullptr;
    GIMG_Raster * nsrc = nullptr;
    Decoded wide, narrow;
    write_and_read(p, kMax, h, &src, wide);
    write_and_read(p, kNarrow, h, &nsrc, narrow);
    if (wide.raster && narrow.raster) {
      check(p, src, wide.raster, narrow.raster, true);
    }
    gimg_raster_destroy(src);
    gimg_raster_destroy(nsrc);
  }
}

TEST(JpegWideFrames, ProcessesWriteAndReadA65535TallFrame) {
  const uint32_t w = 16;
  const char * const tall[] = {"baseline 4:2:0", "progressive cmyk",
      "arithmetic", "12-bit", "lossless 16-bit", "hierarchical, 2 levels",
      "restart every MCU"};
  for (const Process & p : kProcesses) {
    bool wanted = false;
    for (const char * t : tall) {
      wanted = wanted || std::string(t) == p.name;
    }
    if (!wanted) {
      continue;
    }
    SCOPED_TRACE(p.name);
    GIMG_Raster * src = nullptr;
    GIMG_Raster * nsrc = nullptr;
    Decoded big, small;
    write_and_read(p, w, kMax, &src, big);
    write_and_read(p, w, kNarrow, &nsrc, small);
    if (big.raster && small.raster) {
      check(p, src, big.raster, small.raster, false);
    }
    gimg_raster_destroy(src);
    gimg_raster_destroy(nsrc);
  }
}

TEST(JpegWideFrames, ARasterPast65535IsRefusedSayingWhy) {
  for (const auto & wh : {std::pair<uint32_t, uint32_t>{kMax + 1u, 1u},
           std::pair<uint32_t, uint32_t>{1u, kMax + 1u}}) {
    SCOPED_TRACE(std::to_string(wh.first) + " x " + std::to_string(wh.second));
    for (const Process & p : kProcesses) {
      SCOPED_TRACE(p.name);
      GIMG_Raster * r = nullptr;
      ASSERT_EQ(gimg_raster_create(wh.first, wh.second, p.fmt,
                    GIMG_RASTER_OWNED, nullptr, 0, &r),
          GIMG_OK);
      GIMG_Doc * doc = nullptr;
      ASSERT_EQ(gimg_doc_from_raster(r, &doc), GIMG_OK);
      GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
      p.set(o);
      const Saved s = save(doc, &o);
      EXPECT_EQ(s.result, GIMG_ERR_UNSUPPORTED);
      EXPECT_TRUE(s.file.empty());
      ASSERT_EQ(s.diags.size(), 1u);
      EXPECT_EQ(s.diags[0].severity, GIMG_DIAG_ERROR);
      EXPECT_STREQ(s.diags[0].codec_name, "jpeg");
      ASSERT_NE(s.diags[0].recommended_action, nullptr);
      EXPECT_NE(std::string(s.diags[0].recommended_action).find("65535"),
          std::string::npos);
      gimg_doc_destroy(doc);
      gimg_raster_destroy(r);
    }
  }
}

} // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
