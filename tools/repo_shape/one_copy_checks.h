// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The repository has one copy of each library.
#ifndef DCFS_TOOLS_REPO_SHAPE_ONE_COPY_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_ONE_COPY_CHECKS_H_

#include <vector>

#include "groundrules/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// A library that is linked into or loaded by what we build has one provider.
// A provider is a pin, `kind:name`: a module, a repository, a runtime of the
// toolchain, or the Debian source package of one of its packages or a guest's.
// Its rows in tools/repo_shape_libraries.txt say what library it supplies, and
// whether that is linked or outside (a host tool, a guest's userland).
//
// tools/repo_shape_one_copy.txt has the libraries with more linked providers,
// each with the open row or plan step that removes the copy. Both lists only
// shrink. What the shipped binaries link (dcfs/shipped_deps.txt) is linked.
std::vector<Refusal> OneCopyOfEachLibrary(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_ONE_COPY_CHECKS_H_
