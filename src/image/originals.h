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

#include <stdbool.h>
#include <stdint.h>

/** The color space an image's own data is in. */
typedef enum {
  GPDFSCENE_ORIGINAL_GRAY, /**< DeviceGray. */
  GPDFSCENE_ORIGINAL_RGB,  /**< DeviceRGB. */
  GPDFSCENE_ORIGINAL_CMYK, /**< DeviceCMYK. */
  GPDFSCENE_ORIGINAL_ICC,  /**< ICCBased, by `profile`. */
  GPDFSCENE_ORIGINAL_CAL_GRAY,
  GPDFSCENE_ORIGINAL_CAL_RGB,
  GPDFSCENE_ORIGINAL_STATED_BY_DATA /**< JPEG 2000 with no `ColorSpace`. */
} gpdfscene_Original_Space;

/** One image's compressed data, and what its dictionary needs. */
typedef struct {
  const GSHSCENE_Resource * image;
  uint8_t * data;
  size_t length;
  bool jpx;            /**< `JPXDecode`; else `DCTDecode`. */
  uint32_t components; /**< 1, 3 or 4; 0 where the data states them. */
  int transform;       /**< The stated `ColorTransform`, or -1 for none. */
  gpdfscene_Original_Space space;
  uint32_t intent;     /**< A GCOL_Rendering_Intent. */
  bool decoded;        /**< `decode` is not the default, and is written. */
  double decode[8];
  /** `ICCBased`: the profile, shared by the images that name the same. */
  const uint8_t * profile;
  size_t profile_length;
  /** `CalGray` and `CalRGB`: white point, black point, gamma, matrix. */
  double white[3];
  double black[3];
  double gamma[3];
  double matrix[9];
} gpdfscene_Original;

/** Keep a copy of `data` and `profile` for `image`, as `described` says; of a
 * JPEG only if it is a whole one of 8 bits with that many channels and the
 * image's size.  The first kept for an image stands. */
GPDFSCENE_Result gpdfscene_originals_add(GPDFSCENE_Originals * originals,
    const GSHSCENE_Resource * image, const gpdfscene_Original * described,
    const uint8_t * data, size_t length, const uint8_t * profile,
    size_t profile_length);

/** What is kept for `image`, or NULL. */
const gpdfscene_Original * gpdfscene_originals_find(
    const GPDFSCENE_Originals * originals, const GSHSCENE_Resource * image);

#endif
