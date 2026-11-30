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
 * An ICC profile for a test that carries one through a load, a decode or a
 * save and does not care which.
 *
 * The decoders leave a profile that is not one out of what they load (a
 * recovery), so the stand-ins the tests used to build - 128 bytes with
 * 'acsp' at 36 and nothing a parser could read - are no longer carried. This
 * is a real one, tests/data/icc/srgb_g22.icc, padded when a test wants a
 * given size or two that differ: the header's own size field still says 532,
 * and a parser reads that many, so the padding is bytes a carrier keeps and a
 * parser does not read.
 */

#ifndef GHOTI_IO_GIMG_TESTS_ICC_PROFILE_H
#define GHOTI_IO_GIMG_TESTS_ICC_PROFILE_H

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

/* Where tests/data/icc is, from whichever fixture directory this test program
 * is compiled with: each per-format one is tests/data/<format>. */
#if defined(GIMG_TEST_DATA_ROOT)
#define GIMG_TEST_ICC_DIR GIMG_TEST_DATA_ROOT "/icc/"
#elif defined(GIMG_TEST_DATA_BMP)
#define GIMG_TEST_ICC_DIR GIMG_TEST_DATA_BMP "/../icc/"
#elif defined(GIMG_TEST_DATA_TIFF)
#define GIMG_TEST_ICC_DIR GIMG_TEST_DATA_TIFF "/../icc/"
#elif defined(GIMG_TEST_DATA_ICO)
#define GIMG_TEST_ICC_DIR GIMG_TEST_DATA_ICO "/../icc/"
#elif defined(GIMG_TEST_DATA_WEBP)
#define GIMG_TEST_ICC_DIR GIMG_TEST_DATA_WEBP "/../icc/"
#elif defined(GIMG_TEST_DATA_GIF)
#define GIMG_TEST_ICC_DIR GIMG_TEST_DATA_GIF "/../icc/"
#elif defined(GIMG_TEST_DATA_JPEG)
#define GIMG_TEST_ICC_DIR GIMG_TEST_DATA_JPEG "/../icc/"
#elif defined(GIMG_TEST_DATA_PNG)
#define GIMG_TEST_ICC_DIR GIMG_TEST_DATA_PNG "/../icc/"
#else
#error "icc_profile.h needs a GIMG_TEST_DATA_* directory"
#endif

/** The bytes of tests/data/icc/@p name, or empty. */
inline std::vector<uint8_t> test_icc_file(const char * name) {
  std::ifstream f(std::string(GIMG_TEST_ICC_DIR) + name, std::ios::binary);
  return std::vector<uint8_t>(
      (std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

/** The size of tests/data/icc/srgb_g22.icc, the smallest test_icc_profile(). */
constexpr size_t kTestIccProfileSize = 532u;

/**
 * tests/data/icc/srgb_g22.icc, padded to @p size bytes (0: as it is) with a
 * pattern @p seed chooses, so two profiles of one size can differ. A @p size
 * below kTestIccProfileSize, or a missing file, aborts: a test given less
 * than a profile would be testing something else.
 */
inline std::vector<uint8_t> test_icc_profile(size_t size = 0, unsigned seed = 7) {
  std::vector<uint8_t> p = test_icc_file("srgb_g22.icc");
  if (p.size() != kTestIccProfileSize ||
      (size != 0u && size < kTestIccProfileSize)) {
    std::abort();
  }
  for (size_t i = p.size(); i < size; i++) {
    p.push_back(static_cast<uint8_t>((i * seed) & 0xFFu));
  }
  return p;
}

#endif // GHOTI_IO_GIMG_TESTS_ICC_PROFILE_H
