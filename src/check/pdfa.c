/*
 * Copyright (C) 2026 Corey Pennycuff
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * This file is part of Ghoti.io PDF Scene, free software under version 3 of
 * the GNU Lesser General Public License; see COPYING.LESSER.
 */

/**
 * @file
 * The rules of PDF/A-2 that need the fonts read.  As with the rules in the
 * PDF library, each was established by behavior.
 */

#include <ghoti.io/pdf-scene/pdfa.h>
#include <ghoti.io/pdf-scene/text.h>
#include <ghoti.io/shape-scene/resource.h>

#include <math.h>
#include <string.h>

#include "../text/cmap.h"
#include "seen.h"

typedef struct Check {
  GPDF_Doc * doc;
  const gpdfscene_Font * last; /* Whose subset was looked at. */
  GPDF_PdfaReport * report;
  GPDF_PdfaLevel level;
  size_t page;
  GPDFSCENE_Result result;
} Check;

static void found(Check * check, const char * clause, int test) {
  const GPDF_Ref none = {0, 0};
  if (gpdf_pdfa_report_add(check->report, clause, test, none, check->page) ==
      GPDF_ERR_OOM) {
    check->result = GPDFSCENE_ERR_OOM;
  }
}

static void seen(void * user, const gpdfscene_Font * font,
    const gpdfscene_Code * code, int mode) {
  Check * check = user;
  gpdfscene_Facts facts;
  const bool shown = mode % 4 != 3;

  gpdfscene_font_facts(font, code, &facts);
  if (shown && !facts.embedded) {
    found(check, "6.2.11.4.1", 1);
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
      found(check, "6.2.11.4.2", 1);
    }
    if (!cidset) {
      found(check, "6.2.11.4.2", 2);
    }
  }
  if (facts.embedded && !facts.type3) {
    if (shown && !facts.present) {
      found(check, "6.2.11.4.1", 2);
    }
    if (shown && facts.own >= 0 && fabs(facts.own - facts.stated) > 1) {
      found(check, "6.2.11.5", 1);
    }
    if (facts.notdef) {
      found(check, "6.2.11.8", 1);
    }
  }
  if (check->level == GPDF_PDFA_2U) {
    uint32_t characters[GPDFSCENE_MOST_CHARACTERS];
    GPDFSCENE_Text_Source source;
    const size_t count =
        gpdfscene_font_characters(font, code, characters, &source);
    if (!count || source == GPDFSCENE_TEXT_FONT_CMAP) {
      found(check, "6.2.11.7.2", 1);
    }
    for (size_t i = 0; i < count; i++) {
      if (characters[i] == 0 || characters[i] == 0xFEFF ||
          characters[i] == 0xFFFE) {
        found(check, "6.2.11.7.2", 2);
      }
    }
  }
}

GPDFSCENE_Result gpdfscene_pdfa_check(GPDF_Doc * doc, GPDF_PdfaLevel level,
    const GPDFSCENE_Render_Options * options, GPDF_PdfaReport ** out) {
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
  checked = gpdf_pdfa_check(doc, level, &check.report);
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
    gpdf_pdfa_report_destroy(check.report);
    return check.result;
  }
  *out = check.report;
  return GPDFSCENE_OK;
}
