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
 * A PDF's simple fonts: which glyph a code is, and how far it moves.
 */

#ifndef GHOTI_IO_GPDFSCENE_FONT_INTERNAL_H
#define GHOTI_IO_GPDFSCENE_FONT_INTERNAL_H

#include <ghoti.io/pdf-scene/macros.h>

#include <ghoti.io/pdf-scene/core.h>
#include <ghoti.io/pdf/doc.h>
#include <ghoti.io/shape-scene/resource.h>

#include <stdbool.h>
#include <stdint.h>

/** A font as a page's text uses it. */
typedef struct gpdfscene_Font {
  /** The face its glyphs are drawn from, or NULL where it cannot be drawn. */
  const GSHSCENE_Resource * face;
  uint32_t glyph[256]; ///< The glyph of each code.
  double width[256];   ///< How far each code moves, in thousandths of a unit.
} gpdfscene_Font;

/**
 * Read the font dictionary `object`.  `*out` is a font even where nothing of
 * it can be drawn, so that text in it still takes its room; it is released
 * with gpdfscene_font_destroy().
 */
GPDFSCENE_Result gpdfscene_font_load(GPDF_Doc * doc, GSHSCENE_Store * store,
    const GPDF_Allocator * allocator, const GPDF_Object * object,
    gpdfscene_Font ** out);

void gpdfscene_font_destroy(
    const GPDF_Allocator * allocator, gpdfscene_Font * font);

#endif // GHOTI_IO_GPDFSCENE_FONT_INTERNAL_H
