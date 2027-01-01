/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io PDF Scene.
 *
 * Ghoti.io PDF Scene is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io PDF Scene is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 *
 * The writer's fonts.  A font is met by its bytes, so that runs of one program
 * from different lists and pages share a subset.  Each one used has its five
 * objects' numbers from the first, and is built from the glyphs drawn so far
 * when the document is asked for: the subset keeps glyph ids, so what is
 * already written into the pages stays right.
 */

#include "internal.h"

#include <ghoti.io/font/blob.h>
#include <ghoti.io/font/charstring.h>
#include <ghoti.io/font/cmap.h>
#include <ghoti.io/font/face.h>
#include <ghoti.io/font/glyph.h>
#include <ghoti.io/font/metrics.h>
#include <ghoti.io/font/name.h>
#include <ghoti.io/font/pdf.h>
#include <ghoti.io/font/write.h>

#include <stdio.h>
#include <string.h>

enum { TYPE0, DESCENDANT, DESCRIPTOR, PROGRAM, TOUNICODE, CIDSET, PARTS };

/* The characters a glyph stands for, in the pool; `count` 0 for unknown. */
typedef struct {
  uint32_t start;
  uint16_t count;
  bool used;
} Glyph;

struct Gpdfw_Font {
  uint8_t * data; /* As the list had it: the font's identity. */
  size_t size;
  uint32_t face_index;
  int16_t coords[GSHSCENE_FACE_MAX_AXES];
  uint32_t coord_count;
  GFNT_Blob * blob;
  GFNT_Face * face; /* NULL: this program cannot be embedded. */
  bool truetype;    /* `glyf`, else `CFF `. */
  bool bare;        /* A `CFF ` program by itself, with no sfnt around it. */
  uint16_t units;
  uint32_t glyph_count;
  uint32_t * cids; /* A CID-keyed CFF's CID of each glyph; else NULL. */
  Glyph * glyphs;
  uint32_t * pool;
  size_t pool_count;
  size_t pool_capacity;
  bool guessed; /* The `cmap` has been read backwards. */
  bool changed;
  bool whole; /* The program could not be cut down, and is embedded whole. */
  GPDF_Ref refs[PARTS];
  /* A Type 1 program is drawn by simple fonts, whose codes are one byte: a
   * glyph is given the next code when it is first used, and each 256 of them
   * are a font of their own over the one program. */
  GFNT_Blob * type1;  /* The program as a PFB; else NULL. */
  uint32_t * codes;   /* A glyph's code and 256 for each font before its own,
                         plus 1; 0 for none yet. */
  uint32_t * drawn;   /* The glyphs in the order of their codes. */
  uint32_t coded;
  /* The dictionary and `ToUnicode` of each font after the first, whose are
   * `refs[TYPE0]` and `refs[TOUNICODE]`. */
  GPDF_Ref (*more)[2];
  uint32_t more_count;
};

/* The codes of one simple font. */
#define SIMPLE_CODES 256u

static GSHSCENE_Result font_result(GFNT_Result result) {
  return result == GFNT_OK      ? GSHSCENE_OK
      : result == GFNT_ERR_OOM   ? GSHSCENE_ERR_OOM
      : result == GFNT_ERR_LIMIT ? GSHSCENE_ERR_LIMIT
                                 : GSHSCENE_ERR_REFUSED;
}

static void font_free(Gpdfw_Document * document, Gpdfw_Font * font) {
  const GPDF_Allocator * a = document->allocator;
  gfnt_face_free(font->face);
  gfnt_blob_destroy(font->blob);
  a->free_fn(a->ctx, font->data);
  a->free_fn(a->ctx, font->cids);
  gfnt_blob_destroy(font->type1);
  a->free_fn(a->ctx, font->codes);
  a->free_fn(a->ctx, font->drawn);
  a->free_fn(a->ctx, font->more);
  a->free_fn(a->ctx, font->glyphs);
  a->free_fn(a->ctx, font->pool);
  a->free_fn(a->ctx, font);
}

static bool mapped(const Gpdfw_Font * font, const Glyph * glyph);
static uint32_t next_character(const char * text, size_t * at);

/* ---- Glyphs that draw nothing ------------------------------------------- */

/* A code says no more characters than a reader, this library's included, will
 * take from one. */
enum { BLANK_WIDEST = 4000, BLANK_CODES = 256, BLANK_CHARACTERS = 16 };

/* What one code of a blank font stands for; its place in the list is the
 * code, and its place by 256 the font. */
typedef struct {
  uint32_t start; /* In the pool. */
  uint16_t count;
  uint16_t width;
} Word;

struct Gpdfw_Blank {
  Word * words;
  size_t count;
  size_t capacity;
  uint32_t * pool;
  size_t pool_count;
  size_t pool_capacity;
  uint32_t * slots; /* A word's place and one, by its hash; 0 for empty. */
  size_t slot_count;
  GPDF_Ref (*fonts)[2]; /* Each font's dictionary and `ToUnicode`. */
  size_t font_capacity;
  GPDF_Ref procs[BLANK_WIDEST + 1]; /* The empty glyph of each width. */
  bool changed;
};

static void blank_free(Gpdfw_Document * document) {
  const GPDF_Allocator * a = document->allocator;
  Gpdfw_Blank * blank = document->blank;
  if (blank) {
    a->free_fn(a->ctx, blank->words);
    a->free_fn(a->ctx, blank->pool);
    a->free_fn(a->ctx, blank->slots);
    a->free_fn(a->ctx, blank->fonts);
    a->free_fn(a->ctx, blank);
    document->blank = NULL;
  }
}

/* Room for `wanted` of `size` bytes in the array whose pointer is at `at`,
 * whatever its type. */
static bool reserve(Gpdfw_Document * document, void * at, size_t * capacity,
    size_t wanted, size_t size) {
  if (wanted <= *capacity) {
    return true;
  }
  const size_t grown = wanted > 2 * *capacity ? wanted + 16 : 2 * *capacity;
  void * items = NULL;
  memcpy(&items, at, sizeof items);
  void * moved = document->allocator->realloc_fn(
      document->allocator->ctx, items, grown * size);
  if (!moved) {
    return false;
  }
  memcpy(at, &moved, sizeof moved);
  *capacity = grown;
  return true;
}

static uint32_t hashed(const uint32_t * characters, size_t count,
    uint16_t width) {
  uint32_t hash = 2166136261u ^ width;
  for (size_t i = 0; i < count; i++) {
    hash = (hash ^ characters[i]) * 16777619u;
  }
  return hash;
}

/* The slot of a word, or the empty one it would go in. */
static size_t slot_of(const Gpdfw_Blank * blank, const uint32_t * characters,
    size_t count, uint16_t width) {
  size_t slot = hashed(characters, count, width) % blank->slot_count;
  while (blank->slots[slot]) {
    const Word * word = &blank->words[blank->slots[slot] - 1];
    if (word->width == width && word->count == count &&
        !memcmp(blank->pool + word->start, characters,
            count * sizeof *characters)) {
      break;
    }
    slot = (slot + 1) % blank->slot_count;
  }
  return slot;
}

/* Keep the table at most half full. */
static bool rehash(Gpdfw_Document * document, Gpdfw_Blank * blank) {
  if (2 * (blank->count + 1) <= blank->slot_count) {
    return true;
  }
  const GPDF_Allocator * a = document->allocator;
  const size_t slots = blank->slot_count ? 2 * blank->slot_count : 64;
  uint32_t * grown = a->malloc_fn(a->ctx, slots * sizeof *grown);
  if (!grown) {
    return false;
  }
  memset(grown, 0, slots * sizeof *grown);
  a->free_fn(a->ctx, blank->slots);
  blank->slots = grown;
  blank->slot_count = slots;
  for (size_t i = 0; i < blank->count; i++) {
    const Word * word = &blank->words[i];
    size_t slot = slot_of(
        blank, blank->pool + word->start, word->count, word->width);
    blank->slots[slot] = (uint32_t)i + 1;
  }
  return true;
}

static GSHSCENE_Result placeholder(Gpdfw_Document * document, GPDF_Ref * ref) {
  const GPDF_Object * none = NULL;
  GSHSCENE_Result result =
      gpdfw_result(gpdf_object_new_null(document->arena, &none));
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_doc_add(document->doc, none, ref));
  }
  return result;
}

GSHSCENE_Result gpdfw_blank_code(Gpdfw_Document * document,
    const char * text, size_t * at, size_t end, double width, uint32_t * font,
    uint8_t * code) {
  const GPDF_Allocator * a = document->allocator;
  uint32_t characters[BLANK_CHARACTERS];
  size_t n = 0;
  while (*at < end && n < BLANK_CHARACTERS) {
    const uint32_t c = next_character(text, at);
    /* A map may say none of these (PDF/A-4 6.2.10.7). */
    characters[n++] = (c >= 0xD800 && c <= 0xDFFF) || c > 0x10FFFF || !c ||
            c == 0xFEFF || c == 0xFFFE
        ? 0xFFFD
        : c;
  }
  Gpdfw_Blank * blank = document->blank;
  if (!blank) {
    blank = a->malloc_fn(a->ctx, sizeof *blank);
    if (!blank) {
      return GSHSCENE_ERR_OOM;
    }
    memset(blank, 0, sizeof *blank);
    document->blank = blank;
  }
  const uint16_t wide = width > 0
      ? width < BLANK_WIDEST ? (uint16_t)(width + 0.5) : BLANK_WIDEST
      : 0;
  if (!rehash(document, blank)) {
    return GSHSCENE_ERR_OOM;
  }
  const size_t slot = slot_of(blank, characters, n, wide);
  size_t index = blank->slots[slot];
  if (!index) {
    index = blank->count + 1;
    if (!reserve(document, &blank->words, &blank->capacity, index,
            sizeof *blank->words) ||
        !reserve(document, &blank->pool, &blank->pool_capacity,
            blank->pool_count + n, sizeof *blank->pool) ||
        !reserve(document, &blank->fonts, &blank->font_capacity,
            (index - 1) / BLANK_CODES + 1, sizeof *blank->fonts)) {
      return GSHSCENE_ERR_OOM;
    }
    GSHSCENE_Result result = GSHSCENE_OK;
    if ((index - 1) % BLANK_CODES == 0) {
      GPDF_Ref * refs = blank->fonts[(index - 1) / BLANK_CODES];
      result = placeholder(document, &refs[0]);
      if (result == GSHSCENE_OK) {
        result = placeholder(document, &refs[1]);
      }
    }
    if (result == GSHSCENE_OK && !blank->procs[wide].number) {
      result = placeholder(document, &blank->procs[wide]);
    }
    if (result != GSHSCENE_OK) {
      return result;
    }
    Word * word = &blank->words[blank->count];
    word->start = (uint32_t)blank->pool_count;
    word->count = (uint16_t)n;
    word->width = wide;
    memcpy(blank->pool + blank->pool_count, characters,
        n * sizeof *characters);
    blank->pool_count += n;
    blank->count++;
    blank->slots[slot] = (uint32_t)index;
    blank->changed = true;
  }
  *font = GPDFW_BLANK_FONT | (uint32_t)((index - 1) / BLANK_CODES);
  *code = (uint8_t)((index - 1) % BLANK_CODES);
  return GSHSCENE_OK;
}

void gpdfw_fonts_clear(Gpdfw_Document * document) {
  blank_free(document);
  for (size_t i = 0; i < document->font_count; i++) {
    font_free(document, document->fonts[i]);
  }
  if (document->fonts) {
    document->allocator->free_fn(document->allocator->ctx, document->fonts);
  }
  document->fonts = NULL;
  document->font_count = 0;
}

/* Load `blob` as the face to embed from, an instance where the run asks for
 * one or the outlines are `CFF2`. */
static GSHSCENE_Result load_face(Gpdfw_Document * document, Gpdfw_Font * font) {
  const GPDF_Allocator * a = document->allocator;
  GFNT_Error error;
  GFNT_Result made = gfnt_blob_create_memory(font->data, font->size,
      GFNT_BLOB_BORROWED, NULL, a, &font->blob, &error);
  if (made == GFNT_OK) {
    made = gfnt_face_load_damaged(
        font->blob, font->face_index, NULL, a, &font->face, &error);
  }
  if (made == GFNT_OK &&
      (font->coord_count ||
          gfnt_face_has_table(font->face, GFNT_TAG('C', 'F', 'F', '2')))) {
    GFNT_Variation variation;
    GFNT_Blob * instance = NULL;
    memset(&variation, 0, sizeof variation);
    variation.coords = font->coord_count ? font->coords : NULL;
    variation.count = font->coord_count;
    made = gfnt_write_instance(
        font->face, &variation, NULL, a, &instance, &error);
    if (made == GFNT_OK) {
      gfnt_face_free(font->face);
      font->face = NULL;
      gfnt_blob_destroy(font->blob);
      font->blob = instance;
      made = gfnt_face_load(font->blob, 0, NULL, a, &font->face, &error);
    }
  }
  return font_result(made);
}

/* What has to be known of a face before a glyph of it is written.
 * ::GSHSCENE_ERR_REFUSED for one that cannot be embedded. */
static GSHSCENE_Result examine(Gpdfw_Document * document, Gpdfw_Font * font) {
  const GPDF_Allocator * a = document->allocator;
  GFNT_Error error;
  GSHSCENE_Result result = load_face(document, font);
  if (result != GSHSCENE_OK) {
    return result;
  }
  const bool type1 = gfnt_face_flavour(font->face) == GFNT_FLAVOUR_TYPE1;
  font->truetype =
      gfnt_face_has_table(font->face, GFNT_TAG('g', 'l', 'y', 'f'));
  if (!type1 && !font->truetype &&
      !gfnt_face_has_table(font->face, GFNT_TAG('C', 'F', 'F', ' '))) {
    return GSHSCENE_ERR_REFUSED;
  }
  size_t glyphs = 0;
  result = font_result(
      gfnt_face_num_glyphs(font->face, &glyphs, &error));
  if (result == GSHSCENE_OK) {
    result = font_result(
        gfnt_face_units_per_em(font->face, &font->units, &error));
  }
  if (result != GSHSCENE_OK) {
    return result;
  }
  if (!font->units || !glyphs) {
    return GSHSCENE_ERR_REFUSED;
  }
  font->glyph_count = glyphs > 0x10000 ? 0x10000u : (uint32_t)glyphs;

  /* A bare CFF has no tables to cut a subset from, and goes in whole: one met
   * in a PDF has been cut down already. */
  font->bare = gfnt_face_flavour(font->face) == GFNT_FLAVOUR_BARE_CFF;
  font->whole = font->bare || type1;
  if (type1) {
    result = font_result(gfnt_write_type1(font->face, GFNT_TYPE1_FORMAT_PFB,
        NULL, a, &font->type1, &error));
    if (result != GSHSCENE_OK) {
      return result;
    }
    font->codes = a->calloc_fn(a->ctx, font->glyph_count, sizeof *font->codes);
    font->drawn = a->calloc_fn(a->ctx, font->glyph_count, sizeof *font->drawn);
    if (!font->codes || !font->drawn) {
      return GSHSCENE_ERR_OOM;
    }
  }
  else if (!font->bare) {
    /* A subset of nothing but `.notdef` says whether this can be subset. */
    GFNT_SubsetOptions options;
    GFNT_Blob * trial = NULL;
    gfnt_subset_options_init(&options);
    options.retain_gids = true;
    options.no_gsub_closure = true;
    options.drop_layout = true;
    result = font_result(
        gfnt_subset(font->face, &options, NULL, a, &trial, &error));
    gfnt_blob_destroy(trial);
    if (result != GSHSCENE_OK) {
      return result;
    }
  }

  bool keyed = false;
  if (!type1 && !font->truetype &&
      gfnt_face_is_cid_keyed(font->face, &keyed, &error) != GFNT_OK) {
    return GSHSCENE_ERR_REFUSED;
  }
  if (keyed) {
    font->cids = a->calloc_fn(a->ctx, font->glyph_count, sizeof *font->cids);
    if (!font->cids) {
      return GSHSCENE_ERR_OOM;
    }
    for (uint32_t cid = 1; cid < 0x10000; cid++) {
      uint32_t glyph = 0;
      result = font_result(
          gfnt_face_glyph_for_cid(font->face, cid, &glyph, &error));
      if (result != GSHSCENE_OK) {
        return result;
      }
      if (glyph && glyph < font->glyph_count) {
        font->cids[glyph] = cid;
      }
    }
  }
  font->glyphs =
      a->calloc_fn(a->ctx, font->glyph_count, sizeof *font->glyphs);
  return font->glyphs ? GSHSCENE_OK : GSHSCENE_ERR_OOM;
}

GSHSCENE_Result gpdfw_font_find(Gpdfw_Document * document,
    const GSHSCENE_Resource * face, size_t * out_index, Gpdfw_Font ** out) {
  const GPDF_Allocator * a = document->allocator;
  const GSHSCENE_Glyph_Provider * provider = NULL;
  GSHSCENE_Face content;
  void * context = NULL;
  const uint8_t * data = NULL;
  size_t size = 0;

  *out = NULL;
  if (gshscene_resource_face(face, &content) != GSHSCENE_OK ||
      gshscene_face_binding(face, &provider, &context) != GSHSCENE_OK ||
      !provider->face_data ||
      provider->face_data(context, &content, &data, &size) != GSHSCENE_OK ||
      !data || !size || content.coord_count > GSHSCENE_FACE_MAX_AXES) {
    return GSHSCENE_OK;
  }
  for (size_t i = 0; i < document->font_count; i++) {
    Gpdfw_Font * font = document->fonts[i];
    if (font->size == size && font->face_index == content.face_index &&
        font->coord_count == content.coord_count &&
        (!content.coord_count ||
            !memcmp(font->coords, content.coords,
                content.coord_count * sizeof *content.coords)) &&
        !memcmp(font->data, data, size)) {
      *out_index = i;
      *out = font->face ? font : NULL;
      return GSHSCENE_OK;
    }
  }

  Gpdfw_Font ** grown = a->realloc_fn(a->ctx, document->fonts,
      (document->font_count + 1) * sizeof *grown);
  if (!grown) {
    return GSHSCENE_ERR_OOM;
  }
  document->fonts = grown;
  Gpdfw_Font * font = a->calloc_fn(a->ctx, 1, sizeof *font);
  if (!font) {
    return GSHSCENE_ERR_OOM;
  }
  font->data = a->malloc_fn(a->ctx, size);
  if (!font->data) {
    font_free(document, font);
    return GSHSCENE_ERR_OOM;
  }
  memcpy(font->data, data, size);
  font->size = size;
  font->face_index = content.face_index;
  font->coord_count = content.coord_count;
  if (content.coord_count) {
    memcpy(font->coords, content.coords,
        content.coord_count * sizeof *content.coords);
  }
  GSHSCENE_Result result = examine(document, font);
  if (result == GSHSCENE_ERR_REFUSED) {
    /* Remembered, so that it is not tried again for every run. */
    gfnt_face_free(font->face);
    font->face = NULL;
    result = GSHSCENE_OK;
  }
  for (int part = 0; result == GSHSCENE_OK && font->face && part < PARTS;
       part++) {
    const GPDF_Object * none = NULL;
    result = gpdfw_result(gpdf_object_new_null(document->arena, &none));
    if (result == GSHSCENE_OK) {
      result = gpdfw_result(
          gpdf_doc_add(document->doc, none, &font->refs[part]));
    }
  }
  if (result != GSHSCENE_OK) {
    font_free(document, font);
    return result;
  }
  *out_index = document->font_count;
  document->fonts[document->font_count++] = font;
  *out = font->face ? font : NULL;
  return GSHSCENE_OK;
}

GPDF_Ref gpdfw_font_ref(const Gpdfw_Document * document, size_t index) {
  if (index & GPDFW_BLANK_FONT) {
    return document->blank->fonts[index & ~GPDFW_BLANK_FONT][0];
  }
  const Gpdfw_Font * font =
      document->fonts[index & ((1u << GPDFW_PART_SHIFT) - 1)];
  const size_t part = index >> GPDFW_PART_SHIFT;
  return part ? font->more[part - 1][0] : font->refs[TYPE0];
}

uint32_t gpdfw_font_glyphs(const Gpdfw_Font * font) {
  return font->glyph_count;
}

uint32_t gpdfw_font_code(const Gpdfw_Font * font, uint32_t glyph) {
  if (font->type1) {
    return (font->codes[glyph] - 1) % SIMPLE_CODES;
  }
  return font->cids ? font->cids[glyph] : glyph;
}

uint32_t gpdfw_font_part(const Gpdfw_Font * font, uint32_t glyph) {
  return font->type1 ? (font->codes[glyph] - 1) / SIMPLE_CODES : 0;
}

int gpdfw_font_digits(const Gpdfw_Font * font) {
  return font->type1 ? 2 : 4;
}

static GSHSCENE_Result add_object(Gpdfw_Document * document, GPDF_Ref * ref) {
  const GPDF_Object * none = NULL;
  GSHSCENE_Result result =
      gpdfw_result(gpdf_object_new_null(document->arena, &none));
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_doc_add(document->doc, none, ref));
  }
  return result;
}

/* Give a glyph of a Type 1 font its code, and a new font its two objects. */
static GSHSCENE_Result assign(
    Gpdfw_Document * document, Gpdfw_Font * font, uint32_t glyph) {
  const GPDF_Allocator * a = document->allocator;
  if (!font->type1 || font->codes[glyph]) {
    return GSHSCENE_OK;
  }
  if (font->coded && !(font->coded % SIMPLE_CODES) &&
      font->coded / SIMPLE_CODES > font->more_count) {
    GPDF_Ref (*more)[2] = a->realloc_fn(
        a->ctx, font->more, (font->more_count + 1) * sizeof *more);
    if (!more) {
      return GSHSCENE_ERR_OOM;
    }
    font->more = more;
    GSHSCENE_Result result = add_object(document, &more[font->more_count][0]);
    if (result == GSHSCENE_OK) {
      result = add_object(document, &more[font->more_count][1]);
    }
    if (result != GSHSCENE_OK) {
      return result;
    }
    font->more_count++;
  }
  font->drawn[font->coded] = glyph;
  font->codes[glyph] = ++font->coded;
  font->changed = true;
  return GSHSCENE_OK;
}

/* Give a glyph its characters if it has none yet; whether it then has these. */
static GSHSCENE_Result say(Gpdfw_Document * document, Gpdfw_Font * font,
    uint32_t glyph, const uint32_t * characters, size_t count, bool * same) {
  const GPDF_Allocator * a = document->allocator;
  Glyph * held = &font->glyphs[glyph];
  if (held->count) {
    *same = held->count == count &&
        !memcmp(font->pool + held->start, characters,
            count * sizeof *characters);
    return GSHSCENE_OK;
  }
  if (font->pool_count + count > font->pool_capacity) {
    size_t capacity = (font->pool_capacity + count) * 2 + 64;
    uint32_t * grown =
        a->realloc_fn(a->ctx, font->pool, capacity * sizeof *grown);
    if (!grown) {
      return GSHSCENE_ERR_OOM;
    }
    font->pool = grown;
    font->pool_capacity = capacity;
  }
  memcpy(font->pool + font->pool_count, characters,
      count * sizeof *characters);
  held->start = (uint32_t)font->pool_count;
  held->count = (uint16_t)count;
  font->pool_count += count;
  font->changed = true;
  *same = true;
  return GSHSCENE_OK;
}

/* A run that came with no text says what the font's `cmap` says, the lowest
 * character of each glyph. */
static GSHSCENE_Result guess(Gpdfw_Document * document, Gpdfw_Font * font) {
  GFNT_CmapSubtable table;
  GFNT_Error error;
  if (font->guessed) {
    return GSHSCENE_OK;
  }
  font->guessed = true;
  if (gfnt_face_cmap_best(font->face, &table, &error) != GFNT_OK) {
    return GSHSCENE_OK;
  }
  for (uint32_t c = 0x20; c < 0x30000; c++) {
    uint32_t glyph = 0;
    bool same;
    if ((c >= 0xD800 && c <= 0xDFFF) ||
        gfnt_cmap_lookup(font->face, &table, c, &glyph, &error) != GFNT_OK ||
        !glyph || glyph >= font->glyph_count || font->glyphs[glyph].count) {
      continue;
    }
    GSHSCENE_Result result = say(document, font, glyph, &c, 1, &same);
    if (result != GSHSCENE_OK) {
      return result;
    }
  }
  return GSHSCENE_OK;
}

/* One character of text that is known to be UTF-8. */
static uint32_t next_character(const char * text, size_t * at) {
  const uint8_t first = (uint8_t)text[(*at)++];
  if (first < 0x80) {
    return first;
  }
  int more = first < 0xE0 ? 1 : first < 0xF0 ? 2 : 3;
  uint32_t c = first & (0x3Fu >> more);
  while (more--) {
    c = c << 6 | ((uint8_t)text[(*at)++] & 0x3Fu);
  }
  return c;
}

GSHSCENE_Result gpdfw_font_use(Gpdfw_Document * document, Gpdfw_Font * font,
    const GSHSCENE_Glyph * glyphs, size_t count,
    const GSHSCENE_Run_Text * text, bool * plain) {
  GSHSCENE_Result result = GSHSCENE_OK;
  for (size_t i = 0; i < count; i++) {
    if (!font->glyphs[glyphs[i].id].used) {
      font->glyphs[glyphs[i].id].used = true;
      font->changed = true;
    }
    result = assign(document, font, glyphs[i].id);
    if (result != GSHSCENE_OK) {
      return result;
    }
  }
  if (!text) {
    *plain = true;
    return guess(document, font);
  }
  /* One cluster for each glyph, in order, and each glyph saying what it said
   * before: then the font's own map gives the text. */
  *plain = text->cluster_count == count && (!count || !text->clusters[0]) &&
      text->length > 0;
  for (size_t i = 1; *plain && i < count; i++) {
    *plain = text->clusters[i] > text->clusters[i - 1];
  }
  for (size_t i = 0; result == GSHSCENE_OK && *plain && i < count; i++) {
    uint32_t characters[GFNT_PDF_TOUNICODE_MAX_CODEPOINTS];
    size_t n = 0;
    size_t at = text->clusters[i];
    const size_t end = i + 1 < count ? text->clusters[i + 1] : text->length;
    while (at < end && n < GFNT_PDF_TOUNICODE_MAX_CODEPOINTS) {
      characters[n++] = next_character(text->text, &at);
    }
    bool same = false;
    if (at == end) {
      result = say(document, font, glyphs[i].id, characters, n, &same);
    }
    *plain = same;
  }
  return result;
}

void gpdfw_actual_text(Gpdfw_Buffer * buffer, const GSHSCENE_Run_Text * text) {
  char hex[16];
  size_t at = 0;
  gpdfw_text(buffer, "/Span <</ActualText <FEFF");
  while (at < text->length) {
    uint32_t c = next_character(text->text, &at);
    if (c > 0xFFFF) {
      c -= 0x10000;
      snprintf(hex, sizeof hex, "%04X%04X", (unsigned)(0xD800 + (c >> 10)),
          (unsigned)(0xDC00 + (c & 0x3FF)));
    } else {
      snprintf(hex, sizeof hex, "%04X", (unsigned)c);
    }
    gpdfw_text(buffer, hex);
  }
  gpdfw_text(buffer, ">>> BDC\n");
}

/* ---- Building ----------------------------------------------------------- */

static GSHSCENE_Result integer(
    Gpdfw_Document * document, int64_t value, const GPDF_Object ** out) {
  return gpdfw_result(
      gpdf_object_new_integer(document->arena, value, out));
}

static GSHSCENE_Result reference(
    Gpdfw_Document * document, GPDF_Ref ref, const GPDF_Object ** out) {
  return gpdfw_result(
      gpdf_object_new_reference(document->arena, ref, out));
}

/* A length in the font's units, in the thousandths of an em a PDF counts. */
static GSHSCENE_Result scaled(Gpdfw_Document * document,
    const Gpdfw_Font * font, double value, const GPDF_Object ** out) {
  return integer(document,
      (int64_t)(value * 1000.0 / font->units + (value < 0 ? -0.5 : 0.5)),
      out);
}

/* The subset's name: six letters of what is in it, and the font's own. */
static void subset_name(
    Gpdfw_Document * document, const Gpdfw_Font * font, char name[72]) {
  uint64_t hash = UINT64_C(1469598103934665603);
  for (uint32_t i = 0; i < font->glyph_count; i++) {
    if (font->glyphs[i].used) {
      hash = (hash ^ i) * UINT64_C(1099511628211);
    }
  }
  for (size_t i = 0; i < 6; i++, hash /= 26) {
    name[i] = (char)('A' + hash % 26);
  }
  name[6] = '+';
  const size_t start = font->whole ? 0 : 7;
  size_t at = start;
  char * own = NULL;
  GFNT_Error error;
  if (gfnt_face_name(font->face, 6, 0, document->allocator, &own, NULL,
          &error) == GFNT_OK) {
    for (const char * c = own; *c && at < 70; c++) {
      if (*c > ' ' && *c < 127 && !strchr("()<>[]{}/%#", *c)) {
        name[at++] = *c;
      }
    }
    gfnt_name_free(document->allocator, own);
  }
  if (at == start) {
    memcpy(name + at, "Font", 4);
    at += 4;
  }
  name[at] = 0;
}

/* A glyph's advance in the program's units, 0 where it states none. */
static double own_advance(const Gpdfw_Font * font, uint32_t glyph) {
  int32_t advance = 0;
  GFNT_CharstringMetrics metrics;
  GFNT_Error error;
  if (gfnt_face_glyph_advance(font->face, glyph, NULL, &advance, &error) ==
      GFNT_OK) {
    return advance;
  }
  /* A bare CFF states advances in its charstrings. */
  memset(&metrics, 0, sizeof metrics);
  if (gfnt_face_glyph_charstring_metrics(
          font->face, glyph, &metrics, &error) != GFNT_OK) {
    return 0;
  }
  return metrics.width / 65536.0;
}

/* `W`: each used glyph's code and advance, in the codes' order. */
static GSHSCENE_Result widths(Gpdfw_Document * document,
    const Gpdfw_Font * font, const uint32_t * glyph_of_code, uint32_t codes,
    size_t used, const GPDF_Object ** out) {
  const GPDF_Allocator * a = document->allocator;
  const GPDF_Object ** items =
      a->malloc_fn(a->ctx, (used ? used : 1) * 2 * sizeof *items);
  if (!items) {
    return GSHSCENE_ERR_OOM;
  }
  GSHSCENE_Result result = GSHSCENE_OK;
  size_t n = 0;
  for (uint32_t code = 0; result == GSHSCENE_OK && code < codes; code++) {
    const uint32_t glyph = glyph_of_code[code];
    if (glyph == UINT32_MAX) {
      continue;
    }
    const double advance = own_advance(font, glyph);
    const GPDF_Object * width = NULL;
    result = integer(document, code, &items[n]);
    if (result == GSHSCENE_OK) {
      result = scaled(document, font, advance, &width);
    }
    if (result == GSHSCENE_OK) {
      result = gpdfw_result(
          gpdf_object_new_array(document->arena, &width, 1, &items[n + 1]));
    }
    n += 2;
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_array(document->arena, items, n, out));
  }
  a->free_fn(a->ctx, items);
  return result;
}

static GSHSCENE_Result set_dictionary(Gpdfw_Document * document, GPDF_Ref ref,
    const char * const * keys, const GPDF_Object * const * values,
    size_t count) {
  const GPDF_Object * object = NULL;
  GSHSCENE_Result result =
      gpdfw_dictionary(document, keys, values, count, &object);
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_doc_set(document->doc, ref, object));
  }
  return result;
}

static GSHSCENE_Result set_stream(Gpdfw_Document * document, GPDF_Ref ref,
    const char * const * keys, const GPDF_Object * const * values,
    size_t count, const void * data, size_t length) {
  const GPDF_Object * dictionary = NULL;
  const GPDF_Object * stream = NULL;
  GSHSCENE_Result result =
      gpdfw_dictionary(document, keys, values, count, &dictionary);
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_stream(
        document->arena, dictionary, data, length, &stream));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_doc_set(document->doc, ref, stream));
  }
  return result;
}

/* PDF/A-1 asks a Type 1 subset, which a program from a PDF file often is, for
 * the names of all its glyphs. */
static GSHSCENE_Result char_set(Gpdfw_Document * document,
    const Gpdfw_Font * font, const GPDF_Object ** out) {
  Gpdfw_Buffer names = {0};
  names.allocator = document->allocator;
  names.limit = SIZE_MAX;
  GSHSCENE_Result result = GSHSCENE_OK;
  for (uint32_t glyph = 0; result == GSHSCENE_OK && glyph < font->glyph_count;
       glyph++) {
    char * name = NULL;
    GFNT_Error error;
    result = font_result(gfnt_face_glyph_name(
        font->face, glyph, document->allocator, &name, NULL, &error));
    if (result == GSHSCENE_OK && strcmp(name, ".notdef") != 0) {
      gpdfw_text(&names, "/");
      gpdfw_text(&names, name);
    }
    gfnt_glyph_name_free(document->allocator, name);
  }
  if (result == GSHSCENE_OK) {
    result = names.failed;
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_string(
        document->arena, (const char *)names.data, names.length, out));
  }
  gpdfw_free(&names);
  return result;
}

static GSHSCENE_Result descriptor(Gpdfw_Document * document,
    const Gpdfw_Font * font, const GPDF_Object * name) {
  const GFNT_Head * head = NULL;
  const GFNT_Os2 * os2 = NULL;
  const GFNT_Post * post = NULL;
  const GFNT_Hhea * hhea = NULL;
  GFNT_Error error;
  const GPDF_Object * values[9] = {0};
  const GPDF_Object * box[4] = {0};
  static const char * const keys[9] = {"Type", "FontName", "Flags",
      "FontBBox", "ItalicAngle", "Ascent", "Descent", "CapHeight", "StemV"};

  (void)gfnt_face_head(font->face, &head, &error);
  (void)gfnt_face_os2(font->face, &os2, &error);
  (void)gfnt_face_post(font->face, &post, &error);
  (void)gfnt_face_hhea(font->face, &hhea, &error);
  const double ascent = hhea ? hhea->ascender : 0.8 * font->units;
  const double descent = hhea ? hhea->descender : -0.2 * font->units;
  const double cap = os2 && os2->cap_height ? os2->cap_height : ascent;
  const double corners[4] = {head ? head->x_min : 0,
      head ? head->y_min : descent, head ? head->x_max : font->units,
      head ? head->y_max : ascent};

  GSHSCENE_Result result = gpdfw_name(document, "FontDescriptor", &values[0]);
  values[1] = name;
  if (result == GSHSCENE_OK) {
    result = integer(document, 4, &values[2]); /* Symbolic. */
  }
  for (int i = 0; result == GSHSCENE_OK && i < 4; i++) {
    result = scaled(document, font, corners[i], &box[i]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_array(document->arena, box, 4, &values[3]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_real(document->arena,
        post ? post->italic_angle / 65536.0 : 0.0, &values[4]));
  }
  if (result == GSHSCENE_OK) {
    result = scaled(document, font, ascent, &values[5]);
  }
  if (result == GSHSCENE_OK) {
    result = scaled(document, font, descent, &values[6]);
  }
  if (result == GSHSCENE_OK) {
    result = scaled(document, font, cap, &values[7]);
  }
  if (result == GSHSCENE_OK) {
    result = integer(document, 80, &values[8]);
  }
  /* The program's key follows its kind. */
  const char * all[11];
  const GPDF_Object * with[11];
  memcpy(all, keys, sizeof keys);
  memcpy(with, values, sizeof values);
  all[9] = font->type1 ? "FontFile"
      : font->truetype ? "FontFile2" : "FontFile3";
  if (result == GSHSCENE_OK) {
    result = reference(document, font->refs[PROGRAM], &with[9]);
  }
  size_t entries = 10;
  if (result == GSHSCENE_OK && font->type1 &&
      gpdfw_part_one(document->conformance)) {
    all[10] = "CharSet";
    result = char_set(document, font, &with[10]);
    entries = 11;
  }
  else if (result == GSHSCENE_OK && gpdfw_part_one(document->conformance)) {
    all[10] = "CIDSet";
    result = reference(document, font->refs[CIDSET], &with[10]);
    entries = 11;
  }
  if (result == GSHSCENE_OK) {
    result = set_dictionary(
        document, font->refs[DESCRIPTOR], all, with, entries);
  }
  return result;
}

static uint32_t be32(const uint8_t * p) {
  return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 |
      p[3];
}

/* The table `tag` of an sfnt, or NULL. */
static const uint8_t * sfnt_table(
    const uint8_t * bytes, size_t length, const char * tag, size_t * size) {
  const size_t count =
      length < 12 ? 0 : (size_t)bytes[4] << 8 | bytes[5];
  for (size_t i = 0; i < count && 12 + 16 * (i + 1) <= length; i++) {
    const uint8_t * record = bytes + 12 + 16 * i;
    const size_t offset = be32(record + 8);
    *size = be32(record + 12);
    if (!memcmp(record, tag, 4) && offset <= length &&
        *size <= length - offset) {
      return bytes + offset;
    }
  }
  return NULL;
}

/* PDF/A-1 asks a subset for the set of its CIDs: that of every glyph the
 * program has, an empty one too. */
static GSHSCENE_Result cid_set(Gpdfw_Document * document,
    const Gpdfw_Font * font, const uint8_t * bytes, size_t length) {
  size_t size = 0;
  const uint8_t * maxp = sfnt_table(bytes, length, "maxp", &size);
  uint32_t glyphs = maxp && size >= 6 ? (uint32_t)maxp[4] << 8 | maxp[5]
                                      : font->glyph_count;
  /* A damaged program's own count may pass what the face said. */
  glyphs = glyphs < font->glyph_count ? glyphs : font->glyph_count;
  uint8_t set[8192] = {0};
  uint32_t end = 0;
  for (uint32_t glyph = 0; glyph < glyphs; glyph++) {
    const uint32_t cid = gpdfw_font_code(font, glyph);
    set[cid / 8] |= (uint8_t)(0x80 >> cid % 8);
    end = cid >= end ? cid + 1 : end;
  }
  return set_stream(
      document, font->refs[CIDSET], NULL, NULL, 0, set, (end + 7) / 8);
}

static GSHSCENE_Result program(Gpdfw_Document * document,
    Gpdfw_Font * font, const uint32_t * kept, size_t count) {
  GFNT_SubsetOptions options;
  GFNT_Blob * subset = NULL;
  GFNT_Error error;
  gfnt_subset_options_init(&options);
  options.glyphs = kept;
  options.glyph_count = count;
  options.retain_gids = true;
  options.no_gsub_closure = true;
  options.drop_layout = true;
  GSHSCENE_Result result = font->bare ? GSHSCENE_ERR_REFUSED
      : font_result(gfnt_subset(font->face, &options, NULL,
            document->allocator, &subset, &error));
  const uint8_t * bytes = gfnt_blob_data(font->blob);
  size_t length = gfnt_blob_size(font->blob);
  /* A damaged program may refuse for some glyph that is wanted.  The whole of
   * it then goes in, as it stood in whatever it came from; a collection has
   * no one program to put. */
  font->whole = result == GSHSCENE_ERR_REFUSED &&
      !(length >= 4 && !memcmp(bytes, "ttcf", 4));
  if (result == GSHSCENE_OK) {
    bytes = gfnt_blob_data(subset);
    length = gfnt_blob_size(subset);
  } else if (!font->whole) {
    return result;
  }
  const GPDF_Object * value = NULL;
  const char * key = font->truetype ? "Length1" : "Subtype";
  const char * kind = font->bare ? "CIDFontType0C" : "OpenType";
  result = gpdfw_part_one(document->conformance)
      ? cid_set(document, font, bytes, length)
      : GSHSCENE_OK;
  /* PDF 1.4, part 1's, has CFF bare and not in an OpenType wrapper. */
  if (!font->truetype && gpdfw_part_one(document->conformance)) {
    size_t size = 0;
    const uint8_t * table = sfnt_table(bytes, length, "CFF ", &size);
    if (table) {
      bytes = table;
      length = size;
      kind = "CIDFontType0C";
    }
  }
  if (result == GSHSCENE_OK) {
    result = font->truetype ? integer(document, (int64_t)length, &value)
                            : gpdfw_name(document, kind, &value);
  }
  if (result == GSHSCENE_OK) {
    result = set_stream(document, font->refs[PROGRAM], &key, &value, 1,
        bytes, length);
  }
  gfnt_blob_destroy(subset);
  return result;
}

static GSHSCENE_Result to_unicode(Gpdfw_Document * document,
    const Gpdfw_Font * font, const uint32_t * glyph_of_code, uint32_t codes,
    size_t used) {
  const GPDF_Allocator * a = document->allocator;
  GFNT_PdfToUnicodeEntry * entries =
      a->malloc_fn(a->ctx, (used ? used : 1) * sizeof *entries);
  if (!entries) {
    return GSHSCENE_ERR_OOM;
  }
  size_t n = 0;
  for (uint32_t code = 0; code < codes; code++) {
    const uint32_t glyph = glyph_of_code[code];
    if (glyph != UINT32_MAX && mapped(font, &font->glyphs[glyph])) {
      entries[n].code = code;
      entries[n].codepoints = font->pool + font->glyphs[glyph].start;
      entries[n].count = font->glyphs[glyph].count;
      n++;
    }
  }
  GFNT_Blob * map = NULL;
  GFNT_Error error;
  GSHSCENE_Result result = font_result(
      gfnt_pdf_tounicode(entries, n, 2, NULL, a, &map, &error));
  if (result == GSHSCENE_OK) {
    result = set_stream(document, font->refs[TOUNICODE], NULL, NULL, 0,
        gfnt_blob_data(map), gfnt_blob_size(map));
  }
  gfnt_blob_destroy(map);
  a->free_fn(a->ctx, entries);
  return result;
}

static GSHSCENE_Result dictionaries(Gpdfw_Document * document,
    const Gpdfw_Font * font, const uint32_t * glyph_of_code, uint32_t codes,
    size_t used) {
  char name[72];
  const GPDF_Object * base = NULL;
  subset_name(document, font, name);
  GSHSCENE_Result result = gpdfw_name(document, name, &base);

  static const char * const system_keys[3] = {
      "Registry", "Ordering", "Supplement"};
  const GPDF_Object * system[3] = {0};
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_string(
        document->arena, "Adobe", 5, &system[0]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_string(
        document->arena, "Identity", 8, &system[1]));
  }
  if (result == GSHSCENE_OK) {
    result = integer(document, 0, &system[2]);
  }

  static const char * const child_keys[7] = {"Type", "Subtype", "BaseFont",
      "CIDSystemInfo", "FontDescriptor", "W", "CIDToGIDMap"};
  const GPDF_Object * child[7] = {0};
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "Font", &child[0]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document,
        font->truetype ? "CIDFontType2" : "CIDFontType0", &child[1]);
  }
  child[2] = base;
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(
        document, system_keys, system, 3, &child[3]);
  }
  if (result == GSHSCENE_OK) {
    result = reference(document, font->refs[DESCRIPTOR], &child[4]);
  }
  if (result == GSHSCENE_OK) {
    result = widths(
        document, font, glyph_of_code, codes, used, &child[5]);
  }
  if (result == GSHSCENE_OK && font->truetype) {
    result = gpdfw_name(document, "Identity", &child[6]);
  }
  if (result == GSHSCENE_OK) {
    result = set_dictionary(document, font->refs[DESCENDANT], child_keys,
        child, font->truetype ? 7 : 6);
  }

  static const char * const keys[6] = {"Type", "Subtype", "BaseFont",
      "Encoding", "DescendantFonts", "ToUnicode"};
  const GPDF_Object * values[6] = {0};
  const GPDF_Object * descendant = NULL;
  values[0] = child[0];
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "Type0", &values[1]);
  }
  values[2] = base;
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "Identity-H", &values[3]);
  }
  if (result == GSHSCENE_OK) {
    result = reference(document, font->refs[DESCENDANT], &descendant);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_array(
        document->arena, &descendant, 1, &values[4]));
  }
  if (result == GSHSCENE_OK) {
    result = reference(document, font->refs[TOUNICODE], &values[5]);
  }
  if (result == GSHSCENE_OK) {
    result =
        set_dictionary(document, font->refs[TYPE0], keys, values, 6);
  }
  if (result == GSHSCENE_OK) {
    result = descriptor(document, font, base);
  }
  return result;
}

/* The PFB's three segments as the stream of `FontFile`, with their lengths. */
static GSHSCENE_Result type1_program(
    Gpdfw_Document * document, const Gpdfw_Font * font) {
  const GPDF_Allocator * a = document->allocator;
  const uint8_t * pfb = gfnt_blob_data(font->type1);
  const size_t size = gfnt_blob_size(font->type1);
  static const char * const keys[3] = {"Length1", "Length2", "Length3"};
  size_t lengths[3] = {0, 0, 0};
  uint8_t * bytes = a->malloc_fn(a->ctx, size ? size : 1);
  if (!bytes) {
    return GSHSCENE_ERR_OOM;
  }
  size_t at = 0;
  size_t length = 0;
  int part = 0;
  /* Each segment is 0x80, its kind (1 text, 2 binary, 3 the end) and its
   * length; adjoining segments of a kind are one part. */
  while (size - at >= 6 && pfb[at] == 0x80 && pfb[at + 1] != 3) {
    const size_t segment = (size_t)pfb[at + 2] | (size_t)pfb[at + 3] << 8 |
        (size_t)pfb[at + 4] << 16 | (size_t)pfb[at + 5] << 24;
    const bool binary = pfb[at + 1] == 2;
    at += 6;
    if (segment > size - at) {
      break;
    }
    part = binary ? 1 : part ? 2 : 0;
    memcpy(bytes + length, pfb + at, segment);
    lengths[part] += segment;
    length += segment;
    at += segment;
  }
  const GPDF_Object * values[3] = {0};
  GSHSCENE_Result result = GSHSCENE_OK;
  for (int i = 0; result == GSHSCENE_OK && i < 3; i++) {
    result = integer(document, (int64_t)lengths[i], &values[i]);
  }
  if (result == GSHSCENE_OK) {
    result = set_stream(
        document, font->refs[PROGRAM], keys, values, 3, bytes, length);
  }
  a->free_fn(a->ctx, bytes);
  return result;
}

/* The simple font of the codes from `first`, `count` of them. */
static GSHSCENE_Result type1_font(Gpdfw_Document * document,
    const Gpdfw_Font * font, const GPDF_Object * name, uint32_t first,
    uint32_t count, GPDF_Ref ref, GPDF_Ref map_ref) {
  const GPDF_Allocator * a = document->allocator;
  const GPDF_Object * widths[SIMPLE_CODES];
  const GPDF_Object * differences[SIMPLE_CODES + 1];
  GFNT_PdfToUnicodeEntry entries[SIMPLE_CODES];
  size_t mapped_count = 0;
  GSHSCENE_Result result = integer(document, 0, &differences[0]);
  for (uint32_t code = 0; result == GSHSCENE_OK && code < count; code++) {
    const uint32_t glyph = font->drawn[first + code];
    char * own = NULL;
    GFNT_Error error;
    result = scaled(document, font, own_advance(font, glyph), &widths[code]);
    if (result == GSHSCENE_OK) {
      result = font_result(gfnt_face_glyph_name(
          font->face, glyph, a, &own, NULL, &error));
    }
    if (result == GSHSCENE_OK) {
      result = gpdfw_name(document, own, &differences[code + 1]);
    }
    gfnt_glyph_name_free(a, own);
    if (mapped(font, &font->glyphs[glyph])) {
      entries[mapped_count].code = code;
      entries[mapped_count].codepoints = font->pool + font->glyphs[glyph].start;
      entries[mapped_count].count = font->glyphs[glyph].count;
      mapped_count++;
    }
  }
  static const char * const encoding_keys[2] = {"Type", "Differences"};
  const GPDF_Object * encoding[2] = {0};
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "Encoding", &encoding[0]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_array(
        document->arena, differences, count + 1, &encoding[1]));
  }
  static const char * const keys[9] = {"Type", "Subtype", "BaseFont",
      "FirstChar", "LastChar", "Widths", "Encoding", "FontDescriptor",
      "ToUnicode"};
  const GPDF_Object * values[9] = {0};
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "Font", &values[0]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "Type1", &values[1]);
  }
  values[2] = name;
  if (result == GSHSCENE_OK) {
    result = integer(document, 0, &values[3]);
  }
  if (result == GSHSCENE_OK) {
    result = integer(document, (int64_t)count - 1, &values[4]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_array(
        document->arena, widths, count, &values[5]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(
        document, encoding_keys, encoding, 2, &values[6]);
  }
  if (result == GSHSCENE_OK) {
    result = reference(document, font->refs[DESCRIPTOR], &values[7]);
  }
  if (result == GSHSCENE_OK) {
    result = reference(document, map_ref, &values[8]);
  }
  if (result == GSHSCENE_OK) {
    result = set_dictionary(document, ref, keys, values, 9);
  }
  GFNT_Blob * map = NULL;
  GFNT_Error error;
  if (result == GSHSCENE_OK) {
    result = font_result(gfnt_pdf_tounicode(
        entries, mapped_count, 1, NULL, a, &map, &error));
  }
  if (result == GSHSCENE_OK) {
    result = set_stream(document, map_ref, NULL, NULL, 0,
        gfnt_blob_data(map), gfnt_blob_size(map));
  }
  gfnt_blob_destroy(map);
  return result;
}

static GSHSCENE_Result type1_build(
    Gpdfw_Document * document, const Gpdfw_Font * font) {
  char name[72];
  const GPDF_Object * base = NULL;
  subset_name(document, font, name);
  GSHSCENE_Result result = gpdfw_name(document, name, &base);
  if (result == GSHSCENE_OK) {
    result = type1_program(document, font);
  }
  if (result == GSHSCENE_OK) {
    result = descriptor(document, font, base);
  }
  for (uint32_t first = 0; result == GSHSCENE_OK && first < font->coded;
       first += SIMPLE_CODES) {
    const uint32_t part = first / SIMPLE_CODES;
    const uint32_t left = font->coded - first;
    result = type1_font(document, font, base, first,
        left < SIMPLE_CODES ? left : SIMPLE_CODES,
        part ? font->more[part - 1][0] : font->refs[TYPE0],
        part ? font->more[part - 1][1] : font->refs[TOUNICODE]);
  }
  return result;
}

static GSHSCENE_Result build(Gpdfw_Document * document, Gpdfw_Font * font) {
  if (font->type1) {
    return type1_build(document, font);
  }
  const GPDF_Allocator * a = document->allocator;
  uint32_t * glyph_of_code =
      a->malloc_fn(a->ctx, 0x10000 * sizeof *glyph_of_code);
  uint32_t * kept =
      a->malloc_fn(a->ctx, font->glyph_count * sizeof *kept);
  if (!glyph_of_code || !kept) {
    a->free_fn(a->ctx, glyph_of_code);
    a->free_fn(a->ctx, kept);
    return GSHSCENE_ERR_OOM;
  }
  memset(glyph_of_code, 0xFF, 0x10000 * sizeof *glyph_of_code);
  uint32_t codes = 0;
  size_t used = 0;
  for (uint32_t glyph = 0; glyph < font->glyph_count; glyph++) {
    if (font->glyphs[glyph].used) {
      const uint32_t code = gpdfw_font_code(font, glyph);
      glyph_of_code[code] = glyph;
      codes = code >= codes ? code + 1 : codes;
      kept[used++] = glyph;
    }
  }
  GSHSCENE_Result result = program(document, font, kept, used);
  if (result == GSHSCENE_OK) {
    result = to_unicode(document, font, glyph_of_code, codes, used);
  }
  if (result == GSHSCENE_OK) {
    result = dictionaries(document, font, glyph_of_code, codes, used);
  }
  a->free_fn(a->ctx, glyph_of_code);
  a->free_fn(a->ctx, kept);
  return result;
}

/* The dictionary of one blank font, its `ToUnicode` and its glyphs. */
static GSHSCENE_Result blank_build(Gpdfw_Document * document, size_t font) {
  const GPDF_Allocator * a = document->allocator;
  Gpdfw_Blank * blank = document->blank;
  const size_t first = font * BLANK_CODES;
  const size_t n = blank->count - first < BLANK_CODES ? blank->count - first
                                                      : BLANK_CODES;
  const GPDF_Object * widths[BLANK_CODES];
  const GPDF_Object * differences[BLANK_CODES + 1];
  const GPDF_Object * proc_keys[BLANK_CODES];
  const GPDF_Object * glyphs[BLANK_CODES];
  GFNT_PdfToUnicodeEntry entries[BLANK_CODES];
  size_t procs = 0;
  GSHSCENE_Result result = integer(document, 0, &differences[0]);
  for (size_t i = 0; result == GSHSCENE_OK && i < n; i++) {
    const Word * word = &blank->words[first + i];
    char name[16];
    snprintf(name, sizeof name, "g%u", (unsigned)word->width);
    result = integer(document, word->width, &widths[i]);
    if (result == GSHSCENE_OK) {
      result = gpdfw_name(document, name, &differences[i + 1]);
    }
    entries[i].code = (uint32_t)i;
    entries[i].codepoints = blank->pool + word->start;
    entries[i].count = word->count;
    /* One glyph of each width. */
    bool met = false;
    for (size_t j = 0; j < i; j++) {
      met = met || blank->words[first + j].width == word->width;
    }
    if (result != GSHSCENE_OK || met) {
      continue;
    }
    char proc[32];
    const int length =
        snprintf(proc, sizeof proc, "%u 0 d0\n", (unsigned)word->width);
    result = set_stream(document, blank->procs[word->width], NULL, NULL, 0,
        proc, (size_t)length);
    proc_keys[procs] = differences[i + 1];
    if (result == GSHSCENE_OK) {
      result = reference(document, blank->procs[word->width], &glyphs[procs]);
    }
    procs++;
  }

  static const char * const all_keys[10] = {"Type", "Subtype", "FontBBox",
      "FontMatrix", "CharProcs", "Encoding", "FirstChar", "LastChar",
      "Widths", "ToUnicode"};
  static const char * const encoding_key[1] = {"Differences"};
  const GPDF_Object * values[10] = {0};
  const GPDF_Object * array = NULL;
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "Font", &values[0]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "Type3", &values[1]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_box(document, 0, -200, 1000, 800, &values[2]);
  }
  if (result == GSHSCENE_OK) {
    const GPDF_Object * matrix[6];
    static const double thousandth[6] = {0.001, 0, 0, 0.001, 0, 0};
    for (size_t i = 0; result == GSHSCENE_OK && i < 6; i++) {
      result = gpdfw_result(gpdf_object_new_real(
          document->arena, thousandth[i], &matrix[i]));
    }
    if (result == GSHSCENE_OK) {
      result = gpdfw_result(gpdf_object_new_array(
          document->arena, matrix, 6, &values[3]));
    }
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_dictionary(
        document->arena, proc_keys, glyphs, procs, &values[4]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_array(
        document->arena, differences, n + 1, &array));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, encoding_key, &array, 1, &values[5]);
  }
  if (result == GSHSCENE_OK) {
    result = integer(document, 0, &values[6]);
  }
  if (result == GSHSCENE_OK) {
    result = integer(document, (int64_t)n - 1, &values[7]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_array(document->arena, widths, n, &values[8]));
  }
  if (result == GSHSCENE_OK) {
    result = reference(document, blank->fonts[font][1], &values[9]);
  }
  if (result == GSHSCENE_OK) {
    result = set_dictionary(
        document, blank->fonts[font][0], all_keys, values, 10);
  }
  GFNT_Blob * map = NULL;
  GFNT_Error error;
  if (result == GSHSCENE_OK) {
    result = font_result(
        gfnt_pdf_tounicode(entries, n, 1, NULL, a, &map, &error));
  }
  if (result == GSHSCENE_OK) {
    result = set_stream(document, blank->fonts[font][1], NULL, NULL, 0,
        gfnt_blob_data(map), gfnt_blob_size(map));
  }
  gfnt_blob_destroy(map);
  return result;
}

GSHSCENE_Result gpdfw_fonts_finish(Gpdfw_Document * document) {
  GSHSCENE_Result result = GSHSCENE_OK;
  Gpdfw_Blank * blank = document->blank;
  if (blank && blank->changed) {
    for (size_t i = 0; result == GSHSCENE_OK && i * BLANK_CODES < blank->count;
         i++) {
      result = blank_build(document, i);
    }
    blank->changed = result != GSHSCENE_OK;
  }
  for (size_t i = 0; result == GSHSCENE_OK && i < document->font_count; i++) {
    Gpdfw_Font * font = document->fonts[i];
    if (font->face && font->changed) {
      result = build(document, font);
      font->changed = result != GSHSCENE_OK;
    }
  }
  return result;
}

/* Whether a glyph's text is what PDF/A's level U accepts: there, and with no
 * U+0000, U+FEFF or U+FFFE in it. */
static bool private_use(const Gpdfw_Font * font, const Glyph * glyph) {
  for (uint32_t i = 0; i < glyph->count; i++) {
    const uint32_t c = font->pool[glyph->start + i];
    if ((c >= 0xE000 && c <= 0xF8FF) || c >= 0xF0000) {
      return true;
    }
  }
  return false;
}

static bool mapped(const Gpdfw_Font * font, const Glyph * glyph) {
  for (uint32_t i = 0; i < glyph->count; i++) {
    const uint32_t c = font->pool[glyph->start + i];
    if (!c || c == 0xFEFF || c == 0xFFFE) {
      return false;
    }
  }
  return glyph->count > 0;
}

bool gpdfw_fonts_private(const Gpdfw_Document * document) {
  const Gpdfw_Blank * blank = document->blank;
  for (size_t i = 0; blank && i < blank->pool_count; i++) {
    if ((blank->pool[i] >= 0xE000 && blank->pool[i] <= 0xF8FF) ||
        blank->pool[i] >= 0xF0000) {
      return true;
    }
  }
  for (size_t i = 0; i < document->font_count; i++) {
    const Gpdfw_Font * font = document->fonts[i];
    for (uint32_t glyph = 0; font->face && glyph < font->glyph_count; glyph++) {
      if (font->glyphs[glyph].used && private_use(font, &font->glyphs[glyph])) {
        return true;
      }
    }
  }
  return false;
}

bool gpdfw_fonts_unmapped(const Gpdfw_Document * document) {
  for (size_t i = 0; i < document->font_count; i++) {
    const Gpdfw_Font * font = document->fonts[i];
    /* A font that could not be embedded has no glyphs to name. */
    for (uint32_t glyph = 0; font->face && glyph < font->glyph_count; glyph++) {
      if (font->glyphs[glyph].used && !mapped(font, &font->glyphs[glyph])) {
        return true;
      }
    }
  }
  return false;
}
