// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/clone_namespace.h"

#include <fcntl.h>
#include <linux/limits.h>
#include <sched.h>
#include <sys/mount.h>

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/ret_check.h"
#include "bedrock/syscalls.h"
#include "dcfs/mounts_below.h"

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

// Detaches every mount but the root from the private mount namespace the
// caller has entered: each would keep its file system busy for as long as the
// namespace lives. Only the topmost points are named, once for each mount at
// one: MNT_DETACH takes what is below along, some of which no path reaches (a
// mount that another hides, or one below a server that does not answer).
// `proc` is a /proc of the caller's.
absl::Status DetachAllButTheRoot(const FileDescriptor &proc) {
  constexpr size_t kMountPoint = 4;  // proc_pid_mountinfo(5)
  ASSIGN_OR_RETURN(FileDescriptor file,
                   syscalls::openat(proc, "self/mountinfo", O_RDONLY));
  ASSIGN_OR_RETURN(std::string mountinfo, ReadProcFile(file));
  std::vector<std::string> points;
  for (std::string_view line :
       absl::StrSplit(mountinfo, '\n', absl::SkipEmpty())) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    RET_CHECK_GT(fields.size(), kMountPoint) << line;
    std::string point = UnescapeMountinfoPath(fields[kMountPoint]);
    if (point != "/") points.push_back(std::move(point));
  }
  for (const std::string &point : points) {
    bool is_below = absl::c_any_of(points, [&](const std::string &other) {
      return absl::StartsWith(point, absl::StrCat(other, "/"));
    });
    if (!is_below) {
      RETURN_IF_ERROR(syscalls::umount2(point, MNT_DETACH)) << point;
    }
  }
  return absl::OkStatus();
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

absl::StatusOr<FileDescriptor> OpenMountStatsOf(InPrivateNamespace clone) {
  // As the caller sees it: a chroot may have it where the real root does not.
  ASSIGN_OR_RETURN(FileDescriptor proc, syscalls::openat(DirFd::kCwd, "/proc",
                                                         O_PATH | O_DIRECTORY));
  return InPrivateMountNamespace(
      [&](ReadFdLink read_link) -> absl::StatusOr<FileDescriptor> {
        ASSIGN_OR_RETURN(FileDescriptor mount, clone(read_link));
        RETURN_IF_ERROR(DetachAllButTheRoot(proc));
        // A directory that is there: the namespace's root is the machine's.
        constexpr std::string_view kPlace = "/proc";
        RETURN_IF_ERROR(syscalls::move_mount(mount, "", DirFd::kCwd, kPlace,
                                             MOVE_MOUNT_F_EMPTY_PATH));
        // The file shows the mounts below the root that its opener has.
        RETURN_IF_ERROR(syscalls::chroot(kPlace));
        return syscalls::openat(proc, "self/mountstats", O_RDONLY);
      });
}

}  // namespace dcfs
