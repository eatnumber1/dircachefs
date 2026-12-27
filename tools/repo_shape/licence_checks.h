// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks of whose code a file is and of what licence it is under. Each
// returns what is wrong with the tree, and nothing if its rule holds.
#ifndef DCFS_TOOLS_REPO_SHAPE_LICENCE_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_LICENCE_CHECKS_H_

#include <vector>

#include "groundrules/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// Each source names its licence on its first line, or on the second after a
// shebang, and tools/licenses_allowed.txt has it. A file that is not under
// PolyForm-Noncommercial-1.0.0, as ours are, is in tools/third_party_files.txt
// with the same licence, and as test-only if a part of that is a GPL or an
// LGPL. An unmodified copy has whatever header its upstream gave it.
std::vector<Refusal> SpdxLicenses(const SourceTree &tree);

// Each row of tools/carried_copies.txt is well formed and of a file that is
// there, and an unmodified copy has the hash of its upstream. The C files under
// tools/ and test/qemu/, and the C and C++ files under third_party/, have a row
// each.
std::vector<Refusal> CarriedCopies(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_LICENCE_CHECKS_H_
