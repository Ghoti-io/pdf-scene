/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io PDF Scene.
 *
 * Ghoti.io PDF Scene is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io PDF Scene is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 *
 * Content stream text: numbers, matrices and paths.
 */

#include "internal.h"

#include <ghoti.io/shape-geometry/arc.h>
#include <ghoti.io/shape-geometry/stroke_curves.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static void append(Gpdfw_Buffer * buffer, const char * text, size_t length) {
  if (buffer->failed != GSHSCENE_OK) {
    return;
  }
  if (length > buffer->limit - buffer->length) {
    buffer->failed = GSHSCENE_ERR_LIMIT;
    return;
  }
  if (length > buffer->capacity - buffer->length) {
    size_t capacity = buffer->capacity ? buffer->capacity : 512;
    while (capacity - buffer->length < length) {
      capacity *= 2;
    }
    char * grown = buffer->allocator->realloc_fn(
        buffer->allocator->ctx, buffer->data, capacity);
    if (!grown) {
      buffer->failed = GSHSCENE_ERR_OOM;
      return;
    }
    buffer->data = grown;
    buffer->capacity = capacity;
  }
  memcpy(buffer->data + buffer->length, text, length);
  buffer->length += length;
}

void gpdfw_text(Gpdfw_Buffer * buffer, const char * text) {
  append(buffer, text, strlen(text));
}

/* Written with integers, so that the locale and the C library's rounding have
 * no say. */
void gpdfw_number(Gpdfw_Buffer * buffer, double value, int decimals) {
  uint64_t scale = 1;
  for (int i = 0; i < decimals; i++) {
    scale *= 10;
  }
  double magnitude = value < 0 ? -value : value;
  double scaled = magnitude * (double)scale;
  if (!(scaled < 9.0e18)) {
    if (buffer->failed == GSHSCENE_OK) {
      buffer->failed = GSHSCENE_ERR_LIMIT;
    }
    return;
  }
  uint64_t n = (uint64_t)(scaled + 0.5);
  uint64_t whole = n / scale;
  uint64_t fraction = n % scale;
  char text[48];
  int length = snprintf(text, sizeof text, "%s%llu",
      value < 0 && n != 0 ? "-" : "", (unsigned long long)whole);
  if (fraction != 0) {
    char digits[10];
    for (int i = decimals - 1; i >= 0; i--) {
      digits[i] = (char)('0' + fraction % 10);
      fraction /= 10;
    }
    int end = decimals;
    while (digits[end - 1] == '0') {
      end--;
    }
    text[length++] = '.';
    memcpy(text + length, digits, (size_t)end);
    length += end;
  }
  text[length++] = ' ';
  append(buffer, text, (size_t)length);
}

void gpdfw_free(Gpdfw_Buffer * buffer) {
  if (buffer->data) {
    buffer->allocator->free_fn(buffer->allocator->ctx, buffer->data);
  }
  memset(buffer, 0, sizeof *buffer);
}

void gpdfw_matrix(Gpdfw_Buffer * buffer, const GSHGEOM_Map * map) {
  gpdfw_number(buffer, map->m[0][0], 9);
  gpdfw_number(buffer, map->m[1][0], 9);
  gpdfw_number(buffer, map->m[0][1], 9);
  gpdfw_number(buffer, map->m[1][1], 9);
  gpdfw_number(buffer, map->t[0], 6);
  gpdfw_number(buffer, map->t[1], 6);
  gpdfw_text(buffer, "cm\n");
}

static GSHSCENE_Result geometry(GSHGEOM_Result result) {
  switch (result) {
  case GSHGEOM_OK:
    return GSHSCENE_OK;
  case GSHGEOM_ERR_OOM:
    return GSHSCENE_ERR_OOM;
  default:
    return GSHSCENE_ERR_LIMIT;
  }
}

GSHSCENE_Result gpdfw_lower(const GPDF_Allocator * allocator,
    const GSHGEOM_Path * path, double tolerance, GSHGEOM_Path ** out) {
  GSHGEOM_Path * without_arcs = NULL;
  GSHSCENE_Result result = geometry(
      gshgeom_path_lower_arcs(path, allocator, NULL, &without_arcs));
  if (result == GSHSCENE_OK) {
    result = geometry(gshgeom_stroke_curves_lower_cubic(
        without_arcs, tolerance, allocator, NULL, out));
  }
  gshgeom_path_destroy(without_arcs);
  return result;
}

static void point(
    Gpdfw_Buffer * buffer, const GSHGEOM_Point * p, const GSHGEOM_Map * map) {
  GSHGEOM_Point q = *p;
  if (map && gshgeom_map_apply_point(map, *p, &q) != GSHGEOM_OK) {
    if (buffer->failed == GSHSCENE_OK) {
      buffer->failed = GSHSCENE_ERR_LIMIT;
    }
    return;
  }
  gpdfw_number(buffer, q.x, 6);
  gpdfw_number(buffer, q.y, 6);
}

void gpdfw_path(
    Gpdfw_Buffer * buffer, const GSHGEOM_Path * path, const GSHGEOM_Map * map) {
  size_t count = gshgeom_path_element_count(path);
  for (size_t i = 0; i < count && buffer->failed == GSHSCENE_OK; i++) {
    GSHGEOM_Element element;
    if (gshgeom_path_element(path, i, &element) != GSHGEOM_OK) {
      buffer->failed = GSHSCENE_ERR_INTERNAL;
      return;
    }
    switch (element.verb) {
    case GSHGEOM_VERB_MOVE:
      point(buffer, &element.curve.p[0], map);
      gpdfw_text(buffer, "m\n");
      break;
    case GSHGEOM_VERB_LINE:
      point(buffer, &element.curve.p[1], map);
      gpdfw_text(buffer, "l\n");
      break;
    case GSHGEOM_VERB_CUBIC:
      point(buffer, &element.curve.p[1], map);
      point(buffer, &element.curve.p[2], map);
      point(buffer, &element.curve.p[3], map);
      gpdfw_text(buffer, "c\n");
      break;
    case GSHGEOM_VERB_CLOSE:
      gpdfw_text(buffer, "h\n");
      break;
    default:
      buffer->failed = GSHSCENE_ERR_INTERNAL;
      break;
    }
  }
}
