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
 * @file operators.h
 *
 * Every operator of a content stream, in one table: its operands, and what is
 * done with it.
 */

#ifndef GHOTI_IO_GPDFSCENE_SRC_RENDER_OPERATORS_H
#define GHOTI_IO_GPDFSCENE_SRC_RENDER_OPERATORS_H

#include <ghoti.io/pdf-scene/macros.h>

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct gpdfscene_Interpreter gpdfscene_Interpreter;

typedef struct gpdfscene_Operator {
  const char * name;
  /* The operands: `n` a number, `N` a name, `a` an array, `s` a string, `?`
   * anything.  "*" is for any number of operands of any kind. */
  const char * operands;
  /* What is done, in words, for the documentation. */
  const char * what;
} gpdfscene_Operator;

/* The table entry at `index`, or NULL past the last. */
const gpdfscene_Operator * gpdfscene_operator_at(size_t index);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GPDFSCENE_SRC_RENDER_OPERATORS_H
