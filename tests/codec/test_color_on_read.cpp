/**
 * @file
 *
 * Does every reader take the color description its format's specification
 * says a file states, where the file says it more than once or not at all?
 *
 * test_color_on_save.cpp holds the writers to "nothing false, nothing lost in
 * silence". This is the readers' half, for the cases where a format answers
 * the question itself:
 *
 *  - **PNG precedence.** PNG Third Edition 4.3 Table 1 ranks the color
 *    chunks cICP (1), iCCP (2), sRGB (3), cHRM and gAMA (4): the highest one
 *    the decoder understands is the description and the rest are ignored.
 *    The fixtures (tests/data/png/generate.py, "png_prec_*") hold chunks that
 *    disagree, in both file orders, so that ranking them and taking the first
 *    one met give different answers.
 *
 * What other readers make of the same files is pinned beside each, and where
 * they read a file otherwise than the specification, the option that gives
 * their reading is tested too.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ghoti.io/color/color.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "../oracle_gate.h"

namespace {

using Bytes = std::vector<uint8_t>;

Bytes read_file(const std::string & path) {
  std::ifstream f(path, std::ios::binary);
  return Bytes((std::istreambuf_iterator<char>(f)),
      std::istreambuf_iterator<char>());
}

std::string png_fixture(const char * name) {
  return std::string(GIMG_TEST_DATA_PNG) + "/" + name;
}

/** What one decode gave: its result, the color description, and the
 * recoveries it reported. */
struct Read {
  GIMG_Result load = GIMG_ERR_INTERNAL;
  GIMG_Result decode = GIMG_ERR_INTERNAL;
  bool has_info = false;
  GCOL_Color_Info info{};
  size_t icc_size = 0;
  std::vector<GIMG_Diagnostic> diags;
};

/** Load @p file and decode its first item with @p options (whose diagnostics
 * this sets). */
Read decode(const Bytes & file, GIMG_Decode_Options options = GIMG_DECODE_OPTIONS_INIT,
    const GIMG_Load_Options * load_options = nullptr) {
  Read out;
  GIMG_Stream * s = nullptr;
  if (file.empty() ||
      gimg_stream_create_memory(file.data(), file.size(), &s) != GIMG_OK) {
    return out;
  }
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  GIMG_Doc * doc = nullptr;
  out.load = gimg_doc_load(s, load_options, &d, &doc);
  if (out.load == GIMG_OK) {
    options.diagnostics = &d;
    GIMG_Raster * r = nullptr;
    out.decode = gimg_item_decode(gimg_doc_item(doc, 0), &options, &r);
    if (r) {
      const GCOL_Color_Info * ci = gimg_raster_color_info_const(r);
      if (ci) {
        out.has_info = true;
        out.info = *ci;
        out.icc_size = ci->icc_size;
        out.info.icc_bytes = nullptr;
      }
      gimg_raster_destroy(r);
    }
  }
  for (size_t i = 0; i < d.count; i++) {
    out.diags.push_back(d.items[i]);
  }
  gimg_diagnostics_destroy(&d);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
  return out;
}

Read decode_png(const char * name,
    uint8_t srgb_chrm_gama = GIMG_PNG_SRGB_CHRM_GAMA_IGNORE, uint8_t strict = 0) {
  GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
  o.png_srgb_chrm_gama = srgb_chrm_gama;
  o.strict = strict;
  return decode(read_file(png_fixture(name)), o);
}

GCOL_Primaries gamut_of(const Read & r) {
  return r.info.primaries_stated
      ? gcol_gamut_identify(&r.info.gamut, GCOL_GAMUT_TOLERANCE_DEFAULT)
      : GCOL_PRIMARIES_UNKNOWN;
}

/** The chunk type @p d is about, as four characters. */
std::string chunk_of(const GIMG_Diagnostic & d) {
  std::string s(4, ' ');
  for (int i = 0; i < 4; i++) {
    s[(size_t)i] = (char)((d.chunk_or_tag_id >> (24 - 8 * i)) & 0xFFu);
  }
  return s;
}

/** The profile swap_rg.icc, as the fixtures carry it. */
constexpr size_t kSwapRgSize = 532u;

} // namespace

// ---------------------------------------------------------------------------
// PNG: cICP > iCCP > sRGB > cHRM and gAMA (PNG Third Edition 4.3, Table 1).
// ---------------------------------------------------------------------------

/**
 * An iCCP outranks an sRGB chunk, whichever comes first. Until 2026-11-30 the
 * decoder ranked sRGB above iCCP, so both files read as sRGB and the profile -
 * which names sRGB's green as its red - was never attached. A cHRM and a gAMA
 * beside them (Display P3 and a gamma of 1.0) say nothing under either.
 */
TEST(ColorOnRead, PngIccpOutranksSrgbInEitherOrder) {
  for (const char * name : {"png_prec_srgb_iccp.png", "png_prec_iccp_srgb.png",
           "png_prec_srgb_iccp_chrm_gama.png"}) {
    SCOPED_TRACE(name);
    for (uint8_t apply :
        {GIMG_PNG_SRGB_CHRM_GAMA_IGNORE, GIMG_PNG_SRGB_CHRM_GAMA_APPLY}) {
      SCOPED_TRACE((int)apply);
      const Read r = decode_png(name, apply);
      ASSERT_EQ(r.decode, GIMG_OK);
      ASSERT_TRUE(r.has_info);
      EXPECT_EQ(r.icc_size, kSwapRgSize) << "the profile is the description";
      EXPECT_FALSE(r.info.primaries_stated);
      EXPECT_EQ(r.info.transfer, GCOL_TRANSFER_UNKNOWN)
          << "the sRGB chunk is ignored";
      EXPECT_TRUE(r.diags.empty()) << "nothing in these files is damaged";
    }
  }
}

/** An iCCP outranks cHRM and gAMA (it did before too). */
TEST(ColorOnRead, PngIccpOutranksChrmAndGama) {
  const Read r = decode_png("png_prec_iccp_chrm_gama.png");
  ASSERT_EQ(r.decode, GIMG_OK);
  ASSERT_TRUE(r.has_info);
  EXPECT_GT(r.icc_size, 0u);
  EXPECT_FALSE(r.info.primaries_stated);
  EXPECT_EQ(r.info.transfer, GCOL_TRANSFER_UNKNOWN);
}

/** cICP outranks iCCP and sRGB, which come before it in the file here. */
TEST(ColorOnRead, PngCicpOutranksIccpAndSrgb) {
  const Read r = decode_png("png_prec_cicp_srgb_iccp.png");
  ASSERT_EQ(r.decode, GIMG_OK);
  ASSERT_TRUE(r.has_info);
  EXPECT_EQ(r.icc_size, 0u) << "the profile is ignored";
  EXPECT_EQ(gamut_of(r), GCOL_PRIMARIES_BT2020);
  EXPECT_EQ(r.info.transfer, GCOL_TRANSFER_PQ);
  EXPECT_TRUE(r.diags.empty());
}

/**
 * sRGB outranks cHRM and gAMA, in either order - by default. ImageMagick
 * reads them over the sRGB chunk, and GIMG_PNG_SRGB_CHRM_GAMA_APPLY gives that
 * reading: the cHRM's Display P3 gamut and the gAMA's gamma of 1.0.
 */
TEST(ColorOnRead, PngSrgbOutranksChrmAndGamaUnlessAsked) {
  const Read spec = decode_png("png_prec_chrm_gama_srgb.png");
  ASSERT_EQ(spec.decode, GIMG_OK);
  ASSERT_TRUE(spec.has_info);
  EXPECT_EQ(gamut_of(spec), GCOL_PRIMARIES_SRGB);
  EXPECT_EQ(spec.info.transfer, GCOL_TRANSFER_SRGB);

  const Read im =
      decode_png("png_prec_chrm_gama_srgb.png", GIMG_PNG_SRGB_CHRM_GAMA_APPLY);
  ASSERT_EQ(im.decode, GIMG_OK);
  ASSERT_TRUE(im.has_info);
  EXPECT_EQ(gamut_of(im), GCOL_PRIMARIES_DISPLAY_P3);
  EXPECT_EQ(im.info.transfer, GCOL_TRANSFER_GAMMA);
  EXPECT_DOUBLE_EQ(im.info.gamma_value, 1.0);
  EXPECT_EQ(im.info.intent, GCOL_INTENT_PERCEPTUAL) << "the sRGB chunk's";

  // One half at a time: a cHRM alone replaces the gamut and leaves sRGB's
  // curve.
  const Read half =
      decode_png("png_prec_srgb_chrm.png", GIMG_PNG_SRGB_CHRM_GAMA_APPLY);
  ASSERT_TRUE(half.has_info);
  EXPECT_EQ(gamut_of(half), GCOL_PRIMARIES_DISPLAY_P3);
  EXPECT_EQ(half.info.transfer, GCOL_TRANSFER_SRGB);
  const Read half_spec = decode_png("png_prec_srgb_chrm.png");
  EXPECT_EQ(gamut_of(half_spec), GCOL_PRIMARIES_SRGB);

  // The cHRM and gAMA PNG writes beside sRGB (12.2, Table 17) agree with it,
  // and leave it whole under either reading.
  for (uint8_t apply :
      {GIMG_PNG_SRGB_CHRM_GAMA_IGNORE, GIMG_PNG_SRGB_CHRM_GAMA_APPLY}) {
    const Read a = decode_png("png_prec_srgb_agreeing.png", apply);
    ASSERT_TRUE(a.has_info);
    EXPECT_EQ(gamut_of(a), GCOL_PRIMARIES_SRGB) << (int)apply;
    EXPECT_EQ(a.info.transfer, GCOL_TRANSFER_SRGB) << (int)apply;
  }
}

/**
 * A chunk the decoder cannot understand hands the description to the next one
 * down (11.3.2: each is "ignored unless it is the highest-precedence color
 * chunk understood by the decoder"), with a warning, and a strict decode
 * refuses the file as damaged. An iCCP of an undefined compression method, an
 * iCCP that does not inflate and a cICP with a matrix PNG does not allow, each
 * beside an sRGB chunk and a gAMA of 1.0: the sRGB chunk speaks. Until
 * 2026-11-30 the first read as sRGB because sRGB outranked iCCP, and the
 * other two left the image without a description.
 */
TEST(ColorOnRead, PngAChunkNotUnderstoodHandsOverToTheNext) {
  struct C {
    const char * name;
    const char * chunk;
  };
  for (const C & c : {C{"png_prec_badiccp_srgb.png", "iCCP"},
           C{"png_prec_noinflate_srgb.png", "iCCP"},
           C{"png_prec_badcicp_srgb.png", "cICP"}}) {
    SCOPED_TRACE(c.name);
    const Read r = decode_png(c.name);
    ASSERT_EQ(r.decode, GIMG_OK);
    ASSERT_TRUE(r.has_info);
    EXPECT_EQ(r.icc_size, 0u);
    EXPECT_EQ(gamut_of(r), GCOL_PRIMARIES_SRGB);
    EXPECT_EQ(r.info.transfer, GCOL_TRANSFER_SRGB) << "not the gAMA of 1.0";
    ASSERT_EQ(r.diags.size(), 1u);
    EXPECT_EQ(r.diags[0].severity, GIMG_DIAG_WARNING);
    EXPECT_EQ(r.diags[0].cause, GIMG_DIAG_CAUSE_DAMAGE);
    EXPECT_EQ(chunk_of(r.diags[0]), c.chunk);
    const Read strict = decode_png(c.name, GIMG_PNG_SRGB_CHRM_GAMA_IGNORE, 1);
    EXPECT_EQ(strict.decode, GIMG_ERR_CORRUPT);
  }
}

/** Every value the option does not define is refused before decoding. */
TEST(ColorOnRead, PngSrgbChrmGamaRefusesAnUndefinedValue) {
  const Read r = decode_png("png_prec_chrm_gama_srgb.png", 2u);
  EXPECT_EQ(r.decode, GIMG_ERR_INVALID);
}

// ---------------------------------------------------------------------------
// What other readers make of the same files.
// ---------------------------------------------------------------------------

ORACLE_SENTINEL(ColorOnRead, imagemagick)
ORACLE_SENTINEL(ColorOnRead, pillow)

namespace {

std::string out_dir() {
  return (std::filesystem::path(GIMG_TEST_OUT_PNG).parent_path() /
      "color-on-read")
      .string();
}

std::string put(const std::string & name, const Bytes & file) {
  std::error_code ec;
  std::filesystem::create_directories(out_dir(), ec);
  const std::string path = out_dir() + "/" + name;
  std::ofstream(path, std::ios::binary)
      .write((const char *)file.data(), (std::streamsize)file.size());
  return path;
}

/** @p argv's standard output from @p reference, reading @p inputs, or "" when
 * it did not run. */
std::string ask(const char * reference, const std::vector<std::string> & argv,
    const std::vector<std::string> & inputs, const std::string & tag) {
  const std::string answer = out_dir() + "/" + tag + "." + reference + ".out";
  oracle_gate::Call call;
  call.reference = reference;
  call.scratch = {out_dir()};
  call.argv = argv;
  call.inputs = inputs;
  call.stdout_path = answer;
  if (oracle_gate::run(call) != 0) {
    return "";
  }
  std::ifstream f(answer, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

/** @p text split at each line starting with @p mark, keyed by the last path
 * component on that line. */
std::map<std::string, std::string> sections(
    const std::string & text, const std::string & mark) {
  std::map<std::string, std::string> out;
  std::istringstream in(text);
  std::string line, key;
  while (std::getline(in, line)) {
    if (line.rfind(mark, 0) == 0) {
      const size_t slash = line.find_last_of('/');
      key = line.substr(slash == std::string::npos ? mark.size() : slash + 1);
      while (!key.empty() && (key.back() == ' ' || key.back() == '\r')) {
        key.pop_back();
      }
      continue;
    }
    if (!key.empty()) {
      out[key] += line + "\n";
    }
  }
  return out;
}

bool has(const std::string & text, const std::string & needle) {
  return text.find(needle) != std::string::npos;
}

} // namespace

/**
 * ImageMagick (libpng) applies the iCCP over the sRGB chunk in either order:
 * converting to an sRGB profile exchanges the pixel's red and green, as
 * swap_rg.icc says, and leaves the sRGB-only control alone. It does not read
 * cICP, so beside an iCCP it takes the iCCP (the highest chunk it
 * understands). Over an sRGB chunk it takes cHRM's primaries and gAMA's
 * gamma - the reading GIMG_PNG_SRGB_CHRM_GAMA_APPLY gives - and a cHRM and
 * gAMA that agree with sRGB leave it sRGB. Pillow ranks nothing: its info
 * holds every chunk the file carries, so it has no reading to compare.
 */
TEST(ColorOnRead, PngReadersRankTheColorChunks) {
  for (const char * ref : {"imagemagick", "pillow"}) {
    if (!oracle_gate::reachable(ref)) {
      GTEST_SKIP() << "the sentinel for " << ref << " has failed the run";
    }
  }
  const char * names[] = {"png_prec_srgb_iccp.png", "png_prec_iccp_srgb.png",
      "png_prec_cicp_srgb_iccp.png", "png_prec_chrm_gama_srgb.png",
      "png_prec_srgb_chrm.png", "png_prec_srgb_agreeing.png"};
  std::vector<std::string> paths;
  for (const char * n : names) {
    paths.push_back(put(n, read_file(png_fixture(n))));
  }
  const std::string target = put("srgb_g22.icc",
      read_file(std::string(GIMG_TEST_DATA_ROOT) + "/icc/srgb_g22.icc"));

  std::vector<std::string> im = {"magick", "identify", "-verbose"};
  im.insert(im.end(), paths.begin(), paths.end());
  const auto ims = sections(ask("imagemagick", im, paths, "prec"), "  Filename: ");
  ASSERT_EQ(ims.size(), 6u) << "ImageMagick read every file";
  for (const char * n : {"png_prec_srgb_iccp.png", "png_prec_iccp_srgb.png",
           "png_prec_cicp_srgb_iccp.png"}) {
    EXPECT_TRUE(has(ims.at(n), "icc:description: Ghoti test red and green exchanged"))
        << n;
  }
  EXPECT_TRUE(has(ims.at("png_prec_chrm_gama_srgb.png"), "Gamma: 1\n"));
  EXPECT_TRUE(has(ims.at("png_prec_chrm_gama_srgb.png"), "Colorspace: RGB\n"))
      << "linear light, not sRGB";
  EXPECT_TRUE(has(ims.at("png_prec_srgb_chrm.png"), "red primary: (0.68,0.32"));
  EXPECT_TRUE(has(ims.at("png_prec_srgb_chrm.png"), "Gamma: 0.454545\n"));
  EXPECT_TRUE(has(ims.at("png_prec_srgb_agreeing.png"), "red primary: (0.64,0.33"));
  EXPECT_TRUE(has(ims.at("png_prec_srgb_agreeing.png"), "Colorspace: sRGB\n"));

  // The profile applied: (200, 40, 40) through swap_rg.icc into an sRGB
  // profile is green, in either chunk order; the control stays red.
  for (const char * n : {"png_prec_srgb_iccp.png", "png_prec_iccp_srgb.png",
           "png_prec_srgb_agreeing.png"}) {
    std::vector<std::string> conv = {"magick", out_dir() + "/" + n, "-profile",
        target, "-depth", "8", "txt:-"};
    const std::string px = ask("imagemagick", conv,
        {out_dir() + "/" + n, target}, std::string("prec-px-") + n);
    SCOPED_TRACE(n);
    ASSERT_FALSE(px.empty());
    const bool swapped = has(px, "(109,228,109)");
    EXPECT_EQ(swapped, std::string(n) != "png_prec_srgb_agreeing.png") << px;
  }

  const std::string py =
      "import sys\nfrom PIL import Image\nfor p in sys.argv[1:]:\n"
      "  im = Image.open(p); im.load(); i = im.info\n"
      "  print(p.split('/')[-1], 'srgb' in i, 'icc_profile' in i,"
      " 'gamma' in i, 'chromaticity' in i)\n";
  const std::string script = put("pillow_prec.py", Bytes(py.begin(), py.end()));
  std::vector<std::string> pa = {"python3", script};
  pa.insert(pa.end(), paths.begin(), paths.end());
  std::vector<std::string> pin = paths;
  pin.push_back(script);
  const std::string pil = ask("pillow", pa, pin, "prec");
  EXPECT_TRUE(has(pil, "png_prec_srgb_iccp.png True True False False")) << pil;
  EXPECT_TRUE(has(pil, "png_prec_iccp_srgb.png True True False False")) << pil;
  EXPECT_TRUE(has(pil, "png_prec_chrm_gama_srgb.png True False True True")) << pil;
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
