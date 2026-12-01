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
 * What a writer may say about a raster's colour description: one set of
 * answers for every writer, so that no two formats disagree about what a
 * description is.
 *
 * Each writer states a description in the vocabulary its format has (an sRGB
 * flag, chromaticities, a power curve, H.273 code points, a transfer table,
 * an ICC profile) and reports what none of those can say. The questions it
 * asks are the same everywhere: does the raster state anything; is what it
 * states the whole of sRGB, which a one-word flag may claim; which H.273 code
 * points name it; and can a profile be built that says it. The last is the
 * one place this library manufactures a colour statement the source did not
 * carry, and it is checked before it is used (gimg_color_icc_synthesize()).
 */

#ifndef GHOTI_IO_GIMG_SRC_CORE_COLOR_SAVE_INTERNAL_H
#define GHOTI_IO_GIMG_SRC_CORE_COLOR_SAVE_INTERNAL_H

#include <ghoti.io/image/macros.h>

#include <ghoti.io/color/color.h>
#include <ghoti.io/image/allocator.h>
#include <ghoti.io/image/core.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Whether @p info states any part of a colour model: primaries, a white
 * point or a transfer function. Asked of the description itself, so that a
 * format or a builder that can say nothing is never taken for the raster
 * having said nothing. NULL states nothing.
 */
bool gimg_color_states_model(const GCOL_Color_Info * info);

/**
 * The gamut @p info states, white point included, in @p out: its primaries
 * and white when it states both, or its primaries and the white of the named
 * space gcol_gamut_identify() finds them to be when it states no white (a BMP
 * V4 header has nowhere to put one, and three primaries that are exactly
 * Adobe RGB's are Adobe RGB, whose white is part of its definition).
 *
 * @return false when it states no primaries, or primaries with no white that
 *   name no space: a white is then something no writer may make up.
 */
bool gimg_color_stated_gamut(const GCOL_Color_Info * info, GCOL_Gamut * out);

/**
 * Whether @p info is the whole of sRGB (IEC 61966-2-1), which is what a
 * one-word sRGB statement (PNG's sRGB chunk, BMP's LCS_sRGB) asserts: a
 * gimg_color_stated_gamut() that gcol_gamut_identify() names sRGB at
 * GCOL_GAMUT_TOLERANCE_DEFAULT, and the sRGB transfer function. A Display P3
 * or BT.2020 gamut with the sRGB curve is not sRGB, and neither is sRGB's
 * gamut with another curve.
 */
bool gimg_color_is_srgb(const GCOL_Color_Info * info);

/**
 * The ITU-T H.273 code points that state @p info: ColourPrimaries 1 (BT.709
 * and sRGB), 9 (BT.2020) or 12 (Display P3), and TransferCharacteristics 1
 * (BT.709's curve as libs/color holds code 1), 4 and 5 (gamma 2.2 and 2.8),
 * 8 (linear), 13 (sRGB), 16 (PQ) or 18 (HLG); 2 (unspecified) for a half the
 * description does not state. The mapping is the inverse of
 * gcol_cicp_to_color_info(), so that a reader of the codes gets the
 * description back.
 *
 * @return false when a half it states has no code point (another gamut, a
 *   white point without primaries, another curve), or when it states neither
 *   half.
 */
bool gimg_color_cicp_codes(
    const GCOL_Color_Info * info, uint8_t * out_primaries, uint8_t * out_transfer);

/**
 * Build an ICC profile that says what @p info says, for a three-channel
 * (RGB) frame, or answer that none can be built.
 *
 * The profile comes from gcol_icc_write() and is read back with libs/color's
 * own parser before it is used: it is used only when the primaries, the white
 * point and the transfer function it states are gimg_color_stated_gamut()'s
 * and @p info's (coordinates within GCOL_GAMUT_TOLERANCE_DEFAULT; a power
 * curve's exponent within the u8.8 precision of an ICC curve, linear and a
 * gamma of 1 being one function). gcol_icc_write() answers GCOL_OK with no bytes
 * for a model it cannot build (a gamut without tabulated colorants: Display
 * P3, BT.2020, ProPhoto as of 2026-11-30) and with an sRGB curve for one it
 * does not hold (BT.709's curve, BT.1886, PQ and HLG, measured the same day),
 * so a profile is never taken on its word.
 *
 * @param alloc The writer's allocator; the bytes are its, freed with
 *   gimg_free().
 * @param info A description stating a gamut and a transfer.
 * @param out_bytes Receives the profile, or NULL when none was built.
 * @param out_size Receives its length, or 0.
 * @return GIMG_OK whether or not one was built; GIMG_ERR_OOM when memory was
 *   refused, GIMG_ERR_INTERNAL for any other failure of libs/color.
 */
GIMG_NODISCARD GIMG_Result gimg_color_icc_synthesize(const GIMG_Allocator * alloc,
    const GCOL_Color_Info * info, void ** out_bytes, size_t * out_size);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GIMG_SRC_CORE_COLOR_SAVE_INTERNAL_H */
