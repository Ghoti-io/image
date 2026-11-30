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
 * Appending a diagnostic that names the item and the part of it concerned.
 */

#ifndef GHOTI_IO_GIMG_SRC_CORE_DIAGNOSTICS_INTERNAL_H
#define GHOTI_IO_GIMG_SRC_CORE_DIAGNOSTICS_INTERNAL_H

#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/core.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * gimg_diagnostics_append() with the item and part filled in.  @p item_index
 * and @p part_index are GIMG_DIAG_NO_INDEX when they do not apply.
 *
 * @return GIMG_OK, GIMG_ERR_OOM when the list could not grow, or
 *   GIMG_ERR_INTERNAL for a NULL list.
 */
GIMG_NODISCARD GIMG_Result gimg_diag_append_located(GIMG_Diagnostics * diagnostics,
    const char * codec_name, uint32_t item_index, uint32_t part_index,
    size_t offset, uint32_t chunk_or_tag_id, GIMG_Diag_Severity severity,
    const char * recommended_action);

/** gimg_diag_append_located() with the entry's GIMG_Diagnostic.cause, for a
 * recovery. */
GIMG_NODISCARD GIMG_Result gimg_diag_append_caused(GIMG_Diagnostics * diagnostics,
    const char * codec_name, uint32_t item_index, uint32_t part_index,
    size_t offset, uint32_t chunk_or_tag_id, GIMG_Diag_Severity severity,
    GIMG_Diag_Cause cause, const char * recommended_action);

/**
 * Make room for @p n more entries in @p diagnostics without appending any, so
 * that the next @p n appends cannot fail.
 *
 * @return GIMG_OK, GIMG_ERR_OOM, or GIMG_ERR_INTERNAL for a NULL list.
 */
GIMG_NODISCARD GIMG_Result gimg_diag_reserve(GIMG_Diagnostics * diagnostics, size_t n);

/**
 * gimg_diag_append_located() for a caller with no way to fail on its own
 * account: a codec reporting a recovery from deep in a parser, or a refusal
 * whose own code it is about to return. When the list cannot take the entry,
 * the loss is marked on the call's memory scope (gimg_budget_note_diag_lost()),
 * and gimg_doc_load(), gimg_item_decode() and gimg_doc_save() fail what would
 * otherwise have been a success with GIMG_ERR_OOM, so a caller is never handed
 * a list that is silently short. A NULL @p diagnostics asks for nothing.
 */
void gimg_diag_add(GIMG_Diagnostics * diagnostics, const char * codec_name,
    uint32_t item_index, uint32_t part_index, size_t offset,
    uint32_t chunk_or_tag_id, GIMG_Diag_Severity severity,
    const char * recommended_action);

/**
 * A load's recovery, as the codecs' loaders report each one: gimg_diag_add()
 * of a GIMG_DIAG_WARNING with its @p cause (damage, unrepresentable, or left
 * out past a limit). gimg_doc_load() refuses the first under strict
 * (gimg_recoveries_refused()), with the result the cause names.
 */
void gimg_diag_recovery(GIMG_Diagnostics * diagnostics, const char * codec_name,
    uint32_t item_index, uint32_t part_index, size_t offset,
    uint32_t chunk_or_tag_id, GIMG_Diag_Cause cause,
    const char * recommended_action);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GIMG_SRC_CORE_DIAGNOSTICS_INTERNAL_H
