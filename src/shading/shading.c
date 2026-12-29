/* SPDX-License-Identifier: LGPL-3.0-only */
/*
 * Ghoti.io pdf-scene
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This library is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3.
 *
 * This library is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public License
 * for more details.
 */

#include "shading.h"

#include <ghoti.io/image/image.h>
#include <ghoti.io/pdf-scene/function.h>
#include <ghoti.io/shape-scene/image.h>

#include <string.h>

/* The most elements a mesh is read to; what follows is left out. */
#define MOST_ELEMENTS (1u << 17)

/* The function is first sampled at this many even steps, so that a stitched
 * one's parts are met, and each step is halved until the color in its middle
 * is within TOLERANCE of the straight line between its ends. */
#define STEPS 32
#define DEPTH 8
#define TOLERANCE (1.0 / 512)
#define MOST_STOPS 4096

typedef struct Sampler {
  const GPDF_Allocator * allocator;
  const GPDFSCENE_Function * function;
  gpdfscene_Colors * colors;
  const gpdfscene_Space * space;
  const GPDF_Object * resources;
  int intent;
  double low, high; /* The domain. */
  gpdfscene_Shading * out;
  size_t room;
  bool nothing; /* The space marks nothing, or a color cannot be had. */
  GPDFSCENE_Result result;
} Sampler;

static GPDFSCENE_Result entry(GPDF_Doc * doc, const GPDF_Object * dictionary,
    const char * key, const GPDF_Object ** out) {
  GPDF_Result read = gpdf_doc_dictionary_get(doc, dictionary, key, out);
  if (read != GPDF_OK) {
    *out = NULL;
  }
  return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
}

/* The numbers of an array of exactly `count`; false for anything else. */
static bool numbers(GPDF_Doc * doc, const GPDF_Object * array, size_t count,
    double * out, GPDFSCENE_Result * result) {
  size_t i;
  if (gpdf_object_type(array) != GPDF_OBJECT_ARRAY ||
      gpdf_array_count(array) != count) {
    return false;
  }
  for (i = 0; i < count; i++) {
    const GPDF_Object * value = NULL;
    GPDF_Result read = gpdf_doc_get(doc, gpdf_array_get(array, i), &value);
    double number = 0;
    if (read == GPDF_ERR_OOM) {
      *result = GPDFSCENE_ERR_OOM;
    }
    if (read != GPDF_OK ||
        gpdf_object_number(value, &number) != GPDF_OK ||
        !(number > -1e15 && number < 1e15)) {
      return false;
    }
    out[i] = number;
  }
  return true;
}

/* The color the function has at `in`. */
static bool color_of(Sampler * sampler, const double * in, double * rgb) {
  double values[GPDFSCENE_MOST_COMPONENTS] = {0};
  gpdfscene_Paint_Kind kind = GPDFSCENE_PAINT_UNKNOWN;
  gpdfscene_Color_Use use = {0, false};
  size_t i;
  GPDFSCENE_Result result =
      gpdfscene_function_evaluate(sampler->function, in, values);
  if (result == GPDFSCENE_OK) {
    gpdfscene_space_clamp(sampler->space, values);
    result = gpdfscene_colors_convert(sampler->colors, sampler->space,
        sampler->resources, values, sampler->intent, rgb, &kind, &use);
  }
  if (result != GPDFSCENE_OK || kind != GPDFSCENE_PAINT_COLOR) {
    if (result == GPDFSCENE_ERR_OOM || result == GPDFSCENE_ERR_LIMIT) {
      sampler->result = result;
    }
    sampler->nothing = true;
    return false;
  }
  sampler->out->use.cmyk |= use.cmyk;
  sampler->out->use.profile_bad |= use.profile_bad;
  for (i = 0; i < 3; i++) {
    rgb[i] = rgb[i] > 0 ? (rgb[i] < 1 ? rgb[i] : 1) : 0;
  }
  return true;
}

/* The color at `t`, which runs from 0 to 1 along the axis. */
static bool color_at(Sampler * sampler, double t, double * rgb) {
  const double in = sampler->low + t * (sampler->high - sampler->low);
  return color_of(sampler, &in, rgb);
}

static void add_stop(Sampler * sampler, double offset, const double * rgb) {
  gpdfscene_Shading * out = sampler->out;
  GSHSCENE_Gradient_Stop * stop;
  if (out->stop_count == sampler->room) {
    size_t room = sampler->room ? 2 * sampler->room : 64;
    GSHSCENE_Gradient_Stop * grown = sampler->allocator->realloc_fn(
        sampler->allocator->ctx, out->stops, room * sizeof *grown);
    if (!grown) {
      sampler->result = GPDFSCENE_ERR_OOM;
      sampler->nothing = true;
      return;
    }
    out->stops = grown;
    sampler->room = room;
  }
  stop = &out->stops[out->stop_count++];
  memset(stop, 0, sizeof *stop);
  stop->offset = offset;
  stop->color.kind = GSHSCENE_PAINT_SOLID;
  memcpy(stop->color.rgba, rgb, 3 * sizeof *rgb);
  stop->color.rgba[3] = 1;
}

/* The stops after the one at `a`, through the one at `b`. */
static void between(Sampler * sampler, double a, const double * at_a, double b,
    const double * at_b, unsigned depth) {
  const double middle = a + (b - a) / 2;
  double rgb[3];
  bool straight = true;
  size_t i;
  if (sampler->nothing || !color_at(sampler, middle, rgb)) {
    return;
  }
  for (i = 0; i < 3; i++) {
    double off = rgb[i] - (at_a[i] + at_b[i]) / 2;
    straight = straight && off <= TOLERANCE && off >= -TOLERANCE;
  }
  if (depth < DEPTH && !straight &&
      sampler->out->stop_count < MOST_STOPS) {
    between(sampler, a, at_a, middle, rgb, depth + 1);
    between(sampler, middle, rgb, b, at_b, depth + 1);
    return;
  }
  if (!straight) {
    add_stop(sampler, middle, rgb);
  }
  add_stop(sampler, b, at_b);
}

/* The stops of the whole color line. */
static void sample(Sampler * sampler) {
  double at[3];
  double next[3];
  unsigned i;
  if (!color_at(sampler, 0, at)) {
    return;
  }
  add_stop(sampler, 0, at);
  for (i = 0; i < STEPS && !sampler->nothing; i++) {
    if (color_at(sampler, (double)(i + 1) / STEPS, next)) {
      between(sampler, (double)i / STEPS, at, (double)(i + 1) / STEPS, next, 0);
      memcpy(at, next, sizeof at);
    }
  }
}

/* A function-based shading's colors, one sample to the middle of each cell of
 * its domain, the first row at the domain's lowest y. */
static void sample_area(Sampler * sampler, GSHSCENE_Store * store) {
  const GIMG_Pixel_Format rgba = GIMG_PIXEL_RGBA8;
  const double * domain = sampler->out->domain;
  const uint32_t side = GPDFSCENE_SHADING_SAMPLES;
  GSHSCENE_Image_Params params;
  GIMG_Raster * raster = NULL;
  GSHSCENE_Result made;
  uint32_t x, y;

  if (gimg_raster_create(side, side, &rgba, GIMG_RASTER_OWNED, NULL, 0,
          &raster) != GIMG_OK) {
    sampler->result = GPDFSCENE_ERR_OOM;
    sampler->nothing = true;
    return;
  }
  for (y = 0; y < side && !sampler->nothing; y++) {
    uint8_t * row = (uint8_t *)gimg_raster_pixels(raster) +
        gimg_raster_stride_bytes(raster) * y;
    for (x = 0; x < side && !sampler->nothing; x++) {
      const double in[2] = {
          domain[0] + (x + 0.5) / side * (domain[1] - domain[0]),
          domain[2] + (y + 0.5) / side * (domain[3] - domain[2])};
      double rgb[3];
      size_t i;
      if (!color_of(sampler, in, rgb)) {
        break;
      }
      for (i = 0; i < 3; i++) {
        row[4 * x + i] = (uint8_t)(rgb[i] * 255 + 0.5);
      }
      row[4 * x + 3] = 255;
    }
  }
  if (!sampler->nothing) {
    memset(&params, 0, sizeof params);
    made = gshscene_store_intern_image_take(
        store, raster, &params, &sampler->out->image);
    if (made == GSHSCENE_OK) {
      return;
    }
    sampler->out->image = NULL;
    sampler->result = made == GSHSCENE_ERR_OOM ? GPDFSCENE_ERR_OOM
        : made == GSHSCENE_ERR_LIMIT ? GPDFSCENE_ERR_LIMIT
                                     : GPDFSCENE_OK;
    sampler->nothing = true;
  }
  gimg_raster_destroy(raster);
}

/* ---- Meshes, types 4 to 7 (8.7.4.5.5 to .8) ----------------------------- */

/* One vertex or control point as the data gives it: where, and its color as a
 * paint or as a place on the color line. */
typedef struct {
  double at[2];
} Point;
typedef struct {
  GSHSCENE_Paint color;
  double place;
} Shade;

typedef struct {
  const uint8_t * data;
  size_t length;
  size_t bit;
  unsigned flag_bits;
  unsigned coordinate_bits;
  unsigned component_bits;
  double decode[4 + 2 * GPDFSCENE_MOST_COMPONENTS];
  size_t components; /* 1 with a `Function`. */
  Sampler * sampler;
  bool line; /* Colors are places on the color line. */
  size_t room; /* Elements there is room for. */
} Mesh_Data;

/* The next `bits` bits, high first; false past the end. */
static bool take(Mesh_Data * mesh, unsigned bits, uint32_t * out) {
  uint32_t value = 0;
  unsigned i;
  if ((uint64_t)mesh->bit + bits > (uint64_t)mesh->length * 8) {
    return false;
  }
  for (i = 0; i < bits; i++, mesh->bit++) {
    value = value << 1 |
        (mesh->data[mesh->bit / 8] >> (7 - mesh->bit % 8) & 1u);
  }
  *out = value;
  return true;
}

/* A field of `bits` bits, taken through its pair of `/Decode`. */
static bool take_number(
    Mesh_Data * mesh, unsigned bits, size_t pair, double * out) {
  uint32_t raw = 0;
  const double * d = &mesh->decode[2 * pair];
  if (!take(mesh, bits, &raw)) {
    return false;
  }
  *out = d[0] + raw / (double)((UINT64_C(1) << bits) - 1) * (d[1] - d[0]);
  return true;
}

static bool take_point(Mesh_Data * mesh, Point * out) {
  return take_number(mesh, mesh->coordinate_bits, 0, &out->at[0]) &&
      take_number(mesh, mesh->coordinate_bits, 1, &out->at[1]);
}

static bool take_shade(Mesh_Data * mesh, Shade * out) {
  double values[GPDFSCENE_MOST_COMPONENTS] = {0};
  Sampler * sampler = mesh->sampler;
  size_t i;
  memset(out, 0, sizeof *out);
  for (i = 0; i < mesh->components; i++) {
    if (!take_number(mesh, mesh->component_bits, 2 + i, &values[i])) {
      return false;
    }
  }
  if (mesh->line) {
    const double span = sampler->high - sampler->low;
    const double place = (values[0] - sampler->low) / span;
    out->place = place > 0 ? (place < 1 ? place : 1) : 0;
    return true;
  }
  gpdfscene_Paint_Kind kind = GPDFSCENE_PAINT_UNKNOWN;
  gpdfscene_Color_Use use = {0, false};
  double rgb[3];
  gpdfscene_space_clamp(sampler->space, values);
  const GPDFSCENE_Result result = gpdfscene_colors_convert(sampler->colors,
      sampler->space, sampler->resources, values, sampler->intent, rgb, &kind,
      &use);
  if (result != GPDFSCENE_OK || kind != GPDFSCENE_PAINT_COLOR) {
    if (result == GPDFSCENE_ERR_OOM || result == GPDFSCENE_ERR_LIMIT) {
      sampler->result = result;
    }
    sampler->nothing = true;
    return false;
  }
  sampler->out->use.cmyk |= use.cmyk;
  sampler->out->use.profile_bad |= use.profile_bad;
  out->color.kind = GSHSCENE_PAINT_SOLID;
  for (i = 0; i < 3; i++) {
    out->color.rgba[i] = rgb[i] > 0 ? (rgb[i] < 1 ? rgb[i] : 1) : 0;
  }
  out->color.rgba[3] = 1;
  return true;
}

/* Add an element of `points` points and `corners` corners. */
static bool add_element(Mesh_Data * mesh, const Point * points, size_t count,
    const Shade * shades, size_t corners) {
  Sampler * sampler = mesh->sampler;
  gpdfscene_Shading * out = sampler->out;
  const GPDF_Allocator * a = sampler->allocator;
  size_t i;
  if (out->element_count >= MOST_ELEMENTS) {
    return false;
  }
  if (out->element_count == mesh->room) {
    const size_t room = mesh->room ? 2 * mesh->room : 16;
    double * grown = a->realloc_fn(
        a->ctx, out->points, room * count * 2 * sizeof *grown);
    void * second = NULL;
    if (grown) {
      out->points = grown;
      second = mesh->line
          ? a->realloc_fn(
                a->ctx, out->params, room * corners * sizeof *out->params)
          : a->realloc_fn(
                a->ctx, out->colors, room * corners * sizeof *out->colors);
    }
    if (!second) {
      sampler->result = GPDFSCENE_ERR_OOM;
      sampler->nothing = true;
      return false;
    }
    if (mesh->line) {
      out->params = second;
    }
    else {
      out->colors = second;
    }
    mesh->room = room;
  }
  for (i = 0; i < count; i++) {
    memcpy(&out->points[(out->element_count * count + i) * 2], points[i].at,
        sizeof points[i].at);
  }
  for (i = 0; i < corners; i++) {
    const size_t at = out->element_count * corners + i;
    if (mesh->line) {
      out->params[at] = shades[i].place;
    }
    else {
      out->colors[at] = shades[i].color;
    }
  }
  out->element_count++;
  return true;
}

/* A vertex of a type 4 or 5 mesh, which fills whole bytes. */
static bool take_vertex(Mesh_Data * mesh, Point * point, Shade * shade) {
  const bool got = take_point(mesh, point) && take_shade(mesh, shade);
  mesh->bit = (mesh->bit + 7) / 8 * 8;
  return got;
}

static void free_triangles(Mesh_Data * mesh) {
  Point points[3];
  Shade shades[3];
  bool have = false;
  for (;;) {
    uint32_t flag = 0;
    Point point;
    Shade shade;
    if (!take(mesh, mesh->flag_bits, &flag) ||
        !take_vertex(mesh, &point, &shade)) {
      return;
    }
    flag &= 3;
    if (flag == 0) {
      /* The two that follow finish the triangle, whatever their flags. */
      points[0] = point;
      shades[0] = shade;
      for (int i = 1; i < 3; i++) {
        if (!take(mesh, mesh->flag_bits, &flag) ||
            !take_vertex(mesh, &points[i], &shades[i])) {
          return;
        }
      }
    }
    else if (!have || flag == 3) {
      return;
    }
    else {
      if (flag == 1) {
        points[0] = points[1];
        shades[0] = shades[1];
      }
      points[1] = points[2];
      shades[1] = shades[2];
      points[2] = point;
      shades[2] = shade;
    }
    have = true;
    if (!add_element(mesh, points, 3, shades, 3)) {
      return;
    }
  }
}

static void lattice(Mesh_Data * mesh, size_t row) {
  const GPDF_Allocator * a = mesh->sampler->allocator;
  Point * points = a->malloc_fn(a->ctx, 2 * row * sizeof *points);
  Shade * shades = a->malloc_fn(a->ctx, 2 * row * sizeof *shades);
  size_t rows = 0;
  bool more = points && shades;
  if (!more) {
    mesh->sampler->result = GPDFSCENE_ERR_OOM;
    mesh->sampler->nothing = true;
  }
  while (more) {
    Point * const next = points + (rows % 2) * row;
    Shade * const next_shades = shades + (rows % 2) * row;
    const Point * const last = points + ((rows + 1) % 2) * row;
    const Shade * const last_shades = shades + ((rows + 1) % 2) * row;
    size_t i;
    for (i = 0; more && i < row; i++) {
      more = take_vertex(mesh, &next[i], &next_shades[i]);
    }
    for (i = 0; more && rows && i + 1 < row; i++) {
      const Point one[3] = {last[i], last[i + 1], next[i]};
      const Shade one_shades[3] = {
          last_shades[i], last_shades[i + 1], next_shades[i]};
      const Point two[3] = {last[i + 1], next[i + 1], next[i]};
      const Shade two_shades[3] = {
          last_shades[i + 1], next_shades[i + 1], next_shades[i]};
      more = add_element(mesh, one, 3, one_shades, 3) &&
          add_element(mesh, two, 3, two_shades, 3);
    }
    rows++;
  }
  a->free_fn(a->ctx, points);
  a->free_fn(a->ctx, shades);
}

/* Coons patches (`count` 12) and tensor ones (16). */
static void patches(Mesh_Data * mesh, size_t count) {
  Point points[16];
  Shade shades[4];
  bool have = false;
  for (;;) {
    Point shared[4];
    Shade shared_shades[2];
    uint32_t flag = 0;
    size_t i;
    if (!take(mesh, mesh->flag_bits, &flag)) {
      return;
    }
    flag &= 3;
    if (flag) {
      if (!have) {
        return;
      }
      /* The side of the last patch this one starts from (Table 85). */
      for (i = 0; i < 4; i++) {
        shared[i] = points[(3 * flag + i) % 12];
      }
      shared_shades[0] = shades[flag];
      shared_shades[1] = shades[(flag + 1) % 4];
      memcpy(points, shared, sizeof shared);
      memcpy(shades, shared_shades, sizeof shared_shades);
    }
    for (i = flag ? 4 : 0; i < count; i++) {
      if (!take_point(mesh, &points[i])) {
        return;
      }
    }
    for (i = flag ? 2 : 0; i < 4; i++) {
      if (!take_shade(mesh, &shades[i])) {
        return;
      }
    }
    mesh->bit = (mesh->bit + 7) / 8 * 8;
    have = true;
    if (!add_element(mesh, points, count, shades, 4)) {
      return;
    }
  }
}

/* One of the widths a field may have. */
static bool width_in(double value, const unsigned * widths, size_t count,
    unsigned * out) {
  size_t i;
  for (i = 0; i < count; i++) {
    if (value == widths[i]) {
      *out = widths[i];
      return true;
    }
  }
  return false;
}

static GPDFSCENE_Result number_entry(GPDF_Doc * doc,
    const GPDF_Object * dictionary, const char * key, double * out) {
  const GPDF_Object * value = NULL;
  const GPDFSCENE_Result result = entry(doc, dictionary, key, &value);
  *out = -1;
  (void)gpdf_object_number(value, out);
  return result;
}

/* The elements of a mesh shading's stream. */
static GPDFSCENE_Result read_mesh(GPDF_Doc * doc, const GPDF_Object * stream,
    const GPDF_Object * object, int type, Sampler * sampler) {
  static const unsigned coordinates[] = {1, 2, 4, 8, 12, 16, 24, 32};
  static const unsigned components[] = {1, 2, 4, 8, 12, 16};
  static const unsigned flags[] = {2, 4, 8};
  gpdfscene_Shading * out = sampler->out;
  const GPDF_Object * value = NULL;
  Mesh_Data mesh = {0};
  double coordinate = 0, component = 0, flag = 0, row = 0;
  GPDFSCENE_Result result;

  mesh.sampler = sampler;
  mesh.line = sampler->function != NULL;
  mesh.components =
      mesh.line ? 1 : gpdfscene_space_components(sampler->space);
  result = number_entry(doc, object, "BitsPerCoordinate", &coordinate);
  if (result == GPDFSCENE_OK) {
    result = number_entry(doc, object, "BitsPerComponent", &component);
  }
  if (result == GPDFSCENE_OK) {
    result = number_entry(doc, object, "BitsPerFlag", &flag);
  }
  if (result == GPDFSCENE_OK) {
    result = number_entry(doc, object, "VerticesPerRow", &row);
  }
  if (result == GPDFSCENE_OK) {
    result = entry(doc, object, "Decode", &value);
  }
  if (result != GPDFSCENE_OK ||
      !width_in(coordinate, coordinates, 8, &mesh.coordinate_bits) ||
      !width_in(component, components, 6, &mesh.component_bits) ||
      (type != 5 && !width_in(flag, flags, 3, &mesh.flag_bits)) ||
      (type == 5 && !(row >= 2 && row <= MOST_ELEMENTS)) ||
      !numbers(doc, value, 4 + 2 * mesh.components, mesh.decode, &result)) {
    return result;
  }
  GPDF_Decoded data = {0};
  const GPDF_Result decoded = gpdf_doc_stream_decode(doc, stream, &data);
  if (decoded == GPDF_ERR_OOM) {
    result = GPDFSCENE_ERR_OOM;
  }
  else if (decoded == GPDF_ERR_LIMIT) {
    result = GPDFSCENE_ERR_LIMIT;
  }
  else if (decoded == GPDF_OK) {
    mesh.data = data.data;
    mesh.length = data.length;
    out->mesh = type < 6 ? GSHSCENE_MESH_TRIANGLES
        : type == 6     ? GSHSCENE_MESH_COONS
                        : GSHSCENE_MESH_TENSOR;
    if (type == 4) {
      free_triangles(&mesh);
    }
    else if (type == 5) {
      lattice(&mesh, (size_t)row);
    }
    else {
      patches(&mesh, type == 6 ? 12 : 16);
    }
  }
  gpdf_decoded_clear(&data, sampler->allocator);
  return result;
}

static GPDFSCENE_Result read(GPDF_Doc * doc, const GPDF_Allocator * allocator,
    const GPDF_Object * object, gpdfscene_Colors * colors,
    const GPDF_Object * resources, int intent, GSHSCENE_Store * store,
    gpdfscene_Shading * out, bool * drawn) {
  const GPDF_Object * value = NULL;
  GPDFSCENE_Function * function = NULL;
  Sampler sampler = {allocator, NULL, colors, NULL, resources, intent, 0, 1,
      out, 0, false, GPDFSCENE_OK};
  double domain[2] = {0, 1};
  bool area;
  double type = 0;
  size_t i;
  /* A mesh is a stream, and its dictionary is the shading's. */
  const GPDF_Object * const stream = object;
  bool mesh;
  if (gpdf_object_type(object) == GPDF_OBJECT_STREAM) {
    object = gpdf_stream_dictionary(object);
  }
  GPDFSCENE_Result result = entry(doc, object, "ShadingType", &value);

  *drawn = false;
  (void)gpdf_object_number(value, &type);
  area = type == 1;
  mesh = (type == 4 || type == 5 || type == 6 || type == 7) &&
      gpdf_object_type(stream) == GPDF_OBJECT_STREAM;
  if (result != GPDFSCENE_OK ||
      (type != 2 && type != 3 && !(area && store) && !mesh)) {
    return result;
  }
  out->radial = type == 3;
  if (area) {
    const double unit[4] = {0, 1, 0, 1};
    const double identity[6] = {1, 0, 0, 1, 0, 0};
    memcpy(out->domain, unit, sizeof unit);
    memcpy(out->matrix, identity, sizeof identity);
    result = entry(doc, object, "Domain", &value);
    if (result == GPDFSCENE_OK) {
      (void)numbers(doc, value, 4, out->domain, &result);
      result = result == GPDFSCENE_OK ? entry(doc, object, "Matrix", &value)
                                      : result;
    }
    if (result == GPDFSCENE_OK) {
      (void)numbers(doc, value, 6, out->matrix, &result);
    }
    if (result != GPDFSCENE_OK || !(out->domain[0] < out->domain[1]) ||
        !(out->domain[2] < out->domain[3])) {
      return result;
    }
  }
  else if (!mesh) {
    result = entry(doc, object, "Coords", &value);
    if (result != GPDFSCENE_OK ||
        !numbers(doc, value, out->radial ? 6 : 4, out->coords, &result) ||
        (out->radial && (out->coords[2] < 0 || out->coords[5] < 0))) {
      return result;
    }
  }
  result = entry(doc, object, "ColorSpace", &value);
  if (result == GPDFSCENE_OK) {
    result =
        gpdfscene_colors_space(colors, value, resources, &sampler.space);
  }
  if (result != GPDFSCENE_OK || !sampler.space) {
    return result;
  }
  result = area || mesh ? result : entry(doc, object, "Domain", &value);
  if (result != GPDFSCENE_OK) {
    return result;
  }
  if (!area && !mesh && numbers(doc, value, 2, domain, &result)) {
    sampler.low = domain[0];
    sampler.high = domain[1];
  }
  if (result == GPDFSCENE_OK) {
    result = entry(doc, object, "Extend", &value);
  }
  for (i = 0; result == GPDFSCENE_OK && i < 2 &&
       gpdf_object_type(value) == GPDF_OBJECT_ARRAY &&
       gpdf_array_count(value) == 2;
       i++) {
    const GPDF_Object * side = NULL;
    if (gpdf_doc_get(doc, gpdf_array_get(value, i), &side) == GPDF_OK) {
      (void)gpdf_object_boolean(side, &out->extend[i]);
    }
  }
  if (result == GPDFSCENE_OK) {
    result = entry(doc, object, "BBox", &value);
  }
  if (result == GPDFSCENE_OK) {
    out->has_box = numbers(doc, value, 4, out->box, &result);
  }
  if (result == GPDFSCENE_OK) {
    result = entry(doc, object, "Background", &value);
  }
  if (result == GPDFSCENE_OK) {
    double stated[GPDFSCENE_MOST_COMPONENTS] = {0};
    const size_t count = gpdfscene_space_components(sampler.space);
    if (numbers(doc, value, count, stated, &result)) {
      gpdfscene_Paint_Kind kind = GPDFSCENE_PAINT_UNKNOWN;
      gpdfscene_Color_Use use = {0, false};
      gpdfscene_space_clamp(sampler.space, stated);
      result = gpdfscene_colors_convert(colors, sampler.space, resources,
          stated, intent, out->background, &kind, &use);
      out->has_background = kind == GPDFSCENE_PAINT_COLOR;
    }
  }
  if (result == GPDFSCENE_OK) {
    result = entry(doc, object, "Function", &value);
  }
  if (result == GPDFSCENE_OK && mesh && gpdf_object_type(value) ==
          GPDF_OBJECT_NULL) {
    /* A color at each corner. */
    result = read_mesh(doc, stream, object, (int)type, &sampler);
    *drawn = result == GPDFSCENE_OK && !sampler.nothing && out->element_count;
    return result == GPDFSCENE_OK ? sampler.result : result;
  }
  if (result == GPDFSCENE_OK) {
    result = gpdfscene_function_load(doc, value, allocator, &function);
    if (result == GPDFSCENE_ERR_CORRUPT ||
        result == GPDFSCENE_ERR_UNSUPPORTED) {
      return GPDFSCENE_OK;
    }
  }
  if (result != GPDFSCENE_OK) {
    return result;
  }
  if (gpdfscene_function_inputs(function) == (area ? 2u : 1u) &&
      gpdfscene_function_outputs(function) ==
          gpdfscene_space_components(sampler.space)) {
    sampler.function = function;
    if (area) {
      sample_area(&sampler, store);
    }
    else if (mesh) {
      /* The color line runs over the last pair of `/Decode`, and each corner
       * has a place on it. */
      double decode[6] = {0};
      result = entry(doc, object, "Decode", &value);
      if (result == GPDFSCENE_OK &&
          numbers(doc, value, 6, decode, &result) && decode[4] < decode[5]) {
        sampler.low = decode[4];
        sampler.high = decode[5];
        sample(&sampler);
        if (!sampler.nothing) {
          result = read_mesh(doc, stream, object, (int)type, &sampler);
        }
      }
      else {
        sampler.nothing = true;
      }
    }
    else {
      sample(&sampler);
    }
    *drawn = result == GPDFSCENE_OK && !sampler.nothing &&
        (!mesh || out->element_count);
  }
  gpdfscene_function_free(function);
  return result == GPDFSCENE_OK ? sampler.result : result;
}

GPDFSCENE_Result gpdfscene_shading_load(GPDF_Doc * doc,
    const GPDF_Allocator * allocator, const GPDF_Object * object,
    gpdfscene_Colors * colors, const GPDF_Object * resources, int intent,
    GSHSCENE_Store * store, gpdfscene_Shading ** out) {
  gpdfscene_Shading * shading =
      allocator->calloc_fn(allocator->ctx, 1, sizeof *shading);
  bool drawn = false;
  GPDFSCENE_Result result;

  *out = NULL;
  if (!shading) {
    return GPDFSCENE_ERR_OOM;
  }
  result = read(doc, allocator, object, colors, resources, intent, store,
      shading, &drawn);
  if (result == GPDFSCENE_OK && drawn) {
    *out = shading;
  }
  else {
    gpdfscene_shading_free(allocator, shading);
  }
  return result;
}

void gpdfscene_shading_free(
    const GPDF_Allocator * allocator, gpdfscene_Shading * shading) {
  if (shading) {
    gshscene_resource_release(shading->image);
    if (shading->stops) {
      allocator->free_fn(allocator->ctx, shading->stops);
    }
    if (shading->points) {
      allocator->free_fn(allocator->ctx, shading->points);
    }
    if (shading->colors) {
      allocator->free_fn(allocator->ctx, shading->colors);
    }
    if (shading->params) {
      allocator->free_fn(allocator->ctx, shading->params);
    }
    allocator->free_fn(allocator->ctx, shading);
  }
}
