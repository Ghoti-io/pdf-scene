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

#include <ghoti.io/pdf-scene/function.h>
#include <ghoti.io/pdf/source.h>

#include <gtest/gtest.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

using std::string;
using std::vector;

string stream(const string & entries, const string & data) {
  return "<<" + entries + " /Length " + std::to_string(data.size()) +
      ">>\nstream\n" + data + "\nendstream";
}

/** A document whose object 2 on is the given ones; 2 is the function. */
struct Loaded {
  string bytes = "%PDF-1.7\n";
  GPDF_Source * source = nullptr;
  GPDF_Doc * doc = nullptr;
  GPDFSCENE_Function * f = nullptr;
  GPDFSCENE_Result result = GPDFSCENE_ERR_INTERNAL;

  explicit Loaded(const vector<string> & functions) {
    vector<string> objects = {"<</Type /Catalog>>"};
    objects.insert(objects.end(), functions.begin(), functions.end());
    vector<size_t> offsets;
    for (size_t i = 0; i < objects.size(); i++) {
      offsets.push_back(bytes.size());
      bytes += std::to_string(i + 1) + " 0 obj\n" + objects[i] + "\nendobj\n";
    }
    const size_t at = bytes.size();
    const string size = std::to_string(objects.size() + 1);
    bytes += "xref\n0 " + size + "\n0000000000 65535 f \n";
    for (size_t offset : offsets) {
      char line[32];
      snprintf(line, sizeof line, "%010zu 00000 n \n", offset);
      bytes += line;
    }
    bytes += "trailer\n<</Size " + size + " /Root 1 0 R>>\nstartxref\n" +
        std::to_string(at) + "\n%%EOF\n";
    EXPECT_EQ(gpdf_source_create_memory(nullptr, bytes.data(), bytes.size(),
                  &source),
        GPDF_OK);
    EXPECT_EQ(gpdf_doc_load(nullptr, source, nullptr, &doc), GPDF_OK);
    const GPDF_Object * object = nullptr;
    EXPECT_EQ(gpdf_doc_resolve(doc, GPDF_Ref{2, 0}, &object), GPDF_OK);
    result = gpdfscene_function_load(doc, object, nullptr, &f);
  }
  ~Loaded() {
    gpdfscene_function_free(f);
    gpdf_doc_free(doc);
    gpdf_source_destroy(source);
  }

  vector<double> at(const vector<double> & in,
      GPDFSCENE_Result expected = GPDFSCENE_OK) {
    vector<double> out(gpdfscene_function_outputs(f), -99);
    EXPECT_EQ(gpdfscene_function_evaluate(f, in.data(), out.data()), expected);
    return out;
  }
};

/** A calculator of one input and `outputs` outputs. */
string calculator(const string & program, int outputs = 1) {
  string range;
  for (int i = 0; i < outputs; i++) {
    range += "-1000000 1000000 ";
  }
  return stream("/FunctionType 4 /Domain [-1000 1000] /Range [" + range + "]",
      program);
}

double calculated(const string & program, double x) {
  Loaded l({calculator(program)});
  EXPECT_EQ(l.result, GPDFSCENE_OK) << program;
  return l.f ? l.at({x})[0] : -99;
}

TEST(Function, Exponential) {
  Loaded l({"<</FunctionType 2 /Domain [0 1] /C0 [1 0] /C1 [0 4] /N 2>>"});
  ASSERT_EQ(l.result, GPDFSCENE_OK);
  EXPECT_EQ(gpdfscene_function_inputs(l.f), 1u);
  ASSERT_EQ(gpdfscene_function_outputs(l.f), 2u);
  EXPECT_EQ(l.at({0.5}), (vector<double>{0.75, 1}));
  EXPECT_EQ(l.at({7}), (vector<double>{0, 4}));
  EXPECT_EQ(l.at({-7}), (vector<double>{1, 0}));
  EXPECT_FALSE(gpdfscene_function_approximated(l.f));
}

TEST(Function, ExponentialDefaultsAndRange) {
  Loaded l({"<</FunctionType 2 /Domain [-1 4] /N 0.5 /Range [0 1]>>"});
  ASSERT_EQ(l.result, GPDFSCENE_OK);
  EXPECT_EQ(l.at({0.25})[0], 0.5);
  EXPECT_EQ(l.at({4})[0], 1);
  l.at({-1}, GPDFSCENE_ERR_CORRUPT);
}

TEST(Function, Stitched) {
  Loaded l({"<</FunctionType 3 /Domain [0 1] /Bounds [0.5] /Encode [0 1 0.5 0] "
            "/Functions [3 0 R 3 0 R]>>",
      "<</FunctionType 2 /Domain [0 1] /N 1>>"});
  ASSERT_EQ(l.result, GPDFSCENE_OK);
  EXPECT_EQ(l.at({0.25})[0], 0.5);
  EXPECT_EQ(l.at({0.5})[0], 0.5);
  EXPECT_EQ(l.at({1})[0], 0);
}

TEST(Function, SampledInOneAndTwo) {
  const string bytes = {0, (char)255, (char)51};
  Loaded one({stream("/FunctionType 0 /Domain [0 1] /Range [0 10] "
                     "/Size [3] /BitsPerSample 8",
      bytes)});
  ASSERT_EQ(one.result, GPDFSCENE_OK);
  EXPECT_EQ(one.at({0})[0], 0);
  EXPECT_EQ(one.at({0.25})[0], 5);
  EXPECT_EQ(one.at({1})[0], 2);

  /* Four bits, two inputs, the first varying fastest: 0 15, 5 10. */
  Loaded two({stream("/FunctionType 0 /Domain [0 1 0 1] /Range [0 15] "
                     "/Size [2 2] /BitsPerSample 4 /Order 3",
      string{0x0f, 0x5a})});
  ASSERT_EQ(two.result, GPDFSCENE_OK);
  EXPECT_EQ(two.at({1, 0})[0], 15);
  EXPECT_EQ(two.at({0, 1})[0], 5);
  EXPECT_EQ(two.at({0.5, 0.5})[0], 7.5);
  EXPECT_TRUE(gpdfscene_function_approximated(two.f));
}

TEST(Function, SampledEncodeAndDecode) {
  Loaded l({stream("/FunctionType 0 /Domain [0 1] /Range [0 1] /Size [4] "
                   "/BitsPerSample 8 /Encode [1 2] /Decode [1 0]",
      string{0, (char)51, (char)102, 0})});
  ASSERT_EQ(l.result, GPDFSCENE_OK);
  EXPECT_DOUBLE_EQ(l.at({0})[0], 0.8);
  EXPECT_DOUBLE_EQ(l.at({1})[0], 0.6);
}

TEST(Function, AnArrayGivesOneValueEach) {
  Loaded l({"[3 0 R 3 0 R]", "<</FunctionType 2 /Domain [0 1] /N 1>>"});
  ASSERT_EQ(l.result, GPDFSCENE_OK);
  ASSERT_EQ(gpdfscene_function_outputs(l.f), 2u);
  EXPECT_EQ(l.at({0.5}), (vector<double>{0.5, 0.5}));
}

TEST(Function, CalculatorArithmetic) {
  EXPECT_EQ(calculated("{ 3 add 2 mul 1 sub }", 4), 13);
  EXPECT_EQ(calculated("{ 4 div }", 1), 0.25);
  EXPECT_EQ(calculated("{ cvi 3 idiv }", -7), -2);
  EXPECT_EQ(calculated("{ cvi 3 mod }", -7), -1);
  EXPECT_EQ(calculated("{ neg abs }", -2), 2);
  EXPECT_EQ(calculated("{ sqrt }", 9), 3);
  EXPECT_EQ(calculated("{ 2 exp }", 9), 81);
  EXPECT_EQ(calculated("{ ln }", 1), 0);
  EXPECT_EQ(calculated("{ log }", 1000), 3);
  EXPECT_DOUBLE_EQ(calculated("{ sin }", 90), 1);
  EXPECT_DOUBLE_EQ(calculated("{ cos }", 360), 1);
  EXPECT_DOUBLE_EQ(calculated("{ 1 atan }", -1), 315);
  EXPECT_EQ(calculated("{ % 1 add\n 1.5e1 add }", 0), 15);
}

TEST(Function, CalculatorRounding) {
  EXPECT_EQ(calculated("{ round }", 2.5), 3);
  EXPECT_EQ(calculated("{ round }", -2.5), -2);
  EXPECT_EQ(calculated("{ floor }", -2.5), -3);
  EXPECT_EQ(calculated("{ ceiling }", -2.5), -2);
  EXPECT_EQ(calculated("{ truncate }", -2.5), -2);
  EXPECT_EQ(calculated("{ cvi cvr }", 2.9), 2);
}

TEST(Function, CalculatorConditionsAndBits) {
  EXPECT_EQ(calculated("{ 0 lt { 1 } { 2 } ifelse }", -1), 1);
  EXPECT_EQ(calculated("{ 0 lt { 1 } { 2 } ifelse }", 1), 2);
  EXPECT_EQ(calculated("{ dup 0 gt { 10 mul } if }", 3), 30);
  EXPECT_EQ(calculated("{ dup 0 gt { 10 mul } if }", -3), -3);
  EXPECT_EQ(calculated(
      "{ dup 1 ge exch 2 le and true xor not { 1 } { 0 } ifelse }", 1.5), 1);
  EXPECT_EQ(calculated("{ pop 6 3 and 8 or 1 xor }", 0), 11);
  EXPECT_EQ(calculated("{ pop 5 not }", 0), -6);
  EXPECT_EQ(calculated("{ pop 1 4 bitshift -1 bitshift }", 0), 8);
  EXPECT_EQ(calculated("{ 2 eq false ne { 1 } { 0 } ifelse }", 2), 1);
}

TEST(Function, CalculatorStack) {
  Loaded l({calculator("{ pop 1 2 3 3 1 roll }", 3)});
  ASSERT_EQ(l.result, GPDFSCENE_OK);
  EXPECT_EQ(l.at({0}), (vector<double>{3, 1, 2}));
  Loaded m({calculator("{ pop 1 2 3 3 -1 roll }", 3)});
  EXPECT_EQ(m.at({0}), (vector<double>{2, 3, 1}));
  EXPECT_EQ(calculated("{ pop 7 8 1 index }", 0), 7);
  EXPECT_EQ(calculated("{ pop 7 8 2 copy add add add }", 0), 30);
  EXPECT_EQ(calculated("{ 10 exch sub }", 4), 6);
}

TEST(Function, CalculatorWithoutAValue) {
  for (const char * program : {"{ 0 div }", "{ pop sqrt }", "{ pop -1 ln }",
           "{ pop -1 sqrt }", "{ true add }", "{ pop true }", "{ pop }",
           "{ 1 index }", "{ -1 copy }", "{ 0 0 atan }", "{ 0 idiv }",
           "{ 1.5 and }", "{ { 1 } if }", "{ -8 0.5 exp }",
           "{ 1000 exp 1000 exp 1000 exp 1000 exp }",
           /* A real too large to be an integer, given to a bit operator. */
           "{ pop 10 36 exp 1 or }"}) {
    Loaded l({calculator(program)});
    ASSERT_EQ(l.result, GPDFSCENE_OK) << program;
    l.at({4000}, GPDFSCENE_ERR_CORRUPT);
  }
  string deep = "{";
  for (int i = 0; i < 101; i++) {
    deep += " dup";
  }
  Loaded l({calculator(deep + " }")});
  l.at({1}, GPDFSCENE_ERR_CORRUPT);
}

TEST(Function, WhatIsNoFunction) {
  const string identity = "<</FunctionType 2 /Domain [0 1] /N 1>>";
  const vector<std::pair<string, GPDFSCENE_Result>> cases = {
      {"7", GPDFSCENE_ERR_CORRUPT},
      {"<</Domain [0 1]>>", GPDFSCENE_ERR_CORRUPT},
      {"<</FunctionType 1 /Domain [0 1]>>", GPDFSCENE_ERR_UNSUPPORTED},
      {"<</FunctionType 2 /N 1>>", GPDFSCENE_ERR_CORRUPT},
      {"<</FunctionType 2 /Domain [1 0] /N 1>>", GPDFSCENE_ERR_CORRUPT},
      {"<</FunctionType 2 /Domain [0 1]>>", GPDFSCENE_ERR_CORRUPT},
      {"<</FunctionType 2 /Domain [0 1] /N 1 /C0 [0 0]>>",
          GPDFSCENE_ERR_CORRUPT},
      {"<</FunctionType 3 /Domain [0 1] /Functions [2 0 R] /Bounds [] "
       "/Encode [0 1]>>",
          GPDFSCENE_ERR_LIMIT},
      {"<</FunctionType 3 /Domain [0 1] /Functions [3 0 R] /Bounds [1] "
       "/Encode [0 1]>>",
          GPDFSCENE_ERR_CORRUPT},
      {"[]", GPDFSCENE_ERR_CORRUPT},
      {"[[3 0 R]]", GPDFSCENE_ERR_CORRUPT},
      {calculator("add"), GPDFSCENE_ERR_CORRUPT},
      {calculator("{ add"), GPDFSCENE_ERR_CORRUPT},
      {calculator("{ frobnicate }"), GPDFSCENE_ERR_CORRUPT},
      {calculator("{ { 1 } }"), GPDFSCENE_ERR_CORRUPT},
      {calculator(string(40, '{') + string(40, '}')), GPDFSCENE_ERR_LIMIT},
      {stream("/FunctionType 0 /Domain [0 1] /Range [0 1] /Size [9] "
              "/BitsPerSample 8",
           "ab"),
          GPDFSCENE_ERR_CORRUPT},
      {stream("/FunctionType 0 /Domain [0 1] /Range [0 1] /Size [99999999] "
              "/BitsPerSample 8",
           "ab"),
          GPDFSCENE_ERR_CORRUPT},
      {stream("/FunctionType 0 /Domain [0 1] /Range [0 1] /Size [2] "
              "/BitsPerSample 7",
           "ab"),
          GPDFSCENE_ERR_CORRUPT},
  };
  for (const auto & c : cases) {
    Loaded l({c.first, identity});
    EXPECT_EQ(l.result, c.second) << c.first;
    EXPECT_EQ(l.f, nullptr) << c.first;
  }
}

struct Failing {
  GPDF_Allocator allocator;
  int left, live = 0;
  static void * take(void * c, size_t size) {
    Failing * f = static_cast<Failing *>(c);
    const GPDF_Allocator * a = gpdf_allocator_default();
    if (!f->left--) {
      return nullptr;
    }
    f->live++;
    return a->malloc_fn(a->ctx, size);
  }
  static void * zeroed(void * c, size_t n, size_t size) {
    void * p = take(c, n * size);
    if (p) {
      memset(p, 0, n * size);
    }
    return p;
  }
  static void * again(void * c, void * p, size_t size) {
    Failing * f = static_cast<Failing *>(c);
    const GPDF_Allocator * a = gpdf_allocator_default();
    if (!f->left--) {
      return nullptr;
    }
    f->live += !p;
    return a->realloc_fn(a->ctx, p, size);
  }
  static void give(void * c, void * p) {
    const GPDF_Allocator * a = gpdf_allocator_default();
    static_cast<Failing *>(c)->live -= p != nullptr;
    a->free_fn(a->ctx, p);
  }
};

TEST(Function, EveryAllocationFailing) {
  Loaded l({"<</FunctionType 3 /Domain [0 1] /Bounds [0.5] /Encode [0 1 0 1] "
            "/Functions [3 0 R 4 0 R]>>",
      stream("/FunctionType 0 /Domain [0 1] /Range [0 1] /Size [2] "
             "/BitsPerSample 8",
          "ab"),
      stream("/FunctionType 4 /Domain [0 1] /Range [0 1]", "{ }")});
  ASSERT_EQ(l.result, GPDFSCENE_OK);
  bool done = false;
  for (int n = 0; !done && n < 100; n++) {
    Failing failing;
    failing.left = 1000000;
    failing.allocator = *gpdf_allocator_default();
    failing.allocator.ctx = &failing;
    failing.allocator.malloc_fn = Failing::take;
    failing.allocator.calloc_fn = Failing::zeroed;
    failing.allocator.realloc_fn = Failing::again;
    failing.allocator.free_fn = Failing::give;
    /* The function is loaded with the allocator of its document. */
    GPDF_Doc * doc = nullptr;
    ASSERT_EQ(gpdf_doc_load(&failing.allocator, l.source, nullptr, &doc),
        GPDF_OK);
    const GPDF_Object * object = nullptr;
    ASSERT_EQ(gpdf_doc_resolve(doc, GPDF_Ref{2, 0}, &object), GPDF_OK);
    for (uint32_t number = 3; number <= 4; number++) {
      const GPDF_Object * held = nullptr;
      ASSERT_EQ(gpdf_doc_resolve(doc, GPDF_Ref{number, 0}, &held), GPDF_OK);
    }
    const int before = failing.live;
    failing.left = n;
    GPDFSCENE_Function * f = nullptr;
    GPDFSCENE_Result result =
        gpdfscene_function_load(doc, object, &failing.allocator, &f);
    done = result == GPDFSCENE_OK;
    gpdfscene_function_free(f);
    failing.left = 1000000;
    if (!done) {
      EXPECT_EQ(result, GPDFSCENE_ERR_OOM) << n;
      EXPECT_EQ(failing.live, before) << n;
    }
    gpdf_doc_free(doc);
    EXPECT_EQ(failing.live, 0) << n;
  }
  EXPECT_TRUE(done);
}

} // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
