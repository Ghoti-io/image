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
 * A document's XMP as one packet, whatever format it came in
 * (gimg_meta_raw_xmp(), gimg_meta_raw_xmp_copy()).
 */

#include <ghoti.io/image/macros.h>

#include <ghoti.io/image/meta.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../codec/jpeg/jpeg_internal.h"
#include "../codec/png/png_internal.h"
#include "../codec/tiff/tiff_internal.h"
#include "../codec/webp/webp_internal.h"
#include "../core/alloc_internal.h"
#include "md5_internal.h"
#include "meta_internal.h"
#include "xmp_internal.h"

/** Where a packet may be, in the order a document is searched. */
typedef struct {
  const char * format_id;
  uint32_t id;
} xmp_source_t;

static const xmp_source_t xmp_sources[] = {
    {"jpeg", GIMG_JPEG_RAW_APP1_XMP},
    {"png", GIMG_PNG_RAW_XMP},
    {"tiff", GIMG_TIFF_TAG_XMP},
    {"webp", GIMG_WEBP_XMP},
};

#define XMP_SOURCE_COUNT (sizeof(xmp_sources) / sizeof(xmp_sources[0]))

/** The first block of this format id and id with any bytes, or NULL. */
static const gimg_meta_raw_block_t * xmp_block(
    const GIMG_Meta_Raw * raw, const char * format_id, uint32_t id) {
  for (size_t i = 0; i < raw->count; i++) {
    const gimg_meta_raw_block_t * b = &raw->blocks[i];
    if (b->tag_or_chunk_id == id && b->size > 0u && b->data &&
        strcmp(b->format_id, format_id) == 0) {
      return b;
    }
  }
  return NULL;
}

static GIMG_Result xmp_copy_bytes(const GIMG_Allocator * alloc,
    const unsigned char * data, size_t size, unsigned char ** out,
    size_t * out_len) {
  unsigned char * p = (unsigned char *)gimg_malloc(alloc, size);
  if (!p) {
    return GIMG_ERR_OOM;
  }
  memcpy(p, data, size);
  *out = p;
  *out_len = size;
  return GIMG_OK;
}

/**
 * A JPEG's packet: the main one, joined to the extended part when there is
 * one and it is the one the main packet names (Part 3, 1.1.3.1: a reader
 * "must incorporate only ExtendedXMP blocks whose GUID matches"); a JPEG load
 * keeps only such a part, so a mismatch is a caller's own blocks, and the
 * main packet is then the whole of the XMP.
 */
static GIMG_Result xmp_from_jpeg(const GIMG_Allocator * alloc,
    const GIMG_Meta_Raw * raw, const gimg_meta_raw_block_t * main_block,
    unsigned char ** out, size_t * out_len) {
  // The block is the APP1 segment's payload: the namespace signature, then
  // the packet. One without the signature (a caller's) is taken as a packet.
  const unsigned char * packet = (const unsigned char *)main_block->data;
  size_t packet_len = main_block->size;
  if (packet_len >= GIMG_JPEG_XMP_SIGNATURE_LEN &&
      memcmp(packet, GIMG_JPEG_XMP_SIGNATURE, GIMG_JPEG_XMP_SIGNATURE_LEN) ==
          0) {
    packet += GIMG_JPEG_XMP_SIGNATURE_LEN;
    packet_len -= GIMG_JPEG_XMP_SIGNATURE_LEN;
  }
  if (packet_len == 0u) {
    return GIMG_ERR_UNSUPPORTED; // A signature and nothing after it.
  }
  const gimg_meta_raw_block_t * ext =
      xmp_block(raw, "jpeg", GIMG_JPEG_RAW_APP1_XMP_EXTENDED);
  if (!ext) {
    return xmp_copy_bytes(alloc, packet, packet_len, out, out_len);
  }
  char guid[33];
  bool found = false;
  GIMG_Result r = gimg_xmp_extended_guid(packet, packet_len, guid, &found);
  if (r != GIMG_OK) {
    return r; // The main packet is not a tree: nothing names the part.
  }
  char digest[33];
  gimg_md5_hex(ext->data, ext->size, digest);
  bool match = found;
  for (size_t i = 0; match && i < 32u; i++) {
    char a = guid[i], b = digest[i];
    a = (char)(a >= 'a' && a <= 'f' ? a - 'a' + 'A' : a);
    b = (char)(b >= 'a' && b <= 'f' ? b - 'a' + 'A' : b);
    match = a == b;
  }
  if (!match) {
    return xmp_copy_bytes(alloc, packet, packet_len, out, out_len);
  }
  return gimg_xmp_merge(alloc, packet, packet_len,
      (const unsigned char *)ext->data, ext->size, out, out_len);
}

GIMG_NODISCARD GIMG_Result gimg_meta_raw_xmp_copy(const GIMG_Allocator * alloc,
    const GIMG_Meta_Raw * raw, const char * prefer, unsigned char ** out,
    size_t * out_len) {
  if (!out || !out_len) {
    return GIMG_ERR_INTERNAL;
  }
  *out = NULL;
  *out_len = 0;
  if (!raw) {
    return GIMG_ERR_UNSUPPORTED;
  }
  alloc = gimg_alloc_or_default(alloc);
  // The preferred format first, then the rest in order.
  for (int pass = 0; pass < 2; pass++) {
    for (size_t k = 0; k < XMP_SOURCE_COUNT; k++) {
      const bool preferred =
          prefer && strcmp(prefer, xmp_sources[k].format_id) == 0;
      if ((pass == 0) != preferred) {
        continue;
      }
      const gimg_meta_raw_block_t * b =
          xmp_block(raw, xmp_sources[k].format_id, xmp_sources[k].id);
      if (!b) {
        continue;
      }
      if (strcmp(xmp_sources[k].format_id, "jpeg") == 0) {
        return xmp_from_jpeg(alloc, raw, b, out, out_len);
      }
      return xmp_copy_bytes(
          alloc, (const unsigned char *)b->data, b->size, out, out_len);
    }
  }
  return GIMG_ERR_UNSUPPORTED;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_meta_raw_xmp(
    const GIMG_Meta_Raw * raw, void * data, size_t * size) {
  if (!raw || !size) {
    return GIMG_ERR_INVALID;
  }
  unsigned char * packet = NULL;
  size_t n = 0;
  const GIMG_Result r =
      gimg_meta_raw_xmp_copy(raw->allocator, raw, NULL, &packet, &n);
  if (r != GIMG_OK) {
    return r;
  }
  const size_t capacity = *size;
  *size = n;
  GIMG_Result out = GIMG_OK;
  if (data) {
    if (capacity < n) {
      out = GIMG_ERR_LIMIT;
    }
    else {
      memcpy(data, packet, n);
    }
  }
  gimg_free(gimg_alloc_or_default(raw->allocator), packet);
  return out;
}
