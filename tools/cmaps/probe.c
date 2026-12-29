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
 * Look codes up in cmaps.bin as the library does, for verify.py.  A line
 * "cid NAME" or "unicode NAME" on the input takes a map up, and each line of
 * hexadecimal after it is a code of that map.
 */

#include "../../src/text/cmap.h"

#include <ghoti.io/pdf/allocator.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char * argv[]) {
  const GPDF_Allocator * allocator = gpdf_allocator_default();
  gpdfscene_Pack pack = {NULL, 0};
  gpdfscene_Cmap * cmap = NULL;
  gpdfscene_ToUnicode * unicode = NULL;
  uint8_t * data = NULL;
  char line[128];
  FILE * file = argc == 2 ? fopen(argv[1], "rb") : NULL;
  long size = file && !fseek(file, 0, SEEK_END) ? ftell(file) : -1;

  if (size <= 0 || fseek(file, 0, SEEK_SET) ||
      !(data = malloc((size_t)size)) ||
      fread(data, 1, (size_t)size, file) != (size_t)size) {
    fprintf(stderr, "usage: probe CMAPS.BIN < codes\n");
    return 2;
  }
  fclose(file);
  pack.data = data;
  pack.size = (size_t)size;
  while (fgets(line, sizeof line, stdin)) {
    line[strcspn(line, "\n")] = '\0';
    if (!strncmp(line, "cid ", 4)) {
      gpdfscene_cmap_destroy(allocator, cmap);
      cmap = NULL;
      if (gpdfscene_cmap_named(allocator, &pack, (const uint8_t *)line + 4,
              strlen(line + 4), &cmap) != GPDFSCENE_OK || !cmap) {
        puts("missing");
        continue;
      }
      printf("vertical %d\n", gpdfscene_cmap_vertical(cmap));
    }
    else if (!strncmp(line, "unicode ", 8)) {
      gpdfscene_cmap_destroy(allocator, cmap);
      cmap = NULL;
      gpdfscene_tounicode_destroy(allocator, unicode);
      unicode = NULL;
      if (gpdfscene_collection_load(allocator, &pack, line + 8, &unicode) !=
              GPDFSCENE_OK || !unicode) {
        puts("missing");
        continue;
      }
      puts("ok");
    }
    else if (cmap) {
      const size_t length = strlen(line) / 2;
      const unsigned long code = strtoul(line, NULL, 16);
      uint8_t bytes[4] = {0};
      size_t at = 0;
      unsigned width = 0;
      uint32_t cid;
      size_t i;
      for (i = 0; i < length && i < 4; i++) {
        bytes[i] = (uint8_t)(code >> (8 * (length - 1 - i)));
      }
      cid = gpdfscene_cmap_next(cmap, bytes, length, &at, &width);
      if (at == length) {
        printf("%u\n", (unsigned)cid);
      }
      else {
        puts("split");
      }
    }
    else {
      uint32_t characters[GPDFSCENE_MOST_CHARACTERS];
      const size_t count = unicode
          ? gpdfscene_tounicode_lookup(
                unicode, (uint32_t)strtoul(line, NULL, 16), characters)
          : 0;
      size_t i;
      for (i = 0; i < count; i++) {
        printf(i ? " %u" : "%u", (unsigned)characters[i]);
      }
      puts("");
    }
  }
  gpdfscene_cmap_destroy(allocator, cmap);
  gpdfscene_tounicode_destroy(allocator, unicode);
  free(data);
  return 0;
}
