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
 * Internal codec registry structures and load/save/decode callbacks.
 */

#ifndef GHOTI_IO_GIMG_SRC_CODEC_CODEC_INTERNAL_H
#define GHOTI_IO_GIMG_SRC_CODEC_CODEC_INTERNAL_H

#include <ghoti.io/image/macros.h>

#include <ghoti.io/image/allocator.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/stream.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Magic signature for probing.
 */
typedef struct {
  const unsigned char * bytes;
  size_t length;
  size_t offset; ///< Offset in stream where magic appears (usually 0).
} gimg_codec_magic_t;

/**
 * @brief Codec load callback: stream -> document.
 */
typedef GIMG_Result (*gimg_codec_load_fn)(GIMG_Codec * codec,
    GIMG_Stream * stream, const GIMG_Load_Options * options,
    GIMG_Diagnostics * diagnostics, GIMG_Doc ** out_doc);

/**
 * @brief Codec save callback: document -> stream.
 */
typedef GIMG_Result (*gimg_codec_save_fn)(GIMG_Codec * codec,
    const GIMG_Doc * doc, GIMG_Stream * stream, const char * format_name,
    const GIMG_Save_Options * options, GIMG_Save_Report * report);

/**
 * @brief Codec decode callback: item -> raster.
 */
typedef GIMG_Result (*gimg_codec_decode_fn)(GIMG_Codec * codec,
    const GIMG_Item * item, const GIMG_Decode_Options * options,
    GIMG_Raster ** out_raster);

/**
 * @brief Codec callback to free doc->codec_private when document is destroyed.
 */
typedef void (*gimg_codec_free_doc_private_fn)(GIMG_Codec * codec,
    void * codec_private);

/**
 * @brief Optional post-magic probe check.
 *
 * Called after a magic matches. Return non-zero to claim the file, or zero to
 * decline so `gimg_probe` keeps looking. Weak signatures (four zero-heavy
 * bytes with no string) need this so they do not claim unrelated data.
 *
 * @param stream The stream being probed (position unchanged; peek was used).
 * @param peek The bytes already peeked (up to 32).
 * @param peeked How many of those bytes are valid.
 */
typedef int (*gimg_codec_probe_fn)(GIMG_Stream * stream,
    const unsigned char * peek, size_t peeked);

/**
 * @brief Codec descriptor (registry entry).
 */
struct GIMG_Codec {
  const GIMG_Allocator * allocator;
  char * name;
  gimg_codec_magic_t * magics;
  size_t magic_count;
  unsigned int capabilities;  ///< Read/write etc. (bitmask for later).
  gimg_codec_load_fn load_cb;
  gimg_codec_save_fn save_cb;
  gimg_codec_decode_fn decode_cb;
  gimg_codec_free_doc_private_fn free_doc_private;
  gimg_codec_probe_fn probe_cb; ///< NULL = magic alone is enough.
};

/**
 * @brief Add a second (or third) magic to a codec already created.
 *
 * gimg_codec_create_stub_with_allocator() takes one, which is all a format
 * with one spelling of its header needs. TIFF has four - a byte order marker
 * crossed with a version number - and refusing three of them because the
 * constructor takes one would be the shape of a defect this codebase has
 * already had: a magic tested before the byte order rejects one whole
 * endianness.
 *
 * @return GIMG_OK, or GIMG_ERR_OOM with the codec's existing magics intact.
 */
GIMG_NODISCARD GIMG_Result gimg_codec_add_magic(
    GIMG_Codec * codec, const void * bytes, size_t length, size_t offset);

/**
 * @brief Run a writer so that it leaves the caller's stream untouched unless
 * it succeeds.
 *
 * The file is composed in a memory stream and handed over only once @p body
 * has returned GIMG_OK, so a refusal found after the first byte had been
 * produced - an allocation the memory cap turns down while a later segment is
 * built, a feature the output cannot express - writes nothing. Only a failing
 * sink can leave a partial file, and that is reported as the error it is.
 * report->bytes_written is the size of the file on success and zero on any
 * failure.
 */
GIMG_NODISCARD GIMG_Result gimg_codec_save_staged(GIMG_Codec * codec, gimg_codec_save_fn body,
    const GIMG_Doc * doc, GIMG_Stream * stream, const char * format_name,
    const GIMG_Save_Options * options, GIMG_Save_Report * report);

/**
 * @brief Set load callback (internal; used by codec registration).
 */
void gimg_codec_set_load_cb(GIMG_Codec * codec, gimg_codec_load_fn fn);

/**
 * @brief Set save callback (internal; used by codec registration).
 */
void gimg_codec_set_save_cb(GIMG_Codec * codec, gimg_codec_save_fn fn);

/**
 * @brief Set decode callback (internal; used by codec registration).
 */
void gimg_codec_set_decode_cb(GIMG_Codec * codec, gimg_codec_decode_fn fn);

/**
 * @brief Set free_doc_private callback (internal; used by codec registration).
 */
void gimg_codec_set_free_doc_private(GIMG_Codec * codec,
    gimg_codec_free_doc_private_fn fn);

/**
 * @brief Set optional post-magic probe callback.
 */
void gimg_codec_set_probe_cb(GIMG_Codec * codec, gimg_codec_probe_fn fn);

/**
 * Register one of the built-in codecs from its constructor, which has no one
 * to report to. A codec that cannot be registered (no memory for the
 * registry, or a name already taken) is freed rather than leaked, and its
 * format is then GIMG_ERR_UNSUPPORTED like any format with no codec.
 */
void gimg_codec_register_builtin(GIMG_Codec * codec);

/**
 * Free a codec that was never registered: its name, its magic numbers (every
 * one of which it owns) and itself. For a constructor that could not finish
 * setting a codec up, so that a half-made codec is neither leaked nor
 * registered.
 */
void gimg_codec_discard(GIMG_Codec * codec);

/**
 * @name Option values (option_values.c)
 *
 * Whether every field of an options struct holds a value its documentation
 * defines. A call refuses one that does not with GIMG_ERR_INVALID before it
 * does anything else, whatever format it reaches: no field is clamped, and
 * none is read as its nearest valid value. NULL options are in range.
 * @{
 */

/** GIMG_Load_Options: `strict`, `bmp_rgb32_alpha`, `tiff_narrowing`,
 * `webp_late_alph`, `jpeg_duplicate_jfif`, `jpeg_app_after_scan`,
 * `png_duplicate_chunk`, `png_misplaced_chunk`, `png_apng_errors`, `png_bad_data`,
 * `ico_png_orientation`, and
 * `_reserved` all zero. */
bool gimg_load_options_in_range(const GIMG_Load_Options * options);

/** GIMG_Decode_Options: `strict`, `jpeg_zero_fill_truncated_scans`,
 * `jpeg_hierarchical_unclamped`, `jpeg_requantized`, `jpeg_chroma_upsampling`,
 * `jpeg_precision`,
 * `gif_background`, `anim_keep`, `anim_backward`, `png_gray_canvas`,
 * `png_srgb_chrm_gama`, and `_reserved` all zero. */
bool gimg_decode_options_in_range(const GIMG_Decode_Options * options);

/**
 * GIMG_Save_Options: NULL when every field is in range, and otherwise the
 * sentence for the first that is not, which names the field and says what
 * it holds - a string literal, for the save report's one GIMG_DIAG_ERROR.
 * Includes a progressive scan script when `jpeg_progressive` is 1.
 */
const char * gimg_save_options_refusal(const GIMG_Save_Options * options);

/**
 * What a CMYK raster's samples mean to a writer: the polarity @p info
 * states, or, when it states none (or @p info is NULL), the one
 * GIMG_Save_Options.cmyk_unstated gives it - GCOL_CMYK_POLARITY_REFLECTION,
 * 0 is no ink, by default and for NULL @p options. Never
 * GCOL_CMYK_POLARITY_UNKNOWN. One answer for every writer, so that one
 * raster is one picture in each.
 */
GCOL_CMYK_Polarity gimg_save_cmyk_polarity(
    const GCOL_Color_Info * info, const GIMG_Save_Options * options);

/** @} */

/**
 * A decoder met damage it has a defined recovery for.  Call it at the point
 * of recovery, before making it, and act on the result:
 *
 * - GIMG_OK: recover.  A GIMG_DIAG_WARNING saying @p what was appended to
 *   options->diagnostics when there is one.
 * - GIMG_ERR_CORRUPT: options->strict is set; do not recover, fail the decode
 *   with this code.  A GIMG_DIAG_ERROR was appended when there are
 *   diagnostics.
 * - GIMG_ERR_OOM: the diagnostics list could not grow; fail with this code.
 *
 * @p options may be NULL (an internal decode with no options), which
 * recovers and reports nothing.  @p what is stored by reference and must be
 * a string literal; it says what was wrong and what the decoder did about
 * it.  @p item_index, @p part_index, @p offset and @p chunk_or_tag_id are as
 * GIMG_Diagnostic describes them; GIMG_DIAG_NO_INDEX where they do not
 * apply, and an offset of 0 where none is known.
 */
GIMG_NODISCARD GIMG_Result gimg_decode_recovered(const GIMG_Decode_Options * options,
    const char * codec_name, uint32_t item_index, uint32_t part_index,
    size_t offset, uint32_t chunk_or_tag_id, const char * what);

/**
 * The result a strict call refuses a recovery of @p cause with:
 * GIMG_ERR_CORRUPT for damage (and for GIMG_DIAG_CAUSE_NONE, which no
 * recovery carries), GIMG_ERR_UNSUPPORTED for what the model cannot hold,
 * GIMG_ERR_OOM and GIMG_ERR_LIMIT for what was left out for memory or a
 * limit.
 */
GIMG_Result gimg_cause_refusal(GIMG_Diag_Cause cause);

/**
 * The one definition of what a recovery is, for a decode and a load alike: a
 * GIMG_DIAG_WARNING carrying @p cause in @p diagnostics (when there is a
 * list) and GIMG_OK, or under @p strict the same entry as the one
 * GIMG_DIAG_ERROR and gimg_cause_refusal(@p cause); GIMG_ERR_OOM when the
 * list cannot grow.
 */
GIMG_NODISCARD GIMG_Result gimg_recovered_as(GIMG_Diagnostics * diagnostics,
    int strict, GIMG_Diag_Cause cause, const char * codec_name,
    uint32_t item_index, uint32_t part_index, size_t offset,
    uint32_t chunk_or_tag_id, const char * what);

/** gimg_recovered_as() with a decode's options (NULL reports nothing and
 * recovers). */
GIMG_NODISCARD GIMG_Result gimg_decode_recovered_as(
    const GIMG_Decode_Options * options, GIMG_Diag_Cause cause,
    const char * codec_name, uint32_t item_index, uint32_t part_index,
    size_t offset, uint32_t chunk_or_tag_id, const char * what);

/**
 * A decoder met something a valid file may hold and this library's model
 * cannot, and left it out: gimg_decode_recovered() with
 * GIMG_DIAG_CAUSE_UNREPRESENTABLE, refused under strict with
 * GIMG_ERR_UNSUPPORTED rather than GIMG_ERR_CORRUPT, which would call a
 * good file bad.
 */
GIMG_NODISCARD GIMG_Result gimg_decode_unrepresented(
    const GIMG_Decode_Options * options, const char * codec_name,
    uint32_t item_index, uint32_t part_index, size_t offset,
    uint32_t chunk_or_tag_id, const char * what);

/**
 * Report a recovery another call made - a nested load or decode, a recovery
 * log - as this decode's, with its own cause: @p e's text, codec, part and
 * tag, restated as of @p item_index and @p offset.
 */
GIMG_NODISCARD GIMG_Result gimg_decode_replay(const GIMG_Decode_Options * options,
    const GIMG_Diagnostic * e, uint32_t item_index, size_t offset);

/**
 * gimg_recovered_as() for damage (GIMG_DIAG_CAUSE_DAMAGE): a
 * GIMG_DIAG_WARNING and GIMG_OK, or under @p strict the one GIMG_DIAG_ERROR
 * and GIMG_ERR_CORRUPT. gimg_decode_recovered() is this with a decode's
 * options.
 */
GIMG_NODISCARD GIMG_Result gimg_recovered(GIMG_Diagnostics * diagnostics, int strict,
    const char * codec_name, uint32_t item_index, uint32_t part_index,
    size_t offset, uint32_t chunk_or_tag_id, const char * what);

/**
 * Something the file holds was left out because the memory for it was
 * refused (@p cause GIMG_ERR_OOM) or because it is past the call's limits
 * (GIMG_ERR_LIMIT): an optional part, such as a thumbnail or a colour profile,
 * without which the call can still return what was asked for.
 *
 * That is not damage in the file, and is not a recovery in the sense of
 * gimg_recovered(): a lenient call appends a GIMG_DIAG_WARNING saying @p what
 * and goes on (GIMG_OK); a strict one appends it as a GIMG_DIAG_ERROR and
 * fails with @p cause, as it does for any other allocation it cannot make,
 * rather than GIMG_ERR_CORRUPT, which would tell the caller a good file is
 * bad and that more memory or wider limits would not help.  GIMG_ERR_OOM
 * when the list cannot grow.  Any other @p cause is GIMG_ERR_INTERNAL: what
 * cannot be read is a recovery, and goes through gimg_recovered().
 */
GIMG_NODISCARD GIMG_Result gimg_left_out(GIMG_Diagnostics * diagnostics,
    int strict, GIMG_Result cause, const char * codec_name,
    uint32_t item_index, uint32_t part_index, size_t offset,
    uint32_t chunk_or_tag_id, const char * what);

/** gimg_left_out() with a decode's options (NULL reports nothing). */
GIMG_NODISCARD GIMG_Result gimg_decode_left_out(
    const GIMG_Decode_Options * options, GIMG_Result cause,
    const char * codec_name, uint32_t item_index, uint32_t part_index,
    size_t offset, uint32_t chunk_or_tag_id, const char * what);

/**
 * A strict load, after the fact.  The codecs' loaders report each load-time
 * recovery as a warning with its cause and carry on; gimg_doc_load() then
 * passes what they appended (@p d from @p mark on) through this.  The first
 * warning of damage, or the first warning when there is none, becomes what
 * gimg_recovered_as() would have appended under strict - the one
 * GIMG_DIAG_ERROR, in the place of the first warning, with nothing after it
 * - and the result is gimg_cause_refusal() of its cause: a file with any
 * damage is GIMG_ERR_CORRUPT whatever else it holds.  With no warning the
 * result is GIMG_OK and @p d is untouched.  NULL @p d is GIMG_OK.
 */
GIMG_NODISCARD GIMG_Result gimg_recoveries_refused(GIMG_Diagnostics * d, size_t mark);

/** True when @p options asks for recoveries to be refused. */
static inline int gimg_decode_is_strict(const GIMG_Decode_Options * options) {
  return options && options->strict;
}

/**
 * Restate the diagnostics a nested decode or load appended - entries from
 * @p mark to the end of @p d - in the terms of the file around it: add
 * @p base_offset (where the nested stream starts in the outer file) to each
 * offset, and, when @p item_index is not GIMG_DIAG_NO_INDEX, set each entry's
 * item to it.  The codec name and part stay the nested codec's.  NULL @p d
 * is a no-op.
 */
void gimg_diag_rebase(GIMG_Diagnostics * d, size_t mark, size_t base_offset,
    uint32_t item_index);

/** Turn every diagnostic from @p mark on into a GIMG_DIAG_WARNING: what a
 * nested load or decode refused, when the outer one goes on without it. One
 * that carries no cause (a refusal) is given @p cause, what the outer one
 * recovers from in going on; a warning keeps its own.  NULL @p d is a
 * no-op. */
void gimg_diag_demote(GIMG_Diagnostics * d, size_t mark, GIMG_Diag_Cause cause);

/** What a recovery from a part refused with @p r is from: GIMG_ERR_UNSUPPORTED
 * a valid part this library cannot hold, GIMG_ERR_OOM and GIMG_ERR_LIMIT what
 * memory or a limit left out, anything else damage. */
GIMG_Diag_Cause gimg_cause_of_refusal(GIMG_Result r);

/**
 * Recoveries kept beside a result that outlives the decode that made them -
 * an animation canvas held for the next frame, a thumbnail decoded at load -
 * so that a later decode built on that result reports them, and refuses under
 * strict, exactly as the decode that made them did.
 */
typedef struct {
  GIMG_Diagnostic * items;
  size_t count;
} gimg_recovery_log_t;

/** Replace @p log's contents with the diagnostics of @p d from @p mark on.
 * @return GIMG_OK or GIMG_ERR_OOM (the log is then empty). */
GIMG_NODISCARD GIMG_Result gimg_recovery_log_set(gimg_recovery_log_t * log,
    const GIMG_Allocator * alloc, const GIMG_Diagnostics * d, size_t mark);

/** Free @p log's contents and empty it. */
void gimg_recovery_log_free(
    gimg_recovery_log_t * log, const GIMG_Allocator * alloc);

/** Report each recovery in @p log through gimg_decode_recovered(), in order,
 * as of @p item_index when that is not GIMG_DIAG_NO_INDEX.  @return the first
 * code other than GIMG_OK, or GIMG_OK. */
GIMG_NODISCARD GIMG_Result gimg_recovery_log_replay(const GIMG_Decode_Options * options,
    const gimg_recovery_log_t * log, uint32_t item_index);

/** Append every diagnostic of @p from to @p to (NULL: nothing to do).
 * @return GIMG_OK or GIMG_ERR_OOM. */
GIMG_NODISCARD GIMG_Result gimg_diag_forward(
    GIMG_Diagnostics * to, const GIMG_Diagnostics * from);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GIMG_SRC_CODEC_CODEC_INTERNAL_H
