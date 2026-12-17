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
 * Internal raster implementation structures.
 */

#ifndef GHOTI_IO_GIMG_SRC_RASTER_RASTER_INTERNAL_H
#define GHOTI_IO_GIMG_SRC_RASTER_RASTER_INTERNAL_H

#include <ghoti.io/image/macros.h>

#include <ghoti.io/cutil/atomic.h>

#include <ghoti.io/image/allocator.h>
#include <ghoti.io/color/color.h>
#include <ghoti.io/image/raster.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GIMG_DEFAULT_STRIDE_ALIGNMENT 16

/**
 * @brief Raster image instance.
 */
struct GIMG_Raster {
  const GIMG_Allocator * allocator;
  uint32_t width;
  uint32_t height;
  size_t stride_bytes;
  GIMG_Pixel_Format format;
  GIMG_Raster_Ownership ownership;
  void * pixels;       ///< Owned buffer or borrowed pointer.
  GCOL_Color_Info color_info;
  void * color_icc_owned; ///< If non-NULL, raster owns ICC bytes; color_info.icc_bytes points here.
  char * color_icc_linked_path_owned; ///< If non-NULL, raster owns the linked
                                      ///< profile path; color_info.icc_linked_path points here.
  uint16_t * color_tables_owned; ///< The curve tables color_info points at.
  /** Held by an item (gimg_item_set_raster()), which frees it: the public
   * gimg_raster_destroy() then does nothing, and attaching it to a second item
   * is refused. Only gimg_raster_destroy_attached() frees one. */
  bool attached;
  /** How many times the raster may have changed: raised by every call that
   * can change its pixels or what they mean (gimg_raster_pixels(), which
   * hands out a writable pointer, and gimg_raster_set_color_info()). A
   * codec that keeps a file's own bytes for a raster it read (a JPEG's
   * JFIF, JFXX or Exif thumbnail) notes the value, and writes those bytes
   * again only while it has not moved: comparing pixels would call a
   * colour change no change, and could not tell an edit put back from
   * none. Atomic: readers on several threads may each ask for the writable
   * pointer, and a plain count would be a data race. */
  GCU_Atomic_Size generation;
  /** The document and item whose coded data a decode made this raster from,
   * and the generation it had then; `decoded_from` is that load's serial,
   * or 0 for a raster no decode of a loaded document made. A copy does not
   * take them. A writer that must know whether a document's pixels are still
   * the file's (a PNG's cLLI) asks gimg_item_holds_decode(). */
  size_t decoded_from;
  size_t decoded_item;
  size_t decoded_generation;
  /** How many times the color description has been set
   * (gimg_raster_set_color_info() and the library's own setting of it), and
   * the count at the decode stamped above. Pixel changes do not move it, so a
   * writer that keeps a file's own color data can tell a description that
   * may have changed from samples that did (gimg_item_color_edited()). */
  size_t color_generation;
  size_t decoded_color_generation;
};

/** The raster's generation (see GIMG_Raster.generation); 0 for NULL. */
size_t gimg_raster_generation(const GIMG_Raster * raster);

/**
 * Free a raster an item held: what gimg_doc_destroy(), a shrinking
 * gimg_doc_set_item_count() and a replacing gimg_item_set_raster() call, the
 * one way to free a raster whose `attached` is set. NULL does nothing.
 */
void gimg_raster_destroy_attached(GIMG_Raster * raster);

/**
 * @brief Compute bytes per pixel for interleaved format (simplified).
 */
size_t gimg_raster_bytes_per_pixel(const GIMG_Pixel_Format * format);

/**
 * Whether @p format describes a raster this library can hold: GIMG_OK, with
 * the format as a raster would store it (an RGBA alpha form of zero read as
 * straight) in @p out_resolved when that is not NULL; GIMG_ERR_INVALID for a
 * format that describes nothing (NULL, a field outside its enum, a channel
 * count its model does not have, no channels, channels of no bits or of
 * different widths, an alpha form its model cannot carry);
 * GIMG_ERR_UNSUPPORTED for one that describes samples this library does not
 * store (planar, a depth that is not 8, 12, 16 or 32 bits, a float channel
 * that is not 32). gimg_raster_create() and every operation handed a target
 * format ask this, so they agree about which is which.
 */
GIMG_NODISCARD GIMG_Result gimg_pixel_format_check(
    const GIMG_Pixel_Format * format, GIMG_Pixel_Format * out_resolved);

/**
 * gimg_raster_set_color_info() for the library's own callers: the same rule
 * and the same copy, but a description the rule refuses is GIMG_ERR_INTERNAL
 * rather than GIMG_ERR_INVALID. A decoder leaves such a description out of
 * what it loads, and an operation copies one a raster already holds, so for
 * either it is a broken invariant and not a caller's mistake. A NULL argument
 * is GIMG_ERR_INTERNAL too.
 */
GIMG_NODISCARD GIMG_Result gimg_raster_set_color_info_own(
    GIMG_Raster * raster, const GCOL_Color_Info * info);

/**
 * Copy @p src's colour description, profile and linked path included, onto
 * @p dst, deep. Not judged again: a raster's description passed
 * gimg_raster_set_color_info() or gimg_raster_set_color_info_own() on the way
 * in. GIMG_OK, GIMG_ERR_OOM (@p dst then keeps its own), or GIMG_ERR_INTERNAL
 * for a NULL argument.
 */
GIMG_NODISCARD GIMG_Result gimg_raster_copy_color_info(
    GIMG_Raster * dst, const GIMG_Raster * src);

/**
 * @brief Replace an owned raster's pixel buffer, dimensions and stride.
 *
 * Frees the buffer the raster held and takes ownership of @a pixels, which
 * must come from the raster's own allocator. The raster itself keeps its
 * address, so pointers held elsewhere (a document's item, say) stay valid.
 * Only for rasters that own their pixels; a borrowed buffer is not ours to
 * free or to replace.
 */
void gimg_raster_replace_owned_buffer(GIMG_Raster * raster, void * pixels,
    uint32_t width, uint32_t height, size_t stride_bytes);

#endif // GHOTI_IO_GIMG_SRC_RASTER_RASTER_INTERNAL_H
