// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How our text cites code: that of the kernel and that of this repository.
#ifndef DCFS_TOOLS_REPO_SHAPE_CITATIONS_H_
#define DCFS_TOOLS_REPO_SHAPE_CITATIONS_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"

namespace dcfs {

// Whether `line` cites a line of a file, or a symbol of one of the kernel's.
bool HasCitation(std::string_view line);

// Whether to refuse the line of a citation of the kernel.
enum class KernelLines { kRefused, kAllowed };

// Whether `line` cites a line of the kernel's source, or a file below a
// directory where a developer keeps it. QEMU has a few directories of the same
// names, so a line of one of those is fine if the version that follows it, on
// `line` or on `next`, is QEMU's, as `QEMU vX.Y.Z`.
bool HasBadKernelCitation(std::string_view line, std::string_view next,
                          KernelLines lines);

// The files of the kernel that `text` cites, each with the function that
// follows it if one does, as `fs/stat.c:generic_fillattr`.
absl::btree_set<std::string> KernelFactsCited(std::string_view text);

// The paths that `line` cites a line or a range of, as `path:12`, `path:1-2`,
// `path#L12` or `path#L1-L2`: without a `./`, a `../` or the directory of a
// checkout of this repository before them.
std::vector<std::string> PathsCitedByLine(std::string_view line);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_CITATIONS_H_
