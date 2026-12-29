// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The pages made from the rule files, docs/rules/<topic>/<name>.md: each
// topic's guide page, the indexes, and the table of the rules a check enforces.
// Most rules are shared: their files are bedrock's
// (github.com/eatnumber1/bedrock), of the commit that MODULE.bazel pins,
// and the pages link them there.
//
// The front matter of a rule file (groundrules/rule_file.h) has these keys:
//
// - id: `rule-<name>`;
// - kind: local, enforces, overrides or law;
// - mechanized: `none`, or the checks that refuse every breach of the rule,
//   each as `//pkg:target`, `repo_shape:<check>` or `style_matcher:<name>`. A
//   check that covers a part is named in the text instead, since a rule with a
//   check is on no index;
// - audience: who reads the rule (kAudiences);
// - strength: rule or guidance;
// - section and order: the slot `<!-- rules: SECTION -->` of the topic's
//   template, docs/rules/<topic>/_sections.md, and the place in it;
// - layout: `block`, a paragraph or more, or `bullet`, a list item;
// - title: a short name for the indexes;
// - purpose, who and applies_when: all or none. Why the rule exists, in russ's
//   words with their date where there are any, and `Not stated.` where no
//   reason was recorded, never a guess; whom it binds; and what an agent is
//   about to do when it needs the rule;
// - exception_to: optional, the ids of the rules this one is an exception to;
// - waits_for: optional, the open follow-up rows that will change the rule;
// - index, index_order, and index_text or index_with: the topic index the rule
//   is in, its place there, and its line. A line is the index_text of its lead
//   rule, then the links of the lead and of the rules whose index_with names
//   the lead. Text that ends in a colon leads a list, whose links have the
//   rules' titles. index_label replaces the label of a link, and index_note
//   follows the link. An index has a template, docs/rules/_index-<name>.md,
//   with the line `<!-- index list -->` where the list goes.
//
// A stub (docs/rules/google) is a rule file with `source: <guide>#<anchor>`, a
// section of a pinned guide, in place of the layout and the index keys. Its
// audience may be empty, for the check `stub_audience` to report.
//
// The body is the rule as its guide page has it. What stands below a line
// `<!-- background -->` is on no page, for a reader who opens the file. The
// text of a rule that a check enforces is one line, since the check speaks when
// the rule is broken (russ, 2026-12-22). A shared rule may be longer: bedrock
// decides its text, and its check may cover only a part of it.

#ifndef DCFS_TOOLS_RULES_GEN_H_
#define DCFS_TOOLS_RULES_GEN_H_

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "groundrules/rule_file.h"

namespace dcfs {

inline constexpr std::array<std::string_view, 7> kAudiences = {
    "author",   "style-review", "fact-check", "correctness",
    "protocol", "orchestrator", "rules"};
inline constexpr std::array<std::string_view, 2> kStrengths = {"rule",
                                                               "guidance"};

// Files by their path from the root of the checkout, or for a shared rule file
// by its SharedRulePath.
using FileTexts = absl::btree_map<std::string, std::string>;

struct RuleEntry {
  std::string path;
  std::string topic;
  std::string name;
  RuleFile file;
};

struct RulesRead {
  std::vector<RuleEntry> rules;       // those with nothing wrong
  std::vector<std::string> problems;  // each as `PATH: what is wrong`
};

// The URL that a page links for the shared rule file at `path`, which ends in
// docs/rules/<topic>/<name>.md.
std::string SharedRulePath(std::string_view path);

// Whether a shared rule names with `label` a check that bedrock's aspect makes
// of each target as it is built (.bazelrc), `//checks:NAME.bzl`: no test here
// has that name.
bool IsBuildCheckOfBedrock(std::string_view label);

// Whether `label` of a shared rule is a check that dcfs does not run yet, so
// that no page may say that it does.
bool IsOnlyRunByOthers(std::string_view label);

// The test here that does what the check `label` of a shared rule does in
// bedrock, or `label` itself if dcfs has no test of its own for that.
std::string_view OwnCheck(std::string_view label);

// The paths of the guide pages. The rest of the pages are in docs/rules.
std::vector<std::string> GuidePagePaths();

// Reads the rule files among `files`, which has every .md file of docs/rules.
RulesRead ReadRules(const FileTexts &files);

// Each page that the rule files among `files` make; none if there is no rule.
FileTexts RulePages(const FileTexts &files);

struct StalePage {
  std::string path;
  std::string reason;   // to follow the path: "is stale"
  bool orphan = false;  // whether nothing makes the page, so that it must go
};

// Each page that is not in `files` as RulePages makes it, and each page of an
// index in `files` that it does not make.
std::vector<StalePage> StaleRulePages(const FileTexts &files);

// `text` in lines of at most 80 columns, those after the first with `indent`
// before them. A line ends at white space only, so a longer word makes a longer
// line.
std::string WrapText(std::string_view text, std::string_view indent = "");

// `title` as the text of a Markdown link: its brackets do not end the text.
std::string EscapeBrackets(std::string_view title);

}  // namespace dcfs

#endif  // DCFS_TOOLS_RULES_GEN_H_
