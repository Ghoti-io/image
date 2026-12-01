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
 * two cannot disagree about which items reach the file.
 */

#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../../container/doc_internal.h"
#include "../../meta/meta_internal.h"
#include "../codec_internal.h"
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
        if (!lossless && !(q_defined & (1u << comp_tq[id]))) {
          return false;
        }
        if (!huffman) {
          continue;
        }
        bool need_dc = false;
        bool need_ac = false;
        if (lossless) {
          need_dc = true;
        }
        else if (!progressive) {
          need_dc = true;
          need_ac = true;
        }
        else if (ss == 0u) {
          need_dc = ah == 0u; // a DC refinement scan reads no table
        }
        else {
          need_ac = true;
        }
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
