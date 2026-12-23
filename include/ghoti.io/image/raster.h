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
 * Raster image type, pixel format descriptors, and accessors.
 */

#ifndef GHOTI_IO_GIMG_RASTER_H
#define GHOTI_IO_GIMG_RASTER_H

#include <ghoti.io/image/allocator.h>
#include <ghoti.io/color/color.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/stream.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Opaque raster image. */
typedef struct GIMG_Raster GIMG_Raster;

/**
 * @brief Channel model for pixel format.
 */
typedef enum {
  GIMG_CHANNEL_GRAY = 0,
  GIMG_CHANNEL_RGB,
  GIMG_CHANNEL_RGBA,
  GIMG_CHANNEL_CMYK,
  GIMG_CHANNEL_YCBCR,
  GIMG_CHANNEL_LAB,
  GIMG_CHANNEL_INDEXED,
  /**
   * Channels with no color meaning attached: some number of samples per
   * pixel, in the order the file gave them.
   *
   * A JPEG frame is the case this exists for.  ISO/IEC 10918-1 (T.81) B.2.2
   * lets a frame carry from 1 to 255 components and says nothing anywhere
   * about what they mean; one, three and four have conventions attached to
   * them (JFIF, the Adobe APP14 marker, the component identifiers) and no
   * other count has any.  libjpeg calls the same thing JCS_UNKNOWN and hands
   * the components back untouched, which is what a raster in this model
   * holds.
   *
   * A TIFF separated page whose inks are not cyan, magenta, yellow and black
   * (InkSet 2, TIFF 6.0 section 16) is the other: one channel per ink, in the
   * file's order, of any count from 1 to 255.  There the raster's
   * GCOL_Color_Info states GCOL_CMYK_POLARITY_REFLECTION, which says each
   * channel is an ink's coverage with 0 for none, and the document's raw
   * metadata holds the file's InkNames (format "tiff", tag 333) when the page
   * is the first.
   */
  GIMG_CHANNEL_UNKNOWN,
  GIMG_CHANNEL_COUNT
} GIMG_Channel_Model;

/**
 * @brief Channel value type.
 */
typedef enum {
  GIMG_CHANNEL_UNORM = 0,
  GIMG_CHANNEL_SNORM,
  GIMG_CHANNEL_UINT,
  GIMG_CHANNEL_SINT,
  GIMG_CHANNEL_FLOAT,
  GIMG_CHANNEL_TYPE_COUNT
} GIMG_Channel_Type;

/**
 * @brief Layout: interleaved (e.g. RGBA RGBA) vs planar (R plane, G plane,
 * ...).
 */
typedef enum {
  GIMG_LAYOUT_INTERLEAVED = 0,
  GIMG_LAYOUT_PLANAR,
  GIMG_LAYOUT_COUNT
} GIMG_Pixel_Layout;

/**
 * @brief How a format's alpha channel relates to its color channels.
 *
 * Bytes alone do not say whether an RGBA pixel has been multiplied by its own
 * alpha, and treating a premultiplied buffer as straight (or the reverse) is
 * an error nothing downstream can detect.  The form is therefore recorded
 * with the format, and each operation states the form it accepts.
 */
typedef enum {
  /** No alpha channel; the model is gray, CMYK, and so on.  Zero, so a format
   *  built before this field existed reads as "unsaid", which raster
   *  creation resolves (see GIMG_Pixel_Format::alpha_form). */
  GIMG_ALPHA_NONE = 0,
  /** Color channels are independent of alpha. */
  GIMG_ALPHA_STRAIGHT,
  /** Color channels have been multiplied by alpha (and rounded as
   *  gimg_alpha_premultiply() rounds). */
  GIMG_ALPHA_PREMULTIPLIED
} GIMG_Alpha_Form;

/**
 * @brief Pixel format descriptor (spec §4.1).
 */
typedef struct {
  GIMG_Channel_Model channel_model; ///< Gray, RGB, RGBA, etc.
  GIMG_Channel_Type channel_type;   ///< UNORM, UINT, FLOAT, etc.
  GIMG_Pixel_Layout layout;         ///< Interleaved or planar.
  uint8_t channel_count;            ///< Number of channels, 1 to 255.
  /**
   * Bits per channel; 0 marks an unused entry.
   *
   * A format with more than eight channels gives every channel the depth in
   * bits_per_channel[0] and leaves the rest of the array zero.  That is not a
   * loss: a format wide enough to need the rule is one whose samples all came
   * from the same place, such as a JPEG frame, where T.81 B.2.2 gives the
   * whole frame a single sample precision.  Use
   * gimg_pixel_format_multichannel() to build one rather than filling this in
   * by hand.
   */
  uint8_t bits_per_channel[8];
  uint8_t alignment;                ///< Row alignment in bytes (e.g. 16).
  /**
   * A GIMG_Alpha_Form.  Built-in RGBA constants are STRAIGHT and all others
   * NONE.
   *
   * A struct built before this field existed carries zero.  On an alpha-bearing
   * model (GIMG_CHANNEL_RGBA) gimg_raster_create() reads zero as STRAIGHT and
   * stores that in the raster's own copy of the format; the caller's struct is
   * not touched.  On a model with no alpha channel, STRAIGHT or PREMULTIPLIED
   * is refused with GIMG_ERR_INVALID, as is any value that is not a
   * GIMG_Alpha_Form.
   */
  uint8_t alpha_form;
  /** Zero; room to grow. A byte other than zero is refused with
   * GIMG_ERR_INVALID (until 2026-11-30 it was ignored). */
  uint8_t _reserved[4];
} GIMG_Pixel_Format;

/**
 * @brief Bits in one channel of @p format, for any channel count.
 *
 * Reads bits_per_channel[index] for the first eight channels and
 * bits_per_channel[0] beyond them; see the note on that field. 0 for a NULL
 * @p format or an @p index past its channel count.
 */
GIMG_API uint8_t gimg_pixel_format_channel_bits(
    const GIMG_Pixel_Format * format, uint8_t index);

/**
 * @brief Build a format for @p channel_count channels of @p bits each.
 *
 * The model is chosen from the count where there is a convention for it -
 * GRAY for one, CMYK for four - and GIMG_CHANNEL_UNKNOWN otherwise, which is
 * what a JPEG frame of two, or of five or more, components carries.  Three
 * channels are ambiguous (RGB and YCbCr are both three) and are not guessed:
 * they come back as GIMG_CHANNEL_UNKNOWN too, so a caller that knows they are
 * color should name GIMG_PIXEL_RGBA8 or its kin instead.
 *
 * @param channel_count 1 to 255.
 * @param bits 8, 12 or 16.  A 12-bit sample occupies a uint16_t and runs
 *   0..4095; a JPEG frame at P=12 decodes to 16 bits, left-justified.
 * @param out_format Filled on success; untouched on failure.
 * @return GIMG_OK; GIMG_ERR_INVALID for a NULL @p out_format, a
 *   @p channel_count of 0 or a @p bits of 0; GIMG_ERR_UNSUPPORTED for any
 *   other depth (these were all GIMG_ERR_UNSUPPORTED until 2026-11).
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_pixel_format_multichannel(
    uint8_t channel_count, uint8_t bits, GIMG_Pixel_Format * out_format);

/**
 * Byte order of a sample wider than eight bits.
 *
 * A raster whose format has 12- or 16-bit channels (GIMG_PIXEL_GRAY16,
 * GIMG_PIXEL_RGBA16, the 12-bit and CMYK formats) holds each sample as one
 * `uint16_t` in the **host's** byte order, and a raster of 32-bit channels
 * holds one 32-bit value per sample, also in host order.  A sample is
 * therefore read and written through a `uint16_t` (or `uint32_t`) object, and
 * a buffer lent to gimg_raster_create_with_allocator() as GIMG_RASTER_BORROWED
 * must be aligned for that type (the call refuses one that is not).  It is
 * never a pair of bytes in a fixed order.  A codec converts between this and
 * its file format's byte order at its own boundary (PNG stores 16-bit samples
 * big-endian), so one file decodes to the same sample values on a big- and on
 * a little-endian host, and what a codec writes is a function of the sample
 * values and never of the host.
 */

/** @brief Canonical RGBA 8-bit per channel (sRGB). */
GIMG_API_DATA extern const GIMG_Pixel_Format GIMG_PIXEL_RGBA8;
/** @brief Canonical RGBA 16-bit per channel. */
GIMG_API_DATA extern const GIMG_Pixel_Format GIMG_PIXEL_RGBA16;
/** @brief Canonical grayscale 8-bit. */
GIMG_API_DATA extern const GIMG_Pixel_Format GIMG_PIXEL_GRAY8;
/** @brief Canonical grayscale 16-bit. */
GIMG_API_DATA extern const GIMG_Pixel_Format GIMG_PIXEL_GRAY16;
/** @brief Grayscale 12-bit per channel (uint16_t per sample, value 0..4095). */
GIMG_API_DATA extern const GIMG_Pixel_Format GIMG_PIXEL_GRAY12;
/** @brief RGBA 12-bit per channel (uint16_t per sample, value 0..4095). */
GIMG_API_DATA extern const GIMG_Pixel_Format GIMG_PIXEL_RGBA12;
/** @brief Canonical CMYK 8-bit per channel (C, M, Y, K interleaved). */
GIMG_API_DATA extern const GIMG_Pixel_Format GIMG_PIXEL_CMYK8;

/** @brief CMYK 12 bits per channel (uint16_t per sample, value 0..4095). */
GIMG_API_DATA extern const GIMG_Pixel_Format GIMG_PIXEL_CMYK12;

/** @brief CMYK 16 bits per channel; carries 12-bit JPEG samples left-justified.
 */
GIMG_API_DATA extern const GIMG_Pixel_Format GIMG_PIXEL_CMYK16;

/**
 * @brief RGBA, one C float per channel, linear light.
 *
 * For samples an integer cannot hold: what a TIFF LogLuv file decodes to.
 * Values are not clamped - above 1 is brighter than the reference white,
 * below 0 is out of gamut - and the raster's GCOL_Color_Info says what 1
 * means.  Geometry, crop, copy, GIMG_COMPOSITE_SOURCE and conversion to the
 * same format move the bytes untouched; every operation that reads a sample
 * as a number, and every encoder, refuses it with GIMG_ERR_UNSUPPORTED.  A
 * float format at any width but 32 is refused by gimg_raster_create().
 */
GIMG_API_DATA extern const GIMG_Pixel_Format GIMG_PIXEL_RGBAF32;

/** @brief Grayscale, one C float, linear light; see GIMG_PIXEL_RGBAF32. */
GIMG_API_DATA extern const GIMG_Pixel_Format GIMG_PIXEL_GRAYF32;

/**
 * @brief Ownership of the pixel buffer.
 *
 * With GIMG_RASTER_OWNED, @a buffer may be NULL (library allocates and zeros)
 * or non-NULL (caller transfers ownership; must have been allocated with the
 * same allocator passed to create; that allocator frees it on destroy).
 * Caller must not free or use the buffer after a successful return.
 */
typedef enum {
  GIMG_RASTER_OWNED = 0, ///< Library owns buffer; freed with raster.
  GIMG_RASTER_BORROWED,  ///< Caller-owned; not freed by raster. buffer non-NULL.
  GIMG_RASTER_OWNERSHIP_COUNT
} GIMG_Raster_Ownership;

/**
 * @brief Create a raster image (uses default allocator).
 *
 * The caller chooses the dimensions and the allocation is the caller's own:
 * it is not held to GIMG_Limits, and a width and height whose pixel buffer
 * does not fit in a size_t fail with GIMG_ERR_LIMIT. A caller who wants the
 * size bounded calls gimg_raster_create_with_limits(). A raster made by a
 * load, a decode or a save is counted against that call's max_memory while
 * the call runs.
 *
 * @param width Pixels across; above zero.
 * @param height Rows; above zero.
 * @param format The pixel format; copied.
 * @param ownership GIMG_RASTER_OWNED or GIMG_RASTER_BORROWED.
 * @param buffer The pixels, or NULL for OWNED to have them allocated and
 *   zeroed; required for BORROWED, and then aligned for its samples.
 * @param stride_bytes Bytes from one row to the next, or 0 for the format's
 *   own (its row rounded up to its alignment).
 * @param out_raster Receives the raster; written only on success.
 * @return GIMG_OK;
 *   GIMG_ERR_INVALID for a NULL @p format or @p out_raster, a zero
 *   @p width or @p height, an @p ownership outside the enum, BORROWED with a
 *   NULL @p buffer or one (or a stride) not aligned for the samples, a
 *   non-zero @p stride_bytes shorter than a row, or a format that describes
 *   nothing: a field outside its enum, no channels or a count its model does
 *   not have, channels of no bits or of different widths, an alpha form its
 *   model cannot carry (the stride and the first four were GIMG_ERR_INTERNAL
 *   until 2026-11);
 *   GIMG_ERR_UNSUPPORTED for a format with no whole-byte pixel (planar, or a
 *   depth other than 8, 12, 16 or 32), or a GIMG_CHANNEL_FLOAT format with
 *   channels not 32 bits wide;
 *   GIMG_ERR_LIMIT when the buffer's size does not fit in a size_t;
 *   GIMG_ERR_OOM.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_raster_create(uint32_t width, uint32_t height,
    const GIMG_Pixel_Format * format, GIMG_Raster_Ownership ownership,
    void * buffer, size_t stride_bytes, GIMG_Raster ** out_raster);

/**
 * @brief Create a raster image with a specific allocator.
 * @param allocator Allocator for the raster struct and, when OWNED and @a buffer is NULL,
 * for the pixel buffer. When OWNED and @a buffer is non-NULL, @a buffer must have been
 * allocated with this same allocator (freed with it on destroy). NULL = default allocator.
 * @return As gimg_raster_create().
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_raster_create_with_allocator(
    const GIMG_Allocator * allocator, uint32_t width, uint32_t height,
    const GIMG_Pixel_Format * format, GIMG_Raster_Ownership ownership,
    void * buffer, size_t stride_bytes, GIMG_Raster ** out_raster);

/**
 * @brief As gimg_raster_create(), held to @p limits.
 *
 * - max_decoded_pixels: a raster of more pixels than this (width times
 *   height, 0 = ::GIMG_DEFAULT_MAX_DECODED_PIXELS) is refused with
 *   GIMG_ERR_LIMIT, before anything is allocated. It bounds the size the
 *   raster says it has, so it applies to a borrowed buffer too.
 * - max_memory: the most the call may hold live in the blocks it takes (0 =
 *   ::GIMG_DEFAULT_MAX_MEMORY): the raster's own record and, when the library
 *   allocates the pixels (OWNED with a NULL @a buffer), the pixel buffer. A
 *   request that would pass it is GIMG_ERR_LIMIT. The cap is on this call: a
 *   raster that is returned is the caller's, and is not counted afterwards.
 *
 * ::GIMG_LIMIT_NONE lifts either; the other three fields concern files and are
 * not read. Called inside a load, a decode or a save the limits tighten that
 * call's cap and never loosen it. @a out_raster is set to NULL on every
 * failure, and a refusal leaves nothing allocated. Argument errors keep their
 * own codes and are reported ahead of the limits. Limits not made by
 * GIMG_LIMITS_INIT or gimg_limits_default() are GIMG_ERR_INVALID (see
 * \ref GIMG_STRUCT_HEADER_INIT), checked after the other arguments and before
 * anything is allocated; the same holds for every `_with_limits` call.
 *
 * @param limits NULL for none, which is gimg_raster_create().
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_raster_create_with_limits(const GIMG_Limits * limits,
    uint32_t width, uint32_t height, const GIMG_Pixel_Format * format,
    GIMG_Raster_Ownership ownership, void * buffer, size_t stride_bytes,
    GIMG_Raster ** out_raster);

/**
 * @brief As gimg_raster_create_with_limits(), with a specific allocator (NULL
 * = default; see gimg_raster_create_with_allocator()).
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_raster_create_with_allocator_and_limits(
    const GIMG_Allocator * allocator, const GIMG_Limits * limits,
    uint32_t width, uint32_t height, const GIMG_Pixel_Format * format,
    GIMG_Raster_Ownership ownership, void * buffer, size_t stride_bytes,
    GIMG_Raster ** out_raster);

/**
 * @brief Destroy a raster and, if owned, its buffer.
 * @param raster Raster to destroy. NULL, and a raster attached to an item with
 *   gimg_item_set_raster(), are left alone: the item owns an attached raster
 *   and frees it with its document, so destroying it here as well would free
 *   it twice.
 */
GIMG_API void gimg_raster_destroy(GIMG_Raster * raster);

/**
 * @name Accessors
 * Each answers 0, NULL or GIMG_RASTER_OWNED for a NULL raster.
 * @{
 */

/**
 * @brief Width in pixels.
 */
GIMG_API uint32_t gimg_raster_width(const GIMG_Raster * raster);
/**
 * @brief Height in pixels.
 */
GIMG_API uint32_t gimg_raster_height(const GIMG_Raster * raster);
/**
 * @brief Row stride in bytes.
 */
GIMG_API size_t gimg_raster_stride_bytes(const GIMG_Raster * raster);
/**
 * @brief Pixel format descriptor (read-only).
 */
GIMG_API const GIMG_Pixel_Format * gimg_raster_format(
    const GIMG_Raster * raster);
/**
 * @brief Ownership of the pixel buffer.
 */
GIMG_API GIMG_Raster_Ownership gimg_raster_ownership(
    const GIMG_Raster * raster);
/**
 * @brief Pointer to the first pixel (row 0). Do not free when borrowed.
 *
 * gimg_raster_pixels() hands out a writable pointer, and the library cannot
 * see what it is used for, so the call counts as a change to the raster: a
 * loaded JPEG's thumbnail item whose raster it was called on is written from
 * the raster by a JPEG save, not as the file's own bytes (see the JPEG
 * format page, "Saving thumbnails"). Likewise a PNG save leaves out cLLI,
 * which states the light levels of the pixels the file arrived with, once a
 * frame's raster has been changed (see the PNG format page, "cLLI after an
 * edit"). To read pixels, use gimg_raster_pixels_const(), which changes
 * nothing.
 */
GIMG_API void * gimg_raster_pixels(GIMG_Raster * raster);
GIMG_API const void * gimg_raster_pixels_const(const GIMG_Raster * raster);

/**
 * @brief Bytes per pixel for packed/interleaved format.
 * @return Bytes per pixel or 0 if format is NULL, has no channels, or is
 *   planar.
 */
GIMG_API size_t gimg_raster_bytes_per_pixel(const GIMG_Pixel_Format * format);

/**
 * @brief Allocator used by this raster (for shared allocations, e.g. in ops).
 */
GIMG_API const GIMG_Allocator * gimg_raster_allocator(const GIMG_Raster * raster);

/**
 * @brief Get color info (primaries, transfer, ICC). Returns default (unknown) if never set.
 */
GIMG_API const GCOL_Color_Info * gimg_raster_color_info_const(
    const GIMG_Raster * raster);

/** @} */

/**
 * @brief Set color info on the raster. If @a info->icc_size > 0, the library
 * copies the ICC bytes and owns them (freed with the raster). Like
 * gimg_raster_pixels(), a change to the raster: a loaded JPEG's thumbnail
 * item is then written from its raster, not as the file's own bytes.
 *
 * **A description that cannot be one is refused**, by the rule every
 * operation reads a raster's description with (see ::gimg_ops_transform_color
 * and \ref api_options_color_info "Color info"): a chromaticity with y not above zero or
 * not finite, three primaries on one line, a white on the line through two, a
 * GAMMA or PARAMETRIC exponent outside 0.01 to 100, any number that is not
 * finite, an enum past its values, an `icc_size` with no `icc_bytes` or bytes
 * with no size, a negative luminance or a stated black not below a stated
 * white; and profile bytes that are not an ICC profile, a damaged profile, or
 * a matrix/TRC profile whose white, colorants or curves are any of those (the
 * profile is parsed to find out; one libs/color parses but does not
 * implement, or one past its default limits, is kept). The linked path is not
 * judged. So a raster never holds such a description, and every operation's
 * own check of one is an invariant. Until 2026-11-30 any description was
 * stored, and the operations that read it answered GIMG_ERR_INVALID.
 *
 * @return GIMG_OK; GIMG_ERR_OOM (the profile's copy, or the memory to parse
 *   it), the raster's description then as it was; or GIMG_ERR_INVALID for a
 *   NULL @p raster or @p info and for a description that cannot be one, the
 *   raster's description then as it was.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_raster_set_color_info(GIMG_Raster * raster,
    const GCOL_Color_Info * info);

/**
 * @brief Copy a raster: same dimensions and format, new owned buffer (library
 * stride). Pixel data is copied row-by-row (source stride respected). Color
 * info is copied if set on the source. Uses default allocator.
 * @param src Source raster (not modified).
 * @param out_raster On success, new raster; caller owns it.
 * @return GIMG_OK, GIMG_ERR_UNSUPPORTED (e.g. planar format), GIMG_ERR_OOM,
 *   or GIMG_ERR_INVALID for a NULL @p src or @p out_raster.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_raster_copy(const GIMG_Raster * src,
    GIMG_Raster ** out_raster);

/**
 * @brief Copy a raster with a specific allocator. Same semantics as
 * gimg_raster_copy, and the same results; the new raster and its buffer use
 * @a allocator (NULL = default).
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_raster_copy_with_allocator(
    const GIMG_Allocator * allocator, const GIMG_Raster * src,
    GIMG_Raster ** out_raster);

/**
 * @brief As gimg_raster_copy(), held to @p limits: a source of more than
 * max_decoded_pixels pixels, or a copy (the raster record, the pixels and a
 * copied ICC profile) that would take the call past max_memory, is
 * GIMG_ERR_LIMIT with @a out_raster NULL. See gimg_raster_create_with_limits().
 * @param limits NULL for none, which is gimg_raster_copy().
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_raster_copy_with_limits(const GIMG_Limits * limits,
    const GIMG_Raster * src, GIMG_Raster ** out_raster);

/**
 * @brief As gimg_raster_copy_with_limits(), with a specific allocator (NULL =
 * default).
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_raster_copy_with_allocator_and_limits(
    const GIMG_Allocator * allocator, const GIMG_Limits * limits,
    const GIMG_Raster * src, GIMG_Raster ** out_raster);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GIMG_RASTER_H
