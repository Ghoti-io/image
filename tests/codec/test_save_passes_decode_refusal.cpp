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
 * A writer that has to decode an item to save it passes a genuine refusal of
 * that decode through as what it is.
 *
 * BMP, PNG and TIFF decode an item with no raster before writing it. Until
 * 2026-11 they turned every GIMG_ERR_UNSUPPORTED from that decode into
 * GIMG_ERR_FORMAT, which says the input is not the format at all; they now
 * return the decode's own answer. No fixture reached that path, because every
 * codec here refuses what it does not read at load, and a document that loads
 * but does not decode is rare. An icon is one: its directory is read at load
 * and each entry's bitmap only at decode, where an RLE8 bitmap, which icons do
 * not carry, is refused with GIMG_ERR_UNSUPPORTED.
 *
 * The fixture is built here, twice: with BI_RGB, as a control that loads,
 * decodes and saves through every one of the three writers, and with the one
 * field changed to BI_RLE8. The sink records every write, so "refused" means
 * nothing was written, not an empty file.
 */

#include <cstdint>
#include <cstring>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

void le16(Bytes & b, size_t at, uint32_t v) {
  b[at] = (uint8_t)v;
  b[at + 1] = (uint8_t)(v >> 8);
}

void le32(Bytes & b, size_t at, uint32_t v) {
  for (int i = 0; i < 4; i++) {
    b[at + (size_t)i] = (uint8_t)(v >> (8 * i));
  }
}

/**
 * A one-entry icon of one 8-bit pixel: ICONDIR, one ICONDIRENTRY, then a
 * BITMAPINFOHEADER of twice the height (XOR and AND masks), a one-colour
 * palette, the XOR row and the AND row, each padded to four bytes.
 */
Bytes icon(uint32_t compression) {
  const uint32_t payload = 40u + 4u + 4u + 4u;
  Bytes f(6u + 16u + payload, 0u);
  le16(f, 2, 1);  // type: icon
  le16(f, 4, 1);  // one entry
  f[6] = 1;       // width
  f[7] = 1;       // height
  f[8] = 1;       // colours
  le16(f, 10, 1); // planes
  le16(f, 12, 8); // bit count
  le32(f, 14, payload);
  le32(f, 18, 22u);
  const size_t h = 22u;
  le32(f, h, 40u);      // header size
  le32(f, h + 4, 1u);   // width
  le32(f, h + 8, 2u);   // height: XOR and AND
  le16(f, h + 12, 1u);  // planes
  le16(f, h + 14, 8u);  // bit count
  le32(f, h + 16, compression);
  le32(f, h + 20, 8u);  // image size: the two rows
  le32(f, h + 32, 1u);  // colours used
  f[h + 40] = 0x30;     // palette entry 0: B, G, R, reserved
  f[h + 41] = 0x60;
  f[h + 42] = 0x90;
  return f; // XOR row: index 0; AND row: opaque.
}

struct Recorder {
  size_t calls = 0;
};

GIMG_Result record_write(
    void * ctx, const void *, size_t size, size_t * out_written) {
  static_cast<Recorder *>(ctx)->calls++;
  *out_written = size;
  return GIMG_OK;
}

struct Outcome {
  GIMG_Result load = GIMG_ERR_INTERNAL;
  GIMG_Result decode = GIMG_ERR_INTERNAL;
  GIMG_Result save = GIMG_ERR_INTERNAL;
  size_t writes = 0;
};

Outcome load_decode_save(const Bytes & file, const char * format) {
  Outcome o;
  GIMG_Stream * in = nullptr;
  if (gimg_stream_create_memory(file.data(), file.size(), &in) != GIMG_OK) {
    return o;
  }
  GIMG_Doc * doc = nullptr;
  o.load = gimg_doc_load(in, nullptr, nullptr, &doc);
  if (o.load == GIMG_OK) {
    // The decode on a document of its own, so the save's document still has
    // no raster on its item and the writer has to decode for itself.
    GIMG_Doc * probe = nullptr;
    GIMG_Stream * again = nullptr;
    if (gimg_stream_create_memory(file.data(), file.size(), &again) ==
            GIMG_OK &&
        gimg_doc_load(again, nullptr, nullptr, &probe) == GIMG_OK) {
      GIMG_Raster * r = nullptr;
      o.decode = gimg_item_decode(gimg_doc_item(probe, 0), nullptr, &r);
      gimg_raster_destroy(r);
    }
    gimg_doc_destroy(probe);
    gimg_stream_destroy(again);

    Recorder rec;
    GIMG_Stream_Callbacks cb = GIMG_STREAM_CALLBACKS_INIT;
    cb.write = record_write;
    cb.ctx = &rec;
    GIMG_Stream * out = nullptr;
    if (gimg_stream_create_callbacks(&cb, &out) == GIMG_OK) {
      o.save = gimg_doc_save(doc, out, format, nullptr, nullptr);
      gimg_stream_destroy(out);
    }
    o.writes = rec.calls;
  }
  gimg_doc_destroy(doc);
  gimg_stream_destroy(in);
  return o;
}

} // namespace

TEST(SavePassesDecodeRefusal, AnIconWhoseBitmapIsRefusedAtDecode) {
  for (const char * format : {"tiff", "png", "bmp"}) {
    SCOPED_TRACE(format);
    const Outcome control = load_decode_save(icon(0u), format); // BI_RGB
    ASSERT_EQ(control.load, GIMG_OK);
    ASSERT_EQ(control.decode, GIMG_OK);
    ASSERT_EQ(control.save, GIMG_OK) << gimg_result_string(control.save);
    EXPECT_GT(control.writes, 0u);

    const Outcome rle = load_decode_save(icon(1u), format); // BI_RLE8
    ASSERT_EQ(rle.load, GIMG_OK) << "the directory is all a load reads";
    ASSERT_EQ(rle.decode, GIMG_ERR_UNSUPPORTED);
    EXPECT_EQ(rle.save, GIMG_ERR_UNSUPPORTED)
        << "the decode's answer, not " << gimg_result_string(rle.save);
    EXPECT_EQ(rle.writes, 0u) << "a refused save writes nothing";
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
