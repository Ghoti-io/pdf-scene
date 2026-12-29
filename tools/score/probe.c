/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io PDF Scene.
 *
 * Ghoti.io PDF Scene is free software: you can redistribute it and/or modify it under
 * the terms of the GNU Lesser General Public License version 3 as published by
 * the Free Software Foundation.
 *
 * Ghoti.io PDF Scene is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 * FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public License for more
 * details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 *
 * Render every page of one file, for the corpus score.
 *
 * Prints "PAGES RENDERED" and exits 0 when the file's pages could be counted;
 * exits 1 when the file was not opened or counted, 2 when it could not be
 * read. Anything else is a crash.
 */

#include <ghoti.io/pdf-scene/appearance.h>
#include <ghoti.io/pdf-scene/pdf-scene.h>
#include <ghoti.io/pdf/page.h>
#include <ghoti.io/shape-scene/list.h>
#include <ghoti.io/shape-scene/resource.h>
#include <stdio.h>

#include "../cmaps/load.h"

static GPDF_Result read_at(void * context, uint64_t offset, void * buffer,
    size_t size, size_t * got) {
  FILE * file = context;
  if (fseek(file, (long)offset, SEEK_SET) != 0) {
    return GPDF_ERR_IO;
  }
  *got = fread(buffer, 1, size, file);
  return ferror(file) ? GPDF_ERR_IO : GPDF_OK;
}

/* A page as a reader shows it. */
static GPDFSCENE_Render_Options SHOWN = {.annotations = true};

/* A page is rendered when nothing on it was left out; anything else is a
 * refusal. */
static int count(GPDF_Doc * doc, GSHSCENE_Store * store) {
  size_t pages = 0;
  size_t rendered = 0;
  if (gpdf_doc_page_count(doc, &pages) != GPDF_OK) {
    return 1;
  }
  for (size_t i = 0; i < pages; i++) {
    GSHSCENE_List * list = NULL;
    if (gshscene_list_create(NULL, NULL, store, &list) != GSHSCENE_OK) {
      return 2;
    }
    GPDFSCENE_Page_Report report;
    if (gpdfscene_render_page(doc, i, store, list, &SHOWN, &report) ==
            GPDFSCENE_OK &&
        gpdfscene_report_complete(&report)) {
      rendered++;
    }
    gshscene_list_destroy(list);
  }
  printf("%zu %zu\n", pages, rendered);
  return 0;
}

int main(int argc, char * argv[]) {
  load_cmaps(&SHOWN);
  if (argc != 2) {
    fprintf(stderr, "usage: probe FILE\n");
    return 2;
  }
  FILE * file = fopen(argv[1], "rb");
  if (!file) {
    fprintf(stderr, "probe: cannot open %s\n", argv[1]);
    return 2;
  }
  long size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
  if (size < 0) {
    fclose(file);
    return 2;
  }
  GSHSCENE_Store * store = NULL;
  GPDF_Source * source = NULL;
  GPDF_Doc * doc = NULL;
  int status = 1;
  if (gshscene_store_create(NULL, NULL, &store) != GSHSCENE_OK ||
      gpdf_source_create_callbacks(
          NULL, read_at, file, (uint64_t)size, &source) != GPDF_OK) {
    status = 2;
  }
  else if (gpdf_doc_load(NULL, source, NULL, &doc) == GPDF_OK) {
    /* A form is shown with its appearances made. */
    (void)gpdfscene_make_appearances(doc, NULL, NULL);
    status = count(doc, store);
  }
  gpdf_doc_free(doc);
  gpdf_source_destroy(source);
  gshscene_store_destroy(store);
  fclose(file);
  return status;
}
