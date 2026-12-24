// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs does differently for one backing file system, in one place
// (docs/rules/design/filesystem-choices-in-one-place.md, row F3062). A
// BackingFilesystem is made once, at the start, from the f_type of statfs(2).
// Its default answers are the generic ones, which work on any file system that
// meets the contract (docs/plan/notes/backing-contract-2026-12-23.md): a file
// system dcfs has never heard of gets them, with no code. A named file system
// replaces single answers.
#ifndef DCFS_BACKING_FILESYSTEM_H_
#define DCFS_BACKING_FILESYSTEM_H_

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "dcfs/fd.h"
#include "dcfs/subvolume.h"  // IWYU pragma: export

namespace dcfs {

// How the file system says which one it is.
enum class DeviceIdentity {
  // FS_IOC_GETFSUUID, the generic way (Linux 6.9 on).
  kFsUuid,
  // BTRFS_IOC_FS_INFO's fsid and BTRFS_IOC_GET_SUBVOL_INFO's tree id.
  kBtrfsFsInfo,
};

struct BackingFilesystem {
  DeviceIdentity identity = DeviceIdentity::kFsUuid;

  // Whether syncfs(2) of the source fails once the file system is stopped
  // (FS_IOC_SHUTDOWN, or an error under errors=remount-ro), on the running
  // kernel. Generically not known to, on any release, so a sync point keeps
  // its fsync of the source's root (a stopped f2fs answers syncfs with 0:
  // f2fs_sync_fs, fs/f2fs/super.c, Linux v7.3-rc7).
  bool syncfs_fails_when_stopped = false;
};

// How the file system whose statfs(2) f_type is `f_type` identifies itself:
// the one choice that needs no kernel release (BackingFilesystemFor's
// `identity`).
DeviceIdentity DeviceIdentityFor(int64_t f_type);

// The choices for the file system whose statfs(2) f_type is `f_type`, on the
// kernel whose uname(2) release is `kernel_release` (as "6.12.114-0-virt";
// what does not start with a major and a minor number is not known to have
// any change).
BackingFilesystem BackingFilesystemFor(int64_t f_type,
                                       std::string_view kernel_release);

// The choices for the file system of `source`, made once at the start. A
// choice that only the mount can tell (not the f_type) is made here.
absl::StatusOr<BackingFilesystem> ProbeBackingFilesystem(
    const FileDescriptor &source, std::string_view kernel_release);

// A name for statfs(2)'s f_type, e.g. "ext2/3/4", and "fstype 0x<hex>" for
// one not in the table. For log and error messages only: no answer depends on
// it.
std::string FstypeName(int64_t f_type);

// What DeviceIdentity::kBtrfsFsInfo reads: the file system's uuid and the tree
// id of the subvolume `fd` (which may be O_PATH) is in.
struct BtrfsIdentity {
  std::array<uint8_t, kUuidBytes> fsid{};
  uint64_t tree_id = 0;
};
absl::StatusOr<BtrfsIdentity> GetBtrfsIdentity(const FileDescriptor &fd);

// The tree id and uuid of the btrfs subvolume `fd` (which may be O_PATH) is
// in, from BTRFS_IOC_GET_SUBVOL_INFO (fs/btrfs/ioctl.c:
// btrfs_ioctl_get_subvol_info, Linux v6.18). ENOTTY for an inode on another
// filesystem, and for a snapshot's placeholder of a nested subvolume
// (kernel_facts_btrfs_subvol_test's
// ASnapshotShowsAnEmptyPlaceholderForANestedSubvolume).
absl::StatusOr<SubvolumeInfo> GetSubvolumeInfo(const FileDescriptor &fd);

}  // namespace dcfs

#endif  // DCFS_BACKING_FILESYSTEM_H_
