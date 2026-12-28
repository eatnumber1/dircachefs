// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The marks of the cache's columns (forget_list.h, CacheMarks) and the list
// of their facts (cache_facts.txt): each column says whether a start with no
// cache gets it again from the backing; planted schemas, marks and lists show
// each refusal. It reads the manual and the follow-up
// rows, files of three packages, so it is a tree check (tools/BUILD.bazel).
#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/sqlite.h"
#include "dcfs/testonly/forget_list.h"
#include "dcfs/testonly/repo_file.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Contains;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

// The marks (forget_list.h, CacheMarks): every column says whether a start
// with no cache gets it again from the backing.

// A follow-up row's file as the tracker writes it: id, date, owner, when,
// text, status.
std::string RowText(std::string_view id, std::string_view status) {
  return absl::StrCat(id, "\t2026-12-25\tProduct\twhen\ttext\t", status, "\n");
}

// What the check says of `marks` over a schema with `script` added, where
// `planted` are files that the repository does not have as they are.
absl::StatusOr<std::vector<std::string>> MarkRefusals(
    const CacheMarks &marks, const std::string &script = "",
    const absl::btree_map<std::string, std::string> &planted = {}) {
  ASSIGN_OR_RETURN(sqlite3::Connection conn, OpenSchema(script));
  return CheckCacheMarks(
      conn, marks, [&](std::string_view path) -> std::optional<std::string> {
        auto found = planted.find(std::string(path));
        if (found != planted.end()) {
          return found->second;
        }
        return ReadRepoFile(path);
      });
}

std::string Joined(const absl::StatusOr<std::vector<std::string>> &found) {
  EXPECT_THAT(found, IsOk());
  return found.ok() ? absl::StrJoin(*found, "\n") : std::string();
}

// The one mark of `table`.`column`.
ColumnMark &MarkOf(CacheMarks &marks, std::string_view table,
                   std::string_view column) {
  return *std::ranges::find_if(marks.marks, [&](const ColumnMark &mark) {
    return mark.table == table && std::ranges::count(mark.columns, column) > 0;
  });
}

Fact &FactOf(CacheMarks &marks, std::string_view id) {
  return *std::ranges::find(marks.facts, id, &Fact::id);
}

// The product's marks are right: no column lacks one, every defect has an
// open row, and the allowed fact is documented where it says.
TEST(CacheMarksTest, EveryColumnOfTheSchemaHasAMarkAndTheFactsAreStanding) {
  EXPECT_THAT(MarkRefusals(TheCacheMarks()), IsOkAndHolds(IsEmpty()));
}

TEST(CacheMarksTest, AColumnWithNoMarkIsRefused) {
  EXPECT_THAT(Joined(MarkRefusals(MakeCacheMarks(),
                                  "ALTER TABLE inodes ADD COLUMN extra "
                                  "INTEGER")),
              HasSubstr("inodes.extra has no mark"));
}

TEST(CacheMarksTest, AMarkForAColumnThatIsNotThereIsRefused) {
  CacheMarks marks = MakeCacheMarks();
  marks.marks.push_back({.table = "inodes", .columns = {"no_such_column"}});
  EXPECT_THAT(Joined(MarkRefusals(marks)), HasSubstr("inodes.no_such_column"));
}

TEST(CacheMarksTest, TwoMarksOfOneColumnWithoutConditionsAreRefused) {
  CacheMarks marks = MakeCacheMarks();
  marks.marks.push_back({.table = "inodes",
                         .columns = {"mode"},
                         .kind = MarkKind::kOwnBookkeeping,
                         .why = "planted"});
  EXPECT_THAT(Joined(MarkRefusals(marks)),
              HasSubstr("inodes.mode has two marks"));
}

TEST(CacheMarksTest, AConditionOnOnlyOneOfTwoMarksIsRefused) {
  CacheMarks marks = MakeCacheMarks();
  marks.marks.push_back({.table = "inodes",
                         .columns = {"mode"},
                         .kind = MarkKind::kOwnBookkeeping,
                         .condition = "planted",
                         .why = "planted"});
  EXPECT_THAT(Joined(MarkRefusals(marks)),
              HasSubstr("inodes.mode has two marks"));
}

TEST(CacheMarksTest, AnEmptyWhyIsRefused) {
  CacheMarks marks = MakeCacheMarks();
  MarkOf(marks, "kept_rows", "inode").why = "";
  EXPECT_THAT(Joined(MarkRefusals(marks)), HasSubstr("has an empty why"));
}

TEST(CacheMarksTest, AnEmptyDifferenceIsRefused) {
  CacheMarks marks = MakeCacheMarks();
  FactOf(marks, "H3").difference = "";
  EXPECT_THAT(Joined(MarkRefusals(marks)),
              HasSubstr("Fact H3 has an empty difference"));
}

TEST(CacheMarksTest, AnOnlyHereMarkOfNoFactIsRefused) {
  CacheMarks marks = MakeCacheMarks();
  marks.marks.push_back({.table = "inodes",
                         .columns = {"mode"},
                         .kind = MarkKind::kOnlyHere,
                         .condition = "planted",
                         .fact = "H99"});
  EXPECT_THAT(Joined(MarkRefusals(marks)), HasSubstr("names the fact H99"));
}

TEST(CacheMarksTest, AFactThatNoMarkNamesIsRefused) {
  CacheMarks marks = MakeCacheMarks();
  marks.facts.push_back({.id = "H98",
                         .columns = {"inodes.mode"},
                         .difference = "planted",
                         .standing = Defect{.row = "F3149", .owner = "p"}});
  EXPECT_THAT(Joined(MarkRefusals(marks)),
              HasSubstr("Fact H98 is named by no mark"));
}

TEST(CacheMarksTest, ADefectWhoseRowHasNoFileIsRefused) {
  CacheMarks marks = MakeCacheMarks();
  FactOf(marks, "H3").standing = Defect{.row = "F9999", .owner = "Product"};
  EXPECT_THAT(Joined(MarkRefusals(marks)),
              HasSubstr("Fact H3 is a defect of F9999, which has no file"));
}

TEST(CacheMarksTest, ADefectWhoseRowIsClosedIsRefused) {
  CacheMarks marks = MakeCacheMarks();
  EXPECT_THAT(Joined(MarkRefusals(
                  marks, "",
                  {{"docs/plan/followups/F3149.tsv",
                    RowText("F3149", "closed (russ, 2026-12-25: fixed)")}})),
              HasSubstr("Fact H3 is a defect of F3149, which is not open"));
}

TEST(CacheMarksTest, ADefectWithNoOwnerIsRefused) {
  CacheMarks marks = MakeCacheMarks();
  FactOf(marks, "H3").standing = Defect{.row = "F3149", .owner = ""};
  EXPECT_THAT(Joined(MarkRefusals(marks)), HasSubstr("Fact H3 has no owner"));
}

TEST(CacheMarksTest, AnAllowedFactWithNoWordsIsRefused) {
  CacheMarks marks = MakeCacheMarks();
  std::get<Allowed>(FactOf(marks, "H2").standing).words = "";
  EXPECT_THAT(Joined(MarkRefusals(marks)),
              HasSubstr("Fact H2 is allowed with no words"));
}

TEST(CacheMarksTest, AnAllowedFactWithNoDateIsRefused) {
  CacheMarks marks = MakeCacheMarks();
  std::get<Allowed>(FactOf(marks, "H2").standing).date = "last week";
  EXPECT_THAT(Joined(MarkRefusals(marks)),
              HasSubstr("Fact H2 is allowed with no date"));
}

TEST(CacheMarksTest, AnAllowedFactWhoseHeadingIsGoneIsRefused) {
  CacheMarks marks = MakeCacheMarks();
  EXPECT_THAT(Joined(MarkRefusals(
                  marks, "",
                  {{"docs/manual.md", "# dcfs\n\n## Operations\n\ntext\n"}})),
              HasSubstr("Fact H2 is documented under the heading \"Wiping "
                        "the cache of one instance\" of docs/manual.md, which "
                        "it has not"));
}

TEST(CacheMarksTest, AnAllowedFactWhoseParagraphIsGoneIsRefused) {
  CacheMarks marks = MakeCacheMarks();
  EXPECT_THAT(
      Joined(
          MarkRefusals(marks, "",
                       {{"docs/manual.md",
                         "### Wiping the cache of one instance\n\nOther.\n"
                         "\n### Next\n\nThe access times that dcfs stamped "
                         "for directories and symlinks go with the cache\n"}})),
      HasSubstr("under it no paragraph starts with \"The access times"));
}

TEST(CacheMarksTest, AnAllowedFactWhoseFileIsGoneIsRefused) {
  CacheMarks marks = MakeCacheMarks();
  std::get<Allowed>(FactOf(marks, "H2").standing).file = "NO_SUCH_FILE.md";
  EXPECT_THAT(Joined(MarkRefusals(marks)),
              HasSubstr("NO_SUCH_FILE.md, which does not exist"));
}

// The words in the middle of another paragraph are not a paragraph that
// starts with them.
TEST(CacheMarksTest,
     AnAllowedFactWhoseWordsAreInTheMiddleOfAParagraphIsRefused) {
  CacheMarks marks = MakeCacheMarks();
  EXPECT_THAT(
      Joined(MarkRefusals(
          marks, "",
          {{"docs/manual.md",
            "### Wiping the cache of one instance\n\nOther. The access times "
            "that dcfs stamped for directories and symlinks go with the "
            "cache\n"}})),
      HasSubstr("under it no paragraph starts with"));
}

TEST(CacheMarksTest, TwoFactsOfOneIdAreRefused) {
  CacheMarks marks = MakeCacheMarks();
  Fact again = FactOf(marks, "H3");
  marks.facts.emplace_back(std::move(again));
  EXPECT_THAT(Joined(MarkRefusals(marks)), HasSubstr("Fact H3 is given twice"));
}

// The list of the facts, cache_facts.txt, is the marks' facts column by
// column; the range check holds it to only shrinking (tools/grows_test.cc,
// JudgeList, FactListRowsAreGrowthWhenTheyAreNewOrChange).
std::string FactList() {
  std::optional<std::string> text =
      ReadRepoFile("dcfs/testonly/cache_facts.txt");
  EXPECT_TRUE(text.has_value());
  return text.has_value() ? *text : "";
}

TEST(CacheFactsTest, TheListHasTheRowsOfTheMarksAndNoOther) {
  EXPECT_THAT(CheckFactList(TheCacheMarks(), FactList()), IsEmpty());
}

ColumnMark &OnlyHereOf(CacheMarks &marks, std::string_view fact) {
  return *std::ranges::find_if(marks.marks, [&](const ColumnMark &mark) {
    return mark.kind == MarkKind::kOnlyHere && mark.fact == fact;
  });
}

TEST(CacheFactsTest, AFactThatTakesAColumnWithoutARowIsRefused) {
  CacheMarks marks = MakeCacheMarks();
  OnlyHereOf(marks, "H3").columns.emplace_back("name");
  EXPECT_THAT(CheckFactList(marks, FactList()),
              Contains(HasSubstr("H3 | defect | dentries.name |")));
}

TEST(CacheFactsTest, AConditionThatDiffersFromItsRowIsRefused) {
  CacheMarks marks = MakeCacheMarks();
  OnlyHereOf(marks, "H2").condition = "of every kind";
  std::vector<std::string> found = CheckFactList(marks, FactList());
  EXPECT_THAT(found, Contains(HasSubstr("H2 | allowed | inodes.atime_s | of "
                                        "every kind")));
  EXPECT_THAT(found, Contains(HasSubstr("which no fact of the marks has")));
}

TEST(CacheFactsTest, AFactTurnedFromDefectToAllowedWithoutARowIsRefused) {
  CacheMarks marks = MakeCacheMarks();
  FactOf(marks, "H3").standing = Allowed{.words = "w",
                                         .date = "2026-12-25",
                                         .file = "f",
                                         .heading = "h",
                                         .paragraph = "p"};
  EXPECT_THAT(CheckFactList(marks, FactList()),
              Contains(HasSubstr("H3 | allowed | dentries.rowid |")));
}

TEST(CacheFactsTest, ARowNoFactHasIsRefused) {
  EXPECT_THAT(CheckFactList(TheCacheMarks(),
                            absl::StrCat(FactList(), "H9 | defect | x.y |\n")),
              Contains(HasSubstr("H9 | defect | x.y |")));
}

TEST(CacheMarksTest, AnUnusedColumnWhoseRowIsNotOpenIsRefused) {
  CacheMarks marks = MakeCacheMarks();
  MarkOf(marks, "kept_rows", "inode").unused_row = "F3149";
  EXPECT_THAT(Joined(MarkRefusals(marks, "",
                                  {{"docs/plan/followups/F3149.tsv",
                                    RowText("F3149", "closed (russ: done)")}})),
              HasSubstr("kept_rows.inode is unused by F3149, which is not "
                        "open"));
}

}  // namespace
}  // namespace dcfs
