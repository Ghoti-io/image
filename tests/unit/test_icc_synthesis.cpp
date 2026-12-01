/**
 * @file
 *
 * Can a JPEG carry a color model that arrived without a profile?
 *
 * Every other place this library states a color space, it is repeating one:
 * a profile read from one file written verbatim into the next, a gamut named
 * by a BMP's endpoints coming back out as a PNG's cHRM. A JPEG has neither
 * gAMA nor cHRM nor cICP; APP2 is the only place it can name a color space
 * at all. So a raster that knew its primaries and its gamma but carried no
 * profile had both silently dropped on the way in, and that was the one gap
 * left in the conversion matrix.
 *
 * The profile written for such a raster is manufactured rather than
 * repeated, which makes two things worth asserting that are not worth
 * asserting anywhere else: that it says what the raster said, and that it is
 * never written over a profile the source actually carried.
 *
 * These read the profile out of the saved file rather than calling the
 * builder, because the bytes in the file are the thing that has to be right.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <cstring>
#include <limits>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/color/color.h>
#include <ghoti.io/color/icc.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <string>
#include <vector>

#include "../raster_backdoor.h"

namespace {

constexpr double kS15Fixed16 = 65536.0;
/** D50, the PCS illuminant, as ICC.1:2001-04 section 6.1.6 encodes it. */
constexpr double kD50X = 0x0000F6D6 / kS15Fixed16;
constexpr double kD50Y = 0x00010000 / kS15Fixed16;
constexpr double kD50Z = 0x0000D32D / kS15Fixed16;

/** Defined below, beside the locale machinery it shares a subject with. */
std::string desc_of(const std::vector<uint8_t> & icc);

uint32_t be32(const uint8_t * p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
      ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/** A raster whose color model is stated but whose profile is absent. */
GIMG_Raster * stating(GCOL_Primaries primaries, GCOL_Transfer transfer,
    double gamma, const GIMG_Pixel_Format * format = &GIMG_PIXEL_RGBA8,
    GCOL_Rendering_Intent intent = GCOL_INTENT_PERCEPTUAL) {
  GIMG_Raster * raster = nullptr;
  if (gimg_raster_create(
          16, 16, format, GIMG_RASTER_OWNED, nullptr, 0, &raster) != GIMG_OK ||
      !raster) {
    return nullptr;
  }
  std::memset(gimg_raster_pixels(raster), 0x60,
      gimg_raster_stride_bytes(raster) * 16u);
  GCOL_Color_Info ci;
  gcol_color_info_default(&ci);
  (void)gcol_color_info_set_gamut(&ci, primaries);
  ci.transfer = transfer;
  ci.gamma_value = gamma;
  ci.intent = intent;
  if (gimg_raster_set_color_info(raster, &ci) != GIMG_OK) {
    gimg_raster_destroy(raster);
    return nullptr;
  }
  return raster;
}

/** stating() for a description gimg_raster_set_color_info() refuses: it must
 * refuse it, and the description is then put on the raster behind its back,
 * to see what the writer's own check (defence) does with one. */
GIMG_Raster * stating_refused(GCOL_Primaries primaries, GCOL_Transfer transfer,
    double gamma, const GIMG_Pixel_Format * format = &GIMG_PIXEL_RGBA8,
    GCOL_Rendering_Intent intent = GCOL_INTENT_PERCEPTUAL) {
  GIMG_Raster * raster = stating(primaries, transfer, 2.2, format);
  if (!raster) {
    return nullptr;
  }
  GCOL_Color_Info ci = *gimg_raster_color_info_const(raster);
  ci.gamma_value = gamma;
  ci.intent = intent;
  EXPECT_EQ(gimg_raster_set_color_info(raster, &ci), GIMG_ERR_INVALID);
  store_color_info_unchecked(raster, ci);
  return raster;
}

/** Save a document (taking ownership of @p raster) as @p format. */
::testing::AssertionResult save_as(GIMG_Raster * raster, const char * format,
    std::vector<uint8_t> & out,
    GIMG_Meta_Policy policy = GIMG_META_PRESERVE_ALL) {
  GIMG_Doc * doc = nullptr;
  if (gimg_doc_create(&doc) != GIMG_OK || !doc) {
    gimg_raster_destroy(raster);
    return ::testing::AssertionFailure() << "gimg_doc_create";
  }
  EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, 0), raster));
  GIMG_Stream * stream = nullptr;
  if (gimg_stream_create_memory_output(&stream) != GIMG_OK) {
    gimg_doc_destroy(doc);
    return ::testing::AssertionFailure() << "gimg_stream_create_memory_output";
  }
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = policy;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  GIMG_Result r = gimg_doc_save(doc, stream, format, &opts, &report);
  if (r == GIMG_OK) {
    const void * bytes = nullptr;
    size_t size = 0;
    EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(stream, &bytes, &size));
    out.assign(static_cast<const uint8_t *>(bytes),
        static_cast<const uint8_t *>(bytes) + size);
  }
  gimg_stream_destroy(stream);
  gimg_doc_destroy(doc);
  return r == GIMG_OK
      ? ::testing::AssertionSuccess()
      : ::testing::AssertionFailure() << "save as " << format << ": " << r;
}

/** The ICC profile a saved JPEG's APP2 segments carry, reassembled. */
std::vector<uint8_t> profile_in(const std::vector<uint8_t> & jpeg) {
  std::vector<uint8_t> profile;
  size_t i = 2; // Past SOI.
  while (i + 4 <= jpeg.size() && jpeg[i] == 0xFF) {
    uint8_t marker = jpeg[i + 1];
    if (marker == 0xDA || marker == 0xD9) {
      break;
    }
    size_t len = ((size_t)jpeg[i + 2] << 8) | (size_t)jpeg[i + 3];
    if (len < 2 || i + 2 + len > jpeg.size()) {
      break;
    }
    const uint8_t * payload = jpeg.data() + i + 4;
    size_t payload_len = len - 2;
    if (marker == 0xE2 && payload_len > 14 &&
        std::memcmp(payload, "ICC_PROFILE\0", 12) == 0) {
      profile.insert(profile.end(), payload + 14, payload + payload_len);
    }
    i += 2 + len;
  }
  return profile;
}

/** Offset and size of @p sig in @p profile's tag table, or {0, 0}. */
std::pair<size_t, size_t> tag_in(
    const std::vector<uint8_t> & profile, const char * sig) {
  if (profile.size() < 132) {
    return {0, 0};
  }
  uint32_t count = be32(profile.data() + 128);
  if (count > 64 || 132u + (count * 12u) > profile.size()) {
    return {0, 0};
  }
  for (uint32_t t = 0; t < count; t++) {
    const uint8_t * e = profile.data() + 132 + (t * 12u);
    if (std::memcmp(e, sig, 4) == 0) {
      size_t off = be32(e + 4);
      size_t size = be32(e + 8);
      if (off + size <= profile.size()) {
        return {off, size};
      }
    }
  }
  return {0, 0};
}

/** The three components of an XYZType tag, or all zero when it is absent. */
struct Xyz {
  double x = 0, y = 0, z = 0;
};

Xyz xyz_tag(const std::vector<uint8_t> & profile, const char * sig) {
  auto [off, size] = tag_in(profile, sig);
  if (size < 20 || std::memcmp(profile.data() + off, "XYZ ", 4) != 0) {
    return {};
  }
  return {(double)(int32_t)be32(profile.data() + off + 8) / kS15Fixed16,
      (double)(int32_t)be32(profile.data() + off + 12) / kS15Fixed16,
      (double)(int32_t)be32(profile.data() + off + 16) / kS15Fixed16};
}

} // namespace

/**
 * A raster that states a gamut and a curve must reach a JPEG saying so.
 *
 * This is the gap: before, a save wrote no APP2 at all for such a raster and
 * the statement was lost with nothing to mark its passing.
 */
TEST(JpegSynthesizedIcc, AStatedColorModelBecomesAProfile) {
  std::vector<uint8_t> jpeg;
  ASSERT_TRUE(save_as(
      stating(GCOL_PRIMARIES_ADOBE_RGB, GCOL_TRANSFER_GAMMA, 2.2), "jpeg",
      jpeg));

  std::vector<uint8_t> profile = profile_in(jpeg);
  ASSERT_GE(profile.size(), 128u)
      << "a JPEG saved from a raster that names its color space must carry a "
         "profile: APP2 is the only place the format can say it";
  EXPECT_EQ(std::memcmp(profile.data() + 36, "acsp", 4), 0)
      << "every ICC profile carries 'acsp' at byte 36";
  EXPECT_EQ(be32(profile.data()), (uint32_t)profile.size())
      << "the profile's declared size must match what the segments carried";
  EXPECT_EQ(std::memcmp(profile.data() + 16, "RGB ", 4), 0);
  EXPECT_EQ(std::memcmp(profile.data() + 20, "XYZ ", 4), 0);
}

/**
 * The profile must state the gamut the raster named, not some other one.
 *
 * Adobe RGB differs from sRGB only in its green primary, so a writer that
 * ignored the raster and emitted sRGB would still look plausible; the green
 * colorant is what tells the two apart.
 */
TEST(JpegSynthesizedIcc, TheProfileNamesTheGamutTheRasterNamed) {
  std::vector<uint8_t> adobe_jpeg, srgb_jpeg;
  ASSERT_TRUE(save_as(
      stating(GCOL_PRIMARIES_ADOBE_RGB, GCOL_TRANSFER_GAMMA, 2.2), "jpeg",
      adobe_jpeg));
  ASSERT_TRUE(save_as(
      stating(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SRGB, 0.0), "jpeg",
      srgb_jpeg));

  Xyz adobe_green = xyz_tag(profile_in(adobe_jpeg), "gXYZ");
  Xyz srgb_green = xyz_tag(profile_in(srgb_jpeg), "gXYZ");
  ASSERT_GT(adobe_green.y, 0.0);
  ASSERT_GT(srgb_green.y, 0.0);
  EXPECT_NEAR(adobe_green.y, 0.62567, 0.0001)
      << "Adobe RGB's green luminance, ICC's D50-adapted value";
  EXPECT_NEAR(srgb_green.y, 0.71687, 0.0001) << "sRGB's green luminance";
  EXPECT_GT(srgb_green.y - adobe_green.y, 0.05)
      << "the two gamuts must not come out as the same profile";
}

/**
 * The colorants must sum to the media white point.
 *
 * This is the property that makes a set of matrix colorants well formed: the
 * matrix has to map device white to the profile's white. Asserting it here
 * checks the tabulated values mean what they claim, which comparing them to a
 * copy of themselves would not.
 */
TEST(JpegSynthesizedIcc, ColorantsSumToTheMediaWhitePoint) {
  for (auto primaries : {GCOL_PRIMARIES_SRGB, GCOL_PRIMARIES_ADOBE_RGB}) {
    std::vector<uint8_t> jpeg;
    ASSERT_TRUE(
        save_as(stating(primaries, GCOL_TRANSFER_GAMMA, 2.2), "jpeg", jpeg));
    std::vector<uint8_t> profile = profile_in(jpeg);

    Xyz white = xyz_tag(profile, "wtpt");
    EXPECT_NEAR(white.x, kD50X, 1e-6) << "the PCS illuminant is D50";
    EXPECT_NEAR(white.y, kD50Y, 1e-6);
    EXPECT_NEAR(white.z, kD50Z, 1e-6);

    Xyz r = xyz_tag(profile, "rXYZ");
    Xyz g = xyz_tag(profile, "gXYZ");
    Xyz b = xyz_tag(profile, "bXYZ");
    EXPECT_NEAR(r.x + g.x + b.x, kD50X, 0.0002) << "primaries " << primaries;
    EXPECT_NEAR(r.y + g.y + b.y, kD50Y, 0.0002) << "primaries " << primaries;
    EXPECT_NEAR(r.z + g.z + b.z, kD50Z, 0.0002) << "primaries " << primaries;
  }
}

/**
 * A stated gamma must reach the profile as that gamma.
 *
 * A curveType of one sample point holds a u8Fixed8Number exponent, which is
 * the whole of what GCOL_TRANSFER_GAMMA says.
 */
TEST(JpegSynthesizedIcc, AStatedGammaReachesTheToneCurve) {
  std::vector<uint8_t> jpeg;
  ASSERT_TRUE(save_as(
      stating(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_GAMMA, 1.8), "jpeg", jpeg));
  std::vector<uint8_t> profile = profile_in(jpeg);

  auto [off, size] = tag_in(profile, "rTRC");
  ASSERT_GE(size, 14u);
  EXPECT_EQ(std::memcmp(profile.data() + off, "curv", 4), 0);
  ASSERT_EQ(be32(profile.data() + off + 8), 1u)
      << "a single gamma value is one sample point";
  unsigned raw = ((unsigned)profile.data()[off + 12] << 8) |
      (unsigned)profile.data()[off + 13];
  EXPECT_NEAR((double)raw / 256.0, 1.8, 0.005);
}

/**
 * A linear transfer is the identity curve, and the profile says so twice.
 *
 * ICC's curveType with zero sample points *is* the identity - there is
 * nothing to tabulate and nothing to exponentiate - so linear is the one
 * transfer whose tone curve has no data at all.  That arm had never run, and
 * neither had the one that puts "linear" in the profile's description: every
 * raster the suite synthesized a profile for stated sRGB or a plain gamma.
 *
 * Both halves are asserted, because a curve of zero points is also what an
 * empty or truncated tag looks like.  The description is what says the
 * profile meant it.
 */
TEST(JpegSynthesizedIcc, ALinearTransferIsWrittenAsTheIdentityCurve) {
  std::vector<uint8_t> jpeg;
  ASSERT_TRUE(save_as(
      stating(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_LINEAR, 0.0), "jpeg", jpeg));
  const std::vector<uint8_t> profile = profile_in(jpeg);

  auto [off, size] = tag_in(profile, "rTRC");
  ASSERT_GE(size, 12u);
  EXPECT_EQ(std::memcmp(profile.data() + off, "curv", 4), 0);
  EXPECT_EQ(be32(profile.data() + off + 8), 0u)
      << "zero sample points is the identity, which is what linear means";
  EXPECT_EQ(size, 12u) << "and there is nothing after the count";

  // The description names it, which is what tells this apart from a tag that
  // simply did not get written.
  auto [doff, dsize] = tag_in(profile, "desc");
  ASSERT_GT(dsize, 0u);
  const std::string desc(
      (const char *)profile.data() + doff, (size_t)dsize);
  EXPECT_NE(desc.find("linear"), std::string::npos)
      << "the description should say the transfer is linear; got: " << desc;

  // Control: a gamma of 1.0 is linear in effect but is not the same
  // statement, and comes out as a one-point curve rather than none.
  std::vector<uint8_t> gamma_jpeg;
  ASSERT_TRUE(save_as(stating(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_GAMMA, 1.0),
      "jpeg", gamma_jpeg));
  auto [goff, gsize] = tag_in(profile_in(gamma_jpeg), "rTRC");
  (void)goff;
  EXPECT_GT(gsize, 12u)
      << "a stated gamma carries its exponent even when the exponent is one";
}

/**
 * All three tone curves must describe the same curve.
 *
 * They share one block of tag data, which the spec allows and which keeps a
 * tabulated sRGB curve from being stored three times. Sharing is an easy
 * thing to get wrong in a way no single-channel check would notice.
 */
TEST(JpegSynthesizedIcc, EveryChannelGetsTheSameToneCurve) {
  std::vector<uint8_t> jpeg;
  ASSERT_TRUE(save_as(
      stating(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SRGB, 0.0), "jpeg", jpeg));
  std::vector<uint8_t> profile = profile_in(jpeg);

  auto r = tag_in(profile, "rTRC");
  auto g = tag_in(profile, "gTRC");
  auto b = tag_in(profile, "bTRC");
  ASSERT_GT(r.second, 0u);
  EXPECT_EQ(r, g);
  EXPECT_EQ(r, b);
  EXPECT_EQ(std::memcmp(profile.data() + r.first, "curv", 4), 0);
  EXPECT_GT(be32(profile.data() + r.first + 8), 1u)
      << "the sRGB curve is piecewise and has to be tabulated";
}

/**
 * A profile the source carried must be written, not one built over the top.
 *
 * The library repeats color statements wherever it can; synthesis is only for
 * where there is nothing to repeat. A raster carrying both a profile and a
 * stated model must come out carrying its own profile.
 */
/**
 * The description falls back to the gamut's bare name, and says nothing more.
 *
 * gimg_icc_describe has four arms and three of them were reached: "sRGB" when
 * the primaries and the transfer are both sRGB, "<gamut>, gamma <g>", and
 * "<gamut>, linear". The fourth is what is left - a transfer this library
 * carries but cannot state as a curve alongside primaries that are not sRGB -
 * and nothing had ever produced it, because every raster in the suite either
 * stated sRGB throughout or stated a gamma.
 *
 * The arm matters precisely because it is the silent one: it drops the
 * transfer from the description rather than misstating it, and a reader of
 * the profile has to be able to tell "Display P3" from "Display P3, linear".
 */
TEST(JpegSynthesizedIcc, AnUnstatableTransferLeavesTheDescriptionBare) {
  std::vector<uint8_t> jpeg;
  ASSERT_TRUE(save_as(
      stating(GCOL_PRIMARIES_ADOBE_RGB, GCOL_TRANSFER_SRGB, 0.0), "jpeg",
      jpeg));
  std::string desc = desc_of(profile_in(jpeg));
  EXPECT_EQ(desc, "Adobe RGB (1998)")
      << "sRGB's transfer curve on another gamut names the gamut alone";
  EXPECT_EQ(desc.find(","), std::string::npos)
      << "and adds no clause it cannot support";

  // The control: the same gamut with a transfer it *can* state does say so,
  // so the assertion above is about this arm and not about the gamut.
  std::vector<uint8_t> linear;
  ASSERT_TRUE(save_as(
      stating(GCOL_PRIMARIES_ADOBE_RGB, GCOL_TRANSFER_LINEAR, 0.0), "jpeg",
      linear));
  EXPECT_EQ(desc_of(profile_in(linear)), "Adobe RGB (1998), linear");
}

/**
 * A gamma the curve type cannot hold produces no profile at all.
 *
 * ICC v2's single-point curveType stores the exponent as a u8Fixed8Number, so
 * only (0, 256) is representable. gcol_icc_write refuses the rest, and
 * refuses by writing *nothing* rather than by returning an error: half a
 * colour model is not worth stating, and a profile carrying a wrong exponent
 * is worse than no profile.
 *
 * That gate had never been tested, and testing it settled two other
 * questions. GCOL_Color_Info carries a plain double that nothing polices, so
 * infinity and NaN reach here as easily as 300 does; all of them take this
 * path. And the gate is what makes two guards further down unreachable - the
 * negative clamp in gimg_icc_write_trc and the non-finite early return in
 * gimg_icc_format_gamma, both since removed, since the value they guarded
 * against can no longer arrive.
 */
TEST(JpegSynthesizedIcc, AGammaTheCurveTypeCannotHoldProducesNoProfile) {
  const double inf = std::numeric_limits<double>::infinity();
  struct Case {
    double gamma;
    const char * what;
  };
  static const Case cases[] = {
      {inf, "infinity"},
      {-inf, "negative infinity"},
      {std::numeric_limits<double>::quiet_NaN(), "a NaN"},
      {0.0, "zero, which the range excludes at its lower end"},
      {-2.2, "a negative exponent"},
      {256.0, "exactly 256, which the range excludes at its upper end"},
      {1e9, "far past anything representable"},
  };
  for (const Case & c : cases) {
    SCOPED_TRACE(c.what);
    std::vector<uint8_t> jpeg;
    // The setter refuses each of these, so this is the writer's defence.
    ASSERT_TRUE(save_as(
        stating_refused(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_GAMMA, c.gamma),
        "jpeg", jpeg));
    EXPECT_TRUE(profile_in(jpeg).empty())
        << "a gamma outside (0, 256) must produce no profile, not a wrong one";
  }

  // The control, without which every assertion above would also pass if
  // synthesis had simply stopped working.
  std::vector<uint8_t> good;
  ASSERT_TRUE(save_as(
      stating(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_GAMMA, 2.2), "jpeg", good));
  EXPECT_FALSE(profile_in(good).empty())
      << "a gamma inside the range still produces one";
}

/**
 * A gamma just inside the top of the range still rounds past what fits.
 *
 * The exponent is written as gamma * 256 rounded to nearest, so a gamma the
 * gate admits - anything below 256 - can still land on 65536, which the
 * sixteen bits cannot hold. 255.999 does exactly that. The clamp that catches
 * it is the one arm of the pair that survives the gate above, and it had
 * never run.
 */
TEST(JpegSynthesizedIcc, AGammaAtTheTopOfTheRangeIsClamped) {
  std::vector<uint8_t> jpeg;
  // Past 100, so the setter refuses it and this is the writer's defence.
  ASSERT_TRUE(save_as(
      stating_refused(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_GAMMA, 255.999),
      "jpeg", jpeg));
  std::vector<uint8_t> profile = profile_in(jpeg);
  ASSERT_FALSE(profile.empty()) << "255.999 is inside the range the gate admits";
  auto [off, size] = tag_in(profile, "rTRC");
  ASSERT_GE(size, 14u);
  ASSERT_EQ(be32(profile.data() + off + 8), 1u);
  unsigned raw = ((unsigned)profile.data()[off + 12] << 8) |
      (unsigned)profile.data()[off + 13];
  EXPECT_EQ(raw, 0xFFFFu)
      << "gamma * 256 + 0.5 is 65536 here, which does not fit in sixteen bits";
}

TEST(JpegSynthesizedIcc, ACarriedProfileIsNotReplaced) {
  std::vector<uint8_t> carried(600, 0);
  carried[0] = 0;
  carried[1] = 0;
  carried[2] = 2;
  carried[3] = 88; // Declared size 600.
  std::memcpy(carried.data() + 36, "acsp", 4);
  for (size_t i = 40; i < carried.size(); i++) {
    carried[i] = (uint8_t)((i * 31u) & 0xFFu);
  }

  GIMG_Raster * raster =
      stating(GCOL_PRIMARIES_ADOBE_RGB, GCOL_TRANSFER_GAMMA, 2.2);
  ASSERT_NE(raster, nullptr);
  GCOL_Color_Info ci = *gimg_raster_color_info_const(raster);
  ci.icc_bytes = carried.data();
  ci.icc_size = carried.size();
  ASSERT_EQ(gimg_raster_set_color_info(raster, &ci), GIMG_OK);

  std::vector<uint8_t> jpeg;
  ASSERT_TRUE(save_as(raster, "jpeg", jpeg));
  EXPECT_EQ(profile_in(jpeg), carried)
      << "the profile the raster carried must survive byte for byte, rather "
         "than being replaced by one built from the same raster's model";
}

/**
 * Half a color model must be written as nothing at all.
 *
 * Primaries without a transfer function, or the reverse, cannot become a
 * matrix/TRC profile without inventing the missing half. Inventing it would
 * put a statement in the file that nobody made.
 */
TEST(JpegSynthesizedIcc, HalfAColorModelSaysNothing) {
  struct {
    const char * what;
    GCOL_Primaries primaries;
    GCOL_Transfer transfer;
  } const cases[] = {
      {"a gamut with no curve", GCOL_PRIMARIES_ADOBE_RGB,
          GCOL_TRANSFER_UNKNOWN},
      {"a curve with no gamut", GCOL_PRIMARIES_UNKNOWN, GCOL_TRANSFER_SRGB},
      {"neither", GCOL_PRIMARIES_UNKNOWN, GCOL_TRANSFER_UNKNOWN},
  };
  for (const auto & c : cases) {
    std::vector<uint8_t> jpeg;
    ASSERT_TRUE(save_as(stating(c.primaries, c.transfer, 2.2), "jpeg", jpeg))
        << c.what;
    EXPECT_TRUE(profile_in(jpeg).empty()) << c.what;
  }
}

/**
 * A gray JPEG must not be given an RGB profile.
 *
 * What is synthesized is a three-colorant matrix profile, which describes an
 * RGB frame and nothing else. A gray frame would need a profile of a
 * different kind, and a wrong profile is worse than none.
 */
TEST(JpegSynthesizedIcc, AGrayFrameGetsNoRgbProfile) {
  std::vector<uint8_t> jpeg;
  ASSERT_TRUE(save_as(stating(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SRGB, 0.0,
                          &GIMG_PIXEL_GRAY8),
      "jpeg", jpeg));
  EXPECT_TRUE(profile_in(jpeg).empty())
      << "an RGB matrix profile does not describe a one-component frame";
}

/**
 * The rendering intent the raster states must reach the profile header.
 *
 * It is the one field of the color model that is copied straight through
 * rather than turned into a tag, which makes it the easiest to leave at its
 * default without anyone noticing.
 */
TEST(JpegSynthesizedIcc, TheStatedRenderingIntentReachesTheHeader) {
  const GCOL_Rendering_Intent intents[] = {GCOL_INTENT_PERCEPTUAL,
      GCOL_INTENT_RELATIVE_COLORIMETRIC, GCOL_INTENT_SATURATION,
      GCOL_INTENT_ABSOLUTE_COLORIMETRIC};
  for (auto intent : intents) {
    std::vector<uint8_t> jpeg;
    ASSERT_TRUE(save_as(stating(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_GAMMA, 2.2,
                            &GIMG_PIXEL_RGBA8, intent),
        "jpeg", jpeg));
    std::vector<uint8_t> profile = profile_in(jpeg);
    ASSERT_GE(profile.size(), 128u);
    EXPECT_EQ(be32(profile.data() + 64), (uint32_t)intent)
        << "ICC.1:2001-04 section 6.1.11 puts the intent at byte 64";
  }

  // An intent outside the four ICC defines.  GCOL_Rendering_Intent is an enum
  // and a caller can hold any integer in one, so the writer folds an unknown
  // value to perceptual rather than writing it through - a header field ICC
  // gives four legal values must not carry a fifth.  That fold had never run.
  for (uint32_t bad : {(uint32_t)GCOL_INTENT_COUNT, 7u, 0xFFFFFFFFu}) {
    std::vector<uint8_t> jpeg;
    // The setter refuses an intent past its enum: the writer's defence.
    ASSERT_TRUE(save_as(stating_refused(GCOL_PRIMARIES_SRGB,
                            GCOL_TRANSFER_GAMMA, 2.2, &GIMG_PIXEL_RGBA8,
                            (GCOL_Rendering_Intent)bad),
        "jpeg", jpeg));
    std::vector<uint8_t> profile = profile_in(jpeg);
    ASSERT_GE(profile.size(), 128u);
    EXPECT_EQ(be32(profile.data() + 64), (uint32_t)GCOL_INTENT_PERCEPTUAL)
        << "intent " << bad << " is not one ICC defines, so the header must "
           "say perceptual rather than repeat it";
  }
}

/**
 * The policies that state no color space must not get one built for them.
 *
 * A synthesized profile is a color statement, so it follows the same rule the
 * BMP writer follows: GIMG_META_DROP_ALL states nothing, and
 * GIMG_META_KEEP_RAW_ONLY writes only what the file arrived with - and a
 * model on the raster is not that. Every other policy keeps it, because a
 * color space describes what the samples mean rather than annotating them.
 */
TEST(JpegSynthesizedIcc, ThePolicyDecidesWhetherOneIsBuilt) {
  struct {
    GIMG_Meta_Policy policy;
    const char * name;
    bool expect_profile;
  } const cases[] = {
      {GIMG_META_PRESERVE_ALL, "PRESERVE_ALL", true},
      {GIMG_META_STRIP_GPS, "STRIP_GPS", true},
      {GIMG_META_NORMALIZE_EXIF, "NORMALIZE_EXIF", true},
      {GIMG_META_KEEP_COMMON_ONLY, "KEEP_COMMON_ONLY", true},
      {GIMG_META_DROP_ALL, "DROP_ALL", false},
      {GIMG_META_KEEP_RAW_ONLY, "KEEP_RAW_ONLY", false},
  };
  for (const auto & c : cases) {
    std::vector<uint8_t> jpeg;
    ASSERT_TRUE(save_as(
        stating(GCOL_PRIMARIES_ADOBE_RGB, GCOL_TRANSFER_GAMMA, 2.2), "jpeg",
        jpeg, c.policy))
        << c.name;
    EXPECT_EQ(!profile_in(jpeg).empty(), c.expect_profile) << c.name;
  }
}

/**
 * The documented case, end to end: a calibrated BMP becomes a tagged JPEG.
 *
 * A BMP states its color space in a V4 header's endpoints and gamma fields,
 * carrying no ICC profile at all. That statement used to survive a save as
 * BMP and, since cHRM, as PNG, but died on the way into a JPEG. This walks
 * the whole road - through the BMP writer, the BMP color reader and the JPEG
 * writer - rather than handing the JPEG writer a raster made for it.
 */
TEST(JpegSynthesizedIcc, ACalibratedBmpReachesAJpegStillSayingSo) {
  std::vector<uint8_t> bmp;
  ASSERT_TRUE(save_as(
      stating(GCOL_PRIMARIES_ADOBE_RGB, GCOL_TRANSFER_GAMMA, 2.2), "bmp",
      bmp));

  // What the BMP kept: the model, and deliberately no profile.
  GIMG_Stream * in = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(bmp.data(), bmp.size(), &in), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_load(in, nullptr, nullptr, &doc), GIMG_OK);
  GIMG_Raster * raster = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &raster), GIMG_OK);
  ASSERT_NE(raster, nullptr);
  const GCOL_Color_Info * ci = gimg_raster_color_info_const(raster);
  ASSERT_NE(ci, nullptr);
  EXPECT_EQ(gcol_gamut_identify(&ci->gamut, GCOL_GAMUT_TOLERANCE_DEFAULT),
      GCOL_PRIMARIES_ADOBE_RGB);
  EXPECT_EQ(ci->transfer, GCOL_TRANSFER_GAMMA);
  EXPECT_NEAR(ci->gamma_value, 2.2, 0.01);
  EXPECT_EQ(ci->icc_size, 0u) << "a V4 header states a model without a profile";
  gimg_raster_destroy(raster);

  // Saving that document as a JPEG must not lose it. No raster is attached:
  // the writer decodes for itself, which is the ordinary conversion case.
  std::vector<uint8_t> jpeg;
  GIMG_Stream * out = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = GIMG_META_PRESERVE_ALL;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  ASSERT_EQ(gimg_doc_save(doc, out, "jpeg", &opts, &report), GIMG_OK);
  const void * bytes = nullptr;
  size_t size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &bytes, &size));
  jpeg.assign(static_cast<const uint8_t *>(bytes),
      static_cast<const uint8_t *>(bytes) + size);
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
  gimg_stream_destroy(in);

  std::vector<uint8_t> profile = profile_in(jpeg);
  ASSERT_GE(profile.size(), 128u)
      << "the gamut the BMP named must reach the JPEG as a profile";
  EXPECT_NEAR(xyz_tag(profile, "gXYZ").y, 0.62567, 0.0001)
      << "and must still be Adobe RGB when it gets there";
}

// ---------------------------------------------------------------------------
// A stated model that does not become a profile is reported, never dropped in
// silence
//
// gcol_icc_write() answers GCOL_OK with no bytes when it builds no profile:
// by design for half a model or a gamma its curve cannot hold, and today also
// for a gamut whose colorants libs/color does not tabulate - Display P3,
// BT.2020 and ProPhoto as of 2026-11-30 (libs/color writes 976 bytes for sRGB
// and nothing for those). The JPEG writer took that answer as "nothing to
// say" and wrote an untagged file with no word in the save report. These
// assert the save report instead, and ask libs/color first: a case whose
// premise - that libs/color writes nothing for it - no longer holds skips,
// saying so, rather than failing, so a libs/color that learns to write P3
// turns these into skips and the guard stays.
// ---------------------------------------------------------------------------

namespace {

/** The sentence the JPEG writer reports for a model it could not build a
 * profile for, and for one on a frame that is not three components. */
constexpr const char * kNoProfile = "Color description dropped: a JPEG states "
                                    "color only as an ICC profile, and none "
                                    "could be built";
constexpr const char * kNotRgb = "Color description dropped: a JPEG states "
                                 "color only as an ICC profile, and the JPEG "
                                 "writer builds one only for a three-component "
                                 "frame";

/** save_as() that also hands back the save report's sentences. */
::testing::AssertionResult save_reporting(GIMG_Raster * raster,
    const char * format, std::vector<uint8_t> & out,
    std::vector<std::string> & said,
    GIMG_Meta_Policy policy = GIMG_META_PRESERVE_ALL) {
  said.clear();
  GIMG_Doc * doc = nullptr;
  if (gimg_doc_create(&doc) != GIMG_OK || !doc) {
    gimg_raster_destroy(raster);
    return ::testing::AssertionFailure() << "gimg_doc_create";
  }
  EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, 0), raster));
  GIMG_Stream * stream = nullptr;
  if (gimg_stream_create_memory_output(&stream) != GIMG_OK) {
    gimg_doc_destroy(doc);
    return ::testing::AssertionFailure() << "gimg_stream_create_memory_output";
  }
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.metadata_policy = policy;
  GIMG_Diagnostics diags = GIMG_DIAGNOSTICS_INIT;
  GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
  report.diagnostics = &diags;
  GIMG_Result r = gimg_doc_save(doc, stream, format, &opts, &report);
  if (r == GIMG_OK) {
    const void * bytes = nullptr;
    size_t size = 0;
    EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(stream, &bytes, &size));
    out.assign(static_cast<const uint8_t *>(bytes),
        static_cast<const uint8_t *>(bytes) + size);
  }
  for (size_t i = 0; i < diags.count; i++) {
    said.emplace_back(diags.items[i].recommended_action
            ? diags.items[i].recommended_action
            : "");
  }
  gimg_diagnostics_destroy(&diags);
  gimg_stream_destroy(stream);
  gimg_doc_destroy(doc);
  return r == GIMG_OK
      ? ::testing::AssertionSuccess()
      : ::testing::AssertionFailure() << "save as " << format << ": " << r;
}

/** How many of @p said begin with @p sentence. */
size_t count_said(const std::vector<std::string> & said, const char * sentence) {
  size_t n = 0;
  for (const std::string & s : said) {
    n += s.rfind(sentence, 0) == 0 ? 1u : 0u;
  }
  return n;
}

/** Any sentence about color or a profile at all. */
size_t count_color_said(const std::vector<std::string> & said) {
  size_t n = 0;
  for (const std::string & s : said) {
    n += (s.find("Color") != std::string::npos ||
             s.find("ICC") != std::string::npos)
        ? 1u
        : 0u;
  }
  return n;
}

/** The bytes libs/color builds for a description, asked directly: the
 * premise of each case below. */
size_t libcolor_profile_size(GCOL_Primaries primaries, GCOL_Transfer transfer,
    double gamma) {
  GCOL_Color_Info ci;
  gcol_color_info_default(&ci);
  if (primaries != GCOL_PRIMARIES_UNKNOWN) {
    (void)gcol_color_info_set_gamut(&ci, primaries);
  }
  ci.transfer = transfer;
  ci.gamma_value = gamma;
  void * bytes = nullptr;
  size_t n = 0;
  const GCOL_Result r = gcol_icc_write(nullptr, &ci, &bytes, &n);
  gcol_icc_bytes_free(nullptr, bytes);
  return r == GCOL_OK && bytes ? n : 0u;
}

} // namespace

/**
 * The named defect: a Display P3 raster saved as a JPEG.
 *
 * libs/color returns GCOL_OK and no bytes for Display P3 (sRGB primaries and
 * transfer give 976). Before, the JPEG writer took that as success and wrote
 * the file untagged, with nothing in the save report: the one thing the
 * raster said about its color was gone and nobody was told. The sRGB raster
 * is the control - the same save, a profile written and nothing reported -
 * without which "a warning appears" would also pass if every save warned.
 */
TEST(JpegSynthesizedIcc, ADisplayP3ModelWithNoProfileIsReportedDropped) {
  std::vector<uint8_t> jpeg;
  std::vector<std::string> said;
  ASSERT_TRUE(save_reporting(
      stating(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SRGB, 0.0), "jpeg", jpeg,
      said));
  EXPECT_EQ(profile_in(jpeg).size(), 976u) << "the sRGB control is tagged";
  EXPECT_EQ(count_color_said(said), 0u) << "and nothing is reported lost";

  if (libcolor_profile_size(GCOL_PRIMARIES_DISPLAY_P3, GCOL_TRANSFER_SRGB,
          0.0) != 0u) {
    GTEST_SKIP() << "libs/color now writes a profile for Display P3, so this "
                    "case no longer reaches the writer's no-profile arm; "
                    "HalfAModelIsReportedDropped still does";
  }
  for (GIMG_Meta_Policy policy :
      {GIMG_META_PRESERVE_ALL, GIMG_META_KEEP_COMMON_ONLY}) {
    // The two policies reach the profile writer from its two call sites.
    SCOPED_TRACE(policy == GIMG_META_PRESERVE_ALL ? "PRESERVE_ALL"
                                                  : "KEEP_COMMON_ONLY");
    ASSERT_TRUE(save_reporting(
        stating(GCOL_PRIMARIES_DISPLAY_P3, GCOL_TRANSFER_SRGB, 0.0), "jpeg",
        jpeg, said, policy));
    EXPECT_TRUE(profile_in(jpeg).empty())
        << "no profile was built, and none is written";
    EXPECT_EQ(count_said(said, kNoProfile), 1u)
        << "the P3 description is reported dropped, once";
  }
}

/**
 * Every gamut libs/color builds no profile for is reported the same way, by a
 * guard that does not know which they are. Each is asked of libs/color
 * first; one it has learnt to write is left out, and if none is left the
 * test skips, saying so.
 */
TEST(JpegSynthesizedIcc, EveryGamutWithoutAProfileIsReportedDropped) {
  struct Case {
    GCOL_Primaries primaries;
    GCOL_Transfer transfer;
    double gamma;
    const char * what;
  };
  static const Case cases[] = {
      {GCOL_PRIMARIES_DISPLAY_P3, GCOL_TRANSFER_GAMMA, 2.2, "P3, gamma 2.2"},
      {GCOL_PRIMARIES_DISPLAY_P3, GCOL_TRANSFER_LINEAR, 0.0, "P3, linear"},
      {GCOL_PRIMARIES_BT2020, GCOL_TRANSFER_SRGB, 0.0, "BT.2020"},
      {GCOL_PRIMARIES_PROPHOTO, GCOL_TRANSFER_GAMMA, 1.8, "ProPhoto"},
  };
  size_t asked = 0;
  for (const Case & c : cases) {
    SCOPED_TRACE(c.what);
    if (libcolor_profile_size(c.primaries, c.transfer, c.gamma) != 0u) {
      continue; // libs/color writes this one now; the premise is gone.
    }
    asked++;
    std::vector<uint8_t> jpeg;
    std::vector<std::string> said;
    ASSERT_TRUE(save_reporting(
        stating(c.primaries, c.transfer, c.gamma), "jpeg", jpeg, said));
    EXPECT_TRUE(profile_in(jpeg).empty());
    EXPECT_EQ(count_said(said, kNoProfile), 1u);
  }
  // The control: Adobe RGB, which libs/color writes, is tagged and silent.
  std::vector<uint8_t> jpeg;
  std::vector<std::string> said;
  ASSERT_TRUE(save_reporting(
      stating(GCOL_PRIMARIES_ADOBE_RGB, GCOL_TRANSFER_GAMMA, 2.2), "jpeg", jpeg,
      said));
  EXPECT_EQ(profile_in(jpeg).size(), 492u);
  EXPECT_EQ(count_color_said(said), 0u);
  if (asked == 0u) {
    GTEST_SKIP() << "libs/color now writes a profile for every gamut this "
                    "test names; HalfAModelIsReportedDropped still reaches "
                    "the no-profile arm";
  }
}

/**
 * Half a model, the case libs/color declines by design (its documentation:
 * "NULL when info does not state enough"), takes the same arm, and does not
 * depend on which gamuts libs/color tabulates - so this is the case that keeps
 * the guard seen to work after libs/color writes Display P3. A raster that
 * states nothing at all is the control: no profile and nothing reported,
 * because there was nothing to lose.
 */
TEST(JpegSynthesizedIcc, HalfAModelIsReportedDropped) {
  struct Case {
    const char * what;
    GCOL_Primaries primaries;
    GCOL_Transfer transfer;
    size_t expect;
  };
  static const Case cases[] = {
      {"a gamut with no curve", GCOL_PRIMARIES_ADOBE_RGB,
          GCOL_TRANSFER_UNKNOWN, 1u},
      {"a curve with no gamut", GCOL_PRIMARIES_UNKNOWN, GCOL_TRANSFER_SRGB,
          1u},
      {"neither", GCOL_PRIMARIES_UNKNOWN, GCOL_TRANSFER_UNKNOWN, 0u},
  };
  for (const Case & c : cases) {
    SCOPED_TRACE(c.what);
    ASSERT_EQ(libcolor_profile_size(c.primaries, c.transfer, 2.2), 0u)
        << "libs/color documents that it builds nothing for half a model";
    std::vector<uint8_t> jpeg;
    std::vector<std::string> said;
    ASSERT_TRUE(save_reporting(
        stating(c.primaries, c.transfer, 2.2), "jpeg", jpeg, said));
    EXPECT_TRUE(profile_in(jpeg).empty());
    EXPECT_EQ(count_said(said, kNoProfile), c.expect);
    EXPECT_EQ(count_color_said(said), c.expect);
  }

  // A white point alone is a statement too (a TIFF may carry WhitePoint and
  // no PrimaryChromaticities).
  GIMG_Raster * raster =
      stating(GCOL_PRIMARIES_UNKNOWN, GCOL_TRANSFER_UNKNOWN, 2.2);
  ASSERT_NE(raster, nullptr);
  GCOL_Color_Info ci = *gimg_raster_color_info_const(raster);
  ci.gamut.white = {0.3127, 0.3290};
  ci.white_stated = true;
  ASSERT_EQ(gimg_raster_set_color_info(raster, &ci), GIMG_OK);
  std::vector<uint8_t> jpeg;
  std::vector<std::string> said;
  ASSERT_TRUE(save_reporting(raster, "jpeg", jpeg, said));
  EXPECT_TRUE(profile_in(jpeg).empty());
  EXPECT_EQ(count_said(said, kNoProfile), 1u) << "a white point alone";
}

/**
 * A gray frame gets no RGB profile (AGrayFrameGetsNoRgbProfile), and the
 * model it stated is reported dropped rather than left out in silence. A gray
 * raster stating nothing is the control.
 */
TEST(JpegSynthesizedIcc, AGrayFramesModelIsReportedDropped) {
  std::vector<uint8_t> jpeg;
  std::vector<std::string> said;
  ASSERT_TRUE(save_reporting(stating(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SRGB,
                                 0.0, &GIMG_PIXEL_GRAY8),
      "jpeg", jpeg, said));
  EXPECT_TRUE(profile_in(jpeg).empty());
  EXPECT_EQ(count_said(said, kNotRgb), 1u);
  EXPECT_EQ(count_color_said(said), 1u);

  ASSERT_TRUE(save_reporting(stating(GCOL_PRIMARIES_UNKNOWN,
                                 GCOL_TRANSFER_UNKNOWN, 0.0, &GIMG_PIXEL_GRAY8),
      "jpeg", jpeg, said));
  EXPECT_EQ(count_color_said(said), 0u) << "a gray raster that states nothing";
}

/**
 * The policies that write no profile do not report one dropped: DROP_ALL and
 * KEEP_RAW_ONLY remove the color read from the raster, which is what was
 * asked for (ThePolicyDecidesWhetherOneIsBuilt).
 */
TEST(JpegSynthesizedIcc, APolicyThatWritesNoProfileReportsNoneDropped) {
  for (GIMG_Meta_Policy policy :
      {GIMG_META_DROP_ALL, GIMG_META_KEEP_RAW_ONLY}) {
    std::vector<uint8_t> jpeg;
    std::vector<std::string> said;
    ASSERT_TRUE(save_reporting(
        stating(GCOL_PRIMARIES_ADOBE_RGB, GCOL_TRANSFER_UNKNOWN, 0.0), "jpeg",
        jpeg, said, policy));
    EXPECT_TRUE(profile_in(jpeg).empty());
    EXPECT_EQ(count_color_said(said), 0u) << (int)policy;
  }
}

namespace {

/** What libs/color's own profile for a description says its curve is, read
 * back through its own parser: GCOL_TRANSFER_COUNT when it builds none. */
GCOL_Transfer libcolor_profile_transfer(const GCOL_Color_Info & ci) {
  void * bytes = nullptr;
  size_t n = 0;
  GCOL_Transfer said = GCOL_TRANSFER_COUNT;
  if (gcol_icc_write(nullptr, &ci, &bytes, &n) == GCOL_OK && bytes && n) {
    GCOL_ICC_Profile * p = nullptr;
    if (gcol_icc_parse(nullptr, nullptr, bytes, n, &p) == GCOL_OK) {
      GCOL_Color_Info back;
      gcol_color_info_default(&back);
      if (gcol_icc_to_color_info(p, &back) == GCOL_OK) {
        said = back.transfer;
      }
      gcol_icc_free(p);
    }
  }
  gcol_icc_bytes_free(nullptr, bytes);
  return said;
}

} // namespace

/**
 * A profile that states a different curve is not written.
 *
 * libs/color (ef88910) answers BT.709's camera curve, BT.1886, PQ and HLG
 * with a profile whose tone curves are sRGB's: the same 976 bytes as an sRGB
 * raster. The JPEG writer embedded it, so a PQ raster was saved as a JPEG that
 * says it is sRGB, which is a wrong statement and worse than none. The writer
 * now reads every built profile back before using it, so such a raster gets no
 * profile and the save report says its description was dropped. Each case is
 * asked of libs/color first: once it builds a profile that reads back as the
 * curve asked for, the case expects that profile, tagged and silent, so the
 * test follows libs/color rather than pinning its defect. sRGB and linear on
 * the same gamut are the controls.
 */
TEST(JpegSynthesizedIcc, AProfileThatStatesAnotherCurveIsNotWritten) {
  struct Case {
    const char * what;
    GCOL_Transfer transfer;
  };
  static const Case cases[] = {
      {"BT.709's curve", GCOL_TRANSFER_PARAMETRIC},
      {"BT.1886", GCOL_TRANSFER_BT1886},
      {"PQ", GCOL_TRANSFER_PQ},
      {"HLG", GCOL_TRANSFER_HLG},
  };
  size_t misstated = 0;
  for (const Case & c : cases) {
    SCOPED_TRACE(c.what);
    GIMG_Raster * raster =
        stating(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_UNKNOWN, 0.0);
    ASSERT_NE(raster, nullptr);
    GCOL_Color_Info ci = *gimg_raster_color_info_const(raster);
    ci.transfer = c.transfer;
    if (c.transfer == GCOL_TRANSFER_PARAMETRIC) {
      // H.273 code 1 as libs/color reads it (cicp.c).
      const double terms[] = {
          1.0 / 0.45, 1.0 / 1.099, 0.099 / 1.099, 1.0 / 4.5, 0.081};
      for (size_t i = 0; i < 5; i++) {
        ci.transfer_params[i] = terms[i];
      }
    }
    (void)gcol_transfer_conventions(
        ci.transfer, &ci.reference, &ci.sample_scale, &ci.white_luminance);
    ASSERT_EQ(gimg_raster_set_color_info(raster, &ci), GIMG_OK);
    const GCOL_Transfer built = libcolor_profile_transfer(ci);
    std::vector<uint8_t> jpeg;
    std::vector<std::string> said;
    ASSERT_TRUE(save_reporting(raster, "jpeg", jpeg, said));
    if (built == c.transfer) {
      EXPECT_FALSE(profile_in(jpeg).empty()) << "libs/color states it now";
      EXPECT_EQ(count_color_said(said), 0u);
      continue;
    }
    misstated += built != GCOL_TRANSFER_COUNT ? 1u : 0u;
    EXPECT_TRUE(profile_in(jpeg).empty())
        << "a profile stating curve " << (int)built << " is not written for "
        << "a raster stating curve " << (int)c.transfer;
    EXPECT_EQ(count_said(said, kNoProfile), 1u);
  }
  for (GCOL_Transfer control : {GCOL_TRANSFER_SRGB, GCOL_TRANSFER_LINEAR}) {
    std::vector<uint8_t> jpeg;
    std::vector<std::string> said;
    ASSERT_TRUE(save_reporting(
        stating(GCOL_PRIMARIES_SRGB, control, 0.0), "jpeg", jpeg, said));
    EXPECT_FALSE(profile_in(jpeg).empty()) << (int)control;
    EXPECT_EQ(count_color_said(said), 0u) << (int)control;
  }
  RecordProperty("libcolor_misstated_curves", (int)misstated);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

// ---------------------------------------------------------------------------
// LC_NUMERIC and the profile description
// ---------------------------------------------------------------------------

#include <ghoti.io/color/icc.h>

#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <locale.h>

// glibc's newlocale() keeps one allocation for the LOCPATH search list, made
// in __argz_add_sep and never released - freelocale() does not take it back.
// Reaching a generated locale requires LOCPATH, so the test below cannot avoid
// it, and under `make test-asan` LeakSanitizer reported it and failed the run.
// That is my doing: the locale test arrived without this and the ASan gate has
// been red on it since.
//
// The suppression lives HERE, as LeakSanitizer's own per-binary hook, rather
// than in a shared suppressions file: it applies to this one executable, it
// sits next to the reason, and it cannot quietly widen to cover the other
// suites later. __argz_add_sep is reachable only from glibc's locale-path
// parsing, which nothing in this library calls. The same hook, for the same
// reason, is in model's tests/unit/test_locale.cpp.
//
// Checked rather than assumed: with a 1234-byte leak planted in a test body,
// LeakSanitizer reported that one and went on suppressing the two glibc ones,
// so the template narrows to what it names.
//
// That direction is the whole proof, and the other direction is worth nothing.
// A plant that IS reported while the suppression is on shows the suppression
// did not hide it. A plant that is NOT reported shows only that LSan could
// reach it, which says nothing about the suppression at all - and that is the
// easy mistake, because an unreported plant looks exactly like an over-wide
// template.
//
// It took three tries to get a plant LSan would report, because it reaches
// more than you expect: a pointer left in a dead stack slot is found by its
// conservative stack scan, and one inside a heap block that has already been
// freed is found too, because ASan's quarantine keeps that block's contents
// around. Only dropping the reference before the thing holding it goes away
// produces a block LSan calls unreachable:
//
//     volatile void * p = malloc(1234);                      invisible
//     h = malloc(8); h[0] = malloc(1234); free(h);           invisible
//     h = malloc(8); h[0] = malloc(1234); h[0] = 0; free(h); reported
//
// When re-running this, test for the planted allocation's own size. Do NOT
// grep for "detected memory leaks": with the suppression off, the glibc leak
// raises that banner by itself, so the banner cannot tell you which leak was
// seen. model's test_locale.cpp carries the same three shapes and the same
// warning - that detector trap was found there, on this control, and it had
// the suppression looking guilty for several minutes.
extern "C" const char * __lsan_default_suppressions(void) {
  return "leak:__argz_add_sep\n";
}

namespace {

#if defined(_WIN32)

/**
 * A comma-decimal locale on Windows, or unusable if there is none.
 *
 * Windows has no locale_t, newlocale or uselocale, and needs nothing
 * generated: every installation carries the German locale under its
 * Windows name. So this holds the name, and InLocale below switches to it
 * with setlocale(). The MSVCRT that MINGW64 links cannot make that per
 * thread, so the switch is process-wide for the few lines InLocale is alive;
 * nothing else runs in this process while it is. Both mingw's printf, which
 * the C++ test gets, and the CRT's, which the C library gets, take their
 * decimal point from it.
 */
class CommaLocale {
public:
  CommaLocale() {
    for (const char * name :
        {"German_Germany.1252", "German", "French_France.1252", "de-DE"}) {
      if (writes_a_comma(name)) {
        name_ = name;
        return;
      }
    }
  }
  bool usable() const { return !name_.empty(); }
  const char * get() const { return name_.c_str(); }

private:
  static bool writes_a_comma(const char * name) {
    const char * current = setlocale(LC_NUMERIC, nullptr);
    const std::string saved = current ? current : "C";
    if (!setlocale(LC_NUMERIC, name)) { return false; }
    char b[16];
    std::snprintf(b, sizeof(b), "%.1f", 0.5);
    setlocale(LC_NUMERIC, saved.c_str());
    return std::strchr(b, ',') != nullptr;
  }
  std::string name_;
};

/** Formats in @p comma's LC_NUMERIC for as long as this lives. */
class InLocale {
public:
  explicit InLocale(const CommaLocale & comma) {
    const char * current = setlocale(LC_NUMERIC, nullptr);
    saved_ = current ? current : "C";
    setlocale(LC_NUMERIC, comma.get());
  }
  ~InLocale() { setlocale(LC_NUMERIC, saved_.c_str()); }
  InLocale(const InLocale &) = delete;
  InLocale & operator=(const InLocale &) = delete;

private:
  std::string saved_;
};

#else

/**
 * A comma-decimal locale, generated on demand, or unusable if impossible.
 *
 * The pattern - and the LD_PRELOAD caveat - is model's
 * tests/unit/test_locale.cpp. Debian here installs four locales and none of
 * them uses a comma, so a test that merely asked for de_DE would call
 * setlocale(), get NULL, and quietly assert nothing.
 */
class CommaLocale {
public:
  CommaLocale() {
    for (const char * name : {"de_DE.UTF-8", "fr_FR.UTF-8", "de_DE.utf8"}) {
      handle_ = newlocale(LC_NUMERIC_MASK, name, (locale_t)0);
      if (handle_ && writes_a_comma()) { return; }
      if (handle_) { freelocale(handle_); handle_ = (locale_t)0; }
    }
    const char * tmp = std::getenv("TMPDIR");
    dir_ = std::string(tmp ? tmp : "/tmp") + "/gimg-locale-XXXXXX";
    std::vector<char> t(dir_.begin(), dir_.end());
    t.push_back('\0');
    if (!mkdtemp(t.data())) { return; }
    dir_ = t.data();
    // LD_PRELOAD is stripped for the child: under the ASan suite the
    // sanitizer runtime is preloaded, system() hands it to localedef, and
    // LeakSanitizer then fails localedef for leaks of its own - which would
    // read here as "no comma locale exists".
    const std::string cmd = "env -u LD_PRELOAD -u LD_LIBRARY_PATH "
                            "localedef -i de_DE -f UTF-8 '" + dir_ +
        "/de_DE.UTF-8' >/dev/null 2>&1";
    if (std::system(cmd.c_str()) != 0) { return; }
    setenv("LOCPATH", dir_.c_str(), 1);
    handle_ = newlocale(LC_NUMERIC_MASK, "de_DE.UTF-8", (locale_t)0);
    if (handle_ && !writes_a_comma()) {
      freelocale(handle_);
      handle_ = (locale_t)0;
    }
  }
  ~CommaLocale() { if (handle_) { freelocale(handle_); } }
  bool usable() const { return handle_ != (locale_t)0; }
  locale_t get() const { return handle_; }

private:
  bool writes_a_comma() const {
    locale_t prev = uselocale(handle_);
    char b[16];
    std::snprintf(b, sizeof(b), "%.1f", 0.5);
    uselocale(prev);
    return std::strchr(b, ',') != nullptr;
  }
  locale_t handle_ = (locale_t)0;
  std::string dir_;
};

/** Formats in @p comma's LC_NUMERIC, on this thread, for as long as this
 * lives. */
class InLocale {
public:
  explicit InLocale(const CommaLocale & comma)
      : prev_(uselocale(comma.get())) {}
  ~InLocale() { uselocale(prev_); }
  InLocale(const InLocale &) = delete;
  InLocale & operator=(const InLocale &) = delete;

private:
  locale_t prev_;
};

#endif

/** The ASCII of the profile's desc tag, or empty if it has none. */
std::string desc_of(const std::vector<uint8_t> & icc) {
  if (icc.size() < 132) { return std::string(); }
  const uint32_t tags = ((uint32_t)icc[128] << 24) | ((uint32_t)icc[129] << 16) |
      ((uint32_t)icc[130] << 8) | (uint32_t)icc[131];
  for (uint32_t i = 0; i < tags; i++) {
    const size_t e = 132u + (size_t)i * 12u;
    if (e + 12u > icc.size()) { break; }
    if (std::memcmp(&icc[e], "desc", 4) != 0) { continue; }
    auto be = [&](size_t at) {
      return ((uint32_t)icc[at] << 24) | ((uint32_t)icc[at + 1] << 16) |
          ((uint32_t)icc[at + 2] << 8) | (uint32_t)icc[at + 3];
    };
    const uint32_t off = be(e + 4);
    const uint32_t len = be(e + 8);
    if ((size_t)off + len > icc.size() || len < 12u) { break; }
    const uint32_t ascii_len = be((size_t)off + 8);
    if (ascii_len == 0u || (size_t)off + 12u + ascii_len > icc.size()) { break; }
    return std::string((const char *)&icc[off + 12u], ascii_len - 1u);
  }
  return std::string();
}

std::vector<uint8_t> synth(const GCOL_Color_Info & info) {
  void * bytes = nullptr;
  size_t n = 0;
  if (gcol_icc_write(nullptr, &info, &bytes, &n) != GCOL_OK || !bytes) {
    return std::vector<uint8_t>();
  }
  std::vector<uint8_t> out((uint8_t *)bytes, (uint8_t *)bytes + n);
  free(bytes);
  return out;
}

GCOL_Color_Info gamma_info(double g) {
  GCOL_Color_Info info;
  std::memset(&info, 0, sizeof(info));
  (void)gcol_color_info_set_gamut(&info, GCOL_PRIMARIES_SRGB);
  info.transfer = GCOL_TRANSFER_GAMMA;
  info.gamma_value = g;
  return info;
}

} // namespace

/**
 * A synthesized profile is the same bytes whatever LC_NUMERIC says.
 *
 * The description carries the gamma as text, and printf takes its decimal
 * separator from the locale - so before the fix a host that had called
 * setlocale(LC_ALL, "") on a German system embedded "gamma 2,2" in every PNG
 * iCCP and JPEG APP2 it wrote. Nothing mis-parses, because desc is free-form
 * ASCII; what breaks is that the bytes of a saved file depend on the
 * environment rather than on the document and the options.
 *
 * This fails rather than skips when no comma locale can be had. A locale test
 * that skips reports success on the one machine where it could have found
 * something.
 */
TEST(IccSynthesis, TheProfileDoesNotDependOnLcNumeric) {
  CommaLocale comma;
  ASSERT_TRUE(comma.usable())
      << "no comma-decimal locale could be found or generated, so this test "
         "cannot see the defect it guards; install one or make localedef work";

  for (const double g : {2.2, 1.8, 2.4, 1.0, 0.45455}) {
    const GCOL_Color_Info info = gamma_info(g);

    const std::vector<uint8_t> in_c = synth(info);
    ASSERT_FALSE(in_c.empty()) << "synthesis failed for gamma " << g;

    std::vector<uint8_t> in_comma;
    {
      InLocale in(comma);
      in_comma = synth(info);
    }
    ASSERT_FALSE(in_comma.empty());

    EXPECT_EQ(desc_of(in_c), desc_of(in_comma))
        << "the description changed under a comma locale for gamma " << g;
    EXPECT_TRUE(in_c == in_comma)
        << "the profile bytes changed under a comma locale for gamma " << g;
    // The description separates name from value with ", ", so only the
    // number itself can say whether LC_NUMERIC leaked.
    const std::string d = desc_of(in_c);
    const size_t at = d.rfind("gamma ");
    ASSERT_NE(at, std::string::npos) << "no gamma in the description: " << d;
    EXPECT_EQ(d.find(',', at), std::string::npos)
        << "a comma reached the gamma value: " << d;
  }
}

/** The control: the generated locale really does change printf. */
TEST(IccSynthesis, TheCommaLocaleActuallyChangesPrintf) {
  CommaLocale comma;
  ASSERT_TRUE(comma.usable());
  char c_buf[16];
  std::snprintf(c_buf, sizeof(c_buf), "%.4g", 2.2);
  char comma_buf[16];
  {
    InLocale in(comma);
    std::snprintf(comma_buf, sizeof(comma_buf), "%.4g", 2.2);
  }
  EXPECT_STREQ(c_buf, "2.2");
  EXPECT_STREQ(comma_buf, "2,2")
      << "the locale under test does not change the separator, so the test "
         "above would pass against unfixed code";
}
