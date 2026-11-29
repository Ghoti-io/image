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
 * The initialisers of the public structs with a header whose defaults are
 * all zero: the options and limits structs, the diagnostics list and the
 * stream callbacks. GIMG_Color_Transform_Options, whose default destination is
 * libs/color's, has its own in ops/color_transform.c.
 */

#include <ghoti.io/image/macros.h>

#include "struct_header_internal.h"

#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/ops.h>
#include <ghoti.io/image/stream.h>
#include <stddef.h>

// gimg_struct_init() writes the header at offsets 0 and 4.
#define GIMG_HEADER_AT_START(TYPE)                                             \
  _Static_assert(offsetof(TYPE, struct_size) == 0u &&                          \
          offsetof(TYPE, struct_magic) == sizeof(uint32_t),                    \
      #TYPE " does not start with its struct header")
GIMG_HEADER_AT_START(GIMG_Limits);
GIMG_HEADER_AT_START(GIMG_Load_Options);
GIMG_HEADER_AT_START(GIMG_Decode_Options);
GIMG_HEADER_AT_START(GIMG_Save_Options);
GIMG_HEADER_AT_START(GIMG_Save_Report);
GIMG_HEADER_AT_START(GIMG_Resize_Options);
GIMG_HEADER_AT_START(GIMG_Color_Transform_Options);
GIMG_HEADER_AT_START(GIMG_Quantize_Options);
GIMG_HEADER_AT_START(GIMG_Diagnostics);
GIMG_HEADER_AT_START(GIMG_Stream_Callbacks);

GIMG_API void gimg_limits_init(GIMG_Limits * limits, size_t struct_size) {
  (void)gimg_struct_init(
      limits, struct_size, sizeof(GIMG_Limits), GIMG_LIMITS_MAGIC);
}

GIMG_API void gimg_load_options_init(
    GIMG_Load_Options * options, size_t struct_size) {
  (void)gimg_struct_init(options, struct_size, sizeof(GIMG_Load_Options),
      GIMG_LOAD_OPTIONS_MAGIC);
}

GIMG_API void gimg_decode_options_init(
    GIMG_Decode_Options * options, size_t struct_size) {
  (void)gimg_struct_init(options, struct_size, sizeof(GIMG_Decode_Options),
      GIMG_DECODE_OPTIONS_MAGIC);
}

GIMG_API void gimg_save_options_init(
    GIMG_Save_Options * options, size_t struct_size) {
  (void)gimg_struct_init(options, struct_size, sizeof(GIMG_Save_Options),
      GIMG_SAVE_OPTIONS_MAGIC);
}

GIMG_API void gimg_save_report_init(
    GIMG_Save_Report * report, size_t struct_size) {
  (void)gimg_struct_init(report, struct_size, sizeof(GIMG_Save_Report),
      GIMG_SAVE_REPORT_MAGIC);
}

GIMG_API void gimg_resize_options_init(
    GIMG_Resize_Options * options, size_t struct_size) {
  // Zero is GIMG_FILTER_AUTO and GIMG_RESAMPLE_SPACE_ENCODED.
  (void)gimg_struct_init(options, struct_size, sizeof(GIMG_Resize_Options),
      GIMG_RESIZE_OPTIONS_MAGIC);
}

GIMG_API void gimg_quantize_options_init(
    GIMG_Quantize_Options * options, size_t struct_size) {
  (void)gimg_struct_init(options, struct_size, sizeof(GIMG_Quantize_Options),
      GIMG_QUANTIZE_OPTIONS_MAGIC);
}

GIMG_API void gimg_diagnostics_init(GIMG_Diagnostics * d, size_t struct_size) {
  // Empty, and the default allocator: NULL is the default.
  (void)gimg_struct_init(
      d, struct_size, sizeof(GIMG_Diagnostics), GIMG_DIAGNOSTICS_MAGIC);
}

GIMG_API void gimg_stream_callbacks_init(
    GIMG_Stream_Callbacks * callbacks, size_t struct_size) {
  (void)gimg_struct_init(callbacks, struct_size,
      sizeof(GIMG_Stream_Callbacks), GIMG_STREAM_CALLBACKS_MAGIC);
}
