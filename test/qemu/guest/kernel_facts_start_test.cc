// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs's start, its mount helper and its remount take from the kernel:
// what becomes of a signal that is ignored, over a block, an execve and a
// child's end; what a mountinfo line shows and a remount keeps; and which
// mounts quotactl(2) takes a special file of. No dcfs. Read at Linux v6.12,
// v6.18 and v7.3-rc7, and run on each.
#include <bits/types/sigset_t.h>
#include <fcntl.h>
#include <linux/quota.h>
// include-cleaner looks for the SIG* macros in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <signal.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)
#include <sys/poll.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

// ---------------------------------------------------------------------------
// Signals
// ---------------------------------------------------------------------------

// An ignored signal is dropped as it is sent, unless it is blocked: then it
// stays pending (kernel/signal.c:sig_ignored), and a signalfd gives it out.
TEST(IgnoredSignalFactsTest, ABlockedOneIsKeptThoughIgnored) {
  absl::StatusOr<std::string> pending =
      InChild([]() -> absl::StatusOr<std::string> {
        RETURN_IF_ERROR(syscalls::sigaction(SIGHUP, SIG_IGN));
        sigset_t hangup;
        sigemptyset(&hangup);
        sigaddset(&hangup, SIGHUP);
        ASSIGN_OR_RETURN(FileDescriptor signals, syscalls::signalfd(hangup));
        std::string all;
        for (int how : {SIG_UNBLOCK, SIG_BLOCK}) {
          RETURN_IF_ERROR(syscalls::pthread_sigmask(how, hangup));
          RETURN_IF_ERROR(syscalls::kill(syscalls::getpid(), SIGHUP));
          ASSIGN_OR_RETURN(short ready, syscalls::poll(signals, POLLIN, 0));
          absl::StrAppend(&all, how == SIG_BLOCK ? "blocked: " : "not: ",
                          ready == POLLIN ? "pending; " : "dropped; ");
        }
        return all;
      });
  EXPECT_THAT(pending, IsOkAndHolds("not: dropped; blocked: pending; "));
}

// The signals of the mask that the line `name` of a /proc/PID/status shows.
absl::StatusOr<uint64_t> MaskOf(std::string_view status,
                                std::string_view name) {
  for (std::string_view line : absl::StrSplit(status, '\n')) {
    std::vector<std::string_view> words = absl::StrSplit(line, '\t');
    uint64_t mask = 0;
    if (words.size() == 2 && words[0] == name &&
        absl::SimpleHexAtoi(words[1], &mask)) {
      return mask;
    }
  }
  return NotFoundErrorBuilder() << name << " in " << status;
}

constexpr uint64_t Bit(int sig) { return uint64_t{1} << (sig - 1); }

void DoNothing(int) {}

// An execve keeps SIG_IGN and makes a handler SIG_DFL
// (kernel/signal.c:flush_signal_handlers): the masks of the new program, which
// prints its own /proc/self/status.
TEST(IgnoredSignalFactsTest, AnIgnoreSurvivesExecveAndAHandlerDoesNot) {
  std::string path = absl::StrCat(TestTmp(), "/status_after_execve");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor out,
      BackingOpenat(DirFd::kCwd, path, O_WRONLY | O_CREAT | O_EXCL, 0600));
  ASSERT_OK_AND_ASSIGN(pid_t pid, syscalls::fork());
  if (pid == 0) {
    std::string argv[] = {"cat", "/proc/self/status"};
    bool ready = syscalls::sigaction(SIGHUP, SIG_IGN).ok() &&
                 syscalls::sigaction(SIGINT, DoNothing).ok() &&
                 syscalls::dup2(out, STDOUT_FILENO).ok();
    // Returns only if the exec failed.
    if (ready) LogIfFailed(syscalls::execv("/bin/busybox", argv), "the test");
    syscalls::_exit(1);
  }
  int ended = 0;
  ASSERT_THAT(syscalls::waitpid(pid, &ended, 0), IsOk());
  ASSERT_EQ(ended, 0);
  ASSERT_OK_AND_ASSIGN(std::string status, ReadFileToString(path));
  ASSERT_OK_AND_ASSIGN(uint64_t ignored, MaskOf(status, "SigIgn:"));
  ASSERT_OK_AND_ASSIGN(uint64_t caught, MaskOf(status, "SigCgt:"));
  EXPECT_EQ(ignored & (Bit(SIGHUP) | Bit(SIGINT)), Bit(SIGHUP));
  EXPECT_EQ(caught & (Bit(SIGHUP) | Bit(SIGINT)), 0u);
}

// The child of a process that ignores SIGCHLD is reaped as it exits
// (kernel/signal.c:do_notify_parent), and a wait for it is ECHILD.
TEST(IgnoredSignalFactsTest, AnIgnoredSigchldLeavesNoChildToWaitFor) {
  absl::StatusOr<std::string> waited =
      InChild([]() -> absl::StatusOr<std::string> {
        RETURN_IF_ERROR(syscalls::sigaction(SIGCHLD, SIG_IGN));
        ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
        if (pid == 0) syscalls::_exit(1);
        int ended = 0;
        return ErrnoToErrorName(
            StatusToErrno(syscalls::waitpid(pid, &ended, 0).status()));
      });
  EXPECT_THAT(waited, IsOkAndHolds("ECHILD"));
}

// ---------------------------------------------------------------------------
// A mount's flags
// ---------------------------------------------------------------------------

// Of the mountinfo line whose fifth field is `mountpoint`: its sixth field, and
// the first word of the third after the "-" (fs/proc_namespace.c:
// show_mountinfo), as "MOUNT OPTIONS / ro" or "/ rw".
absl::StatusOr<std::string> OptionsOf(std::string_view mountpoint) {
  constexpr size_t kMountPoint = 4;
  constexpr size_t kMountOptions = 5;
  constexpr ptrdiff_t kSuperOptionsAfterDash = 3;
  ASSIGN_OR_RETURN(std::string mountinfo,
                   ReadFileToString("/proc/self/mountinfo"));
  for (std::string_view line : absl::StrSplit(mountinfo, '\n')) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    if (fields.size() <= kMountOptions || fields[kMountPoint] != mountpoint) {
      continue;
    }
    auto dash = absl::c_find(fields, "-");
    if (fields.end() - dash <= kSuperOptionsAfterDash) break;
    std::vector<std::string_view> super =
        absl::StrSplit(*(dash + kSuperOptionsAfterDash), ',');
    return absl::StrCat(fields[kMountOptions], " / ", super[0]);
  }
  return NotFoundErrorBuilder() << mountpoint << " in " << mountinfo;
}

// A remount takes away each flag it is not given (fs/namespace.c:path_mount),
// but the atime mode, which goes only if it names one of its flags. relatime is
// what no flag gives, and strictatime is shown as neither
// (fs/proc_namespace.c:show_vfsmnt_opts). MS_BIND remounts the mount alone, and
// its flag and the superblock's then differ.
TEST(MountFlagFactsTest, ARemountKeepsOnlyTheAtimeModeItDoesNotName) {
  std::string mountpoint = absl::StrCat(TestTmp(), "/flags");
  ASSERT_THAT(Mkdir(mountpoint), IsOk());
  ASSERT_THAT(BackingMount("flags", mountpoint, "tmpfs",
                           MS_NOSUID | MS_NODEV | MS_NOEXEC | MS_NOSYMFOLLOW |
                               MS_NOATIME,
                           nullptr),
              IsOk());
  std::vector<std::string> shown;
  auto show = [&]() -> absl::Status {
    ASSIGN_OR_RETURN(std::string options, OptionsOf(mountpoint));
    shown.push_back(options);
    return absl::OkStatus();
  };
  ASSERT_THAT(show(), IsOk());
  for (uint64_t flags :
       std::initializer_list<uint64_t>{0, MS_NODIRATIME, 0, MS_STRICTATIME,
                                       MS_BIND | MS_RDONLY, MS_RDONLY}) {
    ASSERT_THAT(
        BackingMount(nullptr, mountpoint, nullptr, MS_REMOUNT | flags, nullptr),
        IsOk());
    ASSERT_THAT(show(), IsOk());
  }
  EXPECT_THAT(shown, testing::ElementsAre(
                         "rw,nosuid,nodev,noexec,noatime,nosymfollow / rw",
                         "rw,noatime / rw", "rw,nodiratime,relatime / rw",
                         "rw,nodiratime,relatime / rw", "rw / rw", "ro / rw",
                         "ro / ro"));
  EXPECT_THAT(BackingUmount2(mountpoint, 0), IsOk());
}

// quotactl(2) refuses a special file on a nodev mount (block/bdev.c:
// lookup_bdev, may_open_dev) before it looks for a superblock of its number.
TEST(MountFlagFactsTest, QuotactlTakesNoSpecialFileOfANodevMount) {
  std::vector<std::string> answers;
  for (uint64_t flags : std::initializer_list<uint64_t>{0, MS_NODEV}) {
    std::string mountpoint =
        absl::StrCat(TestTmp(), flags == 0 ? "/dev" : "/nodev");
    ASSERT_THAT(Mkdir(mountpoint), IsOk());
    ASSERT_THAT(BackingMount("special", mountpoint, "tmpfs", flags, nullptr),
                IsOk());
    std::string node = absl::StrCat(mountpoint, "/node");
    // A number that no superblock has: anonymous ones are given lowest first
    // (fs/super.c:get_anon_bdev).
    constexpr unsigned kUnused = (1U << 20) - 1;
    ASSERT_THAT(BackingMknodat(DirFd::kCwd, node, S_IFBLK | S_IRUSR,
                               makedev(0, kUnused)),
                IsOk());
    answers.push_back(ErrnoToErrorName(StatusToErrno(
        syscalls::quotactl(QCMD(Q_GETFMT, USRQUOTA), node, 0, nullptr))));
    EXPECT_THAT(BackingUmount2(mountpoint, 0), IsOk());
  }
  EXPECT_THAT(answers, testing::ElementsAre("ENODEV", "EACCES"));
}

}  // namespace
}  // namespace dcfs
