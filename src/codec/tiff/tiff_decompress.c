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
 * Undo a strip's or tile's compression, and its predictor.
 *
 * Every method here comes from Ghoti.io Compress rather than from a copy
 * written into this codec. That is the point of a suite: TIFF's LZW is the
 * same LZW the compress library already implements with `lzw.format` set to
 * "tiff" - most significant bit first, which is the half GIF spells the other
 * way round - and PackBits is that library's default RLE profile, named after
 * the TIFF section that defines it. Deflate is Deflate.
 *
 * What is left here is the part that is TIFF's own: which numbers name which
 * method, how large a block should come out, and the predictor.
 */

#include <ghoti.io/image/macros.h>

#include <ghoti.io/compress/compress.h>
#include <ghoti.io/cutil/safemath.h>
#include <stdbool.h>

#include "../../core/alloc_internal.h"
#include "../shared/gcomp_alloc_internal.h"
#include "tiff_internal.h"

bool gimg_tiff_compression_known(uint16_t compression) {
  switch (compression) {
  case GIMG_TIFF_COMPRESSION_NONE:
  case GIMG_TIFF_COMPRESSION_LZW:
  case GIMG_TIFF_COMPRESSION_DEFLATE:
  case GIMG_TIFF_COMPRESSION_DEFLATE_OLD:
  case GIMG_TIFF_COMPRESSION_PACKBITS:
  case GIMG_TIFF_COMPRESSION_CCITT_RLE:
  case GIMG_TIFF_COMPRESSION_CCITT_T4:
  case GIMG_TIFF_COMPRESSION_CCITT_T6:
  case GIMG_TIFF_COMPRESSION_JPEG:
  case GIMG_TIFF_COMPRESSION_JPEG_OLD:
  case GIMG_TIFF_COMPRESSION_THUNDERSCAN:
    return true;
  default:
    return false;
  }
}

bool gimg_tiff_predictor_applies(uint16_t compression) {
  return compression == GIMG_TIFF_COMPRESSION_LZW ||
      compression == GIMG_TIFF_COMPRESSION_DEFLATE ||
      compression == GIMG_TIFF_COMPRESSION_DEFLATE_OLD;
}

/** The compress library's name for a TIFF compression number. */
static const char * tiff_method_name(uint16_t compression) {
  switch (compression) {
  case GIMG_TIFF_COMPRESSION_LZW:
    return "lzw";
  case GIMG_TIFF_COMPRESSION_DEFLATE:
  case GIMG_TIFF_COMPRESSION_DEFLATE_OLD:
    // Both numbers are a zlib stream. 8 is Adobe's registration and 32946
    // predates it; libtiff writes 8 and reads either, and so does this.
    return "zlib";
  case GIMG_TIFF_COMPRESSION_PACKBITS:
    return "rle";
  default:
    return NULL;
  }
}

/**
 * Options for one method, or NULL when it needs none.
 *
 * LZW is the only one that does, and the option is the whole difference
 * between TIFF's LZW and GIF's: the code words are packed most significant
 * bit first. A decoder handed the wrong end produces bytes rather than an
 * error, which is why this is set explicitly and not left to a default that
 * happens to be "gif".
 */
/**
 * Whether a strip holds the old bit-reversed LZW.
 *
 * TIFF's first LZW encoders, before the 1993 correction, packed their code
 * words least significant bit first - the way GIF does - and files written by
 * them are still in circulation. libtiff reads them, choosing by the same
 * two-byte test used here: a stream that begins with a zero byte whose
 * successor has its low bit set cannot be a correctly packed one, because a
 * correct stream opens with the Clear code 256 in nine bits, which is 0x80
 * followed by a byte with its top bit clear.
 *
 * That the reversed spelling *is* Ghoti.io Compress's "gif" profile is
 * measured rather than assumed: quad-lzw.tif's first strip decodes to
 * exactly its 7,680 bytes under "gif" and to nothing at all under "tiff".
 */
static bool tiff_lzw_is_reversed(const unsigned char * stored, size_t size) {
  return size >= 2u && stored[0] == 0u && (stored[1] & 1u) != 0u;
}

GIMG_NODISCARD static GIMG_Result tiff_method_options(gimg_gcomp_t * g,
    uint16_t compression, const unsigned char * stored, size_t stored_size,
    gcomp_options_t ** out_opts) {
  *out_opts = NULL;
  if (compression != GIMG_TIFF_COMPRESSION_LZW) {
    return GIMG_OK;
  }
  gcomp_options_t * opts = NULL;
  const GIMG_Result r = gimg_gcomp_options(g, &opts);
  if (r != GIMG_OK) {
    return r;
  }
  const char * format =
      tiff_lzw_is_reversed(stored, stored_size) ? "gif" : "tiff";
  // Setting a value copies it into the options, which can be refused too.
  gcomp_status_t set = gcomp_options_set_string(opts, "lzw.format", format);
  if (set == GCOMP_OK) {
    set = gcomp_options_set_uint64(opts, "lzw.lit_width", 8u);
  }
  if (set != GCOMP_OK) {
    gcomp_options_destroy(opts);
    return set == GCOMP_ERR_MEMORY ? GIMG_ERR_OOM : GIMG_ERR_INTERNAL;
  }
  *out_opts = opts;
  return GIMG_OK;
}

/** The inverse of gimg_tiff_sample(), for the depths the predictor undoes a
 * sample at a time: store @p v as sample @p index. */
static void tiff_row_put(unsigned char * row, size_t index, unsigned bits,
    bool big_endian, uint32_t v) {
  if (bits == 24u || bits == 32u) {
    const size_t n = bits / 8u;
    unsigned char * p = row + (index * n);
    for (size_t k = 0; k < n; k++) {
      p[big_endian ? (n - 1u - k) : k] = (unsigned char)(v >> (8u * k));
    }
    return;
  }
  size_t bit = (index * bits) + bits;  // One past the sample's last bit.
  for (unsigned left = bits; left > 0u;) {
    // From the least significant end: the low bits of v go at the end of
    // the sample, in the byte that holds its last bit.
    const unsigned end_in_byte = (unsigned)(((bit - 1u) & 7u) + 1u);
    const unsigned take = left < end_in_byte ? left : end_in_byte;
    const unsigned shift = 8u - end_in_byte;
    const unsigned mask = ((1u << take) - 1u) << shift;
    unsigned char * byte = row + ((bit - 1u) >> 3);
    *byte = (unsigned char)((*byte & ~mask) | (((v & ((1u << take) - 1u)) << shift) & mask));
    v >>= take;
    bit -= take;
    left -= take;
  }
}

/**
 * Undo horizontal differencing (TIFF 6.0 section 14).
 *
 * Each sample after the first pixel of a row was stored as the difference
 * from the sample one pixel to its left in the *same channel*, so the sum
 * runs along the row per channel and wraps at the sample width: "normal
 * two's complement arithmetic", which section 14 says loses nothing. With
 * PlanarConfiguration 2 a row carries one channel, which is why the stride
 * between a sample and its predecessor is a parameter rather than
 * SamplesPerPixel.
 *
 * Section 14 defines the predictor for every depth - its own worked case is
 * four-bit samples, unpacked, differenced and packed again - so every depth
 * the decoder reads is undone here: eight and sixteen bits directly, and the
 * rest a sample at a time, read and written back the way the row converter
 * reads it. A row's padding bits may be summed as a sample of their own;
 * nothing reads them.
 */
static void tiff_undo_predictor(const gimg_tiff_ifd_t * ifd,
    unsigned char * data, size_t size, size_t row_bytes, size_t channels) {
  if (ifd->predictor != 2u || row_bytes == 0u) {
    return;
  }
  const unsigned bits = ifd->bits_per_sample;
  if (bits == 0u || bits > 32u) {
    return;  // Refused at load; nothing to undo.
  }
  const size_t rows = size / row_bytes;
  for (size_t y = 0; y < rows; y++) {
    unsigned char * row = data + (y * row_bytes);
    if (bits == 8u) {
      const size_t samples = row_bytes;
      for (size_t i = channels; i < samples; i++) {
        row[i] = (unsigned char)(row[i] + row[i - channels]);
      }
    }
    else if (bits == 16u) {
      const size_t samples = row_bytes / 2u;
      for (size_t i = channels; i < samples; i++) {
        // The sum is taken in the file's byte order, because that is the
        // order the differences were written in: swapping first and adding
        // afterwards gives a different number.
        const size_t a = i * 2u, b = (i - channels) * 2u;
        uint16_t prev = ifd->file_big_endian
            ? (uint16_t)((row[b] << 8) | row[b + 1u])
            : (uint16_t)((row[b + 1u] << 8) | row[b]);
        uint16_t here = ifd->file_big_endian
            ? (uint16_t)((row[a] << 8) | row[a + 1u])
            : (uint16_t)((row[a + 1u] << 8) | row[a]);
        const uint16_t sum = (uint16_t)(here + prev);
        if (ifd->file_big_endian) {
          row[a] = (unsigned char)(sum >> 8);
          row[a + 1u] = (unsigned char)sum;
        }
        else {
          row[a] = (unsigned char)sum;
          row[a + 1u] = (unsigned char)(sum >> 8);
        }
      }
    }
    else {
      const size_t samples = (row_bytes * 8u) / bits;
      const uint32_t mask =
          bits == 32u ? 0xFFFFFFFFu : (uint32_t)((1u << bits) - 1u);
      for (size_t i = channels; i < samples; i++) {
        const uint32_t prev =
            gimg_tiff_sample(row, i - channels, bits, ifd->file_big_endian);
        const uint32_t here =
            gimg_tiff_sample(row, i, bits, ifd->file_big_endian);
        tiff_row_put(row, i, bits, ifd->file_big_endian,
            (uint32_t)(here + prev) & mask);
      }
    }
  }
}

GIMG_NODISCARD GIMG_Result gimg_tiff_block_bytes(const gimg_tiff_doc_state_t * st,
    const gimg_tiff_ifd_t * ifd, size_t block, size_t want,
    const unsigned char ** out_bytes, size_t * out_size, bool * out_owned,
    gimg_tiff_block_state_t * out_state) {
  *out_bytes = NULL;
  *out_size = 0;
  *out_owned = false;
  *out_state = GIMG_TIFF_BLOCK_WHOLE;
  if (block >= ifd->block_count) {
    return GIMG_ERR_INTERNAL;
  }
  const unsigned char * stored = st->file + ifd->block_offsets[block];
  const size_t stored_size = (size_t)ifd->block_byte_counts[block];

  if (ifd->compression == GIMG_TIFF_COMPRESSION_NONE) {
    *out_bytes = stored;
    *out_size = stored_size;
    if (stored_size == 0u && want > 0u) {
      *out_state = GIMG_TIFF_BLOCK_SPARSE;
    }
    else if (stored_size < want) {
      *out_state = GIMG_TIFF_BLOCK_SHORT;
    }
    return GIMG_OK;
  }
  if (want == 0u) {
    return GIMG_ERR_UNSUPPORTED;
  }

  if (ifd->compression == GIMG_TIFF_COMPRESSION_JPEG ||
      ifd->compression == GIMG_TIFF_COMPRESSION_JPEG_OLD) {
    // Handled a whole block at a time in tiff_jpeg.c, because a JPEG strip
    // does not expand to rows of samples this codec then converts - it
    // expands to a picture, colour conversion and all.
    return GIMG_ERR_INTERNAL;
  }

  if (ifd->compression == GIMG_TIFF_COMPRESSION_THUNDERSCAN) {
    unsigned char * room = (unsigned char *)gimg_malloc(st->allocator, want);
    if (!room) {
      return GIMG_ERR_OOM;
    }
    size_t rows = 0;
    const GIMG_Result tr =
        gimg_tiff_thunder_decode(ifd, stored, stored_size, room, want, &rows);
    if (tr != GIMG_OK) {
      gimg_free(st->allocator, room);
      return tr;
    }
    // A row of four-bit samples, counted as the load counted it so that a
    // width of 2^32 - 1 does not wrap a 32-bit size_t to a zero divisor.
    const size_t row_bytes = (size_t)gimg_tiff_row_bytes64(
        ifd->tiled ? ifd->tile_width : ifd->width, 1u, 4u);
    if (rows < want / row_bytes) {
      *out_state = GIMG_TIFF_BLOCK_SHORT;
    }
    *out_bytes = room;
    *out_size = want;
    *out_owned = true;
    return GIMG_OK;
  }

  // CCITT is not in the compress library and should not be: it is a bilevel
  // image coding that refers to the row above, not a byte-stream compressor,
  // and it needs the picture's width to mean anything at all.
  if (ifd->compression == GIMG_TIFF_COMPRESSION_CCITT_RLE ||
      ifd->compression == GIMG_TIFF_COMPRESSION_CCITT_T4 ||
      ifd->compression == GIMG_TIFF_COMPRESSION_CCITT_T6) {
    unsigned char * fax = (unsigned char *)gimg_malloc(st->allocator, want);
    if (!fax) {
      return GIMG_ERR_OOM;
    }
    size_t rows = 0;
    const GIMG_Result fr = gimg_tiff_fax_decode(
        st->allocator, ifd, stored, stored_size, fax, want, &rows);
    if (fr != GIMG_OK) {
      gimg_free(st->allocator, fax);
      return fr;
    }
    // As above, for rows of one-bit samples.
    const size_t row_bytes = (size_t)gimg_tiff_row_bytes64(
        ifd->tiled ? ifd->tile_width : ifd->width, 1u, 1u);
    if (rows < want / row_bytes) {
      *out_state = GIMG_TIFF_BLOCK_SHORT;
    }
    *out_bytes = fax;
    *out_size = want;
    *out_owned = true;
    return GIMG_OK;
  }

  const char * method = tiff_method_name(ifd->compression);
  if (!method) {
    return GIMG_ERR_UNSUPPORTED;
  }

  unsigned char * room = (unsigned char *)gimg_malloc(st->allocator, want);
  if (!room) {
    return GIMG_ERR_OOM;
  }
  gcomp_options_t * opts = NULL;
  // A block with no bytes at all is a sparse one - GIS tooling writes offset 0
  // and count 0 for a tile it left empty - and is what a stored block of no
  // bytes already is: its rows stay as they were.  It is not a reason to
  // refuse the pages whose other blocks decoded.
  if (stored_size == 0u) {
    *out_bytes = room;
    *out_size = 0;
    *out_owned = true;
    *out_state = GIMG_TIFF_BLOCK_SPARSE;
    return GIMG_OK;
  }
  // The decompressor's own blocks come from the document's allocator, like
  // the strip's (gcomp_alloc_internal.h).
  gimg_gcomp_t g;
  GIMG_Result r = gimg_gcomp_open(&g, st->allocator, method);
  if (r != GIMG_OK) {
    gimg_free(st->allocator, room);
    return r;
  }
  r = tiff_method_options(&g, ifd->compression, stored, stored_size, &opts);
  if (r != GIMG_OK) {
    gimg_gcomp_close(&g);
    gimg_free(st->allocator, room);
    return r;
  }
  size_t written = 0;
  const gcomp_status_t gs = gcomp_decode_buffer(
      g.registry, method, opts, stored, stored_size, room, want, &written);
  if (opts) {
    gcomp_options_destroy(opts);
  }
  gimg_gcomp_close(&g);
  // A decompressor refused the memory it needed has said nothing about the
  // block, however much it wrote first: the page fails with GIMG_ERR_OOM.
  // This was not looked for, so the refusal came out as GIMG_ERR_CORRUPT
  // when nothing had been written yet and, after a partial write, as a short
  // block - rows of zeros, a warning that the file was damaged, GIMG_OK.
  if (gs == GCOMP_ERR_MEMORY) {
    gimg_free(st->allocator, room);
    return GIMG_ERR_OOM;
  }
  // A block that expands to less than its geometry says is truncated data
  // rather than a reason to refuse the picture - the rows that arrived are
  // kept, exactly as for a stored block that is short. A method that failed
  // outright before writing anything is a different matter and is refused.
  if (gs != GCOMP_OK && written == 0u) {
    gimg_free(st->allocator, room);
    return GIMG_ERR_CORRUPT;
  }
  // Only a shortfall is reported.  A method that complained after writing
  // every byte the block needs (an LZW strip with no EOI code, trailing
  // bytes past the last row) lost nothing the picture uses.
  if (written < want) {
    *out_state = GIMG_TIFF_BLOCK_SHORT;
  }
  *out_bytes = room;
  *out_size = written;
  *out_owned = true;
  return GIMG_OK;
}

void gimg_tiff_undo_block_predictor(const gimg_tiff_ifd_t * ifd,
    unsigned char * data, size_t size, size_t row_bytes, size_t channels) {
  tiff_undo_predictor(ifd, data, size, row_bytes, channels);
}
