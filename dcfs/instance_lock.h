// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_INSTANCE_LOCK_H_
#define DCFS_INSTANCE_LOCK_H_

// What a new instance of dcfs on a cache database needs from the one before
// it: the instance lock, an exclusive flock(2) on the database file, gone. A
// daemon holds it from startup until it has shut down (the kernel lets go of
// it if the process dies first), so that two daemons never share a cache
// database (audit-crash F7); fsck.dcfs holds it while it checks or rebuilds.
// The one definition of that lock, for each side: an instance takes it
// (TryAcquire), and the umount helper waits until no instance holds it (Probe,
// Await), so that "the helper returned" and "the next start finds the
// database free" are the same event (docs/design.md, "Unmount").
// //tools:flock_users_test keeps every other flock(2) in production code to
// the umount helper's lock files.

#include <sys/types.h>

#include <optional>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/fd.h"

namespace dcfs {

class InstanceLock {
 public:
  // Whether an instance holds the lock of a cache database, seen from outside.
  enum class State { kFree, kHeld };

  // Takes the lock on `cache_file`, an open descriptor of the cache database,
  // without waiting. nullopt if an instance holds it: a running daemon,
  // fsck.dcfs, or a daemon that is shutting down or dying and has not let go
  // of it yet.
  static absl::StatusOr<std::optional<InstanceLock>> TryAcquire(
      FileDescriptor cache_file);

  // Whether an instance holds the lock on `cache_file` now, without waiting.
  // kFree leaves a shared lock on `cache_file` until it is closed, and an
  // instance cannot take the lock while it is held: close `cache_file` before
  // anything starts one.
  static absl::StatusOr<State> Probe(const FileDescriptor &cache_file);

  // Waits, with no timer, until no instance holds the lock on `cache_file`:
  // a blocking shared flock(2), held until `cache_file` is closed (close it
  // before anything starts an instance). For a caller that installs no
  // signal handler only a fatal signal ends the wait: the kernel restarts the
  // call after any other (in Linux v7.3-rc7, flock_lock_inode_wait returns
  // -ERESTARTSYS, fs/locks.c:2224-2238, and arch/x86/kernel/signal.c:344-351
  // restarts it when no handler ran).
  static absl::Status Await(const FileDescriptor &cache_file);

  // The pid of the process that took the lock on `cache_file`, from
  // /proc/locks; nullopt if none holds it. The process that took it, not
  // necessarily one that is alive: a copy of its descriptor (a forked child,
  // pidfd_getfd) keeps the lock after it has exited.
  static absl::StatusOr<std::optional<pid_t>> Holder(
      const FileDescriptor &cache_file);

  InstanceLock(InstanceLock &&) = default;
  InstanceLock &operator=(InstanceLock &&) = default;
  InstanceLock(const InstanceLock &) = delete;
  InstanceLock &operator=(const InstanceLock &) = delete;
  ~InstanceLock() = default;

  // Lets go of the lock now, at the end of a clean shutdown.
  absl::Status Release() &&;

 private:
  explicit InstanceLock(FileDescriptor fd) : fd_(std::move(fd)) {}

  FileDescriptor fd_;
};

// The device /proc/locks names for the file open at `fd`: its superblock's
// (inode->i_sb->s_dev, Linux v7.3-rc7 fs/locks.c:2981-2983), which is the
// device of its mount in /proc/self/mountinfo (fs/proc_namespace.c:144),
// found by the descriptor's mnt_id (fs/proc/fd.c:57-59). Not stat(2)'s
// st_dev, which btrfs makes its subvolume's (fs/btrfs/inode.c:8277).
absl::StatusOr<dev_t> LockDevice(const FileDescriptor &fd);

// The process that holds an exclusive flock(2) on the file `dev`:`ino`, read
// from the text of /proc/locks (Linux v7.3-rc7, fs/locks.c:2921-2985,
// lock_get_status: "N: FLOCK  ADVISORY  WRITE pid major:minor:inode start
// end", major and minor in hex; a waiter's line has "->" after the number).
// nullopt if it names none.
std::optional<pid_t> FlockHolder(std::string_view proc_locks, dev_t dev,
                                 ino_t ino);

}  // namespace dcfs

#endif  // DCFS_INSTANCE_LOCK_H_
