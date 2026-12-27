// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/tree_checks.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "groundrules/refusal.h"

namespace dcfs {

std::vector<Refusal> CheckTreeChecksList(
    const std::vector<std::string> &matching,
    const std::vector<std::string> &suite) {
  std::vector<Refusal> problems;
  absl::flat_hash_set<std::string> matched(matching.begin(), matching.end());
  absl::flat_hash_set<std::string> listed;
  for (const std::string &label : suite) {
    if (!listed.insert(label).second) {
      problems.emplace_back(
          Phrase("TREE_CHECKS lists ", label, " twice"),
          Phrase("remove one of the two entries from TREE_CHECKS in "
                 "tools/BUILD.bazel"),
          Rule("tools/BUILD.bazel"));
    } else if (!matched.contains(label)) {
      problems.emplace_back(
          Phrase("TREE_CHECKS lists ", label,
                 ", which does not meet the criterion (it reads no genquery "
                 "and no tree-wide filegroup, or is no test of the tree)"),
          Phrase("remove ", label, " from TREE_CHECKS in tools/BUILD.bazel"),
          Rule("tools/BUILD.bazel"));
    }
  }
  for (const std::string &label : matching) {
    if (!listed.contains(label)) {
      problems.emplace_back(
          Phrase("test ", label,
                 " judges the whole tree and is not in TREE_CHECKS "
                 "(tools/BUILD.bazel), so //tools:tree_checks skips it"),
          Phrase("add ", label, " to TREE_CHECKS in tools/BUILD.bazel"),
          Rule("tools/BUILD.bazel"));
    }
  }
  return problems;
}

namespace {

// The text of the first attribute ` key="..."` of an XML line, unescaped.
std::string Attribute(std::string_view line, std::string_view key) {
  std::string open = absl::StrCat(" ", key, "=\"");
  size_t start = line.find(open);
  if (start == std::string_view::npos) return "";
  size_t from = start + open.size();
  size_t end = line.find('"', from);
  return absl::StrReplaceAll(
      line.substr(from, end - from),
      {{"&quot;", "\""}, {"&lt;", "<"}, {"&gt;", ">"}, {"&amp;", "&"}});
}

}  // namespace

namespace {

// A label of `rule`, read inside the list `list` ("" outside any).
void AddLabel(TreeRule *rule, std::string_view list, std::string value) {
  if (list == "deps") {
    rule->deps.push_back(std::move(value));
    return;
  }
  if (list == "data") rule->data.push_back(value);
  rule->inputs.push_back(std::move(value));
}

}  // namespace

TreeInputs ReadTreeInputs(std::string_view xml) {
  TreeInputs inputs;
  TreeRule *rule = nullptr;
  std::string list;
  for (std::string_view raw : absl::StrSplit(xml, '\n')) {
    std::string_view line = absl::StripAsciiWhitespace(raw);
    if (absl::StartsWith(line, "<source-file ")) {
      inputs.source_files.insert(Attribute(line, "name"));
    } else if (absl::StartsWith(line, "<rule ")) {
      rule = &inputs.rules[Attribute(line, "name")];
      rule->kind = Attribute(line, "class");
    } else if (line == "</rule>") {
      rule = nullptr;
    } else if (line == "</list>") {
      list.clear();
    } else if (rule == nullptr) {
      continue;
    } else if (absl::StartsWith(line, "<list ") &&
               !absl::EndsWith(line, "/>")) {
      list = Attribute(line, "name");
    } else if (absl::StartsWith(line, "<label ")) {
      AddLabel(rule, list, Attribute(line, "value"));
    }
  }
  return inputs;
}

namespace {

std::string PackageOf(const std::string &label) {
  return label.substr(0, label.find(':'));
}

// A label to follow and whether it was met as a dependency (code that is
// linked) and not as an input (a file to read, or a rule that stands for
// files).
using Step = std::pair<std::string, bool>;

void Push(const std::vector<std::string> &labels, bool as_dep,
          std::vector<Step> *pending) {
  for (const std::string &label : labels) pending->emplace_back(label, as_dep);
}

// What follows from `rule`, met as `as_dep` says; `is_root` for the test
// itself.
void Follow(const TreeRule &rule, bool as_dep, bool is_root,
            std::vector<Step> *pending) {
  if (rule.kind == "alias") {
    // Another name for its `actual`, met the way the alias was.
    Push(rule.inputs, as_dep, pending);
  } else if (as_dep) {
    if (!absl::EndsWith(rule.kind, "_library")) return;
    Push(rule.data, false, pending);
    Push(rule.deps, true, pending);
  } else if (is_root) {
    Push(rule.inputs, false, pending);
    Push(rule.deps, true, pending);
  } else if (rule.kind == "filegroup") {
    Push(rule.inputs, false, pending);
  }
}

}  // namespace

absl::btree_set<std::string> ReachedPackages(const TreeInputs &inputs,
                                             const std::string &label) {
  absl::btree_set<std::string> packages;
  absl::btree_set<Step> seen;
  std::vector<Step> pending = {{label, false}};
  while (!pending.empty()) {
    Step step = pending.back();
    pending.pop_back();
    if (!seen.insert(step).second) continue;
    const auto &[next, as_dep] = step;
    auto found = inputs.rules.find(next);
    if (found != inputs.rules.end()) {
      Follow(found->second, as_dep, next == label, &pending);
    } else if (!as_dep && inputs.source_files.contains(next)) {
      packages.insert(PackageOf(next));
    }
  }
  return packages;
}

absl::btree_map<std::string, absl::btree_set<std::string>> TestsReaching(
    const TreeInputs &inputs) {
  absl::btree_map<std::string, absl::btree_set<std::string>> tests;
  for (const auto &[label, rule] : inputs.rules) {
    if (absl::EndsWith(rule.kind, "_test")) {
      tests[label] = ReachedPackages(inputs, label);
    }
  }
  return tests;
}

absl::btree_set<std::string> TreeWideTests(const TreeInputs &inputs) {
  absl::btree_set<std::string> wide;
  for (const auto &[label, packages] : TestsReaching(inputs)) {
    if (packages.size() >= kTreeWidePackages) wide.insert(label);
  }
  return wide;
}

absl::btree_map<std::string, std::string> ReadTreeWideList(
    std::string_view contents, std::vector<Refusal> *problems) {
  absl::btree_map<std::string, std::string> rows;
  for (std::string_view raw :
       absl::StrSplit(contents, '\n', absl::SkipEmpty())) {
    std::string_view line = absl::StripAsciiWhitespace(raw);
    if (line.empty() || absl::StartsWith(line, "#")) continue;
    size_t bar = line.find('|');
    std::string label(absl::StripAsciiWhitespace(line.substr(0, bar)));
    std::string reason(bar == std::string_view::npos
                           ? ""
                           : absl::StripAsciiWhitespace(line.substr(bar + 1)));
    if (reason.empty()) {
      problems->emplace_back(
          Phrase("tools/tree_wide_tests.txt: ", label, " has no reason"),
          Phrase("write `", label, " | what it reads instead of the tree`"),
          Rule("tools/tree_wide_tests.txt"));
    } else if (!rows.emplace(label, reason).second) {
      problems->emplace_back(
          Phrase("tools/tree_wide_tests.txt lists ", label, " twice"),
          Phrase("remove one of the two rows"),
          Rule("tools/tree_wide_tests.txt"));
    }
  }
  return rows;
}

std::vector<Refusal> CheckTreeWideTests(
    const TreeInputs &inputs, const std::vector<std::string> &suite,
    const absl::btree_map<std::string, std::string> &listed) {
  std::vector<Refusal> problems;
  absl::flat_hash_set<std::string> in_suite(suite.begin(), suite.end());
  absl::btree_map<std::string, absl::btree_set<std::string>> reached =
      TestsReaching(inputs);
  for (const auto &[label, packages] : reached) {
    if (packages.size() >= kTreeWidePackages && !in_suite.contains(label) &&
        !listed.contains(label)) {
      problems.emplace_back(
          Phrase("test ", label, " reaches the source files of ",
                 packages.size(), " packages (", absl::StrJoin(packages, ", "),
                 ") and is not in TREE_CHECKS"),
          Phrase("if its result depends on files across the tree, add ", label,
                 " to TREE_CHECKS (tools/BUILD.bazel); if it reads only the "
                 "files it names, narrow its srcs and data to fewer than ",
                 kTreeWidePackages, " packages"),
          Rule("tools/BUILD.bazel"));
    }
  }
  for (const auto &row : listed) {
    const std::string &label = row.first;
    auto test = reached.find(label);
    if (test == reached.end()) {
      problems.emplace_back(Phrase("tools/tree_wide_tests.txt lists ", label,
                                   ", which is no test of the tree"),
                            Phrase("remove the row of ", label,
                                   " from tools/tree_wide_tests.txt"),
                            Rule("tools/tree_wide_tests.txt"));
    } else if (test->second.size() < kTreeWidePackages) {
      problems.emplace_back(
          Phrase("tools/tree_wide_tests.txt lists ", label, ", which reaches ",
                 test->second.size(), " package(s), fewer than ",
                 kTreeWidePackages),
          Phrase("remove the row of ", label,
                 " from tools/tree_wide_tests.txt"),
          Rule("tools/tree_wide_tests.txt"));
    } else if (in_suite.contains(label)) {
      problems.emplace_back(Phrase("tools/tree_wide_tests.txt lists ", label,
                                   ", which is in TREE_CHECKS"),
                            Phrase("remove the row of ", label,
                                   " from tools/tree_wide_tests.txt"),
                            Rule("tools/tree_wide_tests.txt"));
    }
  }
  return problems;
}

}  // namespace dcfs
