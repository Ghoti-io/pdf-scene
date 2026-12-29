/* SPDX-License-Identifier: LGPL-3.0-only */
/*
 * Ghoti.io pdf-scene
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This library is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3.
 *
 * This library is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public License
 * for more details.
 */

/**
 * @file
 * The text of a page: every glyph in the order it is drawn, the characters it
 * stands for, and where it is.
 *
 * The glyphs are found by the interpreter that draws the page, so extraction
 * and drawing cannot disagree about where one is.
 */

#ifndef GHOTI_IO_GPDFSCENE_TEXT_H
#define GHOTI_IO_GPDFSCENE_TEXT_H

#include <ghoti.io/pdf-scene/macros.h>

#include <ghoti.io/pdf-scene/core.h>
#include <ghoti.io/pdf-scene/render.h>
#include <ghoti.io/pdf/doc.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Where a glyph's characters came from, the most trusted first. */
typedef enum {
  GPDFSCENE_TEXT_UNKNOWN = 0, ///< Nothing says: the character is U+FFFD.
  GPDFSCENE_TEXT_ACTUAL_TEXT, ///< The `/ActualText` of a marked sequence.
  GPDFSCENE_TEXT_TO_UNICODE,  ///< The font's `/ToUnicode` map.
  GPDFSCENE_TEXT_GLYPH_NAME,  ///< The name of the code's glyph.
} GPDFSCENE_Text_Source;

/** One glyph of a page. */
typedef struct GPDFSCENE_Text_Glyph {
  /** The corners of its box in page space (y down, in points): the start of
   * the baseline's bottom and top, then the end's top and bottom. */
  double quad[8];
  double size;    ///< The font size in force, before any matrix.
  uint32_t code;  ///< As the string has it.
  int32_t mcid;   ///< Of the marked content it is in, or -1.
  size_t first;   ///< Its characters begin here in the page's,
  size_t count;   ///< and are this many: 0 where another glyph holds them.
  GPDFSCENE_Text_Source source;
  unsigned mode;  ///< The text rendering mode, 0 to 7.
  bool hidden;    ///< In optional content that is off.
} GPDFSCENE_Text_Glyph;

/** A page's text. */
typedef struct GPDFSCENE_Text GPDFSCENE_Text;

/** The most glyphs a page's text is read with. */
#define GPDFSCENE_MOST_TEXT_GLYPHS ((size_t)1 << 20)

/**
 * Read the text of a page.
 *
 * Text in forms is included where it is drawn, and that of annotations'
 * appearances where `options` asks for annotations.  Text of patterns, soft
 * masks and Type 3 glyph descriptions is not.
 *
 * @param doc The document.
 * @param page The page, from 0.
 * @param options As for drawing.  May be NULL.
 * @param out Receives the text, released with gpdfscene_text_free().
 */
GPDFSCENE_API GPDFSCENE_Result gpdfscene_extract_text(GPDF_Doc * doc,
    size_t page, const GPDFSCENE_Render_Options * options,
    GPDFSCENE_Text ** out);

/** The glyphs, in the order they are drawn. */
GPDFSCENE_API const GPDFSCENE_Text_Glyph * gpdfscene_text_glyphs(
    const GPDFSCENE_Text * text, size_t * count);

/** The characters the glyphs index, as Unicode scalar values. */
GPDFSCENE_API const uint32_t * gpdfscene_text_characters(
    const GPDFSCENE_Text * text, size_t * count);

/** How glyphs are taken to make words, lines and blocks.  Every length is a
 * share of the height of the glyphs concerned; 0 takes the default. */
typedef struct GPDFSCENE_Layout_Options {
  double word_gap;   ///< The least space between two words: 0.2.
  double column_gap; ///< The least space that splits a line in two: 1.5.
  double block_gap;  ///< The least space between two blocks: 0.8.
} GPDFSCENE_Layout_Options;

/** A page's text in reading order. */
typedef struct GPDFSCENE_Layout GPDFSCENE_Layout;

/** One glyph in reading order. */
typedef struct GPDFSCENE_Layout_Item {
  size_t glyph;      ///< Its index in gpdfscene_text_glyphs().
  bool space_before; ///< It begins a word that another precedes on its line.
} GPDFSCENE_Layout_Item;

/** One line: the items from `first`, `count` of them. */
typedef struct GPDFSCENE_Layout_Line {
  size_t first;
  size_t count;
  size_t block;  ///< Lines of one block have one number, rising in order.
  double box[4]; ///< `x0 y0 x1 y1` in page space, around its glyphs.
  bool right_to_left;
} GPDFSCENE_Layout_Line;

/**
 * Put a page's glyphs into reading order by where they are: into lines of one
 * direction and baseline, the lines into blocks, and the blocks in order by
 * cutting the page at its widest gaps (columns are read one after the other).
 * These are heuristics; a document that states its structure may mean another
 * order.
 *
 * Glyphs of optional content that is off are left out, as is a second drawing
 * of a glyph on the first (an imitation of bold).  Invisible text is kept: it
 * is what a scanned page's text is.
 *
 * @param text The page's text; it must outlive the layout.
 * @param options Thresholds, or NULL for the defaults.
 * @param out Receives the layout, released with gpdfscene_layout_free().
 */
GPDFSCENE_API GPDFSCENE_Result gpdfscene_text_layout(
    const GPDFSCENE_Text * text, const GPDFSCENE_Layout_Options * options,
    GPDFSCENE_Layout ** out);

/** The lines, in reading order. */
GPDFSCENE_API const GPDFSCENE_Layout_Line * gpdfscene_layout_lines(
    const GPDFSCENE_Layout * layout, size_t * count);

/** The glyphs the lines index, in logical order within each. */
GPDFSCENE_API const GPDFSCENE_Layout_Item * gpdfscene_layout_items(
    const GPDFSCENE_Layout * layout, size_t * count);

/**
 * The page as UTF-8: each line ended by a newline, and a blank line between
 * blocks.  Zero-terminated, and owned by the layout.
 */
GPDFSCENE_API const char * gpdfscene_layout_utf8(
    const GPDFSCENE_Layout * layout, size_t * length);

/** Release a layout; NULL is ignored. */
GPDFSCENE_API void gpdfscene_layout_free(GPDFSCENE_Layout * layout);

/** Release a page's text; NULL is ignored. */
GPDFSCENE_API void gpdfscene_text_free(GPDFSCENE_Text * text);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GPDFSCENE_TEXT_H
