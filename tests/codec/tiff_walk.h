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
 * A small, independent reader of TIFF structure for the writer tests: the
 * directories of the main chain, each one's entries, and the directories its
 * SubIFDs tag (330) names.  Classic and BigTIFF, both byte orders.
 *
 * It exists so that a test can say what is *in the file* - which tags, in
 * which directory, chained how - without going through the library's own
 * loader, which is the other half of every round trip and so cannot be its
 * witness.  It reads only what it is asked about and refuses anything out of
 * bounds rather than guessing.
 */

#ifndef GHOTI_IO_GIMG_TESTS_CODEC_TIFF_WALK_H
#define GHOTI_IO_GIMG_TESTS_CODEC_TIFF_WALK_H

#include <cstdint>
#include <map>
#include <vector>

namespace tiff_walk {

struct Entry {
  uint16_t type = 0;
  uint64_t count = 0;
  /** Each value as a number: SHORT, LONG, LONG8, IFD, IFD8; a RATIONAL is two
   *  numbers (numerator, denominator). Empty for the other types. */
  std::vector<uint64_t> values;
  /** Where the value bytes are in the file, and how many. */
  uint64_t value_at = 0;
  uint64_t value_size = 0;
};

struct Directory {
  uint64_t offset = 0;
  uint64_t next = 0;
  std::map<uint16_t, Entry> tags;
  std::vector<uint16_t> order; ///< Tags as they appear, to check the sort.
  bool has(uint16_t tag) const { return tags.count(tag) != 0; }
  uint64_t value(uint16_t tag, size_t i = 0) const {
    auto it = tags.find(tag);
    return (it == tags.end() || it->second.values.size() <= i)
        ? 0u
        : it->second.values[i];
  }
};

struct Page {
  Directory dir;
  std::vector<Directory> levels; ///< The directories its SubIFDs names.
};

struct File {
  bool ok = false;
  bool big_endian = false;
  bool bigtiff = false;
  std::vector<Page> pages;
};

namespace detail {

struct Reader {
  const std::vector<uint8_t> & b;
  bool be;
  bool fits(uint64_t at, uint64_t n) const {
    return at <= b.size() && n <= b.size() - at;
  }
  uint64_t u(uint64_t at, unsigned n) const {
    uint64_t v = 0;
    for (unsigned i = 0; i < n; i++) {
      const uint64_t byte = b[(size_t)(at + (be ? i : (n - 1u - i)))];
      v = (v << 8) | byte;
    }
    return v;
  }
};

inline unsigned type_size(uint16_t t) {
  switch (t) {
  case 1: case 2: case 6: case 7: return 1;
  case 3: case 8: return 2;
  case 4: case 9: case 11: case 13: return 4;
  case 5: case 10: case 12: case 16: case 17: case 18: return 8;
  default: return 0;
  }
}

inline bool read_dir(const Reader & r, bool big, uint64_t at, Directory & d) {
  const unsigned count_len = big ? 8u : 2u;
  const unsigned entry_len = big ? 20u : 12u;
  const unsigned inline_len = big ? 8u : 4u;
  if (!r.fits(at, count_len)) {
    return false;
  }
  const uint64_t n = r.u(at, count_len);
  if (n == 0 || n > 4096 || !r.fits(at + count_len, n * entry_len + inline_len)) {
    return false;
  }
  d.offset = at;
  for (uint64_t i = 0; i < n; i++) {
    const uint64_t e = at + count_len + i * entry_len;
    const uint16_t tag = (uint16_t)r.u(e, 2);
    Entry en;
    en.type = (uint16_t)r.u(e + 2, 2);
    en.count = r.u(e + 4, big ? 8u : 4u);
    const unsigned ts = type_size(en.type);
    if (ts == 0 || en.count > (1u << 28)) {
      return false;
    }
    en.value_size = en.count * ts;
    const uint64_t field = e + (big ? 12u : 8u);
    en.value_at = en.value_size <= inline_len ? field : r.u(field, inline_len);
    if (!r.fits(en.value_at, en.value_size)) {
      return false;
    }
    const bool number = en.type == 3 || en.type == 4 || en.type == 16 ||
        en.type == 13 || en.type == 18 || en.type == 5;
    if (number) {
      const unsigned unit = en.type == 5 ? 4u : ts;
      for (uint64_t k = 0; k < en.value_size / unit; k++) {
        en.values.push_back(r.u(en.value_at + k * unit, unit));
      }
    }
    d.order.push_back(tag);
    d.tags[tag] = en;
  }
  d.next = r.u(at + count_len + n * entry_len, inline_len);
  return true;
}

} // namespace detail

/** Every page of the main chain and the levels its SubIFDs entry names. */
inline File walk(const std::vector<uint8_t> & b) {
  File f;
  if (b.size() < 8 || b[0] != b[1] || (b[0] != 'I' && b[0] != 'M')) {
    return f;
  }
  f.big_endian = b[0] == 'M';
  detail::Reader r{b, f.big_endian};
  const uint64_t version = r.u(2, 2);
  if (version == 43) {
    if (b.size() < 16 || r.u(4, 2) != 8 || r.u(6, 2) != 0) {
      return f;
    }
    f.bigtiff = true;
  }
  else if (version != 42) {
    return f;
  }
  uint64_t at = f.bigtiff ? r.u(8, 8) : r.u(4, 4);
  while (at != 0) {
    if (f.pages.size() > 4096) {
      return f;
    }
    Page p;
    if (!detail::read_dir(r, f.bigtiff, at, p.dir)) {
      return f;
    }
    auto sub = p.dir.tags.find(330);
    if (sub != p.dir.tags.end()) {
      for (uint64_t off : sub->second.values) {
        Directory level;
        if (!detail::read_dir(r, f.bigtiff, off, level)) {
          return f;
        }
        p.levels.push_back(level);
      }
    }
    at = p.dir.next;
    f.pages.push_back(p);
  }
  f.ok = true;
  return f;
}

} // namespace tiff_walk

#endif // GHOTI_IO_GIMG_TESTS_CODEC_TIFF_WALK_H
