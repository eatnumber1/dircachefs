// SPDX-License-Identifier: MIT
#include "tools/test_graph.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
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

// The text between `marker` and the next quote of `line`, with the XML
// entities of an attribute value undone; nullopt when `line` has no `marker`.
std::optional<std::string> QuotedAfter(std::string_view line,
                                       std::string_view marker) {
  const size_t at = line.find(marker);
  if (at == std::string_view::npos) return std::nullopt;
  std::string_view rest = line.substr(at + marker.size());
  const size_t end = rest.find('"');
  if (end == std::string_view::npos) return std::nullopt;
  return absl::StrReplaceAll(rest.substr(0, end), {{"&quot;", "\""},
                                                   {"&apos;", "'"},
                                                   {"&lt;", "<"},
                                                   {"&gt;", ">"},
                                                   {"&amp;", "&"}});
}

// The package of a label: the text between `//` and the colon.
std::string_view PackageOf(std::string_view label) {
  label.remove_prefix(std::min<size_t>(2, label.size()));
  return label.substr(0, label.find(':'));
}

std::vector<std::string> Sorted(const absl::flat_hash_set<std::string> &set) {
  std::vector<std::string> out(set.begin(), set.end());
  std::sort(out.begin(), out.end());
  return out;
}

}  // namespace

absl::StatusOr<TestGraph> TestGraph::Parse(std::string_view xml,
                                           std::string_view test_list) {
  TestGraph graph;
  Rule *rule = nullptr;
  std::string rule_name;
  bool in_srcs = false;
  for (std::string_view line : absl::StrSplit(xml, '\n')) {
    if (line.starts_with(kRuleOpen)) {
      std::optional<std::string> name = QuotedAfter(line, " name=\"");
      if (!name.has_value()) {
        return InternalErrorBuilder() << "a <rule> with no name: " << line;
      }
      rule_name = *std::move(name);
      rule = &graph.rules_[rule_name];
      in_srcs = false;
    } else if (line.starts_with(kRuleClose)) {
      rule = nullptr;
    } else if (rule == nullptr) {
      continue;
    } else if (line.starts_with(kItemIndent) && in_srcs) {
      if (std::optional<std::string> src = QuotedAfter(line, kLabelItem)) {
        rule->srcs.push_back(*std::move(src));
      }
    } else if (line.starts_with(kAttributeIndent)) {
      line.remove_prefix(kAttributeIndent.size());
      in_srcs = line == kSrcsOpen;
      if (line.starts_with(kGeneratorName)) {
        rule->generator = QuotedAfter(line, " value=\"").value_or("");
      } else if (line.starts_with(kTestonly)) {
        rule->testonly = line.find("value=\"true\"") != std::string_view::npos;
      } else if (line.starts_with(kRuleInput)) {
        if (std::optional<std::string> input = QuotedAfter(line, kRuleInput)) {
          rule->inputs.push_back(*std::move(input));
        }
      }
    }
  }
  for (const auto &[name, parsed] : graph.rules_) {
    for (const std::string &input : parsed.inputs) {
      graph.users_[input].push_back(name);
    }
    for (const std::string &src : parsed.srcs) {
      graph.by_source_[src].push_back(name);
    }
  }
  for (std::string_view line :
       absl::StrSplit(test_list, '\n', absl::SkipEmpty())) {
    line = absl::StripAsciiWhitespace(line);
    if (!graph.rules_.contains(line)) {
      return InternalErrorBuilder()
             << "the test " << line << " is not in the test graph";
    }
    graph.tests_.emplace(line);
  }
  if (graph.tests_.empty()) {
    return InternalErrorBuilder() << "the test list names no test";
  }
  return graph;
}

std::vector<std::string> TestGraph::TestsReading(
    const std::vector<std::string> &labels) const {
  // Upwards from the labels, through the rules that list each as an input.
  absl::flat_hash_set<std::string> seen(labels.begin(), labels.end());
  std::vector<std::string> pending(labels.begin(), labels.end());
  while (!pending.empty()) {
    const std::string label = std::move(pending.back());
    pending.pop_back();
    const auto users = users_.find(label);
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

std::vector<std::string> TestGraph::TestsWithSource(
    const std::vector<std::string> &labels) const {
  absl::flat_hash_set<std::string> found;
  for (const std::string &label : labels) {
    const auto holders = by_source_.find(label);
    if (holders == by_source_.end()) continue;
    for (const std::string &holder : holders->second) {
      const Rule &rule = rules_.at(holder);
      // The tests of the same macro call, in the holder's package.
      for (const std::string &test : tests_) {
        if (test == holder ||
            (!rule.generator.empty() &&
             rules_.at(test).generator == rule.generator &&
             PackageOf(test) == PackageOf(holder))) {
          found.insert(test);
        }
      }
    }
  }
  return Sorted(found);
}

std::vector<std::string> TestGraph::TestsOfPackages(
    const std::vector<std::string> &packages) const {
  const absl::flat_hash_set<std::string_view> wanted(packages.begin(),
                                                     packages.end());
  absl::flat_hash_set<std::string> found;
  for (const std::string &test : tests_) {
    if (wanted.contains(PackageOf(test))) found.insert(test);
  }
  return Sorted(found);
}

std::vector<std::string> TestGraph::NonTestUsers(std::string_view label) const {
  absl::flat_hash_set<std::string> found;
  const auto users = users_.find(label);
  if (users == users_.end()) return {};
  for (const std::string &user : users->second) {
    if (user != label && !tests_.contains(user) &&
        !rules_.at(user).testonly) {
      found.insert(user);
    }
  }
  return Sorted(found);
}

}  // namespace dcfs::test_first
