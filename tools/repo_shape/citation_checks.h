// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks of what our prose and our comments cite. Each returns what is
// wrong with the tree, and nothing if its rule holds.
#ifndef DCFS_TOOLS_REPO_SHAPE_CITATION_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_CITATION_CHECKS_H_

#include <vector>

#include "groundrules/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// The kernel is cited by a file and a symbol, never by a line nor by the path
// of somebody's copy, but for the lines that
// tools/repo_shape_kernel_citations.txt counts. A review or a report keeps its
// lines, as it is of one commit.
std::vector<Refusal> KernelCitationForm(const SourceTree &tree);

// A comment of the product's code that cites the kernel says what rests on it:
// `Pinned: Suite.Case` or `Read, not pinned: WHAT`, but for the comments that
// tools/repo_shape_kernel_pins.txt counts. Whether the case is there and runs
// is for //tools:kernel_pins_test to say.
std::vector<Refusal> KernelFactPins(const SourceTree &tree);

// This repository is cited by a file and a symbol, never by a line, but for the
// lines that tools/repo_shape_line_citations.txt counts. Not read: a review or
// a report, a generated page, what is under captures/ and what is under
// third_party/.
std::vector<Refusal> RepoLineCitations(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_CITATION_CHECKS_H_
