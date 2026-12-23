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
 * What a save could not carry from the document into the file.
 *
 * Each writer has its own idea of what it can store, and a document that was
 * loaded from one format and saved as another meets the difference as a
 * silent loss: the file is written, the result is GIMG_OK, and the Exif, the
 * profile or the loop count is simply not in it.  This module is the one place
 * that knows, for every writer and every metadata policy, which kinds of
 * metadata reach the file, and it turns the difference between what the
 * document holds and what the writer stored into one warning per kind,
 * appended to GIMG_Save_Report.diagnostics.
 *
 * Nothing here changes what is written.  What a policy asked to have removed
 * is not a loss and is not reported.
 */

#ifndef GHOTI_IO_GIMG_SRC_META_META_LOSS_H
#define GHOTI_IO_GIMG_SRC_META_META_LOSS_H

#include <ghoti.io/image/macros.h>

#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/doc.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** A kind of metadata (or document-level fact) a save can fail to carry. */
typedef enum {
  GIMG_LOSS_EXIF = 0, ///< An Exif block.
  GIMG_LOSS_XMP,      ///< An XMP packet.
  GIMG_LOSS_ICC,      ///< An ICC profile (known to the writer, not the document).
  GIMG_LOSS_RESOLUTION,  ///< The document's dots per inch.
  GIMG_LOSS_DESCRIPTION, ///< The document's common description.
  GIMG_LOSS_COMMENTS,    ///< Comments beyond the one the description holds.
  GIMG_LOSS_TEXT,        ///< PNG text chunks, TIFF text tags.
  GIMG_LOSS_NATIVE,      ///< Any other format-specific block (IPTC, tIME, ...).
  GIMG_LOSS_LOOP_COUNT,  ///< An animation's loop count.
  GIMG_LOSS_FRAME_DELAY, ///< Per-frame delays.
  GIMG_LOSS_HOTSPOT,     ///< A cursor hotspot.
  GIMG_LOSS_ITEM_ROLES,  ///< Thumbnail, level and alternate roles.
  GIMG_LOSS_ITEMS,       ///< Items the writer has no place for.
  GIMG_LOSS_ITEM_METADATA, ///< An item's own metadata (not the document's).
  GIMG_LOSS_BACKGROUND,  ///< The document's background color (alpha not 0).
  GIMG_LOSS_ASPECT,      ///< A pixel aspect ratio other than square.
  GIMG_LOSS_DISPOSE,     ///< An item's dispose operation.
  GIMG_LOSS_BLEND,       ///< An item's blend operation.
  /** The raster's alpha channel, when some pixel is not opaque and the
   * writer's format has no alpha (JPEG, and a BMP's BI_JPEG payload). Only
   * ever noted by a writer, which alone sees the raster it is given
   * (gimg_save_loss_note_alpha()); the metadata policy has no say, because
   * transparency is part of the picture and not of its metadata. */
  GIMG_LOSS_ALPHA,
  /** Not a loss: a thumbnail the writer had to write in another form than
   * it came in (an Exif one in TIFF TechNote 2's Compression 7, which Exif
   * does not define), reported so the change is not silent. Only ever
   * noted by a writer, with its own sentence ("Thumbnail form changed:
   * ..."), and no policy removes it. */
  GIMG_LOSS_THUMBNAIL_FORM,
  GIMG_LOSS_COUNT
} gimg_loss_kind_t;

/**
 * One save's collection of what its writer reported.  Lives on the stack of
 * gimg_doc_save(); a writer reaches it through gimg_save_loss_note().
 */
typedef struct gimg_save_loss {
  uint32_t noted;                ///< Bit per gimg_loss_kind_t.
  /** The writer's own sentence for a noted kind, or NULL for the table's. */
  const char * reason[GIMG_LOSS_COUNT];
  /** Why the writer refused the save, or NULL: see gimg_save_refuse(). */
  const char * refusal;
  /** The result that refusal returns; the sentence is reported only when the
   * save fails with it. */
  GIMG_Result refusal_result;
  struct gimg_save_loss * outer; ///< The save this one is nested inside.
} gimg_save_loss_t;

/** Open a scope for the current thread's save. */
void gimg_save_loss_begin(gimg_save_loss_t * scope);

/** Close it, restoring the enclosing scope (a BMP wrapper saves a PNG). A
 * refusal noted in it is handed to the enclosing scope when that has none of
 * its own, so a wrapper that fails because what it wraps was refused says the
 * same thing. A colour description the nested writer noted as dropped
 * (GIMG_LOSS_ICC) is handed up too: the nested save writes a copy of the
 * enclosing save's raster, so it is that save's loss. */
void gimg_save_loss_end(gimg_save_loss_t * scope);

/**
 * A writer's statement of why it refuses the save, made just before it
 * returns @p result: one GIMG_DIAG_ERROR with @p reason as its sentence goes to
 * GIMG_Save_Report.diagnostics when the save then fails with @p result
 * (gimg_doc_save() keeps room for it, so it cannot be lost). @p reason must be
 * a string literal that names what the format cannot hold and, when there is
 * one, what to do instead. The first refusal stands. A no-op outside a scope.
 */
void gimg_save_refuse(GIMG_Result result, const char * reason);

/**
 * gimg_save_refuse() with GIMG_ERR_UNSUPPORTED and the sentence for a raster
 * of ink or unnamed channels, for a writer whose format has neither: CMYK
 * (convert it, or save it as JPEG or TIFF) and GIMG_CHANNEL_UNKNOWN (TIFF
 * when it states a polarity, JPEG when it does not); and a format whose
 * channel count is not the one its model has, which gimg_raster_create()
 * refuses, so that no raster made by this library carries one. Any other model
 * is the writer's own to explain, and nothing is noted.
 */
void gimg_save_refuse_color_model(const GIMG_Pixel_Format * fmt);

/**
 * A writer's report that the document holds @p kind and it was not written.
 * Only for what the writer alone can see (the profile on a decoded raster, a
 * value past what one field of the format holds, a color the palette cannot
 * name); what the document itself shows is worked out in
 * gimg_save_loss_report().  A no-op outside a scope.  The warning is the
 * table's sentence for the writer and kind.
 */
void gimg_save_loss_note(gimg_loss_kind_t kind);

/**
 * As gimg_save_loss_note(), with the writer's own sentence, which replaces the
 * table's: @p reason must be a string literal (a diagnostic keeps the
 * pointer), begin with the kind's name as the table spells it ("Description
 * dropped: ..."), and say what in the format or the writer left it out.  The
 * policy still decides: a kind the policy asked to remove is not reported
 * whoever noted it.
 */
void gimg_save_loss_note_reason(gimg_loss_kind_t kind, const char * reason);

/**
 * A writer whose format has no alpha channel reports that @p raster, the
 * picture it is about to write, has transparency to lose: GIMG_LOSS_ALPHA is
 * noted when some pixel of an alpha-bearing raster is not fully opaque, and
 * nothing is noted when every pixel is (nothing is lost) or when the raster
 * has no alpha channel. Call it with the raster as the caller gave it, before
 * any conversion that could round an alpha of 65534/65535 to opaque.
 *
 * A pixel is opaque when its alpha sample is the largest the channel holds:
 * 255, 4095 or 65535 for 8, 12 or 16 bits (unsigned integer samples,
 * normalized or not), and the largest positive value (127, 2047, 32767) for a
 * signed one. Only those depths are judged: a wider sample, a 32-bit float
 * included, is one the JPEG writer refuses, and a refused save reports
 * nothing. Whether the color samples are straight or premultiplied does not
 * matter: the alpha sample is the same.
 * A no-op outside a scope.
 */
void gimg_save_loss_note_alpha(const GIMG_Raster * raster);

/**
 * Append one warning to @p report->diagnostics (when the caller supplied
 * one) for each kind the document holds that the named writer did not
 * write and the policy did not ask to remove: at most one for each kind,
 * GIMG_LOSS_COUNT in all, which gimg_doc_save() makes room for before the
 * writer runs, so that the appends cannot fail after the file is written.
 *
 * @param codec_name The codec's own name ("jpeg", "png", ...).
 */
void gimg_save_loss_report(const gimg_save_loss_t * scope, const GIMG_Doc * doc,
    const char * codec_name, const GIMG_Save_Options * options,
    GIMG_Save_Report * report);

/**
 * Whether the document declares a pixel aspect ratio other than square, and
 * which (@p num wide to @p den tall).  A square one is what every format
 * assumes when it says nothing, so this is the ratio a writer can lose.
 */
bool gimg_save_loss_nonsquare_aspect(
    const GIMG_Doc * doc, uint32_t * num, uint32_t * den);

/**
 * gimg_save_loss_nonsquare_aspect() for one item: the ratio that describes
 * it (gimg_item_pixel_aspect_ratio(): its own, or else the document's), for a
 * writer that states each item's (TIFF).
 */
bool gimg_save_loss_item_nonsquare_aspect(
    const GIMG_Item * item, uint32_t * num, uint32_t * den);

/** The kinds a PNG-loaded document's chunk list holds (bit per kind). */
uint32_t gimg_png_doc_loss_kinds(const GIMG_Doc * doc);

/** Whether an ICO-loaded document is a cursor file. */
int gimg_ico_doc_is_cursor(const GIMG_Doc * doc);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GIMG_SRC_META_META_LOSS_H
