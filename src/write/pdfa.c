/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io PDF Scene.
 *
 * Ghoti.io PDF Scene is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 3, as
 * published by the Free Software Foundation.
 *
 * Ghoti.io PDF Scene is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE. See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received copies of the GNU General Public License and the GNU
 * Lesser General Public License along with Ghoti.io PDF Scene. If not, see
 * <https://www.gnu.org/licenses/>.
 */

/*
 * What PDF/A (ISO 19005) asks of the document as a whole: the identification in
 * its metadata, and an output intent saying what its device colors mean.
 */

#include "internal.h"
#include <ghoti.io/color/color.h>
#include <ghoti.io/color/icc.h>
#include <ghoti.io/pdf/edit.h>
#include <ghoti.io/pdf/metadata.h>
#include <string.h>

/* The profile of sRGB, which the writer's device RGB and gray are. */
static GSHSCENE_Result profile(Gpdfw_Document * document, GPDF_Ref * out) {
  GCOL_Color_Info info;
  gcol_color_info_default(&info);
  (void)gcol_color_info_set_gamut(&info, GCOL_PRIMARIES_SRGB);
  info.transfer = GCOL_TRANSFER_SRGB;
  void * bytes = NULL;
  size_t size = 0;
  const GCOL_Result made = gcol_icc_write(
      document->allocator, &info, GCOL_ICC_WRITE_EMBEDDED, &bytes, &size);
  if (made != GCOL_OK) {
    return made == GCOL_ERR_OOM ? GSHSCENE_ERR_OOM : GSHSCENE_ERR_INTERNAL;
  }
  static const char * const keys[1] = {"N"};
  const GPDF_Object * values[1] = {0};
  const GPDF_Object * dictionary = NULL;
  const GPDF_Object * stream = NULL;
  GSHSCENE_Result result = gpdfw_result(
      gpdf_object_new_integer(document->arena, 3, &values[0]));
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, keys, values, 1, &dictionary);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_stream(
        document->arena, dictionary, bytes, size, &stream));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_doc_add(document->doc, stream, out));
  }
  gcol_icc_bytes_free(document->allocator, bytes);
  return result;
}

static GSHSCENE_Result output_intent(Gpdfw_Document * document) {
  GPDF_Ref destination = {0, 0};
  GPDF_Ref catalog = {0, 0};
  static const char * const keys[4] = {
      "Type", "S", "OutputConditionIdentifier", "DestOutputProfile"};
  const GPDF_Object * values[4] = {0};
  const GPDF_Object * intent = NULL;
  const GPDF_Object * array = NULL;
  GSHSCENE_Result result = profile(document, &destination);
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "OutputIntent", &values[0]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "GTS_PDFA1", &values[1]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_text_string(document, "sRGB", &values[2]);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_new_reference(
        document->arena, destination, &values[3]));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_dictionary(document, keys, values, 4, &intent);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(
        gpdf_object_new_array(document->arena, &intent, 1, &array));
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_object_reference(
        gpdf_dictionary_find(gpdf_doc_trailer(document->doc), "Root"),
        &catalog));
  }
  if (result == GSHSCENE_OK) {
    static const char * const names[1] = {"OutputIntents"};
    result = gpdfw_put(document, catalog, names, &array, 1);
  }
  return result;
}

/* PDF/A-4 and PDF/UA-2 are of PDF 2.0, and have no information dictionary. */
GSHSCENE_Result gpdfw_pdf_2(Gpdfw_Document * document) {
  static const char * const names[1] = {"Version"};
  const GPDF_Object * version = NULL;
  GPDF_Ref catalog;
  GSHSCENE_Result result = gpdfw_result(gpdf_object_reference(
      gpdf_dictionary_find(gpdf_doc_trailer(document->doc), "Root"),
      &catalog));
  if (result == GSHSCENE_OK) {
    result = gpdfw_name(document, "2.0", &version);
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_put(document, catalog, names, &version, 1);
  }
  if (result == GSHSCENE_OK &&
      gpdf_dictionary_find(gpdf_doc_trailer(document->doc), "Info")) {
    result = gpdfw_result(gpdf_doc_set_info(document->doc, NULL));
  }
  return result;
}

GSHSCENE_Result gpdfw_pdfa_finish(Gpdfw_Document * document) {
  if (document->intended) {
    return GSHSCENE_OK;
  }
  GSHSCENE_Result result = output_intent(document);
  if (result == GSHSCENE_OK) {
    static const struct {
      int part;
      char level;
    } claims[GPDFSCENE_CONFORMANCE_COUNT] = {
        [GPDFSCENE_CONFORMANCE_PDFA_2B] = {2, 'B'},
        [GPDFSCENE_CONFORMANCE_PDFA_2U] = {2, 'U'},
        [GPDFSCENE_CONFORMANCE_PDFA_2A] = {2, 'A'},
        [GPDFSCENE_CONFORMANCE_PDFA_3A] = {3, 'A'},
        [GPDFSCENE_CONFORMANCE_PDFA_3B] = {3, 'B'},
        [GPDFSCENE_CONFORMANCE_PDFA_3U] = {3, 'U'},
        [GPDFSCENE_CONFORMANCE_PDFA_4] = {4, 0},
    };
    result = gpdfw_result(gpdf_doc_set_pdfa(document->doc,
        claims[document->conformance].part,
        claims[document->conformance].level));
  }
  if (result == GSHSCENE_OK &&
      document->conformance == GPDFSCENE_CONFORMANCE_PDFA_4) {
    result = gpdfw_pdf_2(document);
  }
  document->intended = result == GSHSCENE_OK;
  return result;
}
