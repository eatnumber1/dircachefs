// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/checks.h"

#include <vector>

#include "tools/repo_shape/shell_checks.h"
#include "tools/repo_shape/source_tree.h"
#include "tools/repo_shape/text_checks.h"

namespace dcfs {

std::vector<CheckResult> DeclaredFileChecks(const SourceTree &tree) {
  return {
      {.name = "agents_md_links", .refusals = AgentsMdLinks(tree)},
      {.name = "disabled_checks_listed",
       .refusals = DisabledChecksListed(tree)},
      {.name = "first_person_in_docs", .refusals = FirstPersonInDocs(tree)},
      {.name = "guest_scripts_used", .refusals = GuestScriptsUsed(tree)},
      {.name = "guest_shell_lines", .refusals = GuestShellLines(tree)},
      {.name = "guest_sleeps", .refusals = GuestSleeps(tree)},
      {.name = "long_lines", .refusals = LongLines(tree)},
      {.name = "markdown_form", .refusals = MarkdownForm(tree)},
      {.name = "new_guest_script_thin_glue",
       .refusals = NewGuestScriptThinGlue(tree)},
      {.name = "no_new_guest_shell", .refusals = NoNewGuestShell(tree)},
      {.name = "shell_absent_defaults", .refusals = ShellAbsentDefaults(tree)},
      {.name = "split_code_spans", .refusals = SplitCodeSpans(tree)},
      {.name = "third_party_readmes", .refusals = ThirdPartyReadmes(tree)},
  };
}

std::vector<CheckResult> EveryFileChecks(const SourceTree &tree) {
  return {
      {.name = "approved_binaries", .refusals = ApprovedBinaries(tree)},
      {.name = "ascii_only", .refusals = AsciiOnly(tree)},
      {.name = "shell_in_the_tree", .refusals = ShellInTheTree(tree)},
  };
}

}  // namespace dcfs
