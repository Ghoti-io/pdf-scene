/*
 * SPDX-License-Identifier: LGPL-3.0-only
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io's pdf-scene library.
 *
 * Ghoti.io pdf-scene is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io pdf-scene is distributed WITHOUT ANY WARRANTY; without even the
 * implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See
 * the GNU Lesser General Public License for more details.
 */

#ifndef GHOTI_IO_GPDFSCENE_ORIGINALS_INTERNAL_H
#define GHOTI_IO_GPDFSCENE_ORIGINALS_INTERNAL_H

#include <ghoti.io/pdf-scene/macros.h>
#include <ghoti.io/pdf-scene/originals.h>
#include <ghoti.io/shape-scene/image.h>

#include <stdint.h>

/** One image's JPEG. */
typedef struct {
  const GSHSCENE_Resource * image;
  uint8_t * data;
  size_t length;
  uint32_t components; /**< 1 or 3. */
  int transform;       /**< The stated `ColorTransform`, or -1 for none. */
} gpdfscene_Original;

/** Keep `data` for `image`, if it is a whole JPEG of 8 bits with `components`
 * channels and the image's size.  The first kept for an image stands. */
GPDFSCENE_Result gpdfscene_originals_add(GPDFSCENE_Originals * originals,
    const GSHSCENE_Resource * image, const uint8_t * data, size_t length,
    uint32_t components, int transform);

/** What is kept for `image`, or NULL. */
const gpdfscene_Original * gpdfscene_originals_find(
    const GPDFSCENE_Originals * originals, const GSHSCENE_Resource * image);

#endif
