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
 * A page's glyphs in reading order, by where they are.
 */

#include "layout.h"

#include <ghoti.io/math/math.h>
#include <ghoti.io/unicode/char.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <float.h>

/* Not isfinite: MinGW's narrows a double under -Wfloat-conversion. */
#define gpdfscene_finite(x) (gmath_fabs(x) <= DBL_MAX)

/* A glyph in the frame of its own baseline: `u` runs along it, `v` down. */
typedef struct Placed {
  size_t glyph;
  int turn;       /* The baseline's angle, in steps of TURN_STEP degrees. */
  double u0, u1;
  double v0, v1;
  size_t line;    /* While lines are made. */
  bool space;     /* White space: it parts words and is not an item. */
  bool after_space;
} Placed;

/* A run of glyphs on one baseline with no column gap in it. */
typedef struct Segment {
  size_t first, count; /* Of the placed glyphs. */
  int turn;
  double u0, u1, v0, v1;
  double height;
} Segment;

#define TURN_STEP 5
#define TURNS (360 / TURN_STEP)
/* How deep the page is cut before a region is read top to bottom. */
#define MOST_CUTS 64


static int by_place(const void * a, const void * b) {
  const Placed * x = a;
  const Placed * y = b;
  const double cx = x->v0 + x->v1;
  const double cy = y->v0 + y->v1;
  if (x->turn != y->turn) {
    return x->turn < y->turn ? -1 : 1;
  }
  if (cx != cy) {
    return cx < cy ? -1 : 1;
  }
  return x->glyph < y->glyph ? -1 : x->glyph > y->glyph;
}

static int by_line(const void * a, const void * b) {
  const Placed * x = a;
  const Placed * y = b;
  if (x->line != y->line) {
    return x->line < y->line ? -1 : 1;
  }
  if (x->u0 != y->u0) {
    return x->u0 < y->u0 ? -1 : 1;
  }
  return x->glyph < y->glyph ? -1 : x->glyph > y->glyph;
}

static bool is_space(uint32_t c) {
  return c == 0x20 || c == 0x09 || c == 0x0A || c == 0x0D || c == 0xA0 ||
      (c >= 0x2000 && c <= 0x200B) || c == 0x3000;
}

/* Put glyph `i` in its baseline's frame; false for one with no place. */
static bool place(const GPDFSCENE_Text * text, size_t i, Placed * out) {
  const GPDFSCENE_Text_Glyph * g = &text->glyphs[i];
  const double * q = g->quad;
  double ax = q[6] - q[0];
  double ay = q[7] - q[1];
  double along = gmath_hypot(ax, ay);
  double angle;
  double c, s;
  double u, v;
  size_t k;

  if (g->hidden || !gpdfscene_finite(along)) {
    return false;
  }
  if (!(along > 1e-9)) {
    /* A glyph of no width: its box's height stands the other way. */
    ax = q[1] - q[3];
    ay = q[2] - q[0];
  }
  angle = gmath_atan2(ay, ax) * 180 / 3.14159265358979323846;
  out->turn = ((int)gmath_lround(angle / TURN_STEP) + TURNS) % TURNS;
  c = gmath_cos(out->turn * TURN_STEP * 3.14159265358979323846 / 180);
  s = gmath_sin(out->turn * TURN_STEP * 3.14159265358979323846 / 180);
  out->u0 = out->v0 = INFINITY;
  out->u1 = out->v1 = -INFINITY;
  for (k = 0; k < 4; k++) {
    u = c * q[2 * k] + s * q[2 * k + 1];
    v = c * q[2 * k + 1] - s * q[2 * k];
    out->u0 = u < out->u0 ? u : out->u0;
    out->u1 = u > out->u1 ? u : out->u1;
    out->v0 = v < out->v0 ? v : out->v0;
    out->v1 = v > out->v1 ? v : out->v1;
  }
  out->glyph = i;
  out->space = g->count > 0;
  for (k = 0; k < g->count; k++) {
    out->space = out->space && is_space(text->characters[g->first + k]);
  }
  out->after_space = false;
  return gpdfscene_finite(out->u0 + out->u1 + out->v0 + out->v1) &&
      out->v1 > out->v0;
}

/* Whether the two are one glyph drawn twice, a hair apart. */
static bool doubled(
    const GPDFSCENE_Text * text, const Placed * a, const Placed * b) {
  const GPDFSCENE_Text_Glyph * x = &text->glyphs[a->glyph];
  const GPDFSCENE_Text_Glyph * y = &text->glyphs[b->glyph];
  const double near = (a->v1 - a->v0) * 0.1;
  return x->count && x->count == y->count &&
      memcmp(text->characters + x->first, text->characters + y->first,
          x->count * sizeof *text->characters) == 0 &&
      fabs(a->u0 - b->u0) < near && fabs(a->v0 - b->v0) < near;
}

/* Give every glyph a line: those of one direction whose heights overlap by
 * half of the shorter, taken from the top. */
static void find_lines(Placed * placed, size_t count) {
  size_t line = 0;
  double v0 = 0, v1 = 0;
  size_t i;
  int turn = -1;

  qsort(placed, count, sizeof *placed, by_place);
  for (i = 0; i < count; i++) {
    Placed * p = &placed[i];
    const double middle = (p->v0 + p->v1) / 2;
    const double short_ = gmath_fmin(p->v1 - p->v0, v1 - v0);
    if (p->turn != turn || gmath_fmin(p->v1, v1) - gmath_fmax(p->v0, v0) < short_ / 2) {
      turn = p->turn;
      line += i > 0;
      v0 = p->v0;
      v1 = p->v1;
    }
    else if (p->v1 - p->v0 > v1 - v0 && middle < v1) {
      /* A taller glyph, as after a superscript, sets the line's band. */
      v0 = p->v0;
      v1 = p->v1;
    }
    p->line = line;
  }
}

/* Cut the lines, in place along `u`, into segments at column gaps; drop the
 * white space and the doubles.  Returns the glyphs left. */
static size_t find_segments(const GPDFSCENE_Text * text, Placed * placed,
    size_t count, const GPDFSCENE_Layout_Options * options,
    Segment * segments, size_t * segment_count) {
  size_t kept = 0;
  size_t made = 0;
  size_t line = SIZE_MAX;
  Segment * s = NULL;
  bool space = false;
  size_t i;

  qsort(placed, count, sizeof *placed, by_line);
  for (i = 0; i < count; i++) {
    Placed p = placed[i];
    const double height = p.v1 - p.v0;
    double gap;
    if (p.line != line) {
      line = p.line;
      s = NULL;
      space = false;
    }
    if (p.space) {
      space = true;
      continue;
    }
    if (kept && s && doubled(text, &placed[kept - 1], &p)) {
      continue;
    }
    gap = s ? p.u0 - s->u1 : 0;
    if (!s || gap > options->column_gap * gmath_fmax(height, s->height)) {
      s = &segments[made++];
      *s = (Segment){kept, 0, p.turn, p.u0, p.u1, p.v0, p.v1, height};
    }
    else {
      p.after_space =
          space || gap > options->word_gap * gmath_fmax(height, s->height);
      s->u1 = gmath_fmax(s->u1, p.u1);
      s->v0 = gmath_fmin(s->v0, p.v0);
      s->v1 = gmath_fmax(s->v1, p.v1);
      s->height = gmath_fmax(s->height, height);
    }
    s->count++;
    placed[kept++] = p;
    space = false;
  }
  *segment_count = made;
  return kept;
}

static int by_turn_top(const void * a, const void * b) {
  const Segment * x = a;
  const Segment * y = b;
  if (x->turn != y->turn) {
    return x->turn < y->turn ? -1 : 1;
  }
  if (x->v0 != y->v0) {
    return x->v0 < y->v0 ? -1 : 1;
  }
  return x->u0 < y->u0 ? -1 : x->u0 > y->u0;
}

static int by_left(const void * a, const void * b) {
  const Segment * x = a;
  const Segment * y = b;
  if (x->u0 != y->u0) {
    return x->u0 < y->u0 ? -1 : 1;
  }
  return x->v0 < y->v0 ? -1 : x->v0 > y->v0;
}

/* The widest gap the segments leave along one axis, and the first segment past
 * it, the segments being sorted along that axis. */
static double widest_gap(
    const Segment * s, size_t count, bool across, size_t * at) {
  double reach = across ? s[0].u1 : s[0].v1;
  double widest = 0;
  size_t i;
  for (i = 1; i < count; i++) {
    const double start = across ? s[i].u0 : s[i].v0;
    const double end = across ? s[i].u1 : s[i].v1;
    if (start - reach > widest) {
      widest = start - reach;
      *at = i;
    }
    reach = gmath_fmax(reach, end);
  }
  return widest;
}

/* Order the segments of one direction by cutting at the widest gap, and give
 * each region that cannot be cut a block number. */
static void cut(Segment * s, size_t * blocks, size_t count,
    const GPDFSCENE_Layout_Options * options, unsigned depth,
    size_t * block) {
  double height = 0;
  double down, across;
  size_t at_down = 0, at_across = 0;
  size_t i;

  for (i = 0; i < count; i++) {
    height += s[i].height;
  }
  height /= (double)count;
  qsort(s, count, sizeof *s, by_left);
  across = widest_gap(s, count, true, &at_across) / height;
  qsort(s, count, sizeof *s, by_turn_top);
  down = widest_gap(s, count, false, &at_down) / height;
  if (depth < MOST_CUTS && across >= options->column_gap &&
      !(down >= options->block_gap && down > across)) {
    qsort(s, count, sizeof *s, by_left);
    (void)widest_gap(s, count, true, &at_across);
    cut(s, blocks, at_across, options, depth + 1, block);
    cut(s + at_across, blocks + at_across, count - at_across, options,
        depth + 1, block);
  }
  else if (depth < MOST_CUTS && down >= options->block_gap) {
    cut(s, blocks, at_down, options, depth + 1, block);
    cut(s + at_down, blocks + at_down, count - at_down, options, depth + 1,
        block);
  }
  else {
    for (i = 0; i < count; i++) {
      blocks[i] = *block;
    }
    ++*block;
  }
}

/* The direction a character writes: -1 right to left, 1 left to right (digits
 * among them, which run so inside either), 0 neither. */
static int strength(uint32_t c) {
  switch (guni_bidi_class(c)) {
  case GUNI_BIDI_R:
  case GUNI_BIDI_AL:
    return -1;
  case GUNI_BIDI_L:
  case GUNI_BIDI_EN:
  case GUNI_BIDI_AN:
    return 1;
  default:
    return 0;
  }
}

static int glyph_strength(const GPDFSCENE_Text * text, size_t glyph) {
  const GPDFSCENE_Text_Glyph * g = &text->glyphs[glyph];
  size_t i;
  for (i = 0; i < g->count; i++) {
    const int s = strength(text->characters[g->first + i]);
    if (s) {
      return s;
    }
  }
  return 0;
}

/* As glyph_strength(), digits counting for neither direction. */
static int letter_strength(const GPDFSCENE_Text * text, size_t glyph) {
  const GPDFSCENE_Text_Glyph * g = &text->glyphs[glyph];
  size_t i;
  for (i = 0; i < g->count; i++) {
    switch (guni_bidi_class(text->characters[g->first + i])) {
    case GUNI_BIDI_R:
    case GUNI_BIDI_AL:
      return -1;
    case GUNI_BIDI_L:
      return 1;
    default:
      break;
    }
  }
  return 0;
}

/* The items of a segment in logical order.  They lie left to right; in a line
 * that is mostly right to left they are read from the right, a left-to-right
 * run among them from its own left. */
static bool order_segment(const GPDFSCENE_Text * text, const Placed * placed,
    size_t count, GPDFSCENE_Layout_Item * items) {
  long balance = 0;
  size_t i;
  size_t made = 0;
  size_t end;
  bool right_to_left;

  /* The letters say which way the line runs; digits say nothing. */
  for (i = 0; i < count; i++) {
    balance += letter_strength(text, placed[i].glyph);
  }
  right_to_left = balance < 0;
  if (!right_to_left) {
    for (i = 0; i < count; i++) {
      items[i] = (GPDFSCENE_Layout_Item){
          placed[i].glyph, placed[i].after_space, 0, 0};
    }
    return false;
  }
  /* `after_space` says a space lies to a glyph's left. */
  for (end = count; end > 0;) {
    size_t start = end - 1;
    if (glyph_strength(text, placed[start].glyph) > 0) {
      size_t k = start;
      while (k > 0 && glyph_strength(text, placed[k - 1].glyph) >= 0 &&
          (glyph_strength(text, placed[k - 1].glyph) > 0 ||
              (k > 1 && glyph_strength(text, placed[k - 2].glyph) > 0))) {
        k--;
      }
      start = k;
    }
    for (i = start; i < end; i++) {
      const bool space = i == start
          ? end < count && placed[end].after_space
          : placed[i].after_space;
      items[made++] = (GPDFSCENE_Layout_Item){placed[i].glyph, space, 0, 0};
    }
    end = start;
  }
  return true;
}

static size_t encode(uint32_t c, char * out) {
  if (c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) {
    c = 0xFFFD;
  }
  if (c < 0x80) {
    out[0] = (char)c;
    return 1;
  }
  if (c < 0x800) {
    out[0] = (char)(0xC0 | (c >> 6));
    out[1] = (char)(0x80 | (c & 0x3F));
    return 2;
  }
  if (c < 0x10000) {
    out[0] = (char)(0xE0 | (c >> 12));
    out[1] = (char)(0x80 | ((c >> 6) & 0x3F));
    out[2] = (char)(0x80 | (c & 0x3F));
    return 3;
  }
  out[0] = (char)(0xF0 | (c >> 18));
  out[1] = (char)(0x80 | ((c >> 12) & 0x3F));
  out[2] = (char)(0x80 | ((c >> 6) & 0x3F));
  out[3] = (char)(0x80 | (c & 0x3F));
  return 4;
}

static bool write_utf8(
    const GPDFSCENE_Text * text, GPDFSCENE_Layout * layout) {
  /* At most four bytes a character, a space an item, two newlines a line. */
  const size_t room = 4 * text->character_count + layout->item_count +
      2 * layout->line_count + 1;
  size_t at = 0;
  size_t l, i, c;

  layout->utf8 = layout->allocator->malloc_fn(layout->allocator->ctx, room);
  if (!layout->utf8) {
    return false;
  }
  for (l = 0; l < layout->line_count; l++) {
    const GPDFSCENE_Layout_Line * line = &layout->lines[l];
    if (l && line->block != line[-1].block) {
      layout->utf8[at++] = '\n';
    }
    for (i = line->first; i < line->first + line->count; i++) {
      const GPDFSCENE_Text_Glyph * g = &text->glyphs[layout->items[i].glyph];
      if (layout->items[i].space_before) {
        layout->utf8[at++] = ' ';
      }
      layout->items[i].at = at;
      for (c = 0; c < g->count; c++) {
        at += encode(text->characters[g->first + c], layout->utf8 + at);
      }
      layout->items[i].length = at - layout->items[i].at;
    }
    layout->utf8[at++] = '\n';
  }
  layout->utf8[at] = 0;
  layout->utf8_length = at;
  return true;
}

/* A box in page space around the glyphs of a line. */
static void bound(const GPDFSCENE_Text * text,
    const GPDFSCENE_Layout_Item * items, GPDFSCENE_Layout_Line * line) {
  size_t i, k;
  line->box[0] = line->box[1] = INFINITY;
  line->box[2] = line->box[3] = -INFINITY;
  for (i = line->first; i < line->first + line->count; i++) {
    const double * q = text->glyphs[items[i].glyph].quad;
    for (k = 0; k < 4; k++) {
      line->box[0] = gmath_fmin(line->box[0], q[2 * k]);
      line->box[1] = gmath_fmin(line->box[1], q[2 * k + 1]);
      line->box[2] = gmath_fmax(line->box[2], q[2 * k]);
      line->box[3] = gmath_fmax(line->box[3], q[2 * k + 1]);
    }
  }
}

/* A line's place in the structure's order, and where geometry had it. */
typedef struct {
  int32_t order;
  size_t line;
} Turn;

static int by_order(const void * a, const void * b) {
  const Turn * x = a;
  const Turn * y = b;
  if (x->order != y->order) {
    return x->order < y->order ? -1 : 1;
  }
  return x->line < y->line ? -1 : x->line > y->line;
}

/* Put the lines in the structure tree's order.  A line goes by the earliest
 * place of its glyphs; one with none stays behind the line before it.  Blocks
 * are numbered anew, one ending where a geometric block did or where lines
 * that were apart now meet.  False for no memory. */
static bool follow_structure(const GPDFSCENE_Text * text,
    const Placed * placed, Segment * segments, size_t * blocks,
    size_t count) {
  const GPDF_Allocator * allocator = text->allocator;
  Turn * turns = allocator->malloc_fn(allocator->ctx, count * sizeof *turns);
  Segment * was = allocator->malloc_fn(allocator->ctx, count * sizeof *was);
  size_t * block = allocator->malloc_fn(allocator->ctx, count * sizeof *block);
  const bool made = turns && was && block;
  if (made) {
    int32_t before = -1;
    for (size_t i = 0; i < count; i++) {
      int32_t least = INT32_MAX;
      for (size_t k = 0; k < segments[i].count; k++) {
        const int32_t order =
            text->glyphs[placed[segments[i].first + k].glyph].order;
        if (order >= 0 && order < least) {
          least = order;
        }
      }
      before = least < INT32_MAX ? least : before;
      turns[i] = (Turn){before, i};
    }
    qsort(turns, count, sizeof *turns, by_order);
    memcpy(was, segments, count * sizeof *was);
    memcpy(block, blocks, count * sizeof *block);
    size_t number = 0;
    for (size_t i = 0; i < count; i++) {
      segments[i] = was[turns[i].line];
      number += i && block[turns[i].line] != block[turns[i - 1].line];
      blocks[i] = number;
    }
  }
  if (turns) {
    allocator->free_fn(allocator->ctx, turns);
  }
  if (was) {
    allocator->free_fn(allocator->ctx, was);
  }
  if (block) {
    allocator->free_fn(allocator->ctx, block);
  }
  return made;
}

GPDFSCENE_Result gpdfscene_text_layout(const GPDFSCENE_Text * text,
    const GPDFSCENE_Layout_Options * options, GPDFSCENE_Layout ** out) {
  GPDFSCENE_Layout_Options o = {0.2, 1.5, 0.8, false};
  const GPDF_Allocator * allocator;
  GPDFSCENE_Layout * layout;
  Placed * placed = NULL;
  Segment * segments = NULL;
  size_t * blocks = NULL;
  size_t count = 0;
  size_t segment_count = 0;
  size_t block = 0;
  size_t n, i, first;
  bool made = false;

  if (!text || !out) {
    return GPDFSCENE_ERR_INVALID;
  }
  *out = NULL;
  if (options) {
    o.word_gap = options->word_gap > 0 ? options->word_gap : o.word_gap;
    o.column_gap =
        options->column_gap > 0 ? options->column_gap : o.column_gap;
    o.block_gap = options->block_gap > 0 ? options->block_gap : o.block_gap;
    o.by_geometry = options->by_geometry;
  }
  allocator = text->allocator;
  layout = allocator->calloc_fn(allocator->ctx, 1, sizeof *layout);
  if (!layout) {
    return GPDFSCENE_ERR_OOM;
  }
  layout->allocator = allocator;
  layout->text = text;
  n = text->glyph_count + 1;
  placed = allocator->calloc_fn(allocator->ctx, n, sizeof *placed);
  segments = allocator->calloc_fn(allocator->ctx, n, sizeof *segments);
  blocks = allocator->calloc_fn(allocator->ctx, n, sizeof *blocks);
  layout->lines = allocator->calloc_fn(allocator->ctx, n, sizeof *layout->lines);
  layout->items = allocator->calloc_fn(allocator->ctx, n, sizeof *layout->items);
  bool ready = placed && segments && blocks && layout->lines && layout->items;
  if (ready) {
    for (i = 0; i < text->glyph_count; i++) {
      count += place(text, i, &placed[count]);
    }
    find_lines(placed, count);
    count = find_segments(
        text, placed, count, &o, segments, &segment_count);
    qsort(segments, segment_count, sizeof *segments, by_turn_top);
    /* Each direction is ordered by itself, the upright one first. */
    for (first = 0; first < segment_count; first = i) {
      for (i = first + 1;
           i < segment_count && segments[i].turn == segments[first].turn;
           i++) {
      }
      cut(segments + first, blocks + first, i - first, &o, 0, &block);
    }
    if (!o.by_geometry && segment_count) {
      ready = follow_structure(
          text, placed, segments, blocks, segment_count);
    }
  }
  if (ready) {
    for (i = 0; i < segment_count; i++) {
      GPDFSCENE_Layout_Line * line = &layout->lines[i];
      line->first = layout->item_count;
      line->count = segments[i].count;
      line->block = blocks[i];
      line->angle = segments[i].turn * TURN_STEP;
      line->right_to_left = order_segment(text, placed + segments[i].first,
          segments[i].count, layout->items + layout->item_count);
      layout->item_count += line->count;
      bound(text, layout->items, line);
    }
    layout->line_count = segment_count;
    made = write_utf8(text, layout);
  }
  if (placed) {
    allocator->free_fn(allocator->ctx, placed);
  }
  if (segments) {
    allocator->free_fn(allocator->ctx, segments);
  }
  if (blocks) {
    allocator->free_fn(allocator->ctx, blocks);
  }
  if (!made) {
    gpdfscene_layout_free(layout);
    return GPDFSCENE_ERR_OOM;
  }
  *out = layout;
  return GPDFSCENE_OK;
}

const GPDFSCENE_Layout_Line * gpdfscene_layout_lines(
    const GPDFSCENE_Layout * layout, size_t * count) {
  if (count) {
    *count = layout ? layout->line_count : 0;
  }
  return layout ? layout->lines : NULL;
}

const GPDFSCENE_Layout_Item * gpdfscene_layout_items(
    const GPDFSCENE_Layout * layout, size_t * count) {
  if (count) {
    *count = layout ? layout->item_count : 0;
  }
  return layout ? layout->items : NULL;
}

const char * gpdfscene_layout_utf8(
    const GPDFSCENE_Layout * layout, size_t * length) {
  if (length) {
    *length = layout ? layout->utf8_length : 0;
  }
  return layout ? layout->utf8 : NULL;
}

void gpdfscene_layout_free(GPDFSCENE_Layout * layout) {
  if (layout) {
    const GPDF_Allocator * allocator = layout->allocator;
    if (layout->lines) {
      allocator->free_fn(allocator->ctx, layout->lines);
    }
    if (layout->items) {
      allocator->free_fn(allocator->ctx, layout->items);
    }
    if (layout->utf8) {
      allocator->free_fn(allocator->ctx, layout->utf8);
    }
    allocator->free_fn(allocator->ctx, layout);
  }
}
