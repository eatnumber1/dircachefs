// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The comparison of each kernel's op rows with the previous kernel's, on op
// rows made by hand: a new op is the one line that differs.
#include "tools/fuse_extract/op_compare.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/fuse_extract/table.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;

// The op rows of `kernel`, one per op of `ops` (`VALUE NAME, VALUE NAME`), as
// opcodes.h gives them.
std::string OpRowsOf(std::string_view kernel, std::string_view ops) {
  std::string text;
  for (std::string_view op : absl::StrSplit(ops, ", ", absl::SkipEmpty())) {
    std::vector<std::string_view> fields = absl::StrSplit(op, ' ');
    int64_t value = 0;
    EXPECT_TRUE(absl::SimpleAtoi(fields.front(), &value)) << op;
    absl::StrAppendFormat(&text,
                          "%s op %10d %s | derived=0 refused=0 hand-built=0 | "
                          "no row names it\n",
                          kernel, value, fields.back());
  }
  return text;
}

// 6.12.122 to 6.18.68 adds an op; 6.18.68 to 7.3.9 removes one, adds one and
// renames one. The texts are given out of version order, and 6.9 is before
// 6.12 though "6.9" sorts after "6.12" as text.
TEST(OpCompareTest, EachKernelIsComparedWithTheOneBeforeItByVersion) {
  std::vector<std::string> texts = {
      OpRowsOf("7.3.9", "1 FUSE_A_RENAMED, 53 FUSE_C, 60 FUSE_N"),
      OpRowsOf("6.12.122", "1 FUSE_A, 2 FUSE_B"),
      OpRowsOf("6.18.68", "1 FUSE_A, 2 FUSE_B, 53 FUSE_C"),
      OpRowsOf("6.9.1", "1 FUSE_A")};
  EXPECT_THAT(
      OpCompareRows(texts),
      ElementsAre(
          "6.9.1 ops compared with -: no predecessor",
          "6.12.122 ops compared with 6.9.1 | added: FUSE_B(2) | removed: "
          "none | renamed: none",
          "6.18.68 ops compared with 6.12.122 | added: FUSE_C(53) | removed: "
          "none | renamed: none",
          "7.3.9 ops compared with 6.18.68 | added: FUSE_N(60) | removed: "
          "FUSE_B(2) | renamed: 1:FUSE_A>FUSE_A_RENAMED"));
}

TEST(OpCompareTest, KernelsWithTheSameOpsSayNone) {
  std::vector<std::string> texts = {OpRowsOf("6.18.68", "1 FUSE_A"),
                                    OpRowsOf("7.3.9", "1 FUSE_A")};
  EXPECT_THAT(OpCompareRows(texts),
              ElementsAre("6.18.68 ops compared with -: no predecessor",
                          "7.3.9 ops compared with 6.18.68 | added: none | "
                          "removed: none | renamed: none"));
}

// An op with two names is each name; a value that gains a second name is
// renamed.
TEST(OpCompareTest, TwoNamesOfOneValueAreBothShown) {
  std::vector<std::string> texts = {
      OpRowsOf("6.18.68", "1 FUSE_A"),
      OpRowsOf("7.3.9", "1 FUSE_A, 1 FUSE_A2, 5 FUSE_X, 5 FUSE_Y")};
  EXPECT_THAT(OpCompareRows(texts),
              ElementsAre("6.18.68 ops compared with -: no predecessor",
                          "7.3.9 ops compared with 6.18.68 | added: "
                          "FUSE_X(5) FUSE_Y(5) | removed: none | renamed: "
                          "1:FUSE_A>FUSE_A,FUSE_A2"));
}

// A label that is not dotted numbers (a test's `k`) is ordered as text.
TEST(OpCompareTest, ALabelThatIsNotAVersionIsOrderedAsText) {
  std::vector<std::string> texts = {OpRowsOf("k2", "1 FUSE_A"),
                                    OpRowsOf("k1", "1 FUSE_A")};
  EXPECT_THAT(OpCompareRows(texts),
              ElementsAre("k1 ops compared with -: no predecessor",
                          "k2 ops compared with k1 | added: none | removed: "
                          "none | renamed: none"));
}

TEST(OpCompareTest, NoOpRowsGiveNoRow) {
  EXPECT_THAT(OpCompareRows(std::vector<std::string>{
                  "7.3.9 a.c:f consumer not modelled\n"}),
              ElementsAre());
}

// The compare rows are the table's, made by BuildFile from the kernels' rows.
TEST(OpCompareTest, ATableHasTheCompareRowsAndRefusalsDoNot) {
  std::vector<std::string> texts = {OpRowsOf("6.18.68", "1 FUSE_A"),
                                    OpRowsOf("7.3.9", "1 FUSE_A")};
  std::string table = BuildFile("# header\n", texts, RowKind::kTable);
  EXPECT_NE(table.find("7.3.9 ops compared with 6.18.68 | added: none"),
            std::string::npos)
      << table;
  EXPECT_EQ(BuildFile("# header\n", texts, RowKind::kRefusal), "# header\n");
  EXPECT_EQ(KindOf("7.3.9 ops compared with 6.18.68 | added: none | removed: "
                   "none | renamed: none"),
            RowKind::kTable);
}

// A table of op rows, one block per (kernel, ops) of `kernels`.
std::string TableWith(
    const std::vector<std::pair<std::string_view, std::string_view>> &kernels) {
  std::string table = "# header\n";
  for (const auto &[kernel, ops] : kernels) {
    absl::StrAppend(&table, OpRowsOf(kernel, ops));
  }
  return table;
}

// The person upgrading sees the ops the new table adds and removes against
// the one it replaces.
TEST(OpCompareTest, ARegeneratedTableIsComparedWithTheOneItReplaces) {
  std::string old_table = TableWith(
      {{"6.18.68", "1 FUSE_A, 2 FUSE_B"}, {"7.3.9", "1 FUSE_A, 2 FUSE_B"}});
  std::string new_table =
      TableWith({{"6.18.68", "1 FUSE_A, 2 FUSE_B"},
                 {"7.4.1", "1 FUSE_A, 2 FUSE_B2, 60 FUSE_N"}});
  EXPECT_EQ(OpChanges(old_table, new_table),
            "op changes, 7.3.9 (checked in) to 7.4.1 (regenerated):\n"
            "  added: FUSE_N(60)\n"
            "  removed: none\n"
            "  renamed: 2:FUSE_B>FUSE_B2\n");
}

// The kernel replaced is gone from the new table, and so is its predecessor:
// the newest of each is still compared.
TEST(OpCompareTest, TheNewestKernelOfEachTableIsComparedWhateverIsLeft) {
  std::string old_table = TableWith({{"6.12.122", "1 FUSE_A"},
                                     {"6.18.68", "1 FUSE_A"},
                                     {"7.3.9", "1 FUSE_A, 2 FUSE_B"}});
  std::string new_table = TableWith({{"7.4.1", "1 FUSE_A, 7 FUSE_Z"}});
  EXPECT_EQ(OpChanges(old_table, new_table),
            "op changes, 7.3.9 (checked in) to 7.4.1 (regenerated):\n"
            "  added: FUSE_Z(7)\n"
            "  removed: FUSE_B(2)\n"
            "  renamed: none\n");
}

TEST(OpCompareTest, ARegenerationOfTheSameKernelsHasNothingToAdd) {
  std::string table = TableWith({{"7.3.9", "1 FUSE_A"}});
  EXPECT_EQ(OpChanges(table, table),
            "op changes, 7.3.9 (checked in) to 7.3.9 (regenerated):\n"
            "  added: none\n"
            "  removed: none\n"
            "  renamed: none\n");
}

TEST(OpCompareTest, ATableWithoutOpRowsSaysSo) {
  std::string table = TableWith({{"7.3.9", "1 FUSE_A"}});
  EXPECT_EQ(OpChanges("# header\n", table),
            "op changes: the checked-in table has no op rows\n");
  EXPECT_EQ(OpChanges(table, "# header\n"),
            "op changes: the regenerated table has no op rows\n");
}

}  // namespace
}  // namespace dcfs
