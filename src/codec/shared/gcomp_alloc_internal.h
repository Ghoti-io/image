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
 * Ghoti.io Compress, run on the caller's allocator (internal).
 *
 * The compress library allocates through the allocator of the registry it is
 * handed, and its default registry has the default allocator.  Every codec
 * here used that one, so what a decompressor took - LZW's dictionary, a
 * Deflate window, the decoder itself - went past the allocator the caller gave
 * this library, past its memory cap (GIMG_Limits.max_memory), and past every
 * test that refuses an allocation to see what the codec does.  A refusal in
 * there could not be made to happen, and the arms that read it were never run:
 * the GIF and TIFF decoders called one corruption.
 *
 * gimg_gcomp_open() makes a registry of its own whose allocator is a thin
 * adaptor over the library's allocation helpers, so each block compress takes
 * is counted by the budget and refused by it, and goes to the caller's
 * allocator.  It holds only the method asked for.
 *
 * **A refusal compress survived is still a refusal.**  Its encoders settle for
 * a weaker coding when a working buffer cannot be had (a fixed Huffman code
 * for a block whose own code would not fit, say) and return GCOMP_OK: the
 * data is right and larger than it should be, and nothing says so.  A save
 * that succeeds under a failed allocation must write the bytes it writes when
 * nothing fails, so `refused` records that the allocator said no during the
 * call, and the writers fail with GIMG_ERR_OOM when it is set
 * (gimg_gcomp_refused()).  A decoder does not settle: what it returns is
 * the stream's content or an error.
 */

#ifndef GHOTI_IO_GIMG_SRC_CODEC_SHARED_GCOMP_ALLOC_INTERNAL_H
#define GHOTI_IO_GIMG_SRC_CODEC_SHARED_GCOMP_ALLOC_INTERNAL_H

#include <ghoti.io/image/macros.h>

#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/options.h>
#include <ghoti.io/compress/registry.h>
#include <ghoti.io/image/allocator.h>
#include <ghoti.io/image/core.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * A compress registry on an image allocator.  The registry keeps a pointer to
 * `through`, so the struct must not be moved or copied between
 * gimg_gcomp_open() and gimg_gcomp_close(); a local in the function that uses
 * it is the shape every caller has.
 */
typedef struct {
  GIMG_Allocator through;        ///< What compress is given; ctx is this.
  const GIMG_Allocator * inner;  ///< The caller's allocator, resolved.
  gcomp_registry_t * registry;   ///< NULL until opened.
  bool refused;                  ///< An allocation through it was refused.
} gimg_gcomp_t;

/**
 * Make @p g a registry holding @p method ("lzw", "rle", "deflate", or "zlib",
 * which brings the "deflate" it is built on) whose every allocation goes
 * through @p alloc (NULL: the default) and the budget.
 * @return GIMG_OK; GIMG_ERR_OOM when the registry cannot be had (@p g is then
 *   closed); GIMG_ERR_INTERNAL for a method not listed.
 */
GIMG_NODISCARD GIMG_Result gimg_gcomp_open(
    gimg_gcomp_t * g, const GIMG_Allocator * alloc, const char * method);

/** Options for a method run through @p g, on the same allocator.
 * @return GIMG_OK or GIMG_ERR_OOM. */
GIMG_NODISCARD GIMG_Result gimg_gcomp_options(
    gimg_gcomp_t * g, gcomp_options_t ** out);

/**
 * GIMG_ERR_OOM when an allocation through @p g was refused, else @p r: for a
 * writer whose encoder returned @p r, which may be GIMG_OK after settling for
 * less (see above).
 */
GIMG_NODISCARD GIMG_Result gimg_gcomp_refused(
    const gimg_gcomp_t * g, GIMG_Result r);

/** Release the registry.  Safe on a closed one.  Every decoder, encoder and
 * option set made through it must already be destroyed. */
void gimg_gcomp_close(gimg_gcomp_t * g);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GIMG_SRC_CODEC_SHARED_GCOMP_ALLOC_INTERNAL_H
