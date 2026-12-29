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
 * @file function.h
 * The functions of a PDF (ISO 32000-1 7.10): sampled, exponential, stitched
 * and calculator, as color spaces and shadings use them.
 *
 * All arithmetic is the math library's, so a function gives the same bits on
 * every host.  A calculator function has no loop and is held to a bounded
 * program and stack; nothing in a file is run.
 */

#ifndef GHOTI_IO_GPDFSCENE_FUNCTION_H
#define GHOTI_IO_GPDFSCENE_FUNCTION_H

#include <ghoti.io/pdf-scene/core.h>
#include <ghoti.io/pdf-scene/macros.h>
#include <ghoti.io/pdf/allocator.h>
#include <ghoti.io/pdf/doc.h>
#include <ghoti.io/pdf/object.h>

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** The most values into or out of a function, as many as a space has
 * colorants. */
#define GPDFSCENE_FUNCTION_VALUES 32
/** The most inputs of a sampled function, whose cost doubles with each. */
#define GPDFSCENE_SAMPLED_INPUTS 8

/** A function read from a document; it keeps nothing of the document's. */
typedef struct GPDFSCENE_Function GPDFSCENE_Function;

/**
 * Read a function: a dictionary or stream of one of the four types, or an
 * array of functions of as many inputs and one output each, whose outputs are
 * taken together.
 *
 * @param doc The document the object is of.
 * @param object The function, or a reference to it.
 * @param allocator The allocator the document was loaded with, which also
 *   holds the function; NULL for the default.
 * @param out Receives it; release with gpdfscene_function_free().
 * @return ::GPDFSCENE_OK; ::GPDFSCENE_ERR_CORRUPT for what is no function;
 *   ::GPDFSCENE_ERR_UNSUPPORTED for a type that is not one of the four;
 *   ::GPDFSCENE_ERR_LIMIT; ::GPDFSCENE_ERR_OOM; ::GPDFSCENE_ERR_INVALID; or
 *   an error of reading the document.
 */
GPDFSCENE_API GPDFSCENE_Result gpdfscene_function_load(GPDF_Doc * doc,
    const GPDF_Object * object, const GPDF_Allocator * allocator,
    GPDFSCENE_Function ** out);

/** Release a function; NULL is nothing. */
GPDFSCENE_API void gpdfscene_function_free(GPDFSCENE_Function * function);

/** How many values it takes. */
GPDFSCENE_API size_t gpdfscene_function_inputs(
    const GPDFSCENE_Function * function);

/** How many it gives. */
GPDFSCENE_API size_t gpdfscene_function_outputs(
    const GPDFSCENE_Function * function);

/**
 * Whether its values are not exactly what the file asks for: a sampled
 * function of order 3, whose cubic spline the specification does not define,
 * is interpolated linearly, as the readers in use do.
 */
GPDFSCENE_API bool gpdfscene_function_approximated(
    const GPDFSCENE_Function * function);

/**
 * The value of a function.  Inputs are brought into its domain first, and
 * outputs into its range.
 *
 * @param function The function.
 * @param in As many values as it takes.
 * @param out Receives as many as it gives.
 * @return ::GPDFSCENE_OK; ::GPDFSCENE_ERR_CORRUPT where it has no value there:
 *   a calculator that divides by zero, takes the wrong types or leaves too
 *   few, or a power that is not a real number; ::GPDFSCENE_ERR_INVALID.
 */
GPDFSCENE_API GPDFSCENE_Result gpdfscene_function_evaluate(
    const GPDFSCENE_Function * function, const double * in, double * out);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GPDFSCENE_FUNCTION_H
