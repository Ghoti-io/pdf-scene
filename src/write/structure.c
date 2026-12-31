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
 * The structure tree of a tagged document (ISO 32000-1 14.7): the caller's
 * elements, the marked content each content stream gives them, and the objects
 * that say so both ways.
 */

#include "internal.h"
#include <stdlib.h>
#include <string.h>

/* An element of the caller's, its strings copied. */
typedef struct {
  char * type;
  char * alternate;
  char * actual_text;
  char * language;
  size_t parent;
  uint32_t scope;
  uint32_t row_span;
  uint32_t column_span;
  size_t * headers; /* The elements that head this cell. */
  size_t header_count;
  bool heads; /* Another cell names it so. */
  uint32_t numbering;
} Element;

/* An element that refers to another. */
typedef struct {
  size_t from;
  size_t to;
} Reference;

/* The marked content of one content stream: a page's, or a form's. */
typedef struct {
  Gpdfw_Marks marks;
  GPDF_Ref form; /* Number 0 for a page's. */
  size_t page;
} Stream;

/* A link that is content of an element. */
typedef struct {
  size_t element;
  size_t page;
  GPDF_Ref ref;
} Annotation;

struct Gpdfw_Structure {
  Annotation * annotations;
  size_t annotation_count;
  size_t annotation_capacity;
  Element * elements;
  size_t count;
  char * language;
  Stream * streams;
  size_t stream_count;
  size_t stream_capacity;
  uint64_t sequence; /* The next mark's place in the order of painting. */
  GPDF_Ref * refs;   /* The elements', the root's and the parent tree's. */
  Reference * references; /* Each once, in the order of `from`, then `to`. */
  size_t reference_count;
  GPDF_Ref namespace_ref; /* PDF 2.0's, under PDF/UA-2; else number 0. */
};

static void release(const GPDF_Allocator * a, void * memory) {
  if (memory) {
    a->free_fn(a->ctx, memory);
  }
}

size_t gpdfw_structure_count(const Gpdfw_Document * document) {
  return document->structure ? document->structure->count : 0;
}

const char * gpdfw_structure_type(
    const Gpdfw_Document * document, size_t element) {
  return document->structure->elements[element].type;
}

void gpdfw_structure_clear(Gpdfw_Document * document) {
  Gpdfw_Structure * s = document->structure;
  if (!s) {
    return;
  }
  const GPDF_Allocator * a = document->allocator;
  for (size_t i = 0; s->elements && i < s->count; i++) {
    release(a, s->elements[i].type);
    release(a, s->elements[i].alternate);
    release(a, s->elements[i].actual_text);
    release(a, s->elements[i].language);
    release(a, s->elements[i].headers);
  }
  gpdfw_structure_truncate(document, 0);
  release(a, s->annotations);
  release(a, s->references);
  release(a, s->elements);
  release(a, s->language);
  release(a, s->streams);
  release(a, s->refs);
  release(a, s);
  document->structure = NULL;
}

/* The next code point of UTF-8 at `*text`, or false where it is not UTF-8. */
static bool next_point(const unsigned char ** text, uint32_t * out) {
  const unsigned char * p = *text;
  uint32_t point = *p++;
  int more = 0;
  uint32_t least = 0;
  if (point >= 0xf0 && point <= 0xf4) {
    point &= 7, more = 3, least = 0x10000;
  }
  else if (point >= 0xe0 && point < 0xf0) {
    point &= 15, more = 2, least = 0x800;
  }
  else if (point >= 0xc2 && point < 0xe0) {
    point &= 31, more = 1, least = 0x80;
  }
  else if (point >= 0x80) {
    return false;
  }
  for (int i = 0; i < more; i++, p++) {
    if ((*p & 0xc0) != 0x80) {
      return false;
    }
    point = point << 6 | (*p & 0x3f);
  }
  if (point < least || point > 0x10ffff ||
      (point >= 0xd800 && point < 0xe000)) {
    return false;
  }
  *text = p;
  *out = point;
  return true;
}

bool gpdfw_has_private(const char * text, size_t length) {
  const unsigned char * p = (const unsigned char *)text;
  const unsigned char * end = p ? p + length : p;
  uint32_t point;
  while (p < end && next_point(&p, &point)) {
    if ((point >= 0xe000 && point <= 0xf8ff) || point >= 0xf0000) {
      return true;
    }
  }
  return false;
}

bool gpdfw_is_utf8(const char * text) {
  const unsigned char * p = (const unsigned char *)text;
  uint32_t point;
  while (p && *p) {
    if (!next_point(&p, &point)) {
      return false;
    }
  }
  return true;
}

/* A structure type is written as a name, so no byte of it may need escaping. */
static bool is_type(const char * type) {
  if (!type || !*type || strlen(type) > 127) {
    return false;
  }
  for (const char * p = type; *p; p++) {
    if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
            (*p >= '0' && *p <= '9') || *p == '_' || *p == '-' ||
            *p == '.')) {
      return false;
    }
  }
  return true;
}

static GSHSCENE_Result copy(
    const GPDF_Allocator * a, const char * text, char ** out) {
  *out = NULL;
  if (!text) {
    return GSHSCENE_OK;
  }
  const size_t length = strlen(text) + 1;
  *out = a->malloc_fn(a->ctx, length);
  if (!*out) {
    return GSHSCENE_ERR_OOM;
  }
  memcpy(*out, text, length);
  return GSHSCENE_OK;
}

/* The table a cell is of, through its row and perhaps a group of rows. */
static size_t table_above(const GPDFSCENE_Element * elements, size_t at) {
  while (at != GPDFSCENE_NO_PARENT && strcmp(elements[at].type, "Table")) {
    const size_t parent = elements[at].parent;
    at = parent < at ? parent : GPDFSCENE_NO_PARENT;
  }
  return at;
}

/* Whether what a cell names as its headers are TH cells of its table. */
static bool headers_named(
    const GPDFSCENE_Element * elements, size_t count, size_t cell) {
  const GPDFSCENE_Element * e = &elements[cell];
  if (!e->header_count) {
    return true;
  }
  const size_t table = table_above(elements, cell);
  if (!e->headers || e->header_count > GPDFSCENE_MOST_HEADERS ||
      table == GPDFSCENE_NO_PARENT) {
    return false;
  }
  for (size_t i = 0; i < e->header_count; i++) {
    const size_t at = e->headers[i];
    if (at >= count || at == cell || !is_type(elements[at].type) ||
        strcmp(elements[at].type, "TH") ||
        table_above(elements, at) != table) {
      return false;
    }
  }
  return true;
}

/* Whether what an element refers to are other elements. */
static bool references_named(
    const GPDFSCENE_Element * elements, size_t count, size_t at) {
  const GPDFSCENE_Element * e = &elements[at];
  if (!e->reference_count) {
    return true;
  }
  if (!e->references || e->reference_count > GPDFSCENE_MOST_REFERENCES) {
    return false;
  }
  for (size_t i = 0; i < e->reference_count; i++) {
    if (e->references[i] >= count || e->references[i] == at) {
      return false;
    }
  }
  return true;
}

static int by_ends(const void * a, const void * b) {
  const Reference * x = a;
  const Reference * y = b;
  if (x->from != y->from) {
    return x->from < y->from ? -1 : 1;
  }
  return x->to < y->to ? -1 : x->to > y->to;
}

/* The references given, those to and from a note said both ways. */
static GSHSCENE_Result keep_references(Gpdfw_Document * document,
    const GPDFSCENE_Element * elements, size_t count) {
  Gpdfw_Structure * s = document->structure;
  const GPDF_Allocator * a = document->allocator;
  size_t most = 0;
  for (size_t i = 0; i < count; i++) {
    most += 2 * elements[i].reference_count;
  }
  if (!most) {
    return GSHSCENE_OK;
  }
  s->references = a->malloc_fn(a->ctx, most * sizeof *s->references);
  if (!s->references) {
    return GSHSCENE_ERR_OOM;
  }
  size_t used = 0;
  for (size_t i = 0; i < count; i++) {
    for (size_t k = 0; k < elements[i].reference_count; k++) {
      const size_t to = elements[i].references[k];
      s->references[used++] = (Reference){i, to};
      if (!strcmp(elements[i].type, "FENote") ||
          !strcmp(elements[to].type, "FENote")) {
        s->references[used++] = (Reference){to, i};
      }
    }
  }
  qsort(s->references, used, sizeof *s->references, by_ends);
  size_t kept = 0;
  for (size_t i = 0; i < used; i++) {
    if (!kept || by_ends(&s->references[kept - 1], &s->references[i])) {
      s->references[kept++] = s->references[i];
    }
  }
  s->reference_count = kept;
  return GSHSCENE_OK;
}

GSHSCENE_Result gpdfw_structure_set(Gpdfw_Document * document,
    const GPDFSCENE_Element * elements, size_t count, const char * language) {
  const GPDF_Allocator * a = document->allocator;
  if (document->structure || document->page_count || !elements || !count ||
      count > GPDFW_MOST_ELEMENTS || !gpdfw_is_utf8(language)) {
    return GSHSCENE_ERR_INVALID;
  }
  for (size_t i = 0; i < count; i++) {
    if (!is_type(elements[i].type) ||
        (elements[i].parent != GPDFSCENE_NO_PARENT &&
            elements[i].parent >= i) ||
        !gpdfw_is_utf8(elements[i].alternate) ||
        !gpdfw_is_utf8(elements[i].actual_text) ||
        !gpdfw_is_utf8(elements[i].language) ||
        elements[i].scope >= GPDFSCENE_SCOPE_COUNT ||
        (elements[i].scope && strcmp(elements[i].type, "TH")) ||
        elements[i].row_span > GPDFSCENE_MOST_SPAN ||
        elements[i].column_span > GPDFSCENE_MOST_SPAN ||
        ((elements[i].row_span || elements[i].column_span ||
             elements[i].header_count) &&
            strcmp(elements[i].type, "TH") &&
            strcmp(elements[i].type, "TD")) ||
        elements[i].numbering >= GPDFSCENE_NUMBERING_COUNT ||
        (elements[i].numbering && strcmp(elements[i].type, "L")) ||
        !headers_named(elements, count, i) ||
        !references_named(elements, count, i)) {
      return GSHSCENE_ERR_INVALID;
    }
  }
  if (document->accessible) {
    if (document->ua2 && document->conformance &&
        document->conformance != GPDFSCENE_CONFORMANCE_PDFA_4) {
      document->refusal =
          "PDF/UA-2: PDF/A parts 2 and 3 are of PDF 1.7, not 2.0";
      return GSHSCENE_ERR_UNSUPPORTED;
    }
    const GSHSCENE_Result allowed = gpdfw_ua_structure(
        a, elements, count, language, document->ua2, &document->refusal);
    if (allowed != GSHSCENE_OK) {
      return allowed;
    }
  }
  Gpdfw_Structure * s = a->calloc_fn(a->ctx, 1, sizeof *s);
  if (!s) {
    return GSHSCENE_ERR_OOM;
  }
  document->structure = s;
  s->elements = a->calloc_fn(a->ctx, count, sizeof *s->elements);
  s->count = s->elements ? count : 0;
  GSHSCENE_Result result =
      s->elements ? copy(a, language, &s->language) : GSHSCENE_ERR_OOM;
  for (size_t i = 0; i < s->count && result == GSHSCENE_OK; i++) {
    Element * e = &s->elements[i];
    e->parent = elements[i].parent;
    e->scope = elements[i].scope;
    e->row_span = elements[i].row_span;
    e->column_span = elements[i].column_span;
    e->numbering = elements[i].numbering;
    result = copy(a, elements[i].type, &e->type);
    if (result == GSHSCENE_OK && elements[i].header_count) {
      e->headers =
          a->malloc_fn(a->ctx, elements[i].header_count * sizeof *e->headers);
      if (!e->headers) {
        result = GSHSCENE_ERR_OOM;
      }
      else {
        memcpy(e->headers, elements[i].headers,
            elements[i].header_count * sizeof *e->headers);
        e->header_count = elements[i].header_count;
      }
    }
    if (result == GSHSCENE_OK) {
      result = copy(a, elements[i].alternate, &e->alternate);
    }
    if (result == GSHSCENE_OK) {
      result = copy(a, elements[i].actual_text, &e->actual_text);
    }
    if (result == GSHSCENE_OK) {
      result = copy(a, elements[i].language, &e->language);
    }
  }
  for (size_t i = 0; i < s->count && result == GSHSCENE_OK; i++) {
    for (size_t k = 0; k < s->elements[i].header_count; k++) {
      s->elements[s->elements[i].headers[k]].heads = true;
    }
  }
  if (result == GSHSCENE_OK) {
    result = keep_references(document, elements, count);
  }
  if (result != GSHSCENE_OK) {
    gpdfw_structure_clear(document);
  }
  return result;
}

GSHSCENE_Result gpdfw_marks_add(const GPDF_Allocator * allocator,
    Gpdfw_Document * document, Gpdfw_Marks * marks, size_t element) {
  if (marks->count == marks->capacity) {
    const size_t capacity = marks->capacity ? marks->capacity * 2 : 8;
    Gpdfw_Mark * grown = allocator->realloc_fn(
        allocator->ctx, marks->items, capacity * sizeof *grown);
    if (!grown) {
      return GSHSCENE_ERR_OOM;
    }
    marks->items = grown;
    marks->capacity = capacity;
  }
  marks->items[marks->count].element = element;
  marks->items[marks->count++].sequence = document->structure->sequence++;
  return GSHSCENE_OK;
}

void gpdfw_marks_free(const GPDF_Allocator * allocator, Gpdfw_Marks * marks) {
  release(allocator, marks->items);
  memset(marks, 0, sizeof *marks);
}

size_t gpdfw_structure_streams(const Gpdfw_Document * document) {
  return document->structure ? document->structure->stream_count : 0;
}

GSHSCENE_Result gpdfw_structure_take(Gpdfw_Document * document,
    Gpdfw_Marks * marks, size_t page, GPDF_Ref form) {
  Gpdfw_Structure * s = document->structure;
  const GPDF_Allocator * a = document->allocator;
  if (s->stream_count == s->stream_capacity) {
    const size_t capacity = s->stream_capacity ? s->stream_capacity * 2 : 8;
    Stream * grown =
        a->realloc_fn(a->ctx, s->streams, capacity * sizeof *grown);
    if (!grown) {
      return GSHSCENE_ERR_OOM;
    }
    s->streams = grown;
    s->stream_capacity = capacity;
  }
  Stream * stream = &s->streams[s->stream_count++];
  stream->marks = *marks;
  stream->page = page;
  stream->form = form;
  memset(marks, 0, sizeof *marks);
  return GSHSCENE_OK;
}

void gpdfw_structure_truncate(Gpdfw_Document * document, size_t streams) {
  Gpdfw_Structure * s = document->structure;
  while (s && s->stream_count > streams) {
    gpdfw_marks_free(document->allocator, &s->streams[--s->stream_count].marks);
  }
}

/* ---- The objects -------------------------------------------------------- */

GSHSCENE_Result gpdfw_structure_annotation(Gpdfw_Document * document,
    size_t element, size_t page, GPDF_Ref annotation) {
  Gpdfw_Structure * s = document->structure;
  const GPDF_Allocator * a = document->allocator;
  if (s->annotation_count == s->annotation_capacity) {
    const size_t capacity =
        s->annotation_capacity ? s->annotation_capacity * 2 : 8;
    Annotation * grown = a->realloc_fn(
        a->ctx, s->annotations, capacity * sizeof *grown);
    if (!grown) {
      return GSHSCENE_ERR_OOM;
    }
    s->annotations = grown;
    s->annotation_capacity = capacity;
  }
  s->annotations[s->annotation_count++] =
      (Annotation){element, page, annotation};
  return GSHSCENE_OK;
}

/* A text string: the bytes where they are ASCII, else UTF-16BE. */
GSHSCENE_Result gpdfw_text_string(Gpdfw_Document * document,
    const char * text, const GPDF_Object ** out) {
  const unsigned char * p = (const unsigned char *)text;
  size_t length = strlen(text);
  size_t high = 0;
  for (size_t i = 0; i < length; i++) {
    high += p[i] >= 0x80;
  }
  if (!high) {
    return gpdfw_result(
        gpdf_object_new_string(document->arena, text, length, out));
  }
  const GPDF_Allocator * a = document->allocator;
  unsigned char * wide = a->malloc_fn(a->ctx, 2 * length + 2);
  if (!wide) {
    return GSHSCENE_ERR_OOM;
  }
  size_t used = 0;
  wide[used++] = 0xfe;
  wide[used++] = 0xff;
  uint32_t point;
  while (*p && next_point(&p, &point)) {
    if (point > 0xffff) {
      const uint32_t first = 0xd800 + ((point - 0x10000) >> 10);
      wide[used++] = (unsigned char)(first >> 8);
      wide[used++] = (unsigned char)first;
      point = 0xdc00 + (point & 0x3ff);
    }
    wide[used++] = (unsigned char)(point >> 8);
    wide[used++] = (unsigned char)point;
  }
  GSHSCENE_Result result = gpdfw_result(
      gpdf_object_new_string(document->arena, wide, used, out));
  a->free_fn(a->ctx, wide);
  return result;
}

static GSHSCENE_Result reference(
    Gpdfw_Document * document, GPDF_Ref ref, const GPDF_Object ** out) {
  return gpdfw_result(
      gpdf_object_new_reference(document->arena, ref, out));
}

static GSHSCENE_Result integer(
    Gpdfw_Document * document, size_t value, const GPDF_Object ** out) {
  return gpdfw_result(gpdf_object_new_integer(
      document->arena, (int64_t)value, out));
}

/* A mark with where it is, for gathering each element's. */
typedef struct {
  size_t element;
  uint64_t sequence;
  size_t stream;
  size_t mcid;
} Placed;

static int by_element(const void * a, const void * b) {
  const Placed * x = a;
  const Placed * y = b;
  if (x->element != y->element) {
    return x->element < y->element ? -1 : 1;
  }
  return x->sequence < y->sequence ? -1 : x->sequence > y->sequence;
}

/* The /MCR that names one marked content sequence. */
static GSHSCENE_Result marked(Gpdfw_Document * document, const Placed * p,
    const GPDF_Object ** out) {
  const Stream * stream = &document->structure->streams[p->stream];
  static const char * const keys[4] = {"Type", "Pg", "MCID", "Stm"};
  const GPDF_Object * values[4] = {0};
  GSHSCENE_Result result = gpdfw_name(document, "MCR", &values[0]);
  if (result == GSHSCENE_OK) {
    result = reference(document, document->pages[stream->page], &values[1]);
  }
  if (result == GSHSCENE_OK) {
    result = integer(document, p->mcid, &values[2]);
  }
  if (result == GSHSCENE_OK && stream->form.number) {
    result = reference(document, stream->form, &values[3]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(
        document, keys, values, stream->form.number ? 4 : 3, out);
  }
  return result;
}

static int by_owner(const void * a, const void * b) {
  const Annotation * x = a;
  const Annotation * y = b;
  if (x->element != y->element) {
    return x->element < y->element ? -1 : 1;
  }
  return x->ref.number < y->ref.number ? -1 : x->ref.number > y->ref.number;
}

/* The /OBJR that names an annotation. */
static GSHSCENE_Result object_reference(Gpdfw_Document * document,
    const Annotation * annotation, const GPDF_Object ** out) {
  static const char * const keys[3] = {"Type", "Pg", "Obj"};
  const GPDF_Object * values[3] = {0};
  GSHSCENE_Result result = gpdfw_name(document, "OBJR", &values[0]);
  if (result == GSHSCENE_OK) {
    result =
        reference(document, document->pages[annotation->page], &values[1]);
  }
  if (result == GSHSCENE_OK) {
    result = reference(document, annotation->ref, &values[2]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, keys, values, 3, out);
  }
  return result;
}

/* A note has an identifier (PDF/UA), and so has a cell another names as its
 * header; the tree's root maps it back.  Fixed width, so the elements' order is
 * the names' order. */
static bool identified(const Element * e) {
  return e->heads || !strcmp(e->type, "Note");
}

static GSHSCENE_Result identifier(
    Gpdfw_Document * document, size_t index, const GPDF_Object ** out) {
  char name[12] = "elem";
  for (int digit = 10; digit >= 4; digit--, index /= 10) {
    name[digit] = (char)('0' + index % 10);
  }
  return gpdfw_result(
      gpdf_object_new_string(document->arena, name, 11, out));
}

/* The name tree of the notes' identifiers; `out` stays NULL with none. */
static GSHSCENE_Result id_tree(
    Gpdfw_Document * document, const GPDF_Object ** out) {
  const Gpdfw_Structure * s = document->structure;
  const GPDF_Allocator * a = document->allocator;
  size_t notes = 0;
  for (size_t i = 0; i < s->count; i++) {
    notes += identified(&s->elements[i]);
  }
  *out = NULL;
  if (!notes) {
    return GSHSCENE_OK;
  }
  const GPDF_Object ** names =
      a->malloc_fn(a->ctx, 2 * notes * sizeof *names);
  GSHSCENE_Result result = names ? GSHSCENE_OK : GSHSCENE_ERR_OOM;
  size_t used = 0;
  for (size_t i = 0; i < s->count && result == GSHSCENE_OK; i++) {
    if (identified(&s->elements[i])) {
      result = identifier(document, i, &names[used++]);
      if (result == GSHSCENE_OK) {
        result = reference(document, s->refs[i], &names[used++]);
      }
    }
  }
  static const char * const key[1] = {"Names"};
  const GPDF_Object * array = NULL;
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_array(document->arena, names, used, &array));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, key, &array, 1, out);
  }
  release(a, names);
  return result;
}

/* What a table cell heads and covers (14.8.5.7). */
static GSHSCENE_Result table_attributes(
    Gpdfw_Document * document, const Element * e, const GPDF_Object ** out) {
  static const char * const scopes[] = {"Row", "Column", "Both"};
  const char * keys[5] = {"O"};
  const GPDF_Object * values[5] = {0};
  size_t used = 1;
  GSHSCENE_Result result = gpdfw_name(document, "Table", &values[0]);
  if (result == GSHSCENE_OK && e->scope) {
    keys[used] = "Scope";
    result = gpdfw_name(document, scopes[e->scope - 1], &values[used++]);
  }
  if (result == GSHSCENE_OK && e->row_span) {
    keys[used] = "RowSpan";
    result = integer(document, e->row_span, &values[used++]);
  }
  if (result == GSHSCENE_OK && e->column_span) {
    keys[used] = "ColSpan";
    result = integer(document, e->column_span, &values[used++]);
  }
  if (result == GSHSCENE_OK && e->header_count) {
    const GPDF_Allocator * a = document->allocator;
    const GPDF_Object ** names =
        a->malloc_fn(a->ctx, e->header_count * sizeof *names);
    result = names ? GSHSCENE_OK : GSHSCENE_ERR_OOM;
    for (size_t i = 0; i < e->header_count && result == GSHSCENE_OK; i++) {
      result = identifier(document, e->headers[i], &names[i]);
    }
    if (result == GSHSCENE_OK) {
      keys[used] = "Headers";
      result = gpdfw_result(gpdf_object_new_array(
          document->arena, names, e->header_count, &values[used++]));
    }
    release(a, names);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, keys, values, used, out);
  }
  return result;
}

/* The attribute that says how a list's items are labeled. */
static GSHSCENE_Result list_attributes(Gpdfw_Document * document,
    uint32_t numbering, const GPDF_Object ** out) {
  static const char * const names[] = {"None", "Unordered", "Description",
      "Disc", "Circle", "Square", "Ordered", "Decimal", "UpperRoman",
      "LowerRoman", "UpperAlpha", "LowerAlpha"};
  static const char * const keys[2] = {"O", "ListNumbering"};
  const GPDF_Object * values[2] = {0};
  GSHSCENE_Result result = gpdfw_name(document, "List", &values[0]);
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, names[numbering - 1], &values[1]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, keys, values, 2, out);
  }
  return result;
}

/* Whether a type is only of PDF 1.7's namespace, which an element that names
 * none is in. */
static bool of_1_7(const char * type) {
  static const char * const only[] = {"Art", "BibEntry", "BlockQuote", "Code",
      "Index", "Private", "Quote", "Reference", "TOC", "TOCI"};
  for (size_t i = 0; i < sizeof only / sizeof *only; i++) {
    if (!strcmp(type, only[i])) {
      return true;
    }
  }
  return false;
}

/* The `Ref` array of element `index`; `out` stays NULL with none. */
static GSHSCENE_Result referred(
    Gpdfw_Document * document, size_t index, const GPDF_Object ** out) {
  const Gpdfw_Structure * s = document->structure;
  const GPDF_Allocator * a = document->allocator;
  size_t low = 0;
  size_t high = s->reference_count;
  while (low < high) {
    const size_t mid = low + (high - low) / 2;
    if (s->references[mid].from < index) {
      low = mid + 1;
    }
    else {
      high = mid;
    }
  }
  size_t count = 0;
  while (low + count < s->reference_count &&
      s->references[low + count].from == index) {
    count++;
  }
  *out = NULL;
  if (!count) {
    return GSHSCENE_OK;
  }
  const GPDF_Object ** items = a->malloc_fn(a->ctx, count * sizeof *items);
  GSHSCENE_Result result = items ? GSHSCENE_OK : GSHSCENE_ERR_OOM;
  for (size_t i = 0; i < count && result == GSHSCENE_OK; i++) {
    result =
        reference(document, s->refs[s->references[low + i].to], &items[i]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_array(document->arena, items, count, out));
  }
  release(a, items);
  return result;
}

/* One element's dictionary.  Its kids are its child elements in the caller's
 * order, which is the order of reading, and its own marked content, each
 * sequence before the first child painted after it. */
static GSHSCENE_Result element_object(Gpdfw_Document * document, size_t index,
    const Placed * own, size_t own_count, const size_t * first_child,
    const size_t * next_sibling, const uint64_t * first,
    const Annotation * annotations, size_t annotation_count,
    const GPDF_Object ** kids, const GPDF_Object ** out) {
  const Gpdfw_Structure * s = document->structure;
  const Element * e = &s->elements[index];
  size_t count = 0, at = 0;
  GSHSCENE_Result result = GSHSCENE_OK;
  for (size_t child = first_child[index];
       child != GPDFSCENE_NO_PARENT && result == GSHSCENE_OK;
       child = next_sibling[child]) {
    while (result == GSHSCENE_OK && at < own_count &&
        own[at].sequence < first[child]) {
      result = marked(document, &own[at++], &kids[count++]);
    }
    if (result == GSHSCENE_OK) {
      result = reference(document, s->refs[child], &kids[count++]);
    }
  }
  while (result == GSHSCENE_OK && at < own_count) {
    result = marked(document, &own[at++], &kids[count++]);
  }
  for (size_t i = 0; i < annotation_count && result == GSHSCENE_OK; i++) {
    result = object_reference(document, &annotations[i], &kids[count++]);
  }
  const char * keys[11] = {"Type", "S", "P", "K"};
  const GPDF_Object * values[11] = {0};
  size_t used = 4;
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "StructElem", &values[0]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, e->type, &values[1]);
  }
  if (result == GSHSCENE_OK) {
    result = reference(document,
        s->refs[e->parent == GPDFSCENE_NO_PARENT ? s->count : e->parent],
        &values[2]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_array(document->arena, kids, count, &values[3]));
  }
  const char * const names[3] = {"Alt", "ActualText", "Lang"};
  const char * const texts[3] = {e->alternate, e->actual_text, e->language};
  for (int i = 0; i < 3 && result == GSHSCENE_OK; i++) {
    if (texts[i]) {
      keys[used] = names[i];
      result = gpdfw_text_string(document, texts[i], &values[used++]);
    }
  }
  if (result == GSHSCENE_OK &&
      (e->scope || e->row_span || e->column_span || e->header_count)) {
    keys[used] = "A";
    result = table_attributes(document, e, &values[used++]);
  }
  if (result == GSHSCENE_OK && e->numbering) {
    keys[used] = "A";
    result = list_attributes(document, e->numbering, &values[used++]);
  }
  if (result == GSHSCENE_OK && s->namespace_ref.number && !of_1_7(e->type)) {
    keys[used] = "NS";
    result = reference(document, s->namespace_ref, &values[used++]);
  }
  const GPDF_Object * refers = NULL;
  if (result == GSHSCENE_OK) {
    result = referred(document, index, &refers);
  }
  if (result == GSHSCENE_OK && refers) {
    keys[used] = "Ref";
    values[used++] = refers;
  }
  if (result == GSHSCENE_OK && identified(e)) {
    keys[used] = "ID";
    result = identifier(document, index, &values[used++]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, keys, values, used, out);
  }
  return result;
}

/* The catalog with the tree, the marking and the language named. */
static GSHSCENE_Result name_in_catalog(Gpdfw_Document * document) {
  const Gpdfw_Structure * s = document->structure;
  GPDF_Ref ref;
  GSHSCENE_Result result = gpdfw_result(gpdf_object_reference(
      gpdf_dictionary_find(gpdf_doc_trailer(document->doc), "Root"), &ref));
  static const char * const names[3] = {"StructTreeRoot", "MarkInfo", "Lang"};
  const GPDF_Object * values[3] = {0};
  if (result == GSHSCENE_OK) {
    result = reference(document, s->refs[s->count], &values[0]);
  }
  const GPDF_Object * yes = NULL;
  static const char * const marked_key[1] = {"Marked"};
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_boolean(document->arena, true, &yes));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, marked_key, &yes, 1, &values[1]);
  }
  if (result == GSHSCENE_OK && s->language) {
    result = gpdfw_text_string(document, s->language, &values[2]);
  }
  if (result == GSHSCENE_OK) {
    result =
        gpdfw_put(document, ref, names, values, s->language ? 3 : 2);
  }
  return result;
}

/* Numbers for the objects, which name each other. */
static GSHSCENE_Result reserve(Gpdfw_Document * document) {
  Gpdfw_Structure * s = document->structure;
  const GPDF_Allocator * a = document->allocator;
  if (s->refs) {
    return GSHSCENE_OK;
  }
  GPDF_Ref * refs = a->calloc_fn(a->ctx, s->count + 2, sizeof *refs);
  if (!refs) {
    return GSHSCENE_ERR_OOM;
  }
  const GPDF_Object * null = NULL;
  GSHSCENE_Result result =
      gpdfw_result(gpdf_object_new_null(document->arena, &null));
  for (size_t i = 0; i < s->count + 2 && result == GSHSCENE_OK; i++) {
    result = gpdfw_result(gpdf_doc_add(document->doc, null, &refs[i]));
  }
  if (result != GSHSCENE_OK) {
    a->free_fn(a->ctx, refs);
    return result;
  }
  s->refs = refs;
  return GSHSCENE_OK;
}

/* PDF 2.0's standard structure namespace (ISO 32000-2 14.8.6), and `array`
 * of it for the tree's root. */
static GSHSCENE_Result name_space(
    Gpdfw_Document * document, const GPDF_Object ** array) {
  static const char uri[] = "http://iso.org/pdf2/ssn";
  static const char * const keys[2] = {"Type", "NS"};
  Gpdfw_Structure * s = document->structure;
  const GPDF_Object * values[2] = {0};
  const GPDF_Object * object = NULL;
  const GPDF_Object * named = NULL;
  GSHSCENE_Result result = gpdfw_name(document, "Namespace", &values[0]);
  if (result == GSHSCENE_OK) {
    result = gpdfw_text_string(document, uri, &values[1]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, keys, values, 2, &object);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(s->namespace_ref.number
            ? gpdf_doc_set(document->doc, s->namespace_ref, object)
            : gpdf_doc_add(document->doc, object, &s->namespace_ref));
  }
  if (result == GSHSCENE_OK) {
    result = reference(document, s->namespace_ref, &named);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_array(document->arena, &named, 1, array));
  }
  return result;
}

/* The parent tree (14.7.4.4): each stream's elements by their MCIDs. */
static GSHSCENE_Result parent_tree(Gpdfw_Document * document,
    const GPDF_Object ** scratch, GPDF_Ref ref) {
  const Gpdfw_Structure * s = document->structure;
  const GPDF_Object ** nums = scratch;
  const size_t keys_used = s->stream_count + s->annotation_count;
  const GPDF_Object ** row = scratch + 2 * keys_used;
  GSHSCENE_Result result = GSHSCENE_OK;
  for (size_t i = 0; i < s->stream_count && result == GSHSCENE_OK; i++) {
    const Gpdfw_Marks * marks = &s->streams[i].marks;
    for (size_t k = 0; k < marks->count && result == GSHSCENE_OK; k++) {
      result = reference(
          document, s->refs[marks->items[k].element], &row[k]);
    }
    if (result == GSHSCENE_OK) {
      result = integer(document, i, &nums[2 * i]);
    }
    if (result == GSHSCENE_OK) {
      result = gpdfw_result(gpdf_object_new_array(
          document->arena, row, marks->count, &nums[2 * i + 1]));
    }
  }
  /* An annotation's key names its element itself. */
  for (size_t i = 0; i < s->annotation_count && result == GSHSCENE_OK; i++) {
    const size_t key = s->stream_count + i;
    static const char * const struct_parent[1] = {"StructParent"};
    const GPDF_Object * value = NULL;
    result = integer(document, key, &value);
    if (result == GSHSCENE_OK) {
      nums[2 * key] = value;
      result = reference(document, s->refs[s->annotations[i].element],
          &nums[2 * key + 1]);
    }
    if (result == GSHSCENE_OK) {
      result = gpdfw_put(
          document, s->annotations[i].ref, struct_parent, &value, 1);
    }
  }
  static const char * const keys[1] = {"Nums"};
  const GPDF_Object * values[1] = {0};
  const GPDF_Object * tree = NULL;
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_array(
        document->arena, nums, 2 * keys_used, &values[0]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, keys, values, 1, &tree);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_doc_set(document->doc, ref, tree));
  }
  return result;
}

GSHSCENE_Result gpdfw_structure_finish(Gpdfw_Document * document) {
  Gpdfw_Structure * s = document->structure;
  if (!s) {
    return GSHSCENE_OK;
  }
  GSHSCENE_Result result = reserve(document);
  if (result != GSHSCENE_OK) {
    return result;
  }
  const GPDF_Allocator * a = document->allocator;
  size_t marks = 0;
  for (size_t i = 0; i < s->stream_count; i++) {
    marks += s->streams[i].marks.count;
  }
  const size_t n = s->count;
  Placed * placed = a->malloc_fn(a->ctx, (marks + 1) * sizeof *placed);
  size_t * links = a->malloc_fn(a->ctx, 2 * n * sizeof *links);
  uint64_t * first = a->malloc_fn(a->ctx, n * sizeof *first);
  const size_t l = s->annotation_count;
  Annotation * owned = a->malloc_fn(a->ctx, (l + 1) * sizeof *owned);
  /* Room for any element's kids, the root's, or the parent tree's arrays. */
  const GPDF_Object ** scratch = a->malloc_fn(a->ctx,
      (marks + n + 2 * s->stream_count + 3 * l + 1) * sizeof *scratch);
  result = placed && links && first && owned && scratch ? GSHSCENE_OK
                                                        : GSHSCENE_ERR_OOM;
  const GPDF_Object * namespaces = NULL;
  if (result == GSHSCENE_OK && document->ua2) {
    result = name_space(document, &namespaces);
  }
  if (result == GSHSCENE_OK) {
    size_t used = 0;
    for (size_t i = 0; i < s->stream_count; i++) {
      for (size_t k = 0; k < s->streams[i].marks.count; k++) {
        const Gpdfw_Mark * m = &s->streams[i].marks.items[k];
        placed[used++] = (Placed){m->element, m->sequence, i, k};
      }
    }
    qsort(placed, used, sizeof *placed, by_element);
    if (l) {
      memcpy(owned, s->annotations, l * sizeof *owned);
      qsort(owned, l, sizeof *owned, by_owner);
    }
    size_t * first_child = links;
    size_t * next_sibling = links + n;
    size_t root_first = GPDFSCENE_NO_PARENT;
    for (size_t i = 0; i < n; i++) {
      first_child[i] = GPDFSCENE_NO_PARENT;
      first[i] = UINT64_MAX;
    }
    for (size_t i = used; i > 0; i--) {
      first[placed[i - 1].element] = placed[i - 1].sequence;
    }
    /* A child comes after its parent, so going back keeps the order and has
     * each subtree done before it is added to its parent. */
    for (size_t i = n; i > 0; i--) {
      const size_t parent = s->elements[i - 1].parent;
      size_t * head = parent == GPDFSCENE_NO_PARENT ? &root_first
                                                    : &first_child[parent];
      next_sibling[i - 1] = *head;
      *head = i - 1;
      if (parent != GPDFSCENE_NO_PARENT && first[i - 1] < first[parent]) {
        first[parent] = first[i - 1];
      }
    }
    size_t at = 0;
    size_t link = 0;
    for (size_t i = 0; i < n && result == GSHSCENE_OK; i++) {
      size_t links_of = 0;
      while (link + links_of < l && owned[link + links_of].element == i) {
        links_of++;
      }
      size_t own = 0;
      while (at + own < used && placed[at + own].element == i) {
        own++;
      }
      const GPDF_Object * object = NULL;
      result = element_object(document, i, placed + at, own, first_child,
          next_sibling, first, owned + link, links_of, scratch, &object);
      link += links_of;
      if (result == GSHSCENE_OK) {
        result = gpdfw_result(
            gpdf_doc_set(document->doc, s->refs[i], object));
      }
      at += own;
    }
    size_t roots = 0;
    for (size_t i = root_first;
         i != GPDFSCENE_NO_PARENT && result == GSHSCENE_OK;
         i = next_sibling[i]) {
      result = reference(document, s->refs[i], &scratch[roots++]);
    }
    const char * keys[6] = {
        "Type", "K", "ParentTree", "ParentTreeNextKey"};
    const GPDF_Object * values[6] = {0};
    const GPDF_Object * identifiers = NULL;
    size_t entries = 4;
    const GPDF_Object * root = NULL;
    if (result == GSHSCENE_OK) {
      result = gpdfw_name(document, "StructTreeRoot", &values[0]);
    }
    if (result == GSHSCENE_OK) {
      result = gpdfw_result(gpdf_object_new_array(
          document->arena, scratch, roots, &values[1]));
    }
    if (result == GSHSCENE_OK) {
      result = reference(document, s->refs[n + 1], &values[2]);
    }
    if (result == GSHSCENE_OK) {
      result = integer(document, s->stream_count + l, &values[3]);
    }
    if (result == GSHSCENE_OK) {
      result = id_tree(document, &identifiers);
    }
    if (identifiers) {
      keys[entries] = "IDTree";
      values[entries++] = identifiers;
    }
    if (namespaces) {
      keys[entries] = "Namespaces";
      values[entries++] = namespaces;
    }
    if (result == GSHSCENE_OK) {
      result = gpdfw_dictionary(document, keys, values, entries, &root);
    }
    if (result == GSHSCENE_OK) {
      result = gpdfw_result(gpdf_doc_set(document->doc, s->refs[n], root));
    }
  }
  if (result == GSHSCENE_OK) {
    result = parent_tree(document, scratch, s->refs[n + 1]);
  }
  if (result == GSHSCENE_OK) {
    result = name_in_catalog(document);
  }
  release(a, placed);
  release(a, links);
  release(a, first);
  release(a, owned);
  release(a, scratch);
  return result;
}

GSHSCENE_Result gpdfw_structure_ref(
    Gpdfw_Document * document, size_t element, GPDF_Ref * out) {
  const GSHSCENE_Result result = reserve(document);
  if (result == GSHSCENE_OK) {
    *out = document->structure->refs[element];
  }
  return result;
}

size_t gpdfw_structure_parent(
    const Gpdfw_Document * document, size_t element) {
  return document->structure->elements[element].parent;
}

const char * gpdfw_structure_alternate(
    const Gpdfw_Document * document, size_t element) {
  return document->structure->elements[element].alternate;
}

void gpdfw_structure_own_content(
    const Gpdfw_Document * document, bool * out) {
  const Gpdfw_Structure * s = document->structure;
  memset(out, 0, s->count * sizeof *out);
  for (size_t i = 0; i < s->stream_count; i++) {
    for (size_t k = 0; k < s->streams[i].marks.count; k++) {
      out[s->streams[i].marks.items[k].element] = true;
    }
  }
  for (size_t i = 0; i < s->annotation_count; i++) {
    out[s->annotations[i].element] = true;
  }
}

bool gpdfw_structure_has_language(const Gpdfw_Document * document) {
  return document->structure && document->structure->language;
}
