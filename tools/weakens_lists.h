// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The expectation files the test-weakening check reads (followup F1520):
// budgets, lists of tests allowed to fail, not run, be excluded or be slow,
// counts of checks, needs, kernel options, the sync-point golden, the
// transactions of each FUSE request and the expected numbers of the
// deterministic guests. A commit that loosens one is a finding, waived by the
// commit's `Weakens:` trailer; a tightening or a comment is nothing. The rule
// per kind is above the code that reads it (weakens_lists.cc).
#ifndef DCFS_TOOLS_WEAKENS_LISTS_H_
#define DCFS_TOOLS_WEAKENS_LISTS_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "weakens/weakens.h"

namespace dcfs {

// Whether `path` is an expectation file the check reads.
bool IsListFile(std::string_view path);

// The loosenings a commit makes to an expectation file (kLoosened findings),
// from its `old_contents` and `new_contents`: the budget, count, list or need
// each names in `name`, its lines in the texts, and the rule it breaks in
// `rule`. A row of the needs file for a label in `added_targets` (the targets
// the commit's BUILD files add) is no finding: the test ran in no
// environment before.
std::vector<WeakensFinding> ListFindings(
    const FileDiff &file,
    const absl::flat_hash_set<std::string> &added_targets);

// The check's reader of the expectation files.
class ListJudge : public FileJudge {
 public:
  bool Reads(std::string_view path) const override;
  std::vector<WeakensFinding> Findings(
      const FileDiff &file,
      const absl::flat_hash_set<std::string> &added_targets) const override;
};

}  // namespace dcfs

#endif  // DCFS_TOOLS_WEAKENS_LISTS_H_
