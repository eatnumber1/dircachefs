// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_MOUNT_FDS_H_
#define DCFS_MOUNT_FDS_H_

#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "dcfs/fd.h"

namespace dcfs {

// The source's mount fd, once the start has set it: handles open through it.
// A real descriptor of SOURCE's root, not O_PATH, which open_by_handle_at
// refuses with EBADF (fs/fhandle.c:get_path_from_fd). There is one: a
// database serves one filesystem, the clone it is read through has no mount
// below it (CloneSource), and a btrfs subvolume below it is a stub. Not
// thread-safe.
class MountFds {
 public:
  MountFds() = default;

  // Moveable, but not copyable: copying would require dup'ing the fd.
  MountFds(MountFds &&) = default;
  MountFds(const MountFds &) = delete;
  MountFds &operator=(MountFds &&) = default;
  MountFds &operator=(const MountFds &) = delete;
  ~MountFds() = default;

  // Makes `fd` the source's mount fd, in place of the one held, if any.
  void Set(FileDescriptor fd) { source_ = std::move(fd); }

  // Returns the fd, still owned by *this and valid until the next Set.
  // NotFound before the first.
  absl::StatusOr<const FileDescriptor *absl_nonnull> Get() const;

  // The fd, if there is one, for a walk of what a sync point syncs.
  std::vector<const FileDescriptor *absl_nonnull> Fds() const;

 private:
  FileDescriptor source_;  // Not valid until Set, nor once moved from.
};

}  // namespace dcfs

#endif  // DCFS_MOUNT_FDS_H_
