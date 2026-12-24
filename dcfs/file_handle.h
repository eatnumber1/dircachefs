// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_FILE_HANDLE_H_
#define DCFS_FILE_HANDLE_H_

#include <cstdint>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "dcfs/fd.h"
#include "dcfs/mount_fds.h"

namespace dcfs {

// A FileHandle is a durable, path-independent reference to a single inode
// (file, directory, symlink, ...) of SOURCE's filesystem: a kernel file
// handle (struct file_handle, as produced by name_to_handle_at(2)).
//
// dcfs never keeps paths around after startup, so a FileHandle -- together
// with the source's mount fd (MountFds) -- is the only durable reference the
// daemon has to a backing object; Open() reopens it via
// open_by_handle_at(2).
//
// It does not say which filesystem it is of: a database serves one, which
// cache_state.source_identity names and the start compares with SOURCE's
// before any handle is opened (formal/ident.tla, RootChecked). A btrfs
// subvolume's tree id is in the bytes (fs/btrfs/export.c:btrfs_encode_fh,
// Linux v6.18).
struct FileHandle {
  int handle_type = 0;  // struct file_handle::handle_type
  std::vector<uint8_t>
      bytes;  // struct file_handle::f_handle, handle_bytes long

  friend bool operator==(const FileHandle &, const FileHandle &) = default;

  // Builds a FileHandle for the object `fd` itself names. `fd` may be an
  // O_PATH descriptor (name_to_handle_at with AT_EMPTY_PATH operates on
  // whatever `fd` refers to, without following it further).
  static absl::StatusOr<FileHandle> FromFd(const FileDescriptor &fd);

  // Builds a FileHandle for the directory entry `name` inside `dirfd`,
  // without an fd on `name` itself. If `name` names a symlink, the handle
  // refers to the symlink itself, not its target (name_to_handle_at is called
  // without AT_SYMLINK_FOLLOW).
  static absl::StatusOr<FileHandle> FromDirEntry(const FileDescriptor &dirfd,
                                                 std::string_view name);

  // Reopens the object this handle refers to: open_by_handle_at(2) on the
  // source's mount fd, with `flags`. Returns NotFound (propagated from
  // MountFds::Get) if `mounts` holds none. An ESTALE status from the kernel --
  // meaning the object is gone or the handle has expired -- is passed
  // through unchanged.
  absl::StatusOr<FileDescriptor> Open(const MountFds &mounts, int flags) const;

  // The same through `mount_fd`, for the start, which asks before it has set
  // the mount fd.
  absl::StatusOr<FileDescriptor> OpenOn(const FileDescriptor &mount_fd,
                                        int flags) const;
};

}  // namespace dcfs

#endif  // DCFS_FILE_HANDLE_H_
