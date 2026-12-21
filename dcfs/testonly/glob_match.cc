// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/glob_match.h"

#include <cstddef>
#include <string_view>

namespace dcfs {

// Iterative (misc-no-recursion): a literal or ? consumes one character, a *
// is remembered with where its match started, and on a mismatch the match of
// the last * is backed up by one character; the pattern must end in *s to
// match a consumed name.
bool GlobMatches(std::string_view pattern, std::string_view name) {
  size_t at = 0;                         // in the pattern
  size_t from = 0;                       // in the name
  size_t star = std::string_view::npos;  // the last `*` of the pattern
  size_t resume = 0;                     // where the name goes on after it
  while (from < name.size()) {
    if (at < pattern.size() && pattern[at] == '*') {
      star = at++;
      resume = from;
    } else if (at < pattern.size() &&
               (pattern[at] == '?' || pattern[at] == name[from])) {
      ++at;
      ++from;
    } else if (star != std::string_view::npos) {
      at = star + 1;
      from = ++resume;
    } else {
      return false;
    }
  }
  return pattern.find_first_not_of('*', at) == std::string_view::npos;
}

}  // namespace dcfs
