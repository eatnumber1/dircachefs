// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The check of what we add to the Linux Test Project, in third_party/ltp.
#ifndef DCFS_TOOLS_REPO_SHAPE_LTP_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_LTP_CHECKS_H_

#include <vector>

#include "groundrules/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// The build file that we lay over the Linux Test Project has lines of 80
// columns at most. Its configure step copies the pkg-config that it runs from
// its tools, and that is a cc_binary of ours. And the README says of fcntl15
// what fcntl15.c asserts. A file that is not there, or does not parse, is a
// problem.
std::vector<Refusal> LtpOverlay(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_LTP_CHECKS_H_
