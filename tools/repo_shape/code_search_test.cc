// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/code_search.h"

#include <cstddef>
#include <string_view>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::IsEmpty;

auto Is(size_t begin, size_t end, std::string_view name) {
  return AllOf(Field(&CodeMatch::begin, begin), Field(&CodeMatch::end, end),
               Field(&CodeMatch::name, name));
}

TEST(MatchesOf, GivesEachMatchWithItsFirstGroup) {
  EXPECT_THAT(MatchesOf("a1 b2 -", RE2("(a)\\d|(b)\\d|-")),
              ElementsAre(Is(0, 2, "a"), Is(3, 5, "b"), Is(6, 7, "")));
  EXPECT_THAT(MatchesOf("", RE2("a")), IsEmpty());
}

TEST(MatchesOf, SeesWhatComesBeforeAMatch) {
  EXPECT_THAT(MatchesOf("aaa", RE2("^a")), ElementsAre(Is(0, 1, "")));
  EXPECT_THAT(MatchesOf("a\na", RE2("(?m)^a")),
              ElementsAre(Is(0, 1, ""), Is(2, 3, "")));
  EXPECT_THAT(MatchesOf("xyxy", RE2("\\bxy")), ElementsAre(Is(0, 2, "")));
}

TEST(LineOf, CountsFromOne) {
  EXPECT_EQ(LineOf("a\nb\n", 0), 1);
  EXPECT_EQ(LineOf("a\nb\n", 1), 1);
  EXPECT_EQ(LineOf("a\nb\n", 2), 2);
}

TEST(WithoutDirectives, BlanksADirectiveWithItsContinuedLines) {
  EXPECT_EQ(WithoutDirectives("a#b\n #if x \\\n  y\nc\n"),
            "a#b\n        \n   \nc\n");
}

}  // namespace
}  // namespace dcfs
