// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The public functions, types and macros of our headers, and the search for
// one that does what is wanted.
#ifndef DCFS_TOOLS_HELPERS_HELPER_H_
#define DCFS_TOOLS_HELPERS_HELPER_H_

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

// A declaration in a header.
struct Helper {
  // As an #include names it.
  std::string header;
  int line = 0;
  // With its namespaces and classes.
  std::string name;
  // The declaration without a body, on one line.
  std::string signature;
  // The first sentence of its comment, or empty.
  std::string summary;
  // The Bazel target to depend on.
  std::string target;
};

// The helpers as text, one a line, and one of those lines back.
std::string FormatHelpers(std::span<const Helper> helpers);
absl::StatusOr<Helper> ParseHelper(std::string_view line);

// The words of `text` in lower case and without their endings, so that
// "ReadFiles", "read_file" and "reading a file" share two. A capital letter
// begins a word.
std::vector<std::string> SearchWords(std::string_view text);

// The helpers that have words of `query`, at most `most`, the best first. A
// word counts more the fewer helpers have it, and more in the name than in the
// summary, and there more than in the rest; an article or a
// conjunction counts for nothing.
std::vector<Helper> FindHelpers(std::span<const Helper> helpers,
                                std::string_view query, size_t most);

// What the command `helpers` prints for its arguments, given the lines of its
// catalogue:
//
//   search TEXT...  the helpers that fit the text best
//   header PATH     every helper of a header, in the order of their lines
absl::StatusOr<std::string> AnswerHelpers(
    std::span<const std::string_view> catalogue,
    std::span<const std::string> args);

}  // namespace dcfs

#endif  // DCFS_TOOLS_HELPERS_HELPER_H_
