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
 * Exif (eXIf / TIFF-IFD) parse, strip GPS, and normalize.
 *
 * - Parse: read orientation (and other tags) from IFD0 for metadata common.
 * - STRIP_GPS: remove only the GPS IFD (tag 0x8825) and its payload;
 * re-serialize the rest so non-GPS Exif (orientation, datetime, etc.) is
 * preserved. Used by GIMG_META_STRIP_GPS on save.
 * - NORMALIZE_EXIF: copy blob and set orientation tag to 1 (normal) if present;
 *   used by GIMG_META_NORMALIZE_EXIF so saved eXIf has canonical orientation.
 */

#include <stdbool.h>
#include <string.h>

#include <ghoti.io/image/macros.h>
#include "../core/alloc_internal.h"
#include "exif_internal.h"

// Minimum size: TIFF header (8) + IFD at least 2 + 0 entries + 4 = 14.
#define GIMG_EXIF_MIN_SIZE 14u

/**
 * Does a run of @a length bytes at @a offset lie inside a buffer of @a size?
 *
 * Both the offset and the entry count come out of the file, and an IFD offset
 * is a full 32 bits. Adding them in 32-bit arithmetic lets a large offset wrap
 * to a small one and pass a bounds test it should fail - which is how a
 * crafted offset reached a long way past the end of the buffer and segfaulted
 * in read_u16. uint64_t holds every sum these callers can form (an offset
 * below 2^32 plus at most 65535 entries of twelve bytes), so nothing wraps.
 */
static bool exif_region_fits(uint64_t offset, uint64_t length, size_t size) {
  return offset + length <= (uint64_t)size;
}

static uint16_t read_u16(const unsigned char * p, int little) {
  if (little) {
    return (uint16_t)(p[0] | (p[1] << 8));
  }
  return (uint16_t)((p[0] << 8) | p[1]);
}

static uint32_t read_u32(const unsigned char * p, int little) {
  // Each byte is widened before it is shifted.  An unsigned char promotes to
  // int, so p[x] << 24 is a signed shift, and 255 << 24 does not fit an int:
  // that is undefined behavior, not merely a wrap, and every one of the four
  // fuzz harnesses reported it - any file with 0xFF in the top byte of any
  // 32-bit EXIF field reaches here, which includes every EXIF block a fuzzer
  // has touched.  The value produced is the same on any compiler anyone uses;
  // what changes is that the arithmetic is now defined.  read_u16 needs no
  // such care: its widest shift is 255 << 8, which fits.
  if (little) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
        ((uint32_t)p[3] << 24);
  }
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
      ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/**
 * Read a TIFF header's byte-order mark and magic number, together.
 *
 * TIFF 6.0 section 2 gives the first two bytes exactly two legal values, "II"
 * for little-endian and "MM" for big-endian, and the 16-bit 42 that follows is
 * written in *that* order - 2A 00 one way round, 00 2A the other.
 *
 * Every entry point here used to test the magic before establishing the order,
 * and test it only in its little-endian spelling, which rejected every
 * big-endian file at the door however carefully the code below carried the
 * flag around. The two questions are one question and are answered here once.
 *
 * A mark that is neither "II" nor "MM" is refused rather than assumed. The
 * old code treated anything that was not "II" as big-endian, so a garbage mark
 * followed by the little-endian spelling of 42 was accepted and then had every
 * one of its fields read backwards.
 *
 * @return false if this is not a TIFF header; otherwise true, with @p out_le
 *   set to 1 for little-endian and 0 for big-endian.
 */
static bool exif_read_header(const unsigned char * h, int * out_le) {
  int le;
  if (h[0] == 0x49u && h[1] == 0x49u) {
    le = 1; // "II"
  }
  else if (h[0] == 0x4Du && h[1] == 0x4Du) {
    le = 0; // "MM"
  }
  else {
    return false;
  }
  if (read_u16(h + 2, le) != 42u) {
    return false;
  }
  *out_le = le;
  return true;
}

static void write_u16(unsigned char * p, uint16_t v, int little) {
  if (little) {
    p[0] = (unsigned char)(v);
    p[1] = (unsigned char)(v >> 8);
  }
  else {
    p[0] = (unsigned char)(v >> 8);
    p[1] = (unsigned char)(v);
  }
}

static void write_u32(unsigned char * p, uint32_t v, int little) {
  if (little) {
    p[0] = (unsigned char)(v);
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
  }
  else {
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)(v);
  }
}

GIMG_NODISCARD GIMG_Result gimg_exif_parse_orientation(
    const void * exif, size_t size, GIMG_Orientation * out) {
  if (!exif || size < GIMG_EXIF_MIN_SIZE || !out) {
    return GIMG_ERR_INTERNAL;
  }
  *out = GIMG_ORIENTATION_UNKNOWN;
  const unsigned char * buf = (const unsigned char *)exif;
  int le = 0;
  if (!exif_read_header(buf, &le)) {
    return GIMG_ERR_CORRUPT;
  }
  uint32_t ifd0 = read_u32(buf + 4, le);
  if (!exif_region_fits(ifd0, 2u, size)) {
    return GIMG_ERR_CORRUPT;
  }
  uint16_t num_entries = read_u16(buf + ifd0, le);
  if (!exif_region_fits(ifd0, 2u + (uint64_t)num_entries * 12u + 4u, size)) {
    return GIMG_ERR_CORRUPT;
  }
  for (uint16_t i = 0; i < num_entries; i++) {
    size_t off = ifd0 + 2 + (size_t)i * 12;
    uint16_t tag = read_u16(buf + off, le);
    if (tag != GIMG_EXIF_TAG_ORIENTATION) {
      continue;
    }
    uint16_t type = read_u16(buf + off + 2, le);
    uint32_t count = read_u32(buf + off + 4, le);
    if (type != GIMG_EXIF_TYPE_SHORT || count != 1) {
      continue;
    }
    uint16_t val = read_u16(buf + off + 8, le);
    if (val >= 1 && val <= 8) {
      *out = (GIMG_Orientation)val;
    }
    return GIMG_OK;
  }
  return GIMG_OK;
}


/** TIFF field type sizes in bytes; 0 for a type this code does not know. */
static size_t exif_type_size(uint16_t type) {
  switch (type) {
    case 1: /* BYTE */
    case 2: /* ASCII */
    case 6: /* SBYTE */
    case 7: /* UNDEFINED */
      return 1u;
    case 3: /* SHORT */
    case 8: /* SSHORT */
      return 2u;
    case 4: /* LONG */
    case 9: /* SLONG */
    case 11: /* FLOAT */
      return 4u;
    case 5: /* RATIONAL */
    case 10: /* SRATIONAL */
    case 12: /* DOUBLE */
      return 8u;
    default:
      return 0u;
  }
}

/** The IFDs a strip walks, in the order they are written. */
enum {
  EXIF_IFD_0 = 0,
  EXIF_IFD_EXIF,
  EXIF_IFD_INTEROP,
  EXIF_IFD_1,
  EXIF_IFD_COUNT
};

typedef struct {
  uint32_t src; /**< Offset of this IFD in the source blob. */
  uint32_t dst; /**< Offset it is being written to. */
  uint16_t n_src;
  uint16_t n_dst;
  bool present;
} exif_ifd_plan_t;

/** Read an IFD header, checking the whole directory lies inside the blob. */
static bool exif_plan_ifd(const unsigned char * buf, size_t size, int le,
    uint32_t off, exif_ifd_plan_t * plan) {
  if (off == 0u || !exif_region_fits(off, 2u, size)) {
    return false;
  }
  const uint16_t n = read_u16(buf + off, le);
  if (!exif_region_fits(off, 2u + (uint64_t)n * 12u + 4u, size)) {
    return false;
  }
  plan->src = off;
  plan->dst = 0u;
  plan->n_src = n;
  plan->n_dst = n;
  plan->present = true;
  return true;
}

/** Value of a SHORT or LONG tag with count 1, or `def` when absent. */
static uint32_t exif_find_uint(const unsigned char * buf, int le,
    const exif_ifd_plan_t * ifd, uint16_t tag, uint32_t def) {
  for (uint16_t i = 0; i < ifd->n_src; i++) {
    const size_t off = ifd->src + 2u + (size_t)i * 12u;
    if (read_u16(buf + off, le) != tag) {
      continue;
    }
    const uint16_t type = read_u16(buf + off + 2, le);
    if (read_u32(buf + off + 4, le) != 1u) {
      continue;
    }
    if (type == GIMG_EXIF_TYPE_LONG) {
      return read_u32(buf + off + 8, le);
    }
    if (type == GIMG_EXIF_TYPE_SHORT) {
      return read_u16(buf + off + 8, le);
    }
  }
  return def;
}

/**
 * Bytes this entry keeps outside the 4-byte value field, and where they are.
 *
 * Returns 0 for an entry whose value is inline. The thumbnail pointer is the
 * one entry whose payload size is not derivable from its own type and count -
 * it is a LONG, so it looks inline - and the caller passes its length in.
 */
static size_t exif_entry_payload(const unsigned char * buf, size_t size,
    int le, size_t ent, uint32_t * out_src) {
  const uint16_t type = read_u16(buf + ent + 2, le);
  const uint32_t count = read_u32(buf + ent + 4, le);
  const size_t ts = exif_type_size(type);
  if (ts == 0u) {
    return 0u; // Unknown type: keep the four value bytes as they stand.
  }
  const uint64_t bytes = (uint64_t)ts * count;
  if (bytes <= 4u) {
    return 0u;
  }
  const uint32_t src = read_u32(buf + ent + 8, le);
  if (!exif_region_fits(src, bytes, size)) {
    return 0u; // Out of bounds: treated as inline rather than trusted.
  }
  *out_src = src;
  return (size_t)bytes;
}

static bool exif_entry_elem(const unsigned char * buf, size_t size, int le,
    size_t ent, uint32_t i, uint32_t * out);

/**
 * The strips of IFD1's StripOffsets entry at @p ent, whose lengths are the
 * entry at @p counts_ent (0: none): the bytes they take that lie in the blob
 * (a strip that does not is not carried), for gimg_exif_strip_gps()'s two
 * passes, which must agree. With @p dst, each is copied to *@p pay onward and
 * its new offset written to @p offsets_at (one value of the entry's width
 * each; 0 for one not carried, or past what a SHORT holds).
 */
static uint64_t exif_relocate_strips(const unsigned char * buf, size_t size,
    int le, size_t ent, size_t counts_ent, unsigned char * dst,
    unsigned char * offsets_at, uint64_t * pay) {
  const uint16_t type = read_u16(buf + ent + 2, le);
  const uint32_t count = read_u32(buf + ent + 4, le);
  uint64_t bytes = 0u;
  for (uint32_t i = 0; counts_ent != 0u && i < count; i++) {
    uint32_t so = 0u, sc = 0u;
    if (!exif_entry_elem(buf, size, le, ent, i, &so)) {
      break;
    }
    const bool carried =
        exif_entry_elem(buf, size, le, counts_ent, i, &sc) && sc != 0u &&
        exif_region_fits(so, sc, size);
    uint64_t moved = 0u;
    if (carried) {
      bytes += sc;
      if (dst) {
        memcpy(dst + *pay, buf + so, sc);
        moved = *pay;
        *pay += sc;
      }
    }
    if (dst && offsets_at) {
      if (type == GIMG_EXIF_TYPE_SHORT) {
        write_u16(offsets_at + 2u * i,
            moved <= 0xFFFFu ? (uint16_t)moved : (uint16_t)0u, le);
      }
      else {
        write_u32(offsets_at + 4u * i, (uint32_t)moved, le);
      }
    }
  }
  return bytes;
}

int gimg_exif_color_space(void * exif, size_t size, bool srgb, bool write) {
  unsigned char * buf = (unsigned char *)exif;
  if (buf && size > 6u && memcmp(buf, "Exif\0\0", 6u) == 0) {
    buf += 6u;
    size -= 6u;
  }
  int le = 0;
  if (!buf || size < GIMG_EXIF_MIN_SIZE || !exif_read_header(buf, &le)) {
    return -1;
  }
  const uint32_t ifd0 = read_u32(buf + 4, le);
  if (!exif_region_fits(ifd0, 2u, size)) {
    return -1;
  }
  const uint16_t n0 = read_u16(buf + ifd0, le);
  if (!exif_region_fits(ifd0, 2u + (uint64_t)n0 * 12u, size)) {
    return -1;
  }
  const uint32_t want =
      srgb ? GIMG_EXIF_COLOR_SPACE_SRGB : GIMG_EXIF_COLOR_SPACE_UNCALIBRATED;
  int wrong = 0;
  for (uint16_t i = 0; i < n0; i++) {
    const size_t at = ifd0 + 2u + (size_t)i * 12u;
    if (read_u16(buf + at, le) != GIMG_EXIF_TAG_EXIF_IFD) {
      continue;
    }
    // The pointer is LONG, or TIFF's IFD type (13), or a SHORT.
    const uint16_t type = read_u16(buf + at + 2, le);
    const uint32_t sub = type == GIMG_EXIF_TYPE_SHORT
        ? read_u16(buf + at + 8, le)
        : read_u32(buf + at + 8, le);
    if (!exif_region_fits(sub, 2u, size)) {
      return -1;
    }
    const uint16_t n = read_u16(buf + sub, le);
    if (!exif_region_fits(sub, 2u + (uint64_t)n * 12u, size)) {
      return -1;
    }
    for (uint16_t k = 0; k < n; k++) {
      unsigned char * e = buf + sub + 2u + (size_t)k * 12u;
      if (read_u16(e, le) != GIMG_EXIF_TAG_COLOR_SPACE) {
        continue;
      }
      const uint16_t t = read_u16(e + 2, le);
      if (read_u32(e + 4, le) != 1u ||
          (t != GIMG_EXIF_TYPE_SHORT && t != GIMG_EXIF_TYPE_LONG)) {
        return -1;
      }
      const uint32_t is = t == GIMG_EXIF_TYPE_SHORT ? read_u16(e + 8, le)
                                                    : read_u32(e + 8, le);
      if (is == want) {
        continue;
      }
      wrong++;
      if (write) {
        if (t == GIMG_EXIF_TYPE_SHORT) {
          write_u16(e + 8, (uint16_t)want, le);
        }
        else {
          write_u32(e + 8, want, le);
        }
      }
    }
  }
  return wrong;
}

GIMG_NODISCARD GIMG_Result gimg_exif_strip_gps(const GIMG_Allocator * allocator,
    const void * exif, size_t size, void ** out, size_t * out_size) {
  if (!exif || !out || !out_size) {
    return GIMG_ERR_INTERNAL; // A null argument is the caller's bug.
  }
  *out = NULL;
  *out_size = 0;
  if (size < GIMG_EXIF_MIN_SIZE) {
    // Too short to hold even a TIFF header, so there is nothing here that can
    // be parsed and nothing that can be asserted about it.  Corrupt rather
    // than internal: this is a statement about the data, and it is what this
    // function's documented contract already said it would return.
    return GIMG_ERR_CORRUPT;
  }
  const unsigned char * buf = (const unsigned char *)exif;
  int le = 0;
  if (!exif_read_header(buf, &le)) {
    return GIMG_ERR_CORRUPT;
  }
  const uint32_t ifd0_off = read_u32(buf + 4, le);

  exif_ifd_plan_t ifd[EXIF_IFD_COUNT];
  memset(ifd, 0, sizeof(ifd));
  if (!exif_plan_ifd(buf, size, le, ifd0_off, &ifd[EXIF_IFD_0])) {
    return GIMG_ERR_CORRUPT;
  }

  // Is there a GPS pointer to remove at all?  Counted by entry, not by the
  // value of the first one found: that value is 0 both when the tag is absent
  // and when it is present with a type that is not SHORT or LONG (TIFF's IFD
  // type is legal for a sub-IFD pointer) or an offset of zero, and every one
  // of those used to hand the blob back as it was, location and all.
  uint16_t gps_entries = 0u;
  for (uint16_t i = 0; i < ifd[EXIF_IFD_0].n_src; i++) {
    const size_t ent = ifd[EXIF_IFD_0].src + 2u + (size_t)i * 12u;
    if (read_u16(buf + ent, le) == GIMG_EXIF_TAG_GPS_IFD) {
      gps_entries++;
    }
  }
  if (gps_entries == 0u) {
    // Nothing to strip: hand back a copy, as the contract promises.
    allocator = gimg_alloc_or_default(allocator);
    unsigned char * copy = (unsigned char *)gimg_malloc(allocator, size);
    if (!copy) {
      return GIMG_ERR_OOM;
    }
    memcpy(copy, exif, size);
    *out = copy;
    *out_size = size;
    return GIMG_OK;
  }
  // Every entry of the tag is dropped (the emit pass skips them all), so the
  // directory loses that many, not one.
  ifd[EXIF_IFD_0].n_dst = (uint16_t)(ifd[EXIF_IFD_0].n_src - gps_entries);

  // The rest of the standard tree. Each is optional; a pointer that does not
  // resolve is dropped rather than followed, which loses the sub-IFD but
  // cannot produce a blob pointing outside itself.
  const uint32_t exif_sub =
      exif_find_uint(buf, le, &ifd[EXIF_IFD_0], GIMG_EXIF_TAG_EXIF_IFD, 0u);
  if (exif_sub != 0u) {
    (void)exif_plan_ifd(buf, size, le, exif_sub, &ifd[EXIF_IFD_EXIF]);
  }
  if (ifd[EXIF_IFD_EXIF].present) {
    const uint32_t interop = exif_find_uint(
        buf, le, &ifd[EXIF_IFD_EXIF], GIMG_EXIF_TAG_INTEROP_IFD, 0u);
    if (interop != 0u) {
      (void)exif_plan_ifd(buf, size, le, interop, &ifd[EXIF_IFD_INTEROP]);
    }
  }
  const uint32_t ifd1_off = read_u32(
      buf + ifd[EXIF_IFD_0].src + 2u + (size_t)ifd[EXIF_IFD_0].n_src * 12u, le);
  if (ifd1_off != 0u) {
    (void)exif_plan_ifd(buf, size, le, ifd1_off, &ifd[EXIF_IFD_1]);
  }

  // Thumbnail bytes are found through a length in a second tag, so they are
  // measured here and carried to the emit pass.
  uint32_t thumb_src = 0u;
  uint32_t thumb_len = 0u;
  if (ifd[EXIF_IFD_1].present) {
    thumb_src = exif_find_uint(
        buf, le, &ifd[EXIF_IFD_1], GIMG_EXIF_TAG_JPEG_INTERCHANGE_FORMAT, 0u);
    thumb_len = exif_find_uint(
        buf, le, &ifd[EXIF_IFD_1], GIMG_EXIF_TAG_JPEG_INTERCHANGE_FORMAT_LENGTH, 0u);
    if (thumb_src == 0u || thumb_len == 0u ||
        !exif_region_fits(thumb_src, thumb_len, size)) {
      thumb_src = 0u;
      thumb_len = 0u;
    }
  }

  // An uncompressed or TechNote 2 thumbnail is held in strips, found through
  // StripOffsets and StripByteCounts. Until 2026-11-30 the strips were not
  // carried: StripOffsets was copied as it stood and pointed into whatever
  // the rebuilt blob put there, so a stripped file's thumbnail was garbage.
  size_t ifd1_counts_ent = 0u;
  if (ifd[EXIF_IFD_1].present) {
    for (uint16_t i = 0; i < ifd[EXIF_IFD_1].n_src; i++) {
      const size_t ent = ifd[EXIF_IFD_1].src + 2u + (size_t)i * 12u;
      if (read_u16(buf + ent, le) == GIMG_EXIF_TAG_STRIP_BYTE_COUNTS) {
        ifd1_counts_ent = ent;
      }
    }
  }

  // Lay the directories out first: every payload offset is relative to the
  // end of the last one, so the sizes have to be known before anything can
  // be written.
  uint64_t cursor = 8u;
  for (int k = 0; k < EXIF_IFD_COUNT; k++) {
    if (!ifd[k].present) {
      continue;
    }
    ifd[k].dst = (uint32_t)cursor;
    cursor += 2u + (uint64_t)ifd[k].n_dst * 12u + 4u;
  }
  const uint64_t payload_base = cursor;

  // Measure the payloads that survive.
  uint64_t payload_bytes = 0u;
  for (int k = 0; k < EXIF_IFD_COUNT; k++) {
    if (!ifd[k].present) {
      continue;
    }
    for (uint16_t i = 0; i < ifd[k].n_src; i++) {
      const size_t ent = ifd[k].src + 2u + (size_t)i * 12u;
      const uint16_t tag = read_u16(buf + ent, le);
      if (k == EXIF_IFD_0 && tag == GIMG_EXIF_TAG_GPS_IFD) {
        continue;
      }
      if (k == EXIF_IFD_1 && tag == GIMG_EXIF_TAG_JPEG_INTERCHANGE_FORMAT) {
        payload_bytes += thumb_len;
        continue;
      }
      if (k == EXIF_IFD_1 && tag == GIMG_EXIF_TAG_STRIP_OFFSETS) {
        payload_bytes += exif_relocate_strips(
            buf, size, le, ent, ifd1_counts_ent, NULL, NULL, NULL);
      }
      uint32_t psrc = 0u;
      payload_bytes += exif_entry_payload(buf, size, le, ent, &psrc);
    }
  }
  const uint64_t total = payload_base + payload_bytes;
  // Stripping removes a tag; the result is never legitimately much larger
  // than what went in.  Entries that name the same bytes are written once
  // each, so a blob of a few kilobytes could be made to produce gigabytes.
  if (total > (uint64_t)UINT32_MAX ||
      total > (uint64_t)size * 4u + 4096u) {
    return GIMG_ERR_LIMIT;
  }

  allocator = gimg_alloc_or_default(allocator);
  unsigned char * dst = (unsigned char *)gimg_malloc(allocator, (size_t)total);
  if (!dst) {
    return GIMG_ERR_OOM;
  }
  memset(dst, 0, (size_t)total);

  // Header: same byte order as the source, IFD0 wherever it landed.
  dst[0] = buf[0];
  dst[1] = buf[1];
  write_u16(dst + 2, 42u, le);
  write_u32(dst + 4, ifd[EXIF_IFD_0].dst, le);

  uint64_t pay = payload_base;
  for (int k = 0; k < EXIF_IFD_COUNT; k++) {
    if (!ifd[k].present) {
      continue;
    }
    unsigned char * d = dst + ifd[k].dst;
    write_u16(d, ifd[k].n_dst, le);
    size_t w = 2u;
    for (uint16_t i = 0; i < ifd[k].n_src; i++) {
      const size_t ent = ifd[k].src + 2u + (size_t)i * 12u;
      const uint16_t tag = read_u16(buf + ent, le);
      if (k == EXIF_IFD_0 && tag == GIMG_EXIF_TAG_GPS_IFD) {
        continue; // The entry this function exists to remove.
      }
      memcpy(d + w, buf + ent, 12u);
      if (tag == GIMG_EXIF_TAG_EXIF_IFD && ifd[EXIF_IFD_EXIF].present) {
        write_u32(d + w + 8, ifd[EXIF_IFD_EXIF].dst, le);
      }
      else if (tag == GIMG_EXIF_TAG_INTEROP_IFD &&
          ifd[EXIF_IFD_INTEROP].present) {
        write_u32(d + w + 8, ifd[EXIF_IFD_INTEROP].dst, le);
      }
      else if (k == EXIF_IFD_1 && tag == GIMG_EXIF_TAG_JPEG_INTERCHANGE_FORMAT) {
        if (thumb_len != 0u) {
          memcpy(dst + pay, buf + thumb_src, thumb_len);
          write_u32(d + w + 8, (uint32_t)pay, le);
          pay += thumb_len;
        }
        else {
          write_u32(d + w + 8, 0u, le);
        }
      }
      else {
        uint32_t psrc = 0u;
        const size_t n = exif_entry_payload(buf, size, le, ent, &psrc);
        unsigned char * values = d + w + 8;
        if (n != 0u) {
          memcpy(dst + pay, buf + psrc, n);
          write_u32(d + w + 8, (uint32_t)pay, le);
          values = dst + pay;
          pay += n;
        }
        if (k == EXIF_IFD_1 && tag == GIMG_EXIF_TAG_STRIP_OFFSETS) {
          (void)exif_relocate_strips(
              buf, size, le, ent, ifd1_counts_ent, dst, values, &pay);
        }
      }
      w += 12u;
    }
    // Only IFD0 chains onward, and only to IFD1.
    const uint32_t next =
        (k == EXIF_IFD_0 && ifd[EXIF_IFD_1].present) ? ifd[EXIF_IFD_1].dst : 0u;
    write_u32(d + w, next, le);
  }

  *out = dst;
  *out_size = (size_t)total;
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_exif_for_save(const GIMG_Allocator * allocator,
    GIMG_Meta_Policy policy, const void * exif, size_t size, void ** out,
    size_t * out_size) {
  *out = NULL;
  *out_size = 0;
  allocator = gimg_alloc_or_default(allocator);
  if (policy == GIMG_META_NORMALIZE_EXIF) {
    return gimg_exif_normalize(allocator, exif, size, out, out_size);
  }
  if (policy == GIMG_META_PRESERVE_ALL) {
    const GIMG_Result r =
        gimg_exif_normalize(allocator, exif, size, out, out_size);
    if (r == GIMG_OK || r == GIMG_ERR_OOM) {
      return r;
    }
    *out = NULL;
    *out_size = 0;
    return GIMG_OK;
  }
  if (policy != GIMG_META_STRIP_GPS) {
    return GIMG_OK;
  }
  void * stripped = NULL;
  size_t stripped_size = 0;
  GIMG_Result r =
      gimg_exif_strip_gps(allocator, exif, size, &stripped, &stripped_size);
  if (r != GIMG_OK) {
    return r;
  }
  void * upright = NULL;
  size_t upright_size = 0;
  r = gimg_exif_normalize(allocator, stripped ? stripped : exif,
      stripped ? stripped_size : size, &upright, &upright_size);
  if (r == GIMG_OK && upright) {
    gimg_free(allocator, stripped);
    *out = upright;
    *out_size = upright_size;
    return GIMG_OK;
  }
  if (r == GIMG_ERR_OOM) {
    gimg_free(allocator, stripped);
    return r;
  }
  *out = stripped;
  *out_size = stripped_size;
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_exif_normalize(const GIMG_Allocator * allocator,
    const void * exif, size_t size, void ** out, size_t * out_size) {
  if (!exif || !out || !out_size) {
    return GIMG_ERR_INTERNAL; // A null argument is the caller's bug.
  }
  *out = NULL;
  *out_size = 0;
  if (size < GIMG_EXIF_MIN_SIZE) {
    return GIMG_ERR_CORRUPT; // See gimg_exif_strip_gps().
  }
  const unsigned char * buf = (const unsigned char *)exif;
  int le = 0;
  if (!exif_read_header(buf, &le)) {
    return GIMG_ERR_CORRUPT;
  }
  uint32_t ifd0 = read_u32(buf + 4, le);
  if (!exif_region_fits(ifd0, 2u, size)) {
    return GIMG_ERR_CORRUPT;
  }
  uint16_t num_entries = read_u16(buf + ifd0, le);
  if (!exif_region_fits(ifd0, 2u + (uint64_t)num_entries * 12u + 4u, size)) {
    return GIMG_ERR_CORRUPT;
  }
  allocator = gimg_alloc_or_default(allocator);
  unsigned char * dst = (unsigned char *)gimg_malloc(allocator, size);
  if (!dst) {
    return GIMG_ERR_OOM;
  }
  memcpy(dst, exif, size);
  // Set orientation tag (0x0112) to 1 (normal) if present.
  for (uint16_t i = 0; i < num_entries; i++) {
    size_t off = ifd0 + 2 + (size_t)i * 12;
    if (read_u16(dst + off, le) != GIMG_EXIF_TAG_ORIENTATION) {
      continue;
    }
    if (read_u16(dst + off + 2, le) == GIMG_EXIF_TYPE_SHORT &&
        read_u32(dst + off + 4, le) == 1) {
      if (le) {
        dst[off + 8] = 1;
        dst[off + 9] = 0;
      }
      else {
        dst[off + 8] = 0;
        dst[off + 9] = 1;
      }
    }
    break;
  }
  *out = dst;
  *out_size = size;
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_exif_ifd1_holds_thumbnail(
    const void * tiff, size_t size, bool * out_holds) {
  if (!tiff || !out_holds) {
    return GIMG_ERR_INTERNAL;
  }
  *out_holds = false;
  if (size < GIMG_EXIF_MIN_SIZE) {
    return GIMG_OK;
  }
  const unsigned char * buf = (const unsigned char *)tiff;
  int le = 0;
  if (!exif_read_header(buf, &le)) {
    return GIMG_ERR_CORRUPT;
  }
  uint32_t ifd0 = read_u32(buf + 4, le);
  if (!exif_region_fits(ifd0, 2u, size)) {
    return GIMG_ERR_CORRUPT;
  }
  uint16_t num0 = read_u16(buf + ifd0, le);
  if (!exif_region_fits(ifd0, 2u + (uint64_t)num0 * 12u + 4u, size)) {
    return GIMG_ERR_CORRUPT;
  }
  uint32_t ifd1 = read_u32(buf + ifd0 + 2 + (size_t)num0 * 12, le);
  if (ifd1 == 0) {
    return GIMG_OK;
  }
  if (!exif_region_fits(ifd1, 2u, size)) {
    return GIMG_ERR_CORRUPT;
  }
  uint16_t num1 = read_u16(buf + ifd1, le);
  if (!exif_region_fits(ifd1, 2u + (uint64_t)num1 * 12u, size)) {
    return GIMG_ERR_CORRUPT;
  }
  for (uint16_t i = 0; i < num1; i++) {
    const uint16_t tag = read_u16(buf + ifd1 + 2 + (size_t)i * 12, le);
    if (tag == GIMG_EXIF_TAG_COMPRESSION ||
        tag == GIMG_EXIF_TAG_JPEG_INTERCHANGE_FORMAT ||
        tag == GIMG_EXIF_TAG_STRIP_OFFSETS) {
      *out_holds = true;
      break;
    }
  }
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_exif_embedded_thumbnail_jpeg(
    const void * tiff, size_t size, const void ** out_data, size_t * out_size) {
  if (!tiff || !out_data || !out_size) {
    return GIMG_ERR_INTERNAL;
  }
  *out_data = NULL;
  *out_size = 0;
  if (size < GIMG_EXIF_MIN_SIZE) {
    return GIMG_OK;
  }
  const unsigned char * buf = (const unsigned char *)tiff;
  int le = 0;
  if (!exif_read_header(buf, &le)) {
    return GIMG_ERR_CORRUPT;
  }
  uint32_t ifd0 = read_u32(buf + 4, le);
  if (!exif_region_fits(ifd0, 2u, size)) {
    return GIMG_ERR_CORRUPT;
  }
  uint16_t num0 = read_u16(buf + ifd0, le);
  if (!exif_region_fits(ifd0, 2u + (uint64_t)num0 * 12u + 4u, size)) {
    return GIMG_ERR_CORRUPT;
  }
  uint32_t ifd1 = read_u32(buf + ifd0 + 2 + (size_t)num0 * 12, le);
  if (ifd1 == 0) {
    return GIMG_OK;
  }
  if (!exif_region_fits(ifd1, 2u, size)) {
    return GIMG_ERR_CORRUPT;
  }
  uint16_t num1 = read_u16(buf + ifd1, le);
  if (!exif_region_fits(ifd1, 2u + (uint64_t)num1 * 12u, size)) {
    return GIMG_ERR_CORRUPT;
  }
  int has_compression_jpeg = 0;
  uint32_t jpeg_offset = 0;
  uint32_t jpeg_length = 0;
  for (uint16_t i = 0; i < num1; i++) {
    size_t off = ifd1 + 2 + (size_t)i * 12;
    uint16_t tag = read_u16(buf + off, le);
    uint16_t type = read_u16(buf + off + 2, le);
    uint32_t count = read_u32(buf + off + 4, le);
    if (tag == GIMG_EXIF_TAG_COMPRESSION) {
      if (type == GIMG_EXIF_TYPE_SHORT && count == 1) {
        uint16_t val = read_u16(buf + off + 8, le);
        if (val == 6) {
          has_compression_jpeg = 1;
        }
      }
    }
    else if (tag == GIMG_EXIF_TAG_JPEG_INTERCHANGE_FORMAT) {
      if (type == GIMG_EXIF_TYPE_LONG && count == 1) {
        jpeg_offset = read_u32(buf + off + 8, le);
      }
    }
    else if (tag == GIMG_EXIF_TAG_JPEG_INTERCHANGE_FORMAT_LENGTH) {
      if (type == GIMG_EXIF_TYPE_LONG && count == 1) {
        jpeg_length = read_u32(buf + off + 8, le);
      }
    }
  }
  if (!has_compression_jpeg || jpeg_length == 0) {
    return GIMG_OK;
  }
  if (jpeg_offset > size || jpeg_length > size ||
      jpeg_offset + jpeg_length > size) {
    return GIMG_ERR_CORRUPT;
  }
  *out_data = (const void *)(buf + jpeg_offset);
  *out_size = (size_t)jpeg_length;
  return GIMG_OK;
}

// Resolve TIFF tag value: for count*type_size <= 4, value is inline at off+8;
// otherwise value at off+8 is offset to data.
static uint32_t tag_value_or_offset(const unsigned char * buf,
    GIMG_MAYBE_UNUSED(size_t size), size_t ent_off, int le, uint16_t type,
    uint32_t count) {
  size_t type_size = (type == GIMG_EXIF_TYPE_SHORT) ? 2u : 4u;
  if (type == GIMG_EXIF_TYPE_UNDEFINED) {
    type_size = 1u;
  }
  if (count * type_size <= 4) {
    if (type == GIMG_EXIF_TYPE_SHORT && count >= 1) {
      return (uint32_t)read_u16(buf + ent_off + 8, le);
    }
    if (type == GIMG_EXIF_TYPE_LONG && count >= 1) {
      return read_u32(buf + ent_off + 8, le);
    }
    return 0;
  }
  return read_u32(buf + ent_off + 8, le);
}

// Get pointer to tag data: if inline, return buf+ent_off+8; else return
// buf+offset, or NULL when the values do not lie inside the buffer.  The
// offset is the file's, so it is bounded here before anyone follows it.
static const unsigned char * tag_data_ptr(const unsigned char * buf,
    size_t size, size_t ent_off, int le, uint16_t type, uint32_t count) {
  uint64_t type_size = (type == GIMG_EXIF_TYPE_SHORT) ? 2u : 4u;
  if (type == GIMG_EXIF_TYPE_UNDEFINED) {
    type_size = 1u;
  }
  if ((uint64_t)count * type_size <= 4u) {
    return buf + ent_off + 8;
  }
  uint32_t off = read_u32(buf + ent_off + 8, le);
  if (!exif_region_fits(off, (uint64_t)count * type_size, size)) {
    return NULL;
  }
  return buf + off;
}

/** Where IFD1's strip offsets and lengths live, and how wide they are. */
typedef struct {
  uint32_t offsets_val;     ///< Inline value with one strip, else an offset.
  uint32_t counts_val;      ///< Likewise for the byte counts.
  uint16_t count;           ///< Number of strips.
  int offsets_long;         ///< The offsets array is LONG rather than SHORT.
  int counts_long;          ///< Likewise for the counts array.
} exif_strip_table_t;

/**
 * Resolve strip @p s to an offset and a length, bounds-checked.
 *
 * Reading a multi-strip raster takes two passes - one to total the lengths so
 * the buffer can be sized, one to copy - and this used to be written out
 * twice, once in each. Only the first copy checked anything: the second
 * recomputed the same expressions and handed the result straight to memcpy.
 * That is safe for exactly as long as the two stay character-for-character
 * identical, and nothing made them. A divergence in either turns the copy into
 * an out-of-bounds read, which is not a class of bug worth leaving to the
 * diligence of whoever edits one of them next.
 *
 * So it is one expression, and the check travels with it. The second pass can
 * no longer reach a byte the first pass did not agree was there.
 *
 * @return false if this strip does not lie inside the buffer.
 */
static bool exif_strip_at(const unsigned char * buf, size_t size, int le,
    const exif_strip_table_t * t, uint16_t s, uint32_t * out_off,
    uint32_t * out_len) {
  uint32_t so, sc;
  if (t->count == 1) {
    // One strip: the value fits in the tag, so there is no array to index.
    so = t->offsets_val;
    sc = t->counts_val;
  }
  else {
    const uint32_t ow = t->offsets_long ? 4u : 2u;
    const uint32_t cw = t->counts_long ? 4u : 2u;
    // In 64 bits: the array offsets are the file's, and 0xFFFFFFFC plus four
    // is zero in 32.
    if (!exif_region_fits(t->offsets_val, (uint64_t)ow * ((uint64_t)s + 1u),
            size) ||
        !exif_region_fits(t->counts_val, (uint64_t)cw * ((uint64_t)s + 1u),
            size)) {
      return false;
    }
    so = t->offsets_long
        ? read_u32(buf + t->offsets_val + (size_t)s * 4, le)
        : (uint32_t)read_u16(buf + t->offsets_val + (size_t)s * 2, le);
    sc = t->counts_long
        ? read_u32(buf + t->counts_val + (size_t)s * 4, le)
        : (uint32_t)read_u16(buf + t->counts_val + (size_t)s * 2, le);
  }
  if (!exif_region_fits(so, sc, size)) {
    return false;
  }
  *out_off = so;
  *out_len = sc;
  return true;
}

GIMG_NODISCARD GIMG_Result gimg_exif_embedded_thumbnail_uncompressed(
    const GIMG_Allocator * allocator, const void * tiff, size_t size,
    uint32_t * out_width, uint32_t * out_height, uint8_t * out_bits_per_sample,
    uint16_t * out_photometric, void ** out_data, size_t * out_size) {
  if (!tiff || size < GIMG_EXIF_MIN_SIZE || !out_width || !out_height ||
      !out_bits_per_sample || !out_photometric || !out_data || !out_size) {
    return GIMG_ERR_INTERNAL;
  }
  *out_width = 0;
  *out_height = 0;
  *out_bits_per_sample = 0;
  *out_photometric = 0xFFFF;
  *out_data = NULL;
  *out_size = 0;
  const unsigned char * buf = (const unsigned char *)tiff;
  int le = 0;
  if (!exif_read_header(buf, &le)) {
    return GIMG_ERR_CORRUPT;
  }
  uint32_t ifd0 = read_u32(buf + 4, le);
  if (!exif_region_fits(ifd0, 2u, size)) {
    return GIMG_ERR_CORRUPT;
  }
  uint16_t num0 = read_u16(buf + ifd0, le);
  if (!exif_region_fits(ifd0, 2u + (uint64_t)num0 * 12u + 4u, size)) {
    return GIMG_ERR_CORRUPT;
  }
  uint32_t ifd1 = read_u32(buf + ifd0 + 2 + (size_t)num0 * 12, le);
  if (ifd1 == 0 || !exif_region_fits(ifd1, 2u, size)) {
    return GIMG_OK;
  }
  uint16_t num1 = read_u16(buf + ifd1, le);
  if (!exif_region_fits(ifd1, 2u + (uint64_t)num1 * 12u, size)) {
    return GIMG_ERR_CORRUPT;
  }
  int compression_1 = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint16_t bits_per_sample = 0;
  uint32_t strip_offsets_val = 0; // inline value or offset to array
  uint32_t strip_byte_counts_val = 0;
  uint16_t strip_count = 0;
  int strip_offsets_long = 0;
  int strip_counts_long = 0;
  uint16_t photometric = 0xFFFF;
  uint16_t planar = 1; // TIFF 6.0's default: chunky.
  for (uint16_t i = 0; i < num1; i++) {
    size_t off = ifd1 + 2 + (size_t)i * 12;
    uint16_t tag = read_u16(buf + off, le);
    uint16_t type = read_u16(buf + off + 2, le);
    uint32_t count = read_u32(buf + off + 4, le);
    if (tag == GIMG_EXIF_TAG_PLANAR_CONFIGURATION) {
      if (type == GIMG_EXIF_TYPE_SHORT && count == 1) {
        planar = read_u16(buf + off + 8, le);
      }
    }
    else if (tag == GIMG_EXIF_TAG_COMPRESSION) {
      if (type == GIMG_EXIF_TYPE_SHORT && count == 1) {
        if (read_u16(buf + off + 8, le) == 1) {
          compression_1 = 1;
        }
      }
    }
    else if (tag == GIMG_EXIF_TAG_IMAGE_WIDTH) {
      if ((type == GIMG_EXIF_TYPE_LONG || type == GIMG_EXIF_TYPE_SHORT) &&
          count == 1) {
        width = tag_value_or_offset(buf, size, off, le, type, count);
      }
    }
    else if (tag == GIMG_EXIF_TAG_IMAGE_LENGTH) {
      if ((type == GIMG_EXIF_TYPE_LONG || type == GIMG_EXIF_TYPE_SHORT) &&
          count == 1) {
        height = tag_value_or_offset(buf, size, off, le, type, count);
      }
    }
    else if (tag == GIMG_EXIF_TAG_BITS_PER_SAMPLE) {
      if (type == GIMG_EXIF_TYPE_SHORT && count >= 1) {
        const unsigned char * bps =
            tag_data_ptr(buf, size, off, le, type, count);
        if (!bps) {
          return GIMG_ERR_CORRUPT;
        }
        bits_per_sample = (uint16_t)read_u16(bps, le);
      }
    }
    else if (tag == GIMG_EXIF_TAG_STRIP_OFFSETS) {
      if ((type == GIMG_EXIF_TYPE_LONG || type == GIMG_EXIF_TYPE_SHORT) &&
          count >= 1 && count <= 65535u) {
        strip_count = (uint16_t)count;
        strip_offsets_long = (type == GIMG_EXIF_TYPE_LONG);
        strip_offsets_val =
            tag_value_or_offset(buf, size, off, le, type, count);
      }
    }
    else if (tag == GIMG_EXIF_TAG_STRIP_BYTE_COUNTS) {
      if ((type == GIMG_EXIF_TYPE_LONG || type == GIMG_EXIF_TYPE_SHORT) &&
          count >= 1 && count <= 65535u) {
        if (count == strip_count) {
          strip_counts_long = (type == GIMG_EXIF_TYPE_LONG);
          strip_byte_counts_val =
              tag_value_or_offset(buf, size, off, le, type, count);
        }
      }
    }
    else if (tag == GIMG_EXIF_TAG_PHOTOMETRIC_INTERPRETATION) {
      if (type == GIMG_EXIF_TYPE_SHORT && count == 1) {
        photometric = read_u16(buf + off + 8, le);
      }
    }
  }
  if (!compression_1 || width == 0 || height == 0 || strip_count == 0 ||
      bits_per_sample == 0 || bits_per_sample > 16) {
    return GIMG_OK;
  }
  if (photometric > 2) {
    return GIMG_OK;
  }
  // The strips of a planar thumbnail (Exif allows PlanarConfiguration 2) hold
  // one component after another, which the caller would copy as interleaved
  // samples - a picture of the wrong colours, said nowhere. Not read here:
  // gimg_exif_ifd1_thumbnail_samples() reads it.
  if (planar != 1 && photometric == 2) {
    return GIMG_OK; // One sample a pixel (gray) is the same either way.
  }
  const exif_strip_table_t strips = {strip_offsets_val, strip_byte_counts_val,
      strip_count, strip_offsets_long, strip_counts_long};
  size_t total_bytes = 0;
  for (uint16_t s = 0; s < strip_count; s++) {
    uint32_t so, sc;
    if (!exif_strip_at(buf, size, le, &strips, s, &so, &sc)) {
      return GIMG_ERR_CORRUPT;
    }
    // Strips lie in the blob and so cannot honestly add up to more than it
    // holds; ones that do are overlapping, which a file can use to ask for a
    // gigabyte out of sixty-four kilobytes.  No thumbnail, as for any other
    // table that does not describe one.
    if (sc > size || total_bytes > size - sc) {
      return GIMG_OK;
    }
    total_bytes += sc;
  }
  allocator = gimg_alloc_or_default(allocator);
  unsigned char * out = (unsigned char *)gimg_malloc(allocator, total_bytes);
  if (!out) {
    return GIMG_ERR_OOM;
  }
  size_t written = 0;
  for (uint16_t s = 0; s < strip_count; s++) {
    uint32_t so, sc;
    if (!exif_strip_at(buf, size, le, &strips, s, &so, &sc)) {
      gimg_free(allocator, out); // Cannot happen: same inputs, same answer.
      return GIMG_ERR_CORRUPT;
    }
    memcpy(out + written, buf + so, sc);
    written += sc;
  }
  *out_width = width;
  *out_height = height;
  *out_bits_per_sample = (uint8_t)bits_per_sample;
  *out_photometric = photometric;
  *out_data = out;
  *out_size = total_bytes;
  return GIMG_OK;
}

/** One IFD1 entry: its type, count, and where its 12 bytes start. */
typedef struct {
  uint16_t type;
  uint32_t count;
  size_t at;
  bool present;
} exif_entry_t;

/**
 * Element @p i of a SHORT or LONG entry, bounds-checked; false for another
 * type, an index past the count, or values past the block.
 */
static bool exif_entry_uint(const unsigned char * buf, size_t size, int le,
    const exif_entry_t * e, uint32_t i, uint32_t * out) {
  if (!e->present || i >= e->count ||
      (e->type != GIMG_EXIF_TYPE_SHORT && e->type != GIMG_EXIF_TYPE_LONG)) {
    return false;
  }
  const uint64_t w = e->type == GIMG_EXIF_TYPE_SHORT ? 2u : 4u;
  uint64_t base = e->at + 8u;
  if (w * e->count > 4u) {
    base = read_u32(buf + e->at + 8u, le);
  }
  if (!exif_region_fits(base + w * i, w, size)) {
    return false;
  }
  *out = w == 2u ? read_u16(buf + base + w * i, le)
                 : read_u32(buf + base + w * i, le);
  return true;
}

/**
 * Element @p i of a RATIONAL entry as a double; false for another type, an
 * index past the count, values past the block, or a zero denominator.
 */
static bool exif_entry_rational(const unsigned char * buf, size_t size,
    int le, const exif_entry_t * e, uint32_t i, double * out) {
  if (!e->present || i >= e->count || e->type != GIMG_EXIF_TYPE_RATIONAL) {
    return false;
  }
  const uint64_t base = read_u32(buf + e->at + 8u, le) + 8u * (uint64_t)i;
  if (!exif_region_fits(base, 8u, size)) {
    return false;
  }
  const uint32_t num = read_u32(buf + base, le);
  const uint32_t den = read_u32(buf + base + 4u, le);
  if (den == 0u) {
    return false;
  }
  *out = (double)num / (double)den;
  return true;
}

GIMG_NODISCARD GIMG_Result gimg_exif_ifd1_thumbnail_samples(
    const GIMG_Allocator * allocator, const void * tiff, size_t size,
    size_t max_pixels, gimg_exif_thumb_samples_t * out) {
  if (!tiff || !out) {
    return GIMG_ERR_INTERNAL;
  }
  memset(out, 0, sizeof(*out));
  out->luma[0] = 0.299;
  out->luma[1] = 0.587;
  out->luma[2] = 0.114;
  static const double full_range[6] = {0.0, 255.0, 128.0, 255.0, 128.0, 255.0};
  memcpy(out->reference_black_white, full_range, sizeof(full_range));
  if (size < GIMG_EXIF_MIN_SIZE) {
    return GIMG_OK;
  }
  const unsigned char * buf = (const unsigned char *)tiff;
  int le = 0;
  if (!exif_read_header(buf, &le)) {
    return GIMG_OK; // Not looked at here: the callers that read IFD1 say so.
  }
  const uint32_t ifd0 = read_u32(buf + 4, le);
  if (!exif_region_fits(ifd0, 2u, size)) {
    return GIMG_OK;
  }
  const uint16_t num0 = read_u16(buf + ifd0, le);
  if (!exif_region_fits(ifd0, 2u + (uint64_t)num0 * 12u + 4u, size)) {
    return GIMG_OK;
  }
  const uint32_t ifd1 = read_u32(buf + ifd0 + 2 + (size_t)num0 * 12, le);
  if (ifd1 == 0u || !exif_region_fits(ifd1, 2u, size)) {
    return GIMG_OK;
  }
  const uint16_t num1 = read_u16(buf + ifd1, le);
  if (!exif_region_fits(ifd1, 2u + (uint64_t)num1 * 12u, size)) {
    return GIMG_OK;
  }
  enum {
    E_WIDTH, E_LENGTH, E_BITS, E_COMPRESSION, E_PHOTOMETRIC, E_OFFSETS,
    E_SAMPLES, E_ROWS, E_COUNTS, E_PLANAR, E_COEFFS, E_SUBSAMPLING,
    E_POSITIONING, E_REFERENCE, E_COUNT_
  };
  static const uint16_t tags[E_COUNT_] = {GIMG_EXIF_TAG_IMAGE_WIDTH,
      GIMG_EXIF_TAG_IMAGE_LENGTH, GIMG_EXIF_TAG_BITS_PER_SAMPLE,
      GIMG_EXIF_TAG_COMPRESSION, GIMG_EXIF_TAG_PHOTOMETRIC_INTERPRETATION,
      GIMG_EXIF_TAG_STRIP_OFFSETS, GIMG_EXIF_TAG_SAMPLES_PER_PIXEL,
      GIMG_EXIF_TAG_ROWS_PER_STRIP, GIMG_EXIF_TAG_STRIP_BYTE_COUNTS,
      GIMG_EXIF_TAG_PLANAR_CONFIGURATION, GIMG_EXIF_TAG_YCBCR_COEFFICIENTS,
      GIMG_EXIF_TAG_YCBCR_SUBSAMPLING, GIMG_EXIF_TAG_YCBCR_POSITIONING,
      GIMG_EXIF_TAG_REFERENCE_BLACK_WHITE};
  exif_entry_t e[E_COUNT_];
  memset(e, 0, sizeof(e));
  for (uint16_t i = 0; i < num1; i++) {
    const size_t at = ifd1 + 2u + (size_t)i * 12u;
    const uint16_t tag = read_u16(buf + at, le);
    for (size_t k = 0; k < (size_t)E_COUNT_; k++) {
      if (tags[k] == tag && !e[k].present) {
        e[k].type = read_u16(buf + at + 2u, le);
        e[k].count = read_u32(buf + at + 4u, le);
        e[k].at = at;
        e[k].present = true;
      }
    }
  }
  // The forms read here: Compression 1, and YCbCr, or RGB stored planar.
  uint32_t compression = 0, photometric = 0, planar = 1;
  if (!exif_entry_uint(buf, size, le, &e[E_COMPRESSION], 0, &compression) ||
      compression != 1u ||
      !exif_entry_uint(buf, size, le, &e[E_PHOTOMETRIC], 0, &photometric)) {
    return GIMG_OK;
  }
  if (e[E_PLANAR].present &&
      !exif_entry_uint(buf, size, le, &e[E_PLANAR], 0, &planar)) {
    planar = 0; // Unreadable: refused below with the undefined values.
  }
  const bool ycbcr = photometric == 6u;
  if (!ycbcr && !(photometric == 2u && planar != 1u)) {
    return GIMG_OK; // Chunky RGB, gray, or no form Exif allows: not here.
  }
  if (planar != 1u && planar != 2u) {
    return GIMG_ERR_CORRUPT; // TIFF 6.0 section 8 defines 1 and 2.
  }
  out->ycbcr = ycbcr;

  uint32_t w = 0, h = 0;
  if (!exif_entry_uint(buf, size, le, &e[E_WIDTH], 0, &w) ||
      !exif_entry_uint(buf, size, le, &e[E_LENGTH], 0, &h) || w == 0u ||
      h == 0u || (uint64_t)w * h > max_pixels) {
    return GIMG_ERR_CORRUPT;
  }
  // Three samples of eight bits: the only depth Exif 2.3 gives these forms
  // (4.5.2). BitsPerSample may say it once or once a sample.
  uint32_t spp = 3; // Exif 2.3's default for SamplesPerPixel.
  if (e[E_SAMPLES].present &&
      (!exif_entry_uint(buf, size, le, &e[E_SAMPLES], 0, &spp) || spp != 3u)) {
    return GIMG_ERR_CORRUPT;
  }
  if (!e[E_BITS].present ||
      (e[E_BITS].count != 1u && e[E_BITS].count != 3u)) {
    return GIMG_ERR_CORRUPT;
  }
  for (uint32_t k = 0; k < e[E_BITS].count; k++) {
    uint32_t bits = 0;
    if (!exif_entry_uint(buf, size, le, &e[E_BITS], k, &bits) || bits != 8u) {
      return GIMG_ERR_CORRUPT;
    }
  }

  uint32_t sh = 1, sv = 1;
  if (ycbcr) {
    if (!e[E_SUBSAMPLING].present) {
      sh = 2; // Mandatory in Exif 2.3 (Table 21); TIFF 6.0's default.
      sv = 2;
      out->off_spec = true;
    }
    else if (!exif_entry_uint(buf, size, le, &e[E_SUBSAMPLING], 0, &sh) ||
        !exif_entry_uint(buf, size, le, &e[E_SUBSAMPLING], 1, &sv) ||
        sh == 0u || sv == 0u || sh > 4u || sv > 4u) {
      return GIMG_ERR_CORRUPT; // No data unit section 21 lays out.
    }
    else if (!((sh == 2u && sv == 1u) || (sh == 2u && sv == 2u))) {
      out->off_spec = true; // Exif 2.3 reserves every other value.
    }
    if (w % sh != 0u || h % sv != 0u) {
      out->off_spec = true; // Section 21: whole units; read padded.
    }
    uint32_t pos = 1;
    if (e[E_POSITIONING].present &&
        (!exif_entry_uint(buf, size, le, &e[E_POSITIONING], 0, &pos) ||
            (pos != 1u && pos != 2u))) {
      out->off_spec = true;
    }
    if (e[E_COEFFS].present) {
      double c[3];
      bool ok = e[E_COEFFS].count >= 3u;
      for (uint32_t k = 0; ok && k < 3u; k++) {
        ok = exif_entry_rational(buf, size, le, &e[E_COEFFS], k, &c[k]) &&
            c[k] > 0.0 && c[k] < 1.0;
      }
      if (ok) {
        memcpy(out->luma, c, sizeof(c));
      }
      else {
        out->off_spec = true;
      }
    }
    if (e[E_REFERENCE].present) {
      double r[6];
      bool ok = e[E_REFERENCE].count >= 6u;
      for (uint32_t k = 0; ok && k < 6u; k++) {
        ok = exif_entry_rational(buf, size, le, &e[E_REFERENCE], k, &r[k]);
      }
      for (uint32_t k = 0; ok && k < 6u; k += 2u) {
        ok = r[k] >= 0.0 && r[k + 1u] > r[k] && r[k + 1u] <= 65535.0;
      }
      if (ok) {
        memcpy(out->reference_black_white, r, sizeof(r));
      }
      else {
        out->off_spec = true;
      }
    }
  }

  // Strips: RowsPerStrip rows each (the whole image when absent), one table
  // entry a strip, and for a planar image the strips of each plane in turn.
  uint32_t rps = h;
  if (e[E_ROWS].present &&
      !exif_entry_uint(buf, size, le, &e[E_ROWS], 0, &rps)) {
    return GIMG_ERR_CORRUPT;
  }
  if (rps == 0u || rps > h) {
    rps = h;
  }
  const uint32_t strips = (h + rps - 1u) / rps;
  if (strips > 1u && rps % sv != 0u) {
    return GIMG_ERR_CORRUPT; // Section 21: units do not cross strips.
  }
  const uint32_t planes = planar == 2u ? 3u : 1u;
  const uint64_t entries = (uint64_t)strips * planes;
  if (!e[E_OFFSETS].present || !e[E_COUNTS].present ||
      e[E_OFFSETS].count != entries || e[E_COUNTS].count != entries) {
    return GIMG_ERR_CORRUPT;
  }
  const uint32_t ua = (w + sh - 1u) / sh; // Units across (padded).
  const size_t pixels = (size_t)w * h;    // Bounded by max_pixels above.
  allocator = gimg_alloc_or_default(allocator);
  unsigned char * px = (unsigned char *)gimg_malloc(allocator, pixels * 3u);
  if (!px) {
    return GIMG_ERR_OOM;
  }
  for (uint32_t p = 0; p < planes; p++) {
    for (uint32_t s_ = 0; s_ < strips; s_++) {
      const uint32_t y0 = s_ * rps;
      const uint32_t rows = h - y0 < rps ? h - y0 : rps;
      uint32_t so = 0, sc = 0;
      const uint32_t index = p * strips + s_;
      if (!exif_entry_uint(buf, size, le, &e[E_OFFSETS], index, &so) ||
          !exif_entry_uint(buf, size, le, &e[E_COUNTS], index, &sc) ||
          !exif_region_fits(so, sc, size)) {
        gimg_free(allocator, px);
        return GIMG_ERR_CORRUPT;
      }
      const unsigned char * src = buf + so;
      // What this strip must hold, whose samples it is.
      const uint32_t urows = (rows + sv - 1u) / sv;
      uint64_t need;
      if (planes == 1u) {
        need = (uint64_t)urows * ua * (sh * sv + 2u);
      }
      else if (p == 0u || !ycbcr) {
        need = (uint64_t)rows * w;
      }
      else {
        need = (uint64_t)urows * ua;
      }
      if (sc < need) {
        gimg_free(allocator, px);
        return GIMG_ERR_CORRUPT; // Short: no thumbnail is half there.
      }
      if (planes == 1u) {
        // Chunky YCbCr: unit rows of units, each h*v luma then Cb, Cr.
        for (uint32_t uy = 0; uy < urows; uy++) {
          for (uint32_t ux = 0; ux < ua; ux++) {
            const unsigned char * unit =
                src + ((size_t)uy * ua + ux) * (sh * sv + 2u);
            for (uint32_t iy = 0; iy < sv; iy++) {
              const uint32_t y = y0 + uy * sv + iy;
              if (y >= y0 + rows) {
                break;
              }
              for (uint32_t ix = 0; ix < sh; ix++) {
                const uint32_t x = ux * sh + ix;
                if (x >= w) {
                  break;
                }
                unsigned char * d = px + ((size_t)y * w + x) * 3u;
                d[0] = unit[iy * sh + ix];
                d[1] = unit[sh * sv];
                d[2] = unit[sh * sv + 1u];
              }
            }
          }
        }
      }
      else if (p == 0u || !ycbcr) {
        // A full-size plane: luma, or one of R, G, B.
        for (uint32_t y = 0; y < rows; y++) {
          for (uint32_t x = 0; x < w; x++) {
            px[((size_t)(y0 + y) * w + x) * 3u + p] = src[(size_t)y * w + x];
          }
        }
      }
      else {
        // A chroma plane, 1/h as wide and 1/v as tall.
        for (uint32_t y = 0; y < rows; y++) {
          for (uint32_t x = 0; x < w; x++) {
            px[((size_t)(y0 + y) * w + x) * 3u + p] =
                src[(size_t)(y / sv) * ua + x / sh];
          }
        }
      }
    }
  }
  out->width = w;
  out->height = h;
  out->samples = px;
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_exif_tiff_jpeg_parts(const void * tiff,
    size_t size, gimg_exif_tiff_jpeg_parts_t * out) {
  if (!tiff || !out) {
    return GIMG_ERR_INTERNAL;
  }
  memset(out, 0, sizeof(*out));
  if (size < GIMG_EXIF_MIN_SIZE) {
    return GIMG_OK;
  }
  const unsigned char * buf = (const unsigned char *)tiff;
  int le = 0;
  if (!exif_read_header(buf, &le)) {
    return GIMG_ERR_CORRUPT;
  }
  uint32_t ifd0 = read_u32(buf + 4, le);
  if (!exif_region_fits(ifd0, 2u, size)) {
    return GIMG_ERR_CORRUPT;
  }
  uint16_t num0 = read_u16(buf + ifd0, le);
  if (!exif_region_fits(ifd0, 2u + (uint64_t)num0 * 12u + 4u, size)) {
    return GIMG_ERR_CORRUPT;
  }
  uint32_t ifd1 = read_u32(buf + ifd0 + 2 + (size_t)num0 * 12, le);
  if (ifd1 == 0 || !exif_region_fits(ifd1, 2u, size)) {
    return GIMG_OK;
  }
  uint16_t num1 = read_u16(buf + ifd1, le);
  if (!exif_region_fits(ifd1, 2u + (uint64_t)num1 * 12u, size)) {
    return GIMG_ERR_CORRUPT;
  }
  bool compression_7 = false;
  bool tables_bad = false;
  uint32_t strip_count = 0;
  uint32_t strip_offset = 0;
  uint32_t strip_length = 0;
  const unsigned char * jpeg_tables = NULL;
  size_t jpeg_tables_len = 0;
  for (uint16_t i = 0; i < num1; i++) {
    size_t off = ifd1 + 2 + (size_t)i * 12;
    uint16_t tag = read_u16(buf + off, le);
    uint16_t type = read_u16(buf + off + 2, le);
    uint32_t count = read_u32(buf + off + 4, le);
    if (tag == GIMG_EXIF_TAG_COMPRESSION) {
      if (type == GIMG_EXIF_TYPE_SHORT && count == 1) {
        if (read_u16(buf + off + 8, le) == 7) {
          compression_7 = true;
        }
      }
    }
    else if (tag == GIMG_EXIF_TAG_STRIP_OFFSETS) {
      if (type == GIMG_EXIF_TYPE_LONG || type == GIMG_EXIF_TYPE_SHORT) {
        strip_count = count;
        out->offsets_at = tag_data_ptr(buf, size, off, le, type, count);
        out->offsets_long = type == GIMG_EXIF_TYPE_LONG;
      }
      if ((type == GIMG_EXIF_TYPE_LONG || type == GIMG_EXIF_TYPE_SHORT) &&
          count == 1) {
        strip_offset = tag_value_or_offset(buf, size, off, le, type, count);
      }
    }
    else if (tag == GIMG_EXIF_TAG_STRIP_BYTE_COUNTS) {
      if (type == GIMG_EXIF_TYPE_LONG || type == GIMG_EXIF_TYPE_SHORT) {
        out->counts_at = tag_data_ptr(buf, size, off, le, type, count);
        out->counts_count = count;
        out->counts_long = type == GIMG_EXIF_TYPE_LONG;
      }
      if ((type == GIMG_EXIF_TYPE_LONG || type == GIMG_EXIF_TYPE_SHORT) &&
          count == 1) {
        strip_length = tag_value_or_offset(buf, size, off, le, type, count);
      }
    }
    else if ((tag == GIMG_EXIF_TAG_IMAGE_WIDTH ||
                 tag == GIMG_EXIF_TAG_IMAGE_LENGTH ||
                 tag == GIMG_EXIF_TAG_ROWS_PER_STRIP) &&
        count == 1 &&
        (type == GIMG_EXIF_TYPE_LONG || type == GIMG_EXIF_TYPE_SHORT)) {
      const uint32_t v = tag_value_or_offset(buf, size, off, le, type, count);
      if (tag == GIMG_EXIF_TAG_IMAGE_WIDTH) {
        out->width = v;
      }
      else if (tag == GIMG_EXIF_TAG_IMAGE_LENGTH) {
        out->length = v;
      }
      else {
        out->rows_per_strip = v;
      }
    }
    else if (tag == GIMG_EXIF_TAG_JPEG_TABLES) {
      if (type == GIMG_EXIF_TYPE_UNDEFINED && count > 0) {
        if (count <= 4) {
          jpeg_tables = buf + off + 8;
          jpeg_tables_len = count;
        }
        else {
          uint32_t tab_off = read_u32(buf + off + 8, le);
          if (tab_off > size || count > size || tab_off + count > size) {
            tables_bad = true; // said once the compression is known
          }
          else {
            jpeg_tables = buf + tab_off;
            jpeg_tables_len = count;
          }
        }
      }
    }
  }
  // Set before any refusal below, so a caller that must not write a
  // Compression 7 IFD1 learns it is one even when its parts are damaged.
  out->compression_7 = compression_7;
  out->strip_count = strip_count;
  out->little_endian = le != 0;
  out->tables = jpeg_tables;
  out->tables_len = jpeg_tables_len;
  if (tables_bad) {
    return GIMG_ERR_CORRUPT;
  }
  if (!compression_7 || strip_length == 0) {
    return GIMG_OK;
  }
  if (strip_offset > size || strip_length > size ||
      strip_offset + strip_length > size) {
    return GIMG_ERR_CORRUPT;
  }
  out->strip = buf + strip_offset;
  out->strip_len = strip_length;
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_exif_tiff_jpeg_strip(
    const gimg_exif_tiff_jpeg_parts_t * parts, const void * tiff, size_t size,
    uint32_t k, const unsigned char ** strip, size_t * len) {
  if (!parts || !tiff || !strip || !len) {
    return GIMG_ERR_INTERNAL;
  }
  *strip = NULL;
  *len = 0;
  if (!parts->compression_7 || !parts->offsets_at || !parts->counts_at ||
      parts->counts_count != parts->strip_count || k >= parts->strip_count) {
    return GIMG_ERR_CORRUPT;
  }
  const int le = parts->little_endian ? 1 : 0;
  const uint32_t at = parts->offsets_long
      ? read_u32(parts->offsets_at + (size_t)k * 4u, le)
      : read_u16(parts->offsets_at + (size_t)k * 2u, le);
  const uint32_t n = parts->counts_long
      ? read_u32(parts->counts_at + (size_t)k * 4u, le)
      : read_u16(parts->counts_at + (size_t)k * 2u, le);
  if (n == 0u || !exif_region_fits(at, n, size)) {
    return GIMG_ERR_CORRUPT;
  }
  *strip = (const unsigned char *)tiff + at;
  *len = n;
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_exif_tiff_jpeg_join(
    const GIMG_Allocator * allocator, const unsigned char * strip,
    size_t strip_len, const unsigned char * jpeg_tables,
    size_t jpeg_tables_len, void ** out_data, size_t * out_size) {
  if (!strip || !out_data || !out_size) {
    return GIMG_ERR_INTERNAL;
  }
  *out_data = NULL;
  *out_size = 0;
  allocator = gimg_alloc_or_default(allocator);
  if (jpeg_tables && jpeg_tables_len >= 2) {
    // Reassemble: SOI + (JPEGTables without leading SOI and trailing EOI) +
    // strip. If strip starts with SOI (0xFF 0xD8), skip it so we don't
    // duplicate SOI.
    size_t tables_skip_lead =
        (jpeg_tables[0] == 0xFF && jpeg_tables[1] == 0xD8) ? 2u : 0u;
    size_t tables_skip_tail = 0u;
    if (jpeg_tables_len >= 4 && jpeg_tables[jpeg_tables_len - 2] == 0xFF &&
        jpeg_tables[jpeg_tables_len - 1] == 0xD9) {
      tables_skip_tail = 2u;
    }
    size_t tables_body = jpeg_tables_len - tables_skip_lead - tables_skip_tail;
    if (tables_body > jpeg_tables_len) {
      return GIMG_ERR_CORRUPT;
    }
    const unsigned char * strip_start = strip;
    size_t strip_use = strip_len;
    if (strip_len >= 2 && strip_start[0] == 0xFF && strip_start[1] == 0xD8) {
      strip_start += 2;
      strip_use -= 2;
    }
    size_t out_len = 2 + tables_body + strip_use;
    unsigned char * out_buf = (unsigned char *)gimg_malloc(allocator, out_len);
    if (!out_buf) {
      return GIMG_ERR_OOM;
    }
    out_buf[0] = 0xFF;
    out_buf[1] = 0xD8;
    memcpy(out_buf + 2, jpeg_tables + tables_skip_lead, tables_body);
    memcpy(out_buf + 2 + tables_body, strip_start, strip_use);
    *out_data = out_buf;
    *out_size = out_len;
    return GIMG_OK;
  }
  unsigned char * out_buf = (unsigned char *)gimg_malloc(allocator, strip_len);
  if (!out_buf) {
    return GIMG_ERR_OOM;
  }
  memcpy(out_buf, strip, strip_len);
  *out_data = out_buf;
  *out_size = strip_len;
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_exif_embedded_thumbnail_tiff_jpeg(
    const GIMG_Allocator * allocator, const void * tiff, size_t size,
    void ** out_data, size_t * out_size) {
  if (!tiff || !out_data || !out_size) {
    return GIMG_ERR_INTERNAL;
  }
  *out_data = NULL;
  *out_size = 0;
  gimg_exif_tiff_jpeg_parts_t parts;
  const GIMG_Result pr = gimg_exif_tiff_jpeg_parts(tiff, size, &parts);
  if (pr != GIMG_OK) {
    return pr;
  }
  if (!parts.strip) {
    return GIMG_OK;
  }
  return gimg_exif_tiff_jpeg_join(allocator, parts.strip, parts.strip_len,
      parts.tables, parts.tables_len, out_data, out_size);
}

/** One IFD1 entry for exif_thumbnail_blob(): a SHORT or LONG value inline,
 * a RATIONAL out of line, or (data_offset) the offset of the thumbnail
 * data. */
typedef struct {
  uint16_t tag;
  uint16_t type;
  uint32_t count;
  uint32_t value[3]; ///< SHORTs or LONGs; a RATIONAL's numerator, denominator
  bool data_offset;
} exif_thumb_entry_t;

/**
 * A little-endian blob: the header, IFD0 (Orientation 1 when the base
 * states an orientation - see gimg_exif_for_save() - else empty), IFD1 of
 * @p entries (written in ascending tag order, as TIFF 6.0 section 2 and
 * Exif require), their out-of-line values, and @p data.
 */
GIMG_NODISCARD static GIMG_Result exif_thumbnail_blob(
    const GIMG_Allocator * allocator, const void * base_exif, size_t base_size,
    exif_thumb_entry_t * entries, uint16_t n, const void * data,
    size_t data_size, void ** out, size_t * out_size) {
  GIMG_Orientation orientation = GIMG_ORIENTATION_UNKNOWN;
  if (base_exif && base_size >= GIMG_EXIF_MIN_SIZE) {
    // A base whose Exif cannot be read gives the thumbnail no orientation
    // tag, which is the most the base can be said to have stated.
    if (gimg_exif_parse_orientation(base_exif, base_size, &orientation) !=
        GIMG_OK) {
      orientation = GIMG_ORIENTATION_UNKNOWN;
    }
  }
  for (uint16_t i = 1; i < n; i++) { // a handful: insertion sort
    for (uint16_t k = i; k > 0 && entries[k - 1].tag > entries[k].tag; k--) {
      const exif_thumb_entry_t t = entries[k];
      entries[k] = entries[k - 1];
      entries[k - 1] = t;
    }
  }
  const int le = 1;
  const uint16_t ifd0_entries =
      (orientation >= 1 && orientation <= 8) ? 1u : 0u;
  const uint32_t ifd0_off = 8u;
  const uint32_t ifd1_off = ifd0_off + 2u + 12u * ifd0_entries + 4u;
  uint32_t extra = 0u;
  for (uint16_t i = 0; i < n; i++) {
    const uint32_t w = entries[i].type == GIMG_EXIF_TYPE_RATIONAL ? 8u
        : entries[i].type == GIMG_EXIF_TYPE_LONG                  ? 4u
                                                                  : 2u;
    if (w * entries[i].count > 4u) {
      extra += w * entries[i].count;
    }
  }
  const uint32_t extra_off = ifd1_off + 2u + 12u * n + 4u;
  const uint32_t data_off = extra_off + extra;
  const size_t total = (size_t)data_off + data_size;
  allocator = gimg_alloc_or_default(allocator);
  unsigned char * dst = (unsigned char *)gimg_malloc(allocator, total);
  if (!dst) {
    return GIMG_ERR_OOM;
  }
  memset(dst, 0, total);
  dst[0] = 0x49;
  dst[1] = 0x49;
  write_u16(dst + 2, 42u, le);
  write_u32(dst + 4, ifd0_off, le);
  write_u16(dst + ifd0_off, ifd0_entries, le);
  size_t at = ifd0_off + 2u;
  if (ifd0_entries == 1u) {
    write_u16(dst + at, GIMG_EXIF_TAG_ORIENTATION, le);
    write_u16(dst + at + 2, GIMG_EXIF_TYPE_SHORT, le);
    write_u32(dst + at + 4, 1u, le);
    write_u16(dst + at + 8, 1u, le); // upright: see gimg_exif_for_save()
    at += 12u;
  }
  write_u32(dst + at, ifd1_off, le);
  write_u16(dst + ifd1_off, n, le);
  uint32_t x = extra_off;
  for (uint16_t i = 0; i < n; i++) {
    const exif_thumb_entry_t * e = &entries[i];
    unsigned char * d = dst + ifd1_off + 2u + 12u * i;
    write_u16(d, e->tag, le);
    write_u16(d + 2, e->type, le);
    write_u32(d + 4, e->count, le);
    if (e->data_offset) {
      write_u32(d + 8, data_off, le);
    }
    else if (e->type == GIMG_EXIF_TYPE_RATIONAL) {
      write_u32(d + 8, x, le);
      write_u32(dst + x, e->value[0], le);
      write_u32(dst + x + 4, e->value[1], le);
      x += 8u;
    }
    else if (e->type == GIMG_EXIF_TYPE_LONG) {
      write_u32(d + 8, e->value[0], le);
    }
    else if (2u * e->count <= 4u) {
      for (uint32_t k = 0; k < e->count; k++) {
        write_u16(d + 8 + 2u * k, (uint16_t)e->value[k], le);
      }
    }
    else {
      write_u32(d + 8, x, le);
      for (uint32_t k = 0; k < e->count; k++) {
        write_u16(dst + x + 2u * k, (uint16_t)e->value[k], le);
      }
      x += 2u * e->count;
    }
  }
  write_u32(dst + ifd1_off + 2u + 12u * n, 0u, le);
  if (data_size > 0u) {
    memcpy(dst + data_off, data, data_size);
  }
  *out = dst;
  *out_size = total;
  return GIMG_OK;
}

/** XResolution, YResolution (72) and ResolutionUnit (inches), which Exif 2.3
 * makes mandatory in IFD1 for either form of thumbnail. */
#define EXIF_THUMB_RESOLUTION                                                  \
  {GIMG_EXIF_TAG_X_RESOLUTION, GIMG_EXIF_TYPE_RATIONAL, 1u, {72u, 1u, 0u},   \
      false},                                                                  \
      {GIMG_EXIF_TAG_Y_RESOLUTION, GIMG_EXIF_TYPE_RATIONAL, 1u,                \
          {72u, 1u, 0u}, false},                                               \
  {                                                                            \
    GIMG_EXIF_TAG_RESOLUTION_UNIT, GIMG_EXIF_TYPE_SHORT, 1u, {2u, 0u, 0u},     \
        false                                                                  \
  }

GIMG_NODISCARD GIMG_Result gimg_exif_build_with_thumbnail_jpeg(
    const GIMG_Allocator * allocator, const void * base_exif, size_t base_size,
    const void * jpeg_data, size_t jpeg_size, void ** out, size_t * out_size) {
  if (!jpeg_data || jpeg_size == 0 || !out || !out_size) {
    return GIMG_ERR_INTERNAL;
  }
  *out = NULL;
  *out_size = 0;
  if (jpeg_size > UINT32_MAX) {
    return GIMG_ERR_LIMIT;
  }
  // Exif 2.3 4.6.5 (Table 18): a JPEG thumbnail's IFD1 records Compression
  // 6, the resolution and JPEGInterchangeFormat and its length, and not
  // ImageWidth and ImageLength, which the stream's own frame header gives.
  // Until 2026-11-30 this wrote the two sizes (from the SOF, or 160 by 120
  // when it found none), no resolution, and the entries out of order, and
  // ExifTool's -validate objected to each.
  exif_thumb_entry_t e[] = {
      {GIMG_EXIF_TAG_COMPRESSION, GIMG_EXIF_TYPE_SHORT, 1u, {6u, 0u, 0u}, false},
      EXIF_THUMB_RESOLUTION,
      {GIMG_EXIF_TAG_JPEG_INTERCHANGE_FORMAT, GIMG_EXIF_TYPE_LONG, 1u,
          {0u, 0u, 0u}, true},
      {GIMG_EXIF_TAG_JPEG_INTERCHANGE_FORMAT_LENGTH, GIMG_EXIF_TYPE_LONG, 1u,
          {(uint32_t)jpeg_size, 0u, 0u}, false},
  };
  return exif_thumbnail_blob(allocator, base_exif, base_size, e,
      (uint16_t)(sizeof(e) / sizeof(e[0])), jpeg_data, jpeg_size, out,
      out_size);
}

GIMG_NODISCARD GIMG_Result gimg_exif_build_with_thumbnail_jpeg_like(
    const GIMG_Allocator * allocator, const void * old_exif, size_t old_size,
    const void * jpeg_data, size_t jpeg_size, void ** out, size_t * out_size) {
  if (!jpeg_data || jpeg_size == 0 || !out || !out_size) {
    return GIMG_ERR_INTERNAL;
  }
  *out = NULL;
  *out_size = 0;
  if (jpeg_size > UINT32_MAX) {
    return GIMG_ERR_LIMIT;
  }
  exif_thumb_entry_t e[] = {
      {GIMG_EXIF_TAG_COMPRESSION, GIMG_EXIF_TYPE_SHORT, 1u, {6u, 0u, 0u}, false},
      EXIF_THUMB_RESOLUTION,
      {GIMG_EXIF_TAG_JPEG_INTERCHANGE_FORMAT, GIMG_EXIF_TYPE_LONG, 1u,
          {0u, 0u, 0u}, true},
      {GIMG_EXIF_TAG_JPEG_INTERCHANGE_FORMAT_LENGTH, GIMG_EXIF_TYPE_LONG, 1u,
          {(uint32_t)jpeg_size, 0u, 0u}, false},
  };
  // The old IFD1's resolution, where it states one Exif can carry (a RATIONAL
  // of one value with a non-zero denominator; a unit of 1, 2 or 3): the
  // thumbnail is the same picture, so its resolution is too. Anything else
  // keeps the 72 by 72 dots per inch the builders write.
  const unsigned char * buf = (const unsigned char *)old_exif;
  int le = 0;
  if (buf && old_size >= GIMG_EXIF_MIN_SIZE && exif_read_header(buf, &le)) {
    const uint32_t ifd0 = read_u32(buf + 4, le);
    const uint16_t num0 = exif_region_fits(ifd0, 2u, old_size)
        ? read_u16(buf + ifd0, le)
        : 0u;
    const uint32_t ifd1 =
        exif_region_fits(ifd0, 2u + (uint64_t)num0 * 12u + 4u, old_size)
        ? read_u32(buf + ifd0 + 2 + (size_t)num0 * 12, le)
        : 0u;
    const uint16_t num1 = ifd1 != 0u && exif_region_fits(ifd1, 2u, old_size)
        ? read_u16(buf + ifd1, le)
        : 0u;
    if (num1 != 0u &&
        exif_region_fits(ifd1, 2u + (uint64_t)num1 * 12u, old_size)) {
      for (uint16_t i = 0; i < num1; i++) {
        const size_t off = ifd1 + 2 + (size_t)i * 12;
        const uint16_t tag = read_u16(buf + off, le);
        const uint16_t type = read_u16(buf + off + 2, le);
        const uint32_t count = read_u32(buf + off + 4, le);
        if ((tag == GIMG_EXIF_TAG_X_RESOLUTION ||
                tag == GIMG_EXIF_TAG_Y_RESOLUTION) &&
            type == GIMG_EXIF_TYPE_RATIONAL && count == 1u) {
          const uint32_t at = read_u32(buf + off + 8, le);
          if (exif_region_fits(at, 8u, old_size) &&
              read_u32(buf + at + 4, le) != 0u) {
            exif_thumb_entry_t * t =
                tag == GIMG_EXIF_TAG_X_RESOLUTION ? &e[1] : &e[2];
            t->value[0] = read_u32(buf + at, le);
            t->value[1] = read_u32(buf + at + 4, le);
          }
        }
        else if (tag == GIMG_EXIF_TAG_RESOLUTION_UNIT &&
            type == GIMG_EXIF_TYPE_SHORT && count == 1u) {
          const uint16_t unit = read_u16(buf + off + 8, le);
          if (unit >= 1u && unit <= 3u) {
            e[3].value[0] = unit;
          }
        }
      }
    }
  }
  return exif_thumbnail_blob(allocator, NULL, 0, e,
      (uint16_t)(sizeof(e) / sizeof(e[0])), jpeg_data, jpeg_size, out,
      out_size);
}

GIMG_NODISCARD GIMG_Result gimg_exif_build_with_thumbnail_uncompressed(
    const GIMG_Allocator * allocator, const void * base_exif, size_t base_size,
    const void * strip_data, size_t strip_size, uint32_t width, uint32_t height,
    uint16_t samples_per_pixel, uint8_t bits_per_sample, void ** out,
    size_t * out_size) {
  if (!strip_data || strip_size == 0 || !out || !out_size) {
    return GIMG_ERR_INTERNAL;
  }
  if (samples_per_pixel != 1 && samples_per_pixel != 3) {
    return GIMG_ERR_UNSUPPORTED;
  }
  if (bits_per_sample != 8) {
    return GIMG_ERR_UNSUPPORTED;
  }
  size_t expected_strip =
      (size_t)width * (size_t)height * (size_t)samples_per_pixel;
  if (expected_strip == 0 || strip_size != expected_strip ||
      strip_size > UINT32_MAX) {
    return GIMG_ERR_INTERNAL;
  }
  *out = NULL;
  *out_size = 0;
  // Exif 2.3 4.6.5 (Table 18): an uncompressed thumbnail's IFD1 records the
  // size, BitsPerSample, Compression 1, PhotometricInterpretation, the
  // strips, SamplesPerPixel, RowsPerStrip and the resolution. Until
  // 2026-11-30 SamplesPerPixel, RowsPerStrip and the resolution were left
  // out.
  const uint32_t b = bits_per_sample;
  exif_thumb_entry_t e[] = {
      {GIMG_EXIF_TAG_IMAGE_WIDTH, GIMG_EXIF_TYPE_LONG, 1u, {width, 0u, 0u}, false},
      {GIMG_EXIF_TAG_IMAGE_LENGTH, GIMG_EXIF_TYPE_LONG, 1u, {height, 0u, 0u},
          false},
      {GIMG_EXIF_TAG_BITS_PER_SAMPLE, GIMG_EXIF_TYPE_SHORT, samples_per_pixel,
          {b, b, b}, false},
      {GIMG_EXIF_TAG_COMPRESSION, GIMG_EXIF_TYPE_SHORT, 1u, {1u, 0u, 0u}, false},
      {GIMG_EXIF_TAG_PHOTOMETRIC_INTERPRETATION, GIMG_EXIF_TYPE_SHORT, 1u,
          {samples_per_pixel == 1 ? 1u : 2u, 0u, 0u}, false},
      {GIMG_EXIF_TAG_STRIP_OFFSETS, GIMG_EXIF_TYPE_LONG, 1u, {0u, 0u, 0u},
          true},
      {GIMG_EXIF_TAG_SAMPLES_PER_PIXEL, GIMG_EXIF_TYPE_SHORT, 1u,
          {samples_per_pixel, 0u, 0u}, false},
      {GIMG_EXIF_TAG_ROWS_PER_STRIP, GIMG_EXIF_TYPE_LONG, 1u, {height, 0u, 0u},
          false},
      {GIMG_EXIF_TAG_STRIP_BYTE_COUNTS, GIMG_EXIF_TYPE_LONG, 1u,
          {(uint32_t)strip_size, 0u, 0u}, false},
      EXIF_THUMB_RESOLUTION,
  };
  return exif_thumbnail_blob(allocator, base_exif, base_size, e,
      (uint16_t)(sizeof(e) / sizeof(e[0])), strip_data, strip_size, out,
      out_size);
}

// ---------------------------------------------------------------------------
// Replacing IFD1 inside a blob that keeps everything else.
//
// Until 2026-11-30 a JPEG save that wrote a thumbnail built its Exif afresh
// from an orientation and the new IFD1, so every other tag the file held -
// the camera, the dates, the exposure, the GPS IFD - was dropped from every
// such save without a word. The blob is now kept: its IFD1 is unlinked and
// the bytes only IFD1 used are cut or zeroed (a thumbnail an editor replaced
// must not survive as dead bytes), and the new IFD1 goes on the end. Nothing
// IFD0, the Exif IFD, the GPS IFD or the Interoperability IFD uses moves, so
// a MakerNote's own offsets stay true.
// ---------------------------------------------------------------------------

/** A run of bytes [start, end) of a blob. */
typedef struct {
  uint64_t start;
  uint64_t end;
} exif_span_t;

/** The @p i-th value of a SHORT or LONG entry at @p ent, when it lies in the
 * blob. */
static bool exif_entry_elem(const unsigned char * buf, size_t size, int le,
    size_t ent, uint32_t i, uint32_t * out) {
  const uint16_t type = read_u16(buf + ent + 2, le);
  const uint32_t count = read_u32(buf + ent + 4, le);
  if ((type != GIMG_EXIF_TYPE_SHORT && type != GIMG_EXIF_TYPE_LONG) ||
      i >= count) {
    return false;
  }
  const uint64_t w = type == GIMG_EXIF_TYPE_SHORT ? 2u : 4u;
  uint64_t at = ent + 8u;
  if (w * count > 4u) {
    at = read_u32(buf + ent + 8, le);
    if (!exif_region_fits(at, w * count, size)) {
      return false;
    }
  }
  at += w * i;
  *out = w == 2u ? read_u16(buf + at, le) : read_u32(buf + at, le);
  return true;
}

/** The directories other than IFD1 a blob holds: IFD0 and the Exif, GPS and
 * Interoperability IFDs it points to (each present or not). */
typedef struct {
  exif_ifd_plan_t ifd[4];
} exif_kept_dirs_t;

static void exif_find_kept_dirs(const unsigned char * buf, size_t size,
    int le, uint32_t ifd0, exif_kept_dirs_t * k) {
  memset(k, 0, sizeof(*k));
  if (!exif_plan_ifd(buf, size, le, ifd0, &k->ifd[0])) {
    return;
  }
  const uint32_t ex =
      exif_find_uint(buf, le, &k->ifd[0], GIMG_EXIF_TAG_EXIF_IFD, 0u);
  if (ex != 0u) {
    (void)exif_plan_ifd(buf, size, le, ex, &k->ifd[1]);
  }
  const uint32_t gps =
      exif_find_uint(buf, le, &k->ifd[0], GIMG_EXIF_TAG_GPS_IFD, 0u);
  if (gps != 0u) {
    (void)exif_plan_ifd(buf, size, le, gps, &k->ifd[2]);
  }
  if (k->ifd[1].present) {
    const uint32_t io =
        exif_find_uint(buf, le, &k->ifd[1], GIMG_EXIF_TAG_INTEROP_IFD, 0u);
    if (io != 0u) {
      (void)exif_plan_ifd(buf, size, le, io, &k->ifd[3]);
    }
  }
}

/** Whether [start, end) meets the header, a kept directory or the payload of
 * one of its entries; and the end of the last of those in *@p kept_end. */
static bool exif_meets_kept(const unsigned char * buf, size_t size, int le,
    const exif_kept_dirs_t * k, uint64_t start, uint64_t end,
    uint64_t * kept_end) {
  bool meets = start < 8u;
  uint64_t last = 8u;
  for (int d = 0; d < 4; d++) {
    const exif_ifd_plan_t * p = &k->ifd[d];
    if (!p->present) {
      continue;
    }
    const uint64_t ts = p->src;
    const uint64_t te = ts + 2u + (uint64_t)p->n_src * 12u + 4u;
    meets = meets || (start < te && ts < end);
    last = te > last ? te : last;
    for (uint16_t i = 0; i < p->n_src; i++) {
      const size_t ent = p->src + 2u + (size_t)i * 12u;
      uint32_t psrc = 0u;
      const size_t n = exif_entry_payload(buf, size, le, ent, &psrc);
      if (n == 0u) {
        continue;
      }
      const uint64_t pe = (uint64_t)psrc + n;
      meets = meets || (start < pe && psrc < end);
      last = pe > last ? pe : last;
    }
  }
  if (kept_end) {
    *kept_end = last;
  }
  return meets;
}

/** At most this many of IFD1's strips are found and cleared; a thumbnail in
 * an APP1 has a handful. Strips past it stay as unreferenced bytes. */
#define EXIF_IFD1_SPANS_MAX 512u

GIMG_NODISCARD GIMG_Result gimg_exif_without_ifd1(
    const GIMG_Allocator * allocator, const void * exif, size_t size,
    void ** out, size_t * out_size) {
  if (!exif || !out || !out_size) {
    return GIMG_ERR_INTERNAL;
  }
  *out = NULL;
  *out_size = 0;
  if (size < GIMG_EXIF_MIN_SIZE) {
    return GIMG_ERR_CORRUPT;
  }
  const unsigned char * buf = (const unsigned char *)exif;
  int le = 0;
  if (!exif_read_header(buf, &le)) {
    return GIMG_ERR_CORRUPT;
  }
  const uint32_t ifd0 = read_u32(buf + 4, le);
  exif_kept_dirs_t kept;
  exif_find_kept_dirs(buf, size, le, ifd0, &kept);
  if (!kept.ifd[0].present) {
    return GIMG_ERR_CORRUPT;
  }
  const size_t link = kept.ifd[0].src + 2u + (size_t)kept.ifd[0].n_src * 12u;
  const uint32_t ifd1 = read_u32(buf + link, le);
  exif_ifd_plan_t p1;
  memset(&p1, 0, sizeof(p1));
  const bool has_ifd1 =
      ifd1 != 0u && exif_plan_ifd(buf, size, le, ifd1, &p1);

  // What only IFD1 uses: its table, its entries' payloads, the JPEG it names
  // and its strips.
  exif_span_t spans[EXIF_IFD1_SPANS_MAX];
  size_t nspans = 0;
  if (has_ifd1) {
    spans[nspans].start = p1.src;
    spans[nspans].end = (uint64_t)p1.src + 2u + (uint64_t)p1.n_src * 12u + 4u;
    nspans++;
    uint32_t jif = 0u, jlen = 0u;
    size_t offsets_ent = 0u, counts_ent = 0u;
    for (uint16_t i = 0; i < p1.n_src; i++) {
      const size_t ent = p1.src + 2u + (size_t)i * 12u;
      const uint16_t tag = read_u16(buf + ent, le);
      uint32_t psrc = 0u;
      const size_t n = exif_entry_payload(buf, size, le, ent, &psrc);
      if (n != 0u && nspans < EXIF_IFD1_SPANS_MAX) {
        spans[nspans].start = psrc;
        spans[nspans].end = (uint64_t)psrc + n;
        nspans++;
      }
      if (tag == GIMG_EXIF_TAG_JPEG_INTERCHANGE_FORMAT) {
        (void)exif_entry_elem(buf, size, le, ent, 0u, &jif);
      }
      else if (tag == GIMG_EXIF_TAG_JPEG_INTERCHANGE_FORMAT_LENGTH) {
        (void)exif_entry_elem(buf, size, le, ent, 0u, &jlen);
      }
      else if (tag == GIMG_EXIF_TAG_STRIP_OFFSETS) {
        offsets_ent = ent;
      }
      else if (tag == GIMG_EXIF_TAG_STRIP_BYTE_COUNTS) {
        counts_ent = ent;
      }
    }
    if (jif != 0u && jlen != 0u && exif_region_fits(jif, jlen, size) &&
        nspans < EXIF_IFD1_SPANS_MAX) {
      spans[nspans].start = jif;
      spans[nspans].end = (uint64_t)jif + jlen;
      nspans++;
    }
    if (offsets_ent != 0u && counts_ent != 0u) {
      for (uint32_t i = 0; nspans < EXIF_IFD1_SPANS_MAX; i++) {
        uint32_t so = 0u, sc = 0u;
        if (!exif_entry_elem(buf, size, le, offsets_ent, i, &so) ||
            !exif_entry_elem(buf, size, le, counts_ent, i, &sc)) {
          break;
        }
        if (sc != 0u && exif_region_fits(so, sc, size)) {
          spans[nspans].start = so;
          spans[nspans].end = (uint64_t)so + sc;
          nspans++;
        }
      }
    }
  }

  // Cut the tail when IFD1's bytes are all that is there; zero the rest of
  // them that nothing kept shares.
  uint64_t kept_end = 8u;
  (void)exif_meets_kept(buf, size, le, &kept, 0u, 0u, &kept_end);
  uint64_t cut = size;
  if (nspans > 0u) {
    uint64_t lo = size;
    uint64_t hi = 0u;
    for (size_t i = 0; i < nspans; i++) {
      lo = spans[i].start < lo ? spans[i].start : lo;
      hi = spans[i].end > hi ? spans[i].end : hi;
    }
    // Only IFD1's bytes from lo on (a byte of padding at most past them).
    if (lo >= kept_end && hi + 1u >= (uint64_t)size) {
      cut = lo;
    }
  }
  allocator = gimg_alloc_or_default(allocator);
  unsigned char * dst = (unsigned char *)gimg_malloc(allocator, (size_t)cut);
  if (!dst) {
    return GIMG_ERR_OOM;
  }
  memcpy(dst, buf, (size_t)cut);
  write_u32(dst + link, 0u, le);
  for (size_t i = 0; i < nspans; i++) {
    if (spans[i].start >= cut ||
        exif_meets_kept(buf, size, le, &kept, spans[i].start, spans[i].end,
            NULL)) {
      continue;
    }
    const uint64_t e = spans[i].end < cut ? spans[i].end : cut;
    memset(dst + spans[i].start, 0, (size_t)(e - spans[i].start));
  }
  *out = dst;
  *out_size = (size_t)cut;
  return GIMG_OK;
}

/**
 * @p base (a blob with no IFD1, in either byte order) with the IFD1 of
 * @p built (a blob this file's builders made: little-endian, IFD1 and
 * everything it uses from its offset to the end) put on its end, at an even
 * offset, its values in @p base's byte order and its offsets moved with it;
 * IFD0 links to it.
 */
GIMG_NODISCARD static GIMG_Result exif_graft_ifd1(
    const GIMG_Allocator * allocator, const unsigned char * base,
    size_t base_size, const unsigned char * built, size_t built_size,
    void ** out, size_t * out_size) {
  int le = 0;
  if (!exif_read_header(base, &le)) {
    return GIMG_ERR_CORRUPT;
  }
  exif_ifd_plan_t p0;
  if (!exif_plan_ifd(base, base_size, le, read_u32(base + 4, le), &p0)) {
    return GIMG_ERR_CORRUPT;
  }
  // The built blob: IFD0 links to IFD1, which runs to its end.
  exif_ifd_plan_t b0, b1;
  if (!exif_plan_ifd(built, built_size, 1, read_u32(built + 4, 1), &b0)) {
    return GIMG_ERR_INTERNAL;
  }
  const uint32_t from = read_u32(
      built + b0.src + 2u + (size_t)b0.n_src * 12u, 1);
  if (!exif_plan_ifd(built, built_size, 1, from, &b1)) {
    return GIMG_ERR_INTERNAL;
  }
  const uint64_t at = ((uint64_t)base_size + 1u) & ~(uint64_t)1u;
  const uint64_t total = at + (built_size - from);
  if (total > (uint64_t)UINT32_MAX) {
    return GIMG_ERR_LIMIT;
  }
  allocator = gimg_alloc_or_default(allocator);
  unsigned char * dst = (unsigned char *)gimg_malloc(allocator, (size_t)total);
  if (!dst) {
    return GIMG_ERR_OOM;
  }
  memcpy(dst, base, base_size);
  if (at > base_size) {
    dst[base_size] = 0u;
  }
  memcpy(dst + at, built + from, built_size - from);
  const uint64_t delta = at - from;
  // The table, in the base's byte order, offsets moved by delta.
  write_u16(dst + at, b1.n_src, le);
  for (uint16_t i = 0; i < b1.n_src; i++) {
    const size_t s = b1.src + 2u + (size_t)i * 12u;
    unsigned char * d = dst + at + 2u + (size_t)i * 12u;
    const uint16_t tag = read_u16(built + s, 1);
    const uint16_t type = read_u16(built + s + 2, 1);
    const uint32_t count = read_u32(built + s + 4, 1);
    write_u16(d, tag, le);
    write_u16(d + 2, type, le);
    write_u32(d + 4, count, le);
    // A RATIONAL is two LONGs, each in the base's byte order.
    const bool rational = type == GIMG_EXIF_TYPE_RATIONAL;
    const uint64_t w = type == GIMG_EXIF_TYPE_SHORT ? 2u
        : type == GIMG_EXIF_TYPE_LONG || rational   ? 4u
                                                    : 1u;
    const uint64_t values = rational ? 2u * (uint64_t)count : count;
    if (w * values > 4u) {
      // Values out of line (BitsPerSample of three, a resolution): moved,
      // and each value in the base's byte order.
      const uint32_t src = read_u32(built + s + 8, 1);
      const uint64_t moved = src + delta;
      write_u32(d + 8, (uint32_t)moved, le);
      for (uint64_t k = 0; w > 1u && k < values; k++) {
        if (w == 2u) {
          write_u16(dst + moved + 2u * k, read_u16(built + src + 2u * k, 1), le);
        }
        else {
          write_u32(dst + moved + 4u * k, read_u32(built + src + 4u * k, 1), le);
        }
      }
    }
    else if (tag == GIMG_EXIF_TAG_JPEG_INTERCHANGE_FORMAT ||
        tag == GIMG_EXIF_TAG_STRIP_OFFSETS) {
      // The builders write one strip; its offset moves.
      write_u32(d + 8, (uint32_t)(read_u32(built + s + 8, 1) + delta), le);
    }
    else if (type == GIMG_EXIF_TYPE_SHORT) {
      memset(d + 8, 0, 4u);
      for (uint32_t k = 0; k < count; k++) {
        write_u16(d + 8 + 2u * k, read_u16(built + s + 8 + 2u * k, 1), le);
      }
    }
    else if (type == GIMG_EXIF_TYPE_LONG) {
      write_u32(d + 8, read_u32(built + s + 8, 1), le);
    }
  }
  write_u32(dst + at + 2u + (size_t)b1.n_src * 12u, 0u, le);
  write_u32(dst + p0.src + 2u + (size_t)p0.n_src * 12u, (uint32_t)at, le);
  *out = dst;
  *out_size = (size_t)total;
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_exif_with_thumbnail_of(
    const GIMG_Allocator * allocator, const void * base, size_t base_size,
    const void * built, size_t built_size, void ** out, size_t * out_size) {
  if (!base || !built || !out || !out_size) {
    return GIMG_ERR_INTERNAL;
  }
  *out = NULL;
  *out_size = 0;
  void * bare = NULL;
  size_t bare_size = 0;
  GIMG_Result r =
      gimg_exif_without_ifd1(allocator, base, base_size, &bare, &bare_size);
  if (r != GIMG_OK) {
    return r;
  }
  r = exif_graft_ifd1(allocator, (const unsigned char *)bare, bare_size,
      (const unsigned char *)built, built_size, out, out_size);
  gimg_free(gimg_alloc_or_default(allocator), bare);
  return r;
}
