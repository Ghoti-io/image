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
 * Internal Exif (eXIf / TIFF-IFD) parsing and re-serialization.
 */

#ifndef GHOTI_IO_GIMG_SRC_META_EXIF_INTERNAL_H
#define GHOTI_IO_GIMG_SRC_META_EXIF_INTERNAL_H

#include <ghoti.io/image/macros.h>

#include <ghoti.io/image/allocator.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/meta.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Usable from C++ (the unit tests reach these directly), as png_internal.h is.
#ifdef __cplusplus
extern "C" {
#endif

/** TIFF/Exif orientation tag (IFD0). Type SHORT (3), count 1. */
#define GIMG_EXIF_TAG_ORIENTATION UINT16_C(0x0112)
/** GPS IFD pointer tag (IFD0). Type LONG (4), count 1; value = offset to GPS
 * IFD. */
#define GIMG_EXIF_TAG_GPS_IFD UINT16_C(0x8825)
/** Exif sub-IFD pointer (IFD0). Type LONG, count 1. */
#define GIMG_EXIF_TAG_EXIF_IFD UINT16_C(0x8769)
/** Interoperability IFD pointer (Exif sub-IFD). Type LONG, count 1. */
#define GIMG_EXIF_TAG_INTEROP_IFD UINT16_C(0xA005)
/** ColorSpace, in the Exif IFD (Exif 2.32 4.6.6): 1 is sRGB and 0xFFFF
 * "uncalibrated"; no other value is defined. */
#define GIMG_EXIF_TAG_COLOR_SPACE UINT16_C(0xA001)
#define GIMG_EXIF_COLOR_SPACE_SRGB 1u
#define GIMG_EXIF_COLOR_SPACE_UNCALIBRATED 0xFFFFu

/** Compression (IFD1 thumbnail). Type SHORT; 1 = none, 6 = JPEG, 7 = TIFF
 * TechNote 2 JPEG. */
#define GIMG_EXIF_TAG_COMPRESSION UINT16_C(0x0103)
/** JPEG thumbnail offset (IFD1). Type LONG; offset from start of TIFF. */
#define GIMG_EXIF_TAG_JPEG_INTERCHANGE_FORMAT UINT16_C(0x0201)
/** JPEG thumbnail length (IFD1). Type LONG. */
#define GIMG_EXIF_TAG_JPEG_INTERCHANGE_FORMAT_LENGTH UINT16_C(0x0202)
/** Image width (IFD1 uncompressed). Type LONG or SHORT. */
#define GIMG_EXIF_TAG_IMAGE_WIDTH UINT16_C(0x0100)
/** Image length / height (IFD1 uncompressed). Type LONG or SHORT. */
#define GIMG_EXIF_TAG_IMAGE_LENGTH UINT16_C(0x0101)
/** Bits per sample (IFD1). Type SHORT; count = samples per pixel. */
#define GIMG_EXIF_TAG_BITS_PER_SAMPLE UINT16_C(0x0102)
/** Photometric interpretation (IFD1). Type SHORT; 0=WhiteIsZero, 1=BlackIsZero,
 * 2=RGB. */
#define GIMG_EXIF_TAG_PHOTOMETRIC_INTERPRETATION UINT16_C(0x0106)
/** Strip offsets (IFD1 uncompressed / Compress 7). Type LONG or SHORT array. */
#define GIMG_EXIF_TAG_STRIP_OFFSETS UINT16_C(0x0111)
/** Strip byte counts (IFD1 uncompressed / Compress 7). Type LONG or SHORT
 * array. */
#define GIMG_EXIF_TAG_STRIP_BYTE_COUNTS UINT16_C(0x0117)
/** JPEG tables (IFD1 Compression=7). Type UNDEFINED; optional. */
#define GIMG_EXIF_TAG_JPEG_TABLES UINT16_C(0x015B)
/** XResolution, YResolution (RATIONAL) and ResolutionUnit (SHORT), which
 * Exif 2.3 makes mandatory in IFD1. */
#define GIMG_EXIF_TAG_X_RESOLUTION UINT16_C(0x011A)
#define GIMG_EXIF_TAG_Y_RESOLUTION UINT16_C(0x011B)
#define GIMG_EXIF_TAG_RESOLUTION_UNIT UINT16_C(0x0128)
/** PlanarConfiguration: 1 chunky, 2 planar (TIFF 6.0 section 8). */
#define GIMG_EXIF_TAG_PLANAR_CONFIGURATION UINT16_C(0x011C)
/** SamplesPerPixel (IFD1 uncompressed). Exif 2.3's default is 3. */
#define GIMG_EXIF_TAG_SAMPLES_PER_PIXEL UINT16_C(0x0115)
/** RowsPerStrip (IFD1 uncompressed). Default: the whole image. */
#define GIMG_EXIF_TAG_ROWS_PER_STRIP UINT16_C(0x0116)
/** YCbCrCoefficients: 3 RATIONAL, LumaRed, LumaGreen, LumaBlue. */
#define GIMG_EXIF_TAG_YCBCR_COEFFICIENTS UINT16_C(0x0211)
/** YCbCrSubSampling: 2 SHORT, horizontal then vertical. */
#define GIMG_EXIF_TAG_YCBCR_SUBSAMPLING UINT16_C(0x0212)
/** YCbCrPositioning: 1 centered, 2 co-sited. */
#define GIMG_EXIF_TAG_YCBCR_POSITIONING UINT16_C(0x0213)
/** ReferenceBlackWhite: 6 RATIONAL. */
#define GIMG_EXIF_TAG_REFERENCE_BLACK_WHITE UINT16_C(0x0214)

/** TIFF type SHORT (16-bit). */
#define GIMG_EXIF_TYPE_SHORT 3
/** TIFF type LONG (32-bit). */
#define GIMG_EXIF_TYPE_LONG 4
/** TIFF type RATIONAL (two LONGs, numerator and denominator). */
#define GIMG_EXIF_TYPE_RATIONAL 5
/** TIFF type UNDEFINED (opaque bytes). */
#define GIMG_EXIF_TYPE_UNDEFINED 7

/**
 * Parse orientation from an Exif (eXIf) blob.
 * @param exif Exif blob (TIFF-like: II/MM, 42, IFD0 offset, ...).
 * @param size Size of exif.
 * @param out On success, set to orientation (1-8) or GIMG_ORIENTATION_UNKNOWN.
 * @return GIMG_OK if parsed (even when orientation missing/unknown),
 * GIMG_ERR_CORRUPT if not valid TIFF/Exif.
 */
GIMG_NODISCARD GIMG_Result gimg_exif_parse_orientation(
    const void * exif, size_t size, GIMG_Orientation * out);

/**
 * Produce a new Exif blob with GPS IFD and tag 0x8825 removed; rest preserved.
 * Caller must free *out with the same allocator.
 * @param allocator Allocator for output (NULL = default).
 * @param exif Input Exif blob.
 * @param size Input size.
 * @param out On success, set to new blob (allocated).
 * @param out_size On success, set to new blob size.
 * @return GIMG_OK or GIMG_ERR_CORRUPT / GIMG_ERR_OOM.
 */
GIMG_NODISCARD GIMG_Result gimg_exif_strip_gps(const GIMG_Allocator * allocator,
    const void * exif, size_t size, void ** out, size_t * out_size);

/**
 * Produce a normalized Exif blob (e.g. orientation set to 1, duplicate tags
 * removed). Caller must free *out with the same allocator.
 * @param allocator Allocator for output (NULL = default).
 * @param exif Input Exif blob.
 * @param size Input size.
 * @param out On success, set to new blob (allocated).
 * @param out_size On success, set to new blob size.
 * @return GIMG_OK or GIMG_ERR_CORRUPT / GIMG_ERR_OOM.
 */
GIMG_NODISCARD GIMG_Result gimg_exif_normalize(const GIMG_Allocator * allocator,
    const void * exif, size_t size, void ** out, size_t * out_size);

/**
 * The Exif a writer puts out for @p policy, from the blob the document holds.
 *
 * Decoding applies Exif orientation to the pixels, so pixels handed to a
 * writer are already upright and an Orientation tag that still says 6 makes
 * every viewer, and this library on reload, rotate them a second time.  So
 * whenever Exif is kept, its orientation goes out as 1:
 *
 * - STRIP_GPS: GPS removed, then upright.
 * - NORMALIZE_EXIF: upright.
 * - PRESERVE_ALL: upright if the blob parses; one that does not is written
 *   as it came, because that policy promises not to lose what it cannot read.
 * - Any other policy: untouched (*out stays NULL).
 *
 * STRIP_GPS and NORMALIZE_EXIF fail, as gimg_exif_strip_gps() and
 * gimg_exif_normalize() do, on a blob they cannot parse.
 *
 * @param out On success the new blob (caller frees with @p allocator), or
 *   NULL when the original is to be written as it is.
 */
GIMG_NODISCARD GIMG_Result gimg_exif_for_save(const GIMG_Allocator * allocator,
    GIMG_Meta_Policy policy, const void * exif, size_t size, void ** out,
    size_t * out_size);

/**
 * Get embedded JPEG thumbnail from Exif (IFD1) if present.
 * @param tiff TIFF blob (e.g. Exif APP1 payload after "Exif\\0\\0", so first
 *   byte is II/MM).
 * @param size Size of tiff.
 * @param out_data On success, set to pointer into tiff to JPEG bytes (caller
 *   must keep tiff valid while using).
 * @param out_size On success, set to JPEG byte count.
 * @return GIMG_OK if IFD1 has Compression=6 and valid 0x0201/0x0202;
 *   GIMG_ERR_CORRUPT if invalid; no thumbnail is not an error (caller checks
 *   out_size).
 */
GIMG_NODISCARD GIMG_Result gimg_exif_embedded_thumbnail_jpeg(
    const void * tiff, size_t size, const void ** out_data, size_t * out_size);

/**
 * Whether the Exif block names an IFD1 that holds a thumbnail: IFD0 links to
 * an IFD1 and that directory has a Compression, JPEGInterchangeFormat or
 * StripOffsets entry - the three things a thumbnail of any of its forms is
 * found by.  It says nothing about whether the thumbnail can be read; it is
 * what tells a thumbnail the file holds and the document will not have
 * (which a loader reports) from a file that has none.
 *
 * @param tiff TIFF blob (Exif APP1 payload after "Exif\0\0").
 * @param size Size of tiff.
 * @param out_holds Set to whether IFD1 holds a thumbnail.
 * @return GIMG_OK; GIMG_ERR_CORRUPT when the directories up to and including
 *   IFD1's entry table cannot be read (whether a thumbnail is there cannot
 *   then be told); GIMG_ERR_INTERNAL for a null argument.  A blob too short
 *   to hold a header holds no thumbnail.
 */
GIMG_NODISCARD GIMG_Result gimg_exif_ifd1_holds_thumbnail(
    const void * tiff, size_t size, bool * out_holds);

/**
 * The samples of an uncompressed IFD1 thumbnail in a form
 * gimg_exif_embedded_thumbnail_uncompressed() does not take: TIFF 6.0 YCbCr
 * (PlanarConfiguration 1 or 2), or RGB with PlanarConfiguration 2 - the
 * forms besides chunky RGB that Exif 2.3 4.5.8 and Table 21 allow.
 */
typedef struct {
  uint32_t width, height;
  /** The samples are Y, Cb, Cr (chroma repeated over its subsampling
   * unit); otherwise R, G, B. */
  bool ycbcr;
  /** The thumbnail breaks a rule of Exif 2.3 or TIFF 6.0 that leaves it a
   * reading, and was read that way: no YCbCrSubSampling (mandatory in Exif;
   * TIFF's default of 2, 2 is used), a subsampling other than Exif's 2, 1 and
   * 2, 2 (1, 2, 3 or 4 in each field, read by section 21's layout), a size
   * that is not a whole number of subsampling units (read padded), a
   * YCbCrPositioning other than 1 or 2 (the reading does not depend on it),
   * or YCbCrCoefficients or ReferenceBlackWhite that are not a conversion
   * (the defaults are used, as the TIFF reader uses them). The caller says
   * so, as damage. */
  bool off_spec;
  /** LumaRed, LumaGreen, LumaBlue: YCbCrCoefficients, else 0.299, 0.587,
   * 0.114 (Exif 2.3's default, Annex D's sYCC, which is TIFF's). */
  double luma[3];
  /** ReferenceBlackWhite, else 0, 255, 128, 255, 128, 255: the full range,
   * which is what TIFF readers take when the tag is absent. Exif 2.3 writes
   * 0, 255, 0, 128, 0, 128 as its default, which under TIFF 6.0 section
   * 20's expansion puts zero chroma at code 0 and none below it: no green
   * is reachable and the 128 a writer gives a gray pixel reads as saturated
   * magenta, which no Exif writer means; the one decoder of this form
   * (libtiff, given the same directory) reads the full range. */
  double reference_black_white[6];
  /** width * height * 3 samples, chunky, allocated with the allocator. */
  unsigned char * samples;
} gimg_exif_thumb_samples_t;

/**
 * Read IFD1's uncompressed thumbnail when it is TIFF 6.0 YCbCr, chunky or
 * planar, or planar RGB, by TIFF 6.0 section 21's layout (a chunky unit is
 * the luma of h by v pixels, then Cb, then Cr; a planar image has a luma
 * plane and two chroma planes 1/h as wide and 1/v as tall), strip by strip
 * as RowsPerStrip divides it. The chroma of a unit is given to each of its
 * pixels, which is the nearest-sample reconstruction for both positionings
 * (Exif 2.3 lets a reader that does not tell them apart follow TIFF's
 * default, and this reading does not depend on it).
 *
 * @param allocator Allocator for out->samples (NULL = default).
 * @param max_pixels The most pixels a thumbnail may have; more is damage.
 * @param out Set; out->samples NULL unless a thumbnail was read, and freed
 *   by the caller with @p allocator.
 * @return GIMG_OK with out->samples NULL when IFD1 holds none of these
 *   forms; GIMG_OK with them when one was read; GIMG_ERR_CORRUPT when it
 *   holds one that cannot be read (a size of zero or past @p max_pixels,
 *   samples other than three of eight bits, a subsampling of 0 or past 4,
 *   RowsPerStrip not a multiple of the vertical subsampling over several
 *   strips, a strip table of the wrong length, a strip past the block or
 *   shorter than its samples, a PlanarConfiguration other than 1 or 2);
 *   GIMG_ERR_OOM; GIMG_ERR_INTERNAL for a NULL argument.
 */
GIMG_NODISCARD GIMG_Result gimg_exif_ifd1_thumbnail_samples(
    const GIMG_Allocator * allocator, const void * tiff, size_t size,
    size_t max_pixels, gimg_exif_thumb_samples_t * out);

/**
 * Get embedded uncompressed thumbnail from Exif (IFD1 Compression=1) if
 * present. Parses ImageWidth, ImageLength, BitsPerSample, StripOffsets,
 * StripByteCounts, PhotometricInterpretation; concatenates strip(s) into one
 * buffer.
 * @param allocator Allocator for concatenated strip buffer (NULL = default).
 * @param tiff TIFF blob (Exif APP1 payload after "Exif\\0\\0").
 * @param size Size of tiff.
 * @param out_width On success, thumbnail width.
 * @param out_height On success, thumbnail height.
 * @param out_bits_per_sample On success, 8 or 16.
 * @param out_photometric On success, 0=WhiteIsZero, 1=BlackIsZero, 2=RGB.
 * @param out_data On success, allocated strip data (caller frees with
 * allocator).
 * @param out_size On success, byte count of out_data.
 * @return GIMG_OK if IFD1 has Compression=1 and valid tags; GIMG_ERR_CORRUPT if
 * invalid; no thumbnail is not an error (caller checks out_size).
 */
GIMG_NODISCARD GIMG_Result gimg_exif_embedded_thumbnail_uncompressed(
    const GIMG_Allocator * allocator, const void * tiff, size_t size,
    uint32_t * out_width, uint32_t * out_height, uint8_t * out_bits_per_sample,
    uint16_t * out_photometric, void ** out_data, size_t * out_size);

/** What an IFD1 in TIFF TechNote 2's JPEG form (Compression 7) holds: see
 * gimg_exif_tiff_jpeg_parts(). Pointers are into the blob it was read from. */
typedef struct gimg_exif_tiff_jpeg_parts_s {
  /** IFD1 says Compression 7 (a SHORT of one value), which Exif 2.3 does not
   * define for a thumbnail (it defines 1 and 6, 4.6.5). */
  bool compression_7;
  /** StripOffsets' count (0 when absent or not SHORT or LONG): more than one
   * is a thumbnail split across strips, each its own JPEG stream. */
  uint32_t strip_count;
  /** The one strip (NULL unless compression_7 and one strip of non-zero
   * length): an interchange stream, or an abbreviated one JPEGTables
   * completes. */
  const unsigned char * strip;
  size_t strip_len;
  /** JPEGTables (tag 347) as the file holds it, or NULL. */
  const unsigned char * tables;
  size_t tables_len;
  /** ImageWidth, ImageLength and RowsPerStrip, 0 where IFD1 does not state
   * one as a SHORT or LONG of one value. TechNote 2 has each strip's frame
   * header agree with them (gimg_jpeg_tn2_strips_geometry()). */
  uint32_t width;
  uint32_t length;
  uint32_t rows_per_strip;
  /** Where StripOffsets' and StripByteCounts' values are (NULL when absent,
   * past the blob, or not SHORT or LONG), their counts and whether each is
   * LONG, and the blob's byte order: read through
   * gimg_exif_tiff_jpeg_strip(). */
  const unsigned char * offsets_at;
  const unsigned char * counts_at;
  uint32_t counts_count;
  bool offsets_long;
  bool counts_long;
  bool little_endian;
} gimg_exif_tiff_jpeg_parts_t;

/**
 * Strip @p k of a TechNote 2 thumbnail @p parts describes (read from the blob
 * of @p size bytes at @p tiff): *@p strip and *@p len, into the blob.
 * @return GIMG_OK; GIMG_ERR_CORRUPT when @p parts is not Compression 7, has
 *   no strip @p k, the counts disagree, or the strip is empty or past the
 *   blob.
 */
GIMG_NODISCARD GIMG_Result gimg_exif_tiff_jpeg_strip(
    const gimg_exif_tiff_jpeg_parts_t * parts, const void * tiff, size_t size,
    uint32_t k, const unsigned char ** strip, size_t * len);

/**
 * One strip as a TechNote 2 reader takes it: @p strip alone when there are
 * no tables, else SOI, the body of @p tables (its SOI and EOI off) and the
 * strip (its SOI off), as gimg_exif_embedded_thumbnail_tiff_jpeg() joins
 * them. Allocates *@p out (caller frees).
 * @return GIMG_OK, GIMG_ERR_OOM, GIMG_ERR_CORRUPT.
 */
GIMG_NODISCARD GIMG_Result gimg_exif_tiff_jpeg_join(
    const GIMG_Allocator * allocator, const unsigned char * strip,
    size_t strip_len, const unsigned char * tables, size_t tables_len,
    void ** out, size_t * out_size);

/**
 * Read IFD1 of @p tiff for a TechNote 2 thumbnail's parts (Compression 7,
 * its strips, JPEGTables), without copying. *@p out is zeroed first; a blob
 * with no IFD1, or an IFD1 of another compression, leaves it so but for
 * strip_count.
 * @return GIMG_OK; GIMG_ERR_CORRUPT when the directories, a JPEGTables past
 *   the blob, or a Compression 7 strip past it cannot be read.
 */
GIMG_NODISCARD GIMG_Result gimg_exif_tiff_jpeg_parts(const void * tiff,
    size_t size, gimg_exif_tiff_jpeg_parts_t * out);

/**
 * Get embedded TIFF TechNote 2 JPEG thumbnail (IFD1 Compression=7) if present.
 * When JPEGTables (tag 347) is present, reassembles one stream (SOI + tables +
 * strip) and allocates; otherwise copies strip to allocated buffer so caller
 * always frees.
 * @param allocator Allocator for output buffer (NULL = default).
 * @param tiff TIFF blob (Exif APP1 payload after "Exif\\0\\0").
 * @param size Size of tiff.
 * @param out_data On success, allocated JPEG bytes (caller frees with
 * allocator).
 * @param out_size On success, byte count.
 * @return GIMG_OK if IFD1 has Compression=7 and valid strip data;
 * GIMG_ERR_CORRUPT if invalid; no thumbnail is not an error.
 */
GIMG_NODISCARD GIMG_Result gimg_exif_embedded_thumbnail_tiff_jpeg(
    const GIMG_Allocator * allocator, const void * tiff, size_t size,
    void ** out_data, size_t * out_size);

/**
 * Build an Exif (TIFF) blob with IFD1 containing a JPEG thumbnail
 * (Compression=6). When base_exif is non-NULL and valid, orientation is copied
 * to IFD0; otherwise minimal IFD0 (no tags) is used. IFD1 is always built with
 * Compression=6, ImageWidth/ImageLength (from JPEG SOF), JPEGInterchangeFormat,
 * JPEGInterchangeFormatLength. Caller must free *out with the same allocator.
 */
GIMG_NODISCARD GIMG_Result gimg_exif_build_with_thumbnail_jpeg(
    const GIMG_Allocator * allocator, const void * base_exif, size_t base_size,
    const void * jpeg_data, size_t jpeg_size, void ** out, size_t * out_size);

/**
 * gimg_exif_build_with_thumbnail_jpeg() with no base (an empty IFD0), for
 * gimg_exif_with_thumbnail_of(): IFD1 holds @p jpeg_data as Exif's JPEG
 * thumbnail (Compression 6), with the XResolution, YResolution and
 * ResolutionUnit of @p old_exif's IFD1 where it states usable ones (else 72
 * by 72 dots per inch). For an IFD1 rewritten in another form, which keeps
 * what the old one said of the thumbnail. Caller frees *@p out.
 */
GIMG_NODISCARD GIMG_Result gimg_exif_build_with_thumbnail_jpeg_like(
    const GIMG_Allocator * allocator, const void * old_exif, size_t old_size,
    const void * jpeg_data, size_t jpeg_size, void ** out, size_t * out_size);

/**
 * Build an Exif (TIFF) blob with IFD1 containing an uncompressed thumbnail
 * (Compression=1). strip_data is raw pixel data (one strip): grayscale 8-bit
 * or RGB 8-bit (R,G,B per pixel). samples_per_pixel 1 or 3; bits_per_sample 8.
 * Caller must free *out with the same allocator.
 */
GIMG_NODISCARD GIMG_Result gimg_exif_build_with_thumbnail_uncompressed(
    const GIMG_Allocator * allocator, const void * base_exif, size_t base_size,
    const void * strip_data, size_t strip_size, uint32_t width, uint32_t height,
    uint16_t samples_per_pixel, uint8_t bits_per_sample, void ** out,
    size_t * out_size);

/**
 * @p exif without its IFD1 (the thumbnail directory): IFD0's link to it is
 * zeroed, the bytes only IFD1 uses (its table, its entries' payloads, the
 * JPEG or the strips it names) are cut off where they end the blob, and
 * zeroed elsewhere where nothing IFD0, the Exif, GPS or Interoperability IFD
 * uses shares them. Nothing else moves. A blob with no IFD1 comes back as a
 * copy. Caller frees *out with @p allocator.
 * @return GIMG_OK; GIMG_ERR_CORRUPT when the header or IFD0 cannot be read;
 *   GIMG_ERR_OOM.
 */
GIMG_NODISCARD GIMG_Result gimg_exif_without_ifd1(
    const GIMG_Allocator * allocator, const void * exif, size_t size,
    void ** out, size_t * out_size);

/**
 * @p base with its IFD1 replaced by the IFD1 of @p built, a blob one of the
 * gimg_exif_build_with_thumbnail_*() functions made with no base: everything
 * @p base holds besides its IFD1 stays where it was (gimg_exif_without_ifd1()),
 * and the new IFD1 and its thumbnail go on the end in @p base's byte order.
 * Caller frees *out with @p allocator.
 * @return GIMG_OK; GIMG_ERR_CORRUPT when @p base cannot be read;
 *   GIMG_ERR_LIMIT past 4 GiB; GIMG_ERR_OOM.
 */
GIMG_NODISCARD GIMG_Result gimg_exif_with_thumbnail_of(
    const GIMG_Allocator * allocator, const void * base, size_t base_size,
    const void * built, size_t built_size, void ** out, size_t * out_size);

/**
 * @brief The Exif IFD's ColorSpace tag, restated for a colour description the
 * caller changed: 1 when the description is sRGB, 0xFFFF otherwise.
 *
 * @param exif A TIFF block, with or without the "Exif\0\0" identifier.
 * @param write false to ask only; true to write the value into @p exif, whose
 *   size does not change.
 * @return How many ColorSpace entries said otherwise (0 for a block with none,
 *   or one that already says it); -1 when the block or its Exif IFD cannot be
 *   read, or a ColorSpace entry is not one SHORT or LONG.
 */
int gimg_exif_color_space(
    void * exif, size_t size, bool srgb, bool write);

/** The save report's sentence for an Exif block whose ColorSpace could not be
 * restated. */
#define GIMG_EXIF_COLOR_SPACE_UNREAD                                           \
  "Exif ColorSpace not updated: the raster's colour description was changed " \
  "and the Exif block could not be read, so what it says of the colour is "   \
  "written as it was"

#ifdef __cplusplus
} // extern "C"
#endif

#endif // GHOTI_IO_GIMG_SRC_META_EXIF_INTERNAL_H
