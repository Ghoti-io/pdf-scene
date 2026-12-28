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
 * The version the library reports.
 */

#include <ghoti.io/pdf-scene/pdf-scene.h>

#include <gtest/gtest.h>
#include <string>

TEST(Version, StringMatchesTheHeaders) {
  EXPECT_STREQ(gpdfscene_version_string(), GPDFSCENE_VERSION_STRING);
  EXPECT_FALSE(std::string(gpdfscene_version_string()).empty());
}

TEST(Version, NumberIsThePackedComponents) {
  EXPECT_EQ(gpdfscene_version_number(),
      GPDFSCENE_MAKE_VERSION(
          GPDFSCENE_VERSION_MAJOR, GPDFSCENE_VERSION_MINOR, GPDFSCENE_VERSION_PATCH));
  EXPECT_EQ(GPDFSCENE_MAKE_VERSION(1, 2, 3), 0x010203u);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
