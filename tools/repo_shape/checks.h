// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks of the shape of the repository, by name. A rule file names the one
// that enforces it as `mechanized: repo_shape:NAME`.
#ifndef DCFS_TOOLS_REPO_SHAPE_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_CHECKS_H_

#include <string_view>
#include <vector>

#include "groundrules/refusal.h"
#include "tools/repo_shape/graph_checks.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

struct CheckResult {
  std::string_view name;
  std::vector<Refusal> refusals;
};

// Runs the checks that read the files that //tools:all_files_manifest declares.
std::vector<CheckResult> DeclaredFileChecks(const SourceTree &tree);

// Runs the checks that read every file git tracks, the captures of
// docs/plan/notes among them, which the declared files leave out.
std::vector<CheckResult> EveryFileChecks(const SourceTree &tree);

// Runs the checks that also read //tools:test_graph.
std::vector<CheckResult> TestGraphChecks(const SourceTree &tree,
                                         const TestGraph &graph);

// Runs the checks that read `shipped`, the sources of the shipped binaries and
// of the libraries in them.
std::vector<CheckResult> ShippedSourceChecks(const SourceTree &tree,
                                             const SourceTree &shipped);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_CHECKS_H_
