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
