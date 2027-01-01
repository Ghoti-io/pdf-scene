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
#include <ghoti.io/pdf/annotation.h>
#include <ghoti.io/pdf/filter.h>
#include <ghoti.io/pdf/layer.h>
#include <ghoti.io/pdf/page.h>
#include <ghoti.io/shape-geometry/map.h>
#include <ghoti.io/shape-geometry/path.h>
#include <ghoti.io/shape-scene/clip_union.h>
#include <ghoti.io/shape-scene/list.h>
#include <ghoti.io/pdf/text.h>
#include <ghoti.io/shape-scene/mask.h>
#include <ghoti.io/shape-scene/pattern.h>
#include <ghoti.io/pdf-scene/function.h>
#include <ghoti.io/math/math.h>
#include <ghoti.io/shape-scene/report.h>
#include <ghoti.io/shape-scene/resource.h>
#include <ghoti.io/shape-scene/stroke.h>
#include <ghoti.io/shape-scene/glyph.h>
#include <ghoti.io/shape-scene/image.h>
#include <ghoti.io/shape-scene/image_paint.h>

#include <stdbool.h>
#include <math.h>
#include <string.h>

#include "../check/seen.h"
#include "../color/color.h"
#include "../image/image.h"
#include "../extract/extract.h"
#include "../shading/shading.h"
#include "../text/cmap.h"
#include "../text/font.h"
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
/* How deep forms are drawn in one another, which is as deep as a display
 * list's pictures go by default. */
#define MOST_FORMS 32
/* The most operators run inside forms for one page.  Each is run once for a
 * form and the state it is drawn in, so only a page made to is near it. */
#define MOST_FORM_OPERATORS 10000000
/* How deep marked content may hide what is in it. */
#define MOST_MARKS 256

/* A form's box past this many units, more than any page is wide, is cut to
 * what each placement can show, so that a matrix that enlarges cannot take it
 * out of a rasterizer's reach. */
#define VAST 1e5
/* The forms of a page are found by their object numbers. */
#define FORM_BUCKETS 256
/* Each function-based shading costs some tens of thousands of evaluations. */
#define MOST_SAMPLED_SHADINGS 64
/* A matrix as the format writes it: x' = a x + c y + e, y' = b x + d y + f. */
typedef struct Matrix {
  double a, b, c, d, e, f;
} Matrix;

/* A shading read for one intent and set of resources. */
typedef struct Shaded {
  struct Shaded * next;
  const GPDF_Object * object;
  const GPDF_Object * resources;
  int intent;
  gpdfscene_Shading * shading; /* NULL for one that is not drawn. */
} Shaded;

typedef struct Color {
  const gpdfscene_Space * space; /* NULL for one that is not drawn. */
  double c[GPDFSCENE_MOST_COMPONENTS];
  /* In a pattern space: the shading to paint with, or the tile, with its
   * cell and steps; both NULL for a pattern that is not drawn.  `base` takes
   * the pattern's space to the space the list is recorded from. */
  bool patterned;
  const gpdfscene_Shading * shading;
  const GSHSCENE_Resource * tile;
  double cell[4];
  double step[2];
  bool tinted; /* Uncolored: the tile is painted in `space` and `c`. */
  Matrix base;
} Color;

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

/* A soft mask read for one state dictionary. */
typedef struct Masked {
  struct Masked * next;
  const GPDF_Object * object;
  const GSHSCENE_Resource * mask;
  /* The mask's space to the space of the content `gs` was met in. */
  Matrix map;
} Masked;

/* An image XObject already read. */
typedef struct Loaded_Image {
  struct Loaded_Image * next;
  GPDF_Ref ref;
  int intent;
  const GPDF_Object * resources;
  gpdfscene_Image image;
} Loaded_Image;

/* What a `/TR` or `/TR2` makes of each of red, green and blue (10.4). */
typedef struct Transfer {
  struct Transfer * next;
  const GPDF_Object * source; /* What was read, to read it once. */
  float table[3][256];
} Transfer;

typedef struct State {
  Matrix ctm;
  /* Transparency (11): the constant alphas, the blend mode, and the soft
   * mask with where it lies in the space of the list being recorded. */
  double fill_alpha;
  double stroke_alpha;
  uint32_t blend; /* A GSHSCENE_Composite. */
  const Masked * mask; /* NULL for none. */
  Matrix mask_map;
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
  int intent;         /* `ri`, as `color` numbers them. */
  const Transfer * transfer; /* NULL for none. */
  /* While text is collected: the box, in page space, that the paths clipped
   * to leave. */
  double within[4]; /* x0, y0, x1, y1. */
  /* Text state (9.3). */
  const gpdfscene_Font * font; /* NULL until `Tf` names one. */
  double size;
  double char_space;
  double word_space;
  double scale; /* `Tz`, as a fraction. */
  /* How much larger the page is than the list being recorded, as a power of
   * two: forms are recorded in their own space. */
  int zoom;
  double leading;
  double rise;
} State;

/* What a form drawn under one inherited state came to. */
typedef struct Drawing {
  struct Drawing * next;
  State inherited; /* Its matrix and clips are not part of it. */
  bool uncolored;  /* An uncolored tile's. */
  const GSHSCENE_Resource * picture;
  uint32_t count[GPDFSCENE_FEATURE_COUNT]; /* Left out, each time it is. */
} Drawing;

/* A form XObject read once for the page. */
typedef struct Form {
  struct Form * next;
  GPDF_Ref ref;
  const GPDF_Object * resources; /* Those it is drawn with. */
  GPDF_Decoded content;
  double box[4];
  Matrix matrix;
  bool glyph; /* A Type 3 font's: it has no box to clip to. */
  bool tile;  /* A pattern's cell, which the paint clips to. */
  bool group; /* A transparency group, */
  bool isolated;
  bool knockout;
  bool foreign; /* whose space the target's is not. */
  Drawing * drawings;
  bool open; /* Being drawn, so that drawing it again would not end. */
  bool vast; /* Its box passes VAST. */
} Form;

/* A font read once for the page. */
typedef struct Loaded {
  struct Loaded * next;
  const GPDF_Object * object;
  gpdfscene_Font * font;
} Loaded;

struct gpdfscene_Interpreter {
  GPDF_Doc * doc;
  const GPDF_Object * resources;
  GSHSCENE_Store * store;
  GSHSCENE_List * list;
  GPDFSCENE_Page_Report report;
  Matrix page; /* User space at the start to the page as shown. */
  gpdfscene_Colors * colors;
  Loaded * fonts;
  Masked * masks;
  Transfer * transfers;
  Shaded * shaded;
  /* All that can be seen of the list being recorded, in its space: the page,
   * or the box of a form. */
  double extent[4];
  Loaded_Image * images;
  const GSHSCENE_Resource * square; /* The unit square an image fills. */
  bool foreign; /* The group in hand states a space not blended in. */
  GPDFSCENE_Find_Font find_font;
  void * find_font_user;
  const void * cmap_data; /* The predefined CMaps, or NULL. */
  size_t cmap_data_size;
  const GFNT_Limits * font_limits;
  uint64_t most_pixels; /* An image's. */
  GPDFSCENE_Originals * originals;
  Matrix text;      /* Tm. */
  Matrix line;      /* Tlm. */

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
  /* The text object in hand: whether it shows text that clips, whether any
   * of that cannot be had, and the runs that make the clip. */
  bool text_clips;
  bool clip_lost;
  GSHSCENE_Clip_Member * members;
  size_t member_count;
  size_t member_room;
  bool in_glyph;  /* The content in hand draws a Type 3 glyph, */
  bool uncolored; /* one that `d1` says takes the color it is drawn in. */

  const GPDF_Allocator * allocator;
  Form * forms[FORM_BUCKETS];
  size_t form_depth;
  size_t form_operators;
  size_t floor; /* The first state of the content in hand. */

  /* Marked content: whether each open sequence is what hides. */
  bool marks[MOST_MARKS];
  size_t mark_count;
  size_t marks_too_deep;
  size_t hidden; /* Open sequences that hide. */
  size_t sampled; /* Function-based shadings read. */
  /* Where the page's text is gathered, NULL while drawing only; what places
   * the content in hand on the page; and each open sequence's content id and
   * replacement text. */
  GPDFSCENE_Text * collect;
  const gpdfscene_Seen * seen; /* Told of every code, or NULL. */
  bool unpainted; /* The drawing is thrown away, so no image is read. */
  Matrix outer;
  int32_t mcids[MOST_MARKS];
  uint32_t streams[MOST_MARKS]; /* The `stream` each id was stated in. */
  uint32_t stream; /* The form being run: its object number, or 0. */
  /* A sequence's replacement text, decoded when it opens: a property list
   * written in the content is gone by the next operator.  NULL for none. */
  uint32_t * actual[MOST_MARKS];
  size_t actual_count[MOST_MARKS];
  bool replaced[MOST_MARKS]; /* Its text has been given out. */
  bool spoken[MOST_MARKS];   /* And given to a run that is painted. */
  bool knockout; /* What is being recorded is a knockout group's. */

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

/* The power of two at or below how much `m` enlarges, by its area. */
static int power_of(Matrix m) {
  double area = m.a * m.d - m.b * m.c;
  int power = 0;
  area = area < 0 ? -area : area;
  while (area >= 4 && power < 64) {
    area /= 4;
    power++;
  }
  while (area < 1 && area > 0 && power > -64) {
    area *= 4;
    power--;
  }
  return power;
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

/* The paint of a color.  `*paints` is false where there is nothing to paint
 * with: a space not drawn, which is counted, or one that marks nothing. */
static Matrix inverse(Matrix m);
static GPDFSCENE_Result open_object(
    Interpreter * in, double alpha, bool * opened);
static GPDFSCENE_Result open_both(
    Interpreter * in, bool * opened, const Masked ** held);
static GPDFSCENE_Result pop_group(
    Interpreter * in, bool opened, GPDFSCENE_Result result);

/* The color `transfer` makes of `rgb`, in place. */
static void transferred(const Transfer * transfer, double * rgb) {
  int i;
  for (i = 0; i < 3 && transfer; i++) {
    const double at = (rgb[i] > 0 ? (rgb[i] < 1 ? rgb[i] : 1) : 0) * 255;
    const int low = at < 254 ? (int)at : 254;
    const double a = (double)transfer->table[i][low];
    const double b = (double)transfer->table[i][low + 1];
    rgb[i] = a + (b - a) * (at - low);
  }
}

/* Take up the transfer function a graphics state gives: one function for all
 * three components, or one for each, of which a fourth, for black, has
 * nothing here to act on. */
static GPDFSCENE_Result set_transfer(
    Interpreter * in, const GPDF_Object * value, bool second) {
  State * state = &in->states[in->depth];
  Transfer * made;
  const size_t count = gpdf_array_count(value);
  GPDFSCENE_Result result = GPDFSCENE_OK;
  size_t c, i;

  /* `/Default`, the device's own, is a value of `/TR2` alone. */
  if (is_name(value, "Identity") ||
      (second && is_name(value, "Default"))) {
    state->transfer = NULL;
    return GPDFSCENE_OK;
  }
  for (made = in->transfers; made; made = made->next) {
    if (made->source == value) {
      state->transfer = made;
      return GPDFSCENE_OK;
    }
  }
  made = in->allocator->calloc_fn(in->allocator->ctx, 1, sizeof *made);
  if (!made) {
    return GPDFSCENE_ERR_OOM;
  }
  made->source = value;
  for (c = 0; c < 3 && result == GPDFSCENE_OK; c++) {
    const GPDF_Object * one = value;
    GPDFSCENE_Function * function = NULL;
    if (gpdf_object_type(value) == GPDF_OBJECT_ARRAY) {
      one = gpdf_array_get(value, c);
      if (count < 3 ||
          gpdf_doc_get(in->doc, one, &one) != GPDF_OK) {
        result = GPDFSCENE_ERR_INVALID;
        break;
      }
    }
    if (is_name(one, "Identity")) {
      for (i = 0; i < 256; i++) {
        made->table[c][i] = (float)i / 255;
      }
      continue;
    }
    result =
        gpdfscene_function_load(in->doc, one, in->allocator, &function);
    if (result == GPDFSCENE_OK &&
        (gpdfscene_function_inputs(function) != 1 ||
            gpdfscene_function_outputs(function) != 1)) {
      result = GPDFSCENE_ERR_INVALID;
    }
    for (i = 0; i < 256 && result == GPDFSCENE_OK; i++) {
      const double at = (double)i / 255;
      double out = at;
      result = gpdfscene_function_evaluate(function, &at, &out);
      made->table[c][i] =
          (float)(out > 0 ? (out < 1 ? out : 1) : 0);
    }
    gpdfscene_function_free(function);
  }
  if (result != GPDFSCENE_OK) {
    in->allocator->free_fn(in->allocator->ctx, made);
    if (result == GPDFSCENE_ERR_OOM) {
      return result;
    }
    /* Not one of the forms: the colors stay as they were stated. */
    note(in, GPDFSCENE_SKIPPED_GRAPHICS_STATE);
    state->transfer = NULL;
    return GPDFSCENE_OK;
  }
  made->next = in->transfers;
  in->transfers = made;
  state->transfer = made;
  return GPDFSCENE_OK;
}

/* A gradient is straight between its stops and a transfer function is not, so
 * the shading's are sampled at this many places before it is applied. */
#define TRANSFERRED_STOPS 65

static void resampled(const Transfer * transfer,
    const gpdfscene_Shading * shading, GSHSCENE_Gradient_Stop * out) {
  const GSHSCENE_Gradient_Stop * from = shading->stops;
  const size_t count = shading->stop_count;
  size_t at = 0;
  size_t i;

  for (i = 0; i < TRANSFERRED_STOPS; i++) {
    const double first = from[0].offset;
    const double offset = first +
        (from[count - 1].offset - first) * (double)i / (TRANSFERRED_STOPS - 1);
    double share = 0;
    double rgb[3];
    size_t next;
    int c;

    while (at + 2 < count && from[at + 1].offset <= offset) {
      at++;
    }
    next = count > 1 ? at + 1 : at;
    if (from[next].offset > from[at].offset) {
      share = (offset - from[at].offset) /
          (from[next].offset - from[at].offset);
      share = share > 0 ? (share < 1 ? share : 1) : 0;
    }
    for (c = 0; c < 3; c++) {
      rgb[c] = from[at].color.rgba[c] +
          (from[next].color.rgba[c] - from[at].color.rgba[c]) * share;
    }
    transferred(transfer, rgb);
    out[i] = from[at];
    out[i].offset = offset;
    for (c = 0; c < 3; c++) {
      out[i].color.rgba[c] = rgb[c];
    }
  }
}

/* The gradient of `shading`, whose space `map` takes into the item's. */
/* What every paint of a shading has to report. */
static void note_shading(
    Interpreter * in, const gpdfscene_Shading * shading) {
  in->report.cmyk |= shading->use.cmyk;
  if (shading->use.cmyk & GPDFSCENE_CMYK_FORMULA) {
    note(in, GPDFSCENE_APPROXIMATED_CMYK);
  }
  if (shading->use.profile_bad) {
    note(in, GPDFSCENE_APPROXIMATED_PROFILE);
  }
}

/* The matrix that takes a sampled shading's pixels to its space, then by
 * `map`. */
static Matrix pixels_of(const gpdfscene_Shading * shading, Matrix map) {
  const double * d = shading->domain;
  const double * m = shading->matrix;
  const Matrix domain = {(d[1] - d[0]) / GPDFSCENE_SHADING_SAMPLES, 0, 0,
      (d[3] - d[2]) / GPDFSCENE_SHADING_SAMPLES, d[0], d[2]};
  return multiply(
      multiply(domain, (Matrix){m[0], m[1], m[2], m[3], m[4], m[5]}), map);
}

/* The sampled shading's image as a paint; `m` takes its pixels to the space of
 * the item painted. */
static GPDFSCENE_Result samples_of(Interpreter * in,
    const gpdfscene_Shading * shading, Matrix m, uint32_t extend,
    GSHSCENE_Paint * paint, bool * paints) {
  const double linear[4] = {m.a, m.c, m.b, m.d};
  const double move[2] = {m.e, m.f};
  GSHSCENE_Image_Paint placed;
  GSHSCENE_Result made;

  memset(paint, 0, sizeof *paint);
  *paints = false;
  gshscene_image_paint_init(&placed);
  placed.image = shading->image;
  placed.extend_x = placed.extend_y = extend;
  placed.magnify = GSHSCENE_IMAGE_FILTER_LINEAR;
  placed.minify = GSHSCENE_IMAGE_FILTER_AREA;
  if (gshgeom_map_from_matrix(2, linear, move, &placed.map) != GSHGEOM_OK) {
    note(in, GPDFSCENE_SKIPPED_DAMAGE);
    return GPDFSCENE_OK;
  }
  made = gshscene_store_intern_image_paint(
      in->store, &placed, &paint->resource);
  if (made == GSHSCENE_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  if (made != GSHSCENE_OK) {
    note(in, GPDFSCENE_SKIPPED_SHADING);
    return GPDFSCENE_OK;
  }
  note_shading(in, shading);
  note(in, GPDFSCENE_APPROXIMATED_SHADING);
  paint->kind = GSHSCENE_PAINT_IMAGE;
  paint->rgba[3] = 1;
  *paints = true;
  return GPDFSCENE_OK;
}

/* A mesh shading as a paint; `map` takes its space to the item's. */
static GPDFSCENE_Result mesh_of(Interpreter * in,
    const gpdfscene_Shading * shading, Matrix map, GSHSCENE_Paint * paint,
    bool * paints) {
  const double linear[4] = {map.a, map.c, map.b, map.d};
  const double move[2] = {map.e, map.f};
  const Transfer * transfer = in->states[in->depth].transfer;
  const size_t corners = shading->element_count *
      gshscene_mesh_corners(shading->mesh);
  GSHSCENE_Gradient_Stop stops[TRANSFERRED_STOPS];
  GSHSCENE_Paint * colors = NULL;
  GSHSCENE_Mesh mesh;
  GSHSCENE_Result made;

  memset(&mesh, 0, sizeof mesh);
  mesh.kind = shading->mesh;
  mesh.element_count = shading->element_count;
  mesh.points = shading->points;
  mesh.colors = shading->colors;
  mesh.params = shading->params;
  mesh.stop_count = shading->stop_count;
  mesh.stops = shading->stops;
  if (gshgeom_map_from_matrix(2, linear, move, &mesh.map) != GSHGEOM_OK) {
    note(in, GPDFSCENE_SKIPPED_DAMAGE);
    return GPDFSCENE_OK;
  }
  if (transfer && shading->stop_count) {
    resampled(transfer, shading, stops);
    mesh.stop_count = TRANSFERRED_STOPS;
    mesh.stops = stops;
  }
  else if (transfer) {
    colors = in->allocator->malloc_fn(
        in->allocator->ctx, corners * sizeof *colors);
    if (!colors) {
      return GPDFSCENE_ERR_OOM;
    }
    memcpy(colors, shading->colors, corners * sizeof *colors);
    for (size_t i = 0; i < corners; i++) {
      transferred(transfer, colors[i].rgba);
    }
    mesh.colors = colors;
  }
  made = gshscene_store_intern_mesh(in->store, &mesh, &paint->resource);
  if (colors) {
    in->allocator->free_fn(in->allocator->ctx, colors);
  }
  if (made == GSHSCENE_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  if (made != GSHSCENE_OK) {
    note(in, GPDFSCENE_SKIPPED_SHADING);
    return GPDFSCENE_OK;
  }
  note_shading(in, shading);
  paint->kind = GSHSCENE_PAINT_MESH;
  paint->rgba[3] = 1;
  *paints = true;
  return GPDFSCENE_OK;
}

static GPDFSCENE_Result gradient_of(Interpreter * in,
    const gpdfscene_Shading * shading, Matrix map, GSHSCENE_Paint * paint,
    bool * paints) {
  const double linear[4] = {map.a, map.c, map.b, map.d};
  const double move[2] = {map.e, map.f};
  const double * c = shading->coords;
  GSHSCENE_Gradient_Stop stops[TRANSFERRED_STOPS];
  GSHSCENE_Gradient gradient;
  GSHSCENE_Result made;

  memset(paint, 0, sizeof *paint);
  *paints = false;
  if (shading->image) {
    return samples_of(in, shading, pixels_of(shading, map),
        GSHSCENE_IMAGE_EXTEND_NONE, paint, paints);
  }
  if (shading->mesh) {
    return mesh_of(in, shading, map, paint, paints);
  }
  memset(&gradient, 0, sizeof gradient);
  if (shading->radial) {
    gradient.kind = GSHSCENE_GRADIENT_RADIAL;
    gradient.c0[0] = c[0];
    gradient.c0[1] = c[1];
    gradient.r0 = c[2];
    gradient.c1[0] = c[3];
    gradient.c1[1] = c[4];
    gradient.r1 = c[5];
  }
  else {
    gradient.kind = GSHSCENE_GRADIENT_LINEAR;
    memcpy(gradient.p0, c, sizeof gradient.p0);
    memcpy(gradient.p1, c + 2, sizeof gradient.p1);
  }
  gradient.extend_start =
      shading->extend[0] ? GSHSCENE_EXTEND_PAD : GSHSCENE_EXTEND_NONE;
  gradient.extend_end =
      shading->extend[1] ? GSHSCENE_EXTEND_PAD : GSHSCENE_EXTEND_NONE;
  gradient.stop_count = shading->stop_count;
  gradient.stops = shading->stops;
  if (in->states[in->depth].transfer && shading->stop_count) {
    resampled(in->states[in->depth].transfer, shading, stops);
    gradient.stop_count = TRANSFERRED_STOPS;
    gradient.stops = stops;
  }
  if (gshgeom_map_from_matrix(2, linear, move, &gradient.map) != GSHGEOM_OK) {
    note(in, GPDFSCENE_SKIPPED_DAMAGE);
    return GPDFSCENE_OK;
  }
  made =
      gshscene_store_intern_gradient(in->store, &gradient, &paint->resource);
  if (made == GSHSCENE_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  if (made != GSHSCENE_OK) {
    /* A geometry past what a gradient holds. */
    note(in, GPDFSCENE_SKIPPED_SHADING);
    return GPDFSCENE_OK;
  }
  note_shading(in, shading);
  paint->kind = GSHSCENE_PAINT_GRADIENT;
  paint->rgba[3] = 1;
  *paints = true;
  return GPDFSCENE_OK;
}

static GPDFSCENE_Result paint_of(Interpreter * in, const Color * color,
    const Matrix * local, GSHSCENE_Paint * paint, bool * paints);

/* The tiling pattern of `color`, whose space `map` takes into the item's. */
static GPDFSCENE_Result tiling_of(Interpreter * in, const Color * color,
    Matrix map, GSHSCENE_Paint * paint, bool * paints) {
  const double linear[4] = {map.a, map.c, map.b, map.d};
  const double move[2] = {map.e, map.f};
  GSHSCENE_Pattern pattern;
  GSHSCENE_Result made;

  memset(paint, 0, sizeof *paint);
  *paints = false;
  gshscene_pattern_init(&pattern);
  pattern.tile = color->tile;
  pattern.x = color->cell[0];
  pattern.y = color->cell[1];
  pattern.w = color->cell[2];
  pattern.h = color->cell[3];
  pattern.x_step = color->step[0];
  pattern.y_step = color->step[1];
  if (gshgeom_map_from_matrix(2, linear, move, &pattern.map) != GSHGEOM_OK) {
    note(in, GPDFSCENE_SKIPPED_DAMAGE);
    return GPDFSCENE_OK;
  }
  if (color->tinted) {
    Color under = *color;
    bool tints = false;
    GPDFSCENE_Result result;
    under.patterned = false;
    result = paint_of(in, &under, NULL, &pattern.tint, &tints);
    if (result != GPDFSCENE_OK || !tints) {
      return result;
    }
    pattern.has_tint = 1;
  }
  made =
      gshscene_store_intern_pattern(in->store, &pattern, &paint->resource);
  if (made == GSHSCENE_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  if (made != GSHSCENE_OK) {
    note(in, GPDFSCENE_SKIPPED_COLOR);
    return GPDFSCENE_OK;
  }
  paint->kind = GSHSCENE_PAINT_PATTERN;
  paint->rgba[3] = 1;
  *paints = true;
  return GPDFSCENE_OK;
}

/* `local` takes the space of the item painted into the list's; NULL where
 * only a solid color will do.  The caller releases `paint->resource`. */
static GPDFSCENE_Result paint_of(Interpreter * in, const Color * color,
    const Matrix * local, GSHSCENE_Paint * paint, bool * paints) {
  gpdfscene_Paint_Kind kind = GPDFSCENE_PAINT_UNKNOWN;
  gpdfscene_Color_Use use = {0, false};
  double rgb[3] = {0, 0, 0};
  GPDFSCENE_Result result = GPDFSCENE_OK;
  size_t i;
  memset(paint, 0, sizeof *paint);
  paint->kind = GSHSCENE_PAINT_SOLID;
  *paints = false;
  if (color->patterned) {
    Matrix map;
    if ((!color->shading && !color->tile) || !local) {
      note(in, GPDFSCENE_SKIPPED_COLOR);
      return GPDFSCENE_OK;
    }
    /* A pattern lies where the content stream that named it began, whatever
     * the matrix is now (8.7.3.1). */
    map = multiply(multiply(color->base, in->page), inverse(*local));
    return color->shading
        ? gradient_of(in, color->shading, map, paint, paints)
        : tiling_of(in, color, map, paint, paints);
  }
  if (color->space) {
    result = gpdfscene_colors_convert(in->colors, color->space, in->resources,
        color->c, in->states[in->depth].intent, rgb, &kind, &use);
  }
  if (result != GPDFSCENE_OK || kind == GPDFSCENE_PAINT_NOTHING) {
    return result;
  }
  if (kind != GPDFSCENE_PAINT_COLOR) {
    note(in, GPDFSCENE_SKIPPED_COLOR);
    return GPDFSCENE_OK;
  }
  in->report.cmyk |= use.cmyk;
  if (use.cmyk & GPDFSCENE_CMYK_FORMULA) {
    note(in, GPDFSCENE_APPROXIMATED_CMYK);
  }
  if (use.profile_bad) {
    note(in, GPDFSCENE_APPROXIMATED_PROFILE);
  }
  transferred(in->states[in->depth].transfer, rgb);
  for (i = 0; i < 3; i++) {
    paint->rgba[i] = rgb[i] > 0 ? (rgb[i] < 1 ? rgb[i] : 1) : 0;
  }
  paint->rgba[3] = 1;
  *paints = true;
  return GPDFSCENE_OK;
}

/* The map of what is painted under the matrix now. */
static Matrix placed_of(const Interpreter * in) {
  return multiply(in->states[in->depth].ctm, in->page);
}

/* Clip to the `/BBox` of a shading pattern's shading, which lies where the
 * pattern does; `*pushed` says there is a clip for close_box() to take off. */
static GPDFSCENE_Result open_box(
    Interpreter * in, const Color * color, bool * pushed) {
  const GSHSCENE_Resource * resource = NULL;
  GSHGEOM_Path * path = NULL;
  GSHGEOM_Map map;
  Matrix place;
  const double * box;
  GPDFSCENE_Result result;
  int i;

  *pushed = false;
  if (!color->patterned || !color->shading || !color->shading->has_box) {
    return GPDFSCENE_OK;
  }
  box = color->shading->box;
  place = multiply(color->base, in->page);
  {
    const double linear[4] = {place.a, place.c, place.b, place.d};
    const double move[2] = {place.e, place.f};
    if (gshgeom_map_from_matrix(2, linear, move, &map) != GSHGEOM_OK) {
      note(in, GPDFSCENE_SKIPPED_DAMAGE);
      return GPDFSCENE_OK;
    }
  }
  result = from_geometry(in, gshgeom_path_create(NULL, NULL, 2, &path));
  if (result == GPDFSCENE_OK) {
    result = from_geometry(in,
        gshgeom_path_move_to(path, (GSHGEOM_Point){box[0], box[1], 0}));
  }
  for (i = 0; i < 3 && result == GPDFSCENE_OK; i++) {
    result = from_geometry(in,
        gshgeom_path_line_to(path,
            (GSHGEOM_Point){box[i < 2 ? 2 : 0], box[i > 0 ? 3 : 1], 0}));
  }
  if (result == GPDFSCENE_OK) {
    result = from_geometry(in, gshgeom_path_close(path));
  }
  if (result == GPDFSCENE_OK) {
    result = from_scene(
        in, gshscene_store_intern_path(in->store, path, &resource));
  }
  gshgeom_path_destroy(path);
  if (result == GPDFSCENE_OK && resource) {
    result = from_scene(in,
        gshscene_list_clip_push(
            in->list, resource, &map, GSHGEOM_FILL_NONZERO, 0, 0.0));
    *pushed = result == GPDFSCENE_OK;
  }
  gshscene_resource_release(resource);
  return result;
}

static GPDFSCENE_Result close_box(
    Interpreter * in, bool pushed, GPDFSCENE_Result result) {
  if (pushed && result == GPDFSCENE_OK) {
    result = from_scene(in, gshscene_list_clip_pop(in->list));
  }
  return result;
}

/* `local` is the matrix `map` was made from. */
static GPDFSCENE_Result fill_path(Interpreter * in,
    const GSHSCENE_Resource * path, const GSHGEOM_Map * map, Matrix local,
    GSHGEOM_Fill_Rule rule) {
  const State * state = &in->states[in->depth];
  const Color * color = &state->fill;
  const double alpha = state->fill_alpha;
  GSHSCENE_Paint paint;
  bool paints = false;
  GPDFSCENE_Result result = paint_of(in, color, &local, &paint, &paints);
  bool opened = false;
  bool boxed = false;
  if (result != GPDFSCENE_OK || !paints) {
    return result;
  }
  paint.rgba[3] = alpha;
  result = open_object(in, alpha, &opened);
  if (result == GPDFSCENE_OK) {
    result = open_box(in, color, &boxed);
  }
  if (result == GPDFSCENE_OK && color->patterned && color->shading &&
      color->shading->has_background) {
    GSHSCENE_Paint under;
    memset(&under, 0, sizeof under);
    under.kind = GSHSCENE_PAINT_SOLID;
    memcpy(under.rgba, color->shading->background,
        sizeof color->shading->background);
    transferred(state->transfer, under.rgba);
    under.rgba[3] = alpha;
    result = from_scene(
        in, gshscene_list_fill(in->list, path, map, rule, &under, 0, 0.0));
  }
  if (result == GPDFSCENE_OK) {
    result = from_scene(
        in, gshscene_list_fill(in->list, path, map, rule, &paint, 0, 0.0));
  }
  gshscene_resource_release(paint.resource);
  result = close_box(in, boxed, result);
  return pop_group(in, opened, result);
}

static GPDFSCENE_Result stroke_path(Interpreter * in,
    const GSHSCENE_Resource * path, const GSHGEOM_Map * map, Matrix local) {
  const State * state = &in->states[in->depth];
  const GSHSCENE_Resource * resource = NULL;
  GSHSCENE_Stroke_Style style;
  GSHSCENE_Paint paint;
  GSHGEOM_Map placed = *map;
  GPDFSCENE_Result result;
  bool paints = false;

  result = paint_of(in, &state->stroke, &local, &paint, &paints);
  if (result != GPDFSCENE_OK || !paints) {
    return result;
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
    bool opened = false;
    paint.rgba[3] = state->stroke_alpha;
    bool boxed = false;
    result = open_object(in, paint.rgba[3], &opened);
    if (result == GPDFSCENE_OK) {
      result = open_box(in, &state->stroke, &boxed);
    }
    if (result == GPDFSCENE_OK) {
      result = from_scene(in,
          gshscene_list_stroke(
              in->list, path, resource, &placed, &paint, 0, 0.0));
    }
    result = close_box(in, boxed, result);
    result = pop_group(in, opened, result);
  }
  gshscene_resource_release(paint.resource);
  gshscene_resource_release(resource);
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
  bool paints = false;
  const Matrix local = placed_of(in);
  result = paint_of(in, &in->states[in->depth].fill, &local, &paint, &paints);
  if (result != GPDFSCENE_OK || !paints) {
    return result;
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
    bool opened = false;
    paint.rgba[3] = in->states[in->depth].fill_alpha;
    bool boxed = false;
    result = open_object(in, paint.rgba[3], &opened);
    if (result == GPDFSCENE_OK) {
      result = open_box(in, &in->states[in->depth].fill, &boxed);
    }
    if (result == GPDFSCENE_OK) {
      result = from_scene(in,
          gshscene_list_stroke_antialias(in->list, path, resource, map, &paint,
              GSHSCENE_ANTIALIAS_NONE, 0, 0.0));
    }
    result = close_box(in, boxed, result);
    result = pop_group(in, opened, result);
  }
  gshscene_resource_release(paint.resource);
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

/* Take the box of the path in hand into what is left to be seen. */
static void narrow(Interpreter * in) {
  State * state = &in->states[in->depth];
  const Matrix m = multiply(multiply(state->ctm, in->page), in->outer);
  GSHGEOM_Bounds bounds;
  double box[4] = {INFINITY, INFINITY, -INFINITY, -INFINITY};
  int i;

  if (gshgeom_path_bounds(in->path, &bounds) != GSHGEOM_OK) {
    return;
  }
  for (i = 0; i < 4; i++) {
    const double px = i & 1 ? bounds.max.x : bounds.min.x;
    const double py = i & 2 ? bounds.max.y : bounds.min.y;
    const double x = m.a * px + m.c * py + m.e;
    const double y = m.b * px + m.d * py + m.f;
    box[0] = gmath_fmin(box[0], x);
    box[1] = gmath_fmin(box[1], y);
    box[2] = gmath_fmax(box[2], x);
    box[3] = gmath_fmax(box[3], y);
  }
  state->within[0] = gmath_fmax(state->within[0], box[0]);
  state->within[1] = gmath_fmax(state->within[1], box[1]);
  state->within[2] = gmath_fmin(state->within[2], box[2]);
  state->within[3] = gmath_fmin(state->within[3], box[3]);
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
  if (in->hidden) {
    /* Hidden content paints nothing, and still clips (8.11.3.3). */
    rule = -1;
    stroke = false;
  }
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
  if (result == GPDFSCENE_OK && resource) {
    bool opened = false;
    const Masked * held = in->states[in->depth].mask;
    if (rule >= 0 && stroke) {
      result = open_both(in, &opened, &held);
    }
    if (result == GPDFSCENE_OK && rule >= 0) {
      result = fill_path(
          in, resource, &map, placed_of(in), (GSHGEOM_Fill_Rule)rule);
    }
    if (result == GPDFSCENE_OK && rule >= 0 && in->thin) {
      result = fill_thin(in, &map);
    }
    if (result == GPDFSCENE_OK && stroke) {
      result = stroke_path(in, resource, &map, placed_of(in));
    }
    in->states[in->depth].mask = held;
    result = pop_group(in, opened, result);
  }
  if (result == GPDFSCENE_OK && clip >= 0 && in->collect && in->path) {
    narrow(in);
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

/* ---- Transparency ------------------------------------------------------- */

/* Begin a group that composites as the state says.  Its items are of the
 * list in hand. */
static GPDFSCENE_Result push_group(Interpreter * in, double opacity,
    uint32_t blend, const Masked * mask, Matrix mask_map, bool isolated,
    bool knockout, bool * opened) {
  const double linear[4] = {mask_map.a, mask_map.c, mask_map.b, mask_map.d};
  const double move[2] = {mask_map.e, mask_map.f};
  GSHSCENE_Group group;
  GPDFSCENE_Result result;

  *opened = false;
  memset(&group, 0, sizeof group);
  group.opacity = opacity;
  group.composite = blend;
  group.isolation = isolated ? GSHSCENE_ISOLATION_ISOLATED
                             : GSHSCENE_ISOLATION_NON_ISOLATED;
  group.knockout = knockout;
  if (mask) {
    if (gshgeom_map_from_matrix(2, linear, move, &group.soft_mask_map) !=
        GSHGEOM_OK) {
      note(in, GPDFSCENE_SKIPPED_DAMAGE);
      memset(&group.soft_mask_map, 0, sizeof group.soft_mask_map);
    }
    else {
      group.soft_mask = mask->mask;
    }
  }
  if (in->foreign && (blend || mask || opacity < 1)) {
    note(in, GPDFSCENE_APPROXIMATED_BLEND_SPACE);
  }
  result = from_scene(in, gshscene_list_group_push(in->list, &group, 0, 0.0));
  *opened = result == GPDFSCENE_OK;
  return result;
}

static GPDFSCENE_Result pop_group(
    Interpreter * in, bool opened, GPDFSCENE_Result result) {
  if (opened) {
    GPDFSCENE_Result popped =
        from_scene(in, gshscene_list_group_pop(in->list));
    if (result == GPDFSCENE_OK) {
      result = popped;
    }
  }
  return result;
}

/* One object that blends or is masked is a group of its own.  Its alpha is
 * its paint's. */
static GPDFSCENE_Result open_object(
    Interpreter * in, double alpha, bool * opened) {
  const State * state = &in->states[in->depth];
  *opened = false;
  if (!state->blend && !state->mask) {
    if (in->foreign && alpha < 1) {
      note(in, GPDFSCENE_APPROXIMATED_BLEND_SPACE);
    }
    return GPDFSCENE_OK;
  }
  return push_group(
      in, 1, state->blend, state->mask, state->mask_map, true, false, opened);
}

/* A path filled and stroked at once is painted as a knockout group, so that
 * the stroke does not composite with the fill under it (11.7.4.4).  The mask
 * is the group's and not its elements'; the caller puts `held` back. */
static GPDFSCENE_Result open_both(
    Interpreter * in, bool * opened, const Masked ** held) {
  State * state = &in->states[in->depth];
  GPDFSCENE_Result result;

  *opened = false;
  *held = state->mask;
  if (state->fill_alpha >= 1 && state->stroke_alpha >= 1 && !state->blend &&
      !state->mask) {
    return GPDFSCENE_OK;
  }
  result = push_group(
      in, 1, 0, state->mask, state->mask_map, false, true, opened);
  state->mask = NULL;
  return result;
}

static uint32_t blend_of(const GPDF_Object * name, bool * known) {
  static const struct {
    const char * name;
    uint32_t composite;
  } modes[] = {{"Normal", GSHSCENE_COMPOSITE_SRC_OVER},
      {"Compatible", GSHSCENE_COMPOSITE_SRC_OVER},
      {"Multiply", GSHSCENE_COMPOSITE_MULTIPLY},
      {"Screen", GSHSCENE_COMPOSITE_SCREEN},
      {"Overlay", GSHSCENE_COMPOSITE_OVERLAY},
      {"Darken", GSHSCENE_COMPOSITE_DARKEN},
      {"Lighten", GSHSCENE_COMPOSITE_LIGHTEN},
      {"ColorDodge", GSHSCENE_COMPOSITE_COLOR_DODGE},
      {"ColorBurn", GSHSCENE_COMPOSITE_COLOR_BURN},
      {"HardLight", GSHSCENE_COMPOSITE_HARD_LIGHT},
      {"SoftLight", GSHSCENE_COMPOSITE_SOFT_LIGHT},
      {"Difference", GSHSCENE_COMPOSITE_DIFFERENCE},
      {"Exclusion", GSHSCENE_COMPOSITE_EXCLUSION},
      {"Hue", GSHSCENE_COMPOSITE_HUE},
      {"Saturation", GSHSCENE_COMPOSITE_SATURATION},
      {"Color", GSHSCENE_COMPOSITE_COLOR},
      {"Luminosity", GSHSCENE_COMPOSITE_LUMINOSITY}};
  size_t i;
  for (i = 0; i < sizeof modes / sizeof modes[0]; i++) {
    if (is_name(name, modes[i].name)) {
      *known = true;
      return modes[i].composite;
    }
  }
  *known = false;
  return GSHSCENE_COMPOSITE_SRC_OVER;
}

static GPDFSCENE_Result load_mask(
    Interpreter * in, const GPDF_Object * dictionary);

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

/* `ri` and `/RI`: the intents by name (8.6.5.8); any other is the default. */
static void set_intent(Interpreter * in, const GPDF_Object * name) {
  in->states[in->depth].intent = is_name(name, "Perceptual") ? 0
      : is_name(name, "Saturation")                          ? 2
      : is_name(name, "AbsoluteColorimetric")                ? 3
                                                             : 1;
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
      "LW", "LC", "LJ", "ML", "D", "CA", "ca", "BM", "SMask", "RI",
      "TR", "TR2"};
  enum { LW, LC, LJ, ML, D, CA, ca, BM, SMASK, RI, TR, TR2, KEYS };
  const GPDF_Object * state = NULL;
  const GPDF_Object * value[KEYS] = {0};
  GPDF_Result read = resource_of(in, "ExtGState", name, &state);
  double x = 0;
  int i;

  /* A name no resource has, or one that is not a graphics state's. */
  if (read == GPDF_ERR_INVALID ||
      (read == GPDF_OK &&
          gpdf_object_type(state) != GPDF_OBJECT_DICTIONARY)) {
    note(in, GPDFSCENE_SKIPPED_DAMAGE);
    return GPDFSCENE_OK;
  }
  for (i = 0; i < KEYS && read == GPDF_OK; i++) {
    read = state_value(in, state, keys[i], &value[i]);
  }
  if (read != GPDF_OK) {
    return from_pdf(read);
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
  if (gpdf_object_type(value[RI]) == GPDF_OBJECT_NAME) {
    set_intent(in, value[RI]);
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
    if (gpdf_object_number(value[i], &x) == GPDF_OK) {
      x = x > 0 ? (x < 1 ? x : 1) : 0;
      *(i == CA ? &in->states[in->depth].stroke_alpha
                : &in->states[in->depth].fill_alpha) = x;
    }
  }
  /* The first mode of an array that is known (11.3.5). */
  if (gpdf_object_type(value[BM]) == GPDF_OBJECT_ARRAY ||
      gpdf_object_type(value[BM]) == GPDF_OBJECT_NAME) {
    const size_t modes = gpdf_object_type(value[BM]) == GPDF_OBJECT_ARRAY
        ? gpdf_array_count(value[BM])
        : 1;
    bool known = false;
    size_t m;
    in->states[in->depth].blend = GSHSCENE_COMPOSITE_SRC_OVER;
    for (m = 0; m < modes && !known; m++) {
      const GPDF_Object * mode = value[BM];
      if (gpdf_object_type(value[BM]) == GPDF_OBJECT_ARRAY) {
        read = gpdf_doc_get(in->doc, gpdf_array_get(value[BM], m), &mode);
        if (read != GPDF_OK) {
          return from_pdf(read);
        }
      }
      in->states[in->depth].blend = blend_of(mode, &known);
    }
    if (!known) {
      note(in, GPDFSCENE_SKIPPED_GRAPHICS_STATE);
    }
  }
  if (gpdf_object_type(value[SMASK]) == GPDF_OBJECT_DICTIONARY) {
    GPDFSCENE_Result loaded = load_mask(in, value[SMASK]);
    if (loaded != GPDFSCENE_OK) {
      return loaded;
    }
  }
  else if (is_name(value[SMASK], "None")) {
    in->states[in->depth].mask = NULL;
  }
  /* A transfer function changes what every color after it comes out as;
   * `/TR2` is read where both are present. */
  i = gpdf_object_type(value[TR2]) != GPDF_OBJECT_NULL ? TR2 : TR;
  if (gpdf_object_type(value[i]) != GPDF_OBJECT_NULL) {
    return set_transfer(in, value[i], i == TR2);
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

/* ---- Optional content --------------------------------------------------- */

/* Whether what `object` marks is shown: an `/OC` entry or property.  Where
 * that cannot be told it is shown, and counted. */
static GPDFSCENE_Result shown(
    Interpreter * in, const GPDF_Object * object, bool * out) {
  bool visible = true;
  GPDF_Result read = gpdf_doc_content_visible(in->doc, object, &visible);
  if (read == GPDF_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  if (read != GPDF_OK) {
    note(in, GPDFSCENE_SKIPPED_OPTIONAL);
    visible = true;
  }
  *out = visible;
  return GPDFSCENE_OK;
}

/* The characters of a sequence's replacement text. */
static GPDFSCENE_Result replacement(Interpreter * in,
    const GPDF_Object * object, uint32_t ** out, size_t * count) {
  const uint8_t * bytes = NULL;
  size_t length = 0;
  char * utf8 = NULL;
  size_t size = 0;
  size_t i = 0;
  uint32_t * characters;
  GPDF_Result read;

  *out = NULL;
  *count = 0;
  if (gpdf_object_string(object, &bytes, &length) != GPDF_OK) {
    return GPDFSCENE_OK;
  }
  read = gpdf_text_decode(in->allocator, bytes, length, &utf8, &size);
  if (read != GPDF_OK) {
    return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
  }
  characters = in->allocator->malloc_fn(
      in->allocator->ctx, (size + 1) * sizeof *characters);
  while (characters && i < size) {
    const uint8_t first = (uint8_t)utf8[i++];
    uint32_t value = first;
    unsigned more = first >= 0xF0 ? 3 : first >= 0xE0 ? 2 : first >= 0xC0;
    if (more) {
      value = first & (0x3Fu >> more);
      for (; more && i < size; more--) {
        value = (value << 6) | ((uint8_t)utf8[i++] & 0x3F);
      }
    }
    characters[(*count)++] = value;
  }
  in->allocator->free_fn(in->allocator->ctx, utf8);
  *out = characters;
  return characters ? GPDFSCENE_OK : GPDFSCENE_ERR_OOM;
}

/* `BMC` and `BDC`: a sequence opens, hiding or not. */
static void open_mark(Interpreter * in, bool hides) {
  if (in->marks_too_deep || in->mark_count == MOST_MARKS) {
    in->marks_too_deep++;
    note(in, GPDFSCENE_SKIPPED_DAMAGE);
    return;
  }
  in->mcids[in->mark_count] = -1;
  in->actual[in->mark_count] = NULL;
  in->replaced[in->mark_count] = false;
  in->spoken[in->mark_count] = false;
  in->marks[in->mark_count++] = hides;
  in->hidden += hides;
}

static void close_mark(Interpreter * in) {
  if (in->marks_too_deep) {
    in->marks_too_deep--;
  }
  else if (in->mark_count) {
    in->hidden -= in->marks[--in->mark_count];
    if (in->actual[in->mark_count]) {
      in->allocator->free_fn(
          in->allocator->ctx, in->actual[in->mark_count]);
      in->actual[in->mark_count] = NULL;
    }
  }
}

/* Close what the content left open. */
static void destroy_marks(Interpreter * in) {
  in->marks_too_deep = 0;
  while (in->mark_count) {
    close_mark(in);
  }
}

/* The content id and replacement text of the sequence just opened. */
static GPDFSCENE_Result read_properties(
    Interpreter * in, const GPDF_Object * value) {
  const GPDF_Object * id = NULL;
  const GPDF_Object * text = NULL;
  double number = -1;
  size_t open = in->mark_count;
  GPDF_Result read;

  if (!open || in->marks_too_deep) {
    return GPDFSCENE_OK;
  }
  if (gpdf_object_type(value) == GPDF_OBJECT_NAME) {
    const GPDF_Object * properties = NULL;
    size_t length = 0;
    const char * key = name_of(value, &length);
    read = gpdf_doc_dictionary_get(
        in->doc, in->resources, "Properties", &properties);
    if (read == GPDF_ERR_OOM) {
      return GPDFSCENE_ERR_OOM;
    }
    if (read != GPDF_OK ||
        gpdf_doc_get(in->doc,
            gpdf_dictionary_find_bytes(properties, key, length),
            &value) != GPDF_OK) {
      return GPDFSCENE_OK;
    }
  }
  if (gpdf_object_type(value) != GPDF_OBJECT_DICTIONARY) {
    return GPDFSCENE_OK;
  }
  read = gpdf_doc_dictionary_get(in->doc, value, "MCID", &id);
  if (read == GPDF_OK && gpdf_object_number(id, &number) == GPDF_OK &&
      number >= 0 && number <= 2147483647.0) {
    in->mcids[open - 1] = (int32_t)number;
    in->streams[open - 1] = in->stream;
  }
  if (read != GPDF_ERR_OOM) {
    read = gpdf_doc_dictionary_get(in->doc, value, "ActualText", &text);
  }
  if (read == GPDF_OK && gpdf_object_type(text) == GPDF_OBJECT_STRING) {
    GPDFSCENE_Result made = replacement(
        in, text, &in->actual[open - 1], &in->actual_count[open - 1]);
    if (made != GPDFSCENE_OK) {
      return made;
    }
  }
  return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
}

static GPDFSCENE_Result marked(Interpreter * in, const GPDF_Operation * op) {
  const GPDF_Object * value = op->operands[1];
  bool visible = true;
  GPDFSCENE_Result result = GPDFSCENE_OK;
  if (!is_name(op->operands[0], "OC")) {
    open_mark(in, false);
    return read_properties(in, value);
  }
  if (gpdf_object_type(value) == GPDF_OBJECT_NAME) {
    const GPDF_Object * properties = NULL;
    size_t length = 0;
    const char * key = name_of(value, &length);
    GPDF_Result read = gpdf_doc_dictionary_get(
        in->doc, in->resources, "Properties", &properties);
    if (read == GPDF_ERR_OOM) {
      return GPDFSCENE_ERR_OOM;
    }
    value = read == GPDF_OK
        ? gpdf_dictionary_find_bytes(properties, key, length)
        : NULL;
  }
  if (value && gpdf_object_type(value) != GPDF_OBJECT_NULL) {
    result = shown(in, value, &visible);
  }
  else {
    note(in, GPDFSCENE_SKIPPED_OPTIONAL);
  }
  open_mark(in, !visible);
  return result;
}

/* Where the image, or the form that cannot be drawn, would have been.  One that cannot be read is
 * still marked, with no box. */
static GPDFSCENE_Result left_xobject(
    Interpreter * in, const GPDF_Object * object) {
  const GPDF_Object * subtype = NULL;
  double box[4];
  double m[6] = {1, 0, 0, 1, 0, 0};
  GPDFSCENE_Result result = GPDFSCENE_OK;
  GPDF_Result read =
      gpdf_doc_dictionary_get(in->doc, object, "Subtype", &subtype);
  if (object && read == GPDF_OK && is_name(subtype, "Image")) {
    note(in, GPDFSCENE_SKIPPED_IMAGE);
    return left_image(in);
  }
  note(in, GPDFSCENE_SKIPPED_XOBJECT);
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

/* `g`, `rg`, `k` and the rest: a device space and its components. */
static void set_color(
    Color * color, size_t components, const GPDF_Operation * op) {
  size_t i;
  memset(color, 0, sizeof *color);
  color->space = gpdfscene_device_space(components);
  for (i = 0; i < components; i++) {
    color->c[i] = number(op, i);
  }
  gpdfscene_space_clamp(color->space, color->c);
}

/* `sc` and `scn`: components of the space in force.  A space that is not
 * drawn keeps none. */
static void set_numbers(
    Interpreter * in, Color * color, const GPDF_Operation * op) {
  size_t need;
  size_t i;
  if (!color->space) {
    return;
  }
  need = gpdfscene_space_components(color->space);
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
  for (i = 0; i < need; i++) {
    color->c[i] = number(op, i);
  }
  gpdfscene_space_clamp(color->space, color->c);
}

/* The shading of `object`, read once for an intent and set of resources. */
static GPDFSCENE_Result shaded(Interpreter * in, const GPDF_Object * object,
    const gpdfscene_Shading ** out) {
  const int intent = in->states[in->depth].intent;
  Shaded * one;
  GPDFSCENE_Result result;

  *out = NULL;
  for (one = in->shaded; one; one = one->next) {
    if (one->object == object && one->resources == in->resources &&
        one->intent == intent) {
      *out = one->shading;
      return GPDFSCENE_OK;
    }
  }
  one = in->allocator->calloc_fn(in->allocator->ctx, 1, sizeof *one);
  if (!one) {
    return GPDFSCENE_ERR_OOM;
  }
  result = gpdfscene_shading_load(in->doc, in->allocator, object, in->colors,
      in->resources, intent,
      in->sampled < MOST_SAMPLED_SHADINGS ? in->store : NULL, &one->shading);
  if (result == GPDFSCENE_OK && one->shading && one->shading->image) {
    in->sampled++;
  }
  if (result != GPDFSCENE_OK) {
    in->allocator->free_fn(in->allocator->ctx, one);
    return result;
  }
  one->object = object;
  one->resources = in->resources;
  one->intent = intent;
  one->next = in->shaded;
  in->shaded = one;
  *out = one->shading;
  return GPDFSCENE_OK;
}

static void destroy_shaded(Interpreter * in) {
  while (in->shaded) {
    Shaded * one = in->shaded;
    in->shaded = one->next;
    gpdfscene_shading_free(in->allocator, one->shading);
    in->allocator->free_fn(in->allocator->ctx, one);
  }
}

static GPDFSCENE_Result set_tile(Interpreter * in, Color * color,
    const GPDF_Operation * op, const GPDF_Object * pattern);

/* `scn` in a pattern space: the pattern named by the last operand.  One that
 * is not drawn is reported where it paints. */
static GPDFSCENE_Result set_pattern(
    Interpreter * in, Color * color, const GPDF_Operation * op) {
  const GPDF_Object * pattern = NULL;
  const GPDF_Object * value = NULL;
  const GPDF_Object * shading = NULL;
  double type = 0;
  double m[6] = {1, 0, 0, 1, 0, 0};
  size_t i;
  GPDF_Result read;

  color->shading = NULL;
  color->tile = NULL;
  color->tinted = false;
  color->base = (Matrix){1, 0, 0, 1, 0, 0};
  if (!op->count) {
    note(in, GPDFSCENE_SKIPPED_DAMAGE);
    return GPDFSCENE_OK;
  }
  read = resource_of(in, "Pattern", op->operands[op->count - 1], &pattern);
  if (read == GPDF_OK) {
    read = gpdf_doc_dictionary_get(in->doc, pattern, "PatternType", &value);
  }
  if (read == GPDF_OK) {
    (void)gpdf_object_number(value, &type);
  }
  if (type == 1 || type == 2) {
    read = gpdf_doc_dictionary_get(in->doc, pattern, "Matrix", &value);
  }
  if ((type == 1 || type == 2) && read == GPDF_OK &&
      gpdf_array_count(value) == 6) {
    for (i = 0; i < 6 && read == GPDF_OK; i++) {
      const GPDF_Object * number = NULL;
      read = gpdf_doc_get(in->doc, gpdf_array_get(value, i), &number);
      (void)gpdf_object_number(number, &m[i]);
    }
  }
  if (type == 2 && read == GPDF_OK) {
    read = gpdf_doc_dictionary_get(in->doc, pattern, "Shading", &shading);
  }
  if (read == GPDF_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  if ((type != 1 && type != 2) || read != GPDF_OK) {
    return GPDFSCENE_OK;
  }
  color->base = (Matrix){m[0], m[1], m[2], m[3], m[4], m[5]};
  if (type == 1) {
    return set_tile(in, color, op, pattern);
  }
  return shaded(in, shading, &color->shading);
}

/* `sc`, `SC`, `scn` and `SCN`. */
static GPDFSCENE_Result set_components(
    Interpreter * in, Color * color, const GPDF_Operation * op) {
  if (color->patterned) {
    return set_pattern(in, color, op);
  }
  set_numbers(in, color, op);
  return GPDFSCENE_OK;
}

/* Whether a `cs` operand names a pattern space, with or without a base. */
static GPDF_Result pattern_space(
    Interpreter * in, const GPDF_Object * name, bool * out) {
  const GPDF_Object * space = NULL;
  const GPDF_Object * family = NULL;
  GPDF_Result read;

  *out = is_name(name, "Pattern");
  if (*out) {
    return GPDF_OK;
  }
  read = resource_of(in, "ColorSpace", name, &space);
  if (read == GPDF_OK && is_name(space, "Pattern")) {
    *out = true;
  }
  else if (read == GPDF_OK &&
      gpdf_object_type(space) == GPDF_OBJECT_ARRAY) {
    read = gpdf_doc_get(in->doc, gpdf_array_get(space, 0), &family);
    *out = read == GPDF_OK && is_name(family, "Pattern");
  }
  return read;
}

/* `cs` and `CS`: a space starts at its initial color (8.6.8). */
static GPDFSCENE_Result set_named_space(
    Interpreter * in, Color * color, const GPDF_Object * name) {
  GPDFSCENE_Result result;
  memset(color, 0, sizeof *color);
  color->base = (Matrix){1, 0, 0, 1, 0, 0};
  if (pattern_space(in, name, &color->patterned) == GPDF_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  result = gpdfscene_colors_space(
      in->colors, name, in->resources, &color->space);
  if (result == GPDFSCENE_OK && color->patterned) {
    /* `[/Pattern base]`: the space an uncolored pattern is painted in. */
    const GPDF_Object * space = NULL;
    color->space = NULL;
    if (resource_of(in, "ColorSpace", name, &space) == GPDF_OK &&
        gpdf_object_type(space) == GPDF_OBJECT_ARRAY &&
        gpdf_array_count(space) == 2) {
      result = gpdfscene_colors_space(in->colors, gpdf_array_get(space, 1),
          in->resources, &color->space);
    }
  }
  if (result == GPDFSCENE_OK && color->space) {
    gpdfscene_space_initial(color->space, color->c);
  }
  return result;
}

/* ---- Text --------------------------------------------------------------- */

static void destroy_fonts(Interpreter * in) {
  while (in->fonts) {
    Loaded * loaded = in->fonts;
    in->fonts = loaded->next;
    gpdfscene_font_destroy(in->allocator, loaded->font);
    in->allocator->free_fn(in->allocator->ctx, loaded);
  }
}

/* `Tf`: the font of that name, and its size. */
static GPDFSCENE_Result set_font(
    Interpreter * in, const GPDF_Object * name, double size) {
  const GPDF_Object * object = NULL;
  State * state = &in->states[in->depth];
  Loaded * loaded;
  GPDFSCENE_Result result;
  GPDF_Result read = resource_of(in, "Font", name, &object);

  state->font = NULL;
  state->size = size;
  if (read == GPDF_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  if (read != GPDF_OK ||
      gpdf_object_type(object) != GPDF_OBJECT_DICTIONARY) {
    note(in, GPDFSCENE_SKIPPED_DAMAGE);
    return GPDFSCENE_OK;
  }
  for (loaded = in->fonts; loaded; loaded = loaded->next) {
    if (loaded->object == object) {
      state->font = loaded->font;
      return GPDFSCENE_OK;
    }
  }
  loaded = in->allocator->calloc_fn(in->allocator->ctx, 1, sizeof *loaded);
  if (!loaded) {
    return GPDFSCENE_ERR_OOM;
  }
  result = gpdfscene_font_load(in->doc, in->store, in->allocator, object,
      in->find_font, in->find_font_user, in->cmap_data, in->cmap_data_size,
      in->font_limits, &loaded->font);
  if (result != GPDFSCENE_OK) {
    in->allocator->free_fn(in->allocator->ctx, loaded);
    return result;
  }
  if (gpdfscene_font_substituted(loaded->font)) {
    note(in, GPDFSCENE_SUBSTITUTED_FONT);
    if (in->report.substitute_count < GPDFSCENE_MOST_SUBSTITUTIONS) {
      /* The font's name fits: it is kept at this size. */
      memcpy(in->report.substitutes[in->report.substitute_count++],
          gpdfscene_font_substituted(loaded->font),
          strlen(gpdfscene_font_substituted(loaded->font)) + 1);
    }
  }
  loaded->object = object;
  loaded->next = in->fonts;
  in->fonts = loaded;
  state->font = loaded->font;
  return GPDFSCENE_OK;
}

/* `Td` and its kin: a new line, offset from the start of this one. */
static void next_line(Interpreter * in, double x, double y) {
  in->line = multiply((Matrix){1, 0, 0, 1, x, y}, in->line);
  in->text = in->line;
}

/* The outlines of a run, carried by `matrix` into user space. */
static GPDFSCENE_Result outline_in_user_space(Interpreter * in,
    const GSHSCENE_Resource * run, Matrix matrix, GSHGEOM_Path ** out) {
  const double linear[4] = {matrix.a, matrix.c, matrix.b, matrix.d};
  const double move[2] = {matrix.e, matrix.f};
  GSHGEOM_Path * glyphs = NULL;
  GSHGEOM_Map map;
  GPDFSCENE_Result result;
  size_t count;
  size_t i;
  int j;

  *out = NULL;
  if (gshgeom_map_from_matrix(2, linear, move, &map) != GSHGEOM_OK) {
    return GPDFSCENE_OK;
  }
  result = from_scene(in,
      gshscene_glyph_run_centerline(run, NULL, NULL, &glyphs, NULL));
  if (result == GPDFSCENE_OK && glyphs) {
    result = from_geometry(in, gshgeom_path_create(NULL, NULL, 2, out));
  }
  count = glyphs ? gshgeom_path_element_count(glyphs) : 0;
  for (i = 0; result == GPDFSCENE_OK && *out && i < count; i++) {
    GSHGEOM_Element element;
    GSHGEOM_Curve curve;
    GSHGEOM_Result added = GSHGEOM_OK;
    if (gshgeom_path_element(glyphs, i, &element) != GSHGEOM_OK) {
      continue;
    }
    if (element.verb == GSHGEOM_VERB_CLOSE) {
      added = gshgeom_path_close(*out);
    }
    else if (element.verb == GSHGEOM_VERB_MOVE) {
      added = gshgeom_map_apply_point(&map, element.curve.p[0], &curve.p[0]);
      if (added == GSHGEOM_OK) {
        added = gshgeom_path_move_to(*out, curve.p[0]);
      }
    }
    else {
      for (j = 0; j < 4 && added == GSHGEOM_OK; j++) {
        added = gshgeom_map_apply_point(&map, element.curve.p[j], &curve.p[j]);
      }
      if (added == GSHGEOM_OK) {
        added = element.verb == GSHGEOM_VERB_LINE
            ? gshgeom_path_line_to(*out, curve.p[1])
            : element.verb == GSHGEOM_VERB_QUADRATIC
            ? gshgeom_path_quadratic_to(*out, curve.p[1], curve.p[2])
            : gshgeom_path_cubic_to(
                  *out, curve.p[1], curve.p[2], curve.p[3]);
      }
    }
    result = from_geometry(in, added);
  }
  gshgeom_path_destroy(glyphs);
  return result;
}

static void drop_members(Interpreter * in) {
  while (in->member_count) {
    gshscene_resource_release(in->members[--in->member_count].resource);
  }
}

static void destroy_members(Interpreter * in) {
  drop_members(in);
  if (in->members) {
    in->allocator->free_fn(in->allocator->ctx, in->members);
    in->members = NULL;
  }
  in->member_room = 0;
}

/* Add a run to what the text object in hand clips to. */
static GPDFSCENE_Result add_member(Interpreter * in,
    const GSHSCENE_Resource * run, const GSHGEOM_Map * map) {
  if (in->member_count == in->member_room) {
    size_t room = in->member_room ? 2 * in->member_room : 8;
    GSHSCENE_Clip_Member * grown = in->allocator->realloc_fn(
        in->allocator->ctx, in->members, room * sizeof *grown);
    if (!grown) {
      return GPDFSCENE_ERR_OOM;
    }
    in->members = grown;
    in->member_room = room;
  }
  memset(&in->members[in->member_count], 0, sizeof *in->members);
  in->members[in->member_count].resource = gshscene_resource_retain(run);
  in->members[in->member_count].map = *map;
  in->members[in->member_count].rule = GSHGEOM_FILL_NONZERO;
  in->member_count++;
  return GPDFSCENE_OK;
}

/* `ET`: clip to all the clipping text of the object together (9.3.6).  Where
 * some of it cannot be had, painting over all of it would be wrong, so
 * nothing is painted. */
static GPDFSCENE_Result clip_to_text(Interpreter * in) {
  const double linear[4] = {1, 0, 0, 1};
  const double move[2] = {0, 0};
  const GSHSCENE_Resource * clip = NULL;
  GSHSCENE_Result made = GSHSCENE_OK;
  GSHGEOM_Map identity;

  if (in->clip_lost) {
    drop_members(in);
    return clip_everything(in);
  }
  if (in->member_count &&
      gshgeom_map_from_matrix(2, linear, move, &identity) == GSHGEOM_OK) {
    made = gshscene_store_intern_clip_union(
        in->store, in->members, in->member_count, &clip);
    if (made == GSHSCENE_OK) {
      made = gshscene_list_clip_push(
          in->list, clip, &identity, GSHGEOM_FILL_NONZERO, 0, 0.0);
    }
    if (made == GSHSCENE_OK) {
      in->states[in->depth].clips++;
    }
  }
  gshscene_resource_release(clip);
  drop_members(in);
  if (made == GSHSCENE_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  if (made != GSHSCENE_OK) {
    note(in, GPDFSCENE_SKIPPED_TEXT);
  }
  return GPDFSCENE_OK;
}

/* What the glyphs of a run stand for (GSHSCENE_Run_Text): the text, and for
 * each glyph where its part of it starts. */
typedef struct {
  char * text;
  size_t length;
  size_t room;
  uint32_t * clusters; /* As long as the glyphs' room. */
  bool known;          /* Something says what a glyph of the run is. */
} Said;

/* Give the fill of `run`, recorded since the list held `from` items, what it
 * says.  A text the store will not hold is left out. */
static GPDFSCENE_Result attach_text(Interpreter * in,
    const GSHSCENE_Resource * run, size_t from, size_t glyphs,
    const Said * said) {
  const GSHSCENE_Run_Text text = {
      said->length ? said->text : "", said->length, said->clusters, glyphs};
  const GSHSCENE_Resource * kept = NULL;
  GSHSCENE_Result made;
  size_t i;

  if (!said->known) {
    return GPDFSCENE_OK;
  }
  made = gshscene_store_intern_run_text(in->store, &text, &kept);
  if (made == GSHSCENE_ERR_LIMIT) {
    return GPDFSCENE_OK;
  }
  for (i = from; made == GSHSCENE_OK && i < gshscene_list_count(in->list);
       i++) {
    const GSHSCENE_Item * item = NULL;
    made = gshscene_list_item(in->list, i, &item);
    if (made == GSHSCENE_OK && item->resource == run) {
      made = gshscene_list_set_text(in->list, i, kept);
    }
  }
  gshscene_resource_release(kept);
  return from_scene(in, made);
}

/* Record `run` painting nothing, to carry its text.  In a knockout group even
 * that erases what is under it, so there it goes under a clip of nothing. */
static GPDFSCENE_Result fill_unseen(Interpreter * in,
    const GSHSCENE_Resource * run, const GSHGEOM_Map * map, size_t count,
    const Said * said) {
  GSHSCENE_Paint nothing;
  GPDFSCENE_Result result =
      in->knockout ? clip_everything(in) : GPDFSCENE_OK;
  memset(&nothing, 0, sizeof nothing);
  nothing.kind = GSHSCENE_PAINT_SOLID;
  const size_t before = gshscene_list_count(in->list);
  if (result == GPDFSCENE_OK) {
    result = from_scene(in,
        gshscene_list_fill(
            in->list, run, map, GSHGEOM_FILL_NONZERO, &nothing, 0, 0.0));
  }
  if (result == GPDFSCENE_OK) {
    result = attach_text(in, run, before, count, said);
  }
  if (result == GPDFSCENE_OK && in->knockout) {
    in->states[in->depth].clips--;
    result = from_scene(in, gshscene_list_clip_pop(in->list));
  }
  return result;
}

/* Paint a run of glyphs, whose space `to_text` carries into text space, as
 * the rendering mode says (9.3.6). */
static GPDFSCENE_Result paint_run(Interpreter * in,
    const GSHSCENE_Glyph * glyphs, size_t count, Matrix to_text, const Said * said) {
  const State * state = &in->states[in->depth];
  const uint32_t mode = state->text_mode;
  const bool fills = !in->hidden && (mode % 4 == 0 || mode % 4 == 2);
  const bool strokes = !in->hidden && (mode % 4 == 1 || mode % 4 == 2);
  /* Hidden text paints nothing, and still clips (8.11.3.3). */
  const bool clips = mode >= 4;
  const Matrix to_user = multiply(to_text, in->text);
  const GSHSCENE_Resource * run = NULL;
  const GSHSCENE_Resource * outline = NULL;
  GSHSCENE_Glyph_Run content;
  GSHGEOM_Path * path = NULL;
  const Masked * held = NULL;
  bool opened = false;
  GSHGEOM_Map map;
  GPDFSCENE_Result result;
  Matrix m = multiply(multiply(to_user, state->ctm), in->page);
  const double linear[4] = {m.a, m.c, m.b, m.d};
  const double move[2] = {m.e, m.f};

  /* A run with no fill of its own has its text on one that paints nothing. */
  const bool unfilled = !in->hidden && !fills && said->known;
  if ((!fills && !strokes && !clips && !unfilled) ||
      gshgeom_map_from_matrix(2, linear, move, &map) != GSHGEOM_OK) {
    return GPDFSCENE_OK;
  }
  memset(&content, 0, sizeof content);
  content.source = GSHSCENE_GLYPHS_FROM_FONT;
  content.face = gpdfscene_font_face(state->font);
  content.size = state->size < 0 ? -state->size : state->size;
  content.hint_mode = GSHSCENE_HINT_NONE;
  content.glyph_count = count;
  content.glyphs = glyphs;
  result = from_scene(
      in, gshscene_store_intern_glyph_run(in->store, &content, &run));
  if (result == GPDFSCENE_OK && run && clips) {
    result = add_member(in, run, &map);
  }
  held = in->states[in->depth].mask;
  if (result == GPDFSCENE_OK && run && fills && strokes) {
    result = open_both(in, &opened, &held);
  }
  if (result == GPDFSCENE_OK && run && fills) {
    const size_t before = gshscene_list_count(in->list);
    result = fill_path(in, run, &map, m, GSHGEOM_FILL_NONZERO);
    if (result == GPDFSCENE_OK) {
      result = attach_text(in, run, before, count, said);
    }
  }
  if (result == GPDFSCENE_OK && run && strokes) {
    /* A line's width is of user space, which the text matrix is not. */
    result = outline_in_user_space(in, run, to_user, &path);
    if (result == GPDFSCENE_OK && path && gshgeom_path_element_count(path) &&
        item_map(in, &map)) {
      result = from_scene(
          in, gshscene_store_intern_path(in->store, path, &outline));
      if (result == GPDFSCENE_OK && outline) {
        result = stroke_path(in, outline, &map, placed_of(in));
      }
    }
  }
  in->states[in->depth].mask = held;
  result = pop_group(in, opened, result);
  if (result == GPDFSCENE_OK && run && unfilled) {
    result = fill_unseen(in, run, &map, count, said);
  }
  gshscene_resource_release(outline);
  gshscene_resource_release(run);
  gshgeom_path_destroy(path);
  return result;
}

static GPDFSCENE_Result draw_glyph(Interpreter * in,
    const gpdfscene_Font * font, uint8_t code, Matrix to_text);

/* A glyph of a Type 3 font as the run that says it holds it: its box, which
 * is never painted, in run space. */
static GPDFSCENE_Result glyph_box(Interpreter * in, double width,
    double height, const GSHSCENE_Resource ** out) {
  GSHGEOM_Path * path = NULL;
  GPDFSCENE_Result result =
      from_geometry(in, gshgeom_path_create(NULL, NULL, 2, &path));
  const GSHGEOM_Point corners[4] = {
      {0, -height, 0}, {width, -height, 0}, {width, 0, 0}, {0, 0, 0}};
  if (result == GPDFSCENE_OK) {
    result = from_geometry(in, gshgeom_path_move_to(path, corners[0]));
  }
  for (int i = 1; result == GPDFSCENE_OK && i < 4; i++) {
    result = from_geometry(in, gshgeom_path_line_to(path, corners[i]));
  }
  if (result == GPDFSCENE_OK) {
    result = from_geometry(in, gshgeom_path_close(path));
  }
  if (result == GPDFSCENE_OK) {
    result = from_scene(in, gshscene_store_intern_path(in->store, path, out));
  }
  gshgeom_path_destroy(path);
  return result;
}

/* What a run of Type 3 glyphs says.  Each was drawn by its own stream, which
 * records no run, so one that paints nothing carries the text. */
static GPDFSCENE_Result say_run(Interpreter * in,
    const GSHSCENE_Glyph * glyphs, size_t count, Matrix to_text,
    const Said * said) {
  const Matrix to_user = multiply(to_text, in->text);
  const Matrix m = multiply(
      multiply(to_user, in->states[in->depth].ctm), in->page);
  const double linear[4] = {m.a, m.c, m.b, m.d};
  const double move[2] = {m.e, m.f};
  const GSHSCENE_Resource * run = NULL;
  GSHSCENE_Glyph_Run content;
  GSHGEOM_Map map;
  if (!said->known ||
      gshgeom_map_from_matrix(2, linear, move, &map) != GSHGEOM_OK) {
    return GPDFSCENE_OK;
  }
  memset(&content, 0, sizeof content);
  content.source = GSHSCENE_GLYPHS_FROM_OUTLINES;
  content.glyph_count = count;
  content.glyphs = glyphs;
  GPDFSCENE_Result result = from_scene(
      in, gshscene_store_intern_glyph_run(in->store, &content, &run));
  if (result == GPDFSCENE_OK && run) {
    result = fill_unseen(in, run, &map, count, said);
  }
  gshscene_resource_release(run);
  return result;
}

/* `Tj` and `TJ`: show the strings of `array`, or `string` alone, moving by the
 * font's widths and the numbers between them (9.4.3 and 9.4.4). */

/* Give the collector the glyph of `code`, whose box begins `at` along the
 * writing direction, is `width` wide, and for vertical writing `down` long. */
static GPDFSCENE_Result collect_glyph(Interpreter * in,
    const gpdfscene_Font * font, const gpdfscene_Code * code, double at,
    double width, double down) {
  const State * state = &in->states[in->depth];
  const double size = state->size;
  const bool vertical = gpdfscene_font_vertical(font);
  const Matrix m = multiply(
      multiply(multiply(in->text, state->ctm), in->page), in->outer);
  uint32_t characters[GPDFSCENE_MOST_CHARACTERS];
  const uint32_t * said = characters;
  const uint32_t unknown = 0xFFFD;
  GPDFSCENE_Text_Glyph glyph;
  double x[2], y[2];
  double ascent, descent;
  size_t count;
  size_t i;
  GPDFSCENE_Result result = GPDFSCENE_OK;

  memset(&glyph, 0, sizeof glyph);
  gpdfscene_font_reach(font, &ascent, &descent);
  if (vertical) {
    x[0] = code->x / 1000 * size * state->scale;
    x[1] = x[0] + width;
    y[0] = state->rise + at + down;
    y[1] = state->rise + at;
  }
  else {
    x[0] = at;
    x[1] = at + width;
    y[0] = state->rise + descent / 1000 * size;
    y[1] = state->rise + ascent / 1000 * size;
  }
  for (i = 0; i < 4; i++) {
    const double px = x[i >= 2];
    const double py = y[i == 1 || i == 2];
    glyph.quad[2 * i] = m.a * px + m.c * py + m.e;
    glyph.quad[2 * i + 1] = m.b * px + m.d * py + m.f;
  }
  {
    double low[2] = {glyph.quad[0], glyph.quad[1]};
    double high[2] = {glyph.quad[0], glyph.quad[1]};
    for (i = 1; i < 4; i++) {
      low[0] = gmath_fmin(low[0], glyph.quad[2 * i]);
      low[1] = gmath_fmin(low[1], glyph.quad[2 * i + 1]);
      high[0] = gmath_fmax(high[0], glyph.quad[2 * i]);
      high[1] = gmath_fmax(high[1], glyph.quad[2 * i + 1]);
    }
    glyph.clipped = low[0] >= state->within[2] || high[0] <= state->within[0] ||
        low[1] >= state->within[3] || high[1] <= state->within[1];
  }
  glyph.size = size;
  glyph.code = code->code;
  glyph.mode = (unsigned)state->text_mode;
  glyph.hidden = in->hidden != 0;
  glyph.mcid = -1;
  glyph.order = -1;
  for (i = in->mark_count; i > 0 && glyph.mcid < 0; i--) {
    glyph.mcid = in->mcids[i - 1];
    glyph.mcid_stream = glyph.mcid < 0 ? 0 : in->streams[i - 1];
  }
  /* The outermost replacement stands for everything inside it. */
  for (i = 0; i < in->mark_count && !in->actual[i]; i++) {
  }
  if (i < in->mark_count) {
    glyph.source = GPDFSCENE_TEXT_ACTUAL_TEXT;
    count = 0;
    if (!in->replaced[i]) {
      in->replaced[i] = true;
      said = in->actual[i];
      count = in->actual_count[i];
    }
  }
  else {
    count = gpdfscene_font_characters(font, code, characters, &glyph.source);
    if (!count) {
      said = &unknown;
      count = 1;
    }
  }
  if (result == GPDFSCENE_OK) {
    result = gpdfscene_text_add(in->collect, &glyph, said, count);
  }
  return result;
}

/* Add the characters to what is said; false for no memory. */
static bool say(Interpreter * in, Said * said, const uint32_t * characters,
    size_t count) {
  size_t i;
  for (i = 0; i < count; i++) {
    uint32_t c = characters[i];
    char * to;
    if (c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) {
      c = 0xFFFD;
    }
    if (said->length + 4 > said->room) {
      const size_t wanted = 2 * said->room + 64;
      char * grown = in->allocator->realloc_fn(
          in->allocator->ctx, said->text, wanted);
      if (!grown) {
        return false;
      }
      said->text = grown;
      said->room = wanted;
    }
    to = said->text + said->length;
    if (c < 0x80) {
      *to++ = (char)c;
    }
    else if (c < 0x800) {
      *to++ = (char)(0xC0 | (c >> 6));
      *to++ = (char)(0x80 | (c & 0x3F));
    }
    else if (c < 0x10000) {
      *to++ = (char)(0xE0 | (c >> 12));
      *to++ = (char)(0x80 | ((c >> 6) & 0x3F));
      *to++ = (char)(0x80 | (c & 0x3F));
    }
    else {
      *to++ = (char)(0xF0 | (c >> 18));
      *to++ = (char)(0x80 | ((c >> 12) & 0x3F));
      *to++ = (char)(0x80 | ((c >> 6) & 0x3F));
      *to++ = (char)(0x80 | (c & 0x3F));
    }
    said->length = (size_t)(to - said->text);
  }
  return true;
}

/* What the glyph at `index` of the run says: the replacement of a sequence it
 * is in, all of it to the first run painted there, or its own characters. */
static bool say_glyph(Interpreter * in, const gpdfscene_Font * font,
    const gpdfscene_Code * code, size_t index, Said * said) {
  uint32_t characters[GPDFSCENE_MOST_CHARACTERS];
  GPDFSCENE_Text_Source source;
  size_t count;
  size_t i;

  for (i = 0; i < in->mark_count && !in->actual[i]; i++) {
  }
  if (i < in->mark_count) {
    said->known = true;
    said->clusters[index] = 0;
    if (!in->spoken[i]) {
      in->spoken[i] = true;
      return say(in, said, in->actual[i], in->actual_count[i]);
    }
    return true;
  }
  count = gpdfscene_font_characters(font, code, characters, &source);
  said->known |= count != 0;
  if (!count) {
    characters[0] = 0xFFFD;
    count = 1;
  }
  said->clusters[index] = (uint32_t)said->length;
  return say(in, said, characters, count);
}

static GPDFSCENE_Result show(Interpreter * in, const GPDF_Object * string,
    const GPDF_Object * array) {
  const State * state = &in->states[in->depth];
  const gpdfscene_Font * font = state->font;
  const bool vertical = font && gpdfscene_font_vertical(font);
  const size_t parts = array ? gpdf_array_count(array) : 1;
  const double size = state->size;
  const double sign = size < 0 ? -1 : 1;
  const double * procs = font ? gpdfscene_font_glyph_matrix(font) : NULL;
  const bool visible = !in->hidden && state->text_mode % 4 != 3;
  const bool clips = state->text_mode >= 4;
  const bool drawable = font && gpdfscene_font_face(font) && size != 0 &&
      state->scale != 0;
  /* Invisible text is shaped too, for what it says. */
  const bool outlined = drawable && (!in->hidden || clips);
  /* A Type 3 font has no face; its text is kept on a run of its own. */
  const bool spoken = procs && !gpdfscene_font_face(font) && !in->hidden &&
      size != 0 && state->scale != 0;
  GSHSCENE_Glyph * glyphs = NULL;
  Said said = {0};
  size_t count = 0;
  size_t room = 0;
  double at = 0;
  double run_fit = 1; /* What the glyphs gathered are widened by. */
  size_t i;
  GPDFSCENE_Result result = GPDFSCENE_OK;

  in->text_clips |= clips;
  /* What text that cannot be had would clip to, a Type 3 glyph's among it,
   * is not painted: the page is not complete. */
  if (clips && (!font || !gpdfscene_font_face(font))) {
    in->clip_lost = true;
  }
  if ((visible && (!font || (!gpdfscene_font_face(font) && !procs))) ||
      (clips && in->clip_lost)) {
    note(in, GPDFSCENE_SKIPPED_TEXT);
  }
  for (i = 0; i < parts; i++) {
    const GPDF_Object * part = string;
    const uint8_t * bytes = NULL;
    size_t length = 0;
    double adjust = 0;
    size_t j;
    if (array) {
      GPDF_Result read =
          gpdf_doc_get(in->doc, gpdf_array_get(array, i), &part);
      if (read == GPDF_ERR_OOM) {
        result = GPDFSCENE_ERR_OOM;
        break;
      }
      part = read == GPDF_OK ? part : NULL;
    }
    if (part && gpdf_object_number(part, &adjust) == GPDF_OK) {
      at -= adjust / 1000 * size * (vertical ? 1 : state->scale);
      continue;
    }
    if (!part || gpdf_object_string(part, &bytes, &length) != GPDF_OK) {
      note(in, GPDFSCENE_SKIPPED_DAMAGE);
      continue;
    }
    if ((outlined || spoken) && length > room - count) {
      size_t wanted = count + length > 2 * room ? count + length : 2 * room;
      GSHSCENE_Glyph * grown = in->allocator->realloc_fn(
          in->allocator->ctx, glyphs, wanted * sizeof *glyphs);
      if (!grown) {
        result = GPDFSCENE_ERR_OOM;
        break;
      }
      glyphs = grown;
      {
        uint32_t * clusters = in->allocator->realloc_fn(
            in->allocator->ctx, said.clusters, wanted * sizeof *clusters);
        if (!clusters) {
          result = GPDFSCENE_ERR_OOM;
          break;
        }
        said.clusters = clusters;
      }
      room = wanted;
    }
    for (j = 0; j < length && font;) {
      gpdfscene_Code code;
      double step;
      if (!gpdfscene_font_next(font, bytes, length, &j, &code)) {
        result = GPDFSCENE_ERR_OOM;
        break;
      }
      if (in->seen) {
        size_t open = 0;
        while (open < in->mark_count && !in->actual[open]) {
          open++;
        }
        size_t under = in->mark_count;
        while (under > 0 && in->mcids[under - 1] < 0) {
          under--;
        }
        in->seen->code(in->seen->user, font, &code, state->text_mode,
            open < in->mark_count, under ? in->mcids[under - 1] : -1,
            under ? in->streams[under - 1] : 0);
      }
      if (code.missing && visible) {
        note(in, GPDFSCENE_SKIPPED_TEXT);
      }
      if (procs && visible && size != 0 && state->scale != 0) {
        GPDFSCENE_Text * const collect = in->collect;
        in->collect = NULL;
        result = draw_glyph(in, font, (uint8_t)code.glyph,
            (Matrix){size * state->scale, 0, 0, size, at, state->rise});
        in->collect = collect;
        if (result != GPDFSCENE_OK) {
          break;
        }
      }
      if (in->collect) {
        const double one_step = code.advance / 1000 * size;
        result = collect_glyph(in, font, &code, at,
            vertical ? size * state->scale : one_step * state->scale,
            vertical ? one_step : 0);
        if (result != GPDFSCENE_OK) {
          break;
        }
      }
      if (outlined) {
        const double along = vertical ? 0 : at;
        const double down = vertical ? at : 0;
        /* A run has one shape, so another width starts another run. */
        if (code.fit != run_fit) {
          if (count) {
            result = paint_run(in, glyphs, count,
                (Matrix){
                    sign * state->scale * run_fit, 0, 0, -sign, 0,
                    state->rise},
                &said);
            count = 0;
            said.length = 0;
            said.known = false;
            if (result != GPDFSCENE_OK) {
              break;
            }
          }
          run_fit = code.fit;
        }
        memset(&glyphs[count], 0, sizeof glyphs[count]);
        glyphs[count].id = code.glyph;
        glyphs[count].x = sign * (along + code.x / 1000 * size * state->scale) /
            (state->scale * run_fit);
        glyphs[count].y = -sign * (down + code.y / 1000 * size);
        if (!in->hidden && !say_glyph(in, font, &code, count, &said)) {
          result = GPDFSCENE_ERR_OOM;
          break;
        }
        count++;
      }
      if (spoken) {
        memset(&glyphs[count], 0, sizeof glyphs[count]);
        glyphs[count].id = code.glyph;
        glyphs[count].x = sign * at / state->scale;
        result = glyph_box(in, fabs(code.advance / 1000 * size),
            fabs(size), &glyphs[count].outline);
        if (result != GPDFSCENE_OK) {
          break;
        }
        count++;
        if (!say_glyph(in, font, &code, count - 1, &said)) {
          result = GPDFSCENE_ERR_OOM;
          break;
        }
      }
      step = code.advance / 1000 * size + state->char_space +
          (code.spaced ? state->word_space : 0);
      at += vertical ? step : step * state->scale;
    }
  }
  if (result == GPDFSCENE_OK && count && spoken) {
    result = say_run(in, glyphs, count,
        (Matrix){sign * state->scale, 0.0, 0.0, -sign, 0.0, state->rise},
        &said);
  }
  for (size_t k = 0; spoken && k < count; k++) {
    gshscene_resource_release(glyphs[k].outline);
  }
  if (result == GPDFSCENE_OK && count && !spoken) {
    /* The run's y is down and its size positive. */
    result = paint_run(in, glyphs, count,
        (Matrix){
            sign * state->scale * run_fit, 0, 0, -sign, 0, state->rise},
        &said);
  }
  if (said.text) {
    in->allocator->free_fn(in->allocator->ctx, said.text);
  }
  if (said.clusters) {
    in->allocator->free_fn(in->allocator->ctx, said.clusters);
  }
  if (glyphs) {
    in->allocator->free_fn(in->allocator->ctx, glyphs);
  }
  in->text = multiply(
      (Matrix){1, 0, 0, 1, vertical ? 0 : at, vertical ? at : 0}, in->text);
  return result;
}

/* ---- Operators ---------------------------------------------------------- */

typedef enum {
  OP_SAVE, OP_RESTORE, OP_CONCAT, OP_WIDTH, OP_CAP, OP_JOIN, OP_MITER, OP_DASH,
  OP_IGNORED, OP_INTENT, OP_GS, OP_MOVE, OP_LINE, OP_CUBIC, OP_CUBIC_V, OP_CUBIC_Y,
  OP_CLOSE, OP_RECTANGLE, OP_STROKE, OP_CLOSE_STROKE, OP_FILL, OP_FILL_EVEN,
  OP_FILL_STROKE, OP_FILL_STROKE_EVEN, OP_CLOSE_FILL_STROKE,
  OP_CLOSE_FILL_STROKE_EVEN, OP_END, OP_CLIP, OP_CLIP_EVEN, OP_GRAY_FILL,
  OP_GRAY_STROKE, OP_RGB_FILL, OP_RGB_STROKE, OP_CMYK_FILL, OP_CMYK_STROKE,
  OP_SPACE_FILL, OP_SPACE_STROKE, OP_COLOR_FILL, OP_COLOR_STROKE, OP_TEXT,
  OP_CHAR_SPACE, OP_WORD_SPACE, OP_SCALE, OP_LEADING, OP_FONT, OP_RISE,
  OP_MOVE_TEXT, OP_MOVE_TEXT_LEADING, OP_TEXT_MATRIX, OP_NEXT_LINE,
  OP_LINE_SHOW, OP_SPACED_SHOW, OP_SHOW_ARRAY, OP_XOBJECT, OP_IMAGE, OP_SHADING, OP_BEGIN_MARK, OP_MARKED, OP_END_MARK, OP_BEGIN_COMPATIBILITY,
  OP_END_COMPATIBILITY, OP_TEXT_MODE, OP_BEGIN_TEXT, OP_END_TEXT,
  OP_UNCOLORED
} Action;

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
    {{"ri", "N", "Applied to colors converted through a profile."}, OP_INTENT},
    {{"i", "n", "Ignored: a tolerance for flattening."}, OP_IGNORED},
    {{"gs", "N", "Line width, cap, join, miter limit and dashes applied; "
                 "transparency and transfer functions reported."}, OP_GS},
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
    {{"k", "nnnn", "Applied; converted by a profile or the simple formula."}, OP_CMYK_FILL},
    {{"K", "nnnn", "Applied; converted by a profile or the simple formula."}, OP_CMYK_STROKE},
    {{"cs", "N", "Applied."}, OP_SPACE_FILL},
    {{"CS", "N", "Applied."}, OP_SPACE_STROKE},
    {{"sc", "*", "Applied in the space in force."}, OP_COLOR_FILL},
    {{"SC", "*", "Applied in the space in force."}, OP_COLOR_STROKE},
    {{"scn", "*", "Applied in the space in force."}, OP_COLOR_FILL},
    {{"SCN", "*", "Applied in the space in force."}, OP_COLOR_STROKE},
    {{"BT", "", "Begins a text object."}, OP_BEGIN_TEXT},
    {{"ET", "", "Clips to the text shown in a clipping mode."}, OP_END_TEXT},
    {{"Tc", "n", "Applied."}, OP_CHAR_SPACE},
    {{"Tw", "n", "Applied."}, OP_WORD_SPACE},
    {{"Tz", "n", "Applied."}, OP_SCALE},
    {{"TL", "n", "Applied."}, OP_LEADING},
    {{"Tf", "Nn", "An embedded Type 1, TrueType or CFF font, simple or "
         "composite, or a Type 3 font; text in any other is reported."},
        OP_FONT},
    {{"Tr", "n", "Applied."}, OP_TEXT_MODE},
    {{"Ts", "n", "Applied."}, OP_RISE},
    {{"Td", "nn", "Applied."}, OP_MOVE_TEXT},
    {{"TD", "nn", "Applied."}, OP_MOVE_TEXT_LEADING},
    {{"Tm", "nnnnnn", "Applied."}, OP_TEXT_MATRIX},
    {{"T*", "", "Applied."}, OP_NEXT_LINE},
    {{"Tj", "s", "Drawn."}, OP_TEXT},
    {{"'", "s", "Drawn."}, OP_LINE_SHOW},
    {{"\"", "nns", "Drawn."}, OP_SPACED_SHOW},
    {{"TJ", "a", "Drawn."}, OP_SHOW_ARRAY},
    {{"d0", "nn", "A colored Type 3 glyph; ignored elsewhere."}, OP_IGNORED},
    {{"d1", "nnnnnn",
         "A Type 3 glyph in the color it is shown in; ignored elsewhere."},
        OP_UNCOLORED},
    {{"Do", "N", "Forms and images drawn."}, OP_XOBJECT},
    {{"BI", "?", "Drawn."}, OP_IMAGE},
    {{"sh", "N", "Axial and radial applied; others reported."}, OP_SHADING},
    {{"MP", "N", "Ignored: marks a point."}, OP_IGNORED},
    {{"DP", "N?", "Ignored: marks a point."}, OP_IGNORED},
    {{"BMC", "N", "Marks a sequence: nothing is drawn differently."},
        OP_BEGIN_MARK},
    {{"BDC", "N?", "Optional content that is off is not painted."}, OP_MARKED},
    {{"EMC", "", "Ends a marked sequence."}, OP_END_MARK},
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

static GPDFSCENE_Result image_at(Interpreter * in, GPDF_Ref ref,
    const GPDF_Object * object, const GPDF_Object * dictionary,
    const uint8_t * bytes, size_t length, bool * drawn);
/* `sh`: the shading over everything the clip lets through. */
static GPDFSCENE_Result paint_shading(
    Interpreter * in, const GPDF_Object * name) {
  const State * state = &in->states[in->depth];
  const GPDF_Object * object = NULL;
  const gpdfscene_Shading * shading = NULL;
  const GSHSCENE_Resource * resource = NULL;
  GSHGEOM_Path * path = NULL;
  GSHSCENE_Paint paint;
  GSHGEOM_Map map;
  Matrix local = {1, 0, 0, 1, 0, 0};
  Matrix space = placed_of(in);
  double box[4];
  bool paints = false;
  bool opened = false;
  GPDFSCENE_Result result = GPDFSCENE_OK;
  GPDF_Result read = resource_of(in, "Shading", name, &object);
  int i;

  if (read == GPDF_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  if (read == GPDF_OK) {
    result = shaded(in, object, &shading);
  }
  if (result != GPDFSCENE_OK) {
    return result;
  }
  if (!shading) {
    note(in, GPDFSCENE_SKIPPED_SHADING);
    return GPDFSCENE_OK;
  }
  if (space.a * space.d - space.b * space.c == 0) {
    return GPDFSCENE_OK;
  }
  memcpy(box, in->extent, sizeof box);
  if (shading->image && !shading->has_box) {
    /* The domain's parallelogram, whose edge the path antialiases. */
    local = pixels_of(shading, space);
    box[0] = box[1] = 0;
    box[2] = box[3] = GPDFSCENE_SHADING_SAMPLES;
  }
  else if (shading->has_box) {
    memcpy(box, shading->box, sizeof box);
    local = space;
    space = (Matrix){1, 0, 0, 1, 0, 0};
  }
  {
    const double linear[4] = {local.a, local.c, local.b, local.d};
    const double move[2] = {local.e, local.f};
    if (gshgeom_map_from_matrix(2, linear, move, &map) != GSHGEOM_OK) {
      note(in, GPDFSCENE_SKIPPED_DAMAGE);
      return GPDFSCENE_OK;
    }
  }
  result = from_geometry(in, gshgeom_path_create(NULL, NULL, 2, &path));
  if (result == GPDFSCENE_OK) {
    result = from_geometry(in,
        gshgeom_path_move_to(path, (GSHGEOM_Point){box[0], box[1], 0}));
  }
  for (i = 0; i < 3 && result == GPDFSCENE_OK; i++) {
    result = from_geometry(in,
        gshgeom_path_line_to(path,
            (GSHGEOM_Point){box[i < 2 ? 2 : 0], box[i > 0 ? 3 : 1], 0}));
  }
  if (result == GPDFSCENE_OK) {
    result = from_geometry(in, gshgeom_path_close(path));
  }
  if (result == GPDFSCENE_OK) {
    result = from_scene(
        in, gshscene_store_intern_path(in->store, path, &resource));
  }
  gshgeom_path_destroy(path);
  memset(&paint, 0, sizeof paint);
  if (result == GPDFSCENE_OK && shading->image && !shading->has_box) {
    /* The path is in the samples' own pixels. */
    result = samples_of(in, shading, (Matrix){1, 0, 0, 1, 0, 0},
        GSHSCENE_IMAGE_EXTEND_PAD, &paint, &paints);
  }
  else if (result == GPDFSCENE_OK) {
    result = gradient_of(in, shading, space, &paint, &paints);
  }
  if (result == GPDFSCENE_OK && resource && paints) {
    paint.rgba[3] = state->fill_alpha;
    result = open_object(in, state->fill_alpha, &opened);
    if (result == GPDFSCENE_OK) {
      result = from_scene(in,
          gshscene_list_fill(in->list, resource, &map, GSHGEOM_FILL_NONZERO,
              &paint, 0, 0.0));
    }
    result = pop_group(in, opened, result);
  }
  gshscene_resource_release(paint.resource);
  gshscene_resource_release(resource);
  return result;
}

static GPDFSCENE_Result do_xobject(
    Interpreter * in, const GPDF_Object * name);

static GPDFSCENE_Result perform(
    Interpreter * in, Action action, const GPDF_Operation * op) {
  State * state = &in->states[in->depth];
  GPDFSCENE_Result result = GPDFSCENE_OK;
  double p[6] = {0};
  size_t i;

  for (i = 0; i < op->count && i < 6; i++) {
    p[i] = number(op, i);
  }
  if (in->uncolored && action >= OP_GRAY_FILL && action <= OP_COLOR_STROKE) {
    return GPDFSCENE_OK; /* The glyph takes the color it is shown in. */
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
    else if (in->depth == in->floor) {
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
  case OP_UNCOLORED:
    if (in->in_glyph && !in->uncolored) {
      /* Strokes take the color the text is filled in, too. */
      state->stroke = state->fill;
      in->uncolored = true;
    }
    break;
  case OP_INTENT:
    set_intent(in, op->operands[0]);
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
    set_color(&state->fill, 1, op);
    break;
  case OP_GRAY_STROKE:
    set_color(&state->stroke, 1, op);
    break;
  case OP_RGB_FILL:
    set_color(&state->fill, 3, op);
    break;
  case OP_RGB_STROKE:
    set_color(&state->stroke, 3, op);
    break;
  case OP_CMYK_FILL:
    set_color(&state->fill, 4, op);
    break;
  case OP_CMYK_STROKE:
    set_color(&state->stroke, 4, op);
    break;
  case OP_SPACE_FILL:
    result = set_named_space(in, &state->fill, op->operands[0]);
    break;
  case OP_SPACE_STROKE:
    result = set_named_space(in, &state->stroke, op->operands[0]);
    break;
  case OP_COLOR_FILL:
    result = set_components(in, &state->fill, op);
    break;
  case OP_COLOR_STROKE:
    result = set_components(in, &state->stroke, op);
    break;
  case OP_TEXT:
    result = show(in, op->operands[0], NULL);
    break;
  case OP_SHOW_ARRAY:
    result = show(in, NULL, op->operands[0]);
    break;
  case OP_LINE_SHOW:
    next_line(in, 0, -state->leading);
    result = show(in, op->operands[0], NULL);
    break;
  case OP_SPACED_SHOW:
    state->word_space = p[0];
    state->char_space = p[1];
    next_line(in, 0, -state->leading);
    result = show(in, op->operands[2], NULL);
    break;
  case OP_CHAR_SPACE:
    state->char_space = p[0];
    break;
  case OP_WORD_SPACE:
    state->word_space = p[0];
    break;
  case OP_SCALE:
    state->scale = p[0] / 100;
    break;
  case OP_LEADING:
    state->leading = p[0];
    break;
  case OP_FONT:
    result = set_font(in, op->operands[0], p[1]);
    break;
  case OP_RISE:
    state->rise = p[0];
    break;
  case OP_MOVE_TEXT:
    next_line(in, p[0], p[1]);
    break;
  case OP_MOVE_TEXT_LEADING:
    state->leading = -p[1];
    next_line(in, p[0], p[1]);
    break;
  case OP_TEXT_MATRIX:
    in->line = (Matrix){p[0], p[1], p[2], p[3], p[4], p[5]};
    in->text = in->line;
    break;
  case OP_NEXT_LINE:
    next_line(in, 0, -state->leading);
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
    in->text_clips = in->clip_lost = false;
    drop_members(in);
    in->text = in->line = (Matrix){1, 0, 0, 1, 0, 0};
    break;
  case OP_END_TEXT:
    if (in->text_clips) {
      in->text_clips = false;
      result = clip_to_text(in);
    }
    break;
  case OP_XOBJECT:
    if (!in->hidden) {
      result = do_xobject(in, op->operands[0]);
    }
    break;
  case OP_IMAGE:
    if (!in->hidden) {
      bool drawn = false;
      if (op->count == 1 && op->image) {
        result = image_at(in, (GPDF_Ref){0, 0}, NULL, op->operands[0],
            op->image, op->image_length, &drawn);
      }
      if (result == GPDFSCENE_OK && !drawn) {
        note(in, GPDFSCENE_SKIPPED_IMAGE);
        result = left_image(in);
      }
    }
    break;
  case OP_SHADING:
    if (!in->hidden) {
      result = paint_shading(in, op->operands[0]);
    }
    break;
  case OP_BEGIN_MARK:
    open_mark(in, false);
    break;
  case OP_MARKED:
    result = marked(in, op);
    break;
  case OP_END_MARK:
    close_mark(in);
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
      if (in->form_depth && ++in->form_operators > MOST_FORM_OPERATORS) {
        return GPDFSCENE_ERR_LIMIT;
      }
      if (!in->compatibility) {
        note(in, GPDFSCENE_SKIPPED_OPERATOR);
      }
      continue;
    }
    if (in->form_depth && ++in->form_operators > MOST_FORM_OPERATORS) {
      return GPDFSCENE_ERR_LIMIT;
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

/* ---- Forms -------------------------------------------------------------- */

static void destroy_forms(Interpreter * in) {
  size_t i;
  for (i = 0; i < FORM_BUCKETS; i++) {
    while (in->forms[i]) {
      Form * form = in->forms[i];
      in->forms[i] = form->next;
      while (form->drawings) {
        Drawing * drawing = form->drawings;
        form->drawings = drawing->next;
        gshscene_resource_release(drawing->picture);
        in->allocator->free_fn(in->allocator->ctx, drawing);
      }
      gpdf_decoded_clear(&form->content, gpdf_doc_allocator(in->doc));
      in->allocator->free_fn(in->allocator->ctx, form);
    }
  }
}

/* Whether the space `group` states is one that is not blended in. */
static GPDFSCENE_Result foreign_space(
    Interpreter * in, const GPDF_Object * group, bool * out) {
  const GPDF_Object * name = NULL;
  const gpdfscene_Space * space = NULL;
  GPDF_Result read = gpdf_doc_dictionary_get(in->doc, group, "CS", &name);
  GPDFSCENE_Result result = GPDFSCENE_OK;

  if (read == GPDF_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  if (read == GPDF_OK && gpdf_object_type(name) != GPDF_OBJECT_NULL) {
    result = gpdfscene_colors_space(in->colors, name, in->resources, &space);
    *out = space && gpdfscene_space_components(space) == 4;
  }
  return result;
}

/* A form's `/Group`, if it makes it a transparency group (11.6.6). */
static GPDFSCENE_Result read_group(
    Interpreter * in, const GPDF_Object * object, Form * form) {
  const GPDF_Object * group = NULL;
  const GPDF_Object * value = NULL;
  GPDF_Result read =
      gpdf_doc_dictionary_get(in->doc, object, "Group", &group);

  if (read == GPDF_OK) {
    read = gpdf_doc_dictionary_get(in->doc, group, "S", &value);
  }
  if (read == GPDF_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  if (read != GPDF_OK || !is_name(value, "Transparency")) {
    return GPDFSCENE_OK;
  }
  form->group = true;
  read = gpdf_doc_dictionary_get(in->doc, group, "I", &value);
  if (read == GPDF_OK) {
    (void)gpdf_object_boolean(value, &form->isolated);
    read = gpdf_doc_dictionary_get(in->doc, group, "K", &value);
  }
  if (read == GPDF_OK) {
    (void)gpdf_object_boolean(value, &form->knockout);
  }
  if (read == GPDF_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  form->foreign = in->foreign;
  return foreign_space(in, group, &form->foreign);
}

/* The form at `ref`, read if this is the first use of it.  `*out` is NULL for
 * one that cannot be drawn. */
static GPDFSCENE_Result find_form(Interpreter * in, GPDF_Ref ref,
    const GPDF_Object * object, const GPDF_Object * glyph_resources,
    Form ** out) {
  const bool glyph = glyph_resources != NULL;
  Form ** bucket = &in->forms[ref.number % FORM_BUCKETS];
  const GPDF_Object * resources = NULL;
  Form * form;
  GPDFSCENE_Result result;
  double m[6] = {1, 0, 0, 1, 0, 0};
  double box[4];
  GPDF_Result matrix_read = GPDF_OK;
  GPDF_Result read = GPDF_OK;

  *out = NULL;
  if (glyph) {
    resources = glyph_resources;
  }
  else {
    read = gpdf_doc_dictionary_get(in->doc, object, "Resources", &resources);
  }
  if (read == GPDF_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  /* A form with no resources of its own uses those of what draws it. */
  if (read != GPDF_OK ||
      gpdf_object_type(resources) != GPDF_OBJECT_DICTIONARY) {
    resources = in->resources;
  }
  for (form = *bucket; form; form = form->next) {
    if (form->ref.number == ref.number &&
        form->ref.generation == ref.generation &&
        form->resources == resources && form->glyph == glyph) {
      *out = form;
      return GPDFSCENE_OK;
    }
  }
  read = GPDF_OK;
  if (glyph) {
    memset(box, 0, sizeof box);
  }
  else if (!numbers_of(in, object, "BBox", box, 4, &read)) {
    return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
  }
  if (!glyph && !numbers_of(in, object, "Matrix", m, 6, &matrix_read)) {
    const double identity[6] = {1, 0, 0, 1, 0, 0};
    memcpy(m, identity, sizeof m);
  }
  if (matrix_read == GPDF_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  form = in->allocator->calloc_fn(in->allocator->ctx, 1, sizeof *form);
  if (!form) {
    return GPDFSCENE_ERR_OOM;
  }
  read = gpdf_doc_stream_decode(in->doc, object, &form->content);
  if (read != GPDF_OK) {
    in->allocator->free_fn(in->allocator->ctx, form);
    /* A form in a filter or over a limit is left out; running out stops. */
    return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
  }
  form->ref = ref;
  form->glyph = glyph;
  if (!glyph) {
    result = read_group(in, object, form);
    if (result != GPDFSCENE_OK) {
      gpdf_decoded_clear(&form->content, gpdf_doc_allocator(in->doc));
      in->allocator->free_fn(in->allocator->ctx, form);
      return result;
    }
  }
  form->resources = resources;
  /* The box is clipped to and `sh` paints over it, so it must stay where a
   * rasterizer's coordinates reach; no page comes near that.  A larger one is
   * cut further to what each placement can show (draw_form()). */
  for (int k = 0; k < 4; k++) {
    box[k] = box[k] > 4e6 ? 4e6 : box[k] < -4e6 ? -4e6 : box[k];
    form->vast = form->vast || box[k] > VAST || box[k] < -VAST;
  }
  memcpy(form->box, box, sizeof box);
  form->matrix = (Matrix){m[0], m[1], m[2], m[3], m[4], m[5]};
  form->next = *bucket;
  *bucket = form;
  *out = form;
  return GPDFSCENE_OK;
}

static bool same_color(const Color * a, const Color * b) {
  if (a->patterned || b->patterned) {
    return a->patterned == b->patterned && a->shading == b->shading &&
        a->tile == b->tile && a->tinted == b->tinted &&
        memcmp(&a->base, &b->base, sizeof a->base) == 0 &&
        (!a->tinted ||
            (a->space == b->space && memcmp(a->c, b->c, sizeof a->c) == 0));
  }
  return a->space == b->space &&
      (!a->space ||
          memcmp(a->c, b->c,
              gpdfscene_space_components(a->space) * sizeof a->c[0]) == 0);
}

/* Whether two states draw a form alike: all but the matrix and the clips. */
static bool same_inherited(const State * a, const State * b) {
  return same_color(&a->fill, &b->fill) &&
      same_color(&a->stroke, &b->stroke) && a->width == b->width &&
      a->miter_limit == b->miter_limit && a->cap == b->cap &&
      a->join == b->join && a->dash_offset == b->dash_offset &&
      a->dash_count == b->dash_count && a->text_mode == b->text_mode &&
      a->intent == b->intent && a->transfer == b->transfer &&
      a->font == b->font && a->size == b->size &&
      a->fill_alpha == b->fill_alpha && a->stroke_alpha == b->stroke_alpha &&
      a->blend == b->blend && a->mask == b->mask &&
      (!a->mask || memcmp(&a->mask_map, &b->mask_map, sizeof a->mask_map) == 0) &&
      a->char_space == b->char_space && a->word_space == b->word_space &&
      a->scale == b->scale && a->zoom == b->zoom && a->leading == b->leading && a->rise == b->rise &&
      memcmp(a->dashes, b->dashes, a->dash_count * sizeof a->dashes[0]) == 0;
}

/* The content of a form in `in->list`, clipped to its box. */
static GPDFSCENE_Result run_form(Interpreter * in, const Form * form) {
  GPDF_Content * content = NULL;
  GPDFSCENE_Result result;
  const double x = form->box[0] < form->box[2] ? form->box[0] : form->box[2];
  const double y = form->box[1] < form->box[3] ? form->box[1] : form->box[3];
  const double w = form->box[0] < form->box[2] ? form->box[2] - x
                                               : form->box[0] - x;
  const double h = form->box[1] < form->box[3] ? form->box[3] - y
                                               : form->box[1] - y;
  GPDF_Result read = gpdf_content_create(in->allocator, NULL, NULL,
      form->content.data, form->content.length, &content);
  if (read != GPDF_OK) {
    return from_pdf(read);
  }
  result = GPDFSCENE_OK;
  /* A second clip of a tile to its cell would leave seams between copies. */
  if (!form->glyph && !form->tile) {
    result = move_to(in, x, y);
    if (result == GPDFSCENE_OK && in->has_current) {
      result = line_to(in, x + w, y);
    }
    if (result == GPDFSCENE_OK && in->has_current) {
      result = line_to(in, x + w, y + h);
    }
    if (result == GPDFSCENE_OK && in->has_current) {
      result = line_to(in, x, y + h);
    }
    if (result == GPDFSCENE_OK) {
      result = close_subpath(in);
    }
    if (result == GPDFSCENE_OK) {
      in->clip_rule = GSHGEOM_FILL_NONZERO;
      result = end_path(in, -1, false);
    }
  }
  if (result == GPDFSCENE_OK) {
    result = run(in, content);
  }
  drop_path(in);
  gpdf_content_destroy(content);
  return result;
}

/* Record a form, as the state in force draws it, into a picture of its own.
 * `*out` gets the drawing, which the form holds. */
static GPDFSCENE_Result record_form(
    Interpreter * in, Form * form, Drawing ** out) {
  /* What the form's content must leave as it was. */
  GSHSCENE_List * const list = in->list;
  const GPDF_Object * const resources = in->resources;
  const Matrix page = in->page;
  const size_t depth = in->depth;
  const size_t floor = in->floor;
  const size_t too_deep = in->too_deep;
  const size_t mark_count = in->mark_count;
  const size_t marks_too_deep = in->marks_too_deep;
  const unsigned compatibility = in->compatibility;
  const bool text_clips = in->text_clips;
  const bool clip_lost = in->clip_lost;
  GSHSCENE_Clip_Member * const members = in->members;
  const size_t member_count = in->member_count;
  const size_t member_room = in->member_room;
  const bool in_glyph = in->in_glyph;
  const bool uncolored = in->uncolored;
  const bool knockout = in->knockout;
  /* A path being built where the form is met: `scn` and `gs` can follow
   * construction in a file that breaks the rule, and readers keep it. */
  GSHGEOM_Path * const path = in->path;
  GSHGEOM_Path * const thin = in->thin;
  const Flat shape = in->shape;
  const double start[2] = {in->start[0], in->start[1]};
  const double current[2] = {in->current[0], in->current[1]};
  const bool has_current = in->has_current;
  const bool closed = in->closed;
  const int clip_rule = in->clip_rule;
  const Matrix text = in->text;
  const Matrix line = in->line;
  uint32_t before[GPDFSCENE_FEATURE_COUNT];
  double extent[4];
  GSHSCENE_List * own = NULL;
  Drawing * drawing;
  State * state;
  GPDFSCENE_Result result;
  int i;

  *out = NULL;
  drawing = in->allocator->calloc_fn(in->allocator->ctx, 1, sizeof *drawing);
  if (!drawing) {
    return GPDFSCENE_ERR_OOM;
  }
  drawing->inherited = in->states[depth];
  memcpy(extent, in->extent, sizeof extent);
  memcpy(before, in->report.count, sizeof before);
  /* The list's own allocator and limits are not to be had: the defaults. */
  result = from_scene(
      in, gshscene_list_create(NULL, NULL, in->store, &own));
  if (result == GPDFSCENE_OK && own) {
    in->path = NULL;
    in->thin = NULL;
    drop_path(in);
    in->clip_rule = -1;
    if (form->group) {
    in->knockout = form->knockout;
  }
  in->list = own;
    in->resources = form->resources;
    in->page = (Matrix){1, 0, 0, 1, 0, 0};
    for (i = 0; i < 4; i++) {
      /* A glyph states no box: ten thousand of its units hold any. */
      in->extent[i] = form->glyph ? (i < 2 ? -1e4 : 1e4) : form->box[i];
    }
    in->states[depth + 1] = in->states[depth];
    state = &in->states[++in->depth];
    state->clips = 0;
    state->ctm = (Matrix){1, 0, 0, 1, 0, 0};
    in->floor = in->depth;
    in->too_deep = 0;
    in->marks_too_deep = 0;
    in->compatibility = 0;
    in->form_depth++;
    /* A form's text object is its own. */
    in->members = NULL;
    in->member_count = in->member_room = 0;
    in->text_clips = in->clip_lost = false;
    if (form->glyph) {
      in->in_glyph = true;
      in->uncolored = false;
      state->text_mode = 0;
    }
    const uint32_t stream = in->stream;
    in->stream = form->ref.number;
    form->open = true;
    result = run_form(in, form);
    form->open = false;
    in->stream = stream;
    in->form_depth--;
    /* Whatever the content left open. */
    for (;;) {
      GPDFSCENE_Result popped = pop_clips(in);
      if (result == GPDFSCENE_OK) {
        result = popped;
      }
      if (in->depth == in->floor) {
        break;
      }
      in->depth--;
    }
    in->depth = depth;
    while (in->mark_count > mark_count) {
      close_mark(in);
    }
    in->list = list;
    in->resources = resources;
    in->page = page;
    memcpy(in->extent, extent, sizeof in->extent);
    in->floor = floor;
    in->too_deep = too_deep;
    in->marks_too_deep = marks_too_deep;
    in->compatibility = compatibility;
    destroy_members(in);
    in->members = members;
    in->member_count = member_count;
    in->member_room = member_room;
    in->text_clips = text_clips;
    in->clip_lost = clip_lost;
    in->in_glyph = in_glyph;
    in->knockout = knockout;
  in->uncolored = uncolored;
    drop_path(in);
    in->path = path;
    in->thin = thin;
    in->shape = shape;
    memcpy(in->start, start, sizeof in->start);
    memcpy(in->current, current, sizeof in->current);
    in->has_current = has_current;
    in->closed = closed;
    in->clip_rule = clip_rule;
    in->text = text;
    in->line = line;
    if (result == GPDFSCENE_OK) {
      result = from_scene(in, gshscene_list_close(own));
    }
    if (result == GPDFSCENE_OK) {
      result = from_scene(in,
          gshscene_store_intern_picture(in->store, own, &drawing->picture));
    }
  }
  gshscene_list_destroy(own);
  if (result != GPDFSCENE_OK || !drawing->picture) {
    gshscene_resource_release(drawing->picture);
    in->allocator->free_fn(in->allocator->ctx, drawing);
    return result;
  }
  for (i = 0; i < GPDFSCENE_FEATURE_COUNT; i++) {
    drawing->count[i] = in->report.count[i] - before[i];
  }
  drawing->next = form->drawings;
  form->drawings = drawing;
  *out = drawing;
  return GPDFSCENE_OK;
}

/* The inverse of a matrix, or the identity where it has none. */
static void initial_state(State * state);

/* A tiling pattern: its cell is recorded once, from the state a content
 * stream starts with (8.7.3.1), and repeated by the paint. */
static GPDFSCENE_Result set_tile(Interpreter * in, Color * color,
    const GPDF_Operation * op, const GPDF_Object * pattern) {
  State * state = &in->states[in->depth];
  State outer;
  int zoom;
  const bool uncolored = in->uncolored;
  const size_t hidden = in->hidden;
  const GPDF_Object * patterns = NULL;
  const GPDF_Object * written = NULL;
  const GPDF_Object * value = NULL;
  const char * key;
  size_t length = 0;
  size_t i;
  double paint_type = 0;
  double step[2] = {0, 0};
  GPDF_Ref ref;
  Form * form = NULL;
  Drawing * drawing;
  GPDF_Result read;
  GPDFSCENE_Result result;

  key = name_of(op->operands[op->count - 1], &length);
  read =
      gpdf_doc_dictionary_get(in->doc, in->resources, "Pattern", &patterns);
  if (read == GPDF_OK && key) {
    written = gpdf_dictionary_find_bytes(patterns, key, length);
    read = gpdf_doc_dictionary_get(in->doc, pattern, "PaintType", &value);
  }
  if (read == GPDF_OK) {
    (void)gpdf_object_number(value, &paint_type);
    read = gpdf_doc_dictionary_get(in->doc, pattern, "XStep", &value);
  }
  if (read == GPDF_OK) {
    (void)gpdf_object_number(value, &step[0]);
    read = gpdf_doc_dictionary_get(in->doc, pattern, "YStep", &value);
  }
  if (read == GPDF_OK) {
    (void)gpdf_object_number(value, &step[1]);
  }
  if (read == GPDF_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  if (read != GPDF_OK || gpdf_object_reference(written, &ref) != GPDF_OK ||
      (paint_type != 1 && paint_type != 2) || !(step[0] > -1e15) ||
      !(step[0] < 1e15) || !(step[1] > -1e15) || !(step[1] < 1e15) ||
      step[0] == 0 || step[1] == 0) {
    return GPDFSCENE_OK;
  }
  if (paint_type == 2) {
    /* The operands before the name are the color. */
    if (!color->space ||
        op->count - 1 != gpdfscene_space_components(color->space)) {
      note(in, GPDFSCENE_SKIPPED_DAMAGE);
      return GPDFSCENE_OK;
    }
    for (i = 0; i + 1 < op->count; i++) {
      color->c[i] = number(op, i);
    }
    gpdfscene_space_clamp(color->space, color->c);
  }
  result = find_form(in, ref, pattern, NULL, &form);
  /* A tile that paints with itself has no end. */
  if (result != GPDFSCENE_OK || !form || form->open) {
    return result;
  }
  form->tile = true;
  /* `color` is of the state, which is put by while the cell is recorded. */
  zoom = state->zoom + power_of(multiply(color->base, in->page));
  outer = *state;
  initial_state(state);
  state->zoom = zoom;
  for (drawing = form->drawings; drawing; drawing = drawing->next) {
    if (drawing->uncolored == (paint_type == 2) &&
        same_inherited(&drawing->inherited, state)) {
      break;
    }
  }
  if (!drawing && in->form_depth < MOST_FORMS) {
    in->uncolored = paint_type == 2;
    /* The tile is recorded whole, wherever it is named. */
    in->hidden = 0;
    {
      GPDFSCENE_Text * const collect = in->collect;
      in->collect = NULL;
      result = record_form(in, form, &drawing);
      in->collect = collect;
    }
    in->hidden = hidden;
    in->uncolored = uncolored;
    if (drawing) {
      drawing->uncolored = paint_type == 2;
    }
  }
  *state = outer;
  if (result == GPDFSCENE_OK && drawing) {
    const double * box = form->box;
    color->tile = drawing->picture;
    color->cell[0] = box[0] < box[2] ? box[0] : box[2];
    color->cell[1] = box[1] < box[3] ? box[1] : box[3];
    color->cell[2] = (box[0] < box[2] ? box[2] : box[0]) - color->cell[0];
    color->cell[3] = (box[1] < box[3] ? box[3] : box[1]) - color->cell[1];
    color->step[0] = step[0] < 0 ? -step[0] : step[0];
    color->step[1] = step[1] < 0 ? -step[1] : step[1];
    color->tinted = paint_type == 2;
  }
  else if (result == GPDFSCENE_OK) {
    note(in, GPDFSCENE_SKIPPED_DAMAGE);
  }
  return result;
}

static Matrix inverse(Matrix m) {
  const double d = m.a * m.d - m.b * m.c;
  Matrix out = {1, 0, 0, 1, 0, 0};
  if (d != 0) {
    out.a = m.d / d;
    out.b = -m.b / d;
    out.c = -m.c / d;
    out.d = m.a / d;
    out.e = (m.c * m.f - m.d * m.e) / d;
    out.f = (m.b * m.e - m.a * m.f) / d;
  }
  return out;
}

/* Cut a box, in the space `m` maps from, to the part of it that can show in
 * the list in hand.  A flat `m` shows nothing whatever the box is. */
static void cut_to_seen(const Interpreter * in, Matrix m, double box[4]) {
  if (m.a * m.d - m.b * m.c == 0) {
    return;
  }
  const Matrix back = inverse(m);
  double seen[4] = {INFINITY, INFINITY, -INFINITY, -INFINITY};
  for (int i = 0; i < 4; i++) {
    const double px = in->extent[i & 1 ? 2 : 0];
    const double py = in->extent[i & 2 ? 3 : 1];
    const double x = back.a * px + back.c * py + back.e;
    const double y = back.b * px + back.d * py + back.f;
    seen[0] = gmath_fmin(seen[0], x);
    seen[1] = gmath_fmin(seen[1], y);
    seen[2] = gmath_fmax(seen[2], x);
    seen[3] = gmath_fmax(seen[3], y);
  }
  for (int k = 0; k < 4; k++) {
    const int low = k & 1, high = low + 2;
    box[k] = gmath_fmin(gmath_fmax(box[k], seen[low]), seen[high]);
  }
}

/* Draw a form that `matrix` carries into user space. */
static GPDFSCENE_Result draw_form(
    Interpreter * in, Form * form, Matrix matrix) {
  const State outer = in->states[in->depth];
  State * state = &in->states[in->depth];
  const bool foreign = in->foreign;
  Drawing * drawing;
  GSHGEOM_Map map;
  Matrix m = multiply(multiply(matrix, state->ctm), in->page);
  GPDFSCENE_Result result = GPDFSCENE_OK;
  bool opened = false;
  int i;

  /* A group's content starts with no transparency of its own, which applies
   * to the group as a whole; any other's inherits it, and a mask lies where
   * it did. */
  if (form->group) {
    state->fill_alpha = state->stroke_alpha = 1;
    state->blend = GSHSCENE_COMPOSITE_SRC_OVER;
    state->mask = NULL;
    in->foreign = form->foreign;
  }
  else if (state->mask) {
    state->mask_map = multiply(state->mask_map, inverse(m));
  }
  /* A pattern taken into the form stays where it was. */
  if (state->fill.patterned) {
    state->fill.base =
        multiply(multiply(state->fill.base, in->page), inverse(m));
  }
  if (state->stroke.patterned) {
    state->stroke.base =
        multiply(multiply(state->stroke.base, in->page), inverse(m));
  }
  state->zoom += power_of(m);
  /* Text has to be met at every use, and a vast box shows a different part at
   * each. */
  for (drawing = in->collect || form->vast ? NULL : form->drawings; drawing;
       drawing = drawing->next) {
    if (same_inherited(&drawing->inherited, state)) {
      break;
    }
  }
  if (drawing) {
    for (i = 0; i < GPDFSCENE_FEATURE_COUNT; i++) {
      uint32_t room = UINT32_MAX - in->report.count[i];
      in->report.count[i] +=
          drawing->count[i] < room ? drawing->count[i] : room;
    }
  }
  else {
    const Matrix outside = in->outer;
    double box[4];
    memcpy(box, form->box, sizeof box);
    if (form->vast) {
      cut_to_seen(in, m, form->box);
    }
    in->outer = multiply(m, outside);
    result = record_form(in, form, &drawing);
    in->outer = outside;
    memcpy(form->box, box, sizeof box);
  }
  *state = outer;
  if (result == GPDFSCENE_OK && drawing) {
    const double linear[4] = {m.a, m.c, m.b, m.d};
    const double move[2] = {m.e, m.f};
    if (gshgeom_map_from_matrix(2, linear, move, &map) != GSHGEOM_OK) {
      note(in, GPDFSCENE_SKIPPED_DAMAGE);
    }
    else {
      if (form->group) {
        /* The space the group composites in is its own. */
        result = push_group(in, outer.fill_alpha, outer.blend, outer.mask,
            outer.mask_map, form->isolated, form->knockout, &opened);
      }
      if (result == GPDFSCENE_OK) {
        result = from_scene(in,
            gshscene_list_instance(
                in->list, drawing->picture, &map, 0, 0.0));
      }
      result = pop_group(in, opened, result);
    }
  }
  in->foreign = foreign;
  return result;
}

/* The soft mask of a graphics state (11.6.5.2): its group recorded as a
 * picture, placed where `gs` is met. */
static GPDFSCENE_Result load_mask(
    Interpreter * in, const GPDF_Object * dictionary) {
  const State saved = in->states[in->depth];
  State * state = &in->states[in->depth];
  const GPDF_Object * object = NULL;
  const GPDF_Object * written;
  const GPDF_Object * value = NULL;
  const GPDF_Object * transfer = NULL;
  const GPDF_Object * backdrop = NULL;
  const bool foreign = in->foreign;
  Matrix map;
  Masked * masked;
  Form * form = NULL;
  Drawing * drawing = NULL;
  GSHSCENE_Mask mask;
  double samples[256];
  GPDF_Ref ref = {0, 0};
  GPDFSCENE_Result result = GPDFSCENE_OK;
  GPDF_Result read;
  size_t i;

  state->mask = NULL;
  written = gpdf_dictionary_find(dictionary, "G");
  read = gpdf_doc_get(in->doc, written, &object);
  if (read == GPDF_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  if (read != GPDF_OK || gpdf_object_type(object) != GPDF_OBJECT_STREAM ||
      gpdf_object_reference(written, &ref) != GPDF_OK ||
      in->form_depth >= MOST_FORMS || in->depth + 1 >= MOST_STATES) {
    note(in, GPDFSCENE_SKIPPED_GRAPHICS_STATE);
    return GPDFSCENE_OK;
  }
  result = find_form(in, ref, object, NULL, &form);
  if (result != GPDFSCENE_OK) {
    return result;
  }
  /* A mask whose group asks for itself is not drawn. */
  if (form == NULL || form->open) {
    note(in, GPDFSCENE_SKIPPED_GRAPHICS_STATE);
    return GPDFSCENE_OK;
  }
  map = multiply(multiply(form->matrix, state->ctm), in->page);
  for (masked = in->masks; masked; masked = masked->next) {
    if (masked->object == dictionary &&
        memcmp(&masked->map, &map, sizeof map) == 0) {
      state->mask = masked;
      state->mask_map = map;
      return GPDFSCENE_OK;
    }
  }
  state->fill_alpha = state->stroke_alpha = 1;
  state->blend = GSHSCENE_COMPOSITE_SRC_OVER;
  state->zoom += power_of(map);
  in->foreign = form->foreign;
  for (drawing = form->vast ? NULL : form->drawings; drawing;
       drawing = drawing->next) {
    if (same_inherited(&drawing->inherited, state)) {
      break;
    }
  }
  if (!drawing) {
    GPDFSCENE_Text * const collect = in->collect;
    double box[4];
    memcpy(box, form->box, sizeof box);
    if (form->vast) {
      cut_to_seen(in, map, form->box);
    }
    in->collect = NULL;
    result = record_form(in, form, &drawing);
    in->collect = collect;
    memcpy(form->box, box, sizeof box);
  }
  *state = saved;
  state->mask = NULL;
  in->foreign = foreign;
  if (result != GPDFSCENE_OK || !drawing) {
    return result;
  }
  memset(&mask, 0, sizeof mask);
  mask.picture = drawing->picture;
  read = gpdf_doc_dictionary_get(in->doc, dictionary, "S", &value);
  if (read == GPDF_OK) {
    read = gpdf_doc_dictionary_get(in->doc, dictionary, "TR", &transfer);
  }
  if (read == GPDF_OK) {
    read = gpdf_doc_dictionary_get(in->doc, dictionary, "BC", &backdrop);
  }
  if (read != GPDF_OK) {
    return from_pdf(read);
  }
  mask.mode = GSHSCENE_MASK_LUMINANCE;
  mask.coefficients = GSHSCENE_MASK_COEFF_LUM;
  if (is_name(value, "Alpha")) {
    mask.mode = GSHSCENE_MASK_ALPHA;
    mask.coefficients = 0;
  }
  else if (gpdf_array_count(backdrop)) {
    /* The backdrop is in the group's space; black where none is stated. */
    const GPDF_Object * group = NULL;
    const GPDF_Object * name = NULL;
    const gpdfscene_Space * space = NULL;
    read = gpdf_doc_dictionary_get(in->doc, object, "Group", &group);
    if (read == GPDF_OK) {
      read = gpdf_doc_dictionary_get(in->doc, group, "CS", &name);
    }
    if (read == GPDF_ERR_OOM) {
      return GPDFSCENE_ERR_OOM;
    }
    if (read == GPDF_OK) {
      result =
          gpdfscene_colors_space(in->colors, name, form->resources, &space);
      if (result != GPDFSCENE_OK) {
        return result;
      }
    }
    if (space) {
      Color color;
      GSHSCENE_Paint paint;
      bool paints = false;
      memset(&color, 0, sizeof color);
      color.space = space;
      gpdfscene_space_initial(space, color.c);
      for (i = 0; i < gpdfscene_space_components(space) &&
           i < gpdf_array_count(backdrop);
           i++) {
        (void)gpdf_object_number(gpdf_array_get(backdrop, i), &color.c[i]);
      }
      gpdfscene_space_clamp(space, color.c);
      result = paint_of(in, &color, NULL, &paint, &paints);
      if (result != GPDFSCENE_OK) {
        return result;
      }
      if (paints) {
        memcpy(mask.backdrop, paint.rgba, sizeof mask.backdrop);
      }
    }
  }
  if (gpdf_object_type(transfer) != GPDF_OBJECT_NULL &&
      !is_name(transfer, "Identity")) {
    GPDFSCENE_Function * function = NULL;
    result = gpdfscene_function_load(in->doc, transfer, in->allocator,
        &function);
    if (result == GPDFSCENE_ERR_OOM) {
      return result;
    }
    if (result == GPDFSCENE_OK &&
        gpdfscene_function_inputs(function) == 1 &&
        gpdfscene_function_outputs(function) == 1) {
      for (i = 0; i < 256 && result == GPDFSCENE_OK; i++) {
        const double at = (double)i / 255;
        result = gpdfscene_function_evaluate(function, &at, &samples[i]);
        samples[i] = samples[i] > 0 ? (samples[i] < 1 ? samples[i] : 1) : 0;
      }
    }
    else {
      result = GPDFSCENE_ERR_UNSUPPORTED;
    }
    gpdfscene_function_free(function);
    if (result == GPDFSCENE_OK) {
      mask.transfer.kind = GSHSCENE_TRANSFER_TABLE;
      mask.transfer.sample_count = 256;
      mask.transfer.samples = samples;
    }
    else {
      note(in, GPDFSCENE_SKIPPED_GRAPHICS_STATE);
    }
  }
  masked = in->allocator->calloc_fn(in->allocator->ctx, 1, sizeof *masked);
  if (!masked) {
    return GPDFSCENE_ERR_OOM;
  }
  result = from_scene(
      in, gshscene_store_intern_mask(in->store, &mask, &masked->mask));
  if (result != GPDFSCENE_OK || !masked->mask) {
    in->allocator->free_fn(in->allocator->ctx, masked);
    return result;
  }
  masked->object = dictionary;
  masked->map = map;
  masked->next = in->masks;
  in->masks = masked;
  state->mask = masked;
  state->mask_map = map;
  return GPDFSCENE_OK;
}

static void destroy_masks(Interpreter * in) {
  while (in->transfers) {
    Transfer * transfer = in->transfers;
    in->transfers = transfer->next;
    in->allocator->free_fn(in->allocator->ctx, transfer);
  }
  while (in->masks) {
    Masked * masked = in->masks;
    in->masks = masked->next;
    gshscene_resource_release(masked->mask);
    in->allocator->free_fn(in->allocator->ctx, masked);
  }
}

/* `Do`: a form is drawn; an image is marked where it would be; either may be
 * optional content that is off. */
/* The unit square, which an image covers (8.9.4). */
static GPDFSCENE_Result unit_square(Interpreter * in) {
  GSHGEOM_Path * path = NULL;
  GPDFSCENE_Result result;
  int i;
  if (in->square) {
    return GPDFSCENE_OK;
  }
  result = from_geometry(in, gshgeom_path_create(NULL, NULL, 2, &path));
  if (result == GPDFSCENE_OK) {
    result = from_geometry(
        in, gshgeom_path_move_to(path, (GSHGEOM_Point){0, 0, 0}));
  }
  for (i = 0; i < 3 && result == GPDFSCENE_OK; i++) {
    result = from_geometry(in,
        gshgeom_path_line_to(path, (GSHGEOM_Point){i < 2, i > 0, 0}));
  }
  if (result == GPDFSCENE_OK) {
    result = from_geometry(in, gshgeom_path_close(path));
  }
  if (result == GPDFSCENE_OK) {
    result = from_scene(
        in, gshscene_store_intern_path(in->store, path, &in->square));
  }
  gshgeom_path_destroy(path);
  return result;
}

/* Whether an image is smoothed where it is enlarged though it does not ask to
 * be: one with at least 48 texels to the inch of the page, which is enlarged
 * little at the sizes pages are read at.  A coarser one is a picture of
 * squares and stays one (8.9.5.3 leaves this to the reader). */
static bool fine(const Interpreter * in, const gpdfscene_Image * image) {
  const State * state = &in->states[in->depth];
  const Matrix m = multiply(state->ctm, in->page);
  double across = m.a * m.a + m.b * m.b;
  double down = m.c * m.c + m.d * m.d;
  double most = 1.5 * 1.5; /* Points to a texel, squared. */
  int zoom;
  for (zoom = state->zoom; zoom > 0; zoom--) {
    most /= 4;
  }
  for (; zoom < 0; zoom++) {
    most *= 4;
  }
  return across <= most * image->width * image->width &&
      down <= most * image->height * image->height;
}

/* `image`'s colors put through `transfer`, as a new image in `*out`; NULL for
 * one whose samples are not the bytes an image is read as. */
static GPDFSCENE_Result transferred_image(Interpreter * in,
    const Transfer * transfer, const gpdfscene_Image * image,
    const GSHSCENE_Resource ** out) {
  GSHSCENE_Image_Info info;
  *out = NULL;
  if (gshscene_resource_image(image->image, &info) != GSHSCENE_OK ||
      info.layout != GSHSCENE_IMAGE_RGBA || info.bits != 8 ||
      info.sample_type != GSHSCENE_IMAGE_UNORM ||
      info.alpha_form != GSHSCENE_IMAGE_ALPHA_STRAIGHT) {
    return GPDFSCENE_OK;
  }
  /* A channel's values are 256, so each is put through once. */
  uint8_t table[3][256];
  for (int i = 0; i < 256; i++) {
    double rgb[3] = {i / 255.0, i / 255.0, i / 255.0};
    transferred(transfer, rgb);
    for (int c = 0; c < 3; c++) {
      table[c][i] = (uint8_t)(rgb[c] * 255 + 0.5);
    }
  }
  const GIMG_Pixel_Format rgba = GIMG_PIXEL_RGBA8;
  GIMG_Raster * raster = NULL;
  if (gimg_raster_create(info.width, info.height, &rgba, GIMG_RASTER_OWNED,
          NULL, 0, &raster) != GIMG_OK) {
    return GPDFSCENE_ERR_OOM;
  }
  for (uint32_t y = 0; y < info.height; y++) {
    const uint8_t * from = gshscene_image_row(image->image, y);
    uint8_t * to = (uint8_t *)gimg_raster_pixels(raster) +
        gimg_raster_stride_bytes(raster) * y;
    for (uint32_t x = 0; x < info.width; x++, from += 4, to += 4) {
      for (int c = 0; c < 3; c++) {
        to[c] = table[c][from[c]];
      }
      to[3] = from[3];
    }
  }
  GSHSCENE_Image_Params params;
  memset(&params, 0, sizeof params);
  params.space = info.space;
  const GSHSCENE_Result made =
      gshscene_store_intern_image_take(in->store, raster, &params, out);
  if (made != GSHSCENE_OK) {
    gimg_raster_destroy(raster);
    *out = NULL;
  }
  return from_scene(in, made);
}

/* Fill the unit square with `samples`, which are `image`'s or what has been
 * made of them: the first row is at the top. */
static GPDFSCENE_Result place_image(Interpreter * in,
    const gpdfscene_Image * image, const GSHSCENE_Resource * samples) {
  State * state = &in->states[in->depth];
  const double linear[4] = {
      1.0 / image->width, 0, 0, -1.0 / image->height};
  const double move[2] = {0, 1};
  const Masked * held = state->mask;
  GSHSCENE_Image_Paint placed;
  GSHSCENE_Paint tint;
  GSHSCENE_Paint paint;
  GSHGEOM_Map map;
  GPDFSCENE_Result result;
  bool paints = true;
  bool opened = false;

  if (image->cmyk & GPDFSCENE_CMYK_FORMULA) {
    note(in, GPDFSCENE_APPROXIMATED_CMYK);
  }
  in->report.cmyk |= image->cmyk;
  if (image->profile_bad) {
    note(in, GPDFSCENE_APPROXIMATED_PROFILE);
  }
  if (image->damaged) {
    note(in, GPDFSCENE_SKIPPED_DAMAGE);
  }
  gshscene_image_paint_init(&placed);
  placed.image = samples;
  placed.extend_x = placed.extend_y = GSHSCENE_IMAGE_EXTEND_PAD;
  placed.magnify = image->interpolate || fine(in, image)
      ? GSHSCENE_IMAGE_FILTER_LINEAR
      : GSHSCENE_IMAGE_FILTER_NEAREST;
  placed.minify = GSHSCENE_IMAGE_FILTER_AREA;
  result = unit_square(in);
  if (result == GPDFSCENE_OK && image->stencil) {
    result = paint_of(in, &state->fill, NULL, &tint, &paints);
    tint.rgba[3] = state->fill_alpha;
    placed.tint = &tint;
  }
  if (result != GPDFSCENE_OK || !paints || !in->square) {
    return result;
  }
  if (gshgeom_map_from_matrix(2, linear, move, &placed.map) != GSHGEOM_OK ||
      !item_map(in, &map)) {
    note(in, GPDFSCENE_SKIPPED_DAMAGE);
    return GPDFSCENE_OK;
  }
  memset(&paint, 0, sizeof paint);
  paint.kind = GSHSCENE_PAINT_IMAGE;
  paint.rgba[3] = image->stencil ? 1 : state->fill_alpha;
  result = from_scene(in,
      gshscene_store_intern_image_paint(
          in->store, &placed, &paint.resource));
  if (result != GPDFSCENE_OK || !paint.resource) {
    return result;
  }
  /* An image's own soft mask stands in place of the state's (11.6.5.3). */
  if (image->soft) {
    state->mask = NULL;
  }
  result = open_object(in, state->fill_alpha, &opened);
  if (result == GPDFSCENE_OK) {
    result = from_scene(in,
        gshscene_list_fill(in->list, in->square, &map, GSHGEOM_FILL_NONZERO,
            &paint, 0, 0.0));
  }
  state->mask = held;
  result = pop_group(in, opened, result);
  gshscene_resource_release(paint.resource);
  return result;
}

/* Fill the unit square with an image. */
static GPDFSCENE_Result draw_image(
    Interpreter * in, const gpdfscene_Image * image) {
  const Transfer * transfer = in->states[in->depth].transfer;
  const GSHSCENE_Resource * put = NULL;
  /* A stencil's color is the fill's, which has been through it. */
  if (transfer && !image->stencil) {
    const GPDFSCENE_Result made =
        transferred_image(in, transfer, image, &put);
    if (made != GPDFSCENE_OK) {
      return made;
    }
    if (!put) {
      note(in, GPDFSCENE_SKIPPED_GRAPHICS_STATE);
    }
  }
  const GPDFSCENE_Result result =
      place_image(in, image, put ? put : image->image);
  gshscene_resource_release(put);
  return result;
}

/* Read and draw an image; `*drawn` is false for one that is left out.  An
 * XObject is read once, by its reference. */
static GPDFSCENE_Result image_at(Interpreter * in, GPDF_Ref ref,
    const GPDF_Object * object, const GPDF_Object * dictionary,
    const uint8_t * bytes, size_t length, bool * drawn) {
  const int outer_intent = in->states[in->depth].intent;
  gpdfscene_ImageContext context = {in->doc, in->store, in->colors,
      in->allocator, in->resources, 0, in->most_pixels, in->originals};
  const GPDF_Object * intent = NULL;
  Loaded_Image * loaded = NULL;
  gpdfscene_Image image;
  GPDFSCENE_Result result = GPDFSCENE_OK;
  GPDF_Result read =
      gpdf_doc_dictionary_get(in->doc, dictionary, "Intent", &intent);

  if (in->unpainted) {
    *drawn = true;
    return GPDFSCENE_OK;
  }
  *drawn = false;
  if (read == GPDF_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  if (read == GPDF_OK && gpdf_object_type(intent) == GPDF_OBJECT_NAME) {
    set_intent(in, intent);
  }
  context.intent = in->states[in->depth].intent;
  in->states[in->depth].intent = outer_intent;
  for (loaded = object ? in->images : NULL; loaded; loaded = loaded->next) {
    if (loaded->ref.number == ref.number &&
        loaded->ref.generation == ref.generation &&
        loaded->intent == context.intent &&
        loaded->resources == in->resources) {
      break;
    }
  }
  if (loaded) {
    image = loaded->image;
  }
  else {
    result = gpdfscene_image_load(
        &context, object, dictionary, bytes, length, &image);
  }
  if (result != GPDFSCENE_OK) {
    return result;
  }
  if (object && !loaded) {
    loaded = in->allocator->calloc_fn(in->allocator->ctx, 1, sizeof *loaded);
    if (!loaded) {
      gshscene_resource_release(image.image);
      return GPDFSCENE_ERR_OOM;
    }
    loaded->ref = ref;
    loaded->intent = context.intent;
    loaded->resources = in->resources;
    loaded->image = image;
    loaded->next = in->images;
    in->images = loaded;
  }
  if (image.image) {
    *drawn = true;
    result = draw_image(in, &image);
  }
  if (!object) {
    gshscene_resource_release(image.image);
  }
  return result;
}

static void destroy_images(Interpreter * in) {
  while (in->images) {
    Loaded_Image * loaded = in->images;
    in->images = loaded->next;
    gshscene_resource_release(loaded->image.image);
    in->allocator->free_fn(in->allocator->ctx, loaded);
  }
  gshscene_resource_release(in->square);
  in->square = NULL;
}

static GPDFSCENE_Result do_xobject(
    Interpreter * in, const GPDF_Object * name) {
  const GPDF_Object * dictionary = NULL;
  const GPDF_Object * object = NULL;
  const GPDF_Object * subtype = NULL;
  const GPDF_Object * written = NULL;
  size_t length = 0;
  const char * key = name_of(name, &length);
  GPDF_Ref ref = {0, 0};
  Form * form = NULL;
  GPDFSCENE_Result result = GPDFSCENE_OK;
  GPDF_Result read = gpdf_doc_dictionary_get(
      in->doc, in->resources, "XObject", &dictionary);

  if (read == GPDF_OK && key) {
    written = gpdf_dictionary_find_bytes(dictionary, key, length);
    read = gpdf_doc_get(in->doc, written, &object);
  }
  if (read == GPDF_OK) {
    read = gpdf_doc_dictionary_get(in->doc, object, "Subtype", &subtype);
  }
  if (read == GPDF_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  if (read != GPDF_OK) {
    object = NULL;
  }
  if (gpdf_object_type(object) == GPDF_OBJECT_STREAM) {
    const GPDF_Object * group =
        gpdf_dictionary_find(gpdf_stream_dictionary(object), "OC");
    if (group && gpdf_object_type(group) != GPDF_OBJECT_NULL) {
      bool visible = true;
      result = shown(in, group, &visible);
      if (result != GPDFSCENE_OK || !visible) {
        return result;
      }
    }
    if (is_name(subtype, "Form") &&
        gpdf_object_reference(written, &ref) == GPDF_OK) {
      if (in->form_depth >= MOST_FORMS || in->depth + 1 >= MOST_STATES) {
        note(in, GPDFSCENE_SKIPPED_DAMAGE);
        return GPDFSCENE_OK;
      }
      result = find_form(in, ref, object, NULL, &form);
      if (result != GPDFSCENE_OK) {
        return result;
      }
      if (form && form->open) {
        /* It draws itself. */
        note(in, GPDFSCENE_SKIPPED_DAMAGE);
        return GPDFSCENE_OK;
      }
      if (form) {
        return draw_form(in, form, form->matrix);
      }
    }
  }
  if (gpdf_object_type(object) == GPDF_OBJECT_STREAM &&
      is_name(subtype, "Image") &&
      gpdf_object_reference(written, &ref) == GPDF_OK && !in->hidden) {
    bool drawn = false;
    result = image_at(in, ref, object, object, NULL, 0, &drawn);
    if (result != GPDFSCENE_OK || drawn) {
      return result;
    }
  }
  return left_xobject(in, object);
}

/* One glyph of a Type 3 font: its stream drawn as a form is, at `to_text`
 * from the glyph's own space (9.6.5). */
static GPDFSCENE_Result draw_glyph(Interpreter * in,
    const gpdfscene_Font * font, uint8_t code, Matrix to_text) {
  const double * m = gpdfscene_font_glyph_matrix(font);
  const GPDF_Object * resources = gpdfscene_font_glyph_resources(font);
  const GPDF_Object * stream = NULL;
  GPDF_Ref ref = {0, 0};
  Form * form = NULL;
  GPDFSCENE_Result result =
      gpdfscene_font_glyph_stream(in->doc, font, code, &stream, &ref);

  if (result != GPDFSCENE_OK || !stream) {
    return result;
  }
  if (in->form_depth >= MOST_FORMS || in->depth + 1 >= MOST_STATES) {
    note(in, GPDFSCENE_SKIPPED_DAMAGE);
    return GPDFSCENE_OK;
  }
  /* A font with no resources of its own uses the page's. */
  result = find_form(
      in, ref, stream, resources ? resources : in->resources, &form);
  if (result != GPDFSCENE_OK) {
    return result;
  }
  if (!form || form->open) {
    note(in, GPDFSCENE_SKIPPED_DAMAGE);
    return GPDFSCENE_OK;
  }
  return draw_form(in, form,
      multiply(multiply((Matrix){m[0], m[1], m[2], m[3], m[4], m[5]}, to_text),
          in->text));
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
/* The graphics state a page, and each annotation, starts with. */
static void initial_state(State * state) {
  memset(state, 0, sizeof *state);
  state->ctm = (Matrix){1, 0, 0, 1, 0, 0};
  state->fill.space = gpdfscene_device_space(1);
  state->stroke.space = gpdfscene_device_space(1);
  state->intent = 1;
  state->scale = 1;
  state->fill_alpha = state->stroke_alpha = 1;
  state->width = 1;
  state->miter_limit = 10;
  state->within[0] = state->within[1] = -INFINITY;
  state->within[2] = state->within[3] = INFINITY;
}

/* Clip to the page as shown: the outermost clip of what is drawn. */
static GPDFSCENE_Result clip_page(
    Interpreter * in, double width, double height) {
  Matrix page = in->page;
  GPDFSCENE_Result result;

  in->page = (Matrix){1, 0, 0, 1, 0, 0};
  in->extent[0] = in->extent[1] = 0;
  in->extent[2] = width;
  in->extent[3] = height;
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
  return result;
}

/* Every state's clips are popped with the page's, after an error too. */
static GPDFSCENE_Result unwind(Interpreter * in, GPDFSCENE_Result result) {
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
  return result;
}

/* One annotation's appearance, its box carried to the annotation's rectangle
 * (12.5.5). */
static GPDFSCENE_Result draw_annotation(Interpreter * in,
    const GPDF_Annotation * annotation, int rotate) {
  enum { HIDDEN = 2, NO_ROTATE = 16, NO_VIEW = 32 };
  const GPDF_Object * layer = NULL;
  const GPDF_Object * all = NULL;
  const GPDF_Object * normal = NULL;
  const GPDF_Object * written = NULL;
  const GPDF_Rect * rect = &annotation->rect;
  GPDF_Ref ref = {0, 0};
  Form * form = NULL;
  double box[4];
  double low[2] = {0, 0}, high[2] = {0, 0};
  Matrix place;
  GPDFSCENE_Result result = GPDFSCENE_OK;
  GPDF_Result read;
  int i;

  /* A popup is shown only when a reader opens it. */
  if ((annotation->flags & (HIDDEN | NO_VIEW)) ||
      annotation->type == GPDF_ANNOT_POPUP) {
    return GPDFSCENE_OK;
  }
  read = gpdf_doc_dictionary_get(
      in->doc, annotation->dictionary, "OC", &layer);
  if (read == GPDF_OK && gpdf_object_type(layer) != GPDF_OBJECT_NULL) {
    bool visible = true;
    result = shown(in, layer, &visible);
    if (!visible || result != GPDFSCENE_OK) {
      return result;
    }
  }
  if (read == GPDF_OK) {
    read = gpdf_doc_dictionary_get(
        in->doc, annotation->dictionary, "AP", &all);
  }
  if (read == GPDF_OK) {
    written = gpdf_dictionary_find(all, "N");
    read = gpdf_doc_get(in->doc, written, &normal);
  }
  /* One appearance for each state: `/AS` names the one shown. */
  if (read == GPDF_OK &&
      gpdf_object_type(normal) == GPDF_OBJECT_DICTIONARY) {
    const char * state = annotation->appearance_state;
    written = state ? gpdf_dictionary_find(normal, state) : NULL;
    if (!written) {
      return GPDFSCENE_OK; /* A state with no appearance shows nothing. */
    }
    read = gpdf_doc_get(in->doc, written, &normal);
  }
  if (read == GPDF_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  if (read != GPDF_OK ||
      gpdf_object_type(normal) != GPDF_OBJECT_STREAM ||
      gpdf_object_reference(written, &ref) != GPDF_OK) {
    /* A link with no appearance has nothing to show, and neither has
     * most else in a rectangle of no size. */
    /* A reader draws a note's icon at its own size, whatever its box. */
    if (annotation->type != GPDF_ANNOT_LINK &&
        (annotation->type == GPDF_ANNOT_TEXT ||
            (rect->right > rect->left && rect->top > rect->bottom))) {
      note(in, GPDFSCENE_SKIPPED_ANNOTATION);
    }
    return GPDFSCENE_OK;
  }
  if (!numbers_of(in, normal, "BBox", box, 4, &read)) {
    note(in, GPDFSCENE_SKIPPED_DAMAGE);
    return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
  }
  result = find_form(in, ref, normal, NULL, &form);
  if (result != GPDFSCENE_OK) {
    return result;
  }
  if (form == NULL || form->open) {
    note(in, GPDFSCENE_SKIPPED_ANNOTATION);
    return GPDFSCENE_OK;
  }
  /* The upright box of the form's box under its matrix. */
  for (i = 0; i < 4; i++) {
    const double x = box[i & 1 ? 2 : 0];
    const double y = box[i & 2 ? 3 : 1];
    const double at[2] = {
        x * form->matrix.a + y * form->matrix.c + form->matrix.e,
        x * form->matrix.b + y * form->matrix.d + form->matrix.f};
    int k;
    for (k = 0; k < 2; k++) {
      low[k] = !i || at[k] < low[k] ? at[k] : low[k];
      high[k] = !i || at[k] > high[k] ? at[k] : high[k];
    }
  }
  if (!(high[0] > low[0] && high[1] > low[1] && rect->right > rect->left &&
          rect->top > rect->bottom)) {
    return GPDFSCENE_OK;
  }
  place.a = (rect->right - rect->left) / (high[0] - low[0]);
  place.d = (rect->top - rect->bottom) / (high[1] - low[1]);
  place.b = place.c = 0;
  place.e = rect->left - low[0] * place.a;
  place.f = rect->bottom - low[1] * place.d;
  if ((annotation->flags & NO_ROTATE) && rotate % 360) {
    /* Upright on a turned page, about its upper left corner (12.5.3). */
    const double x = rect->left, y = rect->top;
    const Matrix turn = rotate % 360 == 90 ? (Matrix){0, 1, -1, 0, x + y, y - x}
        : rotate % 360 == 180 ? (Matrix){-1, 0, 0, -1, 2 * x, 2 * y}
                              : (Matrix){0, -1, 1, 0, x - y, x + y};
    place = multiply(place, turn);
  }
  return draw_form(in, form, multiply(form->matrix, place));
}

/* The annotations of a page, over its content. */
static GPDFSCENE_Result draw_annotations(Interpreter * in, size_t page,
    int rotate, double width, double height) {
  size_t count = 0;
  size_t i;
  GPDF_Result read = gpdf_doc_annotation_count(in->doc, page, &count);
  GPDFSCENE_Result result = GPDFSCENE_OK;

  if (read != GPDF_OK) {
    return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
  }
  if (!count) {
    return result;
  }
  initial_state(&in->states[0]);
  in->hidden = 0;
  result = clip_page(in, width, height);
  for (i = 0; i < count && result == GPDFSCENE_OK; i++) {
    GPDF_Annotation annotation;
    read = gpdf_doc_annotation(in->doc, page, i, &annotation);
    if (read == GPDF_ERR_OOM) {
      result = GPDFSCENE_ERR_OOM;
    }
    else if (read != GPDF_OK) {
      note(in, GPDFSCENE_SKIPPED_DAMAGE);
    }
    else {
      result = draw_annotation(in, &annotation, rotate);
    }
  }
  return unwind(in, result);
}

static GPDFSCENE_Result draw(Interpreter * in, GPDF_Content * content,
    double width, double height) {
  GPDFSCENE_Result result = clip_page(in, width, height);
  if (result == GPDFSCENE_OK) {
    result = run(in, content);
  }
  return unwind(in, result);
}

static GPDFSCENE_Result render(GPDF_Doc * doc, size_t page,
    GSHSCENE_Store * store, GSHSCENE_List * list,
    const GPDFSCENE_Render_Options * options, GPDFSCENE_Page_Report * report,
    GPDFSCENE_Text * text, const gpdfscene_Seen * seen) {
  const GPDF_Allocator * allocator = options ? options->allocator : NULL;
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
    in->doc = doc;
    in->allocator = allocator;
    in->find_font = options ? options->find_font : NULL;
    in->find_font_user = options ? options->find_font_user : NULL;
    in->cmap_data = options ? options->cmap_data : NULL;
    in->cmap_data_size = options ? options->cmap_data_size : 0;
    in->font_limits = options ? options->font_limits : NULL;
    in->originals = options ? options->originals : NULL;
    in->most_pixels = options && options->max_image_pixels
        ? options->max_image_pixels
        : GPDFSCENE_MOST_PIXELS;
    in->resources = found.resources;
    in->store = store;
    in->list = list;
    in->page = page_matrix(&found, &width, &height);
    in->clip_rule = -1;
    initial_state(&in->states[0]);
    in->collect = text;
    in->seen = seen;
    in->unpainted = text || seen;
    in->outer = (Matrix){1, 0, 0, 1, 0, 0};
    result = gpdfscene_colors_create(doc, allocator,
        options ? options->cmyk_profile : NULL,
        options ? options->cmyk_profile_size : 0, &in->colors);
    if (result == GPDFSCENE_OK) {
      /* The page's own group states the space the page blends in. */
      const GPDF_Object * group = NULL;
      read = gpdf_doc_dictionary_get(doc, found.dictionary, "Group", &group);
      if (read == GPDF_ERR_OOM) {
        result = GPDFSCENE_ERR_OOM;
      }
      else if (read == GPDF_OK) {
        result = foreign_space(in, group, &in->foreign);
      }
    }
    if (result == GPDFSCENE_OK) {
      result = draw(in, content, width, height);
    }
    if (result == GPDFSCENE_OK && options && options->annotations) {
      result =
          draw_annotations(in, page, found.rotate, width, height);
    }
    if (result == GPDFSCENE_OK) {
      result = left_unplaced(in);
    }
    drop_path(in);
    destroy_members(in);
    destroy_images(in);
    destroy_masks(in);
    destroy_shaded(in);
    destroy_forms(in);
    gpdfscene_colors_destroy(in->colors);
    destroy_fonts(in);
    destroy_marks(in);
  }
  if (report) {
    *report = in->report;
  }
  gpdf_content_destroy(content);
  gpdf_decoded_clear(&data, allocator);
  allocator->free_fn(allocator->ctx, in);
  return result;
}

GPDFSCENE_Result gpdfscene_render_page(GPDF_Doc * doc, size_t page,
    GSHSCENE_Store * store, GSHSCENE_List * list,
    const GPDFSCENE_Render_Options * options,
    GPDFSCENE_Page_Report * report) {
  return render(doc, page, store, list, options, report, NULL, NULL);
}

GPDFSCENE_Result gpdfscene_collect_page(GPDF_Doc * doc, size_t page,
    GSHSCENE_Store * store, GSHSCENE_List * list,
    const GPDFSCENE_Render_Options * options, GPDFSCENE_Text * text) {
  return render(doc, page, store, list, options, NULL, text, NULL);
}

GPDFSCENE_Result gpdfscene_seen_page(GPDF_Doc * doc, size_t page,
    GSHSCENE_Store * store, GSHSCENE_List * list,
    const GPDFSCENE_Render_Options * options, const gpdfscene_Seen * seen) {
  return render(doc, page, store, list, options, NULL, NULL, seen);
}

const char * gpdfscene_feature_string(GPDFSCENE_Feature feature) {
  static const char * const names[GPDFSCENE_FEATURE_COUNT] = {"text",
      "xobject", "inline image", "shading", "color space", "transparency",
      "optional content", "unknown operator", "damage", "approximated CMYK",
      "approximated profile", "substituted font",
      "approximated blend space", "annotation",
      "approximated shading"};
  return (unsigned)feature < GPDFSCENE_FEATURE_COUNT ? names[feature]
                                                     : "unknown";
}

bool gpdfscene_report_complete(const GPDFSCENE_Page_Report * report) {
  int i;
  if (!report) {
    return false;
  }
  for (i = 0; i < GPDFSCENE_FEATURE_COUNT; i++) {
    if (i != GPDFSCENE_APPROXIMATED_CMYK &&
        i != GPDFSCENE_APPROXIMATED_PROFILE &&
        i != GPDFSCENE_SUBSTITUTED_FONT &&
        i != GPDFSCENE_APPROXIMATED_BLEND_SPACE &&
        i != GPDFSCENE_APPROXIMATED_SHADING && report->count[i]) {
      return false;
    }
  }
  return true;
}
