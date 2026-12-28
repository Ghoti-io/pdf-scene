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
 *
 * Result strings.
 */

#include <ghoti.io/pdf-scene/macros.h>

#include <ghoti.io/pdf-scene/core.h>

const char * gpdfscene_result_string(GPDFSCENE_Result result) {
  switch (result) {
  case GPDFSCENE_OK:
    return "No error";
  case GPDFSCENE_ERR_IO:
    return "I/O error";
  case GPDFSCENE_ERR_FORMAT:
    return "Invalid format";
  case GPDFSCENE_ERR_UNSUPPORTED:
    return "Unsupported feature";
  case GPDFSCENE_ERR_LIMIT:
    return "Limit exceeded";
  case GPDFSCENE_ERR_CORRUPT:
    return "Corrupt data";
  case GPDFSCENE_ERR_OOM:
    return "Out of memory";
  case GPDFSCENE_ERR_INVALID:
    return "Invalid argument";
  case GPDFSCENE_ERR_INTERNAL:
    return "Internal error";
  case GPDFSCENE_RESULT_COUNT:
    break;
  }
  return "Unknown error";
}
