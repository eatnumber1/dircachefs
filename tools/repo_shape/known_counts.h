// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The lists that only shrink: for each file, how many breaches of a rule it had
// when the check began. More of them is a problem, and so is a list that still
// says more than there are.
#ifndef DCFS_TOOLS_REPO_SHAPE_KNOWN_COUNTS_H_
#define DCFS_TOOLS_REPO_SHAPE_KNOWN_COUNTS_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "groundrules/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// How many breaches each file has, by its path.
using FileCounts = absl::btree_map<std::string, int>;

// The counts, by `count_in`, of the files that have any.
FileCounts CountsOf(const std::vector<SourceFile> &files,
                    absl::FunctionRef<int(const SourceFile &)> count_in);

// The counts of the list at `path`, whose lines are `PATH COUNT` and what
// follows. A line without a count is left out.
FileCounts ListedCounts(const SourceTree &tree, std::string_view path);

// What a check counts, for its messages.
struct CountedBreach {
  Literal list;  // the path of the list
  Literal what;  // "shell code line(s)"
  Literal fix;
  Rule rule;
};

// Compares `actual`, without the files that have none, with the counts of the
// list, whose lines are `PATH COUNT`, with a reason after them or none. A list
// that is not there, or a line of it that has no count, is a problem.
std::vector<Refusal> CompareCounts(const SourceTree &tree,
                                   const FileCounts &actual,
                                   const CountedBreach &breach);

// The same, where the rule is not the same for each file: `rule_of` gives it
// for a path.
std::vector<Refusal> CompareCounts(
    const SourceTree &tree, const FileCounts &actual,
    const CountedBreach &breach,
    absl::FunctionRef<Rule(std::string_view)> rule_of);

// Whether `text` is of a page that //tools:rules_gen writes.
bool IsGeneratedPage(std::string_view text);

// The lines of the list at `path` that are not blank and not comments: none if
// it is not there.
absl::btree_set<std::string> ListedLines(const SourceTree &tree,
                                         std::string_view path);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_KNOWN_COUNTS_H_
