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
 * Draw, with the reference rasterizer, the pages of some files on which
 * nothing is left out, for compare.py.  Usage: draw OUT-DIR LIST, where LIST
 * names one file to a line.  Writes OUT-DIR/N.ppm and one line of
 * OUT-DIR/pages for each page drawn: N, the page, and the file.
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

#include "../cmaps/load.h"

/* Pixels to a point, the pages taken of one file, and the largest side. */
#define SCALE 2.0
#define MOST_PAGES 4
#define MOST_SIDE 4000

static GPDF_Result read_at(void * context, uint64_t offset, void * buffer,
    size_t size, size_t * got) {
  FILE * file = context;
  if (fseek(file, (long)offset, SEEK_SET) != 0) {
    return GPDF_ERR_IO;
  }
  *got = fread(buffer, 1, size, file);
  return ferror(file) ? GPDF_ERR_IO : GPDF_OK;
}

/* A white page under the drawing. */
static int paper(GSHSCENE_Store * store, GSHSCENE_List * list, double w,
    double h) {
  GSHGEOM_Path * path = NULL;
  const GSHSCENE_Resource * resource = NULL;
  GSHSCENE_Paint white;
  GSHGEOM_Map identity;
  memset(&white, 0, sizeof white);
  white.rgba[0] = white.rgba[1] = white.rgba[2] = white.rgba[3] = 1;
  int ok = gshgeom_map_identity(2, &identity) == GSHGEOM_OK &&
      gshgeom_path_create(NULL, NULL, 2, &path) == GSHGEOM_OK &&
      gshgeom_path_move_to(path, (GSHGEOM_Point){0, 0, 0}) == GSHGEOM_OK &&
      gshgeom_path_line_to(path, (GSHGEOM_Point){w, 0, 0}) == GSHGEOM_OK &&
      gshgeom_path_line_to(path, (GSHGEOM_Point){w, h, 0}) == GSHGEOM_OK &&
      gshgeom_path_line_to(path, (GSHGEOM_Point){0, h, 0}) == GSHGEOM_OK &&
      gshgeom_path_close(path) == GSHGEOM_OK &&
      gshscene_store_intern_path(store, path, &resource) == GSHSCENE_OK &&
      gshscene_list_fill(list, resource, &identity, GSHGEOM_FILL_NONZERO,
          &white, 0, 0.0) == GSHSCENE_OK;
  gshscene_resource_release(resource);
  gshgeom_path_destroy(path);
  return ok;
}

/* The page's own group, so that nothing in it blends with the paper. */
static int push_page(GSHSCENE_List * list) {
  GSHSCENE_Group group;
  memset(&group, 0, sizeof group);
  group.opacity = 1;
  group.isolation = GSHSCENE_ISOLATION_ISOLATED;
  return gshscene_list_group_push(list, &group, 0, 0.0) == GSHSCENE_OK;
}

static int write_ppm(const char * name, const GIMG_Raster * raster, int w,
    int h) {
  FILE * out = fopen(name, "wb");
  if (!out) {
    return 0;
  }
  fprintf(out, "P6\n%d %d\n255\n", w, h);
  const uint8_t * pixels = gimg_raster_pixels_const(raster);
  size_t stride = gimg_raster_stride_bytes(raster);
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      fwrite(pixels + stride * (size_t)y + 4 * (size_t)x, 1, 3, out);
    }
  }
  return fclose(out) == 0;
}

/* Draw one page to a file; 0 when it was left out or could not be. */
/* A page as a reader shows it. */
static GPDFSCENE_Render_Options SHOWN = {.annotations = true};

static int page_to(GPDF_Doc * doc, size_t index, const char * name) {
  GSHSCENE_Store * store = NULL;
  GSHSCENE_List * list = NULL;
  GSHSCENE_Sink * sink = NULL;
  GSHSCENE_Report * drawn = NULL;
  GIMG_Raster * raster = NULL;
  GPDFSCENE_Page_Report report;
  double w = 0;
  double h = 0;
  int ok = 0;
  if (gpdfscene_page_size(doc, index, &w, &h) == GPDFSCENE_OK && w > 0 &&
      h > 0 && w * SCALE <= MOST_SIDE && h * SCALE <= MOST_SIDE &&
      gshscene_store_create(NULL, NULL, &store) == GSHSCENE_OK &&
      gshscene_list_create(NULL, NULL, store, &list) == GSHSCENE_OK &&
      paper(store, list, w + 1 / SCALE, h + 1 / SCALE) &&
      push_page(list) &&
      gpdfscene_render_page(doc, index, store, list, &SHOWN, &report) ==
          GPDFSCENE_OK &&
      gshscene_list_group_pop(list) == GSHSCENE_OK &&
      gpdfscene_report_complete(&report) &&
      !report.count[GPDFSCENE_APPROXIMATED_CMYK] &&
      gshscene_list_close(list) == GSHSCENE_OK) {
    int width = (int)(w * SCALE);
    int height = (int)(h * SCALE);
    width += (double)width < w * SCALE;
    height += (double)height < h * SCALE;
    GIMG_Pixel_Format format = GIMG_PIXEL_RGBA8;
    GSHSCENE_Target target;
    GSHSCENE_Render_Request request;
    memset(&target, 0, sizeof target);
    memset(&request, 0, sizeof request);
    target.kind = GSHSCENE_TARGET_RASTER;
    ok = gshgeom_map_scale(2, SCALE, SCALE, 1.0, &target.map) == GSHGEOM_OK &&
        gimg_raster_create(width, height, &format, GIMG_RASTER_OWNED, NULL, 0,
            &raster) == GIMG_OK &&
        gshcpu_sink_create(NULL, NULL, NULL, &sink) == GSHCPU_OK &&
        gshscene_report_create(NULL, NULL, &drawn) == GSHSCENE_OK;
    if (ok) {
      target.surface = raster;
      request.list = list;
      request.target = &target;
      request.report = drawn;
      ok = gshscene_sink_render(sink, &request) == GSHSCENE_OK &&
          write_ppm(name, raster, width, height);
    }
  }
  gshscene_report_destroy(drawn);
  gshscene_sink_destroy(sink);
  gimg_raster_destroy(raster);
  gshscene_list_destroy(list);
  gshscene_store_destroy(store);
  return ok;
}

int main(int argc, char * argv[]) {
  load_cmaps(&SHOWN);
  char line[4096];
  char name[4096];
  size_t drawn = 0;
  if (argc != 3) {
    fprintf(stderr, "usage: draw OUT-DIR LIST\n");
    return 2;
  }
  FILE * list = fopen(argv[2], "r");
  snprintf(name, sizeof name, "%s/pages", argv[1]);
  FILE * pages = fopen(name, "w");
  if (!list || !pages) {
    fprintf(stderr, "draw: cannot open the list or the output\n");
    return 2;
  }
  while (fgets(line, sizeof line, list)) {
    line[strcspn(line, "\n")] = '\0';
    FILE * file = fopen(line, "rb");
    if (!file) {
      fprintf(stderr, "draw: cannot open %s\n", line);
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
        snprintf(name, sizeof name, "%s/%zu.ppm", argv[1], drawn);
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
  printf("draw: %zu pages drawn\n", drawn);
  return fclose(pages) == 0 ? 0 : 2;
}
