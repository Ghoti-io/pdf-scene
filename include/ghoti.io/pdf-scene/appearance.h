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
 * @file appearance.h
 *
 * Making the appearances of form fields (ISO 32000-1 12.7.3.3), for a
 * document whose fields were filled without them.
 */

#ifndef GHOTI_IO_GPDFSCENE_APPEARANCE_H
#define GHOTI_IO_GPDFSCENE_APPEARANCE_H

#include <ghoti.io/pdf-scene/macros.h>

#include <ghoti.io/pdf-scene/render.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief How appearances are made. */
typedef struct GPDFSCENE_Appearance_Options {
  const GPDF_Allocator * allocator; ///< NULL for the default.
  /** Asked for a field's font where it is not embedded, so that its text can be
   * measured; as for drawing. */
  GPDFSCENE_Find_Font find_font;
  void * find_font_user; ///< Passed to `find_font`.
  /** Make every widget's again, not only those that state none.  It is done
   * in any case where the form says `NeedAppearances`. */
  bool replace;
  /** Also give highlights, underlines, squiggles, strike-outs, squares,
   * circles, lines, polygons, polylines and ink that state no appearance one.
   * One that states an appearance keeps it. */
  bool markup;
} GPDFSCENE_Appearance_Options;

/** @brief What was made. */
typedef struct GPDFSCENE_Appearance_Report {
  size_t made;     ///< Widgets and annotations given an appearance.
  /** Widgets left as they were: signatures, composite fonts other than
   * `Identity-H` ones that say what their codes stand for, and widgets written
   * inline. */
  size_t skipped;
  size_t replaced; ///< Characters the font's encoding lacks, written as `?`.
} GPDFSCENE_Appearance_Report;

/**
 * @brief Give the widgets of text, choice, check box and radio fields the
 * appearances their values call for, and push buttons that have none their
 * captions.
 *
 * The document is changed, and is saved by the caller as any other change is.
 * Text is laid out as 12.7.3.3 has it, from the field's `DA`, `Q` and `MaxLen`
 * and the widget's `MK` and `BS`.  Widths come from the font, from the one
 * `find_font` gives, or, for Helvetica, Times and Courier, from the library;
 * where none of these has them, text is set from the left.
 *
 * @param report What was made, if not NULL.
 */
GPDFSCENE_API GPDFSCENE_Result gpdfscene_make_appearances(GPDF_Doc * doc,
    const GPDFSCENE_Appearance_Options * options,
    GPDFSCENE_Appearance_Report * report);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GPDFSCENE_APPEARANCE_H
