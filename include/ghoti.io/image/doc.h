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
 * Document and item types for multi-image containers.
 */

#ifndef GHOTI_IO_GIMG_DOC_H
#define GHOTI_IO_GIMG_DOC_H

#include <ghoti.io/image/allocator.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/raster.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Opaque document (container with one or more items). */
typedef struct GIMG_Doc GIMG_Doc;
/** @brief Opaque image item; gimg_item_role() says which kind. */
typedef struct GIMG_Item GIMG_Item;

/**
 * @brief Frame dispose operation (APNG fcTL).
 * Values match PNG APNG fcTL dispose_op byte.
 */
typedef enum {
  GIMG_DISPOSE_NONE = 0,   ///< Do not dispose; leave frame as-is.
  GIMG_DISPOSE_BACKGROUND, ///< Clear frame area to background.
  GIMG_DISPOSE_PREVIOUS,   ///< Restore to previous frame content.
  GIMG_DISPOSE_OP_COUNT
} GIMG_Dispose_Op;

/**
 * @brief Frame blend operation (APNG fcTL).
 * Values match PNG APNG fcTL blend_op byte.
 */
typedef enum {
  GIMG_BLEND_SOURCE = 0, ///< Replace (no blend).
  GIMG_BLEND_OVER,       ///< Alpha-blend over previous frame.
  GIMG_BLEND_OP_COUNT
} GIMG_Blend_Op;

/**
 * @brief What an item is, relative to the document that holds it.
 *
 * Without this, `gimg_doc_item(doc, 1)` means three different things and
 * nothing says which: the second frame of a GIF or an APNG, the Exif IFD1
 * thumbnail of a JPEG, or another rendering of the same picture from a BMP
 * `BA` array. A caller telling them apart had to know which format it
 * loaded, which is the thing a format-independent document model exists to
 * avoid.
 *
 * The default is ::GIMG_ITEM_IMAGE, so a document built from a raster, or an
 * item a caller zero-initialized, already says the true thing.
 */
typedef enum {
  /** A picture in its own right: a lone image, or one page of several. */
  GIMG_ITEM_IMAGE = 0,
  /** A moment in an animation. gimg_item_frame_delay(), the dispose op and
   * the blend op describe how it is played. */
  GIMG_ITEM_FRAME,
  /** A small preview of another item, which gimg_item_role_subject() names. */
  GIMG_ITEM_THUMBNAIL,
  /** A reduced-resolution version of another item, which
   * gimg_item_role_subject() names. A pyramid level. */
  GIMG_ITEM_LEVEL,
  /** Another rendering of the same picture, for the caller to choose between
   * - an OS/2 `BA` array's entries, one per display device. The picture it is
   * a rendering of is gimg_item_role_subject(). */
  GIMG_ITEM_ALTERNATE,
  /** An animation's static image that is not one of its frames: what a viewer
   * that does not play the animation shows (APNG's IDAT image when no fcTL
   * precedes it). The animation it stands for is the one whose first frame
   * gimg_item_role_subject() names. A PNG save writes it as the IDAT image;
   * a TIFF save writes it as a page; the other writers leave it out and say
   * so. */
  GIMG_ITEM_STATIC_IMAGE,
  GIMG_ITEM_ROLE_COUNT
} GIMG_Item_Role;

/**
 * @brief What this item is. ::GIMG_ITEM_IMAGE when @p item is NULL.
 */
GIMG_API GIMG_Item_Role gimg_item_role(const GIMG_Item * item);

/**
 * @brief The index of the item this one is a thumbnail, level or alternate
 * rendering of, or the static image of.
 *
 * Its own index for ::GIMG_ITEM_IMAGE and ::GIMG_ITEM_FRAME, which are not
 * *of* anything, so a caller may read it without first testing the role.
 * Zero when @p item is NULL.
 */
GIMG_API size_t gimg_item_role_subject(const GIMG_Item * item);

/**
 * @brief Say what this item is.
 * @param item Item to label.
 * @param role The role.
 * @param subject The index of the item it is a thumbnail, level or alternate
 *   rendering of, or the static image of: another item of the same document. Ignored - and set to the
 *   item's own index - for ::GIMG_ITEM_IMAGE and ::GIMG_ITEM_FRAME.
 * @return GIMG_OK, or GIMG_ERR_INVALID - the item then as it was - for a NULL
 *   @p item, a @p role outside GIMG_Item_Role, or, for a thumbnail, level or
 *   alternate, a @p subject that is not the index of another item of the
 *   document (the item's own index, or one past the item count).
 *
 * A thumbnail, level, alternate or static image's subject always names another
 * item of its document. This refuses one that would not, and the two operations that
 * could otherwise leave one behind keep it so: gimg_doc_set_item_count()
 * makes an item whose subject it cuts off a ::GIMG_ITEM_IMAGE, and
 * gimg_item_copy() makes its destination one when the source's subject names
 * nothing in the destination's document.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_set_role(
    GIMG_Item * item, GIMG_Item_Role role, size_t subject);

/**
 * @brief Number of items in the document (always >= 1); 0 for a NULL @p doc.
 */
GIMG_API size_t gimg_doc_item_count(const GIMG_Doc * doc);

/**
 * @brief Get item by index (0 = primary).
 * @param doc Document.
 * @param index Zero-based index.
 * @return Item pointer, or NULL for a NULL @p doc or an index out of range.
 */
GIMG_API GIMG_Item * gimg_doc_item(const GIMG_Doc * doc, size_t index);

/**
 * @brief Set number of items (reallocates item array; new items get default
 * animation fields). Existing items keep their data up to the new count.
 *
 * An item this adds holds nothing: no raster, and, in a loaded document,
 * nothing the codec that loaded it can decode, so gimg_item_decode() refuses
 * it with GIMG_ERR_INVALID until a raster is attached. That holds for an
 * index that held a loaded item before the document was shrunk below it, too:
 * shrinking discards the items cut off, coded data included.
 *
 * An item that stays and was a thumbnail, level or alternate of an item cut
 * off is of nothing, so shrinking makes it a ::GIMG_ITEM_IMAGE, its subject
 * its own index (see gimg_item_set_role()); its raster and other fields stay.
 * @param doc Document.
 * @param count New item count (must be >= 1).
 * @return GIMG_OK, GIMG_ERR_OOM or GIMG_ERR_LIMIT (the document as it was),
 *   or GIMG_ERR_INVALID for a NULL @p doc or a @p count of 0.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_set_item_count(GIMG_Doc * doc, size_t count);

/**
 * @brief Get how many times the animation asks to be played.
 *
 * The animated formats this library reads carry such a count - GIF in a
 * NETSCAPE2.0 Application Extension, APNG in acTL's `num_plays`, WebP in the
 * ANIM chunk - and in each a count of zero means "repeat forever".  A file may
 * also carry no count at all, which is not the same instruction: it is the
 * absence of one, and what to do about it is the player's policy rather than
 * the file's.  A GIF with no NETSCAPE2.0 block is shown once by every browser;
 * that convention is not applied here, because a library that guesses leaves
 * the caller unable to tell a guess from a reading.
 *
 * @param doc Document.
 * @param out_count On output, the count; 0 means forever.  Untouched when the
 *        document declares no count, so initialize it if the return value is
 *        not checked.
 * @return 1 when the document declares a loop count, 0 when it does not or
 *         when @p doc is NULL.
 */
GIMG_API int gimg_doc_loop_count(const GIMG_Doc * doc, uint32_t * out_count);

/**
 * @brief Say how many times the animation should be played.
 *
 * A GIF written for this document carries the count in its NETSCAPE2.0 block
 * and an APNG in acTL's `num_plays`, whatever format it arrived as. GIF's
 * field is two bytes wide where APNG's is four, so a count above 65535 is
 * written as 65535 rather than truncated - truncation would land on 0, the one
 * value that means something else entirely. APNG's field is a PNG integer, so a count above
 * 2147483647 is written to one as 2147483647.
 *
 * ::GIMG_Save_Options::gif_loop_count overrides this when it is non-zero. Its
 * zero already means "repeat forever" and so cannot also mean "not set", which
 * is why the option is an override rather than the source: a caller who wants
 * "for ever" on a document that says otherwise says so here, with a count of 0.
 *
 * @param doc Document.
 * @param count Times to play; 0 means forever. Every value is one.
 * @return GIMG_OK, or GIMG_ERR_INVALID for a NULL @p doc.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_set_loop_count(
    GIMG_Doc * doc, uint32_t count);

/**
 * @brief Remove a loop count, so the document declares none.
 *
 * This is the only way to express "say nothing", which is a different output
 * from any count: a GIF written for a document with no loop count carries no
 * NETSCAPE2.0 block at all, and browsers play such a file once.
 *
 * **APNG cannot say it.** acTL is what makes a PNG an APNG and it always
 * carries a `num_plays`, so a document declaring no count is written there as
 * 0 - the format's own word for "repeat forever" and what every encoder writes
 * with nothing to say. A GIF with no NETSCAPE2.0 block converted to APNG
 * therefore gains an instruction it did not have; that is a limit of the
 * destination, not a choice made here.
 *
 * @param doc Document.
 * @return GIMG_OK (a document that declares none is left so), or
 *   GIMG_ERR_INVALID for a NULL @p doc.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_clear_loop_count(GIMG_Doc * doc);

/**
 * @brief Get the colour the file says to put behind the image.
 *
 * GIF names it as an index into the Global Color Table (89a 18), PNG as
 * bKGD (11.3.4.1), and WebP as the ANIM chunk's background colour; all are
 * reported here as RGBA, because by the time a caller has a decoded raster
 * the palette an index referred to is gone. JPEG and BMP have no such field,
 * so a document from one of those never declares a background.
 *
 * **The alpha is part of the answer.** A GIF has no way to leave the field
 * out - a file with a Global Color Table always names one of its entries - so
 * an encoder says "nothing is behind this" by naming an entry its first frame
 * marks transparent. That arrives here as the entry's colour at alpha 0,
 * which composites to the no-op the file asked for while still saying which
 * entry was named. PNG has no such convention and always reports alpha 255.
 *
 * **This library does not paint it.** A GIF decodes onto a transparent canvas
 * unless ::GIMG_GIF_BACKGROUND_PAINT is asked for, because that is what every
 * viewer real files were authored against does - see the GIF page's
 * deviations. A PNG's bKGD is never painted by anyone but ImageMagick, and the
 * spec itself says viewers need not use it. The colour is reported so that a
 * caller who wants to honour it can, not because anything here has.
 *
 * @param doc Document.
 * @param out_rgba Receives four bytes, red first.  Untouched when the document
 *        declares no background colour.
 * @return 1 when the document declares one, 0 when it does not or when @p doc
 *         is NULL.
 */
GIMG_API int gimg_doc_background_color(
    const GIMG_Doc * doc, uint8_t * out_rgba);

/**
 * @brief Say what colour belongs behind the image (four bytes, red first).
 *
 * What a save can do with it depends on what the format can hold. GIF puts it
 * in the Global Color Table and points the Background Color Index at it,
 * adding an entry when the table does not already have that colour. PNG writes
 * a bKGD, which for a palette image is an index and so can only state a colour
 * the palette holds, and for a grayscale image is one gray level and so can
 * only state a gray. Where a format cannot state the colour asked for, nothing
 * is written rather than the nearest thing it could say. JPEG and BMP have
 * nowhere to put one at all.
 *
 * An alpha of 0 is the same statement as declaring none, and GIF writes it as
 * such.
 * @return GIMG_OK, or GIMG_ERR_INVALID - the document then as it was - for a
 *   NULL @p doc or @p rgba.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_set_background_color(
    GIMG_Doc * doc, const uint8_t * rgba);

/**
 * @brief Remove a background colour, so the document declares none.
 *
 * This is the only way to express "say nothing", which is a different output
 * from any colour: a PNG written for such a document carries no bKGD at all,
 * and a GIF names the entry its first frame marks transparent, which is the
 * nearest thing 89a 18 has to leaving the field out.
 * @return GIMG_OK, or GIMG_ERR_INVALID for a NULL @p doc.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_clear_background_color(
    GIMG_Doc * doc);

/**
 * @brief Get the shape of a pixel, as a ratio of width to height.
 *
 * Not a physical size: this is the answer to "is a pixel square", which GIF
 * states in the Pixel Aspect Ratio byte (89a 18) and PNG in pHYs when its unit
 * specifier says "aspect ratio only". A file that states a physical density
 * instead reports that through `gimg_meta_common_dpi()`, and a file may state
 * either, both or neither.
 *
 * A ratio of 1/1 is a square pixel and is a real answer, distinct from the
 * file having said nothing - which is why this reports whether it was stated
 * rather than defaulting to 1.
 *
 * This is the document's ratio, which is its first item's and every later
 * item's that does not state its own (see gimg_item_pixel_aspect_ratio()).
 *
 * Width over height means a pixel twice as wide as it is tall is 2/1. GIF's
 * byte states that quotient directly ((N + 15) / 64). PNG pHYs (unit 0),
 * JFIF (units 0) and TIFF (ResolutionUnit 1) state pixels per unit along X
 * and along Y instead, so a pixel is 1/X wide and 1/Y tall and the ratio is
 * Y over X: that 2/1 pixel is X 1, Y 2 in all three, and is read back from
 * them the same way.
 *
 * @param doc Document.
 * @param out_num Receives the width term; untouched when none is declared.
 * @param out_den Receives the height term; untouched when none is declared.
 * @return 1 when the document declares a ratio, 0 when it does not or when
 *         @p doc is NULL.
 */
GIMG_API int gimg_doc_pixel_aspect_ratio(
    const GIMG_Doc * doc, uint32_t * out_num, uint32_t * out_den);

/**
 * @brief Say what shape a pixel is: @p num wide to @p den tall.
 * @return GIMG_OK, or GIMG_ERR_INVALID - the document then keeps what it
 *   declared - for a NULL @p doc or a zero in either term, which is not a
 *   ratio (gimg_doc_clear_pixel_aspect_ratio() says "none").
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_set_pixel_aspect_ratio(
    GIMG_Doc * doc, uint32_t num, uint32_t den);

/**
 * @brief Remove a pixel aspect ratio, so the document declares none.
 * @return GIMG_OK, or GIMG_ERR_INVALID for a NULL @p doc.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_clear_pixel_aspect_ratio(
    GIMG_Doc * doc);

//
// Per-item pixel aspect ratio.
//
// The document's ratio is its first item's, and every later item shares it
// unless it states one of its own - a ratio, or "none", which is a statement
// too: a page with no ratio in a file whose first page has one. GIF, PNG
// (APNG included) and JPEG state one ratio for the whole file, so what they
// load is the document's; a TIFF states one in each directory, and a page
// whose ratio is not the first page's is loaded with a ratio of its own. The
// TIFF writer writes each page's; every other writer states the document's,
// and a save through one reports an item's own ratio that differs from it as
// a dropped pixel aspect ratio.
//

/**
 * @brief The pixel aspect ratio that describes @p item: its own when it
 * states one, otherwise the document's (for the first item always the
 * document's), as gimg_doc_pixel_aspect_ratio() reports it.
 * @return 1 when there is a ratio, 0 when there is none (the item's own
 *   statement is "none", or it shares a document that declares none) or
 *   @p item is NULL; the outputs are untouched then.
 */
GIMG_API int gimg_item_pixel_aspect_ratio(
    const GIMG_Item * item, uint32_t * out_num, uint32_t * out_den);

/**
 * @brief Whether @p item states a pixel aspect ratio of its own rather than
 * sharing the document's: 1 or 0. Always 0 for the first item, whose ratio is
 * the document's, and for NULL.
 */
GIMG_API int gimg_item_has_own_pixel_aspect_ratio(const GIMG_Item * item);

/**
 * @brief Give @p item a pixel aspect ratio of its own: @p num wide to @p den
 * tall. For the first item this is gimg_doc_set_pixel_aspect_ratio(), which
 * every item that shares the document's ratio then reports too.
 * @return GIMG_OK, or GIMG_ERR_INVALID - the item then keeps what it stated -
 *   for a NULL @p item or a zero in either term.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_set_pixel_aspect_ratio(
    GIMG_Item * item, uint32_t num, uint32_t den);

/**
 * @brief Say that @p item has no pixel aspect ratio, whatever the
 * document's is: its own statement, "none". For the first item this is
 * gimg_doc_clear_pixel_aspect_ratio().
 * @return GIMG_OK, or GIMG_ERR_INVALID for a NULL @p item.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_clear_pixel_aspect_ratio(
    GIMG_Item * item);

/**
 * @brief Drop @p item's own pixel aspect ratio, so that it shares the
 * document's again.
 * @return GIMG_OK - with nothing to do for an item that already shares it and
 *   for the first item, whose ratio is the document's - or GIMG_ERR_INVALID
 *   for a NULL @p item.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_share_doc_pixel_aspect_ratio(
    GIMG_Item * item);

/**
 * @brief Get frame delay numerator and denominator (e.g. fcTL delay_num/den).
 * @param item Item.
 * @param out_num Receives the delay numerator.
 * @param out_den Receives the delay denominator.
 * @return GIMG_OK, or GIMG_ERR_INVALID - nothing then written - for a NULL
 *   @p item, @p out_num or @p out_den.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_frame_delay(
    const GIMG_Item * item, uint16_t * out_num, uint16_t * out_den);

/**
 * @brief Set frame delay (e.g. for APNG fcTL).
 * @param item Item.
 * @param num Delay numerator.
 * @param den Delay denominator (0 interpreted as 100 per APNG spec when used).
 *   Every pair of values is one.
 * @return GIMG_OK, or GIMG_ERR_INVALID for a NULL @p item.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_set_frame_delay(
    GIMG_Item * item, uint16_t num, uint16_t den);

/**
 * @brief Cursor hotspot for a CUR entry (pixels from the top-left of the image).
 *
 * ICO entries leave both coordinates at zero. A non-zero hotspot on save makes
 * the written file a CUR (`type = 2`) rather than an ICO.
 * @return GIMG_OK, or GIMG_ERR_INVALID - nothing then written - for a NULL
 *   @p item, @p out_x or @p out_y.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_hotspot(
    const GIMG_Item * item, uint16_t * out_x, uint16_t * out_y);

/**
 * @brief Set the cursor hotspot. Every pair of values is one: the writer
 * stores them as given (a hotspot outside the picture is the file's to state).
 * @return GIMG_OK, or GIMG_ERR_INVALID for a NULL @p item.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_set_hotspot(
    GIMG_Item * item, uint16_t x, uint16_t y);

/**
 * @brief Get frame dispose operation (APNG fcTL); GIMG_DISPOSE_NONE for a NULL
 * @p item.
 */
GIMG_API GIMG_Dispose_Op gimg_item_dispose_op(const GIMG_Item * item);

/**
 * @brief Set frame dispose operation.
 * @param item Item.
 * @param op Dispose op (GIMG_DISPOSE_NONE, GIMG_DISPOSE_BACKGROUND,
 * GIMG_DISPOSE_PREVIOUS).
 * @return GIMG_OK, or GIMG_ERR_INVALID - the item then keeps the op it had -
 *   for a NULL @p item or an @p op outside GIMG_Dispose_Op.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_set_dispose_op(
    GIMG_Item * item, GIMG_Dispose_Op op);

/**
 * @brief Get frame blend operation (APNG fcTL); GIMG_BLEND_SOURCE for a NULL
 * @p item.
 */
GIMG_API GIMG_Blend_Op gimg_item_blend_op(const GIMG_Item * item);

/**
 * @brief Set frame blend operation.
 * @param item Item.
 * @param op Blend op (GIMG_BLEND_SOURCE or GIMG_BLEND_OVER).
 * @return GIMG_OK, or GIMG_ERR_INVALID - the item then keeps the op it had -
 *   for a NULL @p item or an @p op outside GIMG_Blend_Op.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_set_blend_op(
    GIMG_Item * item, GIMG_Blend_Op op);

/**
 * @brief Get attached raster (for programmatically created documents).
 * @param item Item.
 * @return Attached raster, or NULL for none or a NULL @p item. Caller does not
 * take ownership.
 */
GIMG_API GIMG_Raster * gimg_item_raster(const GIMG_Item * item);

/**
 * @brief Attach a raster to an item (e.g. for saving a synthetic document).
 * The item takes ownership of the raster; any previously attached raster is
 * destroyed.
 * @param item Item.
 * @param raster Raster to attach, or NULL to clear. Once attached it is the
 *   item's: gimg_raster_destroy() of it does nothing (the item frees it), and
 *   attaching it to another item is refused.
 * A loaded JPEG's thumbnail item given another raster (or none) is written
 * from it by a JPEG save rather than as the bytes its segment held (see the
 * JPEG format page, "Saving thumbnails").
 * @return GIMG_OK (attaching the raster the item already holds changes
 *   nothing), or GIMG_ERR_INVALID - the item then as it was and @p raster
 *   still its owner's - for a NULL @p item or a @p raster another item holds.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_set_raster(
    GIMG_Item * item, GIMG_Raster * raster);

/**
 * @brief Create a minimal document with one item (uses default allocator).
 * @return GIMG_OK, GIMG_ERR_OOM, or GIMG_ERR_INVALID for a NULL @p out_doc.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_create(GIMG_Doc ** out_doc);

/**
 * @brief Create a minimal document with one item using a specific allocator.
 * @param allocator Allocator for doc and items (NULL = default).
 * @return As gimg_doc_create().
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_create_with_allocator(
    const GIMG_Allocator * allocator, GIMG_Doc ** out_doc);

/**
 * @brief Destroy document and its items.
 * @param doc Document to destroy (no-op if NULL).
 */
GIMG_API void gimg_doc_destroy(GIMG_Doc * doc);

/**
 * @brief Get raw metadata (eXIf, etc.). Returns NULL if not set, or for a NULL
 * @p doc.
 */
GIMG_API GIMG_Meta_Raw * gimg_doc_meta_raw(const GIMG_Doc * doc);

/**
 * @brief Ensure document has a raw metadata container; create if missing.
 * @param doc Document.
 * @param out_raw On success, set to the document's meta_raw (caller may attach
 * blocks).
 * @return GIMG_OK, GIMG_ERR_OOM, or GIMG_ERR_INVALID for a NULL @p doc or
 *   @p out_raw.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_ensure_meta_raw(
    GIMG_Doc * doc, GIMG_Meta_Raw ** out_raw);

/**
 * @brief Get normalized common metadata (orientation, DPI). Returns NULL if not
 * set, or for a NULL @p doc.
 */
GIMG_API GIMG_Meta_Common * gimg_doc_meta_common(const GIMG_Doc * doc);

/**
 * @brief Ensure document has common metadata; create if missing.
 * @param doc Document.
 * @param out_meta On success, set to the document's meta_common.
 * @return GIMG_OK, GIMG_ERR_OOM, or GIMG_ERR_INVALID for a NULL @p doc or
 *   @p out_meta.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_ensure_meta_common(
    GIMG_Doc * doc, GIMG_Meta_Common ** out_meta);

//
// Per-item metadata.
//
// **The document's metadata is its first item's.** Every later item either
// shares it - the default, and what every item of every document did before
// items could have their own - or has metadata of its own, which replaces the
// document's for that item: its own common fields and its own raw blocks,
// together. An item's own metadata is the whole statement for it, so an own
// container with no XMP says the item has none, whatever the document has.
//
// What has a use for it today is a multi-page TIFF, whose pages each carry
// their own tags: a page whose kept tags are not the first page's comes back
// with metadata of its own, and the TIFF writer writes each page's. Every other
// writer writes the document's metadata only, so a save through one of them
// reports an item's own metadata as dropped (see the save report's
// "Item metadata" row).
//

/**
 * @brief The raw metadata that describes @p item: its own when it has some,
 * otherwise the document's (for the first item always the document's). NULL
 * when there is none, or @p item is NULL. The caller does not own it.
 */
GIMG_API GIMG_Meta_Raw * gimg_item_meta_raw(const GIMG_Item * item);

/**
 * @brief The common metadata that describes @p item, chosen as
 * gimg_item_meta_raw() chooses: its own, or else the document's.
 */
GIMG_API GIMG_Meta_Common * gimg_item_meta_common(const GIMG_Item * item);

/**
 * @brief Whether @p item has metadata of its own rather than sharing the
 * document's: 1 or 0. Always 0 for the first item, whose metadata is the
 * document's, and for NULL.
 */
GIMG_API int gimg_item_has_own_meta(const GIMG_Item * item);

/**
 * @brief Give @p item metadata of its own, so that a change made to it from
 * now on is the item's alone.
 *
 * An item that shares the document's metadata is given a copy of it - the
 * document's common fields and every raw block - so that what it carries does
 * not change until the caller changes it; one that already has its own keeps
 * it. Either way both containers exist afterwards. For the first item, whose
 * metadata is the document's, this is gimg_doc_ensure_meta_common() and
 * gimg_doc_ensure_meta_raw(): what is set there is set for every item that
 * shares it.
 *
 * gimg_meta_raw_remove() takes a block away from the copy, and
 * gimg_meta_raw_attach() adds one.
 *
 * @param out_raw Receives the item's raw metadata; may be NULL.
 * @param out_common Receives its common metadata; may be NULL.
 * @return GIMG_OK; GIMG_ERR_OOM, leaving the item as it was;
 *   GIMG_ERR_INVALID for a NULL @p item.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_ensure_own_meta(GIMG_Item * item,
    GIMG_Meta_Raw ** out_raw, GIMG_Meta_Common ** out_common);

/**
 * @brief Drop @p item's own metadata, so that it shares the document's again.
 * @return GIMG_OK - with nothing to do for an item that already shares it and
 *   for the first item, whose metadata is the document's - or
 *   GIMG_ERR_INVALID for a NULL @p item.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_share_doc_meta(GIMG_Item * item);

/**
 * @brief Copy document: same item count, per-item frame delay/dispose/blend and
 * attached rasters (each raster is copied via gimg_raster_copy). Doc-level
 * meta_common and meta_raw are deep-copied if present, and so is each item's
 * own metadata: an item that shares the document's shares the copy's. loaded_by_codec and
 * codec_private are not copied (the copy is a synthetic document): an item
 * the copy holds no raster for has nothing to decode, and gimg_item_decode()
 * refuses it with GIMG_ERR_INVALID. Caller owns the returned document.
 * @return GIMG_OK, GIMG_ERR_OOM, GIMG_ERR_UNSUPPORTED for a raster
 *   gimg_raster_copy() cannot copy, or GIMG_ERR_INVALID for a NULL @p src or
 *   @p out_doc. @p out_doc is NULL on every failure, and nothing is left
 *   allocated.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_copy(const GIMG_Doc * src, GIMG_Doc ** out_doc);
/**
 * @brief Copy document with a specific allocator (NULL = default); results as
 * gimg_doc_copy().
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_copy_with_allocator(
    const GIMG_Allocator * allocator, const GIMG_Doc * src, GIMG_Doc ** out_doc);

/**
 * @brief As gimg_doc_copy(), held to @p limits.
 *
 * max_memory is the most the whole copy may hold live: the document, every
 * copied raster, and the copied metadata, counted together. max_decoded_pixels
 * is the most pixels any one copied raster may have. Past either the call is
 * GIMG_ERR_LIMIT, @a out_doc is NULL and nothing is left allocated. See
 * gimg_raster_create_with_limits() for how the fields read.
 * @param limits NULL for none, which is gimg_doc_copy().
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_copy_with_limits(const GIMG_Limits * limits,
    const GIMG_Doc * src, GIMG_Doc ** out_doc);

/** @brief As gimg_doc_copy_with_limits(), with a specific allocator (NULL = default). */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_copy_with_allocator_and_limits(
    const GIMG_Allocator * allocator, const GIMG_Limits * limits,
    const GIMG_Doc * src, GIMG_Doc ** out_doc);

/**
 * @brief Create a one-item document with a copy of the given raster attached to
 * item 0. Caller keeps ownership of the original raster. Use with
 * gimg_doc_save to "save this one raster".
 * @return GIMG_OK, GIMG_ERR_OOM, GIMG_ERR_UNSUPPORTED for a raster
 *   gimg_raster_copy() cannot copy, or GIMG_ERR_INVALID for a NULL @p raster
 *   or @p out_doc. @p out_doc is NULL on every failure.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_from_raster(const GIMG_Raster * raster,
    GIMG_Doc ** out_doc);
/**
 * @brief Same as gimg_doc_from_raster with a specific allocator (NULL =
 * default), and the same results.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_from_raster_with_allocator(
    const GIMG_Allocator * allocator, const GIMG_Raster * raster,
    GIMG_Doc ** out_doc);

/**
 * @brief As gimg_doc_from_raster(), held to @p limits: the document and the
 * copy of the raster together may not hold more than max_memory live, and the
 * raster may not have more than max_decoded_pixels pixels. GIMG_ERR_LIMIT,
 * with @a out_doc NULL, when it would.
 * @param limits NULL for none, which is gimg_doc_from_raster().
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_from_raster_with_limits(
    const GIMG_Limits * limits, const GIMG_Raster * raster,
    GIMG_Doc ** out_doc);

/** @brief As gimg_doc_from_raster_with_limits(), with a specific allocator (NULL = default). */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_doc_from_raster_with_allocator_and_limits(
    const GIMG_Allocator * allocator, const GIMG_Limits * limits,
    const GIMG_Raster * raster, GIMG_Doc ** out_doc);

/**
 * @brief Copy one item into another: frame delay, dispose_op, blend_op, role,
 * hotspot and attached raster (via gimg_raster_copy). Source and destination
 * may be in the same or different documents. Any existing raster on
 * @a dst_item is destroyed and replaced.
 *
 * A thumbnail, level or alternate keeps its subject as the index it is, which
 * in the destination's document names the item at that index. A subject that
 * names nothing there - the destination itself, or an index at or past its
 * document's item count - is not carried: the destination is a
 * ::GIMG_ITEM_IMAGE, its subject its own index (see gimg_item_set_role()).
 *
 * The metadata goes as the item holds it: a source with metadata of its own
 * gives the destination a copy of it, and a source that shares its document's
 * leaves the destination sharing its own document's. The first item's
 * metadata is its document's, so a first item as the destination keeps its
 * document's metadata whatever the source holds (gimg_doc_copy() is what
 * carries a document's), and a first item as the source has none of its own
 * to give.
 * @return GIMG_OK; GIMG_ERR_OOM or GIMG_ERR_UNSUPPORTED (a raster
 *   gimg_raster_copy() cannot copy), @a dst_item then as it was; or
 *   GIMG_ERR_INVALID, with nothing changed, for a NULL @p src_item or
 *   @p dst_item.
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_copy(const GIMG_Item * src_item,
    GIMG_Item * dst_item);

/**
 * @brief As gimg_item_copy(), with the raster copy held to @p limits (see
 * gimg_doc_copy_with_limits()). GIMG_ERR_LIMIT leaves the raster on
 * @a dst_item as it was.
 * @param limits NULL for none, which is gimg_item_copy().
 */
GIMG_API GIMG_NODISCARD GIMG_Result gimg_item_copy_with_limits(const GIMG_Item * src_item,
    GIMG_Item * dst_item, const GIMG_Limits * limits);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GIMG_DOC_H
