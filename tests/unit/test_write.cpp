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
 * The writer: a list written as PDF draws what the list draws.  Scenes our own
 * reader can read are read back and drawn; every scene is also left in
 * $GPDFSCENE_WRITE_DUMP, if set, with its own drawing, for `make write-check`
 * to compare with other renderers.
 */

#include <ghoti.io/shape-scene/mesh.h>
#include <ghoti.io/shape-scene/hatch.h>
#include <ghoti.io/shape-scene/filter.h>
#include <ghoti.io/shape-scene/mask.h>
#include <ghoti.io/shape-scene/pattern.h>
#include <ghoti.io/shape-scene/image_paint.h>
#include <ghoti.io/shape-scene/image.h>
#include <ghoti.io/pdf-scene/render.h>
#include <ghoti.io/pdf-scene/write.h>
#include <ghoti.io/pdf-scene/check.h>
#include <ghoti.io/pdf/outline.h>
#include <ghoti.io/pdf/annotation.h>
#include <ghoti.io/pdf/page.h>
#include <ghoti.io/pdf/structure.h>
#include <ghoti.io/shape-cpu/shape-cpu.h>
#include <ghoti.io/shape-geometry/arc.h>
#include <ghoti.io/shape-geometry/map.h>
#include <ghoti.io/shape-geometry/path.h>
#include <ghoti.io/shape-scene/list.h>
#include <ghoti.io/shape-scene/paint.h>
#include <ghoti.io/shape-scene/report.h>
#include <ghoti.io/shape-scene/resource.h>
#include <ghoti.io/shape-scene/sink.h>
#include <ghoti.io/shape-scene/stroke.h>

#include <ghoti.io/font/scene.h>
#include <ghoti.io/pdf-scene/text.h>

#include "test_fonts.h"
#include <ghoti.io/pdf/metadata.h>
#include <ghoti.io/pdf/check.h>

#include <gtest/gtest.h>
#include <cmath>
#include <set>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <array>
#include <string>
#include <vector>

namespace {

using std::string;

constexpr int WIDTH = 100;
constexpr int HEIGHT = 80;
constexpr int SCALE = 2;

GSHGEOM_Point P(double x, double y) {
  return GSHGEOM_Point{x, y, 0.0};
}

GSHGEOM_Map affine(double a, double b, double c, double d, double e, double f) {
  GSHGEOM_Map m;
  EXPECT_EQ(gshgeom_map_scale(2, 1, 1, 1, &m), GSHGEOM_OK);
  m.m[0][0] = a;
  m.m[1][0] = b;
  m.m[0][1] = c;
  m.m[1][1] = d;
  m.t[0] = e;
  m.t[1] = f;
  m.kind = GSHGEOM_MAP_TRANSLATES | GSHGEOM_MAP_SCALES_NONUNIFORM;
  return m;
}

GSHGEOM_Map move(double x, double y) {
  GSHGEOM_Map m;
  EXPECT_EQ(gshgeom_map_translate(2, x, y, 0, &m), GSHGEOM_OK);
  return m;
}

GSHGEOM_Map identity() {
  GSHGEOM_Map m;
  gshgeom_map_identity(2, &m);
  return m;
}

GSHSCENE_Paint rgba(double r, double g, double b, double a = 1.0) {
  GSHSCENE_Paint paint;
  memset(&paint, 0, sizeof paint);
  paint.kind = GSHSCENE_PAINT_SOLID;
  paint.rgba[0] = r;
  paint.rgba[1] = g;
  paint.rgba[2] = b;
  paint.rgba[3] = a;
  return paint;
}

/** A list under construction, with its store. */
struct Scene {
  GSHSCENE_Store * store = nullptr;
  GSHSCENE_List * list = nullptr;
  std::vector<const GSHSCENE_Resource *> held;

  Scene() {
    EXPECT_EQ(gshscene_store_create(nullptr, nullptr, &store), GSHSCENE_OK);
    EXPECT_EQ(
        gshscene_list_create(nullptr, nullptr, store, &list), GSHSCENE_OK);
  }
  ~Scene() {
    gshscene_list_destroy(list);
    for (const GSHSCENE_Resource * r : held) {
      gshscene_resource_release(r);
    }
    gshscene_store_destroy(store);
  }

  const GSHSCENE_Resource * path(
      const std::function<void(GSHGEOM_Path *)> & build) {
    GSHGEOM_Path * p = nullptr;
    EXPECT_EQ(gshgeom_path_create(nullptr, nullptr, 2, &p), GSHGEOM_OK);
    build(p);
    const GSHSCENE_Resource * r = nullptr;
    EXPECT_EQ(gshscene_store_intern_path(store, p, &r), GSHSCENE_OK);
    gshgeom_path_destroy(p);
    held.push_back(r);
    return r;
  }
  const GSHSCENE_Resource * box(double x, double y, double w, double h) {
    return path([&](GSHGEOM_Path * p) {
      gshgeom_path_move_to(p, P(x, y));
      gshgeom_path_line_to(p, P(x + w, y));
      gshgeom_path_line_to(p, P(x + w, y + h));
      gshgeom_path_line_to(p, P(x, y + h));
      gshgeom_path_close(p);
    });
  }
  const GSHSCENE_Resource * style(
      const std::function<void(GSHSCENE_Stroke_Style &)> & set) {
    GSHSCENE_Stroke_Style s;
    gshscene_stroke_style_init(&s);
    set(s);
    const GSHSCENE_Resource * r = nullptr;
    EXPECT_EQ(
        gshscene_store_intern_stroke_style(store, &s, &r), GSHSCENE_OK);
    held.push_back(r);
    return r;
  }
  void fill(const GSHSCENE_Resource * r, const GSHSCENE_Paint & paint,
      const GSHGEOM_Map & map = identity(),
      GSHGEOM_Fill_Rule rule = GSHGEOM_FILL_NONZERO) {
    EXPECT_EQ(gshscene_list_fill(list, r, &map, rule, &paint, 0, 0),
        GSHSCENE_OK);
  }
  void stroke(const GSHSCENE_Resource * line, const GSHSCENE_Resource * s,
      const GSHSCENE_Paint & paint, const GSHGEOM_Map & map = identity()) {
    EXPECT_EQ(gshscene_list_stroke(list, line, s, &map, &paint, 0, 0),
        GSHSCENE_OK);
  }
  void clip(const GSHSCENE_Resource * r,
      GSHGEOM_Fill_Rule rule = GSHGEOM_FILL_NONZERO) {
    GSHGEOM_Map map = identity();
    EXPECT_EQ(
        gshscene_list_clip_push(list, r, &map, rule, 0, 0), GSHSCENE_OK);
  }
  void unclip() {
    EXPECT_EQ(gshscene_list_clip_pop(list), GSHSCENE_OK);
  }
  void group(double opacity, GSHSCENE_Composite op = GSHSCENE_COMPOSITE_SRC_OVER) {
    GSHSCENE_Group g;
    memset(&g, 0, sizeof g);
    g.opacity = opacity;
    g.composite = op;
    EXPECT_EQ(gshscene_list_group_push(list, &g, 0, 0), GSHSCENE_OK);
  }
  void ungroup() {
    EXPECT_EQ(gshscene_list_group_pop(list), GSHSCENE_OK);
  }
  /** Close `picture`'s list and keep it as a picture of this scene's store. */
  const GSHSCENE_Resource * picture(
      const std::function<void(Scene &)> & build) {
    Scene inner;
    gshscene_list_destroy(inner.list);
    gshscene_store_destroy(inner.store);
    inner.store = store;
    EXPECT_EQ(gshscene_list_create(nullptr, nullptr, store, &inner.list),
        GSHSCENE_OK);
    build(inner);
    EXPECT_EQ(gshscene_list_close(inner.list), GSHSCENE_OK);
    const GSHSCENE_Resource * r = nullptr;
    EXPECT_EQ(
        gshscene_store_intern_picture(store, inner.list, &r), GSHSCENE_OK);
    gshscene_list_destroy(inner.list);
    inner.list = nullptr;
    inner.store = nullptr;
    for (const GSHSCENE_Resource * one : inner.held) {
      held.push_back(one);
    }
    inner.held.clear();
    held.push_back(r);
    return r;
  }
  void place(const GSHSCENE_Resource * r, const GSHGEOM_Map & map) {
    EXPECT_EQ(gshscene_list_instance(list, r, &map, 0, 0), GSHSCENE_OK);
  }
};

/** A TrueType of boxes, whose `cmap` says A and B are glyphs 1 and 2. */
struct Font {
  string bytes = fonts::truetype({{3, 1, {{'A', 1}, {'B', 2}}}});
  GFNT_Blob * blob = nullptr;
  GFNT_Face * face = nullptr;
  GFNT_SceneFont * font = nullptr;

  Font() {
    load();
  }
  /* Read `bytes` again. */
  void load() {
    GFNT_Error error;
    drop();
    EXPECT_EQ(gfnt_blob_create_memory(bytes.data(), bytes.size(),
                  GFNT_BLOB_BORROWED, nullptr, nullptr, &blob, &error),
        GFNT_OK);
    EXPECT_EQ(gfnt_face_load(blob, 0, nullptr, nullptr, &face, &error),
        GFNT_OK);
    EXPECT_EQ(gfnt_scene_font_create(face, &font, &error), GFNT_OK);
  }
  ~Font() {
    drop();
  }
  void drop() {
    gfnt_scene_font_destroy(font);
    gfnt_face_free(face);
    gfnt_blob_destroy(blob);
    font = nullptr;
    face = nullptr;
    blob = nullptr;
  }

  /* Glyphs in a row from (x, 40), 20 units high, saying `text` (NULL: not
   * said) with a cluster each. */
  void show(Scene & s, std::vector<uint32_t> ids, double x, const char * text,
      std::vector<uint32_t> clusters = {}, double alpha = 1.0,
      bool even_odd = false) {
    const GSHSCENE_Resource * bound = nullptr;
    GFNT_Error error;
    EXPECT_EQ(
        gfnt_scene_intern_face(font, s.store, nullptr, &bound, &error),
        GFNT_OK);
    s.held.push_back(bound);
    std::vector<GSHSCENE_Glyph> glyphs;
    for (size_t i = 0; i < ids.size(); i++) {
      glyphs.push_back({ids[i], x + 12.0 * i, 40.0, nullptr});
    }
    GSHSCENE_Glyph_Run run = {};
    run.source = GSHSCENE_GLYPHS_FROM_FONT;
    run.face = bound;
    run.size = 20;
    run.glyph_count = glyphs.size();
    run.glyphs = glyphs.data();
    const GSHSCENE_Resource * interned = nullptr;
    ASSERT_EQ(gshscene_store_intern_glyph_run(s.store, &run, &interned),
        GSHSCENE_OK);
    s.held.push_back(interned);
    const GSHSCENE_Paint paint = rgba(0, 0, 0, alpha);
    if (even_odd) {
      ASSERT_EQ(gshscene_list_fill(s.list, interned, nullptr,
                    GSHGEOM_FILL_EVEN_ODD, &paint, 0, 0.0),
          GSHSCENE_OK);
    } else {
      s.fill(interned, paint);
    }
    const size_t index = gshscene_list_count(s.list) - 1;
    if (text) {
      const GSHSCENE_Run_Text said = {
          text, strlen(text), clusters.data(), clusters.size()};
      const GSHSCENE_Resource * kept = nullptr;
      ASSERT_EQ(gshscene_store_intern_run_text(s.store, &said, &kept),
          GSHSCENE_OK);
      s.held.push_back(kept);
      ASSERT_EQ(gshscene_list_set_text(s.list, index, kept), GSHSCENE_OK);
    }
  }
};

/** The characters read from the first page of a written file. */
std::u32string said(const string & pdf) {
  GPDF_Source * source = nullptr;
  GPDF_Doc * doc = nullptr;
  GPDFSCENE_Text * text = nullptr;
  std::u32string out;
  EXPECT_EQ(
      gpdf_source_create_memory(nullptr, pdf.data(), pdf.size(), &source),
      GPDF_OK);
  EXPECT_EQ(gpdf_doc_load(nullptr, source, nullptr, &doc), GPDF_OK);
  EXPECT_EQ(
      gpdfscene_extract_text(doc, 0, nullptr, &text), GPDFSCENE_OK);
  if (text) {
    size_t count = 0;
    const uint32_t * c = gpdfscene_text_characters(text, &count);
    out.assign(c, c + count);
  }
  gpdfscene_text_free(text);
  gpdf_doc_free(doc);
  gpdf_source_destroy(source);
  return out;
}

/** RGB rows of a list drawn by shape-cpu over white. */
std::vector<uint8_t> draw(const GSHSCENE_List * list) {
  GIMG_Pixel_Format format = GIMG_PIXEL_RGBA8;
  GIMG_Raster * raster = nullptr;
  EXPECT_EQ(gimg_raster_create(WIDTH * SCALE, HEIGHT * SCALE, &format,
                GIMG_RASTER_OWNED, nullptr, 0, &raster),
      GIMG_OK);
  GSHSCENE_Sink * sink = nullptr;
  GSHSCENE_Report * report = nullptr;
  EXPECT_EQ(gshcpu_sink_create(nullptr, nullptr, nullptr, &sink), GSHCPU_OK);
  EXPECT_EQ(gshscene_report_create(nullptr, nullptr, &report), GSHSCENE_OK);
  GSHSCENE_Target target = {};
  target.kind = GSHSCENE_TARGET_RASTER;
  target.surface = raster;
  target.map = affine(SCALE, 0, 0, SCALE, 0, 0);
  GSHSCENE_Render_Request request = {};
  request.list = list;
  request.target = &target;
  request.report = report;
  EXPECT_EQ(gshscene_sink_render(sink, &request), GSHSCENE_OK);
  std::vector<uint8_t> out;
  const uint8_t * pixels =
      static_cast<const uint8_t *>(gimg_raster_pixels_const(raster));
  for (int y = 0; y < HEIGHT * SCALE; y++) {
    const uint8_t * p = pixels + gimg_raster_stride_bytes(raster) * y;
    for (int x = 0; x < WIDTH * SCALE; x++, p += 4) {
      for (int i = 0; i < 3; i++) {
        out.push_back(static_cast<uint8_t>(
            (p[i] * p[3] + 255 * (255 - p[3]) + 127) / 255));
      }
    }
  }
  gshscene_report_destroy(report);
  gshscene_sink_destroy(sink);
  gimg_raster_destroy(raster);
  return out;
}

GPDF_Result collect(void * context, const void * bytes, size_t length) {
  static_cast<string *>(context)->append(
      static_cast<const char *>(bytes), length);
  return GPDF_OK;
}

/** The list as a one-page file, with what was refused counted. */
string write(const GSHSCENE_List * list, size_t * refused = nullptr,
    bool uncompressed = true) {
  GPDFSCENE_Write_Options options = {};
  options.uncompressed = uncompressed;
  GPDFSCENE_Writer * writer = nullptr;
  EXPECT_EQ(
      gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
  GSHSCENE_Report * report = nullptr;
  EXPECT_EQ(gshscene_report_create(nullptr, nullptr, &report), GSHSCENE_OK);
  EXPECT_EQ(gpdfscene_writer_add_page(
                writer, list, WIDTH, HEIGHT, 0, report),
      GPDFSCENE_OK);
  GSHSCENE_Report_Summary summary = {};
  EXPECT_EQ(gshscene_report_summary(report, &summary), GSHSCENE_OK);
  if (refused) {
    *refused = summary.by_class[GSHSCENE_ENTRY_REFUSED];
  } else {
    EXPECT_EQ(summary.by_class[GSHSCENE_ENTRY_REFUSED], 0u);
  }
  string out;
  EXPECT_EQ(
      gpdfscene_writer_save(writer, nullptr, collect, &out), GPDFSCENE_OK);
  gshscene_report_destroy(report);
  gpdfscene_writer_destroy(writer);
  return out;
}

/** The written file, read by this library and drawn. */
std::vector<uint8_t> read_back(const string & bytes) {
  GPDF_Source * source = nullptr;
  GPDF_Doc * doc = nullptr;
  GSHSCENE_Store * store = nullptr;
  GSHSCENE_List * list = nullptr;
  GPDFSCENE_Page_Report report = {};
  GPDF_LoadOptions options = {};
  options.strict = true;
  EXPECT_EQ(gpdf_source_create_memory(
                nullptr, bytes.data(), bytes.size(), &source),
      GPDF_OK);
  EXPECT_EQ(gpdf_doc_load(nullptr, source, &options, &doc), GPDF_OK);
  EXPECT_EQ(gshscene_store_create(nullptr, nullptr, &store), GSHSCENE_OK);
  EXPECT_EQ(
      gshscene_list_create(nullptr, nullptr, store, &list), GSHSCENE_OK);
  EXPECT_EQ(gpdfscene_render_page(doc, 0, store, list, nullptr, &report),
      GPDFSCENE_OK);
  EXPECT_TRUE(gpdfscene_report_complete(&report));
  EXPECT_EQ(gshscene_list_close(list), GSHSCENE_OK);
  std::vector<uint8_t> out = draw(list);
  gshscene_list_destroy(list);
  gshscene_store_destroy(store);
  gpdf_doc_free(doc);
  gpdf_source_destroy(source);
  return out;
}

/** The pixels of `a` with nothing close within one pixel in `b`. */
int unmatched(const std::vector<uint8_t> & a, const std::vector<uint8_t> & b) {
  const int w = WIDTH * SCALE, h = HEIGHT * SCALE;
  int count = 0;
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      bool found = false;
      for (int dy = -1; dy <= 1 && !found; dy++) {
        for (int dx = -1; dx <= 1 && !found; dx++) {
          if (x + dx < 0 || x + dx >= w || y + dy < 0 || y + dy >= h) {
            continue;
          }
          const uint8_t * p = &a[3 * (y * w + x)];
          const uint8_t * q = &b[3 * ((y + dy) * w + x + dx)];
          found = abs(p[0] - q[0]) <= 40 && abs(p[1] - q[1]) <= 40 &&
              abs(p[2] - q[2]) <= 40;
        }
      }
      count += !found;
    }
  }
  return count;
}

void dump(const string & name, const string & pdf,
    const std::vector<uint8_t> & pixels) {
  const char * dir = getenv("GPDFSCENE_WRITE_DUMP");
  if (!dir) {
    return;
  }
  FILE * f = fopen((string(dir) + "/" + name + ".pdf").c_str(), "wb");
  ASSERT_NE(f, nullptr);
  fwrite(pdf.data(), 1, pdf.size(), f);
  fclose(f);
  f = fopen((string(dir) + "/" + name + ".ppm").c_str(), "wb");
  ASSERT_NE(f, nullptr);
  fprintf(f, "P6\n%d %d\n255\n", WIDTH * SCALE, HEIGHT * SCALE);
  fwrite(pixels.data(), 1, pixels.size(), f);
  fclose(f);
}

/** Write a scene; dump it; if `readable`, draw it back and compare. */
string check(const string & name, Scene & scene, bool readable) {
  EXPECT_EQ(gshscene_list_close(scene.list), GSHSCENE_OK);
  const string pdf = write(scene.list);
  const std::vector<uint8_t> ours = draw(scene.list);
  dump(name, pdf, ours);
  if (readable) {
    EXPECT_LE(unmatched(ours, read_back(pdf)), 0) << name;
  }
  return pdf;
}

bool has(const string & pdf, const string & text) {
  return pdf.find(text) != string::npos;
}

size_t times(const string & pdf, const string & text) {
  size_t n = 0;
  for (size_t at = pdf.find(text); at != string::npos;
      at = pdf.find(text, at + 1)) {
    n++;
  }
  return n;
}

const GSHSCENE_Resource * star(Scene & s) {
  return s.path([](GSHGEOM_Path * p) {
    gshgeom_path_move_to(p, P(30, 5));
    gshgeom_path_line_to(p, P(45, 60));
    gshgeom_path_line_to(p, P(5, 25));
    gshgeom_path_line_to(p, P(55, 25));
    gshgeom_path_line_to(p, P(15, 60));
    gshgeom_path_close(p);
  });
}

/** A circle of conics, a cubic and a quadratic. */
const GSHSCENE_Resource * curves(Scene & s) {
  return s.path([](GSHGEOM_Path * p) {
    const double w[3] = {1, 0.70710678118654757, 1};
    gshgeom_path_move_to(p, P(95, 25));
    gshgeom_path_rational_quadratic_to(p, P(95, 45), P(75, 45), w);
    gshgeom_path_rational_quadratic_to(p, P(55, 45), P(55, 25), w);
    gshgeom_path_rational_quadratic_to(p, P(55, 5), P(75, 5), w);
    gshgeom_path_rational_quadratic_to(p, P(95, 5), P(95, 25), w);
    gshgeom_path_close(p);
    gshgeom_path_move_to(p, P(10, 70));
    gshgeom_path_cubic_to(p, P(30, 40), P(50, 100), P(70, 70));
    gshgeom_path_quadratic_to(p, P(85, 50), P(95, 75));
  });
}

} // namespace

TEST(Write, FillsKeepTheirRulesAndCurves) {
  Scene s;
  s.fill(star(s), rgba(1, 0, 0), identity(), GSHGEOM_FILL_EVEN_ODD);
  s.fill(star(s), rgba(0, 0, 1), affine(0.5, 0.2, -0.2, 0.5, 60, 30));
  s.fill(curves(s), rgba(0, 0.5, 0));
  check("fills", s, true);
}

TEST(Write, StrokesHaveTheirCapsJoinsAndDashes) {
  Scene s;
  const GSHSCENE_Resource * zigzag = s.path([](GSHGEOM_Path * p) {
    gshgeom_path_move_to(p, P(10, 30));
    gshgeom_path_line_to(p, P(30, 10));
    gshgeom_path_line_to(p, P(40, 30));
    gshgeom_path_line_to(p, P(60, 12));
  });
  const double dashes[2] = {7, 6};
  s.stroke(zigzag, s.style([](GSHSCENE_Stroke_Style & st) {
    st.width = 5;
    st.cap = GSHSCENE_STROKE_CAP_BUTT;
    st.join = GSHSCENE_STROKE_JOIN_MITER;
  }), rgba(0, 0, 0));
  s.stroke(zigzag, s.style([](GSHSCENE_Stroke_Style & st) {
    st.width = 6;
    st.cap = GSHSCENE_STROKE_CAP_ROUND;
    st.join = GSHSCENE_STROKE_JOIN_ROUND;
  }), rgba(1, 0, 0), move(30, 0));
  s.stroke(zigzag, s.style([&](GSHSCENE_Stroke_Style & st) {
    st.width = 3;
    st.cap = GSHSCENE_STROKE_CAP_SQUARE;
    st.join = GSHSCENE_STROKE_JOIN_BEVEL;
    st.dashes = dashes;
    st.dash_count = 2;
    st.dash_offset = -4;
  }), rgba(0, 0, 1), move(0, 25));
  /* A local width under a map that stretches one way: the pen is an
   * ellipse. */
  s.stroke(s.box(0, 0, 10, 10), s.style([](GSHSCENE_Stroke_Style & st) {
    st.width = 2;
  }), rgba(0, 0.5, 0), affine(3, 0, 0, 1.2, 55, 55));
  const string pdf = check("strokes", s, true);
  EXPECT_TRUE(has(pdf, "[7 6 ] 9 d"));
}

TEST(Write, WhatPdfCannotStateIsWrittenAsAnOutline) {
  Scene s;
  const GSHSCENE_Resource * corner = s.path([](GSHGEOM_Path * p) {
    gshgeom_path_move_to(p, P(10, 35));
    gshgeom_path_line_to(p, P(20, 10));
    gshgeom_path_line_to(p, P(30, 35));
  });
  s.stroke(corner, s.style([](GSHSCENE_Stroke_Style & st) {
    st.width = 6;
    st.join = GSHSCENE_STROKE_JOIN_MITER_CLIP;
    st.miter_limit = 1.5;
  }), rgba(0, 0, 0));
  s.stroke(s.box(45, 10, 20, 20), s.style([](GSHSCENE_Stroke_Style & st) {
    st.width = 4;
    st.alignment = GSHSCENE_STROKE_ALIGN_INSIDE;
  }), rgba(1, 0, 0, 0.5));
  /* A square cap on a subpath of no length. */
  const GSHSCENE_Resource * dot = s.path([](GSHGEOM_Path * p) {
    gshgeom_path_move_to(p, P(80, 20));
    gshgeom_path_line_to(p, P(80, 20));
  });
  s.stroke(dot, s.style([](GSHSCENE_Stroke_Style & st) {
    st.width = 10;
    st.cap = GSHSCENE_STROKE_CAP_SQUARE;
  }), rgba(0, 0, 1));
  s.stroke(dot, s.style([](GSHSCENE_Stroke_Style & st) {
    st.width = 10;
    st.cap = GSHSCENE_STROKE_CAP_ROUND;
  }), rgba(0, 0.5, 0), move(0, 30));
  const string pdf = check("outlines", s, false);
  EXPECT_TRUE(has(pdf, "W n"));
}

TEST(Write, ClipsNestAndEnd) {
  Scene s;
  s.clip(s.box(10, 10, 60, 50));
  s.clip(star(s), GSHGEOM_FILL_EVEN_ODD);
  s.fill(s.box(0, 0, 100, 80), rgba(1, 0, 0));
  s.unclip();
  s.fill(s.box(50, 40, 40, 30), rgba(0, 0, 1));
  s.unclip();
  s.fill(s.box(80, 5, 10, 10), rgba(0, 0, 0));
  check("clips", s, true);
}

TEST(Write, ColorsAreBroughtToSrgb) {
  Scene s;
  GSHSCENE_Paint linear = rgba(0.2, 0.2, 0.2);
  linear.space.primaries = GCOL_PRIMARIES_SRGB;
  linear.space.transfer = GCOL_TRANSFER_LINEAR;
  s.fill(s.box(5, 5, 30, 30), linear);
  GSHSCENE_Paint p3 = rgba(0.8, 0.3, 0.2);
  p3.space.primaries = GCOL_PRIMARIES_DISPLAY_P3;
  p3.space.transfer = GCOL_TRANSFER_SRGB;
  s.fill(s.box(40, 5, 30, 30), p3);
  check("colors", s, true);
}

TEST(Write, TranslucentPaintAndGroups) {
  Scene s;
  s.fill(s.box(0, 0, 100, 40), rgba(0.9, 0.8, 0.2));
  s.fill(s.box(10, 10, 30, 40), rgba(1, 0, 0, 0.25));
  s.group(0.5);
  s.fill(s.box(30, 20, 30, 30), rgba(0, 0, 1));
  s.fill(s.box(45, 30, 30, 30), rgba(0, 0.6, 0));
  s.ungroup();
  s.group(1.0, GSHSCENE_COMPOSITE_MULTIPLY);
  s.fill(s.box(60, 10, 30, 40), rgba(0.2, 0.7, 0.9));
  s.ungroup();
  s.clip(s.box(0, 50, 50, 30));
  s.group(0.75, GSHSCENE_COMPOSITE_DIFFERENCE);
  s.fill(s.box(5, 35, 60, 40), rgba(0.5, 0.5, 0.5));
  s.ungroup();
  s.unclip();
  const string pdf = check("groups", s, false);
  EXPECT_TRUE(has(pdf, "/Multiply"));
  EXPECT_TRUE(has(pdf, "/Difference"));
  EXPECT_TRUE(has(pdf, "/Transparency"));
  /* The translucent fill's alpha, and two groups' opacities. */
  EXPECT_TRUE(has(pdf, "/ca 0.25"));
  EXPECT_TRUE(has(pdf, "/ca 0.5"));
  EXPECT_TRUE(has(pdf, "/ca 0.75"));
}

TEST(Write, APicturePlacedAgainIsWrittenOnce) {
  Scene s;
  const GSHSCENE_Resource * tree = s.picture([](Scene & inner) {
    const GSHSCENE_Resource * leaf = inner.picture([](Scene & deeper) {
      deeper.fill(deeper.box(0, 0, 6, 6), rgba(0, 0.5, 0));
    });
    inner.fill(inner.box(2, 6, 2, 8), rgba(0.4, 0.2, 0));
    inner.place(leaf, identity());
    inner.place(leaf, move(5, 2));
    inner.group(0.5);
    inner.fill(inner.box(0, 10, 12, 4), rgba(0, 0, 1));
    inner.ungroup();
  });
  s.place(tree, move(5, 5));
  s.place(tree, affine(2, 0.5, -0.5, 2, 40, 10));
  s.place(tree, affine(1.5, 0, 0, 1.5, 10, 50));
  s.place(tree, affine(-2, 0, 0, 2, 95, 45));
  const string pdf = check("pictures", s, false);
  /* The leaf, its group inside the tree, the tree: forms, however often
   * placed.  A larger placement may need finer curves and another. */
  EXPECT_LE(times(pdf, "/Subtype /Form"), 6u);
  EXPECT_GE(times(pdf, "/Subtype /Form"), 3u);
}

/* Two placements of a picture whose stroke has a width in device units. */
void framed(Scene & s, double width) {
  const GSHSCENE_Resource * picture = s.picture([&](Scene & inner) {
    inner.stroke(inner.box(0, 0, 10, 10),
        inner.style([&](GSHSCENE_Stroke_Style & st) {
          st.width = width;
          st.width_space = GSHSCENE_STROKE_WIDTH_DEVICE;
        }),
        rgba(0, 0, 0));
  });
  s.place(picture, move(5, 5));
  s.place(picture, affine(3, 0, 0, 3, 30, 20));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
}

TEST(Write, APictureWithADeviceWidthIsWrittenInPlace) {
  Scene written;
  framed(written, 4);
  const string pdf = write(written.list);
  EXPECT_EQ(times(pdf, "/Subtype /Form"), 0u);
  /* A CSS pixel is 0.75 points, on the small square and the large alike. */
  EXPECT_EQ(times(pdf, "3 w\n"), 2u);
  /* At two pixels to a point, 3 points are 6 of the raster's pixels. */
  Scene drawn;
  framed(drawn, 6);
  dump("framed", pdf, draw(drawn.list));
}

/* A gradient paint over `stops`, each an offset, then a color. */
GSHSCENE_Paint graded(Scene & s, GSHSCENE_Gradient gradient,
    const std::vector<std::array<double, 4>> & stops, double alpha = 1.0,
    double stop_alpha = 1.0) {
  std::vector<GSHSCENE_Gradient_Stop> made(stops.size());
  for (size_t i = 0; i < stops.size(); i++) {
    made[i] = {};
    made[i].offset = stops[i][0];
    made[i].color = rgba(stops[i][1], stops[i][2], stops[i][3], stop_alpha);
    /* A gradient that states its space takes no stop in the target's. */
    if (gradient.space.primaries) {
      made[i].color.space.primaries = GCOL_PRIMARIES_SRGB;
      made[i].color.space.transfer = GCOL_TRANSFER_SRGB;
    }
  }
  gradient.stops = made.data();
  gradient.stop_count = made.size();
  const GSHSCENE_Resource * r = nullptr;
  EXPECT_EQ(
      gshscene_store_intern_gradient(s.store, &gradient, &r), GSHSCENE_OK);
  s.held.push_back(r);
  GSHSCENE_Paint paint = {};
  paint.kind = GSHSCENE_PAINT_GRADIENT;
  paint.resource = r;
  paint.rgba[3] = alpha;
  return paint;
}

GSHSCENE_Gradient axis(double x0, double y0, double x1, double y1,
    uint32_t start = GSHSCENE_EXTEND_PAD, uint32_t end = GSHSCENE_EXTEND_PAD) {
  GSHSCENE_Gradient g = {};
  g.kind = GSHSCENE_GRADIENT_LINEAR;
  g.p0[0] = x0;
  g.p0[1] = y0;
  g.p1[0] = x1;
  g.p1[1] = y1;
  g.map = identity();
  g.extend_start = start;
  g.extend_end = end;
  return g;
}

GSHSCENE_Gradient circles(double x0, double y0, double r0, double x1,
    double y1, double r1, const GSHGEOM_Map & map = identity()) {
  GSHSCENE_Gradient g = {};
  g.kind = GSHSCENE_GRADIENT_RADIAL;
  g.c0[0] = x0;
  g.c0[1] = y0;
  g.r0 = r0;
  g.c1[0] = x1;
  g.c1[1] = y1;
  g.r1 = r1;
  g.map = map;
  g.extend_start = g.extend_end = GSHSCENE_EXTEND_PAD;
  return g;
}

TEST(Write, GradientsAreShadings) {
  Scene s;
  const std::vector<std::array<double, 4>> two = {
      {0, 1, 0, 0}, {1, 0, 0, 1}};
  /* Padded, and with ends left unpainted. */
  s.fill(s.box(2, 2, 20, 14), graded(s, axis(6, 0, 18, 0), two));
  s.fill(s.box(24, 2, 20, 14),
      graded(s, axis(28, 0, 40, 0, GSHSCENE_EXTEND_NONE, GSHSCENE_EXTEND_NONE),
          two));
  /* Stops inside the line, two of them a step. */
  s.fill(s.box(2, 18, 42, 8),
      graded(s, axis(2, 0, 44, 0),
          {{0.2, 0, 0.6, 0}, {0.5, 1, 1, 0}, {0.5, 0, 0, 1},
              {0.8, 1, 0, 1}}));
  /* Circles, one of them through a map, translucent as a whole. */
  s.fill(s.box(2, 28, 20, 20),
      graded(s, circles(12, 38, 1, 12, 38, 9), two));
  s.fill(s.box(24, 28, 20, 20),
      graded(s, circles(0, 0, 1, 2, 0, 9, move(34, 38)), two, 0.5));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  size_t refused = 9;
  const string pdf = write(s.list, &refused);
  EXPECT_EQ(refused, 0u);
  EXPECT_TRUE(has(pdf, "/ShadingType 2"));
  EXPECT_TRUE(has(pdf, "/ShadingType 3"));
  EXPECT_TRUE(has(pdf, "sh\n"));
  /* The stops begin a fifth of the way along the third line. */
  EXPECT_TRUE(has(pdf, "10.4 0.0 35.6 0.0"));
  dump("gradients", pdf, draw(s.list));
}

/* ---- The caller's fallback --------------------------------------------- */

/** What the fallback was asked, and what it answers. */
struct Asked {
  int calls = 0;
  bool decline = false;
  bool blank = false;
  std::vector<GPDFSCENE_Fallback_Request> requests;
};

bool by_cpu(void * context, const GPDFSCENE_Fallback_Request * request,
    uint8_t * out) {
  Asked * asked = static_cast<Asked *>(context);
  asked->calls++;
  asked->requests.push_back(*request);
  if (asked->decline) {
    /* What was drawn before declining is not used. */
    memset(out, 255, 4 * size_t{request->width} * request->height);
    return false;
  }
  if (asked->blank) {
    return true;
  }
  GIMG_Pixel_Format format = GIMG_PIXEL_RGBA8;
  GIMG_Raster * raster = nullptr;
  EXPECT_EQ(gimg_raster_create(request->width, request->height, &format,
                GIMG_RASTER_OWNED, nullptr, 0, &raster),
      GIMG_OK);
  GSHSCENE_Sink * sink = nullptr;
  EXPECT_EQ(gshcpu_sink_create(nullptr, nullptr, nullptr, &sink), GSHCPU_OK);
  GSHSCENE_Target target = {};
  target.kind = GSHSCENE_TARGET_RASTER;
  target.surface = raster;
  target.map = request->map;
  GSHSCENE_Render_Request render = {};
  render.list = request->list;
  render.target = &target;
  GSHSCENE_Report * report = nullptr;
  EXPECT_EQ(gshscene_report_create(nullptr, nullptr, &report), GSHSCENE_OK);
  render.report = report;
  EXPECT_EQ(gshscene_sink_render(sink, &render), GSHSCENE_OK);
  gshscene_report_destroy(report);
  const uint8_t * pixels =
      static_cast<const uint8_t *>(gimg_raster_pixels_const(raster));
  for (uint32_t y = 0; y < request->height; y++) {
    memcpy(out + 4 * size_t{request->width} * y,
        pixels + gimg_raster_stride_bytes(raster) * y,
        4 * size_t{request->width});
  }
  gshscene_sink_destroy(sink);
  gimg_raster_destroy(raster);
  return true;
}

/** The list written with a fallback, and what the report counted. */
string write_with(const GSHSCENE_List * list, Asked * asked,
    GSHSCENE_Report_Summary * summary, double resolution = 144) {
  GPDFSCENE_Write_Options options = {};
  options.uncompressed = true;
  options.fallback = by_cpu;
  options.fallback_context = asked;
  options.fallback_resolution = resolution;
  GPDFSCENE_Writer * writer = nullptr;
  EXPECT_EQ(
      gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
  GSHSCENE_Report * report = nullptr;
  EXPECT_EQ(gshscene_report_create(nullptr, nullptr, &report), GSHSCENE_OK);
  EXPECT_EQ(gpdfscene_writer_add_page(
                writer, list, WIDTH, HEIGHT, 0, report),
      GPDFSCENE_OK);
  EXPECT_EQ(gshscene_report_summary(report, summary), GSHSCENE_OK);
  string out;
  EXPECT_EQ(
      gpdfscene_writer_save(writer, nullptr, collect, &out), GPDFSCENE_OK);
  gshscene_report_destroy(report);
  gpdfscene_writer_destroy(writer);
  return out;
}

GSHSCENE_Paint hatched(Scene & s, double r, double g, double b) {
  GSHSCENE_Hatch_Family family = {};
  GSHSCENE_Hatch hatch;
  gshscene_hatch_init(&hatch);
  hatch.style =
      s.style([](GSHSCENE_Stroke_Style & st) { st.width = 2; });
  hatch.ink = rgba(r, g, b);
  family.angle = 45;
  family.offset_across = 6;
  hatch.family_count = 1;
  hatch.families = &family;
  const GSHSCENE_Resource * resource = nullptr;
  EXPECT_EQ(gshscene_store_intern_hatch(s.store, &hatch, &resource),
      GSHSCENE_OK);
  s.held.push_back(resource);
  GSHSCENE_Paint paint = {};
  paint.kind = GSHSCENE_PAINT_HATCH;
  paint.rgba[3] = 1;
  paint.resource = resource;
  return paint;
}

/** A group of `opacity` whose filter swaps red and blue. */
void swapped(Scene & s, double opacity,
    GSHSCENE_Composite op = GSHSCENE_COMPOSITE_SRC_OVER) {
  static const double values[20] = {0, 0, 1, 0, 0, 0, 1, 0, 0, 0,
      1, 0, 0, 0, 0, 0, 0, 0, 1, 0};
  GSHSCENE_Filter_Input input = {};
  GSHSCENE_Filter_Primitive primitive = {};
  primitive.kind = GSHSCENE_FILTER_COLOR_MATRIX;
  primitive.color_space = GSHSCENE_FILTER_SPACE_SRGB;
  primitive.input_count = 1;
  primitive.inputs = &input;
  primitive.mode = GSHSCENE_FILTER_MATRIX_MATRIX;
  primitive.value_count = 20;
  primitive.values = values;
  GSHSCENE_Filter filter = {};
  filter.color_space = GSHSCENE_FILTER_SPACE_SRGB;
  filter.region_mode = GSHSCENE_FILTER_REGION_AUTO;
  filter.primitive_count = 1;
  filter.primitives = &primitive;
  const GSHSCENE_Resource * resource = nullptr;
  ASSERT_EQ(gshscene_store_intern_filter(s.store, &filter, &resource),
      GSHSCENE_OK);
  s.held.push_back(resource);
  GSHSCENE_Group g = {};
  g.opacity = opacity;
  g.composite = op;
  g.filter = resource;
  ASSERT_EQ(gshscene_list_group_push(s.list, &g, 0, 0), GSHSCENE_OK);
}

TEST(Write, AHatchGoesToTheFallbackInItsPlace) {
  Scene s;
  s.fill(s.box(0, 0, 100, 80), rgba(1, 1, 0.8));
  s.clip(s.box(10, 10, 60, 40));
  s.fill(s.box(20, 0, 70, 70), hatched(s, 0, 0, 0.8));
  s.unclip();
  s.fill(s.box(50, 30, 10, 10), rgba(1, 0, 0));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);

  size_t refused = 0;
  write(s.list, &refused);
  EXPECT_EQ(refused, 1u);

  Asked asked;
  GSHSCENE_Report_Summary summary = {};
  const string pdf = write_with(s.list, &asked, &summary);
  EXPECT_EQ(summary.by_class[GSHSCENE_ENTRY_REFUSED], 0u);
  EXPECT_EQ(summary.by_class[GSHSCENE_ENTRY_APPROXIMATED], 1u);
  ASSERT_EQ(asked.calls, 1);
  EXPECT_EQ(asked.requests[0].width, 200u);
  EXPECT_EQ(asked.requests[0].height, 160u);
  EXPECT_EQ(asked.requests[0].reason, GSHSCENE_REASON_HATCH);
  EXPECT_TRUE(has(pdf, "/Subtype /Image"));
  /* Cut to what was drawn: the box, not the page. */
  EXPECT_TRUE(has(pdf, "/Width 144"));
  EXPECT_TRUE(has(pdf, "/Height 142"));
  EXPECT_EQ(unmatched(read_back(pdf), draw(s.list)), 0);
  EXPECT_EQ(unmatched(draw(s.list), read_back(pdf)), 0);
}

TEST(Write, AFilteredGroupGoesToTheFallbackWhole) {
  Scene s;
  s.fill(s.box(0, 0, 100, 80), rgba(0.6, 0.6, 0.6));
  swapped(s, 0.5, GSHSCENE_COMPOSITE_MULTIPLY);
  s.fill(s.box(10, 10, 40, 40), rgba(1, 0, 0));
  s.group(1);
  s.fill(s.box(30, 30, 40, 30), rgba(0, 1, 0));
  s.ungroup();
  s.fill(s.box(40, 20, 40, 20), rgba(1, 0.5, 0, 0.5));
  s.ungroup();
  s.fill(s.box(80, 60, 10, 10), rgba(1, 0, 0));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);

  Asked asked;
  GSHSCENE_Report_Summary summary = {};
  const string pdf = write_with(s.list, &asked, &summary);
  EXPECT_EQ(summary.by_class[GSHSCENE_ENTRY_REFUSED], 0u);
  ASSERT_EQ(asked.calls, 1);
  EXPECT_EQ(asked.requests[0].reason, GSHSCENE_REASON_FILTER);
  EXPECT_TRUE(has(pdf, "/BM /Multiply"));
  /* Red made blue, multiplied with the gray, at half: the opacity once. */
  const std::vector<uint8_t> drawn = read_back(pdf);
  const size_t at = 3 * (size_t{40} * WIDTH * SCALE + 40);
  EXPECT_NEAR(drawn[at], 77, 3);
  EXPECT_NEAR(drawn[at + 2], 153, 3);
  EXPECT_EQ(unmatched(read_back(pdf), draw(s.list)), 0);
  EXPECT_EQ(unmatched(draw(s.list), read_back(pdf)), 0);
}

TEST(Write, WhatTheFallbackDeclinesStaysRefused) {
  Scene s;
  s.fill(s.box(0, 0, 50, 50), hatched(s, 0, 0, 0));
  swapped(s, 1);
  s.fill(s.box(10, 10, 40, 40), rgba(1, 0, 0));
  s.ungroup();
  s.fill(s.box(60, 60, 10, 10), rgba(1, 0, 0));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  Asked asked;
  asked.decline = true;
  GSHSCENE_Report_Summary summary = {};
  const string pdf = write_with(s.list, &asked, &summary);
  EXPECT_EQ(asked.calls, 2);
  EXPECT_EQ(summary.by_class[GSHSCENE_ENTRY_REFUSED], 2u);
  EXPECT_FALSE(has(pdf, "/Subtype /Image"));
  /* What follows a refused group is still drawn. */
  EXPECT_TRUE(has(pdf, "60 60 m"));
}

TEST(Write, AFallbackThatDrawsNothingWritesNoImage) {
  Scene s;
  s.fill(s.box(0, 0, 50, 50), hatched(s, 0, 0, 0));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  Asked asked;
  asked.blank = true;
  GSHSCENE_Report_Summary summary = {};
  const string pdf = write_with(s.list, &asked, &summary);
  EXPECT_EQ(summary.by_class[GSHSCENE_ENTRY_REFUSED], 0u);
  EXPECT_EQ(summary.by_class[GSHSCENE_ENTRY_APPROXIMATED], 1u);
  EXPECT_FALSE(has(pdf, "/Subtype /Image"));
}

TEST(Write, EachPlacementOfAPictureHasItsOwnFallback) {
  Scene s;
  const GSHSCENE_Resource * picture = s.picture([&](Scene & p) {
    p.fill(p.box(0, 0, 20, 20), rgba(0, 0.6, 0));
    p.fill(p.box(5, 5, 20, 20), hatched(p, 0.8, 0, 0));
  });
  for (const GSHGEOM_Map & at : {move(5, 5), move(50, 40)}) {
    ASSERT_EQ(gshscene_list_instance(s.list, picture, &at, 0, 0),
        GSHSCENE_OK);
  }
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  Asked asked;
  GSHSCENE_Report_Summary summary = {};
  const string pdf = write_with(s.list, &asked, &summary);
  EXPECT_EQ(asked.calls, 2);
  EXPECT_EQ(summary.by_class[GSHSCENE_ENTRY_REFUSED], 0u);
  EXPECT_EQ(unmatched(read_back(pdf), draw(s.list)), 0);
  EXPECT_EQ(unmatched(draw(s.list), read_back(pdf)), 0);
}

TEST(Write, AFallbackInATurnedPictureIsPlacedOnThePage) {
  Scene s;
  const GSHSCENE_Resource * picture = s.picture([&](Scene & p) {
    p.fill(p.box(0, 0, 30, 12), hatched(p, 0, 0, 0.8));
    p.fill(p.box(0, 0, 4, 4), rgba(0, 0.6, 0));
  });
  /* It enlarges, so the picture's form, whose box is vast, is also this
   * library's reader's to cut down. */
  const double turn[4] = {1.5, -0.5, 1, 1.25}, away[2] = {40, 10};
  GSHGEOM_Map at;
  ASSERT_EQ(gshgeom_map_from_matrix(2, turn, away, &at), GSHGEOM_OK);
  ASSERT_EQ(
      gshscene_list_instance(s.list, picture, &at, 0, 0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  Asked asked;
  GSHSCENE_Report_Summary summary = {};
  const string pdf = write_with(s.list, &asked, &summary);
  EXPECT_EQ(asked.calls, 1);
  EXPECT_EQ(summary.by_class[GSHSCENE_ENTRY_REFUSED], 0u);
  EXPECT_EQ(unmatched(read_back(pdf), draw(s.list)), 0);
  EXPECT_EQ(unmatched(draw(s.list), read_back(pdf)), 0);
}

TEST(Write, AFilterOfTheBackdropIsNotTheFallbacks) {
  Scene s;
  s.fill(s.box(0, 0, 50, 50), rgba(1, 0, 0));
  GSHSCENE_Filter_Input input = {};
  GSHSCENE_Filter_Primitive blur = {};
  blur.kind = GSHSCENE_FILTER_GAUSSIAN_BLUR;
  blur.input_count = 1;
  blur.inputs = &input;
  blur.sx = blur.sy = 2;
  GSHSCENE_Filter filter = {};
  filter.color_space = GSHSCENE_FILTER_SPACE_SRGB;
  filter.region_mode = GSHSCENE_FILTER_REGION_AUTO;
  filter.primitive_count = 1;
  filter.primitives = &blur;
  const GSHSCENE_Resource * resource = nullptr;
  ASSERT_EQ(gshscene_store_intern_filter(s.store, &filter, &resource),
      GSHSCENE_OK);
  s.held.push_back(resource);
  GSHSCENE_Group g = {};
  g.opacity = 1;
  g.filter = resource;
  g.filter_mode = GSHSCENE_FILTER_MODE_BACKDROP;
  ASSERT_EQ(gshscene_list_group_push(s.list, &g, 0, 0), GSHSCENE_OK);
  s.fill(s.box(10, 10, 20, 20), rgba(0, 0, 1));
  s.ungroup();
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  Asked asked;
  GSHSCENE_Report_Summary summary = {};
  write_with(s.list, &asked, &summary);
  EXPECT_EQ(asked.calls, 0);
  EXPECT_EQ(summary.by_class[GSHSCENE_ENTRY_REFUSED], 1u);
}

TEST(Write, AFallbacksPixelsFollowTheTargetsUnit) {
  Scene s;
  s.fill(s.box(0, 0, 50, 50), hatched(s, 0, 0, 0));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  Asked asked;
  GPDFSCENE_Write_Options options = {};
  options.fallback = by_cpu;
  options.fallback_context = &asked;
  options.fallback_resolution = 144;
  GSHSCENE_Sink * sink = nullptr;
  ASSERT_EQ(gpdfscene_sink_create(
                nullptr, nullptr, 100, 80, &options, &sink),
      GPDFSCENE_OK);
  string out;
  GSHSCENE_Writer stream = {[](void * ctx, const void * b, size_t n) {
                              static_cast<string *>(ctx)->append(
                                  static_cast<const char *>(b), n);
                              return GSHSCENE_OK;
                            },
      &out};
  GSHSCENE_Report * report = nullptr;
  ASSERT_EQ(gshscene_report_create(nullptr, nullptr, &report), GSHSCENE_OK);
  GSHSCENE_Target target = {};
  target.kind = GSHSCENE_TARGET_STREAM;
  target.surface = &stream;
  target.unit = GSHSCENE_UNIT_PIXEL;
  GSHSCENE_Render_Request request = {};
  request.list = s.list;
  request.target = &target;
  request.report = report;
  EXPECT_EQ(gshscene_sink_render(sink, &request), GSHSCENE_OK);
  ASSERT_EQ(asked.calls, 1);
  /* 100 and 80 CSS pixels are 75 and 60 points. */
  EXPECT_EQ(asked.requests[0].width, 150u);
  EXPECT_EQ(asked.requests[0].height, 120u);
  gshscene_report_destroy(report);
  gshscene_sink_destroy(sink);
}

TEST(Write, AFallbacksResolutionIsBounded) {
  for (double resolution : {0.5, 2401.0, -1.0}) {
    GPDFSCENE_Write_Options options = {};
    options.fallback_resolution = resolution;
    GPDFSCENE_Writer * writer = nullptr;
    EXPECT_EQ(gpdfscene_writer_create(nullptr, &options, &writer),
        GPDFSCENE_ERR_INVALID);
  }
  Scene s;
  s.fill(s.box(0, 0, 50, 50), hatched(s, 0, 0, 0));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  Asked asked;
  GSHSCENE_Report_Summary summary = {};
  write_with(s.list, &asked, &summary, 0);
  ASSERT_EQ(asked.calls, 1);
  /* 100 and 80 points at 150 pixels an inch, rounded up. */
  EXPECT_EQ(asked.requests[0].width, 209u);
  EXPECT_EQ(asked.requests[0].height, 167u);
}

/* ---- Tagged documents -------------------------------------------------- */

void tagged(GSHSCENE_List * list, uint32_t tag) {
  ASSERT_EQ(gshscene_list_set_tag(list, gshscene_list_count(list) - 1, tag),
      GSHSCENE_OK);
}

/** The marked content of page 0 in the tree's order, as "form:mcid". */
string structure_of(const string & bytes) {
  GPDF_Source * source = nullptr;
  GPDF_Doc * doc = nullptr;
  GPDF_LoadOptions options = {};
  options.strict = true;
  EXPECT_EQ(gpdf_source_create_memory(
                nullptr, bytes.data(), bytes.size(), &source),
      GPDF_OK);
  EXPECT_EQ(gpdf_doc_load(nullptr, source, &options, &doc), GPDF_OK);
  const GPDF_MarkedContent * items = nullptr;
  size_t count = 0;
  EXPECT_EQ(gpdf_doc_page_structure(doc, 0, &items, &count), GPDF_OK);
  string out;
  for (size_t i = 0; i < count; i++) {
    out += (items[i].stream.number ? "form:" : "page:") +
        std::to_string(items[i].mcid) + " ";
  }
  gpdf_doc_free(doc);
  gpdf_source_destroy(source);
  return out;
}

const GPDFSCENE_Element ELEMENTS[] = {
    {"Document", GPDFSCENE_NO_PARENT, nullptr, nullptr, nullptr, GPDFSCENE_SCOPE_NONE, 0, 0, nullptr, 0, 0, nullptr, 0},
    {"H1", 0, nullptr, nullptr, nullptr, GPDFSCENE_SCOPE_NONE, 0, 0, nullptr, 0, 0, nullptr, 0},
    {"P", 0, "A\xC3\xA9\xF0\x9D\x94\xB8", "plain", "fr", GPDFSCENE_SCOPE_NONE, 0, 0, nullptr, 0, 0, nullptr, 0},
    {"Figure", 0, nullptr, nullptr, nullptr, GPDFSCENE_SCOPE_NONE, 0, 0, nullptr, 0, 0, nullptr, 0},
    {"Span", 2, nullptr, nullptr, nullptr, GPDFSCENE_SCOPE_NONE, 0, 0, nullptr, 0, 0, nullptr, 0},
};

/** A tagged document of one page; `result` is what adding it returned. */
string write_tagged(const GSHSCENE_List * list,
    GPDFSCENE_Result result = GPDFSCENE_OK) {
  GPDFSCENE_Write_Options options = {};
  options.uncompressed = true;
  GPDFSCENE_Writer * writer = nullptr;
  EXPECT_EQ(
      gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
  EXPECT_EQ(gpdfscene_writer_set_structure(writer, ELEMENTS, 5, "en-US"),
      GPDFSCENE_OK);
  EXPECT_EQ(gpdfscene_writer_add_page(
                writer, list, WIDTH, HEIGHT, 0, nullptr),
      result);
  string out;
  EXPECT_EQ(
      gpdfscene_writer_save(writer, nullptr, collect, &out), GPDFSCENE_OK);
  /* A second save writes the same tree, not another. */
  string again;
  EXPECT_EQ(gpdfscene_writer_save(writer, nullptr, collect, &again),
      GPDFSCENE_OK);
  EXPECT_EQ(again.size(), out.size());
  gpdfscene_writer_destroy(writer);
  return out;
}

size_t occurrences(const string & in, const string & what) {
  size_t n = 0;
  for (size_t at = in.find(what); at != string::npos;
       at = in.find(what, at + 1)) {
    n++;
  }
  return n;
}

TEST(Write, TaggedContentIsReadInTheElementsOrder) {
  Scene s;
  const GSHSCENE_Resource * square = s.box(0, 0, 8, 8);
  const GSHSCENE_Resource * plain = s.picture([&](Scene & p) {
    p.fill(p.box(0, 0, 8, 8), rgba(0, 0.6, 0));
  });
  const GSHSCENE_Resource * titled = s.picture([&](Scene & p) {
    p.fill(p.box(0, 0, 8, 8), rgba(0.6, 0, 0.6));
    tagged(p.list, 2);
    /* Untagged, so its instance's. */
    p.fill(p.box(9, 0, 8, 8), rgba(0.6, 0.6, 0));
  });
  /* A paragraph around a span, then the heading painted after them. */
  s.fill(square, rgba(0, 0, 0), move(10, 30));
  tagged(s.list, 3);
  s.fill(square, rgba(1, 0, 0), move(20, 30));
  tagged(s.list, 5);
  s.fill(square, rgba(0, 0, 0), move(30, 30));
  tagged(s.list, 3);
  s.fill(square, rgba(0, 0, 0), move(40, 30));
  tagged(s.list, 3);
  s.fill(square, rgba(0, 0, 1), move(10, 10));
  tagged(s.list, 2);
  s.fill(square, rgba(0.5, 0.5, 0.5), move(20, 10));
  s.group(0.5);
  s.fill(square, rgba(0, 0, 1), move(10, 50));
  tagged(s.list, 4);
  s.ungroup();
  for (const GSHGEOM_Map & at : {move(30, 50), move(50, 50)}) {
    ASSERT_EQ(
        gshscene_list_instance(s.list, plain, &at, 0, 0), GSHSCENE_OK);
    tagged(s.list, 4);
  }
  GSHGEOM_Map at = move(70, 50);
  ASSERT_EQ(gshscene_list_instance(s.list, titled, &at, 0, 0), GSHSCENE_OK);
  tagged(s.list, 4);
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);

  const string pdf = write_tagged(s.list);
  /* The heading (its own and the titled picture's), the paragraph around its
   * span, then the figure: the group's form, the two placements, and what the
   * titled picture does not tag. */
  EXPECT_EQ(structure_of(pdf),
      "page:3 page:6 page:0 page:1 page:2 form:0 page:4 page:5 page:7 ");
  EXPECT_TRUE(has(pdf, "/Artifact BMC"));
  EXPECT_TRUE(has(pdf, "/Span <</MCID 1>> BDC"));
  EXPECT_TRUE(has(pdf, "/MarkInfo <</Marked true>>"));
  EXPECT_TRUE(has(pdf, "/Lang (en-US)"));
  EXPECT_TRUE(has(pdf, "/Lang (fr)"));
  EXPECT_TRUE(has(pdf, "/ActualText (plain)"));
  EXPECT_TRUE(has(pdf, "/Alt <FEFF004100E9D835DD38>"));
  EXPECT_TRUE(has(pdf, "/Tabs /S"));
  EXPECT_EQ(occurrences(pdf, "/StructParents"), 2u);
  EXPECT_EQ(occurrences(pdf, "/Type /StructElem"), 5u);
  /* The untagged picture is one form, drawn twice. */
  EXPECT_EQ(occurrences(pdf, "/X1 Do"), 2u);
  EXPECT_EQ(unmatched(read_back(pdf), draw(s.list)), 0);
  EXPECT_EQ(unmatched(draw(s.list), read_back(pdf)), 0);
}

/** A writer with two blank pages, the second half as tall. */
struct Pages {
  GPDFSCENE_Writer * writer = nullptr;
  Scene s;

  explicit Pages(bool tag = false) {
    GPDFSCENE_Write_Options options = {};
    options.uncompressed = true;
    EXPECT_EQ(
        gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
    if (tag) {
      EXPECT_EQ(
          gpdfscene_writer_set_structure(writer, ELEMENTS, 5, nullptr),
          GPDFSCENE_OK);
    }
    s.fill(s.box(1, 1, 5, 5), rgba(0, 0, 0));
    tagged(s.list, tag ? 3 : 0);
    EXPECT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
    for (double height : {200.0, 100.0}) {
      EXPECT_EQ(gpdfscene_writer_add_page(
                    writer, s.list, 100, height, 0, nullptr),
          GPDFSCENE_OK);
    }
  }
  ~Pages() {
    gpdfscene_writer_destroy(writer);
  }
  string save() {
    string out;
    EXPECT_EQ(
        gpdfscene_writer_save(writer, nullptr, collect, &out), GPDFSCENE_OK);
    return out;
  }
};

/** The library's reading of a saved file. */
struct Reading {
  string bytes;
  GPDF_Source * source = nullptr;
  GPDF_Doc * doc = nullptr;

  explicit Reading(const string & pdf) : bytes(pdf) {
    EXPECT_EQ(gpdf_source_create_memory(
                  nullptr, bytes.data(), bytes.size(), &source),
        GPDF_OK);
    EXPECT_EQ(gpdf_doc_load(nullptr, source, nullptr, &doc), GPDF_OK);
  }
  ~Reading() {
    gpdf_doc_free(doc);
    gpdf_source_destroy(source);
  }
};

GPDFSCENE_Link a_link() {
  GPDFSCENE_Link link = {};
  link.x = 10;
  link.y = 20;
  link.width = 30;
  link.height = 5;
  link.to_page = 1;
  link.to_x = 4;
  link.to_y = 8;
  return link;
}

TEST(Write, LinksLeadToAPlaceOrAnAddress) {
  Pages pages;
  GPDFSCENE_Link link = a_link();
  ASSERT_EQ(gpdfscene_writer_add_link(pages.writer, &link), GPDFSCENE_OK);
  link.page = 1;
  link.uri = "https://example.org/a?b=c";
  link.description = "An example";
  ASSERT_EQ(gpdfscene_writer_add_link(pages.writer, &link), GPDFSCENE_OK);
  Reading r(pages.save());
  GPDF_Annotation a;
  ASSERT_EQ(gpdf_doc_annotation(r.doc, 0, 0, &a), GPDF_OK);
  EXPECT_EQ(a.type, GPDF_ANNOT_LINK);
  EXPECT_EQ(a.rect.left, 10);
  EXPECT_EQ(a.rect.right, 40);
  EXPECT_EQ(a.rect.top, 180);
  EXPECT_EQ(a.rect.bottom, 175);
  EXPECT_EQ(a.border_width, 0);
  EXPECT_EQ(a.destination.kind, GPDF_DESTINATION_XYZ);
  EXPECT_EQ(a.destination.page, 1u);
  EXPECT_EQ(a.destination.left, 4);
  EXPECT_EQ(a.destination.top, 92);
  ASSERT_EQ(gpdf_doc_annotation(r.doc, 1, 0, &a), GPDF_OK);
  EXPECT_EQ(a.rect.top, 80);
  ASSERT_NE(a.uri, nullptr);
  EXPECT_EQ(string(reinterpret_cast<const char *>(a.uri), a.uri_length),
      "https://example.org/a?b=c");
  EXPECT_STREQ(a.contents, "An example");
}

TEST(Write, NamedPlacesAreReadBackInOrderAndLinkedTo) {
  Pages pages;
  const GPDFSCENE_Destination_Name names[] = {
      {"zeta", 1, 4, 8, 0}, {"alpha", 0, 1, 2, 0},
      {"\xc3\xa9t\xc3\xa9", 1, 0, 0, 0}, {"alp", 0, 3, 4, 0}};
  GPDFSCENE_Link link = a_link();
  link.to_name = "zeta";
  /* A name has to have been given. */
  EXPECT_EQ(gpdfscene_writer_add_link(pages.writer, &link),
      GPDFSCENE_ERR_INVALID);
  ASSERT_EQ(gpdfscene_writer_set_destinations(pages.writer, names, 4),
      GPDFSCENE_OK);
  EXPECT_EQ(gpdfscene_writer_set_destinations(pages.writer, names, 1),
      GPDFSCENE_ERR_INVALID);
  link.to_name = "zet";
  EXPECT_EQ(gpdfscene_writer_add_link(pages.writer, &link),
      GPDFSCENE_ERR_INVALID);
  link.to_name = "zeta";
  link.uri = "https://example.org/";
  EXPECT_EQ(gpdfscene_writer_add_link(pages.writer, &link),
      GPDFSCENE_ERR_INVALID);
  link.uri = nullptr;
  for (const char * name : {"alp", "alpha", "zeta", "\xc3\xa9t\xc3\xa9"}) {
    link.to_name = name;
    EXPECT_EQ(
        gpdfscene_writer_add_link(pages.writer, &link), GPDFSCENE_OK)
        << name;
  }
  const string pdf = pages.save();
  Reading r(pdf);
  size_t count = 0;
  ASSERT_EQ(gpdf_doc_named_count(r.doc, &count), GPDF_OK);
  ASSERT_EQ(count, 4u);
  /* In the order of the bytes written: UTF-16 with its mark comes last. */
  const char * expected[] = {"alp", "alpha", "zeta"};
  GPDF_Destination where;
  const uint8_t * name = nullptr;
  size_t length = 0;
  for (size_t i = 0; i < 3; i++) {
    ASSERT_EQ(
        gpdf_doc_named_destination(r.doc, i, &name, &length, &where), GPDF_OK);
    EXPECT_EQ(string(reinterpret_cast<const char *>(name), length),
        expected[i]);
  }
  EXPECT_EQ(where.page, 1u);
  EXPECT_EQ(where.kind, GPDF_DESTINATION_XYZ);
  EXPECT_EQ(where.left, 4);
  EXPECT_EQ(where.top, 92);
  /* Each link leads where its name does. */
  GPDF_Annotation a;
  for (size_t i = 0; i < 4; i++) {
    ASSERT_EQ(gpdf_doc_annotation(r.doc, 0, i, &a), GPDF_OK);
    EXPECT_EQ(a.destination.kind, GPDF_DESTINATION_XYZ) << i;
    EXPECT_EQ(a.destination.page, i < 2 ? 0u : 1u) << i;
  }
  EXPECT_TRUE(has(pdf, "/Dest (zeta)"));
}

TEST(Write, NamesThatAreNotNamesAreRefused) {
  Pages pages;
  const GPDFSCENE_Destination_Name good = {"a", 0, 0, 0, 0};
  std::vector<std::vector<GPDFSCENE_Destination_Name>> bad(
      6, std::vector<GPDFSCENE_Destination_Name>{good});
  bad[0][0].name = "";
  bad[1][0].name = "\x80";
  bad[2][0].page = 2;
  bad[3][0].x = std::nan("");
  bad[4][0].y = 1e9;
  bad[5].push_back(good);
  for (size_t i = 0; i < bad.size(); i++) {
    EXPECT_EQ(gpdfscene_writer_set_destinations(
                  pages.writer, bad[i].data(), bad[i].size()),
        GPDFSCENE_ERR_INVALID)
        << i;
  }
  EXPECT_EQ(gpdfscene_writer_set_destinations(pages.writer, &good, 0),
      GPDFSCENE_ERR_INVALID);
  EXPECT_FALSE(has(pages.save(), "/Dests"));
}

TEST(Write, ALinkThatIsNotOneIsRefused) {
  Pages pages;
  std::vector<GPDFSCENE_Link> bad(9, a_link());
  bad[0].page = 2;
  bad[1].to_page = 2;
  bad[2].width = 0;
  bad[3].height = -1;
  bad[4].x = std::nan("");
  bad[5].uri = "has space";
  bad[6].uri = "";
  bad[7].description = "\x80";
  bad[8].element = 1;
  for (size_t i = 0; i < bad.size(); i++) {
    EXPECT_EQ(gpdfscene_writer_add_link(pages.writer, &bad[i]),
        GPDFSCENE_ERR_INVALID)
        << i;
  }
  EXPECT_FALSE(has(pages.save(), "/Annot"));
}

TEST(Write, ATaggedLinkIsContentOfItsElement) {
  Pages pages(true);
  GPDFSCENE_Link link = a_link();
  link.element = 6;
  EXPECT_EQ(gpdfscene_writer_add_link(pages.writer, &link),
      GPDFSCENE_ERR_INVALID);
  link.element = 4;
  ASSERT_EQ(gpdfscene_writer_add_link(pages.writer, &link), GPDFSCENE_OK);
  link.page = 1;
  link.element = 2;
  ASSERT_EQ(gpdfscene_writer_add_link(pages.writer, &link), GPDFSCENE_OK);
  const string pdf = pages.save();
  EXPECT_EQ(pages.save(), pdf);
  EXPECT_EQ(occurrences(pdf, "/Type /OBJR"), 2u);
  /* Two pages' streams take keys 0 and 1, the links the next. */
  EXPECT_TRUE(has(pdf, "/ParentTreeNextKey 4"));
  EXPECT_EQ(occurrences(pdf, "/StructParent 2"), 1u);
  EXPECT_EQ(occurrences(pdf, "/StructParent 3"), 1u);
  Reading r(pdf);
  const GPDF_Object * catalog = nullptr;
  const GPDF_Object * root = nullptr;
  const GPDF_Object * tree = nullptr;
  const GPDF_Object * nums = nullptr;
  ASSERT_EQ(gpdf_doc_dictionary_get(
                r.doc, gpdf_doc_trailer(r.doc), "Root", &catalog),
      GPDF_OK);
  ASSERT_EQ(
      gpdf_doc_dictionary_get(r.doc, catalog, "StructTreeRoot", &root),
      GPDF_OK);
  ASSERT_EQ(
      gpdf_doc_dictionary_get(r.doc, root, "ParentTree", &tree), GPDF_OK);
  ASSERT_EQ(gpdf_doc_dictionary_get(r.doc, tree, "Nums", &nums), GPDF_OK);
  ASSERT_EQ(gpdf_array_count(nums), 8u);
  /* Each link's key leads to its element: the figure, then the heading. */
  const std::pair<size_t, const char *> expected[] = {
      {5, ELEMENTS[3].type}, {7, ELEMENTS[1].type}};
  for (const auto & each : expected) {
    const GPDF_Object * element = nullptr;
    ASSERT_EQ(
        gpdf_doc_get(r.doc, gpdf_array_get(nums, each.first), &element),
        GPDF_OK);
    const uint8_t * name = nullptr;
    size_t length = 0;
    ASSERT_EQ(gpdf_object_name(gpdf_dictionary_find(element, "S"), &name,
                  &length),
        GPDF_OK);
    EXPECT_EQ(string(reinterpret_cast<const char *>(name), length),
        each.second);
    const GPDF_Object * kids = gpdf_dictionary_find(element, "K");
    ASSERT_GE(gpdf_array_count(kids), 1u);
    const GPDF_Object * last =
        gpdf_array_get(kids, gpdf_array_count(kids) - 1);
    EXPECT_NE(gpdf_dictionary_find(last, "Obj"), nullptr) << each.first;
  }
}

TEST(Write, AWriterInPixelsTakesEveryLengthInThem) {
  Scene s;
  s.fill(s.box(1, 1, 5, 5), rgba(0, 0, 0));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  GPDFSCENE_Write_Options options = {};
  options.unit = GSHSCENE_UNIT_PIXEL;
  GPDFSCENE_Writer * writer = nullptr;
  ASSERT_EQ(gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
  ASSERT_EQ(gpdfscene_writer_add_page(
                writer, s.list, 800, 400, 0, nullptr),
      GPDFSCENE_OK);
  GPDFSCENE_Link link = a_link();
  link.page = 0;
  link.x = 40;
  link.y = 80;
  link.uri = nullptr;
  link.to_page = 0;
  link.to_x = 4;
  link.to_y = 8;
  ASSERT_EQ(gpdfscene_writer_add_link(writer, &link), GPDFSCENE_OK);
  const GPDFSCENE_Outline_Item item = {"Here", 0, 0, 100, 0};
  ASSERT_EQ(gpdfscene_writer_set_outline(writer, &item, 1), GPDFSCENE_OK);
  GPDF_Doc * doc = gpdfscene_writer_document(writer);
  GPDF_Page page = {};
  ASSERT_EQ(gpdf_doc_page(doc, 0, &page), GPDF_OK);
  EXPECT_DOUBLE_EQ(page.media.right, 600);
  EXPECT_DOUBLE_EQ(page.media.top, 300);
  GPDF_Annotation a;
  ASSERT_EQ(gpdf_doc_annotation(doc, 0, 0, &a), GPDF_OK);
  EXPECT_DOUBLE_EQ(a.rect.left, 30);
  EXPECT_DOUBLE_EQ(a.rect.top, 240);
  EXPECT_DOUBLE_EQ(a.rect.right - a.rect.left, link.width * 0.75);
  EXPECT_DOUBLE_EQ(a.rect.top - a.rect.bottom, link.height * 0.75);
  EXPECT_DOUBLE_EQ(a.destination.left, 3);
  EXPECT_DOUBLE_EQ(a.destination.top, 294);
  const GPDF_OutlineItem * entry = nullptr;
  ASSERT_EQ(gpdf_doc_outline_item(doc, 0, &entry), GPDF_OK);
  EXPECT_DOUBLE_EQ(entry->destination.top, 225);
  gpdfscene_writer_destroy(writer);

  options.unit = 99;
  EXPECT_EQ(gpdfscene_writer_create(nullptr, &options, &writer),
      GPDFSCENE_ERR_INVALID);
}

TEST(Write, TheOutlineIsATree) {
  Pages pages;
  const GPDFSCENE_Outline_Item items[] = {{"One", 0, 0, 0, 0},
      {"One a", 1, 0, 50, 0}, {"One a i", 2, 0, 60, 0}, {"One b", 1, 1, 0, 0},
      {"Tw\xC3\xB6", 0, 1, 25, 0}};
  ASSERT_EQ(gpdfscene_writer_set_outline(pages.writer, items, 5),
      GPDFSCENE_OK);
  EXPECT_EQ(gpdfscene_writer_set_outline(pages.writer, items, 5),
      GPDFSCENE_ERR_INVALID);
  const string pdf = pages.save();
  /* The root's, "One"'s and "One a"'s. */
  EXPECT_TRUE(has(pdf, "/Count 5"));
  EXPECT_TRUE(has(pdf, "/Count 3"));
  EXPECT_TRUE(has(pdf, "/Count 1"));
  EXPECT_EQ(occurrences(pdf, "/Prev "), 2u);
  EXPECT_EQ(occurrences(pdf, "/Next "), 2u);
  EXPECT_EQ(occurrences(pdf, "/Last "), 3u);
  Reading r(pdf);
  size_t count = 0;
  ASSERT_EQ(gpdf_doc_outline_count(r.doc, &count), GPDF_OK);
  ASSERT_EQ(count, 5u);
  const double tops[] = {200, 150, 140, 100, 75};
  for (size_t i = 0; i < count; i++) {
    const GPDF_OutlineItem * item = nullptr;
    ASSERT_EQ(gpdf_doc_outline_item(r.doc, i, &item), GPDF_OK);
    EXPECT_STREQ(item->title, items[i].title);
    EXPECT_EQ(item->level, items[i].level);
    EXPECT_EQ(item->destination.page, items[i].page);
    EXPECT_EQ(item->destination.top, tops[i]) << i;
    EXPECT_TRUE(item->open || i == 2 || i == 3 || i == 4);
  }
}

TEST(Write, AnOutlineThatIsNotOneIsRefused) {
  Pages pages;
  const std::vector<std::vector<GPDFSCENE_Outline_Item>> bad = {
      {{"a", 1, 0, 0, 0}}, {{"a", 0, 0, 0, 0}, {"b", 2, 0, 0, 0}},
      {{nullptr, 0, 0, 0, 0}}, {{"\x80", 0, 0, 0, 0}}, {{"a", 0, 2, 0, 0}},
      {{"a", 0, 0, HUGE_VAL, 0}}, {{"a", 0, 0, 0, 1}}};
  for (const auto & items : bad) {
    EXPECT_EQ(gpdfscene_writer_set_outline(
                  pages.writer, items.data(), items.size()),
        GPDFSCENE_ERR_INVALID);
  }
  const GPDFSCENE_Outline_Item one = {"a", 0, 0, 0, 0};
  EXPECT_EQ(gpdfscene_writer_set_outline(pages.writer, &one, 0),
      GPDFSCENE_ERR_INVALID);
  EXPECT_FALSE(has(pages.save(), "/Outlines"));
}

TEST(Write, NothingIsMarkedWhereNothingWasDrawn) {
  Scene s;
  s.fill(s.path([](GSHGEOM_Path *) {}), rgba(0, 0, 0));
  tagged(s.list, 2);
  s.fill(s.box(1, 1, 5, 5), rgba(0, 0, 0));
  tagged(s.list, 3);
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  const string pdf = write_tagged(s.list);
  EXPECT_FALSE(has(pdf, "/H1 <<"));
  EXPECT_EQ(structure_of(pdf), "page:0 ");
}

TEST(Write, ATagWithNoElementAddsNoPage) {
  Scene s;
  s.fill(s.box(1, 1, 5, 5), rgba(0, 0, 0));
  tagged(s.list, 2);
  s.group(1);
  s.fill(s.box(1, 1, 5, 5), rgba(0, 0, 0));
  tagged(s.list, 2);
  s.ungroup();
  s.fill(s.box(8, 1, 5, 5), rgba(0, 0, 0));
  tagged(s.list, 6);
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  const string pdf = write_tagged(s.list, GPDFSCENE_ERR_INVALID);
  EXPECT_TRUE(has(pdf, "/Count 0"));
  EXPECT_FALSE(has(pdf, "/MCR"));
}

TEST(Write, AStructureThatIsNotOneIsRefused) {
  GPDFSCENE_Writer * writer = nullptr;
  ASSERT_EQ(
      gpdfscene_writer_create(nullptr, nullptr, &writer), GPDFSCENE_OK);
  const std::vector<std::vector<GPDFSCENE_Element>> bad = {
      {{"P Q", GPDFSCENE_NO_PARENT, nullptr, nullptr, nullptr, GPDFSCENE_SCOPE_NONE, 0, 0, nullptr, 0, 0, nullptr, 0}},
      {{"", GPDFSCENE_NO_PARENT, nullptr, nullptr, nullptr, GPDFSCENE_SCOPE_NONE, 0, 0, nullptr, 0, 0, nullptr, 0}},
      {{nullptr, GPDFSCENE_NO_PARENT, nullptr, nullptr, nullptr, GPDFSCENE_SCOPE_NONE, 0, 0, nullptr, 0, 0, nullptr, 0}},
      {{"P", 0, nullptr, nullptr, nullptr, GPDFSCENE_SCOPE_NONE, 0, 0, nullptr, 0, 0, nullptr, 0}},
      {{"P", GPDFSCENE_NO_PARENT, "\xC0\xAF", nullptr, nullptr, GPDFSCENE_SCOPE_NONE, 0, 0, nullptr, 0, 0, nullptr, 0}},
      {{"P", GPDFSCENE_NO_PARENT, nullptr, "\xED\xA0\x80", nullptr, GPDFSCENE_SCOPE_NONE, 0, 0, nullptr, 0, 0, nullptr, 0}},
      {{"P", GPDFSCENE_NO_PARENT, nullptr, nullptr, "\x80", GPDFSCENE_SCOPE_NONE, 0, 0, nullptr, 0, 0, nullptr, 0}},
  };
  for (const auto & elements : bad) {
    EXPECT_EQ(gpdfscene_writer_set_structure(
                  writer, elements.data(), elements.size(), nullptr),
        GPDFSCENE_ERR_INVALID);
  }
  EXPECT_EQ(gpdfscene_writer_set_structure(writer, ELEMENTS, 0, nullptr),
      GPDFSCENE_ERR_INVALID);
  EXPECT_EQ(gpdfscene_writer_set_structure(writer, ELEMENTS, 5, nullptr),
      GPDFSCENE_OK);
  EXPECT_EQ(gpdfscene_writer_set_structure(writer, ELEMENTS, 5, nullptr),
      GPDFSCENE_ERR_INVALID);
  gpdfscene_writer_destroy(writer);
}

TEST(Write, SlantedIsolinesMoveTheEndOfTheLine) {
  Scene s;
  GSHSCENE_Gradient g = axis(6, 6, 30, 6);
  g.d[0] = g.d[1] = 1;
  s.fill(s.box(2, 2, 40, 30),
      graded(s, g, {{0, 1, 0, 0}, {1, 0, 0, 1}}));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  size_t refused = 9;
  const string pdf = write(s.list, &refused);
  EXPECT_EQ(refused, 0u);
  /* The nearest point to (6, 6) of the line through (30, 6) at 45 degrees. */
  EXPECT_TRUE(has(pdf, "6.0 6.0 18.0 -6.0"));
  dump("slanted", pdf, draw(s.list));
}

GSHSCENE_Gradient sweeping(double x, double y, double a0, double a1,
    uint32_t mode = GSHSCENE_EXTEND_PAD,
    uint32_t unit = GSHGEOM_ANGLE_DEGREES) {
  GSHSCENE_Gradient g = {};
  g.kind = GSHSCENE_GRADIENT_SWEEP;
  g.center[0] = x;
  g.center[1] = y;
  g.a0 = a0;
  g.a1 = a1;
  g.angle_unit = unit;
  g.map = identity();
  g.extend_start = g.extend_end = mode;
  return g;
}

TEST(Write, SweepsAreWrittenAsPatches) {
  const std::vector<std::array<double, 4>> three = {
      {0, 1, 0, 0}, {0.5, 0, 1, 0}, {0.5, 0, 0, 1}, {1, 1, 1, 0}};
  Scene s;
  /* A whole turn, part of one padded, one repeating, one reflecting
   * backwards, and one with nothing past its ends. */
  s.fill(s.box(1, 1, 14, 14), graded(s, sweeping(8, 8, 0, 360), three));
  s.fill(s.box(17, 1, 14, 14), graded(s, sweeping(24, 8, 45, 270), three));
  s.fill(s.box(33, 1, 14, 14),
      graded(s,
          sweeping(40, 8, 20, 120, GSHSCENE_EXTEND_REPEAT), three));
  s.fill(s.box(1, 17, 14, 14),
      graded(s,
          sweeping(8, 24, 200, 100, GSHSCENE_EXTEND_REFLECT), three));
  s.fill(s.box(17, 17, 14, 14),
      graded(s, sweeping(24, 24, 45, 270, GSHSCENE_EXTEND_NONE), three));
  /* No sweep: one color to the angle and the other from it. */
  s.fill(s.box(33, 17, 14, 14), graded(s, sweeping(40, 24, 90, 90), three));
  /* A center outside what is filled, in turns, and translucent. */
  s.fill(s.box(1, 33, 30, 14),
      graded(s,
          sweeping(-4, 40, -0.1, 0.1, GSHSCENE_EXTEND_PAD,
              GSHGEOM_ANGLE_TURNS),
          {{0, 1, 0, 0}, {1, 0, 0, 1}}, 1.0, 0.5));
  /* One paint over a little by its center, then over much farther from it:
   * the second is past what was written for the first. */
  const GSHSCENE_Paint reused =
      graded(s, sweeping(32, 34, 0, 360), three);
  s.fill(s.box(31, 33, 2, 2), reused);
  s.fill(s.box(36, 33, 11, 14), reused);
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  size_t refused = 9;
  const string pdf = write(s.list, &refused);
  EXPECT_EQ(refused, 0u);
  /* Each a mesh, and one a mask; the last paint twice. */
  EXPECT_EQ(times(pdf, "/ShadingType 6"), 10u);
  /* The edges of wedges and fills differ a little from one drawing to the
   * other. */
  const std::vector<uint8_t> drawn = draw(s.list);
  const std::vector<uint8_t> read = read_back(pdf);
  const int differs = unmatched(drawn, read) + unmatched(read, drawn);
  EXPECT_LT(differs, 300);
  dump("sweeps", pdf, draw(s.list));
}

TEST(Write, ASweepWithNothingToSayIsRefused) {
  Scene s;
  const std::vector<std::array<double, 4>> two = {
      {0, 1, 0, 0}, {1, 0, 0, 1}};
  /* No sweep and a repeating line draws nothing; a sweep so small that the
   * line would be copied without end is not written. */
  s.fill(s.box(1, 1, 8, 8),
      graded(s, sweeping(4, 4, 90, 90, GSHSCENE_EXTEND_REPEAT), two));
  s.fill(s.box(11, 1, 8, 8),
      graded(s, sweeping(14, 4, 0, 0.001, GSHSCENE_EXTEND_REPEAT), two));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  size_t refused = 0;
  const string pdf = write(s.list, &refused);
  EXPECT_FALSE(has(pdf, "/ShadingType"));
  EXPECT_GE(refused, 1u);
}

TEST(Write, GradientsThatRepeatAreCopiedAcrossWhatTheyFill) {
  Scene s;
  const std::vector<std::array<double, 4>> three = {
      {0, 1, 0, 0}, {0.25, 1, 1, 0}, {1, 0, 0, 1}};
  s.fill(s.box(2, 2, 40, 8),
      graded(s, axis(14, 0, 22, 0, GSHSCENE_EXTEND_REPEAT,
                    GSHSCENE_EXTEND_REPEAT),
          three));
  s.fill(s.box(2, 12, 40, 8),
      graded(s, axis(14, 0, 22, 0, GSHSCENE_EXTEND_REFLECT,
                    GSHSCENE_EXTEND_REFLECT),
          three));
  s.fill(s.box(2, 22, 40, 8),
      graded(s,
          axis(14, 0, 22, 0, GSHSCENE_EXTEND_PAD, GSHSCENE_EXTEND_REPEAT),
          three));
  GSHSCENE_Gradient rings = circles(12, 40, 0, 13, 40, 4);
  rings.extend_start = rings.extend_end = GSHSCENE_EXTEND_REFLECT;
  s.fill(s.box(2, 31, 20, 18), graded(s, rings, three));
  /* A circle that shrinks outward, and the same paint over two regions. */
  GSHSCENE_Gradient in = circles(34, 40, 6, 34, 40, 2);
  in.extend_start = in.extend_end = GSHSCENE_EXTEND_REPEAT;
  const GSHSCENE_Paint inward = graded(s, in, three);
  s.fill(s.box(24, 31, 20, 8), inward);
  s.fill(s.box(24, 40, 20, 9), inward);
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  size_t refused = 9;
  const string pdf = write(s.list, &refused);
  EXPECT_EQ(refused, 0u);
  /* From a length and a half before the stops to two and a half past. */
  EXPECT_TRUE(has(pdf, "2.0 0.0 42.0 0.0"));
  /* Reflected, every other copy of those five runs backward. */
  EXPECT_TRUE(has(pdf, "0.5 1.0 1.0 0.0 0.0 1.0 1.0 0.0 0.0 1.0 1.0 0.5"));
  dump("gradients-repeated", pdf, draw(s.list));

  /* Circles side by side, a width in device units, and too many copies. */
  Scene bad;
  GSHSCENE_Gradient apart = circles(2, 2, 1, 9, 2, 1);
  apart.extend_end = GSHSCENE_EXTEND_REPEAT;
  bad.fill(bad.box(0, 0, 9, 5), graded(bad, apart, three));
  bad.fill(bad.box(0, 6, 9, 5),
      graded(bad, axis(0, 0, 0.001, 0, GSHSCENE_EXTEND_PAD,
                      GSHSCENE_EXTEND_REPEAT),
          three));
  bad.stroke(bad.path([](GSHGEOM_Path * p) {
    gshgeom_path_move_to(p, P(2, 20));
    gshgeom_path_line_to(p, P(40, 20));
  }), bad.style([](GSHSCENE_Stroke_Style & st) {
    st.width = 3;
    st.width_space = GSHSCENE_STROKE_WIDTH_DEVICE;
  }), graded(bad, axis(0, 0, 5, 0, GSHSCENE_EXTEND_REPEAT), three));
  ASSERT_EQ(gshscene_list_close(bad.list), GSHSCENE_OK);
  write(bad.list, &refused);
  EXPECT_EQ(refused, 3u);
}

TEST(Write, AColorLineOfMoreFunctionsThanAReaderTakesIsNotWritten) {
  const std::vector<std::array<double, 4>> two = {
      {0, 1, 0, 0}, {1, 0, 0, 1}};
  /* 255 copies of one ramp and their stitching are 256 functions. */
  for (const int copies : {255, 256}) {
    Scene s;
    s.fill(s.box(0, 0, copies / 8.0, 5),
        graded(s, axis(0, 0, 0.125, 0, GSHSCENE_EXTEND_PAD,
                      GSHSCENE_EXTEND_REPEAT),
            two));
    ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
    size_t refused = 9;
    const string pdf = write(s.list, &refused);
    EXPECT_EQ(refused, copies > 255 ? 1u : 0u) << copies;
    read_back(pdf);
  }
  /* The same of stops alone. */
  for (const int count : {256, 257}) {
    Scene s;
    std::vector<std::array<double, 4>> many(static_cast<size_t>(count));
    for (int i = 0; i < count; i++) {
      many[static_cast<size_t>(i)] = {
          double(i) / (count - 1), 0, double(i & 1), 0};
    }
    s.fill(s.box(0, 0, 40, 5), graded(s, axis(0, 0, 40, 0), many));
    ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
    size_t refused = 9;
    const string pdf = write(s.list, &refused);
    EXPECT_EQ(refused, count > 256 ? 1u : 0u) << count;
    read_back(pdf);
  }
}

TEST(Write, StopsThatShowThroughAreASoftMask) {
  Scene s;
  s.fill(s.box(0, 0, 44, 30), rgba(0, 0.5, 0));
  const std::vector<std::array<double, 4>> three = {
      {0, 1, 0, 0}, {0.5, 1, 1, 0}, {1, 0, 0, 1}};
  /* The middle stop shows half of what is under it. */
  GSHSCENE_Gradient g = axis(6, 0, 38, 0);
  std::vector<GSHSCENE_Gradient_Stop> made(3);
  for (size_t i = 0; i < 3; i++) {
    made[i] = {};
    made[i].offset = three[i][0];
    made[i].color = rgba(three[i][1], three[i][2], three[i][3], i == 1 ? 0.25 : 1);
  }
  g.stops = made.data();
  g.stop_count = made.size();
  const GSHSCENE_Resource * r = nullptr;
  ASSERT_EQ(gshscene_store_intern_gradient(s.store, &g, &r), GSHSCENE_OK);
  s.held.push_back(r);
  GSHSCENE_Paint paint = {};
  paint.kind = GSHSCENE_PAINT_GRADIENT;
  paint.resource = r;
  paint.rgba[3] = 1;
  s.fill(s.box(2, 2, 40, 10), paint);
  /* All alike, and the whole paint translucent over that. */
  s.fill(s.box(2, 16, 40, 10), graded(s, axis(6, 0, 38, 0), three, 0.5, 0.5));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  size_t refused = 9;
  const string pdf = write(s.list, &refused);
  EXPECT_EQ(refused, 0u);
  EXPECT_TRUE(has(pdf, "/SMask"));
  EXPECT_TRUE(has(pdf, "/DeviceGray"));
  dump("gradients-translucent", pdf, draw(s.list));

}

GSHSCENE_Paint tiled(Scene & s, const GSHSCENE_Resource * tile, double w,
    double h, const GSHGEOM_Map & map,
    const std::function<void(GSHSCENE_Pattern &)> & set = nullptr);

/* How many pixels of a list as this library reads it back have nothing near
 * them in the list's own drawing, and the other way round. */
int reread(Scene & s) {
  size_t refused = 9;
  const string pdf = write(s.list, &refused);
  EXPECT_EQ(refused, 0u);
  const std::vector<uint8_t> drawn = draw(s.list);
  const std::vector<uint8_t> read = read_back(pdf);
  return unmatched(drawn, read) + unmatched(read, drawn);
}

TEST(Write, BlendsThatAShadingHasNotAreFollowedByStops) {
  GSHSCENE_Color_Space light = {};
  light.primaries = GCOL_PRIMARIES_SRGB;
  light.transfer = GCOL_TRANSFER_LINEAR;

  /* In linear light, black to white is far from a straight run in sRGB. */
  Scene s;
  GSHSCENE_Gradient g = axis(2, 0, 46, 0);
  g.space = light;
  s.fill(s.box(2, 2, 44, 10), graded(s, g, {{0, 0, 0, 0}, {1, 1, 1, 1}}));
  /* A hard stop stays one. */
  s.fill(s.box(2, 14, 44, 10),
      graded(s, g,
          {{0, 0, 0, 0}, {0.5, 0, 1, 0}, {0.5, 1, 0, 0}, {1, 1, 0, 0}}));
  GSHSCENE_Gradient w = sweeping(24, 36, 0, 360);
  w.space = light;
  s.fill(s.box(14, 26, 20, 20),
      graded(s, w, {{0, 0, 0, 0}, {1, 1, 1, 1}}));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  EXPECT_LT(reread(s), 100);

  /* Weighted by alphas, from a clear red to a solid blue there is no red. */
  Scene p;
  GSHSCENE_Gradient weighted = axis(2, 0, 46, 0);
  weighted.premultiplied = 1;
  GSHSCENE_Gradient_Stop stops[3] = {};
  stops[0].color = rgba(1, 0, 0, 0);
  stops[1].offset = 0.5;
  stops[1].color = rgba(0, 0, 1, 1);
  stops[2].offset = 1;
  stops[2].color = rgba(1, 1, 0, 0.1);
  weighted.stops = stops;
  weighted.stop_count = 3;
  const GSHSCENE_Resource * r = nullptr;
  ASSERT_EQ(
      gshscene_store_intern_gradient(p.store, &weighted, &r), GSHSCENE_OK);
  p.held.push_back(r);
  GSHSCENE_Paint paint = {};
  paint.kind = GSHSCENE_PAINT_GRADIENT;
  paint.resource = r;
  paint.rgba[3] = 1;
  p.fill(p.box(2, 2, 44, 20), paint);
  ASSERT_EQ(gshscene_list_close(p.list), GSHSCENE_OK);
  EXPECT_LT(reread(p), 100);
}

TEST(Write, AnUncoloredPatternIsItsTintWhereItsTileMarks) {
  Scene s;
  /* A tile in colors of its own, one of them half clear, and a gradient. */
  const GSHSCENE_Resource * tile = s.picture([](Scene & inner) {
    inner.fill(inner.box(0, 0, 4, 4), rgba(0, 1, 0));
    inner.fill(inner.box(4, 4, 4, 4), rgba(1, 1, 0, 0.5));
    inner.fill(inner.box(4, 0, 4, 3),
        graded(inner, axis(4, 0, 8, 0), {{0, 0, 1, 0}, {1, 1, 0, 1}}));
  });
  for (int which = 0; which < 2; which++) {
    s.fill(s.box(2 + 22 * which, 2, 20, 20),
        tiled(s, tile, 8, 8, move(2, 2), [&](GSHSCENE_Pattern & p) {
          p.has_tint = 1;
          p.tint = which ? rgba(0, 0, 0.8, 0.6) : rgba(0.8, 0, 0);
        }));
  }
  /* A cell that begins left of and above its pattern's origin. */
  const GSHSCENE_Resource * before = s.picture([](Scene & inner) {
    inner.fill(inner.box(-6, -6, 4, 4), rgba(0, 1, 0));
  });
  s.fill(s.box(2, 24, 20, 20),
      tiled(s, before, 8, 8, move(8, 30), [](GSHSCENE_Pattern & p) {
        p.x = p.y = -6;
        p.has_tint = 1;
        p.tint = rgba(0, 0, 0);
      }));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  EXPECT_LT(reread(s), 100);
}

/* How many items a list's writing reports as curves made cubics. */
size_t conics(const GSHSCENE_List * list) {
  GPDFSCENE_Writer * writer = nullptr;
  EXPECT_EQ(
      gpdfscene_writer_create(nullptr, nullptr, &writer), GPDFSCENE_OK);
  GSHSCENE_Report * report = nullptr;
  EXPECT_EQ(gshscene_report_create(nullptr, nullptr, &report), GSHSCENE_OK);
  EXPECT_EQ(gpdfscene_writer_add_page(
                writer, list, WIDTH, HEIGHT, 0, report),
      GPDFSCENE_OK);
  size_t found = 0;
  for (size_t i = 0; i < gshscene_report_count(report); i++) {
    GSHSCENE_Report_Entry entry = {};
    EXPECT_EQ(gshscene_report_entry(report, i, &entry), GSHSCENE_OK);
    if (entry.reason == GSHSCENE_REASON_CURVE_AS_CUBIC) {
      EXPECT_EQ(entry.entry_class, GSHSCENE_ENTRY_APPROXIMATED);
      found++;
    }
  }
  gshscene_report_destroy(report);
  gpdfscene_writer_destroy(writer);
  return found;
}

TEST(Write, AConicWrittenAsCubicsIsReported) {
  Scene s;
  const auto conic = [](GSHGEOM_Path * p) {
    const double w[3] = {1, 0.5, 1};
    gshgeom_path_move_to(p, P(4, 4));
    gshgeom_path_rational_quadratic_to(p, P(30, 4), P(30, 30), w);
  };
  const auto cubic = [](GSHGEOM_Path * p) {
    gshgeom_path_move_to(p, P(4, 4));
    gshgeom_path_cubic_to(p, P(20, 4), P(30, 10), P(30, 30));
  };
  /* Three items with a conic, filled, stroked and clipping to it, and two
   * without. */
  s.fill(s.path(conic), rgba(1, 0, 0));
  s.stroke(s.path(conic),
      s.style([](GSHSCENE_Stroke_Style & st) { st.width = 2; }),
      rgba(0, 1, 0));
  s.clip(s.path(conic));
  s.fill(s.path(cubic), rgba(0, 0, 1));
  s.unclip();
  s.stroke(s.path(cubic),
      s.style([](GSHSCENE_Stroke_Style & st) { st.width = 2; }),
      rgba(0, 0, 0));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  EXPECT_EQ(conics(s.list), 3u);
}

/* A quarter circle from (4, 4) to (30, 30), as an arc. */
void quarter(GSHGEOM_Path * p) {
  GSHGEOM_Arc_Kind kind = GSHGEOM_ARC_KIND_NOTHING;
  gshgeom_path_move_to(p, P(4, 4));
  EXPECT_EQ(gshgeom_path_arc_endpoint_to(
                p, P(30, 30), 26, 26, 0, GSHGEOM_ANGLE_DEGREES, 0, 1, &kind),
      GSHGEOM_OK);
}

TEST(Write, AnArcWrittenAsCubicsIsReported) {
  Scene s;
  s.fill(s.path(quarter), rgba(1, 0, 0));
  s.stroke(s.path(quarter),
      s.style([](GSHSCENE_Stroke_Style & st) { st.width = 2; }),
      rgba(0, 1, 0));
  s.clip(s.path(quarter));
  s.unclip();
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  EXPECT_EQ(conics(s.list), 3u);
}

/* PDF draws no square cap on a subpath of no length, so such a stroke is
 * written as its outline, wherever in the path the subpath lies. */
TEST(Write, ADotAfterAnArcIsStillDrawn) {
  Scene s;
  s.stroke(s.path([](GSHGEOM_Path * p) {
    quarter(p);
    gshgeom_path_move_to(p, P(80, 20));
    gshgeom_path_line_to(p, P(80, 20));
  }), s.style([](GSHSCENE_Stroke_Style & st) {
    st.width = 10;
    st.cap = GSHSCENE_STROKE_CAP_SQUARE;
    st.degenerate = GSHSCENE_STROKE_DEGENERATE_DRAW;
  }), rgba(0, 0, 1));
  const string pdf = check("arc-dot", s, false);
  EXPECT_FALSE(has(pdf, "\nS\n"));
}

TEST(Write, AGradientAStrokeAndOneThatCannotBeSaid) {
  Scene s;
  s.stroke(s.path([](GSHGEOM_Path * p) {
    gshgeom_path_move_to(p, P(6, 6));
    gshgeom_path_line_to(p, P(40, 10));
    gshgeom_path_line_to(p, P(10, 30));
  }), s.style([](GSHSCENE_Stroke_Style & st) { st.width = 5; }),
      graded(s, axis(0, 0, 44, 0), {{0, 0, 0, 0}, {1, 1, 0.5, 0}}));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  size_t refused = 9;
  const string pdf = write(s.list, &refused);
  EXPECT_EQ(refused, 0u);
  dump("gradient-stroke", pdf, draw(s.list));

  /* Stops in no length, and circles that would have to be smaller than
   * nothing. */
  Scene bad;
  const std::vector<std::array<double, 4>> two = {
      {0, 1, 0, 0}, {1, 0, 0, 1}};
  bad.fill(bad.box(6, 0, 5, 5),
      graded(bad, axis(0, 0, 5, 0), {{0.5, 1, 0, 0}, {0.5, 0, 0, 1}}));
  bad.fill(bad.box(12, 0, 5, 5),
      graded(bad, circles(14, 2, 1, 14, 2, 4),
          {{-1, 1, 0, 0}, {1, 0, 0, 1}}));
  ASSERT_EQ(gshscene_list_close(bad.list), GSHSCENE_OK);
  write(bad.list, &refused);
  EXPECT_EQ(refused, 2u);
}

GIMG_Pixel_Format rgb_format() {
  GIMG_Pixel_Format format = GIMG_PIXEL_RGBA8;
  format.channel_model = GIMG_CHANNEL_RGB;
  format.channel_count = 3;
  format.bits_per_channel[3] = 0;
  format.alpha_form = GIMG_ALPHA_NONE;
  return format;
}

/* An image of `width` by `height` whose samples `at` gives, of `channels`. */
const GSHSCENE_Resource * image_of(Scene & s, uint32_t width, uint32_t height,
    GIMG_Pixel_Format format, uint32_t channels, uint32_t bits,
    const std::function<uint32_t(uint32_t, uint32_t, uint32_t)> & at,
    uint32_t flags = 0, const GSHSCENE_Color_Space * space = nullptr) {
  GIMG_Raster * raster = nullptr;
  EXPECT_EQ(gimg_raster_create(width, height, &format, GIMG_RASTER_OWNED,
                nullptr, 0, &raster),
      GIMG_OK);
  unsigned char * pixels =
      static_cast<unsigned char *>(gimg_raster_pixels(raster));
  const size_t stride = gimg_raster_stride_bytes(raster);
  for (uint32_t y = 0; y < height; y++) {
    for (uint32_t x = 0; x < width; x++) {
      for (uint32_t c = 0; c < channels; c++) {
        const size_t i = size_t(x) * channels + c;
        if (bits == 32) {
          const uint32_t value = at(x, y, c);
          memcpy(pixels + y * stride + 4 * i, &value, sizeof value);
        }
        else if (bits == 8) {
          pixels[y * stride + i] = static_cast<unsigned char>(at(x, y, c));
        }
        else {
          const uint16_t value = static_cast<uint16_t>(at(x, y, c));
          memcpy(pixels + y * stride + 2 * i, &value, sizeof value);
        }
      }
    }
  }
  GSHSCENE_Image_Params params = {};
  params.flags = flags;
  if (space) {
    params.space = *space;
  }
  const GSHSCENE_Resource * r = nullptr;
  EXPECT_EQ(gshscene_store_intern_image(s.store, raster, &params, &r),
      GSHSCENE_OK);
  s.held.push_back(r);
  gimg_raster_destroy(raster);
  return r;
}

/* Paint with `image`, each texel `size` wide, its corner at `(x, y)`. */
GSHSCENE_Paint pictured(Scene & s, const GSHSCENE_Resource * image, double x,
    double y, double size,
    const std::function<void(GSHSCENE_Image_Paint &)> & set = nullptr) {
  GSHSCENE_Image_Paint placed;
  gshscene_image_paint_init(&placed);
  placed.image = image;
  placed.magnify = GSHSCENE_IMAGE_FILTER_NEAREST;
  placed.minify = GSHSCENE_IMAGE_FILTER_AREA;
  const double linear[4] = {size, 0, 0, size};
  const double move[2] = {x, y};
  EXPECT_EQ(gshgeom_map_from_matrix(2, linear, move, &placed.map), GSHGEOM_OK);
  if (set) {
    set(placed);
  }
  const GSHSCENE_Resource * r = nullptr;
  EXPECT_EQ(gshscene_store_intern_image_paint(s.store, &placed, &r),
      GSHSCENE_OK);
  s.held.push_back(r);
  GSHSCENE_Paint paint = {};
  paint.kind = GSHSCENE_PAINT_IMAGE;
  paint.resource = r;
  paint.rgba[3] = 1;
  return paint;
}

TEST(Write, ImagePaintsAreImages) {
  Scene s;
  const auto checks = [](uint32_t x, uint32_t y, uint32_t c) {
    return c == 0 ? x * 80 : c == 1 ? y * 120 : c == 2 ? 200u : 0u;
  };
  const GSHSCENE_Resource * rgb =
      image_of(s, 4, 3, rgb_format(), 3, 8, checks);
  const GSHSCENE_Resource * rgba8 = image_of(s, 3, 3, GIMG_PIXEL_RGBA8, 4, 8,
      [](uint32_t x, uint32_t y, uint32_t c) {
        return c == 3 ? (x + y) * 60 : c == 0 ? 255u : y * 100;
      });
  const GSHSCENE_Resource * gray = image_of(s, 3, 2, GIMG_PIXEL_GRAY16, 1, 16,
      [](uint32_t x, uint32_t y, uint32_t) { return x * 25000 + y * 10000; });
  const GSHSCENE_Resource * stencil = image_of(s, 5, 3, GIMG_PIXEL_GRAY8, 1, 8,
      [](uint32_t x, uint32_t y, uint32_t) { return (x + y) % 2 * 255; },
      GSHSCENE_IMAGE_ALPHA_ONLY);
  const GSHSCENE_Resource * faded = image_of(s, 4, 2, GIMG_PIXEL_GRAY8, 1, 8,
      [](uint32_t x, uint32_t, uint32_t) { return x * 85; },
      GSHSCENE_IMAGE_ALPHA_ONLY);

  s.fill(s.box(2, 2, 16, 12), pictured(s, rgb, 2, 2, 4));
  s.fill(s.box(20, 2, 12, 12), pictured(s, rgba8, 20, 2, 4));
  s.fill(s.box(34, 2, 12, 8), pictured(s, gray, 34, 2, 4));
  GSHSCENE_Paint green = rgba(0, 0.5, 0);
  s.fill(s.box(2, 18, 20, 12),
      pictured(s, stencil, 2, 18, 4,
          [&](GSHSCENE_Image_Paint & p) { p.tint = &green; }));
  GSHSCENE_Paint blue = rgba(0, 0, 1);
  s.fill(s.box(26, 18, 16, 8),
      pictured(s, faded, 26, 18, 4,
          [&](GSHSCENE_Image_Paint & p) { p.tint = &blue; }));
  /* A window of the first, and a half as opaque. */
  GSHSCENE_Paint part = pictured(s, rgb, 2, 34, 4, [](GSHSCENE_Image_Paint & p) {
    p.window[0] = 1;
    p.window[1] = 1;
    p.window[2] = 3;
    p.window[3] = 3;
  });
  s.fill(s.box(6, 38, 8, 8), part);
  GSHSCENE_Paint half = pictured(s, rgb, 20, 34, 4);
  half.rgba[3] = 0.5;
  s.fill(s.box(20, 34, 16, 12), half);
  /* Colors stored under their alpha, floats, and twelve bits. */
  GIMG_Pixel_Format under = GIMG_PIXEL_RGBA8;
  under.alpha_form = GIMG_ALPHA_PREMULTIPLIED;
  const GSHSCENE_Resource * stored = image_of(s, 2, 2, under, 4, 8,
      [](uint32_t x, uint32_t, uint32_t c) {
        return c == 3 ? 128u : c == x ? 128u : 0u;
      });
  s.fill(s.box(38, 34, 8, 8), pictured(s, stored, 38, 34, 4));
  GIMG_Pixel_Format twelve = GIMG_PIXEL_GRAY16;
  twelve.bits_per_channel[0] = 12;
  const GSHSCENE_Resource * odd = image_of(s, 3, 1, twelve, 1, 16,
      [](uint32_t x, uint32_t, uint32_t) { return x * 2000; });
  s.fill(s.box(34, 12, 12, 4), pictured(s, odd, 34, 12, 4));
  GIMG_Pixel_Format real = rgb_format();
  real.channel_type = GIMG_CHANNEL_FLOAT;
  for (int i = 0; i < 3; i++) {
    real.bits_per_channel[i] = 32;
  }
  const GSHSCENE_Resource * fine = image_of(s, 2, 1, real, 3, 32,
      [](uint32_t x, uint32_t, uint32_t c) {
        return c == x ? 0x3f800000u : 0x3e800000u;
      });
  s.fill(s.box(38, 44, 8, 4), pictured(s, fine, 38, 44, 4));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  size_t refused = 9;
  const string pdf = write(s.list, &refused);
  EXPECT_EQ(refused, 0u);
  EXPECT_TRUE(has(pdf, "/ImageMask true"));
  EXPECT_TRUE(has(pdf, "/SMask"));
  /* The window's unit square, and colors taken out from under their alpha. */
  EXPECT_TRUE(has(pdf, "2 0 0 -2 1 3 cm"));
  const char red_green[] = "\xff\0\0\0\xff\0\xff\0\0\0\xff\0";
  EXPECT_TRUE(has(pdf, string(red_green, sizeof red_green - 1)));
  dump("images", pdf, draw(s.list));
}

TEST(Write, AnImageInAnotherSpaceIsWrittenInSrgb) {
  Scene s;
  GSHSCENE_Color_Space light = {};
  light.primaries = GCOL_PRIMARIES_SRGB;
  light.transfer = GCOL_TRANSFER_LINEAR;
  /* Half the light is 188 of 255, in gray and in each of three colors.  The
   * gray's primaries are wider, where its neutral is still a neutral. */
  GSHSCENE_Color_Space wide = light;
  wide.primaries = GCOL_PRIMARIES_DISPLAY_P3;
  const GSHSCENE_Resource * gray = image_of(s, 2, 2, GIMG_PIXEL_GRAY8, 1, 8,
      [](uint32_t, uint32_t, uint32_t) { return 128u; },
      0, &wide);
  const GSHSCENE_Resource * rgb = image_of(s, 2, 2, rgb_format(), 3, 8,
      [](uint32_t, uint32_t, uint32_t c) { return c == 0 ? 128u : 0u; },
      0, &light);
  s.fill(s.box(2, 2, 8, 8), pictured(s, gray, 2, 2, 4));
  s.fill(s.box(12, 2, 8, 8), pictured(s, rgb, 12, 2, 4));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  size_t refused = 9;
  const string pdf = write(s.list, &refused);
  EXPECT_EQ(refused, 0u);
  EXPECT_TRUE(has(pdf, string(4, '\xbc')));
  const char red[] = "\xbc\0\0\xbc\0\0";
  EXPECT_TRUE(has(pdf, string(red, sizeof red - 1)));
}

/* The file a sink with `options` makes of `list`. */
string draw_stream(
    const GSHSCENE_List * list, const GPDFSCENE_Write_Options * options) {
  GSHSCENE_Sink * sink = nullptr;
  EXPECT_EQ(gpdfscene_sink_create(
                nullptr, nullptr, WIDTH, HEIGHT, options, &sink),
      GPDFSCENE_OK);
  string out;
  GSHSCENE_Writer stream = {[](void * ctx, const void * b, size_t n) {
                              static_cast<string *>(ctx)->append(
                                  static_cast<const char *>(b), n);
                              return GSHSCENE_OK;
                            },
      &out};
  GSHSCENE_Report * report = nullptr;
  EXPECT_EQ(gshscene_report_create(nullptr, nullptr, &report), GSHSCENE_OK);
  GSHSCENE_Target target = {};
  target.kind = GSHSCENE_TARGET_STREAM;
  target.surface = &stream;
  target.unit = GSHSCENE_UNIT_POINT;
  GSHSCENE_Render_Request request = {};
  request.list = list;
  request.target = &target;
  request.report = report;
  EXPECT_EQ(gshscene_sink_render(sink, &request), GSHSCENE_OK);
  gshscene_report_destroy(report);
  gshscene_sink_destroy(sink);
  return out;
}

TEST(Write, TheCompressionLevelReachesTheFile) {
  Scene s;
  uint32_t x = 1;
  /* Bytes of six values in no order, which more searching packs tighter. */
  std::vector<uint32_t> values(128 * 128);
  for (uint32_t & value : values) {
    x = x * 1103515245u + 12345u;
    value = (x >> 16) % 6 * 40;
  }
  const GSHSCENE_Resource * image = image_of(s, 128, 128, rgb_format(), 3, 8,
      [&](uint32_t c, uint32_t y, uint32_t k) {
        return values[(y * 128 + c + k * 7) % values.size()];
      });
  s.fill(s.box(2, 2, 64, 64), pictured(s, image, 2, 2, 0.5));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);

  /* A writer's file, and a sink's, which the target takes. */
  const auto size = [&](uint32_t level, bool sink) {
    GPDFSCENE_Write_Options options = {};
    options.compression_level = level;
    if (sink) {
      return draw_stream(s.list, &options).size();
    }
    GPDFSCENE_Writer * writer = nullptr;
    EXPECT_EQ(
        gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
    EXPECT_EQ(gpdfscene_writer_add_page(
                  writer, s.list, WIDTH, HEIGHT, 0, nullptr),
        GPDFSCENE_OK);
    string out;
    EXPECT_EQ(
        gpdfscene_writer_save(writer, nullptr, collect, &out), GPDFSCENE_OK);
    gpdfscene_writer_destroy(writer);
    return out.size();
  };
  for (bool sink : {false, true}) {
    EXPECT_EQ(size(6, sink), size(0, sink)) << sink;
    EXPECT_GT(size(1, sink), size(0, sink) + 50) << sink;
  }
  GPDFSCENE_Write_Options bad = {};
  bad.compression_level = 10;
  GPDFSCENE_Writer * writer = nullptr;
  EXPECT_EQ(gpdfscene_writer_create(nullptr, &bad, &writer),
      GPDFSCENE_ERR_INVALID);
}

TEST(Write, AnImageOfGraysIsWrittenInGray) {
  const auto written = [](std::function<uint32_t(uint32_t, uint32_t)> at) {
    Scene s;
    const GSHSCENE_Resource * image = image_of(s, 9, 1, rgb_format(), 3, 8,
        [&](uint32_t x, uint32_t, uint32_t c) { return at(x, c); });
    s.fill(s.box(2, 2, 36, 8), pictured(s, image, 2, 2, 4));
    EXPECT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
    size_t refused = 9;
    return write(s.list, &refused);
  };
  /* Black and white: a bit a sample, each row from a byte. */
  const string two =
      written([](uint32_t x, uint32_t) { return x % 2 ? 0u : 255u; });
  EXPECT_TRUE(has(two, "/BitsPerComponent 1"));
  EXPECT_TRUE(has(two, "/DeviceGray"));
  EXPECT_TRUE(has(two, "stream\n\xaa\x80\n"));
  const string grays = written([](uint32_t x, uint32_t) { return x * 30; });
  EXPECT_TRUE(has(grays, "/BitsPerComponent 8"));
  EXPECT_TRUE(has(grays, "/DeviceGray"));
  EXPECT_TRUE(has(grays, string("\0\x1e\x3c\x5a", 4)));
  /* One channel of one pixel apart is a color. */
  for (uint32_t apart : {1u, 2u}) {
    const string color = written([apart](uint32_t x, uint32_t c) {
      return x == 8 && c == apart ? 1u : 0u;
    });
    EXPECT_TRUE(has(color, "/DeviceRGB")) << apart;
    EXPECT_FALSE(has(color, "/DeviceGray")) << apart;
  }
}

TEST(Write, AnImageContinuedPastItsEdgeIsDrawnAgain) {
  Scene s;
  /* Three by two, each texel its own color, so that a copy turned or placed
   * wrongly shows. */
  const GSHSCENE_Resource * six = image_of(s, 3, 2, GIMG_PIXEL_RGBA8, 4, 8,
      [](uint32_t x, uint32_t y, uint32_t c) {
        return c == 0 ? x * 120 : c == 1 ? y * 255 : c == 2 ? (x + y) * 80 : 255;
      });
  const uint32_t modes[3] = {GSHSCENE_IMAGE_EXTEND_PAD,
      GSHSCENE_IMAGE_EXTEND_REPEAT, GSHSCENE_IMAGE_EXTEND_REFLECT};
  /* Each mode along x and, one over, along y. */
  for (int i = 0; i < 3; i++) {
    s.fill(s.box(1 + 16 * i, 1, 15, 22),
        pictured(s, six, 5 + 16 * i, 6, 3, [&](GSHSCENE_Image_Paint & p) {
          p.extend_x = modes[i];
          p.extend_y = modes[(i + 1) % 3];
        }));
  }
  /* One direction only: nothing above or below the image. */
  s.fill(s.box(1, 26, 20, 12),
      pictured(s, six, 5, 28, 3, [](GSHSCENE_Image_Paint & p) {
        p.extend_x = GSHSCENE_IMAGE_EXTEND_REPEAT;
        p.extend_y = GSHSCENE_IMAGE_EXTEND_NONE;
      }));
  /* A stroke, whose outline reaches past its path. */
  s.stroke(s.path([](GSHGEOM_Path * p) {
    gshgeom_path_move_to(p, P(26, 32));
    gshgeom_path_line_to(p, P(42, 32));
  }), s.style([](GSHSCENE_Stroke_Style & st) { st.width = 10; }),
      pictured(s, six, 30, 30, 3, [](GSHSCENE_Image_Paint & p) {
        p.extend_x = p.extend_y = GSHSCENE_IMAGE_EXTEND_REFLECT;
      }));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  EXPECT_LT(reread(s), 100);

  /* More copies than are written. */
  Scene far;
  const GSHSCENE_Resource * one = image_of(far, 2, 2, GIMG_PIXEL_GRAY8, 1, 8,
      [](uint32_t x, uint32_t, uint32_t) { return x * 255; });
  far.fill(far.box(0, 0, 40, 40),
      pictured(far, one, 0, 0, 0.01, [](GSHSCENE_Image_Paint & p) {
        p.extend_x = p.extend_y = GSHSCENE_IMAGE_EXTEND_REPEAT;
      }));
  ASSERT_EQ(gshscene_list_close(far.list), GSHSCENE_OK);
  size_t refused = 9;
  write(far.list, &refused);
  EXPECT_EQ(refused, 1u);
}

/* A tiling of `tile`, cells `w` by `h` from the origin of `map`. */
GSHSCENE_Paint tiled(Scene & s, const GSHSCENE_Resource * tile, double w,
    double h, const GSHGEOM_Map & map,
    const std::function<void(GSHSCENE_Pattern &)> & set) {
  GSHSCENE_Pattern pattern;
  gshscene_pattern_init(&pattern);
  pattern.tile = tile;
  pattern.w = pattern.x_step = w;
  pattern.h = pattern.y_step = h;
  pattern.map = map;
  if (set) {
    set(pattern);
  }
  const GSHSCENE_Resource * r = nullptr;
  EXPECT_EQ(
      gshscene_store_intern_pattern(s.store, &pattern, &r), GSHSCENE_OK);
  s.held.push_back(r);
  GSHSCENE_Paint paint = {};
  paint.kind = GSHSCENE_PAINT_PATTERN;
  paint.resource = r;
  paint.rgba[3] = 1;
  return paint;
}

TEST(Write, PatternsAreTilingPatterns) {
  Scene s;
  const GSHSCENE_Resource * two = s.picture([](Scene & inner) {
    inner.fill(inner.box(0, 0, 3, 3), rgba(1, 0, 0));
    inner.fill(inner.box(3, 3, 3, 3), rgba(0, 0, 1));
  });
  GSHSCENE_Paint foreground = {};
  foreground.kind = GSHSCENE_PAINT_FOREGROUND;
  foreground.rgba[3] = 1;
  const GSHSCENE_Resource * stripe = s.picture([&](Scene & inner) {
    inner.fill(inner.box(0, 0, 2, 4), foreground);
  });
  s.fill(s.box(2, 2, 18, 14), tiled(s, two, 6, 6, move(2, 2)));
  /* Uncolored, with a space between the cells, and as a whole translucent. */
  GSHSCENE_Paint green = tiled(s, stripe, 4, 4, move(24, 2),
      [](GSHSCENE_Pattern & p) {
        p.x_step = 6;
        p.has_tint = 1;
        p.tint = rgba(0, 0.6, 0);
      });
  s.fill(s.box(24, 2, 20, 14), green);
  green.rgba[3] = 0.5;
  s.fill(s.box(24, 20, 20, 10), green);
  /* In a group, and in a picture drawn twice. */
  s.group(0.8);
  s.fill(s.box(2, 20, 18, 12), tiled(s, two, 6, 6, move(5, 23)));
  s.ungroup();
  const GSHSCENE_Resource * held = s.picture([&](Scene & inner) {
    inner.fill(inner.box(0, 0, 12, 12),
        tiled(inner, inner.picture([](Scene & deeper) {
          deeper.fill(deeper.box(0, 0, 3, 3), rgba(0.5, 0, 0.5));
        }),
            6, 6, move(0, 0)));
  });
  s.place(held, move(2, 36));
  s.place(held, move(20, 36));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  size_t refused = 9;
  const string pdf = write(s.list, &refused);
  EXPECT_EQ(refused, 0u);
  EXPECT_TRUE(has(pdf, "/PatternType 1"));
  EXPECT_TRUE(has(pdf, "/Pattern cs"));
  /* The uncolored tile is written in its tint. */
  EXPECT_TRUE(has(pdf, "0 0.6 0 rg"));
  /* The first is placed from the page's own space: points, y up. */
  EXPECT_TRUE(has(pdf, "/Matrix [1.0 0.0 0.0 -1.0 2.0 78.0]"));
  dump("patterns", pdf, draw(s.list));
}

TEST(Write, ATileThatCannotBeWrittenRefusesItsPattern) {
  Scene s;
  /* A tile with a gradient no shading says. */
  const GSHSCENE_Resource * unsaid = s.picture([](Scene & inner) {
    inner.fill(inner.box(0, 0, 3, 3),
        graded(inner, circles(1, 1, 1, 1, 1, 2),
            {{-2, 1, 0, 0}, {1, 0, 0, 1}}));
    inner.fill(inner.box(3, 0, 3, 3), rgba(0, 0, 0));
  });
  s.fill(s.box(0, 0, 12, 8), tiled(s, unsaid, 6, 6, move(0, 0)));
  s.fill(s.box(20, 0, 12, 8), rgba(0, 1, 0));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  size_t refused = 0;
  const string pdf = write(s.list, &refused);
  EXPECT_EQ(refused, 1u);
  EXPECT_FALSE(has(pdf, "/PatternType"));
  EXPECT_TRUE(has(pdf, "0 1 0 rg"));
}

TEST(Write, PatternsThatRunOneWayOrPastTheirCells) {
  Scene s;
  const GSHSCENE_Resource * two = s.picture([](Scene & inner) {
    inner.fill(inner.box(0, 0, 3, 3), rgba(1, 0, 0));
    inner.fill(inner.box(3, 3, 5, 3), rgba(0, 0, 1));
  });
  const auto set = [](int x, int y, int over) {
    return [=](GSHSCENE_Pattern & p) {
      p.repeat_x = x;
      p.repeat_y = y;
      p.overflow = over;
    };
  };
  s.fill(s.box(1, 1, 20, 18), tiled(s, two, 6, 6, move(3, 3), set(1, 0, 0)));
  s.fill(s.box(24, 1, 20, 18),
      tiled(s, two, 6, 6, move(26, 3), set(0, 1, 0)));
  /* Once, and with what the tile draws past its cell. */
  s.fill(s.box(1, 22, 20, 16),
      tiled(s, two, 6, 6, move(3, 24), set(0, 0, 1)));
  s.fill(s.box(24, 22, 20, 16),
      tiled(s, two, 6, 8, move(24, 22), set(1, 1, 1)));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  EXPECT_LT(reread(s), 100);
}

/* Begin a group under a mask of `picture`, placed by `map`. */
void masked(Scene & s, const GSHSCENE_Resource * picture, uint32_t mode,
    const GSHGEOM_Map & map, double opacity = 1.0,
    const std::function<void(GSHSCENE_Mask &)> & set = nullptr) {
  GSHSCENE_Mask mask = {};
  mask.picture = picture;
  mask.mode = mode;
  if (mode == GSHSCENE_MASK_LUMINANCE) {
    mask.coefficients = GSHSCENE_MASK_COEFF_LUM;
  }
  if (set) {
    set(mask);
  }
  const GSHSCENE_Resource * r = nullptr;
  ASSERT_EQ(gshscene_store_intern_mask(s.store, &mask, &r), GSHSCENE_OK);
  s.held.push_back(r);
  GSHSCENE_Group group = {};
  group.opacity = opacity;
  group.isolation = GSHSCENE_ISOLATION_ISOLATED;
  group.soft_mask = r;
  group.soft_mask_map = map;
  ASSERT_EQ(gshscene_list_group_push(s.list, &group, 0, 0.0), GSHSCENE_OK);
}

TEST(Write, SoftMasksAreSetInTheGraphicsState) {
  Scene s;
  const GSHSCENE_Resource * halves = s.picture([](Scene & inner) {
    inner.fill(inner.box(0, 0, 8, 12), rgba(1, 1, 1));
    inner.fill(inner.box(8, 0, 8, 12), rgba(1, 0, 0, 0.5));
  });
  /* By alpha, and by luminance. */
  masked(s, halves, GSHSCENE_MASK_ALPHA, move(2, 2));
  s.fill(s.box(2, 2, 20, 12), rgba(0, 0, 0.8));
  s.ungroup();
  masked(s, halves, GSHSCENE_MASK_LUMINANCE, move(26, 2));
  s.fill(s.box(26, 2, 20, 12), rgba(0, 0, 0.8));
  s.ungroup();
  /* A backdrop shows where the picture draws nothing. */
  masked(s, halves, GSHSCENE_MASK_LUMINANCE, move(2, 18), 1.0,
      [](GSHSCENE_Mask & m) {
        m.backdrop[0] = m.backdrop[1] = m.backdrop[2] = 0.4;
      });
  s.fill(s.box(2, 18, 20, 12), rgba(0, 0.5, 0));
  s.ungroup();
  /* An exponential transfer, and a table that turns the mask over. */
  masked(s, halves, GSHSCENE_MASK_ALPHA, move(26, 18), 1.0,
      [](GSHSCENE_Mask & m) {
        m.transfer.kind = GSHSCENE_TRANSFER_EXPONENTIAL;
        m.transfer.c1 = 1;
        m.transfer.n = 2;
      });
  s.fill(s.box(26, 18, 20, 12), rgba(0.6, 0, 0));
  s.ungroup();
  static const double turned[2] = {1, 0};
  masked(s, halves, GSHSCENE_MASK_ALPHA, move(2, 34), 1.0,
      [](GSHSCENE_Mask & m) {
        m.transfer.kind = GSHSCENE_TRANSFER_TABLE;
        m.transfer.sample_count = 2;
        m.transfer.samples = turned;
      });
  s.fill(s.box(2, 34, 20, 12), rgba(0.6, 0, 0.6));
  s.ungroup();
  /* A masked group inside another, which is half as opaque. */
  masked(s, halves, GSHSCENE_MASK_ALPHA, move(26, 34), 0.5);
  masked(s, halves, GSHSCENE_MASK_ALPHA, move(30, 34));
  s.fill(s.box(26, 34, 20, 12), rgba(0, 0, 0));
  s.ungroup();
  s.ungroup();
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  size_t refused = 9;
  const string pdf = write(s.list, &refused);
  EXPECT_EQ(refused, 0u);
  EXPECT_TRUE(has(pdf, "/S /Alpha"));
  EXPECT_TRUE(has(pdf, "/S /Luminosity"));
  EXPECT_TRUE(has(pdf, "/BC [0.4 0.4 0.4]"));
  EXPECT_TRUE(has(pdf, "/FunctionType 2"));
  EXPECT_TRUE(has(pdf, "/BitsPerSample 16"));
  /* The mask's picture is placed where the group says. */
  EXPECT_TRUE(has(pdf, "1 0 0 1 26 2 cm"));
  dump("soft-masks", pdf, draw(s.list));
}

TEST(Write, AMaskPdfDoesNotSayTakesItsGroupWithIt) {
  Scene s;
  const GSHSCENE_Resource * plain = s.picture([](Scene & inner) {
    inner.fill(inner.box(0, 0, 8, 8), rgba(1, 1, 1));
  });
  /* Another luminance than PDF's. */
  masked(s, plain, GSHSCENE_MASK_LUMINANCE, move(0, 0), 1.0,
      [](GSHSCENE_Mask & m) { m.coefficients = GSHSCENE_MASK_COEFF_W3C; });
  s.fill(s.box(0, 0, 8, 8), rgba(1, 0, 0));
  s.ungroup();
  s.fill(s.box(10, 0, 8, 8), rgba(0, 1, 0));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  size_t refused = 0;
  const string pdf = write(s.list, &refused);
  EXPECT_EQ(refused, 1u);
  EXPECT_FALSE(has(pdf, "1 0 0 rg"));
  EXPECT_TRUE(has(pdf, "0 1 0 rg"));
}

/* A mesh paint of `points`, with a color for each corner, or a parameter for
 * each and `stops` for a color line. */
GSHSCENE_Paint meshed(Scene & s, uint32_t kind, const std::vector<double> & at,
    const std::vector<GSHSCENE_Paint> & colors,
    const std::vector<double> & params = {},
    const std::vector<GSHSCENE_Gradient_Stop> & stops = {},
    uint32_t premultiplied = 0) {
  GSHSCENE_Mesh mesh = {};
  mesh.kind = kind;
  mesh.element_count = at.size() / 2 / gshscene_mesh_points(kind);
  mesh.points = at.data();
  mesh.colors = colors.empty() ? nullptr : colors.data();
  mesh.params = params.empty() ? nullptr : params.data();
  mesh.stops = stops.empty() ? nullptr : stops.data();
  mesh.stop_count = stops.size();
  mesh.map = identity();
  mesh.premultiplied = premultiplied;
  const GSHSCENE_Resource * r = nullptr;
  EXPECT_EQ(gshscene_store_intern_mesh(s.store, &mesh, &r), GSHSCENE_OK);
  s.held.push_back(r);
  GSHSCENE_Paint paint = {};
  paint.kind = GSHSCENE_PAINT_MESH;
  paint.resource = r;
  paint.rgba[3] = 1;
  return paint;
}

/* A patch over the square of side `side` at `(x, y)`, its sides straight, in
 * a PDF data stream's order, the tensor's four inner points after. */
std::vector<double> square_patch(double x, double y, double side, bool tensor) {
  static const int order[16][2] = {{0, 0}, {0, 1}, {0, 2}, {0, 3}, {1, 3},
      {2, 3}, {3, 3}, {3, 2}, {3, 1}, {3, 0}, {2, 0}, {1, 0}, {1, 1}, {1, 2},
      {2, 2}, {2, 1}};
  std::vector<double> at;
  for (int i = 0; i < (tensor ? 16 : 12); i++) {
    at.push_back(x + side * order[i][0] / 3.0);
    at.push_back(y + side * order[i][1] / 3.0);
  }
  return at;
}

TEST(Write, MeshesAreShadings) {
  Scene s;
  const std::vector<GSHSCENE_Paint> four = {
      rgba(1, 0, 0), rgba(0, 1, 0), rgba(0, 0, 1), rgba(1, 1, 0)};
  s.fill(s.box(2, 2, 20, 20),
      meshed(s, GSHSCENE_MESH_TRIANGLES,
          {2, 2, 22, 2, 2, 22, 22, 2, 22, 22, 2, 22},
          {rgba(1, 0, 0), rgba(0, 1, 0), rgba(0, 0, 1), rgba(0, 1, 0),
              rgba(1, 1, 0), rgba(0, 0, 1)}));
  s.fill(s.box(24, 2, 20, 20),
      meshed(s, GSHSCENE_MESH_COONS, square_patch(24, 2, 20, false), four));
  s.fill(s.box(2, 26, 20, 20),
      meshed(s, GSHSCENE_MESH_TENSOR, square_patch(2, 26, 20, true), four));
  /* A color line that begins and ends inside the parameters' range. */
  GSHSCENE_Gradient_Stop one = {};
  one.offset = 0.25;
  one.color = rgba(0, 0, 0);
  GSHSCENE_Gradient_Stop two = {};
  two.offset = 0.75;
  two.color = rgba(1, 0.5, 0);
  s.fill(s.box(24, 26, 20, 20),
      meshed(s, GSHSCENE_MESH_COONS, square_patch(24, 26, 20, false), {},
          {0, 0, 1, 1}, {one, two}));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  size_t refused = 9;
  const string pdf = write(s.list, &refused);
  EXPECT_EQ(refused, 0u);
  EXPECT_TRUE(has(pdf, "/ShadingType 4"));
  EXPECT_TRUE(has(pdf, "/ShadingType 6"));
  EXPECT_TRUE(has(pdf, "/ShadingType 7"));
  /* The color line runs flat from 0 to its first stop, a quarter along. */
  EXPECT_TRUE(has(pdf, "/Bounds [0.25 0.75]"));
  dump("meshes", pdf, draw(s.list));
}

/* The data of the first shading stream whose dictionary names both. */
string shading_data(const string & pdf, const char * type, const char * space) {
  for (size_t at = pdf.find("stream\n"); at != string::npos;
       at = pdf.find("stream\n", at + 1)) {
    const size_t object = pdf.rfind(" obj\n", at);
    const string dictionary = pdf.substr(object, at - object);
    const size_t end = pdf.find("\nendstream", at);
    if (dictionary.find(type) != string::npos &&
        dictionary.find(space) != string::npos) {
      return pdf.substr(at + 7, end - at - 7);
    }
  }
  return "";
}

TEST(Write, AMeshThatShowsWhatIsUnderItHasASoftMask) {
  Scene s;
  s.fill(s.box(0, 0, 48, 48), rgba(0.2, 0.2, 0.2));
  const std::vector<GSHSCENE_Paint> four = {
      rgba(1, 0, 0), rgba(0, 1, 0, 0.6), rgba(0, 0, 1, 0.2), rgba(1, 1, 0)};
  s.fill(s.box(2, 2, 20, 20),
      meshed(s, GSHSCENE_MESH_TRIANGLES, {2, 2, 22, 2, 2, 22},
          {rgba(1, 0, 0), rgba(0, 1, 0, 0.5), rgba(0, 0, 1, 0)}));
  const GSHSCENE_Paint patch =
      meshed(s, GSHSCENE_MESH_COONS, square_patch(24, 2, 20, false), four);
  s.fill(s.box(24, 2, 20, 20), patch);
  /* The same one again. */
  s.fill(s.box(24, 2, 10, 10), patch);
  GSHSCENE_Gradient_Stop one = {};
  one.color = rgba(0, 0, 0, 0.1);
  GSHSCENE_Gradient_Stop two = {};
  two.offset = 1;
  two.color = rgba(1, 1, 1);
  s.fill(s.box(2, 26, 20, 20),
      meshed(s, GSHSCENE_MESH_TENSOR, square_patch(2, 26, 20, true), {},
          {0, 0, 1, 1}, {one, two}));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  size_t refused = 9;
  const string pdf = write(s.list, &refused);
  EXPECT_EQ(refused, 0u);
  /* Three meshes, each with its mask. */
  EXPECT_EQ(times(pdf, "/ShadingType 4"), 2u);
  EXPECT_EQ(times(pdf, "/ShadingType 6"), 2u);
  EXPECT_EQ(times(pdf, "/ShadingType 7"), 2u);
  EXPECT_EQ(times(pdf, "/DeviceGray"), 6u);
  /* Each of the four fills sets its mask, the one drawn again too. */
  EXPECT_EQ(times(pdf, " gs\n"), 4u);
  /* The triangle's three alphas each follow its vertex's flag and place, and
   * the patch's four end its data. */
  const string triangle = shading_data(pdf, "/ShadingType 4", "/DeviceGray");
  ASSERT_EQ(triangle.size(), 33u);
  EXPECT_EQ(triangle.substr(9, 2), string("\xff\xff", 2));
  EXPECT_EQ(triangle.substr(20, 2), string("\x80\x00", 2));
  EXPECT_EQ(triangle.substr(31, 2), string("\x00\x00", 2));
  const string coons = shading_data(pdf, "/ShadingType 6", "/DeviceGray");
  ASSERT_EQ(coons.size(), 105u);
  EXPECT_EQ(coons.substr(97), string("\xff\xff\x99\x99\x33\x33\xff\xff", 8));
  dump("meshes-soft", pdf, draw(s.list));
}

/* How many pixels of two drawings differ by more than `by` in a channel. */
int differing(const std::vector<uint8_t> & a, const std::vector<uint8_t> & b,
    int by) {
  EXPECT_EQ(a.size(), b.size());
  int count = 0;
  for (size_t i = 0; i + 2 < a.size() && i + 2 < b.size(); i += 3) {
    for (size_t k = i; k < i + 3; k++) {
      if (std::abs(int(a[k]) - int(b[k])) > by) {
        count++;
        break;
      }
    }
  }
  return count;
}

TEST(Write, AMeshWhoseColorsAreWeightedByAlphaIsCutToFollowThem) {
  /* A clear red against solid green and blue: weighted, the red is all but
   * gone between them, which straight colors do not say. */
  const std::vector<GSHSCENE_Paint> three = {
      rgba(1, 0, 0, 0.05), rgba(0, 1, 0, 1), rgba(0, 0, 1, 1)};
  const std::vector<GSHSCENE_Paint> four = {rgba(1, 0, 0, 0.05),
      rgba(0, 1, 0, 1), rgba(0, 0, 1, 1), rgba(1, 1, 0, 0.3)};
  std::vector<double> bent = square_patch(2, 26, 20, true);
  bent[2 * 5] += 6; /* A side and an inner point out of true. */
  bent[2 * 13 + 1] -= 5;
  GSHSCENE_Gradient_Stop one = {};
  one.color = rgba(1, 0, 0, 0.05);
  GSHSCENE_Gradient_Stop two = {};
  two.offset = 1;
  two.color = rgba(0, 0, 1, 1);
  Scene s;
  s.fill(s.box(2, 2, 20, 20),
      meshed(s, GSHSCENE_MESH_TRIANGLES, {2, 2, 22, 2, 2, 22}, three, {}, {},
          1));
  s.fill(s.box(24, 2, 20, 20),
      meshed(s, GSHSCENE_MESH_COONS, square_patch(24, 2, 20, false), four, {},
          {}, 1));
  s.fill(s.box(0, 26, 30, 20),
      meshed(s, GSHSCENE_MESH_TENSOR, bent, four, {}, {}, 1));
  s.fill(s.box(32, 26, 12, 20),
      meshed(s, GSHSCENE_MESH_COONS, square_patch(32, 26, 20, false), {},
          {0, 1, 1, 0}, {one, two}, 1));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  size_t refused = 9;
  const string pdf = write(s.list, &refused);
  EXPECT_EQ(refused, 0u);
  EXPECT_LT(differing(draw(s.list), read_back(pdf), 24), 60);
  /* Where alphas do not differ there is nothing to cut. */
  Scene even;
  even.fill(even.box(0, 0, 8, 8),
      meshed(even, GSHSCENE_MESH_TRIANGLES, {0, 0, 8, 0, 0, 8},
          {rgba(1, 0, 0, 0.5), rgba(0, 1, 0, 0.5), rgba(0, 0, 1, 0.5)}, {},
          {}, 1));
  ASSERT_EQ(gshscene_list_close(even.list), GSHSCENE_OK);
  EXPECT_EQ(shading_data(write(even.list, &refused), "/ShadingType 4",
                "/DeviceRGB")
                .size(),
      45u);
}

TEST(Write, ASoftMaskWrittenIsOneReadBack) {
  Scene s;
  s.fill(s.box(1, 1, 30, 14),
      graded(s, axis(1, 8, 31, 8), {{0, 1, 0, 0}, {1, 0, 0, 1}}, 1.0, 0.5));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  size_t refused = 9;
  const string pdf = write(s.list, &refused);
  EXPECT_EQ(refused, 0u);
  const std::vector<uint8_t> drawn = draw(s.list), read = read_back(pdf);
  EXPECT_EQ(unmatched(drawn, read) + unmatched(read, drawn), 0);
  /* A box as wide as any producer writes, which `sh` fills. */
  const string big = "-4000000.0 -4000000.0 4000000.0 4000000.0";
  ASSERT_TRUE(has(pdf, big));
  string wider = pdf;
  string other = "-90000000 -90000000 90000000 90000000";
  other.resize(big.size(), ' ');
  wider.replace(wider.find(big), big.size(), other);
  EXPECT_EQ(unmatched(drawn, read_back(wider)), 0);
}

TEST(Write, WhatIsNotWrittenIsReported) {
  Scene s;
  GSHSCENE_Gradient gradient;
  memset(&gradient, 0, sizeof gradient);
  gradient.kind = GSHSCENE_GRADIENT_LINEAR;
  gradient.p1[0] = 10;
  gradient.map = identity();
  GSHSCENE_Gradient_Stop stops[2];
  memset(stops, 0, sizeof stops);
  stops[0].color = rgba(0, 0, 0);
  stops[1].offset = 1;
  stops[1].color = rgba(1, 1, 1);
  gradient.stops = stops;
  gradient.stop_count = 2;
  /* Circles that would have to be smaller than nothing. */
  gradient.kind = GSHSCENE_GRADIENT_RADIAL;
  gradient.r0 = 1;
  gradient.p1[0] = 0;
  gradient.r1 = 4;
  stops[0].offset = -1;
  const GSHSCENE_Resource * r = nullptr;
  ASSERT_EQ(
      gshscene_store_intern_gradient(s.store, &gradient, &r), GSHSCENE_OK);
  s.held.push_back(r);
  GSHSCENE_Paint paint;
  memset(&paint, 0, sizeof paint);
  paint.kind = GSHSCENE_PAINT_GRADIENT;
  paint.resource = r;
  s.fill(s.box(0, 0, 10, 10), paint);
  s.fill(s.box(20, 0, 10, 10), rgba(1, 0, 0));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);

  size_t refused = 0;
  const string pdf = write(s.list, &refused);
  EXPECT_EQ(refused, 1u);
  EXPECT_TRUE(has(pdf, "1 0 0 rg"));

  GPDFSCENE_Writer * writer = nullptr;
  ASSERT_EQ(gpdfscene_writer_create(nullptr, nullptr, &writer), GPDFSCENE_OK);
  EXPECT_EQ(gpdfscene_writer_add_page(writer, s.list, WIDTH, HEIGHT,
                GSHSCENE_RENDER_STRICT, nullptr),
      GPDFSCENE_ERR_UNSUPPORTED);
  size_t pages = 9;
  EXPECT_EQ(gpdf_doc_page_count(
                gpdfscene_writer_document(writer), &pages),
      GPDF_OK);
  EXPECT_EQ(pages, 0u);
  gpdfscene_writer_destroy(writer);
}

TEST(Write, ASinkHandsTheFileToTheTargetsStream) {
  Scene s;
  s.fill(s.box(1, 1, 5, 5), rgba(0, 0, 0));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);

  struct Out {
    string bytes;
    GSHSCENE_Result answer = GSHSCENE_OK;
    static GSHSCENE_Result write(void * ctx, const void * b, size_t n) {
      Out * out = static_cast<Out *>(ctx);
      out->bytes.append(static_cast<const char *>(b), n);
      return out->answer;
    }
  } out;
  GSHSCENE_Writer stream = {Out::write, &out};
  GSHSCENE_Sink * sink = nullptr;
  GSHSCENE_Report * report = nullptr;
  GPDFSCENE_Write_Options options = {};
  options.uncompressed = true;
  ASSERT_EQ(gpdfscene_sink_create(
                nullptr, nullptr, 8.5, 11, &options, &sink),
      GPDFSCENE_OK);
  ASSERT_EQ(gshscene_report_create(nullptr, nullptr, &report), GSHSCENE_OK);
  GSHSCENE_Target target = {};
  target.kind = GSHSCENE_TARGET_STREAM;
  target.surface = &stream;
  target.unit = GSHSCENE_UNIT_INCH;
  GSHSCENE_Render_Request request = {};
  request.list = s.list;
  request.target = &target;
  request.report = report;
  EXPECT_EQ(gshscene_sink_render(sink, &request), GSHSCENE_OK);
  EXPECT_EQ(out.bytes.compare(0, 5, "%PDF-"), 0);
  EXPECT_TRUE(has(out.bytes, "612"));
  EXPECT_TRUE(has(out.bytes, "792"));

  const string first = out.bytes;
  out.bytes.clear();
  EXPECT_EQ(gshscene_sink_render(sink, &request), GSHSCENE_OK);
  EXPECT_EQ(out.bytes, first) << "the same list is the same file";

  out.answer = GSHSCENE_ERR_IO;
  EXPECT_EQ(gshscene_sink_render(sink, &request), GSHSCENE_ERR_IO);

  gshscene_report_destroy(report);
  gshscene_sink_destroy(sink);
}

TEST(Write, ArcsDotsPalettesAndEmptyClips) {
  Scene s;
  /* An elliptical arc becomes cubics. */
  s.fill(s.path([](GSHGEOM_Path * p) {
    gshgeom_path_move_to(p, P(40, 20));
    gshgeom_path_arc_center_to(
        p, P(25, 20), 15, 10, 0, GSHGEOM_ANGLE_DEGREES, 0, 360, nullptr);
    gshgeom_path_close(p);
  }), rgba(1, 0, 0));
  /* A round dot, which PDF draws from a line of no length. */
  s.stroke(s.path([](GSHGEOM_Path * p) {
    gshgeom_path_move_to(p, P(70, 20));
    gshgeom_path_line_to(p, P(70, 20));
    gshgeom_path_move_to(p, P(80, 20));
    gshgeom_path_line_to(p, P(95, 20));
  }), s.style([](GSHSCENE_Stroke_Style & st) {
    st.width = 8;
    st.cap = GSHSCENE_STROKE_CAP_ROUND;
  }), rgba(0, 0, 1));
  /* A clip to nothing shows nothing. */
  s.clip(s.path([](GSHGEOM_Path *) {}));
  s.fill(s.box(0, 40, 100, 40), rgba(0, 0, 0));
  s.unclip();
  GSHSCENE_Paint foreground;
  memset(&foreground, 0, sizeof foreground);
  foreground.kind = GSHSCENE_PAINT_FOREGROUND;
  foreground.rgba[3] = 1;
  GSHSCENE_Color color;
  gshscene_color_init(&color);
  color.rgba[1] = 0.6;
  color.rgba[3] = 1;
  ASSERT_EQ(gshscene_list_set_foreground(s.list, &color), GSHSCENE_OK);
  s.fill(s.box(10, 50, 20, 20), foreground);
  const string pdf = check("arcs", s, true);
  EXPECT_TRUE(has(pdf, "0 0.6 0 rg"));
}

TEST(Write, OutsideAlignmentUsesEvenOddAndNonzeroIsRefused) {
  for (int even_odd = 0; even_odd < 2; even_odd++) {
    Scene s;
    s.stroke(s.box(20, 20, 40, 40), s.style([&](GSHSCENE_Stroke_Style & st) {
      st.width = 6;
      st.alignment = GSHSCENE_STROKE_ALIGN_OUTSIDE;
      st.alignment_rule = even_odd ? GSHGEOM_FILL_EVEN_ODD : GSHGEOM_FILL_NONZERO;
    }), rgba(0, 0, 0));
    ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
    size_t refused = 9;
    const string pdf = write(s.list, &refused);
    EXPECT_EQ(refused, even_odd ? 0u : 1u);
    if (even_odd) {
      dump("outside", pdf, draw(s.list));
    }
  }
}

TEST(Write, GroupKindsReachTheFile) {
  Scene s;
  GSHSCENE_Group g;
  memset(&g, 0, sizeof g);
  g.opacity = 1;
  g.isolation = GSHSCENE_ISOLATION_NON_ISOLATED;
  g.knockout = 1;
  ASSERT_EQ(gshscene_list_group_push(s.list, &g, 0, 0), GSHSCENE_OK);
  s.fill(s.box(10, 10, 30, 30), rgba(1, 0, 0, 0.5));
  s.ungroup();
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  const string pdf = write(s.list);
  EXPECT_TRUE(has(pdf, "/I false"));
  EXPECT_TRUE(has(pdf, "/K true"));
}

TEST(Write, EveryAllocationFailureIsReported) {
  Scene s;
  const GSHSCENE_Resource * picture = s.picture([](Scene & inner) {
    inner.group(0.5);
    inner.fill(inner.box(0, 0, 10, 10), rgba(1, 0, 0, 0.5));
    inner.ungroup();
  });
  s.clip(s.box(0, 0, 90, 70));
  s.place(picture, move(5, 5));
  s.place(picture, move(25, 5));
  s.stroke(s.box(40, 40, 20, 20), s.style([](GSHSCENE_Stroke_Style & st) {
    st.width = 3;
    st.alignment = GSHSCENE_STROKE_ALIGN_INSIDE;
    st.cap = GSHSCENE_STROKE_CAP_SQUARE;
  }), rgba(0, 0, 0, 0.5));
  s.unclip();
  Font font;
  font.show(s, {1, 2}, 10, "AB", {0, 1}, 0.5);
  font.show(s, {2, 1}, 40, "cd", {1, 0});
  font.show(s, {3}, 70, nullptr);
  /* A Type 1 program, with glyphs enough for a second font. */
  Font one;
  one.bytes = fonts::type1(300);
  one.load();
  std::vector<uint32_t> many;
  for (uint32_t id = 1; id <= 260; id++) {
    many.push_back(id);
  }
  one.show(s, many, 10, nullptr);
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);

  struct Budget {
    long left;
    static void * take(void * ctx, size_t n) {
      return static_cast<Budget *>(ctx)->left-- > 0 ? malloc(n ? n : 1)
                                                    : nullptr;
    }
    static void * zero(void * ctx, size_t a, size_t b) {
      return static_cast<Budget *>(ctx)->left-- > 0 ? calloc(a ? a : 1, b ? b : 1)
                                                    : nullptr;
    }
    static void * again(void * ctx, void * p, size_t n) {
      return static_cast<Budget *>(ctx)->left-- > 0 ? realloc(p, n ? n : 1)
                                                    : nullptr;
    }
    static void give(void *, void * p) {
      free(p);
    }
  };
  bool done = false;
  for (long limit = 0; !done && limit < 100000; limit++) {
    Budget budget = {limit};
    GPDF_Allocator a = {
        &budget, Budget::take, Budget::zero, Budget::again, Budget::give};
    GPDFSCENE_Writer * writer = nullptr;
    GPDFSCENE_Result result = gpdfscene_writer_create(&a, nullptr, &writer);
    if (result == GPDFSCENE_OK) {
      result = gpdfscene_writer_add_page(
          writer, s.list, WIDTH, HEIGHT, 0, nullptr);
    }
    if (result == GPDFSCENE_OK) {
      string out;
      result = gpdfscene_writer_save(writer, nullptr, collect, &out);
    }
    if (result == GPDFSCENE_OK) {
      done = true;
    } else {
      ASSERT_EQ(result, GPDFSCENE_ERR_OOM) << "at " << limit;
    }
    gpdfscene_writer_destroy(writer);
  }
  EXPECT_TRUE(done);
}

TEST(Write, TextFromAFontIsTextWithItsProgramSubset) {
  Font font;
  Scene s;
  font.show(s, {1, 2}, 10, "AB", {0, 1});
  const string pdf = check("text", s, true);
  EXPECT_TRUE(has(pdf, "/Type0"));
  EXPECT_TRUE(has(pdf, "/CIDFontType2"));
  EXPECT_TRUE(has(pdf, "/FontFile2"));
  EXPECT_TRUE(has(pdf, "<0001> Tj"));
  /* The glyphs are drawn once: no outline is filled as well. */
  EXPECT_FALSE(has(pdf, "\nf\n"));
  EXPECT_FALSE(has(pdf, "ActualText"));
  EXPECT_EQ(said(pdf), U"AB");
}

TEST(Write, AGlyphForSeveralCharactersSaysThemAll) {
  Font font;
  Scene s;
  font.show(s, {3}, 10, "fi", {0});
  const string pdf = check("text-ligature", s, true);
  EXPECT_FALSE(has(pdf, "ActualText"));
  EXPECT_EQ(said(pdf), U"fi");
}

TEST(Write, TextThatIsNotOneClusterToAGlyphIsCarriedWithTheRun) {
  Font font;
  Scene s;
  /* Right to left: the first glyph is the second character. */
  font.show(s, {2, 1}, 10, "\xD7\x90\xD7\x91", {2, 0});
  const string pdf = check("text-reordered", s, true);
  EXPECT_TRUE(has(pdf, "/ActualText <FEFF05D005D1>"));
  EXPECT_EQ(said(pdf), U"\u05D0\u05D1");
}

TEST(Write, TwoGlyphsForOneCharacterAreCarriedWithTheRun) {
  Font font;
  Scene s;
  font.show(s, {1, 2}, 10, "x", {0, 0});
  const string pdf = check("text-two-glyphs", s, true);
  EXPECT_EQ(said(pdf), U"x");

  /* A character past U+FFFF is two units of the string. */
  Scene wide;
  font.show(wide, {1, 2}, 10, "\xF0\x9F\x98\x80", {0, 0});
  const string other = check("text-astral", wide, true);
  EXPECT_TRUE(has(other, "/ActualText <FEFFD83DDE00>"));
  EXPECT_EQ(said(other), U"\U0001F600");
}

TEST(Write, AGlyphThatSaysSomethingElseLaterCarriesIt) {
  Font font;
  Scene s;
  font.show(s, {1}, 10, "p", {0});
  font.show(s, {1}, 40, "q", {0});
  font.show(s, {1}, 70, "p", {0});
  const string pdf = check("text-reused", s, true);
  EXPECT_EQ(times(pdf, "ActualText"), 1u);
  EXPECT_EQ(said(pdf), U"pqp");
}

TEST(Write, GlyphsThatStandForNothingSaySo) {
  Font font;
  Scene s;
  font.show(s, {1}, 10, "", {0});
  const string pdf = check("text-none", s, true);
  EXPECT_TRUE(has(pdf, "/ActualText <FEFF>"));
  EXPECT_EQ(said(pdf), U"");
}

TEST(Write, ARunWithNoTextSaysWhatTheFontsMapSays) {
  Font font;
  Scene s;
  font.show(s, {2, 1}, 10, nullptr);
  const string pdf = check("text-guessed", s, true);
  EXPECT_EQ(said(pdf), U"BA");
}

TEST(Write, AProgramThatCannotBeCutDownGoesInWhole) {
  Font font;
  /* Glyph 2 becomes a composite of a glyph the font does not have. */
  const size_t at = font.bytes.find(
      string("\x00\x01\x01\xf4\x00\x00\x03\xe8\x01\xf4", 10));
  ASSERT_NE(at, string::npos);
  font.bytes.replace(at, 2, "\xff\xff", 2);
  font.bytes.replace(at + 12, 2, "\x03\xe7", 2);
  font.load();
  Scene s;
  font.show(s, {1, 2}, 10, "AB", {0, 1});
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  const string pdf = write(s.list);
  EXPECT_TRUE(has(pdf, "/FontFile2"));
  /* No subset's six letters before the name. */
  EXPECT_TRUE(has(pdf, "/BaseFont /Font"));
  EXPECT_EQ(said(pdf), U"AB");
}

TEST(Write, TextOfOutlinedRunsIsStillThere) {
  /* A run filled even-odd is not written as font text. */
  Font font;
  Scene s;
  font.show(s, {1, 2}, 10, "AB", {0, 1}, 1.0, true);
  font.show(s, {2, 1}, 40, "\xf0\x9f\x98\x80z", {0, 4}, 0.0, true);
  /* A cluster of two glyphs, and one glyph for more than one code. */
  const string long_one(40, 'q');
  font.show(s, {1, 1}, 70, long_one.c_str(), {0, 0}, 1.0, true);
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  const string pdf = write(s.list);
  EXPECT_TRUE(has(pdf, "/Type3"));
  EXPECT_TRUE(has(pdf, "3 Tr"));
  EXPECT_EQ(said(pdf), U"AB\U0001F600z" + std::u32string(40, U'q'));
}

/** The first page of a written file, read and written again. */
string written_again(const string & bytes) {
  GPDF_Source * source = nullptr;
  GPDF_Doc * doc = nullptr;
  GSHSCENE_Store * store = nullptr;
  GSHSCENE_List * list = nullptr;
  GPDFSCENE_Page_Report report = {};
  EXPECT_EQ(gpdf_source_create_memory(
                nullptr, bytes.data(), bytes.size(), &source),
      GPDF_OK);
  EXPECT_EQ(gpdf_doc_load(nullptr, source, nullptr, &doc), GPDF_OK);
  EXPECT_EQ(gshscene_store_create(nullptr, nullptr, &store), GSHSCENE_OK);
  EXPECT_EQ(
      gshscene_list_create(nullptr, nullptr, store, &list), GSHSCENE_OK);
  EXPECT_EQ(gpdfscene_render_page(doc, 0, store, list, nullptr, &report),
      GPDFSCENE_OK);
  EXPECT_EQ(gshscene_list_close(list), GSHSCENE_OK);
  const string out = write(list);
  gshscene_list_destroy(list);
  gshscene_store_destroy(store);
  gpdf_doc_free(doc);
  gpdf_source_destroy(source);
  return out;
}

TEST(Write, TextInTheBlankFontOutlivesAnotherRewrite) {
  Font font;
  Scene s;
  font.show(s, {1, 2}, 10, "AB", {0, 1}, 1.0, true);
  font.show(s, {2, 1}, 30, "\xf0\x9f\x98\x80z", {0, 4}, 0.0, true);
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  const std::u32string expected = U"AB\U0001F600z";
  const string once = write(s.list);
  EXPECT_EQ(said(once), expected);
  const string twice = written_again(once);
  EXPECT_EQ(said(twice), expected);
  EXPECT_EQ(said(written_again(twice)), expected);
}

TEST(Write, ARunWithAGlyphThatCannotBeReadDrawsTheOthers) {
  Font font;
  Scene s;
  /* Filled even-odd, so written as outlines; the middle glyph is none of the
   * font's. */
  font.show(s, {1, 60000, 2}, 10, nullptr, {}, 1.0, true);
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  size_t refused = 0;
  const string pdf = write(s.list, &refused);
  EXPECT_EQ(refused, 1u);
  EXPECT_TRUE(has(pdf, "f*\n"));

  GPDFSCENE_Writer * writer = nullptr;
  ASSERT_EQ(gpdfscene_writer_create(nullptr, nullptr, &writer), GPDFSCENE_OK);
  EXPECT_EQ(gpdfscene_writer_add_page(writer, s.list, WIDTH, HEIGHT,
                GSHSCENE_RENDER_STRICT, nullptr),
      GPDFSCENE_ERR_UNSUPPORTED);
  gpdfscene_writer_destroy(writer);
}

TEST(Write, OneProgramIsOneFontAcrossListsAndPages) {
  Font font;
  Scene one;
  Scene two;
  font.show(one, {1}, 10, "A", {0}, 0.5);
  font.show(two, {2}, 10, "B", {0});
  ASSERT_EQ(gshscene_list_close(one.list), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_close(two.list), GSHSCENE_OK);
  GPDFSCENE_Write_Options plain = {};
  plain.uncompressed = true;
  GPDFSCENE_Writer * writer = nullptr;
  ASSERT_EQ(
      gpdfscene_writer_create(nullptr, &plain, &writer), GPDFSCENE_OK);
  ASSERT_EQ(gpdfscene_writer_add_page(
                writer, one.list, WIDTH, HEIGHT, 0, nullptr),
      GPDFSCENE_OK);
  /* The document is whole when asked for, and may then be added to. */
  ASSERT_NE(gpdfscene_writer_document(writer), nullptr);
  ASSERT_EQ(gpdfscene_writer_add_page(
                writer, two.list, WIDTH, HEIGHT, 0, nullptr),
      GPDFSCENE_OK);
  string out;
  ASSERT_EQ(gpdfscene_writer_save(writer, nullptr, collect, &out),
      GPDFSCENE_OK);
  gpdfscene_writer_destroy(writer);
  EXPECT_EQ(times(out, "/Subtype /Type0"), 1u);
  EXPECT_EQ(times(out, "/FontFile2"), 1u);
  EXPECT_EQ(said(out), U"A");
}

TEST(Write, CompressedIsSmallerAndReadsTheSame) {
  Scene s;
  for (int i = 0; i < 40; i++) {
    s.fill(s.box(i, i, 20, 10), rgba(0, 0, i / 40.0));
  }
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  const string plain = write(s.list);
  const string packed = write(s.list, nullptr, false);
  EXPECT_LT(packed.size(), plain.size());
  EXPECT_EQ(read_back(packed), read_back(plain));
}

TEST(Write, BadArgumentsAreRefused) {
  GPDFSCENE_Writer * writer = nullptr;
  GPDFSCENE_Write_Options options = {};
  options.tolerance = 100;
  EXPECT_EQ(gpdfscene_writer_create(nullptr, &options, &writer),
      GPDFSCENE_ERR_INVALID);
  ASSERT_EQ(gpdfscene_writer_create(nullptr, nullptr, &writer), GPDFSCENE_OK);
  Scene s;
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  EXPECT_EQ(gpdfscene_writer_add_page(writer, s.list, 0, 10, 0, nullptr),
      GPDFSCENE_ERR_INVALID);
  EXPECT_EQ(gpdfscene_writer_add_page(writer, nullptr, 10, 10, 0, nullptr),
      GPDFSCENE_ERR_INVALID);
  EXPECT_EQ(gpdfscene_writer_add_page(writer, s.list, 10, 10, 0, nullptr),
      GPDFSCENE_OK)
      << "an empty list is an empty page";
  gpdfscene_writer_destroy(writer);
}


/* The object the output intent's profile is; 0 for none. */
uint32_t profile_of(GPDFSCENE_Writer * writer) {
  GPDF_Doc * doc = gpdfscene_writer_document(writer);
  const GPDF_Object * catalog = nullptr;
  const GPDF_Object * intents = nullptr;
  const GPDF_Object * intent = nullptr;
  if (gpdf_doc_dictionary_get(
          doc, gpdf_doc_trailer(doc), "Root", &catalog) != GPDF_OK ||
      gpdf_doc_dictionary_get(doc, catalog, "OutputIntents", &intents) !=
          GPDF_OK ||
      !gpdf_array_count(intents) ||
      gpdf_doc_get(doc, gpdf_array_get(intents, 0), &intent) != GPDF_OK) {
    return 0;
  }
  GPDF_Ref ref = {0, 0};
  (void)gpdf_object_reference(
      gpdf_dictionary_find(intent, "DestOutputProfile"), &ref);
  return ref.number;
}

/* A list written with the claim of a standard. */
string write_as(const GSHSCENE_List * list, uint32_t conformance,
    GPDFSCENE_Result saved = GPDFSCENE_OK,
    GPDF_EncryptionMode encryption = GPDF_ENCRYPTION_KEEP) {
  GPDFSCENE_Write_Options options = {};
  options.uncompressed = true;
  options.conformance = conformance;
  GPDFSCENE_Writer * writer = nullptr;
  EXPECT_EQ(
      gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
  EXPECT_EQ(gpdfscene_writer_add_page(
                writer, list, WIDTH, HEIGHT, 0, nullptr),
      GPDFSCENE_OK);
  GPDF_SaveOptions save = {};
  save.structure = GPDF_STRUCTURE_TABLE;
  save.encryption = encryption;
  GPDF_EncryptOptions secret = {};
  save.encrypt = &secret;
  string out;
  EXPECT_EQ(
      gpdfscene_writer_save(writer, &save, collect, &out), saved);
  if (saved == GPDFSCENE_OK) {
    /* A second save says the same: nothing is added to the document again. */
    const uint32_t profile = profile_of(writer);
    string again;
    EXPECT_EQ(
        gpdfscene_writer_save(writer, &save, collect, &again), GPDFSCENE_OK);
    EXPECT_EQ(again, out);
    EXPECT_EQ(profile_of(writer), profile);
  }
  gpdfscene_writer_destroy(writer);
  return out;
}

TEST(Write, APdfaDocumentSaysSoAndSaysWhatItsColorsMean) {
  Scene s;
  const GSHSCENE_Resource * gray = image_of(s, 3, 2, GIMG_PIXEL_GRAY8, 1, 8,
      [](uint32_t x, uint32_t, uint32_t) { return x * 80; });
  s.fill(s.box(2, 2, 12, 8),
      pictured(s, gray, 2, 2, 4, [](GSHSCENE_Image_Paint & p) {
        p.magnify = GSHSCENE_IMAGE_FILTER_LINEAR;
      }));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);

  const string plain = write_as(s.list, GPDFSCENE_CONFORMANCE_NONE);
  EXPECT_FALSE(has(plain, "OutputIntent"));
  EXPECT_FALSE(has(plain, "pdfaid"));
  EXPECT_TRUE(has(plain, "/Interpolate true"));

  for (uint32_t level :
      {GPDFSCENE_CONFORMANCE_PDFA_2B, GPDFSCENE_CONFORMANCE_PDFA_2U}) {
    const string pdf = write_as(s.list, level);
    EXPECT_EQ(occurrences(pdf, "/S /GTS_PDFA1"), 1u);
    EXPECT_TRUE(has(pdf, "/OutputConditionIdentifier (sRGB)"));
    EXPECT_TRUE(has(pdf, "/N 3"));
    EXPECT_TRUE(has(pdf, "acsp"));
    EXPECT_TRUE(has(pdf, ">2</pdfaid:part>"));
    EXPECT_TRUE(has(pdf,
        level == GPDFSCENE_CONFORMANCE_PDFA_2U
            ? ">U</pdfaid:conformance>"
            : ">B</pdfaid:conformance>"));
    EXPECT_FALSE(has(pdf, "/Interpolate true"));
  }
}

/* A list saved at a level, with a structure or not, and a title. */
GPDFSCENE_Result save_at(const GSHSCENE_List * list, uint32_t level,
    bool structured, string * out, const char * language = "en") {
  GPDFSCENE_Write_Options options = {};
  options.uncompressed = true;
  options.conformance = level;
  GPDFSCENE_Writer * writer = nullptr;
  EXPECT_EQ(
      gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
  GPDFSCENE_Element element = {};
  element.type = "P";
  element.parent = GPDFSCENE_NO_PARENT;
  if (structured) {
    EXPECT_EQ(
        gpdfscene_writer_set_structure(writer, &element, 1, language),
        GPDFSCENE_OK);
  }
  EXPECT_EQ(gpdfscene_writer_add_page(
                writer, list, WIDTH, HEIGHT, 0, nullptr),
      GPDFSCENE_OK);
  GPDF_Metadata values = {};
  values.values[GPDF_INFO_TITLE] = "Title";
  EXPECT_EQ(gpdf_doc_set_metadata(gpdfscene_writer_document(writer), &values,
                1u << GPDF_INFO_TITLE),
      GPDF_OK);
  GPDF_SaveOptions save = {};
  save.structure = GPDF_STRUCTURE_TABLE;
  out->clear();
  const GPDFSCENE_Result result =
      gpdfscene_writer_save(writer, &save, collect, out);
  gpdfscene_writer_destroy(writer);
  return result;
}

TEST(Write, EachPdfaLevelClaimsItself) {
  Scene s;
  s.fill(s.box(1, 1, 5, 5), rgba(0, 0, 0));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  const struct {
    uint32_t level;
    const char * part;
    const char * letter;
    bool tagged;
  } all[] = {
      {GPDFSCENE_CONFORMANCE_PDFA_2B, "2", "B", false},
      {GPDFSCENE_CONFORMANCE_PDFA_2U, "2", "U", false},
      {GPDFSCENE_CONFORMANCE_PDFA_2A, "2", "A", true},
      {GPDFSCENE_CONFORMANCE_PDFA_3A, "3", "A", true},
      {GPDFSCENE_CONFORMANCE_PDFA_3B, "3", "B", false},
      {GPDFSCENE_CONFORMANCE_PDFA_3U, "3", "U", false},
      {GPDFSCENE_CONFORMANCE_PDFA_4, "4", nullptr, false},
  };
  for (const auto & one : all) {
    string out;
    ASSERT_EQ(save_at(s.list, one.level, true, &out), GPDFSCENE_OK);
    EXPECT_TRUE(has(out, string(">") + one.part + "</pdfaid:part>"));
    if (one.letter) {
      EXPECT_TRUE(
          has(out, string(">") + one.letter + "</pdfaid:conformance>"));
    }
    else {
      EXPECT_FALSE(has(out, "pdfaid:conformance"));
      EXPECT_TRUE(has(out, ">2020</pdfaid:rev>"));
    }
    /* Part 4 is PDF 2.0, without an information dictionary. */
    const bool four = !one.letter;
    EXPECT_EQ(out.compare(0, 8, "%PDF-2.0") == 0, four);
    EXPECT_EQ(has(out, "/Info "), !four);
    EXPECT_EQ(save_at(s.list, one.level, false, &out),
        one.tagged ? GPDFSCENE_ERR_UNSUPPORTED : GPDFSCENE_OK);
    if (one.tagged) {
      EXPECT_EQ(save_at(s.list, one.level, true, &out, nullptr),
          GPDFSCENE_ERR_UNSUPPORTED);
    }
  }
}

TEST(Write, PdfUaOneIsNotOfPartFour) {
  for (uint32_t part : {1u, 2u}) {
    GPDFSCENE_Write_Options options = {};
    options.accessible = true;
    options.pdfua_part = part;
    options.conformance = GPDFSCENE_CONFORMANCE_PDFA_4;
    GPDFSCENE_Writer * writer = nullptr;
    ASSERT_EQ(
        gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
    string out;
    EXPECT_EQ(gpdfscene_writer_save(writer, nullptr, collect, &out),
        GPDFSCENE_ERR_UNSUPPORTED);
    const char * why = gpdfscene_writer_refusal(writer);
    ASSERT_NE(why, nullptr);
    EXPECT_EQ(has(string(why), "PDF 1.7"), part == 1u);
    gpdfscene_writer_destroy(writer);
  }
}

TEST(Write, LevelAHasNoPrivateUseText) {
  for (const char * text : {"\xEE\x80\x80", "\xF3\xB0\x80\x80"}) {
    Font font;
    Scene s;
    font.show(s, {1}, 10, text, {0});
    ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
    string out;
    EXPECT_EQ(save_at(s.list, GPDFSCENE_CONFORMANCE_PDFA_2A, true, &out),
        GPDFSCENE_ERR_UNSUPPORTED);
    EXPECT_EQ(save_at(s.list, GPDFSCENE_CONFORMANCE_PDFA_2U, true, &out),
        GPDFSCENE_OK);
  }
}

TEST(Write, AMapSaysNoneOfTheCharactersThatAreNone) {
  for (const char * text : {"\xEF\xBB\xBF", "\xEF\xBF\xBE"}) {
    Font font;
    Scene s;
    font.show(s, {1}, 10, text, {0});
    ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
    string out;
    EXPECT_EQ(save_at(s.list, GPDFSCENE_CONFORMANCE_PDFA_4, false, &out),
        GPDFSCENE_OK);
    EXPECT_FALSE(has(out, "<FEFF>\n"));
    EXPECT_FALSE(has(out, "<FFFE>"));
  }
}

TEST(Write, APdfaPageKeepsWithinItsSizes) {
  Scene s;
  s.fill(s.box(0, 0, 1, 1), rgba(0, 0, 0));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  GPDFSCENE_Write_Options options = {};
  options.conformance = GPDFSCENE_CONFORMANCE_PDFA_2B;
  options.unit = GSHSCENE_UNIT_POINT;
  GPDFSCENE_Writer * writer = nullptr;
  ASSERT_EQ(
      gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
  const auto page = [&](double width, double height) {
    return gpdfscene_writer_add_page(
        writer, s.list, width, height, 0, nullptr);
  };
  EXPECT_EQ(page(3, 14400), GPDFSCENE_OK);
  EXPECT_EQ(page(14400, 3), GPDFSCENE_OK);
  EXPECT_EQ(page(2, 100), GPDFSCENE_ERR_LIMIT);
  EXPECT_EQ(page(100, 2), GPDFSCENE_ERR_LIMIT);
  EXPECT_EQ(page(14401, 100), GPDFSCENE_ERR_LIMIT);
  EXPECT_EQ(page(100, 14401), GPDFSCENE_ERR_LIMIT);
  gpdfscene_writer_destroy(writer);
}

TEST(Write, APdfaDocumentIsNotEncrypted) {
  Scene s;
  s.fill(s.box(1, 1, 5, 5), rgba(0, 0, 0));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  write_as(s.list, GPDFSCENE_CONFORMANCE_PDFA_2B, GPDFSCENE_ERR_UNSUPPORTED,
      GPDF_ENCRYPTION_SET);
  GPDFSCENE_Write_Options options = {};
  options.conformance = GPDFSCENE_CONFORMANCE_COUNT;
  GPDFSCENE_Writer * writer = nullptr;
  EXPECT_EQ(gpdfscene_writer_create(nullptr, &options, &writer),
      GPDFSCENE_ERR_INVALID);
}

TEST(Write, PdfaTextNamesNoNotdef) {
  Font font;
  Scene s;
  font.show(s, {0, 1}, 10, "?A", {0, 1});
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  EXPECT_TRUE(has(write_as(s.list, GPDFSCENE_CONFORMANCE_NONE), "<0000"));
  const string pdf = write_as(s.list, GPDFSCENE_CONFORMANCE_PDFA_2B);
  EXPECT_FALSE(has(pdf, "<0000"));
  /* Its outlines are filled, and its text is still there to be found. */
  EXPECT_TRUE(has(pdf, "3 Tr"));
  EXPECT_EQ(said(pdf), U"?A");
}

TEST(Write, LevelURefusesAGlyphThatMapsToNothing) {
  for (const char * text : {"", "\xEF\xBB\xBF"}) {
    Font font;
    Scene s;
    font.show(s, {1}, 10, text, {0});
    ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
    write_as(s.list, GPDFSCENE_CONFORMANCE_PDFA_2B);
    write_as(
        s.list, GPDFSCENE_CONFORMANCE_PDFA_2U, GPDFSCENE_ERR_UNSUPPORTED);
  }
}
/* ---- PDF/A-1 ----------------------------------------------------------- */

/* The rules of `level` that either checker finds broken. */
std::set<string> part_one_broken(const string & bytes, GPDF_CheckLevel level) {
  GPDF_Source * source = nullptr;
  GPDF_Doc * doc = nullptr;
  std::set<string> out;
  EXPECT_EQ(gpdf_source_create_memory(
                nullptr, bytes.data(), bytes.size(), &source),
      GPDF_OK);
  EXPECT_EQ(gpdf_doc_load(nullptr, source, nullptr, &doc), GPDF_OK);
  for (int fonts = 0; fonts < 2; fonts++) {
    GPDF_CheckReport * report = nullptr;
    if (fonts) {
      EXPECT_EQ(
          gpdfscene_check(doc, level, nullptr, &report), GPDFSCENE_OK);
    }
    else {
      EXPECT_EQ(gpdf_check(doc, level, &report), GPDF_OK);
    }
    for (size_t i = 0; i < gpdf_check_finding_count(report); i++) {
      GPDF_CheckFinding f = {};
      EXPECT_EQ(gpdf_check_finding(report, i, &f), GPDF_OK);
      out.insert(string(f.rule->clause) + "-" + std::to_string(f.rule->test));
    }
    gpdf_check_report_destroy(report);
  }
  gpdf_doc_free(doc);
  gpdf_source_destroy(source);
  return out;
}

/* What the writer says in refusing a list at a level; empty if it wrote. */
string refused_at(const GSHSCENE_List * list, uint32_t level,
    string * out = nullptr,
    GPDF_Structure structure = GPDF_STRUCTURE_AUTO) {
  GPDFSCENE_Write_Options options = {};
  options.conformance = level;
  GPDFSCENE_Writer * writer = nullptr;
  EXPECT_EQ(
      gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
  EXPECT_EQ(gpdfscene_writer_add_page(
                writer, list, WIDTH, HEIGHT, 0, nullptr),
      GPDFSCENE_OK);
  GPDF_SaveOptions save = {};
  save.structure = structure;
  string bytes;
  const GPDFSCENE_Result result =
      gpdfscene_writer_save(writer, &save, collect, &bytes);
  const char * why = gpdfscene_writer_refusal(writer);
  EXPECT_EQ(result == GPDFSCENE_OK, why == nullptr);
  const string said = why ? why : "";
  if (out) {
    *out = bytes;
  }
  gpdfscene_writer_destroy(writer);
  return said;
}

TEST(Write, PartOneIsPdf14AndBothCheckersAcceptIt) {
  Font font;
  Scene s;
  const GSHSCENE_Resource * cut = image_of(s, 9, 2, GIMG_PIXEL_RGBA8, 4, 8,
      [](uint32_t x, uint32_t y, uint32_t c) {
        return c == 3 ? (x == 8 || y) * 255u : x * 20;
      });
  s.fill(s.box(2, 2, 18, 4), pictured(s, cut, 2, 2, 2));
  s.fill(s.box(2, 20, 10, 10), rgba(1, 0, 0));
  s.group(1);
  s.fill(s.box(20, 20, 10, 10), rgba(0, 1, 0));
  s.ungroup();
  font.show(s, {1, 2}, 10, "AB", {0, 1});
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);

  string out;
  ASSERT_EQ(refused_at(s.list, GPDFSCENE_CONFORMANCE_PDFA_1B, &out), "");
  EXPECT_EQ(out.substr(0, 8), "%PDF-1.4");
  EXPECT_FALSE(has(out, "/ObjStm"));
  EXPECT_FALSE(has(out, "/XRef"));
  EXPECT_FALSE(has(out, "/Group"));
  EXPECT_FALSE(has(out, "/SMask /"));
  EXPECT_EQ(occurrences(out, "/Mask "), 1u);
  EXPECT_TRUE(has(out, "/ImageMask true"));
  EXPECT_TRUE(has(out, "/CIDSet "));
  EXPECT_EQ(part_one_broken(out, GPDF_CHECK_PDFA_1B), std::set<string>());

  /* The same page under part 2 has a soft mask and no set of CIDs. */
  ASSERT_EQ(refused_at(s.list, GPDFSCENE_CONFORMANCE_PDFA_2B, &out), "");
  EXPECT_TRUE(has(out, "/SMask "));
  EXPECT_FALSE(has(out, "/CIDSet "));

  EXPECT_EQ(save_at(s.list, GPDFSCENE_CONFORMANCE_PDFA_1A, false, &out),
      GPDFSCENE_ERR_UNSUPPORTED);
  ASSERT_EQ(save_at(s.list, GPDFSCENE_CONFORMANCE_PDFA_1A, true, &out),
      GPDFSCENE_OK);
  EXPECT_TRUE(has(out, ">A</pdfaid:conformance>"));
  EXPECT_EQ(part_one_broken(out, GPDF_CHECK_PDFA_1A), std::set<string>());
}

TEST(Write, PartOneHasNoTransparency) {
  const std::vector<std::function<void(Scene &)>> pages = {
      [](Scene & s) { s.fill(s.box(1, 1, 5, 5), rgba(0, 0, 0, 0.5)); },
      [](Scene & s) {
        s.group(0.5);
        s.fill(s.box(1, 1, 5, 5), rgba(0, 0, 0));
        s.ungroup();
      },
      [](Scene & s) {
        s.group(1, GSHSCENE_COMPOSITE_MULTIPLY);
        s.fill(s.box(1, 1, 5, 5), rgba(0, 0, 0));
        s.ungroup();
      },
      [](Scene & s) {
        const GSHSCENE_Resource * half = image_of(s, 2, 1, GIMG_PIXEL_RGBA8,
            4, 8, [](uint32_t, uint32_t, uint32_t) { return 128u; });
        s.fill(s.box(1, 1, 8, 4), pictured(s, half, 1, 1, 4));
      }};
  for (const auto & build : pages) {
    Scene s;
    build(s);
    ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
    EXPECT_EQ(refused_at(s.list, GPDFSCENE_CONFORMANCE_PDFA_1B),
        "PDF/A-1: page 1 uses transparency");
    EXPECT_EQ(refused_at(s.list, GPDFSCENE_CONFORMANCE_PDFA_2B), "");
  }
}

TEST(Write, PartOneKeepsTheLimitsOfPdf14) {
  Scene deep;
  for (int i = 0; i < 30; i++) {
    deep.clip(deep.box(1, 1, 50 - i, 50 - i));
  }
  deep.fill(deep.box(1, 1, 5, 5), rgba(0, 0, 0));
  for (int i = 0; i < 30; i++) {
    deep.unclip();
  }
  ASSERT_EQ(gshscene_list_close(deep.list), GSHSCENE_OK);
  for (uint32_t level : {GPDFSCENE_CONFORMANCE_PDFA_1B,
           GPDFSCENE_CONFORMANCE_PDFA_2B}) {
    EXPECT_EQ(refused_at(deep.list, level),
        "PDF/A: the graphics state is saved more than 28 deep");
  }
  EXPECT_EQ(refused_at(deep.list, GPDFSCENE_CONFORMANCE_PDFA_4), "");

  Scene far;
  far.fill(far.box(1, 1, 40000, 5), rgba(0, 0, 0));
  ASSERT_EQ(gshscene_list_close(far.list), GSHSCENE_OK);
  EXPECT_EQ(refused_at(far.list, GPDFSCENE_CONFORMANCE_PDFA_1B),
      "PDF/A-1: a number beyond 32767");
  EXPECT_EQ(refused_at(far.list, GPDFSCENE_CONFORMANCE_PDFA_2B), "");

  Scene fine;
  const GSHSCENE_Resource * gray = image_of(fine, 2, 1, GIMG_PIXEL_GRAY16, 1,
      16, [](uint32_t x, uint32_t, uint32_t) { return x * 1000; });
  fine.fill(fine.box(1, 1, 8, 4), pictured(fine, gray, 1, 1, 4));
  ASSERT_EQ(gshscene_list_close(fine.list), GSHSCENE_OK);
  EXPECT_EQ(refused_at(fine.list, GPDFSCENE_CONFORMANCE_PDFA_1B),
      "PDF/A-1: an image of more than 8 bits a sample");
  EXPECT_EQ(refused_at(fine.list, GPDFSCENE_CONFORMANCE_PDFA_1B, nullptr,
                GPDF_STRUCTURE_STREAMS),
      "PDF/A-1: object streams are not allowed");
}

TEST(Write, PdfaWithPdfUaPassesPdfa) {
  Font font;
  Scene s;
  font.show(s, {1, 2}, 10, "AB", {0, 1});
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  const std::pair<uint32_t, GPDF_CheckLevel> levels[] = {
      {GPDFSCENE_CONFORMANCE_PDFA_1A, GPDF_CHECK_PDFA_1A},
      {GPDFSCENE_CONFORMANCE_PDFA_2A, GPDF_CHECK_PDFA_2A}};
  for (const auto & level : levels) {
    GPDFSCENE_Write_Options options = {};
    options.conformance = level.first;
    options.accessible = true;
    GPDFSCENE_Writer * writer = nullptr;
    ASSERT_EQ(
        gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
    GPDFSCENE_Element element = {};
    element.type = "P";
    element.parent = GPDFSCENE_NO_PARENT;
    ASSERT_EQ(gpdfscene_writer_set_structure(writer, &element, 1, "en"),
        GPDFSCENE_OK);
    GPDF_Metadata metadata = {};
    metadata.values[GPDF_INFO_TITLE] = "A title";
    ASSERT_EQ(gpdf_doc_set_metadata(gpdfscene_writer_document(writer),
                  &metadata, 1u << GPDF_INFO_TITLE),
        GPDF_OK);
    ASSERT_EQ(gpdfscene_writer_add_page(
                  writer, s.list, WIDTH, HEIGHT, 0, nullptr),
        GPDFSCENE_OK);
    string out;
    ASSERT_EQ(gpdfscene_writer_save(writer, nullptr, collect, &out),
        GPDFSCENE_OK);
    gpdfscene_writer_destroy(writer);
    EXPECT_EQ(part_one_broken(out, level.second), std::set<string>());
    EXPECT_EQ(part_one_broken(out, GPDF_CHECK_PDFUA_1), std::set<string>());
  }
}

/* A bare CFF program of four glyphs, each `glyph`'s charstring, 500 wide. */
string bare_cff(const string & glyph) {
  const auto offset = [](uint32_t v) {
    return string{29, char(v >> 24), char(v >> 16), char(v >> 8), char(v)};
  };
  string strings{0, 4, 1, 1};
  for (int i = 1; i <= 4; i++) {
    strings.push_back(static_cast<char>(1 + i * glyph.size()));
  }
  for (int i = 0; i < 4; i++) {
    strings += glyph;
  }
  string cff{1, 0, 4, 1};
  cff += string{0, 1, 1, 1, 2, 'A'};
  const string top = offset(36) + char(17) + offset(4) +
      offset(36 + strings.size()) + char(18);
  cff += string{0, 1, 1, 1, char(1 + top.size())} + top;
  cff += string{0, 0, 0, 0};
  cff += strings;
  /* The private dictionary: the width of a glyph that states none, 500. */
  return cff + string{28, 1, char(244), 20};
}

/* That program, its glyphs drawing nothing, in the tables of the test TrueType
 * in place of its outlines. */
string cff_flavored() {
  const string cff = bare_cff("\x0e");
  const string whole = fonts::truetype({{3, 1, {{'A', 1}, {'B', 2}}}});
  const auto at = [&](size_t i, int bytes) {
    size_t v = 0;
    for (int k = 0; k < bytes; k++) {
      v = v << 8 | static_cast<unsigned char>(whole[i + k]);
    }
    return v;
  };
  std::vector<std::pair<string, string>> tables = {{"CFF ", cff}};
  for (size_t i = 0; i < at(4, 2); i++) {
    const size_t record = 12 + 16 * i;
    const string tag = whole.substr(record, 4);
    if (tag != "glyf" && tag != "loca") {
      tables.push_back(
          {tag, whole.substr(at(record + 8, 4), at(record + 12, 4))});
    }
  }
  const auto put = [](string & out, size_t v, int bytes) {
    for (int k = bytes; k-- > 0;) {
      out.push_back(static_cast<char>(v >> 8 * k));
    }
  };
  string out = "OTTO", body;
  put(out, tables.size(), 2);
  put(out, 64, 2);
  put(out, 2, 2);
  put(out, tables.size() * 16 - 64, 2);
  for (const auto & table : tables) {
    out += table.first;
    put(out, 0, 4);
    put(out, 12 + 16 * tables.size() + body.size(), 4);
    put(out, table.second.size(), 4);
    body += table.second + string((4 - table.second.size() % 4) % 4, '\0');
  }
  return out + body;
}

TEST(Write, PartOneEmbedsCffBare) {
  Font font;
  font.bytes = cff_flavored();
  font.load();
  Scene s;
  font.show(s, {1, 2}, 10, "AB", {0, 1});
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  EXPECT_TRUE(has(
      write_as(s.list, GPDFSCENE_CONFORMANCE_PDFA_2B), "/Subtype /OpenType"));
  const string one = write_as(s.list, GPDFSCENE_CONFORMANCE_PDFA_1B);
  EXPECT_TRUE(has(one, "/Subtype /CIDFontType0C"));
  EXPECT_FALSE(has(one, "/Subtype /OpenType"));
  EXPECT_TRUE(has(one, "/CIDSet "));
  EXPECT_EQ(part_one_broken(one, GPDF_CHECK_PDFA_1B), std::set<string>());
}

TEST(Write, ABareCffIsEmbeddedWholeAsText) {
  /* A box: 100 100 rmoveto, 300 across, 300 up, 300 back, endchar. */
  Font font;
  font.bytes = bare_cff(fonts::number(100) + fonts::number(100) + "\x15" +
      fonts::number(300) + "\x06" + fonts::number(300) + "\x07" +
      fonts::number(-300) + "\x06\x0e");
  font.load();
  Scene s;
  font.show(s, {1, 2}, 10, "AB", {0, 1});
  const string pdf = check("bare cff", s, true);
  EXPECT_TRUE(has(pdf, "/CIDFontType0C"));
  EXPECT_TRUE(has(pdf, "/FontFile3"));
  EXPECT_TRUE(has(pdf, "<0001> Tj"));
  EXPECT_TRUE(has(pdf, "[500]"));
  EXPECT_FALSE(has(pdf, "\nf\n"));
  EXPECT_EQ(said(pdf), U"AB");
  for (const auto level : {std::pair(GPDFSCENE_CONFORMANCE_PDFA_1B,
                               GPDF_CHECK_PDFA_1B),
           std::pair(GPDFSCENE_CONFORMANCE_PDFA_2B, GPDF_CHECK_PDFA_2B)}) {
    EXPECT_EQ(part_one_broken(write_as(s.list, level.first), level.second),
        std::set<string>());
  }
}

void both_parts_of_pdfa(const GSHSCENE_List * list) {
  for (const auto level : {std::pair(GPDFSCENE_CONFORMANCE_PDFA_1B,
                               GPDF_CHECK_PDFA_1B),
           std::pair(GPDFSCENE_CONFORMANCE_PDFA_2B, GPDF_CHECK_PDFA_2B)}) {
    EXPECT_EQ(part_one_broken(write_as(list, level.first), level.second),
        std::set<string>());
  }
}

TEST(Write, Type1TextIsASimpleFontOverTheWholeProgram) {
  Font font;
  font.bytes = fonts::type1();
  font.load();
  Scene s;
  font.show(s, {1, 2}, 10, "AB", {0, 1});
  const string pdf = check("type 1", s, true);
  EXPECT_TRUE(has(pdf, "/Subtype /Type1"));
  EXPECT_TRUE(has(pdf, "/FontFile "));
  EXPECT_TRUE(has(pdf, "/Length1 "));
  /* The text, the enciphered part and the trailer, each with its length. */
  EXPECT_FALSE(has(pdf, "/Length2 0"));
  EXPECT_FALSE(has(pdf, "/Length3 0"));
  EXPECT_TRUE(has(pdf, "[0 /sq /b]"));
  EXPECT_TRUE(has(pdf, "<00> Tj"));
  EXPECT_TRUE(has(pdf, "<01> Tj"));
  EXPECT_FALSE(has(pdf, "\nf\n"));
  EXPECT_EQ(said(pdf), U"AB");
  /* Part 1 asks a subset, which this may be taken for, to name its glyphs. */
  EXPECT_TRUE(has(write_as(s.list, GPDFSCENE_CONFORMANCE_PDFA_1B), "/CharSet "));
  both_parts_of_pdfa(s.list);
}

TEST(Write, Type1GlyphsPast256GoToAnotherFontOfTheSameProgram) {
  Font font;
  font.bytes = fonts::type1(300);
  font.load();
  Scene s;
  std::vector<uint32_t> ids;
  for (uint32_t id = 1; id <= 300; id++) {
    ids.push_back(id);
  }
  /* The run's own text, one character to a glyph. */
  const string text(ids.size(), 'x');
  std::vector<uint32_t> clusters;
  for (uint32_t i = 0; i < ids.size(); i++) {
    clusters.push_back(i);
  }
  font.show(s, ids, 10, text.c_str(), clusters);
  /* One met before keeps its font and code. */
  font.show(s, {1, 300}, 20, "xx", {0, 1});
  const string pdf = check("type 1 in two", s, true);
  EXPECT_TRUE(has(pdf, "/F0 "));
  EXPECT_TRUE(has(pdf, "/F1048576 "));
  EXPECT_TRUE(has(pdf, "<FF> Tj"));
  EXPECT_EQ(said(pdf), std::u32string(302, U'x'));
  both_parts_of_pdfa(s.list);
}

/* ---- PDF/UA ------------------------------------------------------------ */

constexpr size_t NONE = GPDFSCENE_NO_PARENT;

struct Kind {
  const char * type;
  size_t parent;
};

/* What set_structure says of an accessible document of these types, with what
 * PDF/UA asks of their entries. */
GPDFSCENE_Result accessible_structure(
    const std::vector<Kind> & kinds, const char * language = "en") {
  GPDFSCENE_Write_Options options = {};
  options.accessible = true;
  GPDFSCENE_Writer * writer = nullptr;
  EXPECT_EQ(
      gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
  std::vector<GPDFSCENE_Element> elements;
  for (const Kind & k : kinds) {
    GPDFSCENE_Element e = {};
    e.type = k.type;
    e.parent = k.parent;
    e.scope = strcmp(k.type, "TH") ? GPDFSCENE_SCOPE_NONE
                                   : GPDFSCENE_SCOPE_COLUMN;
    e.alternate = strcmp(k.type, "Figure") ? nullptr : "a picture";
    e.actual_text = strcmp(k.type, "Formula") ? nullptr : "x";
    elements.push_back(e);
  }
  const GPDFSCENE_Result result = gpdfscene_writer_set_structure(
      writer, elements.data(), elements.size(), language);
  gpdfscene_writer_destroy(writer);
  return result;
}

TEST(Write, AnAccessibleStructureIsOneAReaderCanFollow) {
  const auto allowed = [](const std::vector<Kind> & kinds) {
    return accessible_structure(kinds) == GPDFSCENE_OK;
  };
  const std::vector<Kind> whole = {{"Document", NONE}, {"H1", 0}, {"H2", 0},
      {"Sect", 0}, {"H3", 3}, {"H1", 0}, {"H2", 0}, {"Table", 0},
      {"Caption", 7}, {"THead", 7}, {"TR", 9}, {"TH", 10}, {"TH", 10},
      {"TBody", 7}, {"TR", 13}, {"TD", 14}, {"TD", 14}, {"L", 0}, {"LI", 17},
      {"Lbl", 18}, {"LBody", 18}, {"TOC", 0}, {"TOCI", 21}, {"Figure", 0},
      {"Formula", 0}, {"Note", 0}, {"Table", 0}, {"TR", 26}, {"TD", 27}};
  EXPECT_TRUE(allowed(whole));
  EXPECT_EQ(accessible_structure(whole, nullptr), GPDFSCENE_ERR_UNSUPPORTED);
  EXPECT_EQ(accessible_structure(whole, ""), GPDFSCENE_ERR_UNSUPPORTED);
  EXPECT_FALSE(allowed({{"Chapter", NONE}}));
  EXPECT_FALSE(allowed({{"H2", NONE}}));
  EXPECT_FALSE(allowed({{"H1", NONE}, {"H3", NONE}}));
  /* Reading order is the tree's: the H2 under the first child precedes. */
  EXPECT_TRUE(allowed({{"Sect", NONE}, {"H2", 3}, {"H1", 0}, {"Sect", 0},
                          {"H3", 3}}) == false);
  EXPECT_TRUE(allowed(
      {{"Sect", NONE}, {"Sect", 0}, {"H2", 0}, {"H1", 1}}));
  EXPECT_FALSE(allowed({{"H", NONE}, {"H1", NONE}}));
  EXPECT_FALSE(allowed({{"H", NONE}, {"H", NONE}}));
  EXPECT_FALSE(allowed({{"Sect", NONE}, {"H", 0}, {"H", 0}}));
  EXPECT_TRUE(allowed({{"Sect", NONE}, {"Sect", NONE}, {"H", 0}, {"H", 1}}));
  for (const char * stray : {"TR", "TH", "TD", "THead", "LI", "LBody", "TOCI"}) {
    EXPECT_FALSE(allowed({{"Div", NONE}, {stray, 0}})) << stray;
  }
  for (const char * holder : {"Table", "THead", "L", "TOC"}) {
    EXPECT_FALSE(allowed({{holder, NONE}, {"P", 0}})) << holder;
  }
  EXPECT_FALSE(allowed({{"Table", NONE}, {"TR", 0}, {"P", 1}}));
  EXPECT_FALSE(allowed({{"L", NONE}, {"LI", 0}, {"P", 1}}));
  EXPECT_FALSE(allowed({{"Table", NONE}, {"THead", 0}, {"P", 1}}));
  EXPECT_FALSE(allowed({{"Table", NONE}, {"TR", 0}, {"TD", 1}, {"P", 1}}));
  EXPECT_FALSE(allowed({{"Div", NONE}, {"TR", 0}, {"TD", 1}}));
  /* Rows: none empty, all of one length, each table its own. */
  EXPECT_FALSE(allowed({{"Table", NONE}, {"TR", 0}}));
  EXPECT_FALSE(allowed({{"Table", NONE}, {"TR", 0}, {"TD", 1}, {"TR", 0},
      {"TD", 3}, {"TD", 3}}));
  EXPECT_FALSE(allowed({{"Table", NONE}, {"THead", 0}, {"TR", 1}, {"TD", 2},
      {"TBody", 0}, {"TR", 4}, {"TD", 5}, {"TD", 5}}));
}

/* A table: each row's cells as {rows covered, columns covered}. */
using Row = std::vector<std::pair<uint32_t, uint32_t>>;

bool fits(const std::vector<Row> & rows) {
  GPDFSCENE_Write_Options options = {};
  options.accessible = true;
  GPDFSCENE_Writer * writer = nullptr;
  EXPECT_EQ(
      gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
  std::vector<GPDFSCENE_Element> elements(1);
  elements[0].type = "Table";
  elements[0].parent = NONE;
  for (const Row & row : rows) {
    GPDFSCENE_Element tr = {};
    tr.type = "TR";
    tr.parent = 0;
    elements.push_back(tr);
    const size_t at = elements.size() - 1;
    for (const auto & span : row) {
      GPDFSCENE_Element td = {};
      td.type = "TD";
      td.parent = at;
      td.row_span = span.first;
      td.column_span = span.second;
      elements.push_back(td);
    }
  }
  const GPDFSCENE_Result result = gpdfscene_writer_set_structure(
      writer, elements.data(), elements.size(), "en");
  gpdfscene_writer_destroy(writer);
  return result == GPDFSCENE_OK;
}

TEST(Write, ATablesSpannedCellsFillItsRows) {
  EXPECT_TRUE(fits({{{0, 2}}, {{0, 0}, {0, 0}}}));
  EXPECT_TRUE(fits({{{2, 0}, {0, 0}}, {{0, 0}}}));
  EXPECT_TRUE(fits({{{0, 0}, {2, 0}}, {{0, 0}}}));
  EXPECT_TRUE(fits({{{2, 2}}, {}}));
  EXPECT_TRUE(fits({{{1, 1000}}}));
  EXPECT_FALSE(fits({{{1, 1000}, {0, 0}}}));
  EXPECT_FALSE(fits({{{0, 2}}, {{0, 0}}}));
  EXPECT_FALSE(fits({{{0, 0}}, {{0, 2}}}));
  EXPECT_FALSE(fits({{{2, 0}, {0, 0}}}));
  EXPECT_FALSE(fits({{{2, 0}, {0, 0}}, {{0, 0}, {0, 0}}}));
  /* A cell in the middle from above, run into. */
  EXPECT_FALSE(fits({{{0, 0}, {2, 0}, {0, 0}}, {{0, 2}}}));
  EXPECT_TRUE(fits({{{0, 0}, {2, 0}, {0, 0}}, {{0, 0}, {0, 0}}}));
  /* A column left empty before one still taken. */
  EXPECT_FALSE(fits({{{0, 0}, {0, 0}, {2, 0}}, {{0, 0}}}));
  EXPECT_FALSE(fits({{}}));
  /* Over a cell from above, with the row's length right after all. */
  EXPECT_FALSE(fits({{{0, 0}, {2, 0}, {0, 0}}, {{0, 2}, {0, 0}}}));
}

TEST(Write, ACellNamesTheCellsThatHeadIt) {
  Scene s;
  s.fill(s.box(1, 1, 5, 5), rgba(0, 0, 0));
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  /* Table(0) of a head row (1: TH 2, TH 3) and a body (4) of a row (5: TD 6);
   * and another table (7) with a row (8) and a TH (9). */
  const char * types[] = {"Table", "TR", "TH", "TH", "TBody", "TR", "TD",
      "Table", "TR", "TH"};
  const size_t parents[] = {NONE, 0, 1, 1, 0, 4, 5, NONE, 7, 8};
  std::vector<GPDFSCENE_Element> elements(10);
  for (size_t i = 0; i < 10; i++) {
    elements[i].type = types[i];
    elements[i].parent = parents[i];
  }
  const auto set = [&](size_t cell, std::vector<size_t> headers,
                       GPDFSCENE_Writer * writer) {
    std::vector<GPDFSCENE_Element> with = elements;
    with[cell].headers = headers.data();
    with[cell].header_count = headers.size();
    return gpdfscene_writer_set_structure(
        writer, with.data(), with.size(), "en");
  };
  const auto refused = [&](size_t cell, std::vector<size_t> headers) {
    GPDFSCENE_Writer * writer = nullptr;
    EXPECT_EQ(
        gpdfscene_writer_create(nullptr, nullptr, &writer), GPDFSCENE_OK);
    const GPDFSCENE_Result result = set(cell, headers, writer);
    gpdfscene_writer_destroy(writer);
    return result == GPDFSCENE_ERR_INVALID;
  };
  EXPECT_FALSE(refused(6, {2, 3}));
  EXPECT_FALSE(refused(3, {2}));
  EXPECT_TRUE(refused(6, {9}));  /* Of another table. */
  EXPECT_TRUE(refused(6, {6}));  /* Itself. */
  EXPECT_TRUE(refused(2, {2}));
  EXPECT_TRUE(refused(6, {1}));  /* Not a TH. */
  EXPECT_TRUE(refused(6, {10})); /* No element. */
  EXPECT_TRUE(refused(5, {2}));  /* Not a cell. */
  EXPECT_TRUE(refused(6, std::vector<size_t>(GPDFSCENE_MOST_HEADERS + 1, 2)));

  GPDFSCENE_Write_Options options = {};
  options.uncompressed = true;
  GPDFSCENE_Writer * writer = nullptr;
  ASSERT_EQ(
      gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
  ASSERT_EQ(set(6, {3, 2}, writer), GPDFSCENE_OK);
  ASSERT_EQ(gpdfscene_writer_add_page(
                writer, s.list, WIDTH, HEIGHT, 0, nullptr),
      GPDFSCENE_OK);
  GPDF_SaveOptions save = {};
  save.structure = GPDF_STRUCTURE_TABLE;
  string out;
  ASSERT_EQ(
      gpdfscene_writer_save(writer, &save, collect, &out), GPDFSCENE_OK);
  gpdfscene_writer_destroy(writer);
  EXPECT_TRUE(has(out, "/Headers [(elem0000003) (elem0000002)]"));
  EXPECT_EQ(occurrences(out, "/ID (elem000000"), 2u);
  EXPECT_TRUE(has(out, "/IDTree"));
}

TEST(Write, ARefusalSaysWhichRule) {
  GPDFSCENE_Write_Options options = {};
  options.accessible = true;
  GPDFSCENE_Writer * writer = nullptr;
  ASSERT_EQ(
      gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
  EXPECT_EQ(gpdfscene_writer_refusal(writer), nullptr);
  EXPECT_EQ(gpdfscene_writer_refusal(nullptr), nullptr);
  const auto why = [&](std::vector<std::pair<const char *, size_t>> tree,
                       const char * language = "en") {
    std::vector<GPDFSCENE_Element> elements(tree.size());
    for (size_t i = 0; i < tree.size(); i++) {
      elements[i].type = tree[i].first;
      elements[i].parent = tree[i].second;
    }
    EXPECT_EQ(gpdfscene_writer_set_structure(
                  writer, elements.data(), elements.size(), language),
        GPDFSCENE_ERR_UNSUPPORTED);
    const char * said = gpdfscene_writer_refusal(writer);
    return string(said ? said : "");
  };
  EXPECT_TRUE(has(why({{"P", NONE}}, ""), "no language"));
  EXPECT_TRUE(has(why({{"Odd", NONE}}), "standard"));
  EXPECT_TRUE(has(why({{"TR", NONE}}), "not allowed where"));
  EXPECT_TRUE(
      has(why({{"Table", NONE}, {"TR", 0}, {"TH", 1}}), "no scope"));
  EXPECT_TRUE(has(why({{"Figure", NONE}}), "alternate"));
  EXPECT_TRUE(has(why({{"Table", NONE}, {"TR", 0}}), "fill its rows"));
  EXPECT_TRUE(has(why({{"H2", NONE}}), "skipped"));
  EXPECT_TRUE(has(why({{"H", NONE}, {"H", NONE}}), "two H"));
  EXPECT_TRUE(has(why({{"H1", NONE}, {"H", NONE}}), "numbered"));
  /* Or no title. */
  GPDFSCENE_Writer * untitled = nullptr;
  ASSERT_EQ(
      gpdfscene_writer_create(nullptr, &options, &untitled), GPDFSCENE_OK);
  GPDFSCENE_Element element = {};
  element.type = "P";
  element.parent = NONE;
  ASSERT_EQ(gpdfscene_writer_set_structure(untitled, &element, 1, "en"),
      GPDFSCENE_OK);
  string none;
  EXPECT_EQ(gpdfscene_writer_save(untitled, nullptr, collect, &none),
      GPDFSCENE_ERR_UNSUPPORTED);
  EXPECT_TRUE(has(string(gpdfscene_writer_refusal(untitled)), "no title"));
  gpdfscene_writer_destroy(untitled);
  /* A save says why too: here there is no structure. */
  string out;
  EXPECT_EQ(gpdfscene_writer_save(writer, nullptr, collect, &out),
      GPDFSCENE_ERR_UNSUPPORTED);
  EXPECT_TRUE(has(string(gpdfscene_writer_refusal(writer)), "not tagged"));
  gpdfscene_writer_destroy(writer);
}

TEST(Write, AMissingGlyphCanRefuseTheSave) {
  for (int both = 0; both < 4; both++) {
    const bool accessible = both & 1;
    const bool required = both & 2;
    Font font;
    Scene s;
    font.show(s, {0}, 10, "?", {0});
    ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
    GPDFSCENE_Write_Options options = {};
    options.accessible = accessible;
    options.require_glyphs = required;
    GPDFSCENE_Writer * writer = nullptr;
    ASSERT_EQ(
        gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
    GPDFSCENE_Element element = {};
    element.type = "P";
    element.parent = NONE;
    ASSERT_EQ(gpdfscene_writer_set_structure(writer, &element, 1, "en"),
        GPDFSCENE_OK);
    ASSERT_EQ(gpdfscene_writer_add_page(
                  writer, s.list, WIDTH, HEIGHT, 0, nullptr),
        GPDFSCENE_OK);
    GPDF_Metadata values = {};
    values.values[GPDF_INFO_TITLE] = "Title";
    EXPECT_EQ(gpdf_doc_set_metadata(gpdfscene_writer_document(writer),
                  &values, 1u << GPDF_INFO_TITLE),
        GPDF_OK);
    string out;
    EXPECT_EQ(gpdfscene_writer_save(writer, nullptr, collect, &out),
        required ? GPDFSCENE_ERR_UNSUPPORTED : GPDFSCENE_OK);
    if (required) {
      EXPECT_TRUE(
          has(string(gpdfscene_writer_refusal(writer)), "lacks a glyph"));
    }
    gpdfscene_writer_destroy(writer);
  }
}

TEST(Write, AnAccessibleEntryHasWhatAReaderNeeds) {
  GPDFSCENE_Write_Options options = {};
  options.accessible = true;
  GPDFSCENE_Writer * writer = nullptr;
  ASSERT_EQ(
      gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
  GPDFSCENE_Element e = {};
  e.parent = NONE;
  const auto set = [&]() {
    return gpdfscene_writer_set_structure(writer, &e, 1, "en");
  };
  for (const char * type : {"Figure", "Formula"}) {
    e.type = type;
    e.alternate = "";
    e.actual_text = nullptr;
    EXPECT_EQ(set(), GPDFSCENE_ERR_UNSUPPORTED);
  }
  e.type = "P";
  e.scope = GPDFSCENE_SCOPE_ROW;
  EXPECT_EQ(set(), GPDFSCENE_ERR_INVALID);
  e.type = "TH";
  e.scope = GPDFSCENE_SCOPE_COUNT;
  EXPECT_EQ(set(), GPDFSCENE_ERR_INVALID);
  e.scope = GPDFSCENE_SCOPE_NONE;
  e.type = "P";
  e.row_span = 2;
  EXPECT_EQ(set(), GPDFSCENE_ERR_INVALID);
  e.row_span = 0;
  e.column_span = 2;
  EXPECT_EQ(set(), GPDFSCENE_ERR_INVALID);
  e.type = "TD";
  e.column_span = GPDFSCENE_MOST_SPAN + 1;
  EXPECT_EQ(set(), GPDFSCENE_ERR_INVALID);
  e.column_span = 0;
  e.row_span = GPDFSCENE_MOST_SPAN + 1;
  EXPECT_EQ(set(), GPDFSCENE_ERR_INVALID);
  e.row_span = 0;
  GPDFSCENE_Element table[3] = {{}, {}, {}};
  table[0].type = "Table";
  table[0].parent = NONE;
  table[1].type = "TR";
  table[1].parent = 0;
  table[2].type = "TH";
  table[2].parent = 1;
  EXPECT_EQ(gpdfscene_writer_set_structure(writer, table, 3, "en"),
      GPDFSCENE_ERR_UNSUPPORTED);
  gpdfscene_writer_destroy(writer);
}

/* An accessible document of a heading, a link and two notes. */
GPDFSCENE_Result save_accessible(const char * title, bool structured,
    uint32_t permissions, bool encrypted, string * out) {
  Scene s;
  s.fill(s.box(1, 1, 5, 5), rgba(0, 0, 0));
  tagged(s.list, structured ? 1 : 0);
  EXPECT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  GPDFSCENE_Write_Options options = {};
  options.uncompressed = true;
  options.accessible = true;
  GPDFSCENE_Writer * writer = nullptr;
  EXPECT_EQ(
      gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
  GPDFSCENE_Element elements[5] = {{}, {}, {}, {}, {}};
  const char * const types[5] = {"H1", "Link", "Note", "P", "Note"};
  for (int i = 0; i < 5; i++) {
    elements[i].type = types[i];
    elements[i].parent = NONE;
  }
  if (structured) {
    EXPECT_EQ(gpdfscene_writer_set_structure(writer, elements, 5, "en"),
        GPDFSCENE_OK);
  }
  EXPECT_EQ(gpdfscene_writer_add_page(writer, s.list, 100, 100, 0, nullptr),
      GPDFSCENE_OK);
  if (structured) {
    GPDFSCENE_Link link = {};
    link.width = link.height = 5;
    link.uri = "https://example.org/";
    link.element = 2;
    EXPECT_EQ(gpdfscene_writer_add_link(writer, &link),
        GPDFSCENE_ERR_UNSUPPORTED);
    link.description = "";
    EXPECT_EQ(gpdfscene_writer_add_link(writer, &link),
        GPDFSCENE_ERR_UNSUPPORTED);
    link.description = "Elsewhere";
    link.element = 0;
    EXPECT_EQ(gpdfscene_writer_add_link(writer, &link),
        GPDFSCENE_ERR_UNSUPPORTED);
    link.element = 1;
    EXPECT_EQ(gpdfscene_writer_add_link(writer, &link),
        GPDFSCENE_ERR_UNSUPPORTED);
    link.element = 2;
    EXPECT_EQ(gpdfscene_writer_add_link(writer, &link), GPDFSCENE_OK);
  }
  if (title) {
    GPDF_Metadata values = {};
    values.values[GPDF_INFO_TITLE] = title;
    EXPECT_EQ(gpdf_doc_set_metadata(gpdfscene_writer_document(writer), &values,
                  1u << GPDF_INFO_TITLE),
        GPDF_OK);
  }
  GPDF_SaveOptions save = {};
  save.structure = GPDF_STRUCTURE_TABLE;
  GPDF_EncryptOptions secret = {};
  secret.permissions = permissions;
  if (encrypted) {
    save.encryption = GPDF_ENCRYPTION_SET;
    save.encrypt = &secret;
  }
  const GPDFSCENE_Result result =
      gpdfscene_writer_save(writer, &save, collect, out);
  gpdfscene_writer_destroy(writer);
  return result;
}

TEST(Write, AnAccessibleDocumentSaysSoAndShowsItsTitle) {
  string pdf;
  ASSERT_EQ(save_accessible("A title", true, 0, false, &pdf), GPDFSCENE_OK);
  EXPECT_TRUE(has(pdf, ">1</pdfuaid:part>"));
  EXPECT_TRUE(has(pdf, "/DisplayDocTitle true"));
  EXPECT_TRUE(has(pdf, "/Tabs /S"));
  EXPECT_TRUE(has(pdf, "/ID (elem0000002)"));
  EXPECT_TRUE(has(pdf, "/ID (elem0000004)"));
  EXPECT_TRUE(has(pdf, "/IDTree"));
  EXPECT_TRUE(has(pdf, "(elem0000002) "));
  string refused;
  EXPECT_EQ(save_accessible(nullptr, true, 0, false, &refused),
      GPDFSCENE_ERR_UNSUPPORTED);
  EXPECT_EQ(save_accessible("", true, 0, false, &refused),
      GPDFSCENE_ERR_UNSUPPORTED);
  EXPECT_EQ(save_accessible("A title", false, 0, false, &refused),
      GPDFSCENE_ERR_UNSUPPORTED);
  EXPECT_EQ(save_accessible("A title", true, GPDF_PERMIT_PRINT, true,
                &refused),
      GPDFSCENE_ERR_UNSUPPORTED);
  EXPECT_TRUE(refused.empty());
  string locked;
  EXPECT_EQ(save_accessible("A title", true, GPDF_PERMIT_ACCESSIBILITY, true,
                &locked),
      GPDFSCENE_OK);
}

TEST(Write, AnAccessibleHeaderCellSaysWhatItHeads) {
  Scene s;
  s.fill(s.box(1, 1, 5, 5), rgba(0, 0, 0));
  tagged(s.list, 3);
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  const char * const names[] = {"/Scope /Row", "/Scope /Column",
      "/Scope /Both"};
  for (uint32_t scope = GPDFSCENE_SCOPE_ROW; scope < GPDFSCENE_SCOPE_COUNT;
       scope++) {
    GPDFSCENE_Element table[3] = {{}, {}, {}};
    table[0].type = "Table";
    table[0].parent = NONE;
    table[1].type = "TR";
    table[1].parent = 0;
    table[2].type = "TH";
    table[2].parent = 1;
    table[2].scope = scope;
    table[2].column_span = scope == GPDFSCENE_SCOPE_BOTH ? 3 : 0;
    GPDFSCENE_Write_Options options = {};
    options.uncompressed = true;
    GPDFSCENE_Writer * writer = nullptr;
    ASSERT_EQ(
        gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
    ASSERT_EQ(gpdfscene_writer_set_structure(writer, table, 3, nullptr),
        GPDFSCENE_OK);
    ASSERT_EQ(gpdfscene_writer_add_page(
                  writer, s.list, 100, 100, 0, nullptr),
        GPDFSCENE_OK);
    string out;
    ASSERT_EQ(
        gpdfscene_writer_save(writer, nullptr, collect, &out), GPDFSCENE_OK);
    EXPECT_TRUE(has(out, "/O /Table"));
    EXPECT_TRUE(has(out, names[scope - 1]));
    EXPECT_EQ(has(out, "/ColSpan 3"), scope == GPDFSCENE_SCOPE_BOTH);
    EXPECT_FALSE(has(out, "/RowSpan"));
    gpdfscene_writer_destroy(writer);
  }
}

TEST(Write, AnAccessibleGlyphHasText) {
  Font font;
  Scene s;
  font.show(s, {0, 1}, 10, "?A", {0, 1});
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  GPDFSCENE_Write_Options options = {};
  options.uncompressed = true;
  options.accessible = true;
  GPDFSCENE_Writer * writer = nullptr;
  ASSERT_EQ(
      gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
  GPDFSCENE_Element e = {};
  e.type = "P";
  e.parent = NONE;
  ASSERT_EQ(
      gpdfscene_writer_set_structure(writer, &e, 1, "en"), GPDFSCENE_OK);
  ASSERT_EQ(gpdfscene_writer_add_page(
                writer, s.list, WIDTH, HEIGHT, 0, nullptr),
      GPDFSCENE_OK);
  GPDF_Metadata values = {};
  values.values[GPDF_INFO_TITLE] = "t";
  ASSERT_EQ(gpdf_doc_set_metadata(gpdfscene_writer_document(writer), &values,
                1u << GPDF_INFO_TITLE),
      GPDF_OK);
  string out;
  EXPECT_EQ(
      gpdfscene_writer_save(writer, nullptr, collect, &out), GPDFSCENE_OK);
  EXPECT_FALSE(has(out, "<0000"));
  gpdfscene_writer_destroy(writer);
  /* One that stands for no text is refused. */
  Scene silent;
  font.show(silent, {1}, 10, "", {0});
  ASSERT_EQ(gshscene_list_close(silent.list), GSHSCENE_OK);
  ASSERT_EQ(
      gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
  ASSERT_EQ(
      gpdfscene_writer_set_structure(writer, &e, 1, "en"), GPDFSCENE_OK);
  ASSERT_EQ(gpdfscene_writer_add_page(
                writer, silent.list, WIDTH, HEIGHT, 0, nullptr),
      GPDFSCENE_OK);
  ASSERT_EQ(gpdf_doc_set_metadata(gpdfscene_writer_document(writer), &values,
                1u << GPDF_INFO_TITLE),
      GPDF_OK);
  EXPECT_EQ(gpdfscene_writer_save(writer, nullptr, collect, &out),
      GPDFSCENE_ERR_UNSUPPORTED);
  gpdfscene_writer_destroy(writer);
}

/* A tree as {type, parent}, with what both parts of PDF/UA ask of entries. */
struct Tree {
  std::vector<GPDFSCENE_Element> e;
  std::vector<std::vector<size_t>> refs;
  Tree(std::initializer_list<Kind> kinds) {
    for (const Kind & k : kinds) {
      GPDFSCENE_Element x = {};
      x.type = k.type;
      x.parent = k.parent;
      x.scope = strcmp(k.type, "TH") ? GPDFSCENE_SCOPE_NONE
                                     : GPDFSCENE_SCOPE_COLUMN;
      x.alternate = strcmp(k.type, "Figure") ? nullptr : "a picture";
      e.push_back(x);
    }
    refs.resize(e.size());
  }
  Tree & refer(size_t from, size_t to) {
    refs[from].push_back(to);
    e[from].references = refs[from].data();
    e[from].reference_count = refs[from].size();
    return *this;
  }
  Tree & numbered(size_t at, uint32_t how) {
    e[at].numbering = how;
    return *this;
  }
};

GPDFSCENE_Writer * part_two_writer(
    uint32_t conformance = GPDFSCENE_CONFORMANCE_NONE) {
  GPDFSCENE_Write_Options options = {};
  options.uncompressed = true;
  options.accessible = true;
  options.pdfua_part = 2;
  options.conformance = conformance;
  GPDFSCENE_Writer * writer = nullptr;
  EXPECT_EQ(
      gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
  return writer;
}

/* Why PDF/UA-2 refuses a tree; empty where it does not. */
string part_two_says(const Tree & tree, const char * language = "en",
    uint32_t conformance = GPDFSCENE_CONFORMANCE_NONE) {
  GPDFSCENE_Writer * writer = part_two_writer(conformance);
  const GPDFSCENE_Result result = gpdfscene_writer_set_structure(
      writer, tree.e.data(), tree.e.size(), language);
  const char * why = gpdfscene_writer_refusal(writer);
  const string said = result == GPDFSCENE_OK ? "" : why ? why : "no reason";
  EXPECT_EQ(result == GPDFSCENE_OK,
      said.empty());
  if (result != GPDFSCENE_OK) {
    EXPECT_EQ(result, GPDFSCENE_ERR_UNSUPPORTED);
  }
  gpdfscene_writer_destroy(writer);
  return said;
}

TEST(Write, APartOfPdfUaIsOneOfTwo) {
  GPDFSCENE_Write_Options options = {};
  GPDFSCENE_Writer * writer = nullptr;
  options.pdfua_part = 2;
  EXPECT_EQ(gpdfscene_writer_create(nullptr, &options, &writer),
      GPDFSCENE_ERR_INVALID);
  options.accessible = true;
  options.pdfua_part = 3;
  EXPECT_EQ(gpdfscene_writer_create(nullptr, &options, &writer),
      GPDFSCENE_ERR_INVALID);
  options.pdfua_part = 1;
  ASSERT_EQ(
      gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
  /* Part 1, as with 0: a root of any standard type. */
  GPDFSCENE_Element e = {};
  e.type = "P";
  e.parent = NONE;
  EXPECT_EQ(
      gpdfscene_writer_set_structure(writer, &e, 1, "en"), GPDFSCENE_OK);
  gpdfscene_writer_destroy(writer);
}

TEST(Write, PartTwoIsOfPdf2AndOnlyOfPdfAFour) {
  const Tree tree = {{"Document", NONE}};
  EXPECT_EQ(part_two_says(tree, "en", GPDFSCENE_CONFORMANCE_PDFA_4), "");
  for (uint32_t level = GPDFSCENE_CONFORMANCE_PDFA_2B;
       level < GPDFSCENE_CONFORMANCE_PDFA_4; level++) {
    EXPECT_TRUE(has(part_two_says(tree, "en", level), "PDF 1.7")) << level;
  }
}

TEST(Write, PartTwoHasOneDocumentAndTypesWhereTheyMayBe) {
  EXPECT_TRUE(has(part_two_says({{"P", NONE}}), "root"));
  EXPECT_TRUE(has(part_two_says({{"Part", NONE}, {"P", 0}}), "root"));
  EXPECT_TRUE(has(
      part_two_says({{"Document", NONE}, {"Document", NONE}}), "root"));
  EXPECT_TRUE(has(part_two_says({{"Document", NONE}, {"H", 0}}), "H and"));
  EXPECT_TRUE(
      has(part_two_says({{"Document", NONE}, {"Note", 0}}), "H and Note"));
  EXPECT_TRUE(has(
      part_two_says({{"Document", NONE}, {"Chapter", 0}}), "standard"));
  EXPECT_TRUE(
      has(part_two_says({{"Document", NONE}, {"H0", 0}}), "standard"));
  /* Types PDF 2.0 added, and a heading past six. */
  EXPECT_EQ(part_two_says({{"Document", NONE}, {"Title", 0}, {"Aside", 0},
                {"FENote", 0}, {"H1", 0}, {"H2", 0}, {"H3", 0}, {"H4", 0},
                {"H5", 0}, {"H6", 0}, {"H7", 0}, {"Sect", 0}, {"H8", 11},
                {"P", 0}, {"Em", 13}, {"Strong", 13}, {"Sub", 13}}),
      "");
  const char * where = "not allowed where";
  for (const char * stray : {"Span", "Em", "Lbl", "TR", "LI", "TOCI",
           "Caption", "Quote", "Reference", "RB"}) {
    EXPECT_TRUE(
        has(part_two_says({{"Document", NONE}, {stray, 0}}), where))
        << stray;
  }
  EXPECT_TRUE(has(
      part_two_says({{"Document", NONE}, {"P", 0}, {"Div", 1}}), where));
  EXPECT_TRUE(has(
      part_two_says({{"Document", NONE}, {"P", 0}, {"P", 1}}), where));
  /* Part, Div and NonStruct are looked through, however deep. */
  for (const char * through : {"Part", "Div", "NonStruct"}) {
    EXPECT_TRUE(has(
        part_two_says({{"Document", NONE}, {through, 0}, {"Span", 1}}),
        where))
        << through;
    Tree list = {{"Document", NONE}, {"L", 0}, {"LI", 1}, {through, 2},
        {"Lbl", 3}};
    EXPECT_TRUE(has(part_two_says(list), "ListNumbering")) << through;
    /* An LI may hold a Div and a NonStruct, but no Part. */
    EXPECT_EQ(part_two_says(list.numbered(1, GPDFSCENE_NUMBERING_DISC)),
        through == string("Part")
            ? "PDF/UA-2: an element is not allowed where it is"
            : "")
        << through;
    EXPECT_EQ(part_two_says({{"Document", NONE}, {through, 0}, {through, 1},
                  {"P", 2}}),
        "");
  }
  EXPECT_EQ(part_two_says({{"Document", NONE}, {"Table", 0}, {"NonStruct", 1},
                {"TR", 2}, {"TD", 3}}),
      "");
  /* A row looked through is still counted. */
  EXPECT_TRUE(has(part_two_says({{"Document", NONE}, {"Table", 0},
                      {"TR", 1}, {"TD", 2}, {"NonStruct", 1}, {"TR", 4},
                      {"TD", 5}, {"TD", 5}}),
      "fill its rows"));
}

TEST(Write, PartTwoCountsAndOrdersChildren) {
  EXPECT_EQ(part_two_says({{"Document", NONE}, {"Figure", 0}, {"Caption", 1},
                {"P", 1}}),
      "");
  EXPECT_EQ(part_two_says({{"Document", NONE}, {"Figure", 0}, {"P", 1},
                {"Caption", 1}}),
      "");
  EXPECT_TRUE(has(part_two_says({{"Document", NONE}, {"Figure", 0}, {"P", 1},
                      {"Caption", 1}, {"P", 1}}),
      "first nor last"));
  /* What is looked through does not come between. */
  EXPECT_EQ(part_two_says({{"Document", NONE}, {"Figure", 0},
                {"NonStruct", 1}, {"Caption", 1}}),
      "");
  EXPECT_TRUE(has(part_two_says({{"Document", NONE}, {"Figure", 0},
                      {"Caption", 1}, {"Caption", 1}}),
      "two Captions"));
  EXPECT_EQ(part_two_says({{"Document", NONE}, {"Sect", 0}, {"Caption", 1},
                {"Caption", 1}}),
      "");
  for (const char * group : {"THead", "TFoot"}) {
    EXPECT_TRUE(has(part_two_says({{"Document", NONE}, {"Table", 0},
                        {group, 1}, {"TR", 2}, {"TD", 3}, {group, 1},
                        {"TR", 5}, {"TD", 6}}),
        "two THead"))
        << group;
  }
  EXPECT_EQ(part_two_says({{"Document", NONE}, {"H1", 0}, {"Sect", 1}}), "");
  EXPECT_TRUE(has(part_two_says({{"Document", NONE}, {"H1", 0}, {"Sect", 1},
                      {"Sect", 1}}),
      "two Sect"));
  const Tree ruby = {{"Document", NONE}, {"P", 0}, {"Ruby", 1}, {"RB", 2},
      {"RT", 2}, {"Ruby", 1}, {"RB", 5}, {"RP", 5}, {"RT", 5}, {"RP", 5},
      {"Warichu", 1}, {"WP", 10}, {"WT", 10}, {"WP", 10}};
  EXPECT_EQ(part_two_says(ruby), "");
  for (const Tree & wrong : {Tree{{"Document", NONE}, {"P", 0}, {"Ruby", 1}},
           Tree{{"Document", NONE}, {"P", 0}, {"Ruby", 1}, {"RT", 2},
               {"RB", 2}},
           Tree{{"Document", NONE}, {"P", 0}, {"Ruby", 1}, {"RB", 2},
               {"RT", 2}, {"RT", 2}},
           Tree{{"Document", NONE}, {"P", 0}, {"Warichu", 1}, {"WT", 2},
               {"WP", 2}}}) {
    EXPECT_TRUE(has(part_two_says(wrong), "in their order"));
  }
}

TEST(Write, PartTwoAsksWhatEntriesReferToAndListsSay) {
  Tree toc = {{"Document", NONE}, {"H1", 0}, {"TOC", 0}, {"TOCI", 2},
      {"Reference", 3}};
  EXPECT_TRUE(has(part_two_says(toc), "TOCI refers"));
  Tree below = toc;
  EXPECT_EQ(part_two_says(toc.refer(3, 1)), "");
  EXPECT_EQ(part_two_says(below.refer(4, 1)), "");
  Tree list = {{"Document", NONE}, {"L", 0}, {"LI", 1}, {"Lbl", 2},
      {"LBody", 2}};
  EXPECT_TRUE(has(part_two_says(list), "ListNumbering"));
  EXPECT_TRUE(has(part_two_says(list.numbered(1, GPDFSCENE_NUMBERING_NONE)),
      "ListNumbering"));
  EXPECT_EQ(
      part_two_says(list.numbered(1, GPDFSCENE_NUMBERING_UNORDERED)), "");
  EXPECT_EQ(part_two_says({{"Document", NONE}, {"L", 0}, {"LI", 1},
                {"LBody", 2}}),
      "");
}

TEST(Write, PartTwoHasNoPrivateUseTextInTheStructure) {
  const char * const own = "a\xee\x80\x80";
  for (int which = 0; which < 3; which++) {
    Tree tree = {{"Document", NONE}, {"P", 0}};
    (which == 0 ? tree.e[1].alternate
            : which == 1 ? tree.e[1].actual_text
                         : tree.e[1].language) = own;
    EXPECT_TRUE(has(part_two_says(tree), "private use")) << which;
  }
  /* The last of the supplementary planes' too, and the document's. */
  EXPECT_TRUE(has(part_two_says({{"Document", NONE}}, "en-\xf3\xb0\x80\x80"),
      "private use"));
  Tree near = {{"Document", NONE}};
  near.e[0].alternate = "\xed\x9f\xbf\xef\xa4\x80";
  EXPECT_EQ(part_two_says(near), "");
}

TEST(Write, PartTwoLooksThroughEveryElementThatOnlyPasses) {
  Tree list = {{"Document", NONE}, {"L", 0}, {"LI", 1}, {"NonStruct", 2},
      {"NonStruct", 3}, {"Lbl", 4}};
  /* The label is the item's, however far below it. */
  EXPECT_TRUE(has(part_two_says(list), "ListNumbering"));
  EXPECT_EQ(part_two_says(list.numbered(1, GPDFSCENE_NUMBERING_DECIMAL)), "");
}

TEST(Write, WhatAnElementRefersToIsAnotherElement) {
  GPDFSCENE_Writer * writer = part_two_writer();
  Tree tree = {{"Document", NONE}, {"P", 0}};
  const auto set = [&]() {
    return gpdfscene_writer_set_structure(writer, tree.e.data(), 2, "en");
  };
  size_t at = 2;
  tree.e[1].references = &at;
  tree.e[1].reference_count = 1;
  EXPECT_EQ(set(), GPDFSCENE_ERR_INVALID);
  at = 1;
  EXPECT_EQ(set(), GPDFSCENE_ERR_INVALID);
  at = 0;
  tree.e[1].reference_count = GPDFSCENE_MOST_REFERENCES + 1;
  EXPECT_EQ(set(), GPDFSCENE_ERR_INVALID);
  tree.e[1].reference_count = 1;
  tree.e[1].references = nullptr;
  EXPECT_EQ(set(), GPDFSCENE_ERR_INVALID);
  tree.e[1].reference_count = 0;
  tree.e[1].numbering = GPDFSCENE_NUMBERING_DISC;
  EXPECT_EQ(set(), GPDFSCENE_ERR_INVALID);
  tree.e[1].type = "L";
  tree.e[1].numbering = GPDFSCENE_NUMBERING_COUNT;
  EXPECT_EQ(set(), GPDFSCENE_ERR_INVALID);
  tree.e[1].numbering = GPDFSCENE_NUMBERING_LOWER_ALPHA;
  EXPECT_EQ(set(), GPDFSCENE_OK);
  gpdfscene_writer_destroy(writer);
}

/* A page with content tagged to each of `marked`, then `tree` saved under
 * PDF/UA-2; `text` is what each run says it is. */
GPDFSCENE_Result save_part_two(const Tree & tree,
    const std::vector<size_t> & marked, string * out, string * why,
    const char * text = "A", const char * title = "A title",
    uint32_t conformance = GPDFSCENE_CONFORMANCE_NONE) {
  Font font;
  Scene s;
  for (size_t element : marked) {
    font.show(s, {1}, 10, text, {0});
    tagged(s.list, (uint32_t)element + 1);
  }
  EXPECT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  GPDFSCENE_Writer * writer = part_two_writer(conformance);
  EXPECT_EQ(gpdfscene_writer_set_structure(
                writer, tree.e.data(), tree.e.size(), "en"),
      GPDFSCENE_OK)
      << gpdfscene_writer_refusal(writer);
  EXPECT_EQ(gpdfscene_writer_add_page(
                writer, s.list, WIDTH, HEIGHT, 0, nullptr),
      GPDFSCENE_OK);
  GPDF_Metadata values = {};
  values.values[GPDF_INFO_TITLE] = title;
  values.values[GPDF_INFO_AUTHOR] = "Someone";
  EXPECT_EQ(gpdf_doc_set_metadata(gpdfscene_writer_document(writer), &values,
                1u << GPDF_INFO_TITLE | 1u << GPDF_INFO_AUTHOR),
      GPDF_OK);
  const GPDFSCENE_Result result =
      gpdfscene_writer_save(writer, nullptr, collect, out);
  const char * said = gpdfscene_writer_refusal(writer);
  *why = said ? said : "";
  gpdfscene_writer_destroy(writer);
  return result;
}

TEST(Write, PartTwoHasContentOnlyWhereElementsHoldIt) {
  string out, why;
  const auto refused = [&](const Tree & tree,
                           const std::vector<size_t> & marked) {
    out.clear();
    return save_part_two(tree, marked, &out, &why) ==
        GPDFSCENE_ERR_UNSUPPORTED && out.empty();
  };
  for (const char * type : {"Sect", "Art", "TOC", "L", "Table"}) {
    Tree tree = {{"Document", NONE}, {type, 0}, {"TR", 1}, {"TD", 2}};
    if (strcmp(type, "Table")) {
      tree = {{"Document", NONE}, {type, 0}};
    }
    EXPECT_TRUE(refused(tree, {1})) << type;
    EXPECT_TRUE(has(why, "holds none")) << type;
  }
  EXPECT_TRUE(refused({{"Document", NONE}}, {0}));
  EXPECT_TRUE(refused({{"Document", NONE}, {"Div", 0}}, {1}));
  EXPECT_TRUE(refused({{"Document", NONE}, {"Part", 0}, {"NonStruct", 1}},
      {2}));
  EXPECT_TRUE(refused({{"Document", NONE}, {"L", 0}, {"LI", 1}}, {2}));
  EXPECT_TRUE(has(why, "holds none"));
  /* A note or link with content of its own groups nothing. */
  const Tree note = {{"Document", NONE}, {"FENote", 0}, {"Caption", 1}};
  EXPECT_TRUE(refused(note, {1}));
  EXPECT_TRUE(has(why, "grouping"));
  EXPECT_FALSE(refused(note, {2}));
  EXPECT_TRUE(refused({{"Document", NONE}, {"Link", 0}, {"P", 1}},
      {1, 2}));
  EXPECT_TRUE(refused({{"Document", NONE}, {"Link", 0}, {"NonStruct", 1},
                          {"P", 1}},
      {2}));
  EXPECT_TRUE(refused({{"Document", NONE}, {"P", 0}, {"Reference", 1},
                          {"Part", 2}, {"H1", 3}},
      {2}));
  EXPECT_FALSE(refused({{"Document", NONE}, {"Link", 0}, {"P", 1}}, {2}));
  EXPECT_FALSE(
      refused({{"Document", NONE}, {"Link", 0}, {"Span", 1}}, {1, 2}));
  /* Through a Div, content is its parent's, which may hold it. */
  EXPECT_FALSE(refused(
      {{"Document", NONE}, {"Figure", 0}, {"Div", 1}}, {2}));
}

TEST(Write, PartTwoCountsAnAnnotationAsContent) {
  /* A link whose only content is its annotation groups nothing either. */
  const Tree tree = {{"Document", NONE}, {"Link", 0}, {"P", 1}};
  Font font;
  Scene s;
  font.show(s, {1}, 10, "A", {0});
  tagged(s.list, 3);
  EXPECT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  GPDFSCENE_Writer * writer = part_two_writer();
  EXPECT_EQ(gpdfscene_writer_set_structure(
                writer, tree.e.data(), tree.e.size(), "en"),
      GPDFSCENE_OK);
  EXPECT_EQ(gpdfscene_writer_add_page(
                writer, s.list, WIDTH, HEIGHT, 0, nullptr),
      GPDFSCENE_OK);
  GPDFSCENE_Link link = {};
  link.width = link.height = 5;
  link.element = 2;
  link.uri = "https://example.org/";
  link.description = "Elsewhere";
  EXPECT_EQ(gpdfscene_writer_add_link(writer, &link), GPDFSCENE_OK);
  GPDF_Metadata values = {};
  values.values[GPDF_INFO_TITLE] = "t";
  EXPECT_EQ(gpdf_doc_set_metadata(gpdfscene_writer_document(writer), &values,
                1u << GPDF_INFO_TITLE),
      GPDF_OK);
  string out;
  EXPECT_EQ(gpdfscene_writer_save(writer, nullptr, collect, &out),
      GPDFSCENE_ERR_UNSUPPORTED);
  const char * why = gpdfscene_writer_refusal(writer);
  EXPECT_TRUE(why && has(why, "grouping"));
  gpdfscene_writer_destroy(writer);
}

TEST(Write, PartTwoHasNoPrivateUseTextOnAPageOrInTheTitle) {
  const Tree tree = {{"Document", NONE}, {"P", 0}};
  string out, why;
  EXPECT_EQ(save_part_two(tree, {1}, &out, &why), GPDFSCENE_OK) << why;
  EXPECT_EQ(save_part_two(tree, {1}, &out, &why, "\xee\x80\x80"),
      GPDFSCENE_ERR_UNSUPPORTED);
  EXPECT_TRUE(has(why, "private use"));
  /* Two characters for a glyph are carried with the run, not the font. */
  EXPECT_EQ(save_part_two(tree, {1}, &out, &why, "A\xee\x80\x80"),
      GPDFSCENE_ERR_UNSUPPORTED);
  EXPECT_TRUE(has(why, "private use"));
  EXPECT_EQ(save_part_two(tree, {1}, &out, &why, "A", "T\xee\x80\x80"),
      GPDFSCENE_ERR_UNSUPPORTED);
  EXPECT_TRUE(has(why, "title"));
  /* A glyph that says something else the second time says it on the run
   * alone: the font keeps what it said first. */
  Font font;
  Scene s;
  for (const char * text : {"A", "\xee\x80\x80"}) {
    font.show(s, {1}, 10, text, {0});
    tagged(s.list, 2);
  }
  EXPECT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  GPDFSCENE_Writer * writer = part_two_writer();
  EXPECT_EQ(gpdfscene_writer_set_structure(
                writer, tree.e.data(), tree.e.size(), "en"),
      GPDFSCENE_OK);
  EXPECT_EQ(gpdfscene_writer_add_page(
                writer, s.list, WIDTH, HEIGHT, 0, nullptr),
      GPDFSCENE_OK);
  GPDF_Metadata values = {};
  values.values[GPDF_INFO_TITLE] = "t";
  EXPECT_EQ(gpdf_doc_set_metadata(gpdfscene_writer_document(writer), &values,
                1u << GPDF_INFO_TITLE),
      GPDF_OK);
  out.clear();
  EXPECT_EQ(gpdfscene_writer_save(writer, nullptr, collect, &out),
      GPDFSCENE_ERR_UNSUPPORTED);
  const char * said = gpdfscene_writer_refusal(writer);
  EXPECT_TRUE(said && has(said, "private use"));
  gpdfscene_writer_destroy(writer);
}

TEST(Write, APartTwoDocumentIsOfPdf2) {
  Tree tree = {{"Document", NONE}, {"H1", 0}, {"TOC", 0}, {"TOCI", 2},
      {"Reference", 3}, {"P", 0}, {"Reference", 5}, {"FENote", 0}, {"L", 0},
      {"LI", 8}, {"Lbl", 9}, {"LBody", 9}, {"FENote", 0}, {"Span", 5}};
  tree.refer(3, 1).refer(6, 7).refer(12, 13).refer(7, 6).numbered(
      8, GPDFSCENE_NUMBERING_DECIMAL);
  for (uint32_t level : {GPDFSCENE_CONFORMANCE_NONE,
           GPDFSCENE_CONFORMANCE_PDFA_4}) {
    string out, why;
    ASSERT_EQ(save_part_two(tree, {1, 4, 5, 6, 7, 10, 11, 12, 13}, &out, &why,
                  "A", "A title", level),
        GPDFSCENE_OK)
        << why;
    EXPECT_EQ(out.compare(0, 8, "%PDF-2.0"), 0);
    EXPECT_TRUE(has(out, "/Version /2.0"));
    EXPECT_TRUE(has(out, ">2</pdfuaid:part>"));
    EXPECT_TRUE(has(out, "pdfuaid:rev"));
    EXPECT_FALSE(has(out, "/Info "));
    EXPECT_TRUE(has(out, "/Namespaces ["));
    EXPECT_EQ(occurrences(out, "(http://iso.org/pdf2/ssn)"), 1u);
    /* Every element but TOC, TOCI and the References names the namespace. */
    EXPECT_EQ(occurrences(out, "/NS "), 1u + 14u - 4u);
    EXPECT_TRUE(has(out, "/ListNumbering /Decimal"));
    /* The TOCI's one way; a note's both ways, said once or twice. */
    EXPECT_EQ(occurrences(out, "/Ref ["), 5u);
    for (size_t at = out.find("/Ref ["); at != string::npos;
         at = out.find("/Ref [", at + 1)) {
      const string array = out.substr(at, out.find(']', at) - at);
      EXPECT_EQ(occurrences(array, " 0 R"), 1u) << array;
    }
    GPDF_Source * source = nullptr;
    GPDF_Doc * doc = nullptr;
    GPDF_CheckReport * report = nullptr;
    ASSERT_EQ(gpdf_source_create_memory(
                  nullptr, out.data(), out.size(), &source),
        GPDF_OK);
    ASSERT_EQ(gpdf_doc_load(nullptr, source, nullptr, &doc), GPDF_OK);
    ASSERT_EQ(gpdfscene_check(doc, GPDF_CHECK_PDFUA_2, nullptr, &report),
        GPDFSCENE_OK);
    EXPECT_EQ(gpdf_check_finding_count(report), 0u);
    gpdf_check_report_destroy(report);
    gpdf_doc_free(doc);
    gpdf_source_destroy(source);
  }
}

/* A writer of one tagged page: a Document, a heading, and a paragraph with two
 * links, one of them with alternate text. */
struct Linked {
  Tree tree = {{"Document", NONE}, {"H1", 0}, {"P", 0}, {"Link", 2},
      {"Link", 2}};
  GPDFSCENE_Writer * writer = part_two_writer();
  Linked() {
    tree.e[4].alternate = "Said";
    Scene s;
    s.fill(s.box(1, 1, 5, 5), rgba(0, 0, 0));
    tagged(s.list, 2);
    EXPECT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
    EXPECT_EQ(gpdfscene_writer_set_structure(
                  writer, tree.e.data(), tree.e.size(), "en"),
        GPDFSCENE_OK);
    EXPECT_EQ(
        gpdfscene_writer_add_page(writer, s.list, 100, 100, 0, nullptr),
        GPDFSCENE_OK);
    GPDF_Metadata values = {};
    values.values[GPDF_INFO_TITLE] = "t";
    EXPECT_EQ(gpdf_doc_set_metadata(gpdfscene_writer_document(writer),
                  &values, 1u << GPDF_INFO_TITLE),
        GPDF_OK);
  }
  ~Linked() {
    gpdfscene_writer_destroy(writer);
  }
  string why() const {
    const char * said = gpdfscene_writer_refusal(writer);
    return said ? said : "";
  }
  string save() {
    string out;
    EXPECT_EQ(gpdfscene_writer_save(writer, nullptr, collect, &out),
        GPDFSCENE_OK)
        << why();
    return out;
  }
};

TEST(Write, APartTwoLinkSaysWhichElementItGoesTo) {
  Linked d;
  GPDFSCENE_Link link = {};
  link.width = link.height = 5;
  link.element = 4;
  link.description = "To the heading";
  EXPECT_EQ(gpdfscene_writer_add_link(d.writer, &link),
      GPDFSCENE_ERR_UNSUPPORTED);
  EXPECT_TRUE(has(d.why(), "names no element"));
  link.to_element = 6;
  EXPECT_EQ(
      gpdfscene_writer_add_link(d.writer, &link), GPDFSCENE_ERR_INVALID);
  link.to_element = 2;
  link.uri = "https://example.org/";
  EXPECT_EQ(
      gpdfscene_writer_add_link(d.writer, &link), GPDFSCENE_ERR_INVALID);
  link.uri = nullptr;
  link.to_name = "n";
  EXPECT_EQ(
      gpdfscene_writer_add_link(d.writer, &link), GPDFSCENE_ERR_INVALID);
  link.to_name = nullptr;
  link.element = 5;
  EXPECT_EQ(gpdfscene_writer_add_link(d.writer, &link),
      GPDFSCENE_ERR_UNSUPPORTED);
  EXPECT_TRUE(has(d.why(), "alternate text"));
  link.element = 4;
  link.description = "\xee\x80\x80";
  EXPECT_EQ(gpdfscene_writer_add_link(d.writer, &link),
      GPDFSCENE_ERR_UNSUPPORTED);
  EXPECT_TRUE(has(d.why(), "private use"));
  link.description = "To the heading";
  EXPECT_EQ(gpdfscene_writer_add_link(d.writer, &link), GPDFSCENE_OK);
  EXPECT_EQ(d.why(), "");
  link.element = 5;
  link.to_element = 0;
  link.uri = "https://example.org/";
  link.description = "Said";
  EXPECT_EQ(gpdfscene_writer_add_link(d.writer, &link), GPDFSCENE_OK);
  const string out = d.save();
  EXPECT_EQ(occurrences(out, "/SD ["), 1u);
  EXPECT_TRUE(has(out, "/S /GoTo"));
  EXPECT_FALSE(has(out, "about:blank"));
  EXPECT_FALSE(has(out, "/Dest"));
}

TEST(Write, APartTwoOutlineAndNameSayWhichElement) {
  {
    Linked d;
    GPDFSCENE_Outline_Item item = {"One", 0, 0, 0, 0};
    EXPECT_EQ(gpdfscene_writer_set_outline(d.writer, &item, 1),
        GPDFSCENE_ERR_UNSUPPORTED);
    EXPECT_TRUE(has(d.why(), "names no element"));
    item.element = 6;
    EXPECT_EQ(gpdfscene_writer_set_outline(d.writer, &item, 1),
        GPDFSCENE_ERR_INVALID);
    EXPECT_EQ(d.why(), "");
    item.element = 2;
    item.title = "\xee\x80\x80";
    EXPECT_EQ(gpdfscene_writer_set_outline(d.writer, &item, 1),
        GPDFSCENE_ERR_UNSUPPORTED);
    EXPECT_TRUE(has(d.why(), "private use"));
    item.title = "One";
    EXPECT_EQ(
        gpdfscene_writer_set_outline(d.writer, &item, 1), GPDFSCENE_OK);
    const string out = d.save();
    EXPECT_EQ(occurrences(out, "/SD ["), 1u);
    EXPECT_TRUE(has(out, "/S /GoTo"));
    EXPECT_FALSE(has(out, "/Dest"));
  }
  Linked d;
  GPDFSCENE_Destination_Name name = {"top", 0, 0, 0, 0};
  EXPECT_EQ(gpdfscene_writer_set_destinations(d.writer, &name, 1),
      GPDFSCENE_ERR_UNSUPPORTED);
  EXPECT_TRUE(has(d.why(), "names no element"));
  name.element = 6;
  EXPECT_EQ(gpdfscene_writer_set_destinations(d.writer, &name, 1),
      GPDFSCENE_ERR_INVALID);
  name.element = 2;
  EXPECT_EQ(
      gpdfscene_writer_set_destinations(d.writer, &name, 1), GPDFSCENE_OK);
  GPDFSCENE_Link link = {};
  link.width = link.height = 5;
  link.element = 4;
  link.description = "Up";
  link.to_name = "top";
  EXPECT_EQ(gpdfscene_writer_add_link(d.writer, &link), GPDFSCENE_OK);
  const string out = d.save();
  EXPECT_EQ(occurrences(out, "/SD ["), 1u);
  EXPECT_TRUE(has(out, "/Dest (top)"));
}

TEST(Write, EveryAllocationFailureOfPartTwoIsReported) {
  Scene s;
  s.fill(s.box(1, 1, 5, 5), rgba(0, 0, 0));
  tagged(s.list, 7);
  ASSERT_EQ(gshscene_list_close(s.list), GSHSCENE_OK);
  Tree tree = {{"Document", NONE}, {"H1", 0}, {"Table", 0}, {"TR", 2},
      {"TD", 3}, {"FENote", 0}, {"P", 0}, {"Link", 6}};
  tree.refer(6, 5);

  struct Budget {
    long left;
    static void * take(void * ctx, size_t n) {
      return static_cast<Budget *>(ctx)->left-- > 0 ? malloc(n ? n : 1)
                                                    : nullptr;
    }
    static void * zero(void * ctx, size_t a, size_t b) {
      return static_cast<Budget *>(ctx)->left-- > 0 ? calloc(a ? a : 1, b ? b : 1)
                                                    : nullptr;
    }
    static void * again(void * ctx, void * p, size_t n) {
      return static_cast<Budget *>(ctx)->left-- > 0 ? realloc(p, n ? n : 1)
                                                    : nullptr;
    }
    static void give(void *, void * p) {
      free(p);
    }
  };
  bool done = false;
  for (long limit = 0; !done && limit < 100000; limit++) {
    Budget budget = {limit};
    GPDF_Allocator a = {
        &budget, Budget::take, Budget::zero, Budget::again, Budget::give};
    GPDFSCENE_Write_Options options = {};
    options.accessible = true;
    options.pdfua_part = 2;
    GPDFSCENE_Writer * writer = nullptr;
    GPDFSCENE_Result result = gpdfscene_writer_create(&a, &options, &writer);
    if (result == GPDFSCENE_OK) {
      result = gpdfscene_writer_set_structure(
          writer, tree.e.data(), tree.e.size(), "en");
    }
    if (result == GPDFSCENE_OK) {
      result = gpdfscene_writer_add_page(
          writer, s.list, WIDTH, HEIGHT, 0, nullptr);
    }
    if (result == GPDFSCENE_OK) {
      GPDFSCENE_Link link = {};
      link.width = link.height = 5;
      link.element = 8;
      link.description = "Up";
      link.to_element = 2;
      result = gpdfscene_writer_add_link(writer, &link);
    }
    if (result == GPDFSCENE_OK) {
      GPDFSCENE_Outline_Item item = {"One", 0, 0, 0, 2};
      result = gpdfscene_writer_set_outline(writer, &item, 1);
    }
    if (result == GPDFSCENE_OK) {
      GPDFSCENE_Destination_Name name = {"top", 0, 0, 0, 2};
      result = gpdfscene_writer_set_destinations(writer, &name, 1);
    }
    if (result == GPDFSCENE_OK) {
      GPDF_Doc * doc = gpdfscene_writer_document(writer);
      GPDF_Metadata values = {};
      values.values[GPDF_INFO_TITLE] = "t";
      if (!doc || gpdf_doc_set_metadata(
                      doc, &values, 1u << GPDF_INFO_TITLE) != GPDF_OK) {
        result = GPDFSCENE_ERR_OOM;
      }
    }
    if (result == GPDFSCENE_OK) {
      string out;
      result = gpdfscene_writer_save(writer, nullptr, collect, &out);
    }
    if (result == GPDFSCENE_OK) {
      done = true;
    } else {
      ASSERT_EQ(result, GPDFSCENE_ERR_OOM) << "at " << limit;
    }
    gpdfscene_writer_destroy(writer);
  }
  EXPECT_TRUE(done);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

/* A page with text and something half there, and one with nothing of it. */
struct Flattening {
  Font font;
  Scene solid, through;
  Asked asked;

  Flattening() {
    solid.fill(solid.box(1, 1, 5, 5), rgba(0, 0, 0));
    font.show(through, {1, 2}, 10, "AB", {0, 1});
    tagged(through.list, 1);
    through.fill(through.box(1, 1, 5, 5), rgba(1, 0, 0, 0.5));
    tagged(through.list, 2);
    EXPECT_EQ(gshscene_list_close(solid.list), GSHSCENE_OK);
    EXPECT_EQ(gshscene_list_close(through.list), GSHSCENE_OK);
  }

  GPDFSCENE_Write_Options options(uint32_t level) {
    GPDFSCENE_Write_Options out = {};
    out.uncompressed = true;
    out.conformance = level;
    out.flatten_transparency = true;
    out.fallback = by_cpu;
    out.fallback_context = &asked;
    out.fallback_resolution = 72;
    return out;
  }
};

TEST(Write, PartOneFlattensAPageWhenAsked) {
  Flattening f;
  const GPDFSCENE_Write_Options options =
      f.options(GPDFSCENE_CONFORMANCE_PDFA_1B);
  GPDFSCENE_Writer * writer = nullptr;
  ASSERT_EQ(gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
  for (GSHSCENE_List * list : {f.solid.list, f.through.list, f.solid.list}) {
    ASSERT_EQ(gpdfscene_writer_add_page(
                  writer, list, WIDTH, HEIGHT, 0, nullptr),
        GPDFSCENE_OK);
  }
  const size_t * pages = nullptr;
  ASSERT_EQ(gpdfscene_writer_flattened(writer, &pages), 1u);
  EXPECT_EQ(pages[0], 1u);
  EXPECT_EQ(gpdfscene_writer_flattened(writer, nullptr), 1u);
  ASSERT_EQ(f.asked.calls, 1);
  EXPECT_TRUE(f.asked.requests[0].whole_page);
  EXPECT_EQ(f.asked.requests[0].width, 100u);
  EXPECT_EQ(f.asked.requests[0].height, 80u);
  string out;
  ASSERT_EQ(
      gpdfscene_writer_save(writer, nullptr, collect, &out), GPDFSCENE_OK);
  gpdfscene_writer_destroy(writer);
  EXPECT_EQ(occurrences(out, "/Subtype /Image"), 1u);
  EXPECT_FALSE(has(out, "/SMask"));
  EXPECT_FALSE(has(out, "/Mask "));
  EXPECT_EQ(occurrences(out, "3 Tr"), 1u);
  /* Paper is white where nothing was drawn. */
  const size_t data = out.find("stream\n", out.find("/Subtype /Image")) + 7;
  EXPECT_EQ(static_cast<unsigned char>(out[data]), 255);
  EXPECT_EQ(part_one_broken(out, GPDF_CHECK_PDFA_1B), std::set<string>());
}

TEST(Write, PartOneSaysWhichPageIsSeenThrough) {
  Flattening f;
  for (bool decline : {false, true}) {
    f.asked.decline = true;
    GPDFSCENE_Write_Options options =
        f.options(GPDFSCENE_CONFORMANCE_PDFA_1B);
    options.flatten_transparency = decline;
    GPDFSCENE_Writer * writer = nullptr;
    ASSERT_EQ(
        gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
    for (GSHSCENE_List * list : {f.solid.list, f.through.list}) {
      ASSERT_EQ(gpdfscene_writer_add_page(
                    writer, list, WIDTH, HEIGHT, 0, nullptr),
          GPDFSCENE_OK);
    }
    EXPECT_EQ(gpdfscene_writer_flattened(writer, nullptr), 0u);
    string out;
    EXPECT_EQ(gpdfscene_writer_save(writer, nullptr, collect, &out),
        GPDFSCENE_ERR_UNSUPPORTED);
    EXPECT_STREQ(gpdfscene_writer_refusal(writer),
        "PDF/A-1: page 2 uses transparency");
    gpdfscene_writer_destroy(writer);
  }
}

TEST(Write, FlatteningNeedsAFallbackAtPartOneAlone) {
  GPDFSCENE_Write_Options options = {};
  options.flatten_transparency = true;
  options.conformance = GPDFSCENE_CONFORMANCE_PDFA_1B;
  GPDFSCENE_Writer * writer = nullptr;
  EXPECT_EQ(gpdfscene_writer_create(nullptr, &options, &writer),
      GPDFSCENE_ERR_INVALID);
  options.conformance = GPDFSCENE_CONFORMANCE_PDFA_2B;
  EXPECT_EQ(
      gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
  gpdfscene_writer_destroy(writer);

  /* Part 2 keeps its transparency, fallback or none. */
  Flattening f;
  const GPDFSCENE_Write_Options two = f.options(GPDFSCENE_CONFORMANCE_PDFA_2B);
  ASSERT_EQ(gpdfscene_writer_create(nullptr, &two, &writer), GPDFSCENE_OK);
  ASSERT_EQ(gpdfscene_writer_add_page(
                writer, f.through.list, WIDTH, HEIGHT, 0, nullptr),
      GPDFSCENE_OK);
  EXPECT_EQ(f.asked.calls, 0);
  gpdfscene_writer_destroy(writer);
}

TEST(Write, AFlattenedPageKeepsItsStructure) {
  Flattening f;
  GPDFSCENE_Write_Options options = f.options(GPDFSCENE_CONFORMANCE_PDFA_1A);
  options.accessible = true;
  GPDFSCENE_Writer * writer = nullptr;
  ASSERT_EQ(gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
  GPDFSCENE_Element elements[2] = {};
  elements[0].type = "P";
  elements[0].parent = GPDFSCENE_NO_PARENT;
  elements[1].type = "Figure";
  elements[1].alternate = "A square";
  elements[1].parent = GPDFSCENE_NO_PARENT;
  ASSERT_EQ(gpdfscene_writer_set_structure(writer, elements, 2, "en"),
      GPDFSCENE_OK);
  GPDF_Metadata metadata = {};
  metadata.values[GPDF_INFO_TITLE] = "A title";
  ASSERT_EQ(gpdf_doc_set_metadata(gpdfscene_writer_document(writer),
                &metadata, 1u << GPDF_INFO_TITLE),
      GPDF_OK);
  ASSERT_EQ(gpdfscene_writer_add_page(
                writer, f.through.list, WIDTH, HEIGHT, 0, nullptr),
      GPDFSCENE_OK);
  string out;
  ASSERT_EQ(
      gpdfscene_writer_save(writer, nullptr, collect, &out), GPDFSCENE_OK);
  gpdfscene_writer_destroy(writer);
  /* The picture is an artifact, the text a paragraph, and the figure, which
   * has no text, has its place. */
  EXPECT_TRUE(has(out, "/Artifact BMC"));
  EXPECT_TRUE(has(out, "/P <</MCID 0>> BDC"));
  EXPECT_TRUE(has(out, "/Figure <</MCID 1>> BDC"));
  EXPECT_TRUE(has(out, "re n"));
  EXPECT_EQ(part_one_broken(out, GPDF_CHECK_PDFA_1A), std::set<string>());
  EXPECT_EQ(part_one_broken(out, GPDF_CHECK_PDFUA_1), std::set<string>());
}
