// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_UMOUNT_HELPER_H_
#define DCFS_UMOUNT_HELPER_H_

// umount.fuse.dcfs and umount.fuse (step 15.6b; docs/design.md, "Unmount"):
// the unmount of a dcfs mount, which runs `umount -i` and then, if that ended
// the mount's superblock, waits with no timeout until the daemon that served
// it has let go of its cache database's instance lock (dcfs/instance_lock.h),
// the lock the next daemon's start takes: "unmounted" means "the next start
// finds the cache free", also for a killed daemon. The daemon says which
// database, and which process it is, with two symbolic links named by the
// device number of its mount, made under a lock file of the same name; the
// helper waits only while that process holds the lock. Silent on success, as
// umount(8) is; -v says, at INFO, what it does and waits for.

#include <sys/types.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/fd.h"
#include "dcfs/mount_dcfs.h"

namespace dcfs {

// The daemon's lock file and its links: where they are, for RemoveDaemonFiles.
struct DaemonLock {
  std::string path;
  std::string owner_link;
  std::string cache_link;
};

// The daemon that made a mount's links: its pid and its start time
// (ProcessStartTime), which tell it from a later process with the pid. A pid
// and not a pidfd: the owner link is a symbolic link, which holds text.
struct DaemonOwner {
  pid_t pid = 0;
  uint64_t start_time = 0;
};

// The daemon's side. `mountpoint` as /proc/self/mountinfo will name it
// (symbolic links resolved), to be taken BEFORE the FUSE mount exists:
// afterwards the daemon, which is the one that would answer, cannot look at it.
absl::StatusOr<std::string> CanonicalMountpoint(std::string_view mountpoint);

// After the FUSE mount of `mountpoint` exists (and before the loop serves it),
// takes the lock for its device, named by mountinfo's line for it, in `dir`
// (created, one level, if it is not there), and makes the links there: the
// owner link, to "PID START" of this process, and the cache link, to
// `cache_db`, the database whose instance lock this daemon holds (absolute:
// the helper resolves it from its own working directory). One symlink(2)
// makes each; links a killed daemon of the device number left are replaced.
// If one cannot be made, the links and the lock file are removed and the lock
// released before the error returns. A held lock is an earlier daemon of the
// device number still shutting down: the daemon waits for it (a signal ends
// the wait: Cancelled); docs/design.md, "Which lock key", says why and how the
// file at the path is compared after. The descriptor is never closed.
absl::StatusOr<DaemonLock> HoldDaemonLock(
    std::string_view mountinfo, std::string_view mountpoint,
    std::string_view cache_db, std::string_view dir = kDaemonLockDir);

// What the daemon does when it has shut down, while it still holds both the
// lock file's lock and the instance lock (dcfs/main.cc lets go of that one
// last): removes the links and the lock file, so that nothing of it is left in
// `dir` when the helper's wait ends. A failure is logged at WARNING: the
// daemon goes on shutting down.
void RemoveDaemonFiles(const DaemonLock &lock);

// The helper's side: the daemon that made the links of the mount on `device`
// ("major:minor") in `dir`. ENOENT if there is none.
absl::StatusOr<DaemonOwner> ReadDaemonOwner(
    std::string_view device, std::string_view dir = kDaemonLockDir);

// The helper's side: the daemon that made the links of the mount on `device`
// in `dir`, for the helper to wait on. nullopt, not waited on: no owner link
// (INFO: the daemon has shut down or is still starting); a link that cannot be
// read, or that does not say "PID START", which the daemon did not make
// (WARNING).
std::optional<DaemonOwner> OwnerToWaitFor(
    std::string_view device, std::string_view dir = kDaemonLockDir);

// The database open at `cache_file`, as the operator is told it: its path, or
// "of its daemon" and why procfs could not give the path.
std::string CacheName(const FileDescriptor &cache_file);

// Whether `owner` holds the instance lock of `cache_file` now: /proc/locks
// names its pid as the holder, and the process with that pid started when the
// owner did. A killed daemon's links outlive it, and the database they lead to
// may be another daemon's by the time its mount is unmounted: the helper waits
// only while this is true.
absl::StatusOr<bool> OwnerHolds(const FileDescriptor &cache_file,
                                const DaemonOwner &owner);

// The helper's side, once the unmount of `target` has ended its superblock:
// waits, with no timeout, until `owner` has let go of the instance lock of
// `cache_file` (the database `cache_name`, as the operator is told it). Returns
// at once if the lock is free or another process holds it. Says at INFO which.
absl::Status WaitWhileOwnerHolds(std::string_view target,
                                 const FileDescriptor &cache_file,
                                 std::string_view cache_name,
                                 const DaemonOwner &owner);

// The helper's side: the cache database of the daemon of the mount on `device`
// ("major:minor"), opened read-only through its link in `dir`. nullopt, not
// waited on: no file through the link (INFO: the daemon has shut down or is
// still starting); a link that cannot be followed (WARNING); a database on
// `device` itself, under the mount being unmounted, which held open would keep
// the mount busy (WARNING).
std::optional<FileDescriptor> CacheToWaitFor(
    std::string_view device, std::string_view dir = kDaemonLockDir);

// Whether `path` names the file `fd` is open on now: false if there is no such
// name (ENOENT) or it names another file (a different device or inode number).
// Any other failure of a lookup (a path through a file, a denied search) is an
// error that names the path.
absl::StatusOr<bool> PathStillNames(const FileDescriptor &fd,
                                    std::string_view path);

// The helper: runs `umount -i` for `args.target` with the options given and,
// if the target is a dcfs mount, the unmount was not lazy or in another mount
// namespace, and it ended the superblock (fusectl says so), waits until the
// daemon that served it has let go of its instance lock. A lazy unmount
// detaches the mount at once, as umount -l promises; the daemon exits when
// the last user of the mount lets go, which the helper does not wait for.
//
// Returns umount(8)'s exit status in the status's payload when it failed
// (ExitStatusFor), with no message: umount printed it.
absl::Status UmountAndWait(const UmountArgs &args);

}  // namespace dcfs

#endif  // DCFS_UMOUNT_HELPER_H_
