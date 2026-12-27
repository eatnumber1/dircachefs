// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/source_tree.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/types/span.h"
#include "simdjson.h"
#include "tools/rule_tree.h"

namespace dcfs {

SourceTree::SourceTree(Files files, absl::btree_set<std::string> binaries)
    : files_(std::move(files)), binaries_(std::move(binaries)) {}

bool SourceTree::IsFile(std::string_view path) const {
  return files_.contains(path);
}

bool SourceTree::IsDirectory(std::string_view path) const {
  std::string prefix = absl::StrCat(path, "/");
  auto it = files_.lower_bound(prefix);
  return it != files_.end() && it->first.starts_with(prefix);
}

std::optional<std::string_view> SourceTree::Text(std::string_view path) const {
  auto it = files_.find(path);
  if (it == files_.end()) return std::nullopt;
  const std::optional<std::string> &text = it->second;
  if (!text.has_value() || !simdjson::validate_utf8(*text)) return std::nullopt;
  return *text;
}

absl::StatusOr<SourceTree> ReadSourceTree(
    std::string_view root, const std::vector<std::string> &paths) {
  SourceTree::Files files;
  for (const std::string &path : paths) {
    absl::StatusOr<std::string> text =
        ReadTextFile(absl::StrCat(root, "/", path));
    if (absl::IsNotFound(text.status())) {
      files[path] = std::nullopt;
      continue;
    }
    RETURN_IF_ERROR(text.status());
    files[path] = *std::move(text);
  }
  return SourceTree(std::move(files));
}

std::vector<SourceFile> FilesOf(
    const SourceTree &tree, absl::FunctionRef<bool(std::string_view)> is_read) {
  std::vector<SourceFile> files;
  for (const auto &[path, text] : tree.files()) {
    if (text.has_value() && is_read(path)) {
      files.push_back({.path = path, .text = *text});
    }
  }
  return files;
}

std::vector<std::string_view> TextLines(std::string_view text) {
  if (text.empty()) return {};
  std::vector<std::string_view> lines = absl::StrSplit(text, '\n');
  if (lines.back().empty()) lines.pop_back();
  return lines;
}

bool IsBelowOneOf(std::string_view path,
                  absl::Span<const std::string_view> tops) {
  return absl::c_any_of(
      tops, [path](std::string_view top) { return path.starts_with(top); });
}

bool IsCxxFile(std::string_view path) {
  return path.ends_with(".cc") || path.ends_with(".h");
}

std::string_view BaseName(std::string_view path) {
  return path.substr(path.rfind('/') + 1);
}

std::string BuildFileOf(std::string_view package) {
  return package.empty() ? "BUILD.bazel"
                         : absl::StrCat(package, "/BUILD.bazel");
}

std::optional<std::string_view> NearestPackage(const SourceTree &tree,
                                               std::string_view path) {
  while (!path.empty()) {
    size_t slash = path.rfind('/');
    path = path.substr(0, slash == std::string_view::npos ? 0 : slash);
    if (tree.IsFile(BuildFileOf(path))) return path;
  }
  return std::nullopt;
}

SourceTree WithoutNestedModules(const SourceTree &tree) {
  std::vector<std::string_view> modules;
  for (const auto &[path, text] : tree.files()) {
    std::string_view directory = path;
    if (absl::ConsumeSuffix(&directory, "/MODULE.bazel")) {
      modules.push_back(std::string_view(path).substr(0, directory.size() + 1));
    }
  }
  SourceTree::Files files = tree.files();
  absl::erase_if(files, [&modules](const auto &file) {
    return IsBelowOneOf(file.first, modules);
  });
  absl::btree_set<std::string> binaries = tree.binaries();
  absl::erase_if(binaries, [&modules](std::string_view path) {
    return IsBelowOneOf(path, modules);
  });
  return SourceTree(std::move(files), std::move(binaries));
}

}  // namespace dcfs
