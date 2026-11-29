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
 * Ghoti.io Compress on the caller's allocator. See gcomp_alloc_internal.h.
 */

#include <ghoti.io/image/macros.h>

#include "gcomp_alloc_internal.h"

#include <ghoti.io/compress/deflate.h>
#include <ghoti.io/compress/lzw.h>
#include <ghoti.io/compress/rle.h>
#include <ghoti.io/compress/zlib.h>
#include <stdbool.h>
#include <string.h>

#include "../../core/alloc_internal.h"

// The adaptor: compress calls these with `through.ctx`, which is the
// gimg_gcomp_t, and they take the block the way the codecs take theirs.

static void * gcomp_through_malloc(void * ctx, size_t size) {
  gimg_gcomp_t * g = (gimg_gcomp_t *)ctx;
  void * p = gimg_malloc(g->inner, size);
  g->refused = g->refused || !p;
  return p;
}

static void * gcomp_through_calloc(void * ctx, size_t nitems, size_t size) {
  gimg_gcomp_t * g = (gimg_gcomp_t *)ctx;
  void * p = gimg_calloc(g->inner, nitems, size);
  g->refused = g->refused || !p;
  return p;
}

static void * gcomp_through_realloc(void * ctx, void * ptr, size_t size) {
  gimg_gcomp_t * g = (gimg_gcomp_t *)ctx;
  void * p = gimg_realloc(g->inner, ptr, size);
  g->refused = g->refused || !p;
  return p;
}

static void gcomp_through_free(void * ctx, void * ptr) {
  gimg_free(((const gimg_gcomp_t *)ctx)->inner, ptr);
}

GIMG_NODISCARD GIMG_Result gimg_gcomp_open(
    gimg_gcomp_t * g, const GIMG_Allocator * alloc, const char * method) {
  if (!g || !method) {
    return GIMG_ERR_INTERNAL;
  }
  memset(g, 0, sizeof(*g));
  g->inner = gimg_alloc_or_default(alloc);
  g->through.ctx = g;
  g->through.malloc_fn = gcomp_through_malloc;
  g->through.calloc_fn = gcomp_through_calloc;
  g->through.realloc_fn = gcomp_through_realloc;
  g->through.free_fn = gcomp_through_free;

  const bool zlib = strcmp(method, "zlib") == 0;
  const bool deflate = zlib || strcmp(method, "deflate") == 0;
  const bool lzw = strcmp(method, "lzw") == 0;
  const bool rle = strcmp(method, "rle") == 0;
  if (!deflate && !lzw && !rle) {
    return GIMG_ERR_INTERNAL;
  }
  if (gcomp_registry_create(&g->through, &g->registry) != GCOMP_OK) {
    g->registry = NULL;
    return GIMG_ERR_OOM;
  }
  // Registering takes one entry from the allocator; that is the only way it
  // fails.
  gcomp_status_t s = GCOMP_OK;
  if (deflate) {
    s = gcomp_method_deflate_register(g->registry);
  }
  if (s == GCOMP_OK && zlib) {
    s = gcomp_method_zlib_register(g->registry);
  }
  if (s == GCOMP_OK && lzw) {
    s = gcomp_method_lzw_register(g->registry);
  }
  if (s == GCOMP_OK && rle) {
    s = gcomp_method_rle_register(g->registry);
  }
  if (s != GCOMP_OK) {
    gimg_gcomp_close(g);
    return s == GCOMP_ERR_MEMORY ? GIMG_ERR_OOM : GIMG_ERR_INTERNAL;
  }
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_gcomp_options(
    gimg_gcomp_t * g, gcomp_options_t ** out) {
  if (!g || !g->registry || !out) {
    return GIMG_ERR_INTERNAL;
  }
  *out = NULL;
  const gcomp_status_t s = gcomp_options_create_with_allocator(&g->through, out);
  if (s != GCOMP_OK || !*out) {
    *out = NULL;
    return s == GCOMP_ERR_MEMORY || s == GCOMP_OK ? GIMG_ERR_OOM
                                                   : GIMG_ERR_INTERNAL;
  }
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_gcomp_refused(
    const gimg_gcomp_t * g, GIMG_Result r) {
  return g && g->refused ? GIMG_ERR_OOM : r;
}

void gimg_gcomp_close(gimg_gcomp_t * g) {
  if (!g) {
    return;
  }
  if (g->registry) {
    gcomp_registry_destroy(g->registry);
    g->registry = NULL;
  }
}
