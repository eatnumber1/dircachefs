// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/changed_lines.h"

#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/mutant.h"
#include "tools/mutation/test_repository.h"
#include "tools/script_test.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Pair;

std::vector<std::pair<int, int>> Pairs(std::span<const LineRange> lines) {
  std::vector<std::pair<int, int>> pairs;
  for (const LineRange &range : lines) {
    pairs.emplace_back(range.first, range.last);
  }
  return pairs;
}

TEST(ParseHunksTest, GivesTheLinesOfTheNewFile) {
  std::vector<LineRange> hunks = ParseHunks(
      "diff --git a/dcfs/x.cc b/dcfs/x.cc\n"
      "--- a/dcfs/x.cc\n"
      "+++ b/dcfs/x.cc\n"
      "@@ -10,2 +10,3 @@ void F() {\n"
      "@@ -40 +41 @@\n"
      "@@ -60,3 +60,0 @@\n");
  // What only deletes is between its line and the next.
  EXPECT_THAT(Pairs(hunks),
              ElementsAre(Pair(10, 12), Pair(41, 41), Pair(60, 61)));
  EXPECT_THAT(ParseHunks(""), IsEmpty());
  EXPECT_THAT(ParseHunks("@@ -1 +1,99999999999 @@\n"), IsEmpty());
}

TEST(ChangedLinesTest, NarrowsARangeWhoseBaseIsNotThere) {
  ASSERT_OK_AND_ASSIGN(TestRepository repository,
                       TestRepository::Create("changed"));
  std::vector<std::string> commits;
  for (std::string_view text : {"a\nb\nc\n", "a\nb\nc\nd\n", "a\nB\nc\nd\n"}) {
    ASSERT_OK_AND_ASSIGN(commits.emplace_back(),
                         repository.Commit({{"dcfs/x.cc", std::string(text)}}));
  }
  ProcessRunner git(ScriptEnv("PATH"));
  std::string known = absl::StrCat(commits[0], "..HEAD");
  ASSERT_OK_AND_ASSIGN(KnownRange range,
                       KnownRangeOf(git, repository.path(), known));
  EXPECT_EQ(range.range, known);
  EXPECT_THAT(range.note, IsEmpty());
  ASSERT_OK_AND_ASSIGN(
      std::vector<LineRange> lines,
      ChangedLines(git, repository.path(), range.range, "dcfs/x.cc"));
  EXPECT_THAT(Pairs(lines), ElementsAre(Pair(2, 2), Pair(4, 4)));

  // No tip to take the parent of.
  ASSERT_OK_AND_ASSIGN(range,
                       KnownRangeOf(git, repository.path(), "nothing.."));
  EXPECT_EQ(range.range, "nothing..");
  EXPECT_THAT(range.note, IsEmpty());

  // The base of a new branch, and the old tip of one that was pushed by force
  // (CI run 39000396656).
  for (std::string_view base : {"0000000000000000000000000000000000000000", "",
                                "d215c098d5c208eda672d0d6535605351bed9f68"}) {
    ASSERT_OK_AND_ASSIGN(range, KnownRangeOf(git, repository.path(),
                                             absl::StrCat(base, "..HEAD")));
    EXPECT_EQ(range.note,
              absl::StrCat("base ", base,
                           " is not in this checkout; mutating the tip "
                           "against its parent"));
    ASSERT_OK_AND_ASSIGN(
        lines, ChangedLines(git, repository.path(), range.range, "dcfs/x.cc"));
    EXPECT_THAT(Pairs(lines), ElementsAre(Pair(2, 2))) << base;
  }
}

}  // namespace
}  // namespace dcfs
