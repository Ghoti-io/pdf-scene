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

/**
 * @file
 * Shadings (ISO 32000-1 8.7.4): axial and radial ones as gradients, a
 * function-based one as an image of its function's values.
 */

#ifndef GHOTI_IO_GPDFSCENE_SHADING_INTERNAL_H
#define GHOTI_IO_GPDFSCENE_SHADING_INTERNAL_H

#include "../color/color.h"

#include <ghoti.io/pdf-scene/macros.h>

#include <ghoti.io/shape-scene/mesh.h>
#include <ghoti.io/shape-scene/resource.h>

/** A shading read, its colors converted. */
typedef struct gpdfscene_Shading {
  bool radial;
  double coords[6]; ///< `x0 y0 x1 y1`, or `x0 y0 r0 x1 y1 r1`.
  /** A function-based shading's samples, NULL for the other kinds; then its
   * `/Domain` and the `/Matrix` that takes that to the shading's space. */
  const GSHSCENE_Resource * image;
  double domain[4];
  double matrix[6];
  bool extend[2];   ///< Whether each end's color continues.
  GSHSCENE_Gradient_Stop * stops; ///< None for one that marks nothing.
  size_t stop_count;
  bool has_box;
  double box[4];
  bool has_background;
  double background[3];
  gpdfscene_Color_Use use;
  /** A mesh's elements (types 4 to 7), 0 for the other kinds: their points,
   * two numbers each, and at each corner a color, or where `stops` is the
   * color line, a place on it from 0 to 1. */
  uint32_t mesh; ///< A ::GSHSCENE_Mesh_Kind.
  size_t element_count;
  double * points;
  GSHSCENE_Paint * colors;
  double * params;
} gpdfscene_Shading;

/** The samples of a function-based shading, along each side. */
#define GPDFSCENE_SHADING_SAMPLES 256

/** Read the shading `object`.  `*out` is NULL for one that is not drawn: a
 * type other than 1 to 7, or one that cannot be read.  A type 1 is sampled
 * into `store`, and is not drawn where `store` is NULL. */
GPDFSCENE_Result gpdfscene_shading_load(GPDF_Doc * doc,
    const GPDF_Allocator * allocator, const GPDF_Object * object,
    gpdfscene_Colors * colors, const GPDF_Object * resources, int intent,
    GSHSCENE_Store * store, gpdfscene_Shading ** out);

void gpdfscene_shading_free(
    const GPDF_Allocator * allocator, gpdfscene_Shading * shading);

#endif // GHOTI_IO_GPDFSCENE_SHADING_INTERNAL_H
