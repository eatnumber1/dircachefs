// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of the noisy job's determinism check (tools/noisy_verdicts.h)
// over fixture testlogs directories, of its command (NOISY_VERDICTS) and of
// the wiring in .github/ci/noisy.sh.
#include "tools/noisy_verdicts.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::dcfs::RunScript;
using ::dcfs::ScriptNewDirectory;
using ::dcfs::ScriptOutcome;
using ::dcfs::ScriptPathFromEnv;
using ::dcfs::ScriptReadFile;
using ::dcfs::ScriptWriteFile;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

// Runs per test, as `--runs_per_test=3` makes them, and the last of them.
constexpr int kRuns = 3;
constexpr int kThird = kRuns;

class NoisyVerdictsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(logs_, ScriptNewDirectory("logs"));
  }

  // The log of run `run` of 3 of `target` (`pkg/name`).
  void Run(std::string_view target, int run, std::string_view text) {
    ASSERT_THAT(ScriptWriteFile(absl::StrCat(logs_, "/", target, "/run_", run,
                                             "_of_3/test.log"),
                                text),
                IsOk());
  }

  // The same log in the three runs.
  void ThreeAlike(std::string_view target, std::string_view text) {
    for (int run = 1; run <= kRuns; ++run) Run(target, run, text);
  }

  std::vector<std::string> Problems() {
    absl::StatusOr<std::vector<std::string>> problems =
        CompareNoisyVerdicts(logs_);
    EXPECT_THAT(problems, IsOk());
    return problems.ok() ? *problems : std::vector<std::string>{};
  }

  std::string logs_;
};

constexpr std::string_view kPass =
    "TEST create PASS\nxfstests: generic/001 pass\n== RESULT: PASS\n";

TEST_F(NoisyVerdictsTest, RunsWithTheSameVerdictsAgree) {
  ThreeAlike("tools/a_test", kPass);
  ThreeAlike("test/qemu/b_test", "TEST x PASS\nALL-TESTS-PASSED\n");
  EXPECT_THAT(Problems(), IsEmpty());
}

TEST_F(NoisyVerdictsTest, ADifferingVerdictLineNamesTheTargetAndTheLine) {
  Run("tools/a_test", 1, kPass);
  Run("tools/a_test", 2,
      "TEST create PASS\nxfstests: generic/001 fail\n"
      "== RESULT: PASS\n");
  Run("tools/a_test", kThird, kPass);
  std::vector<std::string> problems = Problems();
  ASSERT_EQ(problems.size(), 1);
  EXPECT_THAT(problems[0], HasSubstr("//tools:a_test"));
  EXPECT_THAT(problems[0], HasSubstr("run_2_of_3"));
  EXPECT_THAT(problems[0], HasSubstr("xfstests: generic/001 fail"));
  EXPECT_THAT(problems[0], HasSubstr("xfstests: generic/001 pass"));
}

TEST_F(NoisyVerdictsTest, AFlakyTestDiffersFromItself) {
  Run("tools/a_test", 1, "TEST create PASS\n== RESULT: PASS\n");
  Run("tools/a_test", 2, "TEST create FAIL\n== RESULT: FAIL\n");
  Run("tools/a_test", kThird, "TEST create PASS\n== RESULT: PASS\n");
  std::vector<std::string> problems = Problems();
  ASSERT_EQ(problems.size(), 1);
  EXPECT_THAT(problems[0], HasSubstr("TEST create FAIL"));
}

TEST_F(NoisyVerdictsTest, OnlyTheTargetThatDiffersIsNamed) {
  ThreeAlike("tools/same_test", kPass);
  Run("tools/odd_test", 1, "TEST a PASS\n");
  Run("tools/odd_test", 2, "TEST a PASS\nTEST b PASS\n");
  Run("tools/odd_test", kThird, "TEST a PASS\n");
  std::vector<std::string> problems = Problems();
  ASSERT_EQ(problems.size(), 1);
  EXPECT_THAT(problems[0], HasSubstr("//tools:odd_test"));
  EXPECT_THAT(problems[0], HasSubstr("TEST b PASS"));
  EXPECT_THAT(problems[0], Not(HasSubstr("same_test")));
}

TEST_F(NoisyVerdictsTest, WhatEveryRunDiffersInIsNotAVerdict) {
  // Each run has the same lines with other durations, I/O counts, `(see ...)`
  // paths and pressure figures; the first has colour, the third is
  // load-starved, and the lines that are no verdict differ in each.
  Run("tools/a_test", 1,
      "\x1b[32mTEST create PASS\x1b[0m (12 ms)\n"
      "xfstests: generic/001 pass 3s\n"
      "[       OK ] Suite.Case (4 ms)\n"
      "== RESULT: PASS (see /tmp/a/console.log) in 41.5 seconds\n"
      "run-qemu.sh: QEMU killed at 'x' reads=10 writes=3 sectors_read=80\n"
      "ordinary output: started at 100\n");
  Run("tools/a_test", 2,
      "TEST create PASS (9 ms)\n"
      "xfstests: generic/001 pass 11s\n"
      "[       OK ] Suite.Case (1 ms)\n"
      "== RESULT: PASS (see /tmp/b/console.log) in 2 minutes\n"
      "run-qemu.sh: QEMU killed at 'x' reads=99 writes=0 sectors_read=1\n"
      "ordinary output: started at 7\nmore ordinary output\n");
  Run("tools/a_test", kThird,
      "TEST create PASS (3 ms) [load-starved]\n"
      "xfstests: generic/001 pass 1s\n"
      "[       OK ] Suite.Case (4 ms)\n"
      "== RESULT: PASS (see /tmp/c/console.log; host CPU pressure 40.1%) in "
      "1 s\n"
      "run-qemu.sh: QEMU killed at 'x' reads=0 writes=1 sectors_read=2\n");
  EXPECT_THAT(Problems(), IsEmpty());
}

TEST_F(NoisyVerdictsTest, TheOrderOfTheVerdictsDoesNotMatterTheirCountDoes) {
  Run("tools/a_test", 1, "TEST a PASS\nTEST b PASS\n");
  Run("tools/a_test", 2, "TEST b PASS\nTEST a PASS\n");
  Run("tools/a_test", kThird, "TEST b PASS\nTEST a PASS\n");
  EXPECT_THAT(Problems(), IsEmpty());
  Run("tools/c_test", 1, "TEST a PASS\nTEST a PASS\n");
  Run("tools/c_test", 2, "TEST a PASS\n");
  Run("tools/c_test", kThird, "TEST a PASS\nTEST a PASS\n");
  std::vector<std::string> problems = Problems();
  ASSERT_EQ(problems.size(), 1);
  EXPECT_THAT(problems[0], HasSubstr("//tools:c_test"));
}

TEST_F(NoisyVerdictsTest, EachShardIsComparedWithTheSameShardOfTheOtherRuns) {
  // Shard 1 and shard 2 print different verdicts, as they should; each agrees
  // with itself, until shard 2 of the third run differs. Bazel names the
  // directory of a sharded run `shard_K_of_S_run_N_of_M`.
  for (int run = 1; run <= kRuns; ++run) {
    ASSERT_THAT(
        ScriptWriteFile(absl::StrCat(logs_, "/tools/s_test/shard_1_of_2_run_",
                                     run, "_of_3/test.log"),
                        "TEST one PASS\n"),
        IsOk());
    ASSERT_THAT(
        ScriptWriteFile(absl::StrCat(logs_, "/tools/s_test/shard_2_of_2_run_",
                                     run, "_of_3/test.log"),
                        "TEST two PASS\n"),
        IsOk());
  }
  EXPECT_THAT(Problems(), IsEmpty());
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(logs_,
                                           "/tools/s_test/"
                                           "shard_2_of_2_run_3_of_3/test.log"),
                              "TEST two FAIL\n"),
              IsOk());
  std::vector<std::string> problems = Problems();
  ASSERT_EQ(problems.size(), 1);
  EXPECT_THAT(problems[0], HasSubstr("//tools:s_test"));
  EXPECT_THAT(problems[0], HasSubstr("shard_2_of_2"));
  EXPECT_THAT(problems[0], HasSubstr("TEST two FAIL"));
}

TEST_F(NoisyVerdictsTest, ADifferenceInShardOneNamesShardOneOnly) {
  for (int run = 1; run <= kRuns; ++run) {
    std::string base = absl::StrCat(logs_, "/tools/s_test/shard_", 1);
    ASSERT_THAT(
        ScriptWriteFile(absl::StrCat(base, "_of_2_run_", run, "_of_3/test.log"),
                        run == 2 ? "TEST one FAIL\n" : "TEST one PASS\n"),
        IsOk());
    ASSERT_THAT(
        ScriptWriteFile(absl::StrCat(logs_, "/tools/s_test/shard_2_of_2_run_",
                                     run, "_of_3/test.log"),
                        "TEST two PASS\n"),
        IsOk());
  }
  std::vector<std::string> problems = Problems();
  ASSERT_EQ(problems.size(), 1);
  EXPECT_THAT(problems[0], HasSubstr("//tools:s_test (shard_1_of_2)"));
  EXPECT_THAT(problems[0], HasSubstr("TEST one FAIL"));
}

TEST_F(NoisyVerdictsTest, ATargetWithOneRunIsSkipped) {
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(logs_, "/tools/a_test/test.log"),
                              "TEST a FAIL\n"),
              IsOk());
  ASSERT_THAT(
      ScriptWriteFile(absl::StrCat(logs_, "/tools/b_test/run_1_of_1/test.log"),
                      "TEST a FAIL\n"),
      IsOk());
  EXPECT_THAT(Problems(), IsEmpty());
}

TEST_F(NoisyVerdictsTest, ALogThatCannotBeReadIsAnError) {
  Run("tools/a_test", 1, kPass);
  Run("tools/a_test", 2, kPass);
  ASSERT_THAT(ScriptWriteFile(
                  absl::StrCat(logs_, "/tools/a_test/run_3_of_3/other"), "x"),
              IsOk());
  EXPECT_THAT(CompareNoisyVerdicts(logs_), Not(IsOk()));
}

TEST(NoisyVerdictsLines, TheVerdictLinesAreSortedAndTheRestIsDropped) {
  EXPECT_THAT(
      NoisyVerdictLines("noise\nTEST b PASS\nnot ok 3 - x\nTEST a SKIP\n"
                        "ok 1 - y\nPASS: foo\nFAIL: bar\n"
                        "trace_validate: 12 valid\n"
                        "run-qemu.sh: the guest's kernel oops is expected\n"
                        "[  FAILED  ] S.C\n"),
      ElementsAre("FAIL: bar", "PASS: foo", "TEST a SKIP", "TEST b PASS",
                  "[  FAILED  ] S.C", "not ok 3 - x", "ok 1 - y",
                  "run-qemu.sh: the guest's kernel oops is expected",
                  "trace_validate: 12 valid"));
}

class NoisyVerdictsCommandTest : public NoisyVerdictsTest {
 protected:
  static ScriptOutcome Command(const std::string &directory) {
    absl::StatusOr<ScriptOutcome> run =
        RunScript(ScriptPathFromEnv("NOISY_VERDICTS"),
                  {absl::StrCat("--testlogs=", directory)});
    EXPECT_THAT(run, IsOk());
    return run.ok() ? *run : ScriptOutcome{.exit_code = -1};
  }
};

TEST_F(NoisyVerdictsCommandTest, ItExitsZeroWhenTheRunsAgree) {
  ThreeAlike("tools/a_test", kPass);
  EXPECT_EQ(Command(logs_).exit_code, 0);
}

TEST_F(NoisyVerdictsCommandTest, ItExitsOneAndPrintsTheDifference) {
  Run("tools/a_test", 1, "TEST a PASS\n");
  Run("tools/a_test", 2, "TEST a FAIL\n");
  ScriptOutcome outcome = Command(logs_);
  EXPECT_EQ(outcome.exit_code, 1);
  EXPECT_THAT(outcome.output, HasSubstr("//tools:a_test"));
  EXPECT_THAT(outcome.output, HasSubstr("TEST a FAIL"));
}

TEST_F(NoisyVerdictsCommandTest, ItExitsTwoOnAMissingDirectory) {
  EXPECT_EQ(Command(absl::StrCat(logs_, "/absent")).exit_code, 2);
}

// A usage error: no argument at all, another flag, or one argument too many.
TEST_F(NoisyVerdictsCommandTest, ItExitsTwoAndSaysUsageOnBadArguments) {
  for (const std::vector<std::string> &arguments :
       {std::vector<std::string>{}, std::vector<std::string>{"--other=x"},
        std::vector<std::string>{absl::StrCat("--testlogs=", logs_), "x"}}) {
    absl::StatusOr<ScriptOutcome> run =
        RunScript(ScriptPathFromEnv("NOISY_VERDICTS"), arguments);
    ASSERT_THAT(run, IsOk());
    EXPECT_EQ(run->exit_code, 2);
    EXPECT_THAT(run->output, HasSubstr("usage: noisy_verdicts"));
  }
}

// The job runs the check after the report and fails on a difference, though
// it still exits 0 when tests merely failed.
TEST(NoisyJob, NoisyShRunsTheCheckAndFailsTheJobOnADifference) {
  ASSERT_OK_AND_ASSIGN(std::string script,
                       ScriptReadFile(ScriptPathFromEnv("NOISY_SH")));
  // Where bazel-testlogs points is read before either `bazel run`, which may
  // repoint it, and never again.
  std::vector<std::string_view> around_read =
      absl::StrSplit(script, "readlink -f bazel-testlogs");
  ASSERT_EQ(around_read.size(), 2U);
  EXPECT_THAT(around_read[0], Not(HasSubstr("run //tools:noisy_")));
  EXPECT_THAT(
      around_read[1],
      HasSubstr("tools/bazel run //tools:noisy_report -- --name=\"$name\" "
                "--bep=\"$bep\" \\\n\t\t--testlogs=\"$testlogs\" "
                "\\\n\t\t--logs_out="));
  EXPECT_THAT(around_read[1],
              HasSubstr("tools/bazel run //tools:noisy_verdicts -- "
                        "--testlogs=\"$testlogs\""));
  EXPECT_THAT(script, HasSubstr("differ=1"));
  EXPECT_THAT(script, HasSubstr("exit \"$differ\""));
  ASSERT_OK_AND_ASSIGN(std::string ci,
                       ScriptReadFile(ScriptPathFromEnv("CI_YML")));
  EXPECT_THAT(ci, HasSubstr("tools/noisy_verdicts.h"));
}

}  // namespace
}  // namespace dcfs
