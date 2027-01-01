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
  const gpdfscene_Original * original; /* The data is this, or NULL. */
} Shape;

/* An array of `count` numbers. */
static GSHSCENE_Result numbers_of(Gpdfw_Document * document,
    const double * values, size_t count, const GPDF_Object ** out) {
  const GPDF_Object * items[9];
  GSHSCENE_Result result = GSHSCENE_OK;
  for (size_t i = 0; i < count && result == GSHSCENE_OK; i++) {
    result = gpdfw_result(
        gpdf_object_new_real(document->arena, values[i], &items[i]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_array(document->arena, items, count, out));
  }
  return result;
}

/* The stream of an image's profile, written the first time it is named. */
static GSHSCENE_Result profile_ref(Gpdfw_Document * document,
    const gpdfscene_Original * original, GPDF_Ref * out) {
  for (size_t i = 0; i < document->profile_count; i++) {
    if (document->profiles[i].data == original->profile) {
      *out = document->profiles[i].ref;
      return GSHSCENE_OK;
    }
  }
  const GPDF_Allocator * a = document->allocator;
  void * grown = a->realloc_fn(a->ctx, document->profiles,
      (document->profile_count + 1) * sizeof *document->profiles);
  if (!grown) {
    return GSHSCENE_ERR_OOM;
  }
  document->profiles = grown;
  const char * key = "N";
  const GPDF_Object * value = NULL;
  const GPDF_Object * dictionary = NULL;
  const GPDF_Object * stream = NULL;
  GSHSCENE_Result result = gpdfw_result(gpdf_object_new_integer(
      document->arena, original->components, &value));
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, &key, &value, 1, &dictionary);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_stream(document->arena, dictionary,
        original->profile, original->profile_length, &stream));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_doc_add(document->doc, stream, out));
  }
  if (result == GSHSCENE_OK) {
    document->profiles[document->profile_count].data = original->profile;
    document->profiles[document->profile_count].ref = *out;
    document->profile_count++;
  }
  return result;
}

/* The `ColorSpace` an image's own data is in. */
static GSHSCENE_Result space_of_original(Gpdfw_Document * document,
    const gpdfscene_Original * original, const GPDF_Object ** out) {
  const GPDF_Object * items[2];
  GSHSCENE_Result result = GSHSCENE_OK;
  switch (original->space) {
  case GPDFSCENE_ORIGINAL_GRAY:
    return gpdfw_name(document, "DeviceGray", out);
  case GPDFSCENE_ORIGINAL_RGB:
    return gpdfw_name(document, "DeviceRGB", out);
  case GPDFSCENE_ORIGINAL_CMYK:
    return gpdfw_name(document, "DeviceCMYK", out);
  case GPDFSCENE_ORIGINAL_ICC: {
    GPDF_Ref profile = {0};
    result = gpdfw_name(document, "ICCBased", &items[0]);
    if (result == GSHSCENE_OK) {
      result = profile_ref(document, original, &profile);
    }
    if (result == GSHSCENE_OK) {
      result = gpdfw_result(gpdf_object_new_reference(
          document->arena, profile, &items[1]));
    }
    break;
  }
  default: {
    const bool gray = original->space == GPDFSCENE_ORIGINAL_CAL_GRAY;
    const char * keys[4] = {"WhitePoint", "BlackPoint", "Gamma", "Matrix"};
    const GPDF_Object * values[4] = {0};
    result = gpdfw_name(document, gray ? "CalGray" : "CalRGB", &items[0]);
    if (result == GSHSCENE_OK) {
      result = numbers_of(document, original->white, 3, &values[0]);
    }
    if (result == GSHSCENE_OK) {
      result = numbers_of(document, original->black, 3, &values[1]);
    }
    if (result == GSHSCENE_OK) {
      result = gray ? gpdfw_result(gpdf_object_new_real(document->arena,
                          original->gamma[0], &values[2]))
                    : numbers_of(document, original->gamma, 3, &values[2]);
    }
    if (result == GSHSCENE_OK && !gray) {
      result = numbers_of(document, original->matrix, 9, &values[3]);
    }
    if (result == GSHSCENE_OK) {
      result = gpdfw_dictionary(
          document, keys, values, gray ? 3 : 4, &items[1]);
    }
    break;
  }
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_array(document->arena, items, 2, out));
  }
  return result;
}

/* What an image's dictionary says of data that is an original's. */
static GSHSCENE_Result original_entries(Gpdfw_Document * document,
    const gpdfscene_Original * original, const char ** keys,
    const GPDF_Object ** values, size_t * count) {
  static const char * const intents[] = {
      "Perceptual", "RelativeColorimetric", "Saturation",
      "AbsoluteColorimetric"};
  GSHSCENE_Result result = gpdfw_name(document,
      original->jpx ? "JPXDecode" : "DCTDecode", &values[*count]);
  keys[(*count)++] = "Filter";
  if (result == GSHSCENE_OK && !original->jpx) {
    result = gpdfw_result(
        gpdf_object_new_integer(document->arena, 8, &values[*count]));
    keys[(*count)++] = "BitsPerComponent";
  }
  if (result == GSHSCENE_OK &&
      original->space != GPDFSCENE_ORIGINAL_STATED_BY_DATA) {
    result = space_of_original(document, original, &values[*count]);
    keys[(*count)++] = "ColorSpace";
  }
  if (result == GSHSCENE_OK && original->transform >= 0) {
    const char * key = "ColorTransform";
    const GPDF_Object * value = NULL;
    result = gpdfw_result(gpdf_object_new_integer(
        document->arena, original->transform, &value));
    if (result == GSHSCENE_OK) {
      result = gpdfw_dictionary(document, &key, &value, 1, &values[*count]);
      keys[(*count)++] = "DecodeParms";
    }
  }
  if (result == GSHSCENE_OK && original->decoded) {
    result = numbers_of(
        document, original->decode, 2 * original->components, &values[*count]);
    keys[(*count)++] = "Decode";
  }
  if (result == GSHSCENE_OK &&
      original->intent != GCOL_INTENT_RELATIVE_COLORIMETRIC &&
      original->intent < 4) {
    result =
        gpdfw_name(document, intents[original->intent], &values[*count]);
    keys[(*count)++] = "Intent";
  }
  return result;
}

static GSHSCENE_Result add_image(Gpdfw_Document * document,
    const Shape * shape, const unsigned char * data, size_t length,
    GPDF_Ref * out) {
  static const char * const names[5] = {
      "Type", "Subtype", "Width", "Height", "Interpolate"};
  const char * keys[12];
  const GPDF_Object * values[12] = {0};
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
  if (result == GSHSCENE_OK && shape->original) {
    result =
        original_entries(document, shape->original, keys, values, &count);
  }
  else if (result == GSHSCENE_OK && shape->colors) {
    keys[count] = "BitsPerComponent";
    result = gpdfw_result(gpdf_object_new_integer(
        document->arena, shape->bits, &values[count++]));
    if (result == GSHSCENE_OK) {
      keys[count] = "ColorSpace";
      result = gpdfw_name(document,
          shape->colors == 1 ? "DeviceGray" : "DeviceRGB", &values[count++]);
    }
  }
  else if (result == GSHSCENE_OK) {
    keys[count] = "ImageMask";
    result = gpdfw_result(
        gpdf_object_new_boolean(document->arena, true, &values[count++]));
  }
  if (result == GSHSCENE_OK && shape->colors && shape->mask) {
    keys[count] = shape->hard ? "Mask" : "SMask";
    result = gpdfw_result(gpdf_object_new_reference(
        document->arena, *shape->mask, &values[count++]));
  }
  const GPDF_Object * dictionary = NULL;
  const GPDF_Object * stream = NULL;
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

  /* The data the samples came from, where all of the image is wanted.  A
   * standard's rules for spaces and filters are met only by a gray or RGB
   * JPEG. */
  const gpdfscene_Original * original =
      source.info.alpha_only || window[0] || window[1] ||
          window[2] != source.info.width || window[3] != source.info.height
      ? NULL
      : gpdfscene_originals_find(document->originals, image);
  if (original && document->conformance &&
      (original->jpx ||
          (original->space != GPDFSCENE_ORIGINAL_GRAY &&
              original->space != GPDFSCENE_ORIGINAL_RGB))) {
    original = NULL;
  }
  const bool premultiplied =
      source.info.alpha_form == GSHSCENE_IMAGE_ALPHA_PREMULTIPLIED;
  /* Bytes that are written as they are held. */
  const bool plain = !source.info.alpha_only && !elsewhere &&
      !premultiplied && !floats && source.info.bits == 8;
  /* A color image of grays alone is written as a gray one, and one of black
   * and white alone with a bit a sample. */
  uint32_t color_bits = bits;
  if (plain && !original && shape.colors == 3) {
    bool neutral = true, two = true;
    for (uint32_t y = window[1]; y < window[3] && neutral; y++) {
      const unsigned char * from =
          (const unsigned char *)gshscene_image_row(image, y) +
          (size_t)window[0] * source.channels;
      for (uint32_t x = 0; x < shape.width && neutral;
           x++, from += source.channels) {
        neutral = from[0] == from[1] && from[0] == from[2];
        two = two && (from[0] == 0 || from[0] == 255);
      }
    }
    if (neutral) {
      shape.colors = 1;
      color_bits = two ? 1 : bits;
      shape.bits = color_bits;
    }
  }

  const size_t row_bytes =
      ((size_t)shape.width * (*stencil ? 1 : shape.colors * color_bits) + 7) /
      8;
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

  Packer color = {data, *stencil ? 1 : color_bits, 0, 0};
  const uint32_t color_top = (1u << color_bits) - 1;
  Packer through = {mask, bits, 0, 0};
  const bool copied = plain && color_bits == 8;
  for (uint32_t y = window[1]; y < window[3]; y++) {
    const void * row = gshscene_image_row(image, y);
    if (copied) {
      const unsigned char * from =
          (const unsigned char *)row + (size_t)window[0] * source.channels;
      unsigned char * to = color.at;
      unsigned char * alpha_to = through.at;
      for (uint32_t x = 0; x < shape.width; x++, from += source.channels) {
        for (uint32_t c = 0; !original && c < shape.colors; c++) {
          *to++ = from[c];
        }
        if (*masked) {
          *alpha_to++ = from[3];
        }
      }
      color.at += original ? 0 : row_bytes;
      through.at = alpha_to;
      continue;
    }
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
          pack(&color, value[c], color_top);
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
  /* A mask that hides nothing is none. */
  if (*masked) {
    size_t opaque = 0;
    while (opaque < mask_row * shape.height && mask[opaque] == 255) {
      opaque++;
    }
    *masked = opaque < mask_row * shape.height;
  }
  if (*masked) {
    Shape soft = shape;
    soft.colors = 1;
    soft.bits = bits;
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
  if (result == GSHSCENE_OK && original) {
    shape.original = original;
    result = add_image(
        document, &shape, original->data, original->length, out);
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
