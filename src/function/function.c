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
 * The four function types (ISO 32000-1 7.10).
 */

#include <ghoti.io/pdf-scene/function.h>
#include <ghoti.io/math/math.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define VALUES GPDFSCENE_FUNCTION_VALUES
/* Functions in one, and how deep one may stitch another. */
#define MOST_PARTS 256
#define MOST_DEPTH 8
/* A calculator's program, braces and stack. */
#define MOST_CODE 8192
#define MOST_BLOCKS 32
#define MOST_STACK 100
#define MOST_TOKEN 64
/* The samples of one sampled function. */
#define MOST_SAMPLES (UINT64_C(1) << 22)

typedef enum Operator {
  OP_PUSH_INTEGER, OP_PUSH_REAL, OP_PUSH_BOOLEAN, OP_JUMP, OP_JUMP_UNLESS,
  OP_ABS, OP_ADD, OP_AND, OP_ATAN, OP_BITSHIFT, OP_CEILING, OP_COPY, OP_COS,
  OP_CVI, OP_CVR, OP_DIV, OP_DUP, OP_EQ, OP_EXCH, OP_EXP, OP_FLOOR, OP_GE,
  OP_GT, OP_IDIV, OP_INDEX, OP_LE, OP_LN, OP_LOG, OP_LT, OP_MOD, OP_MUL,
  OP_NE, OP_NEG, OP_NOT, OP_OR, OP_POP, OP_ROLL, OP_ROUND, OP_SIN, OP_SQRT,
  OP_SUB, OP_TRUNCATE, OP_XOR
} Operator;

/* The operators that are words, in the order of their names. */
static const struct Word {
  const char * name;
  uint8_t op;
} WORDS[] = {{"abs", OP_ABS}, {"add", OP_ADD}, {"and", OP_AND},
    {"atan", OP_ATAN}, {"bitshift", OP_BITSHIFT}, {"ceiling", OP_CEILING},
    {"copy", OP_COPY}, {"cos", OP_COS}, {"cvi", OP_CVI}, {"cvr", OP_CVR},
    {"div", OP_DIV}, {"dup", OP_DUP}, {"eq", OP_EQ}, {"exch", OP_EXCH},
    {"exp", OP_EXP}, {"floor", OP_FLOOR}, {"ge", OP_GE}, {"gt", OP_GT},
    {"idiv", OP_IDIV}, {"index", OP_INDEX}, {"le", OP_LE}, {"ln", OP_LN},
    {"log", OP_LOG}, {"lt", OP_LT}, {"mod", OP_MOD}, {"mul", OP_MUL},
    {"ne", OP_NE}, {"neg", OP_NEG}, {"not", OP_NOT}, {"or", OP_OR},
    {"pop", OP_POP}, {"roll", OP_ROLL}, {"round", OP_ROUND},
    {"sin", OP_SIN}, {"sqrt", OP_SQRT}, {"sub", OP_SUB},
    {"truncate", OP_TRUNCATE}, {"xor", OP_XOR}};

typedef struct Instruction {
  uint8_t op;
  int32_t integer; /* An integer, a boolean or where to jump. */
  double real;
} Instruction;

struct GPDFSCENE_Function {
  GPDF_Allocator allocator;
  int type; /* 0, 2, 3, 4, or -1 for an array of them. */
  size_t inputs, outputs;
  bool approximated;
  double domain[2 * VALUES];
  double range[2 * VALUES];
  bool has_range;
  /* Sampled. */
  uint32_t size[GPDFSCENE_SAMPLED_INPUTS];
  double encode_in[2 * GPDFSCENE_SAMPLED_INPUTS];
  double decode[2 * VALUES];
  double * samples; /* Scaled to 0..1. */
  /* Exponential. */
  double c0[VALUES], c1[VALUES], exponent;
  /* Stitched, and arrays. */
  GPDFSCENE_Function ** parts;
  size_t part_count;
  double * bounds;
  double * encode;
  /* Calculator. */
  Instruction * code;
  size_t length;
};

/* What loading one function and those in it shares. */
typedef struct Loader {
  GPDF_Doc * doc;
  const GPDF_Allocator * allocator;
  size_t parts;
} Loader;

static void * take(const GPDF_Allocator * a, size_t count, size_t size) {
  return a->calloc_fn(a->ctx, count ? count : 1, size);
}

static void give(const GPDF_Allocator * a, void * pointer) {
  a->free_fn(a->ctx, pointer);
}

void gpdfscene_function_free(GPDFSCENE_Function * f) {
  GPDF_Allocator a;
  if (!f) {
    return;
  }
  a = f->allocator;
  for (size_t i = 0; f->parts && i < f->part_count; i++) {
    gpdfscene_function_free(f->parts[i]);
  }
  give(&a, f->parts);
  give(&a, f->bounds);
  give(&a, f->encode);
  give(&a, f->samples);
  give(&a, f->code);
  give(&a, f);
}

static GPDFSCENE_Result from_pdf(GPDF_Result result) {
  return result < GPDF_ERR_MISMATCH ? (GPDFSCENE_Result)result
                                    : GPDFSCENE_ERR_INTERNAL;
}

static bool finite_number(double value) {
  return value - value == 0.0;
}

static double clamp(double value, double low, double high) {
  return !(value > low) ? low : value > high ? high : value;
}

/* ---- Reading ----------------------------------------------------------- */

static GPDFSCENE_Result entry(Loader * l, const GPDF_Object * dictionary,
    const char * key, const GPDF_Object ** out) {
  return from_pdf(gpdf_doc_dictionary_get(l->doc, dictionary, key, out));
}

/* An array of numbers: how many, and those there is room for.  0 where the
 * entry is absent. */
static GPDFSCENE_Result numbers(Loader * l, const GPDF_Object * dictionary,
    const char * key, double * out, size_t room, size_t * count) {
  const GPDF_Object * array = NULL;
  GPDFSCENE_Result result = entry(l, dictionary, key, &array);
  size_t n;

  *count = 0;
  if (result != GPDFSCENE_OK ||
      gpdf_object_type(array) == GPDF_OBJECT_NULL) {
    return result;
  }
  if (gpdf_object_type(array) != GPDF_OBJECT_ARRAY) {
    return GPDFSCENE_ERR_CORRUPT;
  }
  n = gpdf_array_count(array);
  if (n > room) {
    return GPDFSCENE_ERR_LIMIT;
  }
  for (size_t i = 0; result == GPDFSCENE_OK && i < n; i++) {
    const GPDF_Object * item = NULL;
    result = from_pdf(
        gpdf_doc_get(l->doc, gpdf_array_get(array, i), &item));
    if (result == GPDFSCENE_OK &&
        (gpdf_object_number(item, &out[i]) != GPDF_OK ||
            !finite_number(out[i]))) {
      result = GPDFSCENE_ERR_CORRUPT;
    }
  }
  *count = n;
  return result;
}

static GPDFSCENE_Result whole(Loader * l, const GPDF_Object * dictionary,
    const char * key, int64_t * out) {
  const GPDF_Object * value = NULL;
  GPDFSCENE_Result result = entry(l, dictionary, key, &value);
  double number = 0;

  if (result == GPDFSCENE_OK &&
      gpdf_object_type(value) != GPDF_OBJECT_NULL) {
    if (gpdf_object_number(value, &number) != GPDF_OK ||
        !(number >= -2147483648.0 && number <= 2147483647.0) ||
        number != (double)(int64_t)number) {
      return GPDFSCENE_ERR_CORRUPT;
    }
    *out = (int64_t)number;
  }
  return result;
}

static GPDFSCENE_Result load(Loader * l, const GPDF_Object * object,
    size_t depth, GPDFSCENE_Function ** out);

static GPDFSCENE_Result load_sampled(Loader * l, GPDFSCENE_Function * f,
    const GPDF_Object * stream, const GPDF_Object * d) {
  double size[GPDFSCENE_SAMPLED_INPUTS];
  int64_t bits = 0;
  int64_t order = 1;
  size_t count = 0;
  uint64_t total;
  uint64_t max;
  GPDF_Decoded data = {0};
  GPDFSCENE_Result result;

  if (gpdf_object_type(stream) != GPDF_OBJECT_STREAM || !f->has_range ||
      f->inputs > GPDFSCENE_SAMPLED_INPUTS) {
    return f->inputs > GPDFSCENE_SAMPLED_INPUTS ? GPDFSCENE_ERR_LIMIT
                                                : GPDFSCENE_ERR_CORRUPT;
  }
  result = numbers(l, d, "Size", size, GPDFSCENE_SAMPLED_INPUTS, &count);
  if (result == GPDFSCENE_OK && count != f->inputs) {
    result = GPDFSCENE_ERR_CORRUPT;
  }
  total = f->outputs;
  for (size_t i = 0; result == GPDFSCENE_OK && i < f->inputs; i++) {
    if (!(size[i] >= 1 && size[i] <= (double)MOST_SAMPLES) ||
        size[i] != (double)(uint32_t)size[i]) {
      result = GPDFSCENE_ERR_CORRUPT;
    } else {
      f->size[i] = (uint32_t)size[i];
      total *= f->size[i];
      if (total > MOST_SAMPLES) {
        result = GPDFSCENE_ERR_LIMIT;
      }
    }
  }
  if (result == GPDFSCENE_OK) {
    result = whole(l, d, "BitsPerSample", &bits);
  }
  if (result == GPDFSCENE_OK && bits != 1 && bits != 2 && bits != 4 &&
      bits != 8 && bits != 12 && bits != 16 && bits != 24 && bits != 32) {
    result = GPDFSCENE_ERR_CORRUPT;
  }
  if (result == GPDFSCENE_OK) {
    result = whole(l, d, "Order", &order);
    f->approximated = order == 3;
  }
  if (result == GPDFSCENE_OK) {
    result = numbers(l, d, "Encode", f->encode_in, 2 * f->inputs, &count);
    if (result == GPDFSCENE_OK && count != 2 * f->inputs) {
      for (size_t i = 0; i < f->inputs; i++) {
        f->encode_in[2 * i] = 0;
        f->encode_in[2 * i + 1] = f->size[i] - 1.0;
      }
    }
  }
  if (result == GPDFSCENE_OK) {
    result = numbers(l, d, "Decode", f->decode, 2 * f->outputs, &count);
    if (result == GPDFSCENE_OK && count != 2 * f->outputs) {
      memcpy(f->decode, f->range, 2 * f->outputs * sizeof *f->decode);
    }
  }
  if (result == GPDFSCENE_OK) {
    result = from_pdf(gpdf_doc_stream_decode(l->doc, stream, &data));
  }
  if (result == GPDFSCENE_OK &&
      (uint64_t)data.length < (total * (uint64_t)bits + 7) / 8) {
    result = GPDFSCENE_ERR_CORRUPT;
  }
  if (result == GPDFSCENE_OK) {
    f->samples = take(&f->allocator, (size_t)total, sizeof *f->samples);
    result = f->samples ? GPDFSCENE_OK : GPDFSCENE_ERR_OOM;
  }
  max = (UINT64_C(1) << bits) - 1;
  for (uint64_t i = 0; result == GPDFSCENE_OK && i < total; i++) {
    uint64_t at = i * (uint64_t)bits;
    uint64_t value = 0;
    for (int64_t b = 0; b < bits; b++, at++) {
      value = value << 1 | (data.data[at / 8] >> (7 - at % 8) & 1);
    }
    f->samples[i] = (double)value / (double)max;
  }
  gpdf_decoded_clear(&data, l->allocator);
  return result;
}

static GPDFSCENE_Result load_exponential(
    Loader * l, GPDFSCENE_Function * f, const GPDF_Object * d) {
  const GPDF_Object * n = NULL;
  size_t zeros = 0;
  size_t ones = 0;
  GPDFSCENE_Result result = numbers(l, d, "C0", f->c0, VALUES, &zeros);

  if (result == GPDFSCENE_OK) {
    result = numbers(l, d, "C1", f->c1, VALUES, &ones);
  }
  if (result == GPDFSCENE_OK) {
    result = entry(l, d, "N", &n);
  }
  if (result != GPDFSCENE_OK) {
    return result;
  }
  if (!zeros) {
    f->c0[0] = 0;
    zeros = 1;
  }
  if (!ones) {
    f->c1[0] = 1;
    ones = 1;
  }
  if (f->inputs != 1 || zeros != ones ||
      (f->has_range && f->outputs != zeros) ||
      gpdf_object_number(n, &f->exponent) != GPDF_OK ||
      !finite_number(f->exponent)) {
    return GPDFSCENE_ERR_CORRUPT;
  }
  f->outputs = zeros;
  return GPDFSCENE_OK;
}

static GPDFSCENE_Result load_stitched(Loader * l, GPDFSCENE_Function * f,
    const GPDF_Object * d, size_t depth) {
  const GPDF_Object * list = NULL;
  size_t count = 0;
  size_t n = 0;
  GPDFSCENE_Result result = entry(l, d, "Functions", &list);

  if (result != GPDFSCENE_OK) {
    return result;
  }
  if (f->inputs != 1 || gpdf_object_type(list) != GPDF_OBJECT_ARRAY ||
      !(n = gpdf_array_count(list))) {
    return GPDFSCENE_ERR_CORRUPT;
  }
  if (n > MOST_PARTS) {
    return GPDFSCENE_ERR_LIMIT;
  }
  f->parts = take(&f->allocator, n, sizeof *f->parts);
  f->bounds = take(&f->allocator, n, sizeof *f->bounds);
  f->encode = take(&f->allocator, 2 * n, sizeof *f->encode);
  if (!f->parts || !f->bounds || !f->encode) {
    return GPDFSCENE_ERR_OOM;
  }
  f->part_count = n;
  result = numbers(l, d, "Bounds", f->bounds, n, &count);
  if (result == GPDFSCENE_OK && count != n - 1) {
    result = GPDFSCENE_ERR_CORRUPT;
  }
  if (result == GPDFSCENE_OK) {
    result = numbers(l, d, "Encode", f->encode, 2 * n, &count);
  }
  if (result == GPDFSCENE_OK && count != 2 * n) {
    result = GPDFSCENE_ERR_CORRUPT;
  }
  for (size_t i = 0; result == GPDFSCENE_OK && i < n; i++) {
    result = load(l, gpdf_array_get(list, i), depth + 1, &f->parts[i]);
    if (result == GPDFSCENE_OK &&
        (f->parts[i]->inputs != 1 ||
            f->parts[i]->outputs != f->parts[0]->outputs)) {
      result = GPDFSCENE_ERR_CORRUPT;
    }
  }
  if (result == GPDFSCENE_OK) {
    if (f->has_range && f->outputs != f->parts[0]->outputs) {
      return GPDFSCENE_ERR_CORRUPT;
    }
    f->outputs = f->parts[0]->outputs;
  }
  return result;
}

/* ---- The calculator's program ------------------------------------------ */

typedef struct Text {
  const uint8_t * data;
  size_t length, at;
} Text;

static bool blank(uint8_t c) {
  return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || !c;
}

/* The next brace or word; false at the end. */
static bool token(Text * t, char * out) {
  size_t n = 0;
  for (;;) {
    while (t->at < t->length && blank(t->data[t->at])) {
      t->at++;
    }
    if (t->at >= t->length || t->data[t->at] != '%') {
      break;
    }
    while (t->at < t->length && t->data[t->at] != '\n' &&
        t->data[t->at] != '\r') {
      t->at++;
    }
  }
  if (t->at >= t->length) {
    return false;
  }
  if (t->data[t->at] == '{' || t->data[t->at] == '}') {
    out[n++] = (char)t->data[t->at++];
  } else {
    while (t->at < t->length && !blank(t->data[t->at]) &&
        t->data[t->at] != '{' && t->data[t->at] != '}' &&
        t->data[t->at] != '%') {
      if (n < MOST_TOKEN - 1) {
        out[n++] = (char)t->data[t->at];
      }
      t->at++;
    }
  }
  out[n] = '\0';
  return true;
}

/* A number in the calculator's writing: digits, a sign, a period and an
 * exponent.  Read here, since strtod() goes by the host's locale. */
static bool number(const char * s, bool * integer, double * out) {
  double value = 0;
  int scale = 0;
  int exponent = 0;
  bool negative = *s == '-';
  bool digits = false;
  *integer = true;
  s += *s == '-' || *s == '+';
  for (; *s >= '0' && *s <= '9'; s++, digits = true) {
    value = value * 10 + (*s - '0');
  }
  if (*s == '.') {
    *integer = false;
    for (s++; *s >= '0' && *s <= '9'; s++, digits = true) {
      value = value * 10 + (*s - '0');
      scale--;
    }
  }
  if (digits && (*s == 'e' || *s == 'E')) {
    bool down = s[1] == '-';
    *integer = false;
    s += 1 + (s[1] == '-' || s[1] == '+');
    if (!(*s >= '0' && *s <= '9')) {
      return false;
    }
    for (; *s >= '0' && *s <= '9'; s++) {
      exponent = exponent < 10000 ? exponent * 10 + (*s - '0') : exponent;
    }
    scale += down ? -exponent : exponent;
  }
  if (!digits || *s) {
    return false;
  }
  value = scale < 0 ? value / gmath_pow(10, -scale)
                    : value * gmath_pow(10, scale);
  *out = negative ? -value : value;
  if (*integer && !(*out >= -2147483648.0 && *out <= 2147483647.0)) {
    *integer = false;
  }
  return finite_number(*out);
}

static GPDFSCENE_Result emit(GPDFSCENE_Function * f, Operator op,
    int32_t integer, double real) {
  if (f->length >= MOST_CODE) {
    return GPDFSCENE_ERR_LIMIT;
  }
  f->code[f->length].op = (uint8_t)op;
  f->code[f->length].integer = integer;
  f->code[f->length].real = real;
  f->length++;
  return GPDFSCENE_OK;
}

/* The words up to the brace that closes this one.  A block is only the
 * operand of `if` or `ifelse`, so it is compiled as the jump it is. */
static GPDFSCENE_Result block(
    GPDFSCENE_Function * f, Text * t, size_t depth) {
  char word[MOST_TOKEN];
  GPDFSCENE_Result result = GPDFSCENE_OK;

  if (depth >= MOST_BLOCKS) {
    return GPDFSCENE_ERR_LIMIT;
  }
  while (result == GPDFSCENE_OK && token(t, word)) {
    bool integer;
    double value;
    if (!strcmp(word, "}")) {
      return GPDFSCENE_OK;
    }
    if (!strcmp(word, "{")) {
      size_t skip = f->length;
      size_t over;
      result = emit(f, OP_JUMP_UNLESS, 0, 0);
      if (result == GPDFSCENE_OK) {
        result = block(f, t, depth + 1);
      }
      if (result != GPDFSCENE_OK) {
        break;
      }
      if (!token(t, word)) {
        return GPDFSCENE_ERR_CORRUPT;
      }
      if (!strcmp(word, "{")) {
        over = f->length;
        result = emit(f, OP_JUMP, 0, 0);
        if (result == GPDFSCENE_OK) {
          f->code[skip].integer = (int32_t)f->length;
          result = block(f, t, depth + 1);
        }
        if (result == GPDFSCENE_OK &&
            (!token(t, word) || strcmp(word, "ifelse"))) {
          result = GPDFSCENE_ERR_CORRUPT;
        }
        if (result == GPDFSCENE_OK) {
          f->code[over].integer = (int32_t)f->length;
        }
      } else if (!strcmp(word, "if")) {
        f->code[skip].integer = (int32_t)f->length;
      } else {
        result = GPDFSCENE_ERR_CORRUPT;
      }
    } else if (!strcmp(word, "true") || !strcmp(word, "false")) {
      result = emit(f, OP_PUSH_BOOLEAN, word[0] == 't', 0);
    } else if (number(word, &integer, &value)) {
      result = integer ? emit(f, OP_PUSH_INTEGER, (int32_t)value, 0)
                       : emit(f, OP_PUSH_REAL, 0, value);
    } else {
      size_t low = 0;
      size_t high = sizeof WORDS / sizeof *WORDS;
      while (low < high) {
        size_t middle = low + (high - low) / 2;
        int order = strcmp(WORDS[middle].name, word);
        if (!order) {
          break;
        }
        if (order < 0) {
          low = middle + 1;
        } else {
          high = middle;
        }
      }
      result = low < high
          ? emit(f, (Operator)WORDS[low + (high - low) / 2].op, 0, 0)
          : GPDFSCENE_ERR_CORRUPT;
    }
  }
  return result == GPDFSCENE_OK ? GPDFSCENE_ERR_CORRUPT : result;
}

static GPDFSCENE_Result load_calculator(
    Loader * l, GPDFSCENE_Function * f, const GPDF_Object * stream) {
  GPDF_Decoded data = {0};
  char word[MOST_TOKEN];
  GPDFSCENE_Result result;

  if (gpdf_object_type(stream) != GPDF_OBJECT_STREAM || !f->has_range) {
    return GPDFSCENE_ERR_CORRUPT;
  }
  f->code = take(&f->allocator, MOST_CODE, sizeof *f->code);
  if (!f->code) {
    return GPDFSCENE_ERR_OOM;
  }
  result = from_pdf(gpdf_doc_stream_decode(l->doc, stream, &data));
  if (result == GPDFSCENE_OK) {
    Text t = {data.data, data.length, 0};
    result = token(&t, word) && !strcmp(word, "{") ? block(f, &t, 0)
                                                   : GPDFSCENE_ERR_CORRUPT;
  }
  gpdf_decoded_clear(&data, l->allocator);
  return result;
}

static GPDFSCENE_Result load(Loader * l, const GPDF_Object * object,
    size_t depth, GPDFSCENE_Function ** out) {
  const GPDF_Object * d = NULL;
  GPDFSCENE_Function * f;
  int64_t type = -1;
  size_t count = 0;
  GPDFSCENE_Result result;

  *out = NULL;
  if (depth > MOST_DEPTH || ++l->parts > MOST_PARTS) {
    return GPDFSCENE_ERR_LIMIT;
  }
  result = from_pdf(gpdf_doc_get(l->doc, object, &object));
  if (result != GPDFSCENE_OK) {
    return result;
  }
  f = take(l->allocator, 1, sizeof *f);
  if (!f) {
    return GPDFSCENE_ERR_OOM;
  }
  f->allocator = *l->allocator;
  if (gpdf_object_type(object) == GPDF_OBJECT_ARRAY) {
    size_t n = gpdf_array_count(object);
    f->type = -1;
    if (depth || !n || n > VALUES) {
      result = n > VALUES ? GPDFSCENE_ERR_LIMIT : GPDFSCENE_ERR_CORRUPT;
    }
    if (result == GPDFSCENE_OK) {
      f->parts = take(&f->allocator, n, sizeof *f->parts);
      result = f->parts ? GPDFSCENE_OK : GPDFSCENE_ERR_OOM;
    }
    f->part_count = result == GPDFSCENE_OK ? n : 0;
    f->outputs = n;
    for (size_t i = 0; result == GPDFSCENE_OK && i < n; i++) {
      result = load(l, gpdf_array_get(object, i), depth + 1, &f->parts[i]);
      if (result == GPDFSCENE_OK &&
          (f->parts[i]->outputs != 1 ||
              f->parts[i]->inputs != f->parts[0]->inputs)) {
        result = GPDFSCENE_ERR_CORRUPT;
      }
      if (result == GPDFSCENE_OK) {
        f->approximated |= f->parts[i]->approximated;
        f->inputs = f->parts[0]->inputs;
      }
    }
  } else {
    d = gpdf_object_type(object) == GPDF_OBJECT_STREAM
        ? gpdf_stream_dictionary(object)
        : object;
    if (gpdf_object_type(d) != GPDF_OBJECT_DICTIONARY) {
      result = GPDFSCENE_ERR_CORRUPT;
    }
    if (result == GPDFSCENE_OK) {
      result = whole(l, d, "FunctionType", &type);
    }
    if (result == GPDFSCENE_OK && type != 0 && type != 2 && type != 3 &&
        type != 4) {
      result = type < 0 ? GPDFSCENE_ERR_CORRUPT : GPDFSCENE_ERR_UNSUPPORTED;
    }
    f->type = (int)type;
    if (result == GPDFSCENE_OK) {
      result = numbers(l, d, "Domain", f->domain, 2 * VALUES, &count);
    }
    if (result == GPDFSCENE_OK && (!count || count % 2)) {
      result = GPDFSCENE_ERR_CORRUPT;
    }
    f->inputs = count / 2;
    if (result == GPDFSCENE_OK) {
      result = numbers(l, d, "Range", f->range, 2 * VALUES, &count);
    }
    if (result == GPDFSCENE_OK && count % 2) {
      result = GPDFSCENE_ERR_CORRUPT;
    }
    f->has_range = count != 0;
    f->outputs = count / 2;
    for (size_t i = 0; result == GPDFSCENE_OK && i < f->inputs; i++) {
      if (f->domain[2 * i] > f->domain[2 * i + 1]) {
        result = GPDFSCENE_ERR_CORRUPT;
      }
    }
    for (size_t i = 0; result == GPDFSCENE_OK && i < f->outputs; i++) {
      if (f->range[2 * i] > f->range[2 * i + 1]) {
        result = GPDFSCENE_ERR_CORRUPT;
      }
    }
    if (result == GPDFSCENE_OK) {
      result = type == 0 ? load_sampled(l, f, object, d)
          : type == 2    ? load_exponential(l, f, d)
          : type == 3    ? load_stitched(l, f, d, depth)
                         : load_calculator(l, f, object);
    }
    for (size_t i = 0; result == GPDFSCENE_OK && i < f->part_count; i++) {
      f->approximated |= f->parts[i]->approximated;
    }
  }
  if (result != GPDFSCENE_OK) {
    gpdfscene_function_free(f);
    return result;
  }
  *out = f;
  return GPDFSCENE_OK;
}

GPDFSCENE_Result gpdfscene_function_load(GPDF_Doc * doc,
    const GPDF_Object * object, const GPDF_Allocator * allocator,
    GPDFSCENE_Function ** out) {
  Loader l = {doc, allocator ? allocator : gpdf_allocator_default(), 0};

  if (!doc || !object || !out) {
    return GPDFSCENE_ERR_INVALID;
  }
  return load(&l, object, 0, out);
}

size_t gpdfscene_function_inputs(const GPDFSCENE_Function * f) {
  return f ? f->inputs : 0;
}

size_t gpdfscene_function_outputs(const GPDFSCENE_Function * f) {
  return f ? f->outputs : 0;
}

bool gpdfscene_function_approximated(const GPDFSCENE_Function * f) {
  return f && f->approximated;
}

/* ---- The calculator ----------------------------------------------------- */

typedef enum Kind { INTEGER, REAL, BOOLEAN } Kind;

typedef struct Value {
  Kind kind;
  double number; /* An integer's is exact: it has 32 bits. */
} Value;

typedef struct Stack {
  Value v[MOST_STACK];
  size_t depth;
  bool failed;
} Stack;

static void push(Stack * s, Kind kind, double number_) {
  if (s->depth >= MOST_STACK || !finite_number(number_)) {
    s->failed = true;
    return;
  }
  s->v[s->depth].kind = kind;
  s->v[s->depth].number = number_;
  s->depth++;
}

/* An integer where it fits one, else the real it has become. */
static void push_whole(Stack * s, double number_) {
  push(s,
      number_ >= -2147483648.0 && number_ <= 2147483647.0 ? INTEGER : REAL,
      number_);
}

static Value pop(Stack * s) {
  Value none = {INTEGER, 0};
  if (!s->depth) {
    s->failed = true;
    return none;
  }
  return s->v[--s->depth];
}

static Value pop_number(Stack * s) {
  Value v = pop(s);
  s->failed |= v.kind == BOOLEAN;
  return v;
}

static int32_t pop_integer(Stack * s) {
  Value v = pop(s);
  s->failed |= v.kind != INTEGER;
  return v.kind == INTEGER ? (int32_t)v.number : 0;
}

#define RADIANS (3.14159265358979323846 / 180.0)

static void unary(Stack * s, Operator op) {
  Value a = pop_number(s);
  double x = a.number;
  double y;
  switch (op) {
  case OP_ABS:
  case OP_NEG:
    y = op == OP_ABS ? gmath_fabs(x) : -x;
    if (a.kind == INTEGER) {
      push_whole(s, y);
    } else {
      push(s, REAL, y);
    }
    return;
  case OP_CEILING:
    push(s, a.kind, -gmath_floor(-x));
    return;
  case OP_FLOOR:
    push(s, a.kind, gmath_floor(x));
    return;
  case OP_TRUNCATE:
    push(s, a.kind, gmath_trunc(x));
    return;
  case OP_ROUND:
    /* Halfway goes up. */
    y = gmath_floor(x);
    push(s, a.kind, x - y >= 0.5 ? y + 1 : y);
    return;
  case OP_CVI:
    y = gmath_trunc(x);
    s->failed |= !(y >= -2147483648.0 && y <= 2147483647.0);
    push(s, INTEGER, y);
    return;
  case OP_CVR:
    push(s, REAL, x);
    return;
  case OP_SIN:
    push(s, REAL, gmath_sin(gmath_fmod(x, 360) * RADIANS));
    return;
  case OP_COS:
    push(s, REAL, gmath_cos(gmath_fmod(x, 360) * RADIANS));
    return;
  case OP_SQRT:
    s->failed |= x < 0;
    push(s, REAL, x < 0 ? 0 : gmath_sqrt(x));
    return;
  case OP_LN:
  default:
    s->failed |= !(x > 0);
    push(s, REAL,
        !(x > 0)    ? 0
        : op == OP_LN ? gmath_log(x)
                      : gmath_log10(x));
    return;
  }
}

static void arithmetic(Stack * s, Operator op) {
  Value b = pop_number(s);
  Value a = pop_number(s);
  double x = a.number;
  double y = b.number;
  bool whole_ = a.kind == INTEGER && b.kind == INTEGER;
  double out;
  switch (op) {
  case OP_ADD:
  case OP_SUB:
  case OP_MUL:
    out = op == OP_ADD ? x + y : op == OP_SUB ? x - y : x * y;
    if (whole_) {
      push_whole(s, out);
    } else {
      push(s, REAL, out);
    }
    return;
  case OP_DIV:
    s->failed |= y == 0;
    push(s, REAL, y == 0 ? 0 : x / y);
    return;
  case OP_EXP:
    push(s, REAL, gmath_pow(x, y));
    return;
  case OP_ATAN:
    s->failed |= x == 0 && y == 0;
    out = gmath_atan2(x, y) / RADIANS;
    push(s, REAL, out < 0 ? out + 360 : out);
    return;
  default:
    break;
  }
  if (op == OP_GT) {
    push(s, BOOLEAN, x > y);
  } else if (op == OP_GE) {
    push(s, BOOLEAN, x >= y);
  } else if (op == OP_LT) {
    push(s, BOOLEAN, x < y);
  } else {
    push(s, BOOLEAN, x <= y);
  }
}

static void integers(Stack * s, Operator op) {
  int32_t b = pop_integer(s);
  int32_t a = pop_integer(s);
  if (op == OP_BITSHIFT) {
    uint32_t bits = (uint32_t)a;
    bits = b >= 32 || b <= -32 ? 0 : b >= 0 ? bits << b : bits >> -b;
    push(s, INTEGER,
        bits > INT32_MAX ? (double)bits - 4294967296.0 : (double)bits);
    return;
  }
  if (!b || (a == INT32_MIN && b == -1)) {
    s->failed = true;
    return;
  }
  push(s, INTEGER, op == OP_IDIV ? a / b : a % b);
}

static void logical(Stack * s, Operator op) {
  Value b = pop(s);
  Value a = op == OP_NOT ? b : pop(s);
  uint32_t out;
  if (a.kind == REAL || a.kind != b.kind) {
    s->failed = true;
    return;
  }
  /* Only now is each known to fit: a real may be any size. */
  uint32_t x = (uint32_t)(int64_t)a.number;
  uint32_t y = (uint32_t)(int64_t)b.number;
  if (op == OP_NOT) {
    out = a.kind == BOOLEAN ? !x : ~x;
  } else {
    out = op == OP_AND ? x & y : op == OP_OR ? x | y : x ^ y;
  }
  push(s, a.kind,
      out > INT32_MAX ? (double)out - 4294967296.0 : (double)out);
}

static void stack_operator(Stack * s, Operator op) {
  if (op == OP_POP) {
    (void)pop(s);
  } else if (op == OP_DUP) {
    Value a = pop(s);
    push(s, a.kind, a.number);
    push(s, a.kind, a.number);
  } else if (op == OP_EXCH) {
    Value b = pop(s);
    Value a = pop(s);
    push(s, b.kind, b.number);
    push(s, a.kind, a.number);
  } else if (op == OP_INDEX) {
    int32_t n = pop_integer(s);
    if (n < 0 || (size_t)n >= s->depth) {
      s->failed = true;
    } else {
      Value a = s->v[s->depth - 1 - (size_t)n];
      push(s, a.kind, a.number);
    }
  } else if (op == OP_COPY) {
    int32_t n = pop_integer(s);
    if (n < 0 || (size_t)n > s->depth ||
        (size_t)n > MOST_STACK - s->depth) {
      s->failed = true;
    } else {
      memcpy(s->v + s->depth, s->v + s->depth - (size_t)n,
          (size_t)n * sizeof *s->v);
      s->depth += (size_t)n;
    }
  } else {
    int32_t j = pop_integer(s);
    int32_t n = pop_integer(s);
    Value kept[MOST_STACK];
    if (n < 0 || (size_t)n > s->depth) {
      s->failed = true;
    } else if (n) {
      size_t base = s->depth - (size_t)n;
      int32_t up = j % n;
      up += up < 0 ? n : 0;
      memcpy(kept, s->v + base, (size_t)n * sizeof *kept);
      for (int32_t i = 0; i < n; i++) {
        s->v[base + (size_t)((i + up) % n)] = kept[i];
      }
    }
  }
}

static GPDFSCENE_Result calculate(
    const GPDFSCENE_Function * f, const double * in, double * out) {
  Stack s;
  s.depth = 0;
  s.failed = false;
  for (size_t i = 0; i < f->inputs; i++) {
    push(&s, REAL, in[i]);
  }
  /* Every jump goes forward, so this ends. */
  for (size_t at = 0; !s.failed && at < f->length; at++) {
    const Instruction * i = &f->code[at];
    Operator op = (Operator)i->op;
    switch (op) {
    case OP_PUSH_INTEGER:
      push(&s, INTEGER, i->integer);
      break;
    case OP_PUSH_REAL:
      push(&s, REAL, i->real);
      break;
    case OP_PUSH_BOOLEAN:
      push(&s, BOOLEAN, i->integer);
      break;
    case OP_JUMP:
      at = (size_t)i->integer - 1;
      break;
    case OP_JUMP_UNLESS: {
      Value v = pop(&s);
      s.failed |= v.kind != BOOLEAN;
      if (v.number == 0) {
        at = (size_t)i->integer - 1;
      }
      break;
    }
    case OP_ADD:
    case OP_SUB:
    case OP_MUL:
    case OP_DIV:
    case OP_EXP:
    case OP_ATAN:
    case OP_GT:
    case OP_GE:
    case OP_LT:
    case OP_LE:
      arithmetic(&s, op);
      break;
    case OP_EQ:
    case OP_NE: {
      Value b = pop(&s);
      Value a = pop(&s);
      bool same = (a.kind == BOOLEAN) == (b.kind == BOOLEAN) &&
          a.number == b.number;
      push(&s, BOOLEAN, op == OP_EQ ? same : !same);
      break;
    }
    case OP_IDIV:
    case OP_MOD:
    case OP_BITSHIFT:
      integers(&s, op);
      break;
    case OP_AND:
    case OP_OR:
    case OP_XOR:
    case OP_NOT:
      logical(&s, op);
      break;
    case OP_POP:
    case OP_DUP:
    case OP_EXCH:
    case OP_INDEX:
    case OP_COPY:
    case OP_ROLL:
      stack_operator(&s, op);
      break;
    default:
      unary(&s, op);
      break;
    }
  }
  if (s.failed || s.depth < f->outputs) {
    return GPDFSCENE_ERR_CORRUPT;
  }
  for (size_t i = 0; i < f->outputs; i++) {
    const Value * v = &s.v[s.depth - f->outputs + i];
    if (v->kind == BOOLEAN) {
      return GPDFSCENE_ERR_CORRUPT;
    }
    out[i] = v->number;
  }
  return GPDFSCENE_OK;
}

/* ---- Evaluating -------------------------------------------------------- */

static double between(
    double x, double low, double high, double to_low, double to_high) {
  return high == low ? to_low
                     : to_low + (x - low) * (to_high - to_low) / (high - low);
}

/* Multilinear interpolation among the samples around the point. */
static void sampled(
    const GPDFSCENE_Function * f, const double * in, double * out) {
  uint32_t low[GPDFSCENE_SAMPLED_INPUTS];
  double part[GPDFSCENE_SAMPLED_INPUTS];
  size_t stride[GPDFSCENE_SAMPLED_INPUTS];
  size_t step = f->outputs;

  for (size_t i = 0; i < f->inputs; i++) {
    double e = between(in[i], f->domain[2 * i], f->domain[2 * i + 1],
        f->encode_in[2 * i], f->encode_in[2 * i + 1]);
    e = clamp(e, 0, f->size[i] - 1.0);
    low[i] = (uint32_t)e;
    part[i] = e - low[i];
    stride[i] = step;
    step *= f->size[i];
  }
  for (size_t j = 0; j < f->outputs; j++) {
    out[j] = 0;
  }
  for (size_t corner = 0; corner < (size_t)1 << f->inputs; corner++) {
    double weight = 1;
    size_t at = 0;
    for (size_t i = 0; i < f->inputs && weight != 0; i++) {
      bool upper = corner >> i & 1;
      weight *= upper ? part[i] : 1 - part[i];
      at += (low[i] + (upper && part[i] != 0)) * stride[i];
    }
    for (size_t j = 0; weight != 0 && j < f->outputs; j++) {
      out[j] += weight * f->samples[at + j];
    }
  }
  for (size_t j = 0; j < f->outputs; j++) {
    out[j] = f->decode[2 * j] +
        out[j] * (f->decode[2 * j + 1] - f->decode[2 * j]);
  }
}

GPDFSCENE_Result gpdfscene_function_evaluate(
    const GPDFSCENE_Function * f, const double * in, double * out) {
  double x[VALUES];
  GPDFSCENE_Result result = GPDFSCENE_OK;

  if (!f || !in || !out) {
    return GPDFSCENE_ERR_INVALID;
  }
  if (f->type < 0) {
    for (size_t i = 0; result == GPDFSCENE_OK && i < f->part_count; i++) {
      result = gpdfscene_function_evaluate(f->parts[i], in, &out[i]);
    }
    return result;
  }
  for (size_t i = 0; i < f->inputs; i++) {
    x[i] = clamp(in[i], f->domain[2 * i], f->domain[2 * i + 1]);
  }
  if (f->type == 0) {
    sampled(f, x, out);
  } else if (f->type == 2) {
    double power = gmath_pow(x[0], f->exponent);
    if (!finite_number(power)) {
      return GPDFSCENE_ERR_CORRUPT;
    }
    for (size_t j = 0; j < f->outputs; j++) {
      out[j] = f->c0[j] + power * (f->c1[j] - f->c0[j]);
    }
  } else if (f->type == 3) {
    size_t i = 0;
    double low;
    double high;
    double to;
    while (i + 1 < f->part_count && x[0] >= f->bounds[i]) {
      i++;
    }
    low = i ? f->bounds[i - 1] : f->domain[0];
    high = i + 1 < f->part_count ? f->bounds[i] : f->domain[1];
    to = between(x[0], low, high, f->encode[2 * i], f->encode[2 * i + 1]);
    result = gpdfscene_function_evaluate(f->parts[i], &to, out);
  } else {
    result = calculate(f, x, out);
  }
  for (size_t j = 0;
      result == GPDFSCENE_OK && f->has_range && j < f->outputs; j++) {
    out[j] = clamp(out[j], f->range[2 * j], f->range[2 * j + 1]);
  }
  return result;
}
