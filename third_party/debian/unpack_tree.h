// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_THIRD_PARTY_DEBIAN_UNPACK_TREE_H_
#define DCFS_THIRD_PARTY_DEBIAN_UNPACK_TREE_H_

#include <span>
#include <string>

#include "absl/status/status.h"

namespace dcfs {

// Unpacks `tars`, the data tars of Debian packages, into the directory `root`
// (made if it is not there) with tar(1), a later one over an earlier one, and
// leaves out each path of `excludes` (relative to the tree) with what is under
// it. The files belong to the caller, who can read and write all of them.
absl::Status UnpackTree(const std::string &root,
                        std::span<const std::string> tars,
                        std::span<const std::string> excludes);

}  // namespace dcfs

#endif  // DCFS_THIRD_PARTY_DEBIAN_UNPACK_TREE_H_
