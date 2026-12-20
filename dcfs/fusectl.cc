// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/fusectl.h"

#include <linux/mount.h>
#include <sys/mount.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstdint>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"

namespace dcfs {

namespace {

// What the daemon says when its fusectl mount fails, ahead of the call's
// own error.
constexpr std::string_view kWhy =
    "dcfs mounts fusectl for itself to tell whether a dead dcfs mount of an "
    "earlier run is still there, and cannot start without it";

}  // namespace

absl::StatusOr<FileDescriptor> MountFusectl() {
  ASSIGN_OR_RETURN(FileDescriptor context, syscalls::fsopen("fusectl", 0),
                   _ << kWhy);
  RETURN_IF_ERROR(syscalls::fsconfig(context, FSCONFIG_CMD_CREATE)) << kWhy;
  // Read-only: dcfs only lists it and looks names up; a write to a
  // connection's `abort` or `max_background` through it is never meant.
  ASSIGN_OR_RETURN(FileDescriptor mount,
                   syscalls::fsmount(context, 0,
                                     MOUNT_ATTR_RDONLY | MOUNT_ATTR_NOSUID |
                                         MOUNT_ATTR_NODEV | MOUNT_ATTR_NOEXEC),
                   _ << kWhy);
  return mount;
}

bool ConnectionLives(const FileDescriptor &fusectl, uint32_t connection) {
  absl::StatusOr<struct stat> dir =
      BackingFstatat(fusectl, absl::StrCat(connection));
  return dir.ok() || StatusToErrno(dir.status()) != ENOENT;
}

}  // namespace dcfs
