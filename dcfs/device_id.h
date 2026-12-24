// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_DEVICE_ID_H_
#define DCFS_DEVICE_ID_H_

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>

#include "absl/status/statusor.h"
#include "dcfs/backing_filesystem.h"  // IWYU pragma: export
#include "dcfs/fd.h"

namespace dcfs {

// Identifies a filesystem instance: its on-disk UUID (as reported by
// FS_IOC_GETFSUUID on ext4/xfs, or BTRFS_IOC_FS_INFO's fsid field on
// btrfs, which does not support FS_IOC_GETFSUUID at all -- see
// GetDeviceId) plus, for filesystems with independently-snapshottable
// sub-volumes (currently only Btrfs), the sub-volume's tree id. Two O_PATH
// fds referring to the same mounted filesystem (and sub-volume, if any)
// compare equal.
struct DeviceId {
  std::array<uint8_t, 16> uuid{};
  uint64_t subvol_id = 0;

  friend bool operator==(const DeviceId &a, const DeviceId &b) {
    return a.uuid == b.uuid && a.subvol_id == b.subvol_id;
  }
  friend bool operator!=(const DeviceId &a, const DeviceId &b) {
    return !(a == b);
  }
  // By the uuid bytes, then the subvolume id: the order MountFds walks its
  // descriptors in.
  friend bool operator<(const DeviceId &a, const DeviceId &b) {
    return std::tie(a.uuid, a.subvol_id) < std::tie(b.uuid, b.subvol_id);
  }

  template <typename H>
  friend H AbslHashValue(H h, const DeviceId &id) {
    return H::combine(std::move(h), id.uuid, id.subvol_id);
  }

  // Serializes to a fixed 24-byte string: the 16 uuid bytes followed by
  // subvol_id encoded as little-endian uint64. Intended as a stable,
  // compact on-disk cache key -- not human-readable.
  std::string Serialize() const;

  // Parses the format produced by Serialize(). Returns InvalidArgument if
  // `data` is not exactly 24 bytes.
  static absl::StatusOr<DeviceId> Parse(std::string_view data);

  // Renders the uuid in canonical 8-4-4-4-12 hex, with "/subvol=<N>"
  // appended when subvol_id is nonzero. Not parseable by Parse(). The uuid
  // part is the form the kernel's %pU prints (8-4-4-4-12 lowercase hex), and
  // callers may compare against it.
  std::string ToString() const;
};

// Returns the DeviceId of the filesystem containing `fd`, which may be an
// O_PATH descriptor, the way the file system's BackingFilesystem says
// (backing_filesystem.h). By the generic way, returns
// absl::UnimplementedError if the underlying
// filesystem does not support FS_IOC_GETFSUUID: that ioctl was only added
// in Linux 6.9, and as of this writing OpenZFS does not implement it at
// all.
absl::StatusOr<DeviceId> GetDeviceId(const FileDescriptor &fd);

}  // namespace dcfs

#endif  // DCFS_DEVICE_ID_H_
