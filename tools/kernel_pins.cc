// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/kernel_pins.h"

#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "tools/guest_test_graph.h"

namespace dcfs {
namespace {

constexpr std::string_view kRule = "docs/rules/style/kernel-fact-pins.md";

bool IsIdentifierChar(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

// The identifier at the start of `text`, "" if none.
std::string_view IdentifierAt(std::string_view text) {
  size_t end = 0;
  while (end < text.size() && IsIdentifierChar(text[end])) ++end;
  if (end == 0 || std::isdigit(static_cast<unsigned char>(text[0])) != 0) {
    return {};
  }
  return text.substr(0, end);
}

// The path of a label's file: //a/b:c/d is a/b/c/d.
std::string PathOfLabel(std::string_view label) {
  absl::ConsumePrefix(&label, "//");
  std::pair<std::string_view, std::string_view> parts =
      absl::StrSplit(label, absl::MaxSplits(':', 1));
  if (parts.first.empty()) return std::string(parts.second);
  return absl::StrCat(parts.first, "/", parts.second);
}

std::string KernelLabelOf(const Kernels &kernels, const std::string &name) {
  if (name == kernels.default_name) return "@bedrock//test/env:kernel";
  return absl::StrCat("@bedrock//test/env:kernel_", name);
}

// The UML kernel of the same release, which a UML guest names instead.
std::string UmlKernelLabelOf(const std::string &name) {
  return absl::StrCat("@bedrock//third_party/linux:uml_", name);
}

// The labels a rule reaches by any input, itself included. A guest target's
// closure holds its binary and everything the binary links, its image, and
// whatever else it names.
class Reach {
 public:
  explicit Reach(const absl::btree_map<std::string, GuestRule> &rules)
      : rules_(rules) {}

  const absl::flat_hash_set<std::string> &Of(const std::string &label) {
    auto found = closures_.find(label);
    if (found != closures_.end()) return found->second;
    absl::flat_hash_set<std::string> seen;
    std::vector<std::string> pending = {label};
    while (!pending.empty()) {
      std::string next = std::move(pending.back());
      pending.pop_back();
      if (!seen.insert(next).second) continue;
      auto rule = rules_.find(next);
      if (rule == rules_.end()) continue;
      pending.insert(pending.end(), rule->second.inputs.begin(),
                     rule->second.inputs.end());
    }
    return closures_.emplace(label, std::move(seen)).first->second;
  }

 private:
  const absl::btree_map<std::string, GuestRule> &rules_;
  absl::flat_hash_map<std::string, absl::flat_hash_set<std::string>> closures_;
};

// Whether googletest is told which cases to run: a `--gtest_filter` in the
// arguments or GTEST_FILTER in the environment. The check does not evaluate a
// filter, so a target that has one is not taken to run any one case.
bool HasGtestFilter(const GuestRule &rule) {
  return rule.env_names.contains("GTEST_FILTER") ||
         absl::c_any_of(rule.args, [](const std::string &arg) {
           return absl::StrContains(arg, "gtest_filter");
         });
}

// A guest target on a kernel, with what the pins ask of it.
struct Target {
  std::string label;
  std::string kernel;
  std::string dcfs;  // the first label of dcfs it reaches, "" if none
};

// The guest targets: rules named by a kernel label, QEMU's or UML's, among
// their inputs.
std::vector<Target> GuestTargets(
    const absl::btree_map<std::string, GuestRule> &rules, Reach &reach,
    const KernelPinWorld &world) {
  std::vector<Target> targets;
  for (const auto &[label, rule] : rules) {
    if (!absl::EndsWith(rule.kind, "_test")) continue;
    for (const std::string &kernel : world.kernels.names) {
      if (!absl::c_linear_search(rule.inputs,
                                 KernelLabelOf(world.kernels, kernel)) &&
          !absl::c_linear_search(rule.inputs, UmlKernelLabelOf(kernel))) {
        continue;
      }
      const absl::flat_hash_set<std::string> &closure = reach.Of(label);
      auto dcfs = absl::c_find_if(world.dcfs, [&](const std::string &name) {
        return closure.contains(name);
      });
      targets.push_back({.label = label,
                         .kernel = kernel,
                         .dcfs = dcfs == world.dcfs.end() ? "" : *dcfs});
    }
  }
  return targets;
}

// The labels of the rules that hold a file in their srcs or hdrs, by the
// file's path.
using Holders =
    absl::flat_hash_map<std::string, absl::flat_hash_set<std::string>>;

Holders HoldersIn(const absl::btree_map<std::string, GuestRule> &rules) {
  Holders holders;
  for (const auto &[label, rule] : rules) {
    for (const std::vector<std::string> *files : {&rule.srcs, &rule.hdrs}) {
      for (const std::string &file : *files) {
        holders[PathOfLabel(file)].insert(label);
      }
    }
  }
  return holders;
}

// Why a kernel has no target that runs the case: "" if one does.
struct KernelVerdict {
  bool holds = false;     // a guest target on it holds the case
  bool native = false;    // one of those reaches no dcfs and filters no case
  bool runs = false;      // and a landing or a night runs it
  bool filtered = false;  // one that reaches no dcfs passes a gtest filter
  std::string reaches;    // a label of dcfs a holder reaches
};

// Whether a landing or every night runs the target.
bool RunsOnItsOwn(const std::string &label, const GuestRule &rule,
                  const KernelPinWorld &world) {
  return !absl::c_linear_search(rule.tags, "manual") ||
         world.run_every_night.contains(label);
}

std::string Reason(const KernelVerdict &verdict) {
  if (!verdict.holds) return "no guest target on it holds the case";
  if (!verdict.native && verdict.filtered) {
    return "every target on it that holds the case without dcfs passes a "
           "--gtest_filter (or GTEST_FILTER), which this check does not "
           "evaluate, so it cannot tell the case is run";
  }
  if (!verdict.native) {
    return absl::StrCat("every target on it that holds the case reaches ",
                        verdict.reaches);
  }
  return "its targets there are manual and no job runs them every night";
}

// Whether the target, or a rule of its closure that holds the case, tells
// googletest which cases to run.
bool FiltersCases(const std::string &label,
                  const absl::btree_map<std::string, GuestRule> &rules,
                  const absl::flat_hash_set<std::string> &closure,
                  const absl::flat_hash_set<std::string> &holders) {
  if (HasGtestFilter(rules.at(label))) return true;
  return absl::c_any_of(holders, [&](const std::string &name) {
    return closure.contains(name) && HasGtestFilter(rules.at(name));
  });
}

// What each kernel has of the case `files` define: the verdicts of the guest
// targets that hold it.
absl::btree_map<std::string, KernelVerdict> VerdictsOf(
    const std::vector<std::string> &files, const std::vector<Target> &targets,
    const absl::btree_map<std::string, GuestRule> &rules,
    const Holders &holders_of, Reach &reach, const KernelPinWorld &world) {
  absl::flat_hash_set<std::string> holders;
  for (const std::string &file : files) {
    auto found = holders_of.find(file);
    if (found == holders_of.end()) continue;
    holders.insert(found->second.begin(), found->second.end());
  }
  absl::btree_map<std::string, KernelVerdict> verdicts;
  for (const std::string &kernel : world.kernels.names) verdicts[kernel];
  for (const Target &target : targets) {
    const absl::flat_hash_set<std::string> &closure = reach.Of(target.label);
    if (!absl::c_any_of(holders, [&](const std::string &label) {
          return closure.contains(label);
        })) {
      continue;
    }
    KernelVerdict &verdict = verdicts[target.kernel];
    verdict.holds = true;
    if (!target.dcfs.empty()) {
      verdict.reaches = target.dcfs;
      continue;
    }
    if (FiltersCases(target.label, rules, closure, holders)) {
      verdict.filtered = true;
      continue;
    }
    verdict.native = true;
    verdict.runs = verdict.runs ||
                   RunsOnItsOwn(target.label, rules.at(target.label), world);
  }
  return verdicts;
}

// Why the name of a pin cannot be one of a case that runs: "" if it can.
std::string RefusalOfName(const PinnedCase &pin) {
  if (pin.name.empty()) {
    return absl::StrCat(
        pin.place,
        ": Pinned: has no case name, or a comma at the end of its line; "
        "fix: the names go on the one line after it, `Suite.Case, "
        "Suite.Case`; see ",
        kRule);
  }
  if (absl::StartsWith(pin.name, "DISABLED_") ||
      absl::StrContains(pin.name, ".DISABLED_")) {
    return absl::StrCat(
        pin.place, ": Pinned: ", pin.name,
        " is DISABLED_, which googletest never runs; fix: keep the "
        "reference, and pin a case that runs, or write `Read, not pinned: "
        "WHAT`; see ",
        kRule);
  }
  return "";
}

// The labels of the dcfs set that the graph lacks, as problems.
std::vector<std::string> StaleLabels(
    const absl::btree_map<std::string, GuestRule> &rules,
    const KernelPinWorld &world) {
  std::vector<std::string> problems;
  for (const std::string &label : world.dcfs) {
    if (rules.contains(label)) continue;
    problems.push_back(absl::StrCat(
        "tools/kernel_fact_dcfs.txt: ", label,
        " is not in the graph; fix: delete it from the file, or name the "
        "label dcfs has now: a native case is judged against this set, "
        "which must not go stale into silence"));
  }
  return problems;
}

}  // namespace

namespace {

// The length of the `Suite.Case` at the start of `text`, 0 if none.
size_t CaseNameLength(std::string_view text) {
  std::string_view suite = IdentifierAt(text);
  if (suite.empty() || suite.size() >= text.size() ||
      text[suite.size()] != '.') {
    return 0;
  }
  std::string_view name = IdentifierAt(text.substr(suite.size() + 1));
  return name.empty() ? 0 : suite.size() + 1 + name.size();
}

// The pins of the text after a `Pinned:`: its names, comma separated, then
// an entry with no name where there is none, or where a comma ends the line
// (the form half refuses the same; a name that went on over the break is one
// the graph would not check).
void AddPinsOfLine(std::string_view rest, const std::string &place,
                   std::vector<PinnedCase> &pins) {
  bool any = false;
  do {
    rest = absl::StripLeadingAsciiWhitespace(rest);
    bool comma = absl::ConsumePrefix(&rest, ",");
    rest = absl::StripLeadingAsciiWhitespace(rest);
    size_t length = CaseNameLength(rest);
    if (length == 0) {
      if (comma || !any) pins.push_back({.name = "", .place = place});
      return;
    }
    pins.push_back(
        {.name = std::string(rest.substr(0, length)), .place = place});
    any = true;
    rest.remove_prefix(length);
  } while (!rest.empty());
}

}  // namespace

std::vector<PinnedCase> PinnedCasesOf(std::string_view path,
                                      std::string_view text) {
  constexpr std::string_view kMark = "Pinned:";
  std::vector<PinnedCase> pins;
  size_t number = 0;
  for (std::string_view raw : absl::StrSplit(text, '\n')) {
    ++number;
    std::string_view line = absl::StripLeadingAsciiWhitespace(raw);
    size_t at = line.find(kMark);
    if (at == std::string_view::npos) continue;
    AddPinsOfLine(line.substr(at + kMark.size()),
                  absl::StrCat(path, ":", number), pins);
  }
  return pins;
}

bool IsProductSource(std::string_view path) {
  return (absl::StartsWith(path, "dcfs/") ||
          absl::StartsWith(path, "bedrock/") ||
          absl::StartsWith(path, "fusewire/")) &&
         (absl::EndsWith(path, ".cc") || absl::EndsWith(path, ".h") ||
          absl::EndsWith(path, ".sql")) &&
         !absl::EndsWith(path, "_test.cc") &&
         !absl::StrContains(path, "/testonly/") &&
         !absl::StartsWith(path, "dcfs/released_schemas/");
}

std::vector<std::string> DefinedCasesOf(std::string_view text) {
  std::vector<std::string> cases;
  size_t offset = 0;
  for (std::string_view raw : absl::StrSplit(text, '\n')) {
    std::string_view line = absl::StripLeadingAsciiWhitespace(raw);
    size_t line_start = static_cast<size_t>(line.data() - text.data());
    offset = line_start;
    for (std::string_view macro : {"TEST_F(", "TEST_P(", "TEST("}) {
      if (!absl::StartsWith(line, macro)) continue;
      // The arguments may go on to the next line: read from the text.
      std::string_view rest = text.substr(offset + macro.size());
      rest = absl::StripLeadingAsciiWhitespace(rest);
      std::string_view suite = IdentifierAt(rest);
      rest.remove_prefix(suite.size());
      rest = absl::StripLeadingAsciiWhitespace(rest);
      if (suite.empty() || !absl::ConsumePrefix(&rest, ",")) break;
      rest = absl::StripLeadingAsciiWhitespace(rest);
      std::string_view name = IdentifierAt(rest);
      if (!name.empty()) cases.push_back(absl::StrCat(suite, ".", name));
      break;
    }
  }
  return cases;
}

absl::btree_set<std::string> DcfsLabelsOf(std::string_view text) {
  absl::btree_set<std::string> labels;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    line = absl::StripAsciiWhitespace(line.substr(0, line.find('#')));
    if (!line.empty()) labels.emplace(line);
  }
  return labels;
}

ModuleCases ModuleCasesOf(std::string_view text) {
  ModuleCases module;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    if (absl::StartsWith(line, "#")) continue;
    if (absl::ConsumePrefix(&line, "kernels ")) {
      module.series = absl::StrSplit(line, ' ', absl::SkipEmpty());
    } else {
      module.cases.emplace(line);
    }
  }
  return module;
}

namespace {

// Whether the CI of fusewire or of bedrock runs the case, on every kernel.
bool AModuleHolds(
    const std::string &name,
    const absl::btree_map<std::string, std::vector<std::string>> &defined,
    const KernelPinWorld &world) {
  if (world.fusewire.contains(name)) return true;
  auto files = defined.find(name);
  return files != defined.end() &&
         absl::c_any_of(files->second, [&](const std::string &file) {
           return world.bedrock_tests.contains(file);
         });
}

}  // namespace

std::vector<std::string> KernelPinProblems(
    const std::vector<PinnedCase> &pins,
    const absl::btree_map<std::string, std::vector<std::string>> &defined,
    const absl::btree_map<std::string, GuestRule> &rules,
    const KernelPinWorld &world) {
  std::vector<std::string> problems = StaleLabels(rules, world);
  Reach reach(rules);
  std::vector<Target> targets = GuestTargets(rules, reach, world);
  Holders holders = HoldersIn(rules);
  for (const PinnedCase &pin : pins) {
    if (std::string refusal = RefusalOfName(pin); !refusal.empty()) {
      problems.push_back(std::move(refusal));
      continue;
    }
    if (AModuleHolds(pin.name, defined, world)) continue;
    auto files = defined.find(pin.name);
    if (files == defined.end()) {
      problems.push_back(absl::StrCat(
          pin.place, ": Pinned: ", pin.name,
          " names no case: there is no TEST, TEST_F or TEST_P of that name "
          "in the test sources or in fusewire's list; fix: keep the reference, "
          "and name the case "
          "that holds the fact now, or write `Read, not pinned: WHAT`; see ",
          kRule));
      continue;
    }
    std::vector<std::string> reasons;
    for (const auto &[kernel, verdict] :
         VerdictsOf(files->second, targets, rules, holders, reach, world)) {
      if (!verdict.runs) {
        reasons.push_back(absl::StrCat(kernel, ": ", Reason(verdict)));
      }
    }
    if (reasons.empty()) continue;
    problems.push_back(absl::StrCat(
        pin.place, ": Pinned: ", pin.name,
        " does not run without dcfs on every kernel (",
        absl::StrJoin(reasons, "; "),
        "); fix: keep the reference, and move the case to a target without "
        "dcfs that a landing or a night runs on each kernel, or write `Read, "
        "not pinned: WHAT`; see ",
        kRule));
  }
  return problems;
}

}  // namespace dcfs
