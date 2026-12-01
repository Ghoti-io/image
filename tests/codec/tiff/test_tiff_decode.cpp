/**
 * @file
 *
 * What the TIFF decoder makes of the fixtures in tests/data/tiff/.
 *
 * Three of the tests here need no reference decoder, which is the point of
 * them: they assert a property the format guarantees, so they are pinned to
 * TIFF 6.0 rather than to this library's own opinion.
 *
 *   - **The byte-order pair.** The same picture written "II" and "MM" must
 *     decode to the same bytes. Nothing else in this suite can catch a
 *     field read from the wrong end.
 *   - **Tiled against stripped.** The same picture cut into tiles and cut
 *     into strips must decode alike. That is the decode model's central
 *     claim - that a tile is a storage layout and not something a caller
 *     sees - stated as a test rather than as a comment.
 *   - **The ramp itself.** The fixtures carry a gradient with no symmetry,
 *     computed here from the same formula the generator used, so a decode
 *     that transposed or mirrored the image would fail rather than merely
 *     disagree with a sibling.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <cstdint>
#include <cstring>
#include <fstream>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/color/color.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/ops.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <iterator>
#include <string>
#include <vector>

namespace {

std::vector<uint8_t> slurp(const std::string & name) {
  std::ifstream f(std::string(GIMG_TEST_DATA_TIFF) + "/" + name,
      std::ios::binary);
  return std::vector<uint8_t>(
      (std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

/** A loaded document that cleans up after itself. */
class Loaded {
public:
  GIMG_Result load(const std::string & name,
      const GIMG_Load_Options * options = nullptr) {
    bytes_ = slurp(name);
    if (bytes_.empty()) { return GIMG_ERR_IO; }
    if (gimg_stream_create_memory(bytes_.data(), bytes_.size(), &stream_) !=
        GIMG_OK) {
      return GIMG_ERR_INTERNAL;
    }
    return gimg_doc_load(stream_, options, &diag_, &doc_);
  }
  /** What the load said. */
  const GIMG_Diagnostics & diagnostics() const { return diag_; }
  ~Loaded() {
    if (raster_) { gimg_raster_destroy(raster_); }
    gimg_diagnostics_destroy(&diag_);
    if (doc_) { gimg_doc_destroy(doc_); }
    if (stream_) { gimg_stream_destroy(stream_); }
  }
  GIMG_Doc * doc() const { return doc_; }

  /** Item @p index decoded, as a flat copy of its rows without the stride. */
  std::vector<uint8_t> pixels(size_t index = 0) {
    std::vector<uint8_t> out;
    if (raster_) { gimg_raster_destroy(raster_); raster_ = nullptr; }
    if (gimg_item_decode(gimg_doc_item(doc_, index), nullptr, &raster_) !=
            GIMG_OK ||
        !raster_) {
      return out;
    }
    const uint32_t w = gimg_raster_width(raster_);
    const uint32_t h = gimg_raster_height(raster_);
    const size_t bpp = gimg_raster_bytes_per_pixel(
        gimg_raster_format(raster_));
    const size_t stride = gimg_raster_stride_bytes(raster_);
    const uint8_t * p = (const uint8_t *)gimg_raster_pixels(raster_);
    out.reserve((size_t)w * h * bpp);
    for (uint32_t y = 0; y < h; y++) {
      out.insert(out.end(), p + (y * stride), p + (y * stride) + (w * bpp));
    }
    return out;
  }
  GIMG_Raster * raster() const { return raster_; }

  /** Whether any diagnostic's text contains @p needle. */
  bool said(const char * needle) const {
    for (size_t i = 0; i < diag_.count; i++) {
      const char * a = diag_.items[i].recommended_action;
      if (a && std::string(a).find(needle) != std::string::npos) {
        return true;
      }
    }
    return false;
  }
  std::string reasons() const {
    std::string s;
    for (size_t i = 0; i < diag_.count; i++) {
      if (diag_.items[i].recommended_action) {
        s += std::string(s.empty() ? "" : " | ") +
            diag_.items[i].recommended_action;
      }
    }
    return s.empty() ? "(nothing)" : s;
  }

private:
  std::vector<uint8_t> bytes_;
  GIMG_Stream * stream_ = nullptr;
  GIMG_Doc * doc_ = nullptr;
  GIMG_Raster * raster_ = nullptr;
  GIMG_Diagnostics diag_ = GIMG_DIAGNOSTICS_INIT;
};

/** The gradient tests/data/tiff/generate.py writes, recomputed here. */
std::vector<uint8_t> gray_ramp(uint32_t w, uint32_t h) {
  std::vector<uint8_t> out;
  const uint32_t last = (w * h) > 1u ? (w * h - 1u) : 1u;
  for (uint32_t i = 0; i < w * h; i++) {
    out.push_back((uint8_t)((i * 255u) / last));
  }
  return out;
}

} // namespace

TEST(TiffDecode, TheSamePictureInBothByteOrdersDecodesAlike) {
  Loaded le, be;
  ASSERT_EQ(le.load("tiff_4x4_gray8_le.tif"), GIMG_OK) << le.reasons();
  ASSERT_EQ(be.load("tiff_4x4_gray8_be.tif"), GIMG_OK) << be.reasons();
  const std::vector<uint8_t> a = le.pixels();
  const std::vector<uint8_t> b = be.pixels();
  ASSERT_FALSE(a.empty());
  EXPECT_EQ(a, b) << "a field was read from the wrong end of its bytes";
  // And both are the picture the generator wrote, not merely each other.
  EXPECT_EQ(a, gray_ramp(4, 4));
}

TEST(TiffDecode, ABigTiffOfThatPictureMatchesItInBothByteOrders) {
  // Version 43, 20-byte entries, strip offsets stored as LONG8. The picture
  // is the gray ramp the classic pair carries, so a reader that only
  // understood the 12-byte entry would not come back with these pixels.
  Loaded classic, le, be;
  ASSERT_EQ(classic.load("tiff_4x4_gray8_le.tif"), GIMG_OK);
  ASSERT_EQ(le.load("tiff_4x4_gray8_bigtiff_le.tif"), GIMG_OK) << le.reasons();
  ASSERT_EQ(be.load("tiff_4x4_gray8_bigtiff_be.tif"), GIMG_OK) << be.reasons();
  EXPECT_EQ(le.pixels(), classic.pixels());
  EXPECT_EQ(be.pixels(), classic.pixels());
  EXPECT_EQ(le.pixels(), gray_ramp(4, 4));
}

TEST(TiffDecode, ATiledImageAndAStrippedOneAgree) {
  // Six pixels across with four-pixel tiles, so the right-hand and bottom
  // tiles are half padding. The padding is stored and must be dropped.
  Loaded tiled, stripped;
  ASSERT_EQ(tiled.load("tiff_6x6_tiled.tif"), GIMG_OK) << tiled.reasons();
  ASSERT_EQ(stripped.load("tiff_6x6_stripped.tif"), GIMG_OK)
      << stripped.reasons();
  const std::vector<uint8_t> t = tiled.pixels();
  const std::vector<uint8_t> s = stripped.pixels();
  ASSERT_FALSE(t.empty());
  EXPECT_EQ(t, s) << "a tile is a storage layout; the picture is the same";
  EXPECT_EQ(t, gray_ramp(6, 6));
  EXPECT_EQ(gimg_raster_width(tiled.raster()), 6u);
  EXPECT_EQ(gimg_raster_height(tiled.raster()), 6u);
  // Four-pixel tiles are not the multiple of 16 TIFF 6.0 section 15
  // requires, so the tiled file is read as stored and says so, once, as
  // damage at the directory naming TileWidth (322), and a strict load
  // refuses it; the stripped one says nothing and a strict load reads it.
  const GIMG_Diagnostics & said = tiled.diagnostics();
  ASSERT_EQ(said.count, 1u) << tiled.reasons();
  EXPECT_EQ(said.items[0].severity, GIMG_DIAG_WARNING);
  EXPECT_EQ(said.items[0].cause, GIMG_DIAG_CAUSE_DAMAGE);
  EXPECT_EQ(said.items[0].chunk_or_tag_id, 322u);
  EXPECT_TRUE(tiled.said("TileWidth or TileLength is not a multiple of 16"))
      << tiled.reasons();
  EXPECT_EQ(stripped.diagnostics().count, 0u) << stripped.reasons();
  GIMG_Load_Options strict = GIMG_LOAD_OPTIONS_INIT;
  strict.strict = 1;
  Loaded tiled_strict, stripped_strict;
  EXPECT_EQ(tiled_strict.load("tiff_6x6_tiled.tif", &strict),
      GIMG_ERR_CORRUPT);
  EXPECT_TRUE(
      tiled_strict.said("TileWidth or TileLength is not a multiple of 16"))
      << tiled_strict.reasons();
  EXPECT_EQ(stripped_strict.load("tiff_6x6_stripped.tif", &strict), GIMG_OK)
      << stripped_strict.reasons();
}

TEST(TiffDecode, SeveralStripsCarryOnePicture) {
  Loaded img;
  ASSERT_EQ(img.load("tiff_8x8_four_strips.tif"), GIMG_OK) << img.reasons();
  EXPECT_EQ(img.pixels(), gray_ramp(8, 8));
}

TEST(TiffDecode, WhiteIsZeroIsTheComplementOfBlackIsZero) {
  Loaded black, white;
  ASSERT_EQ(black.load("tiff_4x4_gray8_le.tif"), GIMG_OK);
  ASSERT_EQ(white.load("tiff_4x4_whitezero.tif"), GIMG_OK);
  const std::vector<uint8_t> b = black.pixels();
  const std::vector<uint8_t> w = white.pixels();
  ASSERT_EQ(b.size(), w.size());
  ASSERT_FALSE(b.empty());
  for (size_t i = 0; i < b.size(); i++) {
    EXPECT_EQ((int)w[i], 255 - (int)b[i])
        << "sample " << i << ": zero is white in one file and black in the "
                             "other, and the samples are the same bytes";
  }
}

TEST(TiffDecode, AnRgbImageComesBackAsOpaqueRgba) {
  Loaded img;
  ASSERT_EQ(img.load("tiff_4x4_rgb.tif"), GIMG_OK) << img.reasons();
  const std::vector<uint8_t> p = img.pixels();
  ASSERT_EQ(p.size(), 4u * 4u * 4u);
  for (size_t i = 0; i < 16; i++) {
    const uint32_t x = (uint32_t)(i % 4), y = (uint32_t)(i / 4);
    EXPECT_EQ(p[i * 4 + 0], (uint8_t)(x * 255 / 3));
    EXPECT_EQ(p[i * 4 + 1], (uint8_t)(y * 255 / 3));
    EXPECT_EQ(p[i * 4 + 3], 255u) << "an RGB image has no transparency";
  }
}

TEST(TiffDecode, AssociatedAlphaIsDividedBackOut) {
  // The two files hold the same picture, one with the colour premultiplied by
  // its alpha and one without. This library's RGBA8 is unassociated, so both
  // must come back the same - to within the rounding that multiplying and
  // dividing by an eight-bit alpha costs.
  Loaded plain, assoc;
  ASSERT_EQ(plain.load("tiff_4x4_rgba.tif"), GIMG_OK) << plain.reasons();
  ASSERT_EQ(assoc.load("tiff_4x4_rgba_associated.tif"), GIMG_OK)
      << assoc.reasons();
  const std::vector<uint8_t> a = plain.pixels();
  const std::vector<uint8_t> b = assoc.pixels();
  ASSERT_EQ(a.size(), b.size());
  ASSERT_FALSE(a.empty());
  for (size_t i = 0; i < a.size(); i += 4) {
    EXPECT_EQ(a[i + 3], b[i + 3]) << "alpha itself is not premultiplied";
    if (a[i + 3] == 0u) {
      continue; // A fully transparent pixel keeps no colour to compare.
    }
    for (size_t k = 0; k < 3; k++) {
      // The round trip through an alpha of `a` cannot be exact: the error is
      // bounded by one step of that alpha, which is 255/alpha.
      const int tolerance = 1 + (255 / (int)a[i + 3]);
      EXPECT_NEAR((int)a[i + k], (int)b[i + k], tolerance)
          << "pixel " << (i / 4) << " channel " << k << " at alpha "
          << (int)a[i + 3];
    }
  }
}

TEST(TiffDecode, APaletteImageIsExpandedThroughItsColorMap) {
  Loaded img;
  ASSERT_EQ(img.load("tiff_4x4_palette.tif"), GIMG_OK) << img.reasons();
  const std::vector<uint8_t> p = img.pixels();
  ASSERT_EQ(p.size(), 4u * 4u * 4u);
  // The generator's map: index 0 black, 1 red, 2 green, 3 a pale blue; the
  // picture is (x + y) % 4.
  const uint8_t want[4][3] = {
      {0, 0, 0}, {255, 0, 0}, {0, 255, 0}, {128, 128, 255}};
  for (uint32_t y = 0; y < 4; y++) {
    for (uint32_t x = 0; x < 4; x++) {
      const size_t at = ((size_t)y * 4u + x) * 4u;
      const unsigned idx = (x + y) % 4u;
      for (size_t k = 0; k < 3; k++) {
        EXPECT_NEAR((int)p[at + k], (int)want[idx][k], 1)
            << "pixel (" << x << "," << y << ") channel " << k;
      }
      EXPECT_EQ(p[at + 3], 255u);
    }
  }
}

TEST(TiffDecode, EveryDirectoryIsItsOwnPicture) {
  Loaded img;
  ASSERT_EQ(img.load("tiff_two_pages.tif"), GIMG_OK) << img.reasons();
  ASSERT_EQ(gimg_doc_item_count(img.doc()), 2u);
  // Pages, not frames: a multi-page TIFF is several pictures, and each item
  // says so rather than being a moment of one.
  for (size_t i = 0; i < 2; i++) {
    EXPECT_EQ(gimg_item_role(gimg_doc_item(img.doc(), i)), GIMG_ITEM_IMAGE);
  }
  const std::vector<uint8_t> first = img.pixels(0);
  EXPECT_EQ(first, gray_ramp(4, 4));
  const std::vector<uint8_t> second = img.pixels(1);
  ASSERT_EQ(second.size(), first.size());
  for (size_t i = 0; i < first.size(); i++) {
    EXPECT_EQ((int)second[i], 255 - (int)first[i]);
  }
}

TEST(TiffDecode, EverySubByteDepthUnpacksMostSignificantBitFirst) {
  // A row is padded to a byte boundary (TIFF 6.0 section 3), so six pixels at
  // four bits is three bytes and not two and a half. A decoder that computed
  // two and a half shears the picture one pixel further left on every row,
  // which is why the fixtures are six wide rather than a multiple of eight.
  struct Depth {
    const char * file;
    unsigned bits;
  };
  const Depth depths[] = {
      {"tiff_6x5_gray1.tif", 1u},
      {"tiff_6x5_gray2.tif", 2u},
      {"tiff_6x5_gray4.tif", 4u},
  };
  for (const Depth & d : depths) {
    SCOPED_TRACE(d.file);
    Loaded img;
    ASSERT_EQ(img.load(d.file), GIMG_OK) << img.reasons();
    const std::vector<uint8_t> p = img.pixels();
    ASSERT_EQ(p.size(), 6u * 5u);
    const unsigned top = (1u << d.bits) - 1u;
    for (uint32_t i = 0; i < 30u; i++) {
      // The generator's ramp, and the expansion the format implies: 255 is
      // divisible by 1, 3 and 15, so this conversion is exact at every
      // sub-byte depth and no reader has a rounding choice to make.
      const unsigned stored = (i * top) / 29u;
      EXPECT_EQ((unsigned)p[i], (stored * 255u) / top)
          << "sample " << i << " at " << d.bits << " bits";
    }
  }
}

TEST(TiffDecode, SixteenBitsStaySixteenBitsAndBothOrdersAgree) {
  Loaded le, be;
  ASSERT_EQ(le.load("tiff_4x4_gray16_le.tif"), GIMG_OK) << le.reasons();
  ASSERT_EQ(be.load("tiff_4x4_gray16_be.tif"), GIMG_OK) << be.reasons();
  const std::vector<uint8_t> a = le.pixels();
  const std::vector<uint8_t> b = be.pixels();
  ASSERT_EQ(a.size(), 4u * 4u * 2u) << "a 16-bit file must not be narrowed";
  // The raster carries a copy of the format, not the address of the library's
  // constant, so the fields are what say which format it is.
  const GIMG_Pixel_Format * gray16 = gimg_raster_format(le.raster());
  ASSERT_NE(gray16, nullptr);
  EXPECT_EQ(gray16->channel_count, 1u);
  EXPECT_EQ(gimg_pixel_format_channel_bits(gray16, 0), 16u);
  // The byte-order pair again, and at sixteen bits it is the case that
  // matters: this is the one place a file's declared order reaches past the
  // header and into the pixels.
  EXPECT_EQ(a, b);
  const uint16_t * v = (const uint16_t *)(const void *)a.data();
  for (uint32_t i = 0; i < 16u; i++) {
    EXPECT_EQ((unsigned)v[i], (i * 65535u) / 15u) << "sample " << i;
  }

  Loaded rgb;
  ASSERT_EQ(rgb.load("tiff_4x4_rgb16.tif"), GIMG_OK) << rgb.reasons();
  const std::vector<uint8_t> c = rgb.pixels();
  ASSERT_EQ(c.size(), 4u * 4u * 8u);
  const GIMG_Pixel_Format * rgba16 = gimg_raster_format(rgb.raster());
  ASSERT_NE(rgba16, nullptr);
  EXPECT_EQ(rgba16->channel_count, 4u);
  EXPECT_EQ(gimg_pixel_format_channel_bits(rgba16, 0), 16u);
  const uint16_t * w = (const uint16_t *)(const void *)c.data();
  EXPECT_EQ((unsigned)w[3], 65535u) << "an RGB image has no transparency";
}

TEST(TiffDecode, APaletteIsTheSamePictureAtEveryIndexWidth) {
  // The same four colours and the same (x + y) % 4 picture, once with
  // eight-bit indices and once with four-bit. Nothing about the picture
  // depends on how wide its indices are, so the two rasters are the same
  // bytes - a property that needs no reference decoder and catches an
  // unpacking error that a single-depth test would call correct.
  Loaded eight, four;
  ASSERT_EQ(eight.load("tiff_4x4_palette.tif"), GIMG_OK) << eight.reasons();
  ASSERT_EQ(four.load("tiff_4x4_palette4.tif"), GIMG_OK) << four.reasons();
  const std::vector<uint8_t> a = eight.pixels();
  ASSERT_FALSE(a.empty());
  EXPECT_EQ(a, four.pixels());
}

TEST(TiffDecode, PlanarAndInterleavedAreTheSamePicture) {
  // PlanarConfiguration 2 is a storage layout and nothing else: the same
  // picture with its channels written one plane after another. The third
  // member of the family this codec's tests are built on - the byte-order
  // pair and the tiled/stripped pair being the other two - and like them it
  // needs no reference decoder to be worth running.
  Loaded interleaved, planar;
  ASSERT_EQ(interleaved.load("tiff_4x4_rgb.tif"), GIMG_OK)
      << interleaved.reasons();
  ASSERT_EQ(planar.load("tiff_4x4_rgb_planar.tif"), GIMG_OK)
      << planar.reasons();
  const std::vector<uint8_t> a = interleaved.pixels();
  ASSERT_FALSE(a.empty());
  EXPECT_EQ(a, planar.pixels());
}

TEST(TiffDecode, ASeparatedImageComesBackAsInk) {
  // "Separated" is the specification's word (section 16) and CMYK is what
  // every file that uses it means. It comes back as CMYK rather than
  // converted to RGB, because converting is a colour decision the caller can
  // make with gimg_ops_convert and the codec cannot unmake.
  Loaded img;
  ASSERT_EQ(img.load("tiff_4x4_cmyk.tif"), GIMG_OK) << img.reasons();
  // pixels() is what decodes, so the raster only exists after it.
  const std::vector<uint8_t> p = img.pixels();
  ASSERT_EQ(p.size(), 4u * 4u * 4u);
  const GIMG_Pixel_Format * fmt = gimg_raster_format(img.raster());
  ASSERT_NE(fmt, nullptr);
  EXPECT_EQ(fmt->channel_model, GIMG_CHANNEL_CMYK);
  EXPECT_EQ(fmt->channel_count, 4u);
  for (size_t i = 0; i < 16u; i++) {
    const uint32_t x = (uint32_t)(i % 4), y = (uint32_t)(i / 4);
    EXPECT_EQ(p[i * 4 + 0], (uint8_t)(x * 255 / 3)) << "cyan at " << i;
    EXPECT_EQ(p[i * 4 + 1], (uint8_t)(y * 255 / 3)) << "magenta at " << i;
    EXPECT_EQ(p[i * 4 + 3], 16u) << "black at " << i;
  }
}

TEST(TiffDecode, ASeparatedImageSaysZeroIsNoInk) {
  // TIFF 6.0 section 16: DotRange defaults to 0 for the 0% dot and
  // 2^BitsPerSample - 1 for the 100% dot, so a separated page's 0 is no ink -
  // GCOL_CMYK_POLARITY_REFLECTION, the reverse of a JPEG's Adobe samples. The
  // raster said nothing, and the two readings are negatives of each other, so
  // every operation that has to know refused it: no RGB conversion, no colour
  // transform. Found by the image-rs comparison in test_second_reference.cpp,
  // which could not put this file beside its reference for the same reason.
  Loaded img;
  ASSERT_EQ(img.load("tiff_4x4_cmyk.tif"), GIMG_OK) << img.reasons();
  ASSERT_FALSE(img.pixels().empty());
  const GCOL_Color_Info * ci = gimg_raster_color_info_const(img.raster());
  ASSERT_NE(ci, nullptr);
  EXPECT_EQ(ci->cmyk_polarity, GCOL_CMYK_POLARITY_REFLECTION);

  GIMG_Raster * rgb = nullptr;
  ASSERT_EQ(gimg_ops_convert_pixel_format(img.raster(), &GIMG_PIXEL_RGBA8, &rgb),
      GIMG_OK);
  ASSERT_NE(rgb, nullptr);
  // Cyan x*255/3 across, magenta y*255/3 down, yellow (x+y)*255/6, black 16:
  // with 0 as no ink each channel is (255 - ink)(255 - K)/255, rounded. The
  // top-left pixel carries no colourant and comes out as the paper under 16
  // of black; the top-right carries full cyan and half yellow.
  const uint8_t * px = (const uint8_t *)gimg_raster_pixels_const(rgb);
  const uint8_t top_left[4] = {239, 239, 239, 255};
  const uint8_t top_right[4] = {0, 239, 120, 255};
  EXPECT_EQ(std::memcmp(px, top_left, 4), 0)
      << (int)px[0] << " " << (int)px[1] << " " << (int)px[2];
  EXPECT_EQ(std::memcmp(px + 12, top_right, 4), 0)
      << (int)px[12] << " " << (int)px[13] << " " << (int)px[14];
  gimg_raster_destroy(rgb);
}

TEST(TiffDecode, EveryCompressionIsTheSamePicture) {
  // One picture, six spellings. A compression is a storage layout like the
  // others this file tests - the byte orders, the tile grid, the planes - so
  // every member of this family must decode to the same bytes as the stored
  // one, and a subtly wrong decompressor fails rather than merely looking
  // plausible.
  //
  // The LZW fixture is worth a word. Its encoder is written out in
  // tests/data/tiff/generate.py from TIFF 6.0 section 13 rather than taken
  // from a library, and the decoder is Ghoti.io Compress's, so the two ends
  // are independent implementations of the same text. That matters most for
  // the early code-width change - the width goes up at 511 rather than 512 -
  // which every LZW-in-TIFF implementation has had to discover, and which
  // shifts every code after the first 254 by one bit when it is missed.
  const char * const files[] = {
      "tiff_16x8_none.tif",
      "tiff_16x8_packbits.tif",
      "tiff_16x8_lzw.tif",
      "tiff_16x8_deflate.tif",
      "tiff_16x8_lzw_predictor.tif",
      "tiff_16x8_deflate_predictor.tif",
  };
  Loaded stored;
  ASSERT_EQ(stored.load(files[0]), GIMG_OK) << stored.reasons();
  const std::vector<uint8_t> want = stored.pixels();
  ASSERT_EQ(want, gray_ramp(16, 8));

  for (const char * name : files) {
    SCOPED_TRACE(name);
    Loaded img;
    ASSERT_EQ(img.load(name), GIMG_OK) << img.reasons();
    EXPECT_EQ(img.pixels(), want);
  }
}

TEST(TiffDecode, AnAbsurdRowsPerStripIsBoundedByThePicture) {
  // The fuzzer's first find. Nothing in this file contradicts anything else -
  // one strip, one offset, one byte count - and it declares 536,870,920 rows
  // per strip for an image eight rows tall. Sizing the decompression buffer
  // by the tag rather than by the picture asked for 8.6 GB of memory.
  //
  // It is a perfectly ordinary picture and decodes to one.
  Loaded img;
  ASSERT_EQ(img.load("tiff_16x8_absurd_rows_per_strip.tif"), GIMG_OK)
      << img.reasons();
  EXPECT_EQ(img.pixels(), gray_ramp(16, 8));
}

TEST(TiffDecode, MetadataSurvivesALoadAndASave) {
  // A TIFF is what professional colour work is stored in, so a profile that
  // arrived has to leave again: a file whose profile was dropped in passing
  // is a file whose colours mean something else, and nothing says so. The
  // same goes for the orientation a camera wrote and the XMP a cataloguing
  // tool did.
  //
  // The round trip is the assertion rather than the read, because a reader
  // that keeps a profile and a writer that drops it look identical from
  // inside the reader.
  Loaded img;
  ASSERT_EQ(img.load("tiff_4x4_metadata.tif"), GIMG_OK) << img.reasons();
  const std::vector<uint8_t> want_pixels = img.pixels();
  ASSERT_FALSE(want_pixels.empty());

  const GCOL_Color_Info * info = gimg_raster_color_info_const(img.raster());
  ASSERT_NE(info, nullptr);
  ASSERT_NE(info->icc_bytes, nullptr) << "the profile did not reach the raster";
  const size_t icc_size = info->icc_size;
  // tests/data/icc/srgb_g22.icc, which the generator embeds: the number is
  // its, and a change there should fail here.
  EXPECT_EQ(icc_size, 532u);
  std::vector<uint8_t> want_icc(
      (const uint8_t *)info->icc_bytes, (const uint8_t *)info->icc_bytes + icc_size);

  GIMG_Meta_Common * common = gimg_doc_meta_common(img.doc());
  ASSERT_NE(common, nullptr);
  EXPECT_EQ((int)gimg_meta_common_orientation(common), 6);
  ASSERT_NE(gimg_meta_common_description(common), nullptr);
  EXPECT_STREQ(gimg_meta_common_description(common), "a fixture");

  GIMG_Meta_Raw * raw = gimg_doc_meta_raw(img.doc());
  ASSERT_NE(raw, nullptr);
  size_t xmp_size = 0;
  ASSERT_EQ(gimg_meta_raw_get(raw, "tiff", 700u, nullptr, &xmp_size), GIMG_OK);
  EXPECT_GT(xmp_size, 0u);
  // TIFF 6.0 section 8. The short ones sit in the entry; the rest sit in the
  // pool. Either path dropping its NUL, or the writer running out of
  // directory slots, fails here.
  // `n` is the ASCII count, NULs included. Copyright is two notices, so a
  // comparison that stops at the first NUL would pass while dropping "editor".
  const struct {
    uint32_t tag;
    const char * text;
    size_t n;
  } tags[] = {
      {269u, "ab", 3u},
      {271u, "Acme", 5u},
      {272u, "Flatbed", 8u},
      {285u, "p1", 3u},
      {305u, "ghoti", 6u},
      {306u, "2026:10:04 01:09:00", 20u},
      {315u, "Ada", 4u},
      {316u, "desk", 5u},
      {33432u, "photo\0editor", 13u},
  };
  for (const auto & tag : tags) {
    SCOPED_TRACE(tag.tag);
    size_t n = 0;
    ASSERT_EQ(gimg_meta_raw_get(raw, "tiff", tag.tag, nullptr, &n), GIMG_OK);
    ASSERT_EQ(n, tag.n);
    std::vector<char> buf(n);
    ASSERT_EQ(gimg_meta_raw_get(raw, "tiff", tag.tag, buf.data(), &n), GIMG_OK);
    EXPECT_EQ(std::memcmp(buf.data(), tag.text, tag.n), 0);
  }

  // Out and back.
  GIMG_Stream * out = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  GIMG_Save_Report rep = GIMG_SAVE_REPORT_INIT;
  ASSERT_EQ(gimg_doc_save(img.doc(), out, "tiff", &opts, &rep), GIMG_OK);
  const void * bytes = nullptr;
  size_t size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &bytes, &size));

  GIMG_Stream * back = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(bytes, size, &back), GIMG_OK);
  GIMG_Doc * again = nullptr;
  ASSERT_EQ(gimg_doc_load(back, nullptr, nullptr, &again), GIMG_OK);
  GIMG_Raster * raster = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(again, 0), nullptr, &raster),
      GIMG_OK);

  const GCOL_Color_Info * back_info = gimg_raster_color_info_const(raster);
  ASSERT_NE(back_info, nullptr);
  ASSERT_NE(back_info->icc_bytes, nullptr) << "the profile was dropped on save";
  ASSERT_EQ(back_info->icc_size, want_icc.size());
  EXPECT_EQ(std::memcmp(back_info->icc_bytes, want_icc.data(),
                want_icc.size()),
      0)
      << "the profile changed on the way out and back";

  // **The orientation is applied, not carried.** gimg_item_decode rotates
  // the raster for every codec here, so the pixels that reach a writer are
  // the display image and the file it writes declares no orientation -
  // absent means 1, which is what those pixels are. Writing the source's tag
  // beside already-rotated pixels would have the next reader rotate them
  // again, and the first draft of this writer did exactly that.
  //
  // So the assertion is that the picture survives, not that the tag does.
  GIMG_Meta_Common * back_common = gimg_doc_meta_common(again);
  if (back_common) {
    const GIMG_Orientation back_orient =
        gimg_meta_common_orientation(back_common);
    EXPECT_TRUE(back_orient == GIMG_ORIENTATION_UNKNOWN ||
        back_orient == GIMG_ORIENTATION_NORMAL)
        << "the written file re-declared an orientation its pixels already "
           "have, so reading it back rotates them twice";
  }
  {
    const uint32_t w = gimg_raster_width(raster);
    const uint32_t h = gimg_raster_height(raster);
    const size_t stride = gimg_raster_stride_bytes(raster);
    const size_t bpp = gimg_raster_bytes_per_pixel(
        gimg_raster_format(raster));
    std::vector<uint8_t> flat;
    const uint8_t * p = (const uint8_t *)gimg_raster_pixels(raster);
    for (uint32_t y = 0; y < h; y++) {
      flat.insert(flat.end(), p + (y * stride), p + (y * stride) + (w * bpp));
    }
    EXPECT_EQ(flat, want_pixels)
        << "the picture changed on the way out and back";
  }
  ASSERT_NE(gimg_meta_common_description(back_common), nullptr);
  EXPECT_STREQ(gimg_meta_common_description(back_common), "a fixture");
  GIMG_Meta_Raw * back_raw = gimg_doc_meta_raw(again);
  ASSERT_NE(back_raw, nullptr);
  size_t back_xmp = 0;
  EXPECT_EQ(gimg_meta_raw_get(back_raw, "tiff", 700u, nullptr, &back_xmp),
      GIMG_OK);
  EXPECT_EQ(back_xmp, xmp_size);
  for (const auto & tag : tags) {
    SCOPED_TRACE(tag.tag);
    size_t n = 0;
    ASSERT_EQ(gimg_meta_raw_get(back_raw, "tiff", tag.tag, nullptr, &n),
        GIMG_OK);
    ASSERT_EQ(n, tag.n);
    std::vector<char> buf(n);
    ASSERT_EQ(
        gimg_meta_raw_get(back_raw, "tiff", tag.tag, buf.data(), &n), GIMG_OK);
    EXPECT_EQ(std::memcmp(buf.data(), tag.text, tag.n), 0);
  }
  // TIFF 6.0 section 2: entries ascend by tag, and a value that did not fit
  // in its entry begins on an even offset. The odd-length strings above are
  // what would push the next value off that boundary.
  {
    const auto * file = static_cast<const uint8_t *>(bytes);
    ASSERT_GE(size, 8u);
    const bool le = file[0] == 'I';
    auto u16 = [&](size_t at) -> uint16_t {
      return le ? (uint16_t)(file[at] | (file[at + 1] << 8))
                : (uint16_t)((file[at] << 8) | file[at + 1]);
    };
    auto u32 = [&](size_t at) -> uint32_t {
      return le ? (uint32_t)(file[at] | (file[at + 1] << 8) |
                              (file[at + 2] << 16) | (file[at + 3] << 24))
                : (uint32_t)((file[at] << 24) | (file[at + 1] << 16) |
                              (file[at + 2] << 8) | file[at + 3]);
    };
    const size_t ifd = u32(4);
    ASSERT_LE(ifd + 2u, size);
    const uint16_t entries = u16(ifd);
    uint16_t prev = 0;
    for (uint16_t i = 0; i < entries; i++) {
      const size_t ent = ifd + 2u + ((size_t)i * 12u);
      ASSERT_LE(ent + 12u, size);
      const uint16_t tag = u16(ent);
      EXPECT_GT(tag, prev) << "directory entries are not in tag order";
      prev = tag;
      const uint16_t type = u16(ent + 2u);
      const uint32_t count = u32(ent + 4u);
      size_t width = 1u;
      if (type == 3u || type == 8u) {
        width = 2u;
      }
      else if (type == 4u || type == 9u) {
        width = 4u;
      }
      else if (type == 5u || type == 10u) {
        width = 8u;
      }
      if (count > 4u / width) {
        EXPECT_EQ(u32(ent + 8u) & 1u, 0u)
            << "tag " << tag << " value does not start on a word boundary";
      }
    }
  }

  gimg_raster_destroy(raster);
  gimg_doc_destroy(again);
  gimg_stream_destroy(back);
  gimg_stream_destroy(out);
}

TEST(TiffDecode, InformationalTagsOnABigTiffMatchTheClassicRoundTrip) {
  // The same tags, XMP and description the classic round trip keeps, written
  // as version 43. A value of five to eight bytes is inline there and pooled
  // in classic TIFF, so this is a different layout of the same directory.
  Loaded img;
  ASSERT_EQ(img.load("tiff_4x4_metadata.tif"), GIMG_OK) << img.reasons();
  const std::vector<uint8_t> want_pixels = img.pixels();

  GIMG_Stream * out = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
  opts.tiff_bigtiff = GIMG_TIFF_BIG_FORCE;
  GIMG_Save_Report rep = GIMG_SAVE_REPORT_INIT;
  ASSERT_EQ(gimg_doc_save(img.doc(), out, "tiff", &opts, &rep), GIMG_OK);
  const void * bytes = nullptr;
  size_t size = 0;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &bytes, &size));
  const auto * file = static_cast<const uint8_t *>(bytes);
  ASSERT_GE(size, 16u);
  EXPECT_EQ(file[0], (uint8_t)'I');
  EXPECT_EQ(file[2] | (file[3] << 8), 43);
  EXPECT_EQ(file[4] | (file[5] << 8), 8);
  const uint64_t ifd = (uint64_t)file[8] | ((uint64_t)file[9] << 8) |
      ((uint64_t)file[10] << 16) | ((uint64_t)file[11] << 24) |
      ((uint64_t)file[12] << 32) | ((uint64_t)file[13] << 40) |
      ((uint64_t)file[14] << 48) | ((uint64_t)file[15] << 56);
  ASSERT_LE(ifd + 8u, size);
  const uint64_t entries = (uint64_t)file[ifd] | ((uint64_t)file[ifd + 1] << 8) |
      ((uint64_t)file[ifd + 2] << 16) | ((uint64_t)file[ifd + 3] << 24);
  uint16_t prev = 0;
  for (uint64_t i = 0; i < entries; i++) {
    const size_t ent = (size_t)ifd + 8u + (size_t)i * 20u;
    ASSERT_LE(ent + 20u, size);
    const uint16_t tag = (uint16_t)(file[ent] | (file[ent + 1] << 8));
    EXPECT_GT(tag, prev);
    prev = tag;
  }

  GIMG_Stream * back = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(bytes, size, &back), GIMG_OK);
  GIMG_Doc * again = nullptr;
  ASSERT_EQ(gimg_doc_load(back, nullptr, nullptr, &again), GIMG_OK);
  GIMG_Raster * raster = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(again, 0), nullptr, &raster), GIMG_OK);
  const uint32_t w = gimg_raster_width(raster);
  const uint32_t h = gimg_raster_height(raster);
  const size_t stride = gimg_raster_stride_bytes(raster);
  const size_t bpp =
      gimg_raster_bytes_per_pixel(gimg_raster_format(raster));
  std::vector<uint8_t> flat;
  const uint8_t * p = (const uint8_t *)gimg_raster_pixels(raster);
  for (uint32_t y = 0; y < h; y++) {
    flat.insert(flat.end(), p + (y * stride), p + (y * stride) + (w * bpp));
  }
  EXPECT_EQ(flat, want_pixels);

  GIMG_Meta_Common * common = gimg_doc_meta_common(again);
  ASSERT_NE(common, nullptr);
  ASSERT_NE(gimg_meta_common_description(common), nullptr);
  EXPECT_STREQ(gimg_meta_common_description(common), "a fixture");
  GIMG_Meta_Raw * raw = gimg_doc_meta_raw(again);
  ASSERT_NE(raw, nullptr);
  size_t xmp = 0;
  EXPECT_EQ(gimg_meta_raw_get(raw, "tiff", 700u, nullptr, &xmp), GIMG_OK);
  EXPECT_GT(xmp, 0u);
  size_t n = 0;
  ASSERT_EQ(gimg_meta_raw_get(raw, "tiff", 33432u, nullptr, &n), GIMG_OK);
  ASSERT_EQ(n, 13u);
  std::vector<char> notice(n);
  ASSERT_EQ(gimg_meta_raw_get(raw, "tiff", 33432u, notice.data(), &n), GIMG_OK);
  EXPECT_EQ(std::memcmp(notice.data(), "photo\0editor", 13u), 0);
  const GCOL_Color_Info * info = gimg_raster_color_info_const(raster);
  ASSERT_NE(info, nullptr);
  EXPECT_EQ(info->icc_size, 532u);

  gimg_raster_destroy(raster);
  gimg_doc_destroy(again);
  gimg_stream_destroy(back);
  gimg_stream_destroy(out);
}

namespace {

/** A file that is @a size bytes long, holds @a head at offset 0 and @a tail at
 *  @a tail_at, and is zero everywhere else, read through the stream
 *  callbacks. It is the sparse file this test used to make with mkstemp and
 *  ftruncate and map with mmap - none of which Windows has - without a file. */
struct SparseFile {
  const std::vector<uint8_t> * head;
  const uint8_t * tail;
  size_t tail_size;
  uint64_t tail_at;
  uint64_t size;
  uint64_t pos;
};

/** Copy the part of [at, at + len) of @p src that falls in [pos, pos + n). */
void sparse_overlay(uint8_t * out, uint64_t pos, size_t n, const uint8_t * src,
    uint64_t at, size_t len) {
  const uint64_t lo = pos > at ? pos : at;
  const uint64_t hi_a = pos + n;
  const uint64_t hi_b = at + len;
  const uint64_t hi = hi_a < hi_b ? hi_a : hi_b;
  if (lo < hi) {
    std::memcpy(out + (lo - pos), src + (lo - at), (size_t)(hi - lo));
  }
}

GIMG_Result sparse_read(void * ctx, void * buffer, size_t n, size_t * out_read) {
  SparseFile * f = static_cast<SparseFile *>(ctx);
  const uint64_t left = f->size - f->pos;
  const size_t take = (uint64_t)n < left ? n : (size_t)left;
  uint8_t * out = static_cast<uint8_t *>(buffer);
  std::memset(out, 0, take);
  sparse_overlay(out, f->pos, take, f->head->data(), 0u, f->head->size());
  sparse_overlay(out, f->pos, take, f->tail, f->tail_at, f->tail_size);
  f->pos += take;
  *out_read = take;
  return GIMG_OK;
}

GIMG_Result sparse_seek(void * ctx, size_t offset) {
  SparseFile * f = static_cast<SparseFile *>(ctx);
  if ((uint64_t)offset > f->size) {
    return GIMG_ERR_INVALID;
  }
  f->pos = offset;
  return GIMG_OK;
}

size_t sparse_size(void * ctx) {
  return (size_t)static_cast<SparseFile *>(ctx)->size;
}

} // namespace

/**
 * A two-by-two picture whose one strip sits past 4 GiB.
 *
 * The file is sparse: the header and the directory are at the start and four
 * pixels are at offset 2^32. Loading still copies the whole file, which is
 * what the limit is about, and the raster that comes back is four bytes.
 * Holding the saved multi-gigabyte buffer and that copy at once is a second
 * 4 GiB allocation, so the writer covers the save and this file covers the
 * read.
 *
 * A stream's offsets and size are size_t, so with a 32-bit size_t no stream
 * can be this long and there is nothing to read: the test says so and skips.
 * That a 32-bit build refuses such an offset rather than wrapping it is
 * TiffCorrupt.ABlockPastFourGigabytesIsOutsideTheFile, which runs everywhere.
 */
TEST(TiffDecode, AStripOffsetPastFourGigabytesIsRead) {
  if (SIZE_MAX <= UINT32_MAX) {
    GTEST_SKIP() << "a stream past 4 GiB cannot be addressed with a "
                    "32-bit size_t";
  }
  const uint64_t strip_at = 0x100000000ull;
  const uint8_t pixels[4] = {0x10, 0x20, 0x30, 0x40};
  std::vector<uint8_t> head;
  auto u16 = [&](uint16_t v) {
    head.push_back((uint8_t)v);
    head.push_back((uint8_t)(v >> 8));
  };
  auto u64 = [&](uint64_t v) {
    for (int i = 0; i < 8; i++) {
      head.push_back((uint8_t)(v >> (8 * i)));
    }
  };
  auto entry = [&](uint16_t tag, uint16_t type, uint64_t count, uint64_t value) {
    u16(tag);
    u16(type);
    u64(count);
    u64(value);
  };
  head.push_back('I');
  head.push_back('I');
  u16(43);
  u16(8);
  u16(0);
  u64(16);
  u64(6);
  entry(256, 4, 1, 2);             // ImageWidth, LONG
  entry(257, 4, 1, 2);             // ImageLength
  entry(258, 3, 1, 8);             // BitsPerSample, SHORT
  entry(262, 3, 1, 1);             // PhotometricInterpretation, BlackIsZero
  entry(273, 16, 1, strip_at);     // StripOffsets, LONG8
  entry(279, 16, 1, 4);            // StripByteCounts, LONG8
  u64(0);

  SparseFile file = {&head, pixels, sizeof(pixels), strip_at,
      strip_at + sizeof(pixels), 0u};
  GIMG_Stream_Callbacks cb = GIMG_STREAM_CALLBACKS_INIT;
  cb.read = sparse_read;
  cb.seek = sparse_seek;
  cb.size = sparse_size;
  cb.ctx = &file;
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_callbacks(&cb, &s), GIMG_OK);
  GIMG_Diagnostics diag = GIMG_DIAGNOSTICS_INIT;
  GIMG_Doc * doc = nullptr;
  // A file past four gigabytes is past the default memory cap by design, so
  // this caller says it wants none.
  GIMG_Limits unlimited;
  gimg_limits_default(&unlimited);
  unlimited.max_memory = GIMG_LIMIT_NONE;
  GIMG_Load_Options big = GIMG_LOAD_OPTIONS_INIT;
  big.limits = &unlimited;
  const GIMG_Result loaded = gimg_doc_load(s, &big, &diag, &doc);
  if (loaded != GIMG_OK) {
    for (size_t i = 0; i < diag.count; i++) {
      ADD_FAILURE() << diag.items[i].recommended_action;
    }
  }
  ASSERT_EQ(loaded, GIMG_OK);
  GIMG_Raster * raster = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &raster), GIMG_OK);
  EXPECT_EQ(gimg_raster_width(raster), 2u);
  EXPECT_EQ(gimg_raster_height(raster), 2u);
  const uint8_t * p = (const uint8_t *)gimg_raster_pixels(raster);
  const size_t stride = gimg_raster_stride_bytes(raster);
  EXPECT_EQ(p[0], pixels[0]);
  EXPECT_EQ(p[1], pixels[1]);
  EXPECT_EQ(p[stride], pixels[2]);
  EXPECT_EQ(p[stride + 1], pixels[3]);

  gimg_raster_destroy(raster);
  gimg_doc_destroy(doc);
  gimg_diagnostics_destroy(&diag);
  gimg_stream_destroy(s);
}

TEST(TiffDecode, APyramidLevelIsNotAnotherPage) {
  // TIFF spells "a smaller copy of this image" two ways: a directory in the
  // main chain whose NewSubfileType has bit 0 set, and a SubIFD hanging off
  // the full-size page (Technical Note 1). Both are read, and both produce
  // the same thing in the document model - a GIMG_ITEM_LEVEL of the page it
  // belongs to, rather than a second picture.
  //
  // That distinction is the reason the role exists. A caller counting the
  // pictures in a document must not count a thumbnail of one of them, and
  // before this nothing in the API could tell it not to.
  const char * const files[] = {
      "tiff_pyramid_chain.tif", "tiff_pyramid_subifd.tif",
      "tiff_pyramid_subifd_bigtiff_be.tif"};
  for (const char * file : files) {
    SCOPED_TRACE(file);
    Loaded img;
    ASSERT_EQ(img.load(file), GIMG_OK) << img.reasons();
    ASSERT_EQ(gimg_doc_item_count(img.doc()), 2u);

    EXPECT_EQ(gimg_item_role(gimg_doc_item(img.doc(), 0)), GIMG_ITEM_IMAGE);
    EXPECT_EQ(gimg_item_role(gimg_doc_item(img.doc(), 1)), GIMG_ITEM_LEVEL);
    EXPECT_EQ(gimg_item_role_subject(gimg_doc_item(img.doc(), 1)), 0u)
        << "a level is a version of the page it belongs to";

    // And it really is the smaller copy, not a second decode of the first.
    EXPECT_EQ(img.pixels(0), gray_ramp(8, 8));
    const std::vector<uint8_t> level = img.pixels(1);
    ASSERT_EQ(level.size(), 4u * 4u);
    for (uint32_t y = 0; y < 4u; y++) {
      for (uint32_t x = 0; x < 4u; x++) {
        // The generator takes every other pixel of the full-size image.
        EXPECT_EQ(level[(y * 4u) + x], gray_ramp(8, 8)[(y * 2u * 8u) + (x * 2u)])
            << "level pixel (" << x << "," << y << ")";
      }
    }
  }
}

TEST(TiffDecode, YCbCrWithoutColourIsGreyAtEverySubsampling) {
  // Cb and Cr held at 128 means no colour at all, so the conversion has to
  // give R = G = B = Y exactly - whatever the coefficients are, and whatever
  // the subsampling is. That is worth more than a comparison here: it is
  // exact rather than approximate, it needs no reference decoder, and it
  // fails loudly if the chroma is read from the wrong place, which is the
  // mistake subsampling invites.
  //
  // The two files carry the same picture at 1x1 and 2x2, so they must also
  // agree with each other - the same family as the byte-order, tiled and
  // planar pairs.
  Loaded one, four;
  ASSERT_EQ(one.load("tiff_8x8_ycbcr_11.tif"), GIMG_OK) << one.reasons();
  ASSERT_EQ(four.load("tiff_8x8_ycbcr_22.tif"), GIMG_OK) << four.reasons();
  const std::vector<uint8_t> a = one.pixels();
  const std::vector<uint8_t> b = four.pixels();
  ASSERT_EQ(a.size(), 8u * 8u * 4u);
  EXPECT_EQ(a, b) << "subsampling is a storage layout, not a picture";

  const std::vector<uint8_t> want = gray_ramp(8, 8);
  for (size_t i = 0; i < 64u; i++) {
    EXPECT_EQ(a[i * 4 + 0], want[i]) << "red at " << i;
    EXPECT_EQ(a[i * 4 + 1], want[i]) << "green at " << i;
    EXPECT_EQ(a[i * 4 + 2], want[i]) << "blue at " << i;
    EXPECT_EQ(a[i * 4 + 3], 255u) << "alpha at " << i;
  }
}

TEST(TiffDecode, SixteenBitDifferencingIsUndoneInTheFilesOwnOrder) {
  // Horizontal differencing at sixteen bits is the one path where the
  // differences are taken in the *file's* byte order: swapping first and
  // adding afterwards gives a different number, so a decoder that reorders
  // before summing produces noise on a big-endian file and the right picture
  // on a little-endian one - which is exactly the kind of defect a
  // single-byte-order fixture set cannot see.
  //
  // Four files, one picture. Coverage is what asked for this: the 16-bit arm
  // of the predictor had never run, in either order.
  const char * const files[] = {
      "tiff_8x8_gray16_le_plain.tif",
      "tiff_8x8_gray16_le_predictor.tif",
      "tiff_8x8_gray16_be_plain.tif",
      "tiff_8x8_gray16_be_predictor.tif",
  };
  Loaded first;
  ASSERT_EQ(first.load(files[0]), GIMG_OK) << first.reasons();
  const std::vector<uint8_t> want = first.pixels();
  ASSERT_EQ(want.size(), 8u * 8u * 2u);
  const uint16_t * v = (const uint16_t *)(const void *)want.data();
  for (uint32_t i = 0; i < 64u; i++) {
    EXPECT_EQ((unsigned)v[i], (i * 65535u) / 63u) << "sample " << i;
  }
  for (const char * name : files) {
    SCOPED_TRACE(name);
    Loaded img;
    ASSERT_EQ(img.load(name), GIMG_OK) << img.reasons();
    EXPECT_EQ(img.pixels(), want);
  }
}

TEST(TiffDecode, EveryRefusalSaysWhichRuleItBroke) {
  struct Case {
    const char * file;
    GIMG_Result expect;
    const char * reason;
  };
  const Case cases[] = {
      {"tiff_bad_magic.tif", GIMG_ERR_UNSUPPORTED, "BigTIFF"},
      {"tiff_bad_offset_size.tif", GIMG_ERR_UNSUPPORTED, "offset size"},
      {"tiff_unknown_compression.tif", GIMG_ERR_UNSUPPORTED,
          "compression method this codec does not undo"},
      {"tiff_no_photometric.tif", GIMG_ERR_CORRUPT,
          "no PhotometricInterpretation"},
      {"tiff_lab_jpeg.tif", GIMG_ERR_UNSUPPORTED,
          "JPEG-compressed Lab"},
      {"tiff_lab_jpeg_old.tif", GIMG_ERR_UNSUPPORTED,
          "JPEG-compressed Lab"},
      {"tiff_lab_itu.tif", GIMG_ERR_UNSUPPORTED,
          "PhotometricInterpretation 10"},
      {"tiff_lab_depth32.tif", GIMG_ERR_UNSUPPORTED,
          "other than eight or sixteen bits"},
      {"tiff_lab_one_sample.tif", GIMG_ERR_UNSUPPORTED,
          "other than three or four samples"},
  };
  for (const Case & c : cases) {
    SCOPED_TRACE(c.file);
    Loaded img;
    EXPECT_EQ(img.load(c.file), c.expect);
    EXPECT_TRUE(img.said(c.reason))
        << "expected a diagnostic naming \"" << c.reason << "\"; got "
        << img.reasons();
  }
}

/**
 * A CCITT block whose bits decode to nothing at all.
 *
 * The positive CCITT coverage is fourteen files written by libtiff and swept
 * against it, in test_tiff_oracle.cpp; this is the half that needs no
 * encoder. A page of zero bytes is not a legal Group 4 stream - a run of
 * zeros is the start of an end-of-line, in a coding that has none - so the
 * decoder must say so rather than hand back a blank picture, which is what a
 * fax that failed on its first row looks like from the outside.
 *
 * The bytes are zeros because the first attempt at this fixture was 0xA5
 * filler and it decoded cleanly: an arbitrary bit pattern is usually a legal
 * sequence of mode codes, so "not a fax" is a thing that has to be built on
 * purpose rather than assumed.
 */
/**
 * One L\*a\*b\* picture stored every way the reader accepts.
 *
 * Photometric 8 and 9 are different spellings of the same 1976 values, and
 * an eight-bit sample is the same value as the sixteen-bit sample libtiff
 * derives from it (`L*257`, `a*256`, `b*256`). A decoder that used the ICC
 * bias for both, or that treated sixteen-bit a\* as unsigned, would disagree
 * with itself here. libtiff's RGBA reader grades the eight- and sixteen-bit
 * interleaved CIELab files; it does not read photometric 9, planar Lab or
 * Lab with alpha, so those are pinned to the file that it does read.
 */
TEST(TiffDecode, LabEncodingsOfOnePictureMatch) {
  Loaded cie;
  ASSERT_EQ(cie.load("tiff_lab_cielab8.tif"), GIMG_OK) << cie.reasons();
  const std::vector<uint8_t> want = cie.pixels();
  ASSERT_EQ(want.size(), 2u * 2u * 4u);
  const GCOL_Color_Info * info = gimg_raster_color_info_const(cie.raster());
  if (info) {
    EXPECT_FALSE(info->white_stated);
    EXPECT_FALSE(info->primaries_stated);
  }

  const char * const same[] = {
      "tiff_lab_icclab8.tif",
      "tiff_lab_cielab16.tif",
      "tiff_lab_icclab16.tif",
      "tiff_lab_cielab16_be.tif",
      "tiff_lab_cielab8_planar.tif",
      "tiff_lab_cielab16_planar.tif",
  };
  for (const char * name : same) {
    SCOPED_TRACE(name);
    Loaded img;
    ASSERT_EQ(img.load(name), GIMG_OK) << img.reasons();
    EXPECT_EQ(img.pixels(), want);
  }

  const uint8_t alphas[] = {255, 200, 10, 0};
  Loaded straight;
  ASSERT_EQ(straight.load("tiff_lab_cielab8_alpha.tif"), GIMG_OK)
      << straight.reasons();
  const std::vector<uint8_t> ap = straight.pixels();
  ASSERT_EQ(ap.size(), want.size());
  for (size_t i = 0; i < 4u; i++) {
    EXPECT_EQ(ap[i * 4 + 0], want[i * 4 + 0]) << i;
    EXPECT_EQ(ap[i * 4 + 1], want[i * 4 + 1]) << i;
    EXPECT_EQ(ap[i * 4 + 2], want[i * 4 + 2]) << i;
    EXPECT_EQ(ap[i * 4 + 3], alphas[i]) << i;
  }

  Loaded assoc;
  ASSERT_EQ(assoc.load("tiff_lab_cielab8_assoc.tif"), GIMG_OK)
      << assoc.reasons();
  const std::vector<uint8_t> pre = assoc.pixels();
  ASSERT_EQ(pre.size(), want.size());
  const uint8_t assoc_a[] = {255, 128, 255, 255};
  for (size_t i = 0; i < 4u; i++) {
    EXPECT_EQ(pre[i * 4 + 3], assoc_a[i]) << i;
    for (size_t k = 0; k < 3u; k++) {
      const unsigned v = want[i * 4 + k];
      const unsigned a = assoc_a[i];
      const unsigned scaled = (v * 255u + (a / 2u)) / a;
      EXPECT_EQ(pre[i * 4 + k], (uint8_t)(scaled > 255u ? 255u : scaled))
          << i << "," << k;
    }
  }

  Loaded stated;
  ASSERT_EQ(stated.load("tiff_lab_cielab8_white.tif"), GIMG_OK)
      << stated.reasons();
  EXPECT_NE(stated.pixels(), want);
}

TEST(TiffDecode, ACcittBlockThatDecodesToNothingIsCorrupt) {
  Loaded img;
  ASSERT_EQ(img.load("tiff_ccitt_undecodable.tif"), GIMG_OK) << img.reasons();
  GIMG_Raster * raster = nullptr;
  EXPECT_EQ(gimg_item_decode(gimg_doc_item(img.doc(), 0), nullptr, &raster),
      GIMG_ERR_CORRUPT);
  if (raster) { gimg_raster_destroy(raster); }
}

TEST(TiffDecode, AStreamThatCannotSayHowLongItIsIsRefused) {
  // Every offset in a TIFF is absolute and may point backwards, so the file
  // cannot be read as it arrives. The refusal is the same one the BMP loader
  // gives for run-length data and for a bitmap array, for the same reason.
  const std::vector<uint8_t> bytes = slurp("tiff_4x4_gray8_le.tif");
  ASSERT_FALSE(bytes.empty());
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(
      gimg_stream_create_memory_no_seek(bytes.data(), bytes.size(), &s),
      GIMG_OK);
  GIMG_Diagnostics diag = GIMG_DIAGNOSTICS_INIT;
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_load(s, nullptr, &diag, &doc), GIMG_ERR_UNSUPPORTED);
  bool said = false;
  for (size_t i = 0; i < diag.count; i++) {
    const char * a = diag.items[i].recommended_action;
    if (a && std::string(a).find("sized stream") != std::string::npos) {
      said = true;
    }
  }
  EXPECT_TRUE(said);
  gimg_diagnostics_destroy(&diag);
  if (doc) { gimg_doc_destroy(doc); }
  gimg_stream_destroy(s);
}

TEST(TiffDecode, WhitePointAndPrimaryChromaticitiesBecomeTheGamut) {
  // 318 and 319 were parsed by nothing until GCOL_Color_Info could hold what
  // they say.  TIFF states both as RATIONALs, so the gamut is exact and the
  // naming is a separate question that gcol_gamut_identify() answers.
  Loaded l;
  ASSERT_EQ(l.load("tiff_chromaticities.tif"), GIMG_OK);
  GIMG_Raster * raster = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(l.doc(), 0), nullptr, &raster),
      GIMG_OK);
  ASSERT_NE(raster, nullptr);
  const GCOL_Color_Info * ci = gimg_raster_color_info_const(raster);
  ASSERT_NE(ci, nullptr);
  ASSERT_TRUE(ci->primaries_stated);
  EXPECT_TRUE(ci->white_stated) << "this file carries 318 as well as 319";
  EXPECT_EQ(gcol_gamut_identify(&ci->gamut, GCOL_GAMUT_TOLERANCE_DEFAULT),
      GCOL_PRIMARIES_ADOBE_RGB);
  // The coordinates themselves, not only the name: a reader that dropped the
  // white point would still be named Adobe RGB from the primaries alone.
  EXPECT_NEAR(ci->gamut.white.x, 0.3127, 1e-9);
  EXPECT_NEAR(ci->gamut.white.y, 0.3290, 1e-9);
  EXPECT_NEAR(ci->gamut.green.x, 0.2100, 1e-9);
  EXPECT_NEAR(ci->gamut.green.y, 0.7100, 1e-9);
  // No TransferFunction: section 20's default, "the NTSC standard gamma value
  // of 2.2" (since 2026-11-30; the page used to state no curve).
  EXPECT_EQ(ci->transfer, GCOL_TRANSFER_GAMMA);
  EXPECT_DOUBLE_EQ(ci->gamma_value, 2.2);
  gimg_raster_destroy(raster);
}

TEST(TiffDecode, AWhitePointWithNoPrimariesIsCarriedButNamesNoGamut) {
  // The two tags are separate in TIFF and a file may carry either alone.
  // Three primaries are what make a gamut, so this one names none - and the
  // white point is still what the file said, so it is not dropped.
  Loaded l;
  ASSERT_EQ(l.load("tiff_white_point_only.tif"), GIMG_OK);
  GIMG_Raster * raster = nullptr;
  ASSERT_EQ(gimg_item_decode(gimg_doc_item(l.doc(), 0), nullptr, &raster),
      GIMG_OK);
  ASSERT_NE(raster, nullptr);
  const GCOL_Color_Info * ci = gimg_raster_color_info_const(raster);
  ASSERT_NE(ci, nullptr);
  EXPECT_TRUE(ci->white_stated);
  EXPECT_FALSE(ci->primaries_stated)
      << "three primaries are what make a gamut; one flag for both let the "
         "PNG writer emit a cHRM naming three primaries at (0, 0)";
  EXPECT_NEAR(ci->gamut.white.x, 0.3127, 1e-9);
  EXPECT_NEAR(ci->gamut.white.y, 0.3290, 1e-9);
  EXPECT_EQ(ci->gamut.red.x, 0.0) << "no primaries were stated";
  EXPECT_EQ(gcol_gamut_identify(&ci->gamut, GCOL_GAMUT_TOLERANCE_DEFAULT),
      GCOL_PRIMARIES_UNKNOWN)
      << "a white point alone is not a gamut and must not be matched as one";
  gimg_raster_destroy(raster);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
