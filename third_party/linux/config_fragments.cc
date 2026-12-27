// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "third_party/linux/config_fragments.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

// Judges `line` alone, but for whether the config holds it: the option it sets
// or unsets goes to `option`, and what is wrong with it is returned.
std::string ParseLine(std::string_view line, std::string &option) {
  static const absl::NoDestructor<RE2> kUnset("# (CONFIG_.*) is not set");
  static const absl::NoDestructor<RE2> kSet("(CONFIG_[^=]*)=.*");
  // Close to a line that unsets an option, which Kconfig takes for a comment.
  static const absl::NoDestructor<RE2> kNearlyUnset(R"(#\s*CONFIG_.*)");
  if (RE2::FullMatch(line, *kUnset, &option) ||
      RE2::FullMatch(line, *kSet, &option)) {
    return "";
  }
  if (RE2::FullMatch(line, *kNearlyUnset)) {
    return absl::StrCat("malformed, want exactly '# CONFIG_NAME is not set': ",
                        line);
  }
  if (line.empty() || line.starts_with('#')) return "";
  return absl::StrCat("not an option line: ", line);
}

// The options that the fragments set or unset, with the name of a fragment for
// each time.
using Setters = absl::btree_map<std::string, std::vector<std::string>>;

// Adds what is wrong with `fragment` alone to `problems`, for a config of the
// lines `held`.
void JudgeFragment(const ConfigFragment &fragment,
                   const absl::flat_hash_set<std::string_view> &held,
                   Setters &setters, std::vector<std::string> &problems) {
  if (!fragment.text.empty() && !fragment.text.ends_with('\n')) {
    problems.push_back(
        absl::StrCat(fragment.name, " does not end in a newline"));
  }
  for (std::string_view line : absl::StrSplit(fragment.text, '\n')) {
    std::string option;
    std::string malformed = ParseLine(line, option);
    if (!malformed.empty()) {
      problems.push_back(absl::StrCat(fragment.name, ": ", malformed));
    }
    if (option.empty()) continue;
    setters[option].push_back(fragment.name);
    if (!held.contains(line)) {
      problems.push_back(absl::StrCat(
          fragment.name, ": \"", line,
          "\" is not in the config: Kconfig dropped or changed it (an option "
          "that does not exist or has unmet dependencies has no \"is not "
          "set\" line: drop the line)"));
    }
  }
}

}  // namespace

std::vector<std::string> FragmentProblems(
    std::string_view config, std::span<const ConfigFragment> fragments) {
  absl::flat_hash_set<std::string_view> held = absl::StrSplit(config, '\n');
  std::vector<std::string> problems;
  Setters setters;
  for (const ConfigFragment &fragment : fragments) {
    JudgeFragment(fragment, held, setters, problems);
  }
  for (const auto &[option, names] : setters) {
    if (names.size() > 1) {
      problems.push_back(absl::StrCat(
          option, " is set more than once: ", absl::StrJoin(names, " ")));
    }
  }
  return problems;
}

}  // namespace dcfs
