// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the test-first check (tools/test_first.h) knows about the tests of the
// repository, read from the genquery targets Bazel builds before the tool runs
// (//tools:test_graph and //tools:test_list), so the tool does not ask
// `bazel query` for the owners of a file. `bazel run` holds no output-base lock
// while the tool runs (Bazel 9.2.0: a nested `bazel --noblock_for_lock info`
// on the same output base ran during a `bazel run` program, 2026-10-27
// experiment, tools/agents/README.md "The affected set is data");
// the data is for the repeatable, cached graph, not for a lock.
#ifndef DCFS_TOOLS_TEST_GRAPH_H_
#define DCFS_TOOLS_TEST_GRAPH_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs::test_first {

// The rules reachable from the test roots and the test targets among them.
class TestGraph {
 public:
  // `xml` is the output of `bazel query --output=xml --noimplicit_deps` over
  // the rules (one <rule> per target, its srcs and <rule-input> lines), and
  // `test_list` the labels of the test targets, one per line. An error Status
  // is text that is not that output, or a listed test the graph lacks.
  static absl::StatusOr<TestGraph> Parse(std::string_view xml,
                                         std::string_view test_list);

  // The tests that read any of `labels`: they are among the inputs of the
  // test, directly or through other rules (Bazel's `tests ^ rdeps`). Sorted.
  std::vector<std::string> TestsReading(
      const std::vector<std::string> &labels) const;

  // The tests that list any of `labels` themselves, in srcs, data or args
  // (the rule's own inputs, not what they reach through others): the test, or
  // a rule its macro call defines beside it that the test depends on
  // (qemu_cc_test's binary). A test that reaches a file only through a library
  // or a filegroup is no direct reader. Sorted.
  std::vector<std::string> TestsListing(
      const std::vector<std::string> &labels) const;

  // The tests with any of `labels` in their own srcs: the srcs of the test
  // itself or of a rule its macro call defines beside it (qemu_cc_test's
  // binary). A file a test reads as data, or that a helper library it links
  // has in srcs, is not its own source. Sorted.
  std::vector<std::string> TestsWithSource(
      const std::vector<std::string> &labels) const;

  // Every test of the packages (directory names, "" for the root's). Sorted.
  std::vector<std::string> TestsOfPackages(
      const std::vector<std::string> &packages) const;

  // The tests that reach a rule of the packages, through their inputs: a
  // change of a package's BUILD file may change any rule of it, and so what
  // every test that is built from one of them reads. Sorted.
  std::vector<std::string> TestsReachingPackages(
      const std::vector<std::string> &packages) const;

  // The rules with `label` among their inputs that are neither tests nor
  // testonly: what a new filegroup is not allowed to feed. Sorted.
  std::vector<std::string> NonTestUsers(std::string_view label) const;

 private:
  struct RuleReader;
  struct Rule {
    std::string generator;  // the macro call (or rule) that defined it
    bool testonly = false;
    std::vector<std::string> srcs;
    std::vector<std::string> inputs;
  };

  // Adds to `found` the test `holder` is, or the tests of the macro call that
  // defines `holder` beside them and depend on it.
  void AddTestsHolding(const std::string &holder,
                       absl::flat_hash_set<std::string> &found) const;
  absl::Status ReadRules(std::string_view xml);
  absl::Status ReadTests(std::string_view test_list);

  absl::flat_hash_map<std::string, Rule> rules_;
  absl::flat_hash_set<std::string> tests_;
  // Rules by their input: each label to the rules that list it.
  absl::flat_hash_map<std::string, std::vector<std::string>> users_;
  // Rules by a label of their srcs.
  absl::flat_hash_map<std::string, std::vector<std::string>> by_source_;
};

}  // namespace dcfs::test_first

#endif  // DCFS_TOOLS_TEST_GRAPH_H_
