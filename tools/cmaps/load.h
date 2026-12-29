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

#ifndef GHOTI_IO_GPDFSCENE_TOOLS_CMAPS_LOAD_H
#define GHOTI_IO_GPDFSCENE_TOOLS_CMAPS_LOAD_H

#include <ghoti.io/pdf-scene/render.h>

#include <stdio.h>
#include <stdlib.h>

/* The corpus tools run from the project directory and draw as a caller with
 * the predefined CMaps does.  Without them a measure would be of something
 * else, so that is a failure. */
static inline void load_cmaps(GPDFSCENE_Render_Options * options) {
  static void * data = NULL; /* Read once, for every page. */
  static long size = -1;

  if (!data) {
    FILE * file = fopen("data/cmaps.bin", "rb");
    size = file && !fseek(file, 0, SEEK_END) ? ftell(file) : -1;
    data = size > 0 ? malloc((size_t)size) : NULL;
    if (!data || fseek(file, 0, SEEK_SET) ||
        fread(data, 1, (size_t)size, file) != (size_t)size) {
      fprintf(stderr, "cannot read data/cmaps.bin\n");
      exit(2);
    }
    fclose(file);
  }
  options->cmap_data = data;
  options->cmap_data_size = (size_t)size;
}

#endif
