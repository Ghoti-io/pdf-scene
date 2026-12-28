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
 * The page entry point.
 */

#include <ghoti.io/pdf-scene/macros.h>

#include <ghoti.io/pdf-scene/render.h>
#include <ghoti.io/pdf/page.h>

/* The two libraries number the codes they share alike, which is checked here.
 * One that pdf-scene does not have is a failure of this library's own. */
#define SAME_CODE(name)                                                        \
  _Static_assert((int)GPDF_##name == (int)GPDFSCENE_##name, #name)
SAME_CODE(ERR_IO);
SAME_CODE(ERR_FORMAT);
SAME_CODE(ERR_UNSUPPORTED);
SAME_CODE(ERR_LIMIT);
SAME_CODE(ERR_CORRUPT);
SAME_CODE(ERR_OOM);
SAME_CODE(ERR_INVALID);
SAME_CODE(ERR_INTERNAL);

static GPDFSCENE_Result from_pdf(GPDF_Result result) {
  return result < GPDF_ERR_MISMATCH ? (GPDFSCENE_Result)result
                                    : GPDFSCENE_ERR_INTERNAL;
}

GPDFSCENE_Result gpdfscene_render_page(
    GPDF_Doc * doc, size_t page, GSHSCENE_List * list) {
  if (!doc || !list) {
    return GPDFSCENE_ERR_INVALID;
  }
  GPDF_Page found;
  GPDF_Result result = gpdf_doc_page(doc, page, &found);
  if (result != GPDF_OK) {
    return from_pdf(result);
  }
  return GPDFSCENE_ERR_UNSUPPORTED;
}
