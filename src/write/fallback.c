/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io PDF Scene.
 *
 * Ghoti.io PDF Scene is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 3, as
 * published by the Free Software Foundation.
 *
 * Ghoti.io PDF Scene is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE. See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received copies of the GNU General Public License and the GNU
 * Lesser General Public License along with Ghoti.io PDF Scene. If not, see
 * <https://www.gnu.org/licenses/>.
 */

/*
 * What the writer cannot say, handed to the caller to draw: the item is copied
 * into a list of its own, and the pixels come back as an image XObject.
 */

#include "internal.h"
#include <ghoti.io/image/raster.h>
#include <ghoti.io/shape-scene/image.h>
#include <ghoti.io/shape-scene/list.h>
#include <ghoti.io/shape-scene/resource.h>
#include <string.h>

/* The list being made, and its store. */
typedef struct {
  GSHSCENE_Store * store;
  GSHSCENE_List * list;
} Alone;

/* `resource` in the store of `alone`, or NULL for NULL. */
static GSHSCENE_Result copied(Alone * alone, const GSHSCENE_Resource * resource,
    const GSHSCENE_Resource ** out) {
  *out = NULL;
  return resource
      ? gshscene_store_copy_resource(alone->store, resource, out)
      : GSHSCENE_OK;
}

/* Record `item` again.  A group is composited whole onto what is clear: its
 * opacity and blend are the page's to apply. */
static GSHSCENE_Result record(
    Alone * alone, const GSHSCENE_Item * item, bool outermost) {
  const GSHSCENE_Resource * resource = NULL;
  const GSHSCENE_Resource * other = NULL;
  const GSHSCENE_Resource * third = NULL;
  GSHSCENE_Result result = copied(alone, item->resource, &resource);
  switch (item->kind) {
  case GSHSCENE_ITEM_FILL:
  case GSHSCENE_ITEM_STROKE: {
    GSHSCENE_Paint paint = item->paint;
    if (result == GSHSCENE_OK) {
      result = copied(alone, item->paint.resource, &other);
      paint.resource = other;
    }
    if (result == GSHSCENE_OK && item->kind == GSHSCENE_ITEM_FILL) {
      result = gshscene_list_fill_antialias(alone->list, resource, &item->map,
          item->fill_rule, &paint, (GSHSCENE_Antialias)item->antialias,
          item->layer, item->depth);
    }
    else if (result == GSHSCENE_OK) {
      result = copied(alone, item->style, &third);
      if (result == GSHSCENE_OK) {
        result = gshscene_list_stroke_antialias(alone->list, resource, third,
            &item->map, &paint, (GSHSCENE_Antialias)item->antialias,
            item->layer, item->depth);
      }
    }
    break;
  }
  case GSHSCENE_ITEM_CLIP_PUSH:
    if (result == GSHSCENE_OK) {
      result = gshscene_list_clip_push(alone->list, resource, &item->map,
          item->fill_rule, item->layer, item->depth);
    }
    break;
  case GSHSCENE_ITEM_CLIP_POP:
    result = gshscene_list_clip_pop(alone->list);
    break;
  case GSHSCENE_ITEM_GROUP_PUSH: {
    GSHSCENE_Group group = item->group;
    if (outermost) {
      group.opacity = 1;
      group.composite = GSHSCENE_COMPOSITE_SRC_OVER;
    }
    if (result == GSHSCENE_OK) {
      result = copied(alone, item->group.soft_mask, &other);
      group.soft_mask = other;
    }
    if (result == GSHSCENE_OK) {
      result = copied(alone, item->group.filter, &third);
      group.filter = third;
    }
    if (result == GSHSCENE_OK) {
      result = gshscene_list_group_push(
          alone->list, &group, item->layer, item->depth);
    }
    break;
  }
  case GSHSCENE_ITEM_GROUP_POP:
    result = gshscene_list_group_pop(alone->list);
    break;
  case GSHSCENE_ITEM_INSTANCE:
    if (result == GSHSCENE_OK) {
      result = gshscene_list_instance(
          alone->list, resource, &item->map, item->layer, item->depth);
    }
    break;
  case GSHSCENE_ITEM_PLACEHOLDER:
    break;
  default:
    result = GSHSCENE_ERR_REFUSED;
    break;
  }
  gshscene_resource_release(resource);
  gshscene_resource_release(other);
  gshscene_resource_release(third);
  return result;
}

/* Record item `index` of `list`, and where it opens a group all up to its end. */
static GSHSCENE_Result record_unit(
    Alone * alone, const GSHSCENE_List * list, size_t index) {
  GSHSCENE_Result result = GSHSCENE_OK;
  size_t depth = 0;
  bool first = true;
  do {
    const GSHSCENE_Item * item = NULL;
    result = gshscene_list_item(list, index++, &item);
    if (result != GSHSCENE_OK) {
      break;
    }
    if (item->kind == GSHSCENE_ITEM_GROUP_PUSH ||
        item->kind == GSHSCENE_ITEM_CLIP_PUSH) {
      depth++;
    }
    else if (item->kind == GSHSCENE_ITEM_GROUP_POP ||
        item->kind == GSHSCENE_ITEM_CLIP_POP) {
      depth--;
    }
    result = record(alone, item, first);
    first = false;
  } while (result == GSHSCENE_OK && depth);
  return result;
}

/* The pixels in `window` as an image XObject. */
static GSHSCENE_Result image_of_pixels(Gpdfw_Document * document,
    const GPDF_Allocator * allocator, GSHSCENE_Store * store,
    const uint8_t * rgba, size_t stride, const uint32_t window[4],
    GPDF_Ref * out) {
  const uint32_t width = window[2] - window[0];
  const uint32_t height = window[3] - window[1];
  const GIMG_Pixel_Format format = GIMG_PIXEL_RGBA8;
  GIMG_Raster * raster = NULL;
  if (gimg_raster_create(width, height, &format, GIMG_RASTER_OWNED, NULL, 0,
          &raster) != GIMG_OK) {
    return GSHSCENE_ERR_OOM;
  }
  uint8_t * pixels = gimg_raster_pixels(raster);
  for (uint32_t y = 0; y < height; y++) {
    memcpy(pixels + y * gimg_raster_stride_bytes(raster),
        rgba + (window[1] + y) * stride + 4 * (size_t)window[0],
        4 * (size_t)width);
  }
  GSHSCENE_Image_Params params;
  memset(&params, 0, sizeof params);
  const GSHSCENE_Resource * image = NULL;
  GSHSCENE_Result result =
      gshscene_store_intern_image(store, raster, &params, &image);
  gimg_raster_destroy(raster);
  if (result == GSHSCENE_OK) {
    const uint32_t whole[4] = {0, 0, width, height};
    bool stencil = false, masked = false;
    result = gpdfw_image_add(document, allocator, image, whole, true, NULL,
        out, &stencil, &masked);
  }
  gshscene_resource_release(image);
  return result;
}

GSHSCENE_Result gpdfw_fallback_image(Gpdfw_Document * document,
    const GPDF_Allocator * allocator, const Gpdfw_Config * config,
    const GSHSCENE_List * list, size_t index,
    const GSHSCENE_Color * foreground, const GSHSCENE_Resource * palette,
    GPDFSCENE_Fallback_Request * request, GPDF_Ref * out, uint32_t window[4],
    bool * drawn) {
  *drawn = false;
  memset(window, 0, 4 * sizeof *window);
  Alone alone = {0};
  const GSHSCENE_Resource * colors = NULL;
  uint8_t * rgba = NULL;
  GSHSCENE_Result result = gshscene_store_create(NULL, NULL, &alone.store);
  if (result == GSHSCENE_OK) {
    result = gshscene_list_create(NULL, NULL, alone.store, &alone.list);
  }
  if (result == GSHSCENE_OK) {
    result = gshscene_list_set_foreground(alone.list, foreground);
  }
  if (result == GSHSCENE_OK && palette) {
    result = copied(&alone, palette, &colors);
    if (result == GSHSCENE_OK) {
      result = gshscene_list_set_palette(alone.list, colors);
    }
  }
  if (result == GSHSCENE_OK) {
    result = record_unit(&alone, list, index);
  }
  if (result == GSHSCENE_OK) {
    result = gshscene_list_close(alone.list);
  }
  const size_t stride = 4 * (size_t)request->width;
  if (result == GSHSCENE_OK) {
    rgba = allocator->calloc_fn(allocator->ctx, request->height, stride);
    result = rgba ? GSHSCENE_OK : GSHSCENE_ERR_OOM;
  }
  if (result == GSHSCENE_OK) {
    request->list = alone.list;
    *drawn = config->fallback(config->fallback_context, request, rgba);
  }
  if (result == GSHSCENE_OK && *drawn) {
    uint32_t box[4] = {request->width, request->height, 0, 0};
    for (uint32_t y = 0; y < request->height; y++) {
      for (uint32_t x = 0; x < request->width; x++) {
        if (rgba[y * stride + 4 * (size_t)x + 3]) {
          box[0] = x < box[0] ? x : box[0];
          box[1] = y < box[1] ? y : box[1];
          box[2] = x + 1 > box[2] ? x + 1 : box[2];
          box[3] = y + 1;
        }
      }
    }
    if (box[2] > box[0]) {
      memcpy(window, box, sizeof box);
      result = image_of_pixels(
          document, allocator, alone.store, rgba, stride, window, out);
    }
  }
  if (rgba) {
    allocator->free_fn(allocator->ctx, rgba);
  }
  gshscene_resource_release(colors);
  gshscene_list_destroy(alone.list);
  gshscene_store_destroy(alone.store);
  return result;
}

GSHSCENE_Result gpdfw_fallback_page(Gpdfw_Document * document,
    const GPDF_Allocator * allocator, const Gpdfw_Config * config,
    const GSHSCENE_List * list, GPDFSCENE_Fallback_Request * request,
    GPDF_Ref * out, bool * drawn) {
  *drawn = false;
  const size_t stride = 4 * (size_t)request->width;
  uint8_t * rgba =
      allocator->calloc_fn(allocator->ctx, request->height, stride);
  if (!rgba) {
    return GSHSCENE_ERR_OOM;
  }
  request->list = list;
  *drawn = config->fallback(config->fallback_context, request, rgba);
  GSHSCENE_Result result = GSHSCENE_OK;
  if (*drawn) {
    /* A page is white where nothing is drawn on it. */
    for (size_t i = 0; i < stride * request->height; i += 4) {
      const unsigned alpha = rgba[i + 3];
      for (size_t c = 0; c < 3; c++) {
        rgba[i + c] = (uint8_t)(
            (rgba[i + c] * alpha + 255u * (255u - alpha) + 127u) / 255u);
      }
      rgba[i + 3] = 255;
    }
    GSHSCENE_Store * store = NULL;
    result = gshscene_store_create(NULL, NULL, &store);
    if (result == GSHSCENE_OK) {
      const uint32_t window[4] = {0, 0, request->width, request->height};
      result = image_of_pixels(
          document, allocator, store, rgba, stride, window, out);
    }
    gshscene_store_destroy(store);
  }
  allocator->free_fn(allocator->ctx, rgba);
  return result;
}
