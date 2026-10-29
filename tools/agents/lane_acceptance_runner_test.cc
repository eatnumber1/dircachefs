// SPDX-License-Identifier: MIT
// LauncherRunner (lane_acceptance_runner.h) in a QEMU guest, over fake
// launchers (shell scripts): what it passes to the launcher, how it reads the
// output, the status stream and the exit status, and the kill path with the
// processes below the launcher. The real launcher and bubblewrap on the host
// are what the acceptance check itself runs.
#include "tools/agents/lane_acceptance_runner.h"

#include <fcntl.h>
#include <sys/stat.h>

#include <cstdlib>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/agents/lane_acceptance.h"

namespace dcfs::lane_acceptance {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::Ge;
using ::testing::HasSubstr;

constexpr mode_t kExecutableMode = 0755;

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
    const char *tmp = std::getenv("TEST_TMPDIR");
    ASSERT_NE(tmp, nullptr);
    dir_ = absl::StrCat(tmp, "/runner.", syscalls::getpid());
    testonly::RemoveAll(dir_);
    ASSERT_THAT(syscalls::mkdir(dir_, 0755), IsOk());
  }
  void TearDown() override { testonly::RemoveAll(dir_); }

  std::string Script(std::string_view name, std::string_view text) {
    std::string path = absl::StrCat(dir_, "/", name);
    absl::StatusOr<FileDescriptor> fd =
        syscalls::open(path, O_WRONLY | O_CREAT | O_TRUNC, kExecutableMode);
    EXPECT_THAT(fd, IsOk());
    EXPECT_THAT(syscalls::write(*fd, text.data(), text.size()), IsOk());
    EXPECT_THAT(syscalls::chmod(path, kExecutableMode), IsOk());
    return path;
  }

  LauncherRunner RunnerFor(const std::string &launcher) {
    return LauncherRunner({.launcher = launcher,
                           .bwrap = "/pinned/bwrap",
                           .home = "/home/u",
                           .lane = "/scratch/lane",
                           .rootfs = "/scratch/cache/key",
                           .bazel_cache = "/scratch/bazel-cache"});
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
  EXPECT_THAT(response.output, HasSubstr("arg=--rootfs=/scratch/cache/key\n"));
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

}  // namespace
}  // namespace dcfs::lane_acceptance
