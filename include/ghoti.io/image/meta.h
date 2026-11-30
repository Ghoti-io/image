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
 * Metadata model: common (normalized), raw (round-trip), save policies.
 */

#ifndef GHOTI_IO_GIMG_META_H
#define GHOTI_IO_GIMG_META_H

#include <ghoti.io/image/allocator.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/macros.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Document or item may carry metadata; types are opaque. */
typedef struct GIMG_Meta_Common GIMG_Meta_Common;
typedef struct GIMG_Meta_Raw GIMG_Meta_Raw;

//
// Normalized common fields (spec §5.1). Storage is internal; accessors here.
//

/**
 * @brief Orientation (EXIF-style 1–8).
 */
typedef enum {
  GIMG_ORIENTATION_UNKNOWN = 0,
  GIMG_ORIENTATION_NORMAL = 1,
  GIMG_ORIENTATION_FLIP_H = 2,
  GIMG_ORIENTATION_ROTATE_180 = 3,
  GIMG_ORIENTATION_FLIP_V = 4,
  GIMG_ORIENTATION_TRANSPOSE = 5,
  GIMG_ORIENTATION_ROTATE_90_CW = 6,
  GIMG_ORIENTATION_TRANSVERSE = 7,
  GIMG_ORIENTATION_ROTATE_90_CCW = 8
} GIMG_Orientation;

/**
 * @brief Set/get orientation on common metadata.
 *
 * The setter returns GIMG_OK, or GIMG_ERR_INVALID - the metadata then as it
 * was - for a NULL @p meta or a @p value outside GIMG_Orientation (0 to 8;
 * GIMG_ORIENTATION_UNKNOWN says none). The getter answers
 * GIMG_ORIENTATION_UNKNOWN for a NULL @p meta.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_common_set_orientation(
    GIMG_Meta_Common * meta, GIMG_Orientation value);
GIMG_API GIMG_Orientation gimg_meta_common_orientation(
    const GIMG_Meta_Common * meta);

/**
 * @brief DPI (0 = unknown).
 *
 * Either value may be 0 on its own, and a writer then writes none (see each
 * format's page). A loader gives one only for a density so small it rounds
 * to 0 dpi: a file that states zero along an axis, or one axis only, gives no
 * resolution and a load warning (a strict load refuses it). Every value is
 * therefore one, and the setter returns GIMG_OK, or GIMG_ERR_INVALID - the
 * metadata then as it was - for a NULL @p meta. The getter returns GIMG_OK, or
 * GIMG_ERR_INVALID - nothing then written - for a NULL @p meta, @p out_x or
 * @p out_y.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_common_set_dpi(
    GIMG_Meta_Common * meta, uint32_t x_dpi, uint32_t y_dpi);
GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_common_dpi(
    const GIMG_Meta_Common * meta, uint32_t * out_x, uint32_t * out_y);

/**
 * @brief Normalized description/comment (populated from format-native storage
 * on load, e.g. JPEG COM, GIF's Comment Extension, or PNG tEXt
 * "Description"/"Comment"; written on save when set and policy allows). UTF-8,
 * null-terminated; storage is internal.
 *
 * @warning **This is at most one comment, and a file may hold several.** JPEG
 * permits any number of COM segments and GIF any number of Comment Extensions;
 * what appears here is the **first** one that is readable as text. The rest are
 * not lost - every one of them is kept verbatim in the document's raw
 * metadata, under that format's id - but they are not here, and a caller that
 * reads only this field will silently see one of them and not know there were
 * others. Read `gimg_doc_meta_raw()` as well when it matters which, or how
 * many, a file carried. Each format's page documents the id and the framing
 * its raw block uses.
 *
 * Reference decoders do not agree on what to do with several, which is part of
 * why this field cannot: reading one GIF holding two comments, ImageMagick
 * reports the last, Pillow reports both joined by a newline, and this library
 * reports the first here and all of them in the raw block. None is wrong;
 * there is no convention to be right about.
 *
 * @note On save, what a format does with text that is **not 7-bit ASCII** is
 * the format's own decision and is stated on its page, because some of them
 * specify ASCII and no more. GIF is the case worth knowing: 89a 24 calls a
 * comment 7-bit ASCII, and this library writes the UTF-8 bytes as given
 * anyway, matching every GIF writer in use rather than the text of the
 * specification. A reader that assumes ASCII will see the encoded bytes.
 *
 * The setter copies @p description, and a NULL one clears it. It returns
 * GIMG_OK, GIMG_ERR_OOM (the description is then cleared), or
 * GIMG_ERR_INVALID for a NULL @p meta. The getter answers NULL for a NULL
 * @p meta or one with no description.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_common_set_description(
    GIMG_Meta_Common * meta, const char * description);
GIMG_API const char * gimg_meta_common_description(
    const GIMG_Meta_Common * meta);

/**
 * @brief Create/destroy common metadata block (create uses default allocator).
 * @return GIMG_OK, GIMG_ERR_OOM, or GIMG_ERR_INVALID for a NULL @p out_meta.
 *   Destroying NULL does nothing.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_common_create(GIMG_Meta_Common ** out_meta);
GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_common_create_with_allocator(
    const GIMG_Allocator * allocator, GIMG_Meta_Common ** out_meta);
GIMG_API void gimg_meta_common_destroy(GIMG_Meta_Common * meta);

/**
 * @brief Deep-copy common metadata: orientation, DPI and description. A NULL
 * @p src gives a NULL copy and GIMG_OK. Uses the default allocator.
 * @return GIMG_OK, GIMG_ERR_OOM, or GIMG_ERR_INVALID for a NULL @p out_meta.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_common_copy(
    const GIMG_Meta_Common * src, GIMG_Meta_Common ** out_meta);

/**
 * @brief Deep-copy common metadata with a specific allocator (NULL = default).
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_common_copy_with_allocator(
    const GIMG_Allocator * allocator, const GIMG_Meta_Common * src,
    GIMG_Meta_Common ** out_meta);

//
// Raw metadata (spec §5.2): format-native chunks/tags preserved by identity.
//

/**
 * @brief Attach raw block (format_id + tag/chunk id, bytes). Library copies.
 *
 * A block of an id already attached is attached beside it, and
 * gimg_meta_raw_get() goes on returning the first; to replace a block, remove
 * it with gimg_meta_raw_remove() first.
 *
 * @param data The block's bytes; NULL only with a @p size of 0, which attaches
 *   an empty block.
 * @return GIMG_OK, GIMG_ERR_OOM (nothing attached), or GIMG_ERR_INVALID for a
 *   NULL @p raw or @p format_id, or a NULL @p data with a non-zero @p size.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_raw_attach(GIMG_Meta_Raw * raw,
    const char * format_id, uint32_t tag_or_chunk_id, const void * data,
    size_t size);

/**
 * @brief Retrieve a raw block.
 *
 * With @p data NULL this is a size query: *size is set to the block's length.
 * With a buffer, *size must hold the buffer's capacity on entry; it is set to
 * the block's length, and the block is copied only if it fits. A buffer that
 * is too small returns GIMG_ERR_LIMIT with *size the length needed and
 * nothing written.
 *
 * @return GIMG_OK; GIMG_ERR_UNSUPPORTED if there is no such block;
 *   GIMG_ERR_LIMIT if @p data is too small; GIMG_ERR_INVALID for a NULL
 *   @p raw, @p format_id or @p size.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_raw_get(const GIMG_Meta_Raw * raw,
    const char * format_id, uint32_t tag_or_chunk_id, void * data,
    size_t * size);

/**
 * @brief Remove every block of this format id and tag or chunk id.
 * @return GIMG_OK when at least one was removed; GIMG_ERR_UNSUPPORTED when
 *   there was none; GIMG_ERR_INVALID for a NULL @p raw or @p format_id.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_raw_remove(GIMG_Meta_Raw * raw,
    const char * format_id, uint32_t tag_or_chunk_id);

/**
 * @brief Create/destroy raw metadata container (create uses default
 * allocator).
 * @return GIMG_OK, GIMG_ERR_OOM, or GIMG_ERR_INVALID for a NULL @p out_raw.
 *   Destroying NULL does nothing.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_raw_create(GIMG_Meta_Raw ** out_raw);
GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_raw_create_with_allocator(
    const GIMG_Allocator * allocator, GIMG_Meta_Raw ** out_raw);
GIMG_API void gimg_meta_raw_destroy(GIMG_Meta_Raw * raw);

/**
 * @brief Deep-copy raw metadata (all blocks). Uses default allocator. A NULL
 * @p src gives a NULL copy and GIMG_OK.
 * @return GIMG_OK, GIMG_ERR_OOM (nothing left allocated), or GIMG_ERR_INVALID
 *   for a NULL @p out_raw.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_raw_copy(
    const GIMG_Meta_Raw * src, GIMG_Meta_Raw ** out_raw);

/**
 * @brief Deep-copy raw metadata with a specific allocator (NULL = default).
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_raw_copy_with_allocator(
    const GIMG_Allocator * allocator, const GIMG_Meta_Raw * src,
    GIMG_Meta_Raw ** out_raw);

//
// Save policies (spec §5.3). No silent stripping.
//

/** @see api_options for behavior per policy. */
typedef enum {
  /**
   * Keep every tag. Orientation goes out as 1, however, wherever Exif is kept:
   * decoding has already turned the pixels upright, and a tag that still said
   * 6 would turn them a second time in every viewer. Exif this library cannot
   * parse is written as it came.
   */
  GIMG_META_PRESERVE_ALL = 0,
  GIMG_META_DROP_ALL,
  /**
   * Remove the GPS IFD, its pointer tag (0x8825) and everything it points at.
   *
   * An XMP packet is not parsed and can carry a location, so it is left out
   * as well; so are the XMP and "Raw profile" text chunks of a PNG.
   *
   * **Fails the save with GIMG_ERR_CORRUPT when the Exif cannot be parsed.**
   * The alternatives are both silent and both wrong: writing the blob through
   * hands back the location data the caller asked to have removed, and
   * dropping it destroys metadata whose only fault is being unreadable. A
   * caller who would rather keep bytes this library does not understand can
   * ask for GIMG_META_PRESERVE_ALL, which never inspects them.
   */
  GIMG_META_STRIP_GPS,
  /** Reset Orientation to 1, preserving the rest. Fails with
   * GIMG_ERR_CORRUPT on Exif that cannot be parsed, for the reason given on
   * GIMG_META_STRIP_GPS. */
  GIMG_META_NORMALIZE_EXIF,
  GIMG_META_KEEP_RAW_ONLY,
  GIMG_META_KEEP_COMMON_ONLY,
  GIMG_META_POLICY_COUNT
} GIMG_Meta_Policy;

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GIMG_META_H
