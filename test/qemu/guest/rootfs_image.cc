// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/rootfs_image.h"

#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)
#include <sys/types.h>

#include <array>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {

absl::StatusOr<std::string> RootfsDevice() {
  ASSIGN_OR_RETURN(std::string cmdline, ReadFileToString("/proc/cmdline"));
  for (std::string_view word :
       absl::StrSplit(cmdline, absl::ByAnyChar(" \n"), absl::SkipEmpty())) {
    if (absl::ConsumePrefix(&word, "dcfs_rootfs=")) return std::string(word);
  }
  return NotFoundErrorBuilder()
         << "No dcfs_rootfs= on the kernel command line: " << cmdline;
}

absl::Status MountRootfsImage(const std::string &root) {
  ASSIGN_OR_RETURN(std::string device, RootfsDevice());
  RETURN_IF_ERROR(Mkdir(root));
  RETURN_IF_ERROR(BackingMount(device.c_str(), root, "ext4", 0, nullptr));
  for (std::string_view shared : {"/proc", "/sys", "/dev"}) {
    RETURN_IF_ERROR(BackingMount(std::string(shared).c_str(),
                                 absl::StrCat(root, shared), nullptr, MS_BIND,
                                 nullptr));
  }
  constexpr auto kLinks = std::to_array<std::array<std::string_view, 2>>(
      {{"/proc/self/fd", "/dev/fd"},
       {"/proc/self/fd/0", "/dev/stdin"},
       {"/proc/self/fd/1", "/dev/stdout"},
       {"/proc/self/fd/2", "/dev/stderr"}});
  for (const auto &[target, link] : kLinks) {
    RETURN_IF_ERROR(syscalls::symlink(target, link));
  }
  // guest/init's mdev leaves these to root.
  constexpr mode_t kEveryone = 0666;
  for (std::string_view node : {"/dev/null", "/dev/zero", "/dev/full",
                                "/dev/random", "/dev/urandom", "/dev/tty"}) {
    RETURN_IF_ERROR(syscalls::chmod(node, kEveryone));
  }
  RETURN_IF_ERROR(RunCommand({"/bin/ip", "link", "set", "lo", "up"}));
  return BackingMount("tmpfs", absl::StrCat(root, "/tmp"), "tmpfs", 0, nullptr);
}

}  // namespace dcfs
