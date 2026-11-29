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
 * A refused allocation is reported as GIMG_ERR_OOM, never as damage.
 *
 * The leak sweeps in test_alloc_failure.cpp ask whether a failed load or
 * decode gave every block back, and accept almost any code for the failure:
 * GIMG_ERR_CORRUPT among them.  That is the defect this file is about.  A
 * caller told the file is corrupt drops it; a caller told the memory ran out
 * can retry with more, and the animation cache's own retry
 * (gimg_anim_pass_retry()) only runs for GIMG_ERR_OOM.  A file that loads and
 * decodes cleanly is not damaged, so whatever single allocation is refused,
 * the answer is one of:
 *
 *  - **GIMG_ERR_OOM.**
 *  - **GIMG_OK with the same document**: the same item count and, for each
 *    item decoded, the same pixels in the same format.  A block the library
 *    can do without (an animation checkpoint) costs time, not output.
 *  - **GIMG_OK, leniently, with less**, but only when every diagnostic the
 *    clean run did not make says the memory was refused (gimg_left_out()).
 *    A drop for memory that is reported as a recovery from damage ("could
 *    not be read"), or not at all, fails.
 *
 * Strict is swept separately: a strict load or decode returns everything the
 * file holds or an error, so there it is GIMG_ERR_OOM or the same document.
 *
 * Every codec's allocator is swapped for the failing one, not only the
 * codec that owns the file: a TIFF's JPEG strips are decoded by the JPEG
 * codec, and its LZW, Deflate and PackBits strips by Ghoti.io Compress, which
 * the library hands its own allocator (gimg_gcomp_open()).  Before that, the
 * decompressors' allocations went to the compress library's default
 * allocator, and no sweep could refuse one.
 */

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <dirent.h>
#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include "../failing_allocator.h"
#include "../oracle_gate.h"
#include "../pixel_hash.h"
#include "../../src/codec/codec_internal.h"

namespace {

using gimg_test::Failing;
using gimg_test::init;

bool read_file(const std::string & path, std::vector<uint8_t> & out) {
  FILE * fp = fopen(path.c_str(), "rb");
  if (!fp) { return false; }
  fseek(fp, 0, SEEK_END);
  long n = ftell(fp);
  fseek(fp, 0, SEEK_SET);
  out.resize(n > 0 ? (size_t)n : 0u);
  const bool ok = n >= 0 && fread(out.data(), 1u, (size_t)n, fp) == (size_t)n;
  fclose(fp);
  return ok;
}

/** What one load and decode produced. */
struct Outcome {
  GIMG_Result r = GIMG_OK;
  size_t items = 0;
  std::vector<std::pair<uint64_t, std::string>> pictures; ///< Hash, format.
  std::vector<std::string> said;  ///< Every diagnostic, load and decode.

  bool same_document(const Outcome & o) const {
    return items == o.items && pictures == o.pictures;
  }
};

/** A raster's format by value: the pointer is to the raster's own copy. */
std::string format_of(const GIMG_Pixel_Format * f) {
  std::string s;
  for (unsigned v : {(unsigned)f->channel_model, (unsigned)f->channel_type,
           (unsigned)f->layout, (unsigned)f->channel_count,
           (unsigned)f->alignment, (unsigned)f->alpha_form}) {
    s += std::to_string(v) + ",";
  }
  for (uint8_t b : f->bits_per_channel) { s += std::to_string(b) + ","; }
  return s;
}

/** Every codec's allocator swapped for @p f while it lives. */
class SwapAll {
 public:
  explicit SwapAll(Failing & f) {
    for (size_t i = 0; i < gimg_codec_count(); i++) {
      GIMG_Codec * c = gimg_codec_by_index(i);
      saved_.push_back({c, c->allocator});
      c->allocator = &f.a;
    }
  }
  ~SwapAll() {
    for (auto & s : saved_) { s.first->allocator = s.second; }
  }

 private:
  std::vector<std::pair<GIMG_Codec *, const GIMG_Allocator *>> saved_;
};

/**
 * Load @p bytes and decode items 0, 1 and the last (an animation's last frame
 * is drawn from the canvases the earlier decodes kept), with every codec's
 * allocator swapped for @p f.  The caller's diagnostic lists and the stream
 * keep the default allocator: only what the codecs take is under test.
 */
Outcome run(const std::vector<uint8_t> & bytes, Failing & f, bool strict) {
  Outcome o;
  SwapAll swap(f);
  GIMG_Stream * in = nullptr;
  o.r = gimg_stream_create_memory(bytes.data(), bytes.size(), &in);
  if (o.r != GIMG_OK) { return o; }
  GIMG_Load_Options lopts;
  gimg_load_options_default(&lopts);
  lopts.strict = strict ? 1u : 0u;
  GIMG_Diagnostics d;
  gimg_diagnostics_default(&d);
  GIMG_Doc * doc = nullptr;
  o.r = gimg_doc_load(in, &lopts, &d, &doc);
  if (o.r == GIMG_OK && doc) {
    o.items = gimg_doc_item_count(doc);
    std::vector<size_t> which = {0u};
    if (o.items > 1u) { which.push_back(1u); }
    if (o.items > 2u) { which.push_back(o.items - 1u); }
    for (size_t i : which) {
      GIMG_Decode_Options dopts;
      gimg_decode_options_default(&dopts);
      dopts.strict = strict ? 1u : 0u;
      dopts.diagnostics = &d;
      GIMG_Raster * ras = nullptr;
      o.r = gimg_item_decode(gimg_doc_item(doc, i), &dopts, &ras);
      if (o.r != GIMG_OK) { break; }
      o.pictures.push_back(
          {gimg_test::pixel_hash(ras), format_of(gimg_raster_format(ras))});
      gimg_raster_destroy(ras);
    }
  }
  if (doc) { gimg_doc_destroy(doc); }
  for (size_t i = 0; i < d.count; i++) {
    const char * s = d.items[i].recommended_action;
    o.said.push_back(s ? s : "");
  }
  gimg_diagnostics_destroy(&d);
  gimg_stream_destroy(in);
  return o;
}

/** Whether every diagnostic of @p got that @p clean did not make says the
 * memory was refused. Empty when so; the first other one otherwise. */
std::string unexplained(const Outcome & clean, const Outcome & got) {
  std::vector<std::string> left = clean.said;
  for (const std::string & s : got.said) {
    auto at = std::find(left.begin(), left.end(), s);
    if (at != left.end()) {
      left.erase(at);
      continue;
    }
    if (s.find("memory") == std::string::npos) { return s; }
  }
  return "";
}

struct Dir {
  const char * codec;  ///< The floor below is per codec.
  std::string path;
  const char * ext;
  bool made = false;   ///< Written by `make oracle-tools`, not held by git.
};

/**
 * The fixture tree, and the TIFF files libtiff writes for the oracle sweeps.
 * Those are the only CCITT (tiff-fax) and SGILog (tiff-logluv) pages there
 * are, deliberately (test_tiff_oracle.cpp says why no hand-built CCITT file
 * is kept), and tiff-corpus is libtiff's sample set: Old-style JPEG,
 * ThunderScan, tiles, planes.  Without them the TIFF sweep could not reach
 * the fax decoder's and the LogLuv decoder's allocations at all.
 */
std::vector<Dir> fixture_dirs() {
  const std::string root = std::string(GIMG_TEST_DATA_JPEG) + "/..";
  return {
      {"jpeg", GIMG_TEST_DATA_JPEG, ".jpg"},
      {"png", GIMG_TEST_DATA_PNG, ".png"},
      {"bmp", root + "/bmp", ".bmp"},
      {"gif", root + "/gif", ".gif"},
      {"tiff", root + "/tiff", ".tif"},
      {"tiff ccitt", root + "/tiff-fax", ".tif", true},
      {"tiff logluv", root + "/tiff-logluv", ".tif", true},
      {"tiff corpus", root + "/tiff-corpus", ".tif", true},
      {"ico", root + "/ico", ".ico"},
      {"webp", root + "/webp", ".webp"},
  };
}

/** The files under @p dir (and its subdirectories) ending in @p ext, as
 * paths relative to it. */
void collect(const std::string & dir, const std::string & prefix,
    const char * ext, std::vector<std::string> * out) {
  DIR * dp = opendir((dir + "/" + prefix).c_str());
  if (!dp) { return; }
  const size_t el = strlen(ext);
  while (struct dirent * e = readdir(dp)) {
    const std::string n = e->d_name;
    if (n == "." || n == "..") { continue; }
    if (n.size() > el && n.compare(n.size() - el, el, ext) == 0) {
      out->push_back(prefix + n);
    }
    else if (e->d_type == DT_DIR) {
      collect(dir, prefix + n + "/", ext, out);
    }
  }
  closedir(dp);
}

std::vector<std::string> names_in(const Dir & d) {
  std::vector<std::string> names;
  collect(d.path, "", d.ext, &names);
  std::sort(names.begin(), names.end());
  return names;
}

/** The sweep for one mode; reports the first offence per fixture. */
void sweep(bool strict) {
  long swept = 0, injections = 0, ooms = 0, same = 0, lenient_drops = 0;
  std::map<std::string, long> per_codec;
  for (const Dir & d : fixture_dirs()) {
    const std::vector<std::string> names = names_in(d);
    if (names.empty() && d.made && !oracle_gate::required()) {
      // A developer's run without a container engine, which says so.
      std::printf("  %s: not swept, no files in %s (GIMG_ORACLE_REQUIRED=0)\n",
          d.codec, d.path.c_str());
      per_codec[d.codec] = 3;
      continue;
    }
    EXPECT_FALSE(names.empty())
        << "no fixtures in " << d.path
        << (d.made ? "; `make oracle-tools` writes them" : "");
    for (const std::string & name : names) {
      std::vector<uint8_t> bytes;
      if (!read_file(d.path + "/" + name, bytes)) { continue; }
      Failing probe;
      init(probe);
      const Outcome clean = run(bytes, probe, strict);
      // A file that does not load and decode cleanly is not a subject:
      // plenty of the fixtures are malformed on purpose.
      if (clean.r != GIMG_OK || probe.attempts == 0) { continue; }
      swept++;
      per_codec[d.codec]++;
      for (long n = 1; n <= probe.attempts; n++) {
        Failing f;
        init(f);
        f.fail_at = n;
        const Outcome got = run(bytes, f, strict);
        injections++;
        std::string why;
        if (got.r == GIMG_ERR_OOM) {
          ooms++;
        }
        else if (got.r != GIMG_OK) {
          why = std::string("returned ") + gimg_result_string(got.r);
        }
        else if (got.same_document(clean)) {
          same++;
          const std::string u = unexplained(clean, got);
          if (!u.empty()) { why = "the same document, and it said: " + u; }
        }
        else if (strict) {
          why = "a strict decode returned less than the file holds";
        }
        else {
          lenient_drops++;
          const std::string u = unexplained(clean, got);
          if (got.said.size() <= clean.said.size()) {
            why = "less than the file holds, and nothing said why";
          }
          else if (!u.empty()) {
            why = "less than the file holds, reported as: " + u;
          }
        }
        if (!why.empty()) {
          ADD_FAILURE() << d.codec << "/" << name
                        << (strict ? " (strict)" : " (lenient)")
                        << ": allocation " << n << " of " << probe.attempts
                        << " was refused and the call " << why;
          break;  // One report per fixture is enough to act on.
        }
        if (f.outstanding != 0) {
          ADD_FAILURE() << d.codec << "/" << name << ": allocation " << n
                        << " refused, " << f.outstanding
                        << " block(s) not given back";
          break;
        }
      }
    }
  }
  std::printf("  %s: %ld fixtures, %ld refusals: %ld GIMG_ERR_OOM, %ld the "
              "same document, %ld dropped something and said memory\n",
      strict ? "strict" : "lenient", swept, injections, ooms, same,
      lenient_drops);
  // Each codec is held to a floor of its own, so a directory that stopped
  // loading does not hide behind the others' totals.
  for (const Dir & d : fixture_dirs()) {
    EXPECT_GE(per_codec[d.codec], 3)
        << d.codec << ": only " << per_codec[d.codec] << " fixtures swept";
  }
}

} // namespace

namespace {

/** Bytes asked of an allocator, through every codec, while it is swapped in. */
struct Counting {
  Failing f;
  size_t bytes = 0;
};
void * c_malloc(void * ctx, size_t size) {
  Counting * c = (Counting *)ctx;
  c->bytes += size;
  return gimg_test::f_malloc(&c->f, size);
}
void * c_calloc(void * ctx, size_t n, size_t size) {
  Counting * c = (Counting *)ctx;
  c->bytes += n * size;
  return gimg_test::f_calloc(&c->f, n, size);
}
void * c_realloc(void * ctx, void * p, size_t size) {
  Counting * c = (Counting *)ctx;
  c->bytes += size;
  return gimg_test::f_realloc(&c->f, p, size);
}
void c_free(void * ctx, void * p) {
  gimg_test::f_free(&((Counting *)ctx)->f, p);
}

/** Bytes item 0's decode asks for, the load's excluded. */
size_t decode_bytes(const std::string & path) {
  std::vector<uint8_t> bytes;
  EXPECT_TRUE(read_file(path, bytes)) << path;
  Counting c;
  init(c.f);
  c.f.a.ctx = &c;
  c.f.a.malloc_fn = c_malloc;
  c.f.a.calloc_fn = c_calloc;
  c.f.a.realloc_fn = c_realloc;
  c.f.a.free_fn = c_free;
  SwapAll swap(c.f);
  GIMG_Stream * in = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(bytes.data(), bytes.size(), &in), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_load(in, nullptr, nullptr, &doc), GIMG_OK) << path;
  size_t taken = 0;
  if (doc) {
    const size_t before = c.bytes;
    GIMG_Raster * ras = nullptr;
    EXPECT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &ras), GIMG_OK);
    taken = c.bytes - before;
    gimg_raster_destroy(ras);
    gimg_doc_destroy(doc);
  }
  gimg_stream_destroy(in);
  EXPECT_EQ(c.f.outstanding, 0);
  return taken;
}

} // namespace

/**
 * The LZW decoder's dictionary is taken from the caller's allocator.
 *
 * Both formats code up to 12 bits (GIF89a appendix F, TIFF 6.0 section 13),
 * so a decoder holds a table of 4,096 codes, each at least a prefix and a
 * byte: 8 KiB at the least.  The pictures are a few dozen pixels, so what
 * the codecs take for themselves is far below that, and a decode that asks
 * the allocator for less has had its dictionary from somewhere else - which
 * is where it came from until the compress library was given the library's
 * allocator, and why no sweep could refuse it.
 */
TEST(OutOfMemory, TheLzwDictionaryComesFromTheCallersAllocator) {
  const std::string root = std::string(GIMG_TEST_DATA_JPEG) + "/..";
  const size_t dictionary = 4096u * 2u;
  for (const char * f : {"/gif/gif_4x4_87a.gif", "/tiff/tiff_16x8_lzw.tif"}) {
    const size_t taken = decode_bytes(root + f);
    EXPECT_GE(taken, dictionary)
        << f << ": the decode asked the allocator for " << taken
        << " bytes, less than a 4,096-code dictionary";
  }
}

TEST(OutOfMemory, ALenientLoadAndDecodeSayOomOrMemoryNeverDamage) {
  sweep(false);
}

TEST(OutOfMemory, AStrictLoadAndDecodeReturnEverythingOrOom) {
  sweep(true);
}

int main(int argc, char ** argv) {
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
