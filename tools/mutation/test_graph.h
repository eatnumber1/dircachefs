// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How a test reaches a library, from the build graph and never from names.
#ifndef DCFS_TOOLS_MUTATION_TEST_GRAPH_H_
#define DCFS_TOOLS_MUTATION_TEST_GRAPH_H_

#include <optional>
#include <string>
#include <string_view>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "tools/mutation/mutant_record.h"

namespace dcfs {

// The labels that each label depends on.
using LabelGraph =
    absl::btree_map<std::string, absl::btree_set<std::string>, std::less<>>;

// What `bazel query --output=graph --nograph:factored` prints.
LabelGraph ParseLabelGraph(std::string_view text);

// None if the test does not reach the library. `daemons` are the binaries of
// the finished daemon: a test that reaches the library through one of them
// alone has it as data of its image.
std::optional<TestKind> KindOfTest(const LabelGraph &graph,
                                   std::string_view test,
                                   std::string_view library,
                                   const absl::btree_set<std::string> &daemons);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_TEST_GRAPH_H_
