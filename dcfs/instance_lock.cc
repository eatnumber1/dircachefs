// SPDX-License-Identifier: MIT
#include "dcfs/instance_lock.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/sysmacros.h>
#include <sys/types.h>

#include <cerrno>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/fd.h"
#include "dcfs/proc_file.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_flock.h"

namespace dcfs {

absl::StatusOr<std::optional<InstanceLock>> InstanceLock::TryAcquire(
    FileDescriptor cache_file) {
  if (absl::Status locked = syscalls::flock(*cache_file, LOCK_EX | LOCK_NB);
      !locked.ok()) {
    if (StatusToErrno(locked) == EWOULDBLOCK) return std::nullopt;
    // ENOLCK: the kernel had no memory for the lock (flock(2)).
    return locked;
  }
  return InstanceLock(std::move(cache_file));
}

absl::StatusOr<InstanceLock::State> InstanceLock::Probe(int cache_file) {
  if (absl::Status locked = syscalls::flock(cache_file, LOCK_SH | LOCK_NB);
      !locked.ok()) {
    if (StatusToErrno(locked) == EWOULDBLOCK) return State::kHeld;
    // ENOLCK, as in TryAcquire.
    return locked;
  }
  return State::kFree;
}

absl::Status InstanceLock::Await(int cache_file) {
  return syscalls::flock(cache_file, LOCK_SH);
}

absl::StatusOr<std::optional<pid_t>> InstanceLock::Holder(int cache_file) {
  // By procfs: a stat by descriptor is a backing call (backing_syscalls.h),
  // and the cache database is no backing file.
  ASSIGN_OR_RETURN(struct stat st,
                   syscalls::stat(absl::StrCat("/proc/self/fd/", cache_file)));
  ASSIGN_OR_RETURN(dev_t dev, LockDevice(cache_file));
  ASSIGN_OR_RETURN(std::string locks, ReadProcFile("/proc/locks"));
  return FlockHolder(locks, dev, st.st_ino);
}

absl::StatusOr<dev_t> LockDevice(int fd) {
  ASSIGN_OR_RETURN(std::string fdinfo,
                   ReadProcFile(absl::StrCat("/proc/self/fdinfo/", fd)));
  std::string_view mnt_id;
  for (std::string_view line : absl::StrSplit(fdinfo, '\n')) {
    if (absl::ConsumePrefix(&line, "mnt_id:")) {
      mnt_id = absl::StripAsciiWhitespace(line);
    }
  }
  ASSIGN_OR_RETURN(std::string mountinfo, ReadMountinfo());
  for (std::string_view line : absl::StrSplit(mountinfo, '\n')) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    unsigned int major_number = 0;
    unsigned int minor_number = 0;
    if (fields.size() < 3 || fields[0] != mnt_id) continue;
    std::vector<std::string_view> numbers = absl::StrSplit(fields[2], ':');
    if (numbers.size() == 2 && absl::SimpleAtoi(numbers[0], &major_number) &&
        absl::SimpleAtoi(numbers[1], &minor_number)) {
      return makedev(major_number, minor_number);
    }
  }
  // A descriptor of a mount that is in no table of this namespace: a socket's
  // (sockfs's one mount is made by kern_mount and attached to no namespace,
  // Linux v7.3-rc7, net/socket.c:3412, fs/namespace.c:1256-1274), or a file of
  // a filesystem unmounted lazily since it was opened. A cache database on
  // such a filesystem, detached while the helper waits, reaches the second:
  // an error, which the helper reports after its unmount has succeeded.
  return InternalErrorBuilder() << "no mount " << mnt_id << " for descriptor "
                                << fd << " in /proc/self/mountinfo";
}

absl::Status InstanceLock::Release() && { return fd_.Close(); }

std::optional<pid_t> FlockHolder(std::string_view proc_locks, dev_t dev,
                                 ino_t ino) {
  std::string file = absl::StrFormat("%02x:%02x:%u", major(dev), minor(dev),
                                     static_cast<uint64_t>(ino));
  for (std::string_view line : absl::StrSplit(proc_locks, '\n')) {
    std::vector<std::string_view> fields =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    // "N:", "FLOCK", "ADVISORY", "WRITE", pid, file, start, end; a waiter's
    // line has "->" second.
    pid_t pid = 0;
    if (fields.size() >= 6 && fields[1] == "FLOCK" && fields[3] == "WRITE" &&
        fields[5] == file && absl::SimpleAtoi(fields[4], &pid)) {
      return pid;
    }
  }
  return std::nullopt;
}

}  // namespace dcfs
