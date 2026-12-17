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
 * Internal types for the TIFF codec (TIFF 6.0).
 *
 * The whole file is held in memory while a document is open.  TIFF addresses
 * everything - every tag value too large for four bytes, every strip, every
 * tile, every further IFD - by absolute file offset, and those offsets may
 * point backwards.  A reader that seeks per value would seek thousands of
 * times for a file it could have read once, and could not work at all on a
 * source that cannot seek, which is why the loader refuses one.
 */

#ifndef GHOTI_IO_GIMG_SRC_CODEC_TIFF_TIFF_INTERNAL_H
#define GHOTI_IO_GIMG_SRC_CODEC_TIFF_TIFF_INTERNAL_H

#include <ghoti.io/image/macros.h>

#include <ghoti.io/image/allocator.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/stream.h>
#include <stdbool.h>
#include <stdint.h>

/** Length of every TIFF header magic: order, then version. */
#define GIMG_TIFF_SIGNATURE_LEN 4

/** "II" then 42: little-endian classic TIFF (6.0 section 2). */
extern const unsigned char gimg_tiff_magic_le[GIMG_TIFF_SIGNATURE_LEN];
/** "MM" then 42: big-endian classic TIFF. */
extern const unsigned char gimg_tiff_magic_be[GIMG_TIFF_SIGNATURE_LEN];
/** "II" then 43: little-endian BigTIFF. */
extern const unsigned char gimg_tiff_magic_le_big[GIMG_TIFF_SIGNATURE_LEN];
/** "MM" then 43: big-endian BigTIFF. */
extern const unsigned char gimg_tiff_magic_be_big[GIMG_TIFF_SIGNATURE_LEN];

/** @name TIFF 6.0 field types (section 2, "Types") @{ */
#define GIMG_TIFF_TYPE_BYTE 1
#define GIMG_TIFF_TYPE_ASCII 2
#define GIMG_TIFF_TYPE_SHORT 3
#define GIMG_TIFF_TYPE_LONG 4
#define GIMG_TIFF_TYPE_RATIONAL 5
#define GIMG_TIFF_TYPE_SBYTE 6
#define GIMG_TIFF_TYPE_UNDEFINED 7
#define GIMG_TIFF_TYPE_SSHORT 8
#define GIMG_TIFF_TYPE_SLONG 9
#define GIMG_TIFF_TYPE_SRATIONAL 10
#define GIMG_TIFF_TYPE_FLOAT 11
#define GIMG_TIFF_TYPE_DOUBLE 12
#define GIMG_TIFF_TYPE_IFD 13 ///< Technical Note 1: the type of a SubIFDs offset.
/** 64-bit types. BigTIFF stores offsets in these; classic TIFF does not. */
#define GIMG_TIFF_TYPE_LONG8 16
#define GIMG_TIFF_TYPE_SLONG8 17
#define GIMG_TIFF_TYPE_IFD8 18
#define GIMG_TIFF_TYPE_MAX 18
/** @} */

/** @name The baseline tags this codec reads (TIFF 6.0 sections 8 and 15) @{ */
#define GIMG_TIFF_TAG_NEW_SUBFILE_TYPE 254
#define GIMG_TIFF_TAG_IMAGE_WIDTH 256
#define GIMG_TIFF_TAG_IMAGE_LENGTH 257
#define GIMG_TIFF_TAG_BITS_PER_SAMPLE 258
#define GIMG_TIFF_TAG_COMPRESSION 259
#define GIMG_TIFF_TAG_PHOTOMETRIC 262
#define GIMG_TIFF_TAG_STRIP_OFFSETS 273
#define GIMG_TIFF_TAG_SAMPLES_PER_PIXEL 277
#define GIMG_TIFF_TAG_ROWS_PER_STRIP 278
#define GIMG_TIFF_TAG_STRIP_BYTE_COUNTS 279
#define GIMG_TIFF_TAG_X_RESOLUTION 282
#define GIMG_TIFF_TAG_Y_RESOLUTION 283
#define GIMG_TIFF_TAG_PLANAR_CONFIG 284
#define GIMG_TIFF_TAG_FILL_ORDER 266
#define GIMG_TIFF_TAG_T4_OPTIONS 292
#define GIMG_TIFF_TAG_T6_OPTIONS 293
#define GIMG_TIFF_TAG_PREDICTOR 317
#define GIMG_TIFF_TAG_IMAGE_DESCRIPTION 270
#define GIMG_TIFF_TAG_DOCUMENT_NAME 269
#define GIMG_TIFF_TAG_MAKE 271
#define GIMG_TIFF_TAG_MODEL 272
#define GIMG_TIFF_TAG_PAGE_NAME 285
#define GIMG_TIFF_TAG_SOFTWARE 305
#define GIMG_TIFF_TAG_DATE_TIME 306
#define GIMG_TIFF_TAG_ARTIST 315
#define GIMG_TIFF_TAG_HOST_COMPUTER 316
#define GIMG_TIFF_TAG_COPYRIGHT 33432
#define GIMG_TIFF_TAG_ORIENTATION 274
/**
 * The informational ASCII tags, in the order `gimg_tiff_ifd_t.info` stores
 * them. The reader and the writer both walk this array, so a tag lives here
 * or it is not kept.
 */
#define GIMG_TIFF_INFO_COUNT 9u
extern const uint16_t gimg_tiff_info_tags[GIMG_TIFF_INFO_COUNT];
#define GIMG_TIFF_TAG_XMP 700
#define GIMG_TIFF_TAG_TRANSFER_FUNCTION 301
/** TIFF 6.0 section 20: the TransferFunction a page without one has, "the
 * NTSC standard gamma value of 2.2" (the decoding exponent). */
#define GIMG_TIFF_DEFAULT_GAMMA 2.2
#define GIMG_TIFF_TAG_WHITE_POINT 318
#define GIMG_TIFF_TAG_PRIMARY_CHROMATICITIES 319
#define GIMG_TIFF_TAG_ICC_PROFILE 34675
#define GIMG_TIFF_TAG_SUB_IFDS 330
#define GIMG_TIFF_TAG_JPEG_TABLES 347
/** @name The 1992 JPEG tags, which compression 6 uses and 7 does not @{ */
#define GIMG_TIFF_TAG_JPEG_PROC 512
#define GIMG_TIFF_TAG_JPEG_INTERCHANGE_FORMAT 513
#define GIMG_TIFF_TAG_JPEG_INTERCHANGE_LENGTH 514
#define GIMG_TIFF_TAG_JPEG_RESTART_INTERVAL 515
#define GIMG_TIFF_TAG_JPEG_Q_TABLES 519
#define GIMG_TIFF_TAG_JPEG_DC_TABLES 520
#define GIMG_TIFF_TAG_JPEG_AC_TABLES 521
/** @} */

/** How many per-component table pointers the 1992 tags may name. A frame
 * this codec reads has at most four components, and T.81 B.2.4.1 allows four
 * tables of each class in any case. */
#define GIMG_TIFF_JPEG_MAX_TABLES 4u
#define GIMG_TIFF_TAG_YCBCR_COEFFICIENTS 529
#define GIMG_TIFF_TAG_YCBCR_SUBSAMPLING 530
#define GIMG_TIFF_TAG_REFERENCE_BLACK_WHITE 532
#define GIMG_TIFF_TAG_RESOLUTION_UNIT 296
#define GIMG_TIFF_TAG_COLOR_MAP 320
#define GIMG_TIFF_TAG_TILE_WIDTH 322
#define GIMG_TIFF_TAG_TILE_LENGTH 323
#define GIMG_TIFF_TAG_TILE_OFFSETS 324
#define GIMG_TIFF_TAG_TILE_BYTE_COUNTS 325
#define GIMG_TIFF_TAG_EXTRA_SAMPLES 338
/** @name Separated images (TIFF 6.0 section 16) @{ */
#define GIMG_TIFF_TAG_INK_SET 332
#define GIMG_TIFF_TAG_INK_NAMES 333
#define GIMG_TIFF_TAG_NUMBER_OF_INKS 334
#define GIMG_TIFF_TAG_DOT_RANGE 336
/** InkSet 1: the inks are cyan, magenta, yellow and black, in that order. */
#define GIMG_TIFF_INK_SET_CMYK 1
/** InkSet 2: the inks are something else, which InkNames describes. */
#define GIMG_TIFF_INK_SET_NOT_CMYK 2
/** The most inks a separated page may have here: a raster's channel count is
 * eight bits, so a page of more inks has no raster to decode into. */
#define GIMG_TIFF_MAX_INKS 255u
/** @} */
#define GIMG_TIFF_TAG_SAMPLE_FORMAT 339
/** StoNits: cd/m^2 per unit of LogLuv Y (Larson, SGI LogLuv TIFF). */
#define GIMG_TIFF_TAG_STONITS 37439
/** @} */

/** @name Compression values (TIFF 6.0 section 8) @{ */
#define GIMG_TIFF_COMPRESSION_NONE 1
#define GIMG_TIFF_COMPRESSION_CCITT_RLE 2
#define GIMG_TIFF_COMPRESSION_CCITT_T4 3
#define GIMG_TIFF_COMPRESSION_CCITT_T6 4
#define GIMG_TIFF_COMPRESSION_LZW 5
#define GIMG_TIFF_COMPRESSION_JPEG_OLD 6
#define GIMG_TIFF_COMPRESSION_JPEG 7
#define GIMG_TIFF_COMPRESSION_DEFLATE 8
#define GIMG_TIFF_COMPRESSION_PACKBITS 32773
#define GIMG_TIFF_COMPRESSION_THUNDERSCAN 32809
/** Deflate again, under the number that predates Adobe's registration. */
#define GIMG_TIFF_COMPRESSION_DEFLATE_OLD 32946
/** SGI LogLuv: LogL16 or LogLuv32 samples, run-length coded byte plane by
 * byte plane, one row at a time. */
#define GIMG_TIFF_COMPRESSION_SGILOG 34676
/** SGI LogLuv24: three bytes a pixel, most significant first, uncoded. */
#define GIMG_TIFF_COMPRESSION_SGILOG24 34677
/** @} */

/** @name PhotometricInterpretation (TIFF 6.0 section 8) @{ */
#define GIMG_TIFF_PHOTOMETRIC_WHITE_IS_ZERO 0
#define GIMG_TIFF_PHOTOMETRIC_BLACK_IS_ZERO 1
#define GIMG_TIFF_PHOTOMETRIC_RGB 2
#define GIMG_TIFF_PHOTOMETRIC_PALETTE 3
#define GIMG_TIFF_PHOTOMETRIC_TRANSPARENCY_MASK 4
#define GIMG_TIFF_PHOTOMETRIC_CMYK 5
#define GIMG_TIFF_PHOTOMETRIC_YCBCR 6
/**
 * CIE L\*a\*b\*, TIFF 6.0 section 23. Eight-bit a\* and b\* are signed;
 * sixteen-bit ones are 256 times the 1976 values.
 */
#define GIMG_TIFF_PHOTOMETRIC_CIELAB 8
/**
 * The same L\*a\*b\* with the ICC bias: 128 at eight bits, 32768 at sixteen,
 * and sixteen-bit L\* reaches 100 at 65280. Adobe's TIFF technical note.
 */
#define GIMG_TIFF_PHOTOMETRIC_ICCLAB 9
/** SGI LogL: log luminance, one sample; only inside compression 34676. */
#define GIMG_TIFF_PHOTOMETRIC_LOGL 32844
/** SGI LogLuv: log luminance and u'v'; only inside 34676 or 34677. */
#define GIMG_TIFF_PHOTOMETRIC_LOGLUV 32845
/** @} */

/** ExtraSamples (TIFF 6.0 section 18): what a fourth or later sample means. */
#define GIMG_TIFF_EXTRA_UNSPECIFIED 0
#define GIMG_TIFF_EXTRA_ASSOCIATED_ALPHA 1
#define GIMG_TIFF_EXTRA_UNASSOCIATED_ALPHA 2

/**
 * How many IFDs one file may chain.
 *
 * The chain is refused if it does not move forward, which already makes a
 * cycle impossible, but a file can still name a great many tiny IFDs; this
 * bounds the work and the allocation that follows from one header.  Real
 * multi-page documents are far under it.
 */
#define GIMG_TIFF_MAX_IFDS 4096u

/** The smallest tile area, in pixels, that is allowed whatever the pixel
 * limit says: 1024 x 1024. */
#define GIMG_TIFF_MIN_TILE_ALLOWANCE ((size_t)1u << 20)

/**
 * The most a document may keep of what its directories carry (metadata, block
 * tables, colour maps).  Each directory is held to max_metadata_size per
 * item, and a file can point thousands of directories at the same bytes, so
 * the total needs a bound of its own.
 */
#define GIMG_TIFF_MAX_RETAINED ((size_t)256u << 20)

/**
 * How many entries one IFD may hold: one per tag number.
 *
 * Classic TIFF stores the count in 16 bits, so it cannot pass 65,535 there.
 * BigTIFF stores it in 64, and a directory may hold every one of the 65,536
 * tag numbers once; a directory with more entries than that repeats a tag,
 * and is refused rather than read entry by entry, because each repeat would
 * add a diagnostic and the file could name billions of them.
 */
#define GIMG_TIFF_MAX_ENTRIES 65536u

/** One image file directory, normalized: every default resolved, every array
 * copied out of the file. */
typedef struct {
  uint32_t width;
  uint32_t height;
  uint16_t bits_per_sample; ///< Uniform across samples; a file that varies
                            ///< them is refused.
  uint16_t samples_per_pixel;
  uint16_t photometric;
  uint16_t compression;
  uint16_t planar_config;
  uint16_t sample_format;
  uint16_t resolution_unit;
  uint16_t extra_samples; ///< First ExtraSamples value; meaningful only when
                          ///< has_extra_samples.
  /** How many values ExtraSamples has, which is how many of the samples are
   * not colour (or ink) samples. Saturated at 65,535, the most samples a
   * pixel can have. */
  uint16_t extra_sample_count;
  /** 1 = none, 2 = horizontal differencing (section 14). The support check
   * sets it to 1 under a compression that applies no predictor
   * (gimg_tiff_predictor_applies), where the field has no effect, so
   * nothing after the load reads a Predictor that means nothing. */
  uint16_t predictor;
  size_t predictor_at; ///< Where the Predictor entry is; 0 when absent.
  /** Why the Predictor entry could not be read (a type this codec cannot
   * size, values outside the file, or a value wider than 16 bits), or NULL.
   * The directory reader does not refuse it on the spot: whether its value
   * decides anything depends on the compression, which an unsorted
   * directory may name later. The support check refuses the page with this
   * sentence where a Predictor applies, and warns and ignores it where none
   * does. */
  const char * predictor_damage;
  size_t predictor_damage_at;    ///< The offset that refusal names.
  size_t predictor_damage_entry; ///< Where the damaged entry is.
  /** FillOrder (266): 1 = most significant bit of a byte first, 2 = least.
   * Only the CCITT decoder reads it; every other compression here is defined
   * on whole bytes, where the question does not arise. */
  uint16_t fill_order;
  uint32_t t4_options; ///< Tag 292. Bit 0 selects two-dimensional coding.
  uint32_t t6_options; ///< Tag 293. Bit 1 allows uncompressed mode.
  bool has_extra_samples;
  bool tiled; ///< True when TileWidth and TileLength are present.
  /** The file's byte order, copied here so a row converter that reads 16-bit
   * samples does not need the document state to find it. */
  bool file_big_endian;
  uint32_t rows_per_strip;
  uint32_t tile_width;
  uint32_t tile_height;
  /** Where each strip or tile begins, and how long it is.  One array pair for
   * both cases: a strip is a tile as wide as the image. */
  uint64_t * block_offsets;
  uint64_t * block_byte_counts;
  size_t block_count;
  /** ColorMap, as the file stores it: all reds, then all greens, then all
   * blues, each 16-bit (TIFF 6.0 section 8). */
  uint16_t * color_map;
  size_t color_map_count;
  /** True when every entry is below 256 and the map is therefore read as
   * eight-bit values stored in a sixteen-bit field. See tiff_load.c. */
  bool color_map_is_8bit;
  /** Blocks per plane. Equal to block_count unless PlanarConfiguration is 2,
   * where the file holds one set of strips or tiles per sample. */
  size_t blocks_per_plane;
  /** The ICC profile the file carried (tag 34675), owned here. A TIFF is the
   * format professional colour work is stored in, so this is not optional
   * furniture: a file whose profile was dropped is a file whose colours mean
   * something else. */
  unsigned char * icc;
  size_t icc_size;
  /** WhitePoint (318) and PrimaryChromaticities (319), as CIE 1931 x,y.
   *
   * TIFF 6.0 states both as RATIONALs, so they are exact and need no table;
   * gcol_gamut_identify() puts a name to the result if it has one.  A file
   * may carry either alone, so the two flags are separate: a white point
   * with no primaries is not a gamut and is kept only so that a reader is
   * told what the file said.
   *
   * TransferFunction (301) is a sampled lookup table of 2^BitsPerSample
   * entries: named when every entry is within one of a named curve's or a
   * power curve's own table (tiff_transfer.c), and otherwise carried as the
   * table it is. */
  GCOL_Chromaticity white_point;
  GCOL_Chromaticity primaries[3];
  bool has_white_point;
  bool has_primaries;
  /** Where the WhitePoint, PrimaryChromaticities and ICC profile entries
   * are, for the warning that leaves an unusable one out; 0 when absent. */
  size_t white_point_at;
  size_t primaries_at;
  size_t icc_at;
  /** TransferFunction (301): the transfer and what it needs (its gamma, its
   * tables, per channel when they differ, its reference conventions), in an
   * otherwise default description.  A sampled curve points into
   * @a transfer_tables. */
  GCOL_Color_Info transfer;
  bool has_transfer;
  /** The stored tables, owned; NULL when the curve was named. */
  uint16_t * transfer_tables;
  size_t transfer_tables_count; ///< Entries in @a transfer_tables.
  /** Whether the directory has a TransferFunction entry at all, read or
   * not: section 20's default (gamma 2.2) is for a page without one, and a
   * table that is there but cannot be used is reported, not replaced by it. */
  bool transfer_present;
  /** JPEGTables (347), owned: the table-specification stream every strip of
   * a compression-7 file is read with. See tiff_jpeg.c. */
  unsigned char * jpeg_tables;
  size_t jpeg_tables_size;
  /** The 1992 JPEG tags. Only compression 6 uses them, and it is the whole
   * reason tiff_ojpeg.c exists: where compression 7 stores a table stream a
   * JPEG decoder can read as it stands, this stores the tables as bare
   * arrays at file offsets, with no frame header anywhere. */
  uint32_t jpeg_proc;
  uint64_t jpeg_interchange_offset;
  uint64_t jpeg_interchange_size;
  uint32_t jpeg_restart_interval;
  uint64_t jpeg_q_tables[GIMG_TIFF_JPEG_MAX_TABLES];
  uint64_t jpeg_dc_tables[GIMG_TIFF_JPEG_MAX_TABLES];
  uint64_t jpeg_ac_tables[GIMG_TIFF_JPEG_MAX_TABLES];
  uint8_t jpeg_q_count;
  uint8_t jpeg_dc_count;
  uint8_t jpeg_ac_count;
  /** ImageDescription (270), NUL-terminated and owned, or NULL. */
  char * description;
  /**
   * DocumentName, Make, Model, PageName, Software, DateTime, Artist,
   * HostComputer, Copyright. Each is owned, or NULL. Copyright may hold two
   * notices separated by a NUL (TIFF 6.0 section 8), so the length is
   * `info_size` and not strlen. The order is `gimg_tiff_info_tags`.
   */
  char * info[GIMG_TIFF_INFO_COUNT];
  size_t info_size[GIMG_TIFF_INFO_COUNT];
  uint16_t orientation;   ///< Tag 274; 0 when the file did not say.
  /** NewSubfileType (254). Bit 0 set means this directory is a
   * reduced-resolution version of another image in the file. */
  uint32_t subfile_type;
  /** What this directory is, as the document model spells it, and which
   * item it is a version of. A page is GIMG_ITEM_IMAGE of itself; a pyramid
   * level is GIMG_ITEM_LEVEL of the full-size picture it belongs to. */
  int role;
  size_t role_subject;
  uint64_t * sub_ifds;    ///< Tag 330: offsets of this page's sub-directories.
  size_t sub_ifd_count;
  /** YCbCr (section 21). The coefficients default to CCIR 601-1's
   * 0.299/0.587/0.114, the subsampling to 2x2, and ReferenceBlackWhite to
   * the range that makes the conversion the ordinary JPEG one. */
  double luma_red, luma_green, luma_blue;
  uint16_t ycbcr_h, ycbcr_v;
  double reference_black_white[6];
  /** XMP (700), owned, kept only so a round trip does not lose it. */
  unsigned char * xmp;
  size_t xmp_size;
  uint32_t x_res_num, x_res_den;
  uint32_t y_res_num, y_res_den;
  bool has_x_res, has_y_res;
  /** StoNits (37439): cd/m^2 for a LogLuv Y of 1.  Kept only when it is a
   * positive finite DOUBLE; otherwise the file has not said. */
  double stonits;
  bool has_stonits;
  /**
   * Separated images (TIFF 6.0 section 16), as the file stated them and then
   * as the support check resolved them.  Read on every directory and used only
   * on a separated one (PhotometricInterpretation 5); see tiff_load.c.
   *
   * InkSet and NumberOfInks keep what the file said, with the flags saying
   * whether it said anything.  @a inks_not_cmyk is the decision the support
   * check made from them: the page decodes to a GIMG_CHANNEL_UNKNOWN raster of
   * SamplesPerPixel channels rather than to CMYK.
   */
  uint16_t ink_set;
  uint16_t number_of_inks;
  bool has_ink_set;
  bool has_number_of_inks;
  bool inks_not_cmyk;
  /** InkNames (333), owned, NUL-terminated strings one after another, or
   * NULL.  The support check drops it when it does not name every ink. */
  char * ink_names;
  size_t ink_names_size;
  /**
   * DotRange (336). As read, the 2 or 2 x SamplesPerPixel values the file
   * stored; after the support check of a separated page, either NULL (the
   * default, 0 and full scale, or a malformed tag that was ignored) or one
   * pair per ink, the sample value of the 0% dot and then of the 100% dot.
   */
  uint32_t * dot_range;
  size_t dot_range_count;
  /** Where each of the four entries is in the file, for the warnings the
   * support check gives about them; 0 when the entry is absent. */
  size_t ink_set_at;
  size_t ink_names_at;
  size_t number_of_inks_at;
  size_t dot_range_at;
  /** Where this directory was read from, so that a second reference to the
   * same offset is recognised. */
  uint64_t at;
} gimg_tiff_ifd_t;

/**
 * One sample out of a packed row.
 *
 * Two layouts, and which one applies is decided by the depth alone.
 *
 * A depth that is a whole number of bytes is stored as those bytes in the
 * file's own order, so sixteen, twenty-four and thirty-two bits are read
 * here and not bit by bit. Anything else is packed **most significant bit
 * first, continuously**: TIFF 6.0 leaves no padding between samples and pads
 * only the row, so a twelve-bit sample straddles a byte boundary every other
 * time and a ten-bit one four times in five.
 *
 * The byte order applies to the first layout and not to the second, which is
 * the part worth stating: a bit-packed row is a bit stream and has no
 * multi-byte words for an order to apply to.
 */
static inline uint32_t gimg_tiff_sample(const unsigned char * row,
    size_t index, unsigned bits, bool big_endian) {
  switch (bits) {
  case 8u:
    return row[index];
  case 16u: {
    const unsigned char * p = row + (index * 2u);
    return big_endian ? (((uint32_t)p[0] << 8) | p[1])
                      : (((uint32_t)p[1] << 8) | p[0]);
  }
  case 24u: {
    const unsigned char * p = row + (index * 3u);
    return big_endian
        ? (((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2])
        : (((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | p[0]);
  }
  case 32u: {
    const unsigned char * p = row + (index * 4u);
    return big_endian ? (((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
                            ((uint32_t)p[2] << 8) | p[3])
                      : (((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) |
                            ((uint32_t)p[1] << 8) | p[0]);
  }
  default: {
    // The general bit-packed case. It reads a byte at a time rather than
    // loading a word and shifting, because a sample at the end of a row can
    // start in the row's last byte and a word load would read past it.
    size_t bit = index * bits;
    uint32_t v = 0;
    for (unsigned left = bits; left > 0u;) {
      const unsigned in_byte = 8u - (unsigned)(bit & 7u);
      const unsigned take = left < in_byte ? left : in_byte;
      const unsigned shift = in_byte - take;
      const uint32_t mask = (uint32_t)((1u << take) - 1u);
      v = (v << take) | ((row[bit >> 3] >> shift) & mask);
      bit += take;
      left -= take;
    }
    return v;
  }
  }
}

/**
 * Bytes one stored row of @p pixels pixels takes, @p samples samples of
 * @p bits bits each, rounded up to a whole byte (TIFF 6.0 section 3 pads
 * every row to a byte boundary).
 *
 * At 64 bits whatever the host, which is what makes it exact: the factors are
 * at most 2^32 - 1 pixels, 65,535 samples and 65,535 bits, whose product with
 * the rounding term added is below 2^64.  The loader refuses a directory whose
 * block does not fit in a size_t (tiff_load.c), so after a load succeeds a row
 * of it computed here may be narrowed.
 */
static inline uint64_t gimg_tiff_row_bytes64(
    uint64_t pixels, uint64_t samples, uint64_t bits) {
  return ((pixels * samples * bits) + 7u) / 8u;
}

/** Document-private state: the file, and one entry per IFD. */
typedef struct {
  const GIMG_Allocator * allocator;
  bool big_endian;
  /** Version 43: 8-byte offsets, 20-byte entries, a value inline in eight bytes. */
  bool bigtiff;
  unsigned char * file; ///< The whole file, owned.
  size_t file_size;
  gimg_tiff_ifd_t * ifds;
  size_t ifd_count;
  size_t retained; ///< Bytes the directories read so far hold.
  /** GIMG_Load_Options.tiff_narrowing as the load was given it, for the
   * decodes that come after. */
  uint8_t narrowing;
} gimg_tiff_doc_state_t;

/** Read the header and say which byte order it declares.
 *
 * @param out_bigtiff Set when the magic is version 43. The offset-size field
 *   is not checked here; the loader refuses one that is not 8.
 * @return GIMG_OK with the two outs set, GIMG_ERR_FORMAT if the bytes are not
 *   a TIFF header. */
GIMG_NODISCARD GIMG_Result gimg_tiff_read_header(const unsigned char * bytes, size_t size,
    bool * out_big_endian, bool * out_bigtiff);

GIMG_NODISCARD GIMG_Result gimg_tiff_load(GIMG_Codec * codec, GIMG_Stream * stream,
    const GIMG_Load_Options * options, GIMG_Diagnostics * diagnostics,
    GIMG_Doc ** out_doc);

/** Whether a block held everything its geometry says it does. */
typedef enum {
  GIMG_TIFF_BLOCK_WHOLE = 0, ///< Every byte the geometry asks for.
  /** It ran out (or its method failed) before the end: what arrived is
   * kept and the rest of the block stays zero. */
  GIMG_TIFF_BLOCK_SHORT,
  /** No stored bytes at all - the GIS "sparse" convention, offset 0 and
   * count 0 for a block left empty: the whole block stays zero. */
  GIMG_TIFF_BLOCK_SPARSE
} gimg_tiff_block_state_t;

/**
 * Hand back one block's bytes, decompressed if they were compressed.
 *
 * @param want How many bytes the block's geometry says it holds.
 * @param out_owned Set when the caller must free what came back; a stored
 *   block points straight into the file and owns nothing.
 * @param out_state Whether the block was whole, short or sparse; the caller
 *   reports the last two as recoveries.
 */
GIMG_NODISCARD GIMG_Result gimg_tiff_block_bytes(const gimg_tiff_doc_state_t * st,
    const gimg_tiff_ifd_t * ifd, size_t block, size_t want,
    const unsigned char ** out_bytes, size_t * out_size, bool * out_owned,
    gimg_tiff_block_state_t * out_state);

/** Undo horizontal differencing over one decompressed block, in place. */
void gimg_tiff_undo_block_predictor(const gimg_tiff_ifd_t * ifd,
    unsigned char * data, size_t size, size_t row_bytes, size_t channels);

/**
 * Expand one CCITT Group 3 or Group 4 block into packed one-bit rows.
 *
 * @param out_size The block's uncompressed size, which also says how many
 *   rows it holds. A short or damaged block fills what it can.
 * @param out_rows How many rows decoded completely.
 * @return GIMG_OK when at least one row decoded, GIMG_ERR_CORRUPT when none
 *   did.
 */
GIMG_NODISCARD GIMG_Result gimg_tiff_fax_decode(const GIMG_Allocator * allocator,
    const gimg_tiff_ifd_t * ifd, const unsigned char * src, size_t src_size,
    unsigned char * out, size_t out_size, size_t * out_rows);

/**
 * Decode one strip or tile of a compression-7 (or 6) file, through this
 * library's own JPEG codec. In tiff_jpeg.c.
 *
 * @p options are the page decode's: their limits, strict setting, diagnostics,
 * chroma upsampling and zero-fill reach the JPEG decode.  What the strip's
 * JPEG load and decode recover from is reported as of page @p page, with
 * offsets in the TIFF file (a strip assembled from compression 6 tags has no
 * single place in the file, and its diagnostics carry the strip's offset).
 */
GIMG_NODISCARD GIMG_Result gimg_tiff_jpeg_block(const gimg_tiff_doc_state_t * st,
    const gimg_tiff_ifd_t * ifd, size_t block,
    const GIMG_Decode_Options * options, uint32_t page,
    GIMG_Raster ** out_raster);

/** Whether a compression-6 page's JPEGInterchangeFormat names a datastream
 * inside the file, which is then read instead of the strips. */
static inline bool gimg_tiff_ojpeg_interchange_usable(
    const gimg_tiff_doc_state_t * st, const gimg_tiff_ifd_t * ifd) {
  return ifd->jpeg_interchange_size >= 4u &&
      ifd->jpeg_interchange_offset <= st->file_size &&
      ifd->jpeg_interchange_size <=
      st->file_size - ifd->jpeg_interchange_offset;
}

/**
 * Build a complete JPEG datastream for one block of a compression-6 file.
 *
 * @param rows How many image rows the block covers, which is what its frame
 *   header must declare.
 * @param out_stream Owned by the caller, freed with the allocator.
 * @return GIMG_OK, or GIMG_ERR_UNSUPPORTED for a file whose 1992 tags do not
 *   describe a frame this can assemble.
 */
/**
 * Copy a compression-6 interchange stream, correcting the scan header the
 * 1992 spelling left meaningless. In tiff_ojpeg.c.
 */
GIMG_NODISCARD GIMG_Result gimg_tiff_ojpeg_fix_interchange(const gimg_tiff_doc_state_t * st,
    const unsigned char * bytes, size_t size, unsigned char ** out_stream,
    size_t * out_size);

GIMG_NODISCARD GIMG_Result gimg_tiff_ojpeg_assemble(const gimg_tiff_doc_state_t * st,
    const gimg_tiff_ifd_t * ifd, size_t block, uint32_t rows,
    unsigned char ** out_stream, size_t * out_size);

/**
 * Expand one ThunderScan block into packed four-bit rows. In tiff_thunder.c.
 */
GIMG_NODISCARD GIMG_Result gimg_tiff_thunder_decode(const gimg_tiff_ifd_t * ifd,
    const unsigned char * src, size_t src_size, unsigned char * out,
    size_t out_size, size_t * out_rows);

/** Whether this codec can undo @p compression. */
bool gimg_tiff_compression_known(uint16_t compression);

/**
 * Whether a Predictor applies under @p compression: LZW (5) and Deflate (8
 * and 32946), and nothing else.
 *
 * TIFF 6.0 section 14 introduces the predictor for LZW ("Currently this
 * field is used only with LZW") and names no other compression. libtiff
 * 4.7.0, measured, undoes it under LZW and Deflate and ignores the tag under
 * every other compression this codec reads - none, PackBits, the three CCITT
 * codings, both JPEGs, ThunderScan and SGILog - whatever its value. This is
 * the one statement of that set: the loader ignores the tag outside it, as a
 * field with no effect there (it reports only an entry it could not read
 * and a value no specification defines),
 * the subsampled-YCbCr refusal follows from it, and the writer
 * refuses to write Predictor 2 beside any compression outside it.
 */
bool gimg_tiff_predictor_applies(uint16_t compression);

/** @name SGI LogLuv, in tiff_logluv.c @{ */

/** Whether @p ifd is LogL or LogLuv, by photometric or by compression. */
bool gimg_tiff_is_logluv(const gimg_tiff_ifd_t * ifd);

/**
 * Why a LogLuv directory cannot be read, or NULL if it can.  Replaces the
 * integer checks for such a directory: BitsPerSample and SampleFormat there
 * describe the buffer a writer handed libtiff, not what is stored.
 */
const char * gimg_tiff_logluv_refusal(
    const gimg_tiff_ifd_t * ifd, GIMG_Result * out_code);

/**
 * Expand up to @p rows rows of @p width pixels from one stored block into
 * codes - LogL16, LogLuv32 or LogLuv24, as the directory says.
 *
 * @return How many rows were complete.  A block that ends early keeps the
 *   rows before the one it ended in, as every other method here does.
 */
size_t gimg_tiff_logluv_rows(const gimg_tiff_ifd_t * ifd,
    const unsigned char * stored, size_t stored_size, size_t width,
    size_t rows, uint32_t * codes);

/**
 * Write @p pixels codes as float: Y for LogL; for LogLuv, linear RGB in the
 * primaries @p xyz_to_rgb maps to, and an alpha of 1.
 */
void gimg_tiff_logluv_to_float(const gimg_tiff_ifd_t * ifd,
    const uint32_t * codes, size_t pixels, const double xyz_to_rgb[9],
    float * out);

/** @} */

GIMG_NODISCARD GIMG_Result gimg_tiff_save(GIMG_Codec * codec, const GIMG_Doc * doc,
    GIMG_Stream * stream, const char * format_name,
    const GIMG_Save_Options * options, GIMG_Save_Report * report);

GIMG_NODISCARD GIMG_Result gimg_tiff_decode(GIMG_Codec * codec, const GIMG_Item * item,
    const GIMG_Decode_Options * options, GIMG_Raster ** out_raster);

void gimg_tiff_free_doc_state(GIMG_Codec * codec, void * codec_private);

/**
 * @p count YCbCr triples at @p ycbcr as RGBA8 at @p rgba (alpha 255), by
 * the conversion a TIFF page's YCbCr gets (TIFF 6.0 sections 20 and 21:
 * ReferenceBlackWhite's expansion, then the matrix @p luma's LumaRed,
 * LumaGreen and LumaBlue make). @p luma and @p reference_black_white are
 * the values a directory states, checked as the TIFF loader checks them
 * (each coefficient in (0, 1); each reference pair black >= 0, white above
 * it and at most 65535). An Exif thumbnail in TIFF 6.0 YCbCr form is read
 * through this, so the two agree.
 */
void gimg_tiff_ycbcr_to_rgba8(const double luma[3],
    const double reference_black_white[6], const unsigned char * ycbcr,
    size_t count, unsigned char * rgba);

/**
 * Whether a TransferFunction table states @p info's transfer: any curve with
 * a usable exponent whose linear light stays within 0 to 1.
 */
bool gimg_tiff_transfer_tabulable(const GCOL_Color_Info * info);

/** How many tables @p info's transfer takes: 3 when red, green and blue have
 * different curves, else 1. */
unsigned gimg_tiff_transfer_table_count(const GCOL_Color_Info * info);

/**
 * Channel @p channel's curve as a TransferFunction table (TIFF 6.0 section
 * 20): @p count entries, entry i the linear light of encoded value
 * i / (count - 1) as 0 to 65535, rounded to nearest.  A sampled curve of
 * exactly @p count entries is copied.
 */
void gimg_tiff_transfer_table(const GCOL_Color_Info * info, unsigned channel,
    uint16_t * table, size_t count);

/**
 * Name the curve a TransferFunction table holds: linear, sRGB, PQ, HLG or a
 * power curve whose own table is within one of every entry. Sets @p out's
 * transfer (and gamma_value, and the curve's reference conventions) and
 * returns true; otherwise leaves @p out alone and returns false.
 */
bool gimg_tiff_transfer_from_table(
    const uint16_t * table, size_t count, GCOL_Color_Info * out);

#endif // GHOTI_IO_GIMG_SRC_CODEC_TIFF_TIFF_INTERNAL_H
