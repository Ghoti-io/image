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
 * A colour description a file states and no transform could use is left out
 * when the file is read, with a recovery a strict call refuses.
 *
 * Before this, every decoder kept what it read: a TIFF WhitePoint or a PNG
 * cHRM with a y of zero, three primaries on one line, BMP endpoints the same,
 * and ICC profiles that were not profiles at all. The colour transform of
 * such a raster then answered GIMG_ERR_INVALID - the caller's argument is
 * wrong - to a caller who had only loaded a file, or GIMG_ERR_UNSUPPORTED for
 * a "profile" of junk bytes. Now GIMG_ERR_INVALID from a transform can only
 * be about what the caller stated.
 *
 * The fixtures are tests/data/color/, from its generate.py: each bad file
 * beside a control stating the same thing usably.
 */

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ghoti.io/color/color.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/ops.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <iterator>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

Bytes slurp(const std::string & path) {
  std::ifstream f(path, std::ios::binary);
  return Bytes((std::istreambuf_iterator<char>(f)),
      std::istreambuf_iterator<char>());
}

Bytes fixture(const char * name) {
  return slurp(std::string(GIMG_TEST_DATA_ROOT) + "/color/" + name);
}

/** What one read of a file came to: the load and the decode of item 0, under
 * one strictness, with both calls' diagnostics. */
struct Read {
  GIMG_Result load = GIMG_ERR_INTERNAL;
  GIMG_Result decode = GIMG_ERR_INTERNAL;
  bool have_info = false;
  GCOL_Color_Info info{};
  /** gimg_ops_transform_color() of the raster into sRGB. */
  GIMG_Result transform = GIMG_ERR_INTERNAL;
  std::vector<GIMG_Diagnostic> diags;
};

Read read(const Bytes & file, uint8_t strict) {
  Read out;
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Load_Options lo;
  gimg_load_options_default(&lo);
  lo.strict = strict;
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  GIMG_Doc * doc = nullptr;
  out.load = gimg_doc_load(s, &lo, &d, &doc);
  if (doc) {
    GIMG_Decode_Options o;
    gimg_decode_options_default(&o);
    o.strict = strict;
    o.diagnostics = &d;
    GIMG_Raster * r = nullptr;
    out.decode = gimg_item_decode(gimg_doc_item(doc, 0), &o, &r);
    if (r) {
      const GCOL_Color_Info * ci = gimg_raster_color_info_const(r);
      if (ci) {
        out.have_info = true;
        out.info = *ci;
        // The bytes belong to the raster; only whether there were any is
        // read after it is gone.
        out.info.icc_bytes = nullptr;
        out.info.icc_linked_path = nullptr;
      }
      GIMG_Color_Transform_Options xo;
      gimg_color_transform_options_srgb(&xo);
      GIMG_Raster * x = nullptr;
      out.transform = gimg_ops_transform_color(r, &xo, &x);
      gimg_raster_destroy(x);
      gimg_raster_destroy(r);
    }
    gimg_doc_destroy(doc);
  }
  for (size_t i = 0; i < d.count; i++) {
    out.diags.push_back(d.items[i]);
  }
  gimg_diagnostics_destroy(&d);
  gimg_stream_destroy(s);
  return out;
}

/** What survives of a description, as one comparable word per part. */
struct Kept {
  bool white;
  bool primaries;
  bool transfer; ///< Anything other than GCOL_TRANSFER_UNKNOWN.
  bool icc;
};

Kept kept(const Read & r) {
  return {r.have_info && r.info.white_stated,
      r.have_info && r.info.primaries_stated,
      r.have_info && r.info.transfer != GCOL_TRANSFER_UNKNOWN,
      r.have_info && r.info.icc_size > 0u};
}

struct Case {
  const char * bad;      ///< The file stating something unusable.
  const char * control;  ///< The same statement, usable.
  const char * codec;    ///< Who reports the recovery.
  uint32_t tag;          ///< The chunk or tag it names.
  Kept bad_kept;         ///< What the bad file's raster still states.
  Kept control_kept;     ///< What the control's raster states.
  GIMG_Result bad_transform;     ///< The bad file's raster into sRGB.
  GIMG_Result control_transform; ///< The control's.
};

constexpr uint32_t fourcc(const char (&s)[5]) {
  return ((uint32_t)(uint8_t)s[0] << 24) | ((uint32_t)(uint8_t)s[1] << 16) |
      ((uint32_t)(uint8_t)s[2] << 8) | (uint32_t)(uint8_t)s[3];
}

// What is left of a TIFF's chromaticities is no space the transform reads
// (UNSUPPORTED either way); the profile control is one. A page left with a
// white or primaries and no TransferFunction states section 20's default
// curve, a gamma of 2.2 (since 2026-11-30); the control's profile states its
// own, so it takes no default.
const Case kCases[] = {
    {"tiff_white_y0.tif", "tiff_control.tif", "tiff", 318u,
        {false, true, true, false}, {true, true, false, true},
        GIMG_ERR_UNSUPPORTED, GIMG_OK},
    {"tiff_primaries_y0.tif", "tiff_control.tif", "tiff", 319u,
        {true, false, true, false}, {true, true, false, true},
        GIMG_ERR_UNSUPPORTED, GIMG_OK},
    {"tiff_primaries_y0_no_white.tif", "tiff_control.tif", "tiff", 319u,
        {false, false, false, false}, {true, true, false, true},
        GIMG_ERR_UNSUPPORTED, GIMG_OK},
    {"tiff_primaries_on_a_line.tif", "tiff_control.tif", "tiff", 319u,
        {true, false, true, false}, {true, true, false, true},
        GIMG_ERR_UNSUPPORTED, GIMG_OK},
    {"tiff_white_on_an_edge.tif", "tiff_control.tif", "tiff", 319u,
        {true, false, true, false}, {true, true, false, true},
        GIMG_ERR_UNSUPPORTED, GIMG_OK},
    {"tiff_icc_not_a_profile.tif", "tiff_control.tif", "tiff", 34675u,
        {false, false, false, false}, {true, true, false, true},
        GIMG_ERR_UNSUPPORTED, GIMG_OK},
    {"tiff_icc_zero_red.tif", "tiff_control.tif", "tiff", 34675u,
        {false, false, false, false}, {true, true, false, true},
        GIMG_ERR_UNSUPPORTED, GIMG_OK},
    // PNG: what is left beside a dropped chunk is its gAMA.
    {"png_chrm_white_y0.png", "png_control_chrm.png", "png", fourcc("cHRM"),
        {false, false, true, false}, {true, true, true, false},
        GIMG_ERR_UNSUPPORTED, GIMG_OK},
    {"png_chrm_on_a_line.png", "png_control_chrm.png", "png", fourcc("cHRM"),
        {false, false, true, false}, {true, true, true, false},
        GIMG_ERR_UNSUPPORTED, GIMG_OK},
    {"png_iccp_not_a_profile.png", "png_control_iccp.png", "png",
        fourcc("iCCP"), {false, false, true, false},
        {false, false, false, true}, GIMG_ERR_UNSUPPORTED, GIMG_OK},
    {"png_iccp_zero_red.png", "png_control_iccp.png", "png",
        fourcc("iCCP"), {false, false, true, false},
        {false, false, false, true}, GIMG_ERR_UNSUPPORTED, GIMG_OK},
    {"png_iccp_cut_short.png", "png_control_iccp.png", "png",
        fourcc("iCCP"), {false, false, true, false},
        {false, false, false, true}, GIMG_ERR_UNSUPPORTED, GIMG_OK},
    // A gAMA one past either end of the gamma a transform applies (0.01 to
    // 100, gAMA 1000 to 10000000), each beside a control at that end; the
    // cHRM beside it is kept.
    {"png_gama_too_low.png", "png_control_gama_low.png", "png",
        fourcc("gAMA"), {true, true, false, false}, {true, true, true, false},
        GIMG_ERR_UNSUPPORTED, GIMG_OK},
    {"png_gama_too_high.png", "png_control_gama_high.png", "png",
        fourcc("gAMA"), {true, true, false, false}, {true, true, true, false},
        GIMG_ERR_UNSUPPORTED, GIMG_OK},
    // BMP endpoints carry no white, so neither side converts; the gamma
    // beside them is kept.
    {"bmp_endpoints_y0.bmp", "bmp_control_endpoints.bmp", "bmp", 0u,
        {false, false, true, false}, {false, true, true, false},
        GIMG_ERR_UNSUPPORTED, GIMG_ERR_UNSUPPORTED},
    {"bmp_endpoints_on_a_line.bmp", "bmp_control_endpoints.bmp", "bmp", 0u,
        {false, false, true, false}, {false, true, true, false},
        GIMG_ERR_UNSUPPORTED, GIMG_ERR_UNSUPPORTED},
    // The same range for a V4 gamma, 16.16 fixed point; the endpoints
    // beside it are kept.
    {"bmp_gamma_too_low.bmp", "bmp_control_gamma_low.bmp", "bmp", 0u,
        {false, true, false, false}, {false, true, true, false},
        GIMG_ERR_UNSUPPORTED, GIMG_ERR_UNSUPPORTED},
    {"bmp_gamma_too_high.bmp", "bmp_control_gamma_high.bmp", "bmp", 0u,
        {false, true, false, false}, {false, true, true, false},
        GIMG_ERR_UNSUPPORTED, GIMG_ERR_UNSUPPORTED},
    {"bmp_profile_not_a_profile.bmp", "bmp_control_profile.bmp", "bmp", 0u,
        {false, false, false, false}, {false, false, false, true},
        GIMG_ERR_UNSUPPORTED, GIMG_OK},
    {"jpeg_profile_not_a_profile.jpg", "jpeg_control_profile.jpg", "jpeg",
        0xE2u, {false, false, false, false}, {false, false, false, true},
        GIMG_ERR_UNSUPPORTED, GIMG_OK},
    {"jpeg_profile_zero_red.jpg", "jpeg_control_profile.jpg", "jpeg",
        0xE2u, {false, false, false, false}, {false, false, false, true},
        GIMG_ERR_UNSUPPORTED, GIMG_OK},
    {"webp_profile_not_a_profile.webp", "webp_control_profile.webp", "webp",
        fourcc("ICCP"), {false, false, false, false},
        {false, false, false, true}, GIMG_ERR_UNSUPPORTED, GIMG_OK},
};

void expect_kept(const Read & r, const Kept & want) {
  const Kept got = kept(r);
  EXPECT_EQ(got.white, want.white) << "white point";
  EXPECT_EQ(got.primaries, want.primaries) << "primaries";
  EXPECT_EQ(got.transfer, want.transfer) << "transfer";
  EXPECT_EQ(got.icc, want.icc) << "profile";
}

} // namespace

// Each control reads under strict with nothing said, and keeps what it
// states: so a bad file's missing part below is not a reader that keeps
// nothing.
TEST(ColorDescriptionLoad, EveryControlKeepsWhatItStates) {
  for (const Case & c : kCases) {
    SCOPED_TRACE(c.control);
    const Bytes file = fixture(c.control);
    ASSERT_FALSE(file.empty()) << "run tests/data/color/generate.py";
    const Read r = read(file, 1);
    EXPECT_EQ(r.load, GIMG_OK);
    EXPECT_EQ(r.decode, GIMG_OK);
    EXPECT_TRUE(r.diags.empty());
    expect_kept(r, c.control_kept);
    EXPECT_EQ(r.transform, c.control_transform);
  }
}

// The bad file reads, with one warning from its codec naming the chunk or
// tag, and without the part no transform could use; its raster's transform
// is never GIMG_ERR_INVALID. Strict refuses it, at the load or the decode
// (PNG reads its colour chunks at decode, the others at load): a gamma
// outside 0.01 to 100 is one a valid file may state and this library does
// not apply (GIMG_ERR_UNSUPPORTED, GIMG_DIAG_CAUSE_UNREPRESENTABLE), and
// every other is no colour space at all (GIMG_ERR_CORRUPT, damage).
TEST(ColorDescriptionLoad, AnUnusableDescriptionIsLeftOutWithARecovery) {
  for (const Case & c : kCases) {
    SCOPED_TRACE(c.bad);
    const Bytes file = fixture(c.bad);
    ASSERT_FALSE(file.empty()) << "run tests/data/color/generate.py";
    const Read lenient = read(file, 0);
    EXPECT_EQ(lenient.load, GIMG_OK);
    EXPECT_EQ(lenient.decode, GIMG_OK);
    ASSERT_EQ(lenient.diags.size(), 1u) << "one recovery, and nothing else";
    const GIMG_Diagnostic & g = lenient.diags[0];
    EXPECT_EQ(g.severity, GIMG_DIAG_WARNING);
    const std::string name = c.bad;
    const bool valid = name.find("_too_") != std::string::npos;
    EXPECT_EQ(g.cause, valid ? GIMG_DIAG_CAUSE_UNREPRESENTABLE
                             : GIMG_DIAG_CAUSE_DAMAGE);
    EXPECT_STREQ(g.codec_name, c.codec);
    EXPECT_EQ(g.chunk_or_tag_id, c.tag);
    ASSERT_NE(g.recommended_action, nullptr);
    EXPECT_NE(std::string(g.recommended_action).find("colour description"),
        std::string::npos)
        << g.recommended_action;
    expect_kept(lenient, c.bad_kept);
    EXPECT_EQ(lenient.transform, c.bad_transform);

    const Read strict = read(file, 1);
    const GIMG_Result refused =
        strict.load != GIMG_OK ? strict.load : strict.decode;
    EXPECT_EQ(refused, valid ? GIMG_ERR_UNSUPPORTED : GIMG_ERR_CORRUPT)
        << "strict was not honoured";
    ASSERT_EQ(strict.diags.size(), 1u);
    EXPECT_EQ(strict.diags[0].severity, GIMG_DIAG_ERROR);
    EXPECT_EQ(strict.diags[0].cause, g.cause);
    EXPECT_STREQ(strict.diags[0].recommended_action, g.recommended_action);
  }
}

// The property the recoveries exist for, over every committed fixture: what a
// file loads to never makes a transform into sRGB call the caller's argument
// wrong, nor fail inside the library.
TEST(ColorDescriptionLoad, NoCommittedFixtureTransformsAsTheCallersMistake) {
  const std::filesystem::path root(GIMG_TEST_DATA_ROOT);
  size_t files = 0, converted = 0;
  std::vector<std::string> wrong;
  for (const auto & e : std::filesystem::recursive_directory_iterator(root)) {
    if (!e.is_regular_file()) {
      continue;
    }
    const std::string rel =
        std::filesystem::relative(e.path(), root).generic_string();
    // The tiff-* directories are fetched caches, not what the tree commits.
    if (rel.rfind("tiff-", 0) == 0 || rel.rfind("out/", 0) == 0) {
      continue;
    }
    std::string ext = e.path().extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
    if (ext != ".png" && ext != ".jpg" && ext != ".jpeg" && ext != ".tif" &&
        ext != ".tiff" && ext != ".bmp" && ext != ".webp" && ext != ".ico" &&
        ext != ".gif") {
      continue;
    }
    const Read r = read(slurp(e.path().string()), 0);
    if (r.load != GIMG_OK || r.decode != GIMG_OK) {
      continue;
    }
    files++;
    if (r.transform == GIMG_OK) {
      converted++;
    }
    if (r.transform == GIMG_ERR_INVALID || r.transform == GIMG_ERR_INTERNAL) {
      wrong.push_back(rel + ": " + gimg_result_string(r.transform));
    }
  }
  EXPECT_GT(files, 400u) << "the sweep reached almost nothing";
  EXPECT_GT(converted, 10u)
      << "almost nothing converted, so the sweep says little about the rest";
  std::string list;
  for (const auto & w : wrong) {
    list += "  " + w + "\n";
  }
  EXPECT_TRUE(wrong.empty()) << list;
}

// Bytes a file holds that are not a profile are never reported as one, and
// stay where the format keeps its raw segments: a JPEG's APP2 and a WebP's
// ICCP raw blocks, a PNG's chunk list, each written back by a save into the
// same format. TIFF and BMP keep no raw copy, so their saves write none.
// Read back, none of the saved files reports a profile either.
TEST(ColorDescriptionLoad, BytesThatAreNotAProfileAreKeptOnlyAsTheFilesOwn) {
  // generate.py's JUNK_ICC after its four size bytes; deflated in a PNG, so
  // there the chunk type is looked for instead.
  Bytes junk;
  for (int i = 4; i < 200; i++) {
    junk.push_back((uint8_t)((i * 37 + 11) & 0xFF));
  }
  const Bytes iccp = {'i', 'C', 'C', 'P'};
  const struct {
    const char * file;
    const char * format;
    bool kept;
  } rows[] = {{"jpeg_profile_not_a_profile.jpg", "jpeg", true},
      {"webp_profile_not_a_profile.webp", "webp", true},
      {"png_iccp_not_a_profile.png", "png", true},
      {"tiff_icc_not_a_profile.tif", "tiff", false},
      {"bmp_profile_not_a_profile.bmp", "bmp", false}};
  for (const auto & row : rows) {
    SCOPED_TRACE(row.file);
    const Bytes file = fixture(row.file);
    ASSERT_FALSE(file.empty());
    const Bytes & marker = std::string(row.format) == "png" ? iccp : junk;
    ASSERT_NE(std::search(file.begin(), file.end(), marker.begin(),
                  marker.end()),
        file.end())
        << "the fixture holds the bytes";
    const Read first = read(file, 0);
    ASSERT_EQ(first.load, GIMG_OK);
    EXPECT_EQ(kept(first).icc, false) << "reported as a profile at load";

    GIMG_Stream * in = nullptr;
    ASSERT_EQ(gimg_stream_create_memory(file.data(), file.size(), &in),
        GIMG_OK);
    GIMG_Doc * doc = nullptr;
    ASSERT_EQ(gimg_doc_load(in, nullptr, nullptr, &doc), GIMG_OK);
    GIMG_Stream * out = nullptr;
    ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
    GIMG_Save_Options so = GIMG_SAVE_OPTIONS_INIT;
    so.metadata_policy = GIMG_META_PRESERVE_ALL;
    GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
    ASSERT_EQ(gimg_doc_save(doc, out, row.format, &so, &report), GIMG_OK);
    const void * buffer = nullptr;
    size_t size = 0;
    ASSERT_EQ(gimg_stream_output_buffer(out, &buffer, &size), GIMG_OK);
    const Bytes saved(static_cast<const uint8_t *>(buffer),
        static_cast<const uint8_t *>(buffer) + size);
    gimg_stream_destroy(out);
    gimg_doc_destroy(doc);
    gimg_stream_destroy(in);

    EXPECT_EQ(std::search(saved.begin(), saved.end(), marker.begin(),
                  marker.end()) != saved.end(),
        row.kept)
        << "the file's own bytes, written back where the format keeps them";
    const Read again = read(saved, 0);
    ASSERT_EQ(again.load, GIMG_OK);
    ASSERT_EQ(again.decode, GIMG_OK);
    EXPECT_EQ(kept(again).icc, false) << "reported as a profile after a save";
    EXPECT_NE(again.transform, GIMG_ERR_INVALID);
  }
}

// A PNG gAMA states the encoding exponent and a description's gamma_value
// the decoding one: png_control_chrm.png's gAMA of 45455 is 1/2.2, so its
// pixels are already in the space of Adobe RGB primaries under a decoding
// gamma of 2.2, and a transform there leaves them where they are. Until
// 2026-11 the chunk read as a decoding exponent of 0.45 and the same
// transform moved 200 to 253; a transform into sRGB took a mid-grey 128 to
// 222. The control: the file's own gamma stated as the destination's.
TEST(ColorDescriptionLoad, APngGamaIsTheReciprocalOfTheDecodingExponent) {
  const Bytes file = fixture("png_control_chrm.png");
  ASSERT_FALSE(file.empty());
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(s, nullptr, nullptr, &doc), GIMG_OK);
  GIMG_Raster * r = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &r), GIMG_OK);
  const GCOL_Color_Info * ci = gimg_raster_color_info_const(r);
  ASSERT_NE(ci, nullptr);
  ASSERT_EQ(ci->transfer, GCOL_TRANSFER_GAMMA);
  EXPECT_NEAR(ci->gamma_value, 2.2, 0.0001);

  GIMG_Color_Transform_Options o;
  gimg_color_transform_options_default(&o);
  o.dest.gamut = ci->gamut;
  o.dest.primaries_stated = true;
  o.dest.white_stated = true;
  o.dest.transfer = GCOL_TRANSFER_GAMMA;
  o.dest.gamma_value = 2.2;
  GIMG_Raster * x = nullptr;
  ASSERT_EQ(gimg_ops_transform_color(r, &o, &x), GIMG_OK);
  const uint8_t * in = static_cast<const uint8_t *>(gimg_raster_pixels_const(r));
  const uint8_t * out =
      static_cast<const uint8_t *>(gimg_raster_pixels_const(x));
  for (int c = 0; c < 3; c++) {
    EXPECT_NEAR(out[c], in[c], 1) << "channel " << c;
  }
  gimg_raster_destroy(x);

  // Into sRGB, whose curve is near a gamma of 2.2: a mid-grey stays near the
  // middle.
  GIMG_Raster * grey = nullptr;
  ASSERT_EQ(gimg_raster_create(1, 1, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED,
                nullptr, 0, &grey),
      GIMG_OK);
  uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(grey));
  px[0] = px[1] = px[2] = 128u;
  px[3] = 255u;
  GCOL_Color_Info srgb_gamma = *ci;
  (void)gcol_color_info_set_gamut(&srgb_gamma, GCOL_PRIMARIES_SRGB);
  srgb_gamma.icc_bytes = nullptr;
  srgb_gamma.icc_size = 0u;
  ASSERT_EQ(gimg_raster_set_color_info(grey, &srgb_gamma), GIMG_OK);
  gimg_color_transform_options_srgb(&o);
  ASSERT_EQ(gimg_ops_transform_color(grey, &o, &x), GIMG_OK);
  const uint8_t * g = static_cast<const uint8_t *>(gimg_raster_pixels_const(x));
  EXPECT_GE(g[0], 126);
  EXPECT_LE(g[0], 131) << "a gamma of 2.2 into sRGB keeps 128 near 128";
  gimg_raster_destroy(x);
  gimg_raster_destroy(grey);
  gimg_raster_destroy(r);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
