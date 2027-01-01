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
 * @file namespace.h
 *
 * Maps every public name of this library into its version namespace.
 *
 * Kept in one file rather than beside each declaration: a type rename has to be
 * in effect before any struct tag that uses the name.
 *
 * `make check-symbols` fails if an exported symbol is missing from this list.
 */

#ifndef GHOTI_IO_GPDFSCENE_NAMESPACE_H
#define GHOTI_IO_GPDFSCENE_NAMESPACE_H

#include <ghoti.io/pdf-scene/libver.h>

/// @cond HIDDEN_SYMBOLS

/* Public types. */
#define GPDFSCENE_Appearance_Options GHOTIIO_PDF_SCENE(GPDFSCENE_Appearance_Options)
#define GPDFSCENE_Appearance_Report GHOTIIO_PDF_SCENE(GPDFSCENE_Appearance_Report)
#define GPDFSCENE_Feature GHOTIIO_PDF_SCENE(GPDFSCENE_Feature)
#define GPDFSCENE_Function GHOTIIO_PDF_SCENE(GPDFSCENE_Function)
#define GPDFSCENE_Page_Report GHOTIIO_PDF_SCENE(GPDFSCENE_Page_Report)
#define GPDFSCENE_Result GHOTIIO_PDF_SCENE(GPDFSCENE_Result)
#define GPDFSCENE_Numbering GHOTIIO_PDF_SCENE(GPDFSCENE_Numbering)

/* Public functions. */
#define GPDFSCENE_Write_Options GHOTIIO_PDF_SCENE(GPDFSCENE_Write_Options)
#define GPDFSCENE_Writer GHOTIIO_PDF_SCENE(GPDFSCENE_Writer)
#define gpdfscene_sink_create GHOTIIO_PDF_SCENE(gpdfscene_sink_create)
#define GPDFSCENE_Originals GHOTIIO_PDF_SCENE(GPDFSCENE_Originals)
#define gpdfscene_originals_create                                             \
  GHOTIIO_PDF_SCENE(gpdfscene_originals_create)
#define gpdfscene_originals_destroy                                            \
  GHOTIIO_PDF_SCENE(gpdfscene_originals_destroy)
#define gpdfscene_originals_add GHOTIIO_PDF_SCENE(gpdfscene_originals_add)
#define gpdfscene_originals_find GHOTIIO_PDF_SCENE(gpdfscene_originals_find)
#define gpdfscene_writer_create GHOTIIO_PDF_SCENE(gpdfscene_writer_create)
#define gpdfscene_writer_destroy GHOTIIO_PDF_SCENE(gpdfscene_writer_destroy)
#define gpdfscene_writer_add_page GHOTIIO_PDF_SCENE(gpdfscene_writer_add_page)
#define gpdfscene_writer_document GHOTIIO_PDF_SCENE(gpdfscene_writer_document)
#define gpdfscene_writer_save GHOTIIO_PDF_SCENE(gpdfscene_writer_save)
#define gpdfscene_writer_flattened GHOTIIO_PDF_SCENE(gpdfscene_writer_flattened)
#define gpdfscene_writer_refusal GHOTIIO_PDF_SCENE(gpdfscene_writer_refusal)
#define gpdfscene_writer_add_link GHOTIIO_PDF_SCENE(gpdfscene_writer_add_link)
#define gpdfscene_writer_set_destinations                                      \
  GHOTIIO_PDF_SCENE(gpdfscene_writer_set_destinations)
#define gpdfscene_writer_set_outline GHOTIIO_PDF_SCENE(gpdfscene_writer_set_outline)
#define gpdfscene_writer_set_structure GHOTIIO_PDF_SCENE(gpdfscene_writer_set_structure)
#define gpdfw_text GHOTIIO_PDF_SCENE(gpdfw_text)
#define gpdfw_number GHOTIIO_PDF_SCENE(gpdfw_number)
#define gpdfw_free GHOTIIO_PDF_SCENE(gpdfw_free)
#define gpdfw_matrix GHOTIIO_PDF_SCENE(gpdfw_matrix)
#define gpdfw_lower GHOTIIO_PDF_SCENE(gpdfw_lower)
#define gpdfw_path GHOTIIO_PDF_SCENE(gpdfw_path)
#define gpdfw_result GHOTIIO_PDF_SCENE(gpdfw_result)
#define gpdfw_document_init GHOTIIO_PDF_SCENE(gpdfw_document_init)
#define gpdfw_document_clear GHOTIIO_PDF_SCENE(gpdfw_document_clear)
#define gpdfw_dictionary GHOTIIO_PDF_SCENE(gpdfw_dictionary)
#define gpdfw_name GHOTIIO_PDF_SCENE(gpdfw_name)
#define gpdfw_box GHOTIIO_PDF_SCENE(gpdfw_box)
#define gpdfw_add_page GHOTIIO_PDF_SCENE(gpdfw_add_page)
#define gpdfw_sink_create GHOTIIO_PDF_SCENE(gpdfw_sink_create)
#define gpdfscene_make_appearances GHOTIIO_PDF_SCENE(gpdfscene_make_appearances)
#define gpdfscene_feature_string GHOTIIO_PDF_SCENE(gpdfscene_feature_string)
#define gpdfscene_report_complete GHOTIIO_PDF_SCENE(gpdfscene_report_complete)
#define gpdfscene_page_size GHOTIIO_PDF_SCENE(gpdfscene_page_size)
#define gpdfscene_text_free GHOTIIO_PDF_SCENE(gpdfscene_text_free)
#define gpdfscene_layout_free GHOTIIO_PDF_SCENE(gpdfscene_layout_free)
#define gpdfscene_layout_offset_at GHOTIIO_PDF_SCENE(gpdfscene_layout_offset_at)
#define gpdfscene_layout_quads GHOTIIO_PDF_SCENE(gpdfscene_layout_quads)
#define gpdfscene_layout_find GHOTIIO_PDF_SCENE(gpdfscene_layout_find)
#define gpdfscene_layout_utf8 GHOTIIO_PDF_SCENE(gpdfscene_layout_utf8)
#define gpdfscene_layout_items GHOTIIO_PDF_SCENE(gpdfscene_layout_items)
#define gpdfscene_layout_lines GHOTIIO_PDF_SCENE(gpdfscene_layout_lines)
#define gpdfscene_text_layout GHOTIIO_PDF_SCENE(gpdfscene_text_layout)
#define gpdfscene_text_characters GHOTIIO_PDF_SCENE(gpdfscene_text_characters)
#define gpdfscene_text_glyphs GHOTIIO_PDF_SCENE(gpdfscene_text_glyphs)
#define gpdfscene_extract_text GHOTIIO_PDF_SCENE(gpdfscene_extract_text)
#define gpdfscene_operator_at GHOTIIO_PDF_SCENE(gpdfscene_operator_at)
#define gpdfscene_function_approximated GHOTIIO_PDF_SCENE(gpdfscene_function_approximated)
#define gpdfscene_function_evaluate GHOTIIO_PDF_SCENE(gpdfscene_function_evaluate)
#define gpdfscene_function_free GHOTIIO_PDF_SCENE(gpdfscene_function_free)
#define gpdfscene_function_inputs GHOTIIO_PDF_SCENE(gpdfscene_function_inputs)
#define gpdfscene_function_load GHOTIIO_PDF_SCENE(gpdfscene_function_load)
#define gpdfscene_function_outputs GHOTIIO_PDF_SCENE(gpdfscene_function_outputs)
#define gpdfscene_check GHOTIIO_PDF_SCENE(gpdfscene_check)
#define gpdfscene_font_facts GHOTIIO_PDF_SCENE(gpdfscene_font_facts)
#define gpdfscene_font_subset GHOTIIO_PDF_SCENE(gpdfscene_font_subset)
#define gpdfscene_seen_page GHOTIIO_PDF_SCENE(gpdfscene_seen_page)
#define gpdfscene_render_page GHOTIIO_PDF_SCENE(gpdfscene_render_page)
#define gpdfscene_result_string GHOTIIO_PDF_SCENE(gpdfscene_result_string)
#define gpdfscene_version_number GHOTIIO_PDF_SCENE(gpdfscene_version_number)
#define gpdfscene_version_string GHOTIIO_PDF_SCENE(gpdfscene_version_string)

/// @endcond

#endif // GHOTI_IO_GPDFSCENE_NAMESPACE_H
