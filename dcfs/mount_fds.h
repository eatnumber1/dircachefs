// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_MOUNT_FDS_H_
#define DCFS_MOUNT_FDS_H_

#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace dcfs {

// The source's mount fd, once the start has set it: handles open through it.
// A real descriptor of SOURCE's root, not O_PATH, which open_by_handle_at
// refuses with EBADF (fs/fhandle.c:get_path_from_fd). There is one (and one
// more clone of it, for reads that move no access time): a database serves one
// filesystem, the clone it is read through has no mount below it (CloneSource),
// and a btrfs subvolume below it is a stub. Not thread-safe.
// Pinned: CloneFactsTest.TheCloneIsAnOPathDescriptor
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

  // The same directory on a mount that moves no access time, for what dcfs
  // reads for itself: a symlink's target, a directory's names. (O_NOATIME is
  // refused for one whose owner an idmapped mount does not map.) And whether
  // the source's mount is such a one, as SourceClones says: a mount keeps that.
  // Returns the fd, as GetNoAtime().
  const FileDescriptor &SetNoAtime(FileDescriptor fd, bool source_is_idmapped) {
    no_atime_ = std::move(fd);
    source_is_idmapped_ = source_is_idmapped;
    return no_atime_;
  }
  bool source_is_idmapped() const { return source_is_idmapped_; }

  // Returns that fd, as Get(). NotFound before the first SetNoAtime.
  absl::StatusOr<const FileDescriptor *absl_nonnull> GetNoAtime() const;

  // The fd, if there is one, for a walk of what a sync point syncs.
  std::vector<const FileDescriptor *absl_nonnull> Fds() const;

 private:
  // Neither is valid until set, nor once moved from.
  FileDescriptor source_;
  FileDescriptor no_atime_;
  bool source_is_idmapped_ = false;
};

}  // namespace dcfs

#endif  // DCFS_MOUNT_FDS_H_
