// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// For the unit test of a tool that refuses with tools/refusal.h: the texts
// of its refusals, and a test failure for each one that cites a file that is
// not in the test's runfiles.
#ifndef DCFS_TOOLS_REFUSAL_TESTONLY_H_
#define DCFS_TOOLS_REFUSAL_TESTONLY_H_

#include <string>
#include <vector>

#include "tools/refusal.h"

namespace dcfs {

// The texts of `refusals`. Each rule they cite must be a file of the tree
// the test names in its `data`: a refusal that cites a file that is gone, or
// was never there, fails the test that makes it.
std::vector<std::string> TextsOfRealRules(const std::vector<Refusal> &refusals);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REFUSAL_TESTONLY_H_
