// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks that look for a text in our build files. Each returns what is
// wrong with the tree, and nothing if its rule holds.
#ifndef DCFS_TOOLS_REPO_SHAPE_BUILD_TEXT_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_BUILD_TEXT_CHECKS_H_

#include <vector>

#include "checks/source_tree.h"
#include "groundrules/refusal.h"

namespace dcfs {

// No build file names a repository or a package of Alpine: the guests and the
// tools are of Debian, and the kernels are ours.
std::vector<Refusal> NoAlpineLabels(const SourceTree &tree);

// Every BUILD.bazel and .bzl file loads cc_test, qemu_cc_test, wrapped_cc_test
// and wrapped_qemu_cc_test through //test/qemu's macros (so the
// descriptor-leak census is linked), outside the macro files themselves and
// non-gtest separate-module exceptions.
std::vector<Refusal> TestMacrosLinkCensus(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_BUILD_TEXT_CHECKS_H_
