// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_FILE_HANDLE_H_
#define DCFS_FILE_HANDLE_H_

#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "dcfs/mount_fds.h"
#include "ringwork/co.h"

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
// Pinned: SubvolFactsTest.ASubvolumeRootsHandleIsInode256OfItsTree
struct FileHandle {
  int handle_type = 0;  // struct file_handle::handle_type
  std::vector<uint8_t>
      bytes;  // struct file_handle::f_handle, handle_bytes long

  friend bool operator==(const FileHandle &, const FileHandle &) = default;
  template <typename H>
  friend H AbslHashValue(H h, const FileHandle &handle) {
    return H::combine(std::move(h), handle.handle_type, handle.bytes);
  }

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

  // Reopens the object of this handle, of the type in `mode`:
  // open_by_handle_at(2) on the source's mount fd, with `flags`. NotFound if
  // `mounts` holds none; the kernel's ESTALE, the object gone or the handle
  // expired, as it is. A directory's is opened on the mount that moves no
  // access time first, and held meanwhile: that open may list the parent for
  // the name, which the second then has. (Not that one alone: a link or a
  // rename takes no two mounts, EXDEV.)
  // Pinned: CloneFactsTest.AnOpenByHandleOfADirectoryMayListItsParent
  absl::StatusOr<FileDescriptor> Open(const MountFds &mounts, mode_t mode,
                                      int flags) const;

  // The same on the mount that moves no access time, alone: for a descriptor
  // that dcfs only reads through.
  absl::StatusOr<FileDescriptor> OpenQuietly(const MountFds &mounts,
                                             int flags) const;

  // OpenQuietly, for a coroutine. The handle outlives it.
  co::Co<absl::StatusOr<FileDescriptor>> CoOpenQuietly(const MountFds &mounts,
                                                       int flags) const;

  // open_by_handle_at(2) on `mount_fd`.
  absl::StatusOr<FileDescriptor> OpenOn(const FileDescriptor &mount_fd,
                                        int flags) const;
};

}  // namespace dcfs

#endif  // DCFS_FILE_HANDLE_H_
