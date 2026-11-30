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
 * BMP document load: file header, DIB header (core/info/V2..V5), palette, and
 * the raw pixel bytes.
 *
 * --- Internal algorithms and design ---
 *
 * Header versions: all DIB variants share the BITMAPINFOHEADER prefix except
 * BITMAPCOREHEADER, whose width and height are 16-bit.  We read whichever
 * header the size field announces, normalize it into gimg_bmp_header_t, and
 * skip any trailing bytes of the versions we do not interpret (colorspace
 * endpoints and gamma in V4/V5).  Unknown sizes are rejected rather than
 * guessed at, because misreading the header shifts everything after it.
 *
 * Channel masks: BI_BITFIELDS supplies explicit red/green/blue masks, and
 * BI_ALPHABITFIELDS (or a V3+ header) adds an alpha mask.  For BI_RGB we
 * install the implied masks instead, which is where a common BMP bug lives:
 * 16-bit BI_RGB is 5-5-5, *not* 5-6-5.  Writers that want 5-6-5 must declare
 * BI_BITFIELDS.  Masks are required to be non-empty and contiguous.
 *
 * Bounds: every palette index is validated against the number of entries the
 * file actually carries, including on the RLE paths.  The pixel buffer is
 * sized from the stride and height computed here rather than from
 * biSizeImage, which is attacker-controlled and often zero.
 *
 * Limits: GIMG_Load_Options.limits caps the pixel count (max_decoded_pixels)
 * and the pixel data allocation (max_memory) before either is committed.
 */

#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/color/color.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/stream.h>
#include <stdint.h>
#include <string.h>

#include "../../container/doc_internal.h"
#include "../../core/alloc_internal.h"
#include "../../core/color_desc_internal.h"
#include "../../core/diagnostics_internal.h"
#include "../../core/limits_internal.h"
#include "../../core/resolution_internal.h"
#include "../../core/safe_math_internal.h"
#include "../codec_internal.h"
#include "bmp_internal.h"
#include "../../core/result_internal.h"

/** Append a load diagnostic tagged with the codec name and stream offset. */
static void bmp_load_diag(GIMG_Diagnostics * d, size_t offset,
    const char * action) {
  if (!d) {
    return;
  }
  gimg_diag_add(d, "bmp", GIMG_DIAG_NO_INDEX, GIMG_DIAG_NO_INDEX, offset, 0u, GIMG_DIAG_ERROR, action);
}

/** A load-time recovery from @p cause: something the load adjusted or
 * dropped and went on without. */
static void bmp_load_warn_as(GIMG_Diagnostics * d, size_t offset,
    GIMG_Diag_Cause cause, const char * what) {
  // About the image, which is item 0 (an array entry's load restates it).
  gimg_diag_recovery(d, "bmp", 0u, GIMG_DIAG_NO_INDEX, offset, 0u, cause,
      what);
}

/** bmp_load_warn_as() for damage: a header field the format does not allow
 * or that contradicts another. */
static void bmp_load_warn(GIMG_Diagnostics * d, size_t offset,
    const char * what) {
  bmp_load_warn_as(d, offset, GIMG_DIAG_CAUSE_DAMAGE, what);
}

// ---------------------------------------------------------------------------
// Little-endian field readers
// ---------------------------------------------------------------------------

static uint16_t bmp_read_u16(const unsigned char * p) {
  return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
}

static uint32_t bmp_read_u32(const unsigned char * p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
      ((uint32_t)p[3] << 24);
}

static int32_t bmp_read_i32(const unsigned char * p) {
  uint32_t raw = bmp_read_u32(p);
  // Convert without relying on implementation-defined conversion of an
  // out-of-range unsigned value.
  return raw <= 0x7FFFFFFFu ? (int32_t)raw
                            : -(int32_t)(0xFFFFFFFFu - raw) - 1;
}

// ---------------------------------------------------------------------------
// Channel masks
// ---------------------------------------------------------------------------

/**
 * Decompose a channel mask into a shift and a maximum value.
 *
 * A mask must be a single contiguous run of set bits; anything else is a file
 * we cannot interpret unambiguously.  An all-zero mask is accepted only for
 * alpha, where it means "no alpha channel", and the caller checks that.
 */
static bool bmp_mask_decompose(
    uint32_t mask, gimg_bmp_channel_mask_t * out) {
  out->mask = mask;
  out->shift = 0;
  out->max = 0;
  if (!mask) {
    return true;
  }

  unsigned int shift = 0;
  while (((mask >> shift) & 1u) == 0u) {
    shift++;
  }
  uint32_t shifted = mask >> shift;
  // Contiguity: shifted must be 2^n - 1.
  if ((shifted & (shifted + 1u)) != 0u) {
    return false;
  }
  out->shift = shift;
  out->max = (unsigned int)shifted;
  return true;
}

/** Install the masks implied by an uncompressed BI_RGB image. */
static bool bmp_default_masks(gimg_bmp_header_t * h) {
  switch (h->bit_count) {
    case 16:
      // BI_RGB at 16bpp is 5-5-5 with the top bit unused.  5-6-5 files must
      // declare BI_BITFIELDS; treating every 16bpp file as 5-6-5 shifts the
      // green and red channels and is a frequent source of wrong colors.
      return bmp_mask_decompose(0x00007C00u, &h->red) &&
          bmp_mask_decompose(0x000003E0u, &h->green) &&
          bmp_mask_decompose(0x0000001Fu, &h->blue) &&
          bmp_mask_decompose(0u, &h->alpha);
    case 24:
      return bmp_mask_decompose(0x00FF0000u, &h->red) &&
          bmp_mask_decompose(0x0000FF00u, &h->green) &&
          bmp_mask_decompose(0x000000FFu, &h->blue) &&
          bmp_mask_decompose(0u, &h->alpha);
    case 32:
      // The high byte is officially unused in BI_RGB.  It is recorded as a
      // candidate alpha mask; decode decides whether to honor it based on
      // whether any pixel actually sets it.
      return bmp_mask_decompose(0x00FF0000u, &h->red) &&
          bmp_mask_decompose(0x0000FF00u, &h->green) &&
          bmp_mask_decompose(0x000000FFu, &h->blue) &&
          bmp_mask_decompose(0xFF000000u, &h->alpha);
    default:
      return false;
  }
}

// ---------------------------------------------------------------------------
// Row stride
// ---------------------------------------------------------------------------

GIMG_NODISCARD GIMG_Result gimg_bmp_row_stride(
    uint32_t width, uint16_t bit_count, size_t * out_stride) {
  if (!out_stride) {
    return GIMG_ERR_INTERNAL;
  }
  // (width * bpp + 31) / 32 * 4, in size_t so wide images cannot wrap.
  size_t bits;
  if (!gcu_safe_mul_size((size_t)width, (size_t)bit_count, &bits)) {
    return GIMG_ERR_LIMIT;
  }
  size_t padded;
  if (!gcu_safe_add_size(bits, 31u, &padded)) {
    return GIMG_ERR_LIMIT;
  }
  size_t stride;
  if (!gcu_safe_mul_size(padded / 32u, 4u, &stride)) {
    return GIMG_ERR_LIMIT;
  }
  *out_stride = stride;
  return GIMG_OK;
}

// ---------------------------------------------------------------------------
// DIB header
// ---------------------------------------------------------------------------

/** True for a DIB header size only Windows uses. */
static bool bmp_header_size_windows(uint32_t size) {
  return size == GIMG_BMP_COREHEADER_SIZE || size == GIMG_BMP_INFOHEADER_SIZE ||
      size == GIMG_BMP_V2HEADER_SIZE || size == GIMG_BMP_V3HEADER_SIZE ||
      size == GIMG_BMP_V4HEADER_SIZE || size == GIMG_BMP_V5HEADER_SIZE;
}

/**
 * True for a header size that can only be a BITMAPCOREHEADER2 (OS/2 2.x).
 *
 * OS/2 2.x allows the header to stop at any multiple of 4 from 16 to 64, with
 * every field it stops short of reading as zero.  Three of those sizes are
 * also Windows headers - 40 is BITMAPINFOHEADER, 52 and 56 are the V2 and V3
 * forms - and nothing in the file says which was meant.  They are read as
 * Windows, because that is what wrote them: bmpsuite's q/rgb32h52.bmp and
 * q/rgba32h56.bmp both carry RGB masks in the bytes where OS/2 would put
 * usRecording, and the masks are what makes them decode.  The rest of the
 * range is unambiguous.
 */
static bool bmp_header_size_os2_v2(uint32_t size) {
  return size >= GIMG_BMP_OS2V2_MIN_SIZE && size <= GIMG_BMP_OS2V2_MAX_SIZE &&
      (size % 4u) == 0u && !bmp_header_size_windows(size);
}

/** True for bit depths that have a defined pixel layout. */
static bool bmp_bit_count_known(uint16_t bit_count) {
  return bit_count == 1 || bit_count == 2 || bit_count == 4 ||
      bit_count == 8 || bit_count == 16 || bit_count == 24 ||
      bit_count == 32 || bit_count == 64;
}

/** Number of palette entries implied by a bit depth when biClrUsed is 0. */
static uint32_t bmp_default_palette_count(uint16_t bit_count) {
  return bit_count <= 8 ? (1u << bit_count) : 0u;
}

/**
 * Read the DIB header and normalize it.
 *
 * On return the stream sits immediately after the DIB header, i.e. at the
 * start of the palette when there is one.
 */
GIMG_NODISCARD static GIMG_Result bmp_read_dib_header(GIMG_Stream * stream,
    GIMG_Diagnostics * diagnostics, gimg_bmp_header_t * out) {
  unsigned char size_bytes[4];
  GIMG_Result r = gimg_stream_read_exact(stream, size_bytes, 4);
  if (r != GIMG_OK) {
    bmp_load_diag(diagnostics, GIMG_BMP_FILE_HEADER_SIZE,
        "truncated before DIB header size");
    return r;
  }

  uint32_t header_size = bmp_read_u32(size_bytes);
  bool os2_v2 = bmp_header_size_os2_v2(header_size);
  if (!os2_v2 && !bmp_header_size_windows(header_size)) {
    bmp_load_diag(diagnostics, GIMG_BMP_FILE_HEADER_SIZE,
        "unrecognized DIB header size");
    return GIMG_ERR_UNSUPPORTED;
  }

  memset(out, 0, sizeof(*out));
  out->header_size = header_size;
  out->os2_v2 = os2_v2;

  // Everything after the 4-byte size field.
  unsigned char body[GIMG_BMP_V5HEADER_SIZE];
  memset(body, 0, sizeof(body));
  size_t body_size = (size_t)header_size - 4u;
  r = gimg_stream_read_exact(stream, body, body_size);
  if (r != GIMG_OK) {
    bmp_load_diag(
        diagnostics, GIMG_BMP_FILE_HEADER_SIZE, "truncated DIB header");
    return r;
  }

  uint32_t clr_used = 0;
  uint32_t raw_compression = GIMG_BMP_BI_RGB;
  int64_t signed_height = 0;

  if (header_size == GIMG_BMP_COREHEADER_SIZE) {
    // BITMAPCOREHEADER: 16-bit dimensions, always bottom-up, never compressed.
    out->width = bmp_read_u16(body + 0);
    signed_height = (int64_t)bmp_read_u16(body + 2);
    out->bit_count = bmp_read_u16(body + 6);
  }
  else {
    // A BITMAPCOREHEADER2 and a BITMAPINFOHEADER agree byte for byte over
    // their first 40, so the same reads serve both.  What an OS/2 header
    // stops short of is zero, which body was cleared to - and zero is the
    // right answer for every one of these fields: no compression, no stated
    // resolution, and a palette of the depth's full size.
    out->width = bmp_read_u32(body + 0);
    signed_height = (int64_t)bmp_read_i32(body + 4);
    out->bit_count = bmp_read_u16(body + 10);
    raw_compression = bmp_read_u32(body + 12);
    out->size_image = bmp_read_u32(body + 16);
    // biXPelsPerMeter and biYPelsPerMeter.  Stored signed, but a negative
    // resolution is meaningless, so anything with the top bit set is read as
    // "not stated" rather than as an enormous density.
    int32_t x_ppm = bmp_read_i32(body + 20);
    int32_t y_ppm = bmp_read_i32(body + 24);
    out->x_ppm = x_ppm > 0 ? (uint32_t)x_ppm : 0u;
    out->y_ppm = y_ppm > 0 ? (uint32_t)y_ppm : 0u;
    out->ppm_negative = x_ppm < 0 || y_ppm < 0;
    // A BITMAPCOREHEADER2 may stop anywhere from 16 bytes, and one that
    // stops before biYPelsPerMeter (offset 28 of the header) cannot state a
    // resolution at all: what it holds of biXPelsPerMeter is half of one
    // the format gave no room to finish, not a file stating one axis.
    if (header_size < 32u) {
      out->x_ppm = 0u;
      out->y_ppm = 0u;
      out->ppm_negative = false;
    }
    clr_used = bmp_read_u32(body + 28);
  }

  if (signed_height < 0) {
    out->top_down = true;
    signed_height = -signed_height;
  }
  // The cast cannot lose anything and needs no guard.  biHeight is read as a
  // 16-bit unsigned in a core header and a 32-bit signed in every other, so
  // the largest magnitude any header can state is 2^31 - half of what a
  // uint32_t holds.  There used to be a check for UINT32_MAX here, which no
  // file could reach and which therefore read as a defence that was not one.
  out->height = (uint32_t)signed_height;

  if (out->width == 0 || out->height == 0) {
    bmp_load_diag(
        diagnostics, GIMG_BMP_FILE_HEADER_SIZE, "zero width or height");
    return GIMG_ERR_CORRUPT;
  }
  // A width above INT32_MAX came from a negative biWidth, which is not legal.
  if (out->width > (uint32_t)INT32_MAX) {
    bmp_load_diag(diagnostics, GIMG_BMP_FILE_HEADER_SIZE, "negative width");
    return GIMG_ERR_CORRUPT;
  }
  // Resolve the compression number against the vocabulary of the header that
  // carried it, then check it against the bit depth.  0, 1 and 2 mean the
  // same thing to both; 3 and 4 do not.
  bool alpha_bitfields = false;
  if (os2_v2) {
    switch (raw_compression) {
      case GIMG_BMP_BI_RGB:
        out->compression = GIMG_BMP_COMP_RGB;
        break;
      case GIMG_BMP_BI_RLE8:
        out->compression = GIMG_BMP_COMP_RLE8;
        break;
      case GIMG_BMP_BI_RLE4:
        out->compression = GIMG_BMP_COMP_RLE4;
        break;
      case GIMG_BMP_OS2_RLE24:
        out->compression = GIMG_BMP_COMP_RLE24;
        break;
      case GIMG_BMP_OS2_HUFFMAN1D:
        out->compression = GIMG_BMP_COMP_HUFFMAN1D;
        break;
      default:
        bmp_load_diag(diagnostics, GIMG_BMP_FILE_HEADER_SIZE,
            "unsupported compression method");
        return GIMG_ERR_UNSUPPORTED;
    }
  }
  else {
    switch (raw_compression) {
      case GIMG_BMP_BI_RGB:
        out->compression = GIMG_BMP_COMP_RGB;
        break;
      case GIMG_BMP_BI_RLE8:
        out->compression = GIMG_BMP_COMP_RLE8;
        break;
      case GIMG_BMP_BI_RLE4:
        out->compression = GIMG_BMP_COMP_RLE4;
        break;
      case GIMG_BMP_BI_BITFIELDS:
        out->compression = GIMG_BMP_COMP_BITFIELDS;
        break;
      case GIMG_BMP_BI_ALPHABITFIELDS:
        out->compression = GIMG_BMP_COMP_BITFIELDS;
        alpha_bitfields = true;
        break;
      case GIMG_BMP_BI_JPEG:
        out->compression = GIMG_BMP_COMP_JPEG;
        break;
      case GIMG_BMP_BI_PNG:
        out->compression = GIMG_BMP_COMP_PNG;
        break;
      default:
        bmp_load_diag(diagnostics, GIMG_BMP_FILE_HEADER_SIZE,
            "unsupported compression method");
        return GIMG_ERR_UNSUPPORTED;
    }
  }

  switch (out->compression) {
    case GIMG_BMP_COMP_RGB:
      break;
    case GIMG_BMP_COMP_RLE8:
      if (out->bit_count != 8) {
        bmp_load_diag(diagnostics, GIMG_BMP_FILE_HEADER_SIZE,
            "RLE8 requires 8 bits per pixel");
        return GIMG_ERR_CORRUPT;
      }
      break;
    case GIMG_BMP_COMP_RLE4:
      if (out->bit_count != 4) {
        bmp_load_diag(diagnostics, GIMG_BMP_FILE_HEADER_SIZE,
            "RLE4 requires 4 bits per pixel");
        return GIMG_ERR_CORRUPT;
      }
      break;
    case GIMG_BMP_COMP_HUFFMAN1D:
      if (out->bit_count != 1) {
        bmp_load_diag(diagnostics, GIMG_BMP_FILE_HEADER_SIZE,
            "Huffman 1D requires 1 bit per pixel");
        return GIMG_ERR_CORRUPT;
      }
      break;
    case GIMG_BMP_COMP_RLE24:
      if (out->bit_count != 24) {
        bmp_load_diag(diagnostics, GIMG_BMP_FILE_HEADER_SIZE,
            "RLE24 requires 24 bits per pixel");
        return GIMG_ERR_CORRUPT;
      }
      break;
    case GIMG_BMP_COMP_BITFIELDS:
      if (out->bit_count != 16 && out->bit_count != 32) {
        bmp_load_diag(diagnostics, GIMG_BMP_FILE_HEADER_SIZE,
            "bitfields require 16 or 32 bits per pixel");
        return GIMG_ERR_CORRUPT;
      }
      break;
    case GIMG_BMP_COMP_JPEG:
    case GIMG_BMP_COMP_PNG:
      // The embedded stream carries its own depth and its own everything
      // else.  biBitCount describes the image the BMP wrapper stands in for,
      // and is not a constraint on what is inside - a conformant BI_PNG file
      // may leave it at zero - so it is not checked for these.
      break;
  }

  // 64 bits per pixel is a fixed BGRA layout of s2.13 samples.  No mask can
  // describe a sample that is not an integer, so BI_BITFIELDS at 64 is not a
  // thing, and neither is any RLE: the encodings all index bytes.
  //
  // An embedded stream is exempt, because for those biBitCount describes the
  // image the wrapper stands in for and constrains nothing - the same reason
  // the switch above does not check it, and the reason a BI_PNG file is
  // accepted with biBitCount 0.  Refusing one at 64 while accepting it at 0
  // read the field as meaningful in the one place this codec says it is not.
  //
  // Every compression this rule is actually about refuses 64 in its own arm
  // above, so nothing reaches here; -Wswitch on that switch is what keeps
  // that true when a compression method is added.
  if (out->bit_count == 64 && out->compression != GIMG_BMP_COMP_RGB &&
      !gimg_bmp_is_embedded(out->compression)) {
    bmp_load_diag(diagnostics, GIMG_BMP_FILE_HEADER_SIZE,
        "64 bits per pixel is only defined for BI_RGB");
    return GIMG_ERR_CORRUPT;
  }

  if (!gimg_bmp_is_embedded(out->compression) &&
      !bmp_bit_count_known(out->bit_count)) {
    bmp_load_diag(
        diagnostics, GIMG_BMP_FILE_HEADER_SIZE, "unsupported bit depth");
    return GIMG_ERR_UNSUPPORTED;
  }

  // A negative biHeight means top-down rows, and the format does not allow it
  // together with either RLE encoding: an RLE stream is a sequence of row
  // instructions whose "end of line" walks in one direction only, so a
  // top-down RLE bitmap does not say which way it walks.  Windows refuses
  // such a file and so do GdkPixbuf and netpbm.  Decoding one bottom-up, as
  // this codec used to, produced a silently upside-down image.
  if (out->top_down && gimg_bmp_is_rle(out->compression)) {
    bmp_load_diag(diagnostics, GIMG_BMP_FILE_HEADER_SIZE,
        "RLE cannot be combined with top-down rows");
    return GIMG_ERR_CORRUPT;
  }

  // Channel masks.  V2 and later carry them inline; a plain BITMAPINFOHEADER
  // with BI_BITFIELDS stores them in the three 32-bit words that follow the
  // header, which is where the palette would otherwise begin.
  bool masks_from_header = header_size >= GIMG_BMP_V2HEADER_SIZE;
  bool wants_masks = out->compression == GIMG_BMP_COMP_BITFIELDS;

  if (wants_masks) {
    uint32_t r_mask, g_mask, b_mask, a_mask = 0;
    if (masks_from_header) {
      r_mask = bmp_read_u32(body + 36);
      g_mask = bmp_read_u32(body + 40);
      b_mask = bmp_read_u32(body + 44);
      if (header_size >= GIMG_BMP_V3HEADER_SIZE) {
        a_mask = bmp_read_u32(body + 48);
      }
    }
    else {
      unsigned char mask_bytes[16];
      size_t mask_size = alpha_bitfields ? 16u : 12u;
      r = gimg_stream_read_exact(stream, mask_bytes, mask_size);
      if (r != GIMG_OK) {
        bmp_load_diag(diagnostics, (size_t)header_size,
            "truncated before bitfield masks");
        return r;
      }
      r_mask = bmp_read_u32(mask_bytes + 0);
      g_mask = bmp_read_u32(mask_bytes + 4);
      b_mask = bmp_read_u32(mask_bytes + 8);
      if (mask_size == 16u) {
        a_mask = bmp_read_u32(mask_bytes + 12);
      }
    }

    if (!r_mask || !g_mask || !b_mask) {
      bmp_load_diag(
          diagnostics, (size_t)header_size, "empty color channel mask");
      return GIMG_ERR_CORRUPT;
    }
    if (!bmp_mask_decompose(r_mask, &out->red) ||
        !bmp_mask_decompose(g_mask, &out->green) ||
        !bmp_mask_decompose(b_mask, &out->blue) ||
        !bmp_mask_decompose(a_mask, &out->alpha)) {
      bmp_load_diag(
          diagnostics, (size_t)header_size, "non-contiguous channel mask");
      return GIMG_ERR_CORRUPT;
    }
    out->has_masks = true;
  }
  else if (out->bit_count == 64) {
    // 64bpp has a fixed BGRA layout of s2.13 samples.  A channel mask states
    // which bits of an integer pixel a channel occupies, which is not a
    // question that can be asked of a fixed-point sample, so no masks are
    // installed and the decoder reads the layout directly.
    out->has_masks = false;
  }
  else if (out->bit_count >= 16 && !gimg_bmp_is_embedded(out->compression)) {
    // An embedded stream carries its own pixel format; the wrapper's
    // biBitCount is not a constraint on it.
    if (!bmp_default_masks(out)) {
      return GIMG_ERR_INTERNAL;
    }
    out->has_masks = true;
  }

  // BITMAPV4HEADER and BITMAPV5HEADER color fields.  They are interpreted in
  // bmp_color.c; here they are only read out of the bytes.  An OS/2 header of
  // the same length holds something else entirely at these offsets, so it is
  // excluded.
  if (!os2_v2 && header_size >= GIMG_BMP_V4HEADER_SIZE) {
    out->cs_type = bmp_read_u32(body + 52);
    for (unsigned int i = 0; i < 9; i++) {
      out->endpoints[i] = bmp_read_i32(body + 56 + (i * 4u));
    }
    out->gamma[0] = bmp_read_u32(body + 92);
    out->gamma[1] = bmp_read_u32(body + 96);
    out->gamma[2] = bmp_read_u32(body + 100);
  }
  if (!os2_v2 && header_size >= GIMG_BMP_V5HEADER_SIZE) {
    out->intent = bmp_read_u32(body + 104);
    out->profile_offset = bmp_read_u32(body + 108);
    out->profile_size = bmp_read_u32(body + 112);
  }

  out->clr_used = clr_used;

  // Palette entry count.  biClrUsed of 0 means "the maximum for this depth".
  // An embedded stream has no palette of the wrapper's own.
  if (out->bit_count <= 8 && !gimg_bmp_is_embedded(out->compression)) {
    uint32_t maximum = bmp_default_palette_count(out->bit_count);
    out->palette_count = clr_used ? clr_used : maximum;
    if (out->palette_count > maximum) {
      // More entries than the indices can address.  Clamp rather than reject:
      // such files are common and the extra entries are simply unreachable.
      out->palette_count = maximum;
    }
  }

  return GIMG_OK;
}

// ---------------------------------------------------------------------------
// Palette
// ---------------------------------------------------------------------------

/**
 * Read the palette that follows the DIB header.
 *
 * Entries are 4 bytes in BITMAPINFOHEADER and later, 3 bytes in
 * BITMAPCOREHEADER, and are stored blue-green-red in both.
 */
GIMG_NODISCARD static GIMG_Result bmp_read_palette(GIMG_Stream * stream,
    GIMG_Diagnostics * diagnostics, const gimg_bmp_header_t * header,
    const GIMG_Allocator * alloc, gimg_bmp_palette_entry_t ** out_palette) {
  *out_palette = NULL;
  if (!header->palette_count) {
    return GIMG_OK;
  }

  size_t entry_size =
      header->header_size == GIMG_BMP_COREHEADER_SIZE ? 3u : 4u;

  gimg_bmp_palette_entry_t * palette =
      (gimg_bmp_palette_entry_t *)gimg_calloc(alloc, header->palette_count,
          sizeof(gimg_bmp_palette_entry_t));
  if (!palette) {
    return GIMG_ERR_OOM;
  }

  for (uint32_t i = 0; i < header->palette_count; i++) {
    unsigned char entry[4];
    GIMG_Result r = gimg_stream_read_exact(stream, entry, entry_size);
    if (r != GIMG_OK) {
      gimg_free(alloc, palette);
      bmp_load_diag(diagnostics, gimg_stream_tell(stream), "truncated palette");
      return r;
    }
    palette[i].b = entry[0];
    palette[i].g = entry[1];
    palette[i].r = entry[2];
  }

  *out_palette = palette;
  return GIMG_OK;
}

// ---------------------------------------------------------------------------
// Pixel data
// ---------------------------------------------------------------------------

/**
 * Load the JPEG or PNG that is the "pixel data" of a BI_JPEG or BI_PNG file.
 *
 * The codec is chosen by name rather than by probing the bytes.  Probing would
 * let a BI_PNG wrapper hold another BMP, which could hold another, and the
 * nesting has no bound this side of the stack: the format says the payload is
 * a JPEG or a PNG, so that is what it is asked to be.  Neither of those can
 * hold a BMP in turn, so the depth is one.
 *
 * The caller's load options go down unchanged, so `GIMG_Limits` applies to
 * what is inside exactly as it would to a file that arrived on its own.
 */
GIMG_NODISCARD static GIMG_Result bmp_load_embedded(GIMG_Diagnostics * diagnostics,
    const gimg_bmp_header_t * header, const unsigned char * bytes,
    size_t size, const GIMG_Load_Options * options, GIMG_Doc ** out_doc) {
  *out_doc = NULL;
  const char * name =
      header->compression == GIMG_BMP_COMP_JPEG ? "jpeg" : "png";

  GIMG_Codec * inner = gimg_codec_by_name(name);
  if (!inner || !inner->load_cb) {
    bmp_load_diag(diagnostics, 0u, "no codec for the embedded stream");
    return GIMG_ERR_UNSUPPORTED;
  }

  // On the inner codec's allocator, as everything its load takes is.
  GIMG_Stream * stream = NULL;
  GIMG_Result r = gimg_stream_create_memory_with_allocator(
      inner->allocator, bytes, size, &stream);
  if (r != GIMG_OK) {
    return r;
  }

  GIMG_Doc * doc = NULL;
  r = inner->load_cb(inner, stream, options, diagnostics, &doc);
  gimg_stream_destroy(stream);
  if (r != GIMG_OK) {
    if (doc) {
      gimg_doc_destroy(doc);
    }
    bmp_load_diag(diagnostics, 0u, "the embedded stream did not load");
    return r;
  }
  if (!doc || gimg_doc_item_count(doc) == 0) {
    if (doc) {
      gimg_doc_destroy(doc);
    }
    bmp_load_diag(diagnostics, 0u, "the embedded stream held no image");
    return GIMG_ERR_CORRUPT;
  }

  *out_doc = doc;
  return GIMG_OK;
}

/**
 * Read the pixel data starting at `data_offset`.
 *
 * For uncompressed images the exact size is known from the stride and height,
 * and a short file is an error.  For the RLE formats the encoded length is not
 * predictable, so everything from the offset to the end of the stream is
 * taken and the decoder stops at the end-of-bitmap marker.
 */
GIMG_NODISCARD static GIMG_Result bmp_read_pixels(GIMG_Stream * stream,
    GIMG_Diagnostics * diagnostics, const gimg_bmp_header_t * header,
    uint32_t data_offset, uint32_t min_offset, const GIMG_Limits * limits,
    const GIMG_Allocator * alloc, unsigned char ** out_pixels,
    size_t * out_size) {
  *out_pixels = NULL;
  *out_size = 0;

  size_t stream_size = gimg_stream_size(stream);
  const bool sized = stream_size != GIMG_STREAM_SIZE_UNKNOWN;
  // A BMP file's bfOffBits is at least the 14-byte file header. A bare DIB
  // (ICO payload) has no file header, so min_offset is 0 and the pixels can
  // start immediately after a short DIB header and palette.
  if (data_offset < min_offset ||
      (sized && (size_t)data_offset > stream_size)) {
    bmp_load_diag(diagnostics, (size_t)data_offset,
        "pixel data offset outside the file");
    return GIMG_ERR_CORRUPT;
  }

  bool variable_length =
      gimg_bmp_is_rle(header->compression) ||
      header->compression == GIMG_BMP_COMP_HUFFMAN1D ||
      gimg_bmp_is_embedded(header->compression);

  size_t needed;
  if (variable_length) {
    if (!sized) {
      // Neither an RLE stream nor an embedded JPEG or PNG has a length that
      // can be predicted from the header, so both are taken from bfOffBits to
      // the end of the file - which needs a stream that knows where that is.
      bmp_load_diag(diagnostics, (size_t)data_offset,
          "this compression requires a sized stream");
      return GIMG_ERR_UNSUPPORTED;
    }
    needed = stream_size - (size_t)data_offset;
    // biSizeImage states the length when it is believable.  It is
    // attacker-controlled and often zero, so it may only ever shorten what is
    // taken, never extend it past the end of the file.
    if (gimg_bmp_is_embedded(header->compression) && header->size_image &&
        (size_t)header->size_image < needed) {
      needed = (size_t)header->size_image;
    }
  }
  else {
    size_t stride;
    GIMG_Result r =
        gimg_bmp_row_stride(header->width, header->bit_count, &stride);
    if (r != GIMG_OK) {
      return r;
    }
    // At 64 bits, and held against the file before against the address
    // space: with a 32-bit size_t a header naming more pixels than that space
    // was refused as an overflow (LIMIT) before the check below could say the
    // file does not hold them (CORRUPT), so one file got two answers.
    uint64_t needed64 = 0;
    if (!gcu_safe_mul_u64(
            (uint64_t)stride, (uint64_t)header->height, &needed64)) {
      bmp_load_diag(
          diagnostics, (size_t)data_offset, "pixel data size overflows");
      return GIMG_ERR_LIMIT;
    }
    if (sized && needed64 > (uint64_t)(stream_size - (size_t)data_offset)) {
      bmp_load_diag(diagnostics, (size_t)data_offset,
          "the header names more pixel data than the file holds");
      return GIMG_ERR_CORRUPT;
    }
    if (needed64 > (uint64_t)SIZE_MAX) {
      bmp_load_diag(
          diagnostics, (size_t)data_offset, "pixel data size overflows");
      return GIMG_ERR_LIMIT;
    }
    needed = (size_t)needed64;
  }

  // A header names a size, so a file of a hundred bytes can name gigabytes.
  // When the stream knows how long it is, that settles the question before
  // anything is committed: the read below would fail anyway, but only after
  // allocating what the header asked for.  Valgrind caught this as an 8.6 GB
  // allocation from a 118-byte file - the shape of a denial of service, and
  // one that needs no limit set to defend against, because the file itself
  // says it is lying.
  if (sized && needed > stream_size - (size_t)data_offset) {
    bmp_load_diag(diagnostics, (size_t)data_offset,
        "the header names more pixel data than the file holds");
    return GIMG_ERR_CORRUPT;
  }
  if (limits && limits->max_memory && needed > limits->max_memory) {
    bmp_load_diag(diagnostics, (size_t)data_offset, "increase max_memory");
    return GIMG_ERR_LIMIT;
  }
  if (!needed) {
    bmp_load_diag(diagnostics, (size_t)data_offset, "no pixel data");
    return GIMG_ERR_CORRUPT;
  }

  GIMG_Result r = gimg_stream_seek(stream, (size_t)data_offset);
  if (r != GIMG_OK) {
    bmp_load_diag(
        diagnostics, (size_t)data_offset,
        "a BMP needs a stream that can seek: its pixel data is found by the "
        "offset in the file header");
    return r;
  }

  unsigned char * pixels = (unsigned char *)gimg_malloc(alloc, needed);
  if (!pixels) {
    return GIMG_ERR_OOM;
  }

  r = gimg_stream_read_exact(stream, pixels, needed);
  if (r != GIMG_OK) {
    gimg_free(alloc, pixels);
    bmp_load_diag(diagnostics, (size_t)data_offset, "truncated pixel data");
    return r;
  }

  *out_pixels = pixels;
  *out_size = needed;
  return GIMG_OK;
}

// ---------------------------------------------------------------------------
// Entry points
// ---------------------------------------------------------------------------

void gimg_bmp_free_doc_state(GIMG_Codec * codec, void * codec_private) {
  (void)codec;
  gimg_bmp_doc_state_t * state = (gimg_bmp_doc_state_t *)codec_private;
  if (!state) {
    return;
  }
  const GIMG_Allocator * alloc = gimg_alloc_or_default(state->allocator);
  if (state->embedded) {
    gimg_doc_destroy(state->embedded);
  }
  for (size_t i = 0; i < state->array_count; i++) {
    if (state->array_entries[i]) {
      gimg_doc_destroy(state->array_entries[i]);
    }
  }
  gimg_free(alloc, state->array_entries);
  gimg_free(alloc, state->icc);
  gimg_free(alloc, state->icc_linked_path);
  gimg_free(alloc, state->palette);
  gimg_free(alloc, state->pixels);
  gimg_free(alloc, state);
}

/** Largest number of entries a bitmap array may hold.
 *
 * The chain is a linked list inside attacker-controlled data.  Offsets are
 * required to increase below, which already makes a cycle impossible, but a
 * file can still name a great many tiny entries; this bounds the work and the
 * allocation that follows from one header.  OS/2 wrote a handful - one per
 * display type - so any real file is far under this.
 */
#define GIMG_BMP_ARRAY_MAX_ENTRIES 64u

/**
 * Load an OS/2 'BA' bitmap array: a chain of headers, each introducing an
 * ordinary bitmap.
 *
 * The entries are alternative renderings of one picture for different display
 * devices, not pages of different pictures, so they become the document's
 * items and choosing between them is left to the caller.  Each entry is loaded
 * by re-entering this codec on a stream over its bytes, which is the same
 * mechanism a BI_JPEG or BI_PNG wrapper already uses: an entry is a whole BMP,
 * and there is no reason to parse one a second way.
 */
GIMG_NODISCARD static GIMG_Result bmp_load_array(GIMG_Codec * codec, GIMG_Stream * stream,
    const GIMG_Load_Options * options, GIMG_Diagnostics * diagnostics,
    const GIMG_Allocator * alloc, GIMG_Doc *** out_entries,
    size_t * out_count) {
  *out_entries = NULL;
  *out_count = 0;

  size_t size = gimg_stream_size(stream);
  if (size == GIMG_STREAM_SIZE_UNKNOWN) {
    // The chain is walked by absolute offset, so it needs a stream that knows
    // where its end is - the same requirement RLE has, for the same reason.
    bmp_load_diag(diagnostics, 0u, "a bitmap array requires a sized stream");
    return GIMG_ERR_UNSUPPORTED;
  }

  unsigned char * file = (unsigned char *)gimg_malloc(alloc, size);
  if (!file) {
    return GIMG_ERR_OOM;
  }
  GIMG_Result r = gimg_stream_seek(stream, 0u);
  if (r == GIMG_OK) {
    r = gimg_stream_read_exact(stream, file, size);
  }
  if (r != GIMG_OK) {
    gimg_free(alloc, file);
    return r;
  }

  // First pass: walk the chain and record where each entry starts, refusing a
  // chain that does not move forward.  An offNext that pointed backwards or at
  // itself would loop here forever.
  uint32_t starts[GIMG_BMP_ARRAY_MAX_ENTRIES];
  size_t count = 0;
  uint32_t at = 0;
  while (count < GIMG_BMP_ARRAY_MAX_ENTRIES) {
    if ((size_t)at > size || size - (size_t)at < GIMG_BMP_ARRAY_HEADER_SIZE) {
      gimg_free(alloc, file);
      bmp_load_diag(diagnostics, (size_t)at, "bitmap array header past the end");
      return GIMG_ERR_CORRUPT;
    }
    if (file[at] != gimg_bmp_array_signature[0] ||
        file[at + 1] != gimg_bmp_array_signature[1]) {
      gimg_free(alloc, file);
      bmp_load_diag(diagnostics, (size_t)at, "bitmap array entry lacks 'BA'");
      return GIMG_ERR_CORRUPT;
    }
    starts[count++] = at;
    uint32_t next = bmp_read_u32(file + at + 6);
    if (!next) {
      break;
    }
    if (next <= at) {
      gimg_free(alloc, file);
      bmp_load_diag(diagnostics, (size_t)at, "bitmap array chain does not advance");
      return GIMG_ERR_CORRUPT;
    }
    at = next;
  }

  GIMG_Doc ** entries =
      (GIMG_Doc **)gimg_malloc(alloc, count * sizeof(GIMG_Doc *));
  if (!entries) {
    gimg_free(alloc, file);
    return GIMG_ERR_OOM;
  }
  for (size_t i = 0; i < count; i++) {
    entries[i] = NULL;
  }

  for (size_t i = 0; i < count; i++) {
    // An entry runs from just past its own header to the start of the next
    // one, or to the end of the file for the last.
    size_t begin = (size_t)starts[i] + GIMG_BMP_ARRAY_HEADER_SIZE;
    size_t end = (i + 1 < count) ? (size_t)starts[i + 1] : size;
    if (begin >= end) {
      r = GIMG_ERR_CORRUPT;
      bmp_load_diag(diagnostics, begin, "bitmap array entry is empty");
      break;
    }
    // The stream spans the file from its start, not from the entry, because an
    // entry's bfOffBits counts from the beginning of the container: in
    // bmpsuite's x/ba-bm.bmp it is 808, which is the 14-byte array header plus
    // the entry's own 14-byte file header, 12-byte core header and 768-byte
    // palette.  Handing the entry its own bytes alone would put every pixel
    // offset 14 bytes past where it belongs.  It is cut off at the next entry
    // so that one entry's pixel data cannot run into the next one's.
    // An array holds bitmaps, not arrays.  OS/2 never nested them, and
    // nothing can be done with a nested one that a flat list cannot express -
    // but gimg_bmp_load() dispatches on the magic, so an entry beginning 'BA'
    // would come straight back here.  A file can nest that to any depth, and
    // each level is another frame on the stack: found by the GIF fuzz harness,
    // which reached it through the shared magic probe, as a stack overflow
    // rather than as any error this library can return.
    if (begin + GIMG_BMP_SIGNATURE_LEN <= end &&
        file[begin] == gimg_bmp_array_signature[0] &&
        file[begin + 1] == gimg_bmp_array_signature[1]) {
      r = GIMG_ERR_CORRUPT;
      bmp_load_diag(diagnostics, begin, "bitmap array entry is another array");
      break;
    }

    GIMG_Stream * sub = NULL;
    r = gimg_stream_create_memory_with_allocator(
        codec->allocator, file, end, &sub);
    if (r != GIMG_OK) {
      break;
    }
    r = gimg_stream_seek(sub, begin);
    const size_t mark = diagnostics ? diagnostics->count : 0u;
    if (r == GIMG_OK) {
      r = gimg_bmp_load(codec, sub, options, diagnostics, &entries[i]);
    }
    // The entry's stream spans the file from its start, so the offsets are
    // already the file's; the item is this entry.
    gimg_diag_rebase(diagnostics, mark, 0u, (uint32_t)i);
    gimg_stream_destroy(sub);
    if (r != GIMG_OK) {
      bmp_load_diag(diagnostics, begin, "a bitmap array entry did not load");
      break;
    }
  }

  gimg_free(alloc, file);
  if (r != GIMG_OK) {
    for (size_t i = 0; i < count; i++) {
      if (entries[i]) {
        gimg_doc_destroy(entries[i]);
      }
    }
    gimg_free(alloc, entries);
    return r;
  }

  *out_entries = entries;
  *out_count = count;
  return GIMG_OK;
}

GIMG_NODISCARD static GIMG_Result bmp_load_dib_core(GIMG_Codec * codec, GIMG_Stream * stream,
    uint32_t height_override, uint32_t data_offset, uint32_t min_offset,
    const GIMG_Load_Options * options, GIMG_Diagnostics * diagnostics,
    GIMG_Doc ** out_doc);

GIMG_NODISCARD GIMG_Result gimg_bmp_load(GIMG_Codec * codec, GIMG_Stream * stream,
    const GIMG_Load_Options * options, GIMG_Diagnostics * diagnostics,
    GIMG_Doc ** out_doc) {
  if (!codec || !stream || !out_doc) {
    return GIMG_ERR_INTERNAL;
  }
  *out_doc = NULL;

  const GIMG_Allocator * alloc = gimg_alloc_or_default(codec->allocator);

  // An OS/2 bitmap array holds bitmaps rather than being one, so it is settled
  // before the file header is read: what follows a 'BA' is another header, not
  // a DIB.
  unsigned char magic[GIMG_BMP_SIGNATURE_LEN];
  size_t peeked = 0;
  GIMG_Result r = gimg_stream_peek(stream, magic, sizeof(magic), &peeked);
  if (r != GIMG_OK) {
    return r;
  }
  if (peeked >= sizeof(magic) && magic[0] == gimg_bmp_array_signature[0] &&
      magic[1] == gimg_bmp_array_signature[1]) {
    GIMG_Doc ** entries = NULL;
    size_t count = 0;
    r = bmp_load_array(
        codec, stream, options, diagnostics, alloc, &entries, &count);
    if (r != GIMG_OK) {
      return r;
    }
    gimg_bmp_doc_state_t * state = (gimg_bmp_doc_state_t *)gimg_calloc(
        alloc, 1u, sizeof(gimg_bmp_doc_state_t));
    if (!state) {
      for (size_t i = 0; i < count; i++) {
        gimg_doc_destroy(entries[i]);
      }
      gimg_free(alloc, entries);
      return GIMG_ERR_OOM;
    }
    state->allocator = alloc;
    state->array_entries = entries;
    state->array_count = count;

    GIMG_Doc * doc = NULL;
    r = gimg_doc_create_with_allocator(alloc, &doc);
    if (r == GIMG_OK) {
      r = gimg_doc_set_item_count(doc, count);
    }
    if (r != GIMG_OK) {
      if (doc) {
        gimg_doc_destroy(doc);
      }
      gimg_bmp_free_doc_state(codec, state);
      return r;
    }
    // An array's entries are the same picture drawn for different display
    // devices, not pages of different pictures.  Which one to use is the
    // caller's choice, which is what GIMG_ITEM_ALTERNATE says; entry 0 is the
    // one they are alternatives to.
    for (size_t i = 1; i < count && r == GIMG_OK; i++) {
      r = gimg_own_call(
          gimg_item_set_role(gimg_doc_item(doc, i), GIMG_ITEM_ALTERNATE, 0u));
    }
    if (r != GIMG_OK) {
      gimg_doc_destroy(doc);
      gimg_bmp_free_doc_state(codec, state);
      return r;
    }
    doc->loaded_by_codec = codec;
    doc->codec_private = state;
    *out_doc = doc;
    return GIMG_OK;
  }

  r = gimg_bmp_verify_signature(stream);
  if (r != GIMG_OK) {
    return r;
  }

  // Remainder of the file header: size, two reserved words, data offset.
  unsigned char file_rest[GIMG_BMP_FILE_HEADER_SIZE - GIMG_BMP_SIGNATURE_LEN];
  r = gimg_stream_read_exact(stream, file_rest, sizeof(file_rest));
  if (r != GIMG_OK) {
    bmp_load_diag(diagnostics, GIMG_BMP_SIGNATURE_LEN, "truncated file header");
    return r;
  }
  uint32_t data_offset = bmp_read_u32(file_rest + 8);

  // Stream sits at the DIB header. The shared DIB core owns everything from
  // here; bfOffBits is the one field that exists only in a file header.
  return bmp_load_dib_core(codec, stream, 0u, data_offset,
      GIMG_BMP_FILE_HEADER_SIZE, options, diagnostics, out_doc);
}

/**
 * Shared DIB load: header, palette, pixels, document state.
 *
 * @param height_override Non-zero replaces biHeight for pixel layout (ICO).
 * @param data_offset Absolute pixel offset, or 0 when @a min_offset is 0 to
 *   mean "pixels follow the palette at the current stream position".
 * @param min_offset Lower bound for @a data_offset: file headers need 14,
 *   bare DIBs allow 0.
 */
GIMG_NODISCARD static GIMG_Result bmp_load_dib_core(GIMG_Codec * codec, GIMG_Stream * stream,
    uint32_t height_override, uint32_t data_offset, uint32_t min_offset,
    const GIMG_Load_Options * options, GIMG_Diagnostics * diagnostics,
    GIMG_Doc ** out_doc) {
  const GIMG_Allocator * alloc = gimg_alloc_or_default(codec->allocator);
  const GIMG_Limits * limits = options ? options->limits : NULL;

  gimg_bmp_header_t header;
  const size_t dib_at = gimg_stream_tell(stream);
  GIMG_Result r = bmp_read_dib_header(stream, diagnostics, &header);
  if (r != GIMG_OK) {
    return r;
  }
  header.dib_offset = dib_at;

  // ICO stores biHeight as twice the real height (XOR + AND). The caller
  // passes the real height so only the XOR rows are read; the AND mask is
  // left for the ICO codec.
  if (height_override != 0u) {
    header.height = height_override;
  }
  if (header.bit_count <= 8 && !gimg_bmp_is_embedded(header.compression) &&
      header.clr_used > bmp_default_palette_count(header.bit_count)) {
    // bmp_read_dib_header() clamped it: the entries past 2^bpp are in the
    // file but no index can reach them, so the palette is cut to the ones
    // that can.
    bmp_load_warn(diagnostics, dib_at,
        "biClrUsed names more palette entries than the bit depth can index; "
        "the extra entries were ignored");
  }

  // Reject images whose pixel count exceeds the caller's limit before any
  // large allocation happens.
  size_t pixel_count;
  if (!gcu_safe_mul_size(
          (size_t)header.width, (size_t)header.height, &pixel_count)) {
    bmp_load_diag(
        diagnostics, GIMG_BMP_FILE_HEADER_SIZE, "pixel count overflows");
    return GIMG_ERR_LIMIT;
  }
  if (limits && limits->max_decoded_pixels &&
      pixel_count > limits->max_decoded_pixels) {
    bmp_load_diag(diagnostics, GIMG_BMP_FILE_HEADER_SIZE,
        "increase max_decoded_pixels");
    return GIMG_ERR_LIMIT;
  }

  gimg_bmp_palette_entry_t * palette = NULL;
  r = bmp_read_palette(stream, diagnostics, &header, alloc, &palette);
  if (r != GIMG_OK) {
    return r;
  }

  // A bare DIB has no bfOffBits: pixels begin immediately after the palette.
  if (min_offset == 0u && data_offset == 0u) {
    size_t tell = gimg_stream_tell(stream);
    if (tell > UINT32_MAX) {
      gimg_free(alloc, palette);
      return GIMG_ERR_LIMIT;
    }
    data_offset = (uint32_t)tell;
    // The colour table a DIB states with biClrUsed is as long as that field
    // says, whatever the depth: above 8 bpp it is optional but still present
    // when stated (it is a hint for palette-based displays), and at or below
    // it entries past 2^bpp are unreachable but are still in the file.  A BM
    // file steps over them through bfOffBits; here nothing else can.
    // BITMAPCOREHEADER has no such field and (like the Windows readers) an
    // embedded stream's wrapper has no table of its own.
    if (header.clr_used > header.palette_count &&
        header.header_size != GIMG_BMP_COREHEADER_SIZE &&
        !gimg_bmp_is_embedded(header.compression)) {
      uint64_t skip = (uint64_t)(header.clr_used - header.palette_count) * 4u;
      if ((uint64_t)data_offset + skip > UINT32_MAX) {
        gimg_free(alloc, palette);
        bmp_load_diag(diagnostics, (size_t)data_offset,
            "colour table longer than the DIB can hold");
        return GIMG_ERR_CORRUPT;
      }
      data_offset += (uint32_t)skip;
    }
  }

  unsigned char * pixels = NULL;
  size_t pixels_size = 0;
  r = bmp_read_pixels(stream, diagnostics, &header, data_offset, min_offset,
      limits, alloc, &pixels, &pixels_size);
  if (r != GIMG_OK) {
    gimg_free(alloc, palette);
    return r;
  }

  gimg_bmp_doc_state_t * state = (gimg_bmp_doc_state_t *)gimg_calloc(
      alloc, 1, sizeof(gimg_bmp_doc_state_t));
  if (!state) {
    gimg_free(alloc, palette);
    gimg_free(alloc, pixels);
    return GIMG_ERR_OOM;
  }
  state->allocator = alloc;
  state->header = header;
  state->palette = palette;
  state->palette_count = header.palette_count;
  state->pixels = pixels;
  state->pixels_size = pixels_size;
  state->pixels_offset = (size_t)data_offset;

  // A Huffman stream is expanded here rather than at decode, into exactly the
  // packed rows an uncompressed 1-bit image would have carried.  After this
  // the state holds an ordinary 1-bit raster and every path downstream - the
  // palette lookup, the bottom-up flip, the limits - is the one that was
  // already there and already tested.
  if (header.compression == GIMG_BMP_COMP_HUFFMAN1D) {
    size_t stride;
    r = gimg_bmp_row_stride(header.width, header.bit_count, &stride);
    size_t expanded_size = 0;
    if (r == GIMG_OK &&
        !gcu_safe_mul_size(stride, (size_t)header.height, &expanded_size)) {
      r = GIMG_ERR_LIMIT;
    }
    if (r == GIMG_OK && limits && limits->max_memory &&
        expanded_size > limits->max_memory) {
      r = GIMG_ERR_LIMIT;
    }
    unsigned char * expanded = NULL;
    if (r == GIMG_OK) {
      expanded = (unsigned char *)gimg_malloc(alloc, expanded_size);
      if (!expanded) {
        r = GIMG_ERR_OOM;
      }
    }
    if (r == GIMG_OK) {
      size_t clipped_at = SIZE_MAX;
      r = gimg_bmp_huffman_expand(state->pixels, state->pixels_size,
          header.width, header.height, stride, expanded, &clipped_at);
      if (r != GIMG_OK) {
        bmp_load_diag(diagnostics, (size_t)data_offset,
            "the Huffman 1D stream could not be decoded");
      }
      else if (clipped_at != SIZE_MAX) {
        bmp_load_warn(diagnostics, (size_t)data_offset + clipped_at,
            "a Huffman 1D run overhangs its line; the pixels past the end "
            "were dropped");
      }
    }
    if (r != GIMG_OK) {
      gimg_free(alloc, expanded);
      gimg_bmp_free_doc_state(codec, state);
      return r;
    }
    gimg_free(alloc, state->pixels);
    state->pixels = expanded;
    state->pixels_size = expanded_size;
    state->header.compression = GIMG_BMP_COMP_RGB;
  }
  state->rgb32_alpha = options ? options->bmp_rgb32_alpha
                               : (uint8_t)GIMG_BMP_RGB32_ALPHA_IGNORE;

  gimg_bmp_color_from_header(&header, &state->color);
  // bV4Endpoints with a y of zero, or three on one line, are no gamut a
  // transform could use. The gamma beside them still says something, so only
  // the primaries go. They used to be kept.
  if (state->color.primaries_stated &&
      !gimg_color_primaries_usable(&state->color.gamut)) {
    bmp_load_warn(diagnostics, header.dib_offset + 60u,
        gimg_color_msg_primaries);
    state->color.primaries_stated = false;
    memset(&state->color.gamut, 0, sizeof state->color.gamut);
  }
  // bV4GammaRed and the two beside it, 16.16 fixed point, which reaches
  // 65535: a gamma outside 0.01 to 100 is no curve a transform applies, and
  // the endpoints beside it still say something. It used to be kept.
  if (state->color.transfer == GCOL_TRANSFER_GAMMA &&
      !gimg_color_gamma_usable(state->color.gamma_value)) {
    bmp_load_warn_as(diagnostics, header.dib_offset + 96u,
        GIMG_DIAG_CAUSE_UNREPRESENTABLE, gimg_color_msg_gamma);
    state->color.transfer = GCOL_TRANSFER_UNKNOWN;
    state->color.gamma_value = 0.0;
  }
  r = gimg_bmp_read_profile(stream, &header, limits, alloc, diagnostics,
      &state->icc, &state->icc_size);
  if (r != GIMG_OK) {
    gimg_bmp_free_doc_state(codec, state);
    return r;
  }
  if (state->icc) {
    state->color.icc_bytes = state->icc;
    state->color.icc_size = state->icc_size;
  }

  // PROFILE_LINKED names a file rather than carrying a profile.  The path is
  // read and never opened: opening a path that arrived inside an image is
  // acting on data, and is the shape of a directory traversal.  It is reported
  // instead, and a caller who wants the profile hands one back through
  // icc_resolver - which is the only place that knows where this image came
  // from and what it is willing to read.
  if (!state->icc) {
    r = gimg_bmp_read_linked_path(
        stream, &header, alloc, diagnostics, &state->icc_linked_path);
    if (r != GIMG_OK) {
      gimg_bmp_free_doc_state(codec, state);
      return r;
    }
  }
  if (state->icc_linked_path && options && options->icc_resolver) {
    const void * supplied = NULL;
    size_t supplied_size = 0;
    if (options->icc_resolver(options->icc_resolver_user,
            state->icc_linked_path, &supplied, &supplied_size) == GIMG_OK &&
        supplied && supplied_size) {
      // Whatever a resolver hands back is held to the ceiling an embedded
      // profile is held to.  A caller choosing to read a file is not a reason
      // to stop bounding what gets attached to a raster.
      if (gimg_metadata_verdict(limits, supplied_size) != GIMG_METADATA_KEEP ||
          (limits && limits->max_memory &&
              supplied_size > limits->max_memory)) {
        // The load goes on untagged, so this is a recovery, not a refusal.
        bmp_load_warn_as(diagnostics, 0u, GIMG_DIAG_CAUSE_LIMIT,
            "the resolved ICC profile is larger than the codec allows; the "
            "image is untagged");
      }
      else {
        void * copy = gimg_malloc(alloc, supplied_size);
        if (!copy) {
          gimg_bmp_free_doc_state(codec, state);
          return GIMG_ERR_OOM;
        }
        // Copied before the callback's memory can go anywhere: ownership was
        // never transferred, and the documented contract is that the bytes
        // need only outlive the call.
        memcpy(copy, supplied, supplied_size);
        // The bytes stand for the file the image named, and are judged as an
        // embedded profile is: what is not a usable profile is left out, and
        // the path stays reported as unresolved.
        const char * why = NULL;
        r = gimg_color_profile_check(alloc, copy, supplied_size, &why);
        if (r != GIMG_OK || why) {
          gimg_free(alloc, copy);
          if (r != GIMG_OK) {
            gimg_bmp_free_doc_state(codec, state);
            return r;
          }
          bmp_load_warn_as(diagnostics, 0u, gimg_color_msg_cause(why), why);
          copy = NULL;
        }
        if (copy) {
          state->icc = copy;
          state->icc_size = supplied_size;
          state->color.icc_bytes = state->icc;
          state->color.icc_size = state->icc_size;
          // The profile is here, so there is nothing unresolved left to
          // report.
          gimg_free(alloc, state->icc_linked_path);
          state->icc_linked_path = NULL;
        }
      }
    }
  }
  if (state->icc_linked_path) {
    state->color.icc_linked_path = state->icc_linked_path;
  }

  if (gimg_bmp_is_embedded(header.compression)) {
    const size_t mark = diagnostics ? diagnostics->count : 0u;
    r = bmp_load_embedded(diagnostics, &header, state->pixels,
        state->pixels_size, options, &state->embedded);
    // What the inner codec reported, at its place in this file.
    gimg_diag_rebase(diagnostics, mark, (size_t)data_offset, 0u);
    if (r != GIMG_OK) {
      gimg_bmp_free_doc_state(codec, state);
      return r;
    }
  }

  GIMG_Doc * doc = NULL;
  r = gimg_doc_create_with_allocator(alloc, &doc);
  if (r != GIMG_OK) {
    gimg_bmp_free_doc_state(codec, state);
    return r;
  }
  r = gimg_doc_set_item_count(doc, 1);
  if (r != GIMG_OK) {
    gimg_doc_destroy(doc);
    gimg_bmp_free_doc_state(codec, state);
    return r;
  }

  doc->loaded_by_codec = codec;
  doc->codec_private = state;

  // A BMP states its physical resolution in the header rather than in an
  // optional chunk, so there is nothing to preserve verbatim: the only way to
  // carry it is through the document's common metadata, which is where the
  // PNG and JPEG codecs put theirs.  Without this a resolution was lost the
  // moment an image became a BMP, in both directions.
  //
  // Both axes must be stated.  One alone describes a pixel's shape rather
  // than its size, which is not what dpi means.
  //
  // Zero on both is how a BMP says "no resolution", which nearly every
  // encoder writes. A negative field, or one axis without the other, states
  // something that cannot be used: each was dropped without a word until
  // 2026-11-29, and is now a recovery like the rest. Not for a DIB inside an
  // ICO entry (height_override): ICO keeps no resolution, so nothing is lost.
  const size_t ppm_at = header.dib_offset + 24u; // biXPelsPerMeter
  if (height_override == 0u && header.ppm_negative) {
    bmp_load_warn(diagnostics, ppm_at,
        "the header states a negative resolution; no resolution is "
        "reported");
  }
  else if (height_override == 0u && (header.x_ppm == 0u) != (header.y_ppm == 0u)) {
    bmp_load_warn(diagnostics, ppm_at,
        "the header states a resolution on one axis only; no resolution is "
        "reported");
  }
  if (header.x_ppm && header.y_ppm && !header.ppm_negative) {
    // The document owns the state by now, so destroying it frees both.
    GIMG_Meta_Common * meta_common = NULL;
    r = gimg_doc_ensure_meta_common(doc, &meta_common);
    if (r != GIMG_OK) {
      gimg_doc_destroy(doc);
      return r;
    }
    r = gimg_own_call(gimg_meta_common_set_dpi(meta_common,
        gimg_pixels_per_meter_to_dpi(header.x_ppm),
        gimg_pixels_per_meter_to_dpi(header.y_ppm)));
    if (r != GIMG_OK) {
      gimg_doc_destroy(doc);
      return r;
    }
  }

  *out_doc = doc;
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_bmp_load_dib(GIMG_Codec * codec, GIMG_Stream * stream,
    uint32_t height_override, const GIMG_Load_Options * options,
    GIMG_Diagnostics * diagnostics, GIMG_Doc ** out_doc) {
  if (!codec || !stream || !out_doc) {
    return GIMG_ERR_INTERNAL;
  }
  *out_doc = NULL;
  // No BITMAPFILEHEADER: pixels follow the palette at whatever offset the
  // stream has reached after the DIB header is consumed.
  return bmp_load_dib_core(
      codec, stream, height_override, 0u, 0u, options, diagnostics, out_doc);
}
