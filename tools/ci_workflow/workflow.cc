// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/workflow.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

constexpr size_t kWorkflowStepIndent = 6;
constexpr size_t kActionStepIndent = 4;
// A step's keys stand two columns after its `- `.
constexpr size_t kDashWidth = 2;

// The lines of `text`, without an empty one after its last newline.
std::vector<std::string_view> Lines(std::string_view text) {
  return absl::StrSplit(absl::StripSuffix(text, "\n"), '\n');
}

bool IsComment(std::string_view line) {
  return absl::StartsWith(absl::StripLeadingAsciiWhitespace(line), "#");
}

// Whether `line` is a key of the step whose keys start with `indent`.
bool IsKeyLine(std::string_view line, std::string_view indent) {
  return absl::ConsumePrefix(&line, indent) && !line.empty() &&
         !absl::ascii_isspace(static_cast<unsigned char>(line.front()));
}

// The value of the first `key: ` line of `body`.
std::string KeyValue(std::string_view body, std::string_view indent,
                     std::string_view key) {
  std::string start = absl::StrCat(indent, key, ": ");
  for (std::string_view line : Lines(body)) {
    if (absl::ConsumePrefix(&line, start)) {
      return std::string(absl::StripAsciiWhitespace(line));
    }
  }
  return "";
}

std::string ScriptOf(std::string_view body, std::string_view indent) {
  std::vector<std::string_view> script;
  bool inside = false;
  for (std::string_view line : Lines(body)) {
    if (inside && IsKeyLine(line, indent)) break;
    if (!inside) {
      inside = absl::ConsumePrefix(&line, absl::StrCat(indent, "run:"));
      if (!inside) continue;
    }
    if (!IsComment(line)) script.push_back(line);
  }
  return absl::StrJoin(script, "\n");
}

// Reads the keys of `step` out of its body.
void ReadKeys(size_t key_indent, WorkflowStep &step) {
  std::string indent(key_indent, ' ');
  step.name = KeyValue(step.body, indent, "name");
  step.id = KeyValue(step.body, indent, "id");
  step.uses = KeyValue(step.body, indent, "uses");
  step.condition = KeyValue(step.body, indent, "if");
  step.script = ScriptOf(step.body, indent);
}

// Adds `line` to `steps`: a new step at a `- `, else a line of the last one.
void AddStepLine(std::string_view line, size_t step_indent,
                 std::string_view job, std::vector<WorkflowStep> &steps) {
  std::string dash = absl::StrCat(std::string(step_indent, ' '), "- ");
  if (absl::StartsWith(line, dash)) {
    line.remove_prefix(dash.size());
    WorkflowStep step;
    step.index = steps.size();
    step.job = std::string(job);
    step.body = absl::StrCat(std::string(dash.size(), ' '), line, "\n");
    steps.push_back(std::move(step));
  } else if (!steps.empty() && steps.back().job == job) {
    absl::StrAppend(&steps.back().body, line, "\n");
  }
}

// The `if:` of a job without the `${{ }}` around it.
std::string Unwrapped(std::string_view condition) {
  std::string_view inner = condition;
  if (absl::ConsumePrefix(&inner, "${{ ") &&
      absl::ConsumeSuffix(&inner, " }}")) {
    return std::string(inner);
  }
  return std::string(condition);
}

// The values "T" and "F" of a chain of them joined by `&&` or by `||`.
std::string_view ChainValue(std::string_view chain, bool all) {
  char decides = all ? 'F' : 'T';
  bool decided = absl::StrContains(chain, decides);
  return decided == all ? "F" : "T";
}

// Replaces the first match of `pattern`, whose one group is a chain, by the
// chain's value. Whether there was one.
bool ReduceChain(const RE2 &pattern, bool all, std::string &expression) {
  std::string_view chain;
  std::string_view whole;
  if (!RE2::PartialMatch(expression, pattern, &whole, &chain)) return false;
  auto at = static_cast<size_t>(whole.data() - expression.data());
  std::string_view value = ChainValue(chain, all);
  expression = absl::StrCat(expression.substr(0, at), value,
                            expression.substr(at + whole.size()));
  return true;
}

// Replaces each comparison of two quoted words by "T" or "F".
void DecideComparisons(std::string &expression) {
  static const absl::NoDestructor<RE2> kComparison(
      R"(('([^']*)' (==|!=) '([^']*)'))");
  std::string_view whole;
  std::string_view left;
  std::string_view comparison;
  std::string_view right;
  while (RE2::PartialMatch(expression, *kComparison, &whole, &left, &comparison,
                           &right)) {
    bool holds = (left == right) == (comparison == "==");
    auto at = static_cast<size_t>(whole.data() - expression.data());
    expression = absl::StrCat(expression.substr(0, at), holds ? "T" : "F",
                              expression.substr(at + whole.size()));
  }
}

// The steps after the line `key`, each a `- ` after `indent` spaces.
std::vector<WorkflowStep> StepsAfter(std::string_view text,
                                     std::string_view key, size_t indent) {
  std::vector<WorkflowStep> steps;
  std::pair<std::string_view, std::string_view> parts =
      absl::StrSplit(text, absl::MaxSplits(key, 1));
  for (std::string_view line : Lines(parts.second)) {
    AddStepLine(line, indent, "", steps);
  }
  for (WorkflowStep &step : steps) ReadKeys(indent + kDashWidth, step);
  return steps;
}

}  // namespace

Workflow ParseWorkflow(std::string_view text) {
  static const absl::NoDestructor<RE2> kJob(R"(  ([A-Za-z0-9_-]+):\s*)");
  Workflow workflow;
  workflow.text = std::string(text);
  bool in_jobs = false;
  for (std::string_view line : Lines(text)) {
    std::string name;
    if (absl::StartsWith(line, "jobs:")) {
      in_jobs = true;
    } else if (in_jobs && RE2::FullMatch(line, *kJob, &name)) {
      workflow.jobs.push_back({.name = name});
    } else if (!workflow.jobs.empty()) {
      WorkflowJob &job = workflow.jobs.back();
      absl::StrAppend(&job.block, line, "\n");
      AddStepLine(line, kWorkflowStepIndent, job.name, workflow.steps);
    }
  }
  for (WorkflowJob &job : workflow.jobs) {
    job.needs = absl::StrSplit(KeyValue(job.block, "    ", "needs"),
                               absl::ByAnyChar("[], "), absl::SkipEmpty());
    job.condition = Unwrapped(KeyValue(job.block, "    ", "if"));
  }
  for (WorkflowStep &step : workflow.steps) {
    ReadKeys(kWorkflowStepIndent + kDashWidth, step);
  }
  return workflow;
}

std::vector<WorkflowStep> ParseActionSteps(std::string_view text) {
  return StepsAfter(text, "\n  steps:\n", kActionStepIndent);
}

std::vector<BuildBuddyAction> ParseBuildBuddyActions(std::string_view text) {
  std::vector<std::string_view> parts = absl::StrSplit(text, "\n  - name: ");
  std::vector<BuildBuddyAction> actions;
  // The first part is what comes before the actions.
  for (size_t at = 1; at < parts.size(); ++at) {
    std::pair<std::string_view, std::string_view> lines =
        absl::StrSplit(parts[at], absl::MaxSplits('\n', 1));
    std::string body = absl::StrCat("\n", lines.second);
    actions.push_back(
        {.name = std::string(lines.first),
         .text = body,
         .steps = StepsAfter(body, "\n    steps:\n", kWorkflowStepIndent)});
  }
  return actions;
}

const WorkflowJob *absl_nullable FindJob(const Workflow &workflow,
                                         std::string_view name) {
  auto job = absl::c_find_if(
      workflow.jobs, [name](const WorkflowJob &j) { return j.name == name; });
  return job == workflow.jobs.end() ? nullptr : &*job;
}

std::string_view JobBlock(const Workflow &workflow, std::string_view name) {
  const WorkflowJob *job = FindJob(workflow, name);
  return job == nullptr ? std::string_view() : job->block;
}

std::vector<const WorkflowStep *> JobSteps(const Workflow &workflow,
                                           std::string_view name) {
  std::vector<const WorkflowStep *> steps;
  for (const WorkflowStep &step : workflow.steps) {
    if (step.job == name) steps.push_back(&step);
  }
  return steps;
}

std::string CodeLines(std::string_view text) {
  std::vector<std::string_view> lines = Lines(text);
  std::erase_if(lines, IsComment);
  return absl::StrJoin(lines, "\n");
}

std::vector<std::string> Conjuncts(std::string_view expression) {
  static const absl::NoDestructor<RE2> kExpression(R"(\$\{\{ (.*) \}\})");
  std::optional<std::string> inner = FirstGroup(expression, *kExpression);
  if (!inner.has_value()) return {};
  std::vector<std::string> terms = absl::StrSplit(*inner, " && ");
  absl::c_sort(terms);
  return terms;
}

absl::StatusOr<bool> JobRuns(std::string_view condition,
                             std::string_view kernels_result,
                             std::string_view event) {
  static const absl::NoDestructor<RE2> kGroup(R"((\(([TF](?: \|\| [TF])*)\)))");
  static const absl::NoDestructor<RE2> kAllChain(R"((([TF](?: && [TF])+)))");
  static const absl::NoDestructor<RE2> kAnyChain(R"([TF](?: \|\| [TF])*)");
  bool from_a_fork = event == kForkPullRequest;
  std::string expression = absl::StrReplaceAll(
      condition,
      {{"!cancelled()", "T"},
       {"needs.kernels.result", absl::StrCat("'", kernels_result, "'")},
       {kFromAFork, from_a_fork ? "T" : "F"},
       {"github.event_name",
        from_a_fork ? "'pull_request'" : absl::StrCat("'", event, "'")}});
  DecideComparisons(expression);
  // `&&` binds tighter, so its chains go first, then what stands alone in
  // parentheses; each step makes the text shorter.
  while (ReduceChain(*kAllChain, /*all=*/true, expression) ||
         ReduceChain(*kGroup, /*all=*/false, expression)) {
  }
  if (!RE2::FullMatch(expression, *kAnyChain)) {
    return InvalidArgumentErrorBuilder()
           << "a condition this check cannot read: " << condition;
  }
  return ChainValue(expression, /*all=*/false) == "T";
}

std::optional<std::string_view> ProgramRunAlone(std::string_view script) {
  script = absl::StripAsciiWhitespace(script);
  if (!absl::ConsumePrefix(&script, "|")) return std::nullopt;
  script = absl::StripLeadingAsciiWhitespace(script);
  if (!absl::ConsumePrefix(
          &script, "tools/bazel run --script_path=\"$RUNNER_TEMP/run.sh\" ") ||
      !absl::ConsumeSuffix(&script, "exec \"$RUNNER_TEMP/run.sh\"")) {
    return std::nullopt;
  }
  script = absl::StripTrailingAsciiWhitespace(script);
  if (script.find_first_of("|;&\n") != std::string_view::npos) {
    return std::nullopt;
  }
  return script;
}

bool Matches(std::string_view text, const RE2 &pattern) {
  return RE2::PartialMatch(text, pattern);
}

std::optional<std::string> FirstGroup(std::string_view text,
                                      const RE2 &pattern) {
  std::string group;
  if (!RE2::PartialMatch(text, pattern, &group)) return std::nullopt;
  return group;
}

std::vector<std::string> AllGroups(std::string_view text, const RE2 &pattern) {
  std::vector<std::string> groups;
  std::string group;
  while (RE2::FindAndConsume(&text, pattern, &group)) groups.push_back(group);
  return groups;
}

std::optional<int> FirstNumber(std::string_view text, const RE2 &pattern) {
  std::optional<std::string> digits = FirstGroup(text, pattern);
  int number = 0;
  if (!digits.has_value() || !absl::SimpleAtoi(*digits, &number)) {
    return std::nullopt;
  }
  return number;
}

void Require(bool holds, std::string_view problem, Problems &problems) {
  if (!holds) problems.emplace_back(problem);
}

void Append(const Problems &more, Problems &problems) {
  problems.insert(problems.end(), more.begin(), more.end());
}

}  // namespace dcfs
