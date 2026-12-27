// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/checks.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "tools/repo_shape/bazel_client_checks.h"
#include "tools/repo_shape/build_text_checks.h"
#include "tools/repo_shape/citation_checks.h"
#include "tools/repo_shape/comment_checks.h"
#include "tools/repo_shape/cxx_checks.h"
#include "tools/repo_shape/graph_checks.h"
#include "tools/repo_shape/guest_table_checks.h"
#include "tools/repo_shape/licence_checks.h"
#include "tools/repo_shape/list_checks.h"
#include "tools/repo_shape/ltp_checks.h"
#include "tools/repo_shape/model_checks.h"
#include "tools/repo_shape/one_copy_checks.h"
#include "tools/repo_shape/path_checks.h"
#include "tools/repo_shape/python_checks.h"
#include "tools/repo_shape/refusal_checks.h"
#include "tools/repo_shape/repository_rule_checks.h"
#include "tools/repo_shape/rule_checks.h"
#include "tools/repo_shape/settings_checks.h"
#include "tools/repo_shape/shell_checks.h"
#include "tools/repo_shape/source_tree.h"
#include "tools/repo_shape/style_call_checks.h"
#include "tools/repo_shape/test_tier_checks.h"
#include "tools/repo_shape/testonly_friends.h"
#include "tools/repo_shape/text_checks.h"
#include "tools/repo_shape/waiting_loop_checks.h"

namespace dcfs {
namespace {

// The check that is tools/repo_shape.py's.
constexpr std::string_view kPythonCheck = "python_parses";

std::vector<CheckResult> RunGraphChecks(
    const SourceTree &tree, const TestGraph &graph,
    const absl::btree_set<std::string> &checks) {
  return {
      {.name = "host_tests_kernel_layer",
       .refusals = HostTestsKernelLayer(graph)},
      {.name = "library_defines_main",
       .refusals = LibraryDefinesMain(tree, graph)},
      {.name = "mechanized_labels",
       .refusals = MechanizedLabels(tree, graph, checks)},
  };
}

// The name of every check, which a run over an empty tree gives.
absl::btree_set<std::string> CheckNames() {
  SourceTree nothing({});
  absl::btree_set<std::string> names = {std::string(kPythonCheck)};
  for (const auto &results :
       {DeclaredFileChecks(nothing), EveryFileChecks(nothing),
        ShippedSourceChecks(nothing, nothing),
        RunGraphChecks(nothing, {}, {})}) {
    for (const CheckResult &check : results) names.emplace(check.name);
  }
  return names;
}

}  // namespace

std::vector<CheckResult> DeclaredFileChecks(const SourceTree &tree) {
  return {
      {.name = "absl_prefixed_status_macros",
       .refusals = AbslPrefixedStatusMacros(tree)},
      {.name = "absl_std_aliases", .refusals = AbslStdAliases(tree)},
      {.name = "agents_md_links", .refusals = AgentsMdLinks(tree)},
      {.name = "agents_md_rules_say_when",
       .refusals = AgentsMdRulesSayWhen(tree)},
      {.name = "bazel_through_the_gate", .refusals = BazelThroughTheGate(tree)},
      {.name = "carried_copies", .refusals = CarriedCopies(tree)},
      {.name = "code_after_main", .refusals = CodeAfterMain(tree)},
      {.name = "comment_names", .refusals = CommentNames(tree)},
      {.name = "debug_logging", .refusals = DebugLogging(tree)},
      {.name = "disabled_checks_listed",
       .refusals = DisabledChecksListed(tree)},
      {.name = "errno_outside_wrappers",
       .refusals = ErrnoOutsideWrappers(tree)},
      {.name = "explicit_test_tier", .refusals = ExplicitTestTier(tree)},
      {.name = "fail_takes_refusals", .refusals = FailTakesRefusals(tree)},
      {.name = "filesystem_choices", .refusals = FilesystemChoices(tree)},
      {.name = "first_person_in_docs", .refusals = FirstPersonInDocs(tree)},
      {.name = "fixed_arrays", .refusals = FixedArrays(tree)},
      {.name = "followup_defects", .refusals = FollowupDefects(tree)},
      {.name = "formal_model_registry", .refusals = FormalModelRegistry(tree)},
      {.name = "guest_limit_table", .refusals = GuestLimitTable(tree)},
      {.name = "guest_scripts_used", .refusals = GuestScriptsUsed(tree)},
      {.name = "guest_shell_lines", .refusals = GuestShellLines(tree)},
      {.name = "guest_sleeps", .refusals = GuestSleeps(tree)},
      {.name = "kernel_citation_form", .refusals = KernelCitationForm(tree)},
      {.name = "kernel_fact_pins", .refusals = KernelFactPins(tree)},
      {.name = "long_comment_blocks", .refusals = LongCommentBlocks(tree)},
      {.name = "long_lines", .refusals = LongLines(tree)},
      {.name = "ltp_overlay", .refusals = LtpOverlay(tree)},
      {.name = "markdown_form", .refusals = MarkdownForm(tree)},
      {.name = "new_guest_script_thin_glue",
       .refusals = NewGuestScriptThinGlue(tree)},
      {.name = "no_alpine_labels", .refusals = NoAlpineLabels(tree)},
      {.name = "no_new_guest_shell", .refusals = NoNewGuestShell(tree)},
      {.name = "no_test_only_comments", .refusals = NoTestOnlyComments(tree)},
      {.name = "no_testonly_friends", .refusals = NoTestonlyFriends(tree)},
      {.name = "node_hash_without_reason",
       .refusals = NodeHashWithoutReason(tree)},
      {.name = "nodiscard_on_status", .refusals = NodiscardOnStatus(tree)},
      {.name = "one_copy_of_each_library",
       .refusals = OneCopyOfEachLibrary(tree)},
      {.name = "project_prefix", .refusals = ProjectPrefix(tree)},
      {.name = "python_frozen", .refusals = PythonFrozen(tree)},
      {.name = "refusal_clause", .refusals = RefusalClause(tree)},
      {.name = "repo_line_citations", .refusals = RepoLineCitations(tree)},
      {.name = "repository_rules_reproducible",
       .refusals = RepositoryRulesReproducible(tree)},
      {.name = "rule_links", .refusals = RuleLinks(tree)},
      {.name = "rule_waits", .refusals = RuleWaits(tree)},
      {.name = "scan_covers_cxx", .refusals = ScanCoversCxx(tree)},
      {.name = "shell_absent_defaults", .refusals = ShellAbsentDefaults(tree)},
      {.name = "shrink_only_markers", .refusals = ShrinkOnlyMarkers(tree)},
      {.name = "spdx_licenses", .refusals = SpdxLicenses(tree)},
      {.name = "split_code_spans", .refusals = SplitCodeSpans(tree)},
      {.name = "step_numbers_in_comments",
       .refusals = StepNumbersInComments(tree)},
      {.name = "style_findings_last", .refusals = StyleFindingsLast(tree)},
      {.name = "third_party_readmes", .refusals = ThirdPartyReadmes(tree)},
      {.name = "unsafe_buffer_pragma", .refusals = UnsafeBufferPragma(tree)},
      {.name = "unseeded_random", .refusals = UnseededRandom(tree)},
      {.name = "waiting_loops", .refusals = WaitingLoopsExcused(tree)},
      {.name = "warning_suppressions", .refusals = WarningSuppressions(tree)},
      {.name = "xfstests_slow_shards", .refusals = XfstestsSlowShards(tree)},
  };
}

std::vector<CheckResult> EveryFileChecks(const SourceTree &tree) {
  return {
      {.name = "approved_binaries", .refusals = ApprovedBinaries(tree)},
      {.name = "ascii_only", .refusals = AsciiOnly(tree)},
      {.name = "shell_in_the_tree", .refusals = ShellInTheTree(tree)},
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
