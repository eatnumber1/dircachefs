// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A test tagged `manual` runs in no gate, so an exact pin it holds (a count, a
// baseline list, a golden) goes stale unnoticed: row F4028, where
// trace_lifecycle_test_uml's pin of 13 valid traces and 277 events was 12 and
// 265 on main. A manual test that holds an exact pin must be run by something
// that runs on its own: the history gate's formal stage (a manual TLC test),
// or a CI job that selects it (a `--tag=` of ci.yml that the test carries, or
// its label named there), or it has a row of tools/unrun_exact_pins.txt.
#include <optional>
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
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/guest_test_graph.h"
#include "tools/test_environment.h"

namespace {

using ::dcfs::GuestRule;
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

// The tests Bazel expands each test_suite to, by the suite's label.
using Suites = absl::btree_map<std::string, absl::btree_set<std::string>>;

// The words of a non-comment line of the workflow that `ci` holds, that
// start with `lead` and go on to the first character not in a label or tag.
// `*open` is set for a word that a `${{` expression goes on from.
std::vector<std::pair<std::string, bool>> CiWords(std::string_view ci,
                                                  std::string_view lead) {
  std::vector<std::pair<std::string, bool>> words;
  for (std::string_view line : absl::StrSplit(ci, '\n')) {
    line = absl::StripLeadingAsciiWhitespace(line);
    if (line.empty() || line.front() == '#') continue;
    for (size_t at = line.find(lead); at != std::string_view::npos;
         at = line.find(lead, at + 1)) {
      size_t end = at + lead.size();
      while (end < line.size() &&
             (absl::ascii_isalnum(static_cast<unsigned char>(line[end])) ||
              absl::StrContains("_/:.-", line[end]))) {
        ++end;
      }
      words.emplace_back(
          std::string(line.substr(at + lead.size(), end - at - lead.size())),
          end < line.size() && line[end] == '$');
    }
  }
  return words;
}

// The indent of a line, and its text without it.
size_t Indent(std::string_view line) {
  return line.size() - absl::StripLeadingAsciiWhitespace(line).size();
}

// Whether the value of an `if:` is the literal false.
bool IsFalse(std::string_view value) {
  value = absl::StripAsciiWhitespace(value);
  if (absl::ConsumePrefix(&value, "${{") && absl::ConsumeSuffix(&value, "}}")) {
    value = absl::StripAsciiWhitespace(value);
  }
  return value == "false";
}

// What the workflow runs: the `run:` text of each step whose `if:` is not
// the literal false, without comment lines. A label or tag elsewhere (a
// `name:`, an `env:`, a comment, a step that never runs) runs nothing.
class RunText {
 public:
  std::string Of(std::string_view ci) {
    for (std::string_view raw : absl::StrSplit(ci, '\n')) Line(raw);
    EndStep();
    return std::move(text_);
  }

 private:
  void Line(std::string_view raw) {
    std::string_view line = absl::StripLeadingAsciiWhitespace(raw);
    if (line.empty() || line.front() == '#') return;
    size_t indent = Indent(raw);
    if (line == "steps:") {
      EndStep();
      steps_ = indent;
      step_.reset();
      return;
    }
    bool item = absl::StartsWith(line, "- ");
    if (steps_.has_value() && indent <= *steps_ && !item) {
      EndStep();
      steps_.reset();
      step_.reset();
    }
    if (!steps_.has_value()) return;
    if (item && (!step_.has_value() || indent <= *step_)) {
      EndStep();
      step_ = indent;
    }
    if (!step_.has_value()) return;
    if (in_block_ && indent > key_) {
      run_.append(line).append("\n");
      return;
    }
    in_block_ = false;
    size_t key_indent = indent;
    if (absl::ConsumePrefix(&line, "- ")) {
      key_indent = indent + 2;
      line = absl::StripLeadingAsciiWhitespace(line);
    }
    Key(line, key_indent, *step_);
  }

  void Key(std::string_view line, size_t indent, size_t step) {
    if (indent != step + 2) return;
    if (absl::ConsumePrefix(&line, "if:")) {
      never_ = IsFalse(line);
    } else if (absl::ConsumePrefix(&line, "run:")) {
      line = absl::StripAsciiWhitespace(line);
      in_block_ = line.empty() || line.front() == '|' || line.front() == '>';
      key_ = indent;
      if (!in_block_) run_.append(line).append("\n");
    }
  }

  void EndStep() {
    if (!never_) text_.append(run_);
    run_.clear();
    never_ = false;
    in_block_ = false;
  }

  std::optional<size_t> steps_;  // the indent of the `steps:` key
  std::optional<size_t> step_;   // the indent of the step's `- `
  size_t key_ = 0;               // the indent of the `run:` key of a block
  bool in_block_ = false;
  bool never_ = false;
  std::string run_;
  std::string text_;
};

// What runs the rule on its own, or "": the formal stage for a manual TLC
// test (it reruns those that depend on a model file the range changes), or
// a CI job: a `--tag=` of a step's `run:` that the test carries (a tag that
// goes on in a `${{ }}` expression is a prefix), or its label named there.
std::string TagRunner(const GuestRule &rule, std::string_view runs) {
  for (const auto &[tag, prefix] : CiWords(runs, "--tag=")) {
    for (const std::string &own : rule.tags) {
      if (!tag.empty() && (prefix ? absl::StartsWith(own, tag) : own == tag)) {
        return absl::StrCat("a CI job: --tag=", tag);
      }
    }
  }
  return "";
}

// The cron strings of the workflow's schedule (`- cron: "..."`).
std::vector<std::string> Crons(std::string_view ci) {
  std::vector<std::string> crons;
  for (std::string_view line : absl::StrSplit(ci, '\n')) {
    line = absl::StripLeadingAsciiWhitespace(line);
    if (!absl::ConsumePrefix(&line, "- cron:")) continue;
    line = absl::StripAsciiWhitespace(line);
    if (line.size() >= 2 && (line.front() == '"' || line.front() == '\'')) {
      crons.emplace_back(line.substr(1, line.size() - 2));
    }
  }
  return crons;
}

// Whether a job whose `if:` is `condition` runs on a schedule the workflow
// has or on a push: no condition (every trigger), a condition that names one
// of the workflow's own cron strings, one that holds for a push because it is
// the other schedules it leaves out, or one that names the push. A condition
// this cannot read counts as "not run", the safe side: the test then asks for
// a runner or a row.
bool RunsOnScheduleOrPush(std::string_view condition,
                          const std::vector<std::string> &crons) {
  condition = absl::StripAsciiWhitespace(condition);
  if (condition.empty()) return true;
  if (IsFalse(condition)) return false;
  if (absl::StrContains(condition, "github.event.schedule != ") ||
      absl::StrContains(condition, "github.event_name == 'push'")) {
    return true;
  }
  for (const std::string &cron : crons) {
    for (std::string_view quote : {"'", "\""}) {
      if (absl::StrContains(condition, absl::StrCat("github.event.schedule == ",
                                                    quote, cron, quote))) {
        return true;
      }
    }
  }
  return false;
}

// A job of the workflow: its `if:` (as written, "" for none) and its lines.
struct Job {
  std::string condition;
  std::string text;
};

// The indent of a job's name under `jobs:` and of a key of the job.
constexpr size_t kJobIndent = 2;
constexpr size_t kJobKeyIndent = 4;

// A line of the `jobs:` block: a job's name starts a job; a line goes into
// the job it is under, and an `if:` at the job's key level is its condition.
void AddJobLine(std::vector<Job> &jobs, std::string_view raw) {
  size_t indent = Indent(raw);
  std::string_view line = absl::StripLeadingAsciiWhitespace(raw);
  if (indent == kJobIndent && absl::EndsWith(line, ":")) jobs.emplace_back();
  if (jobs.empty()) return;
  jobs.back().text.append(raw).append("\n");
  if (indent == kJobKeyIndent && absl::ConsumePrefix(&line, "if:")) {
    jobs.back().condition = std::string(line);
  }
}

std::vector<Job> JobsOf(std::string_view ci) {
  std::vector<Job> jobs;
  bool in_jobs = false;
  for (std::string_view raw : absl::StrSplit(ci, '\n')) {
    std::string_view line = absl::StripLeadingAsciiWhitespace(raw);
    if (line.empty() || line.front() == '#') continue;
    if (Indent(raw) == 0) {
      in_jobs = line == "jobs:";
    } else if (in_jobs) {
      AddJobLine(jobs, raw);
    }
  }
  return jobs;
}

// What the jobs of the workflow that run on a schedule or a push run: the
// `run:` text of their steps. A job that only a person starts, or that names
// a schedule the workflow does not have, runs nothing here.
std::string ScheduledRunText(std::string_view ci) {
  std::vector<std::string> crons = Crons(ci);
  std::string text;
  for (const Job &job : JobsOf(ci)) {
    if (RunsOnScheduleOrPush(job.condition, crons)) {
      text.append(RunText().Of(job.text));
    }
  }
  return text;
}

std::string RunnerOf(const std::string &label, const GuestRule &rule,
                     std::string_view ci, const Suites &suites) {
  if (rule.kind == "_tlc_test") return "the history gate's formal stage";
  std::string runs = RunText().Of(ci);
  if (std::string tag = TagRunner(rule, runs); !tag.empty()) return tag;
  for (const auto &[word, prefix] : CiWords(runs, "//")) {
    std::string name = absl::StrCat("//", word);
    if (name == label || (prefix && absl::StartsWith(label, name))) {
      return "a CI job that names it";
    }
  }
  // A test_suite that a job on a schedule or a push runs, and Bazel expands
  // to this test: the test is run, whatever the suite's own name.
  for (const auto &[word, prefix] : CiWords(ScheduledRunText(ci), "//")) {
    auto suite = suites.find(absl::StrCat("//", word));
    if (!prefix && suite != suites.end() && suite->second.contains(label)) {
      return absl::StrCat("the suite ", suite->first,
                          " that a scheduled CI job runs");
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

std::vector<std::string> Problems(
    const absl::btree_map<std::string, GuestRule> &rules,
    const absl::btree_map<std::string, std::string> &rows, std::string_view ci,
    ReadSource source, const Suites &suites = {}) {
  std::vector<std::string> problems;
  for (const auto &[label, rule] : rules) {
    if (!IsManualTest(rule)) continue;
    std::string pin = PinOf(rule, source);
    if (pin.empty() || !RunnerOf(label, rule, ci, suites).empty() ||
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
    } else if (std::string runner = RunnerOf(label, test->second, ci, suites);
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

std::string NoSource(const std::string &) { return ""; }

std::vector<std::string> Check(
    const absl::btree_map<std::string, GuestRule> &rules,
    const absl::btree_map<std::string, std::string> &rows, std::string_view ci,
    ReadSource source = NoSource, const Suites &suites = {}) {
  return Problems(rules, rows, ci, source, suites);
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
            Steps(Step("go --tag=x-${{ matrix.b }}") +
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

TEST(UnrunExactPinsTest, ATestOfASuiteAScheduledJobRunsIsRun) {
  absl::btree_map<std::string, GuestRule> rules = {{"//t:a_test", Pinned()}};
  EXPECT_THAT(
      Check(rules, {}, Workflow(Job("nightly", kNightly, "go -- //t:daily")),
            NoSource, Daily()),
      IsEmpty());
}

TEST(UnrunExactPinsTest, AJobOfEveryPushRunsASuiteToo) {
  absl::btree_map<std::string, GuestRule> rules = {{"//t:a_test", Pinned()}};
  EXPECT_THAT(Check(rules, {}, Workflow(Job("full", "", "go -- //t:daily")),
                    NoSource, Daily()),
              IsEmpty());
}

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
  EXPECT_THAT(Check(tagged, {}, Steps(Step("go --tag= //t:b")), NoSource),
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
      ElementsAre(HasSubstr("//t:b_test holds no exact pin"),
                  HasSubstr("//t:c_test is not a manual test"),
                  HasSubstr("//t:d_test is run by the history gate's formal"),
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
  std::optional<std::string> path = dcfs::TestVariable(variable);
  EXPECT_TRUE(path.has_value()) << variable;
  absl::StatusOr<std::string> text = dcfs::ReadFileToString(path.value_or(""));
  EXPECT_TRUE(text.ok()) << variable << ": " << text.status();
  return text.value_or("");
}

// The suites the tree has, with what Bazel expands each to (the genquery of
// each, BUILD's SUITE_TESTS: `label=file` words, the file one label a line).
Suites SuitesOfTheTree() {
  Suites suites;
  for (std::string_view word :
       absl::StrSplit(dcfs::TestVariable("SUITE_TESTS").value_or(""), ' ',
                      absl::SkipEmpty())) {
    std::pair<std::string_view, std::string_view> pair =
        absl::StrSplit(word, '=');
    absl::StatusOr<std::string> text =
        dcfs::ReadFileToString(std::string(pair.second));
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
  std::string anchor = dcfs::TestVariable("TREE_ANCHOR").value_or("");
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
