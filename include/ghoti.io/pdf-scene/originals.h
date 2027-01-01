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

/**
 * @file
 * @brief The compressed bytes of images read from a document, kept so that a
 * writer can put them in another as they were.
 *
 * A display list holds an image's samples.  Writing those again without loss
 * makes a file several times the size of the JPEG they came from.  A caller that
 * gives the same ::GPDFSCENE_Originals to gpdfscene_render_page() and to a
 * writer has each such JPEG written as it was read.
 *
 * One is kept for a JPEG or JPEG 2000 image whose own colors are in a space a
 * writer can name again: gray, RGB or CMYK of the device, `ICCBased`,
 * `CalGray` or `CalRGB`.  A soft or stencil mask does not prevent it; a
 * `Matte` does, as does a mask of another size, an indexed or tint space, and
 * `SMaskInData`.  Every other image is written from its samples, as it is
 * without this.  A writer asked for a conformance level uses only a gray or
 * RGB JPEG of the device.
 *
 * An object is not thread safe.  It holds a reference to each image it has
 * bytes for, and a copy of the bytes, until it is destroyed.
 */

#ifndef GHOTI_IO_GPDFSCENE_ORIGINALS_H
#define GHOTI_IO_GPDFSCENE_ORIGINALS_H

#include <ghoti.io/pdf-scene/macros.h>

#include <ghoti.io/pdf-scene/core.h>
#include <ghoti.io/pdf/object.h>

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Kept image bytes. */
typedef struct GPDFSCENE_Originals GPDFSCENE_Originals;

/**
 * @brief Make an empty set.
 *
 * @param allocator Where its memory comes from, or NULL for the default.
 * @param out Receives it; free it with gpdfscene_originals_destroy().
 * @return ::GPDFSCENE_OK, ::GPDFSCENE_ERR_INVALID or ::GPDFSCENE_ERR_OOM.
 */
GPDFSCENE_API GPDFSCENE_Result gpdfscene_originals_create(
    const GPDF_Allocator * allocator, GPDFSCENE_Originals ** out);

/** @brief Free the set and release its images.  NULL is ignored. */
GPDFSCENE_API void gpdfscene_originals_destroy(GPDFSCENE_Originals * originals);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GPDFSCENE_ORIGINALS_H
