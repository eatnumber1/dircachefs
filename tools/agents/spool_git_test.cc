// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The merge runner's real Operations (spool_git.h) over real git repositories
// in a QEMU guest: a main checkout, a lane cloned from it with a step branch,
// and the runner's own clone (plan note
// docs/plan/notes/lane-containment-deploy-2026-10-31.md, section 8a). The
// guest has no git of its own: the test unpacks Alpine's git and its closure
// (//tools/agents:lane_sandbox_git.tar) into the guest's root once. merge_lane
// is a stand-in (testonly/merge_lane_fake.cc) that fetches the lane's branch
// into the directory it runs in and fast-forwards it, as the real one does in
// the runner's checkout, and refuses a branch whose name starts with
// "refused".

#include "tools/agents/spool_git.h"

#include <fcntl.h>
// NOLINTNEXTLINE(modernize-deprecated-headers): SIGKILL is defined here.
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>  // W_EXITCODE
// include-cleaner looks for setenv(3) in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): it is defined there.
#include <stdlib.h>
#include <sys/types.h>

#include <cerrno>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/agents/spool.pb.h"
#include "tools/agents/spool_runner.h"

namespace dcfs::spool {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

// Where qemu_cc_test puts the test's data in the guest
// (test/qemu/qemu_cc_test.bzl), and the guest's busybox
// (tools/agents/testonly/lane_sandbox_guest.h, kGuestBusybox).
constexpr std::string_view kGitArchive = "/test/data/lane_sandbox_git.tar";
constexpr std::string_view kBusybox = "/bin/busybox";
// Alpine's git, at its own path once the archive is unpacked into "/".
constexpr std::string_view kGit = "/usr/bin/git";
// The test's programs, in its data (BUILD.bazel).
constexpr std::string_view kMergeLaneFake = "/test/data/merge_lane_fake";
constexpr std::string_view kDyingGit = "/test/data/dying_git";
constexpr std::string_view kRacingGit = "/test/data/racing_git";
constexpr std::string_view kRecordingHook = "/test/data/recording_hook";
constexpr mode_t kFileMode = 0644;

void WriteFile(const std::string &path, std::string_view text,
               mode_t mode = kFileMode) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      syscalls::open(path, O_WRONLY | O_CREAT | O_TRUNC, mode));
  ASSERT_THAT(backing::Write(fd, text.data(), text.size()), IsOk());
  ASSERT_THAT(fd.Close(), IsOk());
}

SpoolRequest Request(std::string_view kind, std::string_view branch,
                     std::string_view name = "") {
  SpoolRequest request;
  request.set_id("1730412345123456789-4242-3");
  request.set_kind(std::string(kind));
  request.set_lane("1");
  request.set_branch(std::string(branch));
  request.set_name(std::string(name));
  return request;
}

class SpoolGitTest : public ::testing::Test {
 protected:
  // Once per guest, not per fixture: a second copy does not fit in the
  // guest's root.
  static void SetUpTestSuite() {
    // The identity of every reflog entry merge_lane's git writes (the
    // runner's own git gets its own). Without one, git takes "the fully
    // qualified hostname" (git-commit(1), "COMMIT INFORMATION"), and each
    // command that wrote a reflog took 5 s longer in the guest, which has no
    // DNS.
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
    ASSERT_OK_AND_ASSIGN(root_,
                         syscalls::mkdtemp("/tmp/spool_git_test.XXXXXX"));
    main_ = root_ + "/main";
    lanes_ = root_ + "/lanes";
    lane_ = lanes_ + "/lane-1";
    runner_ = lanes_ + "/runner";
    ASSERT_THAT(syscalls::mkdir(main_, 0755), IsOk());
    ASSERT_THAT(syscalls::mkdir(lanes_, 0755), IsOk());
    Git(main_, {"init", "-q", "-b", "main"});
    WriteFile(main_ + "/a.txt", "a\n");
    Git(main_, {"add", "a.txt"});
    Git(main_, {"commit", "-q", "-m", "base"});
    Git(root_, {"clone", "-q", main_, lane_});
    Git(lane_, {"checkout", "-q", "-b", "feature"});
    WriteFile(lane_ + "/b.txt", "b\n");
    Git(lane_, {"add", "b.txt"});
    Git(lane_, {"commit", "-q", "-m", "feature"});
    Git(lane_, {"branch", "refused-step", "feature"});
    Git(root_, {"clone", "-q", main_, runner_});
    feature_ = Git(lane_, {"rev-parse", "refs/heads/feature"});
    base_ = Git(main_, {"rev-parse", "refs/heads/main"});
  }

  void TearDown() override { testonly::RemoveAll(root_); }

  GitPaths Paths() const {
    return {
        .git = std::string(kGit),
        .main = main_,
        .runner = runner_,
        .lanes = lanes_,
        .merge_lane = {std::string(kMergeLaneFake), std::string(kGit), lanes_}};
  }

  // `git -C directory ARGS...`, which must exit 0: its output, trimmed.
  static std::string Git(const std::string &directory,
                         const std::vector<std::string> &args) {
    absl::StatusOr<ProgramRun> run = GitRun(directory, args);
    EXPECT_THAT(run, IsOk());
    if (!run.ok()) return "";
    EXPECT_EQ(run->wait_status, 0)
        << absl::StrCat(args.front(), ": ") << run->output;
    return std::string(absl::StripTrailingAsciiWhitespace(run->output));
  }

  static absl::StatusOr<ProgramRun> GitRun(
      const std::string &directory, const std::vector<std::string> &args) {
    std::vector<std::string> argv = {std::string(kGit),
                                     "-c",
                                     "user.name=Spool Test",
                                     "-c",
                                     "user.email=spool@example.invalid",
                                     "-C",
                                     directory};
    argv.insert(argv.end(), args.begin(), args.end());
    return RunProgram(kGit, argv, Capture::kOutput);
  }

  // A GitOperations whose git is dying_git, which sends itself SIGKILL when
  // one of its arguments equals `match`. dying_git reads the variable from the
  // environment the operations hold, copied when it is constructed, so the
  // variable is unset again before this returns.
  std::unique_ptr<GitOperations> OperationsWithGitKilledBy(
      std::string_view match) const {
    // NOLINTBEGIN(concurrency-mt-unsafe): the test has one thread.
    EXPECT_EQ(setenv("DYING_GIT_MATCH", std::string(match).c_str(), 1), 0);
    GitPaths paths = Paths();
    paths.git = std::string(kDyingGit);
    auto operations = std::make_unique<GitOperations>(paths);
    EXPECT_EQ(unsetenv("DYING_GIT_MATCH"), 0);
    // NOLINTEND(concurrency-mt-unsafe)
    return operations;
  }

  // Every ref of main and its FETCH_HEAD, if any: what a refusal must leave as
  // it was (R6 of the plan note).
  std::string MainRefs() const {
    std::string refs = Git(main_, {"for-each-ref"});
    absl::StatusOr<std::string> fetch_head =
        testonly::ReadFileToString(main_ + "/.git/FETCH_HEAD");
    return absl::StrCat(
        refs, "\nFETCH_HEAD: ", fetch_head.ok() ? *fetch_head : "none");
  }

  // Commits a file in main, so that main moves past the lane's base.
  void AdvanceMain() {
    WriteFile(main_ + "/c.txt", "c\n");
    Git(main_, {"add", "c.txt"});
    Git(main_, {"commit", "-q", "-m", "main moves"});
  }

  std::string root_;
  std::string main_;
  std::string lanes_;
  std::string lane_;
  std::string runner_;
  std::string feature_;
  std::string base_;
};

TEST_F(SpoolGitTest, ALaneIsACloneWithARepositoryOfItsOwn) {
  GitOperations ops(Paths());
  EXPECT_THAT(ops.LaneIsClone(1), IsOkAndHolds(true));
  // Absent; a plain directory; a worktree of main (its .git is a file and its
  // objects are main's).
  EXPECT_THAT(ops.LaneIsClone(2), IsOkAndHolds(false));
  ASSERT_THAT(syscalls::mkdir(lanes_ + "/lane-3", 0755), IsOk());
  EXPECT_THAT(ops.LaneIsClone(3), IsOkAndHolds(false));
  Git(main_, {"worktree", "add", "-q", lanes_ + "/lane-4", "-b", "wt"});
  EXPECT_THAT(ops.LaneIsClone(4), IsOkAndHolds(false));
}

TEST_F(SpoolGitTest, BranchesAreLookedUpInTheirOwnRepository) {
  GitOperations ops(Paths());
  EXPECT_THAT(ops.LaneHasBranch(1, "feature"), IsOkAndHolds(true));
  EXPECT_THAT(ops.LaneHasBranch(1, "absent"), IsOkAndHolds(false));
  EXPECT_THAT(ops.LaneHasBranch(2, "feature"), IsOkAndHolds(false));
  EXPECT_THAT(ops.MainHasBranch("main"), IsOkAndHolds(true));
  EXPECT_THAT(ops.MainHasBranch("feature"), IsOkAndHolds(false));
}

TEST_F(SpoolGitTest, ATipThatDescendsFromMainIsAFastForward) {
  GitOperations ops(Paths());
  EXPECT_THAT(ops.IsFastForward(Request("merge", "feature")),
              IsOkAndHolds(true));
  AdvanceMain();
  EXPECT_THAT(ops.IsFastForward(Request("merge", "feature")),
              IsOkAndHolds(false));
  EXPECT_THAT(ops.IsFastForward(Request("merge", "absent")),
              IsOkAndHolds(false));
}

TEST_F(SpoolGitTest, TheCheckRunsInTheRunnersCheckoutResetToMainsTip) {
  // The runner's checkout is left with a stray commit, a changed file and an
  // untracked one (a crash while it was being updated), and main has moved.
  WriteFile(runner_ + "/stray.txt", "stray\n");
  Git(runner_, {"add", "stray.txt"});
  Git(runner_, {"commit", "-q", "-m", "stray"});
  WriteFile(runner_ + "/a.txt", "changed\n");
  WriteFile(runner_ + "/untracked.txt", "untracked\n");
  AdvanceMain();
  std::string before = MainRefs();
  GitOperations ops(Paths());

  ASSERT_OK_AND_ASSIGN(Outcome outcome,
                       ops.MergeLaneCheck(Request("check", "feature")));

  EXPECT_TRUE(outcome.ok) << outcome.tail;
  EXPECT_THAT(outcome.tail, HasSubstr("check passed: lane-1 feature"));
  EXPECT_EQ(Git(runner_, {"rev-parse", "HEAD"}),
            Git(main_, {"rev-parse", "refs/heads/main"}));
  EXPECT_EQ(Git(runner_, {"symbolic-ref", "HEAD"}), "refs/heads/main");
  EXPECT_THAT(Git(runner_, {"status", "--porcelain"}), IsEmpty());
  EXPECT_EQ(MainRefs(), before);
}

TEST_F(SpoolGitTest, AFailedCheckIsRefusedWithTheGatesOutput) {
  GitOperations ops(Paths());
  ASSERT_OK_AND_ASSIGN(Outcome outcome,
                       ops.MergeLaneCheck(Request("check", "refused-step")));
  EXPECT_FALSE(outcome.ok);
  EXPECT_THAT(outcome.tail, HasSubstr("gate: refused-step refused"));
}

// A reset that fails is an error, not a refusal: it does not clear on a
// retry, so the runner stops for the operator.
TEST_F(SpoolGitTest, ARunnerCheckoutThatCannotBeResetIsAnError) {
  testonly::RemoveAll(runner_);
  GitOperations ops(Paths());
  EXPECT_THAT(ops.MergeLaneCheck(Request("check", "feature")),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("the operator must clear it")));
}

// A worktree of main shares main's object store, so merge_lane's fetch there
// would write main (formal/lane_containment.tla, the comment above
// RunnerCrash): the runner stops rather than run in one.
TEST_F(SpoolGitTest, ARunnerCheckoutThatIsAWorktreeOfMainIsAnError) {
  testonly::RemoveAll(runner_);
  Git(main_, {"worktree", "add", "-q", runner_, "-b", "runner"});
  std::string objects_before = Git(main_, {"count-objects", "-v"});
  GitOperations ops(Paths());

  EXPECT_THAT(ops.MergeLaneCheck(Request("check", "feature")),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("shares the main repository")));

  EXPECT_EQ(Git(main_, {"count-objects", "-v"}), objects_before);
}

TEST_F(SpoolGitTest, TheMergeLandsInTheRunnersCheckoutAndLeavesMainAlone) {
  std::string before = MainRefs();
  GitOperations ops(Paths());
  ASSERT_OK_AND_ASSIGN(Outcome check,
                       ops.MergeLaneCheck(Request("merge", "feature")));
  ASSERT_TRUE(check.ok);

  Outcome merged = ops.MergeLaneMerge(Request("merge", "feature"));

  EXPECT_TRUE(merged.ok) << merged.tail;
  EXPECT_EQ(merged.commit, feature_);
  EXPECT_THAT(merged.tail, HasSubstr("merged: lane-1 feature"));
  EXPECT_EQ(Git(runner_, {"rev-parse", "refs/heads/main"}), feature_);
  EXPECT_EQ(MainRefs(), before);
  EXPECT_THAT(ops.MainHasObjects(Request("merge", "feature"), feature_),
              IsOkAndHolds(false));
}

TEST_F(SpoolGitTest, AFailedMergeHasNoCommit) {
  GitOperations ops(Paths());
  Outcome merged = ops.MergeLaneMerge(Request("merge", "refused-step"));
  EXPECT_FALSE(merged.ok);
  EXPECT_THAT(merged.commit, IsEmpty());
  EXPECT_THAT(merged.tail, HasSubstr("gate: refused-step refused"));
}

TEST_F(SpoolGitTest, PublishFetchesObjectsOnlyAndTheFastForwardMovesMain) {
  GitOperations ops(Paths());
  SpoolRequest request = Request("merge", "feature");
  ASSERT_OK_AND_ASSIGN(Outcome check, ops.MergeLaneCheck(request));
  ASSERT_TRUE(check.ok);
  ASSERT_TRUE(ops.MergeLaneMerge(request).ok);

  ASSERT_THAT(ops.PublishObjects(request, feature_), IsOk());

  EXPECT_THAT(ops.MainHasObjects(request, feature_), IsOkAndHolds(true));
  EXPECT_THAT(ops.MainAtCommit(request, feature_), IsOkAndHolds(false));
  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/main"}), base_);
  EXPECT_THAT(testonly::ReadFileToString(main_ + "/.git/FETCH_HEAD"),
              Not(IsOk()));

  ASSERT_THAT(ops.FastForwardMain(request, feature_), IsOk());

  EXPECT_THAT(ops.MainAtCommit(request, feature_), IsOkAndHolds(true));
  EXPECT_THAT(testonly::ReadFileToString(main_ + "/b.txt"), IsOk());
  EXPECT_THAT(Git(main_, {"status", "--porcelain"}), IsEmpty());
  // Retryable: a restart that runs it again after it landed changes nothing.
  EXPECT_THAT(ops.FastForwardMain(request, feature_), IsOk());
  EXPECT_THAT(ops.MainAtCommit(request, feature_), IsOkAndHolds(true));
}

TEST_F(SpoolGitTest, PublishOfACommitTheRunnerDoesNotHaveFails) {
  GitOperations ops(Paths());
  SpoolRequest request = Request("merge", "feature");
  // The runner's checkout is at main's tip: the lane's commit is not in it.
  EXPECT_THAT(ops.PublishObjects(request, feature_),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_THAT(ops.MainHasObjects(request, feature_), IsOkAndHolds(false));
  testonly::RemoveAll(runner_);
  EXPECT_THAT(ops.PublishObjects(request, feature_), Not(IsOk()));
}

// No descriptor left: neither git nor merge_lane can be started, which is an
// error (EMFILE, socketpair(2)), not a result: a restart's checks cannot tell
// whether main has the commit, and say so.
TEST_F(SpoolGitTest, AProgramThatCannotBeStartedIsAnError) {
  GitOperations ops(Paths());
  SpoolRequest request = Request("keep_ref", "feature", "step-1");
  ASSERT_OK_AND_ASSIGN(struct rlimit saved, syscalls::getrlimit(RLIMIT_NOFILE));
  // 0: no new descriptor can be opened (setrlimit(2), RLIMIT_NOFILE).
  struct rlimit tight = saved;
  tight.rlim_cur = 0;
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, tight), IsOk());
  absl::Status keep_ref = ops.KeepRef(request, base_);
  absl::StatusOr<bool> at_commit = ops.MainAtCommit(request, base_);
  absl::StatusOr<bool> has_objects = ops.MainHasObjects(request, base_);
  absl::StatusOr<bool> has_keep_ref = ops.MainHasKeepRef(request, base_);
  absl::StatusOr<bool> lane_is_clone = ops.LaneIsClone(1);
  Outcome merged = ops.MergeLaneMerge(Request("merge", "feature"));
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, saved), IsOk());
  EXPECT_THAT(keep_ref, StatusIs(absl::StatusCode::kResourceExhausted));
  EXPECT_THAT(at_commit, StatusIs(absl::StatusCode::kResourceExhausted));
  EXPECT_THAT(has_objects, StatusIs(absl::StatusCode::kResourceExhausted));
  EXPECT_THAT(has_keep_ref, StatusIs(absl::StatusCode::kResourceExhausted));
  EXPECT_THAT(lane_is_clone, StatusIs(absl::StatusCode::kResourceExhausted));
  EXPECT_FALSE(merged.ok);
  EXPECT_THAT(merged.tail, HasSubstr("running merge_lane"));
}

// A main without refs/heads/main: no tip is a fast-forward of it, main is at
// no commit, and the runner's checkout cannot be reset to it.
TEST_F(SpoolGitTest, AMainWithoutItsBranchRefusesEverything) {
  Git(main_, {"branch", "-q", "-m", "main", "trunk"});
  GitOperations ops(Paths());
  SpoolRequest request = Request("check", "feature");
  EXPECT_THAT(ops.IsFastForward(request),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_THAT(ops.MainAtCommit(request, base_), IsOkAndHolds(false));
  EXPECT_THAT(ops.MergeLaneCheck(request),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("git fetch failed")));
}

TEST_F(SpoolGitTest, AMainThatIsNoRepositoryFailsTheCheck) {
  testonly::RemoveAll(main_ + "/.git");
  GitOperations ops(Paths());
  EXPECT_THAT(
      ops.MergeLaneCheck(Request("check", "feature")),
      StatusIs(absl::StatusCode::kFailedPrecondition,
               HasSubstr(absl::StrCat("git rev-parse failed in ", main_))));
}

// A lock left in the runner's checkout (a crashed git): the reset's checkout
// fails with git's own words, and the runner does not remove the lock.
TEST_F(SpoolGitTest, ALockedRunnerIndexFailsTheCheck) {
  WriteFile(runner_ + "/.git/index.lock", "");
  GitOperations ops(Paths());
  EXPECT_THAT(ops.MergeLaneCheck(Request("check", "feature")),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       AllOf(HasSubstr("git checkout failed"),
                             HasSubstr("index.lock"))));
  EXPECT_THAT(syscalls::stat(runner_ + "/.git/index.lock"), IsOk());
}

// merge_lane exits 0 but leaves the runner's checkout without its main: no
// commit is reported, so nothing is published.
TEST_F(SpoolGitTest, AMergeLaneThatLeavesNoMainHasNoCommit) {
  GitPaths paths = Paths();
  paths.merge_lane.emplace_back("--delete-main");
  GitOperations ops(paths);
  Outcome merged = ops.MergeLaneMerge(Request("merge", "feature"));
  EXPECT_FALSE(merged.ok);
  EXPECT_THAT(merged.commit, IsEmpty());
  EXPECT_THAT(merged.tail, HasSubstr("reading the merged commit"));
}

// The commits' objects are not in main yet (no publish): the read of what
// they add fails, and the fast-forward with it.
TEST_F(SpoolGitTest, TheFastForwardToACommitMainDoesNotHaveFails) {
  GitOperations ops(Paths());
  EXPECT_THAT(ops.FastForwardMain(Request("merge", "feature"), feature_),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("git diff failed")));
  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/main"}), base_);
}

class PublishedTest : public SpoolGitTest {
 protected:
  void SetUp() override {
    SpoolGitTest::SetUp();
    if (HasFatalFailure()) return;
    ops_ = std::make_unique<GitOperations>(Paths());
    ASSERT_OK_AND_ASSIGN(Outcome check, ops_->MergeLaneCheck(request_));
    ASSERT_TRUE(check.ok);
    ASSERT_TRUE(ops_->MergeLaneMerge(request_).ok);
    ASSERT_THAT(ops_->PublishObjects(request_, feature_), IsOk());
  }

  SpoolRequest request_ = Request("merge", "feature");
  std::unique_ptr<GitOperations> ops_;
};

TEST_F(PublishedTest, TheFastForwardRefusesAMainWithAChangedFile) {
  WriteFile(main_ + "/a.txt", "changed in main\n");
  EXPECT_THAT(ops_->FastForwardMain(request_, feature_),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("uncommitted change")));
  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/main"}), base_);
  EXPECT_THAT(testonly::ReadFileToString(main_ + "/a.txt"),
              IsOkAndHolds("changed in main\n"));
}

TEST_F(PublishedTest, TheFastForwardRefusesAnUntrackedFileInTheWay) {
  WriteFile(main_ + "/b.txt", "untracked in main\n");
  EXPECT_THAT(ops_->FastForwardMain(request_, feature_),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("in the way of b.txt")));
  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/main"}), base_);
  EXPECT_THAT(testonly::ReadFileToString(main_ + "/b.txt"),
              IsOkAndHolds("untracked in main\n"));
}

TEST_F(PublishedTest, AnUntrackedFileElsewhereDoesNotStopTheFastForward) {
  WriteFile(main_ + "/notes.txt", "a note\n");
  EXPECT_THAT(ops_->FastForwardMain(request_, feature_), IsOk());
  EXPECT_THAT(ops_->MainAtCommit(request_, feature_), IsOkAndHolds(true));
}

TEST_F(PublishedTest, TheFastForwardRefusesAMainOffItsBranch) {
  Git(main_, {"checkout", "-q", "--detach"});
  EXPECT_THAT(ops_->FastForwardMain(request_, feature_),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("not on refs/heads/main")));
  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/main"}), base_);
}

TEST_F(PublishedTest, TheFastForwardRefusesAMainOnAnotherBranch) {
  Git(main_, {"checkout", "-q", "-b", "other"});
  EXPECT_THAT(ops_->FastForwardMain(request_, feature_),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("not on refs/heads/main")));
  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/main"}), base_);
}

// An index git cannot read: the check for uncommitted changes fails, and the
// fast-forward is not tried.
TEST_F(PublishedTest, TheFastForwardRefusesAMainWhoseIndexIsUnreadable) {
  WriteFile(main_ + "/.git/index", "not an index");
  EXPECT_THAT(ops_->FastForwardMain(request_, feature_),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("git status failed")));
  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/main"}), base_);
}

TEST_F(PublishedTest, AFastForwardThatGitRefusesIsAnError) {
  // main moved past the checked commit's base: no fast-forward exists.
  AdvanceMain();
  std::string moved = Git(main_, {"rev-parse", "refs/heads/main"});
  EXPECT_THAT(ops_->FastForwardMain(request_, feature_),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("git merge failed")));
  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/main"}), moved);
}

// An ignored file at a path the commits add: git's merge would overwrite it
// (git-merge(1), --overwrite-ignore: "Silently overwrite ignored files from
// the merge result. This is the default behavior."). The fast-forward refuses
// and keeps it.
TEST_F(PublishedTest, TheFastForwardRefusesAnIgnoredFileInTheWay) {
  WriteFile(main_ + "/.gitignore", "b.txt\n");
  WriteFile(main_ + "/b.txt", "ignored in main\n");
  EXPECT_THAT(ops_->FastForwardMain(request_, feature_),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("in the way of b.txt")));
  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/main"}), base_);
  EXPECT_THAT(testonly::ReadFileToString(main_ + "/b.txt"),
              IsOkAndHolds("ignored in main\n"));
}

// An ignored file d where the commits add d/e.txt: the look at d/e.txt fails
// with ENOTDIR, not ENOENT, and d is in the way all the same.
TEST_F(SpoolGitTest, TheFastForwardRefusesAnIgnoredFileAtAParentOfAnAddedPath) {
  Git(lane_, {"checkout", "-q", "-b", "nested", "feature"});
  ASSERT_THAT(syscalls::mkdir(lane_ + "/d", 0755), IsOk());
  WriteFile(lane_ + "/d/e.txt", "e\n");
  Git(lane_, {"add", "d/e.txt"});
  Git(lane_, {"commit", "-q", "-m", "nested"});
  std::string nested = Git(lane_, {"rev-parse", "HEAD"});
  GitOperations ops(Paths());
  SpoolRequest request = Request("merge", "nested");
  ASSERT_TRUE(ops.MergeLaneMerge(request).ok);
  ASSERT_THAT(ops.PublishObjects(request, nested), IsOk());
  WriteFile(main_ + "/.gitignore", "d\n");
  WriteFile(main_ + "/d", "ignored in main\n");

  EXPECT_THAT(ops.FastForwardMain(request, nested),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("in the way of d/e.txt")));

  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/main"}), base_);
  EXPECT_THAT(testonly::ReadFileToString(main_ + "/d"),
              IsOkAndHolds("ignored in main\n"));
}

// What the commit replaces is not in the way of what it adds: main's own
// tracked path `d` is a file and the commit makes it a directory, or the
// reverse. Git's fast-forward replaces it (section 8a, "Publish into main":
// only untracked and ignored files are in the way).
class ReplacedPathTest : public SpoolGitTest {
 protected:
  // Main commits `before`, which the lane's branch "swap" replaces with
  // `after`; the branch is merged and published, not forwarded. Each is a path
  // of one or two components.
  void PublishSwap(const std::string &before, const std::string &after) {
    Commit(main_, before, "main tracks " + before);
    Git(lane_, {"fetch", "-q", "origin", "main"});
    Git(lane_, {"checkout", "-q", "-b", "swap", "FETCH_HEAD"});
    Git(lane_, {"rm", "-q", "-r", before});
    testonly::RemoveAll(lane_ + "/" + before);
    Commit(lane_, after, "swap");
    swap_ = Git(lane_, {"rev-parse", "HEAD"});
    ops_ = std::make_unique<GitOperations>(Paths());
    ASSERT_THAT(ops_->MergeLaneCheck(request_), IsOk());
    ASSERT_TRUE(ops_->MergeLaneMerge(request_).ok);
    ASSERT_THAT(ops_->PublishObjects(request_, swap_), IsOk());
  }

  SpoolRequest request_ = Request("merge", "swap");
  std::unique_ptr<GitOperations> ops_;
  std::string swap_;

 private:
  // Commits the file `path` in `repository`, and its directory if it has one.
  static void Commit(const std::string &repository, const std::string &path,
                     const std::string &message) {
    size_t slash = path.find('/');
    if (slash != std::string::npos) {
      ASSERT_THAT(
          syscalls::mkdir(repository + "/" + path.substr(0, slash), 0755),
          IsOk());
    }
    WriteFile(repository + "/" + path, "swapped\n");
    Git(repository, {"add", path});
    Git(repository, {"commit", "-q", "-m", message});
  }
};

TEST_F(ReplacedPathTest,
       ATrackedFileThatTheCommitMakesADirectoryIsNotInTheWay) {
  PublishSwap("d", "d/x");
  EXPECT_THAT(ops_->FastForwardMain(request_, swap_), IsOk());
  EXPECT_THAT(ops_->MainAtCommit(request_, swap_), IsOkAndHolds(true));
  EXPECT_THAT(testonly::ReadFileToString(main_ + "/d/x"),
              IsOkAndHolds("swapped\n"));
}

TEST_F(ReplacedPathTest,
       ATrackedDirectoryThatTheCommitMakesAFileIsNotInTheWay) {
  PublishSwap("d/x", "d");
  EXPECT_THAT(ops_->FastForwardMain(request_, swap_), IsOk());
  EXPECT_THAT(ops_->MainAtCommit(request_, swap_), IsOkAndHolds(true));
  EXPECT_THAT(testonly::ReadFileToString(main_ + "/d"),
              IsOkAndHolds("swapped\n"));
}

// An untracked file below the path the commit adds: main's tracked directory d
// becomes the file d, and an untracked d/y is in its way (the directory cannot
// be removed with it in).
TEST_F(ReplacedPathTest, AnUntrackedFileBelowAnAddedPathIsInTheWay) {
  PublishSwap("d/x", "d");
  WriteFile(main_ + "/d/y", "untracked in main\n");
  EXPECT_THAT(ops_->FastForwardMain(request_, swap_),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("in the way of d,")));
  EXPECT_THAT(ops_->MainAtCommit(request_, swap_), IsOkAndHolds(false));
  EXPECT_THAT(testonly::ReadFileToString(main_ + "/d/y"),
              IsOkAndHolds("untracked in main\n"));
}

// A directory of main's above an added path is not in the way: nothing is at
// the added path, and git's fast-forward writes into the directory (section
// 8a, "Publish into main": only a file at an added path, or a file where one
// needs a directory, counts). The commit adds d/e.txt.
class DirectoryAboveAnAddedPathTest : public SpoolGitTest {
 protected:
  void SetUp() override {
    SpoolGitTest::SetUp();
    Git(lane_, {"checkout", "-q", "-b", "nested", "feature"});
    ASSERT_THAT(syscalls::mkdir(lane_ + "/d", 0755), IsOk());
    WriteFile(lane_ + "/d/e.txt", "e\n");
    Git(lane_, {"add", "d/e.txt"});
    Git(lane_, {"commit", "-q", "-m", "nested"});
    nested_ = Git(lane_, {"rev-parse", "HEAD"});
    ops_ = std::make_unique<GitOperations>(Paths());
    ASSERT_TRUE(ops_->MergeLaneMerge(request_).ok);
    ASSERT_THAT(ops_->PublishObjects(request_, nested_), IsOk());
  }

  void ExpectTheFastForwardWritesIntoTheDirectory() {
    EXPECT_THAT(ops_->FastForwardMain(request_, nested_), IsOk());
    EXPECT_THAT(ops_->MainAtCommit(request_, nested_), IsOkAndHolds(true));
    EXPECT_THAT(testonly::ReadFileToString(main_ + "/d/e.txt"),
                IsOkAndHolds("e\n"));
  }

  SpoolRequest request_ = Request("merge", "nested");
  std::unique_ptr<GitOperations> ops_;
  std::string nested_;
};

TEST_F(DirectoryAboveAnAddedPathTest, AnEmptyUntrackedDirectoryIsNotInTheWay) {
  ASSERT_THAT(syscalls::mkdir(main_ + "/d", 0755), IsOk());
  ExpectTheFastForwardWritesIntoTheDirectory();
}

TEST_F(DirectoryAboveAnAddedPathTest,
       ADirectoryHoldingOnlyAnIgnoredFileIsNotInTheWay) {
  ASSERT_THAT(syscalls::mkdir(main_ + "/.git/info", 0755), IsOk());
  WriteFile(main_ + "/.git/info/exclude", "junk\n");
  ASSERT_THAT(syscalls::mkdir(main_ + "/d", 0755), IsOk());
  WriteFile(main_ + "/d/junk", "ignored in main\n");

  ExpectTheFastForwardWritesIntoTheDirectory();

  EXPECT_THAT(testonly::ReadFileToString(main_ + "/d/junk"),
              IsOkAndHolds("ignored in main\n"));
}

// The file in the directory is what is in the way, and `ls-files --directory`
// does not list it: git's own merge refuses, with main as it was.
TEST_F(DirectoryAboveAnAddedPathTest, AnUntrackedFileAtTheAddedPathIsRefused) {
  ASSERT_THAT(syscalls::mkdir(main_ + "/d", 0755), IsOk());
  WriteFile(main_ + "/d/e.txt", "untracked in main\n");

  EXPECT_THAT(ops_->FastForwardMain(request_, nested_),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("git merge failed")));

  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/main"}), base_);
  EXPECT_THAT(testonly::ReadFileToString(main_ + "/d/e.txt"),
              IsOkAndHolds("untracked in main\n"));
}

// A directory at the path of an added file is in the way, though it holds
// nothing: the commit adds b.txt (PublishedTest).
TEST_F(PublishedTest, TheFastForwardRefusesAnEmptyDirectoryAtAnAddedFile) {
  ASSERT_THAT(syscalls::mkdir(main_ + "/b.txt", 0755), IsOk());
  EXPECT_THAT(ops_->FastForwardMain(request_, feature_),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("in the way of b.txt")));
  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/main"}), base_);
}

// A git killed while it lists main's untracked files: the fast-forward fails
// without a guess, and main is as it was.
TEST_F(PublishedTest, AGitKilledWhileItListsUntrackedFilesStopsTheFastForward) {
  std::unique_ptr<GitOperations> killed = OperationsWithGitKilledBy("ls-files");
  EXPECT_THAT(killed->FastForwardMain(request_, feature_),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("git ls-files failed")));
  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/main"}), base_);
}

// Main's hooks do not run for the runner's git: the real main sets
// core.hooksPath to a tracked directory, so a lane's commit could add one
// (githooks(5): post-merge "is invoked by git-merge(1)", and
// reference-transaction "by any Git command that performs reference
// updates"). Each hook is recording_hook, which notes its name in
// main/hooks-ran; the test's own git, run after, shows that they would run.
TEST_F(PublishedTest, MainsHooksDoNotRunForTheRunnersGit) {
  std::string hooks = root_ + "/hooks";
  std::string ran = main_ + "/hooks-ran";
  ASSERT_THAT(syscalls::mkdir(hooks, 0755), IsOk());
  for (std::string_view hook : {"post-merge", "reference-transaction"}) {
    ASSERT_THAT(
        syscalls::symlink(kRecordingHook, absl::StrCat(hooks, "/", hook)),
        IsOk());
  }
  Git(main_, {"config", "core.hooksPath", hooks});

  ASSERT_THAT(ops_->FastForwardMain(request_, feature_), IsOk());
  ASSERT_THAT(ops_->KeepRef(Request("keep_ref", "feature", "step-1"), feature_),
              IsOk());

  EXPECT_THAT(testonly::ReadFileToString(ran),
              StatusIs(absl::StatusCode::kNotFound));
  Git(main_, {"update-ref", "refs/heads/probe", base_});
  EXPECT_THAT(testonly::ReadFileToString(ran),
              IsOkAndHolds(HasSubstr("reference-transaction")));
}

// The runner's git takes none of its caller's GIT_* variables. GIT_DIR
// "specifies a path to use instead of the default .git" (git(1)): set to the
// lane's, it would answer for the lane instead of main.
TEST_F(SpoolGitTest, AnInheritedGitDirDoesNotRedirectTheRunnersGit) {
  // NOLINTBEGIN(concurrency-mt-unsafe): the test has one thread.
  EXPECT_EQ(setenv("GIT_DIR", (lane_ + "/.git").c_str(), 1), 0);
  GitOperations ops(Paths());
  absl::StatusOr<bool> has_feature = ops.MainHasBranch("feature");
  EXPECT_EQ(unsetenv("GIT_DIR"), 0);
  // NOLINTEND(concurrency-mt-unsafe)
  EXPECT_THAT(has_feature, IsOkAndHolds(false));
}

// MergeLane's child process takes none of its caller's GIT_* variables:
// set to a foreign repository, it would merge there instead of lanes/runner.
TEST_F(SpoolGitTest, AnInheritedGitDirDoesNotRedirectMergeLane) {
  std::string foreign = root_ + "/foreign";
  ASSERT_THAT(syscalls::mkdir(foreign, 0755), IsOk());
  Git(foreign, {"init", "-q", "-b", "main"});
  // NOLINTBEGIN(concurrency-mt-unsafe): the test has one thread.
  EXPECT_EQ(setenv("GIT_DIR", (foreign + "/.git").c_str(), 1), 0);
  GitOperations ops(Paths());
  Outcome merged = ops.MergeLaneMerge(Request("merge", "feature"));
  EXPECT_EQ(unsetenv("GIT_DIR"), 0);
  // NOLINTEND(concurrency-mt-unsafe)
  EXPECT_TRUE(merged.ok) << merged.tail;
  EXPECT_EQ(Git(runner_, {"rev-parse", "refs/heads/main"}), feature_);
}

// GIT_ALTERNATE_OBJECT_DIRECTORIES names "Git object directories which can be
// used to search for Git objects" (git(1)): set to the lane's, it would lend
// main the commit's objects, and main would move to a commit it does not have.
TEST_F(SpoolGitTest, InheritedAlternatesDoNotLendMainObjects) {
  // NOLINTBEGIN(concurrency-mt-unsafe): the test has one thread.
  EXPECT_EQ(setenv("GIT_ALTERNATE_OBJECT_DIRECTORIES",
                   (lane_ + "/.git/objects").c_str(), 1),
            0);
  GitOperations ops(Paths());
  absl::Status forwarded =
      ops.FastForwardMain(Request("merge", "feature"), feature_);
  EXPECT_EQ(unsetenv("GIT_ALTERNATE_OBJECT_DIRECTORIES"), 0);
  // NOLINTEND(concurrency-mt-unsafe)
  EXPECT_THAT(forwarded, Not(IsOk()));
  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/main"}), base_);
}

TEST_F(SpoolGitTest, AKeepRefFetchesObjectsThenCreatesTheRefOnce) {
  GitOperations ops(Paths());
  SpoolRequest request = Request("keep_ref", "feature", "step-1");
  std::string before = MainRefs();

  ASSERT_OK_AND_ASSIGN(std::string commit, ops.KeepFetch(request));

  EXPECT_EQ(commit, feature_);
  EXPECT_EQ(MainRefs(), before);
  EXPECT_THAT(ops.MainHasObjects(request, commit), IsOkAndHolds(true));
  EXPECT_THAT(ops.MainHasKeepRef(request, commit), IsOkAndHolds(false));

  ASSERT_THAT(ops.KeepRef(request, commit), IsOk());

  EXPECT_THAT(ops.MainHasKeepRef(request, commit), IsOkAndHolds(true));
  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/keep-step-1"}), feature_);
  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/main"}), base_);
  // Create-only: a second KeepRef does not move it, even to another commit.
  EXPECT_THAT(ops.KeepRef(request, base_),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/keep-step-1"}), feature_);
  EXPECT_THAT(ops.MainHasKeepRef(request, base_), IsOkAndHolds(false));
}

TEST_F(SpoolGitTest, AKeepFetchOfABranchTheLaneDoesNotHaveFails) {
  GitOperations ops(Paths());
  EXPECT_THAT(ops.KeepFetch(Request("keep_ref", "absent", "step-1")),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

// A lane whose branch names a commit it cannot send (a blob of it lost): the
// fetch fails, and the keep-ref is refused with main's refs as they were.
TEST_F(SpoolGitTest, AKeepFetchThatGitCannotCompleteFails) {
  // The fixture's commits are loose objects: objects/XX/YYYY... by the hash.
  std::string blob = Git(lane_, {"rev-parse", "feature:b.txt"});
  ASSERT_THAT(
      syscalls::unlink(absl::StrCat(lane_, "/.git/objects/", blob.substr(0, 2),
                                    "/", blob.substr(2))),
      IsOk());
  std::string before = MainRefs();
  GitOperations ops(Paths());
  EXPECT_THAT(ops.KeepFetch(Request("keep_ref", "feature", "step-1")),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("git fetch failed")));
  EXPECT_EQ(MainRefs(), before);
}

// The lane's git moves its branch back between the runner's read of it and
// the fetch: the fetch brings no object of the commit read, and the keep-ref
// is refused with main's refs as they were.
TEST_F(SpoolGitTest, AKeepFetchWhoseBranchMovesInTheFetchIsRefused) {
  GitPaths paths = Paths();
  paths.git = std::string(kRacingGit);
  GitOperations ops(paths);
  std::string before = MainRefs();

  EXPECT_THAT(ops.KeepFetch(Request("keep_ref", "feature", "step-1")),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("lane-1's branch moved in the fetch")));

  EXPECT_EQ(Git(lane_, {"rev-parse", "refs/heads/feature"}), base_);
  EXPECT_EQ(MainRefs(), before);
  EXPECT_THAT(ops.MainHasObjects(Request("keep_ref", "feature"), feature_),
              IsOkAndHolds(false));
}

// A git that cannot be executed exits 127 (subprocess.h), which is no answer
// of git's: each check is an error, not "no".
TEST_F(SpoolGitTest, AGitThatCannotRunAnswersNoCheck) {
  GitPaths paths = Paths();
  paths.git = root_ + "/no-git";
  GitOperations ops(paths);
  SpoolRequest request = Request("keep_ref", "feature", "step-1");
  EXPECT_THAT(ops.MainAtCommit(request, base_),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("could not tell")));
  EXPECT_THAT(ops.MainHasObjects(request, base_),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_THAT(ops.MainHasKeepRef(request, base_),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

// A git killed by a signal while it lists objects (dying_git) is no answer:
// MainHasObjects is an error, and so are the publish and the keep fetch that
// ask it once their fetch has run.
TEST_F(SpoolGitTest, AGitKilledWhileItListsObjectsAnswersNoCheck) {
  GitPaths paths = Paths();
  paths.git = std::string(kDyingGit);
  GitOperations ops(paths);
  SpoolRequest request = Request("merge", "feature");
  ASSERT_TRUE(ops.MergeLaneMerge(request).ok);

  // W_EXITCODE (<sys/wait.h>): the wait status of a death by SIGKILL.
  std::string killed =
      absl::StrCat("(wait status ", W_EXITCODE(0, SIGKILL), ")");
  EXPECT_THAT(ops.MainHasObjects(request, feature_),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       AllOf(HasSubstr("could not tell"), HasSubstr(killed))));
  EXPECT_THAT(ops.PublishObjects(request, feature_),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("could not tell")));
  EXPECT_THAT(ops.KeepFetch(Request("keep_ref", "feature", "step-1")),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("could not tell")));
}

TEST_F(SpoolGitTest, MainAtCommitIsFalseForACommitMainIsNotAt) {
  GitOperations ops(Paths());
  SpoolRequest request = Request("merge", "feature");
  EXPECT_THAT(ops.MainAtCommit(request, base_), IsOkAndHolds(true));
  EXPECT_THAT(ops.MainAtCommit(request, feature_), IsOkAndHolds(false));
}

// A corrupted main repository is no answer of git's: MainHasObjects returns an
// error status, not false, so a restart fail-stops rather than guessing main
// was never published (R9).
TEST_F(SpoolGitTest, MainHasObjectsFailsWhenMainRepositoryIsCorrupt) {
  GitOperations ops(Paths());
  SpoolRequest request = Request("merge", "feature");
  ASSERT_TRUE(ops.MergeLaneMerge(request).ok);
  ASSERT_THAT(ops.PublishObjects(request, feature_), IsOk());

  std::string tree = Git(main_, {"rev-parse", feature_ + "^{tree}"});
  std::string obj_file = absl::StrCat(main_, "/.git/objects/",
                                      tree.substr(0, 2), "/", tree.substr(2));
  ASSERT_THAT(syscalls::chmod(obj_file, 0644), IsOk());
  WriteFile(obj_file, "corrupted garbage");

  EXPECT_THAT(ops.MainHasObjects(request, feature_),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

// A lane that cannot be looked at is no answer of its own: only an absent lane
// or an absent .git (ENOENT) is "no". Here lanes/ is a file, and lane-2 a file
// where the lane's directory belongs; each stat fails with ENOTDIR.
TEST_F(SpoolGitTest, ALaneThatCannotBeLookedAtIsAnErrorNotNo) {
  std::string file = root_ + "/lanes-file";
  WriteFile(file, "not a directory\n");
  GitPaths paths = Paths();
  paths.lanes = file;
  GitOperations under_a_file(paths);
  absl::StatusOr<bool> clone = under_a_file.LaneIsClone(1);
  ASSERT_FALSE(clone.ok());
  EXPECT_EQ(StatusToErrno(clone.status()), ENOTDIR);
  absl::StatusOr<bool> has_branch = under_a_file.LaneHasBranch(1, "feature");
  ASSERT_FALSE(has_branch.ok());
  EXPECT_EQ(StatusToErrno(has_branch.status()), ENOTDIR);

  WriteFile(lanes_ + "/lane-2", "a file, not a lane\n");
  GitOperations ops(Paths());
  absl::StatusOr<bool> file_clone = ops.LaneIsClone(2);
  ASSERT_FALSE(file_clone.ok());
  EXPECT_EQ(StatusToErrno(file_clone.status()), ENOTDIR);
}

// The lane's git killed while it looks for main's tip (the argument is the
// tip's name): no answer, not "not a fast-forward".
TEST_F(SpoolGitTest, AGitKilledWhileItLooksForMainsTipIsNotAnAnswer) {
  std::unique_ptr<GitOperations> ops = OperationsWithGitKilledBy(base_);
  // W_EXITCODE (<sys/wait.h>): the wait status of a death by SIGKILL.
  std::string killed =
      absl::StrCat("(wait status ", W_EXITCODE(0, SIGKILL), ")");
  EXPECT_THAT(ops->IsFastForward(Request("merge", "feature")),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       AllOf(HasSubstr("could not tell"), HasSubstr(killed))));
}

// Git killed while it reads main's HEAD: the error says so, not "main is not
// on refs/heads/main", which is the answer only of an exit status of 1 (a
// detached HEAD, git-symbolic-ref(1), -q).
TEST_F(SpoolGitTest, AGitKilledWhileItReadsMainsHeadIsNotADetachedHead) {
  std::unique_ptr<GitOperations> ops =
      OperationsWithGitKilledBy("symbolic-ref");
  std::string killed =
      absl::StrCat("(wait status ", W_EXITCODE(0, SIGKILL), ")");
  EXPECT_THAT(
      ops->FastForwardMain(Request("merge", "feature"), feature_),
      StatusIs(absl::StatusCode::kFailedPrecondition,
               AllOf(HasSubstr("git symbolic-ref could not tell"),
                     HasSubstr(killed), Not(HasSubstr("not on refs/heads")))));
}

// A branch the lane does not have: git cannot name it, which is an error, not
// "not a fast-forward" (the runner has checked the branch's presence before).
TEST_F(SpoolGitTest, AnAbsentBranchIsNotAnAnswerToIsFastForward) {
  GitOperations ops(Paths());
  EXPECT_THAT(ops.IsFastForward(Request("merge", "absent")),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("could not tell")));
}

// The runner end to end over these Operations: a merge request is granted and
// main is at the lane's tip.
class SpoolGitRunnerTest : public SpoolGitTest {
 protected:
  void SetUp() override {
    SpoolGitTest::SetUp();
    if (HasFatalFailure()) return;
    spool_ = root_ + "/spool";
    for (std::string_view dir : {"", "/incoming", "/work", "/answers"}) {
      ASSERT_THAT(syscalls::mkdir(absl::StrCat(spool_, dir), 0700), IsOk());
    }
    WriteFile(
        absl::StrCat(spool_, "/incoming/", kId, ".json"),
        absl::StrCat(R"({"id":")", kId,
                     R"(","kind":"merge","lane":"1","branch":"feature"})"));
  }

  std::string Answer() const {
    absl::StatusOr<std::string> answer = testonly::ReadFileToString(
        absl::StrCat(spool_, "/answers/", kId, ".json"));
    return answer.ok() ? *answer : "no answer";
  }

  static constexpr std::string_view kId = "1730412345123456789-4242-3";
  std::string spool_;
};

TEST_F(SpoolGitRunnerTest, AMergeRequestIsGrantedAndMainIsAtTheLanesTip) {
  GitOperations ops(Paths());
  Runner runner(spool_, ops);
  ASSERT_THAT(runner.RecoverAndRun(), IsOk());
  EXPECT_THAT(Answer(), HasSubstr(R"("verdict":"granted")"));
  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/main"}), feature_);
  EXPECT_THAT(Git(main_, {"status", "--porcelain"}), IsEmpty());
}

// A crash right after `published` is recorded, before the publish ran: the
// restart finds no objects of the commit in main and refuses, main as it was.
TEST_F(SpoolGitRunnerTest, ACrashBeforeThePublishIsRefusedOnRestart) {
  GitOperations ops(Paths());
  Runner first(spool_, ops, {.stop_after_stage = "published"});
  EXPECT_THAT(first.RunOne(), StatusIs(absl::StatusCode::kAborted));
  std::string before = MainRefs();
  EXPECT_THAT(before, HasSubstr(base_));

  Runner restarted(spool_, ops);
  ASSERT_THAT(restarted.RecoverAndRun(), IsOk());

  EXPECT_THAT(Answer(), HasSubstr(R"("verdict":"refused")"));
  EXPECT_EQ(MainRefs(), before);
}

// Real git operations, except that the fast-forward of main fails as a crash
// at that point would leave it: the commits published, the ref not moved.
class CrashBeforeFastForward : public Operations {
 public:
  explicit CrashBeforeFastForward(Operations &real) : real_(real) {}

  absl::StatusOr<bool> LaneIsClone(int lane) override {
    return real_.LaneIsClone(lane);
  }
  absl::StatusOr<bool> LaneHasBranch(int lane,
                                     std::string_view branch) override {
    return real_.LaneHasBranch(lane, branch);
  }
  absl::StatusOr<bool> MainHasBranch(std::string_view branch) override {
    return real_.MainHasBranch(branch);
  }
  absl::StatusOr<bool> IsFastForward(const SpoolRequest &request) override {
    return real_.IsFastForward(request);
  }
  absl::StatusOr<Outcome> MergeLaneCheck(const SpoolRequest &request) override {
    return real_.MergeLaneCheck(request);
  }
  Outcome MergeLaneMerge(const SpoolRequest &request) override {
    return real_.MergeLaneMerge(request);
  }
  absl::Status PublishObjects(const SpoolRequest &request,
                              std::string_view commit) override {
    return real_.PublishObjects(request, commit);
  }
  absl::Status FastForwardMain(const SpoolRequest & /*request*/,
                               std::string_view /*commit*/) override {
    return absl::AbortedError("crashed before the fast-forward");
  }
  absl::StatusOr<std::string> KeepFetch(const SpoolRequest &request) override {
    return real_.KeepFetch(request);
  }
  absl::Status KeepRef(const SpoolRequest &request,
                       std::string_view commit) override {
    return real_.KeepRef(request, commit);
  }
  absl::StatusOr<bool> MainHasObjects(const SpoolRequest &request,
                                      std::string_view commit) override {
    return real_.MainHasObjects(request, commit);
  }
  absl::StatusOr<bool> MainAtCommit(const SpoolRequest &request,
                                    std::string_view commit) override {
    return real_.MainAtCommit(request, commit);
  }
  absl::StatusOr<bool> MainHasKeepRef(const SpoolRequest &request,
                                      std::string_view commit) override {
    return real_.MainHasKeepRef(request, commit);
  }

 private:
  Operations &real_;
};

// A crash after the publish fetched the commits into main, before the
// fast-forward: the restart completes it from main's own state and grants
// (the model's ReachRestartCompletedMerge).
TEST_F(SpoolGitRunnerTest, ACrashAfterThePublishIsCompletedOnRestart) {
  GitOperations ops(Paths());
  CrashBeforeFastForward crashing(ops);
  Runner first(spool_, crashing);
  EXPECT_THAT(first.RunOne(), StatusIs(absl::StatusCode::kAborted));
  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/main"}), base_);
  EXPECT_THAT(ops.MainHasObjects(Request("merge", "feature"), feature_),
              IsOkAndHolds(true));

  Runner restarted(spool_, ops);
  ASSERT_THAT(restarted.RecoverAndRun(), IsOk());

  EXPECT_THAT(Answer(), HasSubstr(R"("verdict":"granted")"));
  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/main"}), feature_);
  EXPECT_THAT(Git(main_, {"status", "--porcelain"}), IsEmpty());
}

// A restart whose git cannot run cannot tell whether the merge landed: it
// fails and answers nothing, never "main is unchanged" (R9). Here the merge
// did land; once git runs again, the restart grants it.
TEST_F(SpoolGitRunnerTest, ARestartThatCannotRunGitAnswersNothing) {
  GitOperations ops(Paths());
  Runner first(spool_, ops, {.stop_after_stage = "merged"});
  EXPECT_THAT(first.RunOne(), StatusIs(absl::StatusCode::kAborted));
  ASSERT_EQ(Git(main_, {"rev-parse", "refs/heads/main"}), feature_);
  GitPaths no_git = Paths();
  // Not there: the child cannot execute it and exits 127 (subprocess.h).
  no_git.git = root_ + "/no-git";
  GitOperations broken(no_git);

  Runner restarted(spool_, broken);
  EXPECT_THAT(restarted.Recover(), Not(IsOk()));
  EXPECT_EQ(Answer(), "no answer");

  Runner healed(spool_, ops);
  ASSERT_THAT(healed.Recover(), IsOk());
  EXPECT_THAT(Answer(), HasSubstr(R"("verdict":"granted")"));
}

// A lock left in the runner's own clone (a git killed there) does not clear
// on a retry: the reset fails, and that stops the queue (fail-stop) with the
// request unanswered, instead of refusing it and every later one. The lock is
// the operator's to remove.
TEST_F(SpoolGitRunnerTest, ALockLeftInTheRunnersCloneStopsTheQueue) {
  WriteFile(runner_ + "/.git/index.lock", "");
  GitOperations ops(Paths());
  Runner runner(spool_, ops);

  EXPECT_THAT(
      runner.RecoverAndRun(),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("index.lock")));

  EXPECT_EQ(Answer(), "no answer");
  EXPECT_THAT(syscalls::stat(absl::StrCat(spool_, "/incoming/", kId, ".json")),
              IsOk());
  EXPECT_THAT(syscalls::stat(runner_ + "/.git/index.lock"), IsOk());
}

// A runner killed inside `git merge` in main: git had brought main's index and
// files to the commit and not yet moved the ref, as `read-tree -m -u` does
// here ("Two Tree Merge", git-read-tree(1): "The user wants to fast-forward
// to $M"). A restart cannot finish that: it stops, answers nothing, and says
// that the operator must.
TEST_F(SpoolGitRunnerTest, AMergeKilledInMainIsLeftToTheOperator) {
  GitOperations ops(Paths());
  CrashBeforeFastForward crashing(ops);
  Runner first(spool_, crashing);
  EXPECT_THAT(first.RunOne(), StatusIs(absl::StatusCode::kAborted));
  Git(main_, {"read-tree", "-m", "-u", "HEAD", feature_});

  Runner restarted(spool_, ops);
  EXPECT_THAT(restarted.Recover(), StatusIs(absl::StatusCode::kDataLoss,
                                            HasSubstr("the operator must")));
  EXPECT_EQ(Answer(), "no answer");
  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/main"}), base_);
}

// A fetch killed part way through: a pack sends the commit first, so main can
// have the commit and not every blob it reaches. The publish fetched fewer
// objects than fetch.unpackLimit, so they are loose (git-config(1): "below
// this limit, then the objects will be unpacked into loose object files"),
// and one blob's file is removed. Main does not have the commit's objects,
// and the restart from `published` refuses with main as it was.
TEST_F(SpoolGitRunnerTest, ARestartWithABlobMissingFromMainRefuses) {
  GitOperations ops(Paths());
  CrashBeforeFastForward crashing(ops);
  Runner first(spool_, crashing);
  EXPECT_THAT(first.RunOne(), StatusIs(absl::StatusCode::kAborted));
  std::string blob = Git(main_, {"rev-parse", feature_ + ":b.txt"});
  ASSERT_THAT(
      syscalls::unlink(absl::StrCat(main_, "/.git/objects/", blob.substr(0, 2),
                                    "/", blob.substr(2))),
      IsOk());
  EXPECT_EQ(Git(main_, {"cat-file", "-t", feature_}), "commit");
  EXPECT_THAT(ops.MainHasObjects(Request("merge", "feature"), feature_),
              IsOkAndHolds(false));

  Runner restarted(spool_, ops);
  ASSERT_THAT(restarted.RecoverAndRun(), IsOk());

  EXPECT_THAT(Answer(), HasSubstr(R"("verdict":"refused")"));
  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/main"}), base_);
}

// When main's repository is corrupt on a restart after stage `published`,
// the restart fails (fail-stop) with the request unanswered, rather than
// treating git's fatal error as "main is unchanged" and refusing it (R9).
TEST_F(SpoolGitRunnerTest, ARestartWithACorruptMainRepoAnswersNothing) {
  GitOperations ops(Paths());
  CrashBeforeFastForward crashing(ops);
  Runner first(spool_, crashing);
  EXPECT_THAT(first.RunOne(), StatusIs(absl::StatusCode::kAborted));
  std::string tree = Git(main_, {"rev-parse", feature_ + "^{tree}"});
  std::string obj_file = absl::StrCat(main_, "/.git/objects/",
                                      tree.substr(0, 2), "/", tree.substr(2));
  ASSERT_THAT(syscalls::chmod(obj_file, 0644), IsOk());
  WriteFile(obj_file, "corrupted garbage");

  Runner restarted(spool_, ops);
  EXPECT_THAT(restarted.RecoverAndRun(), Not(IsOk()));
  EXPECT_EQ(Answer(), "no answer");
}

// A keep-ref whose ref was not yet created when the runner crashed: the
// restart creates it from the recorded commit and grants.
TEST_F(SpoolGitRunnerTest, ACrashBetweenAKeepFetchAndItsRefIsCompleted) {
  testonly::RemoveAll(absl::StrCat(spool_, "/incoming/", kId, ".json"));
  WriteFile(absl::StrCat(spool_, "/incoming/", kId, ".json"),
            absl::StrCat(R"({"id":")", kId,
                         R"(","kind":"keep_ref","lane":"1",)"
                         R"("branch":"feature","name":"step-1"})"));
  GitOperations ops(Paths());
  Runner first(spool_, ops, {.stop_after_stage = "keep_fetched"});
  EXPECT_THAT(first.RunOne(), StatusIs(absl::StatusCode::kAborted));
  EXPECT_THAT(ops.MainHasBranch("keep-step-1"), IsOkAndHolds(false));

  Runner restarted(spool_, ops);
  ASSERT_THAT(restarted.RecoverAndRun(), IsOk());

  EXPECT_THAT(Answer(), HasSubstr(R"("verdict":"granted")"));
  EXPECT_EQ(Git(main_, {"rev-parse", "refs/heads/keep-step-1"}), feature_);
}

// A git killed while it looks at the lane's repository leaves the incoming
// record in place and unanswered: it is not "lane-1 is not a clone", which
// would answer and unlink the record.
TEST_F(SpoolGitRunnerTest, AFailingGitInLaneIsCloneLeavesRecordUnanswered) {
  std::unique_ptr<GitOperations> broken =
      OperationsWithGitKilledBy("--git-dir");
  Runner runner(spool_, *broken);

  EXPECT_THAT(runner.RunOne(), Not(IsOk()));
  EXPECT_EQ(Answer(), "no answer");
  EXPECT_THAT(syscalls::stat(absl::StrCat(spool_, "/incoming/", kId, ".json")),
              IsOk());
}

// A git killed while it looks for the lane's branch leaves the incoming record
// in place and unanswered: it is not "lane-1 has no branch ...".
TEST_F(SpoolGitRunnerTest, AFailingGitInLaneHasBranchLeavesRecordUnanswered) {
  std::unique_ptr<GitOperations> broken =
      OperationsWithGitKilledBy("refs/heads/feature^{commit}");
  Runner runner(spool_, *broken);

  EXPECT_THAT(runner.RunOne(), Not(IsOk()));
  EXPECT_EQ(Answer(), "no answer");
  EXPECT_THAT(syscalls::stat(absl::StrCat(spool_, "/incoming/", kId, ".json")),
              IsOk());
}

// A git killed while it looks for the keep ref in main leaves the incoming
// record in place and unanswered: it is not "the ref is absent", which would
// grant the request and create the ref.
TEST_F(SpoolGitRunnerTest, AFailingGitInMainHasBranchLeavesRecordUnanswered) {
  testonly::RemoveAll(absl::StrCat(spool_, "/incoming/", kId, ".json"));
  WriteFile(absl::StrCat(spool_, "/incoming/", kId, ".json"),
            absl::StrCat(R"({"id":")", kId,
                         R"(","kind":"keep_ref","lane":"1",)"
                         R"("branch":"feature","name":"step-1"})"));
  std::unique_ptr<GitOperations> broken =
      OperationsWithGitKilledBy("refs/heads/keep-step-1^{commit}");
  Runner runner(spool_, *broken);

  EXPECT_THAT(runner.RunOne(), Not(IsOk()));
  EXPECT_EQ(Answer(), "no answer");
  EXPECT_THAT(syscalls::stat(absl::StrCat(spool_, "/incoming/", kId, ".json")),
              IsOk());
}

// A git killed while it asks whether the tip is a fast-forward leaves the
// incoming record in place and unanswered: it is not "tip is not a
// fast-forward of main".
TEST_F(SpoolGitRunnerTest, AFailingGitInIsFastForwardLeavesRecordUnanswered) {
  std::unique_ptr<GitOperations> broken =
      OperationsWithGitKilledBy("merge-base");
  Runner runner(spool_, *broken);

  EXPECT_THAT(runner.RunOne(), Not(IsOk()));
  EXPECT_EQ(Answer(), "no answer");
  EXPECT_THAT(syscalls::stat(absl::StrCat(spool_, "/incoming/", kId, ".json")),
              IsOk());
}

// A check request is held to the same rule as a merge request: a git killed
// while it asks whether the tip is a fast-forward leaves the record in place,
// unanswered.
TEST_F(SpoolGitRunnerTest, AFailingGitInACheckLeavesRecordUnanswered) {
  testonly::RemoveAll(absl::StrCat(spool_, "/incoming/", kId, ".json"));
  WriteFile(absl::StrCat(spool_, "/incoming/", kId, ".json"),
            absl::StrCat(R"({"id":")", kId,
                         R"(","kind":"check","lane":"1","branch":"feature"})"));
  std::unique_ptr<GitOperations> broken =
      OperationsWithGitKilledBy("merge-base");
  Runner runner(spool_, *broken);

  EXPECT_THAT(runner.RunOne(), StatusIs(absl::StatusCode::kFailedPrecondition,
                                        HasSubstr("could not tell")));
  EXPECT_EQ(Answer(), "no answer");
  EXPECT_THAT(syscalls::stat(absl::StrCat(spool_, "/incoming/", kId, ".json")),
              IsOk());
}

}  // namespace
}  // namespace dcfs::spool
