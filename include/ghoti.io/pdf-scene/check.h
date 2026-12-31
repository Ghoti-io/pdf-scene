/*
 * Copyright (C) 2026 Corey Pennycuff
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * This file is part of Ghoti.io PDF Scene, free software under version 3 of
 * the GNU Lesser General Public License; see COPYING.LESSER.
 */

/**
 * @file
 * Checking a document against PDF/A-2 or PDF/UA-1, its fonts included.
 */

#ifndef GHOTI_IO_GPDFSCENE_CHECK_H
#define GHOTI_IO_GPDFSCENE_CHECK_H

#include <ghoti.io/pdf-scene/macros.h>

#include <ghoti.io/pdf-scene/render.h>
#include <ghoti.io/pdf/check.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Check `doc` with gpdf_check() and add what only the text of its pages
 * and the programs of its fonts show: the rules of coverage
 * ::GPDF_CHECK_GLYPHS.  Every page is interpreted.  A font the document does
 * not embed is reported as that, and nothing is asked of its glyphs, so
 * `options` needs no `find_font`; its `cmap_data` is what predefined CMaps
 * other than Identity are read with.  Release `*out` with
 * gpdf_check_report_destroy().
 */
GPDFSCENE_API GPDFSCENE_Result gpdfscene_check(GPDF_Doc * doc,
    GPDF_CheckLevel level, const GPDFSCENE_Render_Options * options,
    GPDF_CheckReport ** out);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GPDFSCENE_CHECK_H
