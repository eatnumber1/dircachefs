// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_DEVICE_ID_H_
#define DCFS_DEVICE_ID_H_

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "dcfs/backing_filesystem.h"  // IWYU pragma: export

namespace dcfs {

// Which filesystem SOURCE is on: what a cache database records and a start
// compares (cache_state.source_identity).
struct SourceIdentity {
  enum class Kind : uint8_t {
    // The filesystem's UUID (FS_IOC_GETFSUUID on ext4 and xfs, the fsid of
    // BTRFS_IOC_FS_INFO on btrfs) and, on btrfs, the tree id of the subvolume
    // SOURCE is in, 0 elsewhere. No two filesystems share it but a copy and
    // its original.
    kFsUuid = 1,
    // An NFS client's mount, of which nothing says which it is: f_fsid is 0,
    // st_dev is made anew with each mount of the client's superblock, and the
    // mount's source may be another mount's (nfs_backing_test). What tells two
    // apart is the root row and the cache's objects (Migrate, dcfs/migrate.h).
    kNfs = 2,
  };

  Kind kind = Kind::kFsUuid;
  std::array<uint8_t, kUuidBytes> uuid{};
  uint64_t subvol_id = 0;

  friend bool operator==(const SourceIdentity &a, const SourceIdentity &b) {
    return a.kind == b.kind && a.uuid == b.uuid && a.subvol_id == b.subvol_id;
  }

  // The kind's byte, then for kFsUuid the 16 uuid bytes and subvol_id as a
  // little-endian uint64: 25 bytes, or 1. As the database stores it.
  std::string Serialize() const;

  // Parses the format produced by Serialize(). InvalidArgument for any other
  // kind or length.
  static absl::StatusOr<SourceIdentity> Parse(std::string_view data);

  // For log and error messages: the uuid in canonical 8-4-4-4-12 lowercase hex,
  // the form the kernel's %pU prints, which callers may compare against, with
  // "/subvol=<N>" appended when subvol_id is nonzero; or "NFS".
  std::string ToString() const;
};

// What IdentifySource answers.
struct IdentifiedSource {
  SourceIdentity identity;
  // Whether `fd` is in a read-only btrfs subvolume (`btrfs property set ro`, a
  // snapshot made so), by the ioctl that says which: statvfs(2) does not show
  // it.
  bool subvolume_read_only = false;
};

// The identity of the filesystem containing `fd`, which may be an O_PATH
// descriptor, the way the file system's BackingFilesystem says
// (backing_filesystem.h). absl::UnimplementedError for a filesystem that
// gives none: one with neither FS_IOC_GETFSUUID (Linux 6.9 on; OpenZFS, jfs
// and FUSE do not answer it) nor a way of its own.
absl::StatusOr<IdentifiedSource> IdentifySource(const FileDescriptor &fd);

}  // namespace dcfs

#endif  // DCFS_DEVICE_ID_H_
