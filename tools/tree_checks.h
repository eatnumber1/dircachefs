// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The completeness of //tools:tree_checks, the test_suite of every test that
// judges the whole tree. tools/BUILD.bazel says which tests those are (the
// criterion beside TREE_CHECKS) and a genquery lists them; this compares that
// list with the suite. Pure list work: the caller reads both lists.
#ifndef DCFS_TOOLS_TREE_CHECKS_H_
#define DCFS_TOOLS_TREE_CHECKS_H_

#include <string>
#include <vector>

namespace dcfs {

// One problem per label of `matching` (the tests that meet the criterion)
// that `suite` (the tests the suite names) lacks, one per label of `suite`
// that is not in `matching` (it was removed, renamed, or no longer reads the
// whole tree), and one per label `suite` names twice.
std::vector<std::string> CheckTreeChecksList(
    const std::vector<std::string> &matching,
    const std::vector<std::string> &suite);

}  // namespace dcfs

#endif  // DCFS_TOOLS_TREE_CHECKS_H_
