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

/* Which of two ranges holding one code has it: a CID over a notdef, then the
 * later definition. */
static bool over(const Range * x, const Range * y) {
  return x->notdef != y->notdef ? y->notdef : x->order > y->order;
}

/* The ranges holding the code being looked at, the one that has it on top. */
static void push(const Range ** heap, size_t * count, const Range * range) {
  size_t at = (*count)++;
  while (at && over(range, heap[(at - 1) / 2])) {
    heap[at] = heap[(at - 1) / 2];
    at = (at - 1) / 2;
  }
  heap[at] = range;
}

static void pop(const Range ** heap, size_t * count) {
  const Range * last = heap[--*count];
  size_t at = 0;
  size_t child;
  while ((child = 2 * at + 1) < *count) {
    if (child + 1 < *count && over(heap[child + 1], heap[child])) {
      child++;
    }
    if (!over(heap[child], last)) {
      break;
    }
    heap[at] = heap[child];
    at = child;
  }
  heap[at] = last;
}

/*
 * Cut the ranges, which may lie one over another, into ones that do not, in
 * the order of their codes, so that one search finds the range of a code.
 */
static GPDFSCENE_Result flatten(
    const GPDF_Allocator * allocator, gpdfscene_Cmap * cmap) {
  const Range * ranges = cmap->ranges;
  const size_t n = cmap->count;
  const Range ** heap;
  Range * apart;
  size_t held = 0;
  size_t made = 0;
  size_t next = 0;
  uint64_t at = 0;
  unsigned width = 0;

  if (!n) {
    return GPDFSCENE_OK;
  }
  qsort(cmap->ranges, n, sizeof *cmap->ranges, by_code);
  heap = allocator->malloc_fn(allocator->ctx, n * sizeof *heap);
  /* Each range starts one piece, and may leave one behind it. */
  apart = allocator->malloc_fn(allocator->ctx, 2 * n * sizeof *apart);
  if (!heap || !apart) {
    if (heap) {
      allocator->free_fn(allocator->ctx, (void *)heap);
    }
    if (apart) {
      allocator->free_fn(allocator->ctx, apart);
    }
    return GPDFSCENE_ERR_OOM;
  }
  while (next < n || held) {
    const Range * top;
    uint64_t end;
    Range piece;

    if (!held) {
      width = ranges[next].width;
      at = ranges[next].low;
    }
    while (next < n && ranges[next].width == width && ranges[next].low <= at) {
      push(heap, &held, &ranges[next++]);
    }
    while (held && heap[0]->high < at) {
      pop(heap, &held);
    }
    if (!held) {
      continue;
    }
    top = heap[0];
    end = top->high;
    if (next < n && ranges[next].width == width && ranges[next].low <= end) {
      end = (uint64_t)ranges[next].low - 1;
    }
    piece = *top;
    piece.low = (uint32_t)at;
    piece.high = (uint32_t)end;
    if (!piece.notdef) {
      piece.cid += piece.low - top->low;
    }
    apart[made++] = piece;
    at = end + 1;
  }
  allocator->free_fn(allocator->ctx, (void *)heap);
  allocator->free_fn(allocator->ctx, cmap->ranges);
  cmap->ranges = apart;
  cmap->count = made;
  cmap->room = 2 * n;
  return GPDFSCENE_OK;
}

/* The two bytes of the identity CMaps. */
static void identity(gpdfscene_Cmap * cmap) {
  cmap->identity = true;
  cmap->spaces[0] = (Space){{0, 0}, {0xFF, 0xFF}, 2};
  cmap->space_count = 1;
}

/* ---- The predefined ones ------------------------------------------------ */

/* How many maps may be built one on another. */
#define MOST_PARENTS 4

enum { PACK_CIDS = 0, PACK_TEXT = 1 };

static uint32_t word(const uint8_t * at) {
  return (uint32_t)at[0] | ((uint32_t)at[1] << 8) | ((uint32_t)at[2] << 16) |
      ((uint32_t)at[3] << 24);
}

/* The body of the entry named, of the kind asked for; NULL where the pack has
 * none, or does not hold what it says it does. */
static const uint8_t * entry_of(const gpdfscene_Pack * pack,
    const uint8_t * name, size_t length, uint32_t kind, size_t * size) {
  size_t low = 0;
  size_t high;

  if (!pack || !pack->data || pack->size < 12 ||
      memcmp(pack->data, "GPCM", 4) != 0 || word(pack->data + 4) != 1 ||
      word(pack->data + 8) > (pack->size - 12) / 20) {
    return NULL;
  }
  high = word(pack->data + 8);
  while (low < high) {
    const size_t middle = low + (high - low) / 2;
    const uint8_t * row = pack->data + 12 + 20 * middle;
    const size_t name_at = word(row);
    const size_t name_size = word(row + 4);
    const size_t body_at = word(row + 8);
    const size_t body_size = word(row + 12);
    int order;

    if (name_at > pack->size || name_size > pack->size - name_at ||
        body_at > pack->size || body_size > pack->size - body_at) {
      return NULL;
    }
    order = memcmp(pack->data + name_at, name,
        name_size < length ? name_size : length);
    if (!order) {
      order = name_size < length ? -1 : name_size > length;
    }
    if (!order) {
      if (word(row + 16) != kind) {
        return NULL;
      }
      *size = body_size;
      return pack->data + body_at;
    }
    if (order < 0) {
      low = middle + 1;
    }
    else {
      high = middle;
    }
  }
  return NULL;
}

typedef struct Body {
  const uint8_t * at;
  const uint8_t * end;
  bool damaged;
} Body;

static uint8_t byte(Body * body) {
  if (body->at == body->end) {
    body->damaged = true;
    return 0;
  }
  return *body->at++;
}

static uint64_t number_of(Body * body) {
  uint64_t value = 0;
  unsigned shift;
  for (shift = 0; shift < 35; shift += 7) {
    const uint8_t b = byte(body);
    value |= (uint64_t)(b & 0x7F) << shift;
    if (!(b & 0x80)) {
      return value;
    }
  }
  body->damaged = true;
  return 0;
}

static uint32_t count_of(Body * body) {
  return (uint32_t)number_of(body);
}

/* A zig-zag coded distance, added to `from`.  The distance between two codes
 * of four bytes takes a bit more than they do. */
static uint32_t after(Body * body, uint32_t from) {
  const uint64_t coded = number_of(body);
  const uint32_t distance = (uint32_t)(coded >> 1);
  return coded & 1 ? from - distance - 1 : from + distance;
}

/* Add to `cmap` the map named: what it builds on, then its own, which so
 * overrides.  `*read` is false where the map cannot be had whole. */
static GPDFSCENE_Result unpack(const GPDF_Allocator * allocator,
    gpdfscene_Cmap * cmap, const gpdfscene_Pack * pack, const uint8_t * name,
    size_t length, unsigned depth, bool * read) {
  GPDFSCENE_Result result = GPDFSCENE_OK;
  Body body = {NULL, NULL, false};
  const uint8_t * parent;
  uint32_t next_code = 0;
  uint32_t next_cid = 0;
  uint32_t n;
  size_t size = 0;
  uint8_t flags;
  uint8_t parent_length;

  *read = false;
  if (length == 10 && memcmp(name, "Identity-", 9) == 0 &&
      (name[9] == 'H' || name[9] == 'V')) {
    identity(cmap);
    cmap->vertical = name[9] == 'V';
    *read = true;
    return GPDFSCENE_OK;
  }
  body.at = entry_of(pack, name, length, PACK_CIDS, &size);
  if (!body.at || depth >= MOST_PARENTS) {
    return GPDFSCENE_OK;
  }
  body.end = body.at + size;
  flags = byte(&body);
  parent_length = byte(&body);
  if (body.damaged || parent_length > (size_t)(body.end - body.at)) {
    return GPDFSCENE_OK;
  }
  parent = body.at;
  body.at += parent_length;
  if (parent_length) {
    result = unpack(
        allocator, cmap, pack, parent, parent_length, depth + 1, read);
    if (result != GPDFSCENE_OK || !*read) {
      return result;
    }
    *read = false;
  }
  cmap->vertical = flags & 1;
  for (n = count_of(&body); n && !body.damaged; n--) {
    Space space = {{0}, {0}, 0};
    unsigned i;
    space.width = byte(&body);
    if (space.width < 1 || space.width > 4) {
      return GPDFSCENE_OK;
    }
    for (i = 0; i < space.width; i++) {
      space.low[i] = byte(&body);
    }
    for (i = 0; i < space.width; i++) {
      space.high[i] = byte(&body);
    }
    if (cmap->space_count < MOST_SPACES) {
      cmap->spaces[cmap->space_count++] = space;
    }
  }
  for (n = count_of(&body);
       n && !body.damaged && result == GPDFSCENE_OK; n--) {
    const uint8_t head = byte(&body);
    Range range = {0, 0, 0, 0, (uint8_t)((head & 3) + 1), (head & 4) != 0};
    range.low = after(&body, next_code);
    range.high = range.low + (head & 8 ? 0 : count_of(&body));
    range.cid = after(&body, next_cid);
    next_code = range.high + 1;
    next_cid = range.notdef ? range.cid : range.cid + range.high - range.low + 1;
    if (!body.damaged && range.high >= range.low) {
      result = add(allocator, cmap, range);
    }
  }
  *read = !body.damaged;
  return result;
}

GPDFSCENE_Result gpdfscene_cmap_named(const GPDF_Allocator * allocator,
    const gpdfscene_Pack * pack, const uint8_t * name, size_t length,
    gpdfscene_Cmap ** out) {
  gpdfscene_Cmap * cmap =
      allocator->calloc_fn(allocator->ctx, 1, sizeof *cmap);
  GPDFSCENE_Result result;
  bool read = false;

  *out = NULL;
  if (!cmap) {
    return GPDFSCENE_ERR_OOM;
  }
  result = unpack(allocator, cmap, pack, name, length, 0, &read);
  if (result != GPDFSCENE_OK || !read || !cmap->space_count) {
    gpdfscene_cmap_destroy(allocator, cmap);
    return result;
  }
  result = flatten(allocator, cmap);
  if (result != GPDFSCENE_OK) {
    gpdfscene_cmap_destroy(allocator, cmap);
    return result;
  }
  *out = cmap;
  return GPDFSCENE_OK;
}

GPDFSCENE_Result gpdfscene_collection_load(const GPDF_Allocator * allocator,
    const gpdfscene_Pack * pack, const char * name,
    gpdfscene_ToUnicode ** out) {
  size_t size = 0;
  const uint8_t * body = entry_of(
      pack, (const uint8_t *)name, strlen(name), PACK_TEXT, &size);
  *out = NULL;
  return body ? gpdfscene_tounicode_parse(allocator, body, size, out)
              : GPDFSCENE_OK;
}

GPDFSCENE_Result gpdfscene_cmap_parse(const GPDF_Allocator * allocator,
    const uint8_t * data, size_t length, const gpdfscene_Pack * pack,
    gpdfscene_Cmap ** out) {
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
      bool read = false;
      if (last[1].kind == NAME) {
        result = unpack(allocator, cmap, pack, last[1].text, last[1].length, 0,
            &read);
      }
      unread |= !read;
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
  result = flatten(allocator, cmap);
  if (result != GPDFSCENE_OK) {
    gpdfscene_cmap_destroy(allocator, cmap);
    return result;
  }
  *out = cmap;
  return GPDFSCENE_OK;
}

GPDFSCENE_Result gpdfscene_cmap_load(GPDF_Doc * doc,
    const GPDF_Allocator * allocator, const GPDF_Object * encoding,
    const gpdfscene_Pack * pack, gpdfscene_Cmap ** out) {
  const uint8_t * name = NULL;
  size_t length = 0;
  GPDF_Decoded data;
  GPDFSCENE_Result result;
  GPDF_Result read;

  *out = NULL;
  if (gpdf_object_name(encoding, &name, &length) == GPDF_OK) {
    return gpdfscene_cmap_named(allocator, pack, name, length, out);
  }
  if (gpdf_object_type(encoding) != GPDF_OBJECT_STREAM) {
    return GPDFSCENE_OK;
  }
  read = gpdf_doc_stream_decode(doc, encoding, &data);
  if (read != GPDF_OK) {
    return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
  }
  result =
      gpdfscene_cmap_parse(allocator, data.data, data.length, pack, out);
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

bool gpdfscene_cmap_in_space(
    const gpdfscene_Cmap * cmap, const uint8_t * bytes, unsigned length) {
  for (size_t s = 0; s < cmap->space_count; s++) {
    const Space * space_ = &cmap->spaces[s];
    unsigned i = 0;
    while (i < length && space_->width == length &&
        bytes[i] >= space_->low[i] && bytes[i] <= space_->high[i]) {
      i++;
    }
    if (i == length) {
      return true;
    }
  }
  return false;
}

bool gpdfscene_cmap_range(const gpdfscene_Cmap * cmap, size_t index,
    uint32_t * low, uint32_t * high, unsigned * width) {
  if (index >= cmap->count) {
    return false;
  }
  *low = cmap->ranges[index].low;
  *high = cmap->ranges[index].high;
  *width = cmap->ranges[index].width;
  return true;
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
