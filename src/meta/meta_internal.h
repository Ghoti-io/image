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
 * Internal metadata structures.
 */

#ifndef GHOTI_IO_GIMG_SRC_META_META_INTERNAL_H
#define GHOTI_IO_GIMG_SRC_META_META_INTERNAL_H

#include <ghoti.io/image/macros.h>

#include <ghoti.io/image/allocator.h>
#include <ghoti.io/image/meta.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct GIMG_Meta_Common {
  const GIMG_Allocator * allocator;
  GIMG_Orientation orientation;
  uint32_t x_dpi;
  uint32_t y_dpi;
  char * description; ///< Optional; UTF-8 null-terminated; used as comment/description.
};

typedef struct gimg_meta_raw_block {
  char * format_id;
  uint32_t tag_or_chunk_id;
  void * data;
  size_t size;
  /** The item whose pixels these bytes hold, plus one; 0 for none. Set by a
   * loader for a block that carries a thumbnail it made an item of (a
   * JPEG's JFIF APP0, JFXX APP0 or Exif APP1); copied with the block, and 0
   * for one a caller attaches. A writer writes such a block's thumbnail
   * from the item when the item no longer holds the raster the bytes do
   * (gimg_item_holds_raw_raster()), and leaves it out when the item is
   * gone. */
  size_t item_plus_one;
} gimg_meta_raw_block_t;

struct GIMG_Meta_Raw {
  const GIMG_Allocator * allocator;
  gimg_meta_raw_block_t * blocks;
  size_t count;
  size_t capacity;
};

/**
 * Whether two sets of common metadata say the same thing: orientation, DPI
 * and description. NULL is the empty set, and an empty description is none.
 */
bool gimg_meta_common_equal(
    const GIMG_Meta_Common * a, const GIMG_Meta_Common * b);

/**
 * Whether two raw containers hold the same blocks in the same order: format
 * id, tag and bytes. NULL is the empty container.
 */
bool gimg_meta_raw_equal(const GIMG_Meta_Raw * a, const GIMG_Meta_Raw * b);

/** Name item @p item as the one whose pixels the @p index-th block of
 * @p format_id / @p tag holds (gimg_meta_raw_block_t.item_plus_one). Does
 * nothing when there is no such block. */
void gimg_meta_raw_set_item(GIMG_Meta_Raw * raw, const char * format_id,
    uint32_t tag, size_t index, size_t item);

/** The item the @p index-th block of @p format_id / @p tag holds the pixels
 * of, plus one; 0 when it names none or there is no such block. */
size_t gimg_meta_raw_item(const GIMG_Meta_Raw * raw, const char * format_id,
    uint32_t tag, size_t index);

#endif // GHOTI_IO_GIMG_SRC_META_META_INTERNAL_H
