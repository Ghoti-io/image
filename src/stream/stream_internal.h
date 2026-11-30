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
 * Internal stream structures.
 */

#ifndef GHOTI_IO_GIMG_SRC_STREAM_STREAM_INTERNAL_H
#define GHOTI_IO_GIMG_SRC_STREAM_STREAM_INTERNAL_H

#include <ghoti.io/image/macros.h>

#include <ghoti.io/image/allocator.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/stream.h>
#include <stdbool.h>
#include <stddef.h>

/**
 * @brief Stream implementation (memory stream).
 * For read streams: data is input buffer, size is length, position is read
 * offset. For output streams: data is write buffer (owned, may realloc), size
 * is capacity, length is the high-water mark of what was written (the
 * stream's size, and every byte below it written or zero-filled), position is
 * where the next write goes, which a seek can put anywhere.
 */
struct GIMG_Stream {
  const GIMG_Allocator * allocator;
  unsigned char * data;  ///< Read: const in use; output: owned, growable.
  size_t size;           ///< Read: total bytes; output: capacity.
  size_t length;         ///< Output: bytes the stream holds; read: unused.
  size_t position;       ///< Read: read offset; output: next write offset.
  GIMG_Result error;     ///< Stored error state.
  bool can_seek;         ///< True if seek/tell/size supported.
  bool writable;         ///< True if stream supports write (output stream).
  size_t max_read_chunk; ///< Max bytes to return per read (0 = no limit). Used
                         ///< for chunked/short-read testing.
  /** The caller's callbacks, copied, when this stream is theirs rather than a
   * buffer.  NULL for every memory stream. */
  GIMG_Stream_Callbacks * cb;
  /** Bytes peeked from a callback stream and not yet read, so that peeking
   * does not need the source to seek. */
  unsigned char pushback[GIMG_STREAM_PEEK_MAX];
  size_t pushback_len;
};

/**
 * Whether @p stream is one written to (a memory output stream, or a callback
 * stream with a write callback) rather than read from. The entry points that
 * read a file refuse an output stream, and gimg_doc_save() an input one, with
 * GIMG_ERR_INVALID before anything is done: the stream is the caller's
 * argument, and the wrong direction is the caller's mistake.
 */
static inline bool gimg_stream_is_output(const GIMG_Stream * stream) {
  return stream->writable;
}

#endif // GHOTI_IO_GIMG_SRC_STREAM_STREAM_INTERNAL_H
