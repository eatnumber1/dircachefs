// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/clone_source.h"

#include <fcntl.h>
#include <linux/limits.h>
#include <linux/mount.h>
#include <sched.h>
#include <sys/statvfs.h>

#include <array>
#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"

namespace dcfs::backing {
namespace {

// The clone, made once the caller has entered a mount namespace of its own.
// setns into it puts the caller at its real root, even from a chroot
// (fs/namespace.c:mntns_install, Linux v6.18): "/" is then a mount's root,
// which a propagation change needs (do_change_type, path_mounted). `source`'s
// mount is the former namespace's, which open_tree refuses to clone from
// another (may_copy_tree), so SOURCE is found again at the path its /proc fd
// link shows from that root; `fds` is /proc/thread-self/fd, opened before.
absl::StatusOr<FileDescriptor> CloneInNewNamespace(const FileDescriptor &source,
                                                   const FileDescriptor &fds) {
  ASSIGN_OR_RETURN(
      FileDescriptor own,
      BackingOpenat(DirFd::Cwd(), "/proc/thread-self/ns/mnt", O_RDONLY));
  RETURN_IF_ERROR(syscalls::setns(own, CLONE_NEWNS));
  // A private mount has no peer group, and nor has a clone of it: no mount
  // made outside propagates to it (fs/pnode.c:change_mnt_propagation; pinned
  // by kernel_facts_clone_test.cc:
  // InAPrivateNamespaceAHostMountReachesNoCopyAndNoClone).
  RETURN_IF_ERROR(
      BackingMount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr));
  // The link is read now, from the real root (d_path reads the reader's root
  // at the read: SetnsIntoItsOwnNamespaceLeavesAChroot). A path of PATH_MAX
  // bytes or more, which no open takes, is cut and then not SOURCE.
  // The descriptor's number, the last name of its /proc/self/fd path.
  std::string fd_path = ProcFdPath(source);
  std::array<char, PATH_MAX> link{};
  ASSIGN_OR_RETURN(
      size_t length,
      BackingReadlinkat(
          fds, std::string_view(fd_path).substr(fd_path.rfind('/') + 1),
          link.data(), link.size()));
  std::string path(link.data(), length);
  ASSIGN_OR_RETURN(FileDescriptor copy,
                   BackingOpenat(DirFd::Cwd(), path, O_PATH | O_DIRECTORY));
  ASSIGN_OR_RETURN(struct stat held, BackingFstat(source));
  ASSIGN_OR_RETURN(struct stat found, BackingFstat(copy));
  if (found.st_dev != held.st_dev || found.st_ino != held.st_ino) {
    return FailedPreconditionErrorBuilder()
           << path << " is not the directory dcfs opened as SOURCE: it was "
           << "replaced while dcfs started";
  }
  // Another mount of the same directory (a bind of SOURCE over itself) is
  // told apart by its flags, which the clone would take, not the held
  // mount's. The whole f_flag is compared: on one superblock (equal st_dev)
  // only the per-mount bits can differ (fs/statfs.c:flags_by_mnt, Linux
  // v6.18), so every per-mount flag counts, those added later too.
  ASSIGN_OR_RETURN(struct statvfs held_mount, BackingFstatvfs(source));
  ASSIGN_OR_RETURN(struct statvfs found_mount, BackingFstatvfs(copy));
  if (held_mount.f_flag != found_mount.f_flag) {
    return FailedPreconditionErrorBuilder()
           << path << " is another mount of SOURCE than the one dcfs opened: "
           << "its mount flags are 0x" << absl::Hex(found_mount.f_flag)
           << ", not 0x" << absl::Hex(held_mount.f_flag)
           << " (statvfs f_flag); it was mounted over while dcfs started";
  }
  constexpr unsigned int kClone = OPEN_TREE_CLONE | AT_EMPTY_PATH;
  ASSIGN_OR_RETURN(FileDescriptor clone, syscalls::open_tree(copy, "", kClone));
  // The clone's own descriptor is O_PATH, which open_by_handle_at refuses
  // as a mount fd (kernel_facts_clone_test.cc, C2).
  return BackingOpenat(clone, ".", O_RDONLY | O_DIRECTORY);
}

// Back in the namespace `host`, at the root `root` and in the working
// directory `cwd` the caller had there: setns resets both to the
// namespace's (fs/namespace.c:mntns_install, Linux v6.18), and dcfs may run
// chrooted.
absl::Status ReturnTo(const FileDescriptor &host, const FileDescriptor &root,
                      const FileDescriptor &cwd) {
  RETURN_IF_ERROR(syscalls::setns(host, CLONE_NEWNS));
  RETURN_IF_ERROR(syscalls::fchdir(root));
  RETURN_IF_ERROR(syscalls::chroot("."));
  return syscalls::fchdir(cwd);
}

}  // namespace

absl::StatusOr<FileDescriptor> CloneSource(const FileDescriptor &source) {
  ASSIGN_OR_RETURN(
      FileDescriptor host,
      BackingOpenat(DirFd::Cwd(), "/proc/thread-self/ns/mnt", O_RDONLY));
  ASSIGN_OR_RETURN(FileDescriptor root,
                   BackingOpenat(DirFd::Cwd(), "/", O_PATH | O_DIRECTORY));
  ASSIGN_OR_RETURN(FileDescriptor cwd,
                   BackingOpenat(DirFd::Cwd(), ".", O_PATH | O_DIRECTORY));
  // CLONE_FS: setns needs a filesystem context the caller does not share
  // (mntns_install's fs->users), which CLONE_NEWNS implies anyway.
  // Its fd directory, through which `source`'s link is read: from the
  // caller's root, where /proc is (a chroot may have it and the real root
  // not).
  ASSIGN_OR_RETURN(FileDescriptor fds,
                   BackingOpenat(DirFd::Cwd(), "/proc/thread-self/fd",
                                 O_PATH | O_DIRECTORY));
  RETURN_IF_ERROR(syscalls::unshare(CLONE_FS | CLONE_NEWNS));
  absl::StatusOr<FileDescriptor> clone = CloneInNewNamespace(source, fds);
  // Its error first: dcfs must never serve from the private namespace,
  // where a request could remove a name the host mounts on
  // (formal/ident.tla, HostMountsKept).
  RETURN_IF_ERROR(ReturnTo(host, root, cwd));
  return clone;
}

}  // namespace dcfs::backing
