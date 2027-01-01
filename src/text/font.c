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
#include "widths.h"

#include "cmap.h"

#include <ghoti.io/font/blob.h>
#include <ghoti.io/font/charstring.h>
#include <ghoti.io/font/cmap.h>
#include <ghoti.io/font/face.h>
#include <ghoti.io/font/glyph.h>
#include <ghoti.io/font/metrics.h>
#include <ghoti.io/font/outline.h>
#include <ghoti.io/font/pdf.h>
#include <ghoti.io/font/scene.h>
#include <ghoti.io/font/shape.h>
#include <ghoti.io/pdf/content.h>
#include <ghoti.io/pdf/filter.h>

#include <stdlib.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* The longest glyph name kept. */
#define NAME_SIZE 64
/* The flag of a font whose characters are not the standard Latin ones. */
#define SYMBOLIC 4

/* What `/W` or `/W2` states of a run of CIDs: one set of metrics for all of
 * them (`each` NULL), or one for each. */
typedef struct Metrics {
  uint32_t first;
  uint32_t last;
  double value[3]; /* The advance; for `/W2` also the origin's x and y. */
} Metrics;

typedef struct Table {
  Metrics * items; /* Sorted by first CID. */
  size_t count;
  size_t room;
} Table;

/* The most entries `/W` and `/W2` may give. */
#define MOST_METRICS 200000

struct gpdfscene_Font {
  const GPDF_Object * object; /* The dictionary it was read from. */
  bool has_encoding;          /* A simple font's states an `/Encoding`. */
  /* The face its glyphs are drawn from, or NULL where it cannot be drawn.
   * It keeps `program` alive. */
  const GSHSCENE_Resource * face;
  /* This font's own hold on its program: two fonts with the same program
   * share the first one's face resource. */
  GFNT_SceneFont * scene;
  const GFNT_Face * program;
  uint32_t glyph[256]; /* A simple font's glyph of each code, */
  double width[256];   /* and its width in thousandths. */

  /* A composite font. */
  gpdfscene_Cmap * cmap;
  Table widths;   /* `/W`. */
  Table vertical; /* `/W2`. */
  double missing; /* `/DW`. */
  double v_y;     /* `/DW2`: the origin's height, */
  double v_w;     /* and the advance downwards. */
  uint8_t * gids; /* `/CIDToGIDMap`, two bytes to a CID, or NULL. */
  size_t gid_count;
  bool cid_keyed;
  char ordering[8]; /* Its Adobe character collection's, or empty. */
  uint16_t upem;    /* Of the program. */
  /* A composite font stood in for: glyphs are found by character. */
  bool by_character;
  bool has_unicode;
  GFNT_CmapSubtable unicode;
  const GFNT_Limits * limits; /* The caller's, or NULL. */

  bool substituted;
  char name[GPDFSCENE_FONT_NAME_SIZE]; /* Of the font stood in for. */

  /* A Type 3 font: glyph names by code, their streams, and where they are. */
  char (*names)[NAME_SIZE];
  const GPDF_Object * procs;
  const GPDF_Object * resources;
  double matrix[6];

  /* For reading the text: the map the font states, the glyph names a simple
   * font's codes have, and the reach of its glyphs. */
  gpdfscene_ToUnicode * to_unicode;
  /* A composite font of one of Adobe's character collections, without a
   * `/ToUnicode`: the collection's own map of its CIDs. */
  gpdfscene_ToUnicode * collection;
  char (*encoded)[NAME_SIZE];
  bool dingbats;
  /* The encoding a code is named by where neither the dictionary nor the
   * program names it, or -1 for none. */
  int fallback;
  bool symbolic; /* Its program's glyphs are then not the standard ones. */
  double ascent;
  double descent;
  const GPDF_Allocator * allocator;
  /* The character of each glyph the program's Unicode `cmap` maps to, made
   * when first asked for; 0 for none. */
  uint32_t * reverse;
  bool reversed;
};

/* The glyphs and code points a map read backwards covers. */
#define MOST_REVERSED 65536u
#define LAST_REVERSED 0x2FFFFu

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

/* A standard font stated without widths, and not embedded, has its own.  Each
 * code's is that of the character its name stands for. */
static void standard_widths(GPDF_Doc * doc, const GPDF_Object * object,
    const Encoding * encoding, gpdfscene_Font * font) {
  const GPDF_Object * value = NULL;
  const uint8_t * bytes = NULL;
  size_t length = 0;
  if (entry(doc, object, "BaseFont", &value) != GPDFSCENE_OK ||
      gpdf_object_name(value, &bytes, &length) != GPDF_OK) {
    return;
  }
  const int standard = gpdfscene_standard_font(bytes, length);
  for (unsigned code = 0; standard >= 0 && code < 256; code++) {
    const char * name = stated_name(encoding, code);
    if (!name) {
      name = gfnt_pdf_encoding_glyph_name(
          GFNT_PDF_ENCODING_STANDARD, (uint8_t)code);
    }
    GFNT_Error error;
    uint32_t characters[4];
    size_t count = 0;
    if (name &&
        gfnt_glyph_name_to_unicode(
            name, false, characters, 4, &count, &error) == GFNT_OK &&
        count == 1) {
      const uint16_t width =
          gpdfscene_standard_width(standard, characters[0]);
      if (width) {
        font->width[code] = width;
      }
    }
  }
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
static GPDFSCENE_Result load_bytes(GSHSCENE_Store * store, const void * bytes,
    size_t length, size_t index, const Encoding * encoding, bool symbolic,
    bool truetype_font, bool widths_stated, gpdfscene_Font * font) {
  GFNT_Blob * blob = NULL;
  GFNT_Face * face = NULL;
  GFNT_SceneFont * scene = NULL;
  GFNT_Error error;
  GFNT_Result made;
  Cmaps cmaps;
  uint16_t upem = 0;
  bool truetype;
  unsigned code;

  /* The face outlives this page's drawing: the caller's allocator must
   * outlive the store that keeps it. */
  made = gfnt_blob_create_memory(bytes, length, GFNT_BLOB_COPY, font->limits,
      font->allocator, &blob, &error);
  if (made == GFNT_OK) {
    /* A file's own fonts are often a little wrong, and readers draw them. */
    made = gfnt_face_load_damaged(
        blob, index, font->limits, font->allocator, &face, &error);
  }
  if (made == GFNT_OK) {
    /* Subsetting tools write glyphs out of order, and readers draw them. */
    gfnt_face_read_unordered_loca(face);
    made = gfnt_scene_font_create_owned(face, blob, &scene, &error);
  }
  if (made != GFNT_OK) {
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
    return made == GFNT_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
  }
  made = gfnt_scene_intern_face(scene, store, NULL, &font->face, &error);
  font->program = face;
  font->scene = scene;
  (void)gfnt_face_units_per_em(face, &font->upem, &error);
  if (made == GFNT_OK && !encoding) {
    /* A composite font: its glyphs are found as its text is shown. */
    (void)gfnt_face_is_cid_keyed(face, &font->cid_keyed, &error);
  }
  else if (made == GFNT_OK) {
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
  return made == GFNT_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
}

static GPDFSCENE_Result load_program(GPDF_Doc * doc, GSHSCENE_Store * store,
    const GPDF_Object * program, const Encoding * encoding, bool symbolic,
    bool truetype_font, bool widths_stated, gpdfscene_Font * font) {
  GPDF_Decoded data;
  GPDFSCENE_Result result;
  GPDF_Result read = gpdf_doc_stream_decode(doc, program, &data);

  if (read != GPDF_OK) {
    return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
  }
  result = load_bytes(store, data.data, data.length, 0, encoding, symbolic,
      truetype_font, widths_stated, font);
  gpdf_decoded_clear(&data, gpdf_doc_allocator(doc));
  return result;
}

/* What to ask the caller for, to stand in for the font of `object`. */
static GPDFSCENE_Result request_of(GPDF_Doc * doc, const GPDF_Object * object,
    const GPDF_Object * descriptor, gpdfscene_Font * font,
    GPDFSCENE_Font_Request * request) {
  static const char * const numbers[] = {"Flags", "FontWeight", "ItalicAngle"};
  const GPDF_Object * value = NULL;
  const uint8_t * bytes = NULL;
  size_t length = 0;
  double stated[3] = {0, 0, 0};
  size_t i;
  GPDFSCENE_Result result = entry(doc, object, "BaseFont", &value);

  if (result != GPDFSCENE_OK) {
    return result;
  }
  if (gpdf_object_name(value, &bytes, &length) == GPDF_OK) {
    /* A subset's name is its font's after six letters and a plus. */
    if (length > 7 && bytes[6] == '+') {
      bytes += 7;
      length -= 7;
    }
    if (length >= sizeof font->name) {
      length = sizeof font->name - 1;
    }
    memcpy(font->name, bytes, length);
    font->name[length] = 0;
  }
  for (i = 0; result == GPDFSCENE_OK && i < 3; i++) {
    result = entry(doc, descriptor, numbers[i], &value);
    (void)gpdf_object_number(value, &stated[i]);
  }
  memset(request, 0, sizeof *request);
  request->name = font->name;
  request->flags = stated[0] >= 0 && stated[0] < 4294967296.0
      ? (uint32_t)stated[0]
      : 0;
  request->weight = stated[1];
  request->italic_angle = stated[2];
  request->collection = font->ordering;
  return result;
}

/* Ask the caller for a font to stand in for the one of `object`, and load
 * what it gives.  A simple font's codes name glyphs, which the stand-in is
 * searched for by name and by character. */
static GPDFSCENE_Result substitute(GPDF_Doc * doc, GSHSCENE_Store * store,
    const GPDF_Object * object, const GPDF_Object * descriptor,
    Encoding * encoding, bool symbolic, bool widths_stated,
    GPDFSCENE_Find_Font find_font, void * user, gpdfscene_Font * font) {
  GPDFSCENE_Font_Request request;
  GPDFSCENE_Font_Program program = {NULL, 0, 0};
  GPDFSCENE_Result result =
      request_of(doc, object, descriptor, font, &request);

  if (result != GPDFSCENE_OK) {
    return result;
  }
  if (!find_font(user, &request, &program) || !program.data || !program.size) {
    return GPDFSCENE_OK;
  }
  if (!symbolic && !encoding->has_base) {
    /* As if stated, so that a TrueType stand-in is searched by name too. */
    encoding->stated = encoding->has_base = true;
    encoding->base = GFNT_PDF_ENCODING_STANDARD;
  }
  result = load_bytes(store, program.data, program.size, program.index,
      encoding, symbolic, false, widths_stated, font);
  font->substituted = font->face != NULL;
  return result;
}

/* The same for a composite font.  Its codes are CIDs, which mean nothing in
 * another font, so its glyphs are found by the codes' characters. */
static GPDFSCENE_Result substitute_composite(GPDF_Doc * doc,
    GSHSCENE_Store * store, const GPDF_Object * object,
    const GPDF_Object * descriptor, GPDFSCENE_Find_Font find_font,
    void * user, gpdfscene_Font * font) {
  GPDFSCENE_Font_Request request;
  GPDFSCENE_Font_Program program = {NULL, 0, 0};
  GFNT_Error error;
  GPDFSCENE_Result result =
      request_of(doc, object, descriptor, font, &request);

  if (result != GPDFSCENE_OK) {
    return result;
  }
  if (!find_font(user, &request, &program) || !program.data || !program.size) {
    return GPDFSCENE_OK;
  }
  result = load_bytes(store, program.data, program.size, program.index, NULL,
      false, false, true, font);
  if (result == GPDFSCENE_OK && font->face) {
    font->substituted = font->by_character = true;
    font->cid_keyed = false;
    font->has_unicode = gfnt_face_cmap_best(
                            font->program, &font->unicode, &error) == GFNT_OK &&
        (font->unicode.platform_id == 0 ||
            (font->unicode.platform_id == 3 &&
                (font->unicode.encoding_id == 1 ||
                    font->unicode.encoding_id == 10)));
  }
  return result;
}

const char * gpdfscene_font_substituted(const gpdfscene_Font * font) {
  return font->substituted ? font->name : NULL;
}

static GPDFSCENE_Result read_reach(
    GPDF_Doc * doc, const GPDF_Object * descriptor, gpdfscene_Font * font) {
  const GPDF_Object * value = NULL;
  double ascent = 0;
  double descent = 0;
  GPDFSCENE_Result result = entry(doc, descriptor, "Ascent", &value);

  if (result == GPDFSCENE_OK) {
    (void)gpdf_object_number(value, &ascent);
    result = entry(doc, descriptor, "Descent", &value);
  }
  (void)gpdf_object_number(value, &descent);
  if (ascent > 0 && ascent < 3000) {
    font->ascent = ascent;
  }
  if (descent < 0 && descent > -2000) {
    font->descent = descent;
  }
  return result;
}

/* ---- Composite fonts (9.7) ---------------------------------------------- */

static GPDFSCENE_Result add_metrics(
    const GPDF_Allocator * allocator, Table * table, Metrics entry_) {
  if (table->count == table->room) {
    size_t room = table->room ? table->room * 2 : 32;
    Metrics * grown;
    if (table->count >= MOST_METRICS) {
      return GPDFSCENE_OK;
    }
    grown = allocator->realloc_fn(
        allocator->ctx, table->items, room * sizeof *grown);
    if (!grown) {
      return GPDFSCENE_ERR_OOM;
    }
    table->items = grown;
    table->room = room;
  }
  table->items[table->count++] = entry_;
  return GPDFSCENE_OK;
}

static int by_first(const void * a, const void * b) {
  const Metrics * x = a;
  const Metrics * y = b;
  return x->first < y->first ? -1 : x->first > y->first ? 1 : 0;
}

static bool as_cid(double number, uint32_t * out) {
  if (!(number >= 0 && number <= 0x7FFFFFFF)) {
    return false;
  }
  *out = (uint32_t)number;
  return true;
}

/* `/W` (each value one number) or `/W2` (three): `c [v ...]` gives each CID
 * from `c` its own, and `first last v` gives a run one. */
static GPDFSCENE_Result read_metrics(GPDF_Doc * doc,
    const GPDF_Allocator * allocator, const GPDF_Object * array,
    unsigned size, Table * table) {
  const size_t count = gpdf_array_count(array);
  size_t i = 0;
  GPDFSCENE_Result result = GPDFSCENE_OK;

  while (result == GPDFSCENE_OK && i + 1 < count) {
    const GPDF_Object * one = NULL;
    const GPDF_Object * two = NULL;
    Metrics m = {0, 0, {0, 0, 0}};
    double number = 0;
    result = item(doc, array, i, &one);
    if (result == GPDFSCENE_OK) {
      result = item(doc, array, i + 1, &two);
    }
    if (result != GPDFSCENE_OK ||
        gpdf_object_number(one, &number) != GPDF_OK ||
        !as_cid(number, &m.first)) {
      break;
    }
    if (gpdf_object_type(two) == GPDF_OBJECT_ARRAY) {
      const size_t values = gpdf_array_count(two);
      size_t v;
      for (v = 0; result == GPDFSCENE_OK && v + size <= values; v += size) {
        unsigned k;
        for (k = 0; result == GPDFSCENE_OK && k < size; k++) {
          const GPDF_Object * value = NULL;
          result = item(doc, two, v + k, &value);
          m.value[k] = 0;
          (void)gpdf_object_number(value, &m.value[k]);
        }
        m.last = m.first;
        if (result == GPDFSCENE_OK) {
          result = add_metrics(allocator, table, m);
        }
        m.first++;
      }
      i += 2;
    }
    else {
      unsigned k;
      if (gpdf_object_number(two, &number) != GPDF_OK ||
          !as_cid(number, &m.last) || i + 2 + size > count) {
        break;
      }
      for (k = 0; result == GPDFSCENE_OK && k < size; k++) {
        const GPDF_Object * value = NULL;
        result = item(doc, array, i + 2 + k, &value);
        (void)gpdf_object_number(value, &m.value[k]);
      }
      if (result == GPDFSCENE_OK && m.last >= m.first) {
        result = add_metrics(allocator, table, m);
      }
      i += 2 + size;
    }
  }
  if (table->count) {
    qsort(table->items, table->count, sizeof *table->items, by_first);
  }
  return result;
}

static const Metrics * metrics_of(const Table * table, uint32_t cid) {
  size_t low = 0;
  size_t high = table->count;
  while (low < high) {
    size_t middle = low + (high - low) / 2;
    if (table->items[middle].first <= cid) {
      low = middle + 1;
    }
    else {
      high = middle;
    }
  }
  return low && cid <= table->items[low - 1].last ? &table->items[low - 1]
                                                  : NULL;
}

/* The map of the collection the descendant font's `/CIDSystemInfo` names,
 * where it is one of Adobe's. */
static GPDFSCENE_Result read_collection(GPDF_Doc * doc,
    const GPDF_Allocator * allocator, const GPDF_Object * object,
    const gpdfscene_Pack * pack, gpdfscene_Font * font) {
  static const char * const orderings[] = {
      "CNS1", "GB1", "Japan1", "Korea1", "KR"};
  const GPDF_Object * value = NULL;
  const GPDF_Object * child = NULL;
  const GPDF_Object * registry = NULL;
  const GPDF_Object * ordering = NULL;
  const uint8_t * bytes = NULL;
  size_t length = 0;
  size_t i;
  GPDFSCENE_Result result = entry(doc, object, "DescendantFonts", &value);

  if (result == GPDFSCENE_OK) {
    result = item(doc, value, 0, &child);
  }
  if (result == GPDFSCENE_OK) {
    result = entry(doc, child, "CIDSystemInfo", &value);
  }
  if (result == GPDFSCENE_OK) {
    result = entry(doc, value, "Registry", &registry);
  }
  if (result == GPDFSCENE_OK) {
    result = entry(doc, value, "Ordering", &ordering);
  }
  if (result != GPDFSCENE_OK ||
      gpdf_object_string(registry, &bytes, &length) != GPDF_OK ||
      length != 5 || memcmp(bytes, "Adobe", 5) != 0 ||
      gpdf_object_string(ordering, &bytes, &length) != GPDF_OK) {
    return result;
  }
  for (i = 0; i < sizeof orderings / sizeof *orderings; i++) {
    if (length == strlen(orderings[i]) &&
        memcmp(bytes, orderings[i], length) == 0) {
      char name[32];
      memcpy(font->ordering, orderings[i], length + 1);
      if (font->to_unicode) {
        return GPDFSCENE_OK;
      }
      snprintf(name, sizeof name, "Adobe-%s-UCS2", orderings[i]);
      return gpdfscene_collection_load(
          allocator, pack, name, &font->collection);
    }
  }
  return GPDFSCENE_OK;
}

static GPDFSCENE_Result load_composite(GPDF_Doc * doc, GSHSCENE_Store * store,
    const GPDF_Allocator * allocator, const GPDF_Object * object,
    const gpdfscene_Pack * pack, GPDFSCENE_Find_Font find_font,
    void * find_font_user, gpdfscene_Font * font) {
  static const char * const keys[] = {"FontFile2", "FontFile3", "FontFile"};
  const GPDF_Object * value = NULL;
  const GPDF_Object * descendants = NULL;
  const GPDF_Object * child = NULL;
  const GPDF_Object * descriptor = NULL;
  const GPDF_Object * program = NULL;
  size_t i;
  GPDFSCENE_Result result = entry(doc, object, "Encoding", &value);

  if (result == GPDFSCENE_OK) {
    result = gpdfscene_cmap_load(doc, allocator, value, pack, &font->cmap);
  }
  if (result != GPDFSCENE_OK || !font->cmap) {
    return result;
  }
  result = entry(doc, object, "DescendantFonts", &descendants);
  if (result == GPDFSCENE_OK) {
    result = item(doc, descendants, 0, &child);
  }
  font->missing = 1000;
  font->v_y = 880;
  font->v_w = -1000;
  if (result == GPDFSCENE_OK) {
    result = entry(doc, child, "DW", &value);
    (void)gpdf_object_number(value, &font->missing);
  }
  if (result == GPDFSCENE_OK) {
    result = entry(doc, child, "DW2", &value);
  }
  if (result == GPDFSCENE_OK && gpdf_array_count(value) == 2) {
    const GPDF_Object * number = NULL;
    result = item(doc, value, 0, &number);
    (void)gpdf_object_number(number, &font->v_y);
    if (result == GPDFSCENE_OK) {
      result = item(doc, value, 1, &number);
      (void)gpdf_object_number(number, &font->v_w);
    }
  }
  if (result == GPDFSCENE_OK) {
    result = entry(doc, child, "W", &value);
  }
  if (result == GPDFSCENE_OK) {
    result = read_metrics(doc, allocator, value, 1, &font->widths);
  }
  if (result == GPDFSCENE_OK) {
    result = entry(doc, child, "W2", &value);
  }
  if (result == GPDFSCENE_OK) {
    result = read_metrics(doc, allocator, value, 3, &font->vertical);
  }
  if (result == GPDFSCENE_OK) {
    result = entry(doc, child, "CIDToGIDMap", &value);
  }
  if (result == GPDFSCENE_OK &&
      gpdf_object_type(value) == GPDF_OBJECT_STREAM) {
    GPDF_Decoded data;
    GPDF_Result read = gpdf_doc_stream_decode(doc, value, &data);
    if (read == GPDF_ERR_OOM) {
      return GPDFSCENE_ERR_OOM;
    }
    if (read == GPDF_OK) {
      /* No CID past 65535 has a glyph. */
      size_t length = data.length < 131072 ? data.length : 131072;
      font->gids = allocator->malloc_fn(allocator->ctx, length + 1);
      if (font->gids) {
        memcpy(font->gids, data.data, length);
        font->gid_count = length / 2;
      }
      else {
        result = GPDFSCENE_ERR_OOM;
      }
      gpdf_decoded_clear(&data, gpdf_doc_allocator(doc));
    }
  }
  if (result == GPDFSCENE_OK) {
    result = entry(doc, child, "FontDescriptor", &descriptor);
  }
  if (result == GPDFSCENE_OK) {
    result = read_reach(doc, descriptor, font);
  }
  for (i = 0; result == GPDFSCENE_OK && i < 3 &&
       gpdf_object_type(program) != GPDF_OBJECT_STREAM;
       i++) {
    result = entry(doc, descriptor, keys[i], &program);
  }
  if (result == GPDFSCENE_OK &&
      gpdf_object_type(program) == GPDF_OBJECT_STREAM) {
    result = load_program(
        doc, store, program, NULL, false, false, true, font);
  }
  if (result == GPDFSCENE_OK) {
    result = read_collection(doc, allocator, object, pack, font);
  }
  if (result == GPDFSCENE_OK && !font->face && find_font &&
      (font->to_unicode || font->collection)) {
    result = substitute_composite(doc, store, object, descriptor, find_font,
        find_font_user, font);
  }
  return result;
}

/* `/ToUnicode`, where it is a stream that maps something. */
static GPDFSCENE_Result read_to_unicode(GPDF_Doc * doc,
    const GPDF_Allocator * allocator, const GPDF_Object * object,
    gpdfscene_Font * font) {
  const GPDF_Object * value = NULL;
  GPDF_Decoded data;
  GPDF_Result read;
  GPDFSCENE_Result result = entry(doc, object, "ToUnicode", &value);

  if (result != GPDFSCENE_OK ||
      gpdf_object_type(value) != GPDF_OBJECT_STREAM) {
    return result;
  }
  read = gpdf_doc_stream_decode(doc, value, &data);
  if (read != GPDF_OK) {
    return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
  }
  result = gpdfscene_tounicode_parse(
      allocator, data.data, data.length, &font->to_unicode);
  gpdf_decoded_clear(&data, gpdf_doc_allocator(doc));
  return result;
}

/* The names of a simple font's codes. */
static GPDFSCENE_Result keep_names(const GPDF_Allocator * allocator,
    const Encoding * encoding, gpdfscene_Font * font) {
  unsigned code;
  font->encoded =
      allocator->calloc_fn(allocator->ctx, 256, sizeof *font->encoded);
  if (!font->encoded) {
    return GPDFSCENE_ERR_OOM;
  }
  for (code = 0; code < 256; code++) {
    const char * name = stated_name(encoding, code);
    if (name && strlen(name) < NAME_SIZE) {
      memcpy(font->encoded[code], name, strlen(name) + 1);
    }
  }
  return GPDFSCENE_OK;
}

/*
 * The character the program's `cmap` maps to `glyph`: the lowest, one of the
 * private use area only where there is no other.  A font stood in for has
 * glyphs of another numbering, and is not asked.
 */
static size_t from_program(const gpdfscene_Font * font, uint32_t glyph,
    uint32_t * out, GPDFSCENE_Text_Source * source) {
  /* The map is made once; the font is otherwise not changed. */
  gpdfscene_Font * own = (gpdfscene_Font *)font;

  if (!font->program || font->substituted || !glyph ||
      glyph >= MOST_REVERSED) {
    return 0;
  }
  if (!own->reversed) {
    GFNT_CmapSubtable table;
    GFNT_Error error;
    uint32_t c;

    own->reversed = true;
    if (gfnt_face_cmap_best(font->program, &table, &error) != GFNT_OK ||
        !(table.platform_id == 0 ||
            (table.platform_id == 3 &&
                (table.encoding_id == 1 || table.encoding_id == 10)))) {
      return 0;
    }
    own->reverse = font->allocator->calloc_fn(
        font->allocator->ctx, MOST_REVERSED, sizeof *own->reverse);
    if (!own->reverse) {
      return 0; /* The text is then unknown, not wrong. */
    }
    for (c = 0x20; c <= LAST_REVERSED; c++) {
      uint32_t at = 0;
      const bool private_use = c >= 0xE000 && c <= 0xF8FF;
      if ((c >= 0xD800 && c <= 0xDFFF) ||
          gfnt_cmap_lookup(font->program, &table, c, &at, &error) !=
              GFNT_OK ||
          !at || at >= MOST_REVERSED) {
        continue;
      }
      if (!own->reverse[at] ||
          (!private_use && own->reverse[at] >= 0xE000 &&
              own->reverse[at] <= 0xF8FF)) {
        own->reverse[at] = c;
      }
    }
  }
  if (!own->reverse || !own->reverse[glyph]) {
    return 0;
  }
  out[0] = own->reverse[glyph];
  *source = GPDFSCENE_TEXT_FONT_CMAP;
  return 1;
}

/* A lone Latin ligature, U+FB00 to U+FB06, as the letters it joins.  A glyph
 * name or a `cmap` read backwards names the shape drawn; the text is the
 * letters. */
static size_t spelled(uint32_t * out, size_t count) {
  static const char * const letters[7] = {
      "ff", "fi", "fl", "ffi", "ffl", "st", "st"};
  if (count != 1 || out[0] < 0xFB00 || out[0] > 0xFB06) {
    return count;
  }
  const char * s = letters[out[0] - 0xFB00];
  for (count = 0; s[count]; count++) {
    out[count] = (uint8_t)s[count];
  }
  return count;
}

size_t gpdfscene_font_characters(const gpdfscene_Font * font,
    const gpdfscene_Code * code, uint32_t * out,
    GPDFSCENE_Text_Source * source) {
  const char * name = NULL;
  char * made = NULL;
  GFNT_Error error;
  size_t count = 0;

  *source = GPDFSCENE_TEXT_UNKNOWN;
  if (font->to_unicode) {
    count = gpdfscene_tounicode_lookup(font->to_unicode, code->code, out);
    if (count) {
      *source = GPDFSCENE_TEXT_TO_UNICODE;
      return count;
    }
  }
  if (font->collection) {
    count = gpdfscene_tounicode_lookup(font->collection, code->cid, out);
    /* U+FFFD is the map saying it does not know. */
    if (count && !(count == 1 && out[0] == 0xFFFD)) {
      *source = GPDFSCENE_TEXT_COLLECTION;
      return count;
    }
  }
  if (font->cmap || code->code > 255) {
    return spelled(out, from_program(font, code->glyph, out, source));
  }
  if (font->names) {
    name = font->names[code->code];
  }
  else if (font->encoded && font->encoded[code->code][0]) {
    name = font->encoded[code->code];
  }
  else if (font->program &&
      gfnt_face_glyph_name(
          font->program, code->glyph, NULL, &made, NULL, &error) == GFNT_OK) {
    /* The program's own encoding chose the glyph: its name says which. */
    name = made;
  }
  if (name && name[0] &&
      gfnt_glyph_name_to_unicode(name, font->dingbats, out,
          GPDFSCENE_MOST_CHARACTERS, &count, &error) != GFNT_OK) {
    count = 0;
  }
  if (!count && font->fallback >= 0 &&
      !(font->symbolic && font->program)) {
    name = gfnt_pdf_encoding_glyph_name(
        (GFNT_PdfEncoding)font->fallback, (uint8_t)code->code);
    if (name && name[0] &&
        gfnt_glyph_name_to_unicode(name, font->dingbats, out,
            GPDFSCENE_MOST_CHARACTERS, &count, &error) != GFNT_OK) {
      count = 0;
    }
  }
  gfnt_glyph_name_free(NULL, made);
  if (count) {
    *source = GPDFSCENE_TEXT_GLYPH_NAME;
    return spelled(out, count);
  }
  return spelled(out, from_program(font, code->glyph, out, source));
}

void gpdfscene_font_reach(
    const gpdfscene_Font * font, double * ascent, double * descent) {
  *ascent = font->ascent;
  *descent = font->descent;
}

const GSHSCENE_Resource * gpdfscene_font_face(const gpdfscene_Font * font) {
  return font->face;
}

const struct gpdfscene_Cmap * gpdfscene_font_cmap(
    const gpdfscene_Font * font) {
  return font->cmap;
}

const GFNT_Face * gpdfscene_font_program(const gpdfscene_Font * font) {
  return font->program;
}

bool gpdfscene_font_vertical(const gpdfscene_Font * font) {
  return font->cmap && gpdfscene_cmap_vertical(font->cmap);
}

/* A font stood in for has its own widths, and the document's place the
 * glyphs: draw each as wide as the document says (9.2.4). */
static void fit(const gpdfscene_Font * font, gpdfscene_Code * code) {
  GFNT_Error error;
  int32_t advance = 0;
  double own;
  double by;

  if (!font->substituted || !font->upem || !code->glyph ||
      gfnt_face_glyph_advance(
          font->program, code->glyph, NULL, &advance, &error) != GFNT_OK ||
      advance <= 0 || !(code->advance > 0)) {
    return;
  }
  own = (double)advance * 1000.0 / font->upem;
  by = code->advance / own;
  /* A hundredth is rounding in the widths, not another shape. */
  if (by < 0.99 || by > 1.01) {
    code->fit = by < 0.25 ? 0.25 : by > 4 ? 4 : by;
  }
}

/* The glyph the font has for a character in vertical writing: its `vert`
 * form where it has one, as for a bracket or a full stop.  A document that
 * embeds its font names those glyphs itself; a stand-in's are found by
 * character, so they have to be asked for.  False for a failed allocation. */
static bool upright(
    const gpdfscene_Font * font, uint32_t character, uint32_t * glyph) {
  GFNT_ShapeOptions options;
  GFNT_ShapedRun run;
  GFNT_Error error;
  memset(&options, 0, sizeof options);
  memset(&run, 0, sizeof run);
  options.direction = GFNT_DIRECTION_TTB;
  const GFNT_Result result = gfnt_face_shape(
      font->program, &character, 1, &options, NULL, &run, &error);
  /* A face whose layout cannot be read keeps the horizontal form. */
  if (result == GFNT_OK && run.count == 1 && run.glyphs[0].glyph) {
    *glyph = run.glyphs[0].glyph;
  }
  gfnt_shaped_run_free(&run);
  return result != GFNT_ERR_OOM;
}

bool gpdfscene_font_next(const gpdfscene_Font * font, const uint8_t * bytes,
    size_t length, size_t * at, gpdfscene_Code * out) {
  unsigned size = 1;
  uint32_t cid;
  const Metrics * m;
  bool whole = true;

  memset(out, 0, sizeof *out);
  out->fit = 1;
  if (font->names) {
    const uint8_t code = bytes[(*at)++];
    out->glyph = out->code = code;
    out->advance = font->width[code] * font->matrix[0] * 1000;
    out->spaced = code == ' ';
    return true;
  }
  if (!font->cmap) {
    const uint8_t code = bytes[(*at)++];
    out->code = code;
    out->glyph = font->glyph[code];
    out->advance = font->width[code];
    out->spaced = code == ' ';
    fit(font, out);
    return true;
  }
  {
    const size_t start = *at;
    cid = gpdfscene_cmap_next(font->cmap, bytes, length, at, &size);
    out->cid = cid;
    out->spaced = size == 1 && bytes[start] == ' ';
    for (size_t b = start; b < *at; b++) {
      out->code = (out->code << 8) | bytes[b];
    }
  }
  if (font->by_character) {
    uint32_t characters[GPDFSCENE_MOST_CHARACTERS];
    GPDFSCENE_Text_Source source;
    GFNT_Error error;
    if (!font->has_unicode ||
        !gpdfscene_font_characters(font, out, characters, &source) ||
        gfnt_cmap_lookup(font->program, &font->unicode, characters[0],
            &out->glyph, &error) != GFNT_OK) {
      out->glyph = 0;
    }
    out->missing = !out->glyph;
    if (out->glyph && gpdfscene_cmap_vertical(font->cmap)) {
      whole = upright(font, characters[0], &out->glyph);
    }
  }
  else if (font->cid_keyed) {
    GFNT_Error error;
    if (gfnt_face_glyph_for_cid(font->program, cid, &out->glyph, &error) !=
        GFNT_OK) {
      out->glyph = 0;
    }
  }
  else if (font->gids) {
    out->glyph = cid < font->gid_count
        ? (uint32_t)(font->gids[2 * cid] << 8 | font->gids[2 * cid + 1])
        : 0;
  }
  else {
    out->glyph = cid;
  }
  m = metrics_of(&font->widths, cid);
  out->advance = m ? m->value[0] : font->missing;
  if (gpdfscene_cmap_vertical(font->cmap)) {
    const double across = out->advance;
    m = metrics_of(&font->vertical, cid);
    out->advance = m ? m->value[0] : font->v_w;
    out->x = -(m ? m->value[1] : across / 2);
    out->y = -(m ? m->value[2] : font->v_y);
  }
  else {
    fit(font, out);
  }
  return whole;
}

static GPDFSCENE_Result load_type3(GPDF_Doc * doc,
    const GPDF_Allocator * allocator, const GPDF_Object * object,
    gpdfscene_Font * font) {
  const GPDF_Object * matrix = NULL;
  Encoding * encoding;
  bool stated = false;
  unsigned i;
  GPDFSCENE_Result result = entry(doc, object, "CharProcs", &font->procs);

  if (result != GPDFSCENE_OK ||
      gpdf_object_type(font->procs) != GPDF_OBJECT_DICTIONARY) {
    return result;
  }
  result = entry(doc, object, "Resources", &font->resources);
  if (gpdf_object_type(font->resources) != GPDF_OBJECT_DICTIONARY) {
    font->resources = NULL;
  }
  if (result == GPDFSCENE_OK) {
    result = entry(doc, object, "FontMatrix", &matrix);
  }
  font->matrix[0] = font->matrix[3] = 0.001;
  if (result == GPDFSCENE_OK && gpdf_array_count(matrix) == 6) {
    for (i = 0; result == GPDFSCENE_OK && i < 6; i++) {
      const GPDF_Object * value = NULL;
      result = item(doc, matrix, i, &value);
      (void)gpdf_object_number(value, &font->matrix[i]);
    }
  }
  if (result == GPDFSCENE_OK) {
    result = read_widths(doc, object, NULL, font->width, &stated);
  }
  if (result != GPDFSCENE_OK) {
    return result;
  }
  encoding = allocator->calloc_fn(allocator->ctx, 1, sizeof *encoding);
  if (!encoding) {
    return GPDFSCENE_ERR_OOM;
  }
  result = read_encoding(doc, object, encoding);
  if (result == GPDFSCENE_OK) {
    font->names =
        allocator->calloc_fn(allocator->ctx, 256, sizeof *font->names);
    if (font->names) {
      memcpy(font->names, encoding->differences, sizeof encoding->differences);
    }
    else {
      result = GPDFSCENE_ERR_OOM;
    }
  }
  allocator->free_fn(allocator->ctx, encoding);
  return result;
}

const double * gpdfscene_font_glyph_matrix(const gpdfscene_Font * font) {
  return font->names ? font->matrix : NULL;
}

const GPDF_Object * gpdfscene_font_glyph_resources(
    const gpdfscene_Font * font) {
  return font->resources;
}

GPDFSCENE_Result gpdfscene_font_glyph_stream(GPDF_Doc * doc,
    const gpdfscene_Font * font, uint8_t code, const GPDF_Object ** out,
    GPDF_Ref * ref) {
  const GPDF_Object * written;
  GPDF_Result read;
  const size_t length = strlen(font->names[code]);

  *out = NULL;
  if (!length) {
    return GPDFSCENE_OK;
  }
  written = gpdf_dictionary_find_bytes(font->procs, font->names[code], length);
  read = gpdf_doc_get(doc, written, out);
  if (read != GPDF_OK || gpdf_object_type(*out) != GPDF_OBJECT_STREAM ||
      gpdf_object_reference(written, ref) != GPDF_OK) {
    *out = NULL;
  }
  return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
}

GPDFSCENE_Result gpdfscene_font_type3_widths(GPDF_Doc * doc,
    const GPDF_Allocator * allocator, const gpdfscene_Font * font,
    uint8_t code, bool * differ) {
  const GPDF_Object * stream = NULL;
  GPDF_Ref ref;
  GPDF_Decoded data;
  GPDF_Content * content = NULL;
  GPDF_Operation op;
  double width = 0;

  *differ = false;
  GPDFSCENE_Result result =
      gpdfscene_font_glyph_stream(doc, font, code, &stream, &ref);
  if (result != GPDFSCENE_OK || !stream) {
    return result;
  }
  GPDF_Result read = gpdf_doc_stream_decode(doc, stream, &data);
  if (read != GPDF_OK) {
    return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
  }
  read = gpdf_content_create(
      allocator, NULL, NULL, data.data, data.length, &content);
  if (read == GPDF_OK) {
    read = gpdf_content_next(content, &op);
  }
  /* A glyph's content begins by saying its width: `d0` or `d1`. */
  if (read == GPDF_OK && op.name && op.count && op.name_length == 2 &&
      op.name[0] == 'd' && (op.name[1] == '0' || op.name[1] == '1') &&
      gpdf_object_number(op.operands[0], &width) == GPDF_OK) {
    *differ =
        fabs((width - font->width[code]) * font->matrix[0]) > 0.001;
  }
  gpdf_content_destroy(content);
  gpdf_decoded_clear(&data, gpdf_doc_allocator(doc));
  return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
}

GPDFSCENE_Result gpdfscene_font_load(GPDF_Doc * doc, GSHSCENE_Store * store,
    const GPDF_Allocator * allocator, const GPDF_Object * object,
    GPDFSCENE_Find_Font find_font, void * find_font_user,
    const void * cmap_data, size_t cmap_data_size,
    const GFNT_Limits * font_limits, gpdfscene_Font ** out) {
  const gpdfscene_Pack pack = {cmap_data, cmap_data_size};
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
  if (font) {
    font->allocator = allocator;
    font->limits = font_limits;
    font->object = object;
  }
  if (!font) {
    return GPDFSCENE_ERR_OOM;
  }
  font->fallback = -1;
  font->ascent = 800;
  font->descent = -200;
  result = read_to_unicode(doc, allocator, object, font);
  if (result == GPDFSCENE_OK) {
    result = entry(doc, object, "Subtype", &subtype);
  }
  if (result == GPDFSCENE_OK && is_name(subtype, "Type0")) {
    result = load_composite(doc, store, allocator, object, &pack, find_font,
        find_font_user, font);
  }
  else if (result == GPDFSCENE_OK && is_name(subtype, "Type3")) {
    result = load_type3(doc, allocator, object, font);
  }
  else if (result == GPDFSCENE_OK && (is_name(subtype, "Type1") ||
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
    if (result == GPDFSCENE_OK) {
      result = read_reach(doc, descriptor, font);
    }
    if (result == GPDFSCENE_OK) {
      const bool symbolic = bits >= 0 && bits < 4294967296.0 &&
          ((uint32_t)bits & SYMBOLIC);
      const GPDF_Object * base_font = NULL;
      encoding =
          allocator->calloc_fn(allocator->ctx, 1, sizeof *encoding);
      result = encoding ? read_encoding(doc, object, encoding)
                        : GPDFSCENE_ERR_OOM;
      if (result == GPDFSCENE_OK) {
        result = keep_names(allocator, encoding, font);
      }
      if (result == GPDFSCENE_OK) {
        const GPDF_Object * stated = NULL;
        result = entry(doc, object, "Encoding", &stated);
        font->has_encoding = gpdf_object_type(stated) != GPDF_OBJECT_NULL;
      }
      if (result == GPDFSCENE_OK) {
        const uint8_t * bytes = NULL;
        size_t length = 0;
        result = entry(doc, object, "BaseFont", &base_font);
        font->dingbats =
            gpdf_object_name(base_font, &bytes, &length) == GPDF_OK &&
            length >= 12 &&
            memcmp(bytes + length - 12, "ZapfDingbats", 12) == 0;
        /* A subset's name has a tag before these, so the end is compared. */
        if (font->dingbats) {
          font->fallback = GFNT_PDF_ENCODING_ZAPF_DINGBATS;
        }
        else if (bytes && length >= 6 &&
            memcmp(bytes + length - 6, "Symbol", 6) == 0) {
          font->fallback = GFNT_PDF_ENCODING_SYMBOL;
        }
        else {
          font->symbolic = symbolic;
          font->fallback = GFNT_PDF_ENCODING_STANDARD;
        }
      }
      if (result == GPDFSCENE_OK &&
          gpdf_object_type(program) == GPDF_OBJECT_STREAM) {
        result = load_program(doc, store, program, encoding, symbolic,
            is_name(subtype, "TrueType"), widths_stated, font);
      }
      if (result == GPDFSCENE_OK && !font->face && find_font) {
        result = substitute(doc, store, object, descriptor, encoding,
            symbolic, widths_stated, find_font, find_font_user, font);
      }
      if (result == GPDFSCENE_OK && !widths_stated &&
          gpdf_object_type(program) != GPDF_OBJECT_STREAM) {
        standard_widths(doc, object, encoding, font);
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

void gpdfscene_font_facts(const gpdfscene_Font * font,
    const gpdfscene_Code * code, gpdfscene_Facts * out) {
  GFNT_Error error;
  char * name = NULL;
  int32_t advance = 0;

  memset(out, 0, sizeof *out);
  out->object = font->object;
  out->type3 = font->names != NULL;
  out->composite = font->cmap != NULL;
  out->own = -1;
  out->stated = code->advance;
  if (font->cmap && gpdfscene_cmap_vertical(font->cmap)) {
    const Metrics * m = metrics_of(&font->widths, code->cid);
    out->stated = m ? m->value[0] : font->missing;
  }
  if (out->type3) {
    out->embedded = out->present = true;
    return;
  }
  out->embedded = font->face && !font->substituted;
  if (!out->embedded) {
    return;
  }
  size_t glyphs = 0;
  (void)gfnt_face_num_glyphs(font->program, &glyphs, &error);
  out->present = code->glyph > 0 && code->glyph < glyphs;
  if (font->cmap) {
    /* CID 0 is the undefined character, whatever glyph stands for it. */
    /* A CID no glyph of a CID-keyed program has draws `.notdef`. */
    out->notdef = code->cid == 0 || (font->cid_keyed && !code->glyph);
    out->present = out->present || code->cid == 0;
  }
  else if (font->has_encoding && !font->symbolic && code->code < 32 &&
      !(font->encoded && font->encoded[code->code][0])) {
    /* A control code an encoding does not name draws `.notdef`, whatever
     * the program's character map offers for it. */
    out->present = true;
    out->notdef = true;
    if (gfnt_face_glyph_advance(
            font->program, 0, NULL, &advance, &error) == GFNT_OK &&
        font->upem) {
      out->own = (double)advance * 1000.0 / font->upem;
      return;
    }
  }
  else if (!code->glyph) {
    /* Named `.notdef`, or a glyph the program does not have. */
    out->notdef = out->present = font->encoded &&
        strcmp(font->encoded[code->code], ".notdef") == 0;
  }
  else if (gfnt_face_glyph_name(
               font->program, code->glyph, NULL, &name, NULL, &error) ==
      GFNT_OK) {
    out->notdef = strcmp(name, ".notdef") == 0;
    (void)snprintf(out->name, sizeof out->name, "%s", name);
    gfnt_glyph_name_free(NULL, name);
  }
  if (!font->upem) {
    return;
  }
  if (gfnt_face_glyph_advance(
          font->program, code->glyph, NULL, &advance, &error) == GFNT_OK) {
    out->own = (double)advance * 1000.0 / font->upem;
  }
  else {
    /* A bare CFF or Type 1 program states advances in its charstrings. */
    GFNT_CharstringMetrics metrics;
    memset(&metrics, 0, sizeof metrics);
    if (gfnt_face_glyph_charstring_metrics(
            font->program, code->glyph, &metrics, &error) == GFNT_OK) {
      out->own = (double)metrics.width / 65536.0 * 1000.0 / font->upem;
    }
  }
}

bool gpdfscene_charset_lists(
    const uint8_t * set, size_t length, const char * name) {
  const size_t wanted = strlen(name);
  for (size_t i = 0; i + wanted < length; i++) {
    if (set[i] == '/' && memcmp(set + i + 1, name, wanted) == 0 &&
        (i + 1 + wanted == length || set[i + 1 + wanted] == '/' ||
            set[i + 1 + wanted] <= ' ')) {
      return true;
    }
  }
  return false;
}

/* Whether every name of a `/CharSet` is a glyph of the program. */
static bool present(const GFNT_Face * face, const uint8_t * set,
    size_t length) {
  size_t at = 0;
  while (at < length) {
    char name[128];
    size_t used = 0;
    uint32_t glyph = 0;
    GFNT_Error error;
    if (set[at++] != '/') {
      continue;
    }
    while (at < length && set[at] != '/' && set[at] > ' ') {
      if (used + 1 < sizeof name) {
        name[used++] = (char)set[at];
      }
      at++;
    }
    name[used] = '\0';
    if (used && strcmp(name, ".notdef") &&
        (gfnt_face_glyph_for_name(face, name, &glyph, &error) != GFNT_OK ||
            !glyph)) {
      return false;
    }
  }
  return true;
}

/* Whether a `/CIDSet` has the bit of `cid`. */
static bool marked(const GPDF_Decoded * set, uint32_t cid) {
  return cid / 8 < set->length && (set->data[cid / 8] & (0x80 >> (cid % 8)));
}

/* Whether a glyph draws anything, by the box its program states. */
static bool drawn(const GFNT_Face * face, uint32_t glyph) {
  GFNT_Box box;
  GFNT_Error error;
  memset(&box, 0, sizeof box);
  return gfnt_face_glyph_stated_box(face, glyph, &box, &error) == GFNT_OK &&
      box.x_min < box.x_max && box.y_min < box.y_max;
}

GPDFSCENE_Result gpdfscene_font_subset(GPDF_Doc * doc,
    const gpdfscene_Font * font, bool * charset, bool * cidset) {
  const GPDF_Object * dictionary = font->object;
  const GPDF_Object * descendants = NULL;
  const GPDF_Object * descriptor = NULL;
  const GPDF_Object * value = NULL;
  const uint8_t * set = NULL;
  size_t length = 0;
  size_t glyphs = 0;
  GFNT_Error error;
  GPDFSCENE_Result result = GPDFSCENE_OK;

  *charset = *cidset = true;
  if (font->names || !font->face || font->substituted) {
    return GPDFSCENE_OK;
  }
  if (font->cmap) {
    result = entry(doc, dictionary, "DescendantFonts", &descendants);
    if (result == GPDFSCENE_OK) {
      result = item(doc, descendants, 0, &dictionary);
    }
  }
  if (result == GPDFSCENE_OK) {
    result = entry(doc, dictionary, "FontDescriptor", &descriptor);
  }
  if (result != GPDFSCENE_OK) {
    return result;
  }
  /* Only a subset is held to this: one whose name has six capitals and a
   * plus before it. */
  result = entry(doc, font->object, "BaseFont", &value);
  if (result != GPDFSCENE_OK) {
    return result;
  }
  if (gpdf_object_name(value, &set, &length) != GPDF_OK || length < 7 ||
      set[6] != '+') {
    return GPDFSCENE_OK;
  }
  for (size_t i = 0; i < 6; i++) {
    if (set[i] < 'A' || set[i] > 'Z') {
      return GPDFSCENE_OK;
    }
  }
  set = NULL;
  length = 0;
  (void)gfnt_face_num_glyphs(font->program, &glyphs, &error);
  result = entry(doc, descriptor, "CharSet", &value);
  if (result == GPDFSCENE_OK && !font->cmap &&
      gpdf_object_string(value, &set, &length) == GPDF_OK) {
    *charset = present(font->program, set, length);
    for (uint32_t glyph = 0; *charset && glyph < glyphs; glyph++) {
      char * name = NULL;
      if (gfnt_face_glyph_name(
              font->program, glyph, NULL, &name, NULL, &error) == GFNT_OK) {
        *charset = strcmp(name, ".notdef") == 0 || gpdfscene_charset_lists(set, length, name);
        gfnt_glyph_name_free(NULL, name);
      }
    }
  }
  if (result == GPDFSCENE_OK) {
    result = entry(doc, descriptor, "CIDSet", &value);
  }
  if (result == GPDFSCENE_OK && font->cmap &&
      gpdf_object_type(value) == GPDF_OBJECT_STREAM) {
    GPDF_Decoded data;
    const GPDF_Result read = gpdf_doc_stream_decode(doc, value, &data);
    if (read != GPDF_OK) {
      return read == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
    }
    if (font->cid_keyed) {
      for (uint32_t cid = 1; *cidset && cid < 65536; cid++) {
        uint32_t glyph = 0;
        if (gfnt_face_glyph_for_cid(font->program, cid, &glyph, &error) ==
                GFNT_OK &&
            glyph) {
          *cidset = marked(&data, cid);
        }
      }
    }
    else if (font->gid_count) {
      for (uint32_t cid = 1; *cidset && cid < font->gid_count; cid++) {
        const uint8_t * pair = font->gids + 2 * (size_t)cid;
        const uint32_t glyph = (uint32_t)(pair[0] << 8 | pair[1]);
        if (glyph && drawn(font->program, glyph)) {
          *cidset = marked(&data, cid);
        }
      }
    }
    else {
      for (uint32_t glyph = 1; *cidset && glyph < glyphs; glyph++) {
        if (drawn(font->program, glyph)) {
          *cidset = marked(&data, glyph);
        }
      }
    }
    gpdf_decoded_clear(&data, gpdf_doc_allocator(doc));
  }
  return result;
}

void gpdfscene_font_destroy(
    const GPDF_Allocator * allocator, gpdfscene_Font * font) {
  if (font) {
    gshscene_resource_release(font->face);
    gfnt_scene_font_destroy(font->scene);
    gpdfscene_cmap_destroy(allocator, font->cmap);
    gpdfscene_tounicode_destroy(allocator, font->to_unicode);
    gpdfscene_tounicode_destroy(allocator, font->collection);
    if (font->reverse) {
      allocator->free_fn(allocator->ctx, font->reverse);
    }
    if (font->encoded) {
      allocator->free_fn(allocator->ctx, font->encoded);
    }
    if (font->names) {
      allocator->free_fn(allocator->ctx, font->names);
    }
    if (font->widths.items) {
      allocator->free_fn(allocator->ctx, font->widths.items);
    }
    if (font->vertical.items) {
      allocator->free_fn(allocator->ctx, font->vertical.items);
    }
    if (font->gids) {
      allocator->free_fn(allocator->ctx, font->gids);
    }
    allocator->free_fn(allocator->ctx, font);
  }
}
