// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The coverage gate over canned reports (tools/coverage_gate_fixtures/)
// against a canned baseline (lines 80.00, branches 50.00).
#include "tools/coverage_gate.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::StartsWith;

constexpr std::string_view kBaseline = "lines 80.00\nbranches 50.00\n";

absl::StatusOr<std::string> Fixture(std::string_view name) {
  return ScriptReadFile(absl::StrCat("tools/coverage_gate_fixtures/", name));
}

absl::StatusOr<CoverageVerdict> Judge(std::string_view fixture) {
  ASSIGN_OR_RETURN(std::string lcov, Fixture(fixture));
  ASSIGN_OR_RETURN(std::string baseline, Fixture("baseline.txt"));
  return JudgeCoverage(lcov, baseline);
}

TEST(CoverageGateTest, LinesBelowTheBaselineFail) {
  ASSERT_OK_AND_ASSIGN(CoverageVerdict verdict, Judge("below.lcov"));
  EXPECT_FALSE(verdict.passed);
  EXPECT_THAT(
      verdict.failure,
      AllOf(HasSubstr("fell below the baseline"),
            HasSubstr("lines 79.90 (baseline 80.00)"),
            HasSubstr("; fix: cover the change with tests; the baseline is "
                      "never lowered, see docs/rules/style/"
                      "never-lower-coverage.md")));
}

TEST(CoverageGateTest, BranchesBelowTheBaselineFail) {
  ASSERT_OK_AND_ASSIGN(CoverageVerdict verdict, Judge("below_branches.lcov"));
  EXPECT_FALSE(verdict.passed);
  EXPECT_THAT(verdict.failure, HasSubstr("branches 49.90 (baseline 50.00)"));
}

// The whole output: tools/badges/badge_json.cc reads the first line. Headers
// count nowhere, bench/ and tools/ are not gated.
TEST(CoverageGateTest, TheBaselineItselfPasses) {
  ASSERT_OK_AND_ASSIGN(CoverageVerdict verdict, Judge("equal.lcov"));
  EXPECT_TRUE(verdict.passed);
  EXPECT_EQ(verdict.report,
            "coverage_gate.sh: dcfs: lines 8000/10000 = 80.00%, "
            "branches 5000/10000 = 50.00%\n"
            "coverage_gate.sh: bench: lines 1/100 = 1.00%, "
            "branches 0/10 = 0.00% (reported, not gated)\n"
            "coverage_gate.sh: tools: lines 2/100 = 2.00%, "
            "branches 0/10 = 0.00% (reported, not gated)\n"
            "coverage_gate.sh: ok: lines 80.00 (baseline 80.00), "
            "branches 50.00 (baseline 50.00)\n");
  EXPECT_THAT(verdict.failure, IsEmpty());
  EXPECT_THAT(verdict.note, IsEmpty());
}

TEST(CoverageGateTest, ARiseWithinTheToleranceHasNoNote) {
  ASSERT_OK_AND_ASSIGN(CoverageVerdict verdict, Judge("within_tolerance.lcov"));
  EXPECT_TRUE(verdict.passed);
  EXPECT_THAT(verdict.report, HasSubstr("ok: lines 80.05"));
  EXPECT_THAT(verdict.note, IsEmpty());
}

TEST(CoverageGateTest, ARiseOfTheLinesPassesWithANote) {
  ASSERT_OK_AND_ASSIGN(CoverageVerdict verdict, Judge("above_lines.lcov"));
  EXPECT_TRUE(verdict.passed);
  EXPECT_THAT(
      verdict.note,
      AllOf(StartsWith("coverage_gate.sh: NOTE: coverage rose"),
            EndsWith("raise dcfs/coverage_baseline.txt to 80.10 / 50.00\n")));
  EXPECT_THAT(verdict.report, HasSubstr(verdict.note));
}

TEST(CoverageGateTest, ARiseOfTheBranchesPassesWithANote) {
  ASSERT_OK_AND_ASSIGN(CoverageVerdict verdict, Judge("above_branches.lcov"));
  EXPECT_TRUE(verdict.passed);
  EXPECT_THAT(verdict.note,
              HasSubstr("coverage_baseline.txt to 80.00 / 50.10"));
}

// 2411/3000 is 80.3667 and 1505/3000 is 50.1667. The value that the run prints
// is the one the note names, so the run's citation (`Coverage-run:`) and the
// raise are one number: rounded, never truncated.
TEST(CoverageGateTest, TheNoteNamesTheValuesThatTheRunPrints) {
  ASSERT_OK_AND_ASSIGN(CoverageVerdict verdict, Judge("above_thirds.lcov"));
  EXPECT_TRUE(verdict.passed);
  EXPECT_THAT(verdict.report,
              AllOf(HasSubstr("ok: lines 80.37 (baseline 80.00), "
                              "branches 50.17"),
                    HasSubstr("baseline.txt to 80.37 / 50.17"),
                    Not(HasSubstr("80.36")), Not(HasSubstr("50.16"))));
}

// 5010 of 10000 branches is a rise, and 5010 of 10030 is none.
// No proof, and none tried: the gate reads whole reports, and crux copies no
// text whose length may be any.
TEST(CoverageGateTest, ARiseByBranchesThatAreLeftOutIsNone) {
  ASSERT_OK_AND_ASSIGN(std::string lcov, Fixture("above_branches.lcov"));
  ASSERT_OK_AND_ASSIGN(std::string baseline, Fixture("baseline.txt"));
  constexpr uint64_t kLeftOut = 30;  // chosen: enough to take the rise back
  ASSERT_OK_AND_ASSIGN(CoverageVerdict verdict,
                       JudgeCoverage(lcov, baseline, kLeftOut));
  EXPECT_TRUE(verdict.passed);
  EXPECT_THAT(verdict.report, HasSubstr("ok: lines 80.00 (baseline 80.00), "
                                        "branches 50.10"));
  EXPECT_THAT(verdict.note, IsEmpty());
}

TEST(CoverageGateTest, ADropFailsAndTheNoteOfTheRiseStays) {
  ASSERT_OK_AND_ASSIGN(CoverageVerdict verdict,
                       Judge("above_both_low_one.lcov"));
  EXPECT_FALSE(verdict.passed);
  EXPECT_THAT(verdict.failure, HasSubstr("fell below the baseline"));
  EXPECT_THAT(verdict.report,
              HasSubstr("raise dcfs/coverage_baseline.txt to 80.20 / 50.00"));
  EXPECT_THAT(verdict.report, Not(HasSubstr("ok:")));
}

// 2^32-1 is llvm-cov's reading of a negative difference of two counters
// (docs/coverage.md).
TEST(CoverageGateTest, ACounterUnderflowFailsByName) {
  ASSERT_OK_AND_ASSIGN(CoverageVerdict verdict, Judge("artifact_count.lcov"));
  EXPECT_FALSE(verdict.passed);
  EXPECT_THAT(verdict.failure,
              HasSubstr("dcfs/a.cc:863 branch 1.2 count 4294967295\n"));
}

// The 2,454,216,170 comparisons of the kernel's analysis, which was here before
// it was fusewire's, are a count.
TEST(CoverageGateTest, ALargeRealCountPasses) {
  ASSERT_OK_AND_ASSIGN(CoverageVerdict verdict, Judge("large_count.lcov"));
  EXPECT_TRUE(verdict.passed);
}

// The bound itself: 3 * 2^30 is an artifact, one less is a count.
TEST(CoverageGateTest, TheFirstArtifactIsThreeTimesTwoToTheThirtieth) {
  ASSERT_OK_AND_ASSIGN(std::string lcov, Fixture("artifact_count.lcov"));
  ASSERT_OK_AND_ASSIGN(
      CoverageVerdict below,
      JudgeCoverage(absl::StrReplaceAll(lcov, {{"4294967295", "3221225471"}}),
                    kBaseline));
  EXPECT_TRUE(below.passed);
  ASSERT_OK_AND_ASSIGN(
      CoverageVerdict at,
      JudgeCoverage(absl::StrReplaceAll(lcov, {{"4294967295", "3221225472"}}),
                    kBaseline));
  EXPECT_FALSE(at.passed);
}

// dcfs/*_test.cc and dcfs/testonly/ are not code under measure.
TEST(CoverageGateTest, TestsOwnSourcesDoNotCount) {
  ASSERT_OK_AND_ASSIGN(CoverageVerdict verdict, Judge("test_sources.lcov"));
  EXPECT_TRUE(verdict.passed);
  EXPECT_THAT(verdict.report, HasSubstr("ok: lines 80.00"));
}

TEST(CoverageGateTest, AReportWithoutDcfsFails) {
  ASSERT_OK_AND_ASSIGN(
      CoverageVerdict verdict,
      JudgeCoverage("SF:tools/a.cc\nLH:1\nLF:1\nend_of_record\n", kBaseline));
  EXPECT_FALSE(verdict.passed);
  EXPECT_THAT(verdict.failure, HasSubstr("no dcfs/*.cc line"));
}

TEST(CoverageGateTest, ABaselineWithoutAValueIsAnError) {
  ASSERT_OK_AND_ASSIGN(std::string lcov, Fixture("equal.lcov"));
  EXPECT_THAT(JudgeCoverage(lcov, "lines 80.00\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no 'branches' value")));
  EXPECT_THAT(JudgeCoverage(lcov, "branches 50.00\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no 'lines' value")));
  EXPECT_THAT(JudgeCoverage(lcov, "lines x\nbranches 50.00\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("'x' is not a percentage")));
  EXPECT_THAT(JudgeCoverage(lcov, "lines nan\nbranches 50.00\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("'nan' is not a percentage")));
  EXPECT_THAT(JudgeCoverage(lcov, "lines 80.00 x\nbranches 50.00\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no 'lines' value")));
}

TEST(CoverageGateTest, ACountThatIsNoNumberIsAnError) {
  EXPECT_THAT(
      JudgeCoverage("SF:dcfs/a.cc\nLH:\nLF:1\nend_of_record\n", kBaseline),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("'LH:'")));
  EXPECT_THAT(
      JudgeCoverage("SF:dcfs/a.cc\nBRDA:1,0,0,x\nend_of_record\n", kBaseline),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("'BRDA:1,0,0,x'")));
}

TEST(CoverageGateTest, ABranchWithoutItsFourFieldsIsAnError) {
  for (std::string_view branch : {"BRDA:1,0,0", "BRDA:1,0,0,5,6"}) {
    EXPECT_THAT(
        JudgeCoverage(absl::StrCat("SF:dcfs/a.cc\n", branch,
                                   "\nLH:1\nLF:1\nend_of_record\n"),
                      kBaseline),
        StatusIs(absl::StatusCode::kInvalidArgument,
                 HasSubstr(absl::StrCat("'", branch, "', which is no"))));
  }
}

// `-` is lcov's count of a branch whose line never ran (geninfo(1)).
TEST(CoverageGateTest, ABranchWhoseLineNeverRanIsNoArtifact) {
  constexpr std::string_view kNeverRan =
      "SF:dcfs/a.cc\nBRDA:1,0,0,-\nBRF:2\nBRH:1\nLF:10\nLH:8\n"
      "end_of_record\n";
  ASSERT_OK_AND_ASSIGN(CoverageVerdict verdict,
                       JudgeCoverage(kNeverRan, kBaseline));
  EXPECT_TRUE(verdict.passed) << verdict.failure;
}

TEST(CoverageGateTest, ARecordThatLacksATotalIsAnError) {
  for (std::string_view totals :
       {"LH:1\n", "LF:1\n", "LH:1\nLF:1\nBRH:1\n", "LH:1\nLF:1\nBRF:1\n"}) {
    EXPECT_THAT(
        JudgeCoverage(absl::StrCat("SF:dcfs/a.cc\n", totals, "end_of_record\n"),
                      kBaseline),
        StatusIs(absl::StatusCode::kInvalidArgument,
                 HasSubstr("the report's record of dcfs/a.cc lacks a total")))
        << totals;
  }
}

TEST(CoverageGateTest, AFileWithoutBranchesHasNoTotalsOfThem) {
  ASSERT_OK_AND_ASSIGN(std::string lcov, Fixture("equal.lcov"));
  ASSERT_OK_AND_ASSIGN(
      CoverageVerdict verdict,
      JudgeCoverage(
          absl::StrCat(lcov, "SF:dcfs/b.cc\nLH:4\nLF:5\nend_of_record\n"),
          kBaseline));
  EXPECT_TRUE(verdict.passed);
  EXPECT_THAT(verdict.report, HasSubstr("dcfs: lines 8004/10005"));
}

TEST(CoverageGateTest, ARecordThatIsCutOffIsAnError) {
  constexpr std::string_view kCutOff = "SF:dcfs/a.cc\nLH:0\nLF:100\n";
  constexpr std::string_view kWhole =
      "SF:dcfs/b.cc\nLH:1\nLF:1\nend_of_record\n";
  for (const std::string &lcov :
       {std::string(kCutOff), absl::StrCat(kCutOff, kWhole)}) {
    EXPECT_THAT(JudgeCoverage(lcov, kBaseline),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("record of dcfs/a.cc has no end")))
        << lcov;
  }
}

// The command: what it prints, where it writes, and its exit codes.
class CoverageGateToolTest : public ::testing::Test {
 protected:
  static absl::StatusOr<ScriptOutcome> Run(
      const std::vector<std::string> &args) {
    return RunScript(ScriptPathFromEnv("COVERAGE_GATE_TOOL"), args,
                     {.capture = ScriptCapture::kOutput});
  }

  static std::string Lcov(std::string_view fixture) {
    return absl::StrCat("tools/coverage_gate_fixtures/", fixture);
  }

  const std::string baseline_ = "tools/coverage_gate_fixtures/baseline.txt";
};

TEST_F(CoverageGateToolTest, AppendsTheNoteOfARiseToTheSummary) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("rise"));
  std::string summary = absl::StrCat(directory, "/summary");
  ASSERT_THAT(ScriptWriteFile(summary, "before\n"), IsOk());
  ASSERT_OK_AND_ASSIGN(
      ScriptOutcome outcome,
      Run({Lcov("above_lines.lcov"), baseline_, std::string(summary)}));
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
  EXPECT_THAT(outcome.output, HasSubstr("ok: lines 80.10"));
  ASSERT_OK_AND_ASSIGN(std::string written, ScriptReadFile(summary));
  EXPECT_THAT(written,
              AllOf(StartsWith("before\n"), EndsWith("to 80.10 / 50.00\n")));
}

TEST_F(CoverageGateToolTest, WritesNoSummaryWithoutANote) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("equal"));
  std::string summary = absl::StrCat(directory, "/summary");
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome,
                       Run({Lcov("equal.lcov"), baseline_, summary}));
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
  EXPECT_THAT(ScriptReadFile(summary), StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(CoverageGateToolTest, ReportsAFallWithItsOwnExitCode) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome,
                       Run({Lcov("below.lcov"), baseline_}));
  EXPECT_EQ(outcome.exit_code, 1);
  EXPECT_THAT(outcome.output, HasSubstr("fell below the baseline"));
}

TEST_F(CoverageGateToolTest, GivesNoVerdictWithoutItsFiles) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome absent,
                       Run({Lcov("absent.lcov"), baseline_}));
  EXPECT_EQ(absent.exit_code, 2) << absent.output;
  ASSERT_OK_AND_ASSIGN(ScriptOutcome unnamed, Run({Lcov("equal.lcov")}));
  EXPECT_EQ(unnamed.exit_code, 2) << unnamed.output;
  EXPECT_THAT(unnamed.output, HasSubstr("usage:"));
  ASSERT_OK_AND_ASSIGN(ScriptOutcome stray, Run({Lcov("equal.lcov"), baseline_,
                                                 "summary", "stray"}));
  EXPECT_EQ(stray.exit_code, 2) << stray.output;
  ASSERT_OK_AND_ASSIGN(
      ScriptOutcome no_baseline,
      Run({Lcov("equal.lcov"), "tools/coverage_gate_fixtures/no"}));
  EXPECT_EQ(no_baseline.exit_code, 2) << no_baseline.output;
}

// /dev/full opens and refuses every write.
TEST_F(CoverageGateToolTest, GivesNoVerdictIfTheSummaryIsNotWritten) {
  for (std::string_view summary : {"no/such/directory/summary", "/dev/full"}) {
    ASSERT_OK_AND_ASSIGN(
        ScriptOutcome outcome,
        Run({Lcov("above_lines.lcov"), baseline_, std::string(summary)}));
    EXPECT_EQ(outcome.exit_code, 2) << outcome.output;
    EXPECT_THAT(outcome.output, HasSubstr(summary));
  }
}

}  // namespace
}  // namespace dcfs
