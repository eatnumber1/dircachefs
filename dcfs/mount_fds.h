// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_MOUNT_FDS_H_
#define DCFS_MOUNT_FDS_H_

#include <cstddef>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/device_id.h"
#include "dcfs/fd.h"

namespace dcfs {

// MountFds holds one real (non-O_PATH) directory fd per underlying
// filesystem (DeviceId), letting callers reach a file by handle without
// re-resolving a path through a mount point that may have moved or gone
// away. It must be a real fd, not O_PATH: open_by_handle_at's mount fd
// argument is resolved via the kernel's non-raw fd class (fs/fhandle.c
// get_path_from_fd()), which rejects O_PATH descriptors with EBADF.
//
// Not thread-safe; callers needing concurrent access must synchronize
// externally.
class MountFds {
 public:
  MountFds() = default;

  // Moveable, but not copyable: copying would require dup'ing every fd.
  MountFds(MountFds &&) = default;
  MountFds(const MountFds &) = delete;
  MountFds &operator=(MountFds &&) = default;
  MountFds &operator=(const MountFds &) = delete;
  ~MountFds() = default;

  // Adds `fd` as the mount fd for `id`. Returns AlreadyExists if `id` is
  // already present.
  absl::Status Insert(DeviceId id, FileDescriptor fd);

  // Returns the fd for `id`, still owned by *this and valid until the next
  // Insert or Erase. Returns NotFound (with
  // id.ToString() in the message) if no fd is registered for `id`.
  absl::StatusOr<const FileDescriptor *absl_nonnull> Get(
      const DeviceId &id) const;

  // Removes the fd for `id`, if any. A no-op if `id` is not present.
  void Erase(const DeviceId &id);

  // Every registered fd (still owned by *this, valid until the next Insert or
  // Erase), in the order of their DeviceIds: a sync point's syncfs calls go
  // in that order, whatever address the binary was loaded at.
  std::vector<const FileDescriptor *absl_nonnull> Fds() const;

  size_t size() const { return fds_.size(); }

 private:
  absl::btree_map<DeviceId, FileDescriptor> fds_;
};

}  // namespace dcfs

#endif  // DCFS_MOUNT_FDS_H_
