// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/checks.h"

#include <string>
#include <vector>

#include "absl/container/btree_set.h"
#include "checks/source_tree.h"
#include "tools/repo_shape/build_text_checks.h"
#include "tools/repo_shape/citation_checks.h"
#include "tools/repo_shape/cxx_checks.h"
#include "tools/repo_shape/graph_checks.h"
#include "tools/repo_shape/guest_table_checks.h"
#include "tools/repo_shape/licence_checks.h"
#include "tools/repo_shape/model_checks.h"
#include "tools/repo_shape/one_copy_checks.h"
#include "tools/repo_shape/path_checks.h"
#include "tools/repo_shape/rule_checks.h"
#include "tools/repo_shape/settings_checks.h"
#include "tools/repo_shape/shell_checks.h"

namespace dcfs {
namespace {

std::vector<CheckResult> RunGraphChecks(
    const SourceTree &tree, const TestGraph &graph,
    const absl::btree_set<std::string> &checks) {
  return {
      {.name = "host_tests_kernel_layer",
       .refusals = HostTestsKernelLayer(graph)},
      {.name = "mechanized_labels",
       .refusals = MechanizedLabels(tree, graph, checks)},
  };
}

// The name of every check, which a run over an empty tree gives.
absl::btree_set<std::string> CheckNames() {
  SourceTree nothing({});
  absl::btree_set<std::string> names;
  for (const auto &results :
       {DeclaredFileChecks(nothing), ShippedSourceChecks(nothing, nothing),
        RunGraphChecks(nothing, {}, {})}) {
    for (const CheckResult &check : results) names.emplace(check.name);
  }
  return names;
}

}  // namespace

std::vector<CheckResult> DeclaredFileChecks(const SourceTree &tree) {
  return {
      {.name = "agents_md_rules_say_when",
       .refusals = AgentsMdRulesSayWhen(tree)},
      {.name = "believed_locks", .refusals = BelievedLocks(tree)},
      {.name = "blocking_steps", .refusals = BlockingSteps(tree)},
      {.name = "carried_copies", .refusals = CarriedCopies(tree)},
      {.name = "disabled_checks_listed",
       .refusals = DisabledChecksListed(tree)},
      {.name = "filesystem_choices", .refusals = FilesystemChoices(tree)},
      {.name = "followup_defects", .refusals = FollowupDefects(tree)},
      {.name = "formal_model_registry", .refusals = FormalModelRegistry(tree)},
      {.name = "guest_limit_table", .refusals = GuestLimitTable(tree)},
      {.name = "guest_scripts_used", .refusals = GuestScriptsUsed(tree)},
      {.name = "guest_shell_lines", .refusals = GuestShellLines(tree)},
      {.name = "kernel_fact_pins", .refusals = KernelFactPins(tree)},
      {.name = "new_guest_script_thin_glue",
       .refusals = NewGuestScriptThinGlue(tree)},
      {.name = "no_alpine_labels", .refusals = NoAlpineLabels(tree)},
      {.name = "no_new_guest_shell", .refusals = NoNewGuestShell(tree)},
      {.name = "one_copy_of_each_library",
       .refusals = OneCopyOfEachLibrary(tree)},
      {.name = "project_prefix", .refusals = ProjectPrefix(tree)},
      {.name = "rule_waits", .refusals = RuleWaits(tree)},
      {.name = "shell_absent_defaults", .refusals = ShellAbsentDefaults(tree)},
      {.name = "test_macros_link_census",
       .refusals = TestMacrosLinkCensus(tree)},
      {.name = "xfstests_slow_shards", .refusals = XfstestsSlowShards(tree)},
  };
}

std::vector<CheckResult> TestGraphChecks(const SourceTree &tree,
                                         const TestGraph &graph) {
  return RunGraphChecks(tree, graph, CheckNames());
}

std::vector<CheckResult> ShippedSourceChecks(const SourceTree &tree,
                                             const SourceTree &shipped) {
  return {
      {.name = "approved_settings",
       .refusals = ApprovedSettings(tree, shipped)},
      {.name = "fds_never_paths", .refusals = FdsNeverPaths(tree, shipped)},
  };
}

}  // namespace dcfs
