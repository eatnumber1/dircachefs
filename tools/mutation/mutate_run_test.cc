// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The command `run` on a repository of one file. What the file holds decides
// how the fake Bazel ends.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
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
#include "absl/strings/str_split.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/command_harness.h"
#include "tools/mutation/fake_program_host.h"
#include "tools/mutation/mutant.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/mutate_commands.h"
#include "tools/mutation/program_host.h"
#include "tools/mutation/run_limits.h"
#include "tools/mutation/scratch_tree.h"
#include "tools/mutation/test_mutants.h"
#include "tools/mutation/test_repository.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::Ge;
using ::testing::Gt;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;

constexpr std::string_view kSource = "int f() { return XXXX; }\n";

constexpr int kTestsFailed = 3;

// More lines than the tester shows of a test.
std::string LoudOutput() {
  constexpr int kLines = 19;
  std::string output;
  for (int line = 1; line <= kLines; ++line) {
    absl::StrAppend(&output, "Expected: ", line, "\n");
  }
  return absl::StrCat(output, "FAIL: //dcfs:x_test (log)\n");
}

// What the tests do with a source that has the word.
struct TestedWord {
  std::string_view word;
  std::string_view with = {};     // what the command has, if anything
  std::string_view without = {};  // what it lacks, if anything
  ProgramOutcome outcome;
};

ProgramOutcome RunTests(std::string_view text, std::string_view command) {
  // The run of every test that links the library.
  constexpr std::string_view kEveryTest = "--keep_going";
  ProgramOutcome killed = {
      .exit_code = kTestsFailed,
      .output = "Expected: 1\nFAIL: //dcfs:x_test (log)\n"};
  ProgramOutcome one_failed = {.exit_code = kTestsFailed,
                               .output = "FAIL: //dcfs:x_test (l)\n"};
  std::vector<TestedWord> words = {
      {.word = "REDOUTSIDE",
       .with = "//test:guest",
       .outcome = {.exit_code = kTestsFailed,
                   .output = "FAIL: //test:guest (log)\n"}},
      {.word = "KILL", .outcome = killed},
      {.word = "OTHER",
       .with = "//dcfs/...",
       .outcome = {.exit_code = kTestsFailed,
                   .output = "FAIL: //dcfs:y_test (log)\n"}},
      {.word = "FLAKY", .without = "--nocache_test_results", .outcome = killed},
      {.word = "NAMELESS",
       .outcome = {.exit_code = kTestsFailed, .output = "failed"}},
      {.word = "STRANGER",
       .outcome = {.exit_code = kTestsFailed, .output = "FAIL: //z:z (log)\n"}},
      {.word = "CUT", .with = kEveryTest, .outcome = {.exit_code = 1}},
      {.word = "ALONE", .with = kEveryTest, .outcome = {.exit_code = 0}},
      {.word = "CUT", .outcome = one_failed},
      {.word = "ALONE", .outcome = one_failed},
      {.word = "LOUD",
       .outcome = {.exit_code = kTestsFailed, .output = LoudOutput()}},
      {.word = "SLOW",
       .outcome = {.exit_code = kOutOfTime, .output = "out of time after 1m"}},
      {.word = "INVALID",
       .outcome = {.exit_code = 1,
                   .output = "dcfs/a.cc:1:20: error: expected expression\n"}},
      {.word = "ELSEWHERE",
       .outcome = {.exit_code = 1, .output = "other/b.cc:3:1: error: boom\n"}},
      {.word = "BAD", .outcome = {.exit_code = 2}}};
  auto found = absl::c_find_if(words, [&](const TestedWord &tested) {
    return absl::StrContains(text, tested.word) &&
           absl::StrContains(command, tested.with) &&
           (tested.without.empty() ||
            !absl::StrContains(command, tested.without));
  });
  return found == words.end() ? ProgramOutcome{.exit_code = 0} : found->outcome;
}

// The tests of the library //dcfs:a: one that links it, and a guest that runs
// the daemon.
ProgramOutcome AnswerQuery(std::string_view command) {
  if (absl::StrContains(command, "kind(cc_binary")) {
    return {.output = "//dcfs:main\n"};
  }
  if (absl::StrContains(command,
                        "attr(size, small, rdeps(//dcfs/... + //test/...,")) {
    return {.output = "//test:guest\n"};
  }
  if (absl::StrContains(command,
                        "attr(size, medium, rdeps(//dcfs/... + //test/...,")) {
    return {.output = "//test:m1\n//test:m2\n"};
  }
  if (absl::StrContains(command, "attr(size, small, tests(//dcfs/...)")) {
    return {.output = "//dcfs:far_test\n//dcfs:x_test\n"};
  }
  if (absl::StrContains(command, "--output=graph")) {
    return {.output = R"("//dcfs:x_test" -> "//dcfs:a"
"//test:guest" -> "//dcfs:main"
"//dcfs:main" -> "//dcfs:a"
)"};
  }
  return {};
}

class MutateRunTest : public ::testing::Test {
 protected:
  void SetUp() override { Create(kSource); }

  void Create(std::string_view source) {
    std::string name =
        ::testing::UnitTest::GetInstance()->current_test_info()->name();
    ASSERT_OK_AND_ASSIGN(
        harness_,
        CommandHarness::Create(name, {{"dcfs/a.cc", std::string(source)}}));
    harness_->flags().killers = "//dcfs:x_test";
    harness_->host().Fake("gate", [this](const ProgramRequest &request) {
      return Bazel(request);
    });
  }

  virtual absl::StatusOr<ProgramOutcome> Bazel(const ProgramRequest &request) {
    std::string command = absl::StrJoin(request.argv, " ");
    if (absl::c_contains(request.argv, "query")) {
      bool outside = absl::StrContains(
          command, "attr(size, small, rdeps(//dcfs/... + //test/...,");
      if (outside && !has_guests_) return ProgramOutcome();
      return AnswerQuery(command);
    }
    if (!absl::c_contains(request.argv, "test")) return ProgramOutcome();
    ASSIGN_OR_RETURN(std::string text, ReadFileToString(absl::StrCat(
                                           request.directory, "/dcfs/a.cc")));
    return RunTests(text, command);
  }

  // A mutant for each text, which it writes over XXXX.
  static std::vector<PlannedMutant> MutantsWith(
      const std::vector<std::string> &texts, bool drop_branch = false) {
    std::vector<PlannedMutant> mutants;
    for (const std::string &text : texts) {
      PlannedMutant planned =
          TestMutant({.operator_name = drop_branch ? "drop-branch" : "negate",
                      .op = drop_branch ? "drop-branch never if" : "negate-if",
                      .before = "XXXX",
                      .after = text});
      planned.mutant.start = kSource.find("XXXX");
      planned.mutant.end = planned.mutant.start + planned.mutant.before.size();
      planned.id = static_cast<int>(mutants.size()) + 1;
      if (drop_branch) planned.target = "//dcfs:a";
      mutants.push_back(std::move(planned));
    }
    return mutants;
  }

  absl::StatusOr<int> RunOn(const std::vector<std::string> &texts,
                            bool drop_branch = false) {
    RETURN_IF_ERROR(harness_->PutMutants(MutantsWith(texts, drop_branch)));
    return harness_->Run("run");
  }

  std::vector<MutantResult> Results() {
    absl::StatusOr<std::vector<MutantResult>> results = harness_->Results();
    EXPECT_THAT(results, IsOk());
    return results.ok() ? *std::move(results) : std::vector<MutantResult>();
  }
  std::vector<std::string_view> Statuses() {
    std::vector<std::string_view> names;
    for (const MutantResult &result : Results()) {
      names.push_back(StatusName(result.status));
    }
    return names;
  }

  // The `bazel test` runs, the baseline's first.
  std::vector<std::string> TestRuns() {
    std::vector<std::string> runs = harness_->host().CallsOf("gate");
    std::erase_if(runs, [](std::string_view run) {
      return !absl::StrContains(run, " test ");
    });
    return runs;
  }

  absl_nonnull std::unique_ptr<CommandHarness> harness_;
  bool has_guests_ = true;
};

TEST_F(MutateRunTest, ASurvivorIsAFindingUnlessTheCallerAsks) {
  harness_->flags().survivors_out = harness_->PathOf("survivors.txt");
  EXPECT_THAT(RunOn({"KILL", "ok", "KILL"}), IsOkAndHolds(0));
  EXPECT_THAT(Statuses(), ElementsAre("killed", "survived", "killed"));
  EXPECT_EQ(Results()[0].killer, "//dcfs:x_test");
  EXPECT_THAT(ReadFileToString(harness_->flags().survivors_out),
              IsOkAndHolds("== dcfs/a.cc f: 1 survivor\n"
                           "SURVIVOR dcfs/a.cc:1 in f: negate-if: `XXXX` -> "
                           "`ok`\n"));
  EXPECT_THAT(harness_->printed(), HasSubstr("SURVIVOR dcfs/a.cc:1"));
  harness_->flags().fail_on_survivor = true;
  EXPECT_THAT(RunOn({"KILL", "ok", "KILL"}), IsOkAndHolds(kMutateSurvivor));
  EXPECT_THAT(RunOn({"KILL", "KILL"}), IsOkAndHolds(0));
  EXPECT_THAT(ReadFileToString(harness_->flags().survivors_out),
              IsOkAndHolds(""));
}

TEST_F(MutateRunTest, AnErrorOfTheToolsAlwaysFails) {
  EXPECT_THAT(RunOn({"ok", "BAD"}), IsOkAndHolds(kMutateError));
  EXPECT_THAT(Statuses(), ElementsAre("survived", "error"));
  harness_->flags().fail_on_survivor = true;
  EXPECT_THAT(RunOn({"ok", "BAD"}), IsOkAndHolds(kMutateError));
}

TEST_F(MutateRunTest, TellsABuildErrorOfTheMutantFromOneElsewhere) {
  EXPECT_THAT(RunOn({"INVALID"}), IsOkAndHolds(0));
  EXPECT_THAT(Statuses(), ElementsAre("invalid"));
  EXPECT_THAT(RunOn({"ELSEWHERE"}), IsOkAndHolds(kMutateError));
  EXPECT_THAT(Statuses(), ElementsAre("error"));
  EXPECT_THAT(Results()[0].tail, HasSubstr("other/b.cc:3:1: error: boom"));
}

// Slow tests that all pass would else look like a kill.
TEST_F(MutateRunTest, DoesNotJudgeARunThatIsOutOfTime) {
  EXPECT_THAT(RunOn({"SLOW"}), IsOkAndHolds(kMutateError));
  ASSERT_THAT(Statuses(), ElementsAre("error"));
  EXPECT_THAT(Results()[0].killer, IsEmpty());
  EXPECT_THAT(Results()[0].tail, HasSubstr("out of time"));
}

TEST_F(MutateRunTest, AKillThatPassesWhenItRunsAgainIsFlaky) {
  EXPECT_THAT(RunOn({"KILL", "FLAKY"}), IsOkAndHolds(0));
  EXPECT_THAT(Statuses(), ElementsAre("killed", "flaky"));
  EXPECT_THAT(TestRuns(), Contains(HasSubstr("--nocache_test_results")));
}

// Bazel runs every action again when --disk_cache changes between two builds:
// the first mutant of a shard took 1,069 to 1,800 s (CI run 51371972206). And a
// target that the platform cannot run ends a run that names it: every mutant of
// run 51801083608 was an error. Without the flag of //formal a guest that fails
// on a mutant fails a build, and mutant 103 of run 53132170607 was an error.
TEST_F(MutateRunTest, EveryRunOfTheTestsHasTheSameFlags) {
  constexpr int kJobs = 4;
  harness_->flags().jobs = kJobs;
  EXPECT_THAT(RunOn({"KILL", "ok", "FLAKY"}), IsOkAndHolds(0));
  EXPECT_THAT(TestRuns(), SizeIs(Ge(4)));
  EXPECT_THAT(
      TestRuns(),
      Each(AllOf(HasSubstr(" --jobs=4 "), HasSubstr(" --local_test_jobs=4 "),
                 HasSubstr(" --skip_incompatible_explicit_targets "),
                 HasSubstr(" --//formal:trace_guest_in_test "))));
  EXPECT_THAT(harness_->host().CallsOf("gate"),
              Each(Not(HasSubstr("disk_cache"))));
}

TEST_F(MutateRunTest, DoesNotRunAnEquivalentMutant) {
  harness_->flags().equivalent = harness_->PathOf("equivalent.txt");
  harness_->flags().summary_out = harness_->PathOf("summary.md");
  harness_->flags().fail_on_survivor = true;
  ASSERT_THAT(
      WriteStringToFile(harness_->flags().equivalent,
                        OneSpaced(R"js({"file": "dcfs/a.cc", "function": "f",
                          "op": "negate-if", "before": "XXXX", "after": "BAD",
                          "reason": "never runs"})js")),
      IsOk());
  EXPECT_THAT(RunOn({"KILL", "ok", "BAD"}), IsOkAndHolds(kMutateSurvivor));
  EXPECT_THAT(Statuses(), ElementsAre("suppressed", "killed", "survived"));
  EXPECT_EQ(Results()[0].planned.reason, "never runs");
  EXPECT_THAT(
      ReadFileToString(harness_->flags().summary_out),
      IsOkAndHolds(HasSubstr("| negate | 1 | 1 | 0 | 1 | 0 | 0 | 3 |\n")));
}

TEST_F(MutateRunTest, StartsNoMutantAfterTheTimeBudget) {
  constexpr int64_t kStep = 25;
  constexpr int64_t kFirst = 75;
  harness_->flags().time_budget = 2;
  harness_->clock =
      ScriptedNumbers{.numbers = {kStep, 2 * kStep, kFirst, kFirst + kStep,
                                  kFirst + (2 * kStep), 2 * kFirst}};
  EXPECT_THAT(RunOn({"KILL", "KILL", "KILL", "KILL"}), IsOkAndHolds(0));
  // The deadline is 145. The start is 50, and each mutant looks three times:
  // the first at 75, the second at 150.
  EXPECT_THAT(Statuses(), ElementsAre("killed"));
  EXPECT_THAT(harness_->log(), HasSubstr("; 3 not run (time budget)"));
}

// A test that meets a full disk fails, and fails again: a false kill.
TEST_F(MutateRunTest, EndsWithAnErrorWhenTheDiskIsNearlyFull) {
  harness_->free_disk =
      ScriptedNumbers{.numbers = {kDiskFloorBytes, kDiskFloorBytes - 1}};
  EXPECT_THAT(RunOn({"KILL", "KILL", "KILL"}), IsOkAndHolds(kMutateError));
  EXPECT_THAT(Statuses(), ElementsAre("killed"));
  EXPECT_THAT(harness_->log(), HasSubstr("; 2 not run (disk nearly full)"));
}

// Puts entries in a disk cache at each run, as a Bazel does.
class DiskCacheTest : public MutateRunTest {
 protected:
  absl::StatusOr<ProgramOutcome> Bazel(const ProgramRequest &request) override {
    if (absl::c_contains(request.argv, "test")) {
      ASSIGN_OR_RETURN(std::string text, ReadFileToString(absl::StrCat(
                                             request.directory, "/dcfs/a.cc")));
      std::string who = absl::StrContains(text, "XXXX") ? "baseline" : "mutant";
      saw_mutants_ = saw_mutants_ || HasEntry("cas/cc/mutant");
      for (std::string_view directory : {"cas/aa", "ac/bb", "cas/cc"}) {
        RETURN_IF_ERROR(Put(absl::StrCat(directory, "/", who)));
      }
    }
    return MutateRunTest::Bazel(request);
  }

  absl::Status Put(std::string_view entry) {
    return ScriptWriteFile(harness_->PathOf(absl::StrCat("cache/", entry)),
                           "x");
  }
  bool HasEntry(std::string_view entry) {
    return ReadFileToString(harness_->PathOf(absl::StrCat("cache/", entry)))
        .ok();
  }

  bool saw_mutants_ = false;
};

// About 1 GB for each mutant: seven shards of a night ran out of disk after 57
// to 75 mutants (CI run 51616498612).
TEST_F(DiskCacheTest, WhatAMutantAddsGoesWithIt) {
  for (std::string_view entry :
       {"cas/aa/restored", "ac/bb/restored", "gc/lock"}) {
    ASSERT_THAT(Put(entry), IsOk());
  }
  harness_->flags().trim_disk_cache = harness_->PathOf("cache");
  EXPECT_THAT(RunOn({"ok", "ok"}), IsOkAndHolds(0));
  EXPECT_FALSE(saw_mutants_);
  for (std::string_view directory : {"cas/aa", "ac/bb", "cas/cc"}) {
    EXPECT_TRUE(HasEntry(absl::StrCat(directory, "/baseline")));
    EXPECT_FALSE(HasEntry(absl::StrCat(directory, "/mutant")));
  }
  EXPECT_TRUE(HasEntry("cas/aa/restored"));
  EXPECT_TRUE(HasEntry("ac/bb/restored"));
  EXPECT_TRUE(HasEntry("gc/lock"));
}

// The baseline leaves entries, so it is not the cache that Bazel uses.
TEST_F(DiskCacheTest, RefusesACacheWithoutEntries) {
  harness_->flags().trim_disk_cache = harness_->PathOf("elsewhere");
  EXPECT_THAT(RunOn({"ok"}), StatusIs(absl::StatusCode::kFailedPrecondition,
                                      HasSubstr("elsewhere")));
}

TEST(DiskCacheEntriesTest, ACacheOfAnotherFormIsAnError) {
  ASSERT_OK_AND_ASSIGN(std::string cache, ScriptNewDirectory("odd_cache"));
  // A file is where a directory should be, first of the entries and then of
  // both.
  std::string cas = absl::StrCat(cache, "/cas");
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(cas, "/aa"), "x"), IsOk());
  EXPECT_THAT(DiskCacheEntries(cache), Not(IsOk()));
  EXPECT_THAT(TrimDiskCacheTo(cache, {}), Not(IsOk()));
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(cache, "/ac"), "x"), IsOk());
  EXPECT_THAT(DiskCacheEntries(cache), Not(IsOk()));
}

TEST(TrimDiskCacheToTest, AnEntryThatIsADirectoryIsAnError) {
  ASSERT_OK_AND_ASSIGN(std::string cache, ScriptNewDirectory("deep_cache"));
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(cache, "/ac/aa/bb/cc"), "x"),
              IsOk());
  EXPECT_THAT(TrimDiskCacheTo(cache, {}), Not(IsOk()));
}

TEST_F(DiskCacheTest, ACacheThatCannotBeListedIsAnError) {
  ASSERT_THAT(Put("cas/file"), IsOk());
  harness_->flags().trim_disk_cache = harness_->PathOf("cache");
  EXPECT_THAT(RunOn({"ok"}), Not(IsOk()));
}

class ScratchTreeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::string name =
        ::testing::UnitTest::GetInstance()->current_test_info()->name();
    ASSERT_OK_AND_ASSIGN(directory_, ScriptNewDirectory(name));
  }

  std::string directory_;
};

TEST_F(ScratchTreeTest, TakesTheBazelrcOfTheUser) {
  ASSERT_OK_AND_ASSIGN(TestRepository repository,
                       TestRepository::Create("with_rc"));
  ASSERT_THAT(repository.Commit({{".gitignore", "user.bazelrc\n"}}), IsOk());
  std::string rc = absl::StrCat(repository.path(), "/user.bazelrc");
  ASSERT_THAT(WriteStringToFile(rc, "build --jobs=1\n"), IsOk());
  FakeProgramHost host;
  ASSERT_OK_AND_ASSIGN(ScratchTree tree, ScratchTree::Create(directory_));
  ASSERT_THAT(tree.CopyFrom(host, repository.path()), IsOk());
  EXPECT_THAT(ReadFileToString(absl::StrCat(tree.source(), "/user.bazelrc")),
              IsOkAndHolds("build --jobs=1\n"));
  ASSERT_THAT(syscalls::unlink(rc), IsOk());
  ASSERT_THAT(MakeDirectory(rc), IsOk());
  EXPECT_THAT(tree.CopyFrom(host, repository.path()), Not(IsOk()));
}

TEST_F(ScratchTreeTest, WritesOnlyMutantsThatFit) {
  ASSERT_OK_AND_ASSIGN(ScratchTree tree, ScratchTree::Create(directory_));
  std::vector<PlannedMutant> mutants = {
      TestMutant({.file = "a.cc", .line = 0, .before = "a", .after = "b"})};
  // The file is not there, and then it has another text.
  EXPECT_THAT(tree.Write(mutants), StatusIs(absl::StatusCode::kNotFound));
  std::string file = absl::StrCat(tree.source(), "/a.cc");
  ASSERT_THAT(WriteStringToFile(file, "c"), IsOk());
  EXPECT_THAT(tree.Write(mutants),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  ASSERT_THAT(WriteStringToFile(file, "a"), IsOk());
  EXPECT_THAT(tree.Write(mutants), IsOk());
  EXPECT_THAT(ReadFileToString(file), IsOkAndHolds("b"));
  // They must first be undone.
  EXPECT_THAT(tree.Write(mutants), StatusIs(absl::StatusCode::kInternal));
}

TEST_F(MutateRunTest, DeletesTheCopyAndItsOutputBase) {
  EXPECT_THAT(RunOn({"KILL"}), IsOkAndHolds(0));
  std::vector<std::string> calls = harness_->host().CallsOf("gate");
  EXPECT_THAT(calls, Each(HasSubstr(absl::StrCat(
                         "--output_base=", harness_->flags().scratch, "/"))));
  EXPECT_THAT(calls.back(), HasSubstr(" clean --expunge"));
  EXPECT_THAT(harness_->ScratchTrees(), IsOkAndHolds(IsEmpty()));
  // And the repository is as it was.
  EXPECT_THAT(harness_->repository().Git({"status", "--porcelain"}),
              IsOkAndHolds(""));
}

TEST_F(MutateRunTest, DeletesTheCopyAlsoAfterAFailure) {
  harness_->host().Fake("tar", [](const ProgramRequest &) {
    return ProgramOutcome{.exit_code = 2, .output = "disk full"};
  });
  EXPECT_THAT(RunOn({"KILL"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("disk full")));
  EXPECT_THAT(harness_->ScratchTrees(), IsOkAndHolds(IsEmpty()));
}

// A signal, which the host makes an error.
TEST_F(MutateRunTest, DeletesTheCopyWhenASignalEndsTheRun) {
  harness_->host().Fake(
      "gate",
      [](const ProgramRequest &request) -> absl::StatusOr<ProgramOutcome> {
        if (absl::c_contains(request.argv, "test")) {
          return absl::StatusBuilder(absl::StatusCode::kCancelled)
                 << "a signal";
        }
        return ProgramOutcome();
      });
  EXPECT_THAT(RunOn({"KILL"}), StatusIs(absl::StatusCode::kCancelled));
  EXPECT_THAT(harness_->host().CallsOf("gate").back(),
              HasSubstr(" clean --expunge"));
  EXPECT_THAT(harness_->ScratchTrees(), IsOkAndHolds(IsEmpty()));
}

TEST_F(MutateRunTest, RunsNoMutantIfTheTreeWithoutOneFails) {
  Create("int f() { return KILL; }\n");
  EXPECT_THAT(RunOn({"ok", "ok"}),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("fail on the unmutated tree")));
  EXPECT_THAT(TestRuns(), SizeIs(1));
  EXPECT_THAT(harness_->Results(), Not(IsOk()));
}

TEST_F(MutateRunTest, RunsOnlyWhatIsAskedFor) {
  harness_->flags().manifest_out = harness_->PathOf("manifest.json");
  harness_->flags().shard = "2/2";
  EXPECT_THAT(RunOn({"ok", "KILL", "INVALID", "ok"}), IsOkAndHolds(0));
  EXPECT_THAT(Statuses(), ElementsAre("invalid", "survived"));
  EXPECT_THAT(ReadFileToString(harness_->flags().manifest_out),
              IsOkAndHolds(HasSubstr("\"group_size\": 4")));
  harness_->flags().shard = {};
  harness_->flags().only = "2,3";
  EXPECT_THAT(RunOn({"ok", "KILL", "INVALID", "ok"}), IsOkAndHolds(0));
  EXPECT_THAT(Statuses(), ElementsAre("killed", "invalid"));
  harness_->flags().only = "two";
  EXPECT_THAT(RunOn({"ok"}), StatusIs(absl::StatusCode::kInvalidArgument));
  harness_->flags().only = {};
  harness_->flags().sample = 1;
  EXPECT_THAT(RunOn({"ok", "KILL"}), IsOkAndHolds(0));
  EXPECT_THAT(Statuses(), SizeIs(1));
}

TEST_F(MutateRunTest, ShowsTheLinesThatFailIfAsked) {
  harness_->flags().show_output = true;
  EXPECT_THAT(RunOn({"KILL"}), IsOkAndHolds(0));
  EXPECT_THAT(harness_->log(), HasSubstr("    | Expected: 1\n"));
  EXPECT_THAT(RunOn({"ok", "LOUD"}), IsOkAndHolds(0));
  EXPECT_THAT(harness_->log(), AllOf(HasSubstr("    | Expected: 12\n"),
                                     Not(HasSubstr("Expected: 13"))));
}

// The usual killers pass on this tree and the outside test does not: it would
// have killed every mutant.
TEST_F(MutateRunTest, TheOutsideTestsMustPassWithoutAMutant) {
  Create("int f() { return XXXX; } // REDOUTSIDE\n");
  harness_->flags().outside_tests = true;
  EXPECT_THAT(RunOn({"ok"}, /*drop_branch=*/true),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

TEST_F(MutateRunTest, SaysWhoNoticesADroppedBranch) {
  harness_->flags().outside_tests = true;
  harness_->flags().count_killers = true;
  EXPECT_THAT(RunOn({"ok", "KILL_REDOUTSIDE", "INVALID"}, /*drop_branch=*/true),
              IsOkAndHolds(0));
  std::vector<MutantResult> results = Results();
  ASSERT_THAT(results, SizeIs(3));
  EXPECT_EQ(results[0].status, MutantStatus::kSurvived);
  EXPECT_TRUE(results[0].outside_ran);
  EXPECT_EQ(results[0].killer_kind, std::nullopt);
  EXPECT_EQ(
      results[0].tests_run,
      (TestsRun{.inside = 1, .outside = 1, .outside_small = 1, .medium = 2}));
  // An outside test comes first, so the kill is its.
  EXPECT_EQ(results[1].killer, "//test:guest");
  EXPECT_EQ(results[1].killer_kind, TestKind::kOutside);
  EXPECT_EQ(results[1].killers, std::nullopt);
  EXPECT_EQ(results[2].status, MutantStatus::kInvalid);
  EXPECT_THAT(harness_->printed(), HasSubstr("== nobody notices (1) by "));
}

TEST_F(MutateRunTest, CountsTheTestsThatLinkTheLibraryAndFail) {
  harness_->flags().count_killers = true;
  EXPECT_THAT(RunOn({"KILL"}, /*drop_branch=*/true), IsOkAndHolds(0));
  std::vector<MutantResult> results = Results();
  ASSERT_THAT(results, SizeIs(1));
  EXPECT_EQ(results[0].killer_kind, TestKind::kInside);
  EXPECT_THAT(results[0].killers,
              ::testing::Optional(ElementsAre("//dcfs:x_test")));
  EXPECT_FALSE(results[0].outside_ran);
}

TEST_F(MutateRunTest, CountsNoTestsIfTheirRunDoesNotSay) {
  harness_->flags().count_killers = true;
  EXPECT_THAT(RunOn({"ALONE", "CUT", "STRANGER"}, /*drop_branch=*/true),
              IsOkAndHolds(0));
  std::vector<MutantResult> results = Results();
  ASSERT_THAT(results, SizeIs(3));
  EXPECT_THAT(results[0].killers, ::testing::Optional(IsEmpty()));
  EXPECT_EQ(results[1].killers, std::nullopt);
  // It is neither of those that link the library nor of the outside ones.
  EXPECT_EQ(results[2].killer_kind, TestKind::kUnknown);
}

TEST_F(MutateRunTest, ALibraryMayHaveNoOutsideTest) {
  has_guests_ = false;
  harness_->flags().outside_tests = true;
  EXPECT_THAT(RunOn({"ok"}, /*drop_branch=*/true), IsOkAndHolds(0));
  std::vector<MutantResult> results = Results();
  ASSERT_THAT(results, SizeIs(1));
  EXPECT_EQ(results[0].status, MutantStatus::kSurvived);
  EXPECT_FALSE(results[0].outside_ran);
}

TEST_F(MutateRunTest, OnlyADroppedBranchOfALibraryHasOutsideTests) {
  harness_->flags().outside_tests = true;
  std::vector<PlannedMutant> mutants =
      MutantsWith({"ok", "ok"}, /*drop_branch=*/true);
  mutants[1].target = {};
  ASSERT_THAT(harness_->PutMutants(mutants), IsOk());
  EXPECT_THAT(harness_->Run("run"), IsOkAndHolds(0));
  std::vector<MutantResult> results = Results();
  ASSERT_THAT(results, SizeIs(2));
  EXPECT_TRUE(results[0].outside_ran);
  EXPECT_FALSE(results[1].outside_ran);
}

TEST_F(MutateRunTest, AKillWithoutATestIsNotRunAgain) {
  EXPECT_THAT(RunOn({"NAMELESS"}), IsOkAndHolds(0));
  EXPECT_THAT(Statuses(), ElementsAre("killed"));
  EXPECT_THAT(TestRuns(), SizeIs(2));
}

class LastKillerTest : public MutateRunTest {
 protected:
  void SetUp() override {
    MutateRunTest::SetUp();
    harness_->flags().killers = "//dcfs/...";
    harness_->flags().group = "3/7";
  }

  // The last run of the group said this of the mutant.
  void PutLastRun(const std::string &text, MutantStatus status,
                  bool drop_branch = false,
                  const std::string &killer = "//dcfs:x_test") {
    MutantResult last = {.planned = MutantsWith({text}, drop_branch).front(),
                         .status = status,
                         .killer = killer};
    std::vector<MutantResult> results = {last};
    harness_->flags().groups_dir = harness_->PathOf("groups");
    ASSERT_THAT(ScriptWriteFile(harness_->PathOf("groups/3/group.json"),
                                ResultsJson(results)),
                IsOk());
  }

  // What the runs of the tests on the one mutant with the text are given.
  std::vector<std::string> RunsOn(const std::string &text,
                                  bool drop_branch = false) {
    size_t before = TestRuns().size();
    EXPECT_THAT(RunOn({text}, drop_branch), IsOk());
    std::vector<std::string> runs = TestRuns();
    std::vector<std::string> given;
    // Not the baseline's.
    for (std::string_view run : std::span(runs).subspan(before + 1)) {
      // Each run has another copy of the tree before it.
      std::pair<std::string_view, std::string_view> parts =
          absl::StrSplit(run, " --local_test_jobs=1 ");
      given.emplace_back(parts.second);
    }
    return given;
  }
};

// No proof: tried PROVED_TEST; runs the command on files and a fake Bazel,
// which no proof can run.
TEST_F(LastKillerTest, KillsAgainWithoutTheOtherTests) {
  PutLastRun("KILL", MutantStatus::kKilled);
  EXPECT_THAT(RunsOn("KILL"),
              ElementsAre("--notest_keep_going //dcfs:x_test",
                          "--nocache_test_results //dcfs:x_test"));
  EXPECT_THAT(Statuses(), ElementsAre("killed"));
  EXPECT_EQ(Results()[0].killer, "//dcfs:x_test");
}

// The order of the tests changes no verdict.
// No proof: tried PROVED_TEST; runs the command on files and a fake Bazel,
// which no proof can run.
TEST_F(LastKillerTest, AMutantThatItDoesNotKillGetsAllTests) {
  for (std::string_view word : {"OTHER", "ok", "FLAKY", "NAMELESS", "STRANGER",
                                "INVALID", "ELSEWHERE", "SLOW", "BAD"}) {
    std::string text(word);
    harness_->flags().groups_dir = {};
    std::vector<std::string> usual = RunsOn(text);
    MutantResult without = Results()[0];
    PutLastRun(text, MutantStatus::kKilled);
    std::vector<std::string> runs = RunsOn(text);
    EXPECT_EQ(runs.front(), "--notest_keep_going //dcfs:x_test") << text;
    ASSERT_THAT(runs, SizeIs(Gt(usual.size()))) << text;
    EXPECT_THAT(std::span(runs).last(usual.size()), ElementsAreArray(usual))
        << text;
    EXPECT_EQ(Results()[0].status, without.status) << text;
    EXPECT_EQ(Results()[0].killer, without.killer) << text;
  }
}

// No proof: tried PROVED_TEST; runs the command on files and a fake Bazel,
// which no proof can run.
TEST_F(LastKillerTest, IsOnlyThatOfAMutantThatWasKilled) {
  std::vector<std::string> usual = RunsOn("KILL");
  PutLastRun("KILL", MutantStatus::kFlaky);
  EXPECT_EQ(RunsOn("KILL"), usual);
  PutLastRun("KILL", MutantStatus::kKilled, /*drop_branch=*/false,
             /*killer=*/"");
  EXPECT_EQ(RunsOn("KILL"), usual);
  PutLastRun("ok", MutantStatus::kKilled);
  EXPECT_EQ(RunsOn("KILL"), usual);
  harness_->flags().group = "4/7";
  EXPECT_EQ(RunsOn("KILL"), usual);
}

// Its report says which kind of test notices, and so needs the usual order.
// No proof: tried PROVED_TEST; runs the command on files and a fake Bazel,
// which no proof can run.
TEST_F(LastKillerTest, IsNotAskedAboutABranchThatIsDropped) {
  std::vector<std::string> usual = RunsOn("KILL", /*drop_branch=*/true);
  PutLastRun("KILL", MutantStatus::kKilled, /*drop_branch=*/true);
  EXPECT_EQ(RunsOn("KILL", /*drop_branch=*/true), usual);
}

// No proof: tried PROVED_TEST; runs the command on files and a fake Bazel,
// which no proof can run.
TEST_F(LastKillerTest, ALastRunThatCannotBeReadIsAnError) {
  PutLastRun("KILL", MutantStatus::kKilled);
  ASSERT_THAT(harness_->PutMutants(MutantsWith({"KILL"})), IsOk());
  harness_->ExpectEachFailedStepIsReported("run");
  harness_->flags().group = {};
  EXPECT_THAT(RunOn({"KILL"}), StatusIs(absl::StatusCode::kInvalidArgument,
                                        HasSubstr("--group")));
  harness_->flags().group = "3/7";
  ASSERT_THAT(ScriptWriteFile(harness_->PathOf("groups/3/group.json"), "["),
              IsOk());
  EXPECT_THAT(RunOn({"KILL"}), Not(IsOk()));
}

TEST_F(MutateRunTest, LeavesOutTheBaselineIfAsked) {
  harness_->flags().baseline = false;
  EXPECT_THAT(RunOn({"ok"}), IsOkAndHolds(0));
  EXPECT_THAT(TestRuns(), SizeIs(1));
}

TEST_F(MutateRunTest, TakesTheTestsOfTheTier) {
  harness_->flags().killers = {};
  harness_->flags().tier = "small";
  EXPECT_THAT(RunOn({"ok"}), IsOkAndHolds(0));
  EXPECT_THAT(RunOn({}), IsOkAndHolds(0));
}

TEST_F(MutateRunTest, NeedsADirectoryForTheCopy) {
  harness_->flags().scratch = harness_->PathOf("gone/scratch");
  EXPECT_THAT(RunOn({"ok"}), Not(IsOk()));
}

TEST_F(MutateRunTest, RefusesFlagsThatDoNotGoTogether) {
  harness_->flags().killers = {};
  harness_->flags().tier = "large";
  EXPECT_THAT(RunOn({"ok"}), StatusIs(absl::StatusCode::kInvalidArgument,
                                      HasSubstr("--tier")));
  harness_->flags().killers = "//dcfs:x_test";
  harness_->flags().reach = harness_->PathOf("reach.json");
  harness_->flags().count_killers = true;
  EXPECT_THAT(RunOn({"ok"}), StatusIs(absl::StatusCode::kInvalidArgument,
                                      HasSubstr("--count_killers")));
  harness_->flags().result = {};
  EXPECT_THAT(RunOn({"ok"}), StatusIs(absl::StatusCode::kInvalidArgument,
                                      HasSubstr("--result")));
}

TEST_F(MutateRunTest, ReportsEachStepThatFails) {
  harness_->flags().time_budget = 1;
  harness_->flags().outside_tests = true;
  harness_->flags().count_killers = true;
  ASSERT_THAT(
      harness_->PutMutants(MutantsWith({"KILL", "ok"}, /*drop_branch=*/true)),
      IsOk());
  harness_->ExpectEachFailedStepIsReported("run");
  harness_->flags().outside_tests = false;
  harness_->ExpectEachFailedStepIsReported("run");
}

TEST_F(MutateRunTest, ReportsEachFileThatIsBad) {
  ASSERT_THAT(harness_->PutMutants(MutantsWith({"ok"})), IsOk());
  harness_->ExpectEachBadFileIsReported(
      "run", {&MutateFlags::mutants, &MutateFlags::equivalent,
              &MutateFlags::reach, &MutateFlags::shard});
}

TEST_F(MutateRunTest, WritesNoResultsForNoMutants) {
  EXPECT_THAT(RunOn({}), IsOkAndHolds(0));
  EXPECT_THAT(Statuses(), IsEmpty());
  EXPECT_THAT(TestRuns(), IsEmpty());
}

}  // namespace
}  // namespace dcfs
