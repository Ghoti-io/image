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
 * The struct header of every public options and limits struct
 * (GIMG_STRUCT_HEADER_INIT in core.h): what the initialisers write, and that
 * every call reading such a struct refuses one its initialiser did not make,
 * with GIMG_ERR_INVALID and before it reads any other field or does anything
 * else.
 *
 * "Not made by its initialiser" is tested in five shapes: zeroed by hand (the
 * old documented way, `= {}` or memset), filled with a byte pattern (stack
 * garbage, whose pointer fields would fault if they were followed), another
 * type's header, this type's magic with a smaller size, and with a larger
 * size (a caller built against a newer header). The garbage pattern makes a
 * read of a pointer field a fault rather than a silent misread, so a test that
 * passes says the field was not read.
 */

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ghoti.io/color/color.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/ops.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <functional>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

/** The ways a struct can reach the library without its initialiser. */
enum class Shape { Zeroed, Garbage, OtherMagic, Smaller, Larger };
const Shape kShapes[] = {
    Shape::Zeroed, Shape::Garbage, Shape::OtherMagic, Shape::Smaller,
    Shape::Larger};

const char * shape_name(Shape s) {
  switch (s) {
  case Shape::Zeroed: return "zeroed";
  case Shape::Garbage: return "garbage";
  case Shape::OtherMagic: return "another type's header";
  case Shape::Smaller: return "a smaller size";
  case Shape::Larger: return "a larger size";
  }
  return "?";
}

/** @p good, made by its initialiser, turned into @p shape. */
template <typename T> T spoil(T good, Shape shape) {
  switch (shape) {
  case Shape::Zeroed:
    std::memset(&good, 0, sizeof good);
    break;
  case Shape::Garbage:
    std::memset(&good, 0xA5, sizeof good);
    break;
  case Shape::OtherMagic:
    // Every magic is 0x47494D0n; this names a neighbour.
    good.struct_magic ^= 0x0Fu;
    break;
  case Shape::Smaller:
    good.struct_size -= 1u;
    break;
  case Shape::Larger:
    good.struct_size += 8u;
    break;
  }
  return good;
}

/** Bytes of @p v after the header. */
template <typename T> bool rest_is_zero(const T & v) {
  const uint8_t * p = reinterpret_cast<const uint8_t *>(&v);
  for (size_t i = 2 * sizeof(uint32_t); i < sizeof v; i++) {
    if (p[i] != 0u) {
      return false;
    }
  }
  return true;
}

GIMG_Raster * rgba(uint32_t w, uint32_t h) {
  GIMG_Raster * r = nullptr;
  if (gimg_raster_create(w, h, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr,
          0, &r) != GIMG_OK) {
    return nullptr;
  }
  uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r));
  const size_t n = gimg_raster_stride_bytes(r) * h;
  for (size_t i = 0; i < n; i++) {
    px[i] = (uint8_t)(i * 37u + 11u);
  }
  return r;
}

Bytes raster_bytes(const GIMG_Raster * r) {
  const uint8_t * p = static_cast<const uint8_t *>(gimg_raster_pixels_const(r));
  return Bytes(p, p + gimg_raster_stride_bytes(r) * gimg_raster_height(r));
}

/** A small PNG, saved with no options at all. */
Bytes png_file() {
  GIMG_Raster * r = rgba(6, 5);
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_from_raster(r, &doc), GIMG_OK);
  gimg_raster_destroy(r);
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  EXPECT_EQ(gimg_doc_save(doc, out, "png", nullptr, nullptr), GIMG_OK);
  const void * data = nullptr;
  size_t size = 0;
  gimg_stream_output_buffer(out, &data, &size);
  Bytes b(static_cast<const uint8_t *>(data),
      static_cast<const uint8_t *>(data) + size);
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
  return b;
}

GIMG_Result load(const Bytes & file, const GIMG_Load_Options * o,
    GIMG_Doc ** out) {
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  const GIMG_Result r = gimg_doc_load(s, o, nullptr, out);
  gimg_stream_destroy(s);
  return r;
}

/** A garbage GIMG_Limits, for the options that point at one. */
GIMG_Limits bad_limits(Shape shape) {
  GIMG_Limits l = GIMG_LIMITS_INIT;
  return spoil(l, shape);
}

} // namespace

// ------------------------------------------------------------ initialisers

template <typename T>
void expect_made(const T & v, uint32_t magic, const char * what) {
  EXPECT_EQ(v.struct_size, (uint32_t)sizeof(T)) << what;
  EXPECT_EQ(v.struct_magic, magic) << what;
  EXPECT_TRUE(rest_is_zero(v)) << what << ": every field past the header zero";
}

TEST(StructHeaders, TheMacroAndTheFunctionMakeTheSameStruct) {
  {
    GIMG_Limits a = GIMG_LIMITS_INIT;
    GIMG_Limits b;
    std::memset(&b, 0xA5, sizeof b);
    gimg_limits_default(&b);
    expect_made(a, GIMG_LIMITS_MAGIC, "GIMG_LIMITS_INIT");
    expect_made(b, GIMG_LIMITS_MAGIC, "gimg_limits_default");
  }
  {
    GIMG_Load_Options a = GIMG_LOAD_OPTIONS_INIT;
    GIMG_Load_Options b;
    std::memset(&b, 0xA5, sizeof b);
    gimg_load_options_default(&b);
    expect_made(a, GIMG_LOAD_OPTIONS_MAGIC, "GIMG_LOAD_OPTIONS_INIT");
    expect_made(b, GIMG_LOAD_OPTIONS_MAGIC, "gimg_load_options_default");
  }
  {
    GIMG_Decode_Options a = GIMG_DECODE_OPTIONS_INIT;
    GIMG_Decode_Options b;
    std::memset(&b, 0xA5, sizeof b);
    gimg_decode_options_default(&b);
    expect_made(a, GIMG_DECODE_OPTIONS_MAGIC, "GIMG_DECODE_OPTIONS_INIT");
    expect_made(b, GIMG_DECODE_OPTIONS_MAGIC, "gimg_decode_options_default");
  }
  {
    GIMG_Save_Options a = GIMG_SAVE_OPTIONS_INIT;
    GIMG_Save_Options b;
    std::memset(&b, 0xA5, sizeof b);
    gimg_save_options_default(&b);
    expect_made(a, GIMG_SAVE_OPTIONS_MAGIC, "GIMG_SAVE_OPTIONS_INIT");
    expect_made(b, GIMG_SAVE_OPTIONS_MAGIC, "gimg_save_options_default");
  }
  {
    GIMG_Save_Report a = GIMG_SAVE_REPORT_INIT;
    GIMG_Save_Report b;
    std::memset(&b, 0xA5, sizeof b);
    gimg_save_report_default(&b);
    expect_made(a, GIMG_SAVE_REPORT_MAGIC, "GIMG_SAVE_REPORT_INIT");
    expect_made(b, GIMG_SAVE_REPORT_MAGIC, "gimg_save_report_default");
  }
  {
    GIMG_Resize_Options a = GIMG_RESIZE_OPTIONS_INIT;
    GIMG_Resize_Options b;
    std::memset(&b, 0xA5, sizeof b);
    gimg_resize_options_default(&b);
    expect_made(a, GIMG_RESIZE_OPTIONS_MAGIC, "GIMG_RESIZE_OPTIONS_INIT");
    expect_made(b, GIMG_RESIZE_OPTIONS_MAGIC, "gimg_resize_options_default");
    EXPECT_EQ(b.filter, GIMG_FILTER_AUTO);
    EXPECT_EQ(b.space, GIMG_RESAMPLE_SPACE_ENCODED);
  }
  {
    GIMG_Quantize_Options a = GIMG_QUANTIZE_OPTIONS_INIT;
    GIMG_Quantize_Options b;
    std::memset(&b, 0xA5, sizeof b);
    gimg_quantize_options_default(&b);
    expect_made(a, GIMG_QUANTIZE_OPTIONS_MAGIC, "GIMG_QUANTIZE_OPTIONS_INIT");
    expect_made(b, GIMG_QUANTIZE_OPTIONS_MAGIC, "gimg_quantize_options_default");
  }
}

// A struct with static storage, which is what a macro is for that a function
// cannot do.
static const GIMG_Limits kStaticLimits = GIMG_LIMITS_INIT;

TEST(StructHeaders, AStaticInitialiserIsAccepted) {
  expect_made(kStaticLimits, GIMG_LIMITS_MAGIC, "static GIMG_LIMITS_INIT");
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create_with_limits(&kStaticLimits, 4, 4,
                &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0, &r),
      GIMG_OK);
  gimg_raster_destroy(r);
}

TEST(StructHeaders, TheColorTransformInitialisersSetTheHeaderAndTheDefaults) {
  GIMG_Color_Transform_Options a;
  std::memset(&a, 0xA5, sizeof a);
  gimg_color_transform_options_default(&a);
  EXPECT_EQ(a.struct_size, (uint32_t)sizeof a);
  EXPECT_EQ(a.struct_magic, GIMG_COLOR_TRANSFORM_OPTIONS_MAGIC);
  EXPECT_EQ(a.intent, GCOL_INTENT_RELATIVE_COLORIMETRIC);
  EXPECT_EQ(a.flags, 0u);
  EXPECT_EQ(a.limits, nullptr);
  GIMG_Color_Transform_Options b;
  std::memset(&b, 0xA5, sizeof b);
  gimg_color_transform_options_srgb(&b);
  EXPECT_EQ(b.struct_size, (uint32_t)sizeof b);
  EXPECT_EQ(b.struct_magic, GIMG_COLOR_TRANSFORM_OPTIONS_MAGIC);
  EXPECT_EQ(b.dest.transfer, GCOL_TRANSFER_SRGB);
  EXPECT_EQ(b.limits, nullptr);
}

TEST(StructHeaders, AnInitialiserGivenAnUnknownSizeLeavesAStructThatIsRefused) {
  // A size it does not know is a caller built against another layout. The
  // initialiser cannot know what such a struct holds, so it writes only the
  // header, as zero, and the struct is then refused where it is used.
  GIMG_Limits l;
  std::memset(&l, 0x5A, sizeof l);
  gimg_limits_init(&l, sizeof l - 1u);
  EXPECT_EQ(l.struct_size, 0u);
  EXPECT_EQ(l.struct_magic, 0u);
  const uint8_t * p = reinterpret_cast<const uint8_t *>(&l);
  for (size_t i = 2 * sizeof(uint32_t); i < sizeof l; i++) {
    ASSERT_EQ(p[i], 0x5Au) << "byte " << i << " past the header was written";
  }
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create_with_limits(
                &l, 4, 4, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0, &r),
      GIMG_ERR_INVALID);
  EXPECT_EQ(r, nullptr);

  // Too small to hold even the header: nothing is written at all.
  uint8_t tiny[8];
  std::memset(tiny, 0x5A, sizeof tiny);
  gimg_save_options_init(reinterpret_cast<GIMG_Save_Options *>(tiny), 7u);
  for (uint8_t b : tiny) {
    EXPECT_EQ(b, 0x5Au);
  }

  // NULL is nothing to do, at the right size or any other.
  gimg_limits_init(nullptr, sizeof(GIMG_Limits));
  gimg_save_report_init(nullptr, 3u);
  gimg_color_transform_options_init(nullptr, sizeof(GIMG_Color_Transform_Options));
  gimg_color_transform_options_init_srgb(nullptr, 1u);
}

TEST(StructHeaders, EveryInitialiserRefusesASizeItDoesNotKnow) {
  // One check per type, so that an initialiser that ignores its size argument
  // is seen.
  GIMG_Load_Options lo;
  gimg_load_options_init(&lo, sizeof lo + 8u);
  EXPECT_EQ(lo.struct_magic, 0u);
  GIMG_Decode_Options de;
  gimg_decode_options_init(&de, sizeof de - 8u);
  EXPECT_EQ(de.struct_magic, 0u);
  GIMG_Save_Options so;
  gimg_save_options_init(&so, sizeof so + 1u);
  EXPECT_EQ(so.struct_magic, 0u);
  GIMG_Save_Report rep;
  gimg_save_report_init(&rep, sizeof rep - 1u);
  EXPECT_EQ(rep.struct_magic, 0u);
  GIMG_Resize_Options rs;
  gimg_resize_options_init(&rs, 8u);
  EXPECT_EQ(rs.struct_magic, 0u);
  GIMG_Quantize_Options q;
  gimg_quantize_options_init(&q, sizeof q * 2u);
  EXPECT_EQ(q.struct_magic, 0u);
  GIMG_Color_Transform_Options c;
  gimg_color_transform_options_init(&c, sizeof c - 4u);
  EXPECT_EQ(c.struct_magic, 0u);
  GIMG_Color_Transform_Options c2;
  gimg_color_transform_options_init_srgb(&c2, sizeof c2 + 4u);
  EXPECT_EQ(c2.struct_magic, 0u);
}

// ------------------------------------------------------------- load / decode

TEST(StructHeaders, ALoadRefusesOptionsItsInitialiserDidNotMake) {
  const Bytes file = png_file();
  GIMG_Doc * doc = nullptr;
  GIMG_Load_Options good = GIMG_LOAD_OPTIONS_INIT;
  ASSERT_EQ(load(file, &good, &doc), GIMG_OK) << "control";
  gimg_doc_destroy(doc);

  for (Shape s : kShapes) {
    GIMG_Load_Options o = spoil(good, s);
    doc = reinterpret_cast<GIMG_Doc *>(0x1);
    EXPECT_EQ(load(file, &o, &doc), GIMG_ERR_INVALID) << shape_name(s);
    EXPECT_EQ(doc, nullptr) << shape_name(s);

    GIMG_Limits l = bad_limits(s);
    GIMG_Load_Options with = GIMG_LOAD_OPTIONS_INIT;
    with.limits = &l;
    EXPECT_EQ(load(file, &with, &doc), GIMG_ERR_INVALID)
        << "limits " << shape_name(s);
    EXPECT_EQ(doc, nullptr);
  }
}

TEST(StructHeaders, ADecodeRefusesOptionsItsInitialiserDidNotMake) {
  const Bytes file = png_file();
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(load(file, nullptr, &doc), GIMG_OK);
  GIMG_Item * item = gimg_doc_item(doc, 0);
  GIMG_Decode_Options good = GIMG_DECODE_OPTIONS_INIT;
  GIMG_Raster * r = nullptr;
  ASSERT_EQ(gimg_item_decode(item, &good, &r), GIMG_OK) << "control";
  gimg_raster_destroy(r);

  for (Shape s : kShapes) {
    GIMG_Decode_Options o = spoil(good, s);
    r = reinterpret_cast<GIMG_Raster *>(0x1);
    EXPECT_EQ(gimg_item_decode(item, &o, &r), GIMG_ERR_INVALID)
        << shape_name(s);
    EXPECT_EQ(r, nullptr);
    EXPECT_EQ(gimg_item_ensure_decoded(item, &o), GIMG_ERR_INVALID)
        << shape_name(s);
    EXPECT_EQ(gimg_item_raster(item), nullptr) << "nothing attached";

    GIMG_Limits l = bad_limits(s);
    GIMG_Decode_Options with = GIMG_DECODE_OPTIONS_INIT;
    with.limits = &l;
    EXPECT_EQ(gimg_item_decode(item, &with, &r), GIMG_ERR_INVALID)
        << "limits " << shape_name(s);
    EXPECT_EQ(gimg_item_ensure_decoded(item, &with), GIMG_ERR_INVALID)
        << "limits " << shape_name(s);
  }

  // With a raster already attached, ensure_decoded has nothing to decode, and
  // still refuses: the answer does not depend on what an earlier call left.
  ASSERT_EQ(gimg_item_ensure_decoded(item, &good), GIMG_OK);
  ASSERT_NE(gimg_item_raster(item), nullptr);
  GIMG_Decode_Options zeroed = spoil(good, Shape::Zeroed);
  EXPECT_EQ(gimg_item_ensure_decoded(item, &zeroed), GIMG_ERR_INVALID);
  gimg_doc_destroy(doc);
}

// ---------------------------------------------------------------------- save

namespace {

struct SaveOutcome {
  GIMG_Result r;
  size_t written;
};

SaveOutcome save(const GIMG_Doc * doc, const GIMG_Save_Options * o,
    GIMG_Save_Report * rep) {
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  SaveOutcome so;
  so.r = gimg_doc_save(doc, out, "png", o, rep);
  const void * data = nullptr;
  so.written = 0;
  gimg_stream_output_buffer(out, &data, &so.written);
  gimg_stream_destroy(out);
  return so;
}

} // namespace

TEST(StructHeaders, ASaveRefusesOptionsAndAReportItsInitialisersDidNotMake) {
  GIMG_Raster * r = rgba(6, 5);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_from_raster(r, &doc), GIMG_OK);
  gimg_raster_destroy(r);

  GIMG_Save_Options good = GIMG_SAVE_OPTIONS_INIT;
  GIMG_Save_Report good_report = GIMG_SAVE_REPORT_INIT;
  const SaveOutcome control = save(doc, &good, &good_report);
  ASSERT_EQ(control.r, GIMG_OK) << "control";
  ASSERT_GT(control.written, 0u);
  EXPECT_EQ(good_report.bytes_written, control.written);

  for (Shape s : kShapes) {
    GIMG_Save_Options o = spoil(good, s);
    SaveOutcome got = save(doc, &o, nullptr);
    EXPECT_EQ(got.r, GIMG_ERR_INVALID) << "options " << shape_name(s);
    EXPECT_EQ(got.written, 0u) << "nothing written";

    GIMG_Limits l = bad_limits(s);
    GIMG_Save_Options with = GIMG_SAVE_OPTIONS_INIT;
    with.limits = &l;
    got = save(doc, &with, nullptr);
    EXPECT_EQ(got.r, GIMG_ERR_INVALID) << "limits " << shape_name(s);
    EXPECT_EQ(got.written, 0u);

    // The report is refused before it is written to: bytes_written keeps
    // what the caller left there.
    GIMG_Save_Report rep = spoil(good_report, s);
    const GIMG_Save_Report before = rep;
    got = save(doc, &good, &rep);
    EXPECT_EQ(got.r, GIMG_ERR_INVALID) << "report " << shape_name(s);
    EXPECT_EQ(got.written, 0u);
    EXPECT_EQ(std::memcmp(&rep, &before, sizeof rep), 0)
        << "report " << shape_name(s) << " was written to";
  }
  gimg_doc_destroy(doc);
}

// ---------------------------------------------------------------- operations

TEST(StructHeaders, TheOperationsRefuseOptionsTheirInitialisersDidNotMake) {
  GIMG_Raster * src = rgba(6, 5);
  ASSERT_NE(src, nullptr);
  // A colour transform needs to know what the source's samples mean.
  GCOL_Color_Info srgb;
  gcol_color_info_default(&srgb);
  ASSERT_TRUE(gcol_color_info_set_gamut(&srgb, GCOL_PRIMARIES_SRGB));
  srgb.transfer = GCOL_TRANSFER_SRGB;
  ASSERT_EQ(gimg_raster_set_color_info(src, &srgb), GIMG_OK);
  for (Shape s : kShapes) {
    GIMG_Raster * out = reinterpret_cast<GIMG_Raster *>(0x1);

    GIMG_Resize_Options rs = GIMG_RESIZE_OPTIONS_INIT;
    GIMG_Raster * ok = nullptr;
    ASSERT_EQ(gimg_ops_resize(src, 3, 3, &rs, &ok), GIMG_OK) << "control";
    gimg_raster_destroy(ok);
    GIMG_Resize_Options rs_bad = spoil(rs, s);
    EXPECT_EQ(gimg_ops_resize(src, 3, 3, &rs_bad, &out), GIMG_ERR_INVALID)
        << "resize " << shape_name(s);
    EXPECT_EQ(out, nullptr);

    GIMG_Quantize_Options q = GIMG_QUANTIZE_OPTIONS_INIT;
    GIMG_Quantize_Options q_bad = spoil(q, s);
    out = reinterpret_cast<GIMG_Raster *>(0x1);
    EXPECT_EQ(gimg_ops_quantize(src, &q_bad, &out, nullptr), GIMG_ERR_INVALID)
        << "quantize " << shape_name(s);
    EXPECT_EQ(out, nullptr);
    GIMG_Palette pal;
    std::memset(&pal, 0x77, sizeof pal);
    const GIMG_Palette pal_before = pal;
    const GIMG_Raster * const list[] = {src};
    EXPECT_EQ(gimg_ops_palette_build(list, 1, &q_bad, &pal), GIMG_ERR_INVALID)
        << "palette build " << shape_name(s);
    EXPECT_EQ(std::memcmp(&pal, &pal_before, sizeof pal), 0);

    GIMG_Color_Transform_Options ct;
    gimg_color_transform_options_srgb(&ct);
    ASSERT_EQ(gimg_ops_transform_color(src, &ct, &ok), GIMG_OK) << "control";
    gimg_raster_destroy(ok);
    GIMG_Color_Transform_Options ct_bad = spoil(ct, s);
    out = reinterpret_cast<GIMG_Raster *>(0x1);
    EXPECT_EQ(gimg_ops_transform_color(src, &ct_bad, &out), GIMG_ERR_INVALID)
        << "transform " << shape_name(s);
    EXPECT_EQ(out, nullptr);

    // The same three with good options whose limits are bad.
    GIMG_Limits l = bad_limits(s);
    rs.limits = &l;
    q.limits = &l;
    ct.limits = &l;
    out = reinterpret_cast<GIMG_Raster *>(0x1);
    EXPECT_EQ(gimg_ops_resize(src, 3, 3, &rs, &out), GIMG_ERR_INVALID)
        << "resize limits " << shape_name(s);
    EXPECT_EQ(out, nullptr);
    out = reinterpret_cast<GIMG_Raster *>(0x1);
    EXPECT_EQ(gimg_ops_quantize(src, &q, &out, nullptr), GIMG_ERR_INVALID)
        << "quantize limits " << shape_name(s);
    EXPECT_EQ(out, nullptr);
    EXPECT_EQ(gimg_ops_palette_build(list, 1, &q, &pal), GIMG_ERR_INVALID)
        << "palette build limits " << shape_name(s);
    out = reinterpret_cast<GIMG_Raster *>(0x1);
    EXPECT_EQ(gimg_ops_transform_color(src, &ct, &out), GIMG_ERR_INVALID)
        << "transform limits " << shape_name(s);
    EXPECT_EQ(out, nullptr);
  }
  gimg_raster_destroy(src);
}

namespace {

/** One `_with_limits` call, run against @p limits. Returns the result and
 * reports whether it left its outputs and its in-place raster as they were. */
struct LimitsCall {
  const char * name;
  std::function<GIMG_Result(const GIMG_Limits *, bool * untouched)> run;
};

std::vector<LimitsCall> limits_calls(GIMG_Raster * src, GIMG_Doc * doc) {
  std::vector<LimitsCall> calls;
  // Takes the result, not the call: the callers make the call first, because
  // an argument list may read `out` before the call in it has run.
  auto raster_out = [](GIMG_Result r, GIMG_Raster * out, bool * untouched) {
    *untouched = out == nullptr;
    gimg_raster_destroy(out);
    return r;
  };
  calls.push_back({"raster_create", [=](const GIMG_Limits * l, bool * u) {
    GIMG_Raster * out = reinterpret_cast<GIMG_Raster *>(0x1);
    const GIMG_Result r = gimg_raster_create_with_limits(
        l, 4, 4, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0, &out);
    return raster_out(r, out, u);
  }});
  calls.push_back({"raster_create allocator", [=](const GIMG_Limits * l, bool * u) {
    GIMG_Raster * out = reinterpret_cast<GIMG_Raster *>(0x1);
    const GIMG_Result r = gimg_raster_create_with_allocator_and_limits(nullptr,
        l, 4, 4, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0, &out);
    return raster_out(r, out, u);
  }});
  calls.push_back({"raster_copy", [=](const GIMG_Limits * l, bool * u) {
    GIMG_Raster * out = reinterpret_cast<GIMG_Raster *>(0x1);
    const GIMG_Result r = gimg_raster_copy_with_limits(l, src, &out);
    return raster_out(r, out, u);
  }});
  calls.push_back({"raster_copy allocator", [=](const GIMG_Limits * l, bool * u) {
    GIMG_Raster * out = reinterpret_cast<GIMG_Raster *>(0x1);
    const GIMG_Result r =
        gimg_raster_copy_with_allocator_and_limits(nullptr, l, src, &out);
    return raster_out(r, out, u);
  }});
  calls.push_back({"crop", [=](const GIMG_Limits * l, bool * u) {
    GIMG_Raster * out = reinterpret_cast<GIMG_Raster *>(0x1);
    const GIMG_Result r = gimg_ops_crop_with_limits(src, 1, 1, 2, 2, &out, l);
    return raster_out(r, out, u);
  }});
  calls.push_back({"convert_pixel_format", [=](const GIMG_Limits * l, bool * u) {
    GIMG_Raster * out = reinterpret_cast<GIMG_Raster *>(0x1);
    // A same-format conversion: a copy, and the conversion RGBA8 has.
    const GIMG_Result r = gimg_ops_convert_pixel_format_with_limits(
        src, &GIMG_PIXEL_RGBA8, &out, l);
    return raster_out(r, out, u);
  }});
  calls.push_back({"convert_bit_depth", [=](const GIMG_Limits * l, bool * u) {
    GIMG_Raster * out = reinterpret_cast<GIMG_Raster *>(0x1);
    const GIMG_Result r =
        gimg_ops_convert_bit_depth_with_limits(src, 16, &out, l);
    return raster_out(r, out, u);
  }});
  calls.push_back({"palette_apply", [=](const GIMG_Limits * l, bool * u) {
    GIMG_Palette pal;
    std::memset(&pal, 0, sizeof pal);
    pal.count = 2;
    pal.entries[1][0] = 255;
    GIMG_Raster * out = reinterpret_cast<GIMG_Raster *>(0x1);
    const GIMG_Result r = gimg_ops_palette_apply_with_limits(
        src, &pal, GIMG_DITHER_NONE, &out, l);
    return raster_out(r, out, u);
  }});
  calls.push_back({"count_colors", [=](const GIMG_Limits * l, bool * u) {
    size_t n = 777;
    bool exact = true;
    const GIMG_Result r = gimg_ops_count_colors_with_limits(src, 0, &n, &exact, l);
    *u = r == GIMG_OK || (n == 777 && exact);
    return r;
  }});
  calls.push_back({"palette_from_raster", [=](const GIMG_Limits * l, bool * u) {
    GIMG_Palette pal;
    std::memset(&pal, 0x33, sizeof pal);
    const GIMG_Palette before = pal;
    const GIMG_Result r = gimg_ops_palette_from_raster_with_limits(src, 256, &pal, l);
    *u = r == GIMG_OK || std::memcmp(&pal, &before, sizeof pal) == 0;
    return r;
  }});
  // The in-place operations: the raster must be byte-for-byte what it was.
  using InPlace = GIMG_Result (*)(GIMG_Raster *, const GIMG_Limits *);
  const std::pair<const char *, InPlace> in_place[] = {
      {"flip_horizontal", gimg_ops_flip_horizontal_with_limits},
      {"flip_vertical", gimg_ops_flip_vertical_with_limits},
      {"rotate_90_cw", gimg_ops_rotate_90_cw_with_limits},
      {"rotate_90_ccw", gimg_ops_rotate_90_ccw_with_limits},
      {"rotate_180", gimg_ops_rotate_180_with_limits},
  };
  for (const auto & ip : in_place) {
    InPlace fn = ip.second;
    calls.push_back({ip.first, [=](const GIMG_Limits * l, bool * u) {
      GIMG_Raster * copy = nullptr;
      EXPECT_EQ(gimg_raster_copy(src, &copy), GIMG_OK);
      const Bytes before = raster_bytes(copy);
      const uint32_t w = gimg_raster_width(copy);
      const GIMG_Result r = fn(copy, l);
      *u = r == GIMG_OK ||
          (gimg_raster_width(copy) == w && raster_bytes(copy) == before);
      gimg_raster_destroy(copy);
      return r;
    }});
  }
  calls.push_back({"apply_orientation", [=](const GIMG_Limits * l, bool * u) {
    GIMG_Raster * copy = nullptr;
    EXPECT_EQ(gimg_raster_copy(src, &copy), GIMG_OK);
    const Bytes before = raster_bytes(copy);
    const GIMG_Result r = gimg_ops_apply_orientation_with_limits(
        copy, GIMG_ORIENTATION_ROTATE_90_CW, l);
    *u = r == GIMG_OK || raster_bytes(copy) == before;
    gimg_raster_destroy(copy);
    return r;
  }});
  calls.push_back({"doc_copy", [=](const GIMG_Limits * l, bool * u) {
    GIMG_Doc * out = reinterpret_cast<GIMG_Doc *>(0x1);
    const GIMG_Result r = gimg_doc_copy_with_limits(l, doc, &out);
    *u = r == GIMG_OK || out == nullptr;
    if (r == GIMG_OK) gimg_doc_destroy(out);
    return r;
  }});
  calls.push_back({"doc_copy allocator", [=](const GIMG_Limits * l, bool * u) {
    GIMG_Doc * out = reinterpret_cast<GIMG_Doc *>(0x1);
    const GIMG_Result r =
        gimg_doc_copy_with_allocator_and_limits(nullptr, l, doc, &out);
    *u = r == GIMG_OK || out == nullptr;
    if (r == GIMG_OK) gimg_doc_destroy(out);
    return r;
  }});
  calls.push_back({"doc_from_raster", [=](const GIMG_Limits * l, bool * u) {
    GIMG_Doc * out = reinterpret_cast<GIMG_Doc *>(0x1);
    const GIMG_Result r = gimg_doc_from_raster_with_limits(l, src, &out);
    *u = r == GIMG_OK || out == nullptr;
    if (r == GIMG_OK) gimg_doc_destroy(out);
    return r;
  }});
  calls.push_back({"doc_from_raster allocator", [=](const GIMG_Limits * l, bool * u) {
    GIMG_Doc * out = reinterpret_cast<GIMG_Doc *>(0x1);
    const GIMG_Result r =
        gimg_doc_from_raster_with_allocator_and_limits(nullptr, l, src, &out);
    *u = r == GIMG_OK || out == nullptr;
    if (r == GIMG_OK) gimg_doc_destroy(out);
    return r;
  }});
  calls.push_back({"item_copy", [=](const GIMG_Limits * l, bool * u) {
    GIMG_Doc * dst = nullptr;
    EXPECT_EQ(gimg_doc_create(&dst), GIMG_OK);
    EXPECT_EQ(gimg_doc_set_item_count(dst, 1), GIMG_OK);
    GIMG_Item * into = gimg_doc_item(dst, 0);
    const GIMG_Result r =
        gimg_item_copy_with_limits(gimg_doc_item(doc, 0), into, l);
    *u = r == GIMG_OK || gimg_item_raster(into) == nullptr;
    gimg_doc_destroy(dst);
    return r;
  }});
  return calls;
}

} // namespace

TEST(StructHeaders, EveryCallTakingLimitsRefusesLimitsTheirInitialiserDidNotMake) {
  GIMG_Raster * src = rgba(6, 5);
  ASSERT_NE(src, nullptr);
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(gimg_doc_from_raster(src, &doc), GIMG_OK);
  const std::vector<LimitsCall> calls = limits_calls(src, doc);
  ASSERT_EQ(calls.size(), 21u) << "every _with_limits entry point";
  const GIMG_Limits good = GIMG_LIMITS_INIT;
  for (const LimitsCall & c : calls) {
    bool untouched = false;
    EXPECT_EQ(c.run(&good, &untouched), GIMG_OK) << c.name << ": control";
    EXPECT_EQ(c.run(nullptr, &untouched), GIMG_OK) << c.name << ": NULL";
    for (Shape s : kShapes) {
      const GIMG_Limits bad = bad_limits(s);
      untouched = false;
      EXPECT_EQ(c.run(&bad, &untouched), GIMG_ERR_INVALID)
          << c.name << ": " << shape_name(s);
      EXPECT_TRUE(untouched) << c.name << ": " << shape_name(s)
                             << " changed an output or the raster";
    }
  }
  gimg_doc_destroy(doc);
  gimg_raster_destroy(src);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
