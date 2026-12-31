/**
 * @file
 *
 * A `JPXDecode` image's samples (ISO 32000-1 7.4.9 and Table 89).
 *
 * SPDX-License-Identifier: LGPL-3.0-only
 * Copyright (C) 2026 Corey Pennycuff
 */

#ifndef GHOTI_IO_GPDFSCENE_JPX_INTERNAL_H
#define GHOTI_IO_GPDFSCENE_JPX_INTERNAL_H

#include "image.h"
#include <ghoti.io/pdf-scene/macros.h>

typedef struct gpdfscene_Jpx {
  uint32_t width;
  uint32_t height;
  uint32_t components;
  uint32_t bits; /* 8 or 16, big-endian. */
  uint8_t * samples; /* width x height x components, interleaved. */
  uint8_t * opacity; /* width x height at `bits`, or NULL. */
  bool premultiplied; /* The samples are blended with a background. */
  /* Where the PDF names no color space: the file's, or a device space.  NULL
   * where one was asked for, or none can be told. */
  const gpdfscene_Space * space;
  gpdfscene_Space * owned; /* A space made for this image. */
  double decode[6];        /* For a space whose `decoded` is set. */
  bool decoded;
  bool keyed; /* The file's transparent color, as samples. */
  uint32_t key[2 * GPDFSCENE_MOST_COMPONENTS];
  bool mismatched; /* The data's size is not the dictionary's. */
} gpdfscene_Jpx;

/**
 * Read `data`, a JP2 or JPX file or a bare codestream.
 *
 * `wanted` is the number of components of the PDF's color space, or 0 where
 * the PDF names none.  With `raw` the samples are the file's own numbers, for
 * an index, a stencil or a mask, and otherwise they are stretched to the full
 * range of their 8 or 16 bits.  `in_data` is `SMaskInData`.  `*ok` is false
 * for data that is not read.
 */
GPDFSCENE_Result gpdfscene_jpx_load(const gpdfscene_ImageContext * context,
    const uint8_t * data, size_t length, uint32_t wanted, bool raw,
    int in_data, gpdfscene_Jpx * out, bool * ok);

void gpdfscene_jpx_clear(
    const gpdfscene_ImageContext * context, gpdfscene_Jpx * jpx);

#endif // GHOTI_IO_GPDFSCENE_JPX_INTERNAL_H
