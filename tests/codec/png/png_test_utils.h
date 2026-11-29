/**
 * @file
 *
 * Shared PNG test helpers: load reference files, raster hash, compare,
 * output-dir and write for encode tests. Link png_test_utils.o into
 * test_png_decode and test_png_encode. The build defines GIMG_TEST_DATA_PNG
 * to the path of tests/data/png/.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#ifndef GIMG_TESTS_CODEC_PNG_PNG_TEST_UTILS_H
#define GIMG_TESTS_CODEC_PNG_PNG_TEST_UTILS_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct GIMG_Raster;

namespace png_test {

/** Load a PNG reference file into a buffer (from GIMG_TEST_DATA_PNG path). */
bool load_png_file(const char * filename, std::vector<uint8_t> & out);

/**
 * FNV-1a 64-bit hash over a raster's samples (row-major, width*bpp per row),
 * gimg_test::pixel_hash() in tests/pixel_hash.h. Only pixel data is hashed,
 * not stride padding. A sample wider than a byte is hashed low byte first
 * whatever the host's byte order: a raster holds such a sample as a host-order
 * integer, so hashing its bytes as they lie gave a big-endian host other
 * hashes for the same values, and the goldens were taken on a little-endian
 * one.
 */
uint64_t raster_pixel_hash(const GIMG_Raster * raster);

/** Return true if two rasters have same dimensions, format, and pixel data. */
bool rasters_equal(const GIMG_Raster * a, const GIMG_Raster * b);

/** Output directory for encoded PNGs (tests/out/png). */
std::string png_output_dir(void);

/** Write PNG bytes to tests/out/png/ for verification. */
void write_png_output(const char * filename, const uint8_t * data, size_t size);

} // namespace png_test

#endif // GIMG_TESTS_CODEC_PNG_PNG_TEST_UTILS_H
