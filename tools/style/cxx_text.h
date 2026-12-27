// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// C++ source text read without a compiler: which of it is code.
#ifndef DCFS_TOOLS_STYLE_CXX_TEXT_H_
#define DCFS_TOOLS_STYLE_CXX_TEXT_H_

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

// `text` with every comment and every string and character literal (raw
// strings too) blanked and the newlines kept, so that a brace, a parenthesis
// or a name found in it is code, at its offset in `text`.
std::string CodeText(std::string_view text);

// `text` with every comment blanked and the newlines and the literals kept.
std::string WithoutComments(std::string_view text);

struct CxxComment {
  int line = 0;  // the first line, from 1
  std::string text;
};

// The comments of `text`, in order. What looks like one in a literal is not.
std::vector<CxxComment> CxxComments(std::string_view text);

// The offset of the `closer` that closes the `opener` at `start` in `code`
// (CodeText's).
std::optional<size_t> ClosingOffset(std::string_view code, size_t start,
                                    char opener, char closer);

}  // namespace dcfs

#endif  // DCFS_TOOLS_STYLE_CXX_TEXT_H_
