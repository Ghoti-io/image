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
 * Read a TIFF's header and image file directories (TIFF 6.0 sections 2, 8).
 *
 * A TIFF is a header naming the offset of the first IFD, and each IFD is a
 * count, that many entries, and the offset of the next one.  Classic TIFF
 * (version 42) uses a 2-byte count, 12-byte entries and a 4-byte next
 * pointer; a value lives in the entry when it is four bytes or fewer.
 * BigTIFF (version 43) uses an 8-byte count, 20-byte entries and an 8-byte
 * next pointer; a value lives in the entry when it is eight bytes or fewer.
 * An entry is a tag, a type, a count, and the bytes that hold the value when
 * it fits and an offset to it when it does not.  Everything else in the
 * format - where the pixels are, how they are compressed, what the samples
 * mean - is a tag, which is why this file is mostly about reading one entry
 * correctly and the rest is a table.
 *
 * Every IFD becomes an item.  A multi-page TIFF is several pictures in one
 * file, which is what items are for and what the GIF, APNG and BMP array
 * loaders already do with them.
 */

#include <ghoti.io/image/macros.h>

#include <ghoti.io/cutil/safemath.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <float.h>
#include <string.h>

#include "../../container/doc_internal.h"
#include "../../core/alloc_internal.h"
#include "../../core/color_desc_internal.h"
#include "../../core/diagnostics_internal.h"
#include "../../core/limits_internal.h"
#include "../../core/resolution_internal.h"
#include "../../core/safe_math_internal.h"
#include "../../meta/meta_internal.h"
#include "../codec_internal.h"
#include "tiff_internal.h"
#include "../../core/result_internal.h"

/**
 * A file offset as a diagnostic carries one.
 *
 * GIMG_Diagnostic.offset is a size_t, and a file may name an offset (a
 * directory, a SubIFD) past its own end and past what a 32-bit size_t holds.
 * Such an offset is reported as SIZE_MAX, which no file of that host can
 * reach, rather than with its high bits cut off, which would name a real and
 * unrelated position in the file. Every offset that fits is reported exactly.
 */
static size_t tiff_diag_at(uint64_t at) {
#if SIZE_MAX < UINT64_MAX
  if (at > (uint64_t)SIZE_MAX) {
    return SIZE_MAX;
  }
#endif
  return (size_t)at;
}

/** Whether @p v fits in a size_t on this host. */
static bool tiff_fits_size(uint64_t v) {
#if SIZE_MAX < UINT64_MAX
  return v <= (uint64_t)SIZE_MAX;
#else
  (void)v;
  return true;
#endif
}

/** Append a load diagnostic tagged with the codec name and a file offset. */
static void tiff_diag(
    GIMG_Diagnostics * d, size_t offset, const char * action) {
  if (!d) {
    return;
  }
  gimg_diag_add(d, "tiff", GIMG_DIAG_NO_INDEX, GIMG_DIAG_NO_INDEX, offset, 0u, GIMG_DIAG_ERROR, action);
}

/** A load diagnostic about page @p page (GIMG_DIAG_ERROR), at @p offset. */
static void tiff_diag_page(GIMG_Diagnostics * d, size_t page, size_t offset,
    const char * action) {
  if (!d) {
    return;
  }
  gimg_diag_add(d, "tiff", (uint32_t)page,
      GIMG_DIAG_NO_INDEX, offset, 0u, GIMG_DIAG_ERROR, action);
}

/** A load-time recovery in page @p page: tag @p tag at @p offset was
 * skipped, dropped or replaced by its default, and the load went on. */
static void tiff_warn_as(GIMG_Diagnostics * d, size_t page, size_t offset,
    uint16_t tag, GIMG_Diag_Cause cause, const char * what) {
  gimg_diag_recovery(d, "tiff", (uint32_t)page, GIMG_DIAG_NO_INDEX, offset,
      (uint32_t)tag, cause, what);
}

/** tiff_warn_as() for damage: an entry TIFF 6.0 does not allow, or one that
 * contradicts another. Most of the load's recoveries are this. */
static void tiff_warn(GIMG_Diagnostics * d, size_t page, size_t offset,
    uint16_t tag, const char * what) {
  tiff_warn_as(d, page, offset, tag, GIMG_DIAG_CAUSE_DAMAGE, what);
}

/** @name What the loader reports when it goes on without a tag @{ */
static const char tiff_msg_unreadable[] =
    "a tag has a type this codec cannot size or values outside the file; "
    "it was skipped";
static const char tiff_msg_empty[] =
    "a tag has no values; it was skipped";
static const char tiff_msg_repeat[] =
    "a tag appears twice in one directory; the first was used";
static const char tiff_msg_oversized[] =
    "a metadata tag is larger than any real one; it was dropped";
static const char tiff_msg_ratio_too_wide[] =
    "the pixel aspect ratio XResolution and YResolution state under "
    "ResolutionUnit 1 has a term past 32 bits in lowest terms; it was "
    "ignored";
static const char tiff_msg_bad_value[] =
    "a tag's value cannot be read (a zero denominator, the wrong type or "
    "too few values); it was ignored";
static const char tiff_msg_resolution_zero[] =
    "XResolution or YResolution is zero, which is no resolution; it was "
    "ignored";
static const char tiff_msg_resolution_unit[] =
    "ResolutionUnit has a value TIFF 6.0 does not define (1, 2 and 3 are); "
    "no resolution or pixel aspect ratio is reported";
static const char tiff_msg_resolution_half[] =
    "only one of XResolution and YResolution is present; no resolution or "
    "pixel aspect ratio is reported";
static const char tiff_msg_default[] =
    "a tag's values are out of range; the default was used instead";
static const char tiff_msg_too_many[] =
    "a JPEG table tag lists more tables than a frame has components; the "
    "extra ones were ignored";
static const char tiff_msg_narrow[] =
    "a tag's value is larger than the field it sets; the tag was skipped";
static const char tiff_msg_predictor_undefined_ignored[] =
    "a Predictor of a value no specification defines (TIFF 6.0 section 14 "
    "defines 1 and 2, and Technical Note 3 adds 3), under a compression "
    "other than LZW or Deflate, where the field has no effect; it was "
    "ignored";
static const char tiff_msg_predictor_damaged_ignored[] =
    "a Predictor that cannot be read (a type this codec cannot size, values "
    "outside the file, or a value larger than its field) under a "
    "compression other than LZW or Deflate, where readers apply none (TIFF "
    "6.0 section 14); it was ignored";
static const char tiff_msg_ycbcr_three[] =
    "a YCbCr subsampling of 3, which TIFF 6.0 section 21 does not define "
    "(it allows 1, 2 and 4); the page was read with the data units the "
    "section lays out for it";
static const char tiff_msg_ycbcr_vert[] =
    "YCbCrSubsampleVert is greater than YCbCrSubsampleHoriz, which TIFF 6.0 "
    "section 21 does not allow; the page was read with the subsampling it "
    "states";
static const char tiff_msg_tile_size[] =
    "TileWidth or TileLength is not a multiple of 16, which TIFF 6.0 section "
    "15 requires; the tiles were read as stored";
static const char tiff_msg_transfer_shape[] =
    "TransferFunction is not one or three tables of 2^BitsPerSample SHORTs "
    "(TIFF 6.0 section 20); it was ignored, and the page states no transfer "
    "function";
static const char tiff_msg_transfer_wide[] =
    "TransferFunction is for samples of more than 16 bits or of floating "
    "point, which this codec does not read as a curve; it was left out, and "
    "the page states no transfer function";
static const char tiff_msg_ycbcr_partial[] =
    "ImageWidth or ImageLength (or a tile's) is not a multiple of the YCbCr "
    "subsampling, which TIFF 6.0 section 21 requires; the last data units "
    "were read padded";
/** @} */

/** @name What the loader says when it refuses a tag that decides how the
 * samples are read @{ */
static const char tiff_msg_decisive_damaged[] =
    "a tag that decides how the samples are read "
    "is damaged or lies outside the file";
static const char tiff_msg_decisive_wide[] =
    "a tag that decides how the samples are read holds a value "
    "larger than its field";
/** @} */

/**
 * Whether a refusal of one directory is damage to that directory (the pages
 * that did read can be kept) rather than a limit, an allocation failure or an
 * internal error (which refuse the whole file, as before).
 */
static bool tiff_damage_tolerable(GIMG_Result r) {
  return r == GIMG_ERR_CORRUPT || r == GIMG_ERR_UNSUPPORTED;
}

/**
 * Record that a directory was dropped and the load went on without it.
 *
 * The reasons the failing directory gave were appended as errors on the way;
 * the load succeeded, so they are demoted to warnings from @p mark on, and
 * one more says what was lost. The directory's refusal @p why says what each
 * is a recovery from: GIMG_ERR_CORRUPT a damaged directory, and
 * GIMG_ERR_UNSUPPORTED a valid one this codec does not read
 * (tiff_damage_tolerable()).
 */
static void tiff_diag_damaged(GIMG_Diagnostics * d, size_t mark, size_t page,
    size_t offset, GIMG_Result why, const char * what) {
  if (!d) {
    return;
  }
  const GIMG_Diag_Cause cause = gimg_cause_of_refusal(why);
  // Every diagnostic of the dropped directory is about the page that names
  // it: the first page dropped from the chain, or the page a dropped level
  // belongs to.
  for (size_t i = mark; i < d->count; i++) {
    // A refusal becomes a recovery from the directory's cause; a warning
    // already said what it recovered from.
    if (d->items[i].cause == GIMG_DIAG_CAUSE_NONE) {
      d->items[i].cause = (uint8_t)cause;
    }
    d->items[i].severity = GIMG_DIAG_WARNING;
    d->items[i].item_index = (uint32_t)page;
  }
  gimg_diag_recovery(d, "tiff", (uint32_t)page, GIMG_DIAG_NO_INDEX, offset, 0u,
      cause, what);
}

// ---------------------------------------------------------------------------
// Byte-order-aware readers
//
// Every multi-byte value in a TIFF is written in the order the header
// declared, which is not necessarily this machine's.  Nothing below reads a
// value any other way.
// ---------------------------------------------------------------------------

static uint16_t tiff_u16(const unsigned char * p, bool be) {
  return be ? (uint16_t)(((uint16_t)p[0] << 8) | p[1])
            : (uint16_t)(((uint16_t)p[1] << 8) | p[0]);
}

static uint32_t tiff_u32(const unsigned char * p, bool be) {
  return be ? (((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
                  ((uint32_t)p[2] << 8) | (uint32_t)p[3])
            : (((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) |
                  ((uint32_t)p[1] << 8) | (uint32_t)p[0]);
}

static uint64_t tiff_u64(const unsigned char * p, bool be) {
  const uint64_t hi = tiff_u32(be ? p : p + 4, be);
  const uint64_t lo = tiff_u32(be ? p + 4 : p, be);
  return (hi << 32) | lo;
}

/** Bytes one value of @p type occupies, or 0 for a type this codec does not
 * know.  An unknown type is not an error by itself - a file may carry tags
 * this codec ignores - but its length cannot be computed, so such an entry is
 * skipped rather than guessed at. */
static size_t tiff_type_size(uint16_t type) {
  switch (type) {
  case GIMG_TIFF_TYPE_BYTE:
  case GIMG_TIFF_TYPE_ASCII:
  case GIMG_TIFF_TYPE_SBYTE:
  case GIMG_TIFF_TYPE_UNDEFINED:
    return 1u;
  case GIMG_TIFF_TYPE_SHORT:
  case GIMG_TIFF_TYPE_SSHORT:
    return 2u;
  case GIMG_TIFF_TYPE_LONG:
  case GIMG_TIFF_TYPE_SLONG:
  case GIMG_TIFF_TYPE_FLOAT:
  case GIMG_TIFF_TYPE_IFD:
    return 4u;
  case GIMG_TIFF_TYPE_RATIONAL:
  case GIMG_TIFF_TYPE_SRATIONAL:
  case GIMG_TIFF_TYPE_DOUBLE:
  case GIMG_TIFF_TYPE_LONG8:
  case GIMG_TIFF_TYPE_SLONG8:
  case GIMG_TIFF_TYPE_IFD8:
    return 8u;
  default:
    return 0u;
  }
}

/**
 * One directory entry, resolved to where its values actually are.
 *
 * The count is 64 bits because BigTIFF's is (classic TIFF's is 32). When
 * tiff_entry_at() succeeds, @a count times the type's size is @a value_bytes,
 * which lies inside the file, so @a count then fits in a size_t on any host and
 * a loop over the values may index them with one.
 */
typedef struct {
  uint16_t tag;
  uint16_t type;
  uint64_t count;
  const unsigned char * values; ///< NULL when the entry is out of bounds.
  size_t value_bytes;
} tiff_entry_t;

/**
 * Point @p out at an entry's values, wherever they are.
 *
 * A value that fits lives in the entry itself, left-justified, in the file's
 * byte order (TIFF 6.0 section 2, "IFD Entry").  Classic TIFF fits four
 * bytes; BigTIFF fits eight.  Anything longer is at the offset the entry
 * holds, and that offset is checked against the end of the file here rather
 * than by every caller.
 */
static bool tiff_entry_at(const gimg_tiff_doc_state_t * st,
    const unsigned char * entry, tiff_entry_t * out) {
  out->tag = tiff_u16(entry + 0, st->big_endian);
  out->type = tiff_u16(entry + 2, st->big_endian);
  out->values = NULL;
  out->value_bytes = 0;

  const unsigned char * value_at;
  uint64_t inline_max;
  if (st->bigtiff) {
    // A 64-bit count, read as one: BigTIFF lets a value pass 4 GiB, and a
    // count held in 32 bits could not name it.
    out->count = tiff_u64(entry + 4, st->big_endian);
    value_at = entry + 12;
    inline_max = 8u;
  }
  else {
    out->count = tiff_u32(entry + 4, st->big_endian);
    value_at = entry + 8;
    inline_max = 4u;
  }

  const uint64_t unit = tiff_type_size(out->type);
  if (unit == 0u) {
    return false; // A type this codec cannot size; the caller skips the tag.
  }
  // Every size and position below is taken at 64 bits and compared with the
  // file before anything is narrowed to a size_t. A value larger than the
  // file cannot lie inside it, which on a host with a 32-bit size_t is every
  // value past 4 GiB: such an entry is refused as outside the file, never cut
  // down to a count that fits.
  if (out->count > UINT64_MAX / unit) {
    return false;
  }
  const uint64_t total = unit * out->count;
  if (total <= inline_max) {
    out->values = value_at;
    out->value_bytes = (size_t)total;
    return true;
  }
  const uint64_t at =
      st->bigtiff ? tiff_u64(value_at, st->big_endian)
                  : (uint64_t)tiff_u32(value_at, st->big_endian);
  const uint64_t file_size = st->file_size;
  if (at > file_size || total > file_size - at) {
    return false;
  }
  out->values = st->file + (size_t)at;
  out->value_bytes = (size_t)total;
  return true;
}

/** The @p index'th value of an entry, widened to 64 bits. Signed types are
 * read as their unsigned counterparts: no tag this codec reads is negative,
 * and a file that makes one negative is saying something this codec would
 * refuse anyway. */
static uint64_t tiff_value(
    const gimg_tiff_doc_state_t * st, const tiff_entry_t * e, size_t index) {
  const size_t unit = tiff_type_size(e->type);
  const unsigned char * p = e->values + (index * unit);
  switch (unit) {
  case 1u:
    return (uint64_t)*p;
  case 2u:
    return (uint64_t)tiff_u16(p, st->big_endian);
  case 4u:
    return (uint64_t)tiff_u32(p, st->big_endian);
  case 8u:
    if (e->type == GIMG_TIFF_TYPE_LONG8 || e->type == GIMG_TIFF_TYPE_SLONG8 ||
        e->type == GIMG_TIFF_TYPE_IFD8) {
      return tiff_u64(p, st->big_endian);
    }
    // A RATIONAL is two LONGs; callers that want both read them directly.
    return (uint64_t)tiff_u32(p, st->big_endian);
  default:
    return 0u;
  }
}

static const char tiff_msg_retained[] =
    "the directories hold more metadata than this codec keeps";

/**
 * Whether the document may keep @p bytes more of what its directories carry.
 *
 * Asked before a copy is made, so that a value the budget refuses is never
 * allocated: a BYTE-typed StripOffsets of N entries is N bytes of file and
 * 8N bytes of array, and BigTIFF lets N pass 2^32.  At 64 bits, so that the
 * answer is the same with a 32-bit size_t.  tiff_append_ifd() still adds up
 * what a whole directory kept, which this does not see.
 */
static bool tiff_retain_fits(
    const gimg_tiff_doc_state_t * st, uint64_t bytes) {
  return st->retained <= GIMG_TIFF_MAX_RETAINED &&
      bytes <= (uint64_t)(GIMG_TIFF_MAX_RETAINED - st->retained);
}

/** The refusal of a value the retained budget does not allow, at entry
 * @p entry_at of page @p page. */
GIMG_NODISCARD static GIMG_Result tiff_retain_refused(
    GIMG_Diagnostics * d, size_t page, size_t entry_at) {
  tiff_diag_page(d, page, entry_at, tiff_msg_retained);
  return GIMG_ERR_LIMIT;
}

/** The refusal of a metadata value larger than the caller's
 * max_metadata_size. */
GIMG_NODISCARD static GIMG_Result tiff_metadata_refused(
    GIMG_Diagnostics * d, size_t page, size_t entry_at) {
  tiff_diag_page(d, page, entry_at, "increase max_metadata_size");
  return GIMG_ERR_LIMIT;
}

/** Copy an entry's values into a freshly allocated uint64_t array. */
GIMG_NODISCARD static GIMG_Result tiff_value_array(const gimg_tiff_doc_state_t * st,
    const tiff_entry_t * e, GIMG_Diagnostics * diag, size_t page,
    size_t entry_at, uint64_t ** out_values, size_t * out_count) {
  *out_values = NULL;
  *out_count = 0;
  if (e->count == 0u) {
    return GIMG_OK;
  }
  // The count fits in a size_t (tiff_entry_t says why); the array is eight
  // times it, which is asked of the budget at 64 bits before it is made.
  if (e->count > UINT64_MAX / sizeof(uint64_t) ||
      !tiff_retain_fits(st, e->count * sizeof(uint64_t))) {
    return tiff_retain_refused(diag, page, entry_at);
  }
  const size_t n = (size_t)e->count;
  uint64_t * v = (uint64_t *)gimg_malloc(st->allocator, n * sizeof(uint64_t));
  if (!v) {
    return GIMG_ERR_OOM;
  }
  for (size_t i = 0; i < n; i++) {
    v[i] = tiff_value(st, e, i);
  }
  *out_values = v;
  *out_count = n;
  return GIMG_OK;
}

const uint16_t gimg_tiff_info_tags[GIMG_TIFF_INFO_COUNT] = {
    GIMG_TIFF_TAG_DOCUMENT_NAME, GIMG_TIFF_TAG_MAKE, GIMG_TIFF_TAG_MODEL,
    GIMG_TIFF_TAG_PAGE_NAME, GIMG_TIFF_TAG_SOFTWARE, GIMG_TIFF_TAG_DATE_TIME,
    GIMG_TIFF_TAG_ARTIST, GIMG_TIFF_TAG_HOST_COMPUTER, GIMG_TIFF_TAG_COPYRIGHT,
};

static int tiff_info_slot(uint16_t tag) {
  for (size_t i = 0; i < GIMG_TIFF_INFO_COUNT; i++) {
    if (gimg_tiff_info_tags[i] == tag) {
      return (int)i;
    }
  }
  return -1;
}

/** True when every byte is NUL, which is an ASCII tag with nothing in it. */
static bool tiff_ascii_blank(const unsigned char * p, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (p[i] != 0u) {
      return false;
    }
  }
  return true;
}

/**
 * One informational ASCII tag.
 *
 * The count in a well-formed file includes a trailing NUL, and a real file
 * sometimes omits it, so the copy grows by one byte when the last byte is
 * not already NUL. Copyright is two notices separated by a NUL, so the copy
 * keeps every byte: strlen would keep only the first notice, and a leading
 * NUL is a missing photographer notice rather than an absent tag.
 */
GIMG_NODISCARD static GIMG_Result tiff_take_ascii(gimg_tiff_doc_state_t * st,
    const GIMG_Limits * limits, const tiff_entry_t * e, GIMG_Diagnostics * diag,
    size_t page, size_t entry_at, char ** slot, size_t * slot_size) {
  const gimg_metadata_verdict_t v =
      gimg_metadata_verdict(limits, e->value_bytes);
  if (v == GIMG_METADATA_REFUSED) {
    return tiff_metadata_refused(diag, page, entry_at);
  }
  if (v == GIMG_METADATA_IMPLAUSIBLE || e->value_bytes == 0u || !e->values ||
      tiff_ascii_blank(e->values, e->value_bytes)) {
    return GIMG_OK;
  }
  if (!tiff_retain_fits(st, (uint64_t)e->value_bytes + 1u)) {
    return tiff_retain_refused(diag, page, entry_at);
  }
  const bool terminated = e->values[e->value_bytes - 1u] == 0u;
  const size_t n = e->value_bytes + (terminated ? 0u : 1u);
  char * text = (char *)gimg_malloc(st->allocator, n);
  if (!text) {
    return GIMG_ERR_OOM;
  }
  memcpy(text, e->values, e->value_bytes);
  if (!terminated) {
    text[e->value_bytes] = '\0';
  }
  gimg_free(st->allocator, *slot);
  *slot = text;
  *slot_size = n;
  return GIMG_OK;
}

static void tiff_free_ifd(const GIMG_Allocator * a, gimg_tiff_ifd_t * ifd) {
  gimg_free(a, ifd->block_offsets);
  gimg_free(a, ifd->block_byte_counts);
  gimg_free(a, ifd->color_map);
  gimg_free(a, ifd->icc);
  gimg_free(a, ifd->transfer_tables);
  ifd->transfer_tables = NULL;
  ifd->transfer_tables_count = 0;
  gimg_free(a, ifd->jpeg_tables);
  ifd->jpeg_tables = NULL;
  ifd->jpeg_tables_size = 0;
  gimg_free(a, ifd->description);
  for (size_t i = 0; i < GIMG_TIFF_INFO_COUNT; i++) {
    gimg_free(a, ifd->info[i]);
    ifd->info[i] = NULL;
  }
  gimg_free(a, ifd->xmp);
  gimg_free(a, ifd->ink_names);
  ifd->ink_names = NULL;
  ifd->ink_names_size = 0;
  gimg_free(a, ifd->dot_range);
  ifd->dot_range = NULL;
  ifd->dot_range_count = 0;
  gimg_free(a, ifd->sub_ifds);
  ifd->sub_ifds = NULL;
  ifd->sub_ifd_count = 0;
  ifd->icc = NULL;
  ifd->icc_size = 0;
  ifd->description = NULL;
  ifd->xmp = NULL;
  ifd->xmp_size = 0;
  ifd->block_offsets = NULL;
  ifd->block_byte_counts = NULL;
  ifd->color_map = NULL;
  ifd->block_count = 0;
  ifd->color_map_count = 0;
}

void gimg_tiff_free_doc_state(GIMG_Codec * codec, void * codec_private) {
  (void)codec;
  gimg_tiff_doc_state_t * st = (gimg_tiff_doc_state_t *)codec_private;
  if (!st) {
    return;
  }
  const GIMG_Allocator * a = st->allocator;
  for (size_t i = 0; i < st->ifd_count; i++) {
    tiff_free_ifd(a, &st->ifds[i]);
  }
  gimg_free(a, st->ifds);
  gimg_free(a, st->file);
  gimg_free(a, st);
}

// ---------------------------------------------------------------------------
// One directory
// ---------------------------------------------------------------------------

/** Install the TIFF 6.0 defaults, so a tag's absence means what the
 * specification says it means rather than zero. */
static void tiff_ifd_defaults(gimg_tiff_ifd_t * ifd) {
  memset(ifd, 0, sizeof(*ifd));
  ifd->bits_per_sample = 1u;                  // Section 8.
  ifd->compression = GIMG_TIFF_COMPRESSION_NONE;
  ifd->samples_per_pixel = 1u;
  ifd->planar_config = 1u;
  ifd->resolution_unit = 2u;                  // Inches.
  ifd->sample_format = 1u;                    // Unsigned integer.
  ifd->predictor = 1u;                        // No differencing.
  ifd->role = GIMG_ITEM_IMAGE;
  // CCIR 601-1, which section 21 gives as the default and which is the same
  // set JPEG uses.
  ifd->luma_red = 0.299;
  ifd->luma_green = 0.587;
  ifd->luma_blue = 0.114;
  ifd->ycbcr_h = 2u;
  ifd->ycbcr_v = 2u;
  // The default for YCbCr: luma over its full range, chroma centred on 128.
  // With these the conversion below is the ordinary JPEG one.
  ifd->reference_black_white[0] = 0.0;
  ifd->reference_black_white[1] = 255.0;
  ifd->reference_black_white[2] = 128.0;
  ifd->reference_black_white[3] = 255.0;
  ifd->reference_black_white[4] = 128.0;
  ifd->reference_black_white[5] = 255.0;
  ifd->rows_per_strip = 0xFFFFFFFFu;          // "The whole image in one strip".
  ifd->photometric = 0xFFFFu;                 // No default; absence is an error.
}

/**
 * Read one IFD at @p at into @p ifd.
 *
 * @param out_next Offset of the following IFD, or 0 at the end of the chain.
 */
/**
 * The largest value the field a tag is read into can hold, or 0 for a tag
 * not read into a narrowed integer field.  @p decisive is set for a tag that
 * decides how the samples are read.
 */
static uint64_t tiff_field_max(uint16_t tag, bool * decisive) {
  *decisive = true;
  switch (tag) {
  case GIMG_TIFF_TAG_IMAGE_WIDTH:
  case GIMG_TIFF_TAG_IMAGE_LENGTH:
  case GIMG_TIFF_TAG_ROWS_PER_STRIP:
  case GIMG_TIFF_TAG_TILE_WIDTH:
  case GIMG_TIFF_TAG_TILE_LENGTH:
  case GIMG_TIFF_TAG_T4_OPTIONS:
  case GIMG_TIFF_TAG_T6_OPTIONS:
    return UINT32_MAX;
  case GIMG_TIFF_TAG_BITS_PER_SAMPLE:
  case GIMG_TIFF_TAG_COMPRESSION:
  case GIMG_TIFF_TAG_PHOTOMETRIC:
  case GIMG_TIFF_TAG_SAMPLES_PER_PIXEL:
  case GIMG_TIFF_TAG_PREDICTOR:
  case GIMG_TIFF_TAG_PLANAR_CONFIG:
  case GIMG_TIFF_TAG_FILL_ORDER:
  case GIMG_TIFF_TAG_SAMPLE_FORMAT:
  case GIMG_TIFF_TAG_YCBCR_SUBSAMPLING:
    return UINT16_MAX;
  case GIMG_TIFF_TAG_NEW_SUBFILE_TYPE:
  case GIMG_TIFF_TAG_JPEG_PROC:
  case GIMG_TIFF_TAG_JPEG_RESTART_INTERVAL:
    *decisive = false;
    return UINT32_MAX;
  case GIMG_TIFF_TAG_RESOLUTION_UNIT:
  case GIMG_TIFF_TAG_EXTRA_SAMPLES:
  case GIMG_TIFF_TAG_ORIENTATION:
  case GIMG_TIFF_TAG_INK_SET:
  case GIMG_TIFF_TAG_NUMBER_OF_INKS:
    *decisive = false;
    return UINT16_MAX;
  default:
    *decisive = false;
    return 0u;
  }
}

/**
 * Read the TransferFunction tables of @p n entries each, one or @p three, into
 * @p ifd->transfer.  A grayscale page's curve is the first table's: it has one
 * channel.
 */
GIMG_NODISCARD static GIMG_Result tiff_read_transfer(
    const gimg_tiff_doc_state_t * st, const tiff_entry_t * entry,
    gimg_tiff_ifd_t * ifd, size_t n, bool three) {
  const bool color =
      ifd->photometric != GIMG_TIFF_PHOTOMETRIC_WHITE_IS_ZERO &&
      ifd->photometric != GIMG_TIFF_PHOTOMETRIC_BLACK_IS_ZERO;
  unsigned channels = three && color ? 3u : 1u;
  uint16_t * tables =
      (uint16_t *)gimg_malloc(st->allocator, channels * n * sizeof(uint16_t));
  if (!tables) {
    return GIMG_ERR_OOM;
  }
  for (size_t k = 0; k < channels * n; k++) {
    tables[k] = (uint16_t)tiff_value(st, entry, k);
  }
  if (channels == 3u &&
      memcmp(tables, tables + n, n * sizeof(uint16_t)) == 0 &&
      memcmp(tables, tables + (2u * n), n * sizeof(uint16_t)) == 0) {
    channels = 1u;
  }
  // A WhiteIsZero table runs from white (section 20: "the zeroth element
  // ... will likely be 65535"), so its curve is the reverse of the one the
  // samples are inverted into.
  if (ifd->photometric == GIMG_TIFF_PHOTOMETRIC_WHITE_IS_ZERO) {
    for (size_t k = 0; k < n / 2u; k++) {
      const uint16_t t = tables[k];
      tables[k] = tables[n - 1u - k];
      tables[n - 1u - k] = t;
    }
  }
  gcol_color_info_default(&ifd->transfer);
  bool sampled = false;
  if (channels == 1u) {
    if (!gimg_tiff_transfer_from_table(tables, n, &ifd->transfer)) {
      ifd->transfer.transfer = GCOL_TRANSFER_SAMPLED;
      ifd->transfer.transfer_samples = tables;
      ifd->transfer.transfer_sample_count = n;
      sampled = true;
    }
  }
  else {
    ifd->transfer.transfer = GCOL_TRANSFER_PER_CHANNEL;
    for (unsigned c = 0; c < 3u; c++) {
      GCOL_Curve * curve = &ifd->transfer.channel_curves[c];
      GCOL_Color_Info named;
      gcol_color_info_default(&named);
      if (gimg_tiff_transfer_from_table(tables + (c * n), n, &named)) {
        curve->transfer = named.transfer;
        curve->gamma_value = named.gamma_value;
      }
      else {
        curve->transfer = GCOL_TRANSFER_SAMPLED;
        curve->samples = tables + (c * n);
        curve->sample_count = n;
        sampled = true;
      }
    }
  }
  ifd->has_transfer = true;
  if (sampled) {
    ifd->transfer_tables = tables;
    ifd->transfer_tables_count = channels * n;
  }
  else {
    gimg_free(st->allocator, tables);
  }
  return GIMG_OK;
}

GIMG_NODISCARD static GIMG_Result tiff_read_ifd(gimg_tiff_doc_state_t * st, uint64_t at,
    const GIMG_Limits * limits, GIMG_Diagnostics * diag, size_t page,
    gimg_tiff_ifd_t * ifd, uint64_t * out_next) {
  tiff_ifd_defaults(ifd);
  ifd->file_big_endian = st->big_endian;
  *out_next = 0u;

  const size_t count_bytes = st->bigtiff ? 8u : 2u;
  const size_t entry_bytes = st->bigtiff ? 20u : 12u;
  const size_t next_bytes = st->bigtiff ? 8u : 4u;
  if (at > st->file_size) {
    tiff_diag_page(diag, page, tiff_diag_at(at),
        "the directory begins past the end of the file");
    return GIMG_ERR_CORRUPT;
  }
  const size_t pos = (size_t)at;
  size_t count_end = 0;
  if (!gcu_safe_add_size(pos, count_bytes, &count_end) ||
      count_end > st->file_size) {
    tiff_diag_page(diag, page, pos,
        "the directory begins past the end of the file");
    return GIMG_ERR_CORRUPT;
  }
  uint64_t count64 = st->bigtiff ? tiff_u64(st->file + pos, st->big_endian)
                                 : (uint64_t)tiff_u16(st->file + pos, st->big_endian);
  if (count64 > GIMG_TIFF_MAX_ENTRIES) {
    // Only BigTIFF can say this; its count is 64 bits. Compared at 64 bits,
    // so a count of 2^32 + 1 is not read as 1 on any host.
    tiff_diag_page(diag, page, pos,
        "a directory holds more entries than there are tag numbers, so a tag "
        "repeats");
    return GIMG_ERR_CORRUPT;
  }
  const uint32_t count = (uint32_t)count64;
  size_t entries_bytes = 0;
  size_t after = 0;
  if (!gcu_safe_mul_size((size_t)count, entry_bytes, &entries_bytes) ||
      !gcu_safe_add_size(entries_bytes, count_end, &after) ||
      !gcu_safe_add_size(after, next_bytes, &after) || after > st->file_size) {
    tiff_diag_page(diag, page, pos,
        "the directory runs past the end of the file");
    return GIMG_ERR_CORRUPT;
  }
  *out_next = st->bigtiff ? tiff_u64(st->file + (after - next_bytes), st->big_endian)
                          : (uint64_t)tiff_u32(st->file + (after - next_bytes),
                                st->big_endian);

  uint64_t * strip_offsets = NULL;
  size_t strip_offset_count = 0;
  uint64_t * strip_counts = NULL;
  size_t strip_count_count = 0;
  bool have_tile_width = false, have_tile_height = false;
  tiff_entry_t transfer_entry; // TransferFunction, read after the loop.
  memset(&transfer_entry, 0, sizeof(transfer_entry));
  size_t transfer_entry_at = 0;
  uint64_t seen[1024] = {0}; // one bit per tag number
  GIMG_Result r = GIMG_OK;

  for (uint32_t i = 0; i < count && r == GIMG_OK; i++) {
    tiff_entry_t e;
    // Where this entry is, which is what a warning about it names.
    const size_t entry_at = pos + count_bytes + ((size_t)i * entry_bytes);
    if (!tiff_entry_at(st, st->file + entry_at, &e)) {
      // A type this codec cannot size, or values outside the file.  Skipping
      // is right for a tag nobody reads and wrong for one that decides how to
      // decode; the check after the loop is what separates them, because a
      // required tag that was skipped is a required tag that is missing.
      //
      // The tags that decide how the samples are read are not ones to fall
      // back on: a damaged Compression became "uncompressed", BitsPerSample
      // "one bit", and the page decoded as noise with a success.
      //
      // A Predictor decides only under LZW and Deflate, and the Compression
      // that says which may come later in the directory, so its damage is
      // kept for the support check to judge.
      if (e.tag == GIMG_TIFF_TAG_PREDICTOR) {
        if (!ifd->predictor_damage) {
          ifd->predictor_damage = tiff_msg_decisive_damaged;
          ifd->predictor_damage_at = pos;
          ifd->predictor_damage_entry = entry_at;
        }
        continue;
      }
      switch (e.tag) {
      case GIMG_TIFF_TAG_IMAGE_WIDTH:
      case GIMG_TIFF_TAG_IMAGE_LENGTH:
      case GIMG_TIFF_TAG_BITS_PER_SAMPLE:
      case GIMG_TIFF_TAG_COMPRESSION:
      case GIMG_TIFF_TAG_PHOTOMETRIC:
      case GIMG_TIFF_TAG_SAMPLES_PER_PIXEL:
      case GIMG_TIFF_TAG_PLANAR_CONFIG:
      case GIMG_TIFF_TAG_SAMPLE_FORMAT:
        tiff_diag_page(diag, page, pos, tiff_msg_decisive_damaged);
        r = GIMG_ERR_CORRUPT;
        break;
      default:
        tiff_warn(diag, page, entry_at, e.tag, tiff_msg_unreadable);
        if (e.tag == GIMG_TIFF_TAG_TRANSFER_FUNCTION) {
          // Damaged, and reported as damaged: there, so not defaulted.
          ifd->transfer_present = true;
        }
        break;
      }
      continue;
    }
    if (e.count == 0u) {
      // TIFF 6.0 section 2 gives every entry at least one value.
      tiff_warn(diag, page, entry_at, e.tag, tiff_msg_empty);
      continue;
    }
    // The first occurrence of a tag wins.  TIFF 6.0 section 2 has each tag
    // once, and a repeat would redo the work of the first (and, for a blob,
    // allocate and copy it again) for nothing.
    if ((seen[e.tag >> 6] >> (e.tag & 63u)) & 1u) {
      tiff_warn(diag, page, entry_at, e.tag, tiff_msg_repeat);
      continue;
    }
    seen[e.tag >> 6] |= (uint64_t)1u << (e.tag & 63u);
    {
      const int slot = tiff_info_slot(e.tag);
      if (slot >= 0) {
        if (gimg_metadata_verdict(limits, e.value_bytes) ==
            GIMG_METADATA_IMPLAUSIBLE) {
          tiff_warn_as(diag, page, entry_at, e.tag, GIMG_DIAG_CAUSE_LIMIT,
              tiff_msg_oversized);
        }
        r = tiff_take_ascii(st, limits, &e, diag, page, entry_at,
            &ifd->info[slot], &ifd->info_size[slot]);
        continue;
      }
    }
    {
      // Each of these is read into a field narrower than 64 bits.  A value
      // that does not fit used to be cut down to one that does - a LONG
      // Compression of 65537 read as 1, uncompressed - so it is refused for
      // a tag that decides how the samples are read, and skipped (with a
      // warning) for the others.
      bool decisive = false;
      const uint64_t max = tiff_field_max(e.tag, &decisive);
      if (max != 0u) {
        size_t n = 1u;
        if (e.tag == GIMG_TIFF_TAG_BITS_PER_SAMPLE) {
          n = (size_t)e.count;
        }
        else if (e.tag == GIMG_TIFF_TAG_YCBCR_SUBSAMPLING) {
          n = e.count < 2u ? (size_t)e.count : 2u;
        }
        bool fits = true;
        for (size_t k = 0; k < n && fits; k++) {
          fits = tiff_value(st, &e, k) <= max;
        }
        if (!fits) {
          if (e.tag == GIMG_TIFF_TAG_PREDICTOR) {
            // Judged in the support check, as an unreadable one is above.
            if (!ifd->predictor_damage) {
              ifd->predictor_damage = tiff_msg_decisive_wide;
              ifd->predictor_damage_at = entry_at;
              ifd->predictor_damage_entry = entry_at;
            }
          }
          else if (decisive) {
            tiff_diag_page(diag, page, entry_at, tiff_msg_decisive_wide);
            r = GIMG_ERR_CORRUPT;
          }
          else {
            tiff_warn(diag, page, entry_at, e.tag, tiff_msg_narrow);
          }
          continue;
        }
      }
    }
    switch (e.tag) {
    case GIMG_TIFF_TAG_IMAGE_WIDTH:
      ifd->width = (uint32_t)tiff_value(st, &e, 0);
      break;
    case GIMG_TIFF_TAG_IMAGE_LENGTH:
      ifd->height = (uint32_t)tiff_value(st, &e, 0);
      break;
    case GIMG_TIFF_TAG_BITS_PER_SAMPLE: {
      // One value per sample, and this codec reads only files where they
      // agree.  A file that stores eight bits of red beside four of green is
      // legal and is refused below by name, rather than by reading the first
      // value and quietly getting the rest wrong.
      ifd->bits_per_sample = (uint16_t)tiff_value(st, &e, 0);
      for (size_t k = 1; k < (size_t)e.count; k++) {
        if ((uint16_t)tiff_value(st, &e, k) != ifd->bits_per_sample) {
          ifd->bits_per_sample = 0u; // Refused by the support check.
          break;
        }
      }
      break;
    }
    case GIMG_TIFF_TAG_COMPRESSION:
      ifd->compression = (uint16_t)tiff_value(st, &e, 0);
      break;
    case GIMG_TIFF_TAG_PHOTOMETRIC:
      ifd->photometric = (uint16_t)tiff_value(st, &e, 0);
      break;
    case GIMG_TIFF_TAG_SAMPLES_PER_PIXEL:
      ifd->samples_per_pixel = (uint16_t)tiff_value(st, &e, 0);
      break;
    case GIMG_TIFF_TAG_ROWS_PER_STRIP:
      ifd->rows_per_strip = (uint32_t)tiff_value(st, &e, 0);
      break;
    case GIMG_TIFF_TAG_PREDICTOR:
      ifd->predictor = (uint16_t)tiff_value(st, &e, 0);
      ifd->predictor_at = entry_at;
      break;
    case GIMG_TIFF_TAG_PLANAR_CONFIG:
      ifd->planar_config = (uint16_t)tiff_value(st, &e, 0);
      break;
    case GIMG_TIFF_TAG_FILL_ORDER:
      ifd->fill_order = (uint16_t)tiff_value(st, &e, 0);
      break;
    case GIMG_TIFF_TAG_T4_OPTIONS:
      ifd->t4_options = (uint32_t)tiff_value(st, &e, 0);
      break;
    case GIMG_TIFF_TAG_T6_OPTIONS:
      ifd->t6_options = (uint32_t)tiff_value(st, &e, 0);
      break;
    case GIMG_TIFF_TAG_SAMPLE_FORMAT:
      ifd->sample_format = (uint16_t)tiff_value(st, &e, 0);
      break;
    case GIMG_TIFF_TAG_RESOLUTION_UNIT:
      ifd->resolution_unit = (uint16_t)tiff_value(st, &e, 0);
      // Kept as read: a unit past 3 is none of the three, so neither a
      // resolution nor a ratio is taken from the directory. Said here, as
      // the zero and the half resolution are, rather than dropped in silence.
      if (ifd->resolution_unit < 1u || ifd->resolution_unit > 3u) {
        tiff_warn(diag, page, entry_at, e.tag, tiff_msg_resolution_unit);
      }
      break;
    case GIMG_TIFF_TAG_EXTRA_SAMPLES:
      ifd->extra_samples = (uint16_t)tiff_value(st, &e, 0);
      ifd->extra_sample_count =
          e.count > UINT16_MAX ? (uint16_t)UINT16_MAX : (uint16_t)e.count;
      ifd->has_extra_samples = true;
      break;
    case GIMG_TIFF_TAG_INK_SET:
      // Section 16. What the values mean is decided by the support check,
      // which knows the photometric and the sample count; here it is only
      // kept, with where it was for a warning about it.
      ifd->ink_set = (uint16_t)tiff_value(st, &e, 0);
      ifd->has_ink_set = true;
      ifd->ink_set_at = entry_at;
      break;
    case GIMG_TIFF_TAG_NUMBER_OF_INKS:
      ifd->number_of_inks = (uint16_t)tiff_value(st, &e, 0);
      ifd->has_number_of_inks = true;
      ifd->number_of_inks_at = entry_at;
      break;
    case GIMG_TIFF_TAG_INK_NAMES:
      // NUL-terminated ASCII strings, one per ink. Copied as the file
      // stored them, a terminator added when the last is missing one, as
      // every other ASCII tag here is.
      if (e.type != GIMG_TIFF_TYPE_ASCII && e.type != GIMG_TIFF_TYPE_BYTE &&
          e.type != GIMG_TIFF_TYPE_UNDEFINED) {
        tiff_warn(diag, page, entry_at, e.tag, tiff_msg_bad_value);
        break;
      }
      if (gimg_metadata_verdict(limits, e.value_bytes) ==
          GIMG_METADATA_IMPLAUSIBLE) {
        tiff_warn_as(diag, page, entry_at, e.tag, GIMG_DIAG_CAUSE_LIMIT,
              tiff_msg_oversized);
      }
      r = tiff_take_ascii(st, limits, &e, diag, page, entry_at,
          &ifd->ink_names, &ifd->ink_names_size);
      ifd->ink_names_at = entry_at;
      break;
    case GIMG_TIFF_TAG_DOT_RANGE: {
      // BYTE or SHORT, 2 or 2 x SamplesPerPixel values. Whether the count
      // and the values are right needs the depth and the sample count, so
      // that is the support check's; a non-integer type is unreadable here.
      // Larger than any page's pairs (GIMG_TIFF_MAX_INKS of them) is
      // malformed whatever SamplesPerPixel says, and is kept short so the
      // check can still say so.
      if (e.type != GIMG_TIFF_TYPE_BYTE && e.type != GIMG_TIFF_TYPE_SHORT &&
          e.type != GIMG_TIFF_TYPE_LONG) {
        tiff_warn(diag, page, entry_at, e.tag, tiff_msg_bad_value);
        break;
      }
      const size_t n = e.count > 2u * (GIMG_TIFF_MAX_INKS + 1u)
          ? 2u * (GIMG_TIFF_MAX_INKS + 1u)
          : (size_t)e.count;
      gimg_free(st->allocator, ifd->dot_range);
      ifd->dot_range =
          (uint32_t *)gimg_malloc(st->allocator, n * sizeof(uint32_t));
      ifd->dot_range_count = 0;
      if (!ifd->dot_range) {
        r = GIMG_ERR_OOM;
        break;
      }
      for (size_t k = 0; k < n; k++) {
        const uint64_t v = tiff_value(st, &e, k);
        ifd->dot_range[k] = v > UINT32_MAX ? UINT32_MAX : (uint32_t)v;
      }
      // A count past the ceiling is remembered as one past any page's
      // 2 x SamplesPerPixel, which the check refuses as malformed.
      ifd->dot_range_count = n;
      ifd->dot_range_at = entry_at;
      break;
    }
    case GIMG_TIFF_TAG_TILE_WIDTH:
      ifd->tile_width = (uint32_t)tiff_value(st, &e, 0);
      have_tile_width = true;
      break;
    case GIMG_TIFF_TAG_TILE_LENGTH:
      ifd->tile_height = (uint32_t)tiff_value(st, &e, 0);
      have_tile_height = true;
      break;
    case GIMG_TIFF_TAG_STRIP_OFFSETS:
    case GIMG_TIFF_TAG_TILE_OFFSETS:
      gimg_free(st->allocator, strip_offsets);
      r = tiff_value_array(st, &e, diag, page, entry_at, &strip_offsets,
          &strip_offset_count);
      break;
    case GIMG_TIFF_TAG_STRIP_BYTE_COUNTS:
    case GIMG_TIFF_TAG_TILE_BYTE_COUNTS:
      gimg_free(st->allocator, strip_counts);
      r = tiff_value_array(st, &e, diag, page, entry_at, &strip_counts,
          &strip_count_count);
      break;
    case GIMG_TIFF_TAG_X_RESOLUTION:
      if (e.value_bytes >= 8u) {
        ifd->x_res_num = tiff_u32(e.values, st->big_endian);
        ifd->x_res_den = tiff_u32(e.values + 4, st->big_endian);
        ifd->has_x_res = ifd->x_res_den != 0u;
      }
      if (!ifd->has_x_res) {
        tiff_warn(diag, page, entry_at, e.tag, tiff_msg_bad_value);
      }
      else if (ifd->x_res_num == 0u) {
        // Zero pixels per unit is a pixel of no size: it used to become a
        // resolution with that axis at 0, or under ResolutionUnit 1 no ratio,
        // without a word.
        ifd->has_x_res = false;
        tiff_warn(diag, page, entry_at, e.tag, tiff_msg_resolution_zero);
      }
      break;
    case GIMG_TIFF_TAG_Y_RESOLUTION:
      if (e.value_bytes >= 8u) {
        ifd->y_res_num = tiff_u32(e.values, st->big_endian);
        ifd->y_res_den = tiff_u32(e.values + 4, st->big_endian);
        ifd->has_y_res = ifd->y_res_den != 0u;
      }
      if (!ifd->has_y_res) {
        tiff_warn(diag, page, entry_at, e.tag, tiff_msg_bad_value);
      }
      else if (ifd->y_res_num == 0u) {
        // Zero pixels per unit is a pixel of no size: it used to become a
        // resolution with that axis at 0, or under ResolutionUnit 1 no ratio,
        // without a word.
        ifd->has_y_res = false;
        tiff_warn(diag, page, entry_at, e.tag, tiff_msg_resolution_zero);
      }
      break;
    case GIMG_TIFF_TAG_STONITS:
      // One DOUBLE.  Anything else - another type, zero, a NaN - is a file
      // that has not said what its luminance is in, which is what absent
      // means too.
      if (e.type == GIMG_TIFF_TYPE_DOUBLE && e.value_bytes >= 8u) {
        const uint64_t raw = tiff_u64(e.values, st->big_endian);
        double v;
        memcpy(&v, &raw, sizeof v);
        if (v > 0.0 && v <= DBL_MAX) {
          ifd->stonits = v;
          ifd->has_stonits = true;
        }
      }
      if (!ifd->has_stonits) {
        tiff_warn(diag, page, entry_at, e.tag, tiff_msg_bad_value);
      }
      break;
    case GIMG_TIFF_TAG_TRANSFER_FUNCTION:
      // Named after the loop, when BitsPerSample and the photometric
      // interpretation it depends on are known whatever order the file put
      // its entries in.
      transfer_entry = e;
      transfer_entry_at = entry_at;
      ifd->transfer_present = true;
      break;
    case GIMG_TIFF_TAG_WHITE_POINT:
      // Two RATIONALs: x then y.  A zero denominator is a division this will
      // not do, and a file that writes one has said nothing.
      if (e.count >= 2u && e.value_bytes >= 16u) {
        uint32_t xn = tiff_u32(e.values, st->big_endian);
        uint32_t xd = tiff_u32(e.values + 4, st->big_endian);
        uint32_t yn = tiff_u32(e.values + 8, st->big_endian);
        uint32_t yd = tiff_u32(e.values + 12, st->big_endian);
        if (xd != 0u && yd != 0u) {
          ifd->white_point.x = (double)xn / (double)xd;
          ifd->white_point.y = (double)yn / (double)yd;
          ifd->has_white_point = true;
          ifd->white_point_at = entry_at;
        }
      }
      if (!ifd->has_white_point) {
        tiff_warn(diag, page, entry_at, e.tag, tiff_msg_bad_value);
      }
      break;
    case GIMG_TIFF_TAG_PRIMARY_CHROMATICITIES:
      // Six RATIONALs: red x,y then green then blue.
      if (e.count >= 6u && e.value_bytes >= 48u) {
        bool ok = true;
        GCOL_Chromaticity got[3];
        for (unsigned int i = 0; i < 3u && ok; i++) {
          const unsigned char * v = e.values + ((size_t)i * 16u);
          uint32_t xn = tiff_u32(v, st->big_endian);
          uint32_t xd = tiff_u32(v + 4, st->big_endian);
          uint32_t yn = tiff_u32(v + 8, st->big_endian);
          uint32_t yd = tiff_u32(v + 12, st->big_endian);
          if (xd == 0u || yd == 0u) {
            ok = false;
            break;
          }
          got[i].x = (double)xn / (double)xd;
          got[i].y = (double)yn / (double)yd;
        }
        if (ok) {
          ifd->primaries[0] = got[0];
          ifd->primaries[1] = got[1];
          ifd->primaries[2] = got[2];
          ifd->has_primaries = true;
          ifd->primaries_at = entry_at;
        }
      }
      if (!ifd->has_primaries) {
        tiff_warn(diag, page, entry_at, e.tag, tiff_msg_bad_value);
      }
      break;
    case GIMG_TIFF_TAG_NEW_SUBFILE_TYPE:
      ifd->subfile_type = (uint32_t)tiff_value(st, &e, 0);
      break;
    case GIMG_TIFF_TAG_SUB_IFDS:
      // A pyramid's levels hang off the full-size image rather than sitting
      // in the main chain (TIFF Technical Note 1). Both spellings exist and
      // both are read; this is the one that says "these belong to me".
      gimg_free(st->allocator, ifd->sub_ifds);
      r = tiff_value_array(st, &e, diag, page, entry_at, &ifd->sub_ifds,
          &ifd->sub_ifd_count);
      break;
    case GIMG_TIFF_TAG_YCBCR_SUBSAMPLING:
      if (e.count >= 2u) {
        ifd->ycbcr_h = (uint16_t)tiff_value(st, &e, 0);
        ifd->ycbcr_v = (uint16_t)tiff_value(st, &e, 1);
      }
      else {
        tiff_warn(diag, page, entry_at, e.tag, tiff_msg_bad_value);
      }
      break;
    case GIMG_TIFF_TAG_YCBCR_COEFFICIENTS:
      if (e.count >= 3u && e.value_bytes >= 24u) {
        double * into[3] = {
            &ifd->luma_red, &ifd->luma_green, &ifd->luma_blue};
        bool fell_back = false;
        for (size_t k = 0; k < 3u; k++) {
          const uint32_t num = tiff_u32(e.values + (k * 8u), st->big_endian);
          const uint32_t den =
              tiff_u32(e.values + (k * 8u) + 4u, st->big_endian);
          if (den != 0u) {
            *into[k] = (double)num / (double)den;
          }
          else {
            fell_back = true; // That coefficient keeps its default.
          }
        }
        // Each coefficient is a share of the luma, so one outside (0, 1) is
        // not a conversion: the 601 defaults stand, as when the tag is absent.
        if (!(ifd->luma_red > 0.0 && ifd->luma_red < 1.0 &&
                ifd->luma_green > 0.0 && ifd->luma_green < 1.0 &&
                ifd->luma_blue > 0.0 && ifd->luma_blue < 1.0)) {
          ifd->luma_red = 0.299;
          ifd->luma_green = 0.587;
          ifd->luma_blue = 0.114;
          fell_back = true;
        }
        if (fell_back) {
          tiff_warn(diag, page, entry_at, e.tag, tiff_msg_default);
        }
      }
      else {
        tiff_warn(diag, page, entry_at, e.tag, tiff_msg_bad_value);
      }
      break;
    case GIMG_TIFF_TAG_REFERENCE_BLACK_WHITE:
      if (e.count >= 6u && e.value_bytes >= 48u) {
        bool fell_back = false;
        for (size_t k = 0; k < 6u; k++) {
          const uint32_t num = tiff_u32(e.values + (k * 8u), st->big_endian);
          const uint32_t den =
              tiff_u32(e.values + (k * 8u) + 4u, st->big_endian);
          if (den != 0u) {
            ifd->reference_black_white[k] = (double)num / (double)den;
          }
          else {
            fell_back = true;
          }
        }
        // A reference span that is not a small positive range scales the
        // samples out of any sensible size; the defaults stand instead.
        const double * rbw = ifd->reference_black_white;
        for (size_t k = 0; k < 6u; k += 2u) {
          if (!(rbw[k] >= 0.0 && rbw[k + 1u] > rbw[k] &&
                  rbw[k + 1u] <= 65535.0)) {
            ifd->reference_black_white[0] = 0.0;
            ifd->reference_black_white[1] = 255.0;
            ifd->reference_black_white[2] = 128.0;
            ifd->reference_black_white[3] = 255.0;
            ifd->reference_black_white[4] = 128.0;
            ifd->reference_black_white[5] = 255.0;
            fell_back = true;
            break;
          }
        }
        if (fell_back) {
          tiff_warn(diag, page, entry_at, e.tag, tiff_msg_default);
        }
      }
      else {
        tiff_warn(diag, page, entry_at, e.tag, tiff_msg_bad_value);
      }
      break;
    case GIMG_TIFF_TAG_ORIENTATION:
      ifd->orientation = (uint16_t)tiff_value(st, &e, 0);
      break;
    case GIMG_TIFF_TAG_IMAGE_DESCRIPTION: {
      // ASCII, NUL-terminated in a well-formed file and not always in a real
      // one, so it is copied with a terminator of our own rather than
      // trusted to carry one.
      {
        // Dropped rather than refused when it is merely implausible, which is
        // what the three tags below do and for the same reason: an oversized
        // description says nothing about whether the picture decodes. Before
        // this check it was the one metadata tag here with no bound at all.
        const gimg_metadata_verdict_t v =
            gimg_metadata_verdict(limits, e.value_bytes);
        if (v == GIMG_METADATA_REFUSED) {
          r = tiff_metadata_refused(diag, page, entry_at);
          break;
        }
        if (v == GIMG_METADATA_IMPLAUSIBLE) {
          tiff_warn_as(diag, page, entry_at, e.tag, GIMG_DIAG_CAUSE_LIMIT,
              tiff_msg_oversized);
          break;
        }
        if (!tiff_retain_fits(st, (uint64_t)e.value_bytes + 1u)) {
          r = tiff_retain_refused(diag, page, entry_at);
          break;
        }
      }
      gimg_free(st->allocator, ifd->description);
      ifd->description = (char *)gimg_malloc(st->allocator, e.value_bytes + 1u);
      if (!ifd->description) {
        r = GIMG_ERR_OOM;
        break;
      }
      memcpy(ifd->description, e.values, e.value_bytes);
      ifd->description[e.value_bytes] = '\0';
      break;
    }
    case GIMG_TIFF_TAG_ICC_PROFILE: {
      {
        // Past what any real profile is, so the file is describing something
        // other than its own colour. Untagged rather than refused, which is
        // what the BMP loader does with the same case and for the same
        // reason: the picture is not wrong. A cap the caller set is different:
        // they asked to be told.
        const gimg_metadata_verdict_t v =
            gimg_metadata_verdict(limits, e.value_bytes);
        if (v == GIMG_METADATA_REFUSED) {
          r = tiff_metadata_refused(diag, page, entry_at);
          break;
        }
        if (v == GIMG_METADATA_IMPLAUSIBLE) {
          tiff_warn_as(diag, page, entry_at, e.tag, GIMG_DIAG_CAUSE_LIMIT,
              tiff_msg_oversized);
          break;
        }
        if (!tiff_retain_fits(st, (uint64_t)e.value_bytes + 1u)) {
          r = tiff_retain_refused(diag, page, entry_at);
          break;
        }
      }
      gimg_free(st->allocator, ifd->icc);
      ifd->icc = (unsigned char *)gimg_malloc(st->allocator, e.value_bytes);
      if (!ifd->icc) {
        r = GIMG_ERR_OOM;
        break;
      }
      memcpy(ifd->icc, e.values, e.value_bytes);
      ifd->icc_size = e.value_bytes;
      ifd->icc_at = entry_at;
      break;
    }
    case GIMG_TIFF_TAG_JPEG_TABLES: {
      {
        // Larger than any table stream is; treated as absent.
        const gimg_metadata_verdict_t v =
            gimg_metadata_verdict(limits, e.value_bytes);
        if (v == GIMG_METADATA_REFUSED) {
          r = tiff_metadata_refused(diag, page, entry_at);
          break;
        }
        if (v == GIMG_METADATA_IMPLAUSIBLE) {
          tiff_warn_as(diag, page, entry_at, e.tag, GIMG_DIAG_CAUSE_LIMIT,
              tiff_msg_oversized);
          break;
        }
        if (!tiff_retain_fits(st, (uint64_t)e.value_bytes + 1u)) {
          r = tiff_retain_refused(diag, page, entry_at);
          break;
        }
      }
      gimg_free(st->allocator, ifd->jpeg_tables);
      ifd->jpeg_tables =
          (unsigned char *)gimg_malloc(st->allocator, e.value_bytes);
      if (!ifd->jpeg_tables) {
        r = GIMG_ERR_OOM;
        break;
      }
      memcpy(ifd->jpeg_tables, e.values, e.value_bytes);
      ifd->jpeg_tables_size = e.value_bytes;
      break;
    }
    case GIMG_TIFF_TAG_JPEG_PROC:
      ifd->jpeg_proc = (uint32_t)tiff_value(st, &e, 0);
      break;
    case GIMG_TIFF_TAG_JPEG_INTERCHANGE_FORMAT:
      ifd->jpeg_interchange_offset = tiff_value(st, &e, 0);
      break;
    case GIMG_TIFF_TAG_JPEG_INTERCHANGE_LENGTH:
      ifd->jpeg_interchange_size = tiff_value(st, &e, 0);
      break;
    case GIMG_TIFF_TAG_JPEG_RESTART_INTERVAL:
      ifd->jpeg_restart_interval = (uint32_t)tiff_value(st, &e, 0);
      break;
    case GIMG_TIFF_TAG_JPEG_Q_TABLES:
    case GIMG_TIFF_TAG_JPEG_DC_TABLES:
    case GIMG_TIFF_TAG_JPEG_AC_TABLES: {
      uint64_t * slot = e.tag == GIMG_TIFF_TAG_JPEG_Q_TABLES
          ? ifd->jpeg_q_tables
          : (e.tag == GIMG_TIFF_TAG_JPEG_DC_TABLES ? ifd->jpeg_dc_tables
                                                   : ifd->jpeg_ac_tables);
      uint8_t * count = e.tag == GIMG_TIFF_TAG_JPEG_Q_TABLES
          ? &ifd->jpeg_q_count
          : (e.tag == GIMG_TIFF_TAG_JPEG_DC_TABLES ? &ifd->jpeg_dc_count
                                                   : &ifd->jpeg_ac_count);
      const size_t n = e.count < GIMG_TIFF_JPEG_MAX_TABLES
          ? (size_t)e.count
          : GIMG_TIFF_JPEG_MAX_TABLES;
      if (n < e.count) {
        tiff_warn(diag, page, entry_at, e.tag, tiff_msg_too_many);
      }
      for (size_t k = 0; k < n; k++) {
        slot[k] = tiff_value(st, &e, k);
      }
      *count = (uint8_t)n;
      break;
    }
    case GIMG_TIFF_TAG_XMP: {
      {
        const gimg_metadata_verdict_t v =
            gimg_metadata_verdict(limits, e.value_bytes);
        if (v == GIMG_METADATA_REFUSED) {
          r = tiff_metadata_refused(diag, page, entry_at);
          break;
        }
        if (v == GIMG_METADATA_IMPLAUSIBLE) {
          tiff_warn_as(diag, page, entry_at, e.tag, GIMG_DIAG_CAUSE_LIMIT,
              tiff_msg_oversized);
          break;
        }
        if (!tiff_retain_fits(st, (uint64_t)e.value_bytes + 1u)) {
          r = tiff_retain_refused(diag, page, entry_at);
          break;
        }
      }
      gimg_free(st->allocator, ifd->xmp);
      ifd->xmp = (unsigned char *)gimg_malloc(st->allocator, e.value_bytes);
      if (!ifd->xmp) {
        r = GIMG_ERR_OOM;
        break;
      }
      memcpy(ifd->xmp, e.values, e.value_bytes);
      ifd->xmp_size = e.value_bytes;
      break;
    }
    case GIMG_TIFF_TAG_COLOR_MAP: {
      // Three runs of 2^BitsPerSample entries: all reds, then greens, then
      // blues, each a 16-bit value (section 8).
      // The count fits in a size_t (see tiff_entry_t); the copy is asked of
      // the retained budget at 64 bits before it is made.
      if (e.count > UINT64_MAX / sizeof(uint16_t) ||
          !tiff_retain_fits(st, e.count * sizeof(uint16_t))) {
        r = tiff_retain_refused(diag, page, entry_at);
        break;
      }
      const size_t entries = (size_t)e.count;
      gimg_free(st->allocator, ifd->color_map);
      ifd->color_map =
          (uint16_t *)gimg_malloc(st->allocator, entries * sizeof(uint16_t));
      if (!ifd->color_map) {
        r = GIMG_ERR_OOM;
        break;
      }
      for (size_t k = 0; k < entries; k++) {
        ifd->color_map[k] = (uint16_t)tiff_value(st, &e, k);
      }
      ifd->color_map_count = entries;
      // TIFF 6.0 section 8 says a ColorMap entry is sixteen bits, and a great
      // many writers store an eight-bit value in the field anyway. Read
      // strictly, such a map makes every colour 1/257th of what was meant and
      // the picture comes back essentially black - not subtly wrong, grossly
      // wrong, and wrong in a way the file gives no other clue about.
      //
      // libtiff guesses, and this codec now guesses the same way, because
      // reading the specification and reading the files disagree here and the
      // files are what a caller has. Measured 2026-09-26 against libtiff
      // 4.7.0 in the pinned image: given a map of 0..255 it answers 255 where
      // this codec answered 1.
      //
      // The guess is safe in the one direction that matters. A map that is
      // genuinely sixteen-bit *and* has every entry below 256 describes an
      // image whose brightest colour is 0.39% of full scale - black to any
      // eye - so misreading it costs a picture that was already black and
      // gains every picture written by the majority of encoders.
      ifd->color_map_is_8bit = true;
      for (size_t k = 0; k < ifd->color_map_count; k++) {
        if (ifd->color_map[k] > 255u) {
          ifd->color_map_is_8bit = false;
          break;
        }
      }
      break;
    }
    default:
      break; // A tag this codec does not read.
    }
  }

  ifd->tiled = have_tile_width && have_tile_height;

  // TransferFunction (TIFF 6.0 section 20): one table of 2^BitsPerSample
  // SHORTs, or three in a row, for RGB, Palette, YCbCr, WhiteIsZero and
  // BlackIsZero samples ("not used with other PhotometricInterpretation
  // types", where it is passed over as it always was). A table is named when
  // it is a curve this library has a name for and carried as the table it is
  // otherwise (tiff_transfer.c). One of the wrong type or count is damage.
  const bool transfer_applies =
      ifd->photometric == GIMG_TIFF_PHOTOMETRIC_WHITE_IS_ZERO ||
      ifd->photometric == GIMG_TIFF_PHOTOMETRIC_BLACK_IS_ZERO ||
      ifd->photometric == GIMG_TIFF_PHOTOMETRIC_RGB ||
      ifd->photometric == GIMG_TIFF_PHOTOMETRIC_PALETTE ||
      ifd->photometric == GIMG_TIFF_PHOTOMETRIC_YCBCR;
  if (r == GIMG_OK && transfer_entry.values && transfer_applies &&
      (ifd->bits_per_sample > 16u || ifd->sample_format == 3u)) {
    tiff_warn_as(diag, page, transfer_entry_at,
        GIMG_TIFF_TAG_TRANSFER_FUNCTION, GIMG_DIAG_CAUSE_UNREPRESENTABLE,
        tiff_msg_transfer_wide);
  }
  else if (r == GIMG_OK && transfer_entry.values && transfer_applies) {
    const size_t n = (size_t)1u << ifd->bits_per_sample;
    const bool one = transfer_entry.count == (uint64_t)n;
    const bool three = transfer_entry.count == 3u * (uint64_t)n;
    if (!(one || three) || transfer_entry.type != GIMG_TIFF_TYPE_SHORT) {
      tiff_warn(diag, page, transfer_entry_at,
          GIMG_TIFF_TAG_TRANSFER_FUNCTION, tiff_msg_transfer_shape);
    }
    else {
      r = tiff_read_transfer(st, &transfer_entry, ifd, n, three);
    }
  }

  // One of the two resolutions alone is half a statement, which neither a
  // resolution nor a ratio can be made from. When the other tag is present
  // and could not be used, that was said where it was read.
  {
    const bool saw_x = (seen[GIMG_TIFF_TAG_X_RESOLUTION >> 6] >>
                           (GIMG_TIFF_TAG_X_RESOLUTION & 63u)) & 1u;
    const bool saw_y = (seen[GIMG_TIFF_TAG_Y_RESOLUTION >> 6] >>
                           (GIMG_TIFF_TAG_Y_RESOLUTION & 63u)) & 1u;
    if (r == GIMG_OK && saw_x != saw_y && (ifd->has_x_res || ifd->has_y_res)) {
      tiff_warn(diag, page, tiff_diag_at(at),
          saw_x ? GIMG_TIFF_TAG_X_RESOLUTION : GIMG_TIFF_TAG_Y_RESOLUTION,
          tiff_msg_resolution_half);
    }
  }

  if (r == GIMG_OK) {
    // A strip and a tile are the same thing to everything downstream: a block
    // of pixels at an offset, with a length.  They are kept in one pair of
    // arrays so that assembling the image is one loop rather than two.
    if (strip_offset_count == 0u || strip_count_count != strip_offset_count) {
      tiff_diag_page(diag, page, tiff_diag_at(at),
          "the offsets and the byte counts do not describe the same blocks");
      r = GIMG_ERR_CORRUPT;
    }
    else {
      ifd->block_offsets = strip_offsets;
      ifd->block_byte_counts = strip_counts;
      ifd->block_count = strip_offset_count;
      strip_offsets = NULL;
      strip_counts = NULL;
    }
  }
  gimg_free(st->allocator, strip_offsets);
  gimg_free(st->allocator, strip_counts);
  if (r != GIMG_OK) {
    tiff_free_ifd(st->allocator, ifd);
  }
  return r;
}

// ---------------------------------------------------------------------------
// What this codec can decode
//
// Refused at load rather than at decode, because gimg_item_decode() has no
// diagnostics parameter and a file rejected for its structure should say
// which rule it broke.
// ---------------------------------------------------------------------------

/**
 * How many blocks the image's geometry implies, so a file that names a
 * different number is saying something inconsistent about itself.
 *
 * PlanarConfiguration 2 stores one whole set of strips or tiles per sample
 * (section 8), so the count multiplies by SamplesPerPixel - which is also
 * what makes the block index enough to say which channel a block carries.
 */
static bool tiff_expected_block_count(
    gimg_tiff_ifd_t * ifd, size_t * out_count) {
  size_t per_plane = 0;
  // Each count is a 32-bit dimension plus a 32-bit block size, rounded up,
  // so the sums are taken at 64 bits: with a 32-bit size_t a width near 2^32
  // and a wide tile wrapped to a handful of tiles, or none, and the page was
  // refused there and read on a 64-bit host.
  if (ifd->tiled) {
    if (ifd->tile_width == 0u || ifd->tile_height == 0u) {
      return false;
    }
    const uint64_t across =
        ((uint64_t)ifd->width + ifd->tile_width - 1u) / ifd->tile_width;
    const uint64_t down =
        ((uint64_t)ifd->height + ifd->tile_height - 1u) / ifd->tile_height;
    if (!tiff_fits_size(across) || !tiff_fits_size(down) ||
        !gcu_safe_mul_size((size_t)across, (size_t)down, &per_plane)) {
      return false;
    }
  }
  else {
    if (ifd->rows_per_strip == 0u) {
      return false;
    }
    // A strip cannot be taller than the image. The default is 2^32-1, which
    // means "the whole thing in one strip", and a hostile file can say
    // anything at all; clamping here means nothing downstream has to wonder
    // whether RowsPerStrip or the height is the real bound.
    if (ifd->rows_per_strip > ifd->height) {
      ifd->rows_per_strip = ifd->height;
    }
    const uint32_t rows = ifd->rows_per_strip;
    per_plane = (size_t)(((uint64_t)ifd->height + rows - 1u) / rows);
  }
  ifd->blocks_per_plane = per_plane;
  if (ifd->planar_config != 2u) {
    *out_count = per_plane;
    return true;
  }
  return gcu_safe_mul_size(per_plane, ifd->samples_per_pixel, out_count);
}

/**
 * The checks every directory gets whatever its samples are: the blocks add
 * up, lie inside the file, and the picture is within the pixel limit.
 */
GIMG_NODISCARD static GIMG_Result tiff_check_blocks(const gimg_tiff_doc_state_t * st,
    gimg_tiff_ifd_t * ifd, const GIMG_Limits * limits,
    GIMG_Diagnostics * diag, size_t which) {
  size_t want_blocks = 0;
  if (!tiff_expected_block_count(ifd, &want_blocks)) {
    tiff_diag_page(diag, which, (size_t)ifd->at,
        "the strip or tile geometry does not add up");
    return GIMG_ERR_CORRUPT;
  }
  if (ifd->block_count != want_blocks) {
    tiff_diag_page(diag, which, (size_t)ifd->at,
        "the image names a different number of blocks than its geometry has");
    return GIMG_ERR_CORRUPT;
  }
  // Every block has to lie inside the file.  Checked here, once, so that
  // decode can read it without re-deciding whether the bytes are there. This
  // is the *stored* extent, which for a compressed block is shorter than the
  // pixels it expands to.
  // Both are compared at 64 bits before either is cast: with a 32-bit size_t
  // the casts took an offset of 2^32 + n for n and accepted the block.
  for (size_t i = 0; i < ifd->block_count; i++) {
    size_t end = 0;
    if (ifd->block_offsets[i] > st->file_size ||
        ifd->block_byte_counts[i] > st->file_size ||
        !gcu_safe_add_size((size_t)ifd->block_offsets[i],
            (size_t)ifd->block_byte_counts[i], &end) ||
        end > st->file_size) {
      tiff_diag_page(diag, which, (size_t)ifd->at,
        "a strip or tile lies outside the file");
      return GIMG_ERR_CORRUPT;
    }
  }

  size_t pixels = 0;
  if (gimg_safe_pixel_count(ifd->width, ifd->height, &pixels) != GIMG_OK) {
    tiff_diag_page(diag, which, (size_t)ifd->at,
        "the pixel count overflows");
    return GIMG_ERR_LIMIT;
  }
  if (limits && limits->max_decoded_pixels &&
      pixels > limits->max_decoded_pixels) {
    tiff_diag_page(diag, which, (size_t)ifd->at,
        "increase max_decoded_pixels");
    return GIMG_ERR_LIMIT;
  }
  // A tile may overhang the image (TIFF 6.0 section 15), but every buffer
  // decode makes is sized from the whole tile, so the tile is held to the
  // pixel limit as well.  The floor keeps a small image with an ordinary
  // 256 x 256 tile readable under a tight limit.
  if (ifd->tiled) {
    size_t tile_pixels = 0;
    size_t allowed = (limits && limits->max_decoded_pixels)
                         ? limits->max_decoded_pixels
                         : GIMG_DEFAULT_MAX_DECODED_PIXELS;
    if (allowed < GIMG_TIFF_MIN_TILE_ALLOWANCE) {
      allowed = GIMG_TIFF_MIN_TILE_ALLOWANCE;
    }
    if (gimg_safe_pixel_count(
            ifd->tile_width, ifd->tile_height, &tile_pixels) != GIMG_OK ||
        tile_pixels > allowed) {
      tiff_diag_page(diag, which, (size_t)ifd->at,
        "a tile is larger than the pixel limit allows");
      return GIMG_ERR_LIMIT;
    }
  }
  // One block's bytes once expanded: one stored row (a tile's is the whole
  // tile's width, padding included) times the rows of it inside the picture,
  // which is what decode expands a block to. Decode sizes every buffer it
  // makes for a block from these and indexes the rows with a size_t, so they
  // are taken here at 64 bits and a block the host cannot address is refused
  // before anything is allocated. On a 64-bit host nothing a file can say
  // reaches this; with a 32-bit size_t a row of 2^32 bits used to wrap, and
  // the converter then read a whole row's samples out of the few bytes the
  // wrapped size had asked the strip for. A LogLuv page's BitsPerSample does
  // not describe what is stored, and its decode sizes its buffer from the
  // pixels instead (tiff_logluv.c).
  if (!gimg_tiff_is_logluv(ifd)) {
    const uint64_t across = ifd->tiled ? ifd->tile_width : ifd->width;
    // RowsPerStrip was clamped to the height above; a tile may overhang.
    const uint64_t rows = !ifd->tiled ? ifd->rows_per_strip
        : (ifd->tile_height < ifd->height ? ifd->tile_height : ifd->height);
    const uint64_t samples =
        ifd->planar_config == 2u ? 1u : ifd->samples_per_pixel;
    const uint64_t row =
        gimg_tiff_row_bytes64(across, samples, ifd->bits_per_sample);
    if ((rows != 0u && row > UINT64_MAX / rows) || !tiff_fits_size(row * rows)) {
      tiff_diag_page(diag, which, (size_t)ifd->at,
          "a strip or tile is larger than this host can address");
      return GIMG_ERR_LIMIT;
    }
  }
  return GIMG_OK;
}

/** @name What the support check reports about a separated page @{ */
static const char tiff_msg_ink_set_unknown[] =
    "InkSet has a value TIFF 6.0 does not define (1 is CMYK, 2 is not); the "
    "inks were read as not CMYK";
static const char tiff_msg_ink_set_not_four[] =
    "InkSet says CMYK (or is absent, which says CMYK) and the page does not "
    "have four inks; the inks were read as not CMYK";
static const char tiff_msg_number_of_inks[] =
    "NumberOfInks disagrees with the samples the page has; the samples were "
    "counted instead";
static const char tiff_msg_ink_names[] =
    "InkNames does not name as many inks as the page has; the names were "
    "dropped";
static const char tiff_msg_dot_range[] =
    "DotRange is malformed (a count other than 2 or 2 x SamplesPerPixel, a "
    "value past the bit depth, or one value for both dots); the default "
    "range was used";
/** @} */

/**
 * The separated-image checks (TIFF 6.0 section 16), and what they resolve.
 *
 * - **Which raster.** A page whose inks are CMYK - InkSet 1, which is also
 *   what an absent InkSet means - decodes to CMYK8 or CMYK16. Any other page
 *   decodes to a GIMG_CHANNEL_UNKNOWN raster of one channel per ink in the
 *   file's order, because nothing about its inks is known beyond what
 *   InkNames says, and a CMYK raster would tell every conversion that they
 *   are cyan, magenta, yellow and black. That is InkSet 2, and also the two
 *   self-contradicting cases recovered from: an InkSet value the
 *   specification does not define, and InkSet 1 on a page without four inks.
 *   Each is a recovery, so a strict load refuses the file instead.
 * - **How many inks.** SamplesPerPixel, which is what the samples are read
 *   by. NumberOfInks only describes it; one that disagrees is ignored, with
 *   a recovery.
 * - **InkNames** must name every ink; if it does not, it is dropped, with a
 *   recovery. Kept, it reaches the document's raw metadata (tiff_load).
 * - **DotRange** is normalised to one pair per ink, or dropped when it is the
 *   default. A malformed one is ignored and the default used, with a
 *   recovery. Decode maps the samples through it; tiff_decode.c says how and
 *   why that loses nothing the file defines.
 *
 * Refused, by name: an ExtraSamples beside the inks (no raster here carries
 * inks and an alpha together), more inks than a raster has channels, a depth
 * other than 8 or 16, and JPEG compression of other than four inks (the JPEG
 * decoder would read three components as YCbCr).
 */
GIMG_NODISCARD static GIMG_Result tiff_check_separated(const GIMG_Allocator * alloc,
    gimg_tiff_ifd_t * ifd, GIMG_Diagnostics * diag, size_t which) {
  const size_t at = (size_t)ifd->at;
  if (ifd->has_extra_samples) {
    tiff_diag_page(diag, which, at,
        "a separated image with extra samples beside its inks; no raster "
        "here carries inks and an alpha together, not read yet");
    return GIMG_ERR_UNSUPPORTED;
  }
  const size_t inks = ifd->samples_per_pixel;
  if (inks > GIMG_TIFF_MAX_INKS) {
    tiff_diag_page(diag, which, at,
        "a separated image with more inks than a raster has channels");
    return GIMG_ERR_UNSUPPORTED;
  }
  if (ifd->bits_per_sample != 8u && ifd->bits_per_sample != 16u) {
    // Eight and sixteen bits are the only depths a separated raster has
    // here, and unlike grey and RGB there is no widening that would be exact
    // - an ink at twelve bits is not a sixteen-bit sample with the low bits
    // zero.
    tiff_diag_page(diag, which, at,
        "a separated image at a depth other than 8 or 16 bits; not read yet");
    return GIMG_ERR_UNSUPPORTED;
  }
  if ((ifd->compression == GIMG_TIFF_COMPRESSION_JPEG ||
          ifd->compression == GIMG_TIFF_COMPRESSION_JPEG_OLD) &&
      inks != 4u) {
    tiff_diag_page(diag, which, at,
        "a JPEG-compressed separated image of other than four inks; not read "
        "yet");
    return GIMG_ERR_UNSUPPORTED;
  }

  ifd->inks_not_cmyk = false;
  if (ifd->has_ink_set && ifd->ink_set == GIMG_TIFF_INK_SET_NOT_CMYK) {
    ifd->inks_not_cmyk = true;
  }
  else if (ifd->has_ink_set && ifd->ink_set != GIMG_TIFF_INK_SET_CMYK) {
    tiff_warn(diag, which, ifd->ink_set_at, GIMG_TIFF_TAG_INK_SET,
        tiff_msg_ink_set_unknown);
    ifd->inks_not_cmyk = true;
  }
  else if (inks != 4u) {
    tiff_warn(diag, which, ifd->has_ink_set ? ifd->ink_set_at : at,
        GIMG_TIFF_TAG_INK_SET, tiff_msg_ink_set_not_four);
    ifd->inks_not_cmyk = true;
  }

  if (ifd->has_number_of_inks && ifd->number_of_inks != inks) {
    tiff_warn(diag, which, ifd->number_of_inks_at,
        GIMG_TIFF_TAG_NUMBER_OF_INKS, tiff_msg_number_of_inks);
  }

  if (ifd->ink_names) {
    // One name per NUL; tiff_take_ascii() made sure the last one has one.
    size_t names = 0;
    for (size_t i = 0; i < ifd->ink_names_size; i++) {
      names += ifd->ink_names[i] == '\0' ? 1u : 0u;
    }
    if (names != inks) {
      tiff_warn(diag, which, ifd->ink_names_at, GIMG_TIFF_TAG_INK_NAMES,
          tiff_msg_ink_names);
      gimg_free(alloc, ifd->ink_names);
      ifd->ink_names = NULL;
      ifd->ink_names_size = 0;
    }
  }

  if (ifd->dot_range) {
    const uint32_t max = (1u << ifd->bits_per_sample) - 1u;
    const size_t n = ifd->dot_range_count;
    bool ok = n == 2u || n == 2u * inks;
    for (size_t k = 0; ok && k < n; k += 2u) {
      ok = ifd->dot_range[k] <= max && ifd->dot_range[k + 1u] <= max &&
          ifd->dot_range[k] != ifd->dot_range[k + 1u];
    }
    bool is_default = true;
    for (size_t k = 0; ok && k < n; k += 2u) {
      is_default = is_default && ifd->dot_range[k] == 0u &&
          ifd->dot_range[k + 1u] == max;
    }
    if (!ok) {
      tiff_warn(diag, which, ifd->dot_range_at, GIMG_TIFF_TAG_DOT_RANGE,
          tiff_msg_dot_range);
    }
    if (!ok || is_default) {
      gimg_free(alloc, ifd->dot_range);
      ifd->dot_range = NULL;
      ifd->dot_range_count = 0;
    }
    else if (n == 2u && inks > 1u) {
      // One pair for every ink, spread from the one the file gave, so that
      // decode reads a pair per channel whichever form the file used. Not
      // asked of the retained budget: it is 255 pairs at most.
      uint32_t * wide =
          (uint32_t *)gimg_malloc(alloc, 2u * inks * sizeof(uint32_t));
      if (!wide) {
        return GIMG_ERR_OOM;
      }
      for (size_t k = 0; k < inks; k++) {
        wide[2u * k] = ifd->dot_range[0];
        wide[(2u * k) + 1u] = ifd->dot_range[1];
      }
      gimg_free(alloc, ifd->dot_range);
      ifd->dot_range = wide;
      ifd->dot_range_count = 2u * inks;
    }
  }
  return GIMG_OK;
}

/**
 * "TileWidth must be a multiple of 16" and "TileLength must be a multiple of
 * 16" (TIFF 6.0 section 15). A tile of any other size is still a rectangle
 * of pixels at an offset, and is read as it is stored, as libtiff reads it
 * ("Nonstandard tile width", measured on 4.7.0, which reads every such file
 * as this codec does); said, as damage, so that a strict load refuses the
 * file the section does not allow. Once per page, at its directory, naming
 * TileWidth when that is one of the two at fault and TileLength otherwise.
 * Called once the page is known to be one this codec reads.
 */
static void tiff_check_tile_size(const gimg_tiff_ifd_t * ifd,
    GIMG_Diagnostics * diag, size_t which) {
  if (!ifd->tiled) {
    return;
  }
  const bool width_off = (ifd->tile_width % 16u) != 0u;
  if (width_off || (ifd->tile_height % 16u) != 0u) {
    tiff_warn(diag, which, (size_t)ifd->at,
        width_off ? GIMG_TIFF_TAG_TILE_WIDTH : GIMG_TIFF_TAG_TILE_LENGTH,
        tiff_msg_tile_size);
  }
}

GIMG_NODISCARD static GIMG_Result tiff_check_supported(const gimg_tiff_doc_state_t * st,
    gimg_tiff_ifd_t * ifd, const GIMG_Limits * limits,
    GIMG_Diagnostics * diag, size_t which) {
  if (ifd->width == 0u || ifd->height == 0u) {
    tiff_diag_page(diag, which, (size_t)ifd->at,
        "an image of zero width or height");
    return GIMG_ERR_CORRUPT;
  }
  if (ifd->photometric == 0xFFFFu) {
    tiff_diag_page(diag, which, (size_t)ifd->at,
        "no PhotometricInterpretation, which has no default (TIFF 6.0 8)");
    return GIMG_ERR_CORRUPT;
  }
  // A Predictor means something under LZW and Deflate only
  // (gimg_tiff_predictor_applies()). Anywhere else the field has no effect:
  // section 14 ties it to LZW and forbids it nowhere, and libtiff ignores it
  // under every other compression, at any value. So a file that carries one
  // there is a valid file read as it is stored, the field set to 1 so that
  // nothing after the load reads a Predictor that means nothing, and nothing
  // is reported: nothing was left out and nothing in it is damaged. (Until
  // 2026-11-30 it was reported as damage, and a strict load refused it.)
  // That is for the values a specification defines, 2 and 3 (section 14,
  // and Technical Note 3's floating-point predictor). Any other value is
  // one no specification defines, which is damage whatever the compression,
  // so it is ignored with a warning of its own, which a strict load
  // refuses. Not for a compression this codec does not read, which is
  // refused below whatever its Predictor says.
  //
  // A Predictor entry that could not be read is different: the entry itself
  // is damaged. Where a Predictor applies, a page whose differencing is
  // unknown cannot be read, and is refused as any tag that decides how the
  // samples are read is; and under a compression this codec does not know,
  // as before. Where none applies, its value would be ignored whatever it
  // was, so the entry is ignored with a warning of its own, damage, which a
  // strict load refuses.
  //
  // Judged here, once the whole directory has been read, so every entry
  // after the damaged one has been read first, and what the directory
  // refuses on its own - a damaged tag that decides how the samples are read,
  // a value past a limit - is the refusal reported, wherever its entry stands:
  // that refuses the page whatever the Predictor says, and this refuses it
  // only where a Predictor applies. The warnings of the entries read on the
  // way come before this refusal. The test
  // TiffPredictor.ADamagedEntryUnderDeflateYieldsToWhatTheDirectoryRefuses
  // pins the order.
  if (ifd->predictor_damage) {
    if (gimg_tiff_predictor_applies(ifd->compression) ||
        !(gimg_tiff_compression_known(ifd->compression) ||
            gimg_tiff_is_logluv(ifd))) {
      tiff_diag_page(
          diag, which, ifd->predictor_damage_at, ifd->predictor_damage);
      return GIMG_ERR_CORRUPT;
    }
    tiff_warn(diag, which, ifd->predictor_damage_entry,
        GIMG_TIFF_TAG_PREDICTOR, tiff_msg_predictor_damaged_ignored);
    ifd->predictor = 1u;
  }
  if (ifd->predictor != 1u &&
      !gimg_tiff_predictor_applies(ifd->compression) &&
      (gimg_tiff_compression_known(ifd->compression) ||
          gimg_tiff_is_logluv(ifd))) {
    if (ifd->predictor != 2u && ifd->predictor != 3u) {
      tiff_warn(diag, which,
          ifd->predictor_at ? ifd->predictor_at : (size_t)ifd->at,
          GIMG_TIFF_TAG_PREDICTOR, tiff_msg_predictor_undefined_ignored);
    }
    ifd->predictor = 1u;
  }
  if (gimg_tiff_is_logluv(ifd)) {
    // A different kind of sample altogether, with checks of its own; the
    // integer ones below would refuse it for its SampleFormat.
    GIMG_Result code = GIMG_OK;
    const char * why = gimg_tiff_logluv_refusal(ifd, &code);
    if (why) {
      tiff_diag_page(diag, which, (size_t)ifd->at, why);
      return code;
    }
    tiff_check_tile_size(ifd, diag, which);
    return tiff_check_blocks(st, ifd, limits, diag, which);
  }
  if (!gimg_tiff_compression_known(ifd->compression)) {
    tiff_diag_page(diag, which, (size_t)ifd->at,
        "a compression method this codec does not undo yet");
    return GIMG_ERR_UNSUPPORTED;
  }
  if (ifd->compression == GIMG_TIFF_COMPRESSION_JPEG ||
      ifd->compression == GIMG_TIFF_COMPRESSION_JPEG_OLD) {
    if (ifd->compression == GIMG_TIFF_COMPRESSION_JPEG_OLD &&
        ifd->jpeg_proc != 0u && ifd->jpeg_proc != 1u) {
      // JPEGProc 14 is lossless, which the 1992 tags describe differently
      // again - a different scan header, no quantization, a predictor
      // selector. Nothing in the sample set uses it and this does not guess.
      tiff_diag_page(diag, which, (size_t)ifd->at,
          "old-style JPEG with a JPEGProc other than baseline");
      return GIMG_ERR_UNSUPPORTED;
    }
    // The frame header inside each strip carries the depth, the component
    // count and the subsampling, and the JPEG decoder reads all three. What
    // the TIFF tags have to do is agree about the shape of the result, since
    // that is what the raster was sized from.
    if (ifd->bits_per_sample != 8u) {
      tiff_diag_page(diag, which, (size_t)ifd->at,
          "JPEG-in-TIFF at a depth other than eight bits; the technical note "
          "that defines compression 7 gives it eight");
      return GIMG_ERR_UNSUPPORTED;
    }
    if (ifd->planar_config != 1u) {
      // PlanarConfiguration 2 with JPEG means one frame per plane, which the
      // technical note allows and nothing writes.
      tiff_diag_page(diag, which, (size_t)ifd->at,
          "JPEG-in-TIFF with PlanarConfiguration 2, which this codec does "
          "not undo");
      return GIMG_ERR_UNSUPPORTED;
    }
  }
  if (ifd->compression == GIMG_TIFF_COMPRESSION_THUNDERSCAN &&
      (ifd->bits_per_sample != 4u || ifd->samples_per_pixel != 1u)) {
    // ThunderScan is four-bit greyscale and nothing else; the coding has no
    // way to say anything wider.
    tiff_diag_page(diag, which, (size_t)ifd->at,
        "ThunderScan on something other than four bits of one sample");
    return GIMG_ERR_CORRUPT;
  }
  const bool ccitt = ifd->compression == GIMG_TIFF_COMPRESSION_CCITT_RLE ||
      ifd->compression == GIMG_TIFF_COMPRESSION_CCITT_T4 ||
      ifd->compression == GIMG_TIFF_COMPRESSION_CCITT_T6;
  if (ccitt) {
    // CCITT codes runs of black and white and nothing else, so a file that
    // declares it beside anything but one bit of one sample is describing
    // something that cannot exist. Saying so by name beats handing the fax
    // decoder a geometry it would fill with the wrong number of rows.
    if (ifd->bits_per_sample != 1u || ifd->samples_per_pixel != 1u) {
      tiff_diag_page(diag, which, (size_t)ifd->at,
          "CCITT compression on something other than one bit of one sample, "
          "which the coding cannot describe (TIFF 6.0 10)");
      return GIMG_ERR_CORRUPT;
    }
    // Uncompressed mode is an escape inside the coded data that switches to
    // literal bits. Nothing writes it - libtiff has never emitted it - and a
    // decoder that skipped the escape would produce plausible-looking
    // rubbish rather than stop, so it is refused where it is declared.
    const uint32_t uncompressed =
        ifd->compression == GIMG_TIFF_COMPRESSION_CCITT_T6
        ? (ifd->t6_options & 2u)
        : (ifd->t4_options & 2u);
    if (uncompressed) {
      tiff_diag_page(diag, which, (size_t)ifd->at,
          "CCITT uncompressed mode, which this codec does not undo");
      return GIMG_ERR_UNSUPPORTED;
    }
  }
  // Here a Predictor applies (LZW or Deflate). 1 and 2 are read. 3 is
  // Technical Note 3's floating-point predictor, which this codec does not
  // undo, on floating-point samples (SampleFormat 3) a valid file it cannot
  // read; on any other samples it contradicts the SampleFormat, since the
  // note defines it for floating point only, and that is damage. Any other
  // value is one no specification defines (section 14 defines 1 and 2), so
  // that is damage too, whatever the compression - it is refused here and
  // ignored with a warning above. libtiff 4.7.0, measured as a black box,
  // refuses all of these under both compressions.
  if (ifd->predictor != 1u && ifd->predictor != 2u) {
    if (ifd->predictor == 3u && ifd->sample_format == 3u) {
      tiff_diag_page(diag, which, (size_t)ifd->at,
          "a Predictor other than 1 or 2; not read yet");
      return GIMG_ERR_UNSUPPORTED;
    }
    tiff_diag_page(diag, which,
        ifd->predictor_at ? ifd->predictor_at : (size_t)ifd->at,
        ifd->predictor == 3u
            ? "the floating-point Predictor (3, Technical Note 3) on samples "
              "that are not floating point (TIFF 6.0 section 19)"
            : "a Predictor of a value no specification defines (TIFF 6.0 "
              "section 14 defines 1 and 2, and Technical Note 3 adds 3)");
    return GIMG_ERR_CORRUPT;
  }
  if (ifd->planar_config != 1u && ifd->planar_config != 2u) {
    tiff_diag_page(diag, which, (size_t)ifd->at,
        "PlanarConfiguration is neither 1 nor 2 (TIFF 6.0 8)");
    return GIMG_ERR_CORRUPT;
  }
  // SampleFormat 4 is "undefined", which section 19 says a reader "would
  // typically treat ... as if the field were not present (i.e. as unsigned
  // integer data)": a writer copying samples it could not interpret.
  if (ifd->sample_format != 1u && ifd->sample_format != 4u) {
    tiff_diag_page(diag, which, (size_t)ifd->at,
        "SampleFormat names something other than an unsigned integer");
    return GIMG_ERR_UNSUPPORTED;
  }
  // Any depth from one to thirty-two. TIFF 6.0 puts no list in section 8 -
  // BitsPerSample is a number - and the reader is a bit-packed one, so six,
  // ten, twelve and fourteen cost nothing beside two and four. Thirty-two is
  // where it stops because that is what one sample fits in here; a file
  // above it is saying something this codec would have to widen its
  // arithmetic for rather than something it is declining to read.
  if (ifd->bits_per_sample == 0u || ifd->bits_per_sample > 32u) {
    // Zero is what the parser leaves when the samples disagree with each
    // other, which is a different statement from "a depth this codec does not
    // read", and the caller is told which.
    tiff_diag_page(diag, which, (size_t)ifd->at,
        ifd->bits_per_sample == 0u
            ? "BitsPerSample differs between samples; not read yet"
            : "a bit depth above thirty-two; not read yet");
    return GIMG_ERR_UNSUPPORTED;
  }
  switch (ifd->photometric) {
  case GIMG_TIFF_PHOTOMETRIC_WHITE_IS_ZERO:
  case GIMG_TIFF_PHOTOMETRIC_BLACK_IS_ZERO:
    if (ifd->samples_per_pixel != 1u) {
      tiff_diag_page(diag, which, (size_t)ifd->at,
        "a grayscale image with more than one sample");
      return GIMG_ERR_UNSUPPORTED;
    }
    break;
  case GIMG_TIFF_PHOTOMETRIC_PALETTE: {
    if (ifd->samples_per_pixel != 1u) {
      tiff_diag_page(diag, which, (size_t)ifd->at,
        "a palette image with more than one sample");
      return GIMG_ERR_UNSUPPORTED;
    }
    if (ifd->bits_per_sample > 16u) {
      // 3 * 2**BitsPerSample entries, which above sixteen bits is a colour
      // map larger than any file holds - and the index would be wider than
      // the map this codec can build.
      tiff_diag_page(diag, which, (size_t)ifd->at,
          "a palette deeper than sixteen bits; not read yet");
      return GIMG_ERR_UNSUPPORTED;
    }
    // 3 * 2**BitsPerSample entries (section 8). At 16 bits that is 196,608
    // of them, which is legal and is what depth/flower-palette-16.tif has.
    const size_t want = (size_t)3u << ifd->bits_per_sample;
    if (ifd->color_map_count < want) {
      tiff_diag_page(diag, which, (size_t)ifd->at,
          "the ColorMap is shorter than the bit depth needs");
      return GIMG_ERR_CORRUPT;
    }
    break;
  }
  case GIMG_TIFF_PHOTOMETRIC_RGB:
    if (ifd->samples_per_pixel != 3u && ifd->samples_per_pixel != 4u) {
      tiff_diag_page(diag, which, (size_t)ifd->at,
        "an RGB image with neither three nor four samples");
      return GIMG_ERR_UNSUPPORTED;
    }
    break;
  case GIMG_TIFF_PHOTOMETRIC_YCBCR:
    if (ifd->samples_per_pixel != 3u) {
      tiff_diag_page(diag, which, (size_t)ifd->at,
        "a YCbCr image without three samples");
      return GIMG_ERR_UNSUPPORTED;
    }
    if (ifd->bits_per_sample != 8u) {
      tiff_diag_page(diag, which, (size_t)ifd->at,
        "YCbCr at a depth other than eight bits");
      return GIMG_ERR_UNSUPPORTED;
    }
    if (ifd->planar_config != 1u) {
      tiff_diag_page(diag, which, (size_t)ifd->at,
        "YCbCr with its channels stored apart");
      return GIMG_ERR_UNSUPPORTED;
    }
    if (ifd->ycbcr_h == 0u || ifd->ycbcr_v == 0u || ifd->ycbcr_h > 4u ||
        ifd->ycbcr_v > 4u) {
      tiff_diag_page(diag, which, (size_t)ifd->at,
        "a YCbCr subsampling the format does not define");
      return GIMG_ERR_CORRUPT;
    }
    // Section 21 gives 1, 2 and 4 as the values of each field, so 3 is a
    // value the format does not define: damage. Its data units are as well defined as the others' - h*v luma
    // samples in rows of h, then Cb and Cr, a unit row spanning v image rows
    // - and they are what a writer of such a file stored, so the page is
    // read with them and the field is said, so that a strict load refuses
    // it. libtiff 4.7.0, measured as a black box, refuses every subsampling
    // but 1, 2 and 4 when it opens the file ("Invalid YCbCr subsampling"),
    // which is no other reading. Under old-style JPEG the 3 becomes the
    // luma's sampling factor in the frame this codec builds, which T.81
    // allows; under JPEG compression the subsampling read is the JPEG's own,
    // and the field is said all the same. Zero has no data unit at all, and
    // a value past 4 is refused above: no reader takes one, and a unit that
    // large is no longer bounded by what the picture needs.
    if (ifd->ycbcr_h == 3u || ifd->ycbcr_v == 3u) {
      tiff_warn(diag, which, (size_t)ifd->at, GIMG_TIFF_TAG_YCBCR_SUBSAMPLING,
          tiff_msg_ycbcr_three);
    }
    // "YCbCrSubsampleVert shall always be less than or equal to
    // YCbCrSubsampleHoriz" (section 21). The data units the section lays out
    // - h*v luma samples, then Cb and Cr, a unit row spanning v image rows -
    // are as well defined at 1x2 or 2x4 as at 2x1, so such a page is read as
    // stored, and said, as damage, so that a strict load refuses it. libtiff
    // 4.7.0, measured, reads 1x2 as this codec does and refuses 1x4 and 2x4
    // outright ("can not handle image"), which is no other reading. Under
    // JPEG compression the subsampling read is the JPEG's own, but the field
    // is still one the section does not allow.
    if (ifd->ycbcr_v > ifd->ycbcr_h) {
      tiff_warn(diag, which, (size_t)ifd->at, GIMG_TIFF_TAG_YCBCR_SUBSAMPLING,
          tiff_msg_ycbcr_vert);
    }
    // Horizontal differencing is defined over rows of pixels, each sample
    // less the one SamplesPerPixel before it (section 14). Subsampled YCbCr
    // has no such rows: it is stored as data units of h*v luma samples and
    // one Cb and one Cr, a unit row spanning v image rows (section 21), and
    // neither section says what a sample is differenced against there. At
    // 1x1 a unit is one pixel and section 14 applies as written. libtiff,
    // measured, differences runs of (unit row / v) bytes at a stride of
    // three, which cuts through data units, and skips the predictor without
    // saying so when that run is not a multiple of three: a by-product of
    // its scanline arithmetic, not a layout. Refused rather than guessed.
    // Only where a predictor applies: under any other compression the check
    // above has already ignored the tag, so a Predictor still 2 here is one
    // the decoder would undo.
    if (ifd->predictor == 2u && (ifd->ycbcr_h != 1u || ifd->ycbcr_v != 1u)) {
      tiff_diag_page(diag, which, (size_t)ifd->at,
          "horizontal differencing on subsampled YCbCr, whose data units "
          "TIFF 6.0 does not say how to difference (sections 14 and 21)");
      return GIMG_ERR_UNSUPPORTED;
    }
    // A strip has to hold whole subsampling units, or the last row of one
    // would be split across two strips with nothing to say so (section 21).
    if (!ifd->tiled && (ifd->rows_per_strip % ifd->ycbcr_v) != 0u &&
        ifd->rows_per_strip < ifd->height) {
      tiff_diag_page(diag, which, (size_t)ifd->at,
          "RowsPerStrip does not hold whole YCbCr subsampling units");
      return GIMG_ERR_CORRUPT;
    }
    // "ImageWidth and ImageLength are constrained to be integer multiples of
    // YCbCrSubsampleHoriz and YCbCrSubsampleVert respectively. TileWidth and
    // TileLength have the same constraints." (section 21). A size that is
    // not is read as it is stored, the last data unit of a row or column
    // holding samples for pixels past the edge, which are dropped: the
    // padded reading every writer of such files means, and libtiff's (it
    // reads every such file this probe built as this codec does). Said, so
    // that a strict load refuses the file the section does not allow. Not
    // for JPEG compression, whose subsampling is the JPEG's own.
    if (ifd->compression != GIMG_TIFF_COMPRESSION_JPEG &&
        ifd->compression != GIMG_TIFF_COMPRESSION_JPEG_OLD &&
        ((ifd->width % ifd->ycbcr_h) != 0u ||
            (ifd->height % ifd->ycbcr_v) != 0u ||
            (ifd->tiled && ((ifd->tile_width % ifd->ycbcr_h) != 0u ||
                               (ifd->tile_height % ifd->ycbcr_v) != 0u)))) {
      tiff_warn(diag, which, (size_t)ifd->at, GIMG_TIFF_TAG_YCBCR_SUBSAMPLING,
          tiff_msg_ycbcr_partial);
    }
    break;
  case GIMG_TIFF_PHOTOMETRIC_CIELAB:
  case GIMG_TIFF_PHOTOMETRIC_ICCLAB:
    // JPEG has already turned the strip into RGB by the time this codec
    // would see it, so a Lab tag beside compression 6 or 7 is describing a
    // conversion that already happened. Refusing here is what keeps that
    // path from converting the samples a second time.
    if (ifd->compression == GIMG_TIFF_COMPRESSION_JPEG ||
        ifd->compression == GIMG_TIFF_COMPRESSION_JPEG_OLD) {
      tiff_diag_page(diag, which, (size_t)ifd->at,
          "JPEG-compressed Lab, whose samples the JPEG decoder has already "
          "converted");
      return GIMG_ERR_UNSUPPORTED;
    }
    if (ifd->samples_per_pixel != 3u && ifd->samples_per_pixel != 4u) {
      tiff_diag_page(diag, which, (size_t)ifd->at,
          "a Lab image with other than three or four samples");
      return GIMG_ERR_UNSUPPORTED;
    }
    if (ifd->bits_per_sample != 8u && ifd->bits_per_sample != 16u) {
      tiff_diag_page(diag, which, (size_t)ifd->at,
          "Lab at a depth other than eight or sixteen bits");
      return GIMG_ERR_UNSUPPORTED;
    }
    // libtiff's reader refuses a white point whose y is zero rather than
    // dividing by it. The same file fails here, at load, where a diagnostic
    // can name the tag.
    if (ifd->has_white_point && (float)ifd->white_point.y == 0.0f) {
      tiff_diag_page(diag, which, (size_t)ifd->at,
        "a Lab WhitePoint whose y is zero");
      return GIMG_ERR_CORRUPT;
    }
    break;
  case 10:
    // PhotometricInterpretation 10 is ITU Lab, a different encoding from 8
    // and 9. Named so a file that carries it is not folded into the generic
    // refusal, which would read as "we have not looked at Lab yet".
    tiff_diag_page(diag, which, (size_t)ifd->at,
        "ITU Lab (PhotometricInterpretation 10); not read yet");
    return GIMG_ERR_UNSUPPORTED;
  case GIMG_TIFF_PHOTOMETRIC_CMYK: {
    const GIMG_Result sr =
        tiff_check_separated(st->allocator, ifd, diag, which);
    if (sr != GIMG_OK) {
      return sr;
    }
    break;
  }
  default:
    tiff_diag_page(diag, which, (size_t)ifd->at,
        "a PhotometricInterpretation this codec does not read yet");
    return GIMG_ERR_UNSUPPORTED;
  }

  tiff_check_tile_size(ifd, diag, which);
  return tiff_check_blocks(st, ifd, limits, diag, which);
}

// ---------------------------------------------------------------------------
// Load
// ---------------------------------------------------------------------------

/**
 * Read one directory into a new slot, check it, and say where it landed.
 *
 * Grows the array, reads, and validates - the three things that used to be
 * spelled inline in the walk and had to be spelled a second time the moment
 * a SubIFD could also be a directory. One function, so a check added to it
 * cannot be added to only one kind of directory.
 */
/**
 * Leave out of a page what it states about its colour and no transform could
 * use (color_desc_internal.h), each with a warning at its entry, which a
 * strict load refuses: a WhitePoint whose y is zero, PrimaryChromaticities
 * with a y of zero or on one line, the two together with no inverse (the
 * primaries go, as a white alone is still a white), and a profile that is not
 * one. They used to be kept whenever their denominators were non-zero, so a
 * file with y = 0 decoded to a raster whose colour transform answered
 * GIMG_ERR_INVALID - the caller's mistake, for a caller who had only loaded a
 * file - and a profile of junk bytes answered GIMG_ERR_UNSUPPORTED.
 *
 * Only what the decode would attach is judged. A Lab page's WhitePoint is the
 * reference white of the conversion, refused at load when its y is zero, and
 * its primaries are not attached; a LogLuv page attaches none of the three.
 */
GIMG_NODISCARD static GIMG_Result tiff_check_color(
    const gimg_tiff_doc_state_t * st, gimg_tiff_ifd_t * ifd,
    GIMG_Diagnostics * diag, size_t which) {
  if (gimg_tiff_is_logluv(ifd)) {
    return GIMG_OK;
  }
  const bool lab = ifd->photometric == GIMG_TIFF_PHOTOMETRIC_CIELAB ||
      ifd->photometric == GIMG_TIFF_PHOTOMETRIC_ICCLAB;
  if (!lab) {
    if (ifd->has_white_point &&
        !gimg_color_white_usable(ifd->white_point)) {
      tiff_warn(diag, which, ifd->white_point_at, GIMG_TIFF_TAG_WHITE_POINT,
          gimg_color_msg_white);
      ifd->has_white_point = false;
    }
    GCOL_Gamut g;
    memset(&g, 0, sizeof g);
    g.white = ifd->white_point;
    g.red = ifd->primaries[0];
    g.green = ifd->primaries[1];
    g.blue = ifd->primaries[2];
    if (ifd->has_primaries && !gimg_color_primaries_usable(&g)) {
      tiff_warn(diag, which, ifd->primaries_at,
          GIMG_TIFF_TAG_PRIMARY_CHROMATICITIES, gimg_color_msg_primaries);
      ifd->has_primaries = false;
    }
    if (ifd->has_primaries && ifd->has_white_point &&
        !gimg_color_gamut_usable(&g)) {
      tiff_warn(diag, which, ifd->primaries_at,
          GIMG_TIFF_TAG_PRIMARY_CHROMATICITIES, gimg_color_msg_gamut);
      ifd->has_primaries = false;
    }
  }
  if (ifd->icc && ifd->icc_size > 0u) {
    const char * why = NULL;
    const GIMG_Result r = gimg_color_profile_check(
        st->allocator, ifd->icc, ifd->icc_size, &why);
    if (r != GIMG_OK) {
      return r;
    }
    if (why) {
      tiff_warn_as(diag, which, ifd->icc_at, GIMG_TIFF_TAG_ICC_PROFILE,
          gimg_color_msg_cause(why), why);
      gimg_free(st->allocator, ifd->icc);
      ifd->icc = NULL;
      ifd->icc_size = 0;
    }
  }
  // Section 20: "Default is a single table corresponding to the NTSC
  // standard gamma value of 2.2", for a page that has WhitePoint or
  // PrimaryChromaticities and no TransferFunction, of a kind the function
  // applies to (RGB, Palette, YCbCr, WhiteIsZero, BlackIsZero), at any
  // depth: the default is the curve, whatever size of table would hold it.
  // Until 2026-11-30 such a page stated a gamut
  // and no curve. A table that is there and cannot be used is not replaced
  // by the default, which is for a page without one; an ICC profile states
  // the curve itself, so a page with one keeps no default. The curve is the
  // light's, so a WhiteIsZero page, whose samples the decode inverts, reads
  // as gamma 2.2 too.
  if (!lab && !ifd->transfer_present && !ifd->has_transfer && !ifd->icc &&
      (ifd->has_white_point || ifd->has_primaries) &&
      (ifd->photometric == GIMG_TIFF_PHOTOMETRIC_WHITE_IS_ZERO ||
          ifd->photometric == GIMG_TIFF_PHOTOMETRIC_BLACK_IS_ZERO ||
          ifd->photometric == GIMG_TIFF_PHOTOMETRIC_RGB ||
          ifd->photometric == GIMG_TIFF_PHOTOMETRIC_PALETTE ||
          ifd->photometric == GIMG_TIFF_PHOTOMETRIC_YCBCR)) {
    gcol_color_info_default(&ifd->transfer);
    ifd->transfer.transfer = GCOL_TRANSFER_GAMMA;
    ifd->transfer.gamma_value = GIMG_TIFF_DEFAULT_GAMMA;
    ifd->has_transfer = true;
  }
  return GIMG_OK;
}

GIMG_NODISCARD static GIMG_Result tiff_append_ifd(GIMG_Codec * codec,
    gimg_tiff_doc_state_t * st, uint64_t at, const GIMG_Limits * limits,
    GIMG_Diagnostics * diagnostics, size_t * out_index, uint64_t * out_next) {
  *out_index = 0;
  *out_next = 0u;
  if (st->ifd_count >= GIMG_TIFF_MAX_IFDS) {
    tiff_diag_page(diagnostics, st->ifd_count, tiff_diag_at(at),
        "more directories than this codec chains");
    return GIMG_ERR_LIMIT;
  }
  if (limits && limits->max_frame_count &&
      st->ifd_count >= limits->max_frame_count) {
    tiff_diag_page(diagnostics, st->ifd_count, tiff_diag_at(at),
        "increase max_frame_count");
    return GIMG_ERR_LIMIT;
  }
  // A directory named twice - a SubIFD pointing at its own page, or two
  // pages sharing one - is read once.  The chain's own rule that offsets
  // advance does not cover SubIFDs, which are lists held by a tag.
  for (size_t i = 0; i < st->ifd_count; i++) {
    if (st->ifds[i].at == at) {
      tiff_diag_page(diagnostics, st->ifd_count, tiff_diag_at(at),
          "a directory is named more than once");
      return GIMG_ERR_CORRUPT;
    }
  }
  size_t bytes = 0;
  if (!gcu_safe_mul_size(st->ifd_count + 1u, sizeof(gimg_tiff_ifd_t),
          &bytes)) {
    return GIMG_ERR_LIMIT;
  }
  gimg_tiff_ifd_t * grown =
      (gimg_tiff_ifd_t *)gimg_realloc(st->allocator, st->ifds, bytes);
  if (!grown) {
    return GIMG_ERR_OOM;
  }
  st->ifds = grown;

  GIMG_Result r = tiff_read_ifd(st, at, limits, diagnostics, st->ifd_count,
      &st->ifds[st->ifd_count], out_next);
  if (r != GIMG_OK) {
    // The slot owns nothing: tiff_read_ifd frees what it took before
    // returning a failure, and ifd_count still excludes it.
    return r;
  }
  st->ifds[st->ifd_count].at = at;
  size_t held = 0;
  {
    // Summed at 64 bits: each part was allowed by the budget on its own, and
    // with a 32-bit size_t a handful of them could still wrap.
    const gimg_tiff_ifd_t * got = &st->ifds[st->ifd_count];
    uint64_t sum = (uint64_t)got->icc_size + got->xmp_size +
        (uint64_t)got->transfer_tables_count * sizeof(uint16_t) +
        got->jpeg_tables_size + got->ink_names_size +
        (uint64_t)got->dot_range_count * sizeof(uint32_t) +
        (uint64_t)got->block_count * 2u * sizeof(uint64_t) +
        (uint64_t)got->color_map_count * sizeof(uint16_t) +
        (uint64_t)got->sub_ifd_count * sizeof(uint64_t);
    for (size_t i = 0; i < GIMG_TIFF_INFO_COUNT; i++) {
      sum += got->info_size[i];
    }
    sum += got->description ? strlen(got->description) + 1u : 0u;
    if (!tiff_retain_fits(st, sum)) {
      tiff_free_ifd(st->allocator, &st->ifds[st->ifd_count]);
      tiff_diag_page(diagnostics, st->ifd_count, tiff_diag_at(at),
          tiff_msg_retained);
      return GIMG_ERR_LIMIT;
    }
    held = (size_t)sum;
    st->retained += held;
  }
  // Checked before the slot is counted, so a directory the caller may drop
  // leaves nothing behind: its memory is freed and its metadata is given back
  // to the retained budget.
  r = tiff_check_supported(st, &st->ifds[st->ifd_count], limits, diagnostics,
      st->ifd_count);
  if (r == GIMG_OK) {
    r = tiff_check_color(st, &st->ifds[st->ifd_count], diagnostics,
        st->ifd_count);
  }
  if (r != GIMG_OK) {
    tiff_free_ifd(st->allocator, &st->ifds[st->ifd_count]);
    st->retained -= held;
    return r;
  }
  st->ifd_count++;
  *out_index = st->ifd_count - 1u;
  (void)codec;
  return GIMG_OK;
}

/** Whether a directory states a resolution in inches or centimetres, which
 * is a DPI and so the page's common metadata. */
static bool tiff_directory_has_dpi(const gimg_tiff_ifd_t * ifd) {
  return (ifd->resolution_unit == 2u || ifd->resolution_unit == 3u) &&
      ifd->has_x_res && ifd->has_y_res;
}

/**
 * The pixel aspect ratio a directory states under ResolutionUnit 1, in lowest
 * terms (width over height, so YResolution over XResolution): 1 when it is
 * not square, 0 when it is square or none is stated (@p num and @p den are
 * then 1), -1 when a term does not fit 32 bits.
 */
static int tiff_directory_ratio(
    const gimg_tiff_ifd_t * ifd, uint32_t * num_out, uint32_t * den_out) {
  *num_out = 1u;
  *den_out = 1u;
  if (ifd->resolution_unit != 1u || !ifd->has_x_res || !ifd->has_y_res ||
      ifd->x_res_num == 0u || ifd->y_res_num == 0u) {
    return 0;
  }
  uint64_t num = (uint64_t)ifd->y_res_num * ifd->x_res_den;
  uint64_t den = (uint64_t)ifd->y_res_den * ifd->x_res_num;
  if (num == 0u || den == 0u) {
    return 0;
  }
  uint64_t a = num, b = den;
  while (b != 0u) {
    const uint64_t t = a % b;
    a = b;
    b = t;
  }
  num /= a;
  den /= a;
  if (num == den) {
    return 0;
  }
  if (num > UINT32_MAX || den > UINT32_MAX) {
    return -1;
  }
  *num_out = (uint32_t)num;
  *den_out = (uint32_t)den;
  return 1;
}

/**
 * The metadata one directory keeps, in fresh containers: a NULL one when it
 * keeps nothing of that kind. @p orientation says whether the Orientation tag
 * is kept (see the caller). On failure nothing is left allocated.
 */
GIMG_NODISCARD static GIMG_Result tiff_directory_meta(
    const GIMG_Allocator * alloc, const gimg_tiff_ifd_t * ifd,
    bool orientation, GIMG_Meta_Common ** out_common,
    GIMG_Meta_Raw ** out_raw) {
  *out_common = NULL;
  *out_raw = NULL;
  GIMG_Meta_Common * common = NULL;
  GIMG_Meta_Raw * raw = NULL;
  GIMG_Result r = GIMG_OK;
  const bool has_orientation =
      orientation && ifd->orientation >= 1u && ifd->orientation <= 8u;
  const bool has_description =
      ifd->description && ifd->description[0] != '\0';
  const bool has_dpi = tiff_directory_has_dpi(ifd);
  if (has_orientation || has_description || has_dpi) {
    r = gimg_meta_common_create_with_allocator(alloc, &common);
  }
  if (r == GIMG_OK && has_orientation) {
    r = gimg_own_call(gimg_meta_common_set_orientation(
        common, (GIMG_Orientation)ifd->orientation));
  }
  if (r == GIMG_OK && has_description) {
    r = gimg_meta_common_set_description(common, ifd->description);
  }
  // Inches (2) and centimetres (3) are a resolution, rounded to whole dots
  // per inch.  Centimetres used to be dropped and inches truncated, so 299.9
  // dpi came out as 299.
  if (r == GIMG_OK && has_dpi) {
    if (ifd->resolution_unit == 2u) {
      r = gimg_own_call(gimg_meta_common_set_dpi(common,
          gimg_rational_to_dpi(ifd->x_res_num, ifd->x_res_den),
          gimg_rational_to_dpi(ifd->y_res_num, ifd->y_res_den)));
    }
    else {
      r = gimg_own_call(gimg_meta_common_set_dpi(common,
          gimg_dots_per_cm_to_dpi(ifd->x_res_num, ifd->x_res_den),
          gimg_dots_per_cm_to_dpi(ifd->y_res_num, ifd->y_res_den)));
    }
  }
  // The raw blocks, in one order for every directory, which is what lets the
  // caller tell two directories' sets apart by comparing them in order.
  if (r == GIMG_OK && ifd->xmp && ifd->xmp_size > 0u) {
    r = gimg_meta_raw_create_with_allocator(alloc, &raw);
    if (r == GIMG_OK) {
      r = gimg_meta_raw_attach(
          raw, "tiff", GIMG_TIFF_TAG_XMP, ifd->xmp, ifd->xmp_size);
    }
  }
  for (size_t i = 0; i < GIMG_TIFF_INFO_COUNT && r == GIMG_OK; i++) {
    const char * text = ifd->info[i];
    if (!text || ifd->info_size[i] == 0u ||
        tiff_ascii_blank((const unsigned char *)text, ifd->info_size[i])) {
      continue;
    }
    if (!raw) {
      r = gimg_meta_raw_create_with_allocator(alloc, &raw);
    }
    if (r == GIMG_OK) {
      r = gimg_meta_raw_attach(raw, "tiff", gimg_tiff_info_tags[i], text,
          ifd->info_size[i]);
    }
  }
  // InkNames, from a separated directory, as the file stored them: one
  // NUL-terminated name per channel of the page's raster, in channel order.
  // The support check dropped a list that does not name every ink, so what
  // arrives here can be split on its NULs into exactly that many names. For
  // a page whose inks are not CMYK (InkSet 2) it is the only statement of
  // what the channels are.
  if (r == GIMG_OK && ifd->photometric == GIMG_TIFF_PHOTOMETRIC_CMYK &&
      ifd->ink_names && ifd->ink_names_size > 0u) {
    if (!raw) {
      r = gimg_meta_raw_create_with_allocator(alloc, &raw);
    }
    if (r == GIMG_OK) {
      r = gimg_meta_raw_attach(raw, "tiff", GIMG_TIFF_TAG_INK_NAMES,
          ifd->ink_names, ifd->ink_names_size);
    }
  }
  if (r != GIMG_OK) {
    gimg_meta_common_destroy(common);
    gimg_meta_raw_destroy(raw);
    return r;
  }
  *out_common = common;
  *out_raw = raw;
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_tiff_load(GIMG_Codec * codec, GIMG_Stream * stream,
    const GIMG_Load_Options * options, GIMG_Diagnostics * diagnostics,
    GIMG_Doc ** out_doc) {
  if (!codec || !stream || !out_doc) {
    return GIMG_ERR_INTERNAL;
  }
  *out_doc = NULL;
  const GIMG_Allocator * alloc = gimg_alloc_or_default(codec->allocator);
  const GIMG_Limits * limits = options ? options->limits : NULL;

  const size_t size = gimg_stream_size(stream);
  if (size == GIMG_STREAM_SIZE_UNKNOWN) {
    // Everything in a TIFF is found by absolute offset and an offset may
    // point backwards, so the file cannot be read as it arrives.
    tiff_diag(diagnostics, 0u, "a TIFF requires a sized stream");
    return GIMG_ERR_UNSUPPORTED;
  }
  if (size < 8u) {
    tiff_diag(diagnostics, 0u, "truncated header");
    return GIMG_ERR_CORRUPT;
  }

  gimg_tiff_doc_state_t * st = (gimg_tiff_doc_state_t *)gimg_calloc(
      alloc, 1u, sizeof(gimg_tiff_doc_state_t));
  if (!st) {
    return GIMG_ERR_OOM;
  }
  st->allocator = alloc;
  st->file_size = size;
  st->narrowing = options ? options->tiff_narrowing : GIMG_TIFF_NARROW_ROUND;
  st->file = (unsigned char *)gimg_malloc(alloc, size);
  if (!st->file) {
    gimg_tiff_free_doc_state(codec, st);
    return GIMG_ERR_OOM;
  }
  GIMG_Result r = gimg_stream_seek(stream, 0u);
  if (r == GIMG_OK) {
    r = gimg_stream_read_exact(stream, st->file, size);
  }
  if (r != GIMG_OK) {
    tiff_diag(diagnostics, 0u, "the file could not be read");
    gimg_tiff_free_doc_state(codec, st);
    return r;
  }

  r = gimg_tiff_read_header(st->file, size, &st->big_endian, &st->bigtiff);
  if (r != GIMG_OK) {
    tiff_diag(diagnostics, 0u, "the file does not begin with a TIFF header");
    gimg_tiff_free_doc_state(codec, st);
    return r;
  }
  uint64_t at = 0;
  if (st->bigtiff) {
    // Version 43: offset size, a zero word, then the 8-byte IFD offset.
    if (size < 16u) {
      tiff_diag(diagnostics, 0u, "truncated header");
      gimg_tiff_free_doc_state(codec, st);
      return GIMG_ERR_CORRUPT;
    }
    const uint16_t offset_size = tiff_u16(st->file + 4, st->big_endian);
    const uint16_t reserved = tiff_u16(st->file + 6, st->big_endian);
    if (offset_size != 8u) {
      tiff_diag(diagnostics, 4u, "BigTIFF offset size is not 8");
      gimg_tiff_free_doc_state(codec, st);
      return GIMG_ERR_UNSUPPORTED;
    }
    if (reserved != 0u) {
      tiff_diag(diagnostics, 6u,
          "the BigTIFF header's reserved word is not zero");
      gimg_tiff_free_doc_state(codec, st);
      return GIMG_ERR_CORRUPT;
    }
    at = tiff_u64(st->file + 8, st->big_endian);
  }
  else {
    at = tiff_u32(st->file + 4, st->big_endian);
  }

  // Walk the chain.  Any offset is accepted that names a directory not read
  // already: a writer may lay its directories out in any order, so a next
  // pointer that steps backwards in the file is valid.  What ends the chain
  // is a directory named a second time (tiff_append_ifd refuses it), which is
  // the only way the walk could loop; the count caps bound the rest.
  //
  // Each directory in the chain is a page. Each SubIFD hanging off one is a
  // reduced-resolution version of it, which the document model calls a
  // GIMG_ITEM_LEVEL - the role that existed for this and had nothing setting
  // it until now. A directory in the *chain* whose NewSubfileType says
  // "reduced resolution" is the older spelling of the same thing and belongs
  // to the last full-size page seen.
  //
  // The first directory must read: without it there is no picture. A later
  // one that cannot read (a bad offset, a truncated or corrupt directory, one
  // that names an earlier directory again, or a compression this codec does
  // not undo) ends the chain there: the pages before it are kept and a
  // warning says the rest was not read. A SubIFD that cannot read is dropped
  // and its siblings and the chain go on. Limits and allocation failures
  // still refuse the file.
  size_t last_full_size = 0;
  while (at != 0u) {
    const size_t mark = diagnostics ? diagnostics->count : 0u;
    size_t index = 0;
    uint64_t next = 0u;
    r = tiff_append_ifd(codec, st, at, limits, diagnostics, &index, &next);
    if (r != GIMG_OK) {
      if (st->ifd_count > 0u && tiff_damage_tolerable(r)) {
        tiff_diag_damaged(diagnostics, mark, st->ifd_count, tiff_diag_at(at),
            r, "a directory could not be read; it and the pages after it "
            "were dropped");
        break;
      }
      gimg_tiff_free_doc_state(codec, st);
      return r;
    }
    if ((st->ifds[index].subfile_type & 1u) != 0u && st->ifd_count > 1u) {
      st->ifds[index].role = GIMG_ITEM_LEVEL;
      st->ifds[index].role_subject = last_full_size;
    }
    else {
      last_full_size = index;
    }

    // The levels this page names, if any. They are read after the page so
    // that the page's own index is the subject they point at, and their own
    // "next" offsets are ignored: a SubIFD chain is a list held by the tag,
    // not a continuation of the file's main chain.
    const size_t levels = st->ifds[index].sub_ifd_count;
    for (size_t k = 0; k < levels && r == GIMG_OK; k++) {
      const uint64_t where = st->ifds[index].sub_ifds[k];
      if (where == 0u) {
        continue;
      }
      const size_t level_mark = diagnostics ? diagnostics->count : 0u;
      size_t level_index = 0;
      uint64_t ignored = 0u;
      r = tiff_append_ifd(codec, st, where, limits, diagnostics, &level_index,
          &ignored);
      if (r == GIMG_OK) {
        st->ifds[level_index].role = GIMG_ITEM_LEVEL;
        st->ifds[level_index].role_subject = index;
      }
      else if (tiff_damage_tolerable(r)) {
        tiff_diag_damaged(diagnostics, level_mark, index, tiff_diag_at(where),
            r, "a reduced-resolution directory could not be read and was "
            "dropped");
        r = GIMG_OK;
      }
    }
    if (r != GIMG_OK) {
      gimg_tiff_free_doc_state(codec, st);
      return r;
    }
    at = next;
  }

  if (st->ifd_count == 0u) {
    tiff_diag(diagnostics, 4u, "no image directories in the file");
    gimg_tiff_free_doc_state(codec, st);
    return GIMG_ERR_CORRUPT;
  }

  GIMG_Doc * doc = NULL;
  r = gimg_doc_create_with_allocator(alloc, &doc);
  if (r != GIMG_OK) {
    gimg_tiff_free_doc_state(codec, st);
    return r;
  }
  r = gimg_doc_set_item_count(doc, st->ifd_count);
  if (r != GIMG_OK) {
    gimg_doc_destroy(doc);
    gimg_tiff_free_doc_state(codec, st);
    return r;
  }
  // A page is a picture in its own right and keeps the default
  // GIMG_ITEM_IMAGE; a reduced-resolution subfile is a GIMG_ITEM_LEVEL of the
  // page it belongs to. See the note on the decode model: one item is one
  // picture, and a pyramid level is not another picture.
  for (size_t i = 0; i < st->ifd_count && r == GIMG_OK; i++) {
    if (st->ifds[i].role == GIMG_ITEM_LEVEL) {
      // The subject is a directory read before this one, so another item.
      r = gimg_own_call(gimg_item_set_role(gimg_doc_item(doc, i),
          GIMG_ITEM_LEVEL, st->ifds[i].role_subject));
    }
  }
  if (r != GIMG_OK) {
    gimg_doc_destroy(doc);
    gimg_tiff_free_doc_state(codec, st);
    return r;
  }

  const gimg_tiff_ifd_t * first = &st->ifds[0];

  // **Metadata is each directory's own.** The first directory's is the
  // document's, which is what a caller showing a single image sees. Every
  // later directory - a page, or a SubIFD's reduced-resolution level - that
  // keeps the same tags shares it, and one that keeps anything else (another
  // description, no XMP, its own InkNames) is given metadata of its own,
  // which is then the whole statement for that item. Before items could carry
  // their own, everything a later directory kept was lost on load.
  //
  // Orientation, the description, the resolution, XMP, the informational
  // strings and InkNames are kept; the ICC profile is not, because it
  // describes one picture's colours and is applied to the raster at decode,
  // beside the colour info it belongs to. The orientation reaches the
  // document only for a single-directory file: with more, the decoder turns
  // each page by its own tag (tiff_decode.c), so no item states one.
  GIMG_Meta_Common * first_common = NULL;
  GIMG_Meta_Raw * first_raw = NULL;
  r = tiff_directory_meta(alloc, first, st->ifd_count == 1u, &first_common,
      &first_raw);
  if (r != GIMG_OK) {
    goto meta_failed;
  }
  doc->meta_common = first_common;
  doc->meta_raw = first_raw;
  for (size_t i = 1; i < st->ifd_count; i++) {
    GIMG_Meta_Common * common = NULL;
    GIMG_Meta_Raw * raw = NULL;
    r = tiff_directory_meta(alloc, &st->ifds[i], false, &common, &raw);
    if (r != GIMG_OK) {
      goto meta_failed;
    }
    if (gimg_meta_common_equal(common, first_common) &&
        gimg_meta_raw_equal(raw, first_raw)) {
      gimg_meta_common_destroy(common);
      gimg_meta_raw_destroy(raw);
      continue;
    }
    // Both containers, even when only one of them differs: own metadata is
    // the item's whole statement, so the part that matches is the item's
    // too.
    r = gimg_item_adopt_own_meta(gimg_doc_item(doc, i), raw, common);
    if (r != GIMG_OK) {
      goto meta_failed;
    }
  }

  // ResolutionUnit 1, "no absolute unit of measurement" (TIFF 6.0 section
  // 8), is what a file uses for pixels that may not be square and have no
  // meaningful size: XResolution and YResolution are then pixels per some
  // unit across and down, so a pixel's width over its height is YResolution
  // over XResolution.  That is the page's pixel aspect ratio, which the
  // writer states the same way.  Equal resolutions are square, which is also
  // what the writer's 1/1 for "nothing to say" is, and are not recorded, as
  // JFIF's 1:1 is not.
  //
  // Each directory states its own, as it states its own metadata. The first
  // directory's is the document's; a later one whose ratio is the same
  // (square and none being one statement here) shares it, and one whose
  // ratio is another - a page with a resolution in inches or centimetres
  // states none - is given a ratio of its own, "none" included.
  uint32_t doc_num = 1u, doc_den = 1u;
  const int first_ratio = tiff_directory_ratio(first, &doc_num, &doc_den);
  if (first_ratio > 0) {
    r = gimg_own_call(gimg_doc_set_pixel_aspect_ratio(doc, doc_num, doc_den));
    if (r != GIMG_OK) {
      goto meta_failed;
    }
  }
  else if (first_ratio < 0) {
    tiff_warn_as(diagnostics, 0u, (size_t)first->at,
        GIMG_TIFF_TAG_Y_RESOLUTION, GIMG_DIAG_CAUSE_UNREPRESENTABLE,
        tiff_msg_ratio_too_wide);
  }
  for (size_t i = 1; i < st->ifd_count; i++) {
    const gimg_tiff_ifd_t * ifd = &st->ifds[i];
    uint32_t num = 1u, den = 1u;
    int ratio = 0;
    if (!tiff_directory_has_dpi(ifd)) {
      ratio = tiff_directory_ratio(ifd, &num, &den);
    }
    if (ratio < 0) {
      tiff_warn_as(diagnostics, i, (size_t)ifd->at,
          GIMG_TIFF_TAG_Y_RESOLUTION, GIMG_DIAG_CAUSE_UNREPRESENTABLE,
          tiff_msg_ratio_too_wide);
      num = den = 1u;
    }
    if (num == doc_num && den == doc_den) {
      continue; // The document's, which the item shares.
    }
    GIMG_Item * item = gimg_doc_item(doc, i);
    r = num != den
        ? gimg_own_call(gimg_item_set_pixel_aspect_ratio(item, num, den))
        : gimg_own_call(gimg_item_clear_pixel_aspect_ratio(item));
    if (r != GIMG_OK) {
      goto meta_failed;
    }
  }

  doc->loaded_by_codec = codec;
  doc->codec_private = st;
  *out_doc = doc;
  return GIMG_OK;

meta_failed:
  // A copy of the metadata was refused. The document is not returned
  // without it: one that came back missing its description or XMP would say
  // the file had none. Whatever was attached is the document's to free.
  gimg_doc_destroy(doc);
  gimg_tiff_free_doc_state(codec, st);
  return r;
}
