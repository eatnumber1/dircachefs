// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The completeness of //tools:tree_checks, the test_suite of every test that
// judges the whole tree. tools/BUILD.bazel says which tests those are (the
// criterion beside TREE_CHECKS) and a genquery lists them; this compares that
// list with the suite. Pure list work: the caller reads both lists. It also
// finds the tests whose inputs span the tree (ReachedPackages), which no name
// can hide.
#ifndef DCFS_TOOLS_TREE_CHECKS_H_
#define DCFS_TOOLS_TREE_CHECKS_H_

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "groundrules/refusal.h"

namespace dcfs {

// One refusal per label of `matching` (the tests that meet the criterion)
// that `suite` (the tests the suite names) lacks, one per label of `suite`
// that is not in `matching` (it was removed, renamed, or no longer reads the
// whole tree), and one per label `suite` names twice.
std::vector<Refusal> CheckTreeChecksList(
    const std::vector<std::string> &matching,
    const std::vector<std::string> &suite);

// The packages that make a test a whole-tree test: it reaches the source
// files of this many through its srcs and data, filegroups expanded
// (ReachedPackages). Such a
// test's result is changed by files all over the tree and its cache key by
// most commits, so //tools:tree_checks collects them to run together before
// a gate. The line sits where the tree's tests break: 788 of 2059 span two
// packages, 7 span three (2026-12-17). A test at the line is in the suite or
// on tools/tree_wide_tests.txt, a list that only shrinks (F1577).
inline constexpr size_t kTreeWidePackages = 3;

// A rule of //tools:test_graph: a test, a filegroup, an alias or a
// library.
struct TreeRule {
  std::string kind;
  // The labels of every attribute except `deps`: what the rule names as
  // inputs. A `deps` entry is code that is linked, not files that are read.
  std::vector<std::string> inputs;
  // The labels of `deps`, and those of `data` (which are among `inputs`
  // too): a library a test links brings its data to the test's runfiles.
  std::vector<std::string> deps;
  std::vector<std::string> data;
};

// What //tools:test_graph holds, of which this reads the tests, filegroups,
// aliases and libraries of the tests' closure and the source files of the
// repository.
struct TreeInputs {
  absl::btree_map<std::string, TreeRule> rules;
  absl::btree_set<std::string> source_files;
};

// The XML of `bazel query --output=xml` that lists the rules and the source
// files, read a line at a time.
TreeInputs ReadTreeInputs(std::string_view xml);

// The packages whose source files `label` reaches: through its inputs; the
// inputs of the filegroups among them, and theirs; and the `data` of the
// *_library rules it links through `deps`, and of theirs. An alias is
// followed to its `actual`. Any other rule is code or a generated file, whose
// inputs are its own and not the reader's: a genrule that collects files is
// not followed (following every rule leaves no line to draw: 718 tests at
// three packages, 2026-12-17). The root package is "//". Empty for a label
// that is no rule of `inputs`.
absl::btree_set<std::string> ReachedPackages(const TreeInputs &inputs,
                                             const std::string &label);

// Every test of `inputs` and the packages it reaches.
absl::btree_map<std::string, absl::btree_set<std::string>> TestsReaching(
    const TreeInputs &inputs);

// The tests that reach kTreeWidePackages packages or more.
absl::btree_set<std::string> TreeWideTests(const TreeInputs &inputs);

// The rows of tools/tree_wide_tests.txt (`label | reason`; `#` starts a
// comment line), label to reason. A row with no reason, or a label twice, is
// a line of `problems`.
absl::btree_map<std::string, std::string> ReadTreeWideList(
    std::string_view contents, std::vector<Refusal> *problems);

// One problem per tree-wide test that is in neither `suite` (the labels of
// TREE_CHECKS) nor `listed`, and per row of `listed` that is no test, is in
// the suite, or reaches fewer packages than the line.
std::vector<Refusal> CheckTreeWideTests(
    const TreeInputs &inputs, const std::vector<std::string> &suite,
    const absl::btree_map<std::string, std::string> &listed);

}  // namespace dcfs

#endif  // DCFS_TOOLS_TREE_CHECKS_H_
