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
 * The metadata-loss matrix: per writer and per metadata policy, which kinds
 * reach the file, and the warning for each kind that does not.
 *
 * Three questions decide whether a kind is reported:
 *
 *  1. Does the document hold it?  Worked out from the common metadata, the raw
 *     blocks (each filed under the format that loaded it), the items, and for
 *     a PNG-loaded document its chunk list.
 *  2. Did the writer write it?  `writes[][]` below records, for each writer
 *     and policy, the kinds it writes when the document brought them in that
 *     writer's own form.  Raw blocks are keyed by format id and every writer
 *     reads only its own, so a block that came from another format is never
 *     written - which is the cross-format loss this module exists to report.
 *  3. Did the policy ask for it to go?  `policy_removes()`.  A removal the
 *     caller asked for is not a loss.
 *
 * The table is what the writers do, not what they ought to do: where a writer
 * leaves out something its policy keeps (the JPEG writer's description under
 * GIMG_META_KEEP_COMMON_ONLY), that is reported as a loss, and the
 * test that saves one document through every writer under every policy is what
 * keeps this table honest.
 */

#include <ghoti.io/image/macros.h>

#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/raster.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../codec/codec_internal.h"
#include "../codec/gif/gif_internal.h"
#include "../codec/jpeg/jpeg_internal.h"
#include "../codec/png/png_internal.h"
#include "../codec/tiff/tiff_internal.h"
#include "../codec/webp/webp_internal.h"
#include "../container/doc_internal.h"
#include "../core/diagnostics_internal.h"
#include "meta_internal.h"
#include "meta_loss.h"

// ---------------------------------------------------------------------------
// Scope
// ---------------------------------------------------------------------------

static _Thread_local gimg_save_loss_t * gimg_loss_scope = NULL;

void gimg_save_loss_begin(gimg_save_loss_t * scope) {
  scope->noted = 0u;
  for (size_t k = 0; k < GIMG_LOSS_COUNT; k++) {
    scope->reason[k] = NULL;
  }
  scope->refusal = NULL;
  scope->refusal_result = GIMG_OK;
  scope->outer = gimg_loss_scope;
  gimg_loss_scope = scope;
}

void gimg_save_loss_end(gimg_save_loss_t * scope) {
  gimg_loss_scope = scope->outer;
  if (scope->refusal && scope->outer && !scope->outer->refusal) {
    scope->outer->refusal = scope->refusal;
    scope->outer->refusal_result = scope->refusal_result;
  }
  // A nested save writes a copy of the enclosing save's raster (the BMP
  // writer's JPEG or PNG payload), so the colour that raster states and the
  // nested writer could not carry is the enclosing save's loss too. It used
  // to stay in the nested save's report, which the wrapper discards.
  const uint32_t alpha = UINT32_C(1) << (unsigned)GIMG_LOSS_ALPHA;
  if (scope->outer && (scope->noted & alpha)) {
    // The same holds for transparency: the nested JPEG of a BI_JPEG BMP
    // wrapper cannot store the alpha of the raster it was handed, and the
    // sentence the enclosing writer's table gives is the one for its file.
    scope->outer->noted |= alpha;
  }
  const uint32_t icc = UINT32_C(1) << (unsigned)GIMG_LOSS_ICC;
  if (scope->outer && (scope->noted & icc)) {
    scope->outer->noted |= icc;
    if (!scope->outer->reason[GIMG_LOSS_ICC]) {
      scope->outer->reason[GIMG_LOSS_ICC] = scope->reason[GIMG_LOSS_ICC];
    }
  }
}

void gimg_save_refuse(GIMG_Result result, const char * reason) {
  if (gimg_loss_scope && reason && result != GIMG_OK &&
      !gimg_loss_scope->refusal) {
    gimg_loss_scope->refusal = reason;
    gimg_loss_scope->refusal_result = result;
  }
}

void gimg_save_loss_note_reason(gimg_loss_kind_t kind, const char * reason) {
  if (gimg_loss_scope && (unsigned)kind < GIMG_LOSS_COUNT) {
    gimg_loss_scope->noted |= UINT32_C(1) << (unsigned)kind;
    // The first reason stands: one warning per kind, and the first thing a
    // writer could not carry is the one it says.
    if (reason && !gimg_loss_scope->reason[kind]) {
      gimg_loss_scope->reason[kind] = reason;
    }
  }
}

void gimg_save_loss_note(gimg_loss_kind_t kind) {
  gimg_save_loss_note_reason(kind, NULL);
}

/** Whether the alpha sample at @p px (channel 3 of an RGBA pixel of @p fmt,
 * whose samples are @p width bytes of one or two) is the fullest the channel
 * holds. See gimg_save_loss_note_alpha(). */
static bool alpha_sample_is_opaque(
    const GIMG_Pixel_Format * fmt, const unsigned char * px, size_t width) {
  const unsigned char * a = px + 3u * width;
  const bool is_signed = fmt->channel_type == GIMG_CHANNEL_SNORM ||
      fmt->channel_type == GIMG_CHANNEL_SINT;
  if (width == 1u) {
    if (is_signed) {
      int8_t v;
      memcpy(&v, a, sizeof v);
      return v >= INT8_MAX;
    }
    return *a == UINT8_MAX;
  }
  const bool twelve = fmt->bits_per_channel[3] == 12u ||
      (fmt->bits_per_channel[3] == 0u && fmt->bits_per_channel[0] == 12u);
  if (is_signed) {
    int16_t v;
    memcpy(&v, a, sizeof v);
    return v >= (twelve ? 2047 : INT16_MAX);
  }
  uint16_t v;
  memcpy(&v, a, sizeof v);
  return v >= (twelve ? UINT16_C(4095) : UINT16_MAX);
}

void gimg_save_loss_note_alpha(const GIMG_Raster * raster) {
  if (!gimg_loss_scope || !raster) {
    return;
  }
  const GIMG_Pixel_Format * fmt = gimg_raster_format(raster);
  if (!fmt || fmt->channel_model != GIMG_CHANNEL_RGBA ||
      fmt->channel_count != 4u || fmt->layout != GIMG_LAYOUT_INTERLEAVED) {
    return; // No alpha channel to lose (or a format no writer takes).
  }
  const unsigned bits = fmt->bits_per_channel[0];
  // 8, 12 and 16 bits are what a writer without alpha takes; the JPEG writer
  // refuses a wider sample (GIMG_ERR_UNSUPPORTED), and a refused save reports
  // nothing, so there is no alpha of a float or 32-bit raster to judge.
  const size_t width = bits == 8u ? 1u : bits == 12u || bits == 16u ? 2u : 0u;
  const unsigned char * pixels =
      (const unsigned char *)gimg_raster_pixels_const(raster);
  if (width == 0u || !pixels) {
    return;
  }
  const uint32_t w = gimg_raster_width(raster);
  const uint32_t h = gimg_raster_height(raster);
  const size_t stride = gimg_raster_stride_bytes(raster);
  for (uint32_t y = 0; y < h; y++) {
    const unsigned char * row = pixels + (size_t)y * stride;
    for (uint32_t x = 0; x < w; x++) {
      if (!alpha_sample_is_opaque(fmt, row + (size_t)x * 4u * width, width)) {
        gimg_save_loss_note(GIMG_LOSS_ALPHA);
        return;
      }
    }
  }
}

void gimg_save_refuse_color_model(const GIMG_Pixel_Format * fmt) {
  if (!fmt) {
    return;
  }
  const unsigned implied = fmt->channel_model == GIMG_CHANNEL_GRAY ? 1u
      : fmt->channel_model == GIMG_CHANNEL_RGB                     ? 3u
      : (fmt->channel_model == GIMG_CHANNEL_RGBA ||
            fmt->channel_model == GIMG_CHANNEL_CMYK)
          ? 4u
          : 0u;
  if (implied != 0u && fmt->channel_count != implied) {
    // gimg_raster_create() refuses such a format, so a raster that has one
    // was not made by this library, and no writer guesses what it holds.
    gimg_save_refuse(GIMG_ERR_UNSUPPORTED,
        "The raster's channel count is not its model's (gray 1, RGB 3, RGBA "
        "and CMYK 4), which no raster this library makes has: build it with "
        "gimg_raster_create");
  }
  else if (fmt->channel_model == GIMG_CHANNEL_CMYK) {
    gimg_save_refuse(GIMG_ERR_UNSUPPORTED,
        "The format has no CMYK samples: convert the raster to RGBA with "
        "gimg_ops_convert_pixel_format, which reads its cmyk_polarity, or "
        "save it as JPEG or TIFF");
  }
  else if (fmt->channel_model == GIMG_CHANNEL_UNKNOWN) {
    gimg_save_refuse(GIMG_ERR_UNSUPPORTED,
        "The format has no form for channels other than gray, color and "
        "alpha: save a GIMG_CHANNEL_UNKNOWN raster as TIFF when it states a "
        "cmyk_polarity (its channels are inks), or as JPEG when it states "
        "none");
  }
}

// ---------------------------------------------------------------------------
// The matrix
// ---------------------------------------------------------------------------

#define K(kind) (UINT32_C(1) << (kind))

typedef enum {
  W_JPEG = 0,
  W_PNG,
  W_TIFF,
  W_WEBP,
  W_GIF,
  W_BMP,
  W_ICO,
  W_COUNT,
  W_NONE = W_COUNT
} writer_t;

/** The family bit a writer reads raw blocks of. */
#define F_JPEG UINT32_C(1)
#define F_PNG UINT32_C(2)
#define F_WEBP UINT32_C(4)
#define F_TIFF UINT32_C(8)
#define F_GIF UINT32_C(16)
/** A block no writer reads: another family's, or an id none of them knows. */
#define F_OTHER UINT32_C(32)
/** XMP, whatever form it arrived in: every writer that carries XMP writes the
 * document's packet (gimg_meta_raw_xmp_copy()). */
#define F_XMP (F_JPEG | F_PNG | F_TIFF | F_WEBP)

static const uint32_t writer_family[W_COUNT] = {
    F_JPEG, F_PNG, F_TIFF, F_WEBP, F_GIF, 0u, 0u};

static const char * const writer_codec_name[W_COUNT] = {
    "jpeg", "png", "tiff", "webp", "gif", "bmp", "ico"};

/** Kinds that come from raw blocks and are written only from the writer's own. */
#define RAW_KINDS \
  (K(GIMG_LOSS_EXIF) | K(GIMG_LOSS_XMP) | K(GIMG_LOSS_TEXT) | \
      K(GIMG_LOSS_NATIVE) | K(GIMG_LOSS_COMMENTS))

#define STRUCTURAL_KINDS \
  (K(GIMG_LOSS_LOOP_COUNT) | K(GIMG_LOSS_FRAME_DELAY) | K(GIMG_LOSS_HOTSPOT) | \
      K(GIMG_LOSS_ITEM_ROLES) | K(GIMG_LOSS_ITEMS) | K(GIMG_LOSS_DISPOSE) | \
      K(GIMG_LOSS_BLEND) | K(GIMG_LOSS_THUMBNAIL_FORM) | K(GIMG_LOSS_ALPHA))

/**
 * Document fields that say how to show the picture rather than what it is: a
 * background color and a pixel aspect ratio.  Neither is one of the fields
 * GIMG_Meta_Common calls common, nor a raw block, so the three policies that
 * keep less than everything (DROP_ALL, KEEP_RAW_ONLY, KEEP_COMMON_ONLY) remove
 * them - which is what the PNG writer, the only one with a choice, does.
 */
#define PRESENTATION_KINDS (K(GIMG_LOSS_BACKGROUND) | K(GIMG_LOSS_ASPECT))

/** Policy index, in GIMG_Meta_Policy order. */
#define P_ALL 0
#define P_DROP 1
#define P_GPS 2
#define P_NORM 3
#define P_RAW 4
#define P_COMMON 5
#define P_COUNT 6

/**
 * Kinds each writer writes under each policy, when the document brought them
 * in that writer's own form.  The ICC profile is not here: whether the document
 * holds one is visible only on a decoded raster, so the writers that decide it
 * report it through gimg_save_loss_note().
 */
static const uint32_t writes[W_COUNT][P_COUNT] = {
    // JPEG: everything but the profile and the XMP the GPS policy removes;
    // the resolution is the JFIF density and goes out whatever the policy says.
    // GIMG_META_KEEP_COMMON_ONLY writes no COM, so no description.
    [W_JPEG] = {
        [P_ALL] = K(GIMG_LOSS_EXIF) | K(GIMG_LOSS_XMP) |
            K(GIMG_LOSS_RESOLUTION) | K(GIMG_LOSS_DESCRIPTION) |
            K(GIMG_LOSS_COMMENTS) | K(GIMG_LOSS_NATIVE),
        [P_DROP] = K(GIMG_LOSS_RESOLUTION),
        [P_GPS] = K(GIMG_LOSS_EXIF) | K(GIMG_LOSS_RESOLUTION) |
            K(GIMG_LOSS_DESCRIPTION) | K(GIMG_LOSS_COMMENTS) |
            K(GIMG_LOSS_NATIVE),
        [P_NORM] = K(GIMG_LOSS_EXIF) | K(GIMG_LOSS_XMP) |
            K(GIMG_LOSS_RESOLUTION) | K(GIMG_LOSS_DESCRIPTION) |
            K(GIMG_LOSS_COMMENTS) | K(GIMG_LOSS_NATIVE),
        [P_RAW] = K(GIMG_LOSS_EXIF) | K(GIMG_LOSS_XMP) |
            K(GIMG_LOSS_RESOLUTION) | K(GIMG_LOSS_DESCRIPTION) |
            K(GIMG_LOSS_COMMENTS) | K(GIMG_LOSS_NATIVE),
        [P_COMMON] = K(GIMG_LOSS_RESOLUTION),
    },
    // PNG: ancillary chunks from the chunk list of a PNG-loaded document (and
    // eXIf from a raw block, and the document's XMP packet whatever its form,
    // F_XMP); the common policy writes pHYs and a colour chunk
    // and no text, so no description.
    [W_PNG] = {
        [P_ALL] = K(GIMG_LOSS_EXIF) | K(GIMG_LOSS_XMP) | K(GIMG_LOSS_TEXT) |
            K(GIMG_LOSS_NATIVE) | K(GIMG_LOSS_RESOLUTION) |
            K(GIMG_LOSS_DESCRIPTION),
        [P_DROP] = 0u,
        [P_GPS] = K(GIMG_LOSS_EXIF) | K(GIMG_LOSS_TEXT) | K(GIMG_LOSS_NATIVE) |
            K(GIMG_LOSS_RESOLUTION) | K(GIMG_LOSS_DESCRIPTION),
        [P_NORM] = K(GIMG_LOSS_EXIF) | K(GIMG_LOSS_XMP) | K(GIMG_LOSS_TEXT) |
            K(GIMG_LOSS_NATIVE) | K(GIMG_LOSS_RESOLUTION) |
            K(GIMG_LOSS_DESCRIPTION),
        [P_RAW] = K(GIMG_LOSS_NATIVE),
        [P_COMMON] = K(GIMG_LOSS_RESOLUTION),
    },
    // TIFF: the resolution (and the profile) where the policy keeps common
    // metadata, as BMP and PNG do; XMP, the text tags and InkNames (the one
    // format-specific TIFF block it reads; the writer notes it when the page
    // cannot carry it) from the writer's own raw blocks; no Exif directory.
    [W_TIFF] = {
        [P_ALL] = K(GIMG_LOSS_XMP) | K(GIMG_LOSS_TEXT) |
            K(GIMG_LOSS_NATIVE) | K(GIMG_LOSS_RESOLUTION) |
            K(GIMG_LOSS_DESCRIPTION),
        [P_DROP] = 0u,
        [P_GPS] = K(GIMG_LOSS_TEXT) | K(GIMG_LOSS_NATIVE) |
            K(GIMG_LOSS_RESOLUTION) | K(GIMG_LOSS_DESCRIPTION),
        [P_NORM] = K(GIMG_LOSS_XMP) | K(GIMG_LOSS_TEXT) |
            K(GIMG_LOSS_NATIVE) | K(GIMG_LOSS_RESOLUTION) |
            K(GIMG_LOSS_DESCRIPTION),
        [P_RAW] = K(GIMG_LOSS_XMP) | K(GIMG_LOSS_TEXT) | K(GIMG_LOSS_NATIVE),
        [P_COMMON] = K(GIMG_LOSS_RESOLUTION) | K(GIMG_LOSS_DESCRIPTION),
    },
    // WebP: ICCP, EXIF and XMP chunks; no resolution, description or text.
    [W_WEBP] = {
        [P_ALL] = K(GIMG_LOSS_EXIF) | K(GIMG_LOSS_XMP),
        [P_DROP] = 0u,
        [P_GPS] = K(GIMG_LOSS_EXIF),
        [P_NORM] = K(GIMG_LOSS_EXIF) | K(GIMG_LOSS_XMP),
        [P_RAW] = K(GIMG_LOSS_EXIF) | K(GIMG_LOSS_XMP),
        [P_COMMON] = 0u,
    },
    // GIF: Comment Extensions, from the raw block or the description.
    [W_GIF] = {
        [P_ALL] = K(GIMG_LOSS_COMMENTS) | K(GIMG_LOSS_DESCRIPTION),
        [P_DROP] = 0u,
        [P_GPS] = K(GIMG_LOSS_COMMENTS) | K(GIMG_LOSS_DESCRIPTION),
        [P_NORM] = K(GIMG_LOSS_COMMENTS) | K(GIMG_LOSS_DESCRIPTION),
        [P_RAW] = K(GIMG_LOSS_COMMENTS),
        [P_COMMON] = K(GIMG_LOSS_DESCRIPTION),
    },
    // BMP: the resolution, where the policy writes common metadata.
    [W_BMP] = {
        [P_ALL] = K(GIMG_LOSS_RESOLUTION),
        [P_DROP] = 0u,
        [P_GPS] = K(GIMG_LOSS_RESOLUTION),
        [P_NORM] = K(GIMG_LOSS_RESOLUTION),
        [P_RAW] = 0u,
        [P_COMMON] = K(GIMG_LOSS_RESOLUTION),
    },
    // ICO: no metadata at all.
    [W_ICO] = {0u},
};

/** Whether the writer writes @p kind under any policy at all. */
static bool writer_ever_writes(writer_t w, gimg_loss_kind_t kind) {
  for (int p = 0; p < P_COUNT; p++) {
    if (writes[w][p] & K(kind)) {
      return true;
    }
  }
  return false;
}

static int policy_index(GIMG_Meta_Policy policy) {
  switch (policy) {
  case GIMG_META_DROP_ALL:
    return P_DROP;
  case GIMG_META_STRIP_GPS:
    return P_GPS;
  case GIMG_META_NORMALIZE_EXIF:
    return P_NORM;
  case GIMG_META_KEEP_RAW_ONLY:
    return P_RAW;
  case GIMG_META_KEEP_COMMON_ONLY:
    return P_COMMON;
  default:
    return P_ALL;
  }
}

/**
 * Whether the policy asks for @p kind to be left out, which makes its absence
 * the caller's doing and not a loss.
 *
 *  - DROP_ALL asks for all metadata to go.  Playback structure and items are
 *    not metadata and are not named by it.
 *  - KEEP_COMMON_ONLY keeps the common fields (resolution, description) and
 *    the colour, and removes the raw kinds.
 *  - KEEP_RAW_ONLY keeps raw blocks and removes the common fields and the
 *    colour read from the raster; the PNG page also lists Exif, XMP and text
 *    among what it omits.
 *  - STRIP_GPS removes the XMP packet, which can carry a location and is not
 *    parsed.
 *  - The background color and the pixel aspect ratio go under every policy
 *    but PRESERVE_ALL, STRIP_GPS and NORMALIZE_EXIF (PRESENTATION_KINDS).
 */
static bool policy_removes(
    int p, writer_t w, gimg_loss_kind_t kind) {
  const uint32_t bit = K(kind);
  if (bit & STRUCTURAL_KINDS) {
    return false;
  }
  switch (p) {
  case P_DROP:
    return true;
  case P_COMMON:
    return (bit & (RAW_KINDS | PRESENTATION_KINDS)) != 0u;
  case P_RAW: {
    uint32_t removed = K(GIMG_LOSS_RESOLUTION) | K(GIMG_LOSS_DESCRIPTION) |
        K(GIMG_LOSS_ICC) | PRESENTATION_KINDS;
    if (w == W_PNG) {
      removed |= K(GIMG_LOSS_EXIF) | K(GIMG_LOSS_XMP) | K(GIMG_LOSS_TEXT);
    }
    return (bit & removed) != 0u;
  }
  case P_GPS:
    return kind == GIMG_LOSS_XMP;
  default:
    return false;
  }
}

// ---------------------------------------------------------------------------
// Messages
//
// A diagnostic keeps the pointer it is given, so every message is a string
// literal.  `fmt_has_no` is for a format that has no place for the kind at all,
// `own_form` for a writer that carries the kind only when it arrived in that
// format's own form, `not_written` for a limit of the writer in a format that
// could hold it, and `not_under_common` for a policy that keeps the kind and a
// writer that leaves it out anyway.
// ---------------------------------------------------------------------------

#define NO_PLACE(L, N, F) L " dropped: the " F " format has no " N
#define NOT_WRITTEN(L, F) L " dropped: the " F " writer does not write it"
#define OWN_FORM(L, N, F) \
  L " dropped: the " F " writer carries only " N " that arrived in " F " form"
#define NOT_UNDER_COMMON(L, N, F) \
  L " dropped: the " F \
    " writer writes no " N " under GIMG_META_KEEP_COMMON_ONLY"

#define WEBP_PROFILE(F) \
  "ICC profile dropped: a WebP document's profile is not on its raster, " \
  "where the " F " writer reads it"

typedef struct {
  const char * lost;         ///< The usual reason.
  const char * under_common; ///< A kind the policy keeps and the writer leaves.
} message_t;

static const message_t messages[GIMG_LOSS_COUNT][W_COUNT] = {
    [GIMG_LOSS_EXIF] = {
        [W_JPEG] = {OWN_FORM("Exif", "Exif", "JPEG"), NULL},
        [W_PNG] = {OWN_FORM("Exif", "Exif", "PNG"), NULL},
        [W_TIFF] = {NOT_WRITTEN("Exif", "TIFF"), NULL},
        [W_WEBP] = {OWN_FORM("Exif", "Exif", "WebP"), NULL},
        [W_GIF] = {NO_PLACE("Exif", "Exif", "GIF"), NULL},
        [W_BMP] = {NO_PLACE("Exif", "Exif", "BMP"), NULL},
        [W_ICO] = {NO_PLACE("Exif", "Exif", "ICO"), NULL},
    },
    [GIMG_LOSS_XMP] = {
        [W_JPEG] = {NOT_WRITTEN("XMP", "JPEG"), NULL},
        [W_PNG] = {NOT_WRITTEN("XMP", "PNG"), NULL},
        [W_TIFF] = {NOT_WRITTEN("XMP", "TIFF"), NULL},
        [W_WEBP] = {NOT_WRITTEN("XMP", "WebP"), NULL},
        [W_GIF] = {NO_PLACE("XMP", "XMP", "GIF"), NULL},
        [W_BMP] = {NO_PLACE("XMP", "XMP", "BMP"), NULL},
        [W_ICO] = {NO_PLACE("XMP", "XMP", "ICO"), NULL},
    },
    [GIMG_LOSS_ICC] = {
        [W_JPEG] = {WEBP_PROFILE("JPEG"), NULL},
        [W_PNG] = {WEBP_PROFILE("PNG"), NULL},
        [W_TIFF] = {WEBP_PROFILE("TIFF"), NULL},
        // Under GIMG_META_KEEP_COMMON_ONLY the WebP writer reads the profile
        // from the raster, as every writer does (it wrote none there until
        // 2026-11-30); a profile only in the ICCP chunk is lost there.
        [W_WEBP] = {WEBP_PROFILE("WebP"), NULL},
        [W_BMP] = {WEBP_PROFILE("BMP"), NULL},
        [W_GIF] = {WEBP_PROFILE("GIF"), NULL},
        [W_ICO] = {WEBP_PROFILE("ICO"), NULL},
    },
    [GIMG_LOSS_RESOLUTION] = {
        [W_WEBP] = {NO_PLACE("Resolution", "resolution", "WebP"), NULL},
        [W_GIF] = {NO_PLACE("Resolution", "resolution", "GIF"), NULL},
        [W_BMP] = {"Resolution dropped: a BMP that wraps a JPEG or PNG stream "
                   "has no resolution of its own",
            NULL},
        [W_ICO] = {NO_PLACE("Resolution", "resolution", "ICO"), NULL},
    },
    [GIMG_LOSS_DESCRIPTION] = {
        [W_JPEG] = {NULL,
            NOT_UNDER_COMMON("Description", "description", "JPEG")},
        [W_PNG] = {NULL,
            NOT_UNDER_COMMON("Description", "description", "PNG")},
        [W_WEBP] = {NO_PLACE("Description", "description", "WebP"), NULL},
        [W_BMP] = {NO_PLACE("Description", "description", "BMP"), NULL},
        [W_ICO] = {NO_PLACE("Description", "description", "ICO"), NULL},
    },
    [GIMG_LOSS_COMMENTS] = {
        [W_JPEG] = {OWN_FORM("Additional comments", "comments", "JPEG"), NULL},
        [W_PNG] = {NOT_WRITTEN("Additional comments", "PNG"), NULL},
        [W_TIFF] = {NOT_WRITTEN("Additional comments", "TIFF"), NULL},
        [W_WEBP] = {NO_PLACE("Additional comments", "comments", "WebP"), NULL},
        [W_GIF] = {OWN_FORM("Additional comments", "comments", "GIF"), NULL},
        [W_BMP] = {NO_PLACE("Additional comments", "comments", "BMP"), NULL},
        [W_ICO] = {NO_PLACE("Additional comments", "comments", "ICO"), NULL},
    },
    [GIMG_LOSS_TEXT] = {
        [W_JPEG] = {NOT_WRITTEN("Text fields", "JPEG"), NULL},
        [W_PNG] = {OWN_FORM("Text fields", "text fields", "PNG"), NULL},
        [W_TIFF] = {OWN_FORM("Text fields", "text fields", "TIFF"), NULL},
        [W_WEBP] = {NO_PLACE("Text fields", "text fields", "WebP"), NULL},
        [W_GIF] = {NOT_WRITTEN("Text fields", "GIF"), NULL},
        [W_BMP] = {NO_PLACE("Text fields", "text fields", "BMP"), NULL},
        [W_ICO] = {NO_PLACE("Text fields", "text fields", "ICO"), NULL},
    },
    [GIMG_LOSS_NATIVE] = {
        [W_JPEG] = {OWN_FORM("Format-specific metadata",
                        "format-specific metadata", "JPEG"),
            NULL},
        [W_PNG] = {OWN_FORM("Format-specific metadata",
                       "format-specific metadata", "PNG"),
            NULL},
        [W_TIFF] = {NOT_WRITTEN("Format-specific metadata", "TIFF"), NULL},
        [W_WEBP] = {NOT_WRITTEN("Format-specific metadata", "WebP"), NULL},
        [W_GIF] = {NOT_WRITTEN("Format-specific metadata", "GIF"), NULL},
        [W_BMP] = {NO_PLACE("Format-specific metadata",
                       "format-specific metadata", "BMP"),
            NULL},
        [W_ICO] = {NO_PLACE("Format-specific metadata",
                       "format-specific metadata", "ICO"),
            NULL},
    },
    [GIMG_LOSS_LOOP_COUNT] = {
        [W_JPEG] = {NO_PLACE("Loop count", "animation loop count", "JPEG"),
            NULL},
        [W_PNG] = {"Loop count dropped: a PNG of one frame is not an "
                   "animation and has no place for one",
            NULL},
        [W_TIFF] = {NO_PLACE("Loop count", "animation loop count", "TIFF"),
            NULL},
        [W_WEBP] = {"Loop count dropped: a WebP of one frame is not an "
                    "animation and has no place for one",
            NULL},
        [W_BMP] = {NO_PLACE("Loop count", "animation loop count", "BMP"),
            NULL},
        [W_ICO] = {NO_PLACE("Loop count", "animation loop count", "ICO"),
            NULL},
    },
    [GIMG_LOSS_FRAME_DELAY] = {
        [W_JPEG] = {NO_PLACE("Frame delays", "frame delays", "JPEG"), NULL},
        [W_PNG] = {"Frame delays dropped: a PNG of one frame is not an "
                   "animation and has no place for one",
            NULL},
        [W_TIFF] = {NO_PLACE("Frame delays", "frame delays", "TIFF"), NULL},
        [W_WEBP] = {"Frame delays dropped: a WebP of one frame is not an "
                    "animation and has no place for one",
            NULL},
        [W_BMP] = {NO_PLACE("Frame delays", "frame delays", "BMP"), NULL},
        [W_ICO] = {NO_PLACE("Frame delays", "frame delays", "ICO"), NULL},
    },
    [GIMG_LOSS_HOTSPOT] = {
        [W_JPEG] = {NO_PLACE("Cursor hotspot", "cursor hotspot", "JPEG"),
            NULL},
        [W_PNG] = {NO_PLACE("Cursor hotspot", "cursor hotspot", "PNG"), NULL},
        [W_TIFF] = {NO_PLACE("Cursor hotspot", "cursor hotspot", "TIFF"),
            NULL},
        [W_WEBP] = {NO_PLACE("Cursor hotspot", "cursor hotspot", "WebP"),
            NULL},
        [W_GIF] = {NO_PLACE("Cursor hotspot", "cursor hotspot", "GIF"), NULL},
        [W_BMP] = {NO_PLACE("Cursor hotspot", "cursor hotspot", "BMP"), NULL},
    },
    [GIMG_LOSS_ITEM_ROLES] = {
        [W_JPEG] = {"Item roles dropped: the JPEG writer stores the second "
                    "item as the Exif thumbnail whatever its role",
            NULL},
        [W_PNG] = {"Item roles dropped: the PNG writer writes every item as "
                   "an animation frame",
            NULL},
        [W_TIFF] = {"Item roles dropped: the TIFF writer keeps the level "
                    "role only; a thumbnail, alternate or static image becomes a plain "
                    "page",
            NULL},
        [W_WEBP] = {"Item roles dropped: the WebP writer writes every item "
                    "as an animation frame",
            NULL},
        [W_GIF] = {"Item roles dropped: the GIF writer writes every item as "
                   "an animation frame",
            NULL},
    },
    [GIMG_LOSS_ITEMS] = {
        [W_JPEG] = {"Items dropped: the JPEG writer writes the first item "
                    "and the thumbnails Exif, JFIF and JFXX segments hold - "
                    "each in the segment it came in, and a hand-built "
                    "document's second item as the Exif one",
            NULL},
        [W_BMP] = {"Items dropped: the BMP writer writes the first item only",
            NULL},
        [W_ICO] = {"Items dropped: the ICO writer writes only image and "
                   "alternate items",
            NULL},
    },
    // The TIFF writer writes each page's own metadata, and reports what one
    // page could not carry under the kind it is.
#define ITEM_META(F) \
  "Item metadata dropped: the " F " writer writes the document's metadata " \
  "only, and an item has metadata of its own"
    [GIMG_LOSS_ITEM_METADATA] = {
        [W_JPEG] = {ITEM_META("JPEG"), NULL},
        [W_PNG] = {ITEM_META("PNG"), NULL},
        [W_WEBP] = {ITEM_META("WebP"), NULL},
        [W_GIF] = {ITEM_META("GIF"), NULL},
        [W_BMP] = {ITEM_META("BMP"), NULL},
        [W_ICO] = {ITEM_META("ICO"), NULL},
    },
#undef ITEM_META
    // Where the format holds the field but the writer could not state this
    // value (a palette without the color, a ratio past the field's range), the
    // writer gives its own sentence through gimg_save_loss_note_reason().
    [GIMG_LOSS_BACKGROUND] = {
        [W_JPEG] = {NO_PLACE("Background color", "background color", "JPEG"),
            NULL},
        [W_TIFF] = {NO_PLACE("Background color", "background color", "TIFF"),
            NULL},
        [W_WEBP] = {"Background color dropped: a WebP of one frame is not an "
                    "animation and has no place for one",
            NULL},
        [W_BMP] = {NO_PLACE("Background color", "background color", "BMP"),
            NULL},
        [W_ICO] = {NO_PLACE("Background color", "background color", "ICO"),
            NULL},
    },
    [GIMG_LOSS_ASPECT] = {
        [W_WEBP] = {NO_PLACE("Pixel aspect ratio", "pixel aspect ratio",
                        "WebP"),
            NULL},
        [W_BMP] = {"Pixel aspect ratio dropped: the BMP writer states a "
                   "resolution or nothing, and a ratio is neither",
            NULL},
        [W_ICO] = {NO_PLACE("Pixel aspect ratio", "pixel aspect ratio", "ICO"),
            NULL},
    },
    [GIMG_LOSS_DISPOSE] = {
        [W_JPEG] = {NO_PLACE("Frame disposal", "frame disposal", "JPEG"), NULL},
        [W_PNG] = {"Frame disposal dropped: a PNG of one frame is not an "
                   "animation and has no place for one",
            NULL},
        [W_TIFF] = {NO_PLACE("Frame disposal", "frame disposal", "TIFF"), NULL},
        [W_WEBP] = {"Frame disposal dropped: a WebP of one frame is not an "
                    "animation and has no place for one",
            NULL},
        [W_GIF] = {"Frame disposal dropped: the GIF writer chooses each "
                   "frame's disposal for the rectangles it writes",
            NULL},
        [W_BMP] = {NO_PLACE("Frame disposal", "frame disposal", "BMP"), NULL},
        [W_ICO] = {NO_PLACE("Frame disposal", "frame disposal", "ICO"), NULL},
    },
    [GIMG_LOSS_BLEND] = {
        [W_JPEG] = {NO_PLACE("Frame blending", "frame blending", "JPEG"), NULL},
        [W_PNG] = {"Frame blending dropped: the PNG writer writes every frame "
                   "as the whole composited canvas, which replaces "
                   "(APNG_BLEND_OP_SOURCE)",
            NULL},
        [W_TIFF] = {NO_PLACE("Frame blending", "frame blending", "TIFF"), NULL},
        [W_WEBP] = {"Frame blending dropped: the WebP writer writes every "
                    "frame as the composited picture, which replaces (no "
                    "blending)",
            NULL},
        [W_GIF] = {NO_PLACE("Frame blending", "frame blending", "GIF"), NULL},
        [W_BMP] = {NO_PLACE("Frame blending", "frame blending", "BMP"), NULL},
        [W_ICO] = {NO_PLACE("Frame blending", "frame blending", "ICO"), NULL},
    },
    [GIMG_LOSS_ALPHA] = {
        [W_JPEG] = {"Alpha dropped: the JPEG format has no alpha channel, so "
                    "the picture's transparency is not stored and every "
                    "pixel keeps its color samples as they are; composite "
                    "the picture over a background with gimg_ops_composite "
                    "before saving it",
            NULL},
        [W_BMP] = {"Alpha dropped: the BMP writer's BI_JPEG payload is a "
                   "JPEG, which has no alpha channel, so the picture's "
                   "transparency is not stored and every pixel keeps its "
                   "color samples as they are; write the BMP without the "
                   "wrapper, or composite the picture over a background "
                   "with gimg_ops_composite before saving it",
            NULL},
    },
};

/** The one-frame sentence for a kind whose table entry is the animated
 *  writer's, or NULL when the table's sentence covers both. */
static const char * one_frame_text(gimg_loss_kind_t kind, writer_t w) {
  if (kind == GIMG_LOSS_BLEND && w == W_PNG) {
    return "Frame blending dropped: a PNG of one frame is not an animation "
           "and has no place for one";
  }
  if (kind == GIMG_LOSS_BLEND && w == W_WEBP) {
    return "Frame blending dropped: a WebP of one frame is not an animation "
           "and has no place for one";
  }
  return NULL;
}

// ---------------------------------------------------------------------------
// What the document holds
// ---------------------------------------------------------------------------

typedef struct {
  uint32_t present;                 ///< Bit per kind.
  uint32_t family[GIMG_LOSS_COUNT]; ///< Families the raw kinds came from.
  /**
   * A WebP ICCP chunk the document holds and its first item's decoded raster
   * does not carry (the raster was replaced, or built without it).  The WebP
   * decoder puts the profile on the rasters it returns as well as keeping the
   * raw block, but a raster the caller supplied in its place has none, and
   * every writer but WebP's reads the profile from the raster, so it does not
   * cross.
   */
  bool webp_profile_off_raster;
} inventory_t;

/** The sentence for an item's own pixel aspect ratio that a writer stating
 * one for the file cannot carry. */
#define ITEM_ASPECT(F) \
  "Pixel aspect ratio dropped: the " F " writer states one ratio for the " \
  "file, the document's, and an item states another"

static writer_t writer_of(const char * name) {
  if (!name) {
    return W_NONE;
  }
  for (int w = 0; w < W_COUNT; w++) {
    if (strcmp(name, writer_codec_name[w]) == 0) {
      return (writer_t)w;
    }
  }
  return W_NONE;
}

static void add_raw(inventory_t * inv, gimg_loss_kind_t kind, uint32_t family) {
  inv->present |= K(kind);
  inv->family[kind] |= family;
}

/** Count the framed comments in a raw block (`prefix` bytes of length each). */
static size_t count_framed(const gimg_meta_raw_block_t * b, size_t prefix) {
  size_t count = 0;
  size_t offset = 0;
  const unsigned char * p = (const unsigned char *)b->data;
  while (p && offset + prefix <= b->size) {
    size_t len = 0;
    for (size_t i = 0; i < prefix; i++) {
      len = (len << 8) | p[offset + i];
    }
    offset += prefix;
    if (len > b->size - offset) {
      break;
    }
    if (len > 0u) {
      count++;
    }
    offset += len;
  }
  return count;
}

static void classify_raw(
    inventory_t * inv, const gimg_meta_raw_block_t * b, bool has_description) {
  if (!b->format_id || b->size == 0u) {
    return;
  }
  const uint32_t id = b->tag_or_chunk_id;
  if (strcmp(b->format_id, "jpeg") == 0) {
    switch (id) {
    case GIMG_JPEG_RAW_APP0:
    case GIMG_JPEG_RAW_APP0_JFXX: // Density and thumbnail: both rebuilt.
    case GIMG_JPEG_RAW_APP14:     // The colour transform, not metadata.
    case GIMG_JPEG_RAW_APP2_ICC:  // The profile is judged on the raster.
    case GIMG_JPEG_RAW_APP2_ICC_CHUNKS:
      return;
    case GIMG_JPEG_RAW_APP1_EXIF:
      add_raw(inv, GIMG_LOSS_EXIF, F_JPEG);
      return;
    case GIMG_JPEG_RAW_APP1_XMP:
    case GIMG_JPEG_RAW_APP1_XMP_EXTENDED:
      add_raw(inv, GIMG_LOSS_XMP, F_XMP);
      return;
    case GIMG_JPEG_RAW_COM:
      // The first comment is the description; only more than that, or a
      // comment with no description to carry it, is a kind of its own.
      if (count_framed(b, 2u) > 1u || !has_description) {
        add_raw(inv, GIMG_LOSS_COMMENTS, F_JPEG);
      }
      return;
    default:
      add_raw(inv, GIMG_LOSS_NATIVE, F_JPEG);
      return;
    }
  }
  if (strcmp(b->format_id, "png") == 0) {
    if (id == (uint32_t)GIMG_PNG_eXIf) {
      add_raw(inv, GIMG_LOSS_EXIF, F_PNG);
    }
    else if (id == (uint32_t)GIMG_PNG_RAW_XMP) {
      add_raw(inv, GIMG_LOSS_XMP, F_XMP);
    }
    else {
      // No writer reads a PNG raw block other than eXIf; the chunk list is
      // what the PNG writer writes from.
      add_raw(inv, GIMG_LOSS_NATIVE, F_OTHER);
    }
    return;
  }
  if (strcmp(b->format_id, "webp") == 0) {
    if (id == GIMG_WEBP_EXIF) {
      add_raw(inv, GIMG_LOSS_EXIF, F_WEBP);
    }
    else if (id == GIMG_WEBP_XMP) {
      add_raw(inv, GIMG_LOSS_XMP, F_XMP);
    }
    else if (id == GIMG_WEBP_ICCP) {
      inv->webp_profile_off_raster = true; // Settled in take_inventory().
    }
    else {
      add_raw(inv, GIMG_LOSS_NATIVE, F_OTHER);
    }
    return;
  }
  if (strcmp(b->format_id, "tiff") == 0) {
    if (id == GIMG_TIFF_TAG_XMP) {
      add_raw(inv, GIMG_LOSS_XMP, F_XMP);
      return;
    }
    for (size_t i = 0; i < GIMG_TIFF_INFO_COUNT; i++) {
      if (id == gimg_tiff_info_tags[i]) {
        add_raw(inv, GIMG_LOSS_TEXT, F_TIFF);
        return;
      }
    }
    if (id == GIMG_TIFF_TAG_INK_NAMES) {
      // The one format-specific TIFF block the TIFF writer reads: it writes
      // the names on a first page of InkSet 2 whose inks they name, and notes
      // the loss itself when the page is anything else.
      add_raw(inv, GIMG_LOSS_NATIVE, F_TIFF);
      return;
    }
    add_raw(inv, GIMG_LOSS_NATIVE, F_OTHER);
    return;
  }
  if (strcmp(b->format_id, "gif") == 0) {
    if (id == GIMG_GIF_RAW_COMMENT) {
      if (count_framed(b, GIMG_GIF_RAW_COMMENT_PREFIX) > 1u || !has_description) {
        add_raw(inv, GIMG_LOSS_COMMENTS, F_GIF);
      }
      return;
    }
    add_raw(inv, GIMG_LOSS_NATIVE, F_OTHER);
    return;
  }
  // Any other format id is a caller's own and no writer reads it.
  add_raw(inv, GIMG_LOSS_NATIVE, F_OTHER);
}

static bool is_role_of_interest(GIMG_Item_Role role) {
  return role == GIMG_ITEM_THUMBNAIL || role == GIMG_ITEM_LEVEL ||
      role == GIMG_ITEM_ALTERNATE;
}

bool gimg_save_loss_nonsquare_aspect(
    const GIMG_Doc * doc, uint32_t * num, uint32_t * den) {
  uint32_t n = 0u, d = 0u;
  if (!gimg_doc_pixel_aspect_ratio(doc, &n, &d) || n == 0u || d == 0u ||
      n == d) {
    return false;
  }
  if (num) {
    *num = n;
  }
  if (den) {
    *den = d;
  }
  return true;
}

bool gimg_save_loss_item_nonsquare_aspect(
    const GIMG_Item * item, uint32_t * num, uint32_t * den) {
  uint32_t n = 0u, d = 0u;
  if (!gimg_item_pixel_aspect_ratio(item, &n, &d) || n == 0u || d == 0u ||
      n == d) {
    return false;
  }
  if (num) {
    *num = n;
  }
  if (den) {
    *den = d;
  }
  return true;
}

/**
 * Whether an item after the first states a pixel aspect ratio of its own
 * that is not the document's. Square and none are one statement here, as
 * they are to every format: neither is something to lose.
 */
static bool items_own_aspect_differs(const GIMG_Doc * doc) {
  uint32_t dn = 1u, dd = 1u;
  if (!gimg_save_loss_nonsquare_aspect(doc, &dn, &dd)) {
    dn = dd = 1u;
  }
  for (size_t i = 1; i < doc->item_count; i++) {
    const GIMG_Item * item = &doc->items[i];
    if (!gimg_item_has_own_pixel_aspect_ratio(item)) {
      continue;
    }
    uint32_t n = 1u, d = 1u;
    if (!gimg_save_loss_item_nonsquare_aspect(item, &n, &d)) {
      n = d = 1u;
    }
    if ((uint64_t)n * dd != (uint64_t)dn * d) {
      return true;
    }
  }
  return false;
}

/** What one set of metadata - the document's, or an item's own - holds. */
static void take_metadata(inventory_t * inv, const GIMG_Meta_Common * common,
    const GIMG_Meta_Raw * raw) {
  bool has_description = false;
  if (common) {
    const char * desc = gimg_meta_common_description(common);
    if (desc && desc[0] != '\0') {
      inv->present |= K(GIMG_LOSS_DESCRIPTION);
      has_description = true;
    }
    uint32_t x = 0, y = 0;
    if (gimg_meta_common_dpi(common, &x, &y) == GIMG_OK && x > 0u &&
        y > 0u) {
      inv->present |= K(GIMG_LOSS_RESOLUTION);
    }
  }
  if (raw) {
    for (size_t i = 0; i < raw->count; i++) {
      classify_raw(inv, &raw->blocks[i], has_description);
    }
  }
}

/**
 * Whether an item after the first has metadata of its own that the policy
 * keeps: common fields under a policy that writes them, raw blocks under one
 * that writes those. An own container the policy empties holds nothing to
 * lose.
 */
static bool items_own_meta_kept(const GIMG_Doc * doc, int p) {
  const bool keep_common = p != P_DROP && p != P_RAW;
  const bool keep_raw = p != P_DROP && p != P_COMMON;
  for (size_t i = 1; i < doc->item_count; i++) {
    const GIMG_Item * item = &doc->items[i];
    if (keep_raw && item->own_raw) {
      for (size_t b = 0; b < item->own_raw->count; b++) {
        if (item->own_raw->blocks[b].size > 0u) {
          return true;
        }
      }
    }
    if (keep_common && item->own_common) {
      const char * desc = gimg_meta_common_description(item->own_common);
      uint32_t x = 0, y = 0;
      const bool dpi =
          gimg_meta_common_dpi(item->own_common, &x, &y) == GIMG_OK &&
          x > 0u && y > 0u;
      if ((desc && desc[0] != '\0') || dpi) {
        return true;
      }
    }
  }
  return false;
}

/**
 * @p per_item: the writer writes each item's own metadata (TIFF), so what the
 * items hold of their own is held by the document as much as its own is.
 */
static void take_inventory(
    const GIMG_Doc * doc, inventory_t * inv, bool per_item) {
  memset(inv, 0, sizeof(*inv));

  take_metadata(inv, doc->meta_common, doc->meta_raw);
  for (size_t i = 1; per_item && i < doc->item_count; i++) {
    take_metadata(inv, doc->items[i].own_common, doc->items[i].own_raw);
  }
  if (inv->webp_profile_off_raster) {
    const GIMG_Raster * first =
        doc->item_count > 0u ? doc->items[0].raster : NULL;
    if (!first) {
      // Not decoded yet.  The WebP decoder puts the profile on every raster it
      // returns, and a writer decodes an item that has none through it, so the
      // profile is there when it is read.
      inv->webp_profile_off_raster = false;
    }
    else {
      const GCOL_Color_Info * ci = gimg_raster_color_info_const(first);
      if (ci && ci->icc_bytes && ci->icc_size > 0u) {
        inv->webp_profile_off_raster = false; // On the raster, as decoded or put there.
      }
    }
  }
  // A PNG-loaded document keeps its text, XMP and private chunks in the chunk
  // list, not in raw blocks.
  const uint32_t png = gimg_png_doc_loss_kinds(doc);
  for (int k = 0; k < GIMG_LOSS_COUNT; k++) {
    if (png & K(k)) {
      // XMP in the chunk list is the PNG writer's alone; the loader also
      // keeps an iTXt packet as a raw block, which every XMP writer reads
      // and classify_raw() counts.
      add_raw(inv, (gimg_loss_kind_t)k, F_PNG);
    }
  }

  uint32_t loops = 0;
  if (gimg_doc_loop_count(doc, &loops)) {
    inv->present |= K(GIMG_LOSS_LOOP_COUNT);
  }
  for (size_t i = 0; i < doc->item_count; i++) {
    const GIMG_Item * item = &doc->items[i];
    if (item->frame_delay_num != 0u) {
      inv->present |= K(GIMG_LOSS_FRAME_DELAY);
    }
    if (item->hotspot_x || item->hotspot_y) {
      inv->present |= K(GIMG_LOSS_HOTSPOT);
    }
  }
  if (gimg_ico_doc_is_cursor(doc)) {
    inv->present |= K(GIMG_LOSS_HOTSPOT);
  }

  // A background at alpha 0 is the same statement as none
  // (gimg_doc_set_background_color()), and a square pixel is what every
  // format assumes when it says nothing, so neither is something to lose.
  uint8_t bg[4];
  if (gimg_doc_background_color(doc, bg) && bg[3] != 0u) {
    inv->present |= K(GIMG_LOSS_BACKGROUND);
  }
  // The document's ratio, or an item's own: either is a ratio a writer with
  // no place for one loses.
  uint32_t par_num = 0u, par_den = 0u;
  if (gimg_save_loss_nonsquare_aspect(doc, &par_num, &par_den)) {
    inv->present |= K(GIMG_LOSS_ASPECT);
  }
  for (size_t i = 1; i < doc->item_count; i++) {
    if (gimg_item_has_own_pixel_aspect_ratio(&doc->items[i]) &&
        gimg_save_loss_item_nonsquare_aspect(&doc->items[i], NULL, NULL)) {
      inv->present |= K(GIMG_LOSS_ASPECT);
    }
  }
  for (size_t i = 0; i < doc->item_count; i++) {
    if (gimg_item_dispose_op(&doc->items[i]) != GIMG_DISPOSE_NONE) {
      inv->present |= K(GIMG_LOSS_DISPOSE);
    }
    if (gimg_item_blend_op(&doc->items[i]) != GIMG_BLEND_SOURCE) {
      inv->present |= K(GIMG_LOSS_BLEND);
    }
  }
}

/**
 * Whether the writer has a place for a presentation or frame kind in this
 * document.  Where it has a place and still could not state the value, the
 * writer notes it; this answers only "is there a field at all".
 */
static bool carries_presentation(writer_t w, gimg_loss_kind_t kind, size_t n) {
  switch (kind) {
  case GIMG_LOSS_BACKGROUND:
    return w == W_PNG || w == W_GIF || (w == W_WEBP && n > 1u);
  case GIMG_LOSS_ASPECT:
    return w == W_JPEG || w == W_PNG || w == W_GIF || w == W_TIFF;
  case GIMG_LOSS_DISPOSE:
    // GIF writes a disposal for every frame and notes where it is not the
    // item's; APNG and animated WebP write the item's own.
    return w == W_GIF || ((w == W_PNG || w == W_WEBP) && n > 1u);
  case GIMG_LOSS_BLEND:
    // Every animation writer here writes whole composited frames, which
    // replace, so an item's blend operation is never what is written.
    return false;
  default:
    return true;
  }
}

// ---------------------------------------------------------------------------
// Items
// ---------------------------------------------------------------------------

/**
 * The item kinds: items with no place in the file, and roles that become
 * something else.  Sets bits in @p out.
 */
static uint32_t item_losses(const GIMG_Doc * doc, writer_t w, int p) {
  const size_t n = doc->item_count;
  uint32_t out = 0u;
  switch (w) {
  case W_BMP:
    if (n > 1u) {
      out |= K(GIMG_LOSS_ITEMS);
    }
    break;
  case W_JPEG: {
    if (n < 2u) {
      break;
    }
    // Each thumbnail item goes where gimg_jpeg_thumbs_written() says the
    // writer puts it: the raw block it came in (Exif's IFD1, the JFIF APP0,
    // a JFXX APP0), or IFD1 for a hand-built document's second item. The
    // policies that drop APP segments drop the thumbnails with them, which
    // is the caller's request, so only items past the second are reported
    // under them. In another format's document the items are frames.
    const bool apps = p != P_DROP && p != P_COMMON;
    if (!gimg_jpeg_doc_items_are_thumbnails(doc)) {
      out |= K(GIMG_LOSS_ITEMS);
    }
    else if (apps) {
      if (n - 1u > gimg_jpeg_thumbs_written(doc, true)) {
        out |= K(GIMG_LOSS_ITEMS);
      }
      const size_t ifd1 = gimg_jpeg_exif_thumb_item(doc);
      if (ifd1 != SIZE_MAX &&
          is_role_of_interest(gimg_item_role(&doc->items[ifd1])) &&
          gimg_item_role(&doc->items[ifd1]) != GIMG_ITEM_THUMBNAIL) {
        out |= K(GIMG_LOSS_ITEM_ROLES);
      }
    }
    else if (n > 2u) {
      out |= K(GIMG_LOSS_ITEMS);
    }
    break;
  }
  case W_ICO:
    for (size_t i = 0; i < n; i++) {
      const GIMG_Item_Role role = gimg_item_role(&doc->items[i]);
      if (role != GIMG_ITEM_IMAGE && role != GIMG_ITEM_ALTERNATE) {
        out |= K(GIMG_LOSS_ITEMS);
      }
    }
    break;
  case W_TIFF:
    for (size_t i = 1; i < n; i++) {
      const GIMG_Item_Role role = gimg_item_role(&doc->items[i]);
      if ((is_role_of_interest(role) && role != GIMG_ITEM_LEVEL) ||
          role == GIMG_ITEM_STATIC_IMAGE) {
        out |= K(GIMG_LOSS_ITEM_ROLES);
      }
    }
    break;
  case W_PNG:
  case W_WEBP:
  case W_GIF:
    for (size_t i = 1; i < n; i++) {
      if (is_role_of_interest(gimg_item_role(&doc->items[i]))) {
        out |= K(GIMG_LOSS_ITEM_ROLES);
      }
    }
    break;
  default:
    break;
  }
  return out;
}

/** Whether the writer carries the playback kind for this document. */
static bool writes_playback(writer_t w, gimg_loss_kind_t kind, size_t n) {
  switch (w) {
  case W_GIF:
    return true;
  case W_PNG:
  case W_WEBP:
    return n > 1u && (kind == GIMG_LOSS_LOOP_COUNT ||
                         kind == GIMG_LOSS_FRAME_DELAY);
  default:
    return false;
  }
}

// ---------------------------------------------------------------------------
// Report
// ---------------------------------------------------------------------------

static void append_warning(GIMG_Diagnostics * d, const char * codec_name,
    const char * text) {
  gimg_diag_add(d, codec_name, GIMG_DIAG_NO_INDEX, GIMG_DIAG_NO_INDEX, 0u, 0u, GIMG_DIAG_WARNING, text);
}

void gimg_save_loss_report(const gimg_save_loss_t * scope, const GIMG_Doc * doc,
    const char * codec_name, const GIMG_Save_Options * options,
    GIMG_Save_Report * report) {
  if (!doc || !report || !report->diagnostics) {
    return;
  }
  const writer_t w = writer_of(codec_name);
  if (w == W_NONE) {
    return;
  }
  const int p = policy_index(
      options ? options->metadata_policy : GIMG_META_PRESERVE_ALL);

  inventory_t inv;
  take_inventory(doc, &inv, w == W_TIFF);

  uint32_t lost = 0u;
  uint32_t under_common = 0u; // Of those, the ones the policy keeps.

  for (int k = 0; k < GIMG_LOSS_COUNT; k++) {
    const gimg_loss_kind_t kind = (gimg_loss_kind_t)k;
    const uint32_t bit = K(kind);
    if (!(inv.present & bit) || (bit & STRUCTURAL_KINDS) ||
        (bit & PRESENTATION_KINDS) || kind == GIMG_LOSS_ICC) {
      continue;
    }
    bool is_lost = false;
    if (bit & RAW_KINDS) {
      // A writer reads its own family's blocks, and the one that carries XMP
      // reads every family's packet (gimg_meta_raw_xmp_copy()).
      uint32_t carried = writer_family[w];
      if (kind == GIMG_LOSS_XMP && (carried & F_XMP) != 0u) {
        carried |= F_XMP;
      }
      const uint32_t own = inv.family[kind] & carried;
      const uint32_t foreign = inv.family[kind] & ~carried;
      is_lost = foreign != 0u || (own != 0u && !(writes[w][p] & bit));
      if (is_lost && foreign == 0u && writer_ever_writes(w, kind)) {
        under_common |= bit;
      }
    }
    else {
      uint32_t mask = writes[w][p];
      if (w == W_BMP && options && options->bmp_wrapper != GIMG_BMP_WRAPPER_NONE) {
        mask = 0u; // The wrapped stream is saved from a bare raster.
      }
      is_lost = !(mask & bit);
      if (is_lost && writer_ever_writes(w, kind)) {
        under_common |= bit;
      }
    }
    if (is_lost && !policy_removes(p, w, kind)) {
      lost |= bit;
    }
  }

  // What the writer reported: what only it could see (the profile on a
  // decoded raster, a value past what the format's field holds).
  const uint32_t noted = scope ? scope->noted : 0u;
  for (int k = 0; k < GIMG_LOSS_COUNT; k++) {
    const gimg_loss_kind_t kind = (gimg_loss_kind_t)k;
    if ((noted & K(kind)) && !policy_removes(p, w, kind)) {
      lost |= K(kind);
    }
  }
  if ((lost & K(GIMG_LOSS_ICC)) && p == P_COMMON) {
    under_common |= K(GIMG_LOSS_ICC);
  }

  // A profile that arrived in a WebP chunk and is not on the raster reaches
  // only the WebP writer, which reads the chunk - and not under the policy that
  // keeps colour but drops the chunks.
  if (inv.webp_profile_off_raster &&
      (w != W_WEBP || p == P_COMMON) && !policy_removes(p, w, GIMG_LOSS_ICC)) {
    lost |= K(GIMG_LOSS_ICC);
    if (w == W_WEBP) {
      under_common |= K(GIMG_LOSS_ICC);
    }
  }

  // Playback and items.
  const size_t n = doc->item_count;
  for (int k = GIMG_LOSS_LOOP_COUNT; k <= GIMG_LOSS_FRAME_DELAY; k++) {
    const gimg_loss_kind_t kind = (gimg_loss_kind_t)k;
    if ((inv.present & K(kind)) && !writes_playback(w, kind, n)) {
      lost |= K(kind);
    }
  }
  if ((inv.present & K(GIMG_LOSS_HOTSPOT)) && w != W_ICO) {
    lost |= K(GIMG_LOSS_HOTSPOT);
  }
  lost |= item_losses(doc, w, p);
  if (w != W_TIFF && items_own_meta_kept(doc, p)) {
    lost |= K(GIMG_LOSS_ITEM_METADATA);
  }

  // A writer that states one ratio for the whole file (JPEG, PNG, GIF)
  // states the document's, so an item whose own ratio is another loses it.
  // TIFF states each page's.
  const char * item_aspect_text = NULL;
  if ((w == W_JPEG || w == W_PNG || w == W_GIF) &&
      items_own_aspect_differs(doc) &&
      !policy_removes(p, w, GIMG_LOSS_ASPECT)) {
    lost |= K(GIMG_LOSS_ASPECT);
    item_aspect_text = w == W_JPEG
        ? ITEM_ASPECT("JPEG")
        : w == W_PNG ? ITEM_ASPECT("PNG") : ITEM_ASPECT("GIF");
  }

  // The background, the aspect ratio and the frame operations: a writer with
  // no field for one loses it; one with a field notes what it could not say.
  const gimg_loss_kind_t shown[] = {GIMG_LOSS_BACKGROUND, GIMG_LOSS_ASPECT,
      GIMG_LOSS_DISPOSE, GIMG_LOSS_BLEND};
  for (size_t s = 0; s < sizeof(shown) / sizeof(shown[0]); s++) {
    const gimg_loss_kind_t kind = shown[s];
    if ((inv.present & K(kind)) && !carries_presentation(w, kind, n) &&
        !policy_removes(p, w, kind)) {
      lost |= K(kind);
    }
  }

  for (int k = 0; k < GIMG_LOSS_COUNT; k++) {
    if (!(lost & K(k))) {
      continue;
    }
    const message_t * m = &messages[k][w];
    const char * text =
        (under_common & K(k)) && m->under_common ? m->under_common : m->lost;
    if (!text) {
      text = m->under_common;
    }
    if (n <= 1u && one_frame_text((gimg_loss_kind_t)k, w)) {
      text = one_frame_text((gimg_loss_kind_t)k, w);
    }
    if (k == GIMG_LOSS_ASPECT && item_aspect_text) {
      text = item_aspect_text;
    }
    if (scope && scope->reason[k]) {
      text = scope->reason[k]; // The writer's own account wins.
    }
    if (text) {
      append_warning(report->diagnostics, writer_codec_name[w], text);
    }
  }
}
