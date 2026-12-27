// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_FUSECTL_H_
#define BEDROCK_FUSECTL_H_

// dcfs's own fusectl mount (row F1630). Whether a dead dcfs mount of an
// earlier run still has a FUSE connection is whether the connection's
// directory is in fusectl: it goes only when that mount's superblock is
// killed, so while the mount is attached anywhere, a file on it is open or
// a mapping of one is mapped. The daemon does not read the administrator's
// /sys/fs/fuse/connections: it mounts fusectl for itself, detached (no mount
// point, in no mount table), at its start, and holds the mount for its whole
// run; it refuses to start if it cannot (russ, 2026-12-19: "We should fail to
// start if fusectl is not mounted"; on such a private mount, "maybe it's not
// even worth unmounting it before process exit": the descriptor's close at exit
// drops it). There is one fusectl superblock
// (fs/fuse/control.c:fuse_control_sb), so this mount lists every connection, as
// /sys/fs/fuse/connections would.
// Pinned: FusectlFactsTest.ADetachedMountListsTheSameConnections
// Pinned: FusectlFactsTest.BindMountAfterATerm
// Pinned: FusectlFactsTest.OpenFileAfterUmountLAfterAKill
// Pinned: FusectlFactsTest.MappingAfterUmountLAfterAKill

#include <cstdint>
#include <optional>
#include <string_view>

#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace bedrock {

// fusectl's f_type: fs/fuse/control.c:FUSE_CTL_SUPER_MAGIC (Linux v6.12 and
// v7.3-rc7), which no uapi header carries.
// Pinned: FusectlFactsTest.ADetachedMountListsTheSameConnections
inline constexpr int64_t kFusectlSuperMagic = 0x65735543;

// A new mount of the filesystem type `fstype`, with no options and the
// MOUNT_ATTR_* `attributes`, at no mount point: its root's descriptor, whose
// close ends it. The error, if any, is the failed call's.
absl::StatusOr<FileDescriptor> MountDetached(std::string_view fstype,
                                             unsigned int attributes);

// A detached, read-only mount of fusectl: its root's descriptor. The
// error, if any, is the failed call's (fsopen, fsconfig or fsmount, with
// its errno). Needs CAP_SYS_ADMIN in the initial user namespace (fusectl
// is not FS_USERNS_MOUNT: fs/super.c:mount_capable) and a kernel with
// CONFIG_FUSE_FS, which registers fusectl (fs/fuse/inode.c:fuse_init calls
// fuse_ctl_init; Linux v6.12 and v7.3-rc7).
// Pinned: MountOptionsFactsTest.FusectlNeedsTheInitialUserNamespace
absl::StatusOr<FileDescriptor> MountFusectl();

// A FUSE connection of an earlier run of this cache that the start found
// alive (schema.sql's held_mounts records a run's connection by its number,
// its mount's device minor, which names its directory in fusectl:
// fs/fuse/control.c:fuse_ctl_add_conn), with the inode number of that
// directory as this run's fusectl mount showed it at the start (nullopt if
// the lookup failed otherwise than with ENOENT).
// Pinned: FusectlFactsTest.ADetachedMountListsTheSameConnections
struct DeadConnection {
  uint32_t number = 0;
  std::optional<uint64_t> directory;
  bool operator==(const DeadConnection &) const = default;
};

// The start's look at the connection numbered `number`, through `fusectl`,
// dcfs's own fusectl mount (MountFusectl; a directory of the same shape, the
// unit tests' stand-in, reads the same): nullopt if it is gone, else the
// connection, alive (ConnectionLives says when).
std::optional<DeadConnection> LookAtConnection(const FileDescriptor &fusectl,
                                               uint32_t number);

// Whether `connection` still lives, looked at again through `fusectl` by the
// run that has held that mount since the start read
// DeadConnection::directory, whose own connection's number is `own`
// (nullopt before its mount). A connection is named by its number, and
// lives while its directory is there; it is gone if the directory is not
// (ENOENT; another error is no evidence), if the number is `own`, or if the
// directory's inode number changed (the number was reused). Why each, and
// why no run records an inode number for the next one: the definition. A
// number reused while no dcfs run was up keeps the files distrusted until
// that unrelated connection goes: safe, a cost in efficiency only.
bool ConnectionLives(const FileDescriptor &fusectl,
                     const DeadConnection &connection,
                     std::optional<uint32_t> own);

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_FUSECTL_H_
