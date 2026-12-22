// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The comparison of each kernel's op rows with the previous kernel's, on op
// rows made by hand: a new op is the one line that differs.
#include "tools/fuse_extract/op_compare.h"

#include <algorithm>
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
            "  renamed: 2:FUSE_B>FUSE_B2\n"
            "kernels dropped from the table: 7.3.9\n");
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
            "  renamed: none\n"
            "kernels dropped from the table: 6.12.122 6.18.68 7.3.9\n");
}

constexpr char kNone[] = "  added: none\n  removed: none\n  renamed: none\n";

// A kernel replaced by a point release of its own major.minor that gains an
// op backported to it: the newest kernel did not change, so the newest-to-
// newest line says none, and the comparison of the new kernel with the one
// it replaces says the op.
TEST(OpCompareTest, TheOldestKernelReplacedByAPointReleaseIsComparedWithIt) {
  std::string old_table = TableWith({{"6.12.122", "1 FUSE_A, 2 FUSE_B"},
                                     {"6.18.68", "1 FUSE_A, 2 FUSE_B"},
                                     {"7.3.9", "1 FUSE_A, 2 FUSE_B"}});
  std::string new_table =
      TableWith({{"6.12.130", "1 FUSE_A, 2 FUSE_B, 53 FUSE_N"},
                 {"6.18.68", "1 FUSE_A, 2 FUSE_B"},
                 {"7.3.9", "1 FUSE_A, 2 FUSE_B"}});
  EXPECT_EQ(OpChanges(old_table, new_table),
            absl::StrCat("op changes, 7.3.9 (checked in) to 7.3.9 "
                         "(regenerated):\n",
                         kNone,
                         "op changes, 6.12.122 (checked in) to 6.12.130 "
                         "(regenerated):\n"
                         "  added: FUSE_N(53)\n  removed: none\n"
                         "  renamed: none\n"
                         "kernels dropped from the table: 6.12.122\n"));
}

TEST(OpCompareTest, ALaterKernelReplacedByAPointReleaseIsComparedWithIt) {
  std::string old_table = TableWith({{"6.12.122", "1 FUSE_A, 2 FUSE_B"},
                                     {"6.18.68", "1 FUSE_A, 2 FUSE_B"},
                                     {"7.3.9", "1 FUSE_A, 2 FUSE_B"}});
  std::string new_table = TableWith({{"6.12.122", "1 FUSE_A, 2 FUSE_B"},
                                     {"6.18.80", "1 FUSE_A, 53 FUSE_N"},
                                     {"7.3.9", "1 FUSE_A, 2 FUSE_B"}});
  EXPECT_EQ(OpChanges(old_table, new_table),
            absl::StrCat("op changes, 7.3.9 (checked in) to 7.3.9 "
                         "(regenerated):\n",
                         kNone,
                         "op changes, 6.18.68 (checked in) to 6.18.80 "
                         "(regenerated):\n"
                         "  added: FUSE_N(53)\n  removed: FUSE_B(2)\n"
                         "  renamed: none\n"
                         "kernels dropped from the table: 6.18.68\n"));
}

// A kernel with no major.minor in the old table is compared with the nearest
// older one, and with the oldest when there is none older; no kernel is
// dropped.
TEST(OpCompareTest, AKernelAddedIsComparedWithTheNearestOlderOne) {
  std::string old_table =
      TableWith({{"6.12.122", "1 FUSE_A"}, {"6.18.68", "1 FUSE_A, 2 FUSE_B"}});
  std::string between = TableWith({{"6.12.122", "1 FUSE_A"},
                                   {"6.15.1", "1 FUSE_A, 3 FUSE_C"},
                                   {"6.18.68", "1 FUSE_A, 2 FUSE_B"}});
  EXPECT_EQ(OpChanges(old_table, between),
            absl::StrCat("op changes, 6.18.68 (checked in) to 6.18.68 "
                         "(regenerated):\n",
                         kNone,
                         "op changes, 6.12.122 (checked in) to 6.15.1 "
                         "(regenerated):\n"
                         "  added: FUSE_C(3)\n  removed: none\n"
                         "  renamed: none\n"));
  std::string below = TableWith({{"6.6.50", "1 FUSE_A, 4 FUSE_D"},
                                 {"6.12.122", "1 FUSE_A"},
                                 {"6.18.68", "1 FUSE_A, 2 FUSE_B"}});
  EXPECT_EQ(OpChanges(old_table, below),
            absl::StrCat("op changes, 6.18.68 (checked in) to 6.18.68 "
                         "(regenerated):\n",
                         kNone,
                         "op changes, 6.12.122 (checked in) to 6.6.50 "
                         "(regenerated):\n"
                         "  added: FUSE_D(4)\n  removed: none\n"
                         "  renamed: none\n"));
}

// A label that is not a version, or has one number, has no major.minor.
TEST(OpCompareTest, ALabelWithoutAMajorMinorIsComparedWithTheNearestOlderOne) {
  std::string old_table =
      TableWith({{"6.12.122", "1 FUSE_A"}, {"rc1", "1 FUSE_A"}});
  std::string with_minor = TableWith({{"6.12.122", "1 FUSE_A"},
                                      {"6.15.1", "1 FUSE_A, 3 FUSE_C"},
                                      {"rc1", "1 FUSE_A"}});
  EXPECT_EQ(OpChanges(old_table, with_minor),
            absl::StrCat("op changes, rc1 (checked in) to rc1 (regenerated):\n",
                         kNone,
                         "op changes, 6.12.122 (checked in) to 6.15.1 "
                         "(regenerated):\n"
                         "  added: FUSE_C(3)\n  removed: none\n"
                         "  renamed: none\n"));
  std::string one_number = TableWith({{"6.12.122", "1 FUSE_A"},
                                      {"7", "1 FUSE_A, 4 FUSE_D"},
                                      {"rc1", "1 FUSE_A"}});
  EXPECT_EQ(OpChanges(old_table, one_number),
            absl::StrCat("op changes, rc1 (checked in) to rc1 (regenerated):\n",
                         kNone,
                         "op changes, 6.12.122 (checked in) to 7 "
                         "(regenerated):\n"
                         "  added: FUSE_D(4)\n  removed: none\n"
                         "  renamed: none\n"));
}

// A kernel added that is not the newest, whose base is the newest old one, is
// a comparison of its own; the newest one's, the same pair, is not repeated.
TEST(OpCompareTest, APointReleaseBelowTheNewestKernelIsItsOwnComparison) {
  std::string old_table = TableWith({{"6.18.68", "1 FUSE_A"}});
  std::string new_table =
      TableWith({{"6.18.70", "1 FUSE_A, 2 FUSE_B"}, {"7.0.1", "1 FUSE_A"}});
  EXPECT_EQ(OpChanges(old_table, new_table),
            absl::StrCat("op changes, 6.18.68 (checked in) to 7.0.1 "
                         "(regenerated):\n",
                         kNone,
                         "op changes, 6.18.68 (checked in) to 6.18.70 "
                         "(regenerated):\n"
                         "  added: FUSE_B(2)\n  removed: none\n"
                         "  renamed: none\n"
                         "kernels dropped from the table: 6.18.68\n"));
}

// The base of a kernel is the old kernel of its major.minor, not the nearest
// older one: 6.18.60 is compared with 6.18.68 (which has op 53), so op 53 is
// not new, though the nearest older kernel, 6.12.122, lacks it.
TEST(OpCompareTest, TheBaseIsTheOldKernelOfTheSameMajorMinor) {
  std::string old_table = TableWith({{"6.12.122", "1 FUSE_A"},
                                     {"6.18.68", "1 FUSE_A, 53 FUSE_N"},
                                     {"7.3.9", "1 FUSE_A, 53 FUSE_N"}});
  std::string new_table = TableWith({{"6.12.122", "1 FUSE_A"},
                                     {"6.18.60", "1 FUSE_A, 53 FUSE_N"},
                                     {"7.3.9", "1 FUSE_A, 53 FUSE_N"}});
  EXPECT_EQ(OpChanges(old_table, new_table),
            absl::StrCat("op changes, 7.3.9 (checked in) to 7.3.9 "
                         "(regenerated):\n",
                         kNone,
                         "op changes, 6.18.68 (checked in) to 6.18.60 "
                         "(regenerated):\n",
                         kNone, "kernels dropped from the table: 6.18.68\n"));
}

// Of several old kernels of the major.minor, the newest is the base.
TEST(OpCompareTest, OfSeveralOldKernelsOfTheMajorMinorTheNewestIsTheBase) {
  std::string old_table =
      TableWith({{"6.12.122", "1 FUSE_A"}, {"6.12.130", "1 FUSE_A, 2 FUSE_B"}});
  std::string new_table = TableWith({{"6.12.125", "1 FUSE_A, 2 FUSE_B"}});
  EXPECT_EQ(OpChanges(old_table, new_table),
            absl::StrCat(
                "op changes, 6.12.130 (checked in) to 6.12.125 "
                "(regenerated):\n",
                kNone, "kernels dropped from the table: 6.12.122 6.12.130\n"));
}

// A row whose value is not a number is no op row.
TEST(OpCompareTest, ARowWhoseValueIsNotANumberIsNoOpRow) {
  EXPECT_THAT(OpCompareRows(
                  std::vector<std::string>{"7.3.9 op x FUSE_A | derived=0\n"}),
              ElementsAre());
}

TEST(OpCompareTest, AKernelRemovedIsNamedAsDropped) {
  std::string old_table = TableWith({{"6.12.122", "1 FUSE_A"},
                                     {"6.18.68", "1 FUSE_A"},
                                     {"7.3.9", "1 FUSE_A"}});
  std::string new_table =
      TableWith({{"6.12.122", "1 FUSE_A"}, {"7.3.9", "1 FUSE_A"}});
  EXPECT_EQ(OpChanges(old_table, new_table),
            absl::StrCat("op changes, 7.3.9 (checked in) to 7.3.9 "
                         "(regenerated):\n",
                         kNone, "kernels dropped from the table: 6.18.68\n"));
}

// The order of the labels is total: dotted numbers by their parts, then any
// other label as text. With `6.5-rc1` ordered as text among numbers, 6.9 < 6.12
// < 6.5-rc1 < 6.9, and the rows would depend on the order of the input.
TEST(OpCompareTest, LabelsThatAreNotVersionsComeAfterAllVersions) {
  std::vector<std::string> texts = {OpRowsOf("6.12", "1 FUSE_A"),
                                    OpRowsOf("6.5-rc1", "1 FUSE_A"),
                                    OpRowsOf("6.9", "1 FUSE_A")};
  std::vector<std::string> sorted_texts = texts;
  std::ranges::sort(sorted_texts);
  do {
    EXPECT_THAT(OpCompareRows(sorted_texts),
                ElementsAre("6.9 ops compared with -: no predecessor",
                            "6.12 ops compared with 6.9 | added: none | "
                            "removed: none | renamed: none",
                            "6.5-rc1 ops compared with 6.12 | added: none | "
                            "removed: none | renamed: none"));
  } while (std::ranges::next_permutation(sorted_texts).found);
}

// What table_regen prints is made in the library, with the new file: a report
// that is not made here is one no test sees go missing.
TEST(OpCompareTest, RebuildGivesTheNewTableAndWhatItChanges) {
  std::string old_table = TableWith({{"7.3.9", "1 FUSE_A"}});
  std::vector<std::string> texts = {OpRowsOf("7.4.1", "1 FUSE_A, 60 FUSE_N")};
  Rebuilt table = Rebuild(old_table, texts, RowKind::kTable);
  EXPECT_EQ(table.file, BuildFile(old_table, texts, RowKind::kTable));
  EXPECT_EQ(table.report, OpChanges(old_table, table.file));
  EXPECT_NE(table.report.find("added: FUSE_N(60)"), std::string::npos)
      << table.report;
  EXPECT_NE(table.report.find("kernels dropped from the table: 7.3.9"),
            std::string::npos)
      << table.report;
  Rebuilt refusals = Rebuild("# refusals\n", texts, RowKind::kRefusal);
  EXPECT_EQ(refusals.file, "# refusals\n");
  EXPECT_EQ(refusals.report, "");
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
