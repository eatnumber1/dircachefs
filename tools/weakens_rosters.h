// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The lists of BUILD and .bzl files that tests are made from, called rosters
// here: what a comprehension around a test rule goes over, inline or by the
// name of a constant, and a constant that is the `srcs`, `data` or `tests` of a
// test rule. An entry gone from one is a test, or a part of one, that no longer
// runs, and no line of the diff says so by itself (weakens_build.h judges the
// lines).
#ifndef DCFS_TOOLS_WEAKENS_ROSTERS_H_
#define DCFS_TOOLS_WEAKENS_ROSTERS_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/types/span.h"
#include "tools/weakens.h"

namespace dcfs {

// What a file is read with.
struct RosterRules {
  // The macros that make tests, besides those named `_test` (JudgedMacros).
  absl::flat_hash_set<std::string> macros = {};
  // The parameters, as MACRO.PARAMETER, that a macro makes tests from
  // (Rosters::parameters).
  absl::flat_hash_set<std::string> parameters = {};
  // The constants of this file that another file makes tests from
  // (Rosters::loaded).
  absl::flat_hash_set<std::string> constants = {};
};

// An entry of a roster: an element of a list or tuple, or a key of a dict.
struct RosterEntry {
  std::string name =
      {};  // its first string, or its whole text when it has none
  std::string rest = {};  // what else it says, without layout
  int line = 0;
};

struct Rosters {
  // The constants that the file defines.
  absl::flat_hash_set<std::string> constants = {};
  std::vector<RosterEntry> entries = {};
  // The constants of other files that this one makes tests from, by the name
  // they have there.
  absl::flat_hash_set<std::string> loaded = {};
  // The parameters of this file's macros that they make tests from, as
  // MACRO.PARAMETER.
  absl::flat_hash_set<std::string> parameters = {};
};

// The rosters of the BUILD or .bzl file `text`. Not read: the condition of a
// comprehension (`if x not in SKIPPED`), the number of a `range`, what a
// function computes, a list given to a macro by position, and a constant that
// reaches the test through a second .bzl file.
Rosters RostersOf(std::string_view text, const RosterRules &rules);

// The rosters of a file before and after a change.
struct RosterChange {
  std::string path;
  Rosters before;
  Rosters after;
};

// The entries that a change takes from the rosters of its files. Free are: an
// entry that another roster of the change gains (it moved); one that only got
// another name, its other words the same and no other entry's; and one that
// names a file of `deleted`, the files with test cases that the change deletes,
// since those cases are judged. One new entry excuses one lost entry.
std::vector<WeakensFinding> LostEntries(
    absl::Span<const RosterChange> changes,
    const absl::flat_hash_set<std::string> &deleted);

}  // namespace dcfs

#endif  // DCFS_TOOLS_WEAKENS_ROSTERS_H_
