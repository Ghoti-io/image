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
 * PNG codec internal constants and structures.
 *
 * Formal specification: ISO/IEC 15948 (PNG); W3C PNG Specification (Third
 * Edition): https://www.w3.org/TR/PNG/ Section anchors for constants below:
 * #3PNGsignature (5.2), #5Chunk-layout (5.3), #5CRC-algorithm (5.5), #11IHDR
 * (11.2.1), #11PLTE (11.2.2), #11IDAT (11.2.3), #11IEND (11.2.4), #11tRNS
 * (11.3.1.1), #11tEXt / #11zTXt / #11iTXt (11.3.3), #11iCCP (11.3.2.3), #11sRGB
 * (11.3.2.5), #11gAMA (11.3.2.2), #11cHRM (11.3.2.1), #eXIf (11.3.4). Interlace
 * (Adam7): W3C DataRep §2.6
 * (https://www.w3.org/TR/PNG-DataRep.html#DR.Interlaced-data-order).
 * See also image/documentation/formats/png.md.
 *
 * Internal design: PNG doc state (gimg_png_doc_state_t) holds IHDR, PLTE, tRNS,
 * concatenated IDAT bytes, and an ordered list of ancillary chunks. Ancillary
 * is stored in file read order so that save can emit chunks in spec order
 * without re-sorting. Decode uses this state to DEFLATE-decompress IDAT,
 * apply filters, and produce a raster; color interpretation (sRGB/iCCP/gAMA)
 * is applied from the ancillary list at decode time (see png_decode.c).
 */

#ifndef GHOTI_IO_GIMG_SRC_CODEC_PNG_PNG_INTERNAL_H
/**
 * Largest chunk payload this loader will buffer when neither the caller nor
 * the stream says otherwise.
 *
 * A PNG chunk length is a four-byte field, so a header can claim nearly two
 * gigabytes; the loader reads every payload into memory before it knows
 * whether the bytes exist.  When the stream knows its own length that is the
 * bound to use - a chunk cannot be longer than its file - and this is only the
 * fallback for a stream that does not.  Generous enough for a single IDAT of a
 * large photograph, which is the biggest chunk a real file has.
 */
#define GIMG_PNG_DEFAULT_MAX_CHUNK_PAYLOAD (64u * 1024u * 1024u)

/** APNG frames allowed when max_frame_count is unset. */
#define GIMG_PNG_DEFAULT_MAX_FRAMES 65536u

#define GHOTI_IO_GIMG_SRC_CODEC_PNG_PNG_INTERNAL_H

#include <ghoti.io/image/macros.h>

#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <ghoti.io/compress/options.h>
#include <ghoti.io/compress/zlib.h>
#include <ghoti.io/cutil/mutex.h>
#include <stdbool.h>
#include <stddef.h>
#include "../anim_cache_internal.h"
#include "../codec_internal.h"
#include "../shared/gcomp_alloc_internal.h"
#include <stdint.h>
#include <string.h>

/** Largest payload a chunk can carry: its length field is 31 bits (PNG 5.3). */
#define GIMG_PNG_CHUNK_LENGTH_MAX ((size_t)0x7FFFFFFFu)

/**
 * @brief Load one 16-bit raster sample.
 *
 * A 16-bit raster (GRAY16, RGBA16) holds its samples as `uint16_t` in the
 * host's byte order.  The file stores them big-endian; the codec converts at
 * that boundary and nowhere else.  These two helpers are the only places the
 * codec reads or writes a raster sample through bytes, with `memcpy`, so
 * neither alignment nor effective type is assumed of the buffer.
 */
static inline uint16_t gimg_png_ld16(const unsigned char * p) {
  uint16_t v;
  memcpy(&v, p, sizeof v);
  return v;
}

/** @brief Store one 16-bit raster sample in host order. */
static inline void gimg_png_st16(unsigned char * p, uint16_t v) {
  memcpy(p, &v, sizeof v);
}

#ifdef __cplusplus
extern "C" {
#endif

/** @name cHRM
 *
 * cHRM (PNG 11.3.2.1) states the white point and the three primaries as x,y
 * chromaticities, each stored as the value times 100000.  Both the reader and
 * the writer need the scale, which is why it lives here.
 * @{
 */
#define GIMG_PNG_cHRM_LEN 32u        ///< Eight 4-byte values.
#define GIMG_PNG_cHRM_SCALE 100000.0 ///< Each is the chromaticity x 100000.
/** @} */

/** PNG signature length (bytes). §5.2 PNG signature. */
#define GIMG_PNG_SIGNATURE_LEN 8

/** PNG signature bytes (89 50 4E 47 0D 0A 1A 0A). §5.2. */
extern const unsigned char gimg_png_signature[GIMG_PNG_SIGNATURE_LEN];

/** Chunk header: length (4) + type (4) = 8 bytes. §5.3 Chunk layout. */
#define GIMG_PNG_CHUNK_HEADER_LEN 8

/** CRC length after payload (4 bytes). §5.3, §5.5 CRC algorithm. */
#define GIMG_PNG_CHUNK_CRC_LEN 4

/** Chunk type as 4-byte identifier (e.g. 'IHDR' stored big-endian). §5.3. */
typedef uint32_t gimg_png_chunk_type_t;

/**
 * Critical chunk IDs: 32-bit value equals type after decoding the 4-byte type
 * from the file (first byte = MSB; see png_chunk.c). §4.8.2 Chunk types,
 * §11.2 Critical chunks.
 */
#define GIMG_PNG_IHDR UINT32_C(0x49484452) // 'IHDR' §11.2.1
#define GIMG_PNG_PLTE UINT32_C(0x504C5445) // 'PLTE' §11.2.2
#define GIMG_PNG_IDAT UINT32_C(0x49444154) // 'IDAT' §11.2.3
#define GIMG_PNG_IEND UINT32_C(0x49454E44) // 'IEND' §11.2.4
#define GIMG_PNG_tRNS UINT32_C(0x74524E53) // 'tRNS' §11.3.1.1

/** Ancillary chunk type IDs. §11.3 Ancillary chunks. */
#define GIMG_PNG_tEXt UINT32_C(0x74455874) // 'tEXt' §11.3.3
#define GIMG_PNG_zTXt UINT32_C(0x7A545874) // 'zTXt' §11.3.3
#define GIMG_PNG_iTXt UINT32_C(0x69545874) // 'iTXt' §11.3.3
#define GIMG_PNG_iCCP UINT32_C(0x69434350) // 'iCCP' §11.3.2.3
#define GIMG_PNG_sRGB UINT32_C(0x73524742) // 'sRGB' §11.3.2.5
#define GIMG_PNG_gAMA UINT32_C(0x67414D41) // 'gAMA' §11.3.2.2
#define GIMG_PNG_cHRM UINT32_C(0x6348524D) // 'cHRM' §11.3.2.1
#define GIMG_PNG_eXIf UINT32_C(0x65584966) // 'eXIf' §11.3.4
/** The raw block (format id "png") holding the document's XMP packet: the
 * text of its iTXt chunk of keyword XML:com.adobe.xmp, inflated when the
 * chunk was compressed. Kept beside the chunk list, which the PNG writer
 * writes the chunk itself from; this is what the other writers carry. */
#define GIMG_PNG_RAW_XMP GIMG_PNG_iTXt

/**
 * Ancillary chunks whose payload layout is a function of the color type, and
 * so cannot be copied from one image to another that is written as a different
 * one. See gimg_png_retarget_ancillary() in png_save.c.
 */
#define GIMG_PNG_sBIT UINT32_C(0x73424954) // 'sBIT' §11.3.2.4
#define GIMG_PNG_bKGD UINT32_C(0x624B4744) // 'bKGD' §11.3.4.1
#define GIMG_PNG_hIST UINT32_C(0x68495354) // 'hIST' §11.3.4.2

/** Ancillary chunks whose payload length the spec fixes exactly. */
#define GIMG_PNG_pHYs UINT32_C(0x70485973) // 'pHYs' §11.3.4.3
#define GIMG_PNG_tIME UINT32_C(0x74494D45) // 'tIME' §11.3.5

/** pHYs unit specifier: 0 = aspect ratio only, 1 = meter (§11.3.4.3). */
#define GIMG_PNG_PHYS_UNIT_UNKNOWN 0u
#define GIMG_PNG_PHYS_UNIT_METER 1u

/** @} */

/** PNG Third Edition color chunks (W3C PNG 3rd ed., 2025). */
#define GIMG_PNG_cICP UINT32_C(0x63494350) // 'cICP' coding-independent points
#define GIMG_PNG_mDCV UINT32_C(0x6D444356) // 'mDCV' mastering display volume
#define GIMG_PNG_cLLI UINT32_C(0x634C4C49) // 'cLLI' content light level

/** Suggested palette (PNG 11.3.4.4). */
#define GIMG_PNG_sPLT UINT32_C(0x73504C54) // 'sPLT'

/** mDCV payload (Table 19): R, G, B and white x,y as two bytes each (units of
 *  0.00002), then maximum and minimum luminance as four bytes each (0.0001
 *  cd/m^2).  cLLI payload (Table 20): MaxCLL and MaxFALL as four bytes each
 *  (0.0001 cd/m^2).  Neither is interpreted; only the length is checked. */
#define GIMG_PNG_mDCV_LEN 24
#define GIMG_PNG_cLLI_LEN 8

/** The largest PNG four-byte unsigned integer (PNG 7.1). */
#define GIMG_PNG_UINT31_MAX UINT32_C(0x7FFFFFFF)

/** cICP payload: color primaries, transfer function, matrix, range flag. */
#define GIMG_PNG_cICP_LEN 4

/** APNG chunk type IDs (Mozilla APNG spec). */
#define GIMG_PNG_acTL UINT32_C(0x6163544C) // 'acTL' animation control
#define GIMG_PNG_fcTL UINT32_C(0x6663544C) // 'fcTL' frame control
#define GIMG_PNG_fdAT UINT32_C(0x66644154) // 'fdAT' frame data

/** acTL payload length (num_frames + num_plays). */
#define GIMG_PNG_acTL_LEN 8
/** fcTL payload length (sequence, width, height, x_off, y_off, delay_num,
 * delay_den, dispose_op, blend_op). */
#define GIMG_PNG_fcTL_LEN 26
/** fdAT minimum payload (4-byte sequence number + at least 0 bytes frame data).
 */
#define GIMG_PNG_fdAT_SEQ_LEN 4

/** Chunk read stack buffer size (payloads up to this use stack; larger use
 * heap). Rationale: small chunks (IHDR, tEXt, etc.) are common; avoids
 * alloc for typical case. */
#define GIMG_PNG_CHUNK_READ_STACK_BUF 4096


/** Max IDAT/fdAT chunk size when writing (split zlib payload into chunks of
 * this size for decoder compatibility). */
#define GIMG_PNG_IDAT_CHUNK_MAX 32768u

/** Min zlib stream length: 2-byte header + 4-byte Adler-32 (RFC 1950).
 * Payload (DEFLATE) may be empty; decoders skip header/trailer. */
#define GIMG_PNG_ZLIB_MIN_BYTES 6u

/** gAMA chunk stores gamma × this value (PNG §11.3.2.2), where gamma is the
 * encoding exponent, the reciprocal of GCOL_Color_Info.gamma_value. */
#define GIMG_PNG_GAMA_SCALE 100000u

/** PLTE max palette entries (PNG §11.2.2). */
#define GIMG_PNG_PLTE_MAX_ENTRIES 256u

/** Parsed fcTL fields (APNG frame control). */
typedef struct {
  uint32_t sequence_number;
  uint32_t width;
  uint32_t height;
  uint32_t x_offset;
  uint32_t y_offset;
  uint16_t delay_num;
  uint16_t delay_den;
  uint8_t dispose_op; ///< 0=NONE, 1=BACKGROUND, 2=PREVIOUS
  uint8_t blend_op;   ///< 0=SOURCE, 1=OVER
} gimg_png_fctl_t;

/** Per-frame data for APNG (fcTL + concatenated IDAT/fdAT bytes). */
typedef struct {
  gimg_png_fctl_t fctl;
  unsigned char * data; ///< Zlib-wrapped DEFLATE (same as IDAT); owned.
  size_t data_size;
  size_t data_cap; ///< Bytes @a data has room for; grown geometrically.
  /** File offset of the first IDAT or fdAT chunk holding @a data (its length
   * field), for diagnostics; @a data_type is that chunk's type. */
  size_t data_offset;
  gimg_png_chunk_type_t data_type;
  /** Load only: the frame is to be left out of the animation. */
  bool drop;
  /** Load only: an fdAT followed this frame's fcTL, whatever it held. */
  bool had_fdat;
} gimg_png_frame_t;

/** Single ancillary chunk (payload owned). */
typedef struct {
  gimg_png_chunk_type_t type;
  unsigned char * payload;
  size_t payload_size;
  size_t offset; ///< File offset of the chunk (its length field).
  /** The chunk came after the first IDAT. An unknown safe-to-copy chunk
   * keeps that side of IDAT on save (PNG 14.2). */
  bool after_idat;
} gimg_png_ancillary_t;

/** IHDR payload length (width, height, bit depth, color type, etc.). §11.2.1
 * IHDR. */
#define GIMG_PNG_IHDR_LEN 13

/** Parsed IHDR fields. §11.2.1 Image header. */
typedef struct {
  uint32_t width;
  uint32_t height;
  uint8_t bit_depth;
  uint8_t color_type;
  uint8_t compression_method;
  uint8_t filter_method;
  uint8_t interlace_method;
} gimg_png_ihdr_t;

/** PNG document state (owned by doc->codec_private). */
typedef struct gimg_png_doc_state gimg_png_doc_state_t;

struct gimg_png_doc_state {
  gimg_png_ihdr_t ihdr;
  unsigned char * plte;
  size_t plte_size;
  int plte_is_suggested; ///< PLTE seen on a truecolor frame: advisory only
                         ///< (PNG 11.2.2), never used to decode.
  unsigned char * trns;
  size_t trns_size;
  unsigned char * idat; ///< Single-frame PNG: image data. APNG: default image
                        ///< only (if not first frame).
  size_t idat_size;
  size_t idat_cap; ///< Bytes @a idat has room for; grown geometrically.
  size_t idat_offset; ///< File offset of the first IDAT chunk.
  gimg_png_ancillary_t * ancillary; ///< Ordered list of ancillary chunks (read
                                    ///< order) for round-trip.
  size_t ancillary_count;
  size_t ancillary_capacity;
  const GIMG_Allocator * allocator;
  // APNG: animation control and per-frame data.
  int is_apng;        ///< 1 if acTL was seen (before first IDAT).
  uint32_t num_plays; ///< 0 = loop forever.
  gimg_png_frame_t *
      frames;         ///< Array of length frame_count; NULL for non-APNG.
  size_t frame_count; ///< 1 for static PNG, acTL num_frames for APNG.
  /** The IDAT image of an APNG is not one of its frames: it is the document's
   * item after the last frame, of role GIMG_ITEM_STATIC_IMAGE. */
  bool has_static;
  /** GIMG_Load_Options.png_bad_data was GIMG_PNG_BAD_DATA_READ: image data
   * that stops or breaks is read as far as it goes. */
  bool read_damaged;

  /** @name Canvas cache (APNG only).
   *
   * A frame is drawn on the canvas the frames before it left, so decoding
   * frame N means decoding 0 to N-1 first, and without a cache walking an
   * N-frame file costs N(N+1)/2 frame decodes.  The shared animation cache
   * (anim_cache_internal.h) keeps the canvas the last decode ended on and
   * checkpoints every ceil(sqrt(N)) frames, each with the rectangle saved by
   * the frame before it when that frame disposes to the previous content.  It
   * is an optimization and never an input: a frame decoded from it is byte
   * for byte the frame decoded from nothing, and a canvas that cannot be kept
   * (no memory, no lock) is simply not there.  Every buffer is taken through
   * the document's allocator, so the caller's memory cap applies to them as to
   * any other.
   * @{ */
  gimg_anim_cache_t cache;
  /** @} */
};

/** Adam7 pass parameters (W3C §2.6 Interlaced data order). Shared by decode
 * and save. Defined in png_common.c. */
typedef struct {
  unsigned int x_offset;
  unsigned int y_offset;
  unsigned int x_step;
  unsigned int y_step;
} gimg_png_adam7_pass_t;

extern const gimg_png_adam7_pass_t gimg_png_adam7_passes[7];

/** Pass width/height for Adam7 (empty pass returns 0). W3C §2.6. */
void gimg_png_adam7_pass_dims(uint32_t image_width, uint32_t image_height,
    unsigned int pass_index, uint32_t * out_pass_width,
    uint32_t * out_pass_height);

/** Row bytes for a row of @a width pixels (excluding filter byte). Supports
 * color_type 0, 2, 3, 4, 6. Returns 0 for invalid color_type. */
size_t gimg_png_row_bytes(uint8_t color_type, uint8_t bit_depth,
    uint32_t width);

/** Row bytes from IHDR and width (convenience wrapper). */
size_t gimg_png_row_bytes_from_ihdr(const gimg_png_ihdr_t * ihdr,
    uint32_t width);

/**
 * @brief Read one sample of @a depth bits at pixel index @a x from a packed
 * scanline.
 *
 * PNG 7.2: samples of depth 1, 2 and 4 are packed several to a byte, most
 * significant bits first, and each scanline is padded to a byte boundary.
 * Below 8 bits a pixel index is therefore a bit position and not a byte one.
 * @a depth must be 1, 2 or 4.
 */
/**
 * @brief What to do with one color-type-dependent ancillary chunk on save.
 * @see gimg_png_retarget_ancillary
 */
typedef enum {
  GIMG_PNG_RETARGET_KEEP,    ///< Write the original payload unchanged.
  GIMG_PNG_RETARGET_REPLACE, ///< Write the rewritten payload.
  GIMG_PNG_RETARGET_DROP,    ///< Do not write it at all.
} gimg_png_retarget_t;

/**
 * @brief Decide what to do with a preserved ancillary chunk, given the color
 * type and depth the image is actually being written as.
 *
 * bKGD, sBIT and hIST are laid out according to the color type in the IHDR
 * beside them (11.3.4.1, 11.3.2.4, 11.3.4.2), and the writer does not always
 * emit the color type a frame arrived as - a grayscale image whose tRNS
 * cannot survive as one is promoted to truecolor with alpha. Copying those
 * three across unchanged produces a chunk whose length contradicts the header
 * in the same file.
 *
 * Every other chunk type returns ::GIMG_PNG_RETARGET_KEEP.
 *
 * @param out_buf Receives a rewritten payload when ::GIMG_PNG_RETARGET_REPLACE
 *                is returned. Must have room for 6 bytes, the longest any of
 *                these produces.
 */
gimg_png_retarget_t gimg_png_retarget_ancillary(gimg_png_chunk_type_t type,
    const unsigned char * payload, size_t payload_size,
    const gimg_png_doc_state_t * state, uint8_t out_color_type,
    uint8_t out_bit_depth, unsigned char * out_buf, size_t * out_size);

/**
 * @brief Resolve a bKGD payload (11.3.4.1) to 8-bit RGBA.
 *
 * What the payload means depends on the color type beside it: one byte is a
 * palette index, two bytes a gray level, six bytes three 16-bit samples, and
 * only the low @a bit_depth bits of each sample carry data. Samples are
 * brought to eight bits by 13.12, the rule the pixels took.
 *
 * The alpha is always 255 - bKGD names a colour to put behind the image, and
 * a transparent one would say nothing.
 *
 * @param plte PLTE payload, needed only for color type 3.
 * @return true when the payload is well formed for @a color_type and names a
 *         colour the palette has.
 */
bool gimg_png_bkgd_to_rgba(const unsigned char * payload, size_t payload_size,
    uint8_t color_type, uint8_t bit_depth, const unsigned char * plte,
    size_t plte_size, uint8_t * out_rgba);

/**
 * @brief Build a bKGD payload (11.3.4.1) stating @a rgba for the color type
 *        and depth being written.
 *
 * Color type 3 is refused: an index only means something against a particular
 * PLTE. Gray types are refused unless the three samples already agree.
 *
 * @param out_buf Receives the payload; must have room for 6 bytes.
 * @return true when @a out_buf and @a out_size were filled.
 */
bool gimg_png_build_bkgd(const uint8_t * rgba, uint8_t color_type,
    uint8_t bit_depth, unsigned char * out_buf, size_t * out_size);

uint8_t gimg_png_get_sample_bits(
    const unsigned char * row, uint32_t x, uint8_t depth);

/**
 * @brief Write one sample of @a depth bits at pixel index @a x into a packed
 * scanline, leaving the neighboring samples in that byte untouched. PNG 7.2.
 * @a depth must be 1, 2 or 4.
 */
void gimg_png_set_sample_bits(
    unsigned char * row, uint32_t x, uint8_t depth, uint8_t value);

/** Expected raw size for interlaced (Adam7) image: sum over passes of
 * (1 + row_bytes) * pass_height. Returns true on success, false on overflow. */
bool gimg_png_adam7_raw_size(uint32_t width, uint32_t height,
    uint8_t color_type, uint8_t bit_depth, size_t * out_size);

/**
 * @brief Validate IHDR and parse into ihdr. Returns GIMG_ERR_FORMAT if invalid.
 */
GIMG_NODISCARD GIMG_Result gimg_png_parse_ihdr(const unsigned char * payload,
    gimg_png_ihdr_t * ihdr, const char ** out_why);

/**
 * @brief Append one ancillary chunk (type + payload copy) to doc state.
 * Payload is copied; caller keeps ownership of original.
 */
GIMG_NODISCARD GIMG_Result gimg_png_append_ancillary(gimg_png_doc_state_t * state,
    gimg_png_chunk_type_t type, const unsigned char * payload,
    size_t payload_size);

/**
 * @brief Free PNG doc state (for codec free_doc_private callback).
 */
void gimg_png_free_doc_state(GIMG_Codec * codec, void * codec_private);

/**
 * @brief Read and verify PNG signature.
 * @return GIMG_OK if signature matches, GIMG_ERR_FORMAT if invalid,
 * GIMG_ERR_IO if stream read failed.
 */
GIMG_NODISCARD GIMG_Result gimg_png_verify_signature(GIMG_Stream * stream);

/**
 * @brief Read chunk length (4 bytes big-endian) and type (4 bytes).
 * Does not read payload or CRC. Stream position advances by 8 bytes.
 */
GIMG_NODISCARD GIMG_Result gimg_png_read_chunk_header(GIMG_Stream * stream,
    uint32_t * out_length, gimg_png_chunk_type_t * out_type);

/**
 * @brief Read chunk payload and CRC, verify CRC using type + payload.
 * Stream must be positioned after the 8-byte chunk header. On success,
 * stream is positioned after the CRC. Payload is written to payload_buf
 * (caller allocates; size must be >= length). If payload_buf is NULL,
 * payload is skipped (stream still advanced and CRC still verified).
 * When payload_buf is NULL and length exceeds the stack buffer, a temporary
 * buffer is allocated using alloc; the chunk reader must use the provided
 * allocator for any heap allocation so that codec and document use a single
 * allocator.
 * @param stream Stream positioned after chunk header.
 * @param length Payload length from chunk header.
 * @param type Chunk type (for CRC computation).
 * @param payload_buf Buffer for payload (or NULL to skip).
 * @param limits Optional limits; max_chunk_size is enforced.
 * @param alloc Allocator for temporary read buffer when payload_buf is NULL
 *        and length > GIMG_PNG_CHUNK_READ_STACK_BUF; use codec allocator.
 * @return GIMG_OK, GIMG_ERR_CORRUPT (bad CRC), GIMG_ERR_LIMIT, GIMG_ERR_IO,
 *         GIMG_ERR_OOM.
 */
GIMG_NODISCARD GIMG_Result gimg_png_read_chunk_payload_and_crc(GIMG_Stream * stream,
    uint32_t length, gimg_png_chunk_type_t type, unsigned char * payload_buf,
    const GIMG_Limits * limits, const GIMG_Allocator * alloc);

/**
 * @brief Parse acTL payload (8 bytes): num_frames, num_plays (big-endian).
 * @return GIMG_OK or GIMG_ERR_FORMAT if invalid.
 */
GIMG_NODISCARD GIMG_Result gimg_png_parse_actl(
    const unsigned char * payload, uint32_t * num_frames, uint32_t * num_plays);

/**
 * @brief Parse fcTL payload (26 bytes) into fctl (big-endian where applicable).
 * @return GIMG_OK or GIMG_ERR_FORMAT if invalid.
 */
GIMG_NODISCARD GIMG_Result gimg_png_parse_fctl(const unsigned char * payload,
    gimg_png_fctl_t * fctl, const char ** out_why);

/**
 * @brief Append bytes to a frame's data buffer (realloc as needed).
 */
GIMG_NODISCARD GIMG_Result gimg_png_append_frame_data(gimg_png_doc_state_t * state,
    size_t frame_index, const unsigned char * data, size_t len);

/**
 * @brief Create DEFLATE decode options with limits.max_output_bytes set.
 * Caller must call gcomp_options_destroy() when done.
 * @param max_output_bytes Maximum decompressed size (bomb protection).
 * @param out_opts On success, set to new options; on failure, set to NULL.
 * @return GIMG_OK or GIMG_ERR_OOM / GIMG_ERR_INTERNAL.
 */

/** The filtered rows one image's zlib stream holds: one pass, or the passes
 * of Adam7 that are not empty (PNG 8.1). */
typedef struct {
  struct {
    size_t rows;   ///< Rows in the pass.
    size_t stride; ///< Bytes of a row, its filter byte included.
  } pass[7];
  unsigned int passes;
  size_t size; ///< All of it.
} gimg_png_data_layout_t;

/** @brief The layout of a @a w x @a h image of @a ihdr's colour type, depth
 * and interlace. GIMG_ERR_FORMAT for a colour type with no rows,
 * GIMG_ERR_LIMIT when the size does not fit a size_t. */
GIMG_NODISCARD GIMG_Result gimg_png_data_layout(const gimg_png_ihdr_t * ihdr,
    uint32_t w, uint32_t h, gimg_png_data_layout_t * out);

/** What an image's zlib stream turned out to hold. */
typedef struct {
  /** GIMG_OK, or what a header PNG 10.3 does not accept is refused with:
   * GIMG_ERR_FORMAT (not method 8, or a preset dictionary), GIMG_ERR_CORRUPT
   * (too short to be a stream at all). */
  GIMG_Result header;
  /** The bytes of whole rows, from the first, whose filter byte is one of
   * 9.2's five: the layout's size when every row is there. */
  size_t good;
  /** The inflater found the DEFLATE data damaged, as distinct from data that
   * only stops. */
  bool broken;
  /** Every row is there and no Adler-32 agrees with them: it is wrong or
   * missing, or the DEFLATE data stops without its end. */
  bool unchecked;
  /** unchecked, and the stream ended with four bytes that are another
   * Adler-32. */
  bool wrong_check;
  /** Every row is there, and more: further output, or bytes after the
   * Adler-32. */
  bool surplus;
} gimg_png_data_t;

/** Whether @a data cannot be decoded as it stands. Surplus can, as every
 * reference reads such an image; so can rows that are all there under an
 * Adler-32 that is wrong or missing (Chrome, image-rs), which is damage. */
static inline bool gimg_png_data_failed(
    const gimg_png_data_t * data, const gimg_png_data_layout_t * layout) {
  return data->header != GIMG_OK || data->good < layout->size || data->broken;
}

/**
 * @brief Inflate one image's zlib stream (an IDAT run, or a frame's fdAT) and
 * say what it holds: the one judgement of an image's compressed data, for the
 * load's check of an animation and for the decode.
 *
 * @param raw Receives the filtered rows, @a layout's size bytes of room; NULL
 *   to judge only, through a window of the function's own.
 * @return GIMG_OK with @a out filled, whatever it says; GIMG_ERR_OOM,
 *   GIMG_ERR_LIMIT or GIMG_ERR_INTERNAL when the data could not be judged.
 */
GIMG_NODISCARD GIMG_Result gimg_png_scan_data(const GIMG_Allocator * alloc,
    const unsigned char * zlib_data, size_t zlib_size,
    const gimg_png_data_layout_t * layout, unsigned char * raw,
    gimg_png_data_t * out);

/**
 * @brief The zlib method's options for a PNG stream of at most
 * @p max_output_bytes, made through @p g (gimg_gcomp_open() for "zlib").
 * @return GIMG_OK, GIMG_ERR_OOM, or GIMG_ERR_INTERNAL.
 */
GIMG_NODISCARD GIMG_Result gimg_png_zlib_options_for_decode(gimg_gcomp_t * g,
    size_t max_output_bytes, gcomp_options_t ** out_opts);

/**
 * @brief Inflate a zlib stream whose expanded size the file does
 * not state (iCCP, zTXt, iTXt): the output goes into a buffer that grows with
 * it, never past @p max_out (gimg_inflate_grow()), instead of into one of
 * @p max_out bytes taken before the size is known.
 * @param out Receives the bytes, owned by the caller (free with @p alloc).
 * @return GIMG_ERR_FORMAT for a malformed header or a preset dictionary
 *   (PNG 10.3), GIMG_ERR_CORRUPT for a stream that does not inflate or whose
 *   Adler-32 disagrees, GIMG_ERR_LIMIT when the output would exceed
 *   @a max_out, and GIMG_ERR_OOM when a buffer cannot be had.
 */
GIMG_NODISCARD GIMG_Result gimg_png_zlib_decode_grow(
    const unsigned char * zlib_data, size_t zlib_size, size_t max_out,
    const GIMG_Allocator * alloc, unsigned char ** out, size_t * out_len);

/**
 * @brief Decode one tEXt/zTXt/iTXt chunk to keyword length and text string.
 * Keyword is payload[0..keyword_len-1] (no null). *out_text is alloc'd,
 * null-terminated; caller frees. Returns GIMG_OK on success.
 */
GIMG_NODISCARD GIMG_Result gimg_png_text_chunk_decode(gimg_png_chunk_type_t type,
    const unsigned char * payload, size_t payload_size,
    const GIMG_Allocator * alloc, size_t * out_keyword_len, char ** out_text);

/**
 * @brief PNG codec load callback (used by png_register).
 */
GIMG_NODISCARD GIMG_Result gimg_png_load(GIMG_Codec * codec, GIMG_Stream * stream,
    const GIMG_Load_Options * options, GIMG_Diagnostics * diagnostics,
    GIMG_Doc ** out_doc);

/**
 * @brief Convert unfiltered raw PNG samples to output-format pixels.
 * Used by both single-frame and APNG decode paths.
 */
bool gimg_png_raw_full_to_pixels(const gimg_png_doc_state_t * state,
    const gimg_png_ihdr_t * ihdr, const GIMG_Pixel_Format * format,
    const unsigned char * raw_full, uint32_t w, uint32_t h, size_t row_bytes,
    void * pixels, size_t stride);
/* Returns true when a palette image held an index past the PLTE entries
 * (decoded as opaque black, a recovery the caller reports). */

/**
 * @brief Decode one frame's IDAT/fdAT (zlib) to pixels. DEFLATE + unfilter +
 * Adam7 reassembly + raw_to_pixels. Caller frees *out_pixels.
 *
 * Data past the rows is ignored. Data that fails (gimg_png_data_failed()) is
 * refused, unless @a state->read_damaged, when the rows it gives are used and
 * the rest read as zero samples (with @a blank_ok even when it gives none).
 * @a out_damage receives what was recovered from, or NULL.
 */
GIMG_NODISCARD GIMG_Result gimg_png_decode_idat_to_pixels(const gimg_png_doc_state_t * state,
    const gimg_png_ihdr_t * ihdr, const unsigned char * idat_ptr,
    size_t idat_len, uint32_t w, uint32_t h, const GIMG_Pixel_Format * format,
    const GIMG_Allocator * alloc, const GIMG_Limits * limits,
    bool blank_ok, void ** out_pixels, size_t * out_stride,
    bool * out_bad_index, const char ** out_damage);
/* out_bad_index (may be NULL): set when a palette index past PLTE was
 * decoded as opaque black. */

/**
 * @brief Decode one APNG frame (fcTL + fdAT) to pixels. Thin wrapper around
 * gimg_png_decode_idat_to_pixels. Caller frees *out_pixels.
 */
/**
 * Whether @p info is a description the document's own color chunks give: what
 * a decode attaches under either value of png_srgb_chrm_gama, held to
 * @p limits.
 *
 * @return GIMG_OK with *@p out set, GIMG_ERR_OOM, or GIMG_ERR_INTERNAL.
 */
GIMG_NODISCARD GIMG_Result gimg_png_color_chunks_say(
    const gimg_png_doc_state_t * state, const GIMG_Allocator * alloc,
    const GIMG_Limits * limits, const GCOL_Color_Info * info, bool * out);

GIMG_NODISCARD GIMG_Result gimg_png_decode_one_apng_frame(
    const gimg_png_doc_state_t * state, const gimg_png_ihdr_t * ihdr,
    size_t frame_index, const GIMG_Pixel_Format * format,
    const GIMG_Allocator * alloc, const GIMG_Limits * limits,
    void ** out_pixels, size_t * out_stride, uint32_t * out_fw,
    uint32_t * out_fh, bool * out_bad_index, const char ** out_damage);

/**
 * @brief PNG codec decode callback: decode item to raster (DEFLATE + filters).
 */
GIMG_NODISCARD GIMG_Result gimg_png_decode(GIMG_Codec * codec, const GIMG_Item * item,
    const GIMG_Decode_Options * options, GIMG_Raster ** out_raster);

/**
 * @brief Write one PNG chunk to stream: length (4 BE), type (4), payload, CRC
 * (4). Stream must support write.
 *
 * Nothing is written when the chunk cannot be: a payload over
 * GIMG_PNG_CHUNK_LENGTH_MAX (the length field is 31 bits, PNG 5.3) returns
 * GIMG_ERR_LIMIT, and a non-empty size with a NULL payload returns
 * GIMG_ERR_INVALID.  The refusal is decided from @a payload_size alone, before
 * the payload is read.
 */
GIMG_NODISCARD GIMG_Result gimg_png_write_chunk(GIMG_Stream * stream,
    gimg_png_chunk_type_t type, const unsigned char * payload,
    size_t payload_size);

/**
 * @brief PNG codec save callback: document to PNG bytes.
 */
GIMG_NODISCARD GIMG_Result gimg_png_save(GIMG_Codec * codec, const GIMG_Doc * doc,
    GIMG_Stream * stream, const char * format_name,
    const GIMG_Save_Options * options, GIMG_Save_Report * report);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GIMG_SRC_CODEC_PNG_PNG_INTERNAL_H
