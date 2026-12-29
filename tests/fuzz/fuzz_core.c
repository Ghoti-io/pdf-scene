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
 * The fuzz entry point: the bytes are opened as a PDF and its first page is
 * rendered.
 */

#include <string.h>
#include <stdio.h>
#include <ghoti.io/pdf-scene/pdf-scene.h>
#include <ghoti.io/pdf/page.h>
#include <ghoti.io/shape-scene/list.h>
#include <ghoti.io/shape-scene/resource.h>
#include <stdint.h>
#include <stdlib.h>

static int saw_unopened;
static int saw_no_page;
static int saw_page;

int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size);
int gpdfscene_fuzz_unreached(void);

/* Draw the first page of a document held in memory.  Whatever the outcome, the
 * list must close, every clip having been popped. */
static void drawn(const uint8_t * data, size_t size) {
  GPDF_Source * source = NULL;
  GPDF_Doc * doc = NULL;
  GSHSCENE_Store * store = NULL;
  GSHSCENE_List * list = NULL;
  if (gpdf_source_create_memory(NULL, data, size, &source) != GPDF_OK) {
    return;
  }
  if (gpdf_doc_load(NULL, source, NULL, &doc) != GPDF_OK) {
    saw_unopened = 1;
  }
  else if (gshscene_store_create(NULL, NULL, &store) == GSHSCENE_OK &&
      gshscene_list_create(NULL, NULL, store, &list) == GSHSCENE_OK) {
    GPDFSCENE_Page_Report report;
    GPDFSCENE_Result result =
        gpdfscene_render_page(doc, 0, store, list, NULL, &report);
    if (result == GPDFSCENE_OK) {
      saw_page = 1;
      if (gshscene_list_close(list) != GSHSCENE_OK) {
        abort();
      }
    }
    else {
      saw_no_page = 1;
    }
  }
  gshscene_list_destroy(list);
  gshscene_store_destroy(store);
  gpdf_doc_free(doc);
  gpdf_source_destroy(source);
}

/* The same bytes as the content of a page, under the states the wrapper
 * names. */
static void content(const uint8_t * data, size_t size) {
  static const char * const parts[] = {
      "<</Type /Catalog /Pages 2 0 R>>",
      "<</Type /Pages /Kids [3 0 R] /Count 1>>",
      "<</Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] /Contents 4 0 R "
      "/Resources <</ExtGState <</A <</LW 3 /LC 1 /D [[2 1] 0] /ca 0.5>>>>>>>>"};
  size_t capacity = size + 1024;
  size_t offsets[4];
  size_t length;
  char * file = malloc(capacity);
  if (!file) {
    return;
  }
  length = (size_t)snprintf(file, capacity, "%%PDF-1.7\n");
  for (int i = 0; i < 3; i++) {
    offsets[i] = length;
    length += (size_t)snprintf(file + length, capacity - length,
        "%d 0 obj %s endobj\n", i + 1, parts[i]);
  }
  offsets[3] = length;
  length += (size_t)snprintf(file + length, capacity - length,
      "4 0 obj <</Length %zu>>\nstream\n", size);
  memcpy(file + length, data, size);
  length += size;
  size_t at = length + (size_t)snprintf(file + length, capacity - length,
      "\nendstream endobj\n");
  length = at;
  length += (size_t)snprintf(file + length, capacity - length,
      "xref\n0 5\n0000000000 65535 f \n");
  for (int i = 0; i < 4; i++) {
    length += (size_t)snprintf(
        file + length, capacity - length, "%010zu 00000 n \n", offsets[i]);
  }
  length += (size_t)snprintf(file + length, capacity - length,
      "trailer <</Size 5 /Root 1 0 R>>\nstartxref\n%zu\n%%%%EOF\n", at);
  drawn((const uint8_t *)file, length);
  free(file);
}

int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size) {
  drawn(data, size);
  content(data, size);
  return 0;
}

/* The number of outcomes the inputs so far never reached. */
int gpdfscene_fuzz_unreached(void) {
  return !saw_unopened + !saw_no_page + !saw_page;
}
