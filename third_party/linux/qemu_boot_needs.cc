// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "third_party/linux/qemu_boot_needs.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"

namespace dcfs {
namespace {

constexpr std::string_view kNeedPrefix = "QEMU-BOOT-NEED-";
// What follows the need in a line: " [", the result, and "]".
constexpr std::string_view kResultOpen = " [";
constexpr std::string_view kResultClose = "]";

// The needs of the `need | why` rows of `provides`.
absl::btree_set<std::string> ProvidedNeeds(std::string_view provides) {
  absl::btree_set<std::string> needs;
  for (std::string_view line : absl::StrSplit(provides, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (line.empty() || line.starts_with('#')) continue;
    needs.insert(std::string(
        absl::StripAsciiWhitespace(line.substr(0, line.find('|')))));
  }
  return needs;
}

// The checks of `output`: need (lower case) to what the guest printed in the
// brackets after it. A line that does not parse, and a need with a second
// line, are problems (`problems`): the first of two lines must not hide.
absl::btree_map<std::string, std::string> Checks(
    std::string_view output, std::vector<std::string> &problems) {
  absl::btree_map<std::string, std::string> checks;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    line = absl::StripTrailingAsciiWhitespace(line);
    std::string_view whole = line;
    if (!absl::ConsumePrefix(&line, kNeedPrefix)) continue;
    size_t open = line.find(kResultOpen);
    if (open == std::string_view::npos || open == 0 ||
        !absl::ConsumeSuffix(&line, kResultClose)) {
      problems.push_back(absl::StrCat("a need line does not parse: ", whole));
      continue;
    }
    std::string need = absl::AsciiStrToLower(line.substr(0, open));
    line.remove_prefix(open + kResultOpen.size());
    if (!checks.emplace(need, std::string(line)).second) {
      problems.push_back(absl::StrCat("need ", need, " has two lines"));
    }
  }
  return checks;
}

}  // namespace

std::vector<std::string> NeedProblems(
    std::string_view output, std::string_view provides,
    std::span<const std::string_view> exempt) {
  std::vector<std::string> problems;
  absl::btree_set<std::string> provided = ProvidedNeeds(provides);
  absl::btree_set<std::string> skipped(exempt.begin(), exempt.end());
  absl::btree_map<std::string, std::string> checks = Checks(output, problems);
  for (const auto &[need, result] : checks) {
    if (!provided.contains(need) || skipped.contains(need)) {
      problems.push_back(
          absl::StrCat("need ", need,
                       " has a check in the guest but is not "
                       "expected: it is ",
                       provided.contains(need) ? "exempt" : "not provided"));
    } else if (result != "works") {
      problems.push_back(
          absl::StrCat("need ", need, " does not work: ", result));
    }
  }
  for (const std::string &need : provided) {
    if (!checks.contains(need) && !skipped.contains(need)) {
      problems.push_back(
          absl::StrCat("need ", need,
                       " is provided and has neither a check nor an "
                       "exemption"));
    }
  }
  return problems;
}

}  // namespace dcfs
