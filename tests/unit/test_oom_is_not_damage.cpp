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
 * A refused allocation is reported as GIMG_ERR_OOM, never as damage, and
 * every block a failed load or decode took is given back.
 *
 * This is the library's one sweep of loads and decodes under a refused
 * allocation.  The two that test_alloc_failure.cpp held until 2026-11-29 asked
 * only whether a failed load or decode gave every block back, and accepted
 * almost any code for the failure: GIMG_ERR_CORRUPT among them.  That is the
 * defect this file is about.  A caller told the file is corrupt drops it; a
 * caller told the memory ran out can retry with more, and the animation
 * cache's own retry (gimg_anim_pass_retry()) only runs for GIMG_ERR_OOM.  A
 * refused allocation says nothing about the file, so whatever single
 * allocation is refused, the answer is one of:
 *
 *  - **GIMG_ERR_OOM.**
 *  - **The same result with the same document**: the result the clean run
 *    had, the same item count and, for each item decoded, the same pixels in
 *    the same format.  A block the library can do without (an animation
 *    checkpoint) costs time, not output.  The clean run's result is usually
 *    GIMG_OK; for a file that loads and whose pixels are damaged it is that
 *    item's error, and a refusal must not turn it into another one, or into
 *    success.
 *  - **GIMG_OK, leniently, with less**, but only when every diagnostic the
 *    clean run did not make says the memory was refused (gimg_left_out()).
 *    A drop for memory that is reported as a recovery from damage ("could
 *    not be read"), or not at all, fails.
 *
 * And whatever the answer, nothing the call took is left allocated.
 *
 * Strict is swept separately: a strict load or decode returns everything the
 * file holds or an error, so there it is GIMG_ERR_OOM or the same document.
 *
 * Every fixture that loads is a subject, the ones whose decode then fails
 * included: the load's own allocations are refused either way, and the
 * decoder's on the way to the damage.  A fixture that does not load at all
 * has no allocation of its own to refuse past the point where it is refused,
 * and is left out.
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
#include <sys/stat.h>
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
  bool loaded = false;  ///< gimg_doc_load() succeeded.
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
    o.loaded = true;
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

/** Whether entry @p e of directory @p dir is itself a directory. MinGW's
 * struct dirent has no d_type, so Windows asks stat() instead. */
bool entry_is_directory(const std::string & dir, const struct dirent * e) {
#if defined(_WIN32)
  struct stat st;
  return stat((dir + "/" + e->d_name).c_str(), &st) == 0 &&
      S_ISDIR(st.st_mode);
#else
  (void)dir;
  return e->d_type == DT_DIR;
#endif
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
    else if (entry_is_directory(dir + "/" + prefix, e)) {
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

/** The fixtures each reach machinery no other one does (arithmetic
 * conditioning, a restart interval, a hierarchical sequence's frames, a
 * lossless frame, 12-bit samples, subsampled CMYK, an Exif thumbnail), so a
 * rename that takes one out of the tree is said rather than narrowing the
 * sweep quietly. */
const char * const kRequired[] = {"plain_gray.jpg", "progressive_sample.jpg",
    "arith_rgb_64x64_420.jpg", "libjpeg_restart_rgb.jpg",
    "hier_gray_2level.jpg", "hier_gray_lossless.jpg",
    "hier_rgb_progressive.jpg", "hier_noninterleaved_444.jpg",
    "baseline_gray12.jpg", "cmyk_ljt_sub.jpg", "png_exif.png"};

/** The sweep for one mode; reports the first offence per fixture. */
void sweep(bool strict) {
  long swept = 0, injections = 0, ooms = 0, same = 0, lenient_drops = 0;
  long failing = 0;  // Subjects whose clean decode fails.
  std::map<std::string, long> per_codec, per_codec_refusals;
  std::vector<std::string> seen;
  for (const Dir & d : fixture_dirs()) {
    const std::vector<std::string> names = names_in(d);
    if (names.empty() && d.made && !oracle_gate::required()) {
      // A developer's run without a container engine, which says so.
      std::printf("  %s: not swept, no files in %s (GIMG_ORACLE_REQUIRED=0)\n",
          d.codec, d.path.c_str());
      per_codec[d.codec] = 3;
      per_codec_refusals[d.codec] = 20;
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
      // A file that does not load is not a subject: plenty of the fixtures
      // are malformed on purpose, and the load refuses them.
      if (!clean.loaded || probe.attempts == 0) { continue; }
      EXPECT_EQ(probe.outstanding, 0)
          << d.codec << "/" << name << ": " << probe.outstanding
          << " block(s) kept when nothing was refused";
      swept++;
      per_codec[d.codec]++;
      if (clean.r != GIMG_OK) { failing++; }
      seen.push_back(name.substr(name.rfind('/') + 1u));
      for (long n = 1; n <= probe.attempts; n++) {
        Failing f;
        init(f);
        f.fail_at = n;
        const Outcome got = run(bytes, f, strict);
        injections++;
        per_codec_refusals[d.codec]++;
        std::string why;
        if (got.r == GIMG_ERR_OOM) {
          ooms++;
        }
        else if (got.r != clean.r) {
          why = std::string("returned ") + gimg_result_string(got.r) +
              " (" + gimg_result_string(clean.r) + " when nothing is refused)";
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
        }
        if (f.outstanding != 0) {
          ADD_FAILURE() << d.codec << "/" << name
                        << (strict ? " (strict)" : " (lenient)")
                        << ": allocation " << n << " refused, "
                        << f.outstanding << " block(s) not given back";
        }
        if (!why.empty() || f.outstanding != 0) {
          break;  // One report per fixture is enough to act on.
        }
      }
    }
  }
  std::printf("  %s: %ld fixtures (%ld whose decode fails), %ld refusals: "
              "%ld GIMG_ERR_OOM, %ld the same document, %ld dropped "
              "something and said memory\n",
      strict ? "strict" : "lenient", swept, failing, injections, ooms, same,
      lenient_drops);
  EXPECT_GT(swept, 50) << "a sweep this narrow is not measuring what it "
                          "claims to";
  // Each codec is held to a floor of its own, so a directory that stopped
  // loading does not hide behind the others' totals.
  for (const Dir & d : fixture_dirs()) {
    EXPECT_GE(per_codec[d.codec], 3)
        << d.codec << ": only " << per_codec[d.codec] << " fixtures swept";
    EXPECT_GE(per_codec_refusals[d.codec], 20)
        << d.codec << ": only " << per_codec_refusals[d.codec]
        << " allocations refused";
  }
  if (!strict) {
    for (const char * want : kRequired) {
      EXPECT_NE(std::find(seen.begin(), seen.end(), std::string(want)),
          seen.end())
          << want << " is no longer among the fixtures this sweep loads";
    }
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

namespace {

/** The Adobe RGB profile a PNG fixture carries. */
std::vector<uint8_t> adobe_rgb_profile() {
  std::vector<uint8_t> file;
  EXPECT_TRUE(read_file(
      std::string(GIMG_TEST_DATA_PNG) + "/png_icc_adobergb.png", file));
  std::vector<uint8_t> icc;
  GIMG_Stream * in = nullptr;
  GIMG_Doc * doc = nullptr;
  GIMG_Raster * ras = nullptr;
  if (gimg_stream_create_memory(file.data(), file.size(), &in) == GIMG_OK &&
      gimg_doc_load(in, nullptr, nullptr, &doc) == GIMG_OK &&
      gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &ras) == GIMG_OK) {
    const GCOL_Color_Info * ci = gimg_raster_color_info_const(ras);
    const uint8_t * p = (const uint8_t *)ci->icc_bytes;
    icc.assign(p, p + ci->icc_size);
  }
  gimg_raster_destroy(ras);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(in);
  EXPECT_FALSE(icc.empty());
  return icc;
}

/**
 * A @p frames-frame 8x8 animation, every frame tagged with @p icc, written by
 * @p codec.  Each frame is the first with its rows turned by its index, so
 * none is the one before it.
 */
std::vector<uint8_t> tagged_animation(const char * codec, size_t frames,
    const std::vector<uint8_t> & icc) {
  std::vector<uint8_t> out;
  GIMG_Raster * first = nullptr;
  EXPECT_EQ(gimg_raster_create(8u, 8u, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED,
                nullptr, 0u, &first),
      GIMG_OK);
  if (!first) { return out; }
  unsigned char * px = (unsigned char *)gimg_raster_pixels(first);
  const size_t stride = gimg_raster_stride_bytes(first);
  for (uint32_t y = 0; y < 8u; y++) {
    for (uint32_t x = 0; x < 8u; x++) {
      unsigned char * q = px + (size_t)y * stride + (size_t)x * 4u;
      q[0] = (unsigned char)(x * 32u);
      q[1] = (unsigned char)(y * 32u);
      q[2] = (unsigned char)((x ^ y) * 16u);
      q[3] = 255u;
    }
  }
  GCOL_Color_Info info;
  gcol_color_info_default(&info);
  info.icc_bytes = icc.data();
  info.icc_size = icc.size();
  EXPECT_EQ(gimg_raster_set_color_info(first, &info), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_from_raster(first, &doc), GIMG_OK);
  gimg_raster_destroy(first);
  if (!doc) { return out; }
  EXPECT_EQ(gimg_doc_set_item_count(doc, frames), GIMG_OK);
  GIMG_Item * item0 = gimg_doc_item(doc, 0);
  EXPECT_EQ(GIMG_OK, gimg_item_set_frame_delay(item0, 10u, 100u));
  for (size_t i = 1; i < frames; i++) {
    GIMG_Item * item = gimg_doc_item(doc, i);
    EXPECT_EQ(gimg_item_copy(item0, item), GIMG_OK);
    GIMG_Raster * r = gimg_item_raster(item);
    unsigned char * p = (unsigned char *)gimg_raster_pixels(r);
    std::vector<unsigned char> row(stride);
    for (uint32_t y = 0; y < 8u; y++) {
      unsigned char * dst = p + (size_t)y * stride;
      std::memcpy(row.data(), dst, stride);
      for (uint32_t x = 0; x < 8u; x++) {
        std::memcpy(dst + (size_t)x * 4u,
            row.data() + (size_t)((x + i) % 8u) * 4u, 4u);
      }
    }
  }
  GIMG_Stream * os = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&os), GIMG_OK);
  GIMG_Save_Options so;
  gimg_save_options_default(&so);
  so.webp_lossless = 1;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  EXPECT_EQ(gimg_doc_save(doc, os, codec, &so, &report), GIMG_OK) << codec;
  const void * bytes = nullptr;
  size_t n = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(os, &bytes, &n));
  out.assign((const uint8_t *)bytes, (const uint8_t *)bytes + n);
  gimg_stream_destroy(os);
  gimg_doc_destroy(doc);
  return out;
}

/** Fails the first block of exactly `size` bytes asked for once armed. */
struct FailOneSize {
  Failing f;
  size_t size = 0;
  bool armed = false;
  long refused = 0;
};
void * s_malloc(void * ctx, size_t size) {
  FailOneSize * s = (FailOneSize *)ctx;
  if (s->armed && size == s->size && s->refused == 0) {
    s->refused++;
    return nullptr;
  }
  return gimg_test::f_malloc(&s->f, size);
}
void * s_calloc(void * ctx, size_t n, size_t size) {
  return gimg_test::f_calloc(&((FailOneSize *)ctx)->f, n, size);
}
void * s_realloc(void * ctx, void * p, size_t size) {
  return gimg_test::f_realloc(&((FailOneSize *)ctx)->f, p, size);
}
void s_free(void * ctx, void * p) {
  gimg_test::f_free(&((FailOneSize *)ctx)->f, p);
}

/** Decode the last frame of @p bytes on @p a, every codec's allocator
 * swapped; the profile's size on the raster and the pixels' hash. */
GIMG_Result decode_last(const std::vector<uint8_t> & bytes, Failing & a,
    size_t * icc_size, uint64_t * hash, std::vector<std::string> * said,
    void (*arm)(Failing &) = nullptr) {
  SwapAll swap(a);
  *icc_size = 0;
  *hash = 0;
  GIMG_Stream * in = nullptr;
  GIMG_Result r = gimg_stream_create_memory(bytes.data(), bytes.size(), &in);
  GIMG_Doc * doc = nullptr;
  if (r == GIMG_OK) { r = gimg_doc_load(in, nullptr, nullptr, &doc); }
  if (r == GIMG_OK) {
    if (arm) { arm(a); }
    GIMG_Diagnostics d;
    gimg_diagnostics_default(&d);
    GIMG_Decode_Options o;
    gimg_decode_options_default(&o);
    o.diagnostics = &d;
    GIMG_Raster * ras = nullptr;
    r = gimg_item_decode(
        gimg_doc_item(doc, gimg_doc_item_count(doc) - 1u), &o, &ras);
    if (ras) {
      *icc_size = gimg_raster_color_info_const(ras)->icc_size;
      *hash = gimg_test::pixel_hash(ras);
    }
    gimg_raster_destroy(ras);
    for (size_t i = 0; said && i < d.count; i++) {
      said->push_back(d.items[i].recommended_action
              ? d.items[i].recommended_action : "");
    }
    gimg_diagnostics_destroy(&d);
  }
  gimg_doc_destroy(doc);
  gimg_stream_destroy(in);
  return r;
}

} // namespace

/**
 * An APNG frame's profile is not left out for memory the cache was holding.
 *
 * Decoding the last of nine frames from nothing draws every frame and keeps
 * canvases at the checkpoints on the way (frames 3 and 6), then inflates the
 * iCCP profile for the raster.  A lenient decode whose inflate is refused
 * goes on without the profile and says so - but the checkpoints are optional
 * and may be what took the memory, and gimg_anim_pass_retry() gives them back
 * and draws again only for an attempt that failed.  The attempt with the
 * profile left out returned GIMG_OK, so the decode came back untagged with a
 * warning about memory while the cache kept what had crowded the profile out.
 * Now that is an attempt that ran out of memory too: whatever single
 * allocation is refused, the frame comes back with its profile and the same
 * pixels, or the decode is GIMG_ERR_OOM (a refusal before any checkpoint was
 * taken leaves nothing to give back).
 */
TEST(OutOfMemory, AnApngFrameKeepsItsProfileWhenTheCheckpointsCrowdItOut) {
  const std::vector<uint8_t> icc = adobe_rgb_profile();
  const std::vector<uint8_t> file = tagged_animation("png", 9u, icc);
  ASSERT_FALSE(file.empty());
  Failing probe;
  init(probe);
  size_t icc_size = 0;
  uint64_t hash = 0;
  ASSERT_EQ(decode_last(file, probe, &icc_size, &hash, nullptr), GIMG_OK);
  ASSERT_EQ(icc_size, icc.size()) << "the clean decode carries the profile";
  long tagged = 0, oom = 0;
  for (long n = 1; n <= probe.attempts; n++) {
    Failing f;
    init(f);
    f.fail_at = n;
    size_t got_icc = 0;
    uint64_t got_hash = 0;
    std::vector<std::string> said;
    const GIMG_Result r = decode_last(file, f, &got_icc, &got_hash, &said);
    if (r == GIMG_ERR_OOM) {
      oom++;
      continue;
    }
    ASSERT_EQ(r, GIMG_OK) << "allocation " << n << " of " << probe.attempts;
    EXPECT_EQ(got_hash, hash) << "allocation " << n;
    EXPECT_EQ(got_icc, icc.size())
        << "allocation " << n << " of " << probe.attempts
        << " was refused and the frame came back without its profile"
        << (said.empty() ? "" : ": ") << (said.empty() ? "" : said[0]);
    if (got_icc == icc.size()) { tagged++; }
    EXPECT_EQ(f.outstanding, 0) << "allocation " << n;
  }
  std::printf("  %ld refusals: %ld GIMG_ERR_OOM, %ld tagged\n",
      probe.attempts, oom, tagged);
  EXPECT_GT(tagged, 0);
}

/**
 * The same for an animated WebP, whose profile is copied onto the raster
 * after the decode has stored its head in the cache: a refused copy failed the
 * decode with GIMG_ERR_OOM while the cache kept its canvases.  It is made
 * again with the cache cleared (as gimg_item_decode() does for an
 * orientation).  The block refused is the profile's copy, once.
 */
TEST(OutOfMemory, AnAnimatedWebpFrameKeepsItsProfileWhenTheCacheCrowdsItOut) {
  // The block to refuse is picked by its size, so the profile is padded to a
  // size no structure of the decoder has: the Adobe RGB profile's own 536
  // bytes are also what a raster takes on a 32-bit target.
  std::vector<uint8_t> icc = adobe_rgb_profile();
  icc.resize(4100, 0);
  for (int i = 0; i < 4; i++) {
    icc[i] = (uint8_t)(icc.size() >> (24 - 8 * i));
  }
  const std::vector<uint8_t> file = tagged_animation("webp", 9u, icc);
  ASSERT_FALSE(file.empty());
  FailOneSize s;
  init(s.f);
  s.f.a.ctx = &s;
  s.f.a.malloc_fn = s_malloc;
  s.f.a.calloc_fn = s_calloc;
  s.f.a.realloc_fn = s_realloc;
  s.f.a.free_fn = s_free;
  s.size = icc.size();
  size_t got_icc = 0;
  uint64_t hash = 0;
  const GIMG_Result r = decode_last(file, s.f, &got_icc, &hash, nullptr,
      [](Failing & f) { ((FailOneSize *)f.a.ctx)->armed = true; });
  EXPECT_EQ(s.refused, 1) << "the profile's copy was not the block refused";
  EXPECT_EQ(r, GIMG_OK)
      << "the copy was refused once, with the cache holding canvases";
  EXPECT_EQ(got_icc, icc.size());
  EXPECT_EQ(s.f.outstanding, 0);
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
