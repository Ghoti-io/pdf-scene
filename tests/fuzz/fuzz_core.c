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

int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size) {
  GPDF_Source * source = NULL;
  GPDF_Doc * doc = NULL;
  GSHSCENE_Store * store = NULL;
  GSHSCENE_List * list = NULL;
  if (gpdf_source_create_memory(NULL, data, size, &source) != GPDF_OK) {
    return 0;
  }
  if (gpdf_doc_load(NULL, source, NULL, &doc) != GPDF_OK) {
    saw_unopened = 1;
  }
  else if (gshscene_store_create(NULL, NULL, &store) == GSHSCENE_OK &&
      gshscene_list_create(NULL, NULL, store, &list) == GSHSCENE_OK) {
    GPDFSCENE_Result result = gpdfscene_render_page(doc, 0, list);
    if (result == GPDFSCENE_OK || gshscene_list_count(list) != 0) {
      abort();
    }
    if (result == GPDFSCENE_ERR_UNSUPPORTED) {
      saw_page = 1;
    }
    else {
      saw_no_page = 1;
    }
  }
  gshscene_list_destroy(list);
  gshscene_store_destroy(store);
  gpdf_doc_free(doc);
  gpdf_source_destroy(source);
  return 0;
}

/* The number of outcomes the inputs so far never reached. */
int gpdfscene_fuzz_unreached(void) {
  return !saw_unopened + !saw_no_page + !saw_page;
}
