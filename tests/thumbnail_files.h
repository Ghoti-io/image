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
 * A JPEG file holding each form of thumbnail the loader reads: an Exif IFD1
 * thumbnail stored uncompressed (Compression 1), as TIFF TechNote 2 JPEG
 * (Compression 7) in one strip and split across two, and, when asked for, as
 * JPEG (Compression 6); a JFIF APP0
 * one (JFIF 1.02: 24-bit RGB after the fixed fields); and the JFXX
 * extension's 1-byte-per-pixel and 3-byte-per-pixel forms (0x11 and 0x13).
 * Each is built through the library's own writer but the TechNote 2 ones,
 * which the writer does not make (Exif 2.3 does not define Compression 7 for
 * IFD1) and which is put into a written file's Exif by hand; each is checked
 * to load with its thumbnail, so a test over them has a thumbnail to lose.
 * The TechNote 2 ones are damage for that reason (Thumbnail_file.damaged): a
 * lenient load reads it and says so, and a strict one refuses it.
 *
 * Shared by the allocation-failure sweeps, which need the forms the fixture
 * tree has no file of.
 */

#ifndef GHOTI_IO_GIMG_TESTS_THUMBNAIL_FILES_H
#define GHOTI_IO_GIMG_TESTS_THUMBNAIL_FILES_H

#include <cstdint>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <string>
#include <vector>

#include "../src/codec/jpeg/jpeg_internal.h"
#include "save_cases.h"

namespace gimg_test {

/** One built file. */
struct Thumbnail_file {
  std::string name;
  std::vector<uint8_t> bytes;
  /** The file is damaged by its specification's reading - the TechNote 2
   * form, which Exif 2.3 does not define for IFD1 - so a strict load
   * refuses it as GIMG_ERR_CORRUPT and a lenient one says so (since
   * 2026-11-30). */
  bool damaged = false;
};

/** @p doc saved as a JPEG with @p options, as the bytes of a file. */
inline std::vector<uint8_t> jpeg_file_bytes(
    const GIMG_Doc * doc, const GIMG_Save_Options & options) {
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  EXPECT_EQ(gimg_doc_save(doc, out, "jpeg", &options, nullptr), GIMG_OK);
  const void * data = nullptr;
  size_t size = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &data, &size));
  std::vector<uint8_t> b(static_cast<const uint8_t *>(data),
      static_cast<const uint8_t *>(data) + size);
  gimg_stream_destroy(out);
  return b;
}

/** A 16 x 12 picture, and a document holding it. */
inline GIMG_Doc * thumbnail_picture_doc() {
  GIMG_Raster * r = make_raster(GIMG_PIXEL_RGBA8, 16, 12, 0u);
  EXPECT_NE(r, nullptr);
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_from_raster(r, &doc), GIMG_OK);
  gimg_raster_destroy(r);
  return doc;
}

/**
 * One file of each form; with @p with_compressed the Compression 6 Exif one
 * too (the fixture tree has that form, so a sweep over the tree may leave it
 * out).
 */
inline std::vector<Thumbnail_file> thumbnail_files(bool with_compressed) {
  std::vector<Thumbnail_file> out;
  struct Exif_form {
    const char * name;
    uint8_t format;
  };
  std::vector<Exif_form> exif_forms = {
      {"exif thumbnail, uncompressed", GIMG_EXIF_THUMB_FORMAT_UNCOMPRESSED},
  };
  if (with_compressed) {
    exif_forms.push_back({"exif thumbnail, jpeg", GIMG_EXIF_THUMB_FORMAT_JPEG});
  }
  for (const Exif_form & f : exif_forms) {
    GIMG_Doc * doc = thumbnail_picture_doc();
    attach_exif(doc);
    GIMG_Raster * t = make_raster(GIMG_PIXEL_RGBA8, 8, 6, 0u);
    EXPECT_EQ(gimg_doc_set_item_count(doc, 2), GIMG_OK);
    EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, 1), t));
    EXPECT_EQ(GIMG_OK,
        gimg_item_set_role(gimg_doc_item(doc, 1), GIMG_ITEM_THUMBNAIL, 0));
    GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
    o.exif_thumbnail_format = f.format;
    out.push_back({f.name, jpeg_file_bytes(doc, o)});
    gimg_doc_destroy(doc);
  }
  {
    // TIFF TechNote 2: an 8 x 6 JPEG as the one strip of a Compression 7
    // IFD1 (the shape the writer made until 2026-11-30), in the Exif of a
    // file written without a thumbnail.
    GIMG_Doc * thumb = nullptr;
    GIMG_Raster * t = make_raster(GIMG_PIXEL_RGBA8, 8, 6, 0u);
    EXPECT_EQ(gimg_doc_from_raster(t, &thumb), GIMG_OK);
    gimg_raster_destroy(t);
    GIMG_Save_Options plain = GIMG_SAVE_OPTIONS_INIT;
    plain.metadata_policy = GIMG_META_DROP_ALL;
    const std::vector<uint8_t> strip = jpeg_file_bytes(thumb, plain);
    gimg_doc_destroy(thumb);
    GIMG_Doc * doc = thumbnail_picture_doc();
    attach_exif(doc);
    const GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
    std::vector<uint8_t> file = jpeg_file_bytes(doc, o);
    gimg_doc_destroy(doc);
    EXPECT_TRUE(exif_test::replace_jpeg_exif(
        file, exif_test::make_exif_with_tiff_jpeg_thumbnail({}, strip)));
    out.push_back({"exif thumbnail, technote 2", file, true});
  }
  {
    // TechNote 2 split across strips: an 8 x 32 picture in two strips of
    // 16 rows, each its own JPEG stream.
    std::vector<std::vector<uint8_t>> strips;
    for (uint32_t k = 0; k < 2; k++) {
      GIMG_Doc * thumb = nullptr;
      GIMG_Raster * t = make_raster(GIMG_PIXEL_RGBA8, 8, 16, 0u);
      EXPECT_EQ(gimg_doc_from_raster(t, &thumb), GIMG_OK);
      gimg_raster_destroy(t);
      GIMG_Save_Options plain = GIMG_SAVE_OPTIONS_INIT;
      plain.metadata_policy = GIMG_META_DROP_ALL;
      strips.push_back(jpeg_file_bytes(thumb, plain));
      gimg_doc_destroy(thumb);
    }
    GIMG_Doc * doc = thumbnail_picture_doc();
    attach_exif(doc);
    const GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
    std::vector<uint8_t> file = jpeg_file_bytes(doc, o);
    gimg_doc_destroy(doc);
    EXPECT_TRUE(exif_test::replace_jpeg_exif(file,
        exif_test::make_exif_with_tiff_jpeg_strips({}, strips, 8, 32, 16)));
    out.push_back({"exif thumbnail, technote 2 in strips", file, true});
  }
  // APP0 segments as they arrive in a file: kept whole by the writer.
  std::vector<uint8_t> jfif = {'J', 'F', 'I', 'F', 0, 1, 2, 0, 0, 1, 0, 1, 2, 2};
  for (int i = 0; i < 2 * 2 * 3; i++) {
    jfif.push_back((uint8_t)(i * 21 + 7));
  }
  std::vector<uint8_t> jfxx_rgb = {'J', 'F', 'X', 'X', 0, 0x13, 2, 2};
  for (int i = 0; i < 2 * 2 * 3; i++) {
    jfxx_rgb.push_back((uint8_t)(i * 17 + 3));
  }
  std::vector<uint8_t> jfxx_pal = {'J', 'F', 'X', 'X', 0, 0x11, 2, 2};
  for (int i = 0; i < 256 * 3; i++) {
    jfxx_pal.push_back((uint8_t)(i * 7));
  }
  for (int i : {0, 5, 9, 200}) {
    jfxx_pal.push_back((uint8_t)i);
  }
  std::vector<uint8_t> plain_jfif = {
      'J', 'F', 'I', 'F', 0, 1, 2, 0, 0, 1, 0, 1, 0, 0};
  const struct {
    const char * name;
    const std::vector<uint8_t> * app0;
    const std::vector<uint8_t> * jfxx;
  } app0_forms[] = {
      {"jfif thumbnail", &jfif, nullptr},
      {"jfxx thumbnail, 3 bytes a pixel", &plain_jfif, &jfxx_rgb},
      {"jfxx thumbnail, 1 byte a pixel", &plain_jfif, &jfxx_pal},
  };
  for (const auto & f : app0_forms) {
    GIMG_Doc * doc = thumbnail_picture_doc();
    GIMG_Meta_Raw * raw = nullptr;
    EXPECT_EQ(gimg_doc_ensure_meta_raw(doc, &raw), GIMG_OK);
    EXPECT_EQ(gimg_meta_raw_attach(raw, "jpeg", GIMG_JPEG_RAW_APP0,
                  f.app0->data(), f.app0->size()),
        GIMG_OK);
    if (f.jfxx) {
      EXPECT_EQ(gimg_meta_raw_attach(raw, "jpeg", GIMG_JPEG_RAW_APP0_JFXX,
                    f.jfxx->data(), f.jfxx->size()),
          GIMG_OK);
    }
    GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
    out.push_back({f.name, jpeg_file_bytes(doc, o)});
    gimg_doc_destroy(doc);
  }
  // Each must come back with its thumbnail, or a test over it has nothing of
  // it to lose.
  for (const Thumbnail_file & f : out) {
    GIMG_Stream * s = nullptr;
    EXPECT_EQ(gimg_stream_create_memory(f.bytes.data(), f.bytes.size(), &s),
        GIMG_OK);
    GIMG_Doc * doc = nullptr;
    EXPECT_EQ(gimg_doc_load(s, nullptr, nullptr, &doc), GIMG_OK) << f.name;
    EXPECT_EQ(gimg_doc_item_count(doc), 2u)
        << f.name << ": the file does not load with its thumbnail";
    gimg_doc_destroy(doc);
    gimg_stream_destroy(s);
  }
  return out;
}

} // namespace gimg_test

#endif
