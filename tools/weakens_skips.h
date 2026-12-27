// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The skip lists of the guest tests (followup F1520): the `expected_skips`,
// `expected_skips_by_fstype`, `expected_skips_by_kernel` and
// `expected_skips_asan` attributes of the targets in BUILD.bazel and .bzl
// files, each a dict from the name of a check to the reason it may skip. A
// commit that loosens one is a finding, waived by the commit's `Weakens:`
// trailer like any other loosened expectation. The rule is above the code that
// reads them (weakens_skips.cc) and is in each finding's message.
#ifndef DCFS_TOOLS_WEAKENS_SKIPS_H_
#define DCFS_TOOLS_WEAKENS_SKIPS_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "weakens/weakens.h"

namespace dcfs {

// Whether `path` is a BUILD.bazel or .bzl file, where a skip list may be.
bool IsSkipFile(std::string_view path);

// The loosenings a commit makes to the skip lists of a file (kLoosened
// findings), from its `old_contents` and `new_contents`: `name` is the
// target, the attribute and the check, `new_text` the check's reason, `rule`
// what it breaks.
std::vector<WeakensFinding> SkipFindings(const FileDiff &file);

// The number of skip lists in `contents` that the reader cannot read
// statically (a dict built by a comprehension, a variable or a call).
int UnreadableSkipLists(std::string_view contents);

// The check's reader of the skip lists.
class SkipJudge : public FileJudge {
 public:
  bool Reads(std::string_view path) const override;
  std::vector<WeakensFinding> Findings(
      const FileDiff &file,
      const absl::flat_hash_set<std::string> &added_targets) const override;
};

}  // namespace dcfs

#endif  // DCFS_TOOLS_WEAKENS_SKIPS_H_
