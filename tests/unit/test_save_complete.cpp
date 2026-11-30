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
 * A save that returns GIMG_OK wrote exactly the file it writes when nothing
 * fails.
 *
 * The JPEG writer copied each preserved segment - COM, JFXX, APP1 Exif and
 * XMP, APP2 profile chunks, APP13, APP14, the APPn it did not know - into a
 * buffer first, and when the buffer could not be had it wrote nothing and went
 * on; it built the Exif thumbnail the same way, falling back to the Exif
 * without it, and to an Exif with none of the file's own tags when the copy
 * of those failed. The PNG writer left out an iCCP chunk, a tEXt Description
 * or an eXIf for the same reason, and WebP fell back from a compressed alpha
 * plane to a raw one. The TIFF writer left out the XMP packet when its copy
 * could not be had, which the sweep did not see while no configuration gave a
 * TIFF one; a configuration of three pages, one with metadata of its own,
 * sweeps the copies a page's own metadata adds. Each was a file that decodes, written in place of the one asked
 * for, with GIMG_OK.
 *
 * The sweep fails every allocation each writer configuration makes, one at a
 * time, and holds every save that still succeeds to the bytes and the report
 * of the save in which nothing failed. Refusing is always allowed; changing
 * the file is not, whether the difference is data left out or the same
 * picture spelt another way: the same document saved twice is the same file,
 * whatever the allocator did, or no output can be compared with an earlier
 * one.
 */

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ghoti.io/color/color.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <string>
#include <vector>

#include "../../src/codec/codec_internal.h"
#include "../failing_allocator.h"
#include "../save_cases.h"
#include "../sweep_summary.h"

namespace {

using Bytes = std::vector<uint8_t>;
using gimg_test::Failing;
using gimg_test::init;
using gimg_test::SaveCase;

struct Saved {
  GIMG_Result r = GIMG_ERR_INTERNAL;
  Bytes file;
  std::string report;
  size_t bytes_written = 0;
};

/** Save through @p codec_name with its allocator swapped for @p f; the
 * report's list is on the default allocator. */
Saved save(const char * codec_name, const GIMG_Doc * doc,
    const GIMG_Save_Options * options, Failing & f) {
  Saved s;
  GIMG_Codec * codec = gimg_codec_by_name(codec_name);
  if (!codec) {
    s.r = GIMG_ERR_UNSUPPORTED;
    return s;
  }
  const GIMG_Allocator * saved = codec->allocator;
  codec->allocator = &f.a;
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  GIMG_Save_Report rep = GIMG_SAVE_REPORT_INIT;
  rep.diagnostics = &d;
  s.r = gimg_doc_save(doc, out, codec_name, options, &rep);
  const void * data = nullptr;
  size_t size = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &data, &size));
  s.file.assign(static_cast<const uint8_t *>(data),
      static_cast<const uint8_t *>(data) + size);
  s.report = gimg_test::diag_summary(d);
  s.bytes_written = rep.bytes_written;
  gimg_diagnostics_destroy(&d);
  gimg_stream_destroy(out);
  codec->allocator = saved;
  return s;
}

/** A profile as a file carries one: the bytes of a fixture's iCCP. */
Bytes a_real_profile() {
  Bytes png;
  const std::string path =
      std::string(GIMG_TEST_DATA_PNG) + "/png_icc_adobergb.png";
  FILE * fp = fopen(path.c_str(), "rb");
  EXPECT_NE(fp, nullptr) << path;
  if (!fp) return {};
  fseek(fp, 0, SEEK_END);
  png.resize((size_t)ftell(fp));
  fseek(fp, 0, SEEK_SET);
  EXPECT_EQ(fread(png.data(), 1, png.size(), fp), png.size());
  fclose(fp);
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(png.data(), png.size(), &s), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_load(s, nullptr, nullptr, &doc), GIMG_OK);
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &r), GIMG_OK);
  const GCOL_Color_Info * c = gimg_raster_color_info_const(r);
  Bytes icc;
  if (c && c->icc_bytes) {
    const uint8_t * p = static_cast<const uint8_t *>(c->icc_bytes);
    icc.assign(p, p + c->icc_size);
  }
  gimg_raster_destroy(r);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
  EXPECT_GT(icc.size(), 100u);
  return icc;
}

void attach_profile(GIMG_Doc * doc) {
  static const Bytes icc = a_real_profile();
  for (size_t i = 0; i < gimg_doc_item_count(doc); i++) {
    GIMG_Raster * r = gimg_item_raster(gimg_doc_item(doc, i));
    GCOL_Color_Info info;
    gcol_color_info_default(&info);
    info.icc_bytes = icc.data();
    info.icc_size = icc.size();
    EXPECT_EQ(gimg_raster_set_color_info(r, &info), GIMG_OK);
  }
}

/** A second item that the JPEG writer writes as the Exif thumbnail, and the
 * Exif it goes into. */
void attach_thumbnail(GIMG_Doc * doc) {
  gimg_test::attach_exif(doc);
  GIMG_Raster * t = gimg_test::make_raster(GIMG_PIXEL_RGBA8, 8, 6, 0u);
  ASSERT_NE(t, nullptr);
  ASSERT_EQ(gimg_doc_set_item_count(doc, 2), GIMG_OK);
  ASSERT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, 1), t));
  ASSERT_EQ(GIMG_OK,
      gimg_item_set_role(gimg_doc_item(doc, 1), GIMG_ITEM_THUMBNAIL, 0));
}

/** What a TIFF carries as raw metadata: an XMP packet (700) and two of the
 * informational strings, Artist (315) and Copyright (33432), beside a
 * description and a resolution. The TIFF writer copies each raw block before
 * it lays the file out, so each copy is an allocation the sweep can fail. */
void attach_tiff_metadata(GIMG_Doc * doc) {
  gimg_test::attach_common(doc);
  GIMG_Meta_Raw * raw = nullptr;
  ASSERT_EQ(gimg_doc_ensure_meta_raw(doc, &raw), GIMG_OK);
  static const char xmp[] =
      "<x:xmpmeta xmlns:x='adobe:ns:meta/'><rdf:RDF xmlns:rdf="
      "'http://www.w3.org/1999/02/22-rdf-syntax-ns#'/></x:xmpmeta>";
  static const char artist[] = "An Artist";
  static const char copyright[] = "Copyright notice";
  ASSERT_EQ(gimg_meta_raw_attach(raw, "tiff", 700u, xmp, sizeof(xmp) - 1u),
      GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(raw, "tiff", 315u, artist, sizeof(artist)),
      GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(
                raw, "tiff", 33432u, copyright, sizeof(copyright)),
      GIMG_OK);
}

/** Three pages, the second with metadata of its own and the third sharing
 * the document's: the TIFF writer copies each page's blocks. */
void attach_tiff_page_metadata(GIMG_Doc * doc) {
  attach_tiff_metadata(doc);
  GIMG_Raster * first = gimg_item_raster(gimg_doc_item(doc, 0));
  ASSERT_NE(first, nullptr);
  ASSERT_EQ(gimg_doc_set_item_count(doc, 3), GIMG_OK);
  for (size_t i = 1; i < 3; i++) {
    GIMG_Raster * copy = nullptr;
    ASSERT_EQ(gimg_raster_copy(gimg_item_raster(gimg_doc_item(doc, 0)), &copy),
        GIMG_OK);
    ASSERT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, i), copy));
  }
  GIMG_Meta_Raw * raw = nullptr;
  GIMG_Meta_Common * common = nullptr;
  ASSERT_EQ(gimg_item_ensure_own_meta(gimg_doc_item(doc, 1), &raw, &common),
      GIMG_OK);
  ASSERT_EQ(gimg_meta_common_set_description(common, "the second page"),
      GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_remove(raw, "tiff", 315u), GIMG_OK);
  static const char artist[] = "Another Artist";
  static const char xmp[] = "<x:xmpmeta>the second page</x:xmpmeta>";
  ASSERT_EQ(gimg_meta_raw_attach(raw, "tiff", 315u, artist, sizeof(artist)),
      GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_remove(raw, "tiff", 700u), GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(raw, "tiff", 700u, xmp, sizeof(xmp) - 1u),
      GIMG_OK);
}

/** The shared save cases, and the ones whose preserved data is what this
 * sweep is about and the shared list does not carry. */
std::vector<SaveCase> cases() {
  std::vector<SaveCase> c = gimg_test::save_cases();
  auto add = [&](const char * name, const char * codec,
                 void (*set)(GIMG_Save_Options &), gimg_test::Decorate dec) {
    GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
    o.jpeg_quality = 80;
    set(o);
    c.push_back({name, codec, &GIMG_PIXEL_RGBA8, o, 0u, dec, 0u, 0u});
  };
  auto none = [](GIMG_Save_Options &) {};
  add("png icc profile", "png", none, attach_profile);
  add("jpeg icc profile", "jpeg", none, attach_profile);
  add("webp icc profile", "webp", none, attach_profile);
  add("tiff icc profile", "tiff", none, attach_profile);
  add("tiff xmp and text tags", "tiff", none, attach_tiff_metadata);
  add("tiff xmp and text tags, deflate", "tiff",
      [](GIMG_Save_Options & o) { o.tiff_compression = GIMG_TIFF_COMPRESS_DEFLATE; },
      attach_tiff_metadata);
  add("tiff pages with metadata of their own", "tiff", none,
      attach_tiff_page_metadata);
  add("webp lossy with alpha", "webp",
      [](GIMG_Save_Options & o) { o.webp_lossless = GIMG_WEBP_COMPRESS_LOSSY; },
      nullptr);
  add("jpeg exif thumbnail, jpeg", "jpeg", none, attach_thumbnail);
  add("jpeg exif thumbnail, uncompressed", "jpeg",
      [](GIMG_Save_Options & o) {
        o.exif_thumbnail_format = GIMG_EXIF_THUMB_FORMAT_UNCOMPRESSED;
      },
      attach_thumbnail);
  add("jpeg exif thumbnail, technote 2", "jpeg",
      [](GIMG_Save_Options & o) {
        o.exif_thumbnail_format = GIMG_EXIF_THUMB_FORMAT_TIFF_JPEG;
      },
      attach_thumbnail);
  add("jpeg every app segment, raw only", "jpeg",
      [](GIMG_Save_Options & o) { o.metadata_policy = GIMG_META_KEEP_RAW_ONLY; },
      gimg_test::attach_jpeg_app_segments);
  return c;
}

/** A chunk (PNG 5.3): length, type, data and the CRC of type and data. */
void png_chunk(Bytes & out, const char * type, const Bytes & data) {
  const uint32_t n = (uint32_t)data.size();
  for (int k = 3; k >= 0; k--) { out.push_back((uint8_t)(n >> (8 * k))); }
  Bytes td(type, type + 4);
  td.insert(td.end(), data.begin(), data.end());
  out.insert(out.end(), td.begin(), td.end());
  uint32_t crc = 0xFFFFFFFFu;
  for (uint8_t c : td) {
    crc ^= c;
    for (int k = 0; k < 8; k++) {
      crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
  }
  crc ^= 0xFFFFFFFFu;
  for (int k = 3; k >= 0; k--) { out.push_back((uint8_t)(crc >> (8 * k))); }
}

void put_be32(Bytes & b, uint32_t v) {
  for (int k = 3; k >= 0; k--) { b.push_back((uint8_t)(v >> (8 * k))); }
}

/**
 * A 4x4 APNG of color type 3 with four opaque entries and two full-canvas
 * frames of different indices (APNG 1.0's acTL, fcTL and fdAT). Opaque, so
 * compositing a frame makes no color the palette lacks: it still fits after
 * a load, which is the case where the writer keeps it.
 */
Bytes opaque_palette_apng() {
  Bytes out = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  Bytes ihdr;
  put_be32(ihdr, 4);
  put_be32(ihdr, 4);
  ihdr.insert(ihdr.end(), {8, 3, 0, 0, 0});
  png_chunk(out, "IHDR", ihdr);
  png_chunk(out, "PLTE", {200, 0, 0, 0, 200, 0, 0, 0, 200, 90, 90, 90});
  Bytes actl;
  put_be32(actl, 2);
  put_be32(actl, 0);
  png_chunk(out, "acTL", actl);
  uint32_t seq = 0;
  for (uint32_t f = 0; f < 2; f++) {
    Bytes fctl;
    put_be32(fctl, seq++);
    put_be32(fctl, 4);
    put_be32(fctl, 4);
    put_be32(fctl, 0);
    put_be32(fctl, 0);
    fctl.insert(fctl.end(), {0, 1, 0, 10, 0, 0});
    png_chunk(out, "fcTL", fctl);
    // Each row a filter byte of 0 and four indices; one stored Deflate block
    // in a zlib stream (RFC 1950, RFC 1951 3.2.4).
    Bytes raw;
    for (uint32_t y = 0; y < 4; y++) {
      raw.push_back(0);
      for (uint32_t x = 0; x < 4; x++) {
        raw.push_back((uint8_t)((x + y + f) % 4u));
      }
    }
    Bytes z = {0x78, 0x01, 0x01, (uint8_t)raw.size(), 0,
        (uint8_t)~raw.size(), 0xFF};
    z.insert(z.end(), raw.begin(), raw.end());
    uint32_t a = 1, b = 0;
    for (uint8_t c : raw) {
      a = (a + c) % 65521u;
      b = (b + a) % 65521u;
    }
    put_be32(z, (b << 16) | a);
    if (f == 0) {
      png_chunk(out, "IDAT", z);
    } else {
      Bytes fdat;
      put_be32(fdat, seq++);
      fdat.insert(fdat.end(), z.begin(), z.end());
      png_chunk(out, "fdAT", fdat);
    }
  }
  png_chunk(out, "IEND", {});
  return out;
}

} // namespace

TEST(SaveComplete, ASaveThatSucceedsUnderAFailedAllocationWroteTheSameFile) {
  long injected = 0, succeeded = 0, refused = 0;
  for (const SaveCase & c : cases()) {
    SCOPED_TRACE(c.name);
    GIMG_Raster * raster = gimg_test::make_raster(*c.format,
        c.min_side ? c.min_side : 32u, c.min_side ? c.min_side : 32u, c.levels,
        c.run);
    ASSERT_NE(raster, nullptr);
    GIMG_Doc * doc = nullptr;
    ASSERT_EQ(gimg_doc_from_raster(raster, &doc), GIMG_OK);
    gimg_raster_destroy(raster);
    if (c.decorate) {
      c.decorate(doc);
    }
    Failing probe;
    init(probe);
    const Saved clean = save(c.codec, doc, &c.options, probe);
    ASSERT_EQ(clean.r, GIMG_OK) << c.name << " must save when nothing fails";
    ASSERT_GT(clean.file.size(), 0u);
    ASSERT_EQ(clean.bytes_written, clean.file.size());
    const long total = probe.attempts;
    ASSERT_GT(total, 0) << c.name << " made no allocation to fail";
    for (long n = 1; n <= total; n++) {
      Failing f;
      init(f);
      f.fail_at = n;
      const Saved got = save(c.codec, doc, &c.options, f);
      injected++;
      EXPECT_EQ(f.outstanding, 0) << c.name << ": allocation " << n;
      if (got.r != GIMG_OK) {
        refused++;
        EXPECT_TRUE(got.r == GIMG_ERR_OOM)
            << c.name << ": allocation " << n << " of " << total
            << " failed and the save returned " << (int)got.r;
        continue;
      }
      succeeded++;
      EXPECT_TRUE(got.file == clean.file)
          << c.name << ": allocation " << n << " of " << total
          << " failed, the save returned GIMG_OK, and wrote " << got.file.size()
          << " bytes that are not the " << clean.file.size()
          << " it writes otherwise";
      EXPECT_EQ(got.report, clean.report)
          << c.name << ": allocation " << n << " changed the report";
      if (got.file != clean.file) {
        break; // One report per configuration is enough to act on.
      }
    }
    gimg_doc_destroy(doc);
  }
  std::printf("  %ld injected, %ld refused, %ld succeeded unchanged\n",
      injected, refused, succeeded);
  EXPECT_GT(injected, 1000);
}

TEST(SaveComplete, EveryPreservedJpegSegmentIsWrittenOrTheSaveFails) {
  // The same rule seen from the file: with every APP segment and COM to put
  // back, a successful save carries each of them, at every injection.
  GIMG_Raster * raster = gimg_test::make_raster(GIMG_PIXEL_RGBA8, 16, 16, 0u);
  ASSERT_NE(raster, nullptr);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_from_raster(raster, &doc), GIMG_OK);
  gimg_raster_destroy(raster);
  gimg_test::attach_jpeg_app_segments(doc);
  gimg_test::attach_exif(doc);
  GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
  Failing probe;
  init(probe);
  const Saved clean = save("jpeg", doc, &o, probe);
  ASSERT_EQ(clean.r, GIMG_OK);
  // Markers the clean file holds: COM, APP0 (JFIF and JFXX), APP1 (Exif and
  // XMP), APP2, APP13, APP14 and the two unknown APPs the fixture carries.
  auto markers = [](const Bytes & b) {
    std::vector<uint8_t> m;
    size_t p = 2;
    while (p + 4 <= b.size() && b[p] == 0xFF && b[p + 1] != 0xDA) {
      m.push_back(b[p + 1]);
      p += 2u + (((size_t)b[p + 2] << 8) | b[p + 3]);
    }
    return m;
  };
  const std::vector<uint8_t> want = markers(clean.file);
  size_t apps = 0;
  for (uint8_t m : want) {
    apps += (m >= 0xE0 && m <= 0xEF) || m == 0xFE ? 1u : 0u;
  }
  ASSERT_GE(apps, 10u) << "the control does not carry the segments under test";
  long checked = 0;
  for (long n = 1; n <= probe.attempts; n++) {
    Failing f;
    init(f);
    f.fail_at = n;
    const Saved got = save("jpeg", doc, &o, f);
    if (got.r != GIMG_OK) {
      EXPECT_EQ(got.r, GIMG_ERR_OOM);
      continue;
    }
    checked++;
    EXPECT_EQ(markers(got.file), want)
        << "allocation " << n << ": the save succeeded without a segment";
  }
  EXPECT_GE(checked, 0);
  gimg_doc_destroy(doc);
}

/**
 * A PNG save asks whether the palette a file arrived with still fits every
 * frame, and decodes the frames that hold no raster to find out. A frame
 * that failed to decode there was taken for one that does not fit: under
 * GIMG_PNG_PALETTE_KEEP the save was refused as though the image had left its
 * palette (GIMG_ERR_UNSUPPORTED, for an allocation that failed), and under
 * the default the writer fell back to truecolor, so a save that then decoded
 * the frame again could succeed with a different file.
 */
TEST(SaveComplete, AFrameThatFailsToDecodeWhileThePaletteIsAskedFailsTheSave) {
  const Bytes png = opaque_palette_apng();
  ASSERT_EQ(png[25], 3u);
  GIMG_Stream * in = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(png.data(), png.size(), &in), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(in, nullptr, nullptr, &doc), GIMG_OK);
  gimg_stream_destroy(in);
  ASSERT_EQ(gimg_doc_item_count(doc), 2u);

  for (uint8_t mode : {GIMG_PNG_PALETTE_AUTO, GIMG_PNG_PALETTE_KEEP}) {
    SCOPED_TRACE(mode == GIMG_PNG_PALETTE_KEEP ? "KEEP" : "AUTO");
    GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
    opts.png_palette = mode;
    Failing probe;
    init(probe);
    const Saved clean = save("png", doc, &opts, probe);
    ASSERT_EQ(clean.r, GIMG_OK);
    ASSERT_EQ(clean.file.size() > 25u ? clean.file[25] : 0u, 3u)
        << "the palette still fits, so it is kept";
    const long total = probe.attempts;
    ASSERT_GT(total, 0);
    long refused = 0;
    for (long n = 1; n <= total; n++) {
      Failing f;
      init(f);
      f.fail_at = n;
      const Saved got = save("png", doc, &opts, f);
      EXPECT_EQ(f.outstanding, 0) << "allocation " << n;
      if (got.r != GIMG_OK) {
        refused++;
        EXPECT_EQ(got.r, GIMG_ERR_OOM)
            << "allocation " << n << " of " << total << " failed: "
            << got.report;
        EXPECT_TRUE(got.file.empty());
        continue;
      }
      EXPECT_TRUE(got.file == clean.file)
          << "allocation " << n << " of " << total
          << " failed and the save wrote another file";
    }
    EXPECT_GT(refused, 0);
  }
  gimg_doc_destroy(doc);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
