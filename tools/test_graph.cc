// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/test_graph.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "dcfs/status.h"

namespace dcfs::test_first {
namespace {

// The XML Bazel 9.2.0 writes for `--output=xml` (read from a built genquery of
// this repository): a <rule> at four spaces' indent, its attributes at eight
// and a list's labels at twelve, one element per line.
constexpr std::string_view kRuleOpen = "    <rule ";
constexpr std::string_view kRuleClose = "    </rule>";
constexpr std::string_view kAttributeIndent = "        ";
constexpr std::string_view kItemIndent = "            ";
constexpr std::string_view kSrcsOpen = "<list name=\"srcs\">";
constexpr std::string_view kGeneratorName = "<string name=\"generator_name\"";
constexpr std::string_view kTestonly = "<boolean name=\"testonly\"";
constexpr std::string_view kRuleInput = "<rule-input name=\"";
constexpr std::string_view kLabelItem = "<label value=\"";

// Bazel emits complete XML attributes, with quotes inside values escaped.
// `rest` starts after the opening quote; its closing quote ends the value.
std::string Unquoted(std::string_view rest) {
  return absl::StrReplaceAll(rest.substr(0, rest.find('"')), {{"&quot;", "\""},
                                                              {"&apos;", "'"},
                                                              {"&lt;", "<"},
                                                              {"&gt;", ">"},
                                                              {"&amp;", "&"}});
}

// The XML value after `marker`, or nullopt when that attribute is absent.
std::optional<std::string> QuotedAfter(std::string_view line,
                                       std::string_view marker) {
  size_t at = line.find(marker);
  if (at == std::string_view::npos) return std::nullopt;
  return Unquoted(line.substr(at + marker.size()));
}

// The package of a label: the text between `//` and the colon.
std::string_view PackageOf(std::string_view label) {
  label.remove_prefix(std::min<size_t>(2, label.size()));
  return label.substr(0, label.find(':'));
}

std::vector<std::string> Sorted(const absl::flat_hash_set<std::string> &set) {
  std::vector<std::string> out(set.begin(), set.end());
  absl::c_sort(out);
  return out;
}

}  // namespace

// Reads the lines of the XML into the graph's rules, one at a time.
struct TestGraph::RuleReader {
  TestGraph &graph;
  Rule *rule = nullptr;  // the rule being read, between its <rule> and </rule>
  bool in_srcs = false;  // inside that rule's srcs list

  // An attribute line of the rule (at eight spaces' indent, `line` without it).
  void Attribute(std::string_view line) {
    in_srcs = line == kSrcsOpen;
    if (line.starts_with(kGeneratorName)) {
      rule->generator = QuotedAfter(line, " value=\"").value_or("");
    } else if (line.starts_with(kTestonly)) {
      rule->testonly = absl::StrContains(line, "value=\"true\"");
    } else if (line.starts_with(kRuleInput)) {
      rule->inputs.push_back(Unquoted(line.substr(kRuleInput.size())));
    }
  }

  absl::Status Line(std::string_view line) {
    if (line.starts_with(kRuleOpen)) {
      std::optional<std::string> name = QuotedAfter(line, " name=\"");
      if (!name.has_value()) {
        return InternalErrorBuilder() << "a <rule> with no name: " << line;
      }
      rule = &graph.rules_[*std::move(name)];
    } else if (line.starts_with(kRuleClose)) {
      rule = nullptr;
    } else if (rule == nullptr) {
      return absl::OkStatus();
    } else if (in_srcs && line.starts_with(kItemIndent)) {
      if (std::optional<std::string> src = QuotedAfter(line, kLabelItem)) {
        rule->srcs.push_back(*std::move(src));
      }
    } else {
      // Every remaining line inside a rule has at least attribute indentation
      // in Bazel's XML layout above (including unconsumed list items).
      Attribute(line.substr(kAttributeIndent.size()));
    }
    return absl::OkStatus();
  }
};

absl::Status TestGraph::ReadRules(std::string_view xml) {
  RuleReader reader = {.graph = *this};
  for (std::string_view line : absl::StrSplit(xml, '\n')) {
    RETURN_IF_ERROR(reader.Line(line));
  }
  for (const auto &[name, parsed] : rules_) {
    for (const std::string &input : parsed.inputs) {
      users_[input].push_back(name);
    }
    for (const std::string &src : parsed.srcs) {
      by_source_[src].push_back(name);
    }
  }
  return absl::OkStatus();
}

absl::Status TestGraph::ReadTests(std::string_view test_list) {
  for (std::string_view line :
       absl::StrSplit(test_list, '\n', absl::SkipEmpty())) {
    line = absl::StripAsciiWhitespace(line);
    if (!rules_.contains(line)) {
      return InternalErrorBuilder()
             << "the test " << line << " is not in the test graph";
    }
    tests_.emplace(line);
  }
  if (tests_.empty()) {
    return InternalErrorBuilder() << "the test list names no test";
  }
  return absl::OkStatus();
}

absl::StatusOr<TestGraph> TestGraph::Parse(std::string_view xml,
                                           std::string_view test_list) {
  TestGraph graph;
  RETURN_IF_ERROR(graph.ReadRules(xml));
  RETURN_IF_ERROR(graph.ReadTests(test_list));
  return graph;
}

std::vector<std::string> TestGraph::TestsReading(
    const std::vector<std::string> &labels) const {
  // Upwards from the labels, through the rules that list each as an input.
  absl::flat_hash_set<std::string> seen(labels.begin(), labels.end());
  std::vector<std::string> pending(labels.begin(), labels.end());
  while (!pending.empty()) {
    std::string label = std::move(pending.back());
    pending.pop_back();
    auto users = users_.find(label);
    if (users == users_.end()) continue;
    for (const std::string &user : users->second) {
      if (seen.insert(user).second) pending.push_back(user);
    }
  }
  absl::flat_hash_set<std::string> found;
  for (const std::string &test : tests_) {
    if (seen.contains(test)) found.insert(test);
  }
  return Sorted(found);
}

std::vector<std::string> TestGraph::TestsListing(
    const std::vector<std::string> &labels) const {
  absl::flat_hash_set<std::string> found;
  for (const std::string &label : labels) {
    auto holders = users_.find(label);
    if (holders == users_.end()) continue;
    for (const std::string &holder : holders->second) {
      AddTestsHolding(holder, found);
    }
  }
  return Sorted(found);
}

void TestGraph::AddTestsHolding(const std::string &holder,
                                absl::flat_hash_set<std::string> &found) const {
  if (tests_.contains(holder)) {
    found.insert(holder);
    return;
  }
  const Rule &rule = rules_.at(holder);
  if (rule.generator.empty()) return;
  for (const std::string &test : tests_) {
    const Rule &candidate = rules_.at(test);
    if (candidate.generator == rule.generator &&
        PackageOf(test) == PackageOf(holder) &&
        absl::c_linear_search(candidate.inputs, holder)) {
      found.insert(test);
    }
  }
}

std::vector<std::string> TestGraph::TestsWithSource(
    const std::vector<std::string> &labels) const {
  absl::flat_hash_set<std::string> found;
  for (const std::string &label : labels) {
    auto holders = by_source_.find(label);
    if (holders == by_source_.end()) continue;
    for (const std::string &holder : holders->second) {
      const Rule &rule = rules_.at(holder);
      // The test itself, or a test that depends on the holder and is from
      // the same macro call (qemu_cc_test's binary): a lint-style test
      // generated beside the holder has no edge to it.
      for (const std::string &test : tests_) {
        const Rule &candidate = rules_.at(test);
        if (test == holder ||
            (!rule.generator.empty() && candidate.generator == rule.generator &&
             PackageOf(test) == PackageOf(holder) &&
             absl::c_linear_search(candidate.inputs, holder))) {
          found.insert(test);
        }
      }
    }
  }
  return Sorted(found);
}

std::vector<std::string> TestGraph::TestsOfPackages(
    const std::vector<std::string> &packages) const {
  absl::flat_hash_set<std::string_view> wanted(packages.begin(),
                                               packages.end());
  absl::flat_hash_set<std::string> found;
  for (const std::string &test : tests_) {
    if (wanted.contains(PackageOf(test))) found.insert(test);
  }
  return Sorted(found);
}

std::vector<std::string> TestGraph::TestsReachingPackages(
    const std::vector<std::string> &packages) const {
  absl::flat_hash_set<std::string_view> wanted(packages.begin(),
                                               packages.end());
  std::vector<std::string> labels;
  for (const auto &[label, rule] : rules_) {
    if (wanted.contains(PackageOf(label))) labels.push_back(label);
  }
  return TestsReading(labels);
}

std::vector<std::string> TestGraph::NonTestUsers(std::string_view label) const {
  absl::flat_hash_set<std::string> found;
  auto users = users_.find(label);
  if (users == users_.end()) return {};
  for (const std::string &user : users->second) {
    if (user != label && !tests_.contains(user) && !rules_.at(user).testonly) {
      found.insert(user);
    }
  }
  return Sorted(found);
}

}  // namespace dcfs::test_first
