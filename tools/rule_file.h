// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reads a rule file, docs/rules/<topic>/<name>.md: its front matter, then its
// text. tools/rules_gen.py says what each key means.
#ifndef DCFS_TOOLS_RULE_FILE_H_
#define DCFS_TOOLS_RULE_FILE_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"

namespace dcfs {

struct RuleFile {
  // The keys that hold one value.
  absl::btree_map<std::string, std::string> values;
  // The keys that hold a list, such as `audience`; `none` is the empty list.
  absl::btree_map<std::string, std::vector<std::string>> lists;
  // The text after the front matter, without the blank line between them.
  std::string body;
};

// Reads `text`, the whole of a rule file. An error is InvalidArgument and says
// what is wrong with the file, to follow its path: "has no front matter".
absl::StatusOr<RuleFile> ParseRuleFile(std::string_view text);

}  // namespace dcfs

#endif  // DCFS_TOOLS_RULE_FILE_H_
