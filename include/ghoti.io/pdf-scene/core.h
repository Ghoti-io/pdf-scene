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
 * @file core.h
 *
 * Result codes and the version this build reports.
 */

#ifndef GHOTI_IO_GPDFSCENE_CORE_H
#define GHOTI_IO_GPDFSCENE_CORE_H

#include <ghoti.io/pdf-scene/macros.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Result of an operation.
 *
 * Zero is success. ::GPDFSCENE_RESULT_COUNT closes the enum so that a test can
 * check the string table is complete. This is the vocabulary the Ghoti.io
 * libraries share, in their order.
 */
typedef enum {
  GPDFSCENE_OK = 0,          ///< Operation succeeded.
  GPDFSCENE_ERR_IO,          ///< A read or an operating-system call failed.
  GPDFSCENE_ERR_FORMAT,      ///< The input is not in a format this library handles.
  GPDFSCENE_ERR_UNSUPPORTED, ///< A feature this library does not implement.
  GPDFSCENE_ERR_LIMIT,       ///< A limit was exceeded; nothing is truncated instead.
  GPDFSCENE_ERR_CORRUPT,     ///< The format is right and the bytes are wrong.
  GPDFSCENE_ERR_OOM,         ///< The allocator returned NULL.
  GPDFSCENE_ERR_INVALID,     ///< A caller-supplied argument is wrong.
  GPDFSCENE_ERR_INTERNAL,    ///< The library's own invariant failed; a bug.
  GPDFSCENE_RESULT_COUNT     ///< Number of result codes; not itself one.
} GPDFSCENE_Result;

/**
 * @brief Convert a result code to a human-readable string.
 *
 * @param result The result code, including a value outside the enum.
 * @return A static description, never NULL; it must not be freed. Every code
 *         has its own, and a value outside the enum is "Unknown error".
 */
GPDFSCENE_API const char * gpdfscene_result_string(GPDFSCENE_Result result);

/**
 * @brief The version of the library that is linked.
 *
 * ::GPDFSCENE_VERSION_STRING is the version of the headers a program was compiled
 * against; this is the version of the library it runs with.
 *
 * @return A static string such as "1.2.3", never NULL.
 */
GPDFSCENE_API const char * gpdfscene_version_string(void);

/**
 * @brief The linked library's version, packed as ::GPDFSCENE_MAKE_VERSION.
 *
 * @return The packed version, which compares with `<` and `==`.
 */
GPDFSCENE_API unsigned gpdfscene_version_number(void);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GPDFSCENE_CORE_H
