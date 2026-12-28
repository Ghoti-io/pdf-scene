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
 * The page entry point: what it refuses, and that a refused page draws nothing.
 */

#include <ghoti.io/pdf-scene/render.h>
#include <ghoti.io/pdf/page.h>
#include <ghoti.io/shape-scene/list.h>
#include <ghoti.io/shape-scene/resource.h>

#include <gtest/gtest.h>
#include <string>

namespace {

struct Loaded {
  std::string bytes;
  GPDF_Source * source = nullptr;
  GPDF_Doc * doc = nullptr;
  GSHSCENE_Store * store = nullptr;
  GSHSCENE_List * list = nullptr;

  explicit Loaded(
      const std::string & file, const GPDF_Limits * limits = nullptr)
      : bytes(file) {
    GPDF_LoadOptions options = {};
    options.limits = limits;
    EXPECT_EQ(gpdf_source_create_memory(
                  nullptr, bytes.data(), bytes.size(), &source),
        GPDF_OK);
    EXPECT_EQ(gpdf_doc_load(nullptr, source, &options, &doc), GPDF_OK);
    EXPECT_EQ(gshscene_store_create(nullptr, nullptr, &store), GSHSCENE_OK);
    EXPECT_EQ(
        gshscene_list_create(nullptr, nullptr, store, &list), GSHSCENE_OK);
  }
  ~Loaded() {
    gshscene_list_destroy(list);
    gshscene_store_destroy(store);
    gpdf_doc_free(doc);
    gpdf_source_destroy(source);
  }
};

const char * ONE_PAGE = "%PDF-1.7\n"
    "1 0 obj <</Type /Catalog /Pages 2 0 R>> endobj\n"
    "2 0 obj <</Type /Pages /Kids [3 0 R] /Count 1>> endobj\n"
    "3 0 obj <</Type /Page /Parent 2 0 R /MediaBox [0 0 100 100]>> endobj\n"
    "trailer <</Root 1 0 R>>\n%%EOF\n";

} // namespace

TEST(Render, APageThatExistsIsNotDrawnYet) {
  Loaded l(ONE_PAGE);
  EXPECT_EQ(gpdfscene_render_page(l.doc, 0, l.list), GPDFSCENE_ERR_UNSUPPORTED);
  EXPECT_EQ(gshscene_list_count(l.list), 0u);
}

TEST(Render, APagePastTheLastIsInvalid) {
  Loaded l(ONE_PAGE);
  EXPECT_EQ(gpdfscene_render_page(l.doc, 1, l.list), GPDFSCENE_ERR_INVALID);
}

TEST(Render, NullArgumentsAreInvalid) {
  Loaded l(ONE_PAGE);
  EXPECT_EQ(gpdfscene_render_page(nullptr, 0, l.list), GPDFSCENE_ERR_INVALID);
  EXPECT_EQ(gpdfscene_render_page(l.doc, 0, nullptr), GPDFSCENE_ERR_INVALID);
}

TEST(Render, AReadingErrorIsPassedOn) {
  // Two pages, loaded with a limit of one.
  GPDF_Limits limits;
  gpdf_limits_default(&limits);
  limits.max_pages = 1;
  Loaded l("%PDF-1.7\n"
           "1 0 obj <</Type /Catalog /Pages 2 0 R>> endobj\n"
           "2 0 obj <</Type /Pages /Kids [3 0 R 4 0 R] /Count 2>> endobj\n"
           "3 0 obj <</Type /Page /Parent 2 0 R>> endobj\n"
           "4 0 obj <</Type /Page /Parent 2 0 R>> endobj\n"
           "trailer <</Root 1 0 R>>\n%%EOF\n",
      &limits);
  EXPECT_EQ(gpdfscene_render_page(l.doc, 0, l.list), GPDFSCENE_ERR_LIMIT);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
