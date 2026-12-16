// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/test_needs_rows.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "tools/guest_test_graph.h"

namespace test_needs {

namespace {

// `//label | need | evidence`: three fields.
constexpr size_t kRowFields = 3;
// Java's String.hashCode multiplier, which guest/xfstests.shard.awk uses.
constexpr uint32_t kHashMultiplier = 31;

}  // namespace

std::vector<Row> ParseRows(const std::string &text,
                           std::vector<std::string> *problems) {
  std::vector<Row> rows;
  int number = 0;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    ++number;
    if (line.empty() || line.front() == '#') continue;
    std::vector<std::string> fields = absl::StrSplit(line, " | ");
    if (fields.size() != kRowFields || !absl::StartsWith(fields[0], "//") ||
        fields[1].empty() || fields[2].empty()) {
      problems->push_back(absl::StrCat(
          "line ", number, ": not `//label | need | evidence`: ", line));
      continue;
    }
    rows.push_back({.line = number,
                    .label = fields[0],
                    .need = fields[1],
                    .evidence = fields[2]});
  }
  return rows;
}

namespace {

// The guest tests of the graph with a row of a need other than cpus_faster.
std::set<std::string> Needy(
    const std::map<std::string, guest_graph::Rule> &rules,
    const std::vector<Row> &rows) {
  std::set<std::string> labels;
  for (const Row &row : rows) {
    auto rule = rules.find(row.label);
    if (rule != rules.end() && guest_graph::IsGuestTest(rule->second) &&
        row.need != "cpus_faster") {
      labels.insert(row.label);
    }
  }
  return labels;
}

}  // namespace

uint32_t NameHash(std::string_view name) {
  uint32_t h = 0;
  for (unsigned char byte : name) h = (h * kHashMultiplier) + byte;
  return h;
}

int ShardOf(std::string_view name, int k) {
  return static_cast<int>(NameHash(name) % static_cast<uint32_t>(k)) + 1;
}

namespace {

// The kernel a guest test runs on: the one it names among its inputs, else
// the first. Two named are a problem.
const Kernel &KernelOf(const std::string &label, const guest_graph::Rule &rule,
                       const std::vector<Kernel> &kernels,
                       std::vector<std::string> &problems) {
  const Kernel *on = nullptr;
  for (const Kernel &kernel : kernels) {
    if (!absl::c_linear_search(rule.inputs, kernel.label)) continue;
    if (on != nullptr) {
      problems.push_back(absl::StrCat(label, " names two kernels: ", on->label,
                                      " and ", kernel.label));
    }
    on = &kernel;
  }
  return on != nullptr ? *on : kernels.front();
}

// The needs `mine` of a test on `on`: each that some kernel provides is
// provided by it, and it has a row for each that `on` provides and the first
// kernel does not.
void NeedsAgainstKernel(const std::string &label,
                        const std::set<std::string> &mine, const Kernel &on,
                        const std::vector<Kernel> &kernels,
                        const std::set<std::string> &any,
                        std::vector<std::string> &problems) {
  for (const std::string &need : mine) {
    if (any.contains(need) && !on.provides.contains(need)) {
      problems.push_back(absl::StrCat(label, " | ", need, ": ", on.label,
                                      " does not provide it"));
    }
  }
  for (const std::string &need : on.provides) {
    if (!kernels.front().provides.contains(need) && !mine.contains(need)) {
      problems.push_back(
          absl::StrCat(label, " runs on ", on.label, ", which provides ", need,
                       " that the default kernel does not: add the row"));
    }
  }
}

}  // namespace

std::vector<std::string> KernelProblems(
    const std::map<std::string, guest_graph::Rule> &rules,
    const std::vector<Row> &rows, const std::vector<Kernel> &kernels) {
  std::vector<std::string> problems;
  if (kernels.empty()) {
    problems.emplace_back("no kernel to check the guest tests against");
    return problems;
  }
  std::set<std::string> any;
  for (const Kernel &kernel : kernels) {
    any.insert(kernel.provides.begin(), kernel.provides.end());
  }
  std::map<std::string, std::set<std::string>> needs;
  for (const Row &row : rows) needs[row.label].insert(row.need);
  for (const auto &[label, rule] : rules) {
    if (!guest_graph::IsGuestTest(rule)) continue;
    const Kernel &on = KernelOf(label, rule, kernels, problems);
    NeedsAgainstKernel(label, needs[label], on, kernels, any, problems);
  }
  return problems;
}

std::set<std::string> FitsAsItIs(
    const std::map<std::string, guest_graph::Rule> &rules,
    const std::vector<Row> &rows) {
  std::set<std::string> needy = Needy(rules, rows);
  std::set<std::string> fit;
  for (const auto &[label, rule] : rules) {
    if (guest_graph::IsGuestTest(rule) && !needy.contains(label)) {
      fit.insert(label);
    }
  }
  return fit;
}

std::set<std::string> WithNeeds(
    const std::map<std::string, guest_graph::Rule> &rules,
    const std::vector<Row> &rows) {
  return Needy(rules, rows);
}

}  // namespace test_needs
