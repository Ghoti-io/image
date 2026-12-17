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
 * Write a TIFF (TIFF 6.0 sections 2 and 8).
 *
 * **Every item becomes a directory.** TIFF is the only format this library
 * writes that can hold several pictures as pictures rather than as frames of
 * an animation or as a thumbnail, so a document of several items goes out
 * whole and none of the "item 0 and a documented silence" that BMP and JPEG
 * need. A one-item document is an ordinary single-page TIFF.
 *
 * **A level is a SubIFD of its page** (Technical Note 1, tag 330), not a page
 * of its own. Every item that is not a `GIMG_ITEM_LEVEL` is a directory in the
 * main chain; each level is a directory named by its page's SubIFDs entry,
 * with NewSubfileType bit 0 set, and is left out of the chain. A reader that
 * knows nothing of pyramids then counts the pages right, which it did not
 * when the levels were written into the chain: every level was another page.
 *
 * The file is laid out in one pass over a plan rather than written and
 * patched. Everything in a TIFF is found by absolute offset, so a writer
 * either computes its offsets before it writes a byte or seeks back to fix
 * them up - and seeking back is not available here, because an output stream
 * is append-only and the failing sink the write-failure sweep uses would have
 * no way to model it. So: measure every strip, lay the file out on paper,
 * then write it front to back.
 */

#include <ghoti.io/image/macros.h>

#include <ghoti.io/compress/compress.h>
#include <ghoti.io/cutil/safemath.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/color/color.h>
#include <ghoti.io/image/ops.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <string.h>

#include "../../container/doc_internal.h"
#include "../../core/alloc_internal.h"
#include "../../core/color_save_internal.h"
#include "../../core/safe_math_internal.h"
#include "../../meta/meta_loss.h"
#include "../../meta/xmp_internal.h"
#include "../codec_internal.h"
#include "../shared/gcomp_alloc_internal.h"
#include "tiff_internal.h"

/** Roughly how many bytes one strip should hold, uncompressed.
 *
 * libtiff's own default, and the reason for it is the same here: a strip is
 * the unit a reader has to hold in memory, and 8 KB is small enough that a
 * very tall image does not force a huge allocation and large enough that the
 * per-strip overhead - two offsets and two byte counts - stays negligible. */
#define GIMG_TIFF_STRIP_TARGET 8192u

/** One directory entry, before it is laid out. */
typedef struct {
  uint16_t tag;
  uint16_t type;
  uint32_t count;
  /** Values, already packed in the file's byte order. Points into the page's
   * value pool when longer than the inline field (four bytes, eight in
   * BigTIFF). */
  unsigned char inline_bytes[8];
  const unsigned char * values;
  size_t value_size;
} tiff_entry_out_t;

/** Everything one page needs, measured before anything is written. */
typedef struct {
  GIMG_Raster * raster;    ///< Owned when `raster_owned`.
  bool raster_owned;
  uint32_t width, height;
  uint16_t samples;        ///< SamplesPerPixel.
  uint16_t bits;           ///< BitsPerSample, the same for every sample.
  uint16_t photometric;
  bool has_alpha;
  /** A GIMG_CHANNEL_UNKNOWN raster of inks: a separated page with InkSet 2
   * and NumberOfInks, one sample per ink. */
  bool ink_set2;
  /** InkNames (333) for this page, borrowed from `ink_names_copy`, or NULL:
   * the page's names (its item's own, or the document's it shares), when
   * they name its inks. */
  const unsigned char * ink_names;
  size_t ink_names_size;
  unsigned char * ink_names_copy; ///< Owned; gimg_meta_raw_get copies into it.
  /** The raster's samples mean GCOL_CMYK_POLARITY_INK - 0 is full ink, a
   * JPEG's convention, stated or read so by cmyk_unstated - so every sample
   * is written as full scale minus itself:
   * a separated TIFF says 0 is no ink (section 16, DotRange's default). */
  bool complement;
  /** A reduced-resolution item (not the first): NewSubfileType bit 0, and a
   * SubIFD of `parent` rather than a directory in the main chain. */
  bool is_level;
  size_t parent;           ///< For a level: the page whose SubIFDs names it.
  size_t level_count;      ///< For a page: how many levels hang off it.
  size_t levels_filled;    ///< Levels whose offsets are in its SubIFDs so far.
  uint64_t next_at;        ///< For a page: the next page's directory, or 0.
  unsigned char * sub_ifds_in_pool; ///< Where SubIFDs' values landed, or NULL
                                    ///< when they fit in the entry.
  size_t sub_ifds_entry;            ///< Its index in `entries`.
  /** Set when an entry did not fit in `entries`: a directory missing a tag
   * is refused rather than written. */
  bool entries_overflowed;
  uint32_t rows_per_strip;
  size_t strip_count;
  unsigned char ** strips; ///< Each strip's bytes as they go into the file.
  /** The strips borrow the raster: uncompressed 8-bit rows already sit in
   * file order, so there is nothing to copy and nothing to free. */
  bool strips_borrowed;
  size_t * strip_sizes;
  uint64_t * strip_offsets;
  /** This page is being written as BigTIFF. Set before the entries are built,
   * because that is what chooses inline width and the offset type. */
  bool bigtiff;
  uint32_t x_dpi, y_dpi;
  bool has_dpi;
  /** A pixel aspect ratio and no DPI: XResolution and YResolution in that
   * proportion with ResolutionUnit 1. Pixel width over height is
   * YResolution over XResolution, so x_ratio is the ratio's height term. */
  uint32_t x_ratio, y_ratio;
  bool has_ratio;
  const unsigned char * icc; ///< The raster's profile, or `icc_built`.
  size_t icc_size;
  /** A profile built for the raster's colour model (owned), when it carries
   * none and the tags below could not say all of it. */
  void * icc_built;
  /** WhitePoint (318), PrimaryChromaticities (319) and TransferFunction
   * (301) to write: what the raster's description states, when no profile
   * does (tiff_plan_color()). */
  bool has_white;
  GCOL_Chromaticity white;
  bool has_primaries;
  GCOL_Chromaticity primaries[3];
  bool has_transfer;
  GCOL_Color_Info transfer;
  const char * description;  ///< Borrowed from the page's metadata.
  const unsigned char * xmp; ///< Borrowed from `xmp_copy`.
  size_t xmp_size;
  unsigned char * xmp_copy;  ///< Owned; gimg_meta_raw_get copies into it.
  /**
   * The eight informational ASCII tags, in `gimg_tiff_info_tags` order.
   * `info` borrows `info_copy`, which `gimg_meta_raw_get` fills.
   */
  const unsigned char * info[GIMG_TIFF_INFO_COUNT];
  size_t info_size[GIMG_TIFF_INFO_COUNT];
  unsigned char * info_copy[GIMG_TIFF_INFO_COUNT];
  /**
   * Thirteen tags are always written. NewSubfileType, a predictor, a
   * description, SubIFDs, extra samples, XMP, a profile, the nine
   * informational strings, an ink page's three section-16 tags and the three
   * colorimetry tags of section 20 can add twenty-one more (extra samples
   * and the ink tags never together, nor the ink tags and the colorimetry),
   * so thirty-one at most; forty leaves room for the next tag. Sixteen used to
   * be the bound, and once it was full `tiff_add_entry` dropped whatever came
   * last without saying so; a full table is now refused, not truncated.
   */
  tiff_entry_out_t entries[40];
  size_t entry_count;
  unsigned char * pool;    ///< Values too long for an entry.
  size_t pool_size;
  uint64_t pool_at;        ///< Where the pool lands in the file.
  unsigned char * offsets_in_pool; ///< Where StripOffsets landed, or NULL
                                   ///< when one strip put it inline.
  size_t offsets_entry;            ///< Its index in `entries`.
} tiff_page_t;

// ---------------------------------------------------------------------------
// Byte-order-aware writers
// ---------------------------------------------------------------------------

static void tiff_put_u16(unsigned char * p, uint16_t v, bool be) {
  if (be) {
    p[0] = (unsigned char)(v >> 8);
    p[1] = (unsigned char)v;
  }
  else {
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
  }
}

static void tiff_put_u32(unsigned char * p, uint32_t v, bool be) {
  if (be) {
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
  }
  else {
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
  }
}

static void tiff_put_u64(unsigned char * p, uint64_t v, bool be) {
  tiff_put_u32(be ? p : p + 4, (uint32_t)(v >> 32), be);
  tiff_put_u32(be ? p + 4 : p, (uint32_t)v, be);
}

/** Write @p size bytes, refusing a short write rather than reporting one. */
GIMG_NODISCARD static GIMG_Result tiff_write(
    GIMG_Stream * stream, const void * data, size_t size, size_t * total) {
  size_t wrote = 0;
  const GIMG_Result r = gimg_stream_write(stream, data, size, &wrote);
  if (r != GIMG_OK) {
    return r;
  }
  if (wrote != size) {
    return GIMG_ERR_IO;
  }
  *total += wrote;
  return GIMG_OK;
}

// ---------------------------------------------------------------------------
// Measuring one page
// ---------------------------------------------------------------------------

/**
 * What this writer makes of a raster's pixel format, or false to refuse.
 *
 * A GIMG_CHANNEL_UNKNOWN raster is a page of inks (InkSet 2, one sample per
 * ink), which is what the reader decodes such a page to; whether its channels
 * really are inks is the colour info's to say, and the caller checks it.
 */
static bool tiff_describe_raster(const GIMG_Pixel_Format * fmt,
    uint16_t * out_samples, uint16_t * out_bits, uint16_t * out_photometric,
    bool * out_alpha, bool * out_ink_set2) {
  if (!fmt || fmt->channel_count == 0u ||
      fmt->layout != GIMG_LAYOUT_INTERLEAVED ||
      fmt->channel_type != GIMG_CHANNEL_UNORM) {
    // Planar and signed or floating samples have no TIFF shape here: the
    // strips are packed from interleaved unsigned rows, and the model test
    // below used to let a signed raster of the right width through as one.
    return false;
  }
  const unsigned bits = gimg_pixel_format_channel_bits(fmt, 0);
  if (bits != 8u && bits != 16u) {
    return false;
  }
  for (unsigned i = 1; i < fmt->channel_count; i++) {
    if (gimg_pixel_format_channel_bits(fmt, i) != bits) {
      return false; // TIFF allows it; this writer has no reason to produce it.
    }
  }
  *out_bits = (uint16_t)bits;
  *out_alpha = false;
  *out_ink_set2 = false;
  switch (fmt->channel_model) {
  case GIMG_CHANNEL_GRAY:
    *out_samples = 1u;
    *out_photometric = GIMG_TIFF_PHOTOMETRIC_BLACK_IS_ZERO;
    return fmt->channel_count == 1u;
  case GIMG_CHANNEL_RGBA:
    *out_samples = 4u;
    *out_photometric = GIMG_TIFF_PHOTOMETRIC_RGB;
    *out_alpha = true;
    return fmt->channel_count == 4u;
  case GIMG_CHANNEL_RGB:
    *out_samples = 3u;
    *out_photometric = GIMG_TIFF_PHOTOMETRIC_RGB;
    return fmt->channel_count == 3u;
  case GIMG_CHANNEL_CMYK:
    *out_samples = 4u;
    *out_photometric = GIMG_TIFF_PHOTOMETRIC_CMYK;
    return fmt->channel_count == 4u;
  case GIMG_CHANNEL_UNKNOWN:
    // 1 to 255 inks: the count is eight bits, as GIMG_TIFF_MAX_INKS says.
    *out_samples = fmt->channel_count;
    *out_photometric = GIMG_TIFF_PHOTOMETRIC_CMYK;
    *out_ink_set2 = true;
    return true;
  default:
    return false;
  }
}

/** The compress library's name for a compression option, or NULL for none. */
static const char * tiff_save_method(uint8_t compression) {
  switch (compression) {
  case GIMG_TIFF_COMPRESS_PACKBITS:
    return "rle";
  case GIMG_TIFF_COMPRESS_LZW:
    return "lzw";
  case GIMG_TIFF_COMPRESS_DEFLATE:
    return "zlib";
  default:
    return NULL;
  }
}

static uint16_t tiff_save_compression_tag(uint8_t compression) {
  switch (compression) {
  case GIMG_TIFF_COMPRESS_PACKBITS:
    return GIMG_TIFF_COMPRESSION_PACKBITS;
  case GIMG_TIFF_COMPRESS_LZW:
    return GIMG_TIFF_COMPRESSION_LZW;
  case GIMG_TIFF_COMPRESS_DEFLATE:
    return GIMG_TIFF_COMPRESSION_DEFLATE;
  default:
    return GIMG_TIFF_COMPRESSION_NONE;
  }
}

/**
 * Horizontal differencing, the inverse of what the decoder undoes.
 *
 * At 8 and 16 bits only, which is every depth a page can have here:
 * page->bits is written in one place, by tiff_describe_raster(), which
 * returns false for any other depth, and gimg_tiff_save() then stops with
 * GIMG_ERR_UNSUPPORTED before that page reaches tiff_build_strips(), this
 * function's only caller. tiff_pack_strip() relies on the same two depths.
 *
 * There was an assert() here. It is gone because a library must not stop its
 * host's process, and with no NDEBUG in the build it was live in release
 * builds; the invariant is the one above, which holds by construction.
 */
static void tiff_apply_predictor(unsigned char * data, size_t size,
    size_t row_bytes, size_t channels, unsigned bits, bool be) {
  if (row_bytes == 0u) {
    return;
  }
  const size_t rows = size / row_bytes;
  for (size_t y = 0; y < rows; y++) {
    unsigned char * row = data + (y * row_bytes);
    if (bits == 8u) {
      for (size_t i = row_bytes; i-- > channels;) {
        row[i] = (unsigned char)(row[i] - row[i - channels]);
      }
    }
    else {
      const size_t samples = row_bytes / 2u;
      for (size_t i = samples; i-- > channels;) {
        const size_t a = i * 2u, b = (i - channels) * 2u;
        const uint16_t prev = be ? (uint16_t)((row[b] << 8) | row[b + 1u])
                                 : (uint16_t)((row[b + 1u] << 8) | row[b]);
        const uint16_t here = be ? (uint16_t)((row[a] << 8) | row[a + 1u])
                                 : (uint16_t)((row[a + 1u] << 8) | row[a]);
        const uint16_t diff = (uint16_t)(here - prev);
        tiff_put_u16(row + a, diff, be);
      }
    }
  }
}

/**
 * Pack one strip's rows out of the raster, in the file's byte order.
 *
 * A 16-bit sample is written in the order the header declares, which is the
 * whole reason this takes @p be: the raster holds host-order values and the
 * file holds whichever order the caller asked for.
 */
static void tiff_pack_strip(const tiff_page_t * page, const uint8_t * pixels,
    size_t stride, uint32_t first_row, uint32_t rows, unsigned char * out,
    bool be) {
  const size_t row_bytes =
      (size_t)page->width * page->samples * (page->bits / 8u);
  for (uint32_t y = 0; y < rows; y++) {
    const uint8_t * src = pixels + ((size_t)(first_row + y) * stride);
    unsigned char * dst = out + ((size_t)y * row_bytes);
    if (page->bits == 8u) {
      if (!page->complement) {
        memcpy(dst, src, row_bytes);
        continue;
      }
      for (size_t i = 0; i < row_bytes; i++) {
        dst[i] = (unsigned char)(0xFFu - src[i]);
      }
      continue;
    }
    const uint16_t * wide = (const uint16_t *)(const void *)src;
    const size_t samples = (size_t)page->width * page->samples;
    for (size_t i = 0; i < samples; i++) {
      const uint16_t v = page->complement ? (uint16_t)(0xFFFFu - wide[i])
                                          : wide[i];
      tiff_put_u16(dst + (i * 2u), v, be);
    }
  }
}

/**
 * Add one entry to a page's directory, and put its values where they belong.
 *
 * **This is the only place that decides inline against pool**, and it both
 * decides and copies. It used to decide here and reserve the space in the
 * caller, and the two disagreed the moment a value happened to be four bytes
 * or fewer: a one-sample image's BitsPerSample went inline while the caller
 * had still reserved two bytes for it, which slid every later value two bytes
 * and made every strip offset point into the value before it. The file was
 * the right length and its directory read perfectly; only the pixels were
 * somewhere else.
 *
 * @return Where the values landed in the pool, so a caller that must fill
 *   them in later - StripOffsets, whose values are not known until the file
 *   has a shape - can find them. NULL when they went inline.
 */
static unsigned char * tiff_add_entry(tiff_page_t * page, uint16_t tag,
    uint16_t type, uint32_t count, const unsigned char * values,
    size_t value_size) {
  if (page->entry_count >= sizeof(page->entries) / sizeof(page->entries[0])) {
    page->entries_overflowed = true;
    return NULL;
  }
  tiff_entry_out_t * e = &page->entries[page->entry_count++];
  e->tag = tag;
  e->type = type;
  e->count = count;
  e->values = NULL;
  e->value_size = value_size;
  memset(e->inline_bytes, 0, sizeof(e->inline_bytes));
  // Four bytes or fewer live in a classic entry; eight in a BigTIFF one.
  // Left-justified, in the file's byte order (section 2, "IFD Entry").
  const size_t inline_max = page->bigtiff ? 8u : 4u;
  if (value_size <= inline_max) {
    memcpy(e->inline_bytes, values, value_size);
    return NULL;
  }
  unsigned char * where = page->pool + page->pool_size;
  memcpy(where, values, value_size);
  page->pool_size += value_size;
  if (value_size & 1u) {
    // Section 2: a value offset is a word boundary. The pad is not part of
    // the count, and the pool is zeroed, so the extra byte is a NUL.
    page->pool_size += 1u;
  }
  e->values = where;
  return where;
}

/** True when every byte is NUL, which is an ASCII tag with nothing in it. */
static bool tiff_ascii_blank(const unsigned char * p, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (p[i] != 0u) {
      return false;
    }
  }
  return true;
}

static void tiff_free_page(const GIMG_Allocator * alloc, tiff_page_t * page) {
  if (page->strips && !page->strips_borrowed) {
    for (size_t i = 0; i < page->strip_count; i++) {
      gimg_free(alloc, page->strips[i]);
    }
  }
  gimg_free(alloc, page->strips);
  gimg_free(alloc, page->strip_sizes);
  gimg_free(alloc, page->strip_offsets);
  gimg_free(alloc, page->pool);
  gimg_free(alloc, page->xmp_copy);
  gimg_free(alloc, page->icc_built);
  gimg_free(alloc, page->ink_names_copy);
  for (size_t i = 0; i < GIMG_TIFF_INFO_COUNT; i++) {
    gimg_free(alloc, page->info_copy[i]);
  }
  if (page->raster_owned && page->raster) {
    gimg_raster_destroy(page->raster);
  }
  memset(page, 0, sizeof(*page));
}

/**
 * Compress every strip of a page, or copy it when nothing is asked for.
 *
 * The strips are kept rather than streamed because a TIFF's StripByteCounts
 * has to be written before the strips are, and a compressed strip's length
 * is not known until it exists.
 */
GIMG_NODISCARD static GIMG_Result tiff_build_strips(const GIMG_Allocator * alloc,
    tiff_page_t * page, const GIMG_Save_Options * options, bool be) {
  const uint8_t compression = options ? options->tiff_compression : 0u;
  const char * method = tiff_save_method(compression);
  const uint8_t predictor = options ? options->tiff_predictor : 0u;
  const size_t row_bytes =
      (size_t)page->width * page->samples * (page->bits / 8u);

  uint32_t rows = options ? options->tiff_rows_per_strip : 0u;
  if (rows == 0u) {
    rows = (uint32_t)(GIMG_TIFF_STRIP_TARGET / (row_bytes ? row_bytes : 1u));
    if (rows == 0u) {
      rows = 1u;
    }
  }
  if (rows > page->height) {
    rows = page->height;
  }
  page->rows_per_strip = rows;
  page->strip_count = ((size_t)page->height + rows - 1u) / rows;

  page->strips = (unsigned char **)gimg_calloc(
      alloc, page->strip_count, sizeof(unsigned char *));
  page->strip_sizes =
      (size_t *)gimg_calloc(alloc, page->strip_count, sizeof(size_t));
  page->strip_offsets =
      (uint64_t *)gimg_calloc(alloc, page->strip_count, sizeof(uint64_t));
  if (!page->strips || !page->strip_sizes || !page->strip_offsets) {
    return GIMG_ERR_OOM;
  }

  const uint8_t * pixels =
      (const uint8_t *)gimg_raster_pixels_const(page->raster);
  const size_t stride = gimg_raster_stride_bytes(page->raster);

  // An uncompressed 8-bit row is already the bytes the file wants, and the
  // rows are contiguous when the stride is the row length. Pointing at them
  // keeps a multi-gigabyte page from being held twice, which is the
  // difference between a file past 4 GiB fitting in memory and it not.
  if (!method && predictor == 0u && page->bits == 8u && !page->complement &&
      pixels && stride == row_bytes) {
    page->strips_borrowed = true;
    for (size_t s = 0; s < page->strip_count; s++) {
      const uint32_t first = (uint32_t)(s * rows);
      const uint32_t count =
          (page->height - first < rows) ? (page->height - first) : rows;
      size_t raw_size = 0;
      if (!gcu_safe_mul_size(count, row_bytes, &raw_size)) {
        return GIMG_ERR_LIMIT;
      }
      page->strips[s] = (unsigned char *)(pixels + ((size_t)first * stride));
      page->strip_sizes[s] = raw_size;
    }
    return GIMG_OK;
  }

  for (size_t s = 0; s < page->strip_count; s++) {
    const uint32_t first = (uint32_t)(s * rows);
    const uint32_t count =
        (page->height - first < rows) ? (page->height - first) : rows;
    size_t raw_size = 0;
    if (!gcu_safe_mul_size(count, row_bytes, &raw_size)) {
      return GIMG_ERR_LIMIT;
    }
    unsigned char * raw = (unsigned char *)gimg_malloc(alloc, raw_size);
    if (!raw) {
      return GIMG_ERR_OOM;
    }
    tiff_pack_strip(page, pixels, stride, first, count, raw, be);
    if (predictor == 2u) {
      tiff_apply_predictor(
          raw, raw_size, row_bytes, page->samples, page->bits, be);
    }
    if (!method) {
      page->strips[s] = raw;
      page->strip_sizes[s] = raw_size;
      continue;
    }
    // Room for a strip that does not compress, and the bound is twice the
    // input rather than the textbook one.
    //
    // PackBits *ought* to expand by at most one byte per 128 (section 9), and
    // a first draft allowed exactly that. Measured on a photographic strip of
    // 7,680 bytes, Ghoti.io Compress's RLE encoder produces 8,679 - about one
    // byte in eight rather than one in 128 - because it spells a two-byte run
    // as a repeat instead of folding it into the literal around it. That is
    // legal PackBits and a legal file, and it is not this codec's to fix;
    // what it changes here is the bound, because a writer that sizes its
    // buffer by what an encoder ought to do fails on the data where it does
    // not. Twice the input is the true worst case for any legal PackBits
    // output: a one-byte literal run costs two bytes, and nothing costs more.
    size_t room = 0;
    if (!gcu_safe_mul_size(raw_size, 2u, &room) ||
        !gcu_safe_add_size(room, 64u, &room)) {
      gimg_free(alloc, raw);
      return GIMG_ERR_LIMIT;
    }
    unsigned char * packed = (unsigned char *)gimg_malloc(alloc, room);
    if (!packed) {
      gimg_free(alloc, raw);
      return GIMG_ERR_OOM;
    }
    // The encoder's own blocks come from the save's allocator, like the
    // strip's (gcomp_alloc_internal.h).
    gimg_gcomp_t g;
    GIMG_Result r = gimg_gcomp_open(&g, alloc, method);
    gcomp_options_t * opts = NULL;
    gcomp_status_t gs = GCOMP_OK;
    if (r == GIMG_OK && compression == GIMG_TIFF_COMPRESS_LZW) {
      r = gimg_gcomp_options(&g, &opts);
      // Setting a value copies it into the options, which can be refused too.
      if (r == GIMG_OK) {
        gs = gcomp_options_set_string(opts, "lzw.format", "tiff");
      }
      if (r == GIMG_OK && gs == GCOMP_OK) {
        gs = gcomp_options_set_uint64(opts, "lzw.lit_width", 8u);
      }
      if (r == GIMG_OK && gs != GCOMP_OK) {
        r = gs == GCOMP_ERR_MEMORY ? GIMG_ERR_OOM : GIMG_ERR_INTERNAL;
      }
    }
    if (r != GIMG_OK) {
      if (opts) {
        gcomp_options_destroy(opts);
      }
      gimg_gcomp_close(&g);
      gimg_free(alloc, raw);
      gimg_free(alloc, packed);
      return r;
    }
    size_t written = 0;
    gs = gcomp_encode_buffer(
        g.registry, method, opts, raw, raw_size, packed, room, &written);
    if (opts) {
      gcomp_options_destroy(opts);
    }
    // An encoder that settled for less for want of memory has not written
    // what this save writes when nothing fails (gimg_gcomp_refused()).
    if (gs == GCOMP_OK && gimg_gcomp_refused(&g, GIMG_OK) != GIMG_OK) {
      gs = GCOMP_ERR_MEMORY;
    }
    gimg_gcomp_close(&g);
    gimg_free(alloc, raw);
    if (gs != GCOMP_OK) {
      gimg_free(alloc, packed);
      return gs == GCOMP_ERR_MEMORY ? GIMG_ERR_OOM : GIMG_ERR_INTERNAL;
    }
    page->strips[s] = packed;
    page->strip_sizes[s] = written;
  }
  return GIMG_OK;
}

/** One informational ASCII tag, or nothing when that slot is empty. */
static void tiff_add_info(tiff_page_t * page, size_t slot) {
  if (slot >= GIMG_TIFF_INFO_COUNT || !page->info[slot] ||
      page->info_size[slot] == 0u) {
    return;
  }
  tiff_add_entry(page, gimg_tiff_info_tags[slot], GIMG_TIFF_TYPE_ASCII,
      (uint32_t)page->info_size[slot], page->info[slot], page->info_size[slot]);
}

/** The sentence for a description a TIFF page states in part or not at
 * all (tiff_plan_color()). */
#define GIMG_TIFF_COLOR_DROPPED                                                \
  "Color description dropped: a TIFF page states color as an ICC profile "    \
  "(RGB or gray), or as WhitePoint, PrimaryChromaticities and a "             \
  "TransferFunction table (not on a separated page, and the primaries "       \
  "or the white only beside a table, which is otherwise gamma 2.2), and none " \
  "of these could state all the raster says"

/** Whether a RATIONAL over a million holds @p c. */
static bool tiff_rational_holds(GCOL_Chromaticity c) {
  return c.x >= 0.0 && c.x <= 4294.0 && c.y >= 0.0 && c.y <= 4294.0;
}

/**
 * What a page states of a raster's colour model when the raster carries no
 * profile, and the report of what it cannot.
 *
 * An RGB page gets a profile built for the model (gimg_color_icc_synthesize(),
 * read back and used only when it states the raster's model): the ICC tag is
 * what every reader of colour in a TIFF acts on. Otherwise TIFF 6.0 section
 * 20's tags state what they can, and only what is true:
 *
 * - TransferFunction (301) for any curve whose light stays within 0 to 1
 *   (gimg_tiff_transfer_tabulable()), on a gray or RGB page (section 20 does
 *   not use it for separated pages): three tables when an RGB page's channels
 *   differ.  An absolute scale the table's reader would not restore is
 *   reported.
 * - PrimaryChromaticities (319) and WhitePoint (318), together or either
 *   alone, only beside a TransferFunction: a page with either and no table
 *   has section 20's default curve, a gamma of 2.2 (which the reader
 *   applies), and that would be a statement the raster did not make. Until
 *   2026-11-30 primaries with no white, or a white alone, were written with
 *   no table, on the reasoning that only both make a page colorimetric.
 *
 * Whatever is left over is reported once, under the ICC profile row.
 */
GIMG_NODISCARD static GIMG_Result tiff_plan_color(const GIMG_Allocator * alloc,
    tiff_page_t * page, const GCOL_Color_Info * info) {
  const bool rgb = page->photometric == GIMG_TIFF_PHOTOMETRIC_RGB;
  const bool gray = page->photometric == GIMG_TIFF_PHOTOMETRIC_BLACK_IS_ZERO;
  // A gray profile has no place for primaries, so a gray page that states
  // some keeps to the tags, which have, when a table can state the curve.
  if (rgb ||
      (gray &&
          !(info->primaries_stated && gimg_tiff_transfer_tabulable(info)))) {
    void * built = NULL;
    size_t built_size = 0;
    const GIMG_Result r =
        gimg_color_icc_synthesize(alloc, info, gray, &built, &built_size);
    if (r != GIMG_OK) {
      return r;
    }
    if (built) {
      page->icc_built = built;
      page->icc = (const unsigned char *)built;
      page->icc_size = built_size;
      if (gray && info->primaries_stated) {
        gimg_save_loss_note_reason(GIMG_LOSS_ICC, GIMG_TIFF_COLOR_DROPPED);
      }
      return GIMG_OK;
    }
  }
  const bool table = (rgb || gray) && gimg_tiff_transfer_tabulable(info) &&
      !(gray && gimg_tiff_transfer_table_count(info) > 1u);
  GCOL_Gamut gamut;
  const bool named = gimg_color_stated_gamut(info, &gamut);
  const bool prims_fit = info->primaries_stated &&
      tiff_rational_holds(info->gamut.red) &&
      tiff_rational_holds(info->gamut.green) &&
      tiff_rational_holds(info->gamut.blue);
  if (!(rgb || gray) || !table) {
    // A separated page: no tag here describes its inks. Or no curve the
    // table can state: 318 or 319 alone would say gamma 2.2.
  }
  else if (prims_fit && named && tiff_rational_holds(gamut.white)) {
    page->has_primaries = true;
    page->has_white = true;
    page->white = gamut.white;
  }
  else if (prims_fit && !info->white_stated) {
    page->has_primaries = true;
  }
  else if (info->white_stated && tiff_rational_holds(info->gamut.white)) {
    page->has_white = true;
    page->white = info->gamut.white;
  }
  if (page->has_primaries) {
    page->primaries[0] = info->gamut.red;
    page->primaries[1] = info->gamut.green;
    page->primaries[2] = info->gamut.blue;
  }
  // What a reader of the table takes the samples to be relative to.
  GCOL_Reference reference = GCOL_REFERENCE_DISPLAY;
  GCOL_Sample_Scale scale = GCOL_SAMPLE_SCALE_RELATIVE;
  double white_luminance = 0.0;
  (void)gcol_transfer_conventions(
      info->transfer, &reference, &scale, &white_luminance);
  if (table) {
    page->has_transfer = true;
    page->transfer = *info;
    if (info->sample_scale == GCOL_SAMPLE_SCALE_ABSOLUTE &&
        scale != GCOL_SAMPLE_SCALE_ABSOLUTE) {
      gimg_save_loss_note_reason(GIMG_LOSS_ICC, GIMG_TIFF_COLOR_DROPPED);
    }
  }
  if ((info->primaries_stated && !page->has_primaries) ||
      (info->white_stated && !page->has_white) ||
      (info->transfer != GCOL_TRANSFER_UNKNOWN && !page->has_transfer)) {
    gimg_save_loss_note_reason(GIMG_LOSS_ICC, GIMG_TIFF_COLOR_DROPPED);
  }
  return GIMG_OK;
}

/** Build one page's directory entries into its value pool. */
GIMG_NODISCARD static GIMG_Result tiff_build_entries(const GIMG_Allocator * alloc,
    tiff_page_t * page, const GIMG_Save_Options * options, bool be) {
  // Room for every value that could need the pool. tiff_add_entry decides
  // which actually do, and this is only an upper bound on what it may use.
  size_t need = 0;
  need += (size_t)page->samples * 2u;  // BitsPerSample
  // Offsets are 4 bytes in classic TIFF and 8 in BigTIFF. The larger figure
  // is only an upper bound; tiff_add_entry records what it actually used.
  need += page->strip_count * (page->bigtiff ? 8u : 4u) * 2u;
  need += page->level_count * (page->bigtiff ? 8u : 4u); // SubIFDs
  need += 8u * 2u;                     // Two RATIONAL resolutions
  need += page->icc_size;              // The profile, if there is one
  need += 8u * 2u + 8u * 6u;           // WhitePoint, PrimaryChromaticities
  if (page->has_transfer) {
    need += ((size_t)1u << page->bits) * 2u * 3u; // TransferFunction
  }
  need += page->icc_size > 4u ? (page->icc_size & 1u) : 0u;
  need += page->xmp_size;              // The XMP packet, if there is one
  need += page->xmp_size > 4u ? (page->xmp_size & 1u) : 0u;
  if (page->description) {
    const size_t n = strlen(page->description) + 1u;
    need += n + (n & 1u);
  }
  for (size_t i = 0; i < GIMG_TIFF_INFO_COUNT; i++) {
    need += page->info_size[i] + (page->info_size[i] & 1u);
  }
  need += page->ink_names_size + (page->ink_names_size & 1u);
  need += 16u;
  page->pool = (unsigned char *)gimg_calloc(alloc, need, 1u);
  if (!page->pool) {
    return GIMG_ERR_OOM;
  }
  page->pool_size = 0;

  unsigned char scratch[8];
  unsigned char scratch16_white[16];
  // 254 sorts before every other tag, so it goes first. Bit 0 says "reduced
  // resolution", which a level is wherever it is written; a reader that
  // finds it in a SubIFD and one that finds it in the main chain both take
  // the directory for a smaller copy of its page.
  if (page->is_level) {
    tiff_put_u32(scratch, 1u, be);
    tiff_add_entry(page, GIMG_TIFF_TAG_NEW_SUBFILE_TYPE, GIMG_TIFF_TYPE_LONG,
        1u, scratch, 4u);
  }
  tiff_put_u32(scratch, page->width, be);
  tiff_add_entry(page, GIMG_TIFF_TAG_IMAGE_WIDTH, GIMG_TIFF_TYPE_LONG, 1u,
      scratch, 4u);
  tiff_put_u32(scratch, page->height, be);
  tiff_add_entry(page, GIMG_TIFF_TAG_IMAGE_LENGTH, GIMG_TIFF_TYPE_LONG, 1u,
      scratch, 4u);

  // BitsPerSample is one value per sample, so it is two bytes for grayscale
  // and goes inline, and six or eight for colour and goes in the pool. That
  // difference is exactly what the note on tiff_add_entry is about. An ink
  // page has up to 255 samples, more than the four-sample buffer on the
  // stack this used to fill could hold, so the values are allocated.
  {
    unsigned char * bps =
        (unsigned char *)gimg_malloc(alloc, (size_t)page->samples * 2u);
    if (!bps) {
      return GIMG_ERR_OOM;
    }
    for (uint16_t i = 0; i < page->samples; i++) {
      tiff_put_u16(bps + (i * 2u), page->bits, be);
    }
    tiff_add_entry(page, GIMG_TIFF_TAG_BITS_PER_SAMPLE, GIMG_TIFF_TYPE_SHORT,
        page->samples, bps, (size_t)page->samples * 2u);
    gimg_free(alloc, bps);
  }

  tiff_put_u16(scratch,
      tiff_save_compression_tag(options ? options->tiff_compression : 0u), be);
  tiff_add_entry(page, GIMG_TIFF_TAG_COMPRESSION, GIMG_TIFF_TYPE_SHORT, 1u,
      scratch, 2u);
  tiff_put_u16(scratch, page->photometric, be);
  tiff_add_entry(page, GIMG_TIFF_TAG_PHOTOMETRIC, GIMG_TIFF_TYPE_SHORT, 1u,
      scratch, 2u);

  // 269, 270, 271, 272. The pool and the directory walk share this order, so
  // the strings go in here rather than being sorted afterwards.
  tiff_add_info(page, 0u); // DocumentName, 269
  if (page->description) {
    const size_t n = strlen(page->description) + 1u;
    tiff_add_entry(page, GIMG_TIFF_TAG_IMAGE_DESCRIPTION,
        GIMG_TIFF_TYPE_ASCII, (uint32_t)n,
        (const unsigned char *)page->description, n);
  }
  tiff_add_info(page, 1u); // Make, 271
  tiff_add_info(page, 2u); // Model, 272

  // Zeroes for now: the offsets are not known until the file has a shape, and
  // the entry has to exist before the shape can be computed. Whichever of the
  // two places they end up - inline for a single strip, the pool for more -
  // is remembered so they can be filled in. BigTIFF stores them as LONG8.
  const uint16_t offset_type =
      page->bigtiff ? GIMG_TIFF_TYPE_LONG8 : GIMG_TIFF_TYPE_LONG;
  const size_t offset_unit = page->bigtiff ? 8u : 4u;
  size_t offsets_bytes = 0;
  if (!gcu_safe_mul_size(page->strip_count, offset_unit, &offsets_bytes)) {
    return GIMG_ERR_LIMIT;
  }
  unsigned char * offsets_scratch = (unsigned char *)gimg_calloc(
      alloc, offsets_bytes ? offsets_bytes : 1u, 1u);
  if (!offsets_scratch) {
    return GIMG_ERR_OOM;
  }
  page->offsets_in_pool = tiff_add_entry(page, GIMG_TIFF_TAG_STRIP_OFFSETS,
      offset_type, (uint32_t)page->strip_count, offsets_scratch,
      offsets_bytes);
  page->offsets_entry = page->entry_count - 1u;
  gimg_free(alloc, offsets_scratch);

  tiff_put_u16(scratch, page->samples, be);
  tiff_add_entry(page, GIMG_TIFF_TAG_SAMPLES_PER_PIXEL, GIMG_TIFF_TYPE_SHORT,
      1u, scratch, 2u);
  tiff_put_u32(scratch, page->rows_per_strip, be);
  tiff_add_entry(page, GIMG_TIFF_TAG_ROWS_PER_STRIP, GIMG_TIFF_TYPE_LONG, 1u,
      scratch, 4u);

  unsigned char * counts = (unsigned char *)gimg_calloc(
      alloc, offsets_bytes ? offsets_bytes : 1u, 1u);
  if (!counts) {
    return GIMG_ERR_OOM;
  }
  for (size_t i = 0; i < page->strip_count; i++) {
    if (page->bigtiff) {
      tiff_put_u64(counts + (i * 8u), (uint64_t)page->strip_sizes[i], be);
    }
    else {
      tiff_put_u32(counts + (i * 4u), (uint32_t)page->strip_sizes[i], be);
    }
  }
  tiff_add_entry(page, GIMG_TIFF_TAG_STRIP_BYTE_COUNTS, offset_type,
      (uint32_t)page->strip_count, counts, offsets_bytes);
  gimg_free(alloc, counts);

  // XResolution, YResolution and ResolutionUnit are baseline fields (TIFF
  // 6.0 section 3 lists all three as required), so they are always written.
  // A page with no resolution to state - the document has none, or the
  // policy removed it - says 1/1 with ResolutionUnit 1, "no absolute unit of
  // measurement": square pixels and no size, which is no information at all.
  // They used to be left out in that case, which made the file
  // non-conforming for no gain.
  {
    const uint32_t x_res = page->has_dpi ? page->x_dpi
        : page->has_ratio                ? page->x_ratio
                                         : 1u;
    const uint32_t y_res = page->has_dpi ? page->y_dpi
        : page->has_ratio                ? page->y_ratio
                                         : 1u;
    unsigned char res[8];
    tiff_put_u32(res, x_res, be);
    tiff_put_u32(res + 4u, 1u, be);
    tiff_add_entry(page, GIMG_TIFF_TAG_X_RESOLUTION,
        GIMG_TIFF_TYPE_RATIONAL, 1u, res, 8u);
    tiff_put_u32(res, y_res, be);
    tiff_put_u32(res + 4u, 1u, be);
    tiff_add_entry(page, GIMG_TIFF_TAG_Y_RESOLUTION,
        GIMG_TIFF_TYPE_RATIONAL, 1u, res, 8u);
  }

  tiff_put_u16(scratch, 1u, be); // PlanarConfiguration: interleaved.
  tiff_add_entry(page, GIMG_TIFF_TAG_PLANAR_CONFIG, GIMG_TIFF_TYPE_SHORT, 1u,
      scratch, 2u);
  tiff_add_info(page, 3u); // PageName, 285, before ResolutionUnit.

  // Inches for a stated resolution; 1, no absolute unit, for a ratio or the
  // 1/1 above.
  tiff_put_u16(scratch, page->has_dpi ? 2u : 1u, be);
  tiff_add_entry(page, GIMG_TIFF_TAG_RESOLUTION_UNIT, GIMG_TIFF_TYPE_SHORT,
      1u, scratch, 2u);
  if (page->has_transfer) {
    // TransferFunction (301): one table for every channel, or three in a
    // row when they differ (section 20).
    const size_t n = (size_t)1u << page->bits;
    const size_t tables = gimg_tiff_transfer_table_count(&page->transfer);
    uint16_t * table = (uint16_t *)gimg_malloc(alloc, n * sizeof(uint16_t));
    unsigned char * packed =
        (unsigned char *)gimg_malloc(alloc, tables * n * 2u);
    if (!table || !packed) {
      gimg_free(alloc, table);
      gimg_free(alloc, packed);
      return GIMG_ERR_OOM;
    }
    for (size_t c = 0; c < tables; c++) {
      gimg_tiff_transfer_table(&page->transfer, (unsigned)c, table, n);
      for (size_t k = 0; k < n; k++) {
        tiff_put_u16(packed + ((c * n + k) * 2u), table[k], be);
      }
    }
    tiff_add_entry(page, GIMG_TIFF_TAG_TRANSFER_FUNCTION, GIMG_TIFF_TYPE_SHORT,
        (uint32_t)(tables * n), packed, tables * n * 2u);
    gimg_free(alloc, table);
    gimg_free(alloc, packed);
  }
  // 305, 306, 315, 316, then the predictor at 317.
  tiff_add_info(page, 4u);
  tiff_add_info(page, 5u);
  tiff_add_info(page, 6u);
  tiff_add_info(page, 7u);
  if (options && options->tiff_predictor == 2u) {
    tiff_put_u16(scratch, 2u, be);
    tiff_add_entry(page, GIMG_TIFF_TAG_PREDICTOR, GIMG_TIFF_TYPE_SHORT, 1u,
        scratch, 2u);
  }
  // WhitePoint (318) and PrimaryChromaticities (319): RATIONALs, each
  // coordinate over a million (TIFF 6.0 section 20 gives 3127/10000; six
  // places is finer than any published table).
  if (page->has_white || page->has_primaries) {
    const GCOL_Chromaticity * pts[4] = {&page->white, &page->primaries[0],
        &page->primaries[1], &page->primaries[2]};
    unsigned char rat[48];
    for (size_t k = 0; k < 4u; k++) {
      if ((k == 0u && !page->has_white) || (k > 0u && !page->has_primaries)) {
        continue;
      }
      const size_t at = k == 0u ? 0u : (k - 1u) * 16u;
      unsigned char * q = k == 0u ? scratch16_white : rat + at;
      tiff_put_u32(q, (uint32_t)((pts[k]->x * 1000000.0) + 0.5), be);
      tiff_put_u32(q + 4, 1000000u, be);
      tiff_put_u32(q + 8, (uint32_t)((pts[k]->y * 1000000.0) + 0.5), be);
      tiff_put_u32(q + 12, 1000000u, be);
    }
    if (page->has_white) {
      tiff_add_entry(page, GIMG_TIFF_TAG_WHITE_POINT, GIMG_TIFF_TYPE_RATIONAL,
          2u, scratch16_white, 16u);
    }
    if (page->has_primaries) {
      tiff_add_entry(page, GIMG_TIFF_TAG_PRIMARY_CHROMATICITIES,
          GIMG_TIFF_TYPE_RATIONAL, 6u, rat, sizeof(rat));
    }
  }
  // SubIFDs (330), between the predictor and ExtraSamples. The offsets are
  // zeroes for now, like StripOffsets', and for the same reason: the levels'
  // directories have no place in the file until it has a shape. IFD (13) in
  // classic TIFF and IFD8 (18) in BigTIFF are the types Technical Note 1 and
  // the BigTIFF proposal give the tag; LONG would read the same, but IFD says
  // what the value is to a reader that walks a file it does not understand.
  if (page->level_count > 0u) {
    const size_t unit = page->bigtiff ? 8u : 4u;
    size_t bytes = 0;
    if (!gcu_safe_mul_size(page->level_count, unit, &bytes) ||
        page->level_count > 0xFFFFFFFFu) {
      return GIMG_ERR_LIMIT;
    }
    unsigned char * zeroes = (unsigned char *)gimg_calloc(alloc, bytes, 1u);
    if (!zeroes) {
      return GIMG_ERR_OOM;
    }
    page->sub_ifds_in_pool = tiff_add_entry(page, GIMG_TIFF_TAG_SUB_IFDS,
        page->bigtiff ? GIMG_TIFF_TYPE_IFD8 : GIMG_TIFF_TYPE_IFD,
        (uint32_t)page->level_count, zeroes, bytes);
    page->sub_ifds_entry = page->entry_count - 1u;
    gimg_free(alloc, zeroes);
  }
  // Section 16's tags for a page of inks that are not CMYK, at 332, 333 and
  // 334 (between SubIFDs and ExtraSamples). A CMYK page needs none: InkSet 1
  // and NumberOfInks 4 are the defaults. **DotRange (336) is never written**:
  // the samples are coverage on the default range, 0 to 2^BitsPerSample - 1,
  // whatever range the page was read from (the reader maps DotRange into the
  // raster and this writer complements a raster stated the other way round),
  // so the default is the truth, and absent is how section 16 spells it. A
  // reversed range instead of complemented samples would say the same thing
  // to a reader that honours DotRange and a negative to one that does not,
  // libtiff's RGBA interface among them.
  if (page->ink_set2) {
    tiff_put_u16(scratch, GIMG_TIFF_INK_SET_NOT_CMYK, be);
    tiff_add_entry(page, GIMG_TIFF_TAG_INK_SET, GIMG_TIFF_TYPE_SHORT, 1u,
        scratch, 2u);
    if (page->ink_names && page->ink_names_size > 0u) {
      tiff_add_entry(page, GIMG_TIFF_TAG_INK_NAMES, GIMG_TIFF_TYPE_ASCII,
          (uint32_t)page->ink_names_size, page->ink_names,
          page->ink_names_size);
    }
    tiff_put_u16(scratch, page->samples, be);
    tiff_add_entry(page, GIMG_TIFF_TAG_NUMBER_OF_INKS, GIMG_TIFF_TYPE_SHORT,
        1u, scratch, 2u);
  }
  // **No Orientation tag, deliberately.**
  //
  // gimg_item_decode applies the orientation for every codec in this
  // library - a raster that reaches a writer is the display image, already
  // rotated - so writing the source's tag beside those pixels would have a
  // reader rotate them a second time. The first draft did exactly that, and
  // the round trip came back rotated twice.
  //
  // Absent means 1, which is what these pixels are, so nothing is lost: the
  // orientation was not dropped, it was applied.
  if (page->has_alpha) {
    // Unassociated, which is what this library's RGBA means: the colour is
    // not premultiplied. Saying nothing would leave a reader to guess, and
    // libtiff's guess is that a fourth sample it was not told about is
    // unspecified rather than alpha.
    //
    // A raster whose alpha form is premultiplied never gets here:
    // gimg_doc_save writes such a document through straight copies, and
    // every decoder hands back straight rasters, so what this writer is
    // given is always unassociated.  A test pins that, because the tag
    // written here would be wrong for a premultiplied raster.
    tiff_put_u16(scratch, GIMG_TIFF_EXTRA_UNASSOCIATED_ALPHA, be);
    tiff_add_entry(page, GIMG_TIFF_TAG_EXTRA_SAMPLES, GIMG_TIFF_TYPE_SHORT,
        1u, scratch, 2u);
  }
  if (page->xmp && page->xmp_size > 0u) {
    tiff_add_entry(page, GIMG_TIFF_TAG_XMP, GIMG_TIFF_TYPE_BYTE,
        (uint32_t)page->xmp_size, page->xmp, page->xmp_size);
  }
  tiff_add_info(page, 8u); // Copyright, 33432, between XMP and the profile.
  if (page->icc && page->icc_size > 0u) {
    // A TIFF is what professional colour work is stored in, so a profile
    // that arrived has to leave again: dropping it makes the file's colours
    // mean something else without saying so.
    tiff_add_entry(page, GIMG_TIFF_TAG_ICC_PROFILE, GIMG_TIFF_TYPE_UNDEFINED,
        (uint32_t)page->icc_size, page->icc, page->icc_size);
  }
  // tiff_add_entry cannot fail the call it is in, so it says so here: a
  // directory that lost a tag to a full table is not one to write.
  return page->entries_overflowed ? GIMG_ERR_INTERNAL : GIMG_OK;
}

static void tiff_clear_entries(const GIMG_Allocator * alloc, tiff_page_t * page) {
  gimg_free(alloc, page->pool);
  page->pool = NULL;
  page->pool_size = 0;
  page->entry_count = 0;
  page->offsets_in_pool = NULL;
  page->offsets_entry = 0;
  page->sub_ifds_in_pool = NULL;
  page->sub_ifds_entry = 0;
  page->levels_filled = 0;
  page->entries_overflowed = false;
  page->pool_at = 0;
}

/**
 * The page a level hangs off: its role's subject, when that is a page.
 *
 * A subject that is itself a level is followed to the page it belongs to - a
 * level of a level is a smaller copy of the same picture, and the reader
 * takes SubIFDs from pages only. A chain that leads to no page - a loop of
 * levels, each naming another, which the document allows - gives the nearest
 * page before the item, which is the reading the main-chain spelling always
 * had.
 *
 * A subject never names the item itself or an index past the document (the
 * document refuses and clears one, see gimg_item_set_role()). The loop still
 * tests both: they are what bounds the read of @p plan, which a broken
 * invariant must not turn into a read past it, and the fallback that answers
 * them is the one a loop needs anyway.
 */
static size_t tiff_level_parent(
    const GIMG_Doc * doc, const tiff_page_t * plan, size_t pages, size_t i) {
  size_t at = gimg_item_role_subject(gimg_doc_item((GIMG_Doc *)doc, i));
  for (size_t step = 0; step < pages && at < pages && at != i; step++) {
    if (!plan[at].is_level) {
      return at;
    }
    at = gimg_item_role_subject(gimg_doc_item((GIMG_Doc *)doc, at));
  }
  for (size_t k = i; k-- > 0u;) {
    if (!plan[k].is_level) {
      return k;
    }
  }
  return 0u; // Item 0 is never a level, so this is not reached.
}

/**
 * Assign every offset. Classic TIFF is refused when one of them, or the
 * file's end, does not fit in 32 bits.
 *
 * Directories are laid out in item order, levels among them: an offset is
 * absolute, so a SubIFD may sit anywhere, and item order keeps the file in
 * the order the document was given in.
 */
GIMG_NODISCARD static GIMG_Result tiff_lay_out(
    tiff_page_t * plan, size_t pages, bool bigtiff, size_t * directory_at) {
  const size_t header = bigtiff ? 16u : 8u;
  const size_t entry_bytes = bigtiff ? 20u : 12u;
  const size_t ifd_fixed = bigtiff ? 16u : 6u; // The count, and the next pointer.
  size_t cursor = header;
  for (size_t i = 0; i < pages; i++) {
    tiff_page_t * page = &plan[i];
    for (size_t s = 0; s < page->strip_count; s++) {
      if (!bigtiff &&
          (cursor > 0xFFFFFFFFu || page->strip_sizes[s] > 0xFFFFFFFFu)) {
        return GIMG_ERR_LIMIT;
      }
      page->strip_offsets[s] = cursor;
      if (!gcu_safe_add_size(cursor, page->strip_sizes[s], &cursor)) {
        return GIMG_ERR_LIMIT;
      }
      // Keep every following offset even, as the format asks.
      if ((cursor & 1u) && !gcu_safe_add_size(cursor, 1u, &cursor)) {
        return GIMG_ERR_LIMIT;
      }
    }
  }
  for (size_t i = 0; i < pages; i++) {
    if (!bigtiff && cursor > 0xFFFFFFFFu) {
      return GIMG_ERR_LIMIT;
    }
    directory_at[i] = cursor;
    size_t ifd = 0;
    if (!gcu_safe_mul_size(plan[i].entry_count, entry_bytes, &ifd) ||
        !gcu_safe_add_size(ifd, ifd_fixed, &ifd) ||
        !gcu_safe_add_size(cursor, ifd, &cursor)) {
      return GIMG_ERR_LIMIT;
    }
    if (!bigtiff && cursor > 0xFFFFFFFFu) {
      return GIMG_ERR_LIMIT;
    }
    plan[i].pool_at = cursor;
    if (!gcu_safe_add_size(cursor, plan[i].pool_size, &cursor)) {
      return GIMG_ERR_LIMIT;
    }
  }
  if (!bigtiff && cursor > 0xFFFFFFFFu) {
    return GIMG_ERR_LIMIT;
  }
  return GIMG_OK;
}

/**
 * InkNames for one page, from that page's raw metadata ("tiff", 333): the
 * item's own, or the document's when it shares it. The reader fills it from
 * each separated page.
 *
 * Written when the page is a page of InkSet 2 and the block names exactly its
 * inks: NUL-terminated names, one per sample, a missing last terminator added
 * as the reader adds it. Anything else - a CMYK page (InkSet 1 names its inks,
 * and section 16 says InkNames should not be given for it), a page that is not
 * separated, or names that are not one per ink, which would make the reader
 * drop them - is not written, and is noted as lost rather than dropped in
 * silence. @p raw is NULL when the policy keeps no raw metadata, which is a
 * removal the caller asked for and not a loss.
 */
GIMG_NODISCARD static GIMG_Result tiff_take_ink_names(
    const GIMG_Allocator * alloc, tiff_page_t * page, const GIMG_Meta_Raw * raw) {
  size_t n = 0;
  if (!raw ||
      gimg_meta_raw_get(raw, "tiff", GIMG_TIFF_TAG_INK_NAMES, NULL, &n) !=
          GIMG_OK ||
      n == 0u) {
    return GIMG_OK;
  }
  if (!page->ink_set2) {
    gimg_save_loss_note_reason(GIMG_LOSS_NATIVE,
        "Format-specific metadata dropped: InkNames are written on an "
        "InkSet 2 page, and a page they describe is not one (a CMYK page's "
        "inks are named by InkSet 1)");
    return GIMG_OK;
  }
  page->ink_names_copy = (unsigned char *)gimg_malloc(alloc, n + 1u);
  if (!page->ink_names_copy) {
    return GIMG_ERR_OOM;
  }
  if (gimg_meta_raw_get(raw, "tiff", GIMG_TIFF_TAG_INK_NAMES,
          page->ink_names_copy, &n) != GIMG_OK) {
    return GIMG_ERR_INTERNAL; // Its size was just read.
  }
  if (page->ink_names_copy[n - 1u] != 0u) {
    page->ink_names_copy[n] = 0u;
    n += 1u;
  }
  size_t names = 0;
  for (size_t k = 0; k < n; k++) {
    names += page->ink_names_copy[k] == 0u;
  }
  if (names != page->samples) {
    gimg_save_loss_note_reason(GIMG_LOSS_NATIVE,
        "Format-specific metadata dropped: a page's InkNames do not name "
        "each of its inks, so they are not written");
    return GIMG_OK;
  }
  page->ink_names = page->ink_names_copy;
  page->ink_names_size = n;
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_tiff_save(GIMG_Codec * codec, const GIMG_Doc * doc,
    GIMG_Stream * stream, const char * format_name,
    const GIMG_Save_Options * options, GIMG_Save_Report * report) {
  (void)format_name;
  if (!codec || !doc || !stream || !report) {
    return GIMG_ERR_INTERNAL;
  }
  report->bytes_written = 0;
  const GIMG_Allocator * alloc = gimg_alloc_or_default(codec->allocator);
  const bool be = options && options->tiff_big_endian;

  const size_t pages = gimg_doc_item_count(doc);
  if (pages == 0u) {
    return GIMG_ERR_FORMAT;
  }
  // Each option holds a value it defines; any other was refused before the
  // writer ran (gimg_save_options_refusal).
  const uint8_t compression = options ? options->tiff_compression : 0u;
  const uint8_t predictor = options ? options->tiff_predictor : 0u;
  if (predictor == 2u &&
      !gimg_tiff_predictor_applies(tiff_save_compression_tag(compression))) {
    // Readers undo a Predictor under LZW and Deflate only: section 14 ties
    // it to LZW, and libtiff ignores the tag under every other compression,
    // PackBits and none included. Differenced strips under those would be
    // read back as their differences, so what the file means would depend on
    // the reader. Refused, rather than written as a file nothing agrees on.
    gimg_save_refuse(GIMG_ERR_UNSUPPORTED,
        "TIFF readers undo horizontal differencing (tiff_predictor 2) under "
        "LZW and Deflate only, so a file differenced under any other "
        "compression reads back as its differences: choose "
        "GIMG_TIFF_COMPRESS_LZW or GIMG_TIFF_COMPRESS_DEFLATE, or no "
        "predictor");
    return GIMG_ERR_UNSUPPORTED;
  }
  const uint8_t big_mode = options ? options->tiff_bigtiff : GIMG_TIFF_BIG_AUTO;

  tiff_page_t * plan =
      (tiff_page_t *)gimg_calloc(alloc, pages, sizeof(tiff_page_t));
  if (!plan) {
    return GIMG_ERR_OOM;
  }
  GIMG_Result r = GIMG_OK;
  // A non-square pixel aspect ratio that a page's resolution took the place
  // of.
  bool aspect_displaced = false;

  // ---- Measure every page --------------------------------------------
  for (size_t i = 0; i < pages && r == GIMG_OK; i++) {
    tiff_page_t * page = &plan[i];
    GIMG_Item * item = gimg_doc_item((GIMG_Doc *)doc, i);
    if (!item) {
      r = GIMG_ERR_INTERNAL;
      break;
    }
    page->is_level = i > 0u && gimg_item_role(item) == GIMG_ITEM_LEVEL;
    page->raster = gimg_item_raster(item);
    if (!page->raster) {
      GIMG_Result dr = gimg_item_decode(item, NULL, &page->raster);
      if (dr != GIMG_OK || !page->raster) {
        // The decode's own answer. An item with no raster and no codec
        // behind it to make one is the caller's document missing what the
        // save needs, which the decode calls GIMG_ERR_INVALID; until 2026-11
        // it called that GIMG_ERR_UNSUPPORTED and this turned it, and every
        // other UNSUPPORTED decode, into GIMG_ERR_FORMAT. A decode that
        // succeeds returns a raster.
        r = dr != GIMG_OK ? dr : GIMG_ERR_INTERNAL;
        break;
      }
      page->raster_owned = true;
    }
    if (!tiff_describe_raster(gimg_raster_format(page->raster),
            &page->samples, &page->bits, &page->photometric,
            &page->has_alpha, &page->ink_set2)) {
      r = GIMG_ERR_UNSUPPORTED;
      break;
    }
    const GCOL_Color_Info * info =
        gimg_raster_color_info_const(page->raster);
    if (page->ink_set2 &&
        (!info || info->cmyk_polarity == GCOL_CMYK_POLARITY_UNKNOWN)) {
      // An UNKNOWN raster is a page of inks only when its colour info says
      // which way its samples run (raster.h): that statement is what the
      // reader puts on an InkSet 2 page, and it is the only thing that tells
      // such a page from a JPEG's components of no meaning at all. A separated
      // page would claim inks for channels that claim nothing.
      gimg_save_refuse(GIMG_ERR_UNSUPPORTED,
          "TIFF has no form for channels with no stated meaning: a separated "
          "page says its samples are inks, and this raster does not; state "
          "its cmyk_polarity to write its channels as the inks of an InkSet "
          "2 page");
      r = GIMG_ERR_UNSUPPORTED;
      break;
    }
    page->width = gimg_raster_width(page->raster);
    page->height = gimg_raster_height(page->raster);
    if (page->width == 0u || page->height == 0u) {
      r = GIMG_ERR_FORMAT;
      break;
    }
    // The metadata policy.  This writer used to read none of it, so
    // GIMG_META_DROP_ALL still wrote the description, Artist, Make, Model
    // and the XMP packet.  XMP can carry a location and is not parsed, so
    // STRIP_GPS leaves it out; this writer has no Exif or GPS directory to
    // strip.
    //
    // The profile and the resolution follow the same two policies the BMP
    // and PNG writers apply to them: GIMG_META_DROP_ALL and
    // GIMG_META_KEEP_RAW_ONLY leave them out, the others keep them.  They
    // used to be written under every policy, so a DROP_ALL TIFF still
    // carried the source's profile and its DPI - the one writer whose
    // DROP_ALL output said where and on what the picture was made.  Leaving
    // the resolution out does not leave the tags out: tiff_build_entries
    // writes a unit-less 1/1, which baseline TIFF requires and which says
    // nothing.
    const GIMG_Meta_Policy policy =
        options ? options->metadata_policy : GIMG_META_PRESERVE_ALL;
    const bool use_common =
        policy != GIMG_META_DROP_ALL && policy != GIMG_META_KEEP_RAW_ONLY;
    const bool use_raw =
        policy != GIMG_META_DROP_ALL && policy != GIMG_META_KEEP_COMMON_ONLY;
    const bool use_xmp = use_raw && policy != GIMG_META_STRIP_GPS;
    // **Ink polarity.** A separated page's samples mean coverage, 0 for no
    // ink and full scale for a solid: that is DotRange's default (section
    // 16), and this writer writes no DotRange. A raster that says the other
    // thing - GCOL_CMYK_POLARITY_INK, which is what every JPEG CMYK load
    // states - is complemented on the way out; written as it stood, it was a
    // photographic negative to every TIFF reader, this library's included.
    // An unstated polarity means what it means to every writer
    // (gimg_save_cmyk_polarity): 0 is no ink, TIFF's own convention, unless
    // GIMG_Save_Options.cmyk_unstated says it is full ink - so one raster is
    // one picture as TIFF and as JPEG. Until 2026-11-30 each writer took it
    // to be its own file's convention, and the two wrote opposite pictures.
    page->complement =
        page->photometric == GIMG_TIFF_PHOTOMETRIC_CMYK &&
        gimg_save_cmyk_polarity(info, options) == GCOL_CMYK_POLARITY_INK;
    if (use_common && info && info->icc_bytes && info->icc_size > 0u) {
      page->icc = (const unsigned char *)info->icc_bytes;
      page->icc_size = info->icc_size;
    }
    else if (use_common && gimg_color_states_model(info)) {
      r = tiff_plan_color(alloc, page, info);
      if (r != GIMG_OK) {
        break;
      }
    }
    // Each page writes its own metadata: an item's own, when it has some,
    // or else the document's, which is the first page's and is shared by
    // every page that has none of its own.
    GIMG_Meta_Common * common = gimg_item_meta_common(item);
    if (common) {
      uint32_t x = 0, y = 0;
      if (use_common && gimg_meta_common_dpi(common, &x, &y) == GIMG_OK &&
          x > 0u && y > 0u) {
        page->x_dpi = x;
        page->y_dpi = y;
        page->has_dpi = true;
      }
    }
    // A pixel aspect ratio is what ResolutionUnit 1 is for (section 8: no
    // absolute unit, for pixels that may not be square and have no
    // meaningful size), so a page without a DPI states it there
    // rather than claiming the square pixels of a 1/1. With a DPI the two
    // share the fields, and the size wins, as it does in PNG and JPEG. Kept
    // under the policies that keep everything; a background color and an
    // aspect ratio are neither common metadata nor raw blocks.
    //
    // Each page states its own item's ratio, which is the document's unless
    // the item has one of its own, as each states its own resolution; a
    // page whose resolution takes the ratio's place loses that page's ratio.
    {
      uint32_t num = 0u, den = 0u;
      if (gimg_save_loss_item_nonsquare_aspect(item, &num, &den)) {
        if (page->has_dpi) {
          aspect_displaced = true;
        }
        else if (use_common && use_raw) {
          page->x_ratio = den;
          page->y_ratio = num;
          page->has_ratio = true;
        }
      }
    }
    if (common) {
      page->description =
          use_common ? gimg_meta_common_description(common) : NULL;
      if (page->description && page->description[0] == '\0') {
        page->description = NULL;
      }
    }
    GIMG_Meta_Raw * raw = use_raw ? gimg_item_meta_raw(item) : NULL;
    if (raw) {
      if (use_xmp) {
        // The page's XMP as one packet: its own tag 700 when it has one,
        // byte for byte, and otherwise whatever form it arrived in (a JPEG's
        // main and extended parts joined). A copy that cannot be had fails
        // the save, as every other block this writer carries does.
        size_t xmp_size = 0;
        const GIMG_Result xr = gimg_meta_raw_xmp_copy(
            alloc, raw, "tiff", &page->xmp_copy, &xmp_size);
        if (xr == GIMG_OK) {
          page->xmp = page->xmp_copy;
          page->xmp_size = xmp_size;
        }
        else if (xr == GIMG_ERR_CORRUPT) {
          gimg_save_loss_note_reason(GIMG_LOSS_XMP, GIMG_XMP_UNJOINABLE);
        }
        else if (xr != GIMG_ERR_UNSUPPORTED) {
          r = xr;
        }
      }
      for (size_t k = 0; k < GIMG_TIFF_INFO_COUNT && r == GIMG_OK; k++) {
        size_t n = 0;
        if (gimg_meta_raw_get(raw, "tiff", gimg_tiff_info_tags[k], NULL,
                &n) != GIMG_OK ||
            n == 0u) {
          continue;
        }
        page->info_copy[k] = (unsigned char *)gimg_malloc(alloc, n + 1u);
        if (!page->info_copy[k]) {
          r = GIMG_ERR_OOM;
          break;
        }
        if (gimg_meta_raw_get(raw, "tiff", gimg_tiff_info_tags[k],
                page->info_copy[k], &n) != GIMG_OK ||
            tiff_ascii_blank(page->info_copy[k], n)) {
          continue;
        }
        if (page->info_copy[k][n - 1u] != 0u) {
          page->info_copy[k][n] = 0u;
          n += 1u;
        }
        page->info[k] = page->info_copy[k];
        page->info_size[k] = n;
      }
    }
    if (r == GIMG_OK) {
      r = tiff_take_ink_names(alloc, page, raw);
    }
    if (r == GIMG_OK) {
      r = tiff_build_strips(alloc, page, options, be);
    }
  }

  if (r == GIMG_OK && aspect_displaced) {
    gimg_save_loss_note_reason(GIMG_LOSS_ASPECT,
        "Pixel aspect ratio dropped: XResolution and YResolution state the "
        "resolution, which takes the ratio's place");
  }

  // ---- Hang every level off its page ------------------------------------
  //
  // Before the entries are built, because a page's SubIFDs entry has one
  // value per level and its length decides where everything after it goes.
  for (size_t i = 0; i < pages && r == GIMG_OK; i++) {
    if (plan[i].is_level) {
      plan[i].parent = tiff_level_parent(doc, plan, pages, i);
      plan[plan[i].parent].level_count++;
    }
  }

  // ---- Choose classic or BigTIFF, then lay the file out ----------------
  //
  // The strips are measured first. A default save is BigTIFF only when an
  // offset in the classic layout does not fit in 32 bits; forcing either
  // container skips that choice. Entries are built after the choice, because
  // a value of five to eight bytes is inline in BigTIFF and in the pool in
  // classic TIFF, and that changes the offsets.
  //
  // Header, then every page's strips, then every page's directory followed
  // by its own value pool. Nothing is patched afterwards, so every offset
  // below has to be right the first time.
  size_t ifd_at[64];
  const bool many = pages > (sizeof(ifd_at) / sizeof(ifd_at[0]));
  size_t * directory_at = NULL;
  bool bigtiff = big_mode == GIMG_TIFF_BIG_FORCE;
  if (r == GIMG_OK) {
    directory_at = many ? (size_t *)gimg_calloc(alloc, pages, sizeof(size_t))
                        : ifd_at;
    if (!directory_at) {
      r = GIMG_ERR_OOM;
    }
  }
  if (r == GIMG_OK && !bigtiff) {
    for (size_t i = 0; i < pages && r == GIMG_OK; i++) {
      plan[i].bigtiff = false;
      r = tiff_build_entries(alloc, &plan[i], options, be);
    }
    if (r == GIMG_OK) {
      r = tiff_lay_out(plan, pages, false, directory_at);
      if (r == GIMG_ERR_LIMIT && big_mode == GIMG_TIFF_BIG_CLASSIC) {
        // Every limit the classic layout meets is an offset or a length past
        // what 32 bits hold, which is the one thing BigTIFF changes.
        gimg_save_refuse(GIMG_ERR_LIMIT,
            "tiff_bigtiff is GIMG_TIFF_BIG_CLASSIC, and the file needs an "
            "offset or a strip length past 4 GiB, which classic TIFF's "
            "32-bit fields cannot hold: use GIMG_TIFF_BIG_AUTO or "
            "GIMG_TIFF_BIG_FORCE to write BigTIFF");
      }
    }
    if (r == GIMG_ERR_LIMIT && big_mode == GIMG_TIFF_BIG_AUTO) {
      for (size_t i = 0; i < pages; i++) {
        tiff_clear_entries(alloc, &plan[i]);
      }
      bigtiff = true;
      r = GIMG_OK;
    }
  }
  if (r == GIMG_OK && bigtiff) {
    for (size_t i = 0; i < pages && r == GIMG_OK; i++) {
      plan[i].bigtiff = true;
      r = tiff_build_entries(alloc, &plan[i], options, be);
    }
    if (r == GIMG_OK) {
      r = tiff_lay_out(plan, pages, true, directory_at);
    }
  }
  // The strip offsets are known now, so the entry that names them can be
  // filled in - it was reserved with the right length and nothing else. The
  // same goes for each page's SubIFDs, which name its levels' directories in
  // item order.
  for (size_t i = 0; i < pages && r == GIMG_OK; i++) {
    tiff_page_t * page = &plan[i];
    if (page->is_level) {
      tiff_page_t * owner = &plan[page->parent];
      const size_t slot = owner->levels_filled++;
      unsigned char * dst = owner->sub_ifds_in_pool
          ? owner->sub_ifds_in_pool
          : owner->entries[owner->sub_ifds_entry].inline_bytes;
      if (owner->bigtiff) {
        tiff_put_u64(dst + (slot * 8u), (uint64_t)directory_at[i], be);
      }
      else {
        tiff_put_u32(dst + (slot * 4u), (uint32_t)directory_at[i], be);
      }
    }
    if (page->offsets_in_pool) {
      for (size_t s = 0; s < page->strip_count; s++) {
        if (page->bigtiff) {
          tiff_put_u64(page->offsets_in_pool + (s * 8u),
              page->strip_offsets[s], be);
        }
        else {
          tiff_put_u32(page->offsets_in_pool + (s * 4u),
              (uint32_t)page->strip_offsets[s], be);
        }
      }
    }
    else if (page->strip_count > 0u) {
      // One strip, so the offset lives in the entry itself.
      if (page->bigtiff) {
        tiff_put_u64(page->entries[page->offsets_entry].inline_bytes,
            page->strip_offsets[0], be);
      }
      else {
        tiff_put_u32(page->entries[page->offsets_entry].inline_bytes,
            (uint32_t)page->strip_offsets[0], be);
      }
    }
  }

  // Each page's next pointer: the page after it in the chain, levels skipped.
  if (r == GIMG_OK) {
    uint64_t following = 0u;
    for (size_t i = pages; i-- > 0u;) {
      if (!plan[i].is_level) {
        plan[i].next_at = following;
        following = (uint64_t)directory_at[i];
      }
    }
  }

  // ---- Write it front to back ------------------------------------------
  size_t total = 0;
  if (r == GIMG_OK) {
    unsigned char header[16];
    const size_t header_len = bigtiff ? 16u : 8u;
    header[0] = be ? 'M' : 'I';
    header[1] = header[0];
    if (bigtiff) {
      tiff_put_u16(header + 2, 43u, be);
      tiff_put_u16(header + 4, 8u, be);
      tiff_put_u16(header + 6, 0u, be);
      tiff_put_u64(header + 8, (uint64_t)directory_at[0], be);
    }
    else {
      tiff_put_u16(header + 2, 42u, be);
      tiff_put_u32(header + 4, (uint32_t)directory_at[0], be);
    }
    r = tiff_write(stream, header, header_len, &total);
  }
  const unsigned char pad = 0u;
  for (size_t i = 0; i < pages && r == GIMG_OK; i++) {
    tiff_page_t * page = &plan[i];
    for (size_t s = 0; s < page->strip_count && r == GIMG_OK; s++) {
      r = tiff_write(stream, page->strips[s], page->strip_sizes[s], &total);
      if (r == GIMG_OK && (page->strip_sizes[s] & 1u)) {
        r = tiff_write(stream, &pad, 1u, &total);
      }
    }
  }
  for (size_t i = 0; i < pages && r == GIMG_OK; i++) {
    tiff_page_t * page = &plan[i];
    unsigned char count[8];
    const size_t count_len = page->bigtiff ? 8u : 2u;
    if (page->bigtiff) {
      tiff_put_u64(count, (uint64_t)page->entry_count, be);
    }
    else {
      tiff_put_u16(count, (uint16_t)page->entry_count, be);
    }
    r = tiff_write(stream, count, count_len, &total);
    // Entries are written in tag order, which TIFF 6.0 section 2 requires
    // and which tiff_build_entries already produces by construction.
    uint64_t pool_cursor = page->pool_at;
    const size_t inline_max = page->bigtiff ? 8u : 4u;
    const size_t entry_len = page->bigtiff ? 20u : 12u;
    for (size_t e = 0; e < page->entry_count && r == GIMG_OK; e++) {
      unsigned char raw[20];
      memset(raw, 0, sizeof(raw));
      tiff_put_u16(raw, page->entries[e].tag, be);
      tiff_put_u16(raw + 2, page->entries[e].type, be);
      if (page->bigtiff) {
        tiff_put_u64(raw + 4, page->entries[e].count, be);
      }
      else {
        tiff_put_u32(raw + 4, page->entries[e].count, be);
      }
      const size_t value_at = page->bigtiff ? 12u : 8u;
      if (page->entries[e].value_size <= inline_max) {
        memcpy(raw + value_at, page->entries[e].inline_bytes, inline_max);
      }
      else {
        if (page->bigtiff) {
          tiff_put_u64(raw + value_at, pool_cursor, be);
        }
        else {
          tiff_put_u32(raw + value_at, (uint32_t)pool_cursor, be);
        }
        pool_cursor += page->entries[e].value_size;
        if (page->entries[e].value_size & 1u) {
          pool_cursor += 1u; // The pad byte tiff_add_entry reserved.
        }
      }
      r = tiff_write(stream, raw, entry_len, &total);
    }
    if (r == GIMG_OK) {
      // The main chain runs through the pages only. A level's own next
      // pointer is zero: a SubIFD's chain is the list its page's tag holds,
      // and a reader that followed a level's next pointer into the following
      // page would read that page twice.
      unsigned char next[8];
      const uint64_t nxt = page->is_level ? 0u : page->next_at;
      if (page->bigtiff) {
        tiff_put_u64(next, nxt, be);
      }
      else {
        tiff_put_u32(next, (uint32_t)nxt, be);
      }
      r = tiff_write(stream, next, page->bigtiff ? 8u : 4u, &total);
    }
    if (r == GIMG_OK && page->pool_size > 0u) {
      r = tiff_write(stream, page->pool, page->pool_size, &total);
    }
  }

  for (size_t i = 0; i < pages; i++) {
    tiff_free_page(alloc, &plan[i]);
  }
  gimg_free(alloc, plan);
  if (many && directory_at) {
    gimg_free(alloc, directory_at);
  }
  report->bytes_written = total;
  return r;
}
