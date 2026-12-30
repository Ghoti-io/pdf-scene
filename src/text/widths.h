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
 * The advance widths of the standard 14 text fonts, for a file that names one
 * and states none (ISO 32000-1 9.6.2.2).
 */

#ifndef GHOTI_IO_GPDFSCENE_WIDTHS_INTERNAL_H
#define GHOTI_IO_GPDFSCENE_WIDTHS_INTERNAL_H

#include <ghoti.io/pdf-scene/macros.h>

#include <stddef.h>
#include <stdint.h>

/** Which of Helvetica, Times and Courier a `BaseFont` names, or -1. */
int gpdfscene_standard_font(const uint8_t * name, size_t length);

/** The width of `character` in that font, in thousandths; 0 where the font
 * has no such character. */
uint16_t gpdfscene_standard_width(int font, uint32_t character);

#endif // GHOTI_IO_GPDFSCENE_WIDTHS_INTERNAL_H
