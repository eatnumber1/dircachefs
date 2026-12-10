// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_FILES_H_
#define DCFS_TESTONLY_FILES_H_

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>

#include <cerrno>
#include <cstddef>
#include <cstring>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/fd_raw.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"

namespace dcfs::testonly {

// Everything `fd` yields from its offset to the end of the file, or to the
// peer's close for a socket.
inline absl::StatusOr<std::string> ReadAll(const FileDescriptor &fd) {
  // chosen: 4 KiB, one page on x86-64; the contents read do not depend on it.
  constexpr size_t kChunkBytes = 4096;
  std::string contents;
  char buf[kChunkBytes];
  while (true) {
    ASSIGN_OR_RETURN(size_t n, backing::Read(fd, buf, sizeof(buf)));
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

// A Unix datagram socket bound to `path` (unix(7)), for a test that stands in
// for the peer a daemon notifies through $NOTIFY_SOCKET (sd_notify(3)). The
// socket file stays at `path` until the caller unlinks it. InvalidArgument if
// `path` does not fit sockaddr_un's sun_path; otherwise bind(2)'s errno.
inline absl::StatusOr<FileDescriptor> BoundUnixDatagramSocket(
    std::string_view path) {
  sockaddr_un address = {};
  address.sun_family = AF_UNIX;
  if (path.size() >= sizeof(address.sun_path)) {
    return absl::InvalidArgumentError(
        absl::StrCat("socket path too long: ", path));
  }
  std::memcpy(address.sun_path, path.data(), path.size());
  int number = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  if (number == -1) return ErrnoToStatus(errno, "socket");
  FileDescriptor fd = FdAccess::Wrap(number);
  if (::bind(number, reinterpret_cast<const sockaddr *>(&address),
             sizeof(address)) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("bind(", path, ")"));
  }
  return fd;
}

// The number of a descriptor that something else owns and closes from now on
// (the descriptor of a FUSE session's custom io).
inline int ReleaseDescriptor(FileDescriptor fd) {
  return FdAccess::Release(std::move(fd));
}

// The number the next descriptor opened gets: the lowest one that is free, for
// a test that sets RLIMIT_NOFILE just above it. The probe is closed again
// before this returns.
inline absl::StatusOr<int> LowestFreeDescriptor() {
  ASSIGN_OR_RETURN(FileDescriptor probe,
                   backing::Openat(DirFd::Cwd(), "/dev/null", O_RDONLY));
  return DescriptorNumber(probe);
}

// The whole contents of the file at `path`, read through the syscalls::
// wrappers (for /proc files and small test files).
inline absl::StatusOr<std::string> ReadFileToString(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   backing::Openat(DirFd::Cwd(), path, O_RDONLY));
  // Qualified: argument-dependent lookup would also find dcfs::ReadAll
  // (dcfs/subprocess.h) in a test that includes both.
  return testonly::ReadAll(fd);
}

// The names in the directory at `path` (without "." and ".."), sorted, read
// with getdents64.
inline absl::StatusOr<std::vector<std::string>> ListDirectory(
    std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor dir,
                   backing::Openat(DirFd::Cwd(), path, O_RDONLY | O_DIRECTORY));
  std::vector<std::string> names;
  // chosen: 32 KiB, room for many entries per getdents64 call; the loop reads
  // to the end, so any size lists the same names.
  constexpr size_t kBufferBytes = 32768;
  std::vector<char> buf(kBufferBytes);
  while (true) {
    ASSIGN_OR_RETURN(ssize_t n,
                     backing::Getdents64(dir, buf.data(), buf.size()));
    if (n == 0) break;
    for (ssize_t pos = 0; pos < n;) {
      const auto *entry =
          reinterpret_cast<const syscalls::linux_dirent64 *>(buf.data() + pos);
      pos += entry->d_reclen;
      const std::string_view name(entry->d_name);
      if (name != "." && name != "..") names.emplace_back(name);
    }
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
    ASSIGN_OR_RETURN(struct stat st, backing::Fstatat(DirFd::Cwd(), child,
                                                      AT_SYMLINK_NOFOLLOW));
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
          backing::Fstatat(DirFd::Cwd(), it, AT_SYMLINK_NOFOLLOW);
      const int flags = st.ok() && S_ISDIR(st->st_mode) ? AT_REMOVEDIR : 0;
      backing::Unlinkat(DirFd::Cwd(), it, flags).IgnoreError();
    }
  }
  backing::Unlinkat(DirFd::Cwd(), path, AT_REMOVEDIR).IgnoreError();
  backing::Unlinkat(DirFd::Cwd(), path, 0).IgnoreError();
}

// The size in bytes of the file at `path`.
inline absl::StatusOr<off_t> FileSize(std::string_view path) {
  ASSIGN_OR_RETURN(struct stat st, backing::Fstatat(DirFd::Cwd(), path));
  return st.st_size;
}

}  // namespace dcfs::testonly

#endif  // DCFS_TESTONLY_FILES_H_
