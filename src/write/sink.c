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
 * The writer sink: a walk of a list in paint order, written as page content.
 *
 * The walk keeps a stack of frames.  The first is the page.  A group opens one,
 * which becomes a transparency group XObject when the group is popped; a
 * picture placed by an instance opens one, which becomes a form XObject that a
 * later placement draws again without walking it.
 */

#include "internal.h"
#include <math.h>
#include <stdlib.h>
#include <ghoti.io/shape-scene/image_paint.h>
#include <ghoti.io/shape-scene/mask.h>
#include <ghoti.io/shape-scene/mesh.h>
#include <ghoti.io/shape-scene/pattern.h>

#include <ghoti.io/color/color.h>
#include <ghoti.io/shape-scene/filter.h>
#include <ghoti.io/color/transform.h>
#include <ghoti.io/shape-geometry/arc.h>
#include <ghoti.io/shape-geometry/device.h>
#include <ghoti.io/shape-geometry/stroke_curves.h>
#include <ghoti.io/shape-scene/glyph.h>
#include <ghoti.io/shape-scene/glyph_provider.h>
#include <ghoti.io/shape-scene/list.h>
#include <ghoti.io/shape-scene/paint.h>
#include <ghoti.io/shape-scene/resource.h>
#include <ghoti.io/shape-scene/stroke.h>

#include <ghoti.io/math/math.h>

#include <stdio.h>
#include <string.h>
#include <float.h>

/* Not isfinite: MinGW's narrows a double under -Wfloat-conversion. */
#define gpdfscene_finite(x) (gmath_fabs(x) <= DBL_MAX)

#define NAME "pdf"

/* A form's box: further than any page, and within what a rasterizer's
 * coordinates reach. */
#define FAR 4.0e6
/* And the edge under PDF/A-1, which holds no number beyond this.  A page is at
 * most 14400, and a coordinate past this is refused in the content itself. */
#define FAR_PART_ONE 32767.0
/* A distance in points past which no page reaches. */
#define PAST_ANY_PAGE 20000.0

/* A graphics state parameter dictionary the page uses. */
typedef struct {
  double fill_alpha;
  double stroke_alpha;
  uint32_t composite;
  size_t mask; /* 0 for none, else the number of its form and one. */
  GPDF_Ref ref;
} Gpdfw_State;

/* An XObject of the page: a picture's form with the key it is found by, a
 * group's form, or the image of an image paint. */
typedef struct {
  GPDF_Ref ref;
  uint64_t picture; /* 0 for a group's. */
  int scale;
  const GSHSCENE_Resource * paint; /* An image's; NULL for a form. */
  bool stencil;
  double color[4]; /* An alpha-only image's tint. */
  uint32_t window[4]; /* The samples an image holds. */
} Gpdfw_Form;

typedef struct {
  uint32_t * items;
  size_t count;
  size_t capacity;
} Gpdfw_Set;

/* One shading for each gradient met on the page. */
typedef struct {
  const GSHSCENE_Resource * paint;
  GPDF_Ref ref;
  /* How much of a gradient's line it covers, in lengths of its stops. */
  double from, to;
  const GPDF_Object * soft; /* The soft mask of stops that show through. */
} Gpdfw_Shading;

typedef struct {
  Gpdfw_Buffer content;
  Gpdfw_Set states;
  Gpdfw_Set forms;
  Gpdfw_Set fonts;
  Gpdfw_Set shadings;
  Gpdfw_Set patterns;
  size_t level;       /* The chain length of the item that opened it. */
  size_t base;        /* Chain levels already applied by placing the frame. */
  int is_form;        /* A picture's; otherwise the page or a group. */
  int unbounded; /* A group where the page's edges are not known. */
  double box[4]; /* A form's, left, top, width and height; 0 wide for none. */
  uint64_t picture;   /* A picture's key. */
  int scale;
  double scaling;     /* Target units per unit of the frame's content. */
  GSHGEOM_Map placement; /* A picture's, in its parent. */
  size_t mask; /* A group's soft mask, as a state has it. */
  double opacity;     /* A group's. */
  uint32_t composite;
  int isolated;
  int knockout;
  /* Its marked content, and the sequence open in it: the tag, and the
   * content's length before and after it was opened. */
  Gpdfw_Marks marks;
  int marking;
  uint32_t marked_tag;
  size_t mark_start, mark_body;
  int shared;        /* A picture's form drawn wherever it is placed, */
  uint32_t draw_tag; /* and what its first placement is content of. */
} Gpdfw_Frame;

typedef struct Gpdfw_Sink {
  GPDF_Allocator allocator;
  Gpdfw_Config config;
} Gpdfw_Sink;

typedef struct {
  Gpdfw_Sink * sink;
  GSHSCENE_Job * job;
  Gpdfw_Document own; /* A render to a stream's. */
  Gpdfw_Document * document;
  GSHSCENE_Expansion walk;
  void * walk_memory;
  GSHGEOM_Map * maps;
  GSHGEOM_Map target_map;
  GSHGEOM_Map identity;
  size_t * stop;
  size_t stop_count;
  Gpdfw_Frame * frames;
  size_t frame_count;
  size_t frame_capacity;
  Gpdfw_State * states;
  size_t state_count;
  GPDF_Ref * patterns;
  size_t pattern_count;
  size_t pattern_capacity;
  /* How many pattern tiles the walk is inside, and whether one of them held
   * something that is not written. */
  /* Set where the outline of the unit in hand lacks a glyph, and why. */
  bool lost;
  GSHSCENE_Reason lost_glyph;
  size_t tile_depth;
  bool tile_refused;
  Gpdfw_Shading * shadings;
  size_t shading_count;
  size_t shading_capacity;
  size_t state_capacity;
  Gpdfw_Form * forms;
  size_t form_count;
  size_t form_capacity;
  GSHSCENE_Color foreground;
  const GSHSCENE_Resource * palette;
  int transparency;
  /* The page is a picture, and only its text is written, unseen. */
  bool unseen;
  size_t skip_level;
  size_t skip_depth;
  int skip_instance;
  size_t processed;
} Gpdfw_Run;

static GSHSCENE_Result geometry(GSHGEOM_Result result) {
  switch (result) {
  case GSHGEOM_OK:
    return GSHSCENE_OK;
  case GSHGEOM_ERR_OOM:
    return GSHSCENE_ERR_OOM;
  default:
    return GSHSCENE_ERR_LIMIT;
  }
}

/* Room for one more element of `size` bytes. */
static void * grow(Gpdfw_Run * run, void * items, size_t count,
    size_t * capacity, size_t size) {
  if (count < *capacity) {
    return items;
  }
  size_t wanted = *capacity ? *capacity * 2 : 8;
  void * grown = run->sink->allocator.realloc_fn(
      run->sink->allocator.ctx, items, wanted * size);
  if (grown) {
    *capacity = wanted;
  }
  return grown;
}

static GSHSCENE_Result set_add(Gpdfw_Run * run, Gpdfw_Set * set, uint32_t item) {
  for (size_t i = 0; i < set->count; i++) {
    if (set->items[i] == item) {
      return GSHSCENE_OK;
    }
  }
  uint32_t * grown =
      grow(run, set->items, set->count, &set->capacity, sizeof *grown);
  if (!grown) {
    return GSHSCENE_ERR_OOM;
  }
  set->items = grown;
  set->items[set->count++] = item;
  return GSHSCENE_OK;
}

static Gpdfw_Frame * top(Gpdfw_Run * run) {
  return &run->frames[run->frame_count - 1];
}

static Gpdfw_Buffer * content(Gpdfw_Run * run) {
  return &top(run)->content;
}

static GSHSCENE_Result frame_push(Gpdfw_Run * run, size_t level, size_t base) {
  Gpdfw_Frame * grown = grow(run, run->frames, run->frame_count,
      &run->frame_capacity, sizeof *grown);
  if (!grown) {
    return GSHSCENE_ERR_OOM;
  }
  run->frames = grown;
  Gpdfw_Frame * frame = &run->frames[run->frame_count++];
  memset(frame, 0, sizeof *frame);
  frame->content.allocator = &run->sink->allocator;
  frame->content.limit = run->sink->config.max_content_bytes;
  frame->level = level;
  frame->base = base;
  frame->scaling = 1.0;
  return GSHSCENE_OK;
}

static void frame_free(Gpdfw_Run * run, Gpdfw_Frame * frame) {
  const GPDF_Allocator * a = &run->sink->allocator;
  gpdfw_free(&frame->content);
  if (frame->states.items) {
    a->free_fn(a->ctx, frame->states.items);
  }
  if (frame->forms.items) {
    a->free_fn(a->ctx, frame->forms.items);
  }
  if (frame->patterns.items) {
    a->free_fn(a->ctx, frame->patterns.items);
  }
  if (frame->shadings.items) {
    a->free_fn(a->ctx, frame->shadings.items);
  }
  if (frame->fonts.items) {
    a->free_fn(a->ctx, frame->fonts.items);
  }
  gpdfw_marks_free(a, &frame->marks);
}

static void mark_close(Gpdfw_Run * run);

/* The names /G0, ..., /X0, ... and /F0, ... with their objects: `kind` 0 for
 * a form, 1 a state, 2 a font. */
static GSHSCENE_Result named(Gpdfw_Run * run, const Gpdfw_Set * set, char letter,
    int kind, const GPDF_Object ** out) {
  const GPDF_Allocator * a = &run->sink->allocator;
  Gpdfw_Document * document = run->document;
  const GPDF_Object ** parts =
      a->malloc_fn(a->ctx, (set->count + 1) * 2 * sizeof *parts);
  if (!parts) {
    return GSHSCENE_ERR_OOM;
  }
  const GPDF_Object ** values = parts + set->count + 1;
  GSHSCENE_Result result = GSHSCENE_OK;
  for (size_t i = 0; i < set->count && result == GSHSCENE_OK; i++) {
    char name[16];
    uint32_t index = set->items[i];
    snprintf(name, sizeof name, "%c%u", letter, (unsigned)index);
    result = gpdfw_name(document, name, &parts[i]);
    if (result == GSHSCENE_OK) {
      result = gpdfw_result(gpdf_object_new_reference(document->arena,
          kind == 4       ? run->patterns[index]
              : kind == 3 ? run->shadings[index].ref
              : kind == 2 ? gpdfw_font_ref(document, index)
              : kind == 1 ? run->states[index].ref
                          : run->forms[index].ref,
          &values[i]));
    }
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_dictionary(
        document->arena, parts, values, set->count, out));
  }
  a->free_fn(a->ctx, parts);
  return result;
}

static GSHSCENE_Result resources(
    Gpdfw_Run * run, const Gpdfw_Frame * frame, const GPDF_Object ** out) {
  const GPDF_Object * values[5] = {0};
  static const char * const keys[5] = {
      "ExtGState", "XObject", "Font", "Shading", "Pattern"};
  GSHSCENE_Result result = named(run, &frame->states, 'G', 1, &values[0]);
  if (result == GSHSCENE_OK) {
    result = named(run, &frame->forms, 'X', 0, &values[1]);
  }
  if (result == GSHSCENE_OK) {
    result = named(run, &frame->fonts, 'F', 2, &values[2]);
  }
  if (result == GSHSCENE_OK) {
    result = named(run, &frame->shadings, 'S', 3, &values[3]);
  }
  if (result == GSHSCENE_OK) {
    result = named(run, &frame->patterns, 'P', 4, &values[4]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(run->document, keys, values, 5, out);
  }
  return result;
}

static const char * blend_name(uint32_t composite) {
  switch (composite) {
  case GSHSCENE_COMPOSITE_SRC_OVER:
    return "Normal";
  case GSHSCENE_COMPOSITE_SCREEN:
    return "Screen";
  case GSHSCENE_COMPOSITE_OVERLAY:
    return "Overlay";
  case GSHSCENE_COMPOSITE_DARKEN:
    return "Darken";
  case GSHSCENE_COMPOSITE_LIGHTEN:
    return "Lighten";
  case GSHSCENE_COMPOSITE_COLOR_DODGE:
    return "ColorDodge";
  case GSHSCENE_COMPOSITE_COLOR_BURN:
    return "ColorBurn";
  case GSHSCENE_COMPOSITE_HARD_LIGHT:
    return "HardLight";
  case GSHSCENE_COMPOSITE_SOFT_LIGHT:
    return "SoftLight";
  case GSHSCENE_COMPOSITE_DIFFERENCE:
    return "Difference";
  case GSHSCENE_COMPOSITE_EXCLUSION:
    return "Exclusion";
  case GSHSCENE_COMPOSITE_MULTIPLY:
    return "Multiply";
  case GSHSCENE_COMPOSITE_HUE:
    return "Hue";
  case GSHSCENE_COMPOSITE_SATURATION:
    return "Saturation";
  case GSHSCENE_COMPOSITE_COLOR:
    return "Color";
  case GSHSCENE_COMPOSITE_LUMINOSITY:
    return "Luminosity";
  default:
    return NULL;
  }
}

/* How far a box that is meant to hold everything reaches. */
static double edge(const Gpdfw_Run * run) {
  return gpdfw_part_one(run->document->conformance) ? FAR_PART_ONE : FAR;
}

/* `/Gn gs`, with the state made if the page has none like it. */
static GSHSCENE_Result use_state(
    Gpdfw_Run * run, double fill, double stroke, uint32_t composite,
    size_t mask, const GPDF_Object * soft) {
  size_t index = 0;
  while (index < run->state_count &&
      !(run->states[index].fill_alpha == fill &&
          run->states[index].stroke_alpha == stroke &&
          run->states[index].composite == composite &&
        run->states[index].mask == mask)) {
    index++;
  }
  if (index == run->state_count) {
    Gpdfw_State * grown = grow(run, run->states, run->state_count,
        &run->state_capacity, sizeof *grown);
    if (!grown) {
      return GSHSCENE_ERR_OOM;
    }
    run->states = grown;
    Gpdfw_Document * document = run->document;
    const GPDF_Object * values[5] = {0};
    static const char * const keys[5] = {"Type", "ca", "CA", "BM", "SMask"};
    values[4] = soft;
    GSHSCENE_Result result = gpdfw_name(document, "ExtGState", &values[0]);
    if (result == GSHSCENE_OK) {
      result = gpdfw_result(
          gpdf_object_new_real(document->arena, fill, &values[1]));
    }
    if (result == GSHSCENE_OK) {
      result = gpdfw_result(
          gpdf_object_new_real(document->arena, stroke, &values[2]));
    }
    if (result == GSHSCENE_OK) {
      result = gpdfw_name(document, blend_name(composite), &values[3]);
    }
    const GPDF_Object * dictionary = NULL;
    if (result == GSHSCENE_OK) {
      result = gpdfw_dictionary(
          document, keys, values, soft ? 5 : 4, &dictionary);
    }
    if (result == GSHSCENE_OK) {
      result = gpdfw_result(
          gpdf_doc_add(document->doc, dictionary, &run->states[index].ref));
    }
    if (result != GSHSCENE_OK) {
      return result;
    }
    run->states[index].fill_alpha = fill;
    run->states[index].stroke_alpha = stroke;
    run->states[index].composite = composite;
    run->states[index].mask = mask;
    run->state_count++;
  }
  run->transparency = 1;
  char text[24];
  snprintf(text, sizeof text, "/G%u gs\n", (unsigned)index);
  gpdfw_text(content(run), text);
  return set_add(run, &top(run)->states, (uint32_t)index);
}

/* ---- Marked content ------------------------------------------------------ */

/* End the sequence open in the frame on top, or take it back if nothing was
 * drawn in it. */
static void mark_close(Gpdfw_Run * run) {
  Gpdfw_Frame * frame = top(run);
  if (!frame->marking) {
    return;
  }
  if (frame->content.length == frame->mark_body) {
    frame->content.length = frame->mark_start;
    if (frame->marked_tag) {
      frame->marks.count--;
    }
  }
  else {
    gpdfw_text(&frame->content, "EMC\n");
  }
  frame->marking = 0;
}

/* Have what is drawn next in the frame on top be content of `tag`'s element,
 * or an artifact's for 0.  A mask, a tile, and a form drawn in several places
 * hold no marks of their own: what draws them does. */
static GSHSCENE_Result mark_open(Gpdfw_Run * run, uint32_t tag) {
  const size_t count = gpdfw_structure_count(run->document);
  if (!count || run->tile_depth) {
    return GSHSCENE_OK;
  }
  for (size_t i = 0; i < run->frame_count; i++) {
    if (run->frames[i].shared) {
      return GSHSCENE_OK;
    }
  }
  if (tag > count) {
    return GSHSCENE_ERR_INVALID;
  }
  Gpdfw_Frame * frame = top(run);
  if (frame->marking && frame->marked_tag == tag) {
    return GSHSCENE_OK;
  }
  mark_close(run);
  frame->mark_start = frame->content.length;
  if (tag) {
    char number[32];
    snprintf(number, sizeof number, " <</MCID %zu>> BDC\n",
        frame->marks.count);
    GSHSCENE_Result result = gpdfw_marks_add(&run->sink->allocator,
        run->document, &frame->marks, tag - 1);
    if (result != GSHSCENE_OK) {
      return result;
    }
    gpdfw_text(&frame->content, "/");
    gpdfw_text(
        &frame->content, gpdfw_structure_type(run->document, tag - 1));
    gpdfw_text(&frame->content, number);
  }
  else {
    gpdfw_text(&frame->content, "/Artifact BMC\n");
  }
  frame->mark_body = frame->content.length;
  frame->marked_tag = tag;
  frame->marking = 1;
  return GSHSCENE_OK;
}

/* What `item` is content of: its own tag, or else that of the nearest instance
 * it is drawn through. */
static uint32_t tag_of(
    const Gpdfw_Run * run, const GSHSCENE_Item * item, size_t count) {
  uint32_t tag = item->tag;
  for (size_t i = count - 1; !tag && i > 0; i--) {
    const GSHSCENE_Item * instance = NULL;
    if (gshscene_list_item(run->walk.lists[i - 1], run->walk.chain[i - 1],
            &instance) == GSHSCENE_OK) {
      tag = instance->tag;
    }
  }
  return tag;
}

/* `/Xn Do` in the frame on top. */
static GSHSCENE_Result draw_form(Gpdfw_Run * run, size_t index) {
  char text[24];
  snprintf(text, sizeof text, "/X%u Do\n", (unsigned)index);
  gpdfw_text(content(run), text);
  return set_add(run, &top(run)->forms, (uint32_t)index);
}

/* Make the frame on top a form XObject, take it off, and give its number. */
static GSHSCENE_Result frame_to_form(Gpdfw_Run * run, size_t * out_index) {
  Gpdfw_Frame * frame = top(run);
  Gpdfw_Document * document = run->document;
  if (frame->content.failed != GSHSCENE_OK) {
    return frame->content.failed;
  }
  Gpdfw_Form * grown = grow(run, run->forms, run->form_count,
      &run->form_capacity, sizeof *grown);
  if (!grown) {
    return GSHSCENE_ERR_OOM;
  }
  run->forms = grown;

  /* A group drawn straight on the page is as large as the page; anywhere else
   * it is in a picture's space, where the page is not known. */
  int on_page = !frame->is_form && !frame->unbounded;
  for (size_t i = 0; i < run->frame_count; i++) {
    on_page = on_page && !run->frames[i].is_form;
  }
  const double far = edge(run);
  double width = far;
  double height = far;
  double x = -far;
  double y = -far;
  if (on_page && run->target_map.kind == 0) {
    x = 0;
    y = 0;
    width = run->sink->config.width;
    height = run->sink->config.height;
  }
  if (frame->box[2] > 0) {
    x = frame->box[0];
    y = frame->box[1];
    width = frame->box[2];
    height = frame->box[3];
  }

  mark_close(run);
  const GPDF_Object * values[6] = {0};
  const char * keys[6] = {
      "Type", "Subtype", "BBox", "Resources", "Group"};
  GSHSCENE_Result result = gpdfw_name(document, "XObject", &values[0]);
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "Form", &values[1]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_box(document, x, y, width, height, &values[2]);
  }
  if (result == GSHSCENE_OK) {
    result = resources(run, frame, &values[3]);
  }
  if (result == GSHSCENE_OK && !frame->is_form) {
    const GPDF_Object * group[4] = {0};
    static const char * const group_keys[4] = {"S", "CS", "I", "K"};
    result = gpdfw_name(document, "Transparency", &group[0]);
    if (result == GSHSCENE_OK) {
      result = gpdfw_name(document, "DeviceRGB", &group[1]);
    }
    if (result == GSHSCENE_OK) {
      result = gpdfw_result(gpdf_object_new_boolean(
          document->arena, frame->isolated != 0, &group[2]));
    }
    if (result == GSHSCENE_OK) {
      result = gpdfw_result(gpdf_object_new_boolean(
          document->arena, frame->knockout != 0, &group[3]));
    }
    if (result == GSHSCENE_OK) {
      result = gpdfw_dictionary(document, group_keys, group, 4, &values[4]);
    }
    run->transparency = 1;
  }
  const GPDF_Object * dictionary = NULL;
  const GPDF_Object * stream = NULL;
  size_t used = frame->is_form ? 4 : 5;
  if (result == GSHSCENE_OK && frame->marks.count) {
    keys[used] = "StructParents";
    result = gpdfw_result(gpdf_object_new_integer(document->arena,
        (int64_t)gpdfw_structure_streams(document), &values[used++]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, keys, values, used, &dictionary);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_stream(document->arena, dictionary,
        frame->content.data, frame->content.length, &stream));
  }
  Gpdfw_Form * form = &run->forms[run->form_count];
  memset(form, 0, sizeof *form);
  if (result == GSHSCENE_OK) {
    result =
        gpdfw_result(gpdf_doc_add(document->doc, stream, &form->ref));
  }
  if (result == GSHSCENE_OK && frame->marks.count) {
    result = gpdfw_structure_take(
        document, &frame->marks, document->page_count, form->ref);
  }
  if (result != GSHSCENE_OK) {
    return result;
  }
  form->picture = frame->picture;
  form->scale = frame->scale;
  *out_index = run->form_count++;
  frame_free(run, frame);
  run->frame_count--;
  return GSHSCENE_OK;
}

/* Finish a picture's frame and draw it where its instance put it. */
static GSHSCENE_Result close_picture(Gpdfw_Run * run) {
  GSHGEOM_Map placement = top(run)->placement;
  const uint32_t tag = top(run)->draw_tag;
  size_t index = 0;
  GSHSCENE_Result result = frame_to_form(run, &index);
  if (result == GSHSCENE_OK) {
    result = mark_open(run, tag);
  }
  if (result != GSHSCENE_OK) {
    return result;
  }
  gpdfw_text(content(run), "q\n");
  gpdfw_matrix(content(run), &placement);
  result = draw_form(run, index);
  gpdfw_text(content(run), "Q\n");
  mark_close(run);
  return result;
}

static GSHSCENE_Result close_group(Gpdfw_Run * run) {
  double opacity = top(run)->opacity;
  uint32_t composite = top(run)->composite;
  size_t mask = top(run)->mask;
  size_t index = 0;
  GSHSCENE_Result result = frame_to_form(run, &index);
  if (result != GSHSCENE_OK) {
    return result;
  }
  gpdfw_text(content(run), "q\n");
  /* The mask's own state was made when the group began. */
  result = use_state(run, opacity, opacity, composite, mask, NULL);
  if (result == GSHSCENE_OK) {
    result = draw_form(run, index);
  }
  gpdfw_text(content(run), "Q\n");
  return result;
}

static void skip_begin(
    Gpdfw_Run * run, const GSHSCENE_Item * item, size_t count) {
  if (item->kind == GSHSCENE_ITEM_CLIP_PUSH ||
      item->kind == GSHSCENE_ITEM_GROUP_PUSH ||
      item->kind == GSHSCENE_ITEM_INSTANCE) {
    run->skip_level = count;
    run->skip_depth = 0;
    run->skip_instance = item->kind == GSHSCENE_ITEM_INSTANCE;
  }
}

static int skip_step(
    Gpdfw_Run * run, const GSHSCENE_Item * item, size_t count) {
  if (!run->skip_level) {
    return 0;
  }
  if (count > run->skip_level) {
    return 1;
  }
  if (run->skip_instance || count < run->skip_level) {
    run->skip_level = 0;
    return 0;
  }
  if (item->kind == GSHSCENE_ITEM_CLIP_PUSH ||
      item->kind == GSHSCENE_ITEM_GROUP_PUSH) {
    run->skip_depth++;
  } else if (item->kind == GSHSCENE_ITEM_CLIP_POP ||
      item->kind == GSHSCENE_ITEM_GROUP_POP) {
    if (run->skip_depth == 0) {
      run->skip_level = 0;
    } else {
      run->skip_depth--;
    }
  }
  return 1;
}

static GSHSCENE_Result fall_back(Gpdfw_Run * run, const GSHSCENE_Item * item,
    const size_t * chain, size_t count, GSHSCENE_Reason reason, bool * drawn);

static GSHSCENE_Result refuse_here(Gpdfw_Run * run, const GSHSCENE_Item * item,
    const size_t * chain, size_t count, GSHSCENE_Reason reason) {
  bool drawn = false;
  GSHSCENE_Result fell =
      fall_back(run, item, chain, count, reason, &drawn);
  if (fell != GSHSCENE_OK || drawn) {
    return fell;
  }
  if (run->tile_depth) {
    /* The paint that draws the tile is what is refused. */
    run->tile_refused = true;
    skip_begin(run, item, count);
    return GSHSCENE_OK;
  }
  GSHSCENE_Result r = gshscene_job_report(
      run->job, GSHSCENE_ENTRY_REFUSED, reason, chain, count);
  if (r != GSHSCENE_OK) {
    return r;
  }
  if (gshscene_job_request(run->job)->flags & GSHSCENE_RENDER_STRICT) {
    memcpy(run->stop, chain, count * sizeof *chain);
    run->stop_count = count;
    return GSHSCENE_ERR_REFUSED;
  }
  skip_begin(run, item, count);
  return GSHSCENE_OK;
}

/* The maps of the instances above a unit. */
static GSHSCENE_Result instance_maps(Gpdfw_Run * run, size_t count) {
  for (size_t i = 0; i + 1 < count; i++) {
    const GSHSCENE_Item * instance = NULL;
    GSHSCENE_Result result = gshscene_list_item(
        run->walk.lists[i], run->walk.chain[i], &instance);
    if (result != GSHSCENE_OK) {
      return result;
    }
    run->maps[i] = instance->map;
  }
  return GSHSCENE_OK;
}

/* From a unit's local space to the content it is written into. */
static GSHSCENE_Result unit_map(Gpdfw_Run * run, const GSHSCENE_Item * item,
    size_t count, GSHGEOM_Map * out) {
  size_t base = 0;
  for (size_t i = run->frame_count; i > 0; i--) {
    if (run->frames[i - 1].is_form) {
      base = run->frames[i - 1].base;
      break;
    }
  }
  run->maps[count - 1] = item->map;
  return geometry(gshgeom_map_compose_chain(run->maps + base, count - base,
      base == 0 ? &run->target_map : &run->identity, out));
}

/* The largest a map can stretch a length, or a bound above it. */
static double stretch(const GSHGEOM_Map * map) {
  double sum = 0.0;
  for (int i = 0; i < 2; i++) {
    for (int j = 0; j < 2; j++) {
      sum += map->m[i][j] < 0 ? -map->m[i][j] : map->m[i][j];
    }
  }
  return sum;
}

/* The tolerance in the space a map starts from, for content in this frame. */
static double local_tolerance(Gpdfw_Run * run, const GSHGEOM_Map * map) {
  double scale = stretch(map) * top(run)->scaling;
  double tolerance = run->sink->config.tolerance;
  return scale > 0.0 && tolerance / scale > 0.0 ? tolerance / scale : tolerance;
}

/* A path of the list, lowered and written through `map`, or as it is when
 * `apply` is 0. */
static GSHSCENE_Result write_path(Gpdfw_Run * run, const GSHGEOM_Path * path,
    const GSHGEOM_Map * map, int apply, GSHGEOM_Path ** keep) {
  GSHGEOM_Path * lowered = NULL;
  GSHSCENE_Result result = gpdfw_lower(&run->sink->allocator, path,
      local_tolerance(run, map), &lowered);
  if (result != GSHSCENE_OK) {
    return result;
  }
  if (keep) {
    *keep = lowered;
    return GSHSCENE_OK;
  }
  gpdfw_path(content(run), lowered, apply ? map : NULL);
  gshgeom_path_destroy(lowered);
  return GSHSCENE_OK;
}

/* A resource's outline: its path, or a glyph run's placed outlines.  `owned`
 * is what to destroy. */
static GSHSCENE_Result outline_of(Gpdfw_Run * run,
    const GSHSCENE_Resource * resource, const GSHGEOM_Path ** out,
    GSHGEOM_Path ** owned) {
  *owned = NULL;
  *out = gshscene_resource_path(resource);
  if (*out) {
    return GSHSCENE_OK;
  }
  GSHSCENE_Glyph_Run glyphs;
  if (gshscene_resource_kind(resource) != GSHSCENE_RESOURCE_GLYPH_RUN ||
      gshscene_resource_glyph_run(resource, &glyphs) != GSHSCENE_OK) {
    return GSHSCENE_ERR_REFUSED;
  }
  GSHSCENE_Glyph_Note * notes = run->sink->allocator.calloc_fn(
      run->sink->allocator.ctx, glyphs.glyph_count ? glyphs.glyph_count : 1,
      sizeof *notes);
  if (!notes) {
    return GSHSCENE_ERR_OOM;
  }
  GSHSCENE_Result result = gshscene_glyph_run_centerline(
      resource, &run->sink->allocator, NULL, owned, notes);
  /* A glyph with no outline to read is left out and reported, and the rest
   * of the run drawn, as the rasterizer draws it. */
  for (size_t i = 0; result == GSHSCENE_OK && i < glyphs.glyph_count; i++) {
    if (notes[i].entry_class == GSHSCENE_ENTRY_REFUSED) {
      run->lost_glyph = (GSHSCENE_Reason)notes[i].reason;
      run->lost = true;
    }
  }
  /* A run from a face that is not bound cannot be read. */
  if (result == GSHSCENE_ERR_INVALID) {
    result = GSHSCENE_ERR_REFUSED;
  }
  if (result == GSHSCENE_OK && !*owned) {
    result = GSHSCENE_ERR_REFUSED;
  }
  run->sink->allocator.free_fn(run->sink->allocator.ctx, notes);
  *out = *owned;
  return result;
}

static double channel(double value) {
  return value < 0.0 ? 0.0 : value > 1.0 ? 1.0 : value;
}

GSHSCENE_Result gpdfw_to_srgb(const GPDF_Allocator * allocator,
    const GSHSCENE_Color_Space * space, GCOL_Transform ** out) {
  GCOL_Color_Info from;
  GCOL_Color_Info to;
  memset(&from, 0, sizeof from);
  memset(&to, 0, sizeof to);
  if (!gcol_color_info_set_gamut(&from, space->primaries) ||
      !gcol_color_info_set_gamut(&to, GCOL_PRIMARIES_SRGB)) {
    return GSHSCENE_ERR_REFUSED;
  }
  from.transfer = space->transfer;
  from.gamma_value = space->gamma;
  to.transfer = GCOL_TRANSFER_SRGB;
  const GCOL_Result made = gcol_transform_create(
      allocator, &from, &to, GCOL_INTENT_RELATIVE_COLORIMETRIC, 0, out);
  return made == GCOL_OK       ? GSHSCENE_OK
      : made == GCOL_ERR_OOM ? GSHSCENE_ERR_OOM
                             : GSHSCENE_ERR_REFUSED;
}

/* A paint's color as sRGB, which is what DeviceRGB is taken to be. */
static GSHSCENE_Result paint_rgba(
    Gpdfw_Run * run, const GSHSCENE_Paint * paint, double rgba[4]) {
  GSHSCENE_Color color;
  GSHSCENE_Result result = gshscene_paint_resolve(
      paint, &run->foreground, run->palette, &color);
  if (result != GSHSCENE_OK) {
    return result;
  }
  memcpy(rgba, color.rgba, sizeof color.rgba);
  if (!gshscene_color_space_is_target(&color.space) &&
      !(color.space.primaries == GCOL_PRIMARIES_SRGB &&
          color.space.transfer == GCOL_TRANSFER_SRGB)) {
    GCOL_Transform * transform = NULL;
    result = gpdfw_to_srgb(&run->sink->allocator, &color.space, &transform);
    if (result != GSHSCENE_OK) {
      return result;
    }
    GCOL_Sample_Layout layout;
    memset(&layout, 0, sizeof layout);
    layout.type = GCOL_SAMPLE_FLOAT64;
    layout.channel_count = 3;
    double converted[3];
    const GCOL_Result made = gcol_transform_apply(
        transform, &layout, color.rgba, &layout, converted, 1);
    gcol_transform_free(transform);
    if (made != GCOL_OK) {
      return GSHSCENE_ERR_REFUSED;
    }
    memcpy(rgba, converted, sizeof converted);
  }
  for (int i = 0; i < 4; i++) {
    rgba[i] = channel(rgba[i]);
  }
  return GSHSCENE_OK;
}

static void write_color(
    Gpdfw_Run * run, const double rgba[4], const char * operator_name) {
  for (int i = 0; i < 3; i++) {
    gpdfw_number(content(run), rgba[i], 6);
  }
  gpdfw_text(content(run), operator_name);
}

static int solid(const GSHSCENE_Paint * paint) {
  return paint->kind == GSHSCENE_PAINT_SOLID ||
      paint->kind == GSHSCENE_PAINT_FOREGROUND ||
      paint->kind == GSHSCENE_PAINT_PALETTE;
}

static GSHSCENE_Reason paint_reason(const GSHSCENE_Paint * paint) {
  switch (paint->kind) {
  case GSHSCENE_PAINT_GRADIENT:
    return GSHSCENE_REASON_GRADIENT;
  case GSHSCENE_PAINT_IMAGE:
    return GSHSCENE_REASON_IMAGE;
  case GSHSCENE_PAINT_PATTERN:
    return GSHSCENE_REASON_PATTERN;
  case GSHSCENE_PAINT_HATCH:
    return GSHSCENE_REASON_HATCH;
  case GSHSCENE_PAINT_MESH:
    return GSHSCENE_REASON_MESH;
  default:
    return GSHSCENE_REASON_PALETTE_ENTRY;
  }
}

/* ---- Gradients, as axial and radial shadings ----------------------------- */

/* A paint that is drawn through the outline as a clip: a gradient made a
 * shading, or an image paint made an image.  `map` takes the space the
 * shading's `/Coords` or the image's texels are in to the item's. */
typedef struct {
  uint32_t index;
  GSHGEOM_Map map;
  bool image;
  bool pattern; /* A color of its own: `map` is not used. */
  GSHGEOM_Map square;     /* An image's unit square, to its texels. */
  bool stencil;           /* An image that takes `color`. */
  double color[4];
  const GPDF_Object * soft; /* A gradient's alpha as a soft mask, or NULL. */
} Shade;

/* The number a gradient's soft mask keys a state by: none that a group's can
 * have, those counting up from 1. */
static size_t soft_key(const Shade * shade) {
  return SIZE_MAX - shade->index;
}

static GSHSCENE_Result real_array(Gpdfw_Document * document,
    const double * values, size_t count, const GPDF_Object ** out) {
  const GPDF_Object * items[8];
  GSHSCENE_Result result = GSHSCENE_OK;
  for (size_t i = 0; result == GSHSCENE_OK && i < count; i++) {
    result = gpdfw_result(
        gpdf_object_new_real(document->arena, values[i], &items[i]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_array(document->arena, items, count, out));
  }
  return result;
}

/* The straight run from one color to another over [0, 1]. */
static GSHSCENE_Result ramp(Gpdfw_Document * document, const double * from,
    const double * to, size_t channels, const GPDF_Object ** out) {
  static const char * const keys[5] = {
      "FunctionType", "Domain", "N", "C0", "C1"};
  static const double unit[2] = {0, 1};
  const GPDF_Object * values[5] = {0};
  GSHSCENE_Result result =
      gpdfw_result(gpdf_object_new_integer(document->arena, 2, &values[0]));
  if (result == GSHSCENE_OK) {
    result = real_array(document, unit, 2, &values[1]);
  }
  if (result == GSHSCENE_OK) {
    result =
        gpdfw_result(gpdf_object_new_integer(document->arena, 1, &values[2]));
  }
  if (result == GSHSCENE_OK) {
    result = real_array(document, from, channels, &values[3]);
  }
  if (result == GSHSCENE_OK) {
    result = real_array(document, to, channels, &values[4]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, keys, values, 5, out);
  }
  return result;
}

/* The most functions one shading's color line is made of, which is what this
 * library's reader takes. */
#define MOST_FUNCTIONS 256

/* How many functions color_line() makes of `count` colors. */
static size_t functions_of(size_t count) {
  return count > 2 ? count : 1;
}

/* The function of a color line whose offsets are `at`, from 0 to 1, with
 * `channels` to a color: one ramp, or several stitched. */
static GSHSCENE_Result color_line(Gpdfw_Run * run, const double * at,
    const double * colors, size_t channels, size_t count,
    const GPDF_Object ** out) {
  Gpdfw_Document * document = run->document;
  const GPDF_Allocator * a = &run->sink->allocator;
  if (count == 2) {
    return ramp(document, colors, colors + channels, channels, out);
  }
  const size_t parts = count - 1;
  const GPDF_Object ** functions =
      a->malloc_fn(a->ctx, 4 * parts * sizeof *functions);
  if (!functions) {
    return GSHSCENE_ERR_OOM;
  }
  const GPDF_Object ** bounds = functions + parts;
  const GPDF_Object ** encode = functions + 2 * parts;
  GSHSCENE_Result result = GSHSCENE_OK;
  double last = 0;
  for (size_t i = 0; result == GSHSCENE_OK && i < parts; i++) {
    result = ramp(document, colors + channels * i,
        colors + channels * (i + 1), channels, &functions[i]);
    if (result == GSHSCENE_OK) {
      result = gpdfw_result(
          gpdf_object_new_integer(document->arena, 0, &encode[2 * i]));
    }
    if (result == GSHSCENE_OK) {
      result = gpdfw_result(
          gpdf_object_new_integer(document->arena, 1, &encode[2 * i + 1]));
    }
    if (result == GSHSCENE_OK && i + 1 < parts) {
      /* Bounds only rise, so a step is made as narrow as is written. */
      last = at[i + 1] > last + 1e-6 ? at[i + 1] : last + 1e-6;
      result = gpdfw_result(
          gpdf_object_new_real(document->arena, last, &bounds[i]));
    }
  }
  static const char * const keys[5] = {
      "FunctionType", "Domain", "Functions", "Bounds", "Encode"};
  static const double unit[2] = {0, 1};
  const GPDF_Object * values[5] = {0};
  if (result == GSHSCENE_OK) {
    result =
        gpdfw_result(gpdf_object_new_integer(document->arena, 3, &values[0]));
  }
  if (result == GSHSCENE_OK) {
    result = real_array(document, unit, 2, &values[1]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_array(document->arena, functions, parts, &values[2]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_array(document->arena, bounds, parts - 1, &values[3]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_array(
        document->arena, encode, 2 * parts, &values[4]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, keys, values, 5, out);
  }
  a->free_fn(a->ctx, functions);
  return result;
}

/* Add a shading made for a paint, and name it in this content. */
static GSHSCENE_Result keep_shading(Gpdfw_Run * run,
    const GSHSCENE_Resource * paint, const GPDF_Object * object, Shade * out) {
  Gpdfw_Shading * grown = grow(run, run->shadings, run->shading_count,
      &run->shading_capacity, sizeof *grown);
  if (!grown) {
    return GSHSCENE_ERR_OOM;
  }
  run->shadings = grown;
  GSHSCENE_Result result = gpdfw_result(gpdf_doc_add(run->document->doc,
      object, &run->shadings[run->shading_count].ref));
  if (result != GSHSCENE_OK) {
    return result;
  }
  run->shadings[run->shading_count].paint = paint;
  run->shadings[run->shading_count].from = 0;
  run->shadings[run->shading_count].to = 0;
  run->shadings[run->shading_count].soft = NULL;
  out->index = (uint32_t)run->shading_count++;
  return set_add(run, &top(run)->shadings, out->index);
}

/* Whether a shading was made for the paint already, and name it if so. */
static bool shading_kept(Gpdfw_Run * run, const GSHSCENE_Resource * paint,
    Shade * out, GSHSCENE_Result * result) {
  for (size_t i = 0; i < run->shading_count; i++) {
    if (run->shadings[i].paint == paint) {
      out->index = (uint32_t)i;
      out->soft = run->shadings[i].soft;
      *result = set_add(run, &top(run)->shadings, out->index);
      return true;
    }
  }
  return false;
}

static bool repeats(uint32_t extend) {
  return extend == GSHSCENE_EXTEND_REPEAT || extend == GSHSCENE_EXTEND_REFLECT;
}

static bool in_srgb(const GSHSCENE_Color_Space * space) {
  return gshscene_color_space_is_target(space) ||
      (space->primaries == GCOL_PRIMARIES_SRGB &&
          space->transfer == GCOL_TRANSFER_SRGB);
}

/* A number of `bytes` bytes, high byte first. */
static unsigned char * put(unsigned char * at, uint64_t value, int bytes) {
  for (int i = bytes - 1; i >= 0; i--) {
    *at++ = (unsigned char)(value >> (8 * i));
  }
  return at;
}

static GSHSCENE_Result shading_mask(
    Gpdfw_Run * run, const GPDF_Object * shading, const GPDF_Object ** out);

/* A mesh shading of the elements in `data`, each corner with `channels`
 * numbers, or with a `line` one parameter into `function`. */
static GSHSCENE_Result mesh_stream(Gpdfw_Run * run, uint32_t kind,
    const unsigned char * data, size_t length, const double * low,
    const double * high, size_t channels, const char * space, bool line,
    const GPDF_Object * function, const GPDF_Object ** out) {
  Gpdfw_Document * document = run->document;
  static const char * const keys[7] = {"ShadingType", "ColorSpace",
      "BitsPerCoordinate", "BitsPerComponent", "BitsPerFlag", "Decode",
      "Function"};
  const GPDF_Object * values[7] = {0};
  values[6] = function;
  const int numbers[5] = {kind == GSHSCENE_MESH_TRIANGLES ? 4
          : kind == GSHSCENE_MESH_COONS ? 6
                                        : 7,
      0, 32, 16, 8};
  GSHSCENE_Result result = GSHSCENE_OK;
  for (int i = 0; result == GSHSCENE_OK && i < 5; i++) {
    if (i != 1) {
      result = gpdfw_result(
          gpdf_object_new_integer(document->arena, numbers[i], &values[i]));
    }
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, space, &values[1]);
  }
  if (result == GSHSCENE_OK) {
    const double decode[10] = {
        low[0], high[0], low[1], high[1], 0, 1, 0, 1, 0, 1};
    const GPDF_Object * items[10];
    const size_t count = 4 + 2 * channels;
    for (size_t i = 0; result == GSHSCENE_OK && i < count; i++) {
      result = gpdfw_result(
          gpdf_object_new_real(document->arena, decode[i], &items[i]));
    }
    if (result == GSHSCENE_OK) {
      result = gpdfw_result(
          gpdf_object_new_array(document->arena, items, count, &values[5]));
    }
  }
  const GPDF_Object * dictionary = NULL;
  if (result == GSHSCENE_OK) {
    result =
        gpdfw_dictionary(document, keys, values, line ? 7 : 6, &dictionary);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_stream(
        document->arena, dictionary, data, length, out));
  }
  return result;
}

static GSHSCENE_Result mesh_premultiplied(Gpdfw_Run * run,
    const GSHSCENE_Resource * resource, const GSHSCENE_Mesh * mesh,
    const double * given, Shade * out);

/* Whether colors weighted by their alphas blend otherwise than as they are:
 * where alphas differ along the color line, or within one element. */
static bool weighs(const GSHSCENE_Mesh * mesh, const double * given) {
  const size_t corners = gshscene_mesh_corners(mesh->kind);
  for (size_t i = 1; i < mesh->stop_count; i++) {
    if (mesh->stops[i].color.rgba[3] != mesh->stops[0].color.rgba[3]) {
      return true;
    }
  }
  for (size_t i = 0; !mesh->stop_count && i < mesh->element_count * corners;
      i++) {
    const size_t first = i - i % corners;
    if (given ? given[4 * i + 3] != given[4 * first + 3]
              : mesh->colors[i].rgba[3] != mesh->colors[first].rgba[3]) {
      return true;
    }
  }
  return false;
}

/* A mesh as a type 4, 6 or 7 shading, kept for `resource`.  Its corner colors
 * are `given`, four numbers each, or where that is NULL the mesh's own. */
static GSHSCENE_Result mesh_write(Gpdfw_Run * run,
    const GSHSCENE_Resource * resource, const GSHSCENE_Mesh * mesh,
    const double * given, Shade * out) {
  /* A shading blends colors as they are, not weighted by their alphas. */
  if (mesh->premultiplied && weighs(mesh, given)) {
    return mesh_premultiplied(run, resource, mesh, given, out);
  }
  GSHSCENE_Result result = GSHSCENE_OK;
  const GPDF_Allocator * a = &run->sink->allocator;
  const size_t points = gshscene_mesh_points(mesh->kind);
  const size_t corners = gshscene_mesh_corners(mesh->kind);
  const bool line = mesh->stop_count != 0;
  if (line && functions_of(mesh->stop_count + 2) > MOST_FUNCTIONS) {
    return GSHSCENE_ERR_REFUSED;
  }
  const size_t channels = line ? 1 : 3;
  double low[2] = {mesh->points[0], mesh->points[1]};
  double high[2] = {mesh->points[0], mesh->points[1]};
  for (size_t i = 0; i < 2 * points * mesh->element_count; i++) {
    const int axis_of = (int)(i & 1);
    const double v = mesh->points[i];
    low[axis_of] = v < low[axis_of] ? v : low[axis_of];
    high[axis_of] = v > high[axis_of] ? v : high[axis_of];
  }
  for (int i = 0; i < 2; i++) {
    high[i] = high[i] > low[i] ? high[i] : low[i] + 1;
  }

  /* A triangle's three vertices each begin with a flag; a patch with one. */
  const bool triangles = mesh->kind == GSHSCENE_MESH_TRIANGLES;
  const size_t element = triangles
      ? corners * (1 + 8 + 2 * channels)
      : 1 + 8 * points + 2 * channels * corners;
  /* The colors' stream, and behind it the alphas', which is no longer. */
  unsigned char * data =
      a->calloc_fn(a->ctx, mesh->element_count, 2 * element);
  if (!data) {
    return GSHSCENE_ERR_OOM;
  }
  unsigned char * at = data;
  unsigned char * const masked = data + element * mesh->element_count;
  unsigned char * mat = masked;
  double lowest = 1.0;
  for (size_t e = 0; result == GSHSCENE_OK && e < mesh->element_count; e++) {
    uint32_t shade[4][3];
    uint32_t alpha[4] = {0};
    for (size_t c = 0; result == GSHSCENE_OK && c < corners; c++) {
      if (line) {
        const double t = mesh->params[e * corners + c];
        if (!(t >= 0 && t <= 1)) {
          result = GSHSCENE_ERR_REFUSED;
          break;
        }
        shade[c][0] = (uint32_t)(t * 65535 + 0.5);
      }
      else {
        double rgba[4];
        if (given) {
          memcpy(rgba, &given[4 * (e * corners + c)], sizeof rgba);
        }
        else {
          result = paint_rgba(run, &mesh->colors[e * corners + c], rgba);
        }
        if (result == GSHSCENE_OK) {
          lowest = rgba[3] < lowest ? rgba[3] : lowest;
          alpha[c] = (uint32_t)(rgba[3] * 65535 + 0.5);
        }
        for (int k = 0; result == GSHSCENE_OK && k < 3; k++) {
          shade[c][k] = (uint32_t)(rgba[k] * 65535 + 0.5);
        }
      }
    }
    if (result != GSHSCENE_OK) {
      break;
    }
    for (size_t i = 0; i < points; i++) {
      const unsigned char * const from = at;
      if (triangles || i == 0) {
        *at++ = 0;
      }
      for (int k = 0; k < 2; k++) {
        const double v = mesh->points[2 * (e * points + i) + (size_t)k];
        at = put(at,
            (uint64_t)((v - low[k]) / (high[k] - low[k]) * 4294967295.0 + 0.5),
            4);
      }
      if (!line) {
        memcpy(mat, from, (size_t)(at - from));
        mat += at - from;
        if (triangles) {
          mat = put(mat, alpha[i], 2);
        }
      }
      if (triangles) {
        for (size_t k = 0; k < channels; k++) {
          at = put(at, shade[i][k], 2);
        }
      }
    }
    for (size_t c = 0; !triangles && c < corners; c++) {
      if (!line) {
        mat = put(mat, alpha[c], 2);
      }
      for (size_t k = 0; k < channels; k++) {
        at = put(at, shade[c][k], 2);
      }
    }
  }

  /* The color line, held flat from 0 to its first stop and past its last. */
  double * offsets = NULL;
  const GPDF_Object * function = NULL;
  const GPDF_Object * alpha_function = NULL;
  if (result == GSHSCENE_OK && line) {
    const size_t count = mesh->stop_count + 2;
    offsets = a->malloc_fn(a->ctx, 5 * count * sizeof *offsets);
    if (!offsets) {
      result = GSHSCENE_ERR_OOM;
    }
    double * colors = offsets ? offsets + count : NULL;
    double * alphas = offsets ? colors + 3 * count : NULL;
    for (size_t i = 0; result == GSHSCENE_OK && i < count; i++) {
      const size_t stop = i == 0 ? 0
          : i == count - 1       ? mesh->stop_count - 1
                                 : i - 1;
      double rgba[4];
      result = paint_rgba(run, &mesh->stops[stop].color, rgba);
      const double offset = i == 0 ? 0
          : i == count - 1         ? 1
                                   : mesh->stops[stop].offset;
      if (result == GSHSCENE_OK && !(offset >= 0 && offset <= 1)) {
        result = GSHSCENE_ERR_REFUSED;
      }
      if (result == GSHSCENE_OK) {
        lowest = rgba[3] < lowest ? rgba[3] : lowest;
        offsets[i] = offset;
        alphas[i] = rgba[3];
        memcpy(&colors[3 * i], rgba, 3 * sizeof *rgba);
      }
    }
    if (result == GSHSCENE_OK) {
      result = color_line(run, offsets, colors, 3, count, &function);
    }
    if (result == GSHSCENE_OK && lowest < 1.0) {
      result = color_line(run, offsets, alphas, 1, count, &alpha_function);
    }
  }
  const bool translucent = lowest < 1.0;
  const GPDF_Object * stream = NULL;
  if (result == GSHSCENE_OK) {
    result = mesh_stream(run, mesh->kind, data, (size_t)(at - data), low, high,
        channels, "DeviceRGB", line, function, &stream);
  }
  /* The alphas are the same mesh in gray, set as a soft mask.  With a color
   * line the parameters are the same and only the line differs. */
  const GPDF_Object * soft = NULL;
  if (result == GSHSCENE_OK && translucent) {
    const GPDF_Object * gray = NULL;
    result = line
        ? mesh_stream(run, mesh->kind, data, (size_t)(at - data), low, high, 1,
              "DeviceGray", true, alpha_function, &gray)
        : mesh_stream(run, mesh->kind, masked, (size_t)(mat - masked), low,
              high, 1, "DeviceGray", false, NULL, &gray);
    if (result == GSHSCENE_OK) {
      result = shading_mask(run, gray, &soft);
    }
  }
  a->free_fn(a->ctx, data);
  if (offsets) {
    a->free_fn(a->ctx, offsets);
  }
  if (result != GSHSCENE_OK) {
    return result;
  }
  result = keep_shading(run, resource, stream, out);
  if (result == GSHSCENE_OK) {
    run->shadings[out->index].soft = soft;
    out->soft = soft;
  }
  return result;
}

/* The shading of a mesh paint: its elements, each whole, as a type 4, 6 or 7
 * shading.  ::GSHSCENE_ERR_REFUSED for colors interpolated elsewhere than in
 * sRGB, a color line or a parameter outside [0, 1], too many elements to cut
 * where their alphas weigh, and a mesh with no element. */
static GSHSCENE_Result mesh_shading_of(
    Gpdfw_Run * run, const GSHSCENE_Paint * paint, Shade * out) {
  GSHSCENE_Mesh mesh;
  if (gshscene_resource_mesh(paint->resource, &mesh) != GSHSCENE_OK ||
      !in_srgb(&mesh.space) || !mesh.element_count) {
    return GSHSCENE_ERR_REFUSED;
  }
  out->map = mesh.map;
  GSHSCENE_Result result = GSHSCENE_OK;
  if (shading_kept(run, paint->resource, out, &result)) {
    return result;
  }
  return mesh_write(run, paint->resource, &mesh, NULL, out);
}

/* A sweep gradient's color line, in straight sRGB. */
typedef struct Sweep_Line {
  const double * offsets;
  const double * rgba; /* Four to a stop. */
  size_t count;
  uint32_t start;
  uint32_t end;
} Sweep_Line;

/* The colors at `ta` and `tb` of the stretch of the line that `middle` is in,
 * over which the color runs evenly.  False where nothing is drawn. */
static bool sweep_stretch(const Sweep_Line * line, double middle, double ta,
    double tb, double * ca, double * cb) {
  const size_t n = line->count;
  const double first = line->offsets[0];
  const double last = line->offsets[n - 1];
  const double period = last - first;
  const bool below = middle < first;
  const bool outside = below || middle > last;
  double sign = 1, add = 0;
  if (n > 1 && !(period > 0) &&
      (repeats(line->start) || repeats(line->end))) {
    return false;
  }
  if (outside) {
    const uint32_t mode = below ? line->start : line->end;
    if (mode == GSHSCENE_EXTEND_NONE) {
      return false;
    }
    if (n > 1 && period > 0 && repeats(mode)) {
      const double k = gmath_floor((middle - first) / period);
      const bool turned = mode == GSHSCENE_EXTEND_REFLECT &&
          k - 2 * gmath_floor(k / 2) != 0;
      sign = turned ? -1 : 1;
      add = turned ? 2 * first + (k + 1) * period : -k * period;
    }
    else {
      /* The end's color: at the first offset, that of the last stop there. */
      size_t i = below ? 0 : n - 1;
      while (below && i + 1 < n && line->offsets[i + 1] == first &&
          period > 0) {
        i++;
      }
      memcpy(ca, &line->rgba[4 * i], 4 * sizeof *ca);
      memcpy(cb, &line->rgba[4 * i], 4 * sizeof *cb);
      return true;
    }
  }
  const double u = sign * middle + add;
  size_t i = 0;
  while (i + 2 < n && line->offsets[i + 1] <= u) {
    i++;
  }
  const size_t j = n > 1 ? i + 1 : i;
  const double width = line->offsets[j] - line->offsets[i];
  for (int end = 0; end < 2; end++) {
    double part = width > 0
        ? (sign * (end ? tb : ta) + add - line->offsets[i]) / width
        : 0;
    part = part < 0 ? 0 : part > 1 ? 1 : part;
    double * out = end ? cb : ca;
    for (int k = 0; k < 4; k++) {
      out[k] = line->rgba[4 * i + k] +
          part * (line->rgba[4 * j + k] - line->rgba[4 * i + k]);
    }
  }
  return true;
}

static int ascending(const void * a, const void * b) {
  const double x = *(const double *)a, y = *(const double *)b;
  return (x > y) - (x < y);
}

/* How far from `center`, in gradient space, anything within `margin` of the
 * path can be.  False when that cannot be said. */
static bool sweep_radius(const GSHSCENE_Gradient * gradient,
    const GSHGEOM_Path * path, double margin, double * out) {
  const GSHGEOM_Map * map = &gradient->map;
  const double determinant =
      map->m[0][0] * map->m[1][1] - map->m[0][1] * map->m[1][0];
  GSHGEOM_Bounds bounds;
  if (!path || margin < 0 || determinant == 0 ||
      gshgeom_path_bounds(path, &bounds) != GSHGEOM_OK) {
    return false;
  }
  double far = 0;
  for (int corner = 0; corner < 4; corner++) {
    const double px =
        (corner & 1 ? bounds.max.x + margin : bounds.min.x - margin) -
        map->t[0];
    const double py =
        (corner & 2 ? bounds.max.y + margin : bounds.min.y - margin) -
        map->t[1];
    const double x = (map->m[1][1] * px - map->m[0][1] * py) / determinant -
        gradient->center[0];
    const double y = (map->m[0][0] * py - map->m[1][0] * px) / determinant -
        gradient->center[1];
    const double distance = gmath_sqrt(x * x + y * y);
    far = distance > far ? distance : far;
  }
  /* Past the farthest corner, so that the arcs do not fall short of it. */
  *out = far > 0 ? far * 1.05 : 1;
  return gpdfscene_finite(*out);
}

/* The most patches a sweep is written as. */
#define MOST_PATCHES 4096

/* PDF has no sweep.  One is written as Coons patches, a wedge each, no wider
 * than a twelfth of a turn, whose two straight sides carry the color of their
 * angle: across a patch the color runs evenly with the arc. */
static GSHSCENE_Result sweep_shading_of(Gpdfw_Run * run,
    const GSHSCENE_Paint * paint, const GSHSCENE_Gradient * gradient,
    const GSHGEOM_Path * path, double margin, Shade * out) {
  const size_t count = gradient->stop_count;
  double radius = 0;
  if (!count || count > MOST_PATCHES ||
      !sweep_radius(gradient, path, margin, &radius)) {
    return GSHSCENE_ERR_REFUSED;
  }
  out->map = gradient->map;
  for (size_t i = 0; i < run->shading_count; i++) {
    if (run->shadings[i].paint == paint->resource &&
        run->shadings[i].to >= radius) {
      out->index = (uint32_t)i;
      out->soft = run->shadings[i].soft;
      return set_add(run, &top(run)->shadings, out->index);
    }
  }
  const double turn = gradient->angle_unit == GSHGEOM_ANGLE_DEGREES ? 360
      : gradient->angle_unit == GSHGEOM_ANGLE_GRADIANS            ? 400
      : gradient->angle_unit == GSHGEOM_ANGLE_TURNS
      ? 1
      : 6.283185307179586;
  const double a0 = gradient->a0 / turn;
  const double sweep = gradient->a1 / turn - a0;
  const double first = gradient->stops[0].offset;
  const double period = gradient->stops[count - 1].offset - first;
  /* The whole lengths of the line that a turn passes through. */
  double from = 0, to = 0;
  if (period > 0 && sweep != 0 &&
      (repeats(gradient->extend_start) || repeats(gradient->extend_end))) {
    const double t0 = (-a0 / sweep - first) / period;
    const double t1 = ((1 - a0) / sweep - first) / period;
    from = gmath_floor(t0 < t1 ? t0 : t1);
    to = gmath_floor(t0 < t1 ? t1 : t0);
  }
  if (!((to - from + 1) * (double)count <= MOST_PATCHES)) {
    return GSHSCENE_ERR_REFUSED;
  }
  const size_t lengths = (size_t)(to - from) + 1;

  const GPDF_Allocator * a = &run->sink->allocator;
  const size_t cuts_most = 2 * lengths * count + 3;
  /* Each cut begins a patch, and a turn needs twelve more at most. */
  const size_t patches_most = cuts_most + 12;
  double * memory = a->malloc_fn(a->ctx,
      (5 * count + cuts_most + 40 * patches_most) * sizeof *memory);
  if (!memory) {
    return GSHSCENE_ERR_OOM;
  }
  double * offsets = memory;
  double * rgba = offsets + count;
  double * cuts = rgba + 4 * count;
  double * points = cuts + cuts_most;
  double * colors = points + 24 * patches_most;
  GSHSCENE_Result result = GSHSCENE_OK;
  for (size_t i = 0; result == GSHSCENE_OK && i < count; i++) {
    offsets[i] = gradient->stops[i].offset;
    result = paint_rgba(run, &gradient->stops[i].color, &rgba[4 * i]);
  }

  /* The angles, in turns, at which the color stops running evenly. */
  size_t cut_count = 0;
  cuts[cut_count++] = 0;
  cuts[cut_count++] = 1;
  if (sweep == 0) {
    if (a0 > 0 && a0 < 1) {
      cuts[cut_count++] = a0;
    }
  }
  else {
    for (size_t k = 0; k < lengths; k++) {
      for (size_t i = 0; result == GSHSCENE_OK && i < count; i++) {
        const double along = (from + (double)k) * period;
        const double both[2] = {
            offsets[i] + along, first + period - (offsets[i] - first) + along};
        for (int way = 0; way < 2; way++) {
          const double angle = a0 + both[way] * sweep;
          if (angle > 0 && angle < 1) {
            cuts[cut_count++] = angle;
          }
        }
      }
    }
  }
  qsort(cuts, cut_count, sizeof *cuts, ascending);

  const Sweep_Line line = {
      offsets, rgba, count, gradient->extend_start, gradient->extend_end};
  size_t patches = 0;
  for (size_t i = 0; result == GSHSCENE_OK && i + 1 < cut_count; i++) {
    const double begin = cuts[i];
    const double wide = cuts[i + 1] - begin;
    if (!(wide > 1e-12)) {
      continue;
    }
    const size_t parts = (size_t)gmath_ceil(wide * 12);
    for (size_t p = 0; p < parts; p++) {
      const double angle[2] = {begin + wide * (double)p / (double)parts,
          begin + wide * (double)(p + 1) / (double)parts};
      const double middle = (angle[0] + angle[1]) / 2;
      /* With no sweep, all before the angle is below the line and all from
       * it is above.  (The list holds no such gradient with a repeating end,
       * which draws nothing.) */
      const double none =
          middle < a0 ? first - 1 : first + period + 1;
      const double t = sweep == 0 ? none : (middle - a0) / sweep;
      const double ta = sweep == 0 ? none : (angle[0] - a0) / sweep;
      const double tb = sweep == 0 ? none : (angle[1] - a0) / sweep;
      double ca[4], cb[4];
      if (!sweep_stretch(&line, t, ta, tb, ca, cb)) {
        continue;
      }
      double * c = &colors[16 * patches];
      memcpy(&c[0], ca, sizeof ca);
      memcpy(&c[4], ca, sizeof ca);
      memcpy(&c[8], cb, sizeof cb);
      memcpy(&c[12], cb, sizeof cb);
      /* The center, out along the first side, round the arc, and back. */
      const double whole = 6.283185307179586;
      const double arm =
          4.0 / 3.0 * gmath_tan((angle[1] - angle[0]) * whole / 4);
      double end[2][2], along[2][2];
      for (int side = 0; side < 2; side++) {
        const double cosine = gmath_cos(angle[side] * whole);
        const double sine = gmath_sin(angle[side] * whole);
        end[side][0] = radius * cosine;
        end[side][1] = radius * sine;
        along[side][0] = -radius * sine * arm;
        along[side][1] = radius * cosine * arm;
      }
      double * at = &points[24 * patches];
      for (int k = 0; k < 2; k++) {
        const double center = gradient->center[k];
        const double patch[12] = {0, end[0][k] / 3, 2 * end[0][k] / 3,
            end[0][k], end[0][k] + along[0][k], end[1][k] - along[1][k],
            end[1][k], 2 * end[1][k] / 3, end[1][k] / 3, 0, 0, 0};
        for (int v = 0; v < 12; v++) {
          at[2 * v + k] = center + patch[v];
        }
      }
      patches++;
    }
  }
  if (result == GSHSCENE_OK && !patches) {
    result = GSHSCENE_ERR_REFUSED;
  }
  if (result == GSHSCENE_OK) {
    GSHSCENE_Mesh mesh = {0};
    mesh.kind = GSHSCENE_MESH_COONS;
    mesh.element_count = patches;
    mesh.points = points;
    mesh.premultiplied = gradient->premultiplied;
    result = mesh_write(run, paint->resource, &mesh, colors, out);
    if (result == GSHSCENE_OK) {
      run->shadings[out->index].to = radius;
    }
  }
  a->free_fn(a->ctx, memory);
  return result;
}

/* Widen `from` and `to` until the gradient's line covers everything within
 * `margin` of the path, on the ends that repeat.  `first` and `span` are the
 * stops' place on the line, which `from` and `to` are measured in.  False for
 * a gradient this cannot be said of: circles of which neither holds the
 * other, and a map with no inverse. */
static bool reach(const GSHSCENE_Gradient * gradient, const GSHGEOM_Path * path,
    double margin, double first, double span, double * from, double * to) {
  const GSHGEOM_Map * map = &gradient->map;
  const bool radial = gradient->kind == GSHSCENE_GRADIENT_RADIAL;
  const double determinant =
      map->m[0][0] * map->m[1][1] - map->m[0][1] * map->m[1][0];
  GSHGEOM_Bounds bounds;
  if (!path || margin < 0 || determinant == 0 ||
      gshgeom_path_bounds(path, &bounds) != GSHGEOM_OK) {
    return false;
  }
  const double * a = radial ? gradient->c0 : gradient->p0;
  const double * b = radial ? gradient->c1 : gradient->p1;
  const double dx = b[0] - a[0];
  const double dy = b[1] - a[1];
  const double r0 = radial ? gradient->r0 : 0;
  const double dr = radial ? gradient->r1 - gradient->r0 : 0;
  const double square = dx * dx + dy * dy - dr * dr;
  if (radial ? !(square < 0) : !(square > 0)) {
    return false;
  }
  double low = 0, high = 0;
  for (int corner = 0; corner < 4; corner++) {
    const double px =
        (corner & 1 ? bounds.max.x + margin : bounds.min.x - margin) -
        map->t[0];
    const double py =
        (corner & 2 ? bounds.max.y + margin : bounds.min.y - margin) -
        map->t[1];
    const double x =
        (map->m[1][1] * px - map->m[0][1] * py) / determinant - a[0];
    const double y =
        (map->m[0][0] * py - map->m[1][0] * px) / determinant - a[1];
    double w;
    if (radial) {
      /* The circle of the line that goes through the point, its radius not
       * negative: the root of `square w^2 - 2 half w + rest`. */
      const double half = x * dx + y * dy + r0 * dr;
      const double rest = x * x + y * y - r0 * r0;
      const double under = half * half - square * rest;
      const double root = under > 0 ? gmath_sqrt(under) : 0;
      w = (dr > 0 ? half - root : half + root) / square;
    }
    else {
      w = (x * dx + y * dy) / square;
    }
    const double u = (w - first) / span;
    low = corner == 0 || u < low ? u : low;
    high = corner == 0 || u > high ? u : high;
  }
  /* Circles end where their radius does. */
  if (radial) {
    const double apex = (-r0 / dr - first) / span;
    low = dr > 0 ? apex : low;
    high = dr > 0 ? high : apex;
  }
  if (repeats(gradient->extend_start)) {
    *from = low < 0 ? low : 0;
  }
  if (repeats(gradient->extend_end)) {
    *to = high > 1 ? high : 1;
  }
  return *to - *from <= MOST_FUNCTIONS;
}

/* The color line run over `[from, to]` of its own length: a copy to each
 * whole length, turned about where the end it is on reflects. */
static GSHSCENE_Result copies(Gpdfw_Run * run,
    const GSHSCENE_Gradient * gradient, double from, double to,
    const GPDF_Object * line, const GPDF_Object ** out) {
  Gpdfw_Document * document = run->document;
  const GPDF_Allocator * a = &run->sink->allocator;
  const long low = (long)gmath_floor(from);
  const long high = (long)gmath_ceil(to);
  const size_t parts = (size_t)(high - low);
  const GPDF_Object ** functions =
      a->malloc_fn(a->ctx, 4 * parts * sizeof *functions);
  if (!functions) {
    return GSHSCENE_ERR_OOM;
  }
  const GPDF_Object ** bounds = functions + parts;
  const GPDF_Object ** encode = functions + 2 * parts;
  GSHSCENE_Result result = GSHSCENE_OK;
  for (size_t i = 0; result == GSHSCENE_OK && i < parts; i++) {
    const long k = low + (long)i;
    const double begin = from > (double)k ? from : (double)k;
    const double end = to < (double)(k + 1) ? to : (double)(k + 1);
    double in = begin - (double)k;
    double past = end - (double)k;
    const uint32_t extend =
        k < 0 ? gradient->extend_start : gradient->extend_end;
    if (k && extend == GSHSCENE_EXTEND_REFLECT && (k & 1)) {
      in = 1 - in;
      past = 1 - past;
    }
    functions[i] = line;
    result = gpdfw_result(
        gpdf_object_new_real(document->arena, in, &encode[2 * i]));
    if (result == GSHSCENE_OK) {
      result = gpdfw_result(
          gpdf_object_new_real(document->arena, past, &encode[2 * i + 1]));
    }
    if (result == GSHSCENE_OK && i + 1 < parts) {
      result = gpdfw_result(gpdf_object_new_real(
          document->arena, (end - from) / (to - from), &bounds[i]));
    }
  }
  static const char * const keys[5] = {
      "FunctionType", "Domain", "Functions", "Bounds", "Encode"};
  static const double whole[2] = {0, 1};
  const GPDF_Object * values[5] = {0};
  if (result == GSHSCENE_OK) {
    result =
        gpdfw_result(gpdf_object_new_integer(document->arena, 3, &values[0]));
  }
  if (result == GSHSCENE_OK) {
    result = real_array(document, whole, 2, &values[1]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_array(document->arena, functions, parts, &values[2]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_array(document->arena, bounds, parts - 1, &values[3]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_array(
        document->arena, encode, 2 * parts, &values[4]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, keys, values, 5, out);
  }
  a->free_fn(a->ctx, functions);
  return result;
}

/* An axial or radial shading dictionary. */
static GSHSCENE_Result axial(Gpdfw_Run * run,
    const GSHSCENE_Gradient * gradient, const double coords[6],
    const char * space, const GPDF_Object * function,
    const GPDF_Object ** out) {
  Gpdfw_Document * document = run->document;
  const bool radial = gradient->kind == GSHSCENE_GRADIENT_RADIAL;
  static const char * const keys[5] = {
      "ShadingType", "ColorSpace", "Coords", "Extend", "Function"};
  const GPDF_Object * values[5] = {0};
  values[4] = function;
  GSHSCENE_Result result = gpdfw_result(gpdf_object_new_integer(
      document->arena, radial ? 3 : 2, &values[0]));
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, space, &values[1]);
  }
  if (result == GSHSCENE_OK) {
    result = real_array(document, coords, radial ? 6 : 4, &values[2]);
  }
  const GPDF_Object * ends[2];
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_boolean(document->arena,
        gradient->extend_start != GSHSCENE_EXTEND_NONE, &ends[0]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_boolean(document->arena,
        gradient->extend_end != GSHSCENE_EXTEND_NONE, &ends[1]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_array(document->arena, ends, 2, &values[3]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, keys, values, 5, out);
  }
  return result;
}

/* The soft mask that is a gray shading's picture: a form that paints nothing
 * but it, in the space the shading is painted in. */
static GSHSCENE_Result shading_mask(
    Gpdfw_Run * run, const GPDF_Object * shading, const GPDF_Object ** out) {
  Gpdfw_Document * document = run->document;
  GPDF_Ref ref;
  GSHSCENE_Result result =
      gpdfw_result(gpdf_doc_add(document->doc, shading, &ref));
  const GPDF_Object * named_one[1] = {0};
  static const char * const name[1] = {"A"};
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_reference(document->arena, ref, &named_one[0]));
  }
  const GPDF_Object * shadings[1] = {0};
  static const char * const kind[1] = {"Shading"};
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, name, named_one, 1, &shadings[0]);
  }
  static const char * const keys[5] = {
      "Type", "Subtype", "BBox", "Resources", "Group"};
  const GPDF_Object * values[5] = {0};
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, kind, shadings, 1, &values[3]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "XObject", &values[0]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "Form", &values[1]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_box(
        document, -edge(run), -edge(run), edge(run), edge(run), &values[2]);
  }
  static const char * const group_keys[2] = {"S", "CS"};
  const GPDF_Object * group[2] = {0};
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "Transparency", &group[0]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "DeviceGray", &group[1]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, group_keys, group, 2, &values[4]);
  }
  const GPDF_Object * dictionary = NULL;
  const GPDF_Object * stream = NULL;
  static const unsigned char paint[] = "/A sh\n";
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, keys, values, 5, &dictionary);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_stream(
        document->arena, dictionary, paint, sizeof paint - 1, &stream));
  }
  GPDF_Ref form;
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_doc_add(document->doc, stream, &form));
  }
  static const char * const mask_keys[3] = {"Type", "S", "G"};
  const GPDF_Object * mask[3] = {0};
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "Mask", &mask[0]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "Luminosity", &mask[1]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_reference(document->arena, form, &mask[2]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, mask_keys, mask, 3, out);
  }
  return result;
}

/* A shading's isolines are at right angles to its line.  A linear gradient
 * whose isolines run along `d` is the same one as that from `p0` to the nearest
 * point of the isoline through `p1`; make it that one.  False when no finite
 * point is that one.  (The list holds no gradient with isolines along its own
 * line, which draws nothing.) */
static bool square_on(GSHSCENE_Gradient * gradient) {
  const double dx = gradient->d[0];
  const double dy = gradient->d[1];
  if (dx == 0 && dy == 0) {
    return true;
  }
  const double cross = dx * (gradient->p1[1] - gradient->p0[1]) -
      dy * (gradient->p1[0] - gradient->p0[0]);
  const double share = cross / (dx * dx + dy * dy);
  if (!gpdfscene_finite(share)) {
    return false;
  }
  gradient->p1[0] = gradient->p0[0] - share * dy;
  gradient->p1[1] = gradient->p0[1] + share * dx;
  gradient->d[0] = gradient->d[1] = 0;
  return true;
}

/* How far a written color may lie from the color line's, in full scale: half
 * of an 8-bit step. */
#define COLOR_TOLERANCE (1.0 / 510)

/* The most times the stretch between two stops is halved. */
#define MOST_HALVINGS 6

/* The stretch of a color line between two stops, and the stops it is being
 * written as. */
typedef struct {
  Gpdfw_Run * run;
  const GSHSCENE_Resolved_Stop * low;
  const GSHSCENE_Resolved_Stop * high;
  GSHSCENE_Color_Space space;
  bool premultiplied;
  GSHSCENE_Gradient_Stop * stops;
  size_t count;
} Stretch;

/* The color `u` of the way along a stretch, in sRGB. */
static GSHSCENE_Result stretch_color(
    const Stretch * line, double u, double rgba[4]) {
  const double * low = line->low->rgba;
  const double * high = line->high->rgba;
  /* At an end of no alpha the color is what it is coming from. */
  const double w = !line->premultiplied ? u
      : u < 1e-9                        ? 1e-9
      : u > 1 - 1e-9                    ? 1 - 1e-9
                                        : u;
  const double alpha = low[3] + u * (high[3] - low[3]);
  const double weight = low[3] + w * (high[3] - low[3]);
  GSHSCENE_Paint paint = {0};
  paint.kind = GSHSCENE_PAINT_SOLID;
  paint.space = line->space;
  paint.rgba[3] = 1;
  for (int i = 0; i < 3; i++) {
    const double from = line->premultiplied ? low[3] * low[i] : low[i];
    const double to = line->premultiplied ? high[3] * high[i] : high[i];
    double value = from + w * (to - from);
    if (line->premultiplied) {
      value = weight > 0 ? value / weight : 0;
    }
    paint.rgba[i] = value;
  }
  GSHSCENE_Result result = paint_rgba(line->run, &paint, rgba);
  rgba[3] = channel(alpha);
  return result;
}

static GSHSCENE_Result add_stop(
    Stretch * line, double offset, const double rgba[4]) {
  if (line->count) {
    const GSHSCENE_Gradient_Stop * last = &line->stops[line->count - 1];
    if (last->offset == offset &&
        !memcmp(last->color.rgba, rgba, 4 * sizeof *rgba)) {
      return GSHSCENE_OK;
    }
  }
  if (line->count == MOST_PATCHES) {
    return GSHSCENE_ERR_REFUSED;
  }
  GSHSCENE_Gradient_Stop * stop = &line->stops[line->count++];
  memset(stop, 0, sizeof *stop);
  stop->offset = offset;
  stop->color.kind = GSHSCENE_PAINT_SOLID;
  memcpy(stop->color.rgba, rgba, 4 * sizeof *rgba);
  return GSHSCENE_OK;
}

/* Add the stops after `from`, at `u0`, up to and with `to`, at `u1`, halving
 * until a straight run between neighbors is near enough. */
static GSHSCENE_Result halve(Stretch * line, double u0, const double from[4],
    double u1, const double to[4], int depth) {
  double between[3][4];
  bool straight = true;
  GSHSCENE_Result result = GSHSCENE_OK;
  for (int k = 0; result == GSHSCENE_OK && k < 3; k++) {
    const double share = (k + 1) / 4.0;
    result = stretch_color(line, u0 + share * (u1 - u0), between[k]);
    for (int i = 0; result == GSHSCENE_OK && i < 4; i++) {
      straight = straight &&
          gmath_fabs(between[k][i] - from[i] - share * (to[i] - from[i])) <=
              COLOR_TOLERANCE;
    }
  }
  if (result != GSHSCENE_OK) {
    return result;
  }
  if (!straight && depth < MOST_HALVINGS) {
    const double middle = (u0 + u1) / 2;
    result = halve(line, u0, from, middle, between[1], depth + 1);
    return result == GSHSCENE_OK
        ? halve(line, middle, between[1], u1, to, depth + 1)
        : result;
  }
  return add_stop(line,
      line->low->offset + u1 * (line->high->offset - line->low->offset), to);
}

/* Stops of sRGB, blended as they are, that follow the line `resolved` gives. */
static GSHSCENE_Result follow(Stretch * line,
    const GSHSCENE_Resolved_Stop * resolved, size_t count) {
  GSHSCENE_Result result = GSHSCENE_OK;
  for (size_t i = 0; result == GSHSCENE_OK && i + 1 < count; i++) {
    line->low = &resolved[i];
    line->high = &resolved[i + 1];
    if (!(line->high->offset > line->low->offset)) {
      continue;
    }
    double from[4], to[4];
    result = stretch_color(line, 0, from);
    if (result == GSHSCENE_OK) {
      result = stretch_color(line, 1, to);
    }
    if (result == GSHSCENE_OK) {
      result = add_stop(line, line->low->offset, from);
    }
    if (result == GSHSCENE_OK) {
      result = halve(line, 0, from, 1, to, 0);
    }
  }
  return result;
}

/* A shading blends the colors it is given, straight and in sRGB.  Where a
 * gradient blends otherwise, in another space or weighted by alphas that
 * differ, replace its stops by enough sRGB ones to follow it, which are
 * `*owned`, for the caller to free. */
static GSHSCENE_Result straighten(Gpdfw_Run * run,
    const GSHSCENE_Paint * paint, GSHSCENE_Gradient * gradient,
    GSHSCENE_Gradient_Stop ** owned) {
  const size_t count = gradient->stop_count;
  const bool elsewhere = !in_srgb(&gradient->space);
  if (!count || count > MOST_PATCHES ||
      (!elsewhere && !gradient->premultiplied)) {
    return GSHSCENE_OK;
  }
  const GPDF_Allocator * a = &run->sink->allocator;
  GSHSCENE_Resolved_Stop * resolved =
      a->malloc_fn(a->ctx, count * sizeof *resolved);
  Stretch line = {0};
  line.run = run;
  line.premultiplied = gradient->premultiplied;
  line.stops = a->malloc_fn(a->ctx, MOST_PATCHES * sizeof *line.stops);
  GSHSCENE_Color_Space srgb = {0};
  srgb.primaries = GCOL_PRIMARIES_SRGB;
  srgb.transfer = GCOL_TRANSFER_SRGB;
  GSHSCENE_Result result = !resolved || !line.stops
      ? GSHSCENE_ERR_OOM
      : gshscene_gradient_resolve(paint->resource, &run->foreground,
            run->palette, &srgb, &line.space, resolved, count);
  bool even = true;
  for (size_t i = 0; result == GSHSCENE_OK && i < count; i++) {
    even = even && resolved[i].rgba[3] == resolved[0].rgba[3];
  }
  if (result == GSHSCENE_OK && (elsewhere || !even)) {
    result = follow(&line, resolved, count);
    /* Stops all at one offset are left to the caller, which refuses a line of
     * no length and takes one stop for its color. */
    if (result == GSHSCENE_OK && line.count) {
      gradient->stops = line.stops;
      gradient->stop_count = line.count;
      gradient->premultiplied = 0;
      memset(&gradient->space, 0, sizeof gradient->space);
      *owned = line.stops;
      line.stops = NULL;
    }
  }
  if (resolved) {
    a->free_fn(a->ctx, resolved);
  }
  if (line.stops) {
    a->free_fn(a->ctx, line.stops);
  }
  return result;
}

/* How finely an element is cut where its colors are weighted by alphas, a
 * side, and the most elements that are. */
enum { CUT = 8, MOST_CUT = 4096 };

/* The colors of an element's corners weighted by `weights` and their alphas. */
static void blend(const double * corner, const double * weights, size_t count,
    double rgba[4]) {
  double alpha = 0;
  for (size_t c = 0; c < count; c++) {
    alpha += weights[c] * corner[4 * c + 3];
  }
  for (int k = 0; k < 3; k++) {
    double value = 0;
    for (size_t c = 0; c < count; c++) {
      value += weights[c] * corner[4 * c + k] *
          (alpha > 0 ? corner[4 * c + 3] : 1);
    }
    rgba[k] = channel(alpha > 0 ? value / alpha : value);
  }
  rgba[3] = channel(alpha);
}

/* The control points of the part from `a` to `b` of a cubic, along one axis of
 * a grid whose points lie `step` apart. */
static void part(
    const double * in, size_t step, double a, double b, double * out) {
  for (int k = 0; k < 4; k++) {
    double p[4] = {in[0], in[step], in[2 * step], in[3 * step]};
    for (int level = 3; level > 0; level--) {
      const double t = level > 3 - k ? b : a;
      for (int i = 0; i < level; i++) {
        p[i] += t * (p[i + 1] - p[i]);
      }
    }
    out[(size_t)k * step] = p[0];
  }
}

/* A patch's points as a grid, `u` down and `v` across, in the order a tensor
 * patch and, its first twelve, a Coons patch state them. */
static const unsigned char GRID[16] = {
    0, 1, 2, 3, 7, 11, 15, 14, 13, 12, 8, 4, 5, 6, 10, 9};

/* The grid of a patch, along one coordinate.  A Coons patch's inner points are
 * the ones ISO 32000-1 8.7.4.5.8 gives the tensor patch that is the same. */
static void grid_of(const double * points, size_t count, int k, double g[16]) {
  for (size_t i = 0; i < count; i++) {
    g[GRID[i]] = points[2 * i + (size_t)k];
  }
  for (int i = 0; count == 12 && i < 4; i++) {
    /* Each inner point as the first is found, the grid turned to its corner. */
    const int u = i / 2 ? 3 : 0, v = i % 2 ? 3 : 0;
    const int du = u ? -1 : 1, dv = v ? -1 : 1;
#define AT(x, y) g[4 * (u + du * (x)) + v + dv * (y)]
    g[4 * (u + du) + v + dv] = (-4 * AT(0, 0) + 6 * (AT(0, 1) + AT(1, 0)) -
        2 * (AT(0, 3) + AT(3, 0)) + 3 * (AT(3, 1) + AT(1, 3)) - AT(3, 3)) / 9;
#undef AT
  }
}

/* A mesh whose corner colors are weighted by their alphas, as a mesh of finer
 * elements that are not: each element cut, its new corners given the colors
 * the weighting gives there.  A patch is cut as a tensor patch. */
static GSHSCENE_Result cut_mesh(Gpdfw_Run * run,
    const GSHSCENE_Resource * resource, const GSHSCENE_Mesh * mesh,
    const double * given, Shade * out) {
  const bool triangles = mesh->kind == GSHSCENE_MESH_TRIANGLES;
  const size_t points = gshscene_mesh_points(mesh->kind);
  const size_t corners = gshscene_mesh_corners(mesh->kind);
  const size_t new_points = triangles ? 3 : 16;
  const GPDF_Allocator * a = &run->sink->allocator;
  if (mesh->element_count > MOST_CUT) {
    return GSHSCENE_ERR_REFUSED;
  }
  const size_t made = mesh->element_count * CUT * CUT;
  double * p = a->malloc_fn(a->ctx, made * new_points * 2 * sizeof *p);
  double * colors = a->malloc_fn(a->ctx, made * corners * 4 * sizeof *colors);
  GSHSCENE_Result result = p && colors ? GSHSCENE_OK : GSHSCENE_ERR_OOM;
  size_t n = 0;
  for (size_t e = 0; result == GSHSCENE_OK && e < mesh->element_count; e++) {
    double corner[16];
    for (size_t c = 0; result == GSHSCENE_OK && c < corners; c++) {
      if (given) {
        memcpy(&corner[4 * c], &given[4 * (e * corners + c)],
            4 * sizeof *corner);
      }
      else {
        result =
            paint_rgba(run, &mesh->colors[e * corners + c], &corner[4 * c]);
      }
    }
    if (result != GSHSCENE_OK) {
      break;
    }
    const double * from = &mesh->points[2 * e * points];
    if (triangles) {
      /* Those that stand as the whole does, then those turned over. */
      for (int turned = 0; turned < 2; turned++) {
        for (int i = 0; i < CUT - turned; i++) {
          for (int j = 0; i + j < CUT - turned; j++) {
            const int at[2][3][2] = {{{i, j}, {i + 1, j}, {i, j + 1}},
                {{i + 1, j}, {i + 1, j + 1}, {i, j + 1}}};
            for (int v = 0; v < 3; v++) {
              const double s = at[turned][v][0] / (double)CUT;
              const double t = at[turned][v][1] / (double)CUT;
              const double weights[3] = {1 - s - t, s, t};
              for (int k = 0; k < 2; k++) {
                p[2 * (n * 3 + (size_t)v) + (size_t)k] = weights[0] * from[k] +
                    weights[1] * from[2 + k] + weights[2] * from[4 + k];
              }
              blend(corner, weights, 3, &colors[4 * (n * 3 + (size_t)v)]);
            }
            n++;
          }
        }
      }
      continue;
    }
    double grid[2][16];
    grid_of(from, points, 0, grid[0]);
    grid_of(from, points, 1, grid[1]);
    for (int i = 0; i < CUT; i++) {
      for (int j = 0; j < CUT; j++, n++) {
        const double u0 = i / (double)CUT, u1 = (i + 1) / (double)CUT;
        const double v0 = j / (double)CUT, v1 = (j + 1) / (double)CUT;
        for (int k = 0; k < 2; k++) {
          double across[16], both[16];
          for (int row = 0; row < 4; row++) {
            part(&grid[k][4 * row], 1, v0, v1, &across[4 * row]);
          }
          for (int column = 0; column < 4; column++) {
            part(&across[column], 4, u0, u1, &both[column]);
          }
          for (int q = 0; q < 16; q++) {
            p[2 * (n * 16 + (size_t)q) + (size_t)k] = both[GRID[q]];
          }
        }
        const double ends[4][2] = {{u0, v0}, {u0, v1}, {u1, v1}, {u1, v0}};
        for (int c = 0; c < 4; c++) {
          const double u = ends[c][0], v = ends[c][1];
          const double weights[4] = {
              (1 - u) * (1 - v), (1 - u) * v, u * v, u * (1 - v)};
          blend(corner, weights, 4, &colors[4 * (n * 4 + (size_t)c)]);
        }
      }
    }
  }
  if (result == GSHSCENE_OK) {
    GSHSCENE_Mesh fine = *mesh;
    fine.kind = triangles ? GSHSCENE_MESH_TRIANGLES : GSHSCENE_MESH_TENSOR;
    fine.element_count = made;
    fine.points = p;
    fine.premultiplied = 0;
    result = mesh_write(run, resource, &fine, colors, out);
  }
  if (p) {
    a->free_fn(a->ctx, p);
  }
  if (colors) {
    a->free_fn(a->ctx, colors);
  }
  return result;
}

/* A mesh that weighs() says blends otherwise: a color line is followed by more
 * stops, and corner colors by finer elements. */
static GSHSCENE_Result mesh_premultiplied(Gpdfw_Run * run,
    const GSHSCENE_Resource * resource, const GSHSCENE_Mesh * mesh,
    const double * given, Shade * out) {
  if (!mesh->stop_count) {
    return cut_mesh(run, resource, mesh, given, out);
  }
  const size_t count = mesh->stop_count;
  if (count > MOST_PATCHES) {
    return GSHSCENE_ERR_REFUSED;
  }
  const GPDF_Allocator * a = &run->sink->allocator;
  GSHSCENE_Resolved_Stop * resolved =
      a->malloc_fn(a->ctx, count * sizeof *resolved);
  Stretch line = {0};
  line.run = run;
  line.premultiplied = 1;
  line.stops = a->malloc_fn(a->ctx, MOST_PATCHES * sizeof *line.stops);
  GSHSCENE_Result result =
      resolved && line.stops ? GSHSCENE_OK : GSHSCENE_ERR_OOM;
  for (size_t i = 0; result == GSHSCENE_OK && i < count; i++) {
    resolved[i].offset = mesh->stops[i].offset;
    result = paint_rgba(run, &mesh->stops[i].color, resolved[i].rgba);
  }
  if (result == GSHSCENE_OK) {
    result = follow(&line, resolved, count);
  }
  if (result == GSHSCENE_OK) {
    GSHSCENE_Mesh followed = *mesh;
    followed.premultiplied = 0;
    if (line.count) {
      followed.stops = line.stops;
      followed.stop_count = line.count;
    }
    result = mesh_write(run, resource, &followed, given, out);
  }
  if (resolved) {
    a->free_fn(a->ctx, resolved);
  }
  if (line.stops) {
    a->free_fn(a->ctx, line.stops);
  }
  return result;
}

/* The shading of a gradient paint over what is within `margin` of `path`; a
 * negative margin is one not known.  ::GSHSCENE_ERR_REFUSED for one a shading
 * does not say: a line of no length, ends that repeat past reach(), and more stops and copies than a
 * reader takes.  Stops that show through
 * are a second shading, of their alphas, set as a soft mask. */
static GSHSCENE_Result gradient_shading_of(Gpdfw_Run * run,
    const GSHSCENE_Paint * paint, GSHSCENE_Gradient gradient,
    const GSHGEOM_Path * path, double margin, Shade * out) {
  if (gradient.kind == GSHSCENE_GRADIENT_SWEEP) {
    return sweep_shading_of(run, paint, &gradient, path, margin, out);
  }
  const bool radial = gradient.kind == GSHSCENE_GRADIENT_RADIAL;
  if ((!radial && gradient.kind != GSHSCENE_GRADIENT_LINEAR) ||
      (!radial && !square_on(&gradient)) ||
      !gradient.stop_count) {
    return GSHSCENE_ERR_REFUSED;
  }
  out->map = gradient.map;
  GSHSCENE_Result result = GSHSCENE_OK;
  const GPDF_Allocator * a = &run->sink->allocator;
  const size_t count = gradient.stop_count;
  /* The offsets, then the colors, then the alphas. */
  double * at = a->malloc_fn(a->ctx, 5 * (count + 1) * sizeof *at);
  if (!at) {
    return GSHSCENE_ERR_OOM;
  }
  double * colors = at + count + 1;
  double * alphas = colors + 3 * (count + 1);
  bool translucent = false;
  const double first = gradient.stops[0].offset;
  const double span = gradient.stops[count - 1].offset - first;
  if (count > 1 && !(span > 0)) {
    result = GSHSCENE_ERR_REFUSED;
  }
  /* One stop has no length to repeat: it is that color everywhere. */
  double low = 0, high = 1;
  const bool repeated = count > 1 &&
      (repeats(gradient.extend_start) || repeats(gradient.extend_end));
  if (result == GSHSCENE_OK && repeated &&
      !reach(&gradient, path, margin, first, span, &low, &high)) {
    result = GSHSCENE_ERR_REFUSED;
  }
  /* The stitching of the copies, and the color line each one is. */
  if (result == GSHSCENE_OK &&
      (repeated ? 1 +
                  (size_t)(gmath_ceil(high) - gmath_floor(low)) *
                      functions_of(count)
                : functions_of(count)) > MOST_FUNCTIONS) {
    result = GSHSCENE_ERR_REFUSED;
  }
  for (size_t i = 0; result == GSHSCENE_OK && i < run->shading_count; i++) {
    if (run->shadings[i].paint == paint->resource &&
        run->shadings[i].from == low && run->shadings[i].to == high) {
      a->free_fn(a->ctx, at);
      out->index = (uint32_t)i;
      out->soft = run->shadings[i].soft;
      return set_add(run, &top(run)->shadings, out->index);
    }
  }
  for (size_t i = 0; result == GSHSCENE_OK && i < count; i++) {
    double rgba[4];
    result = paint_rgba(run, &gradient.stops[i].color, rgba);
    if (result == GSHSCENE_OK) {
      alphas[i] = rgba[3];
      translucent = translucent || rgba[3] < 1.0;
      memcpy(&colors[3 * i], rgba, 3 * sizeof *rgba);
      at[i] = count > 1 ? (gradient.stops[i].offset - first) / span : 0;
    }
  }
  size_t stops = count;
  if (result == GSHSCENE_OK && count == 1) {
    memcpy(&colors[3], colors, 3 * sizeof *colors);
    at[1] = 1;
    alphas[1] = alphas[0];
    stops = 2;
  }
  /* A shading runs over its whole line, so the line is cut to the stops'. */
  double coords[6] = {0};
  const double from = count > 1 ? first + low * span : 0;
  const double to = count > 1 ? first + high * span : 1;
  if (radial) {
    for (int end = 0; end < 2; end++) {
      const double w = end ? to : from;
      double * c = &coords[3 * end];
      c[0] = gradient.c0[0] + w * (gradient.c1[0] - gradient.c0[0]);
      c[1] = gradient.c0[1] + w * (gradient.c1[1] - gradient.c0[1]);
      c[2] = gradient.r0 + w * (gradient.r1 - gradient.r0);
      /* Rounding at the apex. */
      c[2] = repeated && c[2] < 0 && c[2] > -1e-9 ? 0 : c[2];
    }
    if (result == GSHSCENE_OK && (coords[2] < 0 || coords[5] < 0)) {
      result = GSHSCENE_ERR_REFUSED;
    }
  }
  else {
    for (int i = 0; i < 4; i++) {
      const double w = i < 2 ? from : to;
      coords[i] = gradient.p0[i % 2] +
          w * (gradient.p1[i % 2] - gradient.p0[i % 2]);
    }
    if (result == GSHSCENE_OK && coords[0] == coords[2] &&
        coords[1] == coords[3]) {
      result = GSHSCENE_ERR_REFUSED;
    }
  }

  const GPDF_Object * function = NULL;
  const GPDF_Object * dictionary = NULL;
  if (result == GSHSCENE_OK) {
    result = color_line(run, at, colors, 3, stops, &function);
  }
  if (result == GSHSCENE_OK && repeated) {
    result = copies(run, &gradient, low, high, function, &function);
  }
  if (result == GSHSCENE_OK) {
    result =
        axial(run, &gradient, coords, "DeviceRGB", function, &dictionary);
  }
  const GPDF_Object * soft = NULL;
  if (result == GSHSCENE_OK && translucent) {
    const GPDF_Object * gray = NULL;
    result = color_line(run, at, alphas, 1, stops, &function);
    if (result == GSHSCENE_OK && repeated) {
      result = copies(run, &gradient, low, high, function, &function);
    }
    if (result == GSHSCENE_OK) {
      result = axial(run, &gradient, coords, "DeviceGray", function, &gray);
    }
    if (result == GSHSCENE_OK) {
      result = shading_mask(run, gray, &soft);
    }
  }
  a->free_fn(a->ctx, at);
  if (result != GSHSCENE_OK) {
    return result;
  }
  result = keep_shading(run, paint->resource, dictionary, out);
  if (result == GSHSCENE_OK) {
    run->shadings[out->index].from = low;
    run->shadings[out->index].to = high;
    run->shadings[out->index].soft = soft;
    out->soft = soft;
  }
  return result;
}

static GSHSCENE_Result shading_of(Gpdfw_Run * run,
    const GSHSCENE_Paint * paint, const GSHGEOM_Path * path, double margin,
    Shade * out) {
  if (paint->kind == GSHSCENE_PAINT_MESH) {
    return mesh_shading_of(run, paint, out);
  }
  GSHSCENE_Gradient gradient;
  if (gshscene_resource_gradient(paint->resource, &gradient) != GSHSCENE_OK) {
    return GSHSCENE_ERR_REFUSED;
  }
  GSHSCENE_Gradient_Stop * owned = NULL;
  GSHSCENE_Result result = straighten(run, paint, &gradient, &owned);
  if (result == GSHSCENE_OK) {
    result = gradient_shading_of(run, paint, gradient, path, margin, out);
  }
  if (owned) {
    run->sink->allocator.free_fn(run->sink->allocator.ctx, owned);
  }
  return result;
}

/* ---- Image paints -------------------------------------------------------- */

/* The bounds, in texels, of what is within `margin` of the outline.  False
 * where they cannot be had. */
static bool texels(const GSHGEOM_Path * path, const GSHGEOM_Map * map,
    double margin, double low[2], double high[2]) {
  GSHGEOM_Bounds bounds;
  const double determinant =
      map->m[0][0] * map->m[1][1] - map->m[0][1] * map->m[1][0];
  if (margin < 0 || gshgeom_path_bounds(path, &bounds) != GSHGEOM_OK ||
      determinant == 0) {
    return false;
  }
  for (int corner = 0; corner < 4; corner++) {
    const double px =
        (corner & 1 ? bounds.max.x + margin : bounds.min.x - margin) -
        map->t[0];
    const double py =
        (corner & 2 ? bounds.max.y + margin : bounds.min.y - margin) -
        map->t[1];
    const double at[2] = {
        (map->m[1][1] * px - map->m[0][1] * py) / determinant,
        (map->m[0][0] * py - map->m[1][0] * px) / determinant};
    for (int k = 0; k < 2; k++) {
      low[k] = !corner || at[k] < low[k] ? at[k] : low[k];
      high[k] = !corner || at[k] > high[k] ? at[k] : high[k];
    }
  }
  return true;
}

/* The image XObject of a window of a paint's image, and its number. */
static GSHSCENE_Result image_form(Gpdfw_Run * run,
    const GSHSCENE_Paint * paint, const GSHSCENE_Image_Paint * image,
    const uint32_t window[4], const double tint[4], size_t * out_index) {
  size_t index = 0;
  while (index < run->form_count &&
      !(run->forms[index].paint == paint->resource &&
          !memcmp(run->forms[index].window, window,
              sizeof run->forms[index].window))) {
    index++;
  }
  *out_index = index;
  if (index < run->form_count) {
    return GSHSCENE_OK;
  }
  Gpdfw_Form form = {0};
  bool masked = false;
  GSHSCENE_Result result = gpdfw_image_add(run->document,
      &run->sink->allocator, image->image, window,
      image->magnify != GSHSCENE_IMAGE_FILTER_NEAREST,
      image->tint ? tint : NULL, &form.ref, &form.stencil, &masked);
  if (result != GSHSCENE_OK) {
    return result;
  }
  form.paint = paint->resource;
  memcpy(form.color, tint, sizeof form.color);
  memcpy(form.window, window, sizeof form.window);
  Gpdfw_Form * grown = grow(run, run->forms, run->form_count,
      &run->form_capacity, sizeof *grown);
  if (!grown) {
    return GSHSCENE_ERR_OOM;
  }
  run->forms = grown;
  run->forms[run->form_count++] = form;
  run->transparency = run->transparency || masked;
  return GSHSCENE_OK;
}

/* The map of an image's unit square, whose first row is at its top, to
 * `from` .. `to` in texels, turned over along an axis in `flip`. */
static GSHSCENE_Result square_map(const double from[2], const double to[2],
    const bool flip[2], GSHGEOM_Map * out) {
  const double wide = to[0] - from[0];
  const double high = to[1] - from[1];
  const double linear[4] = {
      flip[0] ? -wide : wide, 0, 0, flip[1] ? high : -high};
  const double move[2] = {
      flip[0] ? to[0] : from[0], flip[1] ? from[1] : to[1]};
  return geometry(gshgeom_map_from_matrix(2, linear, move, out));
}

/* The most copies and edges an image paint is drawn with where it continues
 * its image. */
#define MOST_PIECES 4096

/* One stretch of an axis: the samples `first` .. `last` drawn over `from` ..
 * `to`. */
typedef struct {
  uint32_t first, last;
  double from, to;
  bool flip;
} Piece;

/* The stretches that continue the window `first` .. `last` along an axis over
 * `low` .. `high`; 0 for more than MOST_PIECES.  `pieces` may be NULL, to
 * count them. */
static size_t pieces_of(uint32_t extend, uint32_t first, uint32_t last,
    double low, double high, Piece * pieces) {
  const double length = (double)last - first;
  if (extend == GSHSCENE_IMAGE_EXTEND_REPEAT ||
      extend == GSHSCENE_IMAGE_EXTEND_REFLECT) {
    const double begin = gmath_floor((low - first) / length);
    const double end = gmath_floor((high - first) / length);
    if (!(end - begin < MOST_PIECES)) {
      return 0;
    }
    const size_t count = (size_t)(end - begin) + 1;
    for (size_t i = 0; pieces && i < count; i++) {
      const double k = begin + (double)i;
      pieces[i] = (Piece){first, last, first + k * length,
          first + (k + 1) * length,
          extend == GSHSCENE_IMAGE_EXTEND_REFLECT &&
              gmath_fabs(gmath_fmod(k, 2)) == 1};
    }
    return count;
  }
  size_t count = 0;
  if (pieces) {
    pieces[count] = (Piece){first, last, first, last, false};
  }
  count++;
  if (extend == GSHSCENE_IMAGE_EXTEND_PAD && low < first) {
    if (pieces) {
      pieces[count] = (Piece){first, first + 1, low - 1, first, false};
    }
    count++;
  }
  if (extend == GSHSCENE_IMAGE_EXTEND_PAD && high > last) {
    if (pieces) {
      pieces[count] = (Piece){last - 1, last, last, high + 1, false};
    }
    count++;
  }
  return count;
}

/* An image XObject does not continue past its edges.  Where the outline
 * leaves it, make a form, in texels, of the copies or stretched edges that
 * cover `low` .. `high`. */
static GSHSCENE_Result continued(Gpdfw_Run * run,
    const GSHSCENE_Paint * paint, const GSHSCENE_Image_Paint * image,
    const double tint[4], const double low[2], const double high[2],
    size_t * out_index) {
  const uint32_t extend[2] = {image->extend_x, image->extend_y};
  size_t count[2];
  for (int k = 0; k < 2; k++) {
    count[k] = pieces_of(extend[k], image->window[k], image->window[k + 2],
        low[k], high[k], NULL);
  }
  if (!count[0] || !count[1] || count[0] * count[1] > MOST_PIECES) {
    return GSHSCENE_ERR_REFUSED;
  }
  const GPDF_Allocator * a = &run->sink->allocator;
  Piece * pieces = a->malloc_fn(a->ctx, (count[0] + count[1]) * sizeof *pieces);
  if (!pieces) {
    return GSHSCENE_ERR_OOM;
  }
  for (int k = 0; k < 2; k++) {
    pieces_of(extend[k], image->window[k], image->window[k + 2], low[k],
        high[k], pieces + (k ? count[0] : 0));
  }
  GSHSCENE_Result result = frame_push(run, 0, top(run)->base);
  if (result == GSHSCENE_OK) {
    /* In texels, where the limit that suits a page would be far past a
     * rasterizer's reach once drawn. */
    top(run)->is_form = 1;
    top(run)->box[0] = low[0] - 1;
    top(run)->box[1] = low[1] - 1;
    top(run)->box[2] = high[0] - low[0] + 2;
    top(run)->box[3] = high[1] - low[1] + 2;
  }
  for (size_t j = 0; result == GSHSCENE_OK && j < count[1]; j++) {
    for (size_t i = 0; result == GSHSCENE_OK && i < count[0]; i++) {
      const Piece * x = &pieces[i];
      const Piece * y = &pieces[count[0] + j];
      const uint32_t window[4] = {x->first, y->first, x->last, y->last};
      const double from[2] = {x->from, y->from};
      const double to[2] = {x->to, y->to};
      const bool flip[2] = {x->flip, y->flip};
      size_t index = 0;
      GSHGEOM_Map square;
      result = image_form(run, paint, image, window, tint, &index);
      if (result == GSHSCENE_OK) {
        result = square_map(from, to, flip, &square);
      }
      if (result == GSHSCENE_OK) {
        gpdfw_text(content(run), "q\n");
        gpdfw_matrix(content(run), &square);
        result = draw_form(run, index);
        gpdfw_text(content(run), "Q\n");
      }
    }
  }
  a->free_fn(a->ctx, pieces);
  return result == GSHSCENE_OK ? frame_to_form(run, out_index) : result;
}

/* The image of an image paint, to fill what is within `margin` of `path`; a
 * negative margin is one not known.  `alpha` is made the paint's opacity.
 * ::GSHSCENE_ERR_REFUSED for one that is not said: a paint continued where
 * the outline cannot be measured or over more copies than MOST_PIECES, or
 * colors that are not sRGB. */
static GSHSCENE_Result image_of(Gpdfw_Run * run, const GSHSCENE_Paint * paint,
    const GSHGEOM_Path * path, double margin, double alpha[4], Shade * out) {
  GSHSCENE_Image_Paint image;
  if (gshscene_resource_image_paint(paint->resource, &image) != GSHSCENE_OK) {
    return GSHSCENE_ERR_REFUSED;
  }
  double tint[4] = {0};
  GSHSCENE_Result result = image.tint
      ? paint_rgba(run, image.tint, tint)
      : GSHSCENE_OK;
  if (result != GSHSCENE_OK) {
    return result;
  }
  double low[2] = {0}, high[2] = {0};
  const bool continues = image.extend_x != GSHSCENE_IMAGE_EXTEND_NONE ||
      image.extend_y != GSHSCENE_IMAGE_EXTEND_NONE;
  const bool measured =
      continues && texels(path, &image.map, margin, low, high);
  if (continues && !measured) {
    return GSHSCENE_ERR_REFUSED;
  }
  /* Half a texel past the edge is still the edge texel either way. */
  const bool leaves = continues &&
      (low[0] < image.window[0] - 0.5 || high[0] > image.window[2] + 0.5 ||
          low[1] < image.window[1] - 0.5 || high[1] > image.window[3] + 0.5);
  size_t index = 0;
  result = image_form(run, paint, &image, image.window, tint, &index);
  if (result != GSHSCENE_OK) {
    return result;
  }
  const bool stencil = run->forms[index].stencil;
  if (leaves) {
    static const double identity[4] = {1, 0, 0, 1};
    static const double origin[2] = {0, 0};
    result = continued(run, paint, &image, tint, low, high, &index);
    if (result == GSHSCENE_OK) {
      result = geometry(
          gshgeom_map_from_matrix(2, identity, origin, &out->square));
    }
  }
  else {
    const double from[2] = {image.window[0], image.window[1]};
    const double to[2] = {image.window[2], image.window[3]};
    const bool flip[2] = {false, false};
    result = square_map(from, to, flip, &out->square);
  }
  if (result != GSHSCENE_OK) {
    return result;
  }
  out->image = true;
  out->index = (uint32_t)index;
  out->map = image.map;
  alpha[3] = paint->rgba[3];
  if (image.tint) {
    alpha[3] *= tint[3];
  }
  /* A stencil takes the color in force where it is drawn. */
  if (stencil) {
    memcpy(out->color, tint, sizeof tint);
  }
  out->stencil = stencil;
  return GSHSCENE_OK;
}

static const char * fill_operator(GSHGEOM_Fill_Rule rule) {
  return rule == GSHGEOM_FILL_EVEN_ODD ? "f*\n" : "f\n";
}

/* Fill a path, already known to be drawable, in one color. */
/* Fill with the color, or where `shade` is given, with the shading through the
 * path as a clip; `rgba` then gives only the alpha. */
static GSHSCENE_Result fill_path(Gpdfw_Run * run, const GSHGEOM_Path * path,
    const GSHGEOM_Map * map, GSHGEOM_Fill_Rule rule, const double rgba[4],
    const Shade * shade, const GSHGEOM_Map * shade_map) {
  if (gshgeom_path_element_count(path) == 0) {
    return GSHSCENE_OK;
  }
  GSHSCENE_Result result = GSHSCENE_OK;
  gpdfw_text(content(run), "q\n");
  if (rgba[3] < 1.0) {
    result = use_state(
        run, rgba[3], rgba[3], GSHSCENE_COMPOSITE_SRC_OVER, 0, NULL);
  }
  if (result == GSHSCENE_OK && !shade) {
    write_color(run, rgba, "rg\n");
    result = write_path(run, path, map, 1, NULL);
    gpdfw_text(content(run), fill_operator(rule));
  }
  else if (result == GSHSCENE_OK && shade->pattern) {
    char operand[40];
    snprintf(operand, sizeof operand, "/Pattern cs /P%u scn\n",
        (unsigned)shade->index);
    gpdfw_text(content(run), operand);
    result = write_path(run, path, map, 1, NULL);
    gpdfw_text(content(run), fill_operator(rule));
  }
  else if (result == GSHSCENE_OK) {
    result = write_path(run, path, map, 1, NULL);
    gpdfw_text(content(run),
        rule == GSHGEOM_FILL_EVEN_ODD ? "W* n\n" : "W n\n");
    gpdfw_matrix(content(run), shade_map);
    gpdfw_matrix(content(run), &shade->map);
    if (shade->soft) {
      /* The mask's form is painted where this state is set. */
      result = use_state(run, rgba[3], rgba[3], GSHSCENE_COMPOSITE_SRC_OVER,
          soft_key(shade), shade->soft);
    }
    if (shade->image) {
      gpdfw_matrix(content(run), &shade->square);
      if (shade->stencil) {
        write_color(run, shade->color, "rg\n");
      }
      if (result == GSHSCENE_OK) {
        result = draw_form(run, shade->index);
      }
    }
    else {
      char operand[24];
      snprintf(
          operand, sizeof operand, "/S%u sh\n", (unsigned)shade->index);
      gpdfw_text(content(run), operand);
    }
  }
  gpdfw_text(content(run), "Q\n");
  return result;
}

/*
 * A run from a font as text: each glyph at its place, under a text matrix that
 * turns the font's y-up back over.  `*written` is false, and nothing is
 * written, for a run that has to be drawn as paths.
 */
static GSHSCENE_Result fill_text(Gpdfw_Run * run, const GSHSCENE_Item * item,
    const GSHGEOM_Map * map, const double rgba[4], bool * written) {
  GSHSCENE_Glyph_Run glyphs;
  *written = false;
  if (gshscene_resource_kind(item->resource) != GSHSCENE_RESOURCE_GLYPH_RUN ||
      gshscene_resource_glyph_run(item->resource, &glyphs) != GSHSCENE_OK ||
      glyphs.source != GSHSCENE_GLYPHS_FROM_FONT || !glyphs.glyph_count ||
      item->fill_rule != GSHGEOM_FILL_NONZERO) {
    return GSHSCENE_OK;
  }
  Gpdfw_Font * font = NULL;
  size_t index = 0;
  GSHSCENE_Result result =
      gpdfw_font_find(run->document, glyphs.face, &index, &font);
  if (result != GSHSCENE_OK || !font) {
    return result;
  }
  for (size_t i = 0; i < glyphs.glyph_count; i++) {
    /* PDF/A lets no text name a font's `.notdef`: such a run is filled. */
    if (!glyphs.glyphs[i].id ||
        glyphs.glyphs[i].id >= gpdfw_font_glyphs(font)) {
      run->document->missing_glyph = true;
    }
    if (glyphs.glyphs[i].id >= gpdfw_font_glyphs(font) ||
        (!glyphs.glyphs[i].id &&
            (run->document->conformance || run->document->accessible))) {
      return GSHSCENE_OK;
    }
  }
  GSHSCENE_Run_Text text;
  const bool known = item->text &&
      gshscene_resource_run_text(item->text, &text) == GSHSCENE_OK;
  bool plain = true;
  result = gpdfw_font_use(run->document, font, glyphs.glyphs,
      glyphs.glyph_count, known ? &text : NULL, &plain);
  for (size_t i = 0; result == GSHSCENE_OK && i < glyphs.glyph_count; i++) {
    result = set_add(run, &top(run)->fonts,
        (uint32_t)index |
            gpdfw_font_part(font, glyphs.glyphs[i].id) << GPDFW_PART_SHIFT);
  }
  gpdfw_text(content(run), "q\n");
  if (result == GSHSCENE_OK && rgba[3] < 1.0) {
    result = use_state(
        run, rgba[3], rgba[3], GSHSCENE_COMPOSITE_SRC_OVER, 0, NULL);
  }
  if (result != GSHSCENE_OK) {
    gpdfw_text(content(run), "Q\n");
    return result;
  }
  write_color(run, rgba, "rg\n");
  gpdfw_matrix(content(run), map);
  if (!plain) {
    run->document->private_text = run->document->private_text ||
        gpdfw_has_private(text.text, text.length);
    gpdfw_actual_text(content(run), &text);
  }
  char operand[24];
  gpdfw_text(content(run), run->unseen ? "BT\n3 Tr\n" : "BT\n");
  uint32_t selected = UINT32_MAX;
  for (size_t i = 0; i < glyphs.glyph_count; i++) {
    const uint32_t part = gpdfw_font_part(font, glyphs.glyphs[i].id);
    if (part != selected) {
      selected = part;
      snprintf(operand, sizeof operand, "/F%u ",
          (unsigned)((uint32_t)index | part << GPDFW_PART_SHIFT));
      gpdfw_text(content(run), operand);
      gpdfw_number(content(run), glyphs.size, 6);
      gpdfw_text(content(run), "Tf\n");
    }
    gpdfw_text(content(run), "1 0 0 -1 ");
    gpdfw_number(content(run), glyphs.glyphs[i].x, 6);
    gpdfw_number(content(run), glyphs.glyphs[i].y, 6);
    snprintf(operand, sizeof operand, "Tm <%0*X> Tj\n",
        gpdfw_font_digits(font),
        (unsigned)gpdfw_font_code(font, glyphs.glyphs[i].id));
    gpdfw_text(content(run), operand);
  }
  gpdfw_text(content(run), plain ? "ET\nQ\n" : "ET\nEMC\nQ\n");
  *written = true;
  return GSHSCENE_OK;
}

/* A run's face, asked how far a glyph advances, in thousandths of an em. */
typedef struct {
  const GSHSCENE_Glyph_Provider * provider;
  void * context;
  GSHSCENE_Face face;
  GSHSCENE_Glyph_Request request;
  GSHGEOM_Device_Path * path;
  uint32_t upem;
} Advances;

/* The glyph's box where the face states no advance, taking the two side
 * bearings for alike; 0 where it says neither. */
static double advance_of(Advances * advances, uint32_t glyph) {
  GSHSCENE_Glyph_Answer answer;
  memset(&answer, 0, sizeof answer);
  advances->request.glyph = glyph;
  if (!advances->path ||
      advances->provider->glyph_device_path(advances->context, &advances->face,
          &advances->request, advances->path, &answer) != GSHSCENE_OK ||
      answer.advance <= 0) {
    GSHSCENE_Glyph_Box box;
    memset(&box, 0, sizeof box);
    if (!advances->upem ||
        advances->provider->glyph_box(
            advances->context, &advances->face, glyph, &box) != GSHSCENE_OK ||
        box.empty || box.x_max <= 0) {
      return 0;
    }
    const double units = (double)box.x_max + (box.x_min > 0 ? box.x_min : 0);
    return units / 64.0 / advances->upem * 1000;
  }
  return answer.advance / 64.0;
}

/* Ready to ask, where the face can answer; else every advance is 0. */
static void advances_open(
    Advances * advances, const GSHSCENE_Resource * face) {
  GSHSCENE_Face_Info info;
  memset(advances, 0, sizeof *advances);
  if (gshscene_resource_face(face, &advances->face) != GSHSCENE_OK ||
      gshscene_face_info(face, &info) != GSHSCENE_OK ||
      gshscene_face_binding(face, &advances->provider, &advances->context) !=
          GSHSCENE_OK ||
      !advances->provider->glyph_device_path ||
      gshscene_glyph_scale(1000, info.upem, &advances->request.scale) !=
          GSHSCENE_OK) {
    return;
  }
  advances->upem = info.upem;
  /* At a thousand pixels to the em, a pixel is a thousandth. */
  advances->request.ppem = 1000;
  advances->request.hint_mode = GSHSCENE_HINT_NONE;
  if (gshgeom_device_path_create(NULL, NULL, &advances->path) != GSHGEOM_OK) {
    advances->path = NULL;
  }
}

/* The text of a run that is drawn as outlines, or not at all, as glyphs that
 * draw nothing where its own glyphs stand, so that it can be found and
 * copied. */
/* The size text is set at to stand over a run of outlines, which states
 * none: the tallest of its outlines; 0 where they have no height. */
static double outline_size(const GSHSCENE_Glyph_Run * glyphs) {
  double size = 0;
  for (size_t i = 0; i < glyphs->glyph_count; i++) {
    const GSHGEOM_Path * path =
        gshscene_resource_path(glyphs->glyphs[i].outline);
    GSHGEOM_Bounds bounds;
    if (path &&
        gshgeom_path_bounds(path, &bounds) == GSHGEOM_OK) {
      size = gmath_fmax(size, bounds.max.y - bounds.min.y);
    }
  }
  return size;
}

/* An outline's width in thousandths of `size`. */
static double outline_advance(const GSHSCENE_Glyph * glyph, double size) {
  const GSHGEOM_Path * path = gshscene_resource_path(glyph->outline);
  GSHGEOM_Bounds bounds;
  return path &&
          gshgeom_path_bounds(path, &bounds) == GSHGEOM_OK
      ? (bounds.max.x - bounds.min.x) / size * 1000
      : 0;
}

static GSHSCENE_Result text_over(Gpdfw_Run * run, const GSHSCENE_Item * item,
    const GSHGEOM_Map * map, bool * written) {
  GSHSCENE_Glyph_Run glyphs;
  GSHSCENE_Run_Text text;
  *written = false;
  if (!item->text ||
      gshscene_resource_kind(item->resource) != GSHSCENE_RESOURCE_GLYPH_RUN ||
      gshscene_resource_glyph_run(item->resource, &glyphs) != GSHSCENE_OK ||
      gshscene_resource_run_text(item->text, &text) != GSHSCENE_OK ||
      text.cluster_count != glyphs.glyph_count || !text.length) {
    return GSHSCENE_OK;
  }
  const bool faced = glyphs.source == GSHSCENE_GLYPHS_FROM_FONT;
  const double size = faced ? glyphs.size : outline_size(&glyphs);
  if (!(size > 0.0)) {
    return GSHSCENE_OK;
  }
  GSHSCENE_Result result = GSHSCENE_OK;
  bool ordered = true;
  for (size_t i = 1; i < glyphs.glyph_count; i++) {
    ordered = ordered && text.clusters[i] >= text.clusters[i - 1];
  }
  gpdfw_text(content(run), "q\n");
  gpdfw_matrix(content(run), map);
  gpdfw_text(content(run), "BT\n3 Tr\n");
  Advances advances;
  memset(&advances, 0, sizeof advances);
  if (faced) {
    advances_open(&advances, glyphs.face);
  }
  uint32_t set = 0;
  for (size_t i = 0; result == GSHSCENE_OK && i < glyphs.glyph_count; i++) {
    const uint32_t start = text.clusters[i];
    if (i && text.clusters[i - 1] == start) {
      continue;
    }
    size_t end = text.length;
    size_t next = i + 1;
    while (next < glyphs.glyph_count && text.clusters[next] == start) {
      next++;
    }
    bool said = false;
    if (ordered) {
      end = next < glyphs.glyph_count ? text.clusters[next] : text.length;
    } else {
      for (size_t j = 0; j < glyphs.glyph_count; j++) {
        said = said || (j < i && text.clusters[j] == start);
        if (text.clusters[j] > start && text.clusters[j] < end) {
          end = text.clusters[j];
        }
      }
    }
    /* As wide as its glyphs, so that a reader sees a space where the page
     * leaves one, and never wider than the way to what follows. */
    double width = 0;
    for (size_t j = i; j < next; j++) {
      width += faced ? advance_of(&advances, glyphs.glyphs[j].id)
                     : outline_advance(&glyphs.glyphs[j], size);
    }
    if (next < glyphs.glyph_count &&
        glyphs.glyphs[next].y == glyphs.glyphs[i].y &&
        glyphs.glyphs[next].x > glyphs.glyphs[i].x) {
      const double room =
          (glyphs.glyphs[next].x - glyphs.glyphs[i].x) / size * 1000;
      /* The face may say less than the page's own widths did, so only a gap
       * as wide as a space is one. */
      width = width > 0 && width + 150 < room ? width : room;
    }
    else if (!(width > 0)) {
      width = 500;
    }
    size_t at = start;
    while (result == GSHSCENE_OK && !said && at < end) {
      uint32_t index = 0;
      uint8_t code = 0;
      const bool first = at == start;
      result = gpdfw_blank_code(run->document, text.text, &at, end,
          first ? width : 0, &index, &code);
      if (result == GSHSCENE_OK) {
        result = set_add(run, &top(run)->fonts, index);
      }
      if (result != GSHSCENE_OK) {
        break;
      }
      char operand[24];
      if (index != set) {
        set = index;
        snprintf(operand, sizeof operand, "/F%u ", (unsigned)index);
        gpdfw_text(content(run), operand);
        gpdfw_number(content(run), size, 6);
        gpdfw_text(content(run), "Tf\n");
      }
      gpdfw_text(content(run), "1 0 0 -1 ");
      gpdfw_number(content(run), glyphs.glyphs[i].x, 6);
      gpdfw_number(content(run), glyphs.glyphs[i].y, 6);
      snprintf(operand, sizeof operand, "Tm <%02X> Tj\n", (unsigned)code);
      gpdfw_text(content(run), operand);
      *written = true;
    }
  }
  gpdfw_text(content(run), "ET\nQ\n");
  gshgeom_device_path_destroy(advances.path);
  return result;
}
static GSHSCENE_Result pattern_of(Gpdfw_Run * run,
    const GSHSCENE_Paint * paint, const GSHGEOM_Map * map, double alpha[4],
    Shade * out);

/* PDF has lines and cubics only: say so of a path with a conic or an
 * elliptical arc, which was written as cubics within the tolerance. */
static GSHSCENE_Result report_curves(Gpdfw_Run * run,
    const GSHGEOM_Path * path, const size_t * chain, size_t count) {
  const size_t elements = path ? gshgeom_path_element_count(path) : 0;
  for (size_t i = 0; i < elements; i++) {
    GSHGEOM_Element element;
    /* An arc is not read as an element: it is refused as unsupported. */
    const GSHGEOM_Result read = gshgeom_path_element(path, i, &element);
    if (read == GSHGEOM_ERR_UNSUPPORTED ||
        (read == GSHGEOM_OK &&
            (element.verb == GSHGEOM_VERB_RATIONAL_QUADRATIC ||
                element.verb == GSHGEOM_VERB_RATIONAL_CUBIC))) {
      return gshscene_job_report(run->job, GSHSCENE_ENTRY_APPROXIMATED,
          GSHSCENE_REASON_CURVE_AS_CUBIC, chain, count);
    }
  }
  return GSHSCENE_OK;
}

static GSHSCENE_Result fill_unit(Gpdfw_Run * run, const GSHSCENE_Item * item,
    const size_t * chain, size_t count) {
  if (gshscene_paint_notice(
          item, run->maps, count - 1, &gshscene_job_request(run->job)->target->map)) {
    return GSHSCENE_OK;
  }
  const bool gradient = item->paint.kind == GSHSCENE_PAINT_GRADIENT ||
      item->paint.kind == GSHSCENE_PAINT_MESH;
  const bool image = item->paint.kind == GSHSCENE_PAINT_IMAGE;
  const bool pattern = item->paint.kind == GSHSCENE_PAINT_PATTERN;
  const bool shaded = gradient || image || pattern;
  if (!solid(&item->paint) && !shaded) {
    return refuse_here(run, item, chain, count, paint_reason(&item->paint));
  }
  double rgba[4] = {0, 0, 0, item->paint.rgba[3]};
  Shade shade = {0};
  GSHSCENE_Result result = GSHSCENE_OK;
  if (gradient) {
    const GSHGEOM_Path * region = NULL;
    GSHGEOM_Path * made = NULL;
    result = outline_of(run, item->resource, &region, &made);
    if (result == GSHSCENE_OK) {
      result = shading_of(run, &item->paint, region, 0, &shade);
    }
    gshgeom_path_destroy(made);
  }
  else if (!image && !pattern) {
    result = paint_rgba(run, &item->paint, rgba);
  }
  if (result != GSHSCENE_OK) {
    return result == GSHSCENE_ERR_OOM
        ? result
        : refuse_here(run, item, chain, count,
              gradient ? paint_reason(&item->paint)
                       : GSHSCENE_REASON_PALETTE_ENTRY);
  }
  GSHGEOM_Map map;
  const GSHGEOM_Path * path = NULL;
  GSHGEOM_Path * owned = NULL;
  bool written = false;
  result = unit_map(run, item, count, &map);
  if (result == GSHSCENE_OK && image) {
    result = outline_of(run, item->resource, &path, &owned);
    if (result == GSHSCENE_OK) {
      result = image_of(run, &item->paint, path, 0, rgba, &shade);
    }
    if (result == GSHSCENE_ERR_REFUSED) {
      gshgeom_path_destroy(owned);
      return refuse_here(run, item, chain, count, GSHSCENE_REASON_IMAGE);
    }
  }
  if (result == GSHSCENE_OK && pattern) {
    result = pattern_of(run, &item->paint, &map, rgba, &shade);
    if (result == GSHSCENE_ERR_REFUSED) {
      return refuse_here(run, item, chain, count, GSHSCENE_REASON_PATTERN);
    }
  }
  if (result == GSHSCENE_OK && !shaded) {
    result = fill_text(run, item, &map, rgba, &written);
  }
  bool covered = false;
  if (result == GSHSCENE_OK && !written) {
    result = text_over(run, item, &map, &covered);
  }
  /* Outlines that paint nothing are not wanted beside the text. */
  written = written || (covered && rgba[3] <= 0.0);
  if (result == GSHSCENE_OK && !written && !path) {
    result = outline_of(run, item->resource, &path, &owned);
  }
  if (result == GSHSCENE_OK && !written) {
    result = fill_path(run, path, &map, item->fill_rule, rgba,
        shaded ? &shade : NULL, &map);
  }
  if (result == GSHSCENE_OK) {
    result = report_curves(run, path, chain, count);
  }
  gshgeom_path_destroy(owned);
  if (result == GSHSCENE_ERR_REFUSED || result == GSHSCENE_ERR_LIMIT) {
    return refuse_here(run, item, chain, count,
        result == GSHSCENE_ERR_LIMIT ? GSHSCENE_REASON_RESOURCE_LIMIT
                                     : GSHSCENE_REASON_REGION);
  }
  return result;
}

static GSHSCENE_Result clip_unit(Gpdfw_Run * run, const GSHSCENE_Item * item,
    const size_t * chain, size_t count) {
  GSHGEOM_Map map;
  const GSHGEOM_Path * path = NULL;
  GSHGEOM_Path * owned = NULL;
  GSHSCENE_Result result = unit_map(run, item, count, &map);
  if (result == GSHSCENE_OK) {
    result = outline_of(run, item->resource, &path, &owned);
  }
  if (result == GSHSCENE_OK) {
    gpdfw_text(content(run), "q\n");
    if (gshgeom_path_element_count(path) == 0) {
      gpdfw_text(content(run), "0 0 0 0 re\n");
    } else {
      result = write_path(run, path, &map, 1, NULL);
    }
    gpdfw_text(content(run),
        item->fill_rule == GSHGEOM_FILL_EVEN_ODD ? "W* n\n" : "W n\n");
  }
  if (result == GSHSCENE_OK) {
    result = report_curves(run, path, chain, count);
  }
  gshgeom_path_destroy(owned);
  if (result == GSHSCENE_ERR_REFUSED || result == GSHSCENE_ERR_LIMIT) {
    return refuse_here(run, item, chain, count,
        result == GSHSCENE_ERR_LIMIT ? GSHSCENE_REASON_RESOURCE_LIMIT
                                     : GSHSCENE_REASON_REGION);
  }
  return result;
}

/* ---- Strokes ----------------------------------------------------------- */

/* Whether a subpath that draws something never leaves its start. */
static int has_dot(Gpdfw_Run * run, const GSHGEOM_Path * given) {
  /* With its arcs as curves, every element can be read.  A path that cannot
   * be lowered is expanded, which says why. */
  GSHGEOM_Path * path = NULL;
  if (gshgeom_path_lower_arcs(given, &run->sink->allocator, NULL, &path) !=
      GSHGEOM_OK) {
    return 1;
  }
  size_t count = gshgeom_path_element_count(path);
  GSHGEOM_Point start = {0, 0, 0};
  int draws = 0;
  int extent = 0;
  int dot = 0;
  for (size_t i = 0; i <= count; i++) {
    GSHGEOM_Element element;
    int have = i < count && gshgeom_path_element(path, i, &element) == GSHGEOM_OK;
    if (!have || element.verb == GSHGEOM_VERB_MOVE) {
      dot = dot || (draws && !extent);
      if (!have) {
        break;
      }
      start = element.curve.p[0];
      draws = 0;
      extent = 0;
      continue;
    }
    draws = 1;
    int points = element.verb == GSHGEOM_VERB_CUBIC ? 4 : 2;
    for (int k = 1; k < points; k++) {
      extent = extent || element.curve.p[k].x != start.x ||
          element.curve.p[k].y != start.y;
    }
  }
  gshgeom_path_destroy(path);
  return dot;
}

/* A lowered path's subpaths as PDF must be given them to draw what the style
 * says: a subpath of zero length is left out, or written as the one-point line
 * that PDF draws as a dot with a round cap. */
static void write_centerline(Gpdfw_Run * run, const GSHGEOM_Path * path,
    const GSHGEOM_Map * map, int dots) {
  size_t count = gshgeom_path_element_count(path);
  GSHGEOM_Path * one = NULL;
  size_t first = 0;
  while (first < count) {
    size_t end = first + 1;
    GSHGEOM_Element element;
    while (end < count) {
      if (gshgeom_path_element(path, end, &element) != GSHGEOM_OK ||
          element.verb == GSHGEOM_VERB_MOVE) {
        break;
      }
      end++;
    }
    GSHGEOM_Element move;
    if (gshgeom_path_element(path, first, &move) != GSHGEOM_OK) {
      content(run)->failed = GSHSCENE_ERR_INTERNAL;
      break;
    }
    int extent = 0;
    int draws = 0;
    for (size_t i = first + 1; i < end; i++) {
      if (gshgeom_path_element(path, i, &element) != GSHGEOM_OK) {
        continue;
      }
      draws = 1;
      int points = element.verb == GSHGEOM_VERB_CUBIC ? 4 : 2;
      for (int k = 1; k < points; k++) {
        extent = extent || element.curve.p[k].x != move.curve.p[0].x ||
            element.curve.p[k].y != move.curve.p[0].y;
      }
    }
    if (extent) {
      if (gshgeom_path_create(&run->sink->allocator, NULL, 2, &one) !=
          GSHGEOM_OK) {
        content(run)->failed = GSHSCENE_ERR_OOM;
        break;
      }
      GSHGEOM_Result made = gshgeom_path_move_to(one, move.curve.p[0]);
      for (size_t i = first + 1; i < end && made == GSHGEOM_OK; i++) {
        if (gshgeom_path_element(path, i, &element) != GSHGEOM_OK) {
          continue;
        }
        if (element.verb == GSHGEOM_VERB_LINE) {
          made = gshgeom_path_line_to(one, element.curve.p[1]);
        } else if (element.verb == GSHGEOM_VERB_CUBIC) {
          made = gshgeom_path_cubic_to(
              one, element.curve.p[1], element.curve.p[2], element.curve.p[3]);
        } else {
          made = gshgeom_path_close(one);
        }
      }
      if (made != GSHGEOM_OK) {
        content(run)->failed = geometry(made);
      } else {
        gpdfw_path(content(run), one, map);
      }
      gshgeom_path_destroy(one);
      one = NULL;
    } else if (draws && dots) {
      GSHGEOM_Point p = move.curve.p[0];
      if (map && gshgeom_map_apply_point(map, p, &p) != GSHGEOM_OK) {
        content(run)->failed = GSHSCENE_ERR_LIMIT;
        break;
      }
      for (int i = 0; i < 2; i++) {
        gpdfw_number(content(run), p.x, 6);
        gpdfw_number(content(run), p.y, 6);
        gpdfw_text(content(run), i == 0 ? "m\n" : "l\n");
      }
    }
    first = end;
  }
}

/* The stroke as PDF's own operators. */
static GSHSCENE_Result stroke_native(Gpdfw_Run * run,
    const GSHSCENE_Stroke_Style * style, const GSHGEOM_Path * path,
    const GSHGEOM_Map * map, const double rgba[4]) {
  int device = style->width_space == GSHSCENE_STROKE_WIDTH_DEVICE;
  double scale = device
      ? gshscene_stroke_pixel_size(gshscene_job_request(run->job)->target->unit)
      : 1.0;
  GSHGEOM_Path * lowered = NULL;
  GSHSCENE_Result result = write_path(run, path, map, 0, &lowered);
  if (result != GSHSCENE_OK) {
    return result;
  }
  gpdfw_text(content(run), "q\n");
  if (rgba[3] < 1.0) {
    result = use_state(
        run, rgba[3], rgba[3], GSHSCENE_COMPOSITE_SRC_OVER, 0, NULL);
  }
  if (result == GSHSCENE_OK) {
    static const char * const caps[3] = {"0 J\n", "1 J\n", "2 J\n"};
    static const char * const joins[3] = {"0 j\n", "1 j\n", "2 j\n"};
    write_color(run, rgba, "RG\n");
    if (!device) {
      gpdfw_matrix(content(run), map);
    }
    gpdfw_number(content(run), style->width * scale, 6);
    gpdfw_text(content(run), "w\n");
    gpdfw_text(content(run), caps[style->cap]);
    gpdfw_text(content(run), joins[style->join]);
    gpdfw_number(content(run), style->miter_limit, 6);
    gpdfw_text(content(run), "M\n");
    if (style->dash_count) {
      double period = 0.0;
      gpdfw_text(content(run), "[");
      for (size_t i = 0; i < style->dash_count; i++) {
        gpdfw_number(content(run), style->dashes[i] * scale, 6);
        period += style->dashes[i];
      }
      if (style->dash_count % 2) {
        period *= 2.0;
      }
      /* PDF takes no negative phase. */
      double phase = gmath_fmod(style->dash_offset, period);
      if (phase < 0.0) {
        phase += period;
      }
      gpdfw_text(content(run), "] ");
      gpdfw_number(content(run), phase * scale, 6);
      gpdfw_text(content(run), "d\n");
    }
    int dots = style->degenerate == GSHSCENE_STROKE_DEGENERATE_DRAW &&
        style->cap == GSHSCENE_STROKE_CAP_ROUND;
    write_centerline(run, lowered, device ? map : NULL, dots);
    gpdfw_text(content(run), "S\n");
  }
  gpdfw_text(content(run), "Q\n");
  gshgeom_path_destroy(lowered);
  return result;
}

/* The stroke as the filled outline of its region. */
static GSHSCENE_Result stroke_outline(Gpdfw_Run * run,
    const GSHSCENE_Item * item, const GSHGEOM_Path * path,
    const GSHGEOM_Map * map, const double rgba[4], const Shade * shade,
    size_t count) {
  GSHGEOM_Stroke stroke;
  GSHSCENE_Result result =
      gshscene_resource_stroke_geometry(item->style, &stroke);
  if (result != GSHSCENE_OK) {
    return result;
  }
  double * dashes = NULL;
  if (stroke.width_space == GSHGEOM_STROKE_WIDTH_DEVICE) {
    double pixel = gshscene_stroke_pixel_size(
        gshscene_job_request(run->job)->target->unit);
    stroke.width *= pixel;
    stroke.dash_offset *= pixel;
    if (stroke.dash_count) {
      dashes = run->sink->allocator.malloc_fn(
          run->sink->allocator.ctx, stroke.dash_count * sizeof *dashes);
      if (!dashes) {
        return GSHSCENE_ERR_OOM;
      }
      for (size_t i = 0; i < stroke.dash_count; i++) {
        dashes[i] = stroke.dashes[i] * pixel;
      }
      stroke.dashes = dashes;
    }
  }
  double tolerance = run->sink->config.tolerance / top(run)->scaling;
  tolerance = tolerance < GSHGEOM_STROKE_CURVES_MIN_TOLERANCE
      ? GSHGEOM_STROKE_CURVES_MIN_TOLERANCE
      : tolerance > GSHGEOM_STROKE_CURVES_MAX_TOLERANCE
      ? GSHGEOM_STROKE_CURVES_MAX_TOLERANCE
      : tolerance;
  GSHGEOM_Stroke_Curves * outline = NULL;
  result = geometry(gshgeom_stroke_curves_expand(path, &stroke, map, tolerance,
      GSHGEOM_STROKE_CURVES_CUBIC, &run->sink->allocator, NULL, &outline));
  if (dashes) {
    run->sink->allocator.free_fn(run->sink->allocator.ctx, dashes);
  }
  if (result != GSHSCENE_OK) {
    return result;
  }
  const GSHGEOM_Path * body = gshgeom_stroke_curves_body(outline);
  const GSHGEOM_Path * aligned = gshgeom_stroke_curves_aligned(outline);
  const GSHGEOM_Path * clip = gshgeom_stroke_curves_clip(outline);
  int drawn = gshgeom_stroke_curves_status(outline) == GSHGEOM_STROKE_DRAWN;
  int complement = gshgeom_stroke_curves_clip_complement(outline);
  GSHGEOM_Fill_Rule rule = gshgeom_stroke_curves_clip_rule(outline);
  if (!drawn) {
    gshgeom_stroke_curves_destroy(outline);
    return GSHSCENE_OK;
  }
  int clipped = aligned && clip && gshgeom_path_element_count(aligned);
  if (clipped && shade && shade->soft) {
    /* Two parts of one region, each with the mask, would fall twice. */
    gshgeom_stroke_curves_destroy(outline);
    return GSHSCENE_ERR_REFUSED;
  }
  if (clipped && complement && rule != GSHGEOM_FILL_EVEN_ODD) {
    /* PDF clips to the inside of a path, and outside of it is stated only by
     * even-odd. */
    gshgeom_stroke_curves_destroy(outline);
    return GSHSCENE_ERR_REFUSED;
  }

  double paint[4] = {rgba[0], rgba[1], rgba[2], rgba[3]};
  int grouped = clipped && paint[3] < 1.0;
  if (grouped) {
    /* The two parts are one region: a translucent paint must not fall twice
     * where they meet. */
    result = frame_push(run, count, top(run)->base);
    if (result == GSHSCENE_OK) {
      Gpdfw_Frame * frame = top(run);
      frame->scaling = run->frames[run->frame_count - 2].scaling;
      frame->opacity = paint[3];
      frame->composite = GSHSCENE_COMPOSITE_SRC_OVER;
      frame->isolated = 1;
      paint[3] = 1.0;
    }
  }
  GSHGEOM_Map identity = run->identity;
  if (result == GSHSCENE_OK && body) {
    result = fill_path(
        run, body, &identity, GSHGEOM_FILL_NONZERO, paint, shade, map);
  }
  if (result == GSHSCENE_OK && clipped) {
    gpdfw_text(content(run), "q\n");
    if (complement) {
      gpdfw_text(content(run), "-4000000 -4000000 8000000 8000000 re\n");
    }
    result = write_path(run, clip, &identity, 0, NULL);
    gpdfw_text(content(run),
        rule == GSHGEOM_FILL_EVEN_ODD ? "W* n\n" : "W n\n");
    if (result == GSHSCENE_OK) {
      result = fill_path(run, aligned, &identity, GSHGEOM_FILL_NONZERO, paint,
          shade, map);
    }
    gpdfw_text(content(run), "Q\n");
  }
  if (result == GSHSCENE_OK && grouped) {
    result = close_group(run);
  }
  gshgeom_stroke_curves_destroy(outline);
  return result;
}

static GSHSCENE_Result stroke_unit(Gpdfw_Run * run, const GSHSCENE_Item * item,
    const size_t * chain, size_t count) {
  const GSHGEOM_Map * target = &gshscene_job_request(run->job)->target->map;
  if (gshscene_stroke_notice(item, run->maps, count - 1, target)) {
    return GSHSCENE_OK;
  }
  const bool pattern = item->paint.kind == GSHSCENE_PAINT_PATTERN;
  const bool image = item->paint.kind == GSHSCENE_PAINT_IMAGE;
  const bool shaded = item->paint.kind == GSHSCENE_PAINT_GRADIENT ||
      item->paint.kind == GSHSCENE_PAINT_MESH || pattern || image;
  if (!solid(&item->paint) && !shaded) {
    return refuse_here(run, item, chain, count, paint_reason(&item->paint));
  }
  double rgba[4] = {0, 0, 0, item->paint.rgba[3]};
  Shade shade = {0};
  GSHSCENE_Result result = shaded ? GSHSCENE_OK
                                  : paint_rgba(run, &item->paint, rgba);
  if (result != GSHSCENE_OK) {
    return result == GSHSCENE_ERR_OOM
        ? result
        : refuse_here(run, item, chain, count,
              shaded ? paint_reason(&item->paint)
                     : GSHSCENE_REASON_PALETTE_ENTRY);
  }
  GSHSCENE_Stroke_Style style;
  result = gshscene_resource_stroke_style(item->style, &style);
  GSHGEOM_Map map;
  const GSHGEOM_Path * path = NULL;
  GSHGEOM_Path * owned = NULL;
  if (result == GSHSCENE_OK) {
    result = unit_map(run, item, count, &map);
  }
  if (result == GSHSCENE_OK && pattern) {
    result = pattern_of(run, &item->paint, &map, rgba, &shade);
    if (result == GSHSCENE_ERR_REFUSED) {
      return refuse_here(run, item, chain, count, GSHSCENE_REASON_PATTERN);
    }
  }
  if (result == GSHSCENE_OK) {
    result = outline_of(run, item->resource, &path, &owned);
  }
  if (result == GSHSCENE_OK && shaded && !pattern) {
    /* A miter reaches this far from the path; a width in device units is
     * not measured here. */
    const double margin = style.width_space == GSHSCENE_STROKE_WIDTH_DEVICE
        ? -1
        : style.width * (style.miter_limit + 1);
    result = image
        ? image_of(run, &item->paint, path, margin, rgba, &shade)
        : shading_of(run, &item->paint, path, margin, &shade);
    if (result == GSHSCENE_ERR_REFUSED) {
      gshgeom_path_destroy(owned);
      return refuse_here(
          run, item, chain, count, paint_reason(&item->paint));
    }
  }
  if (result == GSHSCENE_OK) {
    uint32_t required =
        gshscene_stroke_required(item, run->maps, count - 1, target);
    int expand = (required & ~gshscene_job_caps(run->job)->stroke_native) != 0;
    /* PDF draws a subpath of zero length only as a round dot, and not
     * through dashes. */
    /* A shading is put on through a clip, which takes the outline. */
    expand = expand || shaded;
    if (!expand && style.degenerate == GSHSCENE_STROKE_DEGENERATE_DRAW &&
        (style.cap == GSHSCENE_STROKE_CAP_SQUARE || style.dash_count)) {
      expand = has_dot(run, path);
    }
    result = expand
        ? stroke_outline(run, item, path, &map, rgba,
              shaded ? &shade : NULL, count)
        : stroke_native(run, &style, path, &map, rgba);
  }
  if (result == GSHSCENE_OK) {
    result = report_curves(run, path, chain, count);
  }
  gshgeom_path_destroy(owned);
  if (result == GSHSCENE_ERR_REFUSED || result == GSHSCENE_ERR_LIMIT) {
    return refuse_here(run, item, chain, count,
        result == GSHSCENE_ERR_LIMIT ? GSHSCENE_REASON_RESOURCE_LIMIT
                                     : GSHSCENE_REASON_STROKE_STYLE);
  }
  return result;
}

/* ---- Instances --------------------------------------------------------- */

/* Whether a picture's content is the same wherever it is placed.  A width in
 * device units is not: a form's matrix would scale it. */
static int reusable(const GSHSCENE_List * list, int tagged) {
  size_t count = gshscene_list_count(list);
  for (size_t i = 0; i < count; i++) {
    const GSHSCENE_Item * item = NULL;
    if (gshscene_list_item(list, i, &item) != GSHSCENE_OK) {
      return 0;
    }
    /* Content of its own is marked where it is painted, each time. */
    if (tagged && item->kind != GSHSCENE_ITEM_CLIP_POP &&
        item->kind != GSHSCENE_ITEM_GROUP_POP && item->tag) {
      return 0;
    }
    if (item->kind == GSHSCENE_ITEM_STROKE) {
      GSHSCENE_Stroke_Style style;
      if (gshscene_resource_stroke_style(item->style, &style) != GSHSCENE_OK ||
          style.width_space == GSHSCENE_STROKE_WIDTH_DEVICE) {
        return 0;
      }
    } else if (item->kind == GSHSCENE_ITEM_INSTANCE) {
      const GSHSCENE_List * picture =
          gshscene_resource_picture(item->resource);
      if (!picture || !reusable(picture, tagged)) {
        return 0;
      }
    }
  }
  return 1;
}

static GSHSCENE_Result instance_unit(
    Gpdfw_Run * run, const GSHSCENE_Item * item, size_t count) {
  const GSHSCENE_List * picture = gshscene_resource_picture(item->resource);
  if (!picture ||
      !reusable(picture, gpdfw_structure_count(run->document) != 0)) {
    return GSHSCENE_OK; /* The walk goes in, and writes it in place. */
  }
  GSHGEOM_Map placement;
  GSHSCENE_Result result = unit_map(run, item, count, &placement);
  if (result != GSHSCENE_OK) {
    return result;
  }
  double scaling = stretch(&placement) * top(run)->scaling;
  if (!(scaling > 0.0)) {
    return GSHSCENE_OK;
  }
  /* The curves of a form are as fine as its largest placement so far needs, in
   * steps of a factor of four. */
  int scale = 0;
  for (double s = 1.0; s < scaling && scale < 32; s *= 4.0) {
    scale++;
  }
  const uint32_t tag = tag_of(run, item, count);
  uint64_t key = gshscene_resource_id(item->resource);
  for (size_t i = 0; i < run->form_count; i++) {
    if (run->forms[i].picture == key && run->forms[i].scale == scale) {
      result = mark_open(run, tag);
      if (result != GSHSCENE_OK) {
        return result;
      }
      gpdfw_text(content(run), "q\n");
      gpdfw_matrix(content(run), &placement);
      result = draw_form(run, i);
      gpdfw_text(content(run), "Q\n");
      mark_close(run);
      skip_begin(run, item, count);
      return result;
    }
  }
  result = frame_push(run, count, count);
  if (result != GSHSCENE_OK) {
    return result;
  }
  Gpdfw_Frame * frame = top(run);
  frame->is_form = 1;
  frame->picture = key;
  frame->scale = scale;
  frame->placement = placement;
  frame->scaling = scaling;
  frame->shared = gpdfw_structure_count(run->document) != 0;
  frame->draw_tag = tag;
  return GSHSCENE_OK;
}

/* ---- The caller's fallback --------------------------------------------- */

static double points_per_unit(uint32_t unit_of_target);

/* The inverse of an affine map of the plane; false where it flattens it. */
static bool inverted(const GSHGEOM_Map * map, double linear[4], double move[2]) {
  const double det =
      map->m[0][0] * map->m[1][1] - map->m[0][1] * map->m[1][0];
  if (!(det > 0 || det < 0)) {
    return false;
  }
  linear[0] = map->m[1][1] / det;
  linear[1] = -map->m[0][1] / det;
  linear[2] = -map->m[1][0] / det;
  linear[3] = map->m[0][0] / det;
  move[0] = -(linear[0] * map->t[0] + linear[1] * map->t[1]);
  move[1] = -(linear[2] * map->t[0] + linear[3] * map->t[1]);
  return true;
}

/* The tag of a group, or of the first tagged item in it. */
static uint32_t group_tag(
    const Gpdfw_Run * run, const GSHSCENE_Item * item, size_t count) {
  uint32_t tag = item->tag;
  const GSHSCENE_List * list = run->walk.lists[count - 1];
  size_t depth = 1;
  for (size_t i = run->walk.chain[count - 1] + 1; !tag && depth; i++) {
    const GSHSCENE_Item * inner = NULL;
    if (gshscene_list_item(list, i, &inner) != GSHSCENE_OK) {
      break;
    }
    if (inner->kind == GSHSCENE_ITEM_GROUP_PUSH ||
        inner->kind == GSHSCENE_ITEM_CLIP_PUSH) {
      depth++;
    }
    else if (inner->kind == GSHSCENE_ITEM_GROUP_POP ||
        inner->kind == GSHSCENE_ITEM_CLIP_POP) {
      depth--;
    }
    else {
      tag = inner->tag;
    }
  }
  return tag ? tag : tag_of(run, item, count);
}

/* Have the caller draw a unit this writer refuses, and place its picture.
 * `*drawn` is false where there is no fallback for it. */
static GSHSCENE_Result fall_back(Gpdfw_Run * run, const GSHSCENE_Item * item,
    const size_t * chain, size_t count, GSHSCENE_Reason reason, bool * drawn) {
  const Gpdfw_Config * config = &run->sink->config;
  *drawn = false;
  /* A tile's and a mask's own space has no page to take a picture of. */
  if (!config->fallback || run->tile_depth ||
      (item->kind != GSHSCENE_ITEM_FILL &&
          item->kind != GSHSCENE_ITEM_STROKE &&
          item->kind != GSHSCENE_ITEM_GROUP_PUSH)) {
    return GSHSCENE_OK;
  }
  const double unit_size =
      gpdfw_points_per_unit(gshscene_job_request(run->job)->target->unit);
  const double scale = config->fallback_resolution / 72.0 * unit_size;
  const double wide = config->width * scale, high = config->height * scale;
  if (!(wide > 0 && high > 0 && wide < GPDFW_MOST_PIXELS &&
          high < GPDFW_MOST_PIXELS)) {
    return GSHSCENE_OK;
  }
  GPDFSCENE_Fallback_Request request;
  memset(&request, 0, sizeof request);
  request.width = (uint32_t)wide + ((double)(uint32_t)wide < wide);
  request.height = (uint32_t)high + ((double)(uint32_t)high < high);
  request.reason = reason;
  if ((uint64_t)request.width * request.height > GPDFW_MOST_PIXELS) {
    return GSHSCENE_OK;
  }
  /* The list the unit is in, to the page; then the page to pixels. */
  GSHGEOM_Map placed;
  GSHSCENE_Result result = geometry(gshgeom_map_compose_chain(
      run->maps, count - 1, &run->target_map, &placed));
  if (result != GSHSCENE_OK) {
    return result;
  }
  const double to_pixels[4] = {placed.m[0][0] * scale, placed.m[0][1] * scale,
      placed.m[1][0] * scale, placed.m[1][1] * scale};
  const double offset[2] = {placed.t[0] * scale, placed.t[1] * scale};
  result = geometry(
      gshgeom_map_from_matrix(2, to_pixels, offset, &request.map));
  if (result != GSHSCENE_OK) {
    return result;
  }
  /* Inside a picture, content is in the picture's units. */
  size_t base = 0;
  for (size_t i = run->frame_count; i > 0; i--) {
    if (run->frames[i - 1].is_form) {
      base = run->frames[i - 1].base;
      break;
    }
  }
  double back[4] = {1, 0, 0, 1}, away[2] = {0, 0};
  if (base) {
    GSHGEOM_Map outer;
    result = geometry(gshgeom_map_compose_chain(
        run->maps, base, &run->target_map, &outer));
    if (result != GSHSCENE_OK || !inverted(&outer, back, away)) {
      return result;
    }
  }
  GPDF_Ref image = {0, 0};
  uint32_t window[4];
  result = gpdfw_fallback_image(run->document, &run->sink->allocator, config,
      run->walk.lists[count - 1], run->walk.chain[count - 1],
      &run->foreground, run->palette, &request, &image, window, drawn);
  if (result != GSHSCENE_OK || !*drawn) {
    return result;
  }
  result = gshscene_job_report(
      run->job, GSHSCENE_ENTRY_APPROXIMATED, reason, chain, count);
  if (result == GSHSCENE_OK && window[2] > window[0]) {
    Gpdfw_Form * grown = grow(run, run->forms, run->form_count,
        &run->form_capacity, sizeof *grown);
    if (!grown) {
      return GSHSCENE_ERR_OOM;
    }
    run->forms = grown;
    Gpdfw_Form * form = &run->forms[run->form_count];
    memset(form, 0, sizeof *form);
    form->ref = image;
    run->transparency = 1;
    /* The image's unit square, its first row at its top, over its pixels. */
    const double left = window[0] / scale, top_of = window[1] / scale;
    const double w = (window[2] - window[0]) / scale;
    const double h = (window[3] - window[1]) / scale;
    const double linear[4] = {
        back[0] * w, back[1] * -h, back[2] * w, back[3] * -h};
    const double move[2] = {
        back[0] * left + back[1] * (top_of + h) + away[0],
        back[2] * left + back[3] * (top_of + h) + away[1]};
    GSHGEOM_Map square;
    result = geometry(gshgeom_map_from_matrix(2, linear, move, &square));
    /* A group's picture is content of the first element drawn in it. */
    if (result == GSHSCENE_OK && item->kind == GSHSCENE_ITEM_GROUP_PUSH) {
      result = mark_open(run, group_tag(run, item, count));
    }
    if (result == GSHSCENE_OK) {
      gpdfw_text(content(run), "q\n");
      if (item->kind == GSHSCENE_ITEM_GROUP_PUSH &&
          (item->group.opacity < 1 ||
              item->group.composite != GSHSCENE_COMPOSITE_SRC_OVER)) {
        result = use_state(run, item->group.opacity, item->group.opacity,
            item->group.composite, 0, NULL);
      }
      if (result == GSHSCENE_OK) {
        gpdfw_matrix(content(run), &square);
        result = draw_form(run, run->form_count++);
      }
      gpdfw_text(content(run), "Q\n");
      if (item->kind == GSHSCENE_ITEM_GROUP_PUSH) {
        mark_close(run);
      }
    }
  }
  if (result == GSHSCENE_OK) {
    /* The picture is of this placement, so no other may share it. */
    for (size_t i = 0; i < run->frame_count; i++) {
      run->frames[i].picture = 0;
    }
    skip_begin(run, item, count);
  }
  return result;
}

/* ---- The walk ---------------------------------------------------------- */

static GSHSCENE_Result mask_of(Gpdfw_Run * run, const GSHSCENE_Item * item,
    size_t count, size_t * out);

/* Report a unit that was drawn without some of its glyphs.  Nothing is
 * skipped: what could be drawn has been. */
static GSHSCENE_Result report_lost(Gpdfw_Run * run, GSHSCENE_Result result,
    const size_t * chain, size_t count) {
  const bool lost = run->lost;
  run->lost = false;
  if (result != GSHSCENE_OK || !lost) {
    return result;
  }
  if (run->tile_depth) {
    run->tile_refused = true;
    return GSHSCENE_OK;
  }
  result = gshscene_job_report(
      run->job, GSHSCENE_ENTRY_REFUSED, run->lost_glyph, chain, count);
  if (result == GSHSCENE_OK &&
      (gshscene_job_request(run->job)->flags & GSHSCENE_RENDER_STRICT)) {
    memcpy(run->stop, chain, count * sizeof *chain);
    run->stop_count = count;
    result = GSHSCENE_ERR_REFUSED;
  }
  return result;
}

/* What a page written as a picture keeps of an item: its text, unseen, and for
 * content of an element that has none, its place. */
static GSHSCENE_Result unseen_unit(
    Gpdfw_Run * run, const GSHSCENE_Item * item, size_t count) {
  if (item->kind != GSHSCENE_ITEM_FILL && item->kind != GSHSCENE_ITEM_STROKE) {
    return GSHSCENE_OK;
  }
  GSHSCENE_Result result = instance_maps(run, count);
  const uint32_t tag = tag_of(run, item, count);
  if (result == GSHSCENE_OK) {
    result = mark_open(run, tag);
  }
  GSHGEOM_Map map;
  if (result == GSHSCENE_OK) {
    result = unit_map(run, item, count, &map);
  }
  bool written = false;
  const double black[4] = {0, 0, 0, 1};
  if (result == GSHSCENE_OK && item->kind == GSHSCENE_ITEM_FILL) {
    result = fill_text(run, item, &map, black, &written);
  }
  if (result == GSHSCENE_OK && !written) {
    result = text_over(run, item, &map, &written);
  }
  if (result == GSHSCENE_OK && !written && tag) {
    const GSHGEOM_Path * path = NULL;
    GSHGEOM_Path * owned = NULL;
    GSHGEOM_Bounds bounds;
    if (outline_of(run, item->resource, &path, &owned) == GSHSCENE_OK &&
        gshgeom_path_bounds(path, &bounds) == GSHGEOM_OK) {
      gpdfw_text(content(run), "q\n");
      gpdfw_matrix(content(run), &map);
      gpdfw_number(content(run), bounds.min.x, 6);
      gpdfw_number(content(run), bounds.min.y, 6);
      gpdfw_number(content(run), bounds.max.x - bounds.min.x, 6);
      gpdfw_number(content(run), bounds.max.y - bounds.min.y, 6);
      gpdfw_text(content(run), "re n\nQ\n");
    }
    gshgeom_path_destroy(owned);
  }
  return result;
}

/* Draw the page as one picture, an artifact; what follows is then unseen. */
static GSHSCENE_Result picture_page(Gpdfw_Run * run) {
  Gpdfw_Config * config = &run->sink->config;
  const double scale = config->fallback_resolution / 72.0 *
      gpdfw_points_per_unit(gshscene_job_request(run->job)->target->unit);
  const double wide = config->width * scale, high = config->height * scale;
  GPDFSCENE_Fallback_Request request;
  memset(&request, 0, sizeof request);
  request.whole_page = true;
  GPDF_Ref image = {0, 0};
  bool drawn = false;
  GSHSCENE_Result result = GSHSCENE_OK;
  if (wide > 0 && high > 0 && wide < GPDFW_MOST_PIXELS &&
      high < GPDFW_MOST_PIXELS) {
    request.width = (uint32_t)wide + ((double)(uint32_t)wide < wide);
    request.height = (uint32_t)high + ((double)(uint32_t)high < high);
  }
  const double to_pixels[4] = {run->target_map.m[0][0] * scale,
      run->target_map.m[0][1] * scale, run->target_map.m[1][0] * scale,
      run->target_map.m[1][1] * scale};
  const double offset[2] = {
      run->target_map.t[0] * scale, run->target_map.t[1] * scale};
  if (request.width &&
      (uint64_t)request.width * request.height <= GPDFW_MOST_PIXELS) {
    result = geometry(
        gshgeom_map_from_matrix(2, to_pixels, offset, &request.map));
    if (result == GSHSCENE_OK) {
      result = gpdfw_fallback_page(run->document, &run->sink->allocator,
          config, gshscene_job_request(run->job)->list, &request, &image,
          &drawn);
    }
  }
  config->picture = drawn;
  if (result != GSHSCENE_OK || !drawn) {
    return result;
  }
  Gpdfw_Form * grown = grow(run, run->forms, run->form_count,
      &run->form_capacity, sizeof *grown);
  if (!grown) {
    return GSHSCENE_ERR_OOM;
  }
  run->forms = grown;
  memset(&run->forms[run->form_count], 0, sizeof *grown);
  run->forms[run->form_count].ref = image;
  /* The image's unit square, its first row at its top, over its pixels. */
  const double w = request.width / scale, h = request.height / scale;
  const double linear[4] = {w, 0, 0, -h};
  const double move[2] = {0, h};
  GSHGEOM_Map square;
  result = geometry(gshgeom_map_from_matrix(2, linear, move, &square));
  if (result == GSHSCENE_OK) {
    result = mark_open(run, 0);
  }
  if (result == GSHSCENE_OK) {
    gpdfw_text(content(run), "q\n");
    gpdfw_matrix(content(run), &square);
    result = draw_form(run, run->form_count++);
    gpdfw_text(content(run), "Q\n");
    mark_close(run);
  }
  run->unseen = true;
  return result;
}

static GSHSCENE_Result unit(Gpdfw_Run * run, const GSHSCENE_Item * item,
    const size_t * chain, size_t count) {
  /* A picture ends where the walk comes back out of it. */
  while (run->frame_count > 1 && top(run)->is_form && count <= top(run)->level) {
    GSHSCENE_Result result = close_picture(run);
    if (result != GSHSCENE_OK) {
      return result;
    }
  }
  if (skip_step(run, item, count)) {
    return GSHSCENE_OK;
  }
  GSHSCENE_Result result = instance_maps(run, count);
  if (result != GSHSCENE_OK) {
    return result;
  }
  GSHSCENE_Disposition disposition = gshscene_caps_disposition(
      gshscene_job_caps(run->job), item, run->maps, count - 1,
      &gshscene_job_request(run->job)->target->map,
      gshscene_job_target_space(run->job), run->palette);
  if (item->kind == GSHSCENE_ITEM_PLACEHOLDER) {
    return GSHSCENE_OK; /* The plan wrote the entry. */
  }
  if (disposition.entry_class == GSHSCENE_ENTRY_REFUSED) {
    skip_begin(run, item, count);
    return GSHSCENE_OK;
  }
  /* A sequence does not cross a change of clip or of group. */
  if (item->kind == GSHSCENE_ITEM_CLIP_PUSH ||
      item->kind == GSHSCENE_ITEM_CLIP_POP ||
      item->kind == GSHSCENE_ITEM_GROUP_PUSH ||
      item->kind == GSHSCENE_ITEM_GROUP_POP) {
    mark_close(run);
  }
  else if (item->kind == GSHSCENE_ITEM_FILL ||
      item->kind == GSHSCENE_ITEM_STROKE) {
    result = mark_open(run, tag_of(run, item, count));
    if (result != GSHSCENE_OK) {
      return result;
    }
  }
  switch (item->kind) {
  case GSHSCENE_ITEM_FILL:
    result = fill_unit(run, item, chain, count);
    return report_lost(run, result, chain, count);
  case GSHSCENE_ITEM_STROKE:
    result = stroke_unit(run, item, chain, count);
    return report_lost(run, result, chain, count);
  case GSHSCENE_ITEM_CLIP_PUSH:
    result = clip_unit(run, item, chain, count);
    return report_lost(run, result, chain, count);
  case GSHSCENE_ITEM_CLIP_POP:
    gpdfw_text(content(run), "Q\n");
    return GSHSCENE_OK;
  case GSHSCENE_ITEM_GROUP_PUSH: {
    double scaling = top(run)->scaling;
    size_t mask = 0;
    if (item->group.filter) {
      return refuse_here(run, item, chain, count, GSHSCENE_REASON_FILTER);
    }
    if (item->group.soft_mask) {
      result = mask_of(run, item, count, &mask);
      if (result == GSHSCENE_ERR_REFUSED) {
        return refuse_here(
            run, item, chain, count, GSHSCENE_REASON_SOFT_MASK);
      }
      if (result != GSHSCENE_OK) {
        return result;
      }
    }
    result = frame_push(run, count, top(run)->base);
    if (result == GSHSCENE_OK) {
      Gpdfw_Frame * frame = top(run);
      frame->scaling = scaling;
      frame->mask = mask;
      frame->opacity = item->group.opacity;
      frame->composite = item->group.composite;
      frame->isolated =
          item->group.isolation == GSHSCENE_ISOLATION_ISOLATED;
      frame->knockout = item->group.knockout != 0;
    }
    return result;
  }
  case GSHSCENE_ITEM_GROUP_POP:
    return run->frame_count > 1 ? close_group(run) : GSHSCENE_ERR_INTERNAL;
  case GSHSCENE_ITEM_INSTANCE:
    return instance_unit(run, item, count);
  default:
    return GSHSCENE_ERR_INTERNAL;
  }
}

double gpdfw_points_per_unit(uint32_t unit_of_target) {
  switch (unit_of_target) {
  case GSHSCENE_UNIT_PIXEL:
    return 0.75;
  case GSHSCENE_UNIT_INCH:
    return 72.0;
  case GSHSCENE_UNIT_MILLIMETER:
    return 72.0 / 25.4;
  default:
    return 1.0;
  }
}

/* ---- Tiling patterns ----------------------------------------------------- */

/* Walk a picture held by a paint or a mask, a pattern's tile or a soft mask's
 * picture, into a form of its own, with `foreground` for what the picture
 * leaves to its paint, and give the form's number. */
static GSHSCENE_Result picture_form(Gpdfw_Run * run, const GSHSCENE_List * tile,
    const GSHSCENE_Color * foreground, double scaling, size_t * out_index) {
  const GPDF_Allocator * a = &run->sink->allocator;
  const Gpdfw_Run outer = *run;
  size_t bytes = gshscene_expansion_bytes(tile);
  void * memory = a->malloc_fn(a->ctx, bytes ? bytes : 1);
  GSHSCENE_Expansion walk;
  GSHGEOM_Map * maps = NULL;
  size_t * stop = NULL;
  GSHSCENE_Result result = GSHSCENE_ERR_OOM;
  if (memory &&
      gshscene_expansion_init(&walk, tile, memory, bytes) == GSHSCENE_OK) {
    maps = a->calloc_fn(a->ctx, walk.capacity + 1, sizeof *maps);
    stop = a->calloc_fn(a->ctx, walk.capacity + 1, sizeof *stop);
  }
  if (maps && stop) {
    run->walk = walk;
    run->walk_memory = memory;
    run->maps = maps;
    run->stop = stop;
    run->target_map = run->identity;
    run->foreground = *foreground;
    run->skip_level = 0;
    run->tile_depth++;
    result = frame_push(run, 0, 0);
  }
  const size_t base = run->frame_count;
  if (result == GSHSCENE_OK) {
    top(run)->is_form = 1;
    top(run)->scaling = scaling;
    const GSHSCENE_Item * item;
    const size_t * chain;
    size_t count;
    while (result == GSHSCENE_OK &&
        gshscene_expansion_next(&run->walk, &item, &chain, &count)) {
      gshscene_job_work(run->job, 1);
      result = unit(run, item, chain, count);
      if (result == GSHSCENE_OK) {
        result = content(run)->failed;
      }
    }
    while (result == GSHSCENE_OK && run->frame_count > base &&
        top(run)->is_form) {
      result = close_picture(run);
    }
    if (result == GSHSCENE_OK && run->frame_count != base) {
      result = GSHSCENE_ERR_INTERNAL;
    }
    if (result == GSHSCENE_OK && run->tile_refused) {
      result = GSHSCENE_ERR_REFUSED;
    }
    if (result == GSHSCENE_OK) {
      result = frame_to_form(run, out_index);
    }
  }
  while (run->frame_count > outer.frame_count) {
    frame_free(run, &run->frames[--run->frame_count]);
  }
  run->walk = outer.walk;
  run->walk_memory = outer.walk_memory;
  run->maps = outer.maps;
  run->stop = outer.stop;
  run->target_map = outer.target_map;
  run->foreground = outer.foreground;
  run->skip_level = outer.skip_level;
  run->skip_depth = outer.skip_depth;
  run->skip_instance = outer.skip_instance;
  run->tile_depth = outer.tile_depth;
  run->tile_refused = outer.tile_refused;
  void * owned[] = {memory, maps, stop};
  for (size_t i = 0; i < sizeof owned / sizeof owned[0]; i++) {
    if (owned[i]) {
      a->free_fn(a->ctx, owned[i]);
    }
  }
  return result;
}

/* The tiling pattern of a pattern paint, for an outline that `map` places in
 * this content.  ::GSHSCENE_ERR_REFUSED for one a PDF tiling pattern does not
 * say: one that does not repeat both ways, that draws outside its cell, or
 * whose tile holds something that is not written. */
/* What an uncolored pattern's cell draws: its tint, showing where `tile`
 * marks and nowhere else, whatever colors the tile draws in.  Gives the
 * operators and their resources. */
static GSHSCENE_Result tinted(Gpdfw_Run * run,
    const GSHSCENE_Pattern * pattern, const double cell[4], size_t tile,
    Gpdfw_Buffer * operators,
    const GPDF_Object ** resources_out) {
  Gpdfw_Document * document = run->document;
  double tint[4];
  GSHSCENE_Result result = paint_rgba(run, &pattern->tint, tint);
  if (result == GSHSCENE_OK) {
    result = frame_push(run, 0, top(run)->base);
  }
  if (result != GSHSCENE_OK) {
    return result;
  }
  top(run)->isolated = 1;
  top(run)->unbounded = 1;
  result = draw_form(run, tile);
  size_t group = 0;
  if (result == GSHSCENE_OK) {
    result = frame_to_form(run, &group);
  }
  if (result != GSHSCENE_OK) {
    return result;
  }
  static const char * const mask_keys[3] = {"Type", "S", "G"};
  static const char * const state_keys[2] = {"ca", "SMask"};
  static const char * const state_name[1] = {"G0"};
  static const char * const kind[1] = {"ExtGState"};
  const GPDF_Object * mask[3] = {0};
  const GPDF_Object * state[2] = {0};
  const GPDF_Object * dictionary = NULL;
  const GPDF_Object * named_state = NULL;
  result = gpdfw_name(document, "Mask", &mask[0]);
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "Alpha", &mask[1]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_reference(
        document->arena, run->forms[group].ref, &mask[2]));
  }
  if (result == GSHSCENE_OK) {
    result =
        gpdfw_result(gpdf_object_new_real(document->arena, tint[3], &state[0]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, mask_keys, mask, 3, &state[1]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, state_keys, state, 2, &dictionary);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(
        document, state_name, &dictionary, 1, &named_state);
  }
  if (result == GSHSCENE_OK) {
    result =
        gpdfw_dictionary(document, kind, &named_state, 1, resources_out);
  }
  gpdfw_text(operators, "/G0 gs\n");
  for (int i = 0; i < 3; i++) {
    gpdfw_number(operators, tint[i], 6);
  }
  gpdfw_text(operators, "rg\n");
  gpdfw_number(operators, cell[0], 6);
  gpdfw_number(operators, cell[1], 6);
  gpdfw_number(operators, cell[2] - cell[0], 6);
  gpdfw_number(operators, cell[3] - cell[1], 6);
  gpdfw_text(operators, "re f\n");
  return result == GSHSCENE_OK ? operators->failed : result;
}

static GSHSCENE_Result pattern_of(Gpdfw_Run * run,
    const GSHSCENE_Paint * paint, const GSHGEOM_Map * map, double alpha[4],
    Shade * out) {
  GSHSCENE_Pattern pattern;
  if (gshscene_resource_pattern(paint->resource, &pattern) != GSHSCENE_OK ||
      !(pattern.w > 0) || !(pattern.h > 0) || !(pattern.x_step > 0) ||
      !(pattern.y_step > 0)) {
    return GSHSCENE_ERR_REFUSED;
  }
  /* The box of one copy: the cell, or all the tile draws where it is not
   * clipped to it. */
  double cell[4];
  if (gshscene_pattern_extent(paint->resource, cell) != GSHSCENE_OK) {
    return GSHSCENE_ERR_REFUSED;
  }
  const GSHSCENE_List * tile = gshscene_resource_picture(pattern.tile);
  GSHGEOM_Map placed;
  if (!tile ||
      gshgeom_map_compose(map, &pattern.map, &placed) != GSHGEOM_OK) {
    return GSHSCENE_ERR_REFUSED;
  }
  const double scaling = stretch(&placed) * top(run)->scaling;
  /* PDF repeats both ways.  Along a way that does not, the next copy is put
   * a million target units off, past anything drawn. */
  const double area =
      placed.m[0][0] * placed.m[1][1] - placed.m[0][1] * placed.m[1][0];
  const double least = gmath_fabs(area) / stretch(&placed) * top(run)->scaling;
  if (!(least > 0)) {
    return GSHSCENE_ERR_REFUSED;
  }
  double margin[2] = {1e6 / least, 1e6 / least};
  if (gpdfw_part_one(run->document->conformance)) {
    const double cells[2] = {pattern.w, pattern.h};
    for (int i = 0; i < 2; i++) {
      const double most = FAR_PART_ONE - cells[i];
      /* Where the pattern's units are too fine for that, the save says so. */
      if (margin[i] > most && most * least >= PAST_ANY_PAGE) {
        margin[i] = most;
      }
    }
  }
  const double step[2] = {
      pattern.repeat_x ? pattern.x_step : pattern.w + margin[0],
      pattern.repeat_y ? pattern.y_step : pattern.h + margin[1]};
  int scale = 0;
  for (double s = 1.0; s < scaling && scale < 32; s *= 4.0) {
    scale++;
  }
  /* A pattern is placed from the space its content stream begins in, which on
   * the page is the page's own: points, y up. */
  if (run->frame_count == 1 && !run->tile_depth) {
    const double unit_size =
        gpdfw_points_per_unit(gshscene_job_request(run->job)->target->unit);
    const double linear[4] = {unit_size, 0, 0, -unit_size};
    const double move[2] = {0, run->sink->config.height * unit_size};
    GSHGEOM_Map page;
    GSHGEOM_Map inner = placed;
    if (gshgeom_map_from_matrix(2, linear, move, &page) != GSHGEOM_OK ||
        gshgeom_map_compose(&page, &inner, &placed) != GSHGEOM_OK) {
      return GSHSCENE_ERR_REFUSED;
    }
  }

  size_t form = 0;
  while (form < run->form_count &&
      !(run->forms[form].paint == paint->resource &&
          run->forms[form].scale == scale)) {
    form++;
  }
  if (form == run->form_count) {
    GSHSCENE_Result made =
        picture_form(run, tile, &run->foreground, scaling, &form);
    if (made != GSHSCENE_OK) {
      return made;
    }
    run->forms[form].paint = paint->resource;
    run->forms[form].scale = scale;
  }

  Gpdfw_Document * document = run->document;
  static const char * const keys[9] = {"Type", "PatternType", "PaintType",
      "TilingType", "BBox", "XStep", "YStep", "Matrix", "Resources"};
  const GPDF_Object * values[9] = {0};
  GSHSCENE_Result result = gpdfw_name(document, "Pattern", &values[0]);
  for (int i = 1; result == GSHSCENE_OK && i < 4; i++) {
    result = gpdfw_result(
        gpdf_object_new_integer(document->arena, 1, &values[i]));
  }
  if (result == GSHSCENE_OK) {
    result = real_array(document, cell, 4, &values[4]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_real(document->arena, step[0], &values[5]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_real(document->arena, step[1], &values[6]));
  }
  if (result == GSHSCENE_OK) {
    const double matrix[6] = {placed.m[0][0], placed.m[1][0], placed.m[0][1],
        placed.m[1][1], placed.t[0], placed.t[1]};
    result = real_array(document, matrix, 6, &values[7]);
  }
  Gpdfw_Buffer operators = {0};
  operators.allocator = &run->sink->allocator;
  operators.limit = 512;
  if (result == GSHSCENE_OK && pattern.has_tint) {
    result = tinted(run, &pattern, cell, form, &operators, &values[8]);
  }
  else if (result == GSHSCENE_OK) {
    char name[16];
    snprintf(name, sizeof name, "X%u", (unsigned)form);
    static const char * const inside[1] = {"XObject"};
    const GPDF_Object * key = NULL;
    const GPDF_Object * drawn = NULL;
    const GPDF_Object * objects = NULL;
    result = gpdfw_name(document, name, &key);
    if (result == GSHSCENE_OK) {
      result = gpdfw_result(gpdf_object_new_reference(
          document->arena, run->forms[form].ref, &drawn));
    }
    if (result == GSHSCENE_OK) {
      result = gpdfw_result(gpdf_object_new_dictionary(
          document->arena, &key, &drawn, 1, &objects));
    }
    if (result == GSHSCENE_OK) {
      result = gpdfw_dictionary(document, inside, &objects, 1, &values[8]);
    }
    gpdfw_text(&operators, "/");
    gpdfw_text(&operators, name);
    gpdfw_text(&operators, " Do\n");
  }
  const GPDF_Object * dictionary = NULL;
  const GPDF_Object * stream = NULL;
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, keys, values, 9, &dictionary);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_stream(document->arena, dictionary,
        (const unsigned char *)operators.data, operators.length, &stream));
  }
  gpdfw_free(&operators);
  if (result != GSHSCENE_OK) {
    return result;
  }
  GPDF_Ref * grown = grow(run, run->patterns, run->pattern_count,
      &run->pattern_capacity, sizeof *grown);
  if (!grown) {
    return GSHSCENE_ERR_OOM;
  }
  run->patterns = grown;
  result = gpdfw_result(gpdf_doc_add(
      document->doc, stream, &run->patterns[run->pattern_count]));
  if (result != GSHSCENE_OK) {
    return result;
  }
  out->pattern = true;
  out->index = (uint32_t)run->pattern_count++;
  alpha[3] = paint->rgba[3];
  return set_add(run, &top(run)->patterns, out->index);
}

/* ---- Soft masks ---------------------------------------------------------- */

/* A transfer as a function, or NULL for the identity. */
static GSHSCENE_Result transfer_of(Gpdfw_Run * run,
    const GSHSCENE_Transfer * transfer, const GPDF_Object ** out) {
  Gpdfw_Document * document = run->document;
  const GPDF_Allocator * a = &run->sink->allocator;
  *out = NULL;
  if (transfer->kind == GSHSCENE_TRANSFER_IDENTITY) {
    return GSHSCENE_OK;
  }
  static const double unit[2] = {0, 1};
  const GPDF_Object * values[5] = {0};
  GSHSCENE_Result result = real_array(document, unit, 2, &values[1]);
  if (result != GSHSCENE_OK) {
    return result;
  }
  if (transfer->kind == GSHSCENE_TRANSFER_EXPONENTIAL) {
    static const char * const keys[5] = {
        "FunctionType", "Domain", "N", "C0", "C1"};
    result = gpdfw_result(
        gpdf_object_new_integer(document->arena, 2, &values[0]));
    if (result == GSHSCENE_OK) {
      result = gpdfw_result(
          gpdf_object_new_real(document->arena, transfer->n, &values[2]));
    }
    if (result == GSHSCENE_OK) {
      result = real_array(document, &transfer->c0, 1, &values[3]);
    }
    if (result == GSHSCENE_OK) {
      result = real_array(document, &transfer->c1, 1, &values[4]);
    }
    if (result == GSHSCENE_OK) {
      result = gpdfw_dictionary(document, keys, values, 5, out);
    }
    return result;
  }
  if (transfer->kind != GSHSCENE_TRANSFER_TABLE) {
    return GSHSCENE_ERR_REFUSED;
  }
  static const char * const keys[5] = {
      "FunctionType", "Domain", "Range", "Size", "BitsPerSample"};
  const size_t count = transfer->sample_count;
  unsigned char * data = a->malloc_fn(a->ctx, 2 * count);
  if (!data) {
    return GSHSCENE_ERR_OOM;
  }
  for (size_t i = 0; i < count; i++) {
    const uint32_t whole =
        (uint32_t)(channel(transfer->samples[i]) * 65535 + 0.5);
    data[2 * i] = (unsigned char)(whole >> 8);
    data[2 * i + 1] = (unsigned char)whole;
  }
  result =
      gpdfw_result(gpdf_object_new_integer(document->arena, 0, &values[0]));
  if (result == GSHSCENE_OK) {
    result = real_array(document, unit, 2, &values[2]);
  }
  const GPDF_Object * size = NULL;
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_integer(
        document->arena, (int64_t)count, &size));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_array(document->arena, &size, 1, &values[3]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_integer(document->arena, 16, &values[4]));
  }
  const GPDF_Object * dictionary = NULL;
  const GPDF_Object * stream = NULL;
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, keys, values, 5, &dictionary);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_stream(
        document->arena, dictionary, data, 2 * count, &stream));
  }
  a->free_fn(a->ctx, data);
  GPDF_Ref ref = {0};
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_doc_add(document->doc, stream, &ref));
  }
  if (result == GSHSCENE_OK) {
    result =
        gpdfw_result(gpdf_object_new_reference(document->arena, ref, out));
  }
  return result;
}

/* The soft mask of a group about to begin, made a graphics state: `*out` is
 * what the frame keeps of it.  ::GSHSCENE_ERR_REFUSED for a mask PDF does not
 * say: one acting on shape, luminance other than PDF's or outside sRGB, a
 * stitched transfer, or a picture holding something that is not written. */
static GSHSCENE_Result mask_of(Gpdfw_Run * run, const GSHSCENE_Item * item,
    size_t count, size_t * out) {
  GSHSCENE_Mask mask;
  if (gshscene_resource_mask(item->group.soft_mask, &mask) != GSHSCENE_OK) {
    return GSHSCENE_ERR_REFUSED;
  }
  const bool alpha = mask.mode == GSHSCENE_MASK_ALPHA;
  /* Another luminance than PDF's is not claimed, so the plan refused it. */
  if (mask.acts_on != GSHSCENE_MASK_ACTS_ON_OPACITY ||
      !in_srgb(&mask.render_space) ||
      (!alpha &&
          (!in_srgb(&mask.space) || !in_srgb(&mask.backdrop_space)))) {
    return GSHSCENE_ERR_REFUSED;
  }
  /* From the mask's space to this content. */
  size_t base = 0;
  for (size_t i = run->frame_count; i > 0; i--) {
    if (run->frames[i - 1].is_form) {
      base = run->frames[i - 1].base;
      break;
    }
  }
  GSHGEOM_Map placed;
  run->maps[count - 1] = item->group.soft_mask_map.dim
      ? item->group.soft_mask_map
      : run->identity;
  GSHSCENE_Result result = geometry(gshgeom_map_compose_chain(run->maps + base,
      count - base, base == 0 ? &run->target_map : &run->identity, &placed));
  if (result != GSHSCENE_OK) {
    return result;
  }
  const GSHSCENE_List * picture = gshscene_resource_picture(mask.picture);
  if (!picture) {
    return GSHSCENE_ERR_REFUSED;
  }
  const double scaling = stretch(&placed) * top(run)->scaling;
  size_t inner = 0;
  result = picture_form(run, picture, &run->foreground, scaling, &inner);
  if (result != GSHSCENE_OK) {
    return result;
  }
  /* The mask's group places the picture and states how it composites. */
  result = frame_push(run, count, top(run)->base);
  if (result != GSHSCENE_OK) {
    return result;
  }
  top(run)->isolated = 1;
  gpdfw_matrix(content(run), &placed);
  result = draw_form(run, inner);
  size_t group = 0;
  if (result == GSHSCENE_OK) {
    result = frame_to_form(run, &group);
  }
  if (result != GSHSCENE_OK) {
    return result;
  }

  Gpdfw_Document * document = run->document;
  const char * keys[5] = {"Type", "S", "G"};
  const GPDF_Object * values[5] = {0};
  size_t used = 3;
  result = gpdfw_name(document, "Mask", &values[0]);
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, alpha ? "Alpha" : "Luminosity", &values[1]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_reference(
        document->arena, run->forms[group].ref, &values[2]));
  }
  if (result == GSHSCENE_OK && !alpha &&
      (mask.backdrop[0] != 0 || mask.backdrop[1] != 0 ||
          mask.backdrop[2] != 0)) {
    keys[used] = "BC";
    result = real_array(document, mask.backdrop, 3, &values[used++]);
  }
  const GPDF_Object * function = NULL;
  if (result == GSHSCENE_OK) {
    result = transfer_of(run, &mask.transfer, &function);
  }
  if (result == GSHSCENE_OK && function) {
    keys[used] = "TR";
    values[used++] = function;
  }
  const GPDF_Object * soft = NULL;
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, keys, values, used, &soft);
  }
  if (result != GSHSCENE_OK) {
    return result;
  }
  /* The state is made now, for the group's opacity and blend, and is this
   * group's alone, as its placement is: its number keys it. */
  const size_t number = run->state_count + 1;
  Gpdfw_Set unused = top(run)->states;
  memset(&top(run)->states, 0, sizeof top(run)->states);
  const size_t length = content(run)->length;
  result = use_state(run, item->group.opacity, item->group.opacity,
      item->group.composite, number, soft);
  content(run)->length = length;
  if (top(run)->states.items) {
    run->sink->allocator.free_fn(
        run->sink->allocator.ctx, top(run)->states.items);
  }
  top(run)->states = unused;
  *out = number;
  return result;
}

/* ---- The job ----------------------------------------------------------- */

typedef struct {
  const GSHSCENE_Writer * writer;
  GSHSCENE_Result failed;
} Gpdfw_Stream;

static GPDF_Result stream_write(
    void * context, const void * bytes, size_t length) {
  Gpdfw_Stream * stream = context;
  stream->failed =
      stream->writer->write(stream->writer->ctx, bytes, length);
  return stream->failed == GSHSCENE_OK ? GPDF_OK : GPDF_ERR_IO;
}

/* The page, from the finished first frame. */
static GSHSCENE_Result finish_page(Gpdfw_Run * run) {
  while (run->frame_count > 1 && top(run)->is_form) {
    GSHSCENE_Result result = close_picture(run);
    if (result != GSHSCENE_OK) {
      return result;
    }
  }
  if (run->frame_count != 1) {
    return GSHSCENE_ERR_INTERNAL;
  }
  mark_close(run);
  Gpdfw_Frame * page = top(run);
  if (page->content.failed != GSHSCENE_OK) {
    return page->content.failed;
  }
  double unit_size =
      gpdfw_points_per_unit(gshscene_job_request(run->job)->target->unit);
  double width = run->sink->config.width * unit_size;
  double height = run->sink->config.height * unit_size;

  Gpdfw_Buffer whole = {0};
  whole.allocator = &run->sink->allocator;
  whole.limit = page->content.limit + 256;
  /* The list's y is down and a page's is up. */
  gpdfw_number(&whole, unit_size, 9);
  gpdfw_text(&whole, "0 0 ");
  gpdfw_number(&whole, -unit_size, 9);
  gpdfw_text(&whole, "0 ");
  gpdfw_number(&whole, height, 6);
  gpdfw_text(&whole, "cm\n");
  if (page->content.length) {
    char * grown = run->sink->allocator.realloc_fn(run->sink->allocator.ctx,
        whole.data, whole.length + page->content.length);
    if (grown) {
      whole.data = grown;
      whole.capacity = whole.length + page->content.length;
      memcpy(grown + whole.length, page->content.data, page->content.length);
      whole.length = whole.capacity;
    } else {
      whole.failed = GSHSCENE_ERR_OOM;
    }
  }
  GSHSCENE_Result result = whole.failed;
  if (result == GSHSCENE_OK && !run->sink->config.document) {
    result = gpdfw_fonts_finish(run->document);
  }
  const GPDF_Object * used = NULL;
  if (result == GSHSCENE_OK) {
    result = resources(run, page, &used);
  }
  if (result == GSHSCENE_OK) {
    const int64_t parents = page->marks.count
        ? (int64_t)gpdfw_structure_streams(run->document)
        : -1;
    if (parents >= 0) {
      const GPDF_Ref none = {0, 0};
      result = gpdfw_structure_take(
          run->document, &page->marks, run->document->page_count, none);
    }
    if (result == GSHSCENE_OK) {
      result = gpdfw_add_page(run->document, width, height, whole.data,
          whole.length, used, run->transparency != 0, parents);
    }
  }
  gpdfw_free(&whole);
  if (result != GSHSCENE_OK || run->sink->config.document) {
    return result;
  }
  GPDF_SaveOptions options;
  memset(&options, 0, sizeof options);
  options.mode = GPDF_SAVE_REWRITE;
  options.compress_streams = !run->sink->config.uncompressed;
  options.compression_level = run->sink->config.compression_level;
  options.structure = run->sink->config.uncompressed ? GPDF_STRUCTURE_TABLE
                                                     : GPDF_STRUCTURE_AUTO;
  Gpdfw_Stream stream = {
      gshscene_job_request(run->job)->target->surface, GSHSCENE_OK};
  result = gpdfw_result(
      gpdf_doc_save(run->document->doc, &options, stream_write, &stream));
  return stream.failed != GSHSCENE_OK ? stream.failed : result;
}

static void run_free(Gpdfw_Run * run) {
  const GPDF_Allocator a = run->sink->allocator;
  while (run->frame_count) {
    frame_free(run, &run->frames[--run->frame_count]);
  }
  void * owned[] = {run->frames, run->states, run->shadings, run->patterns, run->forms,
      run->maps,
      run->walk_memory, run->stop};
  for (size_t i = 0; i < sizeof owned / sizeof owned[0]; i++) {
    if (owned[i]) {
      a.free_fn(a.ctx, owned[i]);
    }
  }
  gpdfw_document_clear(&run->own);
  a.free_fn(a.ctx, run);
}

static void finish(Gpdfw_Run * run, GSHSCENE_Result result) {
  /* A cancelled or refused render writes nothing: a page is whole or not at
   * all. */
  if (result == GSHSCENE_OK) {
    result = finish_page(run);
  }
  GSHSCENE_Job * job = run->job;
  const char * reason = result == GSHSCENE_OK ? NULL
      : result == GSHSCENE_ERR_CANCELLED ? "cancelled between units"
      : result == GSHSCENE_ERR_REFUSED   ? "strict: refused while drawing"
      : result == GSHSCENE_ERR_IO        ? "the stream refused a write"
                                         : "the PDF sink failed";
  size_t stop[64];
  size_t stop_count = run->stop_count < 64 ? run->stop_count : 64;
  memcpy(stop, run->stop, stop_count * sizeof *stop);
  run_free(run);
  gshscene_job_complete(job, result, stop, stop_count, reason);
}

static GSHSCENE_Result run_init(Gpdfw_Run * run) {
  const GPDF_Allocator * a = &run->sink->allocator;
  const GSHSCENE_Render_Request * request = gshscene_job_request(run->job);
  run->document = run->sink->config.document;
  if (!run->document) {
    GSHSCENE_Result made = gpdfw_document_init(&run->own, a);
    if (made != GSHSCENE_OK) {
      return made;
    }
    run->document = &run->own;
    run->own.originals = run->sink->config.originals;
  }
  size_t bytes = gshscene_expansion_bytes(request->list);
  run->walk_memory = a->malloc_fn(a->ctx, bytes ? bytes : 1);
  if (!run->walk_memory ||
      gshscene_expansion_init(
          &run->walk, request->list, run->walk_memory, bytes) != GSHSCENE_OK) {
    return GSHSCENE_ERR_OOM;
  }
  run->maps = a->calloc_fn(a->ctx, run->walk.capacity + 1, sizeof *run->maps);
  run->stop = a->calloc_fn(a->ctx, run->walk.capacity + 1, sizeof *run->stop);
  if (!run->maps || !run->stop) {
    return GSHSCENE_ERR_OOM;
  }
  if (gshgeom_map_identity(2, &run->identity) != GSHGEOM_OK) {
    return GSHSCENE_ERR_INTERNAL;
  }
  run->target_map =
      request->target->map.dim ? request->target->map : run->identity;
  gshscene_color_init(&run->foreground);
  GSHSCENE_Result result =
      gshscene_list_foreground(request->list, &run->foreground);
  run->palette = gshscene_list_palette(request->list);
  if (result != GSHSCENE_OK) {
    return result;
  }
  return frame_push(run, 0, 0);
}

static GSHSCENE_Result op_caps(void * impl, const GSHSCENE_Target * target,
    GSHSCENE_Sink_Caps * out) {
  (void)impl;
  if (target->kind != GSHSCENE_TARGET_STREAM) {
    return GSHSCENE_ERR_UNSUPPORTED;
  }
  memset(out, 0, sizeof *out);
  out->item_kinds = (UINT32_C(1) << GSHSCENE_ITEM_FILL) |
      (UINT32_C(1) << GSHSCENE_ITEM_CLIP_PUSH) |
      (UINT32_C(1) << GSHSCENE_ITEM_CLIP_POP) |
      (UINT32_C(1) << GSHSCENE_ITEM_GROUP_PUSH) |
      (UINT32_C(1) << GSHSCENE_ITEM_GROUP_POP) |
      (UINT32_C(1) << GSHSCENE_ITEM_INSTANCE) |
      (UINT32_C(1) << GSHSCENE_ITEM_STROKE);
  for (uint32_t op = 0; op < GSHSCENE_COMPOSITE_COUNT; op++) {
    if (blend_name(op)) {
      out->composites |= UINT32_C(1) << op;
    }
  }
  out->stroke_native = GSHSCENE_STROKE_NATIVE_JOIN_MITER |
      GSHSCENE_STROKE_NATIVE_JOIN_ROUND | GSHSCENE_STROKE_NATIVE_JOIN_BEVEL |
      GSHSCENE_STROKE_NATIVE_CAP_BUTT | GSHSCENE_STROKE_NATIVE_CAP_ROUND |
      GSHSCENE_STROKE_NATIVE_CAP_SQUARE | GSHSCENE_STROKE_NATIVE_WIDTH_LOCAL |
      GSHSCENE_STROKE_NATIVE_WIDTH_LOCAL_ANISOTROPIC |
      GSHSCENE_STROKE_NATIVE_WIDTH_DEVICE | GSHSCENE_STROKE_NATIVE_DASH |
      GSHSCENE_STROKE_NATIVE_DEGENERATE_DRAW;
  out->flags = GSHSCENE_CAP_CAN_BLOCK | GSHSCENE_CAP_CLIP_AA |
      GSHSCENE_CAP_STROKE_EXPAND | GSHSCENE_CAP_GROUP_NON_ISOLATED |
      GSHSCENE_CAP_GROUP_KNOCKOUT | GSHSCENE_CAP_GLYPHS_FROM_FONT |
      GSHSCENE_CAP_STROKE_RUNS | GSHSCENE_CAP_PATTERN |
      GSHSCENE_CAP_GROUP_SOFT_MASK | GSHSCENE_CAP_PATTERN_OVERFLOW;
  out->mask_native = GSHSCENE_MASK_NATIVE_ALPHA |
      GSHSCENE_MASK_NATIVE_LUMINANCE | GSHSCENE_MASK_NATIVE_BACKDROP |
      GSHSCENE_MASK_NATIVE_TRANSFER_EXPONENTIAL |
      GSHSCENE_MASK_NATIVE_TRANSFER_TABLE | GSHSCENE_MASK_NATIVE_COEFF_LUM;
  out->gradient_kinds = (UINT32_C(1) << GSHSCENE_GRADIENT_LINEAR) |
      (UINT32_C(1) << GSHSCENE_GRADIENT_RADIAL) |
      (UINT32_C(1) << GSHSCENE_GRADIENT_SWEEP);
  out->gradient_extends = (UINT32_C(1) << GSHSCENE_EXTEND_PAD) |
      (UINT32_C(1) << GSHSCENE_EXTEND_REPEAT) |
      (UINT32_C(1) << GSHSCENE_EXTEND_REFLECT) |
      (UINT32_C(1) << GSHSCENE_EXTEND_NONE) |
      GSHSCENE_GRADIENT_EXTENDS_DIFFERENT;
  out->image_filters = (UINT32_C(1) << GSHSCENE_IMAGE_FILTER_NEAREST) |
      (UINT32_C(1) << GSHSCENE_IMAGE_FILTER_LINEAR) |
      (UINT32_C(1) << GSHSCENE_IMAGE_FILTER_AREA);
  out->image_extends = (UINT32_C(1) << GSHSCENE_IMAGE_EXTEND_COUNT) - 1u;
  out->image_formats = GSHSCENE_IMAGE_FORMAT_ALL;
  out->mesh_kinds = (UINT32_C(1) << GSHSCENE_MESH_TRIANGLES) |
      (UINT32_C(1) << GSHSCENE_MESH_COONS) |
      (UINT32_C(1) << GSHSCENE_MESH_TENSOR);
  if (((const Gpdfw_Sink *)impl)->config.fallback) {
    /* What the fallback draws is not refused before the writer is asked.  A
     * filter of what lies under it is beyond a picture of the group. */
    out->flags |= GSHSCENE_CAP_HATCH | GSHSCENE_CAP_GROUP_FILTER;
    out->filter_native =
        GSHSCENE_FILTER_NATIVE_ALL & ~GSHSCENE_FILTER_NATIVE_BACKDROP;
  }
  out->cancel_unit = GSHSCENE_CANCEL_BETWEEN_UNITS;
  out->cancel_work_bound = 1;
  out->work_measure = "units";
  return GSHSCENE_OK;
}

static GSHSCENE_Result op_begin(void * impl, GSHSCENE_Job * job) {
  Gpdfw_Sink * sink = impl;
  Gpdfw_Run * run = sink->allocator.calloc_fn(
      sink->allocator.ctx, 1, sizeof *run);
  if (!run) {
    return GSHSCENE_ERR_OOM;
  }
  run->sink = sink;
  run->job = job;
  GSHSCENE_Result result = run_init(run);
  if (result != GSHSCENE_OK) {
    run_free(run);
    return result;
  }
  const GSHSCENE_Item * item;
  const size_t * chain;
  size_t count;
  if (sink->config.picture) {
    result = picture_page(run);
  }
  while (result == GSHSCENE_OK &&
      gshscene_expansion_next(&run->walk, &item, &chain, &count)) {
    gshscene_job_work(job, 1);
    result = run->unseen ? unseen_unit(run, item, count)
                         : unit(run, item, chain, count);
    if (result == GSHSCENE_OK) {
      result = content(run)->failed;
    }
    if (result != GSHSCENE_OK) {
      break;
    }
    run->processed++;
    if (gshscene_job_unit(job, run->processed, 0)) {
      result = GSHSCENE_ERR_CANCELLED;
      break;
    }
  }
  finish(run, result);
  return GSHSCENE_OK;
}

static void op_destroy(void * impl) {
  Gpdfw_Sink * sink = impl;
  GPDF_Allocator a = sink->allocator;
  a.free_fn(a.ctx, sink);
}

GSHSCENE_Result gpdfw_sink_create(const GPDF_Allocator * allocator,
    const GSHSCENE_Limits * limits, const Gpdfw_Config * config,
    GSHSCENE_Sink ** out, Gpdfw_Config ** out_config) {
  Gpdfw_Sink * sink = allocator->calloc_fn(allocator->ctx, 1, sizeof *sink);
  if (!sink) {
    return GSHSCENE_ERR_OOM;
  }
  sink->allocator = *allocator;
  sink->config = *config;
  GSHSCENE_Sink_Ops ops;
  memset(&ops, 0, sizeof ops);
  ops.name = NAME;
  ops.caps = op_caps;
  ops.begin = op_begin;
  ops.destroy = op_destroy;
  GSHSCENE_Result result =
      gshscene_sink_create(&sink->allocator, limits, &ops, sink, out);
  if (result != GSHSCENE_OK) {
    op_destroy(sink);
    return result;
  }
  if (out_config) {
    *out_config = &sink->config;
  }
  return GSHSCENE_OK;
}
