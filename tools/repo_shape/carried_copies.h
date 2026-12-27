// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// tools/carried_copies.txt, the manifest of the third-party files that this
// repository holds: `PATH | STATUS | UPSTREAM | PIN | SHA256`.
//
// - unmodified: the bytes of the upstream file, whose hash is SHA256. No other
//   check reads it.
// - modified: a copy that we changed, with the hash of the upstream file. It is
//   ours, so every check applies.
// - ours: a file that we wrote, with `-` in the last three fields. It is listed
//   so that a copy cannot hide among the files that are not.
#ifndef DCFS_TOOLS_REPO_SHAPE_CARRIED_COPIES_H_
#define DCFS_TOOLS_REPO_SHAPE_CARRIED_COPIES_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// The rows of a table whose fields a `|` separates, without blank lines and
// comments. None if the file is not there.
std::vector<std::vector<std::string>> TableRows(const SourceTree &tree,
                                                std::string_view path);

// The paths of the unmodified copies.
absl::btree_set<std::string> UnmodifiedCopies(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_CARRIED_COPIES_H_
