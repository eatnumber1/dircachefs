// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/source_clone.h"

#include <fcntl.h>
#include <linux/mount.h>
#include <linux/stat.h>
#include <sched.h>

#include <cstdint>
#include <future>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"

namespace dcfs {

absl::StatusOr<FileDescriptor> CloneOf(std::string_view path,
                                       unsigned int flags) {
  ASSIGN_OR_RETURN(FileDescriptor at,
                   BackingOpenat(DirFd::kCwd, path, O_PATH | O_DIRECTORY));
  return syscalls::open_tree(at, "", OPEN_TREE_CLONE | AT_EMPTY_PATH | flags);
}

absl::Status MakePrivate(const FileDescriptor &clone) {
  return syscalls::mount_setattr(clone, "", AT_EMPTY_PATH,
                                 {.attr_set = 0,
                                  .attr_clr = 0,
                                  .propagation = MS_PRIVATE,
                                  .userns_fd = 0});
}

absl::StatusOr<FileDescriptor> OpenRoot(const FileDescriptor &clone) {
  return BackingOpenat(clone, ".", O_RDONLY | O_DIRECTORY);
}

absl::StatusOr<FileDescriptor> NewNamespace(bool make_private) {
  return std::async(
             std::launch::async,
             [make_private]() -> absl::StatusOr<FileDescriptor> {
               RETURN_IF_ERROR(syscalls::unshare(CLONE_NEWNS));
               if (make_private) {
                 RETURN_IF_ERROR(BackingMount(nullptr, "/", nullptr,
                                              MS_REC | MS_PRIVATE, nullptr));
               }
               return BackingOpenat(DirFd::kCwd, "/proc/thread-self/ns/mnt",
                                    O_RDONLY);
             })
      .get();
}

absl::StatusOr<uint64_t> MountId(DirFd dir, std::string_view path) {
  ASSIGN_OR_RETURN(
      struct statx stx,
      BackingStatx(dir, path,
                   AT_SYMLINK_NOFOLLOW | (path.empty() ? AT_EMPTY_PATH : 0),
                   STATX_MNT_ID));
  if ((stx.stx_mask & STATX_MNT_ID) == 0) {
    return absl::InternalError("statx gave no mount id");
  }
  return stx.stx_mnt_id;
}

absl::StatusOr<FileDescriptor> CloneInPrivateNamespace(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor ns, NewNamespace(/*make_private=*/true));
  ASSIGN_OR_RETURN(FileDescriptor clone,
                   InNamespace(ns, [&] { return CloneOf(path); }));
  RETURN_IF_ERROR(MakePrivate(clone));
  return clone;
}

}  // namespace dcfs
