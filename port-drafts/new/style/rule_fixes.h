// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_STYLE_RULE_FIXES_H_
#define DCFS_TOOLS_STYLE_RULE_FIXES_H_

#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

// The matchers of tools/style_matchers (`<rule>.query`), in order. Each has a
// known-bad and a known-good fixture.
std::vector<std::string_view> MatcherRules();

// The clause that ends the refusal of a new finding of `rule`: what to change,
// and where the rule is written.
std::string RuleFix(std::string_view rule);

}  // namespace dcfs

#endif  // DCFS_TOOLS_STYLE_RULE_FIXES_H_
