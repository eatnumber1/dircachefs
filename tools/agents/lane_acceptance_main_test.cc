// SPDX-License-Identifier: MIT
// lane_acceptance as a program (lane_acceptance_main.cc), in a QEMU guest:
// started as an ordinary user (it refuses root), over a launcher and a
// bubblewrap that are shell scripts and a git that prints nothing, so that it
// needs no namespace. What is checked is the plumbing of main(): the digest of
// the inputs it finds in its runfiles, the flags that reach the run in the
// sandbox, the exit code and the record. tools/agents/lane_acceptance_test.cc
// and lane_acceptance_runner_test.cc test the checks themselves.

#include <fcntl.h>
// include-cleaner looks for the W* macros in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): they are defined there.
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "third_party/debian/sha256.h"
#include "tools/agents/lane_acceptance.h"
#include "tools/agents/lane_sandbox_pinned.h"
#include "tools/agents/testonly/lane_sandbox_guest.h"

namespace dcfs::lane_acceptance {
namespace {

using ::absl_testing::IsOk;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::StartsWith;
using testonly::CopyExecutable;
using testonly::MakeDirectories;
using testonly::WriteFile;

// The file `data` puts in the guest (test/qemu/qemu_cc_test.bzl).
constexpr std::string_view kBinaryData = "/test/data/lane_acceptance";

// Where lane_acceptance looks for its launcher: the rlocationpath its BUILD
// rule defines as LANE_ACCEPTANCE_LAUNCHER_RLOCATION. The runfiles directory of
// the main repository is _main (Bazel's runfiles layout); a wrong name here
// shows as the binary failing to read its launcher.
constexpr std::string_view kLauncherRlocation =
    "_main/tools/agents/lane_sandbox_launcher";

// The guest has no user database, so any id but root's is an ordinary user.
constexpr uid_t kUser = 4711;
constexpr gid_t kGroup = 4712;

// lane_acceptance reads git at this path (kGit in lane_acceptance_main.cc). The
// guest has none: `git status --porcelain` printing nothing is a clean tree,
// and --commit stops it asking `rev-parse HEAD`.
constexpr std::string_view kGit = "/usr/bin/git";
constexpr char kFakeGit[] = "#!/bin/sh\nexit 0\n";
constexpr std::string_view kCommit = "0123456789abcdef0123456789abcdef01234567";

// The launcher: it logs one argument to a line for the test to read, and
// succeeds. The checks that judge its output fail, which is the run's verdict.
constexpr char kFakeLauncher[] = R"sh(#!/bin/sh
printf '%s\n' "$@" >> "$FAKE_LAUNCHER_LOG"
)sh";
constexpr char kFakeBwrap[] = "#!/bin/sh\nexit 0\n";

constexpr mode_t kExecutableMode = 0755;
constexpr mode_t kSearchableMode = 0755;
// A directory every user can make files in and only an owner can remove them
// from: what MakeScratch accepts without owning it (lane_acceptance.h).
constexpr mode_t kSharedStickyMode = 01777;
// What the child exits with when it cannot become the user or start the
// program: the shell convention of sh(1), as lane_acceptance_runner.cc has it.
constexpr int kSetupFailed = 126;
constexpr int kExecFailed = 127;
constexpr int kFailedExit = 1;

// How a run of the binary ended: its exit status (-N for signal N) and
// everything it printed.
struct Ran {
  int exit_status = -1;
  std::string output;
};

// Runs the program at `path` with `argv` as kUser with standard output and
// error to a socket, and waits for it.
absl::StatusOr<Ran> RunAsUser(const std::string &path,
                              const std::vector<std::string> &argv) {
  ASSIGN_OR_RETURN(auto channel, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
  if (pid == 0) {
    if (!syscalls::dup2(channel.second, STDOUT_FILENO).ok() ||
        !syscalls::dup2(channel.second, STDERR_FILENO).ok() ||
        !syscalls::setgroups(std::span<const gid_t>()).ok() ||
        !syscalls::setresgid(kGroup, kGroup, kGroup).ok() ||
        !syscalls::setresuid(kUser, kUser, kUser).ok()) {
      syscalls::_exit(kSetupFailed);
    }
    syscalls::execv(path, argv).IgnoreError();
    syscalls::_exit(kExecFailed);
  }
  // The child's end closes here, so the read ends when the child does.
  channel.second = FileDescriptor();
  absl::StatusOr<std::string> output = testonly::ReadAll(channel.first);
  int wait_status = 0;
  absl::Status waited = syscalls::waitpid(pid, &wait_status, 0).status();
  RETURN_IF_ERROR(output.status());
  RETURN_IF_ERROR(waited);
  return Ran{.exit_status = WIFEXITED(wait_status) ? WEXITSTATUS(wait_status)
                                                   : -WTERMSIG(wait_status),
             .output = *std::move(output)};
}

// The entries of this process's environment that say where an instrumented
// program writes its profile (test/qemu/guest/init, "Coverage"): `env -i`
// would drop them, and the binary's lines would be in no coverage report.
// Read from /proc/self/environ rather than getenv, which style_checks refuses.
absl::StatusOr<std::vector<std::string>> ProfileEnvironment() {
  ASSIGN_OR_RETURN(std::string own,
                   testonly::ReadFileToString("/proc/self/environ"));
  std::vector<std::string> entries;
  for (std::string_view entry : absl::StrSplit(own, '\0', absl::SkipEmpty())) {
    if (entry.starts_with("LLVM_PROFILE_FILE=")) entries.emplace_back(entry);
  }
  return entries;
}

class LaneAcceptanceMainTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(root_,
                         syscalls::mkdtemp("/tmp/lane_acceptance.XXXXXX"));
    ASSERT_THAT(syscalls::chmod(root_, kSearchableMode), IsOk());
    bin_ = absl::StrCat(root_, "/bin/lane_acceptance");
    runfiles_ = absl::StrCat(root_, "/runfiles");
    launcher_ = absl::StrCat(runfiles_, "/", kLauncherRlocation);
    std::string bwrap_rlocation = lane_sandbox::PinnedBwrapRlocation();
    bwrap_ = absl::StrCat(runfiles_, "/", bwrap_rlocation);
    home_ = absl::StrCat(root_, "/home");
    workspace_ = absl::StrCat(root_, "/workspace");
    work_ = absl::StrCat(root_, "/work");
    record_ = absl::StrCat(work_, "/record");
    log_ = absl::StrCat(work_, "/launcher.log");
    for (const std::string &dir :
         {absl::StrCat(root_, "/bin"),
          absl::StrCat(runfiles_, "/", Dirname(kLauncherRlocation)),
          absl::StrCat(runfiles_, "/", Dirname(bwrap_rlocation)), home_,
          workspace_, work_, std::string(Dirname(kGit))}) {
      ASSERT_THAT(MakeDirectories(dir), IsOk());
    }
    ASSERT_THAT(syscalls::chmod(work_, kSharedStickyMode), IsOk());
    ASSERT_THAT(CopyExecutable(kBinaryData, bin_), IsOk());
    ASSERT_THAT(WriteFile(launcher_, kFakeLauncher, kExecutableMode), IsOk());
    ASSERT_THAT(WriteFile(bwrap_, kFakeBwrap, kExecutableMode), IsOk());
    ASSERT_THAT(WriteFile(kGit, kFakeGit, kExecutableMode), IsOk());
    // Under `bazel coverage` the profile of the binary is written by kUser.
    absl::Status cov = syscalls::chmod("/cov", kSharedStickyMode);
    ASSERT_TRUE(cov.ok() || absl::IsNotFound(cov)) << cov;
    ASSERT_OK_AND_ASSIGN(profile_, ProfileEnvironment());
    ASSERT_OK_AND_ASSIGN(digest_, DigestOfInputs());
  }

  // The guest's /tmp is a tmpfs that goes with the guest; the copy of the
  // binary is not worth keeping for the next test.
  void TearDown() override { testonly::RemoveAll(root_); }

  static std::string_view Dirname(std::string_view path) {
    return path.substr(0, path.rfind('/'));
  }

  // What the binary says its inputs hash to: the launcher, the bubblewrap and
  // itself, in that order, as the digest of lane_acceptance_main.cc names them.
  absl::StatusOr<std::string> DigestOfInputs() const {
    ASSIGN_OR_RETURN(std::string launcher, HashOf(launcher_));
    ASSIGN_OR_RETURN(std::string bwrap, HashOf(bwrap_));
    ASSIGN_OR_RETURN(std::string self, HashOf(bin_));
    return InputDigest(std::vector<std::pair<std::string, std::string>>{
        {"launcher", launcher}, {"bwrap", bwrap}, {"self", self}});
  }

  static absl::StatusOr<std::string> HashOf(const std::string &path) {
    ASSIGN_OR_RETURN(std::string contents, testonly::ReadFileToString(path));
    return sha256::Hex(contents);
  }

  // Runs the binary as kUser with exactly the environment of a `bazel run`
  // (the runfiles, HOME, the workspace) and `flags`.
  absl::StatusOr<Ran> Run(const std::vector<std::string> &flags) const {
    std::vector<std::string> argv = {"env", "-i"};
    argv.insert(argv.end(), profile_.begin(), profile_.end());
    for (const std::string &entry :
         {absl::StrCat("HOME=", home_),
          absl::StrCat("BUILD_WORKSPACE_DIRECTORY=", workspace_),
          absl::StrCat("RUNFILES_DIR=", runfiles_),
          absl::StrCat("FAKE_LAUNCHER_LOG=", log_), bin_}) {
      argv.push_back(entry);
    }
    argv.insert(argv.end(), flags.begin(), flags.end());
    return RunAsUser("/bin/env", argv);
  }

  // The flags of a run that checks: the record and scratch below `work_`, and
  // a commit, so that git is not asked for HEAD.
  std::vector<std::string> CheckFlags(std::vector<std::string> more = {}) const {
    std::vector<std::string> flags = {absl::StrCat("--record=", record_),
                                      absl::StrCat("--scratch=", work_),
                                      absl::StrCat("--commit=", kCommit)};
    flags.insert(flags.end(), more.begin(), more.end());
    return flags;
  }

  std::string root_;
  std::string bin_;
  std::string runfiles_;
  std::string launcher_;
  std::string bwrap_;
  std::string home_;
  std::string workspace_;
  std::string work_;
  std::string record_;
  std::string log_;
  std::vector<std::string> profile_;
  std::string digest_;
};

TEST_F(LaneAcceptanceMainTest, StaleWithoutARecordSaysSoWithTheInputsDigest) {
  ASSERT_OK_AND_ASSIGN(Ran ran,
                       Run({"--stale", absl::StrCat("--record=", record_)}));
  // 0: the inputs changed since the last record (none), run it.
  EXPECT_EQ(ran.exit_status, 0) << ran.output;
  EXPECT_THAT(ran.output, HasSubstr(absl::StrCat("lane_acceptance: stale: run "
                                                 "it (inputs ",
                                                 digest_, ")")));
}

TEST_F(LaneAcceptanceMainTest, ARunWhoseChecksFailExitsOneAndRecordsIt) {
  ASSERT_OK_AND_ASSIGN(Ran ran, Run(CheckFlags()));
  EXPECT_EQ(ran.exit_status, kFailedExit) << ran.output;
  EXPECT_THAT(ran.output,
              HasSubstr(absl::StrCat("lane_acceptance: commit ", kCommit,
                                     ", tree clean, inputs ", digest_,
                                     ", scratch ", work_,
                                     "/dcfs-lane-acceptance.")));
  ASSERT_OK_AND_ASSIGN(std::string record, testonly::ReadFileToString(record_));
  EXPECT_THAT(record,
              AllOf(StartsWith(absl::StrCat("lane_acceptance/2 commit=",
                                            kCommit, " tree=clean digest=",
                                            digest_, " date=")),
                    HasSubstr(" result=FAIL ")));
  // The sandbox run was given the launcher's script and the bubblewrap and the
  // home of the environment, and its scratch is gone (no --keep).
  ASSERT_OK_AND_ASSIGN(std::string log, testonly::ReadFileToString(log_));
  EXPECT_THAT(log, AllOf(HasSubstr(absl::StrCat("--bwrap=", bwrap_, "\n")),
                         HasSubstr(absl::StrCat("--home=", home_, "\n"))));
  EXPECT_THAT(testonly::ListDirectory(work_),
              ::absl_testing::IsOkAndHolds(ElementsAre("launcher.log", "record")));
}

// The guest has no /dev/kvm, so --kvm is not asked here (the checks ask for the
// kvm check only on a host that has it).
TEST_F(LaneAcceptanceMainTest, KeepLeavesTheScratchOfTheRun) {
  ASSERT_OK_AND_ASSIGN(Ran ran, Run(CheckFlags({"--keep"})));
  EXPECT_EQ(ran.exit_status, kFailedExit) << ran.output;
  EXPECT_THAT(ran.output, HasSubstr(absl::StrCat("scratch kept: ", work_,
                                                 "/dcfs-lane-acceptance.")));
  EXPECT_THAT(testonly::ListDirectory(work_),
              ::absl_testing::IsOkAndHolds(ElementsAre(
                  StartsWith("dcfs-lane-acceptance."), "launcher.log",
                  "record")));
}

}  // namespace
}  // namespace dcfs::lane_acceptance
