// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/tree_checks.h"

#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"

namespace dcfs {

std::vector<std::string> CheckTreeChecksList(
    const std::vector<std::string> &matching,
    const std::vector<std::string> &suite) {
  std::vector<std::string> problems;
  absl::flat_hash_set<std::string> matched(matching.begin(), matching.end());
  absl::flat_hash_set<std::string> listed;
  for (const std::string &label : suite) {
    if (!listed.insert(label).second) {
      problems.push_back(
          absl::StrCat("TREE_CHECKS lists ", label, " twice: remove one"));
    } else if (!matched.contains(label)) {
      problems.push_back(absl::StrCat(
          "TREE_CHECKS lists ", label,
          ", which does not meet the criterion (it reads no genquery and no "
          "tree-wide filegroup, or is no test of the tree): remove it"));
    }
  }
  for (const std::string &label : matching) {
    if (!listed.contains(label)) {
      problems.push_back(
          absl::StrCat(label,
                       " judges the whole tree and is not in TREE_CHECKS "
                       "(tools/BUILD.bazel), so //tools:tree_checks "
                       "skips it: add it"));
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

TreeInputs ReadTreeInputs(std::string_view xml) {
  TreeInputs inputs;
  TreeRule *rule = nullptr;
  bool in_deps = false;
  for (std::string_view raw : absl::StrSplit(xml, '\n')) {
    std::string_view line = absl::StripAsciiWhitespace(raw);
    if (absl::StartsWith(line, "<rule ")) {
      rule = &inputs.rules[Attribute(line, "name")];
      rule->kind = Attribute(line, "class");
    } else if (absl::StartsWith(line, "<source-file ")) {
      inputs.source_files.insert(Attribute(line, "name"));
    } else if (line == "</rule>") {
      rule = nullptr;
    } else if (rule != nullptr && absl::StartsWith(line, "<list ") &&
               !absl::EndsWith(line, "/>")) {
      in_deps = Attribute(line, "name") == "deps";
    } else if (line == "</list>") {
      in_deps = false;
    } else if (rule != nullptr && !in_deps &&
               absl::StartsWith(line, "<label ")) {
      rule->inputs.push_back(Attribute(line, "value"));
    }
  }
  return inputs;
}

namespace {

std::string PackageOf(const std::string &label) {
  return label.substr(0, label.find(':'));
}

}  // namespace

std::set<std::string> ReachedPackages(const TreeInputs &inputs,
                                      const std::string &label) {
  std::set<std::string> packages;
  absl::flat_hash_set<std::string> seen;
  std::vector<std::string> pending = {label};
  while (!pending.empty()) {
    std::string next = pending.back();
    pending.pop_back();
    auto rule = inputs.rules.find(next);
    if (rule == inputs.rules.end() || !seen.insert(next).second) continue;
    for (const std::string &input : rule->second.inputs) {
      auto expanded = inputs.rules.find(input);
      if (expanded != inputs.rules.end()) {
        if (expanded->second.kind == "filegroup") pending.push_back(input);
      } else if (inputs.source_files.contains(input)) {
        packages.insert(PackageOf(input));
      }
    }
  }
  return packages;
}

std::map<std::string, std::set<std::string>> TestsReaching(
    const TreeInputs &inputs) {
  std::map<std::string, std::set<std::string>> tests;
  for (const auto &[label, rule] : inputs.rules) {
    if (absl::EndsWith(rule.kind, "_test")) {
      tests[label] = ReachedPackages(inputs, label);
    }
  }
  return tests;
}

std::set<std::string> TreeWideTests(const TreeInputs &inputs) {
  std::set<std::string> wide;
  for (const auto &[label, packages] : TestsReaching(inputs)) {
    if (packages.size() >= kTreeWidePackages) wide.insert(label);
  }
  return wide;
}

std::map<std::string, std::string> ReadTreeWideList(
    std::string_view contents, std::vector<std::string> *problems) {
  std::map<std::string, std::string> rows;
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
      problems->push_back(absl::StrCat(
          "tools/tree_wide_tests.txt: ", label,
          " has no reason: write `label | what it reads instead of the tree`"));
    } else if (!rows.emplace(label, reason).second) {
      problems->push_back(absl::StrCat("tools/tree_wide_tests.txt lists ",
                                       label, " twice: remove one"));
    }
  }
  return rows;
}

std::vector<std::string> CheckTreeWideTests(
    const TreeInputs &inputs, const std::vector<std::string> &suite,
    const std::map<std::string, std::string> &listed) {
  std::vector<std::string> problems;
  absl::flat_hash_set<std::string> in_suite(suite.begin(), suite.end());
  std::map<std::string, std::set<std::string>> reached = TestsReaching(inputs);
  for (const auto &[label, packages] : reached) {
    if (packages.size() >= kTreeWidePackages && !in_suite.contains(label) &&
        !listed.contains(label)) {
      problems.push_back(absl::StrCat(
          label, " reaches the source files of ", packages.size(),
          " packages (", absl::StrJoin(packages, ", "),
          ") and is not in TREE_CHECKS: if its result depends on files across "
          "the tree, add it to TREE_CHECKS (tools/BUILD.bazel); if it reads "
          "only the files it names, add `label | reason` to "
          "tools/tree_wide_tests.txt"));
    }
  }
  for (const auto &row : listed) {
    const std::string &label = row.first;
    auto test = reached.find(label);
    if (test == reached.end()) {
      problems.push_back(absl::StrCat("tools/tree_wide_tests.txt lists ", label,
                                      ", which is no test of the tree: "
                                      "remove the row"));
    } else if (test->second.size() < kTreeWidePackages) {
      problems.push_back(absl::StrCat("tools/tree_wide_tests.txt lists ", label,
                                      ", which reaches ", test->second.size(),
                                      " package(s), fewer than ",
                                      kTreeWidePackages, ": remove the row"));
    } else if (in_suite.contains(label)) {
      problems.push_back(
          absl::StrCat("tools/tree_wide_tests.txt lists ", label,
                       ", which is in TREE_CHECKS: remove the row"));
    }
  }
  return problems;
}

}  // namespace dcfs
