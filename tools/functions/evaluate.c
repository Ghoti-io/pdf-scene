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
 * evaluate FILE.pdf POINTS: for each line of POINTS, an object number and the
 * inputs, prints the object number and the values of that function, or
 * `error`.
 */

#include <ghoti.io/pdf-scene/function.h>
#include <ghoti.io/pdf/source.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char ** argv) {
  GPDF_Source * source = NULL;
  GPDF_Doc * doc = NULL;
  FILE * points;
  char line[2048];
  unsigned long held = 0;
  GPDFSCENE_Function * function = NULL;

  FILE * file;
  static char bytes[1 << 22];
  size_t size;

  if (argc != 3 || !(points = fopen(argv[2], "r")) ||
      !(file = fopen(argv[1], "rb"))) {
    fprintf(stderr, "usage: evaluate FILE.pdf POINTS\n");
    return 2;
  }
  size = fread(bytes, 1, sizeof bytes, file);
  fclose(file);
  if (gpdf_source_create_memory(NULL, bytes, size, &source) != GPDF_OK ||
      gpdf_doc_load(NULL, source, NULL, &doc) != GPDF_OK) {
    fprintf(stderr, "evaluate: cannot open %s\n", argv[1]);
    return 1;
  }
  while (fgets(line, sizeof line, points)) {
    double in[GPDFSCENE_FUNCTION_VALUES] = {0};
    double out[GPDFSCENE_FUNCTION_VALUES];
    char * at = line;
    unsigned long number = strtoul(at, &at, 10);
    for (size_t i = 0; i < GPDFSCENE_FUNCTION_VALUES; i++) {
      in[i] = strtod(at, &at);
    }
    if (number != held) {
      const GPDF_Object * object = NULL;
      gpdfscene_function_free(function);
      function = NULL;
      held = number;
      if (gpdf_doc_resolve(doc, (GPDF_Ref){(uint32_t)number, 0}, &object) ==
          GPDF_OK) {
        (void)gpdfscene_function_load(doc, object, NULL, &function);
      }
    }
    printf("%lu", number);
    if (function &&
        gpdfscene_function_evaluate(function, in, out) == GPDFSCENE_OK) {
      for (size_t i = 0; i < gpdfscene_function_outputs(function); i++) {
        printf(" %.9g", out[i]);
      }
      printf("\n");
    } else {
      printf(" error\n");
    }
  }
  gpdfscene_function_free(function);
  gpdf_doc_free(doc);
  gpdf_source_destroy(source);
  fclose(points);
  return 0;
}
