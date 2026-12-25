// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The marks of the cache's columns (forget_list.h, CacheMarks): each column
// says whether a start with no cache gets it again from the backing; planted
// schemas and marks show each refusal. It reads the README and the follow-up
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
#include "dcfs/sqlite.h"
#include "dcfs/testonly/forget_list.h"
#include "dcfs/testonly/repo_file.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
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
                         .standing = Defect{.row = "F3128", .owner = "p"}});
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
  EXPECT_THAT(
      Joined(MarkRefusals(
          marks, "", {{"README.md", "# dcfs\n\n## Operations\n\ntext\n"}})),
      HasSubstr("Fact H2 is documented under the heading \"Wiping "
                "the cache of one instance\" of README.md, which "
                "it has not"));
}

TEST(CacheMarksTest, AnAllowedFactWhoseParagraphIsGoneIsRefused) {
  CacheMarks marks = MakeCacheMarks();
  EXPECT_THAT(
      Joined(
          MarkRefusals(marks, "",
                       {{"README.md",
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
