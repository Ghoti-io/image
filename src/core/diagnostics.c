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
 * Diagnostics list (append, grow).
 */

#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/core.h>
#include <stddef.h>
#include <string.h>

#include "alloc_internal.h"
#include "budget_internal.h"
#include "diagnostics_internal.h"
#include "struct_header_internal.h"

#define DIAG_GROW 4

static const GIMG_Allocator * diag_alloc(const GIMG_Diagnostics * d) {
  return d->allocator ? d->allocator : gimg_allocator_default();
}

GIMG_NODISCARD GIMG_Result gimg_diag_reserve(GIMG_Diagnostics * diagnostics, size_t n) {
  if (!diagnostics) {
    return GIMG_ERR_INTERNAL;
  }
  if (n <= diagnostics->capacity - diagnostics->count) {
    return GIMG_OK;
  }
  if (n > ((size_t)-1) / sizeof(GIMG_Diagnostic) - diagnostics->count) {
    return GIMG_ERR_OOM;
  }
  const size_t new_cap = diagnostics->count + n;
  GIMG_Diagnostic * new_items = (GIMG_Diagnostic *)gimg_realloc(
      diag_alloc(diagnostics), diagnostics->items,
      new_cap * sizeof(GIMG_Diagnostic));
  if (!new_items) {
    return GIMG_ERR_OOM;
  }
  diagnostics->items = new_items;
  diagnostics->capacity = new_cap;
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_diag_append_located(GIMG_Diagnostics * diagnostics,
    const char * codec_name, uint32_t item_index, uint32_t part_index,
    size_t offset, uint32_t chunk_or_tag_id, GIMG_Diag_Severity severity,
    const char * recommended_action) {
  return gimg_diag_append_caused(diagnostics, codec_name, item_index,
      part_index, offset, chunk_or_tag_id, severity, GIMG_DIAG_CAUSE_NONE,
      recommended_action);
}

GIMG_NODISCARD GIMG_Result gimg_diag_append_caused(GIMG_Diagnostics * diagnostics,
    const char * codec_name, uint32_t item_index, uint32_t part_index,
    size_t offset, uint32_t chunk_or_tag_id, GIMG_Diag_Severity severity,
    GIMG_Diag_Cause cause, const char * recommended_action) {
  if (!diagnostics) {
    return GIMG_ERR_INTERNAL;
  }
  if (diagnostics->count >= diagnostics->capacity) {
    size_t new_cap =
        diagnostics->capacity ? diagnostics->capacity + DIAG_GROW : DIAG_GROW;
    const GIMG_Allocator * alloc = diag_alloc(diagnostics);
    GIMG_Diagnostic * new_items = (GIMG_Diagnostic *)gimg_realloc(
        alloc, diagnostics->items, new_cap * sizeof(GIMG_Diagnostic));
    if (!new_items) {
      return GIMG_ERR_OOM;
    }
    diagnostics->items = new_items;
    diagnostics->capacity = new_cap;
  }
  GIMG_Diagnostic * d = &diagnostics->items[diagnostics->count];
  memset(d, 0, sizeof(*d));
  d->codec_name = codec_name;
  d->offset = offset;
  d->chunk_or_tag_id = chunk_or_tag_id;
  d->severity = severity;
  d->recommended_action = recommended_action;
  d->item_index = item_index;
  d->part_index = part_index;
  d->cause = (uint8_t)cause;
  diagnostics->count++;
  return GIMG_OK;
}

void gimg_diag_add(GIMG_Diagnostics * diagnostics, const char * codec_name,
    uint32_t item_index, uint32_t part_index, size_t offset,
    uint32_t chunk_or_tag_id, GIMG_Diag_Severity severity,
    const char * recommended_action) {
  if (diagnostics &&
      gimg_diag_append_located(diagnostics, codec_name, item_index,
          part_index, offset, chunk_or_tag_id, severity,
          recommended_action) != GIMG_OK) {
    gimg_budget_note_diag_lost();
  }
}

void gimg_diag_recovery(GIMG_Diagnostics * diagnostics, const char * codec_name,
    uint32_t item_index, uint32_t part_index, size_t offset,
    uint32_t chunk_or_tag_id, GIMG_Diag_Cause cause,
    const char * recommended_action) {
  if (diagnostics &&
      gimg_diag_append_caused(diagnostics, codec_name, item_index, part_index,
          offset, chunk_or_tag_id, GIMG_DIAG_WARNING, cause,
          recommended_action) != GIMG_OK) {
    gimg_budget_note_diag_lost();
  }
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_diagnostics_append(GIMG_Diagnostics * diagnostics,
    const char * codec_name, size_t offset, uint32_t chunk_or_tag_id,
    GIMG_Diag_Severity severity, const char * recommended_action) {
  // The header first: until it is known to be a list its initialiser made,
  // its items pointer and its allocator mean nothing.
  if (!diagnostics || !gimg_diagnostics_valid(diagnostics)) {
    return GIMG_ERR_INVALID;
  }
  // A severity outside the enum is the caller's argument being wrong; until
  // 2026-11 it was stored, and a strict load read it as neither kind.
  if ((unsigned)severity >= (unsigned)GIMG_DIAG_SEVERITY_COUNT) {
    return GIMG_ERR_INVALID;
  }
  return gimg_diag_append_located(diagnostics, codec_name, GIMG_DIAG_NO_INDEX,
      GIMG_DIAG_NO_INDEX, offset, chunk_or_tag_id, severity,
      recommended_action);
}

GIMG_API void gimg_diagnostics_clear(GIMG_Diagnostics * d) {
  if (!d || !gimg_diagnostics_valid(d)) {
    return;
  }
  if (d->items) {
    gimg_free(diag_alloc(d), d->items);
    d->items = NULL;
  }
  d->count = 0;
  d->capacity = 0;
}

GIMG_API void gimg_diagnostics_destroy(GIMG_Diagnostics * d) {
  if (!d || !gimg_diagnostics_valid(d)) {
    return;
  }
  gimg_diagnostics_clear(d);
  memset(d, 0, sizeof(*d));
}
