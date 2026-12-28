// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The noisy job over a host whose Bazel writes the event file and the logs of
// a run into a checkout of the test's own; and its command, which has no Bazel
// to run.
#include "tools/ci_noisy.h"

#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/ci_test_driver.h"
#include "tools/script_test.h"
#include "tools/text_files.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

constexpr int kTestsFailed = 3;

// A line of the event file.
std::string Event(std::string_view label, std::string_view status) {
  return absl::StrCat(R"({"id":{"testSummary":{"label":")", label,
                      R"("}},"testSummary":{"overallStatus":")", status,
                      R"(","totalRunCount":2}})", "\n");
}

class FakeHost : public CiHost {
 public:
  absl::StatusOr<CiProcessResult> Run(std::span<const std::string> argv,
                                      bool) override {
    calls.push_back(absl::StrJoin(argv, " "));
    for (const auto &[path, text] : written_by_bazel) {
      EXPECT_THAT(ScriptWriteFile(path, text), IsOk());
    }
    return CiProcessResult{.exit_code = exit_code};
  }
  absl::Status MakeDirectories(std::string_view path) override {
    directories.emplace_back(path);
    return directory_error;
  }
  absl::StatusOr<std::string> WriteTemporaryFile(std::string_view) override {
    return InternalErrorBuilder() << "no temporary file";
  }
  void RemoveFile(std::string_view) override {}
  absl::StatusOr<std::string> ReadFile(std::string_view path) override {
    return ReadTextFile(path);
  }
  absl::Status WriteFile(std::string_view path, std::string_view text,
                         OldText old_text) override {
    return WriteTextFile(path, text, old_text);
  }
  absl::Status KeepTestLogs(std::string_view) override {
    return absl::OkStatus();
  }
  std::string AcceleratorLine() override { return "accelerator: fake"; }
  void Out(std::string_view text) override { out += text; }
  void Err(std::string_view text) override { err += text; }

  int exit_code = 0;
  std::vector<std::pair<std::string, std::string>> written_by_bazel;
  absl::Status directory_error = absl::OkStatus();

  std::vector<std::string> calls;
  std::vector<std::string> directories;
  std::string out;
  std::string err;
};

class CiNoisyTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(workspace_, ScriptNewDirectory("checkout"));
  }

  int Drive(const std::vector<std::string> &more = {},
            const CiEnvironment &environment = {}) {
    std::vector<std::string> args = {"--targets=//p:t"};
    args.insert(args.end(), more.begin(), more.end());
    return DriveCiNoisy("n", args, workspace_, environment, host_);
  }

  std::string Path(std::string_view below) const {
    return absl::StrCat(workspace_, "/", below);
  }

  // Bazel writes `text` to the file `below` in the checkout.
  void BazelWrites(std::string_view below, std::string_view text) {
    host_.written_by_bazel.emplace_back(Path(below), text);
  }

  // Bazel runs //p:t twice, with one verdict for each run.
  void BazelRunsTwice(std::string_view first, std::string_view second) {
    BazelWrites("bazel-testlogs/p/t/run_1_of_2/test.log",
                absl::StrCat("TEST a ", first, "\n"));
    BazelWrites("bazel-testlogs/p/t/run_2_of_2/test.log",
                absl::StrCat("TEST a ", second, "\n"));
  }

  std::string workspace_;
  FakeHost host_;
};

TEST_F(CiNoisyTest, TheDriverRunsWithTheKnobAndTheJobsOwnArguments) {
  BazelWrites("noisy-report/n.bep.json", Event("//p:t", "PASSED"));
  EXPECT_EQ(Drive({"--test_env=DCFS_SEED=7"}), 0) << host_.err;
  EXPECT_THAT(host_.calls,
              ElementsAre(absl::StrCat(
                  "tools/bazel test --keep_going "
                  "--test_env=DCFS_NOISY=1 --//formal:trace_guest_in_test "
                  "--test_tag_filters=-quiet-only "
                  "--local_test_jobs=2 --runs_per_test_detects_flakes "
                  "--build_event_json_file=",
                  Path("noisy-report/n.bep.json"),
                  " --test_env=DCFS_SEED=7 -- //p:t")));
  EXPECT_THAT(host_.directories, ElementsAre(Path("noisy-report")));
}

TEST_F(CiNoisyTest, EachInvocationHasAProfileOfItsOwn) {
  EXPECT_EQ(Drive({}, {.profile = "p/job.json.gz"}), 0) << host_.err;
  EXPECT_THAT(host_.calls, ElementsAre(HasSubstr(" --profile=p/job-n.json.gz "
                                                 "--generate_json")));
}

TEST_F(CiNoisyTest, AFailedTestIsAFindingWithItsLogsAndNotAFailedJob) {
  host_.exit_code = kTestsFailed;
  BazelWrites("noisy-report/n.bep.json", Event("//p:t", "FAILED"));
  BazelRunsTwice("FAIL", "FAIL");
  ASSERT_THAT(ScriptWriteFile(Path("summary.md"), "before\n"), IsOk());
  EXPECT_EQ(Drive({"--runs_per_test=2"}, {.summary = Path("summary.md")}), 0)
      << host_.err;
  ASSERT_OK_AND_ASSIGN(std::string summary, ScriptReadFile(Path("summary.md")));
  EXPECT_THAT(summary, ::testing::StartsWith("before\n"));
  EXPECT_THAT(summary, HasSubstr("`//p:t`"));
  EXPECT_THAT(host_.out, IsEmpty());
  EXPECT_THAT(
      ScriptReadFile(Path("noisy-report/logs/n/p/t/run_2_of_2/test.log")),
      IsOkAndHolds("TEST a FAIL\n"));
}

TEST_F(CiNoisyTest, WithNoSummaryTheReportIsPrinted) {
  BazelWrites("noisy-report/n.bep.json", Event("//p:t", "FLAKY"));
  EXPECT_EQ(Drive(), 0) << host_.err;
  EXPECT_THAT(host_.out, HasSubstr("| `//p:t` | flaky |"));
}

TEST_F(CiNoisyTest, RunsWithOtherVerdictsFailTheJob) {
  // Whether Bazel says that a test failed or not.
  for (int exit_code : {0, kTestsFailed}) {
    host_.exit_code = exit_code;
    host_.err.clear();
    BazelWrites("noisy-report/n.bep.json", Event("//p:t", "FLAKY"));
    BazelRunsTwice("PASS", "FAIL");
    EXPECT_EQ(Drive({"--runs_per_test=2"}), 1);
    EXPECT_THAT(host_.err, HasSubstr("//p:t: verdicts differ between runs"));
    EXPECT_THAT(host_.err, HasSubstr("TEST a FAIL"));
    EXPECT_THAT(host_.err, HasSubstr("1 target(s) printed different"));
  }
}

// Such logs are an earlier invocation's.
TEST_F(CiNoisyTest, AnInvocationThatRunsEachTestOnceComparesNothing) {
  BazelWrites("noisy-report/n.bep.json", Event("//p:t", "PASSED"));
  BazelRunsTwice("PASS", "FAIL");
  EXPECT_EQ(Drive(), 0) << host_.err;
  EXPECT_THAT(host_.err, Not(HasSubstr("verdicts")));
}

TEST_F(CiNoisyTest, RunsThatCannotBeReadFailTheJob) {
  BazelWrites("noisy-report/n.bep.json", Event("//p:t", "PASSED"));
  EXPECT_EQ(Drive({"--runs_per_test=2"}), 1);
  EXPECT_THAT(host_.err, HasSubstr("noisy: NOT_FOUND"));
}

TEST_F(CiNoisyTest, ABuildThatFailsFailsTheJobWithBazelsStatus) {
  host_.exit_code = 1;
  EXPECT_EQ(Drive(), 1);
  constexpr int kInterrupted = 8;
  host_.exit_code = kInterrupted;
  BazelWrites("noisy-report/n.bep.json", Event("//p:t", "PASSED"));
  BazelRunsTwice("PASS", "FAIL");
  EXPECT_EQ(Drive({"--runs_per_test=2"}), kInterrupted);
}

// A shard with nothing in it writes no event file.
TEST_F(CiNoisyTest, WithNothingTestedThereIsNoReport) {
  EXPECT_EQ(Drive({"--runs_per_test=2"}), 0);
  EXPECT_THAT(host_.out, IsEmpty());
  EXPECT_EQ(host_.err, "accelerator: fake\n");
}

TEST_F(CiNoisyTest, AReportThatCannotBeMadeFailsTheJob) {
  BazelWrites("noisy-report/n.bep.json", "{not json\n");
  EXPECT_EQ(Drive(), 2);
  EXPECT_THAT(host_.err, HasSubstr("noisy: INVALID_ARGUMENT"));
  // It fails the job when a test failed, too.
  host_.exit_code = kTestsFailed;
  EXPECT_EQ(Drive(), 2);
}

TEST_F(CiNoisyTest, ASummaryOrLogsThatCannotBeWrittenFailTheJob) {
  BazelWrites("noisy-report/n.bep.json", Event("//p:t", "FAILED"));
  EXPECT_EQ(Drive({}, {.summary = Path("absent/summary.md")}), 2);
  EXPECT_THAT(host_.err, HasSubstr("noisy: NOT_FOUND"));
  // The logs' directory would be below a file.
  BazelWrites("noisy-report/logs", "a file");
  EXPECT_EQ(Drive(), 2);
}

TEST_F(CiNoisyTest, AnEventFileThatCannotBeReadFailsTheJob) {
  BazelWrites("noisy-report/n.bep.json/x", "its name is a directory's");
  EXPECT_EQ(Drive(), 2);
}

TEST_F(CiNoisyTest, WithoutADirectoryForTheReportNothingRuns) {
  host_.directory_error = absl::PermissionDeniedError("read-only");
  EXPECT_EQ(Drive(), 2);
  EXPECT_THAT(host_.err, HasSubstr("read-only"));
  EXPECT_THAT(host_.calls, IsEmpty());
}

// The command `args`, in the checkout `workspace`, with no Bazel to run.
ScriptOutcome Command(const std::string &workspace,
                      const std::vector<std::string> &args) {
  std::vector<std::pair<std::string, std::string>> environment = {
      {"PATH", "/nonexistent-ci-path"},
      {"BUILD_WORKSPACE_DIRECTORY", workspace}};
  absl::StatusOr<ScriptOutcome> run = RunScript(
      ScriptPathFromEnv("CI_NOISY"), args, {.environment = environment});
  EXPECT_THAT(run, IsOk());
  return run.ok() ? *run : ScriptOutcome{.exit_code = -1};
}

TEST_F(CiNoisyTest, TheCommandWorksInTheCheckout) {
  constexpr int kCommandNotRun = 127;
  // An earlier run's, which the command finds by the name it is given.
  ASSERT_THAT(
      ScriptWriteFile(Path("noisy-report/x.bep.json"), Event("//p:t", "FLAKY")),
      IsOk());
  ScriptOutcome outcome = Command(workspace_, {"x", "--targets=//p:t"});
  EXPECT_EQ(outcome.exit_code, kCommandNotRun);
  EXPECT_THAT(outcome.output, HasSubstr("| `//p:t` | flaky |"));
}

TEST_F(CiNoisyTest, TheCommandOutsideBazelRunSaysHowToRunIt) {
  ASSERT_OK_AND_ASSIGN(
      ScriptOutcome outcome,
      RunScript("/usr/bin/env", {"-u", "BUILD_WORKSPACE_DIRECTORY",
                                 ScriptPathFromEnv("CI_NOISY"), "x"}));
  EXPECT_EQ(outcome.exit_code, 2);
  EXPECT_THAT(outcome.output, HasSubstr("bazel run //tools:ci_noisy"));
}

TEST_F(CiNoisyTest, TheCommandWithoutANameSaysItsUsage) {
  for (const std::vector<std::string> &args :
       {std::vector<std::string>{},
        std::vector<std::string>{"--targets=//p:t"}}) {
    ScriptOutcome outcome = Command(workspace_, args);
    EXPECT_EQ(outcome.exit_code, 2);
    EXPECT_THAT(outcome.output, HasSubstr("usage: ci_noisy NAME"));
  }
}

}  // namespace
}  // namespace dcfs
