// SPDX-License-Identifier: MIT
// Tests of the test-first command as a program (tools/test_first_main.cc): its
// flags, exit codes and environment, with a fake git and bazel on PATH.
#include <fcntl.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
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
using ::testing::HasSubstr;
using ::testing::Not;

constexpr char kTool[] = "/test/data/test_first_tool_static";
constexpr char kFakeBin[] = "/tmp/fake-bin";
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
// adds a test, and a bazel whose tests fail; both log what they were run
// with, and git where.
constexpr char kFakeGit[] = R"sh(#!/bin/sh
echo "git $* (in $(pwd))" >> /tmp/fake-calls
case "$1 $2" in
  "rev-parse --abbrev-ref") echo main ;;
  "rev-parse --verify") echo aaaa ;;
  "diff-tree --no-commit-id") printf 'A\tdcfs/x_test.cc\n' ;;
esac
)sh";
constexpr char kFakeBazel[] = R"sh(#!/bin/sh
echo "bazel $*" >> /tmp/fake-calls
case "$1" in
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
    syscalls::unlink(kCalls).IgnoreError();
    ASSERT_THAT(WriteExecutable(absl::StrCat(kFakeBin, "/git"), kFakeGit),
                IsOk());
    ASSERT_THAT(WriteExecutable(absl::StrCat(kFakeBin, "/bazel"), kFakeBazel),
                IsOk());
    ASSERT_THAT(WriteExecutable(kGraph, kGraphXml), IsOk());
    ASSERT_THAT(WriteExecutable(kList, kListText), IsOk());
  }

  // Runs the tool with the fake git and bazel first on PATH, in an
  // environment that has BUILD_WORKSPACE_DIRECTORY (as `bazel run` sets), and
  // the files of the graph that `bazel run` passes.
  static absl::StatusOr<CommandResult> Tool(std::vector<std::string> flags) {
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
  EXPECT_EQ(result.exit_code, 3) << result.output;  // the fake's tests fail
  EXPECT_THAT(Calls(), HasSubstr("--curses=no --config=fast --jobs=2 "
                                 "//dcfs:x_test"));
  // The graph is a declared, cached build output (test_graph.h), not a query.
  EXPECT_THAT(Calls(), Not(HasSubstr("bazel query")));
}

TEST_F(MainTest, TheWorkspaceDefaultsToBuildWorkspaceDirectory) {
  ASSERT_OK_AND_ASSIGN(CommandResult result, Tool({"--first=A", "--last=B"}));
  EXPECT_EQ(result.exit_code, 3) << result.output;
  EXPECT_THAT(Calls(), HasSubstr(absl::StrCat("(in ", kWorkspace, ")")));
}

TEST_F(MainTest, TheWorkspaceFlagBeatsTheEnvironment) {
  backing::Mkdirat(DirFd::Cwd(), "/tmp/other", kExecutableMode).IgnoreError();
  ASSERT_OK_AND_ASSIGN(CommandResult result, Tool({"--first=A", "--last=B",
                                                   "--workspace=/tmp/other"}));
  EXPECT_EQ(result.exit_code, 3) << result.output;
  EXPECT_THAT(Calls(), HasSubstr("(in /tmp/other)"));
  EXPECT_THAT(Calls(), Not(HasSubstr(absl::StrCat("(in ", kWorkspace, ")"))));
}

}  // namespace
}  // namespace dcfs::test_first
