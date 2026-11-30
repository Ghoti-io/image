/**
 * @file
 *
 * Every exported function that returns a GIMG_Result, against every kind of
 * argument a caller can get wrong, and the code core.h gives it:
 * GIMG_ERR_INVALID for a caller's mistake, never GIMG_ERR_INTERNAL, which is
 * kept for the library's own invariants.
 *
 * One row per function and argument class: a NULL pointer, a zero or
 * overflowing size, an index or enum value out of range, two arguments that
 * must agree and do not, an object in a state the call cannot start from, and
 * a struct its initialiser did not make. Each row builds what it needs, calls
 * once, and is its own test, named for the function and the class, so a
 * regression names the row.
 *
 * The setters and the queries that answer through out-parameters are here
 * too: until 2026-11 they returned nothing, so their rows could not be
 * written, and the SetterRefusals tests check what the rows cannot - that a
 * refusal leaves the object as it was, and that every value in range is taken.
 *
 * Until 2026-11 most of these returned GIMG_ERR_INTERNAL; some returned
 * GIMG_ERR_UNSUPPORTED or GIMG_ERR_FORMAT, and three answered with a result
 * that hid the mistake (an output stream that read as empty, or peeked as the
 * bytes past its end; an item added to a JPEG or WebP document that decoded
 * as the first item's picture).
 *
 * The sweeps at the end hold a weaker property over a wider population: no
 * save, operation or decode returns GIMG_ERR_INTERNAL for any raster format,
 * document shape or added item a caller can build.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <gtest/gtest.h>
#include <ostream>
#include <string>
#include <vector>

#include <ghoti.io/image/image.h>

#include "../../src/codec/codec_internal.h"

namespace {

const char * const kFormats[] = {
    "bmp", "gif", "ico", "jpeg", "png", "tiff", "webp"};

/** Owns whatever a row makes, and frees it when the row is done. */
struct Scratch {
  std::vector<GIMG_Raster *> rasters;
  std::vector<GIMG_Doc *> docs;
  std::vector<GIMG_Stream *> streams;
  std::vector<GIMG_Meta_Raw *> raws;
  std::vector<GIMG_Meta_Common *> commons;
  std::vector<std::vector<unsigned char>> buffers;
  ~Scratch() {
    for (GIMG_Raster * r : rasters) gimg_raster_destroy(r);
    for (GIMG_Doc * d : docs) gimg_doc_destroy(d);
    for (GIMG_Stream * s : streams) gimg_stream_destroy(s);
    for (GIMG_Meta_Raw * m : raws) gimg_meta_raw_destroy(m);
    for (GIMG_Meta_Common * m : commons) gimg_meta_common_destroy(m);
  }

  GIMG_Raster * Raster(const GIMG_Pixel_Format & f = GIMG_PIXEL_RGBA8,
      uint32_t w = 4, uint32_t h = 4) {
    GIMG_Raster * r = nullptr;
    if (gimg_raster_create(w, h, &f, GIMG_RASTER_OWNED, nullptr, 0, &r) !=
        GIMG_OK) {
      ADD_FAILURE() << "could not make the row's raster";
      return nullptr;
    }
    rasters.push_back(r);
    return r;
  }
  /** A document of one item holding a raster, built in memory. */
  GIMG_Doc * Doc(const GIMG_Pixel_Format & f = GIMG_PIXEL_RGBA8) {
    GIMG_Doc * d = nullptr;
    if (gimg_doc_from_raster(Raster(f), &d) != GIMG_OK) {
      ADD_FAILURE() << "could not make the row's document";
      return nullptr;
    }
    docs.push_back(d);
    return d;
  }
  /** A document with one item and no raster: nothing to save or decode. */
  GIMG_Doc * EmptyDoc() {
    GIMG_Doc * d = nullptr;
    if (gimg_doc_create(&d) != GIMG_OK) {
      ADD_FAILURE() << "could not make the row's document";
      return nullptr;
    }
    docs.push_back(d);
    return d;
  }
  /** A document @p format loaded from a file this library wrote, of
   * @p items items (frames or pages, for the formats that hold several). */
  GIMG_Doc * Loaded(const char * format, size_t items = 1u) {
    const GIMG_Pixel_Format & f =
        std::strcmp(format, "jpeg") == 0 ? GIMG_PIXEL_GRAY8 : GIMG_PIXEL_RGBA8;
    GIMG_Doc * src = Doc(f);
    if (items > 1u) {
      if (gimg_doc_set_item_count(src, items) != GIMG_OK) {
        ADD_FAILURE() << "could not grow the row's document";
        return nullptr;
      }
      for (size_t i = 1; i < items; i++) {
        GIMG_Raster * r = nullptr;
        if (gimg_raster_copy(gimg_item_raster(gimg_doc_item(src, 0)), &r) !=
            GIMG_OK) {
          ADD_FAILURE() << "could not copy the row's raster";
          return nullptr;
        }
        unsigned char * px = static_cast<unsigned char *>(gimg_raster_pixels(r));
        px[0] = static_cast<unsigned char>(40u * i); // frames that differ
        EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(src, i), r));
        EXPECT_EQ(GIMG_OK, gimg_item_set_role(gimg_doc_item(src, i),
            std::strcmp(format, "tiff") == 0 ? GIMG_ITEM_IMAGE : GIMG_ITEM_FRAME,
            0));
      }
      EXPECT_EQ(GIMG_OK, gimg_item_set_role(gimg_doc_item(src, 0),
          std::strcmp(format, "tiff") == 0 ? GIMG_ITEM_IMAGE : GIMG_ITEM_FRAME,
          0));
    }
    GIMG_Stream * out = Output();
    if (gimg_doc_save(src, out, format, nullptr, nullptr) != GIMG_OK) {
      ADD_FAILURE() << "could not write the row's " << format << " file";
      return nullptr;
    }
    const void * data = nullptr;
    size_t size = 0;
    EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &data, &size));
    buffers.emplace_back(static_cast<const unsigned char *>(data),
        static_cast<const unsigned char *>(data) + size);
    GIMG_Stream * in = Input(buffers.back().data(), buffers.back().size());
    GIMG_Doc * d = nullptr;
    if (gimg_doc_load(in, nullptr, nullptr, &d) != GIMG_OK) {
      ADD_FAILURE() << "could not load the row's " << format << " file";
      return nullptr;
    }
    if (gimg_doc_item_count(d) != items) {
      ADD_FAILURE() << "the row's " << format << " file loaded with "
                    << gimg_doc_item_count(d) << " items, not " << items;
    }
    docs.push_back(d);
    return d;
  }
  GIMG_Stream * Input(const void * data = "\x89PNG", size_t size = 4) {
    GIMG_Stream * s = nullptr;
    if (gimg_stream_create_memory(data, size, &s) != GIMG_OK) {
      ADD_FAILURE() << "could not make the row's stream";
      return nullptr;
    }
    streams.push_back(s);
    return s;
  }
  /** An output stream with bytes already written, and room past them. */
  GIMG_Stream * Output() {
    GIMG_Stream * s = nullptr;
    if (gimg_stream_create_memory_output(&s) != GIMG_OK) {
      ADD_FAILURE() << "could not make the row's stream";
      return nullptr;
    }
    streams.push_back(s);
    return s;
  }
  GIMG_Stream * WrittenOutput() {
    GIMG_Stream * s = Output();
    size_t n = 0;
    if (gimg_stream_write(s, "\x89PNG\r\n\x1a\n", 8, &n) != GIMG_OK) {
      ADD_FAILURE() << "could not write to the row's stream";
    }
    return s;
  }
  /** An input stream of the caller's whose every read fails. */
  GIMG_Stream * Failing() {
    GIMG_Stream_Callbacks cb = GIMG_STREAM_CALLBACKS_INIT;
    cb.read = [](void *, void *, size_t, size_t * n) {
      *n = 0;
      return GIMG_ERR_IO;
    };
    GIMG_Stream * s = nullptr;
    if (gimg_stream_create_callbacks(&cb, &s) != GIMG_OK) {
      ADD_FAILURE() << "could not make the row's stream";
      return nullptr;
    }
    streams.push_back(s);
    return s;
  }
  GIMG_Meta_Raw * Raw() {
    GIMG_Meta_Raw * m = nullptr;
    EXPECT_EQ(gimg_meta_raw_create(&m), GIMG_OK);
    raws.push_back(m);
    return m;
  }
  GIMG_Meta_Common * Common() {
    GIMG_Meta_Common * m = nullptr;
    EXPECT_EQ(gimg_meta_common_create(&m), GIMG_OK);
    commons.push_back(m);
    return m;
  }
};

/** A format built field by field, from a valid one. */
GIMG_Pixel_Format FormatWith(std::function<void(GIMG_Pixel_Format &)> edit,
    const GIMG_Pixel_Format & base = GIMG_PIXEL_RGBA8) {
  GIMG_Pixel_Format f = base;
  edit(f);
  return f;
}

/** Limits zeroed by hand rather than by their initialiser. */
const GIMG_Limits kBadLimits = {};
/** Limits from their initialiser with a byte set in `_reserved`: a field
 * this build does not have (GIMG_ERR_INVALID since 2026-11-30). */
GIMG_Limits ReservedLimits() {
  GIMG_Limits l = GIMG_LIMITS_INIT;
  l._reserved[sizeof l._reserved - 1u] = 1u;
  return l;
}
/** Limits that refuse any raster of more than one pixel. */
GIMG_Limits OnePixel() {
  GIMG_Limits l = GIMG_LIMITS_INIT;
  l.max_decoded_pixels = 1u;
  return l;
}

struct Row {
  const char * function;
  const char * argument;
  std::function<GIMG_Result(Scratch &)> call;
  GIMG_Result expected;
};

/** What gtest prints for a row, where it would otherwise print the row's
 * bytes: they include the struct's tail padding, which nothing writes, so
 * every run read uninitialised memory before a test began (Valgrind: 3,552
 * errors from the parameter registration alone). */
void PrintTo(const Row & r, std::ostream * os) {
  *os << r.function << " (" << r.argument << ")";
}

std::string RowName(const testing::TestParamInfo<Row> & info) {
  std::string n = std::string(info.param.function) + "__" + info.param.argument;
  for (char & c : n) {
    if (!std::isalnum(static_cast<unsigned char>(c))) {
      c = '_';
    }
  }
  return n;
}

constexpr GIMG_Result INVALID = GIMG_ERR_INVALID;
constexpr GIMG_Result UNSUPPORTED = GIMG_ERR_UNSUPPORTED;

GIMG_Raster * g_out = nullptr; // a sink for out-parameters
GIMG_Doc * g_doc = nullptr;
GIMG_Stream * g_stream = nullptr;
size_t g_n = 0;
unsigned char g_buf[16];

/** Destroys whatever a row's out-parameters received, should one succeed. */
struct SinkGuard {
  ~SinkGuard() {
    gimg_raster_destroy(g_out);
    g_out = nullptr;
    gimg_doc_destroy(g_doc);
    g_doc = nullptr;
    gimg_stream_destroy(g_stream);
    g_stream = nullptr;
  }
};

// The rows. Each lambda makes what it needs in its Scratch.
// clang-format off
std::vector<Row> Rows() {
  std::vector<Row> rows;
  auto add = [&](const char * f, const char * a,
                 std::function<GIMG_Result(Scratch &)> c,
                 GIMG_Result e = INVALID) { rows.push_back({f, a, c, e}); };

  // ---------------------------------------------------------------- streams
  add("stream_create_memory", "null_out", [](Scratch &) { return gimg_stream_create_memory("x", 1, nullptr); });
  add("stream_create_memory", "null_data_with_size", [](Scratch &) { return gimg_stream_create_memory(nullptr, 1, &g_stream); });
  add("stream_create_memory_with_allocator", "null_out", [](Scratch &) { return gimg_stream_create_memory_with_allocator(nullptr, "x", 1, nullptr); });
  add("stream_create_memory_no_seek", "null_out", [](Scratch &) { return gimg_stream_create_memory_no_seek("x", 1, nullptr); });
  add("stream_create_memory_no_seek", "null_data_with_size", [](Scratch &) { return gimg_stream_create_memory_no_seek(nullptr, 1, &g_stream); });
  add("stream_create_memory_no_seek_with_allocator", "null_data_with_size", [](Scratch &) { return gimg_stream_create_memory_no_seek_with_allocator(nullptr, nullptr, 1, &g_stream); });
  add("stream_create_memory_chunked", "null_out", [](Scratch &) { return gimg_stream_create_memory_chunked("x", 1, 1, nullptr); });
  add("stream_create_memory_chunked", "null_data_with_size", [](Scratch &) { return gimg_stream_create_memory_chunked(nullptr, 1, 1, &g_stream); });
  add("stream_create_memory_chunked_with_allocator", "null_out", [](Scratch &) { return gimg_stream_create_memory_chunked_with_allocator(nullptr, "x", 1, 1, nullptr); });
  add("stream_create_memory_no_seek_chunked", "null_out", [](Scratch &) { return gimg_stream_create_memory_no_seek_chunked("x", 1, 1, nullptr); });
  add("stream_create_memory_no_seek_chunked", "null_data_with_size", [](Scratch &) { return gimg_stream_create_memory_no_seek_chunked(nullptr, 1, 1, &g_stream); });
  add("stream_create_memory_no_seek_chunked_with_allocator", "null_out", [](Scratch &) { return gimg_stream_create_memory_no_seek_chunked_with_allocator(nullptr, "x", 1, 1, nullptr); });
  add("stream_create_memory_output", "null_out", [](Scratch &) { return gimg_stream_create_memory_output(nullptr); });
  add("stream_create_memory_output_with_allocator", "null_out", [](Scratch &) { return gimg_stream_create_memory_output_with_allocator(nullptr, nullptr); });
  add("stream_create_callbacks", "null_callbacks", [](Scratch &) { return gimg_stream_create_callbacks(nullptr, &g_stream); });
  add("stream_create_callbacks", "null_out", [](Scratch &) { GIMG_Stream_Callbacks cb = GIMG_STREAM_CALLBACKS_INIT; cb.read = [](void *, void *, size_t, size_t * n) { *n = 0; return GIMG_OK; }; return gimg_stream_create_callbacks(&cb, nullptr); });
  add("stream_create_callbacks", "not_initialised", [](Scratch &) { GIMG_Stream_Callbacks cb; std::memset(&cb, 0, sizeof cb); return gimg_stream_create_callbacks(&cb, &g_stream); });
  add("stream_create_callbacks", "neither_direction", [](Scratch &) { GIMG_Stream_Callbacks cb = GIMG_STREAM_CALLBACKS_INIT; return gimg_stream_create_callbacks(&cb, &g_stream); });
  add("stream_create_callbacks_with_allocator", "null_callbacks", [](Scratch &) { return gimg_stream_create_callbacks_with_allocator(nullptr, nullptr, &g_stream); });
  add("stream_read", "null_stream", [](Scratch &) { return gimg_stream_read(nullptr, g_buf, 1, &g_n); });
  add("stream_read", "null_buffer", [](Scratch & s) { return gimg_stream_read(s.Input(), nullptr, 1, &g_n); });
  add("stream_read", "null_out", [](Scratch & s) { return gimg_stream_read(s.Input(), g_buf, 1, nullptr); });
  add("stream_read", "output_stream", [](Scratch & s) { return gimg_stream_read(s.WrittenOutput(), g_buf, 1, &g_n); });
  add("stream_read_exact", "null_stream", [](Scratch &) { return gimg_stream_read_exact(nullptr, g_buf, 1); });
  add("stream_read_exact", "null_buffer", [](Scratch & s) { return gimg_stream_read_exact(s.Input(), nullptr, 1); });
  add("stream_read_exact", "output_stream", [](Scratch & s) { return gimg_stream_read_exact(s.WrittenOutput(), g_buf, 1); });
  add("stream_peek", "null_stream", [](Scratch &) { return gimg_stream_peek(nullptr, g_buf, 1, &g_n); });
  add("stream_peek", "null_buffer", [](Scratch & s) { return gimg_stream_peek(s.Input(), nullptr, 1, &g_n); });
  add("stream_peek", "null_out", [](Scratch & s) { return gimg_stream_peek(s.Input(), g_buf, 1, nullptr); });
  add("stream_peek", "output_stream", [](Scratch & s) { return gimg_stream_peek(s.WrittenOutput(), g_buf, 8, &g_n); });
  add("stream_skip", "null_stream", [](Scratch &) { return gimg_stream_skip(nullptr, 1, &g_n); });
  add("stream_skip", "null_out", [](Scratch & s) { return gimg_stream_skip(s.Input(), 1, nullptr); });
  add("stream_skip", "output_stream", [](Scratch & s) { return gimg_stream_skip(s.WrittenOutput(), 1, &g_n); });
  add("stream_seek", "null_stream", [](Scratch &) { return gimg_stream_seek(nullptr, 0); });
  add("stream_write", "null_stream", [](Scratch &) { return gimg_stream_write(nullptr, "x", 1, &g_n); });
  add("stream_write", "null_out", [](Scratch & s) { return gimg_stream_write(s.Output(), "x", 1, nullptr); });
  add("stream_write", "null_buffer_with_size", [](Scratch & s) { return gimg_stream_write(s.Output(), nullptr, 1, &g_n); });
  add("stream_write", "input_stream", [](Scratch & s) { return gimg_stream_write(s.Input(), "x", 1, &g_n); });
  add("stream_error", "null_stream", [](Scratch &) { return gimg_stream_error(nullptr); });

  // ---------------------------------------------------------------- rasters
  add("raster_create", "null_format", [](Scratch &) { return gimg_raster_create(4, 4, nullptr, GIMG_RASTER_OWNED, nullptr, 0, &g_out); });
  add("raster_create", "null_out", [](Scratch &) { return gimg_raster_create(4, 4, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0, nullptr); });
  add("raster_create", "zero_width", [](Scratch &) { return gimg_raster_create(0, 4, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0, &g_out); });
  add("raster_create", "zero_height", [](Scratch &) { return gimg_raster_create(4, 0, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0, &g_out); });
  add("raster_create", "ownership_out_of_range", [](Scratch &) { return gimg_raster_create(4, 4, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNERSHIP_COUNT, nullptr, 0, &g_out); });
  add("raster_create", "borrowed_null_buffer", [](Scratch &) { return gimg_raster_create(4, 4, &GIMG_PIXEL_RGBA8, GIMG_RASTER_BORROWED, nullptr, 0, &g_out); });
  add("raster_create", "stride_shorter_than_row", [](Scratch &) { static unsigned char b[64]; return gimg_raster_create(4, 4, &GIMG_PIXEL_RGBA8, GIMG_RASTER_BORROWED, b, 15, &g_out); });
  add("raster_create", "model_out_of_range", [](Scratch &) { const auto f = FormatWith([](GIMG_Pixel_Format & x) { x.channel_model = GIMG_CHANNEL_COUNT; }); return gimg_raster_create(4, 4, &f, GIMG_RASTER_OWNED, nullptr, 0, &g_out); });
  add("raster_create", "type_out_of_range", [](Scratch &) { const auto f = FormatWith([](GIMG_Pixel_Format & x) { x.channel_type = GIMG_CHANNEL_TYPE_COUNT; }); return gimg_raster_create(4, 4, &f, GIMG_RASTER_OWNED, nullptr, 0, &g_out); });
  add("raster_create", "layout_out_of_range", [](Scratch &) { const auto f = FormatWith([](GIMG_Pixel_Format & x) { x.layout = GIMG_LAYOUT_COUNT; }); return gimg_raster_create(4, 4, &f, GIMG_RASTER_OWNED, nullptr, 0, &g_out); });
  add("raster_create", "no_channels", [](Scratch &) { const auto f = FormatWith([](GIMG_Pixel_Format & x) { x.channel_model = GIMG_CHANNEL_UNKNOWN; x.channel_count = 0; x.alpha_form = 0; }); return gimg_raster_create(4, 4, &f, GIMG_RASTER_OWNED, nullptr, 0, &g_out); });
  add("raster_create", "count_model_disagree", [](Scratch &) { const auto f = FormatWith([](GIMG_Pixel_Format & x) { x.channel_model = GIMG_CHANNEL_CMYK; x.channel_count = 2; x.alpha_form = 0; }); return gimg_raster_create(4, 4, &f, GIMG_RASTER_OWNED, nullptr, 0, &g_out); });
  add("raster_create", "channels_of_no_bits", [](Scratch &) { const auto f = FormatWith([](GIMG_Pixel_Format & x) { std::memset(x.bits_per_channel, 0, sizeof x.bits_per_channel); }); return gimg_raster_create(4, 4, &f, GIMG_RASTER_OWNED, nullptr, 0, &g_out); });
  add("raster_create", "planar_with_wrong_count", [](Scratch &) { const auto f = FormatWith([](GIMG_Pixel_Format & x) { x.layout = GIMG_LAYOUT_PLANAR; x.channel_count = 3; }); return gimg_raster_create(4, 4, &f, GIMG_RASTER_OWNED, nullptr, 0, &g_out); });
  add("raster_create", "planar_well_formed", [](Scratch &) { const auto f = FormatWith([](GIMG_Pixel_Format & x) { x.layout = GIMG_LAYOUT_PLANAR; }); return gimg_raster_create(4, 4, &f, GIMG_RASTER_OWNED, nullptr, 0, &g_out); }, UNSUPPORTED);
  add("raster_create", "depth_not_stored", [](Scratch &) { const auto f = FormatWith([](GIMG_Pixel_Format & x) { x.bits_per_channel[0] = 4; }, GIMG_PIXEL_GRAY8); return gimg_raster_create(4, 4, &f, GIMG_RASTER_OWNED, nullptr, 0, &g_out); }, UNSUPPORTED);
  add("raster_create_with_allocator", "zero_width", [](Scratch &) { return gimg_raster_create_with_allocator(nullptr, 0, 4, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0, &g_out); });
  add("raster_create_with_limits", "limits_not_initialised", [](Scratch &) { return gimg_raster_create_with_limits(&kBadLimits, 4, 4, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0, &g_out); });
  add("raster_create_with_limits", "null_out_and_limits_not_initialised", [](Scratch &) { return gimg_raster_create_with_limits(&kBadLimits, 4, 4, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0, nullptr); });
  add("raster_create_with_limits", "unsupported_ahead_of_limits", [](Scratch &) { const auto f = FormatWith([](GIMG_Pixel_Format & x) { x.layout = GIMG_LAYOUT_PLANAR; }); return gimg_raster_create_with_limits(&kBadLimits, 4, 4, &f, GIMG_RASTER_OWNED, nullptr, 0, &g_out); }, UNSUPPORTED);
  add("raster_create_with_allocator_and_limits", "zero_height", [](Scratch &) { const GIMG_Limits l = OnePixel(); return gimg_raster_create_with_allocator_and_limits(nullptr, &l, 4, 0, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0, &g_out); });
  add("raster_set_color_info", "null_raster", [](Scratch &) { GCOL_Color_Info i; gcol_color_info_default(&i); return gimg_raster_set_color_info(nullptr, &i); });
  add("raster_set_color_info", "null_info", [](Scratch & s) { return gimg_raster_set_color_info(s.Raster(), nullptr); });
  add("raster_copy", "null_src", [](Scratch &) { return gimg_raster_copy(nullptr, &g_out); });
  add("raster_copy", "null_out", [](Scratch & s) { return gimg_raster_copy(s.Raster(), nullptr); });
  add("raster_copy_with_allocator", "null_src", [](Scratch &) { return gimg_raster_copy_with_allocator(nullptr, nullptr, &g_out); });
  add("raster_copy_with_limits", "null_src", [](Scratch &) { return gimg_raster_copy_with_limits(nullptr, nullptr, &g_out); });
  add("raster_copy_with_limits", "limits_not_initialised", [](Scratch & s) { return gimg_raster_copy_with_limits(&kBadLimits, s.Raster(), &g_out); });
  add("raster_copy_with_allocator_and_limits", "null_out", [](Scratch & s) { return gimg_raster_copy_with_allocator_and_limits(nullptr, nullptr, s.Raster(), nullptr); });
  add("pixel_format_multichannel", "null_out", [](Scratch &) { return gimg_pixel_format_multichannel(3, 8, nullptr); });
  add("pixel_format_multichannel", "no_channels", [](Scratch &) { GIMG_Pixel_Format f; return gimg_pixel_format_multichannel(0, 8, &f); });
  add("pixel_format_multichannel", "no_bits", [](Scratch &) { GIMG_Pixel_Format f; return gimg_pixel_format_multichannel(3, 0, &f); });
  add("pixel_format_multichannel", "depth_not_built", [](Scratch &) { GIMG_Pixel_Format f; return gimg_pixel_format_multichannel(3, 7, &f); }, UNSUPPORTED);

  // ---------------------------------------------------------------- documents
  add("doc_create", "null_out", [](Scratch &) { return gimg_doc_create(nullptr); });
  add("doc_create_with_allocator", "null_out", [](Scratch &) { return gimg_doc_create_with_allocator(nullptr, nullptr); });
  add("doc_set_item_count", "null_doc", [](Scratch &) { return gimg_doc_set_item_count(nullptr, 1); });
  add("doc_set_item_count", "zero_count", [](Scratch & s) { return gimg_doc_set_item_count(s.Doc(), 0); });
  add("doc_ensure_meta_raw", "null_doc", [](Scratch &) { GIMG_Meta_Raw * m = nullptr; return gimg_doc_ensure_meta_raw(nullptr, &m); });
  add("doc_ensure_meta_raw", "null_out", [](Scratch & s) { return gimg_doc_ensure_meta_raw(s.Doc(), nullptr); });
  add("doc_ensure_meta_common", "null_doc", [](Scratch &) { GIMG_Meta_Common * m = nullptr; return gimg_doc_ensure_meta_common(nullptr, &m); });
  add("doc_ensure_meta_common", "null_out", [](Scratch & s) { return gimg_doc_ensure_meta_common(s.Doc(), nullptr); });
  add("item_ensure_own_meta", "null_item", [](Scratch &) { return gimg_item_ensure_own_meta(nullptr, nullptr, nullptr); });
  add("doc_copy", "null_src", [](Scratch &) { return gimg_doc_copy(nullptr, &g_doc); });
  add("doc_copy", "null_out", [](Scratch & s) { return gimg_doc_copy(s.Doc(), nullptr); });
  add("doc_copy_with_allocator", "null_src", [](Scratch &) { return gimg_doc_copy_with_allocator(nullptr, nullptr, &g_doc); });
  add("doc_copy_with_limits", "null_src", [](Scratch &) { return gimg_doc_copy_with_limits(nullptr, nullptr, &g_doc); });
  add("doc_copy_with_limits", "limits_not_initialised", [](Scratch & s) { return gimg_doc_copy_with_limits(&kBadLimits, s.Doc(), &g_doc); });
  add("doc_copy_with_allocator_and_limits", "null_out", [](Scratch & s) { return gimg_doc_copy_with_allocator_and_limits(nullptr, nullptr, s.Doc(), nullptr); });
  add("doc_from_raster", "null_raster", [](Scratch &) { return gimg_doc_from_raster(nullptr, &g_doc); });
  add("doc_from_raster", "null_out", [](Scratch & s) { return gimg_doc_from_raster(s.Raster(), nullptr); });
  add("doc_from_raster_with_allocator", "null_raster", [](Scratch &) { return gimg_doc_from_raster_with_allocator(nullptr, nullptr, &g_doc); });
  add("doc_from_raster_with_limits", "null_raster", [](Scratch &) { return gimg_doc_from_raster_with_limits(nullptr, nullptr, &g_doc); });
  add("doc_from_raster_with_limits", "limits_not_initialised", [](Scratch & s) { return gimg_doc_from_raster_with_limits(&kBadLimits, s.Raster(), &g_doc); });
  add("doc_from_raster_with_allocator_and_limits", "null_out", [](Scratch & s) { return gimg_doc_from_raster_with_allocator_and_limits(nullptr, nullptr, s.Raster(), nullptr); });
  add("item_copy", "null_src", [](Scratch & s) { return gimg_item_copy(nullptr, gimg_doc_item(s.Doc(), 0)); });
  add("item_copy", "null_dst", [](Scratch & s) { return gimg_item_copy(gimg_doc_item(s.Doc(), 0), nullptr); });
  add("item_copy_with_limits", "null_src", [](Scratch & s) { return gimg_item_copy_with_limits(nullptr, gimg_doc_item(s.Doc(), 0), nullptr); });
  add("item_copy_with_limits", "limits_not_initialised", [](Scratch & s) { return gimg_item_copy_with_limits(gimg_doc_item(s.Doc(), 0), gimg_doc_item(s.Doc(), 0), &kBadLimits); });

  // ---------------------------------------------------------------- metadata
  add("meta_common_create", "null_out", [](Scratch &) { return gimg_meta_common_create(nullptr); });
  add("meta_common_create_with_allocator", "null_out", [](Scratch &) { return gimg_meta_common_create_with_allocator(nullptr, nullptr); });
  add("meta_common_set_description", "null_meta", [](Scratch &) { return gimg_meta_common_set_description(nullptr, "x"); });
  add("meta_common_copy", "null_out", [](Scratch & s) { return gimg_meta_common_copy(s.Common(), nullptr); });
  add("meta_common_copy_with_allocator", "null_out", [](Scratch & s) { return gimg_meta_common_copy_with_allocator(nullptr, s.Common(), nullptr); });
  add("meta_raw_create", "null_out", [](Scratch &) { return gimg_meta_raw_create(nullptr); });
  add("meta_raw_create_with_allocator", "null_out", [](Scratch &) { return gimg_meta_raw_create_with_allocator(nullptr, nullptr); });
  add("meta_raw_attach", "null_raw", [](Scratch &) { return gimg_meta_raw_attach(nullptr, "png", 1, "x", 1); });
  add("meta_raw_attach", "null_format_id", [](Scratch & s) { return gimg_meta_raw_attach(s.Raw(), nullptr, 1, "x", 1); });
  add("meta_raw_attach", "null_data_with_size", [](Scratch & s) { return gimg_meta_raw_attach(s.Raw(), "png", 1, nullptr, 4); });
  add("meta_raw_get", "null_raw", [](Scratch &) { size_t n = 0; return gimg_meta_raw_get(nullptr, "png", 1, nullptr, &n); });
  add("meta_raw_get", "null_format_id", [](Scratch & s) { size_t n = 0; return gimg_meta_raw_get(s.Raw(), nullptr, 1, nullptr, &n); });
  add("meta_raw_get", "null_size", [](Scratch & s) { return gimg_meta_raw_get(s.Raw(), "png", 1, nullptr, nullptr); });
  add("meta_raw_get_at", "null_raw", [](Scratch &) { size_t n = 0; return gimg_meta_raw_get_at(nullptr, "png", 1, 0, nullptr, &n); });
  add("meta_raw_get_at", "null_format_id", [](Scratch & s) { size_t n = 0; return gimg_meta_raw_get_at(s.Raw(), nullptr, 1, 0, nullptr, &n); });
  add("meta_raw_get_at", "null_size", [](Scratch & s) { return gimg_meta_raw_get_at(s.Raw(), "png", 1, 0, nullptr, nullptr); });
  add("meta_raw_remove", "null_raw", [](Scratch &) { return gimg_meta_raw_remove(nullptr, "png", 1); });
  add("meta_raw_remove", "null_format_id", [](Scratch & s) { return gimg_meta_raw_remove(s.Raw(), nullptr, 1); });
  add("meta_raw_copy", "null_out", [](Scratch & s) { return gimg_meta_raw_copy(s.Raw(), nullptr); });
  add("meta_raw_copy_with_allocator", "null_out", [](Scratch & s) { return gimg_meta_raw_copy_with_allocator(nullptr, s.Raw(), nullptr); });

  // ------------------------------------------------- setters and out-parameter queries
  // Void until 2026-11: each ignored these (the orientation setter stored
  // its value), so a caller's mistake was lost without a word.
  add("item_set_role", "null_item", [](Scratch &) { return gimg_item_set_role(nullptr, GIMG_ITEM_IMAGE, 0); });
  add("item_set_role", "role_out_of_range", [](Scratch & s) { return gimg_item_set_role(gimg_doc_item(s.Doc(), 0), GIMG_ITEM_ROLE_COUNT, 0); });
  add("item_set_role", "negative_role", [](Scratch & s) { return gimg_item_set_role(gimg_doc_item(s.Doc(), 0), (GIMG_Item_Role)-1, 0); });
  add("item_set_role", "subject_is_itself", [](Scratch & s) { GIMG_Doc * d = s.Doc(); if (gimg_doc_set_item_count(d, 2) != GIMG_OK) return GIMG_ERR_OOM; return gimg_item_set_role(gimg_doc_item(d, 1), GIMG_ITEM_THUMBNAIL, 1); });
  add("item_set_role", "subject_past_the_end", [](Scratch & s) { GIMG_Doc * d = s.Doc(); if (gimg_doc_set_item_count(d, 2) != GIMG_OK) return GIMG_ERR_OOM; return gimg_item_set_role(gimg_doc_item(d, 1), GIMG_ITEM_LEVEL, 2); });
  add("item_set_role", "subject_of_a_lone_item", [](Scratch & s) { return gimg_item_set_role(gimg_doc_item(s.Doc(), 0), GIMG_ITEM_ALTERNATE, 0); });
  add("item_set_dispose_op", "null_item", [](Scratch &) { return gimg_item_set_dispose_op(nullptr, GIMG_DISPOSE_NONE); });
  add("item_set_dispose_op", "op_out_of_range", [](Scratch & s) { return gimg_item_set_dispose_op(gimg_doc_item(s.Doc(), 0), GIMG_DISPOSE_OP_COUNT); });
  add("item_set_dispose_op", "negative_op", [](Scratch & s) { return gimg_item_set_dispose_op(gimg_doc_item(s.Doc(), 0), (GIMG_Dispose_Op)-1); });
  add("item_set_blend_op", "null_item", [](Scratch &) { return gimg_item_set_blend_op(nullptr, GIMG_BLEND_SOURCE); });
  add("item_set_blend_op", "op_out_of_range", [](Scratch & s) { return gimg_item_set_blend_op(gimg_doc_item(s.Doc(), 0), GIMG_BLEND_OP_COUNT); });
  add("item_set_frame_delay", "null_item", [](Scratch &) { return gimg_item_set_frame_delay(nullptr, 1, 10); });
  add("item_frame_delay", "null_item", [](Scratch &) { uint16_t n = 0, d = 0; return gimg_item_frame_delay(nullptr, &n, &d); });
  add("item_frame_delay", "null_num", [](Scratch & s) { uint16_t d = 0; return gimg_item_frame_delay(gimg_doc_item(s.Doc(), 0), nullptr, &d); });
  add("item_frame_delay", "null_den", [](Scratch & s) { uint16_t n = 0; return gimg_item_frame_delay(gimg_doc_item(s.Doc(), 0), &n, nullptr); });
  add("item_set_hotspot", "null_item", [](Scratch &) { return gimg_item_set_hotspot(nullptr, 1, 1); });
  add("item_hotspot", "null_item", [](Scratch &) { uint16_t x = 0, y = 0; return gimg_item_hotspot(nullptr, &x, &y); });
  add("item_hotspot", "null_x", [](Scratch & s) { uint16_t y = 0; return gimg_item_hotspot(gimg_doc_item(s.Doc(), 0), nullptr, &y); });
  add("item_hotspot", "null_y", [](Scratch & s) { uint16_t x = 0; return gimg_item_hotspot(gimg_doc_item(s.Doc(), 0), &x, nullptr); });
  add("item_set_raster", "null_item", [](Scratch & s) { return gimg_item_set_raster(nullptr, s.Raster()); });
  add("item_set_raster", "raster_another_item_holds", [](Scratch & s) { GIMG_Doc * d = s.Doc(); return gimg_item_set_raster(gimg_doc_item(s.EmptyDoc(), 0), gimg_item_raster(gimg_doc_item(d, 0))); });
  add("item_share_doc_meta", "null_item", [](Scratch &) { return gimg_item_share_doc_meta(nullptr); });
  add("doc_set_loop_count", "null_doc", [](Scratch &) { return gimg_doc_set_loop_count(nullptr, 1); });
  add("doc_clear_loop_count", "null_doc", [](Scratch &) { return gimg_doc_clear_loop_count(nullptr); });
  add("doc_set_background_color", "null_doc", [](Scratch &) { const uint8_t c[4] = {1, 2, 3, 4}; return gimg_doc_set_background_color(nullptr, c); });
  add("doc_set_background_color", "null_rgba", [](Scratch & s) { return gimg_doc_set_background_color(s.Doc(), nullptr); });
  add("doc_clear_background_color", "null_doc", [](Scratch &) { return gimg_doc_clear_background_color(nullptr); });
  add("doc_set_pixel_aspect_ratio", "null_doc", [](Scratch &) { return gimg_doc_set_pixel_aspect_ratio(nullptr, 1, 1); });
  add("doc_set_pixel_aspect_ratio", "zero_width_term", [](Scratch & s) { return gimg_doc_set_pixel_aspect_ratio(s.Doc(), 0, 1); });
  add("doc_set_pixel_aspect_ratio", "zero_height_term", [](Scratch & s) { return gimg_doc_set_pixel_aspect_ratio(s.Doc(), 1, 0); });
  add("doc_clear_pixel_aspect_ratio", "null_doc", [](Scratch &) { return gimg_doc_clear_pixel_aspect_ratio(nullptr); });
  add("meta_common_set_orientation", "null_meta", [](Scratch &) { return gimg_meta_common_set_orientation(nullptr, GIMG_ORIENTATION_NORMAL); });
  add("meta_common_set_orientation", "value_out_of_range", [](Scratch & s) { return gimg_meta_common_set_orientation(s.Common(), (GIMG_Orientation)9); });
  add("meta_common_set_orientation", "negative_value", [](Scratch & s) { return gimg_meta_common_set_orientation(s.Common(), (GIMG_Orientation)-1); });
  add("meta_common_set_dpi", "null_meta", [](Scratch &) { return gimg_meta_common_set_dpi(nullptr, 72, 72); });
  add("meta_common_dpi", "null_meta", [](Scratch &) { uint32_t x = 0, y = 0; return gimg_meta_common_dpi(nullptr, &x, &y); });
  add("meta_common_dpi", "null_x", [](Scratch & s) { uint32_t y = 0; return gimg_meta_common_dpi(s.Common(), nullptr, &y); });
  add("meta_common_dpi", "null_y", [](Scratch & s) { uint32_t x = 0; return gimg_meta_common_dpi(s.Common(), &x, nullptr); });
  add("stream_output_buffer", "null_stream", [](Scratch &) { const void * p = nullptr; return gimg_stream_output_buffer(nullptr, &p, &g_n); });
  add("stream_output_buffer", "null_data", [](Scratch & s) { return gimg_stream_output_buffer(s.WrittenOutput(), nullptr, &g_n); });
  add("stream_output_buffer", "null_size", [](Scratch & s) { const void * p = nullptr; return gimg_stream_output_buffer(s.WrittenOutput(), &p, nullptr); });
  add("stream_output_buffer", "input_stream", [](Scratch & s) { const void * p = nullptr; return gimg_stream_output_buffer(s.Input(), &p, &g_n); });
  add("stream_output_buffer", "callback_output_stream", [](Scratch & s) { GIMG_Stream_Callbacks cb = GIMG_STREAM_CALLBACKS_INIT; cb.write = [](void *, const void *, size_t n, size_t * w) { *w = n; return GIMG_OK; }; GIMG_Stream * st = nullptr; if (gimg_stream_create_callbacks(&cb, &st) != GIMG_OK) return GIMG_ERR_OOM; s.streams.push_back(st); const void * p = nullptr; return gimg_stream_output_buffer(st, &p, &g_n); });

  // ---------------------------------------------------------------- diagnostics
  add("diagnostics_append", "null_list", [](Scratch &) { return gimg_diagnostics_append(nullptr, "png", 0, 0, GIMG_DIAG_WARNING, nullptr); });
  add("diagnostics_append", "not_initialised", [](Scratch &) { GIMG_Diagnostics d; std::memset(&d, 0, sizeof d); return gimg_diagnostics_append(&d, "png", 0, 0, GIMG_DIAG_WARNING, nullptr); });
  add("diagnostics_append", "severity_out_of_range", [](Scratch &) { GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT; const GIMG_Result r = gimg_diagnostics_append(&d, "png", 0, 0, GIMG_DIAG_SEVERITY_COUNT, nullptr); gimg_diagnostics_destroy(&d); return r; });

  // ---------------------------------------------------------------- codecs
  add("codec_create_stub", "null_name", [](Scratch &) { GIMG_Codec * c = nullptr; return gimg_codec_create_stub(nullptr, nullptr, 0, &c); });
  add("codec_create_stub", "null_out", [](Scratch &) { return gimg_codec_create_stub("argerr-stub", nullptr, 0, nullptr); });
  add("codec_create_stub", "null_magic_with_length", [](Scratch &) { GIMG_Codec * c = nullptr; const GIMG_Result r = gimg_codec_create_stub("argerr-stub", nullptr, 4, &c); if (r == GIMG_OK) gimg_codec_discard(c); return r; });
  add("codec_create_stub_with_allocator", "null_name", [](Scratch &) { GIMG_Codec * c = nullptr; return gimg_codec_create_stub_with_allocator(nullptr, nullptr, nullptr, 0, &c); });
  add("codec_register", "null_codec", [](Scratch &) { return gimg_codec_register(nullptr); });
  add("codec_register", "name_already_registered", [](Scratch &) { GIMG_Codec * c = nullptr; if (gimg_codec_create_stub("png", nullptr, 0, &c) != GIMG_OK) return GIMG_ERR_OOM; const GIMG_Result r = gimg_codec_register(c); if (r != GIMG_OK) gimg_codec_discard(c); return r; });
  add("probe", "null_stream", [](Scratch &) { GIMG_Probe_Result p = {}; return gimg_probe(nullptr, &p); });
  add("probe", "null_result", [](Scratch & s) { return gimg_probe(s.Input(), nullptr); });
  add("probe", "output_stream", [](Scratch & s) { GIMG_Probe_Result p = {}; return gimg_probe(s.WrittenOutput(), &p); });
  // Not an argument error, and the code is not INVALID: a stream that fails
  // while it is probed is reported as failing (until 2026-11 it was "no
  // match", and a load from it said the format was unsupported).
  add("probe", "failing_stream", [](Scratch & s) { GIMG_Stream * f = s.Failing(); GIMG_Probe_Result p = {}; return gimg_probe(f, &p); }, GIMG_ERR_IO);
  add("doc_load", "failing_stream", [](Scratch & s) { return gimg_doc_load(s.Failing(), nullptr, nullptr, &g_doc); }, GIMG_ERR_IO);
  add("jpeg_tables_load", "null_stream", [](Scratch &) { GIMG_JPEG_Tables * t = nullptr; return gimg_jpeg_tables_load(nullptr, &t); });
  add("jpeg_tables_load", "null_out", [](Scratch & s) { return gimg_jpeg_tables_load(s.Input(), nullptr); });
  add("jpeg_tables_load", "output_stream", [](Scratch & s) { GIMG_JPEG_Tables * t = nullptr; const GIMG_Result r = gimg_jpeg_tables_load(s.WrittenOutput(), &t); gimg_jpeg_tables_destroy(t); return r; });
  add("doc_load", "null_stream", [](Scratch &) { return gimg_doc_load(nullptr, nullptr, nullptr, &g_doc); });
  add("doc_load", "null_out", [](Scratch & s) { return gimg_doc_load(s.Input(), nullptr, nullptr, nullptr); });
  add("doc_load", "output_stream", [](Scratch & s) { return gimg_doc_load(s.WrittenOutput(), nullptr, nullptr, &g_doc); });
  add("doc_load", "options_not_initialised", [](Scratch & s) { GIMG_Load_Options o; std::memset(&o, 0, sizeof o); return gimg_doc_load(s.Input(), &o, nullptr, &g_doc); });
  add("doc_load", "diagnostics_not_initialised", [](Scratch & s) { GIMG_Diagnostics d; std::memset(&d, 0, sizeof d); return gimg_doc_load(s.Input(), nullptr, &d, &g_doc); });
  add("doc_save", "null_doc", [](Scratch & s) { return gimg_doc_save(nullptr, s.Output(), "png", nullptr, nullptr); });
  add("doc_save", "null_stream", [](Scratch & s) { return gimg_doc_save(s.Doc(), nullptr, "png", nullptr, nullptr); });
  add("doc_save", "null_format", [](Scratch & s) { return gimg_doc_save(s.Doc(), s.Output(), nullptr, nullptr, nullptr); });
  add("doc_save", "options_not_initialised", [](Scratch & s) { GIMG_Save_Options o; std::memset(&o, 0, sizeof o); return gimg_doc_save(s.Doc(), s.Output(), "png", &o, nullptr); });
  add("doc_save", "report_not_initialised", [](Scratch & s) { GIMG_Save_Report r; std::memset(&r, 0, sizeof r); return gimg_doc_save(s.Doc(), s.Output(), "png", nullptr, &r); });
  add("doc_save", "unknown_format", [](Scratch & s) { return gimg_doc_save(s.Doc(), s.Output(), "argerr-none", nullptr, nullptr); }, UNSUPPORTED);
  add("item_decode", "null_item", [](Scratch &) { return gimg_item_decode(nullptr, nullptr, &g_out); });
  add("item_decode", "null_out", [](Scratch & s) { return gimg_item_decode(gimg_doc_item(s.Loaded("png"), 0), nullptr, nullptr); });
  add("item_decode", "built_in_memory", [](Scratch & s) { return gimg_item_decode(gimg_doc_item(s.EmptyDoc(), 0), nullptr, &g_out); });
  add("item_decode", "copied_document", [](Scratch & s) { GIMG_Doc * c = nullptr; if (gimg_doc_copy(s.Loaded("png"), &c) != GIMG_OK) return GIMG_ERR_OOM; s.docs.push_back(c); if (gimg_item_set_raster(gimg_doc_item(c, 0), nullptr) != GIMG_OK) return GIMG_ERR_INTERNAL; return gimg_item_decode(gimg_doc_item(c, 0), nullptr, &g_out); });
  add("item_decode", "options_not_initialised", [](Scratch & s) { GIMG_Decode_Options o; std::memset(&o, 0, sizeof o); return gimg_item_decode(gimg_doc_item(s.Loaded("png"), 0), &o, &g_out); });
  add("item_ensure_decoded", "null_item", [](Scratch &) { return gimg_item_ensure_decoded(nullptr, nullptr); });
  add("item_ensure_decoded", "built_in_memory", [](Scratch & s) { return gimg_item_ensure_decoded(gimg_doc_item(s.EmptyDoc(), 0), nullptr); });
  add("item_ensure_decoded", "option_out_of_range_with_raster", [](Scratch & s) { GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT; o.strict = 2; return gimg_item_ensure_decoded(gimg_doc_item(s.Doc(), 0), &o); });

  // ---------------------------------------------------------------- operations
  add("ops_apply_orientation", "null_raster", [](Scratch &) { return gimg_ops_apply_orientation(nullptr, GIMG_ORIENTATION_NORMAL); });
  add("ops_apply_orientation", "orientation_out_of_range", [](Scratch & s) { return gimg_ops_apply_orientation(s.Raster(), static_cast<GIMG_Orientation>(9)); });
  add("ops_apply_orientation", "orientation_negative", [](Scratch & s) { return gimg_ops_apply_orientation(s.Raster(), static_cast<GIMG_Orientation>(-1)); });
  add("ops_apply_orientation_with_limits", "orientation_out_of_range", [](Scratch & s) { const GIMG_Limits l = OnePixel(); return gimg_ops_apply_orientation_with_limits(s.Raster(), static_cast<GIMG_Orientation>(9), &l); });
  add("ops_apply_orientation_with_limits", "limits_not_initialised", [](Scratch & s) { return gimg_ops_apply_orientation_with_limits(s.Raster(), GIMG_ORIENTATION_FLIP_H, &kBadLimits); });
  add("ops_flip_horizontal", "null_raster", [](Scratch &) { return gimg_ops_flip_horizontal(nullptr); });
  add("ops_flip_vertical", "null_raster", [](Scratch &) { return gimg_ops_flip_vertical(nullptr); });
  add("ops_rotate_90_cw", "null_raster", [](Scratch &) { return gimg_ops_rotate_90_cw(nullptr); });
  add("ops_rotate_90_ccw", "null_raster", [](Scratch &) { return gimg_ops_rotate_90_ccw(nullptr); });
  add("ops_rotate_180", "null_raster", [](Scratch &) { return gimg_ops_rotate_180(nullptr); });
  add("ops_flip_horizontal_with_limits", "null_raster", [](Scratch &) { return gimg_ops_flip_horizontal_with_limits(nullptr, nullptr); });
  add("ops_flip_vertical_with_limits", "null_raster", [](Scratch &) { return gimg_ops_flip_vertical_with_limits(nullptr, nullptr); });
  add("ops_rotate_90_cw_with_limits", "null_raster", [](Scratch &) { return gimg_ops_rotate_90_cw_with_limits(nullptr, nullptr); });
  add("ops_rotate_90_ccw_with_limits", "null_raster", [](Scratch &) { return gimg_ops_rotate_90_ccw_with_limits(nullptr, nullptr); });
  add("ops_rotate_180_with_limits", "null_raster", [](Scratch &) { return gimg_ops_rotate_180_with_limits(nullptr, nullptr); });
  add("ops_composite", "null_dst", [](Scratch & s) { return gimg_ops_composite(nullptr, s.Raster(), 0, 0, GIMG_COMPOSITE_SOURCE); });
  add("ops_composite", "null_src", [](Scratch & s) { return gimg_ops_composite(s.Raster(), nullptr, 0, 0, GIMG_COMPOSITE_SOURCE); });
  add("ops_composite", "same_raster", [](Scratch & s) { GIMG_Raster * r = s.Raster(); return gimg_ops_composite(r, r, 1, 1, GIMG_COMPOSITE_SOURCE); });
  add("ops_composite", "op_out_of_range", [](Scratch & s) { return gimg_ops_composite(s.Raster(), s.Raster(), 0, 0, static_cast<GIMG_Composite_Op>(2)); });
  add("ops_composite", "formats_disagree", [](Scratch & s) { return gimg_ops_composite(s.Raster(), s.Raster(GIMG_PIXEL_RGBA16), 0, 0, GIMG_COMPOSITE_SOURCE); });
  add("ops_composite", "alpha_forms_disagree", [](Scratch & s) { GIMG_Raster * p = s.Raster(); if (gimg_alpha_premultiply(p) != GIMG_OK) return GIMG_ERR_OOM; return gimg_ops_composite(s.Raster(), p, 0, 0, GIMG_COMPOSITE_SOURCE); });
  add("ops_composite", "over_without_alpha", [](Scratch & s) { return gimg_ops_composite(s.Raster(GIMG_PIXEL_GRAY8), s.Raster(GIMG_PIXEL_GRAY8), 0, 0, GIMG_COMPOSITE_OVER); }, UNSUPPORTED);
  add("ops_resize", "null_src", [](Scratch &) { return gimg_ops_resize(nullptr, 2, 2, nullptr, &g_out); });
  add("ops_resize", "null_out", [](Scratch & s) { return gimg_ops_resize(s.Raster(), 2, 2, nullptr, nullptr); });
  add("ops_resize", "zero_width", [](Scratch & s) { return gimg_ops_resize(s.Raster(), 0, 2, nullptr, &g_out); });
  add("ops_resize", "zero_height", [](Scratch & s) { return gimg_ops_resize(s.Raster(), 2, 0, nullptr, &g_out); });
  add("ops_resize", "options_not_initialised", [](Scratch & s) { GIMG_Resize_Options o; std::memset(&o, 0, sizeof o); return gimg_ops_resize(s.Raster(), 2, 2, &o, &g_out); });
  add("ops_resize", "filter_out_of_range", [](Scratch & s) { GIMG_Resize_Options o = GIMG_RESIZE_OPTIONS_INIT; o.filter = GIMG_FILTER_COUNT; return gimg_ops_resize(s.Raster(), 2, 2, &o, &g_out); });
  add("ops_crop", "null_src", [](Scratch &) { return gimg_ops_crop(nullptr, 0, 0, 1, 1, &g_out); });
  add("ops_crop", "null_out", [](Scratch & s) { return gimg_ops_crop(s.Raster(), 0, 0, 1, 1, nullptr); });
  add("ops_crop", "zero_width", [](Scratch & s) { return gimg_ops_crop(s.Raster(), 0, 0, 0, 1, &g_out); });
  add("ops_crop", "zero_height", [](Scratch & s) { return gimg_ops_crop(s.Raster(), 0, 0, 1, 0, &g_out); });
  add("ops_crop", "wider_than_source", [](Scratch & s) { return gimg_ops_crop(s.Raster(), 0, 0, 5, 1, &g_out); });
  add("ops_crop", "x_past_edge", [](Scratch & s) { return gimg_ops_crop(s.Raster(), 4, 0, 1, 1, &g_out); });
  add("ops_crop", "y_past_edge", [](Scratch & s) { return gimg_ops_crop(s.Raster(), 0, 3, 1, 2, &g_out); });
  add("ops_crop", "x_plus_width_wraps", [](Scratch & s) { return gimg_ops_crop(s.Raster(), UINT32_MAX, 0, 2, 1, &g_out); });
  add("ops_crop_with_limits", "out_of_bounds_ahead_of_limits", [](Scratch & s) { const GIMG_Limits l = OnePixel(); return gimg_ops_crop_with_limits(s.Raster(), 0, 0, 5, 5, &g_out, &l); });
  add("ops_crop_with_limits", "limits_not_initialised", [](Scratch & s) { return gimg_ops_crop_with_limits(s.Raster(), 0, 0, 1, 1, &g_out, &kBadLimits); });
  add("ops_convert_pixel_format", "null_src", [](Scratch &) { return gimg_ops_convert_pixel_format(nullptr, &GIMG_PIXEL_RGBA8, &g_out); });
  add("ops_convert_pixel_format", "null_format", [](Scratch & s) { return gimg_ops_convert_pixel_format(s.Raster(), nullptr, &g_out); });
  add("ops_convert_pixel_format", "null_out", [](Scratch & s) { return gimg_ops_convert_pixel_format(s.Raster(), &GIMG_PIXEL_RGBA8, nullptr); });
  add("ops_convert_pixel_format", "target_describes_nothing", [](Scratch & s) { const auto f = FormatWith([](GIMG_Pixel_Format & x) { x.channel_count = 0; }); return gimg_ops_convert_pixel_format(s.Raster(), &f, &g_out); });
  add("ops_convert_pixel_format", "target_alpha_on_gray", [](Scratch & s) { const auto f = FormatWith([](GIMG_Pixel_Format & x) { x.alpha_form = GIMG_ALPHA_STRAIGHT; }, GIMG_PIXEL_GRAY8); return gimg_ops_convert_pixel_format(s.Raster(), &f, &g_out); });
  add("ops_convert_pixel_format", "pair_not_converted", [](Scratch & s) { return gimg_ops_convert_pixel_format(s.Raster(), &GIMG_PIXEL_GRAY8, &g_out); }, UNSUPPORTED);
  add("ops_convert_pixel_format_with_limits", "null_src", [](Scratch &) { return gimg_ops_convert_pixel_format_with_limits(nullptr, &GIMG_PIXEL_RGBA8, &g_out, nullptr); });
  add("ops_convert_bit_depth", "null_src", [](Scratch &) { return gimg_ops_convert_bit_depth(nullptr, 8, &g_out); });
  add("ops_convert_bit_depth", "null_out", [](Scratch & s) { return gimg_ops_convert_bit_depth(s.Raster(), 8, nullptr); });
  add("ops_convert_bit_depth", "zero_bits", [](Scratch & s) { return gimg_ops_convert_bit_depth(s.Raster(), 0, &g_out); });
  add("ops_convert_bit_depth", "depth_not_converted", [](Scratch & s) { return gimg_ops_convert_bit_depth(s.Raster(), 7, &g_out); }, UNSUPPORTED);
  add("ops_convert_bit_depth_with_limits", "null_src", [](Scratch &) { return gimg_ops_convert_bit_depth_with_limits(nullptr, 8, &g_out, nullptr); });
  add("alpha_premultiply", "null_raster", [](Scratch &) { return gimg_alpha_premultiply(nullptr); });
  add("alpha_unpremultiply", "null_raster", [](Scratch &) { return gimg_alpha_unpremultiply(nullptr); });
  add("ops_count_colors", "null_src", [](Scratch &) { size_t n = 0; return gimg_ops_count_colors(nullptr, 0, &n, nullptr); });
  add("ops_count_colors", "null_out", [](Scratch & s) { return gimg_ops_count_colors(s.Raster(), 0, nullptr, nullptr); });
  add("ops_count_colors_with_limits", "null_src", [](Scratch &) { size_t n = 0; return gimg_ops_count_colors_with_limits(nullptr, 0, &n, nullptr, nullptr); });
  add("ops_palette_from_raster", "null_src", [](Scratch &) { GIMG_Palette p; return gimg_ops_palette_from_raster(nullptr, 0, &p); });
  add("ops_palette_from_raster", "null_out", [](Scratch & s) { return gimg_ops_palette_from_raster(s.Raster(), 0, nullptr); });
  add("ops_palette_from_raster_with_limits", "null_src", [](Scratch &) { GIMG_Palette p; return gimg_ops_palette_from_raster_with_limits(nullptr, 0, &p, nullptr); });
  add("ops_palette_build", "null_array", [](Scratch &) { GIMG_Palette p; return gimg_ops_palette_build(nullptr, 1, nullptr, &p); });
  add("ops_palette_build", "zero_count", [](Scratch & s) { const GIMG_Raster * a[1] = {s.Raster()}; GIMG_Palette p; return gimg_ops_palette_build(a, 0, nullptr, &p); });
  add("ops_palette_build", "null_entry", [](Scratch & s) { const GIMG_Raster * a[2] = {s.Raster(), nullptr}; GIMG_Palette p; return gimg_ops_palette_build(a, 2, nullptr, &p); });
  add("ops_palette_build", "null_out", [](Scratch & s) { const GIMG_Raster * a[1] = {s.Raster()}; return gimg_ops_palette_build(a, 1, nullptr, nullptr); });
  add("ops_palette_build", "formats_disagree", [](Scratch & s) { const GIMG_Raster * a[2] = {s.Raster(), s.Raster(GIMG_PIXEL_GRAY8)}; GIMG_Palette p; return gimg_ops_palette_build(a, 2, nullptr, &p); });
  add("ops_palette_build", "format_not_reduced", [](Scratch & s) { const GIMG_Raster * a[2] = {s.Raster(), s.Raster(GIMG_PIXEL_RGBA16)}; GIMG_Palette p; return gimg_ops_palette_build(a, 2, nullptr, &p); }, UNSUPPORTED);
  add("ops_palette_build", "options_not_initialised", [](Scratch & s) { const GIMG_Raster * a[1] = {s.Raster()}; GIMG_Quantize_Options o; std::memset(&o, 0, sizeof o); GIMG_Palette p; return gimg_ops_palette_build(a, 1, &o, &p); });
  add("ops_palette_apply", "null_src", [](Scratch &) { GIMG_Palette p = {}; p.count = 1; return gimg_ops_palette_apply(nullptr, &p, GIMG_DITHER_NONE, &g_out); });
  add("ops_palette_apply", "null_palette", [](Scratch & s) { return gimg_ops_palette_apply(s.Raster(), nullptr, GIMG_DITHER_NONE, &g_out); });
  add("ops_palette_apply", "null_out", [](Scratch & s) { GIMG_Palette p = {}; p.count = 1; return gimg_ops_palette_apply(s.Raster(), &p, GIMG_DITHER_NONE, nullptr); });
  add("ops_palette_apply", "empty_palette", [](Scratch & s) { GIMG_Palette p = {}; return gimg_ops_palette_apply(s.Raster(), &p, GIMG_DITHER_NONE, &g_out); });
  add("ops_palette_apply", "dither_out_of_range", [](Scratch & s) { GIMG_Palette p = {}; p.count = 1; return gimg_ops_palette_apply(s.Raster(), &p, GIMG_DITHER_COUNT, &g_out); });
  add("ops_palette_apply_with_limits", "null_src", [](Scratch &) { GIMG_Palette p = {}; p.count = 1; return gimg_ops_palette_apply_with_limits(nullptr, &p, GIMG_DITHER_NONE, &g_out, nullptr); });
  add("ops_quantize", "null_src", [](Scratch &) { return gimg_ops_quantize(nullptr, nullptr, &g_out, nullptr); });
  add("ops_quantize", "null_out", [](Scratch & s) { return gimg_ops_quantize(s.Raster(), nullptr, nullptr, nullptr); });
  add("ops_quantize", "options_not_initialised", [](Scratch & s) { GIMG_Quantize_Options o; std::memset(&o, 0, sizeof o); return gimg_ops_quantize(s.Raster(), &o, &g_out, nullptr); });
  add("ops_transform_color", "null_src", [](Scratch &) { GIMG_Color_Transform_Options o; gimg_color_transform_options_init_srgb(&o, sizeof o); return gimg_ops_transform_color(nullptr, &o, &g_out); });
  add("ops_transform_color", "null_options", [](Scratch & s) { return gimg_ops_transform_color(s.Raster(), nullptr, &g_out); });
  add("ops_transform_color", "null_out", [](Scratch & s) { GIMG_Color_Transform_Options o; gimg_color_transform_options_init_srgb(&o, sizeof o); return gimg_ops_transform_color(s.Raster(), &o, nullptr); });
  add("ops_transform_color", "options_not_initialised", [](Scratch & s) { GIMG_Color_Transform_Options o; std::memset(&o, 0, sizeof o); return gimg_ops_transform_color(s.Raster(), &o, &g_out); });

  // ------------------------------------------- `_reserved` holding a byte
  // Every struct a caller fills, at the entry points that take it: the byte
  // is a field this build does not have. The library's own initialisers zero
  // it (StructReserved below); until 2026-11-30 it was not read.
  add("doc_load", "options_reserved_set", [](Scratch & s) { GIMG_Load_Options o = GIMG_LOAD_OPTIONS_INIT; o._reserved[0] = 1; return gimg_doc_load(s.Input(), &o, nullptr, &g_doc); });
  add("doc_load", "limits_reserved_set", [](Scratch & s) { const GIMG_Limits l = ReservedLimits(); GIMG_Load_Options o = GIMG_LOAD_OPTIONS_INIT; o.limits = &l; return gimg_doc_load(s.Input(), &o, nullptr, &g_doc); });
  add("item_decode", "options_reserved_set", [](Scratch & s) { GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT; o._reserved[sizeof o._reserved - 1u] = 1; return gimg_item_decode(gimg_doc_item(s.Loaded("png"), 0), &o, &g_out); });
  add("item_decode", "limits_reserved_set", [](Scratch & s) { const GIMG_Limits l = ReservedLimits(); GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT; o.limits = &l; return gimg_item_decode(gimg_doc_item(s.Loaded("png"), 0), &o, &g_out); });
  add("doc_save", "options_reserved_set", [](Scratch & s) { GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT; o._reserved[sizeof o._reserved - 1u] = 1; return gimg_doc_save(s.Doc(), s.Output(), "png", &o, nullptr); });
  add("doc_save", "limits_reserved_set", [](Scratch & s) { const GIMG_Limits l = ReservedLimits(); GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT; o.limits = &l; return gimg_doc_save(s.Doc(), s.Output(), "png", &o, nullptr); });
  add("raster_create", "format_reserved_set", [](Scratch &) { const auto f = FormatWith([](GIMG_Pixel_Format & x) { x._reserved[0] = 1; }); return gimg_raster_create(4, 4, &f, GIMG_RASTER_OWNED, nullptr, 0, &g_out); });
  add("raster_create_with_limits", "limits_reserved_set", [](Scratch &) { const GIMG_Limits l = ReservedLimits(); return gimg_raster_create_with_limits(&l, 4, 4, &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0, &g_out); });
  add("raster_copy_with_limits", "limits_reserved_set", [](Scratch & s) { const GIMG_Limits l = ReservedLimits(); return gimg_raster_copy_with_limits(&l, s.Raster(), &g_out); });
  add("doc_copy_with_limits", "limits_reserved_set", [](Scratch & s) { const GIMG_Limits l = ReservedLimits(); return gimg_doc_copy_with_limits(&l, s.Doc(), &g_doc); });
  add("doc_from_raster_with_limits", "limits_reserved_set", [](Scratch & s) { const GIMG_Limits l = ReservedLimits(); return gimg_doc_from_raster_with_limits(&l, s.Raster(), &g_doc); });
  add("item_copy_with_limits", "limits_reserved_set", [](Scratch & s) { const GIMG_Limits l = ReservedLimits(); return gimg_item_copy_with_limits(gimg_doc_item(s.Doc(), 0), gimg_doc_item(s.Doc(), 0), &l); });
  add("raster_set_color_info", "info_reserved_set", [](Scratch & s) { GCOL_Color_Info i; gcol_color_info_default(&i); i._reserved[2] = 1; return gimg_raster_set_color_info(s.Raster(), &i); });
  add("ops_apply_orientation_with_limits", "limits_reserved_set", [](Scratch & s) { const GIMG_Limits l = ReservedLimits(); return gimg_ops_apply_orientation_with_limits(s.Raster(), GIMG_ORIENTATION_FLIP_H, &l); });
  add("ops_flip_horizontal_with_limits", "limits_reserved_set", [](Scratch & s) { const GIMG_Limits l = ReservedLimits(); return gimg_ops_flip_horizontal_with_limits(s.Raster(), &l); });
  add("ops_rotate_90_cw_with_limits", "limits_reserved_set", [](Scratch & s) { const GIMG_Limits l = ReservedLimits(); return gimg_ops_rotate_90_cw_with_limits(s.Raster(), &l); });
  add("ops_crop_with_limits", "limits_reserved_set", [](Scratch & s) { const GIMG_Limits l = ReservedLimits(); return gimg_ops_crop_with_limits(s.Raster(), 0, 0, 1, 1, &g_out, &l); });
  add("ops_convert_pixel_format", "format_reserved_set", [](Scratch & s) { const auto f = FormatWith([](GIMG_Pixel_Format & x) { x._reserved[3] = 1; }); return gimg_ops_convert_pixel_format(s.Raster(), &f, &g_out); });
  add("ops_convert_pixel_format_with_limits", "limits_reserved_set", [](Scratch & s) { const GIMG_Limits l = ReservedLimits(); return gimg_ops_convert_pixel_format_with_limits(s.Raster(), &GIMG_PIXEL_RGBA8, &g_out, &l); });
  add("ops_convert_bit_depth_with_limits", "limits_reserved_set", [](Scratch & s) { const GIMG_Limits l = ReservedLimits(); return gimg_ops_convert_bit_depth_with_limits(s.Raster(), 16, &g_out, &l); });
  add("ops_count_colors_with_limits", "limits_reserved_set", [](Scratch & s) { const GIMG_Limits l = ReservedLimits(); size_t n = 0; bool exact = false; return gimg_ops_count_colors_with_limits(s.Raster(), 256, &n, &exact, &l); });
  add("ops_palette_from_raster_with_limits", "limits_reserved_set", [](Scratch & s) { const GIMG_Limits l = ReservedLimits(); GIMG_Palette p; return gimg_ops_palette_from_raster_with_limits(s.Raster(), 256, &p, &l); });
  add("ops_resize", "options_reserved_set", [](Scratch & s) { GIMG_Resize_Options o = GIMG_RESIZE_OPTIONS_INIT; o._reserved[0] = 1; return gimg_ops_resize(s.Raster(), 2, 2, &o, &g_out); });
  add("ops_resize", "limits_reserved_set", [](Scratch & s) { const GIMG_Limits l = ReservedLimits(); GIMG_Resize_Options o = GIMG_RESIZE_OPTIONS_INIT; o.limits = &l; return gimg_ops_resize(s.Raster(), 2, 2, &o, &g_out); });
  add("ops_palette_build", "options_reserved_set", [](Scratch & s) { const GIMG_Raster * a[1] = {s.Raster()}; GIMG_Quantize_Options o = GIMG_QUANTIZE_OPTIONS_INIT; o._reserved[5] = 1; GIMG_Palette p; return gimg_ops_palette_build(a, 1, &o, &p); });
  add("ops_quantize", "options_reserved_set", [](Scratch & s) { GIMG_Quantize_Options o = GIMG_QUANTIZE_OPTIONS_INIT; o._reserved[0] = 1; return gimg_ops_quantize(s.Raster(), &o, &g_out, nullptr); });
  add("ops_palette_apply", "palette_reserved_set", [](Scratch & s) { GIMG_Palette p = {}; p.count = 1; p._reserved[1] = 1; return gimg_ops_palette_apply(s.Raster(), &p, GIMG_DITHER_NONE, &g_out); });
  add("ops_palette_apply_with_limits", "limits_reserved_set", [](Scratch & s) { const GIMG_Limits l = ReservedLimits(); GIMG_Palette p = {}; p.count = 1; return gimg_ops_palette_apply_with_limits(s.Raster(), &p, GIMG_DITHER_NONE, &g_out, &l); });
  add("ops_transform_color", "options_reserved_set", [](Scratch & s) { GIMG_Color_Transform_Options o; gimg_color_transform_options_init_srgb(&o, sizeof o); o._reserved[4] = 1; return gimg_ops_transform_color(s.Raster(), &o, &g_out); });
  add("ops_transform_color", "dest_reserved_set", [](Scratch & s) { GIMG_Color_Transform_Options o; gimg_color_transform_options_init_srgb(&o, sizeof o); o.dest._reserved[0] = 1; return gimg_ops_transform_color(s.Raster(), &o, &g_out); });
  add("ops_transform_color", "limits_reserved_set", [](Scratch & s) { const GIMG_Limits l = ReservedLimits(); GIMG_Color_Transform_Options o; gimg_color_transform_options_init_srgb(&o, sizeof o); o.limits = &l; return gimg_ops_transform_color(s.Raster(), &o, &g_out); });
  return rows;
}
// clang-format on

/** Rows whose argument names vary with the format: stored for the run. */
std::vector<std::string> & FormatNames() {
  static std::vector<std::string> names;
  return names;
}

std::vector<Row> AllRows() {
  std::vector<Row> rows = Rows();
  std::vector<std::string> & names = FormatNames();
  names.clear();
  // Reserved so that the names' storage does not move as rows are added.
  names.reserve(3u * (sizeof kFormats / sizeof kFormats[0]) + 4u);
  for (const char * f : kFormats) {
    const std::string fmt = f;
    names.push_back("input_stream_" + fmt);
    rows.push_back({"doc_save", names.back().c_str(),
        [fmt](Scratch & s) {
          return gimg_doc_save(s.Doc(), s.Input(), fmt.c_str(), nullptr,
              nullptr);
        },
        INVALID});
    names.push_back("no_pixels_" + fmt);
    rows.push_back({"doc_save", names.back().c_str(),
        [fmt](Scratch & s) {
          return gimg_doc_save(s.EmptyDoc(), s.Output(), fmt.c_str(), nullptr,
              nullptr);
        },
        INVALID});
    names.push_back("added_item_" + fmt);
    rows.push_back({"item_decode", names.back().c_str(),
        [fmt](Scratch & s) {
          GIMG_Doc * d = s.Loaded(fmt.c_str());
          const size_t n = gimg_doc_item_count(d);
          if (gimg_doc_set_item_count(d, n + 1u) != GIMG_OK) {
            return GIMG_ERR_OOM;
          }
          return gimg_item_decode(gimg_doc_item(d, n), nullptr, &g_out);
        },
        INVALID});
  }
  // A document of two loaded items, shrunk to one and grown again: the second
  // item is a new, empty one, whatever the codec loaded at that index. The
  // formats that hold several pictures.
  for (const char * f : {"gif", "png", "tiff", "webp"}) {
    const std::string fmt = f;
    names.push_back("regrown_item_" + fmt);
    rows.push_back({"item_decode", names.back().c_str(),
        [fmt](Scratch & s) {
          GIMG_Doc * d = s.Loaded(fmt.c_str(), 2u);
          if (gimg_doc_set_item_count(d, 1u) != GIMG_OK ||
              gimg_doc_set_item_count(d, 2u) != GIMG_OK) {
            return GIMG_ERR_OOM;
          }
          return gimg_item_decode(gimg_doc_item(d, 1), nullptr, &g_out);
        },
        INVALID});
  }
  return rows;
}

class ArgumentErrors : public testing::TestWithParam<Row> {};

TEST_P(ArgumentErrors, ReturnsTheCodeTheContractGivesIt) {
  const Row & row = GetParam();
  SinkGuard sinks;
  Scratch scratch;
  const GIMG_Result r = row.call(scratch);
  EXPECT_EQ(r, row.expected) << "gimg_" << row.function << " with "
                             << row.argument << " returned "
                             << gimg_result_string(r) << ", not "
                             << gimg_result_string(row.expected);
  EXPECT_NE(r, GIMG_ERR_INTERNAL)
      << "GIMG_ERR_INTERNAL is never a caller's mistake";
}

INSTANTIATE_TEST_SUITE_P(EveryFunction, ArgumentErrors,
    testing::ValuesIn(AllRows()), RowName);

// ------------------------------------------------------ setters, past the code

// A refused setter leaves the object as it was, and one handed a value in
// range stores it: a refusal that stored anyway, or a setter that refused a
// value it should take, would each pass the rows above.
/** Every byte of @p r zero. */
template <size_t N> bool all_zero(const uint8_t (&r)[N]) {
  for (uint8_t b : r) {
    if (b != 0u) {
      return false;
    }
  }
  return true;
}

// The other half of the `_reserved` rows: what the library hands a caller to
// fill holds zero there, so a struct it made is never refused for it. The
// options' `*_INIT` macros and `*_default()` functions are held to zero past
// their header by test_struct_headers.cpp; these are the rest.
TEST(StructReserved, EveryInitialiserTheLibraryGivesZeroesIt) {
  {
    GIMG_Color_Transform_Options o;
    std::memset(&o, 0xA5, sizeof o);
    gimg_color_transform_options_init(&o, sizeof o);
    EXPECT_TRUE(all_zero(o._reserved));
    EXPECT_TRUE(all_zero(o.dest._reserved));
    std::memset(&o, 0xA5, sizeof o);
    gimg_color_transform_options_init_srgb(&o, sizeof o);
    EXPECT_TRUE(all_zero(o._reserved));
    EXPECT_TRUE(all_zero(o.dest._reserved));
  }
  {
    GCOL_Color_Info i;
    std::memset(&i, 0xA5, sizeof i);
    gcol_color_info_default(&i);
    EXPECT_TRUE(all_zero(i._reserved)) << "libs/color's default";
  }
  for (const GIMG_Pixel_Format * f : {&GIMG_PIXEL_RGBA8, &GIMG_PIXEL_RGBA16,
           &GIMG_PIXEL_GRAY8, &GIMG_PIXEL_GRAY16, &GIMG_PIXEL_GRAY12,
           &GIMG_PIXEL_RGBA12, &GIMG_PIXEL_CMYK8, &GIMG_PIXEL_CMYK12,
           &GIMG_PIXEL_CMYK16, &GIMG_PIXEL_RGBAF32, &GIMG_PIXEL_GRAYF32}) {
    EXPECT_TRUE(all_zero(f->_reserved));
  }
  for (uint8_t n : {1u, 2u, 4u, 9u}) {
    GIMG_Pixel_Format f;
    std::memset(&f, 0xA5, sizeof f);
    ASSERT_EQ(gimg_pixel_format_multichannel(n, 8, &f), GIMG_OK);
    EXPECT_TRUE(all_zero(f._reserved)) << (int)n << " channels";
  }
  {
    Scratch s;
    GIMG_Raster * r = s.Raster();
    GIMG_Palette p;
    std::memset(&p, 0xA5, sizeof p);
    ASSERT_EQ(gimg_ops_palette_from_raster(r, 256, &p), GIMG_OK);
    EXPECT_TRUE(all_zero(p._reserved)) << "palette_from_raster";
    GIMG_Raster * out = nullptr;
    EXPECT_EQ(gimg_ops_palette_apply(r, &p, GIMG_DITHER_NONE, &out), GIMG_OK)
        << "a palette the library made is taken back";
    gimg_raster_destroy(out);
    const GIMG_Raster * a[1] = {r};
    std::memset(&p, 0xA5, sizeof p);
    ASSERT_EQ(gimg_ops_palette_build(a, 1, nullptr, &p), GIMG_OK);
    EXPECT_TRUE(all_zero(p._reserved)) << "palette_build";
    GIMG_Raster * q = nullptr;
    std::memset(&p, 0xA5, sizeof p);
    ASSERT_EQ(gimg_ops_quantize(r, nullptr, &q, &p), GIMG_OK);
    EXPECT_TRUE(all_zero(p._reserved)) << "quantize";
    gimg_raster_destroy(q);
    // A raster's own format, which gimg_raster_format() hands back for a
    // caller to pass on, is one a conversion takes.
    EXPECT_TRUE(all_zero(gimg_raster_format(r)->_reserved));
    EXPECT_EQ(gimg_ops_convert_pixel_format(r, gimg_raster_format(r), &out),
        GIMG_OK);
    gimg_raster_destroy(out);
  }
}

TEST(SetterRefusals, LeaveTheObjectAsItWas) {
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(GIMG_OK, gimg_doc_create(&doc));
  ASSERT_EQ(GIMG_OK, gimg_doc_set_item_count(doc, 3));
  GIMG_Item * item = gimg_doc_item(doc, 2);
  ASSERT_EQ(GIMG_OK, gimg_item_set_dispose_op(item, GIMG_DISPOSE_PREVIOUS));
  ASSERT_EQ(GIMG_OK, gimg_item_set_blend_op(item, GIMG_BLEND_OVER));
  ASSERT_EQ(GIMG_OK, gimg_item_set_role(item, GIMG_ITEM_THUMBNAIL, 0));
  ASSERT_EQ(GIMG_OK, gimg_doc_set_pixel_aspect_ratio(doc, 2, 1));

  EXPECT_EQ(GIMG_ERR_INVALID,
      gimg_item_set_dispose_op(item, GIMG_DISPOSE_OP_COUNT));
  EXPECT_EQ(GIMG_DISPOSE_PREVIOUS, gimg_item_dispose_op(item));
  EXPECT_EQ(GIMG_ERR_INVALID, gimg_item_set_blend_op(item, GIMG_BLEND_OP_COUNT));
  EXPECT_EQ(GIMG_BLEND_OVER, gimg_item_blend_op(item));
  EXPECT_EQ(GIMG_ERR_INVALID,
      gimg_item_set_role(item, GIMG_ITEM_ROLE_COUNT, 0));
  EXPECT_EQ(GIMG_ERR_INVALID, gimg_item_set_role(item, GIMG_ITEM_LEVEL, 2));
  EXPECT_EQ(GIMG_ERR_INVALID, gimg_item_set_role(item, GIMG_ITEM_LEVEL, 3));
  EXPECT_EQ(GIMG_ITEM_THUMBNAIL, gimg_item_role(item));
  EXPECT_EQ(0u, gimg_item_role_subject(item));
  EXPECT_EQ(GIMG_ERR_INVALID, gimg_doc_set_pixel_aspect_ratio(doc, 0, 3));
  uint32_t num = 0, den = 0;
  EXPECT_EQ(1, gimg_doc_pixel_aspect_ratio(doc, &num, &den));
  EXPECT_EQ(2u, num);
  EXPECT_EQ(1u, den);

  GIMG_Meta_Common * meta = nullptr;
  ASSERT_EQ(GIMG_OK, gimg_doc_ensure_meta_common(doc, &meta));
  ASSERT_EQ(GIMG_OK,
      gimg_meta_common_set_orientation(meta, GIMG_ORIENTATION_ROTATE_180));
  EXPECT_EQ(GIMG_ERR_INVALID,
      gimg_meta_common_set_orientation(meta, (GIMG_Orientation)9));
  EXPECT_EQ(GIMG_ORIENTATION_ROTATE_180, gimg_meta_common_orientation(meta));

  // Out-parameters are not written when the call is refused.
  uint16_t a = 7, b = 7;
  EXPECT_EQ(GIMG_ERR_INVALID, gimg_item_frame_delay(nullptr, &a, &b));
  EXPECT_EQ(GIMG_ERR_INVALID, gimg_item_hotspot(nullptr, &a, &b));
  EXPECT_EQ(7u, a);
  EXPECT_EQ(7u, b);
  uint32_t x = 7, y = 7;
  EXPECT_EQ(GIMG_ERR_INVALID, gimg_meta_common_dpi(nullptr, &x, &y));
  EXPECT_EQ(7u, x);
  EXPECT_EQ(7u, y);
  gimg_doc_destroy(doc);
}

// The edges of every range are accepted, and each value set is read back.
TEST(SetterRefusals, TakeEveryValueTheirRangeHolds) {
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(GIMG_OK, gimg_doc_create(&doc));
  ASSERT_EQ(GIMG_OK, gimg_doc_set_item_count(doc, 2));
  GIMG_Item * item = gimg_doc_item(doc, 1);
  for (int op = 0; op < GIMG_DISPOSE_OP_COUNT; op++) {
    EXPECT_EQ(GIMG_OK, gimg_item_set_dispose_op(item, (GIMG_Dispose_Op)op));
    EXPECT_EQ(op, (int)gimg_item_dispose_op(item));
  }
  for (int op = 0; op < GIMG_BLEND_OP_COUNT; op++) {
    EXPECT_EQ(GIMG_OK, gimg_item_set_blend_op(item, (GIMG_Blend_Op)op));
    EXPECT_EQ(op, (int)gimg_item_blend_op(item));
  }
  for (int role = 0; role < GIMG_ITEM_ROLE_COUNT; role++) {
    // A subject that is not the item: ignored for an image and a frame.
    EXPECT_EQ(GIMG_OK, gimg_item_set_role(item, (GIMG_Item_Role)role, 0));
    EXPECT_EQ(role, (int)gimg_item_role(item));
    const bool of = role != GIMG_ITEM_IMAGE && role != GIMG_ITEM_FRAME;
    EXPECT_EQ(of ? 0u : 1u, gimg_item_role_subject(item));
  }
  // An image or a frame names no subject, so any number is fine there.
  EXPECT_EQ(GIMG_OK, gimg_item_set_role(item, GIMG_ITEM_FRAME, 99));
  EXPECT_EQ(1u, gimg_item_role_subject(item));
  GIMG_Meta_Common * meta = nullptr;
  ASSERT_EQ(GIMG_OK, gimg_doc_ensure_meta_common(doc, &meta));
  for (int o = GIMG_ORIENTATION_UNKNOWN; o <= GIMG_ORIENTATION_ROTATE_90_CCW;
       o++) {
    EXPECT_EQ(GIMG_OK, gimg_meta_common_set_orientation(meta, (GIMG_Orientation)o));
    EXPECT_EQ(o, (int)gimg_meta_common_orientation(meta));
  }
  // A density along one axis only is a file's to state, and is kept.
  EXPECT_EQ(GIMG_OK, gimg_meta_common_set_dpi(meta, 0, 300));
  uint32_t x = 1, y = 1;
  EXPECT_EQ(GIMG_OK, gimg_meta_common_dpi(meta, &x, &y));
  EXPECT_EQ(0u, x);
  EXPECT_EQ(300u, y);
  EXPECT_EQ(GIMG_OK, gimg_doc_set_pixel_aspect_ratio(doc, UINT32_MAX, 1));
  EXPECT_EQ(GIMG_OK, gimg_doc_clear_pixel_aspect_ratio(doc));
  EXPECT_EQ(0, gimg_doc_pixel_aspect_ratio(doc, nullptr, nullptr));
  EXPECT_EQ(GIMG_OK, gimg_item_set_frame_delay(item, UINT16_MAX, 0));
  uint16_t n = 1, d = 1;
  EXPECT_EQ(GIMG_OK, gimg_item_frame_delay(item, &n, &d));
  EXPECT_EQ(UINT16_MAX, n);
  EXPECT_EQ(0u, d);
  EXPECT_EQ(GIMG_OK, gimg_item_share_doc_meta(gimg_doc_item(doc, 0)));
  gimg_doc_destroy(doc);
}

// gimg_stream_output_buffer() answers a memory output stream with nothing
// written - which is what every refused stream used to look like - as OK.
TEST(SetterRefusals, AnEmptyOutputStreamIsNotAnError) {
  GIMG_Stream * out = nullptr;
  ASSERT_EQ(GIMG_OK, gimg_stream_create_memory_output(&out));
  const void * p = nullptr;
  size_t n = 99;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &p, &n));
  EXPECT_EQ(0u, n);
  gimg_stream_destroy(out);
}

/** An allocator that counts the blocks it has given out and not had back. */
struct Counting {
  GIMG_Allocator a{};
  long outstanding = 0;
  long frees = 0;
  Counting() {
    a.ctx = this;
    a.malloc_fn = [](void * c, size_t n) -> void * {
      static_cast<Counting *>(c)->outstanding++;
      return std::malloc(n ? n : 1u);
    };
    a.calloc_fn = [](void * c, size_t k, size_t n) -> void * {
      static_cast<Counting *>(c)->outstanding++;
      return std::calloc(k ? k : 1u, n ? n : 1u);
    };
    a.realloc_fn = [](void * c, void * p, size_t n) -> void * {
      if (!p) {
        static_cast<Counting *>(c)->outstanding++;
      }
      return std::realloc(p, n ? n : 1u);
    };
    a.free_fn = [](void * c, void * p) {
      if (p) {
        static_cast<Counting *>(c)->outstanding--;
        static_cast<Counting *>(c)->frees++;
      }
      std::free(p);
    };
  }
};

// An attached raster is its item's. Attaching it again, or destroying it, used
// to free it while the item still held it (a use after free, then a double
// free when the document went); attaching it to a second item did the same.
TEST(SetterRefusals, AnAttachedRasterIsTheItemsAlone) {
  Counting c;
  GIMG_Raster * r = nullptr;
  ASSERT_EQ(GIMG_OK, gimg_raster_create_with_allocator(&c.a, 4, 4,
      &GIMG_PIXEL_RGBA8, GIMG_RASTER_OWNED, nullptr, 0, &r));
  GIMG_Doc * one = nullptr;
  GIMG_Doc * two = nullptr;
  ASSERT_EQ(GIMG_OK, gimg_doc_create(&one));
  ASSERT_EQ(GIMG_OK, gimg_doc_create(&two));
  ASSERT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(one, 0), r));
  const long held = c.outstanding;

  EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(one, 0), r));
  // ASSERT: past a free, r is not memory the test may read.
  ASSERT_EQ(0, c.frees) << "attaching the raster an item holds freed it";
  EXPECT_EQ(r, gimg_item_raster(gimg_doc_item(one, 0)));

  gimg_raster_destroy(r);
  ASSERT_EQ(0, c.frees) << "destroying an attached raster freed it";

  // ASSERT: two items holding one raster would free it twice.
  ASSERT_EQ(GIMG_ERR_INVALID, gimg_item_set_raster(gimg_doc_item(two, 0), r));
  EXPECT_EQ(nullptr, gimg_item_raster(gimg_doc_item(two, 0)));
  EXPECT_EQ(held, c.outstanding);

  // Cleared, it is freed once, by the item.
  EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(one, 0), nullptr));
  EXPECT_EQ(0, c.outstanding);
  gimg_doc_destroy(two);
  gimg_doc_destroy(one);
  EXPECT_EQ(0, c.outstanding);
}

// What makes a raster an item's is the item holding it, not where it came
// from: a copy of an attached raster is the caller's to attach or destroy.
TEST(SetterRefusals, ACopyOfAnAttachedRasterIsTheCallers) {
  GIMG_Doc * doc = nullptr;
  ASSERT_EQ(GIMG_OK, gimg_doc_create(&doc));
  GIMG_Raster * r = nullptr;
  ASSERT_EQ(GIMG_OK, gimg_raster_create(2, 2, &GIMG_PIXEL_GRAY8,
      GIMG_RASTER_OWNED, nullptr, 0, &r));
  ASSERT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, 0), r));
  GIMG_Raster * copy = nullptr;
  ASSERT_EQ(GIMG_OK, gimg_raster_copy(r, &copy));
  GIMG_Doc * other = nullptr;
  ASSERT_EQ(GIMG_OK, gimg_doc_create(&other));
  EXPECT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(other, 0), copy));
  gimg_doc_destroy(other);
  gimg_doc_destroy(doc);
}

// ------------------------------------------------------------------- sweeps

/** Every raster format a caller can build, the built-ins and odd ones. */
std::vector<GIMG_Pixel_Format> FormatZoo() {
  std::vector<GIMG_Pixel_Format> z = {GIMG_PIXEL_RGBA8, GIMG_PIXEL_RGBA16,
      GIMG_PIXEL_GRAY8, GIMG_PIXEL_GRAY16, GIMG_PIXEL_GRAY12, GIMG_PIXEL_RGBA12,
      GIMG_PIXEL_CMYK8, GIMG_PIXEL_CMYK12, GIMG_PIXEL_CMYK16,
      GIMG_PIXEL_RGBAF32, GIMG_PIXEL_GRAYF32};
  GIMG_Pixel_Format f;
  for (uint8_t n : {2, 3, 5, 9}) {
    for (uint8_t b : {8, 16}) {
      EXPECT_EQ(gimg_pixel_format_multichannel(n, b, &f), GIMG_OK);
      z.push_back(f);
    }
  }
  auto three = [](GIMG_Channel_Model m) {
    return FormatWith([m](GIMG_Pixel_Format & x) {
      x.channel_model = m;
      x.channel_count = 3;
      x.alpha_form = GIMG_ALPHA_NONE;
      x.bits_per_channel[3] = 0;
    });
  };
  z.push_back(FormatWith(
      [](GIMG_Pixel_Format & x) { x.alpha_form = GIMG_ALPHA_PREMULTIPLIED; }));
  z.push_back(three(GIMG_CHANNEL_RGB));
  z.push_back(three(GIMG_CHANNEL_YCBCR));
  z.push_back(three(GIMG_CHANNEL_LAB));
  z.push_back(FormatWith(
      [](GIMG_Pixel_Format & x) { x.channel_model = GIMG_CHANNEL_INDEXED; },
      GIMG_PIXEL_GRAY8));
  z.push_back(FormatWith(
      [](GIMG_Pixel_Format & x) { x.channel_type = GIMG_CHANNEL_UINT; }));
  z.push_back(FormatWith(
      [](GIMG_Pixel_Format & x) { x.channel_type = GIMG_CHANNEL_SINT; },
      GIMG_PIXEL_GRAY16));
  z.push_back(FormatWith(
      [](GIMG_Pixel_Format & x) { x.channel_type = GIMG_CHANNEL_SNORM; },
      GIMG_PIXEL_RGBA16));
  return z;
}

TEST(ArgumentErrorSweeps, NoSaveOfAnyRasterFormatIsInternal) {
  const std::vector<GIMG_Pixel_Format> zoo = FormatZoo();
  size_t calls = 0;
  for (size_t i = 0; i < zoo.size(); i++) {
    Scratch s;
    GIMG_Doc * d = s.Doc(zoo[i]);
    ASSERT_NE(d, nullptr) << "format " << i;
    for (const char * f : kFormats) {
      const GIMG_Result r = gimg_doc_save(d, s.Output(), f, nullptr, nullptr);
      EXPECT_NE(r, GIMG_ERR_INTERNAL) << f << ", format " << i;
      calls++;
    }
  }
  EXPECT_EQ(calls, zoo.size() * 7u);
}

TEST(ArgumentErrorSweeps, NoSaveOfADocumentWithEmptyOrOddItemsIsInternal) {
  size_t calls = 0;
  for (const char * f : kFormats) {
    for (int role = 0; role < GIMG_ITEM_ROLE_COUNT; role++) {
      for (int filled = 0; filled < 2; filled++) {
        Scratch s;
        GIMG_Doc * d = s.Doc();
        ASSERT_EQ(gimg_doc_set_item_count(d, 3), GIMG_OK);
        for (size_t i = 1; i < 3; i++) {
          GIMG_Item * item = gimg_doc_item(d, i);
          ASSERT_EQ(GIMG_OK,
              gimg_item_set_role(item, static_cast<GIMG_Item_Role>(role), 0));
          if (filled) {
            GIMG_Raster * r = nullptr;
            ASSERT_EQ(gimg_raster_create(i == 1 ? 9 : 2, i == 1 ? 9 : 2,
                          i == 1 ? &GIMG_PIXEL_RGBA8 : &GIMG_PIXEL_GRAY8,
                          GIMG_RASTER_OWNED, nullptr, 0, &r),
                GIMG_OK);
            ASSERT_EQ(GIMG_OK, gimg_item_set_raster(item, r));
          }
        }
        const GIMG_Result r = gimg_doc_save(d, s.Output(), f, nullptr, nullptr);
        EXPECT_NE(r, GIMG_ERR_INTERNAL)
            << f << ", role " << role << (filled ? ", odd rasters" : ", empty");
        calls++;
      }
    }
  }
  EXPECT_EQ(calls, 7u * GIMG_ITEM_ROLE_COUNT * 2u);
}

TEST(ArgumentErrorSweeps, AnItemAddedToALoadedDocumentIsInvalidToDecodeAndSave) {
  size_t calls = 0;
  for (const char * f : kFormats) {
    Scratch s;
    GIMG_Doc * d = s.Loaded(f);
    ASSERT_NE(d, nullptr) << f;
    const size_t n = gimg_doc_item_count(d);
    ASSERT_EQ(gimg_doc_set_item_count(d, n + 2u), GIMG_OK);
    for (size_t i = 0; i < n + 2u; i++) {
      GIMG_Raster * out = nullptr;
      const GIMG_Result r = gimg_item_decode(gimg_doc_item(d, i), nullptr, &out);
      gimg_raster_destroy(out);
      EXPECT_EQ(r, i < n ? GIMG_OK : GIMG_ERR_INVALID)
          << f << " item " << i << " of " << n << " loaded";
      calls++;
    }
    for (const char * to : kFormats) {
      const GIMG_Result r = gimg_doc_save(d, s.Output(), to, nullptr, nullptr);
      EXPECT_NE(r, GIMG_ERR_INTERNAL) << f << " grown, saved as " << to;
      calls++;
    }
  }
  EXPECT_GE(calls, 7u * (3u + 7u));
}

TEST(ArgumentErrorSweeps, NoOperationOnAnyRasterFormatIsInternal) {
  const std::vector<GIMG_Pixel_Format> zoo = FormatZoo();
  size_t calls = 0;
  auto check = [&](GIMG_Result r, const char * what, size_t i) {
    EXPECT_NE(r, GIMG_ERR_INTERNAL) << what << ", format " << i;
    calls++;
  };
  for (size_t i = 0; i < zoo.size(); i++) {
    Scratch s;
    GIMG_Raster * r = s.Raster(zoo[i], 5, 3);
    ASSERT_NE(r, nullptr);
    GIMG_Raster * o = nullptr;
    check(gimg_ops_resize(r, 2, 2, nullptr, &o), "resize", i);
    gimg_raster_destroy(o);
    check(gimg_ops_crop(r, 1, 1, 2, 2, &o), "crop", i);
    gimg_raster_destroy(o);
    for (uint8_t b : {0, 7, 8, 12, 16, 32}) {
      check(gimg_ops_convert_bit_depth(r, b, &o), "bit depth", i);
      gimg_raster_destroy(o);
    }
    for (size_t j = 0; j < zoo.size(); j++) {
      check(gimg_ops_convert_pixel_format(r, &zoo[j], &o), "convert", i);
      gimg_raster_destroy(o);
    }
    check(gimg_ops_quantize(r, nullptr, &o, nullptr), "quantize", i);
    gimg_raster_destroy(o);
    size_t count = 0;
    check(gimg_ops_count_colors(r, 0, &count, nullptr), "count", i);
    GIMG_Palette p;
    check(gimg_ops_palette_from_raster(r, 0, &p), "palette", i);
    GIMG_Color_Transform_Options ct;
    gimg_color_transform_options_init_srgb(&ct, sizeof ct);
    check(gimg_ops_transform_color(r, &ct, &o), "transform", i);
    gimg_raster_destroy(o);
    for (int orient = 0; orient <= 10; orient++) {
      GIMG_Raster * c = nullptr;
      ASSERT_EQ(gimg_raster_copy(r, &c), GIMG_OK);
      check(gimg_ops_apply_orientation(c, static_cast<GIMG_Orientation>(orient)),
          "orientation", i);
      gimg_raster_destroy(c);
    }
    for (size_t j = 0; j < zoo.size(); j++) {
      GIMG_Raster * src = s.Raster(zoo[j], 2, 2);
      for (int op = 0; op < 3; op++) {
        check(gimg_ops_composite(r, src, 1, 1, static_cast<GIMG_Composite_Op>(op)),
            "composite", i);
      }
    }
    GIMG_Raster * c = nullptr;
    ASSERT_EQ(gimg_raster_copy(r, &c), GIMG_OK);
    check(gimg_alpha_premultiply(c), "premultiply", i);
    check(gimg_alpha_unpremultiply(c), "unpremultiply", i);
    gimg_raster_destroy(c);
  }
  EXPECT_GT(calls, zoo.size() * zoo.size());
}

} // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
