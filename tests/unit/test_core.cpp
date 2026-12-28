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
 * Result strings.
 */

#include <ghoti.io/pdf-scene/core.h>

#include <gtest/gtest.h>
#include <set>
#include <string>

TEST(Result, EveryCodeHasItsOwnString) {
  std::set<std::string> seen;
  for (int i = 0; i < GPDFSCENE_RESULT_COUNT; i++) {
    const char * s = gpdfscene_result_string(static_cast<GPDFSCENE_Result>(i));
    ASSERT_NE(s, nullptr);
    EXPECT_STRNE(s, "Unknown error") << "code " << i;
    EXPECT_TRUE(seen.insert(s).second) << "code " << i << " repeats " << s;
  }
}

TEST(Result, OutsideTheEnumIsUnknown) {
  EXPECT_STREQ(gpdfscene_result_string(GPDFSCENE_RESULT_COUNT), "Unknown error");
  EXPECT_STREQ(
      gpdfscene_result_string(static_cast<GPDFSCENE_Result>(1000)), "Unknown error");
}

TEST(Result, TheSharedCodesKeepTheirNumbers) {
  EXPECT_EQ(GPDFSCENE_OK, 0);
  EXPECT_EQ(GPDFSCENE_ERR_LIMIT, 4);
  EXPECT_EQ(GPDFSCENE_ERR_INTERNAL, 8);
  EXPECT_EQ(GPDFSCENE_RESULT_COUNT, 9);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
