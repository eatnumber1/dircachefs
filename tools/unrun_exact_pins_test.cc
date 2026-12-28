// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A test tagged `manual` runs in no gate, so an exact pin it holds (a count, a
// baseline list, a golden) goes stale unnoticed: row F4028, where
// trace_lifecycle_test_uml's pin of 13 valid traces and 277 events was 12 and
// 265 on main. A manual test that holds an exact pin must be run by something
// that runs on its own: the history gate (//:presubmit, a manual TLC test), or
// a CI job that selects it (a `--tag=` of ci.yml that the test carries, or
// its label named there), or it has a row of tools/unrun_exact_pins.txt.
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/ci_runners.h"
#include "tools/guest_test_graph.h"
#include "tools/test_environment.h"

namespace {

using ::dcfs::GuestRule;
using ::dcfs::RunnerOf;
using ::dcfs::Suites;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

// The text of the file a label of the graph names, "" if it has none.
using ReadSource = absl::FunctionRef<std::string(const std::string &label)>;

bool IsManualTest(const GuestRule &rule) {
  return absl::EndsWith(rule.kind, "_test") &&
         absl::c_linear_search(rule.tags, "manual");
}

// Words of a guest script that name a file of expected results: its failures
// or divergences must match the list exactly, in both directions.
constexpr std::string_view kPinAttributes[] = {"exact_list", "uml_expect",
                                               "expect_distinct_states"};

constexpr std::string_view kBaselineWords[] = {
    "expected_failures", "expected_divergences", "backing_divergences"};

// What exact pin the rule holds, or "" if none: an attribute that pins a
// count or a result (exact_list, uml_expect, expect_distinct_states), or a
// guest script that reads a baseline list.
std::string PinOf(const GuestRule &rule, ReadSource source) {
  for (std::string_view attribute : kPinAttributes) {
    if (absl::StrContains(rule.xml, absl::StrCat("name=\"", attribute, "\""))) {
      return std::string(attribute);
    }
  }
  for (const std::string &input : rule.inputs) {
    if (!absl::EndsWith(input, ".sh") || !absl::StrContains(input, ":guest/")) {
      continue;
    }
    std::string text = source(input);
    for (std::string_view word : kBaselineWords) {
      if (absl::StrContains(text, word)) {
        return absl::StrCat("reads ", word, " (", input, ")");
      }
    }
  }
  return "";
}

absl::btree_map<std::string, std::string> ReadRows(
    std::string_view text, std::vector<std::string> &problems) {
  absl::btree_map<std::string, std::string> rows;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (line.empty() || line.front() == '#') continue;
    std::vector<std::string_view> fields = absl::StrSplit(line, '\t');
    if (fields.size() < 2 || absl::StripAsciiWhitespace(fields[1]).empty()) {
      problems.push_back(absl::StrCat(
          "unrun_exact_pins.txt: ", fields[0],
          " has no reason; fix: write `label<TAB>why nothing runs it yet`"));
      continue;
    }
    if (!rows.try_emplace(std::string(fields[0]), fields[1]).second) {
      problems.push_back(absl::StrCat("unrun_exact_pins.txt: ", fields[0],
                                      " has two rows; fix: delete one"));
    }
  }
  return rows;
}

// The pin a `_uml` twin reads: its own, or the baseline lists of the guest
// script it names after `--e2e` (a UML guest's script is not one of its
// inputs, and the twin is a cc_test).
std::string TwinPinOf(const GuestRule &twin, ReadSource source) {
  GuestRule seen = twin;
  for (size_t i = 0; i + 1 < twin.args.size(); ++i) {
    if (twin.args[i] == "--e2e") {
      seen.inputs.push_back(
          absl::StrCat("//test/qemu:guest/", twin.args[i + 1]));
    }
  }
  return PinOf(seen, source);
}

// What runs the test: a runner of its own, or its `_uml` twin of the graph,
// which reads the same pin (the baseline list or pinned value PinOf names,
// compared) and has a runner itself: the QEMU target of a case that runs as
// <name>_uml is the row-bearer of the list the UML guest reads.
std::string RunnerOfOrOfItsUmlTwin(
    const std::string &label, const GuestRule &rule,
    const absl::btree_map<std::string, GuestRule> &rules, std::string_view ci,
    const Suites &suites, ReadSource source) {
  if (std::string runner = RunnerOf(label, rule, ci, suites); !runner.empty()) {
    return runner;
  }
  auto twin = rules.find(absl::StrCat(label, "_uml"));
  if (twin == rules.end() ||
      TwinPinOf(twin->second, source) != PinOf(rule, source)) {
    return "";
  }
  std::string runner = RunnerOf(twin->first, twin->second, ci, suites);
  return runner.empty() ? "" : absl::StrCat(twin->first, ": ", runner);
}

std::vector<std::string> Problems(
    const absl::btree_map<std::string, GuestRule> &rules,
    const absl::btree_map<std::string, std::string> &rows, std::string_view ci,
    ReadSource source, const Suites &suites = {}) {
  std::vector<std::string> problems;
  for (const auto &[label, rule] : rules) {
    if (!IsManualTest(rule)) continue;
    std::string pin = PinOf(rule, source);
    if (pin.empty() ||
        !RunnerOfOrOfItsUmlTwin(label, rule, rules, ci, suites, source)
             .empty() ||
        rows.contains(label)) {
      continue;
    }
    problems.push_back(absl::StrCat(
        label, " is manual and holds an exact pin (", pin,
        ") that nothing runs, so it goes stale unnoticed (F4028); fix: give "
        "it a runner (a CI job that selects it by a --tag it carries, or "
        "names its label), or drop the manual tag, or drop the pin; only if "
        "none can be done now, add a row `",
        label,
        "<TAB>reason` to tools/unrun_exact_pins.txt, a list that only "
        "shrinks, so the row needs a Grows: trailer"));
  }
  for (const auto &[label, reason] : rows) {
    auto test = rules.find(label);
    std::string stale;
    if (test == rules.end() || !IsManualTest(test->second)) {
      stale = "is not a manual test of the graph";
    } else if (PinOf(test->second, source).empty()) {
      stale = "holds no exact pin";
    } else if (std::string runner = RunnerOfOrOfItsUmlTwin(
                   label, test->second, rules, ci, suites, source);
               !runner.empty()) {
      stale = absl::StrCat("is run by ", runner);
    }
    if (!stale.empty()) {
      problems.push_back(absl::StrCat("unrun_exact_pins.txt: ", label, " ",
                                      stale, "; fix: delete the row"));
    }
  }
  return problems;
}

GuestRule Rule(std::string_view kind, std::vector<std::string> tags,
               std::string xml = "", std::vector<std::string> inputs = {}) {
  GuestRule rule;
  rule.kind = std::string(kind);
  rule.tags = std::move(tags);
  rule.xml = std::move(xml);
  rule.inputs = std::move(inputs);
  return rule;
}

// NOLINTNEXTLINE(modernize-use-string-view): a ReadSource returns a string
std::string NoSource(const std::string &) { return ""; }

std::vector<std::string> Check(
    const absl::btree_map<std::string, GuestRule> &rules,
    const absl::btree_map<std::string, std::string> &rows, std::string_view ci,
    ReadSource source = NoSource, const Suites &suites = {}) {
  // A text of steps alone is the steps of a job of the workflow: tags,
  // labels and suites are looked for in the jobs of a workflow only.
  std::string workflow(ci);
  if (!absl::StrContains(ci, "jobs:")) {
    workflow = absl::StrCat("jobs:\n  job:\n", ci);
  }
  return Problems(rules, rows, workflow, source, suites);
}

TEST(UnrunExactPinsTest, AnExactPinOnAManualTestNothingRunsIsRefused) {
  for (std::string_view attribute : kPinAttributes) {
    SCOPED_TRACE(attribute);
    absl::btree_map<std::string, GuestRule> rules = {
        {"//t:a_test",
         Rule("_tla_trace_test", {"manual"},
              absl::StrCat("<label name=\"", attribute, "\"/>"))}};
    EXPECT_THAT(Check(rules, {}, ""),
                ElementsAre(AllOf(HasSubstr("//t:a_test is manual"),
                                  HasSubstr(std::string(attribute)),
                                  HasSubstr("fix: give it a runner"),
                                  HasSubstr("drop the manual tag"),
                                  HasSubstr("drop the pin"))));
  }
}

TEST(UnrunExactPinsTest, ABaselineListAGuestScriptReadsIsAPin) {
  absl::btree_map<std::string, GuestRule> rules = {
      {"//t:a_test", Rule("_host_sh_test", {"manual"}, "", {"//t:guest/x.sh"})},
      {"//t:b_test",
       Rule("_host_sh_test", {"manual"}, "", {"//t:guest/y.sh"})}};
  auto source = [](const std::string &label) -> std::string {
    if (label == "//t:guest/x.sh") return "diff expected_divergences\n";
    return "ls\n";
  };
  EXPECT_THAT(Check(rules, {}, "", source),
              ElementsAre(HasSubstr("//t:a_test is manual and holds an exact "
                                    "pin (reads expected_divergences")));
}

TEST(UnrunExactPinsTest, ATestWithNoPinOrNotManualIsLeftAlone) {
  absl::btree_map<std::string, GuestRule> rules = {
      {"//t:a_test", Rule("cc_test", {"manual"})},
      {"//t:b_test",
       Rule("cc_test", {}, "<int name=\"expect_distinct_states\"/>")}};
  EXPECT_THAT(Check(rules, {}, ""), IsEmpty());
}

TEST(UnrunExactPinsTest, AManualTlcTestIsRunByTheFormalStage) {
  absl::btree_map<std::string, GuestRule> rules = {
      {"//t:a_test", Rule("_tlc_test", {"manual"},
                          "<int name=\"expect_distinct_states\"/>")}};
  EXPECT_THAT(Check(rules, {}, ""), IsEmpty());
}

// A step of the workflow with `run:` text, and the lines around it.
std::string Step(std::string_view run, std::string_view extra = "") {
  return absl::StrCat("      - name: a step\n", extra, "        run: ", run,
                      "\n");
}

// The text of a job whose steps are `steps`.
std::string Steps(std::string_view steps) {
  return absl::StrCat("    steps:\n", steps);
}

GuestRule Pinned(std::vector<std::string> tags = {}) {
  tags.emplace_back("manual");
  return Rule("cc_test", std::move(tags), "<label name=\"exact_list\"/>");
}

TEST(UnrunExactPinsTest, ACiTagOrLabelOfARunRunsATest) {
  absl::btree_map<std::string, GuestRule> rules = {
      {"//t:a_test", Pinned({"x-ext4"})}, {"//t:b_long_test_ext4", Pinned()}};
  EXPECT_THAT(
      Check(rules, {},
            Steps(Step("go --tag=x-${{ matrix.b }} --include-manual") +
                  Step("go --targets=//t:b_long_test_${{ matrix.fs }}"))),
      IsEmpty());
  EXPECT_THAT(Check(rules, {},
                    Steps(Step("go --tag=y-${{ matrix.b }}") +
                          Step("go //t:b_long_test_ext4"))),
              ElementsAre(HasSubstr("//t:a_test is manual")));
}

TEST(UnrunExactPinsTest, ALabelInABlockOfARunRunsATest) {
  absl::btree_map<std::string, GuestRule> rules = {{"//t:a_test", Pinned()}};
  EXPECT_THAT(Check(rules, {},
                    Steps("      - name: a step\n"
                          "        run: |\n"
                          "          go \\\n"
                          "            //t:a_test\n"
                          "      - name: next\n")),
              IsEmpty());
}

TEST(UnrunExactPinsTest, ACommentOfTheWorkflowRunsNothing) {
  absl::btree_map<std::string, GuestRule> rules = {{"//t:a_test", Pinned()}};
  EXPECT_THAT(Check(rules, {}, "  # runs //t:a_test and --tag=manual\n"),
              ElementsAre(HasSubstr("//t:a_test is manual")));
  EXPECT_THAT(Check(rules, {},
                    Steps("      - run: |\n"
                          "          # //t:a_test\n"
                          "          go\n")),
              ElementsAre(HasSubstr("//t:a_test is manual")));
}

TEST(UnrunExactPinsTest, AStepThatNeverRunsRunsNothing) {
  absl::btree_map<std::string, GuestRule> rules = {
      {"//t:a_test", Pinned({"x"})}};
  for (std::string_view condition :
       {"        if: false\n", "        if: ${{ false }}\n"}) {
    SCOPED_TRACE(condition);
    EXPECT_THAT(
        Check(rules, {}, Steps(Step("go //t:a_test --tag=x", condition))),
        ElementsAre(HasSubstr("//t:a_test is manual")));
    // The condition may follow the run, and a true one changes nothing.
    EXPECT_THAT(
        Check(rules, {},
              Steps(Step("go //t:a_test", "") + std::string(condition))),
        ElementsAre(HasSubstr("//t:a_test is manual")));
  }
  EXPECT_THAT(
      Check(rules, {},
            Steps(Step("go //t:a_test", "        if: ${{ github.x }}\n"))),
      IsEmpty());
}

TEST(UnrunExactPinsTest, ANameOrAnEnvOfAStepRunsNothing) {
  absl::btree_map<std::string, GuestRule> rules = {
      {"//t:a_test", Pinned({"x"})}};
  EXPECT_THAT(Check(rules, {},
                    Steps("      - name: runs //t:a_test --tag=x\n"
                          "        run: go\n")),
              ElementsAre(HasSubstr("//t:a_test is manual")));
  EXPECT_THAT(Check(rules, {},
                    "    env:\n"
                    "      TESTS: //t:a_test\n"
                    "      TAG: --tag=x\n"
                    "    steps:\n"
                    "      - run: go\n"),
              ElementsAre(HasSubstr("//t:a_test is manual")));
}

// The nightly job of the workflow, as ci.yml writes it: a schedule, and a job
// that its cron string selects and that runs a test_suite.
constexpr std::string_view kSchedule =
    "on:\n"
    "  schedule:\n"
    "    - cron: \"11 8 * * *\"\n";

std::string Job(std::string_view name, std::string_view condition,
                std::string_view run) {
  return absl::StrCat("  ", name, ":\n", condition, "    steps:\n", Step(run));
}

constexpr std::string_view kNightly =
    "    if: ${{ github.event.schedule == '11 8 * * *' }}\n";

std::string Workflow(std::string_view jobs) {
  return absl::StrCat(kSchedule, "jobs:\n", jobs);
}

Suites Daily() { return {{"//t:daily", {"//t:a_test"}}}; }

struct RunningJob {
  std::string_view name;
  std::string_view job;
  std::string_view condition;
};

class UnrunExactPinsSuiteTest : public testing::TestWithParam<RunningJob> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(UnrunExactPinsSuiteTest, ItsTestIsRun) {
  absl::btree_map<std::string, GuestRule> rules = {{"//t:a_test", Pinned()}};
  EXPECT_THAT(Check(rules, {},
                    Workflow(Job(GetParam().job, GetParam().condition,
                                 "go -- //t:daily")),
                    NoSource, Daily()),
              IsEmpty());
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, UnrunExactPinsSuiteTest,
    testing::Values(RunningJob{"ATestOfASuiteAScheduledJobRunsIsRun", "nightly",
                               kNightly},
                    RunningJob{"AJobOfEveryPushRunsASuiteToo", "full", ""}),
    bedrock::CaseName());

TEST(UnrunExactPinsTest, ATestTheSuiteLeavesOutIsNotRun) {
  // Another package's test, a postsubmit one the suite does not hold, or a
  // target nobody lists in the suite: only the suite's own tests run.
  absl::btree_map<std::string, GuestRule> rules = {
      {"//t:a_test", Pinned()},
      {"//t:left_out_test", Pinned()},
      {"//other:b_test", Pinned()}};
  EXPECT_THAT(
      Check(rules, {}, Workflow(Job("nightly", kNightly, "go -- //t:daily")),
            NoSource, Daily()),
      ElementsAre(HasSubstr("//other:b_test is manual"),
                  HasSubstr("//t:left_out_test is manual")));
}

TEST(UnrunExactPinsTest, ASuiteThatLostItsTestRunsNothing) {
  absl::btree_map<std::string, GuestRule> rules = {{"//t:a_test", Pinned()}};
  EXPECT_THAT(
      Check(rules, {}, Workflow(Job("nightly", kNightly, "go -- //t:daily")),
            NoSource, {{"//t:daily", {}}}),
      ElementsAre(HasSubstr("//t:a_test is manual")));
  // A suite the tree has no expansion of is no runner either.
  EXPECT_THAT(
      Check(rules, {}, Workflow(Job("nightly", kNightly, "go -- //t:gone")),
            NoSource, Daily()),
      ElementsAre(HasSubstr("//t:a_test is manual")));
}

TEST(UnrunExactPinsTest, AJobThatRunsOnNoScheduleOrPushRunsNoSuite) {
  absl::btree_map<std::string, GuestRule> rules = {{"//t:a_test", Pinned()}};
  // No job runs the suite.
  EXPECT_THAT(Check(rules, {}, Workflow(Job("nightly", kNightly, "go")),
                    NoSource, Daily()),
              ElementsAre(HasSubstr("//t:a_test is manual")));
  // A job that only a person starts, one whose condition is false, and one
  // that names a schedule the workflow does not have.
  for (std::string_view condition :
       {"    if: ${{ github.event_name == 'workflow_dispatch' }}\n",
        "    if: false\n",
        "    if: ${{ github.event.schedule == '1 2 * * *' }}\n"}) {
    SCOPED_TRACE(condition);
    EXPECT_THAT(
        Check(rules, {}, Workflow(Job("manual", condition, "go -- //t:daily")),
              NoSource, Daily()),
        ElementsAre(HasSubstr("//t:a_test is manual")));
  }
}

TEST(UnrunExactPinsTest, AScheduleThatTheWorkflowLostRunsNothing) {
  absl::btree_map<std::string, GuestRule> rules = {{"//t:a_test", Pinned()}};
  EXPECT_THAT(Check(rules, {},
                    absl::StrCat("jobs:\n",
                                 Job("nightly", kNightly, "go -- //t:daily")),
                    NoSource, Daily()),
              ElementsAre(HasSubstr("//t:a_test is manual")));
}

// A form of the workflow that is not read counts as "not run": the test then
// asks for a runner or a row, so what is not understood is refused loudly.
TEST(UnrunExactPinsTest, AFormOfTheWorkflowNotReadRunsNothing) {
  absl::btree_map<std::string, GuestRule> rules = {{"//t:a_test", Pinned()}};
  auto nightly = [](std::string_view cron_line) {
    return absl::StrCat("on:\n  schedule:\n", cron_line, "jobs:\n",
                        Job("nightly", kNightly, "go -- //t:daily"));
  };
  // A single-quoted cron string is read; an unquoted one, an empty one and
  // one of a single character are not, and then no job names a schedule.
  EXPECT_THAT(Check(rules, {}, nightly("    - cron: '11 8 * * *'\n"), NoSource,
                    Daily()),
              IsEmpty());
  for (std::string_view line :
       {"    - cron: 11 8 * * *\n", "    - cron:\n", "    - cron: x\n"}) {
    SCOPED_TRACE(line);
    EXPECT_THAT(Check(rules, {}, nightly(line), NoSource, Daily()),
                ElementsAre(HasSubstr("//t:a_test is manual")));
  }
  // A line under `jobs:` before the first job's name, and one under `steps:`
  // before the first step, run nothing.
  EXPECT_THAT(
      Check(rules, {},
            absl::StrCat(kSchedule, "jobs:\n  stray\n", "  nightly:\n",
                         kNightly, "    steps:\n      run: go -- //t:daily\n"),
            NoSource, Daily()),
      ElementsAre(HasSubstr("//t:a_test is manual")));
  // A step list at the indent of its `steps:` key, and a key of the job
  // after it, are read.
  EXPECT_THAT(Check(rules, {},
                    absl::StrCat(kSchedule, "jobs:\n  nightly:\n", kNightly,
                                 "    steps:\n    - name: a\n",
                                 "      run: go\n    - run: go -- //t:daily\n",
                                 "    timeout-minutes: 5\n"),
                    NoSource, Daily()),
              IsEmpty());
  // A folded block (`run: >`) and a run with its text on the next lines.
  EXPECT_THAT(Check(rules, {},
                    absl::StrCat(kSchedule, "jobs:\n  nightly:\n", kNightly,
                                 "    steps:\n      - run: >\n",
                                 "          go -- //t:daily\n"),
                    NoSource, Daily()),
              IsEmpty());
  // A `run:` with nothing after it on its line takes the lines under it, and
  // a list inside a step (deeper than the step's own `- `) starts no step.
  EXPECT_THAT(Check(rules, {},
                    absl::StrCat(kSchedule, "jobs:\n  nightly:\n", kNightly,
                                 "    steps:\n      - uses: x\n",
                                 "        with:\n          - y\n",
                                 "        run:\n          go -- //t:daily\n"),
                    NoSource, Daily()),
              IsEmpty());
  // An empty tag word (`--tag=`) selects nothing.
  absl::btree_map<std::string, GuestRule> tagged = {
      {"//t:a_test", Pinned({"x"})}};
  EXPECT_THAT(Check(tagged, {}, Steps(Step("go --tag= --include-manual //t:b")),
                    NoSource),
              ElementsAre(HasSubstr("//t:a_test is manual")));
}

// A tag or a label that only a person's job names runs nothing; and a
// manual test is run by a tag only where the same command says
// --include-manual (ci_test_driver leaves manual tests out of a listing
// without it).
TEST(UnrunExactPinsTest,
     ATagOrLabelOfAPersonsJobOrWithoutIncludeManualRunsNothing) {
  absl::btree_map<std::string, GuestRule> rules = {
      {"//t:a_test", Pinned({"x"})}, {"//t:b_test", Pinned()}};
  std::string person = absl::StrCat(
      kSchedule, "jobs:\n",
      Job("hand", "    if: ${{ github.event_name == 'workflow_dispatch' }}\n",
          "go --tag=x --include-manual //t:b_test"));
  EXPECT_THAT(Check(rules, {}, person, NoSource),
              ElementsAre(HasSubstr("//t:a_test is manual"),
                          HasSubstr("//t:b_test is manual")));
  std::string without = Workflow(Job("full", "", "go --tag=x"));
  EXPECT_THAT(Check(rules, {}, without, NoSource),
              ElementsAre(HasSubstr("//t:a_test is manual"),
                          HasSubstr("//t:b_test is manual")));
  std::string with = absl::StrCat(
      kSchedule, "jobs:\n  full:\n    steps:\n      - run: |\n",
      "          go --tag=x \\\n", "            --include-manual //t:b_test\n");
  EXPECT_THAT(Check(rules, {}, with, NoSource), IsEmpty());
}

// A UML guest: a cc_test whose script is named after `--e2e`.
GuestRule UmlTwin(std::string_view script_label) {
  GuestRule twin = Rule("cc_test", {"manual"});
  twin.args = {"--e2e",
               std::string(script_label.substr(script_label.rfind('/') + 1))};
  return twin;
}

// The QEMU target X of a case that runs as X_uml is run when X_uml reads the
// same pin and has a runner: the pin is compared, not assumed.
TEST(UnrunExactPinsTest, ATestIsRunWhenItsUmlTwinReadsTheSamePinAndIsRun) {
  auto source = [](const std::string &label) -> std::string {
    if (label == "//test/qemu:guest/x.sh") return "diff expected_failures\n";
    if (label == "//test/qemu:guest/y.sh") return "diff backing_divergences\n";
    return "";
  };
  auto rules = [](std::string_view twin_script) {
    return absl::btree_map<std::string, GuestRule>{
        {"//t:a_test",
         Rule("_host_sh_test", {"manual"}, "", {"//test/qemu:guest/x.sh"})},
        {"//t:a_test_uml", UmlTwin(twin_script)}};
  };
  std::string ci = Workflow(Job("nightly", kNightly, "go -- //t:daily"));
  Suites twin_in_suite = {{"//t:daily", {"//t:a_test_uml"}}};
  EXPECT_THAT(
      Check(rules("//test/qemu:guest/x.sh"), {}, ci, source, twin_in_suite),
      IsEmpty());
  // The twin has no runner: the QEMU target is refused.
  EXPECT_THAT(Check(rules("//test/qemu:guest/x.sh"), {}, ci, source, {}),
              ElementsAre(HasSubstr("//t:a_test is manual")));
  // The twin reads another list: the QEMU target is refused.
  EXPECT_THAT(
      Check(rules("//test/qemu:guest/y.sh"), {}, ci, source, twin_in_suite),
      ElementsAre(HasSubstr("//t:a_test is manual")));
}

TEST(UnrunExactPinsTest, ARowAcceptsATestAndAStaleRowIsRefused) {
  absl::btree_map<std::string, GuestRule> rules = {
      {"//t:a_test",
       Rule("cc_test", {"manual"}, "<label name=\"exact_list\"/>")},
      {"//t:b_test", Rule("cc_test", {"manual"})},
      {"//t:c_test", Rule("cc_test", {}, "<label name=\"exact_list\"/>")},
      {"//t:d_test", Rule("_tlc_test", {"manual"},
                          "<int name=\"expect_distinct_states\"/>")}};
  EXPECT_THAT(
      Check(rules,
            {{"//t:a_test", "why"},
             {"//t:b_test", "why"},
             {"//t:c_test", "why"},
             {"//t:d_test", "why"},
             {"//t:gone_test", "why"}},
            ""),
      ElementsAre(
          HasSubstr("//t:b_test holds no exact pin"),
          HasSubstr("//t:c_test is not a manual test"),
          HasSubstr("//t:d_test is run by the history gate (//:presubmit)"),
          HasSubstr("//t:gone_test is not a manual test")));
}

TEST(UnrunExactPinsTest, ARowNeedsAReasonAndAnotherRowIsAProblem) {
  std::vector<std::string> problems;
  absl::btree_map<std::string, std::string> rows =
      ReadRows("//t:a_test\n//t:b_test\tr\n//t:b_test\tq\n", problems);
  EXPECT_EQ(rows.size(), 1u);
  EXPECT_THAT(problems, ElementsAre(HasSubstr("//t:a_test has no reason"),
                                    HasSubstr("//t:b_test has two rows")));
}

std::string Slurp(std::string_view variable) {
  absl::StatusOr<std::string> text =
      dcfs::ReadFileToString(dcfs::RequiredVariable(variable));
  EXPECT_TRUE(text.ok()) << variable << ": " << text.status();
  return text.value_or("");
}

// The suites the tree has, with what Bazel expands each to (the genquery of
// each, BUILD's SUITE_TESTS: `label=file` words, the file one label a line).
Suites SuitesOfTheTree() {
  Suites suites;
  for (std::string_view word : absl::StrSplit(
           dcfs::RequiredVariable("SUITE_TESTS"), ' ', absl::SkipEmpty())) {
    std::pair<std::string_view, std::string_view> pair =
        absl::StrSplit(word, '=');
    absl::StatusOr<std::string> text = dcfs::ReadFileToString(pair.second);
    EXPECT_TRUE(text.ok()) << pair.second << ": " << text.status();
    for (std::string_view test :
         absl::StrSplit(text.value_or(""), '\n', absl::SkipEmpty())) {
      suites[std::string(pair.first)].insert(std::string(test));
    }
  }
  // A suite that expands to nothing would make the suites no runner at all.
  EXPECT_THAT(suites, Not(IsEmpty()));
  return suites;
}

// The tree: every manual test that holds an exact pin has a runner or a row.
TEST(UnrunExactPinsTest, EveryExactPinOfTheTreeIsRunOrListed) {
  absl::btree_map<std::string, GuestRule> rules =
      dcfs::ReadGuestGraph(Slurp("TEST_GRAPH"));
  std::string anchor = dcfs::RequiredVariable("TREE_ANCHOR");
  std::string tree = anchor.substr(0, anchor.rfind('/'));
  auto source = [&tree](const std::string &label) {
    absl::StatusOr<std::string> text =
        dcfs::ReadFileToString(dcfs::GuestPathOf(label, tree).string());
    return text.value_or("");
  };
  std::vector<std::string> problems;
  absl::btree_map<std::string, std::string> rows =
      ReadRows(Slurp("UNRUN_EXACT_PINS"), problems);
  for (std::string &problem :
       Problems(rules, rows, Slurp("CI_YML"), source, SuitesOfTheTree())) {
    problems.push_back(std::move(problem));
  }
  EXPECT_EQ(absl::StrJoin(problems, "\n"), "");
}

}  // namespace
