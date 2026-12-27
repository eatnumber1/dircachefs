// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bench/process.h"

#include <fcntl.h>
#include <signal.h>
#include <sys/poll.h>
#include <sys/types.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"

namespace dcfs {
namespace {

// chosen: the mode of a new log file under the usual umask 022 (umask(2):
// 0666 & ~022 = 0644).
constexpr mode_t kLogMode = 0644;
// bash(1), EXIT STATUS: a command that is not found exits 127, the status a
// child reports when it cannot exec its program.
constexpr int kExecFailedStatus = 127;
// IEC 80000-13: 1 KiB is 2^10 bytes, the unit /proc/PID/status gives VmRSS in
// (kB).
constexpr uint64_t kKiB = uint64_t{1} << 10;

}  // namespace

bool BenchIsMounted(const std::string &mnt) {
  absl::StatusOr<std::string> info = ReadFileToString("/proc/self/mountinfo");
  if (!info.ok()) return false;
  const std::string needle = " " + mnt + " ";
  for (std::string_view line : absl::StrSplit(*info, '\n')) {
    if (absl::StrContains(line, needle) && absl::StrContains(line, "fuse")) {
      return true;
    }
  }
  return false;
}

std::string BenchMountOptions(const std::string &db,
                              const std::vector<std::string> &flags) {
  std::string options = "foreground,cache_db=" + db;
  for (const std::string &flag : flags) {
    options += "," + (flag.starts_with("--") ? flag.substr(2) : flag);
  }
  return options;
}

absl::Status BenchDcfsProcess::Start(const std::string &dcfs,
                                     const std::string &src,
                                     const std::string &db,
                                     const std::string &mnt,
                                     const std::vector<std::string> &flags) {
  mnt_ = mnt;
  // dcfs dispatches on argv[0] (phase 15): it runs as mount.dcfs.
  std::vector<std::string> args = {"mount.dcfs", "-o",
                                   BenchMountOptions(db, flags), src, mnt};
  ASSIGN_OR_RETURN(pid_, syscalls::fork());
  if (pid_ == 0) {
    absl::StatusOr<FileDescriptor> log =
        BackingOpenat(DirFd::kCwd, "/tmp/dcfs-bench.log",
                      O_WRONLY | O_CREAT | O_APPEND, kLogMode);
    if (log.ok()) {
      syscalls::dup2(*log, 1).IgnoreError();
      syscalls::dup2(*log, 2).IgnoreError();
    }
    syscalls::execv(dcfs, args).IgnoreError();
    syscalls::_exit(kExecFailedStatus);
  }
  return WaitMounted();
}

// poll(2) on /proc/self/mountinfo reports POLLPRI|POLLERR when the mount table
// changed since the open or the last report (fs/proc_namespace.c:mounts_poll,
// Linux v7.3-rc7), so a mount made after a look at the table ends the wait.
absl::Status BenchDcfsProcess::WaitMounted() {
  ASSIGN_OR_RETURN(
      FileDescriptor mounts,
      BackingOpenat(DirFd::kCwd, "/proc/self/mountinfo", O_RDONLY));
  ASSIGN_OR_RETURN(FileDescriptor daemon, syscalls::pidfd_open(pid_));
  while (!BenchIsMounted(mnt_)) {
    syscalls::PollEntry fds[] = {{.fd = mounts, .events = POLLPRI | POLLERR},
                                 {.fd = daemon, .events = POLLIN}};
    RETURN_IF_ERROR(syscalls::poll(fds, absl::InfiniteDuration()).status());
    if ((fds[1].revents & POLLIN) != 0) {
      int status = 0;
      RETURN_IF_ERROR(syscalls::waitpid(pid_, &status, 0).status());
      pid_ = -1;
      return InternalErrorBuilder() << "dcfs exited before " << mnt_
                                    << " was mounted: wait status " << status;
    }
  }
  return absl::OkStatus();
}

void BenchDcfsProcess::Stop() {
  if (pid_ <= 0) return;
  syscalls::kill(pid_, SIGTERM).IgnoreError();
  int status = 0;
  syscalls::waitpid(pid_, &status, 0).IgnoreError();
  pid_ = -1;
  if (BenchIsMounted(mnt_)) {
    BackingUmount2(mnt_, MNT_DETACH).IgnoreError();
  }
}

void BenchDcfsProcess::Crash() {
  if (pid_ <= 0) return;
  syscalls::kill(pid_, SIGKILL).IgnoreError();
  int status = 0;
  syscalls::waitpid(pid_, &status, 0).IgnoreError();
  pid_ = -1;
  BackingUmount2(mnt_, MNT_DETACH).IgnoreError();
}

uint64_t BenchRssBytes(pid_t pid) {
  absl::StatusOr<std::string> status =
      ReadFileToString("/proc/" + absl::StrCat(pid) + "/status");
  if (!status.ok()) return 0;
  return BenchRssFromStatus(*status, pid);
}

uint64_t BenchRssFromStatus(std::string_view status, pid_t pid) {
  for (std::string_view line : absl::StrSplit(status, '\n')) {
    if (absl::ConsumePrefix(&line, "VmRSS:")) {
      // proc(5): the name, then a tab and spaces, the number, " kB".
      std::vector<std::string_view> fields =
          absl::StrSplit(line, absl::ByAnyChar(" \t"), absl::SkipEmpty());
      uint64_t kib = 0;
      if (fields.empty() || !absl::SimpleAtoi(fields[0], &kib)) {
        absl::FPrintF(stderr,
                      "bench: no number in the VmRSS line of pid %d: %s\n",
                      static_cast<int>(pid), line);
        return 0;
      }
      return kib * kKiB;
    }
  }
  return 0;
}

void BenchDropCaches(int what) {
  syscalls::sync();
  absl::StatusOr<FileDescriptor> fd =
      BackingOpenat(DirFd::kCwd, "/proc/sys/vm/drop_caches", O_WRONLY);
  if (!fd.ok()) return;
  char c = static_cast<char>('0' + what);
  if (absl::StatusOr<size_t> n = BackingWrite(*fd, &c, 1); !n.ok() || *n != 1) {
    absl::FPrintF(stderr, "drop_caches: wrote %zu of 1 byte: %s\n",
                  n.ok() ? *n : size_t{0}, n.status().ToString());
  }
}

}  // namespace dcfs
