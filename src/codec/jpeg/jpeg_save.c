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
 * JPEG save: baseline encode (DCT, quantization, zigzag, Huffman); emit SOI,
 * DQT, DHT, SOF0, SOS, EOI. Supports grayscale and YCbCr 4:4:4. Synthetic
 * document support: when doc was not loaded by a codec, pixel data from
 * gimg_item_raster(item) only.
 */

#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/ops.h>
#include <ghoti.io/image/stream.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../container/doc_internal.h"
#include "../../core/alloc_internal.h"
#include "../../core/color_save_internal.h"
#include "../../core/resolution_internal.h"
#include "../../core/safe_math_internal.h"
#include "../../meta/exif_internal.h"
#include "../../meta/md5_internal.h"
#include "../../meta/meta_internal.h"
#include "../../meta/meta_loss.h"
#include "../../meta/xmp_internal.h"
#include "../../raster/raster_internal.h"
#include "../codec_internal.h"
#include "jpeg_debug_internal.h"
#include "jpeg_huffman_tables_internal.h"
#include "jpeg_internal.h"
#include "jpeg_quant_tables_internal.h"
#include "../../core/result_internal.h"

/** Default quality when not specified (1..100). */
#define GIMG_JPEG_DEFAULT_QUALITY 85u

/** Quality 0..100 -> scale percentage (IJG curve). Q 50 -> 100; Q<50 -> 5000/Q;
 * Q>=50 -> 200-2*Q. */
static unsigned int gimg_jpeg_quality_to_scale(unsigned quality) {
  if (quality <= 0) {
    quality = 1;
  }
  if (quality > 100) {
    quality = 100;
  }
  if (quality < 50) {
    return (unsigned int)(5000 / quality);
  }
  return (unsigned int)(200 - quality * 2);
}

void gimg_jpeg_default_quant_scaled(
    unsigned quality, uint16_t * quant_luma, uint16_t * quant_chroma) {
  unsigned int scale = gimg_jpeg_quality_to_scale(quality);
  for (int i = 0; i < 64; i++) {
    unsigned long t =
        (unsigned long)gimg_jpeg_std_luminance_quant[i] * scale + 50UL;
    t /= 100UL;
    if (t <= 0UL)
      t = 1UL;
    if (t > 255UL)
      t = 255UL;
    quant_luma[i] = (uint16_t)t;
  }
  for (int i = 0; i < 64; i++) {
    unsigned long t =
        (unsigned long)gimg_jpeg_std_chrominance_quant[i] * scale + 50UL;
    t /= 100UL;
    if (t <= 0UL)
      t = 1UL;
    if (t > 255UL)
      t = 255UL;
    quant_chroma[i] = (uint16_t)t;
  }
}

void gimg_jpeg_default_quant_scaled_16bit(
    unsigned quality, uint16_t * quant_luma, uint16_t * quant_chroma) {
  unsigned int scale = gimg_jpeg_quality_to_scale(quality);
  for (int i = 0; i < 64; i++) {
    unsigned long t =
        (unsigned long)gimg_jpeg_std_luminance_quant[i] * scale + 50UL;
    t /= 100UL;
    if (t <= 0UL)
      t = 1UL;
    if (t > 32767UL)
      t = 32767UL;
    quant_luma[i] = (uint16_t)t;
  }
  for (int i = 0; i < 64; i++) {
    unsigned long t =
        (unsigned long)gimg_jpeg_std_chrominance_quant[i] * scale + 50UL;
    t /= 100UL;
    if (t <= 0UL)
      t = 1UL;
    if (t > 32767UL)
      t = 32767UL;
    quant_chroma[i] = (uint16_t)t;
  }
}

/** 12-bit quant scaling (T.81 Annex B/K): Pq=1, same range as 16-bit. */
void gimg_jpeg_default_quant_scaled_12bit(
    unsigned quality, uint16_t * quant_luma, uint16_t * quant_chroma) {
  gimg_jpeg_default_quant_scaled_16bit(
      quality, quant_luma, quant_chroma);
}

/** Write a 2-byte segment length (big-endian). */
GIMG_NODISCARD static GIMG_Result jpeg_write_u16(
    GIMG_Stream * stream, uint16_t val, size_t * out_n) {
  unsigned char buf[2] = {
      (unsigned char)(val >> 8), (unsigned char)(val & 0xFF)};
  size_t n = 0;
  GIMG_Result r = gimg_stream_write(stream, buf, 2, &n);
  if (out_n) {
    *out_n += n;
  }
  return r;
}

/** Write marker (0xFF + byte). */
GIMG_NODISCARD static GIMG_Result jpeg_write_marker(
    GIMG_Stream * stream, uint8_t marker, size_t * out_n) {
  unsigned char buf[2] = {0xFF, marker};
  size_t n = 0;
  GIMG_Result r = gimg_stream_write(stream, buf, 2, &n);
  if (out_n) {
    *out_n += n;
  }
  return r;
}

/** Write entropy-coded segment with 0xFF stuffing (T.81 B.2.2: 0xFF in scan
 * data must be followed by a stuffed 0x00 so the next 0xFF is not misread).
 * Do not insert stuffing when the encoder already stuffed (next byte is 0x00)
 * or when the next byte is RST (0xD0..0xD7): 0xFF 0xDn is the RST marker. */
GIMG_NODISCARD static GIMG_Result jpeg_write_scan_data_with_stuffing(GIMG_Stream * stream,
    const unsigned char * scan_data, size_t scan_size, size_t * out_n) {
  size_t total = 0;
  for (size_t i = 0; i < scan_size; i++) {
    unsigned char b = scan_data[i];
    size_t n = 0;
    GIMG_Result r = gimg_stream_write(stream, &b, 1, &n);
    if (r != GIMG_OK) {
      return r;
    }
    total += n;
    if (b == 0xFF && (i + 1) < scan_size) {
      unsigned char next = scan_data[i + 1];
      if (next == 0x00 || (next >= 0xD0 && next <= 0xD7)) {
        // Already stuffed by encoder, or RST marker: do not add stuffing.
        continue;
      }
    }
    if (b == 0xFF) {
      const unsigned char stuff = 0x00;
      r = gimg_stream_write(stream, &stuff, 1, &n);
      if (r != GIMG_OK) {
        return r;
      }
      total += n;
    }
  }
  if (out_n) {
    *out_n += total;
  }
  return GIMG_OK;
}

/** Write APP segment: marker + length (2 + payload_len) + payload. */
GIMG_NODISCARD static GIMG_Result jpeg_write_app_segment(GIMG_Stream * stream, uint8_t marker,
    const void * payload, size_t payload_len, size_t * out_n) {
  if (payload_len > GIMG_JPEG_MAX_APP_PAYLOAD) {
    return GIMG_ERR_LIMIT;
  }
  GIMG_Result r = jpeg_write_marker(stream, marker, out_n);
  if (r != GIMG_OK) {
    return r;
  }
  r = jpeg_write_u16(stream, (uint16_t)(2 + payload_len), out_n);
  if (r != GIMG_OK) {
    return r;
  }
  if (payload_len > 0 && payload) {
    size_t n = 0;
    r = gimg_stream_write(stream, payload, payload_len, &n);
    if (out_n) {
      *out_n += n;
    }
    if (r != GIMG_OK) {
      return r;
    }
  }
  return GIMG_OK;
}

/**
 * Write @p ext, an extended XMP serialization the main packet names by
 * @p guid (32 hexadecimal digits, as the main packet spells them), as the APP1
 * segments Part 3 lays out: each the extension signature, the GUID, the full
 * length and this portion's offset (32-bit big-endian), and as much of the
 * serialization as the segment has room for, in order.
 */
GIMG_NODISCARD static GIMG_Result jpeg_write_extended_xmp(GIMG_Stream * stream,
    const GIMG_Allocator * alloc, const char * guid, const unsigned char * ext,
    size_t ext_len, size_t * out_n) {
  if (ext_len == 0u || ext_len > UINT32_MAX) {
    gimg_save_refuse(GIMG_ERR_LIMIT,
        "XMP not written: extended XMP past the 4 GiB its 32-bit length can "
        "state");
    return GIMG_ERR_LIMIT;
  }
  unsigned char * seg =
      (unsigned char *)gimg_malloc(alloc, GIMG_JPEG_MAX_APP_PAYLOAD);
  if (!seg) {
    return GIMG_ERR_OOM;
  }
  const size_t room = GIMG_JPEG_MAX_APP_PAYLOAD - GIMG_JPEG_XMP_EXT_HEADER_LEN;
  memcpy(seg, GIMG_JPEG_XMP_EXT_SIGNATURE, GIMG_JPEG_XMP_EXT_SIGNATURE_LEN);
  memcpy(seg + GIMG_JPEG_XMP_EXT_SIGNATURE_LEN, guid, 32);
  unsigned char * lengths = seg + GIMG_JPEG_XMP_EXT_SIGNATURE_LEN + 32u;
  for (unsigned i = 0; i < 4u; i++) {
    lengths[i] = (unsigned char)(ext_len >> (24u - 8u * i));
  }
  GIMG_Result r = GIMG_OK;
  for (size_t off = 0; off < ext_len && r == GIMG_OK;) {
    const size_t take = ext_len - off < room ? ext_len - off : room;
    for (unsigned i = 0; i < 4u; i++) {
      lengths[4u + i] = (unsigned char)(off >> (24u - 8u * i));
    }
    memcpy(seg + GIMG_JPEG_XMP_EXT_HEADER_LEN, ext + off, take);
    r = jpeg_write_app_segment(stream, GIMG_JPEG_MARKER_APP1, seg,
        GIMG_JPEG_XMP_EXT_HEADER_LEN + take, out_n);
    off += take;
  }
  gimg_free(alloc, seg);
  return r;
}

/** The main APP1 XMP segment: the signature and @p packet. */
GIMG_NODISCARD static GIMG_Result jpeg_write_main_xmp(GIMG_Stream * stream,
    const GIMG_Allocator * alloc, const unsigned char * packet, size_t len,
    size_t * out_n) {
  unsigned char * seg = (unsigned char *)gimg_malloc(
      alloc, GIMG_JPEG_XMP_SIGNATURE_LEN + len);
  if (!seg) {
    return GIMG_ERR_OOM;
  }
  memcpy(seg, GIMG_JPEG_XMP_SIGNATURE, GIMG_JPEG_XMP_SIGNATURE_LEN);
  memcpy(seg + GIMG_JPEG_XMP_SIGNATURE_LEN, packet, len);
  const GIMG_Result r = jpeg_write_app_segment(stream, GIMG_JPEG_MARKER_APP1,
      seg, GIMG_JPEG_XMP_SIGNATURE_LEN + len, out_n);
  gimg_free(alloc, seg);
  return r;
}

/**
 * The document's XMP as APP1 segments (Adobe XMP Specification Part 3).
 *
 * @p xmp is the main segment's payload as the raw block holds it (signature
 * and packet), @p ext the extended serialization or NULL.
 *
 * - A main packet of at most Part 3's 65,502 bytes, or any payload that fits
 *   one APP1 and is not an XMP packet, with no extended part: written whole,
 *   as it always was.
 * - With an extended part: the main payload written whole if it fits one
 *   APP1 (it came from a file and cannot be split again), and the extended
 *   part behind it when the main packet names it by its digest; otherwise the
 *   main packet goes out alone and the extended part is reported dropped,
 *   since a reader would ignore segments of a GUID the main packet does not
 *   name.
 * - A main packet past 65,502 bytes (it used to refuse the save once past one
 *   APP1): split into a main packet of at most 65,502 and an extended part,
 *   which the main packet names (xmp_internal.h). One of 65,503 or 65,504
 *   bytes that cannot be split still fits one APP1 and is written whole. One
 *   too large for an APP1 that is not an XMP packet, cannot be split, or
 *   comes with an extended part of its own, refuses the save with
 *   GIMG_ERR_LIMIT and a sentence saying why.
 */
GIMG_NODISCARD static GIMG_Result jpeg_write_xmp(GIMG_Stream * stream,
    const GIMG_Allocator * alloc, const unsigned char * xmp, size_t xmp_size,
    const unsigned char * ext, size_t ext_size, size_t * out_n) {
  const bool signed_packet = xmp_size >= GIMG_JPEG_XMP_SIGNATURE_LEN &&
      memcmp(xmp, GIMG_JPEG_XMP_SIGNATURE, GIMG_JPEG_XMP_SIGNATURE_LEN) == 0;
  const bool has_ext = ext && ext_size > 0u;
  const bool fits_app1 = xmp_size <= GIMG_JPEG_MAX_APP_PAYLOAD;
  const bool fits_part3 = !signed_packet ||
      xmp_size - GIMG_JPEG_XMP_SIGNATURE_LEN <= GIMG_XMP_JPEG_MAIN_MAX;
  if (fits_app1 && (fits_part3 || has_ext)) {
    GIMG_Result r = jpeg_write_app_segment(
        stream, GIMG_JPEG_MARKER_APP1, xmp, xmp_size, out_n);
    if (r != GIMG_OK || !ext || ext_size == 0u) {
      return r;
    }
    char guid[33];
    bool named = false;
    char digest[33];
    gimg_md5_hex(ext, ext_size, digest);
    if (signed_packet &&
        gimg_xmp_extended_guid(xmp + GIMG_JPEG_XMP_SIGNATURE_LEN,
            xmp_size - GIMG_JPEG_XMP_SIGNATURE_LEN, guid, &named) == GIMG_OK &&
        named) {
      bool same = true;
      for (unsigned i = 0; i < 32u; i++) {
        char g = guid[i];
        if (g >= 'a' && g <= 'f') {
          g = (char)(g - 'a' + 'A');
        }
        same = same && g == digest[i];
      }
      if (same) {
        return jpeg_write_extended_xmp(stream, alloc, guid, ext, ext_size,
            out_n);
      }
    }
    gimg_save_loss_note_reason(GIMG_LOSS_XMP,
        "XMP dropped: the extended XMP, which the main XMP packet does not "
        "name by its digest (xmpNote:HasExtendedXMP)");
    return GIMG_OK;
  }
  if (has_ext) {
    gimg_save_refuse(GIMG_ERR_LIMIT,
        "XMP not written: a main XMP packet larger than one JPEG APP1 segment "
        "beside extended XMP of its own; the two cannot be split again");
    return GIMG_ERR_LIMIT;
  }
  if (!signed_packet) {
    gimg_save_refuse(GIMG_ERR_LIMIT,
        "XMP not written: a block larger than one JPEG APP1 segment that is "
        "not an XMP packet, so it cannot be split into extended XMP");
    return GIMG_ERR_LIMIT;
  }
  unsigned char * main_packet = NULL;
  size_t main_len = 0;
  unsigned char * split_ext = NULL;
  size_t split_len = 0;
  const char * why = NULL;
  GIMG_Result r = gimg_xmp_split(alloc, xmp + GIMG_JPEG_XMP_SIGNATURE_LEN,
      xmp_size - GIMG_JPEG_XMP_SIGNATURE_LEN, GIMG_XMP_JPEG_MAIN_MAX,
      &main_packet, &main_len, &split_ext, &split_len, &why);
  if ((r == GIMG_ERR_UNSUPPORTED || r == GIMG_ERR_LIMIT) && fits_app1) {
    // Past Part 3's figure by at most two bytes and not splittable: still one
    // valid APP1, so written as it is rather than refused.
    return jpeg_write_app_segment(
        stream, GIMG_JPEG_MARKER_APP1, xmp, xmp_size, out_n);
  }
  if (r == GIMG_ERR_UNSUPPORTED || r == GIMG_ERR_LIMIT) {
    // why is one of xmp.c's sentences, which say what in the packet stops it.
    gimg_save_refuse(GIMG_ERR_LIMIT, why);
    return GIMG_ERR_LIMIT;
  }
  if (r != GIMG_OK) {
    return r;
  }
  r = jpeg_write_main_xmp(stream, alloc, main_packet, main_len, out_n);
  if (r == GIMG_OK && split_ext) {
    char guid[33];
    gimg_md5_hex(split_ext, split_len, guid);
    r = jpeg_write_extended_xmp(stream, alloc, guid, split_ext, split_len,
        out_n);
  }
  gimg_free(alloc, main_packet);
  gimg_free(alloc, split_ext);
  return r;
}

/** The save report's sentence for a color model stated on a raster whose
 * frame is not three components (gimg_save_loss_note_reason() keeps the
 * pointer, so these are literals). */
#define GIMG_JPEG_MODEL_NOT_RGB                                               \
  "Color description dropped: a JPEG states color only as an ICC profile, "   \
  "and the JPEG writer builds one only for a one- or three-component frame"

/** A gray profile has a white point and a curve and no primaries. */
#define GIMG_JPEG_GRAY_PRIMARIES                                               \
  "Primaries dropped: a gray ICC profile states a white point and a curve, "   \
  "and has nowhere to put the primaries the raster states"

/** ... and for a three-component frame whose model no profile was built
 * for. */
#define GIMG_JPEG_MODEL_NO_PROFILE                                            \
  "Color description dropped: a JPEG states color only as an ICC profile, "   \
  "and none could be built from what the raster states of its gamut and "    \
  "transfer function"

/**
 * Write the raster's ICC profile as APP2 ICC_PROFILE segment(s).
 *
 * This is the fallback for a document that did not arrive as a JPEG and so
 * has no APP2 in its raw metadata to preserve.  Without it a BMP with a V5
 * embedded profile, or a PNG with iCCP, saved as a JPEG came out untagged:
 * the profile was read only to be dropped, exactly as PNG's iCCP was before
 * the raster became its fallback source.
 *
 * A profile is split across segments because one APP2 holds only 65519 bytes
 * of it.  Each carries "ICC_PROFILE\0", its own 1-based number and the count,
 * which is how a reader knows to reassemble them (ICC.1:2010 Annex B.4).  The
 * count lives in one byte, so 255 segments is the format's ceiling; a profile
 * past it cannot be written as a JPEG at all.
 *
 * When the raster carries no profile but does state a color model, one is
 * built to say what it states.  This is the only place the library writes a
 * color statement the source did not carry, and it is here because APP2 is
 * the only place a JPEG has to put one: a raster that knew its primaries and
 * its gamma had both silently dropped on the way into a format with no gAMA
 * and no cHRM.  A three-component frame gets an RGB matrix profile and a
 * one-component frame a gray one, which states the white and the curve and
 * not the primaries (reported when the raster states some); a CMYK frame
 * would need output tables nobody stated and gets none.
 *
 * A stated model that does not become a profile is reported as dropped, never
 * left out in silence: a CMYK frame, and every model no profile is
 * built for.  The profile comes from gimg_color_icc_synthesize(), the one
 * builder every writer uses, which answers "none" both for a model libs/color
 * declines (half a model, a gamut without tabulated colorants) and for a
 * profile that does not read back as the raster's model (libs/color writes the
 * sRGB curve for BT.709's curve, BT.1886, PQ and HLG), so "none" is never read
 * as "nothing to say": what the raster says is asked of the raster, not of the
 * answer.
 *
 * @param stream Destination.
 * @param info The raster's color info; nothing is written when it has neither
 *   a profile nor a color model complete enough to state, and a model that is
 *   stated but not written is noted as a GIMG_LOSS_ICC loss.
 * @param num_components Components in the frame being written.
 * @param alloc Allocator for the one segment-sized staging buffer.
 * @param report Byte count is added to.
 * @return GIMG_OK, or a write error.  A profile too large for the format is
 *   skipped rather than fatal, and so is a model no profile could be built
 *   for: the picture is not wrong because its color annotation could not be
 *   carried, and the save report says it was not.
 */
GIMG_NODISCARD static GIMG_Result jpeg_write_icc_from_info(GIMG_Stream * stream,
    const GCOL_Color_Info * info, int num_components,
    const GIMG_Allocator * alloc, GIMG_Save_Report * report) {
  if (!info) {
    return GIMG_OK;
  }
  const unsigned char * src = (const unsigned char *)info->icc_bytes;
  size_t icc_size = info->icc_size;
  void * synthesized = NULL;
  if (!src || icc_size == 0) {
    if (!gimg_color_states_model(info)) {
      return GIMG_OK; // Nothing stated, so nothing to carry or to lose.
    }
    if (num_components != 1 && num_components != 3) {
      gimg_save_loss_note_reason(GIMG_LOSS_ICC, GIMG_JPEG_MODEL_NOT_RGB);
      return GIMG_OK;
    }
    const bool gray = num_components == 1;
    GIMG_Result sr = gimg_color_icc_synthesize(
        alloc, info, gray, &synthesized, &icc_size);
    if (sr != GIMG_OK) {
      return sr;
    }
    if (!synthesized) {
      // No profile says what the raster states, so the model is lost.
      gimg_save_loss_note_reason(GIMG_LOSS_ICC, GIMG_JPEG_MODEL_NO_PROFILE);
      return GIMG_OK;
    }
    if (gray && info->primaries_stated) {
      gimg_save_loss_note_reason(GIMG_LOSS_ICC, GIMG_JPEG_GRAY_PRIMARIES);
    }
    src = (const unsigned char *)synthesized;
  }
  size_t per_chunk = GIMG_JPEG_MAX_APP_PAYLOAD - GIMG_JPEG_ICC_PREFIX_LEN;
  size_t chunks = (icc_size + per_chunk - 1) / per_chunk;
  if (chunks > GIMG_JPEG_MAX_ICC_CHUNKS) {
    // Skipped, as the note above says, and no longer in silence.
    gimg_save_loss_note_reason(GIMG_LOSS_ICC,
        "ICC profile dropped: larger than the 255 APP2 segments of 65,519 "
        "bytes a JPEG can split one across");
    gimg_free(alloc, synthesized);
    return GIMG_OK;
  }

  unsigned char * seg = (unsigned char *)gimg_malloc(
      alloc, GIMG_JPEG_ICC_PREFIX_LEN + per_chunk);
  if (!seg) {
    gimg_free(alloc, synthesized);
    return GIMG_ERR_OOM;
  }
  memcpy(seg, "ICC_PROFILE\0", 12);
  seg[13] = (unsigned char)chunks;

  GIMG_Result r = GIMG_OK;
  size_t left = icc_size;
  for (size_t i = 0; i < chunks; i++) {
    size_t take = left < per_chunk ? left : per_chunk;
    seg[12] = (unsigned char)(i + 1);
    memcpy(seg + GIMG_JPEG_ICC_PREFIX_LEN, src, take);
    r = jpeg_write_app_segment(stream, GIMG_JPEG_MARKER_APP2, seg,
        GIMG_JPEG_ICC_PREFIX_LEN + take, &report->bytes_written);
    if (r != GIMG_OK) {
      break;
    }
    src += take;
    left -= take;
  }
  gimg_free(alloc, seg);
  gimg_free(alloc, synthesized);
  return r;
}

/** What the JFIF density fields of the file being written say. */
typedef struct {
  /** A resolution to state (units 1): both terms nonzero and within 16 bits. */
  bool dpi;
  uint32_t x_dpi, y_dpi;
  /** A non-square pixel to state (units 0) when there is no resolution. */
  bool ratio;
  uint32_t par_num, par_den;
} jpeg_density_t;

/**
 * Decide the density fields from the document and the policy - never from the
 * file the document was loaded from.
 *
 * The resolution is common metadata, so it is written unless the policy
 * removes it (GIMG_META_DROP_ALL and GIMG_META_KEEP_RAW_ONLY, as in the BMP,
 * PNG and TIFF writers).  The pixel aspect ratio is kept only by the policies
 * that keep everything, as in PNG and TIFF.  A resolution wins over a ratio:
 * the two share the fields and a size says more.  A term past the sixteen bits
 * of a field is not written at all rather than cut to something that fits.
 */
static jpeg_density_t jpeg_density_for(
    const GIMG_Doc * doc, GIMG_Meta_Policy policy) {
  jpeg_density_t d;
  memset(&d, 0, sizeof(d));
  const bool keep_resolution =
      policy != GIMG_META_DROP_ALL && policy != GIMG_META_KEEP_RAW_ONLY;
  const bool keep_ratio =
      keep_resolution && policy != GIMG_META_KEEP_COMMON_ONLY;
  const GIMG_Meta_Common * common = gimg_doc_meta_common(doc);
  if (keep_resolution && common &&
      gimg_meta_common_dpi(common, &d.x_dpi, &d.y_dpi) == GIMG_OK) {
    d.dpi = d.x_dpi > 0u && d.y_dpi > 0u && d.x_dpi <= 0xFFFFu &&
        d.y_dpi <= 0xFFFFu;
  }
  if (keep_ratio && !d.dpi &&
      gimg_save_loss_nonsquare_aspect(doc, &d.par_num, &d.par_den)) {
    d.ratio = d.par_num <= 0xFFFFu && d.par_den <= 0xFFFFu;
  }
  return d;
}

/**
 * Write @p d into a JFIF APP0's units and density fields (bytes 7 to 11 of
 * the payload), leaving the bytes alone when they already say the same thing.
 *
 * This runs over a *preserved* APP0 as well as a freshly built one.  The
 * fields used to be written from the document only for a ratio, so a
 * preserved APP0 kept its own resolution over one the caller had set, and a
 * cleared resolution stayed in the file: the accessor said one thing and the
 * file another, which only a round trip shows.  Now the document decides
 * every time.  A segment that already states what the document does - which
 * is every segment of a document nobody edited, because the loader read the
 * document's values from it - keeps its bytes, so a load and save is byte for
 * byte, units 2 (dots per centimetre) included.
 *
 * With nothing to state the fields say units 0 and 1:1, square pixels and no
 * size, which is JFIF's "no information" (the format has no way to leave the
 * fields out).
 */
static void jpeg_put_density(unsigned char * buf, const jpeg_density_t * d) {
  const uint32_t units = buf[7];
  const uint32_t x = ((uint32_t)buf[8] << 8) | buf[9];
  const uint32_t y = ((uint32_t)buf[10] << 8) | buf[11];
  uint32_t want_units = 0u, want_x = 1u, want_y = 1u;
  if (d->dpi) {
    if ((units == 1u && x == d->x_dpi && y == d->y_dpi) ||
        (units == 2u && gimg_dots_per_cm_to_dpi(x, 1u) == d->x_dpi &&
            gimg_dots_per_cm_to_dpi(y, 1u) == d->y_dpi)) {
      return;
    }
    want_units = 1u;
    want_x = d->x_dpi;
    want_y = d->y_dpi;
  }
  else if (d->ratio) {
    // A pixel par_num wide and par_den tall is par_den pixels per unit across
    // (Xdensity) and par_num down (Ydensity), the inverse of the loader.
    want_x = d->par_den;
    want_y = d->par_num;
  }
  else if (units == 0u && x == y && x != 0u) {
    return; // Already square with no size.
  }
  buf[7] = (unsigned char)want_units;
  buf[8] = (unsigned char)(want_x >> 8);
  buf[9] = (unsigned char)(want_x & 0xFFu);
  buf[10] = (unsigned char)(want_y >> 8);
  buf[11] = (unsigned char)(want_y & 0xFFu);
}

/** A minimal JFIF 1.01 APP0 payload (14 bytes, no thumbnail) stating @p d. */
static void jpeg_build_minimal_app0(
    unsigned char * buf, const jpeg_density_t * d) {
  memcpy(buf, "JFIF\0", 5);
  buf[5] = 0x01;
  buf[6] = 0x01;
  buf[7] = 0u;
  buf[8] = 0u;
  buf[9] = 1u;
  buf[10] = 0u;
  buf[11] = 1u;
  buf[12] = 0; // Xthumbnail
  buf[13] = 0; // Ythumbnail
  jpeg_put_density(buf, d);
}

/**
 * RGB to YCbCr (ITU-R BT.601, the transform JFIF specifies), at the frame's own
 * sample precision.
 *
 *   Y  =  0.29900*R + 0.58700*G + 0.11400*B
 *   Cb = -0.16874*R - 0.33126*G + 0.50000*B + center
 *   Cr =  0.50000*R - 0.41869*G - 0.08131*B + center
 *
 * Scaled-integer form with SCALEBITS = 16, as libjpeg's jccolor.c does it:
 * FIX(x) = round(x * 65536), ONE_HALF = 1 << 15 for rounding, and the chroma
 * terms carry an extra (center << 16) - 1.
 *
 * @param center 2^(P-1): 128 at P=8, 2048 at P=12 (T.81 Table B.2 allows both).
 * @param max_val 2^P - 1.
 *
 * The 12-bit case used to have a transform of its own, with coefficients scaled
 * for 8-bit data (77, 150, 29 - they sum to 256) but a shift of 12 rather than
 * 8, so every 12-bit luminance sample we encoded came out sixteen times too
 * small.  Nothing caught it: no external decoder could open a 12-bit file, and
 * our own decoder read the file back exactly as libjpeg would - both of them
 * faithfully reproducing an image that had been wrong before it was written.
 * The widest intermediate here is (19595 + 38470 + 7471) * 4095, which is
 * 65536 * 4095, comfortably inside int32.
 */
static void jpeg_rgb_to_ycbcr_at(int32_t r, int32_t g, int32_t b,
    int32_t center, int32_t max_val, int32_t * y, int32_t * cb, int32_t * cr) {
  if (r < 0)
    r = 0;
  if (r > max_val)
    r = max_val;
  if (g < 0)
    g = 0;
  if (g > max_val)
    g = max_val;
  if (b < 0)
    b = 0;
  if (b > max_val)
    b = max_val;
  const int32_t one_half = 1 << 15;
  const int32_t cbcr_bias = (center << 16) + one_half - 1;
  int32_t yv = (19595 * r + 38470 * g + 7471 * b + one_half) >> 16;
  int32_t cbv = (-11059 * r - 21709 * g + 32768 * b + cbcr_bias) >> 16;
  int32_t crv = (32768 * r - 27439 * g - 5331 * b + cbcr_bias) >> 16;
  if (yv < 0)
    yv = 0;
  if (yv > max_val)
    yv = max_val;
  if (cbv < 0)
    cbv = 0;
  if (cbv > max_val)
    cbv = max_val;
  if (crv < 0)
    crv = 0;
  if (crv > max_val)
    crv = max_val;
  *y = yv;
  *cb = cbv;
  *cr = crv;
}

/** RGB to YCbCr at 8 bits. See jpeg_rgb_to_ycbcr_at. */
void jpeg_rgb_to_ycbcr(
    uint8_t r, uint8_t g, uint8_t b, uint8_t * y, uint8_t * cb, uint8_t * cr) {
  int32_t yv, cbv, crv;
  jpeg_rgb_to_ycbcr_at(
      (int32_t)r, (int32_t)g, (int32_t)b, 128, 255, &yv, &cbv, &crv);
  *y = (uint8_t)yv;
  *cb = (uint8_t)cbv;
  *cr = (uint8_t)crv;
}

/** Chroma subsampling: 0 = 4:2:0, 1 = 4:2:2, 2 = 4:4:4. */
#define CHROMA_420 0
#define CHROMA_422 1
#define CHROMA_444 2

/** RGB to YCbCr at 12 bits. See jpeg_rgb_to_ycbcr_at. */
static void jpeg_rgb12_to_ycbcr12(uint16_t r, uint16_t g, uint16_t b,
    uint16_t * y, uint16_t * cb, uint16_t * cr) {
  int32_t yv, cbv, crv;
  jpeg_rgb_to_ycbcr_at(
      (int32_t)r, (int32_t)g, (int32_t)b, 2048, 4095, &yv, &cbv, &crv);
  *y = (uint16_t)yv;
  *cb = (uint16_t)cbv;
  *cr = (uint16_t)crv;
}

/**
 * Hand back the planes a twelve-bit frame took for its fourth and later
 * components.
 *
 * Every cleanup arm below has to call this, not only the one at the end of a
 * successful walk: the arms that free comp_y, comp_cb and comp_cr by name
 * were written when the path stopped at three components, and a wider frame
 * leaked one plane per component past the third whenever it failed after
 * taking them.
 */
static void jpeg_extra_planes_free(const GIMG_Allocator * alloc,
    uint16_t * extra[GIMG_JPEG_MAX_COMPONENTS], int num_components) {
  for (int c = 3; c < num_components; c++) {
    gimg_free(alloc, extra[c]);
    extra[c] = NULL;
  }
}

/** 12-bit path: GRAY12/RGBA12 (0..4095). Progressive: fill coef and return;
 * baseline: fill coef then encode one scan (Ss=0,Se=63) via extended tables. */
GIMG_NODISCARD static GIMG_Result jpeg_raster_to_scan_data_12bit(const GIMG_Allocator * alloc,
    const GIMG_Raster * raster, unsigned quality, unsigned chroma_subsampling,
    bool progressive, bool arithmetic, const jpeg_arith_cond_t * cond,
    unsigned fdct_method, uint16_t restart_interval,
    unsigned char ** out_scan_data,
    size_t * out_scan_size, int16_t ** out_coef_buffer, size_t * out_total_blocks,
    uint16_t quant_luma[GIMG_JPEG_DQT_ENTRIES],
    uint16_t quant_chroma[GIMG_JPEG_DQT_ENTRIES], uint32_t * out_width,
    uint32_t * out_height, int * out_num_components,
    uint8_t out_h_samp[GIMG_JPEG_MAX_COMPONENTS],
    uint8_t out_v_samp[GIMG_JPEG_MAX_COMPONENTS],
    uint8_t out_tbl_sel[GIMG_JPEG_MAX_COMPONENTS]) {
  uint32_t width = gimg_raster_width(raster);
  uint32_t height = gimg_raster_height(raster);
  const GIMG_Pixel_Format * fmt = gimg_raster_format(raster);
  // As on the eight-bit path: a size the reader refuses is not written, and
  // the frame header holds it in sixteen bits.
  if (width == 0 || height == 0 || width > GIMG_JPEG_MAX_DIMENSION ||
      height > GIMG_JPEG_MAX_DIMENSION) {
    return GIMG_ERR_UNSUPPORTED;
  }
  // T.81 B.2.2 counts components from 1 to 255 and Table B.2 allows P = 12 in
  // a DCT frame; the two are independent, so four components and more are as
  // legal here as at eight bits.  Only the three-component case is color, and
  // only it converts.
  const int is_color = (fmt->channel_model == GIMG_CHANNEL_RGB ||
      fmt->channel_model == GIMG_CHANNEL_RGBA);
  int num_components;
  if (fmt->channel_model == GIMG_CHANNEL_GRAY) {
    num_components = 1;
  }
  else if (is_color) {
    num_components = 3;
  }
  else {
    num_components = (int)fmt->channel_count;
  }
  if (num_components < 1 || num_components > (int)GIMG_JPEG_MAX_COMPONENTS) {
    return GIMG_ERR_UNSUPPORTED;
  }
  if (num_components > (int)GIMG_JPEG_MAX_SCAN_COMPONENTS && !progressive) {
    // B.2.3 caps Ns at 4, so such a frame has to be split; the twelve-bit path
    // writes one interleaved scan, so it cannot carry one.
    return GIMG_ERR_UNSUPPORTED;
  }
  if (out_tbl_sel) {
    for (int c = 0; c < num_components; c++) {
      // No component of a frame with no color convention is chrominance, so
      // none of them wants the chrominance tables (see the eight-bit path).
      out_tbl_sel[c] =
          is_color ? (uint8_t)(c == 0 ? 0 : 1) : (uint8_t)0;
    }
  }
  size_t comp_size = 0;
  if (!gcu_safe_mul_size((size_t)width, (size_t)height, &comp_size)) {
    return GIMG_ERR_LIMIT;
  }
  uint16_t * comp_y =
      (uint16_t *)gimg_malloc(alloc, comp_size * sizeof(uint16_t));
  if (!comp_y) {
    return GIMG_ERR_OOM;
  }
  uint16_t * comp_cb = NULL;
  uint16_t * comp_cr = NULL;
  // Beyond the third, a component has no name here and no color step; it is
  // held in extra[] and handed to the coefficient walk beside the others.
  uint16_t * extra[GIMG_JPEG_MAX_COMPONENTS];
  memset(extra, 0, sizeof(extra));
  // One plane per component, and the count is the component count.  A
  // two-component frame is legal (T.81 B.2.2 gives it no meaning, and the
  // decoder reads one) and needs comp_cb; asking for three here meant it did
  // not get one, and the fill below wrote every second sample through NULL.
  if (num_components >= 2) {
    comp_cb = (uint16_t *)gimg_malloc(alloc, comp_size * sizeof(uint16_t));
  }
  if (num_components >= 3) {
    comp_cr = (uint16_t *)gimg_malloc(alloc, comp_size * sizeof(uint16_t));
  }
  if ((num_components >= 2 && !comp_cb) || (num_components >= 3 && !comp_cr)) {
    // Both pointers, not just the one that is obviously live: either
    // allocation can be the one that failed, and the arm used to hand back
    // comp_cb only - so a failure of comp_cb with comp_cr succeeding leaked
    // a whole component plane.  gimg_free ignores NULL, which is what the
    // loop below this already relies on.
    gimg_free(alloc, comp_y);
    gimg_free(alloc, comp_cb);
    gimg_free(alloc, comp_cr);
    return GIMG_ERR_OOM;
  }
  for (int c = 3; c < num_components; c++) {
    extra[c] = (uint16_t *)gimg_malloc(alloc, comp_size * sizeof(uint16_t));
    if (!extra[c]) {
      gimg_free(alloc, comp_y);
      gimg_free(alloc, comp_cb);
      gimg_free(alloc, comp_cr);
      for (int k = 3; k < c; k++) {
        gimg_free(alloc, extra[k]);
      }
      return GIMG_ERR_OOM;
    }
  }
  size_t stride_bytes = gimg_raster_stride_bytes(raster);
  const unsigned char * pixels =
      (const unsigned char *)gimg_raster_pixels_const(raster);
  if (!pixels) {
    gimg_free(alloc, comp_y);
    gimg_free(alloc, comp_cb);
    gimg_free(alloc, comp_cr);
    jpeg_extra_planes_free(alloc, extra, num_components);
    return GIMG_ERR_UNSUPPORTED;
  }
  if (num_components == 1) {
    for (uint32_t y = 0; y < height; y++) {
      const uint16_t * row = (const uint16_t *)(pixels + y * stride_bytes);
      for (uint32_t x = 0; x < width; x++) {
        uint16_t s = row[x];
        comp_y[y * (size_t)width + x] = s > 4095u ? 4095u : s;
      }
    }
  }
  else if (is_color) {
    int ch_count = (int)fmt->channel_count;
    if (ch_count < 3) {
      ch_count = 3;
    }
    for (uint32_t y = 0; y < height; y++) {
      const uint16_t * row = (const uint16_t *)(pixels + y * stride_bytes);
      for (uint32_t x = 0; x < width; x++) {
        uint16_t r = row[x * (size_t)ch_count + 0];
        uint16_t g = row[x * (size_t)ch_count + 1];
        uint16_t b = row[x * (size_t)ch_count + 2];
        if (r > 4095u) r = 4095u;
        if (g > 4095u) g = 4095u;
        if (b > 4095u) b = 4095u;
        uint16_t yv, cb, cr;
        jpeg_rgb12_to_ycbcr12(r, g, b, &yv, &cb, &cr);
        comp_y[y * (size_t)width + x] = yv;
        comp_cb[y * (size_t)width + x] = cb;
        comp_cr[y * (size_t)width + x] = cr;
      }
    }
  }
  else {
    // CMYK, or channels with no color convention: the samples go out as they
    // came in, as they do at eight bits.
    for (uint32_t y = 0; y < height; y++) {
      const uint16_t * row = (const uint16_t *)(pixels + y * stride_bytes);
      for (uint32_t x = 0; x < width; x++) {
        for (int c = 0; c < num_components; c++) {
          uint16_t v = row[x * (size_t)num_components + (size_t)c];
          if (v > 4095u) {
            v = 4095u;
          }
          uint16_t * dst = (c == 0) ? comp_y
              : (c == 1)            ? comp_cb
              : (c == 2)            ? comp_cr
                                    : extra[c];
          dst[y * (size_t)width + x] = v;
        }
      }
    }
  }
  uint8_t h_samp[GIMG_JPEG_MAX_COMPONENTS];
  uint8_t v_samp[GIMG_JPEG_MAX_COMPONENTS];
  for (int c = 0; c < (int)GIMG_JPEG_MAX_COMPONENTS; c++) {
    h_samp[c] = 1;
    v_samp[c] = 1;
  }
  size_t stride0 = (size_t)width;
  size_t stride1 = (size_t)width;
  size_t stride2 = (size_t)width;
  uint16_t * use_cb = comp_cb;
  uint16_t * use_cr = comp_cr;
  if (is_color && num_components == 3 &&
      chroma_subsampling != CHROMA_444) {
    if (chroma_subsampling == CHROMA_420) {
      uint32_t mcu_per_row = (width + 15u) / 16u;
      uint32_t cw = 8u * mcu_per_row;
      uint32_t ch = (height + 1u) / 2u;
      if (ch == 0u) {
        ch = 1u;
      }
      h_samp[0] = 2;
      h_samp[1] = 1;
      h_samp[2] = 1;
      v_samp[0] = 2;
      v_samp[1] = 1;
      v_samp[2] = 1;
      size_t chroma_size = 0;
      if (!gcu_safe_mul_size((size_t)cw, (size_t)ch, &chroma_size)) {
        gimg_free(alloc, comp_y);
        gimg_free(alloc, comp_cb);
        gimg_free(alloc, comp_cr);
        return GIMG_ERR_LIMIT;
      }
      chroma_size *= sizeof(uint16_t);
      use_cb = (uint16_t *)gimg_malloc(alloc, chroma_size);
      use_cr = (uint16_t *)gimg_malloc(alloc, chroma_size);
      if (!use_cb || !use_cr) {
        // Both, for the reason given where comp_cb and comp_cr are taken: the
        // arm runs when either allocation failed, and handing back only the
        // first leaked a whole subsampled plane whenever it was the one that
        // failed.
        gimg_free(alloc, comp_y);
        gimg_free(alloc, comp_cb);
        gimg_free(alloc, comp_cr);
        gimg_free(alloc, use_cb);
        gimg_free(alloc, use_cr);
        return GIMG_ERR_OOM;
      }
      uint32_t real_cw = (width + 1u) / 2u;
      if (real_cw == 0u) {
        real_cw = 1u;
      }
      for (uint32_t cb_y = 0; cb_y < ch; cb_y++) {
        uint32_t y_lo = cb_y * 2u;
        uint32_t y1 = y_lo + 1u < height ? y_lo + 1u : y_lo;
        if (y_lo >= height) {
          y_lo = height - 1u;
        }
        if (y1 >= height) {
          y1 = height - 1u;
        }
        for (uint32_t cb_x = 0; cb_x < real_cw; cb_x++) {
          uint32_t x_lo = cb_x * 2u;
          uint32_t x1 = x_lo + 1u < width ? x_lo + 1u : x_lo;
          if (x_lo >= width) {
            x_lo = width - 1u;
          }
          if (x1 >= width) {
            x1 = width - 1u;
          }
          uint32_t sum_cb = (uint32_t)comp_cb[y_lo * (size_t)width + x_lo] +
              (uint32_t)comp_cb[y_lo * (size_t)width + x1] +
              (uint32_t)comp_cb[y1 * (size_t)width + x_lo] +
              (uint32_t)comp_cb[y1 * (size_t)width + x1];
          uint32_t sum_cr = (uint32_t)comp_cr[y_lo * (size_t)width + x_lo] +
              (uint32_t)comp_cr[y_lo * (size_t)width + x1] +
              (uint32_t)comp_cr[y1 * (size_t)width + x_lo] +
              (uint32_t)comp_cr[y1 * (size_t)width + x1];
          unsigned bias_16 = 1u + (cb_x % 2u);
          use_cb[cb_y * (size_t)cw + cb_x] = (uint16_t)((sum_cb + bias_16) / 4);
          use_cr[cb_y * (size_t)cw + cb_x] = (uint16_t)((sum_cr + bias_16) / 4);
        }
        for (uint32_t cb_x = real_cw; cb_x < cw; cb_x++) {
          use_cb[cb_y * (size_t)cw + cb_x] =
              use_cb[cb_y * (size_t)cw + (real_cw - 1u)];
          use_cr[cb_y * (size_t)cw + cb_x] =
              use_cr[cb_y * (size_t)cw + (real_cw - 1u)];
        }
      }
      stride1 = (size_t)cw;
      stride2 = (size_t)cw;
      gimg_free(alloc, comp_cb);
      gimg_free(alloc, comp_cr);
      comp_cb = NULL;
      comp_cr = NULL;
    }
    else {
      uint32_t mcu_per_row = (width + 15u) / 16u;
      uint32_t mcu_per_col = (height + 7u) / 8u;
      uint32_t cw = 8u * mcu_per_row;
      uint32_t ch = 8u * mcu_per_col;
      h_samp[0] = 2;
      h_samp[1] = 1;
      h_samp[2] = 1;
      v_samp[0] = 1;
      v_samp[1] = 1;
      v_samp[2] = 1;
      size_t chroma_size = 0;
      if (!gcu_safe_mul_size((size_t)cw, (size_t)ch, &chroma_size)) {
        gimg_free(alloc, comp_y);
        gimg_free(alloc, comp_cb);
        gimg_free(alloc, comp_cr);
        return GIMG_ERR_LIMIT;
      }
      chroma_size *= sizeof(uint16_t);
      use_cb = (uint16_t *)gimg_malloc(alloc, chroma_size);
      use_cr = (uint16_t *)gimg_malloc(alloc, chroma_size);
      if (!use_cb || !use_cr) {
        // Both, for the reason given where comp_cb and comp_cr are taken: the
        // arm runs when either allocation failed, and handing back only the
        // first leaked a whole subsampled plane whenever it was the one that
        // failed.
        gimg_free(alloc, comp_y);
        gimg_free(alloc, comp_cb);
        gimg_free(alloc, comp_cr);
        gimg_free(alloc, use_cb);
        gimg_free(alloc, use_cr);
        return GIMG_ERR_OOM;
      }
      for (uint32_t cb_y = 0; cb_y < ch; cb_y++) {
        uint32_t y_src = (cb_y * height) / ch;
        if (y_src >= height) {
          y_src = height - 1u;
        }
        size_t row_off = (size_t)y_src * (size_t)width;
        for (uint32_t cb_x = 0; cb_x < cw; cb_x++) {
          uint32_t x_lo = cb_x * 2u;
          uint32_t x1 = x_lo + 1u < width ? x_lo + 1u : x_lo;
          if (x_lo >= width) {
            x_lo = width - 1u;
          }
          if (x1 >= width) {
            x1 = width - 1u;
          }
          uint32_t sum_cb = (uint32_t)comp_cb[row_off + x_lo] +
              (uint32_t)comp_cb[row_off + x1];
          uint32_t sum_cr = (uint32_t)comp_cr[row_off + x_lo] +
              (uint32_t)comp_cr[row_off + x1];
          use_cb[cb_y * (size_t)cw + cb_x] = (uint16_t)((sum_cb + 1) / 2);
          use_cr[cb_y * (size_t)cw + cb_x] = (uint16_t)((sum_cr + 1) / 2);
        }
      }
      stride1 = (size_t)cw;
      stride2 = (size_t)cw;
      gimg_free(alloc, comp_cb);
      gimg_free(alloc, comp_cr);
      comp_cb = NULL;
      comp_cr = NULL;
    }
  }
  // Every component's factors, as the 8-bit path gives them. Only the first
  // three were written until 2026-11, which left a frame of nine or more
  // components with H = V = 0 for the ninth on: an SOF T.81 B.2.2 forbids,
  // and a component grid of no blocks that the non-interleaved writer read
  // past.
  if (out_h_samp && out_v_samp) {
    for (int c = 0; c < num_components; c++) {
      out_h_samp[c] = h_samp[c];
      out_v_samp[c] = v_samp[c];
    }
  }
  if (quality > 100) {
    quality = 100;
  }
  gimg_jpeg_default_quant_scaled_12bit(quality, quant_luma, quant_chroma);
  const uint8_t * h_ptr =
      (num_components == 3 && (h_samp[0] != 1 || h_samp[1] != 1)) ? h_samp
                                                                  : NULL;
  const uint8_t * v_ptr =
      (num_components == 3 && (v_samp[0] != 1 || v_samp[1] != 1)) ? v_samp
                                                                  : NULL;
  uint8_t h_max, v_max;
  gimg_jpeg_sampling_max(num_components, h_samp, v_samp, &h_max, &v_max);
  uint32_t mcu_w = (uint32_t)(8 * h_max);
  uint32_t mcu_h = (uint32_t)(8 * v_max);
  uint32_t mcu_per_row = (width + mcu_w - 1) / mcu_w;
  uint32_t mcu_per_col = (height + mcu_h - 1) / mcu_h;
  size_t blocks_per_mcu = 0;
  for (int c = 0; c < num_components; c++) {
    blocks_per_mcu += (size_t)h_samp[c] * (size_t)v_samp[c];
  }
  size_t total_blocks = 0;
  if (!gcu_safe_mul_size(
          (size_t)mcu_per_row, (size_t)mcu_per_col, &total_blocks) ||
      !gcu_safe_mul_size(total_blocks, blocks_per_mcu, &total_blocks)) {
    gimg_free(alloc, comp_y);
    if (use_cb != comp_cb) {
      gimg_free(alloc, use_cb);
    }
    if (use_cr != comp_cr) {
      gimg_free(alloc, use_cr);
    }
    if (comp_cb) {
      gimg_free(alloc, comp_cb);
    }
    if (comp_cr) {
      gimg_free(alloc, comp_cr);
    }
    jpeg_extra_planes_free(alloc, extra, num_components);
    return GIMG_ERR_LIMIT;
  }
  int16_t * coef_buf =
      (int16_t *)gimg_malloc(alloc, total_blocks * 64 * sizeof(int16_t));
  if (!coef_buf) {
    gimg_free(alloc, comp_y);
    if (use_cb != comp_cb) {
      gimg_free(alloc, use_cb);
    }
    if (use_cr != comp_cr) {
      gimg_free(alloc, use_cr);
    }
    if (comp_cb) {
      gimg_free(alloc, comp_cb);
    }
    if (comp_cr) {
      gimg_free(alloc, comp_cr);
    }
    jpeg_extra_planes_free(alloc, extra, num_components);
    return GIMG_ERR_OOM;
  }
  size_t out_blocks = 0;
  const uint16_t * comps12[GIMG_JPEG_MAX_COMPONENTS];
  size_t strides12[GIMG_JPEG_MAX_COMPONENTS];
  for (int c = 0; c < (int)GIMG_JPEG_MAX_COMPONENTS; c++) {
    comps12[c] = (c == 0) ? comp_y
        : (c == 1)        ? use_cb
        : (c == 2)        ? use_cr
                          : extra[c];
    strides12[c] = (c == 0) ? stride0
        : (c == 1)          ? stride1
        : (c == 2)          ? stride2
                            : (size_t)width;
  }
  GIMG_Result r = gimg_jpeg_progressive_fill_coef_buffer_12bit(width, height,
      num_components, comps12, strides12, h_ptr, v_ptr, out_tbl_sel,
      quant_luma, quant_chroma, fdct_method, coef_buf, &out_blocks);
  jpeg_extra_planes_free(alloc, extra, num_components);
  gimg_free(alloc, comp_y);
  if (use_cb != comp_cb) {
    gimg_free(alloc, use_cb);
  }
  if (use_cr != comp_cr) {
    gimg_free(alloc, use_cr);
  }
  // These are allocated for any frame of three or more components, not only
  // for a three-component one; freeing them only at three leaked a plane pair
  // for every wider frame.
  gimg_free(alloc, comp_cb);
  gimg_free(alloc, comp_cr);
  if (r != GIMG_OK) {
    gimg_free(alloc, coef_buf);
    return r;
  }
  if (progressive) {
    *out_coef_buffer = coef_buf;
    *out_total_blocks = out_blocks;
    *out_width = width;
    *out_height = height;
    *out_num_components = num_components;
    return GIMG_OK;
  }
  unsigned char * scan_data = NULL;
  size_t scan_size = 0;
  if (arithmetic) {
    // T.81 Annex D.  The coder is the same at either precision: it codes binary
    // decisions about coefficient magnitudes, and a wider coefficient simply
    // makes the magnitude chain longer.
    r = gimg_jpeg_encode_arith_scan_from_coef_buffer(width, height,
        num_components, coef_buf, out_blocks, h_samp, v_samp, out_tbl_sel,
        cond, alloc, restart_interval, 0, &scan_data, &scan_size);
  }
  else {
    // T.81 Annex F: baseline sequential uses DC table for DC then AC table for
    // AC 1..63 per block.
    r = gimg_jpeg_encode_baseline_scan_from_coef_buffer_extended(width, height,
        num_components, coef_buf, out_blocks, h_samp, v_samp, out_tbl_sel,
        alloc, restart_interval, &scan_data, &scan_size);
  }
  gimg_free(alloc, coef_buf);
  if (r != GIMG_OK || (!scan_data && !(arithmetic && scan_size == 0))) {
    return (r != GIMG_OK) ? r : GIMG_ERR_OOM;
  }
  *out_scan_data = scan_data;
  *out_scan_size = scan_size;
  *out_width = width;
  *out_height = height;
  *out_num_components = num_components;
  return GIMG_OK;
}

/**
 * Free the planes a frame's components were built into.
 *
 * Every plane is owned by jpeg_raster_to_scan_data - a subsampled chrominance
 * plane replaces the full-size one rather than living beside it - so one loop
 * releases the lot, whatever Nf is.
 */
static void jpeg_planes_free(
    const GIMG_Allocator * alloc, unsigned char ** plane, int count) {
  for (int c = 0; c < count; c++) {
    gimg_free(alloc, plane[c]);
    plane[c] = NULL;
  }
}

/**
 * Encode a raster to scan data (sequential) or to a coefficient buffer.
 *
 * When !progressive: allocates *out_scan_data; caller frees.  When progressive:
 * allocates *out_coef_buffer (out_total_blocks * 64 int16_t); caller frees.
 * Accepts GRAY8, RGB/RGBA 8-bit, GRAY12, RGB 12-bit and CMYK8.
 * *out_precision is set to 8 or 12.
 *
 * The components are held in one array of planes rather than in comp_y /
 * comp_cb / comp_cr, because T.81 B.2.2 counts components from 1 to 255 and
 * nothing below this line cares which color they carry: the DCT, the
 * quantizer and the entropy coder see a list of planes and a list of sampling
 * factors.  Naming three of them after YCbCr was what kept a four-component
 * frame out.
 *
 * @param cmyk_transform  For a four-component raster, the Adobe APP14 transform
 *                        to write: 0 for CMYK (the components go out as they
 *                        came in) or 2 for YCCK (T.81 has no opinion; see
 *                        jpeg_cmyk_to_ycck).
 * @param out_adobe_transform  Out: the transform actually used, or -1 when the
 *                        frame needs no Adobe marker.
 */
GIMG_NODISCARD static GIMG_Result jpeg_raster_to_scan_data(const GIMG_Allocator * alloc,
    const GIMG_Raster * raster, unsigned quality, unsigned chroma_subsampling,
    bool progressive, bool arithmetic, const jpeg_arith_cond_t * cond,
    uint16_t restart_interval,
    unsigned fdct_method, unsigned quant_method, unsigned cmyk_transform,
    unsigned char ** out_scan_data,
    size_t * out_scan_size, int16_t ** out_coef_buffer,
    size_t * out_total_blocks, uint16_t quant_luma[GIMG_JPEG_DQT_ENTRIES],
    uint16_t quant_chroma[GIMG_JPEG_DQT_ENTRIES], uint32_t * out_width,
    uint32_t * out_height, int * out_num_components,
    uint8_t out_h_samp[GIMG_JPEG_MAX_COMPONENTS],
    uint8_t out_v_samp[GIMG_JPEG_MAX_COMPONENTS],
    uint8_t out_tbl_sel[GIMG_JPEG_MAX_COMPONENTS], int * out_precision,
    int * out_adobe_transform) {
  if (!alloc || !raster || !out_width || !out_height || !out_num_components ||
      !out_precision) {
    return GIMG_ERR_INTERNAL;
  }
  if (!progressive && (!out_scan_data || !out_scan_size)) {
    return GIMG_ERR_INTERNAL;
  }
  if (progressive && (!out_coef_buffer || !out_total_blocks)) {
    return GIMG_ERR_INTERNAL;
  }
  if (out_scan_data) {
    *out_scan_data = NULL;
  }
  if (out_scan_size) {
    *out_scan_size = 0;
  }
  if (out_coef_buffer) {
    *out_coef_buffer = NULL;
  }
  if (out_total_blocks) {
    *out_total_blocks = 0;
  }
  if (out_adobe_transform) {
    *out_adobe_transform = -1;
  }
  *out_precision = 8;
  uint32_t width = gimg_raster_width(raster);
  uint32_t height = gimg_raster_height(raster);
  const GIMG_Pixel_Format * fmt = gimg_raster_format(raster);
  if (!fmt || width == 0 || height == 0 || width > GIMG_JPEG_MAX_DIMENSION ||
      height > GIMG_JPEG_MAX_DIMENSION) {
    return GIMG_ERR_UNSUPPORTED;
  }
  int num_components = 0;
  int precision = 8;
  if (fmt->channel_model == GIMG_CHANNEL_GRAY && fmt->channel_count == 1 &&
      fmt->bits_per_channel[0] == 8) {
    num_components = 1;
  }
  else if ((fmt->channel_model == GIMG_CHANNEL_RGB ||
               fmt->channel_model == GIMG_CHANNEL_RGBA) &&
      fmt->channel_count >= 3 && fmt->bits_per_channel[0] == 8 &&
      fmt->layout == GIMG_LAYOUT_INTERLEAVED) {
    num_components = 3;
  }
  else if (fmt->channel_model == GIMG_CHANNEL_CMYK &&
      fmt->channel_count == 4 && fmt->bits_per_channel[0] == 8 &&
      fmt->layout == GIMG_LAYOUT_INTERLEAVED) {
    num_components = 4;
  }
  else if (fmt->channel_model == GIMG_CHANNEL_UNKNOWN &&
      fmt->channel_count >= 1 && fmt->bits_per_channel[0] == 8 &&
      fmt->layout == GIMG_LAYOUT_INTERLEAVED) {
    // Channels with no color meaning: T.81 B.2.2 allows Nf from 1 to 255 and
    // says nothing about what the components are, so they are written as they
    // came in.  This is libjpeg's JCS_UNKNOWN.
    num_components = (int)fmt->channel_count;
  }
  else if (fmt->channel_model == GIMG_CHANNEL_GRAY && fmt->channel_count == 1 &&
      fmt->bits_per_channel[0] == 16) {
    // A 16-bit raster is converted to 12-bit before this point (T.81 has no
    // 16-bit DCT frame).  Reaching here means that conversion did not happen.
    return GIMG_ERR_UNSUPPORTED;
  }
  else if ((fmt->channel_model == GIMG_CHANNEL_RGB ||
               fmt->channel_model == GIMG_CHANNEL_RGBA) &&
      fmt->channel_count >= 3 && fmt->bits_per_channel[0] == 16 &&
      fmt->layout == GIMG_LAYOUT_INTERLEAVED) {
    return GIMG_ERR_UNSUPPORTED; // See above: converted to 12-bit earlier.
  }
  else if (fmt->channel_model == GIMG_CHANNEL_GRAY && fmt->channel_count == 1 &&
      fmt->bits_per_channel[0] == 12) {
    num_components = 1;
    precision = 12;
  }
  else if ((fmt->channel_model == GIMG_CHANNEL_RGB ||
               fmt->channel_model == GIMG_CHANNEL_RGBA) &&
      fmt->channel_count >= 3 && fmt->bits_per_channel[0] == 12 &&
      fmt->layout == GIMG_LAYOUT_INTERLEAVED) {
    num_components = 3;
    precision = 12;
  }
  else if ((fmt->channel_model == GIMG_CHANNEL_CMYK ||
               fmt->channel_model == GIMG_CHANNEL_UNKNOWN) &&
      fmt->channel_count >= 1 && fmt->bits_per_channel[0] == 12 &&
      fmt->layout == GIMG_LAYOUT_INTERLEAVED) {
    // T.81 Table B.2 allows P = 12 in a DCT frame and B.2.2 allows Nf from 1
    // to 255; the two are independent, so this is as legal as the eight-bit
    // form and is what a twelve-bit CMYK file loads and saves back through.
    num_components = (int)fmt->channel_count;
    precision = 12;
  }
  else {
    return GIMG_ERR_UNSUPPORTED;
  }
  if (precision == 12) {
    *out_precision = 12;
    // A four-component frame needs its Adobe marker at either precision; see
    // the note below.
    if (out_adobe_transform && num_components == 4 &&
        fmt->channel_model == GIMG_CHANNEL_CMYK) {
      *out_adobe_transform = (cmyk_transform == 2u) ? 2 : 0;
    }
    else if (out_adobe_transform && num_components == 3 &&
        fmt->channel_model == GIMG_CHANNEL_UNKNOWN) {
      *out_adobe_transform = 0; // see below: three components must say so
    }
    return jpeg_raster_to_scan_data_12bit(alloc, raster, quality,
        chroma_subsampling, progressive, arithmetic, cond, fdct_method,
        restart_interval, out_scan_data,
        out_scan_size, out_coef_buffer, out_total_blocks, quant_luma,
        quant_chroma, out_width, out_height, out_num_components, out_h_samp,
        out_v_samp, out_tbl_sel);
  }
  // A four-component frame is CMYK unless the caller asked for the YCCK
  // transform; either way it needs an Adobe APP14 marker, because that marker
  // is the only thing in the file that says which (see jdapimin.c, and the
  // color section of documentation/formats/jpeg.md).
  int adobe_transform = -1;
  if (num_components == 4 && fmt->channel_model == GIMG_CHANNEL_CMYK) {
    adobe_transform = (cmyk_transform == 2u) ? 2 : 0;
  }
  else if (num_components == 3 &&
      fmt->channel_model == GIMG_CHANNEL_UNKNOWN) {
    // Three components with no color meaning still go out unchanged, and
    // three components is the one count where a decoder will otherwise guess:
    // RGB and YCbCr are both three, and without a marker the convention is
    // YCbCr (jdapimin.c, and jpeg_frame_is_rgb here).  An Adobe APP14 with
    // transform 0 says "not YCbCr", which is how the lossless writer marks the
    // same thing, and without it such a frame does not survive a round trip.
    adobe_transform = 0;
  }

  // Planes, all owned by this function and all freed through jpeg_planes_free.
  unsigned char * plane[GIMG_JPEG_MAX_COMPONENTS];
  size_t plane_stride[GIMG_JPEG_MAX_COMPONENTS];
  uint8_t h_samp[GIMG_JPEG_MAX_COMPONENTS];
  uint8_t v_samp[GIMG_JPEG_MAX_COMPONENTS];
  uint8_t tbl_sel[GIMG_JPEG_MAX_COMPONENTS];
  for (int c = 0; c < (int)GIMG_JPEG_MAX_COMPONENTS; c++) {
    plane[c] = NULL;
    plane_stride[c] = 0;
    h_samp[c] = 1;
    v_samp[c] = 1;
    tbl_sel[c] = (uint8_t)(c == 0 ? 0 : 1);
  }
  // T.81 B.2.2/B.2.3 leave Tq, Td and Ta free per component; these are
  // libjpeg's choices (jcparam.c jpeg_set_colorspace), and they are what makes
  // a CMYK frame use one table set throughout while YCCK keeps the chroma set
  // for its two chrominance components only.
  if (fmt->channel_model == GIMG_CHANNEL_UNKNOWN) {
    // No component of such a frame is chrominance, so none of them wants the
    // chrominance tables; libjpeg gives every JCS_UNKNOWN component table 0.
    for (int c = 0; c < num_components; c++) {
      tbl_sel[c] = 0;
    }
  }
  else if (num_components == 4) {
    if (adobe_transform == 2) {
      tbl_sel[0] = 0;
      tbl_sel[1] = 1;
      tbl_sel[2] = 1;
      tbl_sel[3] = 0;
    }
    else {
      tbl_sel[0] = tbl_sel[1] = tbl_sel[2] = tbl_sel[3] = 0;
    }
  }

  size_t comp_size = 0;
  if (!gcu_safe_mul_size((size_t)width, (size_t)height, &comp_size)) {
    return GIMG_ERR_LIMIT;
  }
  for (int c = 0; c < num_components; c++) {
    plane[c] = (unsigned char *)gimg_malloc(alloc, comp_size);
    if (!plane[c]) {
      jpeg_planes_free(alloc, plane, num_components);
      return GIMG_ERR_OOM;
    }
    plane_stride[c] = (size_t)width;
  }

  size_t stride_bytes = gimg_raster_stride_bytes(raster);
  const unsigned char * pixels =
      (const unsigned char *)gimg_raster_pixels_const(raster);
  if (!pixels) {
    jpeg_planes_free(alloc, plane, num_components);
    return GIMG_ERR_UNSUPPORTED;
  }
  size_t bpp = gimg_raster_bytes_per_pixel(fmt);
  if (num_components == 1) {
    for (uint32_t y = 0; y < height; y++) {
      const unsigned char * row = pixels + y * stride_bytes;
      for (uint32_t x = 0; x < width; x++) {
        plane[0][y * (size_t)width + x] = row[x * bpp];
      }
    }
  }
  else if (num_components == 3 && fmt->channel_model != GIMG_CHANNEL_UNKNOWN) {
    // Color, and only color, becomes YCbCr. Three components of no meaning
    // used to come here too: they were converted as though they were RGB and
    // then marked by the Adobe transform 0 below as *not* YCbCr, so a reader
    // took the converted values for the samples and every one of them came
    // back changed (by 42 on average on a smooth test picture). They go out
    // unchanged with the other UNKNOWN counts, below, as the lossless writer
    // and the 12-bit path already sent them.
    for (uint32_t y = 0; y < height; y++) {
      const unsigned char * row = pixels + y * stride_bytes;
      for (uint32_t x = 0; x < width; x++) {
        uint8_t r = row[x * bpp + 0];
        uint8_t g = row[x * bpp + 1];
        uint8_t b = row[x * bpp + 2];
        uint8_t yv, cb, cr;
        jpeg_rgb_to_ycbcr(r, g, b, &yv, &cb, &cr);
        plane[0][y * (size_t)width + x] = yv;
        plane[1][y * (size_t)width + x] = cb;
        plane[2][y * (size_t)width + x] = cr;
      }
    }
  }
  else if (fmt->channel_model == GIMG_CHANNEL_UNKNOWN) {
    for (uint32_t y = 0; y < height; y++) {
      const unsigned char * row = pixels + y * stride_bytes;
      for (uint32_t x = 0; x < width; x++) {
        for (int c = 0; c < num_components; c++) {
          plane[c][y * (size_t)width + x] =
              row[x * bpp + (size_t)c];
        }
      }
    }
  }
  else {
    // Four components.  For transform 0 the samples go out exactly as they came
    // in - that is what the decoder's raw-CMYK path (jdcolor.c null_convert)
    // reads back, so a load/save round trip is the identity.  For transform 2
    // the first three become YCbCr of the complement, which is what
    // jpeg_emit_four_component undoes on the way in.
    for (uint32_t y = 0; y < height; y++) {
      const unsigned char * row = pixels + y * stride_bytes;
      for (uint32_t x = 0; x < width; x++) {
        uint8_t cc = row[x * bpp + 0];
        uint8_t mm = row[x * bpp + 1];
        uint8_t yy = row[x * bpp + 2];
        uint8_t kk = row[x * bpp + 3];
        if (adobe_transform == 2) {
          uint8_t yv, cb, cr;
          jpeg_rgb_to_ycbcr((uint8_t)(255 - cc), (uint8_t)(255 - mm),
              (uint8_t)(255 - yy), &yv, &cb, &cr);
          plane[0][y * (size_t)width + x] = yv;
          plane[1][y * (size_t)width + x] = cb;
          plane[2][y * (size_t)width + x] = cr;
        }
        else {
          plane[0][y * (size_t)width + x] = cc;
          plane[1][y * (size_t)width + x] = mm;
          plane[2][y * (size_t)width + x] = yy;
        }
        plane[3][y * (size_t)width + x] = kk;
      }
    }
  }

  // Chroma subsampling applies to components 1 and 2 only, and only when the
  // frame actually has chrominance there: three-component YCbCr, or the YCCK
  // form of a four-component frame.  A raw CMYK frame has no chrominance and
  // libjpeg does not subsample one either (jcparam.c gives all four 1x1).
  int has_chroma = (fmt->channel_model != GIMG_CHANNEL_UNKNOWN) &&
      ((num_components == 3) || (adobe_transform == 2));
  if (has_chroma && chroma_subsampling != CHROMA_444) {
    uint32_t cw = 0, ch = 0;
    if (chroma_subsampling == CHROMA_420) {
      // T.81 Annex A: expand chroma to fill integral DCT blocks
      // (output_cols = width_in_blocks*8).
      uint32_t mcu_per_row = (width + 15u) / 16u;
      cw = 8u * mcu_per_row;
      ch = (height + 1u) / 2u;
      if (ch == 0u) {
        ch = 1u;
      }
      h_samp[0] = 2;
      v_samp[0] = 2;
    }
    else {
      // 4:2:2: 2x1 horizontal, 8x1 vertical (one Cb 8x8 block per 16x8 MCU).
      uint32_t mcu_per_row = (width + 15u) / 16u;
      uint32_t mcu_per_col = (height + 7u) / 8u;
      cw = 8u * mcu_per_row;
      ch = 8u * mcu_per_col;
      h_samp[0] = 2;
      v_samp[0] = 1;
    }
    h_samp[1] = 1;
    h_samp[2] = 1;
    v_samp[1] = 1;
    v_samp[2] = 1;
    if (num_components == 4) {
      // T.81 A.1.1: K is not chrominance, so it keeps the luminance grid; this
      // is libjpeg's YCCK layout as well.
      h_samp[3] = h_samp[0];
      v_samp[3] = v_samp[0];
    }
    size_t chroma_size = 0;
    if (!gcu_safe_mul_size((size_t)cw, (size_t)ch, &chroma_size)) {
      jpeg_planes_free(alloc, plane, num_components);
      return GIMG_ERR_LIMIT;
    }
    unsigned char * sub[2] = {NULL, NULL};
    sub[0] = (unsigned char *)gimg_malloc(alloc, chroma_size);
    sub[1] = (unsigned char *)gimg_malloc(alloc, chroma_size);
    if (!sub[0] || !sub[1]) {
      gimg_free(alloc, sub[0]);
      gimg_free(alloc, sub[1]);
      jpeg_planes_free(alloc, plane, num_components);
      return GIMG_ERR_OOM;
    }
    if (chroma_subsampling == CHROMA_420) {
      for (uint32_t cb_y = 0; cb_y < ch; cb_y++) {
        uint32_t y_lo = cb_y * 2u;
        uint32_t y1 = y_lo + 1u < height ? y_lo + 1u : y_lo;
        if (y_lo >= height) {
          y_lo = height - 1u;
        }
        if (y1 >= height) {
          y1 = height - 1u;
        }
        for (uint32_t cb_x = 0; cb_x < cw; cb_x++) {
          uint32_t x_lo = cb_x * 2u;
          uint32_t x1 = x_lo + 1u < width ? x_lo + 1u : x_lo;
          if (x_lo >= width) {
            x_lo = width - 1u;
          }
          if (x1 >= width) {
            x1 = width - 1u;
          }
          // Ordered-dither rounding for 2x2 box: bias 1,2,1,2 per column
          // (T.81 does not specify the filter).
          unsigned bias = 1u + (cb_x % 2u);
          for (int k = 0; k < 2; k++) {
            const unsigned char * src = plane[1 + k];
            unsigned sum = (unsigned)src[y_lo * (size_t)width + x_lo] +
                (unsigned)src[y_lo * (size_t)width + x1] +
                (unsigned)src[y1 * (size_t)width + x_lo] +
                (unsigned)src[y1 * (size_t)width + x1];
            sub[k][cb_y * (size_t)cw + cb_x] = (unsigned char)((sum + bias) / 4);
          }
        }
      }
    }
    else {
      for (uint32_t cb_y = 0; cb_y < ch; cb_y++) {
        uint32_t y_src = (cb_y * height) / ch;
        if (y_src >= height) {
          y_src = height - 1u;
        }
        size_t row_off = (size_t)y_src * (size_t)width;
        for (uint32_t cb_x = 0; cb_x < cw; cb_x++) {
          uint32_t x_lo = cb_x * 2u;
          uint32_t x1 = x_lo + 1u < width ? x_lo + 1u : x_lo;
          if (x_lo >= width) {
            x_lo = width - 1u;
          }
          if (x1 >= width) {
            x1 = width - 1u;
          }
          for (int k = 0; k < 2; k++) {
            const unsigned char * src = plane[1 + k];
            unsigned sum = (unsigned)src[row_off + x_lo] +
                (unsigned)src[row_off + x1];
            sub[k][cb_y * (size_t)cw + cb_x] = (unsigned char)((sum + 1) / 2);
          }
        }
      }
    }
    for (int k = 0; k < 2; k++) {
      gimg_free(alloc, plane[1 + k]);
      plane[1 + k] = sub[k];
      plane_stride[1 + k] = (size_t)cw;
    }
  }

  if (out_h_samp && out_v_samp) {
    for (int c = 0; c < num_components; c++) {
      out_h_samp[c] = h_samp[c];
      out_v_samp[c] = v_samp[c];
    }
  }
  if (out_tbl_sel) {
    for (int c = 0; c < num_components; c++) {
      out_tbl_sel[c] = tbl_sel[c];
    }
  }
  if (out_adobe_transform) {
    *out_adobe_transform = adobe_transform;
  }

  if (quality > 100) {
    quality = 100;
  }
  gimg_jpeg_default_quant_scaled(quality, quant_luma, quant_chroma);
  int any_subsampled = 0;
  for (int c = 0; c < num_components; c++) {
    if (h_samp[c] != 1 || v_samp[c] != 1) {
      any_subsampled = 1;
    }
  }
  const uint8_t * h_ptr = any_subsampled ? h_samp : NULL;
  const uint8_t * v_ptr = any_subsampled ? v_samp : NULL;
  const uint8_t * tbl_ptr = tbl_sel;
  GIMG_Result r;
  uint8_t h_max, v_max;
  gimg_jpeg_sampling_max(num_components, h_samp, v_samp, &h_max, &v_max);
  uint32_t mcu_w = (uint32_t)(8 * h_max);
  uint32_t mcu_h = (uint32_t)(8 * v_max);
  uint32_t mcu_per_row = (width + mcu_w - 1) / mcu_w;
  uint32_t mcu_per_col = (height + mcu_h - 1) / mcu_h;
  size_t blocks_per_mcu = 0;
  for (int c = 0; c < num_components; c++) {
    blocks_per_mcu += (size_t)h_samp[c] * (size_t)v_samp[c];
  }
  size_t total_blocks = 0;
  if (!gcu_safe_mul_size(
          (size_t)mcu_per_row, (size_t)mcu_per_col, &total_blocks) ||
      !gcu_safe_mul_size(total_blocks, blocks_per_mcu, &total_blocks)) {
    jpeg_planes_free(alloc, plane, num_components);
    return GIMG_ERR_LIMIT;
  }
  int16_t * coef_buf =
      (int16_t *)gimg_malloc(alloc, total_blocks * 64 * sizeof(int16_t));
  if (!coef_buf) {
    jpeg_planes_free(alloc, plane, num_components);
    return GIMG_ERR_OOM;
  }
  // The sequential path uses the same coefficient buffer as the progressive
  // one, so that the two decode to identical pixels and only the scan order
  // differs.
  {
    const unsigned char * comps[GIMG_JPEG_MAX_COMPONENTS];
    for (int c = 0; c < (int)GIMG_JPEG_MAX_COMPONENTS; c++) {
      comps[c] = plane[c];
    }
    size_t filled = total_blocks;
    r = gimg_jpeg_progressive_fill_coef_buffer(width, height, num_components,
        comps, plane_stride, h_ptr, v_ptr, tbl_ptr, quant_luma, quant_chroma,
        fdct_method, quant_method, coef_buf, &filled);
    jpeg_planes_free(alloc, plane, num_components);
    if (r != GIMG_OK) {
      gimg_free(alloc, coef_buf);
      return r;
    }
    total_blocks = filled;
  }
  if (progressive) {
    *out_coef_buffer = coef_buf;
    *out_total_blocks = total_blocks;
    *out_width = width;
    *out_height = height;
    *out_num_components = num_components;
    return GIMG_OK;
  }
  unsigned char * scan_data = NULL;
  size_t scan_size = 0;
  if (arithmetic) {
    // T.81 Annex D in place of Annex F; the coefficients are the same.
    r = gimg_jpeg_encode_arith_scan_from_coef_buffer(width, height,
        num_components, coef_buf, total_blocks, h_ptr, v_ptr, tbl_ptr, cond,
        alloc, restart_interval, 0, &scan_data, &scan_size);
  }
  else {
    r = gimg_jpeg_encode_baseline_scan_from_coef_buffer(width, height,
        num_components, coef_buf, total_blocks, h_ptr, v_ptr, tbl_ptr, alloc,
        restart_interval, &scan_data, &scan_size);
  }
  gimg_free(alloc, coef_buf);
  // An arithmetic scan of zero bytes is a real answer, not a failed
  // allocation: T.81 D.1.8 drops trailing zero bytes on the grounds that a
  // decoder past the end of the data supplies zeros anyway (D.2.9), so a
  // frame whose every decision is the more probable symbol - a 1x1 image,
  // say - needs no bytes at all.  libjpeg writes none for the same file.
  if (r != GIMG_OK || (!scan_data && !(arithmetic && scan_size == 0))) {
    return (r != GIMG_OK) ? r : GIMG_ERR_OOM;
  }
  *out_scan_data = scan_data;
  *out_scan_size = scan_size;
  *out_width = width;
  *out_height = height;
  *out_num_components = num_components;
  return GIMG_OK;
}

/** Copy raster to a contiguous strip for EXIF uncompressed thumbnail (format
 * 1). Supports GRAY8 and RGB/RGBA 8-bit; output is 1 or 3 bytes per pixel.
 * Caller frees *out_strip. */
GIMG_NODISCARD static GIMG_Result jpeg_raster_to_uncompressed_strip(
    const GIMG_Allocator * alloc, const GIMG_Raster * raster,
    unsigned char ** out_strip, size_t * out_size, uint32_t * out_width,
    uint32_t * out_height, uint16_t * out_samples_per_pixel) {
  if (!alloc || !raster || !out_strip || !out_size || !out_width ||
      !out_height || !out_samples_per_pixel) {
    return GIMG_ERR_INTERNAL;
  }
  *out_strip = NULL;
  *out_size = 0;
  uint32_t width = gimg_raster_width(raster);
  uint32_t height = gimg_raster_height(raster);
  const GIMG_Pixel_Format * fmt = gimg_raster_format(raster);
  if (!fmt || width == 0 || height == 0) {
    return GIMG_ERR_UNSUPPORTED;
  }
  int samples = 0;
  if (fmt->channel_model == GIMG_CHANNEL_GRAY && fmt->channel_count == 1 &&
      fmt->bits_per_channel[0] == 8) {
    samples = 1;
  }
  else if ((fmt->channel_model == GIMG_CHANNEL_RGB ||
               fmt->channel_model == GIMG_CHANNEL_RGBA) &&
      fmt->channel_count >= 3 && fmt->bits_per_channel[0] == 8 &&
      fmt->layout == GIMG_LAYOUT_INTERLEAVED) {
    samples = 3;
  }
  else {
    return GIMG_ERR_UNSUPPORTED;
  }
  size_t strip_size;
  if (!gcu_safe_mul_size((size_t)width, (size_t)height, &strip_size) ||
      !gcu_safe_mul_size(strip_size, (size_t)samples, &strip_size)) {
    return GIMG_ERR_LIMIT;
  }
  unsigned char * strip = (unsigned char *)gimg_malloc(alloc, strip_size);
  if (!strip) {
    return GIMG_ERR_OOM;
  }
  size_t stride_bytes = gimg_raster_stride_bytes(raster);
  const unsigned char * pixels =
      (const unsigned char *)gimg_raster_pixels_const(raster);
  if (!pixels) {
    gimg_free(alloc, strip);
    return GIMG_ERR_UNSUPPORTED;
  }
  size_t bpp = gimg_raster_bytes_per_pixel(fmt);
  size_t out_bpp = (size_t)samples;
  for (uint32_t y = 0; y < height; y++) {
    const unsigned char * row = pixels + y * stride_bytes;
    for (uint32_t x = 0; x < width; x++) {
      for (int c = 0; c < samples; c++) {
        strip[(y * (size_t)width + x) * out_bpp + (size_t)c] =
            row[x * bpp + (size_t)c];
      }
    }
  }
  *out_strip = strip;
  *out_size = strip_size;
  *out_width = width;
  *out_height = height;
  *out_samples_per_pixel = (uint16_t)samples;
  return GIMG_OK;
}

/** Write DRI segment (restart interval in MCUs). Ri=0 means no restarts. */
GIMG_NODISCARD static GIMG_Result jpeg_write_dri(
    GIMG_Stream * stream, uint16_t restart_interval, size_t * out_n) {
  if (restart_interval == 0) {
    return GIMG_OK;
  }
  size_t n = (out_n ? *out_n : 0);
  GIMG_Result r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_DRI, &n);
  if (r != GIMG_OK) {
    return r;
  }
  r = jpeg_write_u16(stream, 4, &n); // length: 2 + 2 payload
  if (r != GIMG_OK) {
    return r;
  }
  r = jpeg_write_u16(stream, restart_interval, &n);
  if (r != GIMG_OK) {
    return r;
  }
  if (out_n) {
    *out_n = n;
  }
  return GIMG_OK;
}

/** Write one DHT segment containing a single table (T.81 B.2.4). */
GIMG_NODISCARD static GIMG_Result jpeg_write_one_dht(GIMG_Stream * stream, unsigned char tc_th,
    const unsigned char bits[16], const unsigned char * vals, int nvals,
    size_t * out_n) {
  size_t payload_len = (size_t)(1 + 16 + nvals);
  uint16_t segment_len = (uint16_t)(2 + payload_len);
  GIMG_Result r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_DHT, out_n);
  if (r != GIMG_OK) {
    return r;
  }
  r = jpeg_write_u16(stream, segment_len, out_n);
  if (r != GIMG_OK) {
    return r;
  }
  size_t w = 0;
  unsigned char tc_th_byte = (unsigned char)tc_th;
  r = gimg_stream_write(stream, &tc_th_byte, 1, &w);
  if (r != GIMG_OK) {
    return r;
  }
  if (out_n) {
    *out_n += w;
  }
  w = 0;
  r = gimg_stream_write(stream, bits, 16, &w);
  if (r != GIMG_OK) {
    return r;
  }
  if (out_n) {
    *out_n += w;
  }
  w = 0;
  r = gimg_stream_write(stream, vals, (size_t)nvals, &w);
  if (r != GIMG_OK) {
    return r;
  }
  if (out_n) {
    *out_n += w;
  }
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_jpeg_write_standard_dht(
    GIMG_Stream * stream, size_t * out_bytes_written) {
  size_t total = 0;
  GIMG_Result r = jpeg_write_one_dht(
      stream, 0x00, gimg_jpeg_std_dc_lum_bits, gimg_jpeg_std_dc_lum_vals, 12,
      &total);
  if (r != GIMG_OK) {
    return r;
  }
  r = jpeg_write_one_dht(stream, 0x10, gimg_jpeg_std_ac_lum_bits,
      gimg_jpeg_std_ac_lum_vals, GIMG_JPEG_STD_AC_LUM_VALS, &total);
  if (r != GIMG_OK) {
    return r;
  }
  r = jpeg_write_one_dht(
      stream, 0x01, gimg_jpeg_std_dc_chr_bits, gimg_jpeg_std_dc_chr_vals, 12,
      &total);
  if (r != GIMG_OK) {
    return r;
  }
  r = jpeg_write_one_dht(stream, 0x11, gimg_jpeg_std_ac_chr_bits,
      gimg_jpeg_std_ac_chr_vals, GIMG_JPEG_STD_AC_CHR_VALS, &total);
  if (r != GIMG_OK) {
    return r;
  }
  if (out_bytes_written) {
    *out_bytes_written = total;
  }
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_jpeg_write_standard_dht_extended(
    GIMG_Stream * stream, size_t * out_bytes_written) {
  size_t total = 0;
  GIMG_Result r = jpeg_write_one_dht(stream, 0x00, gimg_jpeg_ext_dc_lum_bits,
      gimg_jpeg_ext_dc_lum_vals, GIMG_JPEG_EXT_DC_VALS, &total);
  if (r != GIMG_OK) {
    return r;
  }
  r = jpeg_write_one_dht(stream, 0x10, gimg_jpeg_ext_ac_lum_bits,
      gimg_jpeg_ext_ac_lum_vals, GIMG_JPEG_EXT_AC_VALS, &total);
  if (r != GIMG_OK) {
    return r;
  }
  r = jpeg_write_one_dht(stream, 0x01, gimg_jpeg_ext_dc_chr_bits,
      gimg_jpeg_ext_dc_chr_vals, GIMG_JPEG_EXT_DC_VALS, &total);
  if (r != GIMG_OK) {
    return r;
  }
  r = jpeg_write_one_dht(stream, 0x11, gimg_jpeg_ext_ac_chr_bits,
      gimg_jpeg_ext_ac_chr_vals, GIMG_JPEG_EXT_AC_VALS, &total);
  if (r != GIMG_OK) {
    return r;
  }
  if (out_bytes_written) {
    *out_bytes_written = total;
  }
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_jpeg_write_ac_refine_dht(
    GIMG_Stream * stream, size_t * out_bytes_written) {
  size_t total = 0;
  // Th=2 (table 2) so SOS Ta=2 selects this refinement table (T.81 B.2.4).
  GIMG_Result r = jpeg_write_one_dht(stream, 0x12, gimg_jpeg_std_ac_refine_bits,
      gimg_jpeg_std_ac_refine_vals, GIMG_JPEG_AC_REFINE_VALS, &total);
  if (r != GIMG_OK) {
    return r;
  }
  if (out_bytes_written) {
    *out_bytes_written = total;
  }
  return GIMG_OK;
}

/** 8-bit DQT payload: 1 byte (Pq<<4|Tq) + 64 bytes = 65 (T.81 B.2.4.1). */
#define GIMG_JPEG_DQT_8BIT_PAYLOAD 65
/** Write 16-bit DQT (Pq=1): payload 1 + 64*2 = 129 bytes; segment length 131.
 */
#define GIMG_JPEG_DQT_16BIT_PAYLOAD 129

/** Write one 8-bit DQT segment: marker, length (2+65), then exactly 65 payload
 * bytes (T.81 B.2.4). */
GIMG_NODISCARD static GIMG_Result jpeg_write_dqt_8bit_segment(GIMG_Stream * stream,
    const unsigned char payload[GIMG_JPEG_DQT_8BIT_PAYLOAD], size_t * out_n) {
  GIMG_Result r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_DQT, out_n);
  if (r != GIMG_OK) {
    return r;
  }
  r = jpeg_write_u16(stream, (uint16_t)(2 + GIMG_JPEG_DQT_8BIT_PAYLOAD), out_n);
  if (r != GIMG_OK) {
    return r;
  }
  size_t written = 0;
  r = gimg_stream_write(stream, payload, GIMG_JPEG_DQT_8BIT_PAYLOAD, &written);
  if (out_n) {
    *out_n += written;
  }
  return r;
}

GIMG_NODISCARD static GIMG_Result jpeg_write_dqt_16bit(GIMG_Stream * stream,
    int num_components, const uint8_t * tbl_sel,
    const uint16_t quant_luma[GIMG_JPEG_DQT_ENTRIES],
    const uint16_t quant_chroma[GIMG_JPEG_DQT_ENTRIES], size_t * out_n) {
  size_t n = (out_n ? *out_n : 0);
  GIMG_Result r;
  size_t written = 0;
  unsigned char dqt0[GIMG_JPEG_DQT_16BIT_PAYLOAD];
  dqt0[0] = 0x10; // Pq=1, Tq=0
  for (int z = 0; z < 64; z++) {
    uint16_t v = quant_luma[gimg_jpeg_zigzag[z]];
    dqt0[1 + z * 2] = (unsigned char)(v >> 8);
    dqt0[2 + z * 2] = (unsigned char)(v & 0xFF);
  }
  r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_DQT, &n);
  if (r != GIMG_OK) {
    return r;
  }
  r = jpeg_write_u16(stream, 2 + GIMG_JPEG_DQT_16BIT_PAYLOAD, &n);
  if (r != GIMG_OK) {
    return r;
  }
  r = gimg_stream_write(stream, dqt0, sizeof(dqt0), &written);
  if (r != GIMG_OK) {
    return r;
  }
  n += written;
  // T.81 B.2.4.1: a table is written because a component names it.
  if (gimg_jpeg_uses_second_table(tbl_sel, num_components)) {
    unsigned char dqt1[GIMG_JPEG_DQT_16BIT_PAYLOAD];
    dqt1[0] = 0x11; // Pq=1, Tq=1
    for (int z = 0; z < 64; z++) {
      uint16_t v = quant_chroma[gimg_jpeg_zigzag[z]];
      dqt1[1 + z * 2] = (unsigned char)(v >> 8);
      dqt1[2 + z * 2] = (unsigned char)(v & 0xFF);
    }
    r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_DQT, &n);
    if (r != GIMG_OK) {
      return r;
    }
    r = jpeg_write_u16(stream, 2 + GIMG_JPEG_DQT_16BIT_PAYLOAD, &n);
    if (r != GIMG_OK) {
      return r;
    }
    r = gimg_stream_write(stream, dqt1, sizeof(dqt1), &written);
    if (r != GIMG_OK) {
      return r;
    }
    n += written;
  }
  if (out_n) {
    *out_n = n;
  }
  return GIMG_OK;
}

/** Write DQT, [DRI if restart_interval>0], the frame header, the table
 * specifications, SOS, scan data and EOI (SOF before DHT to match common
 * decoders). Does not free scan_data.
 *
 * With Huffman coding the frame is SOF0 at 8-bit or SOF1 at 12-bit and the
 * tables are DHT; with arithmetic coding (T.81 Annex D) it is SOF9 at either
 * precision and the tables are DAC. */
/**
 * Write a hierarchical sequence (T.81 B.3.1, Annex J).
 *
 * The order is the one Figure B.13 gives: tables, the DHP segment that declares
 * the size of the completed image, then the frames.  Each frame after the first
 * is preceded by the EXP that doubles the reference it will be differenced
 * against (B.3.3), and carries its own tables - the standard ones for the
 * non-differential frame, and for a differential frame the table its own
 * coefficients generated, because Table J.2's extra AC category is in no Annex
 * K table.
 */
GIMG_NODISCARD static GIMG_Result jpeg_write_image_body_hierarchical(GIMG_Stream * stream,
    uint32_t width, uint32_t height, int num_components,
    const uint8_t * tbl_sel,
    const uint16_t quant_luma[GIMG_JPEG_DQT_ENTRIES],
    const uint16_t quant_chroma[GIMG_JPEG_DQT_ENTRIES],
    const gimg_jpeg_enc_frame_t * frames, unsigned num_frames,
    uint16_t restart_interval, bool arithmetic,
    const jpeg_arith_cond_t * cond, int precision, int hier_is_color,
    size_t * out_n) {
  size_t n = (out_n ? *out_n : 0);
  size_t written = 0;
  GIMG_Result r;
  // A lossless sequence has no quantization table to write at all: T.81 Annex
  // H has no DCT, so DQT would describe nothing.  Which process the sequence
  // uses is in the frames' own markers.
  const int lossless = (num_frames > 0) &&
      (frames[0].sof_marker == GIMG_JPEG_MARKER_SOF3 ||
          frames[0].sof_marker == GIMG_JPEG_MARKER_SOF11);

  // A lossless sequence carries RGB, because the YCbCr conversion is not
  // reversible and "lossless" would then be a lie - so it needs the Adobe
  // APP14 that says so, exactly as the single-frame lossless writer does.
  // Without it a decoder reads three components as YCbCr (jdapimin.c, and
  // jpeg_frame_is_rgb here) and every pixel comes out a different color.
  // Three components, and not YCbCr: a lossless sequence keeps RGB, and a
  // sequence of channels with no color meaning keeps those.  Three is the
  // count a decoder guesses at, so it has to be told (see the single-frame
  // writers); the marker is harmless for any other count and is written only
  // where it decides something.
  if (num_components == 3 && (lossless || !hier_is_color)) {
    unsigned char app14[12];
    memcpy(app14, "Adobe", 5);
    app14[5] = 0x00;
    app14[6] = 100; // version
    app14[7] = 0x00;
    app14[8] = 0x00; // flags0
    app14[9] = 0x00;
    app14[10] = 0x00; // flags1
    app14[11] = 0x00; // transform: none
    r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_APP14, &n);
    if (r != GIMG_OK) {
      return r;
    }
    r = jpeg_write_u16(stream, (uint16_t)(2 + sizeof(app14)), &n);
    if (r != GIMG_OK) {
      return r;
    }
    r = gimg_stream_write(stream, app14, sizeof(app14), &written);
    if (r != GIMG_OK) {
      return r;
    }
    n += written;
  }

  // One set of quantization tables for the whole sequence: every frame uses
  // the same quality, and B.2.4.1 lets them stand until redefined.
  if (!lossless) {
    unsigned char dqt0[GIMG_JPEG_DQT_8BIT_PAYLOAD];
    memset(dqt0, 0, sizeof(dqt0));
    dqt0[0] = 0x00;
    for (int z = 0; z < 64; z++) {
      uint16_t v = quant_luma[gimg_jpeg_zigzag[z]];
      dqt0[1 + z] = (unsigned char)(v > 255 ? 255 : v);
    }
    r = jpeg_write_dqt_8bit_segment(stream, dqt0, &n);
    if (r != GIMG_OK) {
      return r;
    }
    // T.81 B.2.4.1: a table is written because a component names it, not
    // because the frame has three components - a CMYK frame has four and uses
    // one table.
    if (gimg_jpeg_uses_second_table(tbl_sel, num_components)) {
      unsigned char dqt1[GIMG_JPEG_DQT_8BIT_PAYLOAD];
      memset(dqt1, 0, sizeof(dqt1));
      dqt1[0] = 0x01;
      for (int z = 0; z < 64; z++) {
        uint16_t v = quant_chroma[gimg_jpeg_zigzag[z]];
        dqt1[1 + z] = (unsigned char)(v > 255 ? 255 : v);
      }
      r = jpeg_write_dqt_8bit_segment(stream, dqt1, &n);
      if (r != GIMG_OK) {
        return r;
      }
    }
  }

  // B.3.2: DHP has the frame header's syntax and the completed image's size,
  // "except that the quantization table destination selector parameter shall
  // be set to zero".
  {
    uint16_t len = (uint16_t)(8 + 3 * num_components);
    r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_DHP, &n);
    if (r != GIMG_OK) {
      return r;
    }
    r = jpeg_write_u16(stream, len, &n);
    if (r != GIMG_OK) {
      return r;
    }
    unsigned char dhp[6 + 3 * GIMG_JPEG_MAX_COMPONENTS];
    memset(dhp, 0, sizeof(dhp));
    // B.3.1: every frame of the sequence carries the same precision, so DHP
    // states it once.
    dhp[0] = (unsigned char)precision;
    dhp[1] = (unsigned char)(height >> 8);
    dhp[2] = (unsigned char)(height & 0xFF);
    dhp[3] = (unsigned char)(width >> 8);
    dhp[4] = (unsigned char)(width & 0xFF);
    dhp[5] = (unsigned char)num_components;
    for (int c = 0; c < num_components; c++) {
      dhp[6 + c * 3] = (unsigned char)(c + 1);
      dhp[7 + c * 3] = 0x11; // 4:4:4 throughout the sequence
      dhp[8 + c * 3] = 0x00; // B.3.2: Tq shall be zero here
    }
    r = gimg_stream_write(stream, dhp, (size_t)(6 + 3 * num_components),
        &written);
    if (r != GIMG_OK) {
      return r;
    }
    n += written;
  }

  for (unsigned f = 0; f < num_frames; f++) {
    const gimg_jpeg_enc_frame_t * fr = &frames[f];
    if (fr->exp_h || fr->exp_v) {
      // B.3.3 Table B.11: Le is 3, so the payload is one byte of Eh | Ev.
      r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_EXP, &n);
      if (r != GIMG_OK) {
        return r;
      }
      r = jpeg_write_u16(stream, 3u, &n);
      if (r != GIMG_OK) {
        return r;
      }
      unsigned char exp = (unsigned char)((fr->exp_h << 4) | fr->exp_v);
      r = gimg_stream_write(stream, &exp, 1, &written);
      if (r != GIMG_OK) {
        return r;
      }
      n += written;
    }
    {
      uint16_t sof_len = (uint16_t)(8 + 3 * num_components);
      r = jpeg_write_marker(stream, fr->sof_marker, &n);
      if (r != GIMG_OK) {
        return r;
      }
      r = jpeg_write_u16(stream, sof_len, &n);
      if (r != GIMG_OK) {
        return r;
      }
      unsigned char sof[6 + 3 * GIMG_JPEG_MAX_COMPONENTS];
      memset(sof, 0, sizeof(sof));
      sof[0] = (unsigned char)(fr->precision ? fr->precision : precision);
      sof[1] = (unsigned char)(fr->height >> 8);
      sof[2] = (unsigned char)(fr->height & 0xFF);
      sof[3] = (unsigned char)(fr->width >> 8);
      sof[4] = (unsigned char)(fr->width & 0xFF);
      sof[5] = (unsigned char)num_components;
      for (int c = 0; c < num_components; c++) {
        sof[6 + c * 3] = (unsigned char)(c + 1);
        sof[7 + c * 3] = 0x11;
        // A lossless frame has no quantization, so Tq is zero (B.2.2 still
        // requires the field); a DCT frame uses the selector the tables were
        // written under.
        sof[8 + c * 3] =
            lossless ? 0x00 : (unsigned char)gimg_jpeg_tbl_of(tbl_sel, c);
      }
      r = gimg_stream_write(stream, sof, (size_t)(6 + 3 * num_components),
          &written);
      if (r != GIMG_OK) {
        return r;
      }
      n += written;
    }
    if (arithmetic) {
      // The conditioning, written out rather than left implicit - B.2.4.3's
      // defaults unless the caller asked for something else.
      int tables = gimg_jpeg_uses_second_table(tbl_sel, num_components) ? 2 : 1;
      unsigned char dac[2 * 2 * GIMG_JPEG_ARITH_TABLES];
      size_t dl = gimg_jpeg_build_dac(cond, tables, 0, dac);
      r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_DAC, &n);
      if (r != GIMG_OK) {
        return r;
      }
      r = jpeg_write_u16(stream, (uint16_t)(2 + dl), &n);
      if (r != GIMG_OK) {
        return r;
      }
      r = gimg_stream_write(stream, dac, dl, &written);
      if (r != GIMG_OK) {
        return r;
      }
      n += written;
    }
    else if (fr->dht && fr->dht_len > 0) {
      r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_DHT, &n);
      if (r != GIMG_OK) {
        return r;
      }
      r = jpeg_write_u16(stream, (uint16_t)(2 + fr->dht_len), &n);
      if (r != GIMG_OK) {
        return r;
      }
      r = gimg_stream_write(stream, fr->dht, fr->dht_len, &written);
      if (r != GIMG_OK) {
        return r;
      }
      n += written;
    }
    else {
      size_t dht_written = 0;
      r = fr->extended_tables
          ? gimg_jpeg_write_standard_dht_extended(stream, &dht_written)
          : gimg_jpeg_write_standard_dht(stream, &dht_written);
      if (r != GIMG_OK) {
        return r;
      }
      n += dht_written;
    }
    r = jpeg_write_dri(stream, restart_interval, &n);
    if (r != GIMG_OK) {
      return r;
    }
    // A frame is one scan for a sequential or lossless process and several for
    // a progressive one (G.1.2.2 puts each AC band in its own scan), so the
    // scan headers come from the frame rather than being assumed here.
    for (unsigned si = 0; si < fr->num_scans; si++) {
      const gimg_jpeg_enc_scan_t * sc = &fr->scans[si];
      // A scan names at most four components (B.2.3); said here so that the
      // buffer below is provably big enough, not only so in fact.
      const unsigned ns = sc->ns > GIMG_JPEG_MAX_SCAN_COMPONENTS
          ? (unsigned)GIMG_JPEG_MAX_SCAN_COMPONENTS
          : (unsigned)sc->ns;
      uint16_t sos_len = (uint16_t)(6 + 2 * ns);
      r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_SOS, &n);
      if (r != GIMG_OK) {
        return r;
      }
      r = jpeg_write_u16(stream, sos_len, &n);
      if (r != GIMG_OK) {
        return r;
      }
      unsigned char sos[4 + 2 * GIMG_JPEG_MAX_SCAN_COMPONENTS];
      memset(sos, 0, sizeof(sos));
      sos[0] = (unsigned char)ns;
      for (unsigned c = 0; c < ns; c++) {
        sos[1 + c * 2] = (unsigned char)(sc->comp[c] + 1);
        sos[2 + c * 2] = sc->td_ta[c];
      }
      size_t tail = 1 + 2 * (size_t)ns;
      sos[tail] = sc->ss;
      sos[tail + 1] = sc->se;
      sos[tail + 2] = (unsigned char)((sc->ah << 4) | (sc->al & 0x0Fu));
      r = gimg_stream_write(stream, sos, tail + 3, &written);
      if (r != GIMG_OK) {
        return r;
      }
      n += written;
      r = jpeg_write_scan_data_with_stuffing(stream, sc->data, sc->size, &n);
      if (r != GIMG_OK) {
        return r;
      }
    }
  }

  r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_EOI, &n);
  if (r != GIMG_OK) {
    return r;
  }
  if (out_n) {
    *out_n = n;
  }
  return GIMG_OK;
}

// Defined with the progressive writer, which needs the same two operations to
// write its non-interleaved AC scans.
static void jpeg_component_block_grid(uint32_t width, uint32_t height,
    const uint8_t * h_samp, const uint8_t * v_samp, int num_components,
    int comp, uint32_t * out_blk_w, uint32_t * out_blk_h);
static void jpeg_gather_component_blocks(int16_t * interleaved,
    int16_t * packed, uint32_t blk_w, uint32_t blk_h, const uint8_t * h_samp,
    const uint8_t * v_samp, int num_components, int comp, uint32_t mcu_per_row,
    int scatter);

/**
 * Write a sequential frame's entropy-coded data as one non-interleaved scan
 * per component (T.81 A.2.3).
 *
 * A.2.2 and A.2.3 are two orders through the same blocks.  An interleaved scan
 * walks MCUs, each holding H_i x V_i blocks of every component; a
 * non-interleaved scan carries one component, and there "the MCU is defined to
 * be one data unit", so the scan is that component's own block grid in raster
 * order with no MCU padding.  That is exactly the shape the one-component
 * encoder already produces, so each component is gathered out of the
 * MCU-interleaved coefficient buffer into its own grid and handed to that
 * encoder as if it were a one-component image - the same route the progressive
 * writer takes for its AC scans, which G.1.2.2 requires to be non-interleaved.
 *
 * Each scan is encoded by its own call, so the DC predictor starts at zero in
 * each of them, which is what F.2.1.3.1 requires: the prediction is reset "at
 * the beginning of the scan", not once for the frame.
 *
 * A restart interval counts MCUs, so in these scans it counts single blocks
 * (A.2.3, B.2.4.4).  Passing it through to the one-component encoder is what
 * gives that meaning, and it is a different placement of RST markers from the
 * interleaved scan of the same image - correctly so.
 */
GIMG_NODISCARD static GIMG_Result jpeg_write_noninterleaved_scans(GIMG_Stream * stream,
    uint32_t width, uint32_t height, int num_components,
    const uint8_t * h_samp, const uint8_t * v_samp, const uint8_t * tbl_sel,
    const int16_t * coef_buffer,
    int precision, bool arithmetic, const jpeg_arith_cond_t * cond,
    uint16_t restart_interval, const GIMG_Allocator * alloc, size_t * out_n) {
  (void)tbl_sel;
  size_t n = (out_n ? *out_n : 0);
  GIMG_Result r = GIMG_OK;
  size_t written = 0;
  uint8_t samp_ones[GIMG_JPEG_MAX_COMPONENTS];
  h_samp = gimg_jpeg_samp_or_ones(h_samp, samp_ones, num_components);
  v_samp = gimg_jpeg_samp_or_ones(v_samp, samp_ones, num_components);
  uint8_t h_max = h_samp[0];
  uint8_t v_max = v_samp[0];
  for (int i = 1; i < num_components; i++) {
    if (h_samp[i] > h_max) {
      h_max = h_samp[i];
    }
    if (v_samp[i] > v_max) {
      v_max = v_samp[i];
    }
  }
  uint32_t mcu_per_row =
      (width + (uint32_t)(8 * h_max) - 1u) / (uint32_t)(8 * h_max);
  (void)height;

  for (int comp = 0; comp < num_components; comp++) {
    uint32_t blk_w = 0, blk_h = 0;
    jpeg_component_block_grid(
        width, height, h_samp, v_samp, num_components, comp, &blk_w, &blk_h);
    size_t nblocks = (size_t)blk_w * (size_t)blk_h;
    size_t packed_bytes = 0;
    if (!gcu_safe_mul_size(nblocks, 64u * sizeof(int16_t), &packed_bytes)) {
      return GIMG_ERR_LIMIT;
    }
    int16_t * packed = (int16_t *)gimg_malloc(alloc, packed_bytes);
    if (!packed) {
      return GIMG_ERR_OOM;
    }
    jpeg_gather_component_blocks((int16_t *)coef_buffer, packed, blk_w, blk_h,
        h_samp, v_samp, num_components, comp, mcu_per_row, 0);

    // The component's grid described as a one-component image.  Rounding the
    // dimensions up to whole blocks is not padding the picture: the gathered
    // buffer is blk_w x blk_h blocks, and this is how that same count is
    // spelled in pixels for an encoder that takes pixels.
    uint32_t cw = blk_w * 8u;
    uint32_t ch = blk_h * 8u;
    unsigned char * scan_data = NULL;
    size_t scan_size = 0;
    static const uint8_t one_samp[3] = {1, 1, 1};
    if (arithmetic) {
      r = gimg_jpeg_encode_arith_scan_from_coef_buffer(cw, ch, 1, packed,
          nblocks, one_samp, one_samp, NULL, cond, alloc, restart_interval,
          0, &scan_data, &scan_size);
    }
    else if (precision > 8) {
      r = gimg_jpeg_encode_baseline_scan_from_coef_buffer_extended(cw, ch, 1,
          packed, nblocks, one_samp, one_samp, NULL, alloc,
          restart_interval, &scan_data, &scan_size);
    }
    else {
      r = gimg_jpeg_encode_baseline_scan_from_coef_buffer(cw, ch, 1, packed,
          nblocks, one_samp, one_samp, NULL, alloc, restart_interval,
          &scan_data, &scan_size);
    }
    gimg_free(alloc, packed);
    // A zero-byte arithmetic scan is legitimate (T.81 D.1.8); see
    // jpeg_raster_to_scan_data.
    if (r != GIMG_OK) {
      return r;
    }
    if (!scan_data && !(arithmetic && scan_size == 0)) {
      return GIMG_ERR_OOM;
    }

    // B.2.3: Ls = 6 + 2*Ns, Ns = 1, then Cs/Td/Ta, Ss, Se, Ah/Al.  Ss = 0 and
    // Se = 63 say this scan carries the whole block, which is what makes it a
    // sequential scan rather than one of Annex G's spectral bands.
    unsigned char sos[8];
    sos[0] = 0x01;
    sos[1] = (unsigned char)(comp + 1);
    // Td and Ta must name the tables the entropy coder actually used.  Each of
    // these scans is encoded through the one-component path, which uses the
    // luminance tables whichever component it is handed, so both selectors are
    // 0 for every component.  B.2.3 lets any component select any table, so
    // this is well formed; naming table 1 for chroma while encoding with table
    // 0 is not, and produces a file libjpeg rejects with "bad Huffman code".
    // The progressive writer's AC scans have the same constraint for the same
    // reason.
    sos[2] = 0x00;
    sos[3] = 0x00;
    sos[4] = 0x3F;
    sos[5] = 0x00;
    r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_SOS, &n);
    if (r != GIMG_OK) {
      gimg_free(alloc, scan_data);
      return r;
    }
    r = jpeg_write_u16(stream, 8, &n);
    if (r != GIMG_OK) {
      gimg_free(alloc, scan_data);
      return r;
    }
    r = gimg_stream_write(stream, sos, 6, &written);
    if (r != GIMG_OK) {
      gimg_free(alloc, scan_data);
      return r;
    }
    n += written;
    r = jpeg_write_scan_data_with_stuffing(stream, scan_data, scan_size, &n);
    gimg_free(alloc, scan_data);
    if (r != GIMG_OK) {
      return r;
    }
  }
  if (out_n) {
    *out_n = n;
  }
  return GIMG_OK;
}

GIMG_NODISCARD static GIMG_Result jpeg_write_image_body(GIMG_Stream * stream, uint32_t width,
    uint32_t height, int num_components, const uint8_t * h_samp,
    const uint8_t * v_samp, const uint8_t * tbl_sel,
    const uint16_t quant_luma[GIMG_JPEG_DQT_ENTRIES],
    const uint16_t quant_chroma[GIMG_JPEG_DQT_ENTRIES],
    const unsigned char * scan_data, size_t scan_size, int precision,
    uint16_t restart_interval, bool arithmetic,
    const jpeg_arith_cond_t * cond, const int16_t * coef_buffer,
    const GIMG_Allocator * alloc, unsigned abbreviated, size_t * out_n) {
  size_t n = (out_n ? *out_n : 0);
  GIMG_Result r;
  size_t written = 0;
  // T.81 B.4.  1 leaves the table-specification segments out and keeps the
  // frame; 2 writes them and nothing else.  0 writes both, as usual.
  const int want_tables = (abbreviated != 1u);
  const int want_frame = (abbreviated != 2u);
  if (!want_tables) {
    goto after_tables;
  }
  if (precision > 8) {
    r = jpeg_write_dqt_16bit(
        stream, num_components, tbl_sel, quant_luma, quant_chroma, &n);
    if (r != GIMG_OK) {
      return r;
    }
    if (!arithmetic) { // DAC replaces DHT in an arithmetic frame
      size_t dht_written = 0;
      r = gimg_jpeg_write_standard_dht_extended(stream, &dht_written);
      if (r != GIMG_OK) {
        return r;
      }
      n += dht_written;
    }
  }
  else {
    unsigned char dqt0[GIMG_JPEG_DQT_8BIT_PAYLOAD];
    memset(dqt0, 0, sizeof(dqt0));
    dqt0[0] = 0x00;
    for (int z = 0; z < 64; z++) {
      uint16_t v = quant_luma[gimg_jpeg_zigzag[z]];
      dqt0[1 + z] = (unsigned char)(v > 255 ? 255 : v);
    }
    r = jpeg_write_dqt_8bit_segment(stream, dqt0, &n);
    if (r != GIMG_OK) {
      return r;
    }
    // T.81 B.2.4.1: a table is written because a component names it, not
    // because the frame has three components - a CMYK frame has four and uses
    // one table.
    if (gimg_jpeg_uses_second_table(tbl_sel, num_components)) {
      unsigned char dqt1[GIMG_JPEG_DQT_8BIT_PAYLOAD];
      memset(dqt1, 0, sizeof(dqt1));
      dqt1[0] = 0x01;
      for (int z = 0; z < 64; z++) {
        uint16_t v = quant_chroma[gimg_jpeg_zigzag[z]];
        dqt1[1 + z] = (unsigned char)(v > 255 ? 255 : v);
      }
      r = jpeg_write_dqt_8bit_segment(stream, dqt1, &n);
      if (r != GIMG_OK) {
        return r;
      }
    }
  }
after_tables:
  // T.81 B.2.2: frame header (SOF) before table specifications (DHT).
  // Skipped entirely for B.4's table-specification stream, which has no frame;
  // the DHT, DAC and DRI below are table data and are written there.
  if (want_frame) {
    // T.81 Table B.1: the marker says which coding process and which entropy
    // coder.  SOF9 is the arithmetic counterpart of SOF1, and serves 8-bit data
    // too - there is no arithmetic equivalent of the baseline process, because
    // baseline is by definition Huffman.
    uint8_t sof_marker = GIMG_JPEG_MARKER_SOF0;
    if (arithmetic) {
      sof_marker = GIMG_JPEG_MARKER_SOF9;
    }
    else if (precision == 12) {
      sof_marker = GIMG_JPEG_MARKER_SOF1;
    }
    uint8_t prec_byte = (uint8_t)(precision < 8 ? 8 : precision);
    // SOF Lf = 8 + 3*Nc (T.81 B.2.2); payload = Lf - 2 = 6 + 3*Nc bytes.
    uint16_t sof_len = (uint16_t)(8 + 3 * (uint16_t)num_components);
    size_t sof_payload = 6 + 3 * (size_t)num_components;
    r = jpeg_write_marker(stream, sof_marker, &n);
    if (r != GIMG_OK) {
      return r;
    }
    r = jpeg_write_u16(stream, sof_len, &n);
    if (r != GIMG_OK) {
      return r;
    }
    unsigned char sof[6 + 3 * GIMG_JPEG_MAX_COMPONENTS];
    memset(sof, 0, sizeof(sof));
    sof[0] = prec_byte;
    sof[1] = (unsigned char)(height >> 8);
    sof[2] = (unsigned char)(height & 0xFF);
    sof[3] = (unsigned char)(width >> 8);
    sof[4] = (unsigned char)(width & 0xFF);
    sof[5] = (unsigned char)num_components;
    for (int c = 0; c < num_components; c++) {
      uint8_t h = h_samp ? h_samp[c] : 1;
      uint8_t v = v_samp ? v_samp[c] : 1;
      if (h == 0) {
        h = 1;
      }
      if (v == 0) {
        v = 1;
      }
      sof[6 + c * 3] = (unsigned char)(c + 1);
      sof[7 + c * 3] = (unsigned char)((h << 4) | v);
      sof[8 + c * 3] = gimg_jpeg_tbl_of(tbl_sel, c);
    }
    r = gimg_stream_write(stream, sof, sof_payload, &written);
    if (r != GIMG_OK) {
      return r;
    }
    n += written;
  }
  if (!want_tables) {
    // Left out with the rest of the table-specification data (B.4).
  }
  else if (arithmetic) {
    // T.81 B.2.4.3: DAC in place of DHT.  These are the values B.2.4.3 gives as
    // defaults - L = 0 and U = 1 for DC, Kx = 5 for AC - written out rather
    // than left implicit, which is what libjpeg does as well.
    int tables = gimg_jpeg_uses_second_table(tbl_sel, num_components) ? 2 : 1;
    unsigned char dac[2 * 2 * GIMG_JPEG_ARITH_TABLES];
    size_t dl = gimg_jpeg_build_dac(cond, tables, 0, dac);
    r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_DAC, &n);
    if (r != GIMG_OK) {
      return r;
    }
    r = jpeg_write_u16(stream, (uint16_t)(2 + dl), &n);
    if (r != GIMG_OK) {
      return r;
    }
    r = gimg_stream_write(stream, dac, dl, &written);
    if (r != GIMG_OK) {
      return r;
    }
    n += written;
  }
  else if (precision <= 8) {
    size_t dht_written = 0;
    r = gimg_jpeg_write_standard_dht(stream, &dht_written);
    if (r != GIMG_OK) {
      return r;
    }
    n += dht_written;
  }
  // T.81: DRI after SOF, before SOS.  DRI is table-specification data too
  // (B.2.4.4), so an abbreviated image leaves it to the tables stream.
  r = want_tables ? jpeg_write_dri(stream, restart_interval, &n) : GIMG_OK;
  if (r != GIMG_OK) {
    return r;
  }
  if (!want_frame) {
    // B.4's abbreviated format for table-specification data: SOI, every table
    // segment, EOI.  Nothing of the picture reaches such a stream.
    r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_EOI, &n);
    if (r != GIMG_OK) {
      return r;
    }
    if (out_n) {
      *out_n = n;
    }
    return GIMG_OK;
  }
  // T.81 A.2.3: the same blocks, written one component at a time.  Everything
  // above this point - the tables, the frame header, the restart interval - is
  // the same file either way; only the scans differ.
  if (coef_buffer) {
    r = jpeg_write_noninterleaved_scans(stream, width, height, num_components,
        h_samp, v_samp, tbl_sel, coef_buffer, precision, arithmetic, cond,
        restart_interval, alloc, &n);
    if (r != GIMG_OK) {
      return r;
    }
    r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_EOI, &n);
    if (r != GIMG_OK) {
      return r;
    }
    if (out_n) {
      *out_n = n;
    }
    return GIMG_OK;
  }
  {
    uint16_t sos_len = (uint16_t)(6 + 2 * (uint16_t)num_components);
    r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_SOS, &n);
    if (r != GIMG_OK) {
      return r;
    }
    r = jpeg_write_u16(stream, sos_len, &n);
    if (r != GIMG_OK) {
      return r;
    }
    unsigned char sos[4 + 2 * GIMG_JPEG_MAX_COMPONENTS];
    memset(sos, 0, sizeof(sos));
    sos[0] = (unsigned char)num_components;
    // T.81 B.2.3: Cs, then Td in the high nibble and Ta in the low one.  Both
    // come from the same per-component selector the frame header used, so the
    // tables a scan names are the tables its coefficients were coded with.
    for (int c = 0; c < num_components; c++) {
      uint8_t t = gimg_jpeg_tbl_of(tbl_sel, c);
      sos[1 + c * 2] = (unsigned char)(c + 1);
      sos[2 + c * 2] = (unsigned char)((t << 4) | t);
    }
    size_t tail = 1 + 2 * (size_t)num_components;
    sos[tail] = 0x00;
    sos[tail + 1] = 0x3F;
    sos[tail + 2] = 0x00;
    r = gimg_stream_write(stream, sos, tail + 3, &written);
    if (r != GIMG_OK) {
      return r;
    }
    n += written;
  }
  r = jpeg_write_scan_data_with_stuffing(stream, scan_data, scan_size, &n);
  if (r != GIMG_OK) {
    return r;
  }
  r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_EOI, &n);
  if (r != GIMG_OK) {
    return r;
  }
  if (out_n) {
    *out_n = n;
  }
  return GIMG_OK;
}

/** Default progressive scan script: one DC scan then one AC scan (Ss=1..63). */
static const GIMG_JPEG_Progressive_Scan gimg_jpeg_default_progressive_scans[] =
    {
        {0, 0, 0, 0},
        {1, 63, 0, 0},
};
static const unsigned gimg_jpeg_default_progressive_scan_count = 2;

/** T.81 G.1.1.1: Ss, Se in 0..63 with Ss <= Se, Ah and Al in 0..15, the
 * scan count within what the writer writes, and each coefficient sent once
 * and then refined one bit a scan. See jpeg_internal.h. */
const char * gimg_jpeg_script_refusal(
    const GIMG_JPEG_Progressive_Config * config) {
  if (!config || config->scan_count == 0) {
    return NULL;
  }
  if (config->scan_count > GIMG_JPEG_MAX_SCANS) {
    return "jpeg_progressive_config has a scan_count above 1024, more scans "
        "than the JPEG writer writes in one frame";
  }
  if (!config->scans) {
    return "jpeg_progressive_config has a scan_count and no scans: point scans "
        "at the script, or set scan_count 0 for the default one";
  }
  for (unsigned i = 0; i < config->scan_count; i++) {
    uint8_t Ss = config->scans[i].Ss;
    uint8_t Se = config->scans[i].Se;
    uint8_t Ah = config->scans[i].Ah;
    uint8_t Al = config->scans[i].Al;
    if (Ss > 63 || Se > 63 || Ss > Se) {
      return "a scan in jpeg_progressive_config has an Ss or Se above 63, or an "
          "Ss above its Se: a spectral band runs from Ss to Se within the 64 "
          "coefficients of a block (T.81 G.1.1.1.1)";
    }
    if (Ah > 15 || Al > 15) {
      return "a scan in jpeg_progressive_config has an Ah or Al above 15, which "
          "the four bits each has in a scan header cannot hold (T.81 B.2.3)";
    }
  }
  // T.81 G.1.1.1.2: a coefficient is sent once at some point transform Al and
  // then refined one bit at a time, so a scan's Ah has to be the Al of the
  // scan that last touched the same coefficients, and its own Al one lower.
  //
  // This is checked because it cannot be recovered from: a script that
  // refines a bit no earlier scan held back describes a file no decoder can
  // read.  This library's own decoder refuses one with GIMG_ERR_CORRUPT, and
  // so does libjpeg, which is the right answer - but it is the wrong place to
  // find out, because by then the caller has been told the save succeeded.
  //
  // `sent[k]` is the point transform the last scan covering coefficient k
  // used, or -1 for a coefficient no scan has sent yet.  The DC coefficient
  // is index 0 and its scans are the ones with Ss = Se = 0, so the same array
  // covers both without a special case.  This subsumes the older check that
  // initial AC bands must not overlap: a second initial scan over a
  // coefficient already sent is exactly a coefficient whose sent[k] is not -1.
  int sent[64];
  for (int k = 0; k < 64; k++) {
    sent[k] = -1;
  }
  for (unsigned i = 0; i < config->scan_count; i++) {
    const unsigned Ss = config->scans[i].Ss;
    const unsigned Se = config->scans[i].Se;
    const int Ah = (int)config->scans[i].Ah;
    const int Al = (int)config->scans[i].Al;
    if (Ah != 0 && Al != Ah - 1) {
      return "a refinement scan in jpeg_progressive_config (Ah above 0) has an "
          "Al other than its Ah minus one: successive approximation refines "
          "one bit a scan (T.81 G.1.1.1.2)";
    }
    for (unsigned k = Ss; k <= Se && k < 64u; k++) {
      if (Ah == 0) {
        if (sent[k] != -1) {
          return "jpeg_progressive_config sends a coefficient in two first "
              "scans (Ah 0): after its first scan a coefficient is only "
              "refined (T.81 G.1.1.1.2)";
        }
      }
      else if (sent[k] != Ah) {
        return "a refinement scan in jpeg_progressive_config refines a bit no "
            "earlier scan held back: its Ah is not the Al of the scan that "
            "last sent those coefficients (T.81 G.1.1.1.2)";
      }
      sent[k] = Al;
    }
  }
  return NULL;
}

/**
 * Number of blocks a component owns in its own grid.
 *
 * T.81 A.2.2: a non-interleaved scan walks the component's own grid, which is
 * ceil(X_i/8) by ceil(Y_i/8) blocks - not the MCU-padded grid an interleaved
 * scan walks.
 */
static void jpeg_component_block_grid(uint32_t width, uint32_t height,
    const uint8_t * h_samp, const uint8_t * v_samp, int num_components,
    int comp, uint32_t * out_blk_w, uint32_t * out_blk_h) {
  uint8_t h_max = h_samp[0];
  uint8_t v_max = v_samp[0];
  for (int i = 1; i < num_components; i++) {
    if (h_samp[i] > h_max)
      h_max = h_samp[i];
    if (v_samp[i] > v_max)
      v_max = v_samp[i];
  }
  uint32_t comp_w =
      (width * (uint32_t)h_samp[comp] + h_max - 1u) / (uint32_t)h_max;
  uint32_t comp_h =
      (height * (uint32_t)v_samp[comp] + v_max - 1u) / (uint32_t)v_max;
  *out_blk_w = (comp_w + 7u) / 8u;
  *out_blk_h = (comp_h + 7u) / 8u;
}

/**
 * Index of one component block inside the MCU-interleaved coefficient buffer.
 *
 * The buffer is filled MCU by MCU (T.81 A.2.3), so a component block at raster
 * position (row, col) of its own grid lives in the MCU that covers it, at the
 * sub-position that MCU gives it.
 */
static size_t jpeg_interleaved_block_index(uint32_t row, uint32_t col,
    const uint8_t * h_samp, const uint8_t * v_samp, int num_components,
    int comp, uint32_t mcu_per_row) {
  size_t blocks_per_mcu = 0;
  size_t comp_off = 0;
  for (int i = 0; i < num_components; i++) {
    if (i == comp) {
      comp_off = blocks_per_mcu;
    }
    blocks_per_mcu += (size_t)h_samp[i] * (size_t)v_samp[i];
  }
  uint32_t mcu_row = row / v_samp[comp];
  uint32_t mcu_col = col / h_samp[comp];
  uint32_t sub =
      (row % v_samp[comp]) * (uint32_t)h_samp[comp] + (col % h_samp[comp]);
  return ((size_t)mcu_row * (size_t)mcu_per_row + mcu_col) * blocks_per_mcu +
      comp_off + (size_t)sub;
}

/**
 * Copy one component's blocks out of the interleaved buffer into its own
 * raster order (or back again when scatter is set), so that a single-component
 * scan can be encoded through the ordinary one-component path.
 */
static void jpeg_gather_component_blocks(int16_t * interleaved,
    int16_t * packed, uint32_t blk_w, uint32_t blk_h, const uint8_t * h_samp,
    const uint8_t * v_samp, int num_components, int comp, uint32_t mcu_per_row,
    int scatter) {
  for (uint32_t row = 0; row < blk_h; row++) {
    for (uint32_t col = 0; col < blk_w; col++) {
      size_t src = jpeg_interleaved_block_index(
          row, col, h_samp, v_samp, num_components, comp, mcu_per_row);
      size_t dst = (size_t)row * (size_t)blk_w + col;
      if (scatter) {
        memcpy(interleaved + src * 64, packed + dst * 64,
            64 * sizeof(int16_t));
      }
      else {
        memcpy(packed + dst * 64, interleaved + src * 64,
            64 * sizeof(int16_t));
      }
    }
  }
}


/**
 * Write the body of a lossless frame (T.81 Annex H).
 *
 * Shorter than the DCT-based writers, and different in shape: there is no DQT,
 * because nothing is quantized.  The frame header is SOF3 and the scan header
 * carries the predictor selection value in Ss, zero in Se, and the point
 * transform in Al (H.1).
 *
 * Color is written as RGB, with the component identifiers 'R', 'G' and 'B' and
 * an Adobe APP14 saying transform 0, which is how libjpeg marks the same thing.
 * A YCbCr conversion would make the result not lossless.
 */
GIMG_NODISCARD static GIMG_Result jpeg_write_image_body_lossless(GIMG_Stream * stream,
    uint32_t width, uint32_t height, int num_components, int precision,
    int psv, int arithmetic, const jpeg_arith_cond_t * cond,
    const gimg_jpeg_lossless_scan_t * scans, unsigned num_scans,
    uint16_t restart_interval, size_t * out_n) {
  size_t n = (out_n ? *out_n : 0);
  size_t written = 0;
  GIMG_Result r;

  if (num_components == 3) {
    // APP14 Adobe, transform 0: the components are not YCbCr.
    unsigned char app14[12];
    memcpy(app14, "Adobe", 5);
    app14[5] = 0x00;
    app14[6] = 100; // version
    app14[7] = 0x00;
    app14[8] = 0x00; // flags0
    app14[9] = 0x00;
    app14[10] = 0x00; // flags1
    app14[11] = 0x00; // transform: none
    r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_APP14, &n);
    if (r != GIMG_OK) {
      return r;
    }
    r = jpeg_write_u16(stream, (uint16_t)(2 + sizeof(app14)), &n);
    if (r != GIMG_OK) {
      return r;
    }
    r = gimg_stream_write(stream, app14, sizeof(app14), &written);
    if (r != GIMG_OK) {
      return r;
    }
    n += written;
  }

  // SOF3, or SOF11 for the arithmetic coder (Table B.1), with 1x1 sampling: a
  // lossless MCU is made of samples, and subsampling would discard them.
  {
    uint16_t sof_len = (uint16_t)(8 + 3 * num_components);
    r = jpeg_write_marker(stream,
        arithmetic ? GIMG_JPEG_MARKER_SOF11 : GIMG_JPEG_MARKER_SOF3, &n);
    if (r != GIMG_OK) {
      return r;
    }
    r = jpeg_write_u16(stream, sof_len, &n);
    if (r != GIMG_OK) {
      return r;
    }
    // Sized for T.81 B.2.2's widest frame.  At 6 + 3 * 4 this wrote past its
    // own end for any frame of more than four components, which the lossless
    // writer can now be handed.
    unsigned char sof[6 + 3 * GIMG_JPEG_MAX_COMPONENTS];
    static const unsigned char rgb_ids[3] = {'R', 'G', 'B'};
    memset(sof, 0, sizeof(sof));
    sof[0] = (unsigned char)precision;
    sof[1] = (unsigned char)(height >> 8);
    sof[2] = (unsigned char)(height & 0xFF);
    sof[3] = (unsigned char)(width >> 8);
    sof[4] = (unsigned char)(width & 0xFF);
    sof[5] = (unsigned char)num_components;
    for (int c = 0; c < num_components; c++) {
      // B.2.2: the identifiers must be distinct, since a scan header selects
      // components by identifier.  Three components carry 'R', 'G', 'B' to say
      // they are RGB (see above); any other count numbers them from 1.
      sof[6 + c * 3] =
          (num_components == 3) ? rgb_ids[c] : (unsigned char)(c + 1);
      sof[7 + c * 3] = 0x11; // H = V = 1
      sof[8 + c * 3] = 0x00; // no quantization table
    }
    r = gimg_stream_write(stream, sof, 6 + 3 * (size_t)num_components, &written);
    if (r != GIMG_OK) {
      return r;
    }
    n += written;
  }

  if (arithmetic) {
    // B.2.4.3: DAC in place of DHT.  A lossless scan codes only differences,
    // which use the DC conditioning (H.1.2.3.3 gives the defaults L = 0 and
    // U = 1), so there is no AC entry to write.  One table serves every
    // component because the scan names table 0 for all of them.
    unsigned char dac[2 * 2 * GIMG_JPEG_ARITH_TABLES];
    size_t dl = gimg_jpeg_build_dac(cond, 1, 1, dac);
    r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_DAC, &n);
    if (r != GIMG_OK) {
      return r;
    }
    r = jpeg_write_u16(stream, (uint16_t)(2 + dl), &n);
    if (r != GIMG_OK) {
      return r;
    }
    r = gimg_stream_write(stream, dac, dl, &written);
    if (r != GIMG_OK) {
      return r;
    }
    n += written;
  }
  // The Huffman tables are per scan now and are written with them below; an
  // arithmetic frame's DAC is written once, above, because Annex D's
  // conditioning does not vary between scans here.

  r = jpeg_write_dri(stream, restart_interval, &n);
  if (r != GIMG_OK) {
    return r;
  }

  // One interleaved scan for a frame of up to four components, one scan per
  // component beyond that (B.2.3 Table B.3 caps Ns at 4).  Each scan's own
  // Huffman table is written before it; B.2.4.2 lets a table at the same
  // destination stand until redefined, which is what makes that legal.
  for (unsigned si = 0; si < num_scans; si++) {
    const gimg_jpeg_lossless_scan_t * sc = &scans[si];
    if (!arithmetic && sc->dht && sc->dht_len > 0) {
      r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_DHT, &n);
      if (r != GIMG_OK) {
        return r;
      }
      r = jpeg_write_u16(stream, (uint16_t)(2 + sc->dht_len), &n);
      if (r != GIMG_OK) {
        return r;
      }
      r = gimg_stream_write(stream, sc->dht, sc->dht_len, &written);
      if (r != GIMG_OK) {
        return r;
      }
      n += written;
    }
    int ns = (sc->component == 0xFFu) ? num_components : 1;
    uint16_t sos_len = (uint16_t)(6 + 2 * ns);
    r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_SOS, &n);
    if (r != GIMG_OK) {
      return r;
    }
    r = jpeg_write_u16(stream, sos_len, &n);
    if (r != GIMG_OK) {
      return r;
    }
    unsigned char sos[4 + 2 * GIMG_JPEG_MAX_SCAN_COMPONENTS];
    static const unsigned char rgb_ids2[3] = {'R', 'G', 'B'};
    memset(sos, 0, sizeof(sos));
    sos[0] = (unsigned char)ns;
    for (int c = 0; c < ns; c++) {
      int idx = (sc->component == 0xFFu) ? c : (int)sc->component;
      sos[1 + c * 2] = (num_components == 3) ? rgb_ids2[idx]
                                             : (unsigned char)(idx + 1);
      sos[2 + c * 2] = 0x00; // Td = 0, Ta unused
    }
    size_t tail = 1 + 2 * (size_t)ns;
    sos[tail] = (unsigned char)psv; // Ss: predictor selection (H.1)
    sos[tail + 1] = 0x00;           // Se
    sos[tail + 2] = 0x00;           // Ah = 0, Al = point transform 0
    r = gimg_stream_write(stream, sos, tail + 3, &written);
    if (r != GIMG_OK) {
      return r;
    }
    n += written;
    // The encoder has already stuffed its own 0x00 after every 0xFF and
    // written the restart markers, so the bytes go out as they stand.
    if (sc->size > 0) {
      r = gimg_stream_write(stream, sc->data, sc->size, &written);
      if (r != GIMG_OK) {
        return r;
      }
      n += written;
    }
  }
  r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_EOI, &n);
  if (r != GIMG_OK) {
    return r;
  }
  if (out_n) {
    *out_n = n;
  }
  return GIMG_OK;
}

/** Write DQT, the table specifications, [DRI if restart_interval>0], the frame
 * header, then for each scan: SOS (Ss,Se,Ah,Al) + scan data; then EOI.
 * precision 8 or 12.  Frees scan data after each write.
 *
 * With Huffman coding the frame is SOF2 and the tables are DHT; with arithmetic
 * coding it is SOF10 and the tables are DAC. */
GIMG_NODISCARD static GIMG_Result jpeg_write_image_body_progressive(GIMG_Stream * stream,
    uint32_t width, uint32_t height, int num_components, const uint8_t * h_samp,
    const uint8_t * v_samp, const uint8_t * tbl_sel,
    const uint16_t quant_luma[GIMG_JPEG_DQT_ENTRIES],
    const uint16_t quant_chroma[GIMG_JPEG_DQT_ENTRIES],
    const int16_t * coef_buffer, size_t total_blocks,
    const GIMG_JPEG_Progressive_Scan * scans, unsigned scan_count,
    int precision, bool arithmetic, const jpeg_arith_cond_t * cond,
    const GIMG_Allocator * alloc, uint16_t restart_interval,
    unsigned abbreviated, size_t * out_n) {
  size_t n = (out_n ? *out_n : 0);
  GIMG_Result r;
  size_t written = 0;
  // T.81 B.4, as in jpeg_write_image_body: 1 leaves the tables out, 2 writes
  // nothing but them.
  const int want_tables = (abbreviated != 1u);
  const int want_frame = (abbreviated != 2u);
  if (!want_tables) {
    goto after_prog_tables;
  }
  if (precision > 8) {
    r = jpeg_write_dqt_16bit(
        stream, num_components, tbl_sel, quant_luma, quant_chroma, &n);
    if (r != GIMG_OK) {
      return r;
    }
    if (!arithmetic) { // DAC replaces DHT in an arithmetic frame
      size_t dht_written = 0;
      r = gimg_jpeg_write_standard_dht_extended(stream, &dht_written);
      if (r != GIMG_OK) {
        return r;
      }
      n += dht_written;
    }
  }
  else {
    unsigned char dqt0[GIMG_JPEG_DQT_8BIT_PAYLOAD];
    memset(dqt0, 0, sizeof(dqt0));
    dqt0[0] = 0x00;
    for (int z = 0; z < 64; z++) {
      uint16_t v = quant_luma[gimg_jpeg_zigzag[z]];
      dqt0[1 + z] = (unsigned char)(v > 255 ? 255 : v);
    }
    r = jpeg_write_dqt_8bit_segment(stream, dqt0, &n);
    if (r != GIMG_OK) {
      return r;
    }
    // T.81 B.2.4.1: a table is written because a component names it, not
    // because the frame has three components - a CMYK frame has four and uses
    // one table.
    if (gimg_jpeg_uses_second_table(tbl_sel, num_components)) {
      unsigned char dqt1[GIMG_JPEG_DQT_8BIT_PAYLOAD];
      memset(dqt1, 0, sizeof(dqt1));
      dqt1[0] = 0x01;
      for (int z = 0; z < 64; z++) {
        uint16_t v = quant_chroma[gimg_jpeg_zigzag[z]];
        dqt1[1 + z] = (unsigned char)(v > 255 ? 255 : v);
      }
      r = jpeg_write_dqt_8bit_segment(stream, dqt1, &n);
      if (r != GIMG_OK) {
        return r;
      }
    }
    if (!arithmetic) {
      size_t dht_written = 0;
      r = gimg_jpeg_write_standard_dht(stream, &dht_written);
      if (r != GIMG_OK) {
        return r;
      }
      n += dht_written;
    }
  }
  if (arithmetic) {
    // T.81 B.2.4.3: DAC in place of DHT, with the conditioning written out
    // explicitly - the defaults unless the caller asked for something else.
    int tables = gimg_jpeg_uses_second_table(tbl_sel, num_components) ? 2 : 1;
    unsigned char dac[2 * 2 * GIMG_JPEG_ARITH_TABLES];
    size_t dl = gimg_jpeg_build_dac(cond, tables, 0, dac);
    r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_DAC, &n);
    if (r != GIMG_OK) {
      return r;
    }
    r = jpeg_write_u16(stream, (uint16_t)(2 + dl), &n);
    if (r != GIMG_OK) {
      return r;
    }
    r = gimg_stream_write(stream, dac, dl, &written);
    if (r != GIMG_OK) {
      return r;
    }
    n += written;
  }
  else {
    int need_refine_dht = 0;
    for (unsigned s = 0; s < scan_count && !need_refine_dht; s++) {
      if (scans[s].Ah != 0 && !(scans[s].Ss == 0 && scans[s].Se == 0)) {
        need_refine_dht = 1;
      }
    }
    if (need_refine_dht) {
      size_t dht_written = 0;
      r = gimg_jpeg_write_ac_refine_dht(stream, &dht_written);
      if (r != GIMG_OK) {
        return r;
      }
      n += dht_written;
    }
  }
  // DRI is table-specification data too (B.2.4.4), so an abbreviated image
  // leaves it to the tables stream.
  r = want_tables ? jpeg_write_dri(stream, restart_interval, &n) : GIMG_OK;
  if (r != GIMG_OK) {
    return r;
  }
after_prog_tables:
  if (!want_frame) {
    // B.4's abbreviated format for table-specification data: the tables and
    // nothing else.
    r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_EOI, &n);
    if (r != GIMG_OK) {
      return r;
    }
    if (out_n) {
      *out_n = n;
    }
    return GIMG_OK;
  }
  {
    uint8_t prec_byte = (uint8_t)(precision > 8 ? precision : 8);
    uint16_t sof_len = (uint16_t)(8 + 3 * (uint16_t)num_components);
    size_t sof_payload = 6 + 3 * (size_t)num_components;
    // T.81 Table B.1: SOF10 is the arithmetic counterpart of SOF2.
    r = jpeg_write_marker(
        stream, arithmetic ? GIMG_JPEG_MARKER_SOF10 : GIMG_JPEG_MARKER_SOF2,
        &n);
    if (r != GIMG_OK) {
      return r;
    }
    r = jpeg_write_u16(stream, sof_len, &n);
    if (r != GIMG_OK) {
      return r;
    }
    unsigned char sof[6 + 3 * GIMG_JPEG_MAX_COMPONENTS];
    memset(sof, 0, sizeof(sof));
    sof[0] = prec_byte;
    sof[1] = (unsigned char)(height >> 8);
    sof[2] = (unsigned char)(height & 0xFF);
    sof[3] = (unsigned char)(width >> 8);
    sof[4] = (unsigned char)(width & 0xFF);
    sof[5] = (unsigned char)num_components;
    for (int c = 0; c < num_components; c++) {
      uint8_t h = h_samp ? h_samp[c] : 1;
      uint8_t v = v_samp ? v_samp[c] : 1;
      if (h == 0) {
        h = 1;
      }
      if (v == 0) {
        v = 1;
      }
      sof[6 + c * 3] = (unsigned char)(c + 1);
      sof[7 + c * 3] = (unsigned char)((h << 4) | v);
      sof[8 + c * 3] = gimg_jpeg_tbl_of(tbl_sel, c);
    }
    r = gimg_stream_write(stream, sof, sof_payload, &written);
    if (r != GIMG_OK) {
      return r;
    }
    n += written;
  }
  // No scan carries state forward to the next.  A refinement scan works out
  // which coefficients its predecessor already sent from the coefficients and
  // the two point transforms (see gimg_jpeg_encode_progressive_scan), so a
  // buffer the size of the whole frame used to be allocated here for nothing
  // - and the scans had to be ordered so that each refinement followed the
  // initial scan of its own band, which is not an order T.81 requires and not
  // the order libjpeg writes.
  // T.81 G.1.2.2: "In a scan with Ss not equal to zero, Ns shall be one" - an
  // AC scan is always non-interleaved.  A DC scan (Ss = Se = 0) may carry all
  // the components together.  This encoder used to write every scan with every
  // component, so any multi-component progressive file it produced was not a
  // JPEG: libjpeg reports "broken data stream" on them.  Our own decoder read
  // them back because it shared the misunderstanding, so round-trip tests
  // passed throughout.
  //
  // An AC scan is therefore written once per component.  The coefficient buffer
  // is MCU-interleaved (A.2.3), so each component's blocks are gathered into
  // their own raster order (A.2.2) first, encoded through the ordinary
  // one-component path, and the refinement state scattered back.
  // The sampling factors are optional at this interface; the scan encoders
  // substitute 1x1 when they are absent, so do the same here rather than
  // dereferencing a null pointer.
  uint8_t samp_ones[GIMG_JPEG_MAX_COMPONENTS];
  h_samp = gimg_jpeg_samp_or_ones(h_samp, samp_ones, num_components);
  v_samp = gimg_jpeg_samp_or_ones(v_samp, samp_ones, num_components);
  uint32_t mcu_per_row_enc = 1;
  {
    uint8_t hm = h_samp[0];
    uint8_t vm = v_samp[0];
    for (int i = 1; i < num_components; i++) {
      if (h_samp[i] > hm)
        hm = h_samp[i];
      if (v_samp[i] > vm)
        vm = v_samp[i];
    }
    mcu_per_row_enc = (width + (uint32_t)(8 * hm) - 1u) / (uint32_t)(8 * hm);
    (void)vm;
  }
  for (unsigned s = 0; s < scan_count; s++) {
    int is_ac_scan = (scans[s].Ss != 0 || scans[s].Se != 0);
    int ac_refine = (scans[s].Ah != 0 && is_ac_scan);

    // Components written in this script entry: one scan each for an AC scan
    // (G.1.2.2 requires it), and all of them together for a DC scan - unless
    // there are more of them than B.2.3 lets one scan name, in which case the
    // DC scan splits the same way.  A frame of five or more components has no
    // other legal arrangement (A.2.3).
    int split =
        is_ac_scan || num_components > (int)GIMG_JPEG_MAX_SCAN_COMPONENTS;
    int first_comp = 0;
    int last_comp = split ? (num_components - 1) : 0;
    for (int comp = first_comp; comp <= last_comp; comp++) {
      unsigned char * scan_data = NULL;
      size_t scan_size = 0;
      int scan_components = split ? 1 : num_components;
      int16_t * packed = NULL;
      const int16_t * enc_coef = coef_buffer;
      size_t enc_blocks = total_blocks;
      uint8_t one_samp[3] = {1, 1, 1};
      const uint8_t * enc_h = h_samp;
      const uint8_t * enc_v = v_samp;
      uint32_t enc_w = width;
      uint32_t enc_h_px = height;
      uint32_t blk_w = 0;
      uint32_t blk_h = 0;

      if (split && num_components > 1) {
        jpeg_component_block_grid(width, height, h_samp, v_samp,
            num_components, comp, &blk_w, &blk_h);
        size_t nblocks = (size_t)blk_w * (size_t)blk_h;
        packed = (int16_t *)gimg_malloc(alloc, nblocks * 64 * sizeof(int16_t));
        if (!packed) {
          return GIMG_ERR_OOM;
        }
        jpeg_gather_component_blocks((int16_t *)coef_buffer, packed, blk_w,
            blk_h, h_samp, v_samp, num_components, comp, mcu_per_row_enc, 0);
        enc_coef = packed;
        enc_blocks = nblocks;
        enc_h = one_samp;
        enc_v = one_samp;
        // One block per MCU: present the component's grid as its own image.
        enc_w = blk_w * 8u;
        enc_h_px = blk_h * 8u;
      }

      // T.81 B.2.3: the tables this scan's SOS names must be the tables the
      // entropy coder used.  An AC scan is always one component encoded
      // through the one-component path, which reads tbl_sel[0]; a DC scan
      // carries every component and reads the frame's own selector.
      uint8_t ac_scan_tbl[GIMG_JPEG_MAX_SCAN_COMPONENTS] = {0};
      const uint8_t * scan_tbl = tbl_sel;
      if (split && num_components > 1) {
        scan_tbl = ac_scan_tbl;
      }
      if (arithmetic) {
        // T.81 Annex D and G.2.  The same coder serves both precisions, and it
        // needs no previous-scan state: the point transform is a shift.
        r = gimg_jpeg_encode_arith_progressive_scan(enc_w, enc_h_px,
            scan_components, enc_coef, enc_blocks, enc_h, enc_v, scan_tbl, 0,
            scans[s].Ss, scans[s].Se, scans[s].Ah, scans[s].Al, cond, alloc,
            restart_interval, &scan_data, &scan_size);
      }
      else if (precision > 8) {
        r = gimg_jpeg_encode_progressive_scan_extended(enc_w, enc_h_px,
            scan_components, enc_coef, enc_blocks, enc_h, enc_v, scan_tbl, 0,
            scans[s].Ss, scans[s].Se, scans[s].Ah, scans[s].Al, alloc,
            restart_interval, &scan_data, &scan_size);
      }
      else {
        r = gimg_jpeg_encode_progressive_scan(enc_w, enc_h_px, scan_components,
            enc_coef, enc_blocks, enc_h, enc_v, scan_tbl, scans[s].Ss,
            scans[s].Se, scans[s].Ah, scans[s].Al, alloc, restart_interval,
            &scan_data, &scan_size);
      }
      gimg_free(alloc, packed);
      if (r != GIMG_OK) {
        return r;
      }

      uint16_t sos_len = (uint16_t)(6 + 2 * (uint16_t)scan_components);
      r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_SOS, &n);
      if (r != GIMG_OK) {
        gimg_free(alloc, scan_data);
        return r;
      }
      r = jpeg_write_u16(stream, sos_len, &n);
      if (r != GIMG_OK) {
        gimg_free(alloc, scan_data);
        return r;
      }
      // A DC scan names every component, so this is sized for B.2.3's widest
      // scan rather than for the three-component case it used to assume.
      unsigned char sos[4 + 2 * GIMG_JPEG_MAX_SCAN_COMPONENTS];
      memset(sos, 0, sizeof(sos));
      sos[0] = (unsigned char)scan_components;
      // Td is the high nibble, Ta the low one (T.81 B.2.3).  A DC scan needs
      // only Td; an AC scan only Ta.  Component ids are 1..Nf in SOF order.
      if (split) {
        // Td and Ta must name the tables the entropy coder actually used.  A
        // single-component scan is encoded through the one-component path,
        // which uses the luminance tables for whichever component it is given,
        // so both are 0 here regardless of the component - T.81 B.2.3 lets any
        // component select any table, so this is well formed, and the
        // alternative (naming table 1 for chroma while encoding with table 0)
        // produces a file that decodes to nonsense.  An AC refinement scan
        // uses the dedicated refinement table written at Th=2.
        unsigned char td_ta = is_ac_scan ? (ac_refine ? 0x02 : 0x00) : 0x00;
        sos[1] = (unsigned char)(comp + 1);
        sos[2] = td_ta;
      }
      else {
        for (int i = 0; i < num_components; i++) {
          sos[1 + i * 2] = (unsigned char)(i + 1);
          sos[2 + i * 2] =
              (unsigned char)(gimg_jpeg_tbl_of(tbl_sel, i) << 4);
        }
      }
      size_t tail = 1 + 2 * (size_t)scan_components;
      sos[tail] = scans[s].Ss;
      sos[tail + 1] = scans[s].Se;
      sos[tail + 2] =
          (unsigned char)((scans[s].Ah << 4) | (scans[s].Al & 0x0F));
      r = gimg_stream_write(stream, sos, tail + 3, &written);
      if (r != GIMG_OK) {
        gimg_free(alloc, scan_data);
        return r;
      }
      n += written;
      r = jpeg_write_scan_data_with_stuffing(stream, scan_data, scan_size, &n);
      gimg_free(alloc, scan_data);
      if (r != GIMG_OK) {
        return r;
      }
    }
  }
  r = jpeg_write_marker(stream, GIMG_JPEG_MARKER_EOI, &n);
  if (r != GIMG_OK) {
    return r;
  }
  if (out_n) {
    *out_n = n;
  }
  return GIMG_OK;
}

// ---------------------------------------------------------------------------
// Thumbnails written from an item's raster: the Exif IFD1 one, and a JFIF or
// JFXX one whose item no longer holds the raster its segment's bytes hold.
// ---------------------------------------------------------------------------

/** @p raster as a whole JPEG (SOI to EOI), Huffman-coded at @p quality,
 * 4:4:4: the form of every thumbnail this writer encodes. Caller frees
 * *@p out. */
GIMG_NODISCARD static GIMG_Result jpeg_thumbnail_stream(
    const GIMG_Allocator * alloc, const GIMG_Raster * raster, unsigned quality,
    unsigned fdct_method, unsigned quant_method, const jpeg_arith_cond_t * cond,
    unsigned char ** out, size_t * out_size) {
  *out = NULL;
  *out_size = 0;
  unsigned char * scan = NULL;
  size_t scan_size = 0;
  uint16_t tq_luma[GIMG_JPEG_DQT_ENTRIES];
  uint16_t tq_chroma[GIMG_JPEG_DQT_ENTRIES];
  uint32_t tw = 0, th = 0;
  int tnc = 0;
  int prec = 8;
  // Huffman whatever the main image uses: a thumbnail is read by viewers
  // that may know nothing of Annex D, and it is too small for the
  // difference to matter.
  GIMG_Result r = jpeg_raster_to_scan_data(alloc, raster, quality, CHROMA_444,
      false, false, cond, 0, fdct_method, quant_method, 0u, &scan, &scan_size,
      NULL, NULL, tq_luma, tq_chroma, &tw, &th, &tnc, NULL, NULL, NULL, &prec,
      NULL);
  if (r != GIMG_OK || !scan) {
    gimg_free(alloc, scan);
    return r != GIMG_OK ? r : GIMG_ERR_OOM;
  }
  GIMG_Stream * mem = NULL;
  r = gimg_stream_create_memory_output_with_allocator(alloc, &mem);
  if (r == GIMG_OK) {
    size_t n = 0;
    r = jpeg_write_marker(mem, GIMG_JPEG_MARKER_SOI, &n);
    if (r == GIMG_OK) {
      r = jpeg_write_image_body(mem, tw, th, tnc, NULL, NULL, NULL, tq_luma,
          tq_chroma, scan, scan_size, 8, 0, false, cond, NULL, alloc, 0u, &n);
    }
    const void * data = NULL;
    size_t size = 0;
    if (r == GIMG_OK) {
      r = gimg_own_call(gimg_stream_output_buffer(mem, &data, &size));
    }
    if (r == GIMG_OK) {
      *out = (unsigned char *)gimg_malloc(alloc, size);
      if (!*out) {
        r = GIMG_ERR_OOM;
      }
      else {
        memcpy(*out, data, size);
        *out_size = size;
      }
    }
    gimg_stream_destroy(mem);
  }
  gimg_free(alloc, scan);
  return r;
}

/** @p raster as eight-bit RGB triples, row by row (gray repeated three
 * times, alpha left out): the form of a JFIF thumbnail and of a JFXX one of
 * three bytes a pixel. GIMG_ERR_UNSUPPORTED for another pixel format. */
GIMG_NODISCARD static GIMG_Result jpeg_thumbnail_rgb(
    const GIMG_Allocator * alloc, const GIMG_Raster * raster,
    unsigned char ** out, size_t * out_size, uint32_t * out_w,
    uint32_t * out_h) {
  unsigned char * strip = NULL;
  size_t strip_size = 0;
  uint16_t samples = 0;
  GIMG_Result r = jpeg_raster_to_uncompressed_strip(alloc, raster, &strip,
      &strip_size, out_w, out_h, &samples);
  if (r != GIMG_OK) {
    return r;
  }
  if (samples == 3u) {
    *out = strip;
    *out_size = strip_size;
    return GIMG_OK;
  }
  size_t n = 0;
  if (!gcu_safe_mul_size(strip_size, 3u, &n)) {
    gimg_free(alloc, strip);
    return GIMG_ERR_LIMIT;
  }
  unsigned char * rgb = (unsigned char *)gimg_malloc(alloc, n);
  if (!rgb) {
    gimg_free(alloc, strip);
    return GIMG_ERR_OOM;
  }
  for (size_t i = 0; i < strip_size; i++) {
    rgb[3u * i] = rgb[3u * i + 1u] = rgb[3u * i + 2u] = strip[i];
  }
  gimg_free(alloc, strip);
  *out = rgb;
  *out_size = n;
  return GIMG_OK;
}

/**
 * A JFXX APP0 payload holding @p raster: in the form of extension code
 * @p code when one can hold it - 0x10 a JPEG, else three bytes a pixel
 * (0x13; a palette one, 0x11, is written as 0x13, the same pixels) - and in
 * the other when not. GIMG_ERR_LIMIT when neither fits one segment (a 0x13
 * one is at most 255 by 255), GIMG_ERR_UNSUPPORTED when the raster is in a
 * format neither takes. Caller frees *@p out.
 */
GIMG_NODISCARD static GIMG_Result jpeg_jfxx_from_raster(
    const GIMG_Allocator * alloc, const GIMG_Raster * raster, uint8_t code,
    unsigned quality, unsigned fdct_method, unsigned quant_method,
    const jpeg_arith_cond_t * cond, unsigned char ** out, size_t * out_len) {
  *out = NULL;
  *out_len = 0;
  GIMG_Result last = GIMG_ERR_UNSUPPORTED;
  for (int pass = 0; pass < 2; pass++) {
    const bool want_jpeg = (pass == 0) == (code == 0x10u);
    unsigned char * body = NULL;
    size_t body_size = 0;
    uint32_t w = 0, h = 0;
    GIMG_Result r = want_jpeg
        ? jpeg_thumbnail_stream(alloc, raster, quality, fdct_method,
              quant_method, cond, &body, &body_size)
        : jpeg_thumbnail_rgb(alloc, raster, &body, &body_size, &w, &h);
    if (r == GIMG_ERR_OOM) {
      return r;
    }
    if (r != GIMG_OK) {
      last = last == GIMG_ERR_LIMIT ? last : r;
      continue;
    }
    const size_t head = want_jpeg ? 6u : 8u;
    if ((!want_jpeg && (w > 255u || h > 255u)) ||
        body_size > GIMG_JPEG_MAX_APP_PAYLOAD - head) {
      gimg_free(alloc, body);
      last = GIMG_ERR_LIMIT;
      continue;
    }
    unsigned char * p = (unsigned char *)gimg_malloc(alloc, head + body_size);
    if (!p) {
      gimg_free(alloc, body);
      return GIMG_ERR_OOM;
    }
    memcpy(p, "JFXX\0", 5);
    p[5] = want_jpeg ? 0x10u : 0x13u;
    if (!want_jpeg) {
      p[6] = (unsigned char)w;
      p[7] = (unsigned char)h;
    }
    memcpy(p + head, body, body_size);
    gimg_free(alloc, body);
    *out = p;
    *out_len = head + body_size;
    return GIMG_OK;
  }
  return last;
}

/**
 * The JFIF APP0 payload @p header (its first twelve bytes: identifier,
 * version, units, densities) with @p raster as its thumbnail, three bytes a
 * pixel as JFIF 1.02 has it, when the segment can hold it (at most 255 by 255,
 * and 65,533 bytes in all); else with none, and *@p moved set: the caller
 * puts the thumbnail in a JFXX segment behind it. Caller frees *@p out.
 */
GIMG_NODISCARD static GIMG_Result jpeg_jfif_from_raster(
    const GIMG_Allocator * alloc, const unsigned char * header,
    const GIMG_Raster * raster, unsigned char ** out, size_t * out_len,
    bool * moved) {
  *out = NULL;
  *out_len = 0;
  *moved = false;
  unsigned char * rgb = NULL;
  size_t rgb_size = 0;
  uint32_t w = 0, h = 0;
  GIMG_Result r = jpeg_thumbnail_rgb(alloc, raster, &rgb, &rgb_size, &w, &h);
  if (r == GIMG_ERR_OOM) {
    return r;
  }
  if (r != GIMG_OK || w > 255u || h > 255u ||
      rgb_size > GIMG_JPEG_MAX_APP_PAYLOAD - GIMG_JPEG_JFIF_APP0_FIXED_LEN) {
    gimg_free(alloc, rgb);
    rgb = NULL;
    rgb_size = 0;
    w = h = 0;
    *moved = true;
  }
  unsigned char * p = (unsigned char *)gimg_malloc(
      alloc, GIMG_JPEG_JFIF_APP0_FIXED_LEN + rgb_size);
  if (!p) {
    gimg_free(alloc, rgb);
    return GIMG_ERR_OOM;
  }
  memcpy(p, header, 12u);
  p[12] = (unsigned char)w;
  p[13] = (unsigned char)h;
  if (rgb_size > 0u) {
    memcpy(p + GIMG_JPEG_JFIF_APP0_FIXED_LEN, rgb, rgb_size);
  }
  gimg_free(alloc, rgb);
  *out = p;
  *out_len = GIMG_JPEG_JFIF_APP0_FIXED_LEN + rgb_size;
  return GIMG_OK;
}

/** A TIFF blob with only an IFD0 (empty) and an IFD1 holding @p raster in
 * Exif's thumbnail form @p fmt (GIMG_EXIF_THUMB_FORMAT_UNCOMPRESSED, or
 * JPEG: option validation has refused every other value), for
 * gimg_exif_with_thumbnail_of() to put in a document's own Exif, or to write
 * as the Exif of a document that has none. Caller frees *@p out. */
GIMG_NODISCARD static GIMG_Result jpeg_exif_thumbnail_blob(
    const GIMG_Allocator * alloc, const GIMG_Raster * raster, unsigned fmt,
    unsigned quality, unsigned fdct_method, unsigned quant_method,
    const jpeg_arith_cond_t * cond, void ** out, size_t * out_size) {
  *out = NULL;
  *out_size = 0;
  if (fmt == GIMG_EXIF_THUMB_FORMAT_UNCOMPRESSED) {
    unsigned char * strip = NULL;
    size_t strip_size = 0;
    uint32_t w = 0, h = 0;
    uint16_t samples = 0;
    GIMG_Result r = jpeg_raster_to_uncompressed_strip(
        alloc, raster, &strip, &strip_size, &w, &h, &samples);
    if (r == GIMG_OK) {
      r = gimg_exif_build_with_thumbnail_uncompressed(alloc, NULL, 0, strip,
          strip_size, w, h, samples, 8, out, out_size);
    }
    gimg_free(alloc, strip);
    return r;
  }
  unsigned char * jpeg = NULL;
  size_t jpeg_size = 0;
  GIMG_Result r = jpeg_thumbnail_stream(alloc, raster, quality, fdct_method,
      quant_method, cond, &jpeg, &jpeg_size);
  if (r == GIMG_OK) {
    r = gimg_exif_build_with_thumbnail_jpeg(
        alloc, NULL, 0, jpeg, jpeg_size, out, out_size);
  }
  gimg_free(alloc, jpeg);
  return r;
}

/** One APP segment's payload to write, owned. */
typedef struct {
  unsigned char * data;
  size_t len;
} jpeg_out_segment_t;

/** A list of those, grown one at a time. */
typedef struct {
  jpeg_out_segment_t * seg;
  size_t count;
} jpeg_out_segments_t;

/** Append @p data (owned from here on; freed on failure). */
GIMG_NODISCARD static GIMG_Result jpeg_out_push(const GIMG_Allocator * alloc,
    jpeg_out_segments_t * list, unsigned char * data, size_t len) {
  size_t bytes = 0;
  jpeg_out_segment_t * grown =
      gcu_safe_mul_size(list->count + 1u, sizeof(*grown), &bytes)
      ? (jpeg_out_segment_t *)gimg_realloc(alloc, list->seg, bytes)
      : NULL;
  if (!grown) {
    gimg_free(alloc, data);
    return GIMG_ERR_OOM;
  }
  list->seg = grown;
  grown[list->count].data = data;
  grown[list->count].len = len;
  list->count++;
  return GIMG_OK;
}

static void jpeg_out_free(const GIMG_Allocator * alloc, jpeg_out_segments_t * list) {
  for (size_t i = 0; i < list->count; i++) {
    gimg_free(alloc, list->seg[i].data);
  }
  gimg_free(alloc, list->seg);
  list->seg = NULL;
  list->count = 0;
}

/** The raster of thumbnail item @p item, decoding it when none is attached;
 * *@p owned says the caller frees it. NULL when it cannot be had. */
static GIMG_Raster * jpeg_thumbnail_raster_of(
    const GIMG_Item * item, bool * owned, GIMG_Result * r) {
  *owned = false;
  *r = GIMG_OK;
  GIMG_Raster * raster = gimg_item_raster(item);
  if (raster) {
    return raster;
  }
  *r = gimg_item_decode((GIMG_Item *)item, NULL, &raster);
  if (*r == GIMG_OK && raster) {
    *owned = true;
    return raster;
  }
  return NULL;
}

/** What became of an Exif IFD1 in TIFF TechNote 2's form: jpeg_exif_tn2(). */
typedef enum {
  JPEG_TN2_NONE = 0,   ///< IFD1 is not Compression 7.
  JPEG_TN2_RELABELLED, ///< Written as Compression 6 from its own JPEG data.
  JPEG_TN2_REENCODED,  ///< Written as Compression 6 from its decoded pixels.
  JPEG_TN2_DROPPED     ///< Neither: IFD1 is left out.
} jpeg_tn2_t;

/**
 * An Exif IFD1 that says Compression 7 - TIFF TechNote 2's JPEG, which Exif
 * 2.3 does not define for a thumbnail (it defines 1 and 6, 4.6.5) - is not
 * written back as it came, even untouched. *@p how says what is written
 * instead, *@p made how a relabelled stream was made, and *@p out (for
 * gimg_exif_with_thumbnail_of()) the new IFD1:
 *
 *  - The same JPEG data as Compression 6, JPEGInterchangeFormat pointing at
 *    it, when gimg_jpeg_tn2_stream() makes one complete interchange stream of
 *    it: the one strip by itself, byte for byte, or else behind the
 *    JPEGTables it was abbreviated against, as a reader joins them; with the
 *    Huffman tables the decoder read it with written into it where the
 *    stream left them to a reader (Annex K's for tables 0 and 1); and a
 *    thumbnail split across strips joined into one frame, a restart marker at
 *    each seam. No coefficient changes.
 *  - Re-encoded as Exif's JPEG from @p thumb_item's raster - the thumbnail
 *    as this library read it - when no such stream can be made (strips of a
 *    progressive frame, strips whose tables differ).
 *  - Left out, when there is no raster either (a thumbnail the reader could
 *    not take, or a caller's Exif block, which has no item).
 *
 * IFD1's resolution goes with it (gimg_exif_build_with_thumbnail_jpeg_like()).
 * @return GIMG_OK whatever became of it; GIMG_ERR_OOM.
 */
GIMG_NODISCARD static GIMG_Result jpeg_exif_tn2(const GIMG_Allocator * alloc,
    const unsigned char * tiff, size_t tiff_size, const GIMG_Item * thumb_item,
    unsigned quality, unsigned fdct_method, unsigned quant_method,
    const jpeg_arith_cond_t * cond, void ** out, size_t * out_size,
    jpeg_tn2_t * how, gimg_jpeg_tn2_how_t * made) {
  *out = NULL;
  *out_size = 0;
  *how = JPEG_TN2_NONE;
  memset(made, 0, sizeof(*made));
  gimg_exif_tiff_jpeg_parts_t parts;
  GIMG_Result r = gimg_exif_tiff_jpeg_parts(tiff, tiff_size, &parts);
  if (!parts.compression_7) {
    return GIMG_OK;
  }
  unsigned char * stream = NULL;
  size_t stream_len = 0;
  r = gimg_jpeg_tn2_stream(alloc, tiff, tiff_size, &stream, &stream_len, made);
  if (r == GIMG_ERR_OOM) {
    return r;
  }
  if (stream) {
    r = gimg_exif_build_with_thumbnail_jpeg_like(
        alloc, tiff, tiff_size, stream, stream_len, out, out_size);
    gimg_free(alloc, stream);
    if (r == GIMG_ERR_OOM) {
      return r;
    }
    if (r == GIMG_OK && *out) {
      *how = JPEG_TN2_RELABELLED;
      return GIMG_OK;
    }
    gimg_free(alloc, *out);
    *out = NULL;
    *out_size = 0;
  }
  memset(made, 0, sizeof(*made));
  if (thumb_item) {
    bool owned = false;
    GIMG_Raster * raster = jpeg_thumbnail_raster_of(thumb_item, &owned, &r);
    if (raster) {
      r = jpeg_exif_thumbnail_blob(alloc, raster, GIMG_EXIF_THUMB_FORMAT_JPEG,
          quality, fdct_method, quant_method, cond, out, out_size);
    }
    if (owned) {
      gimg_raster_destroy(raster);
    }
    if (r == GIMG_ERR_OOM) {
      return r;
    }
    if (r == GIMG_OK && *out) {
      *how = JPEG_TN2_REENCODED;
      return GIMG_OK;
    }
    gimg_free(alloc, *out);
    *out = NULL;
    *out_size = 0;
  }
  *how = JPEG_TN2_DROPPED;
  return GIMG_OK;
}

/**
 * Say in the save report what became of a TechNote 2 thumbnail
 * (jpeg_exif_tn2()), once it has been written (@p written) or left out.
 */
static void jpeg_note_tn2(jpeg_tn2_t how, const gimg_jpeg_tn2_how_t * made,
    bool written) {
  if (how == JPEG_TN2_RELABELLED && written) {
    const bool seams = made->strips > 1u;
    const char * const text[2][2][2] = {
        // [supplied][joined strips][subsampled]
        {{"Thumbnail form changed: the Exif thumbnail was in TIFF TechNote "
          "2's form (IFD1 Compression 7), which Exif 2.3 does not define; it "
          "was written as Exif's JPEG (Compression 6) from the same JPEG "
          "data, not re-encoded, so no pixel of it changed",
             NULL},
            {"Thumbnail form changed: the Exif thumbnail was in TIFF TechNote "
             "2's form (IFD1 Compression 7), which Exif 2.3 does not define; "
             "its strips were joined into one JPEG stream, a restart marker "
             "at each seam, and written as Exif's JPEG (Compression 6) from "
             "the same JPEG data, not re-encoded, so no pixel of it changed",
                "Thumbnail form changed: the Exif thumbnail was in TIFF "
                "TechNote 2's form (IFD1 Compression 7), which Exif 2.3 does "
                "not define; its strips were joined into one JPEG stream, a "
                "restart marker at each seam, and written as Exif's JPEG "
                "(Compression 6) from the same JPEG data, not re-encoded, so "
                "no coefficient of it changed; its color is subsampled, and a "
                "decoder that interpolates subsampled color may read the rows "
                "beside a seam a little differently from the strips read "
                "alone"}},
        {{"Thumbnail form changed: the Exif thumbnail was in TIFF TechNote "
          "2's form (IFD1 Compression 7), which Exif 2.3 does not define; it "
          "was written as Exif's JPEG (Compression 6) from the same JPEG "
          "data, not re-encoded, so no pixel of it changed; the Huffman "
          "tables it was read with, which its stream left to a reader "
          "(T.81 Annex K's for tables 0 and 1), were supplied in it",
             NULL},
            {"Thumbnail form changed: the Exif thumbnail was in TIFF TechNote "
             "2's form (IFD1 Compression 7), which Exif 2.3 does not define; "
             "its strips were joined into one JPEG stream, a restart marker "
             "at each seam, and written as Exif's JPEG (Compression 6) from "
             "the same JPEG data, not re-encoded, so no pixel of it changed; "
             "the Huffman tables it was read with, which its stream left to "
             "a reader (T.81 Annex K's for tables 0 and 1), were supplied "
             "in it",
                "Thumbnail form changed: the Exif thumbnail was in TIFF "
                "TechNote 2's form (IFD1 Compression 7), which Exif 2.3 does "
                "not define; its strips were joined into one JPEG stream, a "
                "restart marker at each seam, and written as Exif's JPEG "
                "(Compression 6) from the same JPEG data, not re-encoded, so "
                "no coefficient of it changed; its color is subsampled, and a "
                "decoder that interpolates subsampled color may read the rows "
                "beside a seam a little differently from the strips read "
                "alone; the Huffman tables it was read with, which its stream "
                "left to a reader (T.81 Annex K's for tables 0 and 1), "
                "were supplied in it"}}};
    gimg_save_loss_note_reason(GIMG_LOSS_THUMBNAIL_FORM,
        text[made->supplied ? 1 : 0][seams ? 1 : 0]
            [seams && made->subsampled ? 1 : 0]);
  }
  else if (how == JPEG_TN2_REENCODED && written) {
    gimg_save_loss_note_reason(GIMG_LOSS_THUMBNAIL_FORM,
        "Thumbnail form changed: the Exif thumbnail was in TIFF TechNote 2's "
        "form (IFD1 Compression 7), which Exif 2.3 does not define, and its "
        "strips do not make one complete JPEG stream; it was re-encoded as "
        "Exif's JPEG (Compression 6) from its decoded pixels, which a JPEG "
        "encode does not keep exactly");
  }
  else if (how == JPEG_TN2_DROPPED) {
    gimg_save_loss_note_reason(GIMG_LOSS_ITEMS,
        "Items dropped: the Exif thumbnail was in TIFF TechNote 2's form "
        "(IFD1 Compression 7), which Exif 2.3 does not define, and could be "
        "neither written as Exif's JPEG from its own data (its strips do not "
        "make one complete JPEG stream) nor re-encoded (it was not read); "
        "IFD1 was left out of the Exif");
  }
}

/**
 * Whether @p item's description, @p info, was changed from what the file's
 * APP2 profile means (or from stating nothing, where it has none).
 */
GIMG_NODISCARD static GIMG_Result jpeg_color_changed(
    const GIMG_Allocator * alloc, const GIMG_Meta_Raw * meta_raw,
    const GIMG_Item * item, const GCOL_Color_Info * info, bool * out_changed) {
  *out_changed = false;
  size_t size = 0;
  unsigned char * raw = NULL;
  if (meta_raw &&
      gimg_meta_raw_get(
          meta_raw, "jpeg", GIMG_JPEG_RAW_APP2_ICC, NULL, &size) == GIMG_OK &&
      size > 0) {
    raw = (unsigned char *)gimg_malloc(alloc, size);
    if (!raw) {
      return GIMG_ERR_OOM;
    }
  }
  GIMG_Result r = raw ? gimg_meta_raw_get(
                            meta_raw, "jpeg", GIMG_JPEG_RAW_APP2_ICC, raw, &size)
                      : GIMG_OK;
  if (r == GIMG_OK) {
    // A profile from several segments is stored bare; a single segment's with
    // its 14-byte header still in front of it.
    size_t chunks = 0;
    const bool split = raw &&
        gimg_meta_raw_get(meta_raw, "jpeg", GIMG_JPEG_RAW_APP2_ICC_CHUNKS,
            NULL, &chunks) == GIMG_OK &&
        chunks >= 2;
    const size_t skip = split ? 0u : 14u;
    r = gimg_color_profile_stale(alloc, item,
        raw && size > skip ? raw + skip : NULL,
        raw && size > skip ? size - skip : 0u, info, out_changed);
  }
  gimg_free(alloc, raw);
  return r;
}

/** Restate the ColorSpace of @p exif, a buffer of the save's own, when the
 * colour description was changed. */
static void jpeg_restate_exif_color(unsigned char * exif, size_t size,
    bool changed, const GCOL_Color_Info * info) {
  if (changed &&
      gimg_exif_color_space(exif, size, gimg_color_is_srgb(info), true) < 0) {
    gimg_save_loss_note_reason(GIMG_LOSS_EXIF, GIMG_EXIF_COLOR_SPACE_UNREAD);
  }
}

GIMG_NODISCARD static GIMG_Result jpeg_save_body(GIMG_Codec * codec, const GIMG_Doc * doc,
    GIMG_Stream * stream, const char * format_name,
    const GIMG_Save_Options * options, GIMG_Save_Report * report,
    GCOL_Color_Info * out_color, void ** out_icc_copy) {
  (void)format_name;
  if (!codec || !doc || !stream || !report) {
    return GIMG_ERR_INTERNAL;
  }
  report->bytes_written = 0;
  if (gimg_doc_item_count(doc) == 0) {
    return GIMG_ERR_UNSUPPORTED; // No image to save.
  }
  GIMG_Item * item = gimg_doc_item((GIMG_Doc *)doc, 0);
  if (!item) {
    return GIMG_ERR_INTERNAL;
  }

  // Prefer a raster already attached to the item - the load, modify,
  // set_raster, save case - and otherwise decode one and own it for the
  // duration of the save.
  //
  // This used to decode only when this codec had loaded the document, which
  // made every conversion into a JPEG fail: a PNG or BMP loaded and saved as
  // a JPEG has no raster on its item and was refused with
  // GIMG_ERR_UNSUPPORTED unless the caller decoded by hand first.  Nothing
  // needed the guard - gimg_item_decode dispatches to whichever codec loaded
  // the document - and the PNG and BMP writers never had it.
  GIMG_Raster * raster = gimg_item_raster(item);
  int raster_owned = 0;
  if (!raster) {
    GIMG_Result r = gimg_item_decode(item, NULL, &raster);
    if (r != GIMG_OK || !raster) {
      return (r != GIMG_OK) ? r : GIMG_ERR_UNSUPPORTED;
    }
    raster_owned = 1;
  }

  // A JPEG has no alpha channel (T.81 describes none; JFIF has one gray or
  // three YCbCr components), so every writer below stores the color samples
  // and leaves the transparency out. Said here, on the raster as given, before
  // any narrowing could round an alpha of 65534 up to opaque; a picture with
  // no pixel to see through loses nothing and says nothing.
  gimg_save_loss_note_alpha(raster);

  // T.81 B.2.2: a frame's X and Y are sixteen bits, so 65535 is the widest
  // and tallest picture any process can write. Refused here, once, with the
  // reason, rather than by each process's own check (which stand behind it).
  if (gimg_raster_width(raster) > GIMG_JPEG_MAX_DIMENSION ||
      gimg_raster_height(raster) > GIMG_JPEG_MAX_DIMENSION) {
    if (raster_owned) {
      gimg_raster_destroy(raster);
    }
    gimg_save_refuse(GIMG_ERR_UNSUPPORTED,
        "JPEG holds at most 65535 samples a side (T.81 B.2.2: the frame "
        "header's X and Y are sixteen bits); save a larger picture as PNG or "
        "TIFF");
    return GIMG_ERR_UNSUPPORTED;
  }

  // **Inks that are not CMYK have no JPEG form.** A GIMG_CHANNEL_UNKNOWN
  // raster that states a polarity is a page of inks (a TIFF InkSet 2 page
  // decodes to one; raster.h). T.81 gives components no meaning, and the only
  // ink statement a JPEG can make is the Adobe APP14 marker, which says four
  // components are cyan, magenta, yellow and black: written out, four such
  // inks read back as Adobe CMYK, one as gray (and a negative, since the
  // polarity is dropped) and any other count as components of no meaning.
  // Every reading changes what the samples are, so the save is refused for
  // every count and every process. A raster that states no polarity claims
  // nothing about its channels and is still written as T.81 components.
  {
    const GIMG_Pixel_Format * f = gimg_raster_format(raster);
    const GCOL_Color_Info * ci = gimg_raster_color_info_const(raster);
    if (f && f->channel_model == GIMG_CHANNEL_UNKNOWN && ci &&
        ci->cmyk_polarity != GCOL_CMYK_POLARITY_UNKNOWN) {
      if (raster_owned) {
        gimg_raster_destroy(raster);
      }
      gimg_save_refuse(GIMG_ERR_UNSUPPORTED,
          "JPEG has no form for inks other than cyan, magenta, yellow and "
          "black: a four-component frame reads back as Adobe CMYK and any "
          "other count without its inks' meaning; save the inks as a TIFF "
          "(InkSet 2)");
      return GIMG_ERR_UNSUPPORTED;
    }
  }

  // T.81 Table B.2: a DCT-based frame carries 8- or 12-bit samples.  Precision
  // up to 16 exists only in a lossless frame (SOF3), so a request for 16
  // without jpeg_lossless_predictor is refused rather than quietly downgraded.
  // A lossless frame is not bound by the DCT precision rules below; declared
  // here because they need to know.
  int lossless_psv = (options && options->jpeg_lossless_predictor)
      ? (int)options->jpeg_lossless_predictor
      : 0;
  // T.81 Annex J.  Refused rather than silently ignored when combined with
  // something it cannot be: a hierarchical sequence here is built out of the
  // sequential DCT process at 8 bits, and each of these asks for a different
  // process for the frames.
  // T.81 B.2.4.3: the arithmetic coder's conditioning, built once here and
  // handed to every writer and every entropy call below.  It used to be built
  // in nine separate places from the defaults, with four more places spelling
  // the same two bytes into a DAC payload by hand, so nothing a caller said
  // could reach it.  Its ranges were checked before the writer ran
  // (gimg_save_options_refusal): conditioning a conforming decoder would
  // reject is refused rather than clamped.
  jpeg_arith_cond_t arith_cond;
  gimg_jpeg_cond_from_options(options, &arith_cond);

  int hier_levels = (options && options->jpeg_hierarchical_levels)
      ? (int)options->jpeg_hierarchical_levels
      : 0;
  // A hierarchical sequence is built out of the sequential, progressive or
  // lossless process (B.3.1 requires every frame to use the same one), and all
  // three are written here.  What it cannot do is change precision: the
  // pyramid's reconstruction is built at 8 bits.
  if (hier_levels != 0 &&
      (options && options->jpeg_precision != 0 &&
          options->jpeg_precision != 8)) {
    if (raster_owned) {
      gimg_raster_destroy(raster);
    }
    gimg_save_refuse(GIMG_ERR_UNSUPPORTED,
        "jpeg_hierarchical_levels builds every frame at 8 bits, so it cannot "
        "be combined with a jpeg_precision other than 0 or 8");
    return GIMG_ERR_UNSUPPORTED;
  }
  // T.81 A.2.3: one non-interleaved scan per component instead of one
  // interleaved scan.  Refused where the standard already fixes the scan
  // arrangement or where a different writer owns it: Annex G's progressive
  // scans carry their own script and its AC scans are non-interleaved by
  // G.1.2.2 already, a lossless frame goes through the Annex H writer, and a
  // hierarchical sequence writes its frames itself.
  int non_interleaved =
      (options && options->jpeg_non_interleaved) ? 1 : 0;
  if (non_interleaved &&
      (lossless_psv != 0 || hier_levels != 0 ||
          (options && options->jpeg_progressive))) {
    if (raster_owned) {
      gimg_raster_destroy(raster);
    }
    gimg_save_refuse(GIMG_ERR_UNSUPPORTED,
        lossless_psv != 0
            ? "jpeg_non_interleaved cannot be combined with "
              "jpeg_lossless_predictor: a lossless frame's scans are "
              "arranged by the Annex H writer, which splits them itself"
        : hier_levels != 0
            ? "jpeg_non_interleaved cannot be combined with "
              "jpeg_hierarchical_levels: a hierarchical sequence arranges "
              "its frames' scans itself"
            : "jpeg_non_interleaved cannot be combined with "
              "jpeg_progressive: a progressive frame follows its own scan "
              "script, whose AC scans are non-interleaved already (T.81 "
              "G.1.2.2)");
    return GIMG_ERR_UNSUPPORTED;
  }
  // B.2.3 Table B.3 caps Ns at 4 however wide the frame is, so a frame of more
  // than four components cannot be written as one interleaved scan at all: it
  // is split whether or not the caller asked for it (A.2.3).  Not a refusal,
  // because there is nothing wrong with the request - there is only one way to
  // honor it.
  {
    const GIMG_Pixel_Format * wide_fmt = gimg_raster_format(raster);
    // Not for a lossless frame or a hierarchical sequence: each of those
    // writes its own scans and splits them itself where B.2.3 requires it.
    if (wide_fmt &&
        wide_fmt->channel_count > (uint8_t)GIMG_JPEG_MAX_SCAN_COMPONENTS &&
        wide_fmt->channel_model == GIMG_CHANNEL_UNKNOWN &&
        !(options && options->jpeg_progressive) && lossless_psv == 0 &&
        hier_levels == 0) {
      non_interleaved = 1;
    }
  }
  if (options && options->jpeg_precision == 16 && lossless_psv == 0) {
    if (raster_owned) {
      gimg_raster_destroy(raster);
    }
    gimg_save_refuse(GIMG_ERR_UNSUPPORTED,
        "jpeg_precision 16 exists only in a lossless frame (T.81 Table B.2 "
        "gives a DCT-based frame 8 or 12 bits): set jpeg_lossless_predictor, "
        "or ask for 12");
    return GIMG_ERR_UNSUPPORTED;
  }

  // Convert when the caller asked for a precision the raster is not already in.
  // A 16-bit raster has no matching JPEG precision in a DCT-based frame, so it
  // becomes 12-bit even when the caller expressed no preference.
  //
  // None of that applies to a lossless frame: T.81 Table B.2 allows P from 2 to
  // 16 there, so a 16-bit raster is written at 16 bits and narrowing it would
  // throw away exactly what the caller asked to keep.
  if (lossless_psv == 0) {
    uint8_t want_bits = 0;
    const GIMG_Pixel_Format * fmt = gimg_raster_format(raster);
    uint8_t have_bits = fmt && fmt->channel_count > 0
        ? fmt->bits_per_channel[0]
        : 0;
    if (options && (options->jpeg_precision == 8 ||
                       options->jpeg_precision == 12)) {
      want_bits = options->jpeg_precision;
    }
    else if (have_bits == 16) {
      want_bits = 12;
    }
    if (want_bits != 0 && have_bits != want_bits &&
        (have_bits == 8 || have_bits == 12 || have_bits == 16)) {
      GIMG_Raster * converted = NULL;
      GIMG_Result r_conv =
          gimg_ops_convert_bit_depth(raster, want_bits, &converted);
      // A conversion that failed used to be dropped here, with no else: the
      // frame was then written at the precision the raster already had, and
      // the save reported GIMG_OK.  A caller who asked for eight bits got
      // twelve and was told nothing - and the way to reach it is an
      // allocation failure, which is to say the case where the caller most
      // needs to be told.
      if (r_conv != GIMG_OK || !converted) {
        if (raster_owned) {
          gimg_raster_destroy(raster);
        }
        return r_conv != GIMG_OK ? r_conv : GIMG_ERR_OOM;
      }
      if (raster_owned) {
        gimg_raster_destroy(raster);
      }
      raster = converted;
      raster_owned = 1;
    }
  }

  // A CMYK raster whose samples are the other way round - stated so, or
  // unstated and read as 0 for no ink (gimg_save_cmyk_polarity) - is
  // complemented here, because a JPEG's four components are the Adobe
  // convention and writing the samples as they stand would produce a
  // photographic negative of the picture.
  {
    GIMG_Raster * flipped = NULL;
    GIMG_Result fr = gimg_jpeg_cmyk_to_file_polarity(raster, options, &flipped);
    if (fr != GIMG_OK) {
      if (raster_owned) {
        gimg_raster_destroy(raster);
      }
      return fr;
    }
    if (flipped) {
      if (raster_owned) {
        gimg_raster_destroy(raster);
      }
      raster = flipped;
      raster_owned = 1;
    }
  }

  const GIMG_Allocator * alloc = codec->allocator;
  alloc = gimg_alloc_or_default(alloc);

  // What the APP2 writer will say about colour, captured here because the
  // raster does not live that long: the encode below produces the scan data
  // and then destroys the raster, and the APP segments are written after
  // that.  ASan caught the difference as a use-after-free the first time this
  // writer read a raster's colour, on a lossless file whose raster the save
  // had decoded for itself.
  //
  // Only the profile needs copying; the rest of GCOL_Color_Info is values.
  // The copy belongs to gimg_jpeg_save, which frees it however this returns -
  // this function has thirty-nine exits and is no place for a second thing to
  // remember.
  {
    const GCOL_Color_Info * raster_color = gimg_raster_color_info_const(raster);
    if (raster_color) {
      *out_color = *raster_color;
      out_color->icc_bytes = NULL;
      out_color->icc_size = 0;
      if (raster_color->icc_bytes && raster_color->icc_size > 0) {
        void * copy = gimg_malloc(alloc, raster_color->icc_size);
        if (!copy) {
          if (raster_owned) {
            gimg_raster_destroy(raster);
          }
          return GIMG_ERR_OOM;
        }
        memcpy(copy, raster_color->icc_bytes, raster_color->icc_size);
        *out_icc_copy = copy;
        out_color->icc_bytes = copy;
        out_color->icc_size = raster_color->icc_size;
      }
    }
  }

  // Every value below is one its field defines: gimg_doc_save() refused the
  // options before the writer ran otherwise (gimg_save_options_refusal), so
  // nothing here clamps a value or reads one as its nearest neighbour.
  unsigned quality = GIMG_JPEG_DEFAULT_QUALITY;
  if (options && options->jpeg_quality != 0) {
    quality = options->jpeg_quality;
  }

  unsigned chroma_subsampling =
      options ? options->jpeg_chroma_subsampling : (unsigned)CHROMA_420;
  // T.81 puts no color space in a frame; for four components the Adobe APP14
  // marker is the whole of it.  See GIMG_Save_Options.jpeg_cmyk_transform.
  unsigned cmyk_transform = options ? options->jpeg_cmyk_transform : 0u;
  // T.81 B.4: the abbreviated formats.  Refused where they cannot mean
  // anything: a hierarchical sequence's frames carry their own tables (B.3.1),
  // and a lossless frame's Huffman table is generated from the very
  // coefficients it codes, so it cannot be written before them.
  unsigned abbreviated =
      (options && options->jpeg_abbreviated) ? options->jpeg_abbreviated : 0u;
  if (abbreviated != 0u && (hier_levels != 0 || lossless_psv != 0)) {
    if (raster_owned) {
      gimg_raster_destroy(raster);
    }
    gimg_save_refuse(GIMG_ERR_UNSUPPORTED,
        hier_levels != 0
            ? "jpeg_abbreviated cannot be combined with "
              "jpeg_hierarchical_levels: the frames of a hierarchical "
              "sequence carry their own tables (T.81 B.3.1)"
            : "jpeg_abbreviated cannot be combined with "
              "jpeg_lossless_predictor: a lossless frame's Huffman table is "
              "made from the differences it codes, so it cannot be written "
              "apart from them");
    return GIMG_ERR_UNSUPPORTED;
  }
  bool progressive = (options && options->jpeg_progressive) ? true : false;
  bool arithmetic = (options && options->jpeg_arithmetic) ? true : false;
  GIMG_Result r;
  if (lossless_psv != 0) {
    if (progressive) {
      // T.81 puts progression in the DCT-based processes only: there is no
      // progressive lossless frame to write.  Arithmetic is fine - that is
      // SOF11, Table B.1.
      if (raster_owned) {
        gimg_raster_destroy(raster);
      }
      gimg_save_refuse(GIMG_ERR_UNSUPPORTED,
          "jpeg_progressive cannot be combined with jpeg_lossless_predictor: "
          "T.81 has progression in the DCT-based processes only");
      return GIMG_ERR_UNSUPPORTED;
    }
  }
  uint16_t restart_interval = (options && options->jpeg_restart_interval != 0)
      ? options->jpeg_restart_interval
      : 0;
  unsigned fdct_method =
      options ? options->jpeg_fdct_method : (unsigned)GIMG_JPEG_FDCT_LOEFFLER;
  unsigned quant_method =
      options ? options->jpeg_quant_method : (unsigned)GIMG_JPEG_QUANT_RECIP;
  uint16_t quant_luma[GIMG_JPEG_DQT_ENTRIES];
  uint16_t quant_chroma[GIMG_JPEG_DQT_ENTRIES];
  unsigned char * scan_data = NULL;
  size_t scan_size = 0;
  int16_t * coef_buffer = NULL;
  size_t total_blocks = 0;
  uint32_t width = 0, height = 0;
  int num_components = 0;
  // One for every component a frame can have (an initialiser of eight ones
  // left the rest zero, which is what a builder that did not write them
  // handed on).
  uint8_t h_samp[GIMG_JPEG_MAX_COMPONENTS];
  uint8_t v_samp[GIMG_JPEG_MAX_COMPONENTS];
  memset(h_samp, 1, sizeof h_samp);
  memset(v_samp, 1, sizeof v_samp);
  // T.81 B.2.2/B.2.3: which table set each component names.  Filled by
  // jpeg_raster_to_scan_data and used by every writer below, so that the
  // frame header, the scan header and the entropy coder agree.
  uint8_t tbl_sel[GIMG_JPEG_MAX_COMPONENTS] = {0, 1, 1, 1, 1, 1, 1, 1};
  // -1 unless the frame needs an Adobe APP14 marker (four components).
  int adobe_transform = -1;
  // Set when the metadata pass re-emitted a preserved Adobe marker, so that
  // the fallback below does not write a second one.
  int adobe_marker_written = 0;
  int precision = 8;
  // T.81 Annex H: one interleaved scan, or one per component when the frame is
  // wider than B.2.3 lets a scan name.
  gimg_jpeg_lossless_scan_t lossless_scans[GIMG_JPEG_MAX_COMPONENTS];
  unsigned lossless_num_scans = 0;
  memset(lossless_scans, 0, sizeof(lossless_scans));
  // T.81 Annex J: a pyramid of frames rather than one.  Built here, before the
  // markers are written, because each frame depends on the reconstruction of
  // the one before it and they cannot be produced as they are emitted.
  // On the heap, and only for a pyramid: the array is about 263 KB, and it was
  // on the stack of every save, hierarchical or not - more than a default
  // musl thread stack holds.
  gimg_jpeg_enc_frame_t * hier_frames = NULL;
  unsigned hier_num_frames = 0;
  // Whether the sequence's three components are color, which decides whether
  // it needs an Adobe marker saying they are not.
  int hier_is_color = 1;
  if (hier_levels != 0) {
    hier_frames = (gimg_jpeg_enc_frame_t *)gimg_calloc(
        alloc, GIMG_JPEG_MAX_FRAMES, sizeof(gimg_jpeg_enc_frame_t));
    if (!hier_frames) {
      if (raster_owned) {
        gimg_raster_destroy(raster);
      }
      return GIMG_ERR_OOM;
    }
    gimg_jpeg_default_quant_scaled(quality, quant_luma, quant_chroma);
    width = gimg_raster_width(raster);
    height = gimg_raster_height(raster);
    precision = 8;
    // B.3.1: every frame of a sequence uses the same process, so the option
    // names it once for the whole pyramid.
    {
      const GIMG_Pixel_Format * hf = gimg_raster_format(raster);
      hier_is_color = hf && (hf->channel_model == GIMG_CHANNEL_RGB ||
                                 hf->channel_model == GIMG_CHANNEL_RGBA);
    }
    gimg_jpeg_hier_process_t hier_process = GIMG_JPEG_HIER_SEQUENTIAL;
    if (lossless_psv != 0) {
      hier_process = GIMG_JPEG_HIER_LOSSLESS;
    }
    else if (options && options->jpeg_progressive) {
      hier_process = GIMG_JPEG_HIER_PROGRESSIVE;
    }
    r = gimg_jpeg_encode_hierarchical(alloc, raster, hier_levels, arithmetic,
        hier_process, lossless_psv, &arith_cond, fdct_method,
        restart_interval, quant_luma, quant_chroma, hier_frames,
        &hier_num_frames, &num_components, &precision);
    if (raster_owned) {
      gimg_raster_destroy(raster);
    }
    if (r != GIMG_OK) {
      gimg_free(alloc, hier_frames);
      return r;
    }
    goto have_scan;
  }
  if (lossless_psv != 0) {
    // T.81 does not say a restart interval must begin at the start of a row,
    // but a lossless interval resets the prediction, and what "the first row of
    // the interval" means when an interval starts mid-row is not defined
    // anywhere.  Implementations resolve that by requiring alignment - libjpeg
    // refuses to decode an unaligned one outright - so round down to whole
    // rows rather than write a file the most widely used decoder rejects.
    if (restart_interval > 0) {
      uint32_t rw = gimg_raster_width(raster);
      if (rw > 0) {
        uint32_t rows = restart_interval / rw;
        uint32_t snapped = rows > 0 ? rows * rw : rw;
        restart_interval =
            (snapped > 0xFFFFu) ? (uint16_t)0 : (uint16_t)snapped;
      }
    }
    r = gimg_jpeg_encode_lossless(alloc, raster, lossless_psv, restart_interval,
        arithmetic, &arith_cond, lossless_scans, &lossless_num_scans, &width,
        &height, &num_components, &precision);
    if (raster_owned) {
      gimg_raster_destroy(raster);
    }
    if (r != GIMG_OK) {
      return r;
    }
    goto have_scan;
  }
  // A non-interleaved frame is written from the coefficient buffer rather than
  // from a finished scan, because it needs the blocks again, one component at
  // a time.  That is the same buffer the progressive path asks for.
  r = jpeg_raster_to_scan_data(alloc, raster, quality, chroma_subsampling,
      progressive || non_interleaved, arithmetic, &arith_cond, restart_interval,
      fdct_method, quant_method, cmyk_transform,
      &scan_data,
      &scan_size, &coef_buffer, &total_blocks, quant_luma, quant_chroma, &width,
      &height, &num_components, h_samp, v_samp, tbl_sel, &precision,
      &adobe_transform);
  if (raster_owned) {
    gimg_raster_destroy(raster);
  }
  if (r != GIMG_OK) {
    return r;
  }
have_scan:;
  // Use progressive image body when we have coefficient buffer (8-bit progressive, or 12/16-bit
  // which use coef path for both baseline and progressive).
  bool use_progressive_body = (coef_buffer != NULL) && !non_interleaved;
  if (use_progressive_body) {
    if (!coef_buffer) {
      return GIMG_ERR_OOM;
    }
  }
  else if (non_interleaved) {
    // The scans have not been encoded yet; the coefficients are what must have
    // survived.
    if (!coef_buffer) {
      return GIMG_ERR_OOM;
    }
  }
  else if (hier_levels == 0 && lossless_psv == 0) {
    // A zero-byte arithmetic scan is legitimate; see jpeg_raster_to_scan_data.
    if (!scan_data && !(arithmetic && scan_size == 0)) {
      return GIMG_ERR_OOM;
    }
  }
  // The lossless path keeps its scans in lossless_scans and frees them itself;
  // scan_data is NULL there and there is nothing for this to own.
  void * to_free = (use_progressive_body || non_interleaved)
      ? (void *)coef_buffer
      : (void *)scan_data;

  size_t written = 0;
  r = gimg_stream_write(
      stream, gimg_jpeg_signature, GIMG_JPEG_SIGNATURE_LEN, &written);
  if (r != GIMG_OK) {
    goto done;
  }
  report->bytes_written += written;

  // APP segments per metadata policy (order: APP0, APP1 EXIF, APP1 XMP,
  // APP2 ICC, APP13, APP14, the rest), then COM, all before SOF. JFIF 1.02
  // and Exif 2.3 each put their segment directly after SOI; until 2026-11-30
  // the comment came first, so every file with a description broke both.
  {
    GIMG_Meta_Policy policy =
        options ? options->metadata_policy : GIMG_META_PRESERVE_ALL;
    uint32_t x_dpi = 0, y_dpi = 0;
    GIMG_Meta_Common * meta_common = gimg_doc_meta_common(doc);
    if (!meta_common ||
        gimg_meta_common_dpi(meta_common, &x_dpi, &y_dpi) != GIMG_OK) {
      x_dpi = y_dpi = 0u; // No common metadata, no resolution.
    }
    GIMG_Meta_Raw * meta_raw = gimg_doc_meta_raw(doc);

    // APP0: from meta_raw when preserving and present, else minimal (JFIF).
    //
    // Not for a three-component lossless frame, though.  JFIF declares
    // three-component data to be YCbCr, and a decoder that sees a JFIF marker
    // takes it at its word ahead of anything the Adobe marker says - libjpeg
    // does exactly that in jdmaster.c.  A lossless frame stores RGB, because
    // the YCbCr conversion is not reversible, so a JFIF marker here is simply
    // false: it made libjpeg refuse the file with "unsupported color
    // conversion request".  libjpeg's own lossless RGB output carries the
    // Adobe marker and no JFIF, and so does ours now.
    // A four-component frame gets no JFIF marker either.  JFIF describes
    // grayscale or YCbCr data and says nothing about four components; libjpeg
    // writes none for a CMYK or YCCK file (jcparam.c sets write_JFIF_header
    // for JCS_GRAYSCALE and JCS_YCbCr only), and the Adobe marker below is
    // what carries the color instead.
    // JFIF declares three-component data to be YCbCr and says nothing about
    // any other count, so it is written only for the frames it describes.
    // adobe_transform >= 0 marks a frame that carries its meaning in an Adobe
    // marker instead, and the two must not contradict each other: a decoder
    // that sees JFIF takes it at its word ahead of Adobe.
    int suppress_jfif = (lossless_psv != 0 && num_components == 3) ||
        num_components == 4 || num_components == 2 || num_components > 4 ||
        adobe_transform >= 0 ||
        // A hierarchical sequence writes its own Adobe marker where its three
        // components are not YCbCr, and JFIF beside it would contradict it: a
        // decoder that sees JFIF takes it at its word first.
        (hier_levels != 0 && !hier_is_color);
    // The density and the aspect ratio live in the JFIF header, so a frame
    // written without one carries neither, and a ratio is not written beside
    // a resolution: the two share the density fields, and a size says more.
    const jpeg_density_t density = jpeg_density_for(doc, policy);
    {
      uint32_t par_num = 0u, par_den = 0u;
      const bool ratio = gimg_save_loss_nonsquare_aspect(doc, &par_num, &par_den);
      const bool dpi = x_dpi > 0u && y_dpi > 0u;
      // The resolution takes the fields only when it fits them; one past 16
      // bits is left out, and then a ratio is written in its place.
      const bool dpi_fits = dpi && x_dpi <= 0xFFFFu && y_dpi <= 0xFFFFu;
      if (suppress_jfif) {
        if (dpi) {
          gimg_save_loss_note_reason(GIMG_LOSS_RESOLUTION,
              "Resolution dropped: a JPEG of this color model or coding is "
              "written without a JFIF header, which is where the JPEG writer "
              "states the density");
        }
        if (ratio) {
          gimg_save_loss_note_reason(GIMG_LOSS_ASPECT,
              "Pixel aspect ratio dropped: a JPEG of this color model or "
              "coding is written without a JFIF header, which is where the "
              "JPEG writer states it");
        }
      }
      else {
        if (dpi && !dpi_fits) {
          // It used to be written cut to its low sixteen bits, a resolution
          // nobody stated.
          gimg_save_loss_note_reason(GIMG_LOSS_RESOLUTION,
              "Resolution dropped: a term is past the 16 bits of a JFIF "
              "density field");
        }
        if (ratio && dpi_fits) {
          gimg_save_loss_note_reason(GIMG_LOSS_ASPECT,
              "Pixel aspect ratio dropped: the JFIF density states the "
              "resolution, which takes the ratio's place");
        }
        else if (ratio && (par_num > 0xFFFFu || par_den > 0xFFFFu)) {
          gimg_save_loss_note_reason(GIMG_LOSS_ASPECT,
              "Pixel aspect ratio dropped: a term is past the 16 bits of a "
              "JFIF density field");
        }
      }
    }
    // The thumbnails a JPEG holds in JFIF and JFXX segments, each an item
    // named by the raw block it came in (gimg_jpeg_thumb_item_of()). A block
    // whose item still holds the raster its bytes hold is written as it came;
    // one whose item was given another raster, or whose raster was written
    // to, is written from the raster, in its own form when that holds it and
    // in another valid one when not; one whose item is gone loses its
    // thumbnail. A block no item came from (one a caller attached) is written
    // as it is. Until 2026-11-30 every block was written as it came, so a
    // caller who replaced or edited a JFIF or JFXX thumbnail saved the old
    // one.
    const bool raw_policy =
        policy != GIMG_META_DROP_ALL && policy != GIMG_META_KEEP_COMMON_ONLY;
    const unsigned thumb_quality_jfxx =
        (options && options->exif_thumbnail_quality != 0)
        ? options->exif_thumbnail_quality
        : GIMG_JPEG_DEFAULT_QUALITY;
    jpeg_out_segments_t jfxx_out = {NULL, 0u};
    unsigned char * app0_out = NULL;
    size_t app0_out_len = 0;
    bool thumb_left_out = false;
    // The JFIF APP0 the file arrived with is kept by the policies that keep
    // raw blocks, for what else it holds (its version and thumbnail); its
    // density fields are the document's either way.
    size_t app0_len = 0;
    if (!suppress_jfif && raw_policy && meta_raw &&
        gimg_meta_raw_get(
            meta_raw, "jpeg", GIMG_JPEG_RAW_APP0, NULL, &app0_len) == GIMG_OK &&
        app0_len >= GIMG_JPEG_JFIF_APP0_FIXED_LEN) {
      unsigned char * app0_buf = (unsigned char *)gimg_malloc(alloc, app0_len);
      if (!app0_buf) {
        // This used to write no APP0 at all and succeed.
        r = GIMG_ERR_OOM;
        goto done;
      }
      r = gimg_meta_raw_get(
          meta_raw, "jpeg", GIMG_JPEG_RAW_APP0, app0_buf, &app0_len);
      if (r != GIMG_OK || memcmp(app0_buf, "JFIF\0", 5) != 0) {
        gimg_free(alloc, app0_buf);
        r = GIMG_OK;
      }
      else {
        const size_t ti = gimg_jpeg_thumb_item_of(doc, GIMG_JPEG_RAW_APP0, 0u);
        const GIMG_Item * item = ti != SIZE_MAX ? gimg_doc_item(doc, ti) : NULL;
        if (item && !gimg_item_holds_raw_raster(item)) {
          bool owned = false;
          GIMG_Raster * raster = jpeg_thumbnail_raster_of(item, &owned, &r);
          bool moved = true;
          if (raster) {
            r = jpeg_jfif_from_raster(
                alloc, app0_buf, raster, &app0_out, &app0_out_len, &moved);
          }
          if (r == GIMG_OK && raster && moved) {
            // Past what the JFIF APP0 holds: into a JFXX segment behind it,
            // which JFIF 1.02 gives for exactly that.
            unsigned char * x = NULL;
            size_t xn = 0;
            r = jpeg_jfxx_from_raster(alloc, raster, 0x10u, thumb_quality_jfxx,
                fdct_method, quant_method, &arith_cond, &x, &xn);
            if (r == GIMG_OK) {
              r = jpeg_out_push(alloc, &jfxx_out, x, xn);
            }
            else if (r != GIMG_ERR_OOM) {
              thumb_left_out = true;
              r = GIMG_OK;
            }
          }
          else if (r != GIMG_OK && r != GIMG_ERR_OOM) {
            thumb_left_out = true;
            r = GIMG_OK;
          }
          if (owned) {
            gimg_raster_destroy(raster);
          }
          if (!app0_out && r == GIMG_OK) {
            // The raster could not be had: the header, no thumbnail.
            app0_buf[12] = app0_buf[13] = 0u;
            app0_out = app0_buf;
            app0_out_len = GIMG_JPEG_JFIF_APP0_FIXED_LEN;
            app0_buf = NULL;
          }
          gimg_free(alloc, app0_buf);
        }
        else if (!item &&
            gimg_meta_raw_item(meta_raw, "jpeg", GIMG_JPEG_RAW_APP0, 0u) != 0u) {
          // Its thumbnail's item is gone: the header, without it.
          app0_buf[12] = app0_buf[13] = 0u;
          app0_out = app0_buf;
          app0_out_len = GIMG_JPEG_JFIF_APP0_FIXED_LEN;
        }
        else {
          app0_out = app0_buf;
          app0_out_len = app0_len;
        }
        if (r != GIMG_OK) {
          gimg_free(alloc, app0_out);
          jpeg_out_free(alloc, &jfxx_out);
          goto done;
        }
      }
    }

    // Each JFXX segment, in the order they arrived (one raw block a segment;
    // JFIF 1.02 allows several, each with its own thumbnail).
    const size_t jfxx_blocks = raw_policy
        ? gimg_meta_raw_count(meta_raw, "jpeg", GIMG_JPEG_RAW_APP0_JFXX)
        : 0u;
    bool jfxx_items = false;
    for (size_t k = 0; k < jfxx_blocks && r == GIMG_OK; k++) {
      size_t n = 0;
      r = gimg_meta_raw_get_at(
          meta_raw, "jpeg", GIMG_JPEG_RAW_APP0_JFXX, k, NULL, &n);
      if (r != GIMG_OK || n == 0u) {
        r = GIMG_OK;
        continue;
      }
      unsigned char * b = (unsigned char *)gimg_malloc(alloc, n);
      if (!b) {
        r = GIMG_ERR_OOM;
        break;
      }
      r = gimg_meta_raw_get_at(
          meta_raw, "jpeg", GIMG_JPEG_RAW_APP0_JFXX, k, b, &n);
      if (r != GIMG_OK) {
        gimg_free(alloc, b);
        break;
      }
      const size_t ti = gimg_jpeg_thumb_item_of(doc, GIMG_JPEG_RAW_APP0_JFXX, k);
      const GIMG_Item * item = ti != SIZE_MAX ? gimg_doc_item(doc, ti) : NULL;
      jfxx_items = jfxx_items || item != NULL;
      if (item && !gimg_item_holds_raw_raster(item)) {
        const uint8_t code = n > 5u ? b[5] : 0x10u;
        gimg_free(alloc, b);
        bool owned = false;
        GIMG_Raster * raster = jpeg_thumbnail_raster_of(item, &owned, &r);
        unsigned char * x = NULL;
        size_t xn = 0;
        if (raster) {
          r = jpeg_jfxx_from_raster(alloc, raster, code, thumb_quality_jfxx,
              fdct_method, quant_method, &arith_cond, &x, &xn);
        }
        if (owned) {
          gimg_raster_destroy(raster);
        }
        if (r == GIMG_OK && x) {
          r = jpeg_out_push(alloc, &jfxx_out, x, xn);
        }
        else if (r != GIMG_ERR_OOM) {
          thumb_left_out = true;
          r = GIMG_OK;
        }
      }
      else if (!item &&
          gimg_meta_raw_item(meta_raw, "jpeg", GIMG_JPEG_RAW_APP0_JFXX, k) !=
              0u) {
        gimg_free(alloc, b); // Its thumbnail's item is gone.
      }
      else {
        r = jpeg_out_push(alloc, &jfxx_out, b, n);
      }
    }
    if (r != GIMG_OK) {
      gimg_free(alloc, app0_out);
      jpeg_out_free(alloc, &jfxx_out);
      goto done;
    }
    if (thumb_left_out) {
      gimg_save_loss_note_reason(GIMG_LOSS_ITEMS,
          "Items dropped: a thumbnail no JFIF or JFXX segment can hold (past "
          "65,533 bytes in every form JFIF 1.02 gives, or in a pixel format "
          "none of them takes) was left out");
    }

    if (suppress_jfif) {
      // No JFIF header, and a JFXX segment stands behind one: the thumbnails
      // these hold have no place in this file.
      if (jfxx_out.count > 0u || jfxx_items ||
          gimg_jpeg_thumb_item_of(doc, GIMG_JPEG_RAW_APP0, 0u) != SIZE_MAX) {
        if (jfxx_items ||
            gimg_jpeg_thumb_item_of(doc, GIMG_JPEG_RAW_APP0, 0u) != SIZE_MAX) {
          gimg_save_loss_note_reason(GIMG_LOSS_ITEMS,
              "Items dropped: a JPEG of this color model or coding is written "
              "without a JFIF header, and the JFIF and JFXX thumbnails stand "
              "in one");
        }
        else {
          gimg_save_loss_note_reason(GIMG_LOSS_NATIVE,
              "Format-specific metadata dropped: a JFXX segment stands behind "
              "a JFIF header, and a JPEG of this color model or coding is "
              "written without one");
        }
      }
      jpeg_out_free(alloc, &jfxx_out);
      gimg_free(alloc, app0_out);
      app0_out = NULL;
    }
    else {
      unsigned char minimal[GIMG_JPEG_JFIF_APP0_FIXED_LEN];
      const bool own = app0_out != NULL;
      if (!own) {
        jpeg_build_minimal_app0(minimal, &density);
      }
      unsigned char * jfif_out = own ? app0_out : minimal;
      const size_t jfif_len = own ? app0_out_len : sizeof(minimal);
      jpeg_put_density(jfif_out, &density);
      // JFXX is JFIF 1.02's: a header older than that is raised to it when
      // one follows (the fields are the same in 1.01).
      if (jfxx_out.count > 0u && jfif_out[5] == 1u && jfif_out[6] < 2u) {
        jfif_out[6] = 2u;
      }
      r = jpeg_write_app_segment(stream, GIMG_JPEG_MARKER_APP0, jfif_out,
          jfif_len, &report->bytes_written);
      for (size_t k = 0; k < jfxx_out.count && r == GIMG_OK; k++) {
        r = jpeg_write_app_segment(stream, GIMG_JPEG_MARKER_APP0,
            jfxx_out.seg[k].data, jfxx_out.seg[k].len, &report->bytes_written);
      }
      jpeg_out_free(alloc, &jfxx_out);
      gimg_free(alloc, app0_out);
      app0_out = NULL;
      if (r != GIMG_OK) {
        goto done;
      }
    }

    // A damaged file's second JFIF APP0 or Exif APP1 is kept among the raw
    // blocks behind the document's (the loader said so). A JPEG holds one of
    // each, and the writer writes the document's - the first block - so the
    // rest are not written, and that is said.
    if (policy != GIMG_META_DROP_ALL && policy != GIMG_META_KEEP_COMMON_ONLY &&
        meta_raw) {
      if (gimg_meta_raw_count(meta_raw, "jpeg", GIMG_JPEG_RAW_APP0) > 1u) {
        gimg_save_loss_note_reason(GIMG_LOSS_NATIVE,
            "Format-specific metadata dropped: the document holds more than "
            "one JFIF APP0, as a damaged file can, and a JPEG has one; the "
            "JPEG writer writes the document's (the first raw block)");
      }
      if (gimg_meta_raw_count(meta_raw, "jpeg", GIMG_JPEG_RAW_APP1_EXIF) > 1u) {
        gimg_save_loss_note_reason(GIMG_LOSS_EXIF,
            "Exif dropped: the document holds more than one Exif APP1, as a "
            "damaged file can, and a JPEG has one; the JPEG writer writes the "
            "document's (the first raw block)");
      }
    }


    // APP1 EXIF / XMP and APP2 ICC only when policy preserves metadata
    if (policy != GIMG_META_DROP_ALL && policy != GIMG_META_KEEP_COMMON_ONLY) {
      // A description changed from what the file's data means: the APP2 is
      // stale and Exif's ColorSpace is restated.
      bool color_changed = false;
      r = jpeg_color_changed(alloc, meta_raw, item, out_color, &color_changed);
      if (r != GIMG_OK) {
        goto done;
      }
      // APP1 Exif, and its thumbnail in IFD1: gimg_jpeg_exif_thumb_item()'s
      // item - the one that came from IFD1, or a hand-built document's second
      // item. Exif's own thumbnail, unchanged (gimg_item_holds_raw_raster())
      // and with no thumbnail form or quality asked for, is written as it
      // came. Otherwise IFD1 is rebuilt from the item's raster inside the
      // document's own Exif (gimg_exif_with_thumbnail_of()), or removed from
      // it when that item is gone or none of its forms fits the segment.
      // Until 2026-11-30 every thumbnail was re-encoded, and into an Exif
      // built afresh from the orientation alone: every other tag the file
      // held - the camera, the dates, the exposure, the GPS IFD - was dropped
      // from each such save without a word.
      {
        static const unsigned char exif_prefix[] = {'E', 'x', 'i', 'f', 0, 0};
        size_t raw_exif_size = 0;
        const bool have_exif_raw = meta_raw &&
            gimg_meta_raw_get(meta_raw, "jpeg", GIMG_JPEG_RAW_APP1_EXIF, NULL,
                &raw_exif_size) == GIMG_OK &&
            raw_exif_size > 0;
        unsigned int thumb_fmt = options
            ? options->exif_thumbnail_format
            : (unsigned int)GIMG_EXIF_THUMB_FORMAT_DEFAULT;
        if (thumb_fmt == 0) {
          thumb_fmt = GIMG_EXIF_THUMB_FORMAT_JPEG;
        }
        const unsigned int thumb_quality =
            (options && options->exif_thumbnail_quality != 0)
            ? options->exif_thumbnail_quality
            : GIMG_JPEG_DEFAULT_QUALITY;
        const bool form_asked = options &&
            (options->exif_thumbnail_format != 0 ||
                options->exif_thumbnail_quality != 0);
        const size_t exif_item = gimg_jpeg_exif_thumb_item(doc);
        const GIMG_Item * thumb_item =
            exif_item != SIZE_MAX ? gimg_doc_item(doc, exif_item) : NULL;
        const bool exif_named = gimg_meta_raw_item(meta_raw, "jpeg",
                                    GIMG_JPEG_RAW_APP1_EXIF, 0u) != 0u;
        const bool as_it_came = have_exif_raw && thumb_item && exif_named &&
            !form_asked && gimg_item_holds_raw_raster(thumb_item);
        // IFD1 changes: rebuilt from the item, or removed with it.
        bool ifd1_changes = !as_it_came && (thumb_item || exif_named);
        jpeg_tn2_t tn2 = JPEG_TN2_NONE;
        gimg_jpeg_tn2_how_t tn2_made;
        memset(&tn2_made, 0, sizeof(tn2_made));

        // The new IFD1, as a blob of its own (an empty IFD0 and the IFD1).
        void * built = NULL;
        size_t built_size = 0;
        bool thumb_dropped = false;
        if (thumb_item && !as_it_came) {
          bool owned = false;
          GIMG_Raster * raster = jpeg_thumbnail_raster_of(thumb_item, &owned, &r);
          if (raster) {
            r = jpeg_exif_thumbnail_blob(alloc, raster, thumb_fmt,
                thumb_quality, fdct_method, quant_method, &arith_cond, &built,
                &built_size);
          }
          if (owned) {
            gimg_raster_destroy(raster);
          }
          if (r == GIMG_ERR_OOM) {
            goto done;
          }
          if (r != GIMG_OK || !built) {
            // A raster the Exif forms cannot take, or one that did not decode.
            gimg_free(alloc, built);
            built = NULL;
            thumb_dropped = true;
            r = GIMG_OK;
          }
        }

        unsigned char * to_write = NULL; // the TIFF blob, owned
        size_t to_write_size = 0;
        bool write_prefixless = false;   // a payload not "Exif\0\0": as it is
        unsigned char * exif_buf = NULL;
        if (have_exif_raw) {
          exif_buf = (unsigned char *)gimg_malloc(alloc, raw_exif_size);
          if (!exif_buf) {
            // A segment the save cannot copy is not left out of the file.
            gimg_free(alloc, built);
            r = GIMG_ERR_OOM;
            goto done;
          }
          r = gimg_meta_raw_get(meta_raw, "jpeg", GIMG_JPEG_RAW_APP1_EXIF,
              exif_buf, &raw_exif_size);
          const bool prefixed = r == GIMG_OK &&
              raw_exif_size > sizeof(exif_prefix) &&
              memcmp(exif_buf, exif_prefix, sizeof(exif_prefix)) == 0;
          // An Exif policy we cannot apply fails the save: writing the
          // original through would hand back exactly what the caller asked
          // to remove, and dropping the segment would destroy metadata whose
          // only fault is being unparseable. The stored payload is
          // "Exif\0\0" and the TIFF structure; the identifier comes off for
          // the edits and goes back on after. The loader only files a
          // payload here when it begins with the identifier, so one that
          // does not is not this code's to edit: the policy that keeps
          // everything writes it as it is.
          const bool policy_edits = policy == GIMG_META_STRIP_GPS ||
              policy == GIMG_META_NORMALIZE_EXIF ||
              policy == GIMG_META_PRESERVE_ALL;
          if (r == GIMG_OK && !prefixed) {
            if (policy_edits && policy != GIMG_META_PRESERVE_ALL) {
              r = GIMG_ERR_CORRUPT;
            }
            write_prefixless = true;
            thumb_dropped = thumb_dropped || built != NULL;
            // Not parsed, so not edited - except that the writer never emits
            // a Compression 7 IFD1, and a caller's block that is a bare TIFF
            // structure can hold one: its IFD1 is rewritten as a document's
            // is (jpeg_exif_tn2()), the block otherwise as it is and still
            // without the identifier. It has no item to re-encode from, so
            // what cannot be relabelled is left out. Until 2026-11-30 it
            // went out as it came.
            gimg_exif_tiff_jpeg_parts_t pl;
            if (r == GIMG_OK &&
                gimg_exif_tiff_jpeg_parts(exif_buf, raw_exif_size, &pl) !=
                    GIMG_ERR_INTERNAL &&
                pl.compression_7) {
              void * tn2_built = NULL;
              size_t tn2_built_size = 0;
              r = jpeg_exif_tn2(alloc, exif_buf, raw_exif_size, NULL,
                  thumb_quality, fdct_method, quant_method, &arith_cond,
                  &tn2_built, &tn2_built_size, &tn2, &tn2_made);
              void * bare = NULL;
              size_t bare_size = 0;
              if (r == GIMG_OK) {
                r = gimg_exif_without_ifd1(alloc, exif_buf, raw_exif_size,
                    &bare, &bare_size);
              }
              void * grafted = NULL;
              size_t grafted_size = 0;
              if (r == GIMG_OK && tn2_built) {
                r = gimg_exif_with_thumbnail_of(alloc, bare, bare_size,
                    tn2_built, tn2_built_size, &grafted, &grafted_size);
                if (r == GIMG_OK &&
                    grafted_size > GIMG_JPEG_MAX_APP_PAYLOAD) {
                  gimg_free(alloc, grafted);
                  grafted = NULL;
                }
                if (r == GIMG_ERR_CORRUPT || r == GIMG_ERR_LIMIT) {
                  r = GIMG_OK;
                }
                if (r == GIMG_OK && !grafted) {
                  tn2 = JPEG_TN2_DROPPED; // with it the APP1 would not fit
                }
              }
              gimg_free(alloc, tn2_built);
              if (r == GIMG_ERR_CORRUPT) {
                // A directory the parts were read from and the rest cannot
                // be: the block is not written rather than written with 7.
                r = GIMG_OK;
                write_prefixless = false;
                gimg_save_loss_note_reason(GIMG_LOSS_EXIF,
                    "Exif dropped: the document's Exif block, which has no "
                    "\"Exif\\0\\0\" identifier, holds a thumbnail in TIFF "
                    "TechNote 2's form (IFD1 Compression 7), which Exif 2.3 "
                    "does not define and this writer does not write, and its "
                    "directories could not be rewritten without it");
              }
              else if (r == GIMG_OK) {
                jpeg_note_tn2(tn2, &tn2_made, grafted != NULL);
                gimg_free(alloc, exif_buf);
                exif_buf = (unsigned char *)(grafted ? grafted : bare);
                raw_exif_size = grafted ? grafted_size : bare_size;
                if (grafted) {
                  gimg_free(alloc, bare);
                }
                bare = NULL;
                grafted = NULL;
              }
              gimg_free(alloc, grafted);
              gimg_free(alloc, bare);
            }
          }
          else if (r == GIMG_OK) {
            const unsigned char * tiff = exif_buf + sizeof(exif_prefix);
            const size_t tiff_size = raw_exif_size - sizeof(exif_prefix);
            if (!ifd1_changes) {
              // IFD1 would go out as it came: not when it says Compression
              // 7, a value Exif does not define for it. Until 2026-11-30 an
              // untouched TechNote 2 thumbnail was written back as one.
              r = jpeg_exif_tn2(alloc, tiff, tiff_size,
                  as_it_came ? thumb_item : NULL, thumb_quality, fdct_method,
                  quant_method, &arith_cond, &built, &built_size, &tn2,
                  &tn2_made);
              ifd1_changes = tn2 != JPEG_TN2_NONE;
            }
            void * bare = NULL;
            size_t bare_size = 0;
            if (r == GIMG_OK && ifd1_changes) {
              r = gimg_exif_without_ifd1(alloc, tiff, tiff_size, &bare,
                  &bare_size);
              if (r == GIMG_ERR_CORRUPT) {
                // IFD0 cannot be read, so IFD1 cannot be found: the blob
                // goes as policy has it, and a thumbnail meant for it is
                // left out.
                r = GIMG_OK;
                thumb_dropped = thumb_dropped || built != NULL;
                gimg_free(alloc, built);
                built = NULL;
              }
            }
            void * edited = NULL;
            size_t edited_size = 0;
            if (r == GIMG_OK && policy_edits) {
              r = gimg_exif_for_save(alloc, policy, bare ? bare : tiff,
                  bare ? bare_size : tiff_size, &edited, &edited_size);
            }
            const unsigned char * base = edited ? (const unsigned char *)edited
                : bare                          ? (const unsigned char *)bare
                                                : tiff;
            const size_t base_size = edited ? edited_size
                : bare                       ? bare_size
                                             : tiff_size;
            void * grafted = NULL;
            size_t grafted_size = 0;
            if (r == GIMG_OK && built) {
              r = gimg_exif_with_thumbnail_of(alloc, base, base_size, built,
                  built_size, &grafted, &grafted_size);
              if (r == GIMG_OK &&
                  grafted_size > GIMG_JPEG_MAX_APP_PAYLOAD - sizeof(exif_prefix)) {
                // The Exif with this thumbnail passes one APP1: without it.
                gimg_free(alloc, grafted);
                grafted = NULL;
                thumb_dropped = true;
              }
              else if (r == GIMG_ERR_CORRUPT || r == GIMG_ERR_LIMIT) {
                r = GIMG_OK;
                thumb_dropped = true;
              }
            }
            if (r == GIMG_OK && tn2 != JPEG_TN2_NONE) {
              jpeg_note_tn2(tn2, &tn2_made, grafted != NULL);
            }
            if (r == GIMG_OK) {
              const unsigned char * src = grafted ? (const unsigned char *)grafted
                                                  : base;
              to_write_size = grafted ? grafted_size : base_size;
              to_write = (unsigned char *)gimg_malloc(alloc, to_write_size);
              if (!to_write) {
                r = GIMG_ERR_OOM;
              }
              else {
                memcpy(to_write, src, to_write_size);
              }
            }
            gimg_free(alloc, grafted);
            gimg_free(alloc, edited);
            gimg_free(alloc, bare);
          }
        }
        else if (built) {
          // A document with no Exif of its own and a thumbnail for IFD1 (one
          // built by hand): the blob made for it is the Exif.
          if (built_size > GIMG_JPEG_MAX_APP_PAYLOAD - sizeof(exif_prefix)) {
            thumb_dropped = true;
          }
          else {
            to_write = (unsigned char *)built;
            to_write_size = built_size;
            built = NULL;
          }
        }
        gimg_free(alloc, built);
        if (r == GIMG_OK && thumb_dropped) {
          gimg_save_loss_note_reason(GIMG_LOSS_ITEMS,
              "Items dropped: a thumbnail Exif's IFD1 cannot hold (with it the "
              "Exif APP1 would pass 65,533 bytes, or its raster is in a form "
              "the Exif thumbnail writer does not take) was left out");
        }
        if (r == GIMG_OK && write_prefixless) {
          jpeg_restate_exif_color(
              exif_buf, raw_exif_size, color_changed, out_color);
          r = jpeg_write_app_segment(stream, GIMG_JPEG_MARKER_APP1, exif_buf,
              raw_exif_size, &report->bytes_written);
        }
        else if (r == GIMG_OK && to_write) {
          // A block built here for a thumbnail alone has no ColorSpace.
          if (have_exif_raw) {
            jpeg_restate_exif_color(
                to_write, to_write_size, color_changed, out_color);
          }
          const size_t n = sizeof(exif_prefix) + to_write_size;
          unsigned char * payload = (unsigned char *)gimg_malloc(alloc, n);
          if (!payload) {
            r = GIMG_ERR_OOM;
          }
          else {
            memcpy(payload, exif_prefix, sizeof(exif_prefix));
            memcpy(payload + sizeof(exif_prefix), to_write, to_write_size);
            r = jpeg_write_app_segment(stream, GIMG_JPEG_MARKER_APP1, payload,
                n, &report->bytes_written);
            gimg_free(alloc, payload);
          }
        }
        gimg_free(alloc, to_write);
        gimg_free(alloc, exif_buf);
        if (r != GIMG_OK) {
          goto done;
        }
      }

      // APP1 XMP.  A packet can carry a location (exif:GPSLatitude) and is not
      // parsed, so STRIP_GPS leaves it out, as the PNG, TIFF and WebP writers
      // do.
      size_t xmp_size = 0;
      if (meta_raw && policy != GIMG_META_STRIP_GPS &&
          gimg_meta_raw_get(meta_raw, "jpeg", GIMG_JPEG_RAW_APP1_XMP, NULL,
              &xmp_size) == GIMG_OK &&
          xmp_size > 0) {
        unsigned char * xmp_buf = (unsigned char *)gimg_malloc(alloc, xmp_size);
        if (!xmp_buf) {
          // A segment the save cannot copy is not left out of the file.
          r = GIMG_ERR_OOM;
        }
        else {
          r = gimg_meta_raw_get(
              meta_raw, "jpeg", GIMG_JPEG_RAW_APP1_XMP, xmp_buf, &xmp_size);
          // Its extended part, when the document holds one.
          size_t ext_size = 0;
          unsigned char * ext_buf = NULL;
          if (r == GIMG_OK &&
              gimg_meta_raw_get(meta_raw, "jpeg",
                  GIMG_JPEG_RAW_APP1_XMP_EXTENDED, NULL, &ext_size) == GIMG_OK &&
              ext_size > 0) {
            ext_buf = (unsigned char *)gimg_malloc(alloc, ext_size);
            r = ext_buf ? gimg_meta_raw_get(meta_raw, "jpeg",
                              GIMG_JPEG_RAW_APP1_XMP_EXTENDED, ext_buf,
                              &ext_size)
                        : GIMG_ERR_OOM;
          }
          if (r == GIMG_OK) {
            r = jpeg_write_xmp(stream, alloc, xmp_buf, xmp_size, ext_buf,
                ext_buf ? ext_size : 0u, &report->bytes_written);
          }
          gimg_free(alloc, ext_buf);
          gimg_free(alloc, xmp_buf);
        }
        if (r != GIMG_OK) {
          goto done;
        }
      }
      else if (meta_raw && policy != GIMG_META_STRIP_GPS) {
        // Extended XMP with no main packet: nothing would name it.
        size_t ext_size = 0;
        if (gimg_meta_raw_get(meta_raw, "jpeg", GIMG_JPEG_RAW_APP1_XMP_EXTENDED,
                NULL, &ext_size) == GIMG_OK &&
            ext_size > 0) {
          gimg_save_loss_note_reason(GIMG_LOSS_XMP,
              "XMP dropped: extended XMP with no main XMP packet to name it");
        }
        // A packet that arrived in another format (gimg_meta_raw_xmp()): one
        // APP1 when it fits, split into main and extended XMP when it does not.
        unsigned char * other = NULL;
        size_t other_size = 0;
        r = gimg_meta_raw_xmp_copy(alloc, meta_raw, "jpeg", &other, &other_size);
        if (r == GIMG_OK) {
          // jpeg_write_xmp() takes the APP1 payload: the signature first.
          unsigned char * payload = NULL;
          if (other_size <= SIZE_MAX - GIMG_JPEG_XMP_SIGNATURE_LEN) {
            payload = (unsigned char *)gimg_malloc(
                alloc, GIMG_JPEG_XMP_SIGNATURE_LEN + other_size);
          }
          if (!payload) {
            r = GIMG_ERR_OOM;
          }
          else {
            memcpy(payload, GIMG_JPEG_XMP_SIGNATURE, GIMG_JPEG_XMP_SIGNATURE_LEN);
            memcpy(payload + GIMG_JPEG_XMP_SIGNATURE_LEN, other, other_size);
            r = jpeg_write_xmp(stream, alloc, payload,
                GIMG_JPEG_XMP_SIGNATURE_LEN + other_size, NULL, 0u,
                &report->bytes_written);
            gimg_free(alloc, payload);
          }
          gimg_free(alloc, other);
        }
        else if (r == GIMG_ERR_UNSUPPORTED || r == GIMG_ERR_CORRUPT) {
          r = GIMG_OK; // None; CORRUPT is a JPEG pair, which is not this arm.
        }
        if (r != GIMG_OK) {
          goto done;
        }
      }

      // APP2 ICC: multi-segment (CHUNKS) or single segment (APP2_ICC).
      //
      // The segments the file came with are written again while the raster's
      // description is still what their profile means. Once it has been
      // changed they are stale, and the raster's own is written instead.
      bool wrote_icc_from_raw = false;
      size_t raw_icc_size = 0;
      const bool icc_stale = color_changed && meta_raw &&
          gimg_meta_raw_get(meta_raw, "jpeg", GIMG_JPEG_RAW_APP2_ICC, NULL,
              &raw_icc_size) == GIMG_OK &&
          raw_icc_size > 0;
      if (icc_stale && !gimg_color_states_anything(out_color)) {
        gimg_save_loss_note_reason(GIMG_LOSS_ICC, GIMG_COLOR_STALE_DROPPED);
      }
      size_t icc_chunks_size = 0;
      if (!icc_stale && meta_raw &&
          gimg_meta_raw_get(meta_raw, "jpeg", GIMG_JPEG_RAW_APP2_ICC_CHUNKS,
              NULL, &icc_chunks_size) == GIMG_OK &&
          icc_chunks_size >= 2) {
        unsigned char * chunks_buf =
            (unsigned char *)gimg_malloc(alloc, icc_chunks_size);
        if (!chunks_buf) {
          // A segment the save cannot copy is not left out of the file.
          r = GIMG_ERR_OOM;
        }
        else {
          r = gimg_meta_raw_get(meta_raw, "jpeg", GIMG_JPEG_RAW_APP2_ICC_CHUNKS,
              chunks_buf, &icc_chunks_size);
          if (r == GIMG_OK) {
            uint16_t n = (uint16_t)((chunks_buf[0] << 8) | chunks_buf[1]);
            size_t off = 2;
            for (uint16_t i = 0; i < n && off + 2 <= icc_chunks_size; i++) {
              uint16_t plen =
                  (uint16_t)((chunks_buf[off] << 8) | chunks_buf[off + 1]);
              off += 2;
              if (off + plen > icc_chunks_size) {
                r = GIMG_ERR_CORRUPT;
                break;
              }
              r = jpeg_write_app_segment(stream, GIMG_JPEG_MARKER_APP2,
                  chunks_buf + off, plen, &report->bytes_written);
              off += plen;
              if (r != GIMG_OK) {
                break;
              }
            }
          }
          gimg_free(alloc, chunks_buf);
        }
        if (r != GIMG_OK) {
          goto done;
        }
        wrote_icc_from_raw = true;
      }
      else if (!icc_stale && meta_raw) {
        size_t icc_size = 0;
        if (gimg_meta_raw_get(meta_raw, "jpeg", GIMG_JPEG_RAW_APP2_ICC, NULL,
                &icc_size) == GIMG_OK &&
            icc_size > 0) {
          unsigned char * icc_buf =
              (unsigned char *)gimg_malloc(alloc, icc_size);
          if (!icc_buf) {
            // A segment the save cannot copy is not left out of the file.
            r = GIMG_ERR_OOM;
          }
          else {
            r = gimg_meta_raw_get(
                meta_raw, "jpeg", GIMG_JPEG_RAW_APP2_ICC, icc_buf, &icc_size);
            if (r == GIMG_OK) {
              r = jpeg_write_app_segment(stream, GIMG_JPEG_MARKER_APP2, icc_buf,
                  icc_size, &report->bytes_written);
            }
            gimg_free(alloc, icc_buf);
          }
          if (r != GIMG_OK) {
            goto done;
          }
          wrote_icc_from_raw = true;
        }
      }

      // A profile the raster carries but the file did not, or one that has
      // taken the place of the file's: a profile that arrived from somewhere
      // else, such as a BMP's V5 embedded one or a PNG's iCCP, or the
      // description the caller set.
      // KEEP_RAW_ONLY writes no color of its own, except in the place of a
      // stale segment it would otherwise have kept.
      if (!wrote_icc_from_raw &&
          (policy != GIMG_META_KEEP_RAW_ONLY || icc_stale)) {
        r = jpeg_write_icc_from_info(
            stream, out_color, num_components, alloc, report);
        if (r != GIMG_OK) {
          goto done;
        }
      }

      // APP13 (IPTC/Photoshop) and APP14 (Adobe) in read order after APP2.
      size_t app13_size = 0;
      if (meta_raw &&
          gimg_meta_raw_get(meta_raw, "jpeg", GIMG_JPEG_RAW_APP13, NULL,
              &app13_size) == GIMG_OK &&
          app13_size > 0) {
        unsigned char * app13_buf =
            (unsigned char *)gimg_malloc(alloc, app13_size);
        if (!app13_buf) {
          // A segment the save cannot copy is not left out of the file.
          r = GIMG_ERR_OOM;
        }
        else {
          r = gimg_meta_raw_get(
              meta_raw, "jpeg", GIMG_JPEG_RAW_APP13, app13_buf, &app13_size);
          if (r == GIMG_OK) {
            r = jpeg_write_app_segment(stream, GIMG_JPEG_MARKER_APP13,
                app13_buf, app13_size, &report->bytes_written);
          }
          gimg_free(alloc, app13_buf);
        }
        if (r != GIMG_OK) {
          goto done;
        }
      }
      // APP14: preserved from the source, but its transform byte describes the
      // color space of the frame it accompanies, and that is this encoder's
      // frame now, not the one it came from.  A source that carried RGB with
      // transform 0 re-encodes here as YCbCr, and copying the marker across
      // unchanged leaves the file saying two contradictory things at once -
      // harmless to a decoder that reads JFIF first, as this one and libjpeg
      // do, but wrong for one that trusts Adobe.  A three-component lossless
      // frame is skipped entirely: it keeps RGB, and its body writes the
      // matching marker itself, so re-emitting this one would put two Adobe
      // segments in the file.
      size_t app14_size = 0;
      const int lossless_rgb_writes_its_own =
          (lossless_psv != 0 && num_components == 3);
      if (!lossless_rgb_writes_its_own && meta_raw &&
          gimg_meta_raw_get(meta_raw, "jpeg", GIMG_JPEG_RAW_APP14, NULL,
              &app14_size) == GIMG_OK &&
          app14_size > 0) {
        unsigned char * app14_buf =
            (unsigned char *)gimg_malloc(alloc, app14_size);
        if (!app14_buf) {
          // A segment the save cannot copy is not left out of the file.
          r = GIMG_ERR_OOM;
        }
        else {
          r = gimg_meta_raw_get(
              meta_raw, "jpeg", GIMG_JPEG_RAW_APP14, app14_buf, &app14_size);
          if (r == GIMG_OK) {
            // The payload is "Adobe\0", version, flags0, flags1, transform -
            // the transform is the twelfth byte (index 11).
            if (app14_size >= 12u && memcmp(app14_buf, "Adobe\0", 6) == 0) {
              if (num_components == 3) {
                app14_buf[11] = 1u; // YCbCr, which is what was written above.
              }
              else if (adobe_transform >= 0) {
                // Four components: the transform this frame was actually
                // written with, which is the only thing that says whether the
                // first three are CMY or YCbCr.
                app14_buf[11] = (unsigned char)adobe_transform;
              }
            }
            r = jpeg_write_app_segment(stream, GIMG_JPEG_MARKER_APP14,
                app14_buf, app14_size, &report->bytes_written);
            adobe_marker_written = 1;
          }
          gimg_free(alloc, app14_buf);
        }
        if (r != GIMG_OK) {
          goto done;
        }
      }

      // Unknown APP segments (APP3–APP15 and unhandled APP0/1/2) in read order.
      if (policy == GIMG_META_PRESERVE_ALL ||
          policy == GIMG_META_KEEP_RAW_ONLY) {
        size_t unknown_size = 0;
        if (meta_raw &&
            gimg_meta_raw_get(meta_raw, "jpeg", GIMG_JPEG_RAW_APP_UNKNOWN, NULL,
                &unknown_size) == GIMG_OK &&
            unknown_size > 0) {
          unsigned char * unknown_buf =
              (unsigned char *)gimg_malloc(alloc, unknown_size);
          if (!unknown_buf) {
            // A segment the save cannot copy is not left out of the file.
            r = GIMG_ERR_OOM;
          }
          else {
            r = gimg_meta_raw_get(meta_raw, "jpeg", GIMG_JPEG_RAW_APP_UNKNOWN,
                unknown_buf, &unknown_size);
            if (r == GIMG_OK) {
              size_t off = 0;
              while (off + 3 <= unknown_size) {
                uint8_t app_marker = unknown_buf[off];
                size_t plen = (size_t)((unknown_buf[off + 1] << 8) |
                    unknown_buf[off + 2]);
                off += 3;
                if (off + plen > unknown_size) {
                  break;
                }
                r = jpeg_write_app_segment(stream, app_marker,
                    unknown_buf + off, plen, &report->bytes_written);
                if (r != GIMG_OK) {
                  gimg_free(alloc, unknown_buf);
                  goto done;
                }
                off += plen;
              }
            }
            gimg_free(alloc, unknown_buf);
          }
        }
        if (r != GIMG_OK) {
          goto done;
        }
      }
    }
    else if (policy == GIMG_META_KEEP_COMMON_ONLY) {
      // KEEP_COMMON_ONLY drops the segments the file arrived with, but a
      // color space is not one of them: it describes what the samples mean,
      // and the PNG writer keeps it under this policy for the same reason.
      // APP2 is the only place a JPEG can say it.
      r = jpeg_write_icc_from_info(
          stream, out_color, num_components, alloc, report);
      if (r != GIMG_OK) {
        goto done;
      }
    }
  }

  // A four-component frame that did not bring an Adobe marker with it gets one
  // written here.  T.81 describes no color space, so for four components this
  // marker is the whole of it: without it a decoder has only libjpeg's
  // fallback to go on (jdapimin.c reads four components with no Adobe marker
  // as CMYK), and a YCCK frame would then be read as CMYK and come out wrong.
  // It is written whatever the metadata policy says, because it is not
  // metadata - dropping it changes what the pixels mean.  B.2.4 allows a
  // table-or-misc segment anywhere before the frame header.
  if (!adobe_marker_written && adobe_transform >= 0) {
    unsigned char app14_new[12];
    memcpy(app14_new, "Adobe", 5);
    app14_new[5] = 0x00;
    app14_new[6] = 100; // version, as libjpeg writes it
    app14_new[7] = 0x00;
    app14_new[8] = 0x00; // flags0
    app14_new[9] = 0x00;
    app14_new[10] = 0x00; // flags1
    app14_new[11] = (unsigned char)adobe_transform;
    r = jpeg_write_app_segment(stream, GIMG_JPEG_MARKER_APP14, app14_new,
        sizeof(app14_new), &report->bytes_written);
    if (r != GIMG_OK) {
      goto done;
    }
  }

  // COM, after every APP segment: see the order above.
  {
    const GIMG_Meta_Policy policy =
        options ? options->metadata_policy : GIMG_META_PRESERVE_ALL;
    GIMG_Meta_Raw * meta_raw = gimg_doc_meta_raw(doc);
    GIMG_Meta_Common * meta_common = gimg_doc_meta_common(doc);
    // COM segment(s): when policy preserves metadata, write from meta_raw if
    // present; else from meta_common description if set (programmatic case).
    if (policy != GIMG_META_DROP_ALL && policy != GIMG_META_KEEP_COMMON_ONLY) {
      size_t com_size = 0;
      bool have_com_raw = meta_raw &&
          gimg_meta_raw_get(meta_raw, "jpeg", GIMG_JPEG_RAW_COM, NULL,
              &com_size) == GIMG_OK &&
          com_size > 0;
      if (have_com_raw) {
        unsigned char * com_buf = (unsigned char *)gimg_malloc(alloc, com_size);
        if (!com_buf) {
          // A segment the save cannot copy is not left out of the file.
          r = GIMG_ERR_OOM;
        }
        else {
          r = gimg_meta_raw_get(
              meta_raw, "jpeg", GIMG_JPEG_RAW_COM, com_buf, &com_size);
          if (r == GIMG_OK) {
            size_t offset = 0;
            while (offset + 2 <= com_size) {
              uint16_t plen =
                  (uint16_t)((com_buf[offset] << 8) | com_buf[offset + 1]);
              offset += 2;
              if (offset + plen > com_size) {
                // A block whose framing does not add up (one built by hand)
                // is not this writer's to guess at; what was written stays.
                gimg_save_loss_note_reason(GIMG_LOSS_COMMENTS,
                    "Additional comments dropped: the JPEG comment block's "
                    "lengths run past its end, so the rest of it was not "
                    "written");
                break;
              }
              r = jpeg_write_app_segment(stream, GIMG_JPEG_MARKER_COM,
                  com_buf + offset, plen, &report->bytes_written);
              if (r != GIMG_OK) {
                gimg_free(alloc, com_buf);
                goto done;
              }
              offset += plen;
            }
          }
          gimg_free(alloc, com_buf);
        }
        if (r != GIMG_OK) {
          goto done;
        }
      }
      else if (meta_common) {
        const char * desc = gimg_meta_common_description(meta_common);
        if (desc) {
          size_t dlen = strlen(desc);
          // One COM segment holds 65,533 bytes. The check used to be against
          // 65,535, so a description of 65,534 or 65,535 bytes failed the
          // whole save with GIMG_ERR_LIMIT and a longer one was left out
          // without a word. Splitting it across segments is not the answer:
          // a reader takes the first comment as the description, and would
          // get the first piece of this one. It is left out, and said so.
          if (dlen <= GIMG_JPEG_MAX_APP_PAYLOAD) {
            r = jpeg_write_app_segment(stream, GIMG_JPEG_MARKER_COM,
                (const unsigned char *)desc, dlen, &report->bytes_written);
            if (r != GIMG_OK) {
              goto done;
            }
          }
          else {
            gimg_save_loss_note_reason(GIMG_LOSS_DESCRIPTION,
                "Description dropped: longer than the 65,533 bytes one JPEG "
                "comment segment holds");
          }
        }
      }
    }

  }

  if (use_progressive_body) {
    const GIMG_JPEG_Progressive_Scan * scans =
        gimg_jpeg_default_progressive_scans;
    unsigned scan_count = gimg_jpeg_default_progressive_scan_count;
    if (progressive && options && options->jpeg_progressive_config &&
        options->jpeg_progressive_config->scan_count > 0) {
      scans = options->jpeg_progressive_config->scans;
      scan_count = options->jpeg_progressive_config->scan_count;
    }
    r = jpeg_write_image_body_progressive(stream, width, height, num_components,
        num_components > 1 ? h_samp : NULL,
        num_components > 1 ? v_samp : NULL, tbl_sel, quant_luma, quant_chroma,
        coef_buffer, total_blocks, scans, scan_count, precision, arithmetic,
        &arith_cond, alloc, restart_interval, abbreviated,
        &report->bytes_written);
  }
  else if (hier_levels != 0) {
    r = jpeg_write_image_body_hierarchical(stream, width, height,
        num_components, tbl_sel, quant_luma, quant_chroma, hier_frames,
        hier_num_frames, restart_interval, arithmetic, &arith_cond,
        precision, hier_is_color, &report->bytes_written);
  }
  else if (lossless_psv != 0) {
    r = jpeg_write_image_body_lossless(stream, width, height, num_components,
        precision, lossless_psv, arithmetic, &arith_cond, lossless_scans,
        lossless_num_scans, restart_interval, &report->bytes_written);
  }
  else {
    r = jpeg_write_image_body(stream, width, height, num_components,
        num_components > 1 ? h_samp : NULL,
        num_components > 1 ? v_samp : NULL, tbl_sel, quant_luma, quant_chroma,
        scan_data, scan_size, precision, restart_interval, arithmetic,
        &arith_cond, non_interleaved ? coef_buffer : NULL, alloc, abbreviated,
        &report->bytes_written);
  }

done:
  // One exit, holding everything the encode step produced.
  //
  // This used to be a `gimg_free(alloc, to_free)` repeated at each of the
  // eighteen points where writing a segment could fail, and each of the four
  // writer branches freeing its own state at the end.  Between them they
  // covered the DCT paths and nothing else: `to_free` is NULL for a lossless
  // frame and for a hierarchical sequence, whose scans and per-frame buffers
  // were freed only by the branch that wrote them - so a sink that failed
  // anywhere in the header, a marker before the frame, leaked the entire
  // encoded image.  A budget-limited stream finds it at the first byte.
  gimg_free(alloc, to_free);
  if (hier_frames) {
    gimg_jpeg_free_enc_frames(alloc, hier_frames, hier_num_frames);
    gimg_free(alloc, hier_frames);
  }
  for (unsigned si = 0; si < lossless_num_scans; si++) {
    gimg_free(alloc, lossless_scans[si].data);
    gimg_free(alloc, lossless_scans[si].dht);
  }
  return r;
}

/**
 * Save a document as a JPEG.
 *
 * A thin owner around jpeg_save_body: the colour the APP2 writer states has
 * to outlive the raster it came from, because the raster is destroyed as soon
 * as the scan data exists and the APP segments are written after that.  The
 * body fills in the colour and hands back the one allocation behind it, which
 * is freed here however the body returned.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_save(GIMG_Codec * codec, const GIMG_Doc * doc,
    GIMG_Stream * stream, const char * format_name,
    const GIMG_Save_Options * options, GIMG_Save_Report * report) {
  GCOL_Color_Info color;
  gcol_color_info_default(&color);
  void * icc_copy = NULL;
  GIMG_Result r = jpeg_save_body(
      codec, doc, stream, format_name, options, report, &color, &icc_copy);
  gimg_free(codec ? gimg_alloc_or_default(codec->allocator) : NULL, icc_copy);
  return r;
}
