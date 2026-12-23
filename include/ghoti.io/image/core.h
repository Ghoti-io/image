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
 *
 * **Argument errors are GIMG_ERR_INVALID, everywhere.** Every function that
 * returns a GIMG_Result refuses an argument it cannot use with
 * GIMG_ERR_INVALID before it does anything else: NULL where a pointer is
 * required, a size of zero or one that leaves the object it describes, an
 * index or enum value out of range, two arguments that must agree and do not
 * (the formats of the two rasters gimg_ops_composite() is given, a stream
 * opened for the wrong direction), an object in a state the call cannot
 * start from (an item with nothing to decode), and an options, limits,
 * diagnostics or callbacks struct its initialiser did not make. Nothing is
 * written through an out-parameter, and nothing is allocated, when it does.
 * GIMG_ERR_UNSUPPORTED is kept for a well-formed request the library does not
 * implement (a pixel format an operation or a writer does not handle).
 *
 * **GIMG_ERR_INTERNAL is never a caller's mistake.** It means one of the
 * library's own invariants failed - a bug in it - and no argument a caller
 * can pass produces it. Until 2026-11 most functions answered a NULL argument,
 * a zero size or an out-of-range rectangle with GIMG_ERR_INTERNAL instead.
 *
 * **Every call that changes an object returns a GIMG_Result**, and so does
 * every query that answers through out-parameters: each setter and clearer
 * of a document, an item and common metadata, gimg_item_set_raster(),
 * gimg_item_frame_delay(), gimg_item_hotspot(), gimg_meta_common_dpi() and
 * gimg_stream_output_buffer(). Until 2026-11 these returned nothing, so a NULL
 * object, an enum value past its end or a zero aspect term was ignored (or,
 * for an orientation, stored) without a word. The functions that still return
 * something other than a result are of four kinds, and each says in its own
 * documentation what it does with an argument it cannot use:
 *
 * - **Accessors** that return their answer. The argument a caller can get
 *   wrong is the object, and an index: a NULL object answers what the
 *   function documents, which is either a value no real answer is (a width of
 *   0, a NULL format, ::GIMG_STREAM_SIZE_UNKNOWN, a NULL item for an index out
 *   of range) or the answer for an object with nothing set.
 * - **Initialisers** (`*_init`, and the `*_default` macros that call them).
 *   One handed a wrong `struct_size` leaves a header that every call taking
 *   the struct refuses with GIMG_ERR_INVALID, so the mistake is reported by
 *   the first call that would have used it; NULL does nothing.
 * - **Releasers** (`*_destroy`, gimg_diagnostics_clear()). NULL is nothing to
 *   release; what is not the caller's to free (a list its initialiser did
 *   not make, a raster an item holds, a codec the registry holds) is left
 *   alone.
 * - **Per-sample conversions** (bitdepth.h), which answer every input.
 */
typedef enum {
  GIMG_OK = 0,          ///< Operation succeeded.
  GIMG_ERR_IO,          ///< I/O error (read/write/seek failed).
  GIMG_ERR_FORMAT,      ///< Unrecognized or invalid format.
  GIMG_ERR_UNSUPPORTED, ///< Feature or format not supported.
  GIMG_ERR_LIMIT,       ///< Resource or size limit exceeded.
  GIMG_ERR_CORRUPT,     ///< Corrupt or invalid data.
  GIMG_ERR_OOM,         ///< Out of memory.
  /** The library's own invariant failed: a bug in it, never an argument. */
  GIMG_ERR_INTERNAL,
  /** A caller-supplied argument is wrong: NULL where a pointer is required,
   * a value out of range, arguments that disagree, an object in the wrong
   * state, or a struct its initialiser did not make. */
  GIMG_ERR_INVALID,
  GIMG_RESULT_COUNT
} GIMG_Result;

/**
 * @brief The initialiser every `GIMG_..._INIT` macro expands to: the struct
 * header set, every other field zero. What the header is for follows.
 *
 * Every options or limits struct a caller fills in and hands to the library
 * (GIMG_Limits, GIMG_Load_Options, GIMG_Decode_Options, GIMG_Save_Options,
 * GIMG_Save_Report, GIMG_Resize_Options, GIMG_Color_Transform_Options,
 * GIMG_Quantize_Options), and the two the library fills in or calls back
 * through for the caller (GIMG_Diagnostics, GIMG_Stream_Callbacks), starts
 * with the same two fields:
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
 * know, an initialiser writes zero into the two header fields and nothing
 * else, so that the struct is refused where it is used, even when it held a
 * valid header before. That holds for a size smaller than the header too:
 * every layout of the struct begins with the header, so its eight bytes are
 * the struct's whatever size is passed.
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
 * @brief What a load's or a decode's recovery was from: GIMG_Diagnostic.cause.
 *
 * A strict load or decode (GIMG_Load_Options.strict,
 * GIMG_Decode_Options.strict) refuses a recovery with the result its cause
 * names, so that a caller can tell a damaged file from a valid one this
 * library cannot hold. The numeric values are fixed.
 */
typedef enum {
  /** Not a recovery: an error a call stopped at, a save report's entry, or
   * one a caller appended with gimg_diagnostics_append(). */
  GIMG_DIAG_CAUSE_NONE = 0,
  /** The file breaks its specification - a value it does not define, a
   * field that contradicts another, data that ends early - and the reader
   * went on in a defined way. Strict: GIMG_ERR_CORRUPT. */
  GIMG_DIAG_CAUSE_DAMAGE = 1,
  /** The file is valid and states something this library's model cannot
   * hold - a ratio too wide for its terms, a gamma outside the range a
   * transfer curve is applied with - which was left out. Strict:
   * GIMG_ERR_UNSUPPORTED. */
  GIMG_DIAG_CAUSE_UNREPRESENTABLE = 2,
  /** Left out because the memory for it was refused. Strict:
   * GIMG_ERR_OOM. */
  GIMG_DIAG_CAUSE_MEMORY = 3,
  /** Left out because it is past a limit - the caller's GIMG_Limits, or
   * the default of a limit the caller did not set (a metadata block larger
   * than GIMG_Limits.max_metadata_size's default). Strict: GIMG_ERR_LIMIT. */
  GIMG_DIAG_CAUSE_LIMIT = 4,
  GIMG_DIAG_CAUSE_COUNT
} GIMG_Diag_Cause;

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
   * for each codec is in \ref api_options_decode_diagnostics
   * "What a decode or a load recovers from". */
  uint32_t part_index;
  /** For a load's or a decode's recovery, the GIMG_Diag_Cause it was from:
   * the warning a lenient call appends and the error a strict call leaves
   * carry the same cause. GIMG_DIAG_CAUSE_NONE for anything else. Held as a
   * byte; the values are GIMG_Diag_Cause's. */
  uint8_t cause;
  uint8_t _reserved[7]; ///< Zero; room to grow.
} GIMG_Diagnostic;

/**
 * @brief Diagnostics payload (list of diagnostics; no silent truncation).
 *
 * Made by its initialiser like every options struct (see
 * \ref GIMG_STRUCT_HEADER_INIT): `GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;`
 * or gimg_diagnostics_default(&d). Every call that takes one -
 * gimg_doc_load(), a decode through GIMG_Decode_Options.diagnostics, a save
 * through GIMG_Save_Report.diagnostics, gimg_diagnostics_append() - refuses a
 * list its initialiser did not make with GIMG_ERR_INVALID, having read nothing
 * else in it, so that a list left uninitialised or zeroed by hand is not
 * appended to through a garbage pointer.
 *
 * The list grows through @a allocator, NULL meaning the default. Set it after
 * initialising and before the first entry is appended: clear and destroy free
 * the entries through the allocator the struct names when they run. Call
 * gimg_diagnostics_clear() or gimg_diagnostics_destroy() when done.
 */
typedef struct {
  uint32_t struct_size;  ///< Header; see \ref GIMG_STRUCT_HEADER_INIT.
  uint32_t struct_magic; ///< Header: ::GIMG_DIAGNOSTICS_MAGIC.
  GIMG_Diagnostic * items;        ///< The diagnostics, in the order they were appended.
  size_t count;                   ///< Number of diagnostics in use.
  size_t capacity;                ///< Number of diagnostics @a items has room for.
  const GIMG_Allocator * allocator; ///< Allocator for the list, or NULL for the default.
} GIMG_Diagnostics;

/** GIMG_Diagnostics.struct_magic. */
#define GIMG_DIAGNOSTICS_MAGIC 0x47494D09u

/**
 * @brief A GIMG_Diagnostics initialiser, for a declaration: the header set,
 * the list empty, the allocator the default. Set the allocator afterwards if
 * the list is to grow through another.
 */
#define GIMG_DIAGNOSTICS_INIT                                                  \
  GIMG_STRUCT_HEADER_INIT(GIMG_Diagnostics, GIMG_DIAGNOSTICS_MAGIC)

/**
 * @brief Initialise an empty diagnostics list: the header, no entries and the
 * default allocator. Whatever @p d held is overwritten, not freed: clear or
 * destroy a list that holds entries first.
 *
 * A call handed a GIMG_Diagnostics not made by this or by
 * GIMG_DIAGNOSTICS_INIT returns GIMG_ERR_INVALID (see
 * \ref GIMG_STRUCT_HEADER_INIT).
 * @param d List to initialise, or NULL (nothing is done).
 * @param struct_size `sizeof *d` as the caller compiled it; the
 *   gimg_diagnostics_default() macro passes it.
 */
GIMG_API void gimg_diagnostics_init(GIMG_Diagnostics * d, size_t struct_size);

/** @brief gimg_diagnostics_init() with the caller's `sizeof`. */
#define gimg_diagnostics_default(d) gimg_diagnostics_init((d), sizeof *(d))

/**
 * @brief Append one diagnostic (grows the list using the diagnostics' allocator).
 * @param diagnostics The list, made by its initialiser.
 * @param codec_name Codec name (e.g. "png"); stored by reference.
 * @param offset Stream offset when relevant (e.g. chunk start).
 * @param chunk_or_tag_id Chunk type or tag (e.g. PNG 4-byte type as uint32_t).
 * @param severity Warning or error; another value is GIMG_ERR_INVALID.
 * @param recommended_action Optional message (e.g. "increase max_chunk_size");
 *   stored by reference, may be NULL.
 * @return GIMG_OK; GIMG_ERR_OOM if the list could not grow; GIMG_ERR_INVALID
 *   for a NULL list, one its initialiser did not make or a @p severity
 *   outside GIMG_Diag_Severity, the list then left as it was.
 *
 * The appended diagnostic's item_index and part_index are GIMG_DIAG_NO_INDEX,
 * and its cause GIMG_DIAG_CAUSE_NONE.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_diagnostics_append(GIMG_Diagnostics * diagnostics,
    const char * codec_name, size_t offset, uint32_t chunk_or_tag_id,
    GIMG_Diag_Severity severity, const char * recommended_action);

/**
 * @brief Free the entries and set count and capacity to zero, keeping the
 * header and the allocator, so the list can be appended to again. Idempotent.
 * A list its initialiser did not make is left untouched: its pointers cannot
 * be trusted to free.
 */
GIMG_API void gimg_diagnostics_clear(GIMG_Diagnostics * d);

/**
 * @brief Free the entries and zero the whole struct, header included, so that
 * a destroyed list is refused until it is initialised again. A list its
 * initialiser did not make is left untouched.
 */
GIMG_API void gimg_diagnostics_destroy(GIMG_Diagnostics * d);

/**
 * @brief Get a human-readable string for a result code.
 * @param result The result code.
 * @return Static string describing the result, or "unknown" for a value
 *   outside GIMG_Result.
 */
GIMG_API const char * gimg_result_string(GIMG_Result result);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GIMG_CORE_H
