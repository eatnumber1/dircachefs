// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/tree_checks.h"

#include <string>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/strings/str_cat.h"

namespace dcfs {

std::vector<std::string> CheckTreeChecksList(
    const std::vector<std::string> &matching,
    const std::vector<std::string> &suite) {
  std::vector<std::string> problems;
  absl::flat_hash_set<std::string> matched(matching.begin(), matching.end());
  absl::flat_hash_set<std::string> listed;
  for (const std::string &label : suite) {
    if (!listed.insert(label).second) {
      problems.push_back(
          absl::StrCat("TREE_CHECKS lists ", label, " twice: remove one"));
    } else if (!matched.contains(label)) {
      problems.push_back(absl::StrCat(
          "TREE_CHECKS lists ", label,
          ", which does not meet the criterion (it reads no genquery and no "
          "tree-wide filegroup, or is no test of the tree): remove it"));
    }
  }
  for (const std::string &label : matching) {
    if (!listed.contains(label)) {
      problems.push_back(
          absl::StrCat(label,
                       " judges the whole tree and is not in TREE_CHECKS "
                       "(tools/BUILD.bazel), so //tools:tree_checks "
                       "skips it: add it"));
    }
  }
  return problems;
}

}  // namespace dcfs
