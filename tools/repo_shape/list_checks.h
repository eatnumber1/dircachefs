// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The check of the lists that the other checks compare the tree with.
#ifndef DCFS_TOOLS_REPO_SHAPE_LIST_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_LIST_CHECKS_H_

#include <string_view>
#include <vector>

#include "absl/types/span.h"
#include "groundrules/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// Each .txt file that is a list says whether it only shrinks, in a line that
// //tools:grows_tool reads (tools/grows.h), or `# shrink-only: no` below a
// comment that says why it does not. That tool judges only the lists that a
// commit touches, so it never sees one that nobody marked.
//
// Not a list: a file under docs/ or in a directory of test input, a generated
// file, an unmodified copy, and two files that are data without a comment.
std::vector<Refusal> ShrinkOnlyMarkers(const SourceTree &tree);

// Those two files.
absl::Span<const std::string_view> FilesWithoutComment();

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_LIST_CHECKS_H_
