// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The table formal/known_bug_tests.txt: for each known bug of the TLA+ model
// (a `known_bug_*_test` of //formal:tlc_runs, a mistake the model must
// catch), the code tests that would fail if the code made the same mistake,
// or the reason there are none. The logic only, for
// //tools:known_bug_tests_test.
#ifndef TOOLS_KNOWN_BUG_TESTS_H_
#define TOOLS_KNOWN_BUG_TESTS_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "groundrules/refusal.h"
#include "tools/guest_test_graph.h"

namespace dcfs {

// The file the refusals cite and the test reads.
inline constexpr std::string_view kKnownBugTestsFile =
    "formal/known_bug_tests.txt";

// The marker the table's header carries, so that the grows tool keeps the
// `not yet mapped:` rows from growing.
inline constexpr std::string_view kKnownBugUnmappedPrefix = "unmapped:";

// The name of a known bug from the label of its model test:
// //formal:known_bug_NAME_test is NAME; empty for any other label.
std::string KnownBugName(std::string_view label);

// The state of a follow-up row: the fifth field of its file
// (docs/plan/followups/README.md). The states in use, open and closed, are
// listed where FollowupStateOf reads them. A row with no state is kNoState
// and any other is kUnknown: a limitation names a row that says whether it
// is open, so neither is guessed.
enum class FollowupRow { kNoState, kUnknown, kClosed, kOpen };

struct FollowupState {
  FollowupRow row;
  std::string status;  // the fifth field, stripped
};

FollowupState FollowupStateOf(std::string_view row_text);

// The known bugs declared as tests of //formal or its subpackages
// (`//formal...:known_bug_*`, rules of kind `*_test`) in the graph, by name
// (KnownBugName; the whole label if it is not //formal:known_bug_NAME_test).
absl::btree_set<std::string> DeclaredKnownBugs(
    const absl::btree_map<std::string, GuestRule> &rules);

// One refusal for each way the table, the known bugs and the tests
// disagree; empty when they agree.
//   table: the text of formal/known_bug_tests.txt.
//   model_only: the text of formal/known_bug_model_only.txt, the bugs that
//     have no code counterpart (`NAME | WHY`, a list that only shrinks).
//   bugs: the names of the known bugs (KnownBugName).
//   rules: the tests of the tree (//tools:test_graph).
//   source_text: the text of a source file by its label, if there is one.
//   row_text: the text of the file of the follow-up row `Fnnnn`, if it has
//     one.
std::vector<Refusal> KnownBugTestsProblems(
    std::string_view table, std::string_view model_only,
    const absl::btree_set<std::string> &bugs,
    const absl::btree_map<std::string, GuestRule> &rules,
    absl::FunctionRef<std::optional<std::string>(const std::string &)>
        source_text,
    absl::FunctionRef<std::optional<std::string>(const std::string &)>
        row_text);

// One refusal for each known bug that is declared as a test under //formal
// (the labels `//formal...known_bug_...`) but is not one of `listed`, the
// bugs of //formal:tlc_runs: the table would never ask for its row.
std::vector<Refusal> UnlistedKnownBugProblems(
    const absl::btree_set<std::string> &declared,
    const absl::btree_set<std::string> &listed);

// What the text of a source file defines of gtest: its cases (`Suite.Case`),
// which of them are TEST_P, and the prefixes of each suite's
// INSTANTIATE_TEST_SUITE_P (gtest names an instance `Prefix/Suite.Case/N`).
struct GtestSource {
  absl::btree_set<std::string> cases;
  absl::btree_set<std::string> param_cases;
  absl::btree_map<std::string, absl::btree_set<std::string>>
      prefixes;  // by suite
};
GtestSource ScanGtest(std::string_view source);

// The arguments the test `label` runs its gtest binary with: its args (a
// cc_test) or the guest args of the command of its initramfs genrule (the
// macros pass the test's args there; a UML target uses its base's). An error
// if the guest args cannot be found: the check does not guess.
absl::StatusOr<std::string> GtestArgsOf(
    const std::string &label,
    const absl::btree_map<std::string, GuestRule> &rules);

// The --gtest_filter of the test `label` (the last one, as gtest takes it),
// if it has one: in its args (a cc_test) or in the guest args of the command
// of its initramfs genrule (the macros pass the test's args there; a UML
// target uses its base's). An error if the guest args cannot be found: the
// check does not guess a filter it cannot read.
absl::StatusOr<std::optional<std::string>> GtestFilterOf(
    const std::string &label,
    const absl::btree_map<std::string, GuestRule> &rules);

// Whether a test of this name (`Suite.Case`) runs under the filter, by
// gtest's rules (googletest's UnitTestFilter): `:`-separated patterns with
// `*` and `?`, positive ones before the first `-` and negative ones after it;
// an empty positive part is `*` if there is a negative part, and an empty
// filter with no `-` runs nothing.
bool GtestFilterRuns(std::string_view filter, std::string_view name);

// The gtest source of the test `label`: that of the sources of the test's own
// rule and of the binaries it runs (a qemu_cc_test is a runner whose binary
// has the sources; GuestBinaries).
GtestSource TestSource(
    const std::string &label,
    const absl::btree_map<std::string, GuestRule> &rules,
    absl::FunctionRef<std::optional<std::string>(const std::string &)>
        source_text);

// The cases of TestSource.
absl::btree_set<std::string> TestCases(
    const std::string &label,
    const absl::btree_map<std::string, GuestRule> &rules,
    absl::FunctionRef<std::optional<std::string>(const std::string &)>
        source_text);

// The gtest cases (`Suite.Case`) that the text of a source file defines with
// TEST, TEST_F or TEST_P.
absl::btree_set<std::string> GtestCases(std::string_view source);

}  // namespace dcfs

#endif  // TOOLS_KNOWN_BUG_TESTS_H_
