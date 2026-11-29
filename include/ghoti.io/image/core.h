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
 * Core types, result codes, and error model for the Ghoti.io Image library.
 */

#ifndef GHOTI_IO_GIMG_CORE_H
#define GHOTI_IO_GIMG_CORE_H

#include <ghoti.io/image/allocator.h>
#include <ghoti.io/image/macros.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Result code for image library operations.
 */
typedef enum {
  GIMG_OK = 0,          ///< Operation succeeded.
  GIMG_ERR_IO,          ///< I/O error (read/write/seek failed).
  GIMG_ERR_FORMAT,      ///< Unrecognized or invalid format.
  GIMG_ERR_UNSUPPORTED, ///< Feature or format not supported.
  GIMG_ERR_LIMIT,       ///< Resource or size limit exceeded.
  GIMG_ERR_CORRUPT,     ///< Corrupt or invalid data.
  GIMG_ERR_OOM,         ///< Out of memory.
  GIMG_ERR_INTERNAL,    ///< Internal library error.
  GIMG_ERR_INVALID,     ///< A caller-supplied argument is wrong (CONVENTIONS §5).
  GIMG_RESULT_COUNT
} GIMG_Result;

/**
 * @brief The initialiser every `GIMG_..._INIT` macro expands to: the struct
 * header set, every other field zero. What the header is for follows.
 *
 * Every options or limits struct a caller fills in and hands to the library
 * (GIMG_Limits, GIMG_Load_Options, GIMG_Decode_Options, GIMG_Save_Options,
 * GIMG_Save_Report, GIMG_Resize_Options, GIMG_Color_Transform_Options,
 * GIMG_Quantize_Options) starts with the same two fields:
 *
 * - `struct_size`: `sizeof` the struct as the caller's code was compiled,
 * - `struct_magic`: a constant naming the struct's type.
 *
 * Only the struct's initialisers set them: its `GIMG_..._INIT` macro, for a
 * declaration (`GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;`, static
 * storage included), or its `gimg_..._default()` function, for a struct that
 * already exists. Every call that reads one of these structs checks both
 * before it reads any other field, and refuses the call with
 * GIMG_ERR_INVALID, having done nothing else, when either is not what it
 * expects. So a struct left uninitialised, zeroed by hand (`= {0}`, `memset`)
 * or filled in field by field is refused instead of having stack garbage read
 * as a pointer or a policy: initialise it, then set the fields you want.
 *
 * The size is what lets a struct grow. A field is only ever appended, and a
 * library built after a field was added still accepts the size of each
 * earlier layout, reading the fields that layout has and taking the default
 * for the rest; a size larger than any layout the library knows (a caller
 * built against a newer header than the library it runs with) is refused.
 * Until the library's first release there is one layout of each.
 *
 * The initialiser functions take the size the caller compiled (the
 * `gimg_..._default()` macros pass `sizeof *(p)`), so a library newer than
 * its caller never writes past the caller's struct. Given a size it does not
 * know, an initialiser writes zero into the two header fields, when the struct
 * has room for them, and nothing else, so that the struct is refused where it
 * is used.
 *
 * In C the macro is a designated initialiser and in C++ a constant
 * expression, so that neither leaves a field to `-Wmissing-field-initializers`.
 */
#ifdef __cplusplus
} // extern "C"
/** C++ side of GIMG_STRUCT_HEADER_INIT(): the struct value-initialised, then
 * its header. */
template <typename T, uint32_t MAGIC>
static inline constexpr T gimg_struct_header_value() noexcept {
  T value{};
  value.struct_size = (uint32_t)sizeof(T);
  value.struct_magic = MAGIC;
  return value;
}
extern "C" {
#define GIMG_STRUCT_HEADER_INIT(TYPE, MAGIC)                                   \
  (gimg_struct_header_value<TYPE, (MAGIC)>())
#else
#define GIMG_STRUCT_HEADER_INIT(TYPE, MAGIC)                                   \
  { .struct_size = (uint32_t)sizeof(TYPE), .struct_magic = (MAGIC) }
#endif

/**
 * @brief Severity of a diagnostic (spec §13.2).
 */
typedef enum {
  GIMG_DIAG_WARNING = 0,
  GIMG_DIAG_ERROR,
  GIMG_DIAG_SEVERITY_COUNT
} GIMG_Diag_Severity;

/** GIMG_Diagnostic.item_index or .part_index when the diagnostic is not about
 * one item, or one part of an item. */
#define GIMG_DIAG_NO_INDEX UINT32_MAX

/**
 * @brief Single diagnostic: codec, offset, chunk/tag, severity, action, and
 * which item and which part of it.
 */
typedef struct {
  const char * codec_name;        ///< Name of the codec that raised the diagnostic.
  size_t offset;                  ///< Byte offset in the input where the problem was found.
  uint32_t chunk_or_tag_id;       ///< Identifier of the chunk or tag concerned.
  GIMG_Diag_Severity severity;    ///< Warning or error.
  const char *
      recommended_action; ///< Optional; e.g. "increase max_chunk_size".
  /** The document item (page, frame, entry) concerned, numbered from 0 as
   * gimg_doc_item() numbers them, or GIMG_DIAG_NO_INDEX. */
  uint32_t item_index;
  /** The part of that item: the strip or tile of a TIFF page, the scan of a
   * JPEG frame, the token partition of a VP8 frame, numbered from 0 in the
   * order the file lists them; or GIMG_DIAG_NO_INDEX when the item has no
   * such parts or the diagnostic is about the whole item.  What a part is
   * for each codec is in \ref api_options_decode_diagnostics. */
  uint32_t part_index;
  uint8_t _reserved[8]; ///< Zero; room to grow.
} GIMG_Diagnostic;

/**
 * @brief Diagnostics payload (list of diagnostics; no silent truncation).
 *
 * Optional allocator: if non-NULL, used for growing the list and for clear/destroy.
 * If NULL (e.g. zero-initialized or after destroy), the default allocator is used.
 * Call gimg_diagnostics_init() to set an allocator; call gimg_diagnostics_clear()
 * or gimg_diagnostics_destroy() when done to avoid leaks.
 */
typedef struct {
  GIMG_Diagnostic * items;        ///< The diagnostics, in the order they were appended.
  size_t count;                   ///< Number of diagnostics in use.
  size_t capacity;                ///< Number of diagnostics @a items has room for.
  const GIMG_Allocator * allocator; ///< Allocator for the list, or NULL for the default.
} GIMG_Diagnostics;

/**
 * @brief Initialize diagnostics with an optional allocator.
 * @param d Diagnostics to initialize (may be zero-initialized).
 * @param allocator Allocator for list growth and for clear/destroy; NULL = default.
 * Append and clear/destroy use this allocator. Safe to call on already-initialized
 * diagnostics (overwrites allocator only; does not clear existing items).
 */
GIMG_API void gimg_diagnostics_init(GIMG_Diagnostics * d,
    const GIMG_Allocator * allocator);

/**
 * @brief Append one diagnostic (grows the list using the diagnostics' allocator).
 * @param diagnostics Diagnostics to append to (may be zero-initialized; uses default allocator if init was not called).
 * @param codec_name Codec name (e.g. "png"); stored by reference.
 * @param offset Stream offset when relevant (e.g. chunk start).
 * @param chunk_or_tag_id Chunk type or tag (e.g. PNG 4-byte type as uint32_t).
 * @param severity Warning or error.
 * @param recommended_action Optional message (e.g. "increase max_chunk_size");
 *   stored by reference, may be NULL.
 * @return GIMG_OK or GIMG_ERR_OOM if realloc failed.
 *
 * The appended diagnostic's item_index and part_index are GIMG_DIAG_NO_INDEX.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_diagnostics_append(GIMG_Diagnostics * diagnostics,
    const char * codec_name, size_t offset, uint32_t chunk_or_tag_id,
    GIMG_Diag_Severity severity, const char * recommended_action);

/**
 * @brief Free the diagnostics list and set count/capacity to zero. Idempotent if already empty.
 * Uses the allocator stored in d (or default if never initialized). After clear, append may be used again.
 */
GIMG_API void gimg_diagnostics_clear(GIMG_Diagnostics * d);

/**
 * @brief Free the diagnostics list and zero the whole struct. Same as clear plus zeroing allocator.
 * After destroy, the struct may be discarded or reused (e.g. with gimg_diagnostics_init again).
 */
GIMG_API void gimg_diagnostics_destroy(GIMG_Diagnostics * d);

/**
 * @brief Get a human-readable string for a result code.
 * @param result The result code.
 * @return Static string describing the result, or "unknown" for invalid values.
 */
GIMG_API const char * gimg_result_string(GIMG_Result result);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GIMG_CORE_H
