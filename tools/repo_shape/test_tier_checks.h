// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The check of the tier that each test declares.
#ifndef DCFS_TOOLS_REPO_SHAPE_TEST_TIER_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_TEST_TIER_CHECKS_H_

#include <vector>

#include "groundrules/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// Every test of a build file, and every named test of a .bzl file, gives its
// size and its timeout, but for the known ones that
// tools/repo_shape_test_tiers.txt counts. A test in a guest gives its size
// alone: test/qemu/guest_limits.bzl has its timeout. The text is read, as Bazel
// makes a missing timeout from the size.
//
// A macro that takes no size cannot be given one, so its own test is read in
// place of the calls of it. A call that passes `**kwargs` on is not read.
std::vector<Refusal> ExplicitTestTier(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_TEST_TIER_CHECKS_H_
