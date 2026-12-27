// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/code_search.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "re2/re2.h"

namespace dcfs {

std::vector<CodeMatch> MatchesOf(std::string_view text, const RE2 &pattern) {
  std::vector<CodeMatch> matches;
  std::vector<std::string_view> groups(
      static_cast<size_t>(pattern.NumberOfCapturingGroups()) + 1);
  size_t from = 0;
  while (from < text.size() &&
         pattern.Match(text, from, text.size(), RE2::UNANCHORED, groups.data(),
                       static_cast<int>(groups.size()))) {
    std::string_view whole = groups.front();
    auto begin = static_cast<size_t>(whole.data() - text.data());
    CodeMatch match = {.begin = begin, .end = begin + whole.size(), .name = {}};
    for (size_t i = 1; i < groups.size() && match.name.empty(); ++i) {
      match.name = groups[i];
    }
    matches.push_back(match);
    from = match.end;
  }
  return matches;
}

int LineOf(std::string_view text, size_t offset) {
  return static_cast<int>(absl::c_count(text.substr(0, offset), '\n')) + 1;
}

std::string WithoutDirectives(std::string_view code) {
  static const absl::NoDestructor<RE2> kDirective(
      R"((?m)^[ \t]*#(?:[^\n]*\\\n)*[^\n]*)");
  std::string blanked(code);
  for (const CodeMatch &directive : MatchesOf(code, *kDirective)) {
    for (size_t at = directive.begin; at < directive.end; ++at) {
      if (blanked[at] != '\n') blanked[at] = ' ';
    }
  }
  return blanked;
}

}  // namespace dcfs
