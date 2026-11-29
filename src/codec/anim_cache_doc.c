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
 * Which animation cache a document's codec state holds.  Kept apart from
 * anim_cache.c so that the cache knows nothing of the codecs that use it.
 */

#include <ghoti.io/image/macros.h>

#include <string.h>

#include "../container/doc_internal.h"
#include "anim_cache_internal.h"
#include "gif/gif_internal.h"
#include "png/png_internal.h"
#include "webp/webp_internal.h"

gimg_anim_cache_t * gimg_anim_cache_of(const GIMG_Doc * doc) {
  if (!doc || !doc->codec_private || !doc->loaded_by_codec) {
    return NULL;
  }
  const char * name = gimg_codec_name(doc->loaded_by_codec);
  if (!name) {
    return NULL;
  }
  if (!strcmp(name, "gif")) {
    return &((gimg_gif_doc_state_t *)doc->codec_private)->cache;
  }
  if (!strcmp(name, "png")) {
    gimg_png_doc_state_t * st = (gimg_png_doc_state_t *)doc->codec_private;
    return st->is_apng ? &st->cache : NULL;
  }
  if (!strcmp(name, "webp")) {
    return &((gimg_webp_doc_state_t *)doc->codec_private)->cache;
  }
  return NULL;
}
