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
 * Internal WebP codec structures. Phase A: RIFF container, VP8X, chunk walk,
 * metadata carriage and canvas geometry. Phase B: VP8L lossless decode.
 * Phase C: ALPH. Phase D: VP8 lossy keyframe decode. Phase E: ANIM/ANMF.
 * Phase F: VP8L lossless encode. Phase G: VP8 lossy stub encode.
 */

#ifndef GHOTI_IO_GIMG_SRC_CODEC_WEBP_WEBP_INTERNAL_H
#define GHOTI_IO_GIMG_SRC_CODEC_WEBP_WEBP_INTERNAL_H

#include <ghoti.io/image/macros.h>

#include <ghoti.io/image/allocator.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/stream.h>
#include <ghoti.io/cutil/mutex.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "../anim_cache_internal.h"
#include "../codec_internal.h"

#ifdef __cplusplus
extern "C" {
#endif

/** "RIFF" / "WEBP" at the head; twelve bytes total before the first chunk. */
#define GIMG_WEBP_SIGNATURE_LEN 12

/**
 * Hard cap on reported chunks (top-level plus ANMF-nested bitstreams).
 *
 * Sized from the frame cap: a frame is an ANMF and up to two chunks inside
 * it (ALPH and the bitstream), and a file has a handful more around them.
 * At 256 this refused any animation past 127 frames, including the ones this
 * library's own writer produces, which stops at GIMG_WEBP_DEFAULT_MAX_FRAMES.
 */
#define GIMG_WEBP_MAX_CHUNKS (3u * GIMG_WEBP_DEFAULT_MAX_FRAMES + 16u)

/** FourCCs as little-endian uint32 (on-disk order). */
#define GIMG_WEBP_FOURCC(a, b, c, d) \
  ((uint32_t)(uint8_t)(a) | ((uint32_t)(uint8_t)(b) << 8) | \
      ((uint32_t)(uint8_t)(c) << 16) | ((uint32_t)(uint8_t)(d) << 24))

#define GIMG_WEBP_RIFF GIMG_WEBP_FOURCC('R', 'I', 'F', 'F')
#define GIMG_WEBP_WEBP GIMG_WEBP_FOURCC('W', 'E', 'B', 'P')
#define GIMG_WEBP_VP8X GIMG_WEBP_FOURCC('V', 'P', '8', 'X')
#define GIMG_WEBP_VP8 GIMG_WEBP_FOURCC('V', 'P', '8', ' ')
#define GIMG_WEBP_VP8L GIMG_WEBP_FOURCC('V', 'P', '8', 'L')
#define GIMG_WEBP_ALPH GIMG_WEBP_FOURCC('A', 'L', 'P', 'H')
#define GIMG_WEBP_ANIM GIMG_WEBP_FOURCC('A', 'N', 'I', 'M')
#define GIMG_WEBP_ANMF GIMG_WEBP_FOURCC('A', 'N', 'M', 'F')
#define GIMG_WEBP_ICCP GIMG_WEBP_FOURCC('I', 'C', 'C', 'P')
#define GIMG_WEBP_EXIF GIMG_WEBP_FOURCC('E', 'X', 'I', 'F')
#define GIMG_WEBP_XMP GIMG_WEBP_FOURCC('X', 'M', 'P', ' ')

/** VP8X feature flags (byte 0 of the 10-byte payload). */
#define GIMG_WEBP_VP8X_ANIMATION (1u << 1)
#define GIMG_WEBP_VP8X_XMP (1u << 2)
#define GIMG_WEBP_VP8X_EXIF (1u << 3)
#define GIMG_WEBP_VP8X_ALPHA (1u << 4)
#define GIMG_WEBP_VP8X_ICCP (1u << 5)

/** ANMF header is 16 bytes before the nested bitstream. */
#define GIMG_WEBP_ANMF_HEADER_SIZE 16u

/** Hard cap on ANMF frames when limits->max_frame_count is unset. */
#define GIMG_WEBP_DEFAULT_MAX_FRAMES 1024u

/**
 * @brief One ANMF frame: geometry, timing, dispose/blend and bitstream spans.
 *
 * Offsets are canvas pixels (the on-disk 24-bit fields store half-pixels;
 * readers multiply by two, matching libwebp). Bitstream offsets are absolute
 * file offsets of the nested chunk *payload* (past the eight-byte header),
 * or zero when that chunk is absent. Decode composites onto the VP8X canvas;
 * the item itself carries no offset.
 */
typedef struct {
  uint32_t x;
  uint32_t y;
  uint32_t width;
  uint32_t height;
  uint32_t duration_ms;
  uint8_t dispose_background; ///< 1 = dispose to transparent background.
  uint8_t blend_source;       ///< 1 = replace (NO_BLEND); 0 = alpha OVER.
  size_t alph_payload_off;
  uint32_t alph_payload_size;
  size_t vp8_payload_off;
  uint32_t vp8_payload_size;
  size_t vp8l_payload_off;
  uint32_t vp8l_payload_size;
  size_t anmf_offset; ///< File offset of the ANMF chunk header.
} gimg_webp_frame_t;

extern const unsigned char gimg_webp_signature[GIMG_WEBP_SIGNATURE_LEN];

int gimg_webp_probe(
    GIMG_Stream * stream, const unsigned char * peek, size_t peeked);

/**
 * @brief One chunk as webpinfo lists it: fourcc, chunk-header offset and
 * webpinfo length (header + payload).
 *
 * Nested VP8/VP8L/ALPH inside an ANMF are recorded as their own entries at
 * absolute file offsets, matching `webpinfo`. `offset` is the start of the
 * eight-byte chunk header. `size` is what webpinfo prints as length: eight
 * plus the payload byte count (not including the pad byte).
 */
typedef struct {
  uint32_t fourcc;
  uint32_t size;   ///< webpinfo length = 8 + payload + pad.
  size_t offset;   ///< Absolute file offset of the chunk fourcc.
  uint32_t payload_size; ///< On-disk payload alone (for readers of the bytes).
} gimg_webp_chunk_t;

/**
 * @brief Per-document state after a successful load.
 *
 * Picture payloads are retained. Decode covers simple VP8L, VP8X+VP8L,
 * VP8 keyframes, VP8+ALPH, and ANIM/ANMF frame compositing.
 */
typedef struct {
  const GIMG_Allocator * allocator;
  unsigned char * file_bytes;
  size_t file_size;
  gimg_webp_chunk_t * chunks;
  size_t chunk_count;
  gimg_webp_frame_t * frames;
  size_t frame_count;
  uint32_t canvas_width;
  uint32_t canvas_height;
  uint8_t vp8x_flags; ///< 0 when no VP8X chunk.
  int has_vp8x;
  int has_alpha;      ///< From VP8X, VP8L alpha bit, or an ALPH chunk.
  int is_animation;   ///< From VP8X or an ANIM/ANMF chunk.
  int is_lossy;       ///< At least one VP8  bitstream present.
  int is_lossless;    ///< At least one VP8L bitstream present.
  int has_anim_chunk;
  /** A still image's ALPH after its VP8 bitstream is applied rather than
   * ignored: GIMG_Load_Options.webp_late_alph asked for it and the VP8X
   * declares alpha (webp_msg_alph_after_vp8 in webp_load.c). */
  int apply_late_alph;
  uint8_t bgcolor_rgba[4]; ///< From ANIM; meaningful when has_anim_chunk.
  uint16_t loop_count;     ///< From ANIM; 0 = forever.
  const unsigned char * iccp;
  size_t iccp_size;
  size_t iccp_offset; ///< Where the ICCP payload starts in the file.
  /** The profile is not one a transform could use (color_desc_internal.h):
   * kept in the document's raw blocks, left out of every decoded raster. */
  bool iccp_unusable;
  const unsigned char * exif;
  size_t exif_size;
  const unsigned char * xmp;
  size_t xmp_size;

  /** @name Canvas cache (animations only).
   *
   * Frame N is drawn on the canvas frames 0 to N-1 left, so decoding it means
   * decoding all of them first unless an earlier decode left a canvas to start
   * from: without a cache an N-frame file costs N(N+1)/2 frame decodes to walk
   * once.  The shared animation cache (anim_cache_internal.h) keeps the canvas
   * the last decode returned (the head) and checkpoints every ceil(sqrt(N))
   * frames.  It is an optimization and never an input: a canvas that cannot be
   * kept (no memory, no lock) is not there, and what is returned is the same
   * either way.
   *
   * A frame that does not depend on the one before it for bitstream state (a
   * lossless frame, a lossy key frame) can start from the canvas alone.  A
   * lossy inter frame continues from the VP8 sequence state the frame before
   * it left (reference pictures, probabilities, segment map), which is kept
   * with a canvas whose next frame is such a frame: the head holds the
   * decoder's own, handed over when a decode ends and taken back by the next
   * one that needs it, and a checkpoint holds a copy of its own, which is
   * copied again for each decode that starts there.  The pictures in a state
   * are shared between its three references, so a state holds one picture
   * (1.5 bytes a pixel) for each reference that differs from the others, at
   * most three.
   * @{ */
  gimg_anim_cache_t cache;
  /** @} */
} gimg_webp_doc_state_t;

GIMG_NODISCARD GIMG_Result gimg_webp_load(GIMG_Codec * codec, GIMG_Stream * stream,
    const GIMG_Load_Options * options, GIMG_Diagnostics * diagnostics,
    GIMG_Doc ** out_doc);

GIMG_NODISCARD GIMG_Result gimg_webp_decode(GIMG_Codec * codec, const GIMG_Item * item,
    const GIMG_Decode_Options * options, GIMG_Raster ** out_raster);

GIMG_NODISCARD GIMG_Result gimg_webp_save(GIMG_Codec * codec, const GIMG_Doc * doc,
    GIMG_Stream * stream, const char * format_name,
    const GIMG_Save_Options * options, GIMG_Save_Report * report);

void gimg_webp_free_doc_state(GIMG_Codec * codec, void * codec_private);

/**
 * @brief Peek canvas dimensions from a VP8 or VP8L bitstream header.
 * @return 1 on success, 0 if the payload is too short or not a key frame.
 */
int gimg_webp_peek_vp8_dims(const unsigned char * data, size_t size,
    uint32_t * out_w, uint32_t * out_h);
int gimg_webp_peek_vp8l_dims(const unsigned char * data, size_t size,
    uint32_t * out_w, uint32_t * out_h, int * out_alpha);

/**
 * @brief Refuse a bitstream whose own header names another size than the
 * container does.
 *
 * Both decoders size their buffers from the bitstream, so the limit that was
 * checked against the VP8X canvas or the ANMF rectangle bounded nothing: a
 * canvas of one pixel could hold a bitstream of sixteen thousand squared.
 * Called before any allocation.  A VP8 frame that is not a key frame has no
 * size of its own and is passed.
 *
 * @return GIMG_OK, or GIMG_ERR_CORRUPT when the sizes disagree.
 */
GIMG_NODISCARD GIMG_Result gimg_webp_check_bitstream_size(const unsigned char * vp8,
    size_t vp8_size, const unsigned char * vp8l, size_t vp8l_size,
    uint32_t want_w, uint32_t want_h);

/**
 * @brief Decode a VP8L bitstream payload to an owned RGBA8 raster.
 *
 * @param data  VP8L chunk payload (starts with magic 0x2f).
 * @param size  Payload byte count.
 */
GIMG_NODISCARD GIMG_Result gimg_webp_vp8l_decode(const unsigned char * data, size_t size,
    const GIMG_Allocator * alloc, GIMG_Raster ** out_raster);

/**
 * @brief Encode an RGBA8 buffer to a VP8L bitstream payload (starts with 0x2f).
 *
 * @param exact  Non-zero preserves RGB under fully transparent pixels.
 * @param effort 0–9; >=1 applies the subtract-green transform.
 */
GIMG_NODISCARD GIMG_Result gimg_webp_vp8l_encode(const uint8_t * rgba, uint32_t width,
    uint32_t height, size_t stride, int has_alpha_hint, int exact, int effort,
    const GIMG_Allocator * alloc, unsigned char ** out_bytes,
    size_t * out_size);

/** Section 12.3 edge for one 4×4, including the four samples above-right. */
void gimg_vp8_load_b_edge(const uint8_t * plane, int stride, int mb_w,
    int mb_x, int mb_y, int sx, int x, int y, uint8_t * above, uint8_t * left,
    int * p_out);
/** Section 12.3 predictor. @a dst is 16 samples, row-major. */
void gimg_vp8_pred_b4(uint8_t * dst, const uint8_t * above,
    const uint8_t * left, int p, int mode);

/** Section 15 normal filter at one frame level. Sharpness stays 0 and
 *  there is no segment or mode delta. @a y_mode is the macroblock mode
 *  (4 is B_PRED). @a mb_nz is 1 when the macroblock had a nonzero
 *  coefficient. The planes are filtered in place. */
GIMG_NODISCARD GIMG_Result gimg_vp8_loop_filter(uint8_t * y, int y_stride, uint8_t * u,
    uint8_t * v, int uv_stride, const uint8_t * y_mode, const uint8_t * mb_nz,
    uint32_t mb_w, uint32_t mb_h, int level, const GIMG_Allocator * alloc);

/**
 * @brief Encode an opaque RGBA8 buffer to a VP8 keyframe bitstream payload.
 *
 * Each macroblock is an Intra16 predictor or sixteen 4×4 predictors.
 * A macroblock the 16×16 predictors cannot explain takes a finer segment.
 * No alpha plane; the container writes ALPH. @a effort 0–9 maps to a
 * coarse Q ladder.
 */
GIMG_NODISCARD GIMG_Result gimg_webp_vp8_encode(const uint8_t * rgba, uint32_t width,
    uint32_t height, size_t stride, int effort, const GIMG_Allocator * alloc,
    unsigned char ** out_bytes, size_t * out_size);

/**
 * @brief Decode headerless VP8L image data used inside an ALPH chunk.
 *
 * Unlike @ref gimg_webp_vp8l_decode, there is no 0x2f frame header: the
 * bitstream starts at the transform/Huffman stream for a canvas of the given
 * size. On success, @a out_alpha receives the green channel of each pixel
 * (libwebp's alpha-in-green convention), @a width * @a height bytes. The
 * caller owns the buffer. ALPH spatial filtering is applied by
 * @ref gimg_webp_alpha_decode, not here.
 */
GIMG_NODISCARD GIMG_Result gimg_webp_vp8l_decode_alpha(const unsigned char * data, size_t size,
    uint32_t width, uint32_t height, const GIMG_Allocator * alloc,
    uint8_t ** out_alpha);

/**
 * @brief Decode an ALPH chunk payload to an owned alpha plane.
 *
 * @param data   ALPH payload (header byte + compressed or raw samples).
 * @param size   Payload byte count.
 * @param width  Canvas / picture width.
 * @param height Canvas / picture height.
 * @param out_alpha Receives a @a width * @a height buffer of A samples.
 */
GIMG_NODISCARD GIMG_Result gimg_webp_alpha_decode(const unsigned char * data, size_t size,
    uint32_t width, uint32_t height, const GIMG_Allocator * alloc,
    uint8_t ** out_alpha);

/**
 * @brief Decode a VP8 keyframe bitstream payload to an owned RGBA8 raster.
 *
 * Keyframes are decoded for every intra mode in RFC 6386 sections 11
 * and 12, including the coefficient partitions of section 9.5. Segment
 * adjustments (sections 9.3 and 10) select the quantizer and the
 * loop-filter level, and section 15 then filters the frame. An
 * interframe needs the reference pictures from an earlier keyframe in
 * the same @c gimg_vp8_seq; alone, it returns @c GIMG_ERR_CORRUPT.
 * Reconstruction follows that RFC. Lossy files outside the subset are
 * still checked with `dwebp` in the pinned oracle image.
 *
 * @param data  VP8 chunk payload (frame tag at byte 0).
 * @param size  Payload byte count.
 */
GIMG_NODISCARD GIMG_Result gimg_webp_vp8_decode(const unsigned char * data, size_t size,
    const GIMG_Allocator * alloc, GIMG_Raster ** out_raster);

/** Reference pictures and probabilities carried across one VP8 sequence. */
typedef struct gimg_vp8_seq gimg_vp8_seq;

/** The first partition and up to eight token partitions. */
#define GIMG_WEBP_VP8_MAX_PARTS 9u

/**
 * The partitions of the last VP8 frame decoded that ran dry: the bool decoder
 * wanted bytes past their end, was given zeros, and the frame decoded because
 * it wanted no more than VP8_BOOL_OVERRUN_ALLOWED.  A sound stream wants none
 * (every libwebp and own-encoder fixture decodes with the allowance at zero),
 * so each is a recovery for the caller to report.
 */
typedef struct {
  struct {
    uint32_t part;  ///< 0 for the first partition, 1 + n for token partition n.
    size_t end;     ///< Offset into the VP8 payload where the partition ends.
    uint32_t bytes; ///< Zero bytes supplied past it.
  } parts[GIMG_WEBP_VP8_MAX_PARTS];
  unsigned count;
} gimg_webp_vp8_dry_t;

/** What the last gimg_webp_vp8_decode_frame() on @p seq ran dry in. */
const gimg_webp_vp8_dry_t * gimg_vp8_seq_dry(const gimg_vp8_seq * seq);

GIMG_NODISCARD GIMG_Result gimg_vp8_seq_create(const GIMG_Allocator * alloc,
    gimg_vp8_seq ** out);
void gimg_vp8_seq_destroy(const GIMG_Allocator * alloc, gimg_vp8_seq * seq);
/** Drop reference pictures. The next frame has to be a keyframe. */
void gimg_vp8_seq_reset(const GIMG_Allocator * alloc, gimg_vp8_seq * seq);
/**
 * A copy of @p src that shares nothing with it: its own reference pictures
 * (one for each picture @p src holds, shared among the copy's slots as among
 * the original's), probabilities and segment map.  A checkpoint of an
 * animation keeps one, so that it never shares a picture with a decoder on
 * another thread (the pictures' counts are not atomic).
 */
GIMG_NODISCARD GIMG_Result gimg_vp8_seq_clone(const GIMG_Allocator * alloc,
    const gimg_vp8_seq * src, gimg_vp8_seq ** out);
/** What gimg_vp8_seq_clone() of @p seq allocates, in total. */
size_t gimg_vp8_seq_bytes(const gimg_vp8_seq * seq);
/**
 * Whether the next frame decoded is kept as a reference picture.  Off (the
 * default) a frame makes none, and a following inter frame is corrupt; the
 * caller turns it on for a frame only when the frame after reads it.
 */
void gimg_vp8_seq_keep_refs(gimg_vp8_seq * seq, int keep);

/**
 * @brief Decode one VP8 frame, updating @a seq.
 *
 * A keyframe replaces the sequence dimensions and the three reference
 * pictures. An interframe reads them. @a seq is not freed. References are made
 * only while gimg_vp8_seq_keep_refs() has been turned on.
 */
GIMG_NODISCARD GIMG_Result gimg_webp_vp8_decode_frame(const unsigned char * data, size_t size,
    const GIMG_Allocator * alloc, gimg_vp8_seq * seq, GIMG_Raster ** out_raster);

/**
 * @brief Read a key frame's first partition and nothing after it.
 *
 * Returns @c GIMG_OK when the partition holds a mode record for every
 * macroblock the frame declares, and @c GIMG_ERR_CORRUPT when it ends first.
 * The cost is in proportion to the bytes it reads, not to the declared
 * picture, so a decode that has other work to do for the same file (a
 * picture-sized alpha plane) can ask first and not do it for nothing.
 */
GIMG_NODISCARD GIMG_Result gimg_webp_vp8_check_modes(const unsigned char * data, size_t size,
    const GIMG_Allocator * alloc);

/**
 * @brief Decode one still picture (VP8 and/or VP8L, optional ALPH) to RGBA8.
 *
 * Used by both the still-image path and per-ANMF frame decode. Exactly one of
 * @a vp8 / @a vp8l must be non-NULL.  When @a dry is not NULL it receives the
 * partitions a VP8 bitstream ran dry in (count 0 for VP8L).
 */
GIMG_NODISCARD GIMG_Result gimg_webp_decode_picture(const unsigned char * vp8, size_t vp8_size,
    const unsigned char * vp8l, size_t vp8l_size, const unsigned char * alph,
    size_t alph_size, const GIMG_Allocator * alloc, gimg_vp8_seq * seq,
    gimg_webp_vp8_dry_t * dry, GIMG_Raster ** out_raster);

/**
 * @brief Parse the 16-byte ANMF header into @a frame geometry and flags.
 * @return GIMG_OK, or GIMG_ERR_CORRUPT when the rectangle is empty.
 */
GIMG_NODISCARD GIMG_Result gimg_webp_parse_anmf_header(const unsigned char * header16,
    gimg_webp_frame_t * frame);

/**
 * @brief Composite frames [0, index] onto the canvas and return that raster.
 *
 * Matches libwebp `anim_dump`: dispose-to-background clears the previous
 * frame rectangle to transparent; blend OVER is non-premultiplied alpha.
 */
GIMG_NODISCARD GIMG_Result gimg_webp_decode_animation_frame(const gimg_webp_doc_state_t * st,
    size_t index, const GIMG_Decode_Options * options,
    GIMG_Raster ** out_raster);

/**
 * Report the partitions @p dry names as recoveries of item @p item, whose VP8
 * payload begins at file offset @p payload_off; see gimg_decode_recovered().
 */
GIMG_NODISCARD GIMG_Result gimg_webp_report_dry(const GIMG_Decode_Options * options,
    uint32_t item, size_t payload_off, const gimg_webp_vp8_dry_t * dry);

/** VP8L transform types (bitstream order). */
enum {
  GIMG_WEBP_VP8L_PREDICTOR = 0,
  GIMG_WEBP_VP8L_CROSS_COLOR = 1,
  GIMG_WEBP_VP8L_SUBTRACT_GREEN = 2,
  GIMG_WEBP_VP8L_COLOR_INDEXING = 3
};

/**
 * @brief One inverse-transform descriptor produced while reading the stream.
 *
 * @c data owns palette / predictor / colour-code pixels for types that need
 * them. @c xsize_/@c ysize_ are the dimensions the transform applies to (the
 * full canvas width for colour indexing, even when the coded width is packed).
 */
typedef struct {
  int type;
  int bits;
  int xsize;
  int ysize;
  uint32_t * data;
} gimg_webp_vp8l_xform_t;

/**
 * @brief Apply one inverse transform to rows [@a row_start, @a row_end).
 *
 * @a in and @a out may alias only when the transform allows it (libwebp
 * colour-indexing packed unpack does; predictor and cross-colour expect
 * distinct output storage for a full-image pass).
 */
void gimg_webp_vp8l_inverse_xform(const gimg_webp_vp8l_xform_t * xform,
    int row_start, int row_end, const uint32_t * in, uint32_t * out);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GIMG_SRC_CODEC_WEBP_WEBP_INTERNAL_H */
