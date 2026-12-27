// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A git repository for the tests of this package.
#ifndef DCFS_TOOLS_MUTATION_TEST_REPOSITORY_H_
#define DCFS_TOOLS_MUTATION_TEST_REPOSITORY_H_

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"

namespace dcfs {

class TestRepository {
 public:
  // A new repository in the directory `name` of the test. It runs no
  // maintenance in the background, which could outlive the test.
  static absl::StatusOr<TestRepository> Create(std::string_view name);

  const std::string &path() const { return path_; }

  // Writes the files, by their paths in the repository, and commits every file.
  // Returns the commit.
  absl::StatusOr<std::string> Commit(
      const absl::btree_map<std::string, std::string> &files);

  // What git prints without the last line feed. The error is one of git.
  absl::StatusOr<std::string> Git(const std::vector<std::string> &arguments);

 private:
  explicit TestRepository(std::string path) : path_(std::move(path)) {}

  std::string path_;
};

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_TEST_REPOSITORY_H_
