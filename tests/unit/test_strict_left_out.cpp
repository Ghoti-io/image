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
 * Running out of memory is not corruption, under strict as anywhere else.
 *
 * A lenient load or decode that cannot get the memory for an optional part -
 * a JPEG's thumbnail, a PNG's iCCP profile - goes on without it and says so.
 * Under strict that drop used to be refused as GIMG_ERR_CORRUPT, the code for
 * damage in the file, so a caller told a good file was bad, and that more
 * memory would not help. It is GIMG_ERR_OOM now, as any other allocation a
 * strict call cannot make is.
 *
 * Each sweep fails every allocation of a clean strict call in turn and holds
 * it to one rule: a strict call on a file that passes strict comes back
 * GIMG_OK or GIMG_ERR_OOM, never GIMG_ERR_CORRUPT. And each requires that the
 * case it is about was reached: some allocation whose failure a lenient call
 * survives by dropping the part, with the memory sentence, and whose failure
 * the strict call answers with GIMG_ERR_OOM.
 */

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <iterator>
#include <string>
#include <vector>

#include "../../src/codec/codec_internal.h"
#include "../failing_allocator.h"
#include "../thumbnail_files.h"

namespace {

using Bytes = std::vector<uint8_t>;
using gimg_test::Failing;

const char * const thumbnail_memory =
    "an embedded thumbnail was dropped: the memory to hold it was refused";
const char * const iccp_memory =
    "no memory to inflate the iCCP profile into; the image is left without a "
    "colour description";

struct Outcome {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  size_t items = 0;
  bool untagged = false;
  std::vector<std::string> said;
};

bool says(const Outcome & o, const char * what) {
  for (const std::string & s : o.said) {
    if (s == what) {
      return true;
    }
  }
  return false;
}

/**
 * Load @p file (and, with @p decode, decode its first item) with the
 * codec's allocator swapped for @p f, strictly or not.
 */
Outcome run(const char * codec_name, const Bytes & file, Failing & f,
    bool strict, bool decode) {
  Outcome o;
  GIMG_Codec * codec = gimg_codec_by_name(codec_name);
  EXPECT_NE(codec, nullptr);
  const GIMG_Allocator * saved = codec->allocator;
  codec->allocator = &f.a;
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Load_Options lo = GIMG_LOAD_OPTIONS_INIT;
  lo.strict = strict ? 1u : 0u;
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  GIMG_Doc * doc = nullptr;
  o.result = gimg_doc_load(s, &lo, &d, &doc);
  if (o.result == GIMG_OK) {
    o.items = gimg_doc_item_count(doc);
    if (decode) {
      GIMG_Decode_Options dopt = GIMG_DECODE_OPTIONS_INIT;
      dopt.strict = strict ? 1u : 0u;
      dopt.diagnostics = &d;
      GIMG_Raster * r = nullptr;
      o.result = gimg_item_decode(gimg_doc_item(doc, 0), &dopt, &r);
      if (r) {
        o.untagged = gimg_raster_color_info_const(r)->icc_size == 0u;
      }
      gimg_raster_destroy(r);
    }
  }
  for (size_t i = 0; i < d.count; i++) {
    o.said.push_back(
        d.items[i].recommended_action ? d.items[i].recommended_action : "");
  }
  gimg_diagnostics_destroy(&d);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
  codec->allocator = saved;
  return o;
}

/** What one sweep saw. */
struct Swept {
  long injected = 0;
  long dropped_for_memory = 0; ///< Lenient survived by dropping the part.
};

/**
 * Fail each allocation of a clean strict call on @p file in turn. A strict
 * call must never say GIMG_ERR_CORRUPT; where the lenient call at the same
 * allocation dropped the part with @p sentence, the strict one must say
 * GIMG_ERR_OOM. A @p damaged file is refused by a strict call as
 * GIMG_ERR_CORRUPT with nothing refused, which it may still say then; never
 * where the lenient call dropped the part for memory.
 */
Swept sweep(const std::string & name, const char * codec, const Bytes & file,
    bool decode, const char * sentence, bool damaged = false) {
  Swept out;
  Failing probe;
  init(probe);
  const Outcome clean = run(codec, file, probe, true, decode);
  if (damaged) {
    EXPECT_EQ(clean.result, GIMG_ERR_CORRUPT) << name << ": damaged";
  }
  else {
    EXPECT_EQ(clean.result, GIMG_OK) << name << ": passes strict";
    EXPECT_TRUE(clean.said.empty()) << name;
  }
  for (long n = 1; n <= probe.attempts; n++) {
    Failing fs;
    init(fs);
    fs.fail_at = n;
    const Outcome strict = run(codec, file, fs, true, decode);
    Failing fl;
    init(fl);
    fl.fail_at = n;
    const Outcome lenient = run(codec, file, fl, false, decode);
    out.injected++;
    if (!damaged) {
      EXPECT_NE(strict.result, GIMG_ERR_CORRUPT)
          << name << ": allocation " << n << " of " << probe.attempts
          << " refused made the strict call say the file is corrupt";
    }
    EXPECT_TRUE(strict.result == GIMG_OK || strict.result == GIMG_ERR_OOM ||
        (damaged && strict.result == GIMG_ERR_CORRUPT))
        << name << ": allocation " << n << ": " << (int)strict.result;
    if (lenient.result == GIMG_OK && says(lenient, sentence)) {
      out.dropped_for_memory++;
      EXPECT_EQ(strict.result, GIMG_ERR_OOM)
          << name << ": allocation " << n
          << ": the lenient call dropped the part for memory";
      EXPECT_TRUE(says(strict, sentence)) << name << ": " << n;
    }
  }
  return out;
}

Bytes read_file(const std::string & path) {
  std::ifstream f(path, std::ios::binary);
  EXPECT_TRUE(f.good()) << path;
  return Bytes(std::istreambuf_iterator<char>(f), {});
}

} // namespace

TEST(StrictLeftOut, AJpegThumbnailDroppedForMemoryIsOomUnderStrict) {
  long total = 0;
  for (const gimg_test::Thumbnail_file & f : gimg_test::thumbnail_files(true)) {
    const Swept s =
        sweep(f.name, "jpeg", f.bytes, false, thumbnail_memory, f.damaged);
    std::printf("  %s: %ld allocations refused, %ld dropped the thumbnail\n",
        f.name.c_str(), s.injected, s.dropped_for_memory);
    // Every form has an allocation of its own whose refusal drops it, so a
    // form whose sweep saw none could not have seen what it is here for.
    EXPECT_GE(s.dropped_for_memory, 1) << f.name;
    total += s.dropped_for_memory;
  }
  EXPECT_GE(total, 6);
}

TEST(StrictLeftOut, APngProfileWithNoMemoryToInflateIntoIsOomUnderStrict) {
  const Bytes file =
      read_file(std::string(GIMG_TEST_DATA_PNG) + "/png_icc_adobergb.png");
  ASSERT_FALSE(file.empty());
  const Swept s = sweep("png iCCP", "png", file, true, iccp_memory);
  std::printf("  png iCCP: %ld allocations refused, %ld dropped the profile\n",
      s.injected, s.dropped_for_memory);
  EXPECT_GE(s.dropped_for_memory, 1);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
