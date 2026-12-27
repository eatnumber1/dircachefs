// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The ioctl(2) requests dcfs makes with a request known when it is built: one
// IoctlRequest specialization each, naming the type of its argument.
// syscalls::ioctl<kRequest> (syscalls.h) takes exactly that type, as
// syscalls::prctl<kOption> takes the arguments of its option. Only a request
// known when the program runs (dcfs/backing.cc's forwarded FUSE_IOCTL) goes
// through the one untyped syscalls::ioctl.
#ifndef BEDROCK_IOCTL_REQUESTS_H_
#define BEDROCK_IOCTL_REQUESTS_H_

#include <linux/btrfs.h>
#include <linux/dm-ioctl.h>
#include <linux/ext4.h>
#include <linux/fs.h>
#include <linux/loop.h>
#include <linux/nsfs.h>
#include <sys/ioctl.h>
#include <termios.h>

#include <cstdint>
#include <string_view>

#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"

namespace bedrock {

// Flags, versions and labels of a file (linux/fs.h).
template <>
struct IoctlRequest<FS_IOC_GETFLAGS> {
  static constexpr std::string_view kName = "FS_IOC_GETFLAGS";
  using Argument = int *;
};
template <>
struct IoctlRequest<FS_IOC_SETFLAGS> {
  static constexpr std::string_view kName = "FS_IOC_SETFLAGS";
  using Argument = const int *;
};
template <>
struct IoctlRequest<FS_IOC_GETVERSION> {
  static constexpr std::string_view kName = "FS_IOC_GETVERSION";
  using Argument = uint32_t *;
};
template <>
struct IoctlRequest<FS_IOC_FSGETXATTR> {
  static constexpr std::string_view kName = "FS_IOC_FSGETXATTR";
  using Argument = struct fsxattr *;
};
template <>
struct IoctlRequest<FS_IOC_FSSETXATTR> {
  static constexpr std::string_view kName = "FS_IOC_FSSETXATTR";
  using Argument = const struct fsxattr *;
};
// The buffers hold FSLABEL_MAX bytes.
template <>
struct IoctlRequest<FS_IOC_GETFSLABEL> {
  static constexpr std::string_view kName = "FS_IOC_GETFSLABEL";
  using Argument = char *;
};
template <>
struct IoctlRequest<FS_IOC_SETFSLABEL> {
  static constexpr std::string_view kName = "FS_IOC_SETFSLABEL";
  using Argument = const char *;
};
// FS_IOC_GETFSUUID: the filesystem's uuid.
template <>
struct IoctlRequest<FS_IOC_GETFSUUID> {
  static constexpr std::string_view kName = "FS_IOC_GETFSUUID";
  using Argument = struct fsuuid2 *;
};
template <>
struct IoctlRequest<FITRIM> {
  static constexpr std::string_view kName = "FITRIM";
  using Argument = struct fstrim_range *;
};
// FIBMAP: in, a block of the file; out, the filesystem's (0: a hole).
template <>
struct IoctlRequest<FIBMAP> {
  static constexpr std::string_view kName = "FIBMAP";
  using Argument = int *;
};
// Freezing and thawing a filesystem take an argument they ignore.
template <>
struct IoctlRequest<FIFREEZE> {
  static constexpr std::string_view kName = "FIFREEZE";
  using Argument = int;
};
template <>
struct IoctlRequest<FITHAW> {
  static constexpr std::string_view kName = "FITHAW";
  using Argument = int;
};
// Flushing a block device's buffers takes an argument it ignores.
template <>
struct IoctlRequest<BLKFLSBUF> {
  static constexpr std::string_view kName = "BLKFLSBUF";
  using Argument = int;
};

// FS_IOC_SHUTDOWN, xfstests' "godown": stops the whole filesystem as if it
// crashed. One number under every name (include/uapi/linux/fs.h from Linux
// v7.1, which the build's headers predate; ext4's EXT4_IOC_SHUTDOWN, xfs's
// XFS_IOC_GOINGDOWN, btrfs's BTRFS_IOC_SHUTDOWN). The number says _IOR, but
// its argument is the flag, which the filesystem reads (get_user in
// fs/ext4/ioctl.c:ext4_ioctl_shutdown, fs/xfs/xfs_ioctl.c:xfs_file_ioctl,
// fs/btrfs/ioctl.c:btrfs_ioctl_shutdown, Linux v7.3-rc7).
// Pinned: StoppedFilesystemFactsTest.TheCapabilityIsCheckedBeforeTheFlagIsRead
inline constexpr uint64_t kFsIocShutdown = _IOR('X', 125, uint32_t);
// Its flags (include/uapi/linux/fs.h, FS_SHUTDOWN_FLAGS_*, Linux v7.3-rc7):
// freeze and sync first, commit the log first (btrfs: as the first), or
// neither.
// Pinned: StoppedFilesystemFactsTest.AFlagAboveNologflushIsEinvalAndStopsNothing
// Pinned: StoppedFilesystemFactsTest.TheFlagSaysWhatIsWrittenBeforeTheStop
inline constexpr uint32_t kShutdownDefault = 0;
inline constexpr uint32_t kShutdownLogflush = 1;
inline constexpr uint32_t kShutdownNologflush = 2;
template <>
struct IoctlRequest<kFsIocShutdown> {
  static constexpr std::string_view kName = "FS_IOC_SHUTDOWN";
  using Argument = const uint32_t *;
};

// Block devices.
template <>
struct IoctlRequest<BLKGETSIZE64> {
  static constexpr std::string_view kName = "BLKGETSIZE64";
  using Argument = uint64_t *;
};
template <>
struct IoctlRequest<BLKSSZGET> {
  static constexpr std::string_view kName = "BLKSSZGET";
  using Argument = int *;
};

// btrfs (linux/btrfs.h).
template <>
struct IoctlRequest<BTRFS_IOC_SYNC> {
  static constexpr std::string_view kName = "BTRFS_IOC_SYNC";
  using Argument = void;
};
template <>
struct IoctlRequest<EXT4_IOC_CHECKPOINT> {
  static constexpr std::string_view kName = "EXT4_IOC_CHECKPOINT";
  using Argument = const uint32_t *;
};
template <>
struct IoctlRequest<BTRFS_IOC_START_SYNC> {
  static constexpr std::string_view kName = "BTRFS_IOC_START_SYNC";
  using Argument = uint64_t *;
};
template <>
struct IoctlRequest<BTRFS_IOC_WAIT_SYNC> {
  static constexpr std::string_view kName = "BTRFS_IOC_WAIT_SYNC";
  using Argument = const uint64_t *;
};
template <>
struct IoctlRequest<BTRFS_IOC_FS_INFO> {
  static constexpr std::string_view kName = "BTRFS_IOC_FS_INFO";
  using Argument = struct btrfs_ioctl_fs_info_args *;
};
template <>
struct IoctlRequest<BTRFS_IOC_GET_SUBVOL_INFO> {
  static constexpr std::string_view kName = "BTRFS_IOC_GET_SUBVOL_INFO";
  using Argument = struct btrfs_ioctl_get_subvol_info_args *;
};
template <>
struct IoctlRequest<BTRFS_IOC_SUBVOL_CREATE> {
  static constexpr std::string_view kName = "BTRFS_IOC_SUBVOL_CREATE";
  using Argument = const struct btrfs_ioctl_vol_args *;
};
template <>
struct IoctlRequest<BTRFS_IOC_SUBVOL_SETFLAGS> {
  static constexpr std::string_view kName = "BTRFS_IOC_SUBVOL_SETFLAGS";
  using Argument = const __u64 *;
};
template <>
struct IoctlRequest<BTRFS_IOC_SNAP_DESTROY> {
  static constexpr std::string_view kName = "BTRFS_IOC_SNAP_DESTROY";
  using Argument = const struct btrfs_ioctl_vol_args *;
};
template <>
struct IoctlRequest<BTRFS_IOC_TREE_SEARCH> {
  static constexpr std::string_view kName = "BTRFS_IOC_TREE_SEARCH";
  using Argument = struct btrfs_ioctl_search_args *;
};

// The device mapper (linux/dm-ioctl.h): the header of a larger buffer.
template <>
struct IoctlRequest<DM_DEV_CREATE> {
  static constexpr std::string_view kName = "DM_DEV_CREATE";
  using Argument = struct dm_ioctl *;
};
template <>
struct IoctlRequest<DM_DEV_SUSPEND> {
  static constexpr std::string_view kName = "DM_DEV_SUSPEND";
  using Argument = struct dm_ioctl *;
};
template <>
struct IoctlRequest<DM_DEV_REMOVE> {
  static constexpr std::string_view kName = "DM_DEV_REMOVE";
  using Argument = struct dm_ioctl *;
};
template <>
struct IoctlRequest<DM_TABLE_LOAD> {
  static constexpr std::string_view kName = "DM_TABLE_LOAD";
  using Argument = struct dm_ioctl *;
};
template <>
struct IoctlRequest<DM_LIST_VERSIONS> {
  static constexpr std::string_view kName = "DM_LIST_VERSIONS";
  using Argument = struct dm_ioctl *;
};

// The loop driver, and a namespace's parent (the descriptor it returns).
template <>
struct IoctlRequest<LOOP_CTL_GET_FREE> {
  static constexpr std::string_view kName = "LOOP_CTL_GET_FREE";
  using Argument = void;
};
template <>
struct IoctlRequest<LOOP_CLR_FD> {
  static constexpr std::string_view kName = "LOOP_CLR_FD";
  using Argument = int;
};
template <>
struct IoctlRequest<NS_GET_PARENT> {
  static constexpr std::string_view kName = "NS_GET_PARENT";
  using Argument = void;
  using Result = FileDescriptor;
};

// A terminal (termios.h): the attributes, and TCSBRK, which takes 0 for a
// break and another value to wait until the output has drained (tcdrain(3)
// asks with 1).
template <>
struct IoctlRequest<TCGETS> {
  static constexpr std::string_view kName = "TCGETS";
  using Argument = struct termios *;
};
template <>
struct IoctlRequest<TCSETS> {
  static constexpr std::string_view kName = "TCSETS";
  using Argument = const struct termios *;
};
template <>
struct IoctlRequest<TCSBRK> {
  static constexpr std::string_view kName = "TCSBRK";
  using Argument = int;
};

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_IOCTL_REQUESTS_H_
