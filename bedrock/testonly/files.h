// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_TESTONLY_FILES_H_
#define BEDROCK_TESTONLY_FILES_H_

#include <fcntl.h>
#include <linux/mount.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/fd.h"
#include "bedrock/fd_raw.h"
#include "bedrock/syscalls.h"

namespace bedrock {

// Everything `fd` yields from its offset to the end of the file, or to the
// peer's close for a socket. Not `ReadAll`: bedrock::ReadAll
// (bedrock/subprocess.h) takes the same argument.
inline absl::StatusOr<std::string> ReadAllFromBacking(
    const FileDescriptor &fd) {
  // chosen: 4 KiB, one page on x86-64; the contents read do not depend on it.
  constexpr size_t kChunkBytes = 4096;
  std::string contents;
  char buf[kChunkBytes];
  while (true) {
    ASSIGN_OR_RETURN(size_t n, BackingRead(fd, buf, sizeof(buf)));
    if (n == 0) return contents;
    contents.append(buf, n);
  }
}

// The number of a descriptor, for a test of a call that takes a number (the
// target of dup2, a descriptor of another process) or sets a limit just above
// it.
inline int DescriptorNumber(const FileDescriptor &fd) {
  return FdAccess::Get(fd);
}

// The mount data (mount(2)'s last argument) that makes the filesystem type
// "fuse" serve through `fd`, an open /dev/fuse: for a test that mounts without
// libfuse and so never reads the number itself.
inline std::string FuseMountData(const FileDescriptor &fd) {
  return absl::StrCat("fd=", DescriptorNumber(fd),
                      ",rootmode=40000,user_id=0,group_id=0");
}

// Puts the number of `named` in the `fd` field of `args`, a kernel struct that
// names a descriptor so (btrfs's vol_args_v2, the loop driver's loop_config).
template <typename Args>
void NameDescriptor(Args &args, const FileDescriptor &named) {
  args.fd = static_cast<decltype(args.fd)>(DescriptorNumber(named));
}

// mount_setattr(2) of the detached mount `tree` that idmaps it through the
// user namespace `userns`, named by number in the attr's userns_fd, which only
// this file may read (MOUNT_ATTR_IDMAP: fs/namespace.c:build_mount_idmapped,
// Linux v6.18; the mount must be detached: can_idmap_mount).
inline absl::Status IdmapDetachedMount(const FileDescriptor &tree,
                                       const FileDescriptor &userns) {
  struct mount_attr attr = {
      .attr_set = MOUNT_ATTR_IDMAP,
      .attr_clr = 0,
      .propagation = 0,
      .userns_fd = static_cast<uint64_t>(DescriptorNumber(userns))};
  return syscalls::mount_setattr(tree, "", AT_EMPTY_PATH, attr);
}

// The number of a descriptor that something else owns and closes from now on
// (the descriptor of a FUSE session's custom io).
inline int ReleaseDescriptor(FileDescriptor fd) {
  return FdAccess::Release(std::move(fd));
}

// The number of an open /dev/null that something else owns and closes from
// now on: the descriptor a FUSE session's custom io must be given although
// its callbacks never use it (fuse_session_custom_io refuses a negative one,
// and fuse_session_destroy closes it).
inline absl::StatusOr<int> ReleasedDevNull() {
  ASSIGN_OR_RETURN(FileDescriptor null,
                   BackingOpenat(DirFd::kCwd, "/dev/null", O_RDWR));
  return ReleaseDescriptor(std::move(null));
}

// The number the next descriptor opened gets: the lowest one that is free, for
// a test that sets RLIMIT_NOFILE just above it. The probe is closed again
// before this returns.
inline absl::StatusOr<int> LowestFreeDescriptor() {
  ASSIGN_OR_RETURN(FileDescriptor probe,
                   BackingOpenat(DirFd::kCwd, "/dev/null", O_RDONLY));
  return DescriptorNumber(probe);
}

// The whole contents of the file at `path`, read through the syscalls::
// wrappers (for /proc files and small test files).
inline absl::StatusOr<std::string> ReadFileToString(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  return ReadAllFromBacking(fd);
}

// A new directory at `path` (mode 0700).
inline absl::Status MakeDirectory(std::string_view path) {
  constexpr mode_t kMode = 0700;
  return BackingMkdirat(DirFd::kCwd, path, kMode);
}

// The names in the directory at `path` (without "." and ".."), sorted, read
// with getdents64.
inline absl::StatusOr<std::vector<std::string>> ListDirectory(
    std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor dir,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_DIRECTORY));
  std::vector<std::string> names;
  // chosen: 32 KiB, room for many entries per getdents64 call; the loop reads
  // to the end, so any size lists the same names.
  constexpr size_t kBufferBytes = 32768;
  std::vector<char> buf(kBufferBytes);
  while (true) {
    ASSIGN_OR_RETURN(ssize_t n, BackingGetdents64(dir, buf.data(), buf.size()));
    if (n == 0) break;
    RETURN_IF_ERROR(ForEachDirentName(
        std::span<const char>(buf).first(static_cast<size_t>(n)),
        [&](std::string_view name) { names.emplace_back(name); }));
  }
  absl::c_sort(names);
  return names;
}

// Every path below the directory `path` (symlinks are not followed), each
// directory before its contents.
inline absl::StatusOr<std::vector<std::string>> ListTree(
    std::string_view path) {
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(path));
  std::vector<std::string> all;
  for (const std::string &name : names) {
    const std::string child = std::string(path) + "/" + name;
    all.push_back(child);
    ASSIGN_OR_RETURN(struct stat st,
                     BackingFstatat(DirFd::kCwd, child, AT_SYMLINK_NOFOLLOW));
    if (S_ISDIR(st.st_mode)) {
      ASSIGN_OR_RETURN(std::vector<std::string> below, ListTree(child));
      all.insert(all.end(), below.begin(), below.end());
    }
  }
  return all;
}

// Removes `path` and everything below it, best effort (for TearDown).
inline void RemoveAll(std::string_view path) {
  absl::StatusOr<std::vector<std::string>> tree = ListTree(path);
  if (tree.ok()) {
    for (auto &it : std::views::reverse(*tree)) {
      absl::StatusOr<struct stat> st =
          BackingFstatat(DirFd::kCwd, it, AT_SYMLINK_NOFOLLOW);
      const int flags = st.ok() && S_ISDIR(st->st_mode) ? AT_REMOVEDIR : 0;
      BackingUnlinkat(DirFd::kCwd, it, flags).IgnoreError();
    }
  }
  BackingUnlinkat(DirFd::kCwd, path, AT_REMOVEDIR).IgnoreError();
  BackingUnlinkat(DirFd::kCwd, path, 0).IgnoreError();
}

// The size in bytes of the file at `path`.
inline absl::StatusOr<off_t> FileSize(std::string_view path) {
  ASSIGN_OR_RETURN(struct stat st, BackingFstatat(DirFd::kCwd, path));
  return st.st_size;
}

// Replaces the file at `path` with `text`: created 0644 if missing,
// truncated, then written whole (a short write is retried from where it
// stopped).
inline absl::Status WriteStringToFile(std::string_view path,
                                      std::string_view text) {
  // chosen: rw-r--r--, as a file a test writes for others to read.
  constexpr mode_t kMode = 0644;
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      BackingOpenat(DirFd::kCwd, path, O_WRONLY | O_CREAT | O_TRUNC, kMode));
  while (!text.empty()) {
    ASSIGN_OR_RETURN(size_t n, BackingWrite(fd, text.data(), text.size()));
    text.remove_prefix(n);
  }
  return absl::OkStatus();
}

// A new, empty directory in `parent` whose name starts with `prefix`
// (mkdtemp(3): six random characters follow); returns its path.
inline absl::StatusOr<std::string> MakeTempDirectory(std::string_view parent,
                                                     std::string_view prefix) {
  return syscalls::mkdtemp(absl::StrCat(parent, "/", prefix, "XXXXXX"));
}

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_TESTONLY_FILES_H_
