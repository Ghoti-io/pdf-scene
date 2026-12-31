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
 * The rules of PDF/A-2 that need the fonts read.
 */

#include <ghoti.io/pdf-scene/check.h>
#include <ghoti.io/pdf/doc.h>

#include "test_fonts.h"

#include <gtest/gtest.h>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

namespace {

using std::string;

string stream(const string & dictionary, const string & data) {
  return "<<" + dictionary + " /Length " + std::to_string(data.size()) +
      ">>\nstream\n" + data + "\nendstream";
}

/* One page showing `content`, with `font` as /F (object 5), its descriptor
 * object 6 and its program object 7. */
string file_of(const string & content, const string & font,
    const string & descriptor, const string & program) {
  const std::vector<string> objects = {"<</Type /Catalog /Pages 2 0 R>>",
      "<</Type /Pages /Kids [3 0 R] /Count 1>>",
      "<</Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 4 0 R "
      "/Resources <</Font <</F 5 0 R>>>>>>",
      stream("", content), "<<" + font + ">>", "<<" + descriptor + ">>",
      stream("", program)};
  string out = "%PDF-1.7\n";
  std::vector<size_t> offsets;
  for (size_t i = 0; i < objects.size(); i++) {
    offsets.push_back(out.size());
    out += std::to_string(i + 1) + " 0 obj\n" + objects[i] + "\nendobj\n";
  }
  const size_t at = out.size();
  out += "xref\n0 8\n0000000000 65535 f \n";
  for (size_t offset : offsets) {
    char line[32];
    snprintf(line, sizeof line, "%010zu 00000 n \n", offset);
    out += line;
  }
  return out + "trailer\n<</Size 8 /Root 1 0 R>>\nstartxref\n" +
      std::to_string(at) + "\n%%EOF\n";
}

/* The font rules a file breaks, as "clause-test". */
std::set<string> broken(
    const string & bytes, GPDF_CheckLevel level = GPDF_CHECK_PDFA_2B) {
  GPDF_Source * source = nullptr;
  GPDF_Doc * doc = nullptr;
  GPDF_CheckReport * report = nullptr;
  std::set<string> out;
  EXPECT_EQ(gpdf_source_create_memory(
                nullptr, bytes.data(), bytes.size(), &source),
      GPDF_OK);
  EXPECT_EQ(gpdf_doc_load(nullptr, source, nullptr, &doc), GPDF_OK);
  EXPECT_EQ(
      gpdfscene_check(doc, level, nullptr, &report), GPDFSCENE_OK);
  for (size_t i = 0; i < gpdf_check_finding_count(report); i++) {
    GPDF_CheckFinding f = {};
    EXPECT_EQ(gpdf_check_finding(report, i, &f), GPDF_OK);
    /* And the one rule of both libraries. */
    if (f.rule->coverage == GPDF_CHECK_GLYPHS ||
        (string(f.rule->clause).find(".6") != string::npos &&
            f.rule->test == 2 && f.page == 1)) {
      out.insert(string(f.rule->clause) + "-" + std::to_string(f.rule->test));
      EXPECT_EQ(f.page, 1u);
    }
  }
  gpdf_check_report_destroy(report);
  gpdf_doc_free(doc);
  gpdf_source_destroy(source);
  return out;
}

using Rules = std::set<string>;

const string SIMPLE = "/Type /Font /Subtype /Type1 /BaseFont /ABCDEF+T "
                      "/FontDescriptor 6 0 R ";
const string EMBEDDED = "/Type /FontDescriptor /Flags 32 /FontFile 7 0 R";

/* Text in the test Type 1 font, whose glyphs are 500 wide at codes 65 to
 * 67. */
string type1(const string & content, const string & entries = "",
    const string & width = "500",
    const string & descriptor = EMBEDDED) {
  return file_of(content,
      SIMPLE + "/FirstChar 65 /Widths [" + width + " 500 500] " + entries,
      descriptor, fonts::type1());
}

TEST(PdfaFonts, AFontShownIsEmbedded) {
  const string bare = file_of("BT /F 10 Tf (A) Tj ET",
      "/Type /Font /Subtype /Type1 /BaseFont /Helvetica", "", "");
  EXPECT_EQ(broken(bare), Rules{"6.2.11.4.1-1"});
  const string unseen = file_of("BT /F 10 Tf 3 Tr (A) Tj ET",
      "/Type /Font /Subtype /Type1 /BaseFont /Helvetica", "", "");
  EXPECT_EQ(broken(unseen), Rules{});
  EXPECT_EQ(broken(type1("BT /F 10 Tf (ABC) Tj ET")), Rules{});
}

TEST(PdfaFonts, EveryGlyphShownIsThere) {
  const string show = "BT /F 10 Tf (D) Tj ET";
  EXPECT_EQ(broken(type1(show)),
      (Rules{"6.2.11.4.1-2", "6.2.11.5-1"}));
  /* Text no one sees still names no .notdef. */
  EXPECT_EQ(broken(type1("BT /F 10 Tf 3 Tr (D) Tj ET")), Rules{});
  EXPECT_EQ(broken(type1("BT /F 10 Tf (A) Tj ET",
                "/Encoding <</Differences [65 /.notdef]>>")),
      Rules{"6.2.11.8-1"});
  EXPECT_EQ(broken(type1("BT /F 10 Tf 3 Tr (A) Tj ET",
                "/Encoding <</Differences [65 /.notdef]>>")),
      Rules{"6.2.11.8-1"});
}

TEST(PdfaFonts, WidthsAgreeWithTheProgram) {
  const string show = "BT /F 10 Tf (A) Tj ET";
  EXPECT_EQ(broken(type1(show, "", "501")), Rules{});
  EXPECT_EQ(broken(type1(show, "", "502")), Rules{"6.2.11.5-1"});
  EXPECT_EQ(broken(type1(show, "", "498")), Rules{"6.2.11.5-1"});
  EXPECT_EQ(broken(type1("BT /F 10 Tf 3 Tr (A) Tj ET", "", "900")), Rules{});
}

TEST(PdfaFonts, LevelUAsksWhatEachGlyphSays) {
  /* `sq` is in no list of glyph names, and the program has no `cmap`. */
  const string show = "BT /F 10 Tf (A) Tj ET";
  EXPECT_EQ(broken(type1(show)), Rules{});
  const string symbolic =
      "/Type /FontDescriptor /Flags 4 /FontFile 7 0 R";
  EXPECT_EQ(broken(type1(show, "", "500", symbolic), GPDF_CHECK_PDFA_2U),
      Rules{"6.2.11.7.2-1"});
  EXPECT_EQ(broken(type1(show, "/Encoding <</Differences [65 /a]>>"),
                GPDF_CHECK_PDFA_2U),
      Rules{"6.2.11.4.1-2"});
}

TEST(PdfaFonts, ACharSetListsEveryGlyph) {
  const string show = "BT /F 10 Tf (A) Tj ET";
  const auto with = [&](const string & names) {
    return broken(type1(show, "", "500",
        "/Type /FontDescriptor /Flags 32 /CharSet (" + names +
            ") /FontFile 7 0 R"));
  };
  EXPECT_EQ(with("/sq/b/c"), Rules{});
  EXPECT_EQ(with("/c /b /sq"), Rules{});
  EXPECT_EQ(with("/sq/b"), Rules{"6.2.11.4.2-1"});
  /* Nor a name of no glyph; `.notdef` may be named. */
  EXPECT_EQ(with("/sq/b/c/d"), Rules{"6.2.11.4.2-1"});
  EXPECT_EQ(with("/.notdef/sq/b/c"), Rules{});
  EXPECT_EQ(with("/sqq/b/c"), Rules{"6.2.11.4.2-1"});
  /* A whole font is not held to it. */
  EXPECT_EQ(broken(file_of(show,
                "/Type /Font /Subtype /Type1 /BaseFont /ABCDEFxT /FontDescriptor 6 0 R"
                " /FirstChar 65 /Widths [500]",
                EMBEDDED + " /CharSet (/sq)", fonts::type1())),
      Rules{});
}

/* Text "A" in a TrueType font with these cmaps. */
std::set<string> truetype(const std::vector<fonts::Cmap> & maps, int flags,
    const string & entries, GPDF_CheckLevel level = GPDF_CHECK_PDFA_2B) {
  std::set<string> rules = broken(
      file_of("BT /F 10 Tf (A) Tj ET",
          "/Type /Font /Subtype /TrueType /BaseFont /T /FontDescriptor 6 0 R "
          "/FirstChar 65 /Widths [500] " +
              entries,
          "/Type /FontDescriptor /FontFile2 7 0 R /Flags " +
              std::to_string(flags),
          fonts::truetype(maps)),
      level);
  Rules encoding;
  for (const string & rule : rules) {
    if (rule.find(".21.6-") != string::npos ||
        rule.find(".11.6-") != string::npos) {
      encoding.insert(rule);
    }
  }
  return encoding;
}

const fonts::Cmap UNICODE = {3, 1, {{'A', 1}}};
const fonts::Cmap ROMAN = {1, 0, {{'A', 1}}};
const fonts::Cmap SYMBOL = {3, 0, {{0xF041, 1}}};
const string WIN = "/Encoding /WinAnsiEncoding";

TEST(PdfaFonts, ATrueTypeProgramCanBeEncodedAsItsFontSays) {
  EXPECT_EQ(truetype({UNICODE}, 32, WIN), Rules{});
  EXPECT_EQ(truetype({ROMAN}, 32, WIN), Rules{});
  EXPECT_EQ(truetype({SYMBOL}, 32, WIN), Rules{"6.2.11.6-1"});
  EXPECT_EQ(truetype({SYMBOL}, 4, ""), Rules{});
  EXPECT_EQ(truetype({UNICODE}, 4, ""), Rules{});
  EXPECT_EQ(truetype({ROMAN, SYMBOL}, 4, ""), Rules{});
  EXPECT_EQ(truetype({ROMAN, UNICODE}, 4, ""), Rules{"6.2.11.6-4"});
  EXPECT_EQ(truetype({SYMBOL}, 32, WIN, GPDF_CHECK_PDFUA_1),
      Rules{"7.21.6-1"});
  EXPECT_EQ(truetype({ROMAN, UNICODE}, 4, "", GPDF_CHECK_PDFUA_1),
      Rules{"7.21.6-4"});
}

TEST(PdfaFonts, ATrueTypeFontsDifferencesAreNamesOfTheList) {
  const auto named = [](const string & names,
                         const std::vector<fonts::Cmap> & maps = {UNICODE}) {
    return truetype(maps, 32,
        "/Encoding <</BaseEncoding /WinAnsiEncoding /Differences [65 " +
            names + "]>>");
  };
  EXPECT_EQ(named("/A /.notdef 70 /eacute"), Rules{});
  for (const char * name : {"/sq", "/uni0041", "/u0041", "/A.sc", "/f_i"}) {
    EXPECT_EQ(named(name), Rules{"6.2.11.6-2"}) << name;
  }
  EXPECT_EQ(named("/A", {ROMAN}), Rules{"6.2.11.6-2"});
  EXPECT_EQ(truetype({ROMAN}, 32, "/Encoding <</BaseEncoding /WinAnsiEncoding>>"),
      Rules{});
}

TEST(PdfaFonts, PdfUaNamesTheRulesItsOwnWay) {
  const auto ua = [](const string & bytes) {
    return broken(bytes, GPDF_CHECK_PDFUA_1);
  };
  const string bare = file_of("BT /F 10 Tf (A) Tj ET",
      "/Type /Font /Subtype /Type1 /BaseFont /Helvetica", "", "");
  EXPECT_EQ(ua(bare), Rules{"7.21.4.1-1"});
  EXPECT_EQ(ua(type1("BT /F 10 Tf (D) Tj ET")),
      (Rules{"7.21.4.1-2", "7.21.5-1"}));
  EXPECT_EQ(ua(type1("BT /F 10 Tf 3 Tr (A) Tj ET",
                "/Encoding <</Differences [65 /.notdef]>>")),
      Rules{"7.21.8-1"});
  /* `sq` says nothing of what it is. */
  EXPECT_EQ(ua(type1("BT /F 10 Tf (A) Tj ET", "", "500",
                "/Type /FontDescriptor /Flags 4 /FontFile 7 0 R")),
      Rules{"7.21.7-1"});
}

TEST(PdfaFonts, ArgumentsAreChecked) {
  GPDF_CheckReport * report = nullptr;
  EXPECT_EQ(gpdfscene_check(nullptr, GPDF_CHECK_PDFA_2B, nullptr, &report),
      GPDFSCENE_ERR_INVALID);
  EXPECT_EQ(gpdfscene_check(nullptr, GPDF_CHECK_PDFA_2B, nullptr, nullptr),
      GPDFSCENE_ERR_INVALID);
}

} // namespace

int main(int argc, char ** argv) {
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
