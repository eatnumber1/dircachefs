// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_TREE_LISTING_H_
#define TEST_QEMU_GUEST_TREE_LISTING_H_

// A tree by its metadata alone: what a listing of it can answer from a cache.

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

// One line for `root` and one for each path below it, sorted by path: the
// inode number, the mode, the links, the owner, the size and a symlink's
// target. It opens directories only, where Snapshot() (guest.h) reads the
// files too.
absl::StatusOr<std::vector<std::string>> Listing(std::string_view root);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_TREE_LISTING_H_
