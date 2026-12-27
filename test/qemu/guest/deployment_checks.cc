// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/deployment_checks.h"

#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/btrfs_tree.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "test/qemu/guest/error_lines.h"

namespace dcfs {

absl::Status MakeSubvolume(std::string_view dir, std::string_view name) {
  btrfs_ioctl_vol_args args = {};
  SetName(args, name);
  ASSIGN_OR_RETURN(FileDescriptor at,
                   BackingOpenat(DirFd::kCwd, dir, O_RDONLY | O_DIRECTORY));
  return BackingIoctl<BTRFS_IOC_SUBVOL_CREATE>(at, &args).status();
}

absl::Status DeleteSubvolume(std::string_view dir, std::string_view name) {
  btrfs_ioctl_vol_args args = {};
  SetName(args, name);
  ASSIGN_OR_RETURN(FileDescriptor at,
                   BackingOpenat(DirFd::kCwd, dir, O_RDONLY | O_DIRECTORY));
  return BackingIoctl<BTRFS_IOC_SNAP_DESTROY>(at, &args).status();
}

absl::StatusOr<uint64_t> TreeIdOf(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor root,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_DIRECTORY));
  btrfs_ioctl_get_subvol_info_args info = {};
  RETURN_IF_ERROR(
      BackingIoctl<BTRFS_IOC_GET_SUBVOL_INFO>(root, &info).status());
  return info.treeid;
}

absl::StatusOr<HeldRoots> HeldRootsOf(pid_t pid) {
  HeldRoots held;
  std::string fds = absl::StrCat("/proc/", pid, "/fd");
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(fds));
  for (const std::string &fd : names) {
    std::string link = absl::StrCat(fds, "/", fd);
    absl::StatusOr<struct stat> st = BackingFstatat(DirFd::kCwd, link);
    if (!st.ok() && StatusToErrno(st.status()) == ENOENT) continue;
    RETURN_IF_ERROR(st.status());
    if (!S_ISDIR(st->st_mode) || st->st_ino != BTRFS_FIRST_FREE_OBJECTID) {
      continue;
    }
    // A deleted root has no tree id to ask for (GET_SUBVOL_INFO is ENOENT)
    // and a device of 0, and its link ends so (fs/d_path.c:d_path, Linux
    // v6.18: an unlinked dentry's path).
    ASSIGN_OR_RETURN(std::string target, syscalls::readlink(link));
    if (absl::EndsWith(target, " (deleted)")) {
      ++held.deleted;
      continue;
    }
    // ENOTTY: inode 256 of a filesystem that is not btrfs.
    absl::StatusOr<uint64_t> tree_id = TreeIdOf(link);
    if (!tree_id.ok() && StatusToErrno(tree_id.status()) == ENOTTY) continue;
    RETURN_IF_ERROR(tree_id.status());
    held.tree_ids.insert(*tree_id);
  }
  return held;
}

int64_t Occurrences(std::string_view text, std::string_view what) {
  int64_t n = 0;
  for (size_t at = text.find(what); at != std::string_view::npos;
       at = text.find(what, at + what.size())) {
    ++n;
  }
  return n;
}

void ExpectNoOutOfBandChange(std::string_view log) {
  EXPECT_THAT(ErrorLines(log), ::testing::IsEmpty());
  EXPECT_THAT(log, ::testing::Not(::testing::HasSubstr(kOutOfBand)));
}

}  // namespace dcfs
