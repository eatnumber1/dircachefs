// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Tests of the test-first command as a program (tools/test_first_main.cc): its
// flags, exit codes and environment, with a fake git and bazel on PATH.
#include <fcntl.h>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/process_runner.h"
#include "tools/test_first.h"

namespace dcfs::test_first {
namespace {

using ::absl_testing::IsOk;
using ::testing::Contains;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::StartsWith;

constexpr char kTool[] = "/test/data/test_first_tool_static";
constexpr char kFakeBin[] = "/tmp/fake-bin";
// The gate the tool is given (--bazel_gate): the tool runs it with python3 and
// never reads it, so a file that exists is enough in a guest with no Python.
constexpr char kGateDirectory[] = "/tmp/fake-gate";
constexpr char kGate[] = "/tmp/fake-gate/bazel_gate.py";
// While this file exists the fake python3 fails as the gate does when it
// cannot run Bazel.
constexpr char kGateRefuses[] = "/tmp/fake-gate-refuses";
constexpr char kCalls[] = "/tmp/fake-calls";
constexpr char kWorkspace[] = "/tmp/fake-workspace";
constexpr char kGraph[] = "/tmp/fake-graph.xml";
constexpr char kList[] = "/tmp/fake-list.txt";
// What Bazel built before the tool ran: //dcfs:x_test has the file in its srcs.
constexpr char kGraphXml[] =
    "    <rule class=\"x\" location=\"l\" name=\"//dcfs:x_test\">\n"
    "        <list name=\"srcs\">\n"
    "            <label value=\"//dcfs:x_test.cc\"/>\n"
    "        </list>\n"
    "        <rule-input name=\"//dcfs:x_test.cc\"/>\n"
    "    </rule>\n";
constexpr char kListText[] = "//dcfs:x_test\n";

// The mode of the programs and directories the tests make. chosen: the usual
// one, rwxr-xr-x.
constexpr mode_t kExecutableMode = 0755;

// A git that answers the commands of a one-commit slice whose first commit
// adds a test, a python3 that stands for the gate with a bazel behind it
// (`python3 -I GATE bazel test ...`), whose tests fail, and a plain bazel that
// the tool must never run; all log what they were run with, and git where.
constexpr char kFakeGit[] = R"sh(#!/bin/sh
echo "git $* (in $(pwd))" >> /tmp/fake-calls
case "$1 $2" in
  "rev-parse --abbrev-ref") echo main ;;
  "rev-parse --verify") echo aaaa ;;
  "-c core.quotePath=false")
    case "$3 $4" in
      "diff-tree --no-commit-id") printf 'A\tdcfs/x_test.cc\n' ;;
    esac ;;
esac
)sh";
constexpr char kFakeBazel[] = R"sh(#!/bin/sh
echo "bazel $*" >> /tmp/fake-calls
case "$1" in
  test) echo "//dcfs:x_test FAILED in 1s"; exit 3 ;;
esac
)sh";
// The gate's own refusal, as bazel_gate.py prints it: exit 1, the code of a
// failed Bazel build too.
constexpr char kFakeGatedBazel[] = R"sh(#!/bin/sh
echo "python3 $*" >> /tmp/fake-calls
if [ -e /tmp/fake-gate-refuses ]; then
  echo "bazel_gate: refusing to run /w/bin/bazel: it is a script that runs bazel_gate" >&2
  exit 1
fi
case "$4" in
  test) echo "//dcfs:x_test FAILED in 1s"; exit 3 ;;
esac
)sh";

absl::Status WriteExecutable(const std::string &path, std::string_view text) {
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      backing::Openat(DirFd::Cwd(), path, O_CREAT | O_TRUNC | O_WRONLY,
                      kExecutableMode));
  RETURN_IF_ERROR(backing::Write(fd, text.data(), text.size()).status());
  return backing::Fchmod(fd, kExecutableMode);
}

class MainTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // The directories may be there from an earlier test of this run.
    backing::Mkdirat(DirFd::Cwd(), kFakeBin, kExecutableMode).IgnoreError();
    backing::Mkdirat(DirFd::Cwd(), kWorkspace, kExecutableMode).IgnoreError();
    backing::Mkdirat(DirFd::Cwd(), kGateDirectory, kExecutableMode)
        .IgnoreError();
    syscalls::unlink(kCalls).IgnoreError();
    syscalls::unlink(kGateRefuses).IgnoreError();
    ASSERT_THAT(WriteExecutable(absl::StrCat(kFakeBin, "/git"), kFakeGit),
                IsOk());
    ASSERT_THAT(WriteExecutable(absl::StrCat(kFakeBin, "/bazel"), kFakeBazel),
                IsOk());
    ASSERT_THAT(
        WriteExecutable(absl::StrCat(kFakeBin, "/python3"), kFakeGatedBazel),
        IsOk());
    ASSERT_THAT(WriteExecutable(kGate, "# the gate\n"), IsOk());
    ASSERT_THAT(WriteExecutable(kGraph, kGraphXml), IsOk());
    ASSERT_THAT(WriteExecutable(kList, kListText), IsOk());
  }

  // Runs the tool with the fake git, bazel and python3 first on PATH, in an
  // environment that has BUILD_WORKSPACE_DIRECTORY (as `bazel run` sets), and
  // the files of the graph and the gate that `bazel run` passes.
  static absl::StatusOr<CommandResult> Tool(std::vector<std::string> flags) {
    flags.push_back(absl::StrCat("--bazel_gate=", kGate));
    return ToolWithoutGate(std::move(flags));
  }

  // As `Tool`, with the flags alone: no gate unless they name one.
  static absl::StatusOr<CommandResult> ToolWithoutGate(
      std::vector<std::string> flags) {
    std::vector<std::string> argv = {
        "env", absl::StrCat("PATH=", kFakeBin, ":/bin"),
        absl::StrCat("BUILD_WORKSPACE_DIRECTORY=", kWorkspace), kTool};
    argv.insert(argv.end(), flags.begin(), flags.end());
    argv.push_back(absl::StrCat("--test_graph=", kGraph));
    argv.push_back(absl::StrCat("--test_list=", kList));
    ProcessRunner runner("/bin");
    return runner.Run(argv);
  }

  static std::string Calls() {
    absl::StatusOr<std::string> calls = ReadFile(kCalls);
    return calls.ok() ? *calls : std::string();
  }

  // The commands the fakes logged, one per line.
  static std::vector<std::string> CallLines() {
    return absl::StrSplit(Calls(), '\n', absl::SkipEmpty());
  }

  static absl::StatusOr<std::string> ReadFile(const std::string &path) {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     backing::Openat(DirFd::Cwd(), path, O_RDONLY));
    return ReadAll(fd);
  }
};

TEST_F(MainTest, AnUnknownFlagIsAbseilsExitOne) {
  ASSERT_OK_AND_ASSIGN(CommandResult result, Tool({"--bogus"}));
  EXPECT_EQ(result.exit_code, 1);
}

TEST_F(MainTest, APositionalArgumentIsAUsageErrorExitTwo) {
  ASSERT_OK_AND_ASSIGN(CommandResult result,
                       Tool({"--first=A", "--last=B", "stray"}));
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_THAT(result.output, HasSubstr("usage: test_first_tool"));
}

TEST_F(MainTest, AMissingFirstIsAUsageErrorExitTwo) {
  ASSERT_OK_AND_ASSIGN(CommandResult result, Tool({"--last=B"}));
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_THAT(result.output, HasSubstr("usage: test_first_tool"));
}

TEST_F(MainTest, BazelFlagsArriveAsSeparateArguments) {
  ASSERT_OK_AND_ASSIGN(
      CommandResult result,
      Tool({"--first=A", "--last=B", "--bazel_flag=--config=fast,--jobs=2"}));
  EXPECT_EQ(result.exit_code, 0) << result.output;  // fails first: accepted
  EXPECT_THAT(Calls(), HasSubstr("--curses=no --config=fast --jobs=2 "
                                 "//dcfs:x_test"));
  // The graph is a declared, cached build output (test_graph.h), not a query.
  EXPECT_THAT(Calls(), Not(HasSubstr("bazel query")));
}

TEST_F(MainTest, TestsOnlyFilesAndTheBazelLogAreFlagsOfTheTool) {
  constexpr char kLog[] = "/tmp/fake-bazel-log";
  ASSERT_OK_AND_ASSIGN(
      CommandResult result,
      Tool({"--first=A", "--last=B", "--tests_only_files=dcfs/y_test.cc",
            absl::StrCat("--bazel_log=", kLog)}));
  EXPECT_EQ(result.exit_code, 0) << result.output;
  ASSERT_OK_AND_ASSIGN(std::string log, ReadFile(kLog));
  EXPECT_THAT(log, HasSubstr("//dcfs:x_test FAILED in 1s"));
}

TEST_F(MainTest, TheWorkspaceDefaultsToBuildWorkspaceDirectory) {
  ASSERT_OK_AND_ASSIGN(CommandResult result, Tool({"--first=A", "--last=B"}));
  EXPECT_EQ(result.exit_code, 0) << result.output;
  EXPECT_THAT(Calls(), HasSubstr(absl::StrCat("(in ", kWorkspace, ")")));
}

TEST_F(MainTest, TheWorkspaceFlagBeatsTheEnvironment) {
  backing::Mkdirat(DirFd::Cwd(), "/tmp/other", kExecutableMode).IgnoreError();
  ASSERT_OK_AND_ASSIGN(CommandResult result, Tool({"--first=A", "--last=B",
                                                   "--workspace=/tmp/other"}));
  EXPECT_EQ(result.exit_code, 0) << result.output;
  EXPECT_THAT(Calls(), HasSubstr("(in /tmp/other)"));
  EXPECT_THAT(Calls(), Not(HasSubstr(absl::StrCat("(in ", kWorkspace, ")"))));
}

TEST_F(MainTest, BazelTestRunsThroughTheGateAndNeverPlain) {
  ASSERT_OK_AND_ASSIGN(CommandResult result, Tool({"--first=A", "--last=B"}));
  EXPECT_EQ(result.exit_code, 0) << result.output;
  EXPECT_THAT(CallLines(),
              Contains(StartsWith(absl::StrCat(
                  "python3 -I ", kGate,
                  " bazel test --keep_going --test_output=errors "))));
  EXPECT_THAT(CallLines(), Not(Contains(StartsWith("bazel "))));
}

TEST_F(MainTest, TheGatePathIsAbsoluteBeforeTheWorkspaceIsEntered) {
  // `bazel run` gives the runfiles path, relative to where the tool starts.
  ASSERT_OK_AND_ASSIGN(std::string started_in, syscalls::getcwd());
  // Back to where the test started however it ends: an ASSERT_ returns from
  // the test at once, and the tests after it would run in /tmp.
  absl::Cleanup restore = [&started_in] {
    EXPECT_THAT(syscalls::chdir(started_in), IsOk());
  };
  ASSERT_THAT(syscalls::chdir("/tmp"), IsOk());
  ASSERT_OK_AND_ASSIGN(
      CommandResult result,
      ToolWithoutGate(
          {"--first=A", "--last=B", "--bazel_gate=fake-gate/bazel_gate.py"}));
  EXPECT_EQ(result.exit_code, 0) << result.output;
  EXPECT_THAT(
      CallLines(),
      Contains(StartsWith(absl::StrCat("python3 -I ", kGate, " bazel test "))));
}

TEST_F(MainTest, NoGateIsAUsageErrorExitTwoAndRunsNothing) {
  ASSERT_OK_AND_ASSIGN(CommandResult result,
                       ToolWithoutGate({"--first=A", "--last=B"}));
  EXPECT_EQ(result.exit_code, 2) << result.output;
  EXPECT_THAT(result.output, HasSubstr("--bazel_gate=FILE"));
  EXPECT_THAT(CallLines(), IsEmpty());
}

TEST_F(MainTest, AGateThatDoesNotExistIsNoVerdictAndRunsNothing) {
  ASSERT_OK_AND_ASSIGN(
      CommandResult result,
      ToolWithoutGate({"--first=A", "--last=B",
                       "--bazel_gate=/nonexistent/bazel_gate.py"}));
  EXPECT_EQ(result.exit_code, 2) << result.output;
  EXPECT_THAT(result.output, HasSubstr("/nonexistent/bazel_gate.py"));
  EXPECT_THAT(CallLines(), IsEmpty());
}

TEST_F(MainTest, AGateThatCannotRunBazelIsNoVerdictNeverAPass) {
  ASSERT_THAT(WriteExecutable(kGateRefuses, ""), IsOk());
  ASSERT_OK_AND_ASSIGN(CommandResult result, Tool({"--first=A", "--last=B"}));
  EXPECT_EQ(result.exit_code, 2) << result.output;
  EXPECT_THAT(result.output, HasSubstr("bazel_gate: refusing to run"));
  EXPECT_THAT(result.output, Not(HasSubstr("ACCEPTED")));
}

}  // namespace
}  // namespace dcfs::test_first
