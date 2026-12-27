// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/rule_checks.h"

#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "groundrules/refusal.h"
#include "groundrules/rule_file.h"
#include "re2/re2.h"
#include "tools/repo_shape/followup_rows.h"
#include "tools/repo_shape/markdown_text.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

constexpr Rule kMechanizeRule("docs/rules/style/mechanize-rules.md");

std::vector<SourceFile> RuleFiles(const SourceTree &tree) {
  return FilesOf(tree, [](std::string_view path) {
    static const absl::NoDestructor<RE2> kRuleFile(
        R"(docs/rules/[^/]+/[^/_][^/]*\.md)");
    return RE2::FullMatch(path, *kRuleFile);
  });
}

// The rule file `text`, or an empty one if it cannot be read.
RuleFile ReadRule(std::string_view text) {
  absl::StatusOr<RuleFile> rule = ParseRuleFile(text);
  return rule.ok() ? *std::move(rule) : RuleFile();
}

// `text` with an empty line for each line in a code fence.
std::string WithoutFences(std::string_view text) {
  std::string prose;
  for (const MarkdownLine &line : MarkdownLines(text)) {
    absl::StrAppend(&prose, line.fenced ? "" : line.text, "\n");
  }
  return prose;
}

// The targets of the definitions, `[name]: target`, of reference links.
std::vector<MarkdownLink> LinkDefinitions(std::string_view text) {
  static const absl::NoDestructor<RE2> kDefinition(R"(^\[[^\]]+\]:\s+(\S+))");
  std::vector<MarkdownLink> links;
  int number = 0;
  for (std::string_view line : TextLines(text)) {
    ++number;
    std::string_view target;
    if (RE2::PartialMatch(line, *kDefinition, &target)) {
      links.push_back({.target = target, .line = number});
    }
  }
  return links;
}

// Why no rule can wait for the row `id`, or empty.
std::string_view WhyNotWaitedFor(const Followups &followups,
                                 std::string_view id) {
  auto row = followups.rows.find(id);
  if (row == followups.rows.end()) {
    return "which is no row of docs/plan/followups/";
  }
  return IsOpenStatus(row->second.status) ? "" : "which is closed";
}

}  // namespace

std::vector<Refusal> RuleLinks(const SourceTree &tree) {
  std::vector<Refusal> refusals;
  for (const SourceFile &file : RuleFiles(tree)) {
    std::string prose = WithoutFences(file.text);
    std::vector<MarkdownLink> links = MarkdownLinks(prose);
    absl::c_move(LinkDefinitions(prose), std::back_inserter(links));
    for (const MarkdownLink &link : links) {
      std::optional<std::string> path = LinkedPath(file.path, link.target);
      if (!path.has_value() || tree.IsFile(*path) || tree.IsDirectory(*path)) {
        continue;
      }
      refusals.emplace_back(
          Phrase::About(absl::StrCat(file.path, ":", link.line), "links ",
                        *path, ", which does not exist"),
          Phrase("link the file's new path, or drop the link"), kMechanizeRule);
    }
  }
  return refusals;
}

std::vector<Refusal> RuleWaits(const SourceTree &tree) {
  Followups followups = ReadFollowups(tree);
  std::vector<Refusal> refusals;
  for (const SourceFile &file : RuleFiles(tree)) {
    RuleFile rule = ReadRule(file.text);
    auto waits = rule.lists.find("waits_for");
    if (waits == rule.lists.end()) continue;
    if (waits->second.empty()) {
      refusals.emplace_back(
          Phrase::About(file.path, "has an empty list for waits_for"),
          Phrase("name the rows, or drop the line"), kMechanizeRule);
    }
    for (const std::string &id : waits->second) {
      std::string_view why = WhyNotWaitedFor(followups, id);
      if (why.empty()) continue;
      refusals.emplace_back(
          Phrase::About(file.path, "waits for ", id, ", ", why),
          Phrase("make the rule say what holds now and drop the row, or reopen "
                 "the row if its work is still owed"),
          kMechanizeRule);
    }
  }
  return refusals;
}

std::vector<Refusal> AgentsMdRulesSayWhen(const SourceTree &tree) {
  constexpr std::string_view kAgents = "AGENTS.md";
  absl::btree_set<std::string> linked;
  for (const MarkdownLink &link :
       MarkdownLinks(tree.Text(kAgents).value_or(""))) {
    linked.insert(LinkedPath(kAgents, link.target).value_or(""));
  }
  std::vector<Refusal> refusals;
  for (const SourceFile &file : RuleFiles(tree)) {
    if (!linked.contains(file.path)) continue;
    if (ReadRule(file.text).values.contains("applies_when")) continue;
    refusals.emplace_back(
        Phrase::About(file.path, "has no applies_when, and AGENTS.md links it"),
        Phrase("add purpose, who and applies_when to its front matter "
               "(tools/rules_gen.h says what each holds)"),
        kMechanizeRule);
  }
  return refusals;
}

std::vector<Refusal> FollowupDefects(const SourceTree &tree) {
  std::vector<Refusal> refusals;
  for (const FollowupDefect &defect : ReadFollowups(tree).defects) {
    refusals.emplace_back(
        Phrase::About(defect.path, "is wrong: it ", defect.what),
        Phrase("write the row as docs/plan/followups/README.md and "
               "tools/repo_shape/followup_rows.h say"),
        kMechanizeRule);
  }
  return refusals;
}

}  // namespace dcfs
