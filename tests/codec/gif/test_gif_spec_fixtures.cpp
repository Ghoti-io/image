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
 * The GIF fixtures whose expected pixels come from the specification:
 * `tests/data/gif/spec_*.gif`, each with a `spec_*.expect` of every frame's
 * canvas, both written by `tests/data/gif/generate_spec.py` from index arrays
 * it chose, with an LZW encoder and a compositor it writes out from GIF89a
 * itself (sections 15, 18, 20, 22, 23 and Appendices E and F). No decoder
 * produced any expectation here.
 *
 * What they cover: every minimum code size from 2 to 8, a code size larger
 * than its table needs, the code table filling with the Clear sent at once,
 * deferred for good, and deferred and then sent, at code sizes 8 and 2;
 * Clears every code and every 50 codes; the KwKwK case; padding codes after
 * the last pixel and bytes after the end code; codes straddling data
 * sub-blocks of 1, 2, 7 and 254 bytes and of mixed sizes; interlacing at
 * every height from 1 to 9 and at 17, and inside an animation; every
 * disposal method 0 to 3 after a patch with transparent pixels, disposal 3 on
 * the first frame and three in a row, disposal 2 under a transparent frame,
 * and 24 frames cycling through all four; transparent index 0, 255, one no
 * pixel uses, transparency over the empty screen, and an index named with
 * the flag clear; Local Color Tables of 2, 4 and 256 entries beside a Global
 * one and with none; the background restored by disposal 2; an 87a file;
 * and patches flush with every edge.
 *
 * Every fixture is decoded frame by frame forward, under both settings of
 * gif_background, and backward through a document of its own (which walks
 * the canvas cache the other way), and every pixel of every canvas must be
 * the expected one. A valid file is also required to load and decode with
 * no diagnostic at all.
 */

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <iterator>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

std::string dir() { return std::string(GIMG_TEST_DATA_GIF); }

std::vector<uint8_t> slurp(const std::string & path) {
  std::ifstream f(path, std::ios::binary);
  return std::vector<uint8_t>(
      (std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

uint32_t le32(const uint8_t * p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
      ((uint32_t)p[3] << 24);
}

struct Entry {
  std::string name;
  uint32_t frames = 0, width = 0, height = 0;
  std::string clause, what;
};

std::vector<Entry> manifest() {
  std::vector<Entry> out;
  std::ifstream f(dir() + "/spec_manifest.tsv");
  std::string line;
  while (std::getline(f, line)) {
    if (line.empty() || line[0] == '#') {
      continue;
    }
    std::vector<std::string> p;
    size_t at = 0;
    for (;;) {
      const size_t tab = line.find('\t', at);
      p.push_back(line.substr(at, tab == std::string::npos ? tab : tab - at));
      if (tab == std::string::npos) {
        break;
      }
      at = tab + 1;
    }
    if (p.size() != 6u) {
      ADD_FAILURE() << "spec_manifest.tsv: not six fields: " << line;
      continue;
    }
    Entry e;
    e.name = p[0];
    e.frames = (uint32_t)std::stoul(p[1]);
    e.width = (uint32_t)std::stoul(p[2]);
    e.height = (uint32_t)std::stoul(p[3]);
    e.clause = p[4];
    e.what = p[5];
    out.push_back(e);
  }
  return out;
}

/** What one fixture must decode to: per setting, per frame, RGBA8. */
struct Expect {
  uint32_t frames = 0, width = 0, height = 0;
  std::vector<std::vector<uint8_t>> canvas[2];  ///< [0] TRANSPARENT, [1] PAINT
};

bool read_expect(const std::string & path, Expect * e, std::string * why) {
  const std::vector<uint8_t> b = slurp(path);
  if (b.size() < 16u || std::memcmp(b.data(), "GSPX", 4) != 0) {
    *why = "not an expectation file";
    return false;
  }
  e->frames = le32(&b[4]);
  e->width = le32(&b[8]);
  e->height = le32(&b[12]);
  const size_t one = (size_t)e->width * e->height * 4u;
  if (b.size() != 16u + 2u * e->frames * one) {
    *why = "its size disagrees with its header";
    return false;
  }
  size_t at = 16;
  for (int mode = 0; mode < 2; mode++) {
    for (uint32_t k = 0; k < e->frames; k++) {
      e->canvas[mode].emplace_back(b.begin() + (ptrdiff_t)at,
          b.begin() + (ptrdiff_t)(at + one));
      at += one;
    }
  }
  return true;
}

GIMG_Decode_Options options(int mode, GIMG_Diagnostics * diag) {
  GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
  o.gif_background = mode == 0 ? GIMG_GIF_BACKGROUND_TRANSPARENT
                               : GIMG_GIF_BACKGROUND_PAINT;
  o.diagnostics = diag;
  return o;
}

/** A loaded fixture. */
struct Doc {
  std::vector<uint8_t> bytes;
  GIMG_Stream * stream = nullptr;
  GIMG_Doc * doc = nullptr;
  Doc() = default;
  Doc(const Doc &) = delete;
  Doc & operator=(const Doc &) = delete;
  ~Doc() {
    if (doc) {
      gimg_doc_destroy(doc);
    }
    if (stream) {
      gimg_stream_destroy(stream);
    }
  }
};

/** Load @p path; true when it loaded with no diagnostic. */
bool load(const std::string & path, Doc * d, std::string * why) {
  d->bytes = slurp(path);
  if (d->bytes.empty() ||
      gimg_stream_create_memory(d->bytes.data(), d->bytes.size(), &d->stream) !=
          GIMG_OK) {
    *why = "could not read it";
    return false;
  }
  GIMG_Diagnostics diag = GIMG_DIAGNOSTICS_INIT;
  const GIMG_Result r = gimg_doc_load(d->stream, nullptr, &diag, &d->doc);
  const size_t n = diag.count;
  std::string first = n ? (diag.items[0].recommended_action
                                  ? diag.items[0].recommended_action
                                  : "(no text)")
                        : "";
  gimg_diagnostics_destroy(&diag);
  if (r != GIMG_OK) {
    *why = std::string("load: ") + gimg_result_string(r);
    return false;
  }
  if (n) {
    *why = "load reported " + std::to_string(n) + " diagnostic(s): " + first;
    return false;
  }
  return true;
}

/** Decode frame @p k of @p d under @p mode and compare it with @p want;
 * returns "" when it is the expected canvas, else what differs. */
std::string check_frame(const Doc & d, uint32_t k, int mode,
    const std::vector<uint8_t> & want, uint32_t w, uint32_t h) {
  GIMG_Diagnostics diag = GIMG_DIAGNOSTICS_INIT;
  const GIMG_Decode_Options o = options(mode, &diag);
  GIMG_Raster * r = nullptr;
  const GIMG_Result res = gimg_item_decode(gimg_doc_item(d.doc, k), &o, &r);
  const size_t ndiag = diag.count;
  std::string first_diag = ndiag && diag.items[0].recommended_action
      ? diag.items[0].recommended_action : "";
  gimg_diagnostics_destroy(&diag);
  std::ostringstream why;
  if (res != GIMG_OK || !r) {
    why << "decode: " << gimg_result_string(res);
    gimg_raster_destroy(r);
    return why.str();
  }
  const GIMG_Pixel_Format * f = gimg_raster_format(r);
  if (gimg_raster_width(r) != w || gimg_raster_height(r) != h ||
      f->channel_count != 4u || f->bits_per_channel[0] != 8u) {
    why << "the raster is " << gimg_raster_width(r) << "x" << gimg_raster_height(r)
        << " with " << f->channel_count << " channels of "
        << (unsigned)f->bits_per_channel[0] << " bits, not " << w << "x" << h
        << " RGBA8";
    gimg_raster_destroy(r);
    return why.str();
  }
  const uint8_t * px = (const uint8_t *)gimg_raster_pixels_const(r);
  const size_t stride = gimg_raster_stride_bytes(r);
  size_t wrong = 0;
  for (uint32_t y = 0; y < h; y++) {
    for (uint32_t x = 0; x < w; x++) {
      const uint8_t * a = px + (size_t)y * stride + (size_t)x * 4u;
      const uint8_t * b = &want[((size_t)y * w + x) * 4u];
      if (std::memcmp(a, b, 4) != 0) {
        if (wrong == 0) {
          why << "pixel " << x << "," << y << " is " << (unsigned)a[0] << " "
              << (unsigned)a[1] << " " << (unsigned)a[2] << " " << (unsigned)a[3]
              << ", the specification gives " << (unsigned)b[0] << " "
              << (unsigned)b[1] << " " << (unsigned)b[2] << " " << (unsigned)b[3];
        }
        wrong++;
      }
    }
  }
  gimg_raster_destroy(r);
  if (wrong) {
    why << " (" << wrong << " of " << (size_t)w * h << " pixels wrong)";
  }
  if (ndiag) {
    why << (wrong ? "; " : "") << "the decode reported " << ndiag
        << " diagnostic(s): " << first_diag;
  }
  return why.str();
}

} // namespace

TEST(GifSpecFixtures, TheManifestNamesEveryFixtureAndNoOther) {
  const std::vector<Entry> m = manifest();
  ASSERT_FALSE(m.empty()) << "tests/data/gif/spec_manifest.tsv is missing or empty";
  std::set<std::string> listed;
  for (const Entry & e : m) {
    EXPECT_TRUE(listed.insert(e.name).second) << e.name << " is listed twice";
  }
  std::set<std::string> present;
  DIR * d = opendir(dir().c_str());
  ASSERT_NE(d, nullptr);
  while (struct dirent * e = readdir(d)) {
    const std::string n = e->d_name;
    if (n.rfind("spec_", 0) == 0 && n.size() > 4u &&
        n.compare(n.size() - 4u, 4u, ".gif") == 0) {
      present.insert(n.substr(0, n.size() - 4u));
    }
  }
  closedir(d);
  EXPECT_EQ(present, listed)
      << "the spec_*.gif files and spec_manifest.tsv disagree; run "
         "tests/data/gif/generate_spec.py";
  // The corpus this file was written with: 52 fixtures. A smaller number
  // would read as a smaller corpus that still passes.
  EXPECT_EQ(m.size(), 52u);
}

TEST(GifSpecFixtures, EveryFrameIsTheCanvasTheSpecificationGives) {
  const std::vector<Entry> m = manifest();
  ASSERT_FALSE(m.empty());
  size_t frames = 0, canvases = 0;
  for (const Entry & e : m) {
    SCOPED_TRACE(e.name + " (" + e.what + "; " + e.clause + ")");
    Expect want;
    std::string why;
    ASSERT_TRUE(read_expect(dir() + "/" + e.name + ".expect", &want, &why)) << why;
    ASSERT_EQ(want.frames, e.frames);
    ASSERT_EQ(want.width, e.width);
    ASSERT_EQ(want.height, e.height);
    for (int mode = 0; mode < 2; mode++) {
      SCOPED_TRACE(mode == 0 ? "gif_background TRANSPARENT" : "gif_background PAINT");
      Doc d;
      ASSERT_TRUE(load(dir() + "/" + e.name + ".gif", &d, &why)) << why;
      ASSERT_EQ(gimg_doc_item_count(d.doc), (size_t)e.frames);
      for (uint32_t k = 0; k < e.frames; k++) {
        const std::string bad = check_frame(d, k, mode, want.canvas[mode][k],
            e.width, e.height);
        EXPECT_TRUE(bad.empty()) << "frame " << k << " forward: " << bad;
        canvases++;
      }
    }
    frames += e.frames;
  }
  std::printf("%zu spec fixtures, %zu frames, %zu canvases compared exactly\n",
      m.size(), frames, canvases);
}

TEST(GifSpecFixtures, FramesDecodedBackwardAreTheSameCanvases) {
  // Each frame asked for in reverse through one document: the head of the
  // canvas cache is always past the frame, so every decode starts from a
  // checkpoint or from the empty screen, the other way through the cache.
  const std::vector<Entry> m = manifest();
  ASSERT_FALSE(m.empty());
  for (const Entry & e : m) {
    if (e.frames < 2u) {
      continue;
    }
    SCOPED_TRACE(e.name);
    Expect want;
    std::string why;
    ASSERT_TRUE(read_expect(dir() + "/" + e.name + ".expect", &want, &why)) << why;
    for (int mode = 0; mode < 2; mode++) {
      Doc d;
      ASSERT_TRUE(load(dir() + "/" + e.name + ".gif", &d, &why)) << why;
      for (uint32_t k = e.frames; k-- > 0;) {
        const std::string bad = check_frame(d, k, mode, want.canvas[mode][k],
            e.width, e.height);
        EXPECT_TRUE(bad.empty()) << "frame " << k << " backward, mode " << mode
                                 << ": " << bad;
      }
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
