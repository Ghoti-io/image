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
 * Which item a JPEG save writes into which thumbnail segment: the one place
 * that decides it, read by the writer and by the save report, so that the
 * two cannot disagree about which items reach the file. And the structural
 * work on a thumbnail's JPEG stream that writing one in TIFF TechNote 2's
 * form as Exif's JPEG needs: whether a stream is complete, the tables its
 * scans were read with, and strips joined into one frame.
 */

#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../../container/doc_internal.h"
#include "../../core/alloc_internal.h"
#include "../../core/safe_math_internal.h"
#include "../../meta/meta_internal.h"
#include "../../meta/exif_internal.h"
#include "../codec_internal.h"
#include "jpeg_huffman_tables_internal.h"
#include "jpeg_internal.h"

bool gimg_jpeg_doc_items_are_thumbnails(const GIMG_Doc * doc) {
  // In a GIF or an APNG the second item is frame two, and writing an
  // animation frame as a thumbnail is a claim the source never made.
  return doc && (doc->loaded_by_codec == NULL ||
      (doc->loaded_by_codec->name != NULL &&
          strcmp(doc->loaded_by_codec->name, "jpeg") == 0));
}

/** Whether item @p i of @p doc is one a thumbnail segment can carry. */
static bool jpeg_thumb_item_ok(const GIMG_Doc * doc, size_t i) {
  if (i == 0u || i >= gimg_doc_item_count(doc)) {
    return false;
  }
  const GIMG_Item * item = gimg_doc_item(doc, i);
  return gimg_item_role(item) == GIMG_ITEM_THUMBNAIL &&
      gimg_item_role_subject(item) == 0u;
}

size_t gimg_jpeg_thumb_item_of(
    const GIMG_Doc * doc, uint32_t tag, size_t index) {
  if (!gimg_jpeg_doc_items_are_thumbnails(doc)) {
    return SIZE_MAX;
  }
  const size_t named =
      gimg_meta_raw_item(gimg_doc_meta_raw(doc), "jpeg", tag, index);
  return named != 0u && jpeg_thumb_item_ok(doc, named - 1u) ? named - 1u
                                                             : SIZE_MAX;
}

/** Whether a JFIF (the document's) or JFXX block names item @p i. */
static bool jpeg_jfif_names(const GIMG_Doc * doc, size_t i) {
  const GIMG_Meta_Raw * raw = gimg_doc_meta_raw(doc);
  if (gimg_meta_raw_item(raw, "jpeg", GIMG_JPEG_RAW_APP0, 0u) == i + 1u) {
    return true;
  }
  const size_t n = gimg_meta_raw_count(raw, "jpeg", GIMG_JPEG_RAW_APP0_JFXX);
  for (size_t k = 0; k < n; k++) {
    if (gimg_meta_raw_item(raw, "jpeg", GIMG_JPEG_RAW_APP0_JFXX, k) == i + 1u) {
      return true;
    }
  }
  return false;
}

size_t gimg_jpeg_exif_thumb_item(const GIMG_Doc * doc) {
  if (!gimg_jpeg_doc_items_are_thumbnails(doc) ||
      gimg_doc_item_count(doc) < 2u) {
    return SIZE_MAX;
  }
  const GIMG_Meta_Raw * raw = gimg_doc_meta_raw(doc);
  size_t exif_size = 0;
  const bool have_exif = gimg_meta_raw_get(raw, "jpeg",
                             GIMG_JPEG_RAW_APP1_EXIF, NULL, &exif_size) ==
          GIMG_OK &&
      exif_size > 6u;
  size_t app0_size = 0;
  const bool have_app0 = gimg_meta_raw_get(raw, "jpeg", GIMG_JPEG_RAW_APP0,
                             NULL, &app0_size) == GIMG_OK &&
      app0_size > 0u;
  // A document with an APP0 and no Exif carries its thumbnails there; no
  // Exif is made up for it.
  if (!have_exif && have_app0) {
    return SIZE_MAX;
  }
  const size_t named =
      gimg_meta_raw_item(raw, "jpeg", GIMG_JPEG_RAW_APP1_EXIF, 0u);
  if (named != 0u) {
    // The Exif block's own thumbnail item, or none when it is gone.
    return jpeg_thumb_item_ok(doc, named - 1u) ? named - 1u : SIZE_MAX;
  }
  // No item came from IFD1: the second item, when no JFIF or JFXX block
  // holds it - one built by hand, or added to a document whose Exif had no
  // thumbnail. Its role is not asked: a hand-built second item has always
  // been the Exif thumbnail, and the role report says what it loses.
  return jpeg_jfif_names(doc, 1u) ? SIZE_MAX : 1u;
}

size_t gimg_jpeg_thumbs_written(const GIMG_Doc * doc, bool app_segments) {
  if (!app_segments || !gimg_jpeg_doc_items_are_thumbnails(doc)) {
    return 0u;
  }
  const size_t n = gimg_doc_item_count(doc);
  const GIMG_Meta_Raw * raw = gimg_doc_meta_raw(doc);
  size_t placed = 0;
  for (size_t i = 1; i < n; i++) {
    bool here = gimg_jpeg_exif_thumb_item(doc) == i ||
        gimg_jpeg_thumb_item_of(doc, GIMG_JPEG_RAW_APP0, 0u) == i;
    const size_t jfxx =
        gimg_meta_raw_count(raw, "jpeg", GIMG_JPEG_RAW_APP0_JFXX);
    for (size_t k = 0; !here && k < jfxx; k++) {
      here = gimg_jpeg_thumb_item_of(doc, GIMG_JPEG_RAW_APP0_JFXX, k) == i;
    }
    placed += here ? 1u : 0u;
  }
  return placed;
}

bool gimg_jpeg_is_interchange_stream(
    const unsigned char * data, size_t size, size_t * end) {
  if (!data || size < 4u || data[0] != 0xFFu || data[1] != 0xD8u) {
    return false;
  }
  unsigned q_defined = 0u;  // bit per quantization table Tq
  unsigned q_wide = 0u;     // bit per Tq whose table has 16-bit elements
  const unsigned char * q_at[4] = {NULL, NULL, NULL, NULL}; // its Pq/Tq byte
  const unsigned char * comp_q[256]; // the one a component's first scan found
  memset(comp_q, 0, sizeof(comp_q));
  unsigned precision = 0u;
  unsigned dc_defined = 0u; // bit per Huffman DC table Th
  unsigned ac_defined = 0u; // bit per Huffman AC table Th
  int frame = -1;           // the SOF marker's low nibble, -1 before one
  unsigned char comp_tq[256];
  bool comp_in_frame[256];
  memset(comp_tq, 0, sizeof(comp_tq));
  memset(comp_in_frame, 0, sizeof(comp_in_frame));
  size_t p = 2u;
  for (;;) {
    // A marker: 0xFF, any number of fill bytes 0xFF (B.1.1.2), the code.
    if (p >= size || data[p] != 0xFFu) {
      return false;
    }
    while (p < size && data[p] == 0xFFu) {
      p++;
    }
    if (p >= size) {
      return false;
    }
    const unsigned char m = data[p++];
    if (m == 0xD9u) { // EOI: the end, once a frame has been coded.
      if (end) {
        *end = p;
      }
      return frame >= 0;
    }
    if (m == 0x01u) {
      continue; // TEM, which stands alone (B.1.1.3).
    }
    // SOI again, RSTn outside a scan, DHP/EXP (hierarchical), DNL, JPG and
    // the reserved codes: none is accounted for here.
    if (m == 0x00u || m == 0xD8u || (m >= 0xD0u && m <= 0xD7u) ||
        m == 0xDEu || m == 0xDFu || m == 0xDCu || m == 0xC8u ||
        (m >= 0x02u && m <= 0xBFu)) {
      return false;
    }
    if (p + 2u > size) {
      return false;
    }
    const size_t len = ((size_t)data[p] << 8) | data[p + 1u];
    if (len < 2u || len > size - p) {
      return false;
    }
    const unsigned char * seg = data + p + 2u;
    const size_t n = len - 2u;
    p += len;
    if (m == 0xDBu) { // DQT (B.2.4.1)
      size_t k = 0;
      while (k < n) {
        const unsigned pq = seg[k] >> 4;
        const unsigned tq = seg[k] & 0x0Fu;
        const size_t body = pq == 0u ? 64u : 128u;
        if (pq > 1u || tq > 3u || n - k - 1u < body) {
          return false;
        }
        q_defined |= 1u << tq;
        q_wide = (q_wide & ~(1u << tq)) | (pq << tq);
        q_at[tq] = seg + k;
        k += 1u + body;
      }
    }
    else if (m == 0xC4u) { // DHT (B.2.4.2)
      size_t k = 0;
      while (k < n) {
        if (n - k < 17u) {
          return false;
        }
        const unsigned tc = seg[k] >> 4;
        const unsigned th = seg[k] & 0x0Fu;
        size_t codes = 0;
        for (size_t i = 1; i <= 16u; i++) {
          codes += seg[k + i];
        }
        if (tc > 1u || th > 3u || codes > 256u || n - k - 17u < codes) {
          return false;
        }
        if (tc == 0u) {
          dc_defined |= 1u << th;
        }
        else {
          ac_defined |= 1u << th;
        }
        k += 17u + codes;
      }
    }
    else if (m >= 0xC0u && m <= 0xCFu && m != 0xC4u && m != 0xCCu) {
      // SOFn (B.2.2). One frame: a second, or a differential one (which
      // only a hierarchical stream has), is not accounted for.
      const unsigned kind = m & 0x0Fu;
      if (frame >= 0 || kind == 5u || kind == 6u || kind == 7u ||
          kind == 13u || kind == 14u || kind == 15u || n < 6u) {
        return false;
      }
      const unsigned y = ((unsigned)seg[1] << 8) | seg[2];
      const unsigned x = ((unsigned)seg[3] << 8) | seg[4];
      const unsigned nf = seg[5];
      if (y == 0u || x == 0u || nf == 0u || n != 6u + 3u * nf) {
        return false;
      }
      for (unsigned i = 0; i < nf; i++) {
        const unsigned char id = seg[6u + 3u * i];
        const unsigned tq = seg[8u + 3u * i];
        if (comp_in_frame[id] || tq > 3u) {
          return false;
        }
        comp_in_frame[id] = true;
        comp_tq[id] = (unsigned char)tq;
      }
      frame = (int)kind;
      precision = seg[0];
    }
    else if (m == 0xDAu) { // SOS (B.2.3)
      if (frame < 0 || n < 1u) {
        return false;
      }
      const unsigned ns = seg[0];
      if (ns == 0u || ns > 4u || n != 4u + 2u * ns) {
        return false;
      }
      const unsigned ss = seg[1u + 2u * ns];
      const unsigned se = seg[2u + 2u * ns];
      const unsigned ah = seg[3u + 2u * ns] >> 4;
      const bool lossless = frame == 3 || frame == 11;
      const bool huffman = frame < 8;
      const bool progressive = frame == 2 || frame == 10;
      for (unsigned i = 0; i < ns; i++) {
        const unsigned char id = seg[1u + 2u * i];
        const unsigned td = seg[2u + 2u * i] >> 4;
        const unsigned ta = seg[2u + 2u * i] & 0x0Fu;
        if (!comp_in_frame[id]) {
          return false;
        }
        if (!lossless) {
          // Installed by the component's scan, of 8-bit elements in an 8-bit
          // frame (B.2.4.1), and not changed between its scans (B.2.2): a
          // reader of the stream otherwise reports damage, and readers part.
          const unsigned tq = comp_tq[id];
          if (!(q_defined & (1u << tq)) ||
              (precision == 8u && (q_wide & (1u << tq)))) {
            return false;
          }
          const unsigned char * q = q_at[tq];
          if (comp_q[id] &&
              ((comp_q[id][0] >> 4) != (q[0] >> 4) ||
                  memcmp(comp_q[id] + 1, q + 1,
                      (q[0] >> 4) ? 128u : 64u) != 0)) {
            return false;
          }
          comp_q[id] = q;
        }
        if (!huffman) {
          continue;
        }
        // What the decoder reads (a DC refinement scan reads no table; a
        // lossless one no AC table).
        bool need_dc = false;
        bool need_ac = false;
        gimg_jpeg_scan_reads_huffman(progressive, ss, se, ah, &need_dc, &need_ac);
        need_ac = need_ac && !lossless;
        if ((need_dc && (td > 3u || !(dc_defined & (1u << td)))) ||
            (need_ac && (ta > 3u || !(ac_defined & (1u << ta))))) {
          return false;
        }
      }
      // The entropy-coded data: up to the next marker that is not a stuffed
      // zero or a restart marker (B.1.1.5, B.2.1).
      for (;;) {
        if (p >= size) {
          return false;
        }
        if (data[p] != 0xFFu) {
          p++;
          continue;
        }
        if (p + 1u >= size) {
          return false;
        }
        const unsigned char next = data[p + 1u];
        if (next == 0x00u || (next >= 0xD0u && next <= 0xD7u)) {
          p += 2u;
        }
        else if (next == 0xFFu) {
          p++; // fill before a marker
        }
        else {
          break;
        }
      }
    }
    // DRI, DAC, COM, APPn and the rest of the miscellaneous segments carry
    // nothing a table check reads.
  }
}

/** One marker segment of a stream, as jpeg_seg_next() reads it. */
typedef struct {
  unsigned char marker;
  size_t start;     ///< The segment's first 0xFF (after fill bytes).
  size_t pay;       ///< Its payload (after the length); start + 2 for none.
  size_t pay_len;   ///< Its payload's length; 0 for SOI and EOI.
  size_t ecs_start; ///< An SOS's entropy-coded data, [ecs_start, ecs_end),
  size_t ecs_end;   ///< without the fill bytes before the next marker.
  size_t next;      ///< Where the next segment's marker (or fill) begins.
} jpeg_seg_t;

/**
 * The segment at @p p of @p data: a marker (after any fill bytes), its
 * payload when it has a length, and for an SOS its entropy-coded data up to
 * the next marker that is not a stuffed zero or a restart marker. SOI and
 * EOI have no payload. False on what is not a marker, a segment past the
 * end, a TEM, or a restart marker outside a scan.
 */
static bool jpeg_seg_next(const unsigned char * data, size_t size, size_t p,
    jpeg_seg_t * s) {
  memset(s, 0, sizeof(*s));
  if (p >= size || data[p] != 0xFFu) {
    return false;
  }
  while (p + 1u < size && data[p + 1u] == 0xFFu) {
    p++;
  }
  if (p + 1u >= size) {
    return false;
  }
  s->start = p;
  s->marker = data[p + 1u];
  p += 2u;
  if (s->marker == 0xD8u || s->marker == 0xD9u) {
    s->pay = p;
    s->next = p;
    return true;
  }
  if (s->marker == 0x00u || s->marker == 0x01u ||
      (s->marker >= 0xD0u && s->marker <= 0xD7u) || p + 2u > size) {
    return false;
  }
  const size_t len = ((size_t)data[p] << 8) | data[p + 1u];
  if (len < 2u || len > size - p) {
    return false;
  }
  s->pay = p + 2u;
  s->pay_len = len - 2u;
  p += len;
  if (s->marker == 0xDAu) {
    s->ecs_start = p;
    for (;;) {
      if (p + 1u >= size) {
        return false;
      }
      if (data[p] != 0xFFu) {
        p++;
        continue;
      }
      const unsigned char next = data[p + 1u];
      if (next == 0x00u || (next >= 0xD0u && next <= 0xD7u)) {
        p += 2u;
      }
      else if (next == 0xFFu) {
        p++;
      }
      else {
        break;
      }
    }
    size_t e = p;
    while (e > s->ecs_start && data[e - 1u] == 0xFFu) {
      e--; // fill before the marker (an ECS byte 0xFF is always stuffed)
    }
    s->ecs_end = e;
  }
  s->next = p;
  return true;
}

/** A Huffman table's definition: its 16 counts and its values. */
typedef struct {
  const unsigned char * def; ///< NULL when none
  size_t len;                ///< 16 + the number of values
} jpeg_huff_def_t;

static bool jpeg_huff_def_eq(jpeg_huff_def_t a, jpeg_huff_def_t b) {
  return a.def && b.def && a.len == b.len && memcmp(a.def, b.def, a.len) == 0;
}

/** Walk the tables of a DHT payload into @p defs ([class][Th]). */
static bool jpeg_dht_read(const unsigned char * seg, size_t n,
    jpeg_huff_def_t defs[2][4]) {
  size_t k = 0;
  while (k < n) {
    if (n - k < 17u) {
      return false;
    }
    const unsigned tc = seg[k] >> 4;
    const unsigned th = seg[k] & 0x0Fu;
    size_t codes = 0;
    for (size_t i = 1; i <= 16u; i++) {
      codes += seg[k + i];
    }
    if (tc > 1u || th > 3u || codes > 256u || n - k - 17u < codes) {
      return false;
    }
    defs[tc][th].def = seg + k + 1u;
    defs[tc][th].len = 16u + codes;
    k += 17u + codes;
  }
  return true;
}

GIMG_NODISCARD GIMG_Result gimg_jpeg_supply_tables(
    const GIMG_Allocator * alloc, const unsigned char * data, size_t size,
    unsigned char ** out, size_t * out_size, bool * supplied) {
  if (!data || !out || !out_size || !supplied) {
    return GIMG_ERR_INTERNAL;
  }
  *out = NULL;
  *out_size = 0;
  *supplied = false;
  alloc = gimg_alloc_or_default(alloc);
  if (size < 4u || data[0] != 0xFFu || data[1] != 0xD8u) {
    return GIMG_ERR_CORRUPT;
  }
  // First pass: the frame, how many scans, and the last definition of each
  // table (what a decoder that reads the whole header holds at the end).
  jpeg_huff_def_t last[2][4];
  memset(last, 0, sizeof(last));
  int kind = -1;
  unsigned scans = 0;
  size_t end = 0;
  for (size_t p = 2u;;) {
    jpeg_seg_t sg;
    if (!jpeg_seg_next(data, size, p, &sg) || sg.marker == 0xD8u) {
      return GIMG_ERR_CORRUPT;
    }
    if (sg.marker == 0xD9u) {
      end = sg.next;
      break;
    }
    const unsigned char * pay = data + sg.pay;
    if (sg.marker == 0xC4u) {
      if (!jpeg_dht_read(pay, sg.pay_len, last)) {
        return GIMG_ERR_CORRUPT;
      }
    }
    else if (sg.marker >= 0xC0u && sg.marker <= 0xCFu && sg.marker != 0xC8u &&
        sg.marker != 0xCCu) {
      if (kind >= 0 || sg.pay_len < 9u) {
        return GIMG_ERR_CORRUPT;
      }
      kind = sg.marker & 0x0F;
    }
    else if (sg.marker == 0xDAu) {
      if (kind < 0 || sg.pay_len < 1u) {
        return GIMG_ERR_CORRUPT;
      }
      scans++;
    }
    p = sg.next;
  }
  if (kind < 0 || scans == 0u) {
    return GIMG_ERR_CORRUPT;
  }
  // Huffman coded: SOF0-3. A lossless frame (SOF3) reads DC tables only.
  const bool huffman = kind >= 0 && kind <= 3;
  // Room for the stream and, before each scan, a DHT of up to eight tables.
  size_t room = 0;
  if (!gcu_safe_mul_size((size_t)scans, 4u + 8u * 273u, &room) ||
      !gcu_safe_add_size(room, end, &room)) {
    return GIMG_ERR_LIMIT;
  }
  unsigned char * o = (unsigned char *)gimg_malloc(alloc, room);
  if (!o) {
    return GIMG_ERR_OOM;
  }
  size_t on = 0;
  if (!huffman) {
    // Arithmetic conditioning has defaults T.81 itself gives (F.1.4.4.1.4,
    // F.1.4.4.2.1), so nothing is left to a reader.
    memcpy(o, data, end);
    *out = o;
    *out_size = end;
    return GIMG_OK;
  }
  const bool progressive = kind == 2;
  const bool lossless = kind == 3;
  jpeg_huff_def_t cur[2][4];
  memset(cur, 0, sizeof(cur));
  o[on++] = 0xFFu;
  o[on++] = 0xD8u;
  for (size_t p = 2u;;) {
    jpeg_seg_t sg;
    if (!jpeg_seg_next(data, size, p, &sg)) {
      gimg_free(alloc, o);
      return GIMG_ERR_INTERNAL; // read once already
    }
    if (sg.marker == 0xD9u) {
      o[on++] = 0xFFu;
      o[on++] = 0xD9u;
      break;
    }
    const unsigned char * pay = data + sg.pay;
    if (sg.marker == 0xC4u) {
      (void)jpeg_dht_read(pay, sg.pay_len, cur);
    }
    else if (sg.marker == 0xDAu) {
      const unsigned ns = pay[0];
      if (ns == 0u || ns > 4u || sg.pay_len != 4u + 2u * ns) {
        gimg_free(alloc, o);
        return GIMG_ERR_CORRUPT;
      }
      const unsigned ss = pay[1u + 2u * ns];
      const unsigned se = pay[2u + 2u * ns];
      const unsigned ah = pay[3u + 2u * ns] >> 4;
      bool reads_dc = false;
      bool reads_ac = false;
      gimg_jpeg_scan_reads_huffman(progressive, ss, se, ah, &reads_dc, &reads_ac);
      reads_ac = reads_ac && !lossless; // Ta is zero there (B.2.3)
      // The DHT this scan needs, built in place after its marker and length.
      const size_t dht_at = on;
      size_t dn = 4u;
      for (unsigned i = 0; i < ns; i++) {
        const unsigned ids[2] = {pay[2u + 2u * i] >> 4, pay[2u + 2u * i] & 0x0Fu};
        const bool reads[2] = {reads_dc, reads_ac};
        for (unsigned c = 0; c < 2u; c++) {
          if (!reads[c]) {
            continue;
          }
          const unsigned id = ids[c];
          if (id > 3u) {
            gimg_free(alloc, o);
            return GIMG_ERR_CORRUPT;
          }
          // The decoder's one rule: installed before the scan, else Annex
          // K's by class and number, else (numbers 2 and 3) the stream's
          // later definition.
          jpeg_huff_def_t used = {NULL, 0};
          switch (gimg_jpeg_huff_source(cur[c][id].def != NULL,
              last[c][id].def != NULL, c, id)) {
          case GIMG_JPEG_HUFF_IN_FORCE:
            continue;
          case GIMG_JPEG_HUFF_LATER:
            used = last[c][id];
            break;
          case GIMG_JPEG_HUFF_ANNEX_K: {
            size_t n = 0;
            const unsigned char * k = gimg_jpeg_annex_k_table(c, id, &n);
            used.def = k + 1u; // past Tc/Th, as jpeg_dht_read() holds one
            used.len = n - 1u;
            break;
          }
          case GIMG_JPEG_HUFF_NONE:
          default:
            gimg_free(alloc, o); // the decoder refuses this scan
            return GIMG_ERR_CORRUPT;
          }
          o[dht_at + dn++] = (unsigned char)((c << 4) | id);
          memcpy(o + dht_at + dn, used.def, used.len);
          dn += used.len;
          cur[c][id] = used;
          *supplied = true;
        }
      }
      if (dn > 4u) {
        o[dht_at] = 0xFFu;
        o[dht_at + 1u] = 0xC4u;
        o[dht_at + 2u] = (unsigned char)((dn - 2u) >> 8);
        o[dht_at + 3u] = (unsigned char)(dn - 2u);
        on += dn;
      }
    }
    // The segment as it is (an SOS with its entropy-coded data).
    const size_t to = sg.marker == 0xDAu ? sg.ecs_end : sg.pay + sg.pay_len;
    memcpy(o + on, data + sg.start, to - sg.start);
    on += to - sg.start;
    p = sg.next;
  }
  *out = o;
  *out_size = on;
  return GIMG_OK;
}

bool gimg_jpeg_tn2_strips_geometry(const gimg_exif_tiff_jpeg_parts_t * parts,
    uint32_t n, const uint32_t * w, const uint32_t * h) {
  if (!parts || n == 0u || !w || !h) {
    return false;
  }
  const uint32_t rows = parts->rows_per_strip != 0u ? parts->rows_per_strip
                                                     : h[0];
  uint64_t total = 0;
  for (uint32_t k = 0; k < n; k++) {
    if (w[k] == 0u || h[k] == 0u || w[k] != w[0] ||
        (parts->width != 0u && w[k] != parts->width)) {
      return false;
    }
    if (n > 1u && (k + 1u < n ? h[k] != rows : h[k] > rows)) {
      return false;
    }
    total += h[k];
  }
  return parts->length == 0u || total == parts->length;
}

/** What gimg_jpeg_tn2_stream() needs of one strip's stream to join it. */
typedef struct {
  const unsigned char * sof; ///< The frame header's payload.
  size_t sof_len;
  unsigned char sof_marker;
  size_t sof_y_at;           ///< Offset of its Y field in the stream.
  const unsigned char * sos; ///< The scan header's payload.
  size_t sos_len;
  size_t sos_start;          ///< Offset of the SOS marker.
  size_t ecs_start, ecs_end;
  const unsigned char * q[4]; ///< The quantization table in force per Tq.
  size_t q_len[4];
  jpeg_huff_def_t huff[2][4];
  unsigned char dac[2][4];   ///< Arithmetic conditioning in force.
  unsigned restart;          ///< The restart interval in force at the scan.
} jpeg_strip_frame_t;

/** Read @p data as one frame of one scan for joining. */
static bool jpeg_strip_frame(const unsigned char * data, size_t size,
    jpeg_strip_frame_t * f) {
  memset(f, 0, sizeof(*f));
  for (unsigned t = 0; t < 4u; t++) {
    f->dac[0][t] = 0x10u; // F.1.4.4.1.4: L = 0, U = 1
    f->dac[1][t] = 5u;    // and Kx = 5
  }
  if (size < 4u || data[0] != 0xFFu || data[1] != 0xD8u) {
    return false;
  }
  for (size_t p = 2u;;) {
    jpeg_seg_t sg;
    if (!jpeg_seg_next(data, size, p, &sg) || sg.marker == 0xD8u) {
      return false;
    }
    const unsigned char * pay = data + sg.pay;
    const size_t n = sg.pay_len;
    if (sg.marker == 0xD9u) {
      return f->sos != NULL;
    }
    if (f->sos) {
      return false; // a second scan, or anything between the scan and EOI
    }
    if (sg.marker == 0xDBu) {
      for (size_t k = 0; k < n;) {
        const unsigned pq = pay[k] >> 4;
        const unsigned tq = pay[k] & 0x0Fu;
        const size_t body = pq == 0u ? 64u : 128u;
        if (pq > 1u || tq > 3u || n - k - 1u < body) {
          return false;
        }
        f->q[tq] = pay + k;
        f->q_len[tq] = 1u + body;
        k += 1u + body;
      }
    }
    else if (sg.marker == 0xC4u) {
      if (!jpeg_dht_read(pay, n, f->huff)) {
        return false;
      }
    }
    else if (sg.marker == 0xCCu) { // DAC
      if (n % 2u != 0u) {
        return false;
      }
      for (size_t k = 0; k < n; k += 2u) {
        const unsigned tc = pay[k] >> 4;
        const unsigned tb = pay[k] & 0x0Fu;
        if (tc > 1u || tb > 3u) {
          return false;
        }
        f->dac[tc][tb] = pay[k + 1u];
      }
    }
    else if (sg.marker == 0xDDu) { // DRI
      if (n != 2u) {
        return false;
      }
      f->restart = ((unsigned)pay[0] << 8) | pay[1];
    }
    else if (sg.marker == 0xC0u || sg.marker == 0xC1u || sg.marker == 0xC9u) {
      if (f->sof || n < 6u || n != 6u + 3u * (size_t)pay[5]) {
        return false;
      }
      f->sof = pay;
      f->sof_len = n;
      f->sof_marker = sg.marker;
      f->sof_y_at = sg.pay + 1u;
    }
    else if (sg.marker == 0xDAu) {
      if (!f->sof || n < 1u || n != 4u + 2u * (size_t)pay[0]) {
        return false;
      }
      f->sos = pay;
      f->sos_len = n;
      f->sos_start = sg.start;
      f->ecs_start = sg.ecs_start;
      f->ecs_end = sg.ecs_end;
    }
    else if ((sg.marker >= 0xC0u && sg.marker <= 0xCFu) ||
        sg.marker == 0xDCu || sg.marker == 0xDEu || sg.marker == 0xDFu) {
      return false; // another process, DNL, DHP, EXP
    }
    p = sg.next;
  }
}

/**
 * @p n strips' streams (@p s, @p len), each supplied with its tables, as one
 * frame: the first's header with the whole height, a restart interval of one
 * strip's MCUs, and each strip's entropy-coded data behind a restart marker.
 * *@p out NULL (and GIMG_OK) when they cannot be joined so.
 */
GIMG_NODISCARD static GIMG_Result jpeg_join_strips(
    const GIMG_Allocator * alloc, const gimg_exif_tiff_jpeg_parts_t * parts,
    uint32_t n, unsigned char * const * s, const size_t * len,
    unsigned char ** out, size_t * out_size, bool * subsampled) {
  *out = NULL;
  *out_size = 0;
  jpeg_strip_frame_t f0;
  if (!jpeg_strip_frame(s[0], len[0], &f0)) {
    return GIMG_OK;
  }
  const unsigned nf = f0.sof[5];
  const unsigned ns = f0.sos[0];
  if (nf == 0u || nf > 4u || f0.sof_len != 6u + 3u * nf || ns != nf ||
      f0.restart != 0u) {
    return GIMG_OK; // one scan over every component, no restarts
  }
  unsigned hmax = 1u;
  unsigned vmax = 1u;
  for (unsigned i = 0; i < nf; i++) {
    const unsigned hv = f0.sof[7u + 3u * i];
    hmax = (hv >> 4) > hmax ? (hv >> 4) : hmax;
    vmax = (hv & 0x0Fu) > vmax ? (hv & 0x0Fu) : vmax;
    if ((hv >> 4) == 0u || (hv & 0x0Fu) == 0u) {
      return GIMG_OK;
    }
  }
  for (unsigned i = 0; i < nf; i++) {
    const unsigned hv = f0.sof[7u + 3u * i];
    *subsampled = *subsampled || (hv >> 4) != hmax || (hv & 0x0Fu) != vmax;
  }
  // T.81 A.2: a scan of one component has MCUs of one block.
  const unsigned mcu_w = nf == 1u ? 8u : 8u * hmax;
  const unsigned mcu_h = nf == 1u ? 8u : 8u * vmax;
  const unsigned x = ((unsigned)f0.sof[3] << 8) | f0.sof[4];
  uint32_t w[GIMG_JPEG_MAX_TN2_STRIPS];
  uint32_t h[GIMG_JPEG_MAX_TN2_STRIPS];
  if (n > GIMG_JPEG_MAX_TN2_STRIPS) {
    return GIMG_OK;
  }
  uint32_t total = 0;
  for (uint32_t k = 0; k < n; k++) {
    jpeg_strip_frame_t f;
    if (!jpeg_strip_frame(s[k], len[k], &f) || f.restart != 0u ||
        f.sof_marker != f0.sof_marker || f.sof_len != f0.sof_len ||
        f.sof[0] != f0.sof[0] || memcmp(f.sof + 3, f0.sof + 3, f0.sof_len - 3u) != 0 ||
        f.sos_len != f0.sos_len || memcmp(f.sos, f0.sos, f0.sos_len) != 0) {
      return GIMG_OK;
    }
    w[k] = x;
    h[k] = ((uint32_t)f.sof[1] << 8) | f.sof[2];
    if (h[k] == 0u || (k + 1u < n && h[k] % mcu_h != 0u)) {
      return GIMG_OK; // DNL, or a seam inside an MCU row
    }
    total += h[k];
    // The same tables in force for every component the scan codes.
    for (unsigned i = 0; i < ns; i++) {
      const unsigned char id = f0.sos[1u + 2u * i];
      const unsigned td = f0.sos[2u + 2u * i] >> 4;
      const unsigned ta = f0.sos[2u + 2u * i] & 0x0Fu;
      unsigned tq = 4u;
      for (unsigned c = 0; c < nf; c++) {
        if (f0.sof[6u + 3u * c] == id) {
          tq = f0.sof[8u + 3u * c];
        }
      }
      if (tq > 3u || td > 3u || ta > 3u || !f.q[tq] || !f0.q[tq] ||
          f.q_len[tq] != f0.q_len[tq] ||
          memcmp(f.q[tq], f0.q[tq], f0.q_len[tq]) != 0) {
        return GIMG_OK;
      }
      if (f0.sof_marker == 0xC9u) {
        if (f.dac[0][td] != f0.dac[0][td] || f.dac[1][ta] != f0.dac[1][ta]) {
          return GIMG_OK;
        }
      }
      else if (!jpeg_huff_def_eq(f.huff[0][td], f0.huff[0][td]) ||
          !jpeg_huff_def_eq(f.huff[1][ta], f0.huff[1][ta])) {
        return GIMG_OK;
      }
    }
  }
  if (!gimg_jpeg_tn2_strips_geometry(parts, n, w, h) || total > 0xFFFFu) {
    return GIMG_OK;
  }
  const uint32_t interval = ((x + mcu_w - 1u) / mcu_w) * (h[0] / mcu_h);
  if (interval == 0u || interval > 0xFFFFu) {
    return GIMG_OK;
  }
  // The first strip's header up to its scan (any DRI left out), a DRI, the
  // scan header, each strip's data behind RSTn, EOI.
  size_t room = f0.sos_start + 6u + 4u + f0.sos_len + 2u;
  for (uint32_t k = 0; k < n; k++) {
    jpeg_strip_frame_t f;
    (void)jpeg_strip_frame(s[k], len[k], &f);
    room += (f.ecs_end - f.ecs_start) + 2u;
  }
  unsigned char * o = (unsigned char *)gimg_malloc(alloc, room);
  if (!o) {
    return GIMG_ERR_OOM;
  }
  size_t on = 0;
  o[on++] = 0xFFu;
  o[on++] = 0xD8u;
  for (size_t p = 2u; p < f0.sos_start;) {
    jpeg_seg_t sg;
    if (!jpeg_seg_next(s[0], len[0], p, &sg)) {
      gimg_free(alloc, o);
      return GIMG_ERR_INTERNAL;
    }
    if (sg.marker != 0xDDu) {
      const size_t seg_at = on;
      memcpy(o + on, s[0] + sg.start, sg.pay + sg.pay_len - sg.start);
      on += sg.pay + sg.pay_len - sg.start;
      if (sg.pay + 1u == f0.sof_y_at) { // the frame header: its height
        const size_t y_at = seg_at + (f0.sof_y_at - sg.start);
        o[y_at] = (unsigned char)(total >> 8);
        o[y_at + 1u] = (unsigned char)total;
      }
    }
    p = sg.next;
  }
  const unsigned char dri[6] = {0xFFu, 0xDDu, 0x00u, 0x04u,
      (unsigned char)(interval >> 8), (unsigned char)interval};
  memcpy(o + on, dri, sizeof(dri));
  on += sizeof(dri);
  memcpy(o + on, s[0] + f0.sos_start, f0.ecs_start - f0.sos_start);
  on += f0.ecs_start - f0.sos_start;
  for (uint32_t k = 0; k < n; k++) {
    jpeg_strip_frame_t f;
    (void)jpeg_strip_frame(s[k], len[k], &f);
    if (k > 0u) {
      o[on++] = 0xFFu;
      o[on++] = (unsigned char)(0xD0u + ((k - 1u) & 7u));
    }
    memcpy(o + on, s[k] + f.ecs_start, f.ecs_end - f.ecs_start);
    on += f.ecs_end - f.ecs_start;
  }
  o[on++] = 0xFFu;
  o[on++] = 0xD9u;
  *out = o;
  *out_size = on;
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_jpeg_tn2_stream(const GIMG_Allocator * alloc,
    const void * tiff, size_t tiff_size, unsigned char ** out,
    size_t * out_size, gimg_jpeg_tn2_how_t * how) {
  if (!tiff || !out || !out_size || !how) {
    return GIMG_ERR_INTERNAL;
  }
  *out = NULL;
  *out_size = 0;
  memset(how, 0, sizeof(*how));
  alloc = gimg_alloc_or_default(alloc);
  gimg_exif_tiff_jpeg_parts_t parts;
  GIMG_Result r = gimg_exif_tiff_jpeg_parts(tiff, tiff_size, &parts);
  if (r != GIMG_OK || !parts.compression_7 || parts.strip_count == 0u ||
      parts.strip_count > GIMG_JPEG_MAX_TN2_STRIPS) {
    return r == GIMG_ERR_OOM ? r : GIMG_OK;
  }
  const uint32_t n = parts.strip_count;
  unsigned char * streams[GIMG_JPEG_MAX_TN2_STRIPS];
  size_t lens[GIMG_JPEG_MAX_TN2_STRIPS];
  memset(streams, 0, sizeof(streams));
  memset(lens, 0, sizeof(lens));
  bool whole = true;
  for (uint32_t k = 0; k < n && whole; k++) {
    const unsigned char * strip = NULL;
    size_t strip_len = 0;
    if (gimg_exif_tiff_jpeg_strip(&parts, tiff, tiff_size, k, &strip,
            &strip_len) != GIMG_OK) {
      whole = false;
      break;
    }
    // The strip by itself where it is complete; else as a reader joins it
    // to JPEGTables.
    size_t end = 0;
    void * base = NULL;
    size_t base_len = 0;
    if (gimg_jpeg_is_interchange_stream(strip, strip_len, &end)) {
      base_len = end;
      base = gimg_malloc(alloc, end);
      r = base ? GIMG_OK : GIMG_ERR_OOM;
      if (base) {
        memcpy(base, strip, end);
      }
    }
    else {
      r = gimg_exif_tiff_jpeg_join(alloc, strip, strip_len, parts.tables,
          parts.tables_len, &base, &base_len);
    }
    bool supplied = false;
    if (r == GIMG_OK) {
      r = gimg_jpeg_supply_tables(alloc, (const unsigned char *)base,
          base_len, &streams[k], &lens[k], &supplied);
    }
    gimg_free(alloc, base);
    if (r == GIMG_ERR_OOM) {
      break;
    }
    if (r != GIMG_OK || !gimg_jpeg_is_interchange_stream(streams[k], lens[k],
                            &end) || end != lens[k]) {
      r = GIMG_OK;
      whole = false;
      break;
    }
    how->supplied = how->supplied || supplied;
  }
  if (r == GIMG_OK && whole) {
    if (n == 1u) {
      *out = streams[0];
      *out_size = lens[0];
      streams[0] = NULL;
      how->strips = 1u;
    }
    else {
      r = jpeg_join_strips(alloc, &parts, n, streams, lens, out, out_size,
          &how->subsampled);
      if (r == GIMG_OK && *out) {
        size_t end = 0;
        if (!gimg_jpeg_is_interchange_stream(*out, *out_size, &end) ||
            end != *out_size) {
          gimg_free(alloc, *out);
          *out = NULL;
          *out_size = 0;
        }
        else {
          how->strips = n;
        }
      }
    }
  }
  for (uint32_t k = 0; k < n; k++) {
    gimg_free(alloc, streams[k]);
  }
  if (!*out) {
    memset(how, 0, sizeof(*how));
  }
  return r == GIMG_ERR_OOM ? r : GIMG_OK;
}
