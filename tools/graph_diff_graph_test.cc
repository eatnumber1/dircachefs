// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The build-graph comparison over this repository's own graph (the tests the
// roots of tools/test_roots.bzl reach, as `bazel query
// --output=streamed_jsonproto` prints them): against itself it finds nothing,
// and a test deleted from it is one finding and nothing more, whatever the
// filegroups and suites around it hold.
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/graph_diff.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::IsEmpty;

// Fewer tests than this and the graph was not read: the tree has over 2,000.
constexpr size_t kFewTests = 1500;

TestGraph ReadRealGraph() {
  absl::StatusOr<std::string> text =
      ReadFileToString(RequiredVariable("TEST_GRAPH_JSON"));
  EXPECT_THAT(text.status(), IsOk());
  absl::StatusOr<TestGraph> graph = ParseTestGraph(text.ok() ? *text : "");
  // The status, not the graph: a refusal says which test and why.
  EXPECT_THAT(graph.status(), IsOk());
  return graph.ok() ? *std::move(graph) : TestGraph{};
}

// Read once: it is a large file.
const TestGraph &RealGraph() {
  static const absl::NoDestructor<TestGraph> kGraph(ReadRealGraph());
  return *kGraph;
}

TEST(RealGraph, PrintsEveryAttributeTheParserReadsAndEveryTestItsOwn) {
  // The query prints only the attributes of GRAPH_ATTRIBUTES: one left out
  // there would be read as absent from every test.
  absl::StatusOr<std::string> text =
      ReadFileToString(RequiredVariable("TEST_GRAPH_JSON"));
  ASSERT_THAT(text.status(), IsOk());
  EXPECT_THAT(CheckGraphAttributes(*text), IsOk());
}

TEST(RealGraph, AgainstItselfHasNoFindingAndHoldsTheTests) {
  const TestGraph &graph = RealGraph();
  EXPECT_GT(graph.tests.size(), kFewTests);
  EXPECT_THAT(DiffTestGraphs(graph, graph), IsEmpty());
}

TEST(RealGraph, KeepsTheBranchesOfASelect) {
  // The query is made with --noproto:flatten_selects: a qemu test's args are
  // several branches (one per condition), not one flattened list.
  const TestGraph &graph = RealGraph();
  size_t with_branches = 0;
  for (const auto &[label, record] : graph.tests) {
    if (record.args.size() > 1) ++with_branches;
  }
  EXPECT_GT(with_branches, kFewTests / 2);
}

TEST(RealGraph, KeepsTheBranchesOfAnEnvSelect) {
  // The UML tests set env under coverage_build only (test/qemu/qemu_test.bzl).
  const TestGraph &graph = RealGraph();
  size_t selected = 0;
  for (const auto &[label, record] : graph.tests) {
    for (const DictElement &element : record.env) {
      if (element.size() < 2) continue;
      ++selected;
      EXPECT_TRUE(
          element.contains("@@bedrock+//tools/build_settings:coverage_build"))
          << label;
    }
  }
  EXPECT_GT(selected, 0);
}

TEST(RealGraph, ADeletedTestIsOneFindingAndNoOtherTestChanges) {
  const TestGraph &base = RealGraph();
  ASSERT_FALSE(base.tests.empty());
  TestGraph tip = base;
  std::string label = tip.tests.begin()->first;
  tip.tests.erase(label);
  std::vector<GraphFinding> findings = DiffTestGraphs(base, tip);
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].label, label);
  EXPECT_EQ(findings[0].kind, GraphFindingKind::kGone);
}

}  // namespace
}  // namespace dcfs
