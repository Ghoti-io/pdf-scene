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
  /* Part 1 knows profiles of version 2 only. */
  const uint32_t flags = gpdfw_part_one(document->conformance)
      ? GCOL_ICC_WRITE_EMBEDDED | GCOL_ICC_WRITE_V2
      : GCOL_ICC_WRITE_EMBEDDED;
  GCOL_Color_Info info;
  gcol_color_info_default(&info);
  (void)gcol_color_info_set_gamut(&info, GCOL_PRIMARIES_SRGB);
  info.transfer = GCOL_TRANSFER_SRGB;
  void * bytes = NULL;
  size_t size = 0;
  const GCOL_Result made = gcol_icc_write(
      document->allocator, &info, flags, &bytes, &size);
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
        [GPDFSCENE_CONFORMANCE_PDFA_1A] = {1, 'A'},
        [GPDFSCENE_CONFORMANCE_PDFA_1B] = {1, 'B'},
    };
    result = gpdfw_result(gpdf_doc_set_pdfa(document->doc,
        claims[document->conformance].part,
        claims[document->conformance].level));
  }
  if (result == GSHSCENE_OK &&
      document->conformance == GPDFSCENE_CONFORMANCE_PDFA_4) {
    result = gpdfw_pdf_2(document);
  }
  if (result == GSHSCENE_OK && gpdfw_part_one(document->conformance)) {
    result = gpdfw_result(gpdf_doc_set_header_version(document->doc, 1, 4));
  }
  document->intended = result == GSHSCENE_OK;
  return result;
}

/* The limits of PDF 1.4, which part 1 holds a file to (ISO 32000-1, Annex C
 * of PDF 1.4's edition; parts 2 and 3 keep the depth of saved states). */
enum {
  MOST_SAVED = 28,
  MOST_REAL = 32767,
  MOST_ENTRIES = 8191,
  MOST_KEYS = 4095,
  MOST_NAME = 127,
  MOST_STRING = 65535,
  MOST_NESTED = 64
};

static const char * const BEYOND = "PDF/A-1: a number beyond 32767";
static const char * const SEEN_THROUGH = "PDF/A-1: the pages use transparency";

static bool is_name(const GPDF_Object * object, const char * name) {
  const uint8_t * bytes = NULL;
  size_t length = 0;
  return gpdf_object_name(object, &bytes, &length) == GPDF_OK &&
      length == strlen(name) && !memcmp(bytes, name, length);
}

static bool white(uint8_t c) {
  return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || !c;
}

static bool delimiter(uint8_t c) {
  return white(c) || c == '(' || c == ')' || c == '<' || c == '>' ||
      c == '[' || c == ']' || c == '/' || c == '%';
}

/* The saves of the graphics state and, for part 1, the numbers of a content
 * stream the writer made, whose strings are passed over. */
static const char * content_limits(
    const uint8_t * bytes, size_t length, bool one) {
  unsigned saved = 0;
  size_t at = 0;
  while (at < length) {
    const uint8_t c = bytes[at];
    if (c == '(') {
      unsigned open = 1;
      for (at++; at < length && open; at++) {
        if (bytes[at] == '\\') {
          at++;
        }
        else {
          open += bytes[at] == '(';
          open -= bytes[at] == ')';
        }
      }
    }
    else if (c == '<' && at + 1 < length && bytes[at + 1] != '<') {
      while (at < length && bytes[at] != '>') {
        at++;
      }
      at++;
    }
    else if (c == '/') {
      for (at++; at < length && !delimiter(bytes[at]); at++) {
      }
    }
    else if (delimiter(c)) {
      at++;
    }
    else {
      size_t end = at;
      while (end < length && !delimiter(bytes[end])) {
        end++;
      }
      if (end - at == 1 && c == 'q') {
        if (++saved > MOST_SAVED) {
          return "PDF/A: the graphics state is saved more than 28 deep";
        }
      }
      else if (end - at == 1 && c == 'Q') {
        saved -= saved > 0;
      }
      else if (one && (c == '-' || c == '.' || (c >= '0' && c <= '9'))) {
        double whole = 0;
        for (size_t i = at + (c == '-'); i < end && bytes[i] != '.'; i++) {
          whole = 10 * whole + (bytes[i] - '0');
        }
        if (whole > MOST_REAL) {
          return BEYOND;
        }
      }
      at = end;
    }
  }
  return NULL;
}

/* What part 1 does not allow in an object or anything direct in it. */
static const char * part_one(const GPDF_Object * object, unsigned depth) {
  const uint8_t * bytes = NULL;
  size_t length = 0;
  double number = 0;
  if (depth > MOST_NESTED) {
    return NULL;
  }
  switch (gpdf_object_type(object)) {
  case GPDF_OBJECT_REAL:
    return gpdf_object_number(object, &number) == GPDF_OK &&
            (number > MOST_REAL || number < -MOST_REAL)
        ? BEYOND
        : NULL;
  case GPDF_OBJECT_STRING:
    return gpdf_object_string(object, &bytes, &length) == GPDF_OK &&
            length > MOST_STRING
        ? "PDF/A-1: a string of more than 65535 bytes"
        : NULL;
  case GPDF_OBJECT_NAME:
    return gpdf_object_name(object, &bytes, &length) == GPDF_OK &&
            length > MOST_NAME
        ? "PDF/A-1: a name of more than 127 bytes"
        : NULL;
  case GPDF_OBJECT_ARRAY:
    if (gpdf_array_count(object) > MOST_ENTRIES) {
      return "PDF/A-1: an array of more than 8191 entries";
    }
    for (size_t i = 0; i < gpdf_array_count(object); i++) {
      const char * why = part_one(gpdf_array_get(object, i), depth + 1);
      if (why) {
        return why;
      }
    }
    return NULL;
  case GPDF_OBJECT_STREAM:
    return part_one(gpdf_stream_dictionary(object), depth + 1);
  case GPDF_OBJECT_DICTIONARY:
    break;
  default:
    return NULL;
  }
  if (gpdf_dictionary_count(object) > MOST_KEYS) {
    return "PDF/A-1: a dictionary of more than 4095 entries";
  }
  const GPDF_Object * mask = gpdf_dictionary_find(object, "SMask");
  const GPDF_Object * blend = gpdf_dictionary_find(object, "BM");
  if ((mask && !is_name(mask, "None")) ||
      (blend && !is_name(blend, "Normal"))) {
    return SEEN_THROUGH;
  }
  static const char * const alphas[2] = {"ca", "CA"};
  for (int i = 0; i < 2; i++) {
    if (gpdf_object_number(gpdf_dictionary_find(object, alphas[i]), &number) ==
            GPDF_OK &&
        number != 1) {
      return SEEN_THROUGH;
    }
  }
  int64_t bits = 0;
  if (is_name(gpdf_dictionary_find(object, "Subtype"), "Image") &&
      gpdf_object_integer(
          gpdf_dictionary_find(object, "BitsPerComponent"), &bits) ==
          GPDF_OK &&
      bits > 8) {
    return "PDF/A-1: an image of more than 8 bits a sample";
  }
  for (size_t i = 0; i < gpdf_dictionary_count(object); i++) {
    const char * why =
        part_one(gpdf_dictionary_key(object, i), depth + 1);
    if (!why) {
      why = part_one(gpdf_dictionary_value(object, i), depth + 1);
    }
    if (why) {
      return why;
    }
  }
  return NULL;
}

/* Take `/Group` off the dictionary of a page or a form: with nothing in the
 * document transparent, the group draws as its content alone does. */
static GSHSCENE_Result ungroup(Gpdfw_Document * document, GPDF_Ref ref,
    const GPDF_Object * object) {
  const bool stream = gpdf_object_type(object) == GPDF_OBJECT_STREAM;
  const GPDF_Object * dictionary =
      stream ? gpdf_stream_dictionary(object) : object;
  if (!gpdf_dictionary_find(dictionary, "Group")) {
    return GSHSCENE_OK;
  }
  const size_t count = gpdf_dictionary_count(dictionary);
  const GPDF_Object ** pairs =
      document->allocator->malloc_fn(document->allocator->ctx,
          2 * count * sizeof *pairs);
  if (!pairs) {
    return GSHSCENE_ERR_OOM;
  }
  size_t kept = 0;
  for (size_t i = 0; i < count; i++) {
    const GPDF_Object * key = gpdf_dictionary_key(dictionary, i);
    if (!is_name(key, "Group")) {
      pairs[kept] = key;
      pairs[count + kept] = gpdf_dictionary_value(dictionary, i);
      kept++;
    }
  }
  const GPDF_Object * made = NULL;
  GSHSCENE_Result result = gpdfw_result(gpdf_object_new_dictionary(
      document->arena, pairs, pairs + count, kept, &made));
  document->allocator->free_fn(document->allocator->ctx, pairs);
  if (result == GSHSCENE_OK && stream) {
    const uint8_t * data = NULL;
    size_t length = 0;
    result = gpdfw_result(gpdf_stream_data(object, &data, &length));
    if (result == GSHSCENE_OK) {
      result = gpdfw_result(gpdf_object_new_stream(
          document->arena, made, data, length, &made));
    }
  }
  if (result == GSHSCENE_OK) {
    result = gpdfw_result(gpdf_doc_set(document->doc, ref, made));
  }
  return result;
}

/* A page's content streams, one or an array of them. */
static GSHSCENE_Result page_limits(Gpdfw_Document * document,
    const GPDF_Object * contents, bool one, const char ** why) {
  const bool many = gpdf_object_type(contents) == GPDF_OBJECT_ARRAY;
  const size_t count = many ? gpdf_array_count(contents) : 1;
  for (size_t i = 0; !*why && i < count; i++) {
    const GPDF_Object * stream = NULL;
    const uint8_t * data = NULL;
    size_t length = 0;
    const GSHSCENE_Result result = gpdfw_result(gpdf_doc_get(document->doc,
        many ? gpdf_array_get(contents, i) : contents, &stream));
    if (result != GSHSCENE_OK) {
      return result;
    }
    if (gpdf_stream_data(stream, &data, &length) == GPDF_OK) {
      *why = content_limits(data, length, one);
    }
  }
  return GSHSCENE_OK;
}

/* Whether `object`, or anything it leads to that `seen_before` does not mark,
 * draws with anything seen through. */
static GSHSCENE_Result leads_through(Gpdfw_Document * document,
    const GPDF_Object * object, uint8_t * seen_before, uint32_t limit,
    unsigned depth, bool * seen) {
  if (*seen || depth > MOST_NESTED) {
    return GSHSCENE_OK;
  }
  const GPDF_ObjectType type = gpdf_object_type(object);
  if (type == GPDF_OBJECT_REFERENCE) {
    GPDF_Ref ref = {0, 0};
    const GPDF_Object * held = NULL;
    if (gpdf_object_reference(object, &ref) != GPDF_OK || ref.number >= limit ||
        seen_before[ref.number]) {
      return GSHSCENE_OK;
    }
    seen_before[ref.number] = 1;
    const GSHSCENE_Result result =
        gpdfw_result(gpdf_doc_resolve(document->doc, ref, &held));
    return result == GSHSCENE_OK
        ? leads_through(
              document, held, seen_before, limit, depth + 1, seen)
        : result;
  }
  GSHSCENE_Result result = GSHSCENE_OK;
  if (type == GPDF_OBJECT_ARRAY) {
    for (size_t i = 0;
        result == GSHSCENE_OK && i < gpdf_array_count(object); i++) {
      result = leads_through(document, gpdf_array_get(object, i), seen_before,
          limit, depth + 1, seen);
    }
    return result;
  }
  if (type == GPDF_OBJECT_STREAM) {
    object = gpdf_stream_dictionary(object);
  }
  else if (type != GPDF_OBJECT_DICTIONARY) {
    return GSHSCENE_OK;
  }
  const GPDF_Object * mask = gpdf_dictionary_find(object, "SMask");
  const GPDF_Object * blend = gpdf_dictionary_find(object, "BM");
  *seen = (mask && !is_name(mask, "None")) ||
      (blend && !is_name(blend, "Normal"));
  static const char * const alphas[2] = {"ca", "CA"};
  for (int i = 0; i < 2; i++) {
    double number = 1;
    if (gpdf_object_number(gpdf_dictionary_find(object, alphas[i]), &number) ==
            GPDF_OK &&
        number != 1.0) {
      *seen = true;
    }
  }
  for (size_t i = 0;
      result == GSHSCENE_OK && i < gpdf_dictionary_count(object); i++) {
    result = leads_through(document, gpdf_dictionary_value(object, i),
        seen_before, limit, depth + 1, seen);
  }
  return result;
}

GSHSCENE_Result gpdfw_page_seen_through(
    Gpdfw_Document * document, bool * seen) {
  *seen = false;
  if (!document->page_count) {
    return GSHSCENE_OK;
  }
  const GPDF_Object * page = NULL;
  GSHSCENE_Result result = gpdfw_result(gpdf_doc_resolve(
      document->doc, document->pages[document->page_count - 1], &page));
  if (result != GSHSCENE_OK) {
    return result;
  }
  const uint32_t limit = gpdf_doc_object_limit(document->doc);
  uint8_t * seen_before = document->allocator->calloc_fn(
      document->allocator->ctx, limit ? limit : 1, 1);
  if (!seen_before) {
    return GSHSCENE_ERR_OOM;
  }
  result = leads_through(document,
      gpdf_dictionary_find(page, "Resources"), seen_before, limit, 0, seen);
  document->allocator->free_fn(document->allocator->ctx, seen_before);
  return result;
}

GSHSCENE_Result gpdfw_pdfa_hold(
    Gpdfw_Document * document, const char ** why) {
  const bool one = gpdfw_part_one(document->conformance);
  *why = NULL;
  if (document->conformance == GPDFSCENE_CONFORMANCE_PDFA_4) {
    return GSHSCENE_OK;
  }
  const uint32_t limit = gpdf_doc_object_limit(document->doc);
  for (uint32_t number = 1; !*why && number < limit; number++) {
    const GPDF_Ref ref = {number, 0};
    const GPDF_Object * object = NULL;
    GSHSCENE_Result result =
        gpdfw_result(gpdf_doc_resolve(document->doc, ref, &object));
    if (result != GSHSCENE_OK) {
      return result;
    }
    const bool stream = gpdf_object_type(object) == GPDF_OBJECT_STREAM;
    const GPDF_Object * dictionary =
        stream ? gpdf_stream_dictionary(object) : object;
    const bool page =
        is_name(gpdf_dictionary_find(dictionary, "Type"), "Page");
    const bool form =
        is_name(gpdf_dictionary_find(dictionary, "Subtype"), "Form");
    int64_t pattern = 0;
    const bool tile = gpdf_object_integer(
                          gpdf_dictionary_find(dictionary, "PatternType"),
                          &pattern) == GPDF_OK &&
        pattern == 1;
    if (one) {
      *why = part_one(object, 0);
    }
    if (!*why && stream && (form || tile)) {
      const uint8_t * data = NULL;
      size_t length = 0;
      if (gpdf_stream_data(object, &data, &length) == GPDF_OK) {
        *why = content_limits(data, length, one);
      }
    }
    if (!*why && page) {
      result = page_limits(document,
          gpdf_dictionary_find(dictionary, "Contents"), one, why);
    }
    if (result == GSHSCENE_OK && !*why && one && (page || form)) {
      result = ungroup(document, ref, object);
    }
    if (result != GSHSCENE_OK) {
      return result;
    }
  }
  return GSHSCENE_OK;
}
