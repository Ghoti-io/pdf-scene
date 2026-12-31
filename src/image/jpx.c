/**
 * @file
 *
 * A `JPXDecode` image's samples (ISO 32000-1 7.4.9 and Table 89).
 *
 * SPDX-License-Identifier: LGPL-3.0-only
 * Copyright (C) 2026 Corey Pennycuff
 */

#include "jpx.h"

#include <ghoti.io/image/jp2k.h>
#include <ghoti.io/image/stream.h>

#include <string.h>

/* One channel's plane, and how its numbers are read. */
typedef struct {
  const GIMG_JP2K_Component * plane;
  uint64_t most; /* The largest number of its depth. */
} Channel;

static Channel channel_of(const GIMG_JP2K_Component * plane) {
  Channel channel = {plane, ((uint64_t)1 << plane->precision) - 1};
  return channel;
}

/* A sample at (x, y) of a `width` x `height` image, counted from zero: one
 * that is signed is offset by half its range. */
static uint64_t read_sample(const Channel * channel, uint32_t x, uint32_t y,
    uint32_t width, uint32_t height) {
  const GIMG_JP2K_Component * plane = channel->plane;
  const size_t column = (size_t)((uint64_t)x * plane->width / width);
  const size_t row = (size_t)((uint64_t)y * plane->height / height);
  const uint8_t * at = (const uint8_t *)plane->data + row * plane->row_bytes +
      column * plane->sample_bytes;
  int64_t value;
  if (plane->sample_bytes == 1) {
    value = plane->is_signed ? (int64_t)*(const int8_t *)at : (int64_t)*at;
  }
  else if (plane->sample_bytes == 2) {
    uint16_t word;
    memcpy(&word, at, sizeof word);
    value = plane->is_signed ? (int64_t)(int16_t)word : (int64_t)word;
  }
  else if (plane->sample_bytes == 4) {
    uint32_t word;
    memcpy(&word, at, sizeof word);
    value = plane->is_signed ? (int64_t)(int32_t)word : (int64_t)word;
  }
  else {
    memcpy(&value, at, sizeof value);
  }
  if (plane->is_signed) {
    value += (int64_t)((channel->most >> 1) + 1);
  }
  if (value < 0) {
    return 0;
  }
  return (uint64_t)value > channel->most ? channel->most : (uint64_t)value;
}

static uint32_t stretched(uint64_t value, uint64_t from, uint32_t to) {
  return (uint32_t)((value * to + from / 2) / from);
}

static void store(uint8_t ** at, uint32_t value, uint32_t bits) {
  if (bits == 16) {
    *(*at)++ = (uint8_t)(value >> 8);
  }
  *(*at)++ = (uint8_t)value;
}

static uint32_t be32(const unsigned char * at) {
  return (uint32_t)at[0] << 24 | (uint32_t)at[1] << 16 |
      (uint32_t)at[2] << 8 | at[3];
}

/* The plane of color `color`, counted from 1, or NULL. */
static const GIMG_JP2K_Component * color_plane(
    const GIMG_JP2K_File * file, uint32_t color) {
  uint32_t i, seen = 0;
  for (i = 0; i < file->channel_count && i < file->image.component_count;
      i++) {
    if (file->channels[i].type == GIMG_JP2K_CHANNEL_COLOR &&
        file->channels[i].color == color) {
      return &file->image.components[i];
    }
  }
  /* Channels the file leaves unnamed are taken in order. */
  for (i = 0; i < file->image.component_count; i++) {
    if (i < file->channel_count &&
        (file->channels[i].type == GIMG_JP2K_CHANNEL_OPACITY ||
            file->channels[i].type == GIMG_JP2K_CHANNEL_PREMULTIPLIED)) {
      continue;
    }
    if (++seen == color) {
      return &file->image.components[i];
    }
  }
  return NULL;
}

/* The space of the file's own color specifications, the first that can be
 * used (7.4.9).  `*luma` is set for sYCC, whose samples are still to be made
 * RGB. */
static GPDFSCENE_Result file_space(const gpdfscene_ImageContext * context,
    const GIMG_JP2K_File * file, gpdfscene_Jpx * out, bool * luma) {
  const uint32_t n = out->components;
  uint32_t i;
  for (i = 0; i < file->color_spec_count && !out->space; i++) {
    const GIMG_JP2K_Color_Spec * spec = &file->color_specs[i];
    GPDFSCENE_Result result = GPDFSCENE_OK;
    if (spec->method == 2 || spec->method == 3) {
      result = gpdfscene_colors_profile(
          context->colors, spec->data, spec->size, n, &out->owned);
      out->space = out->owned;
    }
    else if (spec->method != 1) {
      continue;
    }
    else if ((spec->enumerated == GIMG_JP2K_CS_SRGB && n == 3) ||
        (spec->enumerated == GIMG_JP2K_CS_GRAY && n == 1) ||
        (spec->enumerated == GIMG_JP2K_CS_CMYK && n == 4)) {
      out->space = gpdfscene_device_space(n);
    }
    else if (spec->enumerated == GIMG_JP2K_CS_SYCC && n == 3) {
      *luma = true;
      out->space = gpdfscene_device_space(3);
    }
    else if (spec->enumerated == GIMG_JP2K_CS_CIELAB && n == 3) {
      /* The range and offset of each, by default or as stated. */
      double range[3] = {100, 170, 200};
      double offset[3];
      double most[3];
      uint32_t c;
      for (c = 0; c < 3; c++) {
        const GIMG_JP2K_Component * plane = color_plane(file, c + 1);
        const unsigned depth = plane ? plane->precision : 8;
        const double half = (double)((uint64_t)1 << depth) / 2;
        most[c] = (double)(((uint64_t)1 << depth) - 1);
        offset[c] = c == 0 ? 0 : c == 1 ? half : half / 2 + half / 4;
      }
      if (spec->size >= 24) {
        for (c = 0; c < 3; c++) {
          range[c] = be32(spec->data + 8 * c);
          offset[c] = be32(spec->data + 8 * c + 4);
        }
      }
      for (c = 0; c < 3; c++) {
        out->decode[2 * c] = -(range[c] * offset[c]) / most[c];
        out->decode[2 * c + 1] = out->decode[2 * c] + range[c];
      }
      out->decoded = true;
      result = gpdfscene_colors_lab(context->colors, out->decode, &out->owned);
      out->space = out->owned;
    }
    if (result != GPDFSCENE_OK) {
      return result;
    }
  }
  if (!out->space && (n == 1 || n == 3 || n == 4)) {
    out->space = gpdfscene_device_space(n);
  }
  return GPDFSCENE_OK;
}

/* sYCC to sRGB (IEC 61966-2-1 Amendment 1). */
static void to_rgb(uint32_t * value, uint32_t most) {
  const double half = (most + 1) / 2.0;
  const double y = value[0];
  const double cb = value[1] - half;
  const double cr = value[2] - half;
  const double rgb[3] = {y + 1.402 * cr, y - 0.344136 * cb - 0.714136 * cr,
      y + 1.772 * cb};
  int i;
  for (i = 0; i < 3; i++) {
    value[i] = rgb[i] <= 0 ? 0
        : rgb[i] >= most   ? most
                           : (uint32_t)(rgb[i] + 0.5);
  }
}

static GPDFSCENE_Result gather(const gpdfscene_ImageContext * context,
    const GIMG_JP2K_File * file, uint32_t wanted, bool raw, int in_data,
    gpdfscene_Jpx * out, bool * ok) {
  const uint32_t width = out->width;
  const uint32_t height = out->height;
  Channel channels[GPDFSCENE_MOST_COMPONENTS];
  Channel opacity = {NULL, 0};
  bool luma = false;
  uint32_t n = wanted;
  uint32_t most, i, x, y;
  uint8_t * sample;
  uint8_t * alpha;
  size_t pixels;

  if (!n) {
    n = file->color_channel_count ? file->color_channel_count
                                  : file->image.component_count;
  }
  if (!n || n > GPDFSCENE_MOST_COMPONENTS) {
    return GPDFSCENE_OK;
  }
  out->components = n;
  out->bits = 8;
  for (i = 0; i < n; i++) {
    const GIMG_JP2K_Component * plane = color_plane(file, i + 1);
    if (!plane || !plane->data || !plane->width || !plane->height) {
      return GPDFSCENE_OK;
    }
    channels[i] = channel_of(plane);
    if (!raw && plane->precision > 8) {
      out->bits = 16;
    }
  }
  if (in_data && file->opacity_channel >= 0 &&
      (uint32_t)file->opacity_channel < file->image.component_count) {
    const GIMG_JP2K_Component * plane =
        &file->image.components[file->opacity_channel];
    if (plane->data && plane->width && plane->height) {
      opacity = channel_of(plane);
      out->premultiplied = in_data == 2 || file->opacity_premultiplied;
      if (plane->precision > 8) {
        out->bits = 16;
      }
    }
  }
  if (!wanted) {
    GPDFSCENE_Result result = file_space(context, file, out, &luma);
    if (result != GPDFSCENE_OK || !out->space) {
      return result;
    }
  }
  most = out->bits == 16 ? 65535 : 255;
  pixels = (size_t)width * height;
  out->samples = context->allocator->malloc_fn(
      context->allocator->ctx, pixels * n * (out->bits / 8));
  if (opacity.plane && out->samples) {
    out->opacity = context->allocator->malloc_fn(
        context->allocator->ctx, pixels * (out->bits / 8));
  }
  if (!out->samples || (opacity.plane && !out->opacity)) {
    return GPDFSCENE_ERR_OOM;
  }
  sample = out->samples;
  alpha = out->opacity;
  for (y = 0; y < height; y++) {
    for (x = 0; x < width; x++) {
      uint32_t value[GPDFSCENE_MOST_COMPONENTS];
      uint32_t covered = most;
      for (i = 0; i < n; i++) {
        const uint64_t read =
            read_sample(&channels[i], x, y, width, height);
        value[i] = raw ? (read < 255 ? (uint32_t)read : 255)
                       : stretched(read, channels[i].most, most);
      }
      if (opacity.plane) {
        covered = stretched(
            read_sample(&opacity, x, y, width, height), opacity.most, most);
        store(&alpha, covered, out->bits);
      }
      if (luma) {
        to_rgb(value, most);
      }
      for (i = 0; i < n; i++) {
        store(&sample, value[i], out->bits);
      }
    }
  }
  /* The file's transparent color names its channels' own numbers. */
  if (file->chroma_key && file->chroma_count >= n && !luma) {
    out->keyed = true;
    for (i = 0; i < n; i++) {
      int64_t key = file->chroma_key[i];
      if (channels[i].plane->is_signed) {
        key += (int64_t)((channels[i].most >> 1) + 1);
      }
      if (key < 0 || (uint64_t)key > channels[i].most) {
        out->keyed = false;
        break;
      }
      out->key[2 * i] = out->key[2 * i + 1] =
          raw ? (uint32_t)key
              : stretched((uint64_t)key, channels[i].most, most);
    }
  }
  *ok = true;
  return GPDFSCENE_OK;
}

GPDFSCENE_Result gpdfscene_jpx_load(const gpdfscene_ImageContext * context,
    const uint8_t * data, size_t length, uint32_t wanted, bool raw,
    int in_data, gpdfscene_Jpx * out, bool * ok) {
  GIMG_JP2K_Options options = GIMG_JP2K_OPTIONS_INIT;
  GIMG_Limits limits;
  GIMG_JP2K_File file;
  GIMG_Result read;
  GPDFSCENE_Result result = GPDFSCENE_OK;
  uint64_t width, height;

  *ok = false;
  memset(out, 0, sizeof *out);
  memset(&file, 0, sizeof file);
  gimg_limits_default(&limits);
  /* The limit counts the samples of every component. */
  limits.max_decoded_pixels = context->most_pixels > UINT64_MAX / 5
      ? UINT64_MAX
      : context->most_pixels * 5;
  options.limits = &limits;
  read = gimg_jp2k_read_file_info(data, length, &options, NULL, NULL, &file);
  if (read != GIMG_OK) {
    return read == GIMG_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
  }
  width = file.image.x1 - file.image.x0;
  height = file.image.y1 - file.image.y0;
  gimg_jp2k_file_destroy(&file);
  if (!width || !height || width > 65536 || height > 65536 ||
      width * height > context->most_pixels) {
    return GPDFSCENE_OK;
  }
  /* An index keeps the numbers the file's own palette would replace. */
  options.palette_indices = raw && wanted;
  read = gimg_jp2k_decode_file(data, length, &options, NULL, NULL, &file);
  if (read != GIMG_OK) {
    return read == GIMG_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
  }
  out->width = (uint32_t)width;
  out->height = (uint32_t)height;
  result = gather(context, &file, wanted, raw, in_data, out, ok);
  gimg_jp2k_file_destroy(&file);
  return result;
}

void gpdfscene_jpx_clear(
    const gpdfscene_ImageContext * context, gpdfscene_Jpx * jpx) {
  if (jpx->samples) {
    context->allocator->free_fn(context->allocator->ctx, jpx->samples);
  }
  if (jpx->opacity) {
    context->allocator->free_fn(context->allocator->ctx, jpx->opacity);
  }
  if (jpx->owned) {
    gpdfscene_colors_release(context->colors, jpx->owned);
  }
  memset(jpx, 0, sizeof *jpx);
}
