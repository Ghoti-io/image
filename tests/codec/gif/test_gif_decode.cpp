/**
 * @file
 *
 * GIF decode tests.
 *
 * The fixtures come from tests/data/gif/generate.py; the ones assembled byte
 * by byte there carry an LZW encoder written out in that file, so a fixture
 * does not depend on the code it checks.  Every expectation below was taken
 * from giflib rather than from this decoder - see documentation/formats/gif.md
 * for where each oracle's reach ends.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include "gif_test_utils.h"
#include <atomic>
#include <cstring>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/ops.h>
#include <gtest/gtest.h>
#include <string>
#include <thread>
#include <vector>

using gif_test::Loaded;
using gif_test::Rgba;

namespace {

// The palette generate.py writes, in order.  Distinct in all three channels so
// a channel swap cannot read as a match.
const Rgba kRed{255, 0, 0, 255};
const Rgba kGreen{0, 255, 0, 255};
const Rgba kBlue{0, 0, 255, 255};
const Rgba kYellow{255, 255, 0, 255};
const Rgba kMagenta{255, 0, 255, 255};
const Rgba kTransparent{0, 0, 0, 0};

} // namespace

TEST(GifDecode, PlainFileDecodesToItsPalette) {
  Loaded img;
  ASSERT_EQ(img.load("gif_16x8_plain.gif"), GIMG_OK);
  ASSERT_EQ(img.decode(), GIMG_OK);
  EXPECT_EQ(img.width(), 16u);
  EXPECT_EQ(img.height(), 8u);
  EXPECT_EQ(img.at(0, 0), kRed);
  EXPECT_EQ(img.at(1, 0), kGreen);
}

TEST(GifDecode, InterlacedMatchesProgressive) {
  // The same picture written both ways.  Comparing them against each other
  // catches a wrong pass table without needing either one's pixels spelled
  // out, and fails if the four-pass order is applied to a progressive file.
  Loaded plain;
  ASSERT_EQ(plain.load("gif_16x8_plain.gif"), GIMG_OK);
  ASSERT_EQ(plain.decode(), GIMG_OK);
  Loaded woven;
  ASSERT_EQ(woven.load("gif_16x8_interlaced.gif"), GIMG_OK);
  ASSERT_EQ(woven.decode(), GIMG_OK);

  ASSERT_EQ(plain.width(), woven.width());
  ASSERT_EQ(plain.height(), woven.height());
  for (uint32_t y = 0; y < plain.height(); y++) {
    for (uint32_t x = 0; x < plain.width(); x++) {
      ASSERT_EQ(plain.at(x, y), woven.at(x, y)) << "at " << x << "," << y;
    }
  }
}

TEST(GifDecode, FileWithNoGlobalColorTableUsesTheLocalOne) {
  // 89a 18 makes the Global Color Table optional.  A decoder that assumes one
  // is always present reads this through the wrong table or refuses it.
  Loaded img;
  ASSERT_EQ(img.load("gif_8x4_no_global_table.gif"), GIMG_OK);
  ASSERT_EQ(img.decode(), GIMG_OK);
  EXPECT_EQ(img.width(), 8u);
  EXPECT_EQ(img.height(), 4u);
  EXPECT_EQ(img.at(0, 0), kRed);
  EXPECT_EQ(img.at(1, 0), kGreen);
  EXPECT_EQ(img.at(2, 0), kBlue);
  EXPECT_EQ(img.at(3, 0), kYellow);
}

TEST(GifDecode, NarrowCodeWidthsDecode) {
  // This file's minimum code size is 2, not 8.  Every width below 8 used to
  // fail in the compression library underneath, which is most GIFs: of 121 on
  // one Debian machine, 71 held an image narrower than 8.
  Loaded img;
  ASSERT_EQ(img.load("gif_8x4_no_global_table.gif"), GIMG_OK);
  ASSERT_EQ(img.decode(), GIMG_OK);
  // A full canvas, not a prefix: the failure being guarded against returned
  // success after writing a fraction of the pixels.
  bool any_unwritten = false;
  for (uint32_t y = 0; y < img.height(); y++) {
    for (uint32_t x = 0; x < img.width(); x++) {
      if (img.at(x, y).a == 0) {
        any_unwritten = true;
      }
    }
  }
  EXPECT_FALSE(any_unwritten) << "every pixel of this file is opaque";
}

TEST(GifDecode, IndexPastTheEndOfThePaletteDrawsNothing) {
  // The code size is set independently of the table size, so a four-entry
  // table can be addressed with index 7.  giflib leaves such a pixel alone;
  // Pillow paints it opaque black.  This codec follows giflib, and refusing
  // the file - the third option - would reject images both of them display.
  Loaded img;
  ASSERT_EQ(img.load("gif_8x2_index_past_palette.gif"), GIMG_OK);
  ASSERT_EQ(img.decode(), GIMG_OK);
  EXPECT_EQ(img.at(0, 0), kRed);
  EXPECT_EQ(img.at(4, 0), kTransparent) << "index 7 of a four-entry table";
  EXPECT_EQ(img.at(7, 0), kTransparent);
}

TEST(GifDecode, ExtensionsAreWalkedPastRatherThanParsed) {
  // Comment and Plain Text blocks before and after the image.  Nothing renders
  // either; what matters is that the sub-block chain is followed so the image
  // after them is still found.
  Loaded img;
  ASSERT_EQ(img.load("gif_6x3_extensions.gif"), GIMG_OK);
  ASSERT_EQ(img.decode(), GIMG_OK);
  EXPECT_EQ(img.width(), 6u);
  EXPECT_EQ(img.height(), 3u);
}

TEST(GifDecode, Gif87aReadsTheSameAs89a) {
  Loaded img;
  ASSERT_EQ(img.load("gif_4x4_87a.gif"), GIMG_OK);
  ASSERT_EQ(img.decode(), GIMG_OK);
  EXPECT_EQ(img.width(), 4u);
  EXPECT_EQ(img.height(), 4u);
  EXPECT_EQ(img.at(0, 0), kRed);
}

TEST(GifDecode, FrameSmallerThanTheCanvasLandsAtItsOffset) {
  // The canvas is 12x8; the second image is 4x4 at (6,2).  A decoder that
  // ignores the position draws it at the origin, and one that ignores the
  // logical screen returns a 4x4 raster for the second frame.
  Loaded img;
  ASSERT_EQ(img.load("gif_12x8_offset_frame.gif"), GIMG_OK);
  ASSERT_EQ(gimg_doc_item_count(img.doc()), 2u);

  ASSERT_EQ(img.decode(nullptr, 1), GIMG_OK);
  EXPECT_EQ(img.width(), 12u) << "the canvas, not the patch";
  EXPECT_EQ(img.height(), 8u);
  // The patch's corner is index 7; its centre is index 3.
  EXPECT_EQ(img.at(7, 3), kYellow);
  // Outside the patch, the first frame still shows through.
  EXPECT_NE(img.at(0, 0), kTransparent);
}

TEST(GifDecode, DisposalPreviousRestoresWhatWasThereBefore) {
  // Three frames: a background, a patch that asks to be undone, then a second
  // patch.  The last frame must composite over the first, not the second.
  // Disposal 3 is the one writers use least and decoders get wrong most.
  Loaded img;
  ASSERT_EQ(img.load("gif_8x8_disposal_previous.gif"), GIMG_OK);
  ASSERT_EQ(gimg_doc_item_count(img.doc()), 3u);
  ASSERT_EQ(img.decode(nullptr, 2), GIMG_OK);

  // (0,0) was covered by the middle frame, which was then undone, so the first
  // frame's colour must be back.
  EXPECT_EQ(img.at(0, 0), kRed) << "middle frame was not undone";
  // The last frame's own pixels are on top.
  EXPECT_EQ(img.at(2, 2), kBlue);
}

TEST(GifDecode, TransparentPixelsLeaveThePreviousFrameShowing) {
  Loaded img;
  ASSERT_EQ(img.load("gif_6x4_transparent_over_previous.gif"), GIMG_OK);
  ASSERT_EQ(gimg_doc_item_count(img.doc()), 2u);
  ASSERT_EQ(img.decode(nullptr, 1), GIMG_OK);

  // The second frame writes index 0 - its transparent index - where (x+y) is
  // odd, and index 5 where it is even.  So the first frame's green shows
  // through the odd squares and is covered on the even ones.
  EXPECT_NE(img.at(0, 0), kGreen) << "index 5: frame 1 covers";
  EXPECT_EQ(img.at(1, 0), kGreen) << "index 0 is transparent: frame 0 shows";
}

TEST(GifDecode, FrameDelayAndDisposalReachTheItem) {
  Loaded img;
  ASSERT_EQ(img.load("gif_12x8_offset_frame.gif"), GIMG_OK);
  GIMG_Item * item = gimg_doc_item(img.doc(), 0);
  ASSERT_NE(item, nullptr);
  uint16_t num = 0, den = 0;
  ASSERT_EQ(GIMG_OK, gimg_item_frame_delay(item, &num, &den));
  // GIF counts hundredths of a second (89a 23); the item model carries a
  // fraction, so the denominator has to say which unit the numerator is in.
  EXPECT_EQ(num, 10u);
  EXPECT_EQ(den, 100u);
  EXPECT_EQ(gimg_item_dispose_op(item), GIMG_DISPOSE_NONE);
}

TEST(GifDecode, TruncatedFileIsRefusedRatherThanGuessedAt) {
  // A file that stops inside its code stream.  It is refused at load, with
  // GIMG_ERR_FORMAT, because that is what gimg_stream_read_exact() returns for
  // a short read throughout this library - not a decision this codec makes.
  Loaded img;
  const GIMG_Result r = img.load("gif_16x16_truncated.gif");
  ASSERT_NE(r, GIMG_OK) << "a truncated file must not load as a whole one";
  EXPECT_EQ(r, GIMG_ERR_FORMAT);
}

TEST(GifDecode, NetscapeLoopCountIsRead) {
  // The fixture's Application Extension says five.  This also pins that the
  // block is walked correctly and the image after it is still found.
  Loaded img;
  ASSERT_EQ(img.load("gif_4x2_netscape_loop.gif"), GIMG_OK);
  uint32_t loops = 0;
  EXPECT_EQ(gimg_doc_loop_count(img.doc(), &loops), 1);
  EXPECT_EQ(loops, 5u);
  ASSERT_EQ(img.decode(), GIMG_OK);
  EXPECT_EQ(img.width(), 4u);
  EXPECT_EQ(img.at(0, 0), kRed);
}

TEST(GifScreen, TheBackgroundColourIsResolvedAndReported) {
  // 89a 18 names an index into the Global Color Table; what reaches the caller
  // is the colour, because once decode has resolved the palette away an index
  // is a number nothing can be done with.  The fixture's table is generate.py's
  // PALETTE and its background index is 0, which is red.
  Loaded img;
  ASSERT_EQ(img.load("gif_16x8_plain.gif"), GIMG_OK);
  uint8_t rgba[4] = {0, 0, 0, 0};
  ASSERT_EQ(gimg_doc_background_color(img.doc(), rgba), 1);
  EXPECT_EQ(Rgba({rgba[0], rgba[1], rgba[2], rgba[3]}), kRed);
}

TEST(GifScreen, NoGlobalTableMeansNoBackgroundColour) {
  // The index has nothing to resolve against, so nothing is reported rather
  // than a colour invented from an index that names no entry.
  Loaded img;
  ASSERT_EQ(img.load("gif_8x4_no_global_table.gif"), GIMG_OK);
  uint8_t rgba[4] = {9, 9, 9, 9};
  EXPECT_EQ(gimg_doc_background_color(img.doc(), rgba), 0);
  EXPECT_EQ(rgba[0], 9u) << "the out-param is left alone when nothing is said";
}

TEST(GifScreen, ABackgroundEntryTheFirstFrameMasksIsNotAColour) {
  // 89a 18 has no way to leave the Background Color Index out - a file with a
  // Global Color Table always names one of its entries - so an encoder that
  // means "nothing is behind this" says it by naming an entry that is marked
  // transparent.  The alpha carries that half of the answer: the entry is
  // still reported, so a caller can see which one was named, but at alpha 0,
  // so a caller that composites over it gets the no-op the file asked for.
  //
  // ImageMagick reads this file as srgba(255,0,0,0) and its sibling below as
  // plain red.
  Loaded img;
  ASSERT_EQ(img.load("gif_4x4_background_masked_first.gif"), GIMG_OK);
  uint8_t rgba[4] = {9, 9, 9, 9};
  ASSERT_EQ(gimg_doc_background_color(img.doc(), rgba), 1);
  EXPECT_EQ(rgba[0], 255u);
  EXPECT_EQ(rgba[1], 0u);
  EXPECT_EQ(rgba[2], 0u);
  EXPECT_EQ(rgba[3], 0u)
      << "frame 0 marks entry 0 transparent, so nothing is behind the image";
}

TEST(GifScreen, ABackgroundEntryOnlyALaterFrameMasksIsStillAColour) {
  // The same file with the transparency flag moved to the second frame.  The
  // control block that matters is the one in force when the screen is first
  // shown, which is frame 0's; a reader that looks at any frame, or at the
  // last one, answers this the same way it answers the test above and is
  // caught by the pair.
  Loaded img;
  ASSERT_EQ(img.load("gif_4x4_background_masked_later.gif"), GIMG_OK);
  uint8_t rgba[4] = {9, 9, 9, 9};
  ASSERT_EQ(gimg_doc_background_color(img.doc(), rgba), 1);
  EXPECT_EQ(rgba[0], 255u);
  EXPECT_EQ(rgba[3], 255u)
      << "frame 0 says nothing about transparency, so the entry is a colour";
}

TEST(GifDecode, APatchLeavesTheRestOfTheCanvasAlone) {
  // The second frame is a 4x4 patch at (6,2) on a 12x8 canvas, so a pixel
  // outside it must still show the first frame.
  //
  // This used to be called "the canvas is transparent despite the background
  // colour" and proved no such thing: that fixture's first frame covers the
  // whole canvas, so it has no uncovered pixel at all, and its background
  // index is 0, which resolves to the same red the first frame paints.  The
  // assertion held whether or not the background was painted.  What the name
  // claimed is tested below, on a fixture built to ask it.
  Loaded img;
  ASSERT_EQ(img.load("gif_12x8_offset_frame.gif"), GIMG_OK);
  ASSERT_EQ(img.decode(nullptr, 1), GIMG_OK);
  EXPECT_EQ(img.at(0, 0), kRed);
}

TEST(GifScreen, AnUncoveredPixelIsTransparentNotTheBackgroundColour) {
  // 89a 18 says the background colour is what covers the pixels no image
  // covers.  This decoder reports that colour and does not paint it, and the
  // fixture is built so the difference is visible: a 12x8 canvas whose largest
  // frame is 4x4, declaring magenta, with nothing drawn in magenta.
  //
  // Painting it would make every such GIF opaque, and a caller who wanted the
  // alpha could not get it back.  Not painting it loses nothing, because the
  // colour is reported and compositing over it is one line.  The direction
  // that is recoverable is the one to choose.
  Loaded img;
  ASSERT_EQ(img.load("gif_12x8_background_index.gif"), GIMG_OK);
  uint8_t rgba[4] = {0, 0, 0, 0};
  ASSERT_EQ(gimg_doc_background_color(img.doc(), rgba), 1);
  EXPECT_EQ(Rgba({rgba[0], rgba[1], rgba[2], rgba[3]}), kMagenta)
      << "the index must still be read and resolved";
  ASSERT_EQ(img.decode(nullptr, 0), GIMG_OK);
  EXPECT_EQ(img.at(0, 0), kTransparent)
      << "the corner is outside every frame; magenta here means the background "
         "colour was painted";
}

TEST(GifScreen, RestoreToBackgroundLeavesTransparentNotTheBackgroundColour) {
  // 89a 23 disposal 2 is worded "restore to the background color", and the
  // animations in the wild were authored against browsers, which restore to
  // transparent.  Frame 0 is a 4x4 patch at (2,2) asking for disposal 2, so by
  // frame 1 that area has been disposed of and nothing has redrawn it.
  Loaded img;
  ASSERT_EQ(img.load("gif_12x8_background_index.gif"), GIMG_OK);
  ASSERT_EQ(img.decode(nullptr, 1), GIMG_OK);
  EXPECT_EQ(img.at(3, 3), kTransparent)
      << "magenta here means disposal 2 restored the background colour";
  // The second frame's own pixels are still drawn.
  EXPECT_EQ(img.at(6, 4), kGreen);
}

TEST(GifScreen, PaintingTheBackgroundIsAvailableAsADecodeOption) {
  // The other reading of 89a 18 and 23, for a caller who wants it.  Same
  // fixture, same two pixels, opposite answers.
  GIMG_Decode_Options opts;
  gimg_decode_options_default(&opts);
  opts.gif_background = GIMG_GIF_BACKGROUND_PAINT;

  Loaded img;
  ASSERT_EQ(img.load("gif_12x8_background_index.gif"), GIMG_OK);
  ASSERT_EQ(img.decode(&opts, 0), GIMG_OK);
  EXPECT_EQ(img.at(0, 0), kMagenta) << "89a 18: the screen no image covers";
  // The frame's own pixels are still the frame's.
  EXPECT_EQ(img.at(3, 3), kBlue);

  ASSERT_EQ(img.decode(&opts, 1), GIMG_OK);
  EXPECT_EQ(img.at(3, 3), kMagenta) << "89a 23: restore to background colour";
  EXPECT_EQ(img.at(6, 4), kGreen);
}

TEST(GifScreen, TheDefaultOptionsDecodeExactlyAsNoOptionsDo) {
  // The house rule for every option in GIMG_Decode_Options: a zero-initialized
  // struct and a NULL pointer must mean the same thing, so that adding an
  // option never quietly changes what an existing caller gets.
  GIMG_Decode_Options zeroed;
  gimg_decode_options_default(&zeroed);

  Loaded with_null;
  ASSERT_EQ(with_null.load("gif_12x8_background_index.gif"), GIMG_OK);
  ASSERT_EQ(with_null.decode(nullptr, 0), GIMG_OK);
  Loaded with_zero;
  ASSERT_EQ(with_zero.load("gif_12x8_background_index.gif"), GIMG_OK);
  ASSERT_EQ(with_zero.decode(&zeroed, 0), GIMG_OK);

  EXPECT_EQ(with_null.at(0, 0), kTransparent);
  EXPECT_EQ(with_zero.at(0, 0), kTransparent);
  EXPECT_TRUE(gimg_ops_raster_equal(with_null.raster(), with_zero.raster()));
}

TEST(GifScreen, PaintingHasNoEffectWithoutAGlobalColourTable) {
  // 89a 18 says the index is to be ignored when there is no Global Color
  // Table, so there is no colour to paint and the option has nothing to do.
  GIMG_Decode_Options opts;
  gimg_decode_options_default(&opts);
  opts.gif_background = GIMG_GIF_BACKGROUND_PAINT;
  Loaded img;
  ASSERT_EQ(img.load("gif_8x4_no_global_table.gif"), GIMG_OK);
  ASSERT_EQ(gimg_doc_background_color(img.doc(), nullptr), 0);
  ASSERT_EQ(img.decode(&opts, 0), GIMG_OK);
  Loaded plain;
  ASSERT_EQ(plain.load("gif_8x4_no_global_table.gif"), GIMG_OK);
  ASSERT_EQ(plain.decode(nullptr, 0), GIMG_OK);
  EXPECT_TRUE(gimg_ops_raster_equal(img.raster(), plain.raster()));
}

namespace {

/**
 * A 4x2 screen and two frames: frame 0 covers it, through a two-entry Local
 * Color Table, and asks for disposal 2; frame 1 is one pixel at (3,1). With
 * @p gct_background_past_table the screen also has a two-entry Global Color
 * Table and a Background Color Index of 9, past it; otherwise it has none.
 * Either way there is no background colour, so restoring to it can only
 * clear. Both frames are minimum code size 2: Clear, the indices, End.
 */
std::vector<uint8_t> disposal_two_with_no_color(bool gct_background_past_table) {
  std::vector<uint8_t> b = {'G', 'I', 'F', '8', '9', 'a', 4, 0, 2, 0};
  if (gct_background_past_table) {
    b.insert(b.end(), {0xF0, 9, 0, 10, 20, 30, 40, 50, 60});
  } else {
    b.insert(b.end(), {0x00, 0, 0});
  }
  // Frame 0: GCE disposal 2; descriptor with a 2-entry LCT (size field 0).
  b.insert(b.end(), {0x21, 0xF9, 4, 2u << 2, 0, 0, 0, 0});
  b.insert(b.end(), {0x2C, 0, 0, 0, 0, 4, 0, 2, 0, 0x80, 200, 0, 0, 0, 0, 200});
  // Eight pixels of index 1 at code size 3: Clear(4) 1 1 1 1 1 1 1 1 End(5),
  // written out as codes without the table (each a literal), LSB first.
  {
    std::vector<unsigned> codes = {4, 1, 1, 1, 1, 1, 1, 1, 1, 5};
    // Each code at the width the decoder reads it at: it adds an entry for
    // every code after the first, entry 6 after the second literal and 7
    // after the third, and then widens to four bits, as the next entry, 8,
    // needs them (89a Appendix F).
    std::vector<unsigned> widths = {3, 3, 3, 3, 4, 4, 4, 4, 4, 4};
    std::vector<uint8_t> data;
    uint32_t acc = 0, n = 0;
    for (size_t i = 0; i < codes.size(); i++) {
      acc |= codes[i] << n;
      n += widths[i];
      while (n >= 8) { data.push_back((uint8_t)acc); acc >>= 8; n -= 8; }
    }
    if (n) { data.push_back((uint8_t)acc); }
    b.push_back(2);
    b.push_back((uint8_t)data.size());
    b.insert(b.end(), data.begin(), data.end());
    b.push_back(0);
  }
  // Frame 1: one pixel of index 0 at (3,1), its own 2-entry LCT.
  b.insert(b.end(), {0x2C, 3, 0, 1, 0, 1, 0, 1, 0, 0x80, 0, 0, 250, 0, 0, 0});
  b.insert(b.end(), {2, 2, 0x44, 0x01, 0, 0x3B});  // Clear(4) 0 End(5), width 3
  return b;
}

} // namespace

TEST(GifScreen, PaintingWithNoColourToPaintStillClearsWhatDisposalTwoRemoves) {
  // GIMG_GIF_BACKGROUND_PAINT paints the colour the Background Color Index
  // names; with no Global Color Table there is none (89a 18), and with an
  // index past the table there is none either. Painting then has no effect,
  // so disposal 2 must restore to transparent exactly as it does without the
  // option. It used to restore nothing at all: frame 0's pixels stayed on the
  // canvas under PAINT and were cleared without it.
  for (bool past : {false, true}) {
    SCOPED_TRACE(past ? "a Background Color Index past the Global Color Table"
                      : "no Global Color Table");
    const std::vector<uint8_t> bytes = disposal_two_with_no_color(past);
    GIMG_Decode_Options paint;
    gimg_decode_options_default(&paint);
    paint.gif_background = GIMG_GIF_BACKGROUND_PAINT;
    Loaded painted, plain;
    ASSERT_EQ(painted.load_bytes(bytes), GIMG_OK);
    ASSERT_EQ(plain.load_bytes(bytes), GIMG_OK);
    ASSERT_EQ(plain.decode(nullptr, 0), GIMG_OK);
    EXPECT_EQ(plain.at(0, 0), (Rgba{0, 0, 200, 255})) << "frame 0 draws index 1";
    ASSERT_EQ(painted.decode(&paint, 1), GIMG_OK);
    ASSERT_EQ(plain.decode(nullptr, 1), GIMG_OK);
    EXPECT_EQ(plain.at(0, 0), kTransparent);
    EXPECT_EQ(painted.at(0, 0), kTransparent)
        << "disposal 2 left frame 0 in place when painting had nothing to paint";
    EXPECT_EQ(painted.at(3, 1), (Rgba{0, 0, 250, 255}));
    EXPECT_TRUE(gimg_ops_raster_equal(painted.raster(), plain.raster()));
  }
}

TEST(GifCanvasCache, TheTwoBackgroundSettingsDoNotShareACachedCanvas) {
  // The cache holds a canvas composited under one setting, and the two differ
  // wherever no frame has drawn.  Seeding one from the other would hand back a
  // magenta screen to a caller who asked for a transparent one, or the
  // reverse - and only for the frames that happened to hit a warm cache, which
  // is the kind of wrong that shows up as an intermittent bug months later.
  //
  // The fixture's frames are patches, so the pixel at (0,0) is never drawn by
  // either of them and answers only to the setting.
  GIMG_Decode_Options paint;
  gimg_decode_options_default(&paint);
  paint.gif_background = GIMG_GIF_BACKGROUND_PAINT;

  // The order matters, and getting it wrong makes this test prove nothing.
  // The cache only moves forward, so asking for frame 0 after a walk to the
  // end never seeds at all and cannot catch anything: the request has to be
  // for a frame at or after where the cache is parked.  Decoding frame 0 leaves
  // it parked at 1, so frame 1 under the other setting is the case that would
  // wrongly seed.
  Loaded a;
  ASSERT_EQ(a.load("gif_12x8_background_index.gif"), GIMG_OK);
  ASSERT_EQ(a.decode(nullptr, 0), GIMG_OK);
  ASSERT_EQ(a.at(0, 0), kTransparent);
  ASSERT_EQ(a.decode(&paint, 1), GIMG_OK);
  EXPECT_EQ(a.at(0, 0), kMagenta)
      << "frame 1 was seeded from a canvas composited without painting";

  // The same in the other direction, on a document whose cache was warmed by
  // a painting decode.
  Loaded b;
  ASSERT_EQ(b.load("gif_12x8_background_index.gif"), GIMG_OK);
  ASSERT_EQ(b.decode(&paint, 0), GIMG_OK);
  ASSERT_EQ(b.at(0, 0), kMagenta);
  ASSERT_EQ(b.decode(nullptr, 1), GIMG_OK);
  EXPECT_EQ(b.at(0, 0), kTransparent)
      << "frame 1 was seeded from a painted canvas";
}

TEST(GifScreen, AZeroAspectByteDeclaresNothing) {
  // 89a 18: zero is "no information given", which is not the same as "square"
  // and must not be reported as a ratio of any kind.
  Loaded img;
  ASSERT_EQ(img.load("gif_16x8_plain.gif"), GIMG_OK);
  uint32_t num = 7, den = 7;
  EXPECT_EQ(gimg_doc_pixel_aspect_ratio(img.doc(), &num, &den), 0);
  EXPECT_EQ(num, 7u) << "the out-params are left alone when nothing is said";
  EXPECT_EQ(den, 7u);
}

TEST(GifScreen, ANonZeroAspectByteIsReadAsTheFormulaDefinesIt) {
  // 89a 18 defines the byte as ratio = (N + 15) / 64.  The fixture's byte is
  // 113, so the answer is 128/64 - a pixel twice as wide as it is tall.
  //
  // 113 rather than something round on purpose: a reader that drops the + 15
  // reports 113/64 and a reader that divides by the wrong constant reports
  // something else again, and this assertion tells all three apart.  Until the
  // fixture existed, no test ran this arithmetic against a file at all.
  Loaded img;
  ASSERT_EQ(img.load("gif_8x8_pixel_aspect.gif"), GIMG_OK);
  uint32_t num = 0, den = 0;
  ASSERT_EQ(gimg_doc_pixel_aspect_ratio(img.doc(), &num, &den), 1);
  EXPECT_EQ(num, 128u);
  EXPECT_EQ(den, 64u);
}

// ---------------------------------------------------------------------------
// Comments
// ---------------------------------------------------------------------------
//
// A Comment Extension (89a 24) is the only place a GIF has to put text, so it
// is kept rather than walked past.  A file may hold any number of them: every
// one is preserved verbatim in the raw block, and the first that reads as text
// is also normalized into the common description.  The fixture holds two, one
// before the image and one after it.

namespace {

/** Pull the comments out of a loaded document's raw metadata block. */
std::vector<std::string> raw_comments(const GIMG_Doc * doc) {
  std::vector<std::string> out;
  GIMG_Meta_Raw * raw = gimg_doc_meta_raw(doc);
  size_t size = 0;
  if (!raw ||
      gimg_meta_raw_get(raw, "gif", 0xFEu, nullptr, &size) != GIMG_OK ||
      size == 0) {
    return out;
  }
  std::vector<uint8_t> block(size);
  if (gimg_meta_raw_get(raw, "gif", 0xFEu, block.data(), &size) != GIMG_OK) {
    return out;
  }
  size_t offset = 0;
  while (offset + 4u <= size) {
    const size_t len = (size_t(block[offset]) << 24) |
        (size_t(block[offset + 1]) << 16) |
        (size_t(block[offset + 2]) << 8) | size_t(block[offset + 3]);
    offset += 4u;
    if (len > size - offset) {
      break;
    }
    out.emplace_back(reinterpret_cast<const char *>(block.data() + offset), len);
    offset += len;
  }
  return out;
}

} // namespace

TEST(GifComments, EveryCommentIsKeptInStreamOrder) {
  Loaded img;
  ASSERT_EQ(img.load("gif_6x3_extensions.gif"), GIMG_OK);
  const std::vector<std::string> comments = raw_comments(img.doc());
  ASSERT_EQ(comments.size(), 2u)
      << "one before the image and one after it; both are the file's";
  EXPECT_EQ(comments[0], "a comment nothing renders");
  EXPECT_EQ(comments[1], "trailing comment");
}

TEST(GifComments, TheFirstBecomesTheNormalizedDescription) {
  Loaded img;
  ASSERT_EQ(img.load("gif_6x3_extensions.gif"), GIMG_OK);
  GIMG_Meta_Common * common = gimg_doc_meta_common(img.doc());
  ASSERT_NE(common, nullptr);
  ASSERT_NE(gimg_meta_common_description(common), nullptr);
  EXPECT_STREQ(
      gimg_meta_common_description(common), "a comment nothing renders");
}

TEST(GifComments, AFileWithNoneCarriesNoDescriptionAndNoRawBlock) {
  // Nothing is manufactured for a file that said nothing, so a caller can tell
  // "no comment" from "an empty comment".
  Loaded img;
  ASSERT_EQ(img.load("gif_16x8_plain.gif"), GIMG_OK);
  EXPECT_TRUE(raw_comments(img.doc()).empty());
  GIMG_Meta_Common * common = gimg_doc_meta_common(img.doc());
  EXPECT_TRUE(common == nullptr ||
      gimg_meta_common_description(common) == nullptr);
}

TEST(GifDecode, AGifWithNoNetscapeBlockDeclaresNoLoopCount) {
  // Every browser plays such a file once, but that is a viewer's convention
  // and not something the file says.  Reporting it as "no count" rather than
  // as 1 is what lets a caller apply that convention knowingly - and what
  // keeps it distinguishable from a file that really does ask for one play.
  Loaded img;
  ASSERT_EQ(img.load("gif_16x8_plain.gif"), GIMG_OK);
  uint32_t loops = 0xABCDu;
  EXPECT_EQ(gimg_doc_loop_count(img.doc(), &loops), 0);
  EXPECT_EQ(loops, 0xABCDu);
}

// ---------------------------------------------------------------------------
// The canvas cache
// ---------------------------------------------------------------------------
//
// Decoding frame N composites frames 0 through N, and the decoder keeps the
// canvas it arrived at so the next frame does not have to build it again.
// That is an optimization, which means it has exactly one thing to prove: the
// answer must not depend on it.  Every test below fixes some order of decodes
// against the answer a decoder with no cache at all would give - a freshly
// loaded document per frame - rather than against pixels written out here, so
// that they keep checking the invariant even if the fixture changes.
//
// The fixture is the one built for this: seven frames using every disposal
// method, over overlapping patches, with transparency under each of them.

namespace {

/** Every pixel of a decoded frame, so two decodes can be compared whole. */
std::vector<uint8_t> frame_pixels(const Loaded & img) {
  std::vector<uint8_t> out;
  for (uint32_t y = 0; y < img.height(); y++) {
    for (uint32_t x = 0; x < img.width(); x++) {
      const Rgba p = img.at(x, y);
      out.insert(out.end(), {p.r, p.g, p.b, p.a});
    }
  }
  return out;
}

/** Decode one frame of a document loaded for that frame alone: no cache. */
std::vector<uint8_t> decode_cold(const char * fixture, size_t index) {
  Loaded fresh;
  EXPECT_EQ(fresh.load(fixture), GIMG_OK);
  EXPECT_EQ(fresh.decode(nullptr, index), GIMG_OK);
  return frame_pixels(fresh);
}

const char * const kCycle = "gif_10x6_disposal_cycle.gif";

} // namespace

TEST(GifCanvasCache, ForwardWalkMatchesAColdDecodeOfEachFrame) {
  // The order a player uses, and the only one the cache is ever warm for.  A
  // cache that stored the canvas before disposal, or applied a disposal twice,
  // shows up here from the second frame on.
  Loaded img;
  ASSERT_EQ(img.load(kCycle), GIMG_OK);
  const size_t count = gimg_doc_item_count(img.doc());
  ASSERT_EQ(count, 7u);
  for (size_t i = 0; i < count; i++) {
    ASSERT_EQ(img.decode(nullptr, i), GIMG_OK) << "frame " << i;
    EXPECT_EQ(frame_pixels(img), decode_cold(kCycle, i)) << "frame " << i;
  }
}

TEST(GifCanvasCache, ALoopedForwardWalkMatchesAColdDecodeOnEveryPass) {
  // A player that loops starts over at frame 0.  The cache used to be left at
  // the end of the first pass, so every frame of the next one replayed all
  // the frames before it; frame 0 now takes the cache back to the start.  What
  // this pins is that doing so changes no pixel, over several passes.
  Loaded img;
  ASSERT_EQ(img.load(kCycle), GIMG_OK);
  const size_t count = gimg_doc_item_count(img.doc());
  for (int pass = 0; pass < 3; pass++) {
    for (size_t i = 0; i < count; i++) {
      ASSERT_EQ(img.decode(nullptr, i), GIMG_OK) << "pass " << pass << " frame " << i;
      EXPECT_EQ(frame_pixels(img), decode_cold(kCycle, i))
          << "pass " << pass << " frame " << i;
    }
  }
}

TEST(GifCanvasCache, ReverseWalkMatchesAColdDecodeOfEachFrame) {
  // Backwards the cache is always ahead of what is asked for, so every frame
  // replays from the beginning.  What this pins is that being unusable is all
  // that happens - that a cache for a later frame is not mistaken for one that
  // can be built on.
  Loaded img;
  ASSERT_EQ(img.load(kCycle), GIMG_OK);
  const size_t count = gimg_doc_item_count(img.doc());
  for (size_t i = count; i-- > 0;) {
    ASSERT_EQ(img.decode(nullptr, i), GIMG_OK) << "frame " << i;
    EXPECT_EQ(frame_pixels(img), decode_cold(kCycle, i)) << "frame " << i;
  }
}

TEST(GifCanvasCache, JumpingAboutMatchesAColdDecodeOfEachFrame) {
  // Neither walk: the seeks a scrubbing UI makes.  Each one lands on a cache
  // left by some unrelated frame, which is the case neither walk above covers.
  Loaded img;
  ASSERT_EQ(img.load(kCycle), GIMG_OK);
  for (size_t i : {size_t(3), size_t(1), size_t(6), size_t(6), size_t(0),
           size_t(4), size_t(2), size_t(5)}) {
    ASSERT_EQ(img.decode(nullptr, i), GIMG_OK) << "frame " << i;
    EXPECT_EQ(frame_pixels(img), decode_cold(kCycle, i)) << "frame " << i;
  }
}

TEST(GifCanvasCache, DecodingOneFrameTwiceGivesTheSamePixels) {
  // The cache is written after the frame it was asked for, so decoding that
  // same frame again reads back a cache for a frame after it.  Off by one in
  // either direction and the second answer differs from the first.
  Loaded img;
  ASSERT_EQ(img.load(kCycle), GIMG_OK);
  ASSERT_EQ(img.decode(nullptr, 4), GIMG_OK);
  const std::vector<uint8_t> first = frame_pixels(img);
  ASSERT_EQ(img.decode(nullptr, 4), GIMG_OK);
  EXPECT_EQ(frame_pixels(img), first);
}

TEST(GifCanvasCache, ASingleImageGifStillDecodes) {
  // Nothing caches a one-frame file - there is no later frame to hand a head
  // start to - so this is the path where cache_state is null throughout.
  Loaded img;
  ASSERT_EQ(img.load("gif_16x8_plain.gif"), GIMG_OK);
  ASSERT_EQ(img.decode(nullptr, 0), GIMG_OK);
  EXPECT_EQ(frame_pixels(img), decode_cold("gif_16x8_plain.gif", 0));
}

TEST(GifCanvasCache, ThreadsSharingOneDocumentAgreeWithAColdDecode) {
  // The document is const to decode, and the cache is the one thing decode
  // writes through it.  Four threads walking the same document at once is what
  // says the lock around that write is doing its job: without it they tear
  // each other's canvas, and under ASan they read one that has been freed.
  //
  // The expected pixels are computed first, on this thread, so that a thread
  // is comparing against an answer no thread produced.
  Loaded img;
  ASSERT_EQ(img.load(kCycle), GIMG_OK);
  const size_t count = gimg_doc_item_count(img.doc());
  std::vector<std::vector<uint8_t>> expected;
  for (size_t i = 0; i < count; i++) {
    expected.push_back(decode_cold(kCycle, i));
  }

  std::atomic<int> mismatches{0};
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; t++) {
    threads.emplace_back([&, t]() {
      // Each thread walks in a different direction and starts somewhere else,
      // so they are contending rather than politely taking turns.
      for (int pass = 0; pass < 8; pass++) {
        for (size_t k = 0; k < count; k++) {
          const size_t i =
              (t % 2) ? count - 1 - k : (k + (size_t)t) % count;
          GIMG_Item * item = gimg_doc_item(img.doc(), i);
          GIMG_Raster * raster = nullptr;
          if (gimg_item_decode(item, nullptr, &raster) != GIMG_OK) {
            failures++;
            continue;
          }
          std::vector<uint8_t> got;
          const uint8_t * px = static_cast<const uint8_t *>(
              gimg_raster_pixels_const(raster));
          const size_t stride = gimg_raster_stride_bytes(raster);
          const uint32_t w = gimg_raster_width(raster);
          const uint32_t h = gimg_raster_height(raster);
          for (uint32_t y = 0; y < h; y++) {
            got.insert(got.end(), px + y * stride, px + y * stride + w * 4u);
          }
          if (got != expected[i]) {
            mismatches++;
          }
          gimg_raster_destroy(raster);
        }
      }
    });
  }
  for (std::thread & th : threads) {
    th.join();
  }
  EXPECT_EQ(failures.load(), 0);
  EXPECT_EQ(mismatches.load(), 0);
}

// GIMG_Limits.max_frame_count, on the GIF loader.
//
// Every frame of an animation costs a descriptor and a decode, so a file
// declaring thousands is a way to spend a caller's memory without spending
// much of the attacker's.  The loader counts as it goes and refuses on the
// image block past the limit.  The PNG loader's version of this is tested and
// the GIF one was not, so neither the check nor the diagnostic had ever run.
TEST(GifDecode, MoreFramesThanTheLimitAllowsIsRefused) {
  std::vector<uint8_t> bytes;
  ASSERT_TRUE(gif_test::load_file("gif_10x6_disposal_cycle.gif", bytes));

  // Control: with no limit it loads, and it has more than one frame - so the
  // refusal below is the limit and not the file.
  {
    Loaded img;
    ASSERT_EQ(img.load_bytes(bytes), GIMG_OK);
    ASSERT_GT(gimg_doc_item_count(img.doc()), 1u)
        << "the fixture must be an animation";
  }

  GIMG_Limits limits;
  gimg_limits_default(&limits);
  limits.max_frame_count = 1;
  GIMG_Load_Options options;
  gimg_load_options_default(&options);
  options.limits = &limits;

  Loaded img;
  EXPECT_EQ(img.load_bytes(bytes, &options), GIMG_ERR_LIMIT);

  // And a limit the file fits inside does not refuse it, which is what says
  // the check is counting rather than simply rejecting any limit at all.
  GIMG_Limits generous;
  gimg_limits_default(&generous);
  generous.max_frame_count = 1000;
  GIMG_Load_Options ok_options;
  gimg_load_options_default(&ok_options);
  ok_options.limits = &generous;
  Loaded fits;
  EXPECT_EQ(fits.load_bytes(bytes, &ok_options), GIMG_OK);
}

// A logical screen smaller than the frames inside it.
//
// GIF 89a 18 gives the file a logical screen, and 89a 20 gives each image its
// own position and size; nothing requires the second to fit inside the first,
// and writers exist that leave the screen at zero and let the frames define
// it.  The loader grows the canvas to hold what it read.  That had never run:
// every fixture declares a screen at least as large as its frames.
//
// The file is one of those fixtures with its logical screen shrunk to 1x1 -
// two bytes each of width and height at offsets 6 and 8 - so what comes back
// must be the size the frames need, and must draw what the unedited file
// draws.
TEST(GifDecode, ACanvasTooSmallForItsFramesIsGrownToHoldThem) {
  std::vector<uint8_t> bytes;
  ASSERT_TRUE(gif_test::load_file("gif_16x8_plain.gif", bytes));
  ASSERT_GT(bytes.size(), 10u);

  Loaded whole;
  ASSERT_EQ(whole.load_bytes(bytes), GIMG_OK);
  ASSERT_EQ(whole.decode(), GIMG_OK);
  const uint32_t w = whole.width();
  const uint32_t h = whole.height();
  ASSERT_EQ(w, 16u);
  ASSERT_EQ(h, 8u);

  std::vector<uint8_t> shrunk = bytes;
  shrunk[6] = 1; shrunk[7] = 0;  // Logical Screen Width  = 1
  shrunk[8] = 1; shrunk[9] = 0;  // Logical Screen Height = 1

  Loaded grown;
  ASSERT_EQ(grown.load_bytes(shrunk), GIMG_OK)
      << "a screen smaller than the frames is not a reason to refuse the file";
  ASSERT_EQ(grown.decode(), GIMG_OK);
  EXPECT_EQ(grown.width(), w)
      << "the canvas has to hold the image that was actually read";
  EXPECT_EQ(grown.height(), h);
  for (uint32_t y = 0; y < h; y++) {
    for (uint32_t x = 0; x < w; x++) {
      ASSERT_EQ(grown.at(x, y), whole.at(x, y))
          << "at (" << x << "," << y << ")";
    }
  }
}

int main(int argc, char ** argv) {
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
