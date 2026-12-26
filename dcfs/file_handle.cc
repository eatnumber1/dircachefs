// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/file_handle.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cstdint>
#include <span>
#include <string_view>

#include "absl/algorithm/container.h"
#include "absl/container/fixed_array.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "dcfs/mount_fds.h"

namespace dcfs {
namespace {

// Calls name_to_handle_at(dirfd, pathname, flags), providing MAX_HANDLE_SZ
// of room for the returned handle (the maximum any Linux filesystem can
// currently produce) and unpacking the result. The `mount_id` output is
// discarded: every handle is of SOURCE's filesystem.
absl::StatusOr<FileHandle> NameToHandle(DirFd dirfd, std::string_view pathname,
                                        int flags) {
  absl::FixedArray<uint8_t> buf(sizeof(struct file_handle) + MAX_HANDLE_SZ);
  auto *handle = reinterpret_cast<struct file_handle *>(buf.data());
  handle->handle_bytes = MAX_HANDLE_SZ;

  int mount_id = 0;
  RETURN_IF_ERROR(
      BackingNameToHandleAt(dirfd, pathname, *handle, mount_id, flags));

  FileHandle fh;
  fh.handle_type = handle->handle_type;
  std::span<const uint8_t> bytes =
      SpanOf<const uint8_t>(handle->f_handle, handle->handle_bytes);
  fh.bytes.assign(bytes.begin(), bytes.end());
  return fh;
}

}  // namespace

absl::StatusOr<FileHandle> FileHandle::FromFd(const FileDescriptor &fd) {
  return NameToHandle(fd, "", AT_EMPTY_PATH);
}

absl::StatusOr<FileHandle> FileHandle::FromDirEntry(const FileDescriptor &dirfd,
                                                    std::string_view name) {
  // `name` is on `dirfd`'s filesystem, SOURCE's: dcfs reads through a clone of
  // SOURCE's mount, which has no mounts below it (CloneSource), and never asks
  // for a subvolume boundary's handle (IsBoundary).
  return NameToHandle(dirfd, name, 0);
}

absl::StatusOr<FileDescriptor> FileHandle::Open(const MountFds &mounts,
                                                mode_t mode, int flags) const {
  // Held until the other open has the name: a shrinker cannot take it.
  FileDescriptor quiet;
  if (S_ISDIR(mode)) {
    ASSIGN_OR_RETURN(quiet, OpenQuietly(mounts, O_PATH));
  }
  ASSIGN_OR_RETURN(const FileDescriptor *mount_fd, mounts.Get());
  return OpenOn(*mount_fd, flags);
}

absl::StatusOr<FileDescriptor> FileHandle::OpenQuietly(const MountFds &mounts,
                                                       int flags) const {
  ASSIGN_OR_RETURN(const FileDescriptor *mount_fd, mounts.GetNoAtime());
  return OpenOn(*mount_fd, flags);
}

absl::StatusOr<FileDescriptor> FileHandle::OpenOn(
    const FileDescriptor &mount_fd, int flags) const {
  absl::FixedArray<uint8_t> buf(sizeof(struct file_handle) + bytes.size());
  auto *handle = reinterpret_cast<struct file_handle *>(buf.data());
  handle->handle_bytes = static_cast<unsigned int>(bytes.size());
  handle->handle_type = handle_type;
  // f_handle is a zero-length array: the copy runs into the buffer past it.
  absl::c_copy(bytes, static_cast<uint8_t *>(handle->f_handle));

  return BackingOpenByHandleAt(mount_fd, *handle, flags);
}

}  // namespace dcfs
