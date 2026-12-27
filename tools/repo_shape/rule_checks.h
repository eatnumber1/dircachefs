// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks of our rule files, docs/rules/<topic>/<name>.md, and of the
// follow-up rows they wait for. Each returns what is wrong with the tree, and
// nothing if its rule holds. A rule file that cannot be read is
// //tools:rules_gen's to report.
#ifndef DCFS_TOOLS_REPO_SHAPE_RULE_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_RULE_CHECKS_H_

#include <vector>

#include "groundrules/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// Each link of a rule file to this repository names a file or a directory.
std::vector<Refusal> RuleLinks(const SourceTree &tree);

// Each row that `waits_for:` of a rule file names is an open one: the rule is
// to change when the work of the row lands. A row that the prose alone waits
// for is not seen.
std::vector<Refusal> RuleWaits(const SourceTree &tree);

// Each rule file that AGENTS.md links has `applies_when:`, so that
// docs/rules/when.md lists it.
std::vector<Refusal> AgentsMdRulesSayWhen(const SourceTree &tree);

// Each follow-up row has the form that followup_rows.h says, and one owner who
// exists if it is open.
std::vector<Refusal> FollowupDefects(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_RULE_CHECKS_H_
