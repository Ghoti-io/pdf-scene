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
 * The rules of PDF/A and PDF/UA that need the fonts read.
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
    const string & descriptor, const string & program,
    const std::vector<string> & more = {}, const string & catalog = "",
    const string & page = "") {
  std::vector<string> objects = {
      "<</Type /Catalog /Pages 2 0 R " + catalog + ">>",
      "<</Type /Pages /Kids [3 0 R] /Count 1>>",
      "<</Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 4 0 R "
      "/Resources <</Font <</F 5 0 R>>>>" +
          page + ">>",
      stream("", content), "<<" + font + ">>", "<<" + descriptor + ">>",
      stream("", program)};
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

/* A file whose glyph A is U+E000, shown by `content`, with a structure tree
 * whose one element has `element` in it. */
string private_use(const string & content, const string & element = "",
    const string & tree = "/Nums [0 [9 0 R]]", const string & above = "") {
  return file_of(content,
      SIMPLE + "/FirstChar 65 /Widths [500 500 500] /ToUnicode 8 0 R",
      EMBEDDED, fonts::type1(),
      {stream("", "1 beginbfchar <41> <E000> endbfchar"),
          "<</Type /StructElem /S /P /P 10 0 R " + element + ">>",
          "<</Type /StructElem /S /Sect /K [9 0 R] " + above + ">>",
          "<</Type /StructTreeRoot /ParentTree 12 0 R>>",
          "<<" + tree + ">>"},
      "/StructTreeRoot 11 0 R", " /StructParents 0");
}

TEST(PdfaFonts, LevelAAsksForTheTextOfPrivateUse) {
  const Rules fault{"6.2.11.7.3-1"};
  const string show = "/P <</MCID 0>> BDC BT /F 10 Tf (A) Tj ET EMC";
  const auto a = [](const string & bytes) {
    return broken(bytes, GPDF_CHECK_PDFA_2A);
  };
  EXPECT_EQ(a(private_use(show)), fault);
  EXPECT_EQ(broken(private_use(show), GPDF_CHECK_PDFA_2U), Rules{});
  /* Said on the marked content, on its element, or on one above it. */
  EXPECT_EQ(a(private_use("/Span <</ActualText (a)>> BDC " + show + " EMC")),
      Rules{});
  EXPECT_EQ(a(private_use(show, "/ActualText (a)")), Rules{});
  /* PDF/UA-2 takes an Alt too; level A does not. */
  EXPECT_EQ(a(private_use(show, "/Alt (a)")), fault);
  EXPECT_EQ(broken(private_use(show, "/Alt (a)"), GPDF_CHECK_PDFUA_2), Rules{});
  EXPECT_EQ(broken(private_use(show), GPDF_CHECK_PDFUA_2), Rules{"8.4.3-1"});
  EXPECT_EQ(
      a(private_use(show, "", "/Nums [0 [9 0 R]]", "/ActualText (a)")),
      Rules{});
  EXPECT_EQ(a(private_use(show, "",
                "/Kids [<</Limits [0 0] /Nums [0 [10 0 R]]>>]")),
      fault);
  EXPECT_EQ(a(private_use(show, "/ActualText (a)",
                "/Kids [<</Limits [5 9] /Nums [0 [10 0 R]]>>"
                " <</Limits [0 0] /Nums [0 [9 0 R]]>>]")),
      Rules{});
  /* Content under no id has no element to say it. */
  EXPECT_EQ(a(private_use("BT /F 10 Tf (A) Tj ET", "/ActualText (a)")), fault);
}

TEST(PdfaFonts, EachStandardNumbersTheRulesItsOwnWay) {
  const string bare = file_of("BT /F 10 Tf (A) Tj ET",
      "/Type /Font /Subtype /Type1 /BaseFont /Helvetica", "", "");
  EXPECT_EQ(broken(bare, GPDF_CHECK_PDFA_1B), Rules{"6.3.4-1"});
  EXPECT_EQ(broken(bare, GPDF_CHECK_PDFA_3B), Rules{"6.2.11.4.1-1"});
  EXPECT_EQ(broken(bare, GPDF_CHECK_PDFA_4), Rules{"6.2.10.4.1-1"});
  EXPECT_EQ(broken(bare, GPDF_CHECK_PDFUA_2), Rules{"8.4.5.5.1-1"});
}

TEST(PdfaFonts, PartOneAsksEverySubsetForItsCharSet) {
  const string show = "BT /F 10 Tf (A) Tj ET";
  const auto with = [&](const string & names, const string & content) {
    return broken(type1(content, "", "500",
                      "/Type /FontDescriptor /Flags 32 /CharSet (" + names +
                          ") /FontFile 7 0 R"),
        GPDF_CHECK_PDFA_1B);
  };
  EXPECT_EQ(broken(type1(show), GPDF_CHECK_PDFA_1B), Rules{"6.3.5-2"});
  /* The glyphs shown are asked for, and no others. */
  EXPECT_EQ(with("/sq", show), Rules{});
  EXPECT_EQ(with("/sq/none", show), Rules{});
  EXPECT_EQ(with("/b", show), Rules{"6.3.5-2"});
  EXPECT_EQ(with("/b", "BT /F 10 Tf 3 Tr (A) Tj ET"), Rules{});
  /* A whole font needs none. */
  EXPECT_EQ(broken(file_of(show,
                       "/Type /Font /Subtype /Type1 /BaseFont /T "
                       "/FontDescriptor 6 0 R /FirstChar 65 /Widths [500]",
                       EMBEDDED, fonts::type1()),
                GPDF_CHECK_PDFA_1B),
      Rules{});
}

TEST(PdfaFonts, ATypeThreeGlyphSaysItsOwnWidth) {
  const auto with = [](const string & width, const string & proc,
                        const string & content = "BT /F 10 Tf (AA) Tj ET") {
    return broken(file_of(content,
        "/Type /Font /Subtype /Type3 /FontBBox [0 0 1000 1000] "
        "/FontMatrix [0.001 0 0 0.001 0 0] /FirstChar 65 /Widths [" +
            width + "] /Encoding <</Differences [65 /g]>> "
            "/CharProcs <</g 7 0 R>>",
        "", proc));
  };
  EXPECT_EQ(with("500", "500 0 d0"), Rules{});
  EXPECT_EQ(with("501", "500 0 0 0 500 500 d1"), Rules{});
  EXPECT_EQ(with("502", "500 0 d0"), Rules{"6.2.11.5-1"});
  EXPECT_EQ(with("0", "500 0 0 0 500 500 d1"), Rules{"6.2.11.5-1"});
  EXPECT_EQ(with("0", "500 0 m"), Rules{});
  EXPECT_EQ(with("0", "500 0 d0", "BT /F 10 Tf 3 Tr (A) Tj ET"), Rules{});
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
