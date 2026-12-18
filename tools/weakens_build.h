// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a BUILD file's diff changes in a test target, judged by attribute: the
// weakens check reads a dependency list as wiring, no expected value, and
// reads the attributes that decide whether a test runs, with what and what
// it checks. The rule is above the code that reads them (weakens_build.cc).
#ifndef DCFS_TOOLS_WEAKENS_BUILD_H_
#define DCFS_TOOLS_WEAKENS_BUILD_H_

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "tools/weakens.h"
#include "tools/weakens_input_keys.h"

namespace dcfs {

// Whether the removed line `line` of a BUILD file's diff is a wiring
// element, not an expected value: a string of `deps`, `hdrs`, `visibility`,
// `linkopts`, `srcs` or `data` (the last two have their own rule,
// BuildFindings).
bool IsWiringLine(const FileDiff &file, const DiffHunkLine &line);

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
std::vector<WeakensFinding> BuildFindings(
    const FileDiff &file, const absl::flat_hash_set<std::string> &macros);

// The labels of the targets a BUILD.bazel file's diff adds: the literal
// `name` of a call, in the new file and in no call of the old one (the
// notion BuildFindings uses for a new target), as `//package:name`; a
// name built with `%` is a pattern and no label. Empty for any other file.
// A test the diff renames is added under its new name, so a need row the
// renamed test gains is exempt though it loosens an existing test: the
// rename shows in the diff, and that is the reader's to catch.
absl::flat_hash_set<std::string> AddedTargets(const FileDiff &file);

// The text of files at the commit, by path (empty: not in it).
using FileTexts = absl::flat_hash_map<std::string, std::string>;

// An added `env` entry whose value is exactly one `$(rootpath L)` (or
// rootpaths, location, locations, execpath, execpaths) expansion is no
// finding when the call's plain-string `srcs` name its key as a word at the
// commit and none did at its parent (a source's text at the parent is wanted
// under its path with kAtParent before it). Not a proof: a new source line
// can read that path to relax a test; it is new code in the same diff, which
// the one review reads (weakens_build.cc).
inline constexpr std::string_view kAtParent = "^";

// A removed and an added line of one hunk of a BUILD.bazel or .bzl file
// that say the same are no change of what a test runs: the added line is the
// removed one with a label spelled as an `alias()` of it (a chain of up to
// eight, each a plain `name`/`actual` of a top-level call of its package's
// BUILD.bazel; labels compared as `//pkg:name`), or both are an `env` entry
// with the same value whose key changed and whose call's `srcs` no longer
// name the old key and name the new one. SameTargetFiles lists the files
// still wanted (BUILD.bazel of a label's package, the sources); the caller
// reads them at the commit into `texts` and asks again until it lists none.
// DropSameTarget then removes each such pair from the hunks.
std::vector<std::string> SameTargetFiles(const FileDiff &file,
                                         const FileTexts &texts);

// The test inputs a `cmdline` may change without loosening the test, from
// tools/weakens_input_keys.txt (weakens_input_keys.h): key to the direction
// of a free change. A change of any other key is a finding, as is any other
// change of the line (a word added, dropped or renamed). A cmdline written on
// one line is not read by this check: only the lines of a cmdline of literals
// joined by `+` that the text check judges are.
using InputKeys = absl::flat_hash_map<std::string, InputDirection>;

// The table `entries` as a map.
InputKeys InputKeysOf(std::span<const InputKey> entries);

// DropSameTarget also removes the lines of a `cmdline` attribute whose
// changes `keys` all free (InputKeys).
void DropSameTarget(FileDiff &file, const FileTexts &texts,
                    const InputKeys &keys);

}  // namespace dcfs

#endif  // DCFS_TOOLS_WEAKENS_BUILD_H_
