// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/remount.h"

#include <fcntl.h>
#include <linux/mount.h>
#include <sys/mount.h>  // IWYU pragma: keep (fspick, fsconfig)

#include <cerrno>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/escape.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/dcfs_ioctl_request.h"  // IWYU pragma: keep
#include "dcfs/mount_dcfs.h"

namespace dcfs {
namespace {

// Makes the superblock of the mount `root` is the root of read-write and
// leaves every mount's own flags as they are (vfs_cmd_reconfigure runs
// reconfigure_super alone, fs/fsopen.c, Linux v7.3-rc7).
// Pinned: RemountFactsTest.AReconfigureLeavesTheMountsFlagAndSetattrClearsIt
absl::Status SuperblockReadWrite(const FileDescriptor &root) {
  ASSIGN_OR_RETURN(FileDescriptor context,
                   syscalls::fspick(root, "", FSPICK_EMPTY_PATH));
  RETURN_IF_ERROR(syscalls::fsconfig(context, FSCONFIG_SET_FLAG, "rw"));
  return syscalls::fsconfig(context, FSCONFIG_CMD_RECONFIGURE);
}

}  // namespace

absl::Status RemountDcfs(std::string_view mountpoint, bool read_only) {
  ASSIGN_OR_RETURN(std::string canonical, syscalls::realpath(mountpoint));
  ASSIGN_OR_RETURN(std::string contents, ReadMountinfo());
  std::optional<unsigned long> flags =
      RemountFlags(contents, canonical, read_only);
  // Whether the mount was read-only by its own flag: a read-only remount
  // whose sync failed leaves that flag so.
  bool was_read_only = MountReadOnly(contents, canonical);
  if (!flags.has_value()) {
    return FailedPreconditionErrorBuilder()
           << "Cannot remount " << EscapeBytes(canonical)
           << ": it is not a dcfs mount";
  }
  // Only a read-write superblock made read-only has anything to make
  // durable (the kernel's reconfigure_super syncs only then too:
  // remount_ro); a remount back to read-write, or of other flags, makes
  // none.
  if (!read_only || SuperblockReadOnly(contents, canonical)) {
    return BackingMount(nullptr, canonical, nullptr, *flags, nullptr);
  }
  // Row F1643: the kernel's remount asks nothing below dcfs to sync
  // (fuse_reconfigure's sync ends at fuse_sync_fs, which sends nothing to a
  // /dev/fuse server: fs/fuse/inode.c, Linux v7.3-rc7), so the daemon is
  // asked for a sync point by DCFS_IOC_SYNC on the root. The root is opened
  // first: a dead mount fails here, changed in nothing (a success would
  // promise a durability no daemon is there to give).
  // Pinned: FuseReplyFactsTest.AReadOnlyRemountIsRefusedToAWriterAndSendsNoSync
  ASSIGN_OR_RETURN(
      FileDescriptor root,
      BackingOpenat(DirFd::kCwd, canonical, O_RDONLY | O_DIRECTORY),
      _ << "Cannot remount " << EscapeBytes(canonical)
        << " read-only: cannot open its root");
  // The flip first, as natively (formal/app_sync.tla, RemountFlip then
  // RemountSync): it refuses a file of the mount open for writing (EBUSY),
  // or mapped so after its close, by passthrough too (file_get_write_access,
  // fs/open.c), and blocks new writers (sb_prepare_remount_readonly,
  // fs/namespace.c), so the sync covers everything written but what Linux
  // before 6.16 may still have queued without passthrough (README.md).
  // Pinned: FuseReplyFactsTest.AReadOnlyRemountIsRefusedToAWriterAndSendsNoSync
  // Pinned: FusePassthroughFactsTest.AMappingRefusesAReadOnlyRemount
  RETURN_IF_ERROR(BackingMount(nullptr, canonical, nullptr, *flags, nullptr));
  absl::Status synced = BackingIoctl<kDcfsIocSync>(root).status();
  if (synced.ok()) return absl::OkStatus();
  // A read-only backing (EROFS: SyncfsMadeDurable) can be made durable by
  // no remount: the mount stays read-only, the safe state (russ,
  // 2026-12-20). Any other failure puts the mount back as it was, the
  // superblock first, alone (fspick and FSCONFIG_CMD_RECONFIGURE change no
  // mount's flag), then the mount's own read-only flag if it was clear: no
  // moment is more writable than before, and a failure of the second step
  // leaves the mount read-only indeed.
  if (StatusToErrno(synced) == EROFS) {
    return RemountSyncFailed(canonical, synced, std::nullopt);
  }
  // By the root's descriptor, not the path: the mount the flip changed.
  RemountRevert revert;
  revert.superblock = SuperblockReadWrite(root);
  if (revert.superblock.ok() && !was_read_only) {
    revert.mount_flag = syscalls::mount_setattr(root, "", AT_EMPTY_PATH,
                                                {.attr_set = 0,
                                                 .attr_clr = MOUNT_ATTR_RDONLY,
                                                 .propagation = 0,
                                                 .userns_fd = 0});
  }
  // A failed durable point of the cache ends the daemon's run, which then
  // reads no other request (main.cc's end check): one that always reaches
  // it (FUSE_STATFS) is never served, and fails when its connection ends.
  // Then the helper says the daemon ended.
  revert.root = BackingFstatvfs(root).status();
  return RemountSyncFailed(canonical, synced, revert);
}

absl::Status RemountSyncFailed(std::string_view mountpoint,
                               const absl::Status &synced,
                               std::optional<RemountRevert> revert) {
  absl::StatusBuilder failed(synced);
  failed << "Cannot remount " << EscapeBytes(mountpoint)
         << " read-only and durable: ";
  if (!revert.has_value()) {
    return failed << "its backing filesystem is read-only, so nothing could "
                     "be made durable; the mount was left read-only";
  }
  failed << "its backing filesystems could not be made durable; ";
  if (!revert->superblock.ok()) {
    return failed << "making its superblock read-write again failed too ("
                  << revert->superblock << "), so it stays read-only";
  }
  if (!revert->mount_flag.ok()) {
    return failed << "its superblock is read-write again, but clearing the "
                     "mount's own read-only flag failed ("
                  << revert->mount_flag << "), so the mount stays read-only";
  }
  // ENOTCONN once the connection is gone; ECONNABORTED for a request the
  // daemon's end aborted while it waited (end_requests, fs/fuse/dev.c, Linux
  // v7.3-rc7).
  // Pinned: FusectlFactsTest.AnAbortedConnectionTakesNoReplyAndReadsEnodev
  if (int err = StatusToErrno(revert->root);
      err == ENOTCONN || err == ECONNABORTED) {
    return failed << "it is as it was before, but its daemon has ended ("
                  << revert->root << "): unmount it";
  }
  return failed << "it is as it was before";
}

}  // namespace dcfs
