// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A test tagged `manual` runs only when someone names it, so one that nothing
// names runs nowhere (row F1525: three were red for weeks, unseen). Each
// manual test of the graph is in a daily suite (the postsubmit suite is one),
// or has a row of tools/manual_run_by.txt that names what runs it.
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "dcfs/testonly/files.h"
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
          const GuestRule &rule) {
  return !IsManualTest(rule) || daily.contains(label);
}

// What is wrong with the row of `label`, or "".
std::string RowProblem(const absl::btree_map<std::string, GuestRule> &rules,
                       const absl::btree_set<std::string> &daily,
                       const std::string &label, const std::string &runner,
                       std::string_view ci) {
  auto test = rules.find(label);
  if (test == rules.end() || !IsManualTest(test->second) ||
      Runs(daily, label, test->second)) {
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
  if (is_test && Runs(daily, runner, user->second)) return "";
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
    if (!IsManualTest(rule) || Runs(daily, label, rule) ||
        rows.contains(label)) {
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

const std::vector<std::string> kUnitRoots = {"//test/qemu:daily_manual_tests"};

std::vector<std::string> Check(
    const absl::btree_map<std::string, GuestRule> &rules,
    const absl::btree_map<std::string, std::string> &rows,
    std::string_view ci) {
  return Problems(rules, rows, ci, kUnitRoots);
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

std::string Slurp(std::string_view variable) {
  std::optional<std::string> path = dcfs::TestVariable(variable);
  EXPECT_TRUE(path.has_value()) << variable;
  absl::StatusOr<std::string> text = dcfs::ReadFileToString(path.value_or(""));
  EXPECT_TRUE(text.ok()) << variable << ": " << text.status();
  return text.value_or("");
}

// The tree: every manual test runs, and says what runs it.
TEST(ManualTestsAccountedTest, EveryManualTestOfTheTreeRuns) {
  absl::btree_map<std::string, GuestRule> rules =
      dcfs::ReadGuestGraph(Slurp("TEST_GRAPH"));
  std::vector<std::string> roots = absl::StrSplit(
      dcfs::TestVariable("DAILY_ROOTS").value_or(""), ' ', absl::SkipEmpty());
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

}  // namespace
