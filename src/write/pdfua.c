/*
 * Copyright (C) 2026 Corey Pennycuff
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * This file is part of Ghoti.io PDF Scene, free software under version 3 of
 * the GNU Lesser General Public License; see COPYING.LESSER.
 */

/*
 * What PDF/UA-1 (ISO 14289-1) and PDF/UA-2 (ISO 14289-2) ask of the structure
 * a caller gives, and of the document as a whole.  What a machine cannot judge, such as whether the
 * alternate text of a figure says what the figure shows, is the caller's.
 */

#include "internal.h"
#include <ghoti.io/pdf/metadata.h>
#include <stdint.h>
#include <string.h>

static bool among(const char * type, const char * list) {
  const size_t length = strlen(type);
  for (const char * at = list; (at = strstr(at, type)) != NULL; at += length) {
    if ((at == list || at[-1] == ' ') &&
        (at[length] == ' ' || at[length] == '\0')) {
      return true;
    }
  }
  return false;
}

/* The standard structure types (ISO 32000-1 14.8.4). */
static const char * const STANDARD =
    "Document Part Art Sect Div BlockQuote Caption TOC TOCI Index NonStruct "
    "Private H H1 H2 H3 H4 H5 H6 P L LI Lbl LBody Table TR TH TD THead TBody "
    "TFoot Span Quote Note Reference BibEntry Code Link Annot Ruby RB RT RP "
    "Warichu WT WP Figure Formula Form";

/* Where an element of `type` may be, and what may be in it. */
static bool nested(const char * type, const char * parent) {
  if (parent && !strcmp(parent, "Table") &&
      !among(type, "TR THead TBody TFoot Caption")) {
    return false;
  }
  if (parent && among(parent, "THead TBody TFoot") && strcmp(type, "TR")) {
    return false;
  }
  if (parent && !strcmp(parent, "TR") && !among(type, "TH TD")) {
    return false;
  }
  if (parent && !strcmp(parent, "L") && !among(type, "L LI Caption")) {
    return false;
  }
  if (parent && !strcmp(parent, "LI") && !among(type, "Lbl LBody")) {
    return false;
  }
  if (parent && !strcmp(parent, "TOC") && !among(type, "TOC TOCI Caption")) {
    return false;
  }
  if (!strcmp(type, "TR")) {
    return parent && among(parent, "Table THead TBody TFoot");
  }
  if (among(type, "TH TD")) {
    return parent && !strcmp(parent, "TR");
  }
  if (among(type, "THead TBody TFoot")) {
    return parent && !strcmp(parent, "Table");
  }
  if (!strcmp(type, "LI")) {
    return parent && !strcmp(parent, "L");
  }
  if (among(type, "LBody")) {
    return parent && !strcmp(parent, "LI");
  }
  if (!strcmp(type, "TOCI")) {
    return parent && !strcmp(parent, "TOC");
  }
  return true;
}

/*
 * What may hold what under PDF/UA-2 (ISO/TS 32005), as a checker's verdicts on
 * each pair say, and that an `LI` holds no content itself (ISO 14289-2
 * 8.2.5.25).  Bit `i` of `children` allows the type of row `i`; `content`
 * says whether marked content or an annotation may be directly inside; and an
 * element that has such content may not also hold the types of `grouping`.
 * `Part`, `Div` and `NonStruct` are looked through: what they hold is held by
 * what holds them.  `Hn` is `H1` and every deeper level.
 */
typedef struct {
  const char * type;
  bool content;
  uint64_t children;
  const char * grouping;
} Type;

#define SPANNING "DocumentFragment Aside P Hn Title Form L Table Caption BlockQuote"

static const Type TYPES[] = {
    {"Document", false, 0x237e0240707ffu, NULL},
    {"DocumentFragment", false, 0x237e0240707ffu, NULL},
    {"Part", false, 0x237e0240707ffu, NULL},
    {"Sect", false, 0x2b7f0240717feu, NULL},
    {"Div", false, 0x237e0240707ffu, NULL},
    {"Aside", true, 0x2b7f0240715dfu, NULL},
    {"NonStruct", false, 0x237e0240707ffu, NULL},
    {"P", true, 0x3e0e0248ffc40u, NULL},
    {"Hn", true, 0x3e0e0008ffc48u, NULL},
    {"Title", true, 0x3e0f0248ff4f4u, NULL},
    {"FENote", true, 0x3f3f0248ffcfeu, "DocumentFragment Caption"},
    {"Sub", true, 0x3e0e0048ff440u, NULL},
    {"Lbl", true, 0x3e0e0008fec40u, NULL},
    {"Span", true, 0x3e0e0008ffc40u, NULL},
    {"Em", true, 0x3e0e0008ffc40u, NULL},
    {"Strong", true, 0x3e0e0008ffc40u, NULL},
    {"Link", true, 0x3e3f0248ffffeu, SPANNING},
    {"Annot", true, 0x3e3f0248ffffeu, SPANNING " Reference"},
    {"Form", true, 0x3a0f024001454u, "L Table Figure Formula Reference Code"},
    {"Ruby", true, 0x200000700040u, NULL},
    {"RB", true, 0xe0800007e840u, NULL},
    {"RT", true, 0xe0800007e840u, NULL},
    {"RP", true, 0xe0800007e840u, NULL},
    {"Warichu", true, 0x200003000040u, NULL},
    {"WT", true, 0xe0800007e840u, NULL},
    {"WP", true, 0xe0800007e840u, NULL},
    {"L", false, 0x20900c000040u, NULL},
    {"LI", false, 0x208010001050u, NULL},
    {"LBody", true, 0x3f3f0248fedfcu, NULL},
    {"Table", false, 0x209e40000040u, NULL},
    {"TR", false, 0x208180000040u, NULL},
    {"TH", true, 0x3f1e0248ff5d8u, NULL},
    {"TD", true, 0x3f1e0248ff5d8u, NULL},
    {"THead", false, 0x208040000040u, NULL},
    {"TBody", false, 0x208040000040u, NULL},
    {"TFoot", false, 0x208040000040u, NULL},
    {"Caption", true, 0x3f3e0248ffdfeu, "DocumentFragment"},
    {"Figure", true, 0x3f3f0248ff5fcu, NULL},
    {"Formula", true, 0x3f2f0248ffdf4u, NULL},
    {"Artifact", true, 0x3ffffffffffffu, NULL},
    {"Art", false, 0x2b6f0240717feu, NULL},
    {"BlockQuote", true, 0x2b7f0240715dfu, NULL},
    {"TOC", false, 0x2c9000000044u, NULL},
    {"TOCI", false, 0xa480000210d0u, NULL},
    {"Index", false, 0xa0f0240205dcu, NULL},
    {"Private", true, 0x3ffffffffffffu, NULL},
    {"Quote", true, 0x3e0e0008ffc50u, NULL},
    {"Reference", true, 0x3e3f0248ffffeu, SPANNING},
    {"BibEntry", true, 0x1e0e0008ffcd4u, NULL},
    {"Code", true, 0x3f3f0248ffcfeu, "DocumentFragment"},
};

#define TYPE_COUNT (sizeof TYPES / sizeof *TYPES)

/* The level of `H1`, `H2` and so on; 0 for any other type. */
static unsigned heading(const char * type) {
  unsigned level = 0;
  if (type[0] != 'H' || type[1] < '1' || type[1] > '9') {
    return 0;
  }
  for (const char * p = type + 1; *p; p++) {
    if (*p < '0' || *p > '9' || level > 100000) {
      return 0;
    }
    level = level * 10 + (unsigned)(*p - '0');
  }
  return level;
}

static const char * general(const char * type) {
  return heading(type) ? "Hn" : type;
}

/* The row of a type, or TYPE_COUNT. */
static size_t row_of(const char * type) {
  size_t i = 0;
  while (i < TYPE_COUNT && strcmp(TYPES[i].type, general(type))) {
    i++;
  }
  return i;
}

static bool transparent(const char * type) {
  return among(type, "Part Div NonStruct");
}

/* The columns a table has at most. */
#define MOST_COLUMNS 1000

/* A table as its rows are laid out: each column is taken until a row. */
typedef struct {
  size_t until[MOST_COLUMNS];
  size_t width; /* As the first row has it. */
  size_t row;
} Grid;

/* The cells of one row go into the columns left free, and must fill them. */
static bool row_fits(Grid * grid, const GPDFSCENE_Element * elements,
    const size_t * first_child, const size_t * next_sibling, size_t row) {
  size_t column = 0;
  size_t end = 0;
  for (size_t cell = first_child[row]; cell != GPDFSCENE_NO_PARENT;
       cell = next_sibling[cell]) {
    if (!among(elements[cell].type, "TH TD")) {
      continue;
    }
    const size_t rows = elements[cell].row_span ? elements[cell].row_span : 1;
    const size_t columns =
        elements[cell].column_span ? elements[cell].column_span : 1;
    while (column < MOST_COLUMNS && grid->until[column] > grid->row) {
      column++;
    }
    if (column + columns > MOST_COLUMNS) {
      return false;
    }
    for (size_t i = column; i < column + columns; i++) {
      if (grid->until[i] > grid->row) {
        return false;
      }
      grid->until[i] = grid->row + rows;
    }
    column += columns;
  }
  while (end < MOST_COLUMNS && grid->until[end] > grid->row) {
    end++;
  }
  if (!grid->row) {
    grid->width = end;
  }
  /* Cells go to the first free column, so a row that ends where the others do
   * has no gap. */
  if (!end || end != grid->width) {
    return false;
  }
  grid->row++;
  return true;
}

/* A table's rows are its own and those of its groups, in their order. */
static bool table_fits(Grid * grid, const GPDFSCENE_Element * elements,
    const size_t * first_child, const size_t * next_sibling, size_t table) {
  memset(grid, 0, sizeof *grid);
  for (size_t child = first_child[table]; child != GPDFSCENE_NO_PARENT;
       child = next_sibling[child]) {
    const char * type = elements[child].type;
    if (!strcmp(type, "TR")) {
      if (!row_fits(grid, elements, first_child, next_sibling, child)) {
        return false;
      }
    }
    else if (among(type, "THead TBody TFoot")) {
      for (size_t row = first_child[child]; row != GPDFSCENE_NO_PARENT;
           row = next_sibling[row]) {
        if (!strcmp(elements[row].type, "TR") &&
            !row_fits(grid, elements, first_child, next_sibling, row)) {
          return false;
        }
      }
    }
  }
  /* No cell reaches below the last row. */
  for (size_t i = 0; i < MOST_COLUMNS; i++) {
    if (grid->until[i] > grid->row) {
      return false;
    }
  }
  return true;
}

/* The element after `at` in the order of reading, or NONE. */
static size_t following(const GPDFSCENE_Element * elements,
    const size_t * first_child, const size_t * next_sibling, size_t at) {
  if (first_child[at] != GPDFSCENE_NO_PARENT) {
    return first_child[at];
  }
  while (at != GPDFSCENE_NO_PARENT &&
      next_sibling[at] == GPDFSCENE_NO_PARENT) {
    at = elements[at].parent;
  }
  return at == GPDFSCENE_NO_PARENT ? at : next_sibling[at];
}

/* Whether the children of `at` are of these types, one each and no more. */
static bool sequence(const GPDFSCENE_Element * elements,
    const size_t * first_child, const size_t * next_sibling, size_t at,
    const char * const * types, size_t count) {
  size_t child = first_child[at];
  for (size_t i = 0; i < count; i++, child = next_sibling[child]) {
    if (child == GPDFSCENE_NO_PARENT ||
        strcmp(elements[child].type, types[i])) {
      return false;
    }
  }
  return child == GPDFSCENE_NO_PARENT;
}

/* What an element's children may be in number and order. */
static const char * children_fit(const GPDFSCENE_Element * elements,
    const size_t * first_child, const size_t * next_sibling, size_t at) {
  static const char * const ruby[] = {"RB", "RT"};
  static const char * const spoken[] = {"RB", "RP", "RT", "RP"};
  static const char * const warichu[] = {"WP", "WT", "WP"};
  const char * type = elements[at].type;
  size_t captions = 0, heads = 0, feet = 0, sects = 0;
  bool labeled = false;
  for (size_t child = first_child[at]; child != GPDFSCENE_NO_PARENT;
       child = next_sibling[child]) {
    const char * kid = elements[child].type;
    if (!strcmp(kid, "Caption")) {
      captions++;
      if (child != first_child[at] &&
          next_sibling[child] != GPDFSCENE_NO_PARENT) {
        return "PDF/UA-2: a Caption is neither first nor last";
      }
    }
    heads += !strcmp(kid, "THead");
    feet += !strcmp(kid, "TFoot");
    sects += !strcmp(kid, "Sect");
    for (size_t part = strcmp(kid, "LI") ? GPDFSCENE_NO_PARENT
                                         : first_child[child];
         part != GPDFSCENE_NO_PARENT; part = next_sibling[part]) {
      labeled = labeled || !strcmp(elements[part].type, "Lbl");
    }
  }
  if (captions > 1 && !among(type, "Sect Private")) {
    return "PDF/UA-2: two Captions under one element";
  }
  if (!strcmp(type, "Table") && (heads > 1 || feet > 1)) {
    return "PDF/UA-2: a table has two THead or two TFoot";
  }
  if (heading(type) && sects > 1) {
    return "PDF/UA-2: a heading has two Sect";
  }
  if (!strcmp(type, "L") && labeled &&
      elements[at].numbering <= GPDFSCENE_NUMBERING_NONE) {
    return "PDF/UA-2: a list with labels does not say its ListNumbering";
  }
  if ((!strcmp(type, "Ruby") &&
          !sequence(elements, first_child, next_sibling, at, ruby, 2) &&
          !sequence(elements, first_child, next_sibling, at, spoken, 4)) ||
      (!strcmp(type, "Warichu") &&
          !sequence(elements, first_child, next_sibling, at, warichu, 3))) {
    return "PDF/UA-2: the parts of a Ruby or Warichu are not in their order";
  }
  return NULL;
}

static bool private_in(const char * text) {
  return text && gpdfw_has_private(text, strlen(text));
}

/* What PDF/UA-2 asks of the tree beyond what both parts do.  `first_child` and
 * `next_sibling` have each element that is not transparent under the nearest
 * one above it that is not.  `referring` is scratch, one for each element. */
static const char * part_two(const GPDFSCENE_Element * elements, size_t count,
    const char * language, const size_t * effective,
    const size_t * first_child, const size_t * next_sibling,
    size_t * referring) {
  if (private_in(language)) {
    return "PDF/UA-2: a private use character in the language";
  }
  for (size_t i = 0; i < count; i++) {
    referring[i] = elements[i].reference_count;
  }
  /* A child comes after its parent. */
  for (size_t i = count; i > 1; i--) {
    if (elements[i - 1].parent != GPDFSCENE_NO_PARENT) {
      referring[elements[i - 1].parent] += referring[i - 1];
    }
  }
  for (size_t i = 0; i < count; i++) {
    const GPDFSCENE_Element * e = &elements[i];
    const size_t row = row_of(e->type);
    if (e->parent == GPDFSCENE_NO_PARENT &&
        (i || strcmp(e->type, "Document"))) {
      return "PDF/UA-2: the root is not one Document";
    }
    if (!strcmp(e->type, "H") || !strcmp(e->type, "Note")) {
      return "PDF/UA-2: H and Note are not allowed; use H1 and FENote";
    }
    if (row == TYPE_COUNT) {
      return "PDF/UA-2: a structure type is not a standard one";
    }
    if (e->parent != GPDFSCENE_NO_PARENT &&
        !(TYPES[row_of(elements[effective[i]].type)].children >> row & 1)) {
      return "PDF/UA-2: an element is not allowed where it is";
    }
    if (!strcmp(e->type, "TOCI") && !referring[i]) {
      return "PDF/UA-2: a TOCI refers to nothing";
    }
    if (private_in(e->alternate) || private_in(e->actual_text) ||
        private_in(e->language)) {
      return "PDF/UA-2: a private use character in an element's text";
    }
    if (!transparent(e->type)) {
      const char * why =
          children_fit(elements, first_child, next_sibling, i);
      if (why) {
        return why;
      }
    }
  }
  return NULL;
}

GSHSCENE_Result gpdfw_ua_structure(const GPDF_Allocator * allocator,
    const GPDFSCENE_Element * elements, size_t count, const char * language,
    bool ua2, const char ** why) {
  if (!language || !*language) {
    *why = "PDF/UA: the document has no language";
    return GSHSCENE_ERR_UNSUPPORTED;
  }
  /* Children in the array's order, to walk the tree as it is read. */
  size_t * links = allocator->malloc_fn(allocator->ctx, 7 * count * sizeof *links);
  Grid * grid = allocator->malloc_fn(allocator->ctx, sizeof *grid);
  GSHSCENE_Result result =
      links && grid ? GSHSCENE_OK : GSHSCENE_ERR_OOM;
  size_t root = GPDFSCENE_NO_PARENT;
  size_t * first_child = NULL;
  size_t * next_sibling = NULL;
  /* The same with what is transparent looked through. */
  size_t * held = NULL;
  size_t * held_next = NULL;
  size_t * effective = NULL;
  size_t * last = NULL;
  size_t * scratch = NULL; /* Plain H under each parent, then references. */
  if (result == GSHSCENE_OK) {
    first_child = links;
    next_sibling = links + count;
    held = links + 2 * count;
    held_next = links + 3 * count;
    effective = links + 4 * count;
    last = links + 5 * count;
    scratch = links + 6 * count;
    for (size_t i = 0; i < count; i++) {
      first_child[i] = held[i] = held_next[i] = last[i] = GPDFSCENE_NO_PARENT;
    }
    for (size_t i = count; i > 0; i--) {
      const size_t parent = elements[i - 1].parent;
      size_t * head =
          parent == GPDFSCENE_NO_PARENT ? &root : &first_child[parent];
      next_sibling[i - 1] = *head;
      *head = i - 1;
    }
    for (size_t i = 0; i < count; i++) {
      const size_t parent = elements[i].parent;
      effective[i] = parent == GPDFSCENE_NO_PARENT ? parent
          : transparent(elements[parent].type) &&
              effective[parent] != GPDFSCENE_NO_PARENT
          ? effective[parent]
          : parent;
    }
    for (size_t at = root; at != GPDFSCENE_NO_PARENT;
         at = following(elements, first_child, next_sibling, at)) {
      const size_t parent = effective[at];
      if (parent == GPDFSCENE_NO_PARENT || transparent(elements[at].type)) {
        continue;
      }
      if (last[parent] == GPDFSCENE_NO_PARENT) {
        held[parent] = at;
      }
      else {
        held_next[last[parent]] = at;
      }
      last[parent] = at;
    }
  }
  for (size_t i = 0; i < count && result == GSHSCENE_OK; i++) {
    const GPDFSCENE_Element * e = &elements[i];
    const char * parent = e->parent == GPDFSCENE_NO_PARENT
        ? NULL
        : elements[e->parent].type;
    if (!ua2 && !among(e->type, STANDARD)) {
      *why = "PDF/UA: a structure type is not a standard one";
      result = GSHSCENE_ERR_UNSUPPORTED;
    }
    else if (!ua2 && !nested(e->type, parent)) {
      *why = "PDF/UA: an element is not allowed where it is";
      result = GSHSCENE_ERR_UNSUPPORTED;
    }
    else if (!strcmp(e->type, "TH") && e->scope == GPDFSCENE_SCOPE_NONE) {
      *why = "PDF/UA: a TH has no scope";
      result = GSHSCENE_ERR_UNSUPPORTED;
    }
    else if (among(e->type, "Figure Formula") &&
        !(e->alternate && *e->alternate) &&
        !(e->actual_text && *e->actual_text)) {
      *why = "PDF/UA: a Figure or Formula has no alternate or actual text";
      result = GSHSCENE_ERR_UNSUPPORTED;
    }
  }
  if (ua2 && result == GSHSCENE_OK) {
    const char * said = part_two(elements, count, language, effective, held,
        held_next, scratch);
    if (said) {
      *why = said;
      result = GSHSCENE_ERR_UNSUPPORTED;
    }
  }
  for (size_t i = 0; i < count && result == GSHSCENE_OK; i++) {
    if (!strcmp(elements[i].type, "Table") &&
        !table_fits(grid, elements, held, held_next, i)) {
      *why = "PDF/UA: a table's cells do not fill its rows alike";
      result = GSHSCENE_ERR_UNSUPPORTED;
    }
  }
  /* Headings step down a level at a time, from H1, or are all plain H, one to
   * a parent. */
  if (result == GSHSCENE_OK) {
    size_t * headings = scratch;
    memset(headings, 0, count * sizeof *headings);
    size_t top_headings = 0;
    unsigned level = 0;
    bool numbered = false;
    bool plain = false;
    for (size_t at = root; at != GPDFSCENE_NO_PARENT;
         at = following(elements, first_child, next_sibling, at)) {
      const char * type = elements[at].type;
      if (!strcmp(type, "H")) {
        const size_t parent = elements[at].parent;
        size_t * n =
            parent == GPDFSCENE_NO_PARENT ? &top_headings : &headings[parent];
        plain = true;
        if (++*n > 1) {
          *why = "PDF/UA: two H headings under one element";
          result = GSHSCENE_ERR_UNSUPPORTED;
        }
      }
      else if (heading(type)) {
        numbered = true;
        if (heading(type) > level + 1) {
          *why = "PDF/UA: a heading level is skipped";
          result = GSHSCENE_ERR_UNSUPPORTED;
        }
        level = heading(type);
      }
    }
    if (numbered && plain) {
      *why = "PDF/UA: both H and numbered headings";
      result = GSHSCENE_ERR_UNSUPPORTED;
    }
  }
  allocator->free_fn(allocator->ctx, links);
  allocator->free_fn(allocator->ctx, grid);
  return result;
}

GSHSCENE_Result gpdfw_ua_content(Gpdfw_Document * document) {
  const size_t count = gpdfw_structure_count(document);
  if (!count) {
    return GSHSCENE_OK; /* The save says it is not tagged. */
  }
  const GPDF_Allocator * a = document->allocator;
  bool * own = a->malloc_fn(a->ctx, 2 * count * sizeof *own);
  if (!own) {
    return GSHSCENE_ERR_OOM;
  }
  bool * holds = own + count;
  gpdfw_structure_own_content(document, own);
  memset(holds, 0, count * sizeof *holds);
  const char * why = NULL;
  /* What is in a transparent element is in the one above it. */
  for (size_t i = 0; i < count; i++) {
    size_t at = i;
    while (own[i] && transparent(gpdfw_structure_type(document, at)) &&
        gpdfw_structure_parent(document, at) != GPDFSCENE_NO_PARENT) {
      at = gpdfw_structure_parent(document, at);
    }
    holds[at] = holds[at] || own[i];
  }
  for (size_t i = 0; i < count && !why; i++) {
    const char * type = gpdfw_structure_type(document, i);
    if (holds[i] && !TYPES[row_of(type)].content) {
      why = "PDF/UA-2: content directly in an element that holds none";
    }
    size_t above = gpdfw_structure_parent(document, i);
    while (above != GPDFSCENE_NO_PARENT &&
        transparent(gpdfw_structure_type(document, above))) {
      above = gpdfw_structure_parent(document, above);
    }
    if (above != GPDFSCENE_NO_PARENT && holds[above]) {
      const char * grouping =
          TYPES[row_of(gpdfw_structure_type(document, above))].grouping;
      if (grouping && among(general(type), grouping)) {
        why = "PDF/UA-2: an element with content has a child only a grouping "
              "element may";
      }
    }
  }
  a->free_fn(a->ctx, own);
  if (why) {
    document->refusal = why;
    return GSHSCENE_ERR_UNSUPPORTED;
  }
  return GSHSCENE_OK;
}

/* The catalog asks a reader to show the title rather than the file's name. */
static GSHSCENE_Result show_title(Gpdfw_Document * document) {
  static const char * const key[1] = {"DisplayDocTitle"};
  static const char * const name[1] = {"ViewerPreferences"};
  GPDF_Ref catalog = {0, 0};
  const GPDF_Object * yes = NULL;
  const GPDF_Object * preferences = NULL;
  GSHSCENE_Result result = gpdfw_result(gpdf_object_reference(
      gpdf_dictionary_find(gpdf_doc_trailer(document->doc), "Root"),
      &catalog));
  if (result == GSHSCENE_OK) {
    result =
        gpdfw_result(gpdf_object_new_boolean(document->arena, true, &yes));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, key, &yes, 1, &preferences);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_put(document, catalog, name, &preferences, 1);
  }
  return result;
}

GSHSCENE_Result gpdfw_ua_finish(Gpdfw_Document * document) {
  GPDF_Metadata stated;
  GSHSCENE_Result result =
      gpdfw_result(gpdf_doc_xmp(document->doc, &stated));
  if (result == GSHSCENE_OK && !document->structure) {
    document->refusal = "PDF/UA: the document is not tagged";
    return GSHSCENE_ERR_UNSUPPORTED;
  }
  if (result == GSHSCENE_OK &&
      (!stated.values[GPDF_INFO_TITLE] ||
          !*stated.values[GPDF_INFO_TITLE])) {
    document->refusal = "PDF/UA: the document has no title";
    return GSHSCENE_ERR_UNSUPPORTED;
  }
  if (result == GSHSCENE_OK && document->ua2 &&
      private_in(stated.values[GPDF_INFO_TITLE])) {
    document->refusal = "PDF/UA-2: a private use character in the title";
    return GSHSCENE_ERR_UNSUPPORTED;
  }
  if (result == GSHSCENE_OK) {
    result = show_title(document);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_doc_set_pdfua(document->doc, document->ua2 ? 2 : 1));
  }
  if (result == GSHSCENE_OK && document->ua2) {
    result = gpdfw_pdf_2(document);
  }
  return result;
}
