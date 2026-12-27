// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/one_line.h"

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/mutant_record.h"

namespace dcfs {
namespace {

using ::testing::Pair;

TEST(OneLineTest, SquashesSpaceAndCuts) {
  EXPECT_EQ(OneLine("  a\n   <  b ", 100), "a < b");
  EXPECT_EQ(OneLine("abcdefgh", 6), "abc...");
}

TEST(TokenDiffTest, LeavesTheTokensThatDiffer) {
  EXPECT_THAT(TokenDiff(MutantLanguage::kCpp, "a < b", "a <= b"),
              Pair("<", "<="));
  EXPECT_THAT(TokenDiff(MutantLanguage::kCpp, "x", "!(x)"), Pair("x", "!(x)"));
  EXPECT_THAT(TokenDiff(MutantLanguage::kCpp, "m.End()", "(void)0"),
              Pair("m.End()", "(void)0"));
  EXPECT_THAT(TokenDiff(MutantLanguage::kCpp, "f(int a_, b)", "f(b)"),
              Pair("int a_,", ""));
  EXPECT_THAT(TokenDiff(MutantLanguage::kCpp, "a", "a b"), Pair("", "b"));
  EXPECT_THAT(TokenDiff(MutantLanguage::kCpp, "", "a_ b"), Pair("", "a_ b"));
  EXPECT_THAT(TokenDiff(MutantLanguage::kCpp, "a b", "a"), Pair("b", ""));
  EXPECT_THAT(TokenDiff(MutantLanguage::kCpp, "a b", "b"), Pair("a", ""));
  EXPECT_THAT(TokenDiff(MutantLanguage::kCpp, "b", "a b"), Pair("", "a"));
}

}  // namespace
}  // namespace dcfs
