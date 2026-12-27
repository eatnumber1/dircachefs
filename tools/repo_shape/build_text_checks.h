// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks that look for a text in our build files. Each returns what is
// wrong with the tree, and nothing if its rule holds.
#ifndef DCFS_TOOLS_REPO_SHAPE_BUILD_TEXT_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_BUILD_TEXT_CHECKS_H_

#include <vector>

#include "groundrules/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// No build file names a repository or a package of Alpine: the guests and the
// tools are of Debian, and the kernels are ours.
std::vector<Refusal> NoAlpineLabels(const SourceTree &tree);

// Each C++ file of ours is read by //tools:approved_macros_test: the group
// all_cxx_sources of its package has a glob that reaches it, and the test reads
// the group. The known-bad inputs of the matchers are not.
std::vector<Refusal> ScanCoversCxx(const SourceTree &tree);

// A `#pragma clang diagnostic` or the like in our C and C++, and a `-w` or a
// `-Wno-X` in our build files and in .bazelrc, has a row of its own in
// tools/warning_suppressions.txt, and each row has its line. Code that is not
// ours needs none.
std::vector<Refusal> WarningSuppressions(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_BUILD_TEXT_CHECKS_H_
