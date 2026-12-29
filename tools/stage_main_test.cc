// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The launcher (tools/stage_main.cc) as root, which the guest is: it stages the
// runfiles, makes the test's temporary directory the test user's, runs the
// test as that user (tools/stage.h: kCiUser), removes the tree and ends as the
// test did. The refusals are those of tools/README.md, "stage".
#include <fcntl.h>
#include <sys/poll.h>
#include <sys/stat.h>

// WIFEXITED, WEXITSTATUS, WIFSIGNALED and WTERMSIG: misc-include-cleaner
// attributes the POSIX macros to this C header (docs/style.md, "A POSIX
// macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>

// SIGTERM and SIGKILL: misc-include-cleaner attributes the signal names to
// this C header, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the declarations' header.
#include <signal.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_environment.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/stage.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::StartsWith;

// What a shell reports for a death by a signal, the number added to it.
constexpr int kSignalExit = 128;
// chosen: rw for everyone, for a test that is another user.
constexpr mode_t kFifoMode = 0666;
// What the launcher ends with when it could not run the test.
constexpr int kNotRun = 127;
// The exit code the probe is asked for.
constexpr int kProbeExit = 9;
constexpr std::string_view kLauncher = "/test/data/stage_static";
constexpr std::string_view kProbe = "/test/data/stage_probe_static";
constexpr std::string_view kBase = "/tmp/stage-main-test";
// chosen: rwxr-xr-x, so that the test's user may enter what root made.
constexpr mode_t kDirectoryMode = 0755;
// chosen: rwxrwxrwt, as /dev/shm is.
constexpr mode_t kSharedMode = 01777;

// A tree of Bazel's shape in the guest: the runfiles hold the probe (a link to
// the guest's own copy, as runfiles are), the test's temporary directory
// is root's and not the user's, and its parent is where the launcher stages.
class StageMainTest : public ::testing::Test {
 protected:
  void SetUp() override {
    RemoveAll(kBase);
    // The guest has no /dev/shm, where the launcher makes the root of a
    // namespace (an executor has it); devtmpfs, like it, is memory.
    absl::Status shm = BackingMkdirat(DirFd::kCwd, "/dev/shm", kSharedMode);
    ASSERT_TRUE(shm.ok() || StatusToErrno(shm) == EEXIST) << shm;
    workspace_ = absl::StrCat(runfiles_, "/_main");
    for (const std::string &path :
         {std::string(kBase), absl::StrCat(kBase, "/bazel-out"),
          absl::StrCat(kBase, "/bazel-out/k8-fastbuild"),
          absl::StrCat(kBase, "/bazel-out/k8-fastbuild/bin"),
          absl::StrCat(kBase, "/bazel-out/k8-fastbuild/bin/t.runfiles"),
          workspace_, absl::StrCat(kBase, "/parent"), tmpdir_}) {
      ASSERT_THAT(BackingMkdirat(DirFd::kCwd, path, kDirectoryMode), IsOk());
    }
    ASSERT_THAT(syscalls::chmod(tmpdir_, 0700), IsOk());
    ASSERT_THAT(syscalls::symlink(kProbe, workspace_ + "/probe"), IsOk());
  }
  void TearDown() override { RemoveAll(kBase); }

  static absl::StatusOr<ProgramRun> Launch(
      std::vector<std::pair<std::string, std::string>> environment,
      std::vector<std::string> arguments) {
    arguments.insert(arguments.begin(), std::string(kLauncher));
    return RunProgram(kLauncher, arguments, Capture::kOutput,
                      {.environment = environment});
  }

  // The same with the descriptors the launcher may have limited to `limit`
  // (RLIMIT_NOFILE, set by the shell that runs it: the caller needs its own).
  static absl::StatusOr<ProgramRun> LaunchWithDescriptors(
      int limit, std::vector<std::string> arguments) {
    std::vector<std::string> argv = {"sh",
                                     "-c",
                                     R"(ulimit -n "$1" && shift && exec "$@")",
                                     "sh",
                                     absl::StrCat(limit),
                                     std::string(kLauncher)};
    argv.insert(argv.end(), arguments.begin(), arguments.end());
    return RunProgram("/bin/sh", argv, Capture::kOutput);
  }

  // The launcher, started and not waited for, with the test's variables in its
  // environment: its pid.
  absl::StatusOr<pid_t> StartLauncher(
      const std::vector<std::string> &arguments) {
    std::vector<std::string> argv = {std::string(kLauncher)};
    argv.insert(argv.end(), arguments.begin(), arguments.end());
    ASSIGN_OR_RETURN(pid_t launcher, syscalls::fork());
    if (launcher == 0) {
      for (const auto &[name, value] : TestEnvironment()) {
        if (!syscalls::setenv(name, value, /*overwrite=*/true).ok()) {
          syscalls::_exit(kNotRun);
        }
      }
      syscalls::execv(kLauncher, argv).IgnoreError();
      syscalls::_exit(kNotRun);
    }
    return launcher;
  }

  // The variables Bazel gives a test.
  std::vector<std::pair<std::string, std::string>> TestEnvironment() const {
    return {{"TEST_SRCDIR", runfiles_},
            {"RUNFILES_DIR", runfiles_},
            {"TEST_WORKSPACE", "_main"},
            {"TEST_TMPDIR", tmpdir_}};
  }

  std::string Report(std::string_view name) {
    absl::StatusOr<std::string> text = ReadFileToString(report_);
    EXPECT_THAT(text, IsOk());
    std::string key = absl::StrCat(name, "=");
    size_t at = text.value_or("").find(key);
    if (at == std::string::npos) return "";
    size_t end = text->find('\n', at);
    return text->substr(at + key.size(), end - at - key.size());
  }

  const std::string runfiles_ =
      absl::StrCat(kBase, "/bazel-out/k8-fastbuild/bin/t.runfiles");
  std::string workspace_;
  const std::string tmpdir_ = absl::StrCat(kBase, "/parent/tmp");
  const std::string report_ = absl::StrCat(tmpdir_, "/report");
};

TEST_F(StageMainTest, ATestRunsStagedAsCisUserAndItsExitCodeIsTheLaunchers) {
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       Launch(TestEnvironment(), {"./probe", report_, "7"}));
  ASSERT_TRUE(WIFEXITED(run.wait_status)) << run.output;
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 7) << run.output;
  // What the launcher says on its way: that it stages, and what it staged as
  // it starts the test (the probe, a link; no dangling symlink).
  EXPECT_THAT(run.output, StartsWith("stage: +"));
  EXPECT_THAT(run.output,
              HasSubstr(absl::StrCat(" ms: staging ", runfiles_, " on host ")));
  EXPECT_THAT(run.output, HasSubstr(", boot "));
  EXPECT_THAT(run.output, HasSubstr(" ms: staged 1 files (0 linked, 0 copied, "
                                    "1 bound), "));
  // As root in a guest the launcher has a namespace of its own, so nothing
  // is staged on the disk.
  EXPECT_THAT(run.output, Not(HasSubstr("no namespace")));
  EXPECT_THAT(run.output, HasSubstr(" bytes; starting "));
  EXPECT_THAT(run.output,
              HasSubstr(" ms: the test ended, wait status 1792\nstage: +"));
  EXPECT_THAT(run.output, HasSubstr(" ms: removed the staged tree\n"));
  EXPECT_EQ(Report("uid"), "1001");
  EXPECT_EQ(Report("euid"), "1001");
  EXPECT_EQ(Report("staged"), "1");
  // The user's home is its temporary directory: no other is its to write.
  EXPECT_EQ(Report("home"), tmpdir_);
  std::string srcdir = Report("srcdir");
  EXPECT_THAT(srcdir, StartsWith("/dev/shm/stage."));
  EXPECT_THAT(srcdir, HasSubstr("/sandbox/processwrapper-sandbox/"));
  EXPECT_EQ(Report("cwd"), srcdir + "/_main");
  // The root of the namespace is gone from /dev/shm too.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> shm, ListDirectory("/dev/shm"));
  EXPECT_THAT(shm, ::testing::IsEmpty());
  // The staged tree is gone; the test's own directory stays, the user's.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> left,
                       ListDirectory(absl::StrCat(kBase, "/parent")));
  EXPECT_THAT(left, ElementsAre("tmp"));
  ASSERT_OK_AND_ASSIGN(struct stat dir, BackingFstatat(DirFd::kCwd, tmpdir_));
  EXPECT_EQ(dir.st_uid, kCiUser.uid);
}

// With no /dev/shm to make the namespace's root in, the launcher stages on the
// disk as it did, and says in its line which step failed and why.
TEST_F(StageMainTest, ANamespaceThatCannotBeHadFallsBackToTheDiskAndSaysWhy) {
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, "/dev/shm", AT_REMOVEDIR), IsOk());
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       Launch(TestEnvironment(), {"./probe", report_, "7"}));
  ASSERT_TRUE(WIFEXITED(run.wait_status)) << run.output;
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 7) << run.output;
  EXPECT_THAT(run.output, HasSubstr(" bytes on disk, no namespace: "));
  EXPECT_THAT(run.output, HasSubstr("make a root in /dev/shm"));
  EXPECT_THAT(Report("srcdir"),
              StartsWith(absl::StrCat(kBase, "/parent/stage.")));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> left,
                       ListDirectory(absl::StrCat(kBase, "/parent")));
  EXPECT_THAT(left, ElementsAre("tmp"));
}

// A tree that cannot be staged in the namespace is refused as on the disk, and
// the namespace's root does not stay in /dev/shm.
TEST_F(StageMainTest, ATreeItCannotStageInTheNamespaceLeavesNothingInDevShm) {
  ASSERT_THAT(
      BackingMknodat(DirFd::kCwd, workspace_ + "/fifo", S_IFIFO | kFifoMode, 0),
      IsOk());
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       Launch(TestEnvironment(), {"./probe", report_}));
  ASSERT_TRUE(WIFEXITED(run.wait_status)) << run.output;
  EXPECT_EQ(WEXITSTATUS(run.wait_status), kNotRun) << run.output;
  EXPECT_THAT(run.output, HasSubstr("fifo is neither a file nor a directory"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> shm, ListDirectory("/dev/shm"));
  EXPECT_THAT(shm, ::testing::IsEmpty());
}

TEST_F(StageMainTest,
       ATestThatDiesOfASignalMakesTheLauncherEndWithASignalCode) {
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       Launch(TestEnvironment(), {"./probe", report_, "-15"}));
  ASSERT_TRUE(WIFEXITED(run.wait_status)) << run.output;
  EXPECT_EQ(WEXITSTATUS(run.wait_status), kSignalExit + SIGTERM);
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> left,
                       ListDirectory(absl::StrCat(kBase, "/parent")));
  EXPECT_THAT(left, ElementsAre("tmp"));
}

// The bit of a signal in the mask /proc/PID/status shows.
uint64_t SignalBit(int signal) { return uint64_t{1} << (signal - 1); }

// A signal sent to the launcher reaches the test, and the launcher cleans up:
// the test tells a fifo it runs and waits on another that nobody opens, the
// test of this file kills the launcher with SIGTERM and finds the launcher's
// exit code to be SIGTERM's, and no tree left. The launcher dying of the
// signal itself would leave the tree, which is what this shows. No wait is
// for what may not come: it is on the fifo and on the launcher's pidfd, and
// the launcher's end is waited for after the kill.
TEST_F(StageMainTest, ASignalToTheLauncherReachesTheTestAndTheTreeIsRemoved) {
  std::string ready = absl::StrCat(kBase, "/ready");
  std::string hold = absl::StrCat(kBase, "/hold");
  for (const std::string &fifo : {ready, hold}) {
    ASSERT_THAT(BackingMknodat(DirFd::kCwd, fifo, S_IFIFO | kFifoMode, 0),
                IsOk());
    ASSERT_THAT(BackingFchmodat(DirFd::kCwd, fifo, kFifoMode, 0), IsOk());
  }
  // Read-write, so that opening it waits for no writer.
  ASSERT_OK_AND_ASSIGN(FileDescriptor told,
                       BackingOpenat(DirFd::kCwd, ready, O_RDWR));
  ASSERT_OK_AND_ASSIGN(
      pid_t launcher, StartLauncher({"./probe", report_, "wait", ready, hold}));
  ASSERT_OK_AND_ASSIGN(FileDescriptor launcher_fd,
                       syscalls::pidfd_open(launcher));
  std::array<syscalls::PollEntry, 2> entries{
      {{.fd = told, .events = POLLIN}, {.fd = launcher_fd, .events = POLLIN}}};
  ASSERT_THAT(syscalls::poll(entries, absl::InfiniteDuration()), IsOk());
  // The launcher is ended, however this test does, so that no wait of it is
  // for what does not come.
  auto ended = [&](int *status) {
    syscalls::kill(launcher, SIGKILL).IgnoreError();
    syscalls::waitpid(launcher, status, 0).IgnoreError();
  };
  if (entries[0].revents == 0) {
    int status = 0;
    ended(&status);
    FAIL() << "the launcher ended before the test ran";
  }
  // The test starts with no signal blocked, or the signal would stay pending.
  uint64_t blocked = 0;
  ASSERT_TRUE(absl::SimpleHexAtoi(Report("sigblk"), &blocked));
  if ((blocked & SignalBit(SIGTERM)) != 0) {
    int status = 0;
    ended(&status);
    FAIL() << "the test has SIGTERM blocked: " << Report("sigblk");
  }
  ASSERT_THAT(syscalls::kill(launcher, SIGTERM), IsOk());
  int wait_status = 0;
  ASSERT_THAT(syscalls::waitpid(launcher, &wait_status, 0), IsOk());
  ASSERT_TRUE(WIFEXITED(wait_status));
  EXPECT_EQ(WEXITSTATUS(wait_status), kSignalExit + SIGTERM);
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> left,
                       ListDirectory(absl::StrCat(kBase, "/parent")));
  EXPECT_THAT(left, ElementsAre("tmp"));
}

// An empty argument of the test is an argument of the test, in its place.
TEST_F(StageMainTest, AnEmptyArgumentOfTheTestStaysAnArgument) {
  ASSERT_OK_AND_ASSIGN(
      ProgramRun run,
      Launch(TestEnvironment(), {"./probe", report_, "0", "", "x"}));
  ASSERT_TRUE(WIFEXITED(run.wait_status)) << run.output;
  EXPECT_EQ(Report("argc"), "5");
}

TEST_F(StageMainTest, ATreeItCannotStageIsARefusalWithAFixAndExit127) {
  ASSERT_OK_AND_ASSIGN(
      ProgramRun run, Launch({{"TEST_TMPDIR", tmpdir_}}, {"./probe", report_}));
  ASSERT_TRUE(WIFEXITED(run.wait_status));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 127);
  EXPECT_THAT(run.output,
              HasSubstr("TEST_SRCDIR or TEST_WORKSPACE is not set; fix: "
                        "run the launcher as a Bazel test does"));
  EXPECT_THAT(run.output,
              HasSubstr("; see tools/README.md, section \"stage\""));
}

// Whether a run ended before the launcher's main, for want of descriptors, in
// a sanitizer build's runtime: the loader's own refusal to load the launcher
// (its message names the launcher), or the sanitizer's failed CHECK of a pipe
// it opens at start-up.
bool RuntimeRanOutOfDescriptors(const ProgramRun &run) {
  if (!WIFEXITED(run.wait_status)) return false;
  return (WEXITSTATUS(run.wait_status) == kNotRun &&
          absl::StartsWith(run.output,
                           absl::StrCat(kLauncher,
                                        ": error while loading shared "
                                        "libraries"))) ||
         (WEXITSTATUS(run.wait_status) != 0 &&
          absl::StrContains(run.output, "Sanitizer: CHECK failed") &&
          absl::StrContains(run.output, "pipe(fds)"));
}

// The launcher with so few descriptors that some file it opens cannot be (the
// standard three, and one for each of the launcher's files that is open at
// once; a profile of a coverage run holds one more): each refusal is the
// launcher's exit 127 and its message, and a limit that is room enough runs the
// test.
TEST_F(StageMainTest, ALauncherThatCannotOpenAFileSaysSoAndExits127) {
  // chosen: from no descriptor to open the first file with, to enough for the
  // launcher but not for the staging's own, whichever the build.
  constexpr int kFewest = 3;
  constexpr int kMost = 7;
  int refused = 0;
  for (int limit = kFewest; limit <= kMost; ++limit) {
    ASSERT_OK_AND_ASSIGN(ProgramRun run,
                         LaunchWithDescriptors(limit, {"./probe", report_}));
    ASSERT_TRUE(WIFEXITED(run.wait_status)) << run.output;
    if (RuntimeRanOutOfDescriptors(run)) {
      // A sanitizer build's runtime, before main: the dynamic loader loading
      // the extra shared objects (exit 127, its own message), or the
      // sanitizer's own start-up (a failed CHECK on pipe). That is no refusal
      // of the launcher's, and not counted.
    } else if (WEXITSTATUS(run.wait_status) == kNotRun) {
      ++refused;
      EXPECT_THAT(run.output, StartsWith("stage: ")) << limit;
    } else {
      EXPECT_EQ(WEXITSTATUS(run.wait_status), 0) << limit << run.output;
    }
  }
  EXPECT_GT(refused, 0);
}

// The launcher run by the launcher, as a user that is not root: it runs its
// test as it is, with no staging of its own (the outer one's tree is the
// test's), and ends with its exit code.
TEST_F(StageMainTest, AnUnprivilegedLauncherRunsTheTestAsItIs) {
  ASSERT_THAT(syscalls::symlink(kLauncher, workspace_ + "/stage"), IsOk());
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       Launch(TestEnvironment(), {"./stage", "./probe", report_,
                                                  absl::StrCat(kProbeExit)}));
  ASSERT_TRUE(WIFEXITED(run.wait_status)) << run.output;
  EXPECT_EQ(WEXITSTATUS(run.wait_status), kProbeExit) << run.output;
  EXPECT_EQ(Report("uid"), "1001");
  // Staged once, by the outer launcher: the inner one added no tree and said
  // nothing.
  size_t first = run.output.find(" ms: staging ");
  EXPECT_NE(first, std::string::npos) << run.output;
  EXPECT_EQ(run.output.find(" ms: staging ", first + 1), std::string::npos)
      << run.output;
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> left,
                       ListDirectory(absl::StrCat(kBase, "/parent")));
  EXPECT_THAT(left, ElementsAre("tmp"));
}

}  // namespace
}  // namespace dcfs
