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
 * Display lists written as PDF pages.
 *
 * This half of the library includes no header of the half that reads page
 * content.
 *
 * A list is in the units of its target, y down, with the page's top left corner
 * at the origin.  Paths, strokes, fills and clips in solid colors, groups with
 * their opacity and blend mode, and pictures placed more than once (written as
 * form XObjects) are written as PDF operators.  A stroke PDF cannot state is
 * written as the filled outline of the same region.  Conic and elliptical arcs become cubics
 * within the tolerance, and are reported as approximated.
 *
 * Linear and radial gradients are written as shadings, repeated and reflected
 * ends by copying the color line and translucent stops as soft masks, meshes as
 * shadings, their alphas as soft masks, image paints as images, drawn again
 * where the outline leaves them, tiling patterns, and soft masks in the graphics state.  Sweep gradients, which PDF
 * has no shading for, are written as patch meshes, a wedge to a patch.  Other
 * gradients, patterns and masks, hatches and filters are refused, and the render's
 * report says so, unless the options give a fallback to draw them.
 *
 * Glyphs named by a font are written as text with a subset of the font, or as
 * outlines under invisible text where the font cannot be embedded.
 */

#ifndef GHOTI_IO_GPDFSCENE_WRITE_H
#define GHOTI_IO_GPDFSCENE_WRITE_H

#include <ghoti.io/pdf-scene/macros.h>

#include <ghoti.io/pdf-scene/core.h>
#include <ghoti.io/pdf/doc.h>
#include <ghoti.io/pdf/save.h>
#include <ghoti.io/shape-scene/report.h>
#include <ghoti.io/shape-scene/sink.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** How far, in the list's target units, a written curve may lie from the curve
 * it stands for, when the options give none. */
#define GPDFSCENE_WRITE_TOLERANCE 0.01

/** The pixels an inch a fallback's picture has, when the options give none. */
#define GPDFSCENE_FALLBACK_RESOLUTION 150.0

/** @brief What a fallback is asked to draw. */
typedef struct GPDFSCENE_Fallback_Request {
  /** One item the writer cannot say, a group with all that is in it, alone in a
   * closed list of a store of its own.  Both last until the callback
   * returns. */
  const GSHSCENE_List * list;
  /** From the list's units to the picture's pixels, y down: the render
   * target's map. */
  GSHGEOM_Map map;
  uint32_t width;         ///< The picture's, in pixels.
  uint32_t height;        ///< Its height.
  GSHSCENE_Reason reason; ///< Why the writer cannot say it.
} GPDFSCENE_Fallback_Request;

/**
 * Draw what the writer cannot say as pixels.  The library renders nothing
 * itself, so the caller does, with a sink of its choosing.
 *
 * @param context The options' `fallback_context`.
 * @param request What to draw.
 * @param rgba `width * height * 4` bytes, all zero: straight (not
 *   premultiplied) sRGB and alpha, a row after another from the top.
 * @return False to leave the item refused.
 */
typedef bool (*GPDFSCENE_Fallback)(void * context,
    const GPDFSCENE_Fallback_Request * request, uint8_t * rgba);

/**
 * What a written document conforms to.
 *
 * Under PDF/A (ISO 19005) the file carries the identification in its XMP
 * metadata and an sRGB output intent, and images are not smoothed.
 * gpdfscene_writer_save() refuses, with ::GPDFSCENE_ERR_UNSUPPORTED, a save
 * that encrypts, and under levels U and A a glyph with no text to map it to.
 * Level B asks that the file look the same anywhere; level U also that its text
 * be recoverable; level A also that it be tagged, so a save without a structure
 * and a language is refused, as is text in the Unicode private use areas.  Part
 * 3 is part 2 with attachments allowed.  Part 4 is written as PDF 2.0, which
 * has no information dictionary: what gpdf_doc_set_metadata() put there is left
 * in the XMP metadata only.
 */
typedef enum {
  GPDFSCENE_CONFORMANCE_NONE = 0, ///< Nothing is claimed.
  GPDFSCENE_CONFORMANCE_PDFA_2B,  ///< PDF/A-2b.
  GPDFSCENE_CONFORMANCE_PDFA_2U,  ///< PDF/A-2u.
  GPDFSCENE_CONFORMANCE_PDFA_2A,  ///< PDF/A-2a.
  GPDFSCENE_CONFORMANCE_PDFA_3A,  ///< PDF/A-3a.
  GPDFSCENE_CONFORMANCE_PDFA_3B,  ///< PDF/A-3b.
  GPDFSCENE_CONFORMANCE_PDFA_3U,  ///< PDF/A-3u.
  GPDFSCENE_CONFORMANCE_PDFA_4,   ///< PDF/A-4.
  GPDFSCENE_CONFORMANCE_COUNT     ///< Number of values; not itself one.
} GPDFSCENE_Conformance;

/** @brief How to write.  All zero is the default. */
typedef struct GPDFSCENE_Write_Options {
  /** 0 for ::GPDFSCENE_WRITE_TOLERANCE; otherwise from 2^-14 to 16. */
  double tolerance;
  /** Write streams as they are and objects in plain tables, so that the file
   * can be read as text. */
  bool uncompressed;
  /** The most bytes of content for one page; 0 for 256 MiB. */
  size_t max_content_bytes;
  /**
   * Draws what the writer would refuse among fills, strokes and groups, hatches
   * and filtered groups among them; NULL for none.  What it draws is written as
   * an image and reported as approximated.  Its picture is of the whole page,
   * cut to what is not clear; the page's clips and enclosing groups, and the
   * item's own opacity and blend if it is a group, are written as PDF's.  A
   * filter of the backdrop, and what is inside a tiling pattern or a mask, stay
   * refused.
   */
  GPDFSCENE_Fallback fallback;
  void * fallback_context; ///< Passed to it.
  /** Pixels an inch; 0 for ::GPDFSCENE_FALLBACK_RESOLUTION, else 1 to 2400.
   * A page whose picture would pass 2^26 pixels stays refused. */
  double fallback_resolution;
  /** The unit of the writer's lengths, as a ::GSHSCENE_Target's `unit`: of
   * its lists, its page sizes, and where its links and outline entries lie.
   * 0 is points.  A sink takes the unit from its target instead. */
  uint32_t unit;
  /**
   * Refuse the save, with ::GPDFSCENE_ERR_UNSUPPORTED, if a font lacks a glyph
   * a run asks for.  Without this such a run is written with the font's
   * `.notdef`, or, where `conformance` or `accessible` forbids naming it,
   * filled as outlines with its text invisible over it: the text can still be
   * found and read aloud, and the page shows an empty box.  A sink ignores it.
   */
  bool require_glyphs;
  /** A standard the written document follows, a ::GPDFSCENE_Conformance.  A
   * sink ignores it. */
  uint32_t conformance;
  /**
   * Make the document follow PDF/UA-1 (ISO 14289-1), which may be asked
   * together with `conformance`.  It takes a tagged document with a language
   * and, set on gpdfscene_writer_document() before the save, a title.
   *
   * gpdfscene_writer_set_structure() then refuses, with
   * ::GPDFSCENE_ERR_UNSUPPORTED, no language; a type that is not standard or
   * is where its kind may not be (rows, cells, list and contents items);
   * headings that skip a level, or mix `H` with `H1`..`H6`; a `TH` without a
   * scope; a `Figure` or `Formula` without alternate or actual text; and
   * a table whose cells, spans counted, do not fill its rows alike: a gap, an
   * overlap, a span past the last row, or more than 1000 columns.  gpdfscene_writer_add_link() refuses a link
   * without a description or not the content of a `Link` element, and
   * gpdfscene_writer_save() a document that is not tagged or has no title, a
   * glyph with no text, and encryption that withholds
   * ::GPDF_PERMIT_ACCESSIBILITY.
   *
   * Whether what is tagged is tagged rightly, and whether alternate text says
   * what a picture shows, only a person can judge.  A sink ignores this.
   */
  bool accessible;
} GPDFSCENE_Write_Options;

/**
 * Make a sink that writes a list as a PDF file of one page.
 *
 * It draws a ::GSHSCENE_TARGET_STREAM target and hands the file to the target's
 * ::GSHSCENE_Writer.  The target's unit says what the list's units and the page
 * size are: points (also the meaning of zero), pixels of 0.75 points, inches or
 * millimeters.
 *
 * @param allocator For all of its memory, or NULL for the default.
 * @param limits For the sink contract, or NULL for the defaults.
 * @param width The page's width in target units; positive and finite.
 * @param height Its height.
 * @param options How to write, or NULL for the defaults.
 * @param out Receives the sink; destroy it with gshscene_sink_destroy().
 * @return ::GPDFSCENE_OK, ::GPDFSCENE_ERR_INVALID or ::GPDFSCENE_ERR_OOM.
 */
GPDFSCENE_API GPDFSCENE_Result gpdfscene_sink_create(
    const GPDF_Allocator * allocator, const GSHSCENE_Limits * limits,
    double width, double height, const GPDFSCENE_Write_Options * options,
    GSHSCENE_Sink ** out);

/** @brief A document being built from lists, a page each. */
typedef struct GPDFSCENE_Writer GPDFSCENE_Writer;

/**
 * Start a document with no pages.
 *
 * @param allocator For all of its memory, or NULL for the default.
 * @param options How to write, or NULL for the defaults.
 * @param out Receives the writer; free it with gpdfscene_writer_destroy().
 * @return ::GPDFSCENE_OK, ::GPDFSCENE_ERR_INVALID or ::GPDFSCENE_ERR_OOM.
 */
GPDFSCENE_API GPDFSCENE_Result gpdfscene_writer_create(
    const GPDF_Allocator * allocator, const GPDFSCENE_Write_Options * options,
    GPDFSCENE_Writer ** out);

/** @brief Free a writer and its document.  NULL is ignored. */
GPDFSCENE_API void gpdfscene_writer_destroy(GPDFSCENE_Writer * writer);

/**
 * Add a page that draws a list.  Lengths are in the options' `unit`.
 *
 * On any result other than ::GPDFSCENE_OK no page is added.  Under PDF/A a
 * page with a side under 3 points or over 14400 is ::GPDFSCENE_ERR_LIMIT.
 *
 * @param writer The writer.
 * @param list A closed list.
 * @param width The page's width.
 * @param height Its height.
 * @param flags `GSHSCENE_RENDER_STRICT`, or 0.
 * @param report Receives what was refused or approximated, or NULL.
 * @return ::GPDFSCENE_OK; ::GPDFSCENE_ERR_UNSUPPORTED under strict when
 *   something was refused; ::GPDFSCENE_ERR_LIMIT, ::GPDFSCENE_ERR_OOM,
 *   ::GPDFSCENE_ERR_INVALID or ::GPDFSCENE_ERR_INTERNAL.
 */
GPDFSCENE_API GPDFSCENE_Result gpdfscene_writer_add_page(
    GPDFSCENE_Writer * writer, const GSHSCENE_List * list, double width,
    double height, uint32_t flags, GSHSCENE_Report * report);

/** Which cells a table's header cell heads (ISO 32000-1 14.8.5.7). */
typedef enum {
  GPDFSCENE_SCOPE_NONE = 0, ///< Not said.
  GPDFSCENE_SCOPE_ROW,      ///< Those of its row.
  GPDFSCENE_SCOPE_COLUMN,   ///< Those of its column.
  GPDFSCENE_SCOPE_BOTH,     ///< Both.
  GPDFSCENE_SCOPE_COUNT     ///< Number of values; not itself one.
} GPDFSCENE_Scope;

/** The most rows or columns a table cell covers. */
#define GPDFSCENE_MOST_SPAN 1000

/** The most header cells one cell names. */
#define GPDFSCENE_MOST_HEADERS 1000

/** A structure element of a tagged document (ISO 32000-1 14.8.4). */
typedef struct GPDFSCENE_Element {
  /** The structure type: `Document`, `H1`, `P`, `Figure`, `Table` and so on;
   * ASCII letters, digits, `.`, `-` and `_`. */
  const char * type;
  /** The index of the parent, an earlier element, or ::GPDFSCENE_NO_PARENT. */
  size_t parent;
  const char * alternate;   ///< `/Alt`, UTF-8, or NULL.
  const char * actual_text; ///< `/ActualText`, UTF-8, or NULL.
  const char * language;    ///< `/Lang`, or NULL for the document's.
  /** Which cells a `TH` heads, a ::GPDFSCENE_Scope; none for other types. */
  uint32_t scope;
  /** How many rows and columns a `TH` or `TD` covers, at most
   * ::GPDFSCENE_MOST_SPAN; 0 is one, and other types take none. */
  uint32_t row_span;
  uint32_t column_span; ///< As `row_span`.
  /** The cells that head a `TH` or `TD`, where its row and column do not say:
   * the indices of `TH` elements of the same table, at most
   * ::GPDFSCENE_MOST_HEADERS.  They are given identifiers, and this cell's
   * `Headers` attribute names them.  Other types take none. */
  const size_t * headers;
  size_t header_count; ///< How many `headers` there are.
} GPDFSCENE_Element;

/** The parent of an element at the top of the tree. */
#define GPDFSCENE_NO_PARENT SIZE_MAX

/**
 * Make the document a tagged one, before its first page.
 *
 * A list item's `tag` (gshscene_list_set_tag()) says which element it is
 * content of: tag `n` is `elements[n - 1]`, and 0 is an artifact, which no
 * reader of the structure reads.  An untagged item of an instanced picture is
 * the instance's.  A tag past `count` makes gpdfscene_writer_add_page()
 * ::GPDFSCENE_ERR_INVALID.
 *
 * The order of the array is the order of reading: an element's children come in
 * it, whatever order they were painted in.
 *
 * @param writer The writer.
 * @param elements The elements, each after its parent; copied.
 * @param count At least 1 and at most 2^20.
 * @param language The document's language (`en-US`), or NULL to set none.
 * @return ::GPDFSCENE_OK, ::GPDFSCENE_ERR_OOM, or ::GPDFSCENE_ERR_INVALID: a
 *   second call, a page already added, or an element that is not as said.
 */
GPDFSCENE_API GPDFSCENE_Result gpdfscene_writer_set_structure(
    GPDFSCENE_Writer * writer, const GPDFSCENE_Element * elements,
    size_t count, const char * language);

/** An area of a page that leads somewhere (ISO 32000-1 12.5.6.5).  All in
 * the writer's unit, from the page's top left, y down, as a list is. */
typedef struct GPDFSCENE_Link {
  size_t page;   ///< The page it is on, from 0; already added.
  double x;      ///< Its left edge.
  double y;      ///< Its top edge.
  double width;  ///< Positive.
  double height; ///< Positive.
  /** Where it leads: an address, in ASCII with no spaces or control
   * characters, or NULL for a place in the document. */
  const char * uri;
  size_t to_page; ///< Without `uri` or `to_name`: the page, already added.
  double to_x;    ///< And the point of it to show at the window's top left.
  double to_y;
  /** What it says to someone who cannot see it, UTF-8, or NULL. */
  const char * description;
  /** In a tagged document, the element it belongs to, numbered as an item's
   * tag is (usually a `Link`); 0 for none. */
  size_t element;
  /** Or, without `uri`, the name of a destination already given to
   * gpdfscene_writer_set_destinations(); NULL otherwise. */
  const char * to_name;
} GPDFSCENE_Link;

/**
 * Add a link to a page.
 * @return ::GPDFSCENE_OK, ::GPDFSCENE_ERR_OOM, ::GPDFSCENE_ERR_LIMIT past
 *   65536 links, or ::GPDFSCENE_ERR_INVALID, with nothing added: a page that
 *   has not been added, an empty or non-finite area, an address or text that is
 *   not as said, or an element the document has not.
 */
GPDFSCENE_API GPDFSCENE_Result gpdfscene_writer_add_link(
    GPDFSCENE_Writer * writer, const GPDFSCENE_Link * link);

/** A place a name leads to, from within the document or from outside it (as
 * `file.pdf#nameddest=intro` does). */
typedef struct GPDFSCENE_Destination_Name {
  const char * name; ///< UTF-8, not empty.
  size_t page;       ///< The page, from 0; already added.
  double x;          ///< The point of it to show at the window's top left.
  double y;
} GPDFSCENE_Destination_Name;

/**
 * Name places of the document (ISO 32000-1 12.3.2.3).  Once; links may then
 * lead to the names.
 *
 * @return ::GPDFSCENE_OK; ::GPDFSCENE_ERR_INVALID, with nothing named, for a
 *   second call, no names, a name that is empty, not UTF-8 or given twice, or
 *   a page or a point that is not one.
 */
GPDFSCENE_API GPDFSCENE_Result gpdfscene_writer_set_destinations(
    GPDFSCENE_Writer * writer, const GPDFSCENE_Destination_Name * names,
    size_t count);

/** An entry of the outline, or bookmarks. */
typedef struct GPDFSCENE_Outline_Item {
  const char * title; ///< UTF-8.
  /** How deep: 0 at the top, and at most one more than the entry before. */
  size_t level;
  size_t page; ///< The page it shows, from 0; already added.
  double y;    ///< How far down that page, in the writer's unit.
} GPDFSCENE_Outline_Item;

/**
 * Give the document its outline, once, after the pages it names.  Entries are
 * in reading order, each before those under it, and all are shown open.
 * @return ::GPDFSCENE_OK, ::GPDFSCENE_ERR_OOM, or ::GPDFSCENE_ERR_INVALID: a
 *   second call, no entries or more than 2^20, or one that is not as said.
 */
GPDFSCENE_API GPDFSCENE_Result gpdfscene_writer_set_outline(
    GPDFSCENE_Writer * writer, const GPDFSCENE_Outline_Item * items,
    size_t count);

/**
 * The document so far, for what this writer does not do: set its information
 * dictionary, its metadata or its encryption.  The writer owns it, and it is
 * valid until the writer is destroyed.
 */
GPDFSCENE_API GPDF_Doc * gpdfscene_writer_document(GPDFSCENE_Writer * writer);

/**
 * Why the writer last answered ::GPDFSCENE_ERR_UNSUPPORTED from
 * gpdfscene_writer_set_structure(), gpdfscene_writer_add_link() or
 * gpdfscene_writer_save(): which rule of the standard asked for would be
 * broken, in English, for a person.  NULL where the last such call gave no
 * reason.  The text lasts as long as the program.
 *
 * A page that cannot be written says so in its report instead.
 */
GPDFSCENE_API const char * gpdfscene_writer_refusal(
    const GPDFSCENE_Writer * writer);

/**
 * Save the document.
 *
 * @param writer The writer.
 * @param options How, or NULL for a rewrite with streams compressed as the
 *   writer's options say.
 * @param write Takes the bytes.
 * @param context Passed to it.
 * @return As gpdf_doc_save(), in this library's terms.
 */
GPDFSCENE_API GPDFSCENE_Result gpdfscene_writer_save(GPDFSCENE_Writer * writer,
    const GPDF_SaveOptions * options, GPDF_Write write, void * context);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GPDFSCENE_WRITE_H
