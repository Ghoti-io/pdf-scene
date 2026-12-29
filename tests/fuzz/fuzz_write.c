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
 * The fuzz entry point of the writer: the bytes build a display list, which is
 * written, under an allocator that may be made to fail and a bound on a page's
 * content.  A file that was written whole must be one the reader draws.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <ghoti.io/image/raster.h>
#include <ghoti.io/pdf-scene/pdf-scene.h>
#include <ghoti.io/pdf-scene/write.h>
#include <ghoti.io/pdf/doc.h>
#include <ghoti.io/shape-geometry/path.h>
#include <ghoti.io/shape-scene/image.h>
#include <ghoti.io/shape-scene/image_paint.h>
#include <ghoti.io/shape-scene/list.h>
#include <ghoti.io/shape-scene/mask.h>
#include <ghoti.io/shape-scene/mesh.h>
#include <ghoti.io/shape-scene/paint.h>
#include <ghoti.io/shape-scene/pattern.h>
#include <ghoti.io/shape-scene/resource.h>
#include <ghoti.io/shape-scene/stroke.h>

int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size);
int gpdfscene_fuzz_unreached(void);

static int saw_written;
static int saw_refused;
static int saw_stopped;
static int saw_kind[5];

/* ---- The bytes ----------------------------------------------------------- */

typedef struct {
  const uint8_t * data;
  size_t size;
  size_t at;
} Bytes;

static unsigned next(Bytes * in) {
  return in->at < in->size ? in->data[in->at++] : 0;
}

/* A coordinate: mostly small and in quarters, now and then far or tiny. */
static double number(Bytes * in) {
  const unsigned byte = next(in);
  if (byte == 0x7f) {
    return 1e7;
  }
  if (byte == 0x80) {
    return 1e-7;
  }
  return (int8_t)byte / 4.0;
}

static double unit(Bytes * in) {
  return next(in) / 255.0;
}

/* ---- What a list holds --------------------------------------------------- */

#define MOST_HELD 256
#define MOST_DEPTH 8

typedef struct {
  GSHSCENE_Store * store;
  GSHSCENE_List * lists[MOST_DEPTH];
  int clips[MOST_DEPTH];
  int groups[MOST_DEPTH];
  int depth;
  const GSHSCENE_Resource * held[MOST_HELD];
  size_t count;
  const GSHSCENE_Resource * picture;
} Build;

static const GSHSCENE_Resource * keep(
    Build * b, GSHSCENE_Result result, const GSHSCENE_Resource * r) {
  if (result != GSHSCENE_OK) {
    return NULL;
  }
  if (b->count == MOST_HELD) {
    gshscene_resource_release(r);
    return NULL;
  }
  b->held[b->count++] = r;
  return r;
}

static GSHGEOM_Map map_of(Bytes * in) {
  GSHGEOM_Map map;
  double linear[4] = {1, 0, 0, 1};
  double move[2];
  if (next(in) & 1) {
    for (int i = 0; i < 4; i++) {
      linear[i] = number(in) / 4;
    }
  }
  move[0] = number(in);
  move[1] = number(in);
  if (gshgeom_map_from_matrix(2, linear, move, &map) != GSHGEOM_OK) {
    (void)gshgeom_map_identity(2, &map);
  }
  return map;
}

static const GSHSCENE_Resource * path_of(Build * b, Bytes * in) {
  GSHGEOM_Path * path = NULL;
  const GSHSCENE_Resource * r = NULL;
  if (gshgeom_path_create(NULL, NULL, 2, &path) != GSHGEOM_OK) {
    return NULL;
  }
  const unsigned steps = 1 + next(in) % 6;
  GSHGEOM_Point p = {number(in), number(in), 0};
  (void)gshgeom_path_move_to(path, p);
  for (unsigned i = 0; i < steps; i++) {
    const unsigned kind = next(in) % 4;
    GSHGEOM_Point q = {number(in), number(in), 0};
    if (kind == 0) {
      GSHGEOM_Point c = {number(in), number(in), 0};
      GSHGEOM_Point d = {number(in), number(in), 0};
      (void)gshgeom_path_cubic_to(path, c, d, q);
    }
    else if (kind == 1) {
      (void)gshgeom_path_close(path);
      (void)gshgeom_path_move_to(path, q);
    }
    else {
      (void)gshgeom_path_line_to(path, q);
    }
  }
  const GSHSCENE_Result made = gshscene_store_intern_path(b->store, path, &r);
  gshgeom_path_destroy(path);
  return keep(b, made, r);
}

static GSHSCENE_Paint solid(Bytes * in) {
  GSHSCENE_Paint paint;
  memset(&paint, 0, sizeof paint);
  for (int i = 0; i < 3; i++) {
    paint.rgba[i] = unit(in);
  }
  const unsigned alpha = next(in);
  paint.rgba[3] = alpha & 1 ? alpha / 255.0 : 1;
  return paint;
}

static size_t stops_of(Bytes * in, GSHSCENE_Gradient_Stop stops[4]) {
  const size_t count = 1 + next(in) % 4;
  memset(stops, 0, 4 * sizeof *stops);
  for (size_t i = 0; i < count; i++) {
    stops[i].offset = (next(in) % 9) / 8.0;
    stops[i].color = solid(in);
  }
  return count;
}

static const GSHSCENE_Resource * gradient_of(Build * b, Bytes * in) {
  GSHSCENE_Gradient g;
  GSHSCENE_Gradient_Stop stops[4];
  const GSHSCENE_Resource * r = NULL;
  memset(&g, 0, sizeof g);
  g.kind = next(in) & 1 ? GSHSCENE_GRADIENT_RADIAL : GSHSCENE_GRADIENT_LINEAR;
  if (g.kind == GSHSCENE_GRADIENT_LINEAR) {
    g.p0[0] = number(in);
    g.p0[1] = number(in);
    g.p1[0] = number(in);
    g.p1[1] = number(in);
  }
  else {
    g.c0[0] = number(in);
    g.c0[1] = number(in);
    g.r0 = number(in);
    g.c1[0] = number(in);
    g.c1[1] = number(in);
    g.r1 = number(in);
  }
  g.map = map_of(in);
  g.extend_start = next(in) % 4;
  g.extend_end = next(in) % 4;
  g.stop_count = stops_of(in, stops);
  g.stops = stops;
  const GSHSCENE_Result made =
      gshscene_store_intern_gradient(b->store, &g, &r);
  return keep(b, made, r);
}

static const GSHSCENE_Resource * image_of(
    Build * b, Bytes * in, const GSHSCENE_Paint * tint) {
  const unsigned kind = next(in) % 6;
  GIMG_Pixel_Format format = kind == 0 || kind == 1 ? GIMG_PIXEL_GRAY8
      : kind == 2 || kind == 3                      ? GIMG_PIXEL_GRAY16
                                                    : GIMG_PIXEL_RGBA8;
  if (kind == 3) {
    format.bits_per_channel[0] = 12;
  }
  if (kind == 4) {
    format.alpha_form =
        next(in) & 1 ? GIMG_ALPHA_PREMULTIPLIED : format.alpha_form;
  }
  if (kind == 5) {
    format.channel_model = GIMG_CHANNEL_RGB;
    format.channel_type = GIMG_CHANNEL_FLOAT;
    format.channel_count = 3;
    for (int i = 0; i < 3; i++) {
      format.bits_per_channel[i] = 32;
    }
    format.bits_per_channel[3] = 0;
    format.alpha_form = GIMG_ALPHA_NONE;
  }
  const uint32_t width = 1 + next(in) % 9;
  const uint32_t height = 1 + next(in) % 5;
  GIMG_Raster * raster = NULL;
  if (gimg_raster_create(width, height, &format, GIMG_RASTER_OWNED, NULL, 0,
          &raster) != GIMG_OK) {
    return NULL;
  }
  unsigned char * pixels = gimg_raster_pixels(raster);
  const size_t stride = gimg_raster_stride_bytes(raster);
  const size_t samples = (size_t)width * format.channel_count;
  for (uint32_t y = 0; y < height; y++) {
    for (size_t i = 0; i < samples; i++) {
      const unsigned byte = next(in);
      if (kind == 5) {
        const float value = byte / 255.0f;
        memcpy(pixels + y * stride + i * sizeof value, &value, sizeof value);
      }
      else if (kind == 2 || kind == 3) {
        const uint16_t value = (uint16_t)(byte * (kind == 3 ? 16 : 257));
        memcpy(pixels + y * stride + i * sizeof value, &value, sizeof value);
      }
      else {
        pixels[y * stride + i] =
            (unsigned char)(kind == 1 ? (byte & 1) * 255 : byte);
      }
    }
  }
  GSHSCENE_Image_Params params;
  memset(&params, 0, sizeof params);
  params.flags = tint && kind < 4 ? GSHSCENE_IMAGE_ALPHA_ONLY : 0;
  const GSHSCENE_Resource * image = NULL;
  GSHSCENE_Result made =
      gshscene_store_intern_image(b->store, raster, &params, &image);
  gimg_raster_destroy(raster);
  if (!keep(b, made, image)) {
    return NULL;
  }
  GSHSCENE_Image_Paint placed;
  gshscene_image_paint_init(&placed);
  placed.image = image;
  placed.map = map_of(in);
  placed.extend_x = next(in) % 4;
  placed.extend_y = next(in) % 4;
  placed.magnify = next(in) % 4;
  placed.minify = next(in) % 4;
  if (next(in) & 1) {
    placed.window[0] = next(in) % width;
    placed.window[1] = next(in) % height;
    placed.window[2] = placed.window[0] + 1;
    placed.window[3] = placed.window[1] + 1;
  }
  placed.tint = params.flags ? tint : NULL;
  const GSHSCENE_Resource * r = NULL;
  made = gshscene_store_intern_image_paint(b->store, &placed, &r);
  return keep(b, made, r);
}

static const GSHSCENE_Resource * pattern_of(Build * b, Bytes * in) {
  if (!b->picture) {
    return NULL;
  }
  GSHSCENE_Pattern pattern;
  gshscene_pattern_init(&pattern);
  pattern.tile = b->picture;
  pattern.x = number(in);
  pattern.y = number(in);
  pattern.w = number(in);
  pattern.h = number(in);
  pattern.x_step = number(in);
  pattern.y_step = number(in);
  const unsigned how = next(in);
  pattern.repeat_x = (how & 7) != 1;
  pattern.repeat_y = (how & 7) != 2;
  pattern.overflow = (how & 7) == 3;
  pattern.map = map_of(in);
  if (how & 8) {
    pattern.has_tint = 1;
    pattern.tint = solid(in);
  }
  const GSHSCENE_Resource * r = NULL;
  const GSHSCENE_Result made =
      gshscene_store_intern_pattern(b->store, &pattern, &r);
  return keep(b, made, r);
}

static const GSHSCENE_Resource * mesh_of(Build * b, Bytes * in) {
  GSHSCENE_Mesh mesh;
  double points[2 * 16 * 3];
  GSHSCENE_Paint colors[4 * 3];
  double params[4 * 3];
  GSHSCENE_Gradient_Stop stops[4];
  memset(&mesh, 0, sizeof mesh);
  mesh.kind = next(in) % 3;
  const size_t per = gshscene_mesh_points(mesh.kind);
  if (!per) {
    mesh.kind = GSHSCENE_MESH_TRIANGLES;
  }
  mesh.element_count = next(in) % 4;
  const size_t corners = gshscene_mesh_corners(mesh.kind);
  for (size_t i = 0;
       i < 2 * gshscene_mesh_points(mesh.kind) * mesh.element_count; i++) {
    points[i] = number(in);
  }
  mesh.points = mesh.element_count ? points : NULL;
  if (next(in) & 1) {
    mesh.stop_count = stops_of(in, stops);
    mesh.stops = stops;
    for (size_t i = 0; i < corners * mesh.element_count; i++) {
      params[i] = number(in) / 16;
    }
    mesh.params = mesh.element_count ? params : NULL;
  }
  else {
    for (size_t i = 0; i < corners * mesh.element_count; i++) {
      colors[i] = solid(in);
    }
    mesh.colors = mesh.element_count ? colors : NULL;
  }
  mesh.map = map_of(in);
  const GSHSCENE_Resource * r = NULL;
  const GSHSCENE_Result made = gshscene_store_intern_mesh(b->store, &mesh, &r);
  return keep(b, made, r);
}

static GSHSCENE_Paint paint_of(Build * b, Bytes * in) {
  const unsigned kind = next(in) % 6;
  GSHSCENE_Paint paint = solid(in);
  const GSHSCENE_Resource * r = NULL;
  uint32_t as = 0;
  int which = 0;
  if (kind == 1) {
    r = gradient_of(b, in);
    as = GSHSCENE_PAINT_GRADIENT;
    which = 0;
  }
  else if (kind == 2) {
    const GSHSCENE_Paint tint = solid(in);
    r = image_of(b, in, next(in) & 1 ? &tint : NULL);
    as = GSHSCENE_PAINT_IMAGE;
    which = 1;
  }
  else if (kind == 3) {
    r = pattern_of(b, in);
    as = GSHSCENE_PAINT_PATTERN;
    which = 2;
  }
  else if (kind == 4) {
    r = mesh_of(b, in);
    as = GSHSCENE_PAINT_MESH;
    which = 3;
  }
  if (r) {
    const double alpha = paint.rgba[3];
    memset(&paint, 0, sizeof paint);
    paint.kind = as;
    paint.resource = r;
    paint.rgba[3] = alpha;
    saw_kind[which] = 1;
  }
  return paint;
}

static void stroked(Build * b, Bytes * in, GSHSCENE_List * list) {
  GSHSCENE_Stroke_Style style;
  double dashes[2];
  memset(&style, 0, sizeof style);
  style.width = next(in) / 8.0;
  style.width_space = next(in) % 2;
  style.join = next(in) % 3;
  style.miter_limit = 1 + next(in) % 8;
  style.cap = next(in) % 3;
  style.degenerate = next(in) % 2;
  if (next(in) & 1) {
    dashes[0] = next(in) / 16.0;
    dashes[1] = next(in) / 16.0;
    style.dashes = dashes;
    style.dash_count = 2;
  }
  const GSHSCENE_Resource * line = NULL;
  const GSHSCENE_Result made =
      gshscene_store_intern_stroke_style(b->store, &style, &line);
  if (!keep(b, made, line)) {
    return;
  }
  const GSHSCENE_Resource * path = path_of(b, in);
  const GSHSCENE_Paint paint = paint_of(b, in);
  const GSHGEOM_Map map = map_of(in);
  if (path) {
    (void)gshscene_list_stroke(list, path, line, &map, &paint, 0, 0.0);
  }
}

static void grouped(Build * b, Bytes * in, GSHSCENE_List * list) {
  GSHSCENE_Group group;
  memset(&group, 0, sizeof group);
  group.opacity = unit(in);
  group.composite = next(in) % 16;
  group.isolation = next(in) % 2;
  group.knockout = next(in) % 4 == 0;
  if ((next(in) & 1) && b->picture) {
    GSHSCENE_Mask mask;
    memset(&mask, 0, sizeof mask);
    mask.picture = b->picture;
    if (next(in) & 1) {
      mask.mode = GSHSCENE_MASK_ALPHA;
    }
    else {
      mask.mode = GSHSCENE_MASK_LUMINANCE;
      mask.coefficients = next(in) % 3;
      for (int i = 0; i < 3; i++) {
        mask.backdrop[i] = next(in) & 1 ? unit(in) : 0;
      }
    }
    if (next(in) & 1) {
      mask.transfer.kind = GSHSCENE_TRANSFER_EXPONENTIAL;
      mask.transfer.c0 = unit(in);
      mask.transfer.c1 = unit(in);
      mask.transfer.n = next(in) / 32.0;
    }
    const GSHSCENE_Resource * r = NULL;
    const GSHSCENE_Result made =
        gshscene_store_intern_mask(b->store, &mask, &r);
    if (keep(b, made, r)) {
      group.soft_mask = r;
      group.soft_mask_map = map_of(in);
      saw_kind[4] = 1;
    }
  }
  if (gshscene_list_group_push(list, &group, 0, 0.0) == GSHSCENE_OK) {
    b->groups[b->depth]++;
  }
}

/* Close what the list in hand has open. */
static void balanced(Build * b) {
  GSHSCENE_List * list = b->lists[b->depth];
  /* Clips and groups nest, so whichever pop is taken is the right one. */
  while (b->clips[b->depth] || b->groups[b->depth]) {
    if (b->clips[b->depth] && gshscene_list_clip_pop(list) == GSHSCENE_OK) {
      b->clips[b->depth]--;
    }
    else if (b->groups[b->depth] &&
        gshscene_list_group_pop(list) == GSHSCENE_OK) {
      b->groups[b->depth]--;
    }
    else {
      break;
    }
  }
}

/* A picture to tile and mask with before the input has made one: a square. */
static void first_picture(Build * b) {
  static const uint8_t square[] = {3, 0, 0, 2, 16, 0, 2, 16, 16, 2, 0, 16};
  Bytes in = {square, sizeof square, 0};
  GSHSCENE_List * list = NULL;
  const GSHSCENE_Resource * path = path_of(b, &in);
  if (!path ||
      gshscene_list_create(NULL, NULL, b->store, &list) != GSHSCENE_OK) {
    return;
  }
  GSHSCENE_Paint paint;
  memset(&paint, 0, sizeof paint);
  paint.rgba[0] = paint.rgba[3] = 1;
  GSHGEOM_Map map;
  const GSHSCENE_Resource * r = NULL;
  if (gshgeom_map_identity(2, &map) == GSHGEOM_OK &&
      gshscene_list_fill(list, path, &map, GSHGEOM_FILL_NONZERO, &paint, 0,
          0.0) == GSHSCENE_OK &&
      gshscene_list_close(list) == GSHSCENE_OK) {
    const GSHSCENE_Result made =
        gshscene_store_intern_picture(b->store, list, &r);
    if (keep(b, made, r)) {
      b->picture = r;
    }
  }
  gshscene_list_destroy(list);
}

static void build(Build * b, Bytes * in) {
  for (int step = 0; step < 48 && in->at < in->size; step++) {
    GSHSCENE_List * list = b->lists[b->depth];
    switch (next(in) % 9) {
    case 0: {
      const GSHSCENE_Resource * path = path_of(b, in);
      const GSHSCENE_Paint paint = paint_of(b, in);
      const GSHGEOM_Map map = map_of(in);
      if (path) {
        (void)gshscene_list_fill(list, path, &map,
            next(in) & 1 ? GSHGEOM_FILL_EVEN_ODD : GSHGEOM_FILL_NONZERO,
            &paint, 0, 0.0);
      }
      break;
    }
    case 1:
      stroked(b, in, list);
      break;
    case 2: {
      const GSHSCENE_Resource * path = path_of(b, in);
      const GSHGEOM_Map map = map_of(in);
      if (path &&
          gshscene_list_clip_push(list, path, &map, GSHGEOM_FILL_NONZERO, 0,
              0.0) == GSHSCENE_OK) {
        b->clips[b->depth]++;
      }
      break;
    }
    case 3:
      if (b->clips[b->depth] && gshscene_list_clip_pop(list) == GSHSCENE_OK) {
        b->clips[b->depth]--;
      }
      break;
    case 4:
      grouped(b, in, list);
      break;
    case 5:
      if (b->groups[b->depth] &&
          gshscene_list_group_pop(list) == GSHSCENE_OK) {
        b->groups[b->depth]--;
      }
      break;
    case 6:
      if (b->picture) {
        const GSHGEOM_Map map = map_of(in);
        (void)gshscene_list_instance(list, b->picture, &map, 0, 0.0);
      }
      break;
    case 7:
      if (b->depth + 1 < MOST_DEPTH &&
          gshscene_list_create(NULL, NULL, b->store,
              &b->lists[b->depth + 1]) == GSHSCENE_OK) {
        b->depth++;
        b->clips[b->depth] = b->groups[b->depth] = 0;
      }
      break;
    default:
      if (b->depth) {
        balanced(b);
        const GSHSCENE_Resource * r = NULL;
        if (gshscene_list_close(list) == GSHSCENE_OK) {
          const GSHSCENE_Result made =
              gshscene_store_intern_picture(b->store, list, &r);
          if (keep(b, made, r)) {
            b->picture = r;
          }
        }
        gshscene_list_destroy(list);
        b->depth--;
      }
      break;
    }
  }
}

/* ---- Writing ------------------------------------------------------------- */

/* An allocator that fails from its `left`th request on; 0 never does. */
typedef struct {
  size_t left;
  int failed;
} Failing;

static int allowed(void * context) {
  Failing * f = context;
  if (!f->left) {
    return 1;
  }
  if (f->left == 1) {
    f->failed = 1;
    return 0;
  }
  f->left--;
  return 1;
}

static void * failing_malloc(void * c, size_t n) {
  return allowed(c) ? malloc(n) : NULL;
}
static void * failing_calloc(void * c, size_t n, size_t m) {
  return allowed(c) ? calloc(n, m) : NULL;
}
static void * failing_realloc(void * c, void * p, size_t n) {
  return allowed(c) ? realloc(p, n) : NULL;
}
static void failing_free(void * c, void * p) {
  (void)c;
  free(p);
}

typedef struct {
  char * data;
  size_t length;
  size_t capacity;
} File;

static GPDF_Result take(void * context, const void * bytes, size_t length) {
  File * file = context;
  if (file->length + length > file->capacity) {
    size_t capacity = (file->length + length) * 2;
    char * grown = realloc(file->data, capacity);
    if (!grown) {
      return GPDF_ERR_OOM;
    }
    file->data = grown;
    file->capacity = capacity;
  }
  memcpy(file->data + file->length, bytes, length);
  file->length += length;
  return GPDF_OK;
}

/* A file the writer called whole must be one the reader draws. */
static void read_back(const File * file) {
  GPDF_Source * source = NULL;
  GPDF_Doc * doc = NULL;
  GSHSCENE_Store * store = NULL;
  GSHSCENE_List * list = NULL;
  GPDFSCENE_Page_Report report;
  if (gpdf_source_create_memory(NULL, file->data, file->length, &source) !=
          GPDF_OK ||
      gpdf_doc_load(NULL, source, NULL, &doc) != GPDF_OK ||
      gshscene_store_create(NULL, NULL, &store) != GSHSCENE_OK ||
      gshscene_list_create(NULL, NULL, store, &list) != GSHSCENE_OK ||
      gpdfscene_render_page(doc, 0, store, list, NULL, &report) !=
          GPDFSCENE_OK ||
      gshscene_list_close(list) != GSHSCENE_OK ||
      report.count[GPDFSCENE_SKIPPED_DAMAGE]) {
    abort();
  }
  gshscene_list_destroy(list);
  gshscene_store_destroy(store);
  gpdf_doc_free(doc);
  gpdf_source_destroy(source);
}

static void written(const GSHSCENE_List * list, Bytes * in) {
  GPDFSCENE_Write_Options options;
  memset(&options, 0, sizeof options);
  const unsigned how = next(in);
  options.uncompressed = how & 1;
  if (how & 2) {
    options.max_content_bytes = 1 + 8 * (size_t)next(in);
  }
  if (how & 4) {
    options.tolerance = next(in) & 1 ? 16 : 1.0 / 16384;
  }
  Failing failing = {0, 0};
  if (how & 8) {
    failing.left = 1 + next(in) + 256 * (size_t)(next(in) % 4);
  }
  const GPDF_Allocator allocator = {&failing, failing_malloc, failing_calloc,
      failing_realloc, failing_free};
  GPDFSCENE_Writer * writer = NULL;
  File file = {NULL, 0, 0};
  GSHSCENE_Report * report = NULL;
  GPDFSCENE_Result result =
      gpdfscene_writer_create(&allocator, &options, &writer);
  if (result == GPDFSCENE_OK &&
      gshscene_report_create(NULL, NULL, &report) == GSHSCENE_OK) {
    result = gpdfscene_writer_add_page(writer, list, 64, 64,
        how & 16 ? GSHSCENE_RENDER_STRICT : 0, report);
    GSHSCENE_Report_Summary summary;
    if (gshscene_report_summary(report, &summary) == GSHSCENE_OK &&
        summary.by_class[GSHSCENE_ENTRY_REFUSED]) {
      saw_refused = 1;
    }
  }
  if (result == GPDFSCENE_OK) {
    result = gpdfscene_writer_save(writer, NULL, take, &file);
  }
  if (result == GPDFSCENE_OK) {
    if (!failing.failed) {
      saw_written = 1;
      read_back(&file);
    }
  }
  else {
    /* Each way of stopping has a cause: nothing else is allowed. */
    saw_stopped = 1;
    if (!(result == GPDFSCENE_ERR_OOM && failing.failed) &&
        !(result == GPDFSCENE_ERR_LIMIT) &&
        !(result == GPDFSCENE_ERR_UNSUPPORTED && (how & 16))) {
      abort();
    }
  }
  gshscene_report_destroy(report);
  gpdfscene_writer_destroy(writer);
  free(file.data);
}

int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size) {
  Bytes in = {data, size, 0};
  Build b;
  memset(&b, 0, sizeof b);
  if (gshscene_store_create(NULL, NULL, &b.store) != GSHSCENE_OK) {
    return 0;
  }
  if (gshscene_list_create(NULL, NULL, b.store, &b.lists[0]) == GSHSCENE_OK) {
    /* The writer's choices are read from the start, the list from the rest. */
    const size_t options = size < 8 ? size : 8;
    Bytes choices = {data, options, 0};
    in.at = options;
    first_picture(&b);
    build(&b, &in);
    while (b.depth) {
      gshscene_list_destroy(b.lists[b.depth--]);
    }
    balanced(&b);
    if (gshscene_list_close(b.lists[0]) == GSHSCENE_OK) {
      written(b.lists[0], &choices);
    }
    gshscene_list_destroy(b.lists[0]);
  }
  while (b.count) {
    gshscene_resource_release(b.held[--b.count]);
  }
  gshscene_store_destroy(b.store);
  return 0;
}

/* The number of outcomes the inputs so far never reached. */
int gpdfscene_fuzz_unreached(void) {
  int unreached = !saw_written + !saw_refused + !saw_stopped;
  for (int i = 0; i < 5; i++) {
    unreached += !saw_kind[i];
  }
  return unreached;
}
