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
 * Exif's ColorSpace tag (Exif 2.32 4.6.6: 1 is sRGB, 0xFFFF uncalibrated)
 * after a caller changes the colour description: every writer that writes an
 * Exif block restates it, and writes a block whose description was not
 * changed as it was.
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
#include <string>
#include <vector>

#include "../../src/codec/jpeg/jpeg_internal.h"
#include "../../src/codec/png/png_internal.h"
#include "../../src/codec/webp/webp_internal.h"

namespace {

using Bytes = std::vector<uint8_t>;

constexpr int kSrgb = 1;
constexpr int kUncalibrated = 0xFFFF;

/** A big-endian TIFF block: IFD0 holds the Exif IFD pointer, the Exif IFD one
 * ColorSpace SHORT. */
Bytes exif(int value) {
  return {'M', 'M', 0, 42, 0, 0, 0, 8,
      // IFD0
      0, 1, 0x87, 0x69, 0, 4, 0, 0, 0, 1, 0, 0, 0, 26, 0, 0, 0, 0,
      // Exif IFD
      0, 1, 0xA0, 0x01, 0, 3, 0, 0, 0, 1, (uint8_t)(value >> 8),
      (uint8_t)value, 0, 0, 0, 0, 0, 0};
}

const Bytes kTag = {0xA0, 0x01, 0, 3, 0, 0, 0, 1};

size_t find_tag(const Bytes & file) {
  for (size_t i = 0; i + kTag.size() + 2 <= file.size(); i++) {
    if (std::equal(kTag.begin(), kTag.end(), file.begin() + (long)i)) {
      return i + kTag.size();
    }
  }
  return 0;
}

/** The ColorSpace a file states, or -1 for none. */
int color_space_of(const Bytes & file) {
  const size_t at = find_tag(file);
  return at ? (file[at] << 8) | file[at + 1] : -1;
}

uint32_t crc32_of(const uint8_t * p, size_t n) {
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; i++) {
    c ^= p[i];
    for (int k = 0; k < 8; k++) {
      c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
  }
  return c ^ 0xFFFFFFFFu;
}

/** Make @p file state ColorSpace @p value, its PNG CRC with it. */
void state_color_space(Bytes & file, int value) {
  const size_t at = find_tag(file);
  ASSERT_NE(at, 0u);
  file[at] = (uint8_t)(value >> 8);
  file[at + 1] = (uint8_t)value;
  for (size_t i = 8; file[0] == 0x89 && i + 12 <= file.size();) {
    const size_t n = ((size_t)file[i] << 24) | ((size_t)file[i + 1] << 16) |
        ((size_t)file[i + 2] << 8) | file[i + 3];
    if (memcmp(&file[i + 4], "eXIf", 4) == 0) {
      const uint32_t c = crc32_of(&file[i + 4], n + 4);
      for (int k = 0; k < 4; k++) {
        file[i + 8 + n + k] = (uint8_t)(c >> (24 - 8 * k));
      }
    }
    i += 12 + n;
  }
}

enum class Colour { kNone, kSrgb, kAdobe };

GCOL_Color_Info described(Colour c) {
  GCOL_Color_Info ci;
  gcol_color_info_default(&ci);
  if (c != Colour::kNone) {
    EXPECT_TRUE(gcol_color_info_set_gamut(&ci,
        c == Colour::kSrgb ? GCOL_PRIMARIES_SRGB : GCOL_PRIMARIES_ADOBE_RGB));
    ci.transfer =
        c == Colour::kSrgb ? GCOL_TRANSFER_SRGB : GCOL_TRANSFER_GAMMA;
    ci.gamma_value = c == Colour::kSrgb ? 0.0 : 2.19921875;
    (void)gcol_transfer_conventions(
        ci.transfer, &ci.reference, &ci.sample_scale, &ci.white_luminance);
  }
  return ci;
}

void attach_exif(GIMG_Doc * doc, const std::string & format, Bytes block) {
  GIMG_Meta_Raw * raw = nullptr;
  ASSERT_EQ(gimg_doc_ensure_meta_raw(doc, &raw), GIMG_OK);
  uint32_t id = GIMG_PNG_eXIf;
  if (format == "jpeg") {
    id = GIMG_JPEG_RAW_APP1_EXIF;
    const Bytes prefix = {'E', 'x', 'i', 'f', 0, 0};
    block.insert(block.begin(), prefix.begin(), prefix.end());
  }
  else if (format == "webp") {
    id = GIMG_WEBP_EXIF;
  }
  ASSERT_EQ(gimg_meta_raw_attach(
                raw, format.c_str(), id, block.data(), block.size()),
      GIMG_OK);
}

struct Saved {
  Bytes file;
  std::vector<std::string> said;
};

Saved save(const GIMG_Doc * doc, const std::string & format,
    GIMG_Meta_Policy policy = GIMG_META_PRESERVE_ALL) {
  Saved out;
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&s), GIMG_OK);
  GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
  o.metadata_policy = policy;
  GIMG_Save_Report report;
  gimg_save_report_default(&report);
  GIMG_Diagnostics d;
  gimg_diagnostics_default(&d);
  report.diagnostics = &d;
  EXPECT_EQ(gimg_doc_save(doc, s, format.c_str(), &o, &report), GIMG_OK);
  const void * p = nullptr;
  size_t n = 0;
  EXPECT_EQ(gimg_stream_output_buffer(s, &p, &n), GIMG_OK);
  out.file.assign((const uint8_t *)p, (const uint8_t *)p + n);
  for (size_t i = 0; i < d.count; i++) {
    out.said.push_back(d.items[i].recommended_action);
  }
  gimg_diagnostics_destroy(&d);
  gimg_stream_destroy(s);
  return out;
}

GIMG_Raster * grey_raster(const GCOL_Color_Info & ci) {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create(
                8, 8, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0, &r),
      GIMG_OK);
  memset(gimg_raster_pixels(r), 0xFF, gimg_raster_stride_bytes(r) * 8u);
  EXPECT_EQ(gimg_raster_set_color_info(r, &ci), GIMG_OK);
  return r;
}

/** A file of @p format stating the colour @p has and ColorSpace @p value. */
Bytes file_with(const std::string & format, Colour has, int value,
    size_t frames = 1) {
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_create(&doc), GIMG_OK);
  if (frames > 1) {
    EXPECT_EQ(gimg_doc_set_item_count(doc, frames), GIMG_OK);
  }
  for (size_t i = 0; i < frames; i++) {
    EXPECT_EQ(gimg_item_set_raster(
                  gimg_doc_item(doc, i), grey_raster(described(has))),
        GIMG_OK);
  }
  attach_exif(doc, format, exif(value));
  Bytes file = save(doc, format).file;
  gimg_doc_destroy(doc);
  state_color_space(file, value);
  return file;
}

struct Loaded {
  GIMG_Doc * doc = nullptr;
  GIMG_Stream * stream = nullptr;
  explicit Loaded(const Bytes & file) {
    EXPECT_EQ(
        gimg_stream_create_memory(file.data(), file.size(), &stream), GIMG_OK);
    EXPECT_EQ(gimg_doc_load(stream, nullptr, nullptr, &doc), GIMG_OK);
    for (size_t i = 0; i < gimg_doc_item_count(doc); i++) {
      EXPECT_EQ(gimg_item_ensure_decoded(gimg_doc_item(doc, i), nullptr),
          GIMG_OK);
    }
  }
  ~Loaded() {
    gimg_doc_destroy(doc);
    gimg_stream_destroy(stream);
  }
  void describe(const GCOL_Color_Info & ci) {
    ASSERT_EQ(gimg_raster_set_color_info(
                  gimg_item_raster(gimg_doc_item(doc, 0)), &ci),
        GIMG_OK);
  }
};

const char * const kFormats[] = {"png", "jpeg", "webp"};
const GIMG_Meta_Policy kExifPolicies[] = {GIMG_META_PRESERVE_ALL,
    GIMG_META_STRIP_GPS, GIMG_META_NORMALIZE_EXIF, GIMG_META_KEEP_RAW_ONLY};

/** Whether a save under @p policy writes Exif at all: a PNG's raw-only save
 * leaves eXIf out. */
bool writes_exif(const std::string & format, GIMG_Meta_Policy policy) {
  return format != "png" || policy != GIMG_META_KEEP_RAW_ONLY;
}

} // namespace

TEST(ExifColorSpace, AnUnchangedDescriptionKeepsWhatTheBlockSays) {
  // Each file's tag contradicts its colour, as cameras' do: not the save's to
  // correct while the caller has changed nothing.
  for (const char * format : kFormats) {
    for (const auto & c : {std::pair<Colour, int>{Colour::kSrgb, kUncalibrated},
             {Colour::kAdobe, kSrgb}, {Colour::kNone, kSrgb},
             {Colour::kNone, 2}}) {
      SCOPED_TRACE(std::string(format) + " " + std::to_string(c.second));
      const Bytes file = file_with(format, c.first, c.second);
      Loaded l(file);
      EXPECT_EQ(color_space_of(save(l.doc, format).file), c.second);
      // The same description set again.
      const GCOL_Color_Info same = *gimg_raster_color_info_const(
          gimg_item_raster(gimg_doc_item(l.doc, 0)));
      GCOL_Color_Info copy = same;
      Bytes profile;
      if (same.icc_bytes) {
        profile.assign((const uint8_t *)same.icc_bytes,
            (const uint8_t *)same.icc_bytes + same.icc_size);
        copy.icc_bytes = profile.data();
      }
      l.describe(copy);
      for (GIMG_Meta_Policy p : kExifPolicies) {
        EXPECT_EQ(color_space_of(save(l.doc, format, p).file),
            writes_exif(format, p) ? c.second : -1);
      }
    }
  }
}

TEST(ExifColorSpace, AChangedDescriptionRestatesIt) {
  struct Case {
    Colour has;
    int value;
    Colour set;
    int want;
  };
  const Case cases[] = {
      {Colour::kSrgb, kSrgb, Colour::kAdobe, kUncalibrated},
      {Colour::kSrgb, kSrgb, Colour::kNone, kUncalibrated},
      {Colour::kAdobe, kUncalibrated, Colour::kSrgb, kSrgb},
      {Colour::kNone, kUncalibrated, Colour::kSrgb, kSrgb},
      {Colour::kNone, kSrgb, Colour::kAdobe, kUncalibrated},
      // A value Exif does not define is not true of anything.
      {Colour::kNone, 2, Colour::kAdobe, kUncalibrated},
      // Already true of the new description.
      {Colour::kSrgb, kUncalibrated, Colour::kAdobe, kUncalibrated},
  };
  for (const char * format : kFormats) {
    for (const Case & c : cases) {
      for (GIMG_Meta_Policy p : kExifPolicies) {
        SCOPED_TRACE(std::string(format) + " " + std::to_string((int)c.has) +
            "->" + std::to_string((int)c.set) + " policy " +
            std::to_string((int)p));
        Loaded l(file_with(format, c.has, c.value));
        l.describe(described(c.set));
        const Saved s = save(l.doc, format, p);
        EXPECT_EQ(
            color_space_of(s.file), writes_exif(format, p) ? c.want : -1);
        for (const std::string & m : s.said) {
          EXPECT_EQ(m.find("ColorSpace"), std::string::npos) << m;
        }
        // And the file loads.
        Loaded again(s.file);
      }
    }
  }
}

TEST(ExifColorSpace, AnAnimationsDescriptionIsItsFirstFrames) {
  for (const char * format : {"png", "webp"}) {
    SCOPED_TRACE(format);
    const Bytes file = file_with(format, Colour::kSrgb, kSrgb, 2);
    Loaded kept(file);
    EXPECT_EQ(color_space_of(save(kept.doc, format).file), kSrgb);
    Loaded l(file);
    l.describe(described(Colour::kAdobe));
    EXPECT_EQ(color_space_of(save(l.doc, format).file), kUncalibrated);
  }
}

TEST(ExifColorSpace, ABuiltDocumentThatStatesNothingIsLeftAlone) {
  for (const char * format : kFormats) {
    SCOPED_TRACE(format);
    for (const auto & c : {std::pair<Colour, int>{Colour::kNone, kSrgb},
             {Colour::kSrgb, kSrgb}, {Colour::kAdobe, kUncalibrated}}) {
      GIMG_Doc * doc = nullptr;
      ASSERT_EQ(gimg_doc_create(&doc), GIMG_OK);
      ASSERT_EQ(gimg_item_set_raster(
                    gimg_doc_item(doc, 0), grey_raster(described(c.first))),
          GIMG_OK);
      // Attached saying 1: what a built raster states is made true of it.
      attach_exif(doc, format, exif(kSrgb));
      EXPECT_EQ(color_space_of(save(doc, format).file), c.second);
      gimg_doc_destroy(doc);
    }
  }
}

TEST(ExifColorSpace, ABlockThatCannotBeReadIsReported) {
  for (const char * format : kFormats) {
    SCOPED_TRACE(format);
    Bytes file = file_with(format, Colour::kNone, kSrgb);
    // The Exif IFD pointer, past the block.
    const size_t at = find_tag(file);
    ASSERT_NE(at, 0u);
    // The pointer's value is 18 bytes ahead of the tag's entry.
    const size_t pointer = at - kTag.size() - 2 - 4 - 4;
    ASSERT_EQ(file[pointer + 3], 26);
    file[pointer + 2] = 0x40;
    if (file[0] == 0x89) {
      state_color_space(file, kSrgb);
      if (file[pointer + 2] != 0x40) {
        FAIL();
      }
    }
    Loaded l(file);
    const Saved same = save(l.doc, format, GIMG_META_PRESERVE_ALL);
    for (const std::string & m : same.said) {
      EXPECT_EQ(m.find("ColorSpace"), std::string::npos) << m;
    }
    l.describe(described(Colour::kAdobe));
    const Saved s = save(l.doc, format, GIMG_META_PRESERVE_ALL);
    bool said = false;
    for (const std::string & m : s.said) {
      said = said || m.find("Exif ColorSpace not updated") != std::string::npos;
    }
    EXPECT_TRUE(said);
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
