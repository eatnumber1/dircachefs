// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_INSTANCE_LOCK_H_
#define DCFS_INSTANCE_LOCK_H_

// What a new instance of dcfs on a cache database needs from the one before
// it: the instance lock, an exclusive flock(2) on the database file, gone. A
// daemon holds it from startup until it has shut down (the kernel lets go of
// it if the process dies first), so that two daemons never share a cache
// database (audit-crash F7); fsck.dcfs holds it while it checks or rebuilds.
// The umount helper waits for the daemon's lock file instead
// (dcfs/umount_helper.h), which a daemon that exits in order outlives: it lets
// go of this lock in its own code first (Release, or the destructor), so that
// "the helper returned" means "the next start finds the database free" then
// (docs/design.md, "Unmount"). //tools:flock_users_test keeps every other
// flock(2) in production code to the umount helper's lock files.

#include <optional>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace dcfs {

class InstanceLock {
 public:
  // Takes the lock on `cache_file`, an open descriptor of the cache database,
  // without waiting. nullopt if an instance holds it: a running daemon,
  // fsck.dcfs, or a daemon that is shutting down or dying and has not let go
  // of it yet.
  static absl::StatusOr<std::optional<InstanceLock>> TryAcquire(
      FileDescriptor cache_file);

  InstanceLock(InstanceLock &&) = default;
  InstanceLock &operator=(InstanceLock &&) = default;
  InstanceLock(const InstanceLock &) = delete;
  InstanceLock &operator=(const InstanceLock &) = delete;
  ~InstanceLock() = default;

  // The cache database's descriptor the lock is on, for a read of its
  // filesystem's facts (cache_fs_regime.h): the very file that is locked.
  const FileDescriptor &file() const { return fd_; }

  // Lets go of the lock now, at the end of a clean shutdown. Destroyed, it
  // lets go too, in the code that destroys it (a failed start's return).
  absl::Status Release() &&;

 private:
  explicit InstanceLock(FileDescriptor fd) : fd_(std::move(fd)) {}

  FileDescriptor fd_;
};

}  // namespace dcfs

#endif  // DCFS_INSTANCE_LOCK_H_
