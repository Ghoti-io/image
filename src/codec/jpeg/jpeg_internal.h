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
 * JPEG codec internal constants, limits, and structures.
 *
 * Reference: ISO/IEC 10918-1 (JPEG); ITU-T T.81. Segment format: 0xFF + marker
 * byte + length (big-endian 2 bytes, where present) + payload. SOI 0xFF 0xD8,
 * EOI 0xFF 0xD9.
 */

#ifndef GHOTI_IO_GIMG_SRC_CODEC_JPEG_JPEG_INTERNAL_H
#define GHOTI_IO_GIMG_SRC_CODEC_JPEG_JPEG_INTERNAL_H

#include <ghoti.io/image/macros.h>

#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/stream.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include "../codec_internal.h"

#ifdef __cplusplus
extern "C" {
#endif

/** SOI magic: 0xFF 0xD8. Probe uses this to identify JPEG. */
#define GIMG_JPEG_SIGNATURE_LEN 2
extern const unsigned char gimg_jpeg_signature[GIMG_JPEG_SIGNATURE_LEN];

/** Marker bytes (after 0xFF). Per ISO/IEC 10918-1 (ITU-T T.81) Annex B, the
 * only Start-of-Frame (SOF) marker bytes are 0xC0, 0xC1, 0xC2, 0xC3, 0xC5,
 * 0xC6, 0xC7, 0xC9, 0xCA, 0xCB (and 0xCD, 0xCE, 0xCF for SOF13–SOF15). 0xC4 is
 * DHT, 0xC8 is reserved, 0xCC is DAC — not SOF.  All fourteen are supported:
 * the six differential ones only within a hierarchical sequence, which is
 * where T.81 Annex J allows them. */
#define GIMG_JPEG_MARKER_SOI 0xD8
#define GIMG_JPEG_MARKER_EOI 0xD9
#define GIMG_JPEG_MARKER_SOF0 0xC0 // Baseline DCT (8-bit only)
#define GIMG_JPEG_MARKER_SOF1 0xC1 // Extended sequential DCT (8- or 12-bit)
#define GIMG_JPEG_MARKER_SOF2 0xC2 // Progressive DCT
#define GIMG_JPEG_MARKER_SOF3 0xC3 // Lossless, Huffman (T.81 Annex H)
// 0xC4 = DHT (Define Huffman Tables), not SOF; 0xC8 = reserved.
/** @name Differential frame headers (T.81 Annex J, Table B.1).
 *
 * These appear only inside a hierarchical sequence, after the DHP segment and
 * after at least one non-differential frame.  Each is the differential
 * counterpart of the frame header four codes below it: SOF5 of SOF1, SOF6 of
 * SOF2, SOF7 of SOF3, and likewise SOF13/SOF14/SOF15 of SOF9/SOF10/SOF11 for
 * the arithmetic coder.  The header itself has the same shape (B.2.2); what
 * changes is the coding model (J.1.3), not the syntax. */
/** @{ */
#define GIMG_JPEG_MARKER_SOF5 0xC5  // Differential sequential DCT, Huffman
#define GIMG_JPEG_MARKER_SOF6 0xC6  // Differential progressive DCT, Huffman
#define GIMG_JPEG_MARKER_SOF7 0xC7  // Differential lossless, Huffman
#define GIMG_JPEG_MARKER_SOF13 0xCD // Differential sequential DCT, arithmetic
#define GIMG_JPEG_MARKER_SOF14 0xCE // Differential progressive DCT, arithmetic
#define GIMG_JPEG_MARKER_SOF15 0xCF // Differential lossless, arithmetic
/** @} */
#define GIMG_JPEG_MARKER_SOF9 0xC9  // Extended sequential DCT, arithmetic
#define GIMG_JPEG_MARKER_SOF10 0xCA // Progressive DCT, arithmetic
#define GIMG_JPEG_MARKER_SOF11 0xCB // Lossless, arithmetic (Annex H + Annex D)
#define GIMG_JPEG_MARKER_DAC 0xCC   // Define Arithmetic Coding conditioning
#define GIMG_JPEG_MARKER_DHP 0xDE   // Define Hierarchical Progression (B.3.2)
#define GIMG_JPEG_MARKER_EXP 0xDF   // Expand reference components (B.3.3)
#define GIMG_JPEG_MARKER_DHT 0xC4
#define GIMG_JPEG_MARKER_DQT 0xDB
#define GIMG_JPEG_MARKER_SOS 0xDA
#define GIMG_JPEG_MARKER_DRI 0xDD
#define GIMG_JPEG_MARKER_DNL 0xDC ///< Define Number of Lines; after first scan.
/** Temporary private use in arithmetic coding (T.81 B.1.1.3); stands alone,
 * carrying no length field and no payload. */
#define GIMG_JPEG_MARKER_TEM 0x01
#define GIMG_JPEG_MARKER_APP0 0xE0
#define GIMG_JPEG_MARKER_APP1 0xE1
#define GIMG_JPEG_MARKER_APP2 0xE2
#define GIMG_JPEG_MARKER_APP13 0xED
#define GIMG_JPEG_MARKER_APP14 0xEE
#define GIMG_JPEG_MARKER_APP15 0xEF
#define GIMG_JPEG_MARKER_COM 0xFE

/** Meta_raw tag IDs for round-trip (format_id "jpeg"). */
#define GIMG_JPEG_RAW_APP0 0xE0u
/** APP0 JFXX (JFIF 1.02 extension) segment; written after main APP0 when
 * present. */
#define GIMG_JPEG_RAW_APP0_JFXX 0xE001u
#define GIMG_JPEG_RAW_APP1_EXIF 0xE100u
#define GIMG_JPEG_RAW_APP1_XMP 0xE101u
/**
 * Extended XMP (Adobe XMP Specification Part 3): the serialization the main
 * packet (GIMG_JPEG_RAW_APP1_XMP) names through xmpNote:HasExtendedXMP,
 * reassembled from its APP1 segments, without their headers. The loader keeps
 * it only when every byte of it arrived and its MD5 digest is the GUID the
 * main packet names; the writer cuts it into segments again behind the main
 * packet, and splits a main packet past Part 3's 65,502 bytes into the two.
 */
#define GIMG_JPEG_RAW_APP1_XMP_EXTENDED 0xE102u
/** The signature of an extended XMP segment: the namespace and its NUL. */
#define GIMG_JPEG_XMP_EXT_SIGNATURE "http://ns.adobe.com/xmp/extension/"
#define GIMG_JPEG_XMP_EXT_SIGNATURE_LEN 35u
/** Signature, the 32-digit GUID, the full length and this portion's offset
 * (each 32-bit, big-endian): what comes before an extended XMP portion. */
#define GIMG_JPEG_XMP_EXT_HEADER_LEN 75u
/** The signature of the main XMP segment: the namespace and its NUL. */
#define GIMG_JPEG_XMP_SIGNATURE "http://ns.adobe.com/xap/1.0/"
#define GIMG_JPEG_XMP_SIGNATURE_LEN 29u
#define GIMG_JPEG_RAW_APP2_ICC 0xE2u
/** Multi-segment APP2 ICC round-trip: serialized [2B N][2B len1][payload1]...
 * Used when ICC profile was split across multiple APP2 segments. */
#define GIMG_JPEG_RAW_APP2_ICC_CHUNKS 0xE201u
#define GIMG_JPEG_RAW_APP13 0xEDu ///< APP13 IPTC/Photoshop (Photoshop 3.0).
#define GIMG_JPEG_RAW_APP14 0xEEu ///< APP14 Adobe (transform: YCbCr/YCCK).
/** Unknown APP segments (APPn not handled as JFIF/EXIF/XMP/ICC/Adobe). Stored
 * as concatenated (1-byte marker + 2-byte BE payload length + payload) in read
 * order for round-trip. */
#define GIMG_JPEG_RAW_APP_UNKNOWN 0xE0FFu
/** COM (Comment) segment(s). Stored as concatenated (2-byte BE length +
 * payload)* for each COM, to preserve order and support multiple. */
#define GIMG_JPEG_RAW_COM 0xFEu
// RST0..RST7 0xD0..0xD7 have no length/payload.

/**
 * The widest and tallest frame: T.81 B.2.2 gives X and Y sixteen bits each
 * (X from 1 to 65535; Y from 1, or 0 for a DNL segment to say later).
 *
 * This was 32768, a bound of this library's own "to avoid overflow in MCU and
 * buffer calculations", and every writer path and the frame-header parser
 * refused past it; nothing in those calculations needed it (every size is
 * held in 32 bits or wider and every product of two is taken in size_t or
 * through the checked multiplies), which a 65535-wide frame through every
 * process, under the sanitizers, is the test of. The memory a frame may cost
 * is bounded where it always was, by GIMG_Limits.
 */
#define GIMG_JPEG_MAX_DIMENSION 65535u

/**
 * Max segment payload size when GIMG_Limits.max_chunk_size is not set.
 * Rationale: bomb protection; reject unreasonably large APP/DQT/DHT segments.
 */
#define GIMG_JPEG_DEFAULT_MAX_SEGMENT_PAYLOAD (64u * 1024u)

/**
 * A set of table-specification segments read from an abbreviated stream
 * (T.81 B.4).
 *
 * Kept as the segments themselves rather than as parsed tables, so that
 * installing them is the same code that installs a table segment found in an
 * ordinary file - there is no second reading of B.2.4 to drift from the first.
 */
struct GIMG_JPEG_Tables {
  const GIMG_Allocator * allocator;
  unsigned char * segments; /**< marker, 2-byte length, payload; repeated. */
  size_t size;
};

/** Max number of components in a frame: T.81 B.2.2 gives Nf as 1 to 255. */
#define GIMG_JPEG_MAX_COMPONENTS 255u

/**
 * Max number of components in one scan.
 *
 * T.81 B.2.3 Table B.3 gives Ns as 1 to 4, and A.2.2 caps an interleaved MCU
 * at ten data units on top of that.  A frame wider than four components is
 * therefore legal but cannot be interleaved: every scan of it carries a subset
 * of at most four, and in practice one each (A.2.3).  Keeping the scan arrays
 * at four rather than at Nf is what makes a 255-component frame cost nothing
 * when it is not there.
 */
#define GIMG_JPEG_MAX_SCAN_COMPONENTS 4u

/**
 * Which of the two table sets a component uses: 0 for the set a luminance
 * component gets, 1 for the set a chrominance component gets.
 *
 * T.81 B.2.2 gives every component its own Tq and B.2.3 its own Td and Ta;
 * nothing in the standard ties either to the component's index.  The
 * convention that component 0 takes table 0 and the rest take table 1 is a
 * three-component YCbCr convention, and it is wrong for four components: a
 * CMYK frame uses table 0 throughout and a YCCK frame uses 0,1,1,0, which is
 * what libjpeg's jpeg_set_colorspace writes (jcparam.c).  Passing NULL for
 * @p sel keeps the old rule, so a caller that has no opinion is unchanged.
 */
static inline uint8_t gimg_jpeg_tbl_of(const uint8_t * sel, int c) {
  return sel ? sel[c] : (uint8_t)(c == 0 ? 0 : 1);
}

/** True when any component of the frame uses table set 1. */
static inline int gimg_jpeg_uses_second_table(
    const uint8_t * sel, int num_components) {
  for (int c = 0; c < num_components; c++) {
    if (gimg_jpeg_tbl_of(sel, c) != 0) {
      return 1;
    }
  }
  return 0;
}

/**
 * The sampling factors T.81 B.2.2 implies when a caller passes none: every Hi
 * and Vi is 1.
 *
 * Deliberately not a static array of ones.  Nf runs to 255, and an array
 * spelled out with eight ones and the rest left to the zero C fills in gave
 * every component past the eighth a sampling factor of zero - which made the
 * MCU of a nine-or-more-component frame the wrong shape, silently, and put
 * every block of it in the wrong place.
 *
 * @param samp    The caller's array, or NULL.
 * @param scratch Space for @p num_components entries, filled when @p samp is
 *                NULL; must outlive the returned pointer.
 */
static inline const uint8_t * gimg_jpeg_samp_or_ones(
    const uint8_t * samp, uint8_t * scratch, int num_components) {
  if (samp) {
    return samp;
  }
  for (int i = 0; i < num_components && i < (int)GIMG_JPEG_MAX_COMPONENTS;
      i++) {
    scratch[i] = 1u;
  }
  return scratch;
}

/**
 * Largest H and V over the frame's components (T.81 A.1.1: H_max and V_max,
 * which set the MCU size).  Written as a loop over Nf rather than over the
 * first three components, which silently gave a four-component frame the MCU
 * of its first three.
 */
static inline void gimg_jpeg_sampling_max(int num_components,
    const uint8_t * h_samp, const uint8_t * v_samp, uint8_t * out_h_max,
    uint8_t * out_v_max) {
  uint8_t h_max = 1, v_max = 1;
  for (int c = 0; c < num_components; c++) {
    uint8_t h = h_samp ? h_samp[c] : 1u;
    uint8_t v = v_samp ? v_samp[c] : 1u;
    if (h > h_max) {
      h_max = h;
    }
    if (v > v_max) {
      v_max = v;
    }
  }
  if (out_h_max) {
    *out_h_max = h_max;
  }
  if (out_v_max) {
    *out_v_max = v_max;
  }
}

/** Quantization table size (8x8 = 64 entries). T.81 Annex B. */
#define GIMG_JPEG_DQT_ENTRIES 64u

/** DHT: number of bit-length counts (T.81 B.2.4). Value bytes = sum of these.
 */
#define GIMG_JPEG_DHT_BIT_COUNTS 16u
/** DHT minimum payload per table: 1 (TcTh) + 16 (bit counts) = 17 bytes. */
#define GIMG_JPEG_DHT_HEADER_LEN 17u
/** 8-bit AC table symbol count (T.81 Annex K Table K.4). */
#define GIMG_JPEG_AC_SYMBOLS_8BIT 162u
/**
 * Left shift that is defined when the value is negative.
 *
 * C17 6.5.7p4 leaves `x << n` undefined for negative x, and both the DCT and
 * the entropy coder shift signed intermediates as a matter of course.  Shifting
 * the unsigned representation and converting back produces the same bit pattern
 * on a two's-complement target without the undefined behavior; libjpeg spells
 * the same idea LEFT_SHIFT.  The conversion back is implementation-defined
 * rather than undefined, and gcc and clang both define it as the wrap we want.
 */
#define GIMG_JPEG_LSHIFT(x, n) ((int32_t)((uint32_t)(x) << (n)))

/** Extended-precision AC table symbol count.  T.81 F.1.2.2: at 12-bit an AC
 * size category runs 1..14, so the alphabet is EOB, ZRL and RRRR/SSSS for
 * RRRR 0..15 and SSSS 1..14 - 226 symbols. */
#define GIMG_JPEG_AC_SYMBOLS_EXTENDED 226u

/** Max number of quantization tables. */
#define GIMG_JPEG_MAX_QUANT_TABLES 4u

/** Max number of Huffman tables (DC + AC per class). */
#define GIMG_JPEG_MAX_HUFF_TABLES 8u

/**
 * Max number of scans (progressive JPEG). Rationale: bomb protection; typical
 * progressive has on the order of 10–20 scans.
 *
 * The ceiling has to clear what a wide frame needs rather than what a familiar
 * one uses.  T.81 B.2.3 caps a scan at four components, so a frame of Nf
 * components needs at least ceil(Nf/4) scans sequentially and, progressively,
 * one AC scan per component (G.1.2.2) plus its DC scans - so a 255-component
 * progressive frame runs to several hundred.  At 128 such a file was refused
 * for being long rather than for being wrong.
 */
#define GIMG_JPEG_MAX_SCANS 1024u

/**
 * Scans a progressive frame may carry, per component.  Annex G sends each
 * coefficient once and then refines it at most thirteen times, and scan
 * scripts in use (libjpeg's default, mozjpeg's) spend between five and about
 * fifteen scans per component, DC included.  64 leaves several times that
 * and still makes the work a file can ask for proportional to its component
 * count: a three-component frame is refused at its 193rd scan, not its
 * 1025th.  Scans are also checked against each other (a coefficient band
 * cannot be re-sent or refined out of order), so this is the ceiling for a
 * script that makes progress on every pass.  Sequential and lossless frames
 * code a component once and need no such bound.
 */
#define GIMG_JPEG_PROGRESSIVE_SCANS_PER_COMPONENT 64u

/**
 * Decode work: the 8x8 blocks the entropy decoders visited on this thread
 * since the counter was last reset, in every process, precision and coder.
 *
 * A DCT frame (sequential, progressive, hierarchical; Huffman or arithmetic;
 * 8 or 12 bits) adds each block a scan visits, whether the block carried data
 * or was skipped inside an end-of-band run, so a scan that costs almost
 * nothing per block still shows as a full pass over the frame.  A lossless
 * frame (T.81 Annex H, alone or in a hierarchical sequence) has no blocks: its
 * entropy decoder reads one difference per sample, which is what a DCT
 * decoder does per coefficient, so 64 samples decoded count as one block -
 * the same area of the same component - through gimg_jpeg_work_add_samples().
 * A scan's figure is added when the scan finishes (one thread-local update per
 * scan, not per block or sample); a scan the decoder gives up on part way is
 * not added, and cost no more than one pass.
 *
 * It exists so that a test can state the work a file asks for as a number
 * rather than as a time; nothing in the library reads it, and the bounds on
 * that work are the loader's rules (documentation/formats/jpeg.md, "Decode
 * cost"), not this counter.
 */
void gimg_jpeg_work_reset(void);
uint64_t gimg_jpeg_work_blocks(void);
void gimg_jpeg_work_add(uint64_t blocks);
/** Charge one lossless scan's @p samples, rounded up to whole blocks. */
void gimg_jpeg_work_add_samples(uint64_t samples);

/** Max DHT table entries we record (for "first DHT after previous scan" rule).
 */
#define GIMG_JPEG_MAX_DHT_ENTRIES 128u

/**
 * Max thumbnail pixels (JFIF embedded or JFXX) for bomb protection.
 * Rationale: 256×256 is a common thumbnail cap; avoids overflow in size checks.
 */
#define GIMG_JPEG_MAX_THUMB_PIXELS (256u * 256u)
/** Strips of a TIFF TechNote 2 Exif thumbnail read or joined; more is not
 * one a 64 KiB APP1 holds in any useful form (each strip is a JPEG stream
 * of a few hundred bytes at least). */
#define GIMG_JPEG_MAX_TN2_STRIPS 256u

/** Zigzag order (stream index -> row-major position). DQT is stored in this
 * order. Defined in jpeg_zigzag_internal.h. */
#include "jpeg_zigzag_internal.h"

/** Max APP2 ICC_PROFILE chunks (1-based index in spec; 255 max). */
/**
 * Bytes of fixed JFIF APP0 payload before the thumbnail data.
 *
 * JFIF 1.02: "JFIF\0" (5) + version (2) + units (1) + Xdensity (2) +
 * Ydensity (2) + Xthumbnail (1) + Ythumbnail (1). The thumbnail's RGB
 * follows, 3 bytes per pixel. Named because the reader and the writer both
 * need it and they had drifted: the writer built a fourteen-byte minimal
 * APP0 while the reader expected the thumbnail to start at sixteen.
 */
#define GIMG_JPEG_JFIF_APP0_FIXED_LEN 14u

#define GIMG_JPEG_MAX_ICC_CHUNKS 255u

/**
 * Largest payload an APP segment can carry: the 16-bit length field counts
 * itself, so a segment holds 65535 - 2 bytes after it.
 */
#define GIMG_JPEG_MAX_APP_PAYLOAD 65533u

/**
 * Bytes an APP2 ICC_PROFILE segment spends before the profile data: the
 * twelve of "ICC_PROFILE\0", then a 1-based chunk number and the chunk count
 * (ICC.1:2010 Annex B.4).
 */
#define GIMG_JPEG_ICC_PREFIX_LEN 14u

/**
 * Max assembled ICC profile size (bytes). Rationale: bomb protection; match
 * PNG iCCP limit (4 MiB).
 */
#define GIMG_JPEG_MAX_ICC_PROFILE_SIZE (4u * 1024u * 1024u)

/* Moved above gimg_jpeg_scan_t, which now carries one: the conditioning
 * governing a scan is the conditioning in force at its own header. */
/** Arithmetic conditioning tables, four of each (T.81 B.2.4.3). */
#define GIMG_JPEG_ARITH_TABLES 4

/**
 * Conditioning for the arithmetic coder, from the DAC segment (T.81 B.2.4.3).
 *
 * B.2.4.3 gives the defaults for a frame that carries no DAC: L = 0 and U = 1
 * for the DC tables, and Kx = 5 for the AC tables.  A Huffman-coded frame never
 * needs these; an arithmetic one always has them, stated or defaulted.
 */
typedef struct {
  uint8_t dc_l[GIMG_JPEG_ARITH_TABLES]; /**< lower classification bound */
  uint8_t dc_u[GIMG_JPEG_ARITH_TABLES]; /**< upper classification bound */
  uint8_t ac_k[GIMG_JPEG_ARITH_TABLES]; /**< Kx: the block-position threshold */
} jpeg_arith_cond_t;

/**
 * One scan (SOS) for baseline (single scan) or progressive (multiple scans).
 * For progressive, each SOS may be preceded by DHT; we snapshot the Huffman
 * tables active at this SOS so decode uses the correct tables per scan.
 */
typedef struct {
  uint8_t comp_count;                        ///< Number of components in scan.
  uint8_t comp_id[GIMG_JPEG_MAX_SCAN_COMPONENTS]; ///< Component selector IDs.
  uint8_t dc_tbl[GIMG_JPEG_MAX_SCAN_COMPONENTS];  ///< DC table ID per comp.
  uint8_t ac_tbl[GIMG_JPEG_MAX_SCAN_COMPONENTS];  ///< AC table ID per comp.
  uint8_t ss, se, ah, al; ///< Spectral selection and successive approximation.
  /**
   * Restart interval in force for this scan, in MCUs (T.81 B.2.4.4).
   *
   * DRI is not a property of the frame: it may appear between scans and change,
   * and an encoder that measures its restart interval in MCU rows has to change
   * it, because an interleaved scan and a single-component scan do not have the
   * same number of MCUs in a row.  libjpeg writes a different DRI before nearly
   * every scan of a subsampled progressive image for exactly that reason.
   * Keeping only the frame's latest value made every such file undecodable.
   */
  uint16_t restart_interval;
  /**
   * Arithmetic conditioning in force for this scan (T.81 B.2.4.3).
   *
   * Here for the same reason `restart_interval` is, and it took a wrong
   * picture to notice: DAC is a table-specification segment, so it may sit
   * between the frame header and a scan header, or between two scans, and what
   * governs a scan is the conditioning most recently defined before *it*.
   * This library's own writer puts DAC after SOF - so does its Huffman
   * counterpart with DHT - and the hierarchical decoder, which read the
   * conditioning off the frame, decoded every first frame with B.2.4.3's
   * defaults against an encoder that had used what the caller asked for.
   *
   * The non-hierarchical path read it live from the document state instead,
   * which is right for a file whose scans are decoded as they arrive and wrong
   * for one whose scans are buffered: it would use the last DAC in the frame
   * for all of them. Neither could go wrong while every file this library
   * wrote carried one DAC, which is why both survived until an option made a
   * second value expressible.
   */
  jpeg_arith_cond_t arith_cond;
  unsigned char * data;   ///< Concatenated entropy-coded segment data.
  size_t data_size;       ///< Length of data in bytes.
  /** Allocated size of data, which the loader grows geometrically.  Entropy
   * bytes arrive one or two at a time - that is how B.2.2's 0xFF 0x00 stuffing
   * has to be read - and resizing the buffer for each of them makes loading a
   * scan quadratic in its length. */
  size_t data_cap;
  /** Snapshot of Huffman tables at this SOS (progressive multi-DHT). NULL = use
   * state's. */
  unsigned char * huff_dc[4];
  size_t huff_dc_len[4];
  unsigned char * huff_ac[4];
  size_t huff_ac_len[4];
  /** AC refinement (17-symbol) tables when Ah!=0; NULL = use huff_ac[]. */
  unsigned char * huff_ac_refine[4];
  size_t huff_ac_refine_len[4];
  /** @name Where the scan is in the file, for the diagnostics of a decode.
   * @{ */
  uint32_t file_index;  ///< Ordinal of its SOS among all the file's, from 0.
  /** Offset of its first entropy-coded byte, or 0 when the stream could not
   * say. */
  size_t file_offset;
  /** Offset of the marker that ended its data (where a scan that runs out
   * ran out), or 0 when the stream could not say. */
  size_t file_end;
  /** @} */
} gimg_jpeg_scan_t;

/** @name Arithmetic entropy coding (T.81 Annex D and F.1.4/F.2.4; used by
 * jpeg_entropy.c for SOF9 and SOF10 frames) */
/** @{ */

/** Statistics bins for one DC table.  T.81 F.1.4.4.1 uses 49; the extra room
 * costs nothing and keeps a corrupt index inside the array. */
#define GIMG_JPEG_ARITH_DC_BINS 64
/** Statistics bins for one AC table.  T.81 F.1.4.4.2 uses 245. */
#define GIMG_JPEG_ARITH_AC_BINS 256

/** Where the arithmetic encoder puts finished bytes.  It stuffs its own 0x00
 * after a 0xFF (B.1.1.5), so this sink takes bytes literally. */
typedef void (*jpeg_arith_emit_fn)(void * ctx, unsigned char b);

/** State of the adaptive binary arithmetic encoder (T.81 D.1). */
typedef struct {
  uint32_t c;   /**< C register (D.1.2) */
  int32_t a;    /**< A register: the current interval width */
  int ct;       /**< shift counter */
  int buffer;   /**< byte held back in case a carry reaches it; -1 = none */
  uint32_t sc;  /**< stacked 0xFF bytes a carry would turn into 0x00 */
  uint32_t zc;  /**< pending 0x00 bytes not yet written */
  jpeg_arith_emit_fn emit;
  void * ctx;
} jpeg_arith_encoder_t;

/** State of the adaptive binary arithmetic decoder (T.81 Annex D). */
typedef struct {
  const unsigned char * data; /**< entropy-coded segment */
  size_t size;
  size_t pos;
  uint32_t c;    /**< C register (D.2.3) */
  int32_t a;     /**< A register: the current interval width */
  int ct;        /**< shift counter; negative while priming */
  uint8_t marker; /**< marker that ended the segment, 0 while inside it */
} jpeg_arith_decoder_t;

/** Adaptive statistics for one scan (T.81 F.1.4.4).  Reset at the start of a
 * scan and at every restart interval (F.2.4.1). */
typedef struct {
  uint8_t dc[GIMG_JPEG_ARITH_TABLES][GIMG_JPEG_ARITH_DC_BINS];
  uint8_t ac[GIMG_JPEG_ARITH_TABLES][GIMG_JPEG_ARITH_AC_BINS];
  uint8_t fixed; /**< the fixed-probability bin used for AC signs (F.1.4.4.2) */
  /** Per-component DC conditioning category, carried between blocks
   * (F.1.4.4.1.2). */
  int dc_context[GIMG_JPEG_MAX_COMPONENTS];
  /** Per-component DC predictor (F.1.4.4.1.1). */
  int dc_pred[GIMG_JPEG_MAX_COMPONENTS];
} jpeg_arith_stats_t;

/**
 * T.81 H.1.2.3.2: a lossless statistics area is 158 bins, not the 64 a DC area
 * uses.  The first 100 are 25 sets of four, selected by the two-dimensional
 * context of Figure H.2; the remaining 58 are two magnitude chains of 29, one
 * at 100 and one at 129, chosen by how large the difference above was.
 */
#define GIMG_JPEG_ARITH_LOSSLESS_BINS 158

/** Adaptive statistics for one lossless arithmetic scan (T.81 H.1.2.3.4:
 * reset at the start of a scan and at every restart). */
typedef struct {
  uint8_t ll[GIMG_JPEG_ARITH_TABLES][GIMG_JPEG_ARITH_LOSSLESS_BINS];
} jpeg_arith_lossless_stats_t;

/** T.81 H.1.2.3.1 difference categories, in the order Figure H.2 indexes them.
 * The conditioning is two-dimensional: the difference coded for the sample to
 * the left and the one coded for the sample above both select a row and a
 * column of that array. */
#define JPEG_LL_CAT_ZERO 0
#define JPEG_LL_CAT_SMALL_POS 1
#define JPEG_LL_CAT_SMALL_NEG 2
#define JPEG_LL_CAT_LARGE_POS 3
#define JPEG_LL_CAT_LARGE_NEG 4

/** Clear every bin (T.81 H.1.2.3.4, referring to Annex D). */
void jpeg_arith_lossless_stats_reset(jpeg_arith_lossless_stats_t * s);

/**
 * Decode one modulo difference of a lossless arithmetic scan (T.81 H.1.2.3,
 * Table H.3).  @p da_cat and @p db_cat are the categories of the differences
 * coded to the left and above; @p out_cat receives this difference's category
 * so the caller can carry it on.
 */
GIMG_NODISCARD GIMG_Result jpeg_arith_lossless_decode_diff(jpeg_arith_decoder_t * d,
    jpeg_arith_lossless_stats_t * stats, const jpeg_arith_cond_t * cond,
    uint8_t tbl, int da_cat, int db_cat, int32_t * out_diff, int * out_cat);

/** Encode one modulo difference (T.81 H.1.2.3, Table H.3): the mirror of
 * jpeg_arith_lossless_decode_diff. */
void jpeg_arith_lossless_encode_diff(jpeg_arith_encoder_t * e,
    jpeg_arith_lossless_stats_t * stats, const jpeg_arith_cond_t * cond,
    uint8_t tbl, int da_cat, int db_cat, int32_t diff, int * out_cat);

/** Resynchronize at a restart marker in a lossless arithmetic scan
 * (T.81 D.2.9 and H.1.2.3.4). */
GIMG_NODISCARD GIMG_Result jpeg_arith_lossless_restart(
    jpeg_arith_decoder_t * d, jpeg_arith_lossless_stats_t * stats);

/** Set the conditioning defaults of T.81 B.2.4.3. */
void jpeg_arith_cond_defaults(jpeg_arith_cond_t * cond);

/**
 * Conditioning for a save, from the caller's options (T.81 B.2.4.3).
 *
 * Fills @p cond with B.2.4.3's defaults and then applies whatever
 * GIMG_Save_Options states, a 0 in U or Kx meaning its default. The values
 * are in range: gimg_doc_save() refuses options whose L, U or Kx are outside
 * B.2.4.3's ranges, or whose L exceeds U, before a writer runs (see
 * gimg_save_options_refusal()).
 *
 * @p options may be NULL, which is the defaults.
 */
void gimg_jpeg_cond_from_options(
    const GIMG_Save_Options * options, jpeg_arith_cond_t * cond);

/**
 * Why a progressive scan script is not one T.81 G.1.1.1 allows, or NULL when
 * it is (NULL, and a scan_count of 0, are the default script). The sentence
 * is a string literal that names jpeg_progressive_config; gimg_doc_save()
 * refuses such a script with GIMG_ERR_INVALID before a writer runs.
 */
const char * gimg_jpeg_script_refusal(
    const GIMG_JPEG_Progressive_Config * config);

/**
 * Build a DAC segment's payload (T.81 B.2.4.3).
 *
 * @p tables is how many of the four the frame uses, and @p dc_only asks for
 * the DC entries alone - which is what a lossless frame needs, its scans
 * having no AC coefficients to condition.
 *
 * One function because there are four places that write this segment, and
 * before there was one they held four copies of the same two constants.
 *
 * @param out At least 2 * 2 * GIMG_JPEG_ARITH_TABLES bytes.
 * @return The number of bytes written.
 */
size_t gimg_jpeg_build_dac(const jpeg_arith_cond_t * cond, int tables,
    int dc_only, unsigned char * out);

/**
 * @name The two forward DCTs (T.81 A.3.3)
 *
 * Both take 64 level-shifted samples in row-major order and replace them with
 * coefficients in row-major order, scaled up by eight - the convention the
 * quantization step expects.  Interchangeable at the call site on purpose: that
 * is what lets a test hand both the same block and difference the results.
 *
 * Not static, and not because anything outside this codec calls them.  The
 * reference transform's only job is to be an oracle for the fast one, and an
 * oracle nothing can reach is not one.
 * @{ */
/** The factored integer transform (GIMG_JPEG_FDCT_LOEFFLER).  Fast. */
void gimg_jpeg_fdct_islow(int32_t * data);
/** A.3.3 equation 4 in double precision (GIMG_JPEG_FDCT_REF).  Slow, and has
 * no factoring to get wrong. */
void gimg_jpeg_fdct_ref(int32_t * data);
/** @} */

/**
 * Whether entropy-coded data is left in @p d's segment after the scan's last
 * decision, past what any encoder following T.81 D.1 could have written: true,
 * and @p *out_at the offset in the segment where the unread data starts.
 *
 * The encoder emits its k-th byte after 8k + 3 renormalization shifts (D.1.6,
 * CT starts at 11) and FLUSH (D.1.8) adds two more; the decoder reads its
 * (2 + j)-th byte on shift 8(j - 1) + 1 (D.2.7, two bytes primed), and
 * renormalizes before a decision, not after, so at the end it is short by the
 * last decision's shifts, at most 15 (the smallest Qe is 1). Worked through,
 * that leaves at most one byte the encoder wrote and the decoder never read.
 * So one unread byte (with its stuffed 0x00) is not evidence of anything, and
 * zero bytes are not either: the decoder is fed zeros past the end of the
 * segment (D.2.9), so trailing zeros say nothing a missing byte does not. A
 * nonzero byte after the first unread one is data no decision claims.
 *
 * False once the decoder has reached a marker or the end of the segment.
 */
bool jpeg_arith_left_over(const jpeg_arith_decoder_t * d, size_t * out_at);

/** Start decoding an entropy-coded segment (INITDEC, T.81 D.2.8). */
void jpeg_arith_decoder_init(jpeg_arith_decoder_t * d,
    const unsigned char * data, size_t size);

/** Decode one binary decision against statistics bin @p st (DECODE, D.2.4). */
int jpeg_arith_decode(jpeg_arith_decoder_t * d, uint8_t * st);

/** Reset the adaptive statistics and predictors (T.81 F.2.4.1). */
void jpeg_arith_stats_reset(jpeg_arith_stats_t * s);

/**
 * Decode one block of a sequential arithmetic scan (T.81 F.2.4.2 and F.2.4.3).
 * @p block is 64 coefficients in zigzag order, as the Huffman path produces.
 */
GIMG_NODISCARD GIMG_Result jpeg_arith_decode_block_sequential(jpeg_arith_decoder_t * d,
    jpeg_arith_stats_t * stats, const jpeg_arith_cond_t * cond, uint8_t comp,
    uint8_t dc_tbl, uint8_t ac_tbl, int se, int16_t * block);

/** Begin an entropy-coded segment (INITENC, T.81 D.1.7). */
void jpeg_arith_encoder_init(
    jpeg_arith_encoder_t * e, jpeg_arith_emit_fn emit, void * ctx);

/** Encode one binary decision against statistics bin @p st (ENCODE, D.1.3). */
void jpeg_arith_encode(jpeg_arith_encoder_t * e, uint8_t * st, int val);

/** Terminate the segment and release every byte held for a carry (FLUSH,
 * D.1.8). */
void jpeg_arith_encoder_flush(jpeg_arith_encoder_t * e);

/** Encode one block of a sequential arithmetic scan (T.81 F.1.4.1 and
 * F.1.4.2).  @p block is 64 coefficients in zigzag order. */
void jpeg_arith_encode_block_sequential(jpeg_arith_encoder_t * e,
    jpeg_arith_stats_t * stats, const jpeg_arith_cond_t * cond, uint8_t comp,
    uint8_t dc_tbl, uint8_t ac_tbl, int se, const int16_t * block);

/** @name Progressive arithmetic encoding (T.81 G.2).  Unlike the Huffman
 * progressive encoder these need no record of the previous scan: the point
 * transform of G.1.1.1.2 is a shift, so what a scan has to say about a
 * coefficient follows from the coefficient, Ah and Al alone. */
/** @{ */
void jpeg_arith_encode_block_prog_dc_first(jpeg_arith_encoder_t * e,
    jpeg_arith_stats_t * stats, const jpeg_arith_cond_t * cond, uint8_t comp,
    uint8_t dc_tbl, int al, const int16_t * block);
void jpeg_arith_encode_block_prog_dc_refine(jpeg_arith_encoder_t * e,
    jpeg_arith_stats_t * stats, int al, const int16_t * block);
void jpeg_arith_encode_block_prog_ac_first(jpeg_arith_encoder_t * e,
    jpeg_arith_stats_t * stats, const jpeg_arith_cond_t * cond, uint8_t ac_tbl,
    int ss, int se, int al, const int16_t * block);
void jpeg_arith_encode_block_prog_ac_refine(jpeg_arith_encoder_t * e,
    jpeg_arith_stats_t * stats, uint8_t ac_tbl, int ss, int se, int ah, int al,
    const int16_t * block);
/** @} */

/** Resynchronize at a restart marker: skip it, restart the decoder and reset
 * the statistics and predictors (T.81 F.2.4.1). */
GIMG_NODISCARD GIMG_Result jpeg_arith_restart(
    jpeg_arith_decoder_t * d, jpeg_arith_stats_t * stats);

/** @name Progressive arithmetic decoding (T.81 G.2).  These are the arithmetic
 * counterparts of the four progressive procedures in jpeg_block.c.  There is no
 * EOB run to carry between blocks: the arithmetic coder sends an end-of-block
 * decision per block rather than a run across blocks (G.1.2.3). */
/** @{ */
GIMG_NODISCARD GIMG_Result jpeg_arith_decode_block_prog_dc_first(jpeg_arith_decoder_t * d,
    jpeg_arith_stats_t * stats, const jpeg_arith_cond_t * cond, uint8_t comp,
    uint8_t dc_tbl, int al, int16_t * block);
GIMG_NODISCARD GIMG_Result jpeg_arith_decode_block_prog_dc_refine(
    jpeg_arith_decoder_t * d, jpeg_arith_stats_t * stats, int al,
    int16_t * block);
GIMG_NODISCARD GIMG_Result jpeg_arith_decode_block_prog_ac_first(jpeg_arith_decoder_t * d,
    jpeg_arith_stats_t * stats, const jpeg_arith_cond_t * cond, uint8_t ac_tbl,
    int ss, int se, int al, int16_t * block);
GIMG_NODISCARD GIMG_Result jpeg_arith_decode_block_prog_ac_refine(jpeg_arith_decoder_t * d,
    jpeg_arith_stats_t * stats, uint8_t ac_tbl, int ss, int se, int al,
    int16_t * block);
/** @} */
/** @} */

/**
 * Parsed SOF fields, for every frame type this codec decodes: SOF0 (baseline),
 * SOF1 (extended sequential), SOF2 (progressive), SOF9 (extended sequential,
 * arithmetic) and SOF10 (progressive, arithmetic).  The frame header has the
 * same shape in all of them (T.81 B.2.2); which entropy coder and which coding
 * process the frame uses is carried by the marker code alone.
 */
typedef struct {
  uint8_t precision;      ///< Sample precision (8 or 12).
  uint16_t height;        ///< Image height in pixels.
  uint16_t width;         ///< Image width in pixels.
  uint8_t num_components; ///< Number of components (1..4).
  uint8_t comp_id[GIMG_JPEG_MAX_COMPONENTS]; ///< Component selector IDs.
  uint8_t h_samp[GIMG_JPEG_MAX_COMPONENTS];  ///< Horizontal sampling factor.
  uint8_t v_samp[GIMG_JPEG_MAX_COMPONENTS];  ///< Vertical sampling factor.
  uint8_t quant_tbl_id[GIMG_JPEG_MAX_COMPONENTS]; ///< Quantization table ID.
} gimg_jpeg_sof_t;

/**
 * Upper bound on frames in one hierarchical sequence (T.81 B.3.1).
 *
 * The standard sets no limit.  Each frame at least doubles a dimension when it
 * expands, so a pyramid from one sample to 65535 needs 17 frames; the
 * rest of the allowance covers sequences that refine at constant resolution.
 * A bound is needed at all because each frame owns a scan array, and a file
 * that repeats SOF forever would otherwise allocate without end.
 */
#define GIMG_JPEG_MAX_FRAMES 32u

/**
 * What the frames of a hierarchical sequence may add up to, as a multiple of
 * one frame of the size DHP declares.  A frame is decoded, expanded to the
 * next resolution and added to the reference, all in proportion to its own
 * area, and nothing in Annex J stops each of GIMG_JPEG_MAX_FRAMES frames from
 * being as large as the whole image, which would make a file of a few hundred
 * bytes cost thirty-two decodes.  A pyramid that doubles each frame's
 * dimensions sums to 4/3 of the top frame whatever its depth, so 8 leaves six
 * more full-size frames of refinement on top of one.  Areas are counted in
 * whole blocks per component, and every frame is allowed one block of each
 * so that a deep pyramid over a tiny image is not refused for its depth.
 */
#define GIMG_JPEG_HIERARCHICAL_AREA_FACTOR 8u

/** gimg_jpeg_comp_quant_t.flags */
#define GIMG_JPEG_QUANT_SCANNED 0x01u   ///< A scan carries the component.
#define GIMG_JPEG_QUANT_BOUND 0x02u     ///< Its first scan found a table.
#define GIMG_JPEG_QUANT_LATE 0x04u      ///< One was defined only after that.
#define GIMG_JPEG_QUANT_REDEFINED 0x08u ///< It changed between its scans.
#define GIMG_JPEG_QUANT_WIDE 0x10u      ///< One used had Pq = 1.

/** What the scans of one frame found of one component's quantization table
 * (T.81 B.2.2, B.2.4; gimg_jpeg_component_quant_tables()). */
typedef struct {
  uint16_t first[GIMG_JPEG_DQT_ENTRIES]; ///< In force at its first scan.
  /** In force at its latest scan; or, for a component whose first scan found
   * none, the latest definition in the frame. */
  uint16_t last[GIMG_JPEG_DQT_ENTRIES];
  uint8_t flags;       ///< GIMG_JPEG_QUANT_*.
  uint32_t scan_index; ///< The first scan carrying it, for diagnostics.
  size_t scan_offset;  ///< That scan's file offset.
} gimg_jpeg_comp_quant_t;

/**
 * One frame of a hierarchical sequence (T.81 Annex J).
 *
 * Outside hierarchical mode a JPEG file holds exactly one frame, and the doc
 * state below carries it directly.  Inside a hierarchical sequence the file is
 * a list of frames that build on one another, so each needs its own header,
 * scans, and the tables that were in force when its header was read.  Huffman
 * tables are not repeated here: each scan already snapshots the tables in force
 * at its own SOS, which is what B.2.4 requires and is finer-grained than the
 * frame.
 */
typedef struct {
  gimg_jpeg_sof_t sof;
  uint8_t sof_marker; ///< The SOFn code this frame was introduced by.
  /** T.81 J.1.3: the frame codes two's complement differences against the
   * reference components rather than the samples themselves.  True for SOF5,
   * SOF6, SOF7, SOF13, SOF14 and SOF15. */
  unsigned char is_differential;
  unsigned char is_progressive; ///< SOF2/SOF6/SOF10/SOF14.
  unsigned char is_lossless;    ///< SOF3/SOF7/SOF11/SOF15.
  unsigned char is_arithmetic;  ///< SOF9..SOF11, SOF13..SOF15.
  /** T.81 B.3.3: an EXP segment immediately before this frame header asks for
   * the reference components to be expanded by two before use.  The segment
   * applies to one frame only, so these are per-frame and not carried on. */
  unsigned char exp_h, exp_v;
  /** The quantization table each component of a DCT frame is dequantized
   * with, as the frame's scans found it (see gimg_jpeg_comp_quant_t): one
   * entry per component of sof, NULL before the first scan.  A hierarchical
   * file usually redefines tables between frames, so a frame cannot read
   * them from the document at decode time. */
  gimg_jpeg_comp_quant_t * comp_quant;
  unsigned num_scans;
  gimg_jpeg_scan_t scans[GIMG_JPEG_MAX_SCANS];
} gimg_jpeg_frame_t;

/** One APP segment's payload, kept as the file held it. */
typedef struct {
  unsigned char * data;
  size_t len;
  size_t offset; ///< File offset of the payload, 0 if unknown.
} gimg_jpeg_app_segment_t;

/**
 * Codec-private document state for JPEG (baseline or progressive).
 */
typedef struct gimg_jpeg_doc_state {
  const GIMG_Allocator * allocator;
  gimg_jpeg_sof_t sof;
  int is_progressive; ///< SOF2/SOF10 vs SOF0/SOF1/SOF9.
  /** Lossless predictive coding (SOF3/SOF11, T.81 Annex H) rather than the
   * DCT-based processes.  A different coding process, not a variation: no DCT,
   * no quantization, and sample precision from 2 to 16 (Table B.2). */
  int is_lossless;
  /** Arithmetic entropy coding (SOF9/SOF10) rather than Huffman (T.81 Annex D
   * is normative; a frame that uses it is as much a JPEG as any other). */
  int is_arithmetic;
  /** Conditioning from DAC, or the B.2.4.3 defaults when there is none. */
  jpeg_arith_cond_t arith_cond;

  /** @name Hierarchical mode (T.81 Annex J, B.3)
   *
   * A DHP segment before the first frame header turns the file into a sequence
   * of frames rather than a single one.  When that happens the fields above
   * that describe *the* frame - sof, is_progressive, is_lossless,
   * is_arithmetic, scans, num_scans - are left as the first frame's, so that
   * anything reading them sees something sane, but decoding goes through
   * frames[] instead and ignores them. */
  /** @{ */
  int is_hierarchical; ///< A DHP segment was seen (B.3.2).
  /** The DHP header: the size and sampling factors of the completed image
   * (B.3.2).  A frame header may describe something smaller; this is what the
   * sequence adds up to, and so what the decoded raster measures. */
  gimg_jpeg_sof_t dhp;
  gimg_jpeg_frame_t * frames[GIMG_JPEG_MAX_FRAMES];
  unsigned num_frames;
  /** @} */

  /** Scan currently being read, so that entropy bytes land in the right place
   * whether the scan belongs to the document (single-frame) or to one of
   * frames[] (hierarchical). */
  gimg_jpeg_scan_t * cur_scan;
  /** SOS segments read so far, whichever frame they belong to. */
  uint32_t sos_count;

  // Quantization tables: 64 entries each; -1 = not present.
  int quant_tbl_present[GIMG_JPEG_MAX_QUANT_TABLES];
  uint16_t quant_tbl[GIMG_JPEG_MAX_QUANT_TABLES][GIMG_JPEG_DQT_ENTRIES];
  /** Whether the table in force in each destination was defined with 16-bit
   * elements (Pq = 1). */
  uint8_t quant_tbl_wide[GIMG_JPEG_MAX_QUANT_TABLES];
  /** As gimg_jpeg_frame_t.comp_quant, for the one frame of a file that is
   * not hierarchical. */
  gimg_jpeg_comp_quant_t * comp_quant;

  // Huffman tables (simplified: we store raw DHT payloads for decode later).
  unsigned char * huff_dc[4]; ///< DC 0..3
  size_t huff_dc_len[4];
  unsigned char * huff_ac[4]; ///< AC 0..3 (initial/162-symbol)
  size_t huff_ac_len[4];
  unsigned char * huff_ac_refine[4]; ///< AC 0..3 refinement (17-symbol, Ah!=0)
  size_t huff_ac_refine_len[4];

  uint16_t restart_interval; ///< DRI restart interval in MCUs (0 = none).

  // Scans: one for baseline, multiple for progressive.
  unsigned num_scans;
  gimg_jpeg_scan_t scans[GIMG_JPEG_MAX_SCANS];
  /** Pillow/libjpeg compatibility: AC table was updated by a DHT between
   * scans (after first SOS). When snapshotting for the first AC-initial scan,
   * we leave scan->huff_ac NULL so the decoder uses the default AC table. */
  unsigned char ac_from_inter_scan_dht[4];

  /** Record of each DHT table (in parse order) for "last DHT before this scan"
   * (T.81 B.2.4; matches libjpeg-turbo). */
  struct {
    uint8_t tc;
    uint8_t th;
    unsigned char is_ac_refine; /**< 1 for AC 17-symbol (refinement) table. */
    unsigned char * payload;
    size_t len;
  } dht_entries[GIMG_JPEG_MAX_DHT_ENTRIES];
  size_t num_dht_entries;
  /** Index such that dht_entries[j] for j >= this are "after previous scan
   * data". Set once when we first exit the scan-data loop (before any
   * inter-scan DHT), so "first DHT after previous scan" uses the right range.
   */
  size_t last_scan_data_end_dht_index;
  /** 1 if we have set last_scan_data_end_dht_index for this inter-scan run. */
  unsigned char inter_scan_dht_index_set;

  // APP segments for metadata (round-trip).
  unsigned char * app0_jfif;
  size_t app0_jfif_len;
  size_t app0_jfif_offset; ///< File offset of its payload, 0 if unknown.
  /** Every APP0 JFXX (JFIF 1.02 extension) segment, in file order: JFIF
   * 1.02 allows several, each with a thumbnail. Each is a thumbnail item and
   * a raw block of its own (GIMG_JPEG_RAW_APP0_JFXX). */
  gimg_jpeg_app_segment_t * app0_jfxx;
  size_t app0_jfxx_count;
  /** Every JFIF APP0 but the document's (app0_jfif), in file order: a
   * second one is damage (JFIF has one, directly after SOI), and both
   * readings are kept, each a raw block (GIMG_JPEG_RAW_APP0) behind the
   * document's. GIMG_Load_Options.jpeg_duplicate_jfif says which is the
   * document's. */
  gimg_jpeg_app_segment_t * app0_jfif_more;
  size_t app0_jfif_more_count;
  unsigned char * app1_exif;
  size_t app1_exif_len;
  size_t app1_exif_offset; ///< File offset of its payload, 0 if unknown.
  /** Every Exif APP1 behind the first (app1_exif, the document's), in
   * file order: damage (Exif has one), each kept as a raw block
   * (GIMG_JPEG_RAW_APP1_EXIF) behind the document's. */
  gimg_jpeg_app_segment_t * app1_exif_more;
  size_t app1_exif_more_count;
  /** What decoding each thumbnail at load recovered from, indexed by its
   * item's index less one (an item with no entry here, or an empty one,
   * recovered from nothing), reported again by each decode of that item. */
  gimg_recovery_log_t * thumb_logs;
  size_t thumb_log_count;
  unsigned char * app1_xmp;
  size_t app1_xmp_len;
  size_t app1_xmp_offset; ///< File offset of its payload, 0 if unknown.
  unsigned char * app2_icc;
  size_t app2_icc_len;
  /** Where the APP2 segment that completed the profile starts. */
  size_t app2_icc_offset;
  /** The profile is not one a transform could use (color_desc_internal.h):
   * kept in the document's raw blocks as the file holds it, and left out of
   * every decoded raster's colour description. */
  bool app2_icc_unusable;
  /** For multi-segment ICC: number of chunks (0 = single segment or none).
   * When > 0, app2_icc points to assembled profile only; chunk payloads stored
   * for round-trip in app2_icc_chunk_* and in meta_raw APP2_ICC_CHUNKS. */
  unsigned app2_icc_num_chunks;
  /** Expected total chunks (multi-segment); 0 until first multi-segment seen.
   */
  unsigned app2_icc_total_chunks;
  /** Chunks received so far (multi-segment). */
  unsigned app2_icc_chunks_received;
  /** Full segment payload (ICC_PROFILE\0 + index + total + data) per chunk. */
  unsigned char * app2_icc_chunk_payload[GIMG_JPEG_MAX_ICC_CHUNKS];
  size_t app2_icc_chunk_len[GIMG_JPEG_MAX_ICC_CHUNKS];
  unsigned char * app13; ///< APP13 IPTC/Photoshop payload when
                         ///< "Photoshop 3.0\0"; else in unknown.
  size_t app13_len;
  unsigned char *
      app14; ///< APP14 Adobe payload when "Adobe\0"; else in unknown.
  size_t app14_len;
  /** APP14 Adobe transform: 0=unknown, 1=YCbCr, 2=YCCK. Used for 4-component
   * decode. */
  uint8_t adobe_transform;
  /** COM segment(s) for round-trip: concatenated (2-byte BE length + payload)
   * per COM, in read order. */
  unsigned char * com_combined;
  size_t com_combined_size;
  /** Unknown APP segments (APP3–APP15 and unhandled APP0/1/2): (marker + 2-byte
   * BE length + payload) per segment, in read order. */
  unsigned char * unknown_app_combined;
  size_t unknown_app_combined_size;
} gimg_jpeg_doc_state_t;

/**
 * The quantization table each component of a DCT frame is dequantized with,
 * by gimg_jpeg_component_quant_tables(): out[i] for component i of @p sof, or
 * NULL where there is none.
 *
 * T.81 B.2.2 binds a component's table at the scans that carry it: it "shall
 * have been installed in this destination by the time the decoder is ready to
 * decode the scan(s) containing component Ci", and the destination "shall not
 * be re-specified, or its contents changed, until all scans containing Ci
 * have been completed" (B.2.4 says the same of progressive scans).  So a
 * definition may stand anywhere before the component's first scan, in a
 * hierarchical frame as in any other, and a destination may be redefined
 * once the scans of the components that use it are done.
 *
 * The three things a file can do against that are read and reported as
 * damage through @p options (once each per frame):
 *  - no definition before the component's first scan: the last one in the
 *    frame is used, as a decoder that dequantizes when the frame is complete
 *    does (stb_image and Go's image/jpeg; libjpeg refuses such a file);
 *    none at all leaves NULL;
 *  - the destination changed between two scans of the component: the table of
 *    its first scan is used (libjpeg), or under
 *    GIMG_JPEG_REQUANTIZED_LAST that of its last (stb_image, Go's image/jpeg
 *    and image-rs jpeg-decoder);
 *  - 16-bit elements (Pq = 1) at 8-bit sample precision (B.2.4.1: Pq "shall
 *    be zero"): read as written, as every decoder compared reads them.
 *
 * A component no scan carries has only zero coefficients; it takes whatever
 * its destination holds, and is not reported here.
 *
 * @param state The document.
 * @param options The decode's options (may be NULL).
 * @param sof The frame's header.
 * @param bound The frame's comp_quant (may be NULL: no scan was read).
 * @param out Receives sof->num_components pointers.
 * @return GIMG_OK, or under strict GIMG_ERR_CORRUPT, or GIMG_ERR_OOM.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_component_quant_tables(
    const struct gimg_jpeg_doc_state * state,
    const GIMG_Decode_Options * options, const gimg_jpeg_sof_t * sof,
    const gimg_jpeg_comp_quant_t * bound,
    const uint16_t * out[GIMG_JPEG_MAX_COMPONENTS]);


/**
 * @brief Tell a decoded raster what its samples mean.
 *
 * Attaches the ICC profile the file's APP2 segments carried and, for a
 * four-component frame, the polarity of its ink amounts.  Both are properties
 * of the file rather than of the coding process, so every decode path calls
 * this rather than deciding for itself - they used not to agree.
 *
 * Does nothing when there is nothing to say.
 *
 * @param state The document state holding any assembled APP2 profile.
 * @param num_comp Components in the frame.
 * @param raster The raster to tag.
 * @return GIMG_OK, or GIMG_ERR_OOM when the raster could not take its copy of
 *   the profile (the raster is then as it was; the caller fails the decode).
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_attach_color(
    const gimg_jpeg_doc_state_t * state, uint8_t num_comp,
    GIMG_Raster * raster);

/**
 * @brief Put a CMYK raster's samples the way a JPEG holds them.
 *
 * A JPEG's four-component samples are the Adobe convention - 0 is full ink -
 * which is what GCOL_CMYK_POLARITY_INK means.  A raster whose samples mean
 * GCOL_CMYK_POLARITY_REFLECTION holds the complement, and writing it as it
 * stands would produce a photographic negative of the picture the caller
 * labelled.  Such a raster is copied and complemented; an INK raster is left
 * alone.  An unstated polarity means what gimg_save_cmyk_polarity() says,
 * the same for every writer: by default 0 is no ink, and it is complemented.
 * (Until 2026-11-30 it was taken to be JPEG's own convention, so one raster
 * was opposite pictures as JPEG and as TIFF.)
 *
 * @param raster The raster about to be encoded.
 * @param options The save's options (cmyk_unstated), or NULL.
 * @param out_raster Receives a new raster the caller owns when one was
 *   needed, and NULL when the samples are already right, which is the usual
 *   case and is not an error.
 * @return GIMG_OK, GIMG_ERR_OOM, or GIMG_ERR_UNSUPPORTED for a sample width
 *   this cannot complement.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_cmyk_to_file_polarity(
    const GIMG_Raster * raster, const GIMG_Save_Options * options,
    GIMG_Raster ** out_raster);


/**
 * Huffman decode table built from DHT payload (used by bitstream/block decode).
 */
typedef struct {
  uint16_t min_code[17];   ///< Minimum Huffman code for each bit length 1..16.
  uint16_t max_code[17];   ///< Maximum Huffman code for each bit length.
  uint16_t base_index[17]; ///< Base index into values[] for each bit length.
  uint8_t values[256]; ///< Decoded symbol values (DC size or AC (run,size)).
  int num_values;      ///< Number of entries in values[].
} gimg_jpeg_huff_table_t;

/**
 * Bitstream over JPEG scan data (MSB first; 0xFF 0x00 is data, not marker).
 * Used by jpeg_bitstream.c and jpeg_block.c for entropy decode.
 */
typedef struct {
  const unsigned char * data;     ///< Scan data (after SOS, before EOI).
  size_t size;                    ///< Length of data in bytes.
  size_t byte_off;                ///< Current byte offset.
  int bit_off;                    ///< Current bit offset within byte (0..7).
  /** GIMG_Decode_Options.jpeg_zero_fill_truncated_scans: once the data is
   * used up, read zero bits, and decode a pattern no code matches as symbol 0.
   * Set by the caller after jpeg_bitstream_init(). */
  int zero_fill;
  int expect_rst;         ///< Next 0xFF 0xDx is RST marker (restart).
  int rst_just_skipped;   ///< Caller should reset DC predictor.
  /** @name What the reader recovered from, for the caller to report once the
   * scan is done.  Each `_at` is the byte offset into @a data where it first
   * happened.  @{ */
  int zero_filled;     ///< zero_fill supplied bits or a symbol.
  size_t zero_filled_at;
  int ran_short;       ///< The last block ran out of data; its rest is zero.
  size_t ran_short_at;
  int rst_missing;     ///< A restart marker was not where an interval ends.
  size_t rst_missing_at;
  unsigned rst_next;   ///< The number (0-7) the next restart marker carries.
  int rst_wrong;       ///< A restart marker carried another number.
  size_t rst_wrong_at;
  /** @} */
} gimg_jpeg_bitstream_t;

/** A block decoder whose data ran out: when it is the scan's last block,
 * note the recovery and return 1 (finish the block with zeros); otherwise
 * return 0 (the scan is corrupt). */
static inline int jpeg_bitstream_last_block_short(
    gimg_jpeg_bitstream_t * bs, int is_last_block) {
  if (!is_last_block) {
    return 0;
  }
  if (!bs->ran_short) {
    bs->ran_short = 1;
    bs->ran_short_at = bs->byte_off;
  }
  return 1;
}

/**
 * Read and verify SOI (0xFF 0xD8) at current stream position.
 *
 * @param stream Stream positioned at expected SOI.
 * @return GIMG_OK if SOI present, GIMG_ERR_FORMAT otherwise.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_verify_soi(GIMG_Stream * stream);

/**
 * Read next marker (0xFF + marker_byte). Handles byte stuffing (0xFF 0x00).
 * @param stream Stream at any position (will consume to next 0xFF).
 * @param out_marker Filled with marker byte (0xD8, 0xC0, etc.).
 * @param out_skipped When not NULL, the number of bytes skipped on the way
 *   that were neither the marker nor 0xFF fill bytes before it (B.1.1.2).
 * @return GIMG_OK, GIMG_ERR_IO, or GIMG_ERR_FORMAT if stream ends before
 * marker.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_read_marker(
    GIMG_Stream * stream, uint8_t * out_marker, size_t * out_skipped);

/** True for the markers T.81 B.1.1.3 Table B.1 gives no length field: SOI,
 * EOI, TEM and RST0-RST7.  Defined in jpeg_load.c. */
bool gimg_jpeg_marker_has_no_length(uint8_t marker);

/** Install a DQT segment's tables (T.81 B.2.4.1).  Defined in jpeg_load.c. */
GIMG_NODISCARD GIMG_Result gimg_jpeg_apply_dqt(gimg_jpeg_doc_state_t * state,
    const unsigned char * payload, size_t payload_size,
    const char ** out_why);

/** Install a DAC segment's conditioning (T.81 B.2.4.3).  In jpeg_load.c. */
GIMG_NODISCARD GIMG_Result gimg_jpeg_apply_dac(gimg_jpeg_doc_state_t * state,
    const unsigned char * payload, size_t payload_size, const char ** out_why);

/** Install a DRI segment's restart interval (T.81 B.2.4.4).  In jpeg_load.c. */
GIMG_NODISCARD GIMG_Result gimg_jpeg_apply_dri(gimg_jpeg_doc_state_t * state,
    const unsigned char * payload, size_t payload_size, const char ** out_why);

/**
 * Install a table set read from an abbreviated table-specification stream
 * (T.81 B.4) into a fresh document state.  Defined in jpeg_abbreviated.c.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_tables_install(const GIMG_JPEG_Tables * tables,
    gimg_jpeg_doc_state_t * state, const GIMG_Allocator * alloc,
    const char ** out_why);

/**
 * Read segment length (big-endian 2 bytes). Only valid for markers that have a
 * length (not SOI, EOI, RST).
 *
 * @param stream Stream positioned after marker bytes.
 * @param out_length Filled with length (includes the 2 length bytes).
 * @return GIMG_OK or GIMG_ERR_FORMAT.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_read_segment_length(
    GIMG_Stream * stream, uint16_t * out_length);

/**
 * Load JPEG document: parse segments, build doc state, create GIMG_Doc with one
 * item. Enforces GIMG_Limits (max_chunk_size for segment payload). Fills
 * diagnostics on error (codec "jpeg", offset, marker).
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_load(GIMG_Codec * codec, GIMG_Stream * stream,
    const GIMG_Load_Options * options, GIMG_Diagnostics * diagnostics,
    GIMG_Doc ** out_doc);

/**
 * Load a JPEG that came from inside another file: an embedded thumbnail, or
 * a TIFF's JPEG-compressed strip.
 *
 * Unlike gimg_doc_load() this does not sniff the format - the bytes are a
 * JPEG or they are refused, so a file cannot name itself, or another format,
 * as its own strip - and it does not extract thumbnails, so nesting stops
 * here.  A caller's limits are carried on the document as gimg_doc_load()
 * carries them.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_load_nested(GIMG_Stream * stream,
    const GIMG_Load_Options * options, GIMG_Diagnostics * diagnostics,
    GIMG_Doc ** out_doc);

/**
 * gimg_jpeg_tables_load() on @p alloc (NULL: the default), which the tables
 * keep for gimg_jpeg_tables_destroy(): a TIFF's JPEGTables, read on the
 * TIFF document's allocator like the rest of its page.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_tables_load_with_allocator(
    const GIMG_Allocator * alloc, GIMG_Stream * stream,
    GIMG_JPEG_Tables ** out_tables);

/**
 * Reassemble the file's extended XMP (Adobe XMP Specification Part 3) from the
 * unknown APP segments the loader set aside, once every segment has been read.
 *
 * Kept only when the main packet names a GUID through xmpNote:HasExtendedXMP,
 * the segments carrying that GUID agree about the full length, cover every
 * byte of it (in any order, overlapping only where they agree), and the MD5
 * digest of what they make is the GUID. The segments it is made of then leave
 * the unknown list, so that a save does not write them twice. Anything less is
 * a recovery (a warning, refused under strict) and the segments stay in the
 * unknown list, as they were: one each for extended segments with no main
 * packet, or a main packet that does not parse or names no GUID; segments of
 * another GUID; a GUID no segment carries; segments that disagree, run past
 * the length they state, leave a gap, or do not match the digest. A length
 * past max_metadata_size is GIMG_ERR_LIMIT; past the built-in guard (no cap
 * set) the segments are left as they are, and said.
 *
 * @param out On GIMG_OK, the reassembled serialization (allocated with the
 *   state's allocator) or NULL when there is none to keep.
 * @return GIMG_OK, GIMG_ERR_LIMIT, or GIMG_ERR_OOM.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_xmp_reassemble(
    gimg_jpeg_doc_state_t * state, const GIMG_Limits * limits,
    GIMG_Diagnostics * diagnostics, unsigned char ** out, size_t * out_len);

/**
 * Free codec-private state (called when document is destroyed).
 */
void gimg_jpeg_free_doc_state(GIMG_Codec * codec, void * codec_private);

/**
 * Decode item to raster: dispatch to baseline or progressive path.
 *
 * Non-primary items (e.g. EXIF thumbnail) may have pre-decoded raster;
 * returns a copy. Primary item uses codec_private to choose baseline or
 * progressive decode.
 *
 * @param codec JPEG codec.
 * @param item Document item (index 0 = primary image).
 * @param options Decode options (limits, etc.).
 * @param out_raster Output raster (set to NULL on error).
 * @return GIMG_OK, GIMG_ERR_INTERNAL, GIMG_ERR_UNSUPPORTED, or codec result.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_decode(GIMG_Codec * codec, const GIMG_Item * item,
    const GIMG_Decode_Options * options, GIMG_Raster ** out_raster);

/**
 * Baseline decode: entropy decode, dequant, IDCT, upsample, color convert.
 * Used by gimg_jpeg_decode when !is_progressive. Internal.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_decode_baseline(const gimg_jpeg_doc_state_t * state,
    const GIMG_Decode_Options * options, GIMG_Raster ** out_raster);

/**
 * Progressive decode: multiple scans (DC then AC spectral/approximation),
 * then dequant, IDCT, upsample, color convert. Internal.
 */
/** Encode a raster as a lossless frame (T.81 Annex H).  Produces the
 * entropy-coded scan and, for a Huffman frame, the DHT payload that goes with
 * it; the caller writes the segments.  Precision follows the raster (8, 12 or
 * 16).  @p arithmetic selects SOF11 over SOF3, in which case no DHT is
 * produced because an arithmetic frame carries none. */
/**
 * Build a Huffman table from symbol frequencies (T.81 Annex K.2).  Defined in
 * jpeg_encode.c; see the comment there for why the fixed tables of Annex K are
 * not enough for a lossless or a differential frame.
 *
 * @param freq  Frequencies, and **it must hold num_symbols + 1 entries**: the
 *   generator writes a reserved symbol of frequency one at freq[num_symbols],
 *   so that the longest codeword is spent on something that never occurs and
 *   the all-ones codeword T.81 C.2 reserves stays free.  Every caller sizes
 *   for this today (dc_freq[17] for 16, ac_freq[257] for 256), and the array
 *   is consumed: the merge writes back into it, so pass a copy if the counts
 *   are still wanted afterwards.
 */
void jpeg_gen_huff_table(uint32_t * freq, int num_symbols,
    unsigned char bits[17], unsigned char * vals, int * out_n);

/**
 * Encode the single scan of a differential sequential DCT frame (T.81 SOF5 or
 * SOF13, Annex J), building the Huffman tables it needs as it goes.
 *
 * The coefficients come from a buffer laid out exactly as the sequential
 * encoder's, but taken from a differential input: no level shift, and the DC
 * coefficient is written directly rather than as a difference from the
 * previous block (J.1.3.1).  The tables are optimized for this frame rather
 * than taken from Annex K, because Table J.2's extra AC category is not in any
 * Annex K table; *out_dht receives the DHT payload to write beside the scan,
 * with the DC table as destination 0 and the AC table as destination 0.
 */
/**
 * Forward-transform and quantize a differential frame's planes (T.81 J.1.3.1:
 * the FDCT is taken without the level shift).  Defined in jpeg_encode.c.
 * Sampling is 4:4:4, so the buffer is blocks in raster order with the
 * components interleaved.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_fill_coef_buffer_differential(uint32_t width,
    uint32_t height, int num_components, const int32_t * const * planes,
    const size_t * plane_stride, const uint8_t * tbl_sel,
    const uint16_t * quant_luma,
    const uint16_t * quant_chroma, unsigned fdct_method, int16_t * coef_buffer,
    size_t * out_total_blocks);

GIMG_NODISCARD GIMG_Result gimg_jpeg_encode_differential_scan(uint32_t width, uint32_t height,
    int num_components, const int16_t * coef_buffer, size_t total_blocks,
    const uint8_t * h_samp, const uint8_t * v_samp,
    const GIMG_Allocator * alloc, uint16_t restart_interval,
    unsigned char ** out_scan_data, size_t * out_scan_size,
    unsigned char ** out_dht, size_t * out_dht_len);

/**
 * Encode the scan of a non-differential lossless frame (T.81 SOF3 or SOF11)
 * from signed component planes.
 *
 * The primitive the raster entry point is built on, so that the hierarchical
 * path - whose planes are levels of a pyramid and never were a raster - runs
 * the identical prediction walk.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_encode_lossless_planes(const GIMG_Allocator * alloc,
    const int32_t * const * planes, const size_t * plane_stride, uint32_t width,
    uint32_t height, int num_comp, int precision, int psv,
    uint16_t restart_interval, int arithmetic,
    const jpeg_arith_cond_t * cond, unsigned char ** out_scan_data,
    size_t * out_scan_size, unsigned char ** out_dht, size_t * out_dht_len);

/**
 * Encode the scan of a differential lossless frame (T.81 SOF7 or SOF15).
 *
 * J.1.3.2 requires the prediction selection value to be zero there - Table
 * H.1's "no prediction" - so the difference coded for each sample is the
 * difference image's own value, and the frame reconstructs exactly.  The
 * planes are signed because a difference is.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_encode_lossless_differential(const GIMG_Allocator * alloc,
    const int32_t * const * planes, const size_t * plane_stride, uint32_t width,
    uint32_t height, int num_comp, uint16_t restart_interval, int arithmetic,
    const jpeg_arith_cond_t * cond, unsigned char ** out_scan_data,
    size_t * out_scan_size, unsigned char ** out_dht, size_t * out_dht_len);

/**
 * One scan of a lossless frame, with the Huffman table its own differences
 * generated (Annex K.2; the fixed tables of Annex K stop short of a lossless
 * difference's categories).
 */
typedef struct {
  unsigned char * data;
  size_t size;
  unsigned char * dht;
  size_t dht_len;
  /** Which component this scan carries, or 0xFF for all of them interleaved. */
  uint8_t component;
} gimg_jpeg_lossless_scan_t;

/**
 * Encode a lossless frame (T.81 SOF3, or SOF11 with the arithmetic coder).
 *
 * Produces one interleaved scan for a frame of up to four components and one
 * scan per component beyond that, because B.2.3 Table B.3 caps Ns at 4 whatever
 * Nf is.  @p out_scans must have room for GIMG_JPEG_MAX_COMPONENTS entries.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_encode_lossless(const GIMG_Allocator * alloc,
    const GIMG_Raster * raster, int psv, uint16_t restart_interval,
    int arithmetic, const jpeg_arith_cond_t * cond,
    gimg_jpeg_lossless_scan_t * out_scans,
    unsigned * out_num_scans, uint32_t * out_width, uint32_t * out_height,
    int * out_num_components, int * out_precision);

/** Decode a lossless frame (SOF3, T.81 Annex H). */
/**
 * Widen a sample from one precision to another by bit replication.
 *
 * The rule the rest of the library uses (src/ops/bitdepth.c), generalized: a
 * lossless frame may declare any precision from 2 to 16 (T.81 Table B.2), so
 * the fixed 8-to-16 and 12-to-16 helpers are not enough.  Replication maps the
 * full source range onto the full destination range - all-ones stays all-ones -
 * which left-justification does not.  Defined in jpeg_lossless.c.
 */
uint32_t jpeg_sample_widen(uint32_t v, int from, int to);

/**
 * Decode one lossless difference value (T.81 H.1.2.2).  Defined in
 * jpeg_lossless.c.
 *
 * The categories are the DC ones of F.1.2.1 extended by one: SSSS runs to 16,
 * and 16 is a special case that carries no additional bits and always means
 * 32768.
 */
GIMG_NODISCARD GIMG_Result jpeg_lossless_decode_diff(gimg_jpeg_bitstream_t * bs,
    const gimg_jpeg_huff_table_t * tbl, int32_t * out_diff);

/** Predict a sample from its neighbors (T.81 H.1.2.1, Table H.1).  Defined in
 * jpeg_lossless.c; the hierarchical path needs it for the non-differential
 * lossless frames of a sequence. */
int32_t jpeg_lossless_predict(int psv, int32_t ra, int32_t rb, int32_t rc);

GIMG_NODISCARD GIMG_Result gimg_jpeg_decode_lossless(const gimg_jpeg_doc_state_t * state,
    const GIMG_Decode_Options * options, GIMG_Raster ** out_raster);

/**
 * One frame of a hierarchical encode, ready for the marker writer.
 *
 * The frames are produced together because each depends on the reconstruction
 * of the one before it (J.1.1), so they cannot be written as they are made
 * without the stream writer knowing about pyramids.
 */
/** Most scans one frame of a hierarchical sequence can carry.  A progressive
 * frame writes one DC scan and one AC scan per component (G.1.2.2). */
#define GIMG_JPEG_MAX_HIER_SCANS (1u + GIMG_JPEG_MAX_COMPONENTS)

/** One entropy-coded scan of a hierarchical frame, with its scan header. */
typedef struct {
  unsigned char * data;
  size_t size;
  uint8_t ns; ///< Components in this scan; B.2.3 caps it at 4.
  uint8_t comp[GIMG_JPEG_MAX_SCAN_COMPONENTS];  ///< Zero-based frame indices.
  uint8_t td_ta[GIMG_JPEG_MAX_SCAN_COMPONENTS]; ///< Td high nibble, Ta low.
  /** B.2.3 for a DCT frame, H.1 for a lossless one: there Ss is the predictor
   * selection value (0 in a differential frame, J.1.3.2), Se is zero and Al is
   * the point transform. */
  uint8_t ss, se, ah, al;
} gimg_jpeg_enc_scan_t;

typedef struct {
  uint8_t sof_marker; ///< SOF1/3/2 for the first frame, SOF5/7/6 after.
  uint8_t precision;  ///< P for this frame (T.81 B.2.2).
  /** Write the extended Huffman tables rather than Annex K's.  A differential
   * frame's coefficients need a category Annex K does not have (J.1.3.1 gives
   * the difference image samples one more bit than a level-shifted one), and
   * the progressive scan encoder does not generate tables of its own, so a
   * progressive pyramid uses the wider fixed set throughout. */
  uint8_t extended_tables;
  uint16_t width, height;
  unsigned char exp_h, exp_v; ///< EXP to write before this frame (B.3.3).
  /** DHT payload for this frame, or NULL when the frame is arithmetic or uses
   * the default tables.  A differential DCT frame always carries one: Table
   * J.2's extra AC category is in no Annex K table, and so does a lossless
   * frame, whose difference categories run to 16 (H.1.2.2). */
  unsigned char * dht;
  size_t dht_len;
  unsigned num_scans;
  gimg_jpeg_enc_scan_t scans[GIMG_JPEG_MAX_HIER_SCANS];
} gimg_jpeg_enc_frame_t;

/**
 * Encode a raster as a hierarchical sequence (T.81 Annex J, J.1).
 *
 * Produces @p levels + 1 frames into @p frames, which must have room for that
 * many: one non-differential frame at the smallest resolution and @p levels
 * differential frames, each doubling it.  Sampling is 4:4:4 throughout and the
 * raster must be 8-bit; see the file comment in jpeg_hierarchical_encode.c.
 * The caller writes the markers and frees with gimg_jpeg_free_enc_frames.
 */
/**
 * Which coding process the frames of a hierarchical sequence use (B.3.1: every
 * frame of a sequence is the same process, differential or not).
 */
typedef enum {
  GIMG_JPEG_HIER_SEQUENTIAL = 0, ///< SOF1/SOF5, or SOF9/SOF13 arithmetic.
  GIMG_JPEG_HIER_PROGRESSIVE,    ///< SOF2/SOF6, or SOF10/SOF14 arithmetic.
  GIMG_JPEG_HIER_LOSSLESS        ///< SOF3/SOF7, or SOF11/SOF15 arithmetic.
} gimg_jpeg_hier_process_t;

GIMG_NODISCARD GIMG_Result gimg_jpeg_encode_hierarchical(const GIMG_Allocator * alloc,
    const GIMG_Raster * raster, int levels, int arithmetic,
    gimg_jpeg_hier_process_t process, int lossless_psv,
    const jpeg_arith_cond_t * cond, unsigned fdct_method,
    uint16_t restart_interval,
    const uint16_t * quant_luma, const uint16_t * quant_chroma,
    gimg_jpeg_enc_frame_t * frames, unsigned * out_num_frames,
    int * out_num_components, int * out_precision);

/** Free the scan data and tables of an encoded sequence. */
void gimg_jpeg_free_enc_frames(const GIMG_Allocator * alloc,
    gimg_jpeg_enc_frame_t * frames, unsigned num_frames);

/**
 * Decode a hierarchical sequence (T.81 Annex J).
 *
 * The frames are decoded in order into reference components, each frame either
 * replacing them (non-differential) or being added to them (differential,
 * J.2.1), with the reference expanded by two beforehand where an EXP segment
 * asked for it.  The completed components are then converted to a raster at
 * the DHP size.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_decode_hierarchical(const gimg_jpeg_doc_state_t * state,
    const GIMG_Decode_Options * options, GIMG_Raster ** out_raster);

/**
 * Decode every scan of a progressive frame into its coefficient buffers
 * (T.81 Annex G).  Defined in jpeg_entropy.c; see the comment there.
 *
 * Shared with the hierarchical path, whose differential progressive frames
 * (SOF6, SOF14) read their scans the same way and differ only in the two
 * points of J.2.3.1 - @p differential covers the one that belongs here, the DC
 * coefficient decoded directly rather than predicted.
 */
GIMG_NODISCARD GIMG_Result jpeg_decode_progressive_scans(const gimg_jpeg_doc_state_t * state,
    const GIMG_Decode_Options * options,
    const gimg_jpeg_sof_t * sof, const gimg_jpeg_scan_t * scans,
    unsigned num_scans, int is_arithmetic, int differential, int sequential,
    uint32_t mcu_per_row,
    uint32_t mcu_per_col, const uint32_t * blk_w, const uint32_t * blk_h,
    const uint32_t * grid_w, int16_t * const * coef_blocks);

GIMG_NODISCARD GIMG_Result gimg_jpeg_decode_progressive(const gimg_jpeg_doc_state_t * state,
    const GIMG_Decode_Options * options, GIMG_Raster ** out_raster);

/**
 * Save document to JPEG stream.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_save(GIMG_Codec * codec, const GIMG_Doc * doc,
    GIMG_Stream * stream, const char * format_name,
    const GIMG_Save_Options * options, GIMG_Save_Report * report);

/**
 * Encode baseline scan: component buffers (Y or Y/Cb/Cr), produce scan data.
 * h_samp and v_samp may be NULL for 4:4:4 (all 1s). Otherwise h_samp[c],
 * v_samp[c] for each component (1 or 2 for 4:2:0/4:2:2). Caller frees
 * *out_scan_data with document allocator.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_encode_baseline_scan(uint32_t width, uint32_t height,
    int num_components, const unsigned char * comp0,
    const unsigned char * comp1, const unsigned char * comp2, size_t stride0,
    size_t stride1, size_t stride2, const uint8_t * h_samp,
    const uint8_t * v_samp, const uint16_t * quant_luma,
    const uint16_t * quant_chroma, const GIMG_Allocator * alloc,
    uint16_t restart_interval, unsigned char ** out_scan_data,
    size_t * out_scan_size);

/** Encode baseline (single scan) from coefficient buffer; same block order as
 * gimg_jpeg_progressive_fill_coef_buffer. Used so baseline and progressive
 * use identical coefficients and decode to identical pixels. */
GIMG_NODISCARD GIMG_Result gimg_jpeg_encode_baseline_scan_from_coef_buffer(
    uint32_t GIMG_MAYBE_UNUSED(width), uint32_t GIMG_MAYBE_UNUSED(height),
    int num_components, const int16_t * coef_buffer, size_t total_blocks,
    const uint8_t * h_samp, const uint8_t * v_samp, const uint8_t * tbl_sel,
    const GIMG_Allocator * alloc, uint16_t restart_interval,
    unsigned char ** out_scan_data, size_t * out_scan_size);

/** Baseline sequential from coef buffer with extended DHT (12-bit). */
/** Sequential scan with arithmetic entropy coding (SOF9).  Same coefficient
 * buffer and MCU walk as the Huffman version; see the definition. */
GIMG_NODISCARD GIMG_Result gimg_jpeg_encode_arith_scan_from_coef_buffer(uint32_t width,
    uint32_t height, int num_components, const int16_t * coef_buffer,
    size_t total_blocks, const uint8_t * h_samp, const uint8_t * v_samp, const uint8_t * tbl_sel,
    const jpeg_arith_cond_t * cond, const GIMG_Allocator * alloc,
    uint16_t restart_interval, int differential,
    unsigned char ** out_scan_data, size_t * out_scan_size);

GIMG_NODISCARD GIMG_Result gimg_jpeg_encode_baseline_scan_from_coef_buffer_extended(
    uint32_t width, uint32_t height, int num_components,
    const int16_t * coef_buffer, size_t total_blocks, const uint8_t * h_samp,
    const uint8_t * v_samp, const uint8_t * tbl_sel, const GIMG_Allocator * alloc,
    uint16_t restart_interval, unsigned char ** out_scan_data,
    size_t * out_scan_size);

/** Fill coefficient buffer for progressive encode (DCT, quant, zigzag; MCU
 * order). Caller allocates coef_buffer for *out_total_blocks * 64 int16_t.
 * fdct_method: GIMG_JPEG_FDCT_LOEFFLER (0) or GIMG_JPEG_FDCT_REF (1).
 * quant_method: GIMG_JPEG_QUANT_RECIP (0) or GIMG_JPEG_QUANT_DIV (1). */
GIMG_NODISCARD GIMG_Result gimg_jpeg_progressive_fill_coef_buffer(uint32_t width,
    uint32_t height, int num_components, const unsigned char * const * comps,
    const size_t * strides, const uint8_t * h_samp, const uint8_t * v_samp,
    const uint8_t * tbl_sel, const uint16_t * quant_luma,
    const uint16_t * quant_chroma, unsigned fdct_method, unsigned quant_method,
    int16_t * coef_buffer, size_t * out_total_blocks);

/** Encode one progressive scan from coefficient buffer. Supports Ah>0
 * (refinement). Caller frees *out_scan_data.
 * state_after_scan_out: optional; when non-NULL and scan is AC initial, filled.
 * state_after_previous_scan: optional; when non-NULL and scan is AC refinement,
 * used. */
/** One progressive scan with arithmetic entropy coding (SOF10).  See the
 * definition; it needs no previous-scan state. */
GIMG_NODISCARD GIMG_Result gimg_jpeg_encode_arith_progressive_scan(uint32_t width,
    uint32_t height, int num_components, const int16_t * coef_buffer,
    size_t total_blocks, const uint8_t * h_samp, const uint8_t * v_samp, const uint8_t * tbl_sel,
    int differential, uint8_t Ss, uint8_t Se, uint8_t Ah, uint8_t Al,
    const jpeg_arith_cond_t * cond, const GIMG_Allocator * alloc,
    uint16_t restart_interval, unsigned char ** out_scan_data,
    size_t * out_scan_size);

GIMG_NODISCARD GIMG_Result gimg_jpeg_encode_progressive_scan(uint32_t width, uint32_t height,
    int num_components, const int16_t * coef_buffer, size_t total_blocks,
    const uint8_t * h_samp, const uint8_t * v_samp, const uint8_t * tbl_sel,
    uint8_t Ss, uint8_t Se, uint8_t Ah, uint8_t Al, const GIMG_Allocator * alloc,
    uint16_t restart_interval, unsigned char ** out_scan_data,
    size_t * out_scan_size);

/** Fill scaled default quant tables (quality 1..100). */
void gimg_jpeg_default_quant_scaled(
    unsigned quality, uint16_t * quant_luma, uint16_t * quant_chroma);

/** Fill 16-bit quant table entries for the 12-bit DQT (quality 1..100). */
void gimg_jpeg_default_quant_scaled_16bit(
    unsigned quality, uint16_t * quant_luma, uint16_t * quant_chroma);

/** Fill 12-bit quant tables (Pq=1; 16-bit table entries). */
void gimg_jpeg_default_quant_scaled_12bit(
    unsigned quality, uint16_t * quant_luma, uint16_t * quant_chroma);

/** Write standard DHT segments (DC0, AC0, DC1, AC1) to stream. */
GIMG_NODISCARD GIMG_Result gimg_jpeg_write_standard_dht(
    GIMG_Stream * stream, size_t * out_bytes_written);

/** Write extended DHT for 12-bit (DC 0..16, AC 242 symbols). */
GIMG_NODISCARD GIMG_Result gimg_jpeg_write_standard_dht_extended(
    GIMG_Stream * stream, size_t * out_bytes_written);

/** Fill coefficient buffer for 12-bit (samples 0..4095, level shift 2048). */
GIMG_NODISCARD GIMG_Result gimg_jpeg_progressive_fill_coef_buffer_12bit(uint32_t width,
    uint32_t height, int num_components, const uint16_t * const * comps,
    const size_t * strides, const uint8_t * h_samp, const uint8_t * v_samp,
    const uint8_t * tbl_sel, const uint16_t * quant_luma,
    const uint16_t * quant_chroma, unsigned fdct_method, int16_t * coef_buffer,
    size_t * out_total_blocks);

/** Progressive scan encode with extended tables (12-bit). */
GIMG_NODISCARD GIMG_Result gimg_jpeg_encode_progressive_scan_extended(uint32_t width,
    uint32_t height, int num_components, const int16_t * coef_buffer,
    size_t total_blocks, const uint8_t * h_samp, const uint8_t * v_samp, const uint8_t * tbl_sel,
    int differential, uint8_t Ss, uint8_t Se, uint8_t Ah, uint8_t Al,
    const GIMG_Allocator * alloc, uint16_t restart_interval,
    unsigned char ** out_scan_data, size_t * out_scan_size);

/** Write AC refinement DHT (Th=2) for progressive scans with Ah>0. */
GIMG_NODISCARD GIMG_Result gimg_jpeg_write_ac_refine_dht(
    GIMG_Stream * stream, size_t * out_bytes_written);

/** @name IDCT module (dezigzag, dequantize, 8×8 inverse DCT; used by
 * jpeg_entropy.c) */
/** @{ */
/** Reorder 64 coefficients from zigzag order to row-major 8×8. */
void jpeg_dezigzag(const int16_t * block, int16_t * out);
/** Dequantize block: out[i] = block[i] * quant[inv_zigzag[i]].  The result is
 * 32-bit because it does not fit in 16: a quantized coefficient is itself up to
 * 16 bits (T.81 F.1.2) and the quantization value up to 16 bits at P=12
 * (B.2.4.1), so the product needs the width libjpeg gives it (DCTELEM). */
void jpeg_dequantize_32(
    const int16_t * block, const uint16_t * quant, int32_t * out);
/** Integer inverse DCT ("islow"), matching libjpeg for both supported sample
 * precisions.  pass1_bits is 2 at P=8 and 1 at P=12; see the definition. */
void jpeg_idct_8x8_islow(const int32_t * in, int32_t * out, int pass1_bits);
/** @} */

/** @name Bitstream module (init, read bits, skip RST, Huffman table, decode;
 * used by jpeg_block.c and jpeg_entropy.c) */
/** @{ */
/** Start a restart interval: expect a restart marker at the next byte
 * boundary and consume it, noting rst_missing when it is not there. */
void jpeg_bitstream_restart(gimg_jpeg_bitstream_t * bs);
/** Report what the scan's reader recovered from while decoding @p scan
 * (frame item 0): see gimg_decode_recovered().  One of @p bs (a Huffman scan)
 * and @p ad (an arithmetic one, after its last decision) is given, the other
 * NULL.
 * @return GIMG_OK, or the code the decode must fail with. */
GIMG_NODISCARD GIMG_Result jpeg_report_scan(const GIMG_Decode_Options * options,
    const gimg_jpeg_scan_t * scan, const gimg_jpeg_bitstream_t * bs,
    const jpeg_arith_decoder_t * ad);
/** Report a component of @p sof that none of @p scans codes (item 0).
 * @return GIMG_OK, or the code the decode must fail with. */
GIMG_NODISCARD GIMG_Result jpeg_report_uncoded(const GIMG_Decode_Options * options,
    const gimg_jpeg_sof_t * sof, const gimg_jpeg_scan_t * scans,
    unsigned num_scans);
/** Initialize bitstream over scan data; caller sets zero_fill if needed. */
void jpeg_bitstream_init(
    gimg_jpeg_bitstream_t * bs, const unsigned char * data, size_t size);
/** Build decode table from DHT payload. @return 0 on success, -1 on invalid. */
int jpeg_build_huff_table(
    const unsigned char * dht, size_t dht_len, gimg_jpeg_huff_table_t * tbl);
/**
 * T.81 Annex K's table of Huffman class @p tc (0 DC, 1 AC) and number @p th,
 * as a DHT segment carries one (the Tc/Th byte, the counts, the values; its
 * length in *@p len): DC 0 is Table K.3, DC 1 Table K.4, AC 0 Table K.5, AC 1
 * Table K.6. T.81 gives Huffman tables no default (4.8: "No default values
 * for Huffman tables are specified"); this is the motion-JPEG convention,
 * whose frames carry no DHT and are read with Annex K's luminance tables at
 * number 0 and its chrominance tables at 1, and which djpeg follows. NULL for
 * numbers 2 and 3 (no convention gives them a table) and a class above 1.
 */
const unsigned char * gimg_jpeg_annex_k_table(
    unsigned tc, unsigned th, size_t * len);
/** Decode next Huffman symbol. @return symbol or -1 on error. */
int jpeg_huff_decode(
    gimg_jpeg_bitstream_t * bs, const gimg_jpeg_huff_table_t * tbl);
/** Read one bit (0 or 1). @return -1 on underflow. */
int jpeg_bitstream_read_bit(gimg_jpeg_bitstream_t * bs);
/** Read n bits (0..16). @return value or -1 on underflow. */
int jpeg_bitstream_read_bits(gimg_jpeg_bitstream_t * bs, int n);
/** Sign-extend n-bit value (T.81 F.1.2). */
int16_t jpeg_extend(int val, int n);
/** Align to byte boundary and skip RST markers until next entropy data. */
void jpeg_bitstream_align_skip_rst(gimg_jpeg_bitstream_t * bs);
/** @} */

/** @name Block module: decode one 8×8 coefficient block (baseline +
 * progressive) */
/** @{ */
/** Baseline: one DC then AC (run,size) to EOB. Updates dc_predictor. */
GIMG_NODISCARD GIMG_Result jpeg_decode_block(gimg_jpeg_bitstream_t * bs,
    const gimg_jpeg_huff_table_t * dc_tbl,
    const gimg_jpeg_huff_table_t * ac_tbl, int16_t * block,
    int16_t * dc_predictor, int is_last_block);
/** Progressive DC initial: decode single DC coefficient (Al bits). */
GIMG_NODISCARD GIMG_Result jpeg_decode_block_progressive_dc(gimg_jpeg_bitstream_t * bs,
    const gimg_jpeg_huff_table_t * dc_tbl, int16_t * block,
    int16_t * dc_predictor, int al, int is_last_block);
/** Progressive DC refinement: decode one bit, refine block[0]. */
GIMG_NODISCARD GIMG_Result jpeg_decode_block_progressive_dc_refine(gimg_jpeg_bitstream_t * bs,
    int16_t * block, int16_t * dc_predictor, unsigned int al,
    int is_last_block);
/** Progressive AC initial: decode coefficients in band [ss..se] with Al. */
GIMG_NODISCARD GIMG_Result jpeg_decode_block_progressive_ac_initial(gimg_jpeg_bitstream_t * bs,
    const gimg_jpeg_huff_table_t * ac_tbl, int16_t * block, int ss, int se,
    int al, unsigned int * out_eobrun, int is_last_block);
/** Progressive AC refinement: decode one bit per coefficient in band. */
GIMG_NODISCARD GIMG_Result jpeg_decode_block_progressive_ac_refine(gimg_jpeg_bitstream_t * bs,
    const gimg_jpeg_huff_table_t * ac_tbl, int16_t * block, int ss, int se,
    int al, unsigned int * out_eobrun, int is_last_block);
/** @} */

/**
 * One decoded component plane, as the upsamplers and the color converter see
 * it.  A frame at P=8 holds its samples in bytes and one at P=12 in 16-bit
 * words (T.81 Table B.2); naming the difference here lets the filters below be
 * written once instead of once per precision.
 */
typedef struct {
  const void * data; /**< uint8 samples when wide == 0, uint16 when wide == 1 */
  size_t stride;     /**< row stride in samples, not bytes */
  int wide;          /**< 0: 8-bit samples; 1: 16-bit samples */
} jpeg_plane_t;

/** Read one sample from a plane. */
int jpeg_plane_at(const jpeg_plane_t * p, uint32_t x, uint32_t y);

/** Chroma upsampling: fancy 2h2v (triangle filter). Call when width==cw*2,
 * height==ch*2. Returns sample at (x,y). */
int jpeg_chroma_sample_fancy_2h2v(
    const jpeg_plane_t * p, uint32_t cw, uint32_t ch, uint32_t x, uint32_t y);

/** Chroma upsampling: fancy h2v1 (4:2:2, horizontal triangle filter). */
int jpeg_chroma_sample_fancy_h2v1(
    const jpeg_plane_t * p, uint32_t cw, uint32_t ch, uint32_t x, uint32_t y);

/** Chroma upsampling: fancy h1v2 (4:4:0, vertical triangle filter). */
int jpeg_chroma_sample_fancy_h1v2(
    const jpeg_plane_t * p, uint32_t cw, uint32_t ch, uint32_t x, uint32_t y);

/**
 * Sample a chroma plane for output pixel (x, y).
 *
 * Picks the fancy filter that matches the component's sampling factors - 2h2v
 * for 4:2:0, h2v1 for 4:2:2 - and falls back to nearest-neighbor when there is
 * no filter for the ratio or the caller asked for the box filter.  4:4:4 needs
 * no filter: the nearest-neighbor path is exact there.
 *
 * @param h_samp,v_samp This component's Hi and Vi (T.81 B.2.2).
 * @param h_max,v_max The frame's largest Hi and Vi.
 */
int jpeg_chroma_sample(const jpeg_plane_t * p, uint32_t cw, uint32_t ch,
    uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint8_t h_samp,
    uint8_t v_samp, uint8_t h_max, uint8_t v_max, int fancy);

/**
 * YCbCr -> RGB at the frame's own precision.  center is 2^(P-1) and max_val is
 * 2^P - 1; the result is clamped to 0..max_val (T.81 A.3.1).  See the
 * definition for the arithmetic and why it is shared.
 */
/** RGB to YCbCr at 8 bits (T.81 has no color space; this is the JFIF/BT.601
 * transform every 8-bit encoder uses).  Defined in jpeg_save.c. */
void jpeg_rgb_to_ycbcr(
    uint8_t r, uint8_t g, uint8_t b, uint8_t * y, uint8_t * cb, uint8_t * cr);

void jpeg_ycbcr_to_rgb(int y, int cb, int cr, int center, int max_val,
    int * out_r, int * out_g, int * out_b);

/**
 * Clamp an output coordinate onto a component's own plane.
 *
 * T.81 A.1.1: a component's sample grid is ceil(X * Hi / Hmax) by
 * ceil(Y * Vi / Vmax), which equals the image size only when that component
 * has the largest sampling factors.  Nothing in the frame header requires the
 * first component to be the largest, so reading component 0 at (x, y) directly
 * walks off its plane for a frame that says otherwise - which a fuzzer finds in
 * seconds.
 */
static inline size_t jpeg_component_index(uint32_t cw, uint32_t ch, size_t stride,
    uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
  uint32_t cx = (cw > 1u && width > 1u) ? (x * cw / width) : 0u;
  uint32_t cy = (ch > 1u && height > 1u) ? (y * ch / height) : 0u;
  if (cx >= cw) {
    cx = cw - 1u;
  }
  if (cy >= ch) {
    cy = ch - 1u;
  }
  return (size_t)cy * stride + cx;
}

/** @name Parse module: segment payload → doc state (used by jpeg_load.c) */
/** @{ */
/** Parse SOF0/SOF1/SOF2 payload into sof. Validates dimensions and precision.
 */
GIMG_NODISCARD GIMG_Result jpeg_parse_sof(const unsigned char * payload, size_t len,
    uint8_t sof_marker, gimg_jpeg_sof_t * sof);

/** @name Frame header marker classification (T.81 Table B.1, B.3.1).
 *
 * Defined in jpeg_parse.c; see the comment there for why these are derived
 * from the marker code rather than listed case by case. */
/** @{ */
int jpeg_marker_is_sof(uint8_t m);
/** @} */

/**
 * True when a three-component frame carries R, G, B rather than Y, Cb, Cr.
 * Defined in jpeg_parse.c; see the comment there for the rule and where it
 * comes from, since T.81 itself does not describe color at all.
 */
int jpeg_frame_is_rgb(
    const gimg_jpeg_doc_state_t * state, const gimg_jpeg_sof_t * sof);

/** @name More frame header marker classification */
/** @{ */
int jpeg_sof_is_differential(uint8_t m);
int jpeg_sof_is_progressive(uint8_t m);
int jpeg_sof_is_lossless(uint8_t m);
int jpeg_sof_is_arithmetic(uint8_t m);
/** @} */
/** Apply DHT payload to state (store DC/AC tables). Uses alloc for storage. */
GIMG_NODISCARD GIMG_Result jpeg_apply_dht_payload(gimg_jpeg_doc_state_t * state,
    const unsigned char * payload_buf, size_t payload_size,
    const GIMG_Allocator * alloc);
/** Record DHT for “first DHT after previous scan” (progressive). */
GIMG_NODISCARD GIMG_Result jpeg_record_dht_payload(gimg_jpeg_doc_state_t * state,
    const unsigned char * payload_buf, size_t payload_size,
    const GIMG_Allocator * alloc);
/** Append SOS scan data to current scan. */
GIMG_NODISCARD GIMG_Result jpeg_append_scan_data(
    gimg_jpeg_doc_state_t * state, const unsigned char * data, size_t len);
/** Append unknown APP segment to state for round-trip; append diagnostic. */
GIMG_NODISCARD GIMG_Result jpeg_append_unknown_app(gimg_jpeg_doc_state_t * state,
    uint8_t marker, const unsigned char * payload, size_t payload_size,
    const GIMG_Allocator * alloc, GIMG_Diagnostics * diagnostics,
    size_t seg_start);
/** @} */

/**
 * @name Where a JPEG save writes a document's thumbnails
 *
 * A loaded JPEG's thumbnail items are each named by the raw block that holds
 * their bytes (an Exif APP1, the JFIF APP0, a JFXX APP0). The writer writes
 * an item into the block that names it, the block's own bytes while the item
 * still holds the raster they hold and the item's raster once it does not
 * (gimg_item_holds_raw_raster()); and the second item into IFD1 when no block
 * names it, as for a document built by hand. These are the one statement of
 * that, read by the writer and by the save report.
 * @{
 */

/** Whether @p doc's items past the first are thumbnails a JPEG save may
 * write: a JPEG's own document or one built by hand, not another format's
 * frames. */
bool gimg_jpeg_doc_items_are_thumbnails(const GIMG_Doc * doc);

/** The item the @p index-th raw block of @p tag (GIMG_JPEG_RAW_APP0 for the
 * document's JFIF APP0, GIMG_JPEG_RAW_APP0_JFXX) carries: the item it names,
 * when that is still a GIMG_ITEM_THUMBNAIL of item 0; SIZE_MAX otherwise
 * (the block names none, or its item is gone). */
size_t gimg_jpeg_thumb_item_of(
    const GIMG_Doc * doc, uint32_t tag, size_t index);

/** The item a JPEG save writes into Exif's IFD1, or SIZE_MAX: the item the
 * Exif block names (SIZE_MAX when that item is gone); else, when the Exif
 * block names none, the second item unless a JFIF or JFXX block names it;
 * none when the document has an APP0 and no Exif (no Exif is made up). */
size_t gimg_jpeg_exif_thumb_item(const GIMG_Doc * doc);

/** How many items past the first a JPEG save writes as thumbnails, when it
 * writes APP segments (@p app_segments) at all. The writer may still leave
 * one out (a form no segment can hold, a frame written without a JFIF
 * header), and says so itself. */
size_t gimg_jpeg_thumbs_written(const GIMG_Doc * doc, bool app_segments);

/**
 * Whether the @p size bytes at @p data are one complete JPEG interchange
 * stream (T.81 B.2): SOI, then marker segments, frames and scans, and EOI,
 * every table a scan decodes with defined before it - a quantization table
 * for each component of a DCT frame's scan, and for a Huffman frame the DC
 * and AC tables the scan reads (a progressive DC refinement scan reads none,
 * a first DC scan its DC table, an AC scan its AC table; a lossless scan its
 * DC table). An arithmetic frame needs no DAC (its conditioning has
 * defaults). What follows EOI is not looked at; *@p end (when given) is the
 * length up to and including it.
 *
 * This is the test for writing a TIFF TechNote 2 Exif thumbnail as Exif's
 * JPEG without re-encoding it: Exif 2.3 4.5.8 records a compressed thumbnail
 * as a JPEG interchange stream, so a stream that leans on tables it does not
 * hold (an abbreviated one, B.4, or one that relies on a reader's defaults)
 * is not one, and a reader handed it as one could not decode it. It reads
 * structure, not entropy-coded data, and is false on anything it cannot
 * account for: a hierarchical process (DHP), a DNL segment, a marker T.81
 * reserves, a segment past the end.
 */
bool gimg_jpeg_is_interchange_stream(
    const unsigned char * data, size_t size, size_t * end);

/**
 * Whether a sequential DCT frame is decoded by the coefficient-buffer walk
 * (the one Annex G needed) rather than a single-scan walk: when it is coded
 * as more than one scan (@p num_scans), or its first scan has one component
 * (@p scan0_comps) and the frame's first component's sampling factors
 * (@p h0, @p v0) are not 1 x 1 (A.2.2). A progressive frame always is.
 * Every walk takes a scan's Huffman tables by the one rule of
 * gimg_jpeg_huff_source().
 */
static inline bool gimg_jpeg_sequential_walks_coefficients(unsigned num_scans,
    unsigned scan0_comps, unsigned h0, unsigned v0) {
  return num_scans > 1u || (scan0_comps == 1u && (h0 != 1u || v0 != 1u));
}

/**
 * Which Huffman tables a scan reads (T.81 G.1.2): in a sequential frame its
 * DC and AC tables both; in a progressive one the DC table only in a first DC
 * scan (@p ss 0, @p ah 0; a DC refinement reads raw bits) and the AC table
 * only in an AC scan (@p se above 0), first or refinement. A table a scan
 * does not read is never wanted from it, defined or not.
 */
static inline void gimg_jpeg_scan_reads_huffman(bool progressive, unsigned ss,
    unsigned se, unsigned ah, bool * dc, bool * ac) {
  *dc = !progressive || (ss == 0u && ah == 0u);
  *ac = !progressive || se > 0u;
}

/** Where the Huffman table a scan reads comes from (gimg_jpeg_huff_source()). */
typedef enum {
  /** Installed before the scan, as T.81 B.2.3 requires: no recovery. */
  GIMG_JPEG_HUFF_IN_FORCE = 0,
  /** Not installed before the scan, and numbered 0 or 1: T.81 Annex K's table
   * by class and number (gimg_jpeg_annex_k_table()), whether or not a DHT
   * after the scan defines one (damage: B.2.3 has a table installed "by the
   * time the decoder is ready to decode the current scan"). */
  GIMG_JPEG_HUFF_ANNEX_K,
  /** Not installed before the scan, numbered 2 or 3, which Annex K and no
   * convention give, and defined after it in the scan's frame: the last such
   * definition (damage likewise). */
  GIMG_JPEG_HUFF_LATER,
  /** None: a scan that reads it is refused. */
  GIMG_JPEG_HUFF_NONE
} gimg_jpeg_huff_source_t;

/**
 * The one rule by which the decoder takes, and gimg_jpeg_supply_tables()
 * states, the Huffman table of class @p tc and number @p th a scan reads:
 * the one installed before the scan (@p in_force); else, for numbers 0 and 1,
 * T.81 Annex K's by class and number; else the definition after the scan
 * (@p later); else none.  Every Huffman frame, lossless included.
 *
 * T.81 gives the second and third cases no reading (B.2.4.2: "If a table has
 * never been defined for a particular destination ... the results are
 * unpredictable", and a definition serves the scans after it), so the
 * decoders compared with decide: libjpeg (djpeg) reads a sequential DCT
 * scan's table 0 or 1 that is defined only after it as Annex K's, and
 * libavcodec reads one so in every frame, lossless included; none of those
 * compared reads such a table with the later definition.  For numbers 2 and 3
 * none of them reads either form.
 */
static inline gimg_jpeg_huff_source_t gimg_jpeg_huff_source(
    bool in_force, bool later, unsigned tc, unsigned th) {
  if (in_force) {
    return GIMG_JPEG_HUFF_IN_FORCE;
  }
  if (tc <= 1u && th <= 1u) {
    return GIMG_JPEG_HUFF_ANNEX_K;
  }
  return later ? GIMG_JPEG_HUFF_LATER : GIMG_JPEG_HUFF_NONE;
}

/**
 * The decoder's report of a scan reading the Huffman table of class @p tc
 * and number @p th from @p source: a string literal, NULL for
 * GIMG_JPEG_HUFF_IN_FORCE and GIMG_JPEG_HUFF_NONE (no recovery).
 */
const char * gimg_jpeg_huff_recovery_text(
    gimg_jpeg_huff_source_t source, unsigned tc, unsigned th);

/**
 * The Huffman table of class @p tc and number @p th that @p scan of the
 * document @p state holds reads, by gimg_jpeg_huff_source(): *@p table and
 * *@p len (the Tc/Th byte, counts, values; NULL and 0 for none) and
 * *@p source.  A number above 3 is none.
 *
 * "A definition after the scan" is one within the scan's frame.  A table
 * segment ahead of a frame header is that frame's (T.81 B.2.1), and a
 * definition serves the scans after it (B.2.4.2), so in a hierarchical
 * sequence (B.3.1) no table of a later frame is one of an earlier frame's:
 * for a frame that another follows, it is what the frame's last scan found
 * installed.  For the last frame, or the only one, it is the last definition
 * in the stream, a DHT before EOI included.
 */
void gimg_jpeg_scan_huff(const gimg_jpeg_doc_state_t * state,
    const gimg_jpeg_scan_t * scan, unsigned tc, unsigned th,
    const unsigned char ** table, size_t * len,
    gimg_jpeg_huff_source_t * source);

/**
 * Build into @p dc and @p ac (by table number) the Huffman tables the
 * components of @p scan read (gimg_jpeg_scan_reads_huffman() with
 * @p progressive), each by gimg_jpeg_scan_huff(), and report each one not
 * installed before the scan, once per table, as damage through @p options
 * (gimg_decode_recovered(), at the scan's file index and offset, tag 0xC4).
 * A table the scan does not read is neither built nor reported. @p dc or
 * @p ac may be
 * NULL where the caller decodes no table of that class (a lossless frame has
 * no AC table).
 * @return GIMG_OK; GIMG_ERR_CORRUPT when a table read is none, a selector is
 *   above 3 or a table does not build, or under strict; GIMG_ERR_OOM.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_scan_huff_tables(
    const gimg_jpeg_doc_state_t * state, const GIMG_Decode_Options * options,
    const gimg_jpeg_scan_t * scan, bool progressive,
    gimg_jpeg_huff_table_t dc[4], gimg_jpeg_huff_table_t ac[4]);

/**
 * @p size bytes at @p data (one frame, as gimg_jpeg_is_interchange_stream()
 * reads them) with a DHT segment before each scan for every Huffman table the
 * scan reads that is not installed before it, as the decoder read it
 * (gimg_jpeg_huff_source(), the one rule): T.81 Annex K's by class and number
 * for numbers 0 and 1, else the stream's later definition of it. So the
 * stream states exactly what was read and needs no reader default. A Huffman stream that needs nothing, an arithmetic
 * one, and a lossless one come back unchanged; *@p supplied says whether a
 * table was added. *@p out (allocated; caller frees) ends at EOI.
 * @return GIMG_OK; GIMG_ERR_CORRUPT when the stream cannot be read as one
 *   frame or a scan reads a table the decoder had none for (it refuses
 *   such a stream); GIMG_ERR_OOM.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_supply_tables(
    const GIMG_Allocator * alloc, const unsigned char * data, size_t size,
    unsigned char ** out, size_t * out_size, bool * supplied);

/**
 * TIFF TechNote 2's geometry for a thumbnail of @p n strips whose frames are
 * @p w[k] x @p h[k]: each as wide as the first and as IFD1's ImageWidth where
 * it states one; each but the last as tall as RowsPerStrip (as the first
 * where none is stated), the last no taller; the sum ImageLength where
 * stated. A frame header that disagrees is damage (TechNote 2: "the image
 * dimensions given in the SOFn marker shall agree with the logical
 * dimensions of that particular strip").
 */
struct gimg_exif_tiff_jpeg_parts_s;
bool gimg_jpeg_tn2_strips_geometry(const struct gimg_exif_tiff_jpeg_parts_s * parts,
    uint32_t n, const uint32_t * w, const uint32_t * h);

/** How gimg_jpeg_tn2_stream() made its stream. */
typedef struct {
  /** Tables were written into it (gimg_jpeg_supply_tables()). */
  bool supplied;
  /** Strips it was joined from: 1, or more, joined with restart markers. */
  uint32_t strips;
  /** Its frame subsamples a component, so a decoder that interpolates
   * subsampled samples may read the rows at a seam between two strips
   * otherwise than it read each strip alone. */
  bool subsampled;
} gimg_jpeg_tn2_how_t;

/**
 * The one complete interchange stream an Exif IFD1 in TechNote 2's form
 * (Compression 7) holds, made from its own JPEG data without re-encoding:
 * each strip by itself where it is complete, else joined to JPEGTables as a
 * reader joins it; then the tables the decoder read it with supplied
 * (gimg_jpeg_supply_tables()); and several strips joined into one frame, a
 * restart marker at each seam (TechNote 2 lets a writer join strips that
 * way), where each is a sequential frame of one scan over every component,
 * the same in all but height, with the same tables and no restart interval
 * of its own, and every strip but the last a whole number of MCU rows.
 * *@p out is NULL (and GIMG_OK) when no such stream can be made.
 * @return GIMG_OK, GIMG_ERR_OOM.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_tn2_stream(const GIMG_Allocator * alloc,
    const void * tiff, size_t tiff_size, unsigned char ** out,
    size_t * out_size, gimg_jpeg_tn2_how_t * how);

/** @} */

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GIMG_SRC_CODEC_JPEG_JPEG_INTERNAL_H
