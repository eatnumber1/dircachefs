// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/special_objects.h"

#include <fcntl.h>  // IWYU pragma: keep (S_IF* are found through it)
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>

#include <string>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/status/status.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"

namespace dcfs {
namespace {

// chosen: the character device /dev/null's numbers (1:3), a device whose open
// and fsync are the driver's and touch no disk.
constexpr unsigned kNullMajor = 1;
constexpr unsigned kNullMinor = 3;
constexpr mode_t kPermissions = 0644;

absl::Status MakeSymlink(const std::string &path) {
  return BackingSymlinkat("the-target", DirFd::kCwd, path);
}
absl::Status MakeFifo(const std::string &path) {
  return BackingMknodat(DirFd::kCwd, path, S_IFIFO | kPermissions, 0);
}
absl::Status MakeSocket(const std::string &path) {
  return BackingMknodat(DirFd::kCwd, path, S_IFSOCK | kPermissions, 0);
}
absl::Status MakeDeviceNode(const std::string &path) {
  return BackingMknodat(DirFd::kCwd, path, S_IFCHR | kPermissions,
                        makedev(kNullMajor, kNullMinor));
}

}  // namespace

const std::vector<Special> &Specials() {
  static const absl::NoDestructor<std::vector<Special>> kSpecials(
      std::vector<Special>{
          {.name = "symlink", .make = MakeSymlink},
          {.name = "fifo", .make = MakeFifo},
          {.name = "socket", .make = MakeSocket},
          {.name = "device node", .make = MakeDeviceNode},
      });
  return *kSpecials;
}

}  // namespace dcfs
