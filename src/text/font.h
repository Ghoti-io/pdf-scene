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
 * A PDF's fonts: which glyph a code is, and how far it moves.
 */

#ifndef GHOTI_IO_GPDFSCENE_FONT_INTERNAL_H
#define GHOTI_IO_GPDFSCENE_FONT_INTERNAL_H

#include <ghoti.io/pdf-scene/macros.h>

#include <ghoti.io/pdf-scene/core.h>
#include <ghoti.io/pdf/doc.h>
#include <ghoti.io/shape-scene/resource.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** A font as a page's text uses it. */
typedef struct gpdfscene_Font gpdfscene_Font;

/** One code of a string: what it draws, and how it moves. */
typedef struct gpdfscene_Code {
  uint32_t glyph;
  double advance; /**< In thousandths, along the writing direction. */
  double x;       /**< Where the glyph's origin is from the position, */
  double y;       /**< in thousandths; (0, 0) for horizontal writing. */
  bool spaced;    /**< Word space applies: the single byte 32. */
} gpdfscene_Code;

/**
 * Read the font dictionary `object`.  `*out` is a font even where nothing of
 * it can be drawn, so that text in it still takes its room; it is released
 * with gpdfscene_font_destroy().
 */
GPDFSCENE_Result gpdfscene_font_load(GPDF_Doc * doc, GSHSCENE_Store * store,
    const GPDF_Allocator * allocator, const GPDF_Object * object,
    gpdfscene_Font ** out);

/** The face of the font, or NULL where it cannot be drawn. */
const GSHSCENE_Resource * gpdfscene_font_face(const gpdfscene_Font * font);

/** Whether the font writes downwards. */
bool gpdfscene_font_vertical(const gpdfscene_Font * font);

/** Take the code at `*at` of `bytes`, moving past it. */
void gpdfscene_font_next(const gpdfscene_Font * font, const uint8_t * bytes,
    size_t length, size_t * at, gpdfscene_Code * out);

void gpdfscene_font_destroy(
    const GPDF_Allocator * allocator, gpdfscene_Font * font);

#endif // GHOTI_IO_GPDFSCENE_FONT_INTERNAL_H
