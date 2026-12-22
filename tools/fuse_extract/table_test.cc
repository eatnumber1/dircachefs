// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/table.h"

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::HasSubstr;

TEST(TableTest, MergingSortsTheLinesOfAllTheTexts) {
  EXPECT_EQ(MergeTable({"7.3.9 b\n6.12.122 a\n", "6.18.68 c\n\n"}),
            "6.12.122 a\n6.18.68 c\n7.3.9 b\n");
}

TEST(TableTest, CommentLinesStayOnTopInTheOrderGiven) {
  EXPECT_EQ(MergeTable({"# b\n# a\n", "7.3.9 b\n6.12.122 a\n"}),
            "# b\n# a\n6.12.122 a\n7.3.9 b\n");
}

TEST(TableTest, TheSameTablesHaveNoDiff) {
  EXPECT_EQ(DiffTable("a\nb\n", "b\na\n"), "");
}

TEST(TableTest, TheDiffNamesALineEachSideLacks) {
  EXPECT_EQ(DiffTable("a\nb\nc\n", "a\nc\nd\n"), "- b\n+ d\n");
}

TEST(TableTest, ALineAtEitherEndOfEitherTableIsOneSidesAlone) {
  EXPECT_EQ(DiffTable("a\nb\n", "a\n"), "- b\n");
  EXPECT_EQ(DiffTable("b\n", "a\nb\n"), "+ a\n");
}

TEST(TableTest, ALineThatChangedIsOneRemovedAndOneAdded) {
  EXPECT_EQ(DiffTable("6.12 FUSE_X out=1\n", "6.12 FUSE_X out=2\n"),
            "- 6.12 FUSE_X out=1\n+ 6.12 FUSE_X out=2\n");
}

TEST(TableTest, TheMismatchSaysHowToRegenerate) {
  std::string text = TableMismatch("a\n", "b\n", "make table");
  EXPECT_THAT(text, HasSubstr("- a\n+ b\n"));
  EXPECT_THAT(text, HasSubstr("fix: regenerate with make table\n"));
}

}  // namespace
}  // namespace dcfs
