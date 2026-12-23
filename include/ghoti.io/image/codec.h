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
 * Codec registry, probing, load/save API (spec §7).
 */

#ifndef GHOTI_IO_GIMG_CODEC_H
#define GHOTI_IO_GIMG_CODEC_H

#include <ghoti.io/image/allocator.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Opaque codec descriptor (name, probe, capabilities). */
typedef struct GIMG_Codec GIMG_Codec;

/**
 * @brief Codec capability bits (bitmask for codec->capabilities).
 */
#define GIMG_CAP_READ (1u << 0)
#define GIMG_CAP_WRITE (1u << 1)
#define GIMG_CAP_ANIMATION (1u << 2)
#define GIMG_CAP_PALETTE (1u << 3)
#define GIMG_CAP_ICC (1u << 4)
#define GIMG_CAP_16BPC (1u << 5)
#define GIMG_CAP_CMYK (1u << 6)

/**
 * @brief Probe result: likely format name and confidence.
 *
 * Lifetime: format_name is valid only until the next call that mutates the
 * codec registry (e.g. gimg_codec_register()). Do not store the pointer
 * long-term; copy the string if you need to keep it.
 */
typedef struct {
  const char * format_name; ///< The name of the codec that claimed the bytes,
                            ///< as gimg_codec_name() reports it; NULL if none
                            ///< did.
  unsigned int confidence;  ///< 0–100; 0 = no match.
  uint8_t _reserved[4]; ///< Zero; room to grow.
} GIMG_Probe_Result;

/**
 * @brief Create a stub codec for registration (uses default allocator).
 * @param name The codec's name; copied.
 * @param magic_bytes Bytes that identify the format at offset 0, copied; NULL
 *   with a @p magic_len of 0 for none.
 * @return GIMG_OK, GIMG_ERR_OOM, or GIMG_ERR_INVALID for a NULL @p name or
 *   @p out_codec, or a NULL @p magic_bytes with a non-zero @p magic_len.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_codec_create_stub(const char * name,
    const void * magic_bytes, size_t magic_len, GIMG_Codec ** out_codec);

/**
 * @brief Create a stub codec with a specific allocator.
 * @param allocator Allocator for codec and its name/magic copies (NULL =
 * default).
 * @return As gimg_codec_create_stub().
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_codec_create_stub_with_allocator(
    const GIMG_Allocator * allocator, const char * name,
    const void * magic_bytes, size_t magic_len, GIMG_Codec ** out_codec);

/**
 * @brief Free a codec the registry does not hold.
 *
 * A codec made by gimg_codec_create_stub() is the caller's until
 * gimg_codec_register() accepts it, and the registry then holds it for the
 * life of the process. One that was never registered, or whose registration
 * failed, is freed here: its name, its magic bytes and itself, through the
 * allocator it was made with. Until 2026-11 there was no way to do so, and a
 * stub whose registration failed could only be leaked.
 *
 * A codec the registry holds is left alone - nothing is done, and it stays
 * registered and usable - because other callers may already be using the
 * pointer gimg_codec_by_name() hands out. NULL does nothing.
 *
 * Not synchronised with the registry, for the same reason as
 * gimg_codec_register(): call it from the thread that registers codecs.
 * @param codec Codec to free, or NULL.
 */
GIMG_API void gimg_codec_destroy(GIMG_Codec * codec);

/**
 * @brief Register a codec (by name, probe, capabilities).
 * @param codec Codec to register. On success the registry holds it for the
 *   life of the process and it must not be freed. On any failure it stays the
 *   caller's, unchanged: register it again or free it with
 *   gimg_codec_destroy().
 * @return GIMG_OK; GIMG_ERR_OOM; GIMG_ERR_INVALID for a NULL @p codec, or one
 *   whose name is already registered (GIMG_ERR_INTERNAL until 2026-11),
 *   which includes @p codec itself registered a second time.
 *
 * The built-in codecs register themselves before main() runs, so the registry
 * is read-only for the life of a program that adds none, and calls that work
 * on their own documents, rasters and streams may then be made from any
 * number of threads. Registration
 * itself is not synchronised: add a codec of your own once, at start-up,
 * before another thread loads, probes or saves anything.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_codec_register(GIMG_Codec * codec);

/**
 * @brief Get number of registered codecs.
 */
GIMG_API size_t gimg_codec_count(void);

/**
 * @brief Get codec by index (0 .. count-1).
 */
GIMG_API GIMG_Codec * gimg_codec_by_index(size_t index);

/**
 * @brief Get codec by name (NULL if not found).
 */
GIMG_API GIMG_Codec * gimg_codec_by_name(const char * name);

/**
 * @brief Get codec display name; NULL for a NULL @p codec.
 */
GIMG_API const char * gimg_codec_name(const GIMG_Codec * codec);

/**
 * @brief Get codec capability bitmask (GIMG_CAP_*); 0 for a NULL @p codec.
 */
GIMG_API unsigned int gimg_codec_capabilities(const GIMG_Codec * codec);

/**
 * @brief Probe stream to identify format (peek where possible).
 * @param stream Stream to probe.
 * @param result Filled with format name and confidence.
 * @return GIMG_OK; result->format_name NULL if no codec matched. A stream
 *   that fails while it is peeked at returns its error (until 2026-11 that
 *   was reported as no match). GIMG_ERR_INVALID for a NULL @p stream or
 *   @p result, or an output @p stream, with @p result untouched.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_probe(
    GIMG_Stream * stream, GIMG_Probe_Result * result);

/**
 * @brief A set of JPEG tables read from a table-specification stream.
 *
 * ISO/IEC 10918-1 (T.81) B.4 describes two abbreviated formats.  One is a
 * stream of table-specification data with no frame in it - DQT, DHT, DAC and
 * DRI between SOI and EOI - which installs tables for later use; the other is
 * a stream carrying a frame whose tables are missing, to be read with the
 * tables that stream installed.  The pair exists so that a set of images can
 * share one copy of its tables, and neither half is a complete JPEG on its
 * own.
 *
 * Load one with gimg_jpeg_tables_load(), pass it in
 * GIMG_Load_Options.jpeg_tables to read an abbreviated image, and free it with
 * gimg_jpeg_tables_destroy().  One tables object may be used for any number of
 * loads; it is not modified by them.
 */
typedef struct GIMG_JPEG_Tables GIMG_JPEG_Tables;

/**
 * @brief Read a JPEG table-specification stream (T.81 B.4).
 *
 * The stream must be SOI, table-specification and miscellaneous segments, then
 * EOI, with no frame header.  A stream that carries a frame is not a
 * table-specification stream and returns GIMG_ERR_FORMAT.
 *
 * @return GIMG_OK; GIMG_ERR_FORMAT, GIMG_ERR_CORRUPT or the stream's error
 *   for a stream that is not one; GIMG_ERR_OOM; GIMG_ERR_INVALID for a NULL
 *   @p stream or @p out_tables, or an output @p stream. A non-NULL
 *   @p out_tables is set to NULL on every failure.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_jpeg_tables_load(
    GIMG_Stream * stream, GIMG_JPEG_Tables ** out_tables);

/** @brief Free a table set from gimg_jpeg_tables_load(). */
GIMG_API void gimg_jpeg_tables_destroy(GIMG_JPEG_Tables * tables);

/**
 * @brief Supply the bytes of a profile a file named rather than carried.
 *
 * @param user GIMG_Load_Options.icc_resolver_user, untouched.
 * @param path The path the file stated, NUL-terminated, as stored - not
 *   necessarily UTF-8, and not necessarily meaningful on this machine.
 * @param out_profile Receives the profile bytes, which the library copies.
 * @param out_size Receives their length.
 * @return GIMG_OK to attach the profile; anything else leaves the image
 *   untagged, which is not an error.
 */
typedef GIMG_Result (*GIMG_ICC_Resolver_Fn)(void * user, const char * path,
    const void ** out_profile, size_t * out_size);

/**
 * @brief BMP: what to make of the fourth byte of a 32-bit BI_RGB pixel.
 * @see api_options
 */
/** BMP: write an indexed bitmap when that is lossless and smaller. */
#define GIMG_BMP_PALETTE_AUTO 0
/** BMP: always write 24- or 32-bit color. */
#define GIMG_BMP_PALETTE_NEVER 1

/** BMP: write the pixel data plainly, not as a wrapped image. Default. */
#define GIMG_BMP_WRAPPER_NONE 0
/** BMP: write a `BI_JPEG` wrapper, whose pixel data is a whole JPEG. */
#define GIMG_BMP_WRAPPER_JPEG 1
/** BMP: write a `BI_PNG` wrapper, whose pixel data is a whole PNG. */
#define GIMG_BMP_WRAPPER_PNG 2

/** ICO: choose PNG or DIB per the AUTO rule (see GIMG_Save_Options.ico_payload). */
#define GIMG_ICO_PAYLOAD_AUTO 0
/** ICO: write every entry as a bare DIB (with AND mask). */
#define GIMG_ICO_PAYLOAD_DIB 1
/** ICO: write every entry as a PNG payload. */
#define GIMG_ICO_PAYLOAD_PNG 2

/** BMP: never run-length encode. */
#define GIMG_BMP_RLE_NEVER 0
/** BMP: write BI_RLE8 for an 8-bit indexed image when it comes out smaller. */
#define GIMG_BMP_RLE_AUTO 1

/** Ignore it: a 32-bit BI_RGB image decodes fully opaque.  This is the
 * default, and what GDI, Pillow, GdkPixbuf and netpbm all do. */
#define GIMG_BMP_RGB32_ALPHA_IGNORE 0
/** Read it as alpha when any pixel in the image sets it, and as opaque when
 * every one of them is zero. */
#define GIMG_BMP_RGB32_ALPHA_HEURISTIC 1

/** GIMG_Load_Options.tiff_narrowing: a TIFF sample of 17 to 32 bits as the
 * nearest of the sixteen-bit raster's codes to the fraction it states,
 * round(v * 65535 / (2^n - 1)). The default. */
#define GIMG_TIFF_NARROW_ROUND 0
/** The code at or below that fraction, floor(v * 65535 / (2^n - 1)), which is
 * what ImageMagick reads such a file as. */
#define GIMG_TIFF_NARROW_TRUNCATE 1

/** GIMG_Load_Options.webp_late_alph: a WebP ALPH chunk after the VP8
 * bitstream it would be the alpha of is ignored. The default. */
#define GIMG_WEBP_LATE_ALPH_IGNORE 0
/** Such an ALPH is applied in a still image whose VP8X declares alpha, which
 * is image-rs's reading; elsewhere it is ignored, as every reference that
 * reads such a file ignores it. */
#define GIMG_WEBP_LATE_ALPH_APPLY 1

/** GIMG_Load_Options.jpeg_duplicate_jfif: of several JFIF APP0 segments
 * (damage: JFIF has one), the last is the document's, which is what djpeg,
 * Pillow and ImageMagick read such a file as. The default. */
#define GIMG_JPEG_DUPLICATE_JFIF_LAST 0
/** The first is the document's (no reader that chooses takes it; ExifTool
 * lists every one). */
#define GIMG_JPEG_DUPLICATE_JFIF_FIRST 1

/** GIMG_Load_Options.jpeg_app_after_scan: a JFIF APP0 or Exif APP1 after a
 * scan (damage: both put theirs directly after SOI) is read, as djpeg and
 * ExifTool read it. The default. */
#define GIMG_JPEG_APP_AFTER_SCAN_READ 0
/** Such a segment is left out, as Pillow leaves both out (ImageMagick leaves
 * out the JFIF one and reads the Exif one). */
#define GIMG_JPEG_APP_AFTER_SCAN_IGNORE 1

/** GIMG_Load_Options.png_duplicate_chunk: of two copies of a chunk PNG allows
 * once (damage), the first is used, as libpng and image-rs read it. The
 * default. */
#define GIMG_PNG_DUPLICATE_CHUNK_FIRST 0
/** The last is used, as Pillow reads it. */
#define GIMG_PNG_DUPLICATE_CHUNK_LAST 1

/** GIMG_Load_Options.png_misplaced_chunk: a chunk outside the place PNG 5.6
 * gives it (damage) is ignored, as libpng and image-rs ignore it. The
 * default. */
#define GIMG_PNG_MISPLACED_CHUNK_IGNORE 0
/** Such a chunk is read, as Pillow reads it. */
#define GIMG_PNG_MISPLACED_CHUNK_APPLY 1

/** GIMG_Load_Options.png_apng_errors: any error in the animation's chunks (a
 * sequence number out of order, a frame count that does not match, a chunk
 * APNG cannot define) has the file read as its static image, as PNG 13.1
 * recommends. The default. */
#define GIMG_PNG_APNG_ERRORS_STATIC 0
/** As STATIC, except that an animation with more fcTL chunks than its acTL
 * declares is read to the declared count and the frames past it are ignored,
 * as Pillow and image-rs read such a file. */
#define GIMG_PNG_APNG_ERRORS_IGNORE_EXTRA 1
/** The animation is played as far as it can be, as ffmpeg 7.1 plays it:
 * sequence numbers are not checked; the frames are the fcTL chunks the file
 * has, whatever the acTL declares; a dispose operation past 2 is none; a
 * frame with no area, with a blend operation past 1, or whose fdAT holds no
 * data is left out; and a frame rectangle past the canvas, an fcTL of the
 * wrong length or an fcTL no fdAT follows ends the animation before it. An
 * error in the first frame still reads the static image. */
#define GIMG_PNG_APNG_ERRORS_PLAY 2

/** GIMG_Load_Options.png_bad_data: an APNG with a frame whose compressed data
 * does not decode is read as its static image (PNG 13.1), and a still PNG or
 * a static image with such data fails to decode. The default. */
#define GIMG_PNG_BAD_DATA_STATIC 0
/** The frames whose data does not decode are left out of the animation and
 * the others play (ffmpeg), as is a frame that holds every row under a wrong
 * Adler-32. A still PNG is as under STATIC. */
#define GIMG_PNG_BAD_DATA_SKIP 1
/** Image data is read as far as it goes, in a still PNG and in every frame:
 * the rows from where the data stops or breaks read as zero samples (as
 * Pillow and ffmpeg read data that stops short). */
#define GIMG_PNG_BAD_DATA_READ 2

/** GIMG_Load_Options.ico_png_orientation: an icon's PNG entry is decoded as
 * its samples are stored, whatever orientation its eXIf states, as Pillow and
 * Chrome show it. The default. */
#define GIMG_ICO_PNG_ORIENTATION_IGNORE 0
/** The eXIf orientation is applied to the decoded raster, as a PNG file's is
 * and as ImageMagick (-auto-orient) and Firefox read such an entry. */
#define GIMG_ICO_PNG_ORIENTATION_APPLY 1

/**
 * @brief Load options (limits, strict, etc.).
 * @see api_options
 */
typedef struct {
  uint32_t struct_size;  ///< Header; see \ref GIMG_STRUCT_HEADER_INIT.
  uint32_t struct_magic; ///< Header: ::GIMG_LOAD_OPTIONS_MAGIC.
  const GIMG_Limits * limits; ///< NULL = use defaults.
  /** Whether the load's recoveries are failures.
   *
   * 0 (default): where the file breaks a rule the loader has a defined
   * recovery for - bytes before a JPEG marker, a TIFF tag it cannot read, a
   * PNG chunk that does not fit the image, and the rest of the load list in
   * \ref api_options_decode_diagnostics
   * "What a decode or a load recovers from" - it recovers as described there and
   * the load succeeds, appending one GIMG_DIAG_WARNING for each to the
   * diagnostics passed to gimg_doc_load().
   *
   * 1: every one of those recoveries is a failure instead.  The load returns
   * no document and the result the recovery's GIMG_Diagnostic.cause names:
   * GIMG_ERR_CORRUPT when the file is damaged anywhere, otherwise
   * GIMG_ERR_UNSUPPORTED for a valid file this library's model cannot hold
   * (GIMG_ERR_LIMIT, GIMG_ERR_OOM for a part a limit or the memory left
   * out).  When diagnostics were passed it leaves one GIMG_DIAG_ERROR in
   * place of the warnings, naming the first damage, or the first recovery
   * when there is no damage.  The load still reads the file to its end
   * before refusing it, so the work done (and the ICC resolver called) is
   * the same as at 0.  Any other value is refused with GIMG_ERR_INVALID.
   *
   * This is GIMG_Decode_Options.strict for the load: the same values, the
   * same refusal and the same diagnostic, and the two are independent.  A
   * document loaded under strict is decoded under strict only when the decode
   * asks for it, and a strict decode does not revisit what the load
   * recovered. */
  uint8_t strict;
  /** Tables to install before reading the stream (T.81 B.4).
   *
   * Needed only for the abbreviated format for compressed image data - a frame
   * whose own tables are absent.  A complete JPEG carries its tables and
   * ignores this, except that its own segments override whatever these
   * installed, which is what B.2.4.1's "until redefined" means.  Ignored for
   * non-JPEG. */
  const GIMG_JPEG_Tables * jpeg_tables;
  /** BMP: what the fourth byte of a 32-bit BI_RGB pixel means.
   *
   * BI_RGB leaves that byte undefined, and writers split roughly evenly
   * between storing alpha there and storing zero.  There is no way to tell
   * the two apart from the file, so this is a policy and not a deduction.
   *
   * GIMG_BMP_RGB32_ALPHA_IGNORE (0, the default) decodes such an image fully
   * opaque, which is what every other decoder does and what the format says
   * the byte means.  GIMG_BMP_RGB32_ALPHA_HEURISTIC reads the byte as alpha
   * when any pixel in the image sets it, which recovers an alpha channel a
   * writer put there without declaring it - at the cost of making an image
   * whose spare bits are merely dirty come out full of holes.
   *
   * A file that declares its alpha - BI_BITFIELDS or BI_ALPHABITFIELDS with
   * an alpha mask, or a V3 or later header - is not affected by this: its
   * mask is honored as written either way.  Any other value is refused with
   * GIMG_ERR_INVALID before anything is read, whatever the format.  Ignored
   * for non-BMP. */
  uint8_t bmp_rgb32_alpha;
  /** TIFF: how a sample of 17 to 32 bits becomes one of the sixteen-bit
   * raster's codes.
   *
   * TIFF 6.0 states a sample of n bits as the fraction v / (2^n - 1) of full
   * scale (section 8's BitsPerSample, and the Compression field's "as
   * tightly as possible"), and a sixteen-bit code cannot hold most such
   * fractions. GIMG_TIFF_NARROW_ROUND (0, the default) takes the nearest
   * code, round(v * 65535 / (2^n - 1)): the specification's fraction to
   * within half a code, and the same map this library widens a narrower
   * sample by. GIMG_TIFF_NARROW_TRUNCATE takes the code at or below it,
   * floor(v * 65535 / (2^n - 1)), which is ImageMagick's reading of these
   * depths: up to one code darker, and what a caller comparing with
   * ImageMagick wants. The references disagree here, which is why it is an
   * option rather than a choice. WhiteIsZero is complemented after either,
   * in the raster's width. Depths of 16 bits and fewer are not affected.
   * Any other value is refused with GIMG_ERR_INVALID before anything is
   * read, whatever the format. Ignored for non-TIFF. */
  uint8_t tiff_narrowing;
  /** WebP: what becomes of an ALPH chunk after the VP8 (lossy) bitstream
   * it would be the alpha of.
   *
   * RFC 9649 section 2.7 orders the chunks of the extended format, ALPH
   * before the bitstream, as a MUST, so such a file is damaged, and the
   * load reports the ALPH as damage (a strict load refuses the file) under
   * either value. The references read it two ways: dwebp ignores it, and
   * image-rs applies it to a still image whose VP8X declares alpha; libwebp's
   * demuxer refuses that file. GIMG_WEBP_LATE_ALPH_IGNORE (0, the default)
   * ignores it, as dwebp does. GIMG_WEBP_LATE_ALPH_APPLY applies it where
   * image-rs does, a still image whose VP8X declares alpha; in an animation
   * frame, in the simple format and under a VP8X without the alpha flag every
   * reference that reads the file ignores it, and so does this, whatever the
   * option says. Any other value is refused with GIMG_ERR_INVALID before
   * anything is read, whatever the format. Ignored for non-WebP. */
  uint8_t webp_late_alph;
  /** JPEG: which of several JFIF APP0 segments is the document's.
   *
   * JFIF 1.02 has one, "right after the SOI marker", so a second is damage
   * under either value: the load reports it (a strict load refuses the
   * file), and keeps every one as a raw block of id GIMG_JPEG_RAW_APP0, the
   * document's first and the others behind it in file order
   * (gimg_meta_raw_get_at()). The document's gives the density and the JFIF
   * thumbnail. No specification says which a reader takes, and the readers
   * that choose agree: GIMG_JPEG_DUPLICATE_JFIF_LAST (0, the default) takes
   * the last, which is what djpeg, Pillow and ImageMagick read (ExifTool
   * lists every one); GIMG_JPEG_DUPLICATE_JFIF_FIRST (1) takes the first. A
   * second Exif APP1 is not affected: the first is the document's, as Pillow
   * and ImageMagick read it. Any other value is refused with GIMG_ERR_INVALID
   * before anything is read, whatever the format. Ignored for non-JPEG. */
  uint8_t jpeg_duplicate_jfif;
  /** JPEG: what becomes of a JFIF APP0 or an Exif APP1 after a scan.
   *
   * JFIF 1.02 and Exif 2.3 both put theirs directly after SOI, so one after
   * any segment that is not an APP segment is damage, reported (a strict
   * load refuses the file); before the first scan every reader reads it, and
   * so does this. After a scan the readers part: djpeg and ExifTool read a
   * JFIF one, ExifTool and ImageMagick an Exif one, and Pillow neither.
   * GIMG_JPEG_APP_AFTER_SCAN_READ (0, the default) reads it;
   * GIMG_JPEG_APP_AFTER_SCAN_IGNORE leaves it out, as Pillow does. Any other
   * value is refused with GIMG_ERR_INVALID before anything is read, whatever
   * the format. Ignored for non-JPEG. */
  uint8_t jpeg_app_after_scan;
  /** PNG: which of two copies of a chunk PNG allows once is the document's.
   *
   * PNG 5.6 allows one each of PLTE, acTL, tRNS, cHRM, cICP, gAMA, iCCP,
   * mDCV, cLLI, sBIT, sRGB, bKGD, hIST, eXIf, pHYs and tIME, and one sPLT of
   * each palette name, so a second is damage under either value: a warning,
   * and a strict load refuses. The other copy is not kept, and a save writes
   * one. ::GIMG_PNG_DUPLICATE_CHUNK_FIRST (0, the default) takes the first,
   * as libpng (so ImageMagick and netpbm) and image-rs do;
   * ::GIMG_PNG_DUPLICATE_CHUNK_LAST takes the last, as Pillow does. A second
   * acTL is dropped under both. A second IHDR, and a palette image's second
   * PLTE, are refused under both. Until 2026-11-30 both copies of most of
   * these chunks were written back, and a second tRNS, acTL or PLTE was
   * refused. Any other value is refused with GIMG_ERR_INVALID before anything
   * is read, whatever the format. Ignored for non-PNG. */
  uint8_t png_duplicate_chunk;
  /** PNG: what becomes of a chunk outside the place PNG 5.6 gives it.
   *
   * cHRM, cICP, gAMA, iCCP, mDCV, cLLI, sBIT and sRGB after PLTE or IDAT;
   * tRNS, bKGD, hIST, pHYs and sPLT after IDAT; a palette image's tRNS or
   * bKGD before its PLTE, and a hIST before any; and a truecolor image's
   * suggested PLTE after its tRNS or bKGD, or after IDAT. Damage under either
   * value. ::GIMG_PNG_MISPLACED_CHUNK_IGNORE (0, the default) ignores the
   * chunk, and a save does not write it: libpng's reading, and image-rs's for
   * tRNS. ::GIMG_PNG_MISPLACED_CHUNK_APPLY reads it, as Pillow does, and a
   * save writes it in its place. An eXIf after IDAT is read under both, as
   * every reference reads it. APNG chunks out of order are not covered: such
   * a file is read as its static image under both (PNG 13.1). Until
   * 2026-11-30 a misplaced chunk was read without a word, except a tRNS,
   * which was refused. Any other value is refused with GIMG_ERR_INVALID
   * before anything is read, whatever the format. Ignored for non-PNG. */
  uint8_t png_misplaced_chunk;
  /** PNG: how far an APNG with an error in its animation's chunks is read.
   *
   * An error in an animation's chunks - a sequence number out of order or
   * repeated, a frame count that does not match, a frame control or frame data
   * chunk that cannot be what APNG defines - is damage: the load reports it,
   * and a strict load refuses with GIMG_ERR_CORRUPT. Under
   * ::GIMG_PNG_APNG_ERRORS_STATIC (0, default) the file is read as its static
   * image, one item and no animation, as PNG 13.1 recommends.
   * ::GIMG_PNG_APNG_ERRORS_IGNORE_EXTRA is Pillow's and image-rs's reading of
   * one of them, fcTL chunks past the declared count, and
   * ::GIMG_PNG_APNG_ERRORS_PLAY is ffmpeg's of all of them. Any other value
   * is refused with GIMG_ERR_INVALID before anything is read, whatever the
   * format. Ignored for non-PNG. */
  uint8_t png_apng_errors;
  /** PNG: image data that does not decode - DEFLATE data that is damaged, a
   * header PNG does not accept, fewer rows than the image, or a row with a
   * filter type PNG does not define.
   *
   * The load inflates every APNG frame's data to find it, since PNG 13.1 has
   * a viewer of a broken animation show the static image. Under
   * ::GIMG_PNG_BAD_DATA_STATIC (0, default) such an animation is read as its
   * static image, with a warning, and a strict load refuses with
   * GIMG_ERR_CORRUPT; a still image's data (and the static image's) is judged
   * by its decode, which fails. When the static image is itself the frame
   * that does not decode, the one item that is left fails to decode.
   * ::GIMG_PNG_BAD_DATA_SKIP leaves such frames out, and
   * ::GIMG_PNG_BAD_DATA_READ reads what the data gives; both are damage too,
   * reported by the load for a frame and, under READ, by each decode that
   * reads such data (a strict decode refuses). Any other value is refused
   * with GIMG_ERR_INVALID before anything is read, whatever the format.
   * Ignored for non-PNG.
   *
   * Image data that goes on past the image's rows, or past the zlib stream,
   * is not this: every reference reads such an image, and so does this under
   * every value, the decode reporting it (a strict decode refuses).
   *
   * Nor is a stream that holds every row and no Adler-32 that agrees with
   * them (wrong, missing, or DEFLATE data with no last block): Chrome and
   * image-rs read it, and so does this, as damage - warned by the decode, and
   * by the load for an APNG frame; refused with GIMG_ERR_CORRUPT by a strict
   * decode, and by a strict load of such an animation. The one exception is
   * ::GIMG_PNG_BAD_DATA_SKIP, which leaves out an APNG frame whose Adler-32
   * is wrong, as ffmpeg does. */
  uint8_t png_bad_data;
  /** ICO and CUR: whether the orientation a PNG entry's eXIf chunk states is
   * applied.
   *
   * No specification says: an icon's directory states each entry's size, and
   * has no orientation. The readers differ, so both are offered.
   * ::GIMG_ICO_PNG_ORIENTATION_IGNORE (0, default) decodes the entry as
   * stored (Pillow, Chrome); ::GIMG_ICO_PNG_ORIENTATION_APPLY turns it as the
   * orientation says, which for a quarter turn swaps the decoded width and
   * height (ImageMagick with -auto-orient; Firefox for a half turn). A DIB
   * entry has no orientation, and a PNG file's own is applied as ever,
   * whatever this says. Any other value is refused with GIMG_ERR_INVALID
   * before anything is read, whatever the format. Ignored for other
   * formats. */
  uint8_t ico_png_orientation;
  /** Zero; room to grow. A byte other than zero is refused with
   * GIMG_ERR_INVALID (until 2026-11-30 it was ignored). */
  uint8_t _reserved[6];
  /** Called when a file names an ICC profile rather than carrying one.
   *
   * BMP's PROFILE_LINKED is the case: the header holds a file path. This
   * library never opens it. Opening a path that arrived inside an image is
   * acting on data, and only the caller knows where the image came from, which
   * directories are theirs, and whether a Windows path out of a 1990s BMP
   * should be mapped onto a local profile at all.
   *
   * So the decision is handed over whole. Return GIMG_OK with the profile
   * bytes to attach them, or anything else to leave the image untagged - which
   * is also what happens when no resolver is set, and is not an error. The
   * bytes are copied before the call returns; ownership stays with the caller
   * and nothing here frees them.
   *
   * A profile larger than the codec's ceiling, or than
   * GIMG_Limits.max_memory, is refused the same way an oversized embedded one
   * is. Ignored by formats that have no such thing. */
  GIMG_ICC_Resolver_Fn icc_resolver;
  /** Passed to icc_resolver untouched. */
  void * icc_resolver_user;
} GIMG_Load_Options;

/** GIMG_Load_Options.struct_magic. */
#define GIMG_LOAD_OPTIONS_MAGIC 0x47494D02u

/**
 * @brief A GIMG_Load_Options initialiser, for a declaration: the header
 * set, every other field zero, its default. Set the fields you want
 * afterwards.
 */
#define GIMG_LOAD_OPTIONS_INIT                                                 \
  GIMG_STRUCT_HEADER_INIT(GIMG_Load_Options, GIMG_LOAD_OPTIONS_MAGIC)

/**
 * @brief Initialise load options: the header, and every other field zero, its
 * default. A call handed a GIMG_Load_Options not made by this or by
 * GIMG_LOAD_OPTIONS_INIT returns GIMG_ERR_INVALID (see
 * \ref GIMG_STRUCT_HEADER_INIT).
 * @param options Struct to initialise, or NULL (nothing is done).
 * @param struct_size `sizeof *options` as the caller compiled it; the
 *   gimg_load_options_default() macro passes it.
 */
GIMG_API void gimg_load_options_init(
    GIMG_Load_Options * options, size_t struct_size);

/** @brief gimg_load_options_init() with the caller's `sizeof`. */
#define gimg_load_options_default(options)                                     \
  gimg_load_options_init((options), sizeof *(options))

/**
 * @brief Load a document from a stream.
 *
 * The format is recognised from the bytes. A load parses headers and
 * metadata; pixels are decoded later by gimg_item_decode(), and the limits
 * passed here are remembered on the document and applied there too.
 * The one exception is an APNG, whose frames' compressed data the load
 * inflates and discards, to know whether the animation can be played (see
 * GIMG_Load_Options.png_bad_data).
 *
 * @p diagnostics, when given, receives every rule the file broke and every
 * recovery the load made. A load that would succeed but could not append one
 * of them (the list's allocator refused to grow it) fails with GIMG_ERR_OOM
 * and returns no document, so a list that comes back from a successful load
 * is never short. A load that fails keeps its own result, and the list may
 * then lack its reason.
 *
 * @return GIMG_OK; GIMG_ERR_INVALID, before anything is read, when @p options
 *   or its `limits` was not made by its initialiser (see
 *   \ref GIMG_STRUCT_HEADER_INIT) or `strict`, `bmp_rgb32_alpha`,
 *   `tiff_narrowing`, `webp_late_alph`, `jpeg_duplicate_jfif`,
 *   `jpeg_app_after_scan`, `png_duplicate_chunk`, `png_misplaced_chunk` or
 *   `png_apng_errors`, `png_bad_data` or
 *   `ico_png_orientation` holds a
 *   value its field does not define, and for @p diagnostics not made by its
 *   initialiser, a NULL @p stream or @p out_doc, or an output @p stream
 *   (the NULL arguments were GIMG_ERR_INTERNAL until 2026-11);
 *   GIMG_ERR_UNSUPPORTED when no registered codec claims the bytes;
 *   GIMG_ERR_OOM when @p diagnostics could not take a diagnostic; otherwise
 *   the codec's result.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_load(GIMG_Stream * stream,
    const GIMG_Load_Options * options, GIMG_Diagnostics * diagnostics,
    GIMG_Doc ** out_doc);

/** @brief EXIF IFD1 thumbnail format: 0 = default (6), 1 = uncompressed,
 * 6 = JPEG, the two compressions Exif 2.3 defines for IFD1 (4.6.5). Used when
 * saving with a second doc item. TIFF TechNote 2's JPEG (Compression 7) is
 * read from a file's IFD1, as damage (in one strip or split across several),
 * but not written: Exif does not define it there. A file's own is written
 * back as Compression 6, even untouched, from its own JPEG data where that can
 * be made one complete stream.
 */
#define GIMG_EXIF_THUMB_FORMAT_DEFAULT 0
#define GIMG_EXIF_THUMB_FORMAT_UNCOMPRESSED 1
#define GIMG_EXIF_THUMB_FORMAT_JPEG 6

/** @brief JPEG chroma subsampling: 0 = 4:2:0 (default), 1 = 4:2:2, 2 = 4:4:4. */
#define GIMG_JPEG_CHROMA_420 0
#define GIMG_JPEG_CHROMA_422 1
#define GIMG_JPEG_CHROMA_444 2
/** FDCT method: Loeffler (libjpeg-compatible, default) or the T.81 A.3.3
 * definition, which is there as an oracle for the first; see
 * GIMG_Save_Options. */
#define GIMG_JPEG_FDCT_LOEFFLER 0
#define GIMG_JPEG_FDCT_REF     1
/** Quantization method: reciprocal-based (libjpeg-compatible, default) or
 * integer division.  The two write the same file; see GIMG_Save_Options. */
#define GIMG_JPEG_QUANT_RECIP  0
#define GIMG_JPEG_QUANT_DIV    1

/**
 * @brief One scan in a progressive JPEG scan script (ISO/IEC 10918-1 Annex B).
 * Ss, Se = spectral selection (coefficient indices 0–63, zigzag order).
 * Ah, Al = successive approximation (Ah=0 for initial pass; refinement when Ah>0).
 */
typedef struct {
  uint8_t Ss; ///< First coefficient index in this scan (0–63).
  uint8_t Se; ///< Last coefficient index in this scan (0–63; must be >= Ss).
  uint8_t Ah; ///< Successive approximation high (0 = initial encoding).
  uint8_t Al; ///< Successive approximation low / bit position.
} GIMG_JPEG_Progressive_Scan;

/**
 * @brief Progressive JPEG scan script. When saving with jpeg_progressive=1:
 * - If NULL or scan_count==0: encoder uses default progression (e.g. DC + AC bands).
 * - If non-NULL and scan_count>0: encoder uses this sequence of scans.
 * Caller keeps the array valid for the duration of gimg_doc_save().
 * A script that is not one T.81 G.1.1.1 allows, or that the writer cannot
 * hold - more than 1024 scans, a scan_count with no scans, Ss or Se above 63 or Ss above Se, Ah or Al above 15, a
 * refinement whose Al is not its Ah minus one, a coefficient sent in two first
 * scans, a refinement of a bit no earlier scan held back - is refused with
 * GIMG_ERR_INVALID whenever jpeg_progressive is 1, whatever the format.
 */
typedef struct {
  unsigned int scan_count;                    ///< Number of entries in @a scans.
  const GIMG_JPEG_Progressive_Scan * scans;   ///< The scan sequence.
} GIMG_JPEG_Progressive_Config;

/**
 * @brief Save options (metadata policy, interlace, quality, etc.).
 * @see api_options
 */
/**
 * @brief Save options.
 *
 * **Every field that only one format reads carries that format's name.** The
 * struct is flat and shared, so `png_interlaced` and `gif_interlace` sit a
 * few lines apart and mean different things; without the prefix there is
 * nothing at the point of use to say which writer will read what you set. A
 * save case in this library's own test suite set the unprefixed `interlaced`
 * expecting the GIF writer to read it, produced a byte-for-byte copy of the
 * plain case, and passed.
 *
 * A field that more than one codec reads has no prefix - `metadata_policy`,
 * and the `exif_thumbnail_*` pair, which JPEG and PNG both honour.
 *
 * **Every field holds one of the values its comment gives, or the save is
 * refused.** A value outside a field's defined set or documented range -
 * `png_interlaced` 2, `jpeg_quality` 101, `webp_effort` 10, a flag of 2 - is
 * GIMG_ERR_INVALID, with one GIMG_DIAG_ERROR in GIMG_Save_Report.diagnostics
 * that names the field, before any writer runs and with nothing written,
 * whatever format the save is to. Nothing is clamped and nothing is read as
 * its nearest valid value. "Ignored for non-PNG" below means that a valid
 * value does not change another format's file, not that the field goes
 * unread. Values a field defines but a writer cannot honour for this raster
 * or together with another option stay that writer's refusal, as each field
 * says.
 *
 * @see api_options
 */
typedef struct {
  uint32_t struct_size;  ///< Header; see \ref GIMG_STRUCT_HEADER_INIT.
  uint32_t struct_magic; ///< Header: ::GIMG_SAVE_OPTIONS_MAGIC.
  GIMG_Meta_Policy metadata_policy; ///< How metadata is carried into the output; NULL options means GIMG_META_PRESERVE_ALL.
  /** PNG: 0 = non-interlaced (default), 1 = Adam7 (11.2.2). Ignored for
   * non-PNG; GIF's four-pass order is gif_interlace, which is a different
   * field for a different format. */
  unsigned int png_interlaced;
  /** JPEG quality 1–100 (100 = finest). 0 = unspecified, codec default
   * (85). Ignored for non-JPEG. */
  unsigned int jpeg_quality;
  uint8_t exif_thumbnail_format;  ///< IFD1 thumbnail: 0 = default (6), 1, 6.
  uint8_t exif_thumbnail_quality; ///< Thumbnail JPEG quality 1–100 when
                                  ///< format 6; 0 = default (85).
  uint8_t jpeg_chroma_subsampling; ///< GIMG_JPEG_CHROMA_420 (default), 422, 444.
  /** Which forward DCT to use.
   *
   * GIMG_JPEG_FDCT_LOEFFLER (0, default) is the factored integer transform
   * every encode should want: the coefficients it produces are byte-exact
   * against libjpeg-turbo.
   *
   * GIMG_JPEG_FDCT_REF is T.81 A.3.3 equation 4 evaluated directly in double
   * precision - sixty-four multiply-adds per coefficient instead of a handful.
   * It exists to be an oracle rather than a choice: being the definition, it
   * has no factoring to get wrong, so differencing the two says whether the
   * fast one is right without libjpeg installed.  Over 20000 random blocks the
   * two never differ by more than one in any coefficient and agree exactly at
   * DC.
   *
   * **Expect it to be slow.**  Use it to check a build, or on a platform where
   * the fast transform is suspect; do not reach for it to make prettier files,
   * because it does not - the difference is under one part in a quantization
   * step. */
  uint8_t jpeg_fdct_method;
  /** Quantization: GIMG_JPEG_QUANT_RECIP (0, default) or
   * GIMG_JPEG_QUANT_DIV (1).
   *
   * **This chooses how the division is done, not what it produces.**  The
   * reciprocal form is an exact division by multiplication rather than an
   * approximation of one, so both settings quantize every coefficient to the
   * same value and write byte-identical files.  Measured over 204
   * combinations of quality, progression and subsampling; see
   * JpegEncode.TheFdctAndQuantizationMethodOptionsChangeNoOutput.  Pick it
   * for speed if a measurement says to, not for quality. */
  uint8_t jpeg_quant_method;
  uint8_t jpeg_progressive;        ///< 0 = baseline (default), 1 = progressive.
  /** When jpeg_progressive==1: NULL or scan_count 0 = default progression;
   * otherwise use this scan script. Ignored for non-JPEG or baseline. */
  const GIMG_JPEG_Progressive_Config * jpeg_progressive_config;
  /** Restart interval in MCUs (0 = none). When non-zero, DRI segment is
   * written and RST markers (0xFF 0xD0..0xD7) are injected every N MCUs. */
  uint16_t jpeg_restart_interval;
  /** JPEG output precision (save): 0 = derive from the raster, 8 or 12 = write
   * at that precision.  T.81 Table B.2 allows only 8 and 12 in a DCT-based
   * frame, so 16 returns GIMG_ERR_UNSUPPORTED and a 16-bit raster is written
   * at 12 when this is 0.  When raster depth differs from the chosen
   * precision, the encoder uses library bit-depth conversion
   * (gimg_ops_convert_bit_depth or gimg_bitdepth_*).  16 is for a lossless
   * frame (`jpeg_lossless_predictor`); a value other than 0, 8, 12 and 16 is
   * GIMG_ERR_INVALID.  Ignored for non-JPEG. */
  uint8_t jpeg_precision;
  /** Write the frame with arithmetic entropy coding (T.81 Annex D) rather than
   * Huffman (Annex F): SOF9 for a sequential frame, SOF10 for a progressive
   * one, with a DAC segment and no DHT.  Both coders are normative parts of
   * T.81 and produce equally valid JPEG; arithmetic is typically a few per cent
   * smaller and is understood by far fewer decoders, so Huffman remains the
   * default.  Ignored for non-JPEG. */
  uint8_t jpeg_arithmetic;
  /** Write a lossless frame (T.81 Annex H, SOF3) instead of a DCT-based one,
   * using this predictor selection value.  0 (default) writes a DCT frame; 1
   * to 7 select a predictor from Table H.1 - 1 is the sample to the left, 2 the
   * one above, and 4 to 7 combine them.  The reconstruction is exact, so
   * `quality` and `jpeg_chroma_subsampling` have no meaning and are ignored,
   * and color is stored as RGB rather than YCbCr because that conversion is
   * not reversible.  Precision follows the raster: 8-bit rasters give P=8,
   * 12-bit P=12, 16-bit P=16, all of which Table B.2 permits in a lossless
   * frame.  Ignored for non-JPEG. */
  uint8_t jpeg_lossless_predictor;
  /** Write the image as a hierarchical sequence of frames (T.81 Annex J)
   * rather than as one frame, with this many resolution doublings.  0
   * (default) writes a single frame; 1 writes a half-size frame followed by a
   * differential frame that restores full size, 2 a quarter-size frame and two
   * differential frames, and so on.
   *
   * A hierarchical file decodes to a picture of the same size and much the
   * same quality as an ordinary one: what it buys is that a decoder can stop
   * early and still have a smaller complete image, which is what
   * multi-resolution environments want.
   *
   * A DCT sequence pays for that in size - the pyramid's lower levels are
   * extra data - and on a 64x48 test image a one-level sequence came out
   * about 11% larger than the same image written flat, a two-level one 26%.
   * A **lossless** sequence can go either way, because there the pyramid
   * replaces the flat predictor rather than adding to it: on a smooth image
   * the differential frames coded 18% smaller than a flat lossless file, and
   * on noise 5% larger.  This comment used to say "and is larger" without
   * qualification, which was never true of the lossless case.  Sampling is 4:4:4 throughout -
   * the pyramid is already doing the scaling - so `jpeg_chroma_subsampling` is
   * ignored, and the raster must be 8-bit.  Combines with `jpeg_arithmetic`,
   * which selects SOF9 and SOF13 in place of SOF1 and SOF5.  At most 31: the
   * writer builds a sequence of at most 32 frames.  Ignored for non-JPEG. */
  uint8_t jpeg_hierarchical_levels;

  /** Write a sequential frame as one non-interleaved scan per component
   * (T.81 A.2.3) rather than as a single interleaved scan (A.2.2).
   *
   * Both orders describe the same blocks and decode to the same picture; what
   * differs is the order they are written in and, with it, which decoders and
   * which pipelines can work on one component at a time.  A decoder that wants
   * only the luminance of a color image can stop after the first scan.
   *
   * A single-component image is already non-interleaved by definition, so the
   * option changes nothing there.  It combines with `jpeg_arithmetic` and with
   * `jpeg_restart_interval` - the restart interval then counts single blocks,
   * because that is what an MCU is in a non-interleaved scan (A.2.3).  It is
   * refused together with `jpeg_progressive` (Annex G has its own scan script,
   * and its AC scans are non-interleaved already), with a lossless frame, and
   * with `jpeg_hierarchical_levels`.  Ignored for non-JPEG. */
  uint8_t jpeg_non_interleaved;

  /** Adobe APP14 color transform for a four-component (CMYK) raster.
   *
   * T.81 describes no color space at all: a frame has Nf components and
   * nothing says what they mean.  For four components the convention is
   * Adobe's APP14 marker, and it is the only thing in the file that
   * distinguishes the two readings - which is why this codec writes that
   * marker for every four-component frame, and why a decoder (libjpeg's
   * jdapimin.c included) has nothing to go on without it.
   *
   * 0 (the default) writes the four components unchanged, as CMYK.  A raster
   * that came from a CMYK JPEG therefore survives a load and save unchanged.
   * 2 writes YCCK: the first three components become the YCbCr of the
   * complement of C, M and Y, which is more compressible, and K is untouched.
   * Only 0 and 2 are defined: any other value is refused with
   * GIMG_ERR_INVALID whatever the raster and the format, as every field's
   * value outside its set is.  A defined value has no effect on a raster
   * that is not GIMG_PIXEL_CMYK8, or on a format other than JPEG.
   *
   * Chroma subsampling applies to a YCCK frame's two chrominance components
   * and to nothing else: a raw CMYK frame has no chrominance, and libjpeg does
   * not subsample one either. */
  uint8_t jpeg_cmyk_transform;

  /** Write one of the abbreviated formats of T.81 B.4 rather than a complete
   * JPEG.
   *
   * 0 (the default) writes a complete file: tables and frame together.
   *
   * 1 writes the abbreviated format for compressed image data - the frame with
   * its table-specification segments left out.  Such a file is not a JPEG on
   * its own; it is read by passing the matching tables in
   * GIMG_Load_Options.jpeg_tables.  The tables it needs are whatever the same
   * options would have written, so a tables stream and an image stream saved
   * with the same quality, precision and entropy coder belong together.
   *
   * 2 writes the abbreviated format for table-specification data - the tables
   * alone, between SOI and EOI, with no frame.  The raster is read only for
   * its shape: nothing of the picture reaches such a file.
   *
   * Refused together with `jpeg_hierarchical_levels`, whose frames carry their
   * own tables (B.3.1), and with a lossless frame, whose Huffman table is
   * generated from the very coefficients it codes and so cannot be written
   * before them.  Ignored for non-JPEG. */
  uint8_t jpeg_abbreviated;
  /** @name Arithmetic conditioning (T.81 B.2.4.3, the DAC segment)
   *
   * What the arithmetic coder treats as a small difference and where it stops
   * counting a block's coefficients as low-frequency.  These only reach a file
   * written with `jpeg_arithmetic`; a Huffman frame has no DAC segment and
   * ignores them.
   *
   * They are a tuning choice, not a correctness one: any conforming decoder
   * reads the DAC and follows it, and the same picture comes back whatever is
   * set.  What changes is how well the coder's statistics fit the image, and so
   * the size of the file.  B.2.4.3's defaults suit photographic data; an image
   * with an unusually flat or unusually busy DC channel does better elsewhere.
   *
   * L greater than U is refused with GIMG_ERR_INVALID, as is any value out
   * of the range its clause gives, rather than being clamped: a caller who
   * asked for conditioning a decoder would reject should hear about it here
   * and not from the decoder.
   * @{ */
  /** DC conditioning lower bound L, 0 to 15.  0 is both the default and a
   * legal value, so there is no sentinel to distinguish. */
  uint8_t jpeg_arith_dc_l;
  /** DC conditioning upper bound U, L to 15.  0 means B.2.4.3's default of 1,
   * which is why U cannot be set to 0 - a band from 0 to 0 is what L = U = 0
   * already says. */
  uint8_t jpeg_arith_dc_u;
  /** AC conditioning Kx, 1 to 63.  0 means B.2.4.3's default of 5. */
  uint8_t jpeg_arith_ac_k;
  /** @} */
  /** PNG row filter (11.2.4, filter method 0). GIMG_PNG_FILTER_ADAPTIVE (0,
   * default) chooses per row by the heuristic PNG 12.8 recommends; the other
   * values force one filter on every row, which is mainly useful for testing
   * that each of the five reconstructs. */
  uint8_t png_filter;
  /** How the PNG writer decides whether to store the image through a palette
   * (11.2.2, color type 3).
   *
   * The three values answer one question, which is worth naming because the
   * field looks at first like it answers two: **what happens when the palette
   * the frame arrived with no longer describes the picture.** Build a new one
   * (AUTO), write truecolor (NEVER), or refuse (KEEP). Those are the only
   * three outcomes there are. While an inherited palette still fits, all three
   * reuse it, so "preserve what arrived" is not a separate axis - it is what
   * every value already does.
   *
   * GIMG_PNG_PALETTE_AUTO (0, default) builds one when the image has no more
   * than 256 distinct colors and the palette form is the smaller file.  That
   * is a lossless choice and not color quantization: with 256 colors or
   * fewer there is exactly one palette that reproduces the image, so nothing
   * is decided about the picture - only about how it is stored.  An image with
   * more colors than that is written as truecolor, because reducing it would
   * be an image-processing decision and not a codec's.
   *
   * GIMG_PNG_PALETTE_NEVER refuses to build one, and writes truecolor.
   *
   * A frame that *arrived* as a palette image is written back through its own
   * palette under both of those, which preserves the entries and their order
   * rather than creating something new - but only while that palette still
   * describes the picture.  It need not: one pixel painted a color the table
   * does not hold is enough, and an APNG needs no edit at all, because a frame
   * is composited onto the canvas before it becomes a raster and compositing a
   * partly transparent entry produces a color that is in no palette.  When the
   * palette no longer fits, AUTO builds one that does and NEVER writes
   * truecolor; both are exact, so nothing about the picture is lost - only the
   * indices.
   *
   * GIMG_PNG_PALETTE_KEEP is for the caller who means those indices: it treats
   * the palette the file arrived with as a constraint and returns
   * GIMG_ERR_UNSUPPORTED, before writing anything, for an image that has left
   * it.  With no palette to keep it behaves as AUTO.  Ignored for non-PNG. */
  uint8_t png_palette;

  /** Whether the BMP writer may store an image through a palette.
   *
   * GIMG_BMP_PALETTE_AUTO (0, default) writes an indexed bitmap when the
   * image has no more than 256 distinct colors, is fully opaque, and the
   * indexed form is the smaller file - at the smallest depth that holds the
   * indices, 1, 4 or 8 bits.  Like the PNG writer's palette, that is a
   * lossless choice and not color quantization: with 256 colors or fewer
   * there is exactly one palette that reproduces the image, so nothing is
   * being decided about the picture, only about how it is stored.  Unlike
   * PNG's, the two sizes are arithmetic rather than a measurement, so both
   * forms need not be written to find out which is smaller.
   *
   * GIMG_BMP_PALETTE_NEVER writes 24- or 32-bit color always.  An image with
   * more than 256 colors, or with any transparency, is written that way
   * regardless: a BMP palette has no alpha, and reducing the colors would be
   * an image-processing decision and not a codec's.  Ignored for non-BMP. */
  uint8_t bmp_palette;

  /** Whether the BMP writer may run-length encode an indexed bitmap.
   *
   * GIMG_BMP_RLE_NEVER (0, default) writes the rows uncompressed.  That is
   * the default because an uncompressed BMP is the most widely readable image
   * there is, which is most of why the format is still worth writing;
   * `bmptopnm` refuses several of bmpsuite's RLE files, to name one reader in
   * reach of this repository.
   *
   * GIMG_BMP_RLE_AUTO writes BI_RLE8 or BI_RLE4 - whichever matches the depth
   * the image is being stored at - when the encoded rows come out smaller than
   * the plain ones.  Both are measured rather than assumed: RLE4's alternating
   * nibbles make it larger than RLE4's plain rows on most images that are not
   * synthetic, so it is written only where it actually wins.  RLE24 is not
   * reached from here; it needs bmp_allow_rle24, because it can only be
   * written in an OS/2 header.  Ignored for non-BMP. */
  uint8_t bmp_rle;

  /** Whether the BMP writer may store an indexed image at 2 bits per pixel.
   *
   * 0 (the default) uses 1, 4 or 8 bits, which is what the desktop Windows
   * API accepts.  2 bits per pixel is a Windows CE addition: it is read by
   * this codec and by little else, and an image that fits in four colors fits
   * in 1 or 4 bits as well, so writing one trades reach for a few bytes.
   *
   * 1 lets the depth chooser use it when the palette has three or four
   * entries.  A caller who knows what will read the file can have those bytes;
   * nobody gets them by accident.  Ignored for non-BMP. */
  uint8_t bmp_allow_2bit;

  /** Whether the BMP writer may use the OS/2 RLE24 encoding.
   *
   * 0 (the default) never writes it.  RLE24 exists only in an OS/2
   * BITMAPCOREHEADER2, where compression 4 means RLE24 and Windows reads the
   * same number as BI_JPEG - so a file carrying it is not a Windows BMP at
   * all, and handing one to a Windows reader is worse than handing it
   * something merely uncompressed.
   *
   * 1 lets a true-color image be written as an OS/2 bitmap with RLE24 when
   * the encoded rows come out smaller.  The header changes vocabulary with
   * it; that is not a side effect but the whole of what this option means.
   * Requires bmp_rle to be GIMG_BMP_RLE_AUTO as well: this says which
   * encodings are permitted, not that anything should be compressed.
   * Ignored for non-BMP. */
  uint8_t bmp_allow_rle24;

  /** Whether the BMP writer may use the OS/2 Huffman 1D encoding.
   *
   * 0 (the default) never writes it.  Like RLE24 it lives only in an OS/2
   * BITMAPCOREHEADER2 - compression 3 there is CCITT Group 3 one-dimensional
   * coding, where a Windows reader sees BI_BITFIELDS - so a file carrying it
   * is not a Windows BMP, and of the decoders reachable from here only bmplib
   * reads one.
   *
   * 1 lets a two-colour image be written that way when the encoded stream
   * comes out smaller than the packed rows, which for large flat areas it
   * comfortably is.  Requires bmp_rle to be GIMG_BMP_RLE_AUTO as well: this
   * says which encodings are permitted, not that anything should be
   * compressed.  Ignored for non-BMP. */
  uint8_t bmp_allow_huffman;

  /** Whether the BMP writer wraps a whole JPEG or PNG as the pixel data.
   *
   * GIMG_BMP_WRAPPER_NONE (0, the default) writes pixels.  The wrapper forms
   * exist so a BMP can carry an already-compressed image, and were meant for
   * spooling to printers rather than for interchange: most readers refuse
   * them, and every decoder reachable from here except this one does.  A
   * caller who wants a JPEG can save a JPEG, which is why nothing reaches for
   * these on its own.
   *
   * GIMG_BMP_WRAPPER_JPEG and GIMG_BMP_WRAPPER_PNG write that format's stream
   * as the pixel data, with biCompression saying which.  The payload is
   * produced by this library's own codec for that format, so its own save
   * options do not reach it - a wrapper is a container choice, and the picture
   * inside it is written at that codec's defaults.  Ignored for non-BMP. */
  uint8_t bmp_wrapper;

  /** Whether the BMP writer stores rows top to bottom.
   *
   * 0 (the default) writes them bottom-up with a positive biHeight, which is
   * the layout every reader handles.  1 writes them top-down with a negative
   * biHeight, which is legal from BITMAPINFOHEADER onwards and is what a
   * caller wants when something downstream reads the file as a memory-mapped
   * framebuffer.  It is refused together with GIMG_BMP_RLE_AUTO, because the
   * format does not allow compression and top-down rows together - an RLE
   * stream's end-of-line walks one way only.  Ignored for non-BMP. */
  uint8_t bmp_top_down;

  /** Whether the GIF writer stores rows in the four-pass interlaced order
   * (89a 20).
   *
   * 0 (the default) writes them top to bottom.  1 interlaces them, which lets
   * a reader show a coarse version of the picture before the whole file has
   * arrived - the reason the format has it, and worth little now that files
   * arrive faster than they are looked at.  It changes no pixel either way.
   * Ignored for non-GIF. */
  uint8_t gif_interlace;

  /** What the GIF writer does with a pixel that is neither fully opaque nor
   * fully transparent.
   *
   * GIF has one bit of transparency: a single palette index is designated
   * transparent and every other pixel is opaque (89a 23).  There is no way to
   * store a half-covered edge, so an alpha of 128 cannot be written, only
   * decided about - and which way to decide is the caller's business, not the
   * codec's.
   *
   * 0 (the default) refuses such a raster with GIMG_ERR_UNSUPPORTED rather
   * than choosing silently.  A value of 1 to 255 is a threshold: alpha at or
   * above it becomes opaque, below it becomes the transparent index.  128 is
   * the usual choice.  Fully opaque and fully transparent pixels are written
   * the same way whatever this says.  Ignored for non-GIF. */
  uint16_t gif_alpha_threshold;

  /** How many times a written GIF animation repeats, overriding the document.
   *
   * Written as the NETSCAPE2.0 Application Extension that every decoder reads
   * for this (89a 26 describes the block; the loop count inside it is a
   * convention, not part of the specification).
   *
   * **This is an override, not the source.** The count normally comes from
   * gimg_doc_set_loop_count(), so a loaded animation keeps the count it
   * declared without the caller carrying it across.  A non-zero value here
   * wins; zero - the default - means the caller did not ask and the document
   * answers.  Zero cannot mean "repeat forever" here because it cannot also
   * mean "not set"; say that on the document instead, which has a spelling for
   * both (a count of 0, or no count at all).
   *
   * A document declaring no count at all gets no NETSCAPE2.0 block, which is a
   * different instruction from a count of zero: browsers play such a file
   * once.  Ignored for non-GIF. */
  uint16_t gif_loop_count;

  /** TIFF: how the strips are compressed.
   *
   * GIMG_TIFF_COMPRESS_NONE (0, the default) stores them, which is what the
   * format's own default is and what a caller who chose TIFF for an
   * uncompressed archive master expects. The other three are one option
   * away and all lossless: PackBits is the format's own trivial run-length
   * coding, LZW is what most TIFF writers use, and Deflate is the smallest.
   * Ignored for non-TIFF. */
  uint8_t tiff_compression;
  /** TIFF: horizontal differencing before compression (Predictor, 317).
   *
   * 0 and 1 both mean none, which is the default. 2 subtracts each sample
   * from the one a pixel to its left, which costs nothing and usually
   * shrinks a photograph markedly under LZW or Deflate.
   *
   * 2 is written with GIMG_TIFF_COMPRESS_LZW and GIMG_TIFF_COMPRESS_DEFLATE
   * only, the compressions TIFF readers undo it under (TIFF 6.0 section 14
   * ties it to LZW; libtiff applies it under LZW and Deflate and ignores
   * the tag under any other). With NONE or PACKBITS the save is refused
   * with GIMG_ERR_UNSUPPORTED and one GIMG_DIAG_ERROR in
   * GIMG_Save_Report.diagnostics saying so: such a file would read back as
   * its differences. Any value above 2 is refused with
   * GIMG_ERR_INVALID. Ignored for non-TIFF. */
  uint8_t tiff_predictor;
  /** TIFF: write the file big-endian ("MM") rather than little ("II").
   *
   * Both are the format, equally, and a reader that cannot take either is
   * broken; this exists because saying so is cheap and because a round trip
   * through both orders is the sharpest test a byte-order-agnostic reader
   * has. 0, the default, writes "II". Ignored for non-TIFF. */
  uint8_t tiff_big_endian;
  /** TIFF: classic TIFF or BigTIFF.
   *
   * GIMG_TIFF_BIG_AUTO (0, the default) writes version 43 only when an offset
   * does not fit in 32 bits, and version 42 otherwise. A small file saved
   * this way comes back as classic TIFF. GIMG_TIFF_BIG_FORCE always writes
   * version 43. GIMG_TIFF_BIG_CLASSIC always writes version 42, and returns
   * GIMG_ERR_LIMIT when an offset does not fit. Any other value is
   * GIMG_ERR_INVALID. Ignored for non-TIFF. */
  uint8_t tiff_bigtiff;
  /** TIFF: rows in one strip. 0, the default, picks a number that puts about
   * eight kilobytes in each - libtiff's own rule, and for the same reason: a
   * strip is the unit a reader has to hold at once. Any other value is the
   * rows wanted, and one at least a page's height writes that page as one
   * strip. Ignored for non-TIFF. */
  uint32_t tiff_rows_per_strip;

  /** How the ICO/CUR writer encodes each entry's payload.
   *
   * GIMG_ICO_PAYLOAD_AUTO (0, default) writes a PNG when either dimension is
   * greater than 128, when the source has non-trivial alpha, or when its
   * colour info states a profile or a colour model under a metadata_policy
   * that keeps colour (a DIB entry has no colour fields), and a DIB
   * otherwise. GIMG_ICO_PAYLOAD_DIB and GIMG_ICO_PAYLOAD_PNG force one kind
   * for every entry; a DIB entry's colour is reported dropped. Ignored for
   * non-ICO. */
  uint8_t ico_payload;

  /** WebP: which compressor. GIMG_WEBP_COMPRESS_LOSSLESS (0, default / AUTO)
   * writes VP8L. GIMG_WEBP_COMPRESS_LOSSY writes a VP8 keyframe, and a
   * non-opaque picture also writes an ALPH chunk. Ignored for non-WebP. */
  uint8_t webp_lossless;

  /** WebP: encoder effort, 0–9. Lossless: higher may apply subtract-green
   * (effort >= 1) and the later VP8L passes. Lossy: selects the quantizer,
   * coarser at 0. Effort 4 is index 26, the single-segment index cwebp
   * writes at quality 75. Default when options is NULL is 4; a present
   * options struct with this field left 0 means effort 0. Ignored for
   * non-WebP. */
  uint8_t webp_effort;

  /** WebP: 1 preserves RGB samples under fully transparent pixels (libwebp
   * `-exact`). 0 (default) clears them, which usually shrinks the file.
   * Ignored for non-WebP. */
  uint8_t webp_exact;

  /** JPEG and TIFF: what a CMYK raster whose `cmyk_polarity` is
   * GCOL_CMYK_POLARITY_UNKNOWN holds. **GIMG_CMYK_UNSTATED_NO_INK** (0,
   * default): 0 is no ink and full scale a solid, as
   * GCOL_CMYK_POLARITY_REFLECTION says; that is what a TIFF separated page
   * holds (TIFF 6.0 section 16, DotRange's default) and what Pillow and
   * ImageMagick hold a CMYK image as in memory, an Adobe JPEG's included,
   * whose stored samples they read as the complement. The JPEG writer
   * complements such a raster and the TIFF writer writes it as it stands.
   * **GIMG_CMYK_UNSTATED_FULL_INK** (1): 0 is full ink, the Adobe
   * convention a JPEG stores and GCOL_CMYK_POLARITY_INK says; the JPEG
   * writer writes it as it stands and the TIFF writer complements it. Either
   * way the two writers write the same picture, and each reads back as it.
   * A raster that states its polarity is not affected. Any other value is
   * refused with GIMG_ERR_INVALID, whatever the format. Until 2026-11-30
   * each writer took an unstated polarity to be its own file's convention,
   * so one raster was opposite pictures as JPEG and as TIFF. */
  uint8_t cmyk_unstated;

  /** Zero; room to grow. A byte other than zero is refused with
   * GIMG_ERR_INVALID and a GIMG_DIAG_ERROR in the save report naming it
   * (until 2026-11-30 it was ignored). */
  uint8_t _reserved[3];

  /** Resource limits for this save, or NULL. Only GIMG_Limits.max_memory is
   * read: a writer is handed a raster that already exists, so the pixel,
   * frame, metadata and chunk caps, which bound what a file can make a reader
   * allocate, are ignored here. NULL uses the limits the document remembers
   * from its load, and a document built in memory the library's defaults (a
   * zero max_memory is GIMG_DEFAULT_MAX_MEMORY; GIMG_LIMIT_NONE lifts the
   * cap). A struct that is present overrides the remembered limits, zero
   * fields included. See gimg_doc_save(). */
  const GIMG_Limits * limits;
} GIMG_Save_Options;

/** GIMG_Save_Options.struct_magic. */
#define GIMG_SAVE_OPTIONS_MAGIC 0x47494D04u

/**
 * @brief A GIMG_Save_Options initialiser, for a declaration: the header
 * set, every other field zero, its default. Set the fields you want
 * afterwards.
 */
#define GIMG_SAVE_OPTIONS_INIT                                                 \
  GIMG_STRUCT_HEADER_INIT(GIMG_Save_Options, GIMG_SAVE_OPTIONS_MAGIC)

/**
 * @brief Initialise save options: the header, and every other field zero, its
 * default. A call handed a GIMG_Save_Options not made by this or by
 * GIMG_SAVE_OPTIONS_INIT returns GIMG_ERR_INVALID (see
 * \ref GIMG_STRUCT_HEADER_INIT).
 * @param options Struct to initialise, or NULL (nothing is done).
 * @param struct_size `sizeof *options` as the caller compiled it; the
 *   gimg_save_options_default() macro passes it.
 */
GIMG_API void gimg_save_options_init(
    GIMG_Save_Options * options, size_t struct_size);

/** @brief gimg_save_options_init() with the caller's `sizeof`. */
#define gimg_save_options_default(options)                                     \
  gimg_save_options_init((options), sizeof *(options))

/** @name WebP compressor choice
 * @{ */
#define GIMG_WEBP_COMPRESS_LOSSLESS 0u ///< VP8L (default / AUTO).
#define GIMG_WEBP_COMPRESS_LOSSY 1u    ///< VP8 keyframe. Non-opaque input adds ALPH.
/** @} */

/** @name TIFF compression (TIFF 6.0 sections 9 and 13)
 *
 * Every one of these is lossless. The format's lossy option is JPEG, which
 * this codec reads and does not write.
 * @{ */
#define GIMG_TIFF_COMPRESS_NONE 0u     ///< Store the strips. The default.
#define GIMG_TIFF_COMPRESS_PACKBITS 1u ///< PackBits (section 9).
#define GIMG_TIFF_COMPRESS_LZW 2u      ///< LZW (section 13).
#define GIMG_TIFF_COMPRESS_DEFLATE 3u  ///< Deflate, the smallest of the four.
/** @} */

/** @name What an unstated CMYK polarity means on save
 * (GIMG_Save_Options.cmyk_unstated)
 * @{ */
/** 0 is no ink, as GCOL_CMYK_POLARITY_REFLECTION (the default). */
#define GIMG_CMYK_UNSTATED_NO_INK 0u
/** 0 is full ink, as GCOL_CMYK_POLARITY_INK (the Adobe JPEG convention). */
#define GIMG_CMYK_UNSTATED_FULL_INK 1u
/** @} */

/** @name TIFF container (classic or BigTIFF)
 *
 * Zero is automatic, so a default ::GIMG_Save_Options writes classic
 * TIFF for every file whose offsets fit in 32 bits.
 * @{ */
#define GIMG_TIFF_BIG_AUTO 0u    ///< Version 43 only when a 32-bit offset does not fit.
#define GIMG_TIFF_BIG_FORCE 1u   ///< Always write BigTIFF (version 43).
#define GIMG_TIFF_BIG_CLASSIC 2u ///< Always write classic TIFF. GIMG_ERR_LIMIT if it does not fit.
/** @} */

/** @name PNG row filters (PNG 9.2, Table 9.1)
 * @{ */
#define GIMG_PNG_FILTER_ADAPTIVE 0u ///< Choose per row (PNG 12.8). Default.
#define GIMG_PNG_FILTER_NONE 1u     ///< Filter type 0 on every row.
#define GIMG_PNG_FILTER_SUB 2u      ///< Filter type 1 on every row.
#define GIMG_PNG_FILTER_UP 3u       ///< Filter type 2 on every row.
#define GIMG_PNG_FILTER_AVERAGE 4u  ///< Filter type 3 on every row.
#define GIMG_PNG_FILTER_PAETH 5u    ///< Filter type 4 on every row.
/** @} */

/** @name PNG palette creation (PNG 11.2.2, color type 3)
 * @{ */
#define GIMG_PNG_PALETTE_AUTO 0u  ///< Build one when it is lossless and smaller. Default.
#define GIMG_PNG_PALETTE_NEVER 1u ///< Never build one for a raster that had none.
#define GIMG_PNG_PALETTE_KEEP 2u  ///< Refuse an image that has left the palette it arrived with.
/** @} */

/**
 * @brief Save report (warnings, bytes written, etc.).
 */
typedef struct {
  uint32_t struct_size;  ///< Header; see \ref GIMG_STRUCT_HEADER_INIT.
  uint32_t struct_magic; ///< Header: ::GIMG_SAVE_REPORT_MAGIC.
  /** Bytes the save actually wrote; filled whenever the report is accepted. */
  size_t bytes_written;
  /**
   * Where the save reports what it could not carry into the file.  NULL (the
   * default the initialisers set) asks for nothing; otherwise it must
   * point to a GIMG_Diagnostics the caller has initialized, and a save that
   * succeeds appends to it one GIMG_DIAG_WARNING for each kind of metadata the
   * document holds, the file does not, and the metadata policy did not ask to
   * remove.  A report not made by its initialiser is refused with
   * GIMG_ERR_INVALID before this pointer is read.
   *
   * The sentence is in `recommended_action` ("XMP dropped: the BMP format has
   * no XMP"), the writer's codec name in `codec_name`, and `offset` and
   * `chunk_or_tag_id` are zero. The kinds are Exif, XMP, ICC profile,
   * resolution, description, additional comments, text fields,
   * format-specific metadata, loop count, frame delays, cursor hotspot, item
   * roles, items, background color, pixel aspect ratio, frame disposal and
   * frame blending, and the alpha channel of a picture saved to a format without
   * one (below); and one more, not a loss, when a thumbnail had to be
   * written in another form than it came in ("Thumbnail form changed: ...",
   * a JPEG's Exif thumbnail in TIFF TechNote 2's form, which Exif does not
   * define). @ref api_options_save_loss "What a save could not carry"
   * has the table of what each
   * writer carries, and which limits of a format are reported in the
   * writer's own words. A save that fails appends no warning; a save a
   * writer refuses because the format has no form for what it was given, or
   * for an option value or a pair of options it does not write (the cases
   * \ref api_options_save_refusals "Why a save was refused" lists), appends one GIMG_DIAG_ERROR
   * saying what, with the writer's codec name, beside the result it returns
   * (GIMG_ERR_UNSUPPORTED for all but the few that section names).
   *
   * One more warning is not metadata: "Alpha dropped: ..." when the writer's
   * format has no alpha channel (JPEG, and the BI_JPEG payload of a BMP) and
   * some pixel of the picture written is not fully opaque; an RGBA raster
   * whose every pixel is opaque loses nothing and says nothing. No metadata
   * policy removes it. Like every warning here it is informational and the
   * save still succeeds with the same result.
   *
   * A load fills a GIMG_Diagnostics passed to gimg_doc_load() with the rules
   * it found broken and the recoveries it made, and a decode fills
   * GIMG_Decode_Options.diagnostics with its recoveries.  When a save decodes
   * an item that holds no raster, that decode reports nothing here.
   */
  GIMG_Diagnostics * diagnostics;
  uint8_t _reserved[8]; ///< Zero; room to grow.
} GIMG_Save_Report;

/** GIMG_Save_Report.struct_magic. */
#define GIMG_SAVE_REPORT_MAGIC 0x47494D05u

/**
 * @brief A GIMG_Save_Report initialiser, for a declaration: the header
 * set, every other field zero, its default. Set the fields you want
 * afterwards.
 */
#define GIMG_SAVE_REPORT_INIT                                                  \
  GIMG_STRUCT_HEADER_INIT(GIMG_Save_Report, GIMG_SAVE_REPORT_MAGIC)

/**
 * @brief Initialise a save report: the header, and every other field zero, its
 * default. A call handed a GIMG_Save_Report not made by this or by
 * GIMG_SAVE_REPORT_INIT returns GIMG_ERR_INVALID (see
 * \ref GIMG_STRUCT_HEADER_INIT).
 * @param report Struct to initialise, or NULL (nothing is done).
 * @param struct_size `sizeof *report` as the caller compiled it; the
 *   gimg_save_report_default() macro passes it.
 */
GIMG_API void gimg_save_report_init(
    GIMG_Save_Report * report, size_t struct_size);

/** @brief gimg_save_report_init() with the caller's `sizeof`. */
#define gimg_save_report_default(report)                                       \
  gimg_save_report_init((report), sizeof *(report))

/**
 * @brief Save a document to a stream in the named format.
 *
 * @param doc The document. Its item 0 supplies the pixels: the raster
 *   attached to it when there is one, otherwise the writer decodes the item
 *   itself, whichever codec loaded the document.
 *
 *   What becomes of the items after it is the format's to say, and they do
 *   not agree. PNG writes them as the frames of an APNG, GIF as the frames
 *   of an animation, and WebP as ANMF frames of the rectangle that
 *   changed; TIFF writes each as a page, and a GIMG_ITEM_LEVEL item as a
 *   reduced-resolution level of its page; ICO writes each GIMG_ITEM_IMAGE and
 *   GIMG_ITEM_ALTERNATE item as an entry; JPEG writes item 1
 *   as the Exif thumbnail, a JPEG's JFIF and JFXX thumbnails with the APP0
 *   segments that hold them, and ignores the
 *   rest; BMP writes item 0 alone and returns GIMG_OK, because the usual way
 *   to ask for one frame of an animation as a BMP is to hand the whole
 *   animation over, and refusing that would be worse than dropping the frames
 *   the format cannot hold. The save report's diagnostics name the items a
 *   writer left out (see GIMG_Save_Report).
 * @param stream Destination, opened for output.
 * @param format_name The name of a registered codec, as gimg_codec_name()
 *   reports it: "bmp", "gif", "ico", "jpeg", "png", "tiff" or "webp".
 * @param options May be NULL for the defaults; see @ref api_options.
 * @param report May be NULL, which asks for nothing back: every writer then
 *   saves exactly as it would with a default report. Otherwise its
 *   bytes_written is set (the file size on success) and its diagnostics, when
 *   set, receive the metadata-loss warnings described at GIMG_Save_Report,
 *   or, when a writer refuses the save for something the format cannot
 *   hold, the one error that says what. Room for every entry the save could
 *   append is made in that list before the writer runs, so a list that
 *   cannot grow fails the save with GIMG_ERR_OOM before a byte is written,
 *   rather than leave it short after.
 * @return GIMG_OK; GIMG_ERR_UNSUPPORTED when the raster's pixel format is one
 *   the named codec cannot write, or when no codec has that name;
 *   GIMG_ERR_CORRUPT when @p options asks for a metadata policy that edits
 *   Exif (GIMG_META_STRIP_GPS, GIMG_META_NORMALIZE_EXIF) and the document's
 *   Exif cannot be parsed - the save reports rather than silently leaving the
 *   policy unapplied; GIMG_ERR_LIMIT when the save would hold more than
 *   GIMG_Limits.max_memory at once (see below);
 *   GIMG_ERR_INVALID, with nothing written and @p report untouched, when
 *   @p options, its `limits` or @p report was not made by its initialiser
 *   (see \ref GIMG_STRUCT_HEADER_INIT); GIMG_ERR_INVALID, with nothing
 *   written and one GIMG_DIAG_ERROR in the report's diagnostics naming the
 *   field, when a field of @p options holds a value it does not define, for
 *   every format (see GIMG_Save_Options);
 *   GIMG_ERR_INVALID, with nothing written, for a null @p doc, @p stream or
 *   @p format_name, or an input @p stream (GIMG_ERR_INTERNAL and
 *   GIMG_ERR_UNSUPPORTED until 2026-11); GIMG_ERR_INVALID, with nothing
 *   written, for an item the format needs pixels from that has none: no
 *   raster attached and nothing coded behind it to decode (see
 *   gimg_item_decode()). Until 2026-11 such a document was
 *   GIMG_ERR_FORMAT from BMP, PNG and TIFF and GIMG_ERR_UNSUPPORTED from the
 *   others.
 *
 * **Memory.** A save is held to the live total of its own allocations, as a
 * load is, under GIMG_Save_Options::limits when @p options carries it, and
 * otherwise under the limits the document was loaded with. A document built
 * in memory remembers none and is held to the default, GIMG_DEFAULT_MAX_MEMORY;
 * a caller saving a larger file passes limits with GIMG_LIMIT_NONE or a cap
 * that fits. Counted: every writer's working buffers, the file composed in
 * memory before it is handed to the stream, the straight copies a
 * premultiplied raster is saved through, an item decoded for the save because
 * it holds no raster, and the growth of a memory stream used as @p stream.
 * Not counted: the document and its rasters, which exist before the call. A
 * save that passes the cap returns GIMG_ERR_LIMIT and leaves @p stream
 * untouched: GIF and PNG always compose the file in a memory stream and hand
 * it over when it is complete, BMP, JPEG and TIFF do so whenever a cap is in
 * force (an uncapped save is not held twice), and ICO and WebP build the
 * whole file before their single write, so a refusal never leaves a partial
 * file behind. Only max_memory is read from the limits; the other fields bound
 * what a reader allocates and are ignored by a save.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_save(const GIMG_Doc * doc, GIMG_Stream * stream,
    const char * format_name, const GIMG_Save_Options * options,
    GIMG_Save_Report * report);

/**
 * @brief JPEG chroma upsampling method (decode only).
 * @see api_options
 */
/** Codec default, which is FANCY.  Zero so that a default
 * GIMG_Decode_Options decodes exactly as a NULL one does - see below. */
#define GIMG_JPEG_CHROMA_UPSAMPLE_DEFAULT 0
#define GIMG_JPEG_CHROMA_UPSAMPLE_FANCY  1  /**< Triangle filter (smooth). */
#define GIMG_JPEG_CHROMA_UPSAMPLE_SIMPLE  2  /**< Box filter (replicate). */

/** @name GIF background colour (89a 18 and 23)
 *
 * What the decoder puts where no frame has drawn: the screen before the first
 * frame, and the rectangle disposal method 2 asks to have cleared.
 *
 * The two values are "what a browser shows" and "what the specification says".
 * They are different, and which one a caller wants depends on what they are
 * building rather than on which is correct.  See \ref format_gif "GIF" -
 * "The background colour" - for the measurements behind that, including why
 * neither setting makes this decoder agree with ImageMagick or Pillow.
 * @{ */
/** Leave it transparent.  The default, and what browsers do. */
#define GIMG_GIF_BACKGROUND_TRANSPARENT 0u
/** Paint the colour the Background Color Index names, as 89a 18 and 23 say. */
#define GIMG_GIF_BACKGROUND_PAINT 1u
/** @} */

/** @name What an animation keeps between decodes (GIMG_Decode_Options.anim_keep)
 *
 * GIF, APNG and animated WebP draw a frame over what the frames before it left,
 * so a document keeps canvases between decodes to start from: checkpoints every
 * ceil(sqrt(N)) frames, and with ::GIMG_ANIM_BACKWARD_WINDOW the window.  This
 * is the most those may hold together, as a share of the `max_memory` of the
 * decode that takes one.
 * @{ */
/** A quarter of `max_memory`: the default. */
#define GIMG_ANIM_KEEP_DEFAULT 0u
/** Nothing: no checkpoint and no window is kept (a forward walk's one canvas
 * still is, see GIMG_Decode_Options.anim_keep). */
#define GIMG_ANIM_KEEP_NONE 255u
/** The largest share, in percent; 1 to this are a percentage of `max_memory`. */
#define GIMG_ANIM_KEEP_MAX_PERCENT 100u
/** @} */

/** @name How a decode that steps backwards is served (GIMG_Decode_Options.anim_backward)
 * @{ */
/** No decode draws more than ceil(sqrt(N)) frames, in any order, and nothing
 * but the checkpoints is kept: a reverse walk of N frames draws about
 * N (k + 1) / 2 frames, k = ceil(sqrt(N)).  The default. */
#define GIMG_ANIM_BACKWARD_BOUNDED 0u
/** A decode that draws up from a checkpoint also keeps the canvases between
 * that checkpoint and its frame (at most k - 1, the window), so each decode
 * of a reverse walk after it draws one frame: about 2N in all, for up to
 * twice the checkpoints' memory. */
#define GIMG_ANIM_BACKWARD_WINDOW 1u
/** @} */

/** GIMG_Decode_Options.jpeg_requantized: a component whose quantization
 * table changed between its scans takes the one of its first scan. */
#define GIMG_JPEG_REQUANTIZED_FIRST 0u
/** GIMG_Decode_Options.jpeg_requantized: it takes the one of its last. */
#define GIMG_JPEG_REQUANTIZED_LAST 1u
/** GIMG_Decode_Options.jpeg_requantized: what each scan codes of its
 * coefficients is dequantized by the table in force at that scan. */
#define GIMG_JPEG_REQUANTIZED_PER_SCAN 2u

/** @name The canvas of a grayscale APNG (GIMG_Decode_Options.png_gray_canvas)
 * @{ */
/** Gray with alpha (RGBA rasters, every channel the gray) for a file whose
 * frames can leave the canvas transparent, as the APNG extension composes:
 * the output buffer starts transparent black and dispose_op BACKGROUND
 * clears to it. The default; image-rs's reading. */
#define GIMG_PNG_GRAY_CANVAS_ALPHA 0u
/** Gray with no alpha (GRAY8/GRAY16): where the extension leaves the canvas
 * transparent it reads opaque black. Pillow's reading. */
#define GIMG_PNG_GRAY_CANVAS_OPAQUE 1u
/** @} */

/** @name An sRGB chunk beside cHRM or gAMA (GIMG_Decode_Options.png_srgb_chrm_gama)
 * @{ */
/** The sRGB chunk is the description and cHRM and gAMA are ignored, as PNG
 * Third Edition 4.3 Table 1 ranks them (sRGB 3, cHRM and gAMA 4). The
 * default. */
#define GIMG_PNG_SRGB_CHRM_GAMA_IGNORE 0u
/** cHRM and gAMA state their halves over the sRGB chunk, which states the
 * rest: ImageMagick's reading. */
#define GIMG_PNG_SRGB_CHRM_GAMA_APPLY 1u
/** @} */

/**
 * @brief Decode options.
 * @see api_options
 */
typedef struct {
  uint32_t struct_size;  ///< Header; see \ref GIMG_STRUCT_HEADER_INIT.
  uint32_t struct_magic; ///< Header: ::GIMG_DECODE_OPTIONS_MAGIC.
  const GIMG_Limits * limits; ///< Resource limits, or NULL for none.
  /** JPEG: chroma upsampling when decoding 4:2:0/4:2:2.
   * GIMG_JPEG_CHROMA_UPSAMPLE_DEFAULT (0), FANCY (1) or SIMPLE (2).
   * DEFAULT means FANCY, so passing a default GIMG_Decode_Options and
   * passing NULL select the same filter.  SIMPLE deliberately does not live
   * at zero: when it did, a default struct quietly decoded with a different
   * filter than passing no options at all.  Any other value is refused with
   * GIMG_ERR_INVALID before anything is decoded, whatever the format. */
  uint8_t jpeg_chroma_upsampling;
  /** JPEG decode-to precision: the depth the raster comes back at.
   *
   * 0 (default) is the file's own precision - 8 bits comes back as GRAY8 or
   * RGBA8, and 12 or 16 as GRAY12/GRAY16 or RGBA12/RGBA16.  8, 12 or 16 names
   * a depth to restate it at instead, through the same conversion
   * gimg_ops_convert_bit_depth performs, so this option saves a step rather
   * than reaching anything a caller could not reach itself.
   *
   * This is the reading counterpart of GIMG_Save_Options::jpeg_precision, but
   * it is not bounded the same way.  T.81 Table B.2 allows only 8 and 12 in a
   * DCT-based *frame*, which is why the writer refuses 16 there; that
   * constrains what a file may say and not what a caller may ask for, and
   * widening an 8-bit image to 16 is exact.  So all three are accepted here.
   *
   * Any other value is refused with GIMG_ERR_INVALID, before anything is
   * decoded and whatever the format.  It is not ignored: ignoring it is what
   * this field did before it was implemented, and a caller who writes 10 has
   * a misunderstanding that silence does not fix.
   *
   * Applies to every JPEG process - sequential, progressive, lossless and
   * hierarchical - and to its thumbnail items, so that one document
   * does not hand back two different depths.  Ignored for non-JPEG. */
  uint8_t jpeg_precision;
  /** GIF: what goes where no frame has drawn.
   *
   * GIMG_GIF_BACKGROUND_TRANSPARENT (0, default) leaves the logical screen
   * empty and clears disposal method 2 to transparent, which is what every
   * browser does and what the animations in the wild were authored against.
   *
   * GIMG_GIF_BACKGROUND_PAINT paints the colour the Background Color Index
   * names (89a 18), and restores that colour for disposal method 2 (89a 23) -
   * the literal reading of the specification.  It has no effect on a file with
   * no Global Color Table, where 89a 18 says the index is to be ignored, or
   * whose index is past that table: there, as without it, the screen starts
   * transparent and disposal 2 clears to transparent.
   *
   * Painting it is lossy in one direction: it makes every such GIF opaque, and
   * a caller who wanted the alpha cannot recover it afterwards.  That is why
   * the default is the other one - the colour is reported by
   * gimg_doc_background_color() whichever is set, so compositing over it later
   * is always available.
   *
   * **Turning it on does not make this decoder match another one.**  Of the
   * decoders measured, ImageMagick honours 89a 18 but not 89a 23 and Pillow
   * the reverse; neither does both, so neither setting reproduces either of
   * them exactly.  \ref format_gif "GIF" has the table.  Any other value is
   * refused with GIMG_ERR_INVALID before anything is decoded, whatever the
   * format. */
  uint8_t gif_background;
  /** Refuse a damaged file rather than recover from it.
   *
   * 0 (default): where a decoder meets damage it has a defined way round -
   * entropy-coded data that stops inside the last block of a JPEG scan, a
   * TIFF strip that holds fewer rows than it should, a palette index past the
   * palette, and the rest of the list in \ref api_options_decode_diagnostics
   * "What a decode or a load recovers from" -
   * it recovers as described there and the decode succeeds.  When
   * @ref diagnostics is set, every such recovery appends one
   * GIMG_DIAG_WARNING to it.
   *
   * 1: every one of those recoveries is a failure instead.  The decode
   * stops at the first it meets and returns no raster and the result its
   * GIMG_Diagnostic.cause names - GIMG_ERR_CORRUPT for damage,
   * GIMG_ERR_UNSUPPORTED for a valid file the model cannot hold - and, when
   * @ref diagnostics is set, appends one GIMG_DIAG_ERROR saying which
   * recovery it would have made.  This also overrides jpeg_zero_fill_truncated_scans.  Any other
   * value is refused with GIMG_ERR_INVALID.
   *
   * What a decoder refuses whatever this says is refused either way; this
   * only decides the cases it would otherwise have recovered.  It has no
   * effect on gimg_doc_load(), whose own recoveries GIMG_Load_Options.strict
   * decides, with the same values and the same refusal. */
  uint8_t strict;
  /** JPEG: decode a scan whose entropy-coded data runs out as though it went
   * on with zero bits.
   *
   * 0 (default) refuses such a scan with GIMG_ERR_CORRUPT unless it runs out
   * inside the last block of the scan, which is recovered and reported
   * whatever this says.  1 makes the Huffman bit reader of a progressive
   * frame, or of a sequential frame coded as several scans (in a
   * hierarchical sequence too), return zero bits once a scan's data is used
   * up, and decode a bit pattern that matches no code as the symbol 0, for
   * the rest of that scan - libjpeg's "premature end of data segment"
   * behaviour.  The picture is the full size and whatever the missing bits
   * leave of it; a scan with no data at all is still refused.  Single-scan
   * sequential frames, lossless frames and arithmetic-coded scans are not
   * affected.  Each scan it fills is reported as a GIMG_DIAG_WARNING.  It was
   * the environment variable GIMG_JPEG_RECOVER_STUFF_ZERO, which the library
   * no longer reads.
   *
   * GIMG_Decode_Options.strict overrides it: under strict the first scan
   * that would be filled fails the decode.  Any value other than 0 or 1 is
   * refused with GIMG_ERR_INVALID.  Ignored for non-JPEG. */
  uint8_t jpeg_zero_fill_truncated_scans;
  /** JPEG, hierarchical: whether a non-differential DCT frame is clamped
   * before it becomes the reference the frames after it are added to.
   *
   * 0 (default) clamps it to 0..2^P - 1, as T.81 says: Annex J decodes a
   * non-differential frame by Annex F or G, and A.3.1 and F.2.1.5 end that
   * decoding with "an inverse level shift ... and clamping the results to
   * the range 0 to 2^P - 1".
   *
   * 1 keeps the reconstruction unclamped until the sequence is complete,
   * which is what the ISO reference codec (the only other implementation of
   * Annex J at hand) does, and what its encoder differences against: where
   * its base frame undershoots to -9, the two readings of the same file end
   * nine apart. Files that codec wrote decode as it decodes them only with
   * 1, where a base frame leaves the sample range.
   *
   * Nothing else differs, and a sequence whose non-differential DCT frames
   * stay within range decodes the same either way. Any value other than 0
   * or 1 is refused with GIMG_ERR_INVALID, before anything is decoded and
   * whatever the format. Ignored for non-JPEG and for every other JPEG. */
  uint8_t jpeg_hierarchical_unclamped;
  /** JPEG: which quantization table dequantizes a component whose table was
   * changed between two of its own scans (a progressive frame; T.81 B.2.2
   * and B.2.4 forbid it, and the decode reports it as damage, which strict
   * refuses).
   *
   * ::GIMG_JPEG_REQUANTIZED_FIRST (0, default) takes the one in force at the
   * component's first scan, which is libjpeg's reading (djpeg, and what is
   * built on it). ::GIMG_JPEG_REQUANTIZED_LAST takes the one in force at its
   * last scan, which is stb_image's, Go image/jpeg's and image-rs
   * jpeg-decoder's. ::GIMG_JPEG_REQUANTIZED_PER_SCAN is libavcodec's (ffmpeg):
   * each scan's part of a coefficient - its first bits, or a refinement's one
   * - is dequantized by the table in force at that scan. libavcodec reads
   * neither arithmetic coding nor a hierarchical sequence's differential
   * frames; the same rule is applied to those.
   *
   * A table changed between the scans of different components, or after a
   * component's last scan, is legal and read the same under either value:
   * each component takes the table in force at its own scans, in a
   * hierarchical sequence's frames as in any other. Any value other than 0,
   * 1 or 2 is refused with GIMG_ERR_INVALID before anything is decoded,
   * whatever the format. Ignored for non-JPEG. */
  uint8_t jpeg_requantized;
  /** GIF, APNG, animated WebP: the most the canvases a document keeps between
   * decodes - the checkpoints, and the window of ::GIMG_ANIM_BACKWARD_WINDOW -
   * may hold together, as a share of this decode's `max_memory`.
   *
   * ::GIMG_ANIM_KEEP_DEFAULT (0) is a quarter, so that what a document keeps
   * is never most of what one decode may use.  1 to
   * ::GIMG_ANIM_KEEP_MAX_PERCENT (100) is that percentage, rounded down to a
   * byte; with `max_memory` ::GIMG_LIMIT_NONE there is no ceiling.
   * ::GIMG_ANIM_KEEP_NONE keeps no checkpoint and no window: every decode
   * that is not one frame past the last starts from frame 0.  The canvas the
   * last decode ended on, which a forward walk starts from, is kept whatever
   * this says; it is one canvas, under the decode's cap like every block.
   * A canvas is only ever taken when the cap has room for it, and one taken
   * is given back when the decode then runs out of memory, so this changes
   * how fast decodes are and never whether one succeeds or what it returns.
   * The ceiling is the taking decode's: a decode with a smaller one keeps
   * nothing more until those held are below it.  Any other value (101 to
   * 254) is refused with GIMG_ERR_INVALID before anything is decoded,
   * whatever the format.  Ignored for other formats. */
  uint8_t anim_keep;
  /** GIF, APNG, animated WebP: how a decode that steps backwards is served.
   *
   * ::GIMG_ANIM_BACKWARD_BOUNDED (0, default): from the latest checkpoint at
   * or below the frame, so no decode draws more than k = ceil(sqrt(N))
   * frames in any order, and a reverse walk draws about N (k + 1) / 2.
   * ::GIMG_ANIM_BACKWARD_WINDOW: a decode that draws up from a checkpoint
   * keeps the canvases in between too (the window, at most k - 1 of them,
   * replaced when a decode in another stretch between checkpoints fills it),
   * so the decodes of a reverse walk after it draw one frame each, about 2N
   * frames in all, for up to twice the checkpoints' memory, within
   * `anim_keep`'s ceiling (a checkpoint has the first claim on it).  A
   * forward walk keeps no window under either.  The pixels are the same.
   * Any other value is refused with GIMG_ERR_INVALID before anything is
   * decoded, whatever the format.  Ignored for other formats. */
  uint8_t anim_backward;
  /** APNG: the canvas a grayscale animation (colour type 0 without tRNS) is
   * composed on when its frames can leave it transparent - the first frame
   * does not cover it, a frame before the last is disposed to the
   * background, or the first is disposed to the previous content - since the
   * APNG extension's output buffer starts fully transparent black and those
   * show it. ::GIMG_PNG_GRAY_CANVAS_ALPHA (0, default) composes such a file
   * with alpha, so each frame is an RGBA raster whose three colour channels
   * are the gray (PNG's gray with alpha, colour type 4, is what the writer
   * gives it back as); image-rs reads it so. ::GIMG_PNG_GRAY_CANVAS_OPAQUE
   * composes it on a GRAY8 or GRAY16 canvas, where those pixels read opaque
   * black, which is Pillow's reading (the two references disagree, so both
   * are offered). A grayscale animation whose frames always cover the
   * canvas is GRAY8 or GRAY16 under either; a file with tRNS, a still image
   * and every other colour type are not affected. Any other value is refused
   * with GIMG_ERR_INVALID before anything is decoded, whatever the format.
   * Until 2026-11-30 the opaque canvas was the only reading. */
  uint8_t png_gray_canvas;
  /** PNG: what cHRM and gAMA say beside an sRGB chunk that is the image's
   * color description (no cICP or iCCP outranks it).
   *
   * PNG Third Edition 4.3 Table 1 ranks the color chunks cICP, iCCP, sRGB,
   * then cHRM and gAMA, and has the highest-ranked one the decoder
   * understands taken and the others ignored. ::GIMG_PNG_SRGB_CHRM_GAMA_IGNORE
   * (0, default) reads so: an sRGB chunk is sRGB's primaries, white and
   * curve whatever cHRM and gAMA beside it say. ImageMagick reads such a file
   * otherwise: a cHRM gives the primaries and white and a gAMA the curve,
   * over the sRGB chunk's. ::GIMG_PNG_SRGB_CHRM_GAMA_APPLY gives that
   * reading: a cHRM naming other than sRGB's primaries and white replaces
   * the gamut, and a gAMA other than the 45455 Table 17 pairs with sRGB
   * replaces the curve with that power curve; what they do not replace stays
   * the sRGB chunk's, its rendering intent included. A cHRM or gAMA that
   * cannot be used is reported as it is when nothing outranks it. A file
   * with an iCCP or a cICP the decoder understands is not affected: those
   * outrank all three under either value, as they do in ImageMagick. Any
   * other value is refused with GIMG_ERR_INVALID before anything is decoded,
   * whatever the format. Ignored for other formats. */
  uint8_t png_srgb_chrm_gama;
  /** Zero; room to grow.  The two animation fields took the last two bytes
   * of the old reserve, so it was made eight again (the struct grew by
   * eight bytes, which its struct_size header carries); png_gray_canvas,
   * png_srgb_chrm_gama and jpeg_requantized took three of those. A byte
   * other than zero is refused with GIMG_ERR_INVALID (until 2026-11-30 it
   * was ignored). */
  uint8_t _reserved[5];
  /** Where the decode reports what it recovered from, or NULL for nothing.
   *
   * When set it must point to a GIMG_Diagnostics the caller has initialized,
   * and the decode appends to it: a GIMG_DIAG_WARNING for each recovery it
   * made (see @ref strict), or the GIMG_DIAG_ERROR of the one that strict
   * refused.  Each names the codec, the item (`item_index`), the part of it
   * (`part_index`: strip, tile, scan, partition), the byte offset in the file
   * where that part starts or where the data ran out, and the chunk, tag or
   * marker concerned; \ref api_options_decode_diagnostics
   * "What a decode or a load recovers from" has the list.
   * Diagnostics already in the list are kept.  The pixels are the same
   * whether this is set or not.  When the list cannot grow, the decode fails
   * with GIMG_ERR_OOM and returns no raster.
   *
   * A decode of an animation frame that composes earlier frames reports the
   * recoveries in those frames too, each under its own item_index, because
   * the frame asked for is drawn over what they left. */
  GIMG_Diagnostics * diagnostics;
} GIMG_Decode_Options;

/** GIMG_Decode_Options.struct_magic. */
#define GIMG_DECODE_OPTIONS_MAGIC 0x47494D03u

/**
 * @brief A GIMG_Decode_Options initialiser, for a declaration: the header
 * set, every other field zero, its default. Set the fields you want afterwards.
 */
#define GIMG_DECODE_OPTIONS_INIT                                               \
  GIMG_STRUCT_HEADER_INIT(GIMG_Decode_Options, GIMG_DECODE_OPTIONS_MAGIC)

/**
 * @brief Initialise decode options: the header, and every other field zero, its
 * default. A call handed a GIMG_Decode_Options not made by this or by
 * GIMG_DECODE_OPTIONS_INIT returns GIMG_ERR_INVALID (see
 * \ref GIMG_STRUCT_HEADER_INIT).
 * @param options Struct to initialise, or NULL (nothing is done).
 * @param struct_size `sizeof *options` as the caller compiled it; the
 *   gimg_decode_options_default() macro passes it.
 */
GIMG_API void gimg_decode_options_init(
    GIMG_Decode_Options * options, size_t struct_size);

/** @brief gimg_decode_options_init() with the caller's `sizeof`. */
#define gimg_decode_options_default(options)                                   \
  gimg_decode_options_init((options), sizeof *(options))

/**
 * @brief Decode an item to a raster.
 *
 * Where the file is damaged in a way the decoder has a defined recovery for,
 * the decode recovers and succeeds; GIMG_Decode_Options.diagnostics receives
 * a warning for each recovery, and GIMG_Decode_Options.strict turns them into
 * failures.  A refusal is reported through the result code, and through
 * those diagnostics when the refusal was a recovery that strict ruled out.
 *
 * @return GIMG_OK; GIMG_ERR_CORRUPT for damage the decoder does not recover
 *   from, or a recovery from damage under strict (a recovery from what the
 *   model cannot hold is GIMG_ERR_UNSUPPORTED under strict); GIMG_ERR_INVALID for an option value
 *   out of range, or for @p options or its `limits` not made by its
 *   initialiser (see \ref GIMG_STRUCT_HEADER_INIT), before anything is
 *   decoded; GIMG_ERR_LIMIT, GIMG_ERR_OOM, GIMG_ERR_UNSUPPORTED as the
 *   decode found, and GIMG_ERR_UNSUPPORTED from a registered codec with no
 *   decoder; GIMG_ERR_INVALID for a null argument (GIMG_ERR_INTERNAL until
 *   2026-11), and for an item with nothing coded behind it: one in a
 *   document built in memory or made by gimg_doc_copy(), or one added to a
 *   loaded document by gimg_doc_set_item_count() (until 2026-11 the first was
 *   GIMG_ERR_UNSUPPORTED, and the second GIMG_ERR_INTERNAL from GIF, ICO and
 *   TIFF, GIMG_ERR_UNSUPPORTED from PNG and BMP, and the first item's picture
 *   from JPEG and WebP).  No raster unless GIMG_OK.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_decode(const GIMG_Item * item,
    const GIMG_Decode_Options * options, GIMG_Raster ** out_raster);

/**
 * @brief Ensure the item has an attached raster: if already present, no-op;
 * otherwise decode via the document's codec and attach the raster to the item.
 * The document owns the attached raster. Use for load -> modify -> save flows.
 * @param item Item (must belong to a document that was loaded with a codec,
 *   unless it already holds a raster).
 * @param options Decode options (limits, etc.); NULL for defaults. Checked as
 *   gimg_item_decode() checks it whether or not a decode is needed.
 * @return GIMG_OK, or gimg_item_decode()'s result: GIMG_ERR_INVALID for a
 *   NULL @p item, @p options it refuses, or an item with no raster and
 *   nothing coded behind it (GIMG_ERR_INTERNAL and GIMG_ERR_UNSUPPORTED until
 *   2026-11; and until then an option value out of range was not refused when
 *   the item already held a raster).
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_ensure_decoded(
    GIMG_Item * item, const GIMG_Decode_Options * options);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GIMG_CODEC_H
