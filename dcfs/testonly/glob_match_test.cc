// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/glob_match.h"

#include "gtest/gtest.h"

namespace dcfs {
namespace {

TEST(GlobMatchTest, NameMatchesGlobs) {
  EXPECT_TRUE(GlobMatches("a*", "abc"));
  EXPECT_TRUE(GlobMatches("a?c", "abc"));
  EXPECT_TRUE(GlobMatches("*-cap*", "2666-root-write-cap-held"));
  EXPECT_TRUE(GlobMatches("abc", "abc"));
  EXPECT_FALSE(GlobMatches("a?c", "ac"));
  EXPECT_FALSE(GlobMatches("abc", "abcd"));
  EXPECT_FALSE(GlobMatches("*-cap", "x-cap-held"));
}

TEST(GlobMatchTest, AStarBacksUpAndTheEmptyCases) {
  EXPECT_TRUE(GlobMatches("", ""));
  EXPECT_FALSE(GlobMatches("", "a"));
  EXPECT_TRUE(GlobMatches("*", ""));
  EXPECT_TRUE(GlobMatches("**", "abc"));
  EXPECT_TRUE(GlobMatches("*Y*", "A.XYZ"));
  EXPECT_FALSE(GlobMatches("*Q", "A.XYZ"));
  EXPECT_TRUE(GlobMatches("*a*b", "aab"));  // the first a is not the match
  EXPECT_FALSE(GlobMatches("A.B", "A."));
  EXPECT_FALSE(GlobMatches("A.?", "A."));
  EXPECT_FALSE(GlobMatches("a", ""));
}

TEST(GlobMatchTest, AStarInTheNameIsALiteral) {
  EXPECT_TRUE(GlobMatches("a?c", "a*c"));
  EXPECT_FALSE(GlobMatches("abc", "a*c"));
}

}  // namespace
}  // namespace dcfs
