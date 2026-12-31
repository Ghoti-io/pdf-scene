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
#include <stdlib.h>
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

/* The order of a name tree's keys: by their bytes (7.9.6). */
static int by_bytes(const GPDF_Object * a, const GPDF_Object * b) {
  const uint8_t * first = NULL;
  const uint8_t * second = NULL;
  size_t first_length = 0;
  size_t second_length = 0;
  (void)gpdf_object_string(a, &first, &first_length);
  (void)gpdf_object_string(b, &second, &second_length);
  const int order = memcmp(first, second,
      first_length < second_length ? first_length : second_length);
  return order ? order
               : (first_length > second_length) -
          (first_length < second_length);
}

static bool private_in(const char * text) {
  return text && gpdfw_has_private(text, strlen(text));
}

/* Whether `name`, as the document writes text, is one that was given. */
static GSHSCENE_Result find_name(Gpdfw_Document * document, const char * name,
    const GPDF_Object ** out) {
  const GPDF_Object * key = NULL;
  GSHSCENE_Result result = gpdfw_text_string(document, name, &key);
  size_t low = 0;
  size_t high = document->name_count;
  *out = NULL;
  while (result == GSHSCENE_OK && low < high) {
    const size_t mid = low + (high - low) / 2;
    const int order = by_bytes(key, document->names[mid]);
    if (!order) {
      *out = document->names[mid];
      break;
    }
    if (order < 0) {
      high = mid;
    }
    else {
      low = mid + 1;
    }
  }
  return result;
}

/* `[subject /XYZ left top null]`: the place, at the zoom the reader has.  The
 * subject is the page, or element `element` (numbered from 1) on it. */
static GSHSCENE_Result destination(Gpdfw_Document * document, size_t page,
    size_t element, const double * left, double y, const GPDF_Object ** out) {
  double height = 0;
  const GPDF_Object * parts[5] = {0};
  GPDF_Ref subject = {0, 0};
  GSHSCENE_Result result = page_height(document, page, &height);
  if (result == GSHSCENE_OK && element) {
    result = gpdfw_structure_ref(document, element - 1, &subject);
  }
  else if (result == GSHSCENE_OK) {
    subject = document->pages[page];
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_reference(document->arena, subject, &parts[0]));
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
        document->arena, height - y, &parts[3]));
  }
  parts[4] = parts[2];
  if (result == GSHSCENE_OK && left) {
    result = gpdfw_result(
        gpdf_object_new_real(document->arena, *left, &parts[2]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_array(document->arena, parts, 5, out));
  }
  return result;
}

/* A place as a page's and as an element's: a GoTo action's `D` and `SD`, or,
 * without `action`, a named destination's. */
static GSHSCENE_Result structured(Gpdfw_Document * document, size_t page,
    size_t element, const double * left, double y, bool action,
    const GPDF_Object ** out) {
  const char * keys[3] = {"D", "SD", "S"};
  const GPDF_Object * values[3] = {0};
  GSHSCENE_Result result =
      destination(document, page, 0, left, y, &values[0]);
  if (result == GSHSCENE_OK) {
    result = destination(document, page, element, left, y, &values[1]);
  }
  if (result == GSHSCENE_OK && action) {
    result = gpdfw_name(document, "GoTo", &values[2]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, keys, values, action ? 3 : 2, out);
  }
  return result;
}

GSHSCENE_Result gpdfw_add_link(
    Gpdfw_Document * document, const GPDFSCENE_Link * link) {
  if (link->page >= document->page_count || !is_place(link->x) ||
      !is_place(link->y) || !(link->width > 0 && link->width <= 1.0e7) ||
      !(link->height > 0 && link->height <= 1.0e7) ||
      (link->uri           ? !is_address(link->uri) || link->to_name != NULL
              : link->to_name ? !gpdfw_is_utf8(link->to_name)
                              : link->to_page >= document->page_count ||
                      !is_place(link->to_x) || !is_place(link->to_y)) ||
      !gpdfw_is_utf8(link->description) ||
      link->element > gpdfw_structure_count(document) ||
      link->to_element > gpdfw_structure_count(document) ||
      (link->to_element && (link->uri || link->to_name))) {
    return GSHSCENE_ERR_INVALID;
  }
  if (document->accessible &&
      (!link->description || !*link->description || !link->element ||
          strcmp(gpdfw_structure_type(document, link->element - 1), "Link"))) {
    document->refusal =
        "PDF/UA: a link needs a Link element and a description";
    return GSHSCENE_ERR_UNSUPPORTED;
  }
  if (document->ua2) {
    const char * alternate =
        gpdfw_structure_alternate(document, link->element - 1);
    if (!link->uri && !link->to_name && !link->to_element) {
      document->refusal =
          "PDF/UA-2: a link within the document names no element";
    }
    else if (alternate && strcmp(alternate, link->description)) {
      document->refusal = "PDF/UA-2: a link's description is not its "
                          "element's alternate text";
    }
    else if (private_in(link->description)) {
      document->refusal = "PDF/UA-2: a private use character in a link";
    }
    if (document->refusal) {
      return GSHSCENE_ERR_UNSUPPORTED;
    }
  }
  if (document->link_count == GPDFW_MOST_LINKS) {
    return GSHSCENE_ERR_LIMIT;
  }
  double height = 0;
  double target = 0;
  GSHSCENE_Result result = page_height(document, link->page, &height);
  const GPDF_Object * named = NULL;
  if (result == GSHSCENE_OK && link->to_name) {
    result = find_name(document, link->to_name, &named);
    if (result == GSHSCENE_OK && !named) {
      result = GSHSCENE_ERR_INVALID;
    }
  }
  if (result == GSHSCENE_OK && !link->uri && !named) {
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
  if (link->uri || link->to_element) {
    /* An action to an element's place is written over this one. */
    const char * address = link->uri ? link->uri : "about:blank";
    annotation.uri = (const uint8_t *)address;
    annotation.uri_length = strlen(address);
    fields |= GPDF_ANNOT_SET_URI;
  }
  else {
    /* A named one is written over this, a link needing a target to be made. */
    const size_t to = named ? link->page : link->to_page;
    annotation.destination.kind = GPDF_DESTINATION_XYZ;
    annotation.destination.page = to;
    annotation.destination.page_ref = document->pages[to];
    annotation.destination.given =
        GPDF_DESTINATION_LEFT | GPDF_DESTINATION_TOP;
    annotation.destination.left = named ? 0 : link->to_x;
    annotation.destination.top = named ? 0 : target - link->to_y;
    fields |= GPDF_ANNOT_SET_DESTINATION;
  }
  if (link->description) {
    annotation.contents = link->description;
    fields |= GPDF_ANNOT_SET_CONTENTS;
  }
  size_t index = 0;
  result = gpdfw_result(gpdf_doc_annotation_add(
      document->doc, link->page, &annotation, fields, &index));
  if (result == GSHSCENE_OK && (link->element || named || link->to_element)) {
    GPDF_Annotation added;
    result = gpdfw_result(
        gpdf_doc_annotation(document->doc, link->page, index, &added));
    if (result == GSHSCENE_OK && named) {
      static const char * const keys[1] = {"Dest"};
      result = gpdfw_put(document, added.ref, keys, &named, 1);
    }
    if (result == GSHSCENE_OK && link->to_element) {
      static const char * const keys[1] = {"A"};
      const GPDF_Object * action = NULL;
      result = structured(document, link->to_page, link->to_element,
          &link->to_x, link->to_y, true, &action);
      if (result == GSHSCENE_OK) {
        result = gpdfw_put(document, added.ref, keys, &action, 1);
      }
    }
    if (result == GSHSCENE_OK && link->element) {
      result = gpdfw_structure_annotation(
          document, link->element - 1, link->page, added.ref);
    }
  }
  if (result == GSHSCENE_OK && document->structure) {
    /* The tab order of a tagged page is the structure's. */
    static const char * const keys[1] = {"Tabs"};
    const GPDF_Object * order = NULL;
    result = gpdfw_name(document, "S", &order);
    if (result == GSHSCENE_OK) {
      result = gpdfw_put(
          document, document->pages[link->page], keys, &order, 1);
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
  if (result == GSHSCENE_OK && item->element) {
    e.keys[e.count] = "A";
    result = structured(document, item->page, item->element, NULL, item->y,
        true, &e.values[e.count++]);
  }
  else if (result == GSHSCENE_OK) {
    e.keys[e.count] = "Dest";
    result = destination(
        document, item->page, 0, NULL, item->y, &e.values[e.count++]);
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
        items[i].page >= document->page_count || !is_place(items[i].y) ||
        items[i].element > gpdfw_structure_count(document)) {
      return GSHSCENE_ERR_INVALID;
    }
  }
  for (size_t i = 0; document->ua2 && i < count; i++) {
    if (!items[i].element) {
      document->refusal = "PDF/UA-2: an outline entry names no element";
      return GSHSCENE_ERR_UNSUPPORTED;
    }
    if (private_in(items[i].title)) {
      document->refusal =
          "PDF/UA-2: a private use character in an outline title";
      return GSHSCENE_ERR_UNSUPPORTED;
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

typedef struct {
  const GPDF_Object * key;
  const GPDFSCENE_Destination_Name * item;
} Named;

static int by_key(const void * a, const void * b) {
  return by_bytes(((const Named *)a)->key, ((const Named *)b)->key);
}

GSHSCENE_Result gpdfw_set_destinations(Gpdfw_Document * document,
    const GPDFSCENE_Destination_Name * items, size_t count) {
  if (document->name_count || !items || !count ||
      count > GPDFW_MOST_ELEMENTS) {
    return GSHSCENE_ERR_INVALID;
  }
  for (size_t i = 0; i < count; i++) {
    if (!items[i].name || !*items[i].name || !gpdfw_is_utf8(items[i].name) ||
        items[i].page >= document->page_count || !is_place(items[i].x) ||
        !is_place(items[i].y) ||
        items[i].element > gpdfw_structure_count(document)) {
      return GSHSCENE_ERR_INVALID;
    }
  }
  for (size_t i = 0; document->ua2 && i < count; i++) {
    if (!items[i].element) {
      document->refusal = "PDF/UA-2: a named destination names no element";
      return GSHSCENE_ERR_UNSUPPORTED;
    }
  }
  const GPDF_Allocator * a = document->allocator;
  Named * sorted = a->calloc_fn(a->ctx, count, sizeof *sorted);
  const GPDF_Object ** pairs = a->calloc_fn(a->ctx, count, 2 * sizeof *pairs);
  const GPDF_Object ** names = a->calloc_fn(a->ctx, count, sizeof *names);
  GSHSCENE_Result result =
      sorted && pairs && names ? GSHSCENE_OK : GSHSCENE_ERR_OOM;
  for (size_t i = 0; i < count && result == GSHSCENE_OK; i++) {
    sorted[i].item = &items[i];
    result = gpdfw_text_string(document, items[i].name, &sorted[i].key);
  }
  if (result == GSHSCENE_OK) {
    qsort(sorted, count, sizeof *sorted, by_key);
    for (size_t i = 1; i < count && result == GSHSCENE_OK; i++) {
      if (!by_bytes(sorted[i - 1].key, sorted[i].key)) {
        result = GSHSCENE_ERR_INVALID;
      }
    }
  }
  for (size_t i = 0; i < count && result == GSHSCENE_OK; i++) {
    const GPDFSCENE_Destination_Name * item = sorted[i].item;
    names[i] = pairs[2 * i] = sorted[i].key;
    result = item->element
        ? structured(document, item->page, item->element, &item->x, item->y,
              false, &pairs[2 * i + 1])
        : destination(
              document, item->page, 0, &item->x, item->y, &pairs[2 * i + 1]);
  }
  /* One leaf holds them all: the root of the tree. */
  static const char * const names_key[1] = {"Names"};
  static const char * const dests_key[1] = {"Dests"};
  const GPDF_Object * array = NULL;
  const GPDF_Object * written = NULL;
  GPDF_Ref leaf = {0, 0};
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_array(document->arena, pairs, 2 * count, &array));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, names_key, &array, 1, &written);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_doc_add(document->doc, written, &leaf));
  }
  const GPDF_Object * reference = NULL;
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_reference(document->arena, leaf, &reference));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, dests_key, &reference, 1, &written);
  }
  GPDF_Ref catalog;
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_reference(
        gpdf_dictionary_find(gpdf_doc_trailer(document->doc), "Root"),
        &catalog));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_put(document, catalog, names_key, &written, 1);
  }
  if (result == GSHSCENE_OK) {
    document->names = names;
    document->name_count = count;
    names = NULL;
  }
  a->free_fn(a->ctx, sorted);
  a->free_fn(a->ctx, pairs);
  a->free_fn(a->ctx, names);
  return result;
}
