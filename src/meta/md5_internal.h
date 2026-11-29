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
 * MD5 (RFC 1321), for the one place a format names it: the GUID that ties a
 * JPEG's extended XMP to its main packet is the MD5 digest of the extended
 * serialization, written as 32 hexadecimal digits (Adobe XMP Specification
 * Part 3). It is an identifier there, not a security measure, and nothing in
 * this library uses it as one.
 */

#ifndef GHOTI_IO_GIMG_SRC_META_MD5_INTERNAL_H
#define GHOTI_IO_GIMG_SRC_META_MD5_INTERNAL_H

#include <ghoti.io/image/macros.h>

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** The digest of @p len bytes at @p data (NULL only when @p len is 0). */
void gimg_md5(const void * data, size_t len, uint8_t out[16]);

/** The digest of @p len bytes at @p data as 32 uppercase hexadecimal digits
 * and a terminating NUL. */
void gimg_md5_hex(const void * data, size_t len, char out[33]);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GIMG_SRC_META_MD5_INTERNAL_H
