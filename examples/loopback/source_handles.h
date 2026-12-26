// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef EXAMPLES_LOOPBACK_SOURCE_HANDLES_H_
#define EXAMPLES_LOOPBACK_SOURCE_HANDLES_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace loopback {

// The kernel's name of an object, which outlives its descriptors
// (open_by_handle_at(2)).
struct FileHandle {
  int type = 0;
  std::vector<uint8_t> bytes = {};

  static absl::StatusOr<FileHandle> Of(dcfs::DirFd directory,
                                       std::string_view path, int flags = 0);

  // Opens the object, on the mount that `mount` is of.
  absl::StatusOr<dcfs::FileDescriptor> Open(const dcfs::FileDescriptor &mount,
                                            int flags) const;
};

// Finds the objects of an ext2, ext3 or ext4 file system by their inode
// numbers. An NFS server needs that of a FUSE file system: its clients keep
// file handles, which the kernel makes of a node id and a generation, for
// longer than the kernel or the daemon remembers the files, and with a handle
// the kernel asks the daemon for the node id alone.
class SourceHandles {
 public:
  // For the file system that the directory `source` is on; none if it is of
  // another type: the handles of those cannot be made from an inode number.
  static absl::StatusOr<std::optional<SourceHandles>> Of(
      const std::string &source);

  // What tells `object` from an earlier one of the same inode number.
  static absl::StatusOr<uint32_t> Generation(
      const dcfs::FileDescriptor &object);

  // An O_PATH descriptor of the object that has the inode number now; the
  // kernel's ESTALE if none has.
  absl::StatusOr<dcfs::FileDescriptor> Open(uint64_t inode) const;

 private:
  explicit SourceHandles(dcfs::FileDescriptor directory)
      : directory_(std::move(directory)) {}

  dcfs::FileDescriptor directory_;  // any of the file system, not O_PATH
};

}  // namespace loopback

#endif  // EXAMPLES_LOOPBACK_SOURCE_HANDLES_H_
