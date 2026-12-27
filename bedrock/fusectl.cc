// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/fusectl.h"

#include <linux/mount.h>
#include <sys/mount.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstdint>
#include <optional>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"

namespace bedrock {

namespace {

// What the daemon says when its fusectl mount fails, ahead of the call's
// own error.
constexpr std::string_view kWhy =
    "dcfs mounts fusectl for itself to tell whether a dead dcfs mount of an "
    "earlier run is still there, and cannot start without it";

}  // namespace

absl::StatusOr<FileDescriptor> MountDetached(std::string_view fstype,
                                             unsigned int attributes) {
  ASSIGN_OR_RETURN(FileDescriptor context, syscalls::fsopen(fstype, 0));
  RETURN_IF_ERROR(syscalls::fsconfig(context, FSCONFIG_CMD_CREATE));
  return syscalls::fsmount(context, 0, attributes);
}

absl::StatusOr<FileDescriptor> MountFusectl() {
  // Read-only: dcfs only lists it and looks names up; a write to a
  // connection's `abort` or `max_background` through it is never meant.
  ASSIGN_OR_RETURN(
      FileDescriptor mount,
      MountDetached("fusectl", MOUNT_ATTR_RDONLY | MOUNT_ATTR_NOSUID |
                                   MOUNT_ATTR_NODEV | MOUNT_ATTR_NOEXEC),
      _ << kWhy);
  return mount;
}

std::optional<DeadConnection> LookAtConnection(const FileDescriptor &fusectl,
                                               uint32_t number) {
  absl::StatusOr<struct stat> dir =
      BackingFstatat(fusectl, absl::StrCat(number));
  if (dir.ok()) {
    return DeadConnection{.number = number, .directory = dir->st_ino};
  }
  if (StatusToErrno(dir.status()) == ENOENT) return std::nullopt;
  return DeadConnection{.number = number, .directory = std::nullopt};
}

// An inode number names a connection within one run only: the last fusectl
// mount's going drops every directory, and the next mount's
// fuse_ctl_fill_super makes them again with new numbers (kernel_facts_
// fusectl_test, ARemountedFusectlRenumbersALiveConnection), so held_mounts
// records the connection's number alone.
bool ConnectionLives(const FileDescriptor &fusectl,
                     const DeadConnection &connection,
                     std::optional<uint32_t> own) {
  // This run's mount got the number, which a live superblock never shares
  // (fs/super.c:get_anon_bdev hands out free minors only): the connection
  // had died.
  // Pinned: FindTheWriterTest.AfterAKill
  if (own == connection.number) return false;
  absl::StatusOr<struct stat> dir =
      BackingFstatat(fusectl, absl::StrCat(connection.number));
  if (!dir.ok()) return StatusToErrno(dir.status()) != ENOENT;
  // fusectl has one superblock (fs/fuse/control.c:fuse_control_sb), shared
  // by its mounts (fuse_ctl_get_tree: get_tree_single) and killed with the
  // last (fuse_ctl_kill_sb); a directory gets a new inode number when made
  // (fuse_ctl_add_dentry: new_inode, get_next_ino; Linux v6.12, v7.3-rc7).
  // This run's mount has pinned the superblock since the start read the
  // number, so another number means a new directory: a new connection got
  // the number.
  // Pinned: FusectlFactsTest.ARemountedFusectlRenumbersALiveConnection
  // Pinned: FusectlFactsTest.AReusedNumberIsANewDirectory
  return !connection.directory.has_value() ||
         dir->st_ino == *connection.directory;
}

}  // namespace bedrock
