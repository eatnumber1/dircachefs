// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What an ext4, xfs or btrfs file handle says of its object, and a handle made
// from that (docs/plan/phases/14-identity-from-backing-fs.md).
#ifndef DCFS_HANDLE_IDENTITY_H_
#define DCFS_HANDLE_IDENTITY_H_

#include <cstdint>

#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "dcfs/file_handle.h"

namespace dcfs {

// The filesystems whose handles are an inode number and a generation.
enum class HandleFormat { kExt4, kXfs, kBtrfs };

// The nodeids that are made of a backing inode number, on those filesystems:
// this and the number, below the subvolumes' (kSubvolumeNodeidBase). A cache
// that an older dcfs has made counted its nodeids up from 2, so a handle of
// one names no object here. What a nodeid means is an interface: NFS clients
// keep it across updates (docs/plan/phases/14-identity-from-backing-fs.md).
inline constexpr uint64_t kDerivedNodeidBase = uint64_t{1} << 62;

struct HandleIdentity {
  uint64_t ino = 0;
  uint32_t generation = 0;
  // btrfs: the id of the subvolume's tree, in which `ino` is unique. Else 0.
  uint64_t tree_id = 0;

  friend bool operator==(const HandleIdentity &,
                         const HandleIdentity &) = default;
  template <typename Sink>
  friend void AbslStringify(Sink &sink, const HandleIdentity &identity) {
    absl::Format(&sink, "inode %u generation %u tree %u", identity.ino,
                 identity.generation, identity.tree_id);
  }
};

// Reads `handle`, one that name_to_handle_at(2) gave on a filesystem of
// `format`. InvalidArgument if it is not laid out as one.
absl::StatusOr<HandleIdentity> ReadHandle(HandleFormat format,
                                          const FileHandle &handle);

// The handle of `identity`. With generation 0 it opens whatever object has the
// inode number on ext4 and btrfs; xfs always compares it (XfsGeneration).
// Pinned: HandleBytesTest.GenerationZeroOpensOnlyWhereTheFilesystemAllowsIt
// ESTALE if an ext4 handle has no room for the inode number. Any other number
// that no object has is found out by opening the handle.
absl::StatusOr<FileHandle> MakeHandle(HandleFormat format,
                                      const HandleIdentity &identity);

// The btrfs handle of `identity`: MakeHandle's, which cannot fail there.
FileHandle MakeBtrfsHandle(const HandleIdentity &identity);

}  // namespace dcfs

#endif  // DCFS_HANDLE_IDENTITY_H_
