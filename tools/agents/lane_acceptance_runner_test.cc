// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// LauncherRunner (lane_acceptance_runner.h) in a QEMU guest, over fake
// launchers (shell scripts): what it passes to the launcher, how it reads the
// output, the status stream and the exit status, and the kill path with the
// processes below the launcher. The real launcher and bubblewrap on the host
// are what the acceptance check itself runs.
#include "tools/agents/lane_acceptance_runner.h"

#include <sys/types.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/agents/lane_acceptance.h"
#include "tools/agents/testonly/lane_sandbox_guest.h"

namespace dcfs::lane_acceptance {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::Ge;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

constexpr mode_t kExecutableMode = 0755;
constexpr mode_t kDirectoryMode = 0755;
constexpr mode_t kDataMode = 0644;
// What git exits with after a fatal error: die() in git's usage.c exits 128
// (git's own source, not read in this checkout).
constexpr int kGitFatal = 128;

// Runs what follows `--` in its arguments, as the launcher runs its command.
constexpr char kRunsTheCommand[] = R"sh(#!/bin/sh
while [ "$1" != -- ]; do shift; done
shift
exec "$@"
)sh";

// Prints its arguments, one per line.
constexpr char kPrintsItsArguments[] = R"sh(#!/bin/sh
for arg in "$@"; do echo "arg=$arg"; done
)sh";

// A launcher whose command leaves a child below it that ends when the
// launcher dies (it reads a fifo only the launcher holds open), says ready,
// and waits for input.
constexpr char kHoldsAChild[] = R"sh(#!/bin/sh
f="${TEST_TMPDIR:-/tmp}/fifo.$$"
mkfifo "$f" || exit 90
cat < "$f" > /dev/null &
exec 4> "$f"
rm -f "$f"
echo ready
exec cat
)sh";

// A launcher whose command does not start.
constexpr char kNeverReady[] = R"sh(#!/bin/sh
echo "bash: not found"
exit 127
)sh";

class RunnerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = absl::StrCat(::testing::TempDir(), "/runner.", syscalls::getpid());
    testonly::RemoveAll(dir_);
    ASSERT_THAT(syscalls::mkdir(dir_, kDirectoryMode), IsOk());
  }
  void TearDown() override { testonly::RemoveAll(dir_); }

  std::string Script(std::string_view name, std::string_view text) {
    std::string path = absl::StrCat(dir_, "/", name);
    EXPECT_THAT(testonly::WriteFile(path, text, kExecutableMode), IsOk());
    return path;
  }

  static LauncherRunner RunnerFor(const std::string &launcher) {
    return LauncherRunner({.launcher = launcher,
                           .bwrap = "/pinned/bwrap",
                           .home = "/home/u",
                           .lane = "/scratch/lane",
                           .bazel_cache = "/scratch/bazel-cache",
                           .gate_slots = "/scratch/gate-slots"});
  }

  std::string dir_;
};

TEST_F(RunnerTest, ReadsOutputAndErrorAndTheExitStatus) {
  LauncherRunner runner = RunnerFor(Script("run", kRunsTheCommand));
  ASSERT_OK_AND_ASSIGN(
      Response response,
      runner.Run({.name = "x",
                  .command = {"sh", "-c", "echo out; echo err >&2; exit 3"}}));
  EXPECT_EQ(response.exit_status, 3);
  EXPECT_EQ(response.output, "out\nerr\n");
  EXPECT_EQ(response.status_stream, "");
}

TEST_F(RunnerTest, ASignalIsReportedAsMinusTheSignal) {
  LauncherRunner runner = RunnerFor(Script("run", kRunsTheCommand));
  ASSERT_OK_AND_ASSIGN(
      Response response,
      runner.Run({.name = "x", .command = {"sh", "-c", "kill -KILL $$"}}));
  EXPECT_EQ(response.exit_status, -9);
}

TEST_F(RunnerTest, TheStatusStreamIsDescriptorNineOfTheLauncher) {
  LauncherRunner runner = RunnerFor(Script("run", kRunsTheCommand));
  ASSERT_OK_AND_ASSIGN(
      Response response,
      runner.Run({.name = "x",
                  .command = {"sh", "-c", "echo '{status}' >&9; echo out"},
                  .status_stream = true}));
  EXPECT_EQ(response.exit_status, 0);
  EXPECT_EQ(response.status_stream, "{status}\n");
  EXPECT_EQ(response.output, "out\n");
}

TEST_F(RunnerTest, StandardInputIsDevNull) {
  LauncherRunner runner = RunnerFor(Script("run", kRunsTheCommand));
  ASSERT_OK_AND_ASSIGN(Response response,
                       runner.Run({.name = "x", .command = {"cat"}}));
  EXPECT_EQ(response.exit_status, 0);
  EXPECT_EQ(response.output, "");
}

TEST_F(RunnerTest, TheLauncherGetsTheFlagsOfLauncherArgv) {
  LauncherRunner runner = RunnerFor(Script("print", kPrintsItsArguments));
  ASSERT_OK_AND_ASSIGN(
      Response response,
      runner.Run({.name = "x", .command = {"git", "--version"}, .kvm = true}));
  EXPECT_THAT(response.output, HasSubstr("arg=--bwrap=/pinned/bwrap\n"));
  EXPECT_THAT(response.output, HasSubstr("arg=--lane=/scratch/lane\n"));
  // The launcher has no image to be given: it runs on the host's root.
  EXPECT_THAT(response.output, Not(HasSubstr("--rootfs")));
  EXPECT_THAT(response.output,
              HasSubstr("arg=--gate_slots=/scratch/gate-slots\n"));
  EXPECT_THAT(response.output, HasSubstr("arg=--devices=/dev/kvm\n"));
  EXPECT_THAT(response.output, HasSubstr("arg=--\narg=git\narg=--version\n"));
}

TEST_F(RunnerTest, ALauncherThatCannotBeExecutedExits127WithTheReason) {
  LauncherRunner runner = RunnerFor(dir_ + "/missing");
  ASSERT_OK_AND_ASSIGN(Response response,
                       runner.Run({.name = "x", .command = {"true"}}));
  EXPECT_EQ(response.exit_status, 127);
  EXPECT_THAT(response.output, HasSubstr("execv"));
}

TEST_F(RunnerTest, SigkillOfTheLauncherEndsTheProcessesBelowIt) {
  LauncherRunner runner = RunnerFor(Script("holds", kHoldsAChild));
  ASSERT_OK_AND_ASSIGN(KillReport report, runner.KillPath());
  EXPECT_TRUE(report.launcher_killed);
  EXPECT_THAT(report.watched, Ge(1u));
  EXPECT_EQ(report.survivors, 0u);
}

TEST_F(RunnerTest, APayloadThatDoesNotStartIsAnErrorNotAPass) {
  LauncherRunner runner = RunnerFor(Script("never", kNeverReady));
  EXPECT_THAT(runner.KillPath(), StatusIs(absl::StatusCode::kFailedPrecondition,
                                          HasSubstr("did not start")));
}

TEST_F(RunnerTest, ALauncherThatEndsBeforeSayingReadyIsAnError) {
  LauncherRunner runner = RunnerFor(Script("silent", "#!/bin/sh\nexit 0\n"));
  EXPECT_THAT(runner.KillPath(), StatusIs(absl::StatusCode::kUnavailable));
}

// RunInSandbox over a fake launcher that prints its arguments: every check
// then fails on its own wrong answer, which is what these tests read.
class SandboxRunTest : public RunnerTest {
 protected:
  void SetUp() override {
    RunnerTest::SetUp();
    scratch_ = dir_ + "/scratch";
    ASSERT_THAT(syscalls::mkdir(scratch_, kDirectoryMode), IsOk());
    workspace_ = dir_ + "/workspace";
    ASSERT_THAT(syscalls::mkdir(workspace_, kDirectoryMode), IsOk());
    // A host that has bazel but not a cgroup or /dev/kvm; the default paths
    // are the real host's, which the test must not depend on.
    ASSERT_THAT(testonly::WriteFile(dir_ + "/bazel", "", kExecutableMode),
                IsOk());
    run_ = {.launcher = Script("launcher", kPrintsItsArguments),
            .bwrap = "/pinned/bwrap",
            .home = "/home/u",
            .scratch = scratch_,
            .workspace = workspace_,
            .host = {.cgroup = dir_ + "/no-cgroup",
                     .kvm = dir_ + "/no-kvm",
                     .bazel = dir_ + "/bazel"}};
  }

  static const CheckResult *Find(const std::vector<CheckResult> &results,
                                 std::string_view name) {
    for (const CheckResult &result : results) {
      if (result.name == name) return &result;
    }
    return nullptr;
  }

  std::string scratch_, workspace_;
  SandboxRun run_;
};

TEST_F(SandboxRunTest, RunsEveryCheckThroughTheLauncherWithTheScratchsPaths) {
  run_.keep_scratch = true;
  std::vector<CheckResult> results;
  ASSERT_THAT(RunInSandbox(run_, results), IsOk());
  std::vector<std::string> names;
  names.reserve(results.size());
  for (const CheckResult &result : results) {
    names.push_back(result.name);
  }
  // The opt-in kvm check is not among them.
  EXPECT_THAT(names, ElementsAre("shell", "git", "python", "tar", "identity",
                                 "cgroup", "exit", "status", "kill", "bazel"));
  const CheckResult *shell = Find(results, "shell");
  ASSERT_NE(shell, nullptr);
  EXPECT_THAT(shell->detail, HasSubstr("--bwrap=/pinned/bwrap"));
  EXPECT_THAT(shell->detail, HasSubstr("--home=/home/u"));
  EXPECT_THAT(shell->detail,
              HasSubstr(absl::StrCat("--lane=", scratch_, "/lane")));
  EXPECT_THAT(shell->detail, HasSubstr(absl::StrCat("--bazel_cache=", scratch_,
                                                    "/bazel-cache")));
  // The launcher's own default would be the host gates' slots.
  EXPECT_THAT(shell->detail, HasSubstr(absl::StrCat("--gate_slots=", scratch_,
                                                    "/gate-slots")));
  EXPECT_THAT(shell->detail, Not(HasSubstr("--devices")));
}

TEST_F(SandboxRunTest, TheKvmFlagAddsTheKvmCheck) {
  ASSERT_THAT(testonly::WriteFile(dir_ + "/no-kvm", "", kExecutableMode),
              IsOk());
  run_.kvm = true;
  std::vector<CheckResult> results;
  ASSERT_THAT(RunInSandbox(run_, results), IsOk());
  const CheckResult *kvm = Find(results, "kvm");
  ASSERT_NE(kvm, nullptr);
  EXPECT_THAT(kvm->detail, HasSubstr("--devices=/dev/kvm"));
}

TEST_F(SandboxRunTest, TheWorkspacesBazelVersionIsWhatTheBazelCheckExpects) {
  ASSERT_THAT(
      testonly::WriteFile(workspace_ + "/.bazelversion", "9.2.0\n", kDataMode),
      IsOk());
  std::vector<CheckResult> results;
  ASSERT_THAT(RunInSandbox(run_, results), IsOk());
  const CheckResult *bazel = Find(results, "bazel");
  ASSERT_NE(bazel, nullptr);
  EXPECT_THAT(bazel->detail, HasSubstr("expected bazel 9.2.0"));
}

TEST_F(SandboxRunTest, NoVersionFileOrNoWorkspaceLeavesTheBazelCheckNoAnswer) {
  std::vector<CheckResult> results;
  ASSERT_THAT(RunInSandbox(run_, results), IsOk());
  const CheckResult *no_file = Find(results, "bazel");
  ASSERT_NE(no_file, nullptr);
  EXPECT_EQ(no_file->outcome, Outcome::kFail);
  EXPECT_THAT(no_file->detail, HasSubstr("no Bazel version file"));

  // The scratch of the first run is gone; make it again for the second.
  ASSERT_THAT(syscalls::mkdir(scratch_, kDirectoryMode), IsOk());
  run_.workspace = "";
  results.clear();
  ASSERT_THAT(RunInSandbox(run_, results), IsOk());
  const CheckResult *no_workspace = Find(results, "bazel");
  ASSERT_NE(no_workspace, nullptr);
  EXPECT_THAT(no_workspace->detail, HasSubstr("no Bazel version file"));
}

TEST_F(SandboxRunTest, TheScratchIsRemovedAfterTheRunUnlessKept) {
  // What the sandbox leaves in the scratch besides the layout: a directory
  // below a directory, and a file in each.
  ASSERT_THAT(syscalls::mkdir(scratch_ + "/made", kDirectoryMode), IsOk());
  ASSERT_THAT(syscalls::mkdir(scratch_ + "/made/below", kDirectoryMode),
              IsOk());
  ASSERT_THAT(testonly::WriteFile(scratch_ + "/made/file", "1", kDataMode),
              IsOk());
  ASSERT_THAT(
      testonly::WriteFile(scratch_ + "/made/below/file", "1", kDataMode),
      IsOk());
  // A link out of the scratch is removed and not followed.
  ASSERT_THAT(syscalls::symlink(workspace_, scratch_ + "/made/link"), IsOk());
  ASSERT_THAT(testonly::WriteFile(workspace_ + "/kept", "1", kDataMode),
              IsOk());
  std::vector<CheckResult> results;
  ASSERT_THAT(RunInSandbox(run_, results), IsOk());
  EXPECT_THAT(syscalls::stat(scratch_), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(ListDirectory(workspace_), IsOkAndHolds(Contains("kept")));

  ASSERT_THAT(syscalls::mkdir(scratch_, kDirectoryMode), IsOk());
  run_.keep_scratch = true;
  ASSERT_THAT(RunInSandbox(run_, results), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> kept, ListDirectory(scratch_));
  EXPECT_THAT(kept, ElementsAre("bazel-cache", "gate-slots", "lane"));
}

TEST_F(SandboxRunTest, AFailedLayoutIsAnErrorAndTheScratchIsStillRemoved) {
  ASSERT_THAT(syscalls::mkdir(scratch_ + "/lane", kDirectoryMode), IsOk());
  std::vector<CheckResult> results;
  EXPECT_THAT(RunInSandbox(run_, results),
              StatusIs(absl::StatusCode::kAlreadyExists));
  EXPECT_THAT(results, IsEmpty());
  EXPECT_THAT(syscalls::stat(scratch_), StatusIs(absl::StatusCode::kNotFound));
}

class GitWorkspaceTest : public RunnerTest {
 protected:
  // A GitWorkspace over a fake git (a shell script): `rev-parse` prints a
  // commit and exits `rev_exit_`; `status` prints `status_text_` and exits
  // `status_exit_`; every call's arguments are appended to `log_`.
  GitWorkspace MakeWorkspace(const std::string &commit = "") {
    log_ = dir_ + "/log";
    std::string script = absl::StrCat(
        "#!/bin/sh\necho \"$*\" >> ", log_, "\ncase \"$*\" in\n",
        "  *rev-parse*) echo 0123456789abcdef0123456789abcdef01234567; exit ",
        rev_exit_, " ;;\n  *status*) printf '%s' '", status_text_, "'; exit ",
        status_exit_, " ;;\nesac\nexit 99\n");
    return {Script("git", script), "/the/workspace", commit};
  }

  std::string status_text_;
  int status_exit_ = 0;
  int rev_exit_ = 0;
  std::string log_;
};

TEST_F(GitWorkspaceTest, ACleanTreeHasNothingInItsStatus) {
  GitWorkspace workspace = MakeWorkspace();
  ASSERT_OK_AND_ASSIGN(WorkspaceState state, workspace.State());
  EXPECT_EQ(state.commit, "0123456789abcdef0123456789abcdef01234567");
  EXPECT_TRUE(state.clean);
}

TEST_F(GitWorkspaceTest, AnyStatusLineMakesTheTreeDirty) {
  status_text_ = "?? docs/plan/notes/zz-dirty-probe.md\n";
  GitWorkspace workspace = MakeWorkspace();
  ASSERT_OK_AND_ASSIGN(WorkspaceState state, workspace.State());
  EXPECT_FALSE(state.clean);
}

TEST_F(GitWorkspaceTest, AsksGitInTheWorkspaceForThePorcelainStatus) {
  GitWorkspace workspace = MakeWorkspace();
  ASSERT_THAT(workspace.State(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string log, testonly::ReadFileToString(log_));
  EXPECT_THAT(log, HasSubstr("-C /the/workspace rev-parse HEAD"));
  EXPECT_THAT(log, HasSubstr("-C /the/workspace status --porcelain"));
}

TEST_F(GitWorkspaceTest, ACommitGivenIsUsedButTheTreeIsStillAsked) {
  status_text_ = " M a\n";
  GitWorkspace workspace =
      MakeWorkspace("fedcba9876543210fedcba9876543210fedcba98");
  ASSERT_OK_AND_ASSIGN(WorkspaceState state, workspace.State());
  EXPECT_EQ(state.commit, "fedcba9876543210fedcba9876543210fedcba98");
  EXPECT_FALSE(state.clean);
}

TEST_F(GitWorkspaceTest, AGitThatFailsIsAnErrorNotClean) {
  status_exit_ = kGitFatal;
  GitWorkspace failing_status = MakeWorkspace();
  EXPECT_THAT(failing_status.State(),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  status_exit_ = 0;
  rev_exit_ = kGitFatal;
  GitWorkspace failing_revision = MakeWorkspace();
  EXPECT_THAT(failing_revision.State(),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

TEST_F(GitWorkspaceTest, AGitThatCannotStartIsAnError) {
  // RunProgram's child exits 127 when it cannot execute the program
  // (dcfs/subprocess.h), which is a failure of git like any other.
  GitWorkspace workspace("/no/such/git", "/the/workspace", "");
  EXPECT_THAT(workspace.State(),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

}  // namespace
}  // namespace dcfs::lane_acceptance
