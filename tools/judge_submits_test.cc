// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How the history job's step goes on, and ends, when its commands pass, refuse
// or cannot run. history_gate_test runs the step over a repository.
#include "tools/judge_submits.h"

#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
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
using ::testing::Contains;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

// Every command passes but the ones it is told of.
class FakeHost : public CiHost {
 public:
  absl::StatusOr<CiProcessResult> Run(std::span<const std::string> argv,
                                      bool) override {
    calls.push_back(absl::StrJoin(argv, " "));
    if (!cannot_run.empty() && absl::StrContains(calls.back(), cannot_run)) {
      return InternalErrorBuilder() << "no such program";
    }
    bool refused = !refuses.empty() && absl::EndsWith(calls.back(), refuses);
    return CiProcessResult{.exit_code = refused ? 1 : 0, .output = "fork\n"};
  }
  absl::Status MakeDirectories(std::string_view) override {
    return absl::OkStatus();
  }
  absl::StatusOr<std::string> WriteTemporaryFile(std::string_view) override {
    return InternalErrorBuilder() << "no temporary file";
  }
  void RemoveFile(std::string_view) override {}
  absl::StatusOr<std::string> ReadFile(std::string_view) override {
    return InternalErrorBuilder() << "no file";
  }
  absl::Status WriteFile(std::string_view, std::string_view, OldText) override {
    return absl::OkStatus();
  }
  absl::Status KeepTestLogs(std::string_view) override {
    return absl::OkStatus();
  }
  std::string AcceleratorLine() override { return ""; }
  void Out(std::string_view) override {}
  void Err(std::string_view text) override { err += text; }

  std::string cannot_run;  // in the command
  std::string refuses;     // the end of the command

  std::vector<std::string> calls;
  std::string err;
};

PushedRange TwoSubmits() {
  return {.start = "base",
          .tip = "tip",
          .submits = "first tip",
          .temporary = "/runner"};
}

TEST(JudgeSubmitsTest, TheStepPassesIfEverySubmitDoes) {
  FakeHost host;
  EXPECT_EQ(JudgeSubmits(TwoSubmits(), host), 0) << host.err;
  EXPECT_THAT(host.err, IsEmpty());
}

TEST(JudgeSubmitsTest, ARefusedSubmitFailsTheStepWhereverItIs) {
  for (std::string_view refused :
       {"--pushed base first", "--pushed first tip"}) {
    FakeHost host;
    host.refuses = refused;
    EXPECT_EQ(JudgeSubmits(TwoSubmits(), host), 1) << refused;
    EXPECT_THAT(host.calls,
                Contains("/runner/history_gate --local --pushed base first"));
    EXPECT_THAT(host.calls,
                Contains("/runner/history_gate --local --pushed first tip"));
  }
}

TEST(JudgeSubmitsTest, ACommandThatCannotRunFailsTheStep) {
  for (std::string_view command :
       {"rev-parse", "checkout", "--script_path", "--pushed"}) {
    FakeHost host;
    host.cannot_run = command;
    EXPECT_EQ(JudgeSubmits(TwoSubmits(), host), 1) << command;
    EXPECT_THAT(host.err, HasSubstr("no such program")) << command;
  }
  FakeHost host;
  host.refuses = "base^{commit}";
  host.cannot_run = "merge-base";
  PushedRange range = {.start = "base",
                       .tip = "tip",
                       .pull_request = true,
                       .temporary = "/runner"};
  EXPECT_EQ(JudgeSubmits(range, host), 1);
  EXPECT_THAT(host.err, HasSubstr("no such program"));
}

// The command `BUILD_WORKSPACE_DIRECTORY=workspace judge_submits`, without the
// variables of the step, which no test has.
ScriptOutcome Command(const std::string &workspace) {
  std::vector<std::pair<std::string, std::string>> environment = {
      {"PATH", "/nonexistent-ci-path"},
      {"BUILD_WORKSPACE_DIRECTORY", workspace}};
  absl::StatusOr<ScriptOutcome> run = RunScript(
      ScriptPathFromEnv("JUDGE_SUBMITS"), {}, {.environment = environment});
  EXPECT_THAT(run, IsOk());
  return run.ok() ? *run : ScriptOutcome{.exit_code = -1};
}

TEST(JudgeSubmitsTest, TheCommandSaysWhyItJudgedNothing) {
  ScriptOutcome no_checkout = Command("/no/checkout");
  EXPECT_EQ(no_checkout.exit_code, 1);
  EXPECT_THAT(no_checkout.output, HasSubstr("/no/checkout"));
  ASSERT_OK_AND_ASSIGN(std::string checkout, ScriptNewDirectory("checkout"));
  ScriptOutcome no_range = Command(checkout);
  EXPECT_EQ(no_range.exit_code, 1);
  EXPECT_THAT(no_range.output, HasSubstr("history: "));
}

}  // namespace
}  // namespace dcfs
