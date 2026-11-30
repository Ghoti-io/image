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
 *   saved as a TIFF is the same picture to this library and to libtiff.
 * - A raster that states no polarity means one thing to both writers: 0 is
 *   no ink (GIMG_CMYK_UNSTATED_NO_INK, the default), or 0 is full ink when
 *   GIMG_Save_Options.cmyk_unstated says so. Pillow and ImageMagick are asked
 *   what one such raster is in both files. Until 2026-11-30 each writer took
 *   it to be its own file's convention, and the two wrote opposite pictures.
 *
 * Before this the samples were written as they stood whatever the raster
 * said, and a JPEG's CMYK came out of a TIFF save as a photographic negative.
 */

#include <algorithm>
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
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  report.diagnostics = &d;
  out.result = gimg_doc_save(doc, s, format, opts ? opts : &defaults, &report);
  const void * buf = nullptr;
  size_t size = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(s, &buf, &size));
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

/** A CMYK raster of @p bits stating no polarity, every sample different. */
GIMG_Raster * unstated_cmyk(unsigned bits, uint32_t w = 3, uint32_t h = 2) {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create(w, h,
                bits == 16u ? &GIMG_PIXEL_CMYK16 : &GIMG_PIXEL_CMYK8,
                GIMG_RASTER_OWNED, nullptr, 0, &r),
      GIMG_OK);
  if (!r) {
    return nullptr;
  }
  unsigned char * p = (unsigned char *)gimg_raster_pixels(r);
  for (uint32_t y = 0; y < h; y++) {
    unsigned char * row = p + y * gimg_raster_stride_bytes(r);
    for (uint32_t i = 0; i < w * 4u; i++) {
      const uint32_t v = (y * w * 4u + i) * 37u % 256u;
      if (bits == 16u) {
        const uint16_t s = (uint16_t)(v * 257u + y);
        std::memcpy(row + i * 2u, &s, sizeof s);
      }
      else {
        row[i] = (unsigned char)v;
      }
    }
  }
  return r;
}

/** A copy of @p r stating @p p over the same samples. */
GIMG_Raster * stating(const GIMG_Raster * r, GCOL_CMYK_Polarity p) {
  GIMG_Raster * c = nullptr;
  EXPECT_EQ(gimg_raster_copy(r, &c), GIMG_OK);
  if (c) {
    set_polarity(c, p);
  }
  return c;
}

/** The lossless JPEG process, so that a JPEG's samples compare exactly. */
GIMG_Save_Options lossless_jpeg(uint8_t cmyk_unstated) {
  GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
  o.jpeg_lossless_predictor = 1u;
  o.cmyk_unstated = cmyk_unstated;
  return o;
}

TEST(TiffInkSave, AnUnstatedPolarityIsZeroForNoInkInBothWriters) {
  // One raster, one picture: by default an unstated raster is 0 for no ink,
  // so it writes the same file as the raster stating REFLECTION, in TIFF
  // (as it stands) and in JPEG (complemented, read back as INK). Until
  // 2026-11-30 the JPEG writer took it to be 0 for full ink and wrote the
  // negative of the TIFF's picture.
  for (unsigned bits : {8u, 16u}) {
    SCOPED_TRACE(bits);
    GIMG_Raster * r = unstated_cmyk(bits);
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(polarity(r), GCOL_CMYK_POLARITY_UNKNOWN);
    GIMG_Raster * refl = stating(r, GCOL_CMYK_POLARITY_REFLECTION);
    ASSERT_NE(refl, nullptr);
    GIMG_Doc * doc = doc_of(r);
    GIMG_Doc * doc_refl = doc_of(refl);
    const GIMG_Save_Options jo = lossless_jpeg(GIMG_CMYK_UNSTATED_NO_INK);
    const Saved t = save(doc, "tiff");
    const Saved j = save(doc, "jpeg", &jo);
    ASSERT_EQ(t.result, GIMG_OK);
    ASSERT_EQ(j.result, GIMG_OK);
    EXPECT_TRUE(t.file == save(doc_refl, "tiff").file)
        << "the TIFF is not the one a REFLECTION raster writes";
    EXPECT_TRUE(j.file == save(doc_refl, "jpeg", &jo).file)
        << "the JPEG is not the one a REFLECTION raster writes";

    Loaded tb, jb;
    load(t.file, tb);
    load(j.file, jb);
    ASSERT_EQ(tb.decode, GIMG_OK);
    ASSERT_EQ(jb.decode, GIMG_OK);
    EXPECT_EQ(polarity(tb.raster), GCOL_CMYK_POLARITY_REFLECTION);
    EXPECT_EQ(polarity(jb.raster), GCOL_CMYK_POLARITY_INK);
    EXPECT_EQ(samples_of(tb.raster), samples_of(r)) << "TIFF as it stands";
    const std::vector<uint32_t> src = samples_of(r);
    const std::vector<uint32_t> got = samples_of(jb.raster);
    ASSERT_EQ(src.size(), got.size());
    size_t wrong = 0;
    for (size_t i = 0; i < src.size(); i++) {
      wrong += got[i] != full_scale(r) - src[i];
    }
    EXPECT_EQ(wrong, 0u) << "the JPEG holds the complement, as Adobe's do";
    EXPECT_EQ(as_rgba(tb.raster), as_rgba(jb.raster))
        << "the two reloads are one picture";
    EXPECT_EQ(as_rgba(tb.raster), as_rgba(refl)) << "and the raster's";
    gimg_doc_destroy(doc);
    gimg_doc_destroy(doc_refl);
    gimg_raster_destroy(refl);
    gimg_raster_destroy(r);
  }
}

TEST(TiffInkSave, CmykUnstatedFullInkReadsZeroAsFullInkInBothWriters) {
  // The other reading, chosen by the option: an unstated raster is then the
  // raster stating INK, in both files.
  for (unsigned bits : {8u, 16u}) {
    SCOPED_TRACE(bits);
    GIMG_Raster * r = unstated_cmyk(bits);
    ASSERT_NE(r, nullptr);
    GIMG_Raster * ink = stating(r, GCOL_CMYK_POLARITY_INK);
    ASSERT_NE(ink, nullptr);
    GIMG_Doc * doc = doc_of(r);
    GIMG_Doc * doc_ink = doc_of(ink);
    GIMG_Save_Options to = GIMG_SAVE_OPTIONS_INIT;
    to.cmyk_unstated = GIMG_CMYK_UNSTATED_FULL_INK;
    const GIMG_Save_Options jo = lossless_jpeg(GIMG_CMYK_UNSTATED_FULL_INK);
    const Saved t = save(doc, "tiff", &to);
    const Saved j = save(doc, "jpeg", &jo);
    ASSERT_EQ(t.result, GIMG_OK);
    ASSERT_EQ(j.result, GIMG_OK);
    EXPECT_TRUE(t.file == save(doc_ink, "tiff").file);
    EXPECT_TRUE(j.file == save(doc_ink, "jpeg", &jo).file);
    Loaded tb, jb;
    load(t.file, tb);
    load(j.file, jb);
    ASSERT_EQ(tb.decode, GIMG_OK);
    ASSERT_EQ(jb.decode, GIMG_OK);
    EXPECT_EQ(samples_of(jb.raster), samples_of(r)) << "JPEG as it stands";
    EXPECT_EQ(as_rgba(tb.raster), as_rgba(jb.raster));
    EXPECT_EQ(as_rgba(tb.raster), as_rgba(ink));
    // The option reads only an unstated polarity: a stated one is the same
    // file under either setting.
    GIMG_Raster * refl = stating(r, GCOL_CMYK_POLARITY_REFLECTION);
    ASSERT_NE(refl, nullptr);
    GIMG_Doc * doc_refl = doc_of(refl);
    const GIMG_Save_Options jd = lossless_jpeg(GIMG_CMYK_UNSTATED_NO_INK);
    EXPECT_TRUE(save(doc_refl, "tiff", &to).file == save(doc_refl, "tiff").file);
    EXPECT_TRUE(save(doc_refl, "jpeg", &jo).file ==
        save(doc_refl, "jpeg", &jd).file);
    gimg_doc_destroy(doc_refl);
    gimg_raster_destroy(refl);
    gimg_doc_destroy(doc);
    gimg_doc_destroy(doc_ink);
    gimg_raster_destroy(ink);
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
ORACLE_SENTINEL(TiffInkSave, pillow)
ORACLE_SENTINEL(TiffInkSave, imagemagick)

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

/** What @p reference holds @p file's CMYK as, 0 for no ink, written by
 * @p argv (which names the file) to stdout: the bytes, or empty when it did
 * not run or did not read the file. */
Bytes ask_cmyk(const char * reference, const std::string & file,
    const std::vector<std::string> & argv) {
  const std::string answer = file + "." + reference + ".out";
  oracle_gate::Call call;
  call.reference = reference;
  call.scratch = {out_dir()};
  call.argv = argv;
  call.inputs = {file};
  call.stdout_path = answer;
  if (oracle_gate::run(call) != 0) {
    return {};
  }
  return read_file(answer);
}

/** Pillow's samples of @p file, from tests/data/tiff/read_cmyk_samples.py. */
Bytes pillow_cmyk(const std::string & file, uint32_t w, uint32_t h) {
  const Bytes out = ask_cmyk("pillow", file,
      {"python3",
          std::string(GIMG_TEST_DATA_ROOT) + "/tiff/read_cmyk_samples.py", file});
  const std::string line(out.begin(), out.end());
  const std::string head =
      "CMYK " + std::to_string(w) + " " + std::to_string(h) + " ";
  if (line.compare(0, head.size(), head) != 0) {
    ADD_FAILURE() << "Pillow read " << file << " as: " << line.substr(0, 40);
    return {};
  }
  Bytes v;
  for (size_t i = head.size(); i + 1u < line.size() && line[i] != '\n';
       i += 2u) {
    v.push_back((uint8_t)std::stoul(line.substr(i, 2), nullptr, 16));
  }
  return v;
}

/** The largest difference between two sample lists of one length, or 256
 * when the lengths differ. */
unsigned largest_difference(const Bytes & a, const std::vector<uint32_t> & b) {
  if (a.size() != b.size()) {
    return 256u;
  }
  unsigned worst = 0;
  for (size_t i = 0; i < a.size(); i++) {
    const unsigned d = a[i] > b[i] ? a[i] - b[i] : b[i] - a[i];
    worst = d > worst ? d : worst;
  }
  return worst;
}

// Two outside readers of both formats, asked what one CMYK raster that
// states no polarity is once written as a JPEG and as a TIFF. Pillow and
// ImageMagick hold CMYK as 0 for no ink, and read an Adobe JPEG's stored
// samples as their complement (measured on tests/data/jpeg/cmyk_ljt_sub.jpg
// against libjpeg's stored samples, 2026-11-30), so the raster - 0 for no
// ink by default - must come back as its own samples from both files: the
// TIFF exactly, the JPEG (baseline, quality 100) within the DCT's rounding.
// Until 2026-11-30 the JPEG came back as the complement, the negative.
TEST(TiffInkSave, PillowAndImageMagickReadOneUnstatedRasterAsOnePicture) {
  if (!oracle_gate::reachable("pillow") ||
      !oracle_gate::reachable("imagemagick")) {
    GTEST_SKIP() << "the sentinels above have already failed the run";
  }
  {
    std::error_code ec;
    std::filesystem::remove_all(out_dir(), ec);
    ASSERT_TRUE(std::filesystem::create_directories(out_dir(), ec))
        << out_dir();
  }
  // Sixteen by sixteen, flat over each 8x8 block so that quality 100 keeps
  // the samples nearly exactly; every value 20 to 80 or 175 to 235, so the
  // complement is never within 90 of the sample.
  const uint32_t w = 16, h = 16;
  GIMG_Raster * r = nullptr;
  ASSERT_EQ(gimg_raster_create(w, h, &GIMG_PIXEL_CMYK8, GIMG_RASTER_OWNED,
                nullptr, 0, &r),
      GIMG_OK);
  {
    unsigned char * p = (unsigned char *)gimg_raster_pixels(r);
    const uint8_t blocks[4][4] = {{20, 40, 60, 80}, {200, 30, 175, 50},
        {60, 235, 20, 190}, {80, 80, 210, 30}};
    for (uint32_t y = 0; y < h; y++) {
      for (uint32_t x = 0; x < w; x++) {
        const uint8_t * b = blocks[(y / 8u) * 2u + x / 8u];
        std::memcpy(p + y * gimg_raster_stride_bytes(r) + x * 4u, b, 4u);
      }
    }
  }
  ASSERT_EQ(polarity(r), GCOL_CMYK_POLARITY_UNKNOWN);
  const std::vector<uint32_t> want = samples_of(r);
  GIMG_Doc * doc = doc_of(r);
  GIMG_Save_Options jo = GIMG_SAVE_OPTIONS_INIT;
  jo.jpeg_quality = 100u;
  const Saved j = save(doc, "jpeg", &jo);
  const Saved t = save(doc, "tiff");
  gimg_doc_destroy(doc);
  // The control: the same samples stated INK, which the JPEG writer writes
  // as they stand, must read as their complement - or the question cannot
  // tell the two pictures apart.
  GIMG_Raster * ink = stating(r, GCOL_CMYK_POLARITY_INK);
  ASSERT_NE(ink, nullptr);
  GIMG_Doc * doc_ink = doc_of(ink);
  const Saved jc = save(doc_ink, "jpeg", &jo);
  gimg_doc_destroy(doc_ink);
  gimg_raster_destroy(ink);
  gimg_raster_destroy(r);
  ASSERT_EQ(jc.result, GIMG_OK);
  ASSERT_EQ(j.result, GIMG_OK);
  ASSERT_EQ(t.result, GIMG_OK);
  const std::string jpath = out_dir() + "/unstated_cmyk.jpg";
  const std::string tpath = out_dir() + "/unstated_cmyk.tif";
  std::ofstream(jpath, std::ios::binary)
      .write((const char *)j.file.data(), (std::streamsize)j.file.size());
  std::ofstream(tpath, std::ios::binary)
      .write((const char *)t.file.data(), (std::streamsize)t.file.size());
  const std::string cpath = out_dir() + "/stated_ink_cmyk.jpg";
  std::ofstream(cpath, std::ios::binary)
      .write((const char *)jc.file.data(), (std::streamsize)jc.file.size());

  const Bytes pil_j = pillow_cmyk(jpath, w, h);
  const Bytes pil_t = pillow_cmyk(tpath, w, h);
  const Bytes im_j = ask_cmyk("imagemagick", jpath,
      {"magick", jpath, "-depth", "8", "cmyk:-"});
  const Bytes im_t = ask_cmyk("imagemagick", tpath,
      {"magick", tpath, "-depth", "8", "cmyk:-"});
  EXPECT_EQ(largest_difference(pil_t, want), 0u) << "Pillow, the TIFF";
  EXPECT_EQ(largest_difference(im_t, want), 0u) << "ImageMagick, the TIFF";
  EXPECT_LE(largest_difference(pil_j, want), 2u)
      << "Pillow, the JPEG: 255 minus each sample is the negative";
  EXPECT_LE(largest_difference(im_j, want), 2u) << "ImageMagick, the JPEG";
  std::vector<uint32_t> complement = want;
  for (uint32_t & v : complement) {
    v = 255u - v;
  }
  EXPECT_LE(largest_difference(pillow_cmyk(cpath, w, h), complement), 2u)
      << "control: Pillow reads the INK raster's JPEG as the complement";
  EXPECT_LE(largest_difference(ask_cmyk("imagemagick", cpath,
                                   {"magick", cpath, "-depth", "8", "cmyk:-"}),
                complement),
      2u)
      << "control: ImageMagick reads it as the complement";
}

// ---------------------------------------------------------------------------
// Pages of inks that are not CMYK (InkSet 2), and what is not written
// ---------------------------------------------------------------------------

void put16(Bytes & b, uint32_t v) {
  b.push_back((uint8_t)v);
  b.push_back((uint8_t)(v >> 8));
}

void put32(Bytes & b, uint32_t v) {
  put16(b, v & 0xFFFFu);
  put16(b, v >> 16);
}

/** One directory entry of a source file: little-endian values. */
struct Ent {
  uint16_t tag;
  uint16_t type;
  uint32_t count;
  Bytes raw;
};

Ent shorts(uint16_t tag, const std::vector<uint32_t> & v) {
  Ent e{tag, 3u, (uint32_t)v.size(), {}};
  for (uint32_t x : v) {
    put16(e.raw, x);
  }
  return e;
}

Ent longs(uint16_t tag, const std::vector<uint32_t> & v) {
  Ent e{tag, 4u, (uint32_t)v.size(), {}};
  for (uint32_t x : v) {
    put32(e.raw, x);
  }
  return e;
}

Ent ascii(uint16_t tag, const std::string & s) {
  return Ent{tag, 2u, (uint32_t)s.size(), Bytes(s.begin(), s.end())};
}

/**
 * A classic little-endian TIFF of one separated page of @p inks samples at
 * @p bits, W x H, one strip: the source files here are built byte by byte,
 * so that what the writer is checked against is not the writer's own output.
 */
Bytes separated_file(uint32_t w, uint32_t h, uint32_t inks, uint32_t bits,
    const std::vector<uint32_t> & samples, std::vector<Ent> extra) {
  Bytes strip;
  for (uint32_t v : samples) {
    if (bits == 16u) {
      put16(strip, v);
    }
    else {
      strip.push_back((uint8_t)v);
    }
  }
  std::vector<Ent> ents = {longs(256, {w}), longs(257, {h}),
      shorts(258, std::vector<uint32_t>(inks, bits)), shorts(259, {1}),
      shorts(262, {5}), longs(273, {8}), shorts(277, {inks}), longs(278, {h}),
      longs(279, {(uint32_t)strip.size()}), shorts(284, {1})};
  for (const Ent & x : extra) {
    ents.push_back(x);
  }
  std::sort(ents.begin(), ents.end(),
      [](const Ent & a, const Ent & b) { return a.tag < b.tag; });
  Bytes pool;
  std::vector<uint32_t> where(ents.size(), 0u);
  const size_t pool_at = 8u + strip.size() + (strip.size() & 1u);
  for (size_t i = 0; i < ents.size(); i++) {
    if (ents[i].raw.size() > 4u) {
      where[i] = (uint32_t)(pool_at + pool.size());
      pool.insert(pool.end(), ents[i].raw.begin(), ents[i].raw.end());
      if (pool.size() & 1u) {
        pool.push_back(0u);
      }
    }
  }
  Bytes f = {'I', 'I', 42, 0};
  put32(f, (uint32_t)(pool_at + pool.size()));
  f.insert(f.end(), strip.begin(), strip.end());
  if (strip.size() & 1u) {
    f.push_back(0u);
  }
  f.insert(f.end(), pool.begin(), pool.end());
  put16(f, (uint32_t)ents.size());
  for (size_t i = 0; i < ents.size(); i++) {
    put16(f, ents[i].tag);
    put16(f, ents[i].type);
    put32(f, ents[i].count);
    if (ents[i].raw.size() <= 4u) {
      Bytes v = ents[i].raw;
      v.resize(4u, 0u);
      f.insert(f.end(), v.begin(), v.end());
    }
    else {
      put32(f, where[i]);
    }
  }
  put32(f, 0u);
  return f;
}

/** Samples no two of which are alike in a small picture: v(i) over @p n. */
std::vector<uint32_t> pattern(size_t n, uint32_t bits) {
  std::vector<uint32_t> v;
  const uint32_t max = bits == 16u ? 0xFFFFu : 0xFFu;
  for (size_t i = 0; i < n; i++) {
    v.push_back((uint32_t)((i * 2654435761u + 17u) % (max + 1u)));
  }
  return v;
}

/** Names of @p n inks, each NUL-terminated. */
std::string names_of(uint32_t n) {
  std::string s;
  for (uint32_t i = 0; i < n; i++) {
    s += "Ink " + std::to_string(i);
    s.push_back('\0');
  }
  return s;
}

std::string ink_names_raw(const GIMG_Doc * doc) {
  const GIMG_Meta_Raw * raw = gimg_doc_meta_raw(doc);
  size_t n = 0;
  if (!raw || gimg_meta_raw_get(raw, "tiff", 333u, nullptr, &n) != GIMG_OK) {
    return "(absent)";
  }
  std::string s(n, '\0');
  EXPECT_EQ(gimg_meta_raw_get(raw, "tiff", 333u, s.data(), &n), GIMG_OK);
  return s;
}

/** One written directory entry, read back: its type, count and values. */
struct Field {
  uint16_t type = 0;
  uint64_t count = 0;
  std::vector<uint64_t> values; ///< Integers; for ASCII, the bytes.
};
using Directory = std::map<uint16_t, Field>;

/** Every directory in a written file's main chain, in either byte order and
 * either container: what the writer said, read without the library. */
std::vector<Directory> directories(const Bytes & f) {
  std::vector<Directory> out;
  if (f.size() < 8u) {
    return out;
  }
  const bool be = f[0] == 'M';
  auto u = [&](uint64_t at, unsigned n) -> uint64_t {
    uint64_t v = 0;
    for (unsigned k = 0; k < n; k++) {
      const uint8_t b = at + k < f.size() ? f[(size_t)(at + k)] : 0u;
      v = be ? (v << 8) | b : v | ((uint64_t)b << (8u * k));
    }
    return v;
  };
  const bool big = u(2, 2) == 43u;
  uint64_t at = big ? u(8, 8) : u(4, 4);
  for (int guard = 0; at != 0u && at < f.size() && guard < 64; guard++) {
    Directory d;
    const uint64_t n = big ? u(at, 8) : u(at, 2);
    const uint64_t first = at + (big ? 8u : 2u);
    const unsigned entry = big ? 20u : 12u;
    for (uint64_t e = 0; e < n; e++) {
      const uint64_t p = first + e * entry;
      Field fl;
      const uint16_t tag = (uint16_t)u(p, 2);
      fl.type = (uint16_t)u(p + 2, 2);
      fl.count = big ? u(p + 4, 8) : u(p + 4, 4);
      const unsigned size = fl.type == 3u ? 2u
          : fl.type == 4u || fl.type == 13u ? 4u
          : fl.type == 16u || fl.type == 18u ? 8u
          : fl.type == 5u ? 8u
          : 1u;
      const uint64_t bytes = size * fl.count;
      const uint64_t inline_max = big ? 8u : 4u;
      const uint64_t vat = bytes <= inline_max
          ? p + (big ? 12u : 8u)
          : (big ? u(p + 12, 8) : u(p + 8, 4));
      for (uint64_t k = 0; k < fl.count && k < 4096u; k++) {
        fl.values.push_back(size == 8u && fl.type == 5u
                ? u(vat + k * 8u, 4)
                : u(vat + k * size, size));
      }
      d[tag] = fl;
    }
    out.push_back(d);
    at = big ? u(first + n * entry, 8) : u(first + n * entry, 4);
  }
  return out;
}

std::string ascii_of(const Field & f) {
  std::string s;
  for (uint64_t v : f.values) {
    s.push_back((char)v);
  }
  return s;
}

/** The modes every written page is checked in. */
struct Mode {
  const char * name;
  uint8_t compression, predictor, big_endian, bigtiff;
};
const Mode kModes[] = {
    {"stored", 0u, 0u, 0u, 0u},
    {"packbits", 1u, 0u, 0u, 0u},
    {"lzw", 2u, 0u, 0u, 0u},
    {"deflate-predictor", 3u, 2u, 0u, 0u},
    {"big-endian", 0u, 0u, 1u, 0u},
    {"bigtiff", 0u, 0u, 0u, GIMG_TIFF_BIG_FORCE},
};

GIMG_Save_Options options_for(const Mode & m) {
  GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
  o.tiff_compression = m.compression;
  o.tiff_predictor = m.predictor;
  o.tiff_big_endian = m.big_endian;
  o.tiff_bigtiff = m.bigtiff;
  return o;
}

/** The error a refused save reported, or nullptr when it reported none or
 * more than one entry. */
const GIMG_Diagnostic * the_refusal(const Saved & s) {
  if (s.diags.size() != 1u || s.diags[0].severity != GIMG_DIAG_ERROR) {
    return nullptr;
  }
  return &s.diags[0];
}

std::string listed(const Saved & s) {
  std::string out;
  for (const GIMG_Diagnostic & d : s.diags) {
    out += std::string(out.empty() ? "" : " | ") +
        (d.codec_name ? d.codec_name : "?") + ": " +
        (d.recommended_action ? d.recommended_action : "(null)");
  }
  return out.empty() ? "(none)" : out;
}

TEST(TiffInkSave, AnInkSet2PageRoundTripsWithItsNames) {
  const uint32_t w = 3, h = 2;
  for (uint32_t inks : {1u, 2u, 3u, 4u, 5u, 7u, 255u}) {
    for (uint32_t bits : {8u, 16u}) {
      SCOPED_TRACE(std::to_string(inks) + " inks at " + std::to_string(bits));
      const std::string names = names_of(inks);
      const std::vector<uint32_t> in = pattern((size_t)w * h * inks, bits);
      Loaded src;
      load(separated_file(w, h, inks, bits, in,
               {shorts(332, {2}), ascii(333, names), shorts(334, {inks})}),
          src);
      ASSERT_EQ(src.load, GIMG_OK);
      ASSERT_EQ(src.decode, GIMG_OK);
      ASSERT_EQ(gimg_raster_format(src.raster)->channel_model,
          GIMG_CHANNEL_UNKNOWN);
      ASSERT_EQ(polarity(src.raster), GCOL_CMYK_POLARITY_REFLECTION);
      ASSERT_EQ(samples_of(src.raster), in);
      ASSERT_EQ(ink_names_raw(src.doc), names);
      for (const Mode & m : kModes) {
        SCOPED_TRACE(m.name);
        const GIMG_Save_Options o = options_for(m);
        const Saved t = save(src.doc, "tiff", &o);
        ASSERT_EQ(t.result, GIMG_OK) << listed(t);
        for (const GIMG_Diagnostic & d : t.diags) {
          ADD_FAILURE() << "the save reported "
                        << (d.recommended_action ? d.recommended_action : "?");
        }
        // What the file says, read without the library.
        const std::vector<Directory> dirs = directories(t.file);
        ASSERT_EQ(dirs.size(), 1u);
        const Directory & d = dirs[0];
        ASSERT_TRUE(d.count(262) && d.count(332) && d.count(333) &&
            d.count(334) && d.count(277) && d.count(258));
        EXPECT_EQ(d.at(262).values, std::vector<uint64_t>{5u});
        EXPECT_EQ(d.at(332).values, std::vector<uint64_t>{2u});
        EXPECT_EQ(d.at(334).values, std::vector<uint64_t>{inks});
        EXPECT_EQ(d.at(277).values, std::vector<uint64_t>{inks});
        EXPECT_EQ(d.at(258).values, std::vector<uint64_t>(inks, bits));
        EXPECT_EQ(d.at(333).type, 2u);
        EXPECT_EQ(ascii_of(d.at(333)), names);
        EXPECT_EQ(d.count(336), 0u) << "DotRange is never written";
        EXPECT_EQ(d.count(338), 0u) << "an ink is not an extra sample";
        // And what the library reads back.
        Loaded back;
        load(t.file, back);
        ASSERT_EQ(back.load, GIMG_OK);
        ASSERT_EQ(back.decode, GIMG_OK);
        const GIMG_Pixel_Format * f = gimg_raster_format(back.raster);
        EXPECT_EQ(f->channel_model, GIMG_CHANNEL_UNKNOWN);
        EXPECT_EQ(f->channel_count, inks);
        EXPECT_EQ(depth(back.raster), bits);
        EXPECT_EQ(polarity(back.raster), GCOL_CMYK_POLARITY_REFLECTION);
        EXPECT_EQ(samples_of(back.raster), in);
        EXPECT_EQ(ink_names_raw(back.doc), names);
      }
    }
  }
}

TEST(TiffInkSave, AnInkSet1PageRoundTripsAsCmykWithNoInkTags) {
  // The control beside the InkSet 2 case: CMYK, said or implied, comes back
  // as CMYK and is written with the defaults left to speak for it.
  for (bool said : {false, true}) {
    for (uint32_t bits : {8u, 16u}) {
      SCOPED_TRACE(std::string(said ? "InkSet 1" : "no InkSet") + ", " +
          std::to_string(bits));
      const std::vector<uint32_t> in = pattern(4u * 3u * 4u, bits);
      std::vector<Ent> extra;
      if (said) {
        extra.push_back(shorts(332, {1}));
      }
      Loaded src;
      load(separated_file(4, 3, 4, bits, in, extra), src);
      ASSERT_EQ(src.decode, GIMG_OK);
      ASSERT_EQ(gimg_raster_format(src.raster)->channel_model,
          GIMG_CHANNEL_CMYK);
      for (const Mode & m : kModes) {
        SCOPED_TRACE(m.name);
        const GIMG_Save_Options o = options_for(m);
        const Saved t = save(src.doc, "tiff", &o);
        ASSERT_EQ(t.result, GIMG_OK) << listed(t);
        const std::vector<Directory> dirs = directories(t.file);
        ASSERT_EQ(dirs.size(), 1u);
        EXPECT_EQ(dirs[0].at(262).values, std::vector<uint64_t>{5u});
        EXPECT_EQ(dirs[0].count(332) + dirs[0].count(333) +
                dirs[0].count(334) + dirs[0].count(336),
            0u);
        Loaded back;
        load(t.file, back);
        ASSERT_EQ(back.decode, GIMG_OK);
        EXPECT_EQ(gimg_raster_format(back.raster)->channel_model,
            GIMG_CHANNEL_CMYK);
        EXPECT_EQ(polarity(back.raster), GCOL_CMYK_POLARITY_REFLECTION);
        EXPECT_EQ(samples_of(back.raster), in);
      }
    }
  }
}

TEST(TiffInkSave, ADotRangeIsReadIntoTheSamplesAndNotWrittenBack) {
  // The reader maps DotRange into coverage on the default range, so a page
  // written back states the default (by saying nothing) over that coverage,
  // and reloads to the raster the first read gave.
  struct Case {
    const char * name;
    uint32_t inks;
    std::vector<uint32_t> range;
  };
  const Case cases[] = {
      {"reversed, one pair, InkSet 2", 3u, {255u, 0u}},
      {"narrow, one pair per ink, InkSet 2", 2u, {16u, 240u, 240u, 16u}},
      {"reversed, CMYK", 4u, {255u, 0u}},
  };
  for (const Case & c : cases) {
    SCOPED_TRACE(c.name);
    std::vector<uint32_t> in = pattern(5u * 2u * c.inks, 8u);
    std::vector<Ent> extra = {shorts(336, c.range)};
    if (c.inks != 4u) {
      extra.push_back(shorts(332, {2}));
    }
    Loaded src;
    load(separated_file(5, 2, c.inks, 8, in, extra), src);
    ASSERT_EQ(src.load, GIMG_OK);
    ASSERT_EQ(src.decode, GIMG_OK);
    ASSERT_NE(samples_of(src.raster), in) << "the range was not applied";
    const Saved t = save(src.doc, "tiff");
    ASSERT_EQ(t.result, GIMG_OK) << listed(t);
    const std::vector<Directory> dirs = directories(t.file);
    ASSERT_EQ(dirs.size(), 1u);
    EXPECT_EQ(dirs[0].count(336), 0u);
    Loaded back;
    load(t.file, back);
    ASSERT_EQ(back.decode, GIMG_OK);
    EXPECT_EQ(samples_of(back.raster), samples_of(src.raster));
    EXPECT_EQ(polarity(back.raster), GCOL_CMYK_POLARITY_REFLECTION);
  }
}

/** A W x H raster of @p model with @p channels at @p bits, filled from
 * pattern(), stating @p p (UNKNOWN: no colour info at all). */
GIMG_Raster * ink_raster(uint32_t w, uint32_t h, uint8_t channels,
    uint8_t bits, GCOL_CMYK_Polarity p) {
  GIMG_Pixel_Format f;
  EXPECT_EQ(gimg_pixel_format_multichannel(channels, bits, &f), GIMG_OK);
  f.channel_model = GIMG_CHANNEL_UNKNOWN;
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(
      gimg_raster_create(w, h, &f, GIMG_RASTER_OWNED, nullptr, 0, &r), GIMG_OK);
  if (!r) {
    return nullptr;
  }
  const std::vector<uint32_t> v = pattern((size_t)w * h * channels, bits);
  unsigned char * base = (unsigned char *)gimg_raster_pixels(r);
  size_t k = 0;
  for (uint32_t y = 0; y < h; y++) {
    unsigned char * row = base + (size_t)y * gimg_raster_stride_bytes(r);
    for (size_t i = 0; i < (size_t)w * channels; i++, k++) {
      if (bits == 16u) {
        const uint16_t s = (uint16_t)v[k];
        std::memcpy(row + i * 2u, &s, sizeof s);
      }
      else {
        row[i] = (unsigned char)v[k];
      }
    }
  }
  if (p != GCOL_CMYK_POLARITY_UNKNOWN) {
    set_polarity(r, p);
  }
  return r;
}

TEST(TiffInkSave, AnInkRasterThatSaysZeroIsFullInkIsComplemented) {
  for (uint8_t bits : {8u, 16u}) {
    SCOPED_TRACE(bits);
    GIMG_Raster * r = ink_raster(4, 3, 3, bits, GCOL_CMYK_POLARITY_INK);
    ASSERT_NE(r, nullptr);
    GIMG_Doc * doc = doc_of(r);
    const Saved t = save(doc, "tiff");
    ASSERT_EQ(t.result, GIMG_OK) << listed(t);
    Loaded back;
    load(t.file, back);
    ASSERT_EQ(back.decode, GIMG_OK);
    EXPECT_EQ(gimg_raster_format(back.raster)->channel_model,
        GIMG_CHANNEL_UNKNOWN);
    EXPECT_EQ(polarity(back.raster), GCOL_CMYK_POLARITY_REFLECTION);
    const std::vector<uint32_t> src = samples_of(r);
    std::vector<uint32_t> want;
    for (uint32_t v : src) {
      want.push_back(full_scale(r) - v);
    }
    EXPECT_EQ(samples_of(back.raster), want);
    // The same picture stated the other way round writes the same file.
    GIMG_Raster * other = complemented(r);
    GIMG_Doc * doc2 = doc_of(other);
    EXPECT_TRUE(save(doc2, "tiff").file == t.file);
    gimg_doc_destroy(doc2);
    gimg_raster_destroy(other);
    gimg_doc_destroy(doc);
    gimg_raster_destroy(r);
  }
}

TEST(TiffInkSave, ChannelsWithNoStatedMeaningAreRefusedSayingWhy) {
  for (uint8_t channels : {1u, 2u, 3u, 4u, 5u}) {
    SCOPED_TRACE(channels);
    GIMG_Raster * r =
        ink_raster(2, 2, channels, 8, GCOL_CMYK_POLARITY_UNKNOWN);
    ASSERT_NE(r, nullptr);
    GIMG_Doc * doc = doc_of(r);
    const Saved t = save(doc, "tiff");
    EXPECT_EQ(t.result, GIMG_ERR_UNSUPPORTED);
    EXPECT_TRUE(t.file.empty()) << t.file.size() << " bytes written";
    const GIMG_Diagnostic * d = the_refusal(t);
    EXPECT_NE(d, nullptr) << listed(t);
    if (d) {
      EXPECT_STREQ(d->codec_name, "tiff");
      const std::string why = d->recommended_action ? d->recommended_action : "";
      EXPECT_NE(why.find("no stated meaning"), std::string::npos) << why;
    }
    // Without a report the result is the same.
    GIMG_Stream * s = nullptr;
    ASSERT_EQ(gimg_stream_create_memory_output(&s), GIMG_OK);
    EXPECT_EQ(gimg_doc_save(doc, s, "tiff", nullptr, nullptr),
        GIMG_ERR_UNSUPPORTED);
    gimg_stream_destroy(s);
    gimg_doc_destroy(doc);
    gimg_raster_destroy(r);
  }
}

TEST(TiffInkSave, AMeaninglessSecondPageRefusesTheWholeFile) {
  Loaded src;
  load(separated_file(2, 2, 3, 8, pattern(12, 8),
           {shorts(332, {2}), ascii(333, names_of(3))}),
      src);
  ASSERT_EQ(src.decode, GIMG_OK);
  ASSERT_EQ(gimg_doc_set_item_count(src.doc, 2), GIMG_OK);
  ASSERT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(src.doc, 1),
      ink_raster(2, 2, 2, 8, GCOL_CMYK_POLARITY_UNKNOWN)));
  const Saved t = save(src.doc, "tiff");
  EXPECT_EQ(t.result, GIMG_ERR_UNSUPPORTED);
  EXPECT_TRUE(t.file.empty());
  EXPECT_NE(the_refusal(t), nullptr) << listed(t);
}

TEST(TiffInkSave, InkNamesGoOnEveryPageTheyDescribe) {
  // The document's names are its first page's, and a later page that shares
  // the document's metadata shares them: a page of the same inks is written
  // with them. A later page with metadata of its own and no names is written
  // without. (Until per-item metadata, names were written on the first page
  // only, whatever the later pages were.)
  Loaded src;
  const std::string names = names_of(3);
  load(separated_file(2, 2, 3, 8, pattern(12, 8),
           {shorts(332, {2}), ascii(333, names)}),
      src);
  ASSERT_EQ(src.decode, GIMG_OK);
  ASSERT_EQ(gimg_doc_set_item_count(src.doc, 3), GIMG_OK);
  ASSERT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(src.doc, 1),
      ink_raster(2, 2, 3, 8, GCOL_CMYK_POLARITY_REFLECTION)));
  ASSERT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(src.doc, 2),
      ink_raster(2, 2, 3, 8, GCOL_CMYK_POLARITY_REFLECTION)));
  GIMG_Meta_Raw * own = nullptr;
  ASSERT_EQ(gimg_item_ensure_own_meta(gimg_doc_item(src.doc, 2), &own, nullptr),
      GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_remove(own, "tiff", 333u), GIMG_OK);
  const Saved t = save(src.doc, "tiff");
  ASSERT_EQ(t.result, GIMG_OK) << listed(t);
  EXPECT_TRUE(t.diags.empty()) << listed(t);
  const std::vector<Directory> dirs = directories(t.file);
  ASSERT_EQ(dirs.size(), 3u);
  for (size_t p : {0u, 1u}) {
    ASSERT_TRUE(dirs[p].count(333)) << p;
    EXPECT_EQ(ascii_of(dirs[p].at(333)), names) << p;
  }
  EXPECT_EQ(dirs[2].count(333), 0u);
  ASSERT_TRUE(dirs[2].count(332));
  EXPECT_EQ(dirs[2].at(332).values, std::vector<uint64_t>{2u});
  EXPECT_EQ(dirs[2].at(334).values, std::vector<uint64_t>{3u});
}

/** Whether a save reported format-specific metadata it did not carry, and
 * the sentence. */
std::string native_loss(const Saved & s) {
  for (const GIMG_Diagnostic & d : s.diags) {
    const std::string a = d.recommended_action ? d.recommended_action : "";
    if (a.rfind("Format-specific metadata", 0) == 0) {
      return a;
    }
  }
  return "";
}

TEST(TiffInkSave, InkNamesThatDoNotNameThePageAreReportedNotWritten) {
  Loaded src;
  load(separated_file(2, 2, 3, 8, pattern(12, 8),
           {shorts(332, {2}), ascii(333, names_of(3))}),
      src);
  ASSERT_EQ(src.decode, GIMG_OK);
  // The caller put a page of two inks where the named three were.
  ASSERT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(src.doc, 0),
      ink_raster(2, 2, 2, 8, GCOL_CMYK_POLARITY_REFLECTION)));
  const Saved t = save(src.doc, "tiff");
  ASSERT_EQ(t.result, GIMG_OK) << listed(t);
  const std::vector<Directory> dirs = directories(t.file);
  ASSERT_EQ(dirs.size(), 1u);
  EXPECT_EQ(dirs[0].count(333), 0u);
  EXPECT_NE(native_loss(t).find("do not name each"), std::string::npos)
      << listed(t);
}

TEST(TiffInkSave, InkNamesFollowTheMetadataPolicy) {
  Loaded src;
  const std::string names = names_of(3);
  load(separated_file(2, 2, 3, 8, pattern(12, 8),
           {shorts(332, {2}), ascii(333, names)}),
      src);
  ASSERT_EQ(src.decode, GIMG_OK);
  struct Policy {
    GIMG_Meta_Policy policy;
    bool written;
  };
  const Policy policies[] = {
      {GIMG_META_PRESERVE_ALL, true},
      {GIMG_META_STRIP_GPS, true},
      {GIMG_META_NORMALIZE_EXIF, true},
      {GIMG_META_KEEP_RAW_ONLY, true},
      {GIMG_META_KEEP_COMMON_ONLY, false},
      {GIMG_META_DROP_ALL, false},
  };
  for (const Policy & p : policies) {
    SCOPED_TRACE((int)p.policy);
    GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
    o.metadata_policy = p.policy;
    const Saved t = save(src.doc, "tiff", &o);
    ASSERT_EQ(t.result, GIMG_OK) << listed(t);
    const std::vector<Directory> dirs = directories(t.file);
    ASSERT_EQ(dirs.size(), 1u);
    EXPECT_EQ(dirs[0].count(333), p.written ? 1u : 0u);
    // Kept, or removed as asked: neither is a loss.
    EXPECT_EQ(native_loss(t), "") << listed(t);
    // The page is an ink page under every policy.
    EXPECT_EQ(dirs[0].at(332).values, std::vector<uint64_t>{2u});
  }
}

TEST(TiffInkSave, ASaveAsAnotherFormatStillReportsTheNames) {
  // The names are TIFF's; a PNG has no place for them. The raster has to be
  // something PNG writes, so the page is replaced by an RGBA one.
  Loaded src;
  load(separated_file(2, 2, 3, 8, pattern(12, 8),
           {shorts(332, {2}), ascii(333, names_of(3))}),
      src);
  ASSERT_EQ(src.decode, GIMG_OK);
  GIMG_Raster * rgba = nullptr;
  ASSERT_EQ(gimg_raster_create(2, 2, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED,
                nullptr, 0, &rgba),
      GIMG_OK);
  std::memset(gimg_raster_pixels(rgba), 0x80,
      gimg_raster_stride_bytes(rgba) * 2u);
  ASSERT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(src.doc, 0), rgba));
  const Saved t = save(src.doc, "png");
  ASSERT_EQ(t.result, GIMG_OK) << listed(t);
  EXPECT_NE(native_loss(t), "") << listed(t);
}

} // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
