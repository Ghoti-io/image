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
 * The result of a public call the library makes with arguments it built.
 */

#ifndef GHOTI_IO_GIMG_SRC_CORE_RESULT_INTERNAL_H
#define GHOTI_IO_GIMG_SRC_CORE_RESULT_INTERNAL_H

#include <ghoti.io/image/macros.h>

#include <ghoti.io/image/core.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @p r, from a setter or accessor the library calls on an object it made with
 * values it checked (a loader labelling the items of the document it is
 * building, a writer reading the frame delay of an item it was handed): only
 * GIMG_ERR_INVALID can come back, and it would be the library's own mistake,
 * so it is reported as GIMG_ERR_INTERNAL rather than blamed on the caller.
 */
static inline GIMG_Result gimg_own_call(GIMG_Result r) {
  return r == GIMG_OK ? GIMG_OK : GIMG_ERR_INTERNAL;
}

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GIMG_SRC_CORE_RESULT_INTERNAL_H
