// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/trim_label_probes.h"

#include <fcntl.h>
#include <linux/fs.h>
#include <linux/magic.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"

namespace dcfs {

absl::StatusOr<struct fstrim_range> Fitrim(const FileDescriptor &fd,
                                           struct fstrim_range range) {
  RETURN_IF_ERROR(backing::BackingIoctl(fd, FITRIM, &range).status());
  return range;
}

absl::StatusOr<std::string> GetFsLabelBuffer(const FileDescriptor &fd,
                                             char fill) {
  std::array<char, FSLABEL_MAX> buf{};
  buf.fill(fill);
  RETURN_IF_ERROR(
      backing::BackingIoctl(fd, FS_IOC_GETFSLABEL, buf.data()).status());
  return std::string(buf.data(), buf.size());
}

std::string LabelOf(std::string_view buffer) {
  return std::string(buffer.substr(0, buffer.find('\0')));
}

absl::Status SetFsLabel(const FileDescriptor &fd, std::string_view label) {
  std::array<char, FSLABEL_MAX> buf = {};
  std::copy_n(label.begin(), std::min(label.size(), buf.size()), buf.begin());
  return backing::BackingIoctl(fd, FS_IOC_SETFSLABEL, buf.data()).status();
}

absl::Status TakeDiscardAway(std::string_view disk) {
  std::string path =
      absl::StrCat("/sys/block/", disk, "/queue/discard_max_bytes");
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      backing::BackingOpenat(DirFd::Cwd(), path, O_WRONLY | O_CLOEXEC));
  ASSIGN_OR_RETURN(size_t written, backing::BackingWrite(fd, "0", 1));
  if (written != 1) {
    return absl::InternalError(absl::StrCat("short write to ", path));
  }
  return absl::OkStatus();
}

std::string_view FilesystemType(uint64_t magic) {
  switch (magic) {
    case EXT4_SUPER_MAGIC:
      return "ext4";
    case XFS_SUPER_MAGIC:
      return "xfs";
    case BTRFS_SUPER_MAGIC:
      return "btrfs";
    default:
      return "";
  }
}

absl::Status MountDisk(std::string_view device, std::string_view fstype,
                       std::string_view dir, std::string_view options) {
  // chosen: a mount point anyone may search.
  constexpr mode_t kMountPointMode = 0755;
  absl::Status made =
      backing::BackingMkdirat(DirFd::Cwd(), dir, kMountPointMode);
  if (!made.ok() && StatusToErrno(made) != EEXIST) return made;
  std::string source(device);
  std::string type(fstype);
  std::string data(options);
  return backing::BackingMount(source.c_str(), dir, type.c_str(), 0,
                               data.c_str());
}

}  // namespace dcfs
