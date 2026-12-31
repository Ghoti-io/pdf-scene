/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io PDF Scene.
 *
 * Ghoti.io PDF Scene is free software: you can redistribute it and/or modify it under
 * the terms of the GNU Lesser General Public License version 3 as published by
 * the Free Software Foundation.
 *
 * Ghoti.io PDF Scene is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 * FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public License for more
 * details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 * The color spaces of a page, converted to sRGB.
 */

#ifndef GHOTI_IO_GPDFSCENE_COLOR_INTERNAL_H
#define GHOTI_IO_GPDFSCENE_COLOR_INTERNAL_H

#include <ghoti.io/pdf-scene/macros.h>

#include <ghoti.io/pdf-scene/render.h>
#include <ghoti.io/pdf/doc.h>

#include <stdbool.h>
#include <stddef.h>

/** The most components a color has. */
#define GPDFSCENE_MOST_COMPONENTS 32

/** A color space: one of the three device ones, or one read from the file. */
typedef struct gpdfscene_Space gpdfscene_Space;

/** The spaces read for one page. */
typedef struct gpdfscene_Colors gpdfscene_Colors;

/** What converting a color came to. */
typedef enum {
  GPDFSCENE_PAINT_COLOR,   ///< An sRGB color.
  GPDFSCENE_PAINT_NOTHING, ///< The `None` colorant, which marks nothing.
  GPDFSCENE_PAINT_UNKNOWN  ///< It cannot be told.
} gpdfscene_Paint_Kind;

/** What a conversion used that a report says. */
typedef struct gpdfscene_Color_Use {
  unsigned cmyk;    ///< Bits of GPDFSCENE_CMYK_*.
  bool profile_bad; ///< A profile could not be used and was stood in for.
} gpdfscene_Color_Use;

GPDFSCENE_Result gpdfscene_colors_create(GPDF_Doc * doc,
    const GPDF_Allocator * allocator, const void * cmyk_profile,
    size_t cmyk_profile_size, gpdfscene_Colors ** out);

void gpdfscene_colors_destroy(gpdfscene_Colors * colors);

/** DeviceGray, DeviceRGB or DeviceCMYK, for 1, 3 or 4 components. */
const gpdfscene_Space * gpdfscene_device_space(size_t components);

/** The space `object` states, a name or an array, with names looked up in
 * `resources`.  `*out` is NULL for one that is not drawn: a pattern, or one
 * that cannot be read. */
GPDFSCENE_Result gpdfscene_colors_space(gpdfscene_Colors * colors,
    const GPDF_Object * object, const GPDF_Object * resources,
    const gpdfscene_Space ** out);

size_t gpdfscene_space_components(const gpdfscene_Space * space);

/** What a sample of an image of `bits` bits runs from and to where the image
 * states no `Decode` (table 90). */
bool gpdfscene_space_indexed(const gpdfscene_Space * space);
void gpdfscene_space_decode(const gpdfscene_Space * space, size_t component,
    unsigned bits, double * low, double * high);

/** The color a space starts with (ISO 32000-1 8.6.8). */
void gpdfscene_space_initial(const gpdfscene_Space * space, double * values);

/** Bring components within the space's ranges. */
void gpdfscene_space_clamp(const gpdfscene_Space * space, double * values);

/** The color in sRGB.  `resources` gives the default spaces of the content
 * painting it, and `intent` is a GCOL_Rendering_Intent. */
GPDFSCENE_Result gpdfscene_colors_convert(gpdfscene_Colors * colors,
    const gpdfscene_Space * space, const GPDF_Object * resources,
    const double * values, int intent, double * rgb,
    gpdfscene_Paint_Kind * kind, gpdfscene_Color_Use * use);

/** A space over an ICC profile's bytes, the caller's to release; NULL for
 * one that cannot be used with `components` components. */
GPDFSCENE_Result gpdfscene_colors_profile(gpdfscene_Colors * colors,
    const void * bytes, size_t length, size_t components,
    gpdfscene_Space ** out);

/** A Lab space with a D50 white, the caller's to release.  `range` holds the
 * least and most of L*, a* and b*. */
GPDFSCENE_Result gpdfscene_colors_lab(gpdfscene_Colors * colors,
    const double * range, gpdfscene_Space ** out);

void gpdfscene_colors_release(
    gpdfscene_Colors * colors, gpdfscene_Space * space);

#endif // GHOTI_IO_GPDFSCENE_COLOR_INTERNAL_H
