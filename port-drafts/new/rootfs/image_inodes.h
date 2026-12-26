// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The inodes of an ext4 image, by debugfs, which reads them without a mount.
#ifndef DCFS_THIRD_PARTY_DEBIAN_IMAGE_INODES_H_
#define DCFS_THIRD_PARTY_DEBIAN_IMAGE_INODES_H_

#include <sys/types.h>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"

namespace dcfs {

struct ImageInode {
  uint32_t number = 0;
  std::string type;  // debugfs's word: regular, directory, symlink
  mode_t mode = 0;   // without the bits of the type
  uid_t uid = 0;
  gid_t gid = 0;
  int64_t size = 0;
  int64_t ctime = 0;
  int64_t mtime = 0;
  // Where a link that is short enough to be in its inode goes.
  std::string target;
};

// The inode of each of `paths` that the image has. A path has no slash before
// it; the root's is empty. `image` may end in ?offset=N.
absl::StatusOr<absl::btree_map<std::string, ImageInode>> ImageInodes(
    std::string_view debugfs, std::string_view image,
    std::span<const std::string> paths);

}  // namespace dcfs

#endif  // DCFS_THIRD_PARTY_DEBIAN_IMAGE_INODES_H_
