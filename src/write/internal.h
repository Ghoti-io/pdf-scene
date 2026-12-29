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
 * Shared between the parts of the writer.
 */

#ifndef GHOTI_IO_GPDFSCENE_WRITE_INTERNAL_H
#define GHOTI_IO_GPDFSCENE_WRITE_INTERNAL_H

#include <ghoti.io/pdf-scene/macros.h>

#include <ghoti.io/pdf-scene/write.h>

#include <ghoti.io/pdf/assemble.h>
#include <ghoti.io/pdf/edit.h>
#include <ghoti.io/pdf/object.h>
#include <ghoti.io/shape-geometry/map.h>
#include <ghoti.io/shape-geometry/path.h>

/** Bytes of a content stream.  `failed` sticks. */
typedef struct {
  char * data;
  size_t length;
  size_t capacity;
  size_t limit;
  const GPDF_Allocator * allocator;
  GSHSCENE_Result failed;
} Gpdfw_Buffer;

void gpdfw_text(Gpdfw_Buffer * buffer, const char * text);
/** A number and a space, with at most `decimals` (up to 9) places. */
void gpdfw_number(Gpdfw_Buffer * buffer, double value, int decimals);
void gpdfw_free(Gpdfw_Buffer * buffer);
/** The six operands of a map, and ` cm`. */
void gpdfw_matrix(Gpdfw_Buffer * buffer, const GSHGEOM_Map * map);

/** A path of moves, lines, cubics and closes within `tolerance` of another. */
GSHSCENE_Result gpdfw_lower(const GPDF_Allocator * allocator,
    const GSHGEOM_Path * path, double tolerance, GSHGEOM_Path ** out);
/** A lowered path as operators, each point through `map` if not NULL. */
void gpdfw_path(
    Gpdfw_Buffer * buffer, const GSHGEOM_Path * path, const GSHGEOM_Map * map);

/** The growing document and what its pages share. */
typedef struct {
  const GPDF_Allocator * allocator;
  GPDF_Doc * doc;
  GPDF_Arena * arena;
  GPDF_Ref * pages;
  size_t page_count;
  size_t page_capacity;
} Gpdfw_Document;

GSHSCENE_Result gpdfw_result(GPDF_Result result);
GSHSCENE_Result gpdfw_document_init(
    Gpdfw_Document * document, const GPDF_Allocator * allocator);
void gpdfw_document_clear(Gpdfw_Document * document);
/** A dictionary of names to values, the keys given as text. */
GSHSCENE_Result gpdfw_dictionary(Gpdfw_Document * document,
    const char * const * keys, const GPDF_Object * const * values, size_t count,
    const GPDF_Object ** out);
GSHSCENE_Result gpdfw_name(
    Gpdfw_Document * document, const char * text, const GPDF_Object ** out);
GSHSCENE_Result gpdfw_box(Gpdfw_Document * document, double x0, double y0,
    double x1, double y1, const GPDF_Object ** out);
/** Add a page of `width` by `height` points with its content and resources. */
GSHSCENE_Result gpdfw_add_page(Gpdfw_Document * document, double width,
    double height, const void * content, size_t length,
    const GPDF_Object * resources, bool transparency);

/** How a sink is configured. */
typedef struct {
  double width;  ///< 0: the builder gives each page its size.
  double height;
  double tolerance;
  bool uncompressed;
  size_t max_content_bytes;
  Gpdfw_Document * document; ///< The builder's, or NULL for a file a render.
} Gpdfw_Config;

GSHSCENE_Result gpdfw_sink_create(const GPDF_Allocator * allocator,
    const GSHSCENE_Limits * limits, const Gpdfw_Config * config,
    GSHSCENE_Sink ** out, Gpdfw_Config ** out_config);

#endif // GHOTI_IO_GPDFSCENE_WRITE_INTERNAL_H
