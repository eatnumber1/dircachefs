// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rule files and the pages made from them (tools/rules_gen.h), read from
// and written to a checkout.
#ifndef DCFS_TOOLS_RULE_TREE_H_
#define DCFS_TOOLS_RULE_TREE_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "tools/rules_gen.h"

namespace dcfs {

// The whole text of the file at `path`.
absl::StatusOr<std::string> ReadTextFile(std::string_view path);

// Makes the file at `path`, or replaces its text.
absl::Status WriteTextFile(std::string_view path, std::string_view text);

// Reads each .md file below docs/rules of the checkout `root`, and the guide
// pages that are there.
absl::StatusOr<FileTexts> ReadRuleTree(std::string_view root);

// Adds the shared rule files at `paths` to `files`.
absl::Status AddSharedRules(const std::vector<std::string> &paths,
                            FileTexts &files);

// Writes each page that is stale in `files`, the tree of `root`, and deletes
// each that nothing makes.
absl::Status WriteStaleRulePages(std::string_view root, const FileTexts &files);

}  // namespace dcfs

#endif  // DCFS_TOOLS_RULE_TREE_H_
