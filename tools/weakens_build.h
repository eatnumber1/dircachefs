// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a BUILD file's diff changes in a test target, judged by attribute: the
// weakens check reads a dependency list as wiring, no expected value, and
// reads the attributes that decide whether a test runs, with what and what
// it checks. The rule is above the code that reads them (weakens_build.cc).
#ifndef DCFS_TOOLS_WEAKENS_BUILD_H_
#define DCFS_TOOLS_WEAKENS_BUILD_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "tools/weakens.h"

namespace dcfs::weakens {

// Whether the removed line `line` of a BUILD file's diff is a wiring
// element, not an expected value: a string of `deps`, `hdrs`, `visibility`,
// `linkopts`, `srcs` or `data` (the last two have their own rule,
// BuildFindings).
bool IsWiringLine(const FileDiff &file, const HunkLine &line);

// The macros whose calls are test rules, from the text of the .bzl files:
// every name ending in `_test` that a file defines or loads, and every `def`
// that calls such a name or a def of the set, to a fixed point over the
// files. A load alias (`load(..., a = "b")`) is its original; a
// `native.` call is its function. A name is global to the tree, as a
// BUILD file's calls see it.
absl::flat_hash_set<std::string> JudgedMacros(
    const std::vector<std::string> &bzl_texts);

// The kChangedValue findings of a BUILD file's diff for the attributes that
// are not wiring: a string removed from `srcs` or `data` of a test rule, or
// from `tests` of a `test_suite`, and not added back; a string added to its
// `tags`, `target_compatible_with`, `exec_compatible_with`, `args`, `env`,
// `copts` or `defines` and not removed; and any line of its `shard_count`.
// An addition to a target new in the diff (no call of the old file has its
// name) is none: there was no test to weaken.
std::vector<Finding> BuildFindings(
    const FileDiff &file, const absl::flat_hash_set<std::string> &macros);

}  // namespace dcfs::weakens

#endif  // DCFS_TOOLS_WEAKENS_BUILD_H_
