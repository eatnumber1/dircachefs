// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents_md.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "tools/rule_check.h"
#include "tools/rule_file.h"

namespace dcfs {
namespace {

constexpr size_t kColumns = 80;
constexpr size_t kMark = 1;  // the width of the mark of a list item

// The length of `text` up to its first space outside backticks and brackets.
size_t PieceLength(std::string_view text) {
  bool code = false;
  bool label = false;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == ' ' && !code && !label) return i;
    if (text[i] == '`') code = !code;
    if (!code && text[i] == '[') label = true;
    if (!code && text[i] == ']') label = false;
  }
  return text.size();
}

// `text` in lines of at most kColumns, those after the first indented as a
// list item's. No line ends inside a piece, nor after the mark of the item; a
// piece longer than a line makes a longer line.
std::string WrapItem(std::string_view text) {
  std::string wrapped;
  size_t column = 0;
  while (!text.empty()) {
    size_t length = PieceLength(text);
    if (column > kMark && column + 1 + length > kColumns) {
      absl::StrAppend(&wrapped, "\n  ");
      column = 2;
    } else if (column > 0) {
      absl::StrAppend(&wrapped, " ");
      ++column;
    }
    absl::StrAppend(&wrapped, text.substr(0, length));
    column += length;
    text.remove_prefix(length);
    absl::ConsumePrefix(&text, " ");
  }
  return wrapped;
}

absl::StatusOr<std::string> RuleItem(
    std::string_view path,
    const absl::btree_map<std::string, std::string> &files) {
  auto file = files.find(path);
  if (file == files.end()) {
    return InvalidArgumentErrorBuilder() << path << " is no rule file";
  }
  ASSIGN_OR_RETURN(RuleFile rule, ParseRuleFile(file->second),
                   _.SetPrepend() << path << ": ");
  auto title = rule.values.find("title");
  if (title == rule.values.end()) {
    return InvalidArgumentErrorBuilder() << path << " has no title";
  }
  return WrapItem(absl::StrCat("- [", title->second, "](", path,
                               "): ", absl::StrJoin(RuleSentences(rule), " ")));
}

}  // namespace

absl::StatusOr<std::string> AgentsPage(
    std::string_view template_text,
    const absl::btree_map<std::string, std::string> &files) {
  std::vector<std::string> lines;
  absl::btree_set<std::string> placed;
  for (std::string_view line : absl::StrSplit(template_text, '\n')) {
    std::string_view name = line;
    if (!absl::ConsumePrefix(&name, "<!-- rule: ") ||
        !absl::ConsumeSuffix(&name, " -->")) {
      lines.emplace_back(line);
      continue;
    }
    std::string path = absl::StrCat("docs/rules/", name, ".md");
    if (!placed.insert(path).second) {
      return InvalidArgumentErrorBuilder() << path << " stands twice";
    }
    ASSIGN_OR_RETURN(std::string item, RuleItem(path, files));
    lines.push_back(item);
  }
  return absl::StrJoin(lines, "\n");
}

}  // namespace dcfs
