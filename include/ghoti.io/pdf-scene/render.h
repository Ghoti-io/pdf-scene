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
 * @file render.h
 *
 * Turning a page of a loaded document into a display list.
 */

#ifndef GHOTI_IO_GPDFSCENE_RENDER_H
#define GHOTI_IO_GPDFSCENE_RENDER_H

#include <ghoti.io/pdf-scene/macros.h>

#include <ghoti.io/font/core.h>
#include <ghoti.io/pdf-scene/core.h>
#include <ghoti.io/pdf-scene/originals.h>
#include <ghoti.io/pdf/doc.h>
#include <ghoti.io/shape-scene/types.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief What a page holds that was left out of its drawing, or drawn only
 * nearly.
 */
typedef enum {
  GPDFSCENE_SKIPPED_TEXT = 0,    ///< A text-showing operator.
  GPDFSCENE_SKIPPED_XOBJECT,     ///< An image, or a form that cannot be drawn, at `Do`.
  GPDFSCENE_SKIPPED_IMAGE,       ///< An inline image.
  GPDFSCENE_SKIPPED_SHADING,     ///< The `sh` operator.
  GPDFSCENE_SKIPPED_COLOR,       ///< Painting in a color space not yet known.
  GPDFSCENE_SKIPPED_GRAPHICS_STATE, ///< Transparency or a transfer function set by `gs`, not applied.
  GPDFSCENE_SKIPPED_OPTIONAL,    ///< Optional content whose state cannot be told: drawn.
  GPDFSCENE_SKIPPED_OPERATOR,    ///< An operator the format does not define.
  GPDFSCENE_SKIPPED_DAMAGE,      ///< An operator that could not be carried out.
  /** DeviceCMYK, drawn by the standard's simple formula and not by a profile.
   * Leaves nothing out. */
  GPDFSCENE_APPROXIMATED_CMYK,
  /** A color profile that could not be used, stood in for by its alternate or
   * the device space.  Leaves nothing out. */
  GPDFSCENE_APPROXIMATED_PROFILE,
  /** A font the document does not embed, drawn with one the caller gave.
   * Leaves nothing out; the report names it. */
  GPDFSCENE_SUBSTITUTED_FONT,
  /** Transparency whose group states a CMYK or Lab space, composited in the
   * target's space.  Leaves nothing out. */
  GPDFSCENE_APPROXIMATED_BLEND_SPACE,
  /** An annotation to be shown that states no appearance, so nothing is drawn
   * for it. */
  GPDFSCENE_SKIPPED_ANNOTATION,
  /** A function-based shading, drawn from samples of its function.  Leaves
   * nothing out. */
  GPDFSCENE_APPROXIMATED_SHADING,
  GPDFSCENE_FEATURE_COUNT ///< Number of entries; not itself one.
} GPDFSCENE_Feature;

/** How many substituted fonts a report names. */
#define GPDFSCENE_MOST_SUBSTITUTIONS 32
/** The room for one font's name, its terminating zero included. */
#define GPDFSCENE_FONT_NAME_SIZE 64

/** @brief How often each thing was met on a page. */
typedef struct GPDFSCENE_Page_Report {
  uint32_t count[GPDFSCENE_FEATURE_COUNT]; ///< By ::GPDFSCENE_Feature.
  unsigned cmyk; ///< How DeviceCMYK was converted: bits of GPDFSCENE_CMYK_*.
  /** The names of the fonts that were substituted, as the document gives
   * them without a subset's tag; a longer name is cut short. */
  char substitutes[GPDFSCENE_MOST_SUBSTITUTIONS][GPDFSCENE_FONT_NAME_SIZE];
  /** How many of `substitutes` are filled.  ::GPDFSCENE_SUBSTITUTED_FONT
   * counts every one, past what is named. */
  uint32_t substitute_count;
} GPDFSCENE_Page_Report;

/** A `DefaultCMYK` space of the content's resources. */
#define GPDFSCENE_CMYK_DEFAULT_SPACE 1u
/** The profile of the document's output intent. */
#define GPDFSCENE_CMYK_OUTPUT_INTENT 2u
/** The caller's profile. */
#define GPDFSCENE_CMYK_CALLER_PROFILE 4u
/** The arithmetic of ISO 32000-1 10.3.5. */
#define GPDFSCENE_CMYK_FORMULA 8u

/** @brief A font the document names and does not embed. */
typedef struct GPDFSCENE_Font_Request {
  const char * name;   ///< `/BaseFont` without a subset's tag; may be empty.
  uint32_t flags;      ///< The descriptor's `/Flags` (ISO 32000-1 9.8.2), or 0.
  double weight;       ///< `/FontWeight`, or 0 where none is stated.
  double italic_angle; ///< `/ItalicAngle`, or 0.
  /** For a composite font of one of Adobe's character collections, which:
   * "CNS1", "GB1", "Japan1", "Korea1" or "KR", for choosing a font of that
   * script; otherwise empty. */
  const char * collection;
} GPDFSCENE_Font_Request;

/** @brief A font file to draw in the place of one. */
typedef struct GPDFSCENE_Font_Program {
  const void * data; ///< The file's bytes, which are copied.
  size_t size;       ///< Their length.
  size_t index;      ///< The face, in a collection.
} GPDFSCENE_Font_Program;

/**
 * @brief Find a font to draw `request` with.
 *
 * Fill `out` and return true, or return false to leave the text out.  The
 * bytes must stay valid until the next call, or until
 * ::gpdfscene_render_page() returns.
 */
typedef bool (*GPDFSCENE_Find_Font)(void * user,
    const GPDFSCENE_Font_Request * request, GPDFSCENE_Font_Program * out);

/** @brief How a page is drawn.  Zeroed is the default. */
typedef struct GPDFSCENE_Render_Options {
  /** For what drawing needs, fonts among it; NULL for the default.  The list's
   * store keeps the fonts, so it must outlive that store. */
  const GPDF_Allocator * allocator;
  /** An ICC profile for DeviceCMYK where the document states none; NULL for
   * the simple formula. */
  const void * cmyk_profile;
  size_t cmyk_profile_size; ///< Its length.
  /** Asked for each font that has no program that can be read: a simple one,
   * or a composite one whose characters are known, from a `/ToUnicode` or its
   * collection (`cmap_data`).  NULL leaves such text out.  This library reads
   * no files and holds no fonts. */
  GPDFSCENE_Find_Font find_font;
  void * find_font_user; ///< Passed to `find_font`.
  /** Draw the appearances of the page's annotations over its content (12.5.5),
   * as they are when the document is shown on a screen. */
  bool annotations;
  /** The predefined CMaps and the character collections' maps to Unicode: the
   * contents of `cmaps.bin`, which is installed with the library, under
   * `share/ghoti.io/pdf-scene`.  NULL leaves text in a font that names one of
   * those CMaps out, reported.  The bytes must stay as they are while the page
   * is read. */
  const void * cmap_data;
  size_t cmap_data_size; ///< Its length.
  /** `GFNT_Limits` for the fonts read, `font`'s own type; NULL for its
   * defaults.  A font past them is not drawn, and is reported. */
  const GFNT_Limits * font_limits;
  /** The most pixels an image is read with; 0 for 2^26.  One past it is left
   * out and reported.  The list's store has limits of its own, which a larger
   * figure may need raised. */
  uint64_t max_image_pixels;
  /** Receives the bytes of the JPEG images read, for a writer given the same;
   * NULL for none. */
  GPDFSCENE_Originals * originals;
} GPDFSCENE_Render_Options;

/**
 * @brief A short name for a feature, such as "text".
 *
 * @return A static string, never NULL; "unknown" for a value outside the enum.
 */
GPDFSCENE_API const char * gpdfscene_feature_string(GPDFSCENE_Feature feature);

/** @brief Whether nothing was left out: approximations allowed. */
GPDFSCENE_API bool gpdfscene_report_complete(
    const GPDFSCENE_Page_Report * report);

/**
 * @brief The size of a page as shown, in points: its crop box, turned by its
 * rotation and scaled by its user unit.
 *
 * @return ::GPDFSCENE_ERR_INVALID for a NULL argument or a page past the last;
 *         the reading error when the page cannot be read.
 */
GPDFSCENE_API GPDFSCENE_Result gpdfscene_page_size(
    GPDF_Doc * doc, size_t page, double * width, double * height);

/**
 * @brief Append what a page draws to a display list.
 *
 * The list is in points, y down, with the top left corner of the page as shown
 * at the origin; a caller scales it to pixels with the target's map. Paths are
 * filled, stroked and clipped, in DeviceGray, DeviceRGB and DeviceCMYK. What
 * else the page holds is left out, counted in `report`, and marked in the list
 * with a placeholder of ::GSHSCENE_PLACEHOLDER_SOURCE_PDF, which a sink
 * reports and a strict render refuses. A page's
 * annotations are not part of its drawing.
 *
 * Every clip and group pushed is popped. The list is not closed.
 *
 * A page is composited on its own (ISO 32000-1 11.4.7): its blend modes must
 * not see what a caller draws under it.  One that lays the page over paper in
 * the same list puts the page in an isolated group.
 *
 * @param doc The document. Reading the page may read more of its file.
 * @param page The page, counted from 0.
 * @param store The store `list` was created with.
 * @param list Receives the page's drawing.
 * @param options How to draw, or NULL.
 * @param report What was left out, zeroed first; may be NULL.
 * @return ::GPDFSCENE_OK, also when something was left out;
 *         ::GPDFSCENE_ERR_INVALID for a NULL argument or a page past the last;
 *         the reading error when the page or its content cannot be read;
 *         ::GPDFSCENE_ERR_LIMIT past a limit of the store or the list;
 *         ::GPDFSCENE_ERR_OOM. On an error the list is as far as it got.
 */
GPDFSCENE_API GPDFSCENE_Result gpdfscene_render_page(GPDF_Doc * doc,
    size_t page, GSHSCENE_Store * store, GSHSCENE_List * list,
    const GPDFSCENE_Render_Options * options,
    GPDFSCENE_Page_Report * report);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GPDFSCENE_RENDER_H
