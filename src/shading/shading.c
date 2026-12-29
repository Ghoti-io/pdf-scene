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
  GPDFSCENE_Result result = entry(doc, object, "ShadingType", &value);

  *drawn = false;
  (void)gpdf_object_number(value, &type);
  area = type == 1;
  if (result != GPDFSCENE_OK || (type != 2 && type != 3 && !(area && store))) {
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
  else {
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
  result = area ? result : entry(doc, object, "Domain", &value);
  if (result != GPDFSCENE_OK) {
    return result;
  }
  if (!area && numbers(doc, value, 2, domain, &result)) {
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
    else {
      sample(&sampler);
    }
    *drawn = !sampler.nothing;
  }
  gpdfscene_function_free(function);
  return sampler.result;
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
    allocator->free_fn(allocator->ctx, shading);
  }
}
