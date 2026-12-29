/* SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io PDF Scene.
 */

/*
 * A find_font over the fonts installed on the system, to copy and change.  The
 * library opens no files; this is the caller's part of drawing a document
 * whose fonts are not embedded.  Put the finder and its state in
 * GPDFSCENE_Render_Options::find_font and ::find_font_user.
 */

#include <ghoti.io/font/match.h>
#include <ghoti.io/pdf-scene/render.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct System_Fonts {
  GFNT_FontSet * set;
  void * data; /* The file last handed over. */
} System_Fonts;

/* Families tried after the document's own, for the characters or the look. */
static size_t stand_ins(
    const GPDFSCENE_Font_Request * request, const char ** out) {
  static const struct {
    const char * collection;
    const char * family;
  } scripts[] = {{"Japan1", "Noto Sans CJK JP"}, {"GB1", "Noto Sans CJK SC"},
      {"CNS1", "Noto Sans CJK TC"}, {"Korea1", "Noto Sans CJK KR"},
      {"KR", "Noto Sans CJK KR"}};
  const bool fixed = request->flags & 1;
  const bool serif = request->flags & 2;
  size_t i;

  for (i = 0; i < sizeof scripts / sizeof *scripts; i++) {
    if (!strcmp(request->collection, scripts[i].collection)) {
      out[0] = scripts[i].family;
      return 1;
    }
  }
  out[0] = fixed ? "Liberation Mono" : serif ? "Liberation Serif"
                                             : "Liberation Sans";
  out[1] = fixed ? "DejaVu Sans Mono" : serif ? "DejaVu Serif" : "DejaVu Sans";
  return 2;
}

static bool find_system_font(void * user,
    const GPDFSCENE_Font_Request * request, GPDFSCENE_Font_Program * out) {
  System_Fonts * fonts = user;
  char family[128];
  const char * families[3] = {family};
  GFNT_FontQuery query;
  GFNT_FontMatch match;
  GFNT_Error error;
  const GFNT_FontRecord * record;
  bool found = false;
  FILE * file;
  long size;

  /* "Arial-BoldMT" and "Arial,Bold" are of the family "Arial". */
  snprintf(family, sizeof family, "%.*s", (int)strcspn(request->name, "-,"),
      request->name);
  gfnt_fontquery_init(&query);
  query.families = families;
  query.family_count = 1 + stand_ins(request, families + 1);
  query.weight = (GFNT_F16Dot16)((request->weight > 0 && request->weight < 1000
                                         ? request->weight
                                         : strstr(request->name, "Bold")
                                             ? 700
                                             : 400) *
      65536);
  if (request->italic_angle != 0 || (request->flags & 64)) {
    query.slant = GFNT_SLANT_ITALIC;
  }
  if (gfnt_fontset_match(fonts->set, &query, NULL, &match, &found, &error) !=
          GFNT_OK ||
      !found || !(record = gfnt_fontset_at(fonts->set, match.index))) {
    return false;
  }
  file = fopen(record->path, "rb");
  size = file && !fseek(file, 0, SEEK_END) ? ftell(file) : -1;
  free(fonts->data);
  fonts->data = size > 0 ? malloc((size_t)size) : NULL;
  if (!fonts->data || fseek(file, 0, SEEK_SET) ||
      fread(fonts->data, 1, (size_t)size, file) != (size_t)size) {
    size = -1;
  }
  if (file) {
    fclose(file);
  }
  if (size <= 0) {
    return false;
  }
  out->data = fonts->data;
  out->size = (size_t)size;
  out->index = record->index;
  return true;
}

int main(void) {
  System_Fonts fonts = {NULL, NULL};
  const GPDFSCENE_Font_Request request = {"Helvetica-Bold", 32, 0, 0, ""};
  GPDFSCENE_Font_Program program = {NULL, 0, 0};
  GFNT_Error error;
  int status = 0;

  if (gfnt_fontset_scan_system(NULL, 0, NULL, &fonts.set, &error) != GFNT_OK) {
    printf("system fonts could not be listed\n");
    return 1;
  }
  if (find_system_font(&fonts, &request, &program)) {
    printf("Helvetica-Bold: %zu bytes, face %zu\n", program.size,
        program.index);
    status = program.size ? 0 : 1;
  }
  else {
    /* A system with no fonts has nothing to offer; text is then reported. */
    printf("none of %zu installed faces stands in for Helvetica\n",
        gfnt_fontset_count(fonts.set));
  }
  free(fonts.data);
  gfnt_fontset_free(fonts.set);
  return status;
}
