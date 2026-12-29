// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/graph_checks.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "checks/check_names.h"
#include "checks/source_tree.h"
#include "groundrules/refusal.h"
#include "groundrules/rule_file.h"
#include "re2/re2.h"
#include "tools/guest_test_graph.h"
#include "tools/rules_gen.h"

namespace dcfs {
namespace {

constexpr Rule kQemuRule("docs/rules/style/tests-in-qemu.md");
constexpr Rule kMechanizeRule("docs/rules/style/mechanize-rules.md");

// The source that opens /dev/fuse and mounts it.
constexpr std::string_view kKernelLayer = "//dcfs:main.cc";

// Bazel ends the name of each kind of test, and of nothing else, so.
bool IsTest(const GuestRule &rule) { return rule.kind.ends_with("_test"); }

// The labels that link each label.
using Users = absl::btree_map<std::string_view, std::vector<std::string_view>>;

Users UsersOf(const TestGraph &graph) {
  Users users;
  for (const auto &[label, rule] : graph) {
    for (const std::string &dep : rule.deps) users[dep].push_back(label);
    for (const std::string &dep : rule.implementation_deps) {
      users[dep].push_back(label);
    }
    if (rule.kind == "alias") users[rule.actual].push_back(label);
    if (absl::c_linear_search(rule.srcs, kKernelLayer)) {
      users[kKernelLayer].push_back(label);
    }
  }
  return users;
}

// The labels that link the kernel layer, by themselves or through another.
absl::btree_set<std::string_view> KernelLayerUsers(const TestGraph &graph) {
  Users users = UsersOf(graph);
  absl::btree_set<std::string_view> found;
  std::vector<std::string_view> left = {kKernelLayer};
  while (!left.empty()) {
    std::string_view label = left.back();
    left.pop_back();
    for (std::string_view user : users[label]) {
      if (found.insert(user).second) left.push_back(user);
    }
  }
  return found;
}

// Why `label` is no check, to follow it, or empty.
std::string WhyNoCheck(const SourceTree &tree, const TestGraph &graph,
                       const absl::btree_set<std::string> &checks,
                       std::string_view label) {
  if (IsBuildCheckOfBedrock(label) || IsOnlyRunByOthers(label)) return "";
  if (label.starts_with("//")) {
    auto rule = graph.find(OwnCheck(label));
    bool is_test = rule != graph.end() && IsTest(rule->second);
    return is_test ? "" : "which is no test of //tools:test_graph";
  }
  std::string_view name = label;
  if (absl::ConsumePrefix(&name, "repo_shape:")) {
    return checks.contains(name) ? ""
                                 : "which is no check of //tools/repo_shape";
  }
  if (absl::ConsumePrefix(&name, "style_matcher:")) {
    std::string query = absl::StrCat("tools/style_matchers/", name, ".query");
    return tree.IsFile(query)
               ? ""
               : absl::StrCat("which has no ", query, " in bedrock");
  }
  if (absl::ConsumePrefix(&name, "groundrules:")) {
    return absl::c_linear_search(groundrules::CheckNames(), name)
               ? ""
               : "which is no check of @bedrock//checks";
  }
  return "which is neither //pkg:target, repo_shape:NAME, style_matcher:NAME "
         "nor groundrules:NAME";
}

}  // namespace

std::vector<Refusal> HostTestsKernelLayer(const TestGraph &graph) {
  std::vector<Refusal> refusals;
  for (std::string_view label : KernelLayerUsers(graph)) {
    const GuestRule &rule = graph.at(label);
    if (!IsTest(rule) || absl::c_linear_search(rule.srcs, kGuestRunner)) {
      continue;
    }
    refusals.emplace_back(
        Phrase::About(label, "is a host test and links ", kKernelLayer,
                      ", which needs root and the kernel"),
        Phrase("make it a qemu_cc_test (test/qemu/qemu_cc_test.bzl), or drop "
               "the dependency"),
        kQemuRule);
  }
  return refusals;
}

std::vector<Refusal> MechanizedLabels(
    const SourceTree &tree, const TestGraph &graph,
    const absl::btree_set<std::string> &checks) {
  static const absl::NoDestructor<RE2> kRuleFile(
      R"(docs/rules/[^/]+/[^/_][^/]*\.md)");
  static const absl::NoDestructor<RE2> kEmptyList(
      R"((?m)^[ \t]*mechanized:\s*\[[\s,]*\])");
  std::vector<Refusal> refusals;
  for (const auto &[path, text] : FilesOf(tree, [](std::string_view path) {
         return RE2::FullMatch(path, *kRuleFile);
       })) {
    absl::StatusOr<RuleFile> rule = ParseRuleFile(text);
    if (!rule.ok()) {
      refusals.emplace_back(
          Phrase::About(path, "cannot be read as a rule file: ",
                        rule.status().ToString(
                            absl::StatusToStringMode::kWithNoExtraData)),
          Phrase("write its front matter as tools/rules_gen.h says"),
          kMechanizeRule);
      continue;
    }
    // The reader takes an empty list and `none` for the same.
    if (RE2::PartialMatch(text.substr(0, text.find("\n---\n")), *kEmptyList)) {
      refusals.emplace_back(
          Phrase::About(path, "has an empty list of checks"),
          Phrase("name the checks, or set `mechanized: none`"), kMechanizeRule);
    }
    for (const std::string &label : rule->lists["mechanized"]) {
      std::string why = WhyNoCheck(tree, graph, checks, label);
      if (why.empty()) continue;
      refusals.emplace_back(
          Phrase::About(path, "names the check ", label, ", ", why),
          Phrase("name the check that fails when the rule is broken, or set "
                 "`mechanized: none`"),
          kMechanizeRule);
    }
  }
  return refusals;
}

}  // namespace dcfs
