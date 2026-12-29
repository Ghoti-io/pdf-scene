/* SPDX-License-Identifier: LGPL-3.0-only */
/*
 * Ghoti.io pdf-scene
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This library is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3.
 *
 * This library is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public License
 * for more details.
 */

/**
 * @file
 * A page's text as laid out, shared by what orders it and what searches it.
 */

#ifndef GHOTI_IO_GPDFSCENE_EXTRACT_LAYOUT_H
#define GHOTI_IO_GPDFSCENE_EXTRACT_LAYOUT_H

#include "extract.h"

#include <ghoti.io/pdf-scene/macros.h>

struct GPDFSCENE_Layout {
  const GPDF_Allocator * allocator;
  const GPDFSCENE_Text * text;
  GPDFSCENE_Layout_Line * lines;
  size_t line_count;
  GPDFSCENE_Layout_Item * items;
  size_t item_count;
  char * utf8;
  size_t utf8_length;
};

#endif
