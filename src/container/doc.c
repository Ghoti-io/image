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
 * Document and item create/destroy and accessors.
 */

#include <string.h>

#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/raster.h>

#include "../codec/codec_internal.h"
#include "../core/alloc_internal.h"
#include "../core/limits_guard_internal.h"
#include "../core/safe_math_internal.h"
#include "../raster/raster_internal.h"
#include "doc_internal.h"

GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_create(GIMG_Doc ** out_doc) {
  return gimg_doc_create_with_allocator(NULL, out_doc);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_create_with_allocator(
    const GIMG_Allocator * allocator, GIMG_Doc ** out_doc) {
  if (!out_doc) {
    return GIMG_ERR_INVALID;
  }
  allocator = gimg_alloc_or_default(allocator);
  GIMG_Doc * doc = (GIMG_Doc *)gimg_malloc(allocator, sizeof(GIMG_Doc));
  if (!doc) {
    return GIMG_ERR_OOM;
  }
  // Zero the whole structure: the fields below are assigned individually,
  // so anything added to GIMG_Doc later would otherwise start as whatever
  // malloc returned.
  memset(doc, 0, sizeof(*doc));
  doc->allocator = allocator;
  doc->item_count = 1;
  doc->items = (GIMG_Item *)gimg_malloc(allocator, sizeof(GIMG_Item));
  if (!doc->items) {
    gimg_free(allocator, doc);
    return GIMG_ERR_OOM;
  }
  doc->loaded_by_codec = NULL;
  doc->coded_item_count = 0u; // Not recorded; set by gimg_doc_load().
  doc->codec_private = NULL;
  doc->meta_raw = NULL;
  doc->meta_common = NULL;
  gimg_item_init(&doc->items[0], doc, 0u);
  *out_doc = doc;
  return GIMG_OK;
}

GIMG_API void gimg_doc_destroy(GIMG_Doc * doc) {
  if (!doc) {
    return;
  }
  if (doc->meta_common) {
    gimg_meta_common_destroy(doc->meta_common);
    doc->meta_common = NULL;
  }
  if (doc->meta_raw) {
    gimg_meta_raw_destroy(doc->meta_raw);
    doc->meta_raw = NULL;
  }
  if (doc->loaded_by_codec && doc->codec_private) {
    GIMG_Codec * c = (GIMG_Codec *)doc->loaded_by_codec;
    if (c->free_doc_private) {
      c->free_doc_private(c, doc->codec_private);
    }
  }
  if (doc->items) {
    for (size_t i = 0; i < doc->item_count; i++) {
      if (doc->items[i].raster) {
        gimg_raster_destroy_attached(doc->items[i].raster);
        doc->items[i].raster = NULL;
      }
      gimg_item_drop_own_meta(&doc->items[i]);
    }
  }
  const GIMG_Allocator * alloc = doc->allocator;
  gimg_free(alloc, doc->items);
  gimg_free(alloc, doc);
}

GIMG_API size_t gimg_doc_item_count(const GIMG_Doc * doc) {
  return doc ? doc->item_count : 0;
}

GIMG_API GIMG_Item * gimg_doc_item(const GIMG_Doc * doc, size_t index) {
  if (!doc || !doc->items || index >= doc->item_count) {
    return NULL;
  }
  return &doc->items[index];
}

void gimg_item_init(GIMG_Item * item, GIMG_Doc * doc, size_t index) {
  if (!item) {
    return;
  }
  memset(item, 0, sizeof(*item));
  item->index = index;
  item->doc = doc;
  item->dispose_op = GIMG_DISPOSE_NONE;
  item->blend_op = GIMG_BLEND_SOURCE;
  item->role = GIMG_ITEM_IMAGE;
  item->role_subject = index;
}

/** Whether @p role is one that is *of* another item, which it names. */
static bool role_has_subject(GIMG_Item_Role role) {
  return role != GIMG_ITEM_IMAGE && role != GIMG_ITEM_FRAME;
}

/**
 * Make @p item ::GIMG_ITEM_IMAGE when its role's subject is not another item
 * of its document - the item itself, or an index at or past the item count.
 *
 * The one rule for a subject: gimg_item_set_role() refuses one that names
 * nothing, and the two operations that could otherwise leave one behind -
 * gimg_doc_set_item_count() cutting the subject off, gimg_item_copy() taking
 * an index into a document where it means nothing - call this, so no item
 * is ever a thumbnail, level or alternate of nothing. IMAGE, not FRAME: what
 * remains is a picture, and nothing says it is a moment of an animation.
 */
static void item_drop_dangling_role(GIMG_Item * item) {
  if (role_has_subject(item->role) &&
      (item->role_subject == item->index || !item->doc ||
          item->role_subject >= item->doc->item_count)) {
    item->role = GIMG_ITEM_IMAGE;
    item->role_subject = item->index;
  }
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_set_item_count(GIMG_Doc * doc, size_t count) {
  if (!doc || count < 1) {
    return GIMG_ERR_INVALID;
  }
  const GIMG_Allocator * alloc = doc->allocator;
  if (count == doc->item_count) {
    return GIMG_OK;
  }
  size_t item_bytes = 0;
  if (!gcu_safe_mul_size(count, sizeof(GIMG_Item), &item_bytes)) {
    return GIMG_ERR_LIMIT;
  }
  GIMG_Item * new_items = (GIMG_Item *)gimg_malloc(alloc, item_bytes);
  if (!new_items) {
    return GIMG_ERR_OOM;
  }
  size_t copy_count = count < doc->item_count ? count : doc->item_count;
  if (copy_count > 0) {
    memcpy(new_items, doc->items, copy_count * sizeof(GIMG_Item));
  }
  for (size_t i = copy_count; i < count; i++) {
    gimg_item_init(&new_items[i], doc, i);
  }
  if (count < doc->item_count) {
    for (size_t i = count; i < doc->item_count; i++) {
      if (doc->items[i].raster) {
        gimg_raster_destroy_attached(doc->items[i].raster);
      }
      gimg_item_drop_own_meta(&doc->items[i]);
    }
  }
  for (size_t i = 0; i < count; i++) {
    new_items[i].doc = doc;
    new_items[i].index = i;
  }
  gimg_free(alloc, doc->items);
  doc->items = new_items;
  doc->item_count = count;
  // A thumbnail, level or alternate of an item cut off is of nothing, and a
  // role's subject always names another item of its document (see
  // gimg_item_set_role()): such an item is a picture in its own right now.
  // After the count is the new one, which is what the rule reads.
  for (size_t i = 0; i < count; i++) {
    item_drop_dangling_role(&doc->items[i]);
  }
  // An item cut off takes its coded data with it: growing the document again
  // makes a new, empty item at that index, not the old one back.
  if (doc->coded_item_count != 0u && count < doc->coded_item_count) {
    doc->coded_item_count = count;
  }
  return GIMG_OK;
}

GIMG_API int gimg_doc_loop_count(const GIMG_Doc * doc, uint32_t * out_count) {
  if (!doc || !doc->has_loop_count) {
    return 0;
  }
  if (out_count) {
    *out_count = doc->loop_count;
  }
  return 1;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_set_loop_count(
    GIMG_Doc * doc, uint32_t count) {
  if (!doc) {
    return GIMG_ERR_INVALID;
  }
  doc->loop_count = count;
  doc->has_loop_count = 1;
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_clear_loop_count(GIMG_Doc * doc) {
  if (!doc) {
    return GIMG_ERR_INVALID;
  }
  doc->loop_count = 0;
  doc->has_loop_count = 0;
  return GIMG_OK;
}

GIMG_API int gimg_doc_background_color(
    const GIMG_Doc * doc, uint8_t * out_rgba) {
  if (!doc || !doc->has_background) {
    return 0;
  }
  if (out_rgba) {
    memcpy(out_rgba, doc->background, sizeof(doc->background));
  }
  return 1;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_set_background_color(
    GIMG_Doc * doc, const uint8_t * rgba) {
  if (!doc || !rgba) {
    return GIMG_ERR_INVALID;
  }
  memcpy(doc->background, rgba, sizeof(doc->background));
  doc->has_background = 1;
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_clear_background_color(
    GIMG_Doc * doc) {
  if (!doc) {
    return GIMG_ERR_INVALID;
  }
  memset(doc->background, 0, sizeof(doc->background));
  doc->has_background = 0;
  return GIMG_OK;
}

GIMG_API int gimg_doc_pixel_aspect_ratio(
    const GIMG_Doc * doc, uint32_t * out_num, uint32_t * out_den) {
  if (!doc || !doc->has_aspect) {
    return 0;
  }
  if (out_num) {
    *out_num = doc->aspect_num;
  }
  if (out_den) {
    *out_den = doc->aspect_den;
  }
  return 1;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_set_pixel_aspect_ratio(
    GIMG_Doc * doc, uint32_t num, uint32_t den) {
  // A zero term is not a ratio, and storing one would hand the caller a
  // division by zero later dressed up as an answer.
  if (!doc || num == 0u || den == 0u) {
    return GIMG_ERR_INVALID;
  }
  doc->aspect_num = num;
  doc->aspect_den = den;
  doc->has_aspect = 1;
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_clear_pixel_aspect_ratio(
    GIMG_Doc * doc) {
  if (!doc) {
    return GIMG_ERR_INVALID;
  }
  doc->aspect_num = 0;
  doc->aspect_den = 0;
  doc->has_aspect = 0;
  return GIMG_OK;
}

GIMG_API int gimg_item_pixel_aspect_ratio(
    const GIMG_Item * item, uint32_t * out_num, uint32_t * out_den) {
  if (!item) {
    return 0;
  }
  if (!item->own_aspect) {
    return gimg_doc_pixel_aspect_ratio(item->doc, out_num, out_den);
  }
  if (!item->has_own_aspect) {
    return 0;
  }
  if (out_num) {
    *out_num = item->aspect_num;
  }
  if (out_den) {
    *out_den = item->aspect_den;
  }
  return 1;
}

GIMG_API int gimg_item_has_own_pixel_aspect_ratio(const GIMG_Item * item) {
  return item && item->index != 0u && item->own_aspect ? 1 : 0;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_set_pixel_aspect_ratio(
    GIMG_Item * item, uint32_t num, uint32_t den) {
  // The document's own refusal, for the same reason: a zero term is not a
  // ratio.
  if (!item || num == 0u || den == 0u) {
    return GIMG_ERR_INVALID;
  }
  if (item->index == 0u) {
    // The first item's ratio is the document's.
    return gimg_doc_set_pixel_aspect_ratio(item->doc, num, den);
  }
  item->own_aspect = 1;
  item->has_own_aspect = 1;
  item->aspect_num = num;
  item->aspect_den = den;
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_clear_pixel_aspect_ratio(
    GIMG_Item * item) {
  if (!item) {
    return GIMG_ERR_INVALID;
  }
  if (item->index == 0u) {
    return gimg_doc_clear_pixel_aspect_ratio(item->doc);
  }
  item->own_aspect = 1;
  item->has_own_aspect = 0;
  item->aspect_num = 0u;
  item->aspect_den = 0u;
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_share_doc_pixel_aspect_ratio(
    GIMG_Item * item) {
  if (!item) {
    return GIMG_ERR_INVALID;
  }
  item->own_aspect = 0;
  item->has_own_aspect = 0;
  item->aspect_num = 0u;
  item->aspect_den = 0u;
  return GIMG_OK;
}

/**
 * What @p src states about its pixel aspect ratio, given to @p dst: its own
 * statement, or sharing @p dst's document's when @p src shares its own (the
 * first item always does: its ratio is its document's). The rule
 * item_copy_own_meta() follows, and for the same reason a first item as the
 * destination is left alone: its ratio is its document's, which the copy of
 * one item does not replace.
 */
static void item_copy_own_aspect(GIMG_Item * dst, const GIMG_Item * src) {
  if (dst->index == 0u) {
    return;
  }
  const bool own = src->index != 0u && src->own_aspect;
  dst->own_aspect = own ? 1 : 0;
  dst->has_own_aspect = own ? src->has_own_aspect : 0;
  dst->aspect_num = own ? src->aspect_num : 0u;
  dst->aspect_den = own ? src->aspect_den : 0u;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_frame_delay(
    const GIMG_Item * item, uint16_t * out_num, uint16_t * out_den) {
  if (!item || !out_num || !out_den) {
    return GIMG_ERR_INVALID;
  }
  *out_num = item->frame_delay_num;
  *out_den = item->frame_delay_den;
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_set_frame_delay(
    GIMG_Item * item, uint16_t num, uint16_t den) {
  if (!item) {
    return GIMG_ERR_INVALID;
  }
  item->frame_delay_num = num;
  item->frame_delay_den = den;
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_hotspot(
    const GIMG_Item * item, uint16_t * out_x, uint16_t * out_y) {
  if (!item || !out_x || !out_y) {
    return GIMG_ERR_INVALID;
  }
  *out_x = item->hotspot_x;
  *out_y = item->hotspot_y;
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_set_hotspot(
    GIMG_Item * item, uint16_t x, uint16_t y) {
  if (!item) {
    return GIMG_ERR_INVALID;
  }
  item->hotspot_x = x;
  item->hotspot_y = y;
  return GIMG_OK;
}

GIMG_API GIMG_Dispose_Op gimg_item_dispose_op(const GIMG_Item * item) {
  return item ? item->dispose_op : GIMG_DISPOSE_NONE;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_set_dispose_op(
    GIMG_Item * item, GIMG_Dispose_Op op) {
  if (!item || (unsigned)op >= (unsigned)GIMG_DISPOSE_OP_COUNT) {
    return GIMG_ERR_INVALID;
  }
  item->dispose_op = op;
  return GIMG_OK;
}

GIMG_API GIMG_Blend_Op gimg_item_blend_op(const GIMG_Item * item) {
  return item ? item->blend_op : GIMG_BLEND_SOURCE;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_set_blend_op(
    GIMG_Item * item, GIMG_Blend_Op op) {
  if (!item || (unsigned)op >= (unsigned)GIMG_BLEND_OP_COUNT) {
    return GIMG_ERR_INVALID;
  }
  item->blend_op = op;
  return GIMG_OK;
}

GIMG_API GIMG_Raster * gimg_item_raster(const GIMG_Item * item) {
  return item ? item->raster : NULL;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_set_raster(
    GIMG_Item * item, GIMG_Raster * raster) {
  if (!item) {
    return GIMG_ERR_INVALID;
  }
  if (raster && raster == item->raster) {
    // Destroying the old raster first would leave the item holding a freed
    // one, which is what this did until 2026-11.
    return GIMG_OK;
  }
  if (raster && raster->attached) {
    return GIMG_ERR_INVALID; // Another item's: both would free it.
  }
  gimg_item_adopt_raster(item, raster);
  return GIMG_OK;
}

void gimg_item_adopt_raster(GIMG_Item * item, GIMG_Raster * raster) {
  if (raster == item->raster) {
    return;
  }
  gimg_raster_destroy_attached(item->raster);
  item->raster = raster;
  // Another raster is not the one the file's bytes hold, even should it land
  // at the old one's address.
  item->raw_raster = NULL;
  item->raw_generation = 0u;
  if (raster) {
    raster->attached = true;
  }
}

void gimg_raster_note_decode(GIMG_Raster * raster, const GIMG_Item * item) {
  if (!raster || !item || !item->doc) {
    return;
  }
  raster->decoded_from = item->doc->load_serial;
  raster->decoded_item = item->index;
  raster->decoded_generation = gimg_raster_generation(raster);
  raster->decoded_color_generation = raster->color_generation;
}

bool gimg_item_holds_decode(const GIMG_Item * item) {
  if (!item || !item->doc) {
    return false;
  }
  const GIMG_Doc * doc = item->doc;
  const GIMG_Raster * raster = item->raster;
  if (!raster) {
    return doc->coded_item_count == 0u || item->index < doc->coded_item_count;
  }
  return doc->load_serial != 0u && raster->decoded_from == doc->load_serial &&
      raster->decoded_item == item->index &&
      gimg_raster_generation(raster) == raster->decoded_generation;
}

bool gimg_item_color_edited(const GIMG_Item * item) {
  if (!item || !item->doc || !item->raster) {
    return false;
  }
  const GIMG_Doc * doc = item->doc;
  const GIMG_Raster * raster = item->raster;
  return !(doc->load_serial != 0u && raster->decoded_from == doc->load_serial &&
      raster->decoded_item == item->index &&
      raster->color_generation == raster->decoded_color_generation);
}

size_t gimg_doc_static_item(const GIMG_Doc * doc) {
  for (size_t i = 0; doc && i < doc->item_count; i++) {
    if (doc->items[i].role == GIMG_ITEM_STATIC_IMAGE) {
      return i;
    }
  }
  return 0u;
}

void gimg_item_mark_raw_raster(GIMG_Item * item) {
  if (!item) {
    return;
  }
  item->raw_raster = item->raster;
  item->raw_generation = gimg_raster_generation(item->raster);
}

bool gimg_item_holds_raw_raster(const GIMG_Item * item) {
  return item && item->raster && item->raw_raster == item->raster &&
      gimg_raster_generation(item->raster) == item->raw_generation;
}

GIMG_API GIMG_Meta_Raw * gimg_doc_meta_raw(const GIMG_Doc * doc) {
  return doc ? doc->meta_raw : NULL;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_ensure_meta_raw(
    GIMG_Doc * doc, GIMG_Meta_Raw ** out_raw) {
  if (!doc || !out_raw) {
    return GIMG_ERR_INVALID;
  }
  *out_raw = NULL;
  if (doc->meta_raw) {
    *out_raw = doc->meta_raw;
    return GIMG_OK;
  }
  GIMG_Result r =
      gimg_meta_raw_create_with_allocator(doc->allocator, &doc->meta_raw);
  if (r != GIMG_OK) {
    return r;
  }
  *out_raw = doc->meta_raw;
  return GIMG_OK;
}

GIMG_API GIMG_Meta_Common * gimg_doc_meta_common(const GIMG_Doc * doc) {
  return doc ? doc->meta_common : NULL;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_ensure_meta_common(
    GIMG_Doc * doc, GIMG_Meta_Common ** out_meta) {
  if (!doc || !out_meta) {
    return GIMG_ERR_INVALID;
  }
  *out_meta = NULL;
  if (doc->meta_common) {
    *out_meta = doc->meta_common;
    return GIMG_OK;
  }
  GIMG_Result r = gimg_meta_common_create_with_allocator(
      doc->allocator, &doc->meta_common);
  if (r != GIMG_OK) {
    return r;
  }
  *out_meta = doc->meta_common;
  return GIMG_OK;
}

void gimg_item_drop_own_meta(GIMG_Item * item) {
  if (!item) {
    return;
  }
  gimg_meta_raw_destroy(item->own_raw);
  gimg_meta_common_destroy(item->own_common);
  item->own_raw = NULL;
  item->own_common = NULL;
}

GIMG_NODISCARD GIMG_Result gimg_item_adopt_own_meta(
    GIMG_Item * item, GIMG_Meta_Raw * raw, GIMG_Meta_Common * common) {
  if (!item || !item->doc || item->index == 0u) {
    gimg_meta_raw_destroy(raw);
    gimg_meta_common_destroy(common);
    return GIMG_ERR_INTERNAL;
  }
  GIMG_Result r = GIMG_OK;
  if (!raw) {
    r = gimg_meta_raw_create_with_allocator(item->doc->allocator, &raw);
  }
  if (r == GIMG_OK && !common) {
    r = gimg_meta_common_create_with_allocator(item->doc->allocator, &common);
  }
  if (r != GIMG_OK) {
    gimg_meta_raw_destroy(raw);
    gimg_meta_common_destroy(common);
    return r;
  }
  gimg_item_drop_own_meta(item);
  item->own_raw = raw;
  item->own_common = common;
  return GIMG_OK;
}

GIMG_API GIMG_Meta_Raw * gimg_item_meta_raw(const GIMG_Item * item) {
  if (!item) {
    return NULL;
  }
  if (item->own_raw) {
    return item->own_raw;
  }
  return item->doc ? item->doc->meta_raw : NULL;
}

GIMG_API GIMG_Meta_Common * gimg_item_meta_common(const GIMG_Item * item) {
  if (!item) {
    return NULL;
  }
  if (item->own_common) {
    return item->own_common;
  }
  return item->doc ? item->doc->meta_common : NULL;
}

GIMG_API int gimg_item_has_own_meta(const GIMG_Item * item) {
  return item && (item->own_raw || item->own_common) ? 1 : 0;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_ensure_own_meta(GIMG_Item * item,
    GIMG_Meta_Raw ** out_raw, GIMG_Meta_Common ** out_common) {
  if (out_raw) {
    *out_raw = NULL;
  }
  if (out_common) {
    *out_common = NULL;
  }
  if (!item) {
    return GIMG_ERR_INVALID;
  }
  if (!item->doc) {
    return GIMG_ERR_INTERNAL; // Every item belongs to a document.
  }
  GIMG_Doc * doc = item->doc;
  GIMG_Result r = GIMG_OK;
  if (item->index == 0u) {
    // The first item's metadata is the document's.
    GIMG_Meta_Raw * raw = NULL;
    GIMG_Meta_Common * common = NULL;
    r = gimg_doc_ensure_meta_raw(doc, &raw);
    if (r == GIMG_OK) {
      r = gimg_doc_ensure_meta_common(doc, &common);
    }
    if (r != GIMG_OK) {
      return r;
    }
    if (out_raw) {
      *out_raw = raw;
    }
    if (out_common) {
      *out_common = common;
    }
    return GIMG_OK;
  }
  if (!item->own_raw) {
    // A copy of what it shared, so that nothing it carries changes until the
    // caller changes it.
    GIMG_Meta_Raw * raw = NULL;
    GIMG_Meta_Common * common = NULL;
    r = gimg_meta_raw_copy_with_allocator(doc->allocator, doc->meta_raw, &raw);
    if (r == GIMG_OK) {
      r = gimg_meta_common_copy_with_allocator(
          doc->allocator, doc->meta_common, &common);
    }
    if (r != GIMG_OK) {
      gimg_meta_raw_destroy(raw);
      return r;
    }
    r = gimg_item_adopt_own_meta(item, raw, common);
    if (r != GIMG_OK) {
      return r;
    }
  }
  if (out_raw) {
    *out_raw = item->own_raw;
  }
  if (out_common) {
    *out_common = item->own_common;
  }
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_share_doc_meta(GIMG_Item * item) {
  if (!item) {
    return GIMG_ERR_INVALID;
  }
  gimg_item_drop_own_meta(item);
  return GIMG_OK;
}

/**
 * Give @p dst a copy of @p src's own metadata, or leave it sharing its
 * document's when @p src shares (see gimg_item_copy()). A first item as the
 * destination is left alone: its metadata is its document's.
 */
GIMG_NODISCARD static GIMG_Result item_copy_own_meta(
    const GIMG_Item * src, GIMG_Item * dst) {
  if (dst->index == 0u) {
    return GIMG_OK;
  }
  if (!src->own_raw && !src->own_common) {
    gimg_item_drop_own_meta(dst);
    return GIMG_OK;
  }
  const GIMG_Allocator * alloc = dst->doc ? dst->doc->allocator : NULL;
  GIMG_Meta_Raw * raw = NULL;
  GIMG_Meta_Common * common = NULL;
  GIMG_Result r = gimg_meta_raw_copy_with_allocator(alloc, src->own_raw, &raw);
  if (r == GIMG_OK) {
    r = gimg_meta_common_copy_with_allocator(alloc, src->own_common, &common);
  }
  if (r != GIMG_OK) {
    gimg_meta_raw_destroy(raw);
    return r;
  }
  return gimg_item_adopt_own_meta(dst, raw, common);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_copy(const GIMG_Doc * src, GIMG_Doc ** out_doc) {
  return gimg_doc_copy_with_allocator(NULL, src, out_doc);
}

// Document copy: duplicate structure and attached rasters for save variants or
// moving to another doc. Copied: item count; per-item frame_delay, dispose_op,
// blend_op; attached rasters (via gimg_raster_copy); each item's own metadata
// (deep) and own pixel aspect ratio; meta_common (deep); meta_raw (deep); the
// document's loop count, background colour and pixel aspect ratio. Not copied: loaded_by_codec,
// codec_private — the result is
// a synthetic document. Items without an attached raster (e.g. loaded but not
// decoded) yield items with no raster in the copy. Caller owns the new doc.
/**
 * Copy what an item says about itself - frame delay, dispose and blend ops,
 * role and hotspot - but not its raster or metadata. The one copy of these,
 * for gimg_doc_copy() and gimg_item_copy() both: each used to spell them out
 * field by field, and the role was very nearly added to only one. Assigned
 * rather than set: the values are an item's, so already in range. A subject
 * is copied as the index it is, which in another document names the item at
 * that index there; one that names nothing in @p dst's document - @p dst
 * itself, or past its last item - makes @p dst an IMAGE instead
 * (item_drop_dangling_role()).
 */
static void item_copy_fields(GIMG_Item * dst, const GIMG_Item * src) {
  dst->frame_delay_num = src->frame_delay_num;
  dst->frame_delay_den = src->frame_delay_den;
  dst->dispose_op = src->dispose_op;
  dst->blend_op = src->blend_op;
  dst->role = src->role;
  dst->role_subject =
      role_has_subject(src->role) ? src->role_subject : dst->index;
  item_drop_dangling_role(dst);
  dst->hotspot_x = src->hotspot_x;
  dst->hotspot_y = src->hotspot_y;
}

GIMG_NODISCARD static GIMG_Result doc_copy(const GIMG_Allocator * allocator,
    const gimg_limits_guard_t * guard, const GIMG_Doc * src,
    GIMG_Doc ** out_doc) {
  if (!src || !out_doc) {
    return GIMG_ERR_INVALID;
  }
  *out_doc = NULL;
  GIMG_Result r = gimg_doc_create_with_allocator(allocator, out_doc);
  if (r != GIMG_OK) {
    return r;
  }
  GIMG_Doc * doc = *out_doc;
  size_t n = gimg_doc_item_count(src);
  if (n > 1) {
    r = gimg_doc_set_item_count(doc, n);
    if (r != GIMG_OK) {
      gimg_doc_destroy(doc);
      *out_doc = NULL;
      return r;
    }
  }
  // Unlike codec_private, the loop count, background and pixel shape are
  // properties of the picture rather than of the codec that read it, so they
  // survive into the synthetic copy - which is what makes "load, copy, save"
  // preserve how many times to play. Assigned, as the item fields are below:
  // they are a document's, so already ones the setters accept.
  memcpy(doc->background, src->background, sizeof(doc->background));
  doc->has_background = src->has_background;
  doc->aspect_num = src->aspect_num;
  doc->aspect_den = src->aspect_den;
  doc->has_aspect = src->has_aspect;
  doc->loop_count = src->loop_count;
  doc->has_loop_count = src->has_loop_count;
  for (size_t i = 0; i < n; i++) {
    const GIMG_Item * si = gimg_doc_item(src, i);
    GIMG_Item * di = gimg_doc_item(doc, i);
    if (!si || !di) {
      continue;
    }
    item_copy_fields(di, si);
    item_copy_own_aspect(di, si);
    GIMG_Raster * sr = gimg_item_raster(si);
    if (sr) {
      GIMG_Raster * copy_r = NULL;
      r = guard && !gimg_limits_guard_pixels_ok(guard, gimg_raster_width(sr),
                       gimg_raster_height(sr))
          ? GIMG_ERR_LIMIT
          : gimg_raster_copy_with_allocator(doc->allocator, sr, &copy_r);
      if (r != GIMG_OK) {
        gimg_doc_destroy(doc);
        *out_doc = NULL;
        return r;
      }
      gimg_item_adopt_raster(di, copy_r);
      // A copy of the raster the file's bytes hold is held by the copy of
      // those bytes (the raw blocks are copied below, each naming the same
      // item).
      if (gimg_item_holds_raw_raster(si)) {
        gimg_item_mark_raw_raster(di);
      }
    }
    r = item_copy_own_meta(si, di);
    if (r != GIMG_OK) {
      gimg_doc_destroy(doc);
      *out_doc = NULL;
      return r;
    }
  }
  if (src->meta_common) {
    r = gimg_meta_common_copy_with_allocator(doc->allocator, src->meta_common,
        &doc->meta_common);
    if (r != GIMG_OK) {
      gimg_doc_destroy(doc);
      *out_doc = NULL;
      return r;
    }
  }
  if (src->meta_raw) {
    r = gimg_meta_raw_copy_with_allocator(doc->allocator, src->meta_raw,
        &doc->meta_raw);
    if (r != GIMG_OK) {
      gimg_doc_destroy(doc);
      *out_doc = NULL;
      return r;
    }
  }
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_copy_with_allocator(
    const GIMG_Allocator * allocator, const GIMG_Doc * src,
    GIMG_Doc ** out_doc) {
  return doc_copy(allocator, NULL, src, out_doc);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_copy_with_allocator_and_limits(
    const GIMG_Allocator * allocator, const GIMG_Limits * limits,
    const GIMG_Doc * src, GIMG_Doc ** out_doc) {
  if (!src || !out_doc) {
    if (out_doc) {
      *out_doc = NULL;
    }
    return GIMG_ERR_INVALID;
  }
  gimg_limits_guard_t guard;
  if (gimg_limits_guard_open(&guard, limits) != GIMG_OK) {
    *out_doc = NULL;
    return GIMG_ERR_INVALID;
  }
  GIMG_Result r = doc_copy(allocator, guard.active ? &guard : NULL, src, out_doc);
  if (gimg_limits_guard_leave(&guard) && r != GIMG_ERR_LIMIT) {
    // Something was refused and the copy went on without it.
    gimg_doc_destroy(*out_doc);
    *out_doc = NULL;
    r = GIMG_ERR_LIMIT;
  }
  return r;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_copy_with_limits(const GIMG_Limits * limits,
    const GIMG_Doc * src, GIMG_Doc ** out_doc) {
  return gimg_doc_copy_with_allocator_and_limits(NULL, limits, src, out_doc);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_from_raster(const GIMG_Raster * raster,
    GIMG_Doc ** out_doc) {
  return gimg_doc_from_raster_with_allocator(NULL, raster, out_doc);
}

GIMG_NODISCARD static GIMG_Result doc_from_raster(const GIMG_Allocator * allocator,
    const gimg_limits_guard_t * guard, const GIMG_Raster * raster,
    GIMG_Doc ** out_doc) {
  if (!raster || !out_doc) {
    return GIMG_ERR_INVALID;
  }
  *out_doc = NULL;
  GIMG_Result r = gimg_doc_create_with_allocator(allocator, out_doc);
  if (r != GIMG_OK) {
    return r;
  }
  GIMG_Raster * copy_r = NULL;
  r = guard && !gimg_limits_guard_pixels_ok(guard, gimg_raster_width(raster),
                   gimg_raster_height(raster))
      ? GIMG_ERR_LIMIT
      : gimg_raster_copy_with_allocator(
            (*out_doc)->allocator, raster, &copy_r);
  if (r != GIMG_OK) {
    gimg_doc_destroy(*out_doc);
    *out_doc = NULL;
    return r;
  }
  gimg_item_adopt_raster(gimg_doc_item(*out_doc, 0), copy_r);
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_from_raster_with_allocator(
    const GIMG_Allocator * allocator, const GIMG_Raster * raster,
    GIMG_Doc ** out_doc) {
  return doc_from_raster(allocator, NULL, raster, out_doc);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_from_raster_with_allocator_and_limits(
    const GIMG_Allocator * allocator, const GIMG_Limits * limits,
    const GIMG_Raster * raster, GIMG_Doc ** out_doc) {
  if (!raster || !out_doc) {
    if (out_doc) {
      *out_doc = NULL;
    }
    return GIMG_ERR_INVALID;
  }
  gimg_limits_guard_t guard;
  if (gimg_limits_guard_open(&guard, limits) != GIMG_OK) {
    *out_doc = NULL;
    return GIMG_ERR_INVALID;
  }
  GIMG_Result r = doc_from_raster(
      allocator, guard.active ? &guard : NULL, raster, out_doc);
  if (gimg_limits_guard_leave(&guard) && r != GIMG_ERR_LIMIT) {
    gimg_doc_destroy(*out_doc);
    *out_doc = NULL;
    r = GIMG_ERR_LIMIT;
  }
  return r;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_from_raster_with_limits(
    const GIMG_Limits * limits, const GIMG_Raster * raster,
    GIMG_Doc ** out_doc) {
  return gimg_doc_from_raster_with_allocator_and_limits(
      NULL, limits, raster, out_doc);
}

GIMG_API GIMG_Item_Role gimg_item_role(const GIMG_Item * item) {
  return item ? item->role : GIMG_ITEM_IMAGE;
}

GIMG_API size_t gimg_item_role_subject(const GIMG_Item * item) {
  return item ? item->role_subject : 0u;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_set_role(
    GIMG_Item * item, GIMG_Item_Role role, size_t subject) {
  if (!item || (unsigned)role >= (unsigned)GIMG_ITEM_ROLE_COUNT) {
    return GIMG_ERR_INVALID;
  }
  // A thumbnail, level or alternate is of another item of its document: of
  // itself, or of an index past the end, it is of nothing.
  if (role_has_subject(role) &&
      (subject == item->index || !item->doc ||
          subject >= item->doc->item_count)) {
    return GIMG_ERR_INVALID;
  }
  item->role = role;
  // IMAGE and FRAME are not *of* anything, so the subject is the item itself
  // rather than whatever the caller happened to pass.  That way a caller may
  // read gimg_item_role_subject() without first testing the role.
  item->role_subject = role_has_subject(role) ? subject : item->index;
  return GIMG_OK;
}

GIMG_NODISCARD static GIMG_Result item_copy(const gimg_limits_guard_t * guard,
    const GIMG_Item * src_item, GIMG_Item * dst_item) {
  if (!src_item || !dst_item) {
    return GIMG_ERR_INVALID;
  }
  GIMG_Raster * sr = gimg_item_raster(src_item);
  if (sr) {
    const GIMG_Allocator * alloc = dst_item->doc ? dst_item->doc->allocator
                                                  : NULL;
    GIMG_Raster * copy_r = NULL;
    if (guard && !gimg_limits_guard_pixels_ok(guard, gimg_raster_width(sr),
                     gimg_raster_height(sr))) {
      return GIMG_ERR_LIMIT;
    }
    GIMG_Result r = gimg_raster_copy_with_allocator(alloc, sr, &copy_r);
    if (r != GIMG_OK) {
      return r;
    }
    // The metadata before the raster is replaced, so that a refusal leaves
    // the destination as it was.
    r = item_copy_own_meta(src_item, dst_item);
    if (r != GIMG_OK) {
      gimg_raster_destroy(copy_r);
      return r;
    }
    item_copy_fields(dst_item, src_item);
    item_copy_own_aspect(dst_item, src_item);
    gimg_item_adopt_raster(dst_item, copy_r);
  }
  else {
    GIMG_Result r = item_copy_own_meta(src_item, dst_item);
    if (r != GIMG_OK) {
      return r;
    }
    item_copy_fields(dst_item, src_item);
    item_copy_own_aspect(dst_item, src_item);
    gimg_item_adopt_raster(dst_item, NULL);
  }
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_copy(const GIMG_Item * src_item,
    GIMG_Item * dst_item) {
  return item_copy(NULL, src_item, dst_item);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_copy_with_limits(const GIMG_Item * src_item,
    GIMG_Item * dst_item, const GIMG_Limits * limits) {
  if (!src_item || !dst_item) {
    return GIMG_ERR_INVALID;
  }
  gimg_limits_guard_t guard;
  if (gimg_limits_guard_open(&guard, limits) != GIMG_OK) {
    return GIMG_ERR_INVALID;
  }
  const GIMG_Result r = item_copy(guard.active ? &guard : NULL, src_item, dst_item);
  return gimg_limits_guard_close(&guard, r, NULL);
}
