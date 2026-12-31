/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io PDF Scene.
 *
 * Ghoti.io PDF Scene is free software: you can redistribute it and/or modify it under
 * the terms of the GNU Lesser General Public License version 3 as published by
 * the Free Software Foundation.
 *
 * Ghoti.io PDF Scene is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 * FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public License for more
 * details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 * A CMap: how a composite font's string is cut into codes, and which CID each
 * code is (ISO 32000-1 9.7.5 and Adobe Technical Note 5099).
 */

#ifndef GHOTI_IO_GPDFSCENE_CMAP_INTERNAL_H
#define GHOTI_IO_GPDFSCENE_CMAP_INTERNAL_H

#include <ghoti.io/pdf-scene/macros.h>

#include <ghoti.io/pdf-scene/core.h>
#include <ghoti.io/pdf/doc.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct gpdfscene_Cmap gpdfscene_Cmap;

/** The predefined CMaps, as data/cmaps.bin holds them; `data` is NULL where
 * the caller gave none. */
typedef struct gpdfscene_Pack {
  const uint8_t * data;
  size_t size;
} gpdfscene_Pack;

/**
 * Read a font's `/Encoding`: the name of a predefined CMap, or a CMap stream.
 * `*out` is NULL, with success, for a CMap this cannot read: a name that is
 * neither an identity nor in `pack`, or a damaged one.
 */
GPDFSCENE_Result gpdfscene_cmap_load(GPDF_Doc * doc,
    const GPDF_Allocator * allocator, const GPDF_Object * encoding,
    const gpdfscene_Pack * pack, gpdfscene_Cmap ** out);

/** Parse a CMap program.  As gpdfscene_cmap_load(). */
GPDFSCENE_Result gpdfscene_cmap_parse(const GPDF_Allocator * allocator,
    const uint8_t * data, size_t length, const gpdfscene_Pack * pack,
    gpdfscene_Cmap ** out);

/** The predefined CMap of this name.  As gpdfscene_cmap_load(). */
GPDFSCENE_Result gpdfscene_cmap_named(const GPDF_Allocator * allocator,
    const gpdfscene_Pack * pack, const uint8_t * name, size_t length,
    gpdfscene_Cmap ** out);

/**
 * Take the code at `*at` of `bytes`, moving past it.
 *
 * @param at Less than `length`; more on return.
 * @param width Receives how many bytes the code has.
 * @return The code's CID; 0 where it has none.
 */
uint32_t gpdfscene_cmap_next(const gpdfscene_Cmap * cmap,
    const uint8_t * bytes, size_t length, size_t * at, unsigned * width);

/** Whether these `length` bytes, 1 to 4, are a code of one of the CMap's
 * spaces. */
bool gpdfscene_cmap_in_space(
    const gpdfscene_Cmap * cmap, const uint8_t * bytes, unsigned length);

/**
 * The codes the CMap gives CIDs, as ranges that do not overlap, in the order
 * of their widths and codes.
 *
 * @return False past the last range.
 */
bool gpdfscene_cmap_range(const gpdfscene_Cmap * cmap, size_t index,
    uint32_t * low, uint32_t * high, unsigned * width);

/** Whether the CMap writes downwards. */
bool gpdfscene_cmap_vertical(const gpdfscene_Cmap * cmap);

/** A `/ToUnicode` CMap: the characters of each code. */
typedef struct gpdfscene_ToUnicode gpdfscene_ToUnicode;

/** The most characters one code is given. */
#define GPDFSCENE_MOST_CHARACTERS 16

/** The map from a character collection's CIDs to Unicode, such as
 * `Adobe-Japan1-UCS2`, out of `pack`; `*out` is NULL where it has none. */
GPDFSCENE_Result gpdfscene_collection_load(const GPDF_Allocator * allocator,
    const gpdfscene_Pack * pack, const char * name,
    gpdfscene_ToUnicode ** out);

/** Parse a ToUnicode program.  `*out` is NULL, with success, for one that
 * maps nothing. */
GPDFSCENE_Result gpdfscene_tounicode_parse(const GPDF_Allocator * allocator,
    const uint8_t * data, size_t length, gpdfscene_ToUnicode ** out);

/** The characters of `code` into `out`, which has room for
 * ::GPDFSCENE_MOST_CHARACTERS; 0 where the map says nothing of it. */
size_t gpdfscene_tounicode_lookup(
    const gpdfscene_ToUnicode * map, uint32_t code, uint32_t * out);

void gpdfscene_tounicode_destroy(
    const GPDF_Allocator * allocator, gpdfscene_ToUnicode * map);

void gpdfscene_cmap_destroy(
    const GPDF_Allocator * allocator, gpdfscene_Cmap * cmap);

#endif // GHOTI_IO_GPDFSCENE_CMAP_INTERNAL_H
