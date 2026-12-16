// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The expectation files the test-weakening check reads (followup F1520): the
// budgets, the lists of tests allowed to fail, not run, be excluded or be
// slow, the counts of checks a suite must run, the needs of the guest tests,
// the needs UML provides, their kernel options, the sync-point golden and
// the transactions and commits of each FUSE request.
// A commit that loosens one is a finding, waived by the commit's `Weakens:`
// trailer like a deleted test; a tightening, a reordering or a comment is
// nothing. The rule per kind of file is above the code that reads it
// (weakens_lists.cc) and is in each finding's message; a line that does not
// have the shape of its file's kind is not read.
#ifndef DCFS_TOOLS_WEAKENS_LISTS_H_
#define DCFS_TOOLS_WEAKENS_LISTS_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "tools/weakens.h"

namespace dcfs::weakens {

// Whether `path` is an expectation file the check reads.
bool IsListFile(std::string_view path);

// The loosenings a commit makes to an expectation file (kLoosened findings),
// from its `old_contents` and `new_contents`: the budget, count, list or need
// each names in `name`, its lines in the texts, and the rule it breaks in
// `rule`. A row of the needs file for a label in `added_targets` (the targets
// the commit's BUILD files add) is no finding: the test ran in no
// environment before.
std::vector<Finding> ListFindings(
    const FileDiff &file,
    const absl::flat_hash_set<std::string> &added_targets);

}  // namespace dcfs::weakens

#endif  // DCFS_TOOLS_WEAKENS_LISTS_H_
