// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/test_needs_rows.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "tools/guest_test_graph.h"
#include "tools/refusal.h"

namespace dcfs {

namespace {

// `//label | need | evidence`: three fields.
constexpr size_t kRowFields = 3;
// Java's String.hashCode multiplier, which guest/xfstests.shard.awk uses.
constexpr uint32_t kHashMultiplier = 31;

}  // namespace

std::vector<NeedRow> ParseNeedRows(const std::string &text,
                                   std::vector<Refusal> *problems) {
  std::vector<NeedRow> rows;
  int number = 0;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    ++number;
    if (line.empty() || line.front() == '#') continue;
    std::vector<std::string> fields = absl::StrSplit(line, " | ");
    if (fields.size() != kRowFields || !absl::StartsWith(fields[0], "//") ||
        fields[1].empty() || fields[2].empty()) {
      problems->emplace_back(
          Phrase("line ", number, ": not `//label | need | evidence`: ", line),
          Phrase("write the row as `//label | need | evidence` with all "
                 "three fields, or delete the line"),
          Rule("test/qemu/test_needs.txt"));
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

// The tag test/qemu/kernel_variants.bzl gives the variants of a kernel, and
// the suffix of their names (and of the kernel's label).
constexpr std::pair<std::string_view, std::string_view> kVariants[] = {
    {"dcfs-kernel-6-12", "_6_12"}, {"dcfs-kernel-7-3", "_latest"}};

}  // namespace

std::string VariantBaseLabel(const std::string &label, const GuestRule &rule) {
  for (const auto &[tag, suffix] : kVariants) {
    if (absl::c_linear_search(rule.tags, tag) &&
        absl::EndsWith(label, suffix)) {
      return label.substr(0, label.size() - suffix.size());
    }
  }
  return label;
}

std::vector<NeedRow> WithVariantRows(
    const absl::btree_map<std::string, GuestRule> &rules,
    std::vector<NeedRow> rows) {
  std::vector<NeedRow> inherited;
  for (const auto &[label, rule] : rules) {
    std::string base = VariantBaseLabel(label, rule);
    if (base == label) continue;
    for (const NeedRow &row : rows) {
      if (row.label == base) {
        NeedRow copy = row;
        copy.label = label;
        inherited.push_back(std::move(copy));
      }
    }
  }
  rows.insert(rows.end(), inherited.begin(), inherited.end());
  return rows;
}

namespace {

// The guest tests of the graph with a row of a need other than cpus_faster.
absl::btree_set<std::string> Needy(
    const absl::btree_map<std::string, GuestRule> &rules,
    const std::vector<NeedRow> &rows) {
  absl::btree_set<std::string> labels;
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
  for (char c : name) {
    h = (h * kHashMultiplier) + static_cast<unsigned char>(c);
  }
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
                           std::vector<Refusal> &problems) {
  const NeedKernel *on = nullptr;
  for (const NeedKernel &kernel : kernels) {
    if (!absl::c_linear_search(rule.inputs, kernel.label)) continue;
    if (on != nullptr) {
      problems.emplace_back(
          Phrase("test ", label, " names two kernels: ", on->label, " and ",
                 kernel.label),
          Phrase("name one kernel in the test's inputs, the one it runs on"),
          Rule("test/qemu/test_needs.txt"));
    }
    on = &kernel;
  }
  return on != nullptr ? *on : kernels.front();
}

// The needs `mine` of a test on `on`: each that some kernel provides is
// provided by it, and it has a row for each that `on` provides and the first
// kernel does not.
void NeedsAgainstKernel(const std::string &label,
                        const absl::btree_set<std::string> &mine,
                        const NeedKernel &on,
                        const std::vector<NeedKernel> &kernels,
                        const absl::btree_set<std::string> &any,
                        std::vector<Refusal> &problems) {
  for (const std::string &need : mine) {
    if (any.contains(need) && !on.provides.contains(need)) {
      problems.emplace_back(
          Phrase("row ", label, " | ", need, ": ", on.label,
                 " does not provide it"),
          Phrase("drop the row if the test does not need ", need,
                 ", or name in its inputs a kernel that provides it"),
          Rule("test/qemu/test_needs.txt"));
    }
  }
  for (const std::string &need : on.provides) {
    if (!kernels.front().provides.contains(need) && !mine.contains(need)) {
      problems.emplace_back(
          Phrase("test ", label, " runs on ", on.label, ", which provides ",
                 need, " that the default kernel does not"),
          Phrase("add the row `", label, " | ", need,
                 " | evidence` to test/qemu/test_needs.txt"),
          Rule("test/qemu/test_needs.txt"));
    }
  }
}

}  // namespace

std::vector<Refusal> NeedKernelProblems(
    const absl::btree_map<std::string, GuestRule> &rules,
    const std::vector<NeedRow> &rows, const std::vector<NeedKernel> &kernels) {
  std::vector<Refusal> problems;
  if (kernels.empty()) {
    problems.emplace_back(
        Phrase("no kernel to check the guest tests against"),
        Phrase("give //tools:test_needs_test the kernels of "
               "//test/env:kernel.bzl in the KERNELS of its env "
               "(tools/BUILD.bazel)"),
        Rule("tools/BUILD.bazel"));
    return problems;
  }
  absl::btree_set<std::string> any;
  for (const NeedKernel &kernel : kernels) {
    any.insert(kernel.provides.begin(), kernel.provides.end());
  }
  absl::btree_map<std::string, absl::btree_set<std::string>> needs;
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
bool RunsOnSeries(const absl::btree_set<std::string> &mine,
                  const NeedKernel &first, const NeedKernel &kernel) {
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

using NeedsByLabel = absl::btree_map<std::string, absl::btree_set<std::string>>;

// The problem, if any, with `variant`, the rule that should be the variant of
// the test `label` on `kernel`: it is not there, it is on another kernel, or
// its rows are not those of the test (a variant with a row less would be
// listed as fitting an environment it does not, one with a row more is not
// the same test).
std::optional<Refusal> VariantProblem(
    const std::string &label, const NeedKernel &kernel,
    const absl::btree_map<std::string, GuestRule> &rules,
    const std::vector<NeedKernel> &kernels, const NeedsByLabel &needs) {
  std::string variant = VariantLabel(label, kernel);
  auto rule = rules.find(variant);
  if (rule == rules.end()) {
    return Refusal(Phrase("test ", label, " has no variant ", variant, " on ",
                          kernel.label, ", which provides its needs"),
                   Phrase("add the target ", variant,
                          ": the test itself, with ", kernel.label,
                          " among its inputs (the suffix is what follows "
                          "//test/env:kernel in the kernel's label)"),
                   Rule("test/qemu/test_needs.txt"));
  }
  std::vector<Refusal> ignored;
  if (&KernelOf(variant, rule->second, kernels, ignored) != &kernel) {
    return Refusal(Phrase("test ", variant, " is the variant of ", label,
                          " on ", kernel.label, " but runs on another kernel"),
                   Phrase("make it name ", kernel.label,
                          " among its inputs and no other kernel"),
                   Rule("test/qemu/test_needs.txt"));
  }
  auto mine = needs.find(label);
  auto theirs = needs.find(variant);
  absl::btree_set<std::string> none;
  if ((mine == needs.end() ? none : mine->second) !=
      (theirs == needs.end() ? none : theirs->second)) {
    return Refusal(
        Phrase("test ", variant, " has other rows than ", label,
               ": the variant is the same test"),
        Phrase("give it the rows of ", label, " in test/qemu/test_needs.txt"),
        Rule("test/qemu/test_needs.txt"));
  }
  return std::nullopt;
}

// A problem for each series kernel the test `label`, on the first kernel, can
// run on and has no sound variant on.
void MissingVariants(const std::string &label,
                     const absl::btree_map<std::string, GuestRule> &rules,
                     const std::vector<NeedKernel> &kernels,
                     const NeedsByLabel &needs,
                     std::vector<Refusal> &problems) {
  auto row = needs.find(label);
  absl::btree_set<std::string> mine =
      row == needs.end() ? absl::btree_set<std::string>() : row->second;
  for (const NeedKernel &kernel : kernels) {
    if (!RunsOnSeries(mine, kernels.front(), kernel)) continue;
    std::optional<Refusal> problem =
        VariantProblem(label, kernel, rules, kernels, needs);
    if (problem.has_value()) problems.push_back(*std::move(problem));
  }
}

}  // namespace

std::vector<Refusal> NeedVariantProblems(
    const absl::btree_map<std::string, GuestRule> &rules,
    const std::vector<NeedRow> &rows, const std::vector<NeedKernel> &kernels,
    std::string_view family) {
  std::vector<Refusal> problems;
  if (kernels.empty()) {
    problems.emplace_back(
        Phrase("no kernel to check the variants against"),
        Phrase("give //tools:test_needs_test the kernels of "
               "//test/env:kernel.bzl in the KERNELS of its env "
               "(tools/BUILD.bazel)"),
        Rule("tools/BUILD.bazel"));
    return problems;
  }
  const NeedKernel &first = kernels.front();
  NeedsByLabel needs;
  for (const NeedRow &row : rows) needs[row.label].insert(row.need);
  for (const auto &[label, rule] : rules) {
    if (!IsGuestTest(rule) || IsUmlGuestTest(rule)) continue;
    if (!absl::StrContains(label, absl::StrCat(":", family))) continue;
    std::vector<Refusal> problems_of_kernel;
    if (&KernelOf(label, rule, kernels, problems_of_kernel) != &first) continue;
    MissingVariants(label, rules, kernels, needs, problems);
  }
  return problems;
}

namespace {

// The labels of the kernels among the inputs of `rule`.
std::vector<std::string> KernelsNamed(const GuestRule &rule,
                                      const std::vector<NeedKernel> &kernels) {
  std::vector<std::string> named;
  for (const NeedKernel &kernel : kernels) {
    if (absl::c_linear_search(rule.inputs, kernel.label)) {
      named.push_back(kernel.label);
    }
  }
  return named;
}

// The rows of a kernel_series_off.txt: the lines that are no comment.
std::vector<std::string> ListRows(std::string_view text) {
  std::vector<std::string> rows;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (!line.empty() && line.front() != '#') rows.emplace_back(line);
  }
  return rows;
}

// Whether the row, a label or a family `PREFIX*`, names the label.
bool RowMatches(std::string_view row, std::string_view label) {
  return absl::ConsumeSuffix(&row, "*") ? absl::StartsWith(label, row)
                                        : label == row;
}

// The rows of `rows` that match `label`.
std::vector<std::string> RowsOf(const std::vector<std::string> &rows,
                                std::string_view label) {
  std::vector<std::string> matching;
  for (const std::string &row : rows) {
    if (RowMatches(row, label)) matching.push_back(row);
  }
  return matching;
}

}  // namespace

std::vector<Refusal> KernelTagProblems(
    const absl::btree_map<std::string, GuestRule> &rules,
    const std::vector<NeedKernel> &kernels) {
  std::vector<Refusal> problems;
  for (const auto &[label, rule] : rules) {
    if (!IsGuestTest(rule) || IsUmlGuestTest(rule)) continue;
    for (const auto &[tag, suffix] : kVariants) {
      if (!absl::c_linear_search(rule.tags, tag)) continue;
      std::string want = absl::StrCat("//test/env:kernel", suffix);
      // Or its flavour for a test of a kernel flavour (kernel_variants.bzl,
      // FLAVOURS).
      std::string flavoured = absl::StrCat(want, "_shrinker");
      std::vector<std::string> named = KernelsNamed(rule, kernels);
      if (named != std::vector<std::string>{want} &&
          named != std::vector<std::string>{flavoured}) {
        problems.emplace_back(
            Phrase("test ", label, " is tagged ", tag,
                   " but names the "
                   "kernels [",
                   absl::StrJoin(named, ", "), "], not ", want, " alone"),
            Phrase("give it ", want,
                   " as its kernel and no other, or drop "
                   "the tag"),
            Rule("test/qemu/kernel_variants.bzl"));
      }
    }
  }
  return problems;
}

std::vector<Refusal> KernelSeriesOffProblems(
    const absl::btree_map<std::string, GuestRule> &rules,
    std::string_view text) {
  constexpr std::string_view kOffTag = "dcfs-kernel-series-off";
  std::vector<std::string> rows = ListRows(text);
  std::vector<Refusal> problems;
  absl::btree_set<std::string> used;
  for (const auto &[label, rule] : rules) {
    if (!absl::c_linear_search(rule.tags, kOffTag)) continue;
    std::vector<std::string> listed = RowsOf(rows, label);
    used.insert(listed.begin(), listed.end());
    if (listed.empty()) {
      problems.emplace_back(
          Phrase("test ", label,
                 " opts out of its variants on the series "
                 "kernels (kernel_series) and is no row of "
                 "test/qemu/kernel_series_off.txt"),
          Phrase("give the test its variants, or add the row to the file "
                 "with a `Grows:` trailer that says why it has none"),
          Rule("test/qemu/kernel_series_off.txt"));
    }
  }
  for (const std::string &row : rows) {
    if (used.contains(row)) continue;
    problems.emplace_back(
        Phrase("test/qemu/kernel_series_off.txt has the row ", row,
               ", which matches no test that opts out of its variants"),
        Phrase("delete the row"), Rule("test/qemu/kernel_series_off.txt"));
  }
  return problems;
}

absl::btree_set<std::string> FitsAsItIs(
    const absl::btree_map<std::string, GuestRule> &rules,
    const std::vector<NeedRow> &rows) {
  absl::btree_set<std::string> needy = Needy(rules, rows);
  absl::btree_set<std::string> fit;
  for (const auto &[label, rule] : rules) {
    if (IsGuestTest(rule) && !needy.contains(label)) {
      fit.insert(label);
    }
  }
  return fit;
}

absl::btree_set<std::string> WithNeeds(
    const absl::btree_map<std::string, GuestRule> &rules,
    const std::vector<NeedRow> &rows) {
  return Needy(rules, rows);
}

}  // namespace dcfs
