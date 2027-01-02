// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/unmapped_mount.h"

#include <fcntl.h>
#include <linux/mount.h>
#include <linux/stat.h>
#include <sys/mount.h>  // IWYU pragma: keep (fsopen, fsconfig, fsmount)

#include <cerrno>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "dcfs/mounts_below.h"
#include "fusewire/proc_dir.h"

namespace dcfs {
namespace {

absl::StatusOr<FileDescriptor> MountDevice(const MountedDevice &mounted,
                                           MountFor mount_for, bool read_only) {
  ASSIGN_OR_RETURN(FileDescriptor context, syscalls::fsopen(mounted.fstype, 0));
  RETURN_IF_ERROR(syscalls::fsconfig(context, FSCONFIG_SET_STRING, "source",
                                     mounted.device));
  if (read_only) {
    RETURN_IF_ERROR(syscalls::fsconfig(context, FSCONFIG_SET_FLAG, "ro"));
  }
  RETURN_IF_ERROR(syscalls::fsconfig(context, FSCONFIG_CMD_CREATE));
  return syscalls::fsmount(
      context, 0,
      (mount_for == MountFor::kReading ? MOUNT_ATTR_RDONLY : 0) |
          MOUNT_ATTR_NOSUID | MOUNT_ATTR_NODEV | MOUNT_ATTR_NOEXEC);
}

}  // namespace

absl::StatusOr<FileDescriptor> OpenUnmapped(const ProcDir &proc,
                                            const FileDescriptor &source,
                                            MountFor mount_for) {
  ASSIGN_OR_RETURN(struct statx stx,
                   BackingStatx(source, "", AT_EMPTY_PATH, 0));
  ASSIGN_OR_RETURN(std::string mountinfo, proc.ReadMyMountinfo());
  std::string number = absl::StrCat(stx.stx_dev_major, ":", stx.stx_dev_minor);
  std::optional<MountedDevice> device = MountedDeviceIn(mountinfo, number);
  if (!device.has_value()) {
    return FailedPreconditionErrorBuilder()
           << "no mount of SOURCE's filesystem (device " << number
           << ") is in dcfs's /proc/self/mountinfo any more";
  }
  // An existing superblock has to be asked for as it is, read-only or not
  // (EBUSY: fs/super.c:get_tree_bdev_flags, Linux v6.18).
  // Read, not pinned: with another error a handle on an idmapped xfs that is
  // mounted read-only does not open after the cache was deleted
  absl::StatusOr<FileDescriptor> mount =
      MountDevice(*device, mount_for, /*read_only=*/false);
  if (CarriedErrno(mount.status()) == EBUSY) {
    mount = MountDevice(*device, mount_for, /*read_only=*/true);
  }
  RETURN_IF_ERROR(mount.status());
  return BackingOpenat(*mount, ".", O_RDONLY | O_DIRECTORY);
}

}  // namespace dcfs
