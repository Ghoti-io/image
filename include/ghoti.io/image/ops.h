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
 * Basic operations: orientation, pixel format conversion, alpha (spec §8).
 *
 * **Alpha form.** An RGBA raster records whether its color channels are
 * straight or premultiplied (GIMG_Pixel_Format::alpha_form), and each
 * operation here states which it accepts:
 *
 * - gimg_alpha_premultiply() takes STRAIGHT and leaves PREMULTIPLIED;
 *   gimg_alpha_unpremultiply() takes PREMULTIPLIED and leaves STRAIGHT.  Each
 *   refuses the other form with GIMG_ERR_UNSUPPORTED and leaves the pixels
 *   untouched.
 * - gimg_ops_composite() with GIMG_COMPOSITE_OVER, gimg_ops_resize() and
 *   gimg_ops_transform_color() take STRAIGHT (or no alpha) and refuse
 *   PREMULTIPLIED with GIMG_ERR_UNSUPPORTED.  gimg_ops_composite() also
 *   requires the two rasters to have the same form.
 * - Operations that only move or copy samples (orientation, the mirrors and
 *   quarter turns, crop, a same-format gimg_ops_convert_pixel_format(),
 *   gimg_ops_convert_bit_depth()) accept either form and give the result the
 *   source's form.
 * - gimg_ops_raster_equal() treats two rasters of different forms as unequal.
 *
 * **Memory.** A direct call is held to nothing unless the caller says so, and
 * the caller says so with a GIMG_Limits, which reaches every operation here
 * that allocates:
 *
 * - the operations that take an options struct carry it as the struct's last
 *   field, `limits` (GIMG_Resize_Options, GIMG_Color_Transform_Options,
 *   GIMG_Quantize_Options: it also bounds gimg_ops_palette_build());
 * - the others have a `_with_limits` variant that takes it as the final
 *   argument: gimg_ops_apply_orientation(), the mirrors and quarter turns,
 *   gimg_ops_crop(), the two conversions, gimg_ops_palette_from_raster(),
 *   gimg_ops_palette_apply() and gimg_ops_count_colors().
 *
 * The limits are read as a load reads them. GIMG_Limits.max_memory is the most
 * the call may hold live at once in blocks it takes - the raster it makes, and
 * the working set beside it (the resampler's coefficient tables, the
 * quantizer's histogram, a transposed copy for a quarter turn) - counted from
 * the allocation that takes a block to the one that frees it, in the memory
 * scope that gimg_doc_load() and gimg_item_decode() use. The source raster is
 * the caller's and is not counted. GIMG_Limits.max_decoded_pixels is the most
 * pixels a raster the call makes (or, for an in-place orientation, rebuilds)
 * may have; the check is made as soon as the arguments are known to be
 * well-formed, before the operation looks at the format. A zero field is the
 * library default for it, and GIMG_LIMIT_NONE lifts it (the other three fields
 * describe files and are not read). Past either cap the call returns
 * GIMG_ERR_LIMIT, nothing leaks, @a out_raster is NULL, and a raster operated
 * on in place is as it was.
 *
 * An options struct or a GIMG_Limits not made by its initialiser is refused
 * with GIMG_ERR_INVALID (see \ref GIMG_STRUCT_HEADER_INIT): an options struct
 * before anything else is read, the limits after the other arguments have been
 * checked; in both cases before anything is allocated or changed.
 *
 * **Arguments.** Every operation here refuses an argument it cannot use with
 * GIMG_ERR_INVALID, before it allocates, changes or limits anything: a NULL
 * raster, out-parameter, format or palette; a zero size; a rectangle that
 * leaves its raster; an enum value outside its enum; two arguments the
 * operation needs to agree that do not. An @a out_raster that is not NULL is
 * set to NULL first. GIMG_ERR_UNSUPPORTED is the answer for a well-formed
 * request in a pixel format the operation does not handle. Until 2026-11 most
 * of these arguments were refused with GIMG_ERR_INTERNAL, which says the
 * library is at fault.
 *
 * With no limits (a NULL pointer, or an options struct whose `limits` is NULL
 * as gimg_resize_options_default() leaves it) nothing changes: the raster is
 * the size the caller asked for and the working set is whatever the operation
 * needs, unbounded by the library, because a caller may legitimately transform
 * a very large raster. Every allocation goes through the library's allocation
 * path and the raster's own allocator, and every operation unwinds without a
 * leak when one is refused. When a load, a decode or a save calls an
 * operation (an orientation applied at decode, the straight copy of a
 * premultiplied raster at save), it runs inside that call's memory scope and is
 * counted against that call's cap; limits given to the operation then tighten
 * the cap for the call and never loosen the scope around it.
 *
 * gimg_ops_composite(), gimg_alpha_premultiply(), gimg_alpha_unpremultiply()
 * and gimg_ops_raster_equal() work in place or read only and allocate nothing,
 * so they have no limits to take.
 */

#ifndef GHOTI_IO_GIMG_OPS_H
#define GHOTI_IO_GIMG_OPS_H

#include <ghoti.io/image/core.h>
#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Apply orientation to raster (from metadata or explicit value).
 * @param raster Raster to transform (in-place).
 * @param orientation Source orientation (e.g. from GIMG_META_COMMON).
 * @return GIMG_OK; GIMG_ERR_UNSUPPORTED for a borrowed raster, whose buffer
 *   this cannot replace, or a format with no whole-byte pixel;
 *   GIMG_ERR_LIMIT if the turned buffer's size overflows; GIMG_ERR_OOM; or
 *   GIMG_ERR_INVALID for a NULL @p raster or an @p orientation outside
 *   GIMG_Orientation (GIMG_ERR_UNSUPPORTED until 2026-11, though every
 *   orientation in it is implemented). A refusal leaves the raster as it was.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_apply_orientation(
    GIMG_Raster * raster, GIMG_Orientation orientation);

/**
 * @brief As gimg_ops_apply_orientation(), held to @p limits (see the Memory
 * note at the top of this file).
 *
 * The identity orientations (UNKNOWN and NORMAL) do nothing and are never
 * refused. The others rewrite the pixels, and a raster of more than
 * max_decoded_pixels is refused with GIMG_ERR_LIMIT, as is a call that would
 * hold more than max_memory live (the turned copy for a quarter turn or a
 * diagonal mirror, a row buffer for a half turn). A refusal leaves the raster
 * as it was.
 * @param limits NULL for none, which is gimg_ops_apply_orientation().
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_apply_orientation_with_limits(
    GIMG_Raster * raster, GIMG_Orientation orientation,
    const GIMG_Limits * limits);

/** @name Mirrors and quarter turns
 *
 * These are the six transforms of CIPA DC-008 Table 6 that actually move
 * pixels, under the names a caller reaches for. Each forwards to
 * gimg_ops_apply_orientation(); there is one implementation, not two, because
 * two copies of one index remap drift apart.
 *
 * All six work in place on any format whose pixel is a whole number of bytes.
 * The four that exchange the axes rebuild the buffer, so the raster's
 * dimensions and stride change while the pointer stays valid. Each returns
 * what gimg_ops_apply_orientation() returns for its orientation.
 * @{
 */

/** @brief Mirror left to right. */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_flip_horizontal(GIMG_Raster * raster);
/** @brief Mirror top to bottom. */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_flip_vertical(GIMG_Raster * raster);
/** @brief Turn a quarter clockwise; width and height exchange. */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_rotate_90_cw(GIMG_Raster * raster);
/** @brief Turn a quarter anticlockwise; width and height exchange. */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_rotate_90_ccw(GIMG_Raster * raster);
/** @brief Turn a half. */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_rotate_180(GIMG_Raster * raster);

/** @brief As gimg_ops_flip_horizontal(), held to @p limits (NULL for none). */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_flip_horizontal_with_limits(
    GIMG_Raster * raster, const GIMG_Limits * limits);
/** @brief As gimg_ops_flip_vertical(), held to @p limits (NULL for none). */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_flip_vertical_with_limits(
    GIMG_Raster * raster, const GIMG_Limits * limits);
/** @brief As gimg_ops_rotate_90_cw(), held to @p limits (NULL for none). */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_rotate_90_cw_with_limits(
    GIMG_Raster * raster, const GIMG_Limits * limits);
/** @brief As gimg_ops_rotate_90_ccw(), held to @p limits (NULL for none). */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_rotate_90_ccw_with_limits(
    GIMG_Raster * raster, const GIMG_Limits * limits);
/** @brief As gimg_ops_rotate_180(), held to @p limits (NULL for none). */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_rotate_180_with_limits(
    GIMG_Raster * raster, const GIMG_Limits * limits);
/** @} */

/** @brief How a source raster is combined with what is already there. */
typedef enum {
  /** Replace. The destination under the source is discarded. */
  GIMG_COMPOSITE_SOURCE = 0,
  /**
   * Porter-Duff "over": the source covers the destination in proportion to
   * its own alpha. Requires an RGBA format at 8 or 16 bits - a format with no
   * alpha has not said what covers what, and nothing would distinguish the
   * result from a plain copy.
   */
  GIMG_COMPOSITE_OVER
} GIMG_Composite_Op;

/**
 * @brief Draw @p src onto @p dst at an offset, in place.
 *
 * The offsets are **signed**, and the source is clipped to the destination, so
 * a source may hang off any edge. One lying entirely outside is not an error:
 * it draws nothing and returns GIMG_OK, because a frame scrolled off the
 * canvas is an ordinary thing for an animation to do.
 *
 * The two rasters must have **the same pixel format**. Converting on the
 * caller's behalf would change an image's colour without being asked, which
 * nothing else here does either; convert first with
 * gimg_ops_convert_pixel_format() or gimg_ops_convert_bit_depth().
 *
 * GIMG_COMPOSITE_SOURCE works for any format whose pixel is a whole number of
 * bytes. GIMG_COMPOSITE_OVER needs RGBA at 8 or 16 bits.
 *
 * Alpha is straight, not premultiplied, on the way in and on the way out;
 * OVER refuses a premultiplied destination (GIMG_ERR_UNSUPPORTED), and the
 * two rasters must have the same alpha form.
 * Where the result is wholly transparent the colour channels are set to zero
 * rather than left holding the destination's, so that compositing the same
 * source over two different destinations gives the same bytes wherever
 * nothing is visible.
 *
 * @param dst Destination raster, modified in place.
 * @param src Source raster.
 * @param x Horizontal offset of the source's left edge within @p dst.
 * @param y Vertical offset of the source's top edge within @p dst.
 * @param op Which combination to perform.
 * @return GIMG_OK (including when the source lies entirely outside);
 *   GIMG_ERR_INVALID for a null argument, @p src and @p dst the same raster,
 *   rasters of different formats or alpha forms, or an @p op outside
 *   GIMG_Composite_Op (until 2026-11 GIMG_ERR_INTERNAL, an overlapping copy,
 *   and GIMG_ERR_UNSUPPORTED for the last two); GIMG_ERR_UNSUPPORTED for a
 *   format with no whole-byte pixel, or OVER without alpha, at a depth other
 *   than 8 or 16, or onto a premultiplied destination.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_composite(GIMG_Raster * dst,
    const GIMG_Raster * src, int32_t x, int32_t y, GIMG_Composite_Op op);

/**
 * @brief How the samples between two pixels are combined when resizing.
 *
 * These are kernels in one separable resampler rather than five different
 * algorithms, and the choice between them is **semantic, not aesthetic**.
 * GIMG_FILTER_NEAREST returns a sample that was in the source; every other
 * entry returns a weighted average, which is a value that was not. For a mask,
 * an index map, or anything whose samples are labels, the average of two of
 * them is not a label, and only NEAREST is correct.
 *
 * When an axis is reduced, every filter but NEAREST is stretched by the
 * reduction ratio so that it averages over the whole source region feeding one
 * destination pixel. Without that a downscale is a decimation.
 */
typedef enum {
  /**
   * The library's general-purpose choice: currently GIMG_FILTER_CATMULL_ROM.
   *
   * It is the zero value, so options made by GIMG_RESIZE_OPTIONS_INIT or
   * gimg_resize_options_default() mean "pick well for me" rather than
   * selecting a filter by accident.
   *
   * **This is a pinned alias, not a judgement free to drift.** An AUTO that
   * changed kernel between releases would change the bytes a caller gets for
   * unchanged input, where only a comparison against an old output would find
   * it. Changing what it maps to is a behaviour change and is treated as one.
   *
   * **AUTO never selects NEAREST.** Nothing about a raster distinguishes
   * samples that are colours from samples that are labels, and deciding it
   * from the picture's contents is the judgement that keeps
   * gimg_ops_quantize() outside the codecs. A caller whose samples are labels
   * names the filter.
   */
  GIMG_FILTER_AUTO = 0,
  /** Take the nearest source sample. Never averages, never invents a value. */
  GIMG_FILTER_NEAREST,
  /**
   * Unweighted mean of the source region. At an integer reduction this is the
   * exact area average, which is what a thumbnail usually wants. Note that at
   * ratios near 1:1 its support covers a single sample, so it behaves as
   * NEAREST does - it is a filter for reducing by a real factor, not for
   * trimming a few pixels.
   */
  GIMG_FILTER_BOX,
  /** Linear interpolation; a tent kernel of radius 1. */
  GIMG_FILTER_TRIANGLE,
  /** The a = -0.5 cubic: sharper than TRIANGLE, and interpolating. */
  GIMG_FILTER_CATMULL_ROM,
  /** Windowed sinc of radius 3. The sharpest here, and the one that rings. */
  GIMG_FILTER_LANCZOS3,
  GIMG_FILTER_COUNT
} GIMG_Resample_Filter;

/**
 * @brief Which values the resampler averages.
 */
typedef enum {
  /**
   * Average the stored values as they are. This is what Pillow, ImageMagick's
   * default, GdkPixbuf and browsers do, and it is the only setting under
   * which this library's output can be compared with theirs.
   */
  GIMG_RESAMPLE_SPACE_ENCODED = 0,
  /**
   * Linearize, average, re-encode. More nearly correct - averaging non-linear
   * values darkens - and **opt-in**. The curve comes from the raster's
   * GCOL_Color_Info via libs/color: sRGB, BT.1886, PQ, HLG, a plain gamma, a
   * complete parametric, a table, or a curve for each channel. An unstated
   * transfer is still the caller's assertion of sRGB; GCOL_Color_Info is not
   * consulted to *infer* one, for the same reason the CMYK conversion refuses
   * to guess a polarity.
   *
   * A raster cannot hold a GCOL_Color_Info that cannot be a description -
   * GAMMA without a positive gamma_value, PARAMETRIC without a positive g
   * term, or anything else ::gimg_ops_transform_color refuses as one:
   * ::gimg_raster_set_color_info refuses it with GIMG_ERR_INVALID and the
   * decoders leave it out of what they load. The resize checks it again as
   * defence, and finding one is GIMG_ERR_INTERNAL (an unusable transfer was
   * GIMG_ERR_UNSUPPORTED until 2026-11, then GIMG_ERR_INVALID until the
   * setter judged descriptions on 2026-11-30). A channel
   * model that is not light (CMYK, UNKNOWN) is refused with
   * GIMG_ERR_UNSUPPORTED: the curve says something about display-referred
   * colour and those samples are not that.
   *
   * The primaries are not consulted at all: linearisation is per-channel and
   * depends on the transfer curve alone, so a Display P3 raster - whose
   * transfer *is* sRGB's - is resampled here correctly and is not refused.
   */
  GIMG_RESAMPLE_SPACE_LINEAR
} GIMG_Resample_Space;

/** @brief Options for gimg_ops_resize(). */
typedef struct {
  uint32_t struct_size;  ///< Header; see \ref GIMG_STRUCT_HEADER_INIT.
  uint32_t struct_magic; ///< Header: ::GIMG_RESIZE_OPTIONS_MAGIC.
  GIMG_Resample_Filter filter; ///< Default GIMG_FILTER_AUTO.
  GIMG_Resample_Space space;   ///< Default GIMG_RESAMPLE_SPACE_ENCODED.
  /** Zero; room to grow. A byte other than zero is refused with
   * GIMG_ERR_INVALID (until 2026-11-30 it was ignored). */
  uint8_t _reserved[8];
  /**
   * Hold the resize to these limits (see the Memory note at the top of this
   * file): max_decoded_pixels bounds the destination, max_memory the
   * destination and the resampler's tables and passes together. NULL, which
   * gimg_resize_options_default() sets, is no limit. Read during the call and
   * not kept.
   */
  const GIMG_Limits * limits;
} GIMG_Resize_Options;

/** GIMG_Resize_Options.struct_magic. */
#define GIMG_RESIZE_OPTIONS_MAGIC 0x47494D06u

/**
 * @brief A GIMG_Resize_Options initialiser, for a declaration: the header
 * set, every other field zero, its default. Set the fields you want
 * afterwards.
 */
#define GIMG_RESIZE_OPTIONS_INIT                                               \
  GIMG_STRUCT_HEADER_INIT(GIMG_Resize_Options, GIMG_RESIZE_OPTIONS_MAGIC)

/**
 * @brief Fill @p options with the defaults: the header, and every other field
 * zero (GIMG_FILTER_AUTO, GIMG_RESAMPLE_SPACE_ENCODED, no limits). A call
 * handed a GIMG_Resize_Options not made by this or by
 * GIMG_RESIZE_OPTIONS_INIT returns GIMG_ERR_INVALID (see
 * \ref GIMG_STRUCT_HEADER_INIT).
 * @param options Struct to initialise, or NULL (nothing is done).
 * @param struct_size `sizeof *options` as the caller compiled it; the
 *   gimg_resize_options_default() macro passes it.
 */
GIMG_API void gimg_resize_options_init(
    GIMG_Resize_Options * options, size_t struct_size);

/** @brief gimg_resize_options_init() with the caller's `sizeof`. */
#define gimg_resize_options_default(options)                                   \
  gimg_resize_options_init((options), sizeof *(options))

/**
 * @brief Resample a raster to a new size.
 *
 * Supported: GIMG_CHANNEL_GRAY, GIMG_CHANNEL_RGBA, GIMG_CHANNEL_CMYK and
 * GIMG_CHANNEL_UNKNOWN, interleaved, at 8, 12 or 16 bits per channel with
 * every channel the same width - the same matrix gimg_ops_convert_bit_depth()
 * declares. Anything else returns GIMG_ERR_UNSUPPORTED, GIMG_CHANNEL_INDEXED
 * included: the average of two palette indices is not a palette index, so a
 * caller resizes the colour form and calls gimg_ops_quantize() afterwards.
 *
 * **RGBA is filtered premultiplied.** Averaging straight alpha lets a
 * transparent pixel contribute its colour to opaque neighbours, so edges
 * against transparency pick up a halo of whatever was hiding underneath.
 * The source is not modified; the premultiplication happens on the way into
 * the filter and is undone on the way out.
 *
 * The result carries the source's GCOL_Color_Info, embedded profile included.
 *
 * @param src Source raster.
 * @param dst_width Target width; must be above zero.
 * @param dst_height Target height; must be above zero.
 * @param options Filter and colour space; NULL means the defaults.
 * @param out_raster On success, a new raster; the caller owns it. Set to NULL
 *   on every failure.
 * @return GIMG_OK; GIMG_ERR_INVALID, before anything is read, for a null
 *   @p src or @p out_raster, a zero dimension (both GIMG_ERR_INTERNAL until
 *   2026-11), @p options not made by its initialiser, or a `filter` or
 *   `space` its enum does not define; GIMG_ERR_INVALID under
 *   GIMG_RESAMPLE_SPACE_LINEAR for a raster whose colour description cannot
 *   be one; GIMG_ERR_UNSUPPORTED for a format outside the above;
 *   GIMG_ERR_LIMIT if the coefficient table overflows or @a options->limits
 *   refuses the result or its working set; GIMG_ERR_OOM.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_resize(const GIMG_Raster * src,
    uint32_t dst_width, uint32_t dst_height,
    const GIMG_Resize_Options * options, GIMG_Raster ** out_raster);

/**
 * @brief Cut a rectangle out of a raster.
 *
 * The rectangle is given in pixels from the top-left corner and must lie
 * wholly inside the source; a rectangle that leaves it, or one of zero width
 * or height, returns GIMG_ERR_INVALID rather than being clamped to fit (it
 * returned GIMG_ERR_INTERNAL until 2026-11).
 * Silently returning a smaller image than was asked for is the kind of
 * accommodation that hides an off-by-one in the caller's arithmetic for as
 * long as nobody checks the dimensions.
 *
 * No sample is interpreted, only moved, so this works for **any** format
 * whose pixel occupies a whole number of bytes - every channel model, every
 * depth, planar or interleaved. That is wider than gimg_ops_resize() reaches,
 * which has to know what a sample means in order to average two of them.
 *
 * The result carries the source's GCOL_Color_Info, embedded profile included:
 * showing less of a picture does not change what its samples mean.
 *
 * To mirror or rotate instead, use gimg_ops_apply_orientation(), which
 * implements all eight of the CIPA DC-008 Table 6 transforms.
 *
 * @param src Source raster.
 * @param x Left edge of the rectangle, in pixels.
 * @param y Top edge of the rectangle, in pixels.
 * @param width Width of the rectangle; must be above zero.
 * @param height Height of the rectangle; must be above zero.
 * @param out_raster On success, a new raster holding the rectangle; the
 *   caller owns it. Set to NULL on every failure.
 * @return GIMG_OK; GIMG_ERR_INVALID for a null argument or a rectangle that
 *   is empty or does not lie inside the source; GIMG_ERR_UNSUPPORTED for a
 *   format with no whole-byte pixel size; GIMG_ERR_LIMIT if the row length
 *   overflows; GIMG_ERR_OOM.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_crop(const GIMG_Raster * src, uint32_t x,
    uint32_t y, uint32_t width, uint32_t height, GIMG_Raster ** out_raster);

/**
 * @brief As gimg_ops_crop(), held to @p limits: the rectangle may not have
 * more than max_decoded_pixels pixels and the call may not hold more than
 * max_memory live. GIMG_ERR_LIMIT, with @a out_raster NULL, when it would. A
 * rectangle that is empty or leaves the source is GIMG_ERR_INVALID whatever
 * the limits say (until 2026-11 one too large for them was GIMG_ERR_LIMIT).
 * @param limits NULL for none, which is gimg_ops_crop().
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_crop_with_limits(const GIMG_Raster * src,
    uint32_t x, uint32_t y, uint32_t width, uint32_t height,
    GIMG_Raster ** out_raster, const GIMG_Limits * limits);

/**
 * @brief Convert pixel format: a same-format copy, gray to RGBA, or CMYK to RGBA.
 *
 * **Gray to RGBA** at the same sample width (GRAY8/12/16 to RGBA8/12/16)
 * gives (v, v, v, full scale): lossless, opaque, and the only reading there
 * is. The result keeps the source's GCOL_Color_Info unless that holds an ICC
 * profile or a linked profile path, which describe one gray channel and would
 * mislabel three; for those, run ::gimg_ops_transform_color to an RGB space.
 *
 * A **same-format** conversion copies the samples, and the result carries the
 * source's GCOL_Color_Info, profile included: copying samples does not change
 * what they mean.
 *
 * **CMYK to RGBA** at the same sample width (CMYK8 to RGBA8, CMYK12 to
 * RGBA12, CMYK16 to RGBA16) performs the naive conversion: each ink is taken
 * as an independent multiplicative filter over white, so a channel is the
 * product of its own colourant and the black, rounded to nearest. This exists
 * because neither PNG nor BMP has CMYK, so without it a four-component JPEG
 * could not be converted into anything at all.
 *
 * It is **not colorimetric**. A colorimetric conversion runs the samples
 * through the source profile and a destination via ::gimg_ops_transform_color.
 * This path stays the naive one so it continues to agree with Pillow and
 * libjpeg-based tools byte for byte on every CMYK and YCCK fixture in
 * tests/data/jpeg.
 *
 * The source's `cmyk_polarity` must say which way round the samples are:
 * GCOL_CMYK_POLARITY_UNKNOWN returns GIMG_ERR_UNSUPPORTED rather than a
 * guess, because the two readings are negatives of each other and the wrong
 * one gives a plausible but inverted picture. The JPEG decoder always states
 * it. A source cannot hold a GCOL_Color_Info that cannot be a description (a
 * polarity past its enum, or anything else ::gimg_ops_transform_color refuses
 * as one): ::gimg_raster_set_color_info refuses it. The conversion checks it
 * again as defence, and finding one is GIMG_ERR_INTERNAL (a polarity past the
 * enum was GIMG_ERR_UNSUPPORTED, as unstated, until 2026-11, then
 * GIMG_ERR_INVALID until 2026-11-30).
 *
 * The result is **opaque** and carries **no** GCOL_Color_Info: what the source
 * said described four ink amounts, and none of it - an embedded profile least
 * of all - is true of the three-channel result.
 *
 * No writer performs this conversion on your behalf. Saving a CMYK raster as
 * a PNG or a BMP still returns GIMG_ERR_UNSUPPORTED, so the library never
 * changes an image's colour without being asked.
 *
 * @param src Source raster.
 * @param dst_format Target format descriptor.
 * @param out_raster On success, new raster in target format.
 * @return GIMG_OK, or GIMG_ERR_UNSUPPORTED for any other pair of formats, for
 *   a CMYK source with no stated polarity, or for a width change (that is
 *   gimg_ops_convert_bit_depth's job); GIMG_ERR_LIMIT; GIMG_ERR_OOM;
 *   GIMG_ERR_INVALID for a null argument or a @p dst_format that describes
 *   no raster, refused as gimg_raster_create() refuses it (until 2026-11 the
 *   first was GIMG_ERR_INTERNAL and the second GIMG_ERR_UNSUPPORTED), and for
 *   a CMYK source whose colour description cannot be one.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_convert_pixel_format(const GIMG_Raster * src,
    const GIMG_Pixel_Format * dst_format, GIMG_Raster ** out_raster);

/**
 * @brief As gimg_ops_convert_pixel_format(), held to @p limits: a source of
 * more than max_decoded_pixels pixels, or a result that would take the call
 * past max_memory, is GIMG_ERR_LIMIT with @a out_raster NULL.
 * @param limits NULL for none, which is gimg_ops_convert_pixel_format().
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_convert_pixel_format_with_limits(
    const GIMG_Raster * src, const GIMG_Pixel_Format * dst_format,
    GIMG_Raster ** out_raster, const GIMG_Limits * limits);

/**
 * @brief Convert raster bit depth (8, 12, or 16 bits per channel). Same
 * channel model and count; uses library bit-depth conversion (bitshift/clamp).
 *
 * Supported: GRAY, RGBA and CMYK at 8/12/16, and a raster of unnamed channels
 * (GIMG_CHANNEL_UNKNOWN) at any count. Other channel models, a source whose
 * channels are not all the same width, and any depth but 8, 12 or 16 return
 * GIMG_ERR_UNSUPPORTED. A null argument, or a @p dst_bits of 0, is
 * GIMG_ERR_INVALID (GIMG_ERR_INTERNAL and GIMG_ERR_UNSUPPORTED until 2026-11).
 *
 * The result carries the source's GCOL_Color_Info, profile included: a sample
 * restated at a different precision still means what it meant.
 *
 * @param src Source raster (8-, 12-, or 16-bit per channel).
 * @param dst_bits Target bits per channel (8, 12, or 16).
 * @param out_raster On success, new raster in target bit depth; caller owns it.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_convert_bit_depth(const GIMG_Raster * src,
    uint8_t dst_bits, GIMG_Raster ** out_raster);

/**
 * @brief As gimg_ops_convert_bit_depth(), held to @p limits: GIMG_ERR_LIMIT,
 * with @a out_raster NULL, for a source of more than max_decoded_pixels pixels
 * or a result past max_memory.
 * @param limits NULL for none, which is gimg_ops_convert_bit_depth().
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_convert_bit_depth_with_limits(
    const GIMG_Raster * src, uint8_t dst_bits, GIMG_Raster ** out_raster,
    const GIMG_Limits * limits);

/**
 * @brief Options for ::gimg_ops_transform_color.
 *
 * @a dest must state a usable destination: an ICC profile (`icc_bytes`), or
 * primaries, white point and transfer (a white point and a transfer and no
 * primaries for gray), and for a CMYK profile a ::GCOL_CMYK_Polarity. One that
 * does not is the caller's mistake, refused with GIMG_ERR_INVALID; see
 * ::gimg_ops_transform_color. Intent defaults to relative
 * colorimetric. @a flags are passed to libs/color (::GCOL_TRANSFORM_CLIP,
 * ::GCOL_TRANSFORM_BPC, ::GCOL_TRANSFORM_TONE_MAP,
 * ::GCOL_TRANSFORM_NEGATIVE_UNMIRRORED, ::GCOL_TRANSFORM_TETRAHEDRAL).
 */
typedef struct {
  uint32_t struct_size;  ///< Header; see \ref GIMG_STRUCT_HEADER_INIT.
  uint32_t struct_magic; ///< Header: ::GIMG_COLOR_TRANSFORM_OPTIONS_MAGIC.
  GCOL_Color_Info dest;           ///< Destination colour description.
  GCOL_Rendering_Intent intent;   ///< Rendering intent; defaults to relative colorimetric.
  uint32_t flags;                 ///< GCOL_TRANSFORM_* flags passed to libs/color.
  /** Zero; room to grow. A byte other than zero is refused with
   * GIMG_ERR_INVALID (until 2026-11-30 it was ignored). */
  uint8_t _reserved[8];
  /**
   * Hold the transform to these limits (see the Memory note at the top of this
   * file): max_decoded_pixels bounds the result, max_memory the result, the
   * row buffers and the blocks libs/color builds for the transform, which are
   * taken through the library's allocation path. NULL, which the default
   * functions set, is no limit. Read during the call and not kept.
   */
  const GIMG_Limits * limits;
} GIMG_Color_Transform_Options;

/** GIMG_Color_Transform_Options.struct_magic. */
#define GIMG_COLOR_TRANSFORM_OPTIONS_MAGIC 0x47494D07u

/**
 * @brief Set the header, zero the rest, default dest, relative colorimetric,
 * flags 0, no limits.
 *
 * Dest starts UNKNOWN — call ::gimg_color_transform_options_srgb or fill
 * @a dest before transforming. There is no initialiser macro: the default
 * destination is libs/color's, which only a call can fill in. A call handed a
 * GIMG_Color_Transform_Options not made by this or by
 * gimg_color_transform_options_srgb() returns GIMG_ERR_INVALID (see
 * \ref GIMG_STRUCT_HEADER_INIT).
 * @param options Struct to initialise, or NULL (nothing is done).
 * @param struct_size `sizeof *options` as the caller compiled it; the
 *   gimg_color_transform_options_default() macro passes it.
 */
GIMG_API void gimg_color_transform_options_init(
    GIMG_Color_Transform_Options * options, size_t struct_size);

/** @brief gimg_color_transform_options_init() with the caller's `sizeof`. */
#define gimg_color_transform_options_default(options)                          \
  gimg_color_transform_options_init((options), sizeof *(options))

/**
 * @brief The defaults plus dest = IEC 61966-2.1 sRGB (display-referred RGB).
 *
 * The common "make this displayable" request. Relative colorimetric, flags 0.
 * @param options Struct to initialise, or NULL (nothing is done).
 * @param struct_size As for gimg_color_transform_options_init(); the
 *   gimg_color_transform_options_srgb() macro passes it.
 */
GIMG_API void gimg_color_transform_options_init_srgb(
    GIMG_Color_Transform_Options * options, size_t struct_size);

/** @brief gimg_color_transform_options_init_srgb() with the caller's
 * `sizeof`. */
#define gimg_color_transform_options_srgb(options)                             \
  gimg_color_transform_options_init_srgb((options), sizeof *(options))

/**
 * @brief Convert samples from the raster's colour space into @p options->dest.
 *
 * Load and save still only carry colour. This is the explicit CMM step,
 * matching Pillow ImageCms / WIC / ImageMagick `-profile`: nothing moves
 * until the caller asks.
 *
 * Source is taken from the raster's ::GCOL_Color_Info. Embedded (or
 * resolver-supplied) `icc_bytes` are parsed and used; otherwise stated
 * primaries, white and transfer feed the matrix path. Untagged CMYK, and
 * RGB with neither a profile nor a complete description, are refused rather
 * than guessed.
 *
 * Sources: RGBA, gray and CMYK at 8, 12 and 16 bits, and RGBA and gray as
 * 32-bit float. The result keeps the source's depth - 16 bits in, 16 out,
 * float in, float out - in the destination's model: RGBA for an RGB
 * destination (alpha copied from an RGBA source, opaque otherwise), gray
 * for a gray destination (a gray profile, or a description with a white
 * and a transfer and no primaries), CMYK for a CMYK destination profile.
 * It carries @a options->dest.
 *
 * Float results are not clipped: light above the destination's white and
 * colour outside its gamut come out as the numbers they are, unless
 * @a options->flags has ::GCOL_TRANSFORM_CLIP. A negative value meets a curve
 * as libs/color states it (mirrored, or with
 * ::GCOL_TRANSFORM_NEGATIVE_UNMIRRORED as littleCMS does). Integer results
 * are clipped, because nothing else fits.
 *
 * A gray raster under an RGB description is that space's neutrals. Refused
 * with ::GIMG_ERR_UNSUPPORTED: CMYK sources without a stated
 * ::GCOL_CMYK_Polarity; colour samples under a gray profile; an RGBA source
 * with any alpha below opaque going to gray or CMYK, which have nowhere to
 * put it; a float source going to CMYK; premultiplied alpha.
 *
 * libs/color's answers are passed on as what they mean. What it does not
 * implement - an intent it has no tables or gamut map for, a LUT on both
 * sides - is GIMG_ERR_UNSUPPORTED. A description that cannot be one is
 * GIMG_ERR_INVALID: a chromaticity with y == 0 or one that is not finite,
 * three primaries on one line, a white on the line through two primaries, a
 * GAMMA exponent or a PARAMETRIC curve's exponent outside 0.01 to 100 (zero,
 * negative and not finite among them; libpng applies no gamma outside it),
 * any number in the description that
 * is not finite (read on the path taken or not: an unstated white, the
 * parametric terms beside a GAMMA transfer), a ::GCOL_Transfer,
 * ::GCOL_Reference, ::GCOL_Sample_Scale, ::GCOL_Rendering_Intent or
 * ::GCOL_CMYK_Polarity past its enum (whether or not the conversion reads it),
 * an `icc_size` with no `icc_bytes` or bytes with no size, a luminance that
 * is negative, a stated black luminance not below a stated white, profile
 * bytes that are not a profile, a damaged
 * profile (a size or a tag that does not fit), and a matrix/TRC profile whose
 * white, colorants or curve are any of those. In
 * @a options->dest that is the caller's mistake, GIMG_ERR_INVALID. The source
 * raster cannot hold one: ::gimg_raster_set_color_info refuses it with
 * GIMG_ERR_INVALID and the decoders leave it out of what they load, with a
 * recovery (\ref api_options_color_info "Color info"). The transform checks the source
 * again as defence, and finding one there is GIMG_ERR_INTERNAL (it was
 * GIMG_ERR_INVALID until the setter judged descriptions, 2026-11-30). Until
 * 2026-11 these were GIMG_ERR_UNSUPPORTED, a damaged profile
 * GIMG_ERR_CORRUPT, and a gamma of zero a conversion that applied no curve.
 *
 * @param src Source raster.
 * @param options Destination and intent; NULL is refused (no implied sRGB).
 * @param out_raster On success, a new raster; set to NULL on every failure.
 * @return GIMG_OK; GIMG_ERR_UNSUPPORTED as above, for a source that states
 *   no usable description (an untagged raster), and for a conversion
 *   libs/color does not implement; GIMG_ERR_OOM;
 *   GIMG_ERR_INVALID, before anything is read, for a NULL @p src, @p options
 *   or @p out_raster (GIMG_ERR_INTERNAL until 2026-11), @p options not made
 *   by its initialiser, an `intent` past GCOL_INTENT_COUNT or a `flags` bit
 *   that is not a ::GCOL_Transform_Flags value; GIMG_ERR_INVALID for a destination that does
 *   not state a usable one (neither a profile nor primaries, white and
 *   transfer, or for gray a white and a transfer; a CMYK profile with
 *   ::GCOL_CMYK_POLARITY_UNKNOWN; all
 *   GIMG_ERR_UNSUPPORTED until 2026-11) and for a destination description
 *   that cannot be one, as above; GIMG_ERR_INTERNAL for a source description
 *   that cannot be one, which the raster's setter makes impossible;
 *   GIMG_ERR_LIMIT when @a options->limits
 *   refuses the result or its working set.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_transform_color(const GIMG_Raster * src,
    const GIMG_Color_Transform_Options * options, GIMG_Raster ** out_raster);

/**
 * @brief Premultiply alpha (straight -> premultiplied) (spec §4.4).
 *
 * Accepts an RGBA8 raster whose alpha form is GIMG_ALPHA_STRAIGHT; on success
 * the form reads GIMG_ALPHA_PREMULTIPLIED.  An already-premultiplied raster is
 * refused rather than multiplied twice.
 * @param raster RGBA8 raster (in-place).
 * @return GIMG_OK, or GIMG_ERR_UNSUPPORTED if the format is not RGBA8 or the
 *   raster is not straight, or GIMG_ERR_INVALID for a NULL @p raster; the
 *   pixels are untouched in either case.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_alpha_premultiply(GIMG_Raster * raster);

/**
 * @brief Unpremultiply alpha (premultiplied -> straight).
 *
 * Accepts an RGBA8 raster whose alpha form is GIMG_ALPHA_PREMULTIPLIED; on
 * success the form reads GIMG_ALPHA_STRAIGHT.  A straight raster is refused.
 * @param raster RGBA8 raster (in-place).
 * @return GIMG_OK, or GIMG_ERR_UNSUPPORTED if the format is not RGBA8 or the
 *   raster is not premultiplied, or GIMG_ERR_INVALID for a NULL @p raster;
 *   the pixels are untouched in either case.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_alpha_unpremultiply(GIMG_Raster * raster);

/** @name Palettes and colour reduction
 *
 * Every format in this library that stores an image through a colour table -
 * GIF, palette PNG (PNG 11.2.2 colour type 3), palette BMP - caps that table
 * at 256 entries, and every one of their writers refuses an image with more
 * colours than that rather than deciding which to throw away.  That decision
 * lives here.
 *
 * **The reduced image is a raster, not a set of indices.**
 * gimg_ops_quantize() hands back a raster in the source's own pixel format
 * whose pixels happen to take at most @a max_colors distinct values.  Nothing
 * downstream has to learn a new type: a writer that already refuses a
 * 300,000-colour image and accepts a 256-colour one accepts this one, through
 * the same code path, having been told nothing.  Which is also what keeps the
 * codecs honest - they still never quantize, they are handed an image that is
 * already within budget, and a caller can see in their own code that colours
 * were discarded and by what.
 *
 * **An image already within budget comes back with its exact colours.**  That
 * is checked before anything is reduced, so quantizing is safe to call
 * unconditionally: below the limit it is a copy, and the palette it reports is
 * the one the writer would have built for itself.
 *
 * Building a palette and applying one are separate calls, because an animation
 * needs one table for every frame - quantizing frames independently gives each
 * its own colours and makes the animation shimmer.  gimg_ops_palette_build()
 * takes as many rasters as the caller has; gimg_ops_palette_apply() maps each
 * one onto the result.
 *
 * @{
 */

/** The largest colour table any format in this library can store. */
#define GIMG_PALETTE_MAX_ENTRIES 256u

/**
 * @brief A colour table: what a palette format stores, in one struct.
 *
 * Entries are RGBA8 whatever the source raster was, because that is what the
 * formats hold: a PNG `PLTE` entry is three 8-bit samples with its alpha in
 * `tRNS` (PNG 11.2.2, 11.3.2.1), a GIF Global or Local Color Table is three
 * 8-bit samples with one index designated transparent (89a 18, 23), and a BMP
 * palette entry is four bytes of which one is unused.
 *
 * A plain value with no allocation: it is small enough to pass by pointer and
 * copy by assignment, and a caller holding one does not have to remember to
 * free it.
 */
typedef struct {
  uint8_t entries[GIMG_PALETTE_MAX_ENTRIES][4]; ///< R, G, B, A per entry.
  uint16_t count;                               ///< Entries in use, 1 to 256.
  /** Zero; room to grow. A byte other than zero is refused with
   * GIMG_ERR_INVALID (until 2026-11-30 it was ignored). */
  uint8_t _reserved[6];
} GIMG_Palette;

/**
 * @brief How the colours to keep are chosen.
 */
typedef enum {
  /**
   * Median cut (Heckbert, SIGGRAPH 1982).  The colours present are put in one
   * box; the box worth splitting most is cut at the median of its longest
   * axis; repeat until there are as many boxes as entries wanted.  Each box
   * contributes the average of the colours in it, weighted by how many pixels
   * carry them.
   */
  GIMG_QUANTIZE_MEDIAN_CUT = 0,
  GIMG_QUANTIZE_METHOD_COUNT
} GIMG_Quantize_Method;

/**
 * @brief What to do with the difference between a pixel and the entry chosen
 * for it.
 */
typedef enum {
  /** Round each pixel to its nearest entry and discard the difference.
   * Flat regions stay flat; a gradient gets visible bands. */
  GIMG_DITHER_NONE = 0,
  /**
   * Floyd-Steinberg error diffusion: the difference is carried into the
   * neighbours not yet visited, 7/16 right, 3/16 down-left, 5/16 down, 1/16
   * down-right, scanning alternate rows in alternate directions so the
   * pattern does not drift.  Bands become texture.  It costs a nearest-entry
   * search per pixel rather than per distinct colour, which is the slower of
   * the two by roughly the ratio between them.
   */
  GIMG_DITHER_FLOYD_STEINBERG,
  GIMG_DITHER_COUNT
} GIMG_Dither;

/**
 * @brief What a colour reduction should do.
 *
 * GIMG_QUANTIZE_OPTIONS_INIT and gimg_quantize_options_default() ask for the
 * default of every field: 256 colours, median cut, no dithering.  Which is
 * also the reduction that changes an image already within budget not at all.
 */
typedef struct {
  uint32_t struct_size;  ///< Header; see \ref GIMG_STRUCT_HEADER_INIT.
  uint32_t struct_magic; ///< Header: ::GIMG_QUANTIZE_OPTIONS_MAGIC.
  /** Entries the palette may use, 1 to 256.  0 means 256.  A larger count is
   * GIMG_ERR_INVALID, as is a `method` or a `dither` its enum does not
   * define, before anything is read; nothing is clamped. */
  uint16_t max_colors;
  GIMG_Quantize_Method method; ///< How to choose them.
  GIMG_Dither dither;          ///< What to do with the rounding error.
  /** Zero; room to grow. A byte other than zero is refused with
   * GIMG_ERR_INVALID (until 2026-11-30 it was ignored). */
  uint8_t _reserved[8];
  /**
   * Hold the call to these limits (see the Memory note at the top of this
   * file). Read by gimg_ops_quantize(), which holds the histogram, the
   * palette search and the result to one max_memory and bounds the result by
   * max_decoded_pixels, and by gimg_ops_palette_build(), which holds the
   * histogram to max_memory. NULL, which the initialisers set, is no limit.
   * Read during the call and not kept.
   */
  const GIMG_Limits * limits;
} GIMG_Quantize_Options;

/** GIMG_Quantize_Options.struct_magic. */
#define GIMG_QUANTIZE_OPTIONS_MAGIC 0x47494D08u

/**
 * @brief A GIMG_Quantize_Options initialiser, for a declaration: the header
 * set, every other field zero, its default. Set the fields you want
 * afterwards.
 */
#define GIMG_QUANTIZE_OPTIONS_INIT                                             \
  GIMG_STRUCT_HEADER_INIT(GIMG_Quantize_Options, GIMG_QUANTIZE_OPTIONS_MAGIC)

/**
 * @brief Initialise quantize options: the header, and every other field zero
 * (256 colours, median cut, no dither, no limits). A call handed a
 * GIMG_Quantize_Options not made by this or by GIMG_QUANTIZE_OPTIONS_INIT
 * returns GIMG_ERR_INVALID (see \ref GIMG_STRUCT_HEADER_INIT).
 * @param options Struct to initialise, or NULL (nothing is done).
 * @param struct_size `sizeof *options` as the caller compiled it; the
 *   gimg_quantize_options_default() macro passes it.
 */
GIMG_API void gimg_quantize_options_init(
    GIMG_Quantize_Options * options, size_t struct_size);

/** @brief gimg_quantize_options_init() with the caller's `sizeof`. */
#define gimg_quantize_options_default(options)                                 \
  gimg_quantize_options_init((options), sizeof *(options))

/**
 * @brief How many distinct colours an image has, giving up at @a limit.
 *
 * The question a caller asks before deciding whether to reduce at all, and the
 * question every palette writer in this library already asks itself.  Counting
 * stops as soon as the answer is known to exceed @a limit, because past that
 * point the exact number costs more to find than it is worth: a photograph has
 * hundreds of thousands and the caller only wanted to know it was too many.
 *
 * Two pixels are the same colour when all four of their RGBA samples match,
 * except that **every fully transparent pixel counts as one colour** whatever
 * lies under it.  That is the rule the GIF, PNG and BMP writers use, and the
 * rule gimg_ops_quantize() applies: an invisible colour is not a colour.
 *
 * @param src RGBA8 or GRAY8 raster.
 * @param limit Stop counting here.  0 asks for the full count.
 * @param out_count Colours found; equal to @a limit when it gave up.
 * @param out_exact Optional: false when it gave up, true when @a out_count is
 *   the whole answer.
 * @return GIMG_OK, GIMG_ERR_UNSUPPORTED for another format, GIMG_ERR_OOM, or
 *   GIMG_ERR_INVALID for a NULL @p src or @p out_count.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_count_colors(const GIMG_Raster * src,
    size_t limit, size_t * out_count, bool * out_exact);

/**
 * @brief As gimg_ops_count_colors(), with the table it counts in held to
 * @p limits' max_memory: GIMG_ERR_LIMIT when it would not fit. The table grows
 * with the colours found, so @a limit, which stops the count, is also what
 * bounds it.
 * @param limits NULL for none, which is gimg_ops_count_colors().
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_count_colors_with_limits(const GIMG_Raster * src,
    size_t limit, size_t * out_count, bool * out_exact,
    const GIMG_Limits * limits);

/**
 * @brief The exact colour table of an image that already has few enough
 * colours.
 *
 * Nothing is chosen or discarded: when an image has @a max_colors colours or
 * fewer there is exactly one palette that reproduces it, up to the order of
 * its entries, and this is that palette in the order the colours first appear.
 * An image with more returns GIMG_ERR_UNSUPPORTED, which is the same answer
 * the palette writers give and the signal to call gimg_ops_quantize().
 *
 * @param src RGBA8 or GRAY8 raster.
 * @param max_colors 1 to 256; 0 means 256.
 * @param out_palette Filled on success.
 * @return GIMG_OK, GIMG_ERR_UNSUPPORTED (too many colours, or another pixel
 *   format), GIMG_ERR_INVALID for a NULL @p src or @p out_palette or a
 *   @p max_colors above 256, or GIMG_ERR_OOM.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_palette_from_raster(
    const GIMG_Raster * src, uint16_t max_colors, GIMG_Palette * out_palette);

/**
 * @brief As gimg_ops_palette_from_raster(), with its table held to @p limits'
 * max_memory: GIMG_ERR_LIMIT when it would not fit.
 * @param limits NULL for none, which is gimg_ops_palette_from_raster().
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_palette_from_raster_with_limits(
    const GIMG_Raster * src, uint16_t max_colors, GIMG_Palette * out_palette,
    const GIMG_Limits * limits);

/**
 * @brief Choose a colour table for one or more images.
 *
 * Several rasters rather than one because the frames of an animation have to
 * share a table: quantized separately, a region that does not change between
 * two frames still gets slightly different colours in each, and the animation
 * shimmers. Pass every frame here, then gimg_ops_palette_apply() to each.
 *
 * The rasters need not agree in size, but they must agree in pixel format.
 * The colours of all of them are held at once while the palette is chosen,
 * which for photographic frames is where the memory goes; GIMG_ERR_OOM is the
 * answer when they will not fit, rather than a quietly coarser result.
 *
 * When the images between them have @a max_colors colours or fewer, the
 * palette is those colours exactly and nothing is averaged.
 *
 * @param src Array of @a count raster pointers, none NULL.
 * @param count Rasters in @a src, at least 1.
 * @param options May be NULL for the defaults. Its `limits` hold the
 *   histogram to max_memory; the rasters are the caller's and are not counted.
 * @param out_palette Filled on success.
 * @return GIMG_OK, GIMG_ERR_UNSUPPORTED for a pixel format this does not
 *   reduce (in any of the rasters), GIMG_ERR_INVALID for a NULL @p src, any
 *   NULL entry in it, a @p count of 0, a NULL @p out_palette, rasters of two
 *   supported formats that disagree (GIMG_ERR_UNSUPPORTED until 2026-11), or
 *   @a options out of range (see GIMG_Quantize_Options), GIMG_ERR_OOM, or
 *   GIMG_ERR_LIMIT when @a options->limits refuses the histogram.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_palette_build(const GIMG_Raster * const * src,
    size_t count, const GIMG_Quantize_Options * options,
    GIMG_Palette * out_palette);

/**
 * @brief Map an image onto a palette, returning a raster in the same format.
 *
 * Every pixel becomes the entry nearest it, so the result holds no colour that
 * is not in @a palette.  Nearest is by squared distance over R, G, B and A
 * together, with alpha counted like a colour channel: a pixel is as wrong for
 * being opaque when it should be clear as for being red when it should be
 * green.
 *
 * Use it with gimg_ops_palette_build() to give several images one table, or on
 * its own to impose a table the caller already has - a brand palette, a
 * previous frame's table, the palette a file arrived with.
 *
 * @param src RGBA8 or GRAY8 raster.
 * @param palette Table to map onto; `count` must be at least 1.
 * @param dither What to do with the rounding error.
 * @param out_raster On success, a new raster in @a src's format and size;
 *   caller owns it.  It carries @a src's GCOL_Color_Info: rounding a sample to
 *   a nearby one does not change what the samples mean.
 * @return GIMG_OK, GIMG_ERR_UNSUPPORTED (another pixel format, or a GRAY8
 *   raster and a palette with a colour that is not gray), GIMG_ERR_INVALID
 *   for a null argument (GIMG_ERR_INTERNAL until 2026-11), a palette whose
 *   `count` is not 1 to 256 or a @p dither its enum does not define, or
 *   GIMG_ERR_OOM.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_palette_apply(const GIMG_Raster * src,
    const GIMG_Palette * palette, GIMG_Dither dither,
    GIMG_Raster ** out_raster);

/**
 * @brief As gimg_ops_palette_apply(), held to @p limits: GIMG_ERR_LIMIT, with
 * @a out_raster NULL, for a source of more than max_decoded_pixels pixels or a
 * result and error-diffusion rows past max_memory.
 * @param limits NULL for none, which is gimg_ops_palette_apply().
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_palette_apply_with_limits(const GIMG_Raster * src,
    const GIMG_Palette * palette, GIMG_Dither dither,
    GIMG_Raster ** out_raster, const GIMG_Limits * limits);

/**
 * @brief Reduce an image to at most @a max_colors colours.
 *
 * gimg_ops_palette_build() followed by gimg_ops_palette_apply(), for the
 * common case of one image.  The result is a raster in @a src's own pixel
 * format, which is what makes this useful: hand it to any writer in this
 * library and the writer builds the palette it would have built anyway.
 *
 * @code
 * // Save a photograph as a GIF.
 * GIMG_Quantize_Options q = GIMG_QUANTIZE_OPTIONS_INIT; // 256, median cut
 * q.dither = GIMG_DITHER_FLOYD_STEINBERG;
 * GIMG_Raster * reduced = NULL;
 * if (gimg_ops_quantize(photo, &q, &reduced, NULL) == GIMG_OK) {
 *   // ... put `reduced` in a document and save it as "gif" ...
 *   gimg_raster_destroy(reduced);
 * }
 * @endcode
 *
 * An image that already has @a max_colors colours or fewer is copied
 * unchanged, so calling this without first asking gimg_ops_count_colors()
 * costs a comparison per pixel and loses nothing.
 *
 * @param src RGBA8 or GRAY8 raster.
 * @param options May be NULL for the defaults. Its `limits` hold the whole
 *   call, both steps, to one max_memory and the result to max_decoded_pixels.
 * @param out_raster On success, a new raster; caller owns it.
 * @param out_palette Optional: the table that was chosen.
 * @return GIMG_OK, GIMG_ERR_UNSUPPORTED, GIMG_ERR_INVALID for a NULL @p src
 *   or @p out_raster or @a options out of range (see
 *   GIMG_Quantize_Options), GIMG_ERR_OOM, or GIMG_ERR_LIMIT
 *   when @a options->limits refuses it (@a out_raster is NULL and
 *   @a out_palette is not written).
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_ops_quantize(const GIMG_Raster * src,
    const GIMG_Quantize_Options * options, GIMG_Raster ** out_raster,
    GIMG_Palette * out_palette);

/** @} */

/**
 * @brief Compare two rasters: dimensions, format, and pixel data must match.
 * Strides may differ; comparison is row-by-row over pixel bytes. Color info is
 * not compared.  Float samples are compared by their bits, so a NaN equals
 * the same NaN and 0.0 does not equal -0.0.
 * @return true if equal, false if either is NULL or dimensions/format/pixels
 * differ.
 */
GIMG_API bool gimg_ops_raster_equal(
    const GIMG_Raster * a, const GIMG_Raster * b);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GIMG_OPS_H
