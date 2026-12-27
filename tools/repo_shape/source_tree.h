// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The files of the repository, as the shape checks read them.
#ifndef DCFS_TOOLS_REPO_SHAPE_SOURCE_TREE_H_
#define DCFS_TOOLS_REPO_SHAPE_SOURCE_TREE_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "absl/types/span.h"

namespace dcfs {

class SourceTree {
 public:
  // The text of each file by its path from the root of the tree, or nullopt
  // for a file that a check may name and not read.
  using Files = absl::btree_map<std::string, std::optional<std::string>>;

  // `binaries` names the files that git holds for binary.
  explicit SourceTree(Files files, absl::btree_set<std::string> binaries = {});

  const Files &files() const { return files_; }
  const absl::btree_set<std::string> &binaries() const { return binaries_; }

  bool IsFile(std::string_view path) const;

  // Whether a file lies below `path`.
  bool IsDirectory(std::string_view path) const;

  // The text of `path`, or nullopt if the tree does not have the file, or does
  // not have its text, or the file is not UTF-8.
  std::optional<std::string_view> Text(std::string_view path) const;

 private:
  Files files_;
  absl::btree_set<std::string> binaries_;
};

// Reads the files that `paths` names below the directory `root`. A path whose
// file is not there has no text.
absl::StatusOr<SourceTree> ReadSourceTree(
    std::string_view root, const std::vector<std::string> &paths);

// A file whose text a check reads. The text is the tree's.
struct SourceFile {
  std::string path;
  std::string_view text;
};

// The files of `tree` that have a text, UTF-8 or not, and that `is_read` says
// to read.
std::vector<SourceFile> FilesOf(
    const SourceTree &tree, absl::FunctionRef<bool(std::string_view)> is_read);

// The lines of `text`, without the empty one after the last newline.
std::vector<std::string_view> TextLines(std::string_view text);

// Whether `path` begins with one of `tops`, such as "dcfs/".
bool IsBelowOneOf(std::string_view path,
                  absl::Span<const std::string_view> tops);

// Whether `path` ends in .cc or .h.
bool IsCxxFile(std::string_view path);

// The last component of `path`.
std::string_view BaseName(std::string_view path);

// The path of the BUILD.bazel of `package`, a directory or empty for the root.
std::string BuildFileOf(std::string_view package);

// The package that `path` is in: the directory of the nearest BUILD.bazel at it
// or above it, which is empty for the root.
std::optional<std::string_view> NearestPackage(const SourceTree &tree,
                                               std::string_view path);

// `tree` without the files of the Bazel modules below its root: a directory
// that has a MODULE.bazel, and all below it.
SourceTree WithoutNestedModules(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_SOURCE_TREE_H_
