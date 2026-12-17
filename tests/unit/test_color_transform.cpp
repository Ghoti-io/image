/**
 * @file
 *
 * Explicit colour transforms via libs/color.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <ghoti.io/color/color.h>
#include <ghoti.io/color/icc.h>
#include <ghoti.io/color/transform.h>
#include <ghoti.io/image/ops.h>
#include <ghoti.io/image/raster.h>
#include <cmath>
#include <cstring>
#include <fstream>
#include <gtest/gtest.h>
#include <string>
#include <vector>

#include "../oracle_gate.h"
#include "../raster_backdoor.h"

namespace {

std::vector<uint8_t> slurp(const std::string & path) {
  std::ifstream f(path, std::ios::binary);
  return std::vector<uint8_t>(
      (std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

std::string icc_path(const std::string & name) {
#ifdef GIMG_TEST_DATA_ROOT
  return std::string(GIMG_TEST_DATA_ROOT) + "/icc/" + name;
#else
  return oracle_gate::repo_root() + "/tests/data/icc/" + name;
#endif
}

std::vector<uint8_t> load_icc(const std::string & name) {
  return slurp(icc_path(name));
}

/** @p icc with its rXYZ tag's XYZ set to zero: a matrix profile whose red
 * colorant no transform can use. (A zero white point will not do: libs/color
 * names a profile whose colorants are sRGB's by those, white and all.) */
std::vector<uint8_t> zero_red(std::vector<uint8_t> icc) {
  if (icc.size() < 132u) {
    return icc;
  }
  auto be32 = [&](size_t at) {
    return ((uint32_t)icc[at] << 24) | ((uint32_t)icc[at + 1] << 16) |
        ((uint32_t)icc[at + 2] << 8) | (uint32_t)icc[at + 3];
  };
  const uint32_t count = be32(128);
  for (uint32_t i = 0; i < count && 144u + 12u * i <= icc.size(); i++) {
    const size_t e = 132u + 12u * i;
    if (std::memcmp(icc.data() + e, "rXYZ", 4) == 0) {
      const size_t off = be32(e + 4);
      if (off + 20u <= icc.size()) {
        std::memset(icc.data() + off + 8, 0, 12);
      }
    }
  }
  return icc;
}

/** @p icc cut to 300 bytes: its header still says the whole size, so
 * libs/color finds fewer bytes than the profile states (GCOL_ERR_CORRUPT). */
std::vector<uint8_t> cut_short(std::vector<uint8_t> icc) {
  if (icc.size() > 300u) {
    icc.resize(300u);
  }
  return icc;
}

/** @p icc with its rTRC curve's count set to 2, which needs 16 bytes in a
 * 14-byte tag: a tag that does not fit (GCOL_ERR_CORRUPT). */
std::vector<uint8_t> curve_past_its_tag(std::vector<uint8_t> icc) {
  if (icc.size() < 132u) {
    return icc;
  }
  auto be32 = [&](size_t at) {
    return ((uint32_t)icc[at] << 24) | ((uint32_t)icc[at + 1] << 16) |
        ((uint32_t)icc[at + 2] << 8) | (uint32_t)icc[at + 3];
  };
  const uint32_t count = be32(128);
  for (uint32_t i = 0; i < count && 144u + 12u * i <= icc.size(); i++) {
    const size_t e = 132u + 12u * i;
    if (std::memcmp(icc.data() + e, "rTRC", 4) == 0) {
      const size_t off = be32(e + 4);
      if (be32(e + 8) == 14u && off + 14u <= icc.size()) {
        icc[off + 11] = 2u;
      }
    }
  }
  return icc;
}

/** @p icc with each TRC curve's single gamma (u8Fixed8) set to @p raw:
 * 1 is 1/256, below the 0.01 a curve is applied with. */
std::vector<uint8_t> trc_gamma(std::vector<uint8_t> icc, uint16_t raw) {
  if (icc.size() < 132u) {
    return icc;
  }
  auto be32 = [&](size_t at) {
    return ((uint32_t)icc[at] << 24) | ((uint32_t)icc[at + 1] << 16) |
        ((uint32_t)icc[at + 2] << 8) | (uint32_t)icc[at + 3];
  };
  const uint32_t count = be32(128);
  for (uint32_t i = 0; i < count && 144u + 12u * i <= icc.size(); i++) {
    const size_t e = 132u + 12u * i;
    if (std::memcmp(icc.data() + e + 1, "TRC", 3) == 0) {
      const size_t off = be32(e + 4);
      if (off + 14u <= icc.size() && be32(off + 8) == 1u) {
        icc[off + 12] = (uint8_t)(raw >> 8);
        icc[off + 13] = (uint8_t)raw;
      }
    }
  }
  return icc;
}

GIMG_Raster * make_rgba8(uint32_t w, uint32_t h) {
  GIMG_Raster * r = nullptr;
  if (gimg_raster_create(w, h, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0,
          &r) != GIMG_OK) {
    return nullptr;
  }
  return r;
}

GIMG_Raster * make_cmyk8(uint32_t w, uint32_t h) {
  GIMG_Raster * r = nullptr;
  if (gimg_raster_create(w, h, &GIMG_PIXEL_CMYK8, GIMG_RASTER_OWNED, nullptr, 0,
          &r) != GIMG_OK) {
    return nullptr;
  }
  return r;
}

} // namespace

TEST(ColorTransform, OptionsDefaultZerosReserved) {
  GIMG_Color_Transform_Options o;
  memset(&o, 0xA5, sizeof(o));
  gimg_color_transform_options_default(&o);
  EXPECT_EQ(o.intent, GCOL_INTENT_RELATIVE_COLORIMETRIC);
  EXPECT_EQ(o.flags, 0u);
  EXPECT_EQ(o.dest.transfer, GCOL_TRANSFER_UNKNOWN);
  for (size_t i = 0; i < sizeof(o._reserved); i++) {
    EXPECT_EQ(o._reserved[i], 0u);
  }
}

TEST(ColorTransform, OptionsSrgbIsMatrixReady) {
  GIMG_Color_Transform_Options o;
  gimg_color_transform_options_srgb(&o);
  EXPECT_EQ(o.dest.transfer, GCOL_TRANSFER_SRGB);
  EXPECT_TRUE(o.dest.primaries_stated);
  EXPECT_TRUE(o.dest.white_stated);
  EXPECT_EQ(gcol_gamut_identify(&o.dest.gamut, GCOL_GAMUT_TOLERANCE_DEFAULT),
      GCOL_PRIMARIES_SRGB);
}

/**
 * swap_rg.icc names sRGB's green as its red. Transforming a red pixel toward
 * sRGB must land in the green channel — the same gate color's unit tests use.
 */
TEST(ColorTransform, SwapRgTurnsRedIntoGreen) {
  auto bytes = load_icc("swap_rg.icc");
  ASSERT_FALSE(bytes.empty()) << "run tests/data/icc/generate.py";

  GIMG_Raster * src = make_rgba8(1, 1);
  ASSERT_NE(src, nullptr);
  unsigned char * p = (unsigned char *)gimg_raster_pixels(src);
  p[0] = 255;
  p[1] = 0;
  p[2] = 0;
  p[3] = 255;

  GCOL_Color_Info ci;
  gcol_color_info_default(&ci);
  ci.icc_bytes = bytes.data();
  ci.icc_size = bytes.size();
  ASSERT_EQ(gimg_raster_set_color_info(src, &ci), GIMG_OK);

  GIMG_Color_Transform_Options opts;
  gimg_color_transform_options_srgb(&opts);
  GIMG_Raster * out = nullptr;
  ASSERT_EQ(gimg_ops_transform_color(src, &opts, &out), GIMG_OK);
  ASSERT_NE(out, nullptr);

  const unsigned char * q =
      (const unsigned char *)gimg_raster_pixels_const(out);
  EXPECT_GT(q[1], 200) << "green";
  EXPECT_LT(q[0], 80) << "red";
  EXPECT_LT(q[2], 80) << "blue";
  EXPECT_EQ(q[3], 255);

  const GCOL_Color_Info * got = gimg_raster_color_info_const(out);
  ASSERT_NE(got, nullptr);
  EXPECT_EQ(got->transfer, GCOL_TRANSFER_SRGB);

  gimg_raster_destroy(out);
  gimg_raster_destroy(src);
}

/**
 * Carriage: without transform, swap_rg bytes do not move the samples.
 */
TEST(ColorTransform, WithoutTransformPixelsStayPut) {
  auto bytes = load_icc("swap_rg.icc");
  ASSERT_FALSE(bytes.empty());

  GIMG_Raster * src = make_rgba8(1, 1);
  ASSERT_NE(src, nullptr);
  unsigned char * p = (unsigned char *)gimg_raster_pixels(src);
  p[0] = 255;
  p[1] = 0;
  p[2] = 0;
  p[3] = 255;

  GCOL_Color_Info ci;
  gcol_color_info_default(&ci);
  ci.icc_bytes = bytes.data();
  ci.icc_size = bytes.size();
  ASSERT_EQ(gimg_raster_set_color_info(src, &ci), GIMG_OK);

  EXPECT_EQ(p[0], 255);
  EXPECT_EQ(p[1], 0);
  EXPECT_EQ(p[2], 0);

  GIMG_Raster * copy = nullptr;
  ASSERT_EQ(gimg_ops_convert_pixel_format(src, &GIMG_PIXEL_RGBA8, &copy),
      GIMG_OK);
  const unsigned char * q =
      (const unsigned char *)gimg_raster_pixels_const(copy);
  EXPECT_EQ(q[0], 255);
  EXPECT_EQ(q[1], 0);
  EXPECT_EQ(q[2], 0);

  gimg_raster_destroy(copy);
  gimg_raster_destroy(src);
}

/**
 * Adobe RGB → sRGB must match littleCMS (Pillow ImageCms) on the same probes
 * verify_icc.py uses. Off-by-one is allowed: ImageCms and our matrix path
 * round independently when encoding 8-bit.
 *
 * Measured ImageCms 2.16 / Pillow 11.1.0:
 *   (160, 96, 64) → (180, 96, 60)
 *   (64, 160, 96) → (0, 161, 92)
 */
TEST(ColorTransform, MatrixAdobeRgbToSrgbMatchesImageCms) {
  auto bytes = load_icc("adobergb_g22.icc");
  ASSERT_FALSE(bytes.empty());

  struct Probe {
    unsigned char in[3];
    unsigned char want[3];
  };
  const Probe probes[] = {
      {{160, 96, 64}, {180, 96, 60}},
      {{64, 160, 96}, {0, 161, 92}},
  };

  for (const Probe & probe : probes) {
    GIMG_Raster * src = make_rgba8(1, 1);
    ASSERT_NE(src, nullptr);
    unsigned char * p = (unsigned char *)gimg_raster_pixels(src);
    p[0] = probe.in[0];
    p[1] = probe.in[1];
    p[2] = probe.in[2];
    p[3] = 255;

    GCOL_Color_Info ci;
    gcol_color_info_default(&ci);
    ci.icc_bytes = bytes.data();
    ci.icc_size = bytes.size();
    ASSERT_EQ(gimg_raster_set_color_info(src, &ci), GIMG_OK);

    GIMG_Color_Transform_Options opts;
    gimg_color_transform_options_srgb(&opts);
    GIMG_Raster * out = nullptr;
    ASSERT_EQ(gimg_ops_transform_color(src, &opts, &out), GIMG_OK)
        << "in (" << (int)probe.in[0] << "," << (int)probe.in[1] << ","
        << (int)probe.in[2] << ")";
    ASSERT_NE(out, nullptr);
    const unsigned char * q =
        (const unsigned char *)gimg_raster_pixels_const(out);
    for (int c = 0; c < 3; c++) {
      EXPECT_NEAR(q[c], probe.want[c], 2)
          << "channel " << c << " for in (" << (int)probe.in[0] << ","
          << (int)probe.in[1] << "," << (int)probe.in[2] << ")";
    }
    EXPECT_EQ(q[3], 255);

    gimg_raster_destroy(out);
    gimg_raster_destroy(src);
  }
}

TEST(ColorTransform, StatedGamutWithoutIccWorks) {
  GIMG_Raster * src = make_rgba8(1, 1);
  ASSERT_NE(src, nullptr);
  unsigned char * p = (unsigned char *)gimg_raster_pixels(src);
  p[0] = 128;
  p[1] = 64;
  p[2] = 32;
  p[3] = 200;

  GCOL_Color_Info ci;
  gcol_color_info_default(&ci);
  ASSERT_TRUE(gcol_color_info_set_gamut(&ci, GCOL_PRIMARIES_DISPLAY_P3));
  ci.transfer = GCOL_TRANSFER_SRGB;
  ASSERT_EQ(gimg_raster_set_color_info(src, &ci), GIMG_OK);

  GIMG_Color_Transform_Options opts;
  gimg_color_transform_options_srgb(&opts);
  GIMG_Raster * out = nullptr;
  ASSERT_EQ(gimg_ops_transform_color(src, &opts, &out), GIMG_OK);
  ASSERT_NE(out, nullptr);
  const unsigned char * q =
      (const unsigned char *)gimg_raster_pixels_const(out);
  EXPECT_EQ(q[3], 200) << "alpha passes through";

  gimg_raster_destroy(out);
  gimg_raster_destroy(src);
}

TEST(ColorTransform, UntaggedRgbIsRefused) {
  GIMG_Raster * src = make_rgba8(1, 1);
  ASSERT_NE(src, nullptr);
  GIMG_Color_Transform_Options opts;
  gimg_color_transform_options_srgb(&opts);
  GIMG_Raster * out = (GIMG_Raster *)0x1;
  EXPECT_EQ(gimg_ops_transform_color(src, &opts, &out), GIMG_ERR_UNSUPPORTED);
  EXPECT_EQ(out, nullptr);
  gimg_raster_destroy(src);
}

// An intent past the enum, or a flag bit libs/color does not define, is
// GIMG_ERR_INVALID before anything is read. Until 2026-11 an unknown flag was
// passed on and ignored there, and an unknown intent was whatever the
// transform made of it. The defined values beside them are accepted.
TEST(ColorTransform, AnIntentOrFlagItsEnumDoesNotDefineIsRefused) {
  GIMG_Raster * src = make_rgba8(1, 1);
  ASSERT_NE(src, nullptr);
  GCOL_Color_Info ci;
  gcol_color_info_default(&ci);
  ASSERT_TRUE(gcol_color_info_set_gamut(&ci, GCOL_PRIMARIES_DISPLAY_P3));
  ci.transfer = GCOL_TRANSFER_SRGB;
  ASSERT_EQ(gimg_raster_set_color_info(src, &ci), GIMG_OK);

  GIMG_Color_Transform_Options opts;
  gimg_color_transform_options_srgb(&opts);
  opts.intent = GCOL_INTENT_ABSOLUTE_COLORIMETRIC;
  opts.flags = GCOL_TRANSFORM_CLIP | GCOL_TRANSFORM_BPC |
      GCOL_TRANSFORM_TONE_MAP;
  GIMG_Raster * out = nullptr;
  ASSERT_EQ(gimg_ops_transform_color(src, &opts, &out), GIMG_OK)
      << "the last intent and every defined flag together";
  gimg_raster_destroy(out);

  for (int intent : {(int)GCOL_INTENT_COUNT, 99, -1}) {
    gimg_color_transform_options_srgb(&opts);
    opts.intent = (GCOL_Rendering_Intent)intent;
    out = (GIMG_Raster *)0x1;
    EXPECT_EQ(gimg_ops_transform_color(src, &opts, &out), GIMG_ERR_INVALID)
        << "intent " << intent;
    EXPECT_EQ(out, nullptr);
  }
  for (uint32_t flags : {32u, 0x80000000u, 0xFFFFFFFFu}) {
    gimg_color_transform_options_srgb(&opts);
    opts.flags = flags;
    out = (GIMG_Raster *)0x1;
    EXPECT_EQ(gimg_ops_transform_color(src, &opts, &out), GIMG_ERR_INVALID)
        << "flags " << flags;
    EXPECT_EQ(out, nullptr);
  }
  gimg_raster_destroy(src);
}

TEST(ColorTransform, NullOptionsRefused) {
  GIMG_Raster * src = make_rgba8(1, 1);
  ASSERT_NE(src, nullptr);
  GIMG_Raster * out = (GIMG_Raster *)0x1;
  EXPECT_EQ(gimg_ops_transform_color(src, nullptr, &out), GIMG_ERR_INVALID);
  EXPECT_EQ(out, nullptr);
  gimg_raster_destroy(src);
}

namespace {

GIMG_Raster * make(const GIMG_Pixel_Format * f, uint32_t w, uint32_t h) {
  GIMG_Raster * r = nullptr;
  if (gimg_raster_create(w, h, f, GIMG_RASTER_OWNED, nullptr, 0, &r) !=
      GIMG_OK) {
    return nullptr;
  }
  return r;
}

void tag_icc(GIMG_Raster * r, const std::vector<uint8_t> & icc,
    GCOL_CMYK_Polarity polarity = GCOL_CMYK_POLARITY_UNKNOWN) {
  GCOL_Color_Info ci;
  gcol_color_info_default(&ci);
  ci.icc_bytes = icc.data();
  ci.icc_size = icc.size();
  ci.cmyk_polarity = polarity;
  ASSERT_EQ(gimg_raster_set_color_info(r, &ci), GIMG_OK);
}

void tag_srgb(GIMG_Raster * r, GCOL_Transfer transfer = GCOL_TRANSFER_SRGB) {
  GCOL_Color_Info ci;
  gcol_color_info_default(&ci);
  ASSERT_TRUE(gcol_color_info_set_gamut(&ci, GCOL_PRIMARIES_SRGB));
  ci.transfer = transfer;
  ASSERT_EQ(gimg_raster_set_color_info(r, &ci), GIMG_OK);
}

uint16_t u16_at(const GIMG_Raster * r, size_t i) {
  uint16_t v;
  std::memcpy(&v, (const uint8_t *)gimg_raster_pixels_const(r) + i * 2u, 2);
  return v;
}

float f32_at(const GIMG_Raster * r, size_t i) {
  float v;
  std::memcpy(&v, (const uint8_t *)gimg_raster_pixels_const(r) + i * 4u, 4);
  return v;
}

const uint8_t kRamp[8][4] = {{255, 0, 0, 255}, {0, 255, 0, 255},
    {0, 0, 255, 128}, {200, 100, 50, 255}, {12, 240, 99, 0},
    {128, 128, 128, 255}, {1, 2, 3, 255}, {254, 253, 252, 7}};

/** The same eight pixels through the 8-bit path, as the reference. */
std::vector<uint8_t> via_eight_bits(const std::vector<uint8_t> & icc) {
  GIMG_Raster * src = make(&GIMG_PIXEL_RGBA8, 8, 1);
  std::memcpy(gimg_raster_pixels(src), kRamp, sizeof kRamp);
  tag_icc(src, icc);
  GIMG_Color_Transform_Options o;
  gimg_color_transform_options_srgb(&o);
  GIMG_Raster * out = nullptr;
  EXPECT_EQ(gimg_ops_transform_color(src, &o, &out), GIMG_OK);
  std::vector<uint8_t> v((const uint8_t *)gimg_raster_pixels_const(out),
      (const uint8_t *)gimg_raster_pixels_const(out) + 32);
  gimg_raster_destroy(out);
  gimg_raster_destroy(src);
  return v;
}

} // namespace

// Sixteen and twelve bits go through the same transform as eight, keep
// their depth, and agree with the 8-bit result to within its rounding.  The
// 16-bit result is not an 8-bit one widened: its low byte varies.
TEST(ColorTransform, DeepRgbKeepsItsDepthAndAgreesWithEightBits) {
  auto icc = load_icc("swap_rg.icc");
  ASSERT_FALSE(icc.empty());
  const std::vector<uint8_t> ref = via_eight_bits(icc);
  struct Depth {
    const GIMG_Pixel_Format * f;
    double full;
  } depths[] = {{&GIMG_PIXEL_RGBA16, 65535.0}, {&GIMG_PIXEL_RGBA12, 4095.0}};
  for (const Depth & d : depths) {
    GIMG_Raster * src = make(d.f, 8, 1);
    uint16_t * p = (uint16_t *)gimg_raster_pixels(src);
    for (int i = 0; i < 32; i++) {
      p[i] = (uint16_t)(kRamp[i / 4][i % 4] / 255.0 * d.full + 0.5);
    }
    tag_icc(src, icc);
    GIMG_Color_Transform_Options o;
    gimg_color_transform_options_srgb(&o);
    GIMG_Raster * out = nullptr;
    ASSERT_EQ(gimg_ops_transform_color(src, &o, &out), GIMG_OK);
    ASSERT_EQ(gimg_raster_format(out)->bits_per_channel[0],
        d.f->bits_per_channel[0]);
    bool low_bits = false;
    for (int i = 0; i < 32; i++) {
      const uint16_t v = u16_at(out, (size_t)i);
      EXPECT_LE(v, (uint16_t)d.full);
      EXPECT_NEAR(v / d.full * 255.0, ref[(size_t)i], 1.0) << i;
      if (d.full > 4095.0 && v % 257u != 0u) {
        low_bits = true;
      }
    }
    // Alpha is copied, exactly.
    for (int i = 3; i < 32; i += 4) {
      EXPECT_EQ(u16_at(out, (size_t)i), p[i]);
    }
    if (d.full > 4095.0) {
      EXPECT_TRUE(low_bits) << "16-bit output looks like widened 8-bit";
    }
    gimg_raster_destroy(out);
    gimg_raster_destroy(src);
  }
}

TEST(ColorTransform, Cmyk16AgreesWithCmyk8) {
  auto icc = load_icc("cmyk_mft2.icc");
  ASSERT_FALSE(icc.empty());
  const uint8_t ink[4][4] = {
      {255, 255, 255, 255}, {0, 255, 255, 255}, {128, 64, 32, 200},
      {10, 200, 90, 0}};
  GIMG_Raster * a = make(&GIMG_PIXEL_CMYK8, 4, 1);
  GIMG_Raster * b = make(&GIMG_PIXEL_CMYK16, 4, 1);
  std::memcpy(gimg_raster_pixels(a), ink, sizeof ink);
  uint16_t * w = (uint16_t *)gimg_raster_pixels(b);
  for (int i = 0; i < 16; i++) {
    w[i] = (uint16_t)(ink[i / 4][i % 4] * 257u);
  }
  tag_icc(a, icc, GCOL_CMYK_POLARITY_INK);
  tag_icc(b, icc, GCOL_CMYK_POLARITY_INK);
  GIMG_Color_Transform_Options o;
  gimg_color_transform_options_srgb(&o);
  GIMG_Raster *oa = nullptr, *ob = nullptr;
  ASSERT_EQ(gimg_ops_transform_color(a, &o, &oa), GIMG_OK);
  ASSERT_EQ(gimg_ops_transform_color(b, &o, &ob), GIMG_OK);
  ASSERT_EQ(gimg_raster_format(ob)->channel_model, GIMG_CHANNEL_RGBA);
  ASSERT_EQ(gimg_raster_format(ob)->bits_per_channel[0], 16u);
  const uint8_t * q = (const uint8_t *)gimg_raster_pixels_const(oa);
  for (int i = 0; i < 16; i++) {
    EXPECT_NEAR(u16_at(ob, (size_t)i) / 257.0, q[i], 1.0) << i;
  }
  for (int i = 3; i < 16; i += 4) {
    EXPECT_EQ(u16_at(ob, (size_t)i), 65535u); // Opaque, as CMYK8 gives 255.
  }
  gimg_raster_destroy(oa);
  gimg_raster_destroy(ob);
  gimg_raster_destroy(a);
  gimg_raster_destroy(b);
}

// A gray raster under a gray profile becomes neutral sRGB.  littleCMS 2.16
// answers 64, 128 and 200 of gray_g22.icc as 62, 129 and 201
// (libs/color tests/data/transform/lcms.txt, measured 2026-10-17).
TEST(ColorTransform, GrayProfileToSrgbIsNeutralAsLittleCmsHasIt) {
  auto icc = load_icc("gray_g22.icc");
  ASSERT_FALSE(icc.empty());
  const uint8_t in[5] = {0, 64, 128, 200, 255};
  const uint8_t lcms[5] = {0, 62, 129, 201, 255};
  GIMG_Raster * src = make(&GIMG_PIXEL_GRAY8, 5, 1);
  std::memcpy(gimg_raster_pixels(src), in, 5);
  tag_icc(src, icc);
  GIMG_Color_Transform_Options o;
  gimg_color_transform_options_srgb(&o);
  GIMG_Raster * out = nullptr;
  ASSERT_EQ(gimg_ops_transform_color(src, &o, &out), GIMG_OK);
  ASSERT_EQ(gimg_raster_format(out)->channel_model, GIMG_CHANNEL_RGBA);
  const uint8_t * q = (const uint8_t *)gimg_raster_pixels_const(out);
  for (int i = 0; i < 5; i++) {
    for (int c = 0; c < 3; c++) {
      EXPECT_NEAR(q[i * 4 + c], lcms[i], 1) << i << " " << c;
    }
    EXPECT_EQ(q[i * 4 + 3], 255);
  }
  gimg_raster_destroy(out);

  // Sixteen bits too, into RGBA16.
  GIMG_Raster * deep = make(&GIMG_PIXEL_GRAY16, 5, 1);
  uint16_t * w = (uint16_t *)gimg_raster_pixels(deep);
  for (int i = 0; i < 5; i++) {
    w[i] = (uint16_t)(in[i] * 257u);
  }
  tag_icc(deep, icc);
  ASSERT_EQ(gimg_ops_transform_color(deep, &o, &out), GIMG_OK);
  ASSERT_EQ(gimg_raster_format(out)->bits_per_channel[0], 16u);
  for (int i = 0; i < 5; i++) {
    EXPECT_NEAR(u16_at(out, (size_t)i * 4u) / 257.0, lcms[i], 1.0) << i;
  }
  gimg_raster_destroy(out);
  gimg_raster_destroy(deep);
  gimg_raster_destroy(src);
}

// A gray raster under an RGB description is that space's neutrals: it
// transforms exactly as the RGBA8 raster with R = G = B does.
TEST(ColorTransform, GrayUnderAnRgbDescriptionIsItsNeutrals) {
  auto icc = load_icc("adobergb_g22.icc");
  ASSERT_FALSE(icc.empty());
  GIMG_Raster * g = make(&GIMG_PIXEL_GRAY8, 256, 1);
  GIMG_Raster * c = make(&GIMG_PIXEL_RGBA8, 256, 1);
  uint8_t * gp = (uint8_t *)gimg_raster_pixels(g);
  uint8_t * cp = (uint8_t *)gimg_raster_pixels(c);
  for (int i = 0; i < 256; i++) {
    gp[i] = (uint8_t)i;
    cp[i * 4] = cp[i * 4 + 1] = cp[i * 4 + 2] = (uint8_t)i;
    cp[i * 4 + 3] = 255;
  }
  tag_icc(g, icc);
  tag_icc(c, icc);
  GIMG_Color_Transform_Options o;
  gimg_color_transform_options_srgb(&o);
  GIMG_Raster *og = nullptr, *oc = nullptr;
  ASSERT_EQ(gimg_ops_transform_color(g, &o, &og), GIMG_OK);
  ASSERT_EQ(gimg_ops_transform_color(c, &o, &oc), GIMG_OK);
  EXPECT_TRUE(gimg_ops_raster_equal(og, oc));
  gimg_raster_destroy(og);
  gimg_raster_destroy(oc);
  gimg_raster_destroy(g);
  gimg_raster_destroy(c);
}

// RGB into a gray destination is luminance - littleCMS 2.16 has pure sRGB
// red, green and blue as 129, 219 and 71 of gray_g22.icc - and only an
// opaque picture can go there, because gray has nowhere to put alpha.
TEST(ColorTransform, RgbToGrayIsLuminanceAndRefusesTranslucency) {
  auto icc = load_icc("gray_g22.icc");
  ASSERT_FALSE(icc.empty());
  GIMG_Raster * src = make(&GIMG_PIXEL_RGBA8, 5, 1);
  const uint8_t px[5][4] = {{255, 0, 0, 255}, {0, 255, 0, 255},
      {0, 0, 255, 255}, {255, 255, 255, 255}, {0, 0, 0, 255}};
  const uint8_t lcms[5] = {129, 219, 71, 255, 0};
  std::memcpy(gimg_raster_pixels(src), px, sizeof px);
  tag_srgb(src);
  GIMG_Color_Transform_Options o;
  gimg_color_transform_options_default(&o);
  o.dest.icc_bytes = icc.data();
  o.dest.icc_size = icc.size();
  GIMG_Raster * out = nullptr;
  ASSERT_EQ(gimg_ops_transform_color(src, &o, &out), GIMG_OK);
  ASSERT_EQ(gimg_raster_format(out)->channel_model, GIMG_CHANNEL_GRAY);
  const uint8_t * q = (const uint8_t *)gimg_raster_pixels_const(out);
  for (int i = 0; i < 5; i++) {
    EXPECT_NEAR(q[i], lcms[i], 1) << i;
  }
  gimg_raster_destroy(out);

  ((uint8_t *)gimg_raster_pixels(src))[4 * 2 + 3] = 254;
  out = nullptr;
  EXPECT_EQ(gimg_ops_transform_color(src, &o, &out), GIMG_ERR_UNSUPPORTED);
  EXPECT_EQ(out, nullptr);
  gimg_raster_destroy(src);
}

// A float raster stays float and unbounded: linear 2.0 and 179 into sRGB are
// 1.353 and 9.106. -0.1 is -0.349, the curve mirrored; with
// GCOL_TRANSFORM_NEGATIVE_UNMIRRORED it is -1.292, sRGB's linear segment
// carried below zero, which is littleCMS 2.16's answer for the transform.  This is what a LogLuv decode is transformed with.
TEST(ColorTransform, FloatStaysFloatAndUnbounded) {
  GIMG_Raster * src = make(&GIMG_PIXEL_RGBAF32, 2, 1);
  const float in[8] = {2.0f, 179.0f, -0.1f, 0.25f, 0.5f, 0.25f, 0.125f, 1.0f};
  std::memcpy(gimg_raster_pixels(src), in, sizeof in);
  tag_srgb(src, GCOL_TRANSFER_LINEAR);
  GIMG_Color_Transform_Options o;
  gimg_color_transform_options_srgb(&o);
  GIMG_Raster * out = nullptr;
  ASSERT_EQ(gimg_ops_transform_color(src, &o, &out), GIMG_OK);
  ASSERT_EQ(gimg_raster_format(out)->channel_type, GIMG_CHANNEL_FLOAT);
  const double want[8] = {1.35325599, 9.10596466, -0.349190213, 0.25,
      0.735356987, 0.537098706, 0.388572872, 1.0};
  for (int i = 0; i < 8; i++) {
    EXPECT_NEAR(f32_at(out, (size_t)i), want[i],
        2e-4 * std::fmax(1.0, std::fabs(want[i])))
        << i;
  }
  gimg_raster_destroy(out);

  o.flags = GCOL_TRANSFORM_NEGATIVE_UNMIRRORED;
  out = nullptr;
  ASSERT_EQ(gimg_ops_transform_color(src, &o, &out), GIMG_OK);
  EXPECT_NEAR(f32_at(out, 2), -1.29200006, 3e-4);
  EXPECT_NEAR(f32_at(out, 0), 1.35325599, 3e-4);
  gimg_raster_destroy(out);
  o.flags = 0u;

  GIMG_Raster * gray = make(&GIMG_PIXEL_GRAYF32, 1, 1);
  const float g = 3.0f;
  std::memcpy(gimg_raster_pixels(gray), &g, sizeof g);
  auto icc = load_icc("gray_g22.icc");
  tag_icc(gray, icc);
  ASSERT_EQ(gimg_ops_transform_color(gray, &o, &out), GIMG_OK);
  // littleCMS: gray_g22 3.0 is sRGB 2.832.
  EXPECT_NEAR(f32_at(out, 0), 2.83207655, 2e-4 * 2.84);
  EXPECT_EQ(f32_at(out, 3), 1.0f);
  gimg_raster_destroy(out);
  gimg_raster_destroy(gray);
  gimg_raster_destroy(src);
}

TEST(ColorTransform, WhatHasNoAnswerIsStillRefused) {
  GIMG_Color_Transform_Options o;
  gimg_color_transform_options_srgb(&o);
  GIMG_Raster * out = nullptr;

  // Float into CMYK: there is no float CMYK raster to hold it.
  auto cmyk = load_icc("cmyk_mft2.icc");
  GIMG_Raster * f = make(&GIMG_PIXEL_RGBAF32, 1, 1);
  tag_srgb(f);
  GIMG_Color_Transform_Options to_cmyk;
  gimg_color_transform_options_default(&to_cmyk);
  to_cmyk.dest.icc_bytes = cmyk.data();
  to_cmyk.dest.icc_size = cmyk.size();
  to_cmyk.dest.cmyk_polarity = GCOL_CMYK_POLARITY_INK;
  EXPECT_EQ(gimg_ops_transform_color(f, &to_cmyk, &out), GIMG_ERR_UNSUPPORTED);
  EXPECT_EQ(out, nullptr);
  gimg_raster_destroy(f);

  // Colour samples under a gray profile say nothing about the colour.
  auto gray = load_icc("gray_g22.icc");
  GIMG_Raster * c = make(&GIMG_PIXEL_RGBA8, 1, 1);
  tag_icc(c, gray);
  EXPECT_EQ(gimg_ops_transform_color(c, &o, &out), GIMG_ERR_UNSUPPORTED);
  EXPECT_EQ(out, nullptr);
  gimg_raster_destroy(c);

  // Untagged gray, like untagged RGB, has no space to start from.
  GIMG_Raster * g = make(&GIMG_PIXEL_GRAY8, 1, 1);
  EXPECT_EQ(gimg_ops_transform_color(g, &o, &out), GIMG_ERR_UNSUPPORTED);
  EXPECT_EQ(out, nullptr);
  gimg_raster_destroy(g);
}

TEST(ColorTransform, CmykWithoutPolarityRefused) {
  auto bytes = load_icc("cmyk_mft2.icc");
  ASSERT_FALSE(bytes.empty()) << "cmyk_mft2.icc missing from tests/data/icc/";

  GIMG_Raster * src = make_cmyk8(1, 1);
  ASSERT_NE(src, nullptr);
  GCOL_Color_Info ci;
  gcol_color_info_default(&ci);
  ci.icc_bytes = bytes.data();
  ci.icc_size = bytes.size();
  ci.cmyk_polarity = GCOL_CMYK_POLARITY_UNKNOWN;
  ASSERT_EQ(gimg_raster_set_color_info(src, &ci), GIMG_OK);

  GIMG_Color_Transform_Options opts;
  gimg_color_transform_options_srgb(&opts);
  GIMG_Raster * out = nullptr;
  EXPECT_EQ(gimg_ops_transform_color(src, &opts, &out), GIMG_ERR_UNSUPPORTED);
  EXPECT_EQ(out, nullptr);
  gimg_raster_destroy(src);
}

TEST(ColorTransform, CmykIccToSrgb) {
  auto bytes = load_icc("cmyk_mft2.icc");
  ASSERT_FALSE(bytes.empty());

  GIMG_Raster * src = make_cmyk8(1, 1);
  ASSERT_NE(src, nullptr);
  unsigned char * p = (unsigned char *)gimg_raster_pixels(src);
  /* INK polarity (Adobe/JPEG): 255 = no ink. Full white in, expect bright out. */
  p[0] = 255;
  p[1] = 255;
  p[2] = 255;
  p[3] = 255;

  GCOL_Color_Info ci;
  gcol_color_info_default(&ci);
  ci.icc_bytes = bytes.data();
  ci.icc_size = bytes.size();
  ci.cmyk_polarity = GCOL_CMYK_POLARITY_INK;
  ASSERT_EQ(gimg_raster_set_color_info(src, &ci), GIMG_OK);

  GIMG_Color_Transform_Options opts;
  gimg_color_transform_options_srgb(&opts);
  GIMG_Raster * out = nullptr;
  ASSERT_EQ(gimg_ops_transform_color(src, &opts, &out), GIMG_OK);
  ASSERT_NE(out, nullptr);
  EXPECT_EQ(gimg_raster_format(out)->channel_model, GIMG_CHANNEL_RGBA);
  const unsigned char * q =
      (const unsigned char *)gimg_raster_pixels_const(out);
  EXPECT_EQ(q[3], 255);
  /* Mid-grey CMYK LUT fixtures are coarse; require the result be bright. */
  EXPECT_GT(q[0] + q[1] + q[2], 400);

  gimg_raster_destroy(out);
  gimg_raster_destroy(src);
}

TEST(ColorTransform, UntaggedCmykRefused) {
  GIMG_Raster * src = make_cmyk8(1, 1);
  ASSERT_NE(src, nullptr);
  GCOL_Color_Info ci;
  gcol_color_info_default(&ci);
  ci.cmyk_polarity = GCOL_CMYK_POLARITY_INK;
  ASSERT_EQ(gimg_raster_set_color_info(src, &ci), GIMG_OK);

  GIMG_Color_Transform_Options opts;
  gimg_color_transform_options_srgb(&opts);
  GIMG_Raster * out = nullptr;
  EXPECT_EQ(gimg_ops_transform_color(src, &opts, &out), GIMG_ERR_UNSUPPORTED);
  EXPECT_EQ(out, nullptr);
  gimg_raster_destroy(src);
}

/**
 * Resolver-supplied bytes are ordinary icc_bytes on the raster. Transforming
 * them is how PROFILE_LINKED becomes useful after icc_resolver returns.
 */
TEST(ColorTransform, ResolverSuppliedBytesBehaveLikeEmbedded) {
  auto bytes = load_icc("swap_rg.icc");
  ASSERT_FALSE(bytes.empty());

  GIMG_Raster * src = make_rgba8(1, 1);
  ASSERT_NE(src, nullptr);
  unsigned char * p = (unsigned char *)gimg_raster_pixels(src);
  p[0] = 255;
  p[1] = 0;
  p[2] = 0;
  p[3] = 255;

  GCOL_Color_Info ci;
  gcol_color_info_default(&ci);
  /* Same field the BMP loader fills after a successful icc_resolver. */
  ci.icc_bytes = bytes.data();
  ci.icc_size = bytes.size();
  ASSERT_EQ(gimg_raster_set_color_info(src, &ci), GIMG_OK);

  GIMG_Color_Transform_Options opts;
  gimg_color_transform_options_srgb(&opts);
  GIMG_Raster * out = nullptr;
  ASSERT_EQ(gimg_ops_transform_color(src, &opts, &out), GIMG_OK);
  const unsigned char * q =
      (const unsigned char *)gimg_raster_pixels_const(out);
  EXPECT_GT(q[1], 200);

  gimg_raster_destroy(out);
  gimg_raster_destroy(src);
}

// What libs/color calls an invalid argument is a description that cannot be
// one. The destination is the caller's argument, and each is
// GIMG_ERR_INVALID; the raster's is refused by its setter, and the
// transform's check of it is defence (GIMG_ERR_INTERNAL, below). Until
// 2026-11 every one was GIMG_ERR_UNSUPPORTED, as was
// a destination stating too little to be one, so a caller's mistake read as a
// conversion this library lacks. Each row is checked against a control that
// converts, so a pass is not the transform refusing everything.
TEST(ColorTransform, ADescriptionThatCannotBeOneIsTheCallersMistake) {
  GIMG_Raster * src = make_rgba8(1, 1);
  ASSERT_NE(src, nullptr);
  tag_srgb(src);
  // Opaque, so that the CMYK rows are not refused for an alpha CMYK cannot
  // hold.
  static_cast<uint8_t *>(gimg_raster_pixels(src))[3] = 255u;
  const auto cmyk = load_icc("cmyk_mft2.icc");
  ASSERT_FALSE(cmyk.empty());

  struct Row {
    const char * what;
    void (*spoil)(GIMG_Color_Transform_Options &, const std::vector<uint8_t> &);
  };
  const Row rows[] = {
      {"a destination stating nothing (the default options)",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            gimg_color_transform_options_default(&o);
          }},
      {"a destination with no transfer",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            o.dest.transfer = GCOL_TRANSFER_UNKNOWN;
          }},
      {"a destination with primaries and no white",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            o.dest.white_stated = false;
          }},
      {"a destination white with y = 0",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            o.dest.gamut.white.y = 0.0;
          }},
      {"a destination primary that is not finite",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            o.dest.gamut.red.x = NAN;
          }},
      // libs/color answered GCOL_ERR_UNSUPPORTED for these two (its singular
      // test is an absolute 1e-18, which the second misses by rounding and
      // then inverts into coefficients of 1e16); they were
      // GIMG_ERR_UNSUPPORTED until 2026-11.
      {"three destination primaries on one line (two the same)",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            o.dest.gamut.green = o.dest.gamut.red;
          }},
      {"three destination primaries on one line (blue between red and "
       "green)",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            o.dest.gamut.blue.x =
                (o.dest.gamut.red.x + o.dest.gamut.green.x) / 2.0;
            o.dest.gamut.blue.y =
                (o.dest.gamut.red.y + o.dest.gamut.green.y) / 2.0;
          }},
      {"a destination white on the line through two primaries",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            o.dest.gamut.white.x =
                (o.dest.gamut.red.x + o.dest.gamut.green.x) / 2.0;
            o.dest.gamut.white.y =
                (o.dest.gamut.red.y + o.dest.gamut.green.y) / 2.0;
          }},
      // libs/color applied these as no curve at all, and converted.
      {"a destination gamma of zero",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            o.dest.transfer = GCOL_TRANSFER_GAMMA;
            o.dest.gamma_value = 0.0;
          }},
      {"a destination gamma that is not finite",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            o.dest.transfer = GCOL_TRANSFER_GAMMA;
            o.dest.gamma_value = INFINITY;
          }},
      // The range a power curve's exponent is applied in, 0.01 to 100: until
      // 2026-11 any finite exponent above zero converted.
      {"a destination gamma below 0.01",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            o.dest.transfer = GCOL_TRANSFER_GAMMA;
            o.dest.gamma_value = 0.0099;
          }},
      {"a destination gamma above 100",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            o.dest.transfer = GCOL_TRANSFER_GAMMA;
            o.dest.gamma_value = 100.5;
          }},
      {"a destination parametric exponent above 100",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            o.dest.transfer = GCOL_TRANSFER_PARAMETRIC;
            o.dest.transfer_params[0] = 250.0;
            o.dest.transfer_params[1] = 1.0;
          }},
      {"a destination matrix profile whose curves' gamma is 1/256",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            static std::vector<uint8_t> p =
                trc_gamma(load_icc("srgb_g22.icc"), 1u);
            gimg_color_transform_options_default(&o);
            o.dest.icc_bytes = p.data();
            o.dest.icc_size = p.size();
          }},
      {"a destination transfer past the enum",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            o.dest.transfer = (GCOL_Transfer)99;
          }},
      // GCOL_ERR_FORMAT, which was GIMG_ERR_UNSUPPORTED until 2026-11.
      {"a destination profile that is not a profile",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            static const uint8_t junk[200] = {0, 0, 0, 200}; // its size, no acsp
            gimg_color_transform_options_default(&o);
            o.dest.icc_bytes = junk;
            o.dest.icc_size = sizeof junk;
          }},
      // GCOL_ERR_CORRUPT, which was GIMG_ERR_CORRUPT until 2026-11: libs/color
      // reads the header's size and finds fewer bytes. The bytes are the
      // caller's argument, and a file's damaged profile is left out at load.
      {"a destination profile cut short",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            static std::vector<uint8_t> p = cut_short(load_icc("srgb_g22.icc"));
            gimg_color_transform_options_default(&o);
            o.dest.icc_bytes = p.data();
            o.dest.icc_size = p.size();
          }},
      {"a destination profile whose curve tag runs past its end",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            static std::vector<uint8_t> p =
                curve_past_its_tag(load_icc("srgb_g22.icc"));
            gimg_color_transform_options_default(&o);
            o.dest.icc_bytes = p.data();
            o.dest.icc_size = p.size();
          }},
      {"a destination matrix profile whose red colorant is zero",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            static std::vector<uint8_t> p = zero_red(load_icc("srgb_g22.icc"));
            gimg_color_transform_options_default(&o);
            o.dest.icc_bytes = p.data();
            o.dest.icc_size = p.size();
          }},
      {"a profile length with no profile",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            o.dest.icc_bytes = nullptr;
            o.dest.icc_size = 128u;
          }},
      // Judged whether or not the conversion reads them (until 2026-11 none
      // of these was judged on an RGB matrix path, which reads none).
      {"a destination reference past its enum",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            o.dest.reference = (GCOL_Reference)3;
          }},
      {"a destination sample scale past its enum",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            o.dest.sample_scale = (GCOL_Sample_Scale)3;
          }},
      {"a destination intent past its enum",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            o.dest.intent = (GCOL_Rendering_Intent)4;
          }},
      {"a destination polarity past its enum on an RGB destination",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            o.dest.cmyk_polarity = (GCOL_CMYK_Polarity)3;
          }},
      {"a destination profile with an intent past its enum",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            static std::vector<uint8_t> p = load_icc("srgb_g22.icc");
            gimg_color_transform_options_default(&o);
            o.dest.icc_bytes = p.data();
            o.dest.icc_size = p.size();
            o.dest.intent = (GCOL_Rendering_Intent)9;
          }},
      {"a destination gamma that is not finite beside an sRGB transfer",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            o.dest.gamma_value = NAN;
          }},
      {"a destination parametric term that is not finite beside an sRGB "
       "transfer",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            o.dest.transfer_params[6] = -INFINITY;
          }},
      {"a destination unstated white that is not finite",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            static std::vector<uint8_t> p = load_icc("srgb_g22.icc");
            gimg_color_transform_options_default(&o);
            o.dest.icc_bytes = p.data();
            o.dest.icc_size = p.size();
            o.dest.gamut.white.y = NAN;
          }},
      {"destination profile bytes with no length",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            static const uint8_t some[4] = {0};
            o.dest.icc_bytes = some;
            o.dest.icc_size = 0u;
          }},
      {"a destination black luminance above its white",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            o.dest.white_luminance = 80.0;
            o.dest.black_luminance = 100.0;
          }},
      {"a destination black luminance equal to its white",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> &) {
            o.dest.white_luminance = 80.0;
            o.dest.black_luminance = 80.0;
          }},
      {"a CMYK destination profile with no polarity",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> & c) {
            gimg_color_transform_options_default(&o);
            o.dest.icc_bytes = c.data();
            o.dest.icc_size = c.size();
          }},
      {"a CMYK destination profile with a polarity past the enum",
          [](GIMG_Color_Transform_Options & o, const std::vector<uint8_t> & c) {
            gimg_color_transform_options_default(&o);
            o.dest.icc_bytes = c.data();
            o.dest.icc_size = c.size();
            o.dest.cmyk_polarity = (GCOL_CMYK_Polarity)7;
          }},
  };
  for (const Row & row : rows) {
    SCOPED_TRACE(row.what);
    GIMG_Color_Transform_Options o;
    gimg_color_transform_options_srgb(&o);
    GIMG_Raster * out = (GIMG_Raster *)0x1;
    ASSERT_EQ(gimg_ops_transform_color(src, &o, &out), GIMG_OK) << "control";
    gimg_raster_destroy(out);
    row.spoil(o, cmyk);
    out = (GIMG_Raster *)0x1;
    EXPECT_EQ(gimg_ops_transform_color(src, &o, &out), GIMG_ERR_INVALID);
    EXPECT_EQ(out, nullptr);
  }

  // The CMYK rows' controls: the same profile with a polarity converts.
  {
    GIMG_Color_Transform_Options o;
    gimg_color_transform_options_default(&o);
    o.dest.icc_bytes = cmyk.data();
    o.dest.icc_size = cmyk.size();
    o.dest.cmyk_polarity = GCOL_CMYK_POLARITY_INK;
    GIMG_Raster * out = nullptr;
    EXPECT_EQ(gimg_ops_transform_color(src, &o, &out), GIMG_OK);
    gimg_raster_destroy(out);
  }

  // The source's description. gimg_raster_set_color_info() refuses each of
  // these with GIMG_ERR_INVALID and leaves the raster's as it was, and the
  // decoders leave them out of what they load
  // (tests/codec/test_color_description_load.cpp), so a raster cannot hold
  // one: the transform's own check is defence, and one put there behind the
  // setter's back is GIMG_ERR_INTERNAL (it was GIMG_ERR_INVALID until the
  // setter judged descriptions).
  const GCOL_Color_Info tagged = *gimg_raster_color_info_const(src);
  static const uint8_t junk[200] = {0, 0, 0, 200}; // its size, no acsp
  const struct {
    const char * what;
    void (*spoil)(GCOL_Color_Info &);
  } sources[] = {
      {"a source white with y = 0",
          [](GCOL_Color_Info & c) { c.gamut.white.y = 0.0; }},
      {"three source primaries on one line",
          [](GCOL_Color_Info & c) { c.gamut.blue = c.gamut.green; }},
      {"a source gamma of zero",
          [](GCOL_Color_Info & c) {
            c.transfer = GCOL_TRANSFER_GAMMA;
            c.gamma_value = 0.0;
          }},
      {"a source profile that is not a profile",
          [](GCOL_Color_Info & c) {
            c.icc_bytes = junk;
            c.icc_size = sizeof junk;
          }},
      {"a source intent past its enum",
          [](GCOL_Color_Info & c) { c.intent = (GCOL_Rendering_Intent)4; }},
      {"a source reference past its enum",
          [](GCOL_Color_Info & c) { c.reference = (GCOL_Reference)3; }},
      {"a source polarity past its enum on an RGB raster",
          [](GCOL_Color_Info & c) { c.cmyk_polarity = (GCOL_CMYK_Polarity)3; }},
      {"a source parametric term that is not finite",
          [](GCOL_Color_Info & c) { c.transfer_params[0] = NAN; }},
      {"a source profile cut short",
          [](GCOL_Color_Info & c) {
            static std::vector<uint8_t> p = cut_short(load_icc("srgb_g22.icc"));
            c.icc_bytes = p.data();
            c.icc_size = p.size();
          }},
      {"a source profile length with no bytes",
          [](GCOL_Color_Info & c) {
            c.icc_bytes = nullptr;
            c.icc_size = 532u;
          }},
      {"a source black luminance not below its white",
          [](GCOL_Color_Info & c) {
            c.white_luminance = 80.0;
            c.black_luminance = 80.0;
          }},
      {"a source profile whose curve tag runs past its end",
          [](GCOL_Color_Info & c) {
            static std::vector<uint8_t> p =
                curve_past_its_tag(load_icc("srgb_g22.icc"));
            c.icc_bytes = p.data();
            c.icc_size = p.size();
          }},
  };
  for (const auto & row : sources) {
    SCOPED_TRACE(row.what);
    GCOL_Color_Info ci = tagged;
    row.spoil(ci);
    EXPECT_EQ(gimg_raster_set_color_info(src, &ci), GIMG_ERR_INVALID);
    EXPECT_TRUE(same_color_info(*gimg_raster_color_info_const(src), tagged))
        << "a refused description left the raster's changed";
    GIMG_Color_Transform_Options o;
    gimg_color_transform_options_srgb(&o);
    GIMG_Raster * out = nullptr;
    EXPECT_EQ(gimg_ops_transform_color(src, &o, &out), GIMG_OK) << "control";
    gimg_raster_destroy(out);
    const GCOL_Color_Info kept = *gimg_raster_color_info_const(src);
    store_color_info_unchecked(src, ci);
    out = (GIMG_Raster *)0x1;
    EXPECT_EQ(gimg_ops_transform_color(src, &o, &out), GIMG_ERR_INTERNAL);
    EXPECT_EQ(out, nullptr);
    store_color_info_unchecked(src, kept);
  }
  gimg_raster_destroy(src);
}

// The setter keeps what the rule keeps: a profile that is a profile, whether
// or not this library can apply it to the raster (a CMYK LUT profile on an
// RGBA raster), and a description that states nothing at all.
TEST(ColorTransform, TheRasterSetterKeepsEveryDescriptionTheRuleKeeps) {
  GIMG_Raster * src = make_rgba8(1, 1);
  ASSERT_NE(src, nullptr);
  const std::vector<uint8_t> cmyk = load_icc("cmyk_mft2.icc");
  ASSERT_FALSE(cmyk.empty());
  GCOL_Color_Info ci;
  gcol_color_info_default(&ci);
  EXPECT_EQ(gimg_raster_set_color_info(src, &ci), GIMG_OK) << "nothing stated";
  ci.icc_bytes = cmyk.data();
  ci.icc_size = cmyk.size();
  EXPECT_EQ(gimg_raster_set_color_info(src, &ci), GIMG_OK) << "a LUT profile";
  EXPECT_EQ(gimg_raster_color_info_const(src)->icc_size, cmyk.size());
  gimg_raster_destroy(src);
}

// The other side of the rule: what a description may hold still converts. A
// stated black below a stated white, either unstated (zero), each enum at its
// last value, and finite numbers in fields the transfer does not read.
TEST(ColorTransform, WhatADescriptionMayHoldStillConverts) {
  GIMG_Raster * src = make_rgba8(1, 1);
  ASSERT_NE(src, nullptr);
  tag_srgb(src);
  const struct {
    const char * what;
    void (*set)(GCOL_Color_Info &);
  } rows[] = {
      {"a black below a white",
          [](GCOL_Color_Info & c) {
            c.white_luminance = 80.0;
            c.black_luminance = 0.2;
          }},
      {"a black with no white",
          [](GCOL_Color_Info & c) {
            c.white_luminance = 0.0;
            c.black_luminance = 0.2;
          }},
      {"each enum at its last value",
          [](GCOL_Color_Info & c) {
            c.reference = (GCOL_Reference)(GCOL_REFERENCE_COUNT - 1);
            c.sample_scale = (GCOL_Sample_Scale)(GCOL_SAMPLE_SCALE_COUNT - 1);
            c.intent = (GCOL_Rendering_Intent)(GCOL_INTENT_COUNT - 1);
            c.cmyk_polarity = (GCOL_CMYK_Polarity)(GCOL_CMYK_POLARITY_COUNT - 1);
          }},
      {"a gamma at each end of 0.01 to 100 (the low end)",
          [](GCOL_Color_Info & c) {
            c.transfer = GCOL_TRANSFER_GAMMA;
            c.gamma_value = 0.01;
          }},
      {"a gamma at each end of 0.01 to 100 (the high end)",
          [](GCOL_Color_Info & c) {
            c.transfer = GCOL_TRANSFER_GAMMA;
            c.gamma_value = 100.0;
          }},
      {"a profile whose curves' gamma is 3/256, inside the range",
          [](GCOL_Color_Info & c) {
            static std::vector<uint8_t> p =
                trc_gamma(load_icc("srgb_g22.icc"), 3u);
            c.icc_bytes = p.data();
            c.icc_size = p.size();
          }},
      {"finite numbers the sRGB transfer does not read",
          [](GCOL_Color_Info & c) {
            c.gamma_value = -3.0;
            c.transfer_params[0] = 0.0;
            c.transfer_params[6] = -1.0;
          }},
  };
  for (const auto & row : rows) {
    SCOPED_TRACE(row.what);
    GIMG_Color_Transform_Options o;
    gimg_color_transform_options_srgb(&o);
    row.set(o.dest);
    GIMG_Raster * out = nullptr;
    EXPECT_EQ(gimg_ops_transform_color(src, &o, &out), GIMG_OK) << "dest";
    gimg_raster_destroy(out);
    GCOL_Color_Info ci = *gimg_raster_color_info_const(src);
    row.set(ci);
    ASSERT_EQ(gimg_raster_set_color_info(src, &ci), GIMG_OK);
    gimg_color_transform_options_srgb(&o);
    out = nullptr;
    EXPECT_EQ(gimg_ops_transform_color(src, &o, &out), GIMG_OK) << "source";
    gimg_raster_destroy(out);
    tag_srgb(src);
  }
  gimg_raster_destroy(src);
}

// The other half of the split: what libs/color does not implement stays
// GIMG_ERR_UNSUPPORTED, and so does a source that states no description,
// which is refused rather than guessed.
TEST(ColorTransform, WhatLibsColorDoesNotImplementStaysUnsupported) {
  GIMG_Raster * src = make_rgba8(1, 1);
  ASSERT_NE(src, nullptr);
  tag_srgb(src);
  GIMG_Color_Transform_Options o;
  gimg_color_transform_options_srgb(&o);
  GIMG_Raster * out = nullptr;
  ASSERT_EQ(gimg_ops_transform_color(src, &o, &out), GIMG_OK) << "control";
  gimg_raster_destroy(out);

  // Perceptual and saturation on the matrix path: no gamut map is invented.
  for (GCOL_Rendering_Intent intent :
      {GCOL_INTENT_PERCEPTUAL, GCOL_INTENT_SATURATION}) {
    o.intent = intent;
    out = (GIMG_Raster *)0x1;
    EXPECT_EQ(gimg_ops_transform_color(src, &o, &out), GIMG_ERR_UNSUPPORTED)
        << intent;
    EXPECT_EQ(out, nullptr);
  }
  o.intent = GCOL_INTENT_RELATIVE_COLORIMETRIC;

  // An untagged source has no description to convert from.
  gimg_raster_destroy(src);
  src = make_rgba8(1, 1);
  ASSERT_NE(src, nullptr);
  out = (GIMG_Raster *)0x1;
  gimg_color_transform_options_srgb(&o);
  EXPECT_EQ(gimg_ops_transform_color(src, &o, &out), GIMG_ERR_UNSUPPORTED)
      << "an untagged source";
  EXPECT_EQ(out, nullptr);
  gimg_raster_destroy(src);
}

int main(int argc, char ** argv) {
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
