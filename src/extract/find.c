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
 * Search and selection over a laid-out page.
 */

#include "layout.h"

#include <ghoti.io/math/math.h>
#include <ghoti.io/unicode/case.h>
#include <ghoti.io/unicode/norm.h>

#include <math.h>
#include <stdlib.h>

/* A code point as it is compared, and the bytes of the text it came from. */
typedef struct Unit {
  uint32_t c;
  size_t at;
  size_t end;
} Unit;

#define MOST_UNITS_A_CHARACTER 64

static bool white(uint32_t c) {
  return c == 0x20 || c == 0x09 || c == 0x0A || c == 0x0C || c == 0x0D ||
      (c >= 0x2000 && c <= 0x200B);
}

/* The next character of UTF-8 at `*at`; false where it is not UTF-8. */
static bool decode(
    const unsigned char * s, size_t length, size_t * at, uint32_t * out) {
  const unsigned char b = s[*at];
  const size_t n = b < 0x80 ? 1 : b >= 0xC2 && b < 0xE0 ? 2
      : b >= 0xE0 && b < 0xF0 ? 3 : b >= 0xF0 && b < 0xF5 ? 4 : 0;
  uint32_t c = n == 1 ? b : n ? b & (0x7Fu >> n) : 0;
  size_t i;
  if (!n || n > length - *at) {
    return false;
  }
  for (i = 1; i < n; i++) {
    if ((s[*at + i] & 0xC0) != 0x80) {
      return false;
    }
    c = (c << 6) | (s[*at + i] & 0x3F);
  }
  if ((n == 3 && (c < 0x800 || (c >= 0xD800 && c <= 0xDFFF))) ||
      (n == 4 && (c < 0x10000 || c > 0x10FFFF))) {
    return false;
  }
  *at += n;
  *out = c;
  return true;
}

/*
 * Make `s` into units: decomposed, folded unless case counts, white space one
 * space, soft hyphens gone.  `out` has room for MOST_UNITS_A_CHARACTER a byte,
 * or is NULL to count.  False where `s` is not UTF-8.
 */
static bool prepare(const char * s, size_t length, bool match_case,
    Unit * out, size_t * count) {
  size_t at = 0;
  size_t made = 0;
  uint32_t last = 0;

  while (at < length) {
    const size_t start = at;
    uint32_t c;
    uint32_t parts[MOST_UNITS_A_CHARACTER];
    uint32_t folded[MOST_UNITS_A_CHARACTER];
    const uint32_t * with = parts;
    size_t n = 0;
    size_t i;

    if (!decode((const unsigned char *)s, length, &at, &c)) {
      return false;
    }
    if (c == 0xAD) {
      continue;
    }
    if (guni_decompose(c, true, parts, MOST_UNITS_A_CHARACTER, &n) !=
        GUNI_OK) {
      parts[0] = c;
      n = 1;
    }
    if (!match_case) {
      size_t m = 0;
      if (guni_case_fold(parts, n, false, NULL, folded,
              MOST_UNITS_A_CHARACTER, &m) == GUNI_OK) {
        with = folded;
        n = m;
      }
    }
    for (i = 0; i < n; i++) {
      const uint32_t u = white(with[i]) ? 0x20 : with[i];
      if (u == 0x20 && last == 0x20) {
        if (out) {
          out[made - 1].end = at;
        }
        continue;
      }
      if (out) {
        out[made] = (Unit){u, start, at};
      }
      made++;
      last = u;
    }
  }
  *count = made;
  return true;
}

/* Whether the needle matches from unit `i`; `*last` gets the last one used. */
static bool matches(const char * text, const Unit * hay, size_t hay_count,
    const Unit * needle, size_t needle_count, size_t i, size_t * last) {
  size_t j = 0;
  while (j < needle_count) {
    bool divided;
    if (i >= hay_count) {
      return false;
    }
    /* A hyphen that ends a line, after a word's letters. */
    divided = (hay[i].c == '-' || hay[i].c == 0x2010) && i > 0 &&
        hay[i - 1].c != 0x20 && i + 1 < hay_count && hay[i + 1].c == 0x20 &&
        text[hay[i + 1].at] == '\n';
    if (hay[i].c == needle[j].c) {
      *last = i;
      j++;
      /* The line end after it may be left out as well. */
      i += divided && j < needle_count && needle[j].c != 0x20 ? 2 : 1;
    }
    else if (divided && j > 0) {
      i += 2;
    }
    else {
      return false;
    }
  }
  return true;
}

GPDFSCENE_Result gpdfscene_layout_find(const GPDFSCENE_Layout * layout,
    const char * needle, size_t length,
    const GPDFSCENE_Find_Options * options, size_t from, bool * found,
    size_t * start, size_t * end) {
  const bool match_case = options && options->match_case;
  const GPDF_Allocator * allocator;
  Unit * hay = NULL;
  Unit * sought = NULL;
  size_t hay_count = 0;
  size_t sought_count = 0;
  size_t i, last = 0;
  GPDFSCENE_Result result = GPDFSCENE_OK;

  if (!layout || !needle || !found || !start || !end) {
    return GPDFSCENE_ERR_INVALID;
  }
  *found = false;
  *start = *end = 0;
  if (!prepare(needle, length, match_case, NULL, &sought_count)) {
    return GPDFSCENE_ERR_INVALID;
  }
  (void)prepare(
      layout->utf8, layout->utf8_length, match_case, NULL, &hay_count);
  if (!sought_count || !hay_count) {
    return GPDFSCENE_OK;
  }
  allocator = layout->allocator;
  hay = allocator->calloc_fn(allocator->ctx, hay_count, sizeof *hay);
  sought = allocator->calloc_fn(allocator->ctx, sought_count, sizeof *sought);
  if (!hay || !sought) {
    result = GPDFSCENE_ERR_OOM;
  }
  else {
    (void)prepare(
        layout->utf8, layout->utf8_length, match_case, hay, &hay_count);
    (void)prepare(needle, length, match_case, sought, &sought_count);
    for (i = 0; i < hay_count; i++) {
      if (hay[i].at >= from && matches(layout->utf8, hay, hay_count, sought,
                                   sought_count, i, &last)) {
        *found = true;
        *start = hay[i].at;
        *end = hay[last].end;
        break;
      }
    }
  }
  if (hay) {
    allocator->free_fn(allocator->ctx, hay);
  }
  if (sought) {
    allocator->free_fn(allocator->ctx, sought);
  }
  return result;
}

/* A box in a line's frame: `u` along the baseline, `v` across it. */
typedef struct Box {
  double u0, v0, u1, v1;
} Box;

static void turning(const GPDFSCENE_Layout_Line * line, double * c, double * s) {
  const double angle = line->angle * 3.14159265358979323846 / 180;
  *c = gmath_cos(angle);
  *s = gmath_sin(angle);
}

static Box box_of(const double * quad, double c, double s) {
  Box box = {INFINITY, INFINITY, -INFINITY, -INFINITY};
  int k;
  for (k = 0; k < 4; k++) {
    const double u = c * quad[2 * k] + s * quad[2 * k + 1];
    const double v = c * quad[2 * k + 1] - s * quad[2 * k];
    box.u0 = gmath_fmin(box.u0, u);
    box.u1 = gmath_fmax(box.u1, u);
    box.v0 = gmath_fmin(box.v0, v);
    box.v1 = gmath_fmax(box.v1, v);
  }
  return box;
}

/* Corners as a glyph's: page space has y down, so `v1` is the bottom. */
static void put(Box box, double c, double s, double * quad) {
  const double u[4] = {box.u0, box.u0, box.u1, box.u1};
  const double v[4] = {box.v1, box.v0, box.v0, box.v1};
  int k;
  for (k = 0; k < 4; k++) {
    quad[2 * k] = c * u[k] - s * v[k];
    quad[2 * k + 1] = s * u[k] + c * v[k];
  }
}

size_t gpdfscene_layout_quads(const GPDFSCENE_Layout * layout, size_t from,
    size_t to, double (*quads)[8], size_t capacity) {
  size_t made = 0;
  size_t l, i;

  if (!layout) {
    return 0;
  }
  for (l = 0; l < layout->line_count; l++) {
    const GPDFSCENE_Layout_Line * line = &layout->lines[l];
    double c, s;
    Box run = {0, 0, 0, 0};
    bool open = false;

    turning(line, &c, &s);
    for (i = line->first; i < line->first + line->count; i++) {
      const GPDFSCENE_Layout_Item * item = &layout->items[i];
      Box box;
      double reach;
      if (item->at >= to || item->at + item->length <= from) {
        continue;
      }
      box = box_of(layout->text->glyphs[item->glyph].quad, c, s);
      reach = box.v1 - box.v0;
      /* A stretch ends where the next glyph is not beside it, as it may not
       * be among two directions of writing. */
      if (open && (box.u0 - run.u1 > reach || run.u0 - box.u1 > reach)) {
        if (made < capacity) {
          put(run, c, s, quads[made]);
        }
        made++;
        open = false;
      }
      if (!open) {
        run = box;
        open = true;
      }
      else {
        run.u0 = gmath_fmin(run.u0, box.u0);
        run.u1 = gmath_fmax(run.u1, box.u1);
        run.v0 = gmath_fmin(run.v0, box.v0);
        run.v1 = gmath_fmax(run.v1, box.v1);
      }
    }
    if (open) {
      if (made < capacity) {
        put(run, c, s, quads[made]);
      }
      made++;
    }
  }
  return made;
}

size_t gpdfscene_layout_offset_at(
    const GPDFSCENE_Layout * layout, double x, double y) {
  const GPDFSCENE_Layout_Line * nearest = NULL;
  double best = INFINITY;
  size_t offset = 0;
  size_t l, i;

  if (!layout) {
    return 0;
  }
  /* The nearest glyph says which line. */
  for (l = 0; l < layout->line_count; l++) {
    const GPDFSCENE_Layout_Line * line = &layout->lines[l];
    double c, s;
    turning(line, &c, &s);
    for (i = line->first; i < line->first + line->count; i++) {
      const Box b = box_of(
          layout->text->glyphs[layout->items[i].glyph].quad, c, s);
      const double u = c * x + s * y;
      const double v = c * y - s * x;
      const double du = gmath_fmax(0, gmath_fmax(b.u0 - u, u - b.u1));
      const double dv = gmath_fmax(0, gmath_fmax(b.v0 - v, v - b.v1));
      /* Across lines counts for more than along one. */
      const double distance = du + 4 * dv;
      if (distance < best) {
        best = distance;
        nearest = line;
        offset = layout->items[i].at;
        if ((u > (b.u0 + b.u1) / 2) != line->right_to_left) {
          offset += layout->items[i].length;
        }
      }
    }
  }
  return nearest ? offset : 0;
}
