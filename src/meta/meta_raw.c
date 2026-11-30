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
 * Raw metadata (round-trip) implementation.
 */

#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/meta.h>
#include <stdbool.h>
#include <string.h>

#include "../core/alloc_internal.h"
#include "meta_internal.h"

#define INITIAL_CAPACITY 8

GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_raw_create(GIMG_Meta_Raw ** out_raw) {
  return gimg_meta_raw_create_with_allocator(NULL, out_raw);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_raw_create_with_allocator(
    const GIMG_Allocator * allocator, GIMG_Meta_Raw ** out_raw) {
  if (!out_raw) {
    return GIMG_ERR_INVALID;
  }
  allocator = gimg_alloc_or_default(allocator);
  GIMG_Meta_Raw * r =
      (GIMG_Meta_Raw *)gimg_malloc(allocator, sizeof(GIMG_Meta_Raw));
  if (!r) {
    return GIMG_ERR_OOM;
  }
  r->allocator = allocator;
  r->blocks = NULL;
  r->count = 0;
  r->capacity = 0;
  *out_raw = r;
  return GIMG_OK;
}

GIMG_API void gimg_meta_raw_destroy(GIMG_Meta_Raw * raw) {
  if (!raw) {
    return;
  }
  const GIMG_Allocator * alloc = raw->allocator;
  for (size_t i = 0; i < raw->count; i++) {
    gimg_free(alloc, raw->blocks[i].format_id);
    gimg_free(alloc, raw->blocks[i].data);
  }
  gimg_free(alloc, raw->blocks);
  gimg_free(alloc, raw);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_raw_attach(GIMG_Meta_Raw * raw,
    const char * format_id, uint32_t tag_or_chunk_id, const void * data,
    size_t size) {
  // A size with no bytes behind it is the caller's mistake; until 2026-11 it
  // was attached as an empty block.
  if (!raw || !format_id || (!data && size > 0u)) {
    return GIMG_ERR_INVALID;
  }
  const GIMG_Allocator * alloc = raw->allocator;
  if (raw->count >= raw->capacity) {
    size_t new_cap = raw->capacity ? raw->capacity * 2 : INITIAL_CAPACITY;
    gimg_meta_raw_block_t * new_blocks = (gimg_meta_raw_block_t *)gimg_realloc(
        alloc, raw->blocks, new_cap * sizeof(gimg_meta_raw_block_t));
    if (!new_blocks) {
      return GIMG_ERR_OOM;
    }
    raw->blocks = new_blocks;
    raw->capacity = new_cap;
  }
  size_t id_len = strlen(format_id) + 1;
  char * id_copy = (char *)gimg_malloc(alloc, id_len);
  if (!id_copy) {
    return GIMG_ERR_OOM;
  }
  memcpy(id_copy, format_id, id_len);
  void * data_copy = NULL;
  if (data && size > 0) {
    data_copy = gimg_malloc(alloc, size);
    if (!data_copy) {
      gimg_free(alloc, id_copy);
      return GIMG_ERR_OOM;
    }
    memcpy(data_copy, data, size);
  }
  raw->blocks[raw->count].format_id = id_copy;
  raw->blocks[raw->count].tag_or_chunk_id = tag_or_chunk_id;
  raw->blocks[raw->count].data = data_copy;
  raw->blocks[raw->count].size = data_copy ? size : 0u;
  raw->blocks[raw->count].item_plus_one = 0u;
  raw->count++;
  return GIMG_OK;
}

/** The @p index-th block of an id, or NULL. */
static gimg_meta_raw_block_t * meta_raw_nth(const GIMG_Meta_Raw * raw,
    const char * format_id, uint32_t tag, size_t index) {
  if (!raw || !format_id) {
    return NULL;
  }
  size_t seen = 0;
  for (size_t i = 0; i < raw->count; i++) {
    if (raw->blocks[i].tag_or_chunk_id == tag &&
        strcmp(raw->blocks[i].format_id, format_id) == 0 && seen++ == index) {
      return &raw->blocks[i];
    }
  }
  return NULL;
}

void gimg_meta_raw_set_item(GIMG_Meta_Raw * raw, const char * format_id,
    uint32_t tag, size_t index, size_t item) {
  gimg_meta_raw_block_t * b = meta_raw_nth(raw, format_id, tag, index);
  if (b) {
    b->item_plus_one = item + 1u;
  }
}

size_t gimg_meta_raw_item(const GIMG_Meta_Raw * raw, const char * format_id,
    uint32_t tag, size_t index) {
  const gimg_meta_raw_block_t * b = meta_raw_nth(raw, format_id, tag, index);
  return b ? b->item_plus_one : 0u;
}

GIMG_API size_t gimg_meta_raw_count(const GIMG_Meta_Raw * raw,
    const char * format_id, uint32_t tag_or_chunk_id) {
  if (!raw || !format_id) {
    return 0u;
  }
  size_t n = 0;
  for (size_t i = 0; i < raw->count; i++) {
    if (raw->blocks[i].tag_or_chunk_id == tag_or_chunk_id &&
        strcmp(raw->blocks[i].format_id, format_id) == 0) {
      n++;
    }
  }
  return n;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_raw_get_at(
    const GIMG_Meta_Raw * raw, const char * format_id,
    uint32_t tag_or_chunk_id, size_t index, void * data, size_t * size) {
  if (!raw || !format_id || !size) {
    return GIMG_ERR_INVALID;
  }
  size_t seen = 0;
  for (size_t i = 0; i < raw->count; i++) {
    if (raw->blocks[i].tag_or_chunk_id != tag_or_chunk_id) {
      continue;
    }
    if (strcmp(raw->blocks[i].format_id, format_id) != 0) {
      continue;
    }
    if (seen++ != index) {
      continue;
    }
    // With a buffer, *size is how much it holds.  A block's length comes
    // from a file, and a copy that trusts the caller to have asked first
    // writes that many bytes into whatever it was given.
    const size_t capacity = *size;
    *size = raw->blocks[i].size;
    if (data && capacity < raw->blocks[i].size) {
      return GIMG_ERR_LIMIT;
    }
    if (data && raw->blocks[i].size > 0 && raw->blocks[i].data) {
      memcpy(data, raw->blocks[i].data, raw->blocks[i].size);
    }
    return GIMG_OK;
  }
  return GIMG_ERR_UNSUPPORTED; // Not found
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_raw_get(const GIMG_Meta_Raw * raw,
    const char * format_id, uint32_t tag_or_chunk_id, void * data,
    size_t * size) {
  return gimg_meta_raw_get_at(raw, format_id, tag_or_chunk_id, 0u, data, size);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_raw_remove(GIMG_Meta_Raw * raw,
    const char * format_id, uint32_t tag_or_chunk_id) {
  if (!raw || !format_id) {
    return GIMG_ERR_INVALID;
  }
  // Every match goes, not the first: attach keeps a second block of an id
  // beside the first, and removing one would bring the other into view.
  size_t kept = 0;
  bool removed = false;
  for (size_t i = 0; i < raw->count; i++) {
    gimg_meta_raw_block_t * b = &raw->blocks[i];
    if (b->tag_or_chunk_id == tag_or_chunk_id &&
        strcmp(b->format_id, format_id) == 0) {
      gimg_free(raw->allocator, b->format_id);
      gimg_free(raw->allocator, b->data);
      removed = true;
      continue;
    }
    raw->blocks[kept++] = *b;
  }
  raw->count = kept;
  return removed ? GIMG_OK : GIMG_ERR_UNSUPPORTED;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_raw_copy(const GIMG_Meta_Raw * src,
    GIMG_Meta_Raw ** out_raw) {
  return gimg_meta_raw_copy_with_allocator(NULL, src, out_raw);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_raw_copy_with_allocator(
    const GIMG_Allocator * allocator, const GIMG_Meta_Raw * src,
    GIMG_Meta_Raw ** out_raw) {
  if (!out_raw) {
    return GIMG_ERR_INVALID;
  }
  *out_raw = NULL;
  if (!src) {
    return GIMG_OK;
  }
  GIMG_Result r = gimg_meta_raw_create_with_allocator(allocator, out_raw);
  if (r != GIMG_OK) {
    return r;
  }
  for (size_t i = 0; i < src->count; i++) {
    const gimg_meta_raw_block_t * b = &src->blocks[i];
    r = gimg_meta_raw_attach(*out_raw, b->format_id, b->tag_or_chunk_id,
        b->data, b->size);
    if (r != GIMG_OK) {
      gimg_meta_raw_destroy(*out_raw);
      *out_raw = NULL;
      return r;
    }
    (*out_raw)->blocks[(*out_raw)->count - 1u].item_plus_one = b->item_plus_one;
  }
  return GIMG_OK;
}

bool gimg_meta_raw_equal(const GIMG_Meta_Raw * a, const GIMG_Meta_Raw * b) {
  const size_t na = a ? a->count : 0u;
  const size_t nb = b ? b->count : 0u;
  if (na != nb) {
    return false;
  }
  for (size_t i = 0; i < na; i++) {
    const gimg_meta_raw_block_t * x = &a->blocks[i];
    const gimg_meta_raw_block_t * y = &b->blocks[i];
    if (x->tag_or_chunk_id != y->tag_or_chunk_id || x->size != y->size ||
        strcmp(x->format_id, y->format_id) != 0 ||
        (x->size > 0u && memcmp(x->data, y->data, x->size) != 0)) {
      return false;
    }
  }
  return true;
}
