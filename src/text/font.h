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

#include <ghoti.io/font/face.h>
#include <ghoti.io/pdf-scene/core.h>
#include <ghoti.io/pdf-scene/render.h>
#include <ghoti.io/pdf-scene/text.h>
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
  uint32_t code;  /**< The code as the string has it. */
  uint32_t cid;   /**< A composite font's: the code's CID. */
  double fit;     /**< How much wider than its own to draw the glyph. */
  bool missing;   /**< The font stood in has no glyph for the code. */
} gpdfscene_Code;

/**
 * Read the font dictionary `object`.  `*out` is a font even where nothing of
 * it can be drawn, so that text in it still takes its room; it is released
 * with gpdfscene_font_destroy().
 */
GPDFSCENE_Result gpdfscene_font_load(GPDF_Doc * doc, GSHSCENE_Store * store,
    const GPDF_Allocator * allocator, const GPDF_Object * object,
    GPDFSCENE_Find_Font find_font, void * find_font_user,
    const void * cmap_data, size_t cmap_data_size,
    const GFNT_Limits * font_limits, gpdfscene_Font ** out);

/** The name of the font that was stood in for, or NULL where none was. */
const char * gpdfscene_font_substituted(const gpdfscene_Font * font);

/** The face of the font, or NULL where it cannot be drawn. */
const GSHSCENE_Resource * gpdfscene_font_face(const gpdfscene_Font * font);

/** Whether the font writes downwards. */
bool gpdfscene_font_vertical(const gpdfscene_Font * font);

/** The face of the font's program, or NULL. */
const GFNT_Face * gpdfscene_font_program(const gpdfscene_Font * font);

/** A composite font's CMap; NULL for a simple font or one that was not
 * read. */
const struct gpdfscene_Cmap * gpdfscene_font_cmap(
    const gpdfscene_Font * font);

/** Take the code at `*at` of `bytes`, moving past it.  False where an
 * allocation failed and the glyph may not be the one to draw; the rest of
 * `out` is filled either way. */
bool gpdfscene_font_next(const gpdfscene_Font * font, const uint8_t * bytes,
    size_t length, size_t * at, gpdfscene_Code * out);

/**
 * For a Type 3 font, the map from its glyph space to text space, as a PDF
 * matrix; NULL for any other font.  Its glyphs are content streams, and
 * ::gpdfscene_Code's `glyph` is the code itself.
 */
const double * gpdfscene_font_glyph_matrix(const gpdfscene_Font * font);

/** The resources a Type 3 font gives its glyphs, or NULL. */
const GPDF_Object * gpdfscene_font_glyph_resources(
    const gpdfscene_Font * font);

/**
 * The stream that draws a Type 3 font's glyph of `code`: `*out` is NULL, and
 * `ref` untouched, where it has none.
 */
GPDFSCENE_Result gpdfscene_font_glyph_stream(GPDF_Doc * doc,
    const gpdfscene_Font * font, uint8_t code, const GPDF_Object ** out,
    GPDF_Ref * ref);

/**
 * The characters of a code, into `out`, which has room for
 * ::GPDFSCENE_MOST_CHARACTERS; `*source` receives what said so.  0 where
 * nothing does.
 */
size_t gpdfscene_font_characters(const gpdfscene_Font * font,
    const gpdfscene_Code * code, uint32_t * out,
    GPDFSCENE_Text_Source * source);

/** How far the font's glyphs reach above and below the baseline, in
 * thousandths; descent is negative. */
void gpdfscene_font_reach(
    const gpdfscene_Font * font, double * ascent, double * descent);

/** What a font's program and dictionary say of one code, for checking a file. */
typedef struct gpdfscene_Facts {
  const GPDF_Object * object; /**< The font dictionary. */
  bool type3;
  bool composite;
  bool embedded; /**< Its glyphs are drawn from a program in the file. */
  bool present;  /**< The program has the glyph the code asks for. */
  bool notdef;   /**< The code draws the glyph named `.notdef`. */
  double stated; /**< The dictionary's width, in thousandths, */
  double own;    /**< and the program's, or -1 where it has none. */
  char name[128]; /**< The glyph's name in the program, or empty. */
} gpdfscene_Facts;

/** Whether the `/CharSet` string `set`, names each led by a solidus, has
 * `name`. */
bool gpdfscene_charset_lists(
    const uint8_t * set, size_t length, const char * name);

/** Whether a Type 3 glyph's own width differs from the dictionary's by more
 * than a thousandth of a unit of text space. */
GPDFSCENE_Result gpdfscene_font_type3_widths(GPDF_Doc * doc,
    const GPDF_Allocator * allocator, const gpdfscene_Font * font,
    uint8_t code, bool * differ);

void gpdfscene_font_facts(const gpdfscene_Font * font,
    const gpdfscene_Code * code, gpdfscene_Facts * out);

/**
 * Whether the descriptor's `/CharSet` and `/CIDSet`, where it has them, list
 * every glyph the embedded program holds.
 */
GPDFSCENE_Result gpdfscene_font_subset(GPDF_Doc * doc,
    const gpdfscene_Font * font, bool * charset, bool * cidset);

void gpdfscene_font_destroy(
    const GPDF_Allocator * allocator, gpdfscene_Font * font);

#endif // GHOTI_IO_GPDFSCENE_FONT_INTERNAL_H
