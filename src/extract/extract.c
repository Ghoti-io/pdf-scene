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
 * A page's text, collected from the interpreter that draws it.
 */

#include <ghoti.io/pdf/structure.h>
#include "extract.h"

#include <ghoti.io/shape-scene/resource.h>

#include <stdlib.h>
#include <string.h>

/* `items` with room for `more` past `count` items of `size` bytes; NULL, and
 * the items left as they were, where there is no memory. */
static void * grown(const GPDF_Allocator * allocator, void * items,
    size_t * room, size_t count, size_t more, size_t size) {
  size_t wanted = *room ? *room : 64;
  void * made;
  if (items && more <= *room - count) {
    return items;
  }
  while (wanted - count < more) {
    wanted *= 2;
  }
  made = allocator->realloc_fn(allocator->ctx, items, wanted * size);
  if (made) {
    *room = wanted;
  }
  return made;
}

GPDFSCENE_Result gpdfscene_text_add(GPDFSCENE_Text * text,
    const GPDFSCENE_Text_Glyph * glyph, const uint32_t * characters,
    size_t count) {
  GPDFSCENE_Text_Glyph * added;
  if (text->glyph_count == GPDFSCENE_MOST_TEXT_GLYPHS ||
      count > 4 * GPDFSCENE_MOST_TEXT_GLYPHS - text->character_count) {
    return GPDFSCENE_ERR_LIMIT;
  }
  added = grown(text->allocator, text->glyphs, &text->glyph_room,
      text->glyph_count, 1, sizeof *text->glyphs);
  if (!added) {
    return GPDFSCENE_ERR_OOM;
  }
  text->glyphs = added;
  {
    uint32_t * made = grown(text->allocator, text->characters,
        &text->character_room, text->character_count, count,
        sizeof *text->characters);
    if (!made) {
      return GPDFSCENE_ERR_OOM;
    }
    text->characters = made;
  }
  added = &text->glyphs[text->glyph_count++];
  *added = *glyph;
  added->first = text->character_count;
  added->count = count;
  if (count) {
    memcpy(text->characters + text->character_count, characters,
        count * sizeof *characters);
    text->character_count += count;
  }
  return GPDFSCENE_OK;
}

/* Marked content and its place in the structure tree's order. */
typedef struct {
  uint32_t stream;
  int32_t mcid;
  int32_t order;
} Ranked;

static int by_content(const void * a, const void * b) {
  const Ranked * x = a;
  const Ranked * y = b;
  if (x->stream != y->stream) {
    return x->stream < y->stream ? -1 : 1;
  }
  return x->mcid < y->mcid ? -1 : x->mcid > y->mcid;
}

/* Give each glyph its place in the page's structure order.  A tree that
 * cannot be read orders nothing: the text is still the page's. */
static GPDFSCENE_Result rank(
    GPDF_Doc * doc, size_t page, GPDFSCENE_Text * text) {
  const GPDF_Allocator * allocator = text->allocator;
  const GPDF_MarkedContent * items = NULL;
  size_t count = 0;
  const GPDF_Result read =
      gpdf_doc_page_structure(doc, page, &items, &count);
  if (read == GPDF_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  if (read != GPDF_OK || !count || count > INT32_MAX) {
    return GPDFSCENE_OK;
  }
  Ranked * ranked = allocator->malloc_fn(allocator->ctx, count * sizeof *ranked);
  if (!ranked) {
    return GPDFSCENE_ERR_OOM;
  }
  for (size_t i = 0; i < count; i++) {
    ranked[i] = (Ranked){items[i].stream.number, items[i].mcid, (int32_t)i};
  }
  qsort(ranked, count, sizeof *ranked, by_content);
  for (size_t i = 0; i < text->glyph_count; i++) {
    GPDFSCENE_Text_Glyph * glyph = &text->glyphs[i];
    const Ranked key = {glyph->mcid_stream, glyph->mcid, 0};
    const Ranked * found = glyph->mcid < 0
        ? NULL
        : bsearch(&key, ranked, count, sizeof *ranked, by_content);
    glyph->order = found ? found->order : -1;
  }
  allocator->free_fn(allocator->ctx, ranked);
  return GPDFSCENE_OK;
}

GPDFSCENE_Result gpdfscene_extract_text(GPDF_Doc * doc, size_t page,
    const GPDFSCENE_Render_Options * options, GPDFSCENE_Text ** out) {
  const GPDF_Allocator * allocator = options ? options->allocator : NULL;
  GSHSCENE_Store * store = NULL;
  GSHSCENE_List * list = NULL;
  GPDFSCENE_Text * text;
  GPDFSCENE_Result result = GPDFSCENE_OK;

  if (!doc || !out) {
    return GPDFSCENE_ERR_INVALID;
  }
  *out = NULL;
  if (!allocator) {
    allocator = gpdf_allocator_default();
  }
  text = allocator->calloc_fn(allocator->ctx, 1, sizeof *text);
  if (!text) {
    return GPDFSCENE_ERR_OOM;
  }
  text->allocator = allocator;
  /* The drawing is made and thrown away: where a glyph is follows from it. */
  if (gshscene_store_create(NULL, NULL, &store) != GSHSCENE_OK ||
      gshscene_list_create(NULL, NULL, store, &list) != GSHSCENE_OK) {
    result = GPDFSCENE_ERR_OOM;
  }
  if (result == GPDFSCENE_OK) {
    result = gpdfscene_collect_page(doc, page, store, list, options, text);
  }
  gshscene_list_destroy(list);
  gshscene_store_destroy(store);
  if (result == GPDFSCENE_OK) {
    result = rank(doc, page, text);
  }
  if (result != GPDFSCENE_OK) {
    gpdfscene_text_free(text);
    return result;
  }
  *out = text;
  return GPDFSCENE_OK;
}

const GPDFSCENE_Text_Glyph * gpdfscene_text_glyphs(
    const GPDFSCENE_Text * text, size_t * count) {
  if (count) {
    *count = text ? text->glyph_count : 0;
  }
  return text ? text->glyphs : NULL;
}

const uint32_t * gpdfscene_text_characters(
    const GPDFSCENE_Text * text, size_t * count) {
  if (count) {
    *count = text ? text->character_count : 0;
  }
  return text ? text->characters : NULL;
}

void gpdfscene_text_free(GPDFSCENE_Text * text) {
  if (text) {
    const GPDF_Allocator * allocator = text->allocator;
    if (text->glyphs) {
      allocator->free_fn(allocator->ctx, text->glyphs);
    }
    if (text->characters) {
      allocator->free_fn(allocator->ctx, text->characters);
    }
    allocator->free_fn(allocator->ctx, text);
  }
}
