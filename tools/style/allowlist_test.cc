// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/allowlist.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/style/function_listing.h"
#include "tools/style/tidy_output.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::_;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Pair;
using ::testing::StartsWith;

constexpr AllowlistWords kWords = {.path = "tools/style_checks_allow.txt",
                                   .fix = ""};

// The problems of the list `allowed` against what `found`, a list too, says.
std::vector<std::string> Compare(std::string_view found,
                                 std::string_view allowed,
                                 AllowlistWords words = kWords,
                                 StaleLines stale = StaleLines::kAll) {
  absl::StatusOr<Allowlist> left = ParseAllowlist(found);
  absl::StatusOr<Allowlist> right = ParseAllowlist(allowed);
  if (!left.ok() || !right.ok()) {
    return {"a list does not parse"};
  }
  return AllowlistProblems(*left, *right, words, stale);
}

TEST(ParseAllowlistTest, AFunctionsNameMayHoldABar) {
  ASSERT_OK_AND_ASSIGN(
      Allowlist list,
      ParseAllowlist("# comment\n\ndcfs/a.cc|Backing::Open|banned_std|2\n"
                     "dcfs/b.cc|operator||misc-a|1\n"));
  EXPECT_THAT(list.counts,
              ElementsAre(Pair(FindingKey{.file = "dcfs/a.cc",
                                          .function = "Backing::Open",
                                          .rule = "banned_std"},
                               2),
                          Pair(FindingKey{.file = "dcfs/b.cc",
                                          .function = "operator|",
                                          .rule = "misc-a"},
                               1)));
}

TEST(ParseAllowlistTest, RefusesALineOfAnotherFormAndARepeatedOne) {
  EXPECT_THAT(ParseAllowlist("dcfs/a.cc|F|misc-a\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(
      ParseAllowlist("dcfs/a.cc|F|misc-a|1\ndcfs/a.cc|F|misc-a|1\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("listed twice")));
}

TEST(AllowlistProblemsTest, AsManyAsListedIsNone) {
  EXPECT_THAT(Compare("dcfs/a.cc|F|misc-a|2\n", "dcfs/a.cc|F|misc-a|2\n"),
              IsEmpty());
}

TEST(AllowlistProblemsTest, OneMoreIsNewWithTheRulesAdvice) {
  EXPECT_THAT(
      Compare("dcfs/a.cc|F|misc-a|3\n", "dcfs/a.cc|F|misc-a|2\n"),
      ElementsAre(
          "new: dcfs/a.cc|F|misc-a|3 (2 known) -- fix it; do not add it to "
          "tools/style_checks_allow.txt; fix: change the code so the check "
          "is satisfied; only where it cannot, NOLINT(misc-a) with the "
          "reason beside it; see .clang-tidy and "
          "docs/rules/style/structural-style-checks.md"));
  EXPECT_THAT(
      Compare("dcfs/a.cc|F|flags_outside_main|1\n", ""),
      ElementsAre(
          "new: dcfs/a.cc|F|flags_outside_main|1 (0 known) -- fix it; do not "
          "add it to tools/style_checks_allow.txt; fix: define and read "
          "flags only in the source file of a program's main, and pass the "
          "value down as a parameter; see "
          "docs/rules/style/flags-in-main-only.md"));
  EXPECT_THAT(Compare("dcfs/a.cc|F|cppcoreguidelines-macro-usage|1\n", ""),
              ElementsAre(HasSubstr("use no new macro: one needs russ's "
                                    "approval")));
}

TEST(AllowlistProblemsTest, AListMayHaveAWayOutOfItsOwn) {
  EXPECT_THAT(Compare("dcfs/a.cc|F|misc-a|1\n", "",
                      {.path = "the.txt", .fix = "sort it, or add to"}),
              ElementsAre("new: dcfs/a.cc|F|misc-a|1 (0 known) -- sort it, or "
                          "add to the.txt"));
}

TEST(AllowlistProblemsTest, OneFewerIsStale) {
  EXPECT_THAT(
      Compare("dcfs/a.cc|F|misc-a|1\n", "dcfs/a.cc|F|misc-a|2\n"),
      ElementsAre("stale: dcfs/a.cc|F|misc-a|2 now has 1: lower or delete the "
                  "line in tools/style_checks_allow.txt (the list only "
                  "shrinks)"));
  EXPECT_THAT(Compare("", "dcfs/a.cc|F|misc-a|2\n"),
              ElementsAre(StartsWith("stale: ")));
}

TEST(AllowlistProblemsTest, AHeadersLineMayBeSpared) {
  EXPECT_THAT(
      Compare("", "dcfs/a.h|F|misc-a|2\n", kWords, StaleLines::kSourcesOnly),
      IsEmpty());
  EXPECT_THAT(
      Compare("", "dcfs/a.cc|F|misc-a|2\n", kWords, StaleLines::kSourcesOnly),
      ElementsAre(StartsWith("stale: ")));
}

constexpr std::string_view kRow =
    "dcfs/a.cc|Open|readability-function-cognitive-complexity|";

std::string Complexity(std::string_view value) {
  return absl::StrCat(kRow, value, "\n");
}

TEST(ComplexityTest, TheListedValuePasses) {
  EXPECT_THAT(Compare(Complexity("73"), Complexity("73")), IsEmpty());
}

TEST(ComplexityTest, AHigherOneIsRefusedWithBothNumbers) {
  EXPECT_THAT(
      Compare(Complexity("80"), Complexity("73")),
      ElementsAre("raised: dcfs/a.cc|Open|"
                  "readability-function-cognitive-complexity has cognitive "
                  "complexity 80, the row says 73; fix: break the function up "
                  "until it is at most 15, do not raise the row; see "
                  "docs/rules/style/function-shape-mechanized.md"));
}

TEST(ComplexityTest, ALowerOneIsStaleWithTheLineToWrite) {
  EXPECT_THAT(Compare(Complexity("60"), Complexity("73")),
              ElementsAre(absl::StrCat(
                  "stale: ", kRow, "73 is now 60: write `", kRow,
                  "60` in tools/style_checks_allow.txt (the list only "
                  "shrinks)")));
}

TEST(ComplexityTest, AFunctionBelowTheThresholdLeavesItsRowStale) {
  EXPECT_THAT(
      Compare("", Complexity("73")),
      ElementsAre(AllOf(StartsWith("stale: "), HasSubstr("delete the row"))));
}

TEST(ComplexityTest, AHeadersRowMayBeSpared) {
  constexpr std::string_view kHeaderRow =
      "dcfs/a.h|F|readability-function-cognitive-complexity|";
  std::string rows = absl::StrCat(kHeaderRow, "73\n", kHeaderRow, "20\n");
  EXPECT_THAT(Compare(absl::StrCat(kHeaderRow, "70\n"), rows, kWords,
                      StaleLines::kSourcesOnly),
              IsEmpty());
}

TEST(ComplexityTest, FunctionsOfOneNameHaveARowEach) {
  std::string rows = absl::StrCat(Complexity("73"), Complexity("20"));
  EXPECT_THAT(Compare(absl::StrCat(Complexity("20"), Complexity("73")), rows),
              IsEmpty());
  EXPECT_THAT(Compare(absl::StrCat(Complexity("20"), Complexity("75")), rows),
              ElementsAre(HasSubstr("complexity 75, the row says 73")));
  EXPECT_THAT(Compare(absl::StrCat(Complexity("73"), Complexity("30")),
                      Complexity("73")),
              ElementsAre(AllOf(StartsWith("new: "), HasSubstr("|30 --"))));
}

TEST(ComplexityTest, ANewFunctionOverTheThresholdIsRefused) {
  EXPECT_THAT(
      Compare(Complexity("16"), ""),
      ElementsAre(absl::StrCat(
          "new: ", kRow,
          "16 -- the function is over the threshold of 15 and has no row; "
          "fix: break it up, do not add it to tools/style_checks_allow.txt; "
          "see docs/rules/style/function-shape-mechanized.md")));
}

StyleFinding FindingAt(std::string_view file, int line, std::string_view rule,
                       std::string_view message) {
  return {.file = std::string(file),
          .line = line,
          .column = 1,
          .rule = std::string(rule),
          .message = std::string(message)};
}

// The function F of dcfs/a.cc begins on kLineOfF and has kLinesOfF lines.
constexpr int kLineOfF = 3;
constexpr int kLinesOfF = 7;

TEST(TallyFindingsTest, KeysByFunctionAndNeverByLine) {
  std::vector<StyleFinding> findings = {
      FindingAt("dcfs/a.cc", kLineOfF, "misc-a", ""),
      FindingAt("dcfs/a.cc", kLineOfF + 1, "misc-a", ""),
      FindingAt("dcfs/a.cc", kLineOfF + kLinesOfF, "misc-a", ""),
      FindingAt("dcfs/a.cc", kLineOfF, kComplexityRule,
                "function 'F' has cognitive complexity of 21 (threshold 15)")};
  Allowlist tally = TallyFindings(
      findings,
      {{"dcfs/a.cc",
        {{.first = kLineOfF, .last = kLineOfF + kLinesOfF - 1, .name = "F"}}}});
  EXPECT_THAT(tally.counts,
              ElementsAre(Pair(FindingKey{.file = "dcfs/a.cc",
                                          .function = std::string(kFileScope),
                                          .rule = "misc-a"},
                               1),
                          Pair(FindingKey{.file = "dcfs/a.cc",
                                          .function = "F",
                                          .rule = "misc-a"},
                               2)));
  EXPECT_THAT(tally.complexities, ElementsAre(Pair(_, ElementsAre(21))));
}

TEST(TallyFindingsTest, KeysAWalkByItsTableAndOnlyInTheProduct) {
  std::vector<StyleFinding> findings = {
      FindingAt("dcfs/a.cc", kLineOfF, kUnorderedRule, "files_"),
      FindingAt("tools/b.cc", kLineOfF, kUnorderedRule, "seen")};
  Allowlist tally = TallyFindings(findings, {});
  EXPECT_THAT(tally.counts,
              ElementsAre(Pair(FindingKey{.file = "dcfs/a.cc",
                                          .function = "<file scope>(files_)",
                                          .rule = std::string(kUnorderedRule)},
                               1)));
}

TEST(TallyFindingsTest, AComplexityWithNoNumberHasNoRowToFit) {
  Allowlist tally =
      TallyFindings(std::vector<StyleFinding>{FindingAt(
                        "dcfs/a.cc", kLineOfF, kComplexityRule, "too complex")},
                    {});
  EXPECT_THAT(tally.complexities, ElementsAre(Pair(_, ElementsAre(0))));
  EXPECT_THAT(AllowlistProblems(tally, {}, kWords, StaleLines::kAll),
              ElementsAre(StartsWith("new: ")));
}

TEST(FilteredTest, KeepsOfBothKinds) {
  ASSERT_OK_AND_ASSIGN(
      Allowlist list,
      ParseAllowlist(absl::StrCat("dcfs/a.cc|F|misc-a|1\n", Complexity("73"),
                                  "dcfs/b.cc|F|misc-a|1\ndcfs/b.cc|F|",
                                  kComplexityRule, "|20\n")));
  Allowlist kept = Filtered(
      list, [](const FindingKey &key) { return key.file == "dcfs/b.cc"; });
  auto of_b = Pair(Field(&FindingKey::file, "dcfs/b.cc"), _);
  EXPECT_THAT(kept.counts, ElementsAre(of_b));
  EXPECT_THAT(kept.complexities, ElementsAre(of_b));
}

}  // namespace
}  // namespace dcfs
