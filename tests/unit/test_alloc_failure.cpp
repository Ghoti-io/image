/**
 * @file
 *
 * What the library does when an allocation fails partway through a call.
 *
 * An error-cleanup path is unreachable from a well-formed input: the arms that
 * free partial state and return GIMG_ERR_OOM only run when something ran out
 * of memory, which no fixture can arrange. So this injects the failure. An
 * allocator that fails its Nth call, swept over every N a successful call
 * uses, reaches each of those arms in turn: the Exif entry points, the
 * writers, the operations and a re-save of every fixture.
 *
 * The assertion is not "it returned an error". It is that **every block the
 * call took is handed back** whichever allocation failed, so a caller who
 * retries after an OOM is not leaking a little more each time, and that the
 * failure is GIMG_ERR_OOM. A crash or a leak here is a real defect; a clean
 * error is the contract.
 *
 * Loads and decodes are swept in test_oom_is_not_damage.cpp, which holds
 * them to the same two things and to what a call that survives returns.
 * The load and decode sweeps that were here accepted GIMG_ERR_CORRUPT, among
 * other codes, for a refused allocation; they were folded into that one on
 * 2026-11-29 so that one sweep, with one rule, covers every fixture.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <ghoti.io/color/color.h>
#include <ghoti.io/image/ops.h>
#include <gtest/gtest.h>
#include <dirent.h>
#include <algorithm>
#include <functional>
#include <string>
#include <vector>

#include "../failing_allocator.h"
#include "../save_cases.h"
#include "../../src/codec/codec_internal.h"
#include "../../src/meta/exif_internal.h"
#include "../exif_test_utils.h"

namespace {

using gimg_test::Failing;
using gimg_test::init;
using gimg_test::make_raster;
using gimg_test::SaveCase;

bool read_file(const char * dir, const char * name, std::vector<uint8_t> & out) {
  std::string path = std::string(dir) + "/" + name;
  FILE * fp = fopen(path.c_str(), "rb");
  if (!fp) { return false; }
  fseek(fp, 0, SEEK_END);
  long n = ftell(fp);
  fseek(fp, 0, SEEK_SET);
  out.resize((size_t)n);
  const bool ok = n >= 0 && fread(out.data(), 1u, (size_t)n, fp) == (size_t)n;
  fclose(fp);
  return ok;
}

/** One Exif call that allocates, named so a failure says which. */
struct ExifOp {
  const char * name;
  std::function<GIMG_Result(const GIMG_Allocator *, void **, size_t *)> run;
};

} // namespace

/**
 * The Exif entry points give back every block when an allocation fails.
 *
 * These are the other half of the same problem as the loader sweep in
 * test_oom_is_not_damage.cpp, and they are reached differently: each takes an allocator as an argument, so no
 * codec has to be tampered with. What they share is that the arm returning
 * GIMG_ERR_OOM cannot be reached by any input at all - the file is either
 * well-formed or it is not, and neither makes malloc fail - so the failure has
 * to be injected or those arms stay dead forever.
 *
 * The assertion is the same one that matters: not that an error came back, but
 * that nothing was kept. A metadata policy that leaked on its error path would
 * leak once per saved image on a machine under memory pressure, which is
 * exactly when it can least afford to.
 *
 * All seven are clean, and it is worth being exact about why: each of them
 * allocates exactly **once**, so on the failing path there is nothing yet to
 * hand back. That is a structural property, not evidence of careful cleanup,
 * and the sweep's value is in holding it - the bound comes from a clean run's
 * own allocation count, so the day someone adds a second allocation the sweep
 * widens by itself and starts asking a question it could not ask before.
 * Checked rather than asserted: with a scratch buffer planted before the real
 * one and freed only on success, the count went from one to two on its own and
 * the sweep reported "1 block(s) leaked when allocation 2 of 2 failed".
 */
TEST(AllocFailure, EveryFailedExifCallFreesEverythingItTook) {
  const std::vector<uint8_t> gps = exif_test::make_exif_with_gps();
  std::vector<uint8_t> jpg;
  ASSERT_TRUE(read_file(GIMG_TEST_DATA_JPEG, "baseline_8x8_gray.jpg", jpg));

  // Two readers need a blob in the shape their writer produces, so the
  // writers build it first - with the default allocator, since what is under
  // test here is the reader.
  //
  // The TechNote-2 blob is hand-built (the library writes none: Exif 2.3
  // does not define Compression 7 for IFD1), with a JPEGTables field, so the
  // reader takes the reassembly branch - the one with an OOM arm worth
  // sweeping - rather than the passthrough of a strip that is a whole JPEG.
  std::vector<uint8_t> technote2, uncompressed;
  {
    size_t sos = 0;
    for (size_t i = 2; i + 1 < jpg.size(); i++) {
      if (jpg[i] == 0xFF && jpg[i + 1] == 0xDA) { sos = i; break; }
    }
    ASSERT_GT(sos, 2u) << "fixture has no SOS to split at";
    std::vector<uint8_t> tables(jpg.begin(), jpg.begin() + (long)sos);
    tables.push_back(0xFF);
    tables.push_back(0xD9);
    const std::vector<uint8_t> strip(jpg.begin() + (long)sos, jpg.end());
    technote2 = exif_test::make_exif_with_tiff_jpeg_thumbnail(tables, strip);

    const std::vector<uint8_t> pixels(4u * 2u, 0x5A);
    void * p = nullptr;
    size_t n = 0;
    ASSERT_EQ(gimg_exif_build_with_thumbnail_uncompressed(nullptr, nullptr, 0,
                  pixels.data(), pixels.size(), 4u, 2u, 1u, 8u, &p, &n),
        GIMG_OK);
    uncompressed.assign((uint8_t *)p, (uint8_t *)p + n);
    free(p);
  }

  const ExifOp ops[] = {
      {"strip_gps",
          [&](const GIMG_Allocator * a, void ** o, size_t * n) {
            return gimg_exif_strip_gps(a, gps.data(), gps.size(), o, n);
          }},
      {"normalize",
          [&](const GIMG_Allocator * a, void ** o, size_t * n) {
            return gimg_exif_normalize(a, gps.data(), gps.size(), o, n);
          }},
      {"build_with_thumbnail_jpeg",
          [&](const GIMG_Allocator * a, void ** o, size_t * n) {
            return gimg_exif_build_with_thumbnail_jpeg(
                a, gps.data(), gps.size(), jpg.data(), jpg.size(), o, n);
          }},
      {"build_with_thumbnail_uncompressed",
          [&](const GIMG_Allocator * a, void ** o, size_t * n) {
            static const std::vector<uint8_t> px(4u * 2u, 0x5A);
            return gimg_exif_build_with_thumbnail_uncompressed(a, gps.data(),
                gps.size(), px.data(), px.size(), 4u, 2u, 1u, 8u, o, n);
          }},
      {"build_with_thumbnail_jpeg_like",
          [&](const GIMG_Allocator * a, void ** o, size_t * n) {
            return gimg_exif_build_with_thumbnail_jpeg_like(a,
                technote2.data(), technote2.size(), jpg.data(), jpg.size(), o,
                n);
          }},
      {"embedded_thumbnail_tiff_jpeg",
          [&](const GIMG_Allocator * a, void ** o, size_t * n) {
            return gimg_exif_embedded_thumbnail_tiff_jpeg(
                a, technote2.data(), technote2.size(), o, n);
          }},
      {"embedded_thumbnail_uncompressed",
          [&](const GIMG_Allocator * a, void ** o, size_t * n) {
            uint32_t w = 0, h = 0;
            uint8_t bits = 0;
            uint16_t pm = 0;
            return gimg_exif_embedded_thumbnail_uncompressed(a,
                uncompressed.data(), uncompressed.size(), &w, &h, &bits, &pm,
                o, n);
          }},
  };

  for (const ExifOp & op : ops) {
    // A clean run says how far to sweep, and proves the call does allocate.
    Failing probe;
    init(probe);
    void * out_p = nullptr;
    size_t out_n = 0;
    ASSERT_EQ(op.run(&probe.a, &out_p, &out_n), GIMG_OK)
        << op.name << " must succeed when nothing fails";
    if (out_p) { probe.a.free_fn(probe.a.ctx, out_p); }
    ASSERT_EQ(probe.outstanding, 0)
        << op.name << " leaks on the success path";
    const long total = probe.attempts;
    std::printf("  %-34s %ld allocations\n", op.name, total);
    ASSERT_GT(total, 0)
        << op.name << " allocated nothing, so this sweep tests nothing";

    for (long n = 1; n <= total; n++) {
      Failing f;
      init(f);
      f.fail_at = n;
      void * p = nullptr;
      size_t sz = 0;
      const GIMG_Result r = op.run(&f.a, &p, &sz);
      if (r == GIMG_OK && p) { f.a.free_fn(f.a.ctx, p); }
      EXPECT_TRUE(r == GIMG_OK || r == GIMG_ERR_OOM)
          << op.name << ": allocation " << n << " of " << total
          << " failed and it returned " << (int)r
          << "; an allocation failure is an OOM, not a claim about the data";
      EXPECT_EQ(f.outstanding, 0)
          << op.name << ": " << f.outstanding
          << " block(s) leaked when allocation " << n << " of " << total
          << " failed";
      if (f.outstanding != 0) { break; }
    }
  }
}

namespace {

/** Save @p doc through @p codec_name with that codec's allocator swapped. */
GIMG_Result save_with(const char * codec_name, const GIMG_Doc * doc,
    const GIMG_Save_Options * options, Failing & f, size_t * out_bytes) {
  GIMG_Codec * codec = gimg_codec_by_name(codec_name);
  if (!codec) { return GIMG_ERR_UNSUPPORTED; }
  const GIMG_Allocator * saved = codec->allocator;
  codec->allocator = &f.a;

  GIMG_Stream * out = nullptr;
  // The stream keeps the default allocator for the same reason the loader
  // sweep gives the input stream one: what is under test is the codec's
  // allocations, and a stream that failed to exist would not reach them.
  GIMG_Result r = gimg_stream_create_memory_output(&out);
  if (r == GIMG_OK) {
    GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
    r = gimg_doc_save(doc, out, codec_name, options, &report);
    if (out_bytes) { *out_bytes = report.bytes_written; }
    gimg_stream_destroy(out);
  }
  codec->allocator = saved;
  return r;
}

} // namespace

namespace {
/** Save through @p codec_name with its allocator swapped, keeping the bytes. */
GIMG_Result save_bytes(const char * codec_name, const GIMG_Doc * doc,
    const GIMG_Save_Options * options, Failing & f,
    std::vector<uint8_t> * out) {
  GIMG_Codec * codec = gimg_codec_by_name(codec_name);
  if (!codec) { return GIMG_ERR_UNSUPPORTED; }
  const GIMG_Allocator * saved = codec->allocator;
  codec->allocator = &f.a;
  GIMG_Stream * os = nullptr;
  GIMG_Result r = gimg_stream_create_memory_output(&os);
  if (r == GIMG_OK) {
    GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
    r = gimg_doc_save(doc, os, codec_name, options, &report);
    if (r == GIMG_OK && out) {
      const void * p = nullptr;
      size_t n = 0;
      EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(os, &p, &n));
      out->assign((const uint8_t *)p, (const uint8_t *)p + n);
    }
    gimg_stream_destroy(os);
  }
  codec->allocator = saved;
  return r;
}

/** Decode @p bytes; false if it will not load or will not decode. */
bool decode_pixels(const std::vector<uint8_t> & bytes,
    std::vector<uint8_t> & px, uint32_t * w, uint32_t * h) {
  GIMG_Stream * is = nullptr;
  if (gimg_stream_create_memory(bytes.data(), bytes.size(), &is) != GIMG_OK) {
    return false;
  }
  GIMG_Doc * d = nullptr;
  if (gimg_doc_load(is, nullptr, nullptr, &d) != GIMG_OK) {
    gimg_stream_destroy(is);
    return false;
  }
  GIMG_Raster * r = nullptr;
  const bool ok =
      gimg_item_decode(gimg_doc_item(d, 0), nullptr, &r) == GIMG_OK && r;
  if (ok) {
    *w = gimg_raster_width(r);
    *h = gimg_raster_height(r);
    const auto * q = (const unsigned char *)gimg_raster_pixels_const(r);
    px.assign(q, q + gimg_raster_stride_bytes(r) * (*h));
    gimg_raster_destroy(r);
  }
  gimg_doc_destroy(d);
  gimg_stream_destroy(is);
  return ok;
}
} // namespace

/**
 * A save that returns GIMG_OK wrote a file that is the same picture.
 *
 * The sweep below allows a save to return GIMG_OK even though an allocation
 * failed, and checks only that nothing leaked.  That left the interesting
 * half unasked: whether the file it did write is any good.  It was not.
 * jpeg_bit_writer grew its buffer through bit_writer_put_byte, which returned
 * silently when the growth failed, and bit_writer_put_bits has no return value
 * at all, so the bytes simply went missing from the entropy-coded segment and
 * every caller finished with an unconditional GIMG_OK.  Seventeen of the JPEG
 * configurations here could be made to write a corrupt scan and call it
 * success; libjpeg reads the smaller ones as "extraneous bytes before marker
 * 0xd9" and the progressive ones as "premature end of data segment".
 *
 * The arithmetic coder never had the bug, because its sink carries an oom flag
 * that its callers check - which is why the arithmetic rows were the clean
 * ones while every Huffman row failed.
 *
 * What is asserted here is the picture. tests/unit/test_save_complete.cpp
 * holds the same saves to more: since 2026-11-29 a save that succeeds under a
 * failed allocation must have written the very bytes it writes when nothing
 * fails - no metadata left out for want of a buffer, no fallback to another
 * encoding of the same picture.
 */
TEST(AllocFailure, ASaveThatSucceedsWroteThePictureItWasGiven) {
  const std::vector<SaveCase> cases = gimg_test::save_cases();
  long checked = 0, tolerated = 0;
  for (const SaveCase & c : cases) {
    SCOPED_TRACE(c.name);
    GIMG_Raster * raster = make_raster(*c.format,
        c.min_side ? c.min_side : 32u, c.min_side ? c.min_side : 32u,
        c.levels, c.run);
    ASSERT_NE(raster, nullptr) << c.name << ": could not build a raster";
    GIMG_Doc * doc = nullptr;
    ASSERT_EQ(gimg_doc_from_raster(raster, &doc), GIMG_OK) << c.name;
    gimg_raster_destroy(raster);
    if (c.decorate) { c.decorate(doc); }

    Failing probe;
    init(probe);
    std::vector<uint8_t> clean;
    ASSERT_EQ(save_bytes(c.codec, doc, &c.options, probe, &clean), GIMG_OK)
        << c.name << " must save when nothing fails";
    const long total = probe.attempts;
    ASSERT_GT(total, 0) << c.name << " allocated nothing; nothing to sweep";
    std::vector<uint8_t> want;
    uint32_t ww = 0, wh = 0;
    ASSERT_TRUE(decode_pixels(clean, want, &ww, &wh))
        << c.name << ": the clean save does not decode, so this sweep would "
                     "compare nothing";

    for (long n = 1; n <= total; n++) {
      Failing f;
      init(f);
      f.fail_at = n;
      std::vector<uint8_t> got;
      if (save_bytes(c.codec, doc, &c.options, f, &got) != GIMG_OK) {
        continue; // Refusing is always allowed.
      }
      checked++;
      if (got != clean) { tolerated++; }
      std::vector<uint8_t> px;
      uint32_t gw = 0, gh = 0;
      ASSERT_TRUE(decode_pixels(got, px, &gw, &gh))
          << c.name << ": allocation " << n << " of " << total
          << " failed, the save returned OK, and the file it wrote does not "
             "decode";
      EXPECT_EQ(gw, ww) << c.name << ": allocation " << n << " changed width";
      EXPECT_EQ(gh, wh) << c.name << ": allocation " << n << " changed height";
      EXPECT_TRUE(px == want)
          << c.name << ": allocation " << n << " of " << total
          << " failed, the save returned OK, and the picture came back "
             "different";
      if (px != want) { break; }
    }
    gimg_doc_destroy(doc);
  }
  std::printf("  %ld successful saves checked, %ld wrote different bytes for "
              "the same picture\n",
      checked, tolerated);
  // No count is required: since the writers were made to refuse every
  // allocation they cannot do without (test_save_complete.cpp holds them to
  // identical bytes), none of these saves is expected to succeed, and a sweep
  // that finds none has nothing to compare. The loop stays so that a writer
  // that starts succeeding again is checked here too.
  EXPECT_EQ(tolerated, 0);
}

/**
 * Every allocation failure during a save leaves nothing behind.
 *
 * The mirror of the load sweep above, and the reason it is worth having
 * separately is that the writers allocate for different things: a scan buffer
 * per component, a Huffman code table, a colour-converted copy of the raster,
 * a synthesized ICC profile, an Exif blob with a thumbnail in it.  None of
 * those arms is reachable from any document, however malformed, because a
 * document is either saveable or it is not and neither makes malloc fail.
 *
 * The configurations come from tests/save_cases.h, shared with the
 * write-failure sweep, so a writer option added there widens both.
 */
TEST(AllocFailure, EveryFailedSaveFreesEverythingItTook) {
  const std::vector<SaveCase> cases = gimg_test::save_cases();

  long injected = 0;
  for (const SaveCase & c : cases) {
    GIMG_Raster * raster = make_raster(*c.format,
        c.min_side ? c.min_side : 32u, c.min_side ? c.min_side : 32u,
        c.levels, c.run);
    ASSERT_NE(raster, nullptr) << c.name << ": could not build a raster";
    GIMG_Doc * doc = nullptr;
    // The document is built with the default allocator so that the sweep
    // counts what the *save* takes and nothing else.
    ASSERT_EQ(gimg_doc_from_raster(raster, &doc), GIMG_OK) << c.name;
    gimg_raster_destroy(raster);
    if (c.decorate) { c.decorate(doc); }

    Failing probe;
    init(probe);
    size_t bytes = 0;
    const GIMG_Result clean = save_with(c.codec, doc, &c.options, probe, &bytes);
    ASSERT_EQ(clean, GIMG_OK)
        << c.name << " must save when nothing fails (returned " << (int)clean
        << ")";
    ASSERT_GT(bytes, 0u) << c.name << " wrote nothing";
    ASSERT_EQ(probe.outstanding, 0)
        << c.name << " leaks on the success path: " << probe.outstanding
        << " blocks";
    const long total = probe.attempts;
    std::printf("  %-26s %4ld allocations, %6zu bytes\n", c.name, total, bytes);
    ASSERT_GT(total, 0)
        << c.name << " made no allocations through the codec allocator, so "
                     "this sweep would test nothing";

    for (long n = 1; n <= total; n++) {
      Failing f;
      init(f);
      f.fail_at = n;
      const GIMG_Result r = save_with(c.codec, doc, &c.options, f, nullptr);
      injected++;
      EXPECT_TRUE(r == GIMG_OK || r == GIMG_ERR_OOM)
          << c.name << ": allocation " << n << " of " << total
          << " failed and the save returned " << (int)r
          << "; an allocation failure is an OOM, not a claim about the image";
      EXPECT_EQ(f.outstanding, 0)
          << c.name << ": " << f.outstanding
          << " block(s) leaked when allocation " << n << " of " << total
          << " failed";
      if (f.outstanding != 0) { break; }
    }
    gimg_doc_destroy(doc);
  }
  std::printf("  %ld injected save failures\n", injected);
}

namespace {

/**
 * One operation, driven entirely through a raster built on the test's own
 * allocator.
 *
 * The ops layer takes no allocator argument: every buffer it makes comes from
 * gimg_raster_allocator() of whatever it was given. So the source raster is
 * what carries the failing allocator in, and the sweep has to rebuild it for
 * every injection - which is also why `setup` and `run` are separate. The
 * count after `setup` is the first allocation the operation itself makes, and
 * injecting below that would only be testing gimg_raster_create.
 */
struct OpCase {
  const char * name;
  /** Build the inputs. Returns false if the shape could not be made. */
  bool (*setup)(const GIMG_Allocator * a, GIMG_Raster ** src,
      GIMG_Raster ** aux);
  /** Do the work and hand back everything it produced. */
  GIMG_Result (*run)(GIMG_Raster * src, GIMG_Raster * aux);
  /**
   * True for an operation that works in the buffers it was given.
   *
   * Compositing is the one here: it writes into the destination and takes
   * nothing. Such a case is kept in the list rather than left out, so that
   * the day it starts allocating this sweep picks it up instead of silently
   * never having covered it - the printed count is what would move.
   */
  bool allocates_nothing = false;
};

GIMG_Raster * op_raster(const GIMG_Allocator * a, uint32_t w, uint32_t h,
    const GIMG_Pixel_Format & fmt) {
  GIMG_Raster * r = nullptr;
  if (gimg_raster_create_with_allocator(
          a, w, h, &fmt, GIMG_RASTER_OWNED, nullptr, 0, &r) != GIMG_OK) {
    return nullptr;
  }
  unsigned char * px = (unsigned char *)gimg_raster_pixels(r);
  const size_t stride = gimg_raster_stride_bytes(r);
  const unsigned ch = fmt.channel_count;
  const unsigned bits = fmt.bits_per_channel[0];
  for (uint32_t y = 0; y < h; y++) {
    for (uint32_t x = 0; x < w; x++) {
      for (unsigned c = 0; c < ch; c++) {
        // Enough distinct colours that a quantizer has boxes to split, and a
        // gradient rather than noise so a resampler's taps differ.
        const unsigned v = (x * 11u + y * 7u + c * 23u) & 0xFFu;
        if (bits <= 8u) { px[y * stride + (x * ch + c)] = (unsigned char)v; }
        else {
          ((uint16_t *)(px + y * stride))[x * ch + c] =
              (uint16_t)(v * ((1u << bits) - 1u) / 255u);
        }
      }
    }
  }
  return r;
}

bool setup_rgba(const GIMG_Allocator * a, GIMG_Raster ** src,
    GIMG_Raster ** aux) {
  *aux = nullptr;
  *src = op_raster(a, 12, 9, GIMG_PIXEL_RGBA8);
  return *src != nullptr;
}
bool setup_gray(const GIMG_Allocator * a, GIMG_Raster ** src,
    GIMG_Raster ** aux) {
  *aux = nullptr;
  *src = op_raster(a, 12, 9, GIMG_PIXEL_GRAY8);
  return *src != nullptr;
}
bool setup_rgba16(const GIMG_Allocator * a, GIMG_Raster ** src,
    GIMG_Raster ** aux) {
  *aux = nullptr;
  *src = op_raster(a, 10, 7, GIMG_PIXEL_RGBA16);
  return *src != nullptr;
}
bool setup_cmyk(const GIMG_Allocator * a, GIMG_Raster ** src,
    GIMG_Raster ** aux) {
  *aux = nullptr;
  *src = op_raster(a, 10, 7, GIMG_PIXEL_CMYK8);
  if (!*src) { return false; }
  // The CMYK -> RGB conversion refuses a raster that does not say which way
  // round its samples are, so the polarity is part of building this input
  // rather than part of what is being swept.
  GCOL_Color_Info info;
  gcol_color_info_default(&info);
  info.cmyk_polarity = GCOL_CMYK_POLARITY_INK;
  if (gimg_raster_set_color_info(*src, &info) != GIMG_OK) {
    gimg_raster_destroy(*src);
    *src = nullptr;
    return false;
  }
  return true;
}
bool setup_pair(const GIMG_Allocator * a, GIMG_Raster ** src,
    GIMG_Raster ** aux) {
  *src = op_raster(a, 12, 9, GIMG_PIXEL_RGBA8);
  *aux = op_raster(a, 5, 4, GIMG_PIXEL_RGBA8);
  return *src && *aux;
}

GIMG_Result resize_with(GIMG_Raster * src, GIMG_Resample_Filter filter,
    GIMG_Resample_Space space, uint32_t w, uint32_t h) {
  GIMG_Resize_Options o;
  gimg_resize_options_default(&o);
  o.filter = filter;
  o.space = space;
  GIMG_Raster * out = nullptr;
  const GIMG_Result r = gimg_ops_resize(src, w, h, &o, &out);
  if (out) { gimg_raster_destroy(out); }
  return r;
}

GIMG_Result quantize_with(GIMG_Raster * src, uint16_t colors,
    GIMG_Dither dither) {
  GIMG_Quantize_Options q = GIMG_QUANTIZE_OPTIONS_INIT;
  q.max_colors = colors;
  q.dither = dither;
  GIMG_Raster * out = nullptr;
  GIMG_Palette pal = {};
  const GIMG_Result r = gimg_ops_quantize(src, &q, &out, &pal);
  if (out) { gimg_raster_destroy(out); }
  return r;
}

const OpCase & op_cases_at(size_t i);
size_t op_case_count(void);

const OpCase kOps[] = {
    {"resize up, auto", setup_rgba,
        [](GIMG_Raster * s, GIMG_Raster *) {
          return resize_with(s, GIMG_FILTER_AUTO, GIMG_RESAMPLE_SPACE_ENCODED,
              25, 19);
        }},
    {"resize down, box", setup_rgba,
        [](GIMG_Raster * s, GIMG_Raster *) {
          return resize_with(
              s, GIMG_FILTER_BOX, GIMG_RESAMPLE_SPACE_ENCODED, 4, 3);
        }},
    {"resize, lanczos3", setup_rgba,
        [](GIMG_Raster * s, GIMG_Raster *) {
          return resize_with(
              s, GIMG_FILTER_LANCZOS3, GIMG_RESAMPLE_SPACE_ENCODED, 7, 20);
        }},
    {"resize, nearest", setup_rgba,
        [](GIMG_Raster * s, GIMG_Raster *) {
          return resize_with(
              s, GIMG_FILTER_NEAREST, GIMG_RESAMPLE_SPACE_ENCODED, 5, 5);
        }},
    {"resize, linear light", setup_rgba,
        [](GIMG_Raster * s, GIMG_Raster *) {
          return resize_with(s, GIMG_FILTER_TRIANGLE,
              GIMG_RESAMPLE_SPACE_LINEAR, 6, 6);
        }},
    {"resize 16-bit", setup_rgba16,
        [](GIMG_Raster * s, GIMG_Raster *) {
          return resize_with(s, GIMG_FILTER_CATMULL_ROM,
              GIMG_RESAMPLE_SPACE_ENCODED, 20, 14);
        }},
    {"resize cmyk", setup_cmyk,
        [](GIMG_Raster * s, GIMG_Raster *) {
          return resize_with(
              s, GIMG_FILTER_TRIANGLE, GIMG_RESAMPLE_SPACE_ENCODED, 5, 4);
        }},
    {"resize gray", setup_gray,
        [](GIMG_Raster * s, GIMG_Raster *) {
          return resize_with(
              s, GIMG_FILTER_TRIANGLE, GIMG_RESAMPLE_SPACE_ENCODED, 30, 4);
        }},
    {"crop", setup_rgba,
        [](GIMG_Raster * s, GIMG_Raster *) {
          GIMG_Raster * out = nullptr;
          const GIMG_Result r = gimg_ops_crop(s, 2, 3, 6, 5, &out);
          if (out) { gimg_raster_destroy(out); }
          return r;
        }},
    {"convert cmyk to rgb", setup_cmyk,
        [](GIMG_Raster * s, GIMG_Raster *) {
          GIMG_Raster * out = nullptr;
          const GIMG_Result r =
              gimg_ops_convert_pixel_format(s, &GIMG_PIXEL_RGBA8, &out);
          if (out) { gimg_raster_destroy(out); }
          return r;
        }},
    {"widen to 16 bits", setup_rgba,
        [](GIMG_Raster * s, GIMG_Raster *) {
          GIMG_Raster * out = nullptr;
          const GIMG_Result r = gimg_ops_convert_bit_depth(s, 16, &out);
          if (out) { gimg_raster_destroy(out); }
          return r;
        }},
    {"quantize 256 colours", setup_rgba,
        [](GIMG_Raster * s, GIMG_Raster *) {
          return quantize_with(s, 0u, GIMG_DITHER_NONE);
        }},
    {"quantize to 8", setup_rgba,
        [](GIMG_Raster * s, GIMG_Raster *) {
          return quantize_with(s, 8u, GIMG_DITHER_NONE);
        }},
    {"quantize dithered", setup_rgba,
        [](GIMG_Raster * s, GIMG_Raster *) {
          return quantize_with(s, 8u, GIMG_DITHER_FLOYD_STEINBERG);
        }},
    {"quantize gray", setup_gray,
        [](GIMG_Raster * s, GIMG_Raster *) {
          return quantize_with(s, 4u, GIMG_DITHER_FLOYD_STEINBERG);
        }},
    {"exact palette", setup_rgba,
        [](GIMG_Raster * s, GIMG_Raster *) {
          GIMG_Palette pal = {};
          return gimg_ops_palette_from_raster(s, 0u, &pal);
        }},
    {"count colours", setup_rgba,
        [](GIMG_Raster * s, GIMG_Raster *) {
          size_t n = 0;
          bool exact = false;
          return gimg_ops_count_colors(s, 0u, &n, &exact);
        }},
    {"one palette for two rasters", setup_pair,
        [](GIMG_Raster * s, GIMG_Raster * aux) {
          const GIMG_Raster * pair[2] = {s, aux};
          GIMG_Quantize_Options q = GIMG_QUANTIZE_OPTIONS_INIT;
          q.max_colors = 16u;
          GIMG_Palette pal = {};
          return gimg_ops_palette_build(pair, 2u, &q, &pal);
        }},
    {"apply a palette", setup_rgba,
        [](GIMG_Raster * s, GIMG_Raster *) {
          GIMG_Palette pal = {};
          pal.count = 2u;
          pal.entries[0][3] = 255u;
          pal.entries[1][0] = 255u;
          pal.entries[1][3] = 255u;
          GIMG_Raster * out = nullptr;
          const GIMG_Result r = gimg_ops_palette_apply(
              s, &pal, GIMG_DITHER_FLOYD_STEINBERG, &out);
          if (out) { gimg_raster_destroy(out); }
          return r;
        }},
    {"quarter turn", setup_rgba,
        [](GIMG_Raster * s, GIMG_Raster *) {
          return gimg_ops_rotate_90_cw(s);
        }},
    {"composite over", setup_pair,
        [](GIMG_Raster * s, GIMG_Raster * aux) {
          return gimg_ops_composite(s, aux, 3, 2, GIMG_COMPOSITE_OVER);
        },
        true},
};

size_t op_case_count(void) { return sizeof(kOps) / sizeof(kOps[0]); }
const OpCase & op_cases_at(size_t i) { return kOps[i]; }

} // namespace

/**
 * Every allocation failure inside an operation leaves nothing behind.
 *
 * The three sweeps above cover the codecs; the ops layer had nothing like
 * them, and its OOM arms - the resampler's coefficient tables, the
 * quantizer's boxes and histogram, the intermediate raster a two-pass resize
 * makes - were reached by no test. They are the same shape of arm and fail
 * the same way: a partial structure and an early return.
 */
TEST(AllocFailure, EveryFailedOpFreesEverythingItTook) {
  long injected = 0, silent = 0;
  for (size_t i = 0; i < op_case_count(); i++) {
    const OpCase & c = op_cases_at(i);

    Failing probe;
    init(probe);
    GIMG_Raster * src = nullptr;
    GIMG_Raster * aux = nullptr;
    ASSERT_TRUE(c.setup(&probe.a, &src, &aux))
        << c.name << ": could not build the inputs";
    const long after_setup = probe.attempts;
    const GIMG_Result clean = c.run(src, aux);
    const long total = probe.attempts;
    if (aux) { gimg_raster_destroy(aux); }
    gimg_raster_destroy(src);
    ASSERT_EQ(clean, GIMG_OK)
        << c.name << " must succeed when nothing fails (returned "
        << (int)clean << ")";
    ASSERT_EQ(probe.outstanding, 0)
        << c.name << " leaks on the success path: " << probe.outstanding
        << " blocks";
    if (total == after_setup) {
      EXPECT_TRUE(c.allocates_nothing)
          << c.name << " made no allocation of its own, so this sweep tests "
                       "nothing for it";
      silent++;
      continue;
    }
    EXPECT_FALSE(c.allocates_nothing)
        << c.name << " is listed as allocating nothing and allocated "
        << (total - after_setup) << " times; sweep it properly";

    for (long n = after_setup + 1; n <= total; n++) {
      Failing f;
      init(f);
      GIMG_Raster * s2 = nullptr;
      GIMG_Raster * a2 = nullptr;
      ASSERT_TRUE(c.setup(&f.a, &s2, &a2)) << c.name << ": rebuild failed";
      ASSERT_EQ(f.attempts, after_setup)
          << c.name << ": the inputs cost a different number of allocations "
                       "the second time, so n does not name the same call";
      f.fail_at = n;
      const GIMG_Result r = c.run(s2, a2);
      injected++;
      EXPECT_TRUE(r == GIMG_OK || r == GIMG_ERR_OOM)
          << c.name << ": allocation " << n << " of " << total
          << " failed and the operation returned " << (int)r
          << "; an allocation failure is an OOM, not a claim about the image";
      if (a2) { gimg_raster_destroy(a2); }
      gimg_raster_destroy(s2);
      EXPECT_EQ(f.outstanding, 0)
          << c.name << ": " << f.outstanding
          << " block(s) leaked when allocation " << n << " of " << total
          << " failed";
      if (f.outstanding != 0) { break; }
    }
  }
  std::printf("  %zu operations swept, %ld injected failures, "
              "%ld allocate nothing\n",
      op_case_count(), injected, silent);
  ASSERT_GT(injected, 40)
      << "only " << injected
      << " injections; the operations are not allocating enough for this to "
         "be measuring their cleanup";
}

namespace {

/**
 * Load @p bytes and save the document straight back, with @p f standing in as
 * the codec's allocator for the whole of it.
 *
 * The whole of it, deliberately: the state a loader hangs on a document is
 * freed at gimg_doc_destroy through whatever allocator is in force then, so an
 * allocator swapped in for the save alone makes the loader's blocks look like
 * leaks. @p out_after_load is the count at the moment the load finished, which
 * is what lets the sweep inject into the save and nothing before it.
 */
GIMG_Result reload_and_resave(const char * codec_name,
    const std::vector<uint8_t> & bytes, Failing & f, long * out_after_load,
    bool * out_loaded) {
  *out_loaded = false;
  GIMG_Codec * codec = gimg_codec_by_name(codec_name);
  if (!codec) { return GIMG_ERR_UNSUPPORTED; }
  const GIMG_Allocator * saved = codec->allocator;
  codec->allocator = &f.a;

  GIMG_Result r = GIMG_ERR_INTERNAL;
  GIMG_Stream * in = nullptr;
  if (gimg_stream_create_memory(bytes.data(), bytes.size(), &in) == GIMG_OK) {
    GIMG_Doc * doc = nullptr;
    const GIMG_Result loaded = gimg_doc_load(in, nullptr, nullptr, &doc);
    if (out_after_load) { *out_after_load = f.attempts; }
    if (loaded == GIMG_OK && doc) {
      *out_loaded = true;
      GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
      opts.jpeg_quality = 80;
      GIMG_Stream * out = nullptr;
      if (gimg_stream_create_memory_output(&out) == GIMG_OK) {
        GIMG_Save_Report report = GIMG_SAVE_REPORT_INIT;
        r = gimg_doc_save(doc, out, codec_name, &opts, &report);
        gimg_stream_destroy(out);
      }
    }
    if (doc) { gimg_doc_destroy(doc); }
    gimg_stream_destroy(in);
  }
  codec->allocator = saved;
  return r;
}

} // namespace

/**
 * Every allocation failure during a re-save leaves nothing behind.
 *
 * The save sweep above builds its documents from a raster, so the writers'
 * preservation paths - the ancillary chunks a PNG arrived with, the APP
 * segments a JPEG carried, the palette a GIF came in with - allocate nothing
 * on its path and free nothing on the way out of a failure. Those are the
 * arms this reaches, by loading a fixture and asking the same codec to write
 * it back.
 *
 * Injection starts after the load, because the load's own arms are what
 * test_oom_is_not_damage.cpp sweeps, and because the sweep would otherwise be
 * dominated by them.
 */
TEST(AllocFailure, EveryFailedResaveFreesEverythingItTook) {
  const std::string root = std::string(GIMG_TEST_DATA_JPEG) + "/..";
  const std::string bmp_dir = root + "/bmp";
  const std::string gif_dir = root + "/gif";
  const std::string tiff_dir = root + "/tiff";
  const std::string ico_dir = root + "/ico";
  const std::string webp_dir = root + "/webp";
  struct Dir {
    const char * codec;
    const char * path;
    const char * ext;
  } dirs[] = {
      {"jpeg", GIMG_TEST_DATA_JPEG, ".jpg"},
      {"png", GIMG_TEST_DATA_PNG, ".png"},
      {"bmp", bmp_dir.c_str(), ".bmp"},
      {"gif", gif_dir.c_str(), ".gif"},
      {"tiff", tiff_dir.c_str(), ".tif"},
      {"ico", ico_dir.c_str(), ".ico"},
      {"webp", webp_dir.c_str(), ".webp"},
  };

  long swept = 0, skipped = 0, injections = 0;
  for (const Dir & d : dirs) {
    DIR * dp = opendir(d.path);
    if (!dp) {
      ADD_FAILURE() << "cannot read fixture directory " << d.path;
      continue;
    }
    std::vector<std::string> names;
    while (struct dirent * e = readdir(dp)) {
      const std::string n = e->d_name;
      if (n.size() > strlen(d.ext) &&
          n.compare(n.size() - strlen(d.ext), strlen(d.ext), d.ext) == 0) {
        names.push_back(n);
      }
    }
    closedir(dp);
    std::sort(names.begin(), names.end());

    for (const std::string & name : names) {
      std::vector<uint8_t> bytes;
      if (!read_file(d.path, name.c_str(), bytes)) { continue; }

      Failing probe;
      init(probe);
      long after_load = 0;
      bool loaded = false;
      const GIMG_Result clean =
          reload_and_resave(d.codec, bytes, probe, &after_load, &loaded);
      // A fixture that will not load, or that loads into something its own
      // writer refuses, is not a subject here.
      if (!loaded || clean != GIMG_OK) {
        EXPECT_EQ(probe.outstanding, 0)
            << name << " leaks when it does not round-trip";
        skipped++;
        continue;
      }
      ASSERT_EQ(probe.outstanding, 0)
          << name << " leaks on the success path: " << probe.outstanding
          << " blocks";
      const long total = probe.attempts;
      if (total <= after_load) { skipped++; continue; }
      swept++;

      for (long n = after_load + 1; n <= total; n++) {
        Failing f;
        init(f);
        long again = 0;
        bool loaded_again = false;
        f.fail_at = n;
        const GIMG_Result r =
            reload_and_resave(d.codec, bytes, f, &again, &loaded_again);
        injections++;
        EXPECT_TRUE(r == GIMG_OK || r == GIMG_ERR_OOM || !loaded_again)
            << name << ": allocation " << n << " of " << total
            << " failed and the re-save returned " << (int)r;
        EXPECT_EQ(f.outstanding, 0)
            << name << ": " << f.outstanding
            << " block(s) leaked when allocation " << n << " of " << total
            << " failed";
        if (f.outstanding != 0) { break; }
      }
    }
  }

  std::printf("  %ld fixtures re-saved, %ld skipped, %ld injected re-saves\n",
      swept, skipped, injections);
  ASSERT_GT(swept, 100)
      << "only " << swept << " fixtures round-tripped, which is too few for "
         "this sweep to be reaching the preservation paths it is here for";
}

/**
 * The same for a JPEG whose Exif thumbnail is in TIFF TechNote 2's form,
 * which a save writes as Exif's JPEG since 2026-11-30, even untouched: from
 * its one strip when that is a whole JPEG, from the strip joined to its
 * JPEGTables when it is abbreviated, with the tables its decoder supplied
 * written in, and from strips joined into one stream. Each allocation of the re-save, refused
 * in turn, leaves nothing behind and returns GIMG_ERR_OOM or succeeds.
 */
TEST(AllocFailure, EveryFailedTechNote2ResaveFreesEverythingItTook) {
  std::vector<uint8_t> jpg;
  ASSERT_TRUE(read_file(GIMG_TEST_DATA_JPEG, "baseline_8x8_gray.jpg", jpg));
  size_t sos = 0;
  for (size_t i = 2; i + 1 < jpg.size(); i++) {
    if (jpg[i] == 0xFF && jpg[i + 1] == 0xDA) { sos = i; break; }
  }
  ASSERT_GT(sos, 2u);
  std::vector<uint8_t> tables(jpg.begin(), jpg.begin() + (long)sos);
  tables.push_back(0xFF);
  tables.push_back(0xD9);
  const std::vector<uint8_t> strip(jpg.begin() + (long)sos, jpg.end());
  // A progressive 8 x 8 gray JPEG with its AC tables taken out (the decoder
  // reads it with Table K.5, which the save supplies), and two 8-row strips.
  auto encode = [](uint32_t h, bool progressive) {
    GIMG_Raster * r = make_raster(GIMG_PIXEL_GRAY8, 8, h, 0u);
    GIMG_Doc * doc = nullptr;
    EXPECT_EQ(gimg_doc_from_raster(r, &doc), GIMG_OK);
    gimg_raster_destroy(r);
    GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
    o.metadata_policy = GIMG_META_DROP_ALL;
    o.jpeg_progressive = progressive ? 1u : 0u;
    GIMG_Stream * out = nullptr;
    EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
    EXPECT_EQ(gimg_doc_save(doc, out, "jpeg", &o, nullptr), GIMG_OK);
    const void * data = nullptr;
    size_t size = 0;
    EXPECT_EQ(gimg_stream_output_buffer(out, &data, &size), GIMG_OK);
    std::vector<uint8_t> b(static_cast<const uint8_t *>(data),
        static_cast<const uint8_t *>(data) + size);
    gimg_stream_destroy(out);
    gimg_doc_destroy(doc);
    return b;
  };
  std::vector<uint8_t> no_ac;
  {
    const std::vector<uint8_t> p = encode(8, true);
    no_ac.assign(p.begin(), p.begin() + 2);
    size_t at = 2;
    while (at + 4 <= p.size() && p[at] == 0xFF && p[at + 1] != 0xDA) {
      const size_t len = 2 + ((size_t)p[at + 2] << 8 | p[at + 3]);
      if (p[at + 1] != 0xC4) {
        no_ac.insert(no_ac.end(), p.begin() + (long)at, p.begin() + (long)(at + len));
      }
      else {
        std::vector<uint8_t> keep;
        for (size_t k = at + 4; k + 17 <= at + len;) {
          size_t codes = 0;
          for (size_t i = 1; i <= 16; i++) { codes += p[k + i]; }
          if ((p[k] >> 4) == 0) {
            keep.insert(keep.end(), p.begin() + (long)k, p.begin() + (long)(k + 17 + codes));
          }
          k += 17 + codes;
        }
        if (!keep.empty()) {
          const size_t n = keep.size() + 2;
          no_ac.insert(no_ac.end(), {0xFF, 0xC4, (uint8_t)(n >> 8), (uint8_t)n});
          no_ac.insert(no_ac.end(), keep.begin(), keep.end());
        }
      }
      at += len;
    }
    no_ac.insert(no_ac.end(), p.begin() + (long)at, p.end());
  }
  const struct {
    const char * name;
    std::vector<uint8_t> exif;
  } forms[] = {
      {"technote 2, whole strip",
          exif_test::make_exif_with_tiff_jpeg_thumbnail({}, jpg)},
      {"technote 2, strip and tables",
          exif_test::make_exif_with_tiff_jpeg_thumbnail(tables, strip)},
      {"technote 2, tables supplied",
          exif_test::make_exif_with_tiff_jpeg_thumbnail({}, no_ac)},
      {"technote 2, strips joined",
          exif_test::make_exif_with_tiff_jpeg_strips(
              {}, {encode(8, false), encode(8, false)}, 8, 16, 8)},
  };
  for (const auto & form : forms) {
    std::vector<uint8_t> bytes = {0xFF, 0xD8, 0xFF, 0xE1};
    const size_t seg = 2u + 6u + form.exif.size();
    bytes.push_back((uint8_t)(seg >> 8));
    bytes.push_back((uint8_t)(seg & 0xFF));
    const char * tag = "Exif\0\0";
    bytes.insert(bytes.end(), tag, tag + 6);
    bytes.insert(bytes.end(), form.exif.begin(), form.exif.end());
    bytes.insert(bytes.end(), jpg.begin() + 2, jpg.end());

    Failing probe;
    init(probe);
    long after_load = 0;
    bool loaded = false;
    ASSERT_EQ(reload_and_resave("jpeg", bytes, probe, &after_load, &loaded),
        GIMG_OK)
        << form.name;
    ASSERT_TRUE(loaded) << form.name;
    ASSERT_EQ(probe.outstanding, 0) << form.name;
    const long total = probe.attempts;
    ASSERT_GT(total, after_load) << form.name << ": the save allocates";
    std::printf("  %-30s %ld allocations in the re-save\n", form.name,
        total - after_load);
    for (long n = after_load + 1; n <= total; n++) {
      Failing f;
      init(f);
      f.fail_at = n;
      long again = 0;
      bool loaded_again = false;
      const GIMG_Result r =
          reload_and_resave("jpeg", bytes, f, &again, &loaded_again);
      EXPECT_TRUE(r == GIMG_OK || r == GIMG_ERR_OOM)
          << form.name << ": allocation " << n << " of " << total
          << " failed and the re-save returned " << (int)r;
      EXPECT_EQ(f.outstanding, 0)
          << form.name << ": " << f.outstanding
          << " block(s) leaked when allocation " << n << " of " << total
          << " failed";
      if (f.outstanding != 0) { break; }
    }
  }
}

int main(int argc, char ** argv) {
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
