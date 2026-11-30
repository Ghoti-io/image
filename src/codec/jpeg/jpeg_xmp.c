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
 * Extended XMP in a JPEG, read (Adobe XMP Specification Part 3, "JPEG"): the
 * portions of the serialization the main packet names, each in an APP1 of
 * its own, put back together. See gimg_jpeg_xmp_reassemble().
 */

#include <ghoti.io/image/macros.h>

#include <stdlib.h>
#include <string.h>

#include "../../core/alloc_internal.h"
#include "../../core/diagnostics_internal.h"
#include "../../core/limits_internal.h"
#include "../../meta/md5_internal.h"
#include "../../meta/xmp_internal.h"
#include "jpeg_internal.h"

/** A load's recovery from @p cause in the XMP packets. */
static void xmp_warn_as(GIMG_Diagnostics * d,
    const gimg_jpeg_doc_state_t * state, GIMG_Diag_Cause cause,
    const char * what) {
  gimg_diag_recovery(d, "jpeg", GIMG_DIAG_NO_INDEX, GIMG_DIAG_NO_INDEX,
      state->app1_xmp_offset, (uint32_t)GIMG_JPEG_MARKER_APP1, cause, what);
}

/** xmp_warn_as() for damage: packets XMP Part 3 does not allow, or that
 * contradict each other. */
static void xmp_warn(
    GIMG_Diagnostics * d, const gimg_jpeg_doc_state_t * state, const char * what) {
  xmp_warn_as(d, state, GIMG_DIAG_CAUSE_DAMAGE, what);
}

static uint32_t xmp_be32(const unsigned char * p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
      ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/** One portion: where it sits in the unknown list and in the serialization. */
typedef struct {
  size_t entry;      ///< Offset of its entry in the unknown list.
  uint32_t full_len; ///< The length of the whole serialization it states.
  uint32_t offset;   ///< Where this portion goes in it.
  const unsigned char * data;
  size_t len;
} xmp_portion;

static int xmp_portion_cmp(const void * a, const void * b) {
  const xmp_portion * x = (const xmp_portion *)a;
  const xmp_portion * y = (const xmp_portion *)b;
  if (x->offset != y->offset) {
    return x->offset < y->offset ? -1 : 1;
  }
  return x->entry < y->entry ? -1 : (x->entry > y->entry ? 1 : 0);
}

/** Each unknown-list entry is a 1-byte marker, a 2-byte big-endian length
 * and the payload (GIMG_JPEG_RAW_APP_UNKNOWN). */
static bool xmp_entry(const gimg_jpeg_doc_state_t * state, size_t at,
    const unsigned char ** payload, size_t * len, size_t * next) {
  const unsigned char * b = state->unknown_app_combined;
  const size_t size = state->unknown_app_combined_size;
  if (at + 3u > size) {
    return false;
  }
  *len = ((size_t)b[at + 1] << 8) | b[at + 2];
  if (at + 3u + *len > size) {
    return false;
  }
  *payload = b + at + 3u;
  *next = at + 3u + *len;
  return true;
}

static bool xmp_is_extension(
    const unsigned char * b, size_t at, const unsigned char * payload, size_t len) {
  return b[at] == GIMG_JPEG_MARKER_APP1 &&
      len >= GIMG_JPEG_XMP_EXT_SIGNATURE_LEN &&
      memcmp(payload, GIMG_JPEG_XMP_EXT_SIGNATURE,
          GIMG_JPEG_XMP_EXT_SIGNATURE_LEN) == 0;
}

static bool xmp_hex_equal(const char * a, const char * b) {
  for (unsigned i = 0; i < 32u; i++) {
    char x = a[i], y = b[i];
    if (x >= 'a' && x <= 'f') {
      x = (char)(x - 'a' + 'A');
    }
    if (y >= 'a' && y <= 'f') {
      y = (char)(y - 'a' + 'A');
    }
    if (x != y) {
      return false;
    }
  }
  return true;
}

GIMG_NODISCARD GIMG_Result gimg_jpeg_xmp_reassemble(
    gimg_jpeg_doc_state_t * state, const GIMG_Limits * limits,
    GIMG_Diagnostics * diagnostics, unsigned char ** out, size_t * out_len) {
  *out = NULL;
  *out_len = 0;
  const GIMG_Allocator * alloc = gimg_alloc_or_default(state->allocator);
  const unsigned char * b = state->unknown_app_combined;

  // The main packet, and the GUID it names.
  char guid[33];
  bool named = false;
  bool main_read = false;
  const bool have_main = state->app1_xmp &&
      state->app1_xmp_len >= GIMG_JPEG_XMP_SIGNATURE_LEN;
  if (have_main) {
    main_read = gimg_xmp_extended_guid(
                    state->app1_xmp + GIMG_JPEG_XMP_SIGNATURE_LEN,
                    state->app1_xmp_len - GIMG_JPEG_XMP_SIGNATURE_LEN, guid,
                    &named) == GIMG_OK;
  }

  // The extension segments: every one, those of the main packet's GUID, and
  // those too short to hold a header.
  size_t all = 0;
  size_t mine = 0;
  size_t foreign = 0;
  size_t short_ones = 0;
  const unsigned char * payload = NULL;
  size_t len = 0;
  size_t next = 0;
  for (size_t at = 0; xmp_entry(state, at, &payload, &len, &next); at = next) {
    if (!xmp_is_extension(b, at, payload, len)) {
      continue;
    }
    all++;
    if (len < GIMG_JPEG_XMP_EXT_HEADER_LEN) {
      short_ones++;
    }
    else if (named &&
        memcmp(payload + GIMG_JPEG_XMP_EXT_SIGNATURE_LEN, guid, 32) == 0) {
      mine++;
    }
    else {
      foreign++;
    }
  }
  if (all == 0u) {
    if (named) {
      xmp_warn(diagnostics, state,
          "the main XMP packet names extended XMP the file does not hold");
    }
    return GIMG_OK;
  }
  if (!have_main) {
    xmp_warn(diagnostics, state,
        "extended XMP segments with no main XMP packet to name them; kept "
        "as unknown segments");
    return GIMG_OK;
  }
  if (!main_read) {
    xmp_warn(diagnostics, state,
        "the main XMP packet could not be read, so the extended XMP segments "
        "were not reassembled; kept as unknown segments");
    return GIMG_OK;
  }
  if (!named) {
    xmp_warn(diagnostics, state,
        "extended XMP segments the main XMP packet does not name; kept as "
        "unknown segments");
    return GIMG_OK;
  }
  if (foreign > 0u || short_ones > 0u) {
    xmp_warn(diagnostics, state,
        "extended XMP segments of another GUID than the main XMP packet "
        "names, or too short for their header; kept as unknown segments");
  }
  if (mine == 0u) {
    xmp_warn(diagnostics, state,
        "the main XMP packet names extended XMP the file does not hold");
    return GIMG_OK;
  }

  // The portions, and where their entries are in the list, in list order
  // (the portions are sorted by offset below; the entries stay as they are,
  // for taking the used ones out in one pass).
  xmp_portion * part =
      (xmp_portion *)gimg_malloc(alloc, mine * sizeof(xmp_portion));
  size_t * used_at = (size_t *)gimg_malloc(alloc, mine * sizeof(size_t));
  if (!part || !used_at) {
    gimg_free(alloc, part);
    gimg_free(alloc, used_at);
    return GIMG_ERR_OOM;
  }
  size_t k = 0;
  for (size_t at = 0; xmp_entry(state, at, &payload, &len, &next); at = next) {
    if (!xmp_is_extension(b, at, payload, len) ||
        len < GIMG_JPEG_XMP_EXT_HEADER_LEN ||
        memcmp(payload + GIMG_JPEG_XMP_EXT_SIGNATURE_LEN, guid, 32) != 0) {
      continue;
    }
    part[k].entry = at;
    used_at[k] = at;
    part[k].full_len = xmp_be32(payload + GIMG_JPEG_XMP_EXT_SIGNATURE_LEN + 32u);
    part[k].offset = xmp_be32(payload + GIMG_JPEG_XMP_EXT_SIGNATURE_LEN + 36u);
    part[k].data = payload + GIMG_JPEG_XMP_EXT_HEADER_LEN;
    part[k].len = len - GIMG_JPEG_XMP_EXT_HEADER_LEN;
    k++;
  }
  const char * fault = NULL;
  const uint32_t full = part[0].full_len;
  for (size_t i = 0; i < mine && !fault; i++) {
    if (part[i].full_len != full) {
      fault = "extended XMP segments disagree about its length; not "
              "reassembled, kept as unknown segments";
    }
    else if (full == 0u) {
      fault = "extended XMP of length zero; kept as unknown segments";
    }
    else if (part[i].offset > full || part[i].len > full - part[i].offset) {
      fault = "an extended XMP segment runs past the length it states; not "
              "reassembled, kept as unknown segments";
    }
  }
  if (fault) {
    gimg_free(alloc, part);
    gimg_free(alloc, used_at);
    xmp_warn(diagnostics, state, fault);
    return GIMG_OK;
  }
  // Its length is the file's word until it is checked, so it is held to the
  // metadata caps before anything that size is taken.
  const gimg_metadata_verdict_t v = gimg_metadata_verdict(limits, full);
  if (v == GIMG_METADATA_REFUSED) {
    gimg_free(alloc, part);
    gimg_free(alloc, used_at);
    gimg_diag_add(diagnostics, "jpeg", GIMG_DIAG_NO_INDEX, GIMG_DIAG_NO_INDEX,
        state->app1_xmp_offset, (uint32_t)GIMG_JPEG_MARKER_APP1,
        GIMG_DIAG_ERROR, "the extended XMP exceeds max_metadata_size");
    return GIMG_ERR_LIMIT;
  }
  if (v == GIMG_METADATA_IMPLAUSIBLE) {
    gimg_free(alloc, part);
    gimg_free(alloc, used_at);
    // The default of max_metadata_size, which the caller did not set.
    xmp_warn_as(diagnostics, state, GIMG_DIAG_CAUSE_LIMIT,
        "extended XMP past the built-in size guard; not reassembled, kept "
        "as unknown segments");
    return GIMG_OK;
  }
  // T.81 gives segments no order to keep and Part 3 none to require, so the
  // portions are placed by their offsets.
  if (mine > 1u) {
    qsort(part, mine, sizeof(xmp_portion), xmp_portion_cmp);
  }
  unsigned char * whole = (unsigned char *)gimg_malloc(alloc, full);
  if (!whole) {
    gimg_free(alloc, part);
    gimg_free(alloc, used_at);
    return GIMG_ERR_OOM;
  }
  size_t covered = 0;
  for (size_t i = 0; i < mine && !fault; i++) {
    const size_t off = part[i].offset;
    if (off > covered) {
      fault = "extended XMP is missing a part; not reassembled, kept as "
              "unknown segments";
      break;
    }
    // A portion that overlaps what is already placed must agree with it: two
    // readings of the same bytes that differ leave nothing to choose.
    const size_t overlap =
        covered - off < part[i].len ? covered - off : part[i].len;
    if (overlap > 0u && memcmp(whole + off, part[i].data, overlap) != 0) {
      fault = "extended XMP segments disagree about the same bytes; not "
              "reassembled, kept as unknown segments";
      break;
    }
    memcpy(whole + off + overlap, part[i].data + overlap,
        part[i].len - overlap);
    if (off + part[i].len > covered) {
      covered = off + part[i].len;
    }
  }
  if (!fault && covered != full) {
    fault = "extended XMP is missing a part; not reassembled, kept as "
            "unknown segments";
  }
  if (!fault) {
    char digest[33];
    gimg_md5_hex(whole, full, digest);
    if (!xmp_hex_equal(digest, guid)) {
      fault = "extended XMP does not match the digest its main packet names; "
              "not reassembled, kept as unknown segments";
    }
  }
  gimg_free(alloc, part);
  if (fault) {
    gimg_free(alloc, whole);
    gimg_free(alloc, used_at);
    xmp_warn(diagnostics, state, fault);
    return GIMG_OK;
  }

  // The segments it was made of leave the unknown list. used_at is in list
  // order, so one walk with a cursor into it finds them.
  size_t keep = state->unknown_app_combined_size;
  for (size_t i = 0; i < mine; i++) {
    (void)xmp_entry(state, used_at[i], &payload, &len, &next);
    keep -= next - used_at[i];
  }
  unsigned char * rest = NULL;
  if (keep > 0u) {
    rest = (unsigned char *)gimg_malloc(alloc, keep);
    if (!rest) {
      gimg_free(alloc, whole);
      gimg_free(alloc, used_at);
      return GIMG_ERR_OOM;
    }
    size_t w = 0;
    size_t u = 0;
    for (size_t at = 0; xmp_entry(state, at, &payload, &len, &next);
         at = next) {
      if (u < mine && used_at[u] == at) {
        u++;
        continue;
      }
      memcpy(rest + w, b + at, next - at);
      w += next - at;
    }
  }
  gimg_free(alloc, used_at);
  gimg_free(alloc, state->unknown_app_combined);
  state->unknown_app_combined = rest;
  state->unknown_app_combined_size = keep;
  *out = whole;
  *out_len = full;
  return GIMG_OK;
}
