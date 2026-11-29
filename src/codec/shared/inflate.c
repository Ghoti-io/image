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
 * Inflating into a buffer that grows with the output. See inflate_internal.h.
 */

#include <ghoti.io/image/macros.h>

#include "inflate_internal.h"

#include <ghoti.io/compress/stream.h>
#include <ghoti.io/image/stream.h>
#include <stdbool.h>

#include "../../core/alloc_internal.h"

/** The first buffer: four times the input, which most profiles and text
 * blocks fit, and never under 256 bytes or over the bound. */
static size_t first_size(size_t in_size, size_t bound) {
  size_t n = in_size <= ((size_t)-1) / 4u ? in_size * 4u : (size_t)-1;
  if (n < 256u) {
    n = 256u;
  }
  return n < bound ? n : bound;
}

static GIMG_Result from_gcomp(gcomp_status_t s) {
  switch (s) {
  case GCOMP_OK:
    return GIMG_OK;
  case GCOMP_ERR_MEMORY:
    return GIMG_ERR_OOM;
  case GCOMP_ERR_LIMIT:
    return GIMG_ERR_LIMIT;
  default:
    return GIMG_ERR_CORRUPT;
  }
}

/** Double @p *buf (holding @p *cap bytes) towards @p bound. GIMG_ERR_LIMIT
 * when it is already there. */
GIMG_NODISCARD static GIMG_Result grow(const GIMG_Allocator * alloc,
    unsigned char ** buf, size_t * cap, size_t bound) {
  if (*cap >= bound) {
    return GIMG_ERR_LIMIT;
  }
  size_t next = *cap <= bound / 2u ? *cap * 2u : bound;
  unsigned char * bigger = (unsigned char *)gimg_realloc(alloc, *buf, next);
  if (!bigger) {
    return GIMG_ERR_OOM;
  }
  *buf = bigger;
  *cap = next;
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_inflate_grow(gimg_gcomp_t * g,
    const char * method, gcomp_options_t * opts, const unsigned char * in,
    size_t in_size, size_t max_out, unsigned char ** out, size_t * out_len) {
  if (!g || !g->registry || !method || (!in && in_size > 0u) || !out ||
      !out_len) {
    return GIMG_ERR_INTERNAL;
  }
  const GIMG_Allocator * alloc = g->inner;
  *out = NULL;
  *out_len = 0;
  // One byte past the cap, so that a stream that expands to exactly the cap
  // is told apart from one that goes on.
  const size_t bound = max_out < (size_t)-1 ? max_out + 1u : max_out;

  size_t cap = first_size(in_size, bound);
  unsigned char * buf = (unsigned char *)gimg_malloc(alloc, cap);
  if (!buf) {
    return GIMG_ERR_OOM;
  }
  gcomp_decoder_t * dec = NULL;
  GIMG_Result r = from_gcomp(
      gcomp_decoder_create(g->registry, method, opts, &dec));
  if (r == GIMG_OK && !dec) {
    r = GIMG_ERR_INTERNAL;
  }
  if (r == GIMG_ERR_CORRUPT) {
    r = GIMG_ERR_INTERNAL; // A method or option the library does not take.
  }

  size_t len = 0;
  gcomp_buffer_t input = {in, in_size, 0};
  // The input, until a call neither consumes nor produces: that is where the
  // decoder has done all it can with what it holds (stream.h).
  while (r == GIMG_OK) {
    if (len == cap) {
      r = grow(alloc, &buf, &cap, bound);
      if (r != GIMG_OK) {
        break;
      }
    }
    gcomp_buffer_t output = {buf + len, cap - len, 0};
    const size_t before = input.used;
    r = from_gcomp(gcomp_decoder_update(dec, &input, &output));
    len += output.used;
    if (r == GIMG_OK && output.used == 0u && input.used == before) {
      break;
    }
  }
  // Then the end of the stream, which may still have output to give and
  // says so with GCOMP_ERR_LIMIT while the buffer is full.
  while (r == GIMG_OK) {
    if (len == cap) {
      r = grow(alloc, &buf, &cap, bound);
      if (r != GIMG_OK) {
        break;
      }
    }
    gcomp_buffer_t output = {buf + len, cap - len, 0};
    const gcomp_status_t s = gcomp_decoder_finish(dec, &output);
    len += output.used;
    if (s == GCOMP_OK) {
      break;
    }
    if (s != GCOMP_ERR_LIMIT || len < cap) {
      // A limit with room still in the buffer is the decoder's own.
      r = from_gcomp(s);
    }
  }
  if (dec) {
    gcomp_decoder_destroy(dec);
  }
  if (r == GIMG_OK && len > max_out) {
    r = GIMG_ERR_LIMIT;
  }
  if (r != GIMG_OK) {
    gimg_free(alloc, buf);
    return r;
  }
  // Give back what the doubling took and the output did not use. A shrink
  // that is refused leaves the larger block, which holds the same bytes.
  if (len > 0u && len < cap) {
    unsigned char * fit = (unsigned char *)gimg_realloc(alloc, buf, len);
    if (fit) {
      buf = fit;
    }
  }
  *out = buf;
  *out_len = len;
  return GIMG_OK;
}
