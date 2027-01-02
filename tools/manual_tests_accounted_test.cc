// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A test tagged `manual` runs only when someone names it, so one that nothing
// names runs nowhere (row F1525: three were red for weeks, unseen). Each
// manual test of the graph is in a daily suite (the postsubmit suite is one),
// or has a row of tools/manual_run_by.txt that names what runs it. The one kind
// that needs neither is what bedrock's own_mistakes runs of a proof that runs.
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/guest_test_graph.h"
#include "tools/test_environment.h"

namespace {

using ::dcfs::GuestRule;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

// The file that a runner of the form `.github/workflows/ci.yml` names.
constexpr std::string_view kCiRunner = ".github/workflows/ci.yml";

bool HasTag(const GuestRule &rule, std::string_view tag) {
  return absl::c_linear_search(rule.tags, tag);
}

bool IsManualTest(const GuestRule &rule) {
  return absl::EndsWith(rule.kind, "_test") && HasTag(rule, "manual");
}

// What a row says: the label of a manual test and what runs it, a label of
// the graph or the CI workflow. A label with two rows is a line of
// `problems`, not a choice of the last.
absl::btree_map<std::string, std::string> ReadRows(
    std::string_view text, std::vector<std::string> &problems) {
  absl::btree_map<std::string, std::string> rows;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (line.empty() || line.front() == '#') continue;
    std::vector<std::string_view> fields = absl::StrSplit(line, '\t');
    auto [row, inserted] = rows.try_emplace(std::string(fields[0]),
                                            fields.size() > 1 ? fields[1] : "");
    if (!inserted) {
      problems.push_back(absl::StrCat("manual_run_by.txt: ", fields[0],
                                      " has two rows; fix: delete one"));
    }
  }
  return rows;
}

// Whether a line of the workflow that is not a comment holds `label`.
bool CiNames(std::string_view ci, std::string_view label) {
  for (std::string_view line : absl::StrSplit(ci, '\n')) {
    line = absl::StripLeadingAsciiWhitespace(line);
    if (!line.empty() && line.front() != '#' &&
        absl::StrContains(line, label)) {
      return true;
    }
  }
  return false;
}

// Whether `line` has the flag `flag` as a word of its own.
bool HasFlag(std::string_view line, std::string_view flag) {
  for (std::size_t at = line.find(flag); at != std::string_view::npos;
       at = line.find(flag, at + 1)) {
    std::size_t end = at + flag.size();
    bool starts =
        at == 0 ||
        absl::ascii_isspace(static_cast<unsigned char>(line[at - 1])) ||
        absl::StrContains("'\"", line[at - 1]);
    bool ends = end == line.size() ||
                absl::ascii_isspace(static_cast<unsigned char>(line[end])) ||
                absl::StrContains("'\"", line[end]);
    if (starts && ends) return true;
  }
  return false;
}

// The whole tag of each `--tag=T` in `line`.
std::vector<std::string_view> TagsOf(std::string_view line) {
  constexpr std::string_view kLead = "--tag=";
  std::vector<std::string_view> tags;
  for (std::size_t at = line.find(kLead); at != std::string_view::npos;
       at = line.find(kLead, at + 1)) {
    std::size_t end = at + kLead.size();
    while (end < line.size() &&
           (absl::ascii_isalnum(static_cast<unsigned char>(line[end])) ||
            absl::StrContains("_/:.-", line[end]))) {
      ++end;
    }
    std::string_view tag =
        line.substr(at + kLead.size(), end - at - kLead.size());
    if (!tag.empty()) tags.push_back(tag);
  }
  return tags;
}

// Whether a line of the workflow that is not a comment has `--tag=T`, the
// whole tag, for a tag T of the rule, and `--include-manual`: the job runs
// every manual test with the tag (ci_test_driver --tag=T --include-manual,
// which without the flag leaves a manual test out).
bool CiSelects(std::string_view ci, const GuestRule &rule) {
  for (std::string_view line : absl::StrSplit(ci, '\n')) {
    line = absl::StripLeadingAsciiWhitespace(line);
    if (line.empty() || line.front() == '#') continue;
    if (!HasFlag(line, "--include-manual")) continue;
    if (absl::c_any_of(TagsOf(line), [&](std::string_view tag) {
          return HasTag(rule, tag);
        })) {
      return true;
    }
  }
  return false;
}

// The labels that the daily suites hold, the suites they hold included.
absl::btree_set<std::string> DailyTests(
    const absl::btree_map<std::string, GuestRule> &rules,
    const std::vector<std::string> &roots) {
  absl::btree_set<std::string> daily;
  std::vector<std::string> pending = roots;
  while (!pending.empty()) {
    std::string label = std::move(pending.back());
    pending.pop_back();
    auto found = rules.find(label);
    if (found == rules.end()) continue;
    for (const std::string &input : found->second.inputs) {
      if (!daily.insert(input).second) continue;
      auto held = rules.find(input);
      if (held != rules.end() && held->second.kind == "test_suite") {
        pending.push_back(input);
      }
    }
  }
  return daily;
}

// Whether the rule is a test that something runs without a row: not manual, or
// in a daily suite (which holds the postsubmit suite). The `postsubmit` tag
// alone is no run: a package's postsubmit_tests_suite is what names the test.
bool Runs(const absl::btree_set<std::string> &daily, const std::string &label,
          const GuestRule &rule, std::string_view ci) {
  return !IsManualTest(rule) || daily.contains(label) || CiSelects(ci, rule);
}

// Whether `label` is a proof with one of the mistakes that bedrock's
// //tools/redundant_tests plants, which alone runs it, and the proof itself
// runs (bedrock/proof/verdict_test.bzl makes both).
bool IsPlantedProof(const absl::btree_map<std::string, GuestRule> &rules,
                    const absl::btree_set<std::string> &daily,
                    std::string_view label, const GuestRule &rule,
                    std::string_view ci) {
  if (rule.kind != "planted_proof_test") return false;
  if (!absl::ConsumeSuffix(&label, "_planted")) return false;
  auto proof = rules.find(std::string(label));
  return proof != rules.end() && absl::EndsWith(proof->second.kind, "_test") &&
         Runs(daily, proof->first, proof->second, ci);
}

// What is wrong with the row of `label`, or "".
std::string RowProblem(const absl::btree_map<std::string, GuestRule> &rules,
                       const absl::btree_set<std::string> &daily,
                       const std::string &label, const std::string &runner,
                       std::string_view ci) {
  auto test = rules.find(label);
  if (test == rules.end() || !IsManualTest(test->second) ||
      Runs(daily, label, test->second, ci)) {
    return absl::StrCat(label,
                        " is not a manual test that runs nowhere else; fix: "
                        "delete the row");
  }
  if (runner == kCiRunner) {
    return CiNames(ci, label) ? ""
                              : absl::StrCat(label, " is not named in ", runner,
                                             " outside a comment");
  }
  auto user = rules.find(runner);
  bool is_test =
      user != rules.end() && absl::EndsWith(user->second.kind, "_test");
  if (is_test && Runs(daily, runner, user->second, ci)) return "";
  return absl::StrCat(label, " is run by ", runner,
                      ", which is not a test of the graph that runs");
}

// The manual tests that nothing runs, and the rows that are wrong, one line
// each. `ci` is the text of the CI workflow, `roots` the daily suites.
std::vector<std::string> Problems(
    const absl::btree_map<std::string, GuestRule> &rules,
    const absl::btree_map<std::string, std::string> &rows, std::string_view ci,
    const std::vector<std::string> &roots) {
  absl::btree_set<std::string> daily = DailyTests(rules, roots);
  std::vector<std::string> problems;
  for (const auto &[label, rule] : rules) {
    if (!IsManualTest(rule) || Runs(daily, label, rule, ci) ||
        rows.contains(label) || IsPlantedProof(rules, daily, label, rule, ci)) {
      continue;
    }
    problems.push_back(absl::StrCat(
        label,
        " is manual and runs nowhere: no daily suite names it and "
        "tools/manual_run_by.txt has no row for it; fix: make it run daily "
        "(a daily_manual_tests_suite includes it unless its not_daily dict "
        "names it; a package's postsubmit_tests_suite takes a test tagged "
        "postsubmit), or add a row `",
        label, "<TAB>what runs it`"));
  }
  for (const auto &[label, runner] : rows) {
    std::string problem = RowProblem(rules, daily, label, runner, ci);
    if (!problem.empty()) {
      problems.push_back(absl::StrCat("manual_run_by.txt: ", problem));
    }
  }
  return problems;
}

const std::vector<std::string> &UnitRoots() {
  static const absl::NoDestructor<std::vector<std::string>> kUnitRoots(
      {"//test/qemu:daily_manual_tests"});
  return *kUnitRoots;
}

std::vector<std::string> Check(
    const absl::btree_map<std::string, GuestRule> &rules,
    const absl::btree_map<std::string, std::string> &rows,
    std::string_view ci) {
  return Problems(rules, rows, ci, UnitRoots());
}

GuestRule Rule(std::string_view kind, std::vector<std::string> tags,
               std::vector<std::string> inputs = {}) {
  GuestRule rule;
  rule.kind = std::string(kind);
  rule.tags = std::move(tags);
  rule.inputs = std::move(inputs);
  return rule;
}

TEST(ManualTestsAccountedTest, ADailyTestAPostsubmitTestAndARowAreRun) {
  absl::btree_map<std::string, GuestRule> rules = {
      {"//test/qemu:daily_manual_tests",
       Rule("test_suite", {"manual"},
            {"//test/qemu:a_test", "//test/qemu:postsubmit_tests"})},
      {"//test/qemu:postsubmit_tests",
       Rule("test_suite", {"manual"}, {"//test/qemu:p_test"})},
      {"//test/qemu:a_test", Rule("cc_test", {"manual"})},
      {"//test/qemu:p_test", Rule("cc_test", {"manual", "postsubmit"})},
      {"//test/qemu:f_test", Rule("cc_test", {"manual"})},
      {"//test/qemu:user_test", Rule("cc_test", {})},
  };
  EXPECT_THAT(
      Check(rules, {{"//test/qemu:f_test", "//test/qemu:user_test"}}, ""),
      IsEmpty());
}

TEST(ManualTestsAccountedTest, ThePostsubmitTagAloneIsNoRun) {
  absl::btree_map<std::string, GuestRule> rules = {
      {"//t:p_test", Rule("cc_test", {"manual", "postsubmit"})}};
  EXPECT_THAT(Check(rules, {}, ""),
              ElementsAre(::testing::HasSubstr("//t:p_test is manual")));
}

TEST(ManualTestsAccountedTest, AManualTestNothingRunsIsListed) {
  absl::btree_map<std::string, GuestRule> rules = {
      {"//t:lost_test", Rule("cc_test", {"manual"})},
      {"//t:fine_test", Rule("cc_test", {})},
  };
  EXPECT_THAT(Check(rules, {}, ""),
              ElementsAre(::testing::HasSubstr("//t:lost_test is manual")));
}

// No proof, and none tried: it reads maps of strings, as the cases beside it
// do.
TEST(ManualTestsAccountedTest, APlantedProofIsAccountedForByItsProof) {
  absl::btree_map<std::string, GuestRule> rules = {
      {"//t:a_test", Rule("_verdict_test", {})},
      {"//t:a_test_planted", Rule("planted_proof_test", {"manual"})},
      {"//t:b_test", Rule("_verdict_test", {"manual"})},
      {"//t:b_test_planted", Rule("planted_proof_test", {"manual"})},
      {"//t:c_test", Rule("cc_test", {})},
      {"//t:c_test_planted", Rule("cc_test", {"manual"})},
      {"//t:gone_test_planted", Rule("planted_proof_test", {"manual"})}};
  EXPECT_THAT(
      Check(rules, {}, ""),
      ElementsAre(::testing::HasSubstr("//t:b_test is manual"),
                  ::testing::HasSubstr("//t:b_test_planted is manual"),
                  ::testing::HasSubstr("//t:c_test_planted is manual"),
                  ::testing::HasSubstr("//t:gone_test_planted is manual")));
}

TEST(ManualTestsAccountedTest, ARowNeedsARunnerThatRuns) {
  absl::btree_map<std::string, GuestRule> rules = {
      {"//t:a_test", Rule("cc_test", {"manual"})},
      {"//t:b_test", Rule("cc_test", {"manual"})},
      {"//t:c_test", Rule("cc_test", {"manual"})},
  };
  EXPECT_THAT(
      Check(rules,
            {{"//t:a_test", "//t:b_test"}, {"//t:b_test", "//t:gone_test"}},
            ""),
      ElementsAre(::testing::HasSubstr("//t:c_test is manual"),
                  ::testing::HasSubstr("//t:a_test is run by //t:b_test"),
                  ::testing::HasSubstr("//t:b_test is run by //t:gone_test")));
}

TEST(ManualTestsAccountedTest, ACiRowNeedsTheWorkflowToNameTheTest) {
  absl::btree_map<std::string, GuestRule> rules = {
      {"//t:a_test", Rule("cc_test", {"manual"})}};
  absl::btree_map<std::string, std::string> rows = {
      {"//t:a_test", std::string(kCiRunner)}};
  EXPECT_THAT(Check(rules, rows, "run //t:a_test"), IsEmpty());
  EXPECT_THAT(Check(rules, rows, "nothing"),
              ElementsAre(::testing::HasSubstr("is not named in")));
}

// A CI job that selects a tag (`ci_test_driver --tag=T --include-manual`) runs
// every manual test that carries it, as the weekly job of the kernel variants
// runs those of dcfs-kernel-6-12 and dcfs-kernel-7-3: no row for each.
TEST(ManualTestsAccountedTest, ATagACiJobSelectsRunsTheTestsThatCarryIt) {
  absl::btree_map<std::string, GuestRule> rules = {
      {"//t:a_test", Rule("cc_test", {"manual", "dcfs-kernel-6-12"})},
      {"//t:b_test", Rule("cc_test", {"manual", "other"})}};
  EXPECT_THAT(
      Check(rules, {}, "run: driver --tag=dcfs-kernel-6-12 --include-manual\n"),
      ElementsAre(::testing::HasSubstr("//t:b_test is manual")));
  EXPECT_THAT(
      Check(rules, {},
            "run: driver --include-manual --tag=dcfs-kernel-6-12 --x\n"),
      ElementsAre(::testing::HasSubstr("//t:b_test is manual")));
  // Without --include-manual the driver leaves a manual test out.
  EXPECT_THAT(Check(rules, {}, "run: driver --tag=dcfs-kernel-6-12\n"),
              ElementsAre(::testing::HasSubstr("//t:a_test is manual"),
                          ::testing::HasSubstr("//t:b_test is manual")));
  EXPECT_THAT(Check(rules, {},
                    "run: driver --tag=dcfs-kernel-6-12 --include-manual-x\n"),
              ElementsAre(::testing::HasSubstr("//t:a_test is manual"),
                          ::testing::HasSubstr("//t:b_test is manual")));
  EXPECT_THAT(Check(rules, {}, "  # driver --tag=dcfs-kernel-6-12\n"),
              ElementsAre(::testing::HasSubstr("//t:a_test is manual"),
                          ::testing::HasSubstr("//t:b_test is manual")));
  EXPECT_THAT(Check(rules, {}, "run: driver --tag=dcfs-kernel-6-123\n"),
              ElementsAre(::testing::HasSubstr("//t:a_test is manual"),
                          ::testing::HasSubstr("//t:b_test is manual")));
}

TEST(ManualTestsAccountedTest, ACommentInTheWorkflowIsNoRun) {
  absl::btree_map<std::string, GuestRule> rules = {
      {"//t:a_test", Rule("cc_test", {"manual"})}};
  absl::btree_map<std::string, std::string> rows = {
      {"//t:a_test", std::string(kCiRunner)}};
  EXPECT_THAT(Check(rules, rows, "  # runs //t:a_test\nrun //t:b_test"),
              ElementsAre(::testing::HasSubstr("outside a comment")));
}

TEST(ManualTestsAccountedTest, ASuiteIsNoRunner) {
  absl::btree_map<std::string, GuestRule> rules = {
      {"//t:a_test", Rule("cc_test", {"manual"})},
      {"//t:all", Rule("test_suite", {}, {"//t:a_test"})}};
  EXPECT_THAT(Check(rules, {{"//t:a_test", "//t:all"}}, ""),
              ElementsAre(::testing::HasSubstr("which is not a test")));
}

TEST(ManualTestsAccountedTest, ALabelWithTwoRowsIsAProblem) {
  std::vector<std::string> problems;
  absl::btree_map<std::string, std::string> rows =
      ReadRows("//t:a_test\t//t:b_test\n//t:a_test\t//t:c_test\n", problems);
  EXPECT_EQ(rows.size(), 1u);
  EXPECT_THAT(problems, ElementsAre(::testing::HasSubstr("has two rows")));
}

TEST(ManualTestsAccountedTest, ARowForATestThatRunsAnyWayIsStale) {
  absl::btree_map<std::string, GuestRule> rules = {
      {"//test/qemu:daily_manual_tests",
       Rule("test_suite", {"manual"}, {"//t:a_test"})},
      {"//t:a_test", Rule("cc_test", {"manual"})},
      {"//t:u_test", Rule("cc_test", {})}};
  EXPECT_THAT(Check(rules, {{"//t:a_test", "//t:u_test"}}, ""),
              ElementsAre(::testing::HasSubstr("delete the row")));
}

// The manual tests that a landing is to run and the suite //:presubmit does not
// hold, one line each: every manual test of formal/ and its packages (a model
// that takes minutes), and every kernel variant of the push set
// (test/qemu/kernel_variants.bzl, PUSH_TAG).
std::vector<std::string> PresubmitProblems(
    const absl::btree_map<std::string, GuestRule> &rules) {
  absl::btree_set<std::string> held = DailyTests(rules, {"//:presubmit"});
  std::vector<std::string> problems;
  for (const auto &[label, rule] : rules) {
    bool model = absl::StartsWith(label, "//formal:") ||
                 absl::StartsWith(label, "//formal/");
    if (IsManualTest(rule) && (model || HasTag(rule, "dcfs-kernel-push")) &&
        !held.contains(label)) {
      problems.push_back(absl::StrCat(
          label,
          " is a manual test that a landing runs, and //:presubmit does not "
          "hold it; fix: add it, or a suite that holds it, to //:presubmit "
          "(BUILD.bazel)"));
    }
  }
  return problems;
}

TEST(ManualTestsAccountedTest, ATestThePresubmitSuiteDoesNotHoldIsListed) {
  absl::btree_map<std::string, GuestRule> rules = {
      {"//:presubmit", Rule("test_suite", {"manual"}, {"//formal:daily"})},
      {"//formal:daily", Rule("test_suite", {"manual"}, {"//formal:a_test"})},
      {"//formal:a_test", Rule("tlc_test", {"manual"})},
      {"//formal:quick_test", Rule("tlc_test", {})},
      {"//formal:lost_test", Rule("tlc_test", {"manual"})},
      {"//formal/sub:lost_test", Rule("tlc_test", {"manual"})},
      {"//t:other_test", Rule("cc_test", {"manual"})},
      {"//t:push_test_6_12", Rule("sh_test", {"manual", "dcfs-kernel-push"})},
      {"//t:night_test_6_12", Rule("sh_test", {"manual", "dcfs-kernel-6-12"})}};
  EXPECT_THAT(
      PresubmitProblems(rules),
      ElementsAre(::testing::HasSubstr("//formal/sub:lost_test is a manual"),
                  ::testing::HasSubstr("//formal:lost_test is a manual"),
                  ::testing::HasSubstr("//t:push_test_6_12 is a manual")));
}

std::string Slurp(std::string_view variable) {
  absl::StatusOr<std::string> text =
      dcfs::ReadFileToString(dcfs::RequiredVariable(variable));
  EXPECT_TRUE(text.ok()) << variable << ": " << text.status();
  return text.value_or("");
}

// The tree: every manual test runs, and says what runs it.
TEST(ManualTestsAccountedTest, EveryManualTestOfTheTreeRuns) {
  absl::btree_map<std::string, GuestRule> rules =
      dcfs::ReadGuestGraph(Slurp("TEST_GRAPH"));
  std::vector<std::string> roots = absl::StrSplit(
      dcfs::RequiredVariable("DAILY_ROOTS"), ' ', absl::SkipEmpty());
  ASSERT_FALSE(roots.empty());
  for (const std::string &root : roots) {
    ASSERT_TRUE(rules.contains(root))
        << root << " is a root of //tools:test_graph";
  }
  std::vector<std::string> problems;
  absl::btree_map<std::string, std::string> rows =
      ReadRows(Slurp("MANUAL_RUN_BY"), problems);
  for (std::string &problem : Problems(rules, rows, Slurp("CI_YML"), roots)) {
    problems.push_back(std::move(problem));
  }
  EXPECT_EQ(absl::StrJoin(problems, "\n"), "");
}

// The tree: a landing runs every manual test that it is to run.
TEST(ManualTestsAccountedTest, ThePresubmitSuiteOfTheTreeIsWhole) {
  absl::btree_map<std::string, GuestRule> rules =
      dcfs::ReadGuestGraph(Slurp("TEST_GRAPH"));
  ASSERT_TRUE(rules.contains("//:presubmit"));
  EXPECT_EQ(absl::StrJoin(PresubmitProblems(rules), "\n"), "");
}

}  // namespace
