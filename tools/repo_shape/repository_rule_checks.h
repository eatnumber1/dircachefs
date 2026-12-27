// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The check of the repository rules that we define.
#ifndef DCFS_TOOLS_REPO_SHAPE_REPOSITORY_RULE_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_REPOSITORY_RULE_CHECKS_H_

#include <vector>

#include "groundrules/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// The implementation of each repository rule ends in `return
// rctx.repo_metadata(reproducible = True)` and has no other return, or a
// comment `# not reproducible: REASON` is directly above the rule.
std::vector<Refusal> RepositoryRulesReproducible(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_REPOSITORY_RULE_CHECKS_H_
