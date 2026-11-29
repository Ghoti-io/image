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
 * What the writers make of ink rasters - CMYK, and GIMG_CHANNEL_UNKNOWN
 * rasters with and without a stated polarity - and whether a save that
 * succeeds keeps what the samples mean.
 *
 * - JPEG refuses a raster of inks that are not CMYK (an UNKNOWN raster that
 *   states a polarity, as a TIFF InkSet 2 page decodes to), whatever the
 *   count and the process, with an error in the save report. Four such inks
 *   used to be written with no ink statement and read back as Adobe CMYK.
 * - JPEG writes three components of no meaning as they are; the DCT paths
 *   used to convert them as though they were RGB.
 */

#include <cstdint>
#include <cstring>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/ops.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

struct Saved {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  Bytes file;
  std::vector<GIMG_Diagnostic> diags;
};

Saved save(const GIMG_Doc * doc, const char * format,
    const GIMG_Save_Options * opts) {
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
  out.result = gimg_doc_save(doc, s, format, opts, &report);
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

std::string listed(const Saved & s) {
  std::string out;
  for (const GIMG_Diagnostic & d : s.diags) {
    out += std::string(out.empty() ? "" : " | ") +
        (d.severity == GIMG_DIAG_ERROR ? "error " : "warning ") +
        (d.codec_name ? d.codec_name : "?") + ": " +
        (d.recommended_action ? d.recommended_action : "(null)");
  }
  return out.empty() ? "(none)" : out;
}

/** The one error a refused save reported, or nullptr. */
const GIMG_Diagnostic * the_refusal(const Saved & s) {
  const GIMG_Diagnostic * found = nullptr;
  size_t errors = 0;
  for (const GIMG_Diagnostic & d : s.diags) {
    if (d.severity == GIMG_DIAG_ERROR) {
      found = &d;
      errors++;
    }
  }
  return errors == 1u && s.diags.size() == 1u ? found : nullptr;
}

/** A loaded file and its first item's decode. */
struct Loaded {
  GIMG_Result load = GIMG_ERR_INTERNAL;
  GIMG_Result decode = GIMG_ERR_INTERNAL;
  Bytes keep;
  GIMG_Doc * doc = nullptr;
  GIMG_Raster * raster = nullptr;
  Loaded() = default;
  Loaded(const Loaded &) = delete;
  Loaded & operator=(const Loaded &) = delete;
  ~Loaded() {
    gimg_raster_destroy(raster);
    if (doc) {
      gimg_doc_destroy(doc);
    }
  }
};

void load(const Bytes & file, Loaded & l) {
  l.keep = file;
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(l.keep.data(), l.keep.size(), &s),
      GIMG_OK);
  GIMG_Load_Options lo = GIMG_LOAD_OPTIONS_INIT;
  l.load = gimg_doc_load(s, &lo, nullptr, &l.doc);
  gimg_stream_destroy(s);
  if (l.load != GIMG_OK) {
    return;
  }
  GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
  l.decode = gimg_item_decode(gimg_doc_item(l.doc, 0), &o, &l.raster);
}

GCOL_CMYK_Polarity polarity(const GIMG_Raster * r) {
  const GCOL_Color_Info * ci = gimg_raster_color_info_const(r);
  return ci ? ci->cmyk_polarity : GCOL_CMYK_POLARITY_UNKNOWN;
}

const char * model_name(GIMG_Channel_Model m) {
  switch (m) {
  case GIMG_CHANNEL_GRAY:
    return "GRAY";
  case GIMG_CHANNEL_RGB:
    return "RGB";
  case GIMG_CHANNEL_RGBA:
    return "RGBA";
  case GIMG_CHANNEL_CMYK:
    return "CMYK";
  case GIMG_CHANNEL_UNKNOWN:
    return "UNKNOWN";
  default:
    return "other";
  }
}

/**
 * A W x H raster of @p channels at @p bits with model @p model, smooth
 * content (so a lossy coder keeps it close), stating @p p; UNKNOWN states
 * nothing at all.
 */
GIMG_Raster * make_raster(GIMG_Channel_Model model, uint8_t channels,
    uint8_t bits, GCOL_CMYK_Polarity p, uint32_t w = 16, uint32_t h = 16) {
  GIMG_Pixel_Format f;
  EXPECT_EQ(gimg_pixel_format_multichannel(channels, bits, &f), GIMG_OK);
  f.channel_model = model;
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(
      gimg_raster_create(w, h, &f, GIMG_RASTER_OWNED, nullptr, 0, &r), GIMG_OK);
  if (!r) {
    return nullptr;
  }
  unsigned char * base = (unsigned char *)gimg_raster_pixels(r);
  for (uint32_t y = 0; y < h; y++) {
    unsigned char * row = base + (size_t)y * gimg_raster_stride_bytes(r);
    for (uint32_t x = 0; x < w; x++) {
      for (uint32_t c = 0; c < channels; c++) {
        // Each channel a different smooth ramp, away from both ends.
        const uint32_t v8 = 32u + ((x * 6u + y * 3u + c * 37u) % 192u);
        const uint32_t v = bits == 16u ? v8 * 257u : v8;
        const size_t at = (size_t)x * channels + c;
        if (bits == 16u) {
          const uint16_t s = (uint16_t)v;
          std::memcpy(row + at * 2u, &s, sizeof s);
        }
        else {
          row[at] = (unsigned char)v;
        }
      }
    }
  }
  if (p != GCOL_CMYK_POLARITY_UNKNOWN) {
    GCOL_Color_Info ci;
    gcol_color_info_default(&ci);
    ci.cmyk_polarity = p;
    EXPECT_EQ(gimg_raster_set_color_info(r, &ci), GIMG_OK);
  }
  return r;
}

GIMG_Doc * doc_of(const GIMG_Raster * r) {
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_from_raster(r, &doc), GIMG_OK);
  return doc;
}

/** The JPEG processes, each as save options. */
struct Process {
  const char * name;
  void (*set)(GIMG_Save_Options &);
};
const Process kJpegProcesses[] = {
    {"baseline", [](GIMG_Save_Options &) {}},
    {"progressive", [](GIMG_Save_Options & o) { o.jpeg_progressive = 1; }},
    {"arithmetic", [](GIMG_Save_Options & o) { o.jpeg_arithmetic = 1; }},
    {"12-bit", [](GIMG_Save_Options & o) { o.jpeg_precision = 12; }},
    {"lossless", [](GIMG_Save_Options & o) { o.jpeg_lossless_predictor = 1; }},
    {"hierarchical",
        [](GIMG_Save_Options & o) { o.jpeg_hierarchical_levels = 2; }},
    {"non-interleaved",
        [](GIMG_Save_Options & o) { o.jpeg_non_interleaved = 1; }},
};

TEST(WriterInkRasters, JpegRefusesInksThatAreNotCmykSayingWhy) {
  for (uint8_t inks : {1u, 2u, 3u, 4u, 5u}) {
    for (uint8_t bits : {8u, 16u}) {
      for (GCOL_CMYK_Polarity p :
          {GCOL_CMYK_POLARITY_REFLECTION, GCOL_CMYK_POLARITY_INK}) {
        GIMG_Raster * r = make_raster(GIMG_CHANNEL_UNKNOWN, inks, bits, p);
        ASSERT_NE(r, nullptr);
        GIMG_Doc * doc = doc_of(r);
        for (const Process & proc : kJpegProcesses) {
          SCOPED_TRACE(std::to_string(inks) + " inks, " +
              std::to_string(bits) + "-bit, " +
              (p == GCOL_CMYK_POLARITY_INK ? "INK, " : "REFLECTION, ") +
              proc.name);
          GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
          proc.set(o);
          const Saved s = save(doc, "jpeg", &o);
          std::string read_back;
          if (s.result == GIMG_OK) {
            Loaded back;
            load(s.file, back);
            read_back = back.raster
                ? std::string(model_name(
                      gimg_raster_format(back.raster)->channel_model)) +
                    " of " +
                    std::to_string(
                        gimg_raster_format(back.raster)->channel_count) +
                    ", polarity " + std::to_string((int)polarity(back.raster))
                : "nothing readable";
          }
          EXPECT_EQ(s.result, GIMG_ERR_UNSUPPORTED)
              << "written, and read back as " << read_back;
          if (s.result == GIMG_OK) {
            continue;
          }
          EXPECT_TRUE(s.file.empty()) << s.file.size() << " bytes written";
          const GIMG_Diagnostic * d = the_refusal(s);
          EXPECT_NE(d, nullptr) << listed(s);
          if (d) {
            EXPECT_STREQ(d->codec_name, "jpeg");
            const std::string why =
                d->recommended_action ? d->recommended_action : "";
            EXPECT_NE(why.find("inks"), std::string::npos) << why;
          }
        }
        gimg_doc_destroy(doc);
        gimg_raster_destroy(r);
      }
    }
  }
}

TEST(WriterInkRasters, JpegStillWritesComponentsOfNoMeaningAndCmyk) {
  // The controls: what the refusal must not reach. Channels that state no
  // polarity are T.81 components; CMYK in either polarity is Adobe CMYK.
  GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
  o.jpeg_lossless_predictor = 1;
  for (uint8_t n : {2u, 5u}) {
    SCOPED_TRACE(n);
    GIMG_Raster * r =
        make_raster(GIMG_CHANNEL_UNKNOWN, n, 8, GCOL_CMYK_POLARITY_UNKNOWN);
    GIMG_Doc * doc = doc_of(r);
    const Saved s = save(doc, "jpeg", &o);
    ASSERT_EQ(s.result, GIMG_OK) << listed(s);
    Loaded back;
    load(s.file, back);
    ASSERT_EQ(back.decode, GIMG_OK);
    EXPECT_EQ(gimg_raster_format(back.raster)->channel_model,
        GIMG_CHANNEL_UNKNOWN);
    gimg_doc_destroy(doc);
    gimg_raster_destroy(r);
  }
  for (GCOL_CMYK_Polarity p :
      {GCOL_CMYK_POLARITY_INK, GCOL_CMYK_POLARITY_REFLECTION}) {
    GIMG_Raster * r = make_raster(GIMG_CHANNEL_CMYK, 4, 8, p);
    GIMG_Doc * doc = doc_of(r);
    const Saved s = save(doc, "jpeg", &o);
    ASSERT_EQ(s.result, GIMG_OK) << listed(s);
    gimg_doc_destroy(doc);
    gimg_raster_destroy(r);
  }
}

// ---------------------------------------------------------------------------
// Components of no meaning
// ---------------------------------------------------------------------------

/** Every sample, pixel by pixel, at the raster's depth. */
std::vector<uint32_t> samples_of(const GIMG_Raster * r) {
  std::vector<uint32_t> out;
  const GIMG_Pixel_Format * f = gimg_raster_format(r);
  const bool wide = gimg_pixel_format_channel_bits(f, 0) > 8u;
  const unsigned char * base =
      (const unsigned char *)gimg_raster_pixels_const(r);
  for (uint32_t y = 0; y < gimg_raster_height(r); y++) {
    const unsigned char * row = base + (size_t)y * gimg_raster_stride_bytes(r);
    for (size_t i = 0; i < (size_t)gimg_raster_width(r) * f->channel_count;
         i++) {
      if (wide) {
        uint16_t v;
        std::memcpy(&v, row + i * 2u, sizeof v);
        out.push_back(v);
      }
      else {
        out.push_back(row[i]);
      }
    }
  }
  return out;
}

/** Mean and largest absolute difference of two equal-length lists. */
struct Diff {
  double mean = 1e9;
  uint32_t max = 0xFFFFFFFFu;
};
Diff diff(const std::vector<uint32_t> & a, const std::vector<uint32_t> & b) {
  Diff d;
  if (a.size() != b.size() || a.empty()) {
    return d;
  }
  double sum = 0;
  d.max = 0;
  for (size_t i = 0; i < a.size(); i++) {
    const uint32_t e = a[i] > b[i] ? a[i] - b[i] : b[i] - a[i];
    sum += e;
    d.max = e > d.max ? e : d.max;
  }
  d.mean = sum / (double)a.size();
  return d;
}

TEST(WriterInkRasters, JpegWritesThreeComponentsOfNoMeaningAsTheyAre) {
  // Three components with no color meaning are written as they are, with an
  // Adobe marker of transform 0 saying "not YCbCr" so that a reader does not
  // convert them. The DCT paths used to convert them as though they were RGB
  // first, so the marker told the reader to keep values that were not the
  // samples. The lossless and 12-bit paths never did.
  GIMG_Raster * r =
      make_raster(GIMG_CHANNEL_UNKNOWN, 3, 8, GCOL_CMYK_POLARITY_UNKNOWN);
  ASSERT_NE(r, nullptr);
  GIMG_Doc * doc = doc_of(r);
  const std::vector<uint32_t> src = samples_of(r);
  for (const Process & proc : kJpegProcesses) {
    if (std::string(proc.name) == "12-bit") {
      continue; // An 8-bit raster; the 12-bit path is not this one's.
    }
    SCOPED_TRACE(proc.name);
    GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
    o.jpeg_quality = 100;
    proc.set(o);
    const Saved s = save(doc, "jpeg", &o);
    ASSERT_EQ(s.result, GIMG_OK) << listed(s);
    Loaded back;
    load(s.file, back);
    ASSERT_EQ(back.decode, GIMG_OK);
    const GIMG_Pixel_Format * bf = gimg_raster_format(back.raster);
    ASSERT_GE(bf->channel_count, 3u);
    const std::vector<uint32_t> got = samples_of(back.raster);
    std::vector<uint32_t> a, b;
    for (size_t px = 0; px < src.size() / 3u; px++) {
      for (size_t c = 0; c < 3u; c++) {
        a.push_back(src[px * 3u + c]);
        b.push_back(got[px * bf->channel_count + c]);
      }
    }
    const Diff d = diff(a, b);
    EXPECT_LE(d.mean, 1.0) << "max " << d.max;
    EXPECT_LE(d.max, 8u) << "mean " << d.mean;
  }
  gimg_doc_destroy(doc);
  gimg_raster_destroy(r);
}

} // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
