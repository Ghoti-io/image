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
 * Whether a colour description can be used: one rule for the decoders, which
 * drop what a file states and no transform could use, and for
 * gimg_ops_transform_color(), which refuses the same thing from a caller as
 * GIMG_ERR_INVALID.
 *
 * Usable means libs/color can build a transform from it and the transform
 * means what the description says: a white point libs/color can adapt to the
 * D50 connection space (both coordinates finite, y above zero), three
 * primaries each finite with y above zero and not on one line, a white and
 * primaries that together have an inverse, and a transfer curve libs/color
 * evaluates as stated (a GAMMA exponent finite and above zero, PARAMETRIC
 * terms finite with an exponent above zero - libs/color reads a gamma of zero
 * as no curve at all, and a parametric exponent of zero is a constant - and
 * an exponent from 0.01 to 100, GIMG_COLOR_GAMMA_MIN to GIMG_COLOR_GAMMA_MAX). Every
 * other field holds a value it can have, whether or not the transform reads
 * it on the path it takes: no number anywhere that is not finite, each enum
 * within its values, a profile's pointer and length set together, and
 * luminances not below zero with a stated black below a stated white. The
 * same file's description is either kept whole or has the unusable part left
 * out, and a decoder reports that as a recovery, which a strict call refuses.
 *
 * A profile is usable when libs/color parses it and, for a matrix/TRC
 * profile, when the description it gives is usable by the rule above. A
 * profile libs/color parses but cannot apply (a feature it does not
 * implement, or past its own limits) is kept: that refusal belongs to the
 * transform, and is true there.
 */

#ifndef GHOTI_IO_GIMG_SRC_CORE_COLOR_DESC_INTERNAL_H
#define GHOTI_IO_GIMG_SRC_CORE_COLOR_DESC_INTERNAL_H

#include <ghoti.io/image/macros.h>

#include <ghoti.io/color/color.h>
#include <ghoti.io/image/allocator.h>
#include <ghoti.io/image/core.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * An allocator for libs/color that goes through the library's own allocation
 * path. libs/color is handed the allocator it is to use for the profile it
 * parses and the transform it builds; handing it the caller's own would let
 * those blocks bypass the memory scope of a load, a decode or a save, which
 * counts only what passes through gimg_malloc. Everything made with this
 * allocator is freed before the operation returns, so it lives on the
 * operation's stack.
 */
typedef struct {
  const GIMG_Allocator * inner;
  GIMG_Allocator self;
} gimg_gcol_allocator;

/** Point @p a at @p inner (NULL: the default allocator). */
void gimg_gcol_allocator_init(
    gimg_gcol_allocator * a, const GIMG_Allocator * inner);

/** A white point libs/color can adapt to D50: x and y finite, y above 0. */
bool gimg_color_white_usable(GCOL_Chromaticity white);

/** @p gamut's three primaries on their own (its white is not read): each
 * finite with y above 0, and not on one line. */
bool gimg_color_primaries_usable(const GCOL_Gamut * gamut);

/** @p gamut's white and primaries together: each usable, and the matrix
 * they make has an inverse (a white on a line through two primaries has
 * none). */
bool gimg_color_gamut_usable(const GCOL_Gamut * gamut);

/** @name The range of a power curve's exponent
 *
 * The decoding exponent of a GAMMA transfer, and of a PARAMETRIC curve's g
 * term, from 0.01 to 100 inclusive. libpng applies a gamma in this range and
 * no other ("gamma out of supported range"), and the range is symmetric under
 * the reciprocal, so a PNG gAMA chunk, which states the encoding exponent, is
 * held to the same values whichever way it is read: 1000 to 10000000. A file
 * or a caller stating an exponent outside it states no curve this library
 * applies.
 * @{ */
#define GIMG_COLOR_GAMMA_MIN 0.01
#define GIMG_COLOR_GAMMA_MAX 100.0
/** @} */

/** A power curve's exponent within GIMG_COLOR_GAMMA_MIN and
 * GIMG_COLOR_GAMMA_MAX, inclusive (so also finite). */
bool gimg_color_gamma_usable(double gamma);

/** @p info's transfer: a value of the enum, a GAMMA exponent and a
 * PARAMETRIC exponent each gimg_color_gamma_usable(), the PARAMETRIC terms
 * finite. UNKNOWN is usable: it states nothing. */
bool gimg_color_transfer_usable(const GCOL_Color_Info * info);

/** Whether @p info is a description at all, every field of it: each part it
 * states, on its own and white with primaries together; its transfer; every
 * number it holds finite, read or not (an unstated white, the parametric
 * terms of a GAMMA transfer); its reference, sample scale, intent and CMYK
 * polarity each a value of its enum; a profile pointer and length either both
 * set or both not; and its luminances not below 0, with a stated black below
 * a stated white. Each is judged whether or not the path a transform takes
 * reads it. The profile's bytes are not read: see
 * gimg_color_profile_check(). NULL is false. */
bool gimg_color_info_usable(const GCOL_Color_Info * info);

/**
 * Whether @p size bytes at @p bytes are a profile a transform can use.
 *
 * @param allocator What libs/color parses with, through the memory scope.
 * @param out_why Receives NULL when the profile is usable, and otherwise a
 *   string literal saying what is wrong with it and that it was left out of
 *   the image's colour description, for a decoder's recovery.
 * @return GIMG_OK with *@p out_why set; GIMG_ERR_OOM when the memory to parse
 *   it was refused (*@p out_why is then NULL and says nothing);
 *   GIMG_ERR_INTERNAL when libs/color calls its own arguments wrong.
 */
GIMG_NODISCARD GIMG_Result gimg_color_profile_check(
    const GIMG_Allocator * allocator, const void * bytes, size_t size,
    const char ** out_why);

/**
 * Whether @p info is a description a raster may hold: gimg_color_info_usable(),
 * and, when it carries profile bytes, a profile gimg_color_profile_check()
 * finds nothing wrong with. This is what gimg_raster_set_color_info() asks,
 * and so what every consumer of a raster's description may take as given.
 *
 * @return GIMG_OK with *@p out_ok set; GIMG_ERR_OOM when the memory to parse
 *   the profile was refused (*@p out_ok is then false and says nothing);
 *   GIMG_ERR_INTERNAL as gimg_color_profile_check() returns it.
 */
GIMG_NODISCARD GIMG_Result gimg_color_info_check(
    const GIMG_Allocator * allocator, const GCOL_Color_Info * info,
    bool * out_ok);

/** @name What a decoder says when it leaves a stated part out
 * @{ */
/** A white point that is not usable (gimg_color_white_usable). */
extern const char gimg_color_msg_white[];
/** Primaries that are not usable on their own. */
extern const char gimg_color_msg_primaries[];
/** A usable white and usable primaries that together have no inverse. */
extern const char gimg_color_msg_gamut[];
/** A white and primaries stated as one (PNG cHRM) that are not usable. */
extern const char gimg_color_msg_chromaticities[];
/** A gamma outside GIMG_COLOR_GAMMA_MIN to GIMG_COLOR_GAMMA_MAX. */
extern const char gimg_color_msg_gamma[];
/** @} */

/**
 * What a decoder leaving a stated colour part out recovered from, by the
 * message it says it with (one of the above, or one gimg_color_profile_check()
 * gave): GIMG_DIAG_CAUSE_UNREPRESENTABLE for an exponent outside the range
 * this library applies a curve with - a valid file states any positive gamma
 * - and GIMG_DIAG_CAUSE_DAMAGE for the rest, which describe no colour space
 * or are not a profile.
 */
GIMG_Diag_Cause gimg_color_msg_cause(const char * what);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GIMG_SRC_CORE_COLOR_DESC_INTERNAL_H
