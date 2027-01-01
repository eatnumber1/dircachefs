// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/push_jobs.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "re2/re2.h"
#include "tools/ci_workflow/nightly.h"
#include "tools/ci_workflow/workflow.h"

namespace dcfs {
namespace {

// The changes that ci.yml tests. buildbuddy.yaml judges a pull request from a
// branch of this repository.
constexpr auto kChangeEvents =
    std::to_array<std::string_view>({"push", kForkPullRequest});

// What JobRuns calls a pull request from a branch of this repository.
constexpr std::string_view kOwnPullRequest = "pull_request";

// A tag that the driver leaves out, and the job that runs its tests; no job
// for the tests that run by name only.
struct TagOwner {
  std::string_view tag;
  std::string_view job;
};
constexpr auto kTagOwners = std::to_array<TagOwner>({
    {.tag = "manual", .job = ""},
    {.tag = "xfstests", .job = "xfstests"},
    {.tag = "clang_tidy", .job = "clang-tidy"},
    {.tag = "llvm_static_analyzer", .job = "static-analyzer"},
});

// The step of a job that judges from the last judged commit.
struct Judge {
  std::string_view job;
  std::string_view marker;
  std::string_view verdict_step;
  // Where the step starts when no run left its marker. For the coverage job it
  // is the last commit it passed at before it left one (run 51200366265).
  std::string_view fallback;
};
constexpr auto kJudges = std::to_array<Judge>({
    {.job = "coverage",
     .marker = "diff-coverage-judged",
     .verdict_step = "diffcov",
     .fallback = "30e22cf623153dab24d5d397299dc0339d27d235"},
});

std::vector<std::string> LabelsIn(std::string_view text) {
  static const absl::NoDestructor<RE2> kLabel(R"re("(//[^"]+)")re");
  return AllGroups(text, *kLabel);
}

// The lines of .bazelrc that filter the tests of every run.
Problems FilterProblems(std::string_view bazelrc) {
  static const absl::NoDestructor<RE2> kEveryRun(
      R"(^(test|build|common)(:fast|:presubmit)?\s)");
  static const absl::NoDestructor<RE2> kFilter(
      R"(--test_(tag|size|timeout|lang)_filters\b)");
  Problems problems;
  for (std::string_view line : absl::StrSplit(bazelrc, '\n')) {
    Require(!Matches(line, *kEveryRun) || !Matches(line, *kFilter) ||
                line == "test:fast --test_size_filters=small" ||
                line == "test:presubmit --test_size_filters=small,medium",
            absl::StrCat(".bazelrc filters the tests of every run: ", line),
            problems);
  }
  return problems;
}

// The text of the rule of the BUILD file `build` with the name `name`, or
// nullopt.
std::optional<std::string> RuleText(std::string_view build,
                                    std::string_view name) {
  std::string named = absl::StrCat("    name = \"", name, "\",");
  std::string rule;
  bool found = false;
  for (std::string_view line : absl::StrSplit(build, '\n')) {
    if (!line.empty() && line.front() != ' ' && absl::EndsWith(line, "(")) {
      rule.clear();
    }
    absl::StrAppend(&rule, line, "\n");
    found = found || line == named;
    if (line == ")" && found) return rule;
  }
  return std::nullopt;
}

// Why `presubmit` would not run the rule of `label`.
Problems LabelProblems(std::string_view build, std::string_view label) {
  // The tags of the tests that the driver leaves out of `presubmit`.
  constexpr auto kLeftOutTags = std::to_array<std::string_view>(
      {"manual", "xfstests", "llvm_static_analyzer"});
  static const absl::NoDestructor<RE2> kSize(
      R"re((?m)^    size = "(small|medium)",$)re");
  std::string_view name = label;
  if (!absl::ConsumePrefix(&name, "//tools:")) {
    return {absl::StrCat(label, " is not in //tools")};
  }
  std::optional<std::string> rule = RuleText(build, name);
  if (!rule.has_value()) return {absl::StrCat("no rule for ", label)};
  Problems problems;
  Require(Matches(*rule, *kSize),
          absl::StrCat(label, " is not small or medium, which presubmit needs"),
          problems);
  for (std::string_view tag : kLeftOutTags) {
    Require(!absl::StrContains(*rule, absl::StrCat("\"", tag, "\"")),
            absl::StrCat(label, " is tagged ", tag,
                         ", which the driver leaves out"),
            problems);
  }
  return problems;
}

Problems LeftOutProblems(const TreeCheckRun &run) {
  Problems problems;
  for (const auto &[list, left_out] : run.left_out) {
    if (!left_out.has_value()) {
      problems.push_back(
          absl::StrCat(list, " was not read from the test driver"));
      continue;
    }
    for (const std::string &label : run.labels) {
      Require(!absl::c_linear_search(*left_out, label),
              absl::StrCat(label, " is in ", list,
                           ", which the driver leaves out of some runs"),
              problems);
    }
  }
  return problems;
}

// Whether the job `name` runs on `event` after `kernels` ended with
// `result`. A condition that cannot be read does not run it.
bool RunsOn(const Workflow &ci, std::string_view name, std::string_view result,
            std::string_view event) {
  const WorkflowJob *job = FindJob(ci, name);
  if (job == nullptr) return false;
  absl::StatusOr<bool> runs = JobRuns(
      absl::StrReplaceAll(job->condition, {{"github.event.schedule", "''"}}),
      result, event);
  return runs.ok() && *runs;
}

// Whether the schedule `cron` runs `job` after `kernels` ended with `result`.
// An error if the condition cannot be read.
absl::StatusOr<bool> RunsOnCron(const WorkflowJob &job, std::string_view cron,
                                std::string_view result) {
  static const absl::NoDestructor<RE2> kInput(R"(inputs\.\w+)");
  std::string condition = absl::StrReplaceAll(
      job.condition, {{"github.event.schedule", absl::StrCat("'", cron, "'")},
                      {"github.ref ", "'refs/heads/main' "}});
  RE2::GlobalReplace(&condition, *kInput, "'' == 'true'");
  return JobRuns(condition, result, "schedule");
}

// Whether the nightly run runs `job` after `kernels` ended with `result`. A
// condition that cannot be read does not run it.
bool RunsAtNight(const WorkflowJob *absl_nullable job,
                 std::string_view result) {
  if (job == nullptr) return false;
  absl::StatusOr<bool> runs = RunsOnCron(*job, kNightlyCron, result);
  return runs.ok() && *runs;
}

// Why the nightly run would not run the job `name`, whatever `kernels` did.
Problems NightProblems(const Workflow &ci, std::string_view name) {
  Problems problems;
  for (std::string_view result : {"success", "failure"}) {
    Require(RunsAtNight(FindJob(ci, "kernels"), "skipped") &&
                RunsAtNight(FindJob(ci, name), result),
            absl::StrCat(name, " does not run on the nightly (kernels ", result,
                         ")"),
            problems);
  }
  return problems;
}

// Whether `event`, a push to main or a pull request from a branch here, may
// run `job`. A condition that cannot be read counts.
bool MayRunOn(const WorkflowJob &job, std::string_view event) {
  static const absl::NoDestructor<RE2> kInput(R"(inputs\.\w+)");
  // Neither event has a schedule or inputs. The job `kernels` has no run for a
  // pull request from here to wait for.
  bool pull_request = event == kOwnPullRequest;
  std::string condition = absl::StrReplaceAll(
      job.condition, {{"github.event.schedule", "''"},
                      {"github.ref ", pull_request ? "'refs/pull/1/merge' "
                                                   : "'refs/heads/main' "}});
  RE2::GlobalReplace(&condition, *kInput, "'' == 'true'");
  absl::StatusOr<bool> runs =
      JobRuns(condition, pull_request ? "skipped" : "success", event);
  return !runs.ok() || *runs;
}

// Whether the schedule `cron` may run `job` after `kernels` ended with
// `result`. A condition that cannot be read counts.
bool MayRunOnCron(const WorkflowJob &job, std::string_view cron,
                  std::string_view result) {
  absl::StatusOr<bool> runs = RunsOnCron(job, cron, result);
  return !runs.ok() || *runs;
}

Problems PresubmitJobProblems(const Workflow &ci, std::string_view bazelrc) {
  static const absl::NoDestructor<RE2> kFlags(R"((?m)^test:presubmit (.*)$)");
  constexpr std::string_view kCommand =
      "\" //tools:ci_test_driver -- --sizes=small,medium "
      "--shard=${{ matrix.shard }}/3\n";
  Problems problems;
  for (std::string_view result : {"success", "failure"}) {
    Require(RunsOn(ci, "kernels", "skipped", kForkPullRequest) &&
                RunsOn(ci, "presubmit", result, kForkPullRequest),
            absl::StrCat("presubmit does not run on a ", kForkPullRequest,
                         " (kernels ", result, ")"),
            problems);
  }
  Append(NightProblems(ci, "presubmit"), problems);
  std::string_view block = JobBlock(ci, "presubmit");
  Require(absl::StrContains(block, kCommand),
          "presubmit has no unfiltered `ci_test_driver -- "
          "--sizes=small,medium --shard=I/3` step",
          problems);
  Require(absl::StrContains(block, "\n        shard: [0, 1, 2]\n"),
          "presubmit's matrix is not the three shards 0, 1, 2", problems);
  Require(AllGroups(bazelrc, *kFlags) ==
              std::vector<std::string>{"--test_size_filters=small,medium"},
          "--config=presubmit is not small and medium", problems);
  return problems;
}

// The one step of `job` for which `predicate` holds, or null.
template <typename Predicate>
const WorkflowStep *absl_nullable OnlyStep(const Workflow &ci,
                                           std::string_view job,
                                           Predicate predicate) {
  std::vector<const WorkflowStep *> steps = JobSteps(ci, job);
  std::erase_if(steps, [&](const WorkflowStep *absl_nonnull s) {
    return !predicate(*s);
  });
  return steps.size() == 1 ? steps.front() : nullptr;
}

// What is wrong with the step that finds the last judged commit.
Problems LookupProblems(const Judge &judge, const WorkflowStep &lookup) {
  Problems problems;
  for (const std::string &part :
       {absl::StrCat("--marker=", judge.marker), std::string("--branch=main"),
        absl::StrCat("--fallback=", judge.fallback),
        std::string("--head=${{ github.sha }}"),
        std::string(R"(>>"$GITHUB_OUTPUT")")}) {
    Require(absl::StrContains(lookup.script, part),
            absl::StrCat(judge.job, ": the lookup lacks ", part), problems);
  }
  Require(absl::StrContains(lookup.body, "GH_TOKEN: ${{ github.token }}"),
          absl::StrCat(judge.job, ": the lookup has no GH_TOKEN of the job"),
          problems);
  Require(!absl::StrContains(lookup.script, "echo") ||
              !absl::StrContains(lookup.script, "GH_TOKEN"),
          absl::StrCat(judge.job, ": the lookup could print the token"),
          problems);
  Require(absl::StrContains(lookup.condition, "github.event_name == 'push'"),
          absl::StrCat(judge.job,
                       ": a pull request keeps its own base, so the lookup "
                       "runs on a push only"),
          problems);
  return problems;
}

// What is wrong with the step that judges, and with the marker it leaves.
Problems VerdictProblems(const Workflow &ci, const Judge &judge,
                         const WorkflowStep &lookup) {
  const WorkflowStep *verdict =
      OnlyStep(ci, judge.job, [&judge](const WorkflowStep &step) {
        return step.id == judge.verdict_step;
      });
  if (verdict == nullptr) {
    return {absl::StrCat(judge.job, ": no step with id ", judge.verdict_step)};
  }
  Problems problems;
  Require(absl::StrContains(verdict->body,
                            absl::StrCat("steps.", lookup.id, ".outputs.base")),
          absl::StrCat(judge.job, ": the base is not the lookup's"), problems);
  Require(absl::StrContains(verdict->body, "pull_request.base.sha"),
          absl::StrCat(judge.job, ": a pull request lost its own base"),
          problems);
  Require(judge.job != "coverage" ||
              absl::StrContains(
                  verdict->condition,
                  absl::StrCat("(github.event_name == 'pull_request' || steps.",
                               lookup.id, ".outcome == 'success')")),
          "coverage: the diff check runs after a failed lookup, or with no "
          "base",
          problems);
  std::string name = absl::StrCat("name: ", judge.marker);
  const WorkflowStep *marker =
      OnlyStep(ci, judge.job, [&name](const WorkflowStep &step) {
        return absl::StartsWith(step.uses, "actions/upload-artifact@") &&
               absl::StrContains(step.body, name);
      });
  if (marker == nullptr) {
    problems.push_back(
        absl::StrCat(judge.job, ": not one upload of ", judge.marker));
    return problems;
  }
  Require(
      absl::StrContains(marker->condition,
                        absl::StrCat("steps.", judge.verdict_step,
                                     ".outcome == 'success'")) &&
          absl::StrContains(marker->condition, "github.event_name == 'push'"),
      absl::StrCat(judge.job, ": ", judge.marker,
                   " is uploaded without the verdict's success on a push"),
      problems);
  return problems;
}

}  // namespace

std::vector<std::string> AfterExtraLabels(std::string_view gate_source) {
  static const absl::NoDestructor<RE2> kList(
      R"((?s)kAfterExtra\s*=\s*std::to_array<std::string_view>\(\s*\{)"
      R"((.*?)\}\);)");
  return LabelsIn(FirstGroup(gate_source, *kList).value_or(""));
}

LeftOut DriverLeftOut(std::string_view driver_source) {
  LeftOut left_out;
  for (std::string_view name :
       {"kWithoutKvmExcluded", "kSanitizerWeeklyTests"}) {
    std::string start =
        absl::StrCat("constexpr std::string_view ", name, "[] = {");
    std::optional<std::vector<std::string>> &labels =
        left_out[std::string(name)];
    size_t at = driver_source.find(start);
    if (at == std::string_view::npos) continue;
    std::string_view list = driver_source.substr(at + start.size());
    labels = LabelsIn(list.substr(0, list.find("};")));
  }
  return left_out;
}

std::vector<std::string> DriverLeftOutTags(std::string_view driver_source) {
  // kStaticAnalyzerTag is llvm_static_analyzer (analyzer_dependents.h).
  static const absl::NoDestructor<RE2> kQuery(
      R"re(except attr\(tags, 'manual\|xfstests\|",\s*)re"
      R"re(kClangTidyTag, "\|", kStaticAnalyzerTag)re");
  static const absl::NoDestructor<RE2> kTidyTag(
      R"re(kClangTidyTag = "(\w+)")re");
  std::optional<std::string> tidy = FirstGroup(driver_source, *kTidyTag);
  if (!tidy.has_value() || !Matches(driver_source, *kQuery)) return {};
  return {"manual", "xfstests", *tidy, "llvm_static_analyzer"};
}

Problems TreeCheckProblems(const Workflow &ci, const TreeCheckRun &run) {
  if (FindJob(ci, "presubmit") == nullptr ||
      FindJob(ci, "kernels") == nullptr) {
    return {"no presubmit or kernels job"};
  }
  Problems problems = FilterProblems(run.bazelrc);
  Append(LeftOutProblems(run), problems);
  Require(!run.labels.empty(), "no label of kAfterExtra was read", problems);
  Append(PresubmitJobProblems(ci, run.bazelrc), problems);
  for (const std::string &label : run.labels) {
    Append(LabelProblems(run.build, label), problems);
  }
  return problems;
}

Problems TestSizeProblems(const Workflow &ci,
                          const std::vector<std::string> &left_out_tags) {
  static const absl::NoDestructor<RE2> kSizes(R"(--sizes=([a-z,]+))");
  absl::btree_set<std::string> every_size = {"small", "medium", "large",
                                             "enormous"};
  Problems problems;
  absl::btree_set<std::string> covered;
  for (std::string_view job : {"presubmit", "full"}) {
    std::vector<std::string> ran = AllGroups(JobBlock(ci, job), *kSizes);
    Require(!ran.empty(), absl::StrCat("job ", job, " names no --sizes"),
            problems);
    for (const std::string &sizes : ran) {
      std::vector<std::string> names = absl::StrSplit(sizes, ',');
      covered.insert(names.begin(), names.end());
    }
  }
  for (std::string_view job : {"presubmit", "full", "xfstests"}) {
    Append(NightProblems(ci, job), problems);
  }
  Require(covered == every_size,
          absl::StrCat("the sizes the two jobs run are ",
                       absl::StrJoin(covered, ", "), ", not all four"),
          problems);
  absl::btree_set<std::string> owned;
  for (const TagOwner &owner : kTagOwners) {
    owned.insert(std::string(owner.tag));
    if (owner.job.empty()) continue;
    std::string flag = absl::StrCat("--tag=", owner.tag);
    // The flag ends there: a longer tag is another.
    Require(Matches(JobBlock(ci, owner.job),
                    absl::StrCat(RE2::QuoteMeta(flag), R"(([^\w-]|$))")),
            absl::StrCat("no job ", owner.job, " runs every test tagged ",
                         owner.tag),
            problems);
  }
  absl::btree_set<std::string> left_out(left_out_tags.begin(),
                                        left_out_tags.end());
  Require(left_out == owned,
          absl::StrCat("the driver leaves out ", absl::StrJoin(left_out, ", "),
                       ", not the tags with a job of their own ",
                       absl::StrJoin(owned, ", ")),
          problems);
  return problems;
}

Problems UntestedBuildProblems(const Workflow &ci) {
  auto place = [&ci](std::string_view name) {
    return OnlyStep(ci, "presubmit", [name](const WorkflowStep &step) {
      return step.name == name;
    });
  };
  const WorkflowStep *list = place("List what no test needs (shard 0)");
  const WorkflowStep *build = place("Build what no test needs (shard 0)");
  if (list == nullptr || build == nullptr) {
    return {"presubmit has no step that builds what no test needs"};
  }
  Problems problems;
  Require(absl::StrContains(list->condition, "matrix.shard == 0"),
          "the untested build runs on every shard", problems);
  Require(absl::StrContains(list->condition, "!cancelled()") &&
              build->condition ==
                  "${{ !cancelled() && steps.untested.outcome == 'success' }}",
          "a red test hides the untested build", problems);
  std::string scripts = absl::StrCat(list->script, "\n", build->script);
  constexpr std::string_view kExceptWhatTestsNeed =
      "except deps(tests(//...) except attr(tags,'manual|xfstests|"
      "llvm_static_analyzer', tests(//...)))";
  for (std::string_view part : std::to_array<std::string_view>(
           {"bazel build --keep_going", "--skip_incompatible_explicit_targets",
            "--target_pattern_file=", kExceptWhatTestsNeed,
            "style_findings"})) {
    Require(absl::StrContains(scripts, part),
            absl::StrCat("the untested build lacks ", part), problems);
  }
  return problems;
}

Problems JudgedBaseProblems(const Workflow &ci) {
  constexpr std::string_view kPermissions =
      "    permissions:\n      contents: read\n      actions: read\n";
  Problems problems;
  Require(!absl::StrContains(ci.text, "github.event.before"),
          "a job still takes github.event.before as its base", problems);
  for (const Judge &judge : kJudges) {
    Require(absl::StrContains(JobBlock(ci, judge.job), kPermissions),
            absl::StrCat(judge.job, ": no `actions: read` for the lookup"),
            problems);
    const WorkflowStep *lookup =
        OnlyStep(ci, judge.job, [](const WorkflowStep &step) {
          return absl::StrContains(step.script, "//tools:last_judged");
        });
    if (lookup == nullptr) {
      problems.push_back(absl::StrCat(
          judge.job, ": not one step that finds the last judged commit"));
      continue;
    }
    Append(LookupProblems(judge, *lookup), problems);
    Append(VerdictProblems(ci, judge, *lookup), problems);
  }
  return problems;
}

std::vector<std::string> EventsWithoutCoverage(const Workflow &ci) {
  std::vector<std::string> events;
  for (std::string_view event : kChangeEvents) {
    if (!RunsOn(ci, "coverage", "success", event)) events.emplace_back(event);
  }
  return events;
}

namespace {

// A job of a run: how many runners its shards take at once, and every job that
// has ended before it starts.
struct PushJob {
  std::string name;
  int runners = 0;
  absl::btree_set<std::string> waits;
};

absl::btree_set<std::string> WaitsFor(const Workflow &ci,
                                      std::string_view name) {
  absl::btree_set<std::string> waits;
  std::vector<std::string> next = {std::string(name)};
  while (!next.empty()) {
    const WorkflowJob *job = FindJob(ci, next.back());
    next.pop_back();
    if (job == nullptr) continue;
    for (const std::string &needed : job->needs) {
      if (waits.insert(needed).second) next.push_back(needed);
    }
  }
  return waits;
}

int Runners(const std::vector<PushJob> &jobs) {
  int runners = 0;
  for (const PushJob &job : jobs) runners += job.runners;
  return runners;
}

// Those of `jobs` that take the most runners with none of them waiting for
// another. It tries a job with and without the jobs that exclude it, so its
// time doubles with each such job, not with each job.
std::vector<PushJob> MostAtOnce(std::vector<PushJob> jobs) {
  struct Choice {
    std::vector<PushJob> chosen;
    std::vector<PushJob> left;
  };
  std::vector<PushJob> most;
  std::vector<Choice> open;
  open.push_back({.chosen = {}, .left = std::move(jobs)});
  while (!open.empty()) {
    auto [chosen, left] = std::move(open.back());
    open.pop_back();
    while (!left.empty()) {
      PushJob next = std::move(left.back());
      left.pop_back();
      auto excludes = [&next](const PushJob &job) {
        return next.waits.contains(job.name) || job.waits.contains(next.name);
      };
      if (absl::c_any_of(left, excludes)) {
        open.push_back({.chosen = chosen, .left = left});
        std::erase_if(left, excludes);
      }
      chosen.push_back(std::move(next));
    }
    if (Runners(chosen) > Runners(most)) most = std::move(chosen);
  }
  absl::c_reverse(most);
  return most;
}

// How many jobs of `job` run at once; none if its matrix cannot be counted.
std::optional<int> RunnersOf(const WorkflowJob &job) {
  // The whole matrix: nothing deeper than `matrix:` follows the shards.
  static const absl::NoDestructor<RE2> kShards(
      R"((?m)^      matrix:\n        shard: \[(.*)\](?:\n {0,6}\S|\n\n|\n?\z))");
  static const absl::NoDestructor<RE2> kParallel(
      R"((?m)^      max-parallel: (\d+)$)");
  std::string code = CodeLines(job.block);
  if (!absl::StrContains(code, "matrix:\n")) return 1;
  std::optional<int> most = FirstNumber(code, *kParallel);
  std::optional<std::string> shards = FirstGroup(code, *kShards);
  if (!shards.has_value()) return most;
  int jobs = static_cast<int>(1 + absl::c_count(*shards, ','));
  return std::min(jobs, most.value_or(jobs));
}

// Why `run`, in which `runs` says whether a job runs, could hold more than
// `limit` runners.
Problems RunnerProblemsOf(const Workflow &ci, std::string_view run, int limit,
                          absl::FunctionRef<bool(const WorkflowJob &)> runs) {
  // They start after every job has ended.
  constexpr auto kNotBeside =
      std::to_array<std::string_view>({"reports", "badges"});
  Problems problems;
  std::vector<PushJob> jobs;
  for (const WorkflowJob &job : ci.jobs) {
    if (absl::c_linear_search(kNotBeside, job.name) || !runs(job)) continue;
    std::optional<int> runners = RunnersOf(job);
    Require(runners.has_value(),
            absl::StrCat("job ", job.name,
                         " has a matrix that is not one `shard: [...]`, and no "
                         "max-parallel"),
            problems);
    jobs.push_back({.name = job.name,
                    .runners = runners.value_or(1),
                    .waits = WaitsFor(ci, job.name)});
  }
  std::vector<PushJob> most = MostAtOnce(jobs);
  int runners = Runners(most);
  Require(
      runners <= limit,
      absl::StrCat(
          run, " holds ", runners, " runners at once, more than ", limit, ": ",
          absl::StrJoin(most, ", ",
                        [](std::string *absl_nonnull out, const PushJob &job) {
                          absl::StrAppend(out, job.name, " ", job.runners);
                        })),
      problems);
  return problems;
}

}  // namespace

Problems RunnerProblems(const Workflow &ci) {
  auto runs = [](const WorkflowJob &job) { return MayRunOn(job, "push"); };
  return RunnerProblemsOf(ci, "a push", kRunnersOfAPush, runs);
}

Problems ScheduledRunnerProblems(const Workflow &ci) {
  auto on = [&ci](std::string_view cron) {
    // What the other jobs of the run wait for.
    const WorkflowJob *kernels = FindJob(ci, "kernels");
    bool built = kernels != nullptr && MayRunOnCron(*kernels, cron, "skipped");
    return [cron, built](const WorkflowJob &job) {
      return MayRunOnCron(job, cron, built ? "success" : "skipped");
    };
  };
  Problems problems = RunnerProblemsOf(ci, "the nightly run", kRunnersOfANight,
                                       on(kNightlyCron));
  Append(
      RunnerProblemsOf(ci, "the weekly run", kRunnersOfAWeek, on(kWeeklyCron)),
      problems);
  return problems;
}

Problems OwnPullRequestProblems(const Workflow &ci) {
  Problems problems;
  for (const WorkflowJob &job : ci.jobs) {
    Require(!MayRunOn(job, kOwnPullRequest),
            absl::StrCat("job ", job.name,
                         " runs on a pull request from a branch here"),
            problems);
  }
  return problems;
}

Problems ReportsProblems(const Workflow &ci) {
  static const absl::NoDestructor<RE2> kNeeds(
      R"((?m)^    needs:\n((?:      - .*\n)*))");
  static const absl::NoDestructor<RE2> kNeed(R"(- ([\w-]+))");
  static const absl::NoDestructor<RE2> kReportTool(
      R"(run //tools(/badges:badge_json|:ci_profile))");
  static const absl::NoDestructor<RE2> kInput(
      R"(name: (badge-input|bazel-profile)-)");
  const WorkflowJob *found = FindJob(ci, "reports");
  if (found == nullptr) return {"no job reports"};
  std::string reports = CodeLines(found->block);
  std::vector<std::string> waits =
      AllGroups(FirstGroup(reports, *kNeeds).value_or(""), *kNeed);
  Problems problems;
  for (const WorkflowJob &job : ci.jobs) {
    if (job.name == "reports") continue;
    std::string code = CodeLines(job.block);
    Require(!Matches(code, *kReportTool),
            absl::StrCat("job ", job.name, " builds a report tool"), problems);
    Require(!Matches(code, *kInput) || absl::c_linear_search(waits, job.name),
            absl::StrCat("reports does not wait for job ", job.name), problems);
  }
  Require(!absl::StrContains(reports, "contents: write"),
          "reports may write to the repository", problems);
  Require(!absl::StrContains(CodeLines(JobBlock(ci, "badges")), "bazel"),
          "job badges, which may write, runs Bazel", problems);
  return problems;
}

Problems BadgesProblems(const Workflow &workflow) {
  static const absl::NoDestructor<RE2> kOwnTools(
      R"(^\s*(cp|echo|git) [^\n]*$)");
  constexpr std::string_view kCopy = "cp badges-in/*.json badges-branch/";
  Problems problems;
  int checkouts = 0;
  int copies = 0;
  int writes = 0;
  for (const WorkflowStep *step : JobSteps(workflow, "badges")) {
    std::string what = absl::StrCat("badges, step '", step->name, "': ");
    if (absl::StartsWith(step->uses, "actions/checkout@")) {
      ++checkouts;
      Require(absl::StrContains(step->body, "\n          ref: badges\n"),
              absl::StrCat(what, "checks out more than the branch badges"),
              problems);
    }
    if (step->script.empty()) continue;
    std::string_view script = absl::StripAsciiWhitespace(step->script);
    Require(Matches(script, *kOwnTools),
            absl::StrCat(what, "is not one line of cp, echo or git"), problems);
    if (absl::StartsWith(script, "cp ")) {
      ++copies;
      Require(script == kCopy,
              absl::StrCat(what, "copies more than the JSON files"), problems);
    }
    if (absl::StartsWith(script, "git commit ") ||
        absl::StartsWith(script, "git push ")) {
      ++writes;
      Require(step->condition == "steps.staged.outputs.changed != ''",
              absl::StrCat(what, "runs with nothing changed"), problems);
    }
  }
  Require(checkouts == 1 && copies == 1 && writes == 2,
          "badges: not one checkout, one copy, one commit and one push",
          problems);
  return problems;
}

Problems DriverWithoutExec(const Workflow &workflow) {
  Problems problems;
  for (const WorkflowStep &step : workflow.steps) {
    Require(!absl::StrContains(step.script, "//tools:ci_test_driver") ||
                ProgramRunAlone(step.script).has_value(),
            absl::StrCat("job ", step.job, ", step '", step.name,
                         "': runs the driver without exec"),
            problems);
  }
  return problems;
}

Problems GuardOrderProblems(const Workflow &ci) {
  auto place = [&ci](std::string_view name) {
    return OnlyStep(ci, "presubmit", [name](const WorkflowStep &step) {
      return step.name == name;
    });
  };
  const WorkflowStep *guard = place("Guard against a host Android SDK");
  if (guard == nullptr) return {"no guard step in presubmit"};
  Problems problems;
  for (std::string_view name :
       {"Restore the repository cache", "Restore the extracted LLVM toolchain",
        "Restore the Bazel disk cache"}) {
    const WorkflowStep *restore = place(name);
    Require(restore != nullptr && restore->index < guard->index,
            absl::StrCat("the guard runs before `", name, "`"), problems);
  }
  const WorkflowStep *empty = place("Make an empty Android SDK");
  Require(empty != nullptr && empty->index < guard->index,
          "nothing makes the guard's empty directory", problems);
  Require(
      absl::StrContains(guard->script,
                        "ANDROID_HOME=\"$RUNNER_TEMP/empty-android-sdk\"") &&
          absl::StrContains(guard->script, "bazel build --nobuild"),
      "the guard no longer runs a bazel build --nobuild with ANDROID_HOME "
      "set to an empty directory",
      problems);
  return problems;
}

Problems PartialTrees(std::string_view bazelrc) {
  static const absl::NoDestructor<RE2> kFetched(
      R"((?m)^common --remote_download_regex=(\S+)$)");
  std::vector<std::string> fetched = AllGroups(bazelrc, *kFetched);
  Problems problems;
  for (std::string_view tree :
       {"host", "guest", "python", "xfstests", "flock"}) {
    std::string path = absl::StrCat(
        "bazel-out/k8-fastbuild/bin/external/bedrock+/third_party/debian/"
        "trixie_",
        tree, "_tree");
    for (const std::string &file :
         {path, absl::StrCat(path, "/usr/share/perl/5.40/CPAN/LWP")}) {
      Require(
          absl::c_any_of(fetched,
                         [&file](const std::string &pattern) {
                           return RE2::FullMatch(file, pattern);
                         }),
          absl::StrCat(file, " is not fetched whole in every configuration"),
          problems);
    }
  }
  return problems;
}

}  // namespace dcfs
