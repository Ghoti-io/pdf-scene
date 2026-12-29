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

#include <ghoti.io/pdf-scene/core.h>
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
  GPDFSCENE_FEATURE_COUNT ///< Number of entries; not itself one.
} GPDFSCENE_Feature;

/** @brief How often each thing was met on a page. */
typedef struct GPDFSCENE_Page_Report {
  uint32_t count[GPDFSCENE_FEATURE_COUNT]; ///< By ::GPDFSCENE_Feature.
  unsigned cmyk; ///< How DeviceCMYK was converted: bits of GPDFSCENE_CMYK_*.
} GPDFSCENE_Page_Report;

/** A `DefaultCMYK` space of the content's resources. */
#define GPDFSCENE_CMYK_DEFAULT_SPACE 1u
/** The profile of the document's output intent. */
#define GPDFSCENE_CMYK_OUTPUT_INTENT 2u
/** The caller's profile. */
#define GPDFSCENE_CMYK_CALLER_PROFILE 4u
/** The arithmetic of ISO 32000-1 10.3.5. */
#define GPDFSCENE_CMYK_FORMULA 8u

/** @brief How a page is drawn.  Zeroed is the default. */
typedef struct GPDFSCENE_Render_Options {
  const GPDF_Allocator * allocator; ///< For what drawing needs; NULL for the default.
  /** An ICC profile for DeviceCMYK where the document states none; NULL for
   * the simple formula. */
  const void * cmyk_profile;
  size_t cmyk_profile_size; ///< Its length.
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
