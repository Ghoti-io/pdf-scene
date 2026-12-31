/*
 * Copyright (C) 2026 Corey Pennycuff
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * This file is part of Ghoti.io PDF Scene, free software under version 3 of
 * the GNU Lesser General Public License; see COPYING.LESSER.
 */

/**
 * @file
 * The rules of PDF/A-2 and PDF/UA-1 that need the fonts read.  As with the
 * rules in the PDF library, each was established by behavior.
 */

#include <ghoti.io/pdf-scene/check.h>
#include <ghoti.io/pdf/page.h>
#include <ghoti.io/pdf-scene/text.h>
#include <ghoti.io/font/cmap.h>
#include <ghoti.io/font/glyph.h>
#include <ghoti.io/pdf/object.h>
#include <ghoti.io/shape-scene/resource.h>

#include <math.h>
#include <string.h>

#include "../text/cmap.h"
#include "seen.h"

typedef struct Check {
  GPDF_Doc * doc;
  const gpdfscene_Font * last; /* Whose subset was looked at. */
  const gpdfscene_Font * drawn; /* Whose Type 3 widths were, */
  uint8_t looked[32];           /* and which codes of it. */
  GPDF_CheckReport * report;
  GPDF_CheckLevel level;
  size_t page;
  GPDFSCENE_Result result;
} Check;

/* What is found, by its clause and test in each standard. */
typedef enum {
  UNEMBEDDED,
  MISSING_GLYPH,
  CHARSET,
  CIDSET,
  WIDTH,
  CMAP_UNUSABLE,
  DIFFERENCES,
  SYMBOL_CMAP,
  UNMAPPED,
  NOT_A_CHARACTER,
  PRIVATE_USE,
  NOTDEF,
} Fault;

/* A rule's place in one standard; a NULL clause where it asks nothing. */
typedef struct {
  const char * clause;
  int test;
} Place;

/* The standards that number their rules alike. */
typedef enum {
  PART_1,
  PART_2_AND_3,
  PART_4,
  ACCESSIBLE,
  ACCESSIBLE_2,
  FAMILIES
} Family;

static Family family_of(GPDF_CheckLevel level) {
  switch (level) {
  case GPDF_CHECK_PDFA_1A:
  case GPDF_CHECK_PDFA_1B:
    return PART_1;
  case GPDF_CHECK_PDFA_4:
  case GPDF_CHECK_PDFA_4E:
  case GPDF_CHECK_PDFA_4F:
    return PART_4;
  case GPDF_CHECK_PDFUA_1:
    return ACCESSIBLE;
  case GPDF_CHECK_PDFUA_2:
    return ACCESSIBLE_2;
  default:
    return PART_2_AND_3;
  }
}

/* Whether the level asks that text be recoverable: U, A and PDF/UA. */
static bool wants_text(GPDF_CheckLevel level) {
  return level != GPDF_CHECK_PDFA_1B && level != GPDF_CHECK_PDFA_2B &&
      level != GPDF_CHECK_PDFA_3B;
}

static void found(Check * check, Fault fault) {
  static const Place places[][FAMILIES] = {
      [UNEMBEDDED] = {{"6.3.4", 1}, {"6.2.11.4.1", 1}, {"6.2.10.4.1", 1},
          {"7.21.4.1", 1}, {"8.4.5.5.1", 1}},
      [MISSING_GLYPH] = {{"6.3.5", 1}, {"6.2.11.4.1", 2}, {"6.2.10.4.1", 2},
          {"7.21.4.1", 2}, {"8.4.5.5.1", 2}},
      [CHARSET] = {{"6.3.5", 2}, {"6.2.11.4.2", 1}, {NULL, 0},
          {"7.21.4.2", 1}, {NULL, 0}},
      [CIDSET] = {{"6.3.5", 3}, {"6.2.11.4.2", 2}, {NULL, 0},
          {"7.21.4.2", 2}, {NULL, 0}},
      [WIDTH] = {{"6.3.6", 1}, {"6.2.11.5", 1}, {"6.2.10.5", 1},
          {"7.21.5", 1}, {"8.4.5.6", 1}},
      [CMAP_UNUSABLE] = {{NULL, 0}, {"6.2.11.6", 1}, {"6.2.10.6", 1},
          {"7.21.6", 1}, {"8.4.5.7", 1}},
      [DIFFERENCES] = {{"6.3.7", 1}, {"6.2.11.6", 2}, {"6.2.10.6", 2},
          {"7.21.6", 2}, {"8.4.5.7", 2}},
      [SYMBOL_CMAP] = {{"6.3.7", 3}, {"6.2.11.6", 4}, {"6.2.10.6", 4},
          {"7.21.6", 4}, {"8.4.5.7", 4}},
      [UNMAPPED] = {{"6.3.8", 1}, {"6.2.11.7.2", 1}, {NULL, 0},
          {"7.21.7", 1}, {"8.4.5.8", 1}},
      [NOT_A_CHARACTER] = {{NULL, 0}, {"6.2.11.7.2", 2}, {"6.2.10.7", 1},
          {"7.21.7", 2}, {"8.4.5.8", 2}},
      [PRIVATE_USE] = {{NULL, 0}, {"6.2.11.7.3", 1}, {NULL, 0}, {NULL, 0},
          {"8.4.3", 1}},
      [NOTDEF] = {{NULL, 0}, {"6.2.11.8", 1}, {"6.2.10.9", 1},
          {"7.21.8", 1}, {"8.4.5.9", 1}},
  };
  const Place * place = &places[fault][family_of(check->level)];
  const GPDF_Ref none = {0, 0};
  /* A level the clause is not part of refuses it, which says nothing. */
  if (place->clause &&
      gpdf_check_report_add(check->report, place->clause, place->test, none,
          check->page) == GPDF_ERR_OOM) {
    check->result = GPDFSCENE_ERR_OOM;
  }
}

static const GPDF_Object * get(
    Check * check, const GPDF_Object * object, const char * key) {
  const GPDF_Object * entry = gpdf_dictionary_find(object, key);
  const GPDF_Object * out = NULL;
  if (entry && gpdf_doc_get(check->doc, entry, &out) == GPDF_ERR_OOM) {
    check->result = GPDFSCENE_ERR_OOM;
  }
  return out;
}

/* Whether the Adobe Glyph List has the name.  The names made of code points
 * are read as text but are not of the list. */
static bool listed(const GPDF_Object * name) {
  const uint8_t * bytes = NULL;
  size_t length = 0;
  size_t count = 0;
  char text[64];
  GFNT_Error error;
  if (gpdf_object_name(name, &bytes, &length) != GPDF_OK ||
      length >= sizeof text) {
    return false;
  }
  memcpy(text, bytes, length);
  text[length] = '\0';
  if (!strcmp(text, ".notdef")) {
    return true;
  }
  if ((!strncmp(text, "uni", 3) && length >= 7 &&
          strspn(text + 3, "0123456789ABCDEF") == length - 3) ||
      (text[0] == 'u' && length >= 5 &&
          strspn(text + 1, "0123456789ABCDEF") == length - 1) ||
      strchr(text, '.') || strchr(text, '_')) {
    return false;
  }
  (void)gfnt_glyph_name_to_unicode(text, false, NULL, 0, &count, &error);
  return count > 0;
}

/* What a TrueType font's program must offer for the way it is encoded. */
static void truetype(
    Check * check, const gpdfscene_Font * font, const GPDF_Object * object) {
  const uint8_t * bytes = NULL;
  size_t length = 0;
  int64_t flags = 0;
  const GFNT_Face * face = gpdfscene_font_program(font);
  if (!face ||
      gpdf_object_name(get(check, object, "Subtype"), &bytes, &length) !=
          GPDF_OK ||
      length != 8 || memcmp(bytes, "TrueType", 8)) {
    return;
  }
  (void)gpdf_object_integer(
      get(check, get(check, object, "FontDescriptor"), "Flags"), &flags);
  size_t count = 0;
  bool symbol = false;    /* (3,0) */
  bool unicode = false;   /* (3,1) */
  bool otherwise = false; /* Any that is not (3,0). */
  GFNT_Error error;
  if (gfnt_face_cmap_count(face, &count, &error) != GFNT_OK) {
    count = 0;
  }
  for (size_t i = 0; i < count; i++) {
    GFNT_CmapSubtable table;
    if (gfnt_face_cmap_at(face, i, &table, &error) != GFNT_OK) {
      continue;
    }
    const bool windows = table.platform_id == GFNT_PLATFORM_WINDOWS;
    symbol = symbol || (windows && table.encoding_id == 0);
    unicode = unicode || (windows && table.encoding_id == 1);
    otherwise = otherwise || !(windows && table.encoding_id == 0);
  }
  if (flags & 4) {
    if (count != 1 && !symbol) {
      found(check, SYMBOL_CMAP);
    }
    return;
  }
  if (!otherwise) {
    found(check, CMAP_UNUSABLE);
  }
  const GPDF_Object * differences =
      get(check, get(check, object, "Encoding"), "Differences");
  bool good = unicode || !differences;
  for (size_t i = 0; good && i < gpdf_array_count(differences); i++) {
    const GPDF_Object * item = gpdf_array_get(differences, i);
    good = gpdf_object_type(item) != GPDF_OBJECT_NAME || listed(item);
  }
  if (!good) {
    found(check, DIFFERENCES);
  }
}

/* Whether a font's name is a subset's: six capitals and a plus before it. */
static bool is_subset(Check * check, const GPDF_Object * object) {
  const uint8_t * name = NULL;
  size_t length = 0;
  if (gpdf_object_name(get(check, object, "BaseFont"), &name, &length) !=
          GPDF_OK ||
      length < 7 || name[6] != '+') {
    return false;
  }
  for (size_t i = 0; i < 6; i++) {
    if (name[i] < 'A' || name[i] > 'Z') {
      return false;
    }
  }
  return true;
}

/* PDF/A-1 asks every subset for its set of glyphs: a Type 1 font's CharSet
 * names those shown, and a composite font has a CIDSet. */
static void part_one_sets(
    Check * check, const gpdfscene_Facts * facts, bool shown) {
  const GPDF_Object * object = facts->object;
  const uint8_t * set = NULL;
  size_t length = 0;
  if (!is_subset(check, object)) {
    return;
  }
  if (facts->composite) {
    object = gpdf_array_get(get(check, object, "DescendantFonts"), 0);
    if (gpdf_doc_get(check->doc, object, &object) != GPDF_OK ||
        gpdf_object_type(get(check,
            get(check, object, "FontDescriptor"), "CIDSet")) !=
            GPDF_OBJECT_STREAM) {
      found(check, CIDSET);
    }
    return;
  }
  if (gpdf_object_name(get(check, object, "Subtype"), &set, &length) !=
          GPDF_OK ||
      length < 5 || memcmp(set + length - 5, "Type1", 5)) {
    return;
  }
  if (gpdf_object_string(get(check, get(check, object, "FontDescriptor"),
                             "CharSet"),
          &set, &length) != GPDF_OK ||
      (shown && facts->name[0] && strcmp(facts->name, ".notdef") &&
          !gpdfscene_charset_lists(set, length, facts->name))) {
    found(check, CHARSET);
  }
}

/* The value the number tree at `node` has for `key`, or NULL. */
static const GPDF_Object * numbered(
    Check * check, const GPDF_Object * node, int64_t key, int depth) {
  const GPDF_Object * numbers = get(check, node, "Nums");
  const GPDF_Object * kids = get(check, node, "Kids");
  for (size_t i = 0; i + 1 < gpdf_array_count(numbers); i += 2) {
    int64_t at = 0;
    if (gpdf_object_integer(gpdf_array_get(numbers, i), &at) == GPDF_OK &&
        at == key) {
      return gpdf_array_get(numbers, i + 1);
    }
  }
  for (size_t i = 0; depth < 32 && i < gpdf_array_count(kids); i++) {
    const GPDF_Object * kid = NULL;
    int64_t least = 0;
    int64_t most = 0;
    if (gpdf_doc_get(check->doc, gpdf_array_get(kids, i), &kid) != GPDF_OK) {
      continue;
    }
    const GPDF_Object * limits = get(check, kid, "Limits");
    if (gpdf_object_integer(gpdf_array_get(limits, 0), &least) == GPDF_OK &&
        gpdf_object_integer(gpdf_array_get(limits, 1), &most) == GPDF_OK &&
        (key < least || key > most)) {
      continue;
    }
    const GPDF_Object * value = numbered(check, kid, key, depth + 1);
    if (value) {
      return value;
    }
  }
  return NULL;
}

/* Whether the structure element the content is part of, or one above it, has
 * an ActualText, or for PDF/UA-2 an Alt. */
static bool element_replaced(Check * check, int32_t mcid, uint32_t stream) {
  const GPDF_Object * content = NULL;
  const GPDF_Object * element = NULL;
  int64_t key = 0;
  if (mcid < 0) {
    return false;
  }
  if (stream) {
    const GPDF_Ref ref = {stream, 0};
    if (gpdf_doc_resolve(check->doc, ref, &content) != GPDF_OK) {
      return false;
    }
  }
  else {
    GPDF_Page page;
    if (gpdf_doc_page(check->doc, check->page - 1, &page) != GPDF_OK) {
      return false;
    }
    content = page.dictionary;
  }
  if (gpdf_object_integer(get(check, content, "StructParents"), &key) !=
      GPDF_OK) {
    return false;
  }
  const GPDF_Object * catalog =
      get(check, gpdf_doc_trailer(check->doc), "Root");
  const GPDF_Object * tree =
      get(check, get(check, catalog, "StructTreeRoot"), "ParentTree");
  const GPDF_Object * elements = numbered(check, tree, key, 0);
  if (!elements ||
      gpdf_doc_get(check->doc, elements, &elements) != GPDF_OK ||
      gpdf_doc_get(check->doc, gpdf_array_get(elements, (size_t)mcid),
          &element) != GPDF_OK) {
    return false;
  }
  for (int depth = 0; element && depth < 64; depth++) {
    if (gpdf_object_type(get(check, element, "ActualText")) ==
            GPDF_OBJECT_STRING ||
        (family_of(check->level) == ACCESSIBLE_2 &&
            gpdf_object_type(get(check, element, "Alt")) ==
                GPDF_OBJECT_STRING)) {
      return true;
    }
    element = gpdf_dictionary_find(element, "P") ? get(check, element, "P")
                                                 : NULL;
  }
  return false;
}

static void seen(void * user, const gpdfscene_Font * font,
    const gpdfscene_Code * code, int mode, bool replaced, int32_t mcid,
    uint32_t stream) {
  Check * check = user;
  gpdfscene_Facts facts;
  const bool shown = mode % 4 != 3;

  gpdfscene_font_facts(font, code, &facts);
  if (shown && !facts.embedded) {
    found(check, UNEMBEDDED);
  }
  if (facts.embedded && !facts.type3 && font != check->last) {
    bool charset = true;
    bool cidset = true;
    check->last = font;
    if (gpdfscene_font_subset(check->doc, font, &charset, &cidset) !=
        GPDFSCENE_OK) {
      check->result = GPDFSCENE_ERR_OOM;
    }
    /* Part 1 asks otherwise: see part_one_sets(). */
    if (!charset && family_of(check->level) != PART_1) {
      found(check, CHARSET);
    }
    if (!cidset) {
      found(check, CIDSET);
    }
    truetype(check, font, facts.object);
  }
  if (facts.type3 && shown && code->code < 256) {
    if (font != check->drawn) {
      check->drawn = font;
      memset(check->looked, 0, sizeof check->looked);
    }
    if (!(check->looked[code->code / 8] & 1u << code->code % 8)) {
      bool differ = false;
      check->looked[code->code / 8] |= (uint8_t)(1u << code->code % 8);
      if (gpdfscene_font_type3_widths(check->doc,
              gpdf_doc_allocator(check->doc), font, (uint8_t)code->code,
              &differ) != GPDFSCENE_OK) {
        check->result = GPDFSCENE_ERR_OOM;
      }
      if (differ) {
        found(check, WIDTH);
      }
    }
  }
  if (facts.embedded && !facts.type3) {
    if (family_of(check->level) == PART_1) {
      part_one_sets(check, &facts, shown);
    }
    if (shown && !facts.present) {
      found(check, MISSING_GLYPH);
    }
    if (shown && facts.own >= 0 && fabs(facts.own - facts.stated) > 1) {
      found(check, WIDTH);
    }
    if (facts.notdef) {
      found(check, NOTDEF);
    }
  }
  if (wants_text(check->level)) {
    uint32_t characters[GPDFSCENE_MOST_CHARACTERS];
    GPDFSCENE_Text_Source source;
    const size_t count =
        gpdfscene_font_characters(font, code, characters, &source);
    /* `.notdef` has its own rule, and stands for no character. */
    if (!facts.notdef && (!count || source == GPDFSCENE_TEXT_FONT_CMAP)) {
      found(check, UNMAPPED);
    }
    for (size_t i = 0; i < count; i++) {
      if (characters[i] == 0 || characters[i] == 0xFEFF ||
          characters[i] == 0xFFFE) {
        found(check, NOT_A_CHARACTER);
      }
      if (!replaced &&
          ((characters[i] >= 0xE000 && characters[i] <= 0xF8FF) ||
              characters[i] >= 0xF0000) &&
          !element_replaced(check, mcid, stream)) {
        found(check, PRIVATE_USE);
      }
    }
  }
}

GPDFSCENE_Result gpdfscene_check(GPDF_Doc * doc, GPDF_CheckLevel level,
    const GPDFSCENE_Render_Options * options, GPDF_CheckReport ** out) {
  Check check = {.doc = doc, .level = level, .result = GPDFSCENE_OK};
  const gpdfscene_Seen hook = {seen, &check};
  size_t pages = 0;
  GPDF_Result checked;

  if (!out) {
    return GPDFSCENE_ERR_INVALID;
  }
  *out = NULL;
  if (!doc) {
    return GPDFSCENE_ERR_INVALID;
  }
  checked = gpdf_check(doc, level, &check.report);
  if (checked != GPDF_OK) {
    return checked == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM
        : checked == GPDF_ERR_INVALID ? GPDFSCENE_ERR_INVALID
                                      : GPDFSCENE_ERR_CORRUPT;
  }
  if (gpdf_doc_page_count(doc, &pages) != GPDF_OK) {
    pages = 0;
  }
  for (size_t page = 0; page < pages && check.result == GPDFSCENE_OK; page++) {
    GSHSCENE_Store * store = NULL;
    GSHSCENE_List * list = NULL;
    GPDFSCENE_Result result = GPDFSCENE_ERR_OOM;
    check.page = page + 1;
    check.last = NULL;
    check.drawn = NULL;
    if (gshscene_store_create(NULL, NULL, &store) == GSHSCENE_OK &&
        gshscene_list_create(NULL, NULL, store, &list) == GSHSCENE_OK) {
      result = gpdfscene_seen_page(doc, page, store, list, options, &hook);
    }
    gshscene_list_destroy(list);
    gshscene_store_destroy(store);
    /* A page that cannot be read shows no glyph; the rules of the file have
     * been checked without it. */
    if (result == GPDFSCENE_ERR_OOM) {
      check.result = result;
    }
  }
  if (check.result != GPDFSCENE_OK) {
    gpdf_check_report_destroy(check.report);
    return check.result;
  }
  *out = check.report;
  return GPDFSCENE_OK;
}
