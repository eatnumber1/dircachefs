// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What silences a style check has a reason beside it: a suppression in our
// sources, and a check that .clang-tidy denies.
#ifndef DCFS_TOOLS_STYLE_SUPPRESSIONS_H_
#define DCFS_TOOLS_STYLE_SUPPRESSIONS_H_

#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

// Whether `text`, less the punctuation of comments, has enough words to be a
// reason.
bool HasReason(std::string_view text);

// Every comment of `text`, the source `path`, that silences clang-tidy, for its
// own line, the next or a range, also one that only mentions the word for it
// (clang-tidy honours it), names its checks in parentheses and has a reason:
// after them, or in the comment directly above. A matcher of
// tools/style_matchers has none.
std::vector<std::string> SuppressionProblems(std::string_view path,
                                             std::string_view text);

// Every check that `config` (.clang-tidy) denies has a line
// `#   check: reason`, and none is a matcher.
std::vector<std::string> DenialProblems(std::string_view config);

}  // namespace dcfs

#endif  // DCFS_TOOLS_STYLE_SUPPRESSIONS_H_
