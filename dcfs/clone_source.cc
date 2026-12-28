// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/clone_source.h"

#include <fcntl.h>
#include <linux/mount.h>
#include <linux/stat.h>
#include <sys/mount.h>
#include <sys/statvfs.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "dcfs/clone_namespace.h"
#include "dcfs/mount_fds.h"
#include "dcfs/mounts_below.h"

namespace dcfs {
namespace {

// The clone, detached, made in the private mount namespace the caller has
// entered.
// `source`'s mount is the former namespace's, which open_tree refuses to
// clone from another (may_copy_tree), so SOURCE is found again at the path
// its /proc fd link shows from the new namespace's root, which `read_link`
// reads.
absl::StatusOr<FileDescriptor> CloneFoundAgain(const FileDescriptor &source,
                                               ReadFdLink read_link) {
  // The descriptor's number, the last name of its /proc/self/fd path.
  std::string fd_path = ProcFdPath(source);
  ASSIGN_OR_RETURN(
      std::string path,
      read_link(std::string_view(fd_path).substr(fd_path.rfind('/') + 1)));
  ASSIGN_OR_RETURN(FileDescriptor copy,
                   BackingOpenat(DirFd::kCwd, path, O_PATH | O_DIRECTORY));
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
  // Pinned: CloneFactsTest.TheCloneHasTheSourcesMountFlagsAtCloneTime
  // Pinned: CloneFactsTest.StatvfsShowsEachFlagOfAMountAndOfItsClone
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
  return syscalls::open_tree(copy, "", kClone);
}

// The root of the clone, changed as `changes` says.
absl::StatusOr<FileDescriptor> CloneInNewNamespace(
    const FileDescriptor &source, const struct mount_attr &changes,
    ReadFdLink read_link) {
  ASSIGN_OR_RETURN(FileDescriptor clone, CloneFoundAgain(source, read_link));
  RETURN_IF_ERROR(syscalls::mount_setattr(clone, "", AT_EMPTY_PATH, changes));
  // The clone's own descriptor is O_PATH, which open_by_handle_at refuses
  // as a mount fd (kernel_facts_clone_test.cc, C2).
  return BackingOpenat(clone, ".", O_RDONLY | O_DIRECTORY);
}

// What makes a clone move no access time.
constexpr struct mount_attr kNoAtime = {.attr_set = MOUNT_ATTR_NOATIME,
                                        .attr_clr = MOUNT_ATTR__ATIME,
                                        .propagation = 0,
                                        .userns_fd = 0};

absl::StatusOr<FileDescriptor> CloneWith(const FileDescriptor &source,
                                         const struct mount_attr &changes) {
  return InPrivateMountNamespace([&](ReadFdLink read_link) {
    return CloneInNewNamespace(source, changes, read_link);
  });
}

}  // namespace

absl::StatusOr<FileDescriptor> OpenMountStats(const FileDescriptor &source) {
  return OpenMountStatsOf([&source](ReadFdLink read_link) {
    return CloneFoundAgain(source, read_link);
  });
}

absl::StatusOr<std::string> ReadMountStats(const HeldSourceMount &source) {
  ASSIGN_OR_RETURN(FileDescriptor stats, OpenMountStats(source.fd_));
  return ReadProcFile(stats);
}

absl::StatusOr<FileDescriptor> CloneSource(const FileDescriptor &source) {
  return CloneWith(source, {});
}

absl::StatusOr<FileDescriptor> CloneSourceNoAtime(
    const FileDescriptor &source) {
  return CloneWith(source, kNoAtime);
}

absl::StatusOr<SourceClones> CloneSourceToServe(const FileDescriptor &source) {
  // Of SOURCE's own mount: a clone's is in no namespace, and cannot be asked.
  constexpr std::string_view kQuestion = "how does SOURCE's mount map ids?";
  ASSIGN_OR_RETURN(struct statx stx,
                   BackingStatx(source, "", AT_EMPTY_PATH, STATX_MNT_ID_UNIQUE),
                   _ << kQuestion);
  ASSIGN_OR_RETURN(uint64_t attributes,
                   syscalls::statmount_mnt_attr(stx.stx_mnt_id),
                   _ << kQuestion);
  SourceIdMap id_map;
  if ((attributes & MOUNT_ATTR_IDMAP) != 0) {
    ASSIGN_OR_RETURN(std::optional<std::string> maps,
                     syscalls::statmount_id_maps(stx.stx_mnt_id),
                     _ << kQuestion);
    id_map = std::move(maps).value_or(std::string(kIdMapNotShown));
  }
  // Both in one namespace: while it lives, its copy of the mount table keeps
  // the superblock of every mount that is unmounted meanwhile.
  std::optional<FileDescriptor> no_atime;
  auto clone_twice =
      [&](ReadFdLink read_link) -> absl::StatusOr<FileDescriptor> {
    ASSIGN_OR_RETURN(FileDescriptor clone,
                     CloneInNewNamespace(source, kNoAtime, read_link));
    no_atime.emplace(std::move(clone));
    return CloneInNewNamespace(source, {}, read_link);
  };
  ASSIGN_OR_RETURN(FileDescriptor serving,
                   InPrivateMountNamespace(clone_twice));
  return SourceClones{
      .serving = std::move(serving),
      .no_atime = std::move(no_atime).value_or(FileDescriptor()),
      .id_map = std::move(id_map)};
}

}  // namespace dcfs
