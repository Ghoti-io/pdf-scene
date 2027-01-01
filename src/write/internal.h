/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io PDF Scene.
 *
 * Ghoti.io PDF Scene is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io PDF Scene is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 *
 * Shared between the parts of the writer.
 */

#ifndef GHOTI_IO_GPDFSCENE_WRITE_INTERNAL_H
#define GHOTI_IO_GPDFSCENE_WRITE_INTERNAL_H

#include <ghoti.io/color/color.h>
#include <ghoti.io/color/transform.h>
#include <ghoti.io/pdf-scene/macros.h>

#include <ghoti.io/pdf-scene/write.h>

#include <ghoti.io/pdf/assemble.h>
#include <ghoti.io/pdf/edit.h>
#include <ghoti.io/pdf/object.h>
#include <ghoti.io/shape-geometry/map.h>
#include <ghoti.io/shape-geometry/path.h>
#include <ghoti.io/shape-scene/glyph.h>
#include <ghoti.io/shape-scene/glyph_provider.h>
#include <ghoti.io/shape-scene/resource.h>

/** Bytes of a content stream.  `failed` sticks. */
typedef struct {
  char * data;
  size_t length;
  size_t capacity;
  size_t limit;
  const GPDF_Allocator * allocator;
  GSHSCENE_Result failed;
} Gpdfw_Buffer;

void gpdfw_text(Gpdfw_Buffer * buffer, const char * text);
/** A number and a space, with at most `decimals` (up to 9) places. */
void gpdfw_number(Gpdfw_Buffer * buffer, double value, int decimals);
void gpdfw_free(Gpdfw_Buffer * buffer);
/** The six operands of a map, and ` cm`. */
void gpdfw_matrix(Gpdfw_Buffer * buffer, const GSHGEOM_Map * map);

/** A path of moves, lines, cubics and closes within `tolerance` of another. */
GSHSCENE_Result gpdfw_lower(const GPDF_Allocator * allocator,
    const GSHGEOM_Path * path, double tolerance, GSHGEOM_Path ** out);
/** A lowered path as operators, each point through `map` if not NULL. */
void gpdfw_path(
    Gpdfw_Buffer * buffer, const GSHGEOM_Path * path, const GSHGEOM_Map * map);

/** A font the pages draw with. */
typedef struct Gpdfw_Font Gpdfw_Font;
/** The fonts of glyphs that draw nothing, for text written over outlines. */
typedef struct Gpdfw_Blank Gpdfw_Blank;
/** A font index with this set names one of them. */
#define GPDFW_BLANK_FONT UINT32_C(0x80000000)

/* One marked content sequence: its element, and when it was painted. */
typedef struct {
  size_t element;
  uint64_t sequence;
} Gpdfw_Mark;

/* The sequences of one content stream, by MCID. */
typedef struct {
  Gpdfw_Mark * items;
  size_t count;
  size_t capacity;
} Gpdfw_Marks;

/** A tagged document's elements and marked content. */
typedef struct Gpdfw_Structure Gpdfw_Structure;

/* The most structure elements a document is given. */
#define GPDFW_MOST_ELEMENTS (UINT32_C(1) << 20)

static inline bool gpdfw_part_one(uint32_t conformance) {
  return conformance == GPDFSCENE_CONFORMANCE_PDFA_1A ||
      conformance == GPDFSCENE_CONFORMANCE_PDFA_1B;
}

/** The growing document and what its pages share. */
typedef struct {
  const GPDF_Allocator * allocator;
  GPDF_Doc * doc;
  GPDF_Arena * arena;
  GPDF_Ref * pages;
  size_t page_count;
  size_t page_capacity;
  Gpdfw_Font ** fonts;
  size_t font_count;
  Gpdfw_Blank * blank;
  Gpdfw_Structure * structure; /* NULL for an untagged document. */
  size_t link_count;
  bool outlined;
  uint32_t conformance;  /* A GPDFSCENE_Conformance. */
  const GPDFSCENE_Originals * originals; /* Or NULL. */
  /* The profile streams written for them, each once. */
  struct Gpdfw_Profile {
    const uint8_t * data;
    GPDF_Ref ref;
  } * profiles;
  size_t profile_count;
  const char * refusal;  /* Why the last refusal was, or NULL. */
  bool missing_glyph;    /* A run has a glyph its font lacks. */
  bool require_glyphs;   /* And that refuses the save. */
  bool intended;         /* The output intent is written. */
  bool accessible;       /* PDF/UA was asked. */
  bool ua2;              /* And part 2 of it. */
  bool private_text;     /* A run's own text has a private use character. */
  /* The destinations' names as written, in the order of their bytes. */
  const GPDF_Object ** names;
  size_t name_count;
} Gpdfw_Document;

/* The most links a document is given. */
/* Points to one of a target's units. */
double gpdfw_points_per_unit(uint32_t unit_of_target);

#define GPDFW_MOST_LINKS 65536

GSHSCENE_Result gpdfw_add_link(
    Gpdfw_Document * document, const GPDFSCENE_Link * link);
GSHSCENE_Result gpdfw_set_destinations(Gpdfw_Document * document,
    const GPDFSCENE_Destination_Name * items, size_t count);
GSHSCENE_Result gpdfw_set_outline(Gpdfw_Document * document,
    const GPDFSCENE_Outline_Item * items, size_t count);
/* An annotation that is content of an element. */
GSHSCENE_Result gpdfw_structure_annotation(Gpdfw_Document * document,
    size_t element, size_t page, GPDF_Ref annotation);
/* UTF-8, and a text string of it. */
bool gpdfw_is_utf8(const char * text);
GSHSCENE_Result gpdfw_text_string(Gpdfw_Document * document,
    const char * text, const GPDF_Object ** out);
/* Set entries of the dictionary `ref` is, keeping its others. */
GSHSCENE_Result gpdfw_put(Gpdfw_Document * document, GPDF_Ref ref,
    const char * const * names, const GPDF_Object * const * values,
    size_t count);

GSHSCENE_Result gpdfw_structure_set(Gpdfw_Document * document,
    const GPDFSCENE_Element * elements, size_t count, const char * language);
void gpdfw_structure_clear(Gpdfw_Document * document);
/* The object element `element` is written as. */
GSHSCENE_Result gpdfw_structure_ref(
    Gpdfw_Document * document, size_t element, GPDF_Ref * out);
/* An element's parent, ::GPDFSCENE_NO_PARENT at the top; its alternate text;
 * and whether it has content of its own, marked or an annotation. */
size_t gpdfw_structure_parent(
    const Gpdfw_Document * document, size_t element);
const char * gpdfw_structure_alternate(
    const Gpdfw_Document * document, size_t element);
void gpdfw_structure_own_content(
    const Gpdfw_Document * document, bool * out);
/* How many elements there are; 0 for an untagged document. */
size_t gpdfw_structure_count(const Gpdfw_Document * document);
const char * gpdfw_structure_type(
    const Gpdfw_Document * document, size_t element);
GSHSCENE_Result gpdfw_marks_add(const GPDF_Allocator * allocator,
    Gpdfw_Document * document, Gpdfw_Marks * marks, size_t element);
void gpdfw_marks_free(const GPDF_Allocator * allocator, Gpdfw_Marks * marks);
/* How many content streams have marks: the next one's key in the parent
 * tree. */
size_t gpdfw_structure_streams(const Gpdfw_Document * document);
/* Take a finished stream's marks: a form's, or with number 0 the page's. */
GSHSCENE_Result gpdfw_structure_take(Gpdfw_Document * document,
    Gpdfw_Marks * marks, size_t page, GPDF_Ref form);
/* Forget the streams past `streams`, of a page that was not added. */
void gpdfw_structure_truncate(Gpdfw_Document * document, size_t streams);
/* Write the tree's objects and name it in the catalog. */
GSHSCENE_Result gpdfw_structure_finish(Gpdfw_Document * document);

GSHSCENE_Result gpdfw_result(GPDF_Result result);
GSHSCENE_Result gpdfw_document_init(
    Gpdfw_Document * document, const GPDF_Allocator * allocator);
void gpdfw_document_clear(Gpdfw_Document * document);
/** A dictionary of names to values, the keys given as text. */
GSHSCENE_Result gpdfw_dictionary(Gpdfw_Document * document,
    const char * const * keys, const GPDF_Object * const * values, size_t count,
    const GPDF_Object ** out);
GSHSCENE_Result gpdfw_name(
    Gpdfw_Document * document, const char * text, const GPDF_Object ** out);
GSHSCENE_Result gpdfw_box(Gpdfw_Document * document, double x0, double y0,
    double x1, double y1, const GPDF_Object ** out);
/** Add a page of `width` by `height` points with its content and resources. */
GSHSCENE_Result gpdfw_add_page(Gpdfw_Document * document, double width,
    double height, const void * content, size_t length,
    const GPDF_Object * resources, bool transparency, int64_t struct_parents);

/* A page's name for a font is its index, with the part above these bits. */
#define GPDFW_PART_SHIFT 20

/* The font of a face resource and its index among the document's; `*out` is
 * NULL for one that cannot be embedded, whose runs are drawn as paths. */
GSHSCENE_Result gpdfw_font_find(Gpdfw_Document * document,
    const GSHSCENE_Resource * face, size_t * out_index, Gpdfw_Font ** out);
GPDF_Ref gpdfw_font_ref(const Gpdfw_Document * document, size_t index);
uint32_t gpdfw_font_glyphs(const Gpdfw_Font * font);
/* The code that draws a glyph, of gpdfw_font_digits() hex digits, in the
 * font of gpdfw_font_part(): both for a glyph gpdfw_font_use() has had. */
uint32_t gpdfw_font_code(const Gpdfw_Font * font, uint32_t glyph);
uint32_t gpdfw_font_part(const Gpdfw_Font * font, uint32_t glyph);
int gpdfw_font_digits(const Gpdfw_Font * font);
/* Note that a run draws these glyphs for this text (NULL: unknown).  `*plain`
 * is false where the run must carry the text itself. */
GSHSCENE_Result gpdfw_font_use(Gpdfw_Document * document, Gpdfw_Font * font,
    const GSHSCENE_Glyph * glyphs, size_t count,
    const GSHSCENE_Run_Text * text, bool * plain);
/* `/Span <</ActualText ...>> BDC`, to be closed with `EMC`. */
void gpdfw_actual_text(Gpdfw_Buffer * buffer, const GSHSCENE_Run_Text * text);
/* Write the objects of every font that has changed. */
/* What takes three channels of `space` to sRGB; the caller frees it. */
GSHSCENE_Result gpdfw_to_srgb(const GPDF_Allocator * allocator,
    const GSHSCENE_Color_Space * space, GCOL_Transform ** out);

/* The window of an image as an image XObject.  `tint`, the color an alpha-only
 * image is painted in, is NULL for any other.  `stencil` is set for one that
 * takes its color from the content, `masked` for one with a soft mask. */
GSHSCENE_Result gpdfw_image_add(Gpdfw_Document * document,
    const GPDF_Allocator * allocator, const GSHSCENE_Resource * image,
    const uint32_t window[4], bool interpolate, const double * tint,
    GPDF_Ref * out, bool * stencil, bool * masked);

GSHSCENE_Result gpdfw_fonts_finish(Gpdfw_Document * document);
/**
 * The font and code that stand for the characters of `text` from `*at` up to
 * `end`, as many of them as one code may, and `width` thousandths of an em
 * wide; `*at` moves past them.
 */
GSHSCENE_Result gpdfw_blank_code(Gpdfw_Document * document,
    const char * text, size_t * at, size_t end, double width, uint32_t * font,
    uint8_t * code);
void gpdfw_fonts_clear(Gpdfw_Document * document);
/* Whether a glyph in use has no text of its own. */
bool gpdfw_fonts_unmapped(const Gpdfw_Document * document);
/* Whether a glyph in use stands for a private use character. */
bool gpdfw_fonts_private(const Gpdfw_Document * document);
/* Whether the document has a structure, which names a language. */
bool gpdfw_structure_has_language(const Gpdfw_Document * document);
/* The identification and the output intent of PDF/A. */
GSHSCENE_Result gpdfw_pdfa_finish(Gpdfw_Document * document);
/* What of the finished document its PDF/A part does not allow, or NULL; for
 * part 1 the transparency groups that change nothing are taken off. */
GSHSCENE_Result gpdfw_pdfa_hold(
    Gpdfw_Document * document, const char ** why);
/* Catalog version 2.0 and no information dictionary. */
GSHSCENE_Result gpdfw_pdf_2(Gpdfw_Document * document);
/* Whether the structure is one PDF/UA-1, or with `ua2` PDF/UA-2, allows. */
GSHSCENE_Result gpdfw_ua_structure(const GPDF_Allocator * allocator,
    const GPDFSCENE_Element * elements, size_t count, const char * language,
    bool ua2, const char ** why);
/* Under PDF/UA-2, whether content is only where elements may hold it.  Sets
 * the document's refusal. */
GSHSCENE_Result gpdfw_ua_content(Gpdfw_Document * document);
/* Whether UTF-8 text, or NULL, has a private use character. */
bool gpdfw_has_private(const char * text, size_t length);
GSHSCENE_Result gpdfw_ua_finish(Gpdfw_Document * document);

/** How a sink is configured. */
typedef struct {
  double width;  ///< 0: the builder gives each page its size.
  double height;
  double tolerance;
  bool uncompressed;
  int compression_level; /* As GPDF_SaveOptions has it. */
  size_t max_content_bytes;
  Gpdfw_Document * document; ///< The builder's, or NULL for a file a render.
  GPDFSCENE_Fallback fallback;
  void * fallback_context;
  double fallback_resolution;
  const GPDFSCENE_Originals * originals;
  /** Write the next page as a picture with its text unseen over it; cleared
   * by the sink where the fallback declines. */
  bool picture;
} Gpdfw_Config;

/* The most pixels a fallback's picture has. */
#define GPDFW_MOST_PIXELS (UINT32_C(1) << 26)

/* Item `index` of `list`, a group with what is in it, drawn by the caller's
 * fallback into a picture of `request`'s size, and written as an image of its
 * part that is not clear: `window` receives it, left, top, right, bottom.
 * `*drawn` is false, and nothing written, where the fallback declines; an
 * image is written where `window` is not empty. */
GSHSCENE_Result gpdfw_fallback_image(Gpdfw_Document * document,
    const GPDF_Allocator * allocator, const Gpdfw_Config * config,
    const GSHSCENE_List * list, size_t index,
    const GSHSCENE_Color * foreground, const GSHSCENE_Resource * palette,
    GPDFSCENE_Fallback_Request * request, GPDF_Ref * out, uint32_t window[4],
    bool * drawn);

/* A picture of all of `list`, opaque, as an image XObject.  `*drawn` is false
 * where the fallback declines. */
GSHSCENE_Result gpdfw_fallback_page(Gpdfw_Document * document,
    const GPDF_Allocator * allocator, const Gpdfw_Config * config,
    const GSHSCENE_List * list, GPDFSCENE_Fallback_Request * request,
    GPDF_Ref * out, bool * drawn);
/* Whether the page added last draws with anything seen through. */
GSHSCENE_Result gpdfw_page_seen_through(
    Gpdfw_Document * document, bool * seen);

GSHSCENE_Result gpdfw_sink_create(const GPDF_Allocator * allocator,
    const GSHSCENE_Limits * limits, const Gpdfw_Config * config,
    GSHSCENE_Sink ** out, Gpdfw_Config ** out_config);

#endif // GHOTI_IO_GPDFSCENE_WRITE_INTERNAL_H
