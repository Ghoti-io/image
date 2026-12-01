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
 * A call that succeeds left nothing out.
 *
 * Every function of the library that returns a GIMG_Result is now marked so
 * the compiler warns where one is dropped (GIMG_NODISCARD), and turning that
 * on found results that were: an APNG frame returned without the profile its
 * copy could not be made of, a JPEG, TIFF or WebP raster likewise, a loader's
 * description, Exif, XMP, resolution or orientation left off the document
 * when a copy was refused, a diagnostics list that could not grow left short
 * with the call succeeding, a JPEG thumbnail kept without the log its strict
 * decode needs, and a stream position not restored after a BMP profile read.
 *
 * The sweeps here fail every allocation a load or a decode makes, one at a
 * time, over every fixture in the tree and the JPEG thumbnail forms the tree
 * has no file of, and hold the result to one rule: a
 * call that returns GIMG_OK hands back exactly what it hands back when
 * nothing fails - the same document, the same raster, the same diagnostics -
 * or, where the library defines a recovery, says so with a warning it did not
 * give before. The other tests here pin the two diagnostics lists the
 * sweeps cannot reach: the caller's own, and a save report's.
 */

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <map>
#include <string>
#include <vector>

#include "../../src/codec/codec_internal.h"
#include "../failing_allocator.h"
#include "../save_cases.h"
#include "../sweep_summary.h"
#include "../thumbnail_files.h"

namespace {

using Bytes = std::vector<uint8_t>;
using gimg_test::Failing;
using gimg_test::init;

bool read_file(const std::string & path, Bytes & out) {
  FILE * fp = fopen(path.c_str(), "rb");
  if (!fp) { return false; }
  fseek(fp, 0, SEEK_END);
  long n = ftell(fp);
  fseek(fp, 0, SEEK_SET);
  out.resize(n > 0 ? (size_t)n : 0u);
  const bool ok = n >= 0 && fread(out.data(), 1u, out.size(), fp) == out.size();
  fclose(fp);
  return ok;
}

struct Input {
  std::string name;
  std::string codec;
  Bytes bytes;
};

/** Every fixture of every codec, by extension. */
std::vector<Input> fixtures() {
  const std::string root = std::string(GIMG_TEST_DATA_JPEG) + "/..";
  const struct {
    const char * codec;
    std::string dir;
    const char * ext;
  } dirs[] = {
      {"jpeg", GIMG_TEST_DATA_JPEG, ".jpg"},
      {"png", GIMG_TEST_DATA_PNG, ".png"},
      {"bmp", root + "/bmp", ".bmp"},
      {"gif", root + "/gif", ".gif"},
      {"tiff", root + "/tiff", ".tif"},
      {"ico", root + "/ico", ".ico"},
      {"webp", root + "/webp", ".webp"},
  };
  std::vector<Input> out;
  for (const auto & d : dirs) {
    DIR * dp = opendir(d.dir.c_str());
    if (!dp) {
      ADD_FAILURE() << "cannot read fixture directory " << d.dir;
      continue;
    }
    std::vector<std::string> names;
    while (struct dirent * e = readdir(dp)) {
      const std::string n = e->d_name;
      const size_t el = std::strlen(d.ext);
      if (n.size() > el && n.compare(n.size() - el, el, d.ext) == 0) {
        names.push_back(n);
      }
    }
    closedir(dp);
    std::sort(names.begin(), names.end());
    for (const std::string & n : names) {
      Input in;
      in.name = n;
      in.codec = d.codec;
      if (read_file(d.dir + "/" + n, in.bytes)) {
        out.push_back(std::move(in));
      }
    }
  }
  return out;
}

/**
 * The JPEG thumbnail forms the fixture tree has no file of (thumbnail_files.h),
 * as inputs. The fixture tree held none of these, so a sweep over it could not
 * see that a refused allocation on any of their paths dropped the thumbnail
 * and said nothing.
 */
std::vector<Input> thumbnail_inputs() {
  std::vector<Input> out;
  for (gimg_test::Thumbnail_file & f : gimg_test::thumbnail_files(false)) {
    out.push_back({"built: " + f.name, "jpeg", std::move(f.bytes)});
  }
  return out;
}

/** What one load, and the decode of each of its items, came to. */
struct Outcome {
  GIMG_Result load = GIMG_ERR_INTERNAL;
  std::string doc;
  std::string load_diags;
  size_t load_warnings = 0;
  long after_load = 0;
  std::vector<GIMG_Result> decode;
  std::vector<std::string> raster;
  std::vector<std::string> decode_diags;
  std::vector<size_t> decode_warnings;
};

/**
 * Load @p in and decode every item, the codec's allocator swapped for @p f
 * throughout (the document is built during the load and freed after the
 * decodes, so one allocator has to own both). The lists are on the default
 * allocator: the sweep is about the codec's allocations.
 */
Outcome run(const Input & in, Failing & f, bool decode) {
  Outcome o;
  GIMG_Codec * codec = gimg_codec_by_name(in.codec.c_str());
  if (!codec) {
    o.load = GIMG_ERR_UNSUPPORTED;
    return o;
  }
  const GIMG_Allocator * saved = codec->allocator;
  codec->allocator = &f.a;
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(in.bytes.data(), in.bytes.size(), &s),
      GIMG_OK);
  GIMG_Diagnostics ld = GIMG_DIAGNOSTICS_INIT;
  GIMG_Doc * doc = nullptr;
  o.load = gimg_doc_load(s, nullptr, &ld, &doc);
  o.after_load = f.attempts;
  o.load_diags = gimg_test::diag_summary(ld);
  o.load_warnings = gimg_test::warning_count(ld);
  gimg_diagnostics_destroy(&ld);
  if (o.load == GIMG_OK) {
    o.doc = gimg_test::doc_summary(doc);
    for (size_t i = 0; decode && i < gimg_doc_item_count(doc); i++) {
      GIMG_Diagnostics dd = GIMG_DIAGNOSTICS_INIT;
      GIMG_Decode_Options opts = GIMG_DECODE_OPTIONS_INIT;
      opts.diagnostics = &dd;
      GIMG_Raster * r = nullptr;
      o.decode.push_back(gimg_item_decode(gimg_doc_item(doc, i), &opts, &r));
      o.raster.push_back(gimg_test::raster_summary(r));
      o.decode_diags.push_back(gimg_test::diag_summary(dd));
      o.decode_warnings.push_back(gimg_test::warning_count(dd));
      gimg_raster_destroy(r);
      gimg_diagnostics_destroy(&dd);
    }
  }
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
  codec->allocator = saved;
  return o;
}

} // namespace

TEST(ResultsAreKept, ALoadThatSucceedsUnderAFailedAllocationLeftNothingOut) {
  std::vector<Input> inputs = fixtures();
  const std::vector<Input> built = thumbnail_inputs();
  ASSERT_EQ(built.size(), 5u);
  inputs.insert(inputs.end(), built.begin(), built.end());
  long swept = 0, injected = 0, succeeded = 0, reported = 0;
  long built_swept = 0, built_reported = 0;
  std::map<std::string, long> per_codec;
  for (const Input & in : inputs) {
    Failing probe;
    init(probe);
    const Outcome clean = run(in, probe, false);
    if (clean.load != GIMG_OK || probe.attempts == 0) {
      continue;
    }
    swept++;
    per_codec[in.codec]++;
    const bool is_built = in.name.compare(0, 7, "built: ") == 0;
    built_swept += is_built ? 1 : 0;
    for (long n = 1; n <= probe.attempts; n++) {
      Failing f;
      init(f);
      f.fail_at = n;
      const Outcome got = run(in, f, false);
      injected++;
      if (got.load != GIMG_OK) {
        continue;
      }
      succeeded++;
      if (got.doc == clean.doc && got.load_diags == clean.load_diags) {
        continue;
      }
      // A defined recovery is allowed to change the document, as long as it
      // says so: a warning the clean load did not give.
      if (got.load_warnings > clean.load_warnings) {
        reported++;
        built_reported += is_built ? 1 : 0;
        continue;
      }
      ADD_FAILURE() << in.name << ": allocation " << n << " of "
                    << probe.attempts
                    << " failed, the load returned GIMG_OK, and the document "
                       "is not the one it returns otherwise, with nothing "
                       "said.\n--- clean\n"
                    << clean.doc << clean.load_diags << "--- with the failure\n"
                    << got.doc << got.load_diags;
      break;
    }
  }
  std::printf("  %ld fixtures, %ld injected loads, %ld succeeded (%ld with a "
              "recovery reported; %ld of them in the %ld built thumbnail "
              "files)\n",
      swept, injected, succeeded, reported, built_reported, built_swept);
  EXPECT_GT(swept, 100);
  EXPECT_EQ(built_swept, 5) << "every built thumbnail file swept";
  // Each built file's thumbnail has an allocation of its own whose refusal
  // drops it: a sweep that saw none of them reported could not have seen the
  // silence it is here for.
  EXPECT_GE(built_reported, 5);
  for (const char * c : {"jpeg", "png", "bmp", "gif", "tiff", "ico", "webp"}) {
    EXPECT_GE(per_codec[c], 3) << c << " fixtures swept";
  }
}

TEST(ResultsAreKept, ADecodeThatSucceedsUnderAFailedAllocationLeftNothingOut) {
  std::vector<Input> inputs = fixtures();
  long swept = 0, injected = 0, succeeded = 0, reported = 0;
  for (const Input & in : inputs) {
    Failing probe;
    init(probe);
    const Outcome clean = run(in, probe, true);
    if (clean.load != GIMG_OK || probe.attempts <= clean.after_load) {
      continue;
    }
    swept++;
    // Only the decodes are failed here; the load sweep above has the load.
    for (long n = clean.after_load + 1; n <= probe.attempts; n++) {
      Failing f;
      init(f);
      f.fail_at = n;
      const Outcome got = run(in, f, true);
      injected++;
      if (got.load != GIMG_OK || got.decode.size() != clean.decode.size()) {
        ADD_FAILURE() << in.name << ": the load did not repeat";
        break;
      }
      bool bad = false;
      for (size_t i = 0; i < got.decode.size(); i++) {
        if (got.decode[i] != GIMG_OK || clean.decode[i] != GIMG_OK) {
          continue;
        }
        succeeded++;
        if (got.raster[i] == clean.raster[i] &&
            got.decode_diags[i] == clean.decode_diags[i]) {
          continue;
        }
        // The same raster with as many warnings, one of them another: a
        // part the clean decode left out (png_iccp.png's eleven-byte
        // "profile", not one) left out a step earlier, for want of memory
        // to inflate it.
        if (got.raster[i] == clean.raster[i] &&
            got.decode_warnings[i] == clean.decode_warnings[i] &&
            clean.decode_warnings[i] > 0u) {
          continue;
        }
        if (got.decode_warnings[i] > clean.decode_warnings[i]) {
          reported++;
          continue;
        }
        // A part left out for want of memory, in a warning of its own where
        // the clean decode warned about the same part: png_prec_noinflate_
        // srgb.png's iCCP does not inflate, so the clean decode reads the sRGB
        // chunk below it; with no memory to try the inflate, whether the
        // profile would have been understood is not known, and the image is
        // left untagged, which the memory warning says.
        if (got.decode_warnings[i] == clean.decode_warnings[i] &&
            got.decode_diags[i].find("no memory") != std::string::npos &&
            clean.decode_diags[i].find("no memory") == std::string::npos) {
          reported++;
          continue;
        }
        ADD_FAILURE() << in.name << " item " << i << ": allocation " << n
                      << " of " << probe.attempts
                      << " failed, the decode returned GIMG_OK, and the "
                         "raster is not the one it returns otherwise, with "
                         "nothing said.\n--- clean\n"
                      << clean.raster[i] << clean.decode_diags[i]
                      << "--- with the failure\n"
                      << got.raster[i] << got.decode_diags[i];
        bad = true;
      }
      if (bad) {
        break;
      }
    }
  }
  std::printf("  %ld fixtures, %ld injected, %ld decodes succeeded (%ld with "
              "a recovery reported)\n",
      swept, injected, succeeded, reported);
  EXPECT_GT(swept, 100);
}

namespace {

/** A two-frame APNG whose frames carry an ICC profile, built from a fixture
 * that has one. */
Bytes apng_with_profile() {
  Bytes src;
  EXPECT_TRUE(read_file(std::string(GIMG_TEST_DATA_PNG) + "/png_icc_adobergb.png", src));
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(src.data(), src.size(), &s), GIMG_OK);
  GIMG_Doc * in = nullptr;
  EXPECT_EQ(gimg_doc_load(s, nullptr, nullptr, &in), GIMG_OK);
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_item_decode(gimg_doc_item(in, 0), nullptr, &r), GIMG_OK);
  gimg_doc_destroy(in);
  gimg_stream_destroy(s);
  EXPECT_NE(r, nullptr);
  EXPECT_GT(gimg_raster_color_info_const(r)->icc_size, 0u)
      << "the fixture's raster carries no profile, so this would test nothing";
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_create(&doc), GIMG_OK);
  EXPECT_EQ(gimg_doc_set_item_count(doc, 2), GIMG_OK);
  for (size_t i = 0; i < 2; i++) {
    GIMG_Raster * copy = nullptr;
    EXPECT_EQ(gimg_raster_copy(r, &copy), GIMG_OK);
    // The second frame differs, so the writer has a rectangle to write.
    static_cast<uint8_t *>(gimg_raster_pixels(copy))[0] ^= (uint8_t)(i * 0x55u);
    EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, i), copy));
    EXPECT_EQ(GIMG_OK,
        gimg_item_set_role(gimg_doc_item(doc, i), GIMG_ITEM_FRAME, i));
  }
  gimg_raster_destroy(r);
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  EXPECT_EQ(gimg_doc_save(doc, out, "png", nullptr, nullptr), GIMG_OK);
  const void * data = nullptr;
  size_t size = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &data, &size));
  Bytes b(static_cast<const uint8_t *>(data),
      static_cast<const uint8_t *>(data) + size);
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
  return b;
}

} // namespace

TEST(ResultsAreKept, AnApngFrameIsNeverReturnedWithoutItsProfile) {
  // The APNG path set the frame's colour description and ignored the result,
  // so a frame whose profile could not be copied came back untagged and
  // GIMG_OK. The still-image path a few lines on already checked it.
  Input in;
  in.name = "apng with iCCP";
  in.codec = "png";
  in.bytes = apng_with_profile();
  Failing probe;
  init(probe);
  const Outcome clean = run(in, probe, true);
  ASSERT_EQ(clean.load, GIMG_OK);
  ASSERT_EQ(clean.decode.size(), 2u);
  for (size_t i = 0; i < 2; i++) {
    ASSERT_EQ(clean.decode[i], GIMG_OK);
    ASSERT_EQ(clean.raster[i].find(" icc 0 "), std::string::npos)
        << "frame " << i << " decodes without a profile even cleanly";
  }
  long failed_with_oom = 0;
  for (long n = clean.after_load + 1; n <= probe.attempts; n++) {
    Failing f;
    init(f);
    f.fail_at = n;
    const Outcome got = run(in, f, true);
    ASSERT_EQ(got.load, GIMG_OK);
    for (size_t i = 0; i < 2; i++) {
      if (got.decode[i] == GIMG_OK) {
        // The one way to succeed without the profile is the recovery PNG
        // defines for a profile there is no memory to inflate, which says so.
        if (got.raster[i] != clean.raster[i]) {
          // Or to read the profile once inflated, which is the same
          // recovery a step later.
          EXPECT_TRUE(got.decode_diags[i].find("no memory to inflate the "
                                               "iCCP profile into") !=
                  std::string::npos ||
              got.decode_diags[i].find("no memory to read the iCCP "
                                       "profile") != std::string::npos)
              << "frame " << i << ", allocation " << n << " of "
              << probe.attempts << ": returned without its profile, and "
              << "said:\n" << got.decode_diags[i];
        }
      }
      else {
        EXPECT_EQ(got.decode[i], GIMG_ERR_OOM) << "frame " << i;
        failed_with_oom++;
      }
    }
  }
  EXPECT_GT(failed_with_oom, 0);
}

namespace {

/** A PNG holding a zTXt "Description" whose compressed text is not zlib:
 * the load keeps the chunk, says it could not read it, and goes on. */
Bytes png_with_unreadable_description() {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create(3, 2, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED,
                nullptr, 0, &r),
      GIMG_OK);
  std::memset(gimg_raster_pixels(r), 0x40, gimg_raster_stride_bytes(r) * 2u);
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_from_raster(r, &doc), GIMG_OK);
  gimg_raster_destroy(r);
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  EXPECT_EQ(gimg_doc_save(doc, out, "png", nullptr, nullptr), GIMG_OK);
  const void * data = nullptr;
  size_t size = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &data, &size));
  Bytes png(static_cast<const uint8_t *>(data),
      static_cast<const uint8_t *>(data) + size);
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);

  // zTXt (PNG 11.3.3.3): keyword, NUL, method 0, then what should be zlib.
  Bytes chunk = {'z', 'T', 'X', 't', 'D', 'e', 's', 'c', 'r', 'i', 'p', 't',
      'i', 'o', 'n'};
  chunk.push_back(0);
  chunk.push_back(0);
  for (int i = 0; i < 6; i++) {
    chunk.push_back(0xEE);
  }
  uint32_t crc = 0xFFFFFFFFu;
  for (uint8_t b : chunk) {
    crc ^= b;
    for (int k = 0; k < 8; k++) {
      crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
  }
  crc ^= 0xFFFFFFFFu;
  const uint32_t len = (uint32_t)chunk.size() - 4u;
  // Assembled byte by byte: GCC 16 reads the range inserts this was written
  // with as overrunning a four-byte vector (-Warray-bounds), which they do not.
  Bytes file;
  for (size_t i = 0; i < 33u; i++) {
    file.push_back(png[i]); // The signature (8) and IHDR (8 + 13 + 4).
  }
  for (int k = 24; k >= 0; k -= 8) {
    file.push_back((uint8_t)(len >> k));
  }
  for (uint8_t b : chunk) {
    file.push_back(b);
  }
  for (int k = 24; k >= 0; k -= 8) {
    file.push_back((uint8_t)(crc >> k));
  }
  for (size_t i = 33u; i < png.size(); i++) {
    file.push_back(png[i]);
  }
  return file;
}

} // namespace

// A JPEG whose profile is split over APP2 segments keeps the record of the
// split (the segment layout the writer puts back) beside the profile. A
// refused copy of that record used to leave it out and succeed; the fixture
// tree has no such file, so the sweep above never asked.
TEST(ResultsAreKept, AJpegProfileSplitOverSegmentsIsNeverLoadedWithoutItsLayout) {
  GIMG_Doc * doc = gimg_test::thumbnail_picture_doc();
  GIMG_Meta_Raw * raw = nullptr;
  ASSERT_EQ(gimg_doc_ensure_meta_raw(doc, &raw), GIMG_OK);
  // Two APP2 ICC_PROFILE segments, 1 of 2 and 2 of 2, as the writer's
  // record of a split holds them (2-byte count, then length and payload).
  std::vector<uint8_t> chunks = {0x00, 0x02};
  for (uint8_t i = 1; i <= 2; i++) {
    std::vector<uint8_t> part = {'I', 'C', 'C', '_', 'P', 'R', 'O', 'F', 'I',
        'L', 'E', 0, i, 2};
    // Appended from a vector rather than by insert(pos, n, value), whose
    // inlined fill GCC 16 at -O1 misreads as writing past the 14 bytes.
    const std::vector<uint8_t> fill(64u, (uint8_t)(0xA0 + i));
    part.insert(part.end(), fill.begin(), fill.end());
    chunks.push_back(0);
    chunks.push_back((uint8_t)part.size());
    chunks.insert(chunks.end(), part.begin(), part.end());
  }
  ASSERT_EQ(gimg_meta_raw_attach(raw, "jpeg", GIMG_JPEG_RAW_APP2_ICC_CHUNKS,
                chunks.data(), chunks.size()),
      GIMG_OK);
  GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
  const Input in = {"two APP2 segments", "jpeg", gimg_test::jpeg_file_bytes(doc, o)};
  gimg_doc_destroy(doc);
  auto has_layout = [](const std::string & summary) {
    return summary.find("raw jpeg " +
               std::to_string(GIMG_JPEG_RAW_APP2_ICC_CHUNKS) + " ") !=
        std::string::npos;
  };
  Failing probe;
  init(probe);
  const Outcome clean = run(in, probe, false);
  ASSERT_EQ(clean.load, GIMG_OK);
  ASSERT_TRUE(has_layout(clean.doc)) << clean.doc;
  long succeeded = 0;
  for (long n = 1; n <= probe.attempts; n++) {
    Failing f;
    init(f);
    f.fail_at = n;
    const Outcome got = run(in, f, false);
    if (got.load != GIMG_OK) {
      EXPECT_EQ(got.load, GIMG_ERR_OOM) << "allocation " << n;
      continue;
    }
    succeeded++;
    EXPECT_EQ(got.doc, clean.doc)
        << "allocation " << n << " of " << probe.attempts
        << " refused: the load succeeded without what the clean one kept";
  }
  std::printf("  %ld allocations, %ld loads succeeded\n", probe.attempts,
      succeeded);
}

TEST(ResultsAreKept, ALoadWhoseDiagnosticsCannotBeRecordedFails) {
  // A codec reporting a recovery ignored the append's result, so a list that
  // could not grow came back without the warning and the load succeeded: the
  // caller asked to be told and was not.
  const Bytes file = png_with_unreadable_description();
  {
    GIMG_Stream * s = nullptr;
    ASSERT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
    GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
    GIMG_Doc * doc = nullptr;
    ASSERT_EQ(gimg_doc_load(s, nullptr, &d, &doc), GIMG_OK) << "control";
    ASSERT_EQ(gimg_test::warning_count(d), 1u)
        << "control: the load reports the unreadable description\n"
        << gimg_test::diag_summary(d);
    gimg_doc_destroy(doc);
    gimg_diagnostics_destroy(&d);
    gimg_stream_destroy(s);
  }
  Failing f;
  init(f);
  f.fail_at = 1;
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  d.allocator = &f.a;
  GIMG_Doc * doc = reinterpret_cast<GIMG_Doc *>(0x1);
  EXPECT_EQ(gimg_doc_load(s, nullptr, &d, &doc), GIMG_ERR_OOM);
  EXPECT_EQ(doc, nullptr);
  EXPECT_EQ(d.count, 0u);
  gimg_diagnostics_destroy(&d);
  gimg_stream_destroy(s);
  EXPECT_EQ(f.outstanding, 0);

  // Without a list there is nothing to lose, and the load succeeds.
  ASSERT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  doc = nullptr;
  EXPECT_EQ(gimg_doc_load(s, nullptr, nullptr, &doc), GIMG_OK);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
}

TEST(ResultsAreKept, ASaveWhoseReportCannotBeRecordedFailsBeforeWriting) {
  // The metadata-loss warnings are appended after the writer has written the
  // file, and an append that failed was ignored: the save succeeded with a
  // short report. Room is made first now, so a list that cannot grow refuses
  // the save before a byte reaches the stream.
  GIMG_Raster * r = nullptr;
  ASSERT_EQ(gimg_raster_create(4, 4, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED,
                nullptr, 0, &r),
      GIMG_OK);
  std::memset(gimg_raster_pixels(r), 0x80, gimg_raster_stride_bytes(r) * 4u);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_from_raster(r, &doc), GIMG_OK);
  gimg_raster_destroy(r);
  GIMG_Meta_Common * mc = nullptr;
  ASSERT_EQ(gimg_doc_ensure_meta_common(doc, &mc), GIMG_OK);
  // BMP has no place for a description, so saving one is a reported loss.
  ASSERT_EQ(gimg_meta_common_set_description(mc, "said, and dropped"), GIMG_OK);

  for (int with_failure = 0; with_failure < 2; with_failure++) {
    Failing f;
    init(f);
    f.fail_at = with_failure ? 1 : -1;
    GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
    d.allocator = &f.a;
    GIMG_Save_Report rep = GIMG_SAVE_REPORT_INIT;
    rep.diagnostics = &d;
    GIMG_Stream * out = nullptr;
    ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
    const GIMG_Result res = gimg_doc_save(doc, out, "bmp", nullptr, &rep);
    const void * data = nullptr;
    size_t size = 0;
    ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &data, &size));
    if (with_failure) {
      EXPECT_EQ(res, GIMG_ERR_OOM);
      EXPECT_EQ(size, 0u) << "a refused save wrote to the stream";
      EXPECT_EQ(d.count, 0u);
    }
    else {
      EXPECT_EQ(res, GIMG_OK) << "control";
      EXPECT_GT(size, 0u);
      EXPECT_EQ(gimg_test::warning_count(d), 1u)
          << "control: the description is reported dropped\n"
          << gimg_test::diag_summary(d);
    }
    gimg_stream_destroy(out);
    gimg_diagnostics_destroy(&d);
    EXPECT_EQ(f.outstanding, 0);
  }
  gimg_doc_destroy(doc);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
