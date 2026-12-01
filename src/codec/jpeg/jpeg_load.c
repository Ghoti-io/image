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
 * JPEG load: verify SOI, parse segments (SOF0/SOF1/SOF2, DQT, DHT, SOS),
 * enforce limits, build doc with one item and codec-private state.
 *
 * Segment format: 0xFF + marker + length (big-endian 2 bytes where present) +
 * payload. Segment size limit (GIMG_Limits.max_chunk_size or internal default)
 * applies to payload size for bomb protection.
 *
 * Stream contract: Load consumes segments strictly in order and does not
 * require seek or tell. Non-seekable streams (e.g. pipes, socket, chunked
 * HTTP) are supported; gimg_stream_seek and gimg_stream_tell may return
 * GIMG_ERR_UNSUPPORTED / (size_t)-1.
 */

#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../container/doc_internal.h"
#include "../../core/alloc_internal.h"
#include "../../core/color_desc_internal.h"
#include "../../core/budget_internal.h"
#include "../../core/diagnostics_internal.h"
#include "../../core/limits_internal.h"
#include "../../core/resolution_internal.h"
#include "../../core/safe_math_internal.h"
#include "../../meta/exif_internal.h"
#include "../../meta/meta_internal.h"
#include "../codec_internal.h"
#include "../tiff/tiff_internal.h"
#include "jpeg_debug_internal.h"
#include "jpeg_internal.h"
#include "../../core/result_internal.h"

/** If GIMG_JPEG_DEBUG_LOAD is set, log why we're returning FORMAT. */
static void jpeg_load_fmt_debug(const char * action, size_t offset,
    uint8_t marker) {
#if GIMG_JPEG_DEBUG_LOAD
  (void)fprintf(stderr, "JPEG_LOAD_FORMAT: %s (offset=%zu marker=0x%02x)\n",
      action ? action : "?", offset, (unsigned)marker);
#else
  (void)action;
  (void)offset;
  (void)marker;
#endif
}

/** Append diagnostic on load error (codec "jpeg", offset, marker). */
static void jpeg_load_diag(GIMG_Diagnostics * d, size_t offset, uint8_t marker,
    GIMG_Result r, const char * action) {
  jpeg_load_fmt_debug(action, offset, marker);
  if (!d) {
    return;
  }
  gimg_diag_add(d, "jpeg", GIMG_DIAG_NO_INDEX, GIMG_DIAG_NO_INDEX, offset, (uint32_t)marker, GIMG_DIAG_ERROR, action);
  (void)r;
}

/** A load-time recovery from @p cause: what the loader skipped or ignored
 * and went on without (codec "jpeg", offset, marker). */
static void jpeg_load_warn_as(GIMG_Diagnostics * d, size_t offset,
    uint8_t marker, GIMG_Diag_Cause cause, const char * what) {
  gimg_diag_recovery(d, "jpeg", GIMG_DIAG_NO_INDEX, GIMG_DIAG_NO_INDEX,
      offset, (uint32_t)marker, cause, what);
}

/** jpeg_load_warn_as() for damage: bytes or a segment T.81 or JFIF does not
 * allow. */
static void jpeg_load_warn(GIMG_Diagnostics * d, size_t offset, uint8_t marker,
    const char * what) {
  jpeg_load_warn_as(d, offset, marker, GIMG_DIAG_CAUSE_DAMAGE, what);
}

/** Record where the current scan's entropy-coded data ends in the file: the
 * stream position less @p back bytes already read of the marker that ends it.
 * Left at 0 when the stream cannot tell. */
static void jpeg_note_scan_end(
    gimg_jpeg_doc_state_t * state, GIMG_Stream * stream, size_t back) {
  if (!state->cur_scan) {
    return;
  }
  size_t pos = gimg_stream_tell(stream);
  state->cur_scan->file_end =
      (pos != (size_t)-1 && pos >= back) ? pos - back : 0u;
}

/**
 * True when a marker stands alone, carrying no length field and no payload.
 *
 * T.81 B.1.1.3 Table B.1: SOI, EOI, RST0..RST7 and TEM.  TEM (0xFF01) is the
 * one that gets forgotten - "temporary private use in arithmetic coding" - and
 * reading a two-byte length after it consumes the start of whatever follows,
 * so a file carrying one was refused outright.  libjpeg skips it.
 */
bool gimg_jpeg_marker_has_no_length(uint8_t marker) {
  if (marker == GIMG_JPEG_MARKER_SOI || marker == GIMG_JPEG_MARKER_EOI ||
      marker == GIMG_JPEG_MARKER_TEM) {
    return true;
  }
  if (marker >= 0xD0 && marker <= 0xD7) { // RST0..RST7
    return true;
  }
  return false;
}

/** Extract IPTC Caption/Abstract (record 2, dataset 80) from APP13
 * Photoshop 3.0 payload. APP13 starts with "Photoshop 3.0\0"; then 8BIM blocks:
 * 4B "8BIM", 2B id BE, 1B name_len, name_len bytes (pad to even), 4B data size
 * BE, data. IPTC is resource id 0x0404. IPTC tag: 0x1C, record, dataset, 2B
 * length BE. On success set *out_ptr and *out_len to caption bytes; return
 * true. */
static bool jpeg_app13_iptc_caption(const unsigned char * app13,
    size_t app13_len, const unsigned char ** out_ptr, size_t * out_len) {
  if (!app13 || app13_len < 14 || !out_ptr || !out_len) {
    return false;
  }
  if (memcmp(app13, "Photoshop 3.0\0", 14) != 0) {
    return false;
  }
  size_t off = 14;
  while (off + 10 <= app13_len && memcmp(app13 + off, "8BIM", 4) == 0) {
    uint16_t id = (uint16_t)((app13[off + 4] << 8) | app13[off + 5]);
    size_t name_len = (size_t)app13[off + 6];
    // Adobe pads the Pascal name so that the length byte *plus the name* comes
    // to an even number of bytes - "a null name consists of two bytes of 0".
    // So the pad depends on the parity of 1 + name_len, which is the opposite
    // of name_len's own: this used to add a byte when name_len was odd, which
    // is backwards for every length and left the reader one byte out on the
    // empty name that every writer in practice emits.  It then read the
    // four-byte resource size from the wrong offset and walked into the data,
    // so no real Photoshop APP13 was ever parsed at all.
    size_t name_total = 1 + name_len + (((1u + name_len) & 1u) ? 1u : 0u);
    if (off + 6 + name_total + 4 > app13_len) {
      break;
    }
    // Widen before shifting, not after: app13 is unsigned char, which promotes
    // to int, so a top byte of 0xFF made this 255 << 24 - undefined, and the
    // cast on the outside is far too late to help.  Same fault as read_u32 in
    // exif.c, found the same way.
    uint32_t data_size = ((uint32_t)app13[off + 6 + name_total] << 24) |
        ((uint32_t)app13[off + 6 + name_total + 1] << 16) |
        ((uint32_t)app13[off + 6 + name_total + 2] << 8) |
        (uint32_t)app13[off + 6 + name_total + 3];
    size_t data_off = off + 6 + name_total + 4;
    // Compared as a subtraction: the sum of two 32-bit quantities wraps in a
    // 32-bit size_t, and a size that wrapped passes the test it is meant to
    // fail.
    if (data_off > app13_len || data_size > app13_len - data_off) {
      break;
    }
    if (id == 0x0404 && data_size > 0) {
      // 0x0404 is IPTC-NAA; inside it, datasets are 0x1C, record, number.
      const unsigned char * iptc = app13 + data_off;
      size_t iptc_len = data_size;
      size_t i = 0;
      while (i + 5 <= iptc_len) {
        uint16_t tag_len = (uint16_t)((iptc[i + 3] << 8) | iptc[i + 4]);
        // 2:120 (0x78) is Caption/Abstract, which is what IPTC's own mapping
        // sends to dc:description and what this field is documented to hold.
        // This read 0x50 - that is 2:80, By-line, the name of the person who
        // took the photograph.  A caller asking what the image is of was
        // being handed a photographer's name.
        if (iptc[i] == 0x1C && iptc[i + 1] == 0x02 && iptc[i + 2] == 0x78 &&
            i + 5 + tag_len <= iptc_len && tag_len > 0) {
          *out_ptr = iptc + i + 5;
          *out_len = (size_t)tag_len;
          return true;
        }
        i += 5 + (size_t)tag_len;
      }
      break;
    }
    // Resource data is padded to an even length as well, so the next '8BIM'
    // does not begin at data_off + data_size when that is odd.
    off = data_off + data_size;
    if (data_size & 1u) {
      if (off >= app13_len) {
        break;
      }
      off++;
    }
  }
  return false;
}

/** Get max segment payload from options or internal default. */
static size_t jpeg_max_segment_payload(const GIMG_Limits * limits) {
  if (limits && limits->max_chunk_size != 0) {
    return limits->max_chunk_size;
  }
  return GIMG_JPEG_DEFAULT_MAX_SEGMENT_PAYLOAD;
}

/** Return true if first COM payload looks like 7-bit ASCII text; set *out_ptr
 * and *out_len to the text (up to first null). */
static bool jpeg_first_com_looks_like_text(const unsigned char * com_combined,
    size_t com_size, const unsigned char ** out_ptr, size_t * out_len) {
  if (!com_combined || com_size < 2 || !out_ptr || !out_len) {
    return false;
  }
  size_t plen = (size_t)((com_combined[0] << 8) | com_combined[1]);
  if (plen > com_size - 2) {
    return false;
  }
  const unsigned char * payload = com_combined + 2;
  size_t len = plen;
  for (size_t i = 0; i < plen; i++) {
    if (payload[i] == 0) {
      len = i;
      break;
    }
  }
  for (size_t i = 0; i < len; i++) {
    unsigned char c = payload[i];
    if (c != 0x09 && c != 0x0A && c != 0x0D && (c < 0x20 || c > 0x7E)) {
      return false;
    }
  }
  *out_ptr = payload;
  *out_len = len;
  return true;
}

/** Free all codec-private state. Cleanup order (add new fields here to avoid
 * leaks): Huffman tables (dc/ac/refine), DHT entry payloads, scan data and
 * per-scan Huffman, APP/COM buffers, ICC chunks, then state itself. */
void gimg_jpeg_free_doc_state(GIMG_Codec * codec, void * codec_private) {
  (void)codec;
  gimg_jpeg_doc_state_t * state = (gimg_jpeg_doc_state_t *)codec_private;
  if (!state) {
    return;
  }
  const GIMG_Allocator * alloc = state->allocator;
  alloc = gimg_alloc_or_default(alloc);
  for (size_t i = 0; i < state->thumb_log_count; i++) {
    gimg_recovery_log_free(&state->thumb_logs[i], alloc);
  }
  gimg_free(alloc, state->thumb_logs);
  for (int i = 0; i < 4; i++) {
    gimg_free(alloc, state->huff_dc[i]);
    gimg_free(alloc, state->huff_ac[i]);
    gimg_free(alloc, state->huff_ac_refine[i]);
  }
  for (size_t i = 0; i < state->num_dht_entries; i++) {
    gimg_free(alloc, state->dht_entries[i].payload);
  }
  for (unsigned i = 0; i < state->num_scans; i++) {
    gimg_jpeg_scan_t * sc = &state->scans[i];
    gimg_free(alloc, sc->data);
    for (int j = 0; j < 4; j++) {
      gimg_free(alloc, sc->huff_dc[j]);
      gimg_free(alloc, sc->huff_ac[j]);
      gimg_free(alloc, sc->huff_ac_refine[j]);
    }
  }
  // Hierarchical sequence: every frame owns its scans the same way (B.3.1).
  for (unsigned i = 0; i < state->num_frames; i++) {
    gimg_jpeg_frame_t * f = state->frames[i];
    if (!f) {
      continue;
    }
    for (unsigned k = 0; k < f->num_scans; k++) {
      gimg_jpeg_scan_t * sc = &f->scans[k];
      gimg_free(alloc, sc->data);
      for (int j = 0; j < 4; j++) {
        gimg_free(alloc, sc->huff_dc[j]);
        gimg_free(alloc, sc->huff_ac[j]);
        gimg_free(alloc, sc->huff_ac_refine[j]);
      }
    }
    gimg_free(alloc, f->comp_quant);
    gimg_free(alloc, f);
  }
  gimg_free(alloc, state->comp_quant);
  gimg_free(alloc, state->app0_jfif);
  for (size_t i = 0; i < state->app0_jfxx_count; i++) {
    gimg_free(alloc, state->app0_jfxx[i].data);
  }
  gimg_free(alloc, state->app0_jfxx);
  for (size_t i = 0; i < state->app0_jfif_more_count; i++) {
    gimg_free(alloc, state->app0_jfif_more[i].data);
  }
  gimg_free(alloc, state->app0_jfif_more);
  gimg_free(alloc, state->app1_exif);
  for (size_t i = 0; i < state->app1_exif_more_count; i++) {
    gimg_free(alloc, state->app1_exif_more[i].data);
  }
  gimg_free(alloc, state->app1_exif_more);
  gimg_free(alloc, state->app1_xmp);
  gimg_free(alloc, state->app2_icc);
  for (unsigned i = 0; i < GIMG_JPEG_MAX_ICC_CHUNKS; i++) {
    gimg_free(alloc, state->app2_icc_chunk_payload[i]);
  }
  gimg_free(alloc, state->app13);
  gimg_free(alloc, state->app14);
  gimg_free(alloc, state->com_combined);
  gimg_free(alloc, state->unknown_app_combined);
  gimg_free(alloc, state);
}

/**
 * Apply a DNL segment's payload to the frame height.
 *
 * T.81 B.2.5: DNL carries the number of lines as a 2-byte big-endian value and
 * appears after the first scan.  When the frame header gave a height, DNL must
 * agree with it; when the frame header gave zero (the streaming case), DNL
 * supplies it.
 *
 * Returns GIMG_OK on success, and sets *out_why on failure.
 */
/**
 * Apply a DRI segment (T.81 B.2.4.4).
 *
 * The restart interval is not a property of the frame.  B.2.4.4 lets DRI appear
 * anywhere a marker segment may, including between scans, and an encoder that
 * thinks of its restart interval in MCU rows has to change it from scan to
 * scan, because an interleaved scan and a single-component scan do not have the
 * same number of MCUs in a row.  libjpeg writes a different DRI before nearly
 * every scan of a subsampled progressive image.
 */
/**
 * Install a DQT segment's tables (T.81 B.2.4.1).
 *
 * Its own function rather than a case body, because B.4's abbreviated format
 * for table-specification data installs the very same segments from a stream
 * that has no frame in it at all.
 *
 * Which frame will use a table is not known here (a DQT may stand ahead of any
 * frame or scan header), so B.2.4.1's rule against Pq = 1 at 8-bit precision
 * is judged by the decoder, from quant_tbl_wide.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_apply_dqt(gimg_jpeg_doc_state_t * state,
    const unsigned char * payload, size_t payload_size,
    const char ** out_why) {
  *out_why = NULL;
  if (!payload) {
    *out_why = "DQT payload missing";
    return GIMG_ERR_FORMAT;
  }
  // One or more tables. Each: 1 byte (Pq<<4 | Tq), then 64 or 128 bytes.
  const unsigned char * p = payload;
  size_t remain = payload_size;
  while (remain >= 2) {
    uint8_t pq_tq = p[0];
    uint8_t tq = pq_tq & 0x0Fu;
    uint8_t pq = (uint8_t)(pq_tq >> 4);
    int is_16bit = (pq != 0);
    size_t entry_bytes = is_16bit ? 128u : 64u;
    // T.81 B.2.4.1: Pq is 0 (8-bit elements) or 1 (16-bit), Tq selects one of
    // four tables, and the segment must actually contain the elements it
    // declares.  A malformed table used to end the loop silently, leaving
    // whatever tables followed it undefined and the frame to fail later
    // somewhere less informative.
    if (pq > 1u) {
      *out_why = "DQT Pq must be 0 or 1 (T.81 B.2.4.1)";
      return GIMG_ERR_FORMAT;
    }
    if (tq >= GIMG_JPEG_MAX_QUANT_TABLES) {
      *out_why = "DQT Tq above 3 (T.81 B.2.4.1)";
      return GIMG_ERR_FORMAT;
    }
    if (remain < 1 + entry_bytes) {
      *out_why = "DQT segment shorter than the table it declares "
                 "(T.81 B.2.4.1)";
      return GIMG_ERR_FORMAT;
    }
    p++;
    remain--;
    state->quant_tbl_present[tq] = 1;
    state->quant_tbl_wide[tq] = pq;
    if (is_16bit) {
      for (size_t i = 0; i < GIMG_JPEG_DQT_ENTRIES; i++) {
        state->quant_tbl[tq][i] = (uint16_t)((p[i * 2] << 8) | p[i * 2 + 1]);
      }
    }
    else {
      for (size_t i = 0; i < GIMG_JPEG_DQT_ENTRIES; i++) {
        state->quant_tbl[tq][i] = (uint16_t)p[i];
      }
    }
    // T.81 B.2.4.1 Table B.4: a quantization value is 1..255 (Pq=0) or
    // 1..65535 (Pq=1).  Zero is not a permitted value, and dequantization
    // multiplies by it, so a zero element silently discards a coefficient
    // rather than being caught anywhere downstream.
    for (size_t i = 0; i < GIMG_JPEG_DQT_ENTRIES; i++) {
      if (state->quant_tbl[tq][i] == 0u) {
        *out_why = "DQT contains a zero quantization value (T.81 B.2.4.1)";
        return GIMG_ERR_FORMAT;
      }
    }
    p += entry_bytes;
    remain -= entry_bytes;
  }
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_jpeg_apply_dri(gimg_jpeg_doc_state_t * state,
    const unsigned char * payload, size_t payload_size, const char ** out_why) {
  *out_why = NULL;
  if (payload_size != 2 || !payload) {
    *out_why = "DRI payload must be 2 bytes";
    return GIMG_ERR_FORMAT;
  }
  state->restart_interval = (uint16_t)((payload[0] << 8) | payload[1]);
  return GIMG_OK;
}

/**
 * Apply a DAC segment (T.81 B.2.4.3): conditioning for the arithmetic coder.
 *
 * One byte of table class and destination, then one byte of conditioning.  For
 * a DC table (Tc = 0) that byte is U in the high nibble and L in the low one,
 * and L must not exceed U; for an AC table (Tc = 1) it is Kx, which B.2.4.3
 * bounds to 1..63.  Like DRI, this may appear between scans and change.
 */
GIMG_NODISCARD GIMG_Result gimg_jpeg_apply_dac(gimg_jpeg_doc_state_t * state,
    const unsigned char * payload, size_t payload_size, const char ** out_why) {
  *out_why = NULL;
  if (!payload) {
    *out_why = "DAC payload missing";
    return GIMG_ERR_FORMAT;
  }
  const unsigned char * p = payload;
  size_t remain = payload_size;
  while (remain >= 2) {
    uint8_t tc = (uint8_t)(p[0] >> 4);
    uint8_t tb = (uint8_t)(p[0] & 0x0Fu);
    uint8_t cs = p[1];
    if (tc > 1 || tb >= GIMG_JPEG_ARITH_TABLES) {
      *out_why = "DAC table class or destination out of range";
      return GIMG_ERR_FORMAT;
    }
    if (tc == 0) {
      uint8_t l = (uint8_t)(cs & 0x0Fu);
      uint8_t u = (uint8_t)(cs >> 4);
      if (l > u) {
        *out_why = "DAC DC conditioning has L greater than U";
        return GIMG_ERR_FORMAT;
      }
      state->arith_cond.dc_l[tb] = l;
      state->arith_cond.dc_u[tb] = u;
    }
    else {
      if (cs < 1u || cs > 63u) {
        *out_why = "DAC AC conditioning Kx out of range";
        return GIMG_ERR_FORMAT;
      }
      state->arith_cond.ac_k[tb] = cs;
    }
    p += 2;
    remain -= 2;
  }
  if (remain != 0) {
    *out_why = "DAC payload is not a whole number of entries";
    return GIMG_ERR_FORMAT;
  }
  return GIMG_OK;
}

GIMG_NODISCARD static GIMG_Result jpeg_apply_dnl(gimg_jpeg_doc_state_t * state,
    const unsigned char * payload, size_t payload_size, const char ** out_why) {
  *out_why = NULL;
  if (state->num_scans < 1) {
    *out_why = "DNL before first scan";
    return GIMG_ERR_FORMAT;
  }
  if (payload_size != 2 || !payload) {
    *out_why = "DNL payload must be 2 bytes";
    return GIMG_ERR_FORMAT;
  }
  uint16_t dnl_lines = (uint16_t)((payload[0] << 8) | payload[1]);
  if (dnl_lines == 0) {
    *out_why = "DNL number of lines out of range";
    return GIMG_ERR_FORMAT;
  }
  if (state->sof.height != 0 && state->sof.height != dnl_lines) {
    *out_why = "DNL number of lines does not match SOF height";
    return GIMG_ERR_FORMAT;
  }
  if (state->sof.height == 0) {
    state->sof.height = dnl_lines;
  }
  return GIMG_OK;
}

/**
 * Give each component of @p sof that a scan has carried without finding its
 * table the one its destination now holds.  Called at each scan of the frame
 * and, for the last frame (or the only one), at the end of the stream; a
 * definition behind another frame's header is that frame's (B.2.1).
 */
static void jpeg_late_quant(const gimg_jpeg_doc_state_t * state,
    const gimg_jpeg_sof_t * sof, gimg_jpeg_comp_quant_t * bound) {
  if (!bound) {
    return;
  }
  for (uint8_t j = 0; j < sof->num_components; j++) {
    gimg_jpeg_comp_quant_t * q = &bound[j];
    const uint8_t qid = sof->quant_tbl_id[j];
    if (!(q->flags & GIMG_JPEG_QUANT_SCANNED) ||
        (q->flags & GIMG_JPEG_QUANT_BOUND) ||
        qid >= GIMG_JPEG_MAX_QUANT_TABLES || !state->quant_tbl_present[qid]) {
      continue;
    }
    memcpy(q->last, state->quant_tbl[qid], sizeof(q->last));
    q->flags |= GIMG_JPEG_QUANT_LATE;
    if (state->quant_tbl_wide[qid]) {
      q->flags |= GIMG_JPEG_QUANT_WIDE;
    }
  }
}

/**
 * Bind the quantization tables of the components @p scan carries to what is
 * in force at its SOS (T.81 B.2.2).  One rule for the frame of an ordinary
 * file and each frame of a hierarchical sequence.  A lossless frame has no
 * quantization.
 */
GIMG_NODISCARD static GIMG_Result jpeg_bind_quant(
    const gimg_jpeg_doc_state_t * state, const gimg_jpeg_sof_t * sof,
    const gimg_jpeg_scan_t * scan, uint32_t scan_index, size_t scan_offset,
    gimg_jpeg_comp_quant_t ** bound) {
  if (!*bound) {
    const GIMG_Allocator * alloc = gimg_alloc_or_default(state->allocator);
    const size_t size =
        (size_t)sof->num_components * sizeof(gimg_jpeg_comp_quant_t);
    *bound = (gimg_jpeg_comp_quant_t *)gimg_malloc(alloc, size);
    if (!*bound) {
      return GIMG_ERR_OOM;
    }
    memset(*bound, 0, size);
  }
  jpeg_late_quant(state, sof, *bound);
  for (uint8_t a = 0; a < scan->comp_count; a++) {
    for (uint8_t j = 0; j < sof->num_components; j++) {
      if (sof->comp_id[j] != scan->comp_id[a]) {
        continue;
      }
      gimg_jpeg_comp_quant_t * q = &(*bound)[j];
      const uint8_t qid = sof->quant_tbl_id[j];
      const bool here =
          qid < GIMG_JPEG_MAX_QUANT_TABLES && state->quant_tbl_present[qid];
      if (!(q->flags & GIMG_JPEG_QUANT_SCANNED)) {
        q->flags |= GIMG_JPEG_QUANT_SCANNED;
        q->scan_index = scan_index;
        q->scan_offset = scan_offset;
        if (here) {
          memcpy(q->first, state->quant_tbl[qid], sizeof(q->first));
          memcpy(q->last, state->quant_tbl[qid], sizeof(q->last));
          q->flags |= GIMG_JPEG_QUANT_BOUND;
          if (state->quant_tbl_wide[qid]) {
            q->flags |= GIMG_JPEG_QUANT_WIDE;
          }
        }
      }
      else if ((q->flags & GIMG_JPEG_QUANT_BOUND) && here) {
        if (memcmp(q->last, state->quant_tbl[qid], sizeof(q->last)) != 0) {
          memcpy(q->last, state->quant_tbl[qid], sizeof(q->last));
          q->flags |= GIMG_JPEG_QUANT_REDEFINED;
        }
        if (state->quant_tbl_wide[qid]) {
          q->flags |= GIMG_JPEG_QUANT_WIDE;
        }
      }
      break;
    }
  }
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_jpeg_component_quant_tables(
    const gimg_jpeg_doc_state_t * state, const GIMG_Decode_Options * options,
    const gimg_jpeg_sof_t * sof, const gimg_jpeg_comp_quant_t * bound,
    const uint16_t * out[GIMG_JPEG_MAX_COMPONENTS]) {
  const bool want_last =
      options && options->jpeg_requantized == GIMG_JPEG_REQUANTIZED_LAST;
  // The first component each kind of damage was met on.
  const gimg_jpeg_comp_quant_t * late = NULL;
  const gimg_jpeg_comp_quant_t * redefined = NULL;
  const gimg_jpeg_comp_quant_t * wide = NULL;
  for (uint8_t i = 0; i < sof->num_components; i++) {
    const gimg_jpeg_comp_quant_t * q = bound ? &bound[i] : NULL;
    const uint8_t qid = sof->quant_tbl_id[i];
    out[i] = NULL;
    if (!q || !(q->flags & GIMG_JPEG_QUANT_SCANNED)) {
      if (qid < GIMG_JPEG_MAX_QUANT_TABLES && state->quant_tbl_present[qid]) {
        out[i] = state->quant_tbl[qid];
      }
      continue;
    }
    if (q->flags & GIMG_JPEG_QUANT_BOUND) {
      out[i] = want_last ? q->last : q->first;
      if ((q->flags & GIMG_JPEG_QUANT_REDEFINED) && !redefined) {
        redefined = q;
      }
    }
    else if (q->flags & GIMG_JPEG_QUANT_LATE) {
      out[i] = q->last;
      late = late ? late : q;
    }
    if (out[i] && (q->flags & GIMG_JPEG_QUANT_WIDE) && sof->precision == 8u &&
        !wide) {
      wide = q;
    }
  }
  const struct {
    const gimg_jpeg_comp_quant_t * q;
    const char * what;
  } found[] = {
      {late,
          "a scan dequantizes with a quantization table that no DQT defined "
          "before it (T.81 B.2.2 has it installed by then); the definition "
          "after it was used"},
      {redefined,
          want_last
              ? "a quantization table was changed between the scans of a "
                "component (T.81 B.2.2 and B.2.4 forbid it); the one in "
                "force at its last scan was used (jpeg_requantized)"
              : "a quantization table was changed between the scans of a "
                "component (T.81 B.2.2 and B.2.4 forbid it); the one in "
                "force at its first scan was used"},
      {wide,
          "a quantization table of 16-bit elements in an 8-bit frame (T.81 "
          "B.2.4.1 has Pq zero there); it was read as written"},
  };
  for (size_t i = 0; i < sizeof(found) / sizeof(found[0]); i++) {
    if (!found[i].q) {
      continue;
    }
    const GIMG_Result r = gimg_decode_recovered(options, "jpeg", 0u,
        found[i].q->scan_index, found[i].q->scan_offset, 0xDBu, found[i].what);
    if (r != GIMG_OK) {
      return r;
    }
  }
  return GIMG_OK;
}

/**
 * The 8x8 blocks a frame covers, over all its components: the area its
 * decode, and a hierarchical sequence's expansion of it, is proportional to.
 * Every component is counted at the full frame size, which over-counts a
 * subsampled one the same way for every frame of a sequence.
 */
static uint64_t jpeg_frame_blocks(const gimg_jpeg_sof_t * sof) {
  uint64_t bw = ((uint64_t)sof->width + 7u) / 8u;
  uint64_t bh = ((uint64_t)sof->height + 7u) / 8u;
  return bw * bh * (uint64_t)sof->num_components;
}

/**
 * Start another frame of a hierarchical sequence (T.81 B.3.1, Annex J).
 *
 * No table is copied here.  A table segment may stand after the frame header
 * as well as before it (B.2.1), so what applies is what each scan finds in
 * force at its own SOS (B.2.4): the scan snapshots its Huffman tables,
 * arithmetic conditioning and restart interval, and the quantization table of
 * each component it carries (jpeg_bind_quant()).
 *
 * Returns GIMG_OK and sets *out_frame, or an error with *out_why set.
 */
GIMG_NODISCARD static GIMG_Result jpeg_begin_hierarchical_frame(gimg_jpeg_doc_state_t * state,
    uint8_t marker, const gimg_jpeg_sof_t * sof, unsigned char exp_h,
    unsigned char exp_v, gimg_jpeg_frame_t ** out_frame, const char ** out_why) {
  *out_frame = NULL;
  *out_why = NULL;
  // B.3.1: "The first frame for each component or group of components in a
  // hierarchical process shall be encoded by a non-differential frame."  A
  // sequence that opens with a differential frame has nothing to difference
  // against, so the first frame decides what the reference components are.
  if (state->num_frames == 0 && jpeg_sof_is_differential(marker)) {
    *out_why = "hierarchical sequence starts with a differential frame "
               "(T.81 B.3.1: the first frame shall be non-differential)";
    return GIMG_ERR_FORMAT;
  }
  // B.3.1: "The sample precision (P) shall be constant for all frames and have
  // the identical value as that coded in the DHP marker segment."
  if (sof->precision != state->dhp.precision) {
    *out_why = "frame precision differs from DHP (T.81 B.3.1: P shall be "
               "constant for all frames)";
    return GIMG_ERR_FORMAT;
  }
  // B.3.1: "The number of samples per line (X) for all frames shall not exceed
  // the value coded in the DHP marker segment.  If the number of lines (Y) is
  // non-zero in the DHP marker segment, then the number of lines for all
  // frames shall not exceed the value in the DHP marker segment."
  if (sof->width > state->dhp.width) {
    *out_why = "frame is wider than DHP declares (T.81 B.3.1)";
    return GIMG_ERR_FORMAT;
  }
  if (state->dhp.height != 0u && sof->height > state->dhp.height) {
    *out_why = "frame is taller than DHP declares (T.81 B.3.1)";
    return GIMG_ERR_FORMAT;
  }
  // Annex J: either every non-differential frame is DCT-based or every one is
  // lossless, and a lossless sequence admits only lossless frames.  Mixing the
  // two would mean adding a difference produced by one coding model to a
  // reference produced by the other.
  if (state->num_frames > 0) {
    int first_lossless = state->frames[0]->is_lossless;
    if (jpeg_sof_is_lossless(marker) != first_lossless && first_lossless) {
      *out_why = "DCT frame in a lossless hierarchical sequence (T.81 J: if "
                 "the non-differential frames use lossless processes, all "
                 "differential frames shall use lossless processes)";
      return GIMG_ERR_FORMAT;
    }
  }
  if (state->num_frames >= GIMG_JPEG_MAX_FRAMES) {
    *out_why = "too many frames in the hierarchical sequence";
    return GIMG_ERR_LIMIT;
  }
  const GIMG_Allocator * alloc = gimg_alloc_or_default(state->allocator);
  gimg_jpeg_frame_t * f =
      (gimg_jpeg_frame_t *)gimg_malloc(alloc, sizeof(gimg_jpeg_frame_t));
  if (!f) {
    return GIMG_ERR_OOM;
  }
  memset(f, 0, sizeof(*f));
  f->sof = *sof;
  f->sof_marker = marker;
  f->is_differential = (unsigned char)jpeg_sof_is_differential(marker);
  f->is_progressive = (unsigned char)jpeg_sof_is_progressive(marker);
  f->is_lossless = (unsigned char)jpeg_sof_is_lossless(marker);
  f->is_arithmetic = (unsigned char)jpeg_sof_is_arithmetic(marker);
  f->exp_h = exp_h;
  f->exp_v = exp_v;
  state->frames[state->num_frames++] = f;
  *out_frame = f;
  return GIMG_OK;
}

/**
 * Say that a thumbnail the file holds was dropped, and why. A thumbnail is a
 * convenience the main image does not depend on, so a lenient load goes on
 * without it; what it must not do is go on silently, since the document then
 * has one item fewer than the file. Every path on which a thumbnail the file
 * holds does not become an item ends here, once.
 *
 * @p cause says why, and the two kinds are not the same event:
 *
 *  - **It could not be read** (any cause but the two below: the bytes are
 *    damaged, truncated, of a form this reader does not take, or say
 *    something impossible). A warning; under GIMG_Load_Options.strict it is
 *    the recovery the load is refused at, as GIMG_ERR_CORRUPT.
 *  - **The memory to hold it was refused (GIMG_ERR_OOM), or it is past the
 *    load's limits (GIMG_ERR_LIMIT).** Nothing is wrong with the file. A
 *    lenient load says so in a warning and goes on. A strict one fails with
 *    that code, as a load does for any other allocation it cannot make: a
 *    strict load returns either everything the file holds or an error that
 *    says why not, and calling a refused allocation corruption would tell the
 *    caller the file is bad when it is not (and that retrying with more
 *    memory, or wider limits, is pointless when it is not).
 *
 * @p at is the file offset of the segment or the bytes that hold the
 * thumbnail, 0 when unknown. Sets *@p reported.
 * @return GIMG_OK, or under strict GIMG_ERR_OOM or GIMG_ERR_LIMIT, which the
 *   caller returns from the load.
 */
GIMG_NODISCARD static GIMG_Result jpeg_thumbnail_dropped(
    const GIMG_Load_Options * options, GIMG_Diagnostics * diagnostics,
    size_t at, GIMG_Result cause, int * reported) {
  *reported = 1;
  if (cause != GIMG_ERR_OOM && cause != GIMG_ERR_LIMIT) {
    // A thumbnail this library does not read (GIMG_ERR_UNSUPPORTED) is a
    // valid one the document cannot hold; any other refusal is damage.
    jpeg_load_warn_as(diagnostics, at, 0u,
        cause == GIMG_ERR_UNSUPPORTED ? GIMG_DIAG_CAUSE_UNREPRESENTABLE
                                      : GIMG_DIAG_CAUSE_DAMAGE,
        "an embedded thumbnail could not be read and was dropped");
    return GIMG_OK;
  }
  return gimg_left_out(diagnostics, options && options->strict != 0u, cause,
      "jpeg", GIMG_DIAG_NO_INDEX, GIMG_DIAG_NO_INDEX, at, 0u,
      cause == GIMG_ERR_OOM
          ? "an embedded thumbnail was dropped: the memory to hold it was "
            "refused"
          : "an embedded thumbnail was dropped: it is past the load's limits");
}

/**
 * Attach @p thumb_raster to @p doc as a new last item, or say it was dropped
 * when the item cannot be added (the item array is allocated), freeing it
 * then. Sets *@p added when it was attached.
 * @return what jpeg_thumbnail_dropped() returns, or GIMG_OK.
 */
GIMG_NODISCARD static GIMG_Result jpeg_thumbnail_attach(GIMG_Doc * doc,
    GIMG_Raster * thumb_raster, const GIMG_Load_Options * options,
    GIMG_Diagnostics * diagnostics, size_t at, int * added, int * reported) {
  *added = 0;
  const size_t index = gimg_doc_item_count(doc);
  const GIMG_Result r = gimg_doc_set_item_count(doc, index + 1u);
  if (r != GIMG_OK) {
    gimg_raster_destroy(thumb_raster);
    return jpeg_thumbnail_dropped(options, diagnostics, at, r, reported);
  }
  gimg_item_adopt_raster(gimg_doc_item(doc, index), thumb_raster);
  *added = 1;
  return GIMG_OK;
}

/**
 * When the part of the load that read the thumbnail held in the @p index-th
 * raw block of @p tag added an item (the document has more than
 * @p items_before), name that item in the block and note that its raster is
 * what the block's bytes hold (gimg_item_mark_raw_raster()). A JPEG save then
 * writes the block's bytes while the item still holds that raster, and
 * writes the item's raster once it does not; until 2026-11-30 it wrote the
 * JFIF and JFXX bytes whatever had become of the item.
 */
static void jpeg_thumbnail_link(GIMG_Doc * doc, uint32_t tag, size_t index,
    size_t items_before) {
  const size_t n = gimg_doc_item_count(doc);
  if (n <= items_before) {
    return;
  }
  gimg_meta_raw_set_item(gimg_doc_meta_raw(doc), "jpeg", tag, index, n - 1u);
  gimg_item_mark_raw_raster(gimg_doc_item(doc, n - 1u));
}

/**
 * Keep what decoding the thumbnail that is item @p index recovered from, so
 * that each decode of that item reports it again: the diagnostics of @p d,
 * in state->thumb_logs[@p index - 1], the array grown to reach it.
 * @return GIMG_OK or GIMG_ERR_OOM.
 */
GIMG_NODISCARD static GIMG_Result jpeg_thumb_log_set(
    gimg_jpeg_doc_state_t * state, const GIMG_Allocator * alloc, size_t index,
    const GIMG_Diagnostics * d) {
  if (index == 0u) {
    return GIMG_ERR_INTERNAL;
  }
  if (index > state->thumb_log_count) {
    size_t bytes = 0;
    gimg_recovery_log_t * grown =
        gcu_safe_mul_size(index, sizeof(gimg_recovery_log_t), &bytes)
        ? (gimg_recovery_log_t *)gimg_realloc(alloc, state->thumb_logs, bytes)
        : NULL;
    if (!grown) {
      return GIMG_ERR_OOM;
    }
    memset(grown + state->thumb_log_count, 0,
        (index - state->thumb_log_count) * sizeof(gimg_recovery_log_t));
    state->thumb_logs = grown;
    state->thumb_log_count = index;
  }
  return gimg_recovery_log_set(&state->thumb_logs[index - 1u], alloc, d, 0u);
}

/**
 * A thumbnail raster of @p w x @p h in @p fmt, or the drop said when it
 * cannot be made (its pixels are bounded above, so that is memory refused).
 * @return GIMG_OK with *@p out set or NULL (dropped and said), or what
 *   jpeg_thumbnail_dropped() returns.
 */
GIMG_NODISCARD static GIMG_Result jpeg_thumbnail_raster(
    const GIMG_Allocator * alloc, uint32_t w, uint32_t h,
    const GIMG_Pixel_Format * fmt, const GIMG_Load_Options * options,
    GIMG_Diagnostics * diagnostics, size_t at, GIMG_Raster ** out,
    int * reported) {
  *out = NULL;
  GIMG_Result r = gimg_raster_create_with_allocator(
      alloc, w, h, fmt, GIMG_RASTER_OWNED, NULL, 0, out);
  if (r == GIMG_OK && *out) {
    return GIMG_OK;
  }
  *out = NULL;
  return jpeg_thumbnail_dropped(options, diagnostics, at,
      r == GIMG_OK ? GIMG_ERR_OOM : r, reported);
}

/**
 * One JPEG stream of @p len bytes at @p data, loaded as a nested file and
 * decoded into *@p out (allocated from @p alloc): what its load says goes to
 * @p diagnostics, what its decode recovered from to @p recovered.
 * @return GIMG_OK with *@p out set, or why not.
 */
GIMG_NODISCARD static GIMG_Result jpeg_bytes_raster(
    const GIMG_Allocator * alloc, const GIMG_Load_Options * options,
    GIMG_Diagnostics * diagnostics, GIMG_Diagnostics * recovered,
    const unsigned char * data, size_t len, GIMG_Raster ** out) {
  *out = NULL;
  GIMG_Stream * stream = NULL;
  GIMG_Result r =
      gimg_stream_create_memory_with_allocator(alloc, data, len, &stream);
  if (r != GIMG_OK || !stream) {
    // A memory stream over bytes already held fails only for its own
    // allocation.
    return r == GIMG_OK ? GIMG_ERR_OOM : r;
  }
  GIMG_Doc * thumb_doc = NULL;
  r = gimg_jpeg_load_nested(stream, options, diagnostics, &thumb_doc);
  gimg_stream_destroy(stream);
  if (r == GIMG_OK && (!thumb_doc || gimg_doc_item_count(thumb_doc) < 1)) {
    r = GIMG_ERR_CORRUPT; // Loaded, and nothing in it to show.
  }
  if (r == GIMG_OK) {
    GIMG_Decode_Options dopts;
    gimg_decode_options_default(&dopts);
    dopts.diagnostics = recovered;
    GIMG_Raster * thumb_raster = NULL;
    r = gimg_item_decode(gimg_doc_item(thumb_doc, 0), &dopts, &thumb_raster);
    if (r == GIMG_OK && !thumb_raster) {
      r = GIMG_ERR_CORRUPT;
    }
    if (r == GIMG_OK) {
      r = gimg_raster_copy_with_allocator(alloc, thumb_raster, out);
      if (r == GIMG_OK && !*out) {
        r = GIMG_ERR_OOM;
      }
    }
    gimg_raster_destroy(thumb_raster);
  }
  if (thumb_doc) {
    gimg_doc_destroy(thumb_doc);
  }
  return r;
}

/**
 * A TIFF TechNote 2 thumbnail split across @p parts' strips, read as
 * TechNote 2 has it: each strip its own JPEG stream (joined to JPEGTables as
 * the one-strip reading joins it), decoded, and the strips stacked top to
 * bottom; each strip's frame as wide as the first and as tall as
 * RowsPerStrip, the last no taller (gimg_jpeg_tn2_strips_geometry()). Until
 * 2026-11-30 such a thumbnail was not read at all.
 * @return GIMG_OK with *@p out; GIMG_ERR_CORRUPT when a strip does not read
 *   or the strips do not make one picture; GIMG_ERR_OOM.
 */
GIMG_NODISCARD static GIMG_Result jpeg_tn2_strips_raster(
    const GIMG_Allocator * alloc, const GIMG_Load_Options * options,
    GIMG_Diagnostics * diagnostics, GIMG_Diagnostics * recovered,
    const unsigned char * tiff, size_t tiff_len,
    const gimg_exif_tiff_jpeg_parts_t * parts, GIMG_Raster ** out) {
  *out = NULL;
  const uint32_t n = parts->strip_count;
  if (n < 2u || n > GIMG_JPEG_MAX_TN2_STRIPS) {
    return GIMG_ERR_CORRUPT;
  }
  GIMG_Raster * strips[GIMG_JPEG_MAX_TN2_STRIPS];
  uint32_t w[GIMG_JPEG_MAX_TN2_STRIPS];
  uint32_t h[GIMG_JPEG_MAX_TN2_STRIPS];
  memset(strips, 0, sizeof(strips));
  GIMG_Result r = GIMG_OK;
  uint32_t total = 0;
  for (uint32_t k = 0; k < n && r == GIMG_OK; k++) {
    const unsigned char * strip = NULL;
    size_t strip_len = 0;
    r = gimg_exif_tiff_jpeg_strip(parts, tiff, tiff_len, k, &strip,
        &strip_len);
    void * joined = NULL;
    size_t joined_len = 0;
    if (r == GIMG_OK) {
      r = gimg_exif_tiff_jpeg_join(alloc, strip, strip_len, parts->tables,
          parts->tables_len, &joined, &joined_len);
    }
    if (r == GIMG_OK) {
      r = jpeg_bytes_raster(alloc, options, diagnostics, recovered,
          (const unsigned char *)joined, joined_len, &strips[k]);
    }
    gimg_free(alloc, joined);
    if (r == GIMG_OK) {
      w[k] = gimg_raster_width(strips[k]);
      h[k] = gimg_raster_height(strips[k]);
      total += h[k];
      const GIMG_Pixel_Format * f = gimg_raster_format(strips[k]);
      const GIMG_Pixel_Format * f0 = gimg_raster_format(strips[0]);
      // Each raster holds its own copy of its format: compared by value.
      if (f->channel_model != f0->channel_model ||
          f->channel_type != f0->channel_type || f->layout != f0->layout ||
          f->channel_count != f0->channel_count ||
          f->alpha_form != f0->alpha_form ||
          memcmp(f->bits_per_channel, f0->bits_per_channel,
              sizeof(f->bits_per_channel)) != 0) {
        r = GIMG_ERR_CORRUPT; // one strip gray, another color
      }
    }
  }
  if (r == GIMG_OK && !gimg_jpeg_tn2_strips_geometry(parts, n, w, h)) {
    r = GIMG_ERR_CORRUPT;
  }
  if (r == GIMG_OK) {
    r = gimg_raster_create_with_allocator(alloc, w[0], total,
        gimg_raster_format(strips[0]), GIMG_RASTER_OWNED, NULL, 0, out);
    if (r == GIMG_OK && !*out) {
      r = GIMG_ERR_OOM;
    }
  }
  if (r == GIMG_OK) {
    r = gimg_raster_set_color_info(*out, gimg_raster_color_info_const(strips[0]));
  }
  if (r == GIMG_OK) {
    unsigned char * dst = (unsigned char *)gimg_raster_pixels(*out);
    const size_t dst_stride = gimg_raster_stride_bytes(*out);
    for (uint32_t k = 0; k < n; k++) {
      const unsigned char * src =
          (const unsigned char *)gimg_raster_pixels_const(strips[k]);
      const size_t src_stride = gimg_raster_stride_bytes(strips[k]);
      const size_t row = src_stride < dst_stride ? src_stride : dst_stride;
      for (uint32_t y = 0; y < h[k]; y++) {
        memcpy(dst, src + (size_t)y * src_stride, row);
        dst += dst_stride;
      }
    }
  }
  else {
    gimg_raster_destroy(*out);
    *out = NULL;
  }
  for (uint32_t k = 0; k < n; k++) {
    gimg_raster_destroy(strips[k]);
  }
  return r;
}

/**
 * jpeg_thumbnail_from_bytes() for a thumbnail that is one stream (@p data
 * and @p len) or, with @p parts, a TechNote 2 thumbnail split across strips
 * of the Exif TIFF blob @p data of @p len bytes (jpeg_tn2_strips_raster()).
 */
GIMG_NODISCARD static GIMG_Result jpeg_thumbnail_from(gimg_jpeg_doc_state_t * state,
    GIMG_Doc * doc, const GIMG_Load_Options * options,
    GIMG_Diagnostics * diagnostics, const unsigned char * data, size_t len,
    const gimg_exif_tiff_jpeg_parts_t * parts, size_t at, int exact,
    int * added, int * reported) {
  const GIMG_Allocator * alloc = gimg_alloc_or_default(state->allocator);
  *added = 0;
  const size_t mark = diagnostics ? diagnostics->count : 0u;
  // The item it becomes: the next one.
  const size_t index = gimg_doc_item_count(doc);
  GIMG_Diagnostics recovered;
  gimg_diagnostics_default(&recovered);
  recovered.allocator = alloc;
  GIMG_Raster * copy_raster = NULL;
  GIMG_Result r = parts
      ? jpeg_tn2_strips_raster(alloc, options, diagnostics, &recovered, data,
            len, parts, &copy_raster)
      : jpeg_bytes_raster(alloc, options, diagnostics, &recovered, data, len,
            &copy_raster);
  if (r == GIMG_OK) {
    r = gimg_doc_set_item_count(doc, index + 1u);
    if (r == GIMG_OK) {
      gimg_item_adopt_raster(gimg_doc_item(doc, index), copy_raster);
      *added = 1;
    }
    else {
      gimg_raster_destroy(copy_raster);
    }
  }
  if (!exact) {
    for (size_t i = 0; i < recovered.count; i++) {
      recovered.items[i].offset = 0u;
    }
    if (diagnostics) {
      for (size_t i = mark; i < diagnostics->count; i++) {
        diagnostics->items[i].offset = 0u;
      }
    }
  }
  if (*added) {
    // The decode's recoveries, as of its item and the file, kept for that
    // item's decodes; a log that cannot be kept drops the thumbnail rather
    // than let a later strict decode of it pass.
    gimg_diag_rebase(&recovered, 0u, at, (uint32_t)index);
    if (jpeg_thumb_log_set(state, alloc, index, &recovered) != GIMG_OK) {
      // Taking the item off again allocates the shorter item array; if that
      // is refused too, a thumbnail without its log would decode under strict
      // as though it had nothing to recover from, so the load fails.
      const GIMG_Result shrink = gimg_doc_set_item_count(doc, index);
      if (shrink != GIMG_OK) {
        gimg_diagnostics_destroy(&recovered);
        return shrink;
      }
      *added = 0;
      r = GIMG_ERR_OOM; // This was silent until 2026-11-29.
    }
  }
  if (diagnostics) {
    gimg_diag_rebase(diagnostics, mark, at, (uint32_t)index);
    if (*added && gimg_diag_forward(diagnostics, &recovered) != GIMG_OK) {
      gimg_budget_note_diag_lost();
    }
    else if (!*added) {
      // What the thumbnail's own load refused is not the outer load's error.
      gimg_diag_demote(diagnostics, mark,
          gimg_cause_of_refusal(r == GIMG_OK ? GIMG_ERR_CORRUPT : r));
    }
  }
  gimg_diagnostics_destroy(&recovered);
  if (!*added) {
    return jpeg_thumbnail_dropped(options, diagnostics, at,
        r == GIMG_OK ? GIMG_ERR_CORRUPT : r, reported);
  }
  return GIMG_OK;
}

/**
 * Load and decode an embedded JPEG thumbnail of @p len bytes at @p data and
 * attach it to @p doc as a new last item, setting *@p added.
 *
 * A thumbnail is a convenience the main image does not depend on, so one that
 * cannot be read is dropped and the load goes on.  What its load refused is
 * kept in @p diagnostics as warnings, followed by one saying it was dropped;
 * what its decode recovered from is reported as warnings too, and kept in
 * state->thumb_logs so that decoding its item reports it again (and refuses
 * it under strict).  Every such diagnostic is restated as of that item and of
 * @p at, the file offset where @p data begins: an offset inside a thumbnail
 * becomes one in the file.  A thumbnail assembled from several pieces has no
 * single place in the file; its caller passes the offset of the segment that
 * holds it with @p exact clear, and every offset becomes that.  @p at of 0
 * means unknown.
 *
 * Every path that does not add it says so, through
 * jpeg_thumbnail_dropped(), and sets *@p reported.
 *
 * @return GIMG_OK whether or not a thumbnail was added; under strict, the
 *   GIMG_ERR_OOM or GIMG_ERR_LIMIT a thumbnail was dropped for; and another
 *   code when the document could not be left in a consistent state (a
 *   thumbnail whose recovery log could not be kept, and which could not be
 *   taken off the document again), which fails the load.
 */
GIMG_NODISCARD static GIMG_Result jpeg_thumbnail_from_bytes(gimg_jpeg_doc_state_t * state,
    GIMG_Doc * doc, const GIMG_Load_Options * options,
    GIMG_Diagnostics * diagnostics, const unsigned char * data, size_t len,
    size_t at, int exact, int * added, int * reported) {
  return jpeg_thumbnail_from(state, doc, options, diagnostics, data, len,
      NULL, at, exact, added, reported);
}

/**
 * Read the one byte gimg_stream_peek() has just shown. It is there, so a read
 * that does not return it is the stream failing (a caller's read callback),
 * and the scan is not walked on from a position nobody knows.
 */
GIMG_NODISCARD static GIMG_Result jpeg_consume_peeked(
    GIMG_Stream * stream, unsigned char * out) {
  size_t n = 0;
  const GIMG_Result r = gimg_stream_read(stream, out, 1, &n);
  if (r != GIMG_OK) {
    return r;
  }
  return n == 1u ? GIMG_OK : GIMG_ERR_IO;
}

/**
 * Set the document's common description to @p len bytes of @p text, making
 * the common metadata first when @p *common is NULL. A refused copy fails
 * the load (GIMG_ERR_OOM): a document whose description silently went
 * missing would say the file had none.
 */
GIMG_NODISCARD static GIMG_Result jpeg_load_set_description(GIMG_Doc * doc,
    GIMG_Meta_Common ** common, const GIMG_Allocator * alloc,
    const unsigned char * text, size_t len) {
  if (!*common) {
    const GIMG_Result r = gimg_doc_ensure_meta_common(doc, common);
    if (r != GIMG_OK) {
      return r;
    }
  }
  char * buf = (char *)gimg_malloc(alloc, len + 1u);
  if (!buf) {
    return GIMG_ERR_OOM;
  }
  memcpy(buf, text, len);
  buf[len] = '\0';
  const GIMG_Result r = gimg_meta_common_set_description(*common, buf);
  gimg_free(alloc, buf);
  return r;
}

/**
 * The loader.  @p nested is set for a stream that came from inside another
 * file - an embedded thumbnail, a TIFF's JPEG strip - and makes this load
 * leave thumbnails alone: a thumbnail's own thumbnail is nobody's to show,
 * and following them made the depth of the recursion the file's to choose,
 * at about twenty-seven bytes a level.
 */
/**
 * Append one APP segment's payload (@p data, owned from here on) to the list
 * at *@p list of *@p count. On GIMG_ERR_OOM @p data is freed and the list is
 * as it was.
 */
GIMG_NODISCARD static GIMG_Result jpeg_app_segment_push(
    const GIMG_Allocator * alloc, gimg_jpeg_app_segment_t ** list,
    size_t * count, unsigned char * data, size_t len, size_t offset) {
  size_t bytes = 0;
  gimg_jpeg_app_segment_t * grown =
      gcu_safe_mul_size(*count + 1u, sizeof(gimg_jpeg_app_segment_t), &bytes)
      ? (gimg_jpeg_app_segment_t *)gimg_realloc(alloc, *list, bytes)
      : NULL;
  if (!grown) {
    gimg_free(alloc, data);
    return GIMG_ERR_OOM;
  }
  *list = grown;
  grown[*count].data = data;
  grown[*count].len = len;
  grown[*count].offset = offset;
  (*count)++;
  return GIMG_OK;
}

GIMG_NODISCARD static GIMG_Result jpeg_load_impl(GIMG_Codec * codec, GIMG_Stream * stream,
    const GIMG_Load_Options * options, GIMG_Diagnostics * diagnostics,
    GIMG_Doc ** out_doc, bool nested) {
  if (!codec || !stream || !out_doc) {
    return GIMG_ERR_INTERNAL;
  }
  *out_doc = NULL;

  GIMG_Result r = gimg_jpeg_verify_soi(stream);
  if (r != GIMG_OK) {
    jpeg_load_fmt_debug("verify_soi failed", 0, 0);
    if (diagnostics) {
      gimg_diag_add(diagnostics, "jpeg", GIMG_DIAG_NO_INDEX, GIMG_DIAG_NO_INDEX, 0u,
          (uint32_t)GIMG_JPEG_MARKER_SOI, GIMG_DIAG_ERROR,
          "missing or invalid SOI");
    }
    return r;
  }

  const GIMG_Allocator * alloc = codec->allocator;
  alloc = gimg_alloc_or_default(alloc);
  const GIMG_Limits * limits = options ? options->limits : NULL;
  size_t max_seg_payload = jpeg_max_segment_payload(limits);

  gimg_jpeg_doc_state_t * state = (gimg_jpeg_doc_state_t *)gimg_malloc(
      alloc, sizeof(gimg_jpeg_doc_state_t));
  if (!state) {
    return GIMG_ERR_OOM;
  }
  memset(state, 0, sizeof(*state));
  // T.81 B.2.4.3 defaults, in force unless a DAC segment overrides them.
  jpeg_arith_cond_defaults(&state->arith_cond);
  state->allocator = alloc;

  // T.81 B.4: tables installed from a table-specification stream, for a frame
  // whose own are absent.  They go in before anything is read, so that the
  // stream's own segments override them where it has any - which is what
  // B.2.4.1's "until redefined" means.
  if (options && options->jpeg_tables) {
    const char * why = NULL;
    r = gimg_jpeg_tables_install(options->jpeg_tables, state, alloc, &why);
    if (r != GIMG_OK) {
      jpeg_load_diag(diagnostics, 0, 0, r, why);
      gimg_jpeg_free_doc_state(codec, state);
      return r;
    }
  }

  bool seen_sof = false;
  bool have_pending_marker = false;
  uint8_t pending_marker = 0;
  // Hierarchical sequence bookkeeping (T.81 B.3): the frame whose scans are
  // being read, and any EXP segment waiting to be handed to the next frame.
  gimg_jpeg_frame_t * cur_frame = NULL;
  int pending_exp = 0;
  unsigned char pending_exp_h = 0;
  unsigned char pending_exp_v = 0;
  // Where the APP segments JFIF 1.02 and Exif 2.3 place stand: both put
  // theirs directly after SOI, and JFIF puts every JFXX segment directly
  // behind its APP0. Whether a segment other than an APPn has been read (a
  // JFIF or Exif segment after one is misplaced), whether a scan has (the
  // readers part over one after that), and whether the segment just read
  // was a JFIF APP0 or a JFXX standing behind one, and that JFIF's version.
  bool seen_non_app = false;
  bool seen_scan = false;
  bool jfif_chain = false;
  unsigned jfif_chain_version = 0u;
  const uint8_t dup_jfif = options ? options->jpeg_duplicate_jfif
                                   : (uint8_t)GIMG_JPEG_DUPLICATE_JFIF_LAST;
  const uint8_t app_after_scan = options ? options->jpeg_app_after_scan : 0u;

  for (;;) {
    size_t seg_start = 0;
    uint8_t marker = 0;
    {
      size_t pos = gimg_stream_tell(stream);
      if (pos != (size_t)-1) {
        seg_start = pos;
      }
    }
    size_t skipped = 0;
    if (have_pending_marker) {
      marker = pending_marker;
      have_pending_marker = false;
      r = GIMG_OK;
    }
    else {
      size_t pos = gimg_stream_tell(stream);
      if (pos != (size_t)-1) {
        seg_start = pos;
      }
      r = gimg_jpeg_read_marker(stream, &marker, &skipped);
    }
    if (r != GIMG_OK) {
      jpeg_load_diag(diagnostics, seg_start, 0, r, "truncated before marker");
      gimg_jpeg_free_doc_state(codec, state);
      return r;
    }
    if (skipped > 0) {
      // libjpeg's "extraneous bytes before marker": bytes between two
      // segments that are neither a marker nor fill.  Skipped, which is a
      // recovery; the offset is where they start.
      jpeg_load_warn(diagnostics, seg_start, marker,
          "bytes that belong to no segment come before this marker; they "
          "were skipped");
      if (seg_start != 0u) {
        size_t pos = gimg_stream_tell(stream);
        if (pos != (size_t)-1 && pos >= 2u) {
          seg_start = pos - 2u;
        }
      }
    }

    if (marker == GIMG_JPEG_MARKER_EOI) {
      // A table defined behind the last frame's scans, for a component whose
      // scan found none (jpeg_late_quant()).
      if (cur_frame) {
        jpeg_late_quant(state, &cur_frame->sof, cur_frame->comp_quant);
      }
      else {
        jpeg_late_quant(state, &state->sof, state->comp_quant);
      }
      break;
    }

    if (gimg_jpeg_marker_has_no_length(marker)) {
      // TEM is for private use and is skipped, as B.1.1.3 allows.  A restart
      // marker belongs inside a scan's data, where the scan reader takes it,
      // and the SOI that opens the file was read before this loop; either
      // one here belongs to nothing, and skipping it is a recovery.
      if (marker != GIMG_JPEG_MARKER_TEM) {
        jpeg_load_warn(diagnostics, seg_start, marker,
            "a restart marker or SOI outside any scan was ignored");
      }
      continue;
    }

    uint16_t length = 0;
    r = gimg_jpeg_read_segment_length(stream, &length);
    if (r != GIMG_OK) {
      jpeg_load_diag(
          diagnostics, seg_start, marker, r, "truncated segment length");
      gimg_jpeg_free_doc_state(codec, state);
      return r;
    }
    // Payload size = length - 2 (length field is 2 bytes).
    size_t payload_size = (length >= 2) ? (size_t)(length - 2) : 0;
    if (length < 2) {
      jpeg_load_diag(diagnostics, seg_start, marker, GIMG_ERR_FORMAT,
          "invalid segment length");
      gimg_jpeg_free_doc_state(codec, state);
      return GIMG_ERR_FORMAT;
    }
    if (payload_size > max_seg_payload) {
      jpeg_load_diag(diagnostics, seg_start, marker, GIMG_ERR_LIMIT,
          "segment exceeds max_chunk_size");
      gimg_jpeg_free_doc_state(codec, state);
      return GIMG_ERR_LIMIT;
    }
    // All payload_buf accesses below are bounded by payload_size (and
    // segment-specific minimums, e.g. SOF/SOS/DHT/DQT length checks).

    unsigned char * payload_buf = NULL;
    if (payload_size > 0) {
      payload_buf = (unsigned char *)gimg_malloc(alloc, payload_size);
      if (!payload_buf) {
        gimg_jpeg_free_doc_state(codec, state);
        return GIMG_ERR_OOM;
      }
      r = gimg_stream_read_exact(stream, payload_buf, payload_size);
      if (r != GIMG_OK) {
        gimg_free(alloc, payload_buf);
        jpeg_load_diag(diagnostics, seg_start, marker, GIMG_ERR_IO,
            "truncated segment payload");
        gimg_jpeg_free_doc_state(codec, state);
        return (r != GIMG_OK) ? r : GIMG_ERR_FORMAT;
      }
    }

    // What came before this segment, then this segment's own mark on it.
    const bool after_non_app = seen_non_app;
    const bool after_scan = seen_scan;
    const bool behind_jfif = jfif_chain;
    const unsigned behind_jfif_version = jfif_chain_version;
    if (marker < GIMG_JPEG_MARKER_APP0 || marker > GIMG_JPEG_MARKER_APP15) {
      seen_non_app = true;
    }
    if (marker == GIMG_JPEG_MARKER_SOS) {
      seen_scan = true;
    }
    jfif_chain = false; // reopened below by a JFIF APP0 or a JFXX behind one

    switch (marker) {
    // T.81 B.3.2: DHP announces hierarchical mode.  It has the syntax of a
    // frame header but introduces no frame: it declares the size and sampling
    // factors the sequence of frames adds up to, which is what the decoded
    // image measures, and what B.3.1 then bounds every frame header against.
    case GIMG_JPEG_MARKER_DHP: {
      if (state->is_hierarchical || seen_sof) {
        gimg_free(alloc, payload_buf);
        jpeg_load_diag(diagnostics, seg_start, marker, GIMG_ERR_FORMAT,
            state->is_hierarchical
                ? "a second DHP segment (T.81 B.3.2 allows one)"
                : "DHP after a frame header (T.81 B.3.2: it shall precede "
                  "the first frame)");
        gimg_jpeg_free_doc_state(codec, state);
        return GIMG_ERR_FORMAT;
      }
      r = jpeg_parse_sof(payload_buf, payload_size, marker, &state->dhp);
      gimg_free(alloc, payload_buf);
      if (r != GIMG_OK) {
        jpeg_load_diag(diagnostics, seg_start, marker, r, "invalid DHP");
        gimg_jpeg_free_doc_state(codec, state);
        return r;
      }
      state->is_hierarchical = 1;
      // The completed image is what this document is: everything downstream
      // that asks how big the image is - the pixel-count limit below, the
      // item's dimensions, the raster the decoder allocates - means the DHP
      // size, not whatever the first (smallest) frame in the pyramid says.
      state->sof = state->dhp;
      break;
    }
    // T.81 B.3.3: EXP asks for the reference components to be expanded by two
    // before the next frame uses them.  It applies to that one frame, so it is
    // held here and handed to the next frame header rather than kept on the
    // document.
    case GIMG_JPEG_MARKER_EXP: {
      if (!state->is_hierarchical) {
        gimg_free(alloc, payload_buf);
        jpeg_load_diag(diagnostics, seg_start, marker, GIMG_ERR_FORMAT,
            "EXP outside a hierarchical sequence (T.81 B.3.3)");
        gimg_jpeg_free_doc_state(codec, state);
        return GIMG_ERR_FORMAT;
      }
      // Table B.11: Le is 3, so the payload is the single Eh|Ev byte.
      if (payload_size != 1u || !payload_buf) {
        gimg_free(alloc, payload_buf);
        jpeg_load_diag(diagnostics, seg_start, marker, GIMG_ERR_FORMAT,
            "EXP payload is not one byte (T.81 Table B.11: Le = 3)");
        gimg_jpeg_free_doc_state(codec, state);
        return GIMG_ERR_FORMAT;
      }
      {
        uint8_t eh = (uint8_t)((payload_buf[0] >> 4) & 0x0Fu);
        uint8_t ev = (uint8_t)(payload_buf[0] & 0x0Fu);
        gimg_free(alloc, payload_buf);
        if (eh > 1u || ev > 1u) {
          jpeg_load_diag(diagnostics, seg_start, marker, GIMG_ERR_FORMAT,
              "EXP Eh/Ev must be 0 or 1 (T.81 Table B.11)");
          gimg_jpeg_free_doc_state(codec, state);
          return GIMG_ERR_FORMAT;
        }
        if (pending_exp) {
          jpeg_load_diag(diagnostics, seg_start, marker, GIMG_ERR_FORMAT,
              "two EXP segments before one frame (T.81 B.3.1: no more than "
              "one shall precede a given frame)");
          gimg_jpeg_free_doc_state(codec, state);
          return GIMG_ERR_FORMAT;
        }
        pending_exp = 1;
        pending_exp_h = eh;
        pending_exp_v = ev;
      }
      break;
    }
    case GIMG_JPEG_MARKER_SOF0:
    case GIMG_JPEG_MARKER_SOF1:
    case GIMG_JPEG_MARKER_SOF2:
    case GIMG_JPEG_MARKER_SOF3:
    case GIMG_JPEG_MARKER_SOF5:
    case GIMG_JPEG_MARKER_SOF6:
    case GIMG_JPEG_MARKER_SOF7:
    case GIMG_JPEG_MARKER_SOF9:
    case GIMG_JPEG_MARKER_SOF10:
    case GIMG_JPEG_MARKER_SOF11:
    case GIMG_JPEG_MARKER_SOF13:
    case GIMG_JPEG_MARKER_SOF14:
    case GIMG_JPEG_MARKER_SOF15: {
      // Outside a hierarchical sequence a file holds exactly one frame
      // (B.2.1), and a differential frame has nothing to be differential
      // against.
      if (!state->is_hierarchical) {
        if (seen_sof) {
          jpeg_load_diag(diagnostics, seg_start, marker, GIMG_ERR_FORMAT,
              "a second frame header; outside a hierarchical sequence a file "
              "holds one frame (T.81 B.2.1)");
          gimg_free(alloc, payload_buf);
          gimg_jpeg_free_doc_state(codec, state);
          return GIMG_ERR_FORMAT;
        }
        if (jpeg_sof_is_differential(marker)) {
          gimg_free(alloc, payload_buf);
          jpeg_load_diag(diagnostics, seg_start, marker, GIMG_ERR_FORMAT,
              "differential frame outside a hierarchical sequence (T.81 "
              "B.3.1: it shall follow a DHP segment)");
          gimg_jpeg_free_doc_state(codec, state);
          return GIMG_ERR_FORMAT;
        }
        r = jpeg_parse_sof(payload_buf, payload_size, marker, &state->sof);
        gimg_free(alloc, payload_buf);
        if (r != GIMG_OK) {
          jpeg_load_diag(diagnostics, seg_start, marker, r, "invalid SOF");
          gimg_jpeg_free_doc_state(codec, state);
          return r;
        }
        state->is_progressive = jpeg_sof_is_progressive(marker);
        state->is_lossless = jpeg_sof_is_lossless(marker);
        state->is_arithmetic = jpeg_sof_is_arithmetic(marker);
        seen_sof = true;
        break;
      }

      // Hierarchical: this SOF starts another frame of the sequence (B.3.1).
      {
        gimg_jpeg_sof_t fsof;
        r = jpeg_parse_sof(payload_buf, payload_size, marker, &fsof);
        gimg_free(alloc, payload_buf);
        if (r != GIMG_OK) {
          jpeg_load_diag(
              diagnostics, seg_start, marker, r, "invalid frame header");
          gimg_jpeg_free_doc_state(codec, state);
          return r;
        }
        const char * why = NULL;
        r = jpeg_begin_hierarchical_frame(state, marker, &fsof, pending_exp_h,
            pending_exp_v, &cur_frame, &why);
        pending_exp = 0;
        pending_exp_h = 0;
        pending_exp_v = 0;
        if (r != GIMG_OK) {
          jpeg_load_diag(diagnostics, seg_start, marker, r,
              why ? why : "invalid frame in hierarchical sequence");
          gimg_jpeg_free_doc_state(codec, state);
          return r;
        }
        seen_sof = true;
      }
      break;
    }
    case GIMG_JPEG_MARKER_DQT: {
      const char * why = NULL;
      r = gimg_jpeg_apply_dqt(state, payload_buf, payload_size, &why);
      if (payload_buf) {
        gimg_free(alloc, payload_buf);
      }
      if (r != GIMG_OK) {
        jpeg_load_diag(diagnostics, seg_start, marker, r, why);
        gimg_jpeg_free_doc_state(codec, state);
        return r;
      }
      break;
    }
    case GIMG_JPEG_MARKER_DAC: {
      const char * why = NULL;
      r = gimg_jpeg_apply_dac(state, payload_buf, payload_size, &why);
      if (payload_buf) {
        gimg_free(alloc, payload_buf);
      }
      if (r != GIMG_OK) {
        jpeg_load_diag(diagnostics, seg_start, marker, r, why);
        gimg_jpeg_free_doc_state(codec, state);
        return r;
      }
      break;
    }
    case GIMG_JPEG_MARKER_DRI: {
      const char * why = NULL;
      r = gimg_jpeg_apply_dri(state, payload_buf, payload_size, &why);
      if (payload_buf) {
        gimg_free(alloc, payload_buf);
      }
      if (r != GIMG_OK) {
        jpeg_load_diag(diagnostics, seg_start, marker, r, why);
        gimg_jpeg_free_doc_state(codec, state);
        return r;
      }
      break;
    }
    case GIMG_JPEG_MARKER_DNL: {
      const char * why = NULL;
      r = jpeg_apply_dnl(state, payload_buf, payload_size, &why);
      if (payload_buf) {
        gimg_free(alloc, payload_buf);
      }
      if (r != GIMG_OK) {
        jpeg_load_diag(diagnostics, seg_start, marker, r, why);
        gimg_jpeg_free_doc_state(codec, state);
        return r;
      }
      break;
    }
    case GIMG_JPEG_MARKER_DHT: {
      r = jpeg_apply_dht_payload(state, payload_buf, payload_size, alloc);
      if (r == GIMG_OK) {
        r = jpeg_record_dht_payload(state, payload_buf, payload_size, alloc);
      }
      gimg_free(alloc, payload_buf);
      if (r != GIMG_OK) {
        gimg_jpeg_free_doc_state(codec, state);
        return r;
      }
      break;
    }
    case GIMG_JPEG_MARKER_SOS: {
      if (!seen_sof) {
        if (payload_buf)
          gimg_free(alloc, payload_buf);
        jpeg_load_diag(
            diagnostics, seg_start, marker, GIMG_ERR_FORMAT, "SOS before SOF");
        gimg_jpeg_free_doc_state(codec, state);
        return GIMG_ERR_FORMAT;
      }
      // In a hierarchical sequence the scan belongs to the frame whose header
      // we last read, not to the document; everything below is otherwise the
      // same, because B.3.1 makes the frame structure identical to the
      // non-hierarchical one.
      gimg_jpeg_scan_t * sos_scans = cur_frame ? cur_frame->scans : state->scans;
      unsigned * sos_num_scans =
          cur_frame ? &cur_frame->num_scans : &state->num_scans;
      const gimg_jpeg_sof_t * sos_sof = cur_frame ? &cur_frame->sof : &state->sof;
      const int sos_progressive =
          cur_frame ? (int)cur_frame->is_progressive : state->is_progressive;
      // T.81 A.2.3: a sequential or lossless frame may be coded as several
      // non-interleaved scans, one per component, rather than as a single
      // interleaved one, and files in the wild are - libjpeg writes them for
      // any scan script that names one component at a time.  What is not legal
      // is a second scan after one that already carried every component, which
      // is a second copy of the frame.
      if (!sos_progressive && *sos_num_scans > 0 &&
          sos_scans[0].comp_count >= sos_sof->num_components) {
        if (payload_buf)
          gimg_free(alloc, payload_buf);
        jpeg_load_diag(diagnostics, seg_start, marker, GIMG_ERR_FORMAT,
            "a second scan after an interleaved one (T.81 A.2.3)");
        gimg_jpeg_free_doc_state(codec, state);
        return GIMG_ERR_FORMAT;
      }
      unsigned sos_scan_cap = GIMG_JPEG_MAX_SCANS;
      if (sos_progressive) {
        // A progressive frame needs a bounded number of scans per component
        // (see GIMG_JPEG_PROGRESSIVE_SCANS_PER_COMPONENT); a frame past that
        // is not a picture but a request for that many passes over it.
        const unsigned per = GIMG_JPEG_PROGRESSIVE_SCANS_PER_COMPONENT *
            (unsigned)sos_sof->num_components;
        if (per < sos_scan_cap) {
          sos_scan_cap = per;
        }
      }
      if (*sos_num_scans >= sos_scan_cap) {
        if (payload_buf)
          gimg_free(alloc, payload_buf);
        jpeg_load_diag(
            diagnostics, seg_start, marker, GIMG_ERR_LIMIT, "too many scans");
        gimg_jpeg_free_doc_state(codec, state);
        return GIMG_ERR_LIMIT;
      }
      // Parse SOS header per ITU-T T.81 / ISO/IEC 10918-1 Annex B: Ns (1), then
      // Ns x (Cs, Td|Ta), then Ss (1), Se (1), and one byte with Ah (high 4
      // bits) and Al (low 4 bits). So payload length is 6 + 2*Ns - 2 = 4 + 2*Ns
      // bytes.
      const size_t min_sos_payload = 6u; // Ns=1: 1 + 2 + 3 = 6
      if (payload_size < min_sos_payload || !payload_buf) {
        if (payload_buf)
          gimg_free(alloc, payload_buf);
        jpeg_load_diag(diagnostics, seg_start, marker, GIMG_ERR_FORMAT,
            "SOS payload too short");
        gimg_jpeg_free_doc_state(codec, state);
        return GIMG_ERR_FORMAT;
      }
      {
        uint8_t ns = payload_buf[0];
        // T.81 B.2.3 Table B.3: Ns is 1 to 4, whatever Nf is.  A frame of more
        // than four components is legal (B.2.2) and is written as several
        // scans; a scan that claims more than four is not.
        if (ns == 0 || ns > GIMG_JPEG_MAX_SCAN_COMPONENTS ||
            ns > sos_sof->num_components ||
            (size_t)(4 + ns * 2) > payload_size) {
          if (payload_buf)
            gimg_free(alloc, payload_buf);
          jpeg_load_diag(diagnostics, seg_start, marker, GIMG_ERR_FORMAT,
              "invalid SOS Ns or payload length");
          gimg_jpeg_free_doc_state(codec, state);
          return GIMG_ERR_FORMAT;
        }
        gimg_jpeg_scan_t * scan = &sos_scans[*sos_num_scans];
        memset(scan, 0, sizeof(*scan));
        // B.2.4.4: the restart interval in force is the one most recently
        // defined before this scan, which is not necessarily the frame's last.
        scan->restart_interval = state->restart_interval;
        // B.2.4.3, and for the same reason: DAC may appear anywhere a table
        // segment may, which includes after the frame header this scan belongs
        // to. Taken here rather than at SOF, where a snapshot is always one
        // segment too early for a writer that puts its DAC before SOS - this
        // library's own does.
        scan->arith_cond = state->arith_cond;
        scan->comp_count = ns;
        for (uint8_t i = 0; i < ns; i++) {
          scan->comp_id[i] = payload_buf[1 + i * 2];
          scan->dc_tbl[i] = (payload_buf[2 + i * 2] >> 4) & 0x0Fu;
          scan->ac_tbl[i] = payload_buf[2 + i * 2] & 0x0Fu;
        }
        // A sequential or lossless frame codes each component once.  A scan
        // naming one already coded is a second copy of it, and nothing else
        // limits how many such scans a frame may hold: each one is a full
        // pass over the samples.
        if (!sos_progressive) {
          for (unsigned prev = 0; prev < *sos_num_scans; prev++) {
            for (uint8_t a = 0; a < sos_scans[prev].comp_count; a++) {
              for (uint8_t b = 0; b < ns; b++) {
                if (sos_scans[prev].comp_id[a] == scan->comp_id[b]) {
                  gimg_free(alloc, payload_buf);
                  jpeg_load_diag(diagnostics, seg_start, marker,
                      GIMG_ERR_FORMAT,
                      "a scan codes a component an earlier scan already "
                      "coded (T.81 A.2.3)");
                  gimg_jpeg_free_doc_state(codec, state);
                  return GIMG_ERR_FORMAT;
                }
              }
            }
          }
        }
        scan->ss = payload_buf[1 + ns * 2];
        scan->se = payload_buf[2 + ns * 2];
        {
          uint8_t ah_al =
              payload_buf[3 + ns * 2]; // T.81: Ah high nibble, Al low
          scan->ah = (ah_al >> 4) & 0x0Fu;
          scan->al = ah_al & 0x0Fu;
        }
        // Validate the scan header.  These four fields used to be read and
        // never checked, so a file could name a spectral band running backwards,
        // an AC scan covering several components, or a successive-approximation
        // step of any size, and the entropy decoder would be steered by it into
        // whatever that implied.
        {
          const char * why = NULL;
          // In a hierarchical sequence the scan belongs to the frame whose
          // header we last read, and it is that frame's coding process which
          // decides what these four fields mean (B.3.1).
          int progressive = cur_frame ? (cur_frame->is_progressive ? 1 : 0)
                                      : (state->is_progressive ? 1 : 0);
          int lossless = cur_frame ? (cur_frame->is_lossless ? 1 : 0)
                                   : (state->is_lossless ? 1 : 0);
          int differential = cur_frame ? (cur_frame->is_differential ? 1 : 0) : 0;
          // B.2.3: 0 <= Ss <= 63, Ss <= Se <= 63; Td and Ta select one of four
          // tables.  A lossless scan reads these three fields quite
          // differently (H.1): Ss is the predictor selection value, Se is zero,
          // and Al is the point transform - so the DCT reading of them does not
          // apply and would reject every such scan.
          if (!lossless && (scan->se > 63u || scan->ss > scan->se)) {
            why = "SOS spectral selection out of range (T.81 B.2.3)";
          }
          for (uint8_t i = 0; i < ns && !why; i++) {
            if (scan->dc_tbl[i] > 3u || scan->ac_tbl[i] > 3u) {
              why = "SOS names a Huffman table above 3 (T.81 B.2.3)";
            }
            // B.2.3: every Cs in the scan must be one of the frame's
            // components, and a component may appear only once.
            int found = 0;
            for (uint8_t c = 0; c < sos_sof->num_components; c++) {
              if (sos_sof->comp_id[c] == scan->comp_id[i]) {
                found = 1;
                break;
              }
            }
            if (!found) {
              why = "SOS names a component absent from the frame (T.81 B.2.3)";
            }
            for (uint8_t j = 0; j < i && !why; j++) {
              if (scan->comp_id[j] == scan->comp_id[i]) {
                why = "SOS names the same component twice (T.81 B.2.3)";
              }
            }
          }
          // T.81 A.2.2: an interleaved MCU holds Hi x Vi data units of each
          // of the scan's components and may hold at most ten.  This is a
          // property of the scan, not of the frame: a frame of five or more
          // components exceeds ten between them and is still legal, because
          // A.2.3 requires it to be written as several scans, each within the
          // limit.  It used to be checked against the whole frame at the frame
          // header, which refused every such frame outright.
          if (!why && ns > 1u) {
            unsigned data_units = 0;
            for (uint8_t i = 0; i < ns; i++) {
              for (uint8_t c = 0; c < sos_sof->num_components; c++) {
                if (sos_sof->comp_id[c] == scan->comp_id[i]) {
                  data_units += (unsigned)sos_sof->h_samp[c] *
                      (unsigned)sos_sof->v_samp[c];
                  break;
                }
              }
            }
            if (data_units > 10u) {
              why = "interleaved MCU holds more than ten data units "
                    "(T.81 A.2.2)";
            }
          }
          if (!why && progressive) {
            // G.1.2: a DC scan is Ss = Se = 0; an AC scan has Ss >= 1.
            if (scan->ss == 0u && scan->se != 0u) {
              why = "progressive DC scan must have Se = 0 (T.81 G.1.2)";
            }
            // G.1.2.2: "In a scan with Ss not equal to zero, Ns shall be one."
            else if (scan->ss != 0u && ns != 1u) {
              why = "progressive AC scan must name one component "
                    "(T.81 G.1.2.2)";
            }
            // G.1.1.1.2: successive approximation refines one bit per scan, so
            // a refinement scan has Ah = Al + 1; Ah = 0 is the first pass.
            else if (scan->ah != 0u && scan->ah != (uint8_t)(scan->al + 1u)) {
              why = "progressive refinement must have Ah = Al + 1 "
                    "(T.81 G.1.1.1.2)";
            }
            // G.1.1.1.2: Al is a point transform of the coefficients, bounded
            // by the coefficient range.
            else if (scan->al > 13u) {
              why = "progressive Al out of range (T.81 G.1.1.1.2)";
            }
          }
          else if (lossless && !why) {
            // T.81 H.1: Ss carries the predictor selection value, which is
            // 1..7 in a non-differential frame (0 selects "no prediction" and
            // is only meaningful in the differential frames of Annex J); Se is
            // zero; Ah is zero; and Al is the point transform, which cannot
            // discard every bit of a sample.
            // T.81 Table H.1 and J.1.3.2: selection value 0 is "no
            // prediction", "shall only be used for differential coding in the
            // hierarchical mode of operation", and is required there - "The
            // prediction selection parameter in the scan header shall be set
            // to zero."  So the permitted set is exactly one value or the
            // other, depending on which kind of frame this is.
            if (differential ? (scan->ss != 0u)
                             : (scan->ss < 1u || scan->ss > 7u)) {
              why = differential
                  ? "differential lossless scan must have Ss=0 (T.81 J.1.3.2)"
                  : "lossless predictor selection out of range (T.81 H.1)";
            }
            else if (scan->se != 0u) {
              why = "lossless scan must have Se=0 (T.81 B.2.3)";
            }
            else if (scan->ah != 0u) {
              why = "lossless scan must have Ah=0 (T.81 B.2.3)";
            }
            else if (scan->al >= sos_sof->precision) {
              why = "lossless point transform discards the whole sample "
                    "(T.81 H.1)";
            }
          }
          else if (!why) {
            // B.2.3: in a sequential frame the scan covers the whole block and
            // there is no successive approximation.
            if (scan->ss != 0u || scan->se != 63u || scan->ah != 0u ||
                scan->al != 0u) {
              why = "sequential scan must have Ss=0 Se=63 Ah=0 Al=0 "
                    "(T.81 B.2.3)";
            }
          }
          if (!why && progressive) {
            // T.81 G.1.1.1.2 and G.1.2: a coefficient is sent once for the
            // first time (Ah = 0) and thereafter refined one bit per scan, each
            // refinement's Ah being the Al of the scan before it.  So a scan is
            // legal only against what the earlier scans of the same component
            // already sent.  A scan that repeats a band at the same Al, sends
            // overlapping bands, or refines before the first scan of the band
            // does no new work and is a full pass over the frame for nothing.
            for (uint8_t i = 0; i < ns && !why; i++) {
              int sent[64];
              for (int k = 0; k < 64; k++) {
                sent[k] = -1;
              }
              for (unsigned prev = 0; prev < *sos_num_scans; prev++) {
                const gimg_jpeg_scan_t * ps = &sos_scans[prev];
                int named = 0;
                for (uint8_t a = 0; a < ps->comp_count; a++) {
                  if (ps->comp_id[a] == scan->comp_id[i]) {
                    named = 1;
                  }
                }
                if (!named) {
                  continue;
                }
                for (unsigned k = ps->ss; k <= ps->se && k < 64u; k++) {
                  sent[k] = (int)ps->al;
                }
              }
              for (unsigned k = scan->ss; k <= scan->se && k < 64u; k++) {
                if (scan->ah == 0u) {
                  if (sent[k] != -1) {
                    why = "progressive scan sends a coefficient an earlier "
                          "scan already sent (T.81 G.1.1.1.2)";
                    break;
                  }
                }
                else if (sent[k] != (int)scan->ah) {
                  why = "progressive refinement does not follow a scan "
                        "that left that bit (T.81 G.1.1.1.2)";
                  break;
                }
              }
            }
          }
          if (why) {
            gimg_free(alloc, payload_buf);
            jpeg_load_diag(
                diagnostics, seg_start, marker, GIMG_ERR_FORMAT, why);
            gimg_jpeg_free_doc_state(codec, state);
            return GIMG_ERR_FORMAT;
          }
        }
        // T.81 B.2.4: a DHT segment defines the Huffman table for its (Tc, Th) and
        // replaces any previous definition of that pair.  The tables a scan uses are
        // therefore simply the ones most recently defined when its SOS is read - so
        // snapshot the current state and nothing more.
        //
        // What stood here instead searched for "the first DHT after the previous
        // scan's data", with four layers of fallback, and carried the note: '"first"
        // matches this fixture; "last" to match libjpeg caused scan 5 to diverge -
        // root cause TBD'.  The root cause was one layer down: the parser sorted AC
        // tables into "initial" and "refinement" by symbol count, so a refinement
        // table that happened not to have 17 or 18 symbols landed in the wrong slot
        // and the search had to be bent to compensate.  T.81 has one kind of AC
        // table; see jpeg_parse.c.
        bool snapshot_failed = false;
        for (int ti = 0; ti < 4; ti++) {
          if (state->huff_dc[ti] && state->huff_dc_len[ti] > 0) {
            scan->huff_dc[ti] =
                (unsigned char *)gimg_malloc(alloc, state->huff_dc_len[ti]);
            if (scan->huff_dc[ti]) {
              memcpy(scan->huff_dc[ti], state->huff_dc[ti], state->huff_dc_len[ti]);
              scan->huff_dc_len[ti] = state->huff_dc_len[ti];
            }
            else {
              snapshot_failed = true;
            }
          }
          if (state->huff_ac[ti] && state->huff_ac_len[ti] > 0) {
            scan->huff_ac[ti] =
                (unsigned char *)gimg_malloc(alloc, state->huff_ac_len[ti]);
            if (scan->huff_ac[ti]) {
              memcpy(scan->huff_ac[ti], state->huff_ac[ti], state->huff_ac_len[ti]);
              scan->huff_ac_len[ti] = state->huff_ac_len[ti];
            }
            else {
              snapshot_failed = true;
            }
          }
        }
        if (snapshot_failed) {
          // Without its own copy the scan would fall back to whichever table
          // of that number came last in the file, and decode with it.  Counted
          // first so that what was copied is freed with the rest.
          (*sos_num_scans)++;
          gimg_free(alloc, payload_buf);
          jpeg_load_diag(diagnostics, seg_start, marker, GIMG_ERR_OOM,
              "out of memory copying the tables in force for a scan");
          gimg_jpeg_free_doc_state(codec, state);
          return GIMG_ERR_OOM;
        }
        (*sos_num_scans)++;
        // Entropy bytes read below belong to this scan wherever it lives.
        state->cur_scan = scan;
        scan->file_index = state->sos_count;
        {
          size_t pos = gimg_stream_tell(stream);
          scan->file_offset = (pos != (size_t)-1) ? pos : 0u;
        }
        // The quantization table of each component the scan carries, in force
        // now (B.2.2).  A lossless frame has none.
        if (!(cur_frame ? cur_frame->is_lossless : state->is_lossless)) {
          r = jpeg_bind_quant(state, sos_sof, scan, scan->file_index,
              scan->file_offset,
              cur_frame ? &cur_frame->comp_quant : &state->comp_quant);
          if (r != GIMG_OK) {
            gimg_free(alloc, payload_buf);
            jpeg_load_diag(diagnostics, seg_start, marker, r,
                "out of memory keeping a scan's quantization tables");
            gimg_jpeg_free_doc_state(codec, state);
            return r;
          }
        }
        state->inter_scan_dht_index_set = 0;  // Next scan data end will set index.
      }
      gimg_free(alloc, payload_buf);
      payload_buf = NULL;
      state->sos_count++;
      // Read scan data until next marker (0xFF followed by non-0x00).
      for (;;) {
        unsigned char b;
        size_t n = 0;
        r = gimg_stream_read(stream, &b, 1, &n);
        if (r != GIMG_OK || n == 0) {
          jpeg_note_scan_end(state, stream, 0u);
          break;
        }
        if (b != 0xFF) {
          r = jpeg_append_scan_data(state, &b, 1);
          if (r != GIMG_OK) {
            gimg_jpeg_free_doc_state(codec, state);
            return r;
          }
          continue;
        }
        r = gimg_stream_peek(stream, &b, 1, &n);
        if (r != GIMG_OK || n == 0) {
          r = jpeg_append_scan_data(state, (const unsigned char *)"\xFF", 1);
          if (r != GIMG_OK) {
            gimg_jpeg_free_doc_state(codec, state);
            return r;
          }
          jpeg_note_scan_end(state, stream, 0u);
          break;
        }
        // T.81 B.1.1.2: a marker may be preceded by any number of fill bytes,
        // each 0xFF.  Inside entropy-coded data a 0xFF is always followed by
        // the 0x00 of byte stuffing (B.2.2), so 0xFF 0xFF is padding ahead of
        // the marker that follows and never data - drop it rather than append
        // it, or the entropy decoder gains eight bits that were never coded.
        {
          int fill_ran_out = 0;
          while (b == 0xFF) {
            unsigned char fill = 0;
            r = jpeg_consume_peeked(stream, &fill);
            if (r != GIMG_OK) {
              gimg_jpeg_free_doc_state(codec, state);
              return r;
            }
            r = gimg_stream_peek(stream, &b, 1, &n);
            if (r != GIMG_OK || n == 0) {
              fill_ran_out = 1;
              break;
            }
          }
          if (fill_ran_out) {
            r = jpeg_append_scan_data(state, (const unsigned char *)"\xFF", 1);
            if (r != GIMG_OK) {
              gimg_jpeg_free_doc_state(codec, state);
              return r;
            }
            jpeg_note_scan_end(state, stream, 0u);
            break;
          }
        }
        if (b == 0x00) {
          // T.81 B.2.2: 0x00 after 0xFF is stuffing; include both in scan data
          // so the entropy decoder can skip the 0x00 when it advances past 0xFF.
          r = jpeg_consume_peeked(stream, &b);
          if (r != GIMG_OK) {
            gimg_jpeg_free_doc_state(codec, state);
            return r;
          }
          r = jpeg_append_scan_data(
              state, (const unsigned char *)"\xFF\x00", 2);
          if (r != GIMG_OK) {
            gimg_jpeg_free_doc_state(codec, state);
            return r;
          }
          continue;
        }
        if (b >= 0xD0 && b <= 0xD7) {
          // RST0..RST7: part of scan data (2-byte marker); append both bytes
          // so entropy decoder can skip them; continue same scan.
          r = jpeg_consume_peeked(stream, &b);
          if (r != GIMG_OK) {
            gimg_jpeg_free_doc_state(codec, state);
            return r;
          }
          r = jpeg_append_scan_data(state, (const unsigned char *)"\xFF", 1);
          if (r != GIMG_OK) {
            gimg_jpeg_free_doc_state(codec, state);
            return r;
          }
          r = jpeg_append_scan_data(state, &b, 1);
          if (r != GIMG_OK) {
            gimg_jpeg_free_doc_state(codec, state);
            return r;
          }
          continue;
        }
        // The marker begins at the 0xFF just read: one byte back.
        jpeg_note_scan_end(state, stream, 1u);
        // Consume the marker byte.
        r = jpeg_consume_peeked(stream, &b);
        if (r != GIMG_OK) {
          gimg_jpeg_free_doc_state(codec, state);
          return r;
        }
        // End of this scan's entropy data only at next SOS or EOI (T.81 B.2.4:
        // marker segments such as DHT may appear between scans; 0xFF before
        // them is the start of the marker, not entropy — do not append it).
        // A frame header, a DHP or an EXP ends the scan just as firmly as the
        // next SOS does, and none of the three is a table-specification
        // segment that this loop may quietly apply and read past.  Before
        // hierarchical mode was understood they were read and discarded here,
        // which is how the EXP that expands a reference component - and the
        // frame header it belongs to - went missing from a pyramid.
        if (b == GIMG_JPEG_MARKER_SOS || b == GIMG_JPEG_MARKER_EOI ||
            b == GIMG_JPEG_MARKER_DHP || b == GIMG_JPEG_MARKER_EXP ||
            jpeg_marker_is_sof(b)) {
          // T.81 B.2.4: 0xFF that starts the next marker is not scan entropy.
          // Do not overwrite last_scan_data_end_dht_index here; it was set when
          // we first exited this scan's data (before any inter-scan DHT).
          pending_marker = b;
          have_pending_marker = true;
          break;
        }
        if (gimg_jpeg_marker_has_no_length(b)) {
          // SOI or other no-length marker; hand off to main loop.
          pending_marker = b;
          have_pending_marker = true;
          break;
        }
        // Only the four segments that change how the scan just read - or the
        // scans after it - are decoded are applied here.  Every other one
        // (DQT, APPn, COM, ...) is the main loop's, which handles each kind
        // once; this branch used to read it and throw it away, so the first
        // DQT, APP or COM after a scan's data never took effect.
        if (b != GIMG_JPEG_MARKER_DHT && b != GIMG_JPEG_MARKER_DNL &&
            b != GIMG_JPEG_MARKER_DRI && b != GIMG_JPEG_MARKER_DAC) {
          pending_marker = b;
          have_pending_marker = true;
          break;
        }
        // Per T.81 B.2.2 / B.2.4 the 0xFF we just read starts the next marker
        // (e.g. DHT); it is not entropy. Do not append it to the current scan —
        // that would add 8 bits and decode an extra coefficient from the next
        // scan, producing wrong non-zeros and breaking later AC refinement.
        // Read and process the segment (e.g. apply DHT) so following scans use
        // updated tables. Set last_scan_data_end_dht_index only the first time
        // we exit this scan's data, so "first DHT after previous scan" is correct.
        if (!state->inter_scan_dht_index_set) {
          state->last_scan_data_end_dht_index = state->num_dht_entries;
          state->inter_scan_dht_index_set = 1;
        }
        {
          unsigned char len_buf[2];
          r = gimg_stream_read_exact(stream, len_buf, 2);
          if (r != GIMG_OK) {
            jpeg_load_diag(diagnostics, seg_start, b, r,
                "the file ends inside a marker segment's length field");
            gimg_jpeg_free_doc_state(codec, state);
            return r;
          }
          uint16_t seg_len = (uint16_t)((len_buf[0] << 8) | len_buf[1]);
          if (seg_len < 2) {
            // The length counts its own two bytes, so this is not a segment.
            // It used to be handed back to the main loop as a pending
            // marker, which then read a second length out of what followed.
            jpeg_load_diag(diagnostics, seg_start, b, GIMG_ERR_FORMAT,
                "invalid segment length");
            gimg_jpeg_free_doc_state(codec, state);
            return GIMG_ERR_FORMAT;
          }
          size_t payload_size = (size_t)(seg_len - 2);
          if (b == GIMG_JPEG_MARKER_DHT && payload_size > 0) {
            unsigned char * dht_buf =
                (unsigned char *)gimg_malloc(alloc, payload_size);
            if (!dht_buf) {
              gimg_jpeg_free_doc_state(codec, state);
              return GIMG_ERR_OOM;
            }
            r = gimg_stream_read_exact(stream, dht_buf, payload_size);
            if (r != GIMG_OK) {
              jpeg_load_diag(diagnostics, seg_start, b, r,
                  "the file ends inside a DHT segment");
              gimg_free(alloc, dht_buf);
              gimg_jpeg_free_doc_state(codec, state);
              return r;
            }
            r = jpeg_apply_dht_payload(state, dht_buf, payload_size, alloc);
            if (r == GIMG_OK) {
              r = jpeg_record_dht_payload(state, dht_buf, payload_size, alloc);
            }
            if (r != GIMG_OK) {
              gimg_free(alloc, dht_buf);
              gimg_jpeg_free_doc_state(codec, state);
              return r;
            }
            {
              const unsigned char * dp = dht_buf;
              size_t dremain = payload_size;
              while (dremain >= GIMG_JPEG_DHT_HEADER_LEN) {
                uint8_t tc_th = dp[0];
                uint8_t th = tc_th & 0x0Fu;
                uint8_t tc = (tc_th >> 4) & 1;
                size_t num_syms = 0;
                for (int i = 1; i <= (int)GIMG_JPEG_DHT_BIT_COUNTS; i++) {
                  num_syms += dp[i];
                }
                if (th >= 4 || dremain < GIMG_JPEG_DHT_HEADER_LEN + num_syms) {
                  break;
                }
                if (tc && num_syms != 17) {
                  state->ac_from_inter_scan_dht[th] = 1;
                }
                dp += GIMG_JPEG_DHT_HEADER_LEN + num_syms;
                dremain -= GIMG_JPEG_DHT_HEADER_LEN + num_syms;
              }
            }
            gimg_free(alloc, dht_buf);
            // T.81 B.2.4: DHT defines conditioning for the *following*
            // entropy-coded segments. This DHT appeared after the current
            // scan's data, so it applies to the next scan. Do not copy state
            // into the current scan; that would wrongly use this table for
            // the scan we just finished (e.g. first AC-initial would get the
            // next scan's table and desync).
          }
          else if (b == GIMG_JPEG_MARKER_DNL) {
            // T.81 B.2.5: DNL follows the first scan, so this is where a legal
            // one appears.  Reading it here rather than discarding it is what
            // makes the height check above reachable at all.
            unsigned char dnl_buf[2];
            if (payload_size != 2) {
              jpeg_load_diag(diagnostics, seg_start, b, GIMG_ERR_FORMAT,
                  "DNL payload must be 2 bytes");
              gimg_jpeg_free_doc_state(codec, state);
              return GIMG_ERR_FORMAT;
            }
            r = gimg_stream_read_exact(stream, dnl_buf, 2);
            if (r != GIMG_OK) {
              gimg_jpeg_free_doc_state(codec, state);
              return r;
            }
            const char * why = NULL;
            r = jpeg_apply_dnl(state, dnl_buf, 2, &why);
            if (r != GIMG_OK) {
              jpeg_load_diag(diagnostics, seg_start, b, r, why);
              gimg_jpeg_free_doc_state(codec, state);
              return r;
            }
          }
          else if (b == GIMG_JPEG_MARKER_DRI || b == GIMG_JPEG_MARKER_DAC) {
            // B.2.4.3 and B.2.4.4: both of these may appear between scans and
            // change what the next scan uses, and both were being discarded
            // here.  libjpeg writes a different DRI before nearly every scan of
            // a subsampled progressive image - an interleaved scan and a
            // single-component scan do not have the same number of MCUs in a
            // row - so keeping the frame's first value made every such file
            // decode against the wrong restart positions.
            if (payload_size > 0) {
              unsigned char * seg =
                  (unsigned char *)gimg_malloc(alloc, payload_size);
              if (!seg) {
                gimg_jpeg_free_doc_state(codec, state);
                return GIMG_ERR_OOM;
              }
              r = gimg_stream_read_exact(stream, seg, payload_size);
              if (r != GIMG_OK) {
                jpeg_load_diag(diagnostics, seg_start, b, r,
                    "the file ends inside the segment it declared");
                gimg_free(alloc, seg);
                gimg_jpeg_free_doc_state(codec, state);
                return r;
              }
              const char * why = NULL;
              r = (b == GIMG_JPEG_MARKER_DRI)
                  ? gimg_jpeg_apply_dri(state, seg, payload_size, &why)
                  : gimg_jpeg_apply_dac(state, seg, payload_size, &why);
              gimg_free(alloc, seg);
              if (r != GIMG_OK) {
                jpeg_load_diag(diagnostics, seg_start, b, r, why);
                gimg_jpeg_free_doc_state(codec, state);
                return r;
              }
            }
          }
          else {
            for (size_t k = 0; k < payload_size; k++) {
              unsigned char discard;
              size_t nr = 0;
              r = gimg_stream_read(stream, &discard, 1, &nr);
              if (r != GIMG_OK || nr == 0) {
                jpeg_load_diag(diagnostics, seg_start, b,
                    (r != GIMG_OK) ? r : GIMG_ERR_FORMAT,
                    "the file ends inside a segment it declared the length "
                    "of");
                gimg_jpeg_free_doc_state(codec, state);
                return (r != GIMG_OK) ? r : GIMG_ERR_FORMAT;
              }
            }
          }
        }
        // Break so the main loop reads the next marker (e.g. SOS). Do not
        // continue reading bytes into this scan — the next byte is the
        // start of the next scan's data.
        break;
      }
      break;
    }
    case GIMG_JPEG_MARKER_APP0: {
      if (payload_size >= 14 && payload_buf &&
          memcmp(payload_buf, "JFIF\0", 5) == 0) {
        const size_t at = seg_start ? seg_start + 4u : 0u;
        // JFIF 1.02 puts its APP0 "right after the SOI marker"; Exif 2.3
        // allows an APPn after its APP1, so behind other APP segments it is
        // read without a word (every reader reads both orders). Behind a
        // segment that is not an APPn it is misplaced: djpeg, ExifTool,
        // Pillow and ImageMagick all still read it before the first scan.
        // After a scan they part: djpeg and ExifTool read it, Pillow and
        // ImageMagick do not (jpeg_app_after_scan).
        if (after_scan && app_after_scan == GIMG_JPEG_APP_AFTER_SCAN_IGNORE) {
          jpeg_load_warn(diagnostics, seg_start, marker,
              "a JFIF APP0 after a scan, where JFIF does not allow one, was "
              "left out (jpeg_app_after_scan)");
          gimg_free(alloc, payload_buf);
          payload_buf = NULL;
          break;
        }
        if (after_non_app) {
          jpeg_load_warn(diagnostics, seg_start, marker,
              "a JFIF APP0 after a segment that is not an APP segment, where "
              "JFIF 1.02 puts it directly after SOI; it was read there");
        }
        jfif_chain = true;
        jfif_chain_version =
            ((unsigned)payload_buf[5] << 8) | (unsigned)payload_buf[6];
        if (!state->app0_jfif) {
          state->app0_jfif = payload_buf;
          state->app0_jfif_len = payload_size;
          state->app0_jfif_offset = at;
        }
        else {
          // A file has one JFIF APP0. Both are kept, the document's first
          // among the raw blocks. No specification says which a reader
          // takes, and the readers that choose (djpeg, Pillow, ImageMagick)
          // all take the last, so the last is the document's by default;
          // jpeg_duplicate_jfif offers the first.
          jpeg_load_warn(diagnostics, seg_start, marker,
              dup_jfif == GIMG_JPEG_DUPLICATE_JFIF_LAST
                  ? "a second JFIF APP0, where JFIF has one; the last is the "
                    "document's, and each earlier one is kept beside it"
                  : "a second JFIF APP0, where JFIF has one; the first is the "
                    "document's, and this one is kept beside it");
          if (dup_jfif == GIMG_JPEG_DUPLICATE_JFIF_LAST) {
            r = jpeg_app_segment_push(alloc, &state->app0_jfif_more,
                &state->app0_jfif_more_count, state->app0_jfif,
                state->app0_jfif_len, state->app0_jfif_offset);
            state->app0_jfif = payload_buf;
            state->app0_jfif_len = payload_size;
            state->app0_jfif_offset = at;
          }
          else {
            r = jpeg_app_segment_push(alloc, &state->app0_jfif_more,
                &state->app0_jfif_more_count, payload_buf, payload_size, at);
          }
          if (r != GIMG_OK) {
            // The push freed what it was handed; the state holds the other.
            payload_buf = NULL;
            gimg_jpeg_free_doc_state(codec, state);
            return r;
          }
        }
        payload_buf = NULL;
      }
      else if (payload_size >= 6 && payload_buf &&
          memcmp(payload_buf, "JFXX\0", 5) == 0) {
        // JFIF 1.02 allows several JFXX segments, each with a thumbnail of
        // its own; every one is kept, in file order. Until 2026-11-30 a later
        // one replaced the one before it, so a file of two lost the first.
        //
        // They "must immediately follow the JFIF APP0 marker", and only "for
        // JFIF version 1.02 and above": one anywhere else, or behind an
        // older JFIF, is damage. Every reader that reads JFXX (djpeg,
        // ExifTool) reads it wherever it stands, and so does this.
        if (!behind_jfif) {
          jpeg_load_warn(diagnostics, seg_start, marker,
              state->app0_jfif || state->app0_jfif_more_count > 0u
                  ? "a JFXX APP0 that does not directly follow the JFIF APP0 "
                    "(or a JFXX behind it), where JFIF 1.02 puts it; it was "
                    "read there"
                  : "a JFXX APP0 with no JFIF APP0 before it, where JFIF 1.02 "
                    "puts it directly behind one; it was read anyway");
        }
        else if (behind_jfif_version < 0x0102u) {
          jpeg_load_warn(diagnostics, seg_start, marker,
              "a JFXX APP0 behind a JFIF APP0 older than version 1.02, which "
              "is the version that defines JFXX; it was read anyway");
        }
        // A JFXX keeps the run open: the next may stand behind it.
        jfif_chain = behind_jfif;
        jfif_chain_version = behind_jfif_version;
        r = jpeg_app_segment_push(alloc, &state->app0_jfxx,
            &state->app0_jfxx_count, payload_buf, payload_size,
            seg_start ? seg_start + 4u : 0u);
        payload_buf = NULL;
        if (r != GIMG_OK) {
          gimg_jpeg_free_doc_state(codec, state);
          return r;
        }
      }
      if (payload_buf) {
        r = jpeg_append_unknown_app(state, GIMG_JPEG_MARKER_APP0, payload_buf,
            payload_size, alloc, diagnostics, seg_start);
        gimg_free(alloc, payload_buf);
        payload_buf = NULL;
        if (r != GIMG_OK) {
          gimg_jpeg_free_doc_state(codec, state);
          return r;
        }
      }
      break;
    }
    case GIMG_JPEG_MARKER_APP1: {
      if (payload_size >= 6 && payload_buf &&
          memcmp(payload_buf, "Exif\0\0", 6) == 0) {
        const size_t at = seg_start ? seg_start + 4u : 0u;
        // Exif 2.3 (4.5.4) puts its APP1 directly after SOI; behind another
        // APPn (a JFIF APP0) every reader reads it without a word, and so
        // does this. Behind a segment that is not an APPn it is misplaced:
        // ExifTool, Pillow and ImageMagick still read it before the first
        // scan. After a scan ExifTool and ImageMagick read it and Pillow does
        // not (jpeg_app_after_scan).
        if (after_scan && app_after_scan == GIMG_JPEG_APP_AFTER_SCAN_IGNORE) {
          jpeg_load_warn(diagnostics, seg_start, marker,
              "an Exif APP1 after a scan, where Exif does not allow one, was "
              "left out (jpeg_app_after_scan)");
          gimg_free(alloc, payload_buf);
          payload_buf = NULL;
          break;
        }
        if (after_non_app) {
          jpeg_load_warn(diagnostics, seg_start, marker,
              "an Exif APP1 after a segment that is not an APP segment, where "
              "Exif 2.3 puts it directly after SOI; it was read there");
        }
        if (!state->app1_exif) {
          state->app1_exif = payload_buf;
          state->app1_exif_len = payload_size;
          state->app1_exif_offset = at;
        }
        else {
          // A file has one Exif APP1. The first is the document's - what
          // Pillow and ImageMagick read; ExifTool lists both and warns -
          // and this one is kept as a raw block behind it. Until 2026-11-30
          // the later one replaced the earlier without a word.
          jpeg_load_warn(diagnostics, seg_start, marker,
              "a second Exif APP1, where Exif has one; the first is the "
              "document's, and this one is kept beside it");
          r = jpeg_app_segment_push(alloc, &state->app1_exif_more,
              &state->app1_exif_more_count, payload_buf, payload_size, at);
          if (r != GIMG_OK) {
            payload_buf = NULL;
            gimg_jpeg_free_doc_state(codec, state);
            return r;
          }
        }
        payload_buf = NULL;
      }
      else if (payload_size >= 29 && payload_buf &&
          memcmp(payload_buf, "http://ns.adobe.com/xap/1.0/\0", 29) == 0) {
        if (state->app1_xmp) {
          gimg_free(alloc, state->app1_xmp);
        }
        state->app1_xmp = payload_buf;
        state->app1_xmp_len = payload_size;
        state->app1_xmp_offset = seg_start ? seg_start + 4u : 0u;
        payload_buf = NULL;
      }
      if (payload_buf) {
        r = jpeg_append_unknown_app(state, GIMG_JPEG_MARKER_APP1, payload_buf,
            payload_size, alloc, diagnostics, seg_start);
        gimg_free(alloc, payload_buf);
        payload_buf = NULL;
        if (r != GIMG_OK) {
          gimg_jpeg_free_doc_state(codec, state);
          return r;
        }
      }
      break;
    }
    case GIMG_JPEG_MARKER_APP2: {
      if (payload_size >= 14 && payload_buf &&
          memcmp(payload_buf, "ICC_PROFILE\0", 12) == 0) {
        unsigned chunk_index = (unsigned)payload_buf[12];
        unsigned total_chunks = (unsigned)payload_buf[13];
        // The chunk count and index are single bytes, so the comparison
        // against GIMG_JPEG_MAX_ICC_CHUNKS - which is 255 - cannot fail as
        // this stands, and a coverage report is right to call that clause
        // unreached.  It stays because it is what ties this check to the size
        // of app2_icc_chunk_payload: widen either the field or the array and
        // the other has to move with it, and the clause is where that is
        // written down.  The other three do fire.
        if (total_chunks == 0 || total_chunks > GIMG_JPEG_MAX_ICC_CHUNKS ||
            chunk_index < 1 || chunk_index > total_chunks) {
          jpeg_load_diag(diagnostics, seg_start, marker, GIMG_ERR_FORMAT,
              "APP2 ICC_PROFILE invalid chunk index/total");
          gimg_free(alloc, payload_buf);
          gimg_jpeg_free_doc_state(codec, state);
          return GIMG_ERR_FORMAT;
        }
        if (total_chunks == 1) {
          // Single-segment: keep full payload for round-trip; decode uses +14.
          // Capped here as well as in the multi-segment branch below, because
          // a profile that arrives whole is the common case and skipping it
          // would leave the cap reachable only by a file that split one.
          const gimg_metadata_verdict_t v =
              gimg_metadata_verdict(limits, payload_size);
          if (v == GIMG_METADATA_REFUSED) {
            jpeg_load_diag(diagnostics, seg_start, marker, GIMG_ERR_LIMIT,
                "the ICC profile exceeds max_metadata_size");
            gimg_free(alloc, payload_buf);
            gimg_jpeg_free_doc_state(codec, state);
            return GIMG_ERR_LIMIT;
          }
          if (v == GIMG_METADATA_KEEP) {
            if (state->app2_icc) {
              gimg_free(alloc, state->app2_icc);
            }
            state->app2_icc = payload_buf;
            state->app2_icc_len = payload_size;
            state->app2_icc_offset = seg_start;
            state->app2_icc_num_chunks = 0;
            payload_buf = NULL;
          }
          // Implausible: dropped, and the image comes back untagged.
        }
        else {
          // Multi-segment: accumulate chunks by index.
          if (state->app2_icc_total_chunks == 0) {
            state->app2_icc_total_chunks = total_chunks;
          }
          else if (state->app2_icc_total_chunks != total_chunks) {
            jpeg_load_diag(diagnostics, seg_start, marker, GIMG_ERR_FORMAT,
                "APP2 ICC_PROFILE total chunks mismatch");
            gimg_free(alloc, payload_buf);
            gimg_jpeg_free_doc_state(codec, state);
            return GIMG_ERR_FORMAT;
          }
          if (state->app2_icc_chunk_payload[chunk_index - 1] != NULL) {
            jpeg_load_diag(diagnostics, seg_start, marker, GIMG_ERR_FORMAT,
                "APP2 ICC_PROFILE duplicate chunk index");
            gimg_free(alloc, payload_buf);
            gimg_jpeg_free_doc_state(codec, state);
            return GIMG_ERR_FORMAT;
          }
          state->app2_icc_chunk_payload[chunk_index - 1] = payload_buf;
          state->app2_icc_chunk_len[chunk_index - 1] = payload_size;
          payload_buf = NULL;
          state->app2_icc_chunks_received++;
          if (state->app2_icc_chunks_received == total_chunks) {
            // Assemble: total profile size = sum of (chunk_len - 14).
            size_t total_profile = 0;
            for (unsigned i = 0; i < total_chunks; i++) {
              size_t data_len = state->app2_icc_chunk_len[i] -
                  (state->app2_icc_chunk_len[i] >= 14u ? 14u : 0u);
              if (total_profile + data_len < total_profile ||
                  total_profile + data_len > GIMG_JPEG_MAX_ICC_PROFILE_SIZE) {
                jpeg_load_diag(diagnostics, seg_start, marker, GIMG_ERR_LIMIT,
                    "APP2 ICC_PROFILE assembled size over limit");
                gimg_jpeg_free_doc_state(codec, state);
                return GIMG_ERR_LIMIT;
              }
              total_profile += data_len;
            }
            // The assembled profile is the sum of up to 255 APP2 chunks, so
            // the per-segment cap bounds each part and not the whole.
            {
              const gimg_metadata_verdict_t v =
                  gimg_metadata_verdict(limits, total_profile);
              if (v != GIMG_METADATA_KEEP) {
                if (v == GIMG_METADATA_REFUSED) {
                  jpeg_load_diag(diagnostics, seg_start, marker, GIMG_ERR_LIMIT,
                      "the assembled ICC profile exceeds max_metadata_size");
                  gimg_jpeg_free_doc_state(codec, state);
                  return GIMG_ERR_LIMIT;
                }
                // Implausible rather than refused: the image is handed back
                // untagged, which is what every other codec does here.
                total_profile = 0;
                total_chunks = 0;
              }
            }
            unsigned char * assembled =
                (unsigned char *)gimg_malloc(alloc, total_profile);
            if (!assembled && total_profile > 0) {
              jpeg_load_diag(diagnostics, seg_start, marker, GIMG_ERR_OOM,
                  "APP2 ICC_PROFILE assemble OOM");
              gimg_jpeg_free_doc_state(codec, state);
              return GIMG_ERR_OOM;
            }
            size_t off = 0;
            for (unsigned i = 0; i < total_chunks; i++) {
              size_t data_len = state->app2_icc_chunk_len[i] >= 14u
                  ? state->app2_icc_chunk_len[i] - 14u
                  : 0u;
              if (data_len > 0) {
                memcpy(assembled + off, state->app2_icc_chunk_payload[i] + 14,
                    data_len);
                off += data_len;
              }
            }
            // The single-segment form may already have stored a profile.
            gimg_free(alloc, state->app2_icc);
            state->app2_icc = assembled;
            state->app2_icc_len = total_profile;
            state->app2_icc_offset = seg_start;
            state->app2_icc_num_chunks = total_chunks;
          }
        }
      }
      if (payload_buf) {
        r = jpeg_append_unknown_app(state, GIMG_JPEG_MARKER_APP2, payload_buf,
            payload_size, alloc, diagnostics, seg_start);
        gimg_free(alloc, payload_buf);
        payload_buf = NULL;
        if (r != GIMG_OK) {
          gimg_jpeg_free_doc_state(codec, state);
          return r;
        }
      }
      break;
    }
    case GIMG_JPEG_MARKER_APP13: {
      // APP13 (0xED): Photoshop 3.0 / IPTC; store raw when "Photoshop 3.0\0".
      if (payload_size >= 14 && payload_buf &&
          memcmp(payload_buf, "Photoshop 3.0\0", 14) == 0) {
        if (state->app13) {
          gimg_free(alloc, state->app13);
        }
        state->app13 = payload_buf;
        state->app13_len = payload_size;
        payload_buf = NULL;
      }
      if (payload_buf) {
        r = jpeg_append_unknown_app(state, GIMG_JPEG_MARKER_APP13, payload_buf,
            payload_size, alloc, diagnostics, seg_start);
        gimg_free(alloc, payload_buf);
        payload_buf = NULL;
        if (r != GIMG_OK) {
          gimg_jpeg_free_doc_state(codec, state);
          return r;
        }
      }
      break;
    }
    case GIMG_JPEG_MARKER_APP14: {
      // APP14 (0xEE): Adobe; transform at byte 11 (0=unknown, 1=YCbCr, 2=YCCK).
      if (payload_size >= 12 && payload_buf &&
          memcmp(payload_buf, "Adobe\0", 6) == 0) {
        if (state->app14) {
          gimg_free(alloc, state->app14);
        }
        state->app14 = payload_buf;
        state->app14_len = payload_size;
        state->adobe_transform = payload_buf[11];
        payload_buf = NULL;
      }
      if (payload_buf) {
        r = jpeg_append_unknown_app(state, GIMG_JPEG_MARKER_APP14, payload_buf,
            payload_size, alloc, diagnostics, seg_start);
        gimg_free(alloc, payload_buf);
        payload_buf = NULL;
        if (r != GIMG_OK) {
          gimg_jpeg_free_doc_state(codec, state);
          return r;
        }
      }
      break;
    }
    case 0xE3:
    case 0xE4:
    case 0xE5:
    case 0xE6:
    case 0xE7:
    case 0xE8:
    case 0xE9:
    case 0xEA:
    case 0xEB:
    case 0xEC:
    case 0xEF: {
      // APP3..APP15 (excluding APP13/APP14 when recognized): store for
      // round-trip.
      r = jpeg_append_unknown_app(state, marker, payload_buf, payload_size,
          alloc, diagnostics, seg_start);
      gimg_free(alloc, payload_buf);
      payload_buf = NULL;
      if (r != GIMG_OK) {
        gimg_jpeg_free_doc_state(codec, state);
        return r;
      }
      break;
    }
    case GIMG_JPEG_MARKER_COM: {
      // COM: length (2) + comment payload (any bytes). Append to com_combined
      // as (2-byte BE length + payload) for round-trip and multiple COM.
      if (payload_size > 65535u) {
        if (payload_buf)
          gimg_free(alloc, payload_buf);
        break;
      }
      size_t need = state->com_combined_size + 2 + payload_size;
      // Each COM is bounded above at 65535 and the *sum* was bounded by
      // nothing, so a file of many comment segments grew this without limit.
      // A per-segment cap cannot see an accumulated total; this is the cap
      // that can.
      {
        const gimg_metadata_verdict_t v = gimg_metadata_verdict(limits, need);
        if (v == GIMG_METADATA_REFUSED) {
          if (payload_buf)
            gimg_free(alloc, payload_buf);
          jpeg_load_diag(diagnostics, 0u, 0xFEu, GIMG_ERR_LIMIT,
              "the comment segments together exceed max_metadata_size");
          gimg_jpeg_free_doc_state(codec, state);
          return GIMG_ERR_LIMIT;
        }
        if (v == GIMG_METADATA_IMPLAUSIBLE) {
          // The picture is not wrong, so the rest of the comments are dropped
          // rather than the file refused.
          if (payload_buf)
            gimg_free(alloc, payload_buf);
          break;
        }
      }
      unsigned char * new_buf =
          (unsigned char *)gimg_realloc(alloc, state->com_combined, need);
      if (!new_buf && need > 0) {
        if (payload_buf)
          gimg_free(alloc, payload_buf);
        jpeg_load_diag(
            diagnostics, seg_start, marker, GIMG_ERR_OOM, "COM append OOM");
        gimg_jpeg_free_doc_state(codec, state);
        return GIMG_ERR_OOM;
      }
      state->com_combined = new_buf;
      state->com_combined[state->com_combined_size] =
          (unsigned char)(payload_size >> 8);
      state->com_combined[state->com_combined_size + 1] =
          (unsigned char)(payload_size & 0xFFu);
      if (payload_size > 0 && payload_buf) {
        memcpy(state->com_combined + state->com_combined_size + 2, payload_buf,
            payload_size);
        gimg_free(alloc, payload_buf);
      }
      state->com_combined_size = need;
      payload_buf = NULL;
      break;
    }
    default:
      if (payload_buf) {
        gimg_free(alloc, payload_buf);
      }
      break;
    }
  }

  if (!seen_sof) {
    jpeg_load_diag(diagnostics, 0u, 0u, GIMG_ERR_FORMAT, "no SOF found");
    gimg_jpeg_free_doc_state(codec, state);
    return GIMG_ERR_FORMAT;
  }
  // T.81 B.3.1 allows Y to be zero in DHP, in which case it places no bound on
  // the frames and the completed image is as tall as the tallest of them.  A
  // frame header that is itself zero-height still needs DNL, which the loop
  // above applied, so by here every frame knows its own height.
  if (state->is_hierarchical && state->sof.height == 0u) {
    uint16_t tallest = 0;
    for (unsigned i = 0; i < state->num_frames; i++) {
      if (state->frames[i]->sof.height > tallest) {
        tallest = state->frames[i]->sof.height;
      }
    }
    state->sof.height = tallest;
    state->dhp.height = tallest;
  }
  // The frames of a hierarchical sequence are each decoded and expanded in
  // proportion to their own area, so their sum is the work the file asks for.
  // It is held to a multiple of the image the sequence declares, which a
  // pyramid never approaches (GIMG_JPEG_HIERARCHICAL_AREA_FACTOR).
  if (state->is_hierarchical && state->sof.height != 0u) {
    uint64_t declared_blocks = jpeg_frame_blocks(&state->dhp);
    uint64_t sum = 0;
    for (unsigned i = 0; i < state->num_frames; i++) {
      sum += jpeg_frame_blocks(&state->frames[i]->sof);
    }
    // One block of each component for every frame the sequence may hold.
    uint64_t budget = declared_blocks * GIMG_JPEG_HIERARCHICAL_AREA_FACTOR +
        (uint64_t)GIMG_JPEG_MAX_FRAMES * state->dhp.num_components;
    if (sum > budget) {
      jpeg_load_diag(diagnostics, 0u, 0u, GIMG_ERR_LIMIT,
          "hierarchical frames add up to more than eight times the image "
          "DHP declares");
      gimg_jpeg_free_doc_state(codec, state);
      return GIMG_ERR_LIMIT;
    }
  }
  if (state->sof.height == 0) {
    jpeg_load_diag(diagnostics, 0u, 0u, GIMG_ERR_FORMAT,
        "image height not specified (SOF height 0 requires DNL after first "
        "scan)");
    gimg_jpeg_free_doc_state(codec, state);
    return GIMG_ERR_FORMAT;
  }

  // Overflow-safe pixel count and max_decoded_pixels check.
  size_t pixel_count = 0;
  r = gimg_safe_pixel_count(state->sof.width, state->sof.height, &pixel_count);
  if (r != GIMG_OK) {
    gimg_jpeg_free_doc_state(codec, state);
    return GIMG_ERR_LIMIT;
  }
  if (limits && limits->max_decoded_pixels != 0 &&
      pixel_count > limits->max_decoded_pixels) {
    jpeg_load_diag(diagnostics, 0u, (uint32_t)GIMG_JPEG_MARKER_SOF0,
        GIMG_ERR_LIMIT, "increase max_decoded_pixels");
    gimg_jpeg_free_doc_state(codec, state);
    return GIMG_ERR_LIMIT;
  }

  // A frame may have up to 255 components, and every decoder allocates and
  // zeroes a plane for each before reading any entropy data, so the pixel cap
  // alone does not bound memory: 16 million pixels of 255 components is
  // gigabytes from a few hundred bytes of header.  The working set is held to
  // max_memory as a whole, which the per-allocation cap cannot see.
  if (limits && limits->max_memory != 0u) {
    const size_t per_sample = state->is_hierarchical ? 8u
        : (state->is_progressive || state->is_lossless ||
              state->num_scans > 1u || state->sof.precision > 8u)
        ? 4u
        : 1u;
    size_t working = 0;
    if (!gcu_safe_mul_size(pixel_count, (size_t)state->sof.num_components,
            &working) ||
        !gcu_safe_mul_size(working, per_sample, &working) ||
        working > limits->max_memory) {
      jpeg_load_diag(diagnostics, 0u, (uint32_t)GIMG_JPEG_MARKER_SOF0,
          GIMG_ERR_LIMIT, "increase max_memory");
      gimg_jpeg_free_doc_state(codec, state);
      return GIMG_ERR_LIMIT;
    }
  }

  // A profile that is not one, or one describing nothing a transform could
  // use, is left out of the colour description every decode attaches, with a
  // warning a strict load refuses. It used to be attached, and the transform
  // answered GIMG_ERR_UNSUPPORTED for it. The raw APP2 blocks keep it as the
  // file holds it.
  if (state->app2_icc && state->app2_icc_len > 0u) {
    const bool bare = state->app2_icc_num_chunks > 0u;
    const size_t skip = bare ? 0u : 14u;
    if (state->app2_icc_len > skip) {
      const char * why = NULL;
      r = gimg_color_profile_check(alloc, state->app2_icc + skip,
          state->app2_icc_len - skip, &why);
      if (r != GIMG_OK) {
        gimg_jpeg_free_doc_state(codec, state);
        return r;
      }
      if (why) {
        jpeg_load_warn_as(diagnostics, state->app2_icc_offset,
            GIMG_JPEG_MARKER_APP2, gimg_color_msg_cause(why), why);
        state->app2_icc_unusable = true;
      }
    }
  }

  // Build document.
  GIMG_Doc * doc = (GIMG_Doc *)gimg_malloc(alloc, sizeof(GIMG_Doc));
  if (!doc) {
    gimg_jpeg_free_doc_state(codec, state);
    return GIMG_ERR_OOM;
  }
  // Zero the whole structure: the fields below are assigned individually,
  // so anything added to GIMG_Doc later would otherwise start as whatever
  // malloc returned.
  memset(doc, 0, sizeof(*doc));
  doc->allocator = alloc;
  doc->item_count = 1;
  doc->items = (GIMG_Item *)gimg_malloc(alloc, sizeof(GIMG_Item));
  if (!doc->items) {
    gimg_free(alloc, doc);
    gimg_jpeg_free_doc_state(codec, state);
    return GIMG_ERR_OOM;
  }
  doc->loaded_by_codec = codec;
  doc->codec_private = state;
  doc->meta_raw = NULL;
  doc->meta_common = NULL;
  gimg_item_init(&doc->items[0], doc, 0u);

  // Attach APP segments and COM to doc meta_raw for round-trip; populate
  // meta_common.
  GIMG_Meta_Raw * raw = NULL;
  if ((state->app0_jfif && state->app0_jfif_len > 0) ||
      state->app0_jfxx_count > 0 || state->app1_exif_more_count > 0 ||
      (state->app1_exif && state->app1_exif_len > 0) ||
      (state->app1_xmp && state->app1_xmp_len > 0) ||
      (state->app2_icc && state->app2_icc_len > 0) ||
      (state->app13 && state->app13_len > 0) ||
      (state->app14 && state->app14_len > 0) ||
      (state->com_combined && state->com_combined_size > 0) ||
      (state->unknown_app_combined && state->unknown_app_combined_size > 0)) {
    r = gimg_doc_ensure_meta_raw(doc, &raw);
    if (r != GIMG_OK) {
      gimg_doc_destroy(doc);
      return r;
    }
    if (state->app0_jfif && state->app0_jfif_len > 0) {
      r = gimg_meta_raw_attach(raw, "jpeg", GIMG_JPEG_RAW_APP0,
          state->app0_jfif, state->app0_jfif_len);
      if (r != GIMG_OK) {
        gimg_doc_destroy(doc);
        return r;
      }
    }
    // Any other JFIF APP0 (damage, said where it was read), behind the
    // document's, so gimg_meta_raw_get() answers the document's and
    // gimg_meta_raw_get_at() reaches the rest in file order.
    for (size_t k = 0; k < state->app0_jfif_more_count; k++) {
      r = gimg_meta_raw_attach(raw, "jpeg", GIMG_JPEG_RAW_APP0,
          state->app0_jfif_more[k].data, state->app0_jfif_more[k].len);
      if (r != GIMG_OK) {
        gimg_doc_destroy(doc);
        return r;
      }
    }
    // One block a segment, in file order: a block of an id already
    // attached goes beside it.
    for (size_t k = 0; k < state->app0_jfxx_count; k++) {
      r = gimg_meta_raw_attach(raw, "jpeg", GIMG_JPEG_RAW_APP0_JFXX,
          state->app0_jfxx[k].data, state->app0_jfxx[k].len);
      if (r != GIMG_OK) {
        gimg_doc_destroy(doc);
        return r;
      }
    }
    if (state->app1_exif && state->app1_exif_len > 0) {
      r = gimg_meta_raw_attach(raw, "jpeg", GIMG_JPEG_RAW_APP1_EXIF,
          state->app1_exif, state->app1_exif_len);
      if (r != GIMG_OK) {
        gimg_doc_destroy(doc);
        return r;
      }
    }
    for (size_t k = 0; k < state->app1_exif_more_count; k++) {
      r = gimg_meta_raw_attach(raw, "jpeg", GIMG_JPEG_RAW_APP1_EXIF,
          state->app1_exif_more[k].data, state->app1_exif_more[k].len);
      if (r != GIMG_OK) {
        gimg_doc_destroy(doc);
        return r;
      }
    }
    // Extended XMP, put back together from the segments set aside as unknown
    // (which it then leaves), now that every segment has been read: a main
    // packet may follow its extended segments in the file. Before the unknown
    // segments are attached, below.
    unsigned char * xmp_ext = NULL;
    size_t xmp_ext_len = 0;
    r = gimg_jpeg_xmp_reassemble(state, limits, diagnostics, &xmp_ext,
        &xmp_ext_len);
    if (r != GIMG_OK) {
      gimg_doc_destroy(doc);
      return r;
    }
    if (state->app1_xmp && state->app1_xmp_len > 0) {
      r = gimg_meta_raw_attach(raw, "jpeg", GIMG_JPEG_RAW_APP1_XMP,
          state->app1_xmp, state->app1_xmp_len);
      if (r != GIMG_OK) {
        gimg_free(alloc, xmp_ext);
        gimg_doc_destroy(doc);
        return r;
      }
    }
    if (xmp_ext) {
      r = gimg_meta_raw_attach(raw, "jpeg", GIMG_JPEG_RAW_APP1_XMP_EXTENDED,
          xmp_ext, xmp_ext_len);
      gimg_free(alloc, xmp_ext);
      xmp_ext = NULL;
      if (r != GIMG_OK) {
        gimg_doc_destroy(doc);
        return r;
      }
    }
    if (state->app2_icc && state->app2_icc_len > 0) {
      r = gimg_meta_raw_attach(raw, "jpeg", GIMG_JPEG_RAW_APP2_ICC,
          state->app2_icc, state->app2_icc_len);
      if (r != GIMG_OK) {
        gimg_doc_destroy(doc);
        return r;
      }
      if (state->app2_icc_num_chunks > 0) {
        size_t chunks_blob_size = 2;
        for (unsigned i = 0; i < state->app2_icc_num_chunks; i++) {
          chunks_blob_size += 2 + state->app2_icc_chunk_len[i];
        }
        unsigned char * chunks_blob =
            (unsigned char *)gimg_malloc(alloc, chunks_blob_size);
        // A refused copy fails the load, as every other block here does. It
        // used to leave the record of how the file split its profile out of
        // the document without a word, and the load succeeded.
        if (!chunks_blob) {
          gimg_doc_destroy(doc);
          return GIMG_ERR_OOM;
        }
        {
          chunks_blob[0] = (unsigned char)(state->app2_icc_num_chunks >> 8);
          chunks_blob[1] = (unsigned char)(state->app2_icc_num_chunks & 0xFFu);
          size_t off = 2;
          for (unsigned i = 0; i < state->app2_icc_num_chunks; i++) {
            size_t plen = state->app2_icc_chunk_len[i];
            chunks_blob[off] = (unsigned char)(plen >> 8);
            chunks_blob[off + 1] = (unsigned char)(plen & 0xFFu);
            off += 2;
            if (plen > 0 && state->app2_icc_chunk_payload[i]) {
              memcpy(chunks_blob + off, state->app2_icc_chunk_payload[i], plen);
              off += plen;
            }
          }
          r = gimg_meta_raw_attach(raw, "jpeg", GIMG_JPEG_RAW_APP2_ICC_CHUNKS,
              chunks_blob, chunks_blob_size);
          gimg_free(alloc, chunks_blob);
          if (r != GIMG_OK) {
            gimg_doc_destroy(doc);
            return r;
          }
        }
      }
    }
    if (state->app13 && state->app13_len > 0) {
      r = gimg_meta_raw_attach(
          raw, "jpeg", GIMG_JPEG_RAW_APP13, state->app13, state->app13_len);
      if (r != GIMG_OK) {
        gimg_doc_destroy(doc);
        return r;
      }
    }
    if (state->app14 && state->app14_len > 0) {
      r = gimg_meta_raw_attach(
          raw, "jpeg", GIMG_JPEG_RAW_APP14, state->app14, state->app14_len);
      if (r != GIMG_OK) {
        gimg_doc_destroy(doc);
        return r;
      }
    }
    if (state->com_combined && state->com_combined_size > 0) {
      r = gimg_meta_raw_attach(raw, "jpeg", GIMG_JPEG_RAW_COM,
          state->com_combined, state->com_combined_size);
      if (r != GIMG_OK) {
        gimg_doc_destroy(doc);
        return r;
      }
    }
    if (state->unknown_app_combined && state->unknown_app_combined_size > 0) {
      r = gimg_meta_raw_attach(raw, "jpeg", GIMG_JPEG_RAW_APP_UNKNOWN,
          state->unknown_app_combined, state->unknown_app_combined_size);
      if (r != GIMG_OK) {
        gimg_doc_destroy(doc);
        return r;
      }
    }
  }

  // Populate meta_common from EXIF (orientation) and JFIF (DPI).
  GIMG_Meta_Common * meta_common = NULL;
  if (state->app1_exif && state->app1_exif_len > 6) {
    GIMG_Orientation orient = GIMG_ORIENTATION_UNKNOWN;
    if (gimg_exif_parse_orientation(state->app1_exif + 6,
            state->app1_exif_len - 6, &orient) == GIMG_OK &&
        orient != GIMG_ORIENTATION_UNKNOWN) {
      r = gimg_doc_ensure_meta_common(doc, &meta_common);
      if (r != GIMG_OK) {
        gimg_doc_destroy(doc);
        return r;
      }
      r = gimg_own_call(gimg_meta_common_set_orientation(meta_common, orient));
      if (r != GIMG_OK) {
        gimg_doc_destroy(doc);
        return r;
      }
    }
  }
  if (state->app0_jfif && state->app0_jfif_len >= 14) {
    const uint8_t units = state->app0_jfif[7];
    const uint32_t xd = (uint32_t)(((unsigned char)state->app0_jfif[8] << 8) |
        (unsigned char)state->app0_jfif[9]);
    const uint32_t yd = (uint32_t)(((unsigned char)state->app0_jfif[10] << 8) |
        (unsigned char)state->app0_jfif[11]);
    // A density of zero says nothing (JFIF 1.02: Xdensity and Ydensity
    // "must not be zero"), and units past 2 are none JFIF defines. Each
    // used to be dropped without a word; each is now a recovery, said, and
    // refused under strict. Units 0 with equal densities is not one: that is
    // how JFIF writes "square pixels", below.
    const size_t jfif_at =
        state->app0_jfif_offset ? state->app0_jfif_offset - 4u : 0u;
    const bool unusable = units > 2u || xd == 0u || yd == 0u;
    if (unusable) {
      jpeg_load_warn(diagnostics, jfif_at, GIMG_JPEG_MARKER_APP0,
          units > 2u ? "the JFIF segment names density units other than 0, 1 "
                       "or 2; no resolution or pixel aspect ratio is reported"
                     : "the JFIF segment gives a density of zero; no "
                       "resolution or pixel aspect ratio is reported");
    }
    if (!unusable && (units == 1 || units == 2)) {
      r = gimg_doc_ensure_meta_common(doc, &meta_common);
      if (r != GIMG_OK) {
        gimg_doc_destroy(doc);
        return r;
      }
    }
    GIMG_Result set = GIMG_OK;
    if (unusable) {
      // Said above; nothing to set.
    }
    else if (units == 1) {
      set = gimg_own_call(gimg_meta_common_set_dpi(meta_common, xd, yd));
    }
    else if (units == 2) {
      // Dots per centimetre (JFIF 1.02), converted the way PNG's pixels per
      // metre are.  It used to be ignored, so the file's resolution never
      // reached the document (and a writer could not carry it on).
      set = gimg_own_call(gimg_meta_common_set_dpi(meta_common,
          gimg_dots_per_cm_to_dpi(xd, 1u), gimg_dots_per_cm_to_dpi(yd, 1u)));
    }
    else if (units == 0 && xd != yd) {
      // JFIF 1.02: units 0 means the density fields are not a resolution at
      // all - they are the pixel's aspect ratio, and the file says nothing
      // about how big anything is.  That is exactly what PNG's pHYs unit 0
      // says and what GIF's Pixel Aspect Ratio byte says, so all three reach a
      // caller through gimg_doc_pixel_aspect_ratio().
      //
      // Equal densities are the JFIF way of writing "square pixels, no size",
      // which every encoder emits as 1:1 whether it knows anything or not.
      // Recording it would turn that boilerplate into a claim the writer never
      // made, and would put a pHYs in every PNG converted from a JPEG.
      //
      // Xdensity and Ydensity are pixels per unit across and down, so a
      // pixel's width over its height - the document's ratio - is Ydensity
      // over Xdensity.  This read Xdensity over Ydensity until 2026-11-28,
      // the inverse of what GIF and TIFF said for the same pixel.
      set = gimg_own_call(gimg_doc_set_pixel_aspect_ratio(doc, yd, xd));
    }
    if (set != GIMG_OK) {
      gimg_doc_destroy(doc);
      return set;
    }
  }
  // Populate meta_common description from first COM when 7-bit ASCII text.
  if (state->com_combined && state->com_combined_size >= 2) {
    const unsigned char * text_ptr = NULL;
    size_t text_len = 0;
    if (jpeg_first_com_looks_like_text(state->com_combined,
            state->com_combined_size, &text_ptr, &text_len)) {
      r = jpeg_load_set_description(doc, &meta_common, alloc, text_ptr,
          text_len);
      if (r != GIMG_OK) {
        gimg_doc_destroy(doc);
        return r;
      }
    }
  }
  // Populate meta_common description from APP13 IPTC Caption/Abstract
  // (2:120) when not already set.
  if (state->app13 && state->app13_len >= 14 &&
      (!meta_common || !gimg_meta_common_description(meta_common))) {
    const unsigned char * cap_ptr = NULL;
    size_t cap_len = 0;
    if (jpeg_app13_iptc_caption(
            state->app13, state->app13_len, &cap_ptr, &cap_len) &&
        cap_len > 0) {
      r = jpeg_load_set_description(doc, &meta_common, alloc, cap_ptr,
          cap_len);
      if (r != GIMG_OK) {
        gimg_doc_destroy(doc);
        return r;
      }
    }
  }

  // Each thumbnail item is named by the raw block that holds its bytes
  // (jpeg_thumbnail_link()), so that a save writes those bytes again while
  // the item still holds what they hold, and the item's raster once it does
  // not.
  size_t items_before = gimg_doc_item_count(doc);

  // EXIF embedded thumbnail (IFD1): try Compression=6 (JPEG), then 1
  // (uncompressed), then 7 (TIFF JPEG).
  if (!nested && state->app1_exif && state->app1_exif_len > 6) {
    const void * exif_tiff = state->app1_exif + 6;
    size_t exif_tiff_len = state->app1_exif_len - 6;
    int thumb_added = 0;
    // Whether a drop has been said; every path below that drops a thumbnail
    // says so itself, and what none of them claimed is said once at the end.
    int thumb_reported = 0;
    bool ifd1_holds = false;
    const GIMG_Result ifd1_read =
        gimg_exif_ifd1_holds_thumbnail(exif_tiff, exif_tiff_len, &ifd1_holds);

    // 1) Compression=6: JPEG thumbnail
    const void * thumb_data = NULL;
    size_t thumb_len = 0;
    if (!thumb_added &&
        gimg_exif_embedded_thumbnail_jpeg(
            exif_tiff, exif_tiff_len, &thumb_data, &thumb_len) == GIMG_OK &&
        thumb_len > 0) {
      const size_t at = state->app1_exif_offset
          ? state->app1_exif_offset +
              (size_t)((const unsigned char *)thumb_data - state->app1_exif)
          : 0u;
      r = jpeg_thumbnail_from_bytes(state, doc, options, diagnostics,
          (const unsigned char *)thumb_data, thumb_len, at, 1, &thumb_added,
          &thumb_reported);
      if (r != GIMG_OK) {
        gimg_doc_destroy(doc);
        return r;
      }
    }

    // 2) Compression=1: Uncompressed (strip data -> raster)
    if (!thumb_added) {
      uint32_t tw = 0;
      uint32_t th = 0;
      uint8_t tbits = 0;
      uint16_t tphoto = 0xFFFF;
      void * strip_data = NULL;
      size_t strip_size = 0;
      const GIMG_Result tr = gimg_exif_embedded_thumbnail_uncompressed(alloc,
          exif_tiff, exif_tiff_len, &tw, &th, &tbits, &tphoto, &strip_data,
          &strip_size);
      // The strips are copied out only once IFD1 has described a thumbnail,
      // so a refused copy is a thumbnail the file holds and the document
      // will not, and is said.
      if (tr == GIMG_ERR_OOM) {
        r = jpeg_thumbnail_dropped(options, diagnostics,
            state->app1_exif_offset, tr, &thumb_reported);
        if (r != GIMG_OK) {
          gimg_doc_destroy(doc);
          return r;
        }
      }
      if (tr == GIMG_OK && strip_size > 0 && tw > 0 && th > 0) {
        const GIMG_Pixel_Format * fmt = NULL;
        if (tphoto <= 1) {
          fmt = (tbits <= 8) ? &GIMG_PIXEL_GRAY8 : &GIMG_PIXEL_GRAY16;
        }
        else if (tphoto == 2 && tbits == 8) {
          fmt = &GIMG_PIXEL_RGBA8;
        }
        // The dimensions are IFD1's and the strip bytes are whatever the
        // strips held; nothing upstream relates the two.  A thumbnail whose
        // strips are shorter than its pixels is not a thumbnail, and reading
        // it anyway copied whatever followed the strip buffer on the heap
        // into a raster the caller receives.
        if (fmt) {
          size_t t_row = (fmt == &GIMG_PIXEL_RGBA8)
              ? 3u
              : (fmt == &GIMG_PIXEL_GRAY16 ? 2u : 1u);
          size_t t_pixels = 0;
          size_t t_need = 0;
          if (tbits != 8 && tbits != 16) {
            fmt = NULL; // Packed rows; not what the copy below reads.
          }
          else if (gimg_safe_pixel_count(tw, th, &t_pixels) != GIMG_OK ||
                   t_pixels > GIMG_JPEG_MAX_THUMB_PIXELS ||
                   !gcu_safe_mul_size(t_pixels, t_row, &t_need) ||
                   strip_size < t_need) {
            // Past the cap is damage too: an uncompressed thumbnail of more
            // than 65,536 samples cannot fit the APP1 that holds it, so its
            // strips are short whatever they claim.
            fmt = NULL;
          }
        }
        // A thumbnail that fails those checks is dropped below as damage;
        // the YCbCr and planar RGB forms are read next.
        if (fmt) {
          GIMG_Raster * thumb_raster = NULL;
          r = jpeg_thumbnail_raster(alloc, tw, th, fmt, options, diagnostics,
              state->app1_exif_offset, &thumb_raster, &thumb_reported);
          if (r != GIMG_OK) {
            gimg_free(alloc, strip_data);
            gimg_doc_destroy(doc);
            return r;
          }
          if (thumb_raster) {
            void * pixels = gimg_raster_pixels(thumb_raster);
            size_t stride = gimg_raster_stride_bytes(thumb_raster);
            const unsigned char * src = (const unsigned char *)strip_data;
            if (tphoto <= 1) {
              size_t row_bytes = (tbits <= 8) ? (size_t)tw : (size_t)tw * 2u;
              for (uint32_t y = 0; y < th; y++) {
                memcpy((unsigned char *)pixels + (size_t)y * stride,
                    src + (size_t)y * row_bytes, row_bytes);
              }
            }
            else {
              for (uint32_t y = 0; y < th; y++) {
                for (uint32_t x = 0; x < tw; x++) {
                  size_t src_off = ((size_t)y * tw + x) * 3u;
                  size_t dst_off = (size_t)y * stride + (size_t)x * 4u;
                  ((unsigned char *)pixels)[dst_off + 0] = src[src_off + 0];
                  ((unsigned char *)pixels)[dst_off + 1] = src[src_off + 1];
                  ((unsigned char *)pixels)[dst_off + 2] = src[src_off + 2];
                  ((unsigned char *)pixels)[dst_off + 3] = 255;
                }
              }
            }
            gimg_free(alloc, strip_data);
            strip_data = NULL;
            r = jpeg_thumbnail_attach(doc, thumb_raster, options, diagnostics,
                state->app1_exif_offset, &thumb_added, &thumb_reported);
            if (r != GIMG_OK) {
              gimg_doc_destroy(doc);
              return r;
            }
          }
        }
        if (strip_data) {
          gimg_free(alloc, strip_data);
        }
      }
    }

    // 2b) Compression=1 in the other forms Exif 2.3 4.5.8 allows: TIFF 6.0
    // YCbCr, chunky or planar, and planar RGB. Until 2026-11-30 these were
    // dropped as a form not read (and before that a planar RGB one was read
    // as chunky, its colours wrong).
    if (!thumb_added && !thumb_reported) {
      gimg_exif_thumb_samples_t ts;
      const GIMG_Result tr = gimg_exif_ifd1_thumbnail_samples(alloc,
          exif_tiff, exif_tiff_len, GIMG_JPEG_MAX_THUMB_PIXELS, &ts);
      if (tr != GIMG_OK) {
        // Damage (a directory this form cannot be read from), or the memory
        // for its samples refused.
        r = jpeg_thumbnail_dropped(options, diagnostics,
            state->app1_exif_offset, tr, &thumb_reported);
        if (r != GIMG_OK) {
          gimg_doc_destroy(doc);
          return r;
        }
      }
      else if (ts.samples) {
        GIMG_Raster * thumb_raster = NULL;
        r = jpeg_thumbnail_raster(alloc, ts.width, ts.height,
            &GIMG_PIXEL_RGBA8, options, diagnostics, state->app1_exif_offset,
            &thumb_raster, &thumb_reported);
        if (r != GIMG_OK) {
          gimg_free(alloc, ts.samples);
          gimg_doc_destroy(doc);
          return r;
        }
        if (thumb_raster) {
          unsigned char * pixels =
              (unsigned char *)gimg_raster_pixels(thumb_raster);
          const size_t stride = gimg_raster_stride_bytes(thumb_raster);
          for (uint32_t y = 0; y < ts.height; y++) {
            const unsigned char * src =
                ts.samples + (size_t)y * ts.width * 3u;
            unsigned char * dst = pixels + (size_t)y * stride;
            if (ts.ycbcr) {
              // The conversion a TIFF page's YCbCr gets, so the two agree.
              gimg_tiff_ycbcr_to_rgba8(ts.luma, ts.reference_black_white,
                  src, ts.width, dst);
            }
            else {
              for (uint32_t x = 0; x < ts.width; x++) {
                dst[(size_t)x * 4u] = src[(size_t)x * 3u];
                dst[(size_t)x * 4u + 1u] = src[(size_t)x * 3u + 1u];
                dst[(size_t)x * 4u + 2u] = src[(size_t)x * 3u + 2u];
                dst[(size_t)x * 4u + 3u] = 255u;
              }
            }
          }
          r = jpeg_thumbnail_attach(doc, thumb_raster, options, diagnostics,
              state->app1_exif_offset, &thumb_added, &thumb_reported);
          if (r != GIMG_OK) {
            gimg_free(alloc, ts.samples);
            gimg_doc_destroy(doc);
            return r;
          }
          if (thumb_added && ts.off_spec) {
            jpeg_load_warn(diagnostics, state->app1_exif_offset, 0u,
                "the Exif thumbnail breaks a rule of Exif 2.3 or TIFF 6.0 "
                "that leaves it a reading (a YCbCr subsampling or "
                "positioning Exif does not list, no YCbCrSubSampling, a "
                "size that is not a whole number of subsampling units, or "
                "YCbCrCoefficients or ReferenceBlackWhite that are not a "
                "conversion), and was read that way");
          }
        }
        gimg_free(alloc, ts.samples);
      }
    }

    // 3) Compression=7: TIFF TechNote 2 JPEG (one strip, reassembled with
    // its JPEGTables, or several, each its own stream, stacked)
    if (!thumb_added) {
      // Exif 2.3 4.6.5 defines Compression 1 and 6 for IFD1, and 7 is none
      // of them: the file is damaged whether or not the thumbnail can then
      // be read, so this is said first. It is read as TechNote 2 has it
      // where it can be (each strip with its JPEGTables), which is the
      // reading every reader that takes it gives; strict refuses it. Until
      // 2026-11-30 it was read without a word. A JPEG save writes it as
      // Compression 6 (jpeg_save.c).
      gimg_exif_tiff_jpeg_parts_t tn2_parts;
      const GIMG_Result pr =
          gimg_exif_tiff_jpeg_parts(exif_tiff, exif_tiff_len, &tn2_parts);
      if (pr != GIMG_ERR_INTERNAL && tn2_parts.compression_7) {
        jpeg_load_warn(diagnostics, state->app1_exif_offset, 0u,
            "the Exif thumbnail is in TIFF TechNote 2's form (IFD1 "
            "Compression 7), which Exif 2.3 does not define for a "
            "thumbnail; it is read as TechNote 2 has it where it can be");
      }
      // Split across strips: each its own stream, stacked (TechNote 2).
      // Until 2026-11-30 only a one-strip thumbnail was read.
      if (pr == GIMG_OK && tn2_parts.compression_7 &&
          tn2_parts.strip_count > 1u) {
        r = jpeg_thumbnail_from(state, doc, options, diagnostics,
            (const unsigned char *)exif_tiff, exif_tiff_len, &tn2_parts,
            state->app1_exif_offset, 0, &thumb_added, &thumb_reported);
        if (r != GIMG_OK) {
          gimg_doc_destroy(doc);
          return r;
        }
      }
      void * tiff_jpeg_buf = NULL;
      size_t tiff_jpeg_len = 0;
      const GIMG_Result tr = gimg_exif_embedded_thumbnail_tiff_jpeg(alloc,
          exif_tiff, exif_tiff_len, &tiff_jpeg_buf, &tiff_jpeg_len);
      // The stream is assembled only once IFD1 has named its strip, so a
      // refused buffer is a thumbnail the file holds, and is said.
      if (tr == GIMG_ERR_OOM) {
        r = jpeg_thumbnail_dropped(options, diagnostics,
            state->app1_exif_offset, tr, &thumb_reported);
        if (r != GIMG_OK) {
          gimg_doc_destroy(doc);
          return r;
        }
      }
      if (tr == GIMG_OK && tiff_jpeg_len > 0) {
        // Assembled from the strips IFD1 names, so a position inside it is
        // not a position in the file: its diagnostics carry the offset of
        // the APP1 segment that holds it.
        r = jpeg_thumbnail_from_bytes(state, doc, options, diagnostics,
            (const unsigned char *)tiff_jpeg_buf, tiff_jpeg_len,
            state->app1_exif_offset, 0, &thumb_added, &thumb_reported);
        gimg_free(alloc, tiff_jpeg_buf);
        tiff_jpeg_buf = NULL;
        if (r != GIMG_OK) {
          gimg_doc_destroy(doc);
          return r;
        }
      }
    }

    // What IFD1 holds and none of the three readers above took: a directory
    // one of them calls corrupt (a strip or JPEG offset past the block, a
    // tag of the wrong type), an uncompressed thumbnail whose strips are
    // shorter than its pixels or overlap, or whose depth, photometric
    // interpretation or size is not one read here, a compression none of them
    // reads. Each was dropped without a word until 2026-11-29.
    if (!thumb_added && !thumb_reported) {
      if (ifd1_read != GIMG_OK) {
        jpeg_load_warn(diagnostics, state->app1_exif_offset, 0u,
            "the Exif directories could not be read, so a thumbnail they "
            "hold was not looked for");
      }
      else if (ifd1_holds) {
        // Damage: a directory that does not describe its thumbnail (strips
        // past the block, short or overlapping, a tag of the wrong type, a
        // form Exif does not allow). Every form Exif 2.3 allows is read
        // above; until 2026-11-30 the YCbCr and planar RGB ones were not,
        // and were said as valid content the document could not hold.
        r = jpeg_thumbnail_dropped(options, diagnostics,
            state->app1_exif_offset, GIMG_ERR_CORRUPT, &thumb_reported);
        if (r != GIMG_OK) {
          gimg_doc_destroy(doc);
          return r;
        }
      }
    }
  }

  // Every thumbnail the file holds is an item of its own, a thumbnail of
  // item 0: Exif's IFD1 one (above; it comes first, being the one a JPEG save
  // stores in IFD1), then JFIF's, then each JFXX one in file order. JFIF
  // 1.02 allows a JFIF thumbnail and any number of JFXX ones together, and
  // Exif's beside them breaks neither specification. Until 2026-11-30 the
  // document held one, and every thumbnail behind it was left out with a
  // warning that a strict load refused as GIMG_ERR_UNSUPPORTED.

  jpeg_thumbnail_link(doc, GIMG_JPEG_RAW_APP1_EXIF, 0u, items_before);
  items_before = gimg_doc_item_count(doc);

  // JFIF embedded thumbnail (APP0 bytes 12-13 = X,Y; offset 14 = pixels).
  if (!nested && state->app0_jfif &&
      state->app0_jfif_len >= GIMG_JPEG_JFIF_APP0_FIXED_LEN) {
    // JFIF 1.02: the APP0 payload is "JFIF\0" (5), version (2), units (1),
    // Xdensity (2), Ydensity (2), Xthumbnail (1), Ythumbnail (1) - fourteen
    // bytes - and then 3 * Xthumbnail * Ythumbnail bytes of RGB.  The two
    // thumbnail dimensions are a byte each.  This read them as a pair of
    // 16-bit fields at 12 and 14, so a real file's 2x2 thumbnail came out as
    // 514 wide by whatever its first two pixel bytes happened to say, the
    // length check then failed, and the thumbnail was silently dropped.  The
    // fixture that was meant to cover this had been written to the same
    // misreading, so it passed.
    uint16_t tx = (uint16_t)(unsigned char)state->app0_jfif[12];
    uint16_t ty = (uint16_t)(unsigned char)state->app0_jfif[13];
    if (tx > 0 && ty > 0) {
      int jfif_added = 0;
      int jfif_reported = 0;
      size_t thumb_pixels = 0;
      if (gimg_safe_pixel_count((uint32_t)tx, (uint32_t)ty, &thumb_pixels) ==
              GIMG_OK &&
          thumb_pixels <= GIMG_JPEG_MAX_THUMB_PIXELS) {
        size_t need_rgb = 0;
        size_t need_gray = 0;
        int use_rgb = -1; // 0 = grayscale, 1 = RGB
        if (gcu_safe_mul_size(thumb_pixels, 3u, &need_rgb) &&
            gcu_safe_add_size(
                GIMG_JPEG_JFIF_APP0_FIXED_LEN, need_rgb, &need_rgb) &&
            state->app0_jfif_len >= need_rgb) {
          use_rgb = 1;
        }
        // One byte per pixel is not JFIF, which says RGB; it is tolerated
        // because writers produce it for grayscale images and the alternative
        // is discarding a thumbnail that is plainly there.
        else if (gcu_safe_add_size(
                     GIMG_JPEG_JFIF_APP0_FIXED_LEN, thumb_pixels, &need_gray) &&
            state->app0_jfif_len >= need_gray) {
          use_rgb = 0;
        }
        if (use_rgb == 0 || use_rgb == 1) {
          const GIMG_Pixel_Format * fmt =
              use_rgb ? &GIMG_PIXEL_RGBA8 : &GIMG_PIXEL_GRAY8;
          GIMG_Raster * thumb_raster = NULL;
          r = jpeg_thumbnail_raster(alloc, (uint32_t)tx, (uint32_t)ty, fmt,
              options, diagnostics, state->app0_jfif_offset, &thumb_raster,
              &jfif_reported);
          if (r != GIMG_OK) {
            gimg_doc_destroy(doc);
            return r;
          }
          if (thumb_raster) {
            void * pixels = gimg_raster_pixels(thumb_raster);
            size_t stride = gimg_raster_stride_bytes(thumb_raster);
            const unsigned char * src =
                state->app0_jfif + GIMG_JPEG_JFIF_APP0_FIXED_LEN;
            if (use_rgb) {
              for (uint32_t y = 0; y < (uint32_t)ty; y++) {
                for (uint32_t x = 0; x < (uint32_t)tx; x++) {
                  size_t src_off = (size_t)(y * (uint32_t)tx + x) * 3u;
                  size_t dst_off = (size_t)y * stride + (size_t)x * 4u;
                  ((unsigned char *)pixels)[dst_off + 0] = src[src_off + 0];
                  ((unsigned char *)pixels)[dst_off + 1] = src[src_off + 1];
                  ((unsigned char *)pixels)[dst_off + 2] = src[src_off + 2];
                  ((unsigned char *)pixels)[dst_off + 3] = 255;
                }
              }
            }
            else {
              size_t row_bytes = (size_t)tx;
              for (uint32_t y = 0; y < (uint32_t)ty; y++) {
                memcpy((unsigned char *)pixels + (size_t)y * stride,
                    src + (size_t)y * row_bytes, row_bytes);
              }
            }
            r = jpeg_thumbnail_attach(doc, thumb_raster, options,
                diagnostics, state->app0_jfif_offset, &jfif_added,
                &jfif_reported);
            if (r != GIMG_OK) {
              gimg_doc_destroy(doc);
              return r;
            }
          }
        }
      }
      // A thumbnail the header declares and the segment cannot hold (fewer
      // bytes than its pixels, or more pixels than a thumbnail is allowed).
      if (!jfif_added && !jfif_reported) {
        r = jpeg_thumbnail_dropped(options, diagnostics,
            state->app0_jfif_offset, GIMG_ERR_CORRUPT, &jfif_reported);
        if (r != GIMG_OK) {
          gimg_doc_destroy(doc);
          return r;
        }
      }
    }
  }

  // Each JFXX thumbnail (JFIF 1.02 extension): 0x10 = JPEG thumbnail, 0x11
  // = 1 byte a pixel and a palette, 0x13 = 3 bytes a pixel.
  jpeg_thumbnail_link(doc, GIMG_JPEG_RAW_APP0, 0u, items_before);
  for (size_t k = 0; !nested && k < state->app0_jfxx_count; k++) {
    items_before = gimg_doc_item_count(doc);
    const size_t jfxx_at = state->app0_jfxx[k].offset;
    uint8_t ext_code = state->app0_jfxx[k].data[5];
    const unsigned char * jfxx_data = state->app0_jfxx[k].data + 6;
    size_t jfxx_data_len = state->app0_jfxx[k].len - 6;
    // A JFXX segment exists to carry a thumbnail, so one that does not
    // become an item is a drop and is said: below, by the path that made it,
    // or at the end for the rest (no thumbnail bytes, a size of zero or past
    // the bound, fewer bytes than the pixels need, an extension code JFIF
    // 1.02 does not define, a 1- or 3-byte one without the JFIF APP0 it is
    // meant to follow).
    int jfxx_added = 0;
    int jfxx_reported = 0;

    if (ext_code == 0x10 && jfxx_data_len > 0) {
      // JPEG thumbnail: decode as full JPEG stream.
      r = jpeg_thumbnail_from_bytes(state, doc, options, diagnostics,
          jfxx_data, jfxx_data_len,
          jfxx_at ? jfxx_at + 6u : 0u, 1,
          &jfxx_added, &jfxx_reported);
      if (r != GIMG_OK) {
        gimg_doc_destroy(doc);
        return r;
      }
    }
    else if ((ext_code == 0x11 || ext_code == 0x13) && jfxx_data_len >= 2u) {
      // JFIF 1.02: for extension codes 0x11 and 0x13 the extension data opens
      // with its own Xthumbnail and Ythumbnail, a byte each, and the palette
      // or the RGB follows them.  This took the dimensions from the *JFIF*
      // APP0 instead - a different thumbnail entirely, and read there with the
      // same wrong offsets as the JFIF path above.  A file that declares no
      // JFIF thumbnail, which is every file that uses JFXX for one, therefore
      // gave 0 by 0 and this whole branch quietly did nothing.  Until
      // 2026-11-30 a JFIF APP0 was also required, and a 1- or 3-byte one
      // without it was dropped; a misplaced JFXX is now read wherever it
      // stands, as djpeg and ExifTool read it, and said where it was parsed.
      // (The JPEG one never needed it.)
      const uint16_t tx = (uint16_t)jfxx_data[0];
      const uint16_t ty = (uint16_t)jfxx_data[1];
      const unsigned char * ext_payload = jfxx_data + 2;
      const size_t ext_payload_len = jfxx_data_len - 2u;
      if (tx > 0 && ty > 0) {
        size_t thumb_pixels = 0;
        if (gimg_safe_pixel_count((uint32_t)tx, (uint32_t)ty, &thumb_pixels) ==
                GIMG_OK &&
            thumb_pixels <= GIMG_JPEG_MAX_THUMB_PIXELS) {
          if (ext_code == 0x11) {
            // 1 BPP: 256*3 palette then tx*ty indices.
            size_t palette_size = 768u;
            size_t indices_size = 0;
            if (gcu_safe_add_size(palette_size, thumb_pixels, &indices_size) &&
                ext_payload_len >= indices_size) {
              GIMG_Raster * thumb_raster = NULL;
              r = jpeg_thumbnail_raster(alloc, (uint32_t)tx, (uint32_t)ty,
                  &GIMG_PIXEL_RGBA8, options, diagnostics,
                  jfxx_at, &thumb_raster, &jfxx_reported);
              if (r != GIMG_OK) {
                gimg_doc_destroy(doc);
                return r;
              }
              if (thumb_raster) {
                void * pixels = gimg_raster_pixels(thumb_raster);
                size_t stride = gimg_raster_stride_bytes(thumb_raster);
                const unsigned char * pal = ext_payload;
                const unsigned char * idx = ext_payload + 768;
                for (uint32_t y = 0; y < (uint32_t)ty; y++) {
                  for (uint32_t x = 0; x < (uint32_t)tx; x++) {
                    unsigned char i = idx[(size_t)y * (uint32_t)tx + x];
                    size_t dst_off = (size_t)y * stride + (size_t)x * 4u;
                    ((unsigned char *)pixels)[dst_off + 0] = pal[(size_t)i * 3];
                    ((unsigned char *)pixels)[dst_off + 1] =
                        pal[(size_t)i * 3 + 1];
                    ((unsigned char *)pixels)[dst_off + 2] =
                        pal[(size_t)i * 3 + 2];
                    ((unsigned char *)pixels)[dst_off + 3] = 255;
                  }
                }
                r = jpeg_thumbnail_attach(doc, thumb_raster, options,
                    diagnostics, jfxx_at, &jfxx_added,
                    &jfxx_reported);
                if (r != GIMG_OK) {
                  gimg_doc_destroy(doc);
                  return r;
                }
              }
            }
          }
          else {
            // 0x13: 3 BPP RGB.
            size_t need = 0;
            if (gcu_safe_mul_size(thumb_pixels, 3u, &need) &&
                ext_payload_len >= need) {
              GIMG_Raster * thumb_raster = NULL;
              r = jpeg_thumbnail_raster(alloc, (uint32_t)tx, (uint32_t)ty,
                  &GIMG_PIXEL_RGBA8, options, diagnostics,
                  jfxx_at, &thumb_raster, &jfxx_reported);
              if (r != GIMG_OK) {
                gimg_doc_destroy(doc);
                return r;
              }
              if (thumb_raster) {
                void * pixels = gimg_raster_pixels(thumb_raster);
                size_t stride = gimg_raster_stride_bytes(thumb_raster);
                const unsigned char * src = ext_payload;
                for (uint32_t y = 0; y < (uint32_t)ty; y++) {
                  for (uint32_t x = 0; x < (uint32_t)tx; x++) {
                    size_t src_off = (size_t)(y * (uint32_t)tx + x) * 3u;
                    size_t dst_off = (size_t)y * stride + (size_t)x * 4u;
                    ((unsigned char *)pixels)[dst_off + 0] = src[src_off + 0];
                    ((unsigned char *)pixels)[dst_off + 1] = src[src_off + 1];
                    ((unsigned char *)pixels)[dst_off + 2] = src[src_off + 2];
                    ((unsigned char *)pixels)[dst_off + 3] = 255;
                  }
                }
                r = jpeg_thumbnail_attach(doc, thumb_raster, options,
                    diagnostics, jfxx_at, &jfxx_added,
                    &jfxx_reported);
                if (r != GIMG_OK) {
                  gimg_doc_destroy(doc);
                  return r;
                }
              }
            }
          }
        }
      }
    }
    if (!jfxx_added && !jfxx_reported) {
      r = jpeg_thumbnail_dropped(options, diagnostics, jfxx_at,
          GIMG_ERR_CORRUPT, &jfxx_reported);
      if (r != GIMG_OK) {
        gimg_doc_destroy(doc);
        return r;
      }
    }
    jpeg_thumbnail_link(doc, GIMG_JPEG_RAW_APP0_JFXX, k, items_before);
  }

  // Every item past the first is a thumbnail of it: each place above that
  // adds an item adds one. Labelled once here rather than at each, so a path
  // added later cannot forget to.
  for (size_t i = 1; i < gimg_doc_item_count(doc); i++) {
    r = gimg_own_call(
        gimg_item_set_role(gimg_doc_item(doc, i), GIMG_ITEM_THUMBNAIL, 0u));
    if (r != GIMG_OK) {
      gimg_doc_destroy(doc);
      return r;
    }
  }
  *out_doc = doc;
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_jpeg_load(GIMG_Codec * codec, GIMG_Stream * stream,
    const GIMG_Load_Options * options, GIMG_Diagnostics * diagnostics,
    GIMG_Doc ** out_doc) {
  return jpeg_load_impl(codec, stream, options, diagnostics, out_doc, false);
}

GIMG_NODISCARD GIMG_Result gimg_jpeg_load_nested(GIMG_Stream * stream,
    const GIMG_Load_Options * options, GIMG_Diagnostics * diagnostics,
    GIMG_Doc ** out_doc) {
  if (!stream || !out_doc) {
    return GIMG_ERR_INTERNAL;
  }
  *out_doc = NULL;
  GIMG_Codec * codec = gimg_codec_by_name("jpeg");
  if (!codec) {
    return GIMG_ERR_UNSUPPORTED;
  }
  GIMG_Result r =
      jpeg_load_impl(codec, stream, options, diagnostics, out_doc, true);
  // What gimg_doc_load does for a caller's limits: a load only parses, so
  // the document has to carry them to the decode.
  if (r == GIMG_OK && *out_doc && options && options->limits) {
    (*out_doc)->load_limits = *options->limits;
    (*out_doc)->has_load_limits = 1;
  }
  return r;
}
