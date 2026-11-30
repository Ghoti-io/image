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
 * Orientation, pixel format conversion stub, alpha premultiply/unpremultiply.
 */

#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/bitdepth.h>
#include <ghoti.io/color/color.h>
#include <ghoti.io/image/ops.h>
#include <ghoti.io/image/raster.h>
#include <string.h>

#include "../core/alloc_internal.h"
#include "../core/color_desc_internal.h"
#include "../core/limits_guard_internal.h"
#include "../core/safe_math_internal.h"
#include "../raster/raster_internal.h"
#include "ops_internal.h"

//
// Orientation (CIPA DC-008 Table 6, the eight EXIF values). A half turn is
// done in place; the two axis mirrors, the two diagonal mirrors and the two
// quarter turns build the destination and swap it in, because four of those
// six exchange width and height.
//
// Until these were written every one of them returned GIMG_ERR_UNSUPPORTED,
// and gimg_item_decode turns that into a failed decode - so an image whose
// metadata said "rotate 90", which is what a camera writes for anything held
// upright, could not be decoded at all.
//

GIMG_NODISCARD static GIMG_Result apply_orientation_180(GIMG_Raster * raster) {
  const GIMG_Allocator * alloc = gimg_raster_allocator(raster);
  size_t stride = gimg_raster_stride_bytes(raster);
  size_t bpp = gimg_raster_bytes_per_pixel(gimg_raster_format(raster));
  size_t row_bytes = gimg_raster_width(raster) * bpp;
  unsigned char * pixels = (unsigned char *)gimg_raster_pixels(raster);
  unsigned char * row_buf = (unsigned char *)gimg_malloc(alloc, row_bytes);
  if (!row_buf) {
    return GIMG_ERR_OOM;
  }
  uint32_t height = gimg_raster_height(raster);
  uint32_t width = gimg_raster_width(raster);
  for (uint32_t y = 0; y < height / 2; y++) {
    uint32_t bot = height - 1 - y;
    memcpy(row_buf, pixels + (size_t)y * stride, row_bytes);
    memcpy(
        pixels + (size_t)y * stride, pixels + (size_t)bot * stride, row_bytes);
    memcpy(pixels + (size_t)bot * stride, row_buf, row_bytes);
  }
  for (uint32_t y = 0; y < height; y++) {
    unsigned char * row = pixels + (size_t)y * stride;
    for (uint32_t x = 0; x < width / 2; x++) {
      uint32_t right = width - 1 - x;
      for (size_t b = 0; b < bpp; b++) {
        unsigned char t = row[x * bpp + b];
        row[x * bpp + b] = row[right * bpp + b];
        row[right * bpp + b] = t;
      }
    }
  }
  gimg_free(alloc, row_buf);
  return GIMG_OK;
}

/**
 * Apply one of the orientations that mirror the image or turn it a quarter,
 * by building the destination and swapping it in (CIPA DC-008 Table 6).
 *
 * The quarter turns and the two diagonal mirrors exchange width and height, so
 * none of them can be done in place. The two axis mirrors could be, but they
 * go the same way for one piece of index arithmetic instead of several: for
 * each destination pixel, where in the source it came from.
 *
 * The raster keeps its identity - the caller's pointer stays valid - and only
 * its buffer, dimensions and stride change.
 */
GIMG_NODISCARD static GIMG_Result apply_orientation_remap(
    GIMG_Raster * raster, GIMG_Orientation orientation) {
  const GIMG_Allocator * alloc = gimg_raster_allocator(raster);
  const GIMG_Pixel_Format * fmt = gimg_raster_format(raster);
  size_t bpp = gimg_raster_bytes_per_pixel(fmt);
  if (bpp == 0) {
    return GIMG_ERR_UNSUPPORTED;
  }
  uint32_t w = gimg_raster_width(raster);
  uint32_t h = gimg_raster_height(raster);
  size_t src_stride = gimg_raster_stride_bytes(raster);
  const unsigned char * src = (const unsigned char *)gimg_raster_pixels(raster);
  if (!src) {
    return GIMG_ERR_INTERNAL;
  }

  // Whether this orientation exchanges the axes.
  bool swaps = (orientation == GIMG_ORIENTATION_TRANSPOSE ||
      orientation == GIMG_ORIENTATION_ROTATE_90_CW ||
      orientation == GIMG_ORIENTATION_TRANSVERSE ||
      orientation == GIMG_ORIENTATION_ROTATE_90_CCW);
  uint32_t dst_w = swaps ? h : w;
  uint32_t dst_h = swaps ? w : h;

  size_t dst_row_bytes = 0;
  size_t dst_total = 0;
  if (!gcu_safe_mul_size((size_t)dst_w, bpp, &dst_row_bytes)) {
    return GIMG_ERR_LIMIT;
  }
  size_t dst_stride = (dst_row_bytes + (GIMG_DEFAULT_STRIDE_ALIGNMENT - 1u)) &
      ~(size_t)(GIMG_DEFAULT_STRIDE_ALIGNMENT - 1u);
  if (!gcu_safe_mul_size(dst_stride, (size_t)dst_h, &dst_total)) {
    return GIMG_ERR_LIMIT;
  }
  unsigned char * dst = (unsigned char *)gimg_malloc(alloc, dst_total);
  if (!dst) {
    return GIMG_ERR_OOM;
  }

  for (uint32_t dy = 0; dy < dst_h; dy++) {
    unsigned char * drow = dst + (size_t)dy * dst_stride;
    for (uint32_t dx = 0; dx < dst_w; dx++) {
      uint32_t sx = 0;
      uint32_t sy = 0;
      switch (orientation) {
      case GIMG_ORIENTATION_FLIP_H: // mirror left to right
        sx = w - 1u - dx;
        sy = dy;
        break;
      case GIMG_ORIENTATION_FLIP_V: // mirror top to bottom
        sx = dx;
        sy = h - 1u - dy;
        break;
      case GIMG_ORIENTATION_TRANSPOSE: // mirror across the leading diagonal
        sx = dy;
        sy = dx;
        break;
      case GIMG_ORIENTATION_ROTATE_90_CW:
        sx = dy;
        sy = h - 1u - dx;
        break;
      case GIMG_ORIENTATION_TRANSVERSE: // mirror across the other diagonal
        sx = w - 1u - dy;
        sy = h - 1u - dx;
        break;
      case GIMG_ORIENTATION_ROTATE_90_CCW:
        sx = w - 1u - dy;
        sy = dx;
        break;
      default:
        gimg_free(alloc, dst);
        return GIMG_ERR_UNSUPPORTED;
      }
      memcpy(drow + (size_t)dx * bpp, src + (size_t)sy * src_stride +
              (size_t)sx * bpp, bpp);
    }
  }

  gimg_raster_replace_owned_buffer(raster, dst, dst_w, dst_h, dst_stride);
  return GIMG_OK;
}

static bool format_is_rgba8(const GIMG_Pixel_Format * f) {
  return f->channel_model == GIMG_CHANNEL_RGBA && f->channel_count == 4 &&
      f->bits_per_channel[0] == 8 && f->bits_per_channel[1] == 8 &&
      f->bits_per_channel[2] == 8 && f->bits_per_channel[3] == 8;
}

GIMG_NODISCARD static GIMG_Result ops_apply_orientation(
    GIMG_Raster * raster, GIMG_Orientation orientation) {
  // A NULL raster, or an orientation outside the eight of CIPA DC-008 Table 6
  // and UNKNOWN, is the caller's argument being wrong (GIMG_ERR_INTERNAL and
  // GIMG_ERR_UNSUPPORTED until 2026-11: every orientation there is, is done).
  if (!raster || (unsigned)orientation > (unsigned)GIMG_ORIENTATION_ROTATE_90_CCW) {
    return GIMG_ERR_INVALID;
  }
  if (gimg_raster_ownership(raster) == GIMG_RASTER_BORROWED) {
    return GIMG_ERR_UNSUPPORTED; // In-place transform requires owned buffer
  }
  switch (orientation) {
  case GIMG_ORIENTATION_UNKNOWN:
  case GIMG_ORIENTATION_NORMAL:
    return GIMG_OK;
  case GIMG_ORIENTATION_ROTATE_180:
    return apply_orientation_180(raster);
  case GIMG_ORIENTATION_FLIP_H:
  case GIMG_ORIENTATION_FLIP_V:
  case GIMG_ORIENTATION_TRANSPOSE:
  case GIMG_ORIENTATION_ROTATE_90_CW:
  case GIMG_ORIENTATION_TRANSVERSE:
  case GIMG_ORIENTATION_ROTATE_90_CCW:
    return apply_orientation_remap(raster, orientation);
  default:
    return GIMG_ERR_INTERNAL; // Every value in range is a case above.
  }
}

/** Whether @p orientation rebuilds or rewrites the pixels (it is not a no-op). */
static bool ops_orientation_moves_pixels(GIMG_Orientation orientation) {
  switch (orientation) {
  case GIMG_ORIENTATION_ROTATE_180:
  case GIMG_ORIENTATION_FLIP_H:
  case GIMG_ORIENTATION_FLIP_V:
  case GIMG_ORIENTATION_TRANSPOSE:
  case GIMG_ORIENTATION_ROTATE_90_CW:
  case GIMG_ORIENTATION_TRANSVERSE:
  case GIMG_ORIENTATION_ROTATE_90_CCW:
    return true;
  default:
    return false;
  }
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_apply_orientation_with_limits(
    GIMG_Raster * raster, GIMG_Orientation orientation,
    const GIMG_Limits * limits) {
  gimg_limits_guard_t guard;
  if (gimg_limits_guard_open(&guard, limits) != GIMG_OK) {
    return GIMG_ERR_INVALID;
  }
  GIMG_Result r = GIMG_ERR_LIMIT;
  if (!raster || !ops_orientation_moves_pixels(orientation) ||
      gimg_raster_ownership(raster) != GIMG_RASTER_OWNED ||
      gimg_limits_guard_pixels_ok(&guard, gimg_raster_width(raster),
          gimg_raster_height(raster))) {
    r = ops_apply_orientation(raster, orientation);
  }
  return gimg_limits_guard_close(&guard, r, NULL);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_apply_orientation(
    GIMG_Raster * raster, GIMG_Orientation orientation) {
  return gimg_ops_apply_orientation_with_limits(raster, orientation, NULL);
}

/**
 * @name CMYK to RGB
 *
 * A BMP has no CMYK and neither has a PNG, so without this a CMYK raster -
 * what a four-component JPEG decodes to - could not be turned into anything
 * else at all.
 *
 * The conversion is the naive one, the same every library without a colour
 * engine uses: each ink is taken as an independent multiplicative filter over
 * white, so a channel is the product of its own colourant and the black.  It
 * is **not** colorimetric.  A real conversion would run the samples through
 * the source profile and a destination profile, and this library has no
 * colour engine to do that with; what it has is the choice between the naive
 * conversion and no conversion, and a caller who wants the other answer needs
 * a colour-management library.
 *
 * Checked against Pillow, which is libjpeg's CMYK handling plus its own
 * conversion: on all fifteen CMYK and YCCK fixtures, every pixel of every one,
 * the values agree exactly.  Rounding to nearest is what makes that exact;
 * truncating differs on 486 of 561 pixels of a single fixture.
 * @{
 */

/**
 * The stored value of a channel, whichever way round the raster holds it.
 *
 * GCOL_CMYK_POLARITY_INK is the JPEG and Adobe convention, where the samples
 * are already the complement of the ink - 0 is full ink - and the arithmetic
 * below wants them exactly that way.  GCOL_CMYK_POLARITY_REFLECTION is the
 * other way round and is complemented here.
 */
static inline uint32_t ops_cmyk_stored(
    uint32_t v, uint32_t max, GCOL_CMYK_Polarity polarity) {
  return polarity == GCOL_CMYK_POLARITY_REFLECTION ? max - v : v;
}

/**
 * One channel of the result: colourant times black, rounded to nearest.
 *
 * Both operands are at most 65535, so the product is at most 4294836225 and
 * the rounding term brings it to 4294868992 - inside uint32_t by 98303.  A
 * wider sample than 16 bits would not fit and this does not accept one.
 */
static inline uint32_t ops_cmyk_channel(
    uint32_t colourant, uint32_t black, uint32_t max) {
  return ((colourant * black) + (max / 2u)) / max;
}

/**
 * Convert a CMYK raster to RGBA at the same sample width.
 *
 * The result is opaque: CMYK has no alpha, and inventing transparency from
 * the ink would be a claim the source never made.
 *
 * It carries **no** colour info.  Whatever the source said described four ink
 * amounts on some press, and none of it - an embedded profile least of all -
 * is true of the three-channel result.  Copying the profile across would
 * label the RGB pixels with a CMYK space and be worse than saying nothing.
 */
GIMG_NODISCARD static GIMG_Result ops_cmyk_to_rgba(const GIMG_Raster * src,
    const GIMG_Pixel_Format * dst_format, GIMG_Raster ** out_raster) {
  const GIMG_Pixel_Format * src_f = gimg_raster_format(src);
  uint8_t bits = src_f->bits_per_channel[0];
  if (bits != 8u && bits != 12u && bits != 16u) {
    // The loops below read one byte or two per sample, nothing else.
    return GIMG_ERR_UNSUPPORTED;
  }
  if (bits != dst_format->bits_per_channel[0]) {
    // Narrowing or widening is gimg_ops_convert_bit_depth's job; doing both
    // at once would hide which of them a caller asked for.
    return GIMG_ERR_UNSUPPORTED;
  }

  const GCOL_Color_Info * ci = gimg_raster_color_info_const(src);
  if (ci && !gimg_color_info_usable(ci)) {
    // A description that cannot be one, which only the caller can have set
    // (the decoders leave one out of what they load): a polarity past its
    // enum among them, which until 2026-11 read as one not stated.
    return GIMG_ERR_INVALID;
  }
  GCOL_CMYK_Polarity polarity =
      ci ? ci->cmyk_polarity : GCOL_CMYK_POLARITY_UNKNOWN;
  if (polarity != GCOL_CMYK_POLARITY_INK &&
      polarity != GCOL_CMYK_POLARITY_REFLECTION) {
    // Nothing says which way round the samples are, and the two readings are
    // photographic negatives of each other.  Guessing would produce a
    // plausible picture that might be inverted, which is worse than refusing.
    return GIMG_ERR_UNSUPPORTED;
  }

  uint32_t max = (bits >= 32) ? UINT32_MAX : ((UINT32_C(1) << bits) - 1u);
  uint32_t w = gimg_raster_width(src);
  uint32_t h = gimg_raster_height(src);
  GIMG_Result r = gimg_raster_create_with_allocator(gimg_raster_allocator(src),
      w, h, dst_format, GIMG_RASTER_OWNED, NULL, 0, out_raster);
  if (r != GIMG_OK) {
    return r;
  }

  size_t src_stride = gimg_raster_stride_bytes(src);
  size_t dst_stride = gimg_raster_stride_bytes(*out_raster);
  const unsigned char * sp =
      (const unsigned char *)gimg_raster_pixels_const(src);
  unsigned char * dp = (unsigned char *)gimg_raster_pixels(*out_raster);

  for (uint32_t y = 0; y < h; y++) {
    const unsigned char * sr = sp + ((size_t)y * src_stride);
    unsigned char * dr = dp + ((size_t)y * dst_stride);
    for (uint32_t x = 0; x < w; x++) {
      uint32_t c, m, yv, k;
      if (bits == 8) {
        const unsigned char * px = sr + ((size_t)x * 4u);
        c = px[0];
        m = px[1];
        yv = px[2];
        k = px[3];
      }
      else {
        const uint16_t * px = ((const uint16_t *)sr) + ((size_t)x * 4u);
        c = px[0];
        m = px[1];
        yv = px[2];
        k = px[3];
      }
      // Clamped before the reading is applied, not after.  A 12-bit raster
      // holds its samples in 16 bits and a caller can put 5000 in one; taking
      // the complement of that first wraps to an enormous value and then
      // clamps to full ink, which is the opposite of what saturating the
      // sample and then reading it gives.  The JPEG writer's flip clamps in
      // this order too.
      if (c > max) c = max;
      if (m > max) m = max;
      if (yv > max) yv = max;
      if (k > max) k = max;
      c = ops_cmyk_stored(c, max, polarity);
      m = ops_cmyk_stored(m, max, polarity);
      yv = ops_cmyk_stored(yv, max, polarity);
      k = ops_cmyk_stored(k, max, polarity);

      uint32_t red = ops_cmyk_channel(c, k, max);
      uint32_t green = ops_cmyk_channel(m, k, max);
      uint32_t blue = ops_cmyk_channel(yv, k, max);
      if (bits == 8) {
        unsigned char * px = dr + ((size_t)x * 4u);
        px[0] = (unsigned char)red;
        px[1] = (unsigned char)green;
        px[2] = (unsigned char)blue;
        px[3] = 255u;
      }
      else {
        uint16_t * px = ((uint16_t *)dr) + ((size_t)x * 4u);
        px[0] = (uint16_t)red;
        px[1] = (uint16_t)green;
        px[2] = (uint16_t)blue;
        px[3] = (uint16_t)max;
      }
    }
  }
  return GIMG_OK;
}
/** @} */

/**
 * Carry the source raster's color description onto a derived one.
 *
 * None of the operations that call this changes what a sample means - they
 * copy samples, restate them at a different precision, or move them about the
 * picture - so the color space, the rendering intent and any embedded ICC
 * profile still describe the result.  Dropping them made a 16-bit PNG
 * carrying an iCCP come out of a save as JPEG untagged, because that writer
 * converts to 12 bits on the way and the profile did not survive the
 * conversion.  gimg_raster_copy has carried color across all along; the
 * conversions here had not.
 *
 * The profile is deep-copied by gimg_raster_set_color_info, so the result
 * does not point into the source.
 */
GIMG_NODISCARD GIMG_Result gimg_ops_carry_color(
    const GIMG_Raster * src, GIMG_Raster * dst) {
  const GCOL_Color_Info * ci = gimg_raster_color_info_const(src);
  if (!ci) {
    return GIMG_OK;
  }
  return gimg_raster_set_color_info(dst, ci);
}

/**
 * Gray to opaque RGBA at the same sample width: (v, v, v, max).
 *
 * Lossless, and the only reading there is: a gray sample is the neutral of
 * its space.  The colour description is carried unless it holds a profile or
 * a profile path, which describe one gray channel and would mislabel three.
 */
GIMG_NODISCARD static GIMG_Result ops_gray_to_rgba(const GIMG_Raster * src,
    const GIMG_Pixel_Format * dst_format, GIMG_Raster ** out_raster) {
  const GIMG_Pixel_Format * src_f = gimg_raster_format(src);
  uint8_t bits = src_f->bits_per_channel[0];
  if (bits != dst_format->bits_per_channel[0] || (bits != 8 && bits != 12 &&
      bits != 16)) {
    return GIMG_ERR_UNSUPPORTED;
  }
  uint32_t max = (UINT32_C(1) << bits) - 1u;
  uint32_t w = gimg_raster_width(src);
  uint32_t h = gimg_raster_height(src);
  GIMG_Result r = gimg_raster_create_with_allocator(gimg_raster_allocator(src),
      w, h, dst_format, GIMG_RASTER_OWNED, NULL, 0, out_raster);
  if (r != GIMG_OK) {
    return r;
  }
  size_t src_stride = gimg_raster_stride_bytes(src);
  size_t dst_stride = gimg_raster_stride_bytes(*out_raster);
  const unsigned char * sp =
      (const unsigned char *)gimg_raster_pixels_const(src);
  unsigned char * dp = (unsigned char *)gimg_raster_pixels(*out_raster);
  for (uint32_t y = 0; y < h; y++) {
    const unsigned char * sr = sp + ((size_t)y * src_stride);
    unsigned char * dr = dp + ((size_t)y * dst_stride);
    for (uint32_t x = 0; x < w; x++) {
      if (bits == 8) {
        dr[(size_t)x * 4u] = dr[(size_t)x * 4u + 1u] =
            dr[(size_t)x * 4u + 2u] = sr[x];
        dr[(size_t)x * 4u + 3u] = (unsigned char)max;
      }
      else {
        uint16_t v;
        memcpy(&v, sr + (size_t)x * 2u, sizeof v);
        uint16_t px[4] = {v, v, v, (uint16_t)max};
        memcpy(dr + (size_t)x * 8u, px, sizeof px);
      }
    }
  }
  const GCOL_Color_Info * ci = gimg_raster_color_info_const(src);
  if (ci && !(ci->icc_bytes && ci->icc_size > 0u) && !ci->icc_linked_path) {
    r = gimg_raster_set_color_info(*out_raster, ci);
    if (r != GIMG_OK) {
      gimg_raster_destroy(*out_raster);
      *out_raster = NULL;
      return r;
    }
  }
  return GIMG_OK;
}

GIMG_NODISCARD static GIMG_Result ops_convert_pixel_format(const GIMG_Raster * src,
    const GIMG_Pixel_Format * dst_format, GIMG_Raster ** out_raster) {
  if (!src || !dst_format || !out_raster) {
    return GIMG_ERR_INTERNAL;
  }
  const GIMG_Pixel_Format * src_f = gimg_raster_format(src);
  if (src_f->channel_model == GIMG_CHANNEL_GRAY && src_f->channel_count == 1 &&
      dst_format->channel_model == GIMG_CHANNEL_RGBA &&
      dst_format->channel_count == 4 &&
      src_f->layout == GIMG_LAYOUT_INTERLEAVED &&
      dst_format->layout == GIMG_LAYOUT_INTERLEAVED &&
      src_f->channel_type == GIMG_CHANNEL_UNORM &&
      dst_format->channel_type == GIMG_CHANNEL_UNORM) {
    GIMG_Result gr = ops_gray_to_rgba(src, dst_format, out_raster);
    if (gr != GIMG_OK) {
      *out_raster = NULL;
    }
    return gr;
  }
  if (src_f->channel_model == GIMG_CHANNEL_CMYK &&
      src_f->channel_count == 4 &&
      dst_format->channel_model == GIMG_CHANNEL_RGBA &&
      dst_format->channel_count == 4 &&
      src_f->layout == GIMG_LAYOUT_INTERLEAVED &&
      dst_format->layout == GIMG_LAYOUT_INTERLEAVED &&
      src_f->channel_type == GIMG_CHANNEL_UNORM &&
      dst_format->channel_type == GIMG_CHANNEL_UNORM) {
    GIMG_Result cr = ops_cmyk_to_rgba(src, dst_format, out_raster);
    if (cr != GIMG_OK) {
      *out_raster = NULL;
    }
    return cr;
  }
  // Zero in an RGBA format's alpha form means straight, as the constructor
  // reads it.  Changing between straight and premultiplied changes the
  // samples, which this path does not do; labelling a raster as the other
  // would be a lie about them.
  const int src_alpha = (src_f->channel_model == GIMG_CHANNEL_RGBA &&
                            src_f->alpha_form == GIMG_ALPHA_NONE)
      ? (int)GIMG_ALPHA_STRAIGHT
      : (int)src_f->alpha_form;
  const int dst_alpha = (dst_format->channel_model == GIMG_CHANNEL_RGBA &&
                            dst_format->alpha_form == GIMG_ALPHA_NONE)
      ? (int)GIMG_ALPHA_STRAIGHT
      : (int)dst_format->alpha_form;
  if (src_f->channel_model != dst_format->channel_model ||
      src_f->channel_type != dst_format->channel_type ||
      src_f->channel_count != dst_format->channel_count ||
      src_alpha != dst_alpha) {
    *out_raster = NULL;
    return GIMG_ERR_UNSUPPORTED;
  }
  for (int i = 0; i < 8; i++) {
    if (src_f->bits_per_channel[i] != dst_format->bits_per_channel[i]) {
      *out_raster = NULL;
      return GIMG_ERR_UNSUPPORTED;
    }
  }
  uint32_t w = gimg_raster_width(src);
  uint32_t h = gimg_raster_height(src);
  GIMG_Result r = gimg_raster_create_with_allocator(gimg_raster_allocator(src),
      w, h, dst_format, GIMG_RASTER_OWNED, NULL, 0, out_raster);
  if (r != GIMG_OK) {
    return r;
  }
  size_t src_stride = gimg_raster_stride_bytes(src);
  size_t dst_stride = gimg_raster_stride_bytes(*out_raster);
  size_t row_bytes = w * gimg_raster_bytes_per_pixel(src_f);
  const unsigned char * sp =
      (const unsigned char *)gimg_raster_pixels_const(src);
  unsigned char * dp = (unsigned char *)gimg_raster_pixels(*out_raster);
  for (uint32_t y = 0; y < h; y++) {
    memcpy(dp, sp, row_bytes);
    sp += src_stride;
    dp += dst_stride;
  }
  r = gimg_ops_carry_color(src, *out_raster);
  if (r != GIMG_OK) {
    gimg_raster_destroy(*out_raster);
    *out_raster = NULL;
    return r;
  }
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_convert_pixel_format_with_limits(
    const GIMG_Raster * src, const GIMG_Pixel_Format * dst_format,
    GIMG_Raster ** out_raster, const GIMG_Limits * limits) {
  if (!src || !dst_format || !out_raster) {
    if (out_raster) {
      *out_raster = NULL;
    }
    return GIMG_ERR_INVALID;
  }
  // A target format that describes nothing is refused as the constructor
  // refuses it, before it is compared with the source: until 2026-11 one that
  // differed from the source was GIMG_ERR_UNSUPPORTED, as though the
  // conversion were merely not written.
  {
    const GIMG_Result fr = gimg_pixel_format_check(dst_format, NULL);
    if (fr == GIMG_ERR_INVALID) {
      *out_raster = NULL;
      return fr;
    }
  }
  gimg_limits_guard_t guard;
  if (gimg_limits_guard_open(&guard, limits) != GIMG_OK) {
    *out_raster = NULL;
    return GIMG_ERR_INVALID;
  }
  GIMG_Result r = GIMG_ERR_LIMIT;
  if (gimg_limits_guard_pixels_ok(
          &guard, gimg_raster_width(src), gimg_raster_height(src))) {
    r = ops_convert_pixel_format(src, dst_format, out_raster);
  }
  else {
    *out_raster = NULL;
  }
  return gimg_limits_guard_close(&guard, r, out_raster);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_convert_pixel_format(const GIMG_Raster * src,
    const GIMG_Pixel_Format * dst_format, GIMG_Raster ** out_raster) {
  return gimg_ops_convert_pixel_format_with_limits(
      src, dst_format, out_raster, NULL);
}

//
// Bit-depth conversion: same channel model, 8/12/16 bits per channel. Uses
// library bitdepth sample-level functions (T.81 / codec-agnostic).
//
/**
 * The format with the same channels as @p src at @p bits per channel.
 *
 * @p scratch is filled and returned for a channel count with no named format -
 * anything under GIMG_CHANNEL_UNKNOWN - so the caller owns the storage.
 */
static const GIMG_Pixel_Format * format_for_bits(
    const GIMG_Pixel_Format * src, uint8_t bits, GIMG_Pixel_Format * scratch) {
  GIMG_Channel_Model model = src->channel_model;
  if (model == GIMG_CHANNEL_GRAY) {
    if (bits == 8) return &GIMG_PIXEL_GRAY8;
    if (bits == 12) return &GIMG_PIXEL_GRAY12;
    if (bits == 16) return &GIMG_PIXEL_GRAY16;
  }
  if (model == GIMG_CHANNEL_RGBA) {
    if (bits == 8) return &GIMG_PIXEL_RGBA8;
    if (bits == 12) return &GIMG_PIXEL_RGBA12;
    if (bits == 16) return &GIMG_PIXEL_RGBA16;
  }
  if (model == GIMG_CHANNEL_CMYK) {
    if (bits == 8) return &GIMG_PIXEL_CMYK8;
    if (bits == 12) return &GIMG_PIXEL_CMYK12;
    if (bits == 16) return &GIMG_PIXEL_CMYK16;
  }
  if (model == GIMG_CHANNEL_UNKNOWN && scratch) {
    if (gimg_pixel_format_multichannel(src->channel_count, bits, scratch) ==
        GIMG_OK) {
      return scratch;
    }
  }
  return NULL;
}

GIMG_NODISCARD static GIMG_Result ops_convert_bit_depth(const GIMG_Raster * src,
    uint8_t dst_bits, GIMG_Raster ** out_raster) {
  if (!src || !out_raster) {
    return GIMG_ERR_INTERNAL;
  }
  *out_raster = NULL;
  if (dst_bits != 8 && dst_bits != 12 && dst_bits != 16) {
    return GIMG_ERR_UNSUPPORTED;
  }
  const GIMG_Pixel_Format * src_f = gimg_raster_format(src);
  uint8_t src_bits = src_f->bits_per_channel[0];
  for (uint8_t i = 1; i < src_f->channel_count && i < 8; i++) {
    if (src_f->bits_per_channel[i] != src_bits) {
      return GIMG_ERR_UNSUPPORTED;
    }
  }
  if (src_bits != 8 && src_bits != 12 && src_bits != 16) {
    return GIMG_ERR_UNSUPPORTED;
  }
  if (src_f->channel_model != GIMG_CHANNEL_GRAY &&
      src_f->channel_model != GIMG_CHANNEL_RGBA &&
      src_f->channel_model != GIMG_CHANNEL_CMYK &&
      src_f->channel_model != GIMG_CHANNEL_UNKNOWN) {
    return GIMG_ERR_UNSUPPORTED;
  }
  GIMG_Pixel_Format dst_scratch;
  const GIMG_Pixel_Format * dst_f =
      format_for_bits(src_f, dst_bits, &dst_scratch);
  if (!dst_f) {
    return GIMG_ERR_UNSUPPORTED;
  }
  uint32_t w = gimg_raster_width(src);
  uint32_t h = gimg_raster_height(src);
  GIMG_Result r = gimg_raster_create_with_allocator(gimg_raster_allocator(src),
      w, h, dst_f, GIMG_RASTER_OWNED, NULL, 0, out_raster);
  if (r != GIMG_OK) {
    return r;
  }
  // The built-in at the new depth says straight; the samples are scaled, not
  // re-interpreted, so the form is the source's.
  if (src_f->channel_model == GIMG_CHANNEL_RGBA) {
    (*out_raster)->format.alpha_form = src_f->alpha_form;
  }
  size_t src_stride = gimg_raster_stride_bytes(src);
  size_t dst_stride = gimg_raster_stride_bytes(*out_raster);
  const unsigned char * sp =
      (const unsigned char *)gimg_raster_pixels_const(src);
  unsigned char * dp = (unsigned char *)gimg_raster_pixels(*out_raster);
  uint8_t nch = src_f->channel_count;

  if (src_bits == dst_bits) {
    size_t row_bytes = (size_t)w * gimg_raster_bytes_per_pixel(src_f);
    for (uint32_t y = 0; y < h; y++) {
      memcpy(dp, sp, row_bytes);
      sp += src_stride;
      dp += dst_stride;
    }
    r = gimg_ops_carry_color(src, *out_raster);
    if (r != GIMG_OK) {
      gimg_raster_destroy(*out_raster);
      *out_raster = NULL;
      return r;
    }
    return GIMG_OK;
  }

  size_t src_bpp = gimg_raster_bytes_per_pixel(src_f);
  size_t dst_bpp = gimg_raster_bytes_per_pixel(dst_f);
  for (uint32_t y = 0; y < h; y++) {
    const unsigned char * sr = sp;
    unsigned char * dr = dp;
    for (uint32_t x = 0; x < w; x++) {
      for (uint8_t c = 0; c < nch; c++) {
        if (src_bits == 8) {
          uint8_t v8 = sr[c];
          if (dst_bits == 12) {
            ((uint16_t *)dr)[c] = gimg_bitdepth_8_to_12(v8);
          } else {
            ((uint16_t *)dr)[c] = gimg_bitdepth_8_to_16(v8);
          }
        } else if (src_bits == 12) {
          uint16_t v12 = ((const uint16_t *)sr)[c];
          if (v12 > 4095u) v12 = 4095u;
          if (dst_bits == 8) {
            dr[c] = gimg_bitdepth_12_to_8(v12);
          } else {
            ((uint16_t *)dr)[c] = gimg_bitdepth_12_to_16(v12);
          }
        } else {
          uint16_t v16 = ((const uint16_t *)sr)[c];
          if (dst_bits == 8) {
            dr[c] = gimg_bitdepth_16_to_8(v16);
          } else {
            ((uint16_t *)dr)[c] = gimg_bitdepth_16_to_12(v16);
          }
        }
      }
      sr += src_bpp;
      dr += dst_bpp;
    }
    sp += src_stride;
    dp += dst_stride;
  }
  r = gimg_ops_carry_color(src, *out_raster);
  if (r != GIMG_OK) {
    gimg_raster_destroy(*out_raster);
    *out_raster = NULL;
    return r;
  }
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_convert_bit_depth_with_limits(
    const GIMG_Raster * src, uint8_t dst_bits, GIMG_Raster ** out_raster,
    const GIMG_Limits * limits) {
  // A depth of zero bits is no depth (GIMG_ERR_UNSUPPORTED until 2026-11);
  // another that is not 8, 12 or 16 is one this does not convert to.
  if (!src || !out_raster || dst_bits == 0u) {
    if (out_raster) {
      *out_raster = NULL;
    }
    return GIMG_ERR_INVALID;
  }
  gimg_limits_guard_t guard;
  if (gimg_limits_guard_open(&guard, limits) != GIMG_OK) {
    *out_raster = NULL;
    return GIMG_ERR_INVALID;
  }
  GIMG_Result r = GIMG_ERR_LIMIT;
  if (gimg_limits_guard_pixels_ok(
          &guard, gimg_raster_width(src), gimg_raster_height(src))) {
    r = ops_convert_bit_depth(src, dst_bits, out_raster);
  }
  else {
    *out_raster = NULL;
  }
  return gimg_limits_guard_close(&guard, r, out_raster);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_convert_bit_depth(const GIMG_Raster * src,
    uint8_t dst_bits, GIMG_Raster ** out_raster) {
  return gimg_ops_convert_bit_depth_with_limits(
      src, dst_bits, out_raster, NULL);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_alpha_premultiply(GIMG_Raster * raster) {
  if (!raster) {
    return GIMG_ERR_INVALID;
  }
  if (!format_is_rgba8(gimg_raster_format(raster))) {
    return GIMG_ERR_UNSUPPORTED;
  }
  // The form is the whole defence against applying the same step twice.
  if (gimg_raster_format(raster)->alpha_form != GIMG_ALPHA_STRAIGHT) {
    return GIMG_ERR_UNSUPPORTED;
  }
  unsigned char * p = (unsigned char *)gimg_raster_pixels(raster);
  size_t stride = gimg_raster_stride_bytes(raster);
  uint32_t width = gimg_raster_width(raster);
  uint32_t height = gimg_raster_height(raster);
  for (uint32_t y = 0; y < height; y++) {
    unsigned char * row = p + (size_t)y * stride;
    for (uint32_t x = 0; x < width; x++) {
      unsigned char * px = row + (size_t)x * 4;
      unsigned char a = px[3];
      if (a == 0) {
        px[0] = px[1] = px[2] = 0;
        continue;
      }
      px[0] = (unsigned char)((unsigned int)px[0] * a / 255);
      px[1] = (unsigned char)((unsigned int)px[1] * a / 255);
      px[2] = (unsigned char)((unsigned int)px[2] * a / 255);
    }
  }
  raster->format.alpha_form = (uint8_t)GIMG_ALPHA_PREMULTIPLIED;
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_alpha_unpremultiply(GIMG_Raster * raster) {
  if (!raster) {
    return GIMG_ERR_INVALID;
  }
  if (!format_is_rgba8(gimg_raster_format(raster))) {
    return GIMG_ERR_UNSUPPORTED;
  }
  // The form is the whole defence against applying the same step twice.
  if (gimg_raster_format(raster)->alpha_form != GIMG_ALPHA_PREMULTIPLIED) {
    return GIMG_ERR_UNSUPPORTED;
  }
  unsigned char * p = (unsigned char *)gimg_raster_pixels(raster);
  size_t stride = gimg_raster_stride_bytes(raster);
  uint32_t width = gimg_raster_width(raster);
  uint32_t height = gimg_raster_height(raster);
  for (uint32_t y = 0; y < height; y++) {
    unsigned char * row = p + (size_t)y * stride;
    for (uint32_t x = 0; x < width; x++) {
      unsigned char * px = row + (size_t)x * 4;
      unsigned char a = px[3];
      if (a == 0) {
        continue;
      }
      px[0] = (unsigned char)((unsigned int)px[0] * 255 / a);
      px[1] = (unsigned char)((unsigned int)px[1] * 255 / a);
      px[2] = (unsigned char)((unsigned int)px[2] * 255 / a);
    }
  }
  raster->format.alpha_form = (uint8_t)GIMG_ALPHA_STRAIGHT;
  return GIMG_OK;
}

// Equality: same dimensions, same pixel format (channel model/type/count and
// bits per channel), and identical pixel data. Strides may differ (only
// row_bytes are compared). Color info is not compared. Used by tests and
// callers that need equivalence checks.
GIMG_API bool gimg_ops_raster_equal(const GIMG_Raster * a, const GIMG_Raster * b) {
  if (!a || !b) {
    return false;
  }
  if (gimg_raster_width(a) != gimg_raster_width(b) ||
      gimg_raster_height(a) != gimg_raster_height(b)) {
    return false;
  }
  const GIMG_Pixel_Format * fa = gimg_raster_format(a);
  const GIMG_Pixel_Format * fb = gimg_raster_format(b);
  if (!fa || !fb || fa->channel_model != fb->channel_model ||
      fa->channel_type != fb->channel_type ||
      fa->channel_count != fb->channel_count ||
      fa->alpha_form != fb->alpha_form) {
    return false;
  }
  for (int i = 0; i < 8; i++) {
    if (fa->bits_per_channel[i] != fb->bits_per_channel[i]) {
      return false;
    }
  }
  size_t bpp = gimg_raster_bytes_per_pixel(fa);
  if (bpp == 0) {
    return false;
  }
  uint32_t w = gimg_raster_width(a);
  uint32_t h = gimg_raster_height(a);
  size_t row_bytes = (size_t)w * bpp;
  size_t stride_a = gimg_raster_stride_bytes(a);
  size_t stride_b = gimg_raster_stride_bytes(b);
  const unsigned char * pa =
      (const unsigned char *)gimg_raster_pixels_const(a);
  const unsigned char * pb =
      (const unsigned char *)gimg_raster_pixels_const(b);
  if (!pa || !pb) {
    return false;
  }
  for (uint32_t y = 0; y < h; y++) {
    if (memcmp(pa + (size_t)y * stride_a, pb + (size_t)y * stride_b,
            row_bytes) != 0) {
      return false;
    }
  }
  return true;
}
