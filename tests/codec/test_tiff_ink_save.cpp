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
 * What the TIFF writer makes of ink samples: the polarity a raster states,
 * and the pages whose inks are not CMYK.
 *
 * - A separated page's samples are coverage, 0 for no ink (TIFF 6.0 section
 *   16, DotRange's default). A raster that says 0 is full ink - every JPEG
 *   CMYK load says so - is complemented on the way out, so a JPEG's CMYK
 *   saved as a TIFF is the same picture to this library and to libtiff. A
 *   raster that states no polarity is written as it stands: it is taken to
 *   hold the file's own convention, as the JPEG writer takes an unstated one
 *   to be JPEG's.
 *
 * Before this the samples were written as they stood whatever the raster
 * said, and a JPEG's CMYK came out of a TIFF save as a photographic negative.
 */

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/ops.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <iterator>
#include <map>
#include <string>
#include <system_error>
#include <vector>

#include "../oracle_gate.h"

namespace {

using Bytes = std::vector<uint8_t>;

Bytes read_file(const std::string & path) {
  std::ifstream f(path, std::ios::binary);
  return Bytes((std::istreambuf_iterator<char>(f)),
      std::istreambuf_iterator<char>());
}

std::string jpeg_dir() { return std::string(GIMG_TEST_DATA_JPEG); }

/** A loaded document and the decode of its first item. */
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

/** What one save produced: its result, the bytes and the report's list. */
struct Saved {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  Bytes file;
  std::vector<GIMG_Diagnostic> diags;
};

Saved save(const GIMG_Doc * doc, const char * format,
    const GIMG_Save_Options * opts = nullptr) {
  Saved out;
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory_output(&s) != GIMG_OK) {
    ADD_FAILURE() << "no output stream";
    return out;
  }
  GIMG_Save_Options defaults = GIMG_SAVE_OPTIONS_INIT;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  GIMG_Diagnostics d;
  std::memset(&d, 0, sizeof d);
  gimg_diagnostics_init(&d, nullptr);
  report.diagnostics = &d;
  out.result = gimg_doc_save(doc, s, format, opts ? opts : &defaults, &report);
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

/** A one-item document holding a copy of @p r. */
GIMG_Doc * doc_of(const GIMG_Raster * r) {
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_from_raster(r, &doc), GIMG_OK);
  return doc;
}

GCOL_CMYK_Polarity polarity(const GIMG_Raster * r) {
  const GCOL_Color_Info * ci = gimg_raster_color_info_const(r);
  return ci ? ci->cmyk_polarity : GCOL_CMYK_POLARITY_UNKNOWN;
}

/** Restate @p r's polarity, keeping the rest of its colour info. */
void set_polarity(GIMG_Raster * r, GCOL_CMYK_Polarity p) {
  GCOL_Color_Info ci;
  const GCOL_Color_Info * had = gimg_raster_color_info_const(r);
  if (had) {
    ci = *had;
  }
  else {
    gcol_color_info_default(&ci);
  }
  ci.cmyk_polarity = p;
  ASSERT_EQ(gimg_raster_set_color_info(r, &ci), GIMG_OK);
}

unsigned depth(const GIMG_Raster * r) {
  return gimg_pixel_format_channel_bits(gimg_raster_format(r), 0);
}

uint32_t full_scale(const GIMG_Raster * r) {
  return depth(r) == 16u ? 0xFFFFu : 0xFFu;
}

/** Every sample, pixel by pixel, at the raster's depth. */
std::vector<uint32_t> samples_of(const GIMG_Raster * r) {
  std::vector<uint32_t> out;
  const GIMG_Pixel_Format * f = gimg_raster_format(r);
  const bool wide = depth(r) == 16u;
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

/** A copy of @p r with every sample complemented and the polarity flipped:
 * the same picture, stated the other way round. */
GIMG_Raster * complemented(const GIMG_Raster * r) {
  GIMG_Raster * c = nullptr;
  EXPECT_EQ(gimg_raster_copy(r, &c), GIMG_OK);
  if (!c) {
    return nullptr;
  }
  const GIMG_Pixel_Format * f = gimg_raster_format(c);
  const bool wide = depth(c) == 16u;
  unsigned char * base = (unsigned char *)gimg_raster_pixels(c);
  for (uint32_t y = 0; y < gimg_raster_height(c); y++) {
    unsigned char * row = base + (size_t)y * gimg_raster_stride_bytes(c);
    for (size_t i = 0; i < (size_t)gimg_raster_width(c) * f->channel_count;
         i++) {
      if (wide) {
        uint16_t v;
        std::memcpy(&v, row + i * 2u, sizeof v);
        v = (uint16_t)(0xFFFFu - v);
        std::memcpy(row + i * 2u, &v, sizeof v);
      }
      else {
        row[i] = (unsigned char)(0xFFu - row[i]);
      }
    }
  }
  const GCOL_CMYK_Polarity p = polarity(r);
  set_polarity(c, p == GCOL_CMYK_POLARITY_INK ? GCOL_CMYK_POLARITY_REFLECTION
                                              : GCOL_CMYK_POLARITY_INK);
  return c;
}

/** The raster as RGBA at its own depth, through the library's conversion,
 * which reads the polarity: two rasters that convert equal are one picture. */
std::vector<uint32_t> as_rgba(const GIMG_Raster * r) {
  GIMG_Raster * rgba = nullptr;
  const GIMG_Result cr = gimg_ops_convert_pixel_format(
      r, depth(r) == 16u ? &GIMG_PIXEL_RGBA16 : &GIMG_PIXEL_RGBA8, &rgba);
  EXPECT_EQ(cr, GIMG_OK);
  if (cr != GIMG_OK) {
    return {};
  }
  std::vector<uint32_t> v = samples_of(rgba);
  gimg_raster_destroy(rgba);
  return v;
}

/** The CMYK JPEG fixtures, 8-bit and 12-bit (which decodes to CMYK16). */
const char * const kCmykJpegs[] = {
    "cmyk_ljt_sub.jpg", "cmyk_ours_arith.jpg", "cmyk12_ljt_seq.jpg"};

TEST(TiffInkSave, AJpegCmykSavedAsTiffIsTheSamePicture) {
  for (const char * name : kCmykJpegs) {
    SCOPED_TRACE(name);
    Loaded j;
    load(read_file(jpeg_dir() + "/" + name), j);
    ASSERT_EQ(j.load, GIMG_OK);
    ASSERT_EQ(j.decode, GIMG_OK);
    ASSERT_EQ(gimg_raster_format(j.raster)->channel_model, GIMG_CHANNEL_CMYK);
    ASSERT_EQ(polarity(j.raster), GCOL_CMYK_POLARITY_INK);

    const Saved t = save(j.doc, "tiff");
    ASSERT_EQ(t.result, GIMG_OK);
    Loaded back;
    load(t.file, back);
    ASSERT_EQ(back.load, GIMG_OK);
    ASSERT_EQ(back.decode, GIMG_OK);
    ASSERT_EQ(gimg_raster_format(back.raster)->channel_model,
        GIMG_CHANNEL_CMYK);
    EXPECT_EQ(polarity(back.raster), GCOL_CMYK_POLARITY_REFLECTION);
    ASSERT_EQ(depth(back.raster), depth(j.raster));

    // The file holds coverage: the JPEG's samples, complemented.
    const std::vector<uint32_t> src = samples_of(j.raster);
    const std::vector<uint32_t> got = samples_of(back.raster);
    ASSERT_EQ(src.size(), got.size());
    const uint32_t max = full_scale(j.raster);
    size_t wrong = 0;
    for (size_t i = 0; i < src.size(); i++) {
      wrong += got[i] != max - src[i];
    }
    EXPECT_EQ(wrong, 0u) << "of " << src.size()
                         << " samples; the TIFF holds a negative when every "
                            "one is wrong";
    // And the same picture to the library's own conversion.
    EXPECT_EQ(as_rgba(back.raster), as_rgba(j.raster));
  }
}

TEST(TiffInkSave, EitherStatedPolarityWritesTheSameFile) {
  // One picture stated both ways round is one file.
  for (const char * name : kCmykJpegs) {
    SCOPED_TRACE(name);
    Loaded j;
    load(read_file(jpeg_dir() + "/" + name), j);
    ASSERT_EQ(j.decode, GIMG_OK);
    GIMG_Raster * other = complemented(j.raster);
    ASSERT_NE(other, nullptr);
    ASSERT_EQ(polarity(other), GCOL_CMYK_POLARITY_REFLECTION);
    GIMG_Doc * a = doc_of(j.raster);
    GIMG_Doc * b = doc_of(other);
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);
    for (uint8_t compression : {0u, 3u}) {
      SCOPED_TRACE(compression ? "deflate" : "stored");
      GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
      o.tiff_compression = compression;
      const Saved sa = save(a, "tiff", &o);
      const Saved sb = save(b, "tiff", &o);
      ASSERT_EQ(sa.result, GIMG_OK);
      ASSERT_EQ(sb.result, GIMG_OK);
      EXPECT_TRUE(sa.file == sb.file)
          << "the INK and the REFLECTION statement of one picture wrote "
             "different files";
    }
    gimg_doc_destroy(a);
    gimg_doc_destroy(b);
    gimg_raster_destroy(other);
  }
}

TEST(TiffInkSave, AnUnstatedPolarityIsTakenToBeTheDestinationsOwn) {
  // A control as much as a rule: neither writer refuses or flips a CMYK
  // raster that says nothing, and each writes its samples as they stand.
  for (unsigned bits : {8u, 16u}) {
    SCOPED_TRACE(bits);
    GIMG_Raster * r = nullptr;
    ASSERT_EQ(gimg_raster_create(3, 2,
                  bits == 16u ? &GIMG_PIXEL_CMYK16 : &GIMG_PIXEL_CMYK8,
                  GIMG_RASTER_OWNED, nullptr, 0, &r),
        GIMG_OK);
    {
      unsigned char * p = (unsigned char *)gimg_raster_pixels(r);
      for (uint32_t y = 0; y < 2; y++) {
        unsigned char * row = p + y * gimg_raster_stride_bytes(r);
        for (uint32_t i = 0; i < 12; i++) {
          const uint32_t v = (y * 12u + i) * 37u % 256u;
          if (bits == 16u) {
            const uint16_t w = (uint16_t)(v * 257u + y);
            std::memcpy(row + i * 2u, &w, sizeof w);
          }
          else {
            row[i] = (unsigned char)v;
          }
        }
      }
    }
    ASSERT_EQ(polarity(r), GCOL_CMYK_POLARITY_UNKNOWN);
    GIMG_Doc * doc = doc_of(r);
    const Saved t = save(doc, "tiff");
    ASSERT_EQ(t.result, GIMG_OK);
    Loaded back;
    load(t.file, back);
    ASSERT_EQ(back.decode, GIMG_OK);
    EXPECT_EQ(samples_of(back.raster), samples_of(r));
    EXPECT_EQ(polarity(back.raster), GCOL_CMYK_POLARITY_REFLECTION);
    gimg_doc_destroy(doc);
    gimg_raster_destroy(r);
  }
}

// ---------------------------------------------------------------------------
// libtiff's reading of what was written
// ---------------------------------------------------------------------------

/** tests/out/tiff-ink-save, spelled without a ".." so that the question
 * names the same path however a recording keys it. */
std::string out_dir() {
  return (std::filesystem::path(GIMG_TEST_OUT_PNG).parent_path() /
      "tiff-ink-save")
      .string();
}

ORACLE_SENTINEL(TiffInkSave, libtiff)

/** What libtiff's RGBA interface made of each file: name -> RGBA8, or
 * absent when it would not read the file. One container run for all. */
std::map<std::string, Bytes> ask_libtiff(const std::vector<std::string> & names) {
  std::map<std::string, Bytes> out;
  const std::string root = oracle_gate::repo_root();
  if (root.empty()) {
    return out;
  }
  const std::string list = out_dir() + "/batch.list";
  {
    std::ofstream f(list, std::ios::binary);
    for (const std::string & n : names) {
      f << n << "\n";
    }
  }
  const std::string answers = out_dir() + "/batch.answers";
  // The files libtiff reads are named only by the list, so they are declared:
  // a replayed answer (tests/oracle_answers.h) is libtiff's only for the bytes
  // it was recorded for, and here those bytes are the whole question.
  oracle_gate::Call call;
  call.reference = "libtiff";
  call.scratch = {out_dir()};
  call.argv = {root + "/tests/tools/tiff-oracle/build/dump_tiff_pixels_libtiff",
      "--batch", out_dir() + "/written", out_dir()};
  for (const std::string & n : names) {
    call.inputs.push_back(out_dir() + "/written/" + n);
  }
  call.stdin_path = list;
  call.stdout_path = answers;
  if (oracle_gate::run(call) != 0) {
    return out;
  }
  std::ifstream f(answers);
  std::string line;
  while (std::getline(f, line)) {
    const size_t tab = line.find('\t');
    if (tab == std::string::npos ||
        line.find("status=ok") == std::string::npos) {
      continue;
    }
    const std::string name = line.substr(0, tab);
    const Bytes blob = read_file(out_dir() + "/" + name + ".raw");
    if (blob.size() < 12u || std::memcmp(blob.data(), "TIFO", 4) != 0) {
      continue;
    }
    out[name] = Bytes(blob.begin() + 12, blob.end());
  }
  return out;
}

TEST(TiffInkSave, LibtiffReadsAJpegCmykSavedAsTiffAsTheJpegsPicture) {
  if (!oracle_gate::reachable("libtiff")) {
    GTEST_SKIP() << "the sentinel above has already failed the run";
  }
  {
    std::error_code ec;
    std::filesystem::remove_all(out_dir(), ec);
    ASSERT_TRUE(std::filesystem::create_directories(out_dir() + "/written", ec))
        << out_dir();
  }
  std::vector<std::string> names;
  std::map<std::string, Bytes> expected;
  // The 8-bit fixtures: libtiff's RGBA interface reads a separated page at 8
  // bits only, and refuses the 16-bit file the 12-bit JPEG makes (the library
  // reads that one back itself, in the tests above).
  for (const char * name : {"cmyk_ljt_sub.jpg", "cmyk_ours_arith.jpg"}) {
    Loaded j;
    load(read_file(jpeg_dir() + "/" + name), j);
    ASSERT_EQ(j.decode, GIMG_OK) << name;
    ASSERT_EQ(polarity(j.raster), GCOL_CMYK_POLARITY_INK) << name;
    const Saved t = save(j.doc, "tiff");
    ASSERT_EQ(t.result, GIMG_OK) << name;
    const std::string file = std::string(name) + ".tif";
    std::ofstream(out_dir() + "/written/" + file, std::ios::binary)
        .write((const char *)t.file.data(), (std::streamsize)t.file.size());
    names.push_back(file);
    // libtiff's separated-to-RGB rule (tif_getimage.c), on 8-bit coverage:
    // k = 255 - K, then each colour is k * (255 - ink) / 255, truncated. The
    // JPEG's samples are 0 for full ink, so the coverage the file must hold
    // is their complement.
    ASSERT_EQ(depth(j.raster), 8u) << name;
    const std::vector<uint32_t> s = samples_of(j.raster);
    auto coverage8 = [](uint32_t v) { return 0xFFu - v; };
    Bytes want;
    for (size_t i = 0; i + 3u < s.size(); i += 4u) {
      const uint32_t kk = 255u - coverage8(s[i + 3u]);
      for (size_t c = 0; c < 3u; c++) {
        want.push_back((uint8_t)((kk * (255u - coverage8(s[i + c]))) / 255u));
      }
      want.push_back(255u);
    }
    expected[file] = want;
  }
  const std::map<std::string, Bytes> got = ask_libtiff(names);
  for (const std::string & n : names) {
    SCOPED_TRACE(n);
    const auto it = got.find(n);
    ASSERT_NE(it, got.end()) << "libtiff would not read what was written";
    const Bytes & want = expected[n];
    ASSERT_EQ(it->second.size(), want.size());
    size_t wrong = 0;
    for (size_t i = 0; i < want.size(); i++) {
      wrong += it->second[i] != want[i];
    }
    EXPECT_EQ(wrong, 0u) << "of " << want.size() << " RGBA bytes";
  }
}


} // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
