// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/report.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/test_mutants.h"

// NOLINTBEGIN(cppcoreguidelines-avoid-magic-numbers): the lines and
// counts that the expected texts beside them have.
namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

MutantResult Result(MutantStatus status, std::string operator_name, int line,
                    std::string function = "f") {
  return {.planned = TestMutant({.function = std::move(function),
                                 .line = line,
                                 .operator_name = std::move(operator_name),
                                 .before = "a < b",
                                 .after = "a <= b"}),
          .status = status,
          .seconds = status == MutantStatus::kSuppressed ? 0.0 : 60.0};
}

std::vector<MutantResult> SixResults() {
  return {Result(MutantStatus::kKilled, "relational", 1),
          Result(MutantStatus::kSurvived, "relational", 2),
          Result(MutantStatus::kSurvived, "relational", 3, "g"),
          Result(MutantStatus::kInvalid, "constant", 4),
          Result(MutantStatus::kKilled, "constant", 5),
          Result(MutantStatus::kSuppressed, "constant", 6)};
}

TEST(SummaryTableTest, CountsByOperatorAndByHour) {
  EXPECT_EQ(SummaryTable(SixResults(), std::nullopt, {.budget = 4}),
            "| operator | killed | survived | invalid | suppressed | error | "
            "flaky | total |\n"
            "|---|---:|---:|---:|---:|---:|---:|---:|\n"
            "| constant | 1 | 0 | 1 | 1 | 0 | 0 | 3 |\n"
            "| relational | 1 | 2 | 0 | 0 | 0 | 0 | 3 |\n"
            "| **all** | 2 | 2 | 1 | 1 | 0 | 0 | 6 |\n"
            "\n"
            // The suppressed one did not run.
            "5 mutants ran in 300s: 60.0 mutants per hour; 4 not run (over "
            "the budget)");
}

TEST(SummaryTableTest, TakesTheTimeOfTheRun) {
  EXPECT_THAT(SummaryTable(SixResults(), 600, {.time = 1, .disk = 2}),
              EndsWith("5 mutants ran in 600s: 30.0 mutants per hour; 1 not "
                       "run (time budget); 2 not run (disk nearly full)"));
  EXPECT_THAT(SummaryTable({}), EndsWith("0 mutants ran in 0s: 0.0 mutants "
                                         "per hour"));
}

TEST(SurvivorLinesTest, GroupsByFunctionWithTheTokensThatDiffer) {
  EXPECT_THAT(
      SurvivorLines(SixResults()),
      ElementsAre("== dcfs/a.cc f: 1 survivor",
                  "SURVIVOR dcfs/a.cc:2 in f: relational: `<` -> `<=`",
                  "== dcfs/a.cc g: 1 survivor",
                  "SURVIVOR dcfs/a.cc:3 in g: relational: `<` -> `<=`"));
}

TEST(SurvivorLinesTest, NamesWhatIsNoVerdict) {
  MutantResult invalid = Result(MutantStatus::kInvalid, "negate", 1);
  invalid.planned.language = MutantLanguage::kTla;
  invalid.detail = "Error: no";
  MutantResult flaky = Result(MutantStatus::kFlaky, "negate", 2);
  flaky.planned.id = 7;
  flaky.killer = "//t:x";
  MutantResult error = Result(MutantStatus::kError, "negate", 3);
  error.planned.id = 8;
  error.tail = "one\ntwo";
  std::vector<MutantResult> results = {invalid, flaky, error};
  EXPECT_THAT(SurvivorLines(results),
              ElementsAre("INVALID dcfs/a.cc:1 in f: negate: Error: no",
                          "FLAKY mutant 7 dcfs/a.cc:2 in f: //t:x failed once "
                          "and passed on a rerun",
                          "ERROR mutant 8 dcfs/a.cc:3: one two"));
}

MutantResult DropBranch(MutantStatus status, int line) {
  return {
      .planned = TestDropBranch(line), .status = status, .outside_ran = true};
}

MutantResult KilledBy(int line, TestKind kind, std::string test) {
  MutantResult result = DropBranch(MutantStatus::kKilled, line);
  result.killer_kind = kind;
  result.killer = std::move(test);
  return result;
}

TEST(WhoNoticesLinesTest, SaysItInThreeLists) {
  std::vector<MutantResult> results = {
      DropBranch(MutantStatus::kSurvived, 1),
      KilledBy(2, TestKind::kInside, "//t:a"),
      KilledBy(3, TestKind::kOutside, "//t:guest"),
      KilledBy(4, TestKind::kUnknown, "//t:x"),
      Result(MutantStatus::kSurvived, "negate", 9)};
  results[1].killers = std::vector<std::string>{"//t:a", "//t:b"};
  EXPECT_THAT(
      WhoNoticesLines(results),
      ElementsAre("== nobody notices (1) (which tests ran is not recorded)",
                  "  f.cc:1 in F: drop-branch never if: `a < b`",
                  "== only tests that link the library notice (1)",
                  "  f.cc:2 in F: drop-branch never if: `a < b`: 2 tests",
                  "== tests of the finished daemon notice (1)",
                  "  f.cc:3 in F: drop-branch never if: `a < b`: //t:guest",
                  "== killed, kind unknown (1)",
                  "  f.cc:4 in F: drop-branch never if: `a < b`"));
  EXPECT_THAT(WhoNoticesLines(SixResults()), IsEmpty());
}

TEST(WhoNoticesLinesTest, SaysWhenAKillIsNotCounted) {
  std::vector<MutantResult> results = {KilledBy(3, TestKind::kInside, "//t:x")};
  results[0].outside_ran = false;
  results[0].outside_unknown = true;
  EXPECT_THAT(
      WhoNoticesLines(results),
      ElementsAre("== nobody notices (0)",
                  "== only tests that link the library notice (1); no outside "
                  "test was run",
                  AllOf(HasSubstr("killed by //t:x; not counted"),
                        HasSubstr("outside tests not known to pass")),
                  "== tests of the finished daemon notice (0)"));
}

// Which tests ran differs from library to library.
TEST(WhoNoticesLinesTest, HasAHeadingForEachSetOfTests) {
  auto survivor = [](int line, int inside, int outside) {
    MutantResult result = DropBranch(MutantStatus::kSurvived, line);
    result.tests_run = TestsRun{.inside = inside,
                                .outside = outside,
                                .outside_small = 207,
                                .medium = 91,
                                .large = 2,
                                .enormous = 45};
    return result;
  };
  std::vector<MutantResult> results = {survivor(1, 30, 207), survivor(2, 4, 0),
                                       survivor(3, 30, 207)};
  std::vector<std::string> lines = WhoNoticesLines(results);
  lines.resize(5);
  EXPECT_THAT(
      lines,
      ElementsAre(
          AllOf(HasSubstr("nobody notices (2)"),
                HasSubstr("30 of them linking the library), and the 207 small "
                          "tests of //test that run a daemon"),
                HasSubstr("91 medium, 2 large and 45 enormous")),
          HasSubstr("f.cc:1"), HasSubstr("f.cc:3"),
          AllOf(HasSubstr("nobody notices (1)"),
                HasSubstr("4 of them linking the library), and no test"),
                HasSubstr("207 small ones"), HasSubstr("--outside_tests")),
          HasSubstr("f.cc:2")));
}

TEST(MutationReportTest, HasTheTableAndTheSurvivors) {
  std::string report = MutationReport({.results = SixResults()});
  EXPECT_THAT(report,
              AllOf(HasSubstr("| **all** | 2 | 2 | 1 | 1 | 0 | 0 | 6 |"),
                    HasSubstr("## Survivors by function (2)"),
                    Not(HasSubstr("incomplete")), Not(HasSubstr("Who")),
                    Not(HasSubstr("not mutated"))));
}

TEST(MutationReportTest, SaysWhatIsMissing) {
  std::vector<MutantResult> results = {DropBranch(MutantStatus::kSurvived, 1)};
  std::vector<std::string> problems = {"cpp shard 2 of 2 never started"};
  std::vector<std::string> left_out = {"dcfs/stray.cc: no rule owns it"};
  EXPECT_THAT(
      MutationReport(
          {.results = results,
           .problems = problems,
           .files_left_out = left_out,
           .skipped = {{"arid function: a", 3}, {"if constexpr", 2}}}),
      AllOf(HasSubstr("## Who notices\n"),
            HasSubstr("## Files not mutated (1)\n\n```\ndcfs/stray.cc: no "
                      "rule owns it\n```\n"),
            HasSubstr("## 5 branches not mutated\n\n```\n3: arid function: a\n"
                      "2: if constexpr\n```\n"),
            EndsWith("the run is incomplete\n\n- cpp shard 2 of 2 never "
                     "started\n")));
}

}  // namespace
}  // namespace dcfs
// NOLINTEND(cppcoreguidelines-avoid-magic-numbers)
