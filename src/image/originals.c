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

#include "originals.h"

#include <string.h>

struct GPDFSCENE_Originals {
  GPDF_Allocator allocator;
  gpdfscene_Original * items;
  size_t count;
  size_t capacity;
  /* The profiles kept, each once: pointers into `allocator`'s memory. */
  struct {
    uint8_t * data;
    size_t length;
  } * profiles;
  size_t profile_count;
};

GPDFSCENE_Result gpdfscene_originals_create(
    const GPDF_Allocator * allocator, GPDFSCENE_Originals ** out) {
  if (!out) {
    return GPDFSCENE_ERR_INVALID;
  }
  if (!allocator) {
    allocator = gpdf_allocator_default();
  }
  GPDFSCENE_Originals * originals =
      allocator->calloc_fn(allocator->ctx, 1, sizeof *originals);
  if (!originals) {
    return GPDFSCENE_ERR_OOM;
  }
  originals->allocator = *allocator;
  *out = originals;
  return GPDFSCENE_OK;
}

void gpdfscene_originals_destroy(GPDFSCENE_Originals * originals) {
  if (!originals) {
    return;
  }
  const GPDF_Allocator a = originals->allocator;
  for (size_t i = 0; i < originals->count; i++) {
    gshscene_resource_release(originals->items[i].image);
    a.free_fn(a.ctx, originals->items[i].data);
  }
  if (originals->items) {
    a.free_fn(a.ctx, originals->items);
  }
  for (size_t i = 0; i < originals->profile_count; i++) {
    a.free_fn(a.ctx, originals->profiles[i].data);
  }
  if (originals->profiles) {
    a.free_fn(a.ctx, originals->profiles);
  }
  a.free_fn(a.ctx, originals);
}

const gpdfscene_Original * gpdfscene_originals_find(
    const GPDFSCENE_Originals * originals, const GSHSCENE_Resource * image) {
  for (size_t i = 0; originals && i < originals->count; i++) {
    if (originals->items[i].image == image) {
      return &originals->items[i];
    }
  }
  return NULL;
}

/* How much of `data` is a JPEG another reader reads: baseline, extended or
 * progressive, of 8 bits, with the frame asked for, and ended.  0 where it is
 * none. */
static size_t whole_jpeg(const uint8_t * data, size_t length, uint32_t width,
    uint32_t height, uint32_t components) {
  if (length < 4 || data[0] != 0xFF || data[1] != 0xD8) {
    return 0;
  }
  bool framed = false;
  size_t at = 2;
  while (!framed && at + 4 <= length && data[at] == 0xFF) {
    const unsigned marker = data[at + 1];
    if (marker == 0xFF) { /* A fill byte. */
      at++;
      continue;
    }
    const size_t size = (size_t)data[at + 2] << 8 | data[at + 3];
    if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 &&
        marker != 0xCC) {
      if (marker > 0xC2 || at + 10 > length || data[at + 4] != 8 ||
          ((uint32_t)data[at + 5] << 8 | data[at + 6]) != height ||
          ((uint32_t)data[at + 7] << 8 | data[at + 8]) != width ||
          data[at + 9] != components) {
        return 0;
      }
      framed = true;
    }
    at += 2 + size;
  }
  /* The end marker, looked for past anything the stream has after it. */
  for (size_t end = length; framed && end > at + 1; end--) {
    if (data[end - 2] == 0xFF && data[end - 1] == 0xD9) {
      return end;
    }
  }
  return 0;
}

/* The kept copy of a profile, made if there is none; NULL without memory. */
static const uint8_t * profile_kept(
    GPDFSCENE_Originals * originals, const uint8_t * data, size_t length) {
  const GPDF_Allocator * a = &originals->allocator;
  for (size_t i = 0; i < originals->profile_count; i++) {
    if (originals->profiles[i].length == length &&
        !memcmp(originals->profiles[i].data, data, length)) {
      return originals->profiles[i].data;
    }
  }
  void * grown = a->realloc_fn(a->ctx, originals->profiles,
      (originals->profile_count + 1) * sizeof *originals->profiles);
  if (!grown) {
    return NULL;
  }
  originals->profiles = grown;
  uint8_t * copy = a->malloc_fn(a->ctx, length);
  if (!copy) {
    return NULL;
  }
  memcpy(copy, data, length);
  originals->profiles[originals->profile_count].data = copy;
  originals->profiles[originals->profile_count].length = length;
  originals->profile_count++;
  return copy;
}

GPDFSCENE_Result gpdfscene_originals_add(GPDFSCENE_Originals * originals,
    const GSHSCENE_Resource * image, const gpdfscene_Original * described,
    const uint8_t * data, size_t length, const uint8_t * profile,
    size_t profile_length) {
  GSHSCENE_Image_Info info;
  if (gpdfscene_originals_find(originals, image) ||
      gshscene_resource_image(image, &info) != GSHSCENE_OK) {
    return GPDFSCENE_OK;
  }
  if (!described->jpx) {
    length = whole_jpeg(
        data, length, info.width, info.height, described->components);
  }
  if (!length) {
    return GPDFSCENE_OK;
  }
  const GPDF_Allocator * a = &originals->allocator;
  if (originals->count == originals->capacity) {
    const size_t capacity = originals->capacity ? 2 * originals->capacity : 8;
    gpdfscene_Original * items = a->realloc_fn(
        a->ctx, originals->items, capacity * sizeof *items);
    if (!items) {
      return GPDFSCENE_ERR_OOM;
    }
    originals->items = items;
    originals->capacity = capacity;
  }
  gpdfscene_Original * item = &originals->items[originals->count];
  *item = *described;
  item->profile = NULL;
  item->profile_length = 0;
  if (profile_length) {
    item->profile = profile_kept(originals, profile, profile_length);
    item->profile_length = profile_length;
    if (!item->profile) {
      return GPDFSCENE_ERR_OOM;
    }
  }
  item->data = a->malloc_fn(a->ctx, length);
  if (!item->data) {
    return GPDFSCENE_ERR_OOM;
  }
  memcpy(item->data, data, length);
  item->length = length;
  item->image = gshscene_resource_retain(image);
  originals->count++;
  return GPDFSCENE_OK;
}
