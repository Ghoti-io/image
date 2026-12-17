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
 *  - **TIFF's default curve.** TIFF 6.0 section 20 gives TransferFunction a
 *    default, "the NTSC standard gamma value of 2.2", for a page with
 *    WhitePoint or PrimaryChromaticities and no table.
 *  - **TIFF tables.** A TransferFunction is carried as the table it is,
 *    named where it is a named curve's, and one that is damaged is reported.
 *
 * What other readers make of the same files is pinned beside each, and where
 * they read a file otherwise than the specification, the option that gives
 * their reading is tested too.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ghoti.io/color/color.h>
#include <ghoti.io/color/math.h>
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
  /** The sampled tables, per channel; a description borrows them from the
   * raster, so they are copied while it lives. */
  std::vector<uint16_t> curves[3];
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
        for (unsigned c = 0; c < 3u; c++) {
          GCOL_Curve curve;
          if (gcol_color_info_curve(ci, c, &curve) == GCOL_OK &&
              curve.transfer == GCOL_TRANSFER_SAMPLED) {
            out.curves[c].assign(
                curve.samples, curve.samples + curve.sample_count);
          }
        }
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
// TIFF: section 20's default TransferFunction.
// ---------------------------------------------------------------------------

namespace {

/** A TIFF tag's values: type and the raw values, little-endian. */
struct Tag {
  uint16_t tag;
  uint16_t type; // 3 SHORT, 4 LONG, 5 RATIONAL, 7 UNDEFINED
  std::vector<uint32_t> values; // RATIONAL: numerator, denominator pairs
};

void put16(Bytes & b, size_t at, uint32_t v) {
  b[at] = (uint8_t)(v & 0xFFu);
  b[at + 1] = (uint8_t)((v >> 8) & 0xFFu);
}

void put32(Bytes & b, size_t at, uint32_t v) {
  for (int i = 0; i < 4; i++) {
    b[at + (size_t)i] = (uint8_t)((v >> (8 * i)) & 0xFFu);
  }
}

/**
 * A one-strip, uncompressed, little-endian TIFF of @p width x 1 pixels:
 * @p photometric with @p spp samples of @p bps bits (SampleFormat
 * @p sample_format), the strip @p pixels, and @p extra tags besides the
 * required ones.
 */
Bytes tiff_with(uint16_t photometric, uint16_t spp, uint16_t bps,
    const Bytes & pixels, const std::vector<Tag> & extra,
    uint16_t sample_format = 1, uint32_t width = 1) {
  std::vector<Tag> tags = {
      {256, 4, {width}},
      {257, 4, {1}},
      {258, 3, std::vector<uint32_t>(spp, bps)},
      {259, 3, {1}},
      {262, 3, {photometric}},
      {273, 4, {0}}, // patched below
      {277, 3, {spp}},
      {278, 4, {1}},
      {279, 4, {(uint32_t)pixels.size()}},
      {284, 3, {1}},
      {339, 3, std::vector<uint32_t>(spp, sample_format)},
  };
  for (const Tag & t : extra) {
    tags.push_back(t);
  }
  std::sort(tags.begin(), tags.end(),
      [](const Tag & a, const Tag & b) { return a.tag < b.tag; });
  const size_t ifd = 8;
  const size_t data = ifd + 2 + 12 * tags.size() + 4;
  Bytes out(data, 0);
  out[0] = 'I';
  out[1] = 'I';
  put16(out, 2, 42);
  put32(out, 4, (uint32_t)ifd);
  put16(out, ifd, (uint32_t)tags.size());
  size_t strip_entry = 0;
  for (size_t i = 0; i < tags.size(); i++) {
    const Tag & t = tags[i];
    const size_t at = ifd + 2 + 12 * i;
    const size_t unit = t.type == 3 ? 2 : t.type == 7 ? 1 : 4;
    const size_t count = t.type == 5 ? t.values.size() / 2 : t.values.size();
    put16(out, at, t.tag);
    put16(out, at + 2, t.type);
    put32(out, at + 4, (uint32_t)count);
    Bytes raw(t.values.size() * unit, 0);
    for (size_t k = 0; k < t.values.size(); k++) {
      if (unit == 1) {
        raw[k] = (uint8_t)t.values[k];
      }
      else if (unit == 2) {
        put16(raw, k * 2, t.values[k]);
      }
      else {
        put32(raw, k * 4, t.values[k]);
      }
    }
    if (t.tag == 273) {
      strip_entry = at + 8;
    }
    if (raw.size() <= 4) {
      for (size_t k = 0; k < raw.size(); k++) {
        out[at + 8 + k] = raw[k];
      }
    }
    else {
      put32(out, at + 8, (uint32_t)out.size());
      out.insert(out.end(), raw.begin(), raw.end());
      if (out.size() & 1u) {
        out.push_back(0);
      }
    }
  }
  put32(out, strip_entry, (uint32_t)out.size());
  out.insert(out.end(), pixels.begin(), pixels.end());
  return out;
}

const Tag kD65 = {318, 5, {3127, 10000, 3290, 10000}};
const Tag kP3 = {319, 5, {680, 1000, 320, 1000, 265, 1000, 690, 1000, 150,
                             1000, 60, 1000}};

/** A table of 2^bits entries, entry i = f(i / (2^bits - 1)) * 65535. */
template <class F> Tag table_of(unsigned bits, F f, unsigned copies = 1) {
  Tag t = {301, 3, {}};
  const unsigned n = 1u << bits;
  for (unsigned c = 0; c < copies; c++) {
    for (unsigned i = 0; i < n; i++) {
      double v = f((double)i / (double)(n - 1));
      v = v < 0 ? 0 : v > 1 ? 1 : v;
      t.values.push_back((uint32_t)(v * 65535.0 + 0.5));
    }
  }
  return t;
}

Bytes rgb8() { return Bytes{128, 64, 32}; }

Read decode_tiff(const Bytes & file, uint8_t strict = 0) {
  GIMG_Load_Options lo = GIMG_LOAD_OPTIONS_INIT;
  lo.strict = strict;
  return decode(file, GIMG_DECODE_OPTIONS_INIT, &lo);
}

} // namespace

/**
 * TIFF 6.0 section 20: TransferFunction's "Default is a single table
 * corresponding to the NTSC standard gamma value of 2.2". A page with
 * WhitePoint, PrimaryChromaticities or both and no TransferFunction reads as
 * gamma 2.2; until 2026-11-30 it stated a gamut and no curve. The default is
 * for the pages the function applies to (RGB, Palette, YCbCr, WhiteIsZero,
 * BlackIsZero) at any depth, and not where a profile states the curve.
 */
TEST(ColorOnRead, TiffColorimetryWithoutATransferFunctionIsGamma22) {
  struct C {
    const char * what;
    Bytes file;
    bool gamma22;
  };
  const C cases[] = {
      {"RGB, WhitePoint and PrimaryChromaticities",
          tiff_with(2, 3, 8, rgb8(), {kD65, kP3}), true},
      {"RGB, WhitePoint alone", tiff_with(2, 3, 8, rgb8(), {kD65}), true},
      {"RGB, PrimaryChromaticities alone", tiff_with(2, 3, 8, rgb8(), {kP3}),
          true},
      {"RGB 16-bit", tiff_with(2, 3, 16, Bytes(6, 0x40), {kD65, kP3}), true},
      {"BlackIsZero with a WhitePoint", tiff_with(1, 1, 8, Bytes{128}, {kD65}),
          true},
      {"WhiteIsZero with a WhitePoint", tiff_with(0, 1, 8, Bytes{128}, {kD65}),
          true},
      {"the control: no colorimetry", tiff_with(2, 3, 8, rgb8(), {}), false},
      {"a linear TransferFunction beside them",
          tiff_with(2, 3, 8, rgb8(),
              {kD65, kP3, table_of(8, [](double x) { return x; })}),
          false},
      {"RGB 32-bit, past any table this codec reads",
          tiff_with(2, 3, 32, Bytes(12, 0), {kD65, kP3}), true},
      {"separated (CMYK), where the function is not used",
          tiff_with(5, 4, 8, Bytes{0, 0, 0, 0}, {kD65}), false},
  };
  for (const C & c : cases) {
    SCOPED_TRACE(c.what);
    const Read r = decode_tiff(c.file);
    ASSERT_EQ(r.load, GIMG_OK);
    ASSERT_EQ(r.decode, GIMG_OK);
    EXPECT_TRUE(r.diags.empty());
    if (c.gamma22) {
      ASSERT_TRUE(r.has_info);
      EXPECT_EQ(r.info.transfer, GCOL_TRANSFER_GAMMA);
      EXPECT_DOUBLE_EQ(r.info.gamma_value, 2.2);
    }
    else {
      EXPECT_NE(r.has_info && r.info.transfer == GCOL_TRANSFER_GAMMA &&
                    r.info.gamma_value == 2.2,
          true);
    }
  }
  // The linear table is the page's curve, not the default.
  const Read lin = decode_tiff(tiff_with(
      2, 3, 8, rgb8(), {kD65, kP3, table_of(8, [](double x) { return x; })}));
  ASSERT_TRUE(lin.has_info);
  EXPECT_EQ(lin.info.transfer, GCOL_TRANSFER_LINEAR);
  // The gamut is the file's under the default as without it.
  const Read p3 = decode_tiff(tiff_with(2, 3, 8, rgb8(), {kD65, kP3}));
  EXPECT_EQ(gamut_of(p3), GCOL_PRIMARIES_DISPLAY_P3);
}

/** A profile states the curve, so a page with one takes no default. */
TEST(ColorOnRead, TiffAProfileTakesNoDefaultCurve) {
  const Bytes icc =
      read_file(std::string(GIMG_TEST_DATA_ROOT) + "/icc/adobergb_g22.icc");
  ASSERT_FALSE(icc.empty());
  const Tag profile = {34675, 7, std::vector<uint32_t>(icc.begin(), icc.end())};
  const Read r = decode_tiff(tiff_with(2, 3, 8, rgb8(), {kD65, kP3, profile}));
  ASSERT_EQ(r.decode, GIMG_OK);
  ASSERT_TRUE(r.has_info);
  EXPECT_EQ(r.icc_size, icc.size());
  EXPECT_EQ(r.info.transfer, GCOL_TRANSFER_UNKNOWN);
}

/**
 * A TransferFunction table is carried as it is stored: a table that is no
 * named curve's is a sampled curve, and three that differ are one curve per
 * channel.  Until the color description held sampled curves both were left
 * out and reported.  A table of the wrong type or count is damage
 * (GIMG_ERR_CORRUPT under strict): the page then states no curve - not
 * section 20's default, which is for a page without the tag.
 */
TEST(ColorOnRead, TiffATransferFunctionIsCarriedAsItIsStored) {
  const auto odd = [](double x) {
    return x < 0.5 ? x * x * 0.5 : x * x * x; // no named curve, no power
  };
  const Tag one = table_of(8, odd);
  {
    const Read r =
        decode_tiff(tiff_with(2, 3, 8, rgb8(), {kD65, kP3, one}), 1);
    ASSERT_EQ(r.load, GIMG_OK);
    ASSERT_EQ(r.decode, GIMG_OK);
    EXPECT_TRUE(r.diags.empty());
    ASSERT_EQ(r.info.transfer, GCOL_TRANSFER_SAMPLED);
    ASSERT_EQ(r.curves[0].size(), 256u);
    for (unsigned i = 0; i < 256u; i++) {
      ASSERT_EQ(r.curves[0][i], one.values[i]) << i;
    }
  }
  {
    // Red is linear, green that with one entry moved, blue the odd table.
    Tag three = table_of(8, [](double x) { return x; }, 3);
    three.values[256 + 10] += 300;
    for (unsigned i = 0; i < 256u; i++) {
      three.values[512 + i] = one.values[i];
    }
    const Read r =
        decode_tiff(tiff_with(2, 3, 8, rgb8(), {kD65, kP3, three}), 1);
    ASSERT_EQ(r.decode, GIMG_OK);
    EXPECT_TRUE(r.diags.empty());
    ASSERT_EQ(r.info.transfer, GCOL_TRANSFER_PER_CHANNEL);
    EXPECT_EQ(r.info.channel_curves[0].transfer, GCOL_TRANSFER_LINEAR);
    for (unsigned c = 1; c < 3u; c++) {
      ASSERT_EQ(r.info.channel_curves[c].transfer, GCOL_TRANSFER_SAMPLED) << c;
      ASSERT_EQ(r.curves[c].size(), 256u) << c;
      for (unsigned i = 0; i < 256u; i++) {
        ASSERT_EQ(r.curves[c][i], three.values[(c * 256u) + i])
            << c << " " << i;
      }
    }
  }
  {
    // A WhiteIsZero table runs from white and reads reversed; a gray page
    // has one channel, and of three tables it is the first's.
    const Read r =
        decode_tiff(tiff_with(0, 1, 8, Bytes{128}, {kD65, one}), 1);
    ASSERT_EQ(r.info.transfer, GCOL_TRANSFER_SAMPLED);
    for (unsigned i = 0; i < 256u; i++) {
      ASSERT_EQ(r.curves[0][i], one.values[255u - i]) << i;
    }
    Tag three = table_of(8, odd, 3);
    three.values[256 + 10] += 300;
    const Read g =
        decode_tiff(tiff_with(1, 1, 8, Bytes{128}, {kD65, three}), 1);
    ASSERT_EQ(g.info.transfer, GCOL_TRANSFER_SAMPLED);
    EXPECT_EQ(g.curves[0][10], one.values[10]);
  }

  struct C {
    const char * what;
    Tag table;
  };
  Tag long_table = table_of(8, [](double x) { return x; });
  long_table.type = 4;
  Tag short_table = table_of(8, [](double x) { return x; });
  short_table.values.resize(100);
  const C cases[] = {
      {"a table of LONGs", long_table},
      {"a table of 100 entries", short_table},
  };
  for (const C & c : cases) {
    SCOPED_TRACE(c.what);
    const Bytes file = tiff_with(2, 3, 8, rgb8(), {kD65, kP3, c.table});
    const Read r = decode_tiff(file);
    ASSERT_EQ(r.load, GIMG_OK);
    ASSERT_EQ(r.decode, GIMG_OK);
    ASSERT_TRUE(r.has_info) << "the gamut is still stated";
    EXPECT_EQ(gamut_of(r), GCOL_PRIMARIES_DISPLAY_P3);
    EXPECT_EQ(r.info.transfer, GCOL_TRANSFER_UNKNOWN)
        << "no curve, and not the default";
    ASSERT_EQ(r.diags.size(), 1u);
    EXPECT_EQ(r.diags[0].severity, GIMG_DIAG_WARNING);
    EXPECT_EQ(r.diags[0].chunk_or_tag_id, 301u);
    EXPECT_EQ(r.diags[0].cause, GIMG_DIAG_CAUSE_DAMAGE);
    EXPECT_EQ(decode_tiff(file, 1).load, GIMG_ERR_CORRUPT);
  }
  // A table that names a curve is read as that curve, gray as RGB, and three
  // equal tables as one.
  for (const Tag & t :
      {table_of(8, [](double x) { return std::pow(x, 2.2); }),
          table_of(8, [](double x) { return x; }, 3)}) {
    const Read r = decode_tiff(tiff_with(2, 3, 8, rgb8(), {kD65, kP3, t}));
    ASSERT_TRUE(r.has_info);
    EXPECT_NE(r.info.transfer, GCOL_TRANSFER_UNKNOWN);
    EXPECT_NE(r.info.transfer, GCOL_TRANSFER_SAMPLED);
    EXPECT_TRUE(r.diags.empty());
  }
  // Where the function is not used (a separated page), the tag is passed
  // over in silence, as section 20 has it.
  const Read cmyk = decode_tiff(tiff_with(5, 4, 8, Bytes{0, 0, 0, 0},
      {table_of(8, odd)}));
  EXPECT_EQ(cmyk.decode, GIMG_OK);
  EXPECT_TRUE(cmyk.diags.empty());
}

// ---------------------------------------------------------------------------
// What other readers make of the same files.
// ---------------------------------------------------------------------------

ORACLE_SENTINEL(ColorOnRead, exiftool)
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

/**
 * No reader at hand reads section 20's default otherwise, because none reads
 * the colorimetry tags as a curve at all: ImageMagick 7.1.1-43 says "Gamma:
 * 0.454545" for every page - with WhitePoint and PrimaryChromaticities and no
 * table, with none of the three, and with a linear TransferFunction - so its
 * answer does not depend on the tags (its gamut does: it reads 318 and 319);
 * ExifTool lists the tags a file carries and supplies no default; Pillow
 * reads neither tag as color (tag_v2 holds what the file holds). The default
 * is the specification's alone, and there is no second reading to offer.
 */
TEST(ColorOnRead, TiffReadersHaveNoReadingOfTheDefaultCurve) {
  for (const char * ref : {"exiftool", "imagemagick", "pillow"}) {
    if (!oracle_gate::reachable(ref)) {
      GTEST_SKIP() << "the sentinel for " << ref << " has failed the run";
    }
  }
  const std::vector<std::pair<std::string, Bytes>> files = {
      {"t_wp_prim.tif", tiff_with(2, 3, 8, rgb8(), {kD65, kP3})},
      {"t_none.tif", tiff_with(2, 3, 8, rgb8(), {})},
      {"t_wp_prim_lin.tif",
          tiff_with(2, 3, 8, rgb8(),
              {kD65, kP3, table_of(8, [](double x) { return x; })})},
  };
  std::vector<std::string> paths;
  for (const auto & f : files) {
    paths.push_back(put(f.first, f.second));
  }
  std::vector<std::string> im = {"magick", "identify", "-verbose"};
  im.insert(im.end(), paths.begin(), paths.end());
  const auto ims = sections(ask("imagemagick", im, paths, "tiff"), "  Filename: ");
  ASSERT_EQ(ims.size(), 3u) << "ImageMagick read every file";
  for (const auto & [name, text] : ims) {
    EXPECT_TRUE(has(text, "Gamma: 0.454545\n")) << name << text;
  }
  EXPECT_TRUE(has(ims.at("t_wp_prim.tif"), "red primary: (0.68,0.32"));

  std::vector<std::string> ex = {"exiftool", "-a", "-G1", "-s"};
  ex.insert(ex.end(), paths.begin(), paths.end());
  const auto et = sections(ask("exiftool", ex, paths, "tiff"), "======== ");
  ASSERT_EQ(et.size(), 3u) << "exiftool read every file";
  EXPECT_TRUE(has(et.at("t_wp_prim.tif"), "PrimaryChromaticities"));
  EXPECT_FALSE(has(et.at("t_wp_prim.tif"), "TransferFunction"));
  EXPECT_TRUE(has(et.at("t_wp_prim_lin.tif"), "TransferFunction"));

  const std::string py =
      "import sys\nfrom PIL import Image\nfor p in sys.argv[1:]:\n"
      "  im = Image.open(p); im.load()\n"
      "  print(p.split('/')[-1], sorted(t for t in (301, 318, 319)"
      " if t in im.tag_v2), im.info.get('gamma'))\n";
  const std::string script = put("pillow_tiff.py", Bytes(py.begin(), py.end()));
  std::vector<std::string> pa = {"python3", script};
  pa.insert(pa.end(), paths.begin(), paths.end());
  std::vector<std::string> pin = paths;
  pin.push_back(script);
  const std::string pil = ask("pillow", pa, pin, "tiff");
  EXPECT_TRUE(has(pil, "t_wp_prim.tif [318, 319] None")) << pil;
  EXPECT_TRUE(has(pil, "t_none.tif [] None")) << pil;
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
