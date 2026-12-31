/*
 * Copyright (C) 2026 Corey Pennycuff
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * This file is part of Ghoti.io PDF Scene, free software under version 3 of
 * the GNU Lesser General Public License; see COPYING.LESSER.
 */

/*
 * What PDF/UA-1 (ISO 14289-1) asks of the structure a caller gives, and of the
 * document as a whole.  What a machine cannot judge, such as whether the
 * alternate text of a figure says what the figure shows, is the caller's.
 */

#include "internal.h"
#include <ghoti.io/pdf/metadata.h>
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

GSHSCENE_Result gpdfw_ua_structure(const GPDF_Allocator * allocator,
    const GPDFSCENE_Element * elements, size_t count, const char * language,
    const char ** why) {
  if (!language || !*language) {
    *why = "PDF/UA: the document has no language";
    return GSHSCENE_ERR_UNSUPPORTED;
  }
  /* Children in the array's order, to walk the tree as it is read. */
  size_t * links = allocator->malloc_fn(allocator->ctx, 3 * count * sizeof *links);
  Grid * grid = allocator->malloc_fn(allocator->ctx, sizeof *grid);
  GSHSCENE_Result result =
      links && grid ? GSHSCENE_OK : GSHSCENE_ERR_OOM;
  size_t root = GPDFSCENE_NO_PARENT;
  if (result == GSHSCENE_OK) {
    size_t * first_child = links;
    size_t * next_sibling = links + count;
    for (size_t i = 0; i < count; i++) {
      first_child[i] = GPDFSCENE_NO_PARENT;
    }
    for (size_t i = count; i > 0; i--) {
      const size_t parent = elements[i - 1].parent;
      size_t * head =
          parent == GPDFSCENE_NO_PARENT ? &root : &first_child[parent];
      next_sibling[i - 1] = *head;
      *head = i - 1;
    }
  }
  for (size_t i = 0; i < count && result == GSHSCENE_OK; i++) {
    const GPDFSCENE_Element * e = &elements[i];
    const char * parent = e->parent == GPDFSCENE_NO_PARENT
        ? NULL
        : elements[e->parent].type;
    if (!among(e->type, STANDARD)) {
      *why = "PDF/UA: a structure type is not a standard one";
      result = GSHSCENE_ERR_UNSUPPORTED;
    }
    else if (!nested(e->type, parent)) {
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
  for (size_t i = 0; i < count && result == GSHSCENE_OK; i++) {
    if (!strcmp(elements[i].type, "Table") &&
        !table_fits(grid, elements, links, links + count, i)) {
      *why = "PDF/UA: a table's cells do not fill its rows alike";
      result = GSHSCENE_ERR_UNSUPPORTED;
    }
  }
  /* Headings step down a level at a time, from H1, or are all plain H, one to
   * a parent. */
  if (result == GSHSCENE_OK) {
    size_t * first_child = links;
    size_t * next_sibling = links + count;
    size_t * headings = links + 2 * count; /* Plain H under each parent. */
    memset(headings, 0, count * sizeof *headings);
    size_t top_headings = 0;
    int level = 0;
    bool numbered = false;
    bool plain = false;
    for (size_t at = root; at != GPDFSCENE_NO_PARENT;) {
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
      else if (type[0] == 'H' && type[1] >= '1' && type[1] <= '6' &&
          !type[2]) {
        numbered = true;
        if (type[1] - '0' > level + 1) {
          *why = "PDF/UA: a heading level is skipped";
          result = GSHSCENE_ERR_UNSUPPORTED;
        }
        level = type[1] - '0';
      }
      if (first_child[at] != GPDFSCENE_NO_PARENT) {
        at = first_child[at];
        continue;
      }
      while (at != GPDFSCENE_NO_PARENT &&
          next_sibling[at] == GPDFSCENE_NO_PARENT) {
        at = elements[at].parent;
      }
      at = at == GPDFSCENE_NO_PARENT ? at : next_sibling[at];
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
  if (result == GSHSCENE_OK) {
    result = show_title(document);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_doc_set_pdfua(document->doc, 1));
  }
  return result;
}
