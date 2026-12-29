// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks of the form of our text. Each returns what is wrong with the tree,
// and nothing if its rule holds.
#ifndef DCFS_TOOLS_REPO_SHAPE_TEXT_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_TEXT_CHECKS_H_

#include <vector>

#include "checks/source_tree.h"
#include "groundrules/refusal.h"

namespace dcfs {

// tools/approved_binaries.txt has a row, `path | approver and date | reason`,
// for each file that git holds for binary, and for no other.
std::vector<Refusal> ApprovedBinaries(const SourceTree &tree);

// Each relative link of AGENTS.md names a file.
std::vector<Refusal> AgentsMdLinks(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_TEXT_CHECKS_H_
