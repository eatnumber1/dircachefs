// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Searches in the text of C and C++ that tools/style/cxx_text.h has blanked,
// whose offsets are those of the source.
#ifndef DCFS_TOOLS_REPO_SHAPE_CODE_SEARCH_H_
#define DCFS_TOOLS_REPO_SHAPE_CODE_SEARCH_H_

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "re2/re2.h"

namespace dcfs {

struct CodeMatch {
  size_t begin = 0;
  size_t end = 0;
  // What the first group that took part in the match holds, or empty.
  std::string_view name;
};

// The matches of `pattern` in `text`, none of which overlap. Unlike
// RE2::FindAndConsume, a `^` or `\b` sees the text before it.
std::vector<CodeMatch> MatchesOf(std::string_view text, const RE2 &pattern);

// The number, from 1, of the line of `text` that `offset` is on.
int LineOf(std::string_view text, size_t offset);

// `code` (CodeText's) with the preprocessor's directives blanked, their
// continued lines too.
std::string WithoutDirectives(std::string_view code);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_CODE_SEARCH_H_
