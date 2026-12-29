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
 * What the interpreter gives the collector of a page's text.
 */

#ifndef GHOTI_IO_GPDFSCENE_EXTRACT_INTERNAL_H
#define GHOTI_IO_GPDFSCENE_EXTRACT_INTERNAL_H

#include <ghoti.io/pdf-scene/macros.h>

#include <ghoti.io/pdf-scene/text.h>
#include <ghoti.io/shape-scene/list.h>

struct GPDFSCENE_Text {
  const GPDF_Allocator * allocator;
  GPDFSCENE_Text_Glyph * glyphs;
  size_t glyph_count;
  size_t glyph_room;
  uint32_t * characters;
  size_t character_count;
  size_t character_room;
};

/** Add a glyph and its characters; `glyph->first` and `count` are set here. */
GPDFSCENE_Result gpdfscene_text_add(GPDFSCENE_Text * text,
    const GPDFSCENE_Text_Glyph * glyph, const uint32_t * characters,
    size_t count);

/** Interpret a page as gpdfscene_render_page() does, giving `text` every
 * glyph shown. */
GPDFSCENE_Result gpdfscene_collect_page(GPDF_Doc * doc, size_t page,
    GSHSCENE_Store * store, GSHSCENE_List * list,
    const GPDFSCENE_Render_Options * options, GPDFSCENE_Text * text);

#endif // GHOTI_IO_GPDFSCENE_EXTRACT_INTERNAL_H
