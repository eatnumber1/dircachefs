// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// captured_run as a rule starts it. The programs it runs here are itself, whose
// usage line and status 2 are known, and true(1) and cat(1).
#include "tools/captured_run.h"

#include <sys/resource.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::StartsWith;

class CapturedRunTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(directory_, ScriptNewDirectory("captured"));
  }

  // The exit status of captured_run with `flags` before the program `argv`.
  int Start(std::vector<std::string> flags,
            const std::vector<std::string> &argv) {
    flags.push_back("--output=" + Output());
    flags.emplace_back("--");
    flags.insert(flags.end(), argv.begin(), argv.end());
    absl::StatusOr<ScriptOutcome> outcome = RunScript(program_, flags, {});
    if (!outcome.ok()) {
      ADD_FAILURE() << outcome.status();
      return -1;
    }
    shown_ = outcome->output;
    return outcome->exit_code;
  }
  std::string Output() const { return directory_ + "/output"; }

  std::string directory_;
  std::string shown_;  // what the last Start printed
  std::string program_ = ScriptPathFromEnv("CAPTURED_RUN");
};

TEST_F(CapturedRunTest, AProgramThatPassesLeavesItsOutput) {
  EXPECT_THAT(ScriptWriteFile(directory_ + "/text", "one\ntwo\n"), IsOk());
  EXPECT_EQ(Start({}, {"/bin/cat", directory_ + "/text"}), 0);
  EXPECT_THAT(ScriptReadFile(Output()), IsOkAndHolds("one\ntwo\n"));
  // With nothing on its standard input.
  EXPECT_EQ(Start({}, {"/bin/cat"}), 0);
  EXPECT_THAT(ScriptReadFile(Output()), IsOkAndHolds(""));
}

TEST_F(CapturedRunTest, AStatusOverTheHighestIsAFailure) {
  EXPECT_EQ(Start({"--max_status=1"}, {program_}), 2);
  EXPECT_THAT(ScriptReadFile(Output()), IsOkAndHolds(HasSubstr("usage: ")));
  // Bazel deletes the file of a failed action, so the output is shown as well.
  EXPECT_THAT(shown_, HasSubstr("usage: "));
  EXPECT_EQ(Start({"--max_status=2"}, {program_}), 0);
  EXPECT_EQ(shown_, "");
}

TEST_F(CapturedRunTest, AStatusLineMakesTheStatusAnAnswer) {
  EXPECT_EQ(Start({"--status_prefix=status: "}, {program_}), 0);
  EXPECT_THAT(ScriptReadFile(Output()),
              IsOkAndHolds(AllOf(StartsWith("captured_run: "),
                                 HasSubstr("\nstatus: 2\n"))));
}

TEST_F(CapturedRunTest, AVerdictSaysWhetherTheTextIsThere) {
  std::string verdict = directory_ + "/verdict";
  EXPECT_EQ(
      Start({"--verdict=" + verdict, "--find=PROGRAM ARG..."}, {program_}), 0);
  EXPECT_THAT(ScriptReadFile(verdict), IsOkAndHolds("status=2 found=true\n"));
  EXPECT_EQ(Start({"--verdict=" + verdict, "--find=x"}, {"/bin/true"}), 0);
  EXPECT_THAT(ScriptReadFile(verdict), IsOkAndHolds("status=0 found=false\n"));
}

TEST_F(CapturedRunTest, ADeathBySignalIsAShellsStatus) {
  EXPECT_EQ(Start({}, {"/bin/sh", "-c", "kill -9 $$"}), 137);
}

TEST_F(CapturedRunTest, AProgramThatIsNotThereIsAShellsStatus) {
  EXPECT_EQ(Start({"--max_status=1"}, {directory_ + "/absent"}), 127);
}

TEST_F(CapturedRunTest, AnOutputThatCannotBeWrittenIsAnError) {
  CapturedRun run = {.argv = {"/bin/true"}, .output = directory_ + "/no/file"};
  EXPECT_THAT(RunCaptured(run), StatusIs(absl::StatusCode::kNotFound));
  run = {.argv = {"/bin/true"},
         .output = Output(),
         .verdict = directory_ + "/no/file",
         .find = "x"};
  EXPECT_THAT(RunCaptured(run), StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(CapturedRunTest, AProgramThatCannotBeStartedIsAnError) {
  ASSERT_OK_AND_ASSIGN(struct rlimit before,
                       syscalls::getrlimit(RLIMIT_NOFILE));
  // No descriptor is left for the program's output.
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE,
                                  {.rlim_cur = 0, .rlim_max = before.rlim_max}),
              IsOk());
  absl::StatusOr<int> status =
      RunCaptured({.argv = {"/bin/true"}, .output = Output()});
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, before), IsOk());
  EXPECT_THAT(status, StatusIs(absl::StatusCode::kResourceExhausted));
}

TEST(ParseCapturedRunTest, RefusesWhatIsNoCommand) {
  for (const std::vector<std::string> &bad :
       std::vector<std::vector<std::string>>{
           {},
           {"--output=o"},
           {"--output=o", "--"},
           {"--", "a"},
           {"--output=o", "--other=1", "--", "a"},
           {"--output=o", "--max_status=x", "--", "a"},
           {"--output=o", "--verdict=v", "--", "a"},
           {"--output=o", "--find=f", "--", "a"}}) {
    EXPECT_THAT(ParseCapturedRun(bad),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
}

}  // namespace
}  // namespace dcfs
