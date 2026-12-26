// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/rule_file.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"

namespace dcfs {
namespace {

constexpr std::string_view kOpening = "---\n";
constexpr std::string_view kClosing = "\n---\n";

constexpr std::array<std::string_view, 7> kListKeys = {
    "applies_to", "audience",  "exception_to", "mechanized",
    "slice",      "waits_for", "who"};

// The items of a list key's value: `[a, b]`, `none` or one item.
std::vector<std::string> ParseList(std::string_view value) {
  if (value == "none") return {};
  std::string_view items = value;
  if (!absl::ConsumePrefix(&items, "[") || !absl::ConsumeSuffix(&items, "]")) {
    return {std::string(value)};
  }
  std::vector<std::string> list;
  for (std::string_view item : absl::StrSplit(items, ',')) {
    item = absl::StripAsciiWhitespace(item);
    if (!item.empty()) list.emplace_back(item);
  }
  return list;
}

absl::Status ParseLine(std::string_view line, RuleFile &rule) {
  // A key may hold a colon, as long as no space follows it.
  size_t colon = line.find(": ");
  if (colon == std::string_view::npos) colon = line.find(':');
  std::string key(absl::StripAsciiWhitespace(line.substr(0, colon)));
  if (colon == std::string_view::npos || key.empty()) {
    return InvalidArgumentErrorBuilder() << "has a front matter line '" << line
                                         << "' that is not 'key: value'";
  }
  if (rule.values.contains(key) || rule.lists.contains(key)) {
    return InvalidArgumentErrorBuilder()
           << "has the front matter key " << key << " twice";
  }

  std::string_view value = absl::StripAsciiWhitespace(line.substr(colon + 1));
  if (std::ranges::find(kListKeys, key) != kListKeys.end()) {
    rule.lists.emplace(key, ParseList(value));
  } else {
    rule.values.emplace(key, value);
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<RuleFile> ParseRuleFile(std::string_view text) {
  // The closing line's newline may be the opening line's own: no keys.
  size_t end = text.find(kClosing, kOpening.size() - 1);
  if (!text.starts_with(kOpening) || end == std::string_view::npos) {
    return InvalidArgumentErrorBuilder() << "has no front matter";
  }

  RuleFile rule;
  std::string_view keys = text.substr(0, end);
  if (absl::ConsumePrefix(&keys, kOpening)) {
    for (std::string_view line : absl::StrSplit(keys, '\n')) {
      RETURN_IF_ERROR(ParseLine(line, rule));
    }
  }

  std::string_view body = text.substr(end + kClosing.size());
  absl::ConsumePrefix(&body, "\n");
  rule.body = std::string(body);
  return rule;
}

}  // namespace dcfs
