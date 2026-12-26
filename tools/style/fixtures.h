// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The known-bad and known-good fixtures of the matchers and of .clang-tidy, in
// tools/style_matchers.
#ifndef DCFS_TOOLS_STYLE_FIXTURES_H_
#define DCFS_TOOLS_STYLE_FIXTURES_H_

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "tools/style/tidy_output.h"

namespace dcfs {

// What a line that ends in `// HIT` or `// HIT <check>` marks: the check, or
// the empty string for the rule of its file.
std::optional<std::string> MarkedHit(std::string_view line);

// What `findings` have wrong of `fixtures` (text by path). <rule>_bad.cc has
// exactly its marked reports of that rule, and so has every file below
// <rule>_paths/ (for a matcher that exempts by path, a file at a real file's
// path); <rule>_good.cc and <rule>_exempt*.cc have none. tidy_bad.cc has at
// least the marked ones and tidy_good.cc no finding at all.
std::vector<std::string> FixtureProblems(
    std::span<const StyleFinding> findings,
    const absl::btree_map<std::string, std::string> &fixtures);

}  // namespace dcfs

#endif  // DCFS_TOOLS_STYLE_FIXTURES_H_
