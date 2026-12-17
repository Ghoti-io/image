/**
 * @file
 *
 * Does every writer say what a raster states of its colour, nothing it does
 * not, and report what it cannot?
 *
 * A raster's GCOL_Color_Info is a set of statements: primaries, a white point,
 * a transfer function. Each writer states them in what its format has - an
 * sRGB flag, chromaticities, a power curve, H.273 code points, a transfer
 * table, an ICC profile - and each used to decide for itself, so they
 * disagreed, and two were wrong: the PNG and BMP writers wrote a Display P3 or
 * BT.2020 raster with the sRGB curve as sRGB, and it read back as sRGB with no
 * warning. The rule every writer is held to here:
 *
 *  - **Nothing false.** Whatever the file is read back as stating, the raster
 *    stated: the same gamut (within 0.001), the same white, the same curve.
 *  - **Nothing lost in silence.** When the file states less than the raster
 *    did, the save report carries one colour warning; when it states it all,
 *    none.
 *
 * The sweep below asks both of every description this library can hold and
 * every writer. The tests after it pin what each format writes for the cases
 * that were wrong, and what other readers make of those files.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <filesystem>
#include <iostream>
#include <map>
#include <fstream>
#include <ghoti.io/color/cicp.h>
#include <ghoti.io/color/color.h>
#include <ghoti.io/color/icc.h>
#include <ghoti.io/color/math.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <sstream>
#include <string>
#include <vector>

#include "../../src/core/color_save_internal.h"
#include "../oracle_gate.h"

namespace {

using Bytes = std::vector<uint8_t>;

/** A gamut that has no name: sRGB with its red moved. */
GCOL_Gamut custom_gamut() {
  GCOL_Gamut g;
  (void)gcol_gamut_named(GCOL_PRIMARIES_SRGB, &g);
  g.red = {0.66, 0.32};
  return g;
}

/** One description to save. */
struct Desc {
  std::string name;
  GCOL_Color_Info info;
};

/** H.273 code 1's curve, with Table 3's own alpha and beta. */
void set_bt709_curve(GCOL_Color_Info & ci) {
  const double alpha = 1.099296826809442, beta = 0.018053968510807;
  const double terms[] = {
      1.0 / 0.45, 1.0 / alpha, (alpha - 1.0) / alpha, 1.0 / 4.5, 4.5 * beta};
  ci.transfer = GCOL_TRANSFER_PARAMETRIC;
  for (size_t i = 0; i < 5; i++) {
    ci.transfer_params[i] = terms[i];
  }
}

/** Every gamut this library names, one it does not, primaries with no white
 * (named and not), a white alone, and none; by every transfer it holds. */
std::vector<Desc> every_description() {
  struct G {
    const char * name;
    int kind; // 0 none, 1 named, 2 custom, 3 white only, 4 named, no white,
              // 5 custom, no white
    GCOL_Primaries named;
  };
  static const G gamuts[] = {{"none", 0, GCOL_PRIMARIES_UNKNOWN},
      {"sRGB", 1, GCOL_PRIMARIES_SRGB}, {"Adobe", 1, GCOL_PRIMARIES_ADOBE_RGB},
      {"P3", 1, GCOL_PRIMARIES_DISPLAY_P3}, {"BT2020", 1, GCOL_PRIMARIES_BT2020},
      {"ProPhoto", 1, GCOL_PRIMARIES_PROPHOTO}, {"custom", 2, GCOL_PRIMARIES_UNKNOWN},
      {"D65 white only", 3, GCOL_PRIMARIES_UNKNOWN},
      {"Adobe primaries, no white", 4, GCOL_PRIMARIES_ADOBE_RGB},
      {"custom primaries, no white", 5, GCOL_PRIMARIES_UNKNOWN}};
  struct T {
    const char * name;
    GCOL_Transfer transfer;
    double gamma;
  };
  static const T transfers[] = {{"none", GCOL_TRANSFER_UNKNOWN, 0.0},
      {"linear", GCOL_TRANSFER_LINEAR, 0.0}, {"sRGB", GCOL_TRANSFER_SRGB, 0.0},
      {"gamma 2.2", GCOL_TRANSFER_GAMMA, 2.2},
      {"gamma 1.8", GCOL_TRANSFER_GAMMA, 1.8},
      {"BT.709", GCOL_TRANSFER_PARAMETRIC, 0.0},
      {"BT.1886", GCOL_TRANSFER_BT1886, 0.0}, {"PQ", GCOL_TRANSFER_PQ, 0.0},
      {"HLG", GCOL_TRANSFER_HLG, 0.0}};
  std::vector<Desc> out;
  for (const G & g : gamuts) {
    for (const T & t : transfers) {
      Desc d;
      d.name = std::string(g.name) + " / " + t.name;
      GCOL_Color_Info & ci = d.info;
      gcol_color_info_default(&ci);
      switch (g.kind) {
      case 1:
        (void)gcol_color_info_set_gamut(&ci, g.named);
        break;
      case 2:
        ci.gamut = custom_gamut();
        ci.primaries_stated = true;
        ci.white_stated = true;
        break;
      case 3:
        ci.gamut.white = {0.3127, 0.3290};
        ci.white_stated = true;
        break;
      case 4:
      case 5:
        if (g.kind == 4) {
          (void)gcol_gamut_named(g.named, &ci.gamut);
        }
        else {
          ci.gamut = custom_gamut();
        }
        ci.gamut.white = {0.0, 0.0};
        ci.primaries_stated = true;
        break;
      default:
        break;
      }
      if (t.transfer == GCOL_TRANSFER_PARAMETRIC) {
        set_bt709_curve(ci);
      }
      else {
        ci.transfer = t.transfer;
        ci.gamma_value = t.gamma;
      }
      if (t.transfer != GCOL_TRANSFER_UNKNOWN) {
        (void)gcol_transfer_conventions(
            ci.transfer, &ci.reference, &ci.sample_scale, &ci.white_luminance);
      }
      out.push_back(d);
    }
  }
  return out;
}

/** A 16x16 raster of @p format stating @p ci, or null if the setter refused.
 * Mid-grey and, for RGBA8, opaque: every writer here takes it (a GIF has no
 * partial alpha). */
GIMG_Raster * raster_stating(
    const GCOL_Color_Info & ci, const GIMG_Pixel_Format * format) {
  GIMG_Raster * raster = nullptr;
  if (gimg_raster_create(
          16, 16, format, GIMG_RASTER_OWNED, nullptr, 0, &raster) != GIMG_OK) {
    return nullptr;
  }
  std::memset(gimg_raster_pixels(raster), 0x60,
      gimg_raster_stride_bytes(raster) * 16u);
  if (format == &GIMG_PIXEL_RGBA8) {
    uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(raster));
    for (size_t i = 3; i < gimg_raster_stride_bytes(raster) * 16u; i += 4) {
      px[i] = 0xFF;
    }
  }
  if (gimg_raster_set_color_info(raster, &ci) != GIMG_OK) {
    gimg_raster_destroy(raster);
    return nullptr;
  }
  return raster;
}

/** What one save made: the file and the save report's sentences. */
struct Saved {
  GIMG_Result result = GIMG_ERR_INTERNAL;
  Bytes file;
  std::vector<std::string> said;
};

Saved save(GIMG_Raster * raster, const char * format,
    GIMG_Meta_Policy policy = GIMG_META_PRESERVE_ALL,
    const GIMG_Save_Options * base = nullptr) {
  Saved s;
  GIMG_Doc * doc = nullptr;
  if (gimg_doc_create(&doc) != GIMG_OK) {
    gimg_raster_destroy(raster);
    return s;
  }
  EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, 0), raster));
  GIMG_Stream * stream = nullptr;
  EXPECT_EQ(GIMG_OK, gimg_stream_create_memory_output(&stream));
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  if (base) {
    opts = *base;
  }
  opts.metadata_policy = policy;
  GIMG_Diagnostics diags = GIMG_DIAGNOSTICS_INIT;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  report.diagnostics = &diags;
  s.result = gimg_doc_save(doc, stream, format, &opts, &report);
  if (s.result == GIMG_OK) {
    const void * bytes = nullptr;
    size_t size = 0;
    EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(stream, &bytes, &size));
    s.file.assign(static_cast<const uint8_t *>(bytes),
        static_cast<const uint8_t *>(bytes) + size);
  }
  for (size_t i = 0; i < diags.count; i++) {
    s.said.emplace_back(diags.items[i].recommended_action
            ? diags.items[i].recommended_action
            : "");
  }
  gimg_diagnostics_destroy(&diags);
  gimg_stream_destroy(stream);
  gimg_doc_destroy(doc);
  return s;
}

/** The report's sentences about colour or a profile. */
size_t color_warnings(const Saved & s) {
  size_t n = 0;
  for (const std::string & w : s.said) {
    n += (w.find("Color") != std::string::npos ||
             w.find("ICC") != std::string::npos)
        ? 1u
        : 0u;
  }
  return n;
}

/** save() for a document of one item per raster, in order. */
Saved save_frames(const std::vector<GIMG_Raster *> & rasters,
    const char * format, GIMG_Meta_Policy policy = GIMG_META_PRESERVE_ALL) {
  Saved s;
  GIMG_Doc * doc = nullptr;
  if (gimg_doc_create(&doc) != GIMG_OK ||
      gimg_doc_set_item_count(doc, rasters.size()) != GIMG_OK) {
    for (GIMG_Raster * r : rasters) {
      gimg_raster_destroy(r);
    }
    gimg_doc_destroy(doc);
    return s;
  }
  for (size_t i = 0; i < rasters.size(); i++) {
    EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, i), rasters[i]));
  }
  GIMG_Stream * stream = nullptr;
  EXPECT_EQ(GIMG_OK, gimg_stream_create_memory_output(&stream));
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = policy;
  GIMG_Diagnostics diags = GIMG_DIAGNOSTICS_INIT;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  report.diagnostics = &diags;
  s.result = gimg_doc_save(doc, stream, format, &opts, &report);
  if (s.result == GIMG_OK) {
    const void * bytes = nullptr;
    size_t size = 0;
    EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(stream, &bytes, &size));
    s.file.assign(static_cast<const uint8_t *>(bytes),
        static_cast<const uint8_t *>(bytes) + size);
  }
  for (size_t i = 0; i < diags.count; i++) {
    s.said.emplace_back(diags.items[i].recommended_action
            ? diags.items[i].recommended_action
            : "");
  }
  gimg_diagnostics_destroy(&diags);
  gimg_stream_destroy(stream);
  gimg_doc_destroy(doc);
  return s;
}

/** How many ICCRGBG1 extensions @p file holds. */
size_t iccrgbg1_count(const Bytes & file) {
  const std::string text(file.begin(), file.end());
  size_t n = 0;
  for (size_t at = text.find("\x21\xff\x0bICCRGBG1012");
       at != std::string::npos;
       at = text.find("\x21\xff\x0bICCRGBG1012", at + 1)) {
    n++;
  }
  return n;
}

bool said(const Saved & s, const char * what) {
  for (const std::string & w : s.said) {
    if (w.find(what) != std::string::npos) {
      return true;
    }
  }
  return false;
}

/** A raster of 16x16 opaque gray stating nothing of its color. */
GIMG_Raster * raster_stating_nothing() {
  GCOL_Color_Info none;
  gcol_color_info_default(&none);
  return raster_stating(none, &GIMG_PIXEL_RGBA8);
}


/** What a file is read back as stating: the decoded raster's description,
 * and a profile's own reading of itself when it carries one. */
struct ReadBack {
  bool ok = false;
  GCOL_Color_Info info{};
  /** The tables @a info reads, copied: what they were borrowed from (a raster
   * or a parsed profile) is gone when read_back() returns. */
  std::shared_ptr<std::vector<uint16_t>> tables =
      std::make_shared<std::vector<uint16_t>>(4u * 65536u);
  bool had_profile = false;
  std::string why;
};

/** Point @p rb's sampled curves at its own copies of them. */
void keep_tables(ReadBack & rb) {
  size_t at = 0;
  const auto keep = [&](const uint16_t *& samples, size_t count) {
    if (samples && count && at + count <= rb.tables->size()) {
      std::memcpy(rb.tables->data() + at, samples, count * sizeof(uint16_t));
      samples = rb.tables->data() + at;
      at += count;
    }
    else {
      samples = nullptr;
    }
  };
  if (rb.info.transfer == GCOL_TRANSFER_SAMPLED) {
    keep(rb.info.transfer_samples, rb.info.transfer_sample_count);
  }
  if (rb.info.transfer == GCOL_TRANSFER_PER_CHANNEL) {
    for (GCOL_Curve & c : rb.info.channel_curves) {
      if (c.transfer == GCOL_TRANSFER_SAMPLED) {
        keep(c.samples, c.sample_count);
      }
    }
  }
}

ReadBack read_back(const Bytes & file) {
  ReadBack rb;
  gcol_color_info_default(&rb.info);
  GIMG_Stream * in = nullptr;
  if (gimg_stream_create_memory(file.data(), file.size(), &in) != GIMG_OK) {
    rb.why = "stream";
    return rb;
  }
  GIMG_Doc * doc = nullptr;
  GIMG_Raster * raster = nullptr;
  if (gimg_doc_load(in, nullptr, nullptr, &doc) != GIMG_OK ||
      gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &raster) != GIMG_OK) {
    rb.why = "load or decode";
  }
  else {
    const GCOL_Color_Info * ci = gimg_raster_color_info_const(raster);
    rb.ok = true;
    if (ci && ci->icc_bytes && ci->icc_size) {
      rb.had_profile = true;
      GCOL_ICC_Profile * p = nullptr;
      if (gcol_icc_parse(nullptr, nullptr, ci->icc_bytes, ci->icc_size, &p) !=
              GCOL_OK ||
          gcol_icc_to_color_info(p, &rb.info) != GCOL_OK) {
        rb.ok = false;
        rb.why = "a profile libs/color does not read as a model";
      }
      keep_tables(rb);
      gcol_icc_free(p);
    }
    else if (ci) {
      rb.info = *ci;
      rb.info.icc_bytes = nullptr;
      rb.info.icc_size = 0;
      rb.info.icc_linked_path = nullptr;
      keep_tables(rb);
    }
  }
  gimg_raster_destroy(raster);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(in);
  return rb;
}

bool near(double a, double b, double bound) {
  const double d = a - b;
  return d <= bound && -d <= bound;
}

bool same_point(const GCOL_Chromaticity & a, const GCOL_Chromaticity & b) {
  return near(a.x, b.x, GCOL_GAMUT_TOLERANCE_DEFAULT) &&
      near(a.y, b.y, GCOL_GAMUT_TOLERANCE_DEFAULT);
}

bool same_primaries(const GCOL_Gamut & a, const GCOL_Gamut & b) {
  return same_point(a.red, b.red) && same_point(a.green, b.green) &&
      same_point(a.blue, b.blue);
}

/** A power curve's exponent (linear is 1, and BT.1886 with no black is 2.4),
 * or 0. */
double power_of(const GCOL_Color_Info & ci) {
  return ci.transfer == GCOL_TRANSFER_LINEAR ? 1.0
      : ci.transfer == GCOL_TRANSFER_GAMMA   ? ci.gamma_value
      : ci.transfer == GCOL_TRANSFER_BT1886 && ci.black_luminance == 0.0 ? 2.4
                                             : 0.0;
}

/** The same transfer function, within what the formats hold an exponent to
 * (an ICC curve's 1/256 is the coarsest). */
bool same_curve(const GCOL_Color_Info & a, const GCOL_Color_Info & b) {
  const double pa = power_of(a), pb = power_of(b);
  if (pa > 0.0 || pb > 0.0) {
    return near(pa, pb, 1.0 / 256.0) && pa > 0.0 && pb > 0.0;
  }
  // A table states a curve by its values: what a profile or a TransferFunction
  // that has no name for the curve holds.
  if (a.transfer == GCOL_TRANSFER_SAMPLED ||
      b.transfer == GCOL_TRANSFER_SAMPLED) {
    if (a.sample_scale == GCOL_SAMPLE_SCALE_ABSOLUTE &&
        b.sample_scale != GCOL_SAMPLE_SCALE_ABSOLUTE) {
      return false;
    }
    for (int i = 0; i <= 64; i++) {
      const double x = i / 64.0;
      if (!near(gcol_transfer_decode(&a, x), gcol_transfer_decode(&b, x),
              3e-4)) {
        return false;
      }
    }
    return true;
  }
  if (a.transfer != b.transfer) {
    return false;
  }
  if (a.transfer == GCOL_TRANSFER_PARAMETRIC) {
    for (size_t i = 0; i < GCOL_TRANSFER_PARAM_COUNT; i++) {
      // A profile holds each term as s15Fixed16.
      if (!near(a.transfer_params[i], b.transfer_params[i], 2e-5)) {
        return false;
      }
    }
  }
  return true;
}

/** Judge one read-back against what was stated: "" when it says nothing
 * false, else why; *complete when it says everything. */
std::string judge(
    const GCOL_Color_Info & want, const GCOL_Color_Info & got, bool * complete) {
  GCOL_Gamut wg{}, gg{};
  const bool w_gamut = gimg_color_stated_gamut(&want, &wg);
  const bool g_gamut = gimg_color_stated_gamut(&got, &gg);
  std::string wrong;
  // Primaries read back must be the ones stated.
  if (got.primaries_stated &&
      (!want.primaries_stated || !same_primaries(want.gamut, got.gamut))) {
    wrong += "primaries it did not state; ";
  }
  // A white read back must be the white stated, or the white of the space
  // the stated primaries name.
  if (got.white_stated) {
    const bool ok = want.white_stated ? same_point(want.gamut.white, got.gamut.white)
                                      : w_gamut && same_point(wg.white, got.gamut.white);
    if (!ok) {
      wrong += "a white point it did not state; ";
    }
  }
  if (got.transfer != GCOL_TRANSFER_UNKNOWN &&
      (want.transfer == GCOL_TRANSFER_UNKNOWN || !same_curve(want, got))) {
    wrong += "a transfer function it did not state; ";
  }
  // Everything: the same gamut (a named space's white standing for an
  // unstated one), a lone white kept, the same curve.
  bool all = true;
  if (w_gamut) {
    all = all && g_gamut && same_primaries(wg, gg) && same_point(wg.white, gg.white);
  }
  else if (want.primaries_stated) {
    all = all && got.primaries_stated && same_primaries(want.gamut, got.gamut);
  }
  if (want.white_stated && !want.primaries_stated) {
    all = all && got.white_stated && same_point(want.gamut.white, got.gamut.white);
  }
  if (want.transfer != GCOL_TRANSFER_UNKNOWN) {
    all = all && got.transfer != GCOL_TRANSFER_UNKNOWN && same_curve(want, got);
  }
  *complete = all;
  return wrong;
}

/** Run the rule over every description for one writer and pixel format. */
void sweep(const char * format, const GIMG_Pixel_Format * pixels,
    size_t * out_complete = nullptr, size_t * out_reported = nullptr) {
  size_t complete_n = 0, reported_n = 0, asked = 0;
  for (const Desc & d : every_description()) {
    SCOPED_TRACE(std::string(format) + ": " + d.name);
    GIMG_Raster * raster = raster_stating(d.info, pixels);
    if (!raster) {
      continue; // The setter refuses it: not a description a raster holds.
    }
    asked++;
    const Saved s = save(raster, format);
    ASSERT_EQ(s.result, GIMG_OK);
    const ReadBack rb = read_back(s.file);
    ASSERT_TRUE(rb.ok) << rb.why;
    bool complete = false;
    const std::string wrong = judge(d.info, rb.info, &complete);
    EXPECT_EQ(wrong, "") << "the file states what the raster did not";
    if (complete) {
      complete_n++;
      EXPECT_EQ(color_warnings(s), 0u) << "all of it was carried";
    }
    else {
      reported_n++;
      EXPECT_EQ(color_warnings(s), 1u)
          << "what was not carried is reported, once";
    }
  }
  EXPECT_GT(asked, 80u) << "the sweep asked too few descriptions";
  if (out_complete) {
    *out_complete = complete_n;
  }
  if (out_reported) {
    *out_reported = reported_n;
  }
}

/** A description of @p named primaries (or none) and a transfer. */
GCOL_Color_Info describe(GCOL_Primaries named, GCOL_Transfer transfer,
    double gamma = 0.0) {
  GCOL_Color_Info ci;
  gcol_color_info_default(&ci);
  if (named != GCOL_PRIMARIES_UNKNOWN) {
    (void)gcol_color_info_set_gamut(&ci, named);
  }
  ci.transfer = transfer;
  ci.gamma_value = gamma;
  if (transfer != GCOL_TRANSFER_UNKNOWN) {
    (void)gcol_transfer_conventions(
        ci.transfer, &ci.reference, &ci.sample_scale, &ci.white_luminance);
  }
  return ci;
}

uint32_t be32(const uint8_t * p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
      ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/** A PNG's colour chunks, in order, space-separated. */
std::string png_color_chunks(const Bytes & png) {
  std::string out;
  for (size_t at = 8; at + 12 <= png.size();) {
    const uint32_t len = be32(&png[at]);
    const std::string type(reinterpret_cast<const char *>(&png[at + 4]), 4);
    if (type == "sRGB" || type == "iCCP" || type == "cHRM" ||
        type == "gAMA" || type == "cICP") {
      out += (out.empty() ? "" : " ") + type;
    }
    if (type == "IEND" || at + 12u + len > png.size()) {
      break;
    }
    at += 12u + len;
  }
  return out;
}

/** The payload of @p png's first chunk of @p type. */
Bytes png_chunk(const Bytes & png, const char * type) {
  for (size_t at = 8; at + 12 <= png.size();) {
    const uint32_t len = be32(&png[at]);
    if (at + 12u + len > png.size()) {
      break;
    }
    if (std::memcmp(&png[at + 4], type, 4) == 0) {
      return Bytes(png.begin() + (long)at + 8, png.begin() + (long)at + 8 + len);
    }
    at += 12u + len;
  }
  return {};
}

} // namespace

// ---------------------------------------------------------------------------
// The rule, every description, every writer
// ---------------------------------------------------------------------------

TEST(ColorOnSave, PngSaysNothingFalseAndReportsWhatItCannotSay) {
  size_t complete = 0, reported = 0;
  sweep("png", &GIMG_PIXEL_RGBA8, &complete, &reported);
  RecordProperty("complete", (int)complete);
  RecordProperty("reported", (int)reported);
  // Every named gamut with every named curve is said whole; what is left is
  // the unnamed gamut with a curve no power or code point states, BT.1886,
  // and the halves no chunk holds alone.
  EXPECT_GE(complete, 50u);
  std::cout << "png: " << complete << " described whole, " << reported
            << " reported\n";
}

TEST(ColorOnSave, AGrayPngSaysNothingFalseEither) {
  sweep("png", &GIMG_PIXEL_GRAY8);
}

TEST(ColorOnSave, JpegSaysNothingFalseAndReportsWhatItCannotSay) {
  sweep("jpeg", &GIMG_PIXEL_RGBA8);
}

TEST(ColorOnSave, AGrayJpegSaysNothingFalseEither) {
  sweep("jpeg", &GIMG_PIXEL_GRAY8);
}

TEST(ColorOnSave, BmpSaysNothingFalseAndReportsWhatItCannotSay) {
  sweep("bmp", &GIMG_PIXEL_RGBA8);
}

TEST(ColorOnSave, AGrayBmpSaysNothingFalseEither) {
  sweep("bmp", &GIMG_PIXEL_GRAY8);
}

TEST(ColorOnSave, TiffSaysNothingFalseAndReportsWhatItCannotSay) {
  sweep("tiff", &GIMG_PIXEL_RGBA8);
}

TEST(ColorOnSave, AGrayTiffSaysNothingFalseEither) {
  sweep("tiff", &GIMG_PIXEL_GRAY8);
}

TEST(ColorOnSave, ASixteenBitTiffSaysNothingFalseEither) {
  sweep("tiff", &GIMG_PIXEL_RGBA16);
}

TEST(ColorOnSave, WebpSaysNothingFalseAndReportsWhatItCannotSay) {
  sweep("webp", &GIMG_PIXEL_RGBA8);
}

TEST(ColorOnSave, GifSaysNothingFalseAndReportsWhatItCannotSay) {
  sweep("gif", &GIMG_PIXEL_RGBA8);
}

TEST(ColorOnSave, IcoSaysNothingFalseAndReportsWhatItCannotSay) {
  sweep("ico", &GIMG_PIXEL_RGBA8);
}

// ---------------------------------------------------------------------------
// PNG
// ---------------------------------------------------------------------------

/**
 * The defect: a Display P3 or BT.2020 raster with the sRGB curve - Display
 * P3's own transfer is the sRGB curve, so this is the common case - was
 * written with an sRGB chunk, which asserts sRGB's primaries, and read back as
 * sRGB without a word. It is written as cICP (12 or 9 with 13, the sRGB
 * curve), which PNG Third Edition puts above every other colour chunk, with
 * cHRM for the gamut and the gAMA 11.3.2.5 gives the sRGB curve beside it for
 * a reader that does not act on cICP. sRGB itself is the control.
 */
TEST(ColorOnSave, PngWritesAWideGamutWithTheSrgbCurveAsCicpNotSrgb) {
  struct Case {
    GCOL_Primaries primaries;
    uint8_t code;
  };
  for (const Case c : {Case{GCOL_PRIMARIES_DISPLAY_P3, 12u},
           Case{GCOL_PRIMARIES_BT2020, 9u}}) {
    SCOPED_TRACE((int)c.code);
    const GCOL_Color_Info ci = describe(c.primaries, GCOL_TRANSFER_SRGB);
    const Saved s = save(raster_stating(ci, &GIMG_PIXEL_RGBA8), "png");
    ASSERT_EQ(s.result, GIMG_OK);
    EXPECT_EQ(png_color_chunks(s.file), "cICP cHRM gAMA");
    EXPECT_EQ(png_chunk(s.file, "cICP"), (Bytes{c.code, 13u, 0u, 1u}));
    const Bytes gama = png_chunk(s.file, "gAMA");
    ASSERT_EQ(gama.size(), 4u);
    EXPECT_EQ(be32(gama.data()), 45455u);
    EXPECT_EQ(color_warnings(s), 0u);
    const ReadBack rb = read_back(s.file);
    ASSERT_TRUE(rb.ok);
    EXPECT_EQ(gcol_gamut_identify(&rb.info.gamut, 0), c.primaries);
    EXPECT_EQ(rb.info.transfer, GCOL_TRANSFER_SRGB);
  }
  const Saved srgb = save(raster_stating(describe(GCOL_PRIMARIES_SRGB,
                                             GCOL_TRANSFER_SRGB),
                              &GIMG_PIXEL_RGBA8),
      "png");
  // The control: the sRGB chunk, with the gAMA and cHRM of 11.3.2.5 Table 17
  // beside it (they were not written before 2026-11-30), and no cICP.
  EXPECT_EQ(png_color_chunks(srgb.file), "sRGB gAMA cHRM") << "the control";
}

/**
 * PQ and HLG were written as cHRM alone: the curve, which is the whole point
 * of an HDR image, was left out without a word. They are cICP's own case
 * (11.3.2.6's examples are exactly these).
 */
TEST(ColorOnSave, PngWritesPqAndHlgAsCicp) {
  for (GCOL_Transfer t : {GCOL_TRANSFER_PQ, GCOL_TRANSFER_HLG}) {
    SCOPED_TRACE((int)t);
    const Saved s = save(raster_stating(describe(GCOL_PRIMARIES_BT2020, t),
                             &GIMG_PIXEL_RGBA8),
        "png");
    EXPECT_EQ(png_color_chunks(s.file), "cICP cHRM");
    EXPECT_EQ(png_chunk(s.file, "cICP"),
        (Bytes{9u, t == GCOL_TRANSFER_PQ ? (uint8_t)16u : (uint8_t)18u, 0u, 1u}));
    EXPECT_EQ(read_back(s.file).info.transfer, t);
    EXPECT_EQ(color_warnings(s), 0u);
  }
}

/**
 * The sRGB curve with no gamut used to be written as an sRGB chunk, which
 * states sRGB's primaries the raster never stated. cICP says the curve and
 * leaves the primaries unspecified (H.273 code 2).
 */
TEST(ColorOnSave, PngWritesTheSrgbCurveAloneAsCicpWithNoPrimaries) {
  const Saved s = save(raster_stating(describe(GCOL_PRIMARIES_UNKNOWN,
                                          GCOL_TRANSFER_SRGB),
                           &GIMG_PIXEL_RGBA8),
      "png");
  EXPECT_EQ(png_color_chunks(s.file), "cICP gAMA");
  EXPECT_EQ(png_chunk(s.file, "cICP"), (Bytes{2u, 13u, 0u, 1u}));
  const ReadBack rb = read_back(s.file);
  EXPECT_FALSE(rb.info.primaries_stated);
  EXPECT_EQ(rb.info.transfer, GCOL_TRANSFER_SRGB);
  EXPECT_EQ(color_warnings(s), 0u);
}

/**
 * A gamut H.273 does not name with a curve no gAMA states: Adobe RGB with the
 * sRGB curve. A profile says it (libs/color tabulates Adobe RGB's colorants),
 * checked to read back as what was asked before it is written.
 */
TEST(ColorOnSave, PngWritesAModelOnlyAProfileStatesAsABuiltProfile) {
  const Saved s = save(raster_stating(describe(GCOL_PRIMARIES_ADOBE_RGB,
                                          GCOL_TRANSFER_SRGB),
                           &GIMG_PIXEL_RGBA8),
      "png");
  EXPECT_EQ(png_color_chunks(s.file), "iCCP");
  const ReadBack rb = read_back(s.file);
  ASSERT_TRUE(rb.ok);
  EXPECT_TRUE(rb.had_profile);
  EXPECT_EQ(gcol_gamut_identify(&rb.info.gamut, 0), GCOL_PRIMARIES_ADOBE_RGB);
  EXPECT_EQ(rb.info.transfer, GCOL_TRANSFER_SRGB);
  EXPECT_EQ(color_warnings(s), 0u);

  // A gray image gets a gray profile (11.3.2.3), which states the white and
  // the curve.  The primaries it cannot hold go in cHRM too, and are reported.
  const Saved gray = save(raster_stating(describe(GCOL_PRIMARIES_ADOBE_RGB,
                                             GCOL_TRANSFER_SRGB),
                              &GIMG_PIXEL_GRAY8),
      "png");
  EXPECT_EQ(png_color_chunks(gray.file), "iCCP cHRM");
  EXPECT_EQ(color_warnings(gray), 1u);
  const ReadBack g = read_back(gray.file);
  ASSERT_TRUE(g.ok);
  EXPECT_TRUE(g.had_profile);
  EXPECT_EQ(g.info.transfer, GCOL_TRANSFER_SRGB);
  EXPECT_TRUE(g.info.white_stated);
}

/**
 * What no chunk can state is reported, and what can be is still written: a
 * gamut with no name and the sRGB curve is stated whole by a profile; a white
 * point alone
 * keeps nothing but its gamma.
 */
TEST(ColorOnSave, PngReportsWhatNoChunkStates) {
  GCOL_Color_Info custom = describe(GCOL_PRIMARIES_UNKNOWN, GCOL_TRANSFER_SRGB);
  custom.gamut = custom_gamut();
  custom.primaries_stated = true;
  custom.white_stated = true;
  const Saved a = save(raster_stating(custom, &GIMG_PIXEL_RGBA8), "png");
  EXPECT_EQ(png_color_chunks(a.file), "iCCP");
  EXPECT_EQ(color_warnings(a), 0u);

  GCOL_Color_Info white =
      describe(GCOL_PRIMARIES_UNKNOWN, GCOL_TRANSFER_GAMMA, 2.2);
  white.gamut.white = {0.3127, 0.3290};
  white.white_stated = true;
  const Saved b = save(raster_stating(white, &GIMG_PIXEL_RGBA8), "png");
  EXPECT_EQ(png_color_chunks(b.file), "gAMA");
  EXPECT_EQ(color_warnings(b), 1u);

  // The control: a gamut and a gamma the pair states, silently.
  const Saved c = save(raster_stating(describe(GCOL_PRIMARIES_DISPLAY_P3,
                                          GCOL_TRANSFER_GAMMA, 2.2),
                           &GIMG_PIXEL_RGBA8),
      "png");
  EXPECT_EQ(png_color_chunks(c.file), "cHRM gAMA");
  EXPECT_EQ(color_warnings(c), 0u);
}

/**
 * A BMP's calibrated header states primaries and no white point. Its cHRM
 * used to carry a white of (0, 0), which no reader can use (this library's
 * own refused it on load); primaries that are a named space's are written
 * with that space's white.
 */
TEST(ColorOnSave, PngGivesPrimariesWithNoWhiteTheirSpacesWhite) {
  GCOL_Color_Info ci =
      describe(GCOL_PRIMARIES_ADOBE_RGB, GCOL_TRANSFER_GAMMA, 2.2);
  ci.white_stated = false;
  ci.gamut.white = {0.0, 0.0};
  const Saved s = save(raster_stating(ci, &GIMG_PIXEL_RGBA8), "png");
  EXPECT_EQ(png_color_chunks(s.file), "cHRM gAMA");
  const Bytes chrm = png_chunk(s.file, "cHRM");
  ASSERT_EQ(chrm.size(), 32u);
  EXPECT_EQ(be32(&chrm[0]), 31270u);
  EXPECT_EQ(be32(&chrm[4]), 32900u);
  EXPECT_EQ(color_warnings(s), 0u);
}

// ---------------------------------------------------------------------------
// BMP
// ---------------------------------------------------------------------------

namespace {

uint32_t le32(const Bytes & b, size_t at) {
  return at + 4 <= b.size()
      ? (uint32_t)b[at] | ((uint32_t)b[at + 1] << 8) |
          ((uint32_t)b[at + 2] << 16) | ((uint32_t)b[at + 3] << 24)
      : 0u;
}

/** A BMP's DIB header size and, for a V4 or V5 one, its bV4CSType as the
 * four characters it is ("sRGB", "MBED", ...), or a number. */
std::string bmp_color_header(const Bytes & bmp) {
  const uint32_t dib = le32(bmp, 14);
  if (dib < 108u) {
    return std::to_string(dib);
  }
  const uint32_t cs = le32(bmp, 14 + 56);
  if (cs == 0u) {
    return std::to_string(dib) + " calibrated";
  }
  std::string four;
  for (int i = 3; i >= 0; i--) {
    four += (char)((cs >> (i * 8)) & 0xFFu);
  }
  return std::to_string(dib) + " " + four;
}

} // namespace

/**
 * The defect, in BMP: LCS_sRGB was written whenever the transfer was the sRGB
 * curve, so a Display P3 or BT.2020 raster was saved as sRGB and read back as
 * sRGB with no warning. A calibrated header states the primaries (it has no
 * white point and its gamma is a power, so the sRGB curve needs a profile,
 * which libs/color builds for neither gamut), and the rest is reported. sRGB
 * itself is the control.
 */
TEST(ColorOnSave, BmpWritesAWideGamutWithTheSrgbCurveAsItsPrimariesNotSrgb) {
  for (GCOL_Primaries p : {GCOL_PRIMARIES_DISPLAY_P3, GCOL_PRIMARIES_BT2020}) {
    SCOPED_TRACE((int)p);
    const Saved s = save(
        raster_stating(describe(p, GCOL_TRANSFER_SRGB), &GIMG_PIXEL_RGBA8),
        "bmp");
    ASSERT_EQ(s.result, GIMG_OK);
    const ReadBack rb = read_back(s.file);
    ASSERT_TRUE(rb.ok);
    if (rb.had_profile) {
      // libs/color has learnt to build this gamut's profile: it is embedded.
      EXPECT_EQ(bmp_color_header(s.file), "124 MBED");
      EXPECT_EQ(color_warnings(s), 0u);
      continue;
    }
    EXPECT_EQ(bmp_color_header(s.file), "108 calibrated");
    EXPECT_EQ(gcol_gamut_identify(&rb.info.gamut, 0), p);
    EXPECT_EQ(rb.info.transfer, GCOL_TRANSFER_UNKNOWN);
    EXPECT_EQ(color_warnings(s), 1u) << "the curve is reported";
  }
  const Saved srgb = save(raster_stating(describe(GCOL_PRIMARIES_SRGB,
                                             GCOL_TRANSFER_SRGB),
                              &GIMG_PIXEL_RGBA8),
      "bmp");
  EXPECT_EQ(bmp_color_header(srgb.file), "108 sRGB") << "the control";
  EXPECT_EQ(color_warnings(srgb), 0u);
}

/**
 * A model only a profile states - Adobe RGB with the sRGB curve - goes in a
 * V5 header as an embedded profile built for it (it used to go out as Adobe's
 * endpoints with no gamma, the curve lost in silence). A model the calibrated
 * header states whole stays one: a named gamut, whose white the reader takes
 * back from the name, with a gamma.
 */
TEST(ColorOnSave, BmpEmbedsABuiltProfileOnlyWhenTheHeaderCannotSayIt) {
  const Saved a = save(raster_stating(describe(GCOL_PRIMARIES_ADOBE_RGB,
                                          GCOL_TRANSFER_SRGB),
                           &GIMG_PIXEL_RGBA8),
      "bmp");
  EXPECT_EQ(bmp_color_header(a.file), "124 MBED");
  const ReadBack rb = read_back(a.file);
  EXPECT_TRUE(rb.had_profile);
  EXPECT_EQ(gcol_gamut_identify(&rb.info.gamut, 0), GCOL_PRIMARIES_ADOBE_RGB);
  EXPECT_EQ(rb.info.transfer, GCOL_TRANSFER_SRGB);
  EXPECT_EQ(color_warnings(a), 0u);

  const Saved b = save(raster_stating(describe(GCOL_PRIMARIES_ADOBE_RGB,
                                          GCOL_TRANSFER_GAMMA, 2.2),
                           &GIMG_PIXEL_RGBA8),
      "bmp");
  EXPECT_EQ(bmp_color_header(b.file), "108 calibrated");
  EXPECT_EQ(color_warnings(b), 0u);

  // An unnamed gamut's white has no place in the header's fields, so a
  // profile states the whole.
  GCOL_Color_Info custom =
      describe(GCOL_PRIMARIES_UNKNOWN, GCOL_TRANSFER_GAMMA, 2.2);
  custom.gamut = custom_gamut();
  custom.primaries_stated = true;
  custom.white_stated = true;
  const Saved c = save(raster_stating(custom, &GIMG_PIXEL_RGBA8), "bmp");
  EXPECT_EQ(bmp_color_header(c.file), "124 MBED");
  EXPECT_EQ(color_warnings(c), 0u);
}

/**
 * RLE24 and Huffman 1D live in an OS/2 header, which has no colour fields.
 * Choosing one dropped the colour header and an embedded profile without a
 * word; it is reported now. A raster stating nothing is the control.
 */
TEST(ColorOnSave, BmpReportsTheColourAnOs2HeaderCannotHold) {
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.bmp_rle = GIMG_BMP_RLE_AUTO;
  opts.bmp_allow_rle24 = 1;
  opts.bmp_palette = GIMG_BMP_PALETTE_NEVER; // RLE24 is for true colour.
  for (bool stated : {true, false}) {
    SCOPED_TRACE(stated);
    // Opaque and flat, so the RLE24 rows come out smaller and are taken.
    GIMG_Raster * r = raster_stating(
        stated ? describe(GCOL_PRIMARIES_ADOBE_RGB, GCOL_TRANSFER_GAMMA, 2.2)
               : describe(GCOL_PRIMARIES_UNKNOWN, GCOL_TRANSFER_UNKNOWN),
        &GIMG_PIXEL_RGBA8);
    ASSERT_NE(r, nullptr);
    uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r));
    for (size_t i = 3; i < gimg_raster_stride_bytes(r) * 16u; i += 4) {
      px[i] = 0xFF;
    }
    const Saved s = save(r, "bmp", GIMG_META_PRESERVE_ALL, &opts);
    ASSERT_EQ(s.result, GIMG_OK);
    ASSERT_EQ(le32(s.file, 14 + 16), 4u) << "RLE24 was chosen";
    EXPECT_EQ(color_warnings(s), stated ? 1u : 0u)
        << (s.said.empty() ? std::string() : s.said[0]);
  }
}

/**
 * A BI_JPEG or BI_PNG wrapper's payload is saved by that format's writer from
 * a copy of the raster, in a save of its own whose report the wrapper threw
 * away, so a JPEG payload that could carry no profile for a Display P3 raster
 * lost it in silence. The nested save's colour loss is the wrapper's now; a
 * PNG payload, which states it (cICP), reports nothing.
 */
TEST(ColorOnSave, BmpReportsTheColourItsWrappedPayloadDropped) {
  for (uint8_t wrapper : {(uint8_t)GIMG_BMP_WRAPPER_JPEG,
           (uint8_t)GIMG_BMP_WRAPPER_PNG}) {
    SCOPED_TRACE((int)wrapper);
    GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
    opts.bmp_wrapper = wrapper;
    GIMG_Raster * r = raster_stating(
        describe(GCOL_PRIMARIES_DISPLAY_P3, GCOL_TRANSFER_SRGB),
        &GIMG_PIXEL_RGBA8);
    ASSERT_NE(r, nullptr);
    uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r));
    for (size_t i = 3; i < gimg_raster_stride_bytes(r) * 16u; i += 4) {
      px[i] = 0xFF;
    }
    const Saved s = save(r, "bmp", GIMG_META_PRESERVE_ALL, &opts);
    ASSERT_EQ(s.result, GIMG_OK);
    const bool jpeg_builds_p3 =
        wrapper == GIMG_BMP_WRAPPER_JPEG && read_back(s.file).had_profile;
    EXPECT_EQ(color_warnings(s),
        wrapper == GIMG_BMP_WRAPPER_JPEG && !jpeg_builds_p3 ? 1u : 0u);
  }
}

// ---------------------------------------------------------------------------
// TIFF
// ---------------------------------------------------------------------------

namespace {

uint16_t le16(const Bytes & b, size_t at) {
  return at + 2 <= b.size() ? (uint16_t)(b[at] | (b[at + 1] << 8)) : 0u;
}

/** IFD0's entry for @p tag in a little-endian classic TIFF: where its values
 * are and how many, or {0, 0}. */
std::pair<size_t, uint32_t> tiff_tag(const Bytes & tif, uint16_t tag) {
  const size_t ifd = le32(tif, 4);
  const uint16_t n = le16(tif, ifd);
  for (uint16_t i = 0; i < n; i++) {
    const size_t e = ifd + 2u + (size_t)i * 12u;
    if (le16(tif, e) == tag) {
      const uint16_t type = le16(tif, e + 2);
      const uint32_t count = le32(tif, e + 4);
      const size_t unit = type == 3 ? 2u : type == 5 ? 8u : 1u;
      return {(size_t)count * unit <= 4u ? e + 8u : (size_t)le32(tif, e + 8),
          count};
    }
  }
  return {0, 0};
}

std::string tiff_color_tags(const Bytes & tif) {
  std::string out;
  for (uint16_t t : {(uint16_t)301, (uint16_t)318, (uint16_t)319,
           (uint16_t)34675}) {
    if (tiff_tag(tif, t).second) {
      out += (out.empty() ? "" : " ") + std::to_string(t);
    }
  }
  return out;
}

} // namespace

/**
 * A TIFF wrote a raster's own profile and nothing else, so every description
 * without one - a Display P3 raster, an sRGB one, a gamma - was dropped
 * without a word. An RGB page now carries a profile built for its model when
 * one can be (sRGB with the sRGB curve: 1032 bytes), and otherwise TIFF 6.0
 * section 20's tags: WhitePoint and PrimaryChromaticities for the gamut, a
 * TransferFunction table for the curve (Display P3 with the sRGB curve, for
 * which libs/color builds no profile).
 */
TEST(ColorOnSave, TiffWritesAProfileOrTheColorimetryTags) {
  const Saved p3 = save(raster_stating(describe(GCOL_PRIMARIES_DISPLAY_P3,
                                           GCOL_TRANSFER_SRGB),
                            &GIMG_PIXEL_RGBA8),
      "tiff");
  ASSERT_EQ(p3.result, GIMG_OK);
  const ReadBack a = read_back(p3.file);
  if (!a.had_profile) {
    EXPECT_EQ(tiff_color_tags(p3.file), "301 318 319");
    EXPECT_EQ(tiff_tag(p3.file, 301).second, 256u) << "2^8 entries, one table";
    EXPECT_EQ(gcol_gamut_identify(&a.info.gamut, 0), GCOL_PRIMARIES_DISPLAY_P3);
    EXPECT_EQ(a.info.transfer, GCOL_TRANSFER_SRGB);
  }
  EXPECT_EQ(color_warnings(p3), 0u);

  const Saved srgb = save(raster_stating(describe(GCOL_PRIMARIES_SRGB,
                                             GCOL_TRANSFER_SRGB),
                              &GIMG_PIXEL_RGBA8),
      "tiff");
  EXPECT_EQ(tiff_color_tags(srgb.file), "34675");
  EXPECT_EQ(tiff_tag(srgb.file, 34675).second, 1032u);
  const ReadBack b = read_back(srgb.file);
  EXPECT_TRUE(b.had_profile);
  EXPECT_EQ(b.info.transfer, GCOL_TRANSFER_SRGB);
  EXPECT_EQ(color_warnings(srgb), 0u);

  // A gray page gets no RGB profile; the table states its curve.
  const Saved gray = save(raster_stating(describe(GCOL_PRIMARIES_UNKNOWN,
                                             GCOL_TRANSFER_GAMMA, 1.8),
                              &GIMG_PIXEL_GRAY16),
      "tiff");
  EXPECT_EQ(tiff_color_tags(gray.file), "301");
  EXPECT_EQ(tiff_tag(gray.file, 301).second, 65536u) << "2^16 entries";
  const ReadBack c = read_back(gray.file);
  EXPECT_EQ(c.info.transfer, GCOL_TRANSFER_GAMMA);
  EXPECT_NEAR(c.info.gamma_value, 1.8, 0.001);
  EXPECT_EQ(color_warnings(gray), 0u);
}

/**
 * Section 20 gives a page with WhitePoint or PrimaryChromaticities and no
 * TransferFunction a default curve, a gamma of 2.2, which the reader applies.
 * So a gamut with no curve cannot be written as either tag - the file would
 * state a curve the raster did not - and goes out as none of the three, the
 * description reported; until 2026-11-30 its white point was written alone,
 * on the reasoning that only the pair implies the curve. On a separated page
 * no tag applies and the whole description is reported.
 */
TEST(ColorOnSave, TiffWritesNoColorimetricTagThatWouldImplyACurve) {
  GCOL_Color_Info ci = describe(GCOL_PRIMARIES_DISPLAY_P3, GCOL_TRANSFER_UNKNOWN);
  const Saved s = save(raster_stating(ci, &GIMG_PIXEL_RGBA8), "tiff");
  EXPECT_EQ(tiff_color_tags(s.file), "");
  EXPECT_EQ(color_warnings(s), 1u);
  const ReadBack b = read_back(s.file);
  EXPECT_EQ(b.info.transfer, GCOL_TRANSFER_UNKNOWN) << "no curve read back";
  // A white alone and primaries alone go the same way on a gray page.
  GCOL_Color_Info white;
  gcol_color_info_default(&white);
  white.gamut.white = {0.3127, 0.3290};
  white.white_stated = true;
  const Saved w = save(raster_stating(white, &GIMG_PIXEL_GRAY8), "tiff");
  ASSERT_EQ(w.result, GIMG_OK);
  EXPECT_EQ(tiff_color_tags(w.file), "");
  EXPECT_EQ(color_warnings(w), 1u);

  GCOL_Color_Info ink = describe(GCOL_PRIMARIES_ADOBE_RGB, GCOL_TRANSFER_GAMMA, 2.2);
  ink.cmyk_polarity = GCOL_CMYK_POLARITY_REFLECTION;
  const Saved k = save(raster_stating(ink, &GIMG_PIXEL_CMYK8), "tiff");
  ASSERT_EQ(k.result, GIMG_OK);
  EXPECT_EQ(tiff_color_tags(k.file), "");
  EXPECT_EQ(color_warnings(k), 1u);
}

/**
 * The reader names a TransferFunction only when every entry is within one of
 * a named curve's or a power curve's own table; any other table is the
 * sampled curve it is (fitting a function to it would invent one), and is
 * written back entry for entry.
 */
TEST(ColorOnSave, TiffNamesATransferTableOnlyWhereItIsThatCurve) {
  const Saved s = save(raster_stating(describe(GCOL_PRIMARIES_UNKNOWN,
                                          GCOL_TRANSFER_SRGB),
                           &GIMG_PIXEL_RGBA8),
      "tiff");
  ASSERT_EQ(read_back(s.file).info.transfer, GCOL_TRANSFER_SRGB) << "control";
  const auto [at, count] = tiff_tag(s.file, 301);
  ASSERT_EQ(count, 256u);
  for (int delta : {1, 2}) {
    Bytes bent = s.file;
    const size_t e = at + 2u * 128u;
    const uint16_t v = (uint16_t)(le16(bent, e) + delta);
    bent[e] = (uint8_t)(v & 0xFF);
    bent[e + 1] = (uint8_t)(v >> 8);
    EXPECT_EQ(read_back(bent).info.transfer,
        delta == 1 ? GCOL_TRANSFER_SRGB : GCOL_TRANSFER_SAMPLED)
        << "one entry off by " << delta;
  }
}

namespace {

/** Save @p info on a raster of @p format as TIFF, load it, and return the
 * TransferFunction entries of the file saved from the loaded document. */
std::vector<uint16_t> tiff_table_after(const GCOL_Color_Info & info,
    const GIMG_Pixel_Format * format, Saved * first) {
  *first = save(raster_stating(info, format), "tiff");
  GIMG_Stream * in = nullptr;
  GIMG_Doc * doc = nullptr;
  std::vector<uint16_t> table;
  if (first->result != GIMG_OK ||
      gimg_stream_create_memory(
          first->file.data(), first->file.size(), &in) != GIMG_OK) {
    return table;
  }
  GIMG_Raster * raster = nullptr;
  if (gimg_doc_load(in, nullptr, nullptr, &doc) == GIMG_OK &&
      gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &raster) == GIMG_OK) {
    const Saved again = save(raster, "tiff");
    const auto [at, count] = tiff_tag(again.file, 301);
    for (size_t k = 0; k < count; k++) {
      table.push_back(le16(again.file, at + 2u * k));
    }
  }
  else if (raster) {
    gimg_raster_destroy(raster);
  }
  gimg_doc_destroy(doc);
  gimg_stream_destroy(in);
  return table;
}

} // namespace

/**
 * A sampled curve goes out as its own entries, and three that differ as three
 * tables: what a table states survives a load and a save.
 */
TEST(ColorOnSave, TiffWritesASampledCurveAsItsTable) {
  static uint16_t odd[256], steep[256];
  for (unsigned i = 0; i < 256u; i++) {
    const double x = i / 255.0;
    odd[i] = (uint16_t)std::lround(65535.0 * x * x * (3.0 - 2.0 * x));
    steep[i] = (uint16_t)std::lround(65535.0 * x * x * x * x * x * x);
  }
  GCOL_Color_Info one;
  gcol_color_info_default(&one);
  one.transfer = GCOL_TRANSFER_SAMPLED;
  one.transfer_samples = odd;
  one.transfer_sample_count = 256u;
  Saved s;
  std::vector<uint16_t> got = tiff_table_after(one, &GIMG_PIXEL_RGBA8, &s);
  EXPECT_EQ(color_warnings(s), 0u);
  ASSERT_EQ(got.size(), 256u);
  for (unsigned i = 0; i < 256u; i++) {
    ASSERT_EQ(got[i], odd[i]) << i;
  }

  GCOL_Color_Info each;
  gcol_color_info_default(&each);
  each.transfer = GCOL_TRANSFER_PER_CHANNEL;
  each.channel_curves[0].transfer = GCOL_TRANSFER_SRGB;
  for (unsigned c = 1; c < 3u; c++) {
    each.channel_curves[c].transfer = GCOL_TRANSFER_SAMPLED;
    each.channel_curves[c].samples = c == 1u ? odd : steep;
    each.channel_curves[c].sample_count = 256u;
  }
  got = tiff_table_after(each, &GIMG_PIXEL_RGBA8, &s);
  EXPECT_EQ(color_warnings(s), 0u);
  ASSERT_EQ(got.size(), 768u);
  for (unsigned i = 0; i < 256u; i++) {
    ASSERT_EQ(got[256u + i], odd[i]) << i;
    ASSERT_EQ(got[512u + i], steep[i]) << i;
  }
}

// ---------------------------------------------------------------------------
// WebP
// ---------------------------------------------------------------------------

namespace {

/** The four-character codes of a WebP's chunks, space-separated. */
std::string webp_chunks(const Bytes & webp) {
  std::string out;
  for (size_t at = 12; at + 8 <= webp.size();) {
    out += (out.empty() ? "" : " ") +
        std::string(reinterpret_cast<const char *>(&webp[at]), 4);
    const uint32_t len = le32(webp, at + 4);
    at += 8u + len + (len & 1u);
  }
  return out;
}

} // namespace

/**
 * ICCP is the only colour statement a WebP has, and the writer used to copy a
 * raster's profile and nothing else: an sRGB or Adobe RGB raster stating its
 * model without one was written untagged, without a word. It now gets a
 * profile built for it, as a JPEG does; one no profile can be built for
 * (Display P3, as of 2026-11-30) is reported.
 */
TEST(ColorOnSave, WebpCarriesAModelAsABuiltProfileAndReportsWhatItCannot) {
  const Saved s = save(raster_stating(describe(GCOL_PRIMARIES_SRGB,
                                          GCOL_TRANSFER_SRGB),
                           &GIMG_PIXEL_RGBA8),
      "webp");
  ASSERT_EQ(s.result, GIMG_OK);
  EXPECT_EQ(webp_chunks(s.file).rfind("VP8X ICCP", 0), 0u) << webp_chunks(s.file);
  const ReadBack rb = read_back(s.file);
  EXPECT_TRUE(rb.had_profile);
  EXPECT_EQ(gcol_gamut_identify(&rb.info.gamut, 0), GCOL_PRIMARIES_SRGB);
  EXPECT_EQ(rb.info.transfer, GCOL_TRANSFER_SRGB);
  EXPECT_EQ(color_warnings(s), 0u);

  const Saved p3 = save(raster_stating(describe(GCOL_PRIMARIES_DISPLAY_P3,
                                           GCOL_TRANSFER_SRGB),
                            &GIMG_PIXEL_RGBA8),
      "webp");
  if (!read_back(p3.file).had_profile) {
    EXPECT_EQ(webp_chunks(p3.file).find("ICCP"), std::string::npos);
    EXPECT_EQ(color_warnings(p3), 1u);
  }

  // KEEP_COMMON_ONLY keeps color, as it does in every writer (the policy
  // removes Exif, XMP, comments, text and other blocks, and keeps the
  // profile): the ICCP is written, built for a model as for PRESERVE_ALL.
  // Until 2026-11-30 this writer alone wrote none under it, and reported it.
  const Saved common = save(raster_stating(describe(GCOL_PRIMARIES_SRGB,
                                               GCOL_TRANSFER_SRGB),
                                &GIMG_PIXEL_RGBA8),
      "webp", GIMG_META_KEEP_COMMON_ONLY);
  ASSERT_EQ(common.result, GIMG_OK);
  EXPECT_EQ(webp_chunks(common.file).rfind("VP8X ICCP", 0), 0u)
      << webp_chunks(common.file);
  EXPECT_EQ(color_warnings(common), 0u);
  const ReadBack cb = read_back(common.file);
  EXPECT_TRUE(cb.had_profile);
  EXPECT_EQ(cb.info.transfer, GCOL_TRANSFER_SRGB);
  // DROP_ALL asked for it: nothing reported.
  const Saved drop = save(raster_stating(describe(GCOL_PRIMARIES_SRGB,
                                             GCOL_TRANSFER_SRGB),
                              &GIMG_PIXEL_RGBA8),
      "webp", GIMG_META_DROP_ALL);
  EXPECT_EQ(color_warnings(drop), 0u);
}

/**
 * A metadata policy means the same in every writer. GIMG_META_KEEP_COMMON_ONLY
 * removes Exif, XMP, comments, text and other blocks, background color and
 * pixel aspect ratio, and keeps the resolution, the description and the
 * color (api-options.md, "What a policy asks to remove"); so a raster's
 * color reads back the same under it as under PRESERVE_ALL, from every
 * writer, with nothing reported. The WebP writer alone wrote no ICCP under it
 * until 2026-11-30 - a still image and an animation alike.
 */
TEST(ColorOnSave, EveryWriterKeepsColorUnderKeepCommonOnly) {
  const GCOL_Color_Info adobe =
      describe(GCOL_PRIMARIES_ADOBE_RGB, GCOL_TRANSFER_SRGB);
  for (const char * format : {"png", "jpeg", "bmp", "tiff", "webp", "gif", "ico"}) {
    SCOPED_TRACE(format);
    const Saved all = save(raster_stating(adobe, &GIMG_PIXEL_RGBA8), format);
    const Saved common = save(raster_stating(adobe, &GIMG_PIXEL_RGBA8), format,
        GIMG_META_KEEP_COMMON_ONLY);
    ASSERT_EQ(all.result, GIMG_OK);
    ASSERT_EQ(common.result, GIMG_OK);
    EXPECT_EQ(color_warnings(common), color_warnings(all));
    EXPECT_EQ(color_warnings(common), 0u);
    const ReadBack a = read_back(all.file);
    const ReadBack c = read_back(common.file);
    ASSERT_TRUE(a.ok && c.ok);
    EXPECT_EQ(c.had_profile, a.had_profile);
    EXPECT_EQ(gcol_gamut_identify(&c.info.gamut, GCOL_GAMUT_TOLERANCE_DEFAULT),
        GCOL_PRIMARIES_ADOBE_RGB);
    EXPECT_EQ(c.info.transfer, GCOL_TRANSFER_SRGB);
  }
  // An animated WebP writes its ICCP under the policy too.
  const Saved anim = save_frames({raster_stating(adobe, &GIMG_PIXEL_RGBA8),
                                     raster_stating(adobe, &GIMG_PIXEL_RGBA8)},
      "webp", GIMG_META_KEEP_COMMON_ONLY);
  ASSERT_EQ(anim.result, GIMG_OK);
  EXPECT_NE(webp_chunks(anim.file).find("ICCP"), std::string::npos)
      << webp_chunks(anim.file);
  EXPECT_EQ(color_warnings(anim), 0u);
}

// ---------------------------------------------------------------------------
// GIF
// ---------------------------------------------------------------------------

/**
 * GIF89a has no colour statement of its own; ICC.1:2010 Annex B.5 gives one,
 * an Application Extension "ICCRGBG1" "012" holding the profile, which
 * ImageMagick writes and reads. The writer used to report a raster's profile
 * dropped and leave a model out in silence. It now writes the extension - the
 * raster's profile, or one built for its model - and the reader puts the
 * profile on every frame. A model no profile can be built for is reported.
 */
TEST(ColorOnSave, GifCarriesAProfileInAnIccrgbg1Extension) {
  const Saved s = save(raster_stating(describe(GCOL_PRIMARIES_SRGB,
                                          GCOL_TRANSFER_SRGB),
                           &GIMG_PIXEL_RGBA8),
      "gif");
  ASSERT_EQ(s.result, GIMG_OK);
  const std::string text(s.file.begin(), s.file.end());
  const size_t at = text.find("\x21\xff\x0bICCRGBG1012");
  ASSERT_NE(at, std::string::npos);
  EXPECT_LT(at, text.find('\x2c')) << "before the first image";
  const ReadBack rb = read_back(s.file);
  EXPECT_TRUE(rb.had_profile);
  EXPECT_EQ(rb.info.transfer, GCOL_TRANSFER_SRGB);
  EXPECT_EQ(color_warnings(s), 0u);

  const Saved drop = save(raster_stating(describe(GCOL_PRIMARIES_SRGB,
                                             GCOL_TRANSFER_SRGB),
                              &GIMG_PIXEL_RGBA8),
      "gif", GIMG_META_DROP_ALL);
  EXPECT_EQ(std::string(drop.file.begin(), drop.file.end()).find("ICCRGBG1"),
      std::string::npos);
  EXPECT_EQ(color_warnings(drop), 0u);

  const Saved p3 = save(raster_stating(describe(GCOL_PRIMARIES_DISPLAY_P3,
                                           GCOL_TRANSFER_SRGB),
                            &GIMG_PIXEL_RGBA8),
      "gif");
  if (!read_back(p3.file).had_profile) {
    EXPECT_EQ(color_warnings(p3), 1u);
  }
}

/**
 * A GIF holds one profile, which describes every frame (ICC.1:2010 Annex
 * B.5). A later frame whose color would be written otherwise - another model,
 * or a model when the first frame stated none - is reported once; until
 * 2026-11-30 it was written under the first frame's profile without a word.
 * Frames that agree, and a later frame that states nothing, are not reported,
 * and neither is anything under a policy that drops color.
 */
TEST(ColorOnSave, GifReportsALaterFrameWhoseColorIsNotTheFilesProfile) {
  const GCOL_Color_Info srgb = describe(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SRGB);
  const GCOL_Color_Info adobe =
      describe(GCOL_PRIMARIES_ADOBE_RGB, GCOL_TRANSFER_SRGB);
  const char * const kOther = "a frame after the first states a color";

  const Saved differ = save_frames({raster_stating(srgb, &GIMG_PIXEL_RGBA8),
                                       raster_stating(adobe, &GIMG_PIXEL_RGBA8)},
      "gif");
  ASSERT_EQ(differ.result, GIMG_OK);
  EXPECT_EQ(iccrgbg1_count(differ.file), 1u) << "one profile: the first frame's";
  EXPECT_EQ(color_warnings(differ), 1u);
  EXPECT_TRUE(said(differ, kOther));

  const Saved late = save_frames({raster_stating_nothing(),
                                     raster_stating(srgb, &GIMG_PIXEL_RGBA8)},
      "gif");
  ASSERT_EQ(late.result, GIMG_OK);
  EXPECT_EQ(iccrgbg1_count(late.file), 0u);
  EXPECT_EQ(color_warnings(late), 1u);
  EXPECT_TRUE(said(late, kOther));

  // The controls: frames that agree, and a later frame stating nothing.
  const Saved same = save_frames({raster_stating(srgb, &GIMG_PIXEL_RGBA8),
                                     raster_stating(srgb, &GIMG_PIXEL_RGBA8),
                                     raster_stating(srgb, &GIMG_PIXEL_RGBA8)},
      "gif");
  ASSERT_EQ(same.result, GIMG_OK);
  EXPECT_EQ(iccrgbg1_count(same.file), 1u);
  EXPECT_EQ(color_warnings(same), 0u);
  const Saved quiet = save_frames({raster_stating(srgb, &GIMG_PIXEL_RGBA8),
                                      raster_stating_nothing()},
      "gif");
  EXPECT_EQ(color_warnings(quiet), 0u);
  // A policy that drops color asked for it.
  for (GIMG_Meta_Policy p : {GIMG_META_DROP_ALL, GIMG_META_KEEP_RAW_ONLY}) {
    const Saved dropped = save_frames({raster_stating(srgb, &GIMG_PIXEL_RGBA8),
                                          raster_stating(adobe, &GIMG_PIXEL_RGBA8)},
        "gif", p);
    EXPECT_EQ(color_warnings(dropped), 0u) << (int)p;
  }

  // A GIF read back carries its profile on every frame, so a round trip of
  // the file is the same profile throughout and says nothing.
  GIMG_Stream * in = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(same.file.data(), same.file.size(), &in),
      GIMG_OK);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(in, nullptr, nullptr, &doc), GIMG_OK);
  ASSERT_EQ(gimg_doc_item_count(doc), 3u);
  std::vector<GIMG_Raster *> frames;
  for (size_t i = 0; i < 3; i++) {
    GIMG_Raster * r = nullptr;
    ASSERT_EQ(gimg_item_decode(gimg_doc_item(doc, i), nullptr, &r), GIMG_OK);
    frames.push_back(r);
  }
  gimg_doc_destroy(doc);
  gimg_stream_destroy(in);
  const Saved again = save_frames(frames, "gif");
  ASSERT_EQ(again.result, GIMG_OK);
  EXPECT_EQ(iccrgbg1_count(again.file), 1u);
  EXPECT_EQ(color_warnings(again), 0u);
}

/**
 * An extension whose data is not a profile is left out with a load warning,
 * as a damaged profile is in every other codec, and the image still loads.
 */
TEST(ColorOnSave, GifLeavesOutAnIccrgbg1ExtensionThatIsNotAProfile) {
  const Saved s = save(raster_stating(describe(GCOL_PRIMARIES_SRGB,
                                          GCOL_TRANSFER_SRGB),
                           &GIMG_PIXEL_RGBA8),
      "gif");
  Bytes bent = s.file;
  const std::string text(bent.begin(), bent.end());
  const size_t at = text.find("ICCRGBG1012");
  ASSERT_NE(at, std::string::npos);
  bent[at + 11 + 1 + 36] ^= 0xFF; // 'acsp' at profile offset 36.
  GIMG_Stream * in = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(bent.data(), bent.size(), &in), GIMG_OK);
  GIMG_Diagnostics diags = GIMG_DIAGNOSTICS_INIT;
  GIMG_Load_Options lo = GIMG_LOAD_OPTIONS_INIT;
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(in, &lo, &diags, &doc), GIMG_OK);
  GIMG_Raster * r = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &r), GIMG_OK);
  EXPECT_EQ(gimg_raster_color_info_const(r)->icc_size, 0u);
  EXPECT_GE(diags.count, 1u);
  gimg_raster_destroy(r);
  gimg_doc_destroy(doc);
  gimg_diagnostics_destroy(&diags);
  gimg_stream_destroy(in);
}

// ---------------------------------------------------------------------------
// ICO
// ---------------------------------------------------------------------------

/**
 * An icon's DIB payload is a BITMAPINFOHEADER, which has no colour fields; a
 * PNG payload states colour as a PNG does. Under GIMG_ICO_PAYLOAD_AUTO a small
 * opaque raster used to be written as a DIB, its profile reported dropped and
 * a colour model left out in silence; one that states its colour is now
 * written as PNG and carries it. GIMG_ICO_PAYLOAD_DIB, asked for, reports the
 * loss. A raster stating nothing is still a DIB.
 */
TEST(ColorOnSave, IcoCarriesColourInAPngPayloadAndReportsADibs) {
  auto payload_is_png = [](const Bytes & ico) {
    const size_t at = le32(ico, 6 + 12);
    return at + 8 <= ico.size() && ico[at] == 0x89 && ico[at + 1] == 'P';
  };
  const Saved s = save(raster_stating(describe(GCOL_PRIMARIES_DISPLAY_P3,
                                          GCOL_TRANSFER_SRGB),
                           &GIMG_PIXEL_RGBA8),
      "ico");
  ASSERT_EQ(s.result, GIMG_OK);
  EXPECT_TRUE(payload_is_png(s.file));
  const ReadBack rb = read_back(s.file);
  EXPECT_EQ(gcol_gamut_identify(&rb.info.gamut, 0), GCOL_PRIMARIES_DISPLAY_P3);
  EXPECT_EQ(rb.info.transfer, GCOL_TRANSFER_SRGB);
  EXPECT_EQ(color_warnings(s), 0u);

  const Saved bare = save(raster_stating(describe(GCOL_PRIMARIES_UNKNOWN,
                                             GCOL_TRANSFER_UNKNOWN),
                              &GIMG_PIXEL_RGBA8),
      "ico");
  EXPECT_FALSE(payload_is_png(bare.file)) << "nothing stated: still a DIB";

  GIMG_Save_Options dib = GIMG_SAVE_OPTIONS_INIT;
  dib.ico_payload = GIMG_ICO_PAYLOAD_DIB;
  const Saved d = save(raster_stating(describe(GCOL_PRIMARIES_SRGB,
                                          GCOL_TRANSFER_SRGB),
                           &GIMG_PIXEL_RGBA8),
      "ico", GIMG_META_PRESERVE_ALL, &dib);
  EXPECT_FALSE(payload_is_png(d.file));
  EXPECT_EQ(color_warnings(d), 1u);

  // A PNG payload is saved under the icon's policy: it used to be saved
  // under PRESERVE_ALL, so a DROP_ALL icon large enough for a PNG payload
  // carried its profile anyway.
  GIMG_Raster * big = nullptr;
  ASSERT_EQ(gimg_raster_create(
                200, 2, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0, &big),
      GIMG_OK);
  std::memset(gimg_raster_pixels(big), 0xFF, gimg_raster_stride_bytes(big) * 2u);
  const GCOL_Color_Info srgb = describe(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SRGB);
  ASSERT_EQ(gimg_raster_set_color_info(big, &srgb), GIMG_OK);
  const Saved dropped = save(big, "ico", GIMG_META_DROP_ALL);
  ASSERT_EQ(dropped.result, GIMG_OK);
  EXPECT_TRUE(payload_is_png(dropped.file));
  const std::string text(dropped.file.begin(), dropped.file.end());
  EXPECT_EQ(text.find("sRGB"), std::string::npos) << "no colour chunk";
  EXPECT_EQ(color_warnings(dropped), 0u);
}

// ---------------------------------------------------------------------------
// What other readers make of the files
// ---------------------------------------------------------------------------

namespace {

/** tests/out/color-on-save, spelled without ".." so a recording keys it the
 * same way however it is reached. */
std::string out_dir() {
  return (std::filesystem::path(GIMG_TEST_OUT_PNG).parent_path() /
      "color-on-save")
      .string();
}

/** Write @p file as out_dir()/@p name and return its path. */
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

} // namespace

ORACLE_SENTINEL(ColorOnSave, exiftool)
ORACLE_SENTINEL(ColorOnSave, imagemagick)
ORACLE_SENTINEL(ColorOnSave, pillow)

namespace {

/** @p text split into the sections that begin with a line starting with
 * @p mark, keyed by the file name (the last path component) on that line. */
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

/** The value exiftool -s -G1 gave @p tag in @p group, or "<absent>". */
std::string exif_tag(const std::string & section, const std::string & group,
    const std::string & tag) {
  std::istringstream in(section);
  std::string line;
  while (std::getline(in, line)) {
    if (line.rfind("[" + group + "]", 0) != 0) {
      continue;
    }
    const size_t colon = line.find(" : ");
    std::string name = line.substr(group.size() + 2, colon - group.size() - 2);
    name.erase(0, name.find_first_not_of(' '));
    name.erase(name.find_last_not_of(' ') + 1);
    if (colon != std::string::npos && name == tag) {
      return line.substr(colon + 3);
    }
  }
  return "<absent>";
}

bool has(const std::string & text, const std::string & needle) {
  return text.find(needle) != std::string::npos;
}

} // namespace

/**
 * What exiftool, ImageMagick (libpng) and Pillow read the PNG files as.
 *
 * Before, the Display P3 file carried an sRGB chunk, and all three said sRGB:
 * exiftool an SRGBRendering, ImageMagick "png:sRGB", Pillow {'srgb': 0}. Now
 * exiftool, which reads cICP, names the gamut and curve from the code points;
 * ImageMagick 7.1.1-43 and Pillow 11.1.0 do not act on cICP and read the
 * fallback chunks beside it, which say the same gamut and the sRGB curve's
 * gamma - so no reader takes it for sRGB. libpng reads every file without a
 * warning. The sRGB raster is the control: every reader still says sRGB.
 */
TEST(ColorOnSave, PngReadersReadEachFileAsTheRasterDescribedIt) {
  for (const char * ref : {"exiftool", "imagemagick", "pillow"}) {
    if (!oracle_gate::reachable(ref)) {
      GTEST_SKIP() << "the sentinel for " << ref << " has failed the run";
    }
  }
  struct F {
    const char * name;
    GCOL_Color_Info ci;
  };
  const F files[] = {
      {"p3_srgb.png", describe(GCOL_PRIMARIES_DISPLAY_P3, GCOL_TRANSFER_SRGB)},
      {"bt2020_pq.png", describe(GCOL_PRIMARIES_BT2020, GCOL_TRANSFER_PQ)},
      {"srgb_curve.png", describe(GCOL_PRIMARIES_UNKNOWN, GCOL_TRANSFER_SRGB)},
      {"adobe_srgb.png", describe(GCOL_PRIMARIES_ADOBE_RGB, GCOL_TRANSFER_SRGB)},
      {"srgb.png", describe(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SRGB)},
  };
  std::vector<std::string> paths;
  for (const F & f : files) {
    const Saved s = save(raster_stating(f.ci, &GIMG_PIXEL_RGBA8), "png");
    ASSERT_EQ(s.result, GIMG_OK) << f.name;
    paths.push_back(put(f.name, s.file));
  }

  std::vector<std::string> ex = {"exiftool", "-a", "-G1", "-s"};
  ex.insert(ex.end(), paths.begin(), paths.end());
  const auto et = sections(ask("exiftool", ex, paths, "png"), "======== ");
  ASSERT_EQ(et.size(), 5u) << "exiftool read every file";
  EXPECT_EQ(exif_tag(et.at("p3_srgb.png"), "PNG-cICP", "ColorPrimaries"),
      "SMPTE EG 432-1");
  EXPECT_EQ(exif_tag(et.at("p3_srgb.png"), "PNG-cICP", "TransferCharacteristics"),
      "sRGB or sYCC");
  EXPECT_EQ(exif_tag(et.at("p3_srgb.png"), "PNG", "RedX"), "0.68");
  EXPECT_EQ(exif_tag(et.at("p3_srgb.png"), "PNG", "SRGBRendering"), "<absent>");
  EXPECT_EQ(exif_tag(et.at("bt2020_pq.png"), "PNG-cICP", "ColorPrimaries"),
      "BT.2020, BT.2100");
  EXPECT_EQ(exif_tag(et.at("bt2020_pq.png"), "PNG-cICP", "TransferCharacteristics"),
      "SMPTE ST 2084, ITU BT.2100 PQ");
  EXPECT_EQ(exif_tag(et.at("srgb_curve.png"), "PNG-cICP", "ColorPrimaries"),
      "Unspecified");
  EXPECT_EQ(exif_tag(et.at("srgb_curve.png"), "PNG", "SRGBRendering"), "<absent>");
  EXPECT_EQ(exif_tag(et.at("adobe_srgb.png"), "ICC_Profile", "ProfileDescription"),
      "Adobe RGB (1998), sRGB curve");
  EXPECT_EQ(exif_tag(et.at("srgb.png"), "PNG", "SRGBRendering"), "Perceptual")
      << "the control";

  std::vector<std::string> im = {"magick", "identify", "-verbose"};
  im.insert(im.end(), paths.begin(), paths.end());
  const auto ims = sections(ask("imagemagick", im, paths, "png"), "  Filename: ");
  ASSERT_EQ(ims.size(), 5u) << "ImageMagick read every file";
  for (const auto & [name, text] : ims) {
    SCOPED_TRACE(name);
    EXPECT_FALSE(has(text, "arning")) << "libpng said nothing about the file";
    EXPECT_EQ(has(text, "png:sRGB"), name == "srgb.png");
  }
  EXPECT_TRUE(has(ims.at("p3_srgb.png"), "red primary: (0.68,0.32"));
  EXPECT_TRUE(has(ims.at("p3_srgb.png"), "Gamma: 0.45455"));
  EXPECT_TRUE(has(ims.at("bt2020_pq.png"), "red primary: (0.708,0.292"));
  EXPECT_TRUE(has(ims.at("adobe_srgb.png"), "icc:description: Adobe RGB (1998), sRGB curve"));

  const std::string py =
      "import sys\nfrom PIL import Image\nfor p in sys.argv[1:]:\n"
      "  im = Image.open(p); im.load()\n"
      "  i = im.info\n"
      "  print(p.split('/')[-1], 'srgb' in i, i.get('chromaticity'),"
      " i.get('gamma'), len(i.get('icc_profile', b'')))\n";
  const std::string script = put("pillow_color.py", Bytes(py.begin(), py.end()));
  std::vector<std::string> pa = {"python3", script};
  pa.insert(pa.end(), paths.begin(), paths.end());
  std::vector<std::string> pin = paths;
  pin.push_back(script);
  const std::string pil = ask("pillow", pa, pin, "png");
  EXPECT_TRUE(has(pil, "p3_srgb.png False (0.3127, 0.329, 0.68, 0.32, 0.265, "
                       "0.69, 0.15, 0.06) 0.45455 0"))
      << pil;
  EXPECT_TRUE(has(pil, "bt2020_pq.png False (0.3127, 0.329, 0.708, 0.292, "
                       "0.17, 0.797, 0.131, 0.046) None 0"))
      << pil;
  EXPECT_TRUE(has(pil, "srgb_curve.png False None 0.45455 0")) << pil;
  EXPECT_TRUE(has(pil, "adobe_srgb.png False None None 1056")) << pil;
  // The control. Since 2026-11-30 the sRGB chunk has Table 17's gAMA and
  // cHRM beside it (PngReadersReadTheSrgbChunkWithItsCompanionsAsAlone),
  // which Pillow reports too; before, "srgb.png True None None 0".
  EXPECT_TRUE(has(pil, "srgb.png True (0.3127, 0.329, 0.64, 0.33, 0.3, 0.6, "
                       "0.15, 0.06) 0.45455 0"))
      << pil << "the control";
}

namespace {

/** @p png with every gAMA and cHRM chunk taken out, whole. */
Bytes without_gama_and_chrm(const Bytes & png) {
  Bytes out(png.begin(), png.begin() + 8);
  for (size_t at = 8; at + 12 <= png.size();) {
    const uint32_t len = be32(&png[at]);
    if (at + 12u + len > png.size()) {
      break;
    }
    if (std::memcmp(&png[at + 4], "gAMA", 4) != 0 &&
        std::memcmp(&png[at + 4], "cHRM", 4) != 0) {
      out.insert(out.end(), png.begin() + (long)at,
          png.begin() + (long)(at + 12u + len));
    }
    at += 12u + len;
  }
  return out;
}

/** The line of @p text that begins (after its indent) with @p key, or
 * "<absent>". */
std::string line_of(const std::string & text, const std::string & key) {
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    const size_t from = line.find_first_not_of(' ');
    if (from != std::string::npos && line.compare(from, key.size(), key) == 0) {
      return line.substr(from);
    }
  }
  return "<absent>";
}

/** The segment of @p text, split at ';' (the oracle's argv may not carry a
 * newline), that begins with @p key, or "<absent>". */
std::string segment_of(const std::string & text, const std::string & key) {
  std::istringstream in(text);
  std::string seg;
  while (std::getline(in, seg, ';')) {
    if (seg.compare(0, key.size(), key) == 0) {
      return seg;
    }
  }
  return "<absent>";
}

} // namespace

/**
 * The gAMA and cHRM written beside an sRGB chunk (PNG 11.3.2.5, Table 17's
 * values) as the readers read them, each file beside the same file with the
 * two taken out - the sRGB chunk alone, as written until 2026-11-30. Every
 * rendering intent in color, and gray. Measured with the pinned references
 * (and pngcheck 3.0.3, outside the image: no errors in either):
 *
 * - exiftool 13.25: the same SRGBRendering, and now Gamma 2.2 and the
 *   chromaticities as well.
 * - ImageMagick 7.1.1-43 (libpng): the same colorspace, the same png:sRGB
 *   intent, no warning from libpng, and the same pixel converted to linear
 *   RGB and to Lab, and for a color file the same chromaticities (sRGB's,
 *   from the chunk alone). What it shows differently: "Gamma: 0.45455", the
 *   value the gAMA holds, where the sRGB chunk alone gives 1/2.2 as
 *   "0.454545"; and for a gray file the cHRM's chromaticities, where the
 *   chunk alone shows none.
 *   (Its "Rendering intent:" line says Perceptual for every intent, with the
 *   chunk alone too; the png:sRGB line carries the chunk's.)
 * - Pillow 11.1.0: the same `srgb` intent, and now `chromaticity` and
 *   `gamma` as well.
 */
TEST(ColorOnSave, PngReadersReadTheSrgbChunkWithItsCompanionsAsAlone) {
  for (const char * ref : {"exiftool", "imagemagick", "pillow"}) {
    if (!oracle_gate::reachable(ref)) {
      GTEST_SKIP() << "the sentinel for " << ref << " has failed the run";
    }
  }
  struct F {
    std::string name;
    const GIMG_Pixel_Format * format;
    uint8_t intent;
  };
  const F files[] = {{"srgb_i0", &GIMG_PIXEL_RGBA8, 0},
      {"srgb_i1", &GIMG_PIXEL_RGBA8, 1}, {"srgb_i2", &GIMG_PIXEL_RGBA8, 2},
      {"srgb_i3", &GIMG_PIXEL_RGBA8, 3}, {"srgb_gray", &GIMG_PIXEL_GRAY8, 0}};
  static const char * const exif_intent[4] = {"Perceptual",
      "Relative Colorimetric", "Saturation", "Absolute Colorimetric"};
  static const char * const im_intent[4] = {"intent=0 (Perceptual Intent)",
      "intent=1 (Relative Intent)", "intent=2 (Saturation Intent)",
      "intent=3 (Absolute Intent)"};
  std::vector<std::string> paths;
  for (const F & f : files) {
    GCOL_Color_Info ci = describe(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SRGB);
    ci.intent = (GCOL_Rendering_Intent)f.intent;
    GIMG_Raster * r = raster_stating(ci, f.format);
    ASSERT_NE(r, nullptr);
    if (f.format == &GIMG_PIXEL_RGBA8) {
      // A color, so a reading of the curve or the gamut that differed would
      // move the converted pixel.
      uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r));
      for (size_t i = 0; i < gimg_raster_stride_bytes(r) * 16u; i += 4) {
        px[i] = 200;
        px[i + 1] = 40;
        px[i + 2] = 40;
      }
    }
    const Saved s = save(r, "png");
    ASSERT_EQ(s.result, GIMG_OK) << f.name;
    ASSERT_EQ(png_color_chunks(s.file), "sRGB gAMA cHRM") << f.name;
    paths.push_back(put(f.name + ".png", s.file));
    const Bytes alone = without_gama_and_chrm(s.file);
    ASSERT_EQ(png_color_chunks(alone), "sRGB") << f.name;
    paths.push_back(put(f.name + "_alone.png", alone));
  }

  std::vector<std::string> ex = {"exiftool", "-a", "-G1", "-s"};
  ex.insert(ex.end(), paths.begin(), paths.end());
  const auto et = sections(ask("exiftool", ex, paths, "srgbpair"), "======== ");
  ASSERT_EQ(et.size(), 10u) << "exiftool read every file";
  for (const F & f : files) {
    SCOPED_TRACE(f.name);
    const std::string & with = et.at(f.name + ".png");
    const std::string & alone = et.at(f.name + "_alone.png");
    EXPECT_EQ(exif_tag(with, "PNG", "SRGBRendering"), exif_intent[f.intent]);
    EXPECT_EQ(exif_tag(alone, "PNG", "SRGBRendering"), exif_intent[f.intent]);
    EXPECT_EQ(exif_tag(with, "PNG", "Gamma"), "2.2");
    EXPECT_EQ(exif_tag(alone, "PNG", "Gamma"), "<absent>");
    EXPECT_EQ(exif_tag(with, "PNG", "WhitePointX"), "0.3127");
    EXPECT_EQ(exif_tag(with, "PNG", "WhitePointY"), "0.329");
    EXPECT_EQ(exif_tag(with, "PNG", "RedX"), "0.64");
    EXPECT_EQ(exif_tag(with, "PNG", "GreenY"), "0.6");
    EXPECT_EQ(exif_tag(with, "PNG", "BlueY"), "0.06");
    EXPECT_EQ(exif_tag(alone, "PNG", "RedX"), "<absent>");
    EXPECT_EQ(exif_tag(with, "ExifTool", "Warning"), "<absent>");
  }

  std::vector<std::string> im = {"magick", "identify", "-verbose"};
  im.insert(im.end(), paths.begin(), paths.end());
  const auto ims = sections(ask("imagemagick", im, paths, "srgbpair"), "  Filename: ");
  ASSERT_EQ(ims.size(), 10u) << "ImageMagick read every file";
  std::vector<std::string> cv = {"magick"};
  cv.insert(cv.end(), paths.begin(), paths.end());
  for (const char * a : {"-colorspace", "RGB", "-format",
           "%f RGB %[pixel:p{0,0}];", "info:"}) {
    cv.push_back(a);
  }
  const std::string linear = ask("imagemagick", cv, paths, "srgbpair-rgb");
  cv[cv.size() - 4] = "Lab";
  cv[cv.size() - 2] = "%f Lab %[pixel:p{0,0}];";
  const std::string lab = ask("imagemagick", cv, paths, "srgbpair-lab");
  for (const F & f : files) {
    SCOPED_TRACE(f.name);
    const std::string & with = ims.at(f.name + ".png");
    const std::string & alone = ims.at(f.name + "_alone.png");
    EXPECT_FALSE(has(with, "arning")) << "libpng said nothing about the file";
    EXPECT_EQ(line_of(with, "Colorspace:"), line_of(alone, "Colorspace:"));
    EXPECT_EQ(line_of(with, "Colorspace:"),
        f.format == &GIMG_PIXEL_GRAY8 ? "Colorspace: Gray" : "Colorspace: sRGB");
    EXPECT_EQ(line_of(with, "png:sRGB:"),
        std::string("png:sRGB: ") + im_intent[f.intent]);
    EXPECT_EQ(line_of(with, "png:sRGB:"), line_of(alone, "png:sRGB:"));
    EXPECT_EQ(line_of(with, "Rendering intent:"),
        line_of(alone, "Rendering intent:"));
    if (f.format == &GIMG_PIXEL_GRAY8) {
      // A gray file's chromaticities are shown only when a cHRM says them.
      EXPECT_EQ(line_of(with, "red primary:"), "red primary: (0.64,0.33,0)");
      EXPECT_EQ(line_of(with, "white point:"), "white point: (0.3127,0.329,0)");
      EXPECT_EQ(line_of(alone, "red primary:"), "<absent>");
      EXPECT_EQ(line_of(alone, "white point:"), "<absent>");
    }
    else {
      EXPECT_EQ(line_of(with, "red primary:"), "red primary: (0.64,0.33,0.03)");
      EXPECT_EQ(line_of(with, "red primary:"), line_of(alone, "red primary:"));
      EXPECT_EQ(line_of(with, "white point:"), line_of(alone, "white point:"));
    }
    // The difference: the gAMA's own value, where the chunk alone is 1/2.2.
    EXPECT_EQ(line_of(with, "Gamma:"), "Gamma: 0.45455");
    EXPECT_EQ(line_of(alone, "Gamma:"), "Gamma: 0.454545");
    EXPECT_TRUE(has(with, "png:gAMA: gamma=0.45455"));
    EXPECT_TRUE(has(with, "png:cHRM: chunk was found"));
    for (const std::string * conv : {&linear, &lab}) {
      const std::string tag = conv == &linear ? " RGB " : " Lab ";
      const std::string a = segment_of(*conv, f.name + ".png" + tag);
      const std::string b = segment_of(*conv, f.name + "_alone.png" + tag);
      ASSERT_NE(a, "<absent>") << *conv;
      ASSERT_NE(b, "<absent>") << *conv;
      EXPECT_EQ(a.substr(a.find(tag)), b.substr(b.find(tag)))
          << "the same pixel, converted";
    }
  }

  const std::string py =
      "import sys\nfrom PIL import Image\nfor p in sys.argv[1:]:\n"
      "  im = Image.open(p); im.load()\n"
      "  i = im.info\n"
      "  print(p.split('/')[-1], i.get('srgb'), i.get('chromaticity'),"
      " i.get('gamma'))\n";
  const std::string script =
      put("pillow_srgbpair.py", Bytes(py.begin(), py.end()));
  std::vector<std::string> pa = {"python3", script};
  pa.insert(pa.end(), paths.begin(), paths.end());
  std::vector<std::string> pin = paths;
  pin.push_back(script);
  const std::string pil = ask("pillow", pa, pin, "srgbpair");
  for (const F & f : files) {
    SCOPED_TRACE(f.name);
    const std::string i = std::to_string((int)f.intent);
    EXPECT_TRUE(has(pil, f.name + ".png " + i +
                    " (0.3127, 0.329, 0.64, 0.33, 0.3, 0.6, 0.15, 0.06) 0.45455\n"))
        << pil;
    EXPECT_TRUE(has(pil, f.name + "_alone.png " + i + " None None\n")) << pil;
  }
}

/**
 * What exiftool and ImageMagick read the BMP files as (Pillow, GdkPixbuf and
 * netpbm do not report a BMP's colour). A Display P3 file with a gamma is
 * calibrated endpoints, which both read as the P3 primaries; P3 and Adobe RGB
 * with the sRGB curve, which the header cannot say, are embedded profiles that
 * describe themselves. The sRGB file is the control.
 */
TEST(ColorOnSave, BmpReadersReadEachFileAsTheRasterDescribedIt) {
  for (const char * ref : {"exiftool", "imagemagick"}) {
    if (!oracle_gate::reachable(ref)) {
      GTEST_SKIP() << "the sentinel for " << ref << " has failed the run";
    }
  }
  struct F {
    const char * name;
    GCOL_Color_Info ci;
  };
  const F files[] = {
      {"p3_srgb.bmp", describe(GCOL_PRIMARIES_DISPLAY_P3, GCOL_TRANSFER_SRGB)},
      {"adobe_srgb.bmp", describe(GCOL_PRIMARIES_ADOBE_RGB, GCOL_TRANSFER_SRGB)},
      {"adobe_g22.bmp",
          describe(GCOL_PRIMARIES_ADOBE_RGB, GCOL_TRANSFER_GAMMA, 2.2)},
      {"srgb.bmp", describe(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SRGB)},
      {"p3_g22.bmp",
          describe(GCOL_PRIMARIES_DISPLAY_P3, GCOL_TRANSFER_GAMMA, 2.2)},
  };
  std::vector<std::string> paths;
  for (const F & f : files) {
    const Saved s = save(raster_stating(f.ci, &GIMG_PIXEL_RGBA8), "bmp");
    ASSERT_EQ(s.result, GIMG_OK) << f.name;
    paths.push_back(put(f.name, s.file));
  }
  std::vector<std::string> ex = {"exiftool", "-a", "-G1", "-s"};
  ex.insert(ex.end(), paths.begin(), paths.end());
  const auto et = sections(ask("exiftool", ex, paths, "bmp"), "======== ");
  ASSERT_EQ(et.size(), 5u) << "exiftool read every file";
  EXPECT_EQ(exif_tag(et.at("p3_g22.bmp"), "File", "ColorSpace"),
      "Calibrated RGB");
  EXPECT_EQ(exif_tag(et.at("p3_g22.bmp"), "File", "RedEndpoint"),
      "0.680000 0.320000 0.000000");
  EXPECT_EQ(exif_tag(et.at("p3_g22.bmp"), "File", "GammaRed"), "2.2");
  EXPECT_EQ(exif_tag(et.at("p3_srgb.bmp"), "ICC_Profile", "ProfileDescription"),
      "Display P3, sRGB curve");
  EXPECT_EQ(exif_tag(et.at("adobe_srgb.bmp"), "File", "ColorSpace"),
      "Embedded Color Profile");
  EXPECT_EQ(exif_tag(et.at("adobe_srgb.bmp"), "ICC_Profile", "ProfileDescription"),
      "Adobe RGB (1998), sRGB curve");
  EXPECT_EQ(exif_tag(et.at("adobe_g22.bmp"), "File", "GammaRed"), "2.2");
  EXPECT_EQ(exif_tag(et.at("srgb.bmp"), "File", "ColorSpace"), "sRGB")
      << "the control";

  std::vector<std::string> im = {"magick", "identify", "-verbose"};
  im.insert(im.end(), paths.begin(), paths.end());
  const auto ims = sections(ask("imagemagick", im, paths, "bmp"), "  Filename: ");
  ASSERT_EQ(ims.size(), 5u) << "ImageMagick read every file";
  for (const auto & [name, text] : ims) {
    SCOPED_TRACE(name);
    EXPECT_FALSE(has(text, "arning"));
  }
  EXPECT_TRUE(has(ims.at("p3_g22.bmp"), "red primary: (0.68,0.32"));
  EXPECT_TRUE(has(ims.at("p3_g22.bmp"), "green primary: (0.265,0.69"));
  EXPECT_TRUE(has(ims.at("p3_srgb.bmp"), "icc:description: Display P3, sRGB curve"));
  EXPECT_TRUE(has(ims.at("adobe_srgb.bmp"), "icc:description: Adobe RGB (1998), sRGB curve"));
  EXPECT_TRUE(has(ims.at("srgb.bmp"), "red primary: (0.64,0.33")) << "control";
}

/**
 * What exiftool, ImageMagick and Pillow read the TIFF files as. Before, every
 * one of them carried no colour at all (only a raster's own profile was
 * written). An RGB page carries a profile; a gray one, for which none is
 * built, a TransferFunction. Each table, read by Pillow, is
 * within one of the curve's own definition evaluated by Python from the
 * published formula (IEC 61966-2-1 for sRGB, SMPTE ST 2084 for PQ, a power for
 * the gamma) - independent of libs/color, which wrote it.
 */
TEST(ColorOnSave, TiffReadersReadEachFileAsTheRasterDescribedIt) {
  for (const char * ref : {"exiftool", "imagemagick", "pillow"}) {
    if (!oracle_gate::reachable(ref)) {
      GTEST_SKIP() << "the sentinel for " << ref << " has failed the run";
    }
  }
  struct F {
    const char * name;
    GCOL_Color_Info ci;
    const GIMG_Pixel_Format * fmt;
  };
  const F files[] = {
      {"p3_srgb.tif", describe(GCOL_PRIMARIES_DISPLAY_P3, GCOL_TRANSFER_SRGB),
          &GIMG_PIXEL_RGBA8},
      {"srgb.tif", describe(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SRGB),
          &GIMG_PIXEL_RGBA8},
      {"gray_g22.tif",
          describe(GCOL_PRIMARIES_UNKNOWN, GCOL_TRANSFER_GAMMA, 2.2),
          &GIMG_PIXEL_GRAY8},
      {"bt2020_pq16.tif", describe(GCOL_PRIMARIES_BT2020, GCOL_TRANSFER_PQ),
          &GIMG_PIXEL_RGBA16},
      {"gray_srgb.tif",
          describe(GCOL_PRIMARIES_UNKNOWN, GCOL_TRANSFER_SRGB),
          &GIMG_PIXEL_GRAY8},
      {"gray_pq16.tif", describe(GCOL_PRIMARIES_UNKNOWN, GCOL_TRANSFER_PQ),
          &GIMG_PIXEL_GRAY16},
  };
  std::vector<std::string> paths;
  for (const F & f : files) {
    const Saved s = save(raster_stating(f.ci, f.fmt), "tiff");
    ASSERT_EQ(s.result, GIMG_OK) << f.name;
    EXPECT_EQ(color_warnings(s), 0u) << f.name;
    paths.push_back(put(f.name, s.file));
  }
  std::vector<std::string> ex = {"exiftool", "-a", "-G1", "-s"};
  ex.insert(ex.end(), paths.begin(), paths.end());
  const auto et = sections(ask("exiftool", ex, paths, "tiff"), "======== ");
  ASSERT_EQ(et.size(), 6u) << "exiftool read every file";
  EXPECT_EQ(exif_tag(et.at("p3_srgb.tif"), "ICC_Profile", "ProfileDescription"),
      "Display P3, sRGB curve");
  EXPECT_EQ(exif_tag(et.at("srgb.tif"), "ICC_Profile", "ProfileDescription"),
      "sRGB");
  EXPECT_EQ(exif_tag(et.at("gray_g22.tif"), "IFD0", "PrimaryChromaticities"),
      "<absent>");
  EXPECT_EQ(exif_tag(et.at("bt2020_pq16.tif"), "ICC_Profile",
                "ProfileDescription"),
      "BT.2020, PQ");
  EXPECT_NE(exif_tag(et.at("gray_pq16.tif"), "IFD0", "TransferFunction"),
      "<absent>");

  std::vector<std::string> im = {"magick", "identify", "-verbose"};
  im.insert(im.end(), paths.begin(), paths.end());
  const auto ims = sections(ask("imagemagick", im, paths, "tiff"), "  Filename: ");
  ASSERT_EQ(ims.size(), 6u) << "ImageMagick read every file";
  for (const auto & [name, text] : ims) {
    SCOPED_TRACE(name);
    EXPECT_FALSE(has(text, "arning"));
  }
  EXPECT_TRUE(has(ims.at("p3_srgb.tif"), "icc:description: Display P3, sRGB curve"));
  EXPECT_TRUE(has(ims.at("bt2020_pq16.tif"), "icc:description: BT.2020, PQ"));
  EXPECT_TRUE(has(ims.at("srgb.tif"), "icc:description: sRGB"));

  // The tables, against the published formulas.
  const std::string py =
      "import sys\n"
      "from PIL import Image\n"
      "def srgb(v):\n"
      "  return v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4\n"
      "def pq(v):\n"
      "  m1, m2 = 2610 / 16384, 2523 / 4096 * 128\n"
      "  c1, c2, c3 = 3424 / 4096, 2413 / 4096 * 32, 2392 / 4096 * 32\n"
      "  p = v ** (1 / m2)\n"
      "  return (max(p - c1, 0) / (c2 - c3 * p)) ** (1 / m1)\n"
      "curves = {'srgb': srgb, 'pq': pq, 'g22': lambda v: v ** 2.2}\n"
      "for p, curve in zip(sys.argv[1::2], sys.argv[2::2]):\n"
      "  im = Image.open(p)\n"
      "  t = im.tag_v2\n"
      "  tf = t.get(301)\n"
      "  dev = -1\n"
      "  if tf:\n"
      "    n = len(tf)\n"
      "    f = curves[curve]\n"
      "    dev = max(abs(tf[i] - round(f(i / (n - 1)) * 65535)) for i in range(n))\n"
      "  print(p.split('/')[-1], 318 in t, 319 in t,"
      " 'icc_profile' in im.info, len(tf) if tf else 0, dev)\n";
  const std::string script = put("pillow_tiff.py", Bytes(py.begin(), py.end()));
  const char * curve[] = {"srgb", "srgb", "g22", "pq", "srgb", "pq"};
  std::vector<std::string> pa = {"python3", script};
  for (size_t i = 0; i < paths.size(); i++) {
    pa.push_back(paths[i]);
    pa.push_back(curve[i]);
  }
  std::vector<std::string> pin = paths;
  pin.push_back(script);
  const std::string pil = ask("pillow", pa, pin, "tiff");
  EXPECT_TRUE(has(pil, "p3_srgb.tif False False True 0 -1")) << pil;
  EXPECT_TRUE(has(pil, "srgb.tif False False True 0 -1")) << pil;
  EXPECT_TRUE(has(pil, "bt2020_pq16.tif False False True 0 -1")) << pil;
  for (const char * table : {"gray_g22.tif False False False 256 ",
           "gray_srgb.tif False False False 256 ",
           "gray_pq16.tif False False False 65536 "}) {
    EXPECT_TRUE(has(pil, std::string(table) + "0") ||
        has(pil, std::string(table) + "1"))
        << table << pil;
  }
}

ORACLE_SENTINEL(ColorOnSave, libwebp)

/**
 * What libwebp, exiftool, ImageMagick and Pillow read the WebP files as. The
 * sRGB and Adobe RGB rasters used to be written with no ICCP chunk; each
 * reader now finds the built profile and names it. libwebp's webpinfo checks
 * the container and lists the chunk.
 */
TEST(ColorOnSave, WebpReadersReadTheBuiltProfile) {
  for (const char * ref : {"exiftool", "imagemagick", "pillow", "libwebp"}) {
    if (!oracle_gate::reachable(ref)) {
      GTEST_SKIP() << "the sentinel for " << ref << " has failed the run";
    }
  }
  struct F {
    const char * name;
    GCOL_Color_Info ci;
  };
  const F files[] = {
      {"srgb.webp", describe(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SRGB)},
      {"adobe_g22.webp",
          describe(GCOL_PRIMARIES_ADOBE_RGB, GCOL_TRANSFER_GAMMA, 2.2)},
  };
  std::vector<std::string> paths;
  for (const F & f : files) {
    const Saved s = save(raster_stating(f.ci, &GIMG_PIXEL_RGBA8), "webp");
    ASSERT_EQ(s.result, GIMG_OK) << f.name;
    paths.push_back(put(f.name, s.file));
  }
  for (const std::string & p : paths) {
    const std::string info = ask("libwebp", {"webpinfo", p}, {p},
        "webpinfo-" + std::filesystem::path(p).filename().string());
    EXPECT_TRUE(has(info, "Chunk ICCP")) << info;
    EXPECT_TRUE(has(info, "No error detected.")) << info;
  }
  std::vector<std::string> ex = {"exiftool", "-a", "-G1", "-s"};
  ex.insert(ex.end(), paths.begin(), paths.end());
  const auto et = sections(ask("exiftool", ex, paths, "webp"), "======== ");
  ASSERT_EQ(et.size(), 2u);
  EXPECT_EQ(exif_tag(et.at("srgb.webp"), "ICC_Profile", "ProfileDescription"),
      "sRGB");
  EXPECT_EQ(exif_tag(et.at("adobe_g22.webp"), "ICC_Profile", "ProfileDescription"),
      "Adobe RGB (1998), gamma 2.2");
  std::vector<std::string> im = {"magick", "identify", "-verbose"};
  im.insert(im.end(), paths.begin(), paths.end());
  const auto ims = sections(ask("imagemagick", im, paths, "webp"), "  Filename: ");
  ASSERT_EQ(ims.size(), 2u);
  EXPECT_TRUE(has(ims.at("srgb.webp"), "icc:description: sRGB"));
  EXPECT_TRUE(has(ims.at("adobe_g22.webp"), "icc:description: Adobe RGB (1998), gamma 2.2"));
  const std::string py =
      "import sys\nfrom PIL import Image\nfor p in sys.argv[1:]:\n"
      "  im = Image.open(p); im.load()\n"
      "  print(p.split('/')[-1], len(im.info.get('icc_profile', b'')))\n";
  const std::string script = put("pillow_webp.py", Bytes(py.begin(), py.end()));
  std::vector<std::string> pa = {"python3", script};
  pa.insert(pa.end(), paths.begin(), paths.end());
  std::vector<std::string> pin = paths;
  pin.push_back(script);
  const std::string pil = ask("pillow", pa, pin, "webp");
  EXPECT_TRUE(has(pil, "srgb.webp 1032")) << pil;
  EXPECT_TRUE(has(pil, "adobe_g22.webp 556")) << pil;
}

/**
 * What ImageMagick, exiftool and Pillow read the GIF's ICCRGBG1 extension as.
 * ImageMagick, which writes the same extension itself (identifier, code and
 * 255-byte sub-blocks byte for byte, measured), and exiftool read the built
 * sRGB profile; Pillow 11.1.0 keeps it as an Application Extension it does not
 * interpret, and decodes the picture the same.
 */
TEST(ColorOnSave, GifReadersReadTheIccrgbg1Profile) {
  for (const char * ref : {"exiftool", "imagemagick", "pillow"}) {
    if (!oracle_gate::reachable(ref)) {
      GTEST_SKIP() << "the sentinel for " << ref << " has failed the run";
    }
  }
  const Saved s = save(raster_stating(describe(GCOL_PRIMARIES_SRGB,
                                          GCOL_TRANSFER_SRGB),
                           &GIMG_PIXEL_RGBA8),
      "gif");
  ASSERT_EQ(s.result, GIMG_OK);
  const std::string path = put("srgb.gif", s.file);
  // One file: exiftool prints no "========" header to split on.
  const std::string one =
      ask("exiftool", {"exiftool", "-a", "-G1", "-s", path}, {path}, "gif");
  EXPECT_EQ(exif_tag(one, "ICC_Profile", "ProfileDescription"), "sRGB") << one;
  const std::string im =
      ask("imagemagick", {"magick", "identify", "-verbose", path}, {path}, "gif");
  EXPECT_TRUE(has(im, "icc:description: sRGB")) << im;
  EXPECT_FALSE(has(im, "arning"));
  const std::string py =
      "import sys\nfrom PIL import Image\nim = Image.open(sys.argv[1]); im.load()\n"
      "e = im.info.get('extension')\n"
      "print(len(im.info.get('icc_profile', b'')), bool(e) and e[0][:11] == b'ICCRGBG1012',"
      " im.convert('RGB').getpixel((0, 0)))\n";
  const std::string script = put("pillow_gif.py", Bytes(py.begin(), py.end()));
  const std::string pil =
      ask("pillow", {"python3", script, path}, {path, script}, "gif");
  EXPECT_TRUE(has(pil, "0 True (96, 96, 96)")) << pil;
}

ORACLE_SENTINEL(ColorOnSave, icoutils)

/**
 * icoutils reads the directory (one 16x16 icon), and ImageMagick reads the
 * entry as a PNG and the P3 chromaticities its cHRM states, through the icon.
 */
TEST(ColorOnSave, IcoReadersFindTheColourInThePngPayload) {
  for (const char * ref : {"icoutils", "imagemagick"}) {
    if (!oracle_gate::reachable(ref)) {
      GTEST_SKIP() << "the sentinel for " << ref << " has failed the run";
    }
  }
  const Saved s = save(raster_stating(describe(GCOL_PRIMARIES_DISPLAY_P3,
                                          GCOL_TRANSFER_SRGB),
                           &GIMG_PIXEL_RGBA8),
      "ico");
  ASSERT_EQ(s.result, GIMG_OK);
  const std::string path = put("p3_srgb.ico", s.file);
  const std::string list = ask("icoutils", {"icotool", "-l", path}, {path}, "ico");
  EXPECT_TRUE(has(list, "--icon --index=1 --width=16 --height=16")) << list;
  const std::string im =
      ask("imagemagick", {"magick", "identify", "-verbose", path}, {path}, "ico");
  EXPECT_TRUE(has(im, "Mime type: image/png")) << im;
  EXPECT_TRUE(has(im, "red primary: (0.68,0.32")) << im;
  EXPECT_FALSE(has(im, "png:sRGB"));
  EXPECT_FALSE(has(im, "arning"));
}

// ---------------------------------------------------------------------------
// A loaded file whose color description the caller changes.
// ---------------------------------------------------------------------------

namespace {

/** A document loaded from @p file with item 0 decoded and attached. */
struct Opened {
  GIMG_Doc * doc = nullptr;
  GIMG_Raster * raster = nullptr; ///< Item 0's, the document's.
  explicit Opened(const Bytes & file) {
    GIMG_Stream * in = nullptr;
    EXPECT_EQ(
        gimg_stream_create_memory(file.data(), file.size(), &in), GIMG_OK);
    EXPECT_EQ(gimg_doc_load(in, nullptr, nullptr, &doc), GIMG_OK);
    gimg_stream_destroy(in);
    if (doc) {
      GIMG_Item * item = gimg_doc_item(doc, 0);
      EXPECT_EQ(gimg_item_ensure_decoded(item, nullptr), GIMG_OK);
      raster = gimg_item_raster(item);
    }
  }
  Opened(const Opened &) = delete;
  ~Opened() {
    gimg_doc_destroy(doc);
  }
};

/** save() of a document as it stands. */
Saved save_doc(const GIMG_Doc * doc, const char * format,
    GIMG_Meta_Policy policy = GIMG_META_PRESERVE_ALL) {
  Saved s;
  GIMG_Stream * stream = nullptr;
  EXPECT_EQ(GIMG_OK, gimg_stream_create_memory_output(&stream));
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = policy;
  GIMG_Diagnostics diags = GIMG_DIAGNOSTICS_INIT;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  report.diagnostics = &diags;
  s.result = gimg_doc_save(doc, stream, format, &opts, &report);
  if (s.result == GIMG_OK) {
    const void * bytes = nullptr;
    size_t size = 0;
    EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(stream, &bytes, &size));
    s.file.assign(static_cast<const uint8_t *>(bytes),
        static_cast<const uint8_t *>(bytes) + size);
  }
  for (size_t k = 0; k < diags.count; k++) {
    s.said.emplace_back(diags.items[k].recommended_action);
  }
  gimg_diagnostics_destroy(&diags);
  gimg_stream_destroy(stream);
  return s;
}

/** What a decode of item 0 of @p file states, as a comparable string. */
std::string statement(const Bytes & file) {
  Opened o(file);
  if (!o.raster) {
    return "no raster";
  }
  const GCOL_Color_Info * ci = gimg_raster_color_info_const(o.raster);
  std::ostringstream out;
  out << "tr " << (int)ci->transfer << " g " << ci->gamma_value << " prim "
      << ci->primaries_stated << " " << (ci->primaries_stated ? ci->gamut.red.x : 0)
      << " " << (ci->primaries_stated ? ci->gamut.green.y : 0) << " icc "
      << ci->icc_size;
  uint32_t h = 2166136261u;
  for (size_t k = 0; k < ci->icc_size; k++) {
    h = (h ^ static_cast<const uint8_t *>(ci->icc_bytes)[k]) * 16777619u;
  }
  out << " " << (ci->icc_size ? h : 0);
  return out.str();
}

const char * const kStaleDropped =
    "the raster's description was changed, so the color data";

} // namespace

TEST(ColorOnSave, AChangedDescriptionTakesThePlaceOfTheFilesColorData) {
  // Adobe RGB with gamma 2.2 in, which a PNG holds as cHRM and gAMA and a
  // JPEG, WebP, GIF or TIFF as a profile.
  GCOL_Color_Info was =
      describe(GCOL_PRIMARIES_ADOBE_RGB, GCOL_TRANSFER_GAMMA);
  was.gamma_value = 2.2;
  GCOL_Color_Info now = was;
  now.gamma_value = 1.8;
  const GCOL_Color_Info srgb =
      describe(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SRGB);
  for (const char * format :
      {"png", "jpeg", "webp", "tiff", "bmp", "gif", "ico"}) {
    SCOPED_TRACE(format);
    const Saved first =
        save(raster_stating(was, &GIMG_PIXEL_RGBA8), format);
    ASSERT_EQ(first.result, GIMG_OK);
    const std::string held = statement(first.file);
    for (const GCOL_Color_Info & to : {now, srgb}) {
      // What the writer makes of the new description from nothing.
      const Saved fresh = save(raster_stating(to, &GIMG_PIXEL_RGBA8), format);
      const std::string wanted = statement(fresh.file);
      ASSERT_NE(wanted, held);
      Opened o(first.file);
      ASSERT_NE(o.raster, nullptr);
      ASSERT_EQ(gimg_raster_set_color_info(o.raster, &to), GIMG_OK);
      const Saved after = save_doc(o.doc, format);
      ASSERT_EQ(after.result, GIMG_OK);
      EXPECT_EQ(statement(after.file), wanted);
    }
    // A raster that states nothing leaves no color behind. Where the file's
    // color data was a block the writer would have copied, that is said.
    {
      Opened o(first.file);
      ASSERT_NE(o.raster, nullptr);
      GCOL_Color_Info none;
      gcol_color_info_default(&none);
      ASSERT_EQ(gimg_raster_set_color_info(o.raster, &none), GIMG_OK);
      const Saved after = save_doc(o.doc, format);
      ASSERT_EQ(after.result, GIMG_OK);
      const Saved bare = save(raster_stating(none, &GIMG_PIXEL_RGBA8), format);
      EXPECT_EQ(statement(after.file), statement(bare.file));
      const bool copies = std::string(format) == "png" ||
          std::string(format) == "jpeg" || std::string(format) == "webp";
      EXPECT_EQ(said(after, kStaleDropped), copies);
    }
    // The control: nothing changed, and the same statement goes out.
    {
      Opened o(first.file);
      const Saved after = save_doc(o.doc, format);
      ASSERT_EQ(after.result, GIMG_OK);
      EXPECT_EQ(statement(after.file), held);
      EXPECT_FALSE(said(after, kStaleDropped));
    }
  }
}

TEST(ColorOnSave, ColorDataTheRasterStillStatesIsWrittenAsItCame) {
  // A profile no writer would build, split across APP2 segments by the JPEG
  // writer's own rule: only a copy of the file's bytes gives these back.
  GCOL_Color_Info was =
      describe(GCOL_PRIMARIES_ADOBE_RGB, GCOL_TRANSFER_GAMMA);
  was.gamma_value = 2.2;
  for (const char * format : {"jpeg", "webp"}) {
    SCOPED_TRACE(format);
    const Saved made = save(raster_stating(was, &GIMG_PIXEL_RGBA8), format);
    ASSERT_EQ(made.result, GIMG_OK);
    // Pad the profile past what one segment holds, keeping it a profile:
    // its size field counts the padding.
    Opened source(made.file);
    ASSERT_NE(source.raster, nullptr);
    const GCOL_Color_Info * ci = gimg_raster_color_info_const(source.raster);
    ASSERT_GT(ci->icc_size, 128u);
    Bytes profile(static_cast<const uint8_t *>(ci->icc_bytes),
        static_cast<const uint8_t *>(ci->icc_bytes) + ci->icc_size);
    profile.resize(70000u, 0);
    profile[0] = 0;
    profile[1] = 1;
    profile[2] = 0x11;
    profile[3] = 0x70;
    GCOL_Color_Info padded = *ci;
    padded.icc_bytes = profile.data();
    padded.icc_size = profile.size();
    const Saved first = save(raster_stating(padded, &GIMG_PIXEL_RGBA8), format);
    ASSERT_EQ(first.result, GIMG_OK);
    const std::string held = statement(first.file);
    ASSERT_NE(held.find("icc 70000 "), std::string::npos) << held;
    // Pixels edited; the same description set again; a raster of another
    // making that states it.
    for (int how = 0; how < 3; how++) {
      SCOPED_TRACE(how);
      Opened o(first.file);
      ASSERT_NE(o.raster, nullptr);
      if (how == 0) {
        static_cast<uint8_t *>(gimg_raster_pixels(o.raster))[0] ^= 0xFF;
      }
      else if (how == 1) {
        const GCOL_Color_Info same = *gimg_raster_color_info_const(o.raster);
        ASSERT_EQ(gimg_raster_set_color_info(o.raster, &same), GIMG_OK);
      }
      else {
        GIMG_Raster * copy = nullptr;
        ASSERT_EQ(gimg_raster_copy(o.raster, &copy), GIMG_OK);
        ASSERT_EQ(
            gimg_item_set_raster(gimg_doc_item(o.doc, 0), copy), GIMG_OK);
      }
      const Saved after = save_doc(o.doc, format);
      ASSERT_EQ(after.result, GIMG_OK);
      EXPECT_EQ(statement(after.file), held);
    }
    // KEEP_RAW_ONLY keeps the file's profile, and a stale one's place is
    // taken by what the raster states.
    Opened o(first.file);
    ASSERT_EQ(gimg_raster_set_color_info(o.raster, &was), GIMG_OK);
    const Saved raw = save_doc(o.doc, format, GIMG_META_KEEP_RAW_ONLY);
    ASSERT_EQ(raw.result, GIMG_OK);
    EXPECT_EQ(statement(raw.file), statement(made.file));
    Opened unchanged(first.file);
    const Saved kept =
        save_doc(unchanged.doc, format, GIMG_META_KEEP_RAW_ONLY);
    EXPECT_EQ(statement(kept.file), held);
  }
}

TEST(ColorOnSave, ALaterFrameWithAnotherDescriptionIsReported) {
  const GCOL_Color_Info srgb = describe(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SRGB);
  const GCOL_Color_Info adobe =
      describe(GCOL_PRIMARIES_ADOBE_RGB, GCOL_TRANSFER_SRGB);
  for (const char * format : {"png", "webp"}) {
    SCOPED_TRACE(format);
    const Saved differ =
        save_frames({raster_stating(srgb, &GIMG_PIXEL_RGBA8),
                        raster_stating(adobe, &GIMG_PIXEL_RGBA8)},
            format);
    ASSERT_EQ(differ.result, GIMG_OK);
    EXPECT_TRUE(said(differ, "states its own"));
    const Saved same = save_frames({raster_stating(srgb, &GIMG_PIXEL_RGBA8),
                                       raster_stating(srgb, &GIMG_PIXEL_RGBA8)},
        format);
    ASSERT_EQ(same.result, GIMG_OK);
    EXPECT_FALSE(said(same, "states its own"));
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
