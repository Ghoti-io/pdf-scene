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
 * gpdfscene_check() over arbitrary files.  What loads is checked at every level, once
 * to the end and once again, and the two reports must list the same rules at
 * the same places: a check reads the document and changes nothing.
 */

#include <ghoti.io/pdf-scene/check.h>
#include <ghoti.io/pdf/pdf.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* refused on loading, loaded, checked and something found. */
enum { REFUSED, LOADED, FOUND, OUTCOMES };
static int saw[OUTCOMES];

int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size);
int gpdfscene_fuzz_unreached(void);

static void same(
    const GPDF_CheckReport * a, const GPDF_CheckReport * b) {
  const size_t count = gpdf_check_finding_count(a);
  if (gpdf_check_finding_count(b) != count) {
    abort();
  }
  for (size_t i = 0; i < count; i++) {
    GPDF_CheckFinding x;
    GPDF_CheckFinding y;
    if (gpdf_check_finding(a, i, &x) != GPDF_OK ||
        gpdf_check_finding(b, i, &y) != GPDF_OK || x.rule != y.rule ||
        x.page != y.page || x.object.number != y.object.number ||
        x.object.generation != y.object.generation) {
      abort();
    }
  }
}

int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size) {
  GPDF_Source * source = NULL;
  GPDF_Doc * doc = NULL;
  GPDF_LoadOptions options;
  GPDF_Limits limits;

  gpdf_limits_default(&limits);
  /* Small enough that a mutated count cannot make one input slow. */
  limits.max_objects = 1u << 16;
  limits.max_stream_bytes = 1u << 20;
  limits.max_decoded_bytes = 1u << 22;
  limits.max_cache_bytes = 1u << 22;
  memset(&options, 0, sizeof options);
  options.limits = &limits;
  if (gpdf_source_create_memory(NULL, data, size, &source) != GPDF_OK) {
    return 0;
  }
  if (gpdf_doc_load(NULL, source, &options, &doc) != GPDF_OK) {
    saw[REFUSED] = 1;
    gpdf_source_destroy(source);
    return 0;
  }
  saw[LOADED] = 1;
  for (int level = 0; level < GPDF_CHECK_LEVEL_COUNT; level++) {
    GPDF_CheckReport * first = NULL;
    GPDF_CheckReport * again = NULL;
    const GPDFSCENE_Result result =
        gpdfscene_check(doc, (GPDF_CheckLevel)level, NULL, &first);
    if (result == GPDFSCENE_OK) {
      if (gpdf_check_finding_count(first)) {
        saw[FOUND] = 1;
      }
      if (gpdfscene_check(doc, (GPDF_CheckLevel)level, NULL, &again) ==
          GPDFSCENE_OK) {
        same(first, again);
      }
    }
    gpdf_check_report_destroy(first);
    gpdf_check_report_destroy(again);
  }
  gpdf_doc_free(doc);
  gpdf_source_destroy(source);
  return 0;
}

int gpdfscene_fuzz_unreached(void) {
  int missing = 0;
  for (int i = 0; i < OUTCOMES; i++) {
    missing += !saw[i];
  }
  return missing;
}
