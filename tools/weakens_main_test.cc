// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The command's exit contract (tools/weakens_main.cc), over a fake git on PATH.
#include <fcntl.h>

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "weakens/command_runner.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr char kTool[] = "/test/data/weakens_tool_static";
constexpr char kFakeBin[] = "/tmp/weakens-bin";
constexpr char kWorkspace[] = "/tmp/weakens-workspace";
constexpr char kOtherWorkspace[] = "/tmp/weakens-other";
constexpr char kCalls[] = "/tmp/weakens-calls";
constexpr char kDiff[] = "/tmp/weakens-diff";
// The letters and the paths of the files that the fake git says changed.
constexpr char kChanged[] = "/tmp/weakens-changed";
constexpr char kNewTest[] = ":new_test.cc";
constexpr char kMessage[] = "/tmp/weakens-message";
// chosen: the usual executable/directory mode, rwxr-xr-x.
constexpr mode_t kExecutableMode = 0755;

// The files that a commit loosens in one of the tests.
constexpr char kLoosenedList[] = ":test/qemu/guest/io_budgets.txt";
constexpr char kLoosenedSkips[] = ":a/skips.bzl";

constexpr char kGitFails[] = "/tmp/weakens-git-fails";
constexpr char kDeletedTest[] =
    "diff --git a/dcfs/x_test.cc b/dcfs/x_test.cc\n"
    "--- a/dcfs/x_test.cc\n"
    "+++ b/dcfs/x_test.cc\n"
    "@@ -1 +0,0 @@\n"
    "-TEST(Suite, Removed) {}\n";

absl::Status WriteExecutable(const std::string &path, std::string_view text) {
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      BackingOpenat(DirFd::kCwd, path, O_CREAT | O_TRUNC | O_WRONLY,
                    kExecutableMode));
  RETURN_IF_ERROR(BackingWrite(fd, text.data(), text.size()).status());
  return BackingFchmod(fd, kExecutableMode);
}

absl::StatusOr<std::string> ReadFile(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  return ReadAll(fd);
}

// The file that holds the fake git's answer to `command`.
std::string AnswerFile(std::string_view command) {
  if (command == "diff") return kChanged;
  return command == "diff-tree" ? kDiff : kMessage;
}

// Invoked through the git symlink, this executable answers a one-commit slice.
absl::Status FakeGit(std::string_view command, std::string_view argument) {
  if (syscalls::stat(kGitFails).ok()) {
    return absl::InternalError("git failed");
  }
  ASSIGN_OR_RETURN(std::string cwd, syscalls::getcwd());
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      BackingOpenat(DirFd::kCwd, kCalls, O_CREAT | O_APPEND | O_WRONLY,
                    kExecutableMode));
  std::string call = absl::StrCat("git ", command, " (in ", cwd, ")\n");
  RETURN_IF_ERROR(BackingWrite(fd, call.data(), call.size()).status());
  if (command == "rev-parse") {
    absl::PrintF("aaaa\n");
    return absl::OkStatus();
  }
  if (command == "rev-list") return absl::OkStatus();
  if (command == "show" && argument.ends_with(":tools/weakens.conf")) {
    absl::PrintF("judge | the judge of weakens.conf\n");
    return absl::OkStatus();
  }
  if (command == "show" && argument.ends_with(kLoosenedList)) {
    absl::PrintF("read calls %d\n", absl::StrContains(argument, "^:") ? 1 : 2);
    return absl::OkStatus();
  }
  if (command == "show" && argument.ends_with(kLoosenedSkips)) {
    absl::PrintF("x_test(\n    name = \"x\",\n%s)\n",
                 absl::StrContains(argument, "^:")
                     ? ""
                     : "    expected_skips = {\"a\": \"why\"},\n");
    return absl::OkStatus();
  }
  if (command == "show" && argument.ends_with(kNewTest)) {
    absl::PrintF("TEST(S, A) { a(); }\n");
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(std::string text, ReadFile(AnswerFile(command)));
  absl::PrintF("%s", text);
  return absl::OkStatus();
}

class MainTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // The directories may remain from an earlier case in this guest.
    BackingMkdirat(DirFd::kCwd, kFakeBin, kExecutableMode).IgnoreError();
    BackingMkdirat(DirFd::kCwd, kWorkspace, kExecutableMode).IgnoreError();
    BackingMkdirat(DirFd::kCwd, kOtherWorkspace, kExecutableMode).IgnoreError();
    syscalls::unlink(kCalls).IgnoreError();
    syscalls::unlink(kGitFails).IgnoreError();
    std::string git = absl::StrCat(kFakeBin, "/git");
    syscalls::unlink(git).IgnoreError();
    ASSERT_OK_AND_ASSIGN(std::string executable,
                         syscalls::readlink("/proc/self/exe"));
    ASSERT_THAT(syscalls::symlink(executable, git), IsOk());
    ASSERT_THAT(WriteExecutable(kDiff, ""), IsOk());
    ASSERT_THAT(WriteExecutable(kChanged, ""), IsOk());
    ASSERT_THAT(WriteExecutable(kMessage, "process: remove test\n"), IsOk());
  }

  static absl::StatusOr<CommandResult> Tool(
      const std::vector<std::string> &flags) {
    std::vector<std::string> argv = {
        "env", absl::StrCat("PATH=", kFakeBin, ":/bin"),
        absl::StrCat("BUILD_WORKSPACE_DIRECTORY=", kWorkspace), kTool};
    argv.insert(argv.end(), flags.begin(), flags.end());
    ProcessRunner runner("/bin");
    return runner.Run(argv);
  }

  // The tool without BUILD_WORKSPACE_DIRECTORY and with `env` added. The rest
  // of the environment stays: it holds LLVM_PROFILE_FILE, which the coverage
  // run reads the tool's profile from.
  static absl::StatusOr<CommandResult> ToolWithEnv(
      const std::vector<std::string> &env,
      const std::vector<std::string> &flags) {
    std::vector<std::string> argv = {"env", "-u", "BUILD_WORKSPACE_DIRECTORY"};
    argv.insert(argv.end(), env.begin(), env.end());
    argv.emplace_back(absl::StrCat("PATH=", kFakeBin, ":/bin"));
    argv.emplace_back(kTool);
    argv.insert(argv.end(), flags.begin(), flags.end());
    ProcessRunner runner("/bin");
    return runner.Run(argv);
  }

  static absl::StatusOr<std::string> Calls() { return ReadFile(kCalls); }
};

TEST_F(MainTest, AnAcceptedSliceExitsZeroAndPrintsTheReport) {
  ASSERT_OK_AND_ASSIGN(CommandResult result, Tool({"--first=A", "--last=B"}));
  EXPECT_EQ(result.exit_code, 0) << result.output;
  EXPECT_THAT(result.output, HasSubstr("weakens: ACCEPTED"));
  EXPECT_THAT(result.output, HasSubstr("slice: aaaa..aaaa"));
  EXPECT_THAT(result.output, HasSubstr("no findings"));
  ASSERT_OK_AND_ASSIGN(std::string calls, Calls());
  EXPECT_THAT(calls, HasSubstr(absl::StrCat("(in ", kWorkspace, ")")));
}

TEST_F(MainTest, ADeletedTestWithoutATrailerExitsThree) {
  ASSERT_THAT(WriteExecutable(kDiff, kDeletedTest), IsOk());
  ASSERT_OK_AND_ASSIGN(CommandResult result, Tool({"--first=A", "--last=B"}));
  EXPECT_EQ(result.exit_code, 3) << result.output;
  EXPECT_THAT(result.output, HasSubstr("weakens: REJECTED"));
  EXPECT_THAT(result.output, HasSubstr("deleted test case: Suite.Removed"));
  EXPECT_THAT(result.output, HasSubstr("the judge of weakens.conf"));
}

TEST_F(MainTest, ALoosenedListAndANewSkipAreRefused) {
  ASSERT_THAT(WriteExecutable(kDiff,
                              "diff --git a/test/qemu/guest/io_budgets.txt "
                              "b/test/qemu/guest/io_budgets.txt\n"
                              "--- a/test/qemu/guest/io_budgets.txt\n"
                              "+++ b/test/qemu/guest/io_budgets.txt\n"
                              "@@ -1 +1 @@\n-read calls 1\n+read calls 2\n"
                              "diff --git a/a/skips.bzl b/a/skips.bzl\n"
                              "--- a/a/skips.bzl\n"
                              "+++ b/a/skips.bzl\n"
                              "@@ -2,0 +3 @@\n"
                              "+    expected_skips = {\"a\": \"why\"},\n"),
              IsOk());
  ASSERT_OK_AND_ASSIGN(CommandResult result, Tool({"--first=A", "--last=B"}));
  EXPECT_EQ(result.exit_code, 3) << result.output;
  EXPECT_THAT(result.output, HasSubstr("test/qemu/guest/io_budgets.txt"));
  EXPECT_THAT(result.output, HasSubstr("an added skip"));
}

TEST_F(MainTest, TheWorkspaceFlagOverridesTheEnvironmentAndKeepsTheRefusal) {
  ASSERT_THAT(WriteExecutable(kDiff, kDeletedTest), IsOk());
  ASSERT_OK_AND_ASSIGN(CommandResult result,
                       Tool({"--first=A", "--last=B",
                             absl::StrCat("--workspace=", kOtherWorkspace)}));
  EXPECT_EQ(result.exit_code, 3) << result.output;
  EXPECT_THAT(result.output, HasSubstr("weakens: REJECTED"));
  ASSERT_OK_AND_ASSIGN(std::string calls, Calls());
  EXPECT_THAT(calls, HasSubstr(absl::StrCat("(in ", kOtherWorkspace, ")")));
  EXPECT_THAT(calls, Not(HasSubstr(absl::StrCat("(in ", kWorkspace, ")"))));
}

TEST_F(MainTest, AWeakensTrailerWithAReasonExitsZero) {
  ASSERT_THAT(WriteExecutable(kDiff, kDeletedTest), IsOk());
  ASSERT_THAT(
      WriteExecutable(kMessage,
                      "process: remove test\n\nWeakens: duplicate case\n"),
      IsOk());
  ASSERT_OK_AND_ASSIGN(CommandResult result, Tool({"--first=A", "--last=B"}));
  EXPECT_EQ(result.exit_code, 0) << result.output;
  EXPECT_THAT(result.output, HasSubstr("weakens: ACCEPTED"));
  EXPECT_THAT(result.output, HasSubstr("Weakens: duplicate case"));
}

// No proof, and none tried: it starts the tool, which starts git.
TEST_F(MainTest, ANewTestThatIsNoProofAndSaysNoReasonExitsThree) {
  using std::string_view_literals::operator""sv;
  ASSERT_THAT(WriteExecutable(kChanged, "A\0new_test.cc\0"sv), IsOk());
  ASSERT_OK_AND_ASSIGN(CommandResult result, Tool({"--first=A", "--last=B"}));
  EXPECT_EQ(result.exit_code, 3) << result.output;
  EXPECT_THAT(result.output, HasSubstr("weakens: ACCEPTED"));
  EXPECT_THAT(result.output, HasSubstr("new_test.cc:1: the new test S.A"));
}

// No proof, and none tried: as above.
TEST_F(MainTest, AGitThatCannotNameTheChangedFilesIsNoVerdict) {
  ASSERT_THAT(syscalls::unlink(kChanged), IsOk());
  ASSERT_OK_AND_ASSIGN(CommandResult result, Tool({"--first=A", "--last=B"}));
  EXPECT_EQ(result.exit_code, 2) << result.output;
  EXPECT_THAT(result.output, HasSubstr("git diff --name-status"));
  EXPECT_THAT(result.output, Not(HasSubstr("ACCEPTED")));
}

TEST_F(MainTest, NoWorkspaceAnywhereChecksTheCurrentDirectory) {
  // A variable that only starts with the name is not the variable.
  ASSERT_OK_AND_ASSIGN(CommandResult result,
                       ToolWithEnv({"BUILD_WORKSPACE_DIRECTORY_X=/nowhere"},
                                   {"--first=A", "--last=B"}));
  EXPECT_EQ(result.exit_code, 0) << result.output;
  EXPECT_THAT(result.output, HasSubstr("weakens: ACCEPTED"));
  ASSERT_OK_AND_ASSIGN(std::string calls, Calls());
  EXPECT_THAT(calls, Not(HasSubstr("/nowhere")));
}

TEST_F(MainTest, AWorkspaceThatCannotBeEnteredIsNoVerdictExitTwo) {
  ASSERT_OK_AND_ASSIGN(
      CommandResult result,
      Tool({"--first=A", "--last=B", "--workspace=/tmp/weakens-missing"}));
  EXPECT_EQ(result.exit_code, 2) << result.output;
  EXPECT_THAT(result.output, HasSubstr("/tmp/weakens-missing"));
  EXPECT_THAT(result.output, Not(HasSubstr("ACCEPTED")));
}

TEST_F(MainTest, AMissingFirstIsNoVerdictExitTwo) {
  ASSERT_OK_AND_ASSIGN(CommandResult result, Tool({"--last=B"}));
  EXPECT_EQ(result.exit_code, 2) << result.output;
  EXPECT_THAT(result.output, HasSubstr("the slice's commits must be named"));
  EXPECT_THAT(result.output, Not(HasSubstr("ACCEPTED")));
}

TEST_F(MainTest, APositionalArgumentIsAUsageErrorExitTwo) {
  ASSERT_OK_AND_ASSIGN(CommandResult result,
                       Tool({"--first=A", "--last=B", "stray"}));
  EXPECT_EQ(result.exit_code, 2) << result.output;
  EXPECT_THAT(result.output, HasSubstr("usage: weakens_tool"));
}

TEST_F(MainTest, AnUnknownFlagIsAbseilsExitOne) {
  ASSERT_OK_AND_ASSIGN(CommandResult result, Tool({"--bogus"}));
  EXPECT_EQ(result.exit_code, 1) << result.output;
}

TEST_F(MainTest, AFailingGitIsNoVerdictNeverAPass) {
  ASSERT_THAT(WriteExecutable(kGitFails, ""), IsOk());
  ASSERT_OK_AND_ASSIGN(CommandResult result, Tool({"--first=A", "--last=B"}));
  EXPECT_EQ(result.exit_code, 2) << result.output;
  EXPECT_THAT(result.output, HasSubstr("git failed"));
  EXPECT_THAT(result.output, Not(HasSubstr("ACCEPTED")));
}

}  // namespace
}  // namespace dcfs

// The fake git shares the test executable so the guest needs no interpreter.
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc escapes.
int main(int argc, char **argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> args(argv_span.begin(), argv_span.end());
  if (args.front() == "git") {
    absl::Status result = dcfs::FakeGit(args[1], args.back());
    if (!result.ok()) {
      absl::FPrintF(stderr, "%s\n", result.ToString());
      return 1;
    }
    return 0;
  }
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
