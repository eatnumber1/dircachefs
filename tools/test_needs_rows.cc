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
#include "absl/strings/strip.h"
#include "tools/guest_test_graph.h"

namespace dcfs {

namespace {

// `//label | need | evidence`: three fields.
constexpr size_t kRowFields = 3;
// Java's String.hashCode multiplier, which guest/xfstests.shard.awk uses.
constexpr uint32_t kHashMultiplier = 31;

}  // namespace

std::vector<NeedRow> ParseNeedRows(const std::string &text,
                                   std::vector<std::string> *problems) {
  std::vector<NeedRow> rows;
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
std::set<std::string> Needy(const std::map<std::string, GuestRule> &rules,
                            const std::vector<NeedRow> &rows) {
  std::set<std::string> labels;
  for (const NeedRow &row : rows) {
    auto rule = rules.find(row.label);
    if (rule != rules.end() && IsGuestTest(rule->second) &&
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

int NeedShardOf(std::string_view name, int k) {
  return static_cast<int>(NameHash(name) % static_cast<uint32_t>(k)) + 1;
}

namespace {

// The kernel a guest test runs on: the one it names among its inputs, else
// the first. Two named are a problem.
const NeedKernel &KernelOf(const std::string &label, const GuestRule &rule,
                           const std::vector<NeedKernel> &kernels,
                           std::vector<std::string> &problems) {
  const NeedKernel *on = nullptr;
  for (const NeedKernel &kernel : kernels) {
    if (!absl::c_linear_search(rule.inputs, kernel.label)) continue;
    if (on != nullptr) {
      problems.push_back(absl::StrCat(
          label, " names two kernels: ", on->label, " and ", kernel.label,
          "; fix: name one kernel in the test's inputs, the one it runs on; "
          "see docs/rules/style/test-says-what-it-needs.md"));
    }
    on = &kernel;
  }
  return on != nullptr ? *on : kernels.front();
}

// The needs `mine` of a test on `on`: each that some kernel provides is
// provided by it, and it has a row for each that `on` provides and the first
// kernel does not.
void NeedsAgainstKernel(const std::string &label,
                        const std::set<std::string> &mine, const NeedKernel &on,
                        const std::vector<NeedKernel> &kernels,
                        const std::set<std::string> &any,
                        std::vector<std::string> &problems) {
  for (const std::string &need : mine) {
    if (any.contains(need) && !on.provides.contains(need)) {
      problems.push_back(absl::StrCat(
          label, " | ", need, ": ", on.label, " does not provide it",
          "; fix: drop the row if the test does not need ", need,
          ", or name in its inputs a kernel that provides it; see "
          "docs/rules/style/test-says-what-it-needs.md"));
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

std::vector<std::string> NeedKernelProblems(
    const std::map<std::string, GuestRule> &rules,
    const std::vector<NeedRow> &rows, const std::vector<NeedKernel> &kernels) {
  std::vector<std::string> problems;
  if (kernels.empty()) {
    problems.emplace_back("no kernel to check the guest tests against");
    return problems;
  }
  std::set<std::string> any;
  for (const NeedKernel &kernel : kernels) {
    any.insert(kernel.provides.begin(), kernel.provides.end());
  }
  std::map<std::string, std::set<std::string>> needs;
  for (const NeedRow &row : rows) needs[row.label].insert(row.need);
  for (const auto &[label, rule] : rules) {
    // A UML guest runs on the UML kernel, which uml_provides.txt describes.
    if (!IsGuestTest(rule) || IsUmlGuestTest(rule)) continue;
    const NeedKernel &on = KernelOf(label, rule, kernels, problems);
    NeedsAgainstKernel(label, needs[label], on, kernels, any, problems);
  }
  return problems;
}

namespace {

// Whether `kernel` is a series kernel (it provides nothing `first` does not;
// `first` is one) that provides every need of `mine` that `first` does: a need
// `first` does not provide is not a kernel's (kvm).
bool RunsOnSeries(const std::set<std::string> &mine, const NeedKernel &first,
                  const NeedKernel &kernel) {
  if (!absl::c_includes(first.provides, kernel.provides)) return false;
  return absl::c_all_of(mine, [&](const std::string &need) {
    return !first.provides.contains(need) || kernel.provides.contains(need);
  });
}

// The label of the variant of the test `label` on `kernel`: the label and
// what follows `kernel` in the kernel's (`_6_12`).
std::string VariantLabel(const std::string &label, const NeedKernel &kernel) {
  std::string_view suffix = kernel.label;
  absl::ConsumePrefix(&suffix, "//test/env:kernel");
  return absl::StrCat(label, suffix);
}

using NeedsByLabel = std::map<std::string, std::set<std::string>>;

// The problem, if any, with `variant`, the rule that should be the variant of
// the test `label` on `kernel`: it is not there, it is on another kernel, or
// its rows are not those of the test (a variant with a row less would be
// listed as fitting an environment it does not, one with a row more is not
// the same test).
std::string VariantProblem(const std::string &label, const NeedKernel &kernel,
                           const std::map<std::string, GuestRule> &rules,
                           const std::vector<NeedKernel> &kernels,
                           const NeedsByLabel &needs) {
  std::string variant = VariantLabel(label, kernel);
  auto rule = rules.find(variant);
  if (rule == rules.end()) {
    return absl::StrCat(
        label, " has no variant ", variant, " on ", kernel.label,
        ", which provides its needs; fix: add the target ", variant,
        ": the test itself, with ", kernel.label,
        " among its inputs (the suffix is what follows //test/env:kernel "
        "in the kernel's label); see "
        "docs/rules/style/test-says-what-it-needs.md");
  }
  std::vector<std::string> ignored;
  if (&KernelOf(variant, rule->second, kernels, ignored) != &kernel) {
    return absl::StrCat(
        variant, " is the variant of ", label, " on ", kernel.label,
        " but runs on another kernel; fix: make it name ", kernel.label,
        " among its inputs and no other kernel; see "
        "docs/rules/style/test-says-what-it-needs.md");
  }
  auto mine = needs.find(label);
  auto theirs = needs.find(variant);
  std::set<std::string> none;
  if ((mine == needs.end() ? none : mine->second) !=
      (theirs == needs.end() ? none : theirs->second)) {
    return absl::StrCat(
        variant, " has other rows than ", label,
        ": the variant is the same test; fix: give it the rows of ", label,
        " in test/qemu/test_needs.txt; see "
        "docs/rules/style/test-says-what-it-needs.md");
  }
  return "";
}

// A problem for each series kernel the test `label`, on the first kernel, can
// run on and has no sound variant on.
void MissingVariants(const std::string &label,
                     const std::map<std::string, GuestRule> &rules,
                     const std::vector<NeedKernel> &kernels,
                     const NeedsByLabel &needs,
                     std::vector<std::string> &problems) {
  auto row = needs.find(label);
  std::set<std::string> mine =
      row == needs.end() ? std::set<std::string>() : row->second;
  for (const NeedKernel &kernel : kernels) {
    if (!RunsOnSeries(mine, kernels.front(), kernel)) continue;
    std::string problem = VariantProblem(label, kernel, rules, kernels, needs);
    if (!problem.empty()) problems.push_back(problem);
  }
}

}  // namespace

std::vector<std::string> NeedVariantProblems(
    const std::map<std::string, GuestRule> &rules,
    const std::vector<NeedRow> &rows, const std::vector<NeedKernel> &kernels,
    std::string_view family) {
  std::vector<std::string> problems;
  if (kernels.empty()) {
    problems.emplace_back("no kernel to check the variants against");
    return problems;
  }
  const NeedKernel &first = kernels.front();
  NeedsByLabel needs;
  for (const NeedRow &row : rows) needs[row.label].insert(row.need);
  for (const auto &[label, rule] : rules) {
    if (!IsGuestTest(rule) || IsUmlGuestTest(rule)) continue;
    if (!absl::StrContains(label, absl::StrCat(":", family))) continue;
    std::vector<std::string> problems_of_kernel;
    if (&KernelOf(label, rule, kernels, problems_of_kernel) != &first) continue;
    MissingVariants(label, rules, kernels, needs, problems);
  }
  return problems;
}

std::set<std::string> FitsAsItIs(const std::map<std::string, GuestRule> &rules,
                                 const std::vector<NeedRow> &rows) {
  std::set<std::string> needy = Needy(rules, rows);
  std::set<std::string> fit;
  for (const auto &[label, rule] : rules) {
    if (IsGuestTest(rule) && !needy.contains(label)) {
      fit.insert(label);
    }
  }
  return fit;
}

std::set<std::string> WithNeeds(const std::map<std::string, GuestRule> &rules,
                                const std::vector<NeedRow> &rows) {
  return Needy(rules, rows);
}

}  // namespace dcfs
