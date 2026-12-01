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
 * Internal document and item structures.
 */

#ifndef GHOTI_IO_GIMG_SRC_CONTAINER_DOC_INTERNAL_H
#define GHOTI_IO_GIMG_SRC_CONTAINER_DOC_INTERNAL_H

#include <ghoti.io/image/macros.h>

#include <ghoti.io/image/allocator.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct GIMG_Codec;

/**
 * @brief Single item (page/frame/level/thumbnail).
 */
struct GIMG_Item {
  size_t index;               ///< Index in parent doc.
  GIMG_Doc * doc;             ///< Parent document (for decode dispatch).
  uint16_t frame_delay_num;   ///< Frame delay numerator (fcTL delay_num).
  uint16_t frame_delay_den;   ///< Frame delay denominator (fcTL delay_den).
  GIMG_Dispose_Op dispose_op; ///< Dispose op (fcTL dispose_op).
  GIMG_Blend_Op blend_op;     ///< Blend op (fcTL blend_op).
  GIMG_Raster * raster;       ///< Attached raster for synthetic docs (owned).
  GIMG_Item_Role role;        ///< What this item is; IMAGE by default.
  size_t role_subject;        ///< Item this is a thumbnail/level/alternate of;
                              ///< its own index when the role is not "of".
  uint16_t hotspot_x;         ///< CUR hotspot X (pixels from left); 0 for ICO.
  uint16_t hotspot_y;         ///< CUR hotspot Y (pixels from top); 0 for ICO.
  /** The item's own metadata, owned, or both NULL: it shares the document's.
   * Set together (gimg_item_ensure_own_meta() makes both) and never on the
   * first item, whose metadata is the document's. */
  GIMG_Meta_Raw * own_raw;
  GIMG_Meta_Common * own_common;
  /** Whether the item states a pixel aspect ratio of its own rather than
   * sharing the document's, which is the first item's: never set on the
   * first item. When set, has_own_aspect says whether that statement is a
   * ratio (aspect_num wide to aspect_den tall) or "none". */
  int own_aspect;
  int has_own_aspect;
  uint32_t aspect_num;
  uint32_t aspect_den;
  /** The raster the file's own bytes hold, and its generation then: set by
   * a loader that keeps those bytes as a raw block (a JPEG's JFIF, JFXX or
   * Exif thumbnail, the block naming this item), cleared when the item is
   * given another raster. While the item holds that raster at that
   * generation the bytes are still its pixels and a writer may write them
   * again; otherwise it writes the raster (gimg_item_holds_raw_raster()). */
  const GIMG_Raster * raw_raster;
  size_t raw_generation;
};

/** Stamp a raster gimg_item_decode() has just made as @p item's decode, as
 * it stands (GIMG_Raster.decoded_from). */
void gimg_raster_note_decode(GIMG_Raster * raster, const GIMG_Item * item);

/** Whether @p item's pixels are still those of its coded data: it holds no
 * raster, or the raster is a decode of this item, unchanged since. False for
 * a raster made any other way, for one changed or even asked for its writable
 * pointer since, and for an item with nothing coded behind it and no raster. */
bool gimg_item_holds_decode(const GIMG_Item * item);

/** Whether @p item holds a raster whose color description may not be the one
 * a decode of the item gave: a raster set by the caller or made some other
 * way, or a decode whose description has been set since. False for an item
 * with no raster. A writer that keeps a file's own color data asks this first,
 * and compares the descriptions only when it is true. */
bool gimg_item_color_edited(const GIMG_Item * item);

/** The item a reader that shows one picture of @p doc shows: its static
 * image (GIMG_ITEM_STATIC_IMAGE) when it has one, else item 0. */
size_t gimg_doc_static_item(const GIMG_Doc * doc);

/** Note that the item's raster is, as it stands, what the file's bytes for
 * it hold (GIMG_Item.raw_raster). */
void gimg_item_mark_raw_raster(GIMG_Item * item);

/** Whether the item still holds the raster its file bytes hold, unchanged
 * since gimg_item_mark_raw_raster(); false for NULL or an unmarked item. */
bool gimg_item_holds_raw_raster(const GIMG_Item * item);

/**
 * Attach @p raster (NULL clears) to @p item, which then owns it, freeing the
 * one it held: gimg_item_set_raster() without the argument checks, for a
 * raster the library has just made and no item holds.
 */
void gimg_item_adopt_raster(GIMG_Item * item, GIMG_Raster * raster);

/** Free an item's own metadata, which leaves it sharing the document's. */
void gimg_item_drop_own_meta(GIMG_Item * item);

/**
 * Give an item metadata of its own: @p raw and @p common, both owned from
 * here on (either may be NULL, for an empty container made here). Whatever
 * the item held before is freed. On failure the arguments are freed too and
 * the item is as it was. Not for the first item (GIMG_ERR_INTERNAL).
 */
GIMG_NODISCARD GIMG_Result gimg_item_adopt_own_meta(
    GIMG_Item * item, GIMG_Meta_Raw * raw, GIMG_Meta_Common * common);

/**
 * @brief Put one item into its default state.
 *
 * Four places build a GIMG_Item: gimg_doc_create(), gimg_doc_set_item_count()
 * and the PNG and JPEG loaders, which allocate the item array themselves. All
 * four assigned the fields one at a time, so a field added to GIMG_Item
 * started as whatever malloc returned in whichever of them was not updated -
 * which is exactly what happened when the role was added, in the one that
 * carried a comment warning about it for the *document*.
 */
void gimg_item_init(GIMG_Item * item, GIMG_Doc * doc, size_t index);

/**
 * @brief Document container.
 */
struct GIMG_Doc {
  const GIMG_Allocator * allocator;
  GIMG_Item * items;
  size_t item_count;
  struct GIMG_Codec * loaded_by_codec; ///< Codec that loaded this doc (NULL if
                                       ///< created, not loaded).
  /** How many of the first items hold coded data loaded_by_codec can decode:
   * every item gimg_doc_load() returned with, lowered when the caller
   * shrinks the document, so that an item added afterwards is known to have
   * none. Zero says it was not recorded and every item has: a document a
   * codec builds and loads for itself through a load callback (an embedded
   * stream, a thumbnail), which only ever decodes what it made. A count is
   * never zero once recorded, since a document always has an item. */
  size_t coded_item_count;
  /** A number no other load of this process was given, set by
   * gimg_doc_load(); 0 for a document built, copied, or loaded by a codec for
   * its own use. It is how a decoded raster names its document without
   * holding a pointer that could be reused. */
  size_t load_serial;
  void * codec_private; ///< Format-specific state; owned and freed by codec.
  GIMG_Meta_Raw *
      meta_raw; ///< Optional raw metadata (eXIf, etc.); owned by doc.
  GIMG_Meta_Common * meta_common; ///< Optional normalized metadata
                                  ///< (orientation, DPI); owned by doc.
  /** Copy of the GIMG_Limits supplied to gimg_doc_load, and a flag saying
   * whether one was.  Held by value because the caller's GIMG_Limits need not
   * outlive the load call.  Decoding is deferred - loading a document only
   * reads headers - so the limits an application sets have to survive the load
   * in order to bound the decode that happens later, including one the library
   * performs on its own behalf (a save re-decoding its source). */
  GIMG_Limits load_limits;
  int has_load_limits;

  /** How many times the animation asks to be played, and whether it asked at
   * all.  Document-level rather than per-item because that is where both
   * formats that carry one put it: GIF in a NETSCAPE2.0 Application Extension
   * (89a 26) and APNG in acTL's num_plays.  Zero means forever in both, which
   * is why the flag is needed - "play forever" and "said nothing" are
   * different instructions and a caller has to be able to tell them apart. */
  uint32_t loop_count;
  int has_loop_count;

  /** The colour a viewer is told to put behind the image, and whether the file
   * named one.  GIF names it as an index into the Global Color Table (89a 18)
   * and PNG as bKGD; both are resolved to RGBA here, because an index is
   * meaningless once the palette has been resolved away. */
  uint8_t background[4];
  int has_background;

  /** The shape of a pixel, as a ratio of width to height, and whether the file
   * named one.  GIF's Pixel Aspect Ratio byte (89a 18) and PNG's pHYs with the
   * unit specifier set to "aspect ratio only" say the same thing; neither is a
   * physical size, which is why this is not the DPI in GIMG_Meta_Common.
   * It is the first item's, and every later item's that does not state one
   * of its own (GIMG_Item.own_aspect): a TIFF page states its own. */
  uint32_t aspect_num;
  uint32_t aspect_den;
  int has_aspect;
};

#endif // GHOTI_IO_GIMG_SRC_CONTAINER_DOC_INTERNAL_H
