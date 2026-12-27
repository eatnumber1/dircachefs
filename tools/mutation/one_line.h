// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The texts of a mutant as a report quotes them.
#ifndef DCFS_TOOLS_MUTATION_ONE_LINE_H_
#define DCFS_TOOLS_MUTATION_ONE_LINE_H_

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

#include "tools/mutation/mutant_record.h"

namespace dcfs {

// The text with each run of whitespace made one space, cut to `limit` bytes.
std::string OneLine(std::string_view text, size_t limit);

// The tokens of `before` and of `after` that differ: both without the tokens
// that they begin with, and end with, alike.
std::pair<std::string, std::string> TokenDiff(MutantLanguage language,
                                              std::string_view before,
                                              std::string_view after);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_ONE_LINE_H_
