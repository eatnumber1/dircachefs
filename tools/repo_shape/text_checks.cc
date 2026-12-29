// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/text_checks.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/strings/str_cat.h"
#include "checks/markdown_text.h"
#include "checks/source_tree.h"
#include "groundrules/refusal.h"
#include "tools/repo_shape/carried_copies.h"

namespace dcfs {
namespace {

constexpr Literal kApprovedBinaries = "tools/approved_binaries.txt";
}  // namespace

std::vector<Refusal> ApprovedBinaries(const SourceTree &tree) {
  constexpr Rule kNoBlobs("docs/rules/style/no-binary-blobs.md");
  constexpr size_t kFields = 3;
  std::vector<Refusal> refusals;
  absl::btree_set<std::string> listed;
  for (const std::vector<std::string> &row :
       TableRows(tree, kApprovedBinaries.view())) {
    const std::string &path = row.front();
    listed.insert(path);
    if (row.size() < kFields ||
        std::any_of(row.begin(), row.begin() + kFields,
                    [](const std::string &field) { return field.empty(); })) {
      refusals.emplace_back(
          Phrase::About(path, "has a row in ", kApprovedBinaries.view(),
                        " without three non-empty fields (path | approver and "
                        "date | reason)"),
          Phrase("write all three fields of its row"), kNoBlobs);
    }
    if (!tree.binaries().contains(path)) {
      refusals.emplace_back(
          Phrase::About(path, "is listed in ", kApprovedBinaries.view(),
                        " but is not a tracked binary file"),
          Phrase("remove its row"), kNoBlobs);
    }
  }
  for (const std::string &path : tree.binaries()) {
    if (listed.contains(path)) continue;
    refusals.emplace_back(
        Phrase::About(path,
                      "is a binary file (git: i/-text) and is not "
                      "listed in ",
                      kApprovedBinaries.view()),
        Phrase("remove it and add the artifact as a pinned Bazel external "
               "(sha256-checked), or ask russ to approve it and list it"),
        kNoBlobs);
  }
  return refusals;
}

std::vector<Refusal> AgentsMdLinks(const SourceTree &tree) {
  constexpr Literal kAgents("AGENTS.md");
  std::vector<Refusal> refusals;
  for (const MarkdownLink &link :
       MarkdownLinks(tree.Text(kAgents.view()).value_or(""))) {
    std::optional<std::string> path = LinkedPath(kAgents.view(), link.target);
    if (!path.has_value() || tree.IsFile(*path)) continue;
    refusals.emplace_back(
        Phrase::About(absl::StrCat(kAgents.view(), ":", link.line), "links ",
                      *path, ", which does not exist"),
        Phrase("link the file's new path, or drop the link"),
        Rule("docs/rules/_agents.md"));
  }
  return refusals;
}

}  // namespace dcfs
