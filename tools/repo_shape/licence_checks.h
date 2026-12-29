// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks of whose code a file is and of what licence it is under. Each
// returns what is wrong with the tree, and nothing if its rule holds.
#ifndef DCFS_TOOLS_REPO_SHAPE_LICENCE_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_LICENCE_CHECKS_H_

#include <vector>

#include "checks/source_tree.h"
#include "groundrules/refusal.h"

namespace dcfs {

// Each row of tools/carried_copies.txt is well formed and of a file that is
// there, and an unmodified copy has the hash of its upstream. The C files under
// tools/ and test/qemu/, and the C and C++ files under third_party/, have a row
// each.
std::vector<Refusal> CarriedCopies(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_LICENCE_CHECKS_H_
