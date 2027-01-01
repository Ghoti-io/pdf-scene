/**
 * @file
 *
 * Image XObjects and inline images (ISO 32000-1 8.9) as images of a display
 * list's store.
 *
 * SPDX-License-Identifier: LGPL-3.0-only
 * Copyright (C) 2026 Corey Pennycuff
 */

#ifndef GHOTI_IO_GPDFSCENE_IMAGE_INTERNAL_H
#define GHOTI_IO_GPDFSCENE_IMAGE_INTERNAL_H

#include "../color/color.h"
#include "originals.h"
#include <ghoti.io/pdf-scene/macros.h>
#include <ghoti.io/pdf/doc.h>
#include <ghoti.io/pdf/object.h>
#include <ghoti.io/shape-scene/resource.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** The most pixels an image is read with, unless the caller says. */
#define GPDFSCENE_MOST_PIXELS ((uint64_t)1 << 26)

typedef struct gpdfscene_ImageContext {
  GPDF_Doc * doc;
  GSHSCENE_Store * store;
  gpdfscene_Colors * colors;
  const GPDF_Allocator * allocator;
  const GPDF_Object * resources; /* Of the content drawing it. */
  int intent;                    /* A GCOL_Rendering_Intent. */
  uint64_t most_pixels;
  GPDFSCENE_Originals * originals; /* Or NULL. */
} gpdfscene_ImageContext;

typedef struct gpdfscene_Image {
  /** The image, referenced; NULL for one that is not drawn. */
  const GSHSCENE_Resource * image;
  uint32_t width;
  uint32_t height;
  bool stencil;     /**< Alpha only: painted with the fill color. */
  bool interpolate; /**< Smoothed where it is enlarged. */
  bool soft;        /**< It states its own soft mask. */
  bool damaged;     /**< Something of it was wrong or missing. */
  unsigned cmyk;    /**< Bits of GPDFSCENE_CMYK_*. */
  bool profile_bad;
} gpdfscene_Image;

/**
 * Read an image.  An XObject gives `object`, its stream; an inline image
 * gives its `dictionary` and its bytes, and no object.
 */
GPDFSCENE_Result gpdfscene_image_load(const gpdfscene_ImageContext * context,
    const GPDF_Object * object, const GPDF_Object * dictionary,
    const uint8_t * bytes, size_t length, gpdfscene_Image * out);

#endif // GHOTI_IO_GPDFSCENE_IMAGE_INTERNAL_H
