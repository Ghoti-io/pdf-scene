/**
 * @file
 *
 * Appearances of form fields (ISO 32000-1 12.5.5, 12.7.3.3, 12.7.4).
 *
 * SPDX-License-Identifier: LGPL-3.0-only
 * Copyright (C) 2026 Corey Pennycuff
 */

#include <ghoti.io/pdf-scene/appearance.h>

#include <ghoti.io/pdf/text.h>
#include <ghoti.io/pdf/annotation.h>
#include <ghoti.io/pdf/content.h>
#include <ghoti.io/pdf/edit.h>
#include <ghoti.io/pdf/form.h>
#include <ghoti.io/shape-scene/resource.h>

#include <stdio.h>
#include <string.h>

#include "../text/font.h"

enum {
  COMB = 1 << 24,
  MOST_DA = 512,
  MOST_SIZE = 1000,
  MOST_TEXT = 32768,
  CURVE = 5523 /* Ten-thousandths of the radius, for a quarter circle. */
};

/* A content stream being written; `bad` once it could not grow. */
typedef struct {
  const GPDF_Allocator * allocator;
  char * data;
  size_t length;
  size_t capacity;
  bool bad;
} Buffer;

static void add_bytes(Buffer * out, const void * data, size_t length) {
  if (out->bad || !length) {
    return;
  }
  if (length > out->capacity - out->length) {
    size_t capacity = (out->capacity + length) * 2 + 64;
    char * grown = out->allocator->realloc_fn(
        out->allocator->ctx, out->data, capacity);
    if (!grown) {
      out->bad = true;
      return;
    }
    out->data = grown;
    out->capacity = capacity;
  }
  memcpy(out->data + out->length, data, length);
  out->length += length;
}

static void add(Buffer * out, const char * text) {
  add_bytes(out, text, strlen(text));
}

/* A number and the space after it, to four places and in no locale. */
static void num(Buffer * out, double value) {
  char text[48];
  const double magnitude = value < 0 ? -value : value;
  const long long whole =
      magnitude < 1e9 ? (long long)(magnitude * 10000 + 0.5) : 0;
  snprintf(text, sizeof text, "%s%lld.%04lld ",
      value < 0 && whole ? "-" : "", whole / 10000, whole % 10000);
  add(out, text);
}

static void rectangle(Buffer * out, double x, double y, double w, double h) {
  num(out, x);
  num(out, y);
  num(out, w);
  num(out, h);
  add(out, "re\n");
}

static void circle(Buffer * out, double x, double y, double r) {
  const double k = r * CURVE / 10000.0;
  const double p[][6] = {{x + r, y + k, x + k, y + r, x, y + r},
      {x - k, y + r, x - r, y + k, x - r, y},
      {x - r, y - k, x - k, y - r, x, y - r},
      {x + k, y - r, x + r, y - k, x + r, y}};
  int i, j;
  num(out, x + r);
  num(out, y);
  add(out, "m\n");
  for (i = 0; i < 4; i++) {
    for (j = 0; j < 6; j++) {
      num(out, p[i][j]);
    }
    add(out, "c\n");
  }
}

/* A closed outline about (`x`, `y`), its points in units of `r`. */
static void polygon(Buffer * out, double x, double y, double r,
    const double (*points)[2], size_t count) {
  size_t i;
  for (i = 0; i < count; i++) {
    num(out, x + points[i][0] * r);
    num(out, y + points[i][1] * r);
    add(out, i ? "l\n" : "m\n");
  }
  add(out, "h\n");
}

/* The mark of a button, by the ZapfDingbats letter `MK` `CA` states it with:
 * a check, a circle, a cross, a diamond or a square. */
static void mark(Buffer * out, char letter, double x, double y, double r) {
  static const double check[][2] = {{-0.7, 0.05}, {-0.45, 0.3},
      {-0.2, 0.05}, {0.5, 0.65}, {0.75, 0.4}, {-0.2, -0.6}};
  static const double cross[][2] = {{-0.6, 0.4}, {-0.4, 0.6}, {0, 0.2},
      {0.4, 0.6}, {0.6, 0.4}, {0.2, 0}, {0.6, -0.4}, {0.4, -0.6}, {0, -0.2},
      {-0.4, -0.6}, {-0.6, -0.4}, {-0.2, 0}};
  static const double diamond[][2] = {{0, 0.7}, {0.7, 0}, {0, -0.7},
      {-0.7, 0}};
  static const double square[][2] = {{-0.55, -0.55}, {0.55, -0.55},
      {0.55, 0.55}, {-0.55, 0.55}};
  if (letter == 'l') {
    circle(out, x, y, r * 0.5);
  }
  else if (letter == '8') {
    polygon(out, x, y, r, cross, sizeof cross / sizeof *cross);
  }
  else if (letter == 'u') {
    polygon(out, x, y, r, diamond, sizeof diamond / sizeof *diamond);
  }
  else if (letter == 'n') {
    polygon(out, x, y, r, square, sizeof square / sizeof *square);
  }
  else {
    polygon(out, x, y, r * 0.8, check, sizeof check / sizeof *check);
  }
}

/* Everything one call keeps. */
typedef struct {
  GPDF_Doc * doc;
  const GPDF_Allocator * allocator;
  const GPDFSCENE_Appearance_Options * options;
  GPDFSCENE_Appearance_Report report;
  GSHSCENE_Store * store;
  GPDF_Arena * arena;
  const GPDF_Object * fonts; /* The form's `DR` `Font`, or NULL. */
} Maker;

static GPDFSCENE_Result from_pdf(GPDF_Result result) {
  return result == GPDF_OK ? GPDFSCENE_OK
      : result == GPDF_ERR_OOM ? GPDFSCENE_ERR_OOM
      : result == GPDF_ERR_LIMIT ? GPDFSCENE_ERR_LIMIT
                                 : GPDFSCENE_ERR_INVALID;
}

/* An entry of a dictionary, followed; NULL where there is none to read. */
static const GPDF_Object * entry(
    Maker * maker, const GPDF_Object * dictionary, const char * key) {
  const GPDF_Object * out = NULL;
  return dictionary &&
          gpdf_doc_dictionary_get(maker->doc, dictionary, key, &out) == GPDF_OK
      ? out
      : NULL;
}

static double number_at(
    Maker * maker, const GPDF_Object * array, size_t at, double otherwise) {
  const GPDF_Object * object = NULL;
  double value = 0;
  return gpdf_doc_get(maker->doc, gpdf_array_get(array, at), &object) ==
              GPDF_OK &&
          gpdf_object_number(object, &value) == GPDF_OK
      ? value
      : otherwise;
}

/* The operator that sets a color of `count` components; false for another. */
static bool color(Maker * maker, Buffer * out, const GPDF_Object * array,
    bool stroke) {
  const size_t count = gpdf_array_count(array);
  size_t i;
  if (count != 1 && count != 3 && count != 4) {
    return false;
  }
  for (i = 0; i < count; i++) {
    num(out, number_at(maker, array, i, 0));
  }
  add(out,
      count == 1       ? (stroke ? "G\n" : "g\n")
          : count == 3 ? (stroke ? "RG\n" : "rg\n")
                       : (stroke ? "K\n" : "k\n"));
  return true;
}

/* What `DA` sets: a font, its size, and the operators that color the text. */
typedef struct {
  char font[128];
  double size;
  Buffer color;
} Appearance;

static GPDFSCENE_Result read_da(
    Maker * maker, const char * text, Appearance * out) {
  GPDF_Content * content = NULL;
  GPDF_Operation op;
  const size_t length = text ? strlen(text) : 0;

  if (!length || length > MOST_DA) {
    return GPDFSCENE_OK;
  }
  if (gpdf_content_create(maker->allocator, NULL, NULL, text, length,
          &content) != GPDF_OK) {
    return GPDFSCENE_ERR_OOM;
  }
  while (gpdf_content_next(content, &op) == GPDF_OK && op.name) {
    const uint8_t * name = NULL;
    size_t n = 0;
    size_t i;
    double value = 0;
    if (!strcmp(op.name, "Tf") && op.count == 2 &&
        gpdf_object_name(op.operands[0], &name, &n) == GPDF_OK &&
        n < sizeof out->font && !memchr(name, 0, n)) {
      memcpy(out->font, name, n);
      out->font[n] = 0;
      (void)gpdf_object_number(op.operands[1], &value);
      out->size = value > 0 && value <= MOST_SIZE ? value : 0;
    }
    else if ((!strcmp(op.name, "g") && op.count == 1) ||
        (!strcmp(op.name, "rg") && op.count == 3) ||
        (!strcmp(op.name, "k") && op.count == 4)) {
      out->color.length = 0;
      for (i = 0; i < op.count; i++) {
        value = 0;
        (void)gpdf_object_number(op.operands[i], &value);
        num(&out->color, value);
      }
      add(&out->color, op.name);
      add(&out->color, "\n");
    }
  }
  gpdf_content_destroy(content);
  return out->color.bad ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
}

/* WinAnsiEncoding's codes from 128 to 159 (Annex D). */
static const uint16_t WIN[32] = {0x20AC, 0, 0x201A, 0x0192, 0x201E, 0x2026,
    0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017D, 0, 0,
    0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122,
    0x0161, 0x203A, 0x0153, 0, 0x017E, 0x0178};

static uint32_t utf8_next(const char * text, size_t * at) {
  const uint8_t * s = (const uint8_t *)text + *at;
  const int more = s[0] >= 0xF0 ? 3 : s[0] >= 0xE0 ? 2 : s[0] >= 0xC0 ? 1 : 0;
  uint32_t value = more ? s[0] & (0x3Fu >> more) : s[0];
  int i;
  for (i = 1; i <= more && (s[i] & 0xC0) == 0x80; i++) {
    value = value << 6 | (s[i] & 0x3F);
  }
  *at += (size_t)i;
  return value;
}

/* `text` in WinAnsiEncoding, or in its ASCII part where `ascii`.  Lines end
 * with a newline however the text ends them. */
static void encode(Maker * maker, const char * text, bool ascii,
    bool password, Buffer * out) {
  size_t at = 0;
  while (text && text[at] && out->length < MOST_TEXT) {
    uint32_t c = utf8_next(text, &at);
    uint8_t byte = '?';
    int i;
    if (c == '\r' && text[at] == '\n') {
      continue;
    }
    if (c == '\r' || c == '\n') {
      byte = '\n';
    }
    else if (password) {
      byte = '*';
    }
    else if (c >= 32 && c < 127) {
      byte = (uint8_t)c;
    }
    else {
      if (!ascii && c >= 160 && c < 256) {
        byte = (uint8_t)c;
      }
      for (i = 0; !ascii && i < 32; i++) {
        if (WIN[i] == c) {
          byte = (uint8_t)(128 + i);
        }
      }
      maker->report.replaced += byte == '?';
    }
    add_bytes(out, &byte, 1);
  }
}

/* The width of some codes, in thousandths of the size. */
static double width_of(
    const gpdfscene_Font * font, const char * bytes, size_t length) {
  double width = 0;
  size_t at = 0;
  while (font && at < length) {
    gpdfscene_Code code;
    gpdfscene_font_next(font, (const uint8_t *)bytes, length, &at, &code);
    width += code.advance;
  }
  return width;
}

static void show(Buffer * out, const char * bytes, size_t length, double x,
    double y, double * from) {
  size_t i;
  num(out, x - from[0]);
  num(out, y - from[1]);
  add(out, "Td (");
  from[0] = x;
  from[1] = y;
  for (i = 0; i < length; i++) {
    if (bytes[i] == '(' || bytes[i] == ')' || bytes[i] == '\\') {
      add(out, "\\");
    }
    add_bytes(out, bytes + i, 1);
  }
  add(out, ") Tj\n");
}

/* One line of `text` from `*at`, no wider than `room` thousandths where `wrap`,
 * broken at a space where there is one. */
static size_t line_of(const gpdfscene_Font * font, const char * text,
    size_t length, size_t * at, double room, bool wrap) {
  size_t end = *at;
  size_t space = 0;
  double width = 0;
  while (end < length && text[end] != '\n') {
    width += width_of(font, text + end, 1);
    if (wrap && width > room && end > *at) {
      if (text[end] != ' ' && space) {
        end = space;
      }
      break;
    }
    if (text[end] == ' ') {
      space = end;
    }
    end++;
  }
  {
    const size_t count = end - *at;
    *at = end;
    if (*at < length && (text[*at] == '\n' || text[*at] == ' ')) {
      ++*at;
    }
    return count;
  }
}

static size_t lines_of(const gpdfscene_Font * font, const char * text,
    size_t length, double room) {
  size_t at = 0;
  size_t count = 0;
  while (at < length) {
    (void)line_of(font, text, length, &at, room, true);
    count++;
  }
  return count;
}

/* The text of a text field or combo box, inside a box `w` by `h` less
 * `inset`. */
static void lay_out(const GPDF_Field * field, const gpdfscene_Font * font,
    const char * text, size_t length, double size, double w, double h,
    double inset, Buffer * out, double * size_out) {
  const bool multiline = field->type == GPDF_FIELD_TEXT &&
      (field->flags & GPDF_FIELD_MULTILINE);
  const bool comb = field->type == GPDF_FIELD_TEXT && (field->flags & COMB) &&
      field->max_length && !multiline;
  const double room = w - 2 * (inset + 1);
  const double whole = width_of(font, text, length);
  double from[2] = {0, 0};
  size_t at = 0;

  if (size <= 0 && multiline) {
    for (size = 12; size > 4 &&
         (double)lines_of(font, text, length, room * 1000 / size) * size *
                 1.15 >
             h - 2 * inset;
         size--) {
    }
  }
  else if (size <= 0) {
    size = (h - 2 * inset) * 0.66;
    if (!comb && whole > 0 && whole * size / 1000 > room) {
      size = room * 1000 / whole;
    }
    size = size < 4 ? 4 : size;
  }
  *size_out = size;
  if (comb) {
    const double cell = w / (double)field->max_length;
    for (at = 0; at < length && at < field->max_length; at++) {
      const double one = width_of(font, text + at, 1) * size / 1000;
      show(out, text + at, 1, cell * (double)at + (cell - one) / 2,
          (h - size) / 2 + size * 0.22, from);
    }
    return;
  }
  {
    double y = multiline ? h - inset - 1 - size * 0.9
                         : (h - size) / 2 + size * 0.22;
    do {
      const size_t start = at;
      const size_t count = line_of(
          font, text, length, &at, room * 1000 / size, multiline);
      const double wide = width_of(font, text + start, count) * size / 1000;
      double x = inset + 1;
      if (wide > 0 && field->quadding == 1) {
        x = (w - wide) / 2;
      }
      else if (wide > 0 && field->quadding == 2) {
        x = w - inset - 1 - wide;
      }
      show(out, text + start, count, x, y, from);
      y -= size * 1.15;
    } while (multiline && at < length && y > -size);
  }
}

static bool chosen(const GPDF_Field * field, const char * value) {
  size_t i;
  for (i = 0; i < field->value_count; i++) {
    if (value && !strcmp(field->values[i], value)) {
      return true;
    }
  }
  return false;
}

/* Add a form XObject of `content` to the document. */
static GPDFSCENE_Result add_form(Maker * maker, const Buffer * content,
    double w, double h, int turn, const GPDF_Object * resources,
    GPDF_Ref * out) {
  GPDF_Arena * arena = maker->arena;
  const GPDF_Object * keys[6];
  const GPDF_Object * values[6];
  const GPDF_Object * items[6];
  const GPDF_Object * dictionary = NULL;
  const GPDF_Object * stream = NULL;
  const double box[4] = {0, 0, w, h};
  /* `MK` `R` turns the widget's contents about its rectangle. */
  const int matrix[4] = {turn == 0 ? 1 : turn == 180 ? -1 : 0,
      turn == 90 ? 1 : turn == 270 ? -1 : 0,
      turn == 90 ? -1 : turn == 270 ? 1 : 0,
      turn == 0 ? 1 : turn == 180 ? -1 : 0};
  static const char * const names[] = {
      "Type", "Subtype", "BBox", "Matrix", "Resources"};
  GPDF_Result result = GPDF_OK;
  size_t count = resources ? 5 : 4;
  size_t i;

  for (i = 0; i < count && result == GPDF_OK; i++) {
    result = gpdf_object_new_name(
        arena, names[i], strlen(names[i]), &keys[i]);
  }
  if (result == GPDF_OK) {
    result = gpdf_object_new_name(arena, "XObject", 7, &values[0]);
  }
  if (result == GPDF_OK) {
    result = gpdf_object_new_name(arena, "Form", 4, &values[1]);
  }
  for (i = 0; i < 4 && result == GPDF_OK; i++) {
    result = gpdf_object_new_real(arena, box[i], &items[i]);
  }
  if (result == GPDF_OK) {
    result = gpdf_object_new_array(arena, items, 4, &values[2]);
  }
  for (i = 0; i < 4 && result == GPDF_OK; i++) {
    result = gpdf_object_new_integer(arena, matrix[i], &items[i]);
  }
  for (i = 4; i < 6 && result == GPDF_OK; i++) {
    result = gpdf_object_new_integer(arena, 0, &items[i]);
  }
  if (result == GPDF_OK) {
    result = gpdf_object_new_array(arena, items, 6, &values[3]);
  }
  values[4] = resources;
  if (result == GPDF_OK) {
    result =
        gpdf_object_new_dictionary(arena, keys, values, count, &dictionary);
  }
  if (result == GPDF_OK) {
    result = gpdf_object_new_stream(
        arena, dictionary, content->data, content->length, &stream);
  }
  if (result == GPDF_OK) {
    result = gpdf_doc_add(maker->doc, stream, out);
  }
  return from_pdf(result);
}

/* The form's `DR` `Font`, or NULL. */
static const GPDF_Object * form_fonts(Maker * maker) {
  const GPDF_Object * catalog =
      entry(maker, gpdf_doc_trailer(maker->doc), "Root");
  return entry(maker,
      entry(maker, entry(maker, catalog, "AcroForm"), "DR"), "Font");
}

/* A dictionary of one entry. */
static GPDF_Result one(Maker * maker, const char * key,
    const GPDF_Object * value, const GPDF_Object ** out) {
  const GPDF_Object * name = NULL;
  GPDF_Result result =
      gpdf_object_new_name(maker->arena, key, strlen(key), &name);
  return result == GPDF_OK
      ? gpdf_object_new_dictionary(maker->arena, &name, &value, 1, out)
      : result;
}

/* Helvetica in WinAnsiEncoding, for a `DA` that names no font of `DR`. */
static GPDF_Result helvetica(Maker * maker, const GPDF_Object ** out) {
  static const char * const pairs[][2] = {{"Type", "Font"},
      {"Subtype", "Type1"}, {"BaseFont", "Helvetica"},
      {"Encoding", "WinAnsiEncoding"}};
  const GPDF_Object * keys[4];
  const GPDF_Object * values[4];
  GPDF_Result result = GPDF_OK;
  int i;
  for (i = 0; i < 4 && result == GPDF_OK; i++) {
    result = gpdf_object_new_name(
        maker->arena, pairs[i][0], strlen(pairs[i][0]), &keys[i]);
    if (result == GPDF_OK) {
      result = gpdf_object_new_name(
          maker->arena, pairs[i][1], strlen(pairs[i][1]), &values[i]);
    }
  }
  return result == GPDF_OK
      ? gpdf_object_new_dictionary(maker->arena, keys, values, 4, out)
      : result;
}

/* A widget's dictionary; NULL where it has none to change.  What it points to
 * is lent until the document is next changed. */
static GPDF_Result widget_of(
    Maker * maker, GPDF_Ref ref, const GPDF_Object ** out) {
  const GPDF_Object * reference = NULL;
  GPDF_Result result;
  *out = NULL;
  if (!ref.number) {
    return GPDF_OK;
  }
  result = gpdf_object_new_reference(maker->arena, ref, &reference);
  return result == GPDF_OK ? gpdf_doc_get(maker->doc, reference, out) : result;
}

/* Point a widget's `AP` at its new forms, and `AS` at its state. */
static GPDFSCENE_Result attach(Maker * maker, GPDF_Ref widget,
    const GPDF_Object * normal, const char * state) {
  const GPDF_Object * dictionary = NULL;
  size_t had;
  const GPDF_Object ** keys;
  const GPDF_Object * ap = NULL;
  const GPDF_Object * made = NULL;
  size_t count = 0;
  size_t i;
  GPDF_Result result = widget_of(maker, widget, &dictionary);

  if (result == GPDF_OK) {
    result = one(maker, "N", normal, &ap);
  }
  if (result != GPDF_OK) {
    return from_pdf(result);
  }
  had = gpdf_dictionary_count(dictionary);
  keys = maker->allocator->calloc_fn(
      maker->allocator->ctx, 2 * (had + 2), sizeof *keys);
  if (!keys) {
    return GPDFSCENE_ERR_OOM;
  }
  for (i = 0; i < had; i++) {
    const uint8_t * name = NULL;
    size_t n = 0;
    const GPDF_Object * key = gpdf_dictionary_key(dictionary, i);
    if (gpdf_object_name(key, &name, &n) == GPDF_OK &&
        ((n == 2 && !memcmp(name, "AP", 2)) ||
            (state && n == 2 && !memcmp(name, "AS", 2)))) {
      continue;
    }
    keys[count] = key;
    keys[had + 2 + count++] = gpdf_dictionary_value(dictionary, i);
  }
  if (result == GPDF_OK) {
    result = gpdf_object_new_name(maker->arena, "AP", 2, &keys[count]);
    keys[had + 2 + count++] = ap;
  }
  if (result == GPDF_OK && state) {
    result = gpdf_object_new_name(maker->arena, "AS", 2, &keys[count]);
    if (result == GPDF_OK) {
      result = gpdf_object_new_name(
          maker->arena, state, strlen(state), &keys[had + 2 + count++]);
    }
  }
  if (result == GPDF_OK) {
    result = gpdf_object_new_dictionary(
        maker->arena, keys, keys + had + 2, count, &made);
  }
  if (result == GPDF_OK) {
    result = gpdf_doc_set(maker->doc, widget, made);
  }
  maker->allocator->free_fn(maker->allocator->ctx, keys);
  return from_pdf(result);
}

/* How a widget looks: its size, turn, background and border. */
typedef struct {
  double w;
  double h;
  int turn;
  double border;
  char letter; /* `MK` `CA`, a button's mark; or 0. */
  Buffer frame; /* The background and border. */
} Look;

static void look_of(Maker * maker, const GPDF_Object * widget, bool round,
    Look * look) {
  const GPDF_Object * rect = entry(maker, widget, "Rect");
  const GPDF_Object * mk = entry(maker, widget, "MK");
  const GPDF_Object * bs = entry(maker, widget, "BS");
  const GPDF_Object * value;
  double number = 0;
  double turn = 0;

  look->w = number_at(maker, rect, 2, 0) - number_at(maker, rect, 0, 0);
  look->h = number_at(maker, rect, 3, 0) - number_at(maker, rect, 1, 0);
  if (gpdf_object_number(entry(maker, mk, "R"), &turn) == GPDF_OK &&
      turn >= -3600 && turn <= 3600) {
    look->turn = (((int)turn % 360) + 360) % 360;
    look->turn -= look->turn % 90;
  }
  if (look->turn == 90 || look->turn == 270) {
    const double w = look->w;
    look->w = look->h;
    look->h = w;
  }
  look->border = 1;
  look->w = look->w < 0 ? -look->w : look->w;
  look->h = look->h < 0 ? -look->h : look->h;
  value = entry(maker, bs, "W");
  if (value && gpdf_object_number(value, &number) == GPDF_OK && number >= 0 &&
      number <= MOST_SIZE) {
    look->border = number;
  }
  {
    const uint8_t * bytes = NULL;
    size_t n = 0;
    look->letter =
        gpdf_object_string(entry(maker, mk, "CA"), &bytes, &n) == GPDF_OK && n
        ? (char)bytes[0]
        : 0;
  }
  value = entry(maker, mk, "BG");
  if (color(maker, &look->frame, value, false)) {
    if (round) {
      circle(&look->frame, look->w / 2, look->h / 2,
          (look->w < look->h ? look->w : look->h) / 2);
    }
    else {
      rectangle(&look->frame, 0, 0, look->w, look->h);
    }
    add(&look->frame, "f\n");
  }
  value = entry(maker, mk, "BC");
  if (look->border > 0 && color(maker, &look->frame, value, true)) {
    const double half = look->border / 2;
    num(&look->frame, look->border);
    add(&look->frame, "w\n");
    if (round) {
      circle(&look->frame, look->w / 2, look->h / 2,
          (look->w < look->h ? look->w : look->h) / 2 - half);
    }
    else {
      rectangle(&look->frame, half, half, look->w - look->border,
          look->h - look->border);
    }
    add(&look->frame, "s\n");
  }
  else {
    look->border = 0;
  }
}

/* The two states of a check box or radio button: the mark is a path, so that
 * no font is asked for. */
static GPDFSCENE_Result make_button(Maker * maker, const GPDF_Field * field,
    const GPDF_FieldWidget * widget, const Look * look) {
  const bool radio = field->type == GPDF_FIELD_RADIO;
  const GPDF_Ref self = widget->ref;
  const char * on = widget->on_state;
  char name_of_on[128]; /* The field's strings go when the document changes. */
  bool is_on;
  const double r = (look->w < look->h ? look->w : look->h) / 2;
  const GPDF_Object * keys[2];
  const GPDF_Object * values[2];
  const GPDF_Object * states = NULL;
  Buffer content = {maker->allocator, NULL, 0, 0, false};
  GPDFSCENE_Result result = GPDFSCENE_OK;
  GPDF_Result read;
  int i;

  if (!on) {
    on = field->value_count && strcmp(field->values[0], "Off")
        ? field->values[0]
        : "Yes";
  }
  is_on = chosen(field, on);
  snprintf(name_of_on, sizeof name_of_on, "%s", on);
  for (i = 0; i < 2 && result == GPDFSCENE_OK; i++) {
    GPDF_Ref ref = {0, 0};
    content.length = 0;
    add_bytes(&content, look->frame.data, look->frame.length);
    if (i == 0) {
      add(&content, "0 g\n");
      mark(&content,
          look->letter ? look->letter : radio ? 'l' : '4', look->w / 2,
          look->h / 2, r);
      add(&content, "f\n");
    }
    result = content.bad
        ? GPDFSCENE_ERR_OOM
        : add_form(maker, &content, look->w, look->h, look->turn, NULL, &ref);
    if (result == GPDFSCENE_OK) {
      const char * name = i == 0 ? name_of_on : "Off";
      read = gpdf_object_new_name(
          maker->arena, name, strlen(name), &keys[i]);
      if (read == GPDF_OK) {
        read = gpdf_object_new_reference(maker->arena, ref, &values[i]);
      }
      result = from_pdf(read);
    }
  }
  if (result == GPDFSCENE_OK) {
    result = from_pdf(gpdf_object_new_dictionary(
        maker->arena, keys, values, 2, &states));
  }
  if (result == GPDFSCENE_OK) {
    result = attach(maker, self, states, is_on ? name_of_on : "Off");
  }
  maker->allocator->free_fn(maker->allocator->ctx, content.data);
  return result;
}

/* The appearance of a text field, combo box or list box; or, given a
 * `caption`, of a push button's words. */
static GPDFSCENE_Result make_text(Maker * maker, const GPDF_Field * field,
    const GPDF_FieldWidget * widget, const GPDF_Object * dictionary,
    const Look * look, const char * caption) {
  Appearance da = {"Helv", 0, {maker->allocator, NULL, 0, 0, false}};
  Buffer content = {maker->allocator, NULL, 0, 0, false};
  Buffer text = {maker->allocator, NULL, 0, 0, false};
  Buffer body = {maker->allocator, NULL, 0, 0, false};
  const GPDF_Object * own = entry(maker, dictionary, "DA");
  const GPDF_Object * written = NULL;
  const GPDF_Object * object = NULL;
  const GPDF_Object * resources = NULL;
  const GPDF_Object * font_dictionary = NULL;
  const GPDF_Object * encoding;
  const uint8_t * bytes = NULL;
  gpdfscene_Font * font = NULL;
  const bool list = field->type == GPDF_FIELD_LIST;
  const double inset = look->border;
  double size = 0;
  size_t n = 0;
  size_t i;
  const GPDF_Ref self = widget->ref;
  GPDF_Ref form = {0, 0};
  GPDFSCENE_Result result;
  GPDF_Result read;
  bool ascii;

  /* A widget's own `DA` comes before the field's. */
  result = read_da(maker,
      gpdf_object_string(own, &bytes, &n) == GPDF_OK
          ? (const char *)bytes
          : field->default_appearance,
      &da);
  written = maker->fonts ? gpdf_dictionary_find(maker->fonts, da.font) : NULL;
  if (result == GPDFSCENE_OK && written) {
    (void)gpdf_doc_get(maker->doc, written, &object);
    if (gpdf_object_type(object) != GPDF_OBJECT_DICTIONARY) {
      written = NULL;
    }
  }
  if (result == GPDFSCENE_OK && !written) {
    result = from_pdf(helvetica(maker, &object));
    written = object;
  }
  /* A composite font's codes are not told from the text here. */
  encoding = entry(maker, object, "Subtype");
  if (result == GPDFSCENE_OK &&
      gpdf_object_name(encoding, &bytes, &n) == GPDF_OK && n == 5 &&
      !memcmp(bytes, "Type0", 5)) {
    maker->report.skipped++;
    goto done;
  }
  encoding = entry(maker, object, "Encoding");
  ascii = !(gpdf_object_name(encoding, &bytes, &n) == GPDF_OK && n == 15 &&
      !memcmp(bytes, "WinAnsiEncoding", 15));
  if (result == GPDFSCENE_OK) {
    result = gpdfscene_font_load(maker->doc, maker->store, maker->allocator,
        object, maker->options->find_font, maker->options->find_font_user,
        NULL, 0, NULL, &font);
  }
  if (result != GPDFSCENE_OK) {
    goto done;
  }
  add_bytes(&content, look->frame.data, look->frame.length);
  add(&content, "/Tx BMC\nq\n");
  rectangle(
      &content, inset, inset, look->w - 2 * inset, look->h - 2 * inset);
  add(&content, "W n\n");
  if (list) {
    const GPDF_Object * first = entry(maker, field->dictionary, "TI");
    double top = 0;
    double y;
    double from[2] = {0, 0};
    size = da.size > 0 ? da.size : 12;
    (void)gpdf_object_number(first, &top);
    i = top > 0 && top < (double)field->option_count ? (size_t)top : 0;
    y = look->h - inset - size * 1.15;
    add(&content, "0.6 0.757 0.855 rg\n");
    for (; i < field->option_count && y > -size * 1.15; i++, y -= size * 1.15) {
      if (chosen(field, field->options[i].export_value)) {
        rectangle(&content, inset, y, look->w - 2 * inset, size * 1.15);
        add(&content, "f\n");
      }
      text.length = 0;
      encode(maker, field->options[i].label, ascii, false, &text);
      show(&body, text.data, text.length, inset + 2, y + size * 0.3, from);
    }
  }
  else {
    const char * value = caption ? caption
        : field->value_count     ? field->values[0]
                                 : NULL;
    for (i = 0; i < field->option_count; i++) {
      if (value && !strcmp(value, field->options[i].export_value)) {
        value = field->options[i].label;
        break;
      }
    }
    encode(maker, value, ascii,
        field->type == GPDF_FIELD_TEXT &&
            (field->flags & GPDF_FIELD_PASSWORD),
        &text);
    size = da.size;
    if (text.length) {
      lay_out(field, font, text.data, text.length, da.size, look->w, look->h,
          inset, &body, &size);
    }
  }
  if (body.length) {
    add(&content, "BT\n/");
    for (i = 0; da.font[i]; i++) {
      /* A name's delimiters and spaces are written escaped. */
      char escaped[4] = {da.font[i], 0};
      if ((uint8_t)da.font[i] <= 32 || (uint8_t)da.font[i] >= 127 ||
          strchr("#()<>[]{}/%", da.font[i])) {
        snprintf(escaped, sizeof escaped, "#%02X", (uint8_t)da.font[i]);
      }
      add(&content, escaped);
    }
    add(&content, " ");
    num(&content, size);
    add(&content, "Tf\n");
    if (da.color.length) {
      add_bytes(&content, da.color.data, da.color.length);
    }
    else {
      add(&content, "0 g\n");
    }
    add_bytes(&content, body.data, body.length);
    add(&content, "ET\n");
  }
  add(&content, "Q\nEMC\n");
  if (content.bad || text.bad || body.bad || look->frame.bad) {
    result = GPDFSCENE_ERR_OOM;
    goto done;
  }
  read = one(maker, da.font, written, &font_dictionary);
  if (read == GPDF_OK) {
    read = one(maker, "Font", font_dictionary, &resources);
  }
  result = from_pdf(read);
  if (result == GPDFSCENE_OK) {
    result = add_form(maker, &content, look->w, look->h, look->turn,
        resources, &form);
  }
  if (result == GPDFSCENE_OK) {
    result =
        from_pdf(gpdf_object_new_reference(maker->arena, form, &written));
  }
  if (result == GPDFSCENE_OK) {
    result = attach(maker, self, written, NULL);
  }
  if (result == GPDFSCENE_OK) {
    maker->report.made++;
  }
done:
  gpdfscene_font_destroy(maker->allocator, font);
  maker->allocator->free_fn(maker->allocator->ctx, da.color.data);
  maker->allocator->free_fn(maker->allocator->ctx, content.data);
  maker->allocator->free_fn(maker->allocator->ctx, text.data);
  maker->allocator->free_fn(maker->allocator->ctx, body.data);
  return result;
}

static GPDFSCENE_Result make_widget(Maker * maker, const GPDF_Field * field,
    const GPDF_FieldWidget * widget, bool replace) {
  const bool button = field->type == GPDF_FIELD_CHECK_BOX ||
      field->type == GPDF_FIELD_RADIO;
  const bool text = field->type == GPDF_FIELD_TEXT ||
      field->type == GPDF_FIELD_COMBO || field->type == GPDF_FIELD_LIST;
  const GPDF_Object * dictionary = NULL;
  const GPDF_Object * normal;
  Look look = {0, 0, 0, 0, 0, {maker->allocator, NULL, 0, 0, false}};
  GPDFSCENE_Result result;
  GPDF_Result read;

  read = widget_of(maker, widget->ref, &dictionary);
  if (read == GPDF_ERR_OOM) {
    return GPDFSCENE_ERR_OOM;
  }
  if (gpdf_object_type(dictionary) != GPDF_OBJECT_DICTIONARY) {
    maker->report.skipped++;
    return GPDFSCENE_OK;
  }
  normal = entry(maker, entry(maker, dictionary, "AP"), "N");
  /* A button's states are kept: only its text is ever stale. */
  if (normal && gpdf_object_type(normal) != GPDF_OBJECT_NULL &&
      (button || !replace)) {
    return GPDFSCENE_OK;
  }
  const bool push = field->type == GPDF_FIELD_PUSH_BUTTON;
  /* A push button's appearance may be an icon, which is not remade. */
  if (push && normal && gpdf_object_type(normal) != GPDF_OBJECT_NULL) {
    return GPDFSCENE_OK;
  }
  if (!button && !text && !push) {
    maker->report.skipped++;
    return GPDFSCENE_OK;
  }
  look_of(maker, dictionary, field->type == GPDF_FIELD_RADIO, &look);
  if (!(look.w > 0 && look.h > 0)) {
    result = GPDFSCENE_OK; /* It shows nothing. */
  }
  else if (look.frame.bad) {
    result = GPDFSCENE_ERR_OOM;
  }
  else if (button) {
    result = make_button(maker, field, widget, &look);
    maker->report.made += result == GPDFSCENE_OK;
  }
  else if (push) {
    /* Its caption is set as one line, centered. */
    GPDF_Field words = *field;
    words.type = GPDF_FIELD_TEXT;
    words.flags = 0;
    words.quadding = 1;
    words.max_length = 0;
    words.value_count = 0;
    words.option_count = 0;
    const uint8_t * bytes = NULL;
    size_t n = 0;
    char * caption = NULL;
    size_t length = 0;
    read = gpdf_object_string(
        entry(maker, entry(maker, dictionary, "MK"), "CA"), &bytes, &n);
    read = read == GPDF_OK
        ? gpdf_text_decode(maker->allocator, bytes, n, &caption, &length)
        : GPDF_OK;
    result = read == GPDF_OK ? make_text(maker, &words, widget, dictionary,
                                   &look, caption ? caption : "")
                             : from_pdf(read);
    maker->allocator->free_fn(maker->allocator->ctx, caption);
  }
  else {
    result = make_text(maker, field, widget, dictionary, &look, NULL);
  }
  maker->allocator->free_fn(maker->allocator->ctx, look.frame.data);
  return result;
}

GPDFSCENE_Result gpdfscene_make_appearances(GPDF_Doc * doc,
    const GPDFSCENE_Appearance_Options * options,
    GPDFSCENE_Appearance_Report * report) {
  static const GPDFSCENE_Appearance_Options none = {0};
  Maker maker;
  GPDF_FormInfo info;
  size_t count = 0;
  size_t i, k;
  GPDFSCENE_Result result;

  if (report) {
    memset(report, 0, sizeof *report);
  }
  if (!doc) {
    return GPDFSCENE_ERR_INVALID;
  }
  memset(&maker, 0, sizeof maker);
  maker.doc = doc;
  maker.options = options ? options : &none;
  maker.allocator = maker.options->allocator ? maker.options->allocator
                                             : gpdf_allocator_default();
  result = from_pdf(gpdf_doc_form_info(doc, &info));
  if (result == GPDFSCENE_OK) {
    result = from_pdf(gpdf_doc_field_count(doc, &count));
  }
  if (result != GPDFSCENE_OK || !count) {
    return result;
  }
  if (gpdf_arena_create(maker.allocator, &maker.arena) != GPDF_OK ||
      gshscene_store_create(NULL, NULL, &maker.store) != GSHSCENE_OK) {
    result = GPDFSCENE_ERR_OOM;
  }
  if (result == GPDFSCENE_OK) {
    maker.fonts = form_fonts(&maker);
  }
  for (i = 0; i < count && result == GPDFSCENE_OK; i++) {
    GPDF_Field field;
    /* Read again after each change, which ends what the last one lent. */
    result = from_pdf(gpdf_doc_field(doc, i, &field));
    for (k = 0; result == GPDFSCENE_OK && k < field.widget_count; k++) {
      result = make_widget(&maker, &field, &field.widgets[k],
          maker.options->replace || info.need_appearances);
      if (result == GPDFSCENE_OK) {
        result = from_pdf(gpdf_doc_field(doc, i, &field));
      }
      if (result == GPDFSCENE_OK) {
        maker.fonts = form_fonts(&maker);
      }
    }
  }
  if (report) {
    *report = maker.report;
  }
  gshscene_store_destroy(maker.store);
  gpdf_arena_destroy(maker.arena);
  return result;
}
