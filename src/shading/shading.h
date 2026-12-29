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
 * Axial and radial shadings (ISO 32000-1 8.7.4) as gradients.
 */

#ifndef GHOTI_IO_GPDFSCENE_SHADING_INTERNAL_H
#define GHOTI_IO_GPDFSCENE_SHADING_INTERNAL_H

#include "../color/color.h"

#include <ghoti.io/pdf-scene/macros.h>

#include <ghoti.io/shape-scene/resource.h>

/** A shading read, its colors converted. */
typedef struct gpdfscene_Shading {
  bool radial;
  double coords[6]; ///< `x0 y0 x1 y1`, or `x0 y0 r0 x1 y1 r1`.
  GSHSCENE_Gradient_Stop * stops; ///< None for one that marks nothing.
  size_t stop_count;
  bool has_box;
  double box[4];
  bool has_background;
  double background[3];
  /** Painted, but not as stated everywhere: a radial one whose circles cross
   * and do not extend both ways. */
  bool inexact;
  gpdfscene_Color_Use use;
} gpdfscene_Shading;

/** Read the shading `object`.  `*out` is NULL for one that is not drawn: a
 * type other than 2 and 3, or one that cannot be read. */
GPDFSCENE_Result gpdfscene_shading_load(GPDF_Doc * doc,
    const GPDF_Allocator * allocator, const GPDF_Object * object,
    gpdfscene_Colors * colors, const GPDF_Object * resources, int intent,
    gpdfscene_Shading ** out);

void gpdfscene_shading_free(
    const GPDF_Allocator * allocator, gpdfscene_Shading * shading);

#endif // GHOTI_IO_GPDFSCENE_SHADING_INTERNAL_H
