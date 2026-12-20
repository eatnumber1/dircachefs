// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_FUSECTL_H_
#define DCFS_FUSECTL_H_

// dcfs's own fusectl mount (row F1630). Whether a dead dcfs mount of an
// earlier run still has a FUSE connection is whether the connection's
// directory is in fusectl: it goes only when that mount's superblock is
// killed, so while the mount is attached anywhere, a file on it is open or
// a mapping of one is mapped (kernel_facts_fusectl_test). The daemon does
// not read the administrator's /sys/fs/fuse/connections: it mounts fusectl
// for itself, detached (no mount point, in no mount table), at its start,
// and holds the mount for its whole run; it refuses to start if it cannot
// (russ, 2026-12-19: "We should fail to start if fusectl is not mounted";
// on such a private mount, "maybe it's not even worth unmounting it before
// process exit": the descriptor's close at exit drops it). There is one
// fusectl superblock (fs/fuse/control.c:fuse_control_sb), so this mount
// lists every connection, as /sys/fs/fuse/connections would.

#include <cstdint>

#include "absl/status/statusor.h"
#include "dcfs/fd.h"

namespace dcfs {

// fusectl's f_type: fs/fuse/control.c:FUSE_CTL_SUPER_MAGIC (Linux v6.12 and
// v7.3-rc7), which no uapi header carries.
inline constexpr int64_t kFusectlSuperMagic = 0x65735543;

// A detached, read-only mount of fusectl: its root's descriptor. The
// error, if any, is the failed call's (fsopen, fsconfig or fsmount, with
// its errno). Needs CAP_SYS_ADMIN in the initial user namespace (fusectl
// is not FS_USERNS_MOUNT: fs/super.c:mount_capable) and a kernel with
// CONFIG_FUSE_FS, which registers fusectl (fs/fuse/inode.c:fuse_init calls
// fuse_ctl_init; Linux v6.12 and v7.3-rc7).
absl::StatusOr<FileDescriptor> MountFusectl();

// Whether the FUSE connection numbered `connection` (its mount's device
// minor: fs/fuse/control.c:fuse_ctl_add_conn) has its directory in
// `fusectl`. Only ENOENT says it is gone; another error answers true. A
// number is reused (fs/super.c:get_anon_bdev hands out the lowest free
// minor), so a later unrelated mount can keep this true: safe, but the
// distrust need not end. Slice 3 of row F1630 also compares the
// directory's inode number (get_next_ino), recorded at the dead mount's
// start (kernel_facts_fusectl_test, AReusedNumberIsANewDirectory).
bool ConnectionLives(const FileDescriptor &fusectl, uint32_t connection);

}  // namespace dcfs

#endif  // DCFS_FUSECTL_H_
