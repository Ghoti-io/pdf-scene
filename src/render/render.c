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
 * @file
 *
 * A page's content carried out: the graphics state, paths, painting and
 * clipping, each appended to the display list.
 *
 * A path is built in user space, and drawn under the map from user space to
 * the page as shown, so a stroke's width follows the current matrix as
 * ISO 32000-1 8.4.3.2 says.
 */

#include <ghoti.io/pdf-scene/macros.h>

#include <ghoti.io/pdf-scene/render.h>
#include <ghoti.io/pdf/content.h>
#include <ghoti.io/pdf/page.h>
#include <ghoti.io/shape-geometry/map.h>
#include <ghoti.io/shape-geometry/path.h>
#include <ghoti.io/shape-scene/list.h>
#include <ghoti.io/shape-scene/report.h>
#include <ghoti.io/shape-scene/resource.h>
#include <ghoti.io/shape-scene/stroke.h>

#include <stdbool.h>
#include <string.h>

#include "operators.h"

/* The two libraries number the codes they share alike, which is checked here.
 * One that pdf-scene does not have is a failure of this library's own. */
#define SAME_CODE(name)                                                        \
  _Static_assert((int)GPDF_##name == (int)GPDFSCENE_##name, #name)
SAME_CODE(ERR_IO);
SAME_CODE(ERR_FORMAT);
SAME_CODE(ERR_UNSUPPORTED);
SAME_CODE(ERR_LIMIT);
SAME_CODE(ERR_CORRUPT);
SAME_CODE(ERR_OOM);
SAME_CODE(ERR_INVALID);
SAME_CODE(ERR_INTERNAL);

/* How deep `q` may nest; the format suggests no page needs more than 28. */
#define MOST_STATES 256
/* The most dash lengths kept. */
#define MOST_DASHES 32
/* The most forms and images that get a placeholder of their own; the rest
 * share one with no box, so a page of thousands does not fill a sink's
 * report. */
#define MOST_BOXED 64
/* The most components a color of a device space has. */
#define MOST_COMPONENTS 4

typedef enum { SPACE_GRAY, SPACE_RGB, SPACE_CMYK, SPACE_UNKNOWN } Space;

typedef struct Color {
  Space space;
  double c[MOST_COMPONENTS];
} Color;

/* A matrix as the format writes it: x' = a x + c y + e, y' = b x + d y + f. */
typedef struct Matrix {
  double a, b, c, d, e, f;
} Matrix;

/* What the current subpath has enclosed: nothing, while every point of it
 * lies on one line. */
typedef struct Flat {
  double origin[2];
  double along[2];  /* The first point away from the origin, less it. */
  double low, high; /* The points furthest along it, as multiples of it. */
  unsigned points;
  bool closed;
  bool flat;
} Flat;

typedef struct State {
  Matrix ctm;
  Color fill;
  Color stroke;
  double width;
  double miter_limit;
  uint32_t cap;
  uint32_t join;
  double dashes[MOST_DASHES];
  size_t dash_count;
  double dash_offset;
  size_t clips; /* Clips pushed since the `q` that began this state. */
  uint32_t text_mode; /* `Tr`; from 4 up, text adds to the clip. */
} State;

struct gpdfscene_Interpreter {
  GPDF_Doc * doc;
  const GPDF_Object * resources;
  GSHSCENE_Store * store;
  GSHSCENE_List * list;
  GPDFSCENE_Page_Report report;
  Matrix page; /* User space at the start to the page as shown. */

  State states[MOST_STATES];
  size_t depth;    /* The state in use. */
  size_t too_deep; /* `q`s past the last state, not kept. */

  GSHGEOM_Path * path; /* NULL while there is none. */
  double start[2];     /* The current subpath's. */
  double current[2];
  bool has_current;
  bool closed;   /* The subpath is closed, so `h` again adds nothing. */
  Flat shape;
  /* The subpaths that enclose nothing, which a fill paints as hairlines. */
  GSHGEOM_Path * thin;
  int clip_rule; /* A `W` or `W*` waiting for the path to end; -1 for none. */

  unsigned compatibility; /* `BX` levels open. */
  bool text_clips; /* The text object in hand shows text that clips. */

  size_t boxed;          /* Placeholders with a box so far. */
  bool loose_xobject;    /* A form, or an image, without one. */
  bool loose_image;
};

typedef struct gpdfscene_Interpreter Interpreter;

static GPDFSCENE_Result from_pdf(GPDF_Result result) {
  return result < GPDF_ERR_MISMATCH ? (GPDFSCENE_Result)result
                                    : GPDFSCENE_ERR_INTERNAL;
}

static void note(Interpreter * in, GPDFSCENE_Feature feature) {
  if (in->report.count[feature] < UINT32_MAX) {
    in->report.count[feature]++;
  }
}

/* What a library below says of one thing drawn.  Running out stops the page;
 * a value it will not take, such as a coordinate past its range, loses only
 * that thing. */
static GPDFSCENE_Result from_scene(Interpreter * in, GSHSCENE_Result result) {
  if (result == GSHSCENE_OK) {
    return GPDFSCENE_OK;
  }
  if (result == GSHSCENE_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  if (result == GSHSCENE_ERR_LIMIT) {
    return GPDFSCENE_ERR_LIMIT;
  }
  note(in, GPDFSCENE_SKIPPED_DAMAGE);
  return GPDFSCENE_OK;
}

static GPDFSCENE_Result from_geometry(
    Interpreter * in, GSHGEOM_Result result) {
  if (result == GSHGEOM_OK) {
    return GPDFSCENE_OK;
  }
  if (result == GSHGEOM_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  if (result == GSHGEOM_ERR_LIMIT) {
    return GPDFSCENE_ERR_LIMIT;
  }
  note(in, GPDFSCENE_SKIPPED_DAMAGE);
  return GPDFSCENE_OK;
}

/* `inner` applied first, then `outer`. */
static Matrix multiply(Matrix inner, Matrix outer) {
  Matrix m;
  m.a = inner.a * outer.a + inner.b * outer.c;
  m.b = inner.a * outer.b + inner.b * outer.d;
  m.c = inner.c * outer.a + inner.d * outer.c;
  m.d = inner.c * outer.b + inner.d * outer.d;
  m.e = inner.e * outer.a + inner.f * outer.c + outer.e;
  m.f = inner.e * outer.b + inner.f * outer.d + outer.f;
  return m;
}

/* The map from the user space in force to the page; false for one the list
 * cannot take. */
static bool item_map(const Interpreter * in, GSHGEOM_Map * out) {
  Matrix m = multiply(in->states[in->depth].ctm, in->page);
  const double linear[4] = {m.a, m.c, m.b, m.d};
  const double move[2] = {m.e, m.f};
  return gshgeom_map_from_matrix(2, linear, move, out) == GSHGEOM_OK;
}

static double number(const GPDF_Operation * op, size_t i) {
  double value = 0;
  (void)gpdf_object_number(op->operands[i], &value);
  return value;
}

static const char * name_of(const GPDF_Object * object, size_t * length) {
  const uint8_t * bytes = NULL;
  *length = 0;
  if (gpdf_object_name(object, &bytes, length) != GPDF_OK) {
    return NULL;
  }
  return (const char *)bytes;
}

static bool is_name(const GPDF_Object * object, const char * expected) {
  size_t length = 0;
  const char * text = name_of(object, &length);
  return text && length == strlen(expected) &&
      memcmp(text, expected, length) == 0;
}

/* ---- Paths -------------------------------------------------------------- */

static void drop_path(Interpreter * in) {
  gshgeom_path_destroy(in->path);
  gshgeom_path_destroy(in->thin);
  in->path = NULL;
  in->thin = NULL;
  in->shape.points = 0;
  in->has_current = false;
  in->closed = false;
}

static GPDFSCENE_Result need_path(Interpreter * in) {
  if (in->path) {
    return GPDFSCENE_OK;
  }
  return from_geometry(in, gshgeom_path_create(NULL, NULL, 2, &in->path));
}

static void shape_point(Interpreter * in, double x, double y) {
  Flat * s = &in->shape;
  double dx = x - s->origin[0];
  double dy = y - s->origin[1];
  double at;
  s->points++;
  if (!s->flat || (dx == 0 && dy == 0)) {
    return;
  }
  if (s->along[0] == 0 && s->along[1] == 0) {
    s->along[0] = dx;
    s->along[1] = dy;
    s->high = 1;
    return;
  }
  if (s->along[0] * dy != s->along[1] * dx) {
    s->flat = false;
    return;
  }
  at = s->along[0] != 0 ? dx / s->along[0] : dy / s->along[1];
  s->low = at < s->low ? at : s->low;
  s->high = at > s->high ? at : s->high;
}

/* The subpath is over.  One that encloses nothing is kept for the fill: a
 * line between its ends, or a dot where all its points are one.  A point
 * moved to and no more is not painted (8.5.3.3). */
static GPDFSCENE_Result end_subpath(Interpreter * in) {
  Flat * s = &in->shape;
  GPDFSCENE_Result result = GPDFSCENE_OK;
  bool painted = s->flat && (s->points > 1 || (s->points == 1 && s->closed));
  GSHGEOM_Point from = {s->origin[0] + s->low * s->along[0],
      s->origin[1] + s->low * s->along[1], 0};
  GSHGEOM_Point to = {s->origin[0] + s->high * s->along[0],
      s->origin[1] + s->high * s->along[1], 0};
  s->points = 0;
  if (!painted) {
    return GPDFSCENE_OK;
  }
  if (!in->thin) {
    result = from_geometry(
        in, gshgeom_path_create(NULL, NULL, 2, &in->thin));
  }
  if (result == GPDFSCENE_OK && in->thin) {
    result = from_geometry(in, gshgeom_path_move_to(in->thin, from));
  }
  if (result == GPDFSCENE_OK && in->thin) {
    result = from_geometry(in, gshgeom_path_line_to(in->thin, to));
  }
  return result;
}

static void begin_shape(Interpreter * in, double x, double y) {
  memset(&in->shape, 0, sizeof in->shape);
  in->shape.origin[0] = x;
  in->shape.origin[1] = y;
  in->shape.flat = true;
  in->shape.points = 1;
}

static GPDFSCENE_Result move_to(Interpreter * in, double x, double y) {
  GPDFSCENE_Result result = need_path(in);
  if (result != GPDFSCENE_OK || !in->path) {
    return result;
  }
  result = end_subpath(in);
  if (result != GPDFSCENE_OK) {
    return result;
  }
  begin_shape(in, x, y);
  result = from_geometry(
      in, gshgeom_path_move_to(in->path, (GSHGEOM_Point){x, y, 0}));
  in->start[0] = in->current[0] = x;
  in->start[1] = in->current[1] = y;
  in->has_current = true;
  in->closed = false;
  return result;
}

static GPDFSCENE_Result line_to(Interpreter * in, double x, double y) {
  GPDFSCENE_Result result;
  if (!in->has_current) {
    note(in, GPDFSCENE_SKIPPED_DAMAGE);
    return GPDFSCENE_OK;
  }
  /* After `h` a segment starts where the closed subpath did, as the path
   * takes it. */
  if (in->closed) {
    result = end_subpath(in);
    if (result != GPDFSCENE_OK) {
      return result;
    }
    begin_shape(in, in->start[0], in->start[1]);
  }
  shape_point(in, x, y);
  result = from_geometry(
      in, gshgeom_path_line_to(in->path, (GSHGEOM_Point){x, y, 0}));
  in->current[0] = x;
  in->current[1] = y;
  in->closed = false;
  return result;
}

static GPDFSCENE_Result cubic_to(Interpreter * in, const double * p) {
  GPDFSCENE_Result result;
  if (!in->has_current) {
    note(in, GPDFSCENE_SKIPPED_DAMAGE);
    return GPDFSCENE_OK;
  }
  if (in->closed) {
    result = end_subpath(in);
    if (result != GPDFSCENE_OK) {
      return result;
    }
    begin_shape(in, in->start[0], in->start[1]);
  }
  shape_point(in, p[0], p[1]);
  shape_point(in, p[2], p[3]);
  shape_point(in, p[4], p[5]);
  result = from_geometry(in,
      gshgeom_path_cubic_to(in->path, (GSHGEOM_Point){p[0], p[1], 0},
          (GSHGEOM_Point){p[2], p[3], 0}, (GSHGEOM_Point){p[4], p[5], 0}));
  in->current[0] = p[4];
  in->current[1] = p[5];
  in->closed = false;
  return result;
}

static GPDFSCENE_Result close_subpath(Interpreter * in) {
  GPDFSCENE_Result result;
  if (!in->has_current || in->closed) {
    return GPDFSCENE_OK;
  }
  result = from_geometry(in, gshgeom_path_close(in->path));
  in->current[0] = in->start[0];
  in->current[1] = in->start[1];
  in->closed = true;
  in->shape.closed = true;
  return result;
}

/* ---- Painting ----------------------------------------------------------- */

/* The paint of a color; false for one in a space not known. */
static bool paint_of(
    Interpreter * in, const Color * color, GSHSCENE_Paint * paint) {
  double rgb[3];
  size_t i;
  memset(paint, 0, sizeof *paint);
  paint->kind = GSHSCENE_PAINT_SOLID;
  switch (color->space) {
  case SPACE_GRAY:
    rgb[0] = rgb[1] = rgb[2] = color->c[0];
    break;
  case SPACE_RGB:
    rgb[0] = color->c[0];
    rgb[1] = color->c[1];
    rgb[2] = color->c[2];
    break;
  case SPACE_CMYK:
    /* ISO 32000-1 10.3.5. */
    for (i = 0; i < 3; i++) {
      double sum = color->c[i] + color->c[3];
      rgb[i] = sum < 1 ? 1 - sum : 0;
    }
    note(in, GPDFSCENE_APPROXIMATED_CMYK);
    break;
  default:
    note(in, GPDFSCENE_SKIPPED_COLOR);
    return false;
  }
  for (i = 0; i < 3; i++) {
    paint->rgba[i] = rgb[i];
  }
  paint->rgba[3] = 1;
  return true;
}

static GPDFSCENE_Result fill_path(Interpreter * in,
    const GSHSCENE_Resource * path, const GSHGEOM_Map * map,
    GSHGEOM_Fill_Rule rule) {
  GSHSCENE_Paint paint;
  if (!paint_of(in, &in->states[in->depth].fill, &paint)) {
    return GPDFSCENE_OK;
  }
  return from_scene(
      in, gshscene_list_fill(in->list, path, map, rule, &paint, 0, 0.0));
}

static GPDFSCENE_Result stroke_path(Interpreter * in,
    const GSHSCENE_Resource * path, const GSHGEOM_Map * map) {
  const State * state = &in->states[in->depth];
  const GSHSCENE_Resource * resource = NULL;
  GSHSCENE_Stroke_Style style;
  GSHSCENE_Paint paint;
  GSHGEOM_Map placed = *map;
  GPDFSCENE_Result result;

  if (!paint_of(in, &state->stroke, &paint)) {
    return GPDFSCENE_OK;
  }
  gshscene_stroke_style_init(&style);
  style.join = state->join;
  style.cap = state->cap;
  style.miter_limit = state->miter_limit;
  style.width = state->width;
  if (state->width == 0) {
    /* The thinnest line the device draws (8.4.3.2): one unit of the target. */
    style.width = 1;
    style.width_space = GSHSCENE_STROKE_WIDTH_DEVICE;
  }
  if (state->cap == GSHSCENE_STROKE_CAP_SQUARE) {
    /* A subpath of no length is painted only with round caps (8.5.3.2). */
    style.degenerate = GSHSCENE_STROKE_DEGENERATE_OMIT;
  }
  if (state->dash_count) {
    style.dash_count = state->dash_count;
    style.dashes = state->dashes;
    style.dash_offset = state->dash_offset;
  }
  result = from_scene(
      in, gshscene_store_intern_stroke_style(in->store, &style, &resource));
  if (result == GPDFSCENE_OK && resource) {
    result = from_scene(in,
        gshscene_list_stroke(
            in->list, path, resource, &placed, &paint, 0, 0.0));
    gshscene_resource_release(resource);
  }
  return result;
}

/* The subpaths of a filled path that enclose nothing: a pixel wide, in the
 * fill's color. */
static GPDFSCENE_Result fill_thin(Interpreter * in, const GSHGEOM_Map * map) {
  const GSHSCENE_Resource * path = NULL;
  const GSHSCENE_Resource * resource = NULL;
  GSHSCENE_Stroke_Style style;
  GSHSCENE_Paint paint;
  GPDFSCENE_Result result;
  if (!paint_of(in, &in->states[in->depth].fill, &paint)) {
    return GPDFSCENE_OK;
  }
  gshscene_stroke_style_init(&style);
  style.width = 1;
  style.width_space = GSHSCENE_STROKE_WIDTH_DEVICE;
  style.cap = GSHSCENE_STROKE_CAP_SQUARE;
  result = from_scene(
      in, gshscene_store_intern_path(in->store, in->thin, &path));
  if (result == GPDFSCENE_OK && path) {
    result = from_scene(
        in, gshscene_store_intern_stroke_style(in->store, &style, &resource));
  }
  if (result == GPDFSCENE_OK && resource) {
    /* Whole pixels, as the line the device draws is one (10.6.4): weighed by
     * area, a line on a pixel boundary would be two faint ones. */
    result = from_scene(in,
        gshscene_list_stroke_antialias(in->list, path, resource, map, &paint,
            GSHSCENE_ANTIALIAS_NONE, 0, 0.0));
  }
  gshscene_resource_release(resource);
  gshscene_resource_release(path);
  return result;
}

/* A clip that leaves nothing: a path that encloses no area. */
static GPDFSCENE_Result clip_everything(Interpreter * in) {
  const GSHSCENE_Resource * resource = NULL;
  GSHGEOM_Path * path = NULL;
  GSHGEOM_Map identity;
  GPDFSCENE_Result result =
      from_geometry(in, gshgeom_path_create(NULL, NULL, 2, &path));
  if (result == GPDFSCENE_OK) {
    result = from_geometry(
        in, gshgeom_path_move_to(path, (GSHGEOM_Point){0, 0, 0}));
  }
  if (result == GPDFSCENE_OK) {
    result = from_geometry(
        in, gshgeom_path_line_to(path, (GSHGEOM_Point){0, 0, 0}));
  }
  if (result == GPDFSCENE_OK) {
    result = from_geometry(in, gshgeom_path_close(path));
  }
  if (result == GPDFSCENE_OK) {
    result = from_scene(
        in, gshscene_store_intern_path(in->store, path, &resource));
  }
  if (result == GPDFSCENE_OK) {
    result = from_geometry(in, gshgeom_map_identity(2, &identity));
  }
  if (result == GPDFSCENE_OK) {
    result = from_scene(in,
        gshscene_list_clip_push(in->list, resource, &identity,
            GSHGEOM_FILL_NONZERO, 0, 0.0));
    if (result == GPDFSCENE_OK) {
      in->states[in->depth].clips++;
    }
  }
  gshscene_resource_release(resource);
  gshgeom_path_destroy(path);
  return result;
}

/*
 * End the path: fill it, stroke it, take it into the clip, in that order
 * (8.5.3, 8.5.4).  `rule` is -1 for no fill.
 */
static GPDFSCENE_Result end_path(Interpreter * in, int rule, bool stroke) {
  const GSHSCENE_Resource * resource = NULL;
  GSHGEOM_Map map;
  GPDFSCENE_Result result = GPDFSCENE_OK;
  int clip = in->clip_rule;
  bool mapped = item_map(in, &map);

  in->clip_rule = -1;
  if (in->path) {
    result = end_subpath(in);
  }
  if (result == GPDFSCENE_OK && in->path &&
      gshgeom_path_element_count(in->path) && mapped) {
    result = from_scene(
        in, gshscene_store_intern_path(in->store, in->path, &resource));
  }
  else if (in->path && !mapped && (rule >= 0 || stroke)) {
    note(in, GPDFSCENE_SKIPPED_DAMAGE);
  }
  if (result == GPDFSCENE_OK && resource && rule >= 0) {
    result = fill_path(in, resource, &map, (GSHGEOM_Fill_Rule)rule);
  }
  if (result == GPDFSCENE_OK && resource && rule >= 0 && in->thin) {
    result = fill_thin(in, &map);
  }
  if (result == GPDFSCENE_OK && resource && stroke) {
    result = stroke_path(in, resource, &map);
  }
  if (result == GPDFSCENE_OK && clip >= 0) {
    GSHSCENE_Result pushed = resource
        ? gshscene_list_clip_push(
              in->list, resource, &map, (GSHGEOM_Fill_Rule)clip, 0, 0.0)
        : GSHSCENE_ERR_INVALID;
    if (pushed == GSHSCENE_OK) {
      in->states[in->depth].clips++;
    }
    else if (pushed == GSHSCENE_ERR_OOM || pushed == GSHSCENE_ERR_LIMIT) {
      result = from_scene(in, pushed);
    }
    else {
      /* Nothing lies inside an empty path, or one under a matrix that
       * flattens it. */
      result = clip_everything(in);
    }
  }
  gshscene_resource_release(resource);
  drop_path(in);
  return result;
}

static GPDFSCENE_Result pop_clips(Interpreter * in) {
  GPDFSCENE_Result result = GPDFSCENE_OK;
  State * state = &in->states[in->depth];
  while (state->clips && result == GPDFSCENE_OK) {
    result = from_scene(in, gshscene_list_clip_pop(in->list));
    state->clips--;
  }
  return result;
}

/* ---- Graphics state ----------------------------------------------------- */

static void set_dashes(
    Interpreter * in, const GPDF_Object * array, double offset) {
  State * state = &in->states[in->depth];
  size_t count = gpdf_array_count(array);
  double lengths[MOST_DASHES];
  double total = 0;
  size_t i;
  if (count > MOST_DASHES) {
    note(in, GPDFSCENE_SKIPPED_DAMAGE);
    return;
  }
  for (i = 0; i < count; i++) {
    if (gpdf_object_number(gpdf_array_get(array, i), &lengths[i]) != GPDF_OK ||
        !(lengths[i] >= 0)) {
      note(in, GPDFSCENE_SKIPPED_DAMAGE);
      return;
    }
    total += lengths[i];
  }
  /* The list takes an odd number twice over, as the format reads it. */
  /* All zero is a solid line. */
  state->dash_count = total > 0 ? count : 0;
  state->dash_offset = offset > 0 ? offset : 0;
  memcpy(state->dashes, lengths, state->dash_count * sizeof lengths[0]);
}

static void set_width(Interpreter * in, double width) {
  if (width >= 0) {
    in->states[in->depth].width = width;
  }
  else {
    note(in, GPDFSCENE_SKIPPED_DAMAGE);
  }
}

static void set_style(Interpreter * in, uint32_t * field, double value) {
  if (value == 0 || value == 1 || value == 2) {
    *field = (uint32_t)value;
  }
  else {
    note(in, GPDFSCENE_SKIPPED_DAMAGE);
  }
}

static void set_cap(Interpreter * in, double value) {
  /* The format's 0, 1, 2 are the list's butt, round and square. */
  set_style(in, &in->states[in->depth].cap, value);
}

static void set_join(Interpreter * in, double value) {
  /* The format's 0, 1, 2 are the list's miter, round and bevel. */
  set_style(in, &in->states[in->depth].join, value);
}

static void set_miter(Interpreter * in, double limit) {
  /* A limit below 1 bevels every join, as 1 does. */
  in->states[in->depth].miter_limit =
      limit < 1 ? 1 : (limit > 65536 ? 65536 : limit);
}

/* The resource `name` of a category, or NULL. */
static GPDF_Result resource_of(Interpreter * in, const char * category,
    const GPDF_Object * name, const GPDF_Object ** out) {
  const GPDF_Object * dictionary = NULL;
  size_t length = 0;
  const char * key = name_of(name, &length);
  GPDF_Result result;
  *out = NULL;
  result = gpdf_doc_dictionary_get(
      in->doc, in->resources, category, &dictionary);
  if (result == GPDF_OK && key) {
    result = gpdf_doc_get(
        in->doc, gpdf_dictionary_find_bytes(dictionary, key, length), out);
  }
  return result;
}

static GPDF_Result state_value(Interpreter * in, const GPDF_Object * state,
    const char * key, const GPDF_Object ** out) {
  return gpdf_doc_dictionary_get(in->doc, state, key, out);
}

/* `gs`: the entries of an external graphics state that are drawn, and a note
 * of those that would change what is seen. */
static GPDFSCENE_Result apply_state(
    Interpreter * in, const GPDF_Object * name) {
  static const char * const keys[] = {
      "LW", "LC", "LJ", "ML", "D", "CA", "ca", "BM", "SMask"};
  enum { LW, LC, LJ, ML, D, CA, ca, BM, SMASK, KEYS };
  const GPDF_Object * state = NULL;
  const GPDF_Object * value[KEYS] = {0};
  GPDF_Result read = resource_of(in, "ExtGState", name, &state);
  bool transparent = false;
  double x = 0;
  int i;

  for (i = 0; i < KEYS && read == GPDF_OK; i++) {
    read = state_value(in, state, keys[i], &value[i]);
  }
  if (read != GPDF_OK) {
    return from_pdf(read);
  }
  if (gpdf_object_type(state) != GPDF_OBJECT_DICTIONARY) {
    note(in, GPDFSCENE_SKIPPED_DAMAGE);
    return GPDFSCENE_OK;
  }
  if (gpdf_object_number(value[LW], &x) == GPDF_OK) {
    set_width(in, x);
  }
  if (gpdf_object_number(value[LC], &x) == GPDF_OK) {
    set_cap(in, x);
  }
  if (gpdf_object_number(value[LJ], &x) == GPDF_OK) {
    set_join(in, x);
  }
  if (gpdf_object_number(value[ML], &x) == GPDF_OK) {
    set_miter(in, x);
  }
  if (gpdf_array_count(value[D]) == 2 &&
      gpdf_object_number(gpdf_array_get(value[D], 1), &x) == GPDF_OK) {
    const GPDF_Object * lengths = NULL;
    read = gpdf_doc_get(in->doc, gpdf_array_get(value[D], 0), &lengths);
    if (read != GPDF_OK) {
      return from_pdf(read);
    }
    set_dashes(in, lengths, x);
  }
  for (i = CA; i <= ca; i++) {
    transparent |=
        gpdf_object_number(value[i], &x) == GPDF_OK && x < 1;
  }
  if (gpdf_object_type(value[BM]) == GPDF_OBJECT_ARRAY) {
    transparent = true;
  }
  else if (gpdf_object_type(value[BM]) == GPDF_OBJECT_NAME) {
    transparent |=
        !is_name(value[BM], "Normal") && !is_name(value[BM], "Compatible");
  }
  if (gpdf_object_type(value[SMASK]) == GPDF_OBJECT_DICTIONARY) {
    transparent = true;
  }
  if (transparent) {
    note(in, GPDFSCENE_SKIPPED_GRAPHICS_STATE);
  }
  return GPDFSCENE_OK;
}

/* ---- What is not drawn -------------------------------------------------- */

/* Mark the display list where something is left out (PH1 to PH3 of the
 * list's contract): nothing stands in for it, and a sink reports it. */
static GPDFSCENE_Result placeholder(Interpreter * in, uint16_t code,
    const double * box, const GSHGEOM_Map * map) {
  return from_scene(in,
      gshscene_list_placeholder(in->list, GSHSCENE_PLACEHOLDER_SOURCE_PDF,
          code, 0, box, map, 0, 0.0));
}

/* `count` numbers of an array held under `key`. */
static bool numbers_of(Interpreter * in, const GPDF_Object * dictionary,
    const char * key, double * out, size_t count, GPDF_Result * read) {
  const GPDF_Object * array = NULL;
  size_t i;
  *read = gpdf_doc_dictionary_get(in->doc, dictionary, key, &array);
  if (*read != GPDF_OK || gpdf_array_count(array) != count) {
    return false;
  }
  for (i = 0; i < count; i++) {
    const GPDF_Object * value = NULL;
    *read = gpdf_doc_get(in->doc, gpdf_array_get(array, i), &value);
    if (*read != GPDF_OK || gpdf_object_number(value, &out[i]) != GPDF_OK) {
      return false;
    }
  }
  return true;
}

/* The box `user` takes in the space under `matrix`, marked on the page; false
 * where the list cannot take it, or enough have been. */
static bool boxed(Interpreter * in, uint16_t code, const double * user,
    Matrix matrix, GPDFSCENE_Result * result) {
  Matrix m = multiply(matrix, in->page);
  const double linear[4] = {m.a, m.c, m.b, m.d};
  const double move[2] = {m.e, m.f};
  const double box[4] = {user[0] < user[2] ? user[0] : user[2],
      user[1] < user[3] ? user[1] : user[3],
      user[0] < user[2] ? user[2] : user[0],
      user[1] < user[3] ? user[3] : user[1]};
  GSHGEOM_Map map;
  GSHSCENE_Result pushed;
  if (in->boxed >= MOST_BOXED ||
      gshgeom_map_from_matrix(2, linear, move, &map) != GSHGEOM_OK) {
    return false;
  }
  pushed = gshscene_list_placeholder(in->list,
      GSHSCENE_PLACEHOLDER_SOURCE_PDF, code, 0, box, &map, 0, 0.0);
  if (pushed == GSHSCENE_ERR_INVALID) {
    return false;
  }
  *result = from_scene(in, pushed);
  in->boxed++;
  return true;
}

/* An image fills the unit square of the space in force (8.9.4). */
static GPDFSCENE_Result left_image(Interpreter * in) {
  static const double unit[4] = {0, 0, 1, 1};
  GPDFSCENE_Result result = GPDFSCENE_OK;
  if (!boxed(in, GSHSCENE_PLACEHOLDER_PDF_IMAGE, unit,
          in->states[in->depth].ctm, &result)) {
    in->loose_image = true;
  }
  return result;
}

/* `Do`: where the form or image would have been.  One that cannot be read is
 * still marked, with no box. */
static GPDFSCENE_Result left_xobject(
    Interpreter * in, const GPDF_Object * name) {
  const GPDF_Object * object = NULL;
  const GPDF_Object * subtype = NULL;
  double box[4];
  double m[6] = {1, 0, 0, 1, 0, 0};
  GPDFSCENE_Result result = GPDFSCENE_OK;
  GPDF_Result read = resource_of(in, "XObject", name, &object);
  if (read == GPDF_OK) {
    read = gpdf_doc_dictionary_get(in->doc, object, "Subtype", &subtype);
  }
  if (read == GPDF_OK && is_name(subtype, "Image")) {
    return left_image(in);
  }
  if (read == GPDF_OK && is_name(subtype, "Form")) {
    GPDF_Result ignored = GPDF_OK;
    (void)numbers_of(in, object, "Matrix", m, 6, &ignored);
    if (ignored != GPDF_ERR_OOM &&
        numbers_of(in, object, "BBox", box, 4, &read) &&
        boxed(in, GSHSCENE_PLACEHOLDER_PDF_XOBJECT, box,
            multiply((Matrix){m[0], m[1], m[2], m[3], m[4], m[5]},
                in->states[in->depth].ctm),
            &result)) {
      return result;
    }
    if (ignored == GPDF_ERR_OOM) {
      read = ignored;
    }
  }
  if (read == GPDF_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  in->loose_xobject = true;
  return result;
}

/* One with no box for each kind of thing left out whose place is not known. */
static GPDFSCENE_Result left_unplaced(Interpreter * in) {
  const struct {
    bool left;
    uint16_t code;
  } kinds[] = {
      {in->report.count[GPDFSCENE_SKIPPED_TEXT] > 0,
          GSHSCENE_PLACEHOLDER_PDF_TEXT},
      {in->loose_xobject, GSHSCENE_PLACEHOLDER_PDF_XOBJECT},
      {in->loose_image, GSHSCENE_PLACEHOLDER_PDF_IMAGE},
      {in->report.count[GPDFSCENE_SKIPPED_SHADING] > 0,
          GSHSCENE_PLACEHOLDER_PDF_SHADING},
      {in->report.count[GPDFSCENE_SKIPPED_COLOR] > 0,
          GSHSCENE_PLACEHOLDER_PDF_COLOR},
      {in->report.count[GPDFSCENE_SKIPPED_DAMAGE] > 0,
          GSHSCENE_PLACEHOLDER_PDF_DAMAGE},
  };
  GPDFSCENE_Result result = GPDFSCENE_OK;
  size_t i;
  for (i = 0; i < sizeof kinds / sizeof kinds[0]; i++) {
    if (kinds[i].left && result == GPDFSCENE_OK) {
      result = placeholder(in, kinds[i].code, NULL, NULL);
    }
  }
  return result;
}

/* ---- Color -------------------------------------------------------------- */

static size_t components(Space space) {
  return space == SPACE_GRAY ? 1 : space == SPACE_RGB ? 3 : 4;
}

/* A space starts at black (8.6.8). */
static void set_space(Color * color, Space space) {
  memset(color, 0, sizeof *color);
  color->space = space;
  if (space == SPACE_CMYK) {
    color->c[3] = 1;
  }
}

static void set_color(
    Color * color, Space space, const GPDF_Operation * op) {
  size_t i;
  color->space = space;
  for (i = 0; i < components(space); i++) {
    double value = number(op, i);
    color->c[i] = value > 0 ? (value < 1 ? value : 1) : 0;
  }
}

/* `sc` and `scn`: components of the space in force.  An unknown space's are
 * not read. */
static void set_components(
    Interpreter * in, Color * color, const GPDF_Operation * op) {
  size_t need;
  size_t i;
  if (color->space == SPACE_UNKNOWN) {
    return;
  }
  need = components(color->space);
  if (op->count != need) {
    note(in, GPDFSCENE_SKIPPED_DAMAGE);
    return;
  }
  for (i = 0; i < need; i++) {
    double ignored;
    if (gpdf_object_number(op->operands[i], &ignored) != GPDF_OK) {
      note(in, GPDFSCENE_SKIPPED_DAMAGE);
      return;
    }
  }
  set_color(color, color->space, op);
}

/* `cs` and `CS`: the device spaces by name; every other is not yet known. */
static void set_named_space(Color * color, const GPDF_Object * name) {
  set_space(color,
      is_name(name, "DeviceGray")      ? SPACE_GRAY
          : is_name(name, "DeviceRGB") ? SPACE_RGB
          : is_name(name, "DeviceCMYK") ? SPACE_CMYK
                                        : SPACE_UNKNOWN);
}

/* ---- Operators ---------------------------------------------------------- */

typedef enum {
  OP_SAVE, OP_RESTORE, OP_CONCAT, OP_WIDTH, OP_CAP, OP_JOIN, OP_MITER, OP_DASH,
  OP_IGNORED, OP_GS, OP_MOVE, OP_LINE, OP_CUBIC, OP_CUBIC_V, OP_CUBIC_Y,
  OP_CLOSE, OP_RECTANGLE, OP_STROKE, OP_CLOSE_STROKE, OP_FILL, OP_FILL_EVEN,
  OP_FILL_STROKE, OP_FILL_STROKE_EVEN, OP_CLOSE_FILL_STROKE,
  OP_CLOSE_FILL_STROKE_EVEN, OP_END, OP_CLIP, OP_CLIP_EVEN, OP_GRAY_FILL,
  OP_GRAY_STROKE, OP_RGB_FILL, OP_RGB_STROKE, OP_CMYK_FILL, OP_CMYK_STROKE,
  OP_SPACE_FILL, OP_SPACE_STROKE, OP_COLOR_FILL, OP_COLOR_STROKE, OP_TEXT,
  OP_XOBJECT, OP_IMAGE, OP_SHADING, OP_MARKED, OP_BEGIN_COMPATIBILITY,
  OP_END_COMPATIBILITY, OP_TEXT_MODE, OP_BEGIN_TEXT, OP_END_TEXT
} Action;

#define IGNORED_TEXT "Text state, which only text uses: ignored."

/* Every operator of ISO 32000-1 Annex A.  `documentation/operators.md` lists
 * them, which a test holds to this table. */
static const struct {
  gpdfscene_Operator entry;
  Action action;
} OPERATORS[] = {
    {{"q", "", "Saved."}, OP_SAVE},
    {{"Q", "", "Restored, with the clips made since."}, OP_RESTORE},
    {{"cm", "nnnnnn", "Applied."}, OP_CONCAT},
    {{"w", "n", "Applied; 0 is a hairline."}, OP_WIDTH},
    {{"J", "n", "Applied."}, OP_CAP},
    {{"j", "n", "Applied."}, OP_JOIN},
    {{"M", "n", "Applied."}, OP_MITER},
    {{"d", "an", "Applied."}, OP_DASH},
    {{"ri", "N", "Ignored: it chooses how a color is converted."}, OP_IGNORED},
    {{"i", "n", "Ignored: a tolerance for flattening."}, OP_IGNORED},
    {{"gs", "N", "Line width, cap, join, miter limit and dashes applied; "
                 "transparency reported."}, OP_GS},
    {{"m", "nn", "Drawn."}, OP_MOVE},
    {{"l", "nn", "Drawn."}, OP_LINE},
    {{"c", "nnnnnn", "Drawn."}, OP_CUBIC},
    {{"v", "nnnn", "Drawn."}, OP_CUBIC_V},
    {{"y", "nnnn", "Drawn."}, OP_CUBIC_Y},
    {{"h", "", "Drawn."}, OP_CLOSE},
    {{"re", "nnnn", "Drawn."}, OP_RECTANGLE},
    {{"S", "", "Drawn."}, OP_STROKE},
    {{"s", "", "Drawn."}, OP_CLOSE_STROKE},
    {{"f", "", "Drawn."}, OP_FILL},
    {{"F", "", "Drawn, as `f`."}, OP_FILL},
    {{"f*", "", "Drawn."}, OP_FILL_EVEN},
    {{"B", "", "Drawn."}, OP_FILL_STROKE},
    {{"B*", "", "Drawn."}, OP_FILL_STROKE_EVEN},
    {{"b", "", "Drawn."}, OP_CLOSE_FILL_STROKE},
    {{"b*", "", "Drawn."}, OP_CLOSE_FILL_STROKE_EVEN},
    {{"n", "", "The path ended without painting."}, OP_END},
    {{"W", "", "Clipped."}, OP_CLIP},
    {{"W*", "", "Clipped."}, OP_CLIP_EVEN},
    {{"g", "n", "Applied."}, OP_GRAY_FILL},
    {{"G", "n", "Applied."}, OP_GRAY_STROKE},
    {{"rg", "nnn", "Applied."}, OP_RGB_FILL},
    {{"RG", "nnn", "Applied."}, OP_RGB_STROKE},
    {{"k", "nnnn", "Applied, by the simple formula."}, OP_CMYK_FILL},
    {{"K", "nnnn", "Applied, by the simple formula."}, OP_CMYK_STROKE},
    {{"cs", "N", "The device spaces; painting in any other is reported."},
        OP_SPACE_FILL},
    {{"CS", "N", "The device spaces; painting in any other is reported."},
        OP_SPACE_STROKE},
    {{"sc", "*", "Applied in a device space."}, OP_COLOR_FILL},
    {{"SC", "*", "Applied in a device space."}, OP_COLOR_STROKE},
    {{"scn", "*", "Applied in a device space."}, OP_COLOR_FILL},
    {{"SCN", "*", "Applied in a device space."}, OP_COLOR_STROKE},
    {{"BT", "", "Begins a text object. Text is not drawn."}, OP_BEGIN_TEXT},
    {{"ET", "", "After text shown in a clipping mode, nothing more is drawn until "
                 "`Q`: its outlines are not known."},
        OP_END_TEXT},
    {{"Tc", "n", IGNORED_TEXT}, OP_IGNORED},
    {{"Tw", "n", IGNORED_TEXT}, OP_IGNORED},
    {{"Tz", "n", IGNORED_TEXT}, OP_IGNORED},
    {{"TL", "n", IGNORED_TEXT}, OP_IGNORED},
    {{"Tf", "Nn", IGNORED_TEXT}, OP_IGNORED},
    {{"Tr", "n", "Only whether the mode clips is read."}, OP_TEXT_MODE},
    {{"Ts", "n", IGNORED_TEXT}, OP_IGNORED},
    {{"Td", "nn", IGNORED_TEXT}, OP_IGNORED},
    {{"TD", "nn", IGNORED_TEXT}, OP_IGNORED},
    {{"Tm", "nnnnnn", IGNORED_TEXT}, OP_IGNORED},
    {{"T*", "", IGNORED_TEXT}, OP_IGNORED},
    {{"Tj", "s", "Not drawn: reported."}, OP_TEXT},
    {{"'", "s", "Not drawn: reported."}, OP_TEXT},
    {{"\"", "nns", "Not drawn: reported."}, OP_TEXT},
    {{"TJ", "a", "Not drawn: reported."}, OP_TEXT},
    {{"d0", "nn", "A glyph's metrics, outside a page's content: ignored."},
        OP_IGNORED},
    {{"d1", "nnnnnn", "A glyph's metrics, outside a page's content: ignored."},
        OP_IGNORED},
    {{"Do", "N", "Not drawn: reported."}, OP_XOBJECT},
    {{"BI", "?", "Not drawn: reported."}, OP_IMAGE},
    {{"sh", "N", "Not drawn: reported."}, OP_SHADING},
    {{"MP", "N", "Ignored: marks a point."}, OP_IGNORED},
    {{"DP", "N?", "Ignored: marks a point."}, OP_IGNORED},
    {{"BMC", "N", "Ignored: marks a sequence."}, OP_IGNORED},
    {{"BDC", "N?", "Ignored; optional content is drawn and reported."},
        OP_MARKED},
    {{"EMC", "", "Ignored."}, OP_IGNORED},
    {{"BX", "", "Operators not in this table are passed over in silence."},
        OP_BEGIN_COMPATIBILITY},
    {{"EX", "", "Ends `BX`."}, OP_END_COMPATIBILITY},
};

#define OPERATOR_COUNT (sizeof OPERATORS / sizeof OPERATORS[0])

const gpdfscene_Operator * gpdfscene_operator_at(size_t index) {
  return index < OPERATOR_COUNT ? &OPERATORS[index].entry : NULL;
}

/* Whether the operands are what the table asks for.  More than asked for are
 * allowed, and the last are taken, as readers do. */
static bool fits(const char * spec, GPDF_Operation * op) {
  size_t need = strlen(spec);
  size_t i;
  if (spec[0] == '*') {
    return true;
  }
  if (op->count < need) {
    return false;
  }
  op->operands += op->count - need;
  op->count = need;
  for (i = 0; i < need; i++) {
    GPDF_ObjectType type = gpdf_object_type(op->operands[i]);
    bool good = spec[i] == 'n'
        ? type == GPDF_OBJECT_INTEGER || type == GPDF_OBJECT_REAL
        : spec[i] == 'N'   ? type == GPDF_OBJECT_NAME
        : spec[i] == 'a'   ? type == GPDF_OBJECT_ARRAY
        : spec[i] == 's'   ? type == GPDF_OBJECT_STRING
                           : true;
    if (!good) {
      return false;
    }
  }
  return true;
}

static GPDFSCENE_Result perform(
    Interpreter * in, Action action, const GPDF_Operation * op) {
  State * state = &in->states[in->depth];
  GPDFSCENE_Result result = GPDFSCENE_OK;
  double p[6] = {0};
  size_t i;

  for (i = 0; i < op->count && i < 6; i++) {
    p[i] = number(op, i);
  }
  switch (action) {
  case OP_SAVE:
    if (in->too_deep || in->depth + 1 == MOST_STATES) {
      in->too_deep++;
      note(in, GPDFSCENE_SKIPPED_DAMAGE);
    }
    else {
      in->states[in->depth + 1] = *state;
      in->states[++in->depth].clips = 0;
    }
    break;
  case OP_RESTORE:
    if (in->too_deep) {
      in->too_deep--;
    }
    else if (!in->depth) {
      note(in, GPDFSCENE_SKIPPED_DAMAGE);
    }
    else {
      result = pop_clips(in);
      in->depth--;
    }
    break;
  case OP_CONCAT:
    state->ctm =
        multiply((Matrix){p[0], p[1], p[2], p[3], p[4], p[5]}, state->ctm);
    break;
  case OP_WIDTH:
    set_width(in, p[0]);
    break;
  case OP_CAP:
    set_cap(in, p[0]);
    break;
  case OP_JOIN:
    set_join(in, p[0]);
    break;
  case OP_MITER:
    set_miter(in, p[0]);
    break;
  case OP_DASH:
    set_dashes(in, op->operands[0], p[1]);
    break;
  case OP_IGNORED:
    break;
  case OP_GS:
    result = apply_state(in, op->operands[0]);
    break;
  case OP_MOVE:
    result = move_to(in, p[0], p[1]);
    break;
  case OP_LINE:
    result = line_to(in, p[0], p[1]);
    break;
  case OP_CUBIC:
    result = cubic_to(in, p);
    break;
  case OP_CUBIC_V: {
    const double q[6] = {
        in->current[0], in->current[1], p[0], p[1], p[2], p[3]};
    result = cubic_to(in, q);
    break;
  }
  case OP_CUBIC_Y: {
    const double q[6] = {p[0], p[1], p[2], p[3], p[2], p[3]};
    result = cubic_to(in, q);
    break;
  }
  case OP_CLOSE:
    result = close_subpath(in);
    break;
  case OP_RECTANGLE:
    result = move_to(in, p[0], p[1]);
    if (result == GPDFSCENE_OK && in->has_current) {
      result = line_to(in, p[0] + p[2], p[1]);
    }
    if (result == GPDFSCENE_OK && in->has_current) {
      result = line_to(in, p[0] + p[2], p[1] + p[3]);
    }
    if (result == GPDFSCENE_OK && in->has_current) {
      result = line_to(in, p[0], p[1] + p[3]);
    }
    if (result == GPDFSCENE_OK) {
      result = close_subpath(in);
    }
    break;
  case OP_STROKE:
    result = end_path(in, -1, true);
    break;
  case OP_CLOSE_STROKE:
    result = close_subpath(in);
    if (result == GPDFSCENE_OK) {
      result = end_path(in, -1, true);
    }
    break;
  case OP_FILL:
    result = end_path(in, GSHGEOM_FILL_NONZERO, false);
    break;
  case OP_FILL_EVEN:
    result = end_path(in, GSHGEOM_FILL_EVEN_ODD, false);
    break;
  case OP_FILL_STROKE:
    result = end_path(in, GSHGEOM_FILL_NONZERO, true);
    break;
  case OP_FILL_STROKE_EVEN:
    result = end_path(in, GSHGEOM_FILL_EVEN_ODD, true);
    break;
  case OP_CLOSE_FILL_STROKE:
  case OP_CLOSE_FILL_STROKE_EVEN:
    result = close_subpath(in);
    if (result == GPDFSCENE_OK) {
      result = end_path(in,
          action == OP_CLOSE_FILL_STROKE ? GSHGEOM_FILL_NONZERO
                                         : GSHGEOM_FILL_EVEN_ODD,
          true);
    }
    break;
  case OP_END:
    result = end_path(in, -1, false);
    break;
  case OP_CLIP:
    in->clip_rule = GSHGEOM_FILL_NONZERO;
    break;
  case OP_CLIP_EVEN:
    in->clip_rule = GSHGEOM_FILL_EVEN_ODD;
    break;
  case OP_GRAY_FILL:
    set_color(&state->fill, SPACE_GRAY, op);
    break;
  case OP_GRAY_STROKE:
    set_color(&state->stroke, SPACE_GRAY, op);
    break;
  case OP_RGB_FILL:
    set_color(&state->fill, SPACE_RGB, op);
    break;
  case OP_RGB_STROKE:
    set_color(&state->stroke, SPACE_RGB, op);
    break;
  case OP_CMYK_FILL:
    set_color(&state->fill, SPACE_CMYK, op);
    break;
  case OP_CMYK_STROKE:
    set_color(&state->stroke, SPACE_CMYK, op);
    break;
  case OP_SPACE_FILL:
    set_named_space(&state->fill, op->operands[0]);
    break;
  case OP_SPACE_STROKE:
    set_named_space(&state->stroke, op->operands[0]);
    break;
  case OP_COLOR_FILL:
    set_components(in, &state->fill, op);
    break;
  case OP_COLOR_STROKE:
    set_components(in, &state->stroke, op);
    break;
  case OP_TEXT:
    note(in, GPDFSCENE_SKIPPED_TEXT);
    in->text_clips |= state->text_mode >= 4;
    break;
  case OP_TEXT_MODE:
    if (p[0] >= 0 && p[0] <= 7) {
      state->text_mode = (uint32_t)p[0];
    }
    else {
      note(in, GPDFSCENE_SKIPPED_DAMAGE);
    }
    break;
  case OP_BEGIN_TEXT:
    in->text_clips = false;
    break;
  case OP_END_TEXT:
    /* The clip is the text's outlines; painting over all of it would be
     * wrong, so nothing is painted. */
    if (in->text_clips) {
      in->text_clips = false;
      result = clip_everything(in);
    }
    break;
  case OP_XOBJECT:
    note(in, GPDFSCENE_SKIPPED_XOBJECT);
    result = left_xobject(in, op->operands[0]);
    break;
  case OP_IMAGE:
    note(in, GPDFSCENE_SKIPPED_IMAGE);
    result = left_image(in);
    break;
  case OP_SHADING:
    note(in, GPDFSCENE_SKIPPED_SHADING);
    break;
  case OP_MARKED:
    if (is_name(op->operands[0], "OC")) {
      note(in, GPDFSCENE_SKIPPED_OPTIONAL);
    }
    break;
  case OP_BEGIN_COMPATIBILITY:
    in->compatibility++;
    break;
  case OP_END_COMPATIBILITY:
    if (in->compatibility) {
      in->compatibility--;
    }
    break;
  }
  return result;
}

static GPDFSCENE_Result run(
    Interpreter * in, GPDF_Content * content) {
  for (;;) {
    GPDF_Operation op;
    GPDFSCENE_Result result;
    size_t i;
    GPDF_Result read = gpdf_content_next(content, &op);
    if (read != GPDF_OK) {
      return from_pdf(read);
    }
    if (!op.name) {
      return GPDFSCENE_OK;
    }
    for (i = 0; i < OPERATOR_COUNT; i++) {
      if (strlen(OPERATORS[i].entry.name) == op.name_length &&
          memcmp(OPERATORS[i].entry.name, op.name, op.name_length) == 0) {
        break;
      }
    }
    if (i == OPERATOR_COUNT) {
      if (!in->compatibility) {
        note(in, GPDFSCENE_SKIPPED_OPERATOR);
      }
      continue;
    }
    if (!fits(OPERATORS[i].entry.operands, &op)) {
      note(in, GPDFSCENE_SKIPPED_DAMAGE);
      continue;
    }
    result = perform(in, OPERATORS[i].action, &op);
    if (result != GPDFSCENE_OK) {
      return result;
    }
  }
}

/* ---- The page ----------------------------------------------------------- */

/* From user space to the page as shown: the crop box's corner that is shown at
 * the top left goes to the origin, y down (8.3.2.3). */
static Matrix page_matrix(const GPDF_Page * page, double * width,
    double * height) {
  const GPDF_Rect * box = &page->crop;
  double u = page->user_unit;
  double w = (box->right - box->left) * u;
  double h = (box->top - box->bottom) * u;
  Matrix m;
  *width = page->rotate % 180 ? h : w;
  *height = page->rotate % 180 ? w : h;
  switch (page->rotate) {
  case 90:
    m = (Matrix){0, u, u, 0, -box->bottom * u, -box->left * u};
    break;
  case 180:
    m = (Matrix){-u, 0, 0, u, box->right * u, -box->bottom * u};
    break;
  case 270:
    m = (Matrix){0, -u, -u, 0, box->top * u, box->right * u};
    break;
  default:
    m = (Matrix){u, 0, 0, -u, -box->left * u, box->top * u};
    break;
  }
  return m;
}

GPDFSCENE_Result gpdfscene_page_size(
    GPDF_Doc * doc, size_t page, double * width, double * height) {
  GPDF_Page found;
  GPDF_Result result;
  if (!doc || !width || !height) {
    return GPDFSCENE_ERR_INVALID;
  }
  result = gpdf_doc_page(doc, page, &found);
  if (result != GPDF_OK) {
    return from_pdf(result);
  }
  (void)page_matrix(&found, width, height);
  return GPDFSCENE_OK;
}

/* Clip to the page, carry its content out, and pop whatever it left open. */
static GPDFSCENE_Result draw(Interpreter * in, GPDF_Content * content,
    double width, double height) {
  Matrix page = in->page;
  GPDFSCENE_Result result;

  in->page = (Matrix){1, 0, 0, 1, 0, 0};
  result = move_to(in, 0, 0);
  if (result == GPDFSCENE_OK && in->has_current) {
    result = line_to(in, width, 0);
  }
  if (result == GPDFSCENE_OK && in->has_current) {
    result = line_to(in, width, height);
  }
  if (result == GPDFSCENE_OK && in->has_current) {
    result = line_to(in, 0, height);
  }
  if (result == GPDFSCENE_OK) {
    in->clip_rule = GSHGEOM_FILL_NONZERO;
    result = end_path(in, -1, false);
  }
  in->page = page;
  if (result == GPDFSCENE_OK) {
    result = run(in, content);
  }
  /* The page's clip is the outermost, so every state's are popped with it,
   * after an error too. */
  for (;;) {
    GPDFSCENE_Result popped = pop_clips(in);
    if (result == GPDFSCENE_OK) {
      result = popped;
    }
    if (!in->depth) {
      break;
    }
    in->depth--;
  }
  if (result == GPDFSCENE_OK) {
    result = left_unplaced(in);
  }
  return result;
}

GPDFSCENE_Result gpdfscene_render_page(GPDF_Doc * doc, size_t page,
    GSHSCENE_Store * store, GSHSCENE_List * list,
    const GPDF_Allocator * allocator, GPDFSCENE_Page_Report * report) {
  GPDF_Page found;
  GPDF_Decoded data;
  GPDF_Content * content = NULL;
  Interpreter * in;
  GPDF_Result read;
  GPDFSCENE_Result result;
  double width = 0;
  double height = 0;

  if (report) {
    memset(report, 0, sizeof *report);
  }
  if (!doc || !store || !list) {
    return GPDFSCENE_ERR_INVALID;
  }
  if (!allocator) {
    allocator = gpdf_allocator_default();
  }
  read = gpdf_doc_page(doc, page, &found);
  if (read != GPDF_OK) {
    return from_pdf(read);
  }
  in = allocator->calloc_fn(allocator->ctx, 1, sizeof *in);
  if (!in) {
    return GPDFSCENE_ERR_OOM;
  }
  read = gpdf_doc_page_content(doc, &found, allocator, &data);
  if (read == GPDF_OK) {
    read = gpdf_content_create(
        allocator, NULL, NULL, data.data, data.length, &content);
  }
  if (read != GPDF_OK) {
    result = from_pdf(read);
  }
  else {
    State * state = &in->states[0];
    in->doc = doc;
    in->resources = found.resources;
    in->store = store;
    in->list = list;
    in->page = page_matrix(&found, &width, &height);
    in->clip_rule = -1;
    state->ctm = (Matrix){1, 0, 0, 1, 0, 0};
    set_space(&state->fill, SPACE_GRAY);
    set_space(&state->stroke, SPACE_GRAY);
    state->width = 1;
    state->miter_limit = 10;
    result = draw(in, content, width, height);
    drop_path(in);
  }
  if (report) {
    *report = in->report;
  }
  gpdf_content_destroy(content);
  gpdf_decoded_clear(&data, allocator);
  allocator->free_fn(allocator->ctx, in);
  return result;
}

const char * gpdfscene_feature_string(GPDFSCENE_Feature feature) {
  static const char * const names[GPDFSCENE_FEATURE_COUNT] = {"text",
      "xobject", "inline image", "shading", "color space", "transparency",
      "optional content", "unknown operator", "damage", "approximated CMYK"};
  return (unsigned)feature < GPDFSCENE_FEATURE_COUNT ? names[feature]
                                                     : "unknown";
}

bool gpdfscene_report_complete(const GPDFSCENE_Page_Report * report) {
  int i;
  if (!report) {
    return false;
  }
  for (i = 0; i < GPDFSCENE_FEATURE_COUNT; i++) {
    if (i != GPDFSCENE_APPROXIMATED_CMYK && report->count[i]) {
      return false;
    }
  }
  return true;
}
