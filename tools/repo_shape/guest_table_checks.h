// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks of the tables that size the guest tests. Each returns what is
// wrong with the tree, and nothing if its rule holds.
#ifndef DCFS_TOOLS_REPO_SHAPE_GUEST_TABLE_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_GUEST_TABLE_CHECKS_H_

#include <vector>

#include "groundrules/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// XFSTESTS_SLOW_SHARDS of test/qemu/BUILD.bazel has a shard for each two of the
// slow tests of a file system, so that one that times out strands no more than
// one other.
std::vector<Refusal> XfstestsSlowShards(const SourceTree &tree);

// In test/qemu/guest_limits.bzl, the class of each row of GUEST_LIMITS gives
// the guest twice its longest run, and UNMEASURED holds the labels of
// test/qemu/guest_limits_unmeasured.txt, which only shrinks.
std::vector<Refusal> GuestLimitTable(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_GUEST_TABLE_CHECKS_H_
