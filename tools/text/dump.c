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

/*
 * For each PDF a list names, write the text of its first pages, in reading
 * order, to OUT-DIR/N.txt, and a line "N page path" to OUT-DIR/pages.
 */

#include <ghoti.io/pdf-scene/appearance.h>
#include <ghoti.io/pdf-scene/pdf-scene.h>
#include <ghoti.io/pdf/page.h>
#include <ghoti.io/shape-cpu/shape-cpu.h>
#include <ghoti.io/shape-geometry/path.h>
#include <ghoti.io/shape-scene/list.h>
#include <ghoti.io/shape-scene/report.h>
#include <ghoti.io/shape-scene/resource.h>
#include <ghoti.io/shape-scene/sink.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ghoti.io/pdf-scene/text.h>

#include "../cmaps/load.h"

#define MOST_PAGES 3

static GPDF_Result read_at(void * context, uint64_t offset, void * buffer,
    size_t size, size_t * got) {
  FILE * file = context;
  if (fseek(file, (long)offset, SEEK_SET) != 0) {
    return GPDF_ERR_IO;
  }
  *got = fread(buffer, 1, size, file);
  return ferror(file) ? GPDF_ERR_IO : GPDF_OK;
}

static int page_to(GPDF_Doc * doc, size_t page, const char * name) {
  GPDFSCENE_Text * text = NULL;
  GPDFSCENE_Layout * layout = NULL;
  int made = 0;
  GPDFSCENE_Render_Options options = {0};
  load_cmaps(&options);
  options.annotations = true;
  if (gpdfscene_extract_text(doc, page, &options, &text) == GPDFSCENE_OK &&
      gpdfscene_text_layout(text, NULL, &layout) == GPDFSCENE_OK) {
    size_t length = 0;
    const char * utf8 = gpdfscene_layout_utf8(layout, &length);
    FILE * out = fopen(name, "wb");
    if (out) {
      made = fwrite(utf8, 1, length, out) == length;
      made = fclose(out) == 0 && made;
    }
  }
  gpdfscene_layout_free(layout);
  gpdfscene_text_free(text);
  return made;
}

int main(int argc, char * argv[]) {
  char line[4096];
  char name[4096];
  size_t drawn = 0; /* Pages written. */
  if (argc != 3) {
    fprintf(stderr, "usage: dump OUT-DIR LIST\n");
    return 2;
  }
  FILE * list = fopen(argv[2], "r");
  snprintf(name, sizeof name, "%s/pages", argv[1]);
  FILE * pages = fopen(name, "w");
  if (!list || !pages) {
    fprintf(stderr, "dump: cannot open the list or the output\n");
    return 2;
  }
  while (fgets(line, sizeof line, list)) {
    line[strcspn(line, "\n")] = '\0';
    FILE * file = fopen(line, "rb");
    if (!file) {
      fprintf(stderr, "dump: cannot open %s\n", line);
      return 2;
    }
    long size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    GPDF_Source * source = NULL;
    GPDF_Doc * doc = NULL;
    size_t count = 0;
    if (size >= 0 &&
        gpdf_source_create_callbacks(
            NULL, read_at, file, (uint64_t)size, &source) == GPDF_OK &&
        gpdf_doc_load(NULL, source, NULL, &doc) == GPDF_OK &&
        ((void)gpdfscene_make_appearances(doc, NULL, NULL), 1) &&
        gpdf_doc_page_count(doc, &count) == GPDF_OK) {
      for (size_t i = 0; i < count && i < MOST_PAGES; i++) {
        snprintf(name, sizeof name, "%s/%zu.txt", argv[1], drawn);
        if (page_to(doc, i, name)) {
          fprintf(pages, "%zu\t%zu\t%s\n", drawn, i, line);
          drawn++;
        }
      }
    }
    gpdf_doc_free(doc);
    gpdf_source_destroy(source);
    fclose(file);
  }
  fclose(list);
  printf("dump: %zu pages read\n", drawn);
  return fclose(pages) == 0 ? 0 : 2;
}
