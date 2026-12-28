// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The command `run --reach` on mutants of drop-branch. The fake Bazel fails a
// test if the tree has KILL and its label, unless the tree has HIDES.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/command_harness.h"
#include "tools/mutation/confirm.h"
#include "tools/mutation/killers.h"
#include "tools/mutation/mutant.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/mutate_commands.h"
#include "tools/mutation/program_host.h"
#include "tools/mutation/reach.h"
#include "tools/mutation/run_limits.h"
#include "tools/mutation/test_mutants.h"

// NOLINTBEGIN(cppcoreguidelines-avoid-magic-numbers): the lines that the
// mutants of a test are on, and their places.
namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;

constexpr std::string_view kInside = "//dcfs:unit_test";
constexpr std::string_view kOtherInside = "//dcfs:other_test";
constexpr std::string_view kGuest1 = "//test:g1";
constexpr std::string_view kGuest2 = "//test:g2";

constexpr size_t kSourceLines = 8;

// `int vN = VN;` on each line, from 1.
std::string Source() {
  std::string source;
  for (size_t line = 1; line <= kSourceLines; ++line) {
    absl::StrAppend(&source, "int v", line, " = V", line, ";\n");
  }
  return source;
}

ProgramOutcome AnswerQuery(std::string_view command) {
  if (absl::StrContains(command, "kind(cc_binary")) {
    return {.output = "//dcfs:main\n"};
  }
  if (absl::StrContains(command,
                        "attr(size, small, rdeps(//dcfs/... + //test/...,")) {
    return {.output = absl::StrCat(kGuest1, "\n", kGuest2, "\n")};
  }
  if (absl::StrContains(command, "attr(size, small, tests(//dcfs/...)")) {
    return {.output = absl::StrCat(kOtherInside, "\n", kInside, "\n")};
  }
  if (!absl::StrContains(command, "--output=graph")) return {};
  std::string graph = "\"//dcfs:main\" -> \"//dcfs:a\"\n";
  for (std::string_view test : {kInside, kOtherInside}) {
    absl::StrAppend(&graph, "\"", test, "\" -> \"//dcfs:a\"\n");
  }
  for (std::string_view test : {kGuest1, kGuest2}) {
    absl::StrAppend(&graph, "\"", test, "\" -> \"//dcfs:main\"\n");
  }
  return {.output = graph};
}

class ReachRunTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::string name =
        ::testing::UnitTest::GetInstance()->current_test_info()->name();
    ASSERT_OK_AND_ASSIGN(
        harness_, CommandHarness::Create(name, {{"dcfs/a.cc", Source()}}));
    harness_->flags().killers = absl::StrCat(kOtherInside, " ", kInside);
    harness_->flags().reach = harness_->PathOf("reach.json");
    harness_->flags().batch = 20;
    harness_->host().Fake("gate", [this](const ProgramRequest &request) {
      return Bazel(request);
    });
  }

  absl::StatusOr<ProgramOutcome> Bazel(const ProgramRequest &request) {
    if (absl::c_contains(request.argv, "query")) {
      return Query(absl::StrJoin(request.argv, " "));
    }
    if (!absl::c_contains(request.argv, "test")) return ProgramOutcome();
    bool keep_going = absl::c_contains(request.argv, "--keep_going");
    std::vector<std::string> tests = request.argv;
    std::erase_if(tests, [](std::string_view argument) {
      return !argument.starts_with("//");
    });
    runs_.push_back(absl::StrCat(absl::StrJoin(tests, " "),
                                 keep_going ? " keep_going" : ""));
    if (keep_going && --batches_left_ < 0) {
      return absl::StatusBuilder(absl::StatusCode::kCancelled)
             << "stopped in a batch";
    }
    ASSIGN_OR_RETURN(std::string text, ReadFileToString(absl::StrCat(
                                           request.directory, "/dcfs/a.cc")));
    if (absl::StrContains(text, "BUILDFAIL")) {
      return ProgramOutcome{.exit_code = 1,
                            .output = "dcfs/a.cc:1:1: error: boom\n"};
    }
    if (absl::StrContains(text, "OTHERFAIL") && keep_going) {
      return ProgramOutcome{.exit_code = 1,
                            .output = "other/b.cc:3:1: error: boom\n"};
    }
    if (absl::StrContains(text, "NAMELESS") && keep_going) {
      return ProgramOutcome{.exit_code = 3, .output = "failed\n"};
    }
    return RunTests(tests, text,
                    absl::c_contains(request.argv, "--nocache_test_results"));
  }

  ProgramOutcome Query(std::string_view command) const {
    bool outside = absl::StrContains(
        command, "attr(size, small, rdeps(//dcfs/... + //test/...,");
    if (outside && !has_guests_) return {};
    ProgramOutcome answer = AnswerQuery(command);
    if (has_trace_test_ && absl::StrContains(command, kTraceTest) &&
        absl::StrContains(command, "attr(size, small, tests(//dcfs/...)")) {
      absl::StrAppend(&answer.output, kTraceTest, "\n");
    }
    return answer;
  }

  // Fails the tests that `text` names. `again` is of a run without the cache.
  static ProgramOutcome RunTests(const std::vector<std::string> &tests,
                                 std::string_view text, bool again) {
    ProgramOutcome outcome;
    auto fail = [&outcome](std::string_view test) {
      outcome.exit_code = 3;
      absl::StrAppend(&outcome.output, "FAIL: ", test, " (log)\n");
    };
    bool hides = absl::StrContains(text, "HIDES");
    for (const std::string &test : tests) {
      if (!again && absl::StrContains(text, absl::StrCat("FLAKY:", test))) {
        fail(test);
      }
      if (!hides && absl::StrContains(text, absl::StrCat("KILL:", test))) {
        fail(test);
      }
    }
    return outcome;
  }

  // The tests that saw each side of the condition of a line.
  void Saw(int line, const std::vector<std::string_view> &true_side,
           const std::vector<std::string_view> &false_side) {
    reach_.lines[absl::StrCat("dcfs/a.cc:", line)] = {
        .true_side = Indices(true_side), .false_side = Indices(false_side)};
  }
  std::vector<size_t> Indices(const std::vector<std::string_view> &tests) {
    std::vector<size_t> indices;
    for (std::string_view test : tests) {
      auto known = absl::c_find(reach_.tests, test);
      indices.push_back(static_cast<size_t>(known - reach_.tests.begin()));
      if (known == reach_.tests.end()) reach_.tests.emplace_back(test);
    }
    return indices;
  }

  // The mutant of the condition VN of the line N that makes it always false, or
  // else always true, with a text that decides how the tests end.
  void Add(int line, std::string text, bool never = true) {
    std::string condition = absl::StrCat("V", line);
    PlannedMutant planned = TestMutant(
        {.line = line,
         .operator_name = std::string(kDropBranchName),
         .op = never ? "drop-branch never if" : "drop-branch always if",
         .before = condition,
         .after = std::move(text)});
    planned.mutant.start = Source().find(condition);
    planned.mutant.end = planned.mutant.start + condition.size();
    planned.target = "//dcfs:a";
    planned.id = static_cast<int>(mutants_.size()) + 1;
    mutants_.push_back(std::move(planned));
  }

  absl::StatusOr<int> RunMutants() {
    RETURN_IF_ERROR(harness_->PutMutants(mutants_));
    RETURN_IF_ERROR(
        WriteStringToFile(harness_->flags().reach, ReachJson(reach_)));
    absl::StatusOr<int> code = harness_->Run("run");
    // The usual killers and the outside tests, on the tree without a mutant.
    constexpr ptrdiff_t kBaselineRuns = 2;
    EXPECT_THAT(runs_, SizeIs(::testing::Ge(kBaselineRuns)));
    runs_.erase(runs_.begin(), runs_.begin() + kBaselineRuns);
    ASSIGN_OR_RETURN(results_, harness_->Results());
    return code;
  }

  std::vector<std::string_view> Statuses() const {
    std::vector<std::string_view> names;
    names.reserve(results_.size());
    for (const MutantResult &result : results_) {
      names.push_back(StatusName(result.status));
    }
    return names;
  }

  void ExpectKilled(size_t index, std::string_view killer, TestKind kind) {
    ASSERT_GT(results_.size(), index);
    EXPECT_EQ(results_[index].status, MutantStatus::kKilled);
    EXPECT_EQ(results_[index].killer, killer);
    EXPECT_EQ(results_[index].killer_kind, kind);
  }

  absl_nonnull std::unique_ptr<CommandHarness> harness_;
  ReachTable reach_;
  std::vector<PlannedMutant> mutants_;
  std::vector<MutantResult> results_;
  // The tests of each run, after the baseline.
  std::vector<std::string> runs_;
  // After so many runs of batches the next is cut by a signal.
  int batches_left_ = 1000;
  bool has_guests_ = true;
  bool has_trace_test_ = false;
};

TEST_F(ReachRunTest, TheTestsThatSawTheSideRunFirst) {
  Add(1, absl::StrCat("KILL:", kGuest2));
  Saw(1, {kGuest2, kInside}, {kGuest1});
  EXPECT_THAT(RunMutants(), IsOkAndHolds(0));
  ExpectKilled(0, kGuest2, TestKind::kOutside);
  // Then the test again, to confirm the kill.
  EXPECT_THAT(runs_, ElementsAre(kGuest2, kGuest2));
}

TEST_F(ReachRunTest, AMutantThatIsAlwaysTrueNeedsTheOtherSide) {
  Add(1, absl::StrCat("KILL:", kGuest1), /*never=*/false);
  Saw(1, {kGuest2}, {kGuest1});
  EXPECT_THAT(RunMutants(), IsOkAndHolds(0));
  ExpectKilled(0, kGuest1, TestKind::kOutside);
  EXPECT_EQ(runs_[0], kGuest1);
}

TEST_F(ReachRunTest, ALineWithoutBranchRecordsNeedsThoseThatRanIt) {
  Add(1, absl::StrCat("KILL:", kInside));
  reach_.lines["dcfs/a.cc:1"] = {.ran = Indices({kInside})};
  EXPECT_THAT(RunMutants(), IsOkAndHolds(0));
  EXPECT_EQ(runs_[0], kInside);
}

TEST_F(ReachRunTest, AKillFromInsideStillGetsTheOutsideTests) {
  // g1 saw the side and passes, the unit test kills, and g2 has not run.
  Add(1, absl::StrCat("KILL:", kInside));
  Add(2, absl::StrCat("KILL:", kInside, " KILL:", kGuest2));
  Saw(1, {kGuest1, kInside}, {});
  Saw(2, {kGuest1, kInside}, {});
  EXPECT_THAT(RunMutants(), IsOkAndHolds(0));
  ExpectKilled(0, kInside, TestKind::kInside);
  EXPECT_TRUE(results_[0].outside_ran);
  EXPECT_FALSE(results_[0].outside_unknown);
  EXPECT_EQ(results_[0].outside_confirmed_in, 1);
  ExpectKilled(1, kGuest2, TestKind::kOutside);
}

TEST_F(ReachRunTest, EveryTestJudgesAMutantThatNoneReaches) {
  Add(1, absl::StrCat("KILL:", kOtherInside));
  Saw(1, {}, {kGuest1});
  EXPECT_THAT(RunMutants(), IsOkAndHolds(0));
  ExpectKilled(0, kOtherInside, TestKind::kInside);
  // Until then the log does not call it a survivor.
  EXPECT_THAT(harness_->log(), HasSubstr("never if: unconfirmed ("));
  EXPECT_THAT(harness_->log(), Not(HasSubstr("survived (")));
}

TEST_F(ReachRunTest, AMutantThatAnotherHidesIsNoSurvivor) {
  Add(1, "HIDES");
  Add(2, absl::StrCat("KILL:", kOtherInside));
  Add(3, absl::StrCat("KILL:", kGuest1));
  EXPECT_THAT(RunMutants(), IsOkAndHolds(0));
  EXPECT_THAT(Statuses(), ElementsAre("survived", "killed", "killed"));
  ExpectKilled(1, kOtherInside, TestKind::kInside);
  ExpectKilled(2, kGuest1, TestKind::kOutside);
}

TEST_F(ReachRunTest, ABatchThatFailsIsSplit) {
  harness_->flags().batch = 4;
  Add(1, "ok");
  Add(2, "ok");
  Add(3, "BUILDFAIL");
  Add(4, absl::StrCat("KILL:", kOtherInside));
  EXPECT_THAT(RunMutants(), IsOkAndHolds(0));
  EXPECT_THAT(Statuses(),
              ElementsAre("survived", "survived", "invalid", "killed"));
  ExpectKilled(3, kOtherInside, TestKind::kInside);
}

TEST_F(ReachRunTest, EachMutantRunsAloneAfterABatchThatPasses) {
  for (int line = 1; line <= 4; ++line) Add(line, "ok", /*never=*/false);
  EXPECT_THAT(RunMutants(), IsOkAndHolds(0));
  EXPECT_THAT(Statuses(),
              ElementsAre("survived", "survived", "survived", "survived"));
  std::string outside = absl::StrCat(kGuest1, " ", kGuest2, " keep_going");
  std::string usual = absl::StrCat(kOtherInside, " ", kInside, " keep_going");
  EXPECT_THAT(runs_, ElementsAre(outside, usual, outside, usual, outside, usual,
                                 outside, usual, outside, usual));
}

TEST_F(ReachRunTest, TheTwoMutantsOfAConditionAreInDifferentBatches) {
  Add(1, "ok");
  Add(1, "ok", /*never=*/false);
  EXPECT_THAT(RunMutants(), IsOkAndHolds(0));
  ASSERT_THAT(results_, SizeIs(2));
  EXPECT_EQ(results_[0].outside_confirmed_in, 1);
  EXPECT_EQ(results_[1].outside_confirmed_in, 1);
}

TEST_F(ReachRunTest, AnErrorInTheOutsideTestsLeavesTheKill) {
  Add(1, absl::StrCat("KILL:", kInside, " OTHERFAIL"));
  Saw(1, {kGuest1, kInside}, {});
  EXPECT_THAT(RunMutants(), IsOkAndHolds(0));
  ExpectKilled(0, kInside, TestKind::kInside);
  EXPECT_TRUE(results_[0].outside_unknown);
  EXPECT_THAT(harness_->printed(),
              HasSubstr("outside tests not known to pass"));
}

TEST_F(ReachRunTest, WhatABatchSettlesIsWrittenBeforeTheNext) {
  harness_->flags().batch = 1;
  batches_left_ = 1;
  Add(1, "ok");
  Add(2, "ok");
  EXPECT_THAT(RunMutants(), StatusIs(absl::StatusCode::kCancelled));
  ASSERT_THAT(results_, SizeIs(2));
  EXPECT_EQ(results_[0].outside_confirmed_in, 1);
  EXPECT_EQ(results_[1].outside_confirmed_in, std::nullopt);
}

TEST_F(ReachRunTest, TheTimeBudgetEndsTheBatchesToo) {
  harness_->flags().batch = 1;
  harness_->flags().time_budget = 1;
  harness_->clock = [this] {
    // The budget is over once the first batch has ended.
    return int64_t{batches_left_ < 1000 ? 100 : 0};
  };
  Add(1, "ok");
  Add(2, "ok");
  EXPECT_THAT(RunMutants(), IsOkAndHolds(0));
  // The first has had only the outside tests.
  EXPECT_THAT(Statuses(), ElementsAre("unconfirmed", "unconfirmed"));
  EXPECT_EQ(results_[0].outside_confirmed_in, 1);
  EXPECT_EQ(results_[1].outside_confirmed_in, std::nullopt);
  EXPECT_THAT(harness_->log(), HasSubstr("; 2 not run (time budget)"));
}

TEST_F(ReachRunTest, AFailureInABatchThatDoesNotRepeatTellsNothing) {
  Add(1, absl::StrCat("FLAKY:", kGuest2));
  Add(2, absl::StrCat("KILL:", kInside, " FLAKY:", kGuest2));
  Add(3, "OTHERFAIL");
  Add(4, "NAMELESS");
  Saw(1, {kGuest1}, {});
  Saw(2, {kGuest1, kInside}, {});
  Saw(3, {kGuest1}, {});
  Saw(4, {kGuest1}, {});
  EXPECT_THAT(RunMutants(), IsOkAndHolds(kMutateError));
  EXPECT_THAT(Statuses(), ElementsAre("flaky", "killed", "error", "killed"));
  EXPECT_THAT(results_[1].killer, kInside);
  EXPECT_TRUE(results_[1].outside_unknown);
  EXPECT_THAT(results_[2].tail, HasSubstr("boom"));
}

TEST_F(ReachRunTest, ALibraryWithoutOutsideTestsHasItsOwn) {
  has_guests_ = false;
  Add(1, "ok");
  Add(2, absl::StrCat("KILL:", kInside));
  Add(3, "ok");
  for (int line : {1, 2, 3}) Saw(line, {kInside}, {});
  ASSERT_THAT(harness_->PutMutants(mutants_), IsOk());
  ASSERT_THAT(WriteStringToFile(harness_->flags().reach, ReachJson(reach_)),
              IsOk());
  EXPECT_THAT(harness_->Run("run"), IsOkAndHolds(0));
  ASSERT_OK_AND_ASSIGN(results_, harness_->Results());
  EXPECT_THAT(Statuses(), ElementsAre("survived", "killed", "survived"));
  EXPECT_FALSE(results_[1].outside_unknown);
}

// It is an argument of the usual run, not one of the small tests.
TEST_F(ReachRunTest, TheTestOfTheTraceRunsAlone) {
  has_trace_test_ = true;
  Add(1, "ok");
  Saw(1, {kTraceTest, kInside}, {});
  EXPECT_THAT(RunMutants(), IsOkAndHolds(0));
  EXPECT_THAT(runs_, Contains(std::string(kTraceTest)));
}

TEST_F(ReachRunTest, TheLogNamesTheFirstMutantsOfALargeBatch) {
  for (int line = 1; line <= 6; ++line) {
    Add(line, "ok");
    Saw(line, {kGuest1}, {});
  }
  EXPECT_THAT(RunMutants(), IsOkAndHolds(0));
  EXPECT_THAT(harness_->log(),
              HasSubstr("batch of 6 mutants (ids 1,2,3,4,5,...): all pass"));
}

TEST(OverlapTest, IsOfTheSameBytesOfTheSameFile) {
  auto mutant = [](size_t start, size_t end, std::string file = "a.cc") {
    return Mutant{.file = std::move(file), .start = start, .end = end};
  };
  EXPECT_TRUE(Overlap(mutant(1, 3), mutant(2, 4)));
  EXPECT_TRUE(Overlap(mutant(5, 5), mutant(5, 5)));
  EXPECT_FALSE(Overlap(mutant(1, 3), mutant(1, 3, "b.cc")));
  EXPECT_FALSE(Overlap(mutant(1, 3), mutant(3, 4)));
  EXPECT_FALSE(Overlap(mutant(3, 4), mutant(1, 3)));
  EXPECT_FALSE(Overlap(mutant(5, 5), mutant(5, 6)));
}

TEST_F(ReachRunTest, ReportsEachStepThatFails) {
  Add(3, absl::StrCat("KILL:", kGuest2));
  Saw(3, {kGuest1}, {});
  Add(1, "ok");
  Add(2, absl::StrCat("KILL:", kInside));
  Saw(2, {kGuest1, kInside}, {});
  ASSERT_THAT(harness_->PutMutants(mutants_), IsOk());
  ASSERT_THAT(WriteStringToFile(harness_->flags().reach, ReachJson(reach_)),
              IsOk());
  harness_->flags().time_budget = 10;
  harness_->ExpectEachFailedStepIsReported("run");
}

// Going on would run the usual killers of a mutant whose outside tests were
// left out, and call it a survivor.
TEST_F(ReachRunTest, ADiskThatIsFreeAgainDoesNotGoOn) {
  harness_->free_disk =
      ScriptedNumbers{.numbers = {kDiskFloorBytes, 0, kDiskFloorBytes}};
  Add(1, "ok");
  EXPECT_THAT(RunMutants(), IsOkAndHolds(kMutateError));
  EXPECT_THAT(Statuses(), ElementsAre("unconfirmed"));
  EXPECT_FALSE(results_[0].outside_ran);
  EXPECT_THAT(harness_->log(), HasSubstr("; 1 not run (disk nearly full)"));
}

TEST(BatchesTest, HaveNoOverlap) {
  auto result = [](size_t start, size_t end) {
    MutantResult made;
    made.planned.mutant.file = "f.cc";
    made.planned.mutant.start = start;
    made.planned.mutant.end = end;
    return made;
  };
  std::vector<MutantResult> results = {result(0, 10), result(0, 10),
                                       result(5, 8), result(10, 12)};
  std::vector<MutantResult *> mutants;
  mutants.reserve(results.size());
  for (MutantResult &each : results) mutants.push_back(&each);
  EXPECT_THAT(Batches(mutants, 20),
              ElementsAre(ElementsAre(mutants[0], mutants[3]),
                          ElementsAre(mutants[1]), ElementsAre(mutants[2])));
  std::vector<MutantResult *> apart = {mutants[2], mutants[3]};
  EXPECT_THAT(Batches(apart, 1), SizeIs(2));
  EXPECT_THAT(Batches({}, 1), IsEmpty());
}

}  // namespace
}  // namespace dcfs
// NOLINTEND(cppcoreguidelines-avoid-magic-numbers)
