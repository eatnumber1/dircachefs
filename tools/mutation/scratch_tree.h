// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The copy of the tree in which the mutants are written.
#ifndef DCFS_TOOLS_MUTATION_SCRATCH_TREE_H_
#define DCFS_TOOLS_MUTATION_SCRATCH_TREE_H_

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/program_host.h"

namespace dcfs {

class ScratchTree {
 public:
  // A new directory in `parent`. It stays until Remove.
  static absl::StatusOr<ScratchTree> Create(const std::string &parent);

  // The files of the checkout that git has or does not ignore, and its
  // user.bazelrc.
  absl::Status CopyFrom(ProgramHost &host, const std::string &workspace);

  std::string source() const { return root_ + "/src"; }
  std::string output_base() const { return root_ + "/base"; }

  // Writes the mutants, which do not overlap, into their files.
  absl::Status Write(std::span<const PlannedMutant> mutants);
  // Undoes Write.
  absl::Status Restore();

  // Deletes the directory, with what Bazel left read-only in it.
  absl::Status Remove(ProgramHost &host);

 private:
  explicit ScratchTree(std::string root) : root_(std::move(root)) {}

  std::string root_;
  absl::btree_map<std::string, std::string> originals_;
};

// The entries of the Bazel disk cache in the directory.
absl::StatusOr<absl::btree_set<std::string>> DiskCacheEntries(
    std::string_view directory);

// Deletes the entries that are not in `keep`: those that the mutant that has
// just ended built, for which nothing asks again.
absl::Status TrimDiskCacheTo(std::string_view directory,
                             const absl::btree_set<std::string> &keep);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_SCRATCH_TREE_H_
