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

#include "color.h"

#include <ghoti.io/color/color.h>
#include <ghoti.io/color/icc.h>
#include <ghoti.io/color/transform.h>
#include <ghoti.io/math/elementary.h>
#include <ghoti.io/pdf-scene/function.h>
#include <ghoti.io/pdf/filter.h>

#include <string.h>

/* How deep a space may be stated in terms of another. */
#define MOST_DEEP 8

/* The signatures of the data color spaces of a profile (ICC.1 7.2.6). */
#define ICC_GRAY 0x47524159u
#define ICC_RGB 0x52474220u
#define ICC_CMYK 0x434D594Bu
#define ICC_LAB 0x4C616220u

typedef enum {
  KIND_GRAY,
  KIND_RGB,
  KIND_CMYK,
  KIND_CALGRAY,
  KIND_CALRGB,
  KIND_LAB,
  KIND_PROFILE,
  KIND_INDEXED,
  KIND_TINT, /* Separation and DeviceN, through the alternate space. */
  KIND_ALL,  /* The Separation colorant of every ink. */
  KIND_NONE  /* Colorants that mark nothing. */
} Kind;

struct gpdfscene_Space {
  struct gpdfscene_Space * next; /* In the cache. */
  const GPDF_Object * object;    /* What it was read from. */
  Kind kind;
  size_t components;
  double range[2 * GPDFSCENE_MOST_COMPONENTS];
  /* CalGray, CalRGB, Lab */
  double white[3];
  double gamma[3];
  double matrix[9];
  /* A profile, and the transforms from it, one for each intent. */
  GCOL_ICC_Profile * profile;
  GCOL_Color_Info info; /* A matrix or gray profile's own description. */
  GCOL_Pixel_Model model;
  bool described;
  GCOL_Transform * transform[GCOL_INTENT_COUNT];
  /* Indexed: the base.  Tint: the alternate. */
  const struct gpdfscene_Space * base;
  uint8_t * lookup;
  size_t hival;
  GPDFSCENE_Function * tint;
  bool bad_profile; /* Stands in for a profile that could not be used. */
};

struct gpdfscene_Colors {
  GPDF_Doc * doc;
  const GPDF_Allocator * allocator;
  gpdfscene_Space * spaces;
  gpdfscene_Space * caller; /* The caller's CMYK profile. */
  gpdfscene_Space * intent; /* The output intent's. */
  bool intent_sought;
};

static const gpdfscene_Space DEVICE_GRAY = {
    .kind = KIND_GRAY, .components = 1, .range = {0, 1}};
static const gpdfscene_Space DEVICE_RGB = {
    .kind = KIND_RGB, .components = 3, .range = {0, 1, 0, 1, 0, 1}};
static const gpdfscene_Space DEVICE_CMYK = {
    .kind = KIND_CMYK, .components = 4, .range = {0, 1, 0, 1, 0, 1, 0, 1}};

const gpdfscene_Space * gpdfscene_device_space(size_t components) {
  return components == 1 ? &DEVICE_GRAY
      : components == 3  ? &DEVICE_RGB
                         : &DEVICE_CMYK;
}

size_t gpdfscene_space_components(const gpdfscene_Space * space) {
  return space->components;
}

void gpdfscene_space_clamp(const gpdfscene_Space * space, double * values) {
  size_t i;
  for (i = 0; i < space->components; i++) {
    double low = space->range[2 * i];
    double high = space->range[2 * i + 1];
    double v = values[i];
    values[i] = v > low ? (v < high ? v : high) : low;
  }
}

bool gpdfscene_space_indexed(const gpdfscene_Space * space) {
  return space->kind == KIND_INDEXED;
}

void gpdfscene_space_decode(const gpdfscene_Space * space, size_t component,
    unsigned bits, double * low, double * high) {
  if (space->kind == KIND_INDEXED) {
    *low = 0;
    *high = (double)((1u << bits) - 1u);
    return;
  }
  *low = space->range[2 * component];
  *high = space->range[2 * component + 1];
}

void gpdfscene_space_initial(const gpdfscene_Space * space, double * values) {
  size_t i;
  for (i = 0; i < space->components; i++) {
    values[i] = space->kind == KIND_TINT || space->kind == KIND_ALL ||
            space->kind == KIND_NONE
        ? 1
        : 0;
  }
  if (space->kind == KIND_CMYK) {
    values[3] = 1;
  }
  gpdfscene_space_clamp(space, values);
}

/* ---- Reading ------------------------------------------------------------ */

static void free_space(gpdfscene_Colors * colors, gpdfscene_Space * space) {
  const GPDF_Allocator * a = colors->allocator;
  int i;
  if (!space) {
    return;
  }
  for (i = 0; i < GCOL_INTENT_COUNT; i++) {
    gcol_transform_free(space->transform[i]);
  }
  gcol_icc_free(space->profile);
  gpdfscene_function_free(space->tint);
  if (space->lookup) {
    a->free_fn(a->ctx, space->lookup);
  }
  a->free_fn(a->ctx, space);
}

static gpdfscene_Space * new_space(gpdfscene_Colors * colors, Kind kind,
    size_t components) {
  gpdfscene_Space * space = colors->allocator->calloc_fn(
      colors->allocator->ctx, 1, sizeof *space);
  size_t i;
  if (space) {
    space->kind = kind;
    space->components = components;
    for (i = 0; i < components; i++) {
      space->range[2 * i + 1] = 1;
    }
  }
  return space;
}

GPDFSCENE_Result gpdfscene_colors_create(GPDF_Doc * doc,
    const GPDF_Allocator * allocator, const void * cmyk_profile,
    size_t cmyk_profile_size, gpdfscene_Colors ** out) {
  gpdfscene_Colors * colors =
      allocator->calloc_fn(allocator->ctx, 1, sizeof *colors);
  *out = NULL;
  if (!colors) {
    return GPDFSCENE_ERR_OOM;
  }
  colors->doc = doc;
  colors->allocator = allocator;
  if (cmyk_profile && cmyk_profile_size) {
    gpdfscene_Space * space = new_space(colors, KIND_PROFILE, 4);
    GCOL_Result result = space
        ? gcol_icc_parse(allocator, NULL, cmyk_profile, cmyk_profile_size,
              &space->profile)
        : GCOL_ERR_OOM;
    if (result != GCOL_OK ||
        gcol_icc_data_space(space->profile) != ICC_CMYK) {
      free_space(colors, space);
      allocator->free_fn(allocator->ctx, colors);
      return result == GCOL_ERR_OOM ? GPDFSCENE_ERR_OOM
                                    : GPDFSCENE_ERR_INVALID;
    }
    space->model = GCOL_PIXEL_CMYK;
    colors->caller = space;
  }
  *out = colors;
  return GPDFSCENE_OK;
}

void gpdfscene_colors_destroy(gpdfscene_Colors * colors) {
  if (!colors) {
    return;
  }
  while (colors->spaces) {
    gpdfscene_Space * space = colors->spaces;
    colors->spaces = space->next;
    free_space(colors, space);
  }
  free_space(colors, colors->caller);
  free_space(colors, colors->intent);
  colors->allocator->free_fn(colors->allocator->ctx, colors);
}

static bool is_name(const GPDF_Object * object, const char * expected) {
  const uint8_t * bytes = NULL;
  size_t length = 0;
  return gpdf_object_name(object, &bytes, &length) == GPDF_OK &&
      length == strlen(expected) && memcmp(bytes, expected, length) == 0;
}

/* Follow a value, giving NULL for one that cannot be read. */
static GPDFSCENE_Result follow(gpdfscene_Colors * colors,
    const GPDF_Object * value, const GPDF_Object ** out) {
  GPDF_Result read = gpdf_doc_get(colors->doc, value, out);
  if (read != GPDF_OK) {
    *out = NULL;
  }
  return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
}

static GPDFSCENE_Result entry(gpdfscene_Colors * colors,
    const GPDF_Object * dictionary, const char * key,
    const GPDF_Object ** out) {
  GPDF_Result read =
      gpdf_doc_dictionary_get(colors->doc, dictionary, key, out);
  if (read != GPDF_OK) {
    *out = NULL;
  }
  return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
}

/* Up to `count` numbers of the array under `key`; whether all were there. */
static GPDFSCENE_Result numbers(gpdfscene_Colors * colors,
    const GPDF_Object * dictionary, const char * key, double * out,
    size_t count, bool * had) {
  const GPDF_Object * array = NULL;
  GPDFSCENE_Result result = entry(colors, dictionary, key, &array);
  double read[2 * GPDFSCENE_MOST_COMPONENTS];
  size_t i;
  *had = false;
  if (result != GPDFSCENE_OK || gpdf_array_count(array) != count) {
    return result;
  }
  for (i = 0; i < count; i++) {
    const GPDF_Object * value = NULL;
    result = follow(colors, gpdf_array_get(array, i), &value);
    if (result != GPDFSCENE_OK ||
        gpdf_object_number(value, &read[i]) != GPDF_OK) {
      return result;
    }
  }
  memcpy(out, read, count * sizeof read[0]);
  *had = true;
  return GPDFSCENE_OK;
}

/* CalGray, CalRGB and Lab (8.6.5).  `*out` is left NULL for a white point
 * that states no color. */
static GPDFSCENE_Result calibrated(gpdfscene_Colors * colors, Kind kind,
    const GPDF_Object * dictionary, gpdfscene_Space ** out) {
  gpdfscene_Space * space;
  GPDFSCENE_Result result;
  double white[3] = {0, 0, 0};
  double gamma = 1;
  const GPDF_Object * value = NULL;
  bool had = false;
  int i;

  result = numbers(colors, dictionary, "WhitePoint", white, 3, &had);
  if (result != GPDFSCENE_OK || !had || !(white[0] > 0) || !(white[1] > 0) ||
      !(white[2] > 0)) {
    return result;
  }
  space = new_space(colors, kind, kind == KIND_CALGRAY ? 1 : 3);
  if (!space) {
    return GPDFSCENE_ERR_OOM;
  }
  *out = space;
  memcpy(space->white, white, sizeof white);
  for (i = 0; i < 3; i++) {
    space->gamma[i] = 1;
  }
  space->matrix[0] = space->matrix[4] = space->matrix[8] = 1;
  if (kind == KIND_LAB) {
    double range[4] = {-100, 100, -100, 100};
    result = numbers(colors, dictionary, "Range", range, 4, &had);
    space->range[1] = 100;
    memcpy(space->range + 2, range, sizeof range);
    return result;
  }
  if (kind == KIND_CALGRAY) {
    result = entry(colors, dictionary, "Gamma", &value);
    if (gpdf_object_number(value, &gamma) == GPDF_OK && gamma > 0) {
      space->gamma[0] = gamma;
    }
    return result;
  }
  result = numbers(colors, dictionary, "Gamma", space->gamma, 3, &had);
  if (result == GPDFSCENE_OK) {
    result = numbers(colors, dictionary, "Matrix", space->matrix, 9, &had);
  }
  for (i = 0; i < 3; i++) {
    space->gamma[i] = space->gamma[i] > 0 ? space->gamma[i] : 1;
  }
  return result;
}

/* A space over a profile's bytes.  `*out` is left NULL for one that cannot
 * be used with `components` components. */
GPDFSCENE_Result gpdfscene_colors_profile(gpdfscene_Colors * colors,
    const void * bytes, size_t length, size_t components,
    gpdfscene_Space ** out) {
  gpdfscene_Space * space;
  GCOL_Result parsed;
  uint32_t data_space;

  *out = NULL;
  space = new_space(colors, KIND_PROFILE, components);
  parsed = space ? gcol_icc_parse(colors->allocator, NULL, bytes, length,
                       &space->profile)
                 : GCOL_ERR_OOM;
  if (parsed != GCOL_OK) {
    free_space(colors, space);
    return parsed == GCOL_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
  }
  data_space = gcol_icc_data_space(space->profile);
  if (data_space == ICC_GRAY && components == 1) {
    space->model = GCOL_PIXEL_GRAY;
  }
  else if (data_space == ICC_RGB && components == 3) {
    space->model = GCOL_PIXEL_RGB;
  }
  else if (data_space == ICC_LAB && components == 3) {
    space->model = GCOL_PIXEL_LAB;
  }
  else if (data_space == ICC_CMYK && components == 4) {
    space->model = GCOL_PIXEL_CMYK;
  }
  else {
    free_space(colors, space);
    return GPDFSCENE_OK;
  }
  /* A matrix or gray profile is a description; the others are tables. */
  space->described =
      (space->model == GCOL_PIXEL_GRAY || space->model == GCOL_PIXEL_RGB) &&
      gcol_icc_to_color_info(space->profile, &space->info) == GCOL_OK;
  *out = space;
  return GPDFSCENE_OK;
}

static GPDFSCENE_Result profile_of(gpdfscene_Colors * colors,
    const GPDF_Object * stream, size_t components, gpdfscene_Space ** out) {
  GPDF_Decoded data;
  GPDF_Result read;
  GPDFSCENE_Result result;

  if (gpdf_object_type(stream) != GPDF_OBJECT_STREAM) {
    return GPDFSCENE_OK;
  }
  read = gpdf_doc_stream_decode(colors->doc, stream, &data);
  if (read != GPDF_OK) {
    return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
  }
  result = gpdfscene_colors_profile(
      colors, data.data, data.length, components, out);
  gpdf_decoded_clear(&data, gpdf_doc_allocator(colors->doc));
  return result;
}

GPDFSCENE_Result gpdfscene_colors_lab(gpdfscene_Colors * colors,
    const double * range, gpdfscene_Space ** out) {
  gpdfscene_Space * space = new_space(colors, KIND_LAB, 3);
  *out = space;
  if (!space) {
    return GPDFSCENE_ERR_OOM;
  }
  /* D50, the default illuminant of T.801 M.11.7.4. */
  space->white[0] = 0.9642;
  space->white[1] = 1.0;
  space->white[2] = 0.8249;
  space->gamma[0] = space->gamma[1] = space->gamma[2] = 1;
  space->matrix[0] = space->matrix[4] = space->matrix[8] = 1;
  memcpy(space->range, range, 6 * sizeof *range);
  return GPDFSCENE_OK;
}

void gpdfscene_colors_release(
    gpdfscene_Colors * colors, gpdfscene_Space * space) {
  free_space(colors, space);
}

static GPDFSCENE_Result read_space(gpdfscene_Colors * colors,
    const GPDF_Object * object, const GPDF_Object * resources, unsigned depth,
    const gpdfscene_Space ** out);

/* [/ICCBased stream], falling back on `/Alternate` and then on the device
 * space of as many components (8.6.5.5). */
static GPDFSCENE_Result icc_based(gpdfscene_Colors * colors,
    const GPDF_Object * stream, const GPDF_Object * resources, unsigned depth,
    gpdfscene_Space ** out) {
  const GPDF_Object * value = NULL;
  const gpdfscene_Space * other = NULL;
  double range[8];
  double n = 0;
  size_t components;
  bool had = false;
  GPDFSCENE_Result result = entry(colors, stream, "N", &value);

  if (result != GPDFSCENE_OK || gpdf_object_number(value, &n) != GPDF_OK ||
      (n != 1 && n != 3 && n != 4)) {
    return result;
  }
  components = (size_t)n;
  result = profile_of(colors, stream, components, out);
  if (result != GPDFSCENE_OK) {
    return result;
  }
  if (!*out) {
    result = entry(colors, stream, "Alternate", &value);
    if (result == GPDFSCENE_OK && value &&
        gpdf_object_type(value) != GPDF_OBJECT_NULL) {
      result = read_space(colors, value, resources, depth + 1, &other);
    }
    if (result != GPDFSCENE_OK) {
      return result;
    }
    if (!other || other->components != components) {
      other = gpdfscene_device_space(components);
    }
    /* One component indexing into it: the stand-in itself. */
    *out = new_space(colors, KIND_TINT, components);
    if (!*out) {
      return GPDFSCENE_ERR_OOM;
    }
    (*out)->base = other;
    (*out)->bad_profile = true;
  }
  result = numbers(colors, stream, "Range", range, 2 * components, &had);
  if (had) {
    memcpy((*out)->range, range, 2 * components * sizeof range[0]);
  }
  return result;
}

/* [/Indexed base hival lookup] (8.6.6.3). */
static GPDFSCENE_Result indexed(gpdfscene_Colors * colors,
    const GPDF_Object * array, const GPDF_Object * resources, unsigned depth,
    gpdfscene_Space ** out) {
  const gpdfscene_Space * base = NULL;
  const GPDF_Object * value = NULL;
  const uint8_t * bytes = NULL;
  GPDF_Decoded data = {0};
  GPDF_Result read;
  size_t length = 0;
  size_t need;
  double hival = 0;
  GPDFSCENE_Result result = read_space(
      colors, gpdf_array_get(array, 1), resources, depth + 1, &base);

  if (result != GPDFSCENE_OK || !base || base->kind == KIND_INDEXED) {
    return result;
  }
  result = follow(colors, gpdf_array_get(array, 2), &value);
  if (result != GPDFSCENE_OK ||
      gpdf_object_number(value, &hival) != GPDF_OK || !(hival >= 0) ||
      !(hival <= 255)) {
    return result;
  }
  result = follow(colors, gpdf_array_get(array, 3), &value);
  if (result != GPDFSCENE_OK) {
    return result;
  }
  if (gpdf_object_type(value) == GPDF_OBJECT_STREAM) {
    read = gpdf_doc_stream_decode(colors->doc, value, &data);
    if (read != GPDF_OK) {
      return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
    }
    bytes = data.data;
    length = data.length;
  }
  else if (gpdf_object_string(value, &bytes, &length) != GPDF_OK) {
    return GPDFSCENE_OK;
  }
  need = ((size_t)hival + 1) * base->components;
  *out = new_space(colors, KIND_INDEXED, 1);
  if (*out) {
    (*out)->base = base;
    (*out)->hival = (size_t)hival;
    (*out)->range[1] = (double)(size_t)hival;
    /* A short table's missing bytes are zeros. */
    (*out)->lookup =
        colors->allocator->calloc_fn(colors->allocator->ctx, need, 1);
    if ((*out)->lookup && length) {
      memcpy((*out)->lookup, bytes, length < need ? length : need);
    }
  }
  if (data.data) {
    gpdf_decoded_clear(&data, gpdf_doc_allocator(colors->doc));
  }
  return *out && (*out)->lookup ? GPDFSCENE_OK : GPDFSCENE_ERR_OOM;
}

/* [/Separation name alternate tint] and [/DeviceN names alternate tint ...]
 * (8.6.6.4 and 8.6.6.5). */
static GPDFSCENE_Result tinted(gpdfscene_Colors * colors,
    const GPDF_Object * array, const GPDF_Object * resources, unsigned depth,
    bool many, gpdfscene_Space ** out) {
  const GPDF_Object * names = NULL;
  const GPDF_Object * value = NULL;
  const gpdfscene_Space * alternate = NULL;
  size_t count = 1;
  size_t i;
  bool none = true;
  GPDFSCENE_Result result =
      follow(colors, gpdf_array_get(array, 1), &names);

  if (result != GPDFSCENE_OK) {
    return result;
  }
  if (many) {
    count = gpdf_array_count(names);
    if (!count || count > GPDFSCENE_MOST_COMPONENTS) {
      return GPDFSCENE_OK;
    }
    for (i = 0; i < count && none; i++) {
      result = follow(colors, gpdf_array_get(names, i), &value);
      if (result != GPDFSCENE_OK) {
        return result;
      }
      none = is_name(value, "None");
    }
  }
  else {
    none = is_name(names, "None");
    if (is_name(names, "All")) {
      *out = new_space(colors, KIND_ALL, 1);
      return *out ? GPDFSCENE_OK : GPDFSCENE_ERR_OOM;
    }
  }
  if (none) {
    *out = new_space(colors, KIND_NONE, count);
    return *out ? GPDFSCENE_OK : GPDFSCENE_ERR_OOM;
  }
  result = read_space(
      colors, gpdf_array_get(array, 2), resources, depth + 1, &alternate);
  if (result != GPDFSCENE_OK || !alternate ||
      alternate->kind == KIND_INDEXED) {
    return result;
  }
  *out = new_space(colors, KIND_TINT, count);
  if (!*out) {
    return GPDFSCENE_ERR_OOM;
  }
  (*out)->base = alternate;
  result = gpdfscene_function_load(colors->doc, gpdf_array_get(array, 3),
      colors->allocator, &(*out)->tint);
  if (result == GPDFSCENE_OK &&
      (gpdfscene_function_inputs((*out)->tint) != count ||
          gpdfscene_function_outputs((*out)->tint) < alternate->components)) {
    result = GPDFSCENE_ERR_CORRUPT;
  }
  if (result != GPDFSCENE_OK) {
    free_space(colors, *out);
    *out = NULL;
  }
  /* A function that cannot be used leaves a space that is not drawn. */
  return result == GPDFSCENE_ERR_OOM ? result : GPDFSCENE_OK;
}

/* The space of a name in the resources, or the name of a device space. */
static GPDFSCENE_Result read_space(gpdfscene_Colors * colors,
    const GPDF_Object * object, const GPDF_Object * resources, unsigned depth,
    const gpdfscene_Space ** out) {
  const GPDF_Object * value = NULL;
  const GPDF_Object * family = NULL;
  const GPDF_Object * second = NULL;
  gpdfscene_Space * space = NULL;
  gpdfscene_Space * cached;
  GPDFSCENE_Result result;

  *out = NULL;
  if (depth >= MOST_DEEP) {
    return GPDFSCENE_OK;
  }
  result = follow(colors, object, &value);
  if (result != GPDFSCENE_OK) {
    return result;
  }
  if (gpdf_object_type(value) == GPDF_OBJECT_NAME) {
    const GPDF_Object * named = NULL;
    const uint8_t * key = NULL;
    size_t length = 0;
    if (is_name(value, "DeviceGray")) {
      *out = &DEVICE_GRAY;
    }
    else if (is_name(value, "DeviceRGB")) {
      *out = &DEVICE_RGB;
    }
    else if (is_name(value, "DeviceCMYK")) {
      *out = &DEVICE_CMYK;
    }
    else if (!is_name(value, "Pattern") &&
        gpdf_object_name(value, &key, &length) == GPDF_OK) {
      result = entry(colors, resources, "ColorSpace", &named);
      if (result == GPDFSCENE_OK) {
        result = read_space(colors,
            gpdf_dictionary_find_bytes(named, (const char *)key, length),
            resources, depth + 1, out);
      }
    }
    return result;
  }
  if (gpdf_object_type(value) != GPDF_OBJECT_ARRAY) {
    return GPDFSCENE_OK;
  }
  for (cached = colors->spaces; cached; cached = cached->next) {
    if (cached->object == value) {
      *out = cached;
      return GPDFSCENE_OK;
    }
  }
  result = follow(colors, gpdf_array_get(value, 0), &family);
  if (result == GPDFSCENE_OK) {
    result = follow(colors, gpdf_array_get(value, 1), &second);
  }
  if (result != GPDFSCENE_OK) {
    return result;
  }
  if (is_name(family, "CalGray")) {
    result = calibrated(colors, KIND_CALGRAY, second, &space);
  }
  else if (is_name(family, "CalRGB")) {
    result = calibrated(colors, KIND_CALRGB, second, &space);
  }
  else if (is_name(family, "Lab")) {
    result = calibrated(colors, KIND_LAB, second, &space);
  }
  else if (is_name(family, "ICCBased")) {
    result = icc_based(colors, second, resources, depth, &space);
  }
  else if (is_name(family, "Indexed")) {
    result = indexed(colors, value, resources, depth, &space);
  }
  else if (is_name(family, "Separation")) {
    result = tinted(colors, value, resources, depth, false, &space);
  }
  else if (is_name(family, "DeviceN")) {
    result = tinted(colors, value, resources, depth, true, &space);
  }
  else if (gpdf_array_count(value) == 1) {
    /* A device space written as an array. */
    return read_space(colors, family, resources, depth + 1, out);
  }
  if (result != GPDFSCENE_OK) {
    free_space(colors, space);
    return result;
  }
  if (space) {
    space->object = value;
    space->next = colors->spaces;
    colors->spaces = space;
    *out = space;
  }
  return GPDFSCENE_OK;
}

GPDFSCENE_Result gpdfscene_colors_space(gpdfscene_Colors * colors,
    const GPDF_Object * object, const GPDF_Object * resources,
    const gpdfscene_Space ** out) {
  return read_space(colors, object, resources, 0, out);
}

/* ---- Converting --------------------------------------------------------- */

static void describe_srgb(GCOL_Color_Info * info) {
  gcol_color_info_default(info);
  (void)gcol_color_info_set_gamut(info, GCOL_PRIMARIES_SRGB);
  info->transfer = GCOL_TRANSFER_SRGB;
}

/* A source that is colorimetry states its white and nothing else. */
static void describe_white(GCOL_Color_Info * info, const double * white) {
  double sum = white[0] + white[1] + white[2];
  gcol_color_info_default(info);
  info->gamut.white.x = white[0] / sum;
  info->gamut.white.y = white[1] / sum;
  info->white_stated = true;
}

/* Carry `values`, of the model given, to sRGB by a transform made once. */
static GCOL_Result carry(gpdfscene_Colors * colors, gpdfscene_Space * space,
    GCOL_Pixel_Model model, const double * values, int intent, double * rgb) {
  GCOL_Sample_Layout from = {GCOL_SAMPLE_FLOAT64,
      model == GCOL_PIXEL_GRAY ? 1u : model == GCOL_PIXEL_CMYK ? 4u : 3u,
      model};
  GCOL_Sample_Layout to = {GCOL_SAMPLE_FLOAT64, 3, GCOL_PIXEL_RGB};
  GCOL_Transform ** transform = &space->transform[intent];
  GCOL_Result result = GCOL_OK;

  if (!*transform) {
    GCOL_Color_Info srgb;
    GCOL_Color_Info source;
    describe_srgb(&srgb);
    if (space->profile && !space->described) {
      result = gcol_transform_create_icc(colors->allocator, space->profile,
          &srgb, (GCOL_Rendering_Intent)intent, GCOL_TRANSFORM_CLIP,
          model == GCOL_PIXEL_CMYK ? GCOL_CMYK_POLARITY_REFLECTION
                                   : GCOL_CMYK_POLARITY_UNKNOWN,
          transform);
    }
    else {
      if (space->profile) {
        source = space->info;
      }
      else {
        describe_white(&source, space->white);
      }
      result = gcol_transform_create_model(colors->allocator, &source, model,
          &srgb, GCOL_PIXEL_RGB, (GCOL_Rendering_Intent)intent,
          GCOL_TRANSFORM_CLIP, transform);
    }
  }
  if (result == GCOL_OK) {
    result = gcol_transform_apply(*transform, &from, values, &to, rgb, 1);
  }
  return result;
}

static GPDFSCENE_Result carried(GCOL_Result result,
    gpdfscene_Paint_Kind * kind) {
  if (result == GCOL_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  *kind = result == GCOL_OK ? GPDFSCENE_PAINT_COLOR : GPDFSCENE_PAINT_UNKNOWN;
  return GPDFSCENE_OK;
}

/* The profile the document's output intent names for CMYK, if any. */
static GPDFSCENE_Result output_intent(gpdfscene_Colors * colors) {
  const GPDF_Object * root = NULL;
  const GPDF_Object * intents = NULL;
  GPDFSCENE_Result result;
  size_t i;

  if (colors->intent_sought) {
    return GPDFSCENE_OK;
  }
  result = entry(colors, gpdf_doc_trailer(colors->doc), "Root", &root);
  if (result == GPDFSCENE_OK) {
    result = entry(colors, root, "OutputIntents", &intents);
  }
  for (i = 0; result == GPDFSCENE_OK && !colors->intent &&
       i < gpdf_array_count(intents) && i < 8;
       i++) {
    const GPDF_Object * intent = NULL;
    const GPDF_Object * stream = NULL;
    result = follow(colors, gpdf_array_get(intents, i), &intent);
    if (result == GPDFSCENE_OK) {
      result = entry(colors, intent, "DestOutputProfile", &stream);
    }
    if (result == GPDFSCENE_OK) {
      result = profile_of(colors, stream, 4, &colors->intent);
    }
  }
  colors->intent_sought = result == GPDFSCENE_OK;
  return result;
}

static GPDFSCENE_Result convert(gpdfscene_Colors * colors,
    const gpdfscene_Space * space, const GPDF_Object * resources,
    const double * values, int intent, double * rgb,
    gpdfscene_Paint_Kind * kind, gpdfscene_Color_Use * use, unsigned depth);

/* A device color: through the content's default space, the output intent or
 * the caller's profile, and for CMYK with none of these the arithmetic of
 * 10.3.5. */
static GPDFSCENE_Result device(gpdfscene_Colors * colors,
    const gpdfscene_Space * space, const GPDF_Object * resources,
    const double * values, int intent, double * rgb,
    gpdfscene_Paint_Kind * kind, gpdfscene_Color_Use * use, unsigned depth) {
  const char * name = space->kind == KIND_GRAY ? "DefaultGray"
      : space->kind == KIND_RGB                ? "DefaultRGB"
                                               : "DefaultCMYK";
  const GPDF_Object * defaults = NULL;
  const gpdfscene_Space * remapped = NULL;
  gpdfscene_Space * profile = NULL;
  size_t i;
  GPDFSCENE_Result result = entry(colors, resources, "ColorSpace", &defaults);

  if (result == GPDFSCENE_OK && depth < MOST_DEEP) {
    result = read_space(colors, gpdf_dictionary_find(defaults, name),
        resources, depth + 1, &remapped);
  }
  if (result != GPDFSCENE_OK) {
    return result;
  }
  if (remapped && remapped != space && remapped->kind > KIND_CMYK &&
      remapped->kind != KIND_INDEXED &&
      remapped->components == space->components) {
    if (space->kind == KIND_CMYK) {
      use->cmyk |= GPDFSCENE_CMYK_DEFAULT_SPACE;
    }
    return convert(colors, remapped, resources, values, intent, rgb, kind,
        use, depth + 1);
  }
  *kind = GPDFSCENE_PAINT_COLOR;
  if (space->kind == KIND_GRAY) {
    rgb[0] = rgb[1] = rgb[2] = values[0];
    return GPDFSCENE_OK;
  }
  if (space->kind == KIND_RGB) {
    memcpy(rgb, values, 3 * sizeof rgb[0]);
    return GPDFSCENE_OK;
  }
  result = output_intent(colors);
  if (result != GPDFSCENE_OK) {
    return result;
  }
  profile = colors->intent ? colors->intent : colors->caller;
  if (profile) {
    GCOL_Result made =
        carry(colors, profile, GCOL_PIXEL_CMYK, values, intent, rgb);
    if (made == GCOL_OK) {
      use->cmyk |= colors->intent ? GPDFSCENE_CMYK_OUTPUT_INTENT
                                  : GPDFSCENE_CMYK_CALLER_PROFILE;
      return GPDFSCENE_OK;
    }
    if (made == GCOL_ERR_OOM) {
      return GPDFSCENE_ERR_OOM;
    }
    use->profile_bad = true;
  }
  for (i = 0; i < 3; i++) {
    double sum = values[i] + values[3];
    rgb[i] = sum < 1 ? 1 - sum : 0;
  }
  use->cmyk |= GPDFSCENE_CMYK_FORMULA;
  return GPDFSCENE_OK;
}

static GPDFSCENE_Result convert(gpdfscene_Colors * colors,
    const gpdfscene_Space * space, const GPDF_Object * resources,
    const double * values, int intent, double * rgb,
    gpdfscene_Paint_Kind * kind, gpdfscene_Color_Use * use, unsigned depth) {
  /* The transforms are the space's, made when first asked for. */
  gpdfscene_Space * own = (gpdfscene_Space *)space;
  double v[GPDFSCENE_MOST_COMPONENTS];
  double inner[GPDFSCENE_MOST_COMPONENTS];
  size_t i;

  *kind = GPDFSCENE_PAINT_UNKNOWN;
  memcpy(v, values, space->components * sizeof v[0]);
  gpdfscene_space_clamp(space, v);
  switch (space->kind) {
  case KIND_GRAY:
  case KIND_RGB:
  case KIND_CMYK:
    return device(
        colors, space, resources, v, intent, rgb, kind, use, depth);
  case KIND_CALGRAY: {
    double a = gmath_pow(v[0], space->gamma[0]);
    double xyz[3] = {
        space->white[0] * a, space->white[1] * a, space->white[2] * a};
    return carried(
        carry(colors, own, GCOL_PIXEL_XYZ, xyz, intent, rgb), kind);
  }
  case KIND_CALRGB: {
    double xyz[3] = {0, 0, 0};
    for (i = 0; i < 3; i++) {
      double a = gmath_pow(v[i], space->gamma[i]);
      xyz[0] += space->matrix[3 * i] * a;
      xyz[1] += space->matrix[3 * i + 1] * a;
      xyz[2] += space->matrix[3 * i + 2] * a;
    }
    return carried(
        carry(colors, own, GCOL_PIXEL_XYZ, xyz, intent, rgb), kind);
  }
  case KIND_LAB:
    return carried(carry(colors, own, GCOL_PIXEL_LAB, v, intent, rgb), kind);
  case KIND_PROFILE: {
    GCOL_Result made = carry(colors, own, space->model, v, intent, rgb);
    if (made != GCOL_OK && made != GCOL_ERR_OOM) {
      /* A profile with no table for the intent: the device space. */
      use->profile_bad = true;
      return device(colors, gpdfscene_device_space(space->components),
          resources, v, intent, rgb, kind, use, depth + 1);
    }
    return carried(made, kind);
  }
  case KIND_INDEXED: {
    const gpdfscene_Space * base = space->base;
    size_t index = (size_t)(v[0] + 0.5);
    index = index < space->hival ? index : space->hival;
    for (i = 0; i < base->components; i++) {
      double low = base->range[2 * i];
      double high = base->range[2 * i + 1];
      inner[i] = low +
          (double)space->lookup[index * base->components + i] / 255.0 *
              (high - low);
    }
    return convert(colors, base, resources, inner, intent, rgb, kind, use,
        depth + 1);
  }
  case KIND_TINT: {
    double out[GPDFSCENE_FUNCTION_VALUES];
    if (space->bad_profile) {
      use->profile_bad = true;
      return convert(colors, space->base, resources, v, intent, rgb, kind,
          use, depth + 1);
    }
    if (gpdfscene_function_evaluate(space->tint, v, out) != GPDFSCENE_OK) {
      return GPDFSCENE_OK;
    }
    return convert(colors, space->base, resources, out, intent, rgb, kind,
        use, depth + 1);
  }
  case KIND_ALL:
    /* Every ink at once: on a screen, so much less than white. */
    rgb[0] = rgb[1] = rgb[2] = 1 - v[0];
    *kind = GPDFSCENE_PAINT_COLOR;
    return GPDFSCENE_OK;
  case KIND_NONE:
    *kind = GPDFSCENE_PAINT_NOTHING;
    return GPDFSCENE_OK;
  }
  return GPDFSCENE_OK;
}

GPDFSCENE_Result gpdfscene_colors_convert(gpdfscene_Colors * colors,
    const gpdfscene_Space * space, const GPDF_Object * resources,
    const double * values, int intent, double * rgb,
    gpdfscene_Paint_Kind * kind, gpdfscene_Color_Use * use) {
  return convert(
      colors, space, resources, values, intent, rgb, kind, use, 0);
}
