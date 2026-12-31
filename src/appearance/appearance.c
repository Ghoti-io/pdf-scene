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
#include <ghoti.io/math/math.h>
#include <ghoti.io/shape-scene/resource.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../text/cmap.h"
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

static double number_of(
    Maker * maker, const GPDF_Object * value, double otherwise) {
  const GPDF_Object * object = NULL;
  double number = 0;
  return gpdf_doc_get(maker->doc, value, &object) == GPDF_OK &&
          gpdf_object_number(object, &number) == GPDF_OK
      ? number
      : otherwise;
}

static bool is_name(
    Maker * maker, const GPDF_Object * value, const char * name) {
  const GPDF_Object * object = NULL;
  const uint8_t * bytes = NULL;
  size_t length = 0;
  return gpdf_doc_get(maker->doc, value, &object) == GPDF_OK &&
      gpdf_object_name(object, &bytes, &length) == GPDF_OK &&
      length == strlen(name) && !memcmp(bytes, name, length);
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

/* How a field's font takes text: a byte a character, or for a composite one
 * one to four, found through what the font says each code stands for. */
typedef struct {
  uint32_t character;
  uint32_t code;
  uint8_t length; /* The code's, in bytes. */
} Pair;

typedef struct {
  bool composite;  /* Codes are of one to four bytes, as its CMap says. */
  Pair * pairs;    /* What the font says its codes stand for, by character. */
  size_t count;
  bool said[256];  /* Of a simple font: it says what the byte stands for. */
} Codes;

/* The two bytes that end a line of a composite font's codes: no code is
 * given them. */
enum { LINE_END = 0xFFFF };

/* The most codes of three and four bytes that are asked what they stand for:
 * more than any character collection has characters. */
enum { MOST_LONG_CODES = 1 << 17 };

static int by_character(const void * a, const void * b) {
  const Pair * x = a;
  const Pair * y = b;
  if (x->character != y->character) {
    return x->character < y->character ? -1 : 1;
  }
  return x->length != y->length ? (int)x->length - (int)y->length
      : (x->code > y->code) - (x->code < y->code);
}

/* The shortest, then lowest, code of `character`, or NULL. */
static const Pair * pair_of(const Codes * codes, uint32_t character) {
  size_t low = 0, high = codes->count;
  while (low < high) {
    const size_t middle = low + (high - low) / 2;
    if (codes->pairs[middle].character < character) {
      low = middle + 1;
    } else {
      high = middle;
    }
  }
  return low < codes->count && codes->pairs[low].character == character
      ? &codes->pairs[low]
      : NULL;
}

/* Keep what the code of `length` bytes stands for, if it is one character. */
static GPDFSCENE_Result code_load(Maker * maker, const gpdfscene_Font * font,
    Codes * codes, uint32_t value, unsigned length, size_t * room) {
  uint8_t bytes[4] = {0, 0, 0, 0};
  uint32_t said[GPDFSCENE_MOST_CHARACTERS];
  GPDFSCENE_Text_Source source;
  gpdfscene_Code code;
  size_t at = 0;
  for (unsigned i = 0; i < length; i++) {
    bytes[i] = (uint8_t)(value >> 8 * (length - 1 - i));
  }
  const struct gpdfscene_Cmap * cmap =
      codes->composite ? gpdfscene_font_cmap(font) : NULL;
  /* Bytes outside every space are passed over, not a code. */
  if (cmap && !gpdfscene_cmap_in_space(cmap, bytes, length)) {
    return GPDFSCENE_OK;
  }
  /* Two are offered, so that a two-byte code is not read as one. */
  const size_t offered = !codes->composite ? 1 : length < 2 ? 2 : length;
  if (!gpdfscene_font_next(font, bytes, offered, &at, &code)) {
    return GPDFSCENE_ERR_OOM;
  }
  if (at != length ||
      gpdfscene_font_characters(font, &code, said, &source) != 1) {
    return GPDFSCENE_OK;
  }
  if (codes->count == *room) {
    *room = *room ? 2 * *room : 256;
    Pair * grown = maker->allocator->realloc_fn(
        maker->allocator->ctx, codes->pairs, *room * sizeof *grown);
    if (!grown) {
      return GPDFSCENE_ERR_OOM;
    }
    codes->pairs = grown;
  }
  if (!codes->composite) {
    codes->said[value] = true;
  }
  codes->pairs[codes->count++] = (Pair){said[0], value, (uint8_t)length};
  return GPDFSCENE_OK;
}

/* Read what every code of a font stands for: of a composite one, those of one
 * byte and of two, and the longer ones its CMap lists. */
static GPDFSCENE_Result codes_load(
    Maker * maker, const gpdfscene_Font * font, Codes * codes) {
  GPDFSCENE_Result result = GPDFSCENE_OK;
  size_t room = 0;
  for (unsigned length = 1; length <= (codes->composite ? 2u : 1u); length++) {
    /* 0xFF alone and 0xFFFF are left out, for the mark that ends a line. */
    const uint32_t end =
        !codes->composite ? 256 : length == 1 ? 0xFF : LINE_END;
    for (uint32_t i = 0; i < end && result == GPDFSCENE_OK; i++) {
      /* The bytes that end a line are not for characters. */
      if (!codes->composite && (i == '\n' || i == '\r')) {
        continue;
      }
      result = code_load(maker, font, codes, i, length, &room);
    }
  }
  const struct gpdfscene_Cmap * cmap =
      codes->composite ? gpdfscene_font_cmap(font) : NULL;
  uint32_t low = 0, high = 0, asked = 0;
  unsigned width = 0;
  for (size_t r = 0; cmap && result == GPDFSCENE_OK &&
       asked < MOST_LONG_CODES &&
       gpdfscene_cmap_range(cmap, r, &low, &high, &width);
       r++) {
    for (uint32_t i = low; width > 2 && result == GPDFSCENE_OK &&
         asked < MOST_LONG_CODES;
         i++) {
      asked++;
      result = code_load(maker, font, codes, i, width, &room);
      if (i == high) {
        break;
      }
    }
  }
  if (result == GPDFSCENE_OK && codes->count) {
    qsort(codes->pairs, codes->count, sizeof *codes->pairs, by_character);
  }
  return result;
}

/* The byte of a simple font for `c`: the one the font gives it, else the one
 * WinAnsiEncoding (or ASCII alone, where `ascii`) gives it, unless the font
 * says that byte is something else.  -1 where there is none. */
static int32_t byte_of(const Codes * codes, uint32_t c, bool ascii) {
  const Pair * own = pair_of(codes, c);
  int32_t byte = -1;
  int i;
  if (own) {
    return own->code;
  }
  if ((c >= 32 && c < 127) || (!ascii && c >= 160 && c < 256)) {
    byte = (int32_t)c;
  }
  for (i = 0; !ascii && i < 32; i++) {
    if (WIN[i] == c) {
      byte = 128 + i;
    }
  }
  return byte >= 0 && !codes->said[byte] ? byte : -1;
}

/* `text` as the font takes it.  A composite font takes what `codes` has; a
 * simple one that, or else WinAnsiEncoding, or its ASCII part where `ascii`.
 * Lines end alike however the text ends them. */
static void encode(Maker * maker, const char * text, bool ascii,
    bool password, const Codes * codes, Buffer * out) {
  size_t at = 0;
  while (text && text[at] && out->length < MOST_TEXT) {
    uint32_t c = utf8_next(text, &at);
    const bool ends = c == '\r' || c == '\n';
    if (c == '\r' && text[at] == '\n') {
      continue;
    }
    if (password && !ends) {
      c = '*';
    }
    if (codes->composite) {
      static const uint8_t line_end[2] = {LINE_END >> 8, LINE_END & 0xFF};
      const Pair * pair = ends ? NULL : pair_of(codes, c);
      if (ends) {
        add_bytes(out, line_end, 2);
        continue;
      }
      if (!pair) {
        maker->report.replaced++;
        pair = pair_of(codes, '?');
      }
      if (pair) {
        uint8_t bytes[4] = {0, 0, 0, 0};
        for (unsigned i = 0; i < pair->length; i++) {
          bytes[i] = (uint8_t)(pair->code >> 8 * (pair->length - 1 - i));
        }
        add_bytes(out, bytes, pair->length);
      }
      continue;
    }
    int32_t code = ends ? '\n' : byte_of(codes, c, ascii);
    if (code < 0) {
      maker->report.replaced++;
      code = byte_of(codes, '?', ascii);
      code = code < 0 ? '?' : code;
    }
    const uint8_t byte = (uint8_t)code;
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

static void show(Buffer * out, const Codes * codes, const char * bytes,
    size_t length, double x, double y, double * from) {
  size_t i;
  num(out, x - from[0]);
  num(out, y - from[1]);
  add(out, codes->composite ? "Td <" : "Td (");
  from[0] = x;
  from[1] = y;
  if (codes->composite) {
    for (i = 0; i < length; i++) {
      char hex[3];
      snprintf(hex, sizeof hex, "%02X", (uint8_t)bytes[i]);
      add(out, hex);
    }
    add(out, "> Tj\n");
    return;
  }
  for (i = 0; i < length; i++) {
    if (bytes[i] == '(' || bytes[i] == ')' || bytes[i] == '\\') {
      add(out, "\\");
    }
    add_bytes(out, bytes + i, 1);
  }
  add(out, ") Tj\n");
}

static bool ends_line(const Codes * codes, const char * at, size_t left) {
  return codes->composite
      ? left >= 2 && (uint8_t)at[0] == 0xFF && (uint8_t)at[1] == 0xFF
      : at[0] == '\n';
}

/* The bytes of the code, or line's end, at `at`. */
static size_t step_of(const gpdfscene_Font * font, const Codes * codes,
    const char * text, size_t length, size_t at) {
  if (!codes->composite) {
    return 1;
  }
  if (ends_line(codes, text + at, length - at)) {
    return 2;
  }
  gpdfscene_Code code;
  size_t next = at;
  /* A failure to allocate leaves the step as sound as ever. */
  (void)gpdfscene_font_next(
      font, (const uint8_t *)text, length, &next, &code);
  return next - at;
}

static bool is_space(const Codes * codes, const char * at, size_t step) {
  if (!codes->composite) {
    return at[0] == ' ';
  }
  const Pair * space = pair_of(codes, ' ');
  if (!space || space->length != step) {
    return false;
  }
  uint32_t code = 0;
  for (size_t i = 0; i < step; i++) {
    code = code << 8 | (uint8_t)at[i];
  }
  return code == space->code;
}

/* One line of `text` from `*at`, no wider than `room` thousandths where `wrap`,
 * broken at a space where there is one.  Counts in bytes. */
static size_t line_of(const gpdfscene_Font * font, const Codes * codes,
    const char * text, size_t length, size_t * at, double room, bool wrap) {
  size_t end = *at;
  size_t space = 0;
  double width = 0;
  while (end < length && !ends_line(codes, text + end, length - end)) {
    const size_t step = step_of(font, codes, text, length, end);
    width += width_of(font, text + end, step);
    if (wrap && width > room && end > *at) {
      if (!is_space(codes, text + end, step) && space) {
        end = space;
      }
      break;
    }
    if (is_space(codes, text + end, step)) {
      space = end;
    }
    end += step;
  }
  {
    const size_t count = end - *at;
    *at = end;
    if (*at < length) {
      const size_t step = step_of(font, codes, text, length, *at);
      if (ends_line(codes, text + *at, length - *at) ||
          is_space(codes, text + *at, step)) {
        *at += step;
      }
    }
    return count;
  }
}

static size_t lines_of(const gpdfscene_Font * font, const Codes * codes,
    const char * text, size_t length, double room) {
  size_t at = 0;
  size_t count = 0;
  while (at < length) {
    (void)line_of(font, codes, text, length, &at, room, true);
    count++;
  }
  return count;
}

/* The text of a text field or combo box, inside a box `w` by `h` less
 * `inset`. */
static void lay_out(const GPDF_Field * field, const gpdfscene_Font * font,
    const Codes * codes, const char * text, size_t length, double size, double w, double h,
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
         (double)lines_of(font, codes, text, length, room * 1000 / size) *
             size *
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
    for (size_t n = 0; at < length && n < field->max_length; n++) {
      const size_t step = step_of(font, codes, text, length, at);
      const double one = width_of(font, text + at, step) * size / 1000;
      show(out, codes, text + at, step, cell * (double)n + (cell - one) / 2,
          (h - size) / 2 + size * 0.22, from);
      at += step;
    }
    return;
  }
  {
    double y = multiline ? h - inset - 1 - size * 0.9
                         : (h - size) / 2 + size * 0.22;
    do {
      const size_t start = at;
      const size_t count = line_of(
          font, codes, text, length, &at, room * 1000 / size, multiline);
      const double wide = width_of(font, text + start, count) * size / 1000;
      double x = inset + 1;
      if (wide > 0 && field->quadding == 1) {
        x = (w - wide) / 2;
      }
      else if (wide > 0 && field->quadding == 2) {
        x = w - inset - 1 - wide;
      }
      show(out, codes, text + start, count, x, y, from);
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
  Codes codes = {0};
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
  /* A composite font's codes are told from the text only where the font says
   * what they stand for. */
  encoding = entry(maker, object, "Subtype");
  if (result == GPDFSCENE_OK &&
      gpdf_object_name(encoding, &bytes, &n) == GPDF_OK && n == 5 &&
      !memcmp(bytes, "Type0", 5)) {
    codes.composite = true;
  }
  encoding = entry(maker, object, "Encoding");
  ascii = !(gpdf_object_name(encoding, &bytes, &n) == GPDF_OK && n == 15 &&
      !memcmp(bytes, "WinAnsiEncoding", 15));
  if (result == GPDFSCENE_OK) {
    result = gpdfscene_font_load(maker->doc, maker->store, maker->allocator,
        object, maker->options->find_font, maker->options->find_font_user,
        NULL, 0, NULL, &font);
  }
  if (result == GPDFSCENE_OK) {
    result = codes_load(maker, font, &codes);
    /* Text that runs downward is not laid out here. */
    if (result == GPDFSCENE_OK && codes.composite &&
        (!codes.count || gpdfscene_font_vertical(font))) {
      maker->report.skipped++;
      goto done;
    }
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
      encode(maker, field->options[i].label, ascii, false, &codes, &text);
      show(&body, &codes, text.data, text.length, inset + 2, y + size * 0.3, from);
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
        &codes, &text);
    size = da.size;
    if (text.length) {
      lay_out(field, font, &codes, text.data, text.length, da.size, look->w, look->h,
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
  maker->allocator->free_fn(maker->allocator->ctx, codes.pairs);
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

/* ---- Markup annotations (12.5.6) --------------------------------------- */

/* A point in the form's space: the rectangle's lower left at the origin. */
typedef struct {
  double x, y;
} Point;

static void op(Buffer * out, Point p, const char * operator_name) {
  num(out, p.x);
  num(out, p.y);
  add(out, operator_name);
}

static void set_color(Buffer * out, const double * value, unsigned count,
    bool stroke) {
  for (unsigned i = 0; i < count; i++) {
    num(out, value[i]);
  }
  add(out,
      count == 1       ? (stroke ? "G\n" : "g\n")
          : count == 3 ? (stroke ? "RG\n" : "rg\n")
                       : (stroke ? "K\n" : "k\n"));
}

/* `from` moved `length` toward `to`. */
static Point toward(Point from, Point to, double length) {
  const double dx = to.x - from.x, dy = to.y - from.y;
  const double far = gmath_sqrt(dx * dx + dy * dy);
  return far > 0 ? (Point){from.x + dx / far * length,
                       from.y + dy / far * length}
                 : from;
}

/* The four points of a quadrilateral, in order about its middle: files write
 * them in two orders. */
static void outline(Buffer * out, const Point p[4]) {
  const Point middle = {(p[0].x + p[1].x + p[2].x + p[3].x) / 4,
      (p[0].y + p[1].y + p[2].y + p[3].y) / 4};
  int order[4] = {0, 1, 2, 3};
  double angle[4];
  for (int i = 0; i < 4; i++) {
    angle[i] = gmath_atan2(p[i].y - middle.y, p[i].x - middle.x);
  }
  for (int i = 1; i < 4; i++) {
    for (int k = i; k > 0 && angle[order[k]] < angle[order[k - 1]]; k--) {
      const int held = order[k];
      order[k] = order[k - 1];
      order[k - 1] = held;
    }
  }
  for (int i = 0; i < 4; i++) {
    op(out, p[order[i]], i ? "l\n" : "m\n");
  }
  add(out, "h f\n");
}

/* Text markup over each of the quadrilaterals.  Their points are taken as
 * readers write and draw them: the top edge's two, then the bottom's. */
static void text_markup(Buffer * out, const GPDF_Annotation * a) {
  static const double yellow[3] = {1, 1, 0}, black[3] = {0, 0, 0};
  const bool highlight = a->type == GPDF_ANNOT_HIGHLIGHT;
  const unsigned count = a->color.count ? a->color.count : 3;
  const double * value = a->color.count ? a->color.value
      : highlight                       ? yellow
                                        : black;
  set_color(out, value, count, !highlight);
  for (size_t i = 0; i + 8 <= a->quad_count; i += 8) {
    Point p[4];
    for (int k = 0; k < 4; k++) {
      p[k] = (Point){a->quads[i + 2 * k] - a->rect.left,
          a->quads[i + 2 * k + 1] - a->rect.bottom};
    }
    if (highlight) {
      outline(out, p);
      continue;
    }
    const double height = gmath_hypot(p[0].x - p[2].x, p[0].y - p[2].y);
    const double width = height / 16;
    const bool through = a->type == GPDF_ANNOT_STRIKE_OUT;
    const double up = through ? height / 2 : width / 2;
    const Point from = toward(p[2], p[0], up), to = toward(p[3], p[1], up);
    num(out, width);
    add(out, "w\n");
    op(out, from, "m\n");
    if (a->type == GPDF_ANNOT_SQUIGGLY) {
      const double tall = height / 12;
      const double along = gmath_hypot(to.x - from.x, to.y - from.y);
      const Point high = toward(from, p[0], tall);
      for (size_t k = 1; tall > 0 && k <= 4096 && k * 2 * tall < along;
          k++) {
        Point next = toward(from, to, k * 2 * tall);
        if (k % 2) {
          next.x += high.x - from.x;
          next.y += high.y - from.y;
        }
        op(out, next, "l\n");
      }
    }
    op(out, to, "l\nS\n");
  }
}

/* `p` moved `u` along the unit direction `d`, and `v` to the left of it. */
static Point moved(Point p, Point d, double u, double v) {
  return (Point){p.x + d.x * u - d.y * v, p.y + d.y * u + d.x * v};
}

/* The unit direction from `from` to `to`; zero where they are one point. */
static Point direction(Point from, Point to) {
  const double far = gmath_hypot(to.x - from.x, to.y - from.y);
  return far > 0
      ? (Point){(to.x - from.x) / far, (to.y - from.y) / far}
      : (Point){0, 0};
}

/* A line's ending at `end`, which the line reaches from `before`, in one of
 * the styles of Table 176.  A closed one takes the interior color. */
static void ending(Buffer * out, const char * style, Point before, Point end,
    double width, bool filled) {
  const Point d = direction(before, end);
  if (!style || (d.x == 0 && d.y == 0)) {
    return;
  }
  /* Six times the line, as Poppler and MuPDF draw them. */
  const double size = width > 1 ? 6 * width : 6;
  const double half = size / 2;
  const char * closed = filled ? "b\n" : "s\n";
  if (!strcmp(style, "OpenArrow") || !strcmp(style, "ClosedArrow") ||
      !strcmp(style, "ROpenArrow") || !strcmp(style, "RClosedArrow")) {
    const bool reversed = style[0] == 'R';
    const char * shape = style + reversed;
    /* Sides 30 degrees from the line; a reversed one points back along it. */
    const double back = reversed ? size * 0.866 : -size * 0.866;
    op(out, moved(end, d, back, half), "m\n");
    op(out, end, "l\n");
    op(out, moved(end, d, back, -half), "l\n");
    add(out, strcmp(shape, "ClosedArrow") ? "S\n" : closed);
  } else if (!strcmp(style, "Square")) {
    op(out, moved(end, d, half, half), "m\n");
    op(out, moved(end, d, -half, half), "l\n");
    op(out, moved(end, d, -half, -half), "l\n");
    op(out, moved(end, d, half, -half), "l\n");
    add(out, closed);
  } else if (!strcmp(style, "Diamond")) {
    op(out, moved(end, d, half, 0), "m\n");
    op(out, moved(end, d, 0, half), "l\n");
    op(out, moved(end, d, -half, 0), "l\n");
    op(out, moved(end, d, 0, -half), "l\n");
    add(out, closed);
  } else if (!strcmp(style, "Circle")) {
    circle(out, end.x, end.y, half);
    add(out, closed);
  } else if (!strcmp(style, "Butt")) {
    op(out, moved(end, d, 0, half), "m\n");
    op(out, moved(end, d, 0, -half), "l\nS\n");
  } else if (!strcmp(style, "Slash")) {
    /* Thirty degrees clockwise of the perpendicular. */
    op(out, moved(end, d, half * 0.5, half * 0.866), "m\n");
    op(out, moved(end, d, -half * 0.5, -half * 0.866), "l\nS\n");
  }
}

/* The size of a line's caption; the specification states none. */
enum { CAPTION_SIZE = 9 };

/* A line's caption (`Cap`), ready to be shown in Helvetica: none where
 * `text` is empty. */
typedef struct {
  Buffer text;
  Codes codes;
  double width;
  const GPDF_Object * font;
} Caption;

static GPDFSCENE_Result caption_load(
    Maker * maker, const GPDF_Annotation * a, Caption * out) {
  bool wanted = false;
  gpdfscene_Font * font = NULL;
  if (a->type != GPDF_ANNOT_LINE || !a->has_line || !a->contents ||
      gpdf_object_boolean(entry(maker, a->dictionary, "Cap"), &wanted) !=
          GPDF_OK ||
      !wanted) {
    return GPDFSCENE_OK;
  }
  GPDFSCENE_Result result = from_pdf(helvetica(maker, &out->font));
  if (result == GPDFSCENE_OK) {
    result = gpdfscene_font_load(maker->doc, maker->store, maker->allocator,
        out->font, maker->options->find_font,
        maker->options->find_font_user, NULL, 0, NULL, &font);
  }
  if (result == GPDFSCENE_OK) {
    result = codes_load(maker, font, &out->codes);
  }
  if (result == GPDFSCENE_OK) {
    encode(maker, a->contents, false, false, &out->codes, &out->text);
    for (size_t i = 0; i < out->text.length; i++) {
      if (out->text.data[i] == '\n') { /* A caption is one line. */
        out->text.data[i] = ' ';
      }
    }
    out->width =
        width_of(font, out->text.data, out->text.length) * CAPTION_SIZE / 1000;
    result = out->text.bad ? GPDFSCENE_ERR_OOM : GPDFSCENE_OK;
  }
  gpdfscene_font_destroy(maker->allocator, font);
  return result;
}

/* Stroke a line from `from` to `to`, and show its caption: in a gap of the
 * line, or above it where `CP` is `Top`.  `CO` moves the caption along the
 * line and away from it, as its text reads. */
static void captioned(Maker * maker, Buffer * out, const GPDF_Annotation * a,
    const Caption * caption, Point from, Point to) {
  const Point d = direction(from, to);
  /* The text runs as the line does, upside down for one given leftward, as
   * Poppler and MuPDF draw it. */
  const Point r = d.x == 0 && d.y == 0 ? (Point){1, 0} : d;
  const GPDF_Object * offset = entry(maker, a->dictionary, "CO");
  const double along = number_at(maker, offset, 0, 0);
  const double away = number_at(maker, offset, 1, 0);
  const bool above =
      is_name(maker, entry(maker, a->dictionary, "CP"), "Top");
  const double length = gmath_hypot(to.x - from.x, to.y - from.y);
  const double middle = length / 2 + along;
  const double half = caption->width / 2 + 2;
  if (!above && gmath_fabs(away) < CAPTION_SIZE / 2.0) {
    if (middle - half > 0) {
      op(out, from, "m\n");
      op(out, moved(from, d, gmath_fmin(middle - half, length), 0), "l\n");
    }
    if (middle + half < length) {
      op(out, moved(from, d, gmath_fmax(middle + half, 0), 0), "m\n");
      op(out, to, "l\n");
    }
    add(out, "S\n");
  } else {
    op(out, from, "m\n");
    op(out, to, "l\nS\n");
  }
  const Point center = {(from.x + to.x) / 2, (from.y + to.y) / 2};
  const double rise = away +
      (above ? CAPTION_SIZE * 0.25 + a->border_width / 2
             : -CAPTION_SIZE * 0.35);
  const Point origin = moved(center, r, along - caption->width / 2, rise);
  double start[2] = {0, 0};
  add(out, "q\n");
  set_color(out, a->color.value, a->color.count, false);
  add(out, "BT\n/Cap ");
  num(out, CAPTION_SIZE);
  add(out, "Tf\n");
  num(out, r.x);
  num(out, r.y);
  num(out, -r.y);
  num(out, r.x);
  op(out, origin, "Tm\n");
  show(out, &caption->codes, caption->text.data, caption->text.length, 0, 0,
      start);
  add(out, "ET\nQ\n");
}

/* A side of a cloudy border: semicircles from `from` to `to`, about `bump`
 * across, standing out to the left of the way taken, or to its right for
 * `turn` of -1. */
static void cloud_side(
    Buffer * out, Point from, Point to, double bump, double turn) {
  const double length = gmath_hypot(to.x - from.x, to.y - from.y);
  const Point d = direction(from, to);
  if (!(length > 0)) {
    return;
  }
  double count = length / bump + 0.5;
  count = count < 1 ? 1 : count > 1024 ? 1024 : count;
  const size_t n = (size_t)count;
  const double chord = length / (double)n;
  const double reach = turn * chord * 2 / 3;
  for (size_t i = 0; i < n; i++) {
    const Point start = moved(from, d, chord * (double)i, 0);
    const Point stop = moved(from, d, chord * (double)(i + 1), 0);
    op(out, moved(start, d, 0, reach), "");
    op(out, moved(stop, d, 0, reach), "");
    op(out, stop, "c\n");
  }
}

/* A closed cloudy outline through `count` points, standing outward. */
static void cloud(
    Buffer * out, const Point * p, size_t count, double bump) {
  double area = 0;
  for (size_t i = 0; i < count; i++) {
    const Point a = p[i], b = p[(i + 1) % count];
    area += a.x * b.y - b.x * a.y;
  }
  op(out, p[0], "m\n");
  for (size_t i = 0; i < count; i++) {
    /* Outward is to the right of a way taken against the clock. */
    cloud_side(out, p[i], p[(i + 1) % count], bump, area > 0 ? -1 : 1);
  }
}

/* The operator that paints a closed shape with what it has. */
static const char * paint_closed(bool stroke, bool fill) {
  return stroke && fill ? "b\n" : stroke ? "s\n" : "f\n";
}

/* A shape: a square, a circle, a line, a polygon, a polyline or ink.  False
 * for one with nothing to draw. */
static bool shape(Maker * maker, Buffer * out, const GPDF_Annotation * a,
    const Caption * caption) {
  const double width = a->border_width;
  const bool closed = a->type == GPDF_ANNOT_SQUARE ||
      a->type == GPDF_ANNOT_CIRCLE || a->type == GPDF_ANNOT_POLYGON;
  const bool stroke = a->color.count && width > 0;
  const bool fill = a->interior_color.count != 0;
  const double left = a->rect.left, bottom = a->rect.bottom;
  if (!stroke && !(fill && closed)) {
    return false;
  }
  if (stroke) {
    set_color(out, a->color.value, a->color.count, true);
    num(out, width);
    add(out, "w\n");
  }
  if (fill) {
    set_color(out, a->interior_color.value, a->interior_color.count, false);
  }
  if (a->border_style == 'D') {
    const GPDF_Object * dash =
        entry(maker, entry(maker, a->dictionary, "BS"), "D");
    const size_t parts = gpdf_array_count(dash);
    add(out, "[");
    for (size_t i = 0; i < parts && i < 16; i++) {
      num(out, number_at(maker, dash, i, 3));
    }
    add(out, parts ? "] 0 d\n" : "3] 0 d\n");
  }
  /* `BE` makes the border of a square, circle or polygon cloudy. */
  const GPDF_Object * effect = entry(maker, a->dictionary, "BE");
  double intensity = is_name(maker, entry(maker, effect, "S"), "C")
      ? number_of(maker, entry(maker, effect, "I"), 0)
      : 0;
  intensity = intensity > 2 ? 2 : intensity;
  const double bump = closed && intensity > 0 ? 8 * intensity + width : 0;
  if (a->type == GPDF_ANNOT_SQUARE ||
      a->type == GPDF_ANNOT_CIRCLE) {
    /* `RD` is how far the shape lies inside the rectangle. */
    const GPDF_Object * differences = entry(maker, a->dictionary, "RD");
    /* Bumps stand half their breadth outside the outline. */
    const double half = (stroke ? width / 2 : 0) + bump / 2;
    const double x0 = number_at(maker, differences, 0, 0) + half;
    const double y0 = number_at(maker, differences, 3, 0) + half;
    const double w = a->rect.right - left -
        number_at(maker, differences, 2, 0) - half - x0;
    const double h = a->rect.top - bottom -
        number_at(maker, differences, 1, 0) - half - y0;
    if (!(w > 0 && h > 0)) {
      return false;
    }
    if (bump > 0 && a->type == GPDF_ANNOT_SQUARE) {
      const Point p[4] = {
          {x0, y0}, {x0 + w, y0}, {x0 + w, y0 + h}, {x0, y0 + h}};
      cloud(out, p, 4, bump);
    } else if (bump > 0) {
      /* The ellipse as so many short sides, as far apart along it as the
       * bumps are wide. */
      Point p[64];
      double around = gmath_hypot(w, h) * 2.2214; /* Near enough. */
      double count = around / bump + 0.5;
      const size_t n = count < 4 ? 4 : count > 64 ? 64 : (size_t)count;
      for (size_t i = 0; i < n; i++) {
        const double turn = 6.283185307179586 * (double)i / (double)n;
        p[i] = (Point){x0 + w / 2 * (1 + gmath_cos(turn)),
            y0 + h / 2 * (1 + gmath_sin(turn))};
      }
      cloud(out, p, n, around);
    } else if (a->type == GPDF_ANNOT_SQUARE) {
      rectangle(out, x0, y0, w, h);
    } else {
      const double rx = w / 2, ry = h / 2, x = x0 + rx, y = y0 + ry;
      const double kx = rx * CURVE / 10000.0, ky = ry * CURVE / 10000.0;
      const Point p[13] = {{x + rx, y}, {x + rx, y + ky}, {x + kx, y + ry},
          {x, y + ry}, {x - kx, y + ry}, {x - rx, y + ky}, {x - rx, y},
          {x - rx, y - ky}, {x - kx, y - ry}, {x, y - ry}, {x + kx, y - ry},
          {x + rx, y - ky}, {x + rx, y}};
      op(out, p[0], "m\n");
      for (int i = 1; i < 13; i += 3) {
        op(out, p[i], "");
        op(out, p[i + 1], "");
        op(out, p[i + 2], "c\n");
      }
    }
    add(out, paint_closed(stroke, fill));
    return true;
  }
  if (a->type == GPDF_ANNOT_INK) {
    bool any = false;
    add(out, "1 J 1 j\n");
    for (size_t i = 0; i < a->ink_count; i++) {
      for (size_t k = 0; k + 1 < a->ink[i].count; k += 2) {
        const Point p = {
            a->ink[i].points[k] - left, a->ink[i].points[k + 1] - bottom};
        op(out, p, k ? "l\n" : "m\n");
        if (a->ink[i].count < 4) {
          op(out, p, "l\n"); /* One point is a dot. */
        }
        any = true;
      }
      add(out, "S\n");
    }
    return any;
  }
  const double * points =
      a->type == GPDF_ANNOT_LINE ? (a->has_line ? a->line : NULL)
                                      : a->vertices;
  const size_t count = a->type == GPDF_ANNOT_LINE
      ? (a->has_line ? 4 : 0)
      : a->vertex_count;
  if (count < 4) {
    return false;
  }
  if (a->type == GPDF_ANNOT_POLYGON && bump > 0) {
    const size_t n = count / 2 > 1024 ? 1024 : count / 2;
    Point * p = maker->allocator->malloc_fn(
        maker->allocator->ctx, n * sizeof *p);
    if (!p) {
      return false;
    }
    for (size_t k = 0; k < n; k++) {
      p[k] = (Point){points[2 * k] - left, points[2 * k + 1] - bottom};
    }
    cloud(out, p, n, bump);
    add(out, paint_closed(stroke, fill));
    maker->allocator->free_fn(maker->allocator->ctx, p);
    return true;
  }
  if (a->type == GPDF_ANNOT_LINE) {
    Point from = {points[0] - left, points[1] - bottom};
    Point to = {points[2] - left, points[3] - bottom};
    /* Leader lines (12.5.6.7): the line stands `LL` off the points, reached
     * from `LLO` beyond them and passed by `LLE`.  A positive length is to the
     * left of the way from the first point to the second: the specification
     * says clockwise, and Poppler and MuPDF both draw it this way. */
    const double lead =
        number_of(maker, entry(maker, a->dictionary, "LL"), 0);
    if (lead != 0) {
      const double past =
          number_of(maker, entry(maker, a->dictionary, "LLE"), 0);
      const double gap =
          number_of(maker, entry(maker, a->dictionary, "LLO"), 0);
      const Point d = direction(from, to);
      const double side = lead > 0 ? 1 : -1;
      const double far = gap + (lead > 0 ? lead : -lead);
      const Point ends[2] = {from, to};
      for (int i = 0; i < 2; i++) {
        op(out, moved(ends[i], d, 0, side * gap), "m\n");
        op(out, moved(ends[i], d, 0, side * (far + past)), "l\nS\n");
      }
      from = moved(from, d, 0, side * far);
      to = moved(to, d, 0, side * far);
    }
    if (caption->text.length) {
      captioned(maker, out, a, caption, from, to);
    } else {
      op(out, from, "m\n");
      op(out, to, "l\nS\n");
    }
    ending(out, a->line_endings[0], to, from, width, fill);
    ending(out, a->line_endings[1], from, to, width, fill);
    return true;
  }
  for (size_t k = 0; k + 1 < count; k += 2) {
    op(out, (Point){points[k] - left, points[k + 1] - bottom},
        k ? "l\n" : "m\n");
  }
  add(out, closed ? paint_closed(stroke, fill) : "S\n");
  if (!closed) {
    const size_t last = count & ~(size_t)1;
    const Point first = {points[0] - left, points[1] - bottom};
    const Point second = {points[2] - left, points[3] - bottom};
    const Point end = {points[last - 2] - left, points[last - 1] - bottom};
    const Point before = {points[last - 4] - left, points[last - 3] - bottom};
    ending(out, a->line_endings[0], second, first, width, fill);
    ending(out, a->line_endings[1], before, end, width, fill);
  }
  return true;
}

static bool is_text_markup(GPDF_AnnotationType type) {
  return type == GPDF_ANNOT_HIGHLIGHT ||
      type == GPDF_ANNOT_UNDERLINE || type == GPDF_ANNOT_SQUIGGLY ||
      type == GPDF_ANNOT_STRIKE_OUT;
}

static bool is_shape(GPDF_AnnotationType type) {
  return type == GPDF_ANNOT_SQUARE || type == GPDF_ANNOT_CIRCLE ||
      type == GPDF_ANNOT_LINE || type == GPDF_ANNOT_POLYGON ||
      type == GPDF_ANNOT_POLYLINE || type == GPDF_ANNOT_INK;
}

/* Give a markup annotation that states no appearance one. */
static GPDFSCENE_Result make_markup(
    Maker * maker, const GPDF_Annotation * a) {
  const bool text = is_text_markup(a->type);
  if ((!text && !is_shape(a->type)) || a->has_appearance) {
    return GPDFSCENE_OK;
  }
  if (!a->ref.number) {
    maker->report.skipped++;
    return GPDFSCENE_OK;
  }
  const double w = a->rect.right - a->rect.left;
  const double h = a->rect.top - a->rect.bottom;
  const double opacity =
      a->opacity >= 0 && a->opacity < 1 ? a->opacity : 1;
  const bool blended = a->type == GPDF_ANNOT_HIGHLIGHT;
  const GPDF_Object * resources = NULL;
  Buffer content = {maker->allocator, NULL, 0, 0, false};
  Buffer state = {maker->allocator, NULL, 0, 0, false};
  GPDFSCENE_Result result = GPDFSCENE_OK;
  GPDF_Ref form = {0, 0};
  bool drawn = w > 0 && h > 0;
  Caption caption = {.text = {maker->allocator, NULL, 0, 0, false},
      .codes = {0}};
  if (drawn) {
    result = caption_load(maker, a, &caption);
  }
  const bool faded = blended || opacity < 1;
  if (drawn && result == GPDFSCENE_OK && (faded || caption.text.length)) {
    add(&state, "<<");
    if (faded) {
      add(&content, "/G gs\n");
      add(&state, "/ExtGState <</G <</ca ");
      num(&state, opacity);
      add(&state, "/CA ");
      num(&state, opacity);
      add(&state, blended ? "/BM /Multiply>>>>" : ">>>>");
    }
    add(&state, ">>");
    GPDF_Parsed parsed = {0};
    result = state.bad
        ? GPDFSCENE_ERR_OOM
        : from_pdf(gpdf_object_parse(
              maker->arena, state.data, state.length, NULL, &parsed));
    resources = parsed.object;
  }
  if (result == GPDFSCENE_OK && caption.text.length) {
    const GPDF_Object * fonts = NULL;
    const GPDF_Object * keys[2];
    const GPDF_Object * values[2];
    size_t count = 0;
    GPDF_Result built = one(maker, "Cap", caption.font, &fonts);
    if (built == GPDF_OK) {
      built = gpdf_object_new_name(maker->arena, "Font", 4, &keys[count]);
      values[count++] = fonts;
    }
    if (built == GPDF_OK && faded) {
      built = gpdf_object_new_name(maker->arena, "ExtGState", 9, &keys[count]);
      values[count++] = gpdf_dictionary_find(resources, "ExtGState");
    }
    if (built == GPDF_OK) {
      built = gpdf_object_new_dictionary(
          maker->arena, keys, values, count, &resources);
    }
    result = from_pdf(built);
  }
  if (drawn && result == GPDFSCENE_OK) {
    if (text) {
      drawn = a->quad_count >= 8;
      text_markup(&content, a);
    } else {
      drawn = shape(maker, &content, a, &caption);
    }
  }
  if (drawn && result == GPDFSCENE_OK) {
    result = content.bad
        ? GPDFSCENE_ERR_OOM
        : add_form(maker, &content, w, h, 0, resources, &form);
    const GPDF_Object * reference = NULL;
    if (result == GPDFSCENE_OK) {
      result = from_pdf(
          gpdf_object_new_reference(maker->arena, form, &reference));
    }
    if (result == GPDFSCENE_OK) {
      result = attach(maker, a->ref, reference, NULL);
    }
    maker->report.made += result == GPDFSCENE_OK;
  }
  maker->allocator->free_fn(maker->allocator->ctx, content.data);
  maker->allocator->free_fn(maker->allocator->ctx, state.data);
  maker->allocator->free_fn(maker->allocator->ctx, caption.text.data);
  maker->allocator->free_fn(maker->allocator->ctx, caption.codes.pairs);
  return result;
}

static GPDFSCENE_Result make_markups(Maker * maker) {
  size_t pages = 0;
  GPDFSCENE_Result result =
      from_pdf(gpdf_doc_page_count(maker->doc, &pages));
  for (size_t i = 0; result == GPDFSCENE_OK && i < pages; i++) {
    size_t count = 0;
    result = from_pdf(gpdf_doc_annotation_count(maker->doc, i, &count));
    for (size_t k = 0; result == GPDFSCENE_OK && k < count; k++) {
      GPDF_Annotation annotation;
      result = from_pdf(
          gpdf_doc_annotation(maker->doc, i, k, &annotation));
      if (result == GPDFSCENE_OK) {
        result = make_markup(maker, &annotation);
      }
    }
  }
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
  if (result != GPDFSCENE_OK || (!count && !maker.options->markup)) {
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
  if (result == GPDFSCENE_OK && maker.options->markup) {
    result = make_markups(&maker);
  }
  if (report) {
    *report = maker.report;
  }
  gshscene_store_destroy(maker.store);
  gpdf_arena_destroy(maker.arena);
  return result;
}
