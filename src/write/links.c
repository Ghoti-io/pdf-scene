/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io PDF Scene.
 *
 * Ghoti.io PDF Scene is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 3, as
 * published by the Free Software Foundation.
 *
 * Ghoti.io PDF Scene is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE. See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received copies of the GNU General Public License and the GNU
 * Lesser General Public License along with Ghoti.io PDF Scene. If not, see
 * <https://www.gnu.org/licenses/>.
 */

/*
 * Links (ISO 32000-1 12.5.6.5) and the outline (12.3.3).  Both are given in the
 * list's way up, y down from the page's top, and written in PDF's.
 */

#include "internal.h"
#include <ghoti.io/pdf/annotation.h>
#include <ghoti.io/pdf/page.h>
#include <math.h>
#include <string.h>

/* The top of an added page's box, its height in this writer's pages. */
static GSHSCENE_Result page_height(
    Gpdfw_Document * document, size_t page, double * out) {
  GPDF_Page read;
  GSHSCENE_Result result =
      gpdfw_result(gpdf_doc_page(document->doc, page, &read));
  if (result == GSHSCENE_OK) {
    *out = read.media.top;
  }
  return result;
}

static bool is_address(const char * uri) {
  if (!*uri) {
    return false;
  }
  for (; *uri; uri++) {
    if (*uri <= ' ' || *uri > '~') {
      return false;
    }
  }
  return true;
}

static bool is_place(double value) {
  return value >= -1.0e7 && value <= 1.0e7;
}

GSHSCENE_Result gpdfw_add_link(
    Gpdfw_Document * document, const GPDFSCENE_Link * link) {
  if (link->page >= document->page_count || !is_place(link->x) ||
      !is_place(link->y) || !(link->width > 0 && link->width <= 1.0e7) ||
      !(link->height > 0 && link->height <= 1.0e7) ||
      (link->uri ? !is_address(link->uri)
                 : link->to_page >= document->page_count ||
                  !is_place(link->to_x) || !is_place(link->to_y)) ||
      !gpdfw_is_utf8(link->description) ||
      link->element > gpdfw_structure_count(document)) {
    return GSHSCENE_ERR_INVALID;
  }
  if (document->link_count == GPDFW_MOST_LINKS) {
    return GSHSCENE_ERR_LIMIT;
  }
  double height = 0;
  double target = 0;
  GSHSCENE_Result result = page_height(document, link->page, &height);
  if (result == GSHSCENE_OK && !link->uri) {
    result = page_height(document, link->to_page, &target);
  }
  if (result != GSHSCENE_OK) {
    return result;
  }
  GPDF_Annotation annotation;
  memset(&annotation, 0, sizeof annotation);
  annotation.type = GPDF_ANNOT_LINK;
  annotation.rect.left = link->x;
  annotation.rect.right = link->x + link->width;
  annotation.rect.top = height - link->y;
  annotation.rect.bottom = height - link->y - link->height;
  annotation.border_style = 'S';
  uint32_t fields = GPDF_ANNOT_SET_RECT | GPDF_ANNOT_SET_BORDER;
  if (link->uri) {
    annotation.uri = (const uint8_t *)link->uri;
    annotation.uri_length = strlen(link->uri);
    fields |= GPDF_ANNOT_SET_URI;
  }
  else {
    annotation.destination.kind = GPDF_DESTINATION_XYZ;
    annotation.destination.page = link->to_page;
    annotation.destination.page_ref = document->pages[link->to_page];
    annotation.destination.given =
        GPDF_DESTINATION_LEFT | GPDF_DESTINATION_TOP;
    annotation.destination.left = link->to_x;
    annotation.destination.top = target - link->to_y;
    fields |= GPDF_ANNOT_SET_DESTINATION;
  }
  if (link->description) {
    annotation.contents = link->description;
    fields |= GPDF_ANNOT_SET_CONTENTS;
  }
  size_t index = 0;
  result = gpdfw_result(gpdf_doc_annotation_add(
      document->doc, link->page, &annotation, fields, &index));
  if (result == GSHSCENE_OK && link->element) {
    GPDF_Annotation added;
    result = gpdfw_result(
        gpdf_doc_annotation(document->doc, link->page, index, &added));
    if (result == GSHSCENE_OK) {
      result = gpdfw_structure_annotation(
          document, link->element - 1, link->page, added.ref);
    }
  }
  if (result == GSHSCENE_OK) {
    document->link_count++;
  }
  return result;
}

/* An entry's place in the tree; `count` for none. */
typedef struct {
  GPDF_Ref ref;
  size_t parent;
  size_t previous;
  size_t next;
  size_t first;
  size_t last;
  size_t under; /* Entries below it, all of them shown. */
} Node;

typedef struct {
  const char * keys[8];
  const GPDF_Object * values[8];
  size_t count;
} Entries;

static GSHSCENE_Result put_reference(Gpdfw_Document * document,
    Entries * entries, const char * key, GPDF_Ref ref) {
  entries->keys[entries->count] = key;
  return gpdfw_result(gpdf_object_new_reference(
      document->arena, ref, &entries->values[entries->count++]));
}

static GSHSCENE_Result put_count(
    Gpdfw_Document * document, Entries * entries, size_t count) {
  entries->keys[entries->count] = "Count";
  return gpdfw_result(gpdf_object_new_integer(document->arena,
      (int64_t)count, &entries->values[entries->count++]));
}

/* `[page /XYZ null top null]`: the place, at the zoom the reader has. */
static GSHSCENE_Result destination(Gpdfw_Document * document,
    const GPDFSCENE_Outline_Item * item, const GPDF_Object ** out) {
  double height = 0;
  const GPDF_Object * parts[5] = {0};
  GSHSCENE_Result result = page_height(document, item->page, &height);
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_reference(
        document->arena, document->pages[item->page], &parts[0]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "XYZ", &parts[1]);
  }
  if (result == GSHSCENE_OK) {
    result =
        gpdfw_result(gpdf_object_new_null(document->arena, &parts[2]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_real(
        document->arena, height - item->y, &parts[3]));
  }
  parts[4] = parts[2];
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_array(document->arena, parts, 5, out));
  }
  return result;
}

static GSHSCENE_Result write_item(Gpdfw_Document * document,
    const GPDFSCENE_Outline_Item * item, const Node * nodes, size_t index,
    size_t count, GPDF_Ref root) {
  const Node * node = &nodes[index];
  Entries e = {{0}, {0}, 0};
  e.keys[0] = "Title";
  GSHSCENE_Result result =
      gpdfw_text_string(document, item->title, &e.values[0]);
  e.count = 1;
  if (result == GSHSCENE_OK) {
    result = put_reference(document, &e, "Parent",
        node->parent == count ? root : nodes[node->parent].ref);
  }
  if (result == GSHSCENE_OK && node->previous != count) {
    result =
        put_reference(document, &e, "Prev", nodes[node->previous].ref);
  }
  if (result == GSHSCENE_OK && node->next != count) {
    result = put_reference(document, &e, "Next", nodes[node->next].ref);
  }
  if (result == GSHSCENE_OK && node->first != count) {
    result = put_reference(document, &e, "First", nodes[node->first].ref);
    if (result == GSHSCENE_OK) {
      result = put_reference(document, &e, "Last", nodes[node->last].ref);
    }
    if (result == GSHSCENE_OK) {
      result = put_count(document, &e, node->under);
    }
  }
  if (result == GSHSCENE_OK) {
    e.keys[e.count] = "Dest";
    result = destination(document, item, &e.values[e.count++]);
  }
  const GPDF_Object * written = NULL;
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, e.keys, e.values, e.count, &written);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_doc_set(document->doc, node->ref, written));
  }
  return result;
}

/* Who is whose: `open[level]` is the last entry met at each depth on the way
 * down to this one. */
static void arrange(const GPDFSCENE_Outline_Item * items, size_t count,
    Node * nodes, size_t * open, size_t * first, size_t * last) {
  size_t depth = 0;
  *first = *last = count;
  for (size_t i = 0; i < count; i++) {
    const size_t level = items[i].level;
    Node * node = &nodes[i];
    node->first = node->last = node->next = count;
    node->under = 0;
    node->parent = level ? open[level - 1] : count;
    node->previous = level < depth ? open[level] : count;
    if (node->previous != count) {
      nodes[node->previous].next = i;
    }
    else if (level) {
      nodes[node->parent].first = i;
    }
    else {
      *first = i;
    }
    if (level) {
      nodes[node->parent].last = i;
    }
    else {
      *last = i;
    }
    for (size_t up = node->parent; up != count; up = nodes[up].parent) {
      nodes[up].under++;
    }
    open[level] = i;
    depth = level + 1;
  }
}

/* The most levels an outline has, which bounds the walk up from an entry. */
#define MOST_LEVELS 64

GSHSCENE_Result gpdfw_set_outline(Gpdfw_Document * document,
    const GPDFSCENE_Outline_Item * items, size_t count) {
  if (document->outlined || !items || !count || count > GPDFW_MOST_ELEMENTS) {
    return GSHSCENE_ERR_INVALID;
  }
  for (size_t i = 0; i < count; i++) {
    if (!items[i].title || !gpdfw_is_utf8(items[i].title) ||
        items[i].level >= MOST_LEVELS ||
        items[i].level > (i ? items[i - 1].level + 1 : 0) ||
        items[i].page >= document->page_count || !is_place(items[i].y)) {
      return GSHSCENE_ERR_INVALID;
    }
  }
  const GPDF_Allocator * a = document->allocator;
  Node * nodes = a->calloc_fn(a->ctx, count, sizeof *nodes);
  if (!nodes) {
    return GSHSCENE_ERR_OOM;
  }
  size_t open[MOST_LEVELS];
  size_t first, last;
  arrange(items, count, nodes, open, &first, &last);
  GPDF_Ref root = {0, 0};
  const GPDF_Object * null = NULL;
  GSHSCENE_Result result =
      gpdfw_result(gpdf_object_new_null(document->arena, &null));
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_doc_add(document->doc, null, &root));
  }
  for (size_t i = 0; i < count && result == GSHSCENE_OK; i++) {
    result = gpdfw_result(gpdf_doc_add(document->doc, null, &nodes[i].ref));
  }
  for (size_t i = 0; i < count && result == GSHSCENE_OK; i++) {
    result = write_item(document, &items[i], nodes, i, count, root);
  }
  Entries e = {{0}, {0}, 0};
  if (result == GSHSCENE_OK) {
    e.keys[0] = "Type";
    result = gpdfw_name(document, "Outlines", &e.values[0]);
    e.count = 1;
  }
  if (result == GSHSCENE_OK) {
    result = put_reference(document, &e, "First", nodes[first].ref);
  }
  if (result == GSHSCENE_OK) {
    result = put_reference(document, &e, "Last", nodes[last].ref);
  }
  if (result == GSHSCENE_OK) {
    result = put_count(document, &e, count);
  }
  const GPDF_Object * written = NULL;
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, e.keys, e.values, e.count, &written);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_doc_set(document->doc, root, written));
  }
  GPDF_Ref catalog;
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_reference(
        gpdf_dictionary_find(gpdf_doc_trailer(document->doc), "Root"),
        &catalog));
  }
  if (result == GSHSCENE_OK) {
    static const char * const names[1] = {"Outlines"};
    const GPDF_Object * value = NULL;
    result = gpdfw_result(
        gpdf_object_new_reference(document->arena, root, &value));
    if (result == GSHSCENE_OK) {
      result = gpdfw_put(document, catalog, names, &value, 1);
    }
  }
  if (result == GSHSCENE_OK) {
    document->outlined = true;
  }
  a->free_fn(a->ctx, nodes);
  return result;
}
