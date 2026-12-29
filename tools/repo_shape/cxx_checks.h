// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks of our C++ that read its text, where clang-tidy and clang-query
// do not see what the rule is about: a macro, a comment, a file that no target
// compiles. Each returns what is wrong with the tree, and nothing if its rule
// holds.
#ifndef DCFS_TOOLS_REPO_SHAPE_CXX_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_CXX_CHECKS_H_

#include <vector>

#include "checks/source_tree.h"
#include "groundrules/refusal.h"

namespace dcfs {

// No name of the product's code begins with `Dcfs`.
std::vector<Refusal> ProjectPrefix(const SourceTree &tree);

// Only the syscall wrappers use errno, but for the uses that
// tools/repo_shape_errno.txt counts.
std::vector<Refusal> ErrnoOutsideWrappers(const SourceTree &tree);

// The product's code does not name one backing file system, but for the files
// that hold such choices and the lines that
// tools/repo_shape_filesystem_choices.txt counts.
std::vector<Refusal> FilesystemChoices(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_CXX_CHECKS_H_
