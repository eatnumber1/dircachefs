// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/device_id.h"

#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/fs.h>
#include <linux/magic.h>
#include <sys/statfs.h>
#include <sys/vfs.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <tuple>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/ioctl_requests.h"  // IWYU pragma: keep
#include "dcfs/status.h"
#include "dcfs/subvolume.h"
#include "dcfs/syscalls.h"

namespace dcfs {

std::string DeviceId::Serialize() const {
  std::string out;
  out.reserve(24);
  out.append(reinterpret_cast<const char *>(uuid.data()), uuid.size());
  for (int i = 0; i < 8; ++i) {
    out.push_back(static_cast<char>((subvol_id >> (8 * i)) & 0xFF));
  }
  return out;
}

absl::StatusOr<DeviceId> DeviceId::Parse(std::string_view data) {
  if (data.size() != 24) {
    return InvalidArgumentErrorBuilder()
           << "DeviceId::Parse: expected a 24-byte value, got " << data.size()
           << " bytes";
  }

  DeviceId id;
  absl::c_copy(std::span(data).first(16), id.uuid.begin());

  uint64_t subvol_id = 0;
  for (size_t i = 0; i < 8; ++i) {
    subvol_id |= static_cast<uint64_t>(static_cast<uint8_t>(data[16 + i]))
                 << (8 * i);
  }
  id.subvol_id = subvol_id;
  return id;
}

std::string DeviceId::ToString() const {
  std::string s = absl::StrFormat(
      "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
      uuid[0], uuid[1], uuid[2], uuid[3], uuid[4], uuid[5], uuid[6], uuid[7],
      uuid[8], uuid[9], uuid[10], uuid[11], uuid[12], uuid[13], uuid[14],
      uuid[15]);
  if (subvol_id != 0) {
    absl::StrAppend(&s, "/subvol=", subvol_id);
  }
  return s;
}

std::string FstypeName(int64_t f_type) {
  switch (f_type) {
    case 0xEF53:
      return "ext2/3/4";
    case 0x58465342:
      return "xfs";
    case 0x9123683E:
      return "btrfs";
    case 0x01021994:
      return "tmpfs";
    case 0x2FC12FC1:
      return "zfs";
    case 0x6969:
      return "nfs";
    case 0x65735546:
      return "fuse";
    case 0x794C7630:
      return "overlayfs";
    case 0x9FA0:
      return "proc";
    case 0x62656572:
      return "sysfs";
    case 0x858458F6:
      return "ramfs";
    case 0x4D44:
      return "vfat";
    case 0x2011BAB0:
      return "exfat";
    case 0xF2F52010:
      return "f2fs";
    case 0xCA451A4E:
      return "bcachefs";
    default:
      return absl::StrFormat("fstype 0x%x", static_cast<uint64_t>(f_type));
  }
}

namespace {

// Returns the statfs(2) f_type of the filesystem containing `fd`.
absl::StatusOr<int64_t> GetFsType(const FileDescriptor &fd) {
  ASSIGN_OR_RETURN(struct statfs sf, BackingFstatfs(fd));
  return static_cast<int64_t>(sf.f_type);
}

// ioctl(2) unconditionally refuses O_PATH descriptors with EBADF, even for
// ioctls such as FS_IOC_GETFSUUID that only need `fd` to identify a
// filesystem and would otherwise be safe to allow. Route around this by
// reopening the same file through /proc/self/fd/<fd>, a standard technique
// for performing fd-level operations on an O_PATH descriptor. This adds an
// extra open()+close() only on the O_PATH path; a directly-usable fd is
// unaffected.
template <uint64_t kRequest>
  requires IoctlWithArgument<kRequest>
absl::Status IoctlAllowingOPath(const FileDescriptor &fd,
                                typename IoctlRequest<kRequest>::Argument arg) {
  absl::StatusOr<int> rc = BackingIoctl<kRequest>(fd, arg);
  if (rc.ok()) return absl::OkStatus();
  if (StatusToErrno(rc.status()) != EBADF) return rc.status();

  std::string proc_path = ProcFdPath(fd);
  ASSIGN_OR_RETURN(
      FileDescriptor reopened,
      BackingOpenat(DirFd::Cwd(), proc_path, O_RDONLY | O_NONBLOCK | O_NOCTTY));
  return BackingIoctl<kRequest>(reopened, arg).status();
}

}  // namespace

absl::StatusOr<DeviceId> GetDeviceId(const FileDescriptor &fd) {
  int64_t f_type = 0;
  ASSIGN_OR_RETURN(f_type, GetFsType(fd));

  // Step 5.2 finding: btrfs does not support FS_IOC_GETFSUUID at all, on
  // any kernel version -- unlike ext4 and xfs (fs/ext4/super.c,
  // fs/xfs/xfs_mount.c), no file under fs/btrfs/ calls super_set_uuid(),
  // so the kernel's generic handler (ioctl_getfsuuid() in fs/ioctl.c)
  // always returns ENOTTY for it: sb->s_uuid_len is simply never set.
  // BTRFS_IOC_FS_INFO's fsid field is the same stable filesystem UUID
  // (what `btrfs filesystem show`/blkid report), reached through a
  // btrfs-specific ioctl instead of the generic one, so it stands in for
  // FS_IOC_GETFSUUID here rather than this filesystem going unsupported.
  DeviceId id;
  if (f_type == BTRFS_SUPER_MAGIC) {
    struct btrfs_ioctl_fs_info_args fs_info{};
    RETURN_IF_ERROR(IoctlAllowingOPath<BTRFS_IOC_FS_INFO>(fd, &fs_info))
        << "BTRFS_IOC_FS_INFO";
    static_assert(sizeof(fs_info.fsid) == 16);
    absl::c_copy(fs_info.fsid, id.uuid.begin());

    struct btrfs_ioctl_get_subvol_info_args args{};
    RETURN_IF_ERROR(IoctlAllowingOPath<BTRFS_IOC_GET_SUBVOL_INFO>(fd, &args))
        << "BTRFS_IOC_GET_SUBVOL_INFO";
    id.subvol_id = args.treeid;
    return id;
  }

  struct fsuuid2 fsuuid{};

  if (absl::Status status = IoctlAllowingOPath<FS_IOC_GETFSUUID>(fd, &fsuuid);
      !status.ok()) {
    int saved_errno = StatusToErrno(status);
    if (saved_errno == ENOTTY || saved_errno == EOPNOTSUPP ||
        saved_errno == ENOSYS) {
      return UnimplementedErrorBuilder()
             << FstypeName(f_type) << " does not support FS_IOC_GETFSUUID";
    }
    return absl::StatusBuilder(status) << "FS_IOC_GETFSUUID";
  }

  if (fsuuid.len != 16) {
    return FailedPreconditionErrorBuilder()
           << "FS_IOC_GETFSUUID returned an unexpected uuid length: "
           << static_cast<int>(fsuuid.len);
  }

  absl::c_copy(fsuuid.uuid, id.uuid.begin());
  return id;
}

absl::StatusOr<SubvolumeInfo> GetSubvolumeInfo(const FileDescriptor &fd) {
  struct btrfs_ioctl_get_subvol_info_args args{};
  RETURN_IF_ERROR(IoctlAllowingOPath<BTRFS_IOC_GET_SUBVOL_INFO>(fd, &args))
      << "BTRFS_IOC_GET_SUBVOL_INFO";
  SubvolumeInfo info{.tree_id = args.treeid};
  static_assert(sizeof(args.uuid) == std::tuple_size_v<decltype(info.uuid)>);
  absl::c_copy(args.uuid, info.uuid.begin());
  return info;
}

}  // namespace dcfs
