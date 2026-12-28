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
 * @file namespace.h
 *
 * Maps every public name of this library into its version namespace.
 *
 * Kept in one file rather than beside each declaration: a type rename has to be
 * in effect before any struct tag that uses the name.
 *
 * `make check-symbols` fails if an exported symbol is missing from this list.
 */

#ifndef GHOTI_IO_GPDFSCENE_NAMESPACE_H
#define GHOTI_IO_GPDFSCENE_NAMESPACE_H

#include <ghoti.io/pdf-scene/libver.h>

/// @cond HIDDEN_SYMBOLS

/* Public types. */
#define GPDFSCENE_Result GHOTIIO_PDF_SCENE(GPDFSCENE_Result)

/* Public functions. */
#define gpdfscene_render_page GHOTIIO_PDF_SCENE(gpdfscene_render_page)
#define gpdfscene_result_string GHOTIIO_PDF_SCENE(gpdfscene_result_string)
#define gpdfscene_version_number GHOTIIO_PDF_SCENE(gpdfscene_version_number)
#define gpdfscene_version_string GHOTIIO_PDF_SCENE(gpdfscene_version_string)

/// @endcond

#endif // GHOTI_IO_GPDFSCENE_NAMESPACE_H
