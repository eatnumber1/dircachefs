// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What an image has to hold by the headers of the tar it was made from. It has
// none of the code that makes the image (rootfs_tree.h), so the two are wrong
// together only if the tar is read wrongly, which tar_entries_test checks.
#ifndef DCFS_THIRD_PARTY_DEBIAN_ROOTFS_EXPECTATION_H_
#define DCFS_THIRD_PARTY_DEBIAN_ROOTFS_EXPECTATION_H_

#include <sys/types.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "third_party/debian/image_inodes.h"
#include "third_party/debian/tar_entries.h"

namespace dcfs {

struct ExpectedInode {
  std::string type;
  mode_t mode = 0;
  uid_t uid = 0;
  gid_t gid = 0;
  // Of a file or a link; an image gives a directory the size it needs.
  std::optional<int64_t> size;
};

struct RootfsExpectation {
  // By path, without a slash before it; the root's is empty.
  absl::btree_map<std::string, ExpectedInode> inodes;
  // The paths of each inode that has more than one.
  absl::btree_set<std::vector<std::string>> hard_links;
};

// The later of two entries for a path wins, and a path is resolved through the
// links of the tar.
absl::StatusOr<RootfsExpectation> ExpectedOf(std::span<const TarEntry> entries);

// A line for each path whose inode is not as expected, or that has none.
std::vector<std::string> Differences(
    const RootfsExpectation &expected,
    const absl::btree_map<std::string, ImageInode> &found);

}  // namespace dcfs

#endif  // DCFS_THIRD_PARTY_DEBIAN_ROOTFS_EXPECTATION_H_
