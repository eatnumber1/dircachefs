// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef EXAMPLES_LOOPBACK_MOUNT_REQUEST_H_
#define EXAMPLES_LOOPBACK_MOUNT_REQUEST_H_

// What the command line asks for. The program has two:
//
//   loopback SOURCE MOUNTPOINT
//     serves in the foreground, with nosuid and nodev;
//   mount.fuse.loopback NAME MOUNTPOINT [-o OPTIONS]...
//     is what mount(8) runs for `mount -t fuse.loopback`, and returns once the
//     file system is mounted. NAME is the served directory and what the mount
//     table shows, unless the option source=DIRECTORY names the directory:
//     umount(8) finds a mount by a NAME that is no directory.

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace loopback {

struct MountRequest {
  std::string name;
  std::string source;
  std::string mountpoint;
  // The mountflags of mount(2). MS_REMOUNT: only the flags change, of what is
  // mounted already.
  uint64_t flags = 0;
  // Whether to go on in a process of its own once mounted.
  bool background = false;
};

// Of the command line `args`, whose first is the name the program was called
// by. InvalidArgument for one that is neither of the two above, or for an
// option this file system does not have.
absl::StatusOr<MountRequest> ParseCommandLine(
    std::span<const std::string_view> args);

}  // namespace loopback

#endif  // EXAMPLES_LOOPBACK_MOUNT_REQUEST_H_
