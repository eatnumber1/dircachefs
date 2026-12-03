// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bench/process.h"

#include <fcntl.h>
#include <signal.h>
#include <sys/types.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/files.h"

namespace dcfs_bench {
namespace {

// chosen: the mode of a new log file under the usual umask 022 (umask(2):
// 0666 & ~022 = 0644).
constexpr mode_t kLogMode = 0644;
// bash(1), EXIT STATUS: a command that is not found exits 127, the status a
// child reports when it cannot exec its program.
constexpr int kExecFailedStatus = 127;
// chosen: WaitMounted checks every 10 ms.
constexpr int64_t kPollMicros = 10'000;
// One second of kPollMicros polls.
constexpr int kPollsPerSecond = static_cast<int>(1'000'000 / kPollMicros);
// strtoull(3)'s base for the VmRSS value of /proc/PID/status (proc(5)).
constexpr int kDecimalBase = 10;
// IEC 80000-13: 1 KiB is 2^10 bytes, the unit /proc/PID/status gives VmRSS in
// (kB).
constexpr uint64_t kKiB = uint64_t{1} << 10;

}  // namespace

void SleepMicros(long micros) {
  const struct timespec duration = {.tv_sec = micros / 1'000'000,
                                    .tv_nsec = (micros % 1'000'000) * 1000};
  dcfs::syscalls::nanosleep(duration).IgnoreError();
}

bool IsMounted(const std::string &mnt) {
  absl::StatusOr<std::string> info =
      dcfs::testonly::ReadFileToString("/proc/self/mountinfo");
  if (!info.ok()) return false;
  const std::string needle = " " + mnt + " ";
  for (std::string_view line : absl::StrSplit(*info, '\n')) {
    if (absl::StrContains(line, needle) && absl::StrContains(line, "fuse")) {
      return true;
    }
  }
  return false;
}

bool DcfsProcess::Start(const std::string &dcfs, const std::string &src,
                        const std::string &db, const std::string &mnt,
                        const std::vector<std::string> &flags) {
  mnt_ = mnt;
  // dcfs dispatches on argv[0] (phase 15): it runs as mount.dcfs, in the
  // foreground, with each flag as a dcfs.<flag> mount option.
  std::string options = "dcfs.foreground,dcfs.cache_db=" + db;
  for (const std::string &flag : flags) {
    options += ",dcfs." + (flag.starts_with("--") ? flag.substr(2) : flag);
  }
  std::vector<std::string> args = {"mount.dcfs", "-o", options, src, mnt};
  absl::StatusOr<pid_t> forked = dcfs::syscalls::fork();
  if (!forked.ok()) return false;
  pid_ = *forked;
  if (pid_ == 0) {
    absl::StatusOr<dcfs::FileDescriptor> log =
        dcfs::backing::Openat(dcfs::DirFd::Cwd(), "/tmp/dcfs-bench.log",
                              O_WRONLY | O_CREAT | O_APPEND, kLogMode);
    if (log.ok()) {
      dcfs::syscalls::dup2(*log, 1).IgnoreError();
      dcfs::syscalls::dup2(*log, 2).IgnoreError();
    }
    dcfs::syscalls::execv(dcfs, args).IgnoreError();
    dcfs::syscalls::_exit(kExecFailedStatus);
  }
  return true;
}

bool DcfsProcess::WaitMounted(int seconds) {
  for (int i = 0; i < seconds * kPollsPerSecond; ++i) {
    if (IsMounted(mnt_)) return true;
    int status = 0;
    absl::StatusOr<pid_t> reaped =
        dcfs::syscalls::waitpid(pid_, &status, WNOHANG);
    if (reaped.ok() && *reaped == pid_) {
      pid_ = -1;
      return false;
    }
    SleepMicros(kPollMicros);
  }
  return false;
}

void DcfsProcess::Stop() {
  if (pid_ <= 0) return;
  dcfs::syscalls::kill(pid_, SIGTERM).IgnoreError();
  int status = 0;
  dcfs::syscalls::waitpid(pid_, &status, 0).IgnoreError();
  pid_ = -1;
  if (IsMounted(mnt_)) {
    dcfs::backing::Umount2(mnt_, MNT_DETACH).IgnoreError();
  }
}

void DcfsProcess::Crash() {
  if (pid_ <= 0) return;
  dcfs::syscalls::kill(pid_, SIGKILL).IgnoreError();
  int status = 0;
  dcfs::syscalls::waitpid(pid_, &status, 0).IgnoreError();
  pid_ = -1;
  dcfs::backing::Umount2(mnt_, MNT_DETACH).IgnoreError();
}

uint64_t RssBytes(pid_t pid) {
  absl::StatusOr<std::string> status = dcfs::testonly::ReadFileToString(
      "/proc/" + std::to_string(pid) + "/status");
  if (!status.ok()) return 0;
  for (std::string_view line : absl::StrSplit(*status, '\n')) {
    if (absl::ConsumePrefix(&line, "VmRSS:")) {
      return strtoull(std::string(line).c_str(), nullptr, kDecimalBase) * kKiB;
    }
  }
  return 0;
}

void DropCaches(int what) {
  dcfs::syscalls::sync();
  absl::StatusOr<dcfs::FileDescriptor> fd = dcfs::backing::Openat(
      dcfs::DirFd::Cwd(), "/proc/sys/vm/drop_caches", O_WRONLY);
  if (!fd.ok()) return;
  char c = static_cast<char>('0' + what);
  if (absl::StatusOr<size_t> n = dcfs::backing::Write(*fd, &c, 1);
      !n.ok() || *n != 1) {
    fprintf(stderr, "drop_caches: wrote %zu of 1 byte: %s\n",
            n.ok() ? *n : size_t{0}, n.status().ToString().c_str());
  }
}

}  // namespace dcfs_bench
