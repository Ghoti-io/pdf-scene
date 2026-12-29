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

#include "cmap.h"

#include <ghoti.io/pdf/filter.h>

#include <stdlib.h>
#include <string.h>

/* The most ranges kept: more than any CMap of Adobe's has. */
#define MOST_RANGES 100000
#define MOST_SPACES 64

typedef struct Range {
  uint32_t low;
  uint32_t high;
  uint32_t cid;
  uint32_t order; /* A later definition overrides an earlier one. */
  uint8_t width;
  uint8_t notdef; /* Every code of the range is `cid`. */
} Range;

typedef struct Space {
  uint8_t low[4];
  uint8_t high[4];
  uint8_t width;
} Space;

struct gpdfscene_Cmap {
  Space spaces[MOST_SPACES];
  size_t space_count;
  Range * ranges;
  size_t count;
  size_t room;
  bool identity; /* Two bytes, which are the CID. */
  bool vertical;
};

/* ---- Tokens ------------------------------------------------------------- */

typedef enum Kind { END, HEX, NUMBER, NAME, WORD, OTHER } Kind;

typedef struct Token {
  Kind kind;
  uint32_t value;  /* HEX, NUMBER. */
  unsigned width;  /* HEX: its bytes, 0 where it is not a code. */
  const uint8_t * text; /* NAME, WORD. */
  size_t length;
} Token;

typedef struct Scan {
  const uint8_t * data;
  size_t length;
  size_t at;
} Scan;

static bool space(uint8_t c) {
  return c == 0 || c == 9 || c == 10 || c == 12 || c == 13 || c == 32;
}

static bool delimiter(uint8_t c) {
  return space(c) || (c && strchr("()<>[]{}/%", c));
}

static int digit(uint8_t c) {
  return c >= '0' && c <= '9' ? c - '0'
      : c >= 'a' && c <= 'f'  ? c - 'a' + 10
      : c >= 'A' && c <= 'F'  ? c - 'A' + 10
                              : -1;
}

static Token next(Scan * s) {
  Token t = {END, 0, 0, NULL, 0};
  uint8_t c;
  for (;;) {
    while (s->at < s->length && space(s->data[s->at])) {
      s->at++;
    }
    if (s->at < s->length && s->data[s->at] == '%') {
      while (s->at < s->length && s->data[s->at] != '\n' &&
          s->data[s->at] != '\r') {
        s->at++;
      }
      continue;
    }
    break;
  }
  if (s->at >= s->length) {
    return t;
  }
  c = s->data[s->at++];
  t.kind = OTHER;
  if (c == '<' && s->at < s->length && s->data[s->at] != '<') {
    unsigned digits = 0;
    t.text = s->data + s->at;
    while (s->at < s->length && s->data[s->at] != '>') {
      int v = digit(s->data[s->at++]);
      if (v >= 0) {
        t.value = (t.value << 4) | (uint32_t)v;
        digits++;
      }
    }
    t.length = (size_t)(s->data + s->at - t.text);
    s->at += s->at < s->length;
    t.kind = HEX;
    t.width = digits && digits <= 8 ? (digits + 1) / 2 : 0;
    return t;
  }
  if (c == '(') {
    int depth = 1;
    while (s->at < s->length && depth) {
      uint8_t d = s->data[s->at++];
      if (d == '\\') {
        s->at += s->at < s->length;
      }
      else {
        depth += d == '(';
        depth -= d == ')';
      }
    }
    return t;
  }
  if (c != '/' && delimiter(c)) {
    s->at += (c == '<' || c == '>') && s->at < s->length &&
        s->data[s->at] == c;
    return t;
  }
  t.text = s->data + s->at - (c != '/');
  while (s->at < s->length && !delimiter(s->data[s->at])) {
    s->at++;
  }
  t.length = (size_t)(s->data + s->at - t.text);
  t.kind = c == '/' ? NAME : WORD;
  if (t.kind == WORD && digit(c) >= 0 && c <= '9') {
    size_t i;
    t.kind = NUMBER;
    for (i = 0; i < t.length && t.text[i] >= '0' && t.text[i] <= '9' &&
         t.value < 100000000;
         i++) {
      t.value = t.value * 10 + (uint32_t)(t.text[i] - '0');
    }
  }
  return t;
}

static bool is(const Token * t, const char * text) {
  return t->length == strlen(text) && memcmp(t->text, text, t->length) == 0;
}

/* ---- Reading ------------------------------------------------------------ */

static GPDFSCENE_Result add(const GPDF_Allocator * allocator,
    gpdfscene_Cmap * cmap, Range range) {
  if (cmap->count == cmap->room) {
    size_t room = cmap->room ? cmap->room * 2 : 64;
    Range * grown;
    if (cmap->count >= MOST_RANGES) {
      return GPDFSCENE_OK;
    }
    grown = allocator->realloc_fn(
        allocator->ctx, cmap->ranges, room * sizeof *grown);
    if (!grown) {
      return GPDFSCENE_ERR_OOM;
    }
    cmap->ranges = grown;
    cmap->room = room;
  }
  range.order = (uint32_t)cmap->count;
  cmap->ranges[cmap->count++] = range;
  return GPDFSCENE_OK;
}

static void add_space(gpdfscene_Cmap * cmap, Token low, Token high) {
  Space * s = &cmap->spaces[cmap->space_count];
  unsigned i;
  if (low.width != high.width || !low.width ||
      cmap->space_count == MOST_SPACES) {
    return;
  }
  s->width = (uint8_t)low.width;
  for (i = 0; i < low.width; i++) {
    unsigned shift = 8 * (low.width - 1 - i);
    s->low[i] = (uint8_t)(low.value >> shift);
    s->high[i] = (uint8_t)(high.value >> shift);
  }
  cmap->space_count++;
}

static int by_code(const void * a, const void * b) {
  const Range * x = a;
  const Range * y = b;
  if (x->width != y->width) {
    return x->width < y->width ? -1 : 1;
  }
  if (x->low != y->low) {
    return x->low < y->low ? -1 : 1;
  }
  return x->order < y->order ? -1 : 1;
}

/* The two bytes of the identity CMaps. */
static void identity(gpdfscene_Cmap * cmap) {
  cmap->identity = true;
  cmap->spaces[0] = (Space){{0, 0}, {0xFF, 0xFF}, 2};
  cmap->space_count = 1;
}

GPDFSCENE_Result gpdfscene_cmap_parse(const GPDF_Allocator * allocator,
    const uint8_t * data, size_t length, gpdfscene_Cmap ** out) {
  Scan scan = {data, length, 0};
  Token last[2] = {{END, 0, 0, NULL, 0}, {END, 0, 0, NULL, 0}};
  gpdfscene_Cmap * cmap =
      allocator->calloc_fn(allocator->ctx, 1, sizeof *cmap);
  GPDFSCENE_Result result = GPDFSCENE_OK;
  bool unread = false;

  *out = NULL;
  if (!cmap) {
    return GPDFSCENE_ERR_OOM;
  }
  while (result == GPDFSCENE_OK) {
    Token t = next(&scan);
    if (t.kind == END) {
      break;
    }
    if (t.kind == WORD && is(&t, "begincodespacerange")) {
      for (;;) {
        Token low = next(&scan);
        Token high;
        if (low.kind != HEX) {
          break;
        }
        high = next(&scan);
        if (high.kind != HEX) {
          break;
        }
        add_space(cmap, low, high);
      }
    }
    else if (t.kind == WORD &&
        (is(&t, "begincidrange") || is(&t, "beginnotdefrange") ||
            is(&t, "begincidchar") || is(&t, "beginnotdefchar"))) {
      const bool single = t.text[t.length - 1] == 'r';
      const bool notdef = t.text[5] == 'n';
      while (result == GPDFSCENE_OK) {
        Token low = next(&scan);
        Token high;
        Token cid;
        if (low.kind != HEX) {
          break;
        }
        high = single ? low : next(&scan);
        cid = next(&scan);
        if (high.kind != HEX || cid.kind != NUMBER) {
          break;
        }
        if (low.width && low.width == high.width && high.value >= low.value) {
          result = add(allocator, cmap,
              (Range){low.value, high.value, cid.value, 0,
                  (uint8_t)low.width, notdef});
        }
      }
    }
    else if (t.kind == WORD && is(&t, "usecmap")) {
      /* Only the identities can be built on until the others are here. */
      if (last[1].kind == NAME &&
          (is(&last[1], "Identity-H") || is(&last[1], "Identity-V"))) {
        identity(cmap);
      }
      else {
        unread = true;
      }
    }
    else if (t.kind == WORD && is(&t, "def") && last[0].kind == NAME &&
        is(&last[0], "WMode") && last[1].kind == NUMBER) {
      cmap->vertical = last[1].value == 1;
    }
    last[0] = last[1];
    last[1] = t;
  }
  if (result != GPDFSCENE_OK || unread || !cmap->space_count) {
    gpdfscene_cmap_destroy(allocator, cmap);
    return result;
  }
  if (cmap->count) {
    qsort(cmap->ranges, cmap->count, sizeof *cmap->ranges, by_code);
  }
  *out = cmap;
  return GPDFSCENE_OK;
}

GPDFSCENE_Result gpdfscene_cmap_load(GPDF_Doc * doc,
    const GPDF_Allocator * allocator, const GPDF_Object * encoding,
    gpdfscene_Cmap ** out) {
  const uint8_t * name = NULL;
  size_t length = 0;
  GPDF_Decoded data;
  GPDFSCENE_Result result;
  GPDF_Result read;

  *out = NULL;
  if (gpdf_object_name(encoding, &name, &length) == GPDF_OK) {
    gpdfscene_Cmap * cmap;
    if (length != 10 || memcmp(name, "Identity-", 9) != 0 ||
        (name[9] != 'H' && name[9] != 'V')) {
      return GPDFSCENE_OK;
    }
    cmap = allocator->calloc_fn(allocator->ctx, 1, sizeof *cmap);
    if (!cmap) {
      return GPDFSCENE_ERR_OOM;
    }
    identity(cmap);
    cmap->vertical = name[9] == 'V';
    *out = cmap;
    return GPDFSCENE_OK;
  }
  if (gpdf_object_type(encoding) != GPDF_OBJECT_STREAM) {
    return GPDFSCENE_OK;
  }
  read = gpdf_doc_stream_decode(doc, encoding, &data);
  if (read != GPDF_OK) {
    return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
  }
  result = gpdfscene_cmap_parse(allocator, data.data, data.length, out);
  gpdf_decoded_clear(&data, gpdf_doc_allocator(doc));
  return result;
}

uint32_t gpdfscene_cmap_next(const gpdfscene_Cmap * cmap,
    const uint8_t * bytes, size_t length, size_t * at, unsigned * width) {
  const size_t left = length - *at;
  unsigned shortest = 4;
  unsigned used = 0;
  uint32_t code = 0;
  unsigned n;
  unsigned i;
  size_t s;
  size_t low;
  size_t high;
  const Range * found = NULL;

  for (n = 1; n <= 4 && n <= left && !used; n++) {
    for (s = 0; s < cmap->space_count && !used; s++) {
      const Space * space_ = &cmap->spaces[s];
      if (space_->width != n) {
        continue;
      }
      for (i = 0; i < n; i++) {
        if (bytes[*at + i] < space_->low[i] ||
            bytes[*at + i] > space_->high[i]) {
          break;
        }
      }
      used = i == n ? n : 0;
    }
  }
  if (!used) {
    /* Outside every space (9.7.6.3): as many bytes are passed over as the
     * space that matches most of the leading bytes has, the shortest of
     * those; the shortest of all where none matches any. */
    unsigned most = 0;
    for (s = 0; s < cmap->space_count; s++) {
      const Space * space_ = &cmap->spaces[s];
      for (i = 0; i < space_->width && i < left &&
           bytes[*at + i] >= space_->low[i] &&
           bytes[*at + i] <= space_->high[i];
           i++) {
      }
      if (i > most || (i == most && space_->width < shortest)) {
        most = i;
        shortest = space_->width;
      }
    }
    *width = shortest < left ? shortest : (unsigned)left;
    *at += *width;
    return 0;
  }
  for (i = 0; i < used; i++) {
    code = (code << 8) | bytes[*at + i];
  }
  *at += used;
  *width = used;
  /* The last range that starts at or before the code, among its width's. */
  low = 0;
  high = cmap->count;
  while (low < high) {
    size_t middle = low + (high - low) / 2;
    const Range * r = &cmap->ranges[middle];
    if (r->width < used || (r->width == used && r->low <= code)) {
      low = middle + 1;
    }
    else {
      high = middle;
    }
  }
  if (low) {
    const Range * r = &cmap->ranges[low - 1];
    if (r->width == used && code >= r->low && code <= r->high) {
      found = r;
    }
  }
  if (found) {
    return found->notdef ? found->cid : found->cid + (code - found->low);
  }
  return cmap->identity ? code : 0;
}

bool gpdfscene_cmap_vertical(const gpdfscene_Cmap * cmap) {
  return cmap->vertical;
}

void gpdfscene_cmap_destroy(
    const GPDF_Allocator * allocator, gpdfscene_Cmap * cmap) {
  if (cmap) {
    if (cmap->ranges) {
      allocator->free_fn(allocator->ctx, cmap->ranges);
    }
    allocator->free_fn(allocator->ctx, cmap);
  }
}

/* ---- ToUnicode (9.10.3) -------------------------------------------------- */

typedef struct Meaning {
  uint32_t low;
  uint32_t high;
  uint32_t first; /* Of its UTF-16 units, */
  uint32_t count; /* the last of which rises along the range. */
  uint32_t order;
} Meaning;

struct gpdfscene_ToUnicode {
  Meaning * ranges;
  size_t count;
  size_t room;
  uint16_t * units;
  size_t unit_count;
  size_t unit_room;
};

/* The UTF-16 units a hex string writes, into `out`; how many. */
static size_t units_of(const Token * t, uint16_t * out, size_t most) {
  uint32_t unit = 0;
  unsigned digits = 0;
  size_t count = 0;
  size_t i;
  for (i = 0; i < t->length && count < most; i++) {
    const int v = digit(t->text[i]);
    if (v < 0) {
      continue;
    }
    unit = (unit << 4) | (uint32_t)v;
    if (++digits == 4) {
      out[count++] = (uint16_t)unit;
      unit = 0;
      digits = 0;
    }
  }
  /* A short string is one unit: <41> is what some writers put. */
  if (digits && !count && most) {
    out[count++] = (uint16_t)unit;
  }
  return count;
}

static GPDFSCENE_Result meaning(const GPDF_Allocator * allocator,
    gpdfscene_ToUnicode * map, uint32_t low, uint32_t high, const Token * to) {
  uint16_t units[2 * GPDFSCENE_MOST_CHARACTERS];
  const size_t n = units_of(to, units, sizeof units / sizeof units[0]);
  Meaning * one;

  if (!n || high < low || map->count >= MOST_RANGES) {
    return GPDFSCENE_OK;
  }
  if (map->count == map->room) {
    size_t room = map->room ? map->room * 2 : 64;
    Meaning * grown = allocator->realloc_fn(
        allocator->ctx, map->ranges, room * sizeof *grown);
    if (!grown) {
      return GPDFSCENE_ERR_OOM;
    }
    map->ranges = grown;
    map->room = room;
  }
  if (map->unit_room - map->unit_count < n) {
    size_t room = map->unit_room ? map->unit_room * 2 : 256;
    uint16_t * grown = allocator->realloc_fn(
        allocator->ctx, map->units, room * sizeof *grown);
    if (!grown) {
      return GPDFSCENE_ERR_OOM;
    }
    map->units = grown;
    map->unit_room = room;
  }
  one = &map->ranges[map->count];
  *one = (Meaning){low, high, (uint32_t)map->unit_count, (uint32_t)n,
      (uint32_t)map->count};
  map->count++;
  memcpy(map->units + map->unit_count, units, n * sizeof *units);
  map->unit_count += n;
  return GPDFSCENE_OK;
}

static int by_meaning(const void * a, const void * b) {
  const Meaning * x = a;
  const Meaning * y = b;
  if (x->low != y->low) {
    return x->low < y->low ? -1 : 1;
  }
  return x->order < y->order ? -1 : 1;
}

GPDFSCENE_Result gpdfscene_tounicode_parse(const GPDF_Allocator * allocator,
    const uint8_t * data, size_t length, gpdfscene_ToUnicode ** out) {
  Scan scan = {data, length, 0};
  gpdfscene_ToUnicode * map =
      allocator->calloc_fn(allocator->ctx, 1, sizeof *map);
  GPDFSCENE_Result result = GPDFSCENE_OK;

  *out = NULL;
  if (!map) {
    return GPDFSCENE_ERR_OOM;
  }
  while (result == GPDFSCENE_OK) {
    Token t = next(&scan);
    bool single;
    if (t.kind == END) {
      break;
    }
    if (t.kind != WORD ||
        (!is(&t, "beginbfchar") && !is(&t, "beginbfrange"))) {
      continue;
    }
    single = is(&t, "beginbfchar");
    while (result == GPDFSCENE_OK) {
      Token low = next(&scan);
      Token high;
      Token to;
      if (low.kind != HEX) {
        break;
      }
      high = single ? low : next(&scan);
      to = next(&scan);
      if (high.kind != HEX) {
        break;
      }
      if (to.kind == HEX) {
        result = meaning(allocator, map, low.value, high.value, &to);
      }
      else if (!single && to.kind == OTHER && scan.data[scan.at - 1] == '[') {
        /* One string for each code of the range. */
        uint32_t code = low.value;
        for (;;) {
          Token each = next(&scan);
          if (each.kind != HEX) {
            break;
          }
          if (result == GPDFSCENE_OK && code <= high.value) {
            result = meaning(allocator, map, code, code, &each);
            code++;
          }
        }
      }
    }
  }
  if (result != GPDFSCENE_OK || !map->count) {
    gpdfscene_tounicode_destroy(allocator, map);
    return result;
  }
  qsort(map->ranges, map->count, sizeof *map->ranges, by_meaning);
  *out = map;
  return GPDFSCENE_OK;
}

size_t gpdfscene_tounicode_lookup(
    const gpdfscene_ToUnicode * map, uint32_t code, uint32_t * out) {
  size_t low = 0;
  size_t high = map->count;
  const Meaning * m;
  size_t count = 0;
  size_t i;

  while (low < high) {
    size_t middle = low + (high - low) / 2;
    if (map->ranges[middle].low <= code) {
      low = middle + 1;
    }
    else {
      high = middle;
    }
  }
  if (!low || code > map->ranges[low - 1].high) {
    return 0;
  }
  m = &map->ranges[low - 1];
  for (i = 0; i < m->count && count < GPDFSCENE_MOST_CHARACTERS; i++) {
    uint32_t unit = map->units[m->first + i];
    if (i + 1 == m->count) {
      unit = (unit + (code - m->low)) & 0xFFFF;
    }
    if (unit >= 0xD800 && unit <= 0xDBFF && i + 1 < m->count) {
      uint32_t second = map->units[m->first + i + 1];
      if (i + 2 == m->count) {
        second = (second + (code - m->low)) & 0xFFFF;
      }
      if (second >= 0xDC00 && second <= 0xDFFF) {
        out[count++] = 0x10000 + ((unit - 0xD800) << 10) + (second - 0xDC00);
        i++;
        continue;
      }
    }
    out[count++] = unit >= 0xD800 && unit <= 0xDFFF ? 0xFFFD : unit;
  }
  return count;
}

void gpdfscene_tounicode_destroy(
    const GPDF_Allocator * allocator, gpdfscene_ToUnicode * map) {
  if (map) {
    if (map->ranges) {
      allocator->free_fn(allocator->ctx, map->ranges);
    }
    if (map->units) {
      allocator->free_fn(allocator->ctx, map->units);
    }
    allocator->free_fn(allocator->ctx, map);
  }
}
