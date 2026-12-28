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

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Append what a page draws to a display list.
 *
 * No page can be drawn yet: every page that exists is answered with
 * ::GPDFSCENE_ERR_UNSUPPORTED and `list` is left as it was.
 *
 * @param doc The document. Reading the page may read more of its file.
 * @param page The page, counted from 0.
 * @param list Receives the page's drawing.
 * @return ::GPDFSCENE_ERR_INVALID for a NULL argument or a page past the
 *         last; the reading error when the page cannot be read; otherwise
 *         ::GPDFSCENE_ERR_UNSUPPORTED.
 */
GPDFSCENE_API GPDFSCENE_Result gpdfscene_render_page(
    GPDF_Doc * doc, size_t page, GSHSCENE_List * list);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GPDFSCENE_RENDER_H
