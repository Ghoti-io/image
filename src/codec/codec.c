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
 * Codec registry, probe, load/save/decode stubs.
 */

#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/allocator.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/ops.h>
#include <ghoti.io/image/stream.h>
#include <ghoti.io/cutil/atomic.h>
#include <string.h>

#include "../container/doc_internal.h"
#include "../core/alloc_internal.h"
#include "../core/budget_internal.h"
#include "../core/diagnostics_internal.h"
#include "../core/struct_header_internal.h"
#include "../meta/meta_loss.h"
#include "../stream/stream_internal.h"
#include "anim_cache_internal.h"
#include "codec_internal.h"
#include "../core/result_internal.h"

#define REGISTRY_INITIAL 8

static GIMG_Codec ** gimg_codec_registry = NULL;
static size_t gimg_codec_registry_count = 0;
static size_t gimg_codec_registry_capacity = 0;
// Allocator for the registry array; set from the first registering codec so
// tests and embedders can use a custom allocator for registry storage.
static const GIMG_Allocator * gimg_codec_registry_alloc = NULL;

GIMG_API GIMG_NODISCARD GIMG_Result gimg_codec_create_stub(const char * name,
    const void * magic_bytes, size_t magic_len, GIMG_Codec ** out_codec) {
  return gimg_codec_create_stub_with_allocator(
      NULL, name, magic_bytes, magic_len, out_codec);
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_codec_create_stub_with_allocator(
    const GIMG_Allocator * allocator, const char * name,
    const void * magic_bytes, size_t magic_len, GIMG_Codec ** out_codec) {
  // A NULL name or out-parameter, or magic bytes of a length with no bytes
  // behind them, is the caller's argument being wrong (GIMG_ERR_INTERNAL, and
  // a stub with no magic, until 2026-11).
  if (!name || !out_codec || (!magic_bytes && magic_len > 0u)) {
    return GIMG_ERR_INVALID;
  }
  allocator = gimg_alloc_or_default(allocator);
  GIMG_Codec * c = (GIMG_Codec *)gimg_malloc(allocator, sizeof(GIMG_Codec));
  if (!c) {
    return GIMG_ERR_OOM;
  }
  c->allocator = allocator;
  c->name = (char *)gimg_malloc(allocator, strlen(name) + 1);
  if (!c->name) {
    gimg_free(allocator, c);
    return GIMG_ERR_OOM;
  }
  strcpy(c->name, name);
  c->magic_count = (magic_bytes && magic_len > 0) ? 1 : 0;
  c->magics = NULL;
  if (c->magic_count > 0) {
    c->magics = (gimg_codec_magic_t *)gimg_malloc(
        allocator, sizeof(gimg_codec_magic_t));
    if (!c->magics) {
      gimg_free(allocator, c->name);
      gimg_free(allocator, c);
      return GIMG_ERR_OOM;
    }
    unsigned char * copy = (unsigned char *)gimg_malloc(allocator, magic_len);
    if (!copy) {
      gimg_free(allocator, c->magics);
      gimg_free(allocator, c->name);
      gimg_free(allocator, c);
      return GIMG_ERR_OOM;
    }
    memcpy(copy, magic_bytes, magic_len);
    c->magics[0].bytes = copy;
    c->magics[0].length = magic_len;
    c->magics[0].offset = 0;
  }
  c->capabilities = 0;
  c->load_cb = NULL;
  c->save_cb = NULL;
  c->decode_cb = NULL;
  c->free_doc_private = NULL;
  c->probe_cb = NULL;
  *out_codec = c;
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_codec_add_magic(
    GIMG_Codec * codec, const void * bytes, size_t length, size_t offset) {
  if (!codec || !bytes || length == 0) {
    return GIMG_ERR_INTERNAL;
  }
  const GIMG_Allocator * alloc = gimg_alloc_or_default(codec->allocator);
  size_t grown = codec->magic_count + 1u;
  gimg_codec_magic_t * bigger = (gimg_codec_magic_t *)gimg_realloc(
      alloc, codec->magics, grown * sizeof(gimg_codec_magic_t));
  if (!bigger) {
    return GIMG_ERR_OOM;
  }
  codec->magics = bigger;
  unsigned char * copy = (unsigned char *)gimg_malloc(alloc, length);
  if (!copy) {
    // The array grew and the codec keeps it: one spare slot costs nothing and
    // magic_count still says how many are real.
    return GIMG_ERR_OOM;
  }
  memcpy(copy, bytes, length);
  codec->magics[codec->magic_count].bytes = copy;
  codec->magics[codec->magic_count].length = length;
  codec->magics[codec->magic_count].offset = offset;
  codec->magic_count = grown;
  return GIMG_OK;
}

void gimg_codec_set_free_doc_private(
    GIMG_Codec * codec, gimg_codec_free_doc_private_fn fn) {
  if (codec) {
    codec->free_doc_private = fn;
  }
}

void gimg_codec_set_load_cb(GIMG_Codec * codec, gimg_codec_load_fn fn) {
  if (codec) {
    codec->load_cb = fn;
  }
}

void gimg_codec_set_save_cb(GIMG_Codec * codec, gimg_codec_save_fn fn) {
  if (codec) {
    codec->save_cb = fn;
  }
}

void gimg_codec_set_decode_cb(GIMG_Codec * codec, gimg_codec_decode_fn fn) {
  if (codec) {
    codec->decode_cb = fn;
  }
}

void gimg_codec_set_probe_cb(GIMG_Codec * codec, gimg_codec_probe_fn fn) {
  if (codec) {
    codec->probe_cb = fn;
  }
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_codec_register(GIMG_Codec * codec) {
  if (!codec || !codec->name) {
    return GIMG_ERR_INVALID;
  }
  // A name already registered - the same codec twice, or another under its
  // name - is the caller's mistake, and the codec stays the caller's.
  for (size_t i = 0; i < gimg_codec_registry_count; i++) {
    if (strcmp(gimg_codec_registry[i]->name, codec->name) == 0) {
      return GIMG_ERR_INVALID;
    }
  }
  if (gimg_codec_registry_count >= gimg_codec_registry_capacity) {
    const GIMG_Allocator * alloc = (gimg_codec_registry_alloc != NULL)
        ? gimg_codec_registry_alloc
        : gimg_alloc_or_default(codec->allocator);
    if (gimg_codec_registry_alloc == NULL) {
      gimg_codec_registry_alloc = alloc;
    }
    size_t new_cap = gimg_codec_registry_capacity
        ? gimg_codec_registry_capacity * 2
        : REGISTRY_INITIAL;
    GIMG_Codec ** new_reg = (GIMG_Codec **)gimg_realloc(
        alloc, gimg_codec_registry, new_cap * sizeof(GIMG_Codec *));
    if (!new_reg) {
      return GIMG_ERR_OOM;
    }
    gimg_codec_registry = new_reg;
    gimg_codec_registry_capacity = new_cap;
  }
  gimg_codec_registry[gimg_codec_registry_count++] = codec;
  return GIMG_OK;
}

void gimg_codec_discard(GIMG_Codec * codec) {
  if (!codec) {
    return;
  }
  const GIMG_Allocator * alloc = gimg_alloc_or_default(codec->allocator);
  for (size_t i = 0; i < codec->magic_count; i++) {
    gimg_free(alloc, (void *)codec->magics[i].bytes);
  }
  gimg_free(alloc, codec->magics);
  gimg_free(alloc, codec->name);
  gimg_free(alloc, codec);
}

GIMG_API void gimg_codec_destroy(GIMG_Codec * codec) {
  if (!codec) {
    return;
  }
  // The registry's codecs are handed out by pointer and never taken back, so
  // freeing one would leave every holder of that pointer dangling.
  for (size_t i = 0; i < gimg_codec_registry_count; i++) {
    if (gimg_codec_registry[i] == codec) {
      return;
    }
  }
  gimg_codec_discard(codec);
}

void gimg_codec_register_builtin(GIMG_Codec * codec) {
  if (gimg_codec_register(codec) != GIMG_OK) {
    gimg_codec_discard(codec);
  }
}

GIMG_API size_t gimg_codec_count(void) {
  return gimg_codec_registry_count;
}

GIMG_API GIMG_Codec * gimg_codec_by_index(size_t index) {
  if (index >= gimg_codec_registry_count) {
    return NULL;
  }
  return gimg_codec_registry[index];
}

GIMG_API GIMG_Codec * gimg_codec_by_name(const char * name) {
  if (!name) {
    return NULL;
  }
  for (size_t i = 0; i < gimg_codec_registry_count; i++) {
    if (strcmp(gimg_codec_registry[i]->name, name) == 0) {
      return gimg_codec_registry[i];
    }
  }
  return NULL;
}

GIMG_API const char * gimg_codec_name(const GIMG_Codec * codec) {
  return codec ? codec->name : NULL;
}

GIMG_API unsigned int gimg_codec_capabilities(const GIMG_Codec * codec) {
  return codec ? codec->capabilities : 0;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_probe(
    GIMG_Stream * stream, GIMG_Probe_Result * result) {
  if (!stream || !result || gimg_stream_is_output(stream)) {
    return GIMG_ERR_INVALID;
  }
  result->format_name = NULL;
  result->confidence = 0;

  unsigned char peek_buf[32];
  size_t peeked = 0;
  GIMG_Result r = gimg_stream_peek(stream, peek_buf, sizeof(peek_buf), &peeked);
  // A stream that fails is reported as failing. Until 2026-11 this answered
  // "no match", so a load from a source with a read error said the format was
  // unsupported.
  if (r != GIMG_OK) {
    return r;
  }
  if (peeked == 0) {
    return GIMG_OK; // No match
  }

  for (size_t c = 0; c < gimg_codec_registry_count; c++) {
    GIMG_Codec * codec = gimg_codec_registry[c];
    for (size_t m = 0; m < codec->magic_count; m++) {
      gimg_codec_magic_t * mag = &codec->magics[m];
      if (mag->length == 0 || mag->bytes == NULL) {
        continue;
      }
      size_t need = mag->offset + mag->length;
      if (peeked < need) {
        continue;
      }
      if (memcmp(peek_buf + mag->offset, mag->bytes, mag->length) == 0) {
        // A weak magic needs a second look: decline and keep searching so a
        // four-byte pattern cannot claim a file that is not actually its
        // format. Strong magics leave probe_cb NULL and claim here.
        if (codec->probe_cb &&
            !codec->probe_cb(stream, peek_buf, peeked)) {
          continue;
        }
        result->format_name = codec->name;
        result->confidence = 100;
        return GIMG_OK;
      }
    }
  }
  return GIMG_OK;
}

/** Loads made so far, for GIMG_Doc.load_serial.  Zero-initialized storage is
 * the initial count. */
static GCU_Atomic_Size gimg_loads;

GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_load(GIMG_Stream * stream,
    const GIMG_Load_Options * options, GIMG_Diagnostics * diagnostics,
    GIMG_Doc ** out_doc) {
  if (!stream || !out_doc) {
    return GIMG_ERR_INVALID;
  }
  *out_doc = NULL;
  if (gimg_stream_is_output(stream)) {
    return GIMG_ERR_INVALID;
  }
  // The header first: until it is known to be the caller's initialised
  // struct, no other field of it means anything.
  if ((options &&
          (!GIMG_STRUCT_VALID(
               options, GIMG_Load_Options, GIMG_LOAD_OPTIONS_MAGIC) ||
              !gimg_limits_valid(options->limits))) ||
      !gimg_diagnostics_valid(diagnostics)) {
    return GIMG_ERR_INVALID;
  }
  if (!gimg_load_options_in_range(options)) {
    return GIMG_ERR_INVALID;
  }

  // A seekable stream is read from its start, both to identify the format
  // and to decode it, so that the two cannot disagree about where the
  // picture begins.  A stream that cannot seek is read from where it is.
  GIMG_Result r = gimg_stream_seek(stream, 0);
  if (r == GIMG_ERR_UNSUPPORTED) {
    r = GIMG_OK;
  }
  if (r != GIMG_OK) {
    return r;
  }
  GIMG_Probe_Result probe = {0};
  r = gimg_probe(stream, &probe);
  if (r != GIMG_OK) {
    return r;
  }
  if (!probe.format_name) {
    return GIMG_ERR_UNSUPPORTED;
  }

  GIMG_Codec * codec = gimg_codec_by_name(probe.format_name);
  if (!codec || !codec->load_cb) {
    return GIMG_ERR_UNSUPPORTED;
  }

  // Probe uses peek and does not advance the stream.
  r = gimg_stream_seek(stream, 0);
  if (r == GIMG_ERR_UNSUPPORTED) {
    r = GIMG_OK;
  }
  if (r != GIMG_OK) {
    return r;
  }

  // The codec is handed limits that are never NULL and carry the library's
  // defaults where the caller left a zero, so "no options" is a bounded load
  // and not an unbounded one.  The memory cap is held for the whole call, by
  // the allocation path and not by the codec.
  GIMG_Limits limits;
  gimg_limits_resolve(options ? options->limits : NULL, &limits);
  GIMG_Load_Options resolved;
  if (options) {
    resolved = *options;
  }
  else {
    gimg_load_options_default(&resolved);
  }
  resolved.limits = &limits;

  // A codec reports each load-time recovery as a warning and goes on.  Under
  // strict the load still runs to its end, and is then refused at the first
  // of them (gimg_recoveries_refused()), so the codecs need not know: they
  // only ever report.  That needs the warnings to be seen, so a strict load
  // without a list of its own gets one here, and room for one more entry is
  // made in either list first: the first recovery is then recorded whatever
  // the allocator does later, and it is the only one strict looks at.
  const bool strict = options && options->strict != 0u;
  GIMG_Diagnostics own = GIMG_DIAGNOSTICS_INIT;
  GIMG_Diagnostics * d = diagnostics;
  if (strict && !d) {
    d = &own;
  }
  const size_t mark = d ? d->count : 0u;
  if (strict && gimg_diag_reserve(d, 1u) != GIMG_OK) {
    gimg_diagnostics_destroy(&own);
    return GIMG_ERR_OOM;
  }

  gimg_budget_scope_t scope;
  gimg_budget_enter(&scope, limits.max_memory);
  r = codec->load_cb(codec, stream, &resolved, d, out_doc);
  const bool lost = gimg_budget_diag_was_lost();
  const bool over_cap = gimg_budget_leave(&scope);
  if (over_cap && r != GIMG_OK) {
    // Whatever the codec made of the refused allocation, the cause is the cap.
    if (diagnostics) {
      gimg_diag_add(diagnostics, codec->name, GIMG_DIAG_NO_INDEX, GIMG_DIAG_NO_INDEX,
          gimg_stream_tell(stream), 0u, GIMG_DIAG_ERROR,
          "increase max_memory");
    }
    r = GIMG_ERR_LIMIT;
  }
  if (r == GIMG_OK && strict) {
    const GIMG_Result refused = gimg_recoveries_refused(d, mark);
    if (refused != GIMG_OK) {
      gimg_doc_destroy(*out_doc);
      *out_doc = NULL;
      r = refused;
    }
  }
  gimg_diagnostics_destroy(&own);
  if (r == GIMG_OK && lost) {
    // The load meant to report something the list could not take. A list
    // that came back short would be a silent truncation, so the load fails
    // as a decode does when its list cannot grow.
    gimg_doc_destroy(*out_doc);
    *out_doc = NULL;
    r = GIMG_ERR_OOM;
  }
  // Remember the limits on the document.  A load only parses headers; the
  // pixels are decoded later, so without this the limits would apply to
  // nothing that actually allocates.  Copied by value: the caller owns the
  // GIMG_Limits it passed and may free it as soon as the load returns.
  if (r == GIMG_OK && *out_doc) {
    (*out_doc)->load_limits = limits;
    (*out_doc)->has_load_limits = 1;
    // Every item the codec made holds coded data it can decode; one the
    // caller adds afterwards does not (see gimg_item_decode()).
    (*out_doc)->coded_item_count = (*out_doc)->item_count;
    // Never 0 again after the first: 0 means no load.
    (*out_doc)->load_serial = gcu_atomic_size_fetch_add(&gimg_loads, 1u) + 1u;
  }
  return r;
}

GIMG_NODISCARD GIMG_Result gimg_codec_save_staged(GIMG_Codec * codec, gimg_codec_save_fn body,
    const GIMG_Doc * doc, GIMG_Stream * stream, const char * format_name,
    const GIMG_Save_Options * options, GIMG_Save_Report * report) {
  if (!codec || !body || !doc || !stream || !report) {
    return GIMG_ERR_INTERNAL;
  }
  report->bytes_written = 0;
  GIMG_Stream * staged = NULL;
  GIMG_Result r = gimg_stream_create_memory_output_with_allocator(
      codec->allocator, &staged);
  if (r != GIMG_OK) {
    return r;
  }
  GIMG_Save_Report staged_report;
  gimg_save_report_default(&staged_report);
  r = body(codec, doc, staged, format_name, options, &staged_report);
  if (r == GIMG_OK) {
    const void * buffer = NULL;
    size_t size = 0;
    r = gimg_own_call(gimg_stream_output_buffer(staged, &buffer, &size));
    const unsigned char * data = (const unsigned char *)buffer;
    size_t done = 0;
    while (r == GIMG_OK && done < size) {
      size_t written = 0;
      r = gimg_stream_write(stream, data + done, size - done, &written);
      if (r == GIMG_OK && written == 0u) {
        r = GIMG_ERR_IO;
      }
      done += written;
    }
    if (r == GIMG_OK) {
      report->bytes_written = size;
    }
  }
  gimg_stream_destroy(staged);
  return r;
}

/**
 * Run a codec's writer and, when it succeeds, append to the caller's
 * report.diagnostics a warning for each kind of metadata the document holds
 * and the file does not (see meta_loss.h).  @p doc is the caller's document:
 * @p saved is what the writer is handed, which differs from it only when
 * premultiplied rasters were copied, or when @p dropped_static: the writer's
 * view is then without the animation's static image, which is said here.
 */
GIMG_NODISCARD static GIMG_Result gimg_codec_save_reporting(GIMG_Codec * codec,
    const GIMG_Doc * doc, const GIMG_Doc * saved, GIMG_Stream * stream,
    const char * format_name, const GIMG_Save_Options * options,
    GIMG_Save_Report * report, bool capped, bool dropped_static) {
  gimg_save_loss_t scope;
  gimg_save_loss_begin(&scope);
  if (dropped_static) {
    gimg_save_loss_note_reason(GIMG_LOSS_ITEMS,
        "Items dropped: the animation's static image, which is not one of its "
        "frames, is not written; a PNG holds one, and a TIFF holds it as a "
        "page");
  }
  // BMP, JPEG and TIFF hand the stream their bytes as they go, and the memory
  // cap can turn an allocation down after the first of them - the growth of a
  // memory stream used as the destination, for one.  Under a cap they compose
  // the file in memory and hand it over whole, so that a refusal writes
  // nothing.  GIF and PNG always do, and ICO and WebP build the file before a
  // single write.  Uncapped, nothing can refuse an allocation but the
  // allocator itself, and the file is not held twice.
  const bool stage = capped &&
      (strcmp(codec->name, "bmp") == 0 || strcmp(codec->name, "jpeg") == 0 ||
          strcmp(codec->name, "tiff") == 0);
  GIMG_Result r = stage
      ? gimg_codec_save_staged(
            codec, codec->save_cb, saved, stream, format_name, options, report)
      : codec->save_cb(codec, saved, stream, format_name, options, report);
  gimg_save_loss_end(&scope);
  if (r == GIMG_OK) {
    gimg_save_loss_report(&scope, doc, codec->name, options, report);
  }
  else if (scope.refusal && r == scope.refusal_result && report->diagnostics) {
    // The writer said why it refused, and the save failed for that reason
    // (a cap or an allocation failure that came after says something else,
    // and is not dressed up as the refusal). gimg_doc_save() kept room.
    gimg_diag_add(report->diagnostics, codec->name, GIMG_DIAG_NO_INDEX,
        GIMG_DIAG_NO_INDEX, 0u, 0u, GIMG_DIAG_ERROR, scope.refusal);
  }
  return r;
}

GIMG_NODISCARD static GIMG_Result gimg_doc_save_in_scope(const GIMG_Doc * doc,
    GIMG_Stream * stream, GIMG_Codec * codec, const char * format_name,
    const GIMG_Save_Options * options, GIMG_Save_Report * report,
    bool capped) {

  // No format here stores premultiplied colour, and none of the writers reads
  // a raster's alpha form.  A premultiplied raster handed to one was written
  // as straight and came back darkened wherever alpha was below full.  So a
  // document holding one is saved through a view of itself whose such rasters
  // are straight copies; the document the caller holds is not touched, which
  // also keeps a save safe to run beside another on the same document.
  // A static image that is not one of the animation's frames has a place in a
  // PNG (IDAT) and in a TIFF (a page), and an icon takes only its own roles.
  // GIF and WebP write every item as a frame, which would add it to the
  // animation, and JPEG would take a second item for its thumbnail, so those
  // and BMP are handed a view without it.
  const bool keeps_static = strcmp(codec->name, "png") == 0 ||
      strcmp(codec->name, "tiff") == 0 || strcmp(codec->name, "ico") == 0;
  size_t premultiplied = 0;
  size_t statics = 0;
  for (size_t i = 0; i < doc->item_count; i++) {
    const GIMG_Raster * ras = doc->items[i].raster;
    if (ras && gimg_raster_format(ras)->alpha_form == GIMG_ALPHA_PREMULTIPLIED) {
      premultiplied++;
    }
    if (doc->items[i].role == GIMG_ITEM_STATIC_IMAGE) {
      statics++;
    }
  }
  const bool drop_static =
      !keeps_static && statics > 0u && statics < doc->item_count;
  if (premultiplied == 0 && !drop_static) {
    return gimg_codec_save_reporting((GIMG_Codec *)codec, doc, doc, stream,
        format_name, options, report, capped, false);
  }

  const GIMG_Allocator * alloc = gimg_alloc_or_default(doc->allocator);
  GIMG_Doc view = *doc;
  GIMG_Item * items =
      (GIMG_Item *)gimg_malloc(alloc, doc->item_count * sizeof(GIMG_Item));
  if (!items) {
    return GIMG_ERR_OOM;
  }
  view.items = items;
  view.item_count = 0;
  GIMG_Result r = GIMG_OK;
  for (size_t i = 0; i < doc->item_count; i++) {
    if (drop_static && doc->items[i].role == GIMG_ITEM_STATIC_IMAGE) {
      continue;
    }
    // The item keeps its index, which is what names its coded data.
    GIMG_Item * to = &items[view.item_count++];
    *to = doc->items[i];
    to->doc = &view;
    const GIMG_Raster * ras = doc->items[i].raster;
    if (r != GIMG_OK || !ras ||
        gimg_raster_format(ras)->alpha_form != GIMG_ALPHA_PREMULTIPLIED) {
      continue;
    }
    GIMG_Raster * copy = NULL;
    r = gimg_raster_copy_with_allocator(alloc, ras, &copy);
    if (r == GIMG_OK) {
      r = gimg_alpha_unpremultiply(copy);
      if (r != GIMG_OK) {
        gimg_raster_destroy(copy);
        copy = NULL;
      }
    }
    to->raster = copy;
  }
  if (r == GIMG_OK) {
    // The report is of the caller's document, except that a view without the
    // static image is what the loop count and delays are judged against.
    r = gimg_codec_save_reporting((GIMG_Codec *)codec,
        drop_static ? &view : doc, &view, stream, format_name, options,
        report, capped, drop_static);
  }
  for (size_t k = 0; k < view.item_count; k++) {
    const size_t i = items[k].index;
    if (items[k].raster != doc->items[i].raster) {
      gimg_raster_destroy(items[k].raster);
    }
  }
  gimg_free(alloc, items);
  return r;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_save(const GIMG_Doc * doc, GIMG_Stream * stream,
    const char * format_name, const GIMG_Save_Options * options,
    GIMG_Save_Report * report) {
  if (!doc || !stream || !format_name || !gimg_stream_is_output(stream)) {
    return GIMG_ERR_INVALID;
  }
  // The headers first, and before the report is written to: a report that is
  // not the caller's initialised struct is not known to be writable.
  if ((options &&
          (!GIMG_STRUCT_VALID(
               options, GIMG_Save_Options, GIMG_SAVE_OPTIONS_MAGIC) ||
              !gimg_limits_valid(options->limits))) ||
      (report &&
          (!GIMG_STRUCT_VALID(
               report, GIMG_Save_Report, GIMG_SAVE_REPORT_MAGIC) ||
              !gimg_diagnostics_valid(report->diagnostics)))) {
    return GIMG_ERR_INVALID;
  }
  // The report is optional.  Every writer used to decide that for itself, and
  // they did not agree: ICO and WebP took a NULL one and the other five
  // returned GIMG_ERR_INTERNAL for the same call.  A caller who wants neither
  // the byte count nor the diagnostics gets a report of the save's own, and
  // the writers can keep requiring one.
  GIMG_Save_Report own_report;
  if (!report) {
    gimg_save_report_default(&own_report);
    report = &own_report;
  }

  GIMG_Codec * codec = gimg_codec_by_name(format_name);
  if (!codec || !codec->save_cb) {
    return GIMG_ERR_UNSUPPORTED;
  }

  // The metadata-loss warnings are appended after the writer has handed the
  // stream its file, too late to fail the save without leaving the file
  // behind. Room for the most there can be, one for each kind, is made in
  // the caller's list first, so that a list that cannot grow refuses the save
  // before anything is written - and one more, for the error a writer that
  // refuses the save appends instead, which must not be lost either.
  if (report->diagnostics &&
      gimg_diag_reserve(report->diagnostics, (size_t)GIMG_LOSS_COUNT + 1u) !=
          GIMG_OK) {
    return GIMG_ERR_OOM;
  }

  // Every option holds a value its field defines, or the save is refused
  // here, whatever the format, before a writer runs or a byte is written:
  // GIMG_ERR_INVALID and one GIMG_DIAG_ERROR naming the field, in the room
  // just kept for a refusal. A writer reads none of them past its range, and
  // none is clamped (option_values.c).
  {
    const char * why = gimg_save_options_refusal(options);
    if (why) {
      if (report->diagnostics) {
        gimg_diag_add(report->diagnostics, codec->name, GIMG_DIAG_NO_INDEX,
            GIMG_DIAG_NO_INDEX, 0u, 0u, GIMG_DIAG_ERROR, why);
      }
      return GIMG_ERR_INVALID;
    }
  }

  // The save is held to a cumulative memory cap, the one scope a load and a
  // decode use, so everything the writer takes - its working buffers, the
  // staged file, the straight copies of premultiplied rasters, an item it has
  // to decode for itself, and the growth of a memory stream used as the
  // destination - is counted from the allocation that takes it until the
  // free.  The caller's own rasters, which were allocated before the call,
  // are not.
  //
  // Whose limits: the ones in the options when it carries any (a zero field
  // is the default, GIMG_LIMIT_NONE lifts it, as at load); otherwise the ones
  // the document remembers from its load; otherwise, for a document built in
  // memory, the defaults.  Only max_memory is read: a writer is given a
  // raster that already exists, so the pixel, frame, metadata and chunk caps,
  // which guard what a file may make a reader allocate, have nothing to
  // bound.
  const GIMG_Limits * given = NULL;
  if (options && options->limits) {
    given = options->limits;
  } else if (doc->has_load_limits) {
    given = &doc->load_limits;
  }
  GIMG_Limits limits;
  gimg_limits_resolve(given, &limits);
  gimg_budget_scope_t scope;
  gimg_budget_enter(&scope, limits.max_memory);
  GIMG_Result r = gimg_doc_save_in_scope(doc, stream, codec, format_name,
      options, report, limits.max_memory != GIMG_LIMIT_NONE);
  const bool lost = gimg_budget_diag_was_lost();
  if (gimg_budget_leave(&scope) && r != GIMG_OK) {
    // Whatever the writer made of the refused allocation, the cause is the cap.
    r = GIMG_ERR_LIMIT;
  }
  if (r == GIMG_OK && lost) {
    // Cannot happen with the room reserved above; kept so that a writer's
    // own report that the list could not take is never a silent success.
    r = GIMG_ERR_OOM;
  }
  return r;
}

GIMG_Result gimg_cause_refusal(GIMG_Diag_Cause cause) {
  switch (cause) {
  case GIMG_DIAG_CAUSE_UNREPRESENTABLE:
    return GIMG_ERR_UNSUPPORTED;
  case GIMG_DIAG_CAUSE_MEMORY:
    return GIMG_ERR_OOM;
  case GIMG_DIAG_CAUSE_LIMIT:
    return GIMG_ERR_LIMIT;
  default:
    // Damage, and a warning nothing classified (none is appended by a codec,
    // but a refusal must still refuse).
    return GIMG_ERR_CORRUPT;
  }
}

GIMG_NODISCARD GIMG_Result gimg_recovered_as(GIMG_Diagnostics * diagnostics,
    int strict, GIMG_Diag_Cause cause, const char * codec_name,
    uint32_t item_index, uint32_t part_index, size_t offset,
    uint32_t chunk_or_tag_id, const char * what) {
  if (diagnostics) {
    GIMG_Result a = gimg_diag_append_caused(diagnostics, codec_name,
        item_index, part_index, offset, chunk_or_tag_id,
        strict ? GIMG_DIAG_ERROR : GIMG_DIAG_WARNING, cause, what);
    if (a != GIMG_OK) {
      return GIMG_ERR_OOM;
    }
  }
  return strict ? gimg_cause_refusal(cause) : GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_recovered(GIMG_Diagnostics * diagnostics, int strict,
    const char * codec_name, uint32_t item_index, uint32_t part_index,
    size_t offset, uint32_t chunk_or_tag_id, const char * what) {
  return gimg_recovered_as(diagnostics, strict, GIMG_DIAG_CAUSE_DAMAGE,
      codec_name, item_index, part_index, offset, chunk_or_tag_id, what);
}

GIMG_NODISCARD GIMG_Result gimg_decode_recovered_as(
    const GIMG_Decode_Options * options, GIMG_Diag_Cause cause,
    const char * codec_name, uint32_t item_index, uint32_t part_index,
    size_t offset, uint32_t chunk_or_tag_id, const char * what) {
  if (!options) {
    return GIMG_OK;
  }
  return gimg_recovered_as(options->diagnostics, options->strict != 0, cause,
      codec_name, item_index, part_index, offset, chunk_or_tag_id, what);
}

GIMG_NODISCARD GIMG_Result gimg_decode_recovered(const GIMG_Decode_Options * options,
    const char * codec_name, uint32_t item_index, uint32_t part_index,
    size_t offset, uint32_t chunk_or_tag_id, const char * what) {
  return gimg_decode_recovered_as(options, GIMG_DIAG_CAUSE_DAMAGE, codec_name,
      item_index, part_index, offset, chunk_or_tag_id, what);
}

GIMG_NODISCARD GIMG_Result gimg_decode_unrepresented(
    const GIMG_Decode_Options * options, const char * codec_name,
    uint32_t item_index, uint32_t part_index, size_t offset,
    uint32_t chunk_or_tag_id, const char * what) {
  return gimg_decode_recovered_as(options, GIMG_DIAG_CAUSE_UNREPRESENTABLE,
      codec_name, item_index, part_index, offset, chunk_or_tag_id, what);
}

GIMG_NODISCARD GIMG_Result gimg_left_out(GIMG_Diagnostics * diagnostics,
    int strict, GIMG_Result cause, const char * codec_name,
    uint32_t item_index, uint32_t part_index, size_t offset,
    uint32_t chunk_or_tag_id, const char * what) {
  if (cause != GIMG_ERR_OOM && cause != GIMG_ERR_LIMIT) {
    return GIMG_ERR_INTERNAL;
  }
  return gimg_recovered_as(diagnostics, strict,
      cause == GIMG_ERR_OOM ? GIMG_DIAG_CAUSE_MEMORY : GIMG_DIAG_CAUSE_LIMIT,
      codec_name, item_index, part_index, offset, chunk_or_tag_id, what);
}

GIMG_NODISCARD GIMG_Result gimg_decode_left_out(
    const GIMG_Decode_Options * options, GIMG_Result cause,
    const char * codec_name, uint32_t item_index, uint32_t part_index,
    size_t offset, uint32_t chunk_or_tag_id, const char * what) {
  if (!options) {
    return cause == GIMG_ERR_OOM || cause == GIMG_ERR_LIMIT
        ? GIMG_OK
        : GIMG_ERR_INTERNAL;
  }
  return gimg_left_out(options->diagnostics, options->strict != 0, cause,
      codec_name, item_index, part_index, offset, chunk_or_tag_id, what);
}

GIMG_NODISCARD GIMG_Result gimg_decode_replay(const GIMG_Decode_Options * options,
    const GIMG_Diagnostic * e, uint32_t item_index, size_t offset) {
  return gimg_decode_recovered_as(options,
      e->cause == GIMG_DIAG_CAUSE_NONE ? GIMG_DIAG_CAUSE_DAMAGE
                                       : (GIMG_Diag_Cause)e->cause,
      e->codec_name, item_index, e->part_index, offset, e->chunk_or_tag_id,
      e->recommended_action);
}

/** The rank of a load warning's cause when a strict load chooses which one
 * to refuse with: damage first, because a file that has any is not a valid
 * one, whatever else it also holds. */
static int cause_rank(uint8_t cause) {
  return cause == GIMG_DIAG_CAUSE_UNREPRESENTABLE || cause == GIMG_DIAG_CAUSE_MEMORY ||
          cause == GIMG_DIAG_CAUSE_LIMIT
      ? 1
      : 0;
}

GIMG_NODISCARD GIMG_Result gimg_recoveries_refused(GIMG_Diagnostics * d, size_t mark) {
  if (!d) {
    return GIMG_OK;
  }
  size_t first = d->count, chosen = d->count;
  for (size_t i = mark; i < d->count; i++) {
    if (d->items[i].severity != GIMG_DIAG_WARNING) {
      continue;
    }
    if (first == d->count) {
      first = i;
      chosen = i;
    }
    if (cause_rank(d->items[i].cause) < cause_rank(d->items[chosen].cause)) {
      chosen = i;
      break;
    }
  }
  if (first == d->count) {
    return GIMG_OK;
  }
  // What gimg_recovered() appends under strict: the recovery refused as the
  // one error, and nothing after it, because a strict call ends there. It
  // takes the place of the first recovery, so that what came before the
  // recoveries is kept as it was.
  d->items[first] = d->items[chosen];
  d->items[first].severity = GIMG_DIAG_ERROR;
  d->count = first + 1u;
  return gimg_cause_refusal((GIMG_Diag_Cause)d->items[first].cause);
}

void gimg_diag_rebase(GIMG_Diagnostics * d, size_t mark, size_t base_offset,
    uint32_t item_index) {
  if (!d) {
    return;
  }
  for (size_t i = mark; i < d->count; i++) {
    d->items[i].offset += base_offset;
    if (item_index != GIMG_DIAG_NO_INDEX) {
      d->items[i].item_index = item_index;
    }
  }
}

void gimg_diag_demote(GIMG_Diagnostics * d, size_t mark, GIMG_Diag_Cause cause) {
  if (!d) {
    return;
  }
  for (size_t i = mark; i < d->count; i++) {
    if (d->items[i].cause == GIMG_DIAG_CAUSE_NONE) {
      d->items[i].cause = (uint8_t)cause;
    }
    d->items[i].severity = GIMG_DIAG_WARNING;
  }
}

GIMG_Diag_Cause gimg_cause_of_refusal(GIMG_Result r) {
  switch (r) {
  case GIMG_ERR_UNSUPPORTED:
    return GIMG_DIAG_CAUSE_UNREPRESENTABLE;
  case GIMG_ERR_OOM:
    return GIMG_DIAG_CAUSE_MEMORY;
  case GIMG_ERR_LIMIT:
    return GIMG_DIAG_CAUSE_LIMIT;
  default:
    return GIMG_DIAG_CAUSE_DAMAGE;
  }
}

GIMG_NODISCARD GIMG_Result gimg_recovery_log_set(gimg_recovery_log_t * log,
    const GIMG_Allocator * alloc, const GIMG_Diagnostics * d, size_t mark) {
  gimg_recovery_log_free(log, alloc);
  if (!d || mark >= d->count) {
    return GIMG_OK;
  }
  const size_t n = d->count - mark;
  GIMG_Diagnostic * items = (GIMG_Diagnostic *)gimg_malloc(
      gimg_alloc_or_default(alloc), n * sizeof(*items));
  if (!items) {
    return GIMG_ERR_OOM;
  }
  memcpy(items, d->items + mark, n * sizeof(*items));
  log->items = items;
  log->count = n;
  return GIMG_OK;
}

void gimg_recovery_log_free(
    gimg_recovery_log_t * log, const GIMG_Allocator * alloc) {
  if (!log) {
    return;
  }
  if (log->items) {
    gimg_free(gimg_alloc_or_default(alloc), log->items);
  }
  log->items = NULL;
  log->count = 0;
}

GIMG_NODISCARD GIMG_Result gimg_recovery_log_replay(const GIMG_Decode_Options * options,
    const gimg_recovery_log_t * log, uint32_t item_index) {
  if (!log) {
    return GIMG_OK;
  }
  for (size_t i = 0; i < log->count; i++) {
    const GIMG_Diagnostic * e = &log->items[i];
    GIMG_Result r = gimg_decode_replay(options, e,
        item_index != GIMG_DIAG_NO_INDEX ? item_index : e->item_index,
        e->offset);
    if (r != GIMG_OK) {
      return r;
    }
  }
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_diag_forward(
    GIMG_Diagnostics * to, const GIMG_Diagnostics * from) {
  if (!to || !from) {
    return GIMG_OK;
  }
  for (size_t i = 0; i < from->count; i++) {
    const GIMG_Diagnostic * e = &from->items[i];
    if (gimg_diag_append_caused(to, e->codec_name, e->item_index,
            e->part_index, e->offset, e->chunk_or_tag_id, e->severity,
            (GIMG_Diag_Cause)e->cause, e->recommended_action) != GIMG_OK) {
      return GIMG_ERR_OOM;
    }
  }
  return GIMG_OK;
}

GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_decode(const GIMG_Item * item,
    const GIMG_Decode_Options * options, GIMG_Raster ** out_raster) {
  if (!item || !out_raster) {
    return GIMG_ERR_INVALID;
  }
  *out_raster = NULL;
  if (options &&
      (!GIMG_STRUCT_VALID(
           options, GIMG_Decode_Options, GIMG_DECODE_OPTIONS_MAGIC) ||
          !gimg_limits_valid(options->limits) ||
          !gimg_diagnostics_valid(options->diagnostics))) {
    return GIMG_ERR_INVALID;
  }
  if (!gimg_decode_options_in_range(options)) {
    return GIMG_ERR_INVALID;
  }

  const GIMG_Doc * doc = item->doc;
  if (!doc) {
    return GIMG_ERR_INTERNAL; // Every item belongs to a document.
  }
  // An item with nothing coded behind it - in a document built in memory or
  // copied, or added to a loaded one after its load - has nothing to decode,
  // and asking is the caller's mistake. Until 2026-11 a built document was
  // GIMG_ERR_UNSUPPORTED, and an added item was GIMG_ERR_INTERNAL from GIF,
  // ICO and TIFF, GIMG_ERR_UNSUPPORTED from PNG and BMP, and the first item's
  // picture from JPEG and WebP.
  if (!doc->loaded_by_codec ||
      (doc->coded_item_count != 0u && item->index >= doc->coded_item_count)) {
    return GIMG_ERR_INVALID;
  }

  GIMG_Codec * codec = doc->loaded_by_codec;
  if (!codec->decode_cb) {
    return GIMG_ERR_UNSUPPORTED;
  }

  // Fall back to the limits the document was loaded with whenever this call
  // does not carry its own.  Two callers rely on it: an application that set
  // limits at load time and then decodes with NULL options, and the library
  // itself - gimg_*_save re-decodes its source item when the document was
  // loaded by that codec and holds no raster, and has no options to pass on.
  // Without this a limit an application deliberately set is silently dropped
  // by the one path it never sees, and a save can be made to allocate without
  // bound by a header that names an enormous frame.
  GIMG_Decode_Options inherited;
  if (doc->has_load_limits && (!options || !options->limits)) {
    if (options) {
      inherited = *options;
    }
    else {
      // Safe to substitute a default struct for NULL: every field of
      // GIMG_Decode_Options takes its default at zero, so the two are
      // equivalent.  Keep it that way when adding fields - a field whose
      // default is not zero makes this silently decode differently.
      gimg_decode_options_default(&inherited);
    }
    inherited.limits = &doc->load_limits;
    options = &inherited;
  }

  // As at load: resolved limits, and the memory cap held for the call.  A
  // document that was not loaded through gimg_doc_load() has no limits of
  // its own and gets the defaults.
  GIMG_Limits limits;
  gimg_limits_resolve(options ? options->limits : NULL, &limits);
  GIMG_Decode_Options resolved;
  if (options) {
    resolved = *options;
  }
  else {
    gimg_decode_options_default(&resolved);
  }
  resolved.limits = &limits;

  // The orientation is applied inside the scope, so that a transposed copy
  // held beside the raster it replaces is counted with it.
  gimg_budget_scope_t scope;
  gimg_budget_enter(&scope, limits.max_memory);
  GIMG_Result r = codec->decode_cb(codec, item, &resolved, out_raster);
  if (r == GIMG_OK && *out_raster) {
    // Apply EXIF (or other) orientation so decoded pixels match display image
    // (CIPA DC-008 / EXIF 2.32 orientation convention). The item's own
    // metadata, when it has some, is the statement for it.
    GIMG_Meta_Common * meta = gimg_item_meta_common(item);
    if (meta) {
      GIMG_Orientation orient = gimg_meta_common_orientation(meta);
      if (orient != GIMG_ORIENTATION_UNKNOWN &&
          orient != GIMG_ORIENTATION_NORMAL) {
        const bool refused_before = gimg_budget_refused();
        r = gimg_ops_apply_orientation(*out_raster, orient);
        // An animation's decode may have just kept canvases in its cache,
        // inside this call's cap.  They are optional, and a turn they left no
        // room for is made again without them: the cache must never decide
        // whether a decode succeeds.  A failed turn leaves the raster as it
        // was.
        if (r != GIMG_OK &&
            (r == GIMG_ERR_OOM || (gimg_budget_refused() && !refused_before)) &&
            gimg_anim_cache_clear(gimg_anim_cache_of(doc))) {
          gimg_budget_set_refused(refused_before);
          r = gimg_ops_apply_orientation(*out_raster, orient);
        }
      }
    }
  }
  const bool lost = gimg_budget_diag_was_lost();
  if (gimg_budget_leave(&scope) && r != GIMG_OK) {
    r = GIMG_ERR_LIMIT;
  }
  if (r == GIMG_OK && lost) {
    // As at load: a recovery the caller's list could not take fails the
    // decode rather than leave the list short.
    r = GIMG_ERR_OOM;
  }
  if (r != GIMG_OK || !*out_raster) {
    if (*out_raster) {
      gimg_raster_destroy(*out_raster);
      *out_raster = NULL;
    }
    return r;
  }
  gimg_raster_note_decode(*out_raster, item);
  return GIMG_OK;
}

// Ensure the item has a decoded raster: if one is already attached, no-op;
// otherwise decode via the document's codec and attach the raster to the
// item (document owns it). Simplifies load -> modify -> save without
// managing decode ownership. Options (e.g. limits) passed to decode.
GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_ensure_decoded(
    GIMG_Item * item, const GIMG_Decode_Options * options) {
  if (!item) {
    return GIMG_ERR_INVALID;
  }
  // Refused whether or not a decode is needed, so that the answer does not
  // depend on what an earlier call left attached: the headers, and (until
  // 2026-11 only when a decode was needed) every field's value.
  if (options &&
      (!GIMG_STRUCT_VALID(
           options, GIMG_Decode_Options, GIMG_DECODE_OPTIONS_MAGIC) ||
          !gimg_limits_valid(options->limits) ||
          !gimg_diagnostics_valid(options->diagnostics))) {
    return GIMG_ERR_INVALID;
  }
  if (!gimg_decode_options_in_range(options)) {
    return GIMG_ERR_INVALID;
  }
  if (item->raster) {
    return GIMG_OK; // Already decoded.
  }
  GIMG_Raster * decoded = NULL;
  GIMG_Result r = gimg_item_decode(item, options, &decoded);
  if (r != GIMG_OK) {
    return r;
  }
  gimg_item_adopt_raster(item, decoded); // Item (doc) takes ownership.
  return GIMG_OK;
}
