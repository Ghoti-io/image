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
 * The struct header every public options and limits struct, the diagnostics
 * list and the stream callbacks start with (internal): the check each entry point makes before it reads such a struct,
 * and the initialiser the public `_init` functions share.
 *
 * The public side, and why the header exists, is at GIMG_STRUCT_HEADER_INIT
 * in core.h. The library knows one layout of each struct, so a header is
 * accepted when its size is that layout's `sizeof` and its magic is the
 * type's. When a field is appended to a struct, the check accepts the earlier
 * sizes too, and the entry point copies what the caller's struct has over the
 * defaults before anything reads it, so no field past `struct_size` is ever
 * read.
 */

#ifndef GHOTI_IO_GIMG_SRC_CORE_STRUCT_HEADER_INTERNAL_H
#define GHOTI_IO_GIMG_SRC_CORE_STRUCT_HEADER_INTERNAL_H

#include <ghoti.io/image/macros.h>

#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/ops.h>
#include <ghoti.io/image/stream.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Whether @p p (not NULL) carries the header of a @p TYPE this build knows. */
#define GIMG_STRUCT_VALID(p, TYPE, MAGIC)                                      \
  ((p)->struct_size == (uint32_t)sizeof(TYPE) && (p)->struct_magic == (MAGIC))

/** Whether @p limits is NULL or made by its initialiser. */
/**
 * Whether the @p n bytes at @p p are all zero: a caller-filled struct's
 * `_reserved`, which is the room a later field takes. A non-zero byte there
 * is a field this build does not know, set by a caller who expected it to
 * mean something, so every entry point that takes such a struct refuses it
 * with GIMG_ERR_INVALID rather than ignore it. The library's own `*_INIT`
 * macros and `*_init`/`*_default` functions zero it.
 */
static inline bool gimg_reserved_zero(const uint8_t * p, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (p[i] != 0u) {
      return false;
    }
  }
  return true;
}

#define GIMG_RESERVED_ZERO(s)                                                  \
  gimg_reserved_zero((s)->_reserved, sizeof((s)->_reserved))

static inline bool gimg_limits_valid(const GIMG_Limits * limits) {
  return !limits ||
      (GIMG_STRUCT_VALID(limits, GIMG_Limits, GIMG_LIMITS_MAGIC) &&
          GIMG_RESERVED_ZERO(limits));
}

/** Whether @p d is NULL or a list its initialiser made. */
static inline bool gimg_diagnostics_valid(const GIMG_Diagnostics * d) {
  return !d ||
      GIMG_STRUCT_VALID(d, GIMG_Diagnostics, GIMG_DIAGNOSTICS_MAGIC);
}

/**
 * The body of every public `_init` function: when @p given is the size of the
 * layout this build knows (@p size), zero the struct and write its header and
 * return true; otherwise zero the two header fields, so that the struct is
 * refused where it is used, and return false. Every struct with a header has
 * it at offsets 0 and 4 (checked where the structs' initialisers are
 * defined).
 *
 * The header is zeroed whatever @p given says, a size under the header's 8
 * bytes included. Every layout of every one of these structs, past and to
 * come, begins with the header (a field is only ever appended), so the eight
 * bytes are inside any object of the type, and @p given can only be smaller
 * when it is wrong. Leaving the header alone for such a size, as this did
 * until 2026-11-29, left a struct that had been initialised before looking
 * initialised after an initialiser refused it.
 */
static inline bool gimg_struct_init(
    void * p, size_t given, size_t size, uint32_t magic) {
  if (!p) {
    return false;
  }
  if (given != size) {
    memset(p, 0, 2u * sizeof(uint32_t));
    return false;
  }
  memset(p, 0, size);
  const uint32_t size32 = (uint32_t)size;
  memcpy(p, &size32, sizeof(size32));
  memcpy((unsigned char *)p + sizeof(uint32_t), &magic, sizeof(magic));
  return true;
}

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GIMG_SRC_CORE_STRUCT_HEADER_INTERNAL_H
