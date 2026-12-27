// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The allowlists of the style checks, which hold the findings there were when
// a check was switched on. A line is `path|function|check|count`, and a list
// only shrinks: a key with more findings than its count, or with no line, is
// a new finding; a key with fewer is stale. Both are problems.
#ifndef DCFS_TOOLS_STYLE_ALLOWLIST_H_
#define DCFS_TOOLS_STYLE_ALLOWLIST_H_

#include <compare>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "tools/style/function_listing.h"
#include "tools/style/tidy_output.h"

namespace dcfs {

// The check whose rows hold the function's measured complexity, not a count,
// one row per function, so that a function listed there may not get worse
// unseen.
inline constexpr std::string_view kComplexityRule =
    "readability-function-cognitive-complexity";

struct FindingKey {
  std::string file;
  std::string function;
  std::string rule;

  // Neither is defaulted: docs/coverage.md, "A defaulted operator<=>".
  friend auto operator<=>(const FindingKey &a, const FindingKey &b) {
    return std::tie(a.file, a.function, a.rule) <=>
           std::tie(b.file, b.function, b.rule);
  }
  friend bool operator==(const FindingKey &a, const FindingKey &b) {
    return (a <=> b) == 0;
  }
};

struct Allowlist {
  absl::btree_map<FindingKey, int> counts;
  // The values of the rows of kComplexityRule, the largest first: two
  // functions of one name in a file have a row each.
  absl::btree_map<FindingKey, std::vector<int>> complexities;
};

absl::StatusOr<Allowlist> ParseAllowlist(std::string_view text);

// What `findings` come to, as an allowlist that allows them exactly. The walks
// of unordered tables count in the product's trees alone, under
// `function(table)`.
Allowlist TallyFindings(std::span<const StyleFinding> findings,
                        const FunctionListing &functions);

// `list` with the keys that `keep` accepts.
Allowlist Filtered(const Allowlist &list,
                   absl::FunctionRef<bool(const FindingKey &)> keep);

// How a list's problems are told.
struct AllowlistWords {
  std::string_view path;  // the list's
  // What the writer of a new finding does, for a list whose rule has a way
  // out of its own; else empty, and each rule's (RuleFix) is told.
  std::string_view fix;
};

// Which lines a comparison may call stale.
enum class StaleLines : uint8_t {
  kAll,
  // Those of .cc files. The findings of a header come from every translation
  // unit that includes it, and not all of them were read.
  kSourcesOnly,
};

std::vector<std::string> AllowlistProblems(const Allowlist &found,
                                           const Allowlist &allowed,
                                           const AllowlistWords &words,
                                           StaleLines stale);

// `path|function|check|count`.
std::string AllowlistLine(const FindingKey &key, int last);

}  // namespace dcfs

#endif  // DCFS_TOOLS_STYLE_ALLOWLIST_H_
