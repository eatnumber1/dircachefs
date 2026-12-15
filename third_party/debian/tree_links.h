// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Makes an unpacked Debian tree one a Bazel tree artifact accepts.
//
// Bazel validates a tree artifact against the real file system, not against
// the tree: an absolute symlink is judged by what the executor's own root has
// at that path, a dangling or escaping one is an error, and a remote executor
// does not keep an empty directory (docs/plan/notes/F1338-guest-distro/
// s0-m1-m7-2026-12-15.md, 2.3). So an absolute symlink whose target is in the
// tree becomes a relative one, a symlink whose target is not in the tree is
// removed, and so is every empty directory (a link to one is then dropped).
#ifndef DCFS_THIRD_PARTY_DEBIAN_TREE_LINKS_H_
#define DCFS_THIRD_PARTY_DEBIAN_TREE_LINKS_H_

#include <filesystem>
#include <string>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs::debian {

// What NormaliseTree changed, as lines for a report.
struct TreeReport {
  // "/path: old target -> new target"
  std::vector<std::string> rewritten;
  // "/path -> target (why)"
  std::vector<std::string> dropped;
  int pruned_directories = 0;
};

// Normalises the tree at `root` in place. Dropping a link can leave another
// dangling, or a directory empty, so it repeats until nothing is dropped.
absl::StatusOr<TreeReport> NormaliseTree(const std::filesystem::path &root);

// The report as text: a count of pruned directories, then each rewrite and
// each drop, sorted, so a package bump that changes any of them shows in a
// diff.
std::string FormatReport(const TreeReport &report);

}  // namespace dcfs::debian

#endif  // DCFS_THIRD_PARTY_DEBIAN_TREE_LINKS_H_
