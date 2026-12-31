/*
 * Copyright (C) 2026 Corey Pennycuff
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * This file is part of Ghoti.io PDF Scene, free software under version 3 of
 * the GNU Lesser General Public License; see COPYING.LESSER.
 */

/**
 * @file
 * Telling a caller of every code a page's text shows.
 */

#ifndef GHOTI_IO_GPDFSCENE_CHECK_SEEN_H
#define GHOTI_IO_GPDFSCENE_CHECK_SEEN_H

#include <ghoti.io/pdf-scene/macros.h>

#include "../text/font.h"
#include <ghoti.io/shape-scene/list.h>

/** Called for each code shown, `mode` being the text rendering mode. */
typedef struct gpdfscene_Seen {
  /* `replaced` is whether marked content around it has an ActualText, and
   * `mcid` the content id it is under, or -1, as stated in the form whose
   * object number is `stream`, or 0 for the page. */
  void (*code)(void * user, const gpdfscene_Font * font,
      const gpdfscene_Code * code, int mode, bool replaced, int32_t mcid,
      uint32_t stream);
  void * user;
} gpdfscene_Seen;

/** Interpret a page as gpdfscene_render_page() does, telling `seen` of every
 * code. */
GPDFSCENE_Result gpdfscene_seen_page(GPDF_Doc * doc, size_t page,
    GSHSCENE_Store * store, GSHSCENE_List * list,
    const GPDFSCENE_Render_Options * options, const gpdfscene_Seen * seen);

#endif // GHOTI_IO_GPDFSCENE_CHECK_SEEN_H
