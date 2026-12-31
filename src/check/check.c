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
  GPDF_CheckReport * report;
  GPDF_CheckLevel level;
  size_t page;
  GPDFSCENE_Result result;
} Check;

/* What is found, by its clause and test in PDF/A-2 and in PDF/UA-1. */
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
  NOTDEF,
} Fault;

static void found(Check * check, Fault fault) {
  static const struct {
    const char * a;
    const char * ua;
    int a_test;
    int ua_test;
  } rules[] = {
      {"6.2.11.4.1", "7.21.4.1", 1, 1},
      {"6.2.11.4.1", "7.21.4.1", 2, 2},
      {"6.2.11.4.2", "7.21.4.2", 1, 1},
      {"6.2.11.4.2", "7.21.4.2", 2, 2},
      {"6.2.11.5", "7.21.5", 1, 1},
      {"6.2.11.6", "7.21.6", 1, 1},
      {"6.2.11.6", "7.21.6", 2, 2},
      {"6.2.11.6", "7.21.6", 4, 4},
      {"6.2.11.7.2", "7.21.7", 1, 1},
      {"6.2.11.7.2", "7.21.7", 2, 2},
      {"6.2.11.8", "7.21.8", 1, 1},
  };
  const GPDF_Ref none = {0, 0};
  const bool ua = check->level == GPDF_CHECK_PDFUA_1;
  if (gpdf_check_report_add(check->report,
          ua ? rules[fault].ua : rules[fault].a,
          ua ? rules[fault].ua_test : rules[fault].a_test, none,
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

static void seen(void * user, const gpdfscene_Font * font,
    const gpdfscene_Code * code, int mode) {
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
    if (!charset) {
      found(check, CHARSET);
    }
    if (!cidset) {
      found(check, CIDSET);
    }
    truetype(check, font, facts.object);
  }
  if (facts.embedded && !facts.type3) {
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
  if (check->level != GPDF_CHECK_PDFA_2B) {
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
    }
  }
}

GPDFSCENE_Result gpdfscene_check(GPDF_Doc * doc, GPDF_CheckLevel level,
    const GPDFSCENE_Render_Options * options, GPDF_CheckReport ** out) {
  Check check = {doc, NULL, NULL, level, 0, GPDFSCENE_OK};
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
