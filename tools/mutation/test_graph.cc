// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/test_graph.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "re2/re2.h"
#include "tools/mutation/mutant_record.h"

namespace dcfs {
namespace {

// Whether a path leads from `start` to `goal` past none of the labels of `cut`.
bool Reaches(const LabelGraph &graph, std::string_view start,
             std::string_view goal, const absl::btree_set<std::string> &cut) {
  absl::btree_set<std::string_view> seen = {start};
  std::vector<std::string_view> left = {start};
  while (!left.empty()) {
    std::string_view label = left.back();
    left.pop_back();
    if (label == goal) return true;
    auto edges = graph.find(label);
    if (edges == graph.end()) continue;
    for (const std::string &next : edges->second) {
      if (!cut.contains(next) && seen.insert(next).second) left.push_back(next);
    }
  }
  return false;
}

}  // namespace

LabelGraph ParseLabelGraph(std::string_view text) {
  static const absl::NoDestructor<RE2> kEdge(
      R"re((?m)^\s*"([^"]+)" -> "([^"]+)")re");
  LabelGraph graph;
  std::string from;
  std::string to;
  while (RE2::FindAndConsume(&text, *kEdge, &from, &to)) graph[from].insert(to);
  return graph;
}

std::optional<TestKind> KindOfTest(
    const LabelGraph &graph, std::string_view test, std::string_view library,
    const absl::btree_set<std::string> &daemons) {
  if (Reaches(graph, test, library, daemons)) return TestKind::kInside;
  if (Reaches(graph, test, library, {})) return TestKind::kOutside;
  return std::nullopt;
}

}  // namespace dcfs
