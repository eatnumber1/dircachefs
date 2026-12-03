// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The spool_runner program in a guest: its usage, its lock, one pass over a
// spool with --once, and a kill of the program in the middle of a merge.
// GitOperations and the Runner are spool_git_test's and spool_runner_test's;
// this is the program around them.

#include <fcntl.h>
// NOLINTNEXTLINE(modernize-deprecated-headers): SIGKILL is defined here.
#include <signal.h>
// WIFEXITED, WEXITSTATUS, WIFSIGNALED, WTERMSIG and setenv(3):
// misc-include-cleaner attributes them to this C header (docs/style.md, "A
// POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): they are defined here.
#include <stdlib.h>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/agents/spool_runner.h"

namespace dcfs::spool {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::HasSubstr;
using ::testing::Not;

// Where qemu_cc_test puts the test's data in the guest
// (test/qemu/qemu_cc_test.bzl), and the guest's busybox
// (tools/agents/testonly/lane_sandbox_guest.h, kGuestBusybox).
constexpr std::string_view kProgram = "/test/data/spool_runner_main";
constexpr std::string_view kGitArchive = "/test/data/lane_sandbox_git.tar";
constexpr std::string_view kKillingGit = "/test/data/killing_git";
constexpr std::string_view kMergeLaneFake = "/test/data/merge_lane_fake";
constexpr std::string_view kBusybox = "/bin/busybox";
// Alpine's git, at its own path once the archive is unpacked into "/".
constexpr std::string_view kGit = "/usr/bin/git";
constexpr std::string_view kId = "1730412345123456789-4242-3";
constexpr mode_t kDirMode = 0700;
constexpr mode_t kFileMode = 0644;

class SpoolRunnerMainTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(root_,
                         syscalls::mkdtemp("/tmp/spool_runner_main.XXXXXX"));
    spool_ = root_ + "/spool";
    ASSERT_THAT(syscalls::mkdir(spool_, kDirMode), IsOk());
  }

  void TearDown() override { testonly::RemoveAll(root_); }

  // The program's exit status and its output, both streams.
  struct Exit {
    int code = -1;
    std::string output;
  };

  static Exit Run(std::vector<std::string> args) {
    ProgramRun run = RunToItsEnd(std::move(args));
    EXPECT_TRUE(WIFEXITED(run.wait_status));
    return {.code = WEXITSTATUS(run.wait_status),
            .output = std::move(run.output)};
  }

  // The program run with `args` to its end, however it ends.
  static ProgramRun RunToItsEnd(std::vector<std::string> args) {
    std::vector<std::string> argv = {std::string(kProgram)};
    argv.insert(argv.end(), args.begin(), args.end());
    absl::StatusOr<ProgramRun> run =
        RunProgram(kProgram, argv, Capture::kOutput);
    EXPECT_THAT(run, IsOk());
    if (!run.ok()) return {.wait_status = -1};
    return *std::move(run);
  }

  // The flags of a runner over this spool, then `more`. The repositories are
  // not there: the tests' requests are refused by their fields, before any
  // git runs.
  std::vector<std::string> Flags(std::vector<std::string> more = {}) const {
    std::vector<std::string> flags = {"--spool=" + spool_,
                                      "--main_checkout=" + root_ + "/main",
                                      "--runner_checkout=" + root_ + "/runner",
                                      "--lanes=" + root_ + "/lanes", "--once"};
    flags.insert(flags.end(), more.begin(), more.end());
    return flags;
  }

  std::string root_;
  std::string spool_;
};

TEST_F(SpoolRunnerMainTest, AMissingDirectoryIsAUsageError) {
  Exit run = Run({"--spool=" + spool_, "--once"});
  EXPECT_EQ(run.code, 2);
  EXPECT_THAT(run.output, HasSubstr("usage: spool_runner --spool=DIR"));
  Exit extra = Run(Flags({"stray-argument"}));
  EXPECT_EQ(extra.code, 2);
}

TEST_F(SpoolRunnerMainTest, OnceAnswersWhatWaitsAndExits) {
  ASSERT_THAT(syscalls::mkdir(spool_ + "/incoming", kDirMode), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor request,
      syscalls::open(absl::StrCat(spool_, "/incoming/", kId, ".json"),
                     O_WRONLY | O_CREAT | O_EXCL, kFileMode));
  std::string text = absl::StrCat(
      R"({"id":")", kId, R"(","kind":"check","lane":"1","branch":"main"})");
  ASSERT_THAT(backing::Write(request, text.data(), text.size()), IsOk());
  ASSERT_THAT(request.Close(), IsOk());

  Exit run = Run(Flags());

  EXPECT_EQ(run.code, 0) << run.output;
  EXPECT_THAT(testonly::ReadFileToString(
                  absl::StrCat(spool_, "/answers/", kId, ".json")),
              IsOkAndHolds(HasSubstr(R"(branch must not be \"main\")")));
}

TEST_F(SpoolRunnerMainTest, ASecondRunnerIsRefused) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor lock, LockSpool(spool_));
  Exit run = Run(Flags());
  EXPECT_EQ(run.code, 1);
  EXPECT_THAT(run.output, HasSubstr("another runner holds"));
}

TEST_F(SpoolRunnerMainTest, ASpoolThatIsNotThereIsAnError) {
  testonly::RemoveAll(spool_);
  Exit run = Run(Flags());
  EXPECT_EQ(run.code, 1);
  EXPECT_THAT(run.output, HasSubstr("spool.lock"));
}

// The program over real repositories: main, a lane cloned from it with a
// step branch, and the runner's own clone, with Alpine's git, unpacked into
// the guest's root once.
class SpoolRunnerMainGitTest : public SpoolRunnerMainTest {
 protected:
  static void SetUpTestSuite() {
    // The identity of the reflog entries merge_lane's git writes; without
    // one, git looks up the host's name, which takes seconds in the guest
    // (spool_git_test).
    // NOLINTBEGIN(concurrency-mt-unsafe): the test has one thread here.
    ASSERT_EQ(setenv("GIT_COMMITTER_NAME", "Spool Test", 1), 0);
    ASSERT_EQ(setenv("GIT_COMMITTER_EMAIL", "spool@example.invalid", 1), 0);
    // NOLINTEND(concurrency-mt-unsafe)
    if (syscalls::stat(kGit).ok()) return;
    std::vector<std::string> tar = {
        "busybox", "tar", "-xf", std::string(kGitArchive), "-C", "/"};
    absl::StatusOr<ProgramRun> unpacked =
        RunProgram(kBusybox, tar, Capture::kOutput);
    ASSERT_THAT(unpacked, IsOk());
    ASSERT_EQ(unpacked->wait_status, 0) << unpacked->output;
  }

  void SetUp() override {
    SpoolRunnerMainTest::SetUp();
    if (HasFatalFailure()) return;
    main_ = root_ + "/main";
    lanes_ = root_ + "/lanes";
    std::string lane = lanes_ + "/lane-1";
    ASSERT_THAT(syscalls::mkdir(main_, 0755), IsOk());
    ASSERT_THAT(syscalls::mkdir(lanes_, 0755), IsOk());
    Git(main_, {"init", "-q", "-b", "main"});
    WriteFile(main_ + "/a.txt", "a\n");
    Git(main_, {"add", "a.txt"});
    Git(main_, {"commit", "-q", "-m", "base"});
    Git(root_, {"clone", "-q", main_, lane});
    Git(lane, {"checkout", "-q", "-b", "feature"});
    WriteFile(lane + "/b.txt", "b\n");
    Git(lane, {"add", "b.txt"});
    Git(lane, {"commit", "-q", "-m", "feature"});
    Git(root_, {"clone", "-q", main_, lanes_ + "/runner"});
    base_ = Git(main_, {"rev-parse", "HEAD"});
    feature_ = Git(lane, {"rev-parse", "HEAD"});
    ASSERT_THAT(syscalls::mkdir(spool_ + "/incoming", kDirMode), IsOk());
    WriteFile(
        absl::StrCat(spool_, "/incoming/", kId, ".json"),
        absl::StrCat(R"({"id":")", kId,
                     R"(","kind":"merge","lane":"1","branch":"feature"})"));
  }

  // The flags of a runner over these repositories, with `git` as its git.
  std::vector<std::string> GitFlags(std::string_view git) const {
    return {
        "--spool=" + spool_,
        "--main_checkout=" + main_,
        "--runner_checkout=" + lanes_ + "/runner",
        "--lanes=" + lanes_,
        absl::StrCat("--git=", git),
        absl::StrCat("--merge_lane=", kMergeLaneFake, ",", kGit, ",", lanes_),
        "--once"};
  }

  // `git -C directory ARGS...`, which must exit 0: its output, trimmed.
  static std::string Git(const std::string &directory,
                         const std::vector<std::string> &args) {
    std::vector<std::string> argv = {std::string(kGit),
                                     "-c",
                                     "user.name=Spool Test",
                                     "-c",
                                     "user.email=spool@example.invalid",
                                     "-C",
                                     directory};
    argv.insert(argv.end(), args.begin(), args.end());
    absl::StatusOr<ProgramRun> run = RunProgram(kGit, argv, Capture::kOutput);
    EXPECT_THAT(run, IsOk());
    if (!run.ok()) return "";
    EXPECT_EQ(run->wait_status, 0) << args.front() << ": " << run->output;
    return std::string(absl::StripTrailingAsciiWhitespace(run->output));
  }

  static void WriteFile(const std::string &path, std::string_view text) {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor fd,
        syscalls::open(path, O_WRONLY | O_CREAT | O_TRUNC, kFileMode));
    ASSERT_THAT(backing::Write(fd, text.data(), text.size()), IsOk());
    ASSERT_THAT(fd.Close(), IsOk());
  }

  std::string main_;
  std::string lanes_;
  std::string base_;
  std::string feature_;
};

// The program killed with SIGKILL in the middle of a merge request, right
// after its git moved main and before it recorded that (killing_git): the
// restarted program finds main at the recorded commit and grants. A restart
// that refused would be the model's restart_refuses_merged.
TEST_F(SpoolRunnerMainGitTest, AProgramKilledMidMergeGrantsWhenItRestarts) {
  std::string answer = absl::StrCat(spool_, "/answers/", kId, ".json");

  ProgramRun killed = RunToItsEnd(GitFlags(kKillingGit));

  ASSERT_TRUE(WIFSIGNALED(killed.wait_status)) << killed.output;
  EXPECT_EQ(WTERMSIG(killed.wait_status), SIGKILL);
  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/main"}), feature_);
  EXPECT_THAT(testonly::ReadFileToString(answer), Not(IsOk()));
  EXPECT_THAT(
      testonly::ReadFileToString(absl::StrCat(spool_, "/work/", kId, ".json")),
      IsOkAndHolds(HasSubstr(R"("stage":"published")")));

  Exit restarted = Run(GitFlags(kGit));

  EXPECT_EQ(restarted.code, 0) << restarted.output;
  EXPECT_THAT(testonly::ReadFileToString(answer),
              IsOkAndHolds(HasSubstr(R"("verdict":"granted")")));
  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/main"}), feature_);
  EXPECT_NE(feature_, base_);
}

}  // namespace
}  // namespace dcfs::spool
