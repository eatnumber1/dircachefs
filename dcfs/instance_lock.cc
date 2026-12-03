// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/instance_lock.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/sysmacros.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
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
  if (absl::Status locked = syscalls::flock(cache_file, LOCK_EX | LOCK_NB);
      !locked.ok()) {
    if (StatusToErrno(locked) == EWOULDBLOCK) return std::nullopt;
    // ENOLCK: the kernel had no memory for the lock (flock(2)).
    return locked;
  }
  return InstanceLock(std::move(cache_file));
}

absl::StatusOr<InstanceLock::State> InstanceLock::Probe(
    const FileDescriptor &cache_file) {
  if (absl::Status locked = syscalls::flock(cache_file, LOCK_SH | LOCK_NB);
      !locked.ok()) {
    if (StatusToErrno(locked) == EWOULDBLOCK) return State::kHeld;
    // ENOLCK, as in TryAcquire.
    return locked;
  }
  return State::kFree;
}

absl::Status InstanceLock::Await(const FileDescriptor &cache_file) {
  return syscalls::flock(cache_file, LOCK_SH);
}

absl::StatusOr<std::optional<pid_t>> InstanceLock::Holder(
    const FileDescriptor &cache_file) {
  // By procfs: a stat by descriptor is a backing call (backing_syscalls.h),
  // and the cache database is no backing file.
  ASSIGN_OR_RETURN(struct stat st, syscalls::stat(ProcFdPath(cache_file)));
  ASSIGN_OR_RETURN(dev_t dev, LockDevice(cache_file));
  ASSIGN_OR_RETURN(std::string locks, ReadProcFile("/proc/locks"));
  return FlockHolder(locks, dev, st.st_ino);
}

absl::StatusOr<dev_t> LockDevice(const FileDescriptor &fd) {
  ASSIGN_OR_RETURN(std::string fdinfo, ReadProcFile(ProcFdInfoPath(fd)));
  std::string_view mnt_id;
  for (std::string_view line : absl::StrSplit(fdinfo, '\n')) {
    if (absl::ConsumePrefix(&line, "mnt_id:")) {
      mnt_id = absl::StripAsciiWhitespace(line);
    }
  }
  ASSIGN_OR_RETURN(std::string mountinfo, ReadMountinfo());
  // A mountinfo line starts "mount ID, parent ID, major:minor, ..."
  // (show_mountinfo, fs/proc_namespace.c:143, Linux v7.3-rc7;
  // proc_pid_mountinfo(5) fields 1 to 3); the device is the third field, so a
  // shorter line has none.
  constexpr size_t kMountinfoMinFields = 3;
  for (std::string_view line : absl::StrSplit(mountinfo, '\n')) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    unsigned int major_number = 0;
    unsigned int minor_number = 0;
    if (fields.size() < kMountinfoMinFields || fields[0] != mnt_id) continue;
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
                                << ProcFdPath(fd) << " in /proc/self/mountinfo";
}

absl::Status InstanceLock::Release() && { return fd_.Close(); }

std::optional<pid_t> FlockHolder(std::string_view proc_locks, dev_t dev,
                                 ino_t ino) {
  std::string file = absl::StrFormat("%02x:%02x:%u", major(dev), minor(dev),
                                     static_cast<uint64_t>(ino));
  // A /proc/locks line split on spaces, empty fields skipped, is "N:", "FLOCK",
  // "ADVISORY", "WRITE", pid, file, start, end (lock_get_status,
  // fs/locks.c:2940-2985, Linux v7.3-rc7; proc_locks(5) fields 1 to 6); a
  // waiter's line has "->" second. The three indexes below are 0-based into
  // that split.
  // The lock type ("READ" or "WRITE"): fs/locks.c:2977-2978.
  constexpr size_t kProcLocksTypeField = 3;
  // The pid: fs/locks.c:2981.
  constexpr size_t kProcLocksPidField = 4;
  // "maj:min:ino", a representation userspace relies on: fs/locks.c:2980-2983.
  constexpr size_t kProcLocksFileField = 5;
  // The file is the last field read, so a shorter line has no holder.
  constexpr size_t kProcLocksMinFields = kProcLocksFileField + 1;
  for (std::string_view line : absl::StrSplit(proc_locks, '\n')) {
    std::vector<std::string_view> fields =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    pid_t pid = 0;
    if (fields.size() >= kProcLocksMinFields && fields[1] == "FLOCK" &&
        fields[kProcLocksTypeField] == "WRITE" &&
        fields[kProcLocksFileField] == file &&
        absl::SimpleAtoi(fields[kProcLocksPidField], &pid)) {
      return pid;
    }
  }
  return std::nullopt;
}

}  // namespace dcfs
