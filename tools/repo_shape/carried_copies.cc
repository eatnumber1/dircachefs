// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/carried_copies.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_split.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

std::vector<std::vector<std::string>> TableRows(const SourceTree &tree,
                                                std::string_view path) {
  std::vector<std::vector<std::string>> rows;
  for (std::string_view line : TextLines(tree.Text(path).value_or(""))) {
    line = absl::StripAsciiWhitespace(line);
    if (line.empty() || line.starts_with('#')) continue;
    std::vector<std::string> &row = rows.emplace_back();
    for (std::string_view field : absl::StrSplit(line, '|')) {
      row.emplace_back(absl::StripAsciiWhitespace(field));
    }
  }
  return rows;
}

absl::btree_set<std::string> UnmodifiedCopies(const SourceTree &tree) {
  absl::btree_set<std::string> copies;
  for (const std::vector<std::string> &row :
       TableRows(tree, "tools/carried_copies.txt")) {
    if (row.size() > 1 && row[1] == "unmodified") copies.insert(row[0]);
  }
  return copies;
}

}  // namespace dcfs
