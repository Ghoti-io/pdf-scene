/**
 * @file
 *
 * Image XObjects and inline images (ISO 32000-1 8.9).
 *
 * SPDX-License-Identifier: LGPL-3.0-only
 * Copyright (C) 2026 Corey Pennycuff
 */

#include "image.h"
#include "jpx.h"

#include <ghoti.io/image/ccitt.h>
#include <ghoti.io/image/image.h>
#include <ghoti.io/image/jbig2.h>
#include <ghoti.io/pdf/filter.h>
#include <ghoti.io/shape-scene/image.h>

#include <string.h>

/* The conversion cache has 2^12 to 2^16 entries, by the size of the image. */
enum {
  MOST_COMPONENTS = GPDFSCENE_MOST_COMPONENTS,
  LEAST_CACHE_BITS = 12,
  MOST_CACHE_BITS = 16
};

/* The samples of one image, packed as the format packs them. */
typedef struct {
  uint32_t width;
  uint32_t height;
  uint32_t components;
  uint32_t step; /* Samples from one pixel to the next, where more. */
  uint32_t bits;
  size_t stride;
  const uint8_t * data;
  size_t length;
  GPDF_Decoded decoded;
  GIMG_Raster * raster;
  GIMG_CCITT_Bitmap fax;
  GIMG_JBIG2_Bitmap bilevel;
  uint8_t * owned; /* Samples of this image's own making. */
  bool short_of_rows;
} Plane;

typedef struct {
  uint64_t key;
  uint8_t rgba[4];
  uint8_t used;
} Cached;

static bool is_name(const GPDF_Object * object, const char * text) {
  const uint8_t * bytes = NULL;
  size_t length = 0;
  return gpdf_object_name(object, &bytes, &length) == GPDF_OK &&
      length == strlen(text) && !memcmp(bytes, text, length);
}

/* An entry by its name, or by the short one an inline image may give it. */
static GPDFSCENE_Result entry(const gpdfscene_ImageContext * context,
    const GPDF_Object * dictionary, const char * key, const char * brief,
    const GPDF_Object ** out) {
  GPDF_Result read =
      gpdf_doc_dictionary_get(context->doc, dictionary, key, out);
  if (read == GPDF_OK && brief &&
      gpdf_object_type(*out) == GPDF_OBJECT_NULL) {
    read = gpdf_doc_dictionary_get(context->doc, dictionary, brief, out);
  }
  if (read == GPDF_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  if (read != GPDF_OK) {
    *out = NULL;
  }
  return GPDFSCENE_OK;
}

static GPDFSCENE_Result item(const gpdfscene_ImageContext * context,
    const GPDF_Object * array, size_t at, const GPDF_Object ** out) {
  GPDF_Result read =
      gpdf_doc_get(context->doc, gpdf_array_get(array, at), out);
  if (read == GPDF_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  if (read != GPDF_OK) {
    *out = NULL;
  }
  return GPDFSCENE_OK;
}

static double number_or(const GPDF_Object * object, double otherwise) {
  double value = 0;
  return gpdf_object_number(object, &value) == GPDF_OK ? value : otherwise;
}

static void plane_clear(const gpdfscene_ImageContext * context, Plane * plane) {
  gimg_raster_destroy(plane->raster);
  gimg_ccitt_bitmap_destroy(&plane->fax);
  gimg_jbig2_bitmap_destroy(&plane->bilevel);
  if (plane->owned) {
    context->allocator->free_fn(context->allocator->ctx, plane->owned);
  }
  gpdf_decoded_clear(&plane->decoded, gpdf_doc_allocator(context->doc));
  memset(plane, 0, sizeof *plane);
}

/* A decode parameter of the filter the decoding stopped at, or `otherwise`. */
static GPDFSCENE_Result parameter(const gpdfscene_ImageContext * context,
    const Plane * plane, const char * key, double otherwise, double * out) {
  const GPDF_Object * value = NULL;
  bool flag = false;
  GPDFSCENE_Result result = GPDFSCENE_OK;
  if (plane->decoded.parameters) {
    result = entry(context, plane->decoded.parameters, key, NULL, &value);
  }
  *out = gpdf_object_boolean(value, &flag) == GPDF_OK
      ? (double)flag
      : number_or(value, otherwise);
  return result;
}

/* The samples a `DCTDecode` stream's JPEG holds.  `*ok` is false for one that
 * is not read. */
static GPDFSCENE_Result jpeg_plane(
    const gpdfscene_ImageContext * context, Plane * plane, bool * ok) {
  GIMG_Load_Options options;
  GIMG_Stream * stream = NULL;
  GIMG_Doc * doc = NULL;
  GIMG_Result result;
  double transform = -1;
  GPDFSCENE_Result asked =
      parameter(context, plane, "ColorTransform", -1, &transform);

  *ok = false;
  if (asked != GPDFSCENE_OK) {
    return asked;
  }
  /* Where the file states none, the JPEG's markers decide, which agrees with
   * Table 13's default. */
  gimg_load_options_default(&options);
  if (transform == 0) {
    options.jpeg_color_transform = GIMG_JPEG_COLOR_TRANSFORM_NONE;
  }
  else if (transform == 1) {
    options.jpeg_color_transform = GIMG_JPEG_COLOR_TRANSFORM_YCC;
  }
  result = gimg_stream_create_memory(
      plane->decoded.data, plane->decoded.length, &stream);
  if (result == GIMG_OK) {
    result = gimg_doc_load(stream, &options, NULL, &doc);
  }
  if (result == GIMG_OK) {
    GIMG_Item * first = gimg_doc_item(doc, 0);
    result = first ? gimg_item_decode(first, NULL, &plane->raster)
                   : GIMG_ERR_CORRUPT;
  }
  if (result == GIMG_OK) {
    const GIMG_Pixel_Format * format = gimg_raster_format(plane->raster);
    plane->width = gimg_raster_width(plane->raster);
    plane->height = gimg_raster_height(plane->raster);
    /* A color JPEG comes back with a fourth, opaque, channel. */
    plane->step = format->channel_count;
    plane->components = format->channel_model == GIMG_CHANNEL_RGBA
        ? 3
        : format->channel_count;
    plane->bits = 8;
    plane->stride = gimg_raster_stride_bytes(plane->raster);
    plane->data = gimg_raster_pixels_const(plane->raster);
    plane->length = plane->stride * plane->height;
    *ok = format->bits_per_channel[0] == 8 &&
        format->layout == GIMG_LAYOUT_INTERLEAVED;
  }
  gimg_doc_destroy(doc);
  gimg_stream_destroy(stream);
  return result == GIMG_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
}

/* Make `plane` `whole` bytes long, the rows its data does not reach being
 * white. */
static GPDFSCENE_Result fill_out(const gpdfscene_ImageContext * context,
    Plane * plane, size_t whole, int white) {
  plane->owned = context->allocator->malloc_fn(context->allocator->ctx, whole);
  if (!plane->owned) {
    return GPDFSCENE_ERR_OOM;
  }
  memset(plane->owned, white, whole);
  if (plane->length) {
    memcpy(plane->owned, plane->data, plane->length);
  }
  plane->data = plane->owned;
  plane->length = whole;
  plane->short_of_rows = true;
  return GPDFSCENE_OK;
}

/* The samples of `CCITTFaxDecode` data (7.4.6, Table 11), `width` by
 * `height`.  `*ok` is false for data that is not read. */
static GPDFSCENE_Result fax_plane(const gpdfscene_ImageContext * context,
    Plane * plane, uint32_t width, uint32_t height, bool * ok) {
  static const char * const keys[] = {"K", "Columns", "Rows", "EndOfLine",
      "EncodedByteAlign", "EndOfBlock", "BlackIs1",
      "DamagedRowsBeforeError"};
  enum { K, COLUMNS, ROWS, END_OF_LINE, ALIGN, END_OF_BLOCK, BLACK, DAMAGED };
  double p[] = {0, 1728, 0, 0, 0, 1, 0, 0};
  GIMG_CCITT_Options options = GIMG_CCITT_OPTIONS_INIT;
  GIMG_Result read;
  size_t whole;
  int i;

  *ok = false;
  for (i = 0; i <= DAMAGED; i++) {
    GPDFSCENE_Result result =
        parameter(context, plane, keys[i], p[i], &p[i]);
    if (result != GPDFSCENE_OK) {
      return result;
    }
  }
  /* A row narrower than the image would leave its right side unsaid. */
  if (!(p[COLUMNS] >= width && p[COLUMNS] <= 65536)) {
    return GPDFSCENE_OK;
  }
  options.k = p[K] < 0 ? -1 : p[K] > 0 ? 1 : 0;
  options.columns = (uint32_t)p[COLUMNS];
  options.rows = p[ROWS] >= 1 && p[ROWS] <= 65536 ? (uint32_t)p[ROWS] : height;
  options.end_of_line = p[END_OF_LINE] != 0;
  options.encoded_byte_align = p[ALIGN] != 0;
  options.end_of_block = p[END_OF_BLOCK] != 0;
  options.black_is_1 = p[BLACK] != 0;
  options.damaged_rows_before_error =
      p[DAMAGED] > 0 && p[DAMAGED] <= 65536 ? (uint32_t)p[DAMAGED] : 0;
  read = gimg_ccitt_decode(plane->decoded.data, plane->decoded.length,
      &options, NULL, NULL, &plane->fax);
  if (read != GIMG_OK) {
    return read == GIMG_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
  }
  plane->width = width;
  plane->height = height;
  plane->bits = 1;
  plane->stride = plane->fax.row_bytes;
  plane->data = plane->fax.data;
  plane->length = plane->fax.size;
  whole = plane->stride * height;
  if (plane->length < whole) {
    GPDFSCENE_Result result =
        fill_out(context, plane, whole, options.black_is_1 ? 0x00 : 0xFF);
    if (result != GPDFSCENE_OK) {
      return result;
    }
  }
  *ok = true;
  return GPDFSCENE_OK;
}

/* The page of `JBIG2Decode` data (7.4.7), `width` by `height`.  `*ok` is
 * false for data that is not read. */
static GPDFSCENE_Result jbig2_plane(const gpdfscene_ImageContext * context,
    Plane * plane, uint32_t width, uint32_t height, bool * ok) {
  GIMG_JBIG2_Options options = GIMG_JBIG2_OPTIONS_INIT;
  GIMG_Limits limits;
  const GPDF_Object * shared = NULL;
  GPDF_Decoded globals;
  GIMG_Result read;
  size_t whole;

  *ok = false;
  memset(&globals, 0, sizeof globals);
  if (plane->decoded.parameters) {
    GPDFSCENE_Result result = entry(
        context, plane->decoded.parameters, "JBIG2Globals", NULL, &shared);
    if (result != GPDFSCENE_OK) {
      return result;
    }
  }
  if (gpdf_object_type(shared) == GPDF_OBJECT_STREAM) {
    GPDF_Result decoded =
        gpdf_doc_stream_decode(context->doc, shared, &globals);
    if (decoded != GPDF_OK) {
      return decoded == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
    }
  }
  gimg_limits_default(&limits);
  limits.max_decoded_pixels = context->most_pixels;
  options.limits = &limits;
  /* Black comes out as 0, which is what the filter gives. */
  read = gimg_jbig2_decode(plane->decoded.data, plane->decoded.length,
      globals.data, globals.length, &options, NULL, NULL, &plane->bilevel);
  gpdf_decoded_clear(&globals, gpdf_doc_allocator(context->doc));
  if (read != GIMG_OK) {
    return read == GIMG_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
  }
  /* A row narrower than the image would leave its right side unsaid. */
  if (plane->bilevel.width < width) {
    return GPDFSCENE_OK;
  }
  plane->width = width;
  plane->height = height;
  plane->bits = 1;
  plane->stride = plane->bilevel.row_bytes;
  plane->data = plane->bilevel.data;
  plane->length = plane->bilevel.size;
  whole = plane->stride * height;
  if (plane->length < whole) {
    GPDFSCENE_Result result = fill_out(context, plane, whole, 0xFF);
    if (result != GPDFSCENE_OK) {
      return result;
    }
  }
  *ok = true;
  return GPDFSCENE_OK;
}

/* Read the samples of an image of `components` components and `bits` bits.
 * `*ok` is false for an image that is not drawn. */
static GPDFSCENE_Result plane_load(const gpdfscene_ImageContext * context,
    const GPDF_Object * object, const GPDF_Object * dictionary,
    const uint8_t * bytes, size_t length, uint32_t components, uint32_t bits,
    Plane * plane, bool * ok) {
  const GPDF_Object * value = NULL;
  GPDFSCENE_Result result;
  GPDF_Result read;
  double width = 0, height = 0;

  *ok = false;
  result = entry(context, dictionary, "Width", "W", &value);
  width = number_or(value, 0);
  if (result == GPDFSCENE_OK) {
    result = entry(context, dictionary, "Height", "H", &value);
    height = number_or(value, 0);
  }
  if (result != GPDFSCENE_OK || !(width >= 1 && width <= 65536) ||
      !(height >= 1 && height <= 65536) ||
      (uint64_t)width * (uint64_t)height > context->most_pixels) {
    return result;
  }
  if (object) {
    read = gpdf_doc_stream_decode(context->doc, object, &plane->decoded);
  }
  else {
    GPDF_DecodeOptions options;
    memset(&options, 0, sizeof options);
    options.allocator = gpdf_doc_allocator(context->doc);
    read = gpdf_inline_image_decode(
        dictionary, bytes, length, &options, &plane->decoded);
  }
  if (read != GPDF_OK) {
    return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
  }
  if (plane->decoded.stopped == GPDF_FILTER_DCT) {
    result = jpeg_plane(context, plane, ok);
    *ok = *ok && plane->components == components &&
        (uint64_t)plane->width * plane->height <= context->most_pixels;
    return result;
  }
  if (plane->decoded.stopped == GPDF_FILTER_CCITT_FAX) {
    if (components != 1 || bits != 1) {
      return GPDFSCENE_OK;
    }
    result =
        fax_plane(context, plane, (uint32_t)width, (uint32_t)height, ok);
    plane->components = 1;
    return result;
  }
  if (plane->decoded.stopped == GPDF_FILTER_JBIG2) {
    if (components != 1 || bits != 1) {
      return GPDFSCENE_OK;
    }
    result =
        jbig2_plane(context, plane, (uint32_t)width, (uint32_t)height, ok);
    plane->components = 1;
    return result;
  }
  if (plane->decoded.stopped != GPDF_FILTER_NONE ||
      (bits != 1 && bits != 2 && bits != 4 && bits != 8 && bits != 16)) {
    return GPDFSCENE_OK;
  }
  plane->width = (uint32_t)width;
  plane->height = (uint32_t)height;
  plane->components = components;
  plane->bits = bits;
  plane->stride = ((size_t)plane->width * components * bits + 7) / 8;
  plane->data = plane->decoded.data;
  plane->length = plane->decoded.length;
  *ok = true;
  return GPDFSCENE_OK;
}

/* Whether a stream's last filter is `JPXDecode`, whose data says for itself
 * what an image's entries say otherwise.  An inline image may not use it. */
static GPDFSCENE_Result is_jpx(const gpdfscene_ImageContext * context,
    const GPDF_Object * dictionary, bool * out) {
  const GPDF_Object * filter = NULL;
  GPDFSCENE_Result result =
      entry(context, dictionary, "Filter", NULL, &filter);
  *out = false;
  if (result == GPDFSCENE_OK && gpdf_array_count(filter)) {
    result = item(context, filter, gpdf_array_count(filter) - 1, &filter);
  }
  if (result == GPDFSCENE_OK) {
    *out = is_name(filter, "JPXDecode");
  }
  return result;
}

/* Hand `samples` over to `plane`. */
static void jpx_plane(Plane * plane, const gpdfscene_Jpx * jpx,
    uint32_t components, uint8_t * samples) {
  plane->width = jpx->width;
  plane->height = jpx->height;
  plane->components = components;
  plane->bits = jpx->bits;
  plane->stride = (size_t)jpx->width * components * (jpx->bits / 8);
  plane->owned = samples;
  plane->data = samples;
  plane->length = plane->stride * jpx->height;
}

/* Read a `JPXDecode` image; see gpdfscene_jpx_load(). */
static GPDFSCENE_Result jpx_load(const gpdfscene_ImageContext * context,
    const GPDF_Object * object, uint32_t wanted, bool raw, int in_data,
    gpdfscene_Jpx * jpx, bool * ok) {
  GPDF_Decoded data;
  GPDFSCENE_Result result = GPDFSCENE_OK;
  const GPDF_Object * value = NULL;
  double width, height;
  GPDF_Result read = gpdf_doc_stream_decode(context->doc, object, &data);

  *ok = false;
  memset(jpx, 0, sizeof *jpx);
  if (read != GPDF_OK) {
    return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
  }
  if (data.stopped == GPDF_FILTER_JPX) {
    result = gpdfscene_jpx_load(
        context, data.data, data.length, wanted, raw, in_data, jpx, ok);
  }
  gpdf_decoded_clear(&data, gpdf_doc_allocator(context->doc));
  if (result == GPDFSCENE_OK && *ok) {
    /* `Width` and `Height` shall be the data's (7.4.9); the data's are
     * drawn. */
    result = entry(context, object, "Width", NULL, &value);
    width = number_or(value, 0);
    if (result == GPDFSCENE_OK) {
      result = entry(context, object, "Height", NULL, &value);
    }
    height = number_or(value, 0);
    jpx->mismatched = width != jpx->width || height != jpx->height;
  }
  return result;
}

/* One sample; 0 past the end of data that stops early. */
static uint32_t sample(
    const Plane * plane, uint32_t x, uint32_t y, uint32_t component) {
  const size_t at =
      (size_t)x * (plane->step ? plane->step : plane->components) + component;
  const size_t row = (size_t)y * plane->stride;
  size_t byte = row + at * plane->bits / 8;
  if (plane->bits == 16) {
    byte = row + at * 2;
    return byte + 1 < plane->length
        ? (uint32_t)plane->data[byte] << 8 | plane->data[byte + 1]
        : 0;
  }
  if (byte >= plane->length) {
    return 0;
  }
  if (plane->bits == 8) {
    return plane->data[byte];
  }
  return (uint32_t)plane->data[byte] >>
      (8 - plane->bits - at * plane->bits % 8) &
      ((1u << plane->bits) - 1u);
}

/* `Decode`, or what stands where there is none, for `count` components. */
static GPDFSCENE_Result decode_of(const gpdfscene_ImageContext * context,
    const GPDF_Object * dictionary, const gpdfscene_Space * space,
    uint32_t count, uint32_t bits, double * out) {
  const GPDF_Object * array = NULL;
  GPDFSCENE_Result result =
      entry(context, dictionary, "Decode", "D", &array);
  uint32_t i;
  for (i = 0; i < count; i++) {
    out[2 * i] = 0;
    out[2 * i + 1] = 1;
    if (space) {
      gpdfscene_space_decode(space, i, bits, &out[2 * i], &out[2 * i + 1]);
    }
  }
  if (result == GPDFSCENE_OK && gpdf_array_count(array) == 2 * (size_t)count) {
    for (i = 0; i < 2 * count && result == GPDFSCENE_OK; i++) {
      const GPDF_Object * one = NULL;
      result = item(context, array, i, &one);
      out[i] = number_or(one, out[i]);
    }
  }
  return result;
}

/* The device space an inline image names in short, or the named one. */
static GPDFSCENE_Result named_space(const gpdfscene_ImageContext * context,
    const GPDF_Object * name, const gpdfscene_Space ** out) {
  *out = NULL;
  if (is_name(name, "G")) {
    *out = gpdfscene_device_space(1);
  }
  else if (is_name(name, "RGB")) {
    *out = gpdfscene_device_space(3);
  }
  else if (is_name(name, "CMYK")) {
    *out = gpdfscene_device_space(4);
  }
  else {
    return gpdfscene_colors_space(
        context->colors, name, context->resources, out);
  }
  return GPDFSCENE_OK;
}

/* An image's color space: one of the document's, or an inline image's
 * `[/I base hival table]`, whose table stands apart from the colors' cache. */
typedef struct {
  const gpdfscene_Space * space;
  const uint8_t * table; /* An inline index's, or NULL. */
  size_t table_length;
  uint32_t high;
} Space;

static GPDFSCENE_Result space_of(const gpdfscene_ImageContext * context,
    const GPDF_Object * object, const GPDF_Object * dictionary, Space * out) {
  const GPDF_Object * value = NULL;
  const GPDF_Object * part = NULL;
  GPDFSCENE_Result result =
      entry(context, dictionary, "ColorSpace", "CS", &value);

  memset(out, 0, sizeof *out);
  if (result != GPDFSCENE_OK || !value) {
    return result;
  }
  if (object) {
    return gpdfscene_colors_space(
        context->colors, value, context->resources, &out->space);
  }
  if (gpdf_object_type(value) == GPDF_OBJECT_NAME) {
    return named_space(context, value, &out->space);
  }
  result = item(context, value, 0, &part);
  if (result != GPDFSCENE_OK ||
      !(is_name(part, "I") || is_name(part, "Indexed"))) {
    return result;
  }
  result = item(context, value, 1, &part);
  if (result == GPDFSCENE_OK) {
    result = named_space(context, part, &out->space);
  }
  if (result == GPDFSCENE_OK) {
    result = item(context, value, 2, &part);
  }
  if (result == GPDFSCENE_OK) {
    double high = number_or(part, -1);
    result = item(context, value, 3, &part);
    if (!(high >= 0 && high <= 255) ||
        gpdf_object_string(part, &out->table, &out->table_length) != GPDF_OK) {
      out->space = NULL;
    }
    else {
      out->high = (uint32_t)high;
    }
  }
  return result;
}

/* A color as bytes, its alpha 0 where it marks nothing.  `*ok` is false for
 * one that cannot be told. */
static GPDFSCENE_Result convert(const gpdfscene_ImageContext * context,
    const Space * space, const double * values, gpdfscene_Image * out,
    uint8_t * rgba, bool * ok) {
  gpdfscene_Paint_Kind kind = GPDFSCENE_PAINT_UNKNOWN;
  gpdfscene_Color_Use use = {0, false};
  double indexed[MOST_COMPONENTS];
  double rgb[3] = {0, 0, 0};
  GPDFSCENE_Result result;
  size_t i;

  if (space->table) {
    const size_t n = gpdfscene_space_components(space->space);
    double at = values[0] > 0 ? values[0] : 0;
    size_t index = at < space->high ? (size_t)(at + 0.5) : space->high;
    for (i = 0; i < n; i++) {
      double low, high;
      const size_t byte = index * n + i;
      gpdfscene_space_decode(space->space, i, 8, &low, &high);
      indexed[i] = low +
          (byte < space->table_length ? space->table[byte] : 0) / 255.0 *
              (high - low);
    }
    values = indexed;
  }
  result = gpdfscene_colors_convert(context->colors, space->space,
      context->resources, values, context->intent, rgb, &kind, &use);
  *ok = kind == GPDFSCENE_PAINT_COLOR || kind == GPDFSCENE_PAINT_NOTHING;
  out->cmyk |= use.cmyk;
  out->profile_bad |= use.profile_bad;
  for (i = 0; i < 3; i++) {
    rgba[i] = (uint8_t)(
        (rgb[i] > 0 ? (rgb[i] < 1 ? rgb[i] : 1) : 0) * 255 + 0.5);
  }
  rgba[3] = kind == GPDFSCENE_PAINT_NOTHING ? 0 : 255;
  return result;
}

/* A soft mask, an explicit mask or a color key (8.9.6, 11.6.5.3). */
typedef struct {
  Plane plane;     /* A mask image's; empty for a color key or none. */
  double decode[2];
  bool stencil;    /* Its samples are on or off. */
  bool matted;
  double matte[MOST_COMPONENTS];
  uint32_t key[2 * MOST_COMPONENTS];
  bool keyed;
} Mask;

static GPDFSCENE_Result mask_load(const gpdfscene_ImageContext * context,
    const GPDF_Object * dictionary, uint32_t components, Mask * mask,
    gpdfscene_Image * out) {
  const GPDF_Object * value = NULL;
  const GPDF_Object * object = NULL;
  GPDFSCENE_Result result = entry(context, dictionary, "SMask", NULL, &object);
  uint32_t bits = 0;
  bool ok = false;
  bool jpx_data = false;
  uint32_t i;

  if (result == GPDFSCENE_OK &&
      gpdf_object_type(object) != GPDF_OBJECT_STREAM) {
    result = entry(context, dictionary, "Mask", NULL, &object);
    if (result == GPDFSCENE_OK &&
        gpdf_object_type(object) == GPDF_OBJECT_ARRAY) {
      if (gpdf_array_count(object) == 2 * (size_t)components) {
        mask->keyed = true;
        for (i = 0; i < 2 * components && result == GPDFSCENE_OK; i++) {
          result = item(context, object, i, &value);
          mask->key[i] = (uint32_t)number_or(value, 0);
        }
      }
      return result;
    }
    /* One that does not say it is a stencil (8.9.6.3 has it be one) is read
     * as PDFium, Poppler and MuPDF read it: its gray is the alpha. */
    if (result == GPDFSCENE_OK) {
      result = entry(context, object, "ImageMask", NULL, &value);
      (void)gpdf_object_boolean(value, &mask->stencil);
    }
  }
  else {
    out->soft = true;
  }
  if (result != GPDFSCENE_OK ||
      gpdf_object_type(object) != GPDF_OBJECT_STREAM) {
    return result;
  }
  result = is_jpx(context, object, &jpx_data);
  if (result == GPDFSCENE_OK && jpx_data) {
    gpdfscene_Jpx jpx;
    result = jpx_load(context, object, 1, mask->stencil, 0, &jpx, &ok);
    if (result == GPDFSCENE_OK && ok) {
      jpx_plane(&mask->plane, &jpx, 1, jpx.samples);
      jpx.samples = NULL;
      out->damaged |= jpx.mismatched;
      bits = mask->stencil ? 1 : jpx.bits;
    }
    gpdfscene_jpx_clear(context, &jpx);
  }
  else if (result == GPDFSCENE_OK) {
    result = entry(context, object, "BitsPerComponent", NULL, &value);
    bits = mask->stencil ? 1 : (uint32_t)number_or(value, 0);
    if (result == GPDFSCENE_OK) {
      result = plane_load(
          context, object, object, NULL, 0, 1, bits, &mask->plane, &ok);
    }
  }
  if (result != GPDFSCENE_OK || !ok) {
    out->damaged = true;
    plane_clear(context, &mask->plane);
    return result;
  }
  if (jpx_data && !mask->stencil) {
    /* `Decode` is ignored (7.4.9). */
    mask->decode[0] = 0;
    mask->decode[1] = 1;
  }
  else {
    result = decode_of(context, object, NULL, 1, bits, mask->decode);
  }
  if (result == GPDFSCENE_OK && !mask->stencil) {
    result = entry(context, object, "Matte", NULL, &value);
    if (result == GPDFSCENE_OK && gpdf_array_count(value) == components) {
      const GPDF_Object * one = NULL;
      mask->matted = true;
      for (i = 0; i < components && result == GPDFSCENE_OK; i++) {
        result = item(context, value, i, &one);
        mask->matte[i] = number_or(one, 0);
      }
    }
  }
  return result;
}

static uint8_t mask_alpha(const Mask * mask, uint32_t x, uint32_t y) {
  const uint32_t raw = sample(&mask->plane, x, y, 0);
  double a;
  if (mask->stencil) {
    /* A sample of 0 marks, unless `Decode` turns it over. */
    return raw == (mask->decode[0] > mask->decode[1]) ? 255 : 0;
  }
  a = mask->decode[0] +
      raw / (double)((1u << mask->plane.bits) - 1u) *
          (mask->decode[1] - mask->decode[0]);
  return (uint8_t)((a > 0 ? (a < 1 ? a : 1) : 0) * 255 + 0.5);
}

/* The colors of `plane` under `mask`, into `raster`. */
static GPDFSCENE_Result paint_pixels(const gpdfscene_ImageContext * context,
    const Plane * plane, const Mask * mask, const Space * space,
    const double * decode, GIMG_Raster * raster, gpdfscene_Image * out,
    bool * ok) {
  const uint32_t width = gimg_raster_width(raster);
  const uint32_t height = gimg_raster_height(raster);
  const uint32_t n = plane->components;
  const double top = (double)((1u << plane->bits) - 1u);
  /* Samples that repeat are converted once. */
  const uint32_t key_bits = n * plane->bits + (mask->matted ? 8 : 0);
  Cached * cache = NULL;
  /* A color converted costs far more than one looked up, and a photograph has
   * many: the cache grows until it holds about a color for four pixels. */
  uint32_t cache_bits = LEAST_CACHE_BITS;
  while (cache_bits < MOST_CACHE_BITS &&
      (uint64_t)1 << (cache_bits + 2) < (uint64_t)width * height) {
    cache_bits++;
  }
  uint8_t * pixels = gimg_raster_pixels(raster);
  GPDFSCENE_Result result = GPDFSCENE_OK;
  uint32_t x, y, i;

  if (key_bits <= 64) {
    cache = context->allocator->calloc_fn(
        context->allocator->ctx, (size_t)1 << cache_bits, sizeof *cache);
    if (!cache) {
      return GPDFSCENE_ERR_OOM;
    }
  }
  *ok = true;
  for (y = 0; y < height && result == GPDFSCENE_OK && *ok; y++) {
    uint8_t * row = pixels + gimg_raster_stride_bytes(raster) * y;
    const uint32_t from_y = (uint32_t)((uint64_t)y * plane->height / height);
    for (x = 0; x < width; x++) {
      const uint32_t from_x = (uint32_t)((uint64_t)x * plane->width / width);
      uint32_t raw[MOST_COMPONENTS];
      uint8_t alpha = 255;
      uint64_t key = 0;
      Cached local;
      Cached * slot = &local;
      bool keyed = mask->keyed;

      for (i = 0; i < n; i++) {
        raw[i] = sample(plane, from_x, from_y, i);
        key = plane->bits < 64 ? key << plane->bits | raw[i] : raw[i];
        keyed = keyed && raw[i] >= mask->key[2 * i] &&
            raw[i] <= mask->key[2 * i + 1];
      }
      if (mask->plane.data) {
        alpha = mask_alpha(mask,
            (uint32_t)((uint64_t)x * mask->plane.width / width),
            (uint32_t)((uint64_t)y * mask->plane.height / height));
      }
      if (keyed) {
        alpha = 0;
      }
      local.used = 0;
      if (cache) {
        if (mask->matted) {
          key = key << 8 | alpha;
        }
        slot = &cache[(key * 0x9E3779B97F4A7C15u) >> (64 - cache_bits)];
      }
      if (!slot->used || slot->key != key) {
        double values[MOST_COMPONENTS];
        for (i = 0; i < n; i++) {
          values[i] = decode[2 * i] +
              raw[i] / top * (decode[2 * i + 1] - decode[2 * i]);
          if (mask->matted && alpha) {
            /* The color was blended with the matte by the mask (11.6.5.3). */
            values[i] = mask->matte[i] +
                (values[i] - mask->matte[i]) * 255.0 / alpha;
          }
        }
        result = convert(context, space, values, out, slot->rgba, ok);
        if (result != GPDFSCENE_OK || !*ok) {
          break;
        }
        slot->key = key;
        slot->used = 1;
      }
      memcpy(row + 4 * (size_t)x, slot->rgba, 3);
      row[4 * (size_t)x + 3] = slot->rgba[3] ? alpha : 0;
    }
  }
  if (cache) {
    context->allocator->free_fn(context->allocator->ctx, cache);
  }
  return result;
}

static GPDFSCENE_Result intern(const gpdfscene_ImageContext * context,
    GIMG_Raster * raster, gpdfscene_Image * out) {
  GSHSCENE_Image_Params params;
  GSHSCENE_Result result;
  memset(&params, 0, sizeof params);
  params.flags = out->stencil ? GSHSCENE_IMAGE_ALPHA_ONLY : 0;
  out->width = gimg_raster_width(raster);
  out->height = gimg_raster_height(raster);
  result = gshscene_store_intern_image_take(
      context->store, raster, &params, &out->image);
  if (result != GSHSCENE_OK) {
    gimg_raster_destroy(raster);
    out->image = NULL;
  }
  return result == GSHSCENE_ERR_OOM ? GPDFSCENE_ERR_OOM
      : result == GSHSCENE_ERR_LIMIT ? GPDFSCENE_ERR_LIMIT
                                     : GPDFSCENE_OK;
}

/* `count` numbers of the array `key` of `dictionary`, where it has them. */
static GPDFSCENE_Result array_of(const gpdfscene_ImageContext * context,
    const GPDF_Object * dictionary, const char * key, size_t count,
    double * out) {
  const GPDF_Object * array = NULL;
  const GPDF_Object * one = NULL;
  GPDFSCENE_Result result = entry(context, dictionary, key, NULL, &array);
  if (gpdf_array_count(array) != count) {
    return result;
  }
  for (size_t i = 0; i < count && result == GPDFSCENE_OK; i++) {
    result = item(context, array, i, &one);
    out[i] = number_or(one, out[i]);
  }
  return result;
}

/* Which space `space` is of those the data can be written in with, from the
 * image's `ColorSpace`.  `*ok` is false for any other, and `profile` is the
 * caller's to clear. */
static GPDFSCENE_Result original_space(const gpdfscene_ImageContext * context,
    const GPDF_Object * dictionary, const Space * space,
    gpdfscene_Original * out, GPDF_Decoded * profile, bool * ok) {
  *ok = true;
  if (space->table || !space->space) {
    *ok = false;
    return GPDFSCENE_OK;
  }
  if (space->space == gpdfscene_device_space(1)) {
    out->space = GPDFSCENE_ORIGINAL_GRAY;
    return GPDFSCENE_OK;
  }
  if (space->space == gpdfscene_device_space(3)) {
    out->space = GPDFSCENE_ORIGINAL_RGB;
    return GPDFSCENE_OK;
  }
  if (space->space == gpdfscene_device_space(4)) {
    out->space = GPDFSCENE_ORIGINAL_CMYK;
    return GPDFSCENE_OK;
  }
  /* A space named by the resources, or written in place. */
  const GPDF_Object * value = NULL;
  const GPDF_Object * part = NULL;
  GPDFSCENE_Result result =
      entry(context, dictionary, "ColorSpace", "CS", &value);
  if (result == GPDFSCENE_OK &&
      gpdf_object_type(value) == GPDF_OBJECT_NAME && context->resources) {
    const uint8_t * name = NULL;
    size_t length = 0;
    const GPDF_Object * spaces = NULL;
    result = entry(context, context->resources, "ColorSpace", NULL, &spaces);
    if (result == GPDFSCENE_OK && spaces &&
        gpdf_object_name(value, &name, &length) == GPDF_OK) {
      result = entry(context, spaces, (const char *)name, NULL, &value);
    }
  }
  *ok = false;
  if (result != GPDFSCENE_OK || gpdf_array_count(value) != 2) {
    return result;
  }
  const GPDF_Object * family = NULL;
  result = item(context, value, 0, &family);
  if (result == GPDFSCENE_OK) {
    result = item(context, value, 1, &part);
  }
  if (result != GPDFSCENE_OK) {
    return result;
  }
  if (is_name(family, "ICCBased")) {
    double range[8] = {0, 1, 0, 1, 0, 1, 0, 1};
    result = array_of(
        context, part, "Range", 2 * (size_t)out->components, range);
    for (uint32_t i = 0; i < 2 * out->components && i < 8; i++) {
      if (range[i] != (double)(i % 2)) {
        return result;
      }
    }
    if (result == GPDFSCENE_OK &&
        gpdf_object_type(part) == GPDF_OBJECT_STREAM) {
      const GPDF_Result read =
          gpdf_doc_stream_decode(context->doc, part, profile);
      if (read == GPDF_ERR_OOM) {
        return GPDFSCENE_ERR_OOM;
      }
      out->space = GPDFSCENE_ORIGINAL_ICC;
      *ok = read == GPDF_OK && profile->stopped == GPDF_FILTER_NONE &&
          profile->length;
    }
    return result;
  }
  const bool gray = is_name(family, "CalGray");
  if (!gray && !is_name(family, "CalRGB")) {
    return GPDFSCENE_OK;
  }
  out->space =
      gray ? GPDFSCENE_ORIGINAL_CAL_GRAY : GPDFSCENE_ORIGINAL_CAL_RGB;
  for (int i = 0; i < 3; i++) {
    out->white[i] = 1;
    out->gamma[i] = 1;
  }
  out->matrix[0] = out->matrix[4] = out->matrix[8] = 1;
  result = array_of(context, part, "WhitePoint", 3, out->white);
  if (result == GPDFSCENE_OK) {
    result = array_of(context, part, "BlackPoint", 3, out->black);
  }
  if (result == GPDFSCENE_OK && gray) {
    const GPDF_Object * gamma = NULL;
    result = entry(context, part, "Gamma", NULL, &gamma);
    out->gamma[0] = number_or(gamma, 1);
  }
  else if (result == GPDFSCENE_OK) {
    result = array_of(context, part, "Gamma", 3, out->gamma);
    if (result == GPDFSCENE_OK) {
      result = array_of(context, part, "Matrix", 9, out->matrix);
    }
  }
  *ok = result == GPDFSCENE_OK;
  return result;
}

/* Keep the data `image`'s samples came from, where a writer can put it in
 * another document and mean the same by it. */
static GPDFSCENE_Result keep_original(const gpdfscene_ImageContext * context,
    const GPDF_Object * object, const GPDF_Object * dictionary,
    const GPDF_Decoded * decoded, const Space * space, bool stated,
    const double * decode, uint32_t components,
    const GSHSCENE_Resource * image) {
  gpdfscene_Original original;
  memset(&original, 0, sizeof original);
  original.components = components;
  original.transform = -1;
  original.intent = (uint32_t)context->intent;
  GPDF_Decoded own;
  GPDF_Decoded profile;
  memset(&own, 0, sizeof own);
  memset(&profile, 0, sizeof profile);
  GPDFSCENE_Result result = GPDFSCENE_OK;
  bool ok = true;

  if (!decoded) { /* JPEG 2000, whose reader did not keep the bytes. */
    original.jpx = true;
    const GPDF_Result read =
        gpdf_doc_stream_decode(context->doc, object, &own);
    result = read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
    ok = read == GPDF_OK && own.stopped == GPDF_FILTER_JPX;
    decoded = &own;
  }
  else {
    ok = decoded->stopped == GPDF_FILTER_DCT;
    if (ok && decoded->parameters) {
      const GPDF_Object * value = NULL;
      result = entry(
          context, decoded->parameters, "ColorTransform", NULL, &value);
      const double transform = number_or(value, -1);
      original.transform = transform == 0 ? 0 : transform == 1 ? 1 : -1;
    }
  }
  if (result == GPDFSCENE_OK && ok) {
    if (original.jpx && !stated) {
      original.space = GPDFSCENE_ORIGINAL_STATED_BY_DATA;
      original.components = 0;
    }
    else {
      result = original_space(
          context, dictionary, space, &original, &profile, &ok);
    }
  }
  /* `Decode` is ignored for JPEG 2000 (7.4.9). */
  for (uint32_t i = 0; !original.jpx && i < 2 * components && i < 8; i++) {
    original.decode[i] = decode[i];
    original.decoded |= decode[i] != (double)(i % 2);
  }
  if (result == GPDFSCENE_OK && ok) {
    result = gpdfscene_originals_add(context->originals, image, &original,
        decoded->data, decoded->length, profile.data, profile.length);
  }
  gpdf_decoded_clear(&own, gpdf_doc_allocator(context->doc));
  gpdf_decoded_clear(&profile, gpdf_doc_allocator(context->doc));
  return result;
}

GPDFSCENE_Result gpdfscene_image_load(const gpdfscene_ImageContext * context,
    const GPDF_Object * object, const GPDF_Object * dictionary,
    const uint8_t * bytes, size_t length, gpdfscene_Image * out) {
  const GPDF_Object * value = NULL;
  const GIMG_Pixel_Format gray = GIMG_PIXEL_GRAY8;
  const GIMG_Pixel_Format rgba = GIMG_PIXEL_RGBA8;
  Plane plane;
  Mask mask;
  Space space;
  gpdfscene_Jpx jpx;
  bool jpx_data = false;
  int in_data = 0;
  double decode[2 * MOST_COMPONENTS];
  GIMG_Raster * raster = NULL;
  GPDFSCENE_Result result;
  bool stencil = false;
  bool ok = false;
  bool space_stated = false;
  uint32_t bits;
  uint32_t components = 1;
  uint32_t width, height, x, y;

  memset(out, 0, sizeof *out);
  memset(&plane, 0, sizeof plane);
  memset(&mask, 0, sizeof mask);
  memset(&space, 0, sizeof space);
  memset(&jpx, 0, sizeof jpx);
  if (object) {
    result = is_jpx(context, dictionary, &jpx_data);
    if (result != GPDFSCENE_OK) {
      return result;
    }
  }
  result = entry(context, dictionary, "ImageMask", "IM", &value);
  if (result != GPDFSCENE_OK) {
    return result;
  }
  (void)gpdf_object_boolean(value, &stencil);
  result = entry(context, dictionary, "Interpolate", "I", &value);
  if (result != GPDFSCENE_OK) {
    return result;
  }
  (void)gpdf_object_boolean(value, &out->interpolate);
  result = entry(context, dictionary, "BitsPerComponent", "BPC", &value);
  bits = stencil ? 1 : (uint32_t)number_or(value, 0);
  if (result == GPDFSCENE_OK && !stencil) {
    result = space_of(context, object, dictionary, &space);
    /* JPEG 2000 data says its own colors where the image names none. */
    space_stated = space.space != NULL;
    if (!space.space && !jpx_data) {
      return result;
    }
    components = !space.space ? 0
        : space.table ? 1
                      : (uint32_t)gpdfscene_space_components(space.space);
  }
  if (result == GPDFSCENE_OK && jpx_data) {
    result = entry(context, dictionary, "SMaskInData", NULL, &value);
    in_data = number_or(value, 0) == 1 ? 1 : number_or(value, 0) == 2 ? 2 : 0;
    if (result == GPDFSCENE_OK) {
      const bool raw = stencil ||
          (space.space && gpdfscene_space_indexed(space.space)) ||
          space.table;
      result = jpx_load(context, object, components, raw,
          stencil ? 0 : in_data, &jpx, &ok);
    }
    if (result == GPDFSCENE_OK && ok) {
      jpx_plane(&plane, &jpx, jpx.components, jpx.samples);
      jpx.samples = NULL;
      components = jpx.components;
      if (!space.space) {
        space.space = jpx.space;
      }
    }
  }
  else if (result == GPDFSCENE_OK) {
    result = plane_load(context, object, dictionary, bytes, length, components,
        bits, &plane, &ok);
  }
  if (result != GPDFSCENE_OK || !ok) {
    plane_clear(context, &plane);
    gpdfscene_jpx_clear(context, &jpx);
    return result;
  }
  out->damaged = jpx.mismatched || plane.short_of_rows ||
      plane.length < plane.stride * plane.height;
  out->stencil = stencil;
  if (jpx.opacity) {
    /* The data's own soft mask stands in place of `SMask` and `Mask`. */
    jpx_plane(&mask.plane, &jpx, 1, jpx.opacity);
    jpx.opacity = NULL;
    mask.decode[1] = 1;
    out->soft = true;
  }
  else if (!stencil && object) {
    result = mask_load(context, dictionary, components, &mask, out);
  }
  /* What was blended with a background is taken back out of it: the color
   * `Matte` names, or else samples of nothing. */
  const GPDF_Object * matte = NULL;
  if (result == GPDFSCENE_OK && jpx.premultiplied && mask.plane.data) {
    result = entry(context, dictionary, "Matte", NULL, &matte);
  }
  if (jpx.keyed && !mask.keyed && !mask.plane.data) {
    mask.keyed = true;
    memcpy(mask.key, jpx.key, sizeof mask.key);
  }
  width = plane.width;
  height = plane.height;
  if (mask.plane.data) {
    width = mask.plane.width > width ? mask.plane.width : width;
    height = mask.plane.height > height ? mask.plane.height : height;
    if ((uint64_t)width * height > context->most_pixels) {
      width = plane.width;
      height = plane.height;
    }
  }
  if (result == GPDFSCENE_OK &&
      gimg_raster_create(width, height, stencil ? &gray : &rgba,
          GIMG_RASTER_OWNED, NULL, 0, &raster) != GIMG_OK) {
    result = GPDFSCENE_ERR_OOM;
  }
  if (result == GPDFSCENE_OK && stencil) {
    result = decode_of(context, dictionary, NULL, 1, 1, decode);
    for (y = 0; y < height && result == GPDFSCENE_OK; y++) {
      uint8_t * row = (uint8_t *)gimg_raster_pixels(raster) +
          gimg_raster_stride_bytes(raster) * y;
      for (x = 0; x < width; x++) {
        row[x] =
            sample(&plane, x, y, 0) == (decode[0] > decode[1]) ? 255 : 0;
      }
    }
  }
  else if (result == GPDFSCENE_OK && jpx_data) {
    /* `Decode` is ignored (7.4.9). */
    const bool named = gpdf_array_count(matte) == components;
    uint32_t i;
    mask.matted = jpx.premultiplied && mask.plane.data;
    for (i = 0; i < components && result == GPDFSCENE_OK; i++) {
      if (jpx.decoded) {
        decode[2 * i] = jpx.decode[2 * i];
        decode[2 * i + 1] = jpx.decode[2 * i + 1];
      }
      else {
        gpdfscene_space_decode(space.space, i, plane.bits, &decode[2 * i],
            &decode[2 * i + 1]);
      }
      if (mask.matted) {
        const GPDF_Object * one = NULL;
        if (named) {
          result = item(context, matte, i, &one);
        }
        mask.matte[i] = number_or(one, decode[2 * i]);
      }
    }
    if (result == GPDFSCENE_OK) {
      result = paint_pixels(
          context, &plane, &mask, &space, decode, raster, out, &ok);
    }
  }
  else if (result == GPDFSCENE_OK) {
    result = decode_of(context, dictionary, space.table ? NULL : space.space,
        components, plane.bits, decode);
    if (space.table) {
      /* An index runs over the samples' own values. */
      const GPDF_Object * stated = NULL;
      if (result == GPDFSCENE_OK) {
        result = entry(context, dictionary, "Decode", "D", &stated);
      }
      if (gpdf_array_count(stated) != 2) {
        decode[1] = (double)((1u << plane.bits) - 1u);
      }
    }
    if (result == GPDFSCENE_OK) {
      result = paint_pixels(
          context, &plane, &mask, &space, decode, raster, out, &ok);
    }
  }
  /* Whether the samples are the data's own, so that it can stand for them. */
  const bool kept = context->originals && !mask.matted &&
      !out->profile_bad && plane.width == width && plane.height == height &&
      (jpx_data ? object && !in_data && !stencil && !jpx.mismatched
                : plane.decoded.stopped == GPDF_FILTER_DCT);
  if (result == GPDFSCENE_OK && ok) {
    result = intern(context, raster, out);
    raster = NULL; /* The store's now, or gone. */
    if (result == GPDFSCENE_OK && out->image && kept) {
      result = keep_original(context, object, dictionary,
          jpx_data ? NULL : &plane.decoded, &space, space_stated, decode,
          components, out->image);
      if (result != GPDFSCENE_OK) {
        gshscene_resource_release(out->image);
        out->image = NULL;
      }
    }
  }
  gimg_raster_destroy(raster);
  plane_clear(context, &plane);
  plane_clear(context, &mask.plane);
  gpdfscene_jpx_clear(context, &jpx);
  return result;
}
