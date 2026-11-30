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
 * What the TIFF writer keeps of the profile and the resolution under each
 * metadata policy, read from the file's own directory.
 *
 * GIMG_META_DROP_ALL used to drop everything from a TIFF but the ICC profile
 * and the DPI, which went out under every policy - so the one writer whose
 * DROP_ALL output still said what device and what size the picture came from
 * was TIFF, while BMP and PNG left both out.  Now the two policies that drop
 * them in BMP and PNG (DROP_ALL, KEEP_RAW_ONLY) drop them here too.
 *
 * Baseline TIFF requires XResolution, YResolution and ResolutionUnit, so a
 * page with no resolution to state is written with 1/1 and ResolutionUnit 1
 * ("no absolute unit"), which says nothing.  Before, those tags were left out,
 * which libtiff tolerates and the specification does not.
 */

#include <cstdint>
#include <cstring>
#include <ghoti.io/color/color.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <vector>

#include "tiff_walk.h"

namespace {

using Bytes = std::vector<uint8_t>;

constexpr uint16_t TAG_X_RES = 282;
constexpr uint16_t TAG_Y_RES = 283;
constexpr uint16_t TAG_RES_UNIT = 296;
constexpr uint16_t TAG_ICC = 34675;

Bytes profile_bytes() {
  Bytes p(128, 0);
  p[3] = 128;
  std::memcpy(p.data() + 36, "acsp", 4);
  for (size_t i = 40; i < p.size(); i++) {
    p[i] = static_cast<uint8_t>((i * 5u) & 0xFFu);
  }
  return p;
}

/** A 6x4 RGB page with a profile, and @p dpi when it is not zero. */
GIMG_Doc * make_doc(uint32_t dpi_x, uint32_t dpi_y, size_t pages = 1) {
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_create(&doc), GIMG_OK);
  EXPECT_EQ(gimg_doc_set_item_count(doc, pages), GIMG_OK);
  const Bytes prof = profile_bytes();
  for (size_t i = 0; i < pages; i++) {
    GIMG_Raster * r = nullptr;
    EXPECT_EQ(gimg_raster_create(
                  6, 4, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0, &r),
        GIMG_OK);
    std::memset(gimg_raster_pixels(r), 0x5A, gimg_raster_stride_bytes(r) * 4u);
    GCOL_Color_Info ci;
    gcol_color_info_default(&ci);
    ci.icc_bytes = prof.data();
    ci.icc_size = prof.size();
    EXPECT_EQ(gimg_raster_set_color_info(r, &ci), GIMG_OK);
    EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, i), r));
  }
  if (dpi_x != 0) {
    GIMG_Meta_Common * common = nullptr;
    EXPECT_EQ(gimg_doc_ensure_meta_common(doc, &common), GIMG_OK);
    EXPECT_EQ(GIMG_OK, gimg_meta_common_set_dpi(common, dpi_x, dpi_y));
  }
  return doc;
}

Bytes save(const GIMG_Doc * doc, GIMG_Meta_Policy policy, bool be = false,
    uint8_t bigtiff = 0) {
  GIMG_Save_Options opts;
  gimg_save_options_default(&opts);
  opts.metadata_policy = policy;
  opts.tiff_big_endian = be ? 1u : 0u;
  opts.tiff_bigtiff = bigtiff;
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  EXPECT_EQ(gimg_doc_save(doc, out, "tiff", &opts, nullptr), GIMG_OK);
  const void * p = nullptr;
  size_t n = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &p, &n));
  Bytes b(static_cast<const uint8_t *>(p), static_cast<const uint8_t *>(p) + n);
  gimg_stream_destroy(out);
  return b;
}

/** What the library reads back: whether a profile and a DPI arrived. */
void reload(const Bytes & file, bool & icc, uint32_t & x, uint32_t & y) {
  icc = false;
  x = y = 0;
  GIMG_Stream * in = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(file.data(), file.size(), &in), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(in, nullptr, nullptr, &doc), GIMG_OK);
  GIMG_Raster * r = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &r), GIMG_OK);
  const GCOL_Color_Info * ci = gimg_raster_color_info_const(r);
  icc = ci && ci->icc_bytes && ci->icc_size > 0;
  gimg_raster_destroy(r);
  if (GIMG_Meta_Common * c = gimg_doc_meta_common(doc)) {
    ASSERT_EQ(GIMG_OK, gimg_meta_common_dpi(c, &x, &y));
  }
  gimg_doc_destroy(doc);
  gimg_stream_destroy(in);
}

struct Case {
  GIMG_Meta_Policy policy;
  const char * name;
  bool keeps; ///< Whether the profile and the resolution go out.
};

const Case cases[] = {
    {GIMG_META_PRESERVE_ALL, "PRESERVE_ALL", true},
    {GIMG_META_DROP_ALL, "DROP_ALL", false},
    {GIMG_META_STRIP_GPS, "STRIP_GPS", true},
    {GIMG_META_NORMALIZE_EXIF, "NORMALIZE_EXIF", true},
    {GIMG_META_KEEP_RAW_ONLY, "KEEP_RAW_ONLY", false},
    {GIMG_META_KEEP_COMMON_ONLY, "KEEP_COMMON_ONLY", true},
};

TEST(TiffSavePolicy, TheProfileAndTheResolutionFollowThePolicy) {
  GIMG_Doc * doc = make_doc(300, 150, 2);
  for (const Case & c : cases) {
    for (int form = 0; form < 3; form++) {
      SCOPED_TRACE(std::string(c.name) + " form " + std::to_string(form));
      const Bytes file = save(doc, c.policy, form == 1,
          form == 2 ? GIMG_TIFF_BIG_FORCE : 0);
      const tiff_walk::File t = tiff_walk::walk(file);
      ASSERT_TRUE(t.ok);
      ASSERT_EQ(t.pages.size(), 2u);
      for (const tiff_walk::Page & p : t.pages) {
        const tiff_walk::Directory & d = p.dir;
        EXPECT_EQ(d.has(TAG_ICC), c.keeps);
        // The three baseline tags are there under every policy.
        ASSERT_TRUE(d.has(TAG_X_RES));
        ASSERT_TRUE(d.has(TAG_Y_RES));
        ASSERT_TRUE(d.has(TAG_RES_UNIT));
        if (c.keeps) {
          EXPECT_EQ(d.value(TAG_RES_UNIT), 2u);
          EXPECT_EQ(d.value(TAG_X_RES, 0), 300u);
          EXPECT_EQ(d.value(TAG_X_RES, 1), 1u);
          EXPECT_EQ(d.value(TAG_Y_RES, 0), 150u);
          EXPECT_EQ(d.value(TAG_Y_RES, 1), 1u);
        }
        else {
          EXPECT_EQ(d.value(TAG_RES_UNIT), 1u);
          EXPECT_EQ(d.value(TAG_X_RES, 0), 1u);
          EXPECT_EQ(d.value(TAG_X_RES, 1), 1u);
          EXPECT_EQ(d.value(TAG_Y_RES, 0), 1u);
          EXPECT_EQ(d.value(TAG_Y_RES, 1), 1u);
        }
      }
      bool icc = false;
      uint32_t x = 0, y = 0;
      reload(file, icc, x, y);
      EXPECT_EQ(icc, c.keeps);
      EXPECT_EQ(x, c.keeps ? 300u : 0u);
      EXPECT_EQ(y, c.keeps ? 150u : 0u);
    }
  }
  gimg_doc_destroy(doc);
}

TEST(TiffSavePolicy, APageWithNoResolutionStillCarriesTheBaselineTags) {
  GIMG_Doc * doc = make_doc(0, 0);
  for (const Case & c : cases) {
    SCOPED_TRACE(c.name);
    const tiff_walk::File t = tiff_walk::walk(save(doc, c.policy));
    ASSERT_TRUE(t.ok);
    ASSERT_EQ(t.pages.size(), 1u);
    const tiff_walk::Directory & d = t.pages[0].dir;
    EXPECT_EQ(d.value(TAG_RES_UNIT), 1u);
    EXPECT_EQ(d.value(TAG_X_RES, 0), 1u);
    EXPECT_EQ(d.value(TAG_X_RES, 1), 1u);
    EXPECT_EQ(d.value(TAG_Y_RES, 0), 1u);
    EXPECT_EQ(d.value(TAG_Y_RES, 1), 1u);
    EXPECT_EQ(d.has(TAG_ICC), c.keeps);
    // Still sorted: the entries the writer adds keep ascending tag order.
    for (size_t i = 1; i < d.order.size(); i++) {
      EXPECT_LT(d.order[i - 1], d.order[i]);
    }
  }
  // A unit-less 1/1 does not come back as a resolution.
  bool icc = false;
  uint32_t x = 0, y = 0;
  reload(save(doc, GIMG_META_PRESERVE_ALL), icc, x, y);
  EXPECT_EQ(x, 0u);
  EXPECT_EQ(y, 0u);
  gimg_doc_destroy(doc);
}

} // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
