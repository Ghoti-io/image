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
 * Normalized common metadata implementation.
 */

#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/meta.h>

#include <string.h>

#include "../core/alloc_internal.h"
#include "meta_internal.h"

GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_common_create(GIMG_Meta_Common ** out_meta) {
  return gimg_meta_common_create_with_allocator(NULL, out_meta);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_common_create_with_allocator(
    const GIMG_Allocator * allocator, GIMG_Meta_Common ** out_meta) {
  if (!out_meta) {
    return GIMG_ERR_INVALID;
  }
  allocator = gimg_alloc_or_default(allocator);
  GIMG_Meta_Common * m =
      (GIMG_Meta_Common *)gimg_malloc(allocator, sizeof(GIMG_Meta_Common));
  if (!m) {
    return GIMG_ERR_OOM;
  }
  m->allocator = allocator;
  m->orientation = GIMG_ORIENTATION_UNKNOWN;
  m->x_dpi = 0;
  m->y_dpi = 0;
  m->description = NULL;
  *out_meta = m;
  return GIMG_OK;
}

GIMG_API void gimg_meta_common_destroy(GIMG_Meta_Common * meta) {
  if (!meta) {
    return;
  }
  gimg_free(meta->allocator, meta->description);
  gimg_free(meta->allocator, meta);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_common_set_orientation(
    GIMG_Meta_Common * meta, GIMG_Orientation value) {
  // Stored as given until 2026-11, so a 9 reached the writers (which dropped
  // it) and the decode's orientation step (which refused it).
  if (!meta || (unsigned)value > (unsigned)GIMG_ORIENTATION_ROTATE_90_CCW) {
    return GIMG_ERR_INVALID;
  }
  meta->orientation = value;
  return GIMG_OK;
}

GIMG_API GIMG_Orientation gimg_meta_common_orientation(
    const GIMG_Meta_Common * meta) {
  return meta ? meta->orientation : GIMG_ORIENTATION_UNKNOWN;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_common_set_dpi(
    GIMG_Meta_Common * meta, uint32_t x_dpi, uint32_t y_dpi) {
  if (!meta) {
    return GIMG_ERR_INVALID;
  }
  meta->x_dpi = x_dpi;
  meta->y_dpi = y_dpi;
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_common_dpi(
    const GIMG_Meta_Common * meta, uint32_t * out_x, uint32_t * out_y) {
  if (!meta || !out_x || !out_y) {
    return GIMG_ERR_INVALID;
  }
  *out_x = meta->x_dpi;
  *out_y = meta->y_dpi;
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_common_set_description(
    GIMG_Meta_Common * meta, const char * description) {
  if (!meta) {
    return GIMG_ERR_INVALID;
  }
  gimg_free(meta->allocator, meta->description);
  meta->description = NULL;
  if (description) {
    size_t len = strlen(description) + 1u;
    char * copy = (char *)gimg_malloc(meta->allocator, len);
    if (!copy) {
      return GIMG_ERR_OOM;
    }
    memcpy(copy, description, len);
    meta->description = copy;
  }
  return GIMG_OK;
}

GIMG_API const char * gimg_meta_common_description(
    const GIMG_Meta_Common * meta) {
  return meta ? meta->description : NULL;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_common_copy(
    const GIMG_Meta_Common * src, GIMG_Meta_Common ** out_meta) {
  return gimg_meta_common_copy_with_allocator(NULL, src, out_meta);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_common_copy_with_allocator(
    const GIMG_Allocator * allocator, const GIMG_Meta_Common * src,
    GIMG_Meta_Common ** out_meta) {
  if (!out_meta) {
    return GIMG_ERR_INVALID;
  }
  *out_meta = NULL;
  if (!src) {
    return GIMG_OK;
  }
  GIMG_Meta_Common * m = NULL;
  GIMG_Result r = gimg_meta_common_create_with_allocator(allocator, &m);
  if (r != GIMG_OK) {
    return r;
  }
  // Every field, in one place: the document copy used to spell this out
  // field by field beside the struct, which is how a field added to one is
  // missed by the other.
  m->orientation = src->orientation;
  m->x_dpi = src->x_dpi;
  m->y_dpi = src->y_dpi;
  if (src->description) {
    r = gimg_meta_common_set_description(m, src->description);
    if (r != GIMG_OK) {
      gimg_meta_common_destroy(m);
      return r;
    }
  }
  *out_meta = m;
  return GIMG_OK;
}

bool gimg_meta_common_equal(
    const GIMG_Meta_Common * a, const GIMG_Meta_Common * b) {
  const char * da = a && a->description && a->description[0] ? a->description
                                                              : NULL;
  const char * db = b && b->description && b->description[0] ? b->description
                                                              : NULL;
  if ((da == NULL) != (db == NULL) || (da && strcmp(da, db) != 0)) {
    return false;
  }
  return (a ? a->orientation : GIMG_ORIENTATION_UNKNOWN) ==
      (b ? b->orientation : GIMG_ORIENTATION_UNKNOWN) &&
      (a ? a->x_dpi : 0u) == (b ? b->x_dpi : 0u) &&
      (a ? a->y_dpi : 0u) == (b ? b->y_dpi : 0u);
}
