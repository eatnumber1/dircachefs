// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/clone_namespace.h"

#include <fcntl.h>
#include <linux/limits.h>
#include <sched.h>

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"

namespace dcfs {
namespace {

// `body`, once the caller has entered a mount namespace of its own. setns
// into it puts the caller at its real root, even from a chroot
// (fs/namespace.c:mntns_install, Linux v6.18): "/" is then a mount's root,
// which a propagation change needs (do_change_type, path_mounted). `fds` is
// /proc/thread-self/fd, opened before.
// Pinned: CloneFactsTest.SetnsIntoItsOwnNamespaceLeavesAChroot
absl::StatusOr<FileDescriptor> InNewNamespace(const FileDescriptor &fds,
                                              InPrivateNamespace body) {
  ASSIGN_OR_RETURN(
      FileDescriptor own,
      syscalls::openat(DirFd::kCwd, "/proc/thread-self/ns/mnt", O_RDONLY));
  RETURN_IF_ERROR(syscalls::setns(own, CLONE_NEWNS));
  // A private mount has no peer group, and nor has a clone of it: no mount
  // made outside propagates to it (fs/pnode.c:change_mnt_propagation).
  // Pinned: CloneFactsTest.InAPrivateNamespaceAHostMountReachesNoCopyAndNoClone
  RETURN_IF_ERROR(
      syscalls::mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr));
  // The link is read at the call, from the real root (d_path reads the
  // reader's root at the read: SetnsIntoItsOwnNamespaceLeavesAChroot). A
  // path of PATH_MAX bytes or more, which no open takes, is cut.
  auto read_link =
      [&fds](std::string_view name) -> absl::StatusOr<std::string> {
    std::array<char, PATH_MAX> link{};
    ASSIGN_OR_RETURN(
        size_t length,
        syscalls::readlinkat(DirFd(fds), name, link.data(), link.size()));
    return std::string(link.data(), length);
  };
  return body(read_link);
}

// Back in the namespace `host`, at the root `root` and in the working
// directory `cwd` the caller had there: setns resets both to the
// namespace's (fs/namespace.c:mntns_install, Linux v6.18), and dcfs may run
// chrooted.
// Pinned: CloneFactsTest.SetnsIntoItsOwnNamespaceLeavesAChroot
absl::Status ReturnTo(const FileDescriptor &host, const FileDescriptor &root,
                      const FileDescriptor &cwd) {
  RETURN_IF_ERROR(syscalls::setns(host, CLONE_NEWNS));
  RETURN_IF_ERROR(syscalls::fchdir(root));
  RETURN_IF_ERROR(syscalls::chroot("."));
  return syscalls::fchdir(cwd);
}

}  // namespace

absl::StatusOr<FileDescriptor> InPrivateMountNamespace(
    InPrivateNamespace body) {
  ASSIGN_OR_RETURN(
      FileDescriptor host,
      syscalls::openat(DirFd::kCwd, "/proc/thread-self/ns/mnt", O_RDONLY));
  ASSIGN_OR_RETURN(FileDescriptor root,
                   syscalls::openat(DirFd::kCwd, "/", O_PATH | O_DIRECTORY));
  ASSIGN_OR_RETURN(FileDescriptor cwd,
                   syscalls::openat(DirFd::kCwd, ".", O_PATH | O_DIRECTORY));
  // Its fd directory, through which a link is read: from the caller's root,
  // where /proc is (a chroot may have it and the real root not).
  ASSIGN_OR_RETURN(FileDescriptor fds,
                   syscalls::openat(DirFd::kCwd, "/proc/thread-self/fd",
                                    O_PATH | O_DIRECTORY));
  RETURN_IF_ERROR(syscalls::unshare(CLONE_FS | CLONE_NEWNS));
  absl::StatusOr<FileDescriptor> result = InNewNamespace(fds, body);
  // Its error first: dcfs must never serve from the private namespace,
  // where a request could remove a name the host mounts on
  // (formal/ident.tla, HostMountsKept).
  if (absl::Status returned = ReturnTo(host, root, cwd); !returned.ok()) {
    result = std::move(returned);
  }
  return result;
}

}  // namespace dcfs
