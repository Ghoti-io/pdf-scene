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

#include "font.h"

#include <ghoti.io/font/blob.h>
#include <ghoti.io/font/cmap.h>
#include <ghoti.io/font/face.h>
#include <ghoti.io/font/glyph.h>
#include <ghoti.io/font/metrics.h>
#include <ghoti.io/font/pdf.h>
#include <ghoti.io/font/scene.h>
#include <ghoti.io/pdf/filter.h>

#include <string.h>

/* The longest glyph name kept. */
#define NAME_SIZE 64
/* The flag of a font whose characters are not the standard Latin ones. */
#define SYMBOLIC 4

/* What the font dictionary's `/Encoding` states. */
typedef struct Encoding {
  bool stated;
  bool has_base;
  GFNT_PdfEncoding base;
  char differences[256][NAME_SIZE]; /* Empty where there is none. */
} Encoding;

/* A font program's character maps. */
typedef struct Cmaps {
  GFNT_CmapSubtable unicode;   /* (3,1) */
  GFNT_CmapSubtable symbol;    /* (3,0) */
  GFNT_CmapSubtable macintosh; /* (1,0) */
  bool has_unicode, has_symbol, has_macintosh, any;
} Cmaps;

static bool is_name(const GPDF_Object * object, const char * expected) {
  const uint8_t * bytes = NULL;
  size_t length = 0;
  return gpdf_object_name(object, &bytes, &length) == GPDF_OK &&
      length == strlen(expected) && memcmp(bytes, expected, length) == 0;
}

static GPDFSCENE_Result entry(GPDF_Doc * doc, const GPDF_Object * dictionary,
    const char * key, const GPDF_Object ** out) {
  GPDF_Result read = gpdf_doc_dictionary_get(doc, dictionary, key, out);
  if (read != GPDF_OK) {
    *out = NULL;
  }
  return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
}

static GPDFSCENE_Result item(GPDF_Doc * doc, const GPDF_Object * array,
    size_t i, const GPDF_Object ** out) {
  GPDF_Result read = gpdf_doc_get(doc, gpdf_array_get(array, i), out);
  if (read != GPDF_OK) {
    *out = NULL;
  }
  return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
}

static bool encoding_of(const GPDF_Object * name, GFNT_PdfEncoding * out) {
  if (is_name(name, "WinAnsiEncoding")) {
    *out = GFNT_PDF_ENCODING_WIN_ANSI;
  }
  else if (is_name(name, "MacRomanEncoding")) {
    *out = GFNT_PDF_ENCODING_MAC_ROMAN;
  }
  else if (is_name(name, "MacExpertEncoding")) {
    *out = GFNT_PDF_ENCODING_MAC_EXPERT;
  }
  else if (is_name(name, "StandardEncoding")) {
    *out = GFNT_PDF_ENCODING_STANDARD;
  }
  else {
    return false;
  }
  return true;
}

static GPDFSCENE_Result read_encoding(
    GPDF_Doc * doc, const GPDF_Object * font, Encoding * out) {
  const GPDF_Object * value = NULL;
  const GPDF_Object * differences = NULL;
  const GPDF_Object * base = NULL;
  GPDFSCENE_Result result = entry(doc, font, "Encoding", &value);
  double code = 0;
  size_t i;

  if (result != GPDFSCENE_OK) {
    return result;
  }
  if (gpdf_object_type(value) == GPDF_OBJECT_NAME) {
    out->stated = out->has_base = encoding_of(value, &out->base);
    return GPDFSCENE_OK;
  }
  if (gpdf_object_type(value) != GPDF_OBJECT_DICTIONARY) {
    return GPDFSCENE_OK;
  }
  out->stated = true;
  result = entry(doc, value, "BaseEncoding", &base);
  if (result == GPDFSCENE_OK) {
    out->has_base = encoding_of(base, &out->base);
    result = entry(doc, value, "Differences", &differences);
  }
  for (i = 0; result == GPDFSCENE_OK && i < gpdf_array_count(differences);
       i++) {
    const GPDF_Object * one = NULL;
    const uint8_t * bytes = NULL;
    size_t length = 0;
    double number = 0;
    result = item(doc, differences, i, &one);
    if (result != GPDFSCENE_OK) {
      return result;
    }
    if (gpdf_object_number(one, &number) == GPDF_OK) {
      code = number;
    }
    else if (gpdf_object_name(one, &bytes, &length) == GPDF_OK) {
      if (code >= 0 && code < 256 && length < NAME_SIZE) {
        memcpy(out->differences[(int)code], bytes, length);
        out->differences[(int)code][length] = 0;
      }
      code++;
    }
  }
  return result;
}

static void find_cmaps(const GFNT_Face * face, Cmaps * out) {
  GFNT_Error error;
  size_t count = 0;
  size_t i;
  if (gfnt_face_cmap_count(face, &count, &error) != GFNT_OK) {
    return;
  }
  for (i = 0; i < count; i++) {
    GFNT_CmapSubtable table;
    if (gfnt_face_cmap_at(face, i, &table, &error) != GFNT_OK) {
      continue;
    }
    out->any = true;
    /* (3,1), or else a table of the Unicode platform. */
    if ((table.platform_id == 3 && table.encoding_id == 1) ||
        (table.platform_id == 0 && !out->has_unicode)) {
      out->unicode = table;
      out->has_unicode = true;
    }
    else if (table.platform_id == 3 && table.encoding_id == 0) {
      out->symbol = table;
      out->has_symbol = true;
    }
    else if (table.platform_id == 1 && table.encoding_id == 0) {
      out->macintosh = table;
      out->has_macintosh = true;
    }
  }
}

static uint32_t mapped(const GFNT_Face * face, const GFNT_CmapSubtable * table,
    uint32_t code) {
  GFNT_Error error;
  uint32_t glyph = 0;
  return gfnt_cmap_lookup(face, table, code, &glyph, &error) == GFNT_OK ? glyph
                                                                       : 0;
}

static uint32_t named(const GFNT_Face * face, const char * name) {
  GFNT_Error error;
  uint32_t glyph = 0;
  return gfnt_face_glyph_for_name(face, name, &glyph, &error) == GFNT_OK
      ? glyph
      : 0;
}

/* The glyph a name stands for, through the character it names. */
static uint32_t by_unicode(
    const GFNT_Face * face, const Cmaps * cmaps, const char * name) {
  GFNT_Error error;
  uint32_t characters[4];
  size_t count = 0;
  if (!cmaps->has_unicode ||
      gfnt_glyph_name_to_unicode(
          name, false, characters, 4, &count, &error) != GFNT_OK ||
      count != 1) {
    return 0;
  }
  return mapped(face, &cmaps->unicode, characters[0]);
}

/* The name the dictionary gives a code, or NULL. */
static const char * stated_name(const Encoding * encoding, unsigned code) {
  if (encoding->differences[code][0]) {
    return encoding->differences[code];
  }
  return encoding->has_base
      ? gfnt_pdf_encoding_glyph_name(encoding->base, (uint8_t)code)
      : NULL;
}

/* Type 1 and CFF: codes go by name to glyph, and by the program's own
 * encoding where the dictionary names none (ISO 32000-1 9.6.6.2). */
static uint32_t named_glyph(const GFNT_Face * face, const Cmaps * cmaps,
    const Encoding * encoding, unsigned code) {
  GFNT_Error error;
  const char * name = stated_name(encoding, code);
  uint32_t glyph = 0;
  if (name) {
    glyph = named(face, name);
    return glyph ? glyph : by_unicode(face, cmaps, name);
  }
  if (encoding->has_base) {
    return 0; /* The base encoding leaves the code empty. */
  }
  return gfnt_face_glyph_for_code(face, (uint8_t)code, &glyph, &error) ==
          GFNT_OK
      ? glyph
      : 0;
}

/* A name such as `g17` or `G17`, which subsetting tools give a glyph that has
 * no other: its number. */
static uint32_t numbered(const char * name) {
  uint32_t glyph = 0;
  const char * at;
  if ((name[0] != 'g' && name[0] != 'G') || !name[1]) {
    return 0;
  }
  for (at = name + 1; *at; at++) {
    if (*at < '0' || *at > '9' || glyph > 65535) {
      return 0;
    }
    glyph = glyph * 10 + (uint32_t)(*at - '0');
  }
  return glyph <= 65535 ? glyph : 0;
}

/* TrueType (9.6.6.4). */
static uint32_t truetype_glyph(const GFNT_Face * face, const Cmaps * cmaps,
    const Encoding * encoding, bool symbolic, unsigned code) {
  uint32_t glyph = 0;
  if (encoding->stated && !symbolic) {
    const char * name = encoding->differences[code][0]
        ? encoding->differences[code]
        : gfnt_pdf_encoding_glyph_name(encoding->has_base
                  ? encoding->base
                  : GFNT_PDF_ENCODING_STANDARD,
              (uint8_t)code);
    if (name) {
      uint8_t mac = 0;
      glyph = by_unicode(face, cmaps, name);
      if (!glyph && cmaps->has_macintosh &&
          gfnt_pdf_encoding_code_for_name(
              GFNT_PDF_ENCODING_MAC_ROMAN, name, &mac)) {
        glyph = mapped(face, &cmaps->macintosh, mac);
      }
      if (!glyph) {
        glyph = named(face, name);
      }
    }
    if (!glyph && name) {
      glyph = numbered(name);
    }
    /* Past the names: the code itself, as a symbolic font's would go. */
    if (!glyph && cmaps->has_macintosh) {
      glyph = mapped(face, &cmaps->macintosh, code);
    }
    return glyph;
  }
  if (cmaps->has_symbol) {
    static const uint32_t pages[] = {0, 0xF000, 0xF100, 0xF200};
    size_t i;
    for (i = 0; i < sizeof pages / sizeof pages[0] && !glyph; i++) {
      glyph = mapped(face, &cmaps->symbol, pages[i] + code);
    }
  }
  if (!glyph && cmaps->has_macintosh) {
    glyph = mapped(face, &cmaps->macintosh, code);
  }
  if (!glyph && cmaps->has_unicode) {
    glyph = mapped(face, &cmaps->unicode, code);
  }
  if (!glyph && encoding->differences[code][0]) {
    glyph = named(face, encoding->differences[code]);
  }
  /* With no character map at all, the code is the glyph. */
  return glyph || cmaps->any ? glyph : code;
}

/* `/Widths` over `/FirstChar`, with `/MissingWidth` elsewhere.  `*stated` is
 * false where the dictionary gives no widths. */
static GPDFSCENE_Result read_widths(GPDF_Doc * doc, const GPDF_Object * font,
    const GPDF_Object * descriptor, double * widths, bool * stated) {
  const GPDF_Object * array = NULL;
  const GPDF_Object * value = NULL;
  double first = 0;
  double missing = 0;
  unsigned code;
  GPDFSCENE_Result result = entry(doc, font, "Widths", &array);

  *stated = false;
  if (result == GPDFSCENE_OK) {
    result = entry(doc, font, "FirstChar", &value);
  }
  if (result != GPDFSCENE_OK) {
    return result;
  }
  (void)gpdf_object_number(value, &first);
  result = entry(doc, descriptor, "MissingWidth", &value);
  if (result != GPDFSCENE_OK) {
    return result;
  }
  (void)gpdf_object_number(value, &missing);
  if (gpdf_object_type(array) != GPDF_OBJECT_ARRAY) {
    return GPDFSCENE_OK;
  }
  *stated = true;
  for (code = 0; code < 256; code++) {
    double at = (double)code - first;
    double width = missing;
    if (at >= 0 && at < (double)gpdf_array_count(array)) {
      result = item(doc, array, (size_t)at, &value);
      if (result != GPDFSCENE_OK) {
        return result;
      }
      (void)gpdf_object_number(value, &width);
    }
    widths[code] = width;
  }
  return GPDFSCENE_OK;
}

/* Load the embedded program and choose its glyphs.  Leaves `font->face` NULL
 * for a program that cannot be read. */
static GPDFSCENE_Result load_program(GPDF_Doc * doc, GSHSCENE_Store * store,
    const GPDF_Object * program, const Encoding * encoding, bool symbolic,
    bool truetype_font, bool widths_stated, gpdfscene_Font * font) {
  GPDF_Decoded data;
  GFNT_Blob * blob = NULL;
  GFNT_Face * face = NULL;
  GFNT_SceneFont * scene = NULL;
  GFNT_Error error;
  GFNT_Result made;
  Cmaps cmaps;
  uint16_t upem = 0;
  bool truetype;
  unsigned code;
  GPDF_Result read = gpdf_doc_stream_decode(doc, program, &data);

  if (read != GPDF_OK) {
    return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
  }
  /* The face outlives this page's drawing, so it is allocated by default. */
  made = gfnt_blob_create_memory(data.data, data.length, GFNT_BLOB_COPY, NULL,
      NULL, &blob, &error);
  gpdf_decoded_clear(&data, gpdf_doc_allocator(doc));
  if (made == GFNT_OK) {
    made = gfnt_face_load(blob, 0, NULL, NULL, &face, &error);
  }
  if (made == GFNT_OK) {
    made = gfnt_scene_font_create_owned(face, blob, &scene, &error);
  }
  if (made != GFNT_OK) {
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
    return made == GFNT_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
  }
  made = gfnt_scene_intern_face(scene, store, NULL, &font->face, &error);
  if (made == GFNT_OK) {
    memset(&cmaps, 0, sizeof cmaps);
    find_cmaps(face, &cmaps);
    /* A font the dictionary calls TrueType goes through its character maps,
     * whatever its outlines are; so does one with `glyf` outlines that has
     * any, under whatever name. */
    truetype = cmaps.any &&
        (truetype_font ||
            gfnt_face_has_table(face, GFNT_TAG('g', 'l', 'y', 'f')));
    truetype |= !cmaps.any &&
        gfnt_face_has_table(face, GFNT_TAG('g', 'l', 'y', 'f'));
    (void)gfnt_face_units_per_em(face, &upem, &error);
    for (code = 0; code < 256; code++) {
      font->glyph[code] = truetype
          ? truetype_glyph(face, &cmaps, encoding, symbolic, code)
          : named_glyph(face, &cmaps, encoding, code);
      if (!widths_stated && upem) {
        int32_t advance = 0;
        if (gfnt_face_glyph_advance(
                face, font->glyph[code], NULL, &advance, &error) == GFNT_OK) {
          font->width[code] = (double)advance * 1000.0 / upem;
        }
      }
    }
  }
  gfnt_scene_font_destroy(scene); /* The face resource keeps it. */
  return made == GFNT_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
}

GPDFSCENE_Result gpdfscene_font_load(GPDF_Doc * doc, GSHSCENE_Store * store,
    const GPDF_Allocator * allocator, const GPDF_Object * object,
    gpdfscene_Font ** out) {
  static const char * const keys[] = {"FontFile", "FontFile2", "FontFile3"};
  const GPDF_Object * subtype = NULL;
  const GPDF_Object * descriptor = NULL;
  const GPDF_Object * flags = NULL;
  const GPDF_Object * program = NULL;
  gpdfscene_Font * font =
      allocator->calloc_fn(allocator->ctx, 1, sizeof *font);
  Encoding * encoding = NULL;
  bool widths_stated = false;
  double bits = 0;
  size_t i;
  GPDFSCENE_Result result;

  *out = NULL;
  if (!font) {
    return GPDFSCENE_ERR_OOM;
  }
  result = entry(doc, object, "Subtype", &subtype);
  if (result == GPDFSCENE_OK && (is_name(subtype, "Type1") ||
                                    is_name(subtype, "MMType1") ||
                                    is_name(subtype, "TrueType"))) {
    result = entry(doc, object, "FontDescriptor", &descriptor);
    if (result == GPDFSCENE_OK) {
      result =
          read_widths(doc, object, descriptor, font->width, &widths_stated);
    }
    for (i = 0; result == GPDFSCENE_OK && i < 3 &&
         gpdf_object_type(program) != GPDF_OBJECT_STREAM;
         i++) {
      result = entry(doc, descriptor, keys[i], &program);
    }
    if (result == GPDFSCENE_OK) {
      result = entry(doc, descriptor, "Flags", &flags);
      (void)gpdf_object_number(flags, &bits);
    }
    if (result == GPDFSCENE_OK &&
        gpdf_object_type(program) == GPDF_OBJECT_STREAM) {
      encoding =
          allocator->calloc_fn(allocator->ctx, 1, sizeof *encoding);
      result = encoding ? read_encoding(doc, object, encoding)
                        : GPDFSCENE_ERR_OOM;
      if (result == GPDFSCENE_OK) {
        result = load_program(doc, store, program, encoding,
            bits >= 0 && bits < 4294967296.0 &&
                ((uint32_t)bits & SYMBOLIC),
            is_name(subtype, "TrueType"), widths_stated, font);
      }
    }
  }
  if (encoding) {
    allocator->free_fn(allocator->ctx, encoding);
  }
  if (result != GPDFSCENE_OK) {
    gpdfscene_font_destroy(allocator, font);
    return result;
  }
  *out = font;
  return GPDFSCENE_OK;
}

void gpdfscene_font_destroy(
    const GPDF_Allocator * allocator, gpdfscene_Font * font) {
  if (font) {
    gshscene_resource_release(font->face);
    allocator->free_fn(allocator->ctx, font);
  }
}
