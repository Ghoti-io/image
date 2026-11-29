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
 * Inflating a compressed block whose expanded size the file does not state
 * (internal): an ICC profile, a compressed text chunk. Shared by the codecs.
 *
 * The buffer grows with the output, doubling from a size taken from the
 * input, and is never larger than the cap allows. Allocating the cap up front
 * and inflating into it, which is what these sites did, made a file of a few
 * dozen bytes take the whole metadata cap (four mebibytes by default, and
 * whatever a caller set, GIMG_LIMIT_NONE included) for a profile of a few
 * hundred. A block whose expanded size the file does state - an image's
 * scanlines, a TIFF strip of a known geometry, a GIF frame - is allocated at
 * that size by its codec and does not come here.
 */

#ifndef GHOTI_IO_GIMG_SRC_CODEC_SHARED_INFLATE_INTERNAL_H
#define GHOTI_IO_GIMG_SRC_CODEC_SHARED_INFLATE_INTERNAL_H

#include <ghoti.io/image/macros.h>

#include <ghoti.io/compress/compress.h>
#include <ghoti.io/image/allocator.h>
#include <ghoti.io/image/core.h>
#include <stddef.h>

#include "gcomp_alloc_internal.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Inflate the whole of @p in, a stream of the compress library's @p method,
 * into a buffer that grows as the output does.  The buffer and the decoder's
 * own blocks come from @p g's allocator (gimg_gcomp_open() for @p method).
 *
 * @param opts The method's options (the caller's limits on the decoder
 *   itself), or NULL. Used, not kept.
 * @param max_out The most bytes the output may be; GIMG_LIMIT_NONE for no
 *   bound but memory. The buffer is never more than one byte past it.
 * @param out Receives the output, owned by the caller (free with the
 *   allocator @p g was opened on);
 *   NULL on every failure. A stream that expands to nothing still gives a
 *   buffer, with @p out_len 0.
 * @param out_len Receives the bytes inflated.
 * @return GIMG_OK; GIMG_ERR_LIMIT when the output would pass @p max_out (or
 *   the decoder's own limits refuse it); GIMG_ERR_OOM when a buffer or the
 *   decoder cannot be had; GIMG_ERR_CORRUPT for data the method rejects or a
 *   stream that ends early; GIMG_ERR_INTERNAL for a bad argument.
 */
GIMG_NODISCARD GIMG_Result gimg_inflate_grow(gimg_gcomp_t * g,
    const char * method, gcomp_options_t * opts, const unsigned char * in,
    size_t in_size, size_t max_out, unsigned char ** out, size_t * out_len);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GIMG_SRC_CODEC_SHARED_INFLATE_INTERNAL_H
