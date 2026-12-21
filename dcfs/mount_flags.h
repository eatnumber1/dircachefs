// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_MOUNT_FLAGS_H_
#define DCFS_MOUNT_FLAGS_H_

#include <sys/statvfs.h>

#include <string>
#include <vector>

namespace dcfs {

// The per-mount flags the dcfs mount takes from the backing mount (russ,
// 2026-12-21: "yes we should mirror the backing's no-suid no-dev and
// no-exec"): present on the dcfs mount when the backing mount has them,
// absent when it has not. Behave like the backing: before, libfuse's forced
// nosuid,nodev made the dcfs mount stricter than a backing that allows both.
struct MountFlags {
  bool nosuid = false;
  bool nodev = false;
  bool noexec = false;
};

// The flags of a mount from its statvfs(3) f_flag (ST_NOSUID, ST_NODEV,
// ST_NOEXEC).
MountFlags MountFlagsOf(const struct statvfs &vfs);

// The arguments that give libfuse's mount exactly `flags`: for each of the
// three, the no- spelling when set and the plain one (suid, dev, exec) when
// not. libfuse starts from nosuid,nodev and its keys clear or set the flag
// (lib/mount.c, parse_mount_opts), so every one is named, in the order
// suid, dev, exec.
std::vector<std::string> LibfuseMountFlags(const MountFlags &flags);

}  // namespace dcfs

#endif  // DCFS_MOUNT_FLAGS_H_
