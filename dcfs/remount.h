// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_REMOUNT_H_
#define DCFS_REMOUNT_H_

// `mount -o remount` of a dcfs mount (decision 10): changes only the dcfs
// mount's read-only flag; the underlying mount is not reachable from here,
// but a read-only remount makes it durable through the daemon.

#include <optional>
#include <string_view>

#include "absl/status/status.h"

namespace dcfs {

// Remounts the dcfs mount at `mountpoint` read-only or read-write, keeping
// the per-mount flags it has. NotFound (with the errno) if the mount point
// does not resolve, FailedPrecondition if what is mounted there is not a
// fuse.dcfs mount (a remount would change another filesystem's flags).
//
// A remount that makes a read-write mount read-only also makes everything
// written through it durable on the backing filesystems (row F1643), by
// DCFS_IOC_SYNC after the kernel's remount. If that sync fails, its error
// is returned (RemountSyncFailed) and the mount is left read-only over a
// read-only backing (EROFS), or put back as it was otherwise.
absl::Status RemountDcfs(std::string_view mountpoint, bool read_only);

// What putting a mount back after its read-only remount's sync failed did:
// the superblock made read-write again; then, if the mount was read-write
// before, its own read-only flag cleared (OK when not needed or not tried);
// then a statfs through its root (ENOTCONN or ECONNABORTED: the daemon
// has ended).
struct RemountRevert {
  absl::Status superblock = absl::OkStatus();
  absl::Status mount_flag = absl::OkStatus();
  absl::Status root = absl::OkStatus();
};

// The error of a read-only remount of `mountpoint` whose sync failed with
// `synced`: the mount left read-only over a read-only backing (`revert`
// nullopt), or put back as `revert` says, naming the step that failed.
absl::Status RemountSyncFailed(std::string_view mountpoint,
                               const absl::Status &synced,
                               std::optional<RemountRevert> revert);

}  // namespace dcfs

#endif  // DCFS_REMOUNT_H_
