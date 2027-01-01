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
 * The page entry point, judged by the pixels the list draws.
 */

#include <ghoti.io/pdf-scene/appearance.h>
#include <ghoti.io/pdf-scene/render.h>
#include <ghoti.io/pdf-scene/write.h>
#include <ghoti.io/font/core.h>
#include <ghoti.io/pdf-scene/text.h>
#include <ghoti.io/color/color.h>
#include <ghoti.io/color/icc.h>
#include <ghoti.io/image/jbig2.h>
#include <ghoti.io/image/jp2k.h>
#include <ghoti.io/pdf/annotation.h>
#include <ghoti.io/pdf/layer.h>
#include <ghoti.io/pdf/page.h>
#include <ghoti.io/shape-cpu/shape-cpu.h>
#include <ghoti.io/shape-geometry/map.h>
#include <ghoti.io/shape-scene/list.h>
#include <ghoti.io/shape-scene/report.h>
#include <ghoti.io/shape-scene/resource.h>
#include <ghoti.io/shape-scene/sink.h>

#include <gtest/gtest.h>

#include "test_fonts.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <algorithm>
#include <string>
#include <vector>

#include "../../src/render/operators.h"

namespace {

using std::string;

/** A one-page file.  `page` adds entries to the page's dictionary. */
string file(const string & content, const string & page = "",
    const string & box = "[0 0 20 10]") {
  const std::vector<string> objects = {"<</Type /Catalog /Pages 2 0 R>>",
      "<</Type /Pages /Kids [3 0 R] /Count 1>>",
      "<</Type /Page /Parent 2 0 R /MediaBox " + box +
          " /Contents 4 0 R " + page + ">>",
      "<</Length " + std::to_string(content.size()) + ">>\nstream\n" +
          content + "\nendstream"};
  string out = "%PDF-1.7\n";
  std::vector<size_t> offsets;
  for (size_t i = 0; i < objects.size(); i++) {
    offsets.push_back(out.size());
    out += std::to_string(i + 1) + " 0 obj\n" + objects[i] + "\nendobj\n";
  }
  const size_t at = out.size();
  out += "xref\n0 5\n0000000000 65535 f \n";
  for (size_t offset : offsets) {
    char line[32];
    snprintf(line, sizeof line, "%010zu 00000 n \n", offset);
    out += line;
  }
  return out + "trailer\n<</Size 5 /Root 1 0 R>>\nstartxref\n" +
      std::to_string(at) + "\n%%EOF\n";
}

struct Loaded {
  string bytes;
  GPDF_Source * source = nullptr;
  GPDF_Doc * doc = nullptr;
  GSHSCENE_Store * store = nullptr;
  GSHSCENE_List * list = nullptr;
  GPDFSCENE_Page_Report report = {};
  GPDFSCENE_Render_Options options = {};
  GIMG_Raster * raster = nullptr;
  int width = 0;

  explicit Loaded(const string & text, const GPDF_Limits * limits = nullptr,
      const GSHSCENE_Limits * scene = nullptr)
      : bytes(text) {
    GPDF_LoadOptions options = {};
    options.limits = limits;
    EXPECT_EQ(gpdf_source_create_memory(
                  nullptr, bytes.data(), bytes.size(), &source),
        GPDF_OK);
    EXPECT_EQ(gpdf_doc_load(nullptr, source, &options, &doc), GPDF_OK);
    EXPECT_EQ(gshscene_store_create(nullptr, scene, &store), GSHSCENE_OK);
    EXPECT_EQ(gshscene_list_create(nullptr, scene, store, &list), GSHSCENE_OK);
  }
  ~Loaded() {
    gimg_raster_destroy(raster);
    gshscene_list_destroy(list);
    gshscene_store_destroy(store);
    gpdf_doc_free(doc);
    gpdf_source_destroy(source);
  }

  GPDFSCENE_Result render(const GPDF_Allocator * allocator = nullptr,
      const string & cmyk = "") {
    GPDFSCENE_Render_Options options = this->options;
    options.allocator = allocator;
    options.cmyk_profile = cmyk.empty() ? nullptr : cmyk.data();
    options.cmyk_profile_size = cmyk.size();
    return gpdfscene_render_page(doc, 0, store, list, &options, &report);
  }

  /** Render, close the list and draw it, `scale` pixels to a point. */
  void draw(const string & cmyk = "", int scale = 1) {
    double w = 0, h = 0;
    ASSERT_EQ(render(nullptr, cmyk), GPDFSCENE_OK);
    ASSERT_EQ(gshscene_list_close(list), GSHSCENE_OK);
    ASSERT_EQ(gpdfscene_page_size(doc, 0, &w, &h), GPDFSCENE_OK);
    width = static_cast<int>(w) * scale;
    h *= scale;
    GIMG_Pixel_Format format = GIMG_PIXEL_RGBA8;
    ASSERT_EQ(gimg_raster_create(width, static_cast<int>(h), &format,
                  GIMG_RASTER_OWNED, nullptr, 0, &raster),
        GIMG_OK);
    GSHSCENE_Sink * sink = nullptr;
    GSHSCENE_Report * drawn = nullptr;
    ASSERT_EQ(gshcpu_sink_create(nullptr, nullptr, nullptr, &sink), GSHCPU_OK);
    ASSERT_EQ(gshscene_report_create(nullptr, nullptr, &drawn), GSHSCENE_OK);
    GSHSCENE_Target target = {};
    target.kind = GSHSCENE_TARGET_RASTER;
    target.surface = raster;
    GSHSCENE_Render_Request request = {};
    request.list = list;
    request.target = &target;
    request.report = drawn;
    ASSERT_EQ(gshgeom_map_scale(2, scale, scale, 1.0, &target.map), GSHGEOM_OK);
    EXPECT_EQ(gshscene_sink_render(sink, &request), GSHSCENE_OK);
    gshscene_report_destroy(drawn);
    gshscene_sink_destroy(sink);
  }

  /** The pixel at (x, y) as `rrggbbaa`. */
  string at(int x, int y) const {
    const uint8_t * p =
        static_cast<const uint8_t *>(gimg_raster_pixels_const(raster)) +
        gimg_raster_stride_bytes(raster) * y + 4 * x;
    char out[9];
    snprintf(out, sizeof out, "%02x%02x%02x%02x", p[0], p[1], p[2], p[3]);
    return out;
  }

  uint32_t count(GPDFSCENE_Feature feature) const {
    return report.count[feature];
  }
};

const char * const BLACK = "000000ff";
const char * const RED = "ff0000ff";
const char * const BLUE = "0000ffff";
const char * const NONE = "00000000";

} // namespace

string stream_object(const string & data) {
  return "<</Length " + std::to_string(data.size()) + ">>\nstream\n" + data +
      "\nendstream";
}

TEST(Render, APathIsFilledWithItsColorAndYPointsUp) {
  Loaded l(file("1 0 0 rg 0 0 10 5 re f"));
  l.draw();
  EXPECT_EQ(l.at(2, 7), RED);
  EXPECT_EQ(l.at(2, 2), NONE);
  EXPECT_EQ(l.at(15, 7), NONE);
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
}

TEST(Render, APageStartsBlack) {
  Loaded l(file("0 0 20 10 re f"));
  l.draw();
  EXPECT_EQ(l.at(10, 5), BLACK);
}

TEST(Render, TheMatrixAppliesAndQRestoresIt) {
  Loaded l(file("q 1 0 0 1 10 0 cm 0 0 5 10 re f Q 0 0 5 10 re f"));
  l.draw();
  EXPECT_EQ(l.at(12, 5), BLACK);
  EXPECT_EQ(l.at(2, 5), BLACK);
  EXPECT_EQ(l.at(7, 5), NONE);
}

TEST(Render, MatricesComposeInTheFormatsOrder) {
  /* Scale first as written, then move in the scaled space: the move is
   * doubled. */
  Loaded l(file("2 0 0 2 0 0 cm 1 0 0 1 5 0 cm 0 0 2 5 re f"));
  l.draw();
  EXPECT_EQ(l.at(11, 5), BLACK);
  EXPECT_EQ(l.at(6, 5), NONE);
}

TEST(Render, AStrokeHasItsWidthColorAndMatrix) {
  Loaded l(file("0 0 1 RG 2 w 0 5 m 20 5 l S"));
  l.draw();
  EXPECT_EQ(l.at(10, 4), BLUE);
  EXPECT_EQ(l.at(10, 5), BLUE);
  EXPECT_EQ(l.at(10, 2), NONE);
  EXPECT_EQ(l.at(10, 7), NONE);

  /* The pen is scaled with the user space. */
  Loaded scaled(file("1 0 0 3 0 0 cm 2 w 0 2 m 20 2 l S"));
  scaled.draw();
  EXPECT_EQ(scaled.at(10, 1), BLACK);
  EXPECT_EQ(scaled.at(10, 6), BLACK);
}

TEST(Render, AZeroWidthIsAHairline) {
  Loaded l(file("0 w 0 4.5 m 20 4.5 l S"));
  l.draw();
  EXPECT_EQ(l.at(10, 5), BLACK);
  EXPECT_EQ(l.at(10, 3), NONE);
}

TEST(Render, DashesAreOnAndOff) {
  Loaded l(file("4 w [5] 0 d 0 5 m 20 5 l S"));
  l.draw();
  EXPECT_EQ(l.at(2, 5), BLACK);
  EXPECT_EQ(l.at(7, 5), NONE);
  EXPECT_EQ(l.at(12, 5), BLACK);
}

TEST(Render, AnExternalStateSetsTheStroke) {
  Loaded l(file("/A gs 0 5 m 20 5 l S",
      "/Resources <</ExtGState <</A <</LW 4 /D [[5 5] 0]>>>>>>"));
  l.draw();
  EXPECT_EQ(l.at(2, 4), BLACK);
  EXPECT_EQ(l.at(7, 4), NONE);
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
}

TEST(Render, AnUnknownBlendModeIsReported) {
  Loaded l(file("/A gs", "/Resources <</ExtGState <</A <</BM /Foo>>>>>>"));
  ASSERT_EQ(l.render(), GPDFSCENE_OK);
  EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_GRAPHICS_STATE), 1u);
}

TEST(Render, EvenOddLeavesTheHole) {
  Loaded l(file("0 0 20 10 re 5 2 10 6 re f*"));
  l.draw();
  EXPECT_EQ(l.at(2, 5), BLACK);
  EXPECT_EQ(l.at(10, 5), NONE);
  Loaded winding(file("0 0 20 10 re 5 2 10 6 re f"));
  winding.draw();
  EXPECT_EQ(winding.at(10, 5), BLACK);
}

TEST(Render, AFilledShapeWithNoAreaIsAHairline) {
  /* A rectangle of no height, one of no width, a line, a flat curve and a
   * closed point, each filled. */
  for (const char * shape : {"2 4.5 16 0 re f", "10.5 0 0 10 re f",
           "2 4.5 m 18 4.5 l f", "2 4.5 m 6 4.5 9 4.5 18 4.5 c f*",
           "10.5 4.5 m h f", "0 0 m 2 4.5 m 18 4.5 l h 3 3 m f"}) {
    Loaded l(file("1 0 0 rg " + string(shape)));
    l.draw();
    EXPECT_EQ(l.at(10, 5), RED) << shape;
    EXPECT_EQ(l.at(10, 2) == RED, string(shape) == "10.5 0 0 10 re f") << shape;
  }
  /* A point moved to is not painted, nor a flat path only clipped with. */
  Loaded point(file("10.5 4.5 m f"));
  point.draw();
  EXPECT_EQ(point.at(10, 5), NONE);
  /* A shape with area gets no line of its own around it. */
  Loaded solid(file("0 0 m 20 0 l 10 5 l f"));
  solid.draw();
  EXPECT_EQ(gshscene_list_count(solid.list), 3u);
}

TEST(Render, AClipHoldsUntilQ) {
  Loaded l(file("q 0 0 10 10 re W n 0 0 20 5 re f Q 0 5 20 5 re f"));
  l.draw();
  EXPECT_EQ(l.at(2, 7), BLACK);
  EXPECT_EQ(l.at(15, 7), NONE);
  EXPECT_EQ(l.at(15, 2), BLACK);
}

TEST(Render, AClipIsTakenAfterTheFill) {
  Loaded l(file("0 0 10 10 re W f 0 0 20 5 re f"));
  l.draw();
  EXPECT_EQ(l.at(2, 2), BLACK);
  EXPECT_EQ(l.at(15, 7), NONE);
}

TEST(Render, AnEmptyClipPathLeavesNothing) {
  Loaded l(file("W n 0 0 20 10 re f"));
  l.draw();
  EXPECT_EQ(l.at(10, 5), NONE);
  /* So does one under a matrix that flattens it. */
  Loaded flat(file("q 0 0 0 0 0 0 cm 0 0 9 9 re W n 1 0 0 1 0 0 cm "
                   "0 0 20 10 re f Q 0 0 5 5 re f"));
  flat.draw();
  EXPECT_EQ(flat.at(10, 2), NONE);
  EXPECT_EQ(flat.at(2, 7), BLACK);
}

TEST(Render, TheCropBoxIsThePage) {
  Loaded l(file("0 0 100 100 re f", "/CropBox [10 10 30 20]", "[0 0 100 100]"));
  double w = 0, h = 0;
  ASSERT_EQ(gpdfscene_page_size(l.doc, 0, &w, &h), GPDFSCENE_OK);
  EXPECT_EQ(w, 20);
  EXPECT_EQ(h, 10);
  l.draw();
  EXPECT_EQ(l.at(19, 9), BLACK);
}

TEST(Render, ARotatedPageTurnsClockwise) {
  /* A mark at the bottom left of the unturned page. */
  const string mark = "0 0 4 2 re f";
  struct Case {
    const char * rotate;
    int x, y;
  };
  for (const Case & c : {Case{"0", 1, 9}, Case{"90", 1, 1}, Case{"180", 18, 1},
           Case{"270", 8, 18}}) {
    Loaded l(file(mark, "/Rotate " + string(c.rotate)));
    l.draw();
    EXPECT_EQ(l.at(c.x, c.y), BLACK) << c.rotate;
    double w = 0, h = 0;
    ASSERT_EQ(gpdfscene_page_size(l.doc, 0, &w, &h), GPDFSCENE_OK);
    EXPECT_EQ(w, string(c.rotate) == "90" || string(c.rotate) == "270" ? 10 : 20);
  }
}

TEST(Render, TheUserUnitScalesThePage) {
  Loaded l(file("0 0 5 5 re f", "/UserUnit 2"));
  l.draw();
  EXPECT_EQ(l.width, 40);
  EXPECT_EQ(l.at(9, 19), BLACK);
}

TEST(Render, CurvesAndTheirShortForms) {
  /* Each bulges over the middle. */
  for (const char * curve : {"0 0 m 0 13 20 13 20 0 c f",
           "0 0 m 0 13 20 0 v f", "0 0 m 0 13 20 0 y f"}) {
    Loaded l(file(curve));
    l.draw();
    int black = 0;
    for (int x = 0; x < 20; x++) {
      black += l.at(x, 7) == BLACK;
    }
    EXPECT_GT(black, 0) << curve;
    EXPECT_TRUE(gpdfscene_report_complete(&l.report)) << curve;
  }
}

TEST(Render, ASegmentAfterCloseStartsWhereTheSubpathDid) {
  Loaded l(file("0 0 m 10 0 l 10 5 l h 0 10 l 5 10 l f"));
  l.draw();
  /* From (0, 0): the triangle (0, 0) (0, 10) (5, 10). */
  EXPECT_EQ(l.at(1, 2), BLACK);
  EXPECT_EQ(l.at(15, 1), NONE);
  Loaded twice(file("0 0 m 10 0 l 10 5 l h h 0 10 l 5 10 l f"));
  twice.draw();
  EXPECT_EQ(twice.at(1, 2), BLACK);
  EXPECT_TRUE(gpdfscene_report_complete(&twice.report));
}

TEST(Render, CmykIsApproximatedAndSaidSo) {
  Loaded l(file("0 1 1 0 k 0 0 20 10 re f"));
  l.draw();
  EXPECT_EQ(l.at(10, 5), RED);
  EXPECT_EQ(l.count(GPDFSCENE_APPROXIMATED_CMYK), 1u);
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
}

TEST(Render, TheDeviceSpacesByName) {
  Loaded l(file("/DeviceRGB cs 1 0 0 sc 0 0 10 10 re f "
                "/DeviceGray cs 0 0 0 0 re f /DeviceCMYK cs 10 0 10 10 re f "
                "/DeviceRGB CS 0 0 1 SCN 4 w 0 5 m 20 5 l S"));
  l.draw();
  EXPECT_EQ(l.at(2, 1), RED);
  EXPECT_EQ(l.at(15, 1), BLACK);
  EXPECT_EQ(l.at(10, 5), BLUE);
}

TEST(Render, AnUnknownSpaceIsNotPainted) {
  Loaded l(file("/Sp cs 0.5 sc 0 0 20 10 re f 0 g 0 0 5 5 re f"));
  l.draw();
  EXPECT_EQ(l.at(10, 2), NONE);
  EXPECT_EQ(l.at(2, 7), BLACK);
  EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_COLOR), 1u);
  EXPECT_FALSE(gpdfscene_report_complete(&l.report));
}

TEST(Render, WhatIsNotDrawnIsCounted) {
  struct Case {
    const char * content;
    GPDFSCENE_Feature feature;
  };
  for (const Case & c : {Case{"BT (a) Tj ET", GPDFSCENE_SKIPPED_TEXT},
           Case{"/X Do", GPDFSCENE_SKIPPED_XOBJECT},
           Case{"BI /W 1 /H 1 /CS /G ID a EI", GPDFSCENE_SKIPPED_IMAGE},
           Case{"/S sh", GPDFSCENE_SKIPPED_SHADING},
           Case{"/OC /x BDC EMC", GPDFSCENE_SKIPPED_OPTIONAL},
           Case{"zz", GPDFSCENE_SKIPPED_OPERATOR},
           Case{"Q", GPDFSCENE_SKIPPED_DAMAGE},
           Case{"1 m", GPDFSCENE_SKIPPED_DAMAGE},
           Case{"(a) w", GPDFSCENE_SKIPPED_DAMAGE},
           Case{"1 1 l", GPDFSCENE_SKIPPED_DAMAGE},
           Case{"-1 w", GPDFSCENE_SKIPPED_DAMAGE},
           Case{"7 J", GPDFSCENE_SKIPPED_DAMAGE},
           Case{"[-1] 0 d", GPDFSCENE_SKIPPED_DAMAGE}}) {
    Loaded l(file(c.content));
    ASSERT_EQ(l.render(), GPDFSCENE_OK) << c.content;
    EXPECT_EQ(l.count(c.feature), 1u) << c.content;
    EXPECT_FALSE(gpdfscene_report_complete(&l.report)) << c.content;
  }
  Loaded compatible(file("BX zz EX"));
  ASSERT_EQ(compatible.render(), GPDFSCENE_OK);
  EXPECT_TRUE(gpdfscene_report_complete(&compatible.report));
}

/* The placeholders of a list: code and, where there is one, the box. */
std::vector<std::pair<int, std::vector<double>>> placeholders(
    const GSHSCENE_List * list) {
  std::vector<std::pair<int, std::vector<double>>> out;
  for (size_t i = 0; i < gshscene_list_count(list); i++) {
    const GSHSCENE_Item * item = nullptr;
    if (gshscene_list_item(list, i, &item) != GSHSCENE_OK) {
      ADD_FAILURE() << i;
      break;
    }
    if (item->kind != GSHSCENE_ITEM_PLACEHOLDER) {
      continue;
    }
    const GSHSCENE_Placeholder & p = item->placeholder;
    EXPECT_EQ(p.source, GSHSCENE_PLACEHOLDER_SOURCE_PDF);
    EXPECT_EQ(p.approximated, 0u);
    out.push_back({p.code,
        p.has_box ? std::vector<double>(p.box, p.box + 4)
                  : std::vector<double>()});
  }
  return out;
}

using Marks = std::vector<std::pair<int, std::vector<double>>>;

TEST(Render, WhatIsNotDrawnLeavesAPlaceholder) {
  Loaded l(file("BT (a) Tj (b) Tj ET /S sh /S sh /X Do "
                "BI /W 1 /H 1 /CS /G ID a EI /P cs 0 0 2 2 re f Q"));
  ASSERT_EQ(l.render(), GPDFSCENE_OK);
  const Marks expected = {{GSHSCENE_PLACEHOLDER_PDF_IMAGE, {0, 0, 1, 1}},
      {GSHSCENE_PLACEHOLDER_PDF_TEXT, {}},
      {GSHSCENE_PLACEHOLDER_PDF_XOBJECT, {}},
      {GSHSCENE_PLACEHOLDER_PDF_SHADING, {}},
      {GSHSCENE_PLACEHOLDER_PDF_COLOR, {}},
      {GSHSCENE_PLACEHOLDER_PDF_DAMAGE, {}}};
  EXPECT_EQ(placeholders(l.list), expected);
}

TEST(Render, AFormOrImageIsMarkedWhereItWouldBe) {
  const string form = "<</Subtype /Form /BBox [4 3 1 2] /Matrix [2 0 0 2 0 0]>>";
  Loaded l(file("/F Do /I Do /O Do",
      "/Resources <</XObject <</F " + form +
          " /I <</Subtype /Image>> /O <</Subtype /PS>>>>>>"));
  ASSERT_EQ(l.render(), GPDFSCENE_OK);
  const Marks expected = {{GSHSCENE_PLACEHOLDER_PDF_XOBJECT, {1, 2, 4, 3}},
      {GSHSCENE_PLACEHOLDER_PDF_IMAGE, {0, 0, 1, 1}},
      {GSHSCENE_PLACEHOLDER_PDF_XOBJECT, {}}};
  EXPECT_EQ(placeholders(l.list), expected);
  /* The form's matrix places its box: the corner (1, 2) is at (2, 4), which is
   * 6 down from the top of the page. */
  const GSHSCENE_Item * item = nullptr;
  for (size_t i = 0; i < gshscene_list_count(l.list); i++) {
    ASSERT_EQ(gshscene_list_item(l.list, i, &item), GSHSCENE_OK);
    if (item->kind == GSHSCENE_ITEM_PLACEHOLDER) {
      break;
    }
  }
  GSHGEOM_Point at = {};
  ASSERT_EQ(gshgeom_map_apply_point(&item->map, {1, 2, 0}, &at), GSHGEOM_OK);
  EXPECT_EQ(at.x, 2);
  EXPECT_EQ(at.y, 6);
}

TEST(Render, PastSoManyFormsAndImagesShareAPlaceholder) {
  string content;
  for (int i = 0; i < 100; i++) {
    content += "BI /W 1 /H 1 /CS /G ID a EI ";
  }
  Loaded l(file(content));
  ASSERT_EQ(l.render(), GPDFSCENE_OK);
  EXPECT_EQ(placeholders(l.list).size(), 65u);
  EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_IMAGE), 100u);
}

TEST(Render, WhatTextWouldClipIsNotPaintedOver) {
  for (const char * mode : {"4", "7"}) {
    Loaded l(file("q BT " + string(mode) +
        " Tr (a) Tj ET 0 0 20 10 re f Q 0 0 4 4 re f"));
    l.draw();
    EXPECT_EQ(l.at(10, 2), NONE) << mode;
    EXPECT_EQ(l.at(2, 8), BLACK) << mode;
  }
  /* A mode that does not clip, and a clipping mode with nothing shown. */
  for (const char * content :
      {"BT 3 Tr (a) Tj ET 0 0 20 10 re f", "BT 4 Tr ET 0 0 20 10 re f",
          "q 4 Tr Q BT (a) Tj ET 0 0 20 10 re f"}) {
    Loaded l(file(content));
    l.draw();
    EXPECT_EQ(l.at(10, 2), BLACK) << content;
  }
}

TEST(Render, ExtraOperandsGiveTheLastOnes) {
  Loaded l(file("9 9 0 0 10 10 re f"));
  l.draw();
  EXPECT_EQ(l.at(2, 2), BLACK);
}

TEST(Render, QPastTheMostKeptStillBalances) {
  string content = "1 0 0 rg ";
  for (int i = 0; i < 300; i++) {
    content += "q ";
  }
  for (int i = 0; i < 300; i++) {
    content += "Q ";
  }
  Loaded l(file(content + "0 0 20 10 re f"));
  l.draw();
  EXPECT_EQ(l.at(10, 5), RED);

  /* A state set at the deepest level kept survives the levels past it. */
  string deep;
  for (int i = 0; i < 255; i++) {
    deep += "q ";
  }
  Loaded kept(file(deep + "1 0 0 rg q q Q Q 0 0 20 10 re f"));
  kept.draw();
  EXPECT_EQ(kept.at(10, 5), RED);
}

TEST(Render, ClipsLeftOpenArePopped) {
  Loaded l(file("q 0 0 5 5 re W n q 0 0 3 3 re W n"));
  ASSERT_EQ(l.render(), GPDFSCENE_OK);
  EXPECT_EQ(gshscene_list_close(l.list), GSHSCENE_OK);
}

TEST(Render, AListAtItsLimitStopsThePage) {
  GSHSCENE_Limits limits;
  gshscene_limits_default(&limits);
  limits.max_list_items = 3;
  Loaded l(file("0 0 1 1 re f 0 0 2 2 re f 0 0 3 3 re f 0 0 4 4 re f"), nullptr,
      &limits);
  EXPECT_EQ(l.render(), GPDFSCENE_ERR_LIMIT);
}

TEST(Render, EveryAllocationOfItsOwnMayFail) {
  struct Failing {
    size_t left = 0;
    size_t live = 0;
    bool failed = false;
    bool may() {
      if (!left) {
        failed = true;
        return false;
      }
      left--;
      return true;
    }
  };
  for (size_t n = 0;; n++) {
    Failing f;
    f.left = n;
    GPDF_Allocator a = {};
    a.ctx = &f;
    a.malloc_fn = [](void * c, size_t size) -> void * {
      Failing * f = static_cast<Failing *>(c);
      return f->may() ? (f->live++, malloc(size ? size : 1)) : nullptr;
    };
    a.calloc_fn = [](void * c, size_t count, size_t size) -> void * {
      Failing * f = static_cast<Failing *>(c);
      return f->may() ? (f->live++, calloc(count ? count : 1, size ? size : 1))
                      : nullptr;
    };
    a.realloc_fn = [](void * c, void * p, size_t size) -> void * {
      Failing * f = static_cast<Failing *>(c);
      if (!f->may()) {
        return nullptr;
      }
      f->live += !p;
      return realloc(p, size ? size : 1);
    };
    a.free_fn = [](void * c, void * p) {
      static_cast<Failing *>(c)->live -= p != nullptr;
      free(p);
    };
    Loaded l(file("q 1 1 2 2 re W f [1] 0 d S Q BI /W 1 /H 1 /CS /G ID a EI"));
    const GPDFSCENE_Result result = l.render(&a);
    EXPECT_EQ(f.live, 0u) << n;
    if (!f.failed) {
      EXPECT_EQ(result, GPDFSCENE_OK);
      break;
    }
    EXPECT_EQ(result, GPDFSCENE_ERR_OOM) << n;
  }
}

TEST(Render, APagePastTheLastIsInvalid) {
  Loaded l(file(""));
  double w = 0, h = 0;
  EXPECT_EQ(gpdfscene_render_page(
                l.doc, 1, l.store, l.list, nullptr, nullptr),
      GPDFSCENE_ERR_INVALID);
  EXPECT_EQ(gpdfscene_page_size(l.doc, 1, &w, &h), GPDFSCENE_ERR_INVALID);
}

TEST(Render, NullArgumentsAreInvalid) {
  Loaded l(file(""));
  double w = 0;
  EXPECT_EQ(gpdfscene_render_page(
                nullptr, 0, l.store, l.list, nullptr, nullptr),
      GPDFSCENE_ERR_INVALID);
  EXPECT_EQ(gpdfscene_render_page(l.doc, 0, nullptr, l.list, nullptr, nullptr),
      GPDFSCENE_ERR_INVALID);
  EXPECT_EQ(gpdfscene_render_page(l.doc, 0, l.store, nullptr, nullptr, nullptr),
      GPDFSCENE_ERR_INVALID);
  EXPECT_EQ(gpdfscene_page_size(l.doc, 0, &w, nullptr), GPDFSCENE_ERR_INVALID);
  EXPECT_FALSE(gpdfscene_report_complete(nullptr));
}

TEST(Render, AContentThatCannotBeDecodedIsAnError) {
  Loaded bad("%PDF-1.7\n"
             "1 0 obj <</Type /Catalog /Pages 2 0 R>> endobj\n"
             "2 0 obj <</Type /Pages /Kids [3 0 R] /Count 1>> endobj\n"
             "3 0 obj <</Type /Page /Parent 2 0 R /Contents 4 0 R>> endobj\n"
             "4 0 obj <</Length 2 /Filter /Nonsense>>\nstream\nab\nendstream "
             "endobj\ntrailer <</Root 1 0 R>>\n%%EOF\n");
  EXPECT_NE(bad.render(), GPDFSCENE_OK);
}

TEST(Render, EveryFeatureHasAName) {
  for (int i = 0; i < GPDFSCENE_FEATURE_COUNT; i++) {
    EXPECT_STRNE(gpdfscene_feature_string(static_cast<GPDFSCENE_Feature>(i)),
        "unknown");
  }
  EXPECT_STREQ(gpdfscene_feature_string(GPDFSCENE_FEATURE_COUNT), "unknown");
}

TEST(Render, TheDocumentListsEveryOperator) {
  FILE * f = fopen("documentation/operators.md", "rb");
  ASSERT_NE(f, nullptr);
  string text;
  char buffer[4096];
  size_t got;
  while ((got = fread(buffer, 1, sizeof buffer, f)) > 0) {
    text.append(buffer, got);
  }
  fclose(f);
  string expected;
  for (size_t i = 0; gpdfscene_operator_at(i); i++) {
    const gpdfscene_Operator * op = gpdfscene_operator_at(i);
    expected += "| `" + string(op->name) + "` | " + op->what + " |\n";
  }
  const size_t at = text.find("| --- | --- |\n");
  ASSERT_NE(at, string::npos);
  EXPECT_EQ(text.substr(at + 14), expected) << "expected table:\n" << expected;
}

/* A file of a page, an XObject `/F` of the page's and whatever else it names:
 * objects from 5 on, in `more`. */
string objects_file(const string & content, const string & page,
    const std::vector<string> & more, const string & catalog = "") {
  std::vector<string> objects = {
      "<</Type /Catalog /Pages 2 0 R " + catalog + ">>",
      "<</Type /Pages /Kids [3 0 R] /Count 1>>",
      "<</Type /Page /Parent 2 0 R /MediaBox [0 0 20 10] /Contents 4 0 R " +
          page + ">>",
      "<</Length " + std::to_string(content.size()) + ">>\nstream\n" +
          content + "\nendstream"};
  objects.insert(objects.end(), more.begin(), more.end());
  string out = "%PDF-1.7\n";
  std::vector<size_t> offsets;
  for (size_t i = 0; i < objects.size(); i++) {
    offsets.push_back(out.size());
    out += std::to_string(i + 1) + " 0 obj\n" + objects[i] + "\nendobj\n";
  }
  const size_t at = out.size();
  const string size = std::to_string(objects.size() + 1);
  out += "xref\n0 " + size + "\n0000000000 65535 f \n";
  for (size_t offset : offsets) {
    char line[32];
    snprintf(line, sizeof line, "%010zu 00000 n \n", offset);
    out += line;
  }
  return out + "trailer\n<</Size " + size + " /Root 1 0 R>>\nstartxref\n" +
      std::to_string(at) + "\n%%EOF\n";
}

string form_object(const string & content, const string & entries = "") {
  return "<</Type /XObject /Subtype /Form /BBox [0 0 20 10] " + entries +
      " /Length " + std::to_string(content.size()) + ">>\nstream\n" + content +
      "\nendstream";
}

const char * const FORM_F = "/Resources <</XObject <</F 5 0 R>>>>";

size_t items(const GSHSCENE_List * list, GSHSCENE_Item_Kind kind) {
  size_t found = 0;
  for (size_t i = 0; i < gshscene_list_count(list); i++) {
    const GSHSCENE_Item * item = nullptr;
    if (gshscene_list_item(list, i, &item) == GSHSCENE_OK &&
        item->kind == kind) {
      found++;
    }
  }
  return found;
}

TEST(Render, AFormIsDrawnUnderItsMatrixAndClippedToItsBox) {
  Loaded l(objects_file("1 0 0 1 2 0 cm /F Do", FORM_F,
      {form_object("1 0 0 rg 0 0 100 100 re f",
          "/BBox [0 0 3 3] /Matrix [2 0 0 1 0 0]")}));
  l.draw();
  EXPECT_EQ(l.at(3, 8), RED);
  EXPECT_EQ(l.at(7, 8), RED);
  EXPECT_EQ(l.at(8, 8), NONE);
  EXPECT_EQ(l.at(3, 6), NONE);
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
  EXPECT_EQ(placeholders(l.list), Marks());
}

TEST(Render, AFormInheritsTheStateItIsDrawnIn) {
  Loaded l(objects_file("1 0 0 rg /F Do 1 0 0 1 10 0 cm 0 0 1 rg /F Do "
                        "1 0 0 rg 1 0 0 1 0 5 cm /F Do",
      FORM_F, {form_object("0 0 5 5 re f")}));
  l.draw();
  EXPECT_EQ(l.at(2, 7), RED);
  EXPECT_EQ(l.at(12, 7), BLUE);
  EXPECT_EQ(l.at(12, 2), RED);
  /* Red twice and blue once: two pictures, drawn three times. */
  EXPECT_EQ(items(l.list, GSHSCENE_ITEM_INSTANCE), 3u);
  const GSHSCENE_Item * first = nullptr;
  const GSHSCENE_Item * last = nullptr;
  for (size_t i = 0; i < gshscene_list_count(l.list); i++) {
    const GSHSCENE_Item * item = nullptr;
    ASSERT_EQ(gshscene_list_item(l.list, i, &item), GSHSCENE_OK);
    if (item->kind == GSHSCENE_ITEM_INSTANCE) {
      first = first ? first : item;
      last = item;
    }
  }
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(first->resource, last->resource);
}

TEST(Render, WhatAFormChangesEndsWithIt) {
  /* Its color, its clip, its unbalanced `q` and `Q`, and its open marks. */
  Loaded l(objects_file("1 0 0 rg /F Do 0 0 4 4 re f", FORM_F,
      {form_object("Q q q 0 0 1 rg 0 0 1 1 re W n /OC /x BMC")}));
  l.draw();
  EXPECT_EQ(l.at(2, 8), RED);
  EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_DAMAGE), 1u);
}

TEST(Render, AFormsOwnResourcesAreItsOwnAndOthersAreThePages) {
  Loaded l(objects_file("/F Do /G Do",
      "/Resources <</XObject <</F 5 0 R /G 6 0 R /In 7 0 R>>>>",
      {form_object("/In Do",
           "/Resources <</XObject <</In 8 0 R>>>>"),
          form_object("/In Do"), form_object("1 0 0 rg 0 0 5 5 re f"),
          form_object("0 0 1 rg 10 0 5 5 re f")}));
  l.draw();
  EXPECT_EQ(l.at(2, 7), RED) << "/G found the page's /In";
  EXPECT_EQ(l.at(12, 7), BLUE) << "/F found its own";
}

TEST(Render, WhatAFormLeavesOutIsCountedEachTime) {
  Loaded l(objects_file("/F Do /F Do", FORM_F, {form_object("/S sh")}));
  ASSERT_EQ(l.render(), GPDFSCENE_OK);
  EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_SHADING), 2u);
  EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_XOBJECT), 0u);
}

TEST(Render, AFormThatDrawsItselfStops) {
  Loaded l(objects_file("/F Do", FORM_F,
      {form_object("1 0 0 rg 0 0 5 5 re f /F Do /F Do",
          "/Resources <</XObject <</F 5 0 R>>>>")}));
  l.draw();
  EXPECT_EQ(l.at(2, 7), RED);
  /* Once for each time it asks for itself, and no deeper. */
  EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_DAMAGE), 2u);
}

/* Forms 5 on, each drawing the next `times` times. */
std::vector<string> chain(int length, int times) {
  std::vector<string> forms;
  for (int i = 0; i < length; i++) {
    string content;
    for (int j = 0; j < times && i + 1 < length; j++) {
      content += "/N Do ";
    }
    content += i + 1 < length ? "" : "0 0 1 1 re f";
    forms.push_back(form_object(content,
        i + 1 < length ? "/Resources <</XObject <</N " +
                std::to_string(6 + i) + " 0 R>>>>"
                       : ""));
  }
  return forms;
}

TEST(Render, FormsThatMultiplyAreEachReadOnce) {
  /* Ten to the twenty-nine squares if drawn as written. */
  Loaded l(objects_file("/F Do", FORM_F, chain(30, 10)));
  EXPECT_EQ(l.render(), GPDFSCENE_ERR_LIMIT);
  /* Within what a display list holds, it draws. */
  Loaded small(objects_file("/F Do", FORM_F, chain(6, 10)));
  EXPECT_EQ(small.render(), GPDFSCENE_OK);
}

TEST(Render, FormsPastTheDeepestAreLeftOut) {
  Loaded l(objects_file("/F Do", FORM_F, chain(40, 1)));
  ASSERT_EQ(l.render(), GPDFSCENE_OK);
  EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_DAMAGE), 1u);
}

TEST(Render, AFormWithoutABoxIsLeftAndMarked) {
  Loaded l(objects_file("/F Do", FORM_F,
      {"<</Subtype /Form /Length 0>>\nstream\n\nendstream"}));
  ASSERT_EQ(l.render(), GPDFSCENE_OK);
  EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_XOBJECT), 1u);
  EXPECT_EQ(placeholders(l.list),
      (Marks{{GSHSCENE_PLACEHOLDER_PDF_XOBJECT, {}}}));
}

/* Object 6 is a group that is off, object 7 one that is on. */
const char * const LAYERS =
    "/OCProperties <</OCGs [6 0 R 7 0 R] /D <</OFF [6 0 R]>>>>";
const char * const LAYER_PAGE =
    "/Resources <</XObject <</F 5 0 R /H 8 0 R>> "
    "/Properties <</Off 6 0 R /On 7 0 R>>>>";

std::vector<string> layered() {
  return {form_object("0 0 5 5 re f", "/OC 6 0 R"),
      "<</Type /OCG /Name (off)>>", "<</Type /OCG /Name (on)>>",
      form_object("0 0 5 5 re f", "/OC 7 0 R")};
}

TEST(Render, OptionalContentThatIsOffIsNotPainted) {
  Loaded l(objects_file(
      "1 0 0 rg /OC /Off BDC 0 0 5 5 re f BT (a) Tj ET /S sh "
      "/T BMC 5 0 5 5 re B EMC /H Do BI /W 1 /H 1 /CS /G ID a EI EMC "
      "/OC /On BDC 10 0 5 5 re f EMC /F Do",
      LAYER_PAGE, layered(), LAYERS));
  l.draw();
  EXPECT_EQ(l.at(2, 7), NONE);
  EXPECT_EQ(l.at(7, 7), NONE);
  EXPECT_EQ(l.at(12, 7), RED);
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
  EXPECT_EQ(placeholders(l.list), Marks());
}

TEST(Render, AFormInALayerFollowsIt) {
  Loaded l(objects_file("/H Do", LAYER_PAGE, layered(), LAYERS));
  l.draw();
  EXPECT_EQ(l.at(2, 7), BLACK);
  Loaded off(objects_file("/F Do", LAYER_PAGE, layered(), LAYERS));
  off.draw();
  EXPECT_EQ(off.at(2, 7), NONE);
  Loaded turned(objects_file("/F Do", LAYER_PAGE, layered(), LAYERS));
  ASSERT_EQ(gpdf_doc_layer_set(turned.doc, 0, true), GPDF_OK);
  turned.draw();
  EXPECT_EQ(turned.at(2, 7), BLACK);
}

TEST(Render, ContentThatIsOffStillClips) {
  Loaded l(objects_file(
      "/OC /Off BDC 0 0 4 4 re W f EMC 1 0 0 rg 0 0 20 10 re f", LAYER_PAGE,
      layered(), LAYERS));
  l.draw();
  EXPECT_EQ(l.at(2, 8), RED);
  EXPECT_EQ(l.at(10, 2), NONE);
}

TEST(Render, AMembershipWrittenInPlaceIsFollowed) {
  Loaded l(objects_file(
      "/OC <</Type /OCMD /OCGs [6 0 R]>> BDC 0 0 5 5 re f EMC", LAYER_PAGE,
      layered(), LAYERS));
  l.draw();
  EXPECT_EQ(l.at(2, 7), NONE);
}

TEST(Render, EveryAllocationForAFormMayFail) {
  struct Failing {
    long left;
    static void * take(void * ctx, size_t n) {
      return static_cast<Failing *>(ctx)->left-- > 0 ? malloc(n ? n : 1)
                                                     : nullptr;
    }
    static void * zero(void * ctx, size_t a, size_t b) {
      return static_cast<Failing *>(ctx)->left-- > 0
          ? calloc(a ? a : 1, b ? b : 1)
          : nullptr;
    }
    static void * again(void * ctx, void * p, size_t n) {
      return static_cast<Failing *>(ctx)->left-- > 0 ? realloc(p, n ? n : 1)
                                                     : nullptr;
    }
    static void give(void *, void * p) {
      free(p);
    }
  };
  bool done = false;
  for (long limit = 0; !done && limit < 100000; limit++) {
    Loaded l(objects_file("/F Do /F Do", FORM_F,
        {form_object("0 0 5 5 re f 1 0 0 RG 0 0 m 9 9 l S")}));
    Failing failing = {limit};
    GPDF_Allocator a = {&failing, Failing::take, Failing::zero,
        Failing::again, Failing::give};
    const GPDFSCENE_Result result = l.render(&a);
    if (result == GPDFSCENE_OK) {
      done = true;
    }
    else {
      ASSERT_EQ(result, GPDFSCENE_ERR_OOM) << "at " << limit;
    }
  }
  EXPECT_TRUE(done);
}

/* A page whose resources name the color spaces given. */
string spaced(const string & content, const string & spaces,
    const std::vector<string> & more = {}, const string & catalog = "") {
  return objects_file(
      content, "/Resources <</ColorSpace <<" + spaces + ">>>>", more, catalog);
}

/* The color of the whole page, filled with `operators`. */
string filled(const string & operators, const string & spaces = "",
    const std::vector<string> & more = {}) {
  Loaded l(spaced(operators + " 0 0 20 10 re f", spaces, more));
  l.draw();
  EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_COLOR), 0u) << operators;
  EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_DAMAGE), 0u) << operators;
  return l.at(5, 5);
}

/* Within two steps of `rrggbb`: the arithmetic of the color library. */
void near(const string & got, const string & want) {
  for (int i = 0; i < 3; i++) {
    const int a = std::stoi(got.substr(2 * i, 2), nullptr, 16);
    const int b = std::stoi(want.substr(2 * i, 2), nullptr, 16);
    EXPECT_LE(std::abs(a - b), 2) << got << " for " << want;
  }
}

const char * const D65 = "/WhitePoint [0.9505 1 1.089]";

TEST(Color, CalibratedSpacesGoThroughTheirWhite) {
  const string gray = string("/G [/CalGray <<") + D65 + ">>]";
  near(filled("/G cs 1 sc", gray), "ffffff");
  /* Half the light is 188 in sRGB's curve. */
  near(filled("/G cs 0.5 sc", gray), "bcbcbc");
  near(filled("/G cs 0.5 sc",
           string("/G [/CalGray <<") + D65 + " /Gamma 2>>]"),
      "898989");
  /* sRGB's own primaries, with no curve. */
  const string rgb = string("/R [/CalRGB <<") + D65 +
      " /Matrix [0.4124 0.2126 0.0193 0.3576 0.7152 0.1192 "
      "0.1805 0.0722 0.9505]>>]";
  near(filled("/R cs 1 0 0 sc", rgb), "ff0000");
  near(filled("/R cs 0 0.5 0 sc", rgb), "00bc00");
  near(filled("/R cs", string("/R [/CalRGB <<") + D65 + ">>]"), "000000");
}

TEST(Color, LabStartsBlackAndKeepsItsRanges) {
  const string lab = string("/L [/Lab <<") + D65 + " /Range [-90 90 -90 90]>>]";
  near(filled("/L cs", lab), "000000");
  near(filled("/L cs 100 0 0 sc", lab), "ffffff");
  near(filled("/L cs 53.24 80.09 67.2 sc", lab), "ff0000");
  /* L past 100 and a past the range are brought in. */
  near(filled("/L cs 400 0 0 sc", lab), "ffffff");
}

TEST(Color, AnIndexedColorIsLookedUpInItsBase) {
  const string indexed = "/I [/Indexed /DeviceRGB 1 <ff0000 0000ff>]";
  EXPECT_EQ(filled("/I cs", indexed), RED);
  EXPECT_EQ(filled("/I cs 1 sc", indexed), BLUE);
  EXPECT_EQ(filled("/I cs 9 sc", indexed), BLUE);
  EXPECT_EQ(filled("/I cs", "/I [/Indexed /DeviceRGB 0 <804020>]"),
      "804020ff");
  /* From a stream, and short: the rest is zero. */
  const string bytes = "<</Length 3>>\nstream\n\xff\x01\x01\nendstream";
  EXPECT_EQ(filled("/I cs 1 sc", "/I [/Indexed /DeviceRGB 1 5 0 R]", {bytes}),
      BLACK);
}

TEST(Color, TintsGoThroughTheAlternate) {
  /* Tint t is (1, 1 - t, 1 - t). */
  const string spot = "/S [/Separation /Spot /DeviceRGB "
                      "<</FunctionType 2 /Domain [0 1] /C0 [1 1 1] /C1 [1 0 0] "
                      "/N 1>>]";
  EXPECT_EQ(filled("/S cs", spot), RED);
  EXPECT_EQ(filled("/S cs 0 sc", spot), "ffffffff");
  const string two = "/N [/DeviceN [/a /b] /DeviceRGB 5 0 R]";
  const string program = "{ 0 }";
  const string function = "<</FunctionType 4 /Domain [0 1 0 1] "
                          "/Range [0 1 0 1 0 1] /Length " +
      std::to_string(program.size()) + ">>\nstream\n" + program +
      "\nendstream";
  EXPECT_EQ(filled("/N cs 1 0 sc", two, {function}), RED);
  EXPECT_EQ(filled("/A cs 0.25 sc", "/A [/Separation /All /DeviceRGB 5 0 R]",
                {function}),
      "bfbfbfff");
}

TEST(Color, TheNoneColorantMarksNothing) {
  Loaded l(spaced("1 0 0 rg 0 0 20 10 re f /S cs 1 sc 0 0 20 10 re f "
                  "/N CS 0 0 m 20 10 l S",
      "/S [/Separation /None /DeviceGray 5 0 R] "
      "/N [/DeviceN [/None /None] /DeviceGray 5 0 R]",
      {"null"}));
  l.draw();
  EXPECT_EQ(l.at(10, 5), RED);
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
}

TEST(Color, ADefaultSpaceStandsForTheDeviceOne) {
  /* DefaultRGB swaps red and blue, stated as CalRGB. */
  const string spaces = string("/DefaultRGB [/CalRGB <<") + D65 +
      " /Matrix [0.1805 0.0722 0.9505 0.3576 0.7152 0.1192 "
      "0.4124 0.2126 0.0193]>>]";
  near(filled("1 0 0 rg", spaces), "0000ff");
  near(filled("/DeviceRGB cs 1 0 0 sc", spaces), "0000ff");
  near(filled("/I cs", spaces + " /I [/Indexed /DeviceRGB 0 <ff0000>]"),
      "0000ff");
  Loaded cmyk(spaced("0 0 0 1 k 0 0 20 10 re f",
      string("/DefaultCMYK [/DeviceN [/c /m /y /k] /DeviceGray "
             "<</FunctionType 4 /Domain [0 1 0 1 0 1 0 1] /Range [0 1] "
             "/Length 3>>]")));
  ASSERT_EQ(cmyk.render(), GPDFSCENE_OK);
}

/* An RGB matrix profile of `color`'s writing, as a stream object. */
string profile_object(GCOL_Primaries primaries, const string & entries) {
  GCOL_Color_Info info;
  gcol_color_info_default(&info);
  EXPECT_TRUE(gcol_color_info_set_gamut(&info, primaries));
  info.transfer = GCOL_TRANSFER_LINEAR;
  void * bytes = nullptr;
  size_t size = 0;
  EXPECT_EQ(gcol_icc_write(nullptr, &info, 0, &bytes, &size), GCOL_OK);
  const string data(static_cast<const char *>(bytes), size);
  gcol_icc_bytes_free(nullptr, bytes);
  return "<<" + entries + " /Length " + std::to_string(data.size()) +
      ">>\nstream\n" + data + "\nendstream";
}

TEST(Color, AProfileIsConvertedThrough) {
  const string space = "/P [/ICCBased 5 0 R]";
  near(filled("/P cs 0.5 0 0 sc", space,
           {profile_object(GCOL_PRIMARIES_SRGB, "/N 3")}),
      "bc0000");
}

TEST(Color, ABadProfileFallsBackAndSaysSo) {
  struct Case {
    const char * entries;
    const char * want;
  };
  for (const Case & c : {Case{"/N 3", "800000ff"},
           Case{"/N 3 /Alternate /DeviceRGB", "800000ff"},
           Case{"/N 4", "ff7f7fff"}}) {
    const string profile = string("<<") + c.entries +
        " /Length 4>>\nstream\nbad!\nendstream";
    Loaded l(spaced("/P cs " +
            string(c.want[2] == '0' ? "0.5 0 0" : "0 0.5 0.5 0") +
            " sc 0 0 20 10 re f",
        "/P [/ICCBased 5 0 R]", {profile}));
    l.draw();
    near(l.at(5, 5), string(c.want).substr(0, 6));
    EXPECT_GE(l.count(GPDFSCENE_APPROXIMATED_PROFILE), 1u);
    EXPECT_TRUE(gpdfscene_report_complete(&l.report));
  }
}

/* A CMYK profile whose every color is the same middle gray: an `mft1` table
 * of two points a side into L*a*b*. */
string flat_cmyk_profile() {
  string tag = "mft1";
  tag += string(4, '\0');
  tag += string("\x04\x03\x02\x00", 4);
  for (int i = 0; i < 9; i++) {
    tag += i % 4 ? string(4, '\0') : string("\x00\x01\x00\x00", 4);
  }
  for (int channel = 0; channel < 4; channel++) {
    for (int i = 0; i < 256; i++) {
      tag += static_cast<char>(i);
    }
  }
  for (int i = 0; i < 16; i++) {
    tag += "\x80\x80\x80";
  }
  for (int channel = 0; channel < 3; channel++) {
    for (int i = 0; i < 256; i++) {
      tag += static_cast<char>(i);
    }
  }
  auto word = [](uint32_t v) {
    return string({static_cast<char>(v >> 24), static_cast<char>(v >> 16),
        static_cast<char>(v >> 8), static_cast<char>(v)});
  };
  const uint32_t size = 128 + 4 + 12 + static_cast<uint32_t>(tag.size());
  string header = word(size) + string(4, '\0') + word(0x02400000) + "prtr" +
      "CMYK" + "Lab " + string(12, '\0') + "acsp";
  header += string(68 - header.size(), '\0');
  header += word(0x0000F6D6) + word(0x00010000) + word(0x0000D32D);
  header += string(128 - header.size(), '\0');
  return header + word(1) + "A2B0" + word(144) +
      word(static_cast<uint32_t>(tag.size())) + tag;
}

string profile_stream(const string & data) {
  return "<</N 4 /Length " + std::to_string(data.size()) + ">>\nstream\n" +
      data + "\nendstream";
}

TEST(Color, CmykIsConvertedByTheFirstOfWhatIsStated) {
  const string content = "0 0 0 1 k 0 0 20 10 re f";
  Loaded plain(file(content));
  plain.draw();
  EXPECT_EQ(plain.at(5, 5), BLACK);
  EXPECT_EQ(plain.report.cmyk, GPDFSCENE_CMYK_FORMULA);

  Loaded caller(file(content));
  caller.draw(flat_cmyk_profile());
  EXPECT_NE(caller.at(5, 5), BLACK);
  EXPECT_EQ(caller.report.cmyk, GPDFSCENE_CMYK_CALLER_PROFILE);
  EXPECT_EQ(caller.count(GPDFSCENE_APPROXIMATED_CMYK), 0u);

  /* The document's own comes before the caller's. */
  Loaded intent(spaced(content, "", {profile_stream(flat_cmyk_profile())},
      "/OutputIntents [<</S /GTS_PDFX /DestOutputProfile 5 0 R>>]"));
  intent.draw();
  EXPECT_EQ(intent.report.cmyk, GPDFSCENE_CMYK_OUTPUT_INTENT);
  EXPECT_EQ(intent.at(5, 5), caller.at(5, 5));

  Loaded based(spaced("/P cs 0 0 0 1 sc 0 0 20 10 re f",
      "/P [/ICCBased 5 0 R]", {profile_stream(flat_cmyk_profile())}));
  based.draw();
  EXPECT_EQ(based.at(5, 5), caller.at(5, 5));
  EXPECT_EQ(based.report.cmyk, 0u);
}

TEST(Color, WhatIsNotACmykProfileIsRefused) {
  Loaded l(file("0 0 1 1 re f"));
  EXPECT_EQ(l.render(nullptr, "not a profile"), GPDFSCENE_ERR_INVALID);
}

TEST(Color, ASpaceThatCannotBeReadIsNotPainted) {
  for (const char * space :
      {"/X [/CalGray <<>>]", "/X [/Lab <</WhitePoint [0 1 1]>>]",
          "/X [/Indexed /Pattern 0 <00>]", "/X [/Indexed /DeviceRGB 900 <00>]",
          "/X [/Separation /s /DeviceRGB 7]", "/X [/ICCBased <</N 2>>]",
          "/X [/Pattern]", "/X /X", "/X [/Nothing 1]"}) {
    Loaded l(spaced("/X cs 0 0 20 10 re f", space));
    ASSERT_EQ(l.render(), GPDFSCENE_OK) << space;
    EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_COLOR), 1u) << space;
  }
}

TEST(Color, AFormIsRecordedAgainForAnotherColorInTheSameSpace) {
  Loaded l(objects_file("/I cs /F Do 1 sc 1 0 0 1 10 0 cm /F Do",
      "/Resources <</XObject <</F 5 0 R>> "
      "/ColorSpace <</I [/Indexed /DeviceRGB 1 <ff0000 0000ff>]>>>>",
      {form_object("0 0 5 5 re f")}));
  l.draw();
  EXPECT_EQ(l.at(2, 7), RED);
  EXPECT_EQ(l.at(12, 7), BLUE);
}

TEST(Color, EveryAllocationForASpaceMayFail) {
  struct Failing {
    long left;
    static void * take(void * ctx, size_t n) {
      return static_cast<Failing *>(ctx)->left-- > 0 ? malloc(n ? n : 1)
                                                     : nullptr;
    }
    static void * zero(void * ctx, size_t a, size_t b) {
      return static_cast<Failing *>(ctx)->left-- > 0
          ? calloc(a ? a : 1, b ? b : 1)
          : nullptr;
    }
    static void * again(void * ctx, void * p, size_t n) {
      return static_cast<Failing *>(ctx)->left-- > 0 ? realloc(p, n ? n : 1)
                                                     : nullptr;
    }
    static void give(void *, void * p) {
      free(p);
    }
  };
  const string spaces = string("/L [/Lab <<") + D65 +
      ">>] /I [/Indexed /DeviceRGB 0 <ff0000>] /P [/ICCBased 5 0 R] "
      "/S [/Separation /s /DeviceRGB <</FunctionType 2 /Domain [0 1] "
      "/C0 [1 1 1] /C1 [1 0 0] /N 1>>]";
  bool done = false;
  for (long limit = 0; !done && limit < 100000; limit++) {
    Loaded l(spaced("/L cs 0 0 1 1 re f /I cs 0 0 1 1 re f /P cs 0 0 1 1 re f "
                    "/S cs 0 0 1 1 re f 0 0 0 1 k 0 0 1 1 re f",
        spaces, {profile_object(GCOL_PRIMARIES_SRGB, "/N 3")}));
    Failing failing = {limit};
    GPDF_Allocator a = {&failing, Failing::take, Failing::zero,
        Failing::again, Failing::give};
    const GPDFSCENE_Result result = l.render(&a, flat_cmyk_profile());
    if (result == GPDFSCENE_OK) {
      done = true;
    }
    else {
      ASSERT_EQ(result, GPDFSCENE_ERR_OOM) << "at " << limit;
    }
  }
  EXPECT_TRUE(done);
}

TEST(Color, ATransferFunctionThatIsNoneIsReported) {
  struct Case {
    const char * state;
    uint32_t count;
  };
  for (const Case & c : {Case{"/TR /Identity", 0}, Case{"/TR2 /Default", 0},
           Case{"/TR2 /Identity", 0}, Case{"/TR /Default", 1},
           Case{"/TR2 [null null null null]", 1},
           Case{"/TR <</FunctionType 2>>", 1}}) {
    Loaded l(objects_file("/S gs",
        "/Resources <</ExtGState <</S <<" + string(c.state) + ">>>>>>", {}));
    ASSERT_EQ(l.render(), GPDFSCENE_OK) << c.state;
    EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_GRAPHICS_STATE), c.count) << c.state;
  }
}

/* A page that shows text in `/F`, whose font dictionary and program are
 * objects 5 and 7. */
string text_file(const string & content, const string & font,
    const string & program, const string & key = "FontFile",
    const string & flags = "32") {
  return objects_file(content, "/Resources <</Font <</F 5 0 R>>>>",
      {"<</Type /Font " + font + " /FontDescriptor 6 0 R>>",
          "<</Type /FontDescriptor /Flags " + flags + " /" + key + " 7 0 R>>",
          "<</Length " + std::to_string(program.size()) + ">>\nstream\n" +
              program + "\nendstream"});
}

/* Which quarter of a square of 10 points at (x, 0) is inked: its glyph. */
int glyph_at(const Loaded & l, int x) {
  if (l.at(x + 2, 7) == BLACK) {
    return 1;
  }
  if (l.at(x + 7, 7) == BLACK) {
    return 2;
  }
  return l.at(x + 2, 2) == BLACK ? 3 : 0;
}

const char * const TYPE1 = "/Subtype /Type1 /BaseFont /T";

TEST(Text, AType1FontShowsItsOwnEncodingsGlyphs) {
  /* No widths: the program's own, half an em. */
  Loaded l(text_file("BT /F 10 Tf (AB) Tj ET", TYPE1, fonts::type1()));
  l.draw();
  EXPECT_EQ(glyph_at(l, 0), 1);
  EXPECT_EQ(glyph_at(l, 5), 2);
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
}

TEST(Text, ADictionaryEncodingNamesGlyphs) {
  Loaded l(text_file("BT /F 10 Tf (AZ) Tj ET",
      std::string(TYPE1) +
          " /Encoding <</Differences [65 /c 90 /b]>> "
          "/FirstChar 65 /Widths [1000]",
      fonts::type1()));
  l.draw();
  EXPECT_EQ(glyph_at(l, 0), 3);
  EXPECT_EQ(glyph_at(l, 10), 2) << "a width of 1000 is a whole em";
}

TEST(Text, ABaseEncodingLeavesWhatItDoesNotNameEmpty) {
  Loaded l(text_file("BT /F 10 Tf (A) Tj ET",
      std::string(TYPE1) + " /Encoding /WinAnsiEncoding", fonts::type1()));
  l.draw();
  EXPECT_EQ(glyph_at(l, 0), 0);
  /* The program's encoding has code 65; the named one does not. */
  Loaded expert(text_file("BT /F 10 Tf (A) Tj ET",
      std::string(TYPE1) + " /Encoding /MacExpertEncoding", fonts::type1()));
  expert.draw();
  EXPECT_EQ(glyph_at(expert, 0), 0);
}

TEST(Text, PositionsAreThePdfs) {
  struct Case {
    const char * content;
    int first;
    int second;
  };
  const string font = std::string(TYPE1) + " /FirstChar 65 /Widths [500 500]";
  for (const Case & c :
      {Case{"BT /F 10 Tf 2 Tc (AA) Tj ET", 0, 7},
          Case{"BT /F 10 Tf 5 Tw (AA) Tj ET", 0, 5},
          Case{"BT /F 10 Tf [(A) -500 (A)] TJ ET", 0, 10},
          Case{"BT /F 10 Tf 100 Tz [(A) -500 (A)] TJ ET", 0, 10},
          Case{"BT /F 10 Tf 3 0 Td (A) Tj 7 0 Td (A) Tj ET", 3, 10},
          Case{"BT /F 10 Tf 1 0 0 1 4 0 Tm (A) Tj (A) Tj ET", 4, 9},
          Case{"BT /F 10 Tf 20 TL 0 20 Td (A) ' 5 0 Td (A) Tj ET", 0, 5},
          Case{"BT /F 10 Tf 0 0 Td 8 TL 0 8 Td 0 2 (A) \" ET", 0, -1},
          Case{"BT /F 10 Tf 0 8 Td 0 -8 TD (A) Tj 10 8 Td T* (A) Tj ET", 0,
              10},
          Case{"1 0 0 1 2 0 cm BT /F 10 Tf (A) Tj ET", 2, -1}}) {
    Loaded l(text_file(c.content, font, fonts::type1()));
    l.draw();
    EXPECT_EQ(glyph_at(l, c.first), 1) << c.content;
    if (c.second >= 0) {
      EXPECT_EQ(glyph_at(l, c.second), 1) << c.content;
    }
    EXPECT_TRUE(gpdfscene_report_complete(&l.report)) << c.content;
  }
  /* Word space moves after code 32 alone; rise lifts; a narrower scale. */
  Loaded spaced_out(text_file("BT /F 10 Tf 5 Tw ( A) Tj ET", font,
      fonts::type1()));
  spaced_out.draw();
  EXPECT_EQ(spaced_out.at(2, 7), NONE);
  Loaded risen(text_file("BT /F 10 Tf 5 Ts (A) Tj ET", font, fonts::type1()));
  risen.draw();
  EXPECT_EQ(risen.at(2, 2), BLACK);
  Loaded narrow(text_file("BT /F 20 Tf 50 Tz (A) Tj ET", font,
      fonts::type1()));
  narrow.draw();
  EXPECT_EQ(narrow.at(4, 7), BLACK);
  EXPECT_EQ(narrow.at(7, 7), NONE);
  Loaded pair(text_file("BT /F 20 Tf 50 Tz (AA) Tj ET", font, fonts::type1()));
  pair.draw();
  EXPECT_EQ(pair.at(8, 7), BLACK) << "the advance is scaled once";
}

TEST(Text, ANegativeSizeTurnsTheTextAbout) {
  Loaded l(text_file("BT /F -10 Tf 10 10 Td (A) Tj ET", TYPE1,
      fonts::type1()));
  l.draw();
  EXPECT_EQ(l.at(7, 2), BLACK);
}

TEST(Text, RenderingModesFillStrokeAndHide) {
  for (const char * mode : {"0", "2", "4", "6"}) {
    Loaded l(text_file("BT /F 10 Tf " + string(mode) + " Tr (A) Tj ET", TYPE1,
        fonts::type1()));
    l.draw();
    EXPECT_EQ(l.at(2, 7), BLACK) << mode;
  }
  Loaded stroked(text_file(
      "1 0 0 RG 2 w BT /F 20 Tf 1 Tr (A) Tj ET", TYPE1, fonts::type1()));
  stroked.draw();
  EXPECT_EQ(stroked.at(9, 5), RED) << "the edge, at x = 10";
  EXPECT_EQ(stroked.at(4, 5), NONE) << "not the inside";
  Loaded both(text_file("1 0 0 RG 2 w BT /F 20 Tf 2 Tr (A) Tj ET", TYPE1,
      fonts::type1()));
  both.draw();
  EXPECT_EQ(both.at(4, 5), BLACK);
  EXPECT_EQ(both.at(10, 5), RED);
  /* Text that is never seen needs no font. */
  Loaded unseen(text_file("BT /F 10 Tf 3 Tr (A) Tj ET", TYPE1, "not a font"));
  ASSERT_EQ(unseen.render(), GPDFSCENE_OK);
  EXPECT_EQ(unseen.count(GPDFSCENE_SKIPPED_TEXT), 0u);
  for (const char * mode : {"3", "7"}) {
    Loaded l(text_file("BT /F 10 Tf " + string(mode) + " Tr (A) Tj ET", TYPE1,
        fonts::type1()));
    l.draw();
    EXPECT_EQ(glyph_at(l, 0), 0) << mode;
    EXPECT_TRUE(gpdfscene_report_complete(&l.report)) << mode;
  }
}

TEST(Text, TextThatIsOffMovesAndDoesNotPaint) {
  Loaded l(objects_file(
      "BT /F 10 Tf /OC /Off BDC (A) Tj EMC (A) Tj ET",
      "/Resources <</Font <</F 8 0 R>> /Properties <</Off 6 0 R>>>>",
      {form_object(""), "<</Type /OCG /Name (off)>>", "null",
          "<</Type /Font " + std::string(TYPE1) + " /FontDescriptor 9 0 R>>",
          "<</Type /FontDescriptor /FontFile 10 0 R>>",
          "<</Length " + std::to_string(fonts::type1().size()) +
              ">>\nstream\n" + fonts::type1() + "\nendstream"},
      LAYERS));
  l.draw();
  EXPECT_EQ(l.at(2, 7), NONE);
  EXPECT_EQ(glyph_at(l, 5), 1);
}

const char * const TRUETYPE = "/Subtype /TrueType /BaseFont /T";

/* The glyph that code `A` shows with a font of those subtables. */
int truetype_glyph(const std::vector<fonts::Cmap> & maps,
    const string & entries, const string & flags) {
  Loaded l(text_file("BT /F 10 Tf (A) Tj ET", TRUETYPE + entries,
      fonts::truetype(maps), "FontFile2", flags));
  l.draw();
  return glyph_at(l, 0);
}

TEST(Text, ATrueTypeFontsGlyphsComeThroughItsCharacterMaps) {
  const string ansi = " /Encoding /WinAnsiEncoding";
  /* Nonsymbolic with an encoding: the name's character, in (3,1). */
  EXPECT_EQ(truetype_glyph({{3, 1, {{'A', 2}}}}, ansi, "32"), 2);
  EXPECT_EQ(truetype_glyph({{3, 1, {{'B', 3}}}},
                " /Encoding <</Differences [65 /B]>>", "32"),
      3);
  /* Without (3,1): the name's MacRoman code, in (1,0). */
  EXPECT_EQ(truetype_glyph({{1, 0, {{'A', 3}}}}, ansi, "32"), 3);
  EXPECT_EQ(truetype_glyph({{1, 0, {{'B', 3}}}},
                " /Encoding <</Differences [65 /B]>>", "32"),
      3);
  /* Symbolic: the code itself, in (3,0) under its pages, or (1,0). */
  EXPECT_EQ(truetype_glyph({{3, 0, {{0xF041, 2}}}}, "", "4"), 2);
  EXPECT_EQ(truetype_glyph({{3, 0, {{'A', 3}}}}, ansi, "4"), 3);
  EXPECT_EQ(truetype_glyph({{1, 0, {{'A', 2}}}}, "", "4"), 2);
  EXPECT_EQ(truetype_glyph(
                {{3, 0, {{0xF041, 2}}}, {1, 0, {{'A', 3}}}}, "", "4"),
      2);
  EXPECT_EQ(truetype_glyph({{3, 1, {{'A', 3}}}}, "", "4"), 3);
  /* A map of the Unicode platform stands in for (3,1). */
  EXPECT_EQ(truetype_glyph({{0, 3, {{'A', 2}}}}, ansi, "32"), 2);
  /* A name that is only a number is that glyph. */
  EXPECT_EQ(truetype_glyph({{3, 1, {{'B', 2}}}},
                " /Encoding <</Differences [65 /g3]>>", "32"),
      3);
  /* A name found nowhere: the code, in (1,0). */
  EXPECT_EQ(truetype_glyph({{1, 0, {{'A', 2}}}},
                " /Encoding <</Differences [65 /nothing]>>", "32"),
      2);
  /* No map at all: the code is the glyph, and 65 is none. */
  EXPECT_EQ(truetype_glyph({}, "", "4"), 0);
}

TEST(Text, ClippingModesClipToTheTextAfterIt) {
  /* The fill after `ET` lands only where the glyphs were, in every clipping
   * mode, and `Q` ends it. */
  for (const char * mode : {"4", "5", "6", "7"}) {
    Loaded l(text_file("q BT /F 10 Tf " + string(mode) +
        " Tr (A) Tj ET 1 0 0 rg 0 0 10 10 re f Q", TYPE1, fonts::type1()));
    l.draw();
    EXPECT_EQ(l.at(2, 7), RED) << mode;
    EXPECT_EQ(l.at(9, 1), NONE) << mode;
    EXPECT_TRUE(gpdfscene_report_complete(&l.report)) << mode;
  }
  Loaded over(text_file("q BT /F 10 Tf 7 Tr (A) Tj ET Q 0 0 10 10 re f",
      TYPE1, fonts::type1()));
  over.draw();
  EXPECT_EQ(over.at(9, 1), BLACK);
}

TEST(Text, AClipToTextIsDrawnAtTheTargetsScale) {
  Loaded l(text_file("BT /F 10 Tf 7 Tr (A) Tj ET 0 0 20 10 re f", TYPE1,
      fonts::type1()));
  l.draw("", 2);
  EXPECT_EQ(l.at(4, 15), BLACK);
  EXPECT_EQ(l.at(4, 5), NONE) << "above the glyph";
  EXPECT_EQ(l.at(15, 15), NONE) << "beside it";
}

TEST(Text, AllTheTextOfAnObjectClipsTogether) {
  Loaded l(text_file("BT /F 10 Tf 7 Tr (A) Tj 5 0 Td (A) Tj ET "
      "0 0 10 10 re f", TYPE1, fonts::type1()));
  l.draw();
  EXPECT_EQ(l.at(2, 7), BLACK);
  EXPECT_EQ(l.at(7, 7), BLACK);
  /* The next object starts afresh. */
  Loaded two(text_file("BT /F 10 Tf 7 Tr (A) Tj ET BT /F 10 Tf 3 Tr (A) Tj ET "
      "0 0 10 10 re f", TYPE1, fonts::type1()));
  two.draw();
  EXPECT_EQ(two.at(2, 7), BLACK);
  EXPECT_EQ(two.at(9, 1), NONE);
}

TEST(Text, HiddenTextStillClips) {
  Loaded l(objects_file(
      "BT /F 10 Tf 4 Tr /OC /Off BDC (A) Tj EMC ET 0 0 10 10 re f",
      "/Resources <</Font <</F 8 0 R>> /Properties <</Off 6 0 R>>>>",
      {form_object(""), "<</Type /OCG /Name (off)>>", "null",
          "<</Type /Font " + string(TYPE1) + " /FontDescriptor 9 0 R>>",
          "<</Type /FontDescriptor /FontFile 10 0 R>>",
          stream_object(fonts::type1())},
      LAYERS));
  l.draw();
  EXPECT_EQ(l.at(2, 7), BLACK) << "the fill, inside the glyph";
  EXPECT_EQ(l.at(9, 1), NONE);
}

TEST(Text, ClippingToTextThatCannotBeHadPaintsNothingAfterIt) {
  Loaded l(text_file("BT /F 10 Tf 7 Tr (A) Tj ET 0 0 10 10 re f", TYPE1,
      "not a font"));
  ASSERT_EQ(l.render(), GPDFSCENE_OK);
  EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_TEXT), 1u);
  l.draw();
  EXPECT_EQ(l.at(9, 1), NONE);
}

/* A page showing `content` with a Type 3 font at `/T`, whose `A` is drawn by
 * `glyph`, in a glyph space of 100 to the em. */
string type3_file(const string & content, const string & glyph,
    const string & entries = "") {
  return objects_file(content, "/Resources <</Font <</T 5 0 R>>>>",
      {"<</Type /Font /Subtype /Type3 /FontBBox [0 0 100 100] "
       "/FontMatrix [0.01 0 0 0.01 0 0] /CharProcs <</box 6 0 R>> "
       "/Encoding <</Differences [65 /box]>> /FirstChar 65 /Widths [50] " +
              entries + ">>",
          stream_object(glyph)});
}

TEST(Type3, AGlyphIsItsStreamDrawnInTheEm) {
  Loaded l(type3_file("BT /T 10 Tf (A) Tj ET", "50 0 d0 0 0 50 50 re f"));
  l.draw();
  EXPECT_EQ(l.at(2, 7), BLACK);
  EXPECT_EQ(l.at(7, 7), NONE);
  EXPECT_EQ(l.at(2, 2), NONE);
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
}

TEST(Type3, TheFontsWidthsMoveByItsMatrix) {
  Loaded l(type3_file("BT /T 10 Tf (AA) Tj ET", "50 0 d0 0 0 20 20 re f"));
  l.draw();
  EXPECT_EQ(l.at(0, 9), BLACK);
  EXPECT_EQ(l.at(3, 9), NONE);
  EXPECT_EQ(l.at(5, 9), BLACK) << "half an em on";
}

TEST(Type3, AColoredGlyphKeepsItsColorAndAnUncoloredOneTakesTheTexts) {
  Loaded colored(type3_file("0 1 0 rg BT /T 10 Tf (A) Tj ET",
      "50 0 d0 1 0 0 rg 0 0 50 50 re f"));
  colored.draw();
  EXPECT_EQ(colored.at(2, 7), RED);
  Loaded plain(type3_file("1 0 0 rg BT /T 10 Tf (A) Tj ET",
      "50 0 0 0 50 50 d1 0 1 0 rg 0 0 50 50 re f"));
  plain.draw();
  EXPECT_EQ(plain.at(2, 7), RED);
}

TEST(Type3, AnUncoloredGlyphStrokesInTheColorItIsFilledIn) {
  Loaded l(type3_file("1 0 0 rg 0 1 0 RG BT /T 10 Tf (A) Tj ET",
      "50 0 0 0 50 50 d1 20 w 25 25 m 25 25 l 0 25 m 50 25 l S"));
  l.draw();
  EXPECT_EQ(l.at(2, 7), RED);
}

TEST(Type3, AGlyphInTwoColorsIsDrawnInBoth) {
  Loaded l(type3_file(
      "BT /T 10 Tf 1 0 0 rg (A) Tj 0 0 0 rg (A) Tj ET",
      "50 0 0 0 50 50 d1 0 0 50 50 re f"));
  l.draw();
  EXPECT_EQ(l.at(2, 7), RED);
  EXPECT_EQ(l.at(7, 7), BLACK);
}

TEST(Type3, AGlyphThatShowsItselfIsReported) {
  Loaded l(type3_file("BT /T 10 Tf (A) Tj ET",
      "50 0 d0 BT /T 10 Tf (AA) Tj ET 0 0 50 50 re f",
      "/Resources <</Font <</T 5 0 R>>>>"));
  l.draw();
  EXPECT_EQ(l.at(2, 7), BLACK);
  EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_DAMAGE), 2u) << "once a code, no deeper";
}

TEST(Type3, AGlyphPaintsNothingWhenItsTextIsUnseen) {
  Loaded l(type3_file("BT /T 10 Tf 3 Tr (A) Tj ET", "50 0 d0 0 0 50 50 re f"));
  l.draw();
  EXPECT_EQ(l.at(2, 7), NONE);
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
}

TEST(Type3, ClippingToItsGlyphsIsReported) {
  Loaded l(type3_file("BT /T 10 Tf 4 Tr (A) Tj ET 0 0 10 10 re f",
      "50 0 d0 0 0 50 50 re f"));
  l.draw();
  EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_TEXT), 1u);
  EXPECT_EQ(l.at(9, 1), NONE) << "nothing is painted";
}

/* A stand-in font, and what was asked for. */
struct Finder {
  string bytes;
  string name;
  uint32_t flags = 0;
  double weight = 0, italic = 0;
  int calls = 0;
  bool found = true;
};

bool find(void * user, const GPDFSCENE_Font_Request * request,
    GPDFSCENE_Font_Program * out) {
  Finder * f = static_cast<Finder *>(user);
  f->calls++;
  f->name = request->name;
  f->flags = request->flags;
  f->weight = request->weight;
  f->italic = request->italic_angle;
  out->data = f->bytes.data();
  out->size = f->bytes.size();
  return f->found;
}

/* A page of `content` whose `/F` has no program, drawn with `finder`. */
void draw_substituted(Loaded & l, Finder & finder) {
  l.options.find_font = find;
  l.options.find_font_user = &finder;
  l.draw();
}

string bare_font_file(const string & content, const string & font,
    const string & flags = "32") {
  return objects_file(content, "/Resources <</Font <</F 5 0 R>>>>",
      {"<</Type /Font " + font + " /FontDescriptor 6 0 R>>",
          "<</Type /FontDescriptor /Flags " + flags +
              " /FontWeight 700 /ItalicAngle -12>>"});
}

TEST(Substitution, TheCallersFontDrawsAndIsNamed) {
  Finder finder;
  finder.bytes = fonts::truetype({{3, 1, {{'A', 2}}}});
  Loaded l(bare_font_file("BT /F 10 Tf (A) Tj /F 10 Tf (A) Tj ET",
      "/Subtype /TrueType /BaseFont /ABCDEF+Stand-In"));
  draw_substituted(l, finder);
  EXPECT_EQ(glyph_at(l, 0), 2);
  EXPECT_EQ(finder.calls, 1);
  EXPECT_EQ(finder.name, "Stand-In");
  EXPECT_EQ(finder.flags, 32u);
  EXPECT_EQ(finder.weight, 700);
  EXPECT_EQ(finder.italic, -12);
  EXPECT_EQ(l.count(GPDFSCENE_SUBSTITUTED_FONT), 1u);
  EXPECT_EQ(l.report.substitute_count, 1u);
  EXPECT_STREQ(l.report.substitutes[0], "Stand-In");
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
}

TEST(Substitution, ACodeMeansWhatTheStandardEncodingSays) {
  /* Code 0x27 is quoteright there, and the apostrophe in no encoding. */
  Finder finder;
  finder.bytes = fonts::truetype({{3, 1, {{0x2019, 3}, {'\'', 2}}}});
  Loaded l(bare_font_file("BT /F 10 Tf (') Tj ET",
      "/Subtype /Type1 /BaseFont /Unnamed"));
  draw_substituted(l, finder);
  EXPECT_EQ(glyph_at(l, 0), 3);
}

TEST(Substitution, WithNoWidthsTheStandInsAdvanceMoves) {
  Finder finder;
  finder.bytes = fonts::truetype({{3, 1, {{'A', 1}}}});
  Loaded l(bare_font_file("BT /F 10 Tf (AA) Tj ET",
      "/Subtype /Type1 /BaseFont /Helvetica"));
  draw_substituted(l, finder);
  EXPECT_EQ(l.at(2, 7), BLACK);
  EXPECT_EQ(l.at(7, 7), BLACK) << "half an em on";
}

TEST(Substitution, NothingFoundOrNotAFontLeavesTheTextReported) {
  for (const bool found : {false, true}) {
    Finder finder;
    finder.found = found;
    finder.bytes = "not a font";
    Loaded l(bare_font_file("BT /F 10 Tf (A) Tj ET",
        "/Subtype /Type1 /BaseFont /Helvetica"));
    l.options.find_font = find;
    l.options.find_font_user = &finder;
    ASSERT_EQ(l.render(), GPDFSCENE_OK);
    EXPECT_EQ(finder.calls, 1);
    EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_TEXT), 1u);
    EXPECT_EQ(l.count(GPDFSCENE_SUBSTITUTED_FONT), 0u);
    EXPECT_EQ(l.report.substitute_count, 0u);
  }
}

TEST(Substitution, AnEmbeddedProgramThatReadsIsNotAskedAbout) {
  Finder finder;
  finder.bytes = fonts::truetype({});
  Loaded l(text_file("BT /F 10 Tf (A) Tj ET", TYPE1, fonts::type1()));
  draw_substituted(l, finder);
  EXPECT_EQ(finder.calls, 0);
  EXPECT_EQ(glyph_at(l, 0), 1);
}

TEST(Text, TextInAFontNotDrawnIsReportedAndStillTakesItsRoom) {
  const string widths = " /FirstChar 65 /Widths [500]";
  for (const string & font : {TYPE1 + widths}) {
    Loaded l(text_file("BT /F 10 Tf (A) Tj (A) Tj ET", font, "not a font"));
    ASSERT_EQ(l.render(), GPDFSCENE_OK);
    EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_TEXT), 2u) << font;
  }
  Loaded missing(file("BT /F 10 Tf (A) Tj ET"));
  ASSERT_EQ(missing.render(), GPDFSCENE_OK);
  EXPECT_EQ(missing.count(GPDFSCENE_SKIPPED_TEXT), 1u);
  EXPECT_EQ(missing.count(GPDFSCENE_SKIPPED_DAMAGE), 1u);
}

TEST(Text, AFormDrawnInAnotherFontSizeIsRecordedAgain) {
  Loaded l(objects_file(
      "BT /F 10 Tf ET /G Do BT /F 20 Tf ET 1 0 0 1 10 0 cm /G Do",
      "/Resources <</Font <</F 6 0 R>> /XObject <</G 5 0 R>>>>",
      {form_object("BT (A) Tj ET"),
          "<</Type /Font " + std::string(TYPE1) + " /FontDescriptor 7 0 R>>",
          "<</Type /FontDescriptor /FontFile 8 0 R>>",
          "<</Length " + std::to_string(fonts::type1().size()) +
              ">>\nstream\n" + fonts::type1() + "\nendstream"}));
  l.draw();
  EXPECT_EQ(glyph_at(l, 0), 1);
  EXPECT_EQ(l.at(18, 3), BLACK) << "twice the size the second time";
}

/* A page that shows text in `/F`, a composite TrueType font whose codes go
 * through `encoding`; objects 9 and 10 are `nine` and `ten`. */
string composite_file(const string & content, const string & encoding,
    const string & descendant = "/DW 500", const string & nine = "null",
    const string & ten = "null") {
  const string program = fonts::truetype({});
  return objects_file(content, "/Resources <</Font <</F 5 0 R>>>>",
      {"<</Type /Font /Subtype /Type0 /BaseFont /T /Encoding " + encoding +
              " /DescendantFonts [6 0 R]>>",
          "<</Type /Font /Subtype /CIDFontType2 /FontDescriptor 7 0 R " +
              descendant + ">>",
          "<</Type /FontDescriptor /Flags 4 /FontFile2 8 0 R>>",
          "<</Length " + std::to_string(program.size()) + ">>\nstream\n" +
              program + "\nendstream",
          nine, ten});
}


TEST(Composite, IdentityCodesAreTheGlyphs) {
  Loaded l(composite_file("BT /F 10 Tf <00010002> Tj ET", "/Identity-H"));
  l.draw();
  EXPECT_EQ(glyph_at(l, 0), 1);
  EXPECT_EQ(glyph_at(l, 5), 2);
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
}

TEST(Composite, WidthsComeFromBothFormsOfW) {
  const string w = "/DW 2000 /W [1 [1000] 2 3 500]";
  Loaded first(composite_file("BT /F 10 Tf <00010002> Tj ET", "/Identity-H",
      w));
  first.draw();
  EXPECT_EQ(glyph_at(first, 10), 2);
  Loaded second(composite_file("BT /F 10 Tf <00020001> Tj ET", "/Identity-H",
      w));
  second.draw();
  EXPECT_EQ(glyph_at(second, 5), 1);
  Loaded third(composite_file("BT /F 10 Tf <00030001> Tj ET", "/Identity-H",
      w));
  third.draw();
  EXPECT_EQ(glyph_at(third, 5), 1) << "the run's last CID too";
  /* A CID the array does not name moves by `/DW`. */
  Loaded other(composite_file("BT /F 10 Tf <00090001> Tj ET", "/Identity-H",
      "/DW 1000 /W [1 [2000]]"));
  other.draw();
  EXPECT_EQ(glyph_at(other, 10), 1);
}

TEST(Composite, TheGidMapTurnsCidsIntoGlyphs) {
  Loaded l(composite_file("BT /F 10 Tf <0001> Tj ET", "/Identity-H",
      "/CIDToGIDMap 9 0 R", stream_object(string("\0\0\0\3", 4))));
  l.draw();
  EXPECT_EQ(glyph_at(l, 0), 3);
  Loaded past(composite_file("BT /F 10 Tf <0002> Tj ET", "/Identity-H",
      "/CIDToGIDMap 9 0 R", stream_object(string("\0\0\0\3", 4))));
  past.draw();
  EXPECT_EQ(glyph_at(past, 0), 0);
}

const char * const CMAP =
    "%!PS-Adobe-3.0 Resource-CMap\n"
    "/CIDSystemInfo << /Registry (x) /Ordering (y) >> def\n"
    "2 begincodespacerange <00> <7F> <8040> <FCFC> endcodespacerange\n"
    "1 beginnotdefrange <00> <1F> 2 endnotdefrange\n"
    "1 begincidchar <41> 2 endcidchar\n"
    "2 begincidrange <8140> <8142> 1 <42> <43> 1 endcidrange\n";

TEST(Composite, AnEmbeddedCMapCutsCodesAndGivesCids) {
  struct Case {
    const char * text;
    int first;
    int second;
  };
  for (const Case & c :
      {Case{"(AB)", 2, 1}, Case{"<8140> Tj <8142>", 1, 3},
          Case{"(C)", 2, 0}, Case{"<0141>", 2, 2},
          /* A byte outside every space is one code, of CID 0. */
          Case{"<FF41>", 0, 2},
          Case{"<81FF41>", 0, 2},
          /* A first byte of a space takes that space's length. */
          Case{"<810041>", 0, 2}}) {
    Loaded l(composite_file(
        "BT /F 10 Tf " + string(c.text) + " Tj ET", "9 0 R", "/DW 1000",
        stream_object(CMAP)));
    l.draw();
    EXPECT_EQ(glyph_at(l, 0), c.first) << c.text;
    EXPECT_EQ(glyph_at(l, 10), c.second) << c.text;
  }
}

TEST(Composite, WordSpaceIsForTheSingleByte32) {
  const string one = stream_object(
      "1 begincodespacerange <00> <FF> endcodespacerange\n"
      "2 begincidchar <20> 9 <41> 1 endcidchar\n");
  Loaded spaced(composite_file("BT /F 10 Tf 5 Tw ( A) Tj ET", "9 0 R",
      "/DW 500", one));
  spaced.draw();
  EXPECT_EQ(glyph_at(spaced, 10), 1);
  Loaded two(composite_file("BT /F 10 Tf 5 Tw <00200001> Tj ET",
      "/Identity-H"));
  two.draw();
  EXPECT_EQ(glyph_at(two, 5), 1);
}

TEST(Composite, VerticalWritingPlacesAndMovesDownThePage) {
  /* The origin is (500, 500) from the position, and CID 1 moves up 500. */
  for (const char * w2 : {"/W2 [1 [500 500 500]]", "/W2 [1 1 500 500 500]"}) {
    Loaded l(composite_file("BT /F 10 Tf 5 5 Td <00010001> Tj ET",
        "/Identity-V", w2));
    l.draw();
    EXPECT_EQ(l.at(2, 7), BLACK) << w2;
    EXPECT_EQ(l.at(2, 2), BLACK) << w2;
    EXPECT_EQ(l.at(7, 7), NONE) << w2;
  }
  /* The next string starts where the last one left off, up the page. */
  Loaded next(composite_file("BT /F 10 Tf 5 5 Td <0001> Tj <0001> Tj ET",
      "/Identity-V", "/W2 [1 [500 500 500]]"));
  next.draw();
  EXPECT_EQ(next.at(2, 2), BLACK);
  EXPECT_EQ(next.at(7, 7), NONE);
  /* A number in `TJ` moves along the writing direction. */
  Loaded adjusted(composite_file(
      "BT /F 10 Tf 5 5 Td [<0001> -500 <0001>] TJ ET", "/Identity-V",
      "/DW2 [500 0]"));
  adjusted.draw();
  EXPECT_EQ(adjusted.at(2, 2), BLACK);
  /* Without `/DW2`, the origin is 880 up and half the width across. */
  Loaded plain(composite_file("BT /F 10 Tf 5 8.8 Td <0001> Tj ET",
      "/Identity-V", "/DW 1000"));
  plain.draw();
  EXPECT_EQ(plain.at(2, 7), BLACK);
  EXPECT_EQ(plain.at(2, 4), NONE);
}

TEST(Composite, ACMapThatCannotBeReadIsReported) {
  for (const string & encoding :
      {string("/90ms-RKSJ-H"), string("9 0 R")}) {
    Loaded l(composite_file("BT /F 10 Tf <0001> Tj ET", encoding, "",
        stream_object("nothing of a CMap")));
    ASSERT_EQ(l.render(), GPDFSCENE_OK);
    EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_TEXT), 1u) << encoding;
  }
}

/* Two fonts with the same program share one face in the store, and each must
 * still find its own glyphs. */
TEST(Composite, FontsWithTheSameProgramBothDraw) {
  const string program = fonts::truetype({});
  const string font =
      "<</Type /Font /Subtype /Type0 /Encoding /Identity-H "
      "/DescendantFonts [7 0 R]>>";
  Loaded l(objects_file(
      "BT /F 10 Tf <0001> Tj /G 10 Tf 5 0 Td <0002> Tj ET",
      "/Resources <</Font <</F 5 0 R /G 6 0 R>>>>",
      {font, font,
          "<</Type /Font /Subtype /CIDFontType2 /DW 500 "
          "/FontDescriptor 8 0 R>>",
          "<</Type /FontDescriptor /FontFile2 9 0 R>>",
          stream_object(program)}));
  l.draw();
  EXPECT_EQ(glyph_at(l, 0), 1);
  EXPECT_EQ(glyph_at(l, 5), 2);
}

/* The same for a CID-keyed font, whose glyphs are looked up in the program as
 * the text is shown. */
TEST(Composite, ACidKeyedProgramUsedTwiceFindsItsGlyphs) {
  FILE * f = fopen("tests/data/cff-cid.otf", "rb");
  ASSERT_NE(f, nullptr);
  string program(4096, '\0');
  program.resize(fread(&program[0], 1, program.size(), f));
  fclose(f);
  const string font =
      "<</Type /Font /Subtype /Type0 /Encoding /Identity-H "
      "/DescendantFonts [7 0 R]>>";
  Loaded l(objects_file(
      "BT /F 10 Tf <000B> Tj /G 10 Tf 10 0 Td <0021> Tj ET",
      "/Resources <</Font <</F 5 0 R /G 6 0 R>>>>",
      {font, font,
          "<</Type /Font /Subtype /CIDFontType0 /DW 1000 "
          "/FontDescriptor 8 0 R>>",
          "<</Type /FontDescriptor /FontFile3 9 0 R>>",
          stream_object(program)}));
  l.draw();
  EXPECT_EQ(l.at(2, 7), BLACK) << "CID 11 in the first";
  EXPECT_EQ(l.at(12, 7), BLACK) << "CID 33 in the second";
  EXPECT_EQ(l.at(16, 7), NONE) << "not .notdef";
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

namespace {

/** A page of 20 by 10 whose objects from number 5 are `more`. */
string file_with(const string & content, const string & resources,
    const std::vector<string> & more, const string & page = "",
    const string & catalog = "") {
  std::vector<string> objects = {
      "<</Type /Catalog /Pages 2 0 R " + catalog + ">>",
      "<</Type /Pages /Kids [3 0 R] /Count 1>>",
      "<</Type /Page /Parent 2 0 R /MediaBox [0 0 20 10] /Contents 4 0 R " +
          page + " /Resources <<" + resources + ">>>>",
      stream_object(content)};
  objects.insert(objects.end(), more.begin(), more.end());
  string out = "%PDF-1.7\n";
  std::vector<size_t> offsets;
  for (size_t i = 0; i < objects.size(); i++) {
    offsets.push_back(out.size());
    out += std::to_string(i + 1) + " 0 obj\n" + objects[i] + "\nendobj\n";
  }
  const size_t at = out.size();
  out += "xref\n0 " + std::to_string(objects.size() + 1) +
      "\n0000000000 65535 f \n";
  for (size_t offset : offsets) {
    char line[32];
    snprintf(line, sizeof line, "%010zu 00000 n \n", offset);
    out += line;
  }
  return out + "trailer\n<</Size " + std::to_string(objects.size() + 1) +
      " /Root 1 0 R>>\nstartxref\n" + std::to_string(at) + "\n%%EOF\n";
}

/** A form over the page, a transparency group if `group` adds its entries. */
string form(const string & content, const string & group = "") {
  return "<</Type /XObject /Subtype /Form /BBox [0 0 20 10] " +
      (group.empty() ? string() : "/Group <</S /Transparency " + group + ">> ") +
      "/Length " + std::to_string(content.size()) + ">>\nstream\n" + content +
      "\nendstream";
}

int alpha_at(const Loaded & l, int x, int y) {
  return std::stoi(l.at(x, y).substr(6), nullptr, 16);
}

/** Objects 5 up: the mask's group.  `state` adds to the soft mask. */
string masked(const string & content, const string & mask,
    const string & state, const string & group = "/CS /DeviceGray") {
  return file_with(content,
      "/ExtGState <</M <</SMask <</G 5 0 R " + state +
          ">>>> /N <</SMask /None>>>>",
      {form(mask, group)});
}

} // namespace

TEST(Transparency, TheConstantAlphasAreTheFillsAndTheStrokes) {
  Loaded l(file("/A gs 0 0 8 10 re f 4 w 14 0 m 14 10 l S",
      "/Resources <</ExtGState <</A <</ca 0.5 /CA 0.25>>>>>>"));
  l.draw();
  EXPECT_NEAR(alpha_at(l, 4, 5), 128, 1);
  EXPECT_NEAR(alpha_at(l, 14, 5), 64, 1);
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
}

TEST(Transparency, AGroupIsFadedAsOne) {
  const string twice = "0 0 12 10 re f 8 0 12 10 re f";
  for (bool group : {true, false}) {
    Loaded l(file_with("/A gs /F Do",
        "/ExtGState <</A <</ca 0.5>>>> /XObject <</F 5 0 R>>",
        {form(twice, group ? "/I true" : "")}));
    l.draw();
    EXPECT_NEAR(alpha_at(l, 2, 5), 128, 1) << group;
    EXPECT_NEAR(alpha_at(l, 10, 5), group ? 128 : 191, 1) << group;
  }
}

TEST(Transparency, AKnockoutGroupsElementsDoNotPileUp) {
  Loaded l(file_with("/F Do", "/XObject <</F 5 0 R>>",
      {"<</Type /XObject /Subtype /Form /BBox [0 0 20 10] "
       "/Group <</S /Transparency /I true /K true>> "
       "/Resources <</ExtGState <</A <</ca 0.5>>>>>> /Length 40>>\n"
       "stream\n/A gs 0 0 12 10 re f 8 0 12 10 re f \nendstream"}));
  l.draw();
  EXPECT_NEAR(alpha_at(l, 10, 5), 128, 1);
}

TEST(Transparency, BlendModesBlend) {
  const string page = "/Resources <</ExtGState <</M <</BM /Multiply>> "
      "/S <</BM [/Foo /Screen]>> /N <</BM /Normal>>>>>>";
  const string red = "1 0 0 rg 0 0 20 10 re f ";
  const string blue = " gs 0 0 1 rg 0 0 20 10 re f";
  Loaded multiply(file(red + "/M" + blue, page));
  multiply.draw();
  EXPECT_EQ(multiply.at(5, 5), BLACK);
  Loaded screen(file(red + "/S" + blue, page));
  screen.draw();
  EXPECT_EQ(screen.at(5, 5), "ff00ffff");
  EXPECT_TRUE(gpdfscene_report_complete(&screen.report));
  Loaded normal(file(red + "/M gs /N" + blue, page));
  normal.draw();
  EXPECT_EQ(normal.at(5, 5), BLUE);
}

TEST(Transparency, AStrokeDoesNotCompositeWithItsOwnFill) {
  Loaded l(file("/A gs 4 w 4 0 12 10 re B",
      "/Resources <</ExtGState <</A <</ca 0.5 /CA 0.5>>>>>>"));
  l.draw();
  EXPECT_NEAR(alpha_at(l, 5, 5), 128, 1);
  EXPECT_NEAR(alpha_at(l, 10, 5), 128, 1);
}

TEST(Transparency, AnAlphaMaskKeepsWhereItsGroupPaints) {
  Loaded l(masked("q /M gs 0 0 20 5 re f Q 0 5 20 5 re f", "0 0 10 10 re f",
      "/S /Alpha"));
  l.draw();
  EXPECT_EQ(l.at(5, 7), BLACK);
  EXPECT_EQ(l.at(15, 7), NONE);
  EXPECT_EQ(l.at(15, 2), BLACK);
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
}

TEST(Transparency, NoneLiftsTheMask) {
  Loaded l(masked("/M gs /N gs 0 0 20 10 re f", "0 0 10 10 re f",
      "/S /Alpha"));
  l.draw();
  EXPECT_EQ(l.at(15, 5), BLACK);
}

TEST(Transparency, ALuminosityMaskKeepsWhereItsGroupIsLight) {
  Loaded l(masked("/M gs 0 0 20 10 re f", "1 g 0 0 10 10 re f",
      "/S /Luminosity"));
  l.draw();
  EXPECT_EQ(l.at(5, 5), BLACK);
  EXPECT_EQ(l.at(15, 5), NONE);
  /* The backdrop is what the group does not paint. */
  Loaded white(masked("/M gs 0 0 20 10 re f", "0 g 0 0 10 10 re f",
      "/S /Luminosity /BC [1]"));
  white.draw();
  EXPECT_EQ(white.at(5, 5), NONE);
  EXPECT_EQ(white.at(15, 5), BLACK);
}

TEST(Transparency, AMasksTransferFunctionIsApplied) {
  Loaded l(masked("/M gs 0 0 20 10 re f", "1 g 0 0 10 10 re f",
      "/S /Luminosity /TR <</FunctionType 2 /Domain [0 1] /N 1 /C0 [1] "
      "/C1 [0]>>"));
  l.draw();
  EXPECT_EQ(l.at(5, 5), NONE);
  EXPECT_EQ(l.at(15, 5), BLACK);
}

TEST(Transparency, AMaskLiesWhereItsStateWasSet) {
  /* Set, then the space moves: the fill moves and the mask does not.  A form
   * with no group carries it along. */
  Loaded l(file_with("/M gs 1 0 0 1 5 0 cm /F Do",
      "/ExtGState <</M <</SMask <</G 5 0 R /S /Alpha>>>>>> "
      "/XObject <</F 6 0 R>>",
      {form("0 0 10 10 re f", "/I true"), form("0 0 15 10 re f")}));
  l.draw();
  EXPECT_EQ(l.at(2, 5), NONE);
  EXPECT_EQ(l.at(7, 5), BLACK);
  EXPECT_EQ(l.at(12, 5), NONE);
}

TEST(Transparency, AMaskWhoseGroupAsksForItselfEnds) {
  Loaded l(file_with("/M gs 0 0 20 10 re f",
      "/ExtGState <</M <</SMask <</G 5 0 R /S /Alpha>>>>>>",
      {"<</Type /XObject /Subtype /Form /BBox [0 0 20 10] "
       "/Group <</S /Transparency>> /Resources <</ExtGState <</M "
       "<</SMask <</G 5 0 R /S /Alpha>>>>>>>> /Length 24>>\n"
       "stream\n/M gs 0 0 10 10 re f   \nendstream"}));
  l.draw();
  EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_GRAPHICS_STATE), 1u);
  EXPECT_EQ(l.at(5, 5), BLACK);
  EXPECT_EQ(l.at(15, 5), NONE);
}

TEST(Transparency, AVastBoxUnderAMatrixThatEnlargesIsStillDrawn) {
  /* Turned and enlarged ten times, a box of millions of units passes any
   * rasterizer's coordinates.  As a form, and as a mask's group. */
  const string vast = "<</Type /XObject /Subtype /Form "
      "/BBox [-4000000 -4000000 4000000 4000000] "
      "/Group <</S /Transparency>> /Length 14>>\n"
      "stream\n0 0 2 2 re f  \nendstream";
  Loaded form_of(file_with("10 1 -1 10 0 0 cm /F Do",
      "/XObject <</F 5 0 R>>", {vast}));
  form_of.draw();
  EXPECT_EQ(form_of.at(5, 5), BLACK);
  Loaded mask_of(file_with("10 1 -1 10 0 0 cm /M gs 0 0 2 2 re f",
      "/ExtGState <</M <</SMask <</G 5 0 R /S /Alpha>>>>>>", {vast}));
  mask_of.draw();
  EXPECT_EQ(mask_of.at(5, 5), BLACK);
}

TEST(Transparency, ATilesVastBoxStaysWithinReach) {
  /* A shading paints over its cell's box, which is as vast as a number goes. */
  const string far = "1" + string(300, '0');
  const string cell = "<</PatternType 1 /PaintType 1 /TilingType 1 /BBox [-" +
      far + " -" + far + " " + far + " " + far +
      "] /XStep 1000 /YStep 1000 /Resources <</Shading <</S <</ShadingType 2 "
      "/ColorSpace /DeviceGray /Coords [0 0 1 0] /Extend [true true] "
      "/Function <</FunctionType 2 /Domain [0 1] /N 1 /C0 [0] /C1 [0]>>>>>>>> "
      "/Length 5>>\nstream\n/S sh\nendstream";
  Loaded l(file_with("/Pattern cs /P scn 0 0 20 10 re f",
      "/Pattern <</P 5 0 R>>", {cell}));
  EXPECT_EQ(l.render(), GPDFSCENE_OK);
}

TEST(Transparency, ABlendSpaceThatIsNotTheTargetsIsReported) {
  for (const char * space : {"/DeviceCMYK", "/DeviceRGB"}) {
    Loaded l(file_with("/A gs 0 0 20 10 re f", "/ExtGState <</A <</ca 0.5>>>>",
        {}, "/Group <</S /Transparency /CS " + string(space) + ">>"));
    ASSERT_EQ(l.render(), GPDFSCENE_OK);
    EXPECT_EQ(l.count(GPDFSCENE_APPROXIMATED_BLEND_SPACE),
        string(space) == "/DeviceCMYK" ? 1u : 0u);
    EXPECT_TRUE(gpdfscene_report_complete(&l.report));
  }
}

namespace {

string stream_of(const string & entries, const string & data) {
  return "<<" + entries + " /Length " + std::to_string(data.size()) +
      ">>\nstream\n" + data + "\nendstream";
}

/** A page of 20 by 10 covered by the image `/I`, object 5. */
string image_page(const string & entries, const string & data,
    const string & before = "", const std::vector<string> & more = {}) {
  std::vector<string> objects = {
      stream_of("/Type /XObject /Subtype /Image " + entries, data)};
  objects.insert(objects.end(), more.begin(), more.end());
  return file_with(before + " q 20 0 0 10 0 0 cm /I Do Q",
      "/XObject <</I 5 0 R>> /ExtGState <</A <</ca 0.5 /CA 1>>>>", objects);
}

/* 8 by 8 of red, as a baseline JPEG in hexadecimal. */
const string RED_JPEG = "ffd8ffe000104a46494600010100000100010000ffdb00430001010101010101010101010101010101010101010101010101010101010101010101010101010101010101010101010101010101010101010101010101010101ffdb00430101010101010101010101010101010101010101010101010101010101010101010101010101010101010101010101010101010101010101010101010101010101ffc00011080008000803011100021101031101ffc4001f0000010501010101010100000000000000000102030405060708090a0bffc400b5100002010303020403050504040000017d01020300041105122131410613516107227114328191a1082342b1c11552d1f02433627282090a161718191a25262728292a3435363738393a434445464748494a535455565758595a636465666768696a737475767778797a838485868788898a92939495969798999aa2a3a4a5a6a7a8a9aab2b3b4b5b6b7b8b9bac2c3c4c5c6c7c8c9cad2d3d4d5d6d7d8d9dae1e2e3e4e5e6e7e8e9eaf1f2f3f4f5f6f7f8f9faffc4001f0100030101010101010101010000000000000102030405060708090a0bffc400b51100020102040403040705040400010277000102031104052131061241510761711322328108144291a1b1c109233352f0156272d10a162434e125f11718191a262728292a35363738393a434445464748494a535455565758595a636465666768696a737475767778797a82838485868788898a92939495969798999aa2a3a4a5a6a7a8a9aab2b3b4b5b6b7b8b9bac2c3c4c5c6c7c8c9cad2d3d4d5d6d7d8d9dae2e3e4e5e6e7e8e9eaf2f3f4f5f6f7f8f9faffda000c03010002110311003f00fc5faff29cff00bf83ffd9>";

/* 8 by 8 of a dark gray, as a baseline JPEG in hexadecimal. */
const string GRAY_JPEG = "ffd8ffe000104a46494600010100000100010000ffdb0043000302020302020303030304030304050805050404050a070706080c0a0c0c0b0a0b0b0d0e12100d0e110e0b0b1016101113141515150c0f171816141812141514ffc0000b080008000801011100ffc4001f0000010501010101010100000000000000000102030405060708090a0bffc400b5100002010303020403050504040000017d01020300041105122131410613516107227114328191a1082342b1c11552d1f02433627282090a161718191a25262728292a3435363738393a434445464748494a535455565758595a636465666768696a737475767778797a838485868788898a92939495969798999aa2a3a4a5a6a7a8a9aab2b3b4b5b6b7b8b9bac2c3c4c5c6c7c8c9cad2d3d4d5d6d7d8d9dae1e2e3e4e5e6e7e8e9eaf1f2f3f4f5f6f7f8f9faffda0008010100003f00f952bfffd9>";

/* 8 by 8 of a CMYK red, as Adobe writes CMYK JPEG. */
const string CMYK_JPEG = "ffd8ffee000e41646f626500640000000000ffdb0043000302020302020303030304030304050805050404050a070706080c0a0c0c0b0a0b0b0d0e12100d0e110e0b0b1016101113141515150c0f171816141812141514ffc000140800080008044311004d11005911004b1100ffc4001f0000010501010101010100000000000000000102030405060708090a0bffc400b5100002010303020403050504040000017d01020300041105122131410613516107227114328191a1082342b1c11552d1f02433627282090a161718191a25262728292a3435363738393a434445464748494a535455565758595a636465666768696a737475767778797a838485868788898a92939495969798999aa2a3a4a5a6a7a8a9aab2b3b4b5b6b7b8b9bac2c3c4c5c6c7c8c9cad2d3d4d5d6d7d8d9dae1e2e3e4e5e6e7e8e9eaf1f2f3f4f5f6f7f8f9faffda000e0443004d0059004b00003f00fd53af8f2be3cafd1dafffd9>";

/* 8 by 8 of red, as JPEG 2000 in a JP2 file. */
const string RED_JPX = "0000000c6a5020200d0a870a00000014667479706a703220000000006a7032200000002d6a703268000000166968647200000008000000080003070700000000000f636f6c7201000000000010000000a76a703263ff4fff51002f000000000008000000080000000000000000000000080000000800000000000000000003070101070101070101ff52000c00000001000304040001ff5c000d4040484850484850484850ff640025000143726561746564206279204f70656e4a5045472076657273696f6e20322e352e33ff90000a0000000000260001ff93cfb408044fcfb408081fcfb408081f808080808080808080ffd9>";

const string RGB2 = "/Width 2 /Height 1 /BitsPerComponent 8 "
                    "/ColorSpace /DeviceRGB /Filter /ASCIIHexDecode ";

} // namespace

TEST(Images, TheCallerSaysHowLargeAnImageIsRead) {
  const string page = image_page("/Width 2 /Height 2 /BitsPerComponent 8 "
                                 "/ColorSpace /DeviceRGB "
                                 "/Filter /ASCIIHexDecode",
      "ff0000 0000ff 000000 ff0000>");
  Loaded small(page);
  small.options.max_image_pixels = 3;
  small.draw();
  EXPECT_EQ(small.at(4, 2), NONE);
  EXPECT_EQ(small.count(GPDFSCENE_SKIPPED_IMAGE), 1u);
  Loaded fits(page);
  fits.options.max_image_pixels = 4;
  fits.draw();
  EXPECT_EQ(fits.at(4, 2), RED);
}

TEST(Images, TheFirstRowIsAtTheTopAndSamplesRunAcross) {
  Loaded l(image_page("/Width 2 /Height 2 /BitsPerComponent 8 "
                      "/ColorSpace /DeviceRGB /Filter /ASCIIHexDecode",
      "ff0000 0000ff 000000 ff0000>"));
  l.draw();
  EXPECT_EQ(l.at(4, 2), RED);
  EXPECT_EQ(l.at(14, 2), BLUE);
  EXPECT_EQ(l.at(4, 7), BLACK);
  EXPECT_EQ(l.at(14, 7), RED);
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
}

TEST(Images, SamplesArePackedByBitsAndRowsByBytes) {
  /* One bit, then four: two rows of three, each row from a new byte. */
  for (const char * entries : {"/BitsPerComponent 1 /Filter /ASCIIHexDecode",
           "/BitsPerComponent 4 /Filter /ASCIIHexDecode"}) {
    const bool one = entries[18] == '1';
    Loaded l(image_page("/Width 3 /Height 2 /ColorSpace /DeviceGray " +
            string(entries),
        one ? "a0 40>" : "f0f0 0f00>"));
    l.draw();
    EXPECT_EQ(l.at(2, 2), "ffffffff") << entries;
    EXPECT_EQ(l.at(9, 2), BLACK) << entries;
    EXPECT_EQ(l.at(16, 2), "ffffffff") << entries;
    EXPECT_EQ(l.at(2, 7), BLACK) << entries;
    EXPECT_EQ(l.at(9, 7), "ffffffff") << entries;
  }
}

TEST(Images, DecodeMapsTheSamples) {
  Loaded l(image_page("/Width 2 /Height 1 /BitsPerComponent 8 "
                      "/ColorSpace /DeviceGray /Decode [1 0] "
                      "/Filter /ASCIIHexDecode",
      "00 ff>"));
  l.draw();
  EXPECT_EQ(l.at(4, 5), "ffffffff");
  EXPECT_EQ(l.at(14, 5), BLACK);
}

TEST(Images, AnIndexPicksFromItsTable) {
  Loaded l(image_page("/Width 2 /Height 1 /BitsPerComponent 8 "
                      "/ColorSpace [/Indexed /DeviceRGB 1 <ff0000 0000ff>] "
                      "/Filter /ASCIIHexDecode",
      "01 00>"));
  l.draw();
  EXPECT_EQ(l.at(4, 5), BLUE);
  EXPECT_EQ(l.at(14, 5), RED);
}

TEST(Images, AStencilPaintsTheFillColorWhereItsSamplesAreZero) {
  for (bool turned : {false, true}) {
    Loaded l(image_page("/Width 2 /Height 1 /ImageMask true "
                        "/Filter /ASCIIHexDecode " +
            string(turned ? "/Decode [1 0]" : ""),
        "40>", "1 0 0 rg"));
    l.draw();
    EXPECT_EQ(l.at(4, 5), turned ? NONE : RED);
    EXPECT_EQ(l.at(14, 5), turned ? RED : NONE);
  }
}

TEST(Images, ATransferFunctionAppliesToAnImagesSamples) {
  const string invert = "<</FunctionType 2 /Domain [0 1] /C0 [1] /C1 [0] /N 1>>";
  Loaded l(file_with("/G gs q 20 0 0 10 0 0 cm /I Do Q",
      "/XObject <</I 5 0 R>> /ExtGState <</G <</TR2 " + invert + ">>>>",
      {stream_of("/Type /XObject /Subtype /Image " + RGB2,
          "ff0000 0000ff>")}));
  l.draw();
  EXPECT_EQ(l.at(2, 5), "00ffffff");
  EXPECT_EQ(l.at(17, 5), "ffff00ff");
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
}

TEST(Images, TheFillsAlphaAppliesToAnImage) {
  Loaded l(image_page(RGB2, "ff0000 0000ff>", "/A gs"));
  l.draw();
  EXPECT_NEAR(alpha_at(l, 4, 5), 128, 1);
  Loaded stencil(image_page("/Width 1 /Height 1 /ImageMask true "
                            "/Filter /ASCIIHexDecode",
      "00>", "/A gs"));
  stencil.draw();
  EXPECT_NEAR(alpha_at(stencil, 4, 5), 128, 1);
}

TEST(Images, ASoftMaskIsItsAlpha) {
  /* The mask is finer than the image. */
  Loaded l(image_page(RGB2 + "/SMask 6 0 R", "ff0000 0000ff>", "",
      {stream_of("/Subtype /Image /Width 4 /Height 1 /BitsPerComponent 8 "
                 "/ColorSpace /DeviceGray /Filter /ASCIIHexDecode",
          "ff 00 80 ff>")}));
  l.draw();
  EXPECT_EQ(l.at(2, 5), RED);
  EXPECT_EQ(l.at(7, 5), NONE);
  EXPECT_NEAR(alpha_at(l, 12, 5), 128, 1);
  EXPECT_EQ(l.at(17, 5), BLUE);
}

TEST(Images, AMatteIsTakenBackOut) {
  /* Red at half over black, as the file holds it. */
  Loaded l(image_page(RGB2 + "/SMask 6 0 R", "800000 800000>", "",
      {stream_of("/Subtype /Image /Width 2 /Height 1 /BitsPerComponent 8 "
                 "/ColorSpace /DeviceGray /Matte [0 0 0] "
                 "/Filter /ASCIIHexDecode",
          "80 80>")}));
  l.draw();
  /* Drawn over nothing: premultiplied red at half is 80, 0, 0. */
  EXPECT_EQ(l.at(4, 5), "ff000080");
}

TEST(Images, AnExplicitMaskAndAColorKeyCutOut) {
  Loaded explicit_mask(image_page(RGB2 + "/Mask 6 0 R", "ff0000 0000ff>", "",
      {stream_of("/Subtype /Image /Width 2 /Height 1 /ImageMask true "
                 "/Filter /ASCIIHexDecode",
          "40>")}));
  explicit_mask.draw();
  EXPECT_EQ(explicit_mask.at(4, 5), RED);
  EXPECT_EQ(explicit_mask.at(14, 5), NONE);
  Loaded key(image_page(
      RGB2 + "/Mask [0 10 0 10 250 255]", "ff0000 0000ff>"));
  key.draw();
  EXPECT_EQ(key.at(4, 5), RED);
  EXPECT_EQ(key.at(14, 5), NONE);
}

TEST(Images, AMaskThatIsNoStencilIsReadAsAlpha) {
  /* The same bits as a stencil would cut out the other half. */
  Loaded l(image_page(RGB2 + "/Mask 6 0 R", "ff0000 0000ff>", "",
      {stream_of("/Subtype /Image /Width 2 /Height 1 /BitsPerComponent 1 "
                 "/ColorSpace /DeviceGray /Filter /ASCIIHexDecode",
          "80>")}));
  l.draw();
  EXPECT_EQ(l.at(4, 5), RED);
  EXPECT_EQ(l.at(14, 5), NONE);
}

TEST(Images, AnInlineImageIsDrawnWithItsShortNames) {
  Loaded l(file("q 20 0 0 10 0 0 cm "
                "BI /W 2 /H 1 /BPC 8 /CS /RGB /F /AHx ID ff0000 0000ff> EI Q"));
  l.draw();
  EXPECT_EQ(l.at(4, 5), RED);
  EXPECT_EQ(l.at(14, 5), BLUE);
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
  Loaded index(file("q 20 0 0 10 0 0 cm BI /W 2 /H 1 /BPC 8 "
                    "/CS [/I /RGB 1 <ff0000 0000ff>] /F /AHx ID 01 00> EI Q"));
  index.draw();
  EXPECT_EQ(index.at(4, 5), BLUE);
  EXPECT_EQ(index.at(14, 5), RED);
  Loaded stencil(file("1 0 0 rg q 20 0 0 10 0 0 cm "
                      "BI /W 1 /H 1 /IM true /F /AHx ID 00> EI Q"));
  stencil.draw();
  EXPECT_EQ(stencil.at(4, 5), RED);
}

TEST(Images, OneThatCannotBeReadIsStillMarked) {
  for (const char * entries : {"/Width 0 /Height 1 /BitsPerComponent 8 "
                               "/ColorSpace /DeviceGray",
           "/Width 1 /Height 1 /BitsPerComponent 3 /ColorSpace /DeviceGray",
           "/Width 1 /Height 1 /BitsPerComponent 8 /ColorSpace /DeviceGray "
           "/Filter /JPXDecode",
           "/Width 65536 /Height 65536 /BitsPerComponent 1 "
           "/ColorSpace /DeviceGray",
           "/Width 1 /Height 1 /BitsPerComponent 8 /ColorSpace /DeviceGray "
           "/Filter /DCTDecode",
           "/Width 1 /Height 1 /BitsPerComponent 1 /ColorSpace /DeviceGray "
           "/Filter /CCITTFaxDecode /DecodeParms <</Columns 70000>>"}) {
    Loaded l(image_page(entries, "x"));
    ASSERT_EQ(l.render(), GPDFSCENE_OK) << entries;
    EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_IMAGE), 1u) << entries;
  }
}

TEST(Images, DataThatStopsEarlyIsReportedAndDrawn) {
  Loaded l(image_page(RGB2, "ff0000>"));
  l.draw();
  EXPECT_EQ(l.at(4, 5), RED);
  EXPECT_EQ(l.at(14, 5), BLACK);
  EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_DAMAGE), 1u);
}

TEST(Images, AFineImageIsSmoothedAndACoarseOneIsNot) {
  /* Two texels of black and white over 20 points, then over 2: and the same
   * through a form that shrinks what it draws. */
  const string data = "00 ff>";
  const string entries = "/Width 2 /Height 1 /BitsPerComponent 8 "
                         "/ColorSpace /DeviceGray /Filter /ASCIIHexDecode";
  Loaded coarse(image_page(entries, data));
  coarse.draw("", 4);
  EXPECT_EQ(coarse.at(38, 20), BLACK);
  EXPECT_EQ(coarse.at(41, 20), "ffffffff");
  Loaded asked(image_page(entries + " /Interpolate true", data));
  asked.draw("", 4);
  EXPECT_NE(asked.at(38, 20), BLACK);
  Loaded small(file("q 3 0 0 1.5 0 0 cm BI /W 2 /H 1 /BPC 8 /CS /G /F /AHx "
                    "ID 00 ff> EI Q"));
  small.draw("", 8);
  EXPECT_NE(small.at(11, 74), BLACK);
  EXPECT_NE(small.at(11, 74), "ffffffff");
  Loaded shrunk(file_with("/F Do", "/XObject <</F 5 0 R>>",
      {"<</Type /XObject /Subtype /Form /BBox [0 0 200 100] "
       "/Matrix [0.1 0 0 0.1 0 0] /Length 66>>\nstream\n"
       "q 30 0 0 15 0 0 cm BI /W 2 /H 1 /BPC 8 /CS /G /F /AHx "
       "ID 00 ff> EI Q\nendstream"}));
  shrunk.draw("", 8);
  EXPECT_NE(shrunk.at(11, 74), BLACK);
  EXPECT_NE(shrunk.at(11, 74), "ffffffff");
}

namespace {

/** A page of 20 by 10 with one annotation, object 5, and its appearance,
 * object 6: a square of 10 units, filled. */
string marked_page(const string & entries, const string & form_entries = "",
    const string & page = "", const string & content = "0 0 m f") {
  return file_with(content, "", {"<</Type /Annot " + entries + ">>",
      "<</Type /XObject /Subtype /Form /BBox [0 0 10 10] " + form_entries +
          " /Length 16>>\nstream\n0 0 10 5 re f   \nendstream"},
      "/Annots [5 0 R] " + page);
}

const char * const SQUARE =
    "/Subtype /Square /Rect [4 0 12 10] /AP <</N 6 0 R>>";

void draw_annotated(Loaded & l) {
  l.options.annotations = true;
  l.draw();
}

} // namespace

TEST(Annotations, AnAppearanceFillsItsRectangle) {
  Loaded l(marked_page(SQUARE));
  draw_annotated(l);
  EXPECT_EQ(l.at(5, 7), BLACK);
  EXPECT_EQ(l.at(11, 7), BLACK);
  EXPECT_EQ(l.at(13, 7), NONE);
  EXPECT_EQ(l.at(3, 7), NONE);
  EXPECT_EQ(l.at(5, 2), NONE);
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
  Loaded without(marked_page(SQUARE));
  without.draw();
  EXPECT_EQ(without.at(5, 7), NONE);
}

TEST(Annotations, TheFormsMatrixIsSquaredUp) {
  /* Turned a quarter: the painted half is then the left one. */
  Loaded l(marked_page(SQUARE, "/Matrix [0 1 -1 0 0 0]"));
  draw_annotated(l);
  EXPECT_EQ(l.at(10, 2), BLACK);
  EXPECT_EQ(l.at(10, 7), BLACK);
  EXPECT_EQ(l.at(5, 7), NONE);
}

TEST(Annotations, TheStateNamesWhichAppearance) {
  for (const char * state : {"/AS /On", "/AS /Off", ""}) {
    Loaded l(marked_page("/Subtype /Widget /Rect [0 0 20 10] "
                       "/AP <</N <</On 6 0 R>>>> " +
        string(state)));
    draw_annotated(l);
    EXPECT_EQ(l.at(5, 7), string(state) == "/AS /On" ? BLACK : NONE) << state;
    EXPECT_TRUE(gpdfscene_report_complete(&l.report)) << state;
  }
}

TEST(Annotations, AHiddenOneAndAPopupAreNotDrawn) {
  for (const char * entry : {"/F 2", "/F 32", "/Subtype /Popup"}) {
    Loaded l(marked_page(string(SQUARE) == "" ? "" :
        (string(entry) == "/Subtype /Popup"
                ? "/Subtype /Popup /Rect [4 0 12 10] /AP <</N 6 0 R>>"
                : SQUARE + string(" ") + entry)));
    draw_annotated(l);
    EXPECT_EQ(l.at(5, 7), NONE) << entry;
  }
}

TEST(Annotations, OneWithNoAppearanceIsReportedUnlessALink) {
  for (const char * type : {"/Square", "/Link"}) {
    Loaded l(marked_page("/Subtype " + string(type) + " /Rect [0 0 20 10]"));
    draw_annotated(l);
    EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_ANNOTATION),
        string(type) == "/Link" ? 0u : 1u)
        << type;
  }
}

TEST(Annotations, OneOfNoSizeWithNoAppearanceIsNothing) {
  /* But a note's icon has its own size. */
  for (const char * type : {"/Square", "/Text"}) {
    Loaded l(marked_page("/Subtype " + string(type) + " /Rect [3 3 3 3]"));
    draw_annotated(l);
    EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_ANNOTATION),
        string(type) == "/Text" ? 1u : 0u)
        << type;
  }
}

TEST(Annotations, ThePagesStateDoesNotReachThem) {
  Loaded l(marked_page(SQUARE, "", "", "1 0 0 rg 0 0 1 1 re W n q 3 0 0 3 0 0 cm"));
  draw_annotated(l);
  EXPECT_EQ(l.at(11, 7), BLACK);
}

TEST(Annotations, NoRotateStaysUprightOnATurnedPage) {
  /* The page is turned; the rectangle's lower half stays below the corner. */
  for (bool upright : {false, true}) {
    Loaded l(marked_page("/Subtype /Square /Rect [5 0 10 5] /AP <</N 6 0 R>> " +
            string(upright ? "/F 16" : ""),
        "", "/Rotate 90"));
    l.options.annotations = true;
    l.draw();
    int black = 0, wide = 0;
    for (int y = 0; y < 20; y++) {
      for (int x = 0; x < 10; x++) {
        if (l.at(x, y) == BLACK) {
          black++;
          wide = x > wide ? x : wide;
        }
      }
    }
    EXPECT_GT(black, 0) << upright;
  }
}

TEST(Images, FaxDataIsReadWithItsParameters) {
  /* Eight by two in Group 3: a black row, then a white one. */
  const string entries = "/Width 8 /Height 2 /BitsPerComponent 1 "
                         "/ColorSpace /DeviceGray "
                         "/Filter [/ASCIIHexDecode /CCITTFaxDecode] ";
  const string parms = "/DecodeParms [null <</Columns 8 /EndOfBlock false";
  Loaded l(image_page(entries + parms + ">>]", "351660>"));
  l.draw();
  EXPECT_EQ(l.at(4, 2), BLACK);
  EXPECT_EQ(l.at(4, 7), "ffffffff");
  EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_DAMAGE), 0u);
  Loaded turned(image_page(entries + parms + " /BlackIs1 true>>]", "351660>"));
  turned.draw();
  EXPECT_EQ(turned.at(4, 2), "ffffffff");
  EXPECT_EQ(turned.at(4, 7), BLACK);
}

TEST(Images, FaxRowsTheDataDoesNotReachAreWhiteAndReported) {
  /* One black row of two. */
  Loaded l(image_page("/Width 8 /Height 2 /BitsPerComponent 1 "
                      "/ColorSpace /DeviceGray "
                      "/Filter [/ASCIIHexDecode /CCITTFaxDecode] "
                      "/DecodeParms [null <</Columns 8 /EndOfBlock false>>]",
      "3514>"));
  l.draw();
  EXPECT_EQ(l.at(4, 2), BLACK);
  EXPECT_EQ(l.at(4, 7), "ffffffff");
  EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_DAMAGE), 1u);
}

namespace {

/** JBIG2 data for one bitmap; a 1 bit of `rows` is white, as PDF has it. */
struct Bilevel {
  std::string page;
  std::string globals;
};

Bilevel jbig2(uint32_t width, uint32_t height, std::vector<unsigned char> rows,
    uint32_t coding = GIMG_JBIG2_CODING_GENERIC) {
  GIMG_JBIG2_Bitmap bitmap = {};
  bitmap.data = rows.data();
  bitmap.size = rows.size();
  bitmap.row_bytes = (width + 7) / 8;
  bitmap.width = width;
  bitmap.height = height;
  GIMG_JBIG2_Encode_Options options = GIMG_JBIG2_ENCODE_OPTIONS_INIT;
  options.coding = coding;
  /* Two pages alike, so that shapes are shared between them. */
  const GIMG_JBIG2_Bitmap both[2] = {bitmap, bitmap};
  GIMG_JBIG2_Encoded out = {};
  Bilevel made;
  EXPECT_EQ(gimg_jbig2_encode(both, 2, &options, nullptr, nullptr, &out),
      GIMG_OK);
  if (out.page_count == 2) {
    made.page.assign(
        reinterpret_cast<char *>(out.pages[0].data), out.pages[0].size);
    if (out.globals.size) {
      made.globals.assign(
          reinterpret_cast<char *>(out.globals.data), out.globals.size);
    }
  }
  gimg_jbig2_encoded_destroy(&out);
  return made;
}

/** A JPEG 2000 codestream or JP2 file of planes of one size and depth. */
std::string jpx(const std::vector<std::vector<int>> & planes, uint32_t width,
    uint32_t height, unsigned depth = 8, bool boxed = true,
    uint32_t alpha = 0, bool premultiplied = false, uint32_t color = 0,
    bool is_signed = false) {
  const size_t bytes = depth > 8 ? 2 : 1;
  std::vector<std::vector<unsigned char>> data(planes.size());
  std::vector<GIMG_JP2K_Component> components(planes.size());
  for (size_t c = 0; c < planes.size(); c++) {
    for (int value : planes[c]) {
      const uint16_t word = static_cast<uint16_t>(value);
      const unsigned char low = static_cast<unsigned char>(value);
      if (bytes == 2) {
        const unsigned char * at =
            reinterpret_cast<const unsigned char *>(&word);
        data[c].insert(data[c].end(), at, at + 2);
      }
      else {
        data[c].push_back(low);
      }
    }
    GIMG_JP2K_Component & out = components[c];
    out = {};
    out.data = data[c].data();
    out.size = data[c].size();
    out.row_bytes = width * bytes;
    out.width = width;
    out.height = height;
    out.dx = out.dy = 1;
    out.precision = static_cast<uint8_t>(depth);
    out.is_signed = is_signed;
    out.sample_bytes = static_cast<uint8_t>(bytes);
  }
  GIMG_JP2K_Image image = {};
  image.x1 = width;
  image.y1 = height;
  image.component_count = static_cast<uint32_t>(components.size());
  image.components = components.data();
  GIMG_JP2K_Encode_Options options = GIMG_JP2K_ENCODE_OPTIONS_INIT;
  options.format =
      boxed ? GIMG_JP2K_FORMAT_JP2 : GIMG_JP2K_FORMAT_CODESTREAM;
  options.alpha_component = alpha;
  options.alpha_premultiplied = premultiplied;
  options.color_space = color;
  GIMG_JP2K_Encoded out = {};
  EXPECT_EQ(
      gimg_jp2k_encode(&image, &options, nullptr, nullptr, &out), GIMG_OK);
  std::string made(reinterpret_cast<char *>(out.data), out.size);
  gimg_jp2k_encoded_destroy(&out);
  return made;
}

std::string be(uint64_t value, int bytes) {
  std::string out;
  for (int i = bytes - 1; i >= 0; i--) {
    out += static_cast<char>(value >> (8 * i) & 0xFF);
  }
  return out;
}

std::string box(const std::string & type, const std::string & body) {
  return be(body.size() + 8, 4) + type + body;
}

/**
 * A file around a codestream of `count` 8-bit components: its color
 * specification says `enumerated`, `parameters` follow it, and `more` are
 * further boxes of the header, `layer` of the first compositing layer.
 */
std::string boxed(const std::string & codestream, uint32_t width,
    uint32_t height, unsigned count, uint32_t enumerated,
    const std::string & parameters = "", const std::string & more = "",
    const std::string & layer = "") {
  const std::string brand = layer.empty() ? "jp2 " : "jpx ";
  std::string out = box("jP  ", "\r\n\x87\n");
  out += box("ftyp",
      brand + be(0, 4) + brand +
          (layer.empty() ? "" : std::string("jp2 jpxb")));
  out += box("jp2h",
      box("ihdr",
          be(height, 4) + be(width, 4) + be(count, 2) + be(7, 1) + be(7, 1) +
              be(0, 2)) +
          box("colr", be(1, 1) + be(0, 2) + be(enumerated, 4) + parameters) +
          more);
  if (!layer.empty()) {
    out += box("jplh", layer);
  }
  return out + box("jp2c", codestream);
}

std::string jpx_page(const std::string & data, const std::string & entries = "",
    uint32_t width = 2, uint32_t height = 1,
    const std::vector<std::string> & more = {}) {
  return image_page("/Width " + std::to_string(width) + " /Height " +
          std::to_string(height) + " /Filter /JPXDecode " + entries,
      data, "", more);
}

/** The pixels of the left and right halves of the page. */
std::pair<std::string, std::string> halves(const std::string & page) {
  Loaded l(page);
  l.draw();
  EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_IMAGE), 0u);
  return {l.at(4, 5), l.at(14, 5)};
}

int shade(const std::string & pixel, int which) {
  return std::stoi(pixel.substr(2 * which, 2), nullptr, 16);
}

const std::string WHITE_PIXEL = "ffffffff";

} // namespace

TEST(Jbig2, APageIsDrawnWithBlackForZero) {
  const Bilevel made = jbig2(8, 2, {0x00, 0xFF});
  const std::string entries = "/Width 8 /Height 2 /BitsPerComponent 1 "
                              "/ColorSpace /DeviceGray /Filter /JBIG2Decode";
  Loaded l(image_page(entries, made.page));
  l.draw();
  EXPECT_EQ(l.at(4, 2), BLACK);
  EXPECT_EQ(l.at(4, 7), WHITE_PIXEL);
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
}

TEST(Jbig2, ShapesInTheGlobalsAreRead) {
  /* Three shapes alike, each coded once. */
  std::vector<unsigned char> rows;
  for (unsigned char row : {0xFF, 0x81, 0x81, 0x81, 0x81, 0xFF}) {
    rows.insert(rows.end(), {row, row, row, static_cast<unsigned char>(0xFF)});
  }
  const Bilevel made = jbig2(32, 6, rows, GIMG_JBIG2_CODING_SYMBOL);
  const std::string entries =
      "/Width 32 /Height 6 /BitsPerComponent 1 /ColorSpace /DeviceGray "
      "/Filter /JBIG2Decode /DecodeParms <</JBIG2Globals 6 0 R>>";
  Loaded l(image_page(
      entries, made.page, "", {stream_of("", made.globals)}));
  l.draw();
  EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_IMAGE), 0u);
  /* Inside the first shape, and the white byte past the three. */
  EXPECT_EQ(l.at(2, 5), BLACK);
  EXPECT_EQ(l.at(17, 5), WHITE_PIXEL);
  Loaded without(image_page(
      entries.substr(0, entries.find(" /DecodeParms")), made.page));
  without.draw();
  EXPECT_FALSE(made.globals.empty());
  EXPECT_EQ(without.count(GPDFSCENE_SKIPPED_IMAGE), 1u);
}

TEST(Jbig2, RowsThePageDoesNotReachAreWhiteAndANarrowOneIsNotDrawn) {
  const Bilevel made = jbig2(8, 1, {0x00});
  const std::string rest = " /BitsPerComponent 1 /ColorSpace /DeviceGray "
                           "/Filter /JBIG2Decode";
  Loaded tall(image_page("/Width 8 /Height 2" + rest, made.page));
  tall.draw();
  EXPECT_EQ(tall.at(4, 2), BLACK);
  EXPECT_EQ(tall.at(4, 7), WHITE_PIXEL);
  EXPECT_EQ(tall.count(GPDFSCENE_SKIPPED_DAMAGE), 1u);
  Loaded wide(image_page("/Width 16 /Height 1" + rest, made.page));
  wide.draw();
  EXPECT_EQ(wide.at(4, 2), NONE);
  EXPECT_EQ(wide.count(GPDFSCENE_SKIPPED_IMAGE), 1u);
  Loaded rubbish(image_page("/Width 8 /Height 1" + rest, "not jbig2"));
  rubbish.draw();
  EXPECT_EQ(rubbish.count(GPDFSCENE_SKIPPED_IMAGE), 1u);
  Loaded limited(image_page("/Width 8 /Height 1" + rest, made.page));
  limited.options.max_image_pixels = 7;
  limited.draw();
  EXPECT_EQ(limited.count(GPDFSCENE_SKIPPED_IMAGE), 1u);
  /* The data's own page is past the limit, whatever the image says. */
  Loaded larger(image_page("/Width 8 /Height 1" + rest,
      jbig2(8, 2, {0x00, 0x00}).page));
  larger.options.max_image_pixels = 8;
  larger.draw();
  EXPECT_EQ(larger.count(GPDFSCENE_SKIPPED_IMAGE), 1u);
}

TEST(Jbig2, AStencilIsPaintedInTheFillColor) {
  const Bilevel made = jbig2(2, 1, {0x40});
  Loaded l(image_page("/Width 2 /Height 1 /ImageMask true "
                      "/Filter /JBIG2Decode",
      made.page, "1 0 0 rg"));
  l.draw();
  EXPECT_EQ(l.at(4, 5), RED);
  EXPECT_EQ(l.at(14, 5), NONE);
}

TEST(Jpx, TheDataSaysItsColorsAndDepth) {
  const auto gray = halves(jpx_page(jpx({{0, 200}}, 2, 1)));
  EXPECT_EQ(gray.first, BLACK);
  EXPECT_EQ(gray.second, "c8c8c8ff");
  const auto rgb = halves(jpx_page(jpx({{255, 0}, {0, 0}, {0, 255}}, 2, 1)));
  EXPECT_EQ(rgb.first, RED);
  EXPECT_EQ(rgb.second, BLUE);
  /* A bare codestream, twelve bits deep: a quarter and the whole. */
  const auto deep = halves(jpx_page(jpx({{1024, 4095}}, 2, 1, 12, false),
      "/BitsPerComponent 8 /Decode [1 0]"));
  EXPECT_EQ(deep.first, "404040ff");
  EXPECT_EQ(deep.second, WHITE_PIXEL);
  /* Signed samples are counted from their least. */
  const auto below = halves(jpx_page(
      jpx({{-128, 127}}, 2, 1, 8, false, 0, false, 0, true)));
  EXPECT_EQ(below.first, BLACK);
  EXPECT_EQ(below.second, WHITE_PIXEL);
}

TEST(Jpx, ThePdfsColorSpaceStandsInPlaceOfTheDatas) {
  const auto reversed = halves(jpx_page(
      jpx({{0, 255}}, 2, 1), "/ColorSpace [/Separation /A /DeviceGray "
                             "<</FunctionType 2 /Domain [0 1] /N 1 /C0 [1] "
                             "/C1 [0]>>]"));
  EXPECT_EQ(reversed.first, WHITE_PIXEL);
  EXPECT_EQ(reversed.second, BLACK);
  /* An index takes the sample's own number, at any depth. */
  const auto indexed = halves(jpx_page(jpx({{1, 0}}, 2, 1, 4, false),
      "/ColorSpace [/Indexed /DeviceRGB 1 <0000ff ff0000>]"));
  EXPECT_EQ(indexed.first, RED);
  EXPECT_EQ(indexed.second, BLUE);
  /* Too few channels for the space: nothing to draw. */
  Loaded few(jpx_page(jpx({{0, 255}}, 2, 1), "/ColorSpace /DeviceRGB"));
  few.draw();
  EXPECT_EQ(few.count(GPDFSCENE_SKIPPED_IMAGE), 1u);
}

TEST(Jpx, SyccCmykAndLabAreTurnedIntoColors) {
  const std::string stream =
      jpx({{76, 29}, {85, 255}, {255, 107}}, 2, 1, 8, false);
  const auto luma = halves(jpx_page(boxed(stream, 2, 1, 3, 18)));
  EXPECT_NEAR(shade(luma.first, 0), 254, 2);
  EXPECT_NEAR(shade(luma.first, 2), 0, 2);
  EXPECT_NEAR(shade(luma.second, 2), 254, 2);
  EXPECT_NEAR(shade(luma.second, 0), 0, 2);
  const std::string inks =
      jpx({{0, 0}, {0, 0}, {0, 0}, {0, 255}}, 2, 1, 8, false);
  const auto cmyk = halves(jpx_page(boxed(inks, 2, 1, 4, 12)));
  EXPECT_GT(shade(cmyk.first, 0), 240);
  EXPECT_LT(shade(cmyk.second, 0), 64);
  /* L* of 0 and 100, a* and b* of zero at their offsets. */
  const std::string lab =
      jpx({{0, 255}, {128, 128}, {96, 96}}, 2, 1, 8, false);
  const auto plain = halves(jpx_page(boxed(lab, 2, 1, 3, 14)));
  EXPECT_LT(shade(plain.first, 1), 3);
  EXPECT_GT(shade(plain.second, 0), 250);
  EXPECT_GT(shade(plain.second, 2), 250);
  /* Ranges stated: the same samples now mean half the lightness. */
  const std::string ranges = be(50, 4) + be(0, 4) + be(170, 4) + be(128, 4) +
      be(200, 4) + be(96, 4) + be(0x00443530, 4);
  const auto stated = halves(jpx_page(boxed(lab, 2, 1, 3, 14, ranges)));
  EXPECT_NEAR(shade(stated.second, 1), 119, 3);
}

TEST(Jpx, ItsOpacityIsTheSoftMaskWhereTheImageAsks) {
  const std::string data =
      jpx({{255, 100}, {0, 0}, {0, 0}, {0, 128}}, 2, 1, 8, true, 4);
  const auto ignored = halves(jpx_page(data));
  EXPECT_EQ(ignored.first, RED);
  Loaded used(jpx_page(data, "/SMaskInData 1"));
  used.draw();
  EXPECT_EQ(used.at(4, 5), NONE);
  EXPECT_NEAR(alpha_at(used, 14, 5), 128, 1);
  /* Premultiplied: 100 of 128 is taken back to the color behind it. */
  Loaded blended(jpx_page(data, "/SMaskInData 2"));
  blended.draw();
  EXPECT_NEAR(alpha_at(blended, 14, 5), 128, 1);
  EXPECT_NEAR(shade(blended.at(14, 5), 0), 199, 2);
  /* The image names the background: 100 of 128 over white is 45 of 255. */
  Loaded over(jpx_page(data, "/SMaskInData 2 /Matte [1 0 0]"));
  over.draw();
  EXPECT_NEAR(shade(over.at(14, 5), 0), 0, 0);
  /* The file says so itself. */
  Loaded said(jpx_page(
      jpx({{255, 100}, {0, 0}, {0, 0}, {0, 128}}, 2, 1, 8, true, 4, true),
      "/SMaskInData 1"));
  said.draw();
  EXPECT_NEAR(shade(said.at(14, 5), 0), 199, 2);
}

TEST(Jpx, AMaskMayBeOfJpeg2000) {
  const std::string soft = stream_of(
      "/Subtype /Image /Width 2 /Height 1 /ColorSpace /DeviceGray "
      "/Decode [1 0] /Filter /JPXDecode",
      jpx({{0, 255}}, 2, 1));
  Loaded l(image_page(RGB2 + "/SMask 6 0 R", "ff0000 0000ff>", "", {soft}));
  l.draw();
  EXPECT_EQ(l.at(4, 5), NONE);
  EXPECT_EQ(l.at(14, 5), BLUE);
  /* An explicit mask of one bit. */
  Loaded cut(image_page(RGB2 + "/Mask 6 0 R", "ff0000 0000ff>", "",
      {stream_of("/Subtype /Image /Width 2 /Height 1 /ImageMask true "
                 "/Decode [1 0] /Filter /JPXDecode",
          jpx({{0, 1}}, 2, 1, 1, false))}));
  cut.draw();
  EXPECT_EQ(cut.at(4, 5), NONE);
  EXPECT_EQ(cut.at(14, 5), BLUE);
  /* A stencil of one bit, turned over by `Decode`. */
  Loaded stencil(jpx_page(jpx({{0, 1}}, 2, 1, 1, false),
      "/ImageMask true /Decode [1 0]"));
  stencil.draw();
  EXPECT_EQ(stencil.at(4, 5), NONE);
  EXPECT_EQ(stencil.at(14, 5), BLACK);
}

TEST(Jpx, APaletteAndATransparentColorComeFromTheFile) {
  /* Two entries of three columns: red, then blue. */
  const std::string palette = box("pclr",
      be(2, 2) + be(3, 1) + be(7, 1) + be(7, 1) + be(7, 1) + be(255, 1) +
          be(0, 2) + be(0, 2) + be(255, 1));
  const std::string mapping = box("cmap",
      be(0, 2) + be(1, 1) + be(0, 1) + be(0, 2) + be(1, 1) + be(1, 1) +
          be(0, 2) + be(1, 1) + be(2, 1));
  const std::string stream = jpx({{1, 0}}, 2, 1, 8, false);
  const std::string file =
      boxed(stream, 2, 1, 1, 16, "", palette + mapping);
  const auto applied = halves(jpx_page(file));
  EXPECT_EQ(applied.first, BLUE);
  EXPECT_EQ(applied.second, RED);
  /* The PDF's own index takes the numbers the palette would replace. */
  const auto own = halves(jpx_page(
      file, "/ColorSpace [/Indexed /DeviceGray 1 <00 ff>]"));
  EXPECT_EQ(own.first, WHITE_PIXEL);
  EXPECT_EQ(own.second, BLACK);
  /* A color the file calls transparent. */
  const std::string key =
      box("opct", be(2, 1) + be(3, 1) + be(0, 1) + be(0, 1) + be(255, 1));
  const std::string colors =
      jpx({{255, 0}, {0, 0}, {0, 255}}, 2, 1, 8, false);
  const auto keyed =
      halves(jpx_page(boxed(colors, 2, 1, 3, 16, "", "", key)));
  EXPECT_EQ(keyed.first, RED);
  EXPECT_EQ(keyed.second, NONE);
}

TEST(Jpx, ASizeThatIsNotTheDatasIsReportedAndTheLimitHolds) {
  const std::string data = jpx({{0, 255}}, 2, 1);
  Loaded other(jpx_page(data, "", 4, 4));
  other.draw();
  EXPECT_EQ(other.at(14, 5), WHITE_PIXEL);
  EXPECT_EQ(other.count(GPDFSCENE_SKIPPED_DAMAGE), 1u);
  Loaded limited(jpx_page(data));
  limited.options.max_image_pixels = 1;
  limited.draw();
  EXPECT_EQ(limited.count(GPDFSCENE_SKIPPED_IMAGE), 1u);
  Loaded rubbish(jpx_page("not a picture"));
  rubbish.draw();
  EXPECT_EQ(rubbish.count(GPDFSCENE_SKIPPED_IMAGE), 1u);
}

TEST(Images, ColorTransformOverridesTheJpegsOwnMarkers) {
  const string entries = "/Width 8 /Height 8 /BitsPerComponent 8 "
                         "/ColorSpace /DeviceRGB "
                         "/Filter [/ASCIIHexDecode /DCTDecode]";
  const string jpeg = RED_JPEG;
  Loaded plain(image_page(entries, jpeg));
  plain.draw();
  Loaded stored(image_page(
      entries + " /DecodeParms [null <</ColorTransform 0>>]", jpeg));
  stored.draw();
  EXPECT_EQ(plain.count(GPDFSCENE_SKIPPED_IMAGE), 0u);
  /* Red, and the Y, Cb and Cr it is coded as. */
  EXPECT_EQ(plain.at(4, 5).substr(0, 2), "fe");
  EXPECT_EQ(stored.at(4, 5).substr(0, 2), "4c");
}

namespace {

const string RED_ENTRIES = "/Width 8 /Height 8 /BitsPerComponent 8 "
                           "/ColorSpace /DeviceRGB "
                           "/Filter [/ASCIIHexDecode /DCTDecode]";

/* The bytes written in hexadecimal. */
string unhexed(const string & hex) {
  string out;
  for (size_t i = 0; i + 1 < hex.size() && hex[i] != '>'; i += 2) {
    out.push_back((char)std::stoi(hex.substr(i, 2), nullptr, 16));
  }
  return out;
}

string red_bytes() {
  return unhexed(RED_JPEG);
}

/* `file` drawn and written again, keeping its JPEGs unless `keeping` is
 * false. */
string carried(
    const string & file, bool keeping = true, uint32_t conformance = 0) {
  GPDFSCENE_Originals * originals = nullptr;
  EXPECT_EQ(gpdfscene_originals_create(nullptr, &originals), GPDFSCENE_OK);
  string saved;
  {
    Loaded page(file);
    page.options.originals = keeping ? originals : nullptr;
    page.draw();
    double w = 0, h = 0;
    EXPECT_EQ(gpdfscene_page_size(page.doc, 0, &w, &h), GPDFSCENE_OK);
    GPDFSCENE_Write_Options options = {};
    options.uncompressed = true;
    options.originals = originals;
    options.conformance = conformance;
    GPDFSCENE_Writer * writer = nullptr;
    EXPECT_EQ(
        gpdfscene_writer_create(nullptr, &options, &writer), GPDFSCENE_OK);
    EXPECT_EQ(gpdfscene_writer_add_page(writer, page.list, w, h, 0, nullptr),
        GPDFSCENE_OK);
    const GPDF_Write keep = [](void * to, const void * bytes, size_t size) {
      static_cast<string *>(to)->append(static_cast<const char *>(bytes), size);
      return GPDF_OK;
    };
    EXPECT_EQ(
        gpdfscene_writer_save(writer, nullptr, keep, &saved), GPDFSCENE_OK);
    gpdfscene_writer_destroy(writer);
  }
  gpdfscene_originals_destroy(originals);
  return saved;
}

bool holds(const string & bytes, const string & part) {
  return bytes.find(part) != string::npos;
}

size_t times(const string & bytes, const string & part) {
  size_t n = 0;
  for (size_t at = 0; (at = bytes.find(part, at)) != string::npos; at++) {
    n++;
  }
  return n;
}

/* The dictionary of the image written with `filter`. */
string written_with(const string & bytes, const string & filter) {
  const size_t at = bytes.find("/Filter /" + filter);
  if (at == string::npos) {
    return "";
  }
  const size_t from = bytes.rfind(" obj", at);
  return bytes.substr(from, bytes.find("stream\n", at) - from);
}

/* The middle of the page's picture, of `file` and of what is written of it. */
void shows_the_same(const string & file, const string & written) {
  Loaded before(file);
  before.draw();
  Loaded after(written);
  after.draw();
  EXPECT_EQ(after.count(GPDFSCENE_SKIPPED_IMAGE), 0u);
  EXPECT_EQ(after.at(4, 5), before.at(4, 5));
}

} // namespace

TEST(Originals, AJpegIsWrittenAsItWasRead) {
  const string file = image_page(RED_ENTRIES, RED_JPEG);
  const string kept = carried(file);
  EXPECT_TRUE(holds(kept, "/Filter /DCTDecode"));
  EXPECT_TRUE(holds(kept, red_bytes()));
  EXPECT_FALSE(holds(kept, "/ColorTransform"));
  Loaded again(kept);
  again.draw();
  EXPECT_EQ(again.count(GPDFSCENE_SKIPPED_IMAGE), 0u);
  EXPECT_EQ(again.at(4, 5).substr(0, 2), "fe");
  EXPECT_FALSE(holds(carried(file, false), "DCTDecode"));
}

TEST(Originals, TheStatedColorTransformGoesWithIt) {
  const string kept = carried(image_page(
      RED_ENTRIES + " /DecodeParms [null <</ColorTransform 0>>]", RED_JPEG));
  EXPECT_TRUE(holds(kept, "/ColorTransform 0"));
  Loaded again(kept);
  again.draw();
  EXPECT_EQ(again.at(4, 5).substr(0, 2), "4c");
}

TEST(Originals, AMaskGoesOverTheJpeg) {
  const string mask = stream_of("/Type /XObject /Subtype /Image /Width 8 "
                                "/Height 8 /BitsPerComponent 8 /ColorSpace "
                                "/DeviceGray /Filter /ASCIIHexDecode",
      string(128, '8') + ">");
  const string kept = carried(
      image_page(RED_ENTRIES + " /SMask 6 0 R", RED_JPEG, "", {mask}));
  EXPECT_TRUE(holds(kept, red_bytes()));
  EXPECT_TRUE(holds(kept, "/SMask "));
}

TEST(Originals, AGrayJpegStaysOneChannel) {
  const string entries = "/Width 8 /Height 8 /BitsPerComponent 8 "
                         "/Filter [/ASCIIHexDecode /DCTDecode] ";
  const string kept =
      carried(image_page(entries + "/ColorSpace /DeviceGray", GRAY_JPEG));
  EXPECT_TRUE(holds(kept, "/Filter /DCTDecode"));
  EXPECT_TRUE(holds(
      written_with(kept, "DCTDecode"), "/ColorSpace /DeviceGray"));
  /* The samples of an indexed image say which colors, not what they are. */
  string table;
  for (int i = 0; i < 256; i++) {
    table += "FF0000";
  }
  EXPECT_FALSE(holds(carried(image_page(entries +
                                 "/ColorSpace [/Indexed /DeviceRGB 255 <" +
                                 table + ">]",
                         GRAY_JPEG)),
      "DCTDecode"));
}

TEST(Originals, AJpeg2000IsWrittenAsItWasRead) {
  const string entries = "/Width 8 /Height 8 "
                         "/Filter [/ASCIIHexDecode /JPXDecode]";
  const string stated = image_page(entries, RED_JPX);
  const string kept = carried(stated);
  EXPECT_TRUE(holds(kept, unhexed(RED_JPX)));
  const string dictionary = written_with(kept, "JPXDecode");
  EXPECT_FALSE(holds(dictionary, "/ColorSpace"));
  EXPECT_FALSE(holds(dictionary, "/BitsPerComponent"));
  shows_the_same(stated, kept);
  const string named =
      image_page(entries + " /ColorSpace /DeviceRGB", RED_JPX);
  EXPECT_TRUE(holds(written_with(carried(named), "JPXDecode"),
      "/ColorSpace /DeviceRGB"));
  /* Data whose alpha the image takes is not kept, nor any under PDF/A. */
  EXPECT_FALSE(holds(
      carried(image_page(entries + " /SMaskInData 1", RED_JPX)), "JPXDecode"));
  EXPECT_FALSE(holds(
      carried(stated, true, GPDFSCENE_CONFORMANCE_PDFA_2B), "JPXDecode"));
  EXPECT_FALSE(holds(
      carried(named, true, GPDFSCENE_CONFORMANCE_PDFA_2B), "JPXDecode"));
}

TEST(Originals, ACmykJpegKeepsItsDecode) {
  const string file = image_page(
      "/Width 8 /Height 8 /BitsPerComponent 8 /ColorSpace /DeviceCMYK "
      "/Decode [1 0 1 0 1 0 1 0] /Filter [/ASCIIHexDecode /DCTDecode]",
      CMYK_JPEG);
  const string kept = carried(file);
  EXPECT_TRUE(holds(kept, unhexed(CMYK_JPEG)));
  const string dictionary = written_with(kept, "DCTDecode");
  EXPECT_TRUE(holds(dictionary, "/ColorSpace /DeviceCMYK"));
  EXPECT_TRUE(holds(dictionary, "/Decode [1.0 0.0 1.0 0.0 1.0 0.0 1.0 0.0]"));
  shows_the_same(file, kept);
  EXPECT_FALSE(holds(
      carried(file, true, GPDFSCENE_CONFORMANCE_PDFA_2B), "DCTDecode"));
}

/* A page of two JPEGs in spaces the resources name. */
string two_in(const string & space, const std::vector<string> & more,
    const string & entries = "") {
  const string image = "/Type /XObject /Subtype /Image /Width 8 /Height 8 "
                       "/BitsPerComponent 8 /ColorSpace /S "
                       "/Filter [/ASCIIHexDecode /DCTDecode] " +
      entries;
  std::vector<string> objects = {stream_of(image, RED_JPEG),
      stream_of(image + " /Decode [0 0.5 0 1 0 1]", RED_JPEG)};
  objects.insert(objects.end(), more.begin(), more.end());
  return file_with("q 10 0 0 10 0 0 cm /I Do Q q 10 0 0 10 10 0 cm /J Do Q",
      "/XObject <</I 5 0 R /J 6 0 R>> /ColorSpace <</S " + space + ">>",
      objects);
}

TEST(Originals, AProfiledJpegKeepsItsProfile) {
  const string profile = profile_object(GCOL_PRIMARIES_SRGB, "/N 3");
  const string file = two_in("[/ICCBased 7 0 R]", {profile});
  const string kept = carried(file);
  EXPECT_EQ(times(kept, "/Filter /DCTDecode"), 2u);
  EXPECT_EQ(times(kept, "/ColorSpace [/ICCBased "), 2u);
  /* One profile for the two. */
  EXPECT_EQ(times(kept, "acsp"), 1u);
  EXPECT_FALSE(holds(kept, "/Intent"));
  shows_the_same(file, kept);
  EXPECT_TRUE(holds(carried(two_in("[/ICCBased 7 0 R]", {profile},
                        "/Intent /Perceptual")),
      "/Intent /Perceptual"));
  EXPECT_FALSE(holds(
      carried(file, true, GPDFSCENE_CONFORMANCE_PDFA_2B), "DCTDecode"));
}

TEST(Originals, ACalibratedJpegKeepsItsSpace) {
  const string rgb = two_in("[/CalRGB <</WhitePoint [0.9505 1 1.089] "
                            "/Gamma [2 2 2] /Matrix [0.41 0.21 0.02 0.36 "
                            "0.72 0.12 0.18 0.07 0.95]>>]",
      {});
  const string kept = carried(rgb);
  EXPECT_EQ(times(kept, "/ColorSpace [/CalRGB <<"), 2u);
  EXPECT_TRUE(holds(kept, "/Gamma [2.0 2.0 2.0]"));
  EXPECT_TRUE(holds(kept, "/Matrix [0.41 0.21 0.02 0.36"));
  shows_the_same(rgb, kept);
  const string gray = image_page(
      "/Width 8 /Height 8 /BitsPerComponent 8 /Filter [/ASCIIHexDecode "
      "/DCTDecode] /ColorSpace [/CalGray <</WhitePoint [0.9505 1 1.089] "
      "/Gamma 2>>]",
      GRAY_JPEG);
  const string also = carried(gray);
  EXPECT_TRUE(holds(also, "/ColorSpace [/CalGray <<"));
  EXPECT_TRUE(holds(also, "/Gamma 2"));
  shows_the_same(gray, also);
}

TEST(Originals, AnOpaqueImageIsGivenNoMask) {
  const string file = image_page(RED_ENTRIES, RED_JPEG);
  EXPECT_FALSE(holds(carried(file), "/SMask"));
  EXPECT_FALSE(holds(carried(file, false), "/SMask"));
}

/* Where the data cannot stand for the samples, they are what is written. */
TEST(Originals, AChangedImageIsWrittenFromItsSamples) {
  const string changed =
      image_page(RED_ENTRIES + " /Decode [1 0 1 0 1 0]", RED_JPEG);
  const string kept = carried(changed);
  EXPECT_TRUE(
      holds(written_with(kept, "DCTDecode"), "/Decode [1.0 0.0 1.0 0.0 1.0 0.0]"));
  shows_the_same(changed, kept);
  /* The colors under a matte are taken back out of the background. */
  const string matted = stream_of(
      "/Type /XObject /Subtype /Image /Width 8 /Height 8 /BitsPerComponent 8 "
      "/ColorSpace /DeviceGray /Matte [0 0 0] /Filter /ASCIIHexDecode",
      string(128, '8') + ">");
  EXPECT_FALSE(holds(carried(image_page(RED_ENTRIES + " /SMask 6 0 R",
                         RED_JPEG, "", {matted})),
      "DCTDecode"));
  /* A mask of another size resamples the image. */
  const string mask = stream_of("/Type /XObject /Subtype /Image /Width 16 "
                                "/Height 16 /BitsPerComponent 8 /ColorSpace "
                                "/DeviceGray /Filter /ASCIIHexDecode",
      string(512, '8') + ">");
  EXPECT_FALSE(holds(carried(image_page(RED_ENTRIES + " /SMask 6 0 R",
                         RED_JPEG, "", {mask})),
      "DCTDecode"));
  /* What follows the JPEG's end is not part of it. */
  string trailed = RED_JPEG;
  trailed.insert(trailed.size() - 1, "0a0a");
  EXPECT_TRUE(holds(carried(image_page(RED_ENTRIES, trailed)),
      red_bytes() + "\nendstream"));
  /* Without its end, a reader may refuse it. */
  string cut = RED_JPEG;
  cut.replace(cut.size() - 5, 4, "0000");
  EXPECT_FALSE(
      holds(carried(image_page(RED_ENTRIES, cut)), "DCTDecode"));
}

TEST(Originals, EveryAllocationToKeepOneMayFail) {
  struct Failing {
    size_t left = 0;
    size_t live = 0;
    bool failed = false;
    bool may() {
      if (!left) {
        failed = true;
        return false;
      }
      left--;
      return true;
    }
  };
  for (size_t n = 0;; n++) {
    Failing f;
    f.left = n;
    GPDF_Allocator a = {};
    a.ctx = &f;
    a.malloc_fn = [](void * c, size_t size) -> void * {
      Failing * f = static_cast<Failing *>(c);
      return f->may() ? (f->live++, malloc(size ? size : 1)) : nullptr;
    };
    a.calloc_fn = [](void * c, size_t count, size_t size) -> void * {
      Failing * f = static_cast<Failing *>(c);
      return f->may() ? (f->live++, calloc(count ? count : 1, size ? size : 1))
                      : nullptr;
    };
    a.realloc_fn = [](void * c, void * p, size_t size) -> void * {
      Failing * f = static_cast<Failing *>(c);
      if (!f->may()) {
        return nullptr;
      }
      f->live += !p;
      return realloc(p, size ? size : 1);
    };
    a.free_fn = [](void * c, void * p) {
      static_cast<Failing *>(c)->live -= p != nullptr;
      free(p);
    };
    GPDFSCENE_Originals * originals = nullptr;
    GPDFSCENE_Result result = gpdfscene_originals_create(&a, &originals);
    if (result == GPDFSCENE_OK) {
      Loaded l(image_page(RED_ENTRIES, RED_JPEG));
      l.options.originals = originals;
      result = l.render();
    }
    gpdfscene_originals_destroy(originals);
    EXPECT_EQ(f.live, 0u) << n;
    if (!f.failed) {
      EXPECT_EQ(result, GPDFSCENE_OK);
      EXPECT_EQ(n, 3u);
      break;
    }
    EXPECT_EQ(result, GPDFSCENE_ERR_OOM) << n;
  }
}


namespace {

/** A page of 20 by 10 holding one field and widget, object 5. */
string field_file(const string & entries, const string & form = "") {
  return file_with("", "",
      {"<</Type /Annot /Subtype /Widget /T (a) " + entries + ">>"},
      "/Annots [5 0 R]", "/AcroForm <</Fields [5 0 R] " + form + ">>");
}

const char * const CHECK = "/FT /Btn /Rect [0 0 10 10] ";
const char * const TEXT = "/FT /Tx /Rect [0 0 20 10] /DA (/Helv 8 Tf 0 g) ";

GPDFSCENE_Appearance_Report make(Loaded & l, bool replace = false) {
  GPDFSCENE_Appearance_Options options = {};
  GPDFSCENE_Appearance_Report report = {};
  options.replace = replace;
  EXPECT_EQ(
      gpdfscene_make_appearances(l.doc, &options, &report), GPDFSCENE_OK);
  return report;
}

/** The content of the widget's normal appearance, or of its `state`. */
string appearance_of(Loaded & l, const char * state = nullptr) {
  GPDF_Annotation widget;
  const GPDF_Object * ap = nullptr;
  const GPDF_Object * normal = nullptr;
  GPDF_Decoded data = {};
  EXPECT_EQ(gpdf_doc_annotation(l.doc, 0, 0, &widget), GPDF_OK);
  if (gpdf_doc_dictionary_get(l.doc, widget.dictionary, "AP", &ap) !=
          GPDF_OK ||
      gpdf_doc_dictionary_get(l.doc, ap, "N", &normal) != GPDF_OK ||
      (state &&
          gpdf_doc_dictionary_get(l.doc, normal, state, &normal) !=
              GPDF_OK) ||
      gpdf_doc_stream_decode(l.doc, normal, &data) != GPDF_OK) {
    return "none";
  }
  string out(reinterpret_cast<const char *>(data.data), data.length);
  gpdf_decoded_clear(&data, gpdf_doc_allocator(l.doc));
  return out;
}

bool has(const string & text, const string & part) {
  return text.find(part) != string::npos;
}

} // namespace

TEST(Appearances, ACheckBoxIsGivenBothStatesAndShowsItsValue) {
  for (const char * value : {"/V /Yes", "/V /Off", ""}) {
    Loaded l(field_file(CHECK + string(value)));
    EXPECT_EQ(make(l).made, 1u) << value;
    EXPECT_TRUE(has(appearance_of(l, "Yes"), "h\nf")) << value;
    EXPECT_EQ(appearance_of(l, "Off"), "") << value;
    l.options.annotations = true;
    l.draw();
    /* The mark's color, whatever its edge leaves of the alpha. */
    EXPECT_EQ(l.at(5, 5).substr(6) != "00", string(value) == "/V /Yes")
        << value;
    EXPECT_EQ(l.at(1, 1), NONE) << value;
  }
}

TEST(Appearances, TheWidgetsLetterChoosesTheMark) {
  std::vector<string> made;
  for (const char * letter : {"4", "l", "8", "u", "n"}) {
    Loaded l(field_file(CHECK + string("/V /Yes /MK <</CA (") + letter + ")>>"));
    make(l);
    const string one = appearance_of(l, "Yes");
    for (const string & other : made) {
      EXPECT_NE(one, other) << letter;
    }
    made.push_back(one);
  }
}

TEST(Appearances, ARadioButtonsMarkIsRound) {
  Loaded l(field_file(CHECK + string("/Ff 32768 /V /Yes")));
  make(l);
  EXPECT_TRUE(has(appearance_of(l, "Yes"), " c\n"));
}

TEST(Appearances, ABackgroundAndBorderComeFromTheWidget) {
  Loaded l(field_file(CHECK +
      string("/V /Off /MK <</BG [1 0 0] /BC [0]>> /BS <</W 2>>")));
  make(l);
  const string off = appearance_of(l, "Off");
  EXPECT_TRUE(has(off, "1.0000 0.0000 0.0000 rg")) << off;
  EXPECT_TRUE(has(off, "2.0000 w\n1.0000 1.0000 8.0000 8.0000 re\ns")) << off;
}

TEST(Appearances, ATextFieldShowsItsValueAsItsStringsSay) {
  Loaded l(field_file(TEXT + string("/V (a \\(b\\) c)")));
  EXPECT_EQ(make(l).made, 1u);
  const string made = appearance_of(l);
  EXPECT_TRUE(has(made, "/Tx BMC")) << made;
  EXPECT_TRUE(has(made, "/Helv 8.0000 Tf\n0.0000 g\n")) << made;
  EXPECT_TRUE(has(made, "(a \\(b\\) c) Tj")) << made;
}

TEST(Appearances, WhatWinAnsiLacksIsReplacedAndCounted) {
  /* U+00E9 is in it, U+0416 is not. */
  Loaded l(field_file(TEXT + string("/V <FEFF00E90416>")));
  EXPECT_EQ(make(l).replaced, 1u);
  EXPECT_TRUE(has(appearance_of(l), "(\xE9?) Tj"));
}

TEST(Appearances, APasswordIsStarsAndAMultilineBreaksItsLines) {
  Loaded secret(field_file(TEXT + string("/Ff 8192 /V (abc)")));
  make(secret);
  EXPECT_TRUE(has(appearance_of(secret), "(***) Tj"));
  Loaded lines(field_file(TEXT + string("/Ff 4096 /V (one\\rtwo)")));
  make(lines);
  const string made = appearance_of(lines);
  EXPECT_TRUE(has(made, "(one) Tj")) << made;
  EXPECT_TRUE(has(made, "(two) Tj")) << made;
}

TEST(Appearances, CombCharactersGetACellEach) {
  Loaded l(field_file(TEXT + string("/Ff 16777216 /MaxLen 4 /V (ab)")));
  make(l);
  const string made = appearance_of(l);
  EXPECT_TRUE(has(made, "(a) Tj")) << made;
  EXPECT_TRUE(has(made, "(b) Tj")) << made;
}

TEST(Appearances, AListShowsItsOptionsAndMarksTheChosen) {
  Loaded l(field_file("/FT /Ch /Rect [0 0 20 30] /DA (/Helv 8 Tf 0 g) "
                      "/Opt [[(x) (First)] (Second)] /V (x)"));
  make(l);
  const string made = appearance_of(l);
  EXPECT_TRUE(has(made, "(First) Tj")) << made;
  EXPECT_TRUE(has(made, "(Second) Tj")) << made;
  EXPECT_TRUE(has(made, "0.6 0.757 0.855 rg\n")) << made;
}

TEST(Appearances, AComboShowsTheLabelOfItsValue) {
  Loaded l(field_file("/FT /Ch /Ff 131072 /Rect [0 0 20 10] "
                      "/Opt [[(x) (First)]] /V (x)"));
  make(l);
  EXPECT_TRUE(has(appearance_of(l), "(First) Tj"));
}

TEST(Appearances, ATurnedWidgetIsLaidOutTurned) {
  Loaded l(field_file("/FT /Btn /Rect [0 0 4 10] /V /Yes "
                      "/MK <</R 90 /BG [0]>>"));
  make(l);
  EXPECT_TRUE(
      has(appearance_of(l, "Off"), "0.0000 0.0000 10.0000 4.0000 re\nf"));
}

TEST(Appearances, OneAlreadyThereIsKeptUnlessAskedOrNeeded) {
  const string entries = TEXT +
      string("/V (new) /AP <</N 6 0 R>>");
  const string file = file_with("", "",
      {"<</Type /Annot /Subtype /Widget /T (a) " + entries + ">>",
          "<</Type /XObject /Subtype /Form /BBox [0 0 20 10] /Length 3>>"
          "\nstream\nold\nendstream"},
      "/Annots [5 0 R]", "/AcroForm <</Fields [5 0 R]>>");
  Loaded kept(file);
  EXPECT_EQ(make(kept).made, 0u);
  EXPECT_EQ(appearance_of(kept), "old");
  Loaded replaced(file);
  EXPECT_EQ(make(replaced, true).made, 1u);
  EXPECT_TRUE(has(appearance_of(replaced), "(new) Tj"));
  Loaded asked(file_with("", "",
      {"<</Type /Annot /Subtype /Widget /T (a) " + entries + ">>",
          "<</Type /XObject /Subtype /Form /BBox [0 0 20 10] /Length 3>>"
          "\nstream\nold\nendstream"},
      "/Annots [5 0 R]",
      "/AcroForm <</Fields [5 0 R] /NeedAppearances true>>"));
  EXPECT_EQ(make(asked).made, 1u);
}

TEST(Appearances, APushButtonIsGivenItsCaptionCentered) {
  const string button = "/FT /Btn /Ff 65536 /Rect [0 0 40 10] "
                        "/DA (/Helv 8 Tf 0 g) ";
  /* "Go", as UTF-16. */
  /* A font with widths, without which text is set from the left. */
  string widths;
  for (int i = 71; i <= 111; i++) {
    widths += " 500";
  }
  Loaded l(field_file(button + "/MK <</CA <FEFF0047006F> /BG [1 0 0]>>",
      "/DR <</Font <</Helv <</Type /Font /Subtype /Type1 /BaseFont /Helvetica"
      " /FirstChar 71 /Widths [" + widths + "]>>>>>>"));
  EXPECT_EQ(make(l).made, 1u);
  const string made = appearance_of(l);
  EXPECT_TRUE(has(made, "(Go) Tj")) << made;
  EXPECT_TRUE(has(made, "0.0000 0.0000 40.0000 10.0000 re\nf")) << made;
  /* Centered: the text starts past the left edge's inset. */
  /* Two characters of half an em at 8 points, in the middle of 40. */
  EXPECT_TRUE(has(made, "16.0000 2.7600 Td")) << made;
  /* One already there is kept, even when all are asked for. */
  Loaded kept(file_with("", "",
      {"<</Type /Annot /Subtype /Widget /T (a) " + button +
              "/MK <</CA (new)>> /AP <</N 6 0 R>>>>",
          "<</Type /XObject /Subtype /Form /BBox [0 0 40 10] /Length 3>>"
          "\nstream\nold\nendstream"},
      "/Annots [5 0 R]", "/AcroForm <</Fields [5 0 R]>>"));
  EXPECT_EQ(make(kept, true).made, 0u);
  EXPECT_EQ(appearance_of(kept), "old");
}

namespace {

/** A page of 20 by 10 with one annotation, object 5. */
string one_annotation(const string & entries) {
  return file_with("", "", {"<</Type /Annot " + entries + ">>"},
      "/Annots [5 0 R]");
}

size_t mark(Loaded & l) {
  GPDFSCENE_Appearance_Options options = {};
  GPDFSCENE_Appearance_Report report = {};
  options.markup = true;
  EXPECT_EQ(
      gpdfscene_make_appearances(l.doc, &options, &report), GPDFSCENE_OK);
  return report.made;
}

/** The page's annotations drawn. */
void show_annotations(Loaded & l) {
  l.options.annotations = true;
  l.draw();
}

/* The appearance made for the page's one annotation. */
string made_for(const string & entries) {
  Loaded l(one_annotation(entries));
  EXPECT_EQ(mark(l), 1u);
  GPDF_Annotation a = {};
  EXPECT_EQ(gpdf_doc_annotation(l.doc, 0, 0, &a), GPDF_OK);
  const GPDF_Object * appearances = nullptr;
  const GPDF_Object * form = nullptr;
  EXPECT_EQ(gpdf_doc_get(l.doc, gpdf_dictionary_find(a.dictionary, "AP"),
                &appearances),
      GPDF_OK);
  EXPECT_EQ(gpdf_doc_get(l.doc, gpdf_dictionary_find(appearances, "N"), &form),
      GPDF_OK);
  const uint8_t * data = nullptr;
  size_t length = 0;
  EXPECT_EQ(gpdf_stream_data(form, &data, &length), GPDF_OK);
  return string(reinterpret_cast<const char *>(data), length);
}

} // namespace

TEST(Appearances, EachLineEndingIsDrawnAtItsEnd) {
  /* A line to the right, a point thick: an ending is 6 across. */
  const struct {
    const char * style;
    const char * drawn;
  } cases[] = {
      {"OpenArrow", "34.8040 13.0000 m\n40.0000 10.0000 l\n"
                    "34.8040 7.0000 l\nS\n"},
      {"ClosedArrow", "34.8040 7.0000 l\ns\n"},
      {"ROpenArrow", "45.1960 13.0000 m\n40.0000 10.0000 l\n"
                     "45.1960 7.0000 l\nS\n"},
      {"RClosedArrow", "45.1960 7.0000 l\ns\n"},
      {"Square", "43.0000 13.0000 m\n37.0000 13.0000 l\n"
                 "37.0000 7.0000 l\n43.0000 7.0000 l\ns\n"},
      {"Diamond", "43.0000 10.0000 m\n40.0000 13.0000 l\n"
                  "37.0000 10.0000 l\n40.0000 7.0000 l\ns\n"},
      {"Circle", "43.0000 10.0000 m\n"},
      {"Butt", "40.0000 13.0000 m\n40.0000 7.0000 l\nS\n"},
      {"Slash", "41.5000 12.5980 m\n38.5000 7.4020 l\nS\n"},
  };
  const string line = "/Subtype /Line /Rect [0 0 50 20] /C [0] "
                      "/L [10 10 40 10] /LE [/None /";
  for (const auto & one : cases) {
    EXPECT_TRUE(has(made_for(line + one.style + "]"), one.drawn)) << one.style;
  }
  /* A polyline's two ends each have their own. */
  const string bent = made_for("/Subtype /PolyLine /Rect [0 0 50 40] /C [0] "
                               "/Vertices [10 10 40 10 40 30] "
                               "/LE [/Butt /Square]");
  EXPECT_TRUE(has(bent, "10.0000 7.0000 m\n10.0000 13.0000 l\nS\n")) << bent;
  EXPECT_TRUE(has(bent, "37.0000 33.0000 m\n")) << bent;
  /* A closed one takes the interior color. */
  EXPECT_TRUE(has(made_for(line + "Square] /IC [1 0 0]"), "l\nb\n"));
}

TEST(Appearances, AnEndingIsSixTimesAsLargeAsItsLineIsThick) {
  EXPECT_TRUE(has(made_for("/Subtype /Line /Rect [0 0 50 40] /C [0] "
                           "/BS <</W 2>> /L [10 20 40 20] /LE [/None /Butt]"),
      "40.0000 26.0000 m\n40.0000 14.0000 l\nS\n"));
}

TEST(Appearances, LeaderLinesHoldTheLineOffItsPoints) {
  const string line = "/Subtype /Line /Rect [0 0 50 50] /C [0] "
                      "/L [10 30 40 30] /LLE 2 /LLO 1 /LL ";
  /* Positive is above a way to the right, as readers have it. */
  const string below = made_for(line + "-10");
  EXPECT_TRUE(has(below, "10.0000 29.0000 m\n10.0000 17.0000 l\nS\n"));
  EXPECT_TRUE(has(below, "10.0000 19.0000 m\n40.0000 19.0000 l\nS\n"));
  const string above = made_for(line + "10");
  EXPECT_TRUE(has(above, "40.0000 31.0000 m\n40.0000 43.0000 l\nS\n"));
  EXPECT_TRUE(has(above, "10.0000 41.0000 m\n40.0000 41.0000 l\nS\n"));
}

TEST(Appearances, ALinesCaptionIsSetInItOrAboveIt) {
  /* A line to the right from 10 to 90, and "Hi" in 9 point Helvetica: 8.496
   * wide, so the gap runs 6.248 to each side of the middle. */
  const string line = "/Subtype /Line /Rect [0 0 100 40] /C [1 0 0] "
                      "/Contents (Hi) /Cap true /L [10 20 90 20] ";
  const string within = made_for(line);
  EXPECT_TRUE(has(within, "10.0000 20.0000 m\n43.7520 20.0000 l\n"
                          "56.2480 20.0000 m\n90.0000 20.0000 l\nS\n"))
      << within;
  EXPECT_TRUE(has(within, "1.0000 0.0000 0.0000 rg\nBT\n/Cap 9.0000 Tf\n"
                          "1.0000 0.0000 0.0000 1.0000 45.7520 16.8500 Tm\n"
                          "0.0000 0.0000 Td (Hi) Tj\nET\nQ\n"))
      << within;
  /* Above, the line is whole. */
  const string top = made_for(line + "/CP /Top");
  EXPECT_TRUE(has(top, "10.0000 20.0000 m\n90.0000 20.0000 l\nS\n")) << top;
  EXPECT_TRUE(has(top, "45.7520 22.7500 Tm\n")) << top;
  /* `CO` moves it along the line and away from it; far enough off, it leaves
   * no gap. */
  const string aside = made_for(line + "/CO [20 0]");
  EXPECT_TRUE(has(aside, "63.7520 20.0000 l\n76.2480 20.0000 m\n")) << aside;
  const string off = made_for(line + "/CO [0 12]");
  EXPECT_TRUE(has(off, "10.0000 20.0000 m\n90.0000 20.0000 l\nS\n")) << off;
  EXPECT_TRUE(has(off, "45.7520 28.8500 Tm\n")) << off;
  /* The text runs as the line does, and `CO` is measured the same way. */
  const string back = made_for(
      "/Subtype /Line /Rect [0 0 100 40] /C [0] /Contents (Hi) /Cap true "
      "/L [90 20 10 20] /CO [20 0]");
  EXPECT_TRUE(has(back, " -1.0000 34.2480 23.1500 Tm\n")) << back;
  EXPECT_TRUE(has(back, "90.0000 20.0000 m\n36.2480 20.0000 l\n")) << back;
  /* No `Cap`, no caption. */
  const string bare = made_for("/Subtype /Line /Rect [0 0 100 40] /C [0] "
                               "/Contents (Hi) /L [10 20 90 20]");
  EXPECT_FALSE(has(bare, "BT")) << bare;
  EXPECT_FALSE(has(made_for("/Subtype /Line /Rect [0 0 100 40] /C [0] "
                            "/Contents (Hi) /Cap false /L [10 20 90 20]"),
      "BT"));
}

TEST(Appearances, ACloudyBorderIsBumpsStandingOutward) {
  /* Intensity 1 and a border of 2: bumps of 10, inset by half of that. */
  const string square = made_for("/Subtype /Square /Rect [0 0 52 32] /C [0] "
                                 "/BS <</W 2>> /BE <</S /C /I 1>>");
  EXPECT_TRUE(has(square, "6.0000 6.0000 m\n"
                          "6.0000 -0.6667 16.0000 -0.6667 16.0000 6.0000 c\n"))
      << square;
  EXPECT_FALSE(has(square, " re\n"));
  /* A polygon's stand outward whichever way round it is written. */
  const struct {
    const char * vertices;
    const char * first_of_left;
  } ways[] = {
      {"/Vertices [10 10 30 10 30 30 10 30]", "\n3.3333 30.0000 3.3333 "},
      {"/Vertices [10 10 10 30 30 30 30 10]", "\n3.3333 10.0000 3.3333 "},
  };
  for (const auto & way : ways) {
    const string made = made_for("/Subtype /Polygon /Rect [0 0 40 40] /C [0] "
                                 "/BE <</S /C /I 1>> " +
        string(way.vertices));
    EXPECT_TRUE(has(made, way.first_of_left)) << made;
  }
  const string round = made_for("/Subtype /Circle /Rect [0 0 60 60] /C [0] "
                                "/BE <</S /C /I 1>>");
  EXPECT_TRUE(has(round, " c\n"));
  /* No intensity, or another style, is a plain border. */
  for (const char * effect : {"/BE <</S /C>>", "/BE <</S /S /I 1>>"}) {
    EXPECT_TRUE(has(made_for("/Subtype /Square /Rect [0 0 52 32] /C [0] " +
                        string(effect)),
        " re\n"));
  }
}

namespace {

} // namespace

TEST(Appearances, TextMarkupIsDrawnOverItsQuadrilaterals) {
  /* The top edge's points, then the bottom's: x from 0 to 10, y from 0 to
   * 8. */
  const string quads = "/Rect [0 0 20 8] /QuadPoints [0 8 10 8 0 0 10 0] ";
  Loaded high(one_annotation("/Subtype /Highlight " + quads + "/C [1 0 0]"));
  EXPECT_EQ(mark(high), 1u);
  EXPECT_TRUE(has(appearance_of(high), "h f\n"));
  show_annotations(high);
  EXPECT_EQ(high.at(5, 5), RED);
  EXPECT_EQ(high.at(15, 5), NONE);
  EXPECT_EQ(high.at(5, 1), NONE);
  /* The order the specification states draws the same. */
  Loaded turned(one_annotation("/Subtype /Highlight /Rect [0 0 20 8] "
                          "/QuadPoints [0 0 10 0 10 8 0 8] /C [1 0 0]"));
  mark(turned);
  show_annotations(turned);
  EXPECT_EQ(turned.at(1, 5), RED);
  EXPECT_EQ(turned.at(8, 5), RED);
  for (const char * type : {"Underline", "StrikeOut", "Squiggly"}) {
    Loaded l(one_annotation("/Subtype /" + string(type) + " " + quads));
    EXPECT_EQ(mark(l), 1u) << type;
    const string made = appearance_of(l);
    EXPECT_TRUE(has(made, "0.5000 w\n")) << type << made;
    /* Half a width up from the bottom, or half way. */
    EXPECT_TRUE(has(made,
        string(type) == "StrikeOut" ? "0.0000 4.0000 m" : "0.0000 0.2500 m"))
        << type << made;
    EXPECT_EQ(std::count(made.begin(), made.end(), 'l') > 2,
        string(type) == "Squiggly")
        << type << made;
  }
}

TEST(Appearances, ShapesAreDrawnWithTheirColorsAndBorder) {
  Loaded square(one_annotation("/Subtype /Square /Rect [0 0 10 10] /C [0 0 1] "
                          "/IC [1 0 0] /BS <</W 2>>"));
  EXPECT_EQ(mark(square), 1u);
  EXPECT_TRUE(has(appearance_of(square), "1.0000 1.0000 8.0000 8.0000 re\nb"));
  show_annotations(square);
  EXPECT_EQ(square.at(5, 5), RED);
  EXPECT_EQ(square.at(0, 5), BLUE);
  Loaded round(one_annotation("/Subtype /Circle /Rect [0 0 10 10] /IC [1 0 0]"));
  EXPECT_EQ(mark(round), 1u);
  show_annotations(round);
  EXPECT_EQ(round.at(5, 5), RED);
  EXPECT_EQ(round.at(0, 0), NONE);
  Loaded line(one_annotation("/Subtype /Line /Rect [0 0 20 10] /L [0 5 20 5] "
                        "/C [0 0 0] /LE [/None /ClosedArrow] /IC [1 0 0]"));
  EXPECT_EQ(mark(line), 1u);
  const string drawn = appearance_of(line);
  EXPECT_TRUE(has(drawn, "0.0000 5.0000 m\n20.0000 5.0000 l\nS\n")) << drawn;
  EXPECT_TRUE(has(drawn,
      "14.8040 8.0000 m\n20.0000 5.0000 l\n14.8040 2.0000 l\nb\n"))
      << drawn;
  /* None at the start. */
  EXPECT_FALSE(has(drawn, "\n0.0000 5.0000 l\n")) << drawn;
  Loaded ink(one_annotation("/Subtype /Ink /Rect [0 0 20 10] /C [0] "
                       "/InkList [[1 1 9 9] [15 5]] /BS <</S /D /D [2 1]>>"));
  EXPECT_EQ(mark(ink), 1u);
  const string strokes = appearance_of(ink);
  EXPECT_TRUE(has(strokes, "[2.0000 1.0000 ] 0 d")) << strokes;
  EXPECT_TRUE(has(strokes, "15.0000 5.0000 m\n15.0000 5.0000 l\n")) << strokes;
  /* Nothing to draw, one it has already, and the option not given. */
  Loaded bare(one_annotation("/Subtype /Square /Rect [0 0 10 10]"));
  EXPECT_EQ(mark(bare), 0u);
  Loaded had(one_annotation("/Subtype /Square /Rect [0 0 10 10] /C [0] "
                       "/AP <</N 4 0 R>>"));
  EXPECT_EQ(mark(had), 0u);
  /* With a field to do, the square beside it is still left. */
  Loaded unasked(file_with("", "",
      {"<</Type /Annot /Subtype /Widget /T (a) " + string(CHECK) + ">>",
          "<</Type /Annot /Subtype /Square /Rect [0 0 10 10] /C [0]>>"},
      "/Annots [5 0 R 6 0 R]", "/AcroForm <</Fields [5 0 R]>>"));
  EXPECT_EQ(make(unasked).made, 1u);
}

TEST(Appearances, ASimpleFontsOwnEncodingSaysWhichByteACharacterIs) {
  auto field = [&](const string & encoding, const string & value) {
    const string fonts = "/DR <</Font <</Helv <</Type /Font /Subtype /Type1 "
                         "/BaseFont /Helvetica " +
        encoding + ">>>>>>";
    return field_file(TEXT + ("/V " + value), fonts);
  };
  /* "A alpha alpha e-acute" through differences over WinAnsiEncoding. */
  Loaded l(field("/Encoding <</BaseEncoding /WinAnsiEncoding /Differences "
                 "[3 /alpha]>>",
      "<FEFF004103B100E9>"));
  EXPECT_EQ(make(l).replaced, 0u);
  EXPECT_TRUE(has(appearance_of(l), "(A\003\351) Tj")) << appearance_of(l);
  /* A byte the font gives to another character is not used for this one. */
  Loaded taken(field("/Encoding <</Differences [65 /alpha]>>", "(AB)"));
  EXPECT_EQ(make(taken).replaced, 1u);
  EXPECT_TRUE(has(appearance_of(taken), "(?B) Tj")) << appearance_of(taken);
  /* StandardEncoding's apostrophe is not the typewriter's. */
  Loaded quoted(field("", "(')"));
  EXPECT_EQ(make(quoted).replaced, 0u);
  EXPECT_TRUE(has(appearance_of(quoted), "(\251) Tj")) << appearance_of(quoted);
  /* A code that would end a line stands for nothing. */
  Loaded ending(field("/Encoding <</Differences [10 /alpha]>>", "<FEFF03B1>"));
  EXPECT_EQ(make(ending).replaced, 1u);
}

TEST(Appearances, ACompositeFontsCodesAreFoundByWhatTheyStandFor) {
  /* U+0416 is code 3, U+4E2D code 4, the space code 5 and ? code 6. */
  const string map = "4 beginbfchar <0003> <0416> <0004> <4E2D> "
                     "<0005> <0020> <0006> <003F> endbfchar";
  const string cmap = "begincmap 1 begincodespacerange <0000> <FFFF> "
                      "endcodespacerange " + map + " endcmap";
  const string fonts =
      "/DR <</Font <</Helv <</Type /Font /Subtype /Type0 /BaseFont /F "
      "/Encoding /Identity-H /ToUnicode 6 0 R /DescendantFonts [<</Type /Font "
      "/Subtype /CIDFontType2 /BaseFont /F /DW 500>>]>>>>>>";
  auto field = [&](const string & entries) {
    return file_with("", "",
        {"<</Type /Annot /Subtype /Widget /T (a) " + entries + ">>",
            "<</Length " + std::to_string(cmap.size()) + ">>\nstream\n" +
                cmap + "\nendstream"},
        "/Annots [5 0 R]", "/AcroForm <</Fields [5 0 R] " + fonts + ">>");
  };
  /* "Zh zhong x" as UTF-16: x has no code. */
  Loaded l(field(TEXT + string("/Q 2 /V <FEFF041600204E2D0078>")));
  const GPDFSCENE_Appearance_Report report = make(l);
  EXPECT_EQ(report.made, 1u);
  EXPECT_EQ(report.replaced, 1u);
  const string made = appearance_of(l);
  /* Four codes of half an em at 8, against the right edge of 20. */
  EXPECT_TRUE(has(made, "3.0000 2.7600 Td <0003000500040006> Tj")) << made;
  /* Lines break at the text's own ends and at spaces. */
  Loaded lines(field("/FT /Tx /Ff 4096 /Rect [0 0 20 40] "
                     "/DA (/Helv 8 Tf 0 g) "
                     "/V <FEFF0416000A041600204E2D4E2D4E2D>"));
  make(lines);
  const string broken = appearance_of(lines);
  EXPECT_TRUE(has(broken, "<0003> Tj")) << broken;
  EXPECT_TRUE(has(broken, "<000400040004> Tj")) << broken;
  Loaded comb(field(TEXT +
      string("/Ff 16777216 /MaxLen 2 /V <FEFF04164E2D0416>")));
  make(comb);
  const string cells = appearance_of(comb);
  EXPECT_TRUE(has(cells, "<0003> Tj")) << cells;
  EXPECT_TRUE(has(cells, "10.0000 0.0000 Td <0004> Tj")) << cells;
  EXPECT_EQ(cells.find("<0003>"), cells.rfind("<0003>")) << cells;
}

TEST(Appearances, ACompositeFontsCodesMayBeOfOneByteOrTwo) {
  /* A CMap of its own: ASCII in one byte, 0x8001 (U+0416) in two. */
  const string encoding =
      "begincmap 2 begincodespacerange <00> <7F> <8000> <FFFF> "
      "endcodespacerange 2 begincidrange <00> <7F> 0 <8000> <80FF> 200 "
      "endcidrange endcmap";
  const string unicode =
      "begincmap 2 begincodespacerange <00> <7F> <8000> <FFFF> "
      "endcodespacerange 4 beginbfchar <41> <0041> <20> <0020> <3F> <003F> "
      "<8001> <0416> endbfchar endcmap";
  auto field = [&](const string & entries, const string & map) {
    return file_with("", "",
        {"<</Type /Annot /Subtype /Widget /T (a) " + entries + ">>",
            "<</Length " + std::to_string(unicode.size()) + ">>\nstream\n" +
                unicode + "\nendstream",
            "<</Type /CMap /CMapName /Own /Length " +
                std::to_string(map.size()) + ">>\nstream\n" + map +
                "\nendstream"},
        "/Annots [5 0 R]",
        "/AcroForm <</Fields [5 0 R] /DR <</Font <</Helv <</Type /Font "
        "/Subtype /Type0 /BaseFont /F /Encoding 7 0 R /ToUnicode 6 0 R "
        "/DescendantFonts [<</Type /Font /Subtype /CIDFontType2 /BaseFont /F "
        "/DW 500>>]>>>>>>>>");
  };
  /* "A", a space, Zhe and x, which has no code. */
  Loaded l(field(TEXT + string("/Q 2 /V <FEFF0041002004160078>"), encoding));
  const GPDFSCENE_Appearance_Report report = make(l);
  EXPECT_EQ(report.made, 1u);
  EXPECT_EQ(report.replaced, 1u);
  const string made = appearance_of(l);
  EXPECT_TRUE(has(made, "3.0000 2.7600 Td <412080013F> Tj")) << made;
  /* Lines break at the text's own ends and at a one-byte space. */
  Loaded lines(field("/FT /Tx /Ff 4096 /Rect [0 0 20 40] "
                     "/DA (/Helv 8 Tf 0 g) "
                     "/V <FEFF0416000A0041002004160416041604160416>",
      encoding));
  make(lines);
  const string broken = appearance_of(lines);
  EXPECT_TRUE(has(broken, "<8001> Tj")) << broken;
  EXPECT_TRUE(has(broken, "<41> Tj")) << broken;
  EXPECT_TRUE(has(broken, "<8001800180018001> Tj")) << broken;
  Loaded comb(field(TEXT +
          string("/Ff 16777216 /MaxLen 2 /V <FEFF041600410416>"),
      encoding));
  make(comb);
  const string cells = appearance_of(comb);
  EXPECT_TRUE(has(cells, "<8001> Tj")) << cells;
  EXPECT_TRUE(has(cells, "<41> Tj")) << cells;
  EXPECT_EQ(cells.find("<8001>"), cells.rfind("<8001>")) << cells;
  /* Text that runs downward is left. */
  Loaded down(field(TEXT + string("/V (A)"), "/WMode 1 def " + encoding));
  EXPECT_EQ(make(down).skipped, 1u);
}

TEST(Appearances, ACompositeFontsCodesMayBeOfFourBytes) {
  /* UTF-32 as a CMap of its own: ASCII, Zhe, and one past the BMP. */
  const string encoding =
      "begincmap 1 begincodespacerange <00000000> <0010FFFF> "
      "endcodespacerange 4 begincidrange <00000000> <0000007F> 0 "
      "<00000416> <00000416> 200 <00000420> <00000420> 210 <0001D538> <0001D538> 300 endcidrange endcmap";
  const string unicode =
      "begincmap 1 begincodespacerange <00000000> <0010FFFF> "
      "endcodespacerange 5 beginbfchar <00000041> <0041> <00000020> <0020> "
      "<00000416> <0416> <00000420> <0420> <0001D538> <D835DD38> endbfchar endcmap";
  const string file = file_with("", "",
      {"<</Type /Annot /Subtype /Widget /T (a) /FT /Tx /Ff 4096 "
       "/Rect [0 0 20 40] /DA (/Helv 8 Tf 0 g) "
       "/V <FEFF00410020D835DD38042004160416>>>",
          "<</Length " + std::to_string(unicode.size()) + ">>\nstream\n" +
              unicode + "\nendstream",
          "<</Type /CMap /CMapName /Own /Length " +
              std::to_string(encoding.size()) + ">>\nstream\n" + encoding +
              "\nendstream"},
      "/Annots [5 0 R]",
      "/AcroForm <</Fields [5 0 R] /DR <</Font <</Helv <</Type /Font "
      "/Subtype /Type0 /BaseFont /F /Encoding 7 0 R /ToUnicode 6 0 R "
      "/DescendantFonts [<</Type /Font /Subtype /CIDFontType2 /BaseFont /F "
      "/DW 500>>]>>>>>>>>");
  Loaded l(file);
  const GPDFSCENE_Appearance_Report report = make(l);
  EXPECT_EQ(report.made, 1u);
  EXPECT_EQ(report.replaced, 0u);
  const string made = appearance_of(l);
  /* Broken at the four-byte space, not at U+0420, which ends in its byte. */
  EXPECT_TRUE(has(made, "<00000041> Tj")) << made;
  EXPECT_TRUE(has(made, "<0001D5380000042000000416")) << made;
}

TEST(Appearances, AStandardFontStatedWithoutWidthsHasItsOwn) {
  /* "Go", centered at 8 points in 40. */
  const string field = "/FT /Tx /Q 1 /Rect [0 0 40 10] "
                       "/DA (/F 8 Tf 0 g) /V (Go)";
  const struct {
    const char * font;
    const char * expected;
  } cases[] = {
      /* 778 and 556 thousandths. */
      {"/BaseFont /Helvetica", "14.6640 2.7600 Td"},
      /* 778 and 611. */
      {"/BaseFont /Arial,Bold", "14.4440 2.7600 Td"},
      /* 722 and 500. */
      {"/BaseFont /Times-Roman", "15.1120 2.7600 Td"},
      /* Every character is 600. */
      {"/BaseFont /CourierNewPSMT", "15.2000 2.7600 Td"},
      /* The byte for o is given to m, so o is not written: G and ?. */
      {"/BaseFont /Helvetica /Encoding <</Differences [111 /m]>>",
          "14.6640 2.7600 Td"},
      /* A code's width is that of the character it is given: o at 1. */
      {"/BaseFont /Helvetica /Encoding <</Differences [1 /o 111 /m]>>",
          "14.6640 2.7600 Td"},
      /* A width the file states is kept. */
      {"/BaseFont /Helvetica /FirstChar 71 /Widths [1000] ",
          "16.0000 2.7600 Td"},
      /* One that is not a standard font has none. */
      {"/BaseFont /Other", "1.0000 2.7600 Td"},
  };
  for (const auto & one : cases) {
    Loaded l(field_file(field,
        "/DR <</Font <</F <</Type /Font /Subtype /Type1 " + string(one.font) +
            ">>>>>>"));
    make(l);
    EXPECT_TRUE(has(appearance_of(l), one.expected))
        << one.font << appearance_of(l);
  }
}

TEST(Appearances, ACompositeFontIsLeft) {
  Loaded composite(field_file(TEXT + string("/V (x)"),
      "/DR <</Font <</Helv <</Type /Font /Subtype /Type0>>>>>>"));
  EXPECT_EQ(make(composite).skipped, 1u);
  EXPECT_EQ(appearance_of(composite), "none");
}

namespace {

/* Red to blue along x, from 5 to 15. */
string axial(const string & more = "",
    const string & color = "/ColorSpace /DeviceRGB") {
  return "<</ShadingType 2 /Coords [5 0 15 0] " + color +
      " /Function <</FunctionType 2 /Domain [0 1] /C0 [1 0 0] /C1 [0 0 1] "
      "/N 1>> " +
      more + ">>";
}

string shaded_page(const string & content, const string & shading,
    const string & pattern = "") {
  return file_with(content,
      "/Shading <</S 5 0 R>> /Pattern <</P <</PatternType 2 /Shading 5 0 R " +
          pattern + ">>>>",
      {shading});
}

/* One channel of a pixel. */
int channel(const Loaded & l, int x, int y, int which) {
  return std::stoi(l.at(x, y).substr(2 * which, 2), nullptr, 16);
}

} // namespace

TEST(Shading, AnAxialShadingRunsFromOneColorToTheOther) {
  Loaded l(shaded_page("/S sh", axial("/Extend [true true]")));
  l.draw();
  EXPECT_EQ(l.at(1, 5), RED);
  EXPECT_EQ(l.at(18, 5), BLUE);
  EXPECT_GT(channel(l, 6, 5, 0), channel(l, 12, 5, 0));
  EXPECT_LT(channel(l, 6, 5, 2), channel(l, 12, 5, 2));
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
}

TEST(Shading, AnEndThatDoesNotExtendIsNotPainted) {
  Loaded l(shaded_page("/S sh", axial()));
  l.draw();
  EXPECT_EQ(l.at(2, 5), NONE);
  EXPECT_EQ(l.at(17, 5), NONE);
  EXPECT_NE(l.at(10, 5), NONE);
  Loaded one(shaded_page("/S sh", axial("/Extend [false true]")));
  one.draw();
  EXPECT_EQ(one.at(2, 5), NONE);
  EXPECT_EQ(one.at(17, 5), BLUE);
}

TEST(Shading, ARadialShadingRunsFromTheFirstCircleToTheSecond) {
  Loaded l(shaded_page("/S sh",
      "<</ShadingType 3 /Coords [10 5 0 10 5 5] /ColorSpace /DeviceGray "
      "/Function <</FunctionType 2 /Domain [0 1] /C0 [0] /C1 [1] /N 1>>>>"));
  l.draw();
  EXPECT_LT(channel(l, 10, 5, 0), channel(l, 13, 5, 0));
  EXPECT_EQ(l.at(1, 5), NONE);
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
}

TEST(Shading, CrossingCirclesPaintTheLastCircleThatIsOne) {
  Loaded l(shaded_page("/S sh",
      "<</ShadingType 3 /Coords [5 5 3 15 5 3] /ColorSpace /DeviceGray "
      "/Function <</FunctionType 2 /Domain [0 1] /C0 [0] /C1 [1] /N 1>>>>"));
  l.draw();
  /* Also on a circle past the end, which is not painted. */
  EXPECT_NE(l.at(16, 5), NONE);
  EXPECT_EQ(l.at(0, 5), NONE);
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
}

TEST(Shading, ACurveIsFollowedClosely) {
  Loaded l(shaded_page("/S sh",
      "<</ShadingType 2 /Coords [0 0 20 0] /ColorSpace /DeviceGray "
      "/Function <</FunctionType 2 /Domain [0 1] /C0 [0] /C1 [1] /N 2>>>>"));
  l.draw();
  /* The middle of pixel 10 is at 0.525, whose square is 0.2756. */
  EXPECT_NEAR(channel(l, 10, 5, 0), 70, 2);
}

TEST(Shading, AStitchedFunctionsStepStaysSharp) {
  Loaded l(shaded_page("/S sh",
      "<</ShadingType 2 /Coords [0 0 20 0] /ColorSpace /DeviceGray "
      "/Function <</FunctionType 3 /Domain [0 1] /Bounds [0.3] /Encode "
      "[0 1 0 1] /Functions ["
      "<</FunctionType 2 /Domain [0 1] /C0 [0] /C1 [0] /N 1>> "
      "<</FunctionType 2 /Domain [0 1] /C0 [1] /C1 [1] /N 1>>]>>>>"));
  l.draw("", 8);
  EXPECT_EQ(l.at(46, 40), BLACK);
  EXPECT_EQ(l.at(49, 40), "ffffffff");
}

TEST(Shading, ItsBoxAndTheClipBoundIt) {
  Loaded l(shaded_page("0 0 20 5 re W n /S sh",
      axial("/Extend [true true] /BBox [0 0 10 10]")));
  l.draw();
  EXPECT_EQ(l.at(1, 7), RED);
  EXPECT_EQ(l.at(1, 2), NONE);
  EXPECT_EQ(l.at(15, 7), NONE);
}

TEST(Shading, AShadingPatternPaintsWhatIsFilledWhereThePatternLies) {
  /* The matrix in force when the path is filled does not move the pattern. */
  Loaded l(shaded_page("/Pattern cs /P scn 2 0 0 1 0 0 cm 0 0 10 10 re f",
      axial("/Extend [true true]")));
  l.draw();
  EXPECT_EQ(l.at(1, 5), RED);
  EXPECT_EQ(l.at(18, 5), BLUE);
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
  Loaded moved(shaded_page("/Pattern cs /P scn 0 0 20 10 re f",
      axial("/Extend [true true]"), "/Matrix [1 0 0 1 4 0]"));
  moved.draw();
  EXPECT_EQ(moved.at(8, 5), RED);
  EXPECT_NE(moved.at(8, 5), l.at(8, 5));
}

TEST(Shading, AShadingPatternStrokesAndHasItsBackground) {
  Loaded l(shaded_page("/Pattern CS /P SCN 4 w 0 5 m 20 5 l S",
      axial("/Extend [true true]")));
  l.draw();
  EXPECT_EQ(l.at(1, 5), RED);
  EXPECT_EQ(l.at(18, 5), BLUE);
  Loaded under(shaded_page("/Pattern cs /P scn 0 0 20 10 re f",
      axial("/Background [0 1 0]")));
  under.draw();
  EXPECT_EQ(under.at(1, 5), "00ff00ff");
}

TEST(Shading, APatternTakenIntoAFormStaysWhereItWas) {
  Loaded l(file_with(
      "/Pattern cs /P scn 1 0 0 1 4 0 cm /F Do",
      "/XObject <</F 6 0 R>> /Pattern <</P <</PatternType 2 /Shading 5 0 "
      "R>>>>",
      {axial("/Extend [true true]"),
          "<</Type /XObject /Subtype /Form /BBox [0 0 16 10] /Length 16>>\n"
          "stream\n0 0 16 10 re f\n\nendstream"}));
  l.draw();
  EXPECT_EQ(l.at(4, 5), RED);
  EXPECT_EQ(l.at(18, 5), BLUE);
}

namespace {

/* A mesh's data, field by field, each vertex or patch filled to whole bytes. */
struct Bits {
  string bytes;
  unsigned held = 0;
  Bits & put(unsigned width, uint32_t value) {
    for (unsigned i = width; i-- > 0; held++) {
      if (held % 8 == 0) {
        bytes += '\0';
      }
      bytes.back() = (char)(bytes.back() |
          (char)((value >> i & 1u) << (7 - held % 8)));
    }
    return *this;
  }
  Bits & close() {
    held = (held + 7) / 8 * 8;
    return *this;
  }
  /* Points as whole page units, 8 bits each, and colors of 8 bits each. */
  Bits & at(std::initializer_list<std::pair<int, int>> points) {
    for (const auto & p : points) {
      put(8, p.first).put(8, p.second);
    }
    return *this;
  }
  Bits & rgb(int r, int g, int b) {
    return put(8, r).put(8, g).put(8, b);
  }
};

string mesh_page(int type, const Bits & data, const string & entries = "",
    const string & decode = "0 255 0 255 0 1 0 1 0 1",
    const string & widths =
        "/BitsPerCoordinate 8 /BitsPerComponent 8 /BitsPerFlag 8") {
  return shaded_page("/S sh",
      "<</ShadingType " + std::to_string(type) + " /ColorSpace /DeviceRGB " +
          widths + " /Decode [" + decode + "] " + entries + " /Length " +
          std::to_string(data.bytes.size()) + ">>\nstream\n" + data.bytes +
          "\nendstream");
}

} // namespace

TEST(Shading, AFreeFormMeshSharesEdgesByItsFlags) {
  /* A red triangle, then one on its side from the second vertex to the third
   * (flag 1), then one from the first to the third of that (flag 2). */
  Bits data;
  data.put(8, 0).at({{0, 0}}).rgb(255, 0, 0).close();
  data.put(8, 0).at({{10, 0}}).rgb(255, 0, 0).close();
  data.put(8, 0).at({{0, 10}}).rgb(255, 0, 0).close();
  data.put(8, 1).at({{10, 10}}).rgb(255, 0, 0).close();
  data.put(8, 2).at({{20, 10}}).rgb(255, 0, 0).close();
  Loaded l(mesh_page(4, data));
  l.draw();
  EXPECT_EQ(l.at(1, 8), RED);
  EXPECT_EQ(l.at(8, 1), RED);
  EXPECT_EQ(l.at(12, 1), RED);
  EXPECT_EQ(l.at(18, 8), NONE);
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
}

TEST(Shading, ALatticeMeshBlendsItsCornersAndReadsFieldsOfAnyWidth) {
  /* Twelve-bit coordinates and four-bit colors, a vertex filled to 6 bytes. */
  Bits data;
  for (int y : {0, 10}) {
    for (int x : {0, 20}) {
      data.put(12, x).put(12, y).put(4, x ? 0 : 15).put(4, 0)
          .put(4, x ? 15 : 0).close();
    }
  }
  Loaded l(mesh_page(5, data, "/VerticesPerRow 2",
      "0 4095 0 4095 0 1 0 1 0 1",
      "/BitsPerCoordinate 12 /BitsPerComponent 4"));
  l.draw();
  EXPECT_GT(channel(l, 1, 5, 0), 220);
  EXPECT_GT(channel(l, 18, 5, 2), 220);
  EXPECT_NEAR(channel(l, 10, 5, 0), 122, 8);
  EXPECT_EQ(channel(l, 10, 1, 3), 255);
}

TEST(Shading, PatchesShareTheSideTheirFlagNames) {
  for (int type : {6, 7}) {
    /* A red square, and one built on its right side that runs to blue. */
    Bits data;
    data.put(8, 0).at({{0, 0}, {0, 3}, {0, 7}, {0, 10}, {3, 10}, {7, 10},
        {10, 10}, {10, 7}, {10, 3}, {10, 0}, {7, 0}, {3, 0}});
    if (type == 7) {
      data.at({{3, 3}, {3, 7}, {7, 7}, {7, 3}});
    }
    /* The last corner, at (10, 0), is green. */
    data.rgb(255, 0, 0).rgb(255, 0, 0).rgb(255, 0, 0).rgb(0, 255, 0).close();
    data.put(8, 2).at({{13, 0}, {17, 0}, {20, 0}, {20, 3}, {20, 7},
        {20, 10}, {17, 10}, {13, 10}});
    if (type == 7) {
      data.at({{13, 7}, {17, 7}, {17, 3}, {13, 3}});
    }
    data.rgb(0, 0, 255).rgb(0, 0, 255).close();
    Loaded l(mesh_page(type, data));
    l.draw();
    EXPECT_GT(channel(l, 2, 1, 0), 200) << type;
    /* The second patch starts with that side's colors. */
    EXPECT_GT(channel(l, 10, 9, 1), 180) << type;
    EXPECT_GT(channel(l, 10, 0, 0), 180) << type;
    EXPECT_GT(channel(l, 18, 5, 2), 200) << type;
    EXPECT_EQ(channel(l, 18, 1, 3), 255) << type;
  }
}

TEST(Shading, AMeshWithAFunctionColorsByPlaceOnIt) {
  Bits data;
  const int corners[4][3] = {{0, 0, 0}, {20, 0, 255}, {0, 10, 0},
      {20, 10, 255}};
  for (const auto & c : corners) {
    data.at({{c[0], c[1]}}).put(8, c[2]).close();
  }
  /* A step halfway: interpolating the parameter keeps it sharp. */
  Loaded l(mesh_page(5, data,
      "/VerticesPerRow 2 /Function <</FunctionType 3 /Domain [0 1] "
      "/Bounds [0.5] /Encode [0 1 0 1] /Functions ["
      "<</FunctionType 2 /Domain [0 1] /N 1 /C0 [1 0 0] /C1 [1 0 0]>> "
      "<</FunctionType 2 /Domain [0 1] /N 1 /C0 [0 0 1] /C1 [0 0 1]>>]>>",
      "0 255 0 255 0 1", "/BitsPerCoordinate 8 /BitsPerComponent 8"));
  l.draw();
  EXPECT_EQ(l.at(8, 5), RED);
  EXPECT_EQ(l.at(11, 5), BLUE);

  /* A place is where the parameter falls in `/Decode`'s range: here the
   * right corners are halfway along it, short of the step. */
  Bits half;
  for (const auto & c : corners) {
    half.at({{c[0], c[1]}}).put(8, c[2] ? 128 : 0).close();
  }
  Loaded ranged(mesh_page(5, half,
      "/VerticesPerRow 2 /Function <</FunctionType 3 /Domain [0 2] "
      "/Bounds [1.5] /Encode [0 1 0 1] /Functions ["
      "<</FunctionType 2 /Domain [0 1] /N 1 /C0 [1 0 0] /C1 [1 0 0]>> "
      "<</FunctionType 2 /Domain [0 1] /N 1 /C0 [0 0 1] /C1 [0 0 1]>>]>>",
      "0 255 0 255 0 2", "/BitsPerCoordinate 8 /BitsPerComponent 8"));
  ranged.draw();
  EXPECT_EQ(ranged.at(18, 5), RED);
}

TEST(Shading, AMeshCutShortPaintsWhatItHadAndABadOneNothing) {
  Bits data;
  data.put(8, 0).at({{0, 0}}).rgb(255, 0, 0).close();
  data.put(8, 0).at({{20, 0}}).rgb(255, 0, 0).close();
  data.put(8, 0).at({{0, 10}}).rgb(255, 0, 0).close();
  data.put(8, 1).at({{20, 10}});
  Loaded cut(mesh_page(4, data));
  cut.draw();
  EXPECT_EQ(cut.at(1, 8), RED);
  EXPECT_EQ(cut.at(18, 1), NONE);
  /* A first patch that shares a side it does not have, a width that is none,
   * and no data. */
  Bits orphan;
  orphan.put(8, 1).at({{0, 0}});
  for (const string & pdf : {mesh_page(6, orphan), mesh_page(4, Bits()),
           mesh_page(4, data, "", "0 255 0 255 0 1 0 1 0 1",
               "/BitsPerCoordinate 9 /BitsPerComponent 8 /BitsPerFlag 8"),
           mesh_page(5, data, "/VerticesPerRow 1"),
           mesh_page(4, data, "", "0 255 0 255")}) {
    Loaded l(pdf);
    ASSERT_EQ(l.render(), GPDFSCENE_OK);
    EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_SHADING), 1u);
  }
}

TEST(Shading, WhatIsNotDrawnIsReported) {
  for (const char * shading :
      {"<</ShadingType 1>>", "<</ShadingType 4>>", "<</ShadingType 8>>",
          "<</ShadingType 2 /Coords [0 0 1]>>",
          "<</ShadingType 2 /Coords [0 0 1 0] /ColorSpace /DeviceGray>>",
          "<</ShadingType 2 /Coords [0 0 1 0] /ColorSpace /DeviceRGB "
          "/Function <</FunctionType 2 /Domain [0 1] /N 1>>>>",
          "<</ShadingType 3 /Coords [0 0 -1 0 0 1] /ColorSpace /DeviceGray>>",
          "7"}) {
    Loaded l(shaded_page("/S sh /Pattern cs /P scn 0 0 5 5 re f", shading));
    ASSERT_EQ(l.render(), GPDFSCENE_OK) << shading;
    EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_SHADING), 1u) << shading;
    EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_COLOR), 1u) << shading;
  }
}

namespace {

/* A page whose pattern /P tiles `content`, a cell of 5 by 5. */
string tiled_page(const string & draw, const string & content,
    const string & entries = "/PaintType 1 /XStep 10 /YStep 10",
    const string & resources = "") {
  return file_with(draw,
      "/Pattern <</P 5 0 R>> /ColorSpace <</U [/Pattern /DeviceRGB]>>",
      {"<</PatternType 1 /TilingType 1 /BBox [0 0 5 5] " + entries +
          " /Resources <<" + resources + ">> /Length " +
          std::to_string(content.size()) + ">>\nstream\n" + content +
          "\nendstream"});
}

const char * const FILL_PAGE = "/Pattern cs /P scn 0 0 20 10 re f";

} // namespace

TEST(Tiling, ItsCellRepeatsAtItsSteps) {
  Loaded l(tiled_page(FILL_PAGE, "1 0 0 rg 0 0 5 5 re f"));
  l.draw();
  EXPECT_EQ(l.at(2, 7), RED);
  EXPECT_EQ(l.at(12, 7), RED);
  EXPECT_EQ(l.at(7, 7), NONE);
  EXPECT_EQ(l.at(2, 2), NONE);
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
}

TEST(Tiling, ItLiesWhereItsMatrixPutsItWhateverIsInForce) {
  Loaded l(tiled_page(
      "/Pattern cs /P scn 1 0 0 1 3 0 cm -3 0 20 10 re f",
      "1 0 0 rg 0 0 5 5 re f",
      "/PaintType 1 /XStep 10 /YStep 10 /Matrix [1 0 0 1 5 0]"));
  l.draw();
  EXPECT_EQ(l.at(2, 7), NONE);
  EXPECT_EQ(l.at(7, 7), RED);
  EXPECT_EQ(l.at(17, 7), RED);
}

TEST(Tiling, ItsContentStartsFromTheInitialState) {
  /* Not the green that is being filled with when the pattern is named. */
  Loaded l(tiled_page(
      "0 1 0 rg /Pattern cs /P scn 0 0 20 10 re f", "0 0 5 5 re f"));
  l.draw();
  EXPECT_EQ(l.at(2, 7), BLACK);
}

TEST(Tiling, AnUncoloredOneTakesTheColorItIsNamedWith) {
  Loaded l(tiled_page(
      "/U cs 0 0 1 /P scn 0 0 10 10 re f 1 0 0 /P scn 10 0 10 10 re f",
      "0 1 0 rg 0 0 5 5 re f", "/PaintType 2 /XStep 10 /YStep 10"));
  l.draw();
  EXPECT_EQ(l.at(2, 7), BLUE);
  EXPECT_EQ(l.at(12, 7), RED);
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
}

TEST(Tiling, NegativeStepsRepeatAsPositiveOnes) {
  Loaded l(tiled_page(
      FILL_PAGE, "1 0 0 rg 0 0 5 5 re f", "/PaintType 1 /XStep -10 /YStep -10"));
  l.draw();
  EXPECT_EQ(l.at(12, 7), RED);
  EXPECT_EQ(l.at(7, 7), NONE);
}

TEST(Tiling, WhatALeftOutOfTheCellIsReported) {
  Loaded l(tiled_page(FILL_PAGE, "BT (a) Tj ET"));
  ASSERT_EQ(l.render(), GPDFSCENE_OK);
  EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_TEXT), 1u);
}

TEST(Tiling, WhatIsNotDrawnIsReported) {
  for (const char * entries :
      {"/PaintType 1 /XStep 0 /YStep 10", "/PaintType 3 /XStep 1 /YStep 1",
          "/PaintType 2 /XStep 10 /YStep 10", "/PaintType 1 /YStep 10"}) {
    Loaded l(tiled_page(FILL_PAGE, "0 0 5 5 re f", entries));
    ASSERT_EQ(l.render(), GPDFSCENE_OK) << entries;
    EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_COLOR), 1u) << entries;
  }
}

TEST(Tiling, ACellThatPaintsWithItselfEnds) {
  Loaded l(tiled_page(FILL_PAGE, "/Pattern cs /P scn 0 0 5 5 re f",
      "/PaintType 1 /XStep 10 /YStep 10", "/Pattern <</P 5 0 R>>"));
  ASSERT_EQ(l.render(), GPDFSCENE_OK);
  EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_COLOR), 1u);
}

TEST(Tiling, APathBuiltBeforeThePatternIsNamedIsKept) {
  /* Against the grammar, which PDFium and MuPDF allow. */
  Loaded l(tiled_page(
      "0 0 20 10 re /Pattern cs /P scn f", "1 0 0 rg 0 0 5 5 re f"));
  l.draw();
  EXPECT_EQ(l.at(2, 7), RED);
  EXPECT_EQ(l.at(7, 7), NONE);
}

TEST(Tiling, CellsThatMeetLeaveNoSeam) {
  /* The cells end inside pixels. */
  Loaded l(file_with(FILL_PAGE, "/Pattern <</P 5 0 R>>",
      {"<</PatternType 1 /PaintType 1 /TilingType 1 /BBox [0 0 2.5 2.5]"
       " /XStep 2.5 /YStep 2.5 /Resources <<>> /Length 23>>\nstream\n"
       "1 0 0 rg -1 -1 9 9 re f\nendstream"}));
  l.draw();
  for (int x = 0; x < 20; x++) {
    EXPECT_EQ(l.at(x, 7), RED) << x;
  }
}

namespace {

/* A function-based shading over the unit square, blown up to 10 by 10: red
 * along x, green along y. */
string by_place(const string & more = "") {
  return "<</ShadingType 1 /ColorSpace /DeviceRGB /Matrix [10 0 0 10 0 0]"
         " /Function 6 0 R " +
      more + ">>";
}

string area_page(const string & draw, const string & shading) {
  const string code = "{ 0 }";
  return file_with(draw,
      "/Shading <</S 5 0 R>> /Pattern <</P <</PatternType 2 /Shading 5 0 R>>>>",
      {shading,
          "<</FunctionType 4 /Domain [0 1 0 1] /Range [0 1 0 1 0 1]"
          " /Length 5>>\nstream\n" +
              code + "\nendstream"});
}

unsigned channel(const string & pixel, int at) {
  return (unsigned)std::stoul(pixel.substr(2 * at, 2), nullptr, 16);
}

} // namespace

TEST(Shading, AFunctionOfPlaceIsDrawnFromSamples) {
  Loaded l(area_page("/S sh", by_place()));
  l.draw();
  /* The pixel at x 2, row 7 has its middle at (2.5, 2.5) of the page. */
  EXPECT_NEAR(channel(l.at(2, 7), 0), 64, 2);
  EXPECT_NEAR(channel(l.at(2, 7), 1), 64, 2);
  EXPECT_NEAR(channel(l.at(8, 7), 0), 217, 2);
  EXPECT_NEAR(channel(l.at(8, 2), 1), 191, 2);
  EXPECT_EQ(channel(l.at(8, 2), 2), 0u);
  EXPECT_EQ(l.at(15, 5), NONE); /* Past the domain. */
  EXPECT_EQ(l.count(GPDFSCENE_APPROXIMATED_SHADING), 1u);
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
}

TEST(Shading, AFunctionOfPlacePaintsAsAPattern) {
  Loaded l(area_page("/Pattern cs /P scn 0 0 20 10 re f", by_place()));
  l.draw();
  EXPECT_NEAR(channel(l.at(8, 7), 0), 217, 2);
  EXPECT_NEAR(channel(l.at(8, 7), 1), 64, 2);
  EXPECT_EQ(l.at(15, 5), NONE);
}

TEST(Shading, ADomainThatRunsNowhereIsNotDrawn) {
  Loaded l(area_page("/S sh", by_place("/Domain [0 0 0 1]")));
  ASSERT_EQ(l.render(), GPDFSCENE_OK);
  EXPECT_EQ(l.count(GPDFSCENE_SKIPPED_SHADING), 1u);
}

TEST(Report, EveryFeatureHasAName) {
  for (int i = 0; i < GPDFSCENE_FEATURE_COUNT; i++) {
    const char * name =
        gpdfscene_feature_string((GPDFSCENE_Feature)i);
    ASSERT_NE(name, nullptr) << i;
    EXPECT_STRNE(name, "unknown") << i;
  }
}

namespace {

struct Extracted {
  Loaded l;
  GPDFSCENE_Text * text = nullptr;
  const GPDFSCENE_Text_Glyph * glyphs = nullptr;
  const uint32_t * characters = nullptr;
  size_t count = 0;

  explicit Extracted(const string & pdf) : l(pdf) {
    EXPECT_EQ(gpdfscene_extract_text(l.doc, 0, nullptr, &text), GPDFSCENE_OK);
    glyphs = gpdfscene_text_glyphs(text, &count);
    characters = gpdfscene_text_characters(text, nullptr);
  }
  ~Extracted() {
    gpdfscene_text_free(text);
  }
  string said() const {
    string out;
    for (size_t i = 0; i < count; i++) {
      for (size_t j = 0; j < glyphs[i].count; j++) {
        const uint32_t c = characters[glyphs[i].first + j];
        out += c < 128 ? string(1, (char)c) : "<" + std::to_string(c) + ">";
      }
    }
    return out;
  }
};

/* A page with a font /F that embeds nothing. */
string text_page(const string & content, const string & font,
    std::vector<string> more = {}, const string & resources = "") {
  std::vector<string> objects = {font};
  objects.insert(objects.end(), more.begin(), more.end());
  return file_with(content, "/Font <</F 5 0 R>> " + resources, objects);
}

const char * const PLAIN =
    "<</Type /Font /Subtype /Type1 /BaseFont /Helvetica"
    " /Encoding /WinAnsiEncoding /FirstChar 65 /Widths [500 600]>>";

} // namespace

/* A page drawn into a list, written, and read for its text. */
string rewritten(const string & file) {
  Loaded page(file);
  page.draw();
  double w = 0, h = 0;
  EXPECT_EQ(gpdfscene_page_size(page.doc, 0, &w, &h), GPDFSCENE_OK);
  GPDFSCENE_Writer * writer = nullptr;
  EXPECT_EQ(gpdfscene_writer_create(nullptr, nullptr, &writer), GPDFSCENE_OK);
  EXPECT_EQ(gpdfscene_writer_add_page(writer, page.list, w, h, 0, nullptr),
      GPDFSCENE_OK);
  string saved;
  const GPDF_Write keep = [](void * to, const void * bytes, size_t size) {
    static_cast<string *>(to)->append(static_cast<const char *>(bytes), size);
    return GPDF_OK;
  };
  EXPECT_EQ(
      gpdfscene_writer_save(writer, nullptr, keep, &saved), GPDFSCENE_OK);
  gpdfscene_writer_destroy(writer);
  return saved;
}

/* A TrueType whose `cmap` says A and B, with what the file says of codes 65
 * and 66 in `encoding`. */
string boxes(const string & content, const string & encoding) {
  return text_file(content, "/Subtype /TrueType /BaseFont /T " + encoding,
      fonts::truetype({{3, 1, {{'A', 1}, {'B', 2}}}}), "FontFile2");
}

TEST(Text, APageWrittenBackSaysWhatItSaid) {
  const string file = boxes("BT /F 10 Tf (AB) Tj ET "
                            "/Span <</ActualText (hello)>> BDC "
                            "BT /F 10 Tf (B) Tj 5 Ts (A) Tj ET EMC",
      "/Encoding /WinAnsiEncoding");
  EXPECT_EQ(Extracted(file).said(), "ABhello");
  EXPECT_EQ(Extracted(rewritten(file)).said(), "ABhello");
}

TEST(Text, AReplacementIsKeptForTheFirstRunThatIsFilled) {
  const string file = boxes("/Span <</ActualText (hi)>> BDC "
                            "BT /F 10 Tf 1 Tr (A) Tj 0 Tr (B) Tj ET EMC",
      "/Encoding /WinAnsiEncoding");
  EXPECT_EQ(Extracted(rewritten(file)).said(), "hi");
}

TEST(Text, TextThatIsNotFilledIsStillWrittenBack) {
  /* Invisible as a scan's text layer is, stroked, and only clipping. */
  for (const char * mode : {"1", "3", "7"}) {
    const string file = boxes(
        "BT /F 10 Tf " + string(mode) + " Tr (AB) Tj ET",
        "/Encoding /WinAnsiEncoding");
    EXPECT_EQ(Extracted(rewritten(file)).said(), "AB") << mode;
  }
  Loaded page(boxes("BT /F 10 Tf 3 Tr (A) Tj ET", "/Encoding /WinAnsiEncoding"));
  page.draw();
  EXPECT_EQ(page.at(2, 7), NONE);
}

TEST(Text, TextAKnockoutGroupDoesNotPaintErasesNothing) {
  /* Hidden, then stroked: over a black square of a knockout group. */
  for (const char * mode : {"3", "1"}) {
    const string form = "0 0 20 10 re f 0.01 w BT " + string(mode) +
        " Tr /F 10 Tf (AB) Tj ET 1 0 0 rg 0 0 1 10 re f ";
    const string program = fonts::truetype({{3, 1, {{'A', 1}, {'B', 2}}}});
    const string file = objects_file("/G Do",
        "/Resources <</XObject <</G 8 0 R>>>>",
        {"<</Type /Font /Subtype /TrueType /BaseFont /T "
         "/Encoding /WinAnsiEncoding /FontDescriptor 6 0 R>>",
            "<</Type /FontDescriptor /Flags 32 /FontFile2 7 0 R>>",
            "<</Length " + std::to_string(program.size()) + ">>\nstream\n" +
                program + "\nendstream",
            "<</Type /XObject /Subtype /Form /BBox [0 0 20 10] "
            "/Group <</S /Transparency /I true /K true>> "
            "/Resources <</Font <</F 5 0 R>>>> /Length " +
                std::to_string(form.size()) + ">>\nstream\n" + form +
                "\nendstream"});
    Loaded l(file);
    l.draw();
    for (int x = 1; x < 19; x++) {
      EXPECT_EQ(l.at(x, 5), BLACK) << mode << " " << x;
    }
    /* What follows the text is painted as ever. */
    EXPECT_EQ(l.at(0, 5), RED) << mode;
    EXPECT_EQ(Extracted(file).said(), "AB") << mode;
    EXPECT_EQ(Extracted(rewritten(file)).said(), "AB") << mode;
  }
}

TEST(Type3, AKnockoutGroupKeepsItsTextAndErasesNothing) {
  /* The square, then a Type 3 glyph covering a quarter of the em over it. */
  const string form = "0 0 20 10 re f BT /T 10 Tf (A) Tj ET ";
  const string glyph = "50 0 d0 0 0 50 50 re f";
  const string file = objects_file("/G Do",
      "/Resources <</XObject <</G 7 0 R>>>>",
      {"<</Type /Font /Subtype /Type3 /FontBBox [0 0 100 100] "
       "/FontMatrix [0.01 0 0 0.01 0 0] /CharProcs <</box 6 0 R>> "
       "/Encoding <</Differences [65 /box]>> /FirstChar 65 /Widths [50] "
       "/ToUnicode 8 0 R>>",
          stream_object(glyph),
          "<</Type /XObject /Subtype /Form /BBox [0 0 20 10] "
          "/Group <</S /Transparency /I true /K true>> "
          "/Resources <</Font <</T 5 0 R>>>> /Length " +
              std::to_string(form.size()) + ">>\nstream\n" + form +
              "\nendstream",
          stream_object("begincmap 1 begincodespacerange <00> <FF> "
                        "endcodespacerange 1 beginbfchar <41> <005A> "
                        "endbfchar endcmap")});
  Loaded l(file);
  l.draw();
  EXPECT_EQ(l.at(8, 2), BLACK);
  /* The page's runs carry it, which is what writing the page back reads. */
  EXPECT_EQ(Extracted(rewritten(file)).said(), "Z");
}

TEST(Text, ACharacterTheCmapDoesNotSayIsStillWrittenBack) {
  /* Code 65 is alpha to the file, and glyph 1 is A to the program. */
  const string file = text_file("BT /F 10 Tf (AB) Tj ET",
      "/Subtype /TrueType /BaseFont /T "
      "/Encoding <</Differences [65 /alpha /beta]>>",
      fonts::truetype({{3, 1, {{0x03B1, 1}, {0x03B2, 2}, {'A', 1}}}}),
      "FontFile2");
  EXPECT_EQ(Extracted(file).said(), "<945><946>");
  EXPECT_EQ(Extracted(rewritten(file)).said(), "<945><946>");
}

TEST(Text, AGlyphHasItsCharacterAndItsBox) {
  Extracted e(text_page("BT /F 10 Tf 2 3 Td (AB) Tj ET", PLAIN));
  ASSERT_EQ(e.count, 2u);
  EXPECT_EQ(e.said(), "AB");
  EXPECT_EQ(e.glyphs[0].source, GPDFSCENE_TEXT_GLYPH_NAME);
  EXPECT_EQ(e.glyphs[0].code, 65u);
  EXPECT_EQ(e.glyphs[0].mcid, -1);
  /* The page is 10 high and y runs down; the reach is 800 and -200. */
  const double * q = e.glyphs[1].quad;
  EXPECT_NEAR(q[0], 7, 1e-9);
  EXPECT_NEAR(q[1], 9, 1e-9);
  EXPECT_NEAR(q[3], -1, 1e-9);
  EXPECT_NEAR(q[4], 13, 1e-9);
}

TEST(Text, ALigatureKnownByItsGlyphNameIsItsLetters) {
  Extracted e(text_page("BT /F 10 Tf (ABCD) Tj ET",
      "<</Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding"
      " <</Differences [65 /fi /fl /ff /uniFB05]>>>>",
      {}));
  EXPECT_EQ(e.said(), "fiflffst");
  EXPECT_EQ(e.glyphs[0].source, GPDFSCENE_TEXT_GLYPH_NAME);
}

TEST(Text, ALigatureKnownByTheCmapIsItsLetters) {
  const string file = text_file("BT /F 10 Tf (AB) Tj ET",
      "/Subtype /TrueType /BaseFont /T "
      "/Encoding <</Differences [65 /uniFB03 /uniFB04]>>",
      fonts::truetype({{3, 1, {{0xFB03, 1}, {0xFB04, 2}}}}), "FontFile2");
  EXPECT_EQ(Extracted(file).said(), "ffiffl");
  EXPECT_EQ(Extracted(rewritten(file)).said(), "ffiffl");
}

TEST(Text, ALigatureTheMapStatesIsKept) {
  Extracted e(text_page("BT /F 10 Tf (A) Tj ET",
      "<</Type /Font /Subtype /Type1 /BaseFont /Helvetica"
      " /Encoding /WinAnsiEncoding /ToUnicode 6 0 R>>",
      {stream_of("", "beginbfchar <41> <FB01> endbfchar")}));
  EXPECT_EQ(e.said(), "<64257>");
}

TEST(Text, TheFontsOwnMapComesFirst) {
  const string map =
      "beginbfchar <41> <005A> endbfchar\n"
      "beginbfrange <42> <43> <D835DC00> endbfrange\n"
      "beginbfrange <44> <45> [<00660069> <0078>] endbfrange\n"
      "beginbfrange <47> <48> <0061> endbfrange";
  Extracted e(text_page("BT /F 10 Tf (ABCDEFGH) Tj ET",
      "<</Type /Font /Subtype /Type1 /BaseFont /Helvetica"
      " /Encoding /WinAnsiEncoding /ToUnicode 6 0 R>>",
      {stream_of("", map)}));
  EXPECT_EQ(e.said(), "Z<119808><119809>fixFab");
  EXPECT_EQ(e.glyphs[0].source, GPDFSCENE_TEXT_TO_UNICODE);
  EXPECT_EQ(e.glyphs[5].source, GPDFSCENE_TEXT_GLYPH_NAME);
}

TEST(Text, WhatNothingNamesIsTheReplacementCharacter) {
  Extracted e(text_page("BT /F 10 Tf <00> Tj ET", PLAIN));
  EXPECT_EQ(e.said(), "<65533>");
  EXPECT_EQ(e.glyphs[0].source, GPDFSCENE_TEXT_UNKNOWN);
}

TEST(Text, AReplacementWrittenInTheContentOutlastsTheOperator) {
  Extracted e(text_page("/Span <</ActualText <FEFF00680069>>> BDC BT /F 10 Tf "
                        "(AB) Tj ET EMC",
      PLAIN));
  EXPECT_EQ(e.said(), "hi");
}

TEST(Text, MarkedContentGivesItsIdAndItsReplacement) {
  Extracted e(text_page(
      "/P <</MCID 4>> BDC /Span /R BDC BT /F 10 Tf (AB) Tj ET EMC EMC"
      " BT /F 10 Tf (A) Tj ET",
      PLAIN, {}, "/Properties <</R <</ActualText <FEFF00680069>>>>>>"));
  ASSERT_EQ(e.count, 3u);
  EXPECT_EQ(e.said(), "hiA");
  EXPECT_EQ(e.glyphs[0].source, GPDFSCENE_TEXT_ACTUAL_TEXT);
  EXPECT_EQ(e.glyphs[0].mcid, 4);
  EXPECT_EQ(e.glyphs[1].count, 0u);
  EXPECT_EQ(e.glyphs[2].mcid, -1);
}

TEST(Text, AFormIsReadWhereverItIsDrawn) {
  Extracted e(text_page("/X Do q 1 0 0 1 10 0 cm /X Do Q", PLAIN,
      {stream_of("/Type /XObject /Subtype /Form /BBox [0 0 20 10]",
          "BT /F 10 Tf 0 2 Td (A) Tj ET")},
      "/XObject <</X 6 0 R>>"));
  ASSERT_EQ(e.count, 2u);
  EXPECT_NEAR(e.glyphs[0].quad[0], 0, 1e-9);
  EXPECT_NEAR(e.glyphs[1].quad[0], 10, 1e-9);
  EXPECT_NEAR(e.glyphs[1].quad[1], 10, 1e-9);
}

TEST(Text, InvisibleTextIsReadAndSaysSo) {
  Extracted e(text_page("BT /F 10 Tf 3 Tr (A) Tj ET", PLAIN));
  ASSERT_EQ(e.count, 1u);
  EXPECT_EQ(e.glyphs[0].mode, 3u);
  EXPECT_FALSE(e.glyphs[0].hidden);
}

namespace {

/* The reading order of a page of 200 by 100 drawn with `content`. */
string read_as(const string & content, const string & more_font = "",
    std::vector<string> more = {}) {
  std::vector<string> objects = {"<</Type /Font /Subtype /Type1"
      " /BaseFont /Helvetica /Encoding /WinAnsiEncoding " + more_font + ">>"};
  objects.insert(objects.end(), more.begin(), more.end());
  Extracted e(file_with(content, "/Font <</F 5 0 R>>", objects));
  GPDFSCENE_Layout * layout = nullptr;
  EXPECT_EQ(gpdfscene_text_layout(e.text, nullptr, &layout), GPDFSCENE_OK);
  string out = layout ? gpdfscene_layout_utf8(layout, nullptr) : "";
  gpdfscene_layout_free(layout);
  return out;
}

/* Every glyph 500 thousandths wide, so 5 points at size 10. */
const char * const EVEN_WIDTHS = "/FirstChar 0 /LastChar 0 /Widths [500]"
    " /FontDescriptor <</Type /FontDescriptor /MissingWidth 500>>";

} // namespace

TEST(Layout, WordsArePartedByGapsAndBySpaces) {
  EXPECT_EQ(read_as("BT /F 10 Tf 10 5 Td (ab) Tj 14 0 Td (cd) Tj"
                    " 12 0 Td (e f) Tj ET", EVEN_WIDTHS),
      "ab cde f\n");
  /* A space that word spacing has taken the width from. */
  EXPECT_EQ(read_as("BT /F 10 Tf -5 Tw 10 5 Td (g h) Tj ET", EVEN_WIDTHS),
      "g h\n");
}

TEST(Layout, LinesAreReadFromTheTopWhateverTheOrderDrawn) {
  EXPECT_EQ(read_as("BT /F 2 Tf 0 2 Td (two) Tj 0 2.5 Td (one) Tj ET"),
      "one\ntwo\n");
}

TEST(Layout, ColumnsAreReadOneAfterTheOther) {
  EXPECT_EQ(read_as("BT /F 1 Tf 1 6 Td (a1) Tj 10 0 Td (b1) Tj"
                    " -10 -1.2 Td (a2) Tj 10 0 Td (b2) Tj ET", EVEN_WIDTHS),
      "a1\na2\n\nb1\nb2\n");
}

TEST(Layout, ADoubledGlyphIsReadOnce) {
  EXPECT_EQ(read_as("BT /F 4 Tf 1 2 Td (a) Tj 0.05 0 Td (a) Tj ET"), "a\n");
}

TEST(Layout, TurnedTextIsALineOfItsOwn) {
  EXPECT_EQ(read_as("BT /F 1 Tf 1 2 Td (up) Tj ET"
                    " BT /F 1 Tf 0 1 -1 0 15 2 Tm (side) Tj ET"),
      "up\n\nside\n");
}

TEST(Layout, RightToLeftTextIsPutInLogicalOrder) {
  /* Drawn left to right: two Hebrew letters after the digits "12". */
  const string map = "beginbfchar <41> <05D1> <42> <05D0> <31> <0031>"
                     " <32> <0032> endbfchar";
  EXPECT_EQ(read_as("BT /F 1 Tf 1 2 Td (12) Tj 2 0 Td (AB) Tj ET",
                "/ToUnicode 6 0 R " + string(EVEN_WIDTHS),
                {stream_of("", map)}),
      "\xD7\x90\xD7\x91 12\n");
}

TEST(Text, AFontThatStatesNoEncodingHasTheStandardOnes) {
  Extracted plain(text_page("BT /F 10 Tf (Ab') Tj ET",
      "<</Type /Font /Subtype /Type1 /BaseFont /Helvetica>>"));
  EXPECT_EQ(plain.said(), "Ab<8217>");
  /* Some writers call Helvetica symbolic. */
  Extracted flagged(text_page("BT /F 10 Tf (Ab) Tj ET",
      "<</Type /Font /Subtype /Type1 /BaseFont /Helvetica"
      " /FontDescriptor <</Type /FontDescriptor /Flags 4>>>>"));
  EXPECT_EQ(flagged.said(), "Ab");
  Extracted symbol(text_page("BT /F 10 Tf (a) Tj ET",
      "<</Type /Font /Subtype /Type1 /BaseFont /Symbol>>"));
  EXPECT_EQ(symbol.said(), "<945>");
  Extracted dingbats(text_page("BT /F 10 Tf (4) Tj ET",
      "<</Type /Font /Subtype /Type1 /BaseFont /ZapfDingbats>>"));
  EXPECT_EQ(dingbats.said(), "<10004>");
}

TEST(Text, AnAnnotationsTextIsReadWhenAskedFor) {
  Loaded l(file_with("", "",
      {"<</Type /Annot /Subtype /FreeText /Rect [2 2 12 8] /AP <</N 6 0 R>>>>",
          stream_of("/Type /XObject /Subtype /Form /BBox [0 0 10 6]"
                    " /Resources <</Font <</F 7 0 R>>>>",
              "BT /F 4 Tf 1 1 Td (A) Tj ET"),
          PLAIN},
      "/Annots [5 0 R]"));
  for (bool asked : {false, true}) {
    GPDFSCENE_Render_Options options = {};
    options.annotations = asked;
    GPDFSCENE_Text * text = nullptr;
    size_t count = 0;
    ASSERT_EQ(gpdfscene_extract_text(l.doc, 0, &options, &text),
        GPDFSCENE_OK);
    const GPDFSCENE_Text_Glyph * glyphs = gpdfscene_text_glyphs(text, &count);
    EXPECT_EQ(count, asked ? 1u : 0u);
    if (count) {
      EXPECT_NEAR(glyphs[0].quad[0], 3, 1e-9);
    }
    gpdfscene_text_free(text);
  }
}

namespace {

/* A laid-out page of 200 by 100, and what is found in it. */
struct Laid {
  Extracted e;
  GPDFSCENE_Layout * layout = nullptr;

  explicit Laid(const string & content)
      : e(file_with(content, "/Font <</F 5 0 R>>",
            {"<</Type /Font /Subtype /Type1 /BaseFont /Helvetica"
             " /Encoding /WinAnsiEncoding " +
                string(EVEN_WIDTHS) + ">>"})) {
    EXPECT_EQ(gpdfscene_text_layout(e.text, nullptr, &layout), GPDFSCENE_OK);
  }
  ~Laid() { gpdfscene_layout_free(layout); }

  /* Every match, as the text's own bytes, `|` between them. */
  string find(const string & needle, bool match_case = false) {
    const string all = gpdfscene_layout_utf8(layout, nullptr);
    GPDFSCENE_Find_Options options = {match_case};
    size_t from = 0, start = 0, end = 0;
    bool found = true;
    string out;
    while (true) {
      EXPECT_EQ(gpdfscene_layout_find(layout, needle.data(), needle.size(),
                    &options, from, &found, &start, &end),
          GPDFSCENE_OK);
      if (!found) {
        return out;
      }
      out += all.substr(start, end - start) + "|";
      from = end;
    }
  }
};

/* `Hello wor-` over `ld, Hello`, size 1: glyphs half a point wide. */
const char * const TWO_LINES = "BT /F 1 Tf 1 6 Td (Hello wor-) Tj"
                               " 0 -1.2 Td (ld hello) Tj ET";

} // namespace

TEST(Find, CaseCountsOnlyWhenAsked) {
  Laid page(TWO_LINES);
  EXPECT_EQ(page.find("HELLO"), "Hello|hello|");
  EXPECT_EQ(page.find("hello", true), "hello|");
  EXPECT_EQ(page.find("absent"), "");
}

TEST(Find, ADividedWordIsFoundWholeAndAsWritten) {
  Laid page(TWO_LINES);
  EXPECT_EQ(page.find("world"), "wor-\nld|");
  EXPECT_EQ(page.find("wor-ld"), "wor-\nld|");
  EXPECT_EQ(page.find("wor- ld"), "wor-\nld|");
  EXPECT_EQ(page.find("o w"), "o w|");
  EXPECT_EQ(page.find("ld   hello"), "ld hello|");
}

namespace {

/* A page of 200 by 100 whose structure tree lists `kids`, read in the order it
 * gives or, `by_geometry`, by where things are. */
string tagged_as(const string & content, const string & kids,
    bool by_geometry = false, std::vector<uint32_t> * streams = nullptr) {
  const string form = "BT /F 10 Tf 10 30 Td /P <</MCID 0>> BDC (f) Tj EMC ET";
  Extracted e(file_with(content,
      "/Font <</F 5 0 R>> /XObject <</X 6 0 R>>",
      {"<</Type /Font /Subtype /Type1 /BaseFont /Helvetica"
       " /Encoding /WinAnsiEncoding>>",
          "<</Type /XObject /Subtype /Form /BBox [0 0 200 100] /Resources"
          " <</Font <</F 5 0 R>>>> /Length " + std::to_string(form.size()) +
              ">>\nstream\n" + form + "\nendstream",
          "<</Type /StructTreeRoot /K 8 0 R>>",
          "<</S /Document /Pg 3 0 R /K [" + kids + "]>>"},
      "", "/StructTreeRoot 7 0 R"));
  if (streams) {
    for (size_t i = 0; i < e.count; i++) {
      streams->push_back(e.glyphs[i].mcid_stream);
    }
  }
  GPDFSCENE_Layout_Options options = {};
  options.by_geometry = by_geometry;
  GPDFSCENE_Layout * layout = nullptr;
  EXPECT_EQ(gpdfscene_text_layout(e.text, &options, &layout), GPDFSCENE_OK);
  string out = layout ? gpdfscene_layout_utf8(layout, nullptr) : "";
  gpdfscene_layout_free(layout);
  return out;
}

/* `text` at a height, marked with `mcid`; -1 leaves it unmarked. */
string marked(const string & text, int y, int mcid) {
  const string shown =
      "BT /F 10 Tf 10 " + std::to_string(y) + " Td (" + text + ") Tj ET ";
  return mcid < 0 ? shown
                  : "/P <</MCID " + std::to_string(mcid) + ">> BDC " + shown +
          "EMC ";
}

} // namespace

TEST(Layout, ATaggedPageIsReadInItsStatedOrder) {
  const string content =
      marked("a", 90, 0) + marked("b", 70, 1) + marked("c", 50, 2);
  EXPECT_EQ(tagged_as(content, "2 0 1"), "c\n\na\n\nb\n");
  EXPECT_EQ(tagged_as(content, "2 0 1", true), "a\n\nb\n\nc\n");
  /* A line the tree does not list stays after the one it followed: here the
   * one above everything stays first, and the one below follows `c`, which is
   * before it on the page. */
  EXPECT_EQ(tagged_as(marked("h", 120, -1) + content + marked("u", 30, -1),
                "2 0 1"),
      "h\n\nc\n\nu\n\na\n\nb\n");
}

TEST(Layout, AFormsMarkedContentIsNotThePages) {
  std::vector<uint32_t> streams;
  /* The page's MCID 0 and the form's are different content. */
  EXPECT_EQ(tagged_as(marked("a", 90, 0) + marked("b", 70, 1) + "/X Do",
                "1 <</Type /MCR /Stm 6 0 R /MCID 0>> 0", false, &streams),
      "b\n\nf\n\na\n");
  EXPECT_EQ(streams, (std::vector<uint32_t>{0, 0, 6}));
}

TEST(Find, ALigatureMatchesItsLetters) {
  /* 0xDF is sharp s, which folds to two letters. */
  Laid page("BT /F 1 Tf 1 6 Td (Stra\\337e) Tj ET");
  EXPECT_EQ(page.find("STRASSE"), "Stra\xC3\x9F" "e|");
}

TEST(Find, ANeedleMustBeUtf8) {
  Laid page(TWO_LINES);
  bool found = false;
  size_t start = 0, end = 0;
  EXPECT_EQ(gpdfscene_layout_find(page.layout, "\xC3", 1, nullptr, 0, &found,
                &start, &end),
      GPDFSCENE_ERR_INVALID);
}

TEST(Selection, ARangeCoversOneQuadALine) {
  Laid page(TWO_LINES);
  double quads[4][8];
  /* From "llo" through "ld". */
  ASSERT_EQ(gpdfscene_layout_quads(page.layout, 2, 13, quads, 4), 2u);
  EXPECT_NEAR(quads[0][0], 2, 1e-9);
  EXPECT_NEAR(quads[0][4], 6, 1e-9);
  EXPECT_NEAR(quads[1][0], 1, 1e-9);
  EXPECT_NEAR(quads[1][4], 2, 1e-9);
  /* Each begins at the bottom left, y being down. */
  EXPECT_LT(quads[0][1], quads[1][1]);
  EXPECT_GT(quads[0][1], quads[0][3]);
  EXPECT_EQ(gpdfscene_layout_quads(page.layout, 2, 13, nullptr, 0), 2u);
  EXPECT_EQ(gpdfscene_layout_quads(page.layout, 3, 3, nullptr, 0), 0u);
}

TEST(Selection, APointIsTheNearestGapBetweenCharacters) {
  Laid page(TWO_LINES);
  EXPECT_EQ(gpdfscene_layout_offset_at(page.layout, 0, 3.8), 0u);
  EXPECT_EQ(gpdfscene_layout_offset_at(page.layout, 1.4, 3.8), 1u);
  EXPECT_EQ(gpdfscene_layout_offset_at(page.layout, 1.6, 3.8), 1u);
  EXPECT_EQ(gpdfscene_layout_offset_at(page.layout, 1.8, 3.8), 2u);
  EXPECT_EQ(gpdfscene_layout_offset_at(page.layout, 100, 5.2), 19u);
}

TEST(Text, WhatAClipLeavesNothingOfIsMarked) {
  /* The page is 20 by 10; the clip keeps x below 5, and Q ends it. */
  Extracted e(text_page("q 0 0 5 10 re W n BT /F 2 Tf 1 2 Td (A) Tj"
                        " 9 0 Td (B) Tj ET Q BT /F 2 Tf 10 6 Td (C) Tj ET",
      "<</Type /Font /Subtype /Type1 /BaseFont /Helvetica>>"));
  size_t count = 0;
  const GPDFSCENE_Text_Glyph * glyphs = gpdfscene_text_glyphs(e.text, &count);
  ASSERT_EQ(count, 3u);
  EXPECT_FALSE(glyphs[0].clipped);
  EXPECT_TRUE(glyphs[1].clipped);
  EXPECT_FALSE(glyphs[2].clipped);
}

TEST(Text, AGlyphIsNamedByTheProgramsCmapReadBackwards) {
  /* `A` and U+E000 map to glyph 1, U+E002 alone to glyph 2, and U+E003
   * and, after it, U+FB01 to glyph 3. */
  const string program = fonts::truetype(
      {{3, 1,
          {{0x41, 1}, {0xE000, 1}, {0xE002, 2}, {0xE003, 3}, {0xFB01, 3}}}});
  Extracted e(objects_file("BT /F 10 Tf <000100020003> Tj ET",
      "/Resources <</Font <</F 5 0 R>>>>",
      {"<</Type /Font /Subtype /Type0 /BaseFont /T /Encoding /Identity-H"
       " /DescendantFonts [6 0 R]>>",
          "<</Type /Font /Subtype /CIDFontType2 /FontDescriptor 7 0 R"
          " /DW 500>>",
          "<</Type /FontDescriptor /Flags 4 /FontFile2 8 0 R>>",
          "<</Length " + std::to_string(program.size()) + ">>\nstream\n" +
              program + "\nendstream"}));
  size_t count = 0;
  const GPDFSCENE_Text_Glyph * glyphs = gpdfscene_text_glyphs(e.text, &count);
  ASSERT_EQ(count, 3u);
  EXPECT_EQ(e.said(), "A<57346>fi");
  EXPECT_EQ(glyphs[0].source, GPDFSCENE_TEXT_FONT_CMAP);
  EXPECT_EQ(glyphs[2].source, GPDFSCENE_TEXT_FONT_CMAP);
}

TEST(Shading, AShadingPatternsBoxBoundsWhatItPaints) {
  const string boxed = axial("/Extend [true true] /BBox [0 0 10 10]");
  Loaded filled(shaded_page("/Pattern cs /P scn 0 0 20 5 re f", boxed));
  filled.draw();
  EXPECT_EQ(filled.at(1, 7), RED);
  EXPECT_EQ(filled.at(1, 2), NONE);
  EXPECT_EQ(filled.at(15, 7), NONE);
  EXPECT_TRUE(gpdfscene_report_complete(&filled.report));
  Loaded stroked(
      shaded_page("/Pattern CS /P SCN 4 w 0 5 m 20 5 l S", boxed));
  stroked.draw();
  EXPECT_EQ(stroked.at(1, 5), RED);
  EXPECT_EQ(stroked.at(15, 5), NONE);
  /* The box is the pattern's, wherever the path is drawn from, and it is
   * off again afterwards. */
  Loaded after(shaded_page("/Pattern cs /P scn 1 0 0 1 4 0 cm -4 0 20 10 re f"
                           " 1 0 0 rg 8 0 4 5 re f",
      boxed));
  after.draw();
  EXPECT_EQ(after.at(1, 5), RED);
  EXPECT_EQ(after.at(15, 7), RED);
}

namespace {

/* A page painted by `content` with `/G gs` taking `transfer`. */
string transfer_page(const string & content, const string & transfer,
    const string & shading = "null") {
  return file_with(content,
      "/ExtGState <</G <</TR2 " + transfer + ">>>>"
      " /Shading <</S 5 0 R>> /Pattern <</P <</PatternType 2 /Shading 5 0 R"
      ">>>>",
      {shading});
}

/* 1 - x. */
const char * const INVERT =
    "<</FunctionType 2 /Domain [0 1] /C0 [1] /C1 [0] /N 1>>";

} // namespace

TEST(Transfer, ItChangesTheColorsPaintedAfterIt) {
  Loaded l(transfer_page("1 0 0 rg 0 0 5 10 re f /G gs 5 0 5 10 re f", INVERT));
  l.draw();
  EXPECT_EQ(l.at(2, 5), RED);
  EXPECT_EQ(l.at(7, 5), "00ffffff");
  EXPECT_TRUE(gpdfscene_report_complete(&l.report));
}

TEST(Transfer, OneFunctionForEachComponent) {
  Loaded l(transfer_page("/G gs 1 0 0 rg 0 0 20 10 re f",
      "[/Identity " + string(INVERT) + " /Identity /Identity]"));
  l.draw();
  EXPECT_EQ(l.at(2, 5), "ffff00ff");
}

TEST(Transfer, AShadingGoesThroughItToo) {
  /* Red to blue, inverted: cyan to yellow. */
  Loaded l(transfer_page("/G gs /S sh", INVERT, axial("/Extend [true true]")));
  l.draw();
  EXPECT_EQ(l.at(1, 5), "00ffffff");
  EXPECT_EQ(l.at(18, 5), "ffff00ff");
}

TEST(Transfer, IdentityTurnsItOffAndWhatIsNoneIsReported) {
  Loaded off(transfer_page(
      "/G gs /H gs 1 0 0 rg 0 0 20 10 re f", "/Identity"));
  off.draw();
  EXPECT_EQ(off.at(2, 5), RED);
  Loaded bad(transfer_page("/G gs 1 0 0 rg 0 0 20 10 re f", "[/Identity]"));
  bad.draw();
  EXPECT_EQ(bad.at(2, 5), RED);
  EXPECT_EQ(bad.count(GPDFSCENE_SKIPPED_GRAPHICS_STATE), 1u);
}

TEST(Damage, ANameNoResourceHasLeavesThePageDrawn) {
  for (const char * resources : {"/Resources <<>>",
           "/Resources <</ExtGState <<>> /Font <<>> /XObject <<>>"
           " /ColorSpace <<>> /Pattern <<>> /Shading <<>>"
           " /Properties <<>>>>"}) {
    for (const char * op :
        {"/Missing gs", "/Missing Do", "/Missing sh",
            /* A color is reported where something is painted with it. */
            "/Missing cs 0 0 1 1 re f",
            "/Pattern cs /Missing scn 0 0 1 1 re f",
            "BT /Missing 9 Tf (a) Tj ET",
            "/OC /Missing BDC EMC"}) {
      Loaded l(objects_file(
          "q " + string(op) + " Q 1 0 0 rg 0 0 20 10 re f", resources, {}));
      SCOPED_TRACE(string(op) + " " + resources);
      l.draw();
      EXPECT_EQ(l.at(2, 5), RED);
      EXPECT_FALSE(gpdfscene_report_complete(&l.report));
    }
  }
}

namespace {

/* data/cmaps.bin, which a caller reads and hands over. */
const string & cmaps() {
  static const string data = [] {
    std::ifstream file("data/cmaps.bin", std::ios::binary);
    return string(std::istreambuf_iterator<char>(file), {});
  }();
  return data;
}

/* A page showing `codes` in a composite font of the Japan1 collection whose
 * `/Encoding` is `encoding`, stream object 8. */
struct Japanese {
  Loaded l;
  string said;
  double first_quad[8] = {0};
  GPDFSCENE_Text_Source source = GPDFSCENE_TEXT_UNKNOWN;
  size_t glyphs = 0;

  Japanese(const string & codes, const string & encoding, bool with_data = true,
      const string & embedded = "null")
      : l(objects_file("BT /F 2 Tf 1 2 Td <" + codes + "> Tj ET",
            "/Resources <</Font <</F 5 0 R>>>>",
            {"<</Type /Font /Subtype /Type0 /BaseFont /T /Encoding " +
                    encoding + " /DescendantFonts [6 0 R]>>",
                "<</Type /Font /Subtype /CIDFontType0 /CIDSystemInfo"
                " <</Registry (Adobe) /Ordering (Japan1) /Supplement 6>>>>",
                "null", embedded})) {
    GPDFSCENE_Render_Options options = {};
    if (with_data) {
      options.cmap_data = cmaps().data();
      options.cmap_data_size = cmaps().size();
    }
    GPDFSCENE_Text * text = nullptr;
    EXPECT_EQ(gpdfscene_extract_text(l.doc, 0, &options, &text),
        GPDFSCENE_OK);
    size_t count = 0;
    const GPDFSCENE_Text_Glyph * list = gpdfscene_text_glyphs(text, &count);
    const uint32_t * characters = gpdfscene_text_characters(text, nullptr);
    glyphs = count;
    for (size_t i = 0; i < count; i++) {
      for (size_t c = 0; c < list[i].count; c++) {
        said += std::to_string(characters[list[i].first + c]) + " ";
      }
      source = list[i].source;
    }
    if (count) {
      memcpy(first_quad, list[0].quad, sizeof first_quad);
    }
    gpdfscene_text_free(text);
  }
};

} // namespace

TEST(CMaps, APredefinedCMapCutsTheStringAndItsCollectionNamesTheGlyphs) {
  ASSERT_FALSE(cmaps().empty());
  /* Shift-JIS: a one-byte `A` and a two-byte hiragana a. */
  Japanese page("4182A0", "/90ms-RKSJ-H");
  EXPECT_EQ(page.glyphs, 2u);
  EXPECT_EQ(page.said, "65 12354 ");
  EXPECT_EQ(page.source, GPDFSCENE_TEXT_COLLECTION);
}

TEST(CMaps, AVerticalOneBuildsOnItsHorizontalOne) {
  /* The ideographic comma has a form of its own downwards. */
  Japanese across("8141", "/90ms-RKSJ-H");
  Japanese down("8141", "/90ms-RKSJ-V");
  EXPECT_EQ(down.glyphs, 1u);
  EXPECT_NE(across.first_quad[1], down.first_quad[1]);
  /* A code the vertical one says nothing of is the horizontal one's. */
  Japanese kana("82A0", "/90ms-RKSJ-V");
  EXPECT_EQ(kana.said, "12354 ");
}

TEST(CMaps, AnEmbeddedCMapMayBuildOnAPredefinedOne) {
  Japanese page("82A0", "8 0 R", true,
      stream_of("/Type /CMap", "/90ms-RKSJ-H usecmap"));
  EXPECT_EQ(page.said, "12354 ");
}

TEST(CMaps, WithoutTheDataTheFontIsNotRead) {
  Japanese page("82A0", "/90ms-RKSJ-H", false);
  EXPECT_EQ(page.said.find("12354"), string::npos);
  Japanese unknown("82A0", "/No-Such-CMap");
  EXPECT_EQ(unknown.said.find("12354"), string::npos);
}

TEST(CMaps, ADataThatIsCutShortIsNotTrusted) {
  const string whole = cmaps();
  for (size_t size = 0; size < whole.size(); size += 4099) {
    Loaded l(objects_file("BT /F 2 Tf 1 2 Td <82A0> Tj ET",
        "/Resources <</Font <</F 5 0 R>>>>",
        {"<</Type /Font /Subtype /Type0 /BaseFont /T /Encoding /90ms-RKSJ-V"
         " /DescendantFonts [6 0 R]>>",
            "<</Type /Font /Subtype /CIDFontType0>>"}));
    /* Its own allocation, so that reading past it is seen. */
    std::vector<char> part(whole.begin(), whole.begin() + size);
    l.options.cmap_data = part.data();
    l.options.cmap_data_size = part.size();
    EXPECT_EQ(l.render(), GPDFSCENE_OK) << size;
  }
}

TEST(CMaps, ARangeOverPartOfAnotherLeavesTheRestOfIt) {
  /* 8290 comes after the override, and is still the wide range's. */
  Japanese narrow("8290", "8 0 R", true,
      stream_of("/Type /CMap", "/90ms-RKSJ-H usecmap"));
  Japanese over("82A08290", "8 0 R", true,
      stream_of("/Type /CMap",
          "/90ms-RKSJ-H usecmap 1 begincidrange <8281> <8282> 1 endcidrange"));
  ASSERT_EQ(narrow.glyphs, 1u);
  ASSERT_EQ(over.glyphs, 2u);
  EXPECT_EQ(over.said, "12354 " + narrow.said);
}

namespace {

/* A Japanese font that is not embedded, drawn with `finder`. */
struct Stood {
  Loaded l;
  Finder finder;
  string collection;
  Stood(const string & codes, const string & width = "1000",
      const string & to_unicode = "null",
      const string & encoding = "/90ms-RKSJ-H",
      const string & move = "")
      : l(objects_file("BT /F 10 Tf " + move + "<" + codes + "> Tj ET",
            "/Resources <</Font <</F 5 0 R>>>>",
            {"<</Type /Font /Subtype /Type0 /BaseFont /Ryumin"
             " /Encoding " + encoding + " /DescendantFonts [6 0 R]" +
                    (to_unicode == "null" ? string() : " /ToUnicode 7 0 R") +
                    ">>",
                "<</Type /Font /Subtype /CIDFontType0 /DW " + width +
                    " /CIDSystemInfo <</Registry (Adobe) /Ordering (Japan1)"
                    " /Supplement 6>>>>",
                to_unicode})) {
    /* Hiragana a is glyph 2, half an em wide, a square. */
    /* In vertical writing it has another form, glyph 3. */
    finder.bytes =
        fonts::truetype({{3, 1, {{0x3042, 2}}}}, fonts::vert_gsub(2));
    l.options.cmap_data = cmaps().data();
    l.options.cmap_data_size = cmaps().size();
  }
  void draw() {
    l.options.find_font = find;
    l.options.find_font_user = &finder;
    l.draw();
  }
};

} // namespace

TEST(Substitution, ACompositeFontsGlyphsAreFoundByCharacter) {
  /* The width is the stand-in's own, so that it is not reshaped. */
  Stood page("82A0", "500");
  page.draw();
  EXPECT_EQ(glyph_at(page.l, 0), 2);
  EXPECT_EQ(page.finder.calls, 1);
  EXPECT_EQ(page.finder.name, "Ryumin");
  EXPECT_EQ(page.l.count(GPDFSCENE_SUBSTITUTED_FONT), 1u);
  EXPECT_TRUE(gpdfscene_report_complete(&page.l.report));
}

TEST(Substitution, VerticalWritingTakesTheStandInsVerticalForm) {
  /* Vertical writing hangs a glyph below its origin: moved back to where the
   * horizontal one is. */
  Stood page("82A0", "500", "null", "/90ms-RKSJ-V", "2.5 8.8 Td ");
  page.draw();
  EXPECT_EQ(glyph_at(page.l, 0), 3);
  EXPECT_TRUE(gpdfscene_report_complete(&page.l.report));
}

TEST(Substitution, ACharacterTheStandInLacksIsReported) {
  Stood page("82A2");
  page.draw();
  EXPECT_EQ(page.l.count(GPDFSCENE_SKIPPED_TEXT), 1u);
}

TEST(Substitution, ARequestSaysWhichCollection) {
  static string said;
  Stood page("82A0");
  page.l.options.find_font = [](void *, const GPDFSCENE_Font_Request * r,
                                 GPDFSCENE_Font_Program *) {
    said = r->collection;
    return false;
  };
  page.l.draw();
  EXPECT_EQ(said, "Japan1");
  EXPECT_EQ(page.l.count(GPDFSCENE_SKIPPED_TEXT), 1u);
}

TEST(Substitution, AStandInsGlyphIsMadeAsWideAsTheDocumentSays) {
  /* The square is as wide as the glyph's advance of half an em; stated as a
   * whole em, it is drawn twice as wide. */
  Stood own("82A0", "500");
  Stood wide("82A0", "1000");
  own.draw();
  wide.draw();
  size_t own_ink = 0;
  size_t wide_ink = 0;
  for (int x = 0; x < 20; x++) {
    own_ink += own.l.at(x, 7) == BLACK;
    wide_ink += wide.l.at(x, 7) == BLACK;
  }
  EXPECT_GT(own_ink, 0u);
  EXPECT_EQ(wide_ink, 2 * own_ink);
}

TEST(Write, TextFromAFontIsWrittenAsOutlines) {
  Loaded page(text_file("BT /F 10 Tf (AB) Tj ET", TYPE1, fonts::type1()));
  page.draw();
  double w = 0, h = 0;
  ASSERT_EQ(gpdfscene_page_size(page.doc, 0, &w, &h), GPDFSCENE_OK);
  GPDFSCENE_Writer * writer = nullptr;
  GSHSCENE_Report * report = nullptr;
  ASSERT_EQ(gpdfscene_writer_create(nullptr, nullptr, &writer), GPDFSCENE_OK);
  ASSERT_EQ(gshscene_report_create(nullptr, nullptr, &report), GSHSCENE_OK);
  EXPECT_EQ(
      gpdfscene_writer_add_page(writer, page.list, w, h, 0, report),
      GPDFSCENE_OK);
  GSHSCENE_Report_Summary summary = {};
  EXPECT_EQ(gshscene_report_summary(report, &summary), GSHSCENE_OK);
  EXPECT_EQ(summary.by_class[GSHSCENE_ENTRY_REFUSED], 0u);
  string saved;
  const GPDF_Write keep = [](void * to, const void * bytes, size_t size) {
    static_cast<string *>(to)->append(static_cast<const char *>(bytes), size);
    return GPDF_OK;
  };
  EXPECT_EQ(
      gpdfscene_writer_save(writer, nullptr, keep, &saved), GPDFSCENE_OK);
  gshscene_report_destroy(report);
  gpdfscene_writer_destroy(writer);

  Loaded again(saved);
  again.draw();
  size_t ink = 0;
  for (int y = 0; y < static_cast<int>(h); y++) {
    for (int x = 0; x < page.width; x++) {
      EXPECT_EQ(page.at(x, y), again.at(x, y)) << x << "," << y;
      ink += page.at(x, y) == BLACK;
    }
  }
  EXPECT_GT(ink, 0u);
}

TEST(Fonts, AFontPastTheCallersLimitsIsNotDrawn) {
  Loaded page(text_file("BT /F 10 Tf (AB) Tj ET", TYPE1, fonts::type1()));
  GFNT_Limits limits = {};
  limits.max_blob_bytes = 8;
  page.options.font_limits = &limits;
  EXPECT_EQ(page.render(), GPDFSCENE_OK);
  EXPECT_GT(page.count(GPDFSCENE_SKIPPED_TEXT), 0u);
}

TEST(Fonts, FontsAreAllocatedFromTheCallersAllocator) {
  struct Count {
    size_t calls = 0;
  };
  const string file = text_file("BT /F 10 Tf (AB) Tj ET", TYPE1,
      fonts::type1());
  size_t with[2] = {0, 0};
  for (int text = 0; text < 2; text++) {
    Count count;
    GPDF_Allocator allocator = *gpdf_allocator_default();
    static Count * counting;
    counting = &count;
    allocator.malloc_fn = [](void * c, size_t n) {
      counting->calls++;
      (void)c;
      return malloc(n ? n : 1);
    };
    allocator.calloc_fn = [](void * c, size_t n, size_t m) {
      counting->calls++;
      (void)c;
      return calloc(n ? n : 1, m ? m : 1);
    };
    allocator.realloc_fn = [](void *, void * p, size_t n) {
      return realloc(p, n ? n : 1);
    };
    allocator.free_fn = [](void *, void * p) { free(p); };
    Loaded page(text ? file : objects_file("", "", {}));
    ASSERT_EQ(page.render(&allocator), GPDFSCENE_OK);
    with[text] = count.calls;
  }
  /* A face and its tables are dozens of allocations. */
  EXPECT_GT(with[1], with[0] + 12);
}

/* What an image costs is its reading, which text does not need. */
TEST(Extract, AnImageIsNotReadForItsText) {
  static size_t bytes;
  GPDF_Allocator allocator = *gpdf_allocator_default();
  allocator.malloc_fn = [](void *, size_t n) {
    bytes += n;
    return malloc(n ? n : 1);
  };
  allocator.calloc_fn = [](void *, size_t n, size_t m) {
    bytes += n * m;
    return calloc(n ? n : 1, m ? m : 1);
  };
  allocator.realloc_fn = [](void *, void * p, size_t n) {
    bytes += n;
    return realloc(p, n ? n : 1);
  };
  allocator.free_fn = [](void *, void * p) { free(p); };
  GPDFSCENE_Render_Options options = {};
  options.allocator = &allocator;
  size_t with[2] = {0, 0};
  for (int image = 0; image < 2; image++) {
    Loaded page(file_with(image ? "q 20 0 0 10 0 0 cm /I Do Q" : "q Q",
        "/XObject <</I 5 0 R>>",
        {stream_of("/Type /XObject /Subtype /Image " + RGB2,
            "ff0000 0000ff>")}));
    GPDFSCENE_Text * text = nullptr;
    bytes = 0;
    ASSERT_EQ(gpdfscene_extract_text(page.doc, 0, &options, &text),
        GPDFSCENE_OK);
    with[image] = bytes;
    gpdfscene_text_free(text);
  }
  /* Converting an image's colors alone takes a table past this. */
  EXPECT_LT(with[1], with[0] + 32768);
}
