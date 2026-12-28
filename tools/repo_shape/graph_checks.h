// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks that hold the files of the tree against the build graph of the
// tests, //tools:test_graph.
#ifndef DCFS_TOOLS_REPO_SHAPE_GRAPH_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_GRAPH_CHECKS_H_

#include <string>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "groundrules/refusal.h"
#include "tools/guest_test_graph.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// The rules that the tests reach, by label.
using TestGraph = absl::btree_map<std::string, GuestRule>;

// No source of a cc_library both defines `main` and names a flag: a flag may
// stand in the main file of a program only. A library with a main and no flag
// is allowed, as gtest_main is.
std::vector<Refusal> LibraryDefinesMain(const SourceTree &tree,
                                        const TestGraph &graph);

// No test that runs on the host links dcfs/main.cc, which mounts a FUSE file
// system: that needs root and the kernel. A binary in the `data` of a test is
// not linked. A system call that lacks a privilege fails visibly, so the
// wrappers of system calls may be linked.
std::vector<Refusal> HostTestsKernelLayer(const TestGraph &graph);

// Each check that a rule file names as `mechanized` is there: `//pkg:target` is
// a test of `graph` or a build check of bedrock (tools/rules_gen.h),
// `repo_shape:NAME` one of `checks`, and `style_matcher:NAME` a file of
// tools/style_matchers, which is bedrock's: `tree` has to have its files too.
// Whether the check covers the whole rule is not seen.
std::vector<Refusal> MechanizedLabels(
    const SourceTree &tree, const TestGraph &graph,
    const absl::btree_set<std::string> &checks);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_GRAPH_CHECKS_H_
