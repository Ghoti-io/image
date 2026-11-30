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
 * Stream I/O abstraction for image library.
 */

#ifndef GHOTI_IO_GIMG_STREAM_H
#define GHOTI_IO_GIMG_STREAM_H

#include <ghoti.io/image/allocator.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/macros.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Opaque stream.
 *
 * A stream is made for one direction: an input stream (a memory buffer, or
 * callbacks with a `read`) is read from, and an output stream (a memory output
 * stream, or callbacks with a `write`) is written to. Handing one to a call of
 * the other direction - a read, peek or skip of an output stream, a write to
 * an input one, gimg_doc_load(), gimg_probe() or gimg_jpeg_tables_load() given
 * an output stream, gimg_doc_save() an input one - is GIMG_ERR_INVALID, and
 * the stream is left as it was.
 *
 * **Size, position and gaps** follow a file's rules, for every kind of stream
 * this library makes:
 *
 * - gimg_stream_size() is the number of bytes the stream holds: an input
 *   memory stream's length, and for a memory output stream the high-water
 *   mark of what was written - the end of the furthest write, never the
 *   capacity of the buffer behind it. A seek does not change it; only a write
 *   does.
 * - gimg_stream_tell() is where the next read or write happens.
 * - An output stream seeks to any offset, before or past its end. A write past
 *   the end fills the gap between the old end and the write with zero bytes,
 *   and gimg_stream_output_buffer() hands back exactly gimg_stream_size()
 *   bytes, every one of them written or zero-filled. Seeking back and
 *   rewriting earlier bytes - a header patched once its lengths are known -
 *   leaves the size where it was.
 * - An input memory stream cannot grow, so a seek past its end is
 *   GIMG_ERR_IO: the offset names bytes the source does not hold. A seek to
 *   the end itself is allowed, and a read there reads nothing.
 * - A stream of the caller's (gimg_stream_create_callbacks()) has no bytes of
 *   its own: its size is what its @a size callback answers, its seeks go to
 *   its @a seek callback, and a gap left by a write past its end is what the
 *   sink makes of it. A sink over a POSIX file follows the rules above
 *   because a file does.
 *
 * Until 2026-11 a memory output stream answered its capacity from
 * gimg_stream_size(), refused a seek past its capacity but not one past its
 * end, left the bytes of a gap as whatever the buffer held, and reported its
 * write position, not its end, as the size of gimg_stream_output_buffer().
 */
typedef struct GIMG_Stream GIMG_Stream;

/**
 * @brief Read up to size bytes into buffer.
 * @param stream Stream.
 * @param buffer Output buffer.
 * @param size Maximum bytes to read.
 * @param out_bytes_read On success, bytes actually read (may be less than
 * size); on a failure of the source, those read before it; otherwise 0.
 * @return GIMG_OK, GIMG_ERR_IO, or stream's stored error; GIMG_ERR_INVALID
 *   for a NULL @p stream, @p buffer or @p out_bytes_read, or an output
 *   @p stream (until 2026-11 an output stream read as empty).
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_read(
    GIMG_Stream * stream, void * buffer, size_t size, size_t * out_bytes_read);

/**
 * @brief Read exactly size bytes, looping on short reads until all bytes are
 * read or an error/EOF occurs. Use with chunked or non-seekable streams.
 * @return GIMG_OK if size bytes read, GIMG_ERR_IO or GIMG_ERR_FORMAT on
 *   error/EOF; GIMG_ERR_INVALID as gimg_stream_read().
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_read_exact(
    GIMG_Stream * stream, void * buffer, size_t size);

/**
 * @brief Write size bytes from buffer to stream.
 * @param stream Stream (must support write, e.g. memory output stream).
 * @param buffer Input buffer.
 * @param size Bytes to write.
 * @param buffer Input buffer; may be NULL only when @p size is 0.
 * @param out_bytes_written On success, bytes actually written; 0 on failure.
 *
 * The bytes go at gimg_stream_tell(), which advances past them. On a memory
 * output stream positioned past its end the gap is zero-filled first (see
 * ::GIMG_Stream), and the stream's size becomes the end of this write if that
 * is further than it was.
 * @return GIMG_OK, GIMG_ERR_IO, GIMG_ERR_OOM (a memory stream that could not
 *   grow, including one whose write would end past SIZE_MAX; it is then the
 *   stream's stored error), or the stream's stored error; GIMG_ERR_INVALID for a NULL
 *   @p stream or @p out_bytes_written, a NULL @p buffer with a non-zero
 *   @p size, or an input @p stream (GIMG_ERR_UNSUPPORTED until 2026-11).
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_write(GIMG_Stream * stream,
    const void * buffer, size_t size, size_t * out_bytes_written);

/**
 * @brief Peek at up to size bytes without consuming.
 * @param stream Stream.
 * @param buffer Output buffer.
 * @param size Maximum bytes to peek.
 * @param out_bytes_available Bytes actually available (may be less than size);
 *   0 on failure.
 * @return GIMG_OK; the stream's stored error or the source's; GIMG_ERR_LIMIT
 *   for more than ::GIMG_STREAM_PEEK_MAX bytes of a callback stream;
 *   GIMG_ERR_INVALID for a NULL @p stream, @p buffer or
 *   @p out_bytes_available, or an output @p stream (until 2026-11 an output
 *   memory stream handed back bytes it had never written).
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_peek(GIMG_Stream * stream, void * buffer,
    size_t size, size_t * out_bytes_available);

/**
 * @brief Skip up to count bytes.
 * @param stream Stream.
 * @param count Bytes to skip.
 * @param out_bytes_skipped Bytes actually skipped; on a failure, those
 *   skipped before it.
 * @return GIMG_OK; the stream's stored error or the source's;
 *   GIMG_ERR_INVALID for a NULL @p stream or @p out_bytes_skipped, or an
 *   output @p stream.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_skip(
    GIMG_Stream * stream, size_t count, size_t * out_bytes_skipped);

/**
 * @brief Seek to offset (if stream supports seeking).
 *
 * A memory output stream takes any offset, past its end included; the size
 * does not change until a write there (see ::GIMG_Stream).
 * @return GIMG_OK; GIMG_ERR_UNSUPPORTED for a stream that cannot seek;
 *   GIMG_ERR_IO for an offset past the end of an input memory stream, or the
 *   callback's own error (either is then the stream's stored error);
 *   GIMG_ERR_INVALID for a NULL @p stream.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_seek(GIMG_Stream * stream, size_t offset);

/**
 * @brief Current position (if stream supports tell): where the next read or
 * write happens, which after a seek on an output stream may be before or past
 * its end.
 * @return Byte offset or (size_t)-1 if not supported or @p stream is NULL.
 */
GIMG_API size_t gimg_stream_tell(const GIMG_Stream * stream);

/** @brief What gimg_stream_size() answers when the length is not known. */
#define GIMG_STREAM_SIZE_UNKNOWN ((size_t)-1)

/**
 * @brief Total size in bytes, or ::GIMG_STREAM_SIZE_UNKNOWN if not known.
 *
 * For an input memory stream, the length it was given. For a memory output
 * stream, the bytes it holds: the high-water mark of its writes, which a seek
 * alone does not move (see ::GIMG_Stream); not the capacity of its buffer,
 * which is what this answered until 2026-11. For a stream of the caller's,
 * what its @a size callback answers.
 *
 * A stream that cannot seek cannot know where its end is, so the
 * non-seekable constructors answer ::GIMG_STREAM_SIZE_UNKNOWN here even
 * though a length was passed to them - a caller reading from a pipe has no
 * such length to pass, and a stream that answered one would let a decoder
 * take a shortcut that is not available on the source it stands for.
 *
 * Callers must test against ::GIMG_STREAM_SIZE_UNKNOWN. Zero is a length,
 * not an absence: it is what an empty stream is. A NULL @p stream answers
 * ::GIMG_STREAM_SIZE_UNKNOWN.
 */
GIMG_API size_t gimg_stream_size(const GIMG_Stream * stream);

/**
 * @brief Get last error stored on stream: GIMG_OK when none is, and
 * GIMG_ERR_INVALID for a NULL @p stream (GIMG_ERR_INTERNAL until 2026-11).
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_error(const GIMG_Stream * stream);

/**
 * @brief A stream the caller supplies: a socket, a decompressor, a file read
 * by the caller's own code - anything the library is not to open itself.
 *
 * Every function but @a read (for an input stream) or @a write (for an output
 * one) is optional.  A source with no @a seek is read forward only, like a pipe
 * (gimg_stream_tell() answers (size_t)-1 for it, as for a memory stream that
 * cannot seek, and formats that find their data by offset - BMP, TIFF - are
 * refused on it); one with @a seek is treated as seekable, and one with @a size
 * as having a known length, which lets a decoder refuse a header that names more
 * than the source holds before it allocates.
 *
 * A read asks the callback again until the request is filled or it reports the
 * end of the stream, so a short read is never mistaken for the end.
 *
 * The callbacks are called from the thread that called the library function
 * and never from two at once on one stream.
 *
 * Made by its initialiser like every options struct (see
 * \ref GIMG_STRUCT_HEADER_INIT), then filled in:
 * `GIMG_Stream_Callbacks cb = GIMG_STREAM_CALLBACKS_INIT; cb.read = ...;`.
 * gimg_stream_create_callbacks() refuses a struct its initialiser did not make
 * with GIMG_ERR_INVALID, before it reads any function pointer in it.
 */
typedef struct GIMG_Stream_Callbacks {
  uint32_t struct_size;  ///< Header; see \ref GIMG_STRUCT_HEADER_INIT.
  uint32_t struct_magic; ///< Header: ::GIMG_STREAM_CALLBACKS_MAGIC.
  /** Read up to @p size bytes; set @p out_read (zero at end of stream). */
  GIMG_Result (*read)(
      void * ctx, void * buffer, size_t size, size_t * out_read);
  /** Write @p size bytes; set @p out_written. */
  GIMG_Result (*write)(
      void * ctx, const void * buffer, size_t size, size_t * out_written);
  /** Move to an absolute offset. */
  GIMG_Result (*seek)(void * ctx, size_t offset);
  /** The total length, or ::GIMG_STREAM_SIZE_UNKNOWN. */
  size_t (*size)(void * ctx);
  /** Called once when the stream is destroyed. */
  void (*close)(void * ctx);
  /** Passed to every callback. */
  void * ctx;
} GIMG_Stream_Callbacks;

/** GIMG_Stream_Callbacks.struct_magic. */
#define GIMG_STREAM_CALLBACKS_MAGIC 0x47494D0Au

/**
 * @brief A GIMG_Stream_Callbacks initialiser, for a declaration: the header
 * set, every callback and the context NULL. Set the ones you have afterwards.
 */
#define GIMG_STREAM_CALLBACKS_INIT                                             \
  GIMG_STRUCT_HEADER_INIT(GIMG_Stream_Callbacks, GIMG_STREAM_CALLBACKS_MAGIC)

/**
 * @brief Initialise a callbacks struct: the header, every callback and the
 * context NULL. gimg_stream_create_callbacks() handed a GIMG_Stream_Callbacks
 * not made by this or by GIMG_STREAM_CALLBACKS_INIT returns GIMG_ERR_INVALID
 * (see \ref GIMG_STRUCT_HEADER_INIT).
 * @param callbacks Struct to initialise, or NULL (nothing is done).
 * @param struct_size `sizeof *callbacks` as the caller compiled it; the
 *   gimg_stream_callbacks_default() macro passes it.
 */
GIMG_API void gimg_stream_callbacks_init(
    GIMG_Stream_Callbacks * callbacks, size_t struct_size);

/** @brief gimg_stream_callbacks_init() with the caller's `sizeof`. */
#define gimg_stream_callbacks_default(callbacks)                               \
  gimg_stream_callbacks_init((callbacks), sizeof *(callbacks))

/** The most gimg_stream_peek() can return from a stream of the caller's. */
#define GIMG_STREAM_PEEK_MAX 64u

/**
 * @brief Create a stream from the caller's callbacks (copied).
 * @return GIMG_OK, GIMG_ERR_INVALID for a NULL @p callbacks or
 *   @p out_stream, when @p callbacks was not made by its initialiser, or when
 *   neither @a read nor @a write is set (or both are), or GIMG_ERR_OOM.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_callbacks(
    const GIMG_Stream_Callbacks * callbacks, GIMG_Stream ** out_stream);

/** @brief As gimg_stream_create_callbacks() with an allocator. */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_callbacks_with_allocator(
    const GIMG_Allocator * allocator, const GIMG_Stream_Callbacks * callbacks,
    GIMG_Stream ** out_stream);

/**
 * @brief Create a memory stream from a buffer (borrowed; not freed).
 * Uses default allocator for the stream object.
 *
 * Every memory-stream constructor below returns GIMG_OK, GIMG_ERR_OOM, or
 * GIMG_ERR_INVALID for a NULL @p out_stream or a NULL @p data with a non-zero
 * @p size (GIMG_ERR_INTERNAL until 2026-11). NULL @p data with a @p size of 0
 * is an empty stream.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_memory(
    const void * data, size_t size, GIMG_Stream ** out_stream);

/**
 * @brief Create a memory stream with a specific allocator.
 * @param allocator Allocator for the stream object (NULL = default).
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_memory_with_allocator(
    const GIMG_Allocator * allocator, const void * data, size_t size,
    GIMG_Stream ** out_stream);

/**
 * @brief Create a read-only memory stream that does not support seek/tell.
 * Use for non-seekable sources (e.g. pipes); gimg_stream_tell returns
 * (size_t)-1, gimg_stream_seek returns GIMG_ERR_UNSUPPORTED, and
 * gimg_stream_size returns ::GIMG_STREAM_SIZE_UNKNOWN.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_memory_no_seek(
    const void * data, size_t size, GIMG_Stream ** out_stream);

/**
 * @brief Create a non-seekable memory stream with a specific allocator.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_memory_no_seek_with_allocator(
    const GIMG_Allocator * allocator, const void * data, size_t size,
    GIMG_Stream ** out_stream);

/**
 * @brief Create a read-only memory stream that limits each read to at most
 * max_bytes_per_read bytes (e.g. 1 for byte-at-a-time). Use to exercise
 * partial read handling; seek/tell supported.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_memory_chunked(
    const void * data, size_t size, size_t max_bytes_per_read,
    GIMG_Stream ** out_stream);

/**
 * @brief Create a chunked memory stream with a specific allocator.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_memory_chunked_with_allocator(
    const GIMG_Allocator * allocator, const void * data, size_t size,
    size_t max_bytes_per_read, GIMG_Stream ** out_stream);

/**
 * @brief Create a non-seekable, chunked memory stream (short reads, no seek).
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_memory_no_seek_chunked(
    const void * data, size_t size, size_t max_bytes_per_read,
    GIMG_Stream ** out_stream);

/**
 * @brief Create a non-seekable chunked memory stream with a specific allocator.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_memory_no_seek_chunked_with_allocator(
    const GIMG_Allocator * allocator, const void * data, size_t size,
    size_t max_bytes_per_read, GIMG_Stream ** out_stream);

/**
 * @brief Create a writable memory stream (for save/output).
 * Each write goes at the position, which starts at 0 and advances past it;
 * the buffer grows as needed. The stream seeks to any offset, and a write past
 * its end zero-fills the gap (see ::GIMG_Stream).
 * @param out_stream On success, a stream that supports gimg_stream_write.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_memory_output(
    GIMG_Stream ** out_stream);

/**
 * @brief Create a writable memory stream with a specific allocator.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_create_memory_output_with_allocator(
    const GIMG_Allocator * allocator, GIMG_Stream ** out_stream);

/**
 * @brief Get the buffer and size written to a memory output stream.
 * The size is gimg_stream_size()'s, the high-water mark of the writes, and
 * every byte below it was written or zero-filled; until 2026-11 it was the
 * write position, so a seek back cut the file there. The buffer is owned by
 * the stream and invalid after gimg_stream_destroy or the next write. A
 * stream with nothing written answers a size of 0 (and may answer a NULL
 * buffer).
 * @return GIMG_OK, or GIMG_ERR_INVALID - nothing then written - for a NULL
 *   argument or a @p stream gimg_stream_create_memory_output*() did not make
 *   (an input stream, or a stream of the caller's callbacks, holds no buffer
 *   of the library's). Until 2026-11 this returned nothing, and such a stream
 *   answered NULL and 0 (an output stream of the caller's, NULL and its byte
 *   count).
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_stream_output_buffer(
    const GIMG_Stream * stream, const void ** out_data, size_t * out_size);

/**
 * @brief Destroy stream and release resources.
 */
GIMG_API void gimg_stream_destroy(GIMG_Stream * stream);

//
// Limit options (spec §6.3). Used by load/decode paths.
//

/**
 * @brief A limit field's value for "no limit".
 *
 * Zero does not mean this. Zero means the library's default for that field,
 * so that a caller who passes no limits, or limits left at their defaults, is
 * protected,
 * and a caller who wants none has to say so.
 */
#define GIMG_LIMIT_NONE ((size_t)-1)

/**
 * @brief The default for GIMG_Limits.max_memory: two gibibytes of live
 * allocations.
 */
#define GIMG_DEFAULT_MAX_MEMORY ((size_t)1 << 31)

/**
 * @brief The default for GIMG_Limits.max_decoded_pixels: 2^25 pixels (8192 x
 * 4096, about 33.5 megapixels), which is GIMG_DEFAULT_MAX_MEMORY / 64.
 *
 * The two defaults are set together, so that the pixel cap is a promise the
 * memory cap keeps: a picture of up to this many pixels, of up to four
 * channels, that a codec accepts decodes under GIMG_DEFAULT_MAX_MEMORY, on
 * every decode path and at every shape the format allows. The costliest path
 * holds 52 bytes a pixel at its costliest shape (an animated PNG one pixel
 * wide, whose canvas, saved canvas and frame are each a row padded to 16
 * bytes); 64 leaves room for it. Most hold far less (a baseline 8-bit JPEG at
 * most 11, an 8-bit PNG 8 unless it is very narrow), so a caller decoding only
 * such pictures may raise this field with the memory cap unchanged. A JPEG
 * frame of five or more components, which this library decodes to a
 * multi-channel raster, is the exception: its working set grows with the
 * component count, and its loader refuses one past max_memory first.
 *
 * What a load holds is the file's coded data, whose size is the file's and not
 * the picture's: a long animation, a multi-page TIFF or a tiled TIFF whose
 * tiles are mostly padding can be refused under GIMG_DEFAULT_MAX_MEMORY at
 * load though each picture in it would decode. See api_options.
 */
#define GIMG_DEFAULT_MAX_DECODED_PIXELS (GIMG_DEFAULT_MAX_MEMORY / 64u)

/**
 * @brief Resource limits applied while loading and decoding.
 *
 * A field of 0 means the library's default for that field, and passing no
 * limits at all means the default for every field. ::GIMG_LIMIT_NONE removes
 * a limit. The defaults are there because an image file's header can name a
 * picture of any size in a few bytes: without them a hundred-byte file can
 * ask for gigabytes.
 * @see api_options
 */
typedef struct GIMG_Limits {
  uint32_t struct_size;  ///< Header; see \ref GIMG_STRUCT_HEADER_INIT.
  uint32_t struct_magic; ///< Header: ::GIMG_LIMITS_MAGIC.
  /**
   * 0 = ::GIMG_DEFAULT_MAX_DECODED_PIXELS. Read by every codec, at whichever stage knows the size:
   * BMP and JPEG while parsing the frame header, PNG, GIF and TIFF while
   * decoding, WebP from the canvas product at load. ICO reaches it through
   * whichever codec owns an entry's payload. A cap equal to the image's own
   * pixel count passes and one below it is refused, so it bounds what it
   * names rather than something near it.
   */
  size_t max_decoded_pixels;
  /**
   * 0 = ::GIMG_DEFAULT_MAX_MEMORY. The most memory, in bytes, that the
   * library may hold live at once in the blocks a load or a decode takes: the
   * peak of the sum of its own allocations within one gimg_doc_load() or
   * gimg_item_decode() call.
   *
   * Enforced beneath every codec, in the library's own allocation path, for
   * the whole of the call on the calling thread: the decoded raster, every
   * working buffer, every copied block of metadata. Each block is counted
   * from the allocation that takes it (a request is counted at the size
   * asked for, with no allowance for the allocator's own overhead) until it
   * is freed, so a decode that holds a raster and then a second buffer is
   * charged for both and one that frees the first before taking the second
   * is charged for the larger. An allocation that would take the live total
   * past the cap fails, and the call returns GIMG_ERR_LIMIT; the total
   * never exceeds the cap. Growing a block with the allocator's realloc is
   * charged for the growth; an allocator that moves the block holds old and
   * new together for a moment, which is its own and is not counted.
   *
   * It also bounds gimg_doc_save(), under GIMG_Save_Options::limits when the
   * options carry it, else the limits the document was loaded with, else (a
   * document built in memory) the defaults: the writer's working
   * buffers, the file composed in memory before it is written, the straight
   * copies a premultiplied raster is saved through, an item the save has to
   * decode for itself, and the growth of a memory stream given as the
   * destination, all counted together as above. A save refused by the cap
   * returns GIMG_ERR_LIMIT and writes nothing to the stream.
   * gimg_item_ensure_decoded() is a gimg_item_decode().
   *
   * What it does not bound: memory the call did not take (the stream's own
   * buffers, the caller's allocator's overhead, blocks taken before the call
   * such as a document's earlier decodes or the rasters a save is given,
   * which are not counted again). The operations in ops.h and the raster
   * constructors and copies are held to it too when the caller hands them
   * limits (the `limits` field of their options, or the `_with_limits`
   * variant; both caps read as here). Called without limits they are not
   * capped, because a caller may legitimately make a very large raster, and
   * what they allocate is the caller's to size. The returned
   * raster is counted while the call runs; once the call returns it is the
   * caller's. Each call gets the whole cap afresh. With the default, a
   * picture whose raster and working set pass two gibibytes needs this
   * raised as well as max_decoded_pixels.
   *
   * An inner load made by the library (a thumbnail, an embedded image) can
   * tighten the cap for itself and is also held to this one.
   */
  size_t max_memory;
  /**
   * 0 = a built-in four-mebibyte guard. Read by every codec, and the only cap
   * that bounds a metadata *total*: PNG's decompressed iCCP, JPEG's combined
   * COM segments, GIF's combined comments, BMP's embedded or resolved profile,
   * TIFF's ICC, XMP, JPEGTables and ImageDescription, and WebP's ICCP, EXIF
   * and XMP chunks. WebP joined that list on 2026-10-02: it was the sixth
   * codec and the only one that did not read this cap, so those three chunks
   * were bounded by the length of the file and nothing else.
   *
   * max_chunk_size bounds one segment as it sits in the file, which is a
   * different question - a file of many comment segments, each within that
   * cap, accumulated without bound before this was honoured, and a zlib bomb
   * in an iCCP chunk is small in the file and large after it.
   *
   * Two over-size cases, and they are not the same event. Past a cap **you**
   * set is GIMG_ERR_LIMIT, because you asked to be told. Past the built-in
   * guard, with no cap set, the object is dropped and the image still loads
   * untagged, because a profile larger than any real profile says the file is
   * describing something other than its own colour and the picture is not
   * wrong.
   */
  size_t max_metadata_size;
  /**
   * 0 = each codec's own built-in bound: 65536 frames for APNG and GIF, 1024
   * for WebP, 4096 directories for TIFF. GIMG_LIMIT_NONE lifts it.
   * @warning **Read by PNG, GIF, TIFF and WebP.** The formats whose multi-image
   * form this was written for - APNG, GIF's own frames, TIFF's IFD chain
   * (SubIFD pages too), and WebP ANMF frames. A BMP bitmap array also loads
   * as several items and is not capped.
   */
  size_t max_frame_count;
  /**
   * 0 = no cap on a single segment beyond the length of the stream. Read by
   * PNG, JPEG, GIF and WebP - the
   * formats built out of length-prefixed segments - and by whichever codec a
   * BMP wrapping a PNG or a JPEG, a TIFF whose strips are JPEG, or an icon
   * whose entry is a PNG hands its payload to. A DIB, a TIFF's tag table and
   * an icon directory have no chunk structure, so those three are otherwise
   * unaffected.
   *
   * WebP joined on 2026-10-02. A RIFF file is nothing but length-prefixed
   * chunks, so it was the format this cap most obviously described and the
   * one it did not reach: a one-byte cap refused a PNG, a JPEG and a GIF and
   * let every WebP through. It is enforced in webp_push_chunk(), which both
   * the top-level RIFF walk and the nested walk inside an ANMF payload call,
   * so a cap cannot be stepped around by nesting a bitstream in a frame.
   */
  size_t max_chunk_size;
  /** Zero; room to grow. A byte other than zero is refused with
   * GIMG_ERR_INVALID (until 2026-11-30 it was ignored). */
  uint8_t _reserved[8];
} GIMG_Limits;

/** GIMG_Limits.struct_magic. */
#define GIMG_LIMITS_MAGIC 0x47494D01u

/**
 * @brief A GIMG_Limits initialiser, for a declaration: the header
 * set, every other field zero, its default. Set the fields you want
 * afterwards.
 */
#define GIMG_LIMITS_INIT                                                       \
  GIMG_STRUCT_HEADER_INIT(GIMG_Limits, GIMG_LIMITS_MAGIC)

/**
 * @brief Initialize limits to the defaults: the header, and every other field
 * zero, which selects the library's default for that field. Set a field to
 * ::GIMG_LIMIT_NONE to remove its limit.
 *
 * A call that is handed a GIMG_Limits not made by this or by
 * GIMG_LIMITS_INIT returns GIMG_ERR_INVALID (see \ref GIMG_STRUCT_HEADER_INIT).
 * @param limits Struct to initialise, or NULL (nothing is done).
 * @param struct_size `sizeof *limits` as the caller compiled it; the
 *   gimg_limits_default() macro passes it.
 */
GIMG_API void gimg_limits_init(GIMG_Limits * limits, size_t struct_size);

/** @brief gimg_limits_init() with the caller's `sizeof`. */
#define gimg_limits_default(limits)                                            \
  gimg_limits_init((limits), sizeof *(limits))

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GIMG_STREAM_H
