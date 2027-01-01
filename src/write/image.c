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
 * An image of a display list as an image XObject: the samples of a window of
 * it, its alpha as a soft mask, and an alpha-only image of two values as a
 * stencil.
 */

#include "../image/originals.h"
#include "internal.h"
#include <ghoti.io/shape-scene/image.h>
#include <string.h>

/* What the samples of one image are read from. */
typedef struct {
  const GSHSCENE_Resource * image;
  GSHSCENE_Image_Info info;
  uint32_t channels; /* Of a pixel, alpha among them. */
  uint32_t most;     /* The largest UNORM value; 65535 for a float. */
} Source;

/* The value of channel `c` of the pixel `(x, y)`, from 0 to 1. */
static double sample(
    const Source * source, const void * row, uint32_t x, uint32_t c) {
  const size_t at = (size_t)x * source->channels + c;
  if (source->info.sample_type == GSHSCENE_IMAGE_FLOAT) {
    float value;
    memcpy(&value, (const unsigned char *)row + at * sizeof value,
        sizeof value);
    return value < 0 ? 0 : value > 1 ? 1 : (double)value;
  }
  if (source->info.bits == 8) {
    return ((const unsigned char *)row)[at] / (double)source->most;
  }
  uint16_t value;
  memcpy(&value, (const unsigned char *)row + at * sizeof value, sizeof value);
  return value / (double)source->most;
}

/* Samples of `bits` bits, packed from the high bit, each row from a byte. */
typedef struct {
  unsigned char * at;
  uint32_t bits;
  uint32_t held;  /* The bits waiting. */
  uint32_t count; /* How many. */
} Packer;

static void pack(Packer * packer, double value, uint32_t most) {
  uint32_t whole = (uint32_t)(value * most + 0.5);
  packer->held = (packer->held << packer->bits) | whole;
  packer->count += packer->bits;
  while (packer->count >= 8) {
    packer->count -= 8;
    *packer->at++ = (unsigned char)(packer->held >> packer->count);
  }
  packer->held &= (1u << packer->count) - 1;
}

static void pack_row_end(Packer * packer) {
  if (packer->count) {
    *packer->at++ = (unsigned char)(packer->held << (8 - packer->count));
    packer->count = 0;
    packer->held = 0;
  }
}

/* What an image XObject's dictionary says. */
typedef struct {
  uint32_t width;
  uint32_t height;
  uint32_t bits;
  uint32_t colors; /* 3, 1, or 0 for a stencil. */
  bool interpolate;
  const GPDF_Ref * mask;
  bool hard; /* The mask is a stencil, not a soft one. */
  const gpdfscene_Original * jpeg; /* The data is this, or NULL. */
} Shape;

static GSHSCENE_Result add_image(Gpdfw_Document * document,
    const Shape * shape, const unsigned char * data, size_t length,
    GPDF_Ref * out) {
  static const char * const names[10] = {"Type", "Subtype", "Width", "Height",
      "Interpolate", "BitsPerComponent", "ColorSpace", "SMask"};
  const char * keys[10];
  const GPDF_Object * values[10] = {0};
  size_t count = 5;
  memcpy(keys, names, sizeof names);
  GSHSCENE_Result result = gpdfw_name(document, "XObject", &values[0]);
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "Image", &values[1]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_integer(
        document->arena, shape->width, &values[2]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_integer(
        document->arena, shape->height, &values[3]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_boolean(
        document->arena,
        shape->interpolate && !document->conformance, &values[4]));
  }
  if (result == GSHSCENE_OK && shape->colors) {
    result = gpdfw_result(gpdf_object_new_integer(
        document->arena, shape->bits, &values[5]));
    if (result == GSHSCENE_OK) {
      result = gpdfw_name(document,
          shape->colors == 1 ? "DeviceGray" : "DeviceRGB", &values[6]);
    }
    count = 7;
    if (result == GSHSCENE_OK && shape->mask) {
      if (shape->hard) {
        keys[7] = "Mask";
      }
      result = gpdfw_result(gpdf_object_new_reference(
          document->arena, *shape->mask, &values[7]));
      count = 8;
    }
  }
  else if (result == GSHSCENE_OK) {
    keys[5] = "ImageMask";
    result = gpdfw_result(
        gpdf_object_new_boolean(document->arena, true, &values[5]));
    count = 6;
  }
  const GPDF_Object * dictionary = NULL;
  const GPDF_Object * stream = NULL;
  if (result == GSHSCENE_OK && shape->jpeg) {
    keys[count] = "Filter";
    result = gpdfw_name(document, "DCTDecode", &values[count]);
    count++;
    if (result == GSHSCENE_OK && shape->jpeg->transform >= 0) {
      const char * key = "ColorTransform";
      const GPDF_Object * value = NULL;
      result = gpdfw_result(gpdf_object_new_integer(
          document->arena, shape->jpeg->transform, &value));
      if (result == GSHSCENE_OK) {
        keys[count] = "DecodeParms";
        result = gpdfw_dictionary(document, &key, &value, 1, &values[count]);
        count++;
      }
    }
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, keys, values, count, &dictionary);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_stream(
        document->arena, dictionary, data, length, &stream));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_doc_add(document->doc, stream, out));
  }
  return result;
}

static bool all_or_nothing(const unsigned char * bytes, size_t length) {
  for (size_t i = 0; i < length; i++) {
    if (bytes[i] != 0 && bytes[i] != 255) {
      return false;
    }
  }
  return true;
}

static bool two_valued(const Source * source, const uint32_t window[4]) {
  for (uint32_t y = window[1]; y < window[3]; y++) {
    const void * row = gshscene_image_row(source->image, y);
    for (uint32_t x = window[0]; x < window[2]; x++) {
      const double value = sample(source, row, x, 0);
      if (value != 0 && value != 1) {
        return false;
      }
    }
  }
  return true;
}

GSHSCENE_Result gpdfw_image_add(Gpdfw_Document * document,
    const GPDF_Allocator * allocator, const GSHSCENE_Resource * image,
    const uint32_t window[4], bool interpolate, const double * tint,
    GPDF_Ref * out, bool * stencil, bool * masked) {
  Source source = {0};
  source.image = image;
  if (gshscene_resource_image(image, &source.info) != GSHSCENE_OK) {
    return GSHSCENE_ERR_REFUSED;
  }
  const bool srgb = source.info.space.primaries == GCOL_PRIMARIES_SRGB &&
      source.info.space.transfer == GCOL_TRANSFER_SRGB;
  /* Samples in another space are written as sRGB ones. */
  const bool elsewhere = !source.info.alpha_only && !srgb &&
      !gshscene_color_space_is_target(&source.info.space);
  if (!!source.info.alpha_only != (tint != NULL)) {
    return GSHSCENE_ERR_REFUSED;
  }
  source.channels = source.info.layout == GSHSCENE_IMAGE_GRAY ? 1
      : source.info.layout == GSHSCENE_IMAGE_RGB              ? 3
                                                              : 4;
  const bool floats = source.info.sample_type == GSHSCENE_IMAGE_FLOAT;
  /* An image has no samples of 12 bits, so they and floats are written at 16. */
  const uint32_t bits = source.info.bits == 8 ? 8 : 16;
  source.most = floats ? 65535 : (1u << source.info.bits) - 1;
  const uint32_t top = (1u << bits) - 1;

  Shape shape = {0};
  shape.width = window[2] - window[0];
  shape.height = window[3] - window[1];
  shape.bits = bits;
  shape.interpolate = interpolate;
  const bool alpha = source.channels == 4 || source.info.alpha_only;
  shape.colors =
      source.info.alpha_only || source.channels == 4 ? 3 : source.channels;
  *stencil = source.info.alpha_only && two_valued(&source, window);
  *masked = alpha && !*stencil;

  const size_t row_bytes =
      ((size_t)shape.width * (*stencil ? 1 : shape.colors * bits) + 7) / 8;
  const size_t mask_row = ((size_t)shape.width * bits + 7) / 8;
  unsigned char * data =
      allocator->malloc_fn(allocator->ctx, row_bytes * shape.height);
  unsigned char * mask = NULL;
  if (data && *masked) {
    mask = allocator->malloc_fn(allocator->ctx, mask_row * shape.height);
  }
  if (!data || (*masked && !mask)) {
    if (data) {
      allocator->free_fn(allocator->ctx, data);
    }
    return GSHSCENE_ERR_OOM;
  }

  GCOL_Transform * transform = NULL;
  if (elsewhere) {
    const GSHSCENE_Result made =
        gpdfw_to_srgb(allocator, &source.info.space, &transform);
    if (made != GSHSCENE_OK) {
      allocator->free_fn(allocator->ctx, data);
      if (mask) {
        allocator->free_fn(allocator->ctx, mask);
      }
      return made;
    }
  }
  GCOL_Sample_Layout layout;
  memset(&layout, 0, sizeof layout);
  layout.type = GCOL_SAMPLE_FLOAT64;
  layout.channel_count = 3;

  Packer color = {data, *stencil ? 1 : bits, 0, 0};
  Packer through = {mask, bits, 0, 0};
  const bool premultiplied =
      source.info.alpha_form == GSHSCENE_IMAGE_ALPHA_PREMULTIPLIED;
  for (uint32_t y = window[1]; y < window[3]; y++) {
    const void * row = gshscene_image_row(image, y);
    for (uint32_t x = window[0]; x < window[2]; x++) {
      if (*stencil) {
        /* A stencil marks the page where its bit is 0. */
        pack(&color, sample(&source, row, x, 0) != 0 ? 0 : 1, 1);
      }
      else if (source.info.alpha_only) {
        for (int c = 0; c < 3; c++) {
          pack(&color, tint[c], top);
        }
        pack(&through, sample(&source, row, x, 0), top);
      }
      else {
        const double a =
            source.channels == 4 ? sample(&source, row, x, 3) : 1;
        double value[3] = {0, 0, 0}, in[3], converted[3];
        for (uint32_t c = 0; c < shape.colors; c++) {
          value[c] = sample(&source, row, x, c);
          if (premultiplied) {
            value[c] = a <= 0 ? 0 : value[c] >= a ? 1 : value[c] / a;
          }
        }
        if (transform) {
          /* A gray is the neutral of its space, and stays one. */
          for (uint32_t c = 0; c < 3; c++) {
            in[c] = value[shape.colors == 1 ? 0 : c];
          }
          if (gcol_transform_apply(transform, &layout, in, &layout,
                  converted, 1) == GCOL_OK) {
            for (uint32_t c = 0; c < shape.colors; c++) {
              value[c] = converted[c] < 0 ? 0
                  : converted[c] > 1     ? 1
                                         : converted[c];
            }
          }
        }
        for (uint32_t c = 0; c < shape.colors; c++) {
          pack(&color, value[c], top);
        }
        if (*masked) {
          pack(&through, a, top);
        }
      }
    }
    pack_row_end(&color);
    if (*masked) {
      pack_row_end(&through);
    }
  }

  if (transform) {
    gcol_transform_free(transform);
  }

  GSHSCENE_Result result = GSHSCENE_OK;
  GPDF_Ref mask_ref = {0};
  /* A mask that hides nothing is none: PDF/A-1 is then not given one. */
  if (*masked && gpdfw_part_one(document->conformance)) {
    size_t opaque = 0;
    while (opaque < mask_row * shape.height && mask[opaque] == 255) {
      opaque++;
    }
    *masked = opaque < mask_row * shape.height;
  }
  if (*masked) {
    Shape soft = shape;
    soft.colors = 1;
    size_t length = mask_row * shape.height;
    /* PDF/A-1 has no soft masks: one of 8 bits that only shows or hides is
     * written as a stencil, which shows where its bit is 0. */
    if (gpdfw_part_one(document->conformance) && bits == 8 &&
        all_or_nothing(mask, length)) {
      const size_t narrow = ((size_t)shape.width + 7) / 8;
      for (uint32_t y = 0; y < shape.height; y++) {
        for (size_t x = 0; x < narrow; x++) {
          uint8_t byte = 0;
          for (size_t i = 0; i < 8; i++) {
            const size_t column = 8 * x + i;
            byte = (uint8_t)(byte << 1 |
                (column < shape.width && !mask[y * mask_row + column]));
          }
          mask[y * narrow + x] = byte;
        }
      }
      length = narrow * shape.height;
      soft.colors = 0;
      shape.hard = true;
    }
    result = add_image(document, &soft, mask, length, &mask_ref);
    shape.mask = &mask_ref;
  }
  if (*stencil) {
    shape.colors = 0;
  }
  /* The JPEG the samples came from, where all of the image is wanted. */
  const gpdfscene_Original * jpeg =
      source.info.alpha_only || window[0] || window[1] ||
          window[2] != source.info.width || window[3] != source.info.height
      ? NULL
      : gpdfscene_originals_find(document->originals, image);
  if (result == GSHSCENE_OK && jpeg) {
    shape.jpeg = jpeg;
    shape.colors = jpeg->components;
    result = add_image(document, &shape, jpeg->data, jpeg->length, out);
  }
  else if (result == GSHSCENE_OK) {
    result =
        add_image(document, &shape, data, row_bytes * shape.height, out);
  }
  allocator->free_fn(allocator->ctx, data);
  if (mask) {
    allocator->free_fn(allocator->ctx, mask);
  }
  return result;
}
