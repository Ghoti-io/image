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
 * Memory stream implementation.
 */

#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/stream.h>
#include <string.h>

#include "../core/alloc_internal.h"
#include "../core/struct_header_internal.h"
#include "stream_internal.h"

#define OUTPUT_INITIAL_CAP 4096

GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_memory(
    const void * data, size_t size, GIMG_Stream ** out_stream) {
  return gimg_stream_create_memory_with_allocator(NULL, data, size,
      out_stream);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_memory_no_seek(
    const void * data, size_t size, GIMG_Stream ** out_stream) {
  return gimg_stream_create_memory_no_seek_with_allocator(NULL, data, size,
      out_stream);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_memory_with_allocator(
    const GIMG_Allocator * allocator, const void * data, size_t size,
    GIMG_Stream ** out_stream) {
  if (!out_stream) {
    return GIMG_ERR_INVALID;
  }
  if (data == NULL && size != 0) {
    return GIMG_ERR_INVALID;
  }
  allocator = gimg_alloc_or_default(allocator);
  GIMG_Stream * s =
      (GIMG_Stream *)gimg_malloc(allocator, sizeof(GIMG_Stream));
  if (!s) {
    return GIMG_ERR_OOM;
  }
  s->allocator = allocator;
  s->data = (unsigned char *)data;
  s->size = size;
  s->length = 0;
  s->position = 0;
  s->error = GIMG_OK;
  s->can_seek = true;
  s->writable = false;
  s->max_read_chunk = 0;
  s->cb = NULL;
  s->pushback_len = 0;
  *out_stream = s;
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_memory_no_seek_with_allocator(
    const GIMG_Allocator * allocator, const void * data, size_t size,
    GIMG_Stream ** out_stream) {
  if (!out_stream) {
    return GIMG_ERR_INVALID;
  }
  if (data == NULL && size != 0) {
    return GIMG_ERR_INVALID;
  }
  allocator = gimg_alloc_or_default(allocator);
  GIMG_Stream * s =
      (GIMG_Stream *)gimg_malloc(allocator, sizeof(GIMG_Stream));
  if (!s) {
    return GIMG_ERR_OOM;
  }
  s->allocator = allocator;
  s->data = (unsigned char *)data;
  s->size = size;
  s->length = 0;
  s->position = 0;
  s->error = GIMG_OK;
  s->can_seek = false;
  s->writable = false;
  s->max_read_chunk = 0;
  s->cb = NULL;
  s->pushback_len = 0;
  *out_stream = s;
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_memory_chunked(
    const void * data, size_t size, size_t max_bytes_per_read,
    GIMG_Stream ** out_stream) {
  return gimg_stream_create_memory_chunked_with_allocator(
      NULL, data, size, max_bytes_per_read, out_stream);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_memory_chunked_with_allocator(
    const GIMG_Allocator * allocator, const void * data, size_t size,
    size_t max_bytes_per_read, GIMG_Stream ** out_stream) {
  if (!out_stream) {
    return GIMG_ERR_INVALID;
  }
  if (data == NULL && size != 0) {
    return GIMG_ERR_INVALID;
  }
  allocator = gimg_alloc_or_default(allocator);
  GIMG_Stream * s =
      (GIMG_Stream *)gimg_malloc(allocator, sizeof(GIMG_Stream));
  if (!s) {
    return GIMG_ERR_OOM;
  }
  s->allocator = allocator;
  s->data = (unsigned char *)data;
  s->size = size;
  s->length = 0;
  s->position = 0;
  s->error = GIMG_OK;
  s->can_seek = true;
  s->writable = false;
  s->max_read_chunk = max_bytes_per_read;
  s->cb = NULL;
  s->pushback_len = 0;
  *out_stream = s;
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_memory_no_seek_chunked(
    const void * data, size_t size, size_t max_bytes_per_read,
    GIMG_Stream ** out_stream) {
  return gimg_stream_create_memory_no_seek_chunked_with_allocator(
      NULL, data, size, max_bytes_per_read, out_stream);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_memory_no_seek_chunked_with_allocator(
    const GIMG_Allocator * allocator, const void * data, size_t size,
    size_t max_bytes_per_read, GIMG_Stream ** out_stream) {
  if (!out_stream) {
    return GIMG_ERR_INVALID;
  }
  if (data == NULL && size != 0) {
    return GIMG_ERR_INVALID;
  }
  allocator = gimg_alloc_or_default(allocator);
  GIMG_Stream * s =
      (GIMG_Stream *)gimg_malloc(allocator, sizeof(GIMG_Stream));
  if (!s) {
    return GIMG_ERR_OOM;
  }
  s->allocator = allocator;
  s->data = (unsigned char *)data;
  s->size = size;
  s->length = 0;
  s->position = 0;
  s->error = GIMG_OK;
  s->can_seek = false;
  s->writable = false;
  s->max_read_chunk = max_bytes_per_read;
  s->cb = NULL;
  s->pushback_len = 0;
  *out_stream = s;
  return GIMG_OK;
}

GIMG_NODISCARD static GIMG_Result grow_output(GIMG_Stream * s, size_t need) {
  size_t new_cap = s->size ? s->size : OUTPUT_INITIAL_CAP;
  while (new_cap < need) {
    if (new_cap > (size_t)-1 / 2) {
      return GIMG_ERR_OOM;
    }
    new_cap *= 2;
  }
  unsigned char * new_buf =
      (unsigned char *)gimg_realloc(s->allocator, s->data, new_cap);
  if (!new_buf) {
    return GIMG_ERR_OOM;
  }
  s->data = new_buf;
  s->size = new_cap;
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_memory_output(
    GIMG_Stream ** out_stream) {
  return gimg_stream_create_memory_output_with_allocator(NULL, out_stream);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_memory_output_with_allocator(
    const GIMG_Allocator * allocator, GIMG_Stream ** out_stream) {
  if (!out_stream) {
    return GIMG_ERR_INVALID;
  }
  allocator = gimg_alloc_or_default(allocator);
  GIMG_Stream * s =
      (GIMG_Stream *)gimg_malloc(allocator, sizeof(GIMG_Stream));
  if (!s) {
    return GIMG_ERR_OOM;
  }
  s->allocator = allocator;
  s->data = NULL;
  s->size = 0;
  s->length = 0;
  s->position = 0;
  s->error = GIMG_OK;
  s->can_seek = true;
  s->writable = true;
  s->max_read_chunk = 0;
  s->cb = NULL;
  s->pushback_len = 0;
  *out_stream = s;
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_output_buffer(
    const GIMG_Stream * stream, const void ** out_data, size_t * out_size) {
  // Only a memory output stream has a buffer of the library's. An input
  // stream, or one of the caller's callbacks, answered NULL and 0 until
  // 2026-11 - which is also what an output stream with nothing written
  // answers, so the wrong stream read as an empty file.
  if (!stream || !out_data || !out_size || !stream->writable || stream->cb) {
    return GIMG_ERR_INVALID;
  }
  // The size is the high-water mark, not the write position, so a seek back
  // to patch a header does not cut the file there (until 2026-11 it did, and
  // the bytes after it were dropped).
  *out_data = stream->data;
  *out_size = stream->length;
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_callbacks(
    const GIMG_Stream_Callbacks * callbacks, GIMG_Stream ** out_stream) {
  return gimg_stream_create_callbacks_with_allocator(
      NULL, callbacks, out_stream);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_callbacks_with_allocator(
    const GIMG_Allocator * allocator, const GIMG_Stream_Callbacks * callbacks,
    GIMG_Stream ** out_stream) {
  if (!callbacks || !out_stream) {
    return GIMG_ERR_INVALID;
  }
  // The header first: until it is known to be the caller's initialised
  // struct, its function pointers are not known to be functions.
  if (!GIMG_STRUCT_VALID(
          callbacks, GIMG_Stream_Callbacks, GIMG_STREAM_CALLBACKS_MAGIC)) {
    return GIMG_ERR_INVALID;
  }
  // One direction or the other, never both: a stream that is read and written
  // has no meaning for any caller here.
  if ((callbacks->read != NULL) == (callbacks->write != NULL)) {
    return GIMG_ERR_INVALID;
  }
  allocator = gimg_alloc_or_default(allocator);
  GIMG_Stream * s = (GIMG_Stream *)gimg_malloc(allocator, sizeof(GIMG_Stream));
  if (!s) {
    return GIMG_ERR_OOM;
  }
  s->cb = (GIMG_Stream_Callbacks *)gimg_malloc(
      allocator, sizeof(GIMG_Stream_Callbacks));
  if (!s->cb) {
    gimg_free(allocator, s);
    return GIMG_ERR_OOM;
  }
  *s->cb = *callbacks;
  s->allocator = allocator;
  s->data = NULL;
  s->size = 0;
  s->length = 0;
  s->position = 0;
  s->error = GIMG_OK;
  s->can_seek = callbacks->seek != NULL;
  s->writable = callbacks->write != NULL;
  s->max_read_chunk = 0;
  s->pushback_len = 0;
  *out_stream = s;
  return GIMG_OK;
}

GIMG_API void gimg_stream_destroy(GIMG_Stream * stream) {
  if (!stream) {
    return;
  }
  if (stream->cb) {
    if (stream->cb->close) {
      stream->cb->close(stream->cb->ctx);
    }
    gimg_free(stream->allocator, stream->cb);
    stream->cb = NULL;
    gimg_free(stream->allocator, stream);
    return;
  }
  if (stream->writable && stream->data) {
    gimg_free(stream->allocator, stream->data);
    stream->data = NULL;
  }
  gimg_free(stream->allocator, stream);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_write(GIMG_Stream * stream,
    const void * buffer, size_t size, size_t * out_bytes_written) {
  if (!stream || !out_bytes_written) {
    return GIMG_ERR_INVALID;
  }
  *out_bytes_written = 0;
  // An input stream handed to a write is the caller's argument being wrong,
  // not a feature this library lacks (GIMG_ERR_UNSUPPORTED until 2026-11).
  if (!stream->writable) {
    return GIMG_ERR_INVALID;
  }
  if (stream->error != GIMG_OK) {
    return stream->error;
  }
  if (size == 0) {
    return GIMG_OK;
  }
  if (!buffer) {
    return GIMG_ERR_INVALID;
  }
  if (stream->cb) {
    size_t wrote = 0;
    GIMG_Result r = stream->cb->write(stream->cb->ctx, buffer, size, &wrote);
    if (r == GIMG_OK && wrote > size) {
      r = GIMG_ERR_IO; // more than was offered is a broken callback
    }
    if (r != GIMG_OK) {
      stream->error = r;
      return r;
    }
    stream->position += wrote;
    *out_bytes_written = wrote;
    return GIMG_OK;
  }
  // A write past the end - after a seek there - holds a buffer reaching to
  // its last byte, and one whose end is past SIZE_MAX cannot be held at all.
  if (size > (size_t)-1 - stream->position) {
    stream->error = GIMG_ERR_OOM;
    return GIMG_ERR_OOM;
  }
  size_t need = stream->position + size;
  if (need > stream->size) {
    GIMG_Result r = grow_output(stream, need);
    if (r != GIMG_OK) {
      stream->error = r;
      return r;
    }
  }
  // The gap between the end and a write past it reads as zeros, the way a
  // file's does. Until 2026-11 it was whatever the buffer held there: the
  // growth of a realloc, which nothing had written.
  if (stream->position > stream->length) {
    memset(stream->data + stream->length, 0,
        stream->position - stream->length);
  }
  memcpy(stream->data + stream->position, buffer, size);
  stream->position += size;
  if (stream->position > stream->length) {
    stream->length = stream->position;
  }
  *out_bytes_written = size;
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_read(
    GIMG_Stream * stream, void * buffer, size_t size, size_t * out_bytes_read) {
  if (!stream || !buffer || !out_bytes_read) {
    return GIMG_ERR_INVALID;
  }
  *out_bytes_read = 0;
  // An output stream has nothing to read. Until 2026-11 this answered an
  // empty read, as though at the end of a file, so a reader handed the wrong
  // stream was told the file was short rather than that it was wrong.
  if (stream->writable) {
    return GIMG_ERR_INVALID;
  }
  if (stream->error != GIMG_OK) {
    return stream->error;
  }
  if (stream->cb) {
    // What was peeked comes first; then the source, if the caller wants more.
    size_t got = 0;
    unsigned char * out = (unsigned char *)buffer;
    if (stream->pushback_len > 0 && size > 0) {
      got = size < stream->pushback_len ? size : stream->pushback_len;
      memcpy(out, stream->pushback, got);
      stream->pushback_len -= got;
      memmove(stream->pushback, stream->pushback + got, stream->pushback_len);
    }
    // A source hands over what it has, which for a socket or a decompressor is
    // often less than was asked.  The codecs read headers and segments with a
    // single call and take a short one for the end of the file, so the
    // callback is called until the request is met or the source ends: a
    // stream of the caller's reads as a file does.
    while (got < size) {
      size_t n = 0;
      GIMG_Result r =
          stream->cb->read(stream->cb->ctx, out + got, size - got, &n);
      if (r == GIMG_OK && n > size - got) {
        r = GIMG_ERR_IO;
      }
      if (r != GIMG_OK) {
        stream->error = r;
        stream->position += got;
        *out_bytes_read = got;
        return r;
      }
      if (n == 0) {
        break;
      }
      got += n;
    }
    stream->position += got;
    *out_bytes_read = got;
    return GIMG_OK;
  }
  if (stream->max_read_chunk > 0 && size > stream->max_read_chunk) {
    size = stream->max_read_chunk;
  }
  size_t avail = stream->size - stream->position;
  if (size > avail) {
    size = avail;
  }
  if (size > 0 && stream->data) {
    memcpy(buffer, stream->data + stream->position, size);
  }
  stream->position += size;
  *out_bytes_read = size;
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_read_exact(
    GIMG_Stream * stream, void * buffer, size_t size) {
  if (!stream || !buffer) {
    return GIMG_ERR_INVALID;
  }
  unsigned char * p = (unsigned char *)buffer;
  size_t total = 0;
  while (total < size) {
    size_t n = 0;
    GIMG_Result r =
        gimg_stream_read(stream, p + total, size - total, &n);
    if (r != GIMG_OK) {
      return r;
    }
    if (n == 0) {
      return GIMG_ERR_FORMAT;
    }
    total += n;
  }
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_peek(GIMG_Stream * stream, void * buffer,
    size_t size, size_t * out_bytes_available) {
  if (!stream || !buffer || !out_bytes_available) {
    return GIMG_ERR_INVALID;
  }
  *out_bytes_available = 0;
  // An output stream has nothing to peek at. Until 2026-11 an output memory
  // stream answered with the bytes between its write position and its
  // capacity, which it had never written.
  if (stream->writable) {
    return GIMG_ERR_INVALID;
  }
  if (stream->error != GIMG_OK) {
    return stream->error;
  }
  if (stream->cb) {
    if (size > GIMG_STREAM_PEEK_MAX) {
      *out_bytes_available = 0;
      return GIMG_ERR_LIMIT;
    }
    // Read ahead into the stream's own buffer, so the source need not seek.
    while (stream->pushback_len < size) {
      size_t n = 0;
      GIMG_Result r = stream->cb->read(stream->cb->ctx,
          stream->pushback + stream->pushback_len,
          size - stream->pushback_len, &n);
      if (r == GIMG_OK && n > size - stream->pushback_len) {
        r = GIMG_ERR_IO;
      }
      if (r != GIMG_OK) {
        stream->error = r;
        *out_bytes_available = 0;
        return r;
      }
      if (n == 0) {
        break;
      }
      stream->pushback_len += n;
    }
    const size_t have =
        size < stream->pushback_len ? size : stream->pushback_len;
    memcpy(buffer, stream->pushback, have);
    *out_bytes_available = have;
    return GIMG_OK;
  }
  size_t avail = stream->size - stream->position;
  if (size > avail) {
    size = avail;
  }
  *out_bytes_available = size;
  if (size > 0 && stream->data) {
    memcpy(buffer, stream->data + stream->position, size);
  }
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_skip(
    GIMG_Stream * stream, size_t count, size_t * out_bytes_skipped) {
  if (!stream || !out_bytes_skipped) {
    return GIMG_ERR_INVALID;
  }
  *out_bytes_skipped = 0;
  if (stream->writable) {
    return GIMG_ERR_INVALID; // Nothing to skip over in an output stream.
  }
  if (stream->error != GIMG_OK) {
    return stream->error;
  }
  if (stream->cb) {
    // Read and set aside: the source may not be able to seek.
    unsigned char scratch[512];
    size_t skipped = 0;
    while (skipped < count) {
      const size_t want =
          count - skipped < sizeof(scratch) ? count - skipped : sizeof(scratch);
      size_t n = 0;
      GIMG_Result r = gimg_stream_read(stream, scratch, want, &n);
      if (r != GIMG_OK) {
        *out_bytes_skipped = skipped;
        return r;
      }
      if (n == 0) {
        break;
      }
      skipped += n;
    }
    *out_bytes_skipped = skipped;
    return GIMG_OK;
  }
  size_t avail = stream->size - stream->position;
  if (count > avail) {
    count = avail;
  }
  stream->position += count;
  *out_bytes_skipped = count;
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_seek(GIMG_Stream * stream, size_t offset) {
  if (!stream) {
    return GIMG_ERR_INVALID;
  }
  if (!stream->can_seek) {
    return GIMG_ERR_UNSUPPORTED;
  }
  if (stream->cb) {
    GIMG_Result r = stream->cb->seek(stream->cb->ctx, offset);
    if (r != GIMG_OK) {
      stream->error = r;
      return r;
    }
    stream->pushback_len = 0;
    stream->position = offset;
    return GIMG_OK;
  }
  // An output stream seeks anywhere, as a file does: the size is unchanged
  // until a write there, which zero-fills the gap. Until 2026-11 an offset
  // past the buffer's capacity - a number the caller cannot see - was an
  // error, and one short of it was not. An input stream cannot grow, so an
  // offset past its end names bytes that are not there.
  if (!stream->writable && offset > stream->size) {
    stream->error = GIMG_ERR_IO;
    return GIMG_ERR_IO;
  }
  stream->position = offset;
  return GIMG_OK;
}

GIMG_API size_t gimg_stream_tell(const GIMG_Stream * stream) {
  if (!stream || !stream->can_seek) {
    return (size_t)-1;
  }
  return stream->position;
}

GIMG_API size_t gimg_stream_size(const GIMG_Stream * stream) {
  // A stream that cannot seek does not know where its end is.  The memory
  // stream behind a non-seekable one was handed a length, but answering it
  // would make this a poor model of the pipe it stands for - and it is the
  // only model the codecs are ever tested against.
  if (!stream || !stream->can_seek) {
    return GIMG_STREAM_SIZE_UNKNOWN;
  }
  if (stream->cb) {
    return stream->cb->size ? stream->cb->size(stream->cb->ctx)
                            : GIMG_STREAM_SIZE_UNKNOWN;
  }
  // An output stream's size is what it holds, the high-water mark of its
  // writes. Until 2026-11 this answered the buffer's capacity: 4096 after a
  // one-byte write.
  return stream->writable ? stream->length : stream->size;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_error(const GIMG_Stream * stream) {
  return stream ? stream->error : GIMG_ERR_INVALID;
}

