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
 *
 * The document the writer builds: its pages and the builder calls.
 */

#include "internal.h"

#include <stdio.h>
#include <string.h>

GSHSCENE_Result gpdfw_result(GPDF_Result result) {
  switch (result) {
  case GPDF_OK:
    return GSHSCENE_OK;
  case GPDF_ERR_OOM:
    return GSHSCENE_ERR_OOM;
  case GPDF_ERR_IO:
    return GSHSCENE_ERR_IO;
  case GPDF_ERR_LIMIT:
    return GSHSCENE_ERR_LIMIT;
  default:
    return GSHSCENE_ERR_INTERNAL;
  }
}

GSHSCENE_Result gpdfw_document_init(
    Gpdfw_Document * document, const GPDF_Allocator * allocator) {
  memset(document, 0, sizeof *document);
  document->allocator = allocator;
  GPDF_Result result = gpdf_doc_create(allocator, &document->doc);
  if (result == GPDF_OK) {
    result = gpdf_arena_create(allocator, &document->arena);
  }
  if (result != GPDF_OK) {
    gpdfw_document_clear(document);
  }
  return gpdfw_result(result);
}

void gpdfw_document_clear(Gpdfw_Document * document) {
  gpdfw_fonts_clear(document);
  gpdfw_structure_clear(document);
  gpdf_arena_destroy(document->arena);
  gpdf_doc_free(document->doc);
  if (document->profiles) {
    document->allocator->free_fn(
        document->allocator->ctx, document->profiles);
  }
  if (document->pages) {
    document->allocator->free_fn(document->allocator->ctx, document->pages);
  }
  if (document->names) {
    document->allocator->free_fn(document->allocator->ctx, document->names);
  }
  memset(document, 0, sizeof *document);
}

GSHSCENE_Result gpdfw_name(
    Gpdfw_Document * document, const char * text, const GPDF_Object ** out) {
  return gpdfw_result(
      gpdf_object_new_name(document->arena, text, strlen(text), out));
}

GSHSCENE_Result gpdfw_dictionary(Gpdfw_Document * document,
    const char * const * keys, const GPDF_Object * const * values, size_t count,
    const GPDF_Object ** out) {
  const GPDF_Object ** names = document->allocator->malloc_fn(
      document->allocator->ctx, (count ? count : 1) * sizeof *names);
  if (!names) {
    return GSHSCENE_ERR_OOM;
  }
  GSHSCENE_Result result = GSHSCENE_OK;
  for (size_t i = 0; i < count && result == GSHSCENE_OK; i++) {
    result = gpdfw_name(document, keys[i], &names[i]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_dictionary(
        document->arena, names, values, count, out));
  }
  document->allocator->free_fn(document->allocator->ctx, names);
  return result;
}

GSHSCENE_Result gpdfw_box(Gpdfw_Document * document, double x0, double y0,
    double x1, double y1, const GPDF_Object ** out) {
  const double values[4] = {x0, y0, x1, y1};
  const GPDF_Object * items[4];
  for (int i = 0; i < 4; i++) {
    GPDF_Result result =
        gpdf_object_new_real(document->arena, values[i], &items[i]);
    if (result != GPDF_OK) {
      return gpdfw_result(result);
    }
  }
  return gpdfw_result(gpdf_object_new_array(document->arena, items, 4, out));
}

/* The reference of the page tree's root, which gpdf_doc_create() made. */
static GSHSCENE_Result tree_root(Gpdfw_Document * document, GPDF_Ref * out) {
  const GPDF_Object * catalog = NULL;
  GPDF_Result result = gpdf_doc_dictionary_get(
      document->doc, gpdf_doc_trailer(document->doc), "Root", &catalog);
  if (result != GPDF_OK) {
    return gpdfw_result(result);
  }
  return gpdfw_result(gpdf_object_reference(
      gpdf_dictionary_find(catalog, "Pages"), out));
}

GSHSCENE_Result gpdfw_put(Gpdfw_Document * document, GPDF_Ref ref,
    const char * const * names, const GPDF_Object * const * values,
    size_t count) {
  const GPDF_Object * named = NULL;
  const GPDF_Object * held = NULL;
  GSHSCENE_Result result = gpdfw_result(
      gpdf_object_new_reference(document->arena, ref, &named));
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_doc_get(document->doc, named, &held));
  }
  if (result != GSHSCENE_OK) {
    return result;
  }
  const size_t before = gpdf_dictionary_count(held);
  const GPDF_Allocator * a = document->allocator;
  const GPDF_Object ** keys =
      a->malloc_fn(a->ctx, 2 * (before + count) * sizeof *keys);
  if (!keys) {
    return GSHSCENE_ERR_OOM;
  }
  const GPDF_Object ** entries = keys + before + count;
  size_t used = 0;
  for (size_t i = 0; i < before; i++) {
    const GPDF_Object * key = gpdf_dictionary_key(held, i);
    const uint8_t * name = NULL;
    size_t length = 0;
    bool replaced = false;
    gpdf_object_name(key, &name, &length);
    for (size_t k = 0; k < count; k++) {
      replaced = replaced ||
          (length == strlen(names[k]) && !memcmp(name, names[k], length));
    }
    if (!replaced) {
      keys[used] = key;
      entries[used++] = gpdf_dictionary_value(held, i);
    }
  }
  for (size_t k = 0; k < count && result == GSHSCENE_OK; k++) {
    entries[used] = values[k];
    result = gpdfw_name(document, names[k], &keys[used++]);
  }
  const GPDF_Object * written = NULL;
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_dictionary(
        document->arena, keys, entries, used, &written));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_doc_set(document->doc, ref, written));
  }
  a->free_fn(a->ctx, keys);
  return result;
}

static GSHSCENE_Result write_tree(
    Gpdfw_Document * document, GPDF_Ref root, size_t count) {
  const GPDF_Object ** kids = document->allocator->malloc_fn(
      document->allocator->ctx, count * sizeof *kids);
  if (!kids) {
    return GSHSCENE_ERR_OOM;
  }
  GSHSCENE_Result result = GSHSCENE_OK;
  for (size_t i = 0; i < count && result == GSHSCENE_OK; i++) {
    result = gpdfw_result(gpdf_object_new_reference(
        document->arena, document->pages[i], &kids[i]));
  }
  const GPDF_Object * values[3] = {0};
  static const char * const keys[3] = {"Type", "Kids", "Count"};
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "Pages", &values[0]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_array(document->arena, kids, count, &values[1]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_integer(
        document->arena, (int64_t)count, &values[2]));
  }
  const GPDF_Object * tree = NULL;
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, keys, values, 3, &tree);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_doc_set(document->doc, root, tree));
  }
  document->allocator->free_fn(document->allocator->ctx, kids);
  return result;
}

GSHSCENE_Result gpdfw_add_page(Gpdfw_Document * document, double width,
    double height, const void * content, size_t length,
    const GPDF_Object * resources, bool transparency, int64_t struct_parents) {
  if (document->page_count == document->page_capacity) {
    size_t capacity =
        document->page_capacity ? document->page_capacity * 2 : 8;
    GPDF_Ref * grown = document->allocator->realloc_fn(
        document->allocator->ctx, document->pages, capacity * sizeof *grown);
    if (!grown) {
      return GSHSCENE_ERR_OOM;
    }
    document->pages = grown;
    document->page_capacity = capacity;
  }

  const GPDF_Object * values[8] = {0};
  const char * keys[8] = {
      "Type", "Parent", "MediaBox", "Contents", "Resources", "Group"};
  GPDF_Ref root;
  GSHSCENE_Result result = tree_root(document, &root);

  const GPDF_Object * empty = NULL;
  const GPDF_Object * stream = NULL;
  GPDF_Ref contents;
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, NULL, NULL, 0, &empty);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_stream(
        document->arena, empty, content, length, &stream));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_doc_add(document->doc, stream, &contents));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "Page", &values[0]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_reference(document->arena, root, &values[1]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_box(document, 0, 0, width, height, &values[2]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_reference(document->arena, contents, &values[3]));
  }
  values[4] = resources;
  if (result == GSHSCENE_OK && transparency) {
    static const char * const group_keys[2] = {"S", "CS"};
    const GPDF_Object * group[2] = {0};
    result = gpdfw_name(document, "Transparency", &group[0]);
    if (result == GSHSCENE_OK) {
      result = gpdfw_name(document, "DeviceRGB", &group[1]);
    }
    if (result == GSHSCENE_OK) {
      result = gpdfw_dictionary(document, group_keys, group, 2, &values[5]);
    }
  }
  size_t used = transparency ? 6 : 5;
  if (result == GSHSCENE_OK && struct_parents >= 0) {
    keys[used] = "StructParents";
    result = gpdfw_result(gpdf_object_new_integer(
        document->arena, struct_parents, &values[used++]));
    if (result == GSHSCENE_OK) {
      /* The tab order of a tagged page is the structure's. */
      keys[used] = "Tabs";
      result = gpdfw_name(document, "S", &values[used++]);
    }
  }
  const GPDF_Object * page = NULL;
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, keys, values, used, &page);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_doc_add(
        document->doc, page, &document->pages[document->page_count]));
  }
  if (result == GSHSCENE_OK) {
    result = write_tree(document, root, document->page_count + 1);
  }
  if (result == GSHSCENE_OK) {
    document->page_count++;
  }
  return result;
}

struct GPDFSCENE_Writer {
  GPDF_Allocator allocator;
  Gpdfw_Document document;
  GSHSCENE_Sink * sink;
  Gpdfw_Config * config;
  uint32_t unit; /* Of the caller's lengths. */
  bool flatten;
  size_t * flattened; /* The pages written as pictures. */
  size_t flattened_count;
  size_t seen_through; /* The first page that uses transparency, from 1. */
  char why[64];
};

static GPDFSCENE_Result scene_result(GSHSCENE_Result result) {
  switch (result) {
  case GSHSCENE_OK:
    return GPDFSCENE_OK;
  case GSHSCENE_ERR_OOM:
    return GPDFSCENE_ERR_OOM;
  case GSHSCENE_ERR_IO:
    return GPDFSCENE_ERR_IO;
  case GSHSCENE_ERR_LIMIT:
    return GPDFSCENE_ERR_LIMIT;
  case GSHSCENE_ERR_INVALID:
    return GPDFSCENE_ERR_INVALID;
  case GSHSCENE_ERR_UNSUPPORTED:
  case GSHSCENE_ERR_REFUSED:
    return GPDFSCENE_ERR_UNSUPPORTED;
  default:
    return GPDFSCENE_ERR_INTERNAL;
  }
}

static bool options_valid(const GPDFSCENE_Write_Options * options) {
  return !options ||
      ((options->tolerance == 0.0 ||
           (options->tolerance >= 0x1p-14 && options->tolerance <= 16.0)) &&
          (options->fallback_resolution == 0.0 ||
              (options->fallback_resolution >= 1.0 &&
                  options->fallback_resolution <= 2400.0)) &&
          options->unit < GSHSCENE_UNIT_COUNT &&
          options->conformance < GPDFSCENE_CONFORMANCE_COUNT &&
          options->pdfua_part <= 2 && options->compression_level <= 9 &&
          (!options->flatten_transparency ||
              !gpdfw_part_one(options->conformance) || options->fallback) &&
          (!options->pdfua_part || options->accessible));
}

static void configure(
    Gpdfw_Config * config, const GPDFSCENE_Write_Options * options) {
  memset(config, 0, sizeof *config);
  config->tolerance = options && options->tolerance != 0.0
      ? options->tolerance
      : GPDFSCENE_WRITE_TOLERANCE;
  config->uncompressed = options && options->uncompressed;
  config->max_content_bytes = options && options->max_content_bytes
      ? options->max_content_bytes
      : (size_t)256 * 1024 * 1024;
  if (options) {
    config->fallback = options->fallback;
    config->fallback_context = options->fallback_context;
    config->originals = options->originals;
    config->compression_level = (int)options->compression_level;
  }
  config->fallback_resolution =
      options && options->fallback_resolution != 0.0
      ? options->fallback_resolution
      : GPDFSCENE_FALLBACK_RESOLUTION;
}

static bool size_valid(double size) {
  return size > 0.0 && size <= 1.0e7;
}

GPDFSCENE_Result gpdfscene_sink_create(const GPDF_Allocator * allocator,
    const GSHSCENE_Limits * limits, double width, double height,
    const GPDFSCENE_Write_Options * options, GSHSCENE_Sink ** out) {
  if (!out || !size_valid(width) || !size_valid(height) ||
      !options_valid(options)) {
    return GPDFSCENE_ERR_INVALID;
  }
  Gpdfw_Config config;
  configure(&config, options);
  config.width = width;
  config.height = height;
  if (!allocator) {
    allocator = gpdf_allocator_default();
  }
  return scene_result(
      gpdfw_sink_create(allocator, limits, &config, out, NULL));
}

GPDFSCENE_Result gpdfscene_writer_create(const GPDF_Allocator * allocator,
    const GPDFSCENE_Write_Options * options, GPDFSCENE_Writer ** out) {
  if (!out || !options_valid(options)) {
    return GPDFSCENE_ERR_INVALID;
  }
  if (!allocator) {
    allocator = gpdf_allocator_default();
  }
  GPDFSCENE_Writer * writer =
      allocator->calloc_fn(allocator->ctx, 1, sizeof *writer);
  if (!writer) {
    return GPDFSCENE_ERR_OOM;
  }
  writer->allocator = *allocator;
  writer->unit = options && options->unit ? options->unit
                                          : (uint32_t)GSHSCENE_UNIT_POINT;
  GSHSCENE_Result result =
      gpdfw_document_init(&writer->document, &writer->allocator);
  if (result == GSHSCENE_OK) {
    Gpdfw_Config config;
    configure(&config, options);
    config.document = &writer->document;
    writer->document.conformance = options ? options->conformance : 0;
    writer->document.accessible = options && options->accessible;
    writer->document.ua2 = options && options->pdfua_part == 2;
    writer->document.require_glyphs = options && options->require_glyphs;
    writer->flatten = options && options->flatten_transparency;
    writer->document.originals = config.originals;
    result = gpdfw_sink_create(
        &writer->allocator, NULL, &config, &writer->sink, &writer->config);
  }
  if (result != GSHSCENE_OK) {
    gpdfscene_writer_destroy(writer);
    return scene_result(result);
  }
  *out = writer;
  return GPDFSCENE_OK;
}

void gpdfscene_writer_destroy(GPDFSCENE_Writer * writer) {
  if (!writer) {
    return;
  }
  GPDF_Allocator allocator = writer->allocator;
  if (writer->sink) {
    gshscene_sink_destroy(writer->sink);
  }
  gpdfw_document_clear(&writer->document);
  allocator.free_fn(allocator.ctx, writer->flattened);
  allocator.free_fn(allocator.ctx, writer);
}

/* The target's stream writer: a builder's render hands nothing to it. */
static GSHSCENE_Result discard(void * context, const void * bytes, size_t n) {
  (void)context;
  (void)bytes;
  (void)n;
  return GSHSCENE_OK;
}

/* Whether the page of `request`, written as it is, would use transparency:
 * it is written into a document that is then thrown away. */
static GSHSCENE_Result probe(GPDFSCENE_Writer * writer,
    GSHSCENE_Render_Request * request, bool * seen) {
  Gpdfw_Document document;
  GSHSCENE_Sink * sink = NULL;
  Gpdfw_Config * config = NULL;
  GSHSCENE_Report * report = NULL;
  *seen = false;
  GSHSCENE_Result result =
      gpdfw_document_init(&document, &writer->allocator);
  if (result != GSHSCENE_OK) {
    return result;
  }
  document.conformance = writer->document.conformance;
  Gpdfw_Config copy = *writer->config;
  copy.document = &document;
  copy.picture = false;
  result = gpdfw_sink_create(&writer->allocator, NULL, &copy, &sink, &config);
  if (result == GSHSCENE_OK) {
    result = gshscene_report_create(&writer->allocator, NULL, &report);
  }
  if (result == GSHSCENE_OK) {
    GSHSCENE_Render_Request trial = *request;
    trial.report = report;
    trial.flags &= ~(uint32_t)GSHSCENE_RENDER_STRICT;
    result = gshscene_sink_render(sink, &trial);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_page_seen_through(&document, seen);
  }
  gshscene_report_destroy(report);
  if (sink) {
    gshscene_sink_destroy(sink);
  }
  gpdfw_document_clear(&document);
  return result;
}

size_t gpdfscene_writer_flattened(
    const GPDFSCENE_Writer * writer, const size_t ** pages) {
  if (pages) {
    *pages = writer ? writer->flattened : NULL;
  }
  return writer ? writer->flattened_count : 0;
}

GPDFSCENE_Result gpdfscene_writer_add_page(GPDFSCENE_Writer * writer,
    const GSHSCENE_List * list, double width, double height, uint32_t flags,
    GSHSCENE_Report * report) {
  if (!writer || !list || !size_valid(width) || !size_valid(height) ||
      (flags & ~(uint32_t)GSHSCENE_RENDER_STRICT)) {
    return GPDFSCENE_ERR_INVALID;
  }
  if (writer->document.conformance) {
    /* PDF/A-2 holds a page's sides to 3 to 14400 units. */
    const double scale = gpdfw_points_per_unit(writer->unit);
    if (width * scale < 3 || width * scale > 14400 || height * scale < 3 ||
        height * scale > 14400) {
      return GPDFSCENE_ERR_LIMIT;
    }
  }
  GSHSCENE_Report * own = NULL;
  if (!report) {
    GSHSCENE_Result made =
        gshscene_report_create(&writer->allocator, NULL, &own);
    if (made != GSHSCENE_OK) {
      return scene_result(made);
    }
    report = own;
  }
  const bool part_one = gpdfw_part_one(writer->document.conformance);
  GSHSCENE_Writer stream = {discard, NULL};
  GSHSCENE_Target target;
  memset(&target, 0, sizeof target);
  target.kind = GSHSCENE_TARGET_STREAM;
  target.surface = &stream;
  target.unit = writer->unit;
  GSHSCENE_Render_Request request;
  memset(&request, 0, sizeof request);
  request.list = list;
  request.target = &target;
  request.report = report;
  request.flags = flags;
  writer->config->width = width;
  writer->config->height = height;
  const size_t streams = gpdfw_structure_streams(&writer->document);
  const bool missing = writer->document.missing_glyph;
  const bool private_text = writer->document.private_text;
  GSHSCENE_Result result = GSHSCENE_OK;
  writer->config->picture = false;
  if (part_one && writer->flatten) {
    result = probe(writer, &request, &writer->config->picture);
    /* A page is marked as flattened only with room to record it. */
    if (result == GSHSCENE_OK && writer->config->picture) {
      size_t * grown = writer->allocator.realloc_fn(writer->allocator.ctx,
          writer->flattened,
          (writer->flattened_count + 1) * sizeof *grown);
      if (grown) {
        writer->flattened = grown;
      }
      else {
        result = GSHSCENE_ERR_OOM;
      }
    }
  }
  if (result == GSHSCENE_OK) {
    result = gshscene_sink_render(writer->sink, &request);
  }
  if (result == GSHSCENE_OK && writer->config->picture) {
    writer->flattened[writer->flattened_count++] =
        writer->document.page_count - 1;
  }
  else if (result == GSHSCENE_OK && part_one && !writer->seen_through) {
    bool seen = false;
    result = gpdfw_page_seen_through(&writer->document, &seen);
    if (seen) {
      writer->seen_through = writer->document.page_count;
    }
  }
  if (result != GSHSCENE_OK) {
    writer->document.missing_glyph = missing;
    writer->document.private_text = private_text;
    gpdfw_structure_truncate(&writer->document, streams);
  }
  gshscene_report_destroy(own);
  return scene_result(result);
}

GPDF_Doc * gpdfscene_writer_document(GPDFSCENE_Writer * writer) {
  return writer && gpdfw_fonts_finish(&writer->document) == GSHSCENE_OK &&
          gpdfw_structure_finish(&writer->document) == GSHSCENE_OK
      ? writer->document.doc
      : NULL;
}

GPDFSCENE_Result gpdfscene_writer_add_link(
    GPDFSCENE_Writer * writer, const GPDFSCENE_Link * link) {
  if (!writer || !link) {
    return GPDFSCENE_ERR_INVALID;
  }
  const double scale = gpdfw_points_per_unit(writer->unit);
  GPDFSCENE_Link points = *link;
  points.x *= scale;
  points.y *= scale;
  points.width *= scale;
  points.height *= scale;
  points.to_x *= scale;
  points.to_y *= scale;
  writer->document.refusal = NULL;
  return scene_result(gpdfw_add_link(&writer->document, &points));
}

GPDFSCENE_Result gpdfscene_writer_set_outline(GPDFSCENE_Writer * writer,
    const GPDFSCENE_Outline_Item * items, size_t count) {
  if (!writer) {
    return GPDFSCENE_ERR_INVALID;
  }
  const double scale = gpdfw_points_per_unit(writer->unit);
  GPDFSCENE_Outline_Item * points = NULL;
  /* A count that is refused anyway is not copied. */
  if (scale != 1 && items && count && count <= (size_t)1 << 20) {
    points = writer->allocator.malloc_fn(
        writer->allocator.ctx, count * sizeof *points);
    if (!points) {
      return GPDFSCENE_ERR_OOM;
    }
    for (size_t i = 0; i < count; i++) {
      points[i] = items[i];
      points[i].y *= scale;
    }
  }
  writer->document.refusal = NULL;
  const GSHSCENE_Result result =
      gpdfw_set_outline(&writer->document, points ? points : items, count);
  writer->allocator.free_fn(writer->allocator.ctx, points);
  return scene_result(result);
}

GPDFSCENE_Result gpdfscene_writer_set_destinations(GPDFSCENE_Writer * writer,
    const GPDFSCENE_Destination_Name * names, size_t count) {
  if (!writer) {
    return GPDFSCENE_ERR_INVALID;
  }
  const double scale = gpdfw_points_per_unit(writer->unit);
  GPDFSCENE_Destination_Name * points = NULL;
  /* A count that is refused anyway is not copied. */
  if (scale != 1 && names && count && count <= (size_t)1 << 20) {
    points = writer->allocator.malloc_fn(
        writer->allocator.ctx, count * sizeof *points);
    if (!points) {
      return GPDFSCENE_ERR_OOM;
    }
    for (size_t i = 0; i < count; i++) {
      points[i] = names[i];
      points[i].x = names[i].x * scale;
      points[i].y = names[i].y * scale;
    }
  }
  writer->document.refusal = NULL;
  const GSHSCENE_Result result = gpdfw_set_destinations(
      &writer->document, points ? points : names, count);
  writer->allocator.free_fn(writer->allocator.ctx, points);
  return scene_result(result);
}

GPDFSCENE_Result gpdfscene_writer_set_structure(GPDFSCENE_Writer * writer,
    const GPDFSCENE_Element * elements, size_t count, const char * language) {
  if (!writer) {
    return GPDFSCENE_ERR_INVALID;
  }
  writer->document.refusal = NULL;
  return scene_result(
      gpdfw_structure_set(&writer->document, elements, count, language));
}

const char * gpdfscene_writer_refusal(const GPDFSCENE_Writer * writer) {
  return writer ? writer->document.refusal : NULL;
}

GPDFSCENE_Result gpdfscene_writer_save(GPDFSCENE_Writer * writer,
    const GPDF_SaveOptions * options, GPDF_Write write, void * context) {
  if (!writer || !write) {
    return GPDFSCENE_ERR_INVALID;
  }
  GPDF_SaveOptions defaults;
  memset(&defaults, 0, sizeof defaults);
  defaults.mode = GPDF_SAVE_REWRITE;
  defaults.compress_streams = !writer->config->uncompressed;
  defaults.compression_level = writer->config->compression_level;
  defaults.structure = writer->config->uncompressed ? GPDF_STRUCTURE_TABLE
                                                    : GPDF_STRUCTURE_AUTO;
  const uint32_t conformance = writer->document.conformance;
  const bool accessible = writer->document.accessible;
  const bool tagged = conformance == GPDFSCENE_CONFORMANCE_PDFA_2A ||
      conformance == GPDFSCENE_CONFORMANCE_PDFA_3A ||
      conformance == GPDFSCENE_CONFORMANCE_PDFA_1A;
  const bool text = tagged || conformance == GPDFSCENE_CONFORMANCE_PDFA_2U ||
      conformance == GPDFSCENE_CONFORMANCE_PDFA_3U;
  const bool encrypting =
      options && options->encryption == GPDF_ENCRYPTION_SET;
  const char * why = NULL;
  if (conformance && encrypting) {
    why = "PDF/A: the document is encrypted";
  }
  else if (gpdfw_part_one(conformance) && options &&
      options->structure == GPDF_STRUCTURE_STREAMS) {
    why = "PDF/A-1: object streams are not allowed";
  }
  else if (accessible && encrypting &&
      !(options->encrypt &&
          (options->encrypt->permissions & GPDF_PERMIT_ACCESSIBILITY))) {
    why = "PDF/UA: the encryption does not permit accessibility";
  }
  else if (accessible && !writer->document.ua2 &&
      conformance == GPDFSCENE_CONFORMANCE_PDFA_4) {
    why = "PDF/UA-1 is of PDF 1.7, and PDF/A-4 of PDF 2.0";
  }
  else if (tagged && !gpdfw_structure_has_language(&writer->document)) {
    why = "PDF/A level A: the document has no structure and language";
  }
  else if (tagged && gpdfw_fonts_private(&writer->document)) {
    why = "PDF/A level A: text in a private use area";
  }
  else if (writer->document.ua2 &&
      (writer->document.private_text ||
          gpdfw_fonts_private(&writer->document))) {
    why = "PDF/UA-2: text in a private use area";
  }
  else if ((accessible || text) && gpdfw_fonts_unmapped(&writer->document)) {
    why = "a glyph has no text to map it to";
  }
  else if (writer->document.require_glyphs &&
      writer->document.missing_glyph) {
    why = "a font lacks a glyph the text asks for";
  }
  writer->document.refusal = why;
  if (why) {
    return GPDFSCENE_ERR_UNSUPPORTED;
  }
  if (writer->document.ua2) {
    const GSHSCENE_Result held = gpdfw_ua_content(&writer->document);
    if (held != GSHSCENE_OK) {
      return scene_result(held);
    }
  }
  GSHSCENE_Result fonts = gpdfw_fonts_finish(&writer->document);
  if (fonts == GSHSCENE_OK) {
    fonts = gpdfw_structure_finish(&writer->document);
  }
  if (fonts == GSHSCENE_OK && conformance) {
    fonts = gpdfw_pdfa_finish(&writer->document);
  }
  if (fonts == GSHSCENE_OK && accessible) {
    fonts = gpdfw_ua_finish(&writer->document);
  }
  if (fonts == GSHSCENE_OK && conformance) {
    fonts = gpdfw_pdfa_hold(&writer->document, &why);
  }
  if (fonts != GSHSCENE_OK) {
    return scene_result(fonts);
  }
  /* Say which page, where it is transparency that stops the save. */
  if (why && writer->seen_through && strstr(why, "transparency")) {
    snprintf(writer->why, sizeof writer->why,
        "PDF/A-1: page %zu uses transparency", writer->seen_through);
    why = writer->why;
  }
  if ((writer->document.refusal = why)) {
    return GPDFSCENE_ERR_UNSUPPORTED;
  }
  GPDF_Result result = gpdf_doc_save(
      writer->document.doc, options ? options : &defaults, write, context);
  switch (result) {
  case GPDF_ERR_INVALID:
    return GPDFSCENE_ERR_INVALID;
  case GPDF_ERR_UNSUPPORTED:
    return GPDFSCENE_ERR_UNSUPPORTED;
  default:
    return scene_result(gpdfw_result(result));
  }
}
