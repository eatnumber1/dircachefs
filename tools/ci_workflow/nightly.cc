// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/nightly.h"

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/fixed_array.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "re2/re2.h"
#include "tools/ci_workflow/disk_cache.h"
#include "tools/ci_workflow/workflow.h"

namespace dcfs {
namespace {

constexpr std::string_view kKeyAction = "./.github/actions/buildbuddy-key";
constexpr std::string_view kDriver = "ci_test_driver";
constexpr std::string_view kShardFlag = "--shard=${{ matrix.shard }}/";
constexpr std::string_view kPushKernelTag = "dcfs-kernel-push";
constexpr std::string_view kNotOnASchedule = "github.event_name != 'schedule'";
// A push and a pull request from a fork; buildbuddy.yaml judges the others.
constexpr std::string_view kOnAChange =
    "github.event_name != 'schedule' && (github.event_name != 'pull_request' "
    "|| github.event.pull_request.head.repo.full_name != github.repository)";
// GitHub ends a job after this many minutes.
constexpr int kGithubMinutes = 360;
// Of the 20 jobs the account runs at once, the mutation shards take up to 12.
constexpr int kKernelsAtOnce = 2;

// The jobs that start when the kernels' cache is saved, sorted. Run
// 50861432183 had them all wait 164 minutes for another job's tests, 49.5 of
// them its kernel build.
struct AfterKernels {
  std::string_view job;
  std::string_view condition;
};
constexpr auto kAfterKernelsJobs = std::to_array<AfterKernels>({
    {.job = "asan", .condition = kAfterKernelsOfAPush},
    {.job = "full", .condition = kAfterKernelsOfANight},
    {.job = "kernels-push", .condition = kAfterKernelsOfAPush},
    {.job = "msan", .condition = kAfterKernelsOfAPush},
    {.job = "presubmit", .condition = kAfterKernelsOfANight},
    {.job = "ubsan", .condition = kAfterKernelsOfAPush},
    {.job = "xfstests", .condition = kAfterKernelsOfANight},
});

struct JobRule {
  std::string_view job;
  std::string_view condition;
  std::string_view needs = {};
};
// Jobs that need no kernel cache. They start at once, but for `reproducible`,
// which waits its turn (kRunnersOfAPush) and must run whatever `osv` found.
constexpr auto kIndependentJobs = std::to_array<JobRule>({
    {.job = "kernels",
     .condition =
         "(github.event_name != 'schedule' || github.event.schedule == "
         "'11 8 * * *') && (github.event_name != 'pull_request' || "
         "github.event.pull_request.head.repo.full_name != "
         "github.repository)"},
    {.job = "coverage", .condition = kOnAChange},
    {.job = "reproducible",
     .condition =
         "!cancelled() && github.event_name != 'schedule' && "
         "(github.event_name != 'pull_request' || "
         "github.event.pull_request.head.repo.full_name != github.repository)",
     .needs = "osv"},
    {.job = "static-analyzer", .condition = kOnAChange},
    {.job = "history",
     .condition = "github.event_name == 'pull_request' && "
                  "github.event.pull_request.head.repo.full_name != "
                  "github.repository"},
    {.job = "clang-tidy", .condition = kOnAChange},
});

constexpr auto kNightlyJobs = std::to_array<std::string_view>(
    {"kernels-nightly", "kernels-sanitizers-nightly", "manual-nightly",
     "formal-nightly", "released-nightly"});
constexpr auto kWeeklyJobs = std::to_array<std::string_view>(
    {"noisy", "sanitizers-weekly", "xfstests-sanitizers-weekly",
     "sibylfs-weekly"});
constexpr auto kNotNightlyJobs =
    std::to_array<std::string_view>({"osv", "badges"});

struct OtherKernel {
  std::string_view matrix_name;
  std::string_view tag;
};
constexpr auto kOtherKernels = std::to_array<OtherKernel>({
    {.matrix_name = "7-3", .tag = "dcfs-kernel-7-3"},
});

std::string OnCron(std::string_view cron) {
  return absl::StrCat("github.event.schedule == '", cron, "'");
}

std::string_view ConditionOf(const Workflow &workflow, std::string_view name) {
  const WorkflowJob *job = FindJob(workflow, name);
  return job == nullptr ? std::string_view() : job->condition;
}

std::vector<const WorkflowStep *> DriverSteps(const Workflow &workflow,
                                              std::string_view job) {
  std::vector<const WorkflowStep *> steps = JobSteps(workflow, job);
  std::erase_if(steps, [](const WorkflowStep *absl_nonnull step) {
    return !absl::StrContains(step->script, kDriver);
  });
  return steps;
}

// Whether `script` runs the driver on `targets`, and nothing else. Such a step
// has the driver's exit status. The driver adds --keep_going to its `bazel
// test` (ci_test_driver_test).
bool RunsTheDriver(std::string_view script, std::string_view targets) {
  return absl::StartsWith(
      ProgramRunAlone(script).value_or(""),
      absl::StrCat("//tools:ci_test_driver -- --targets=", targets));
}

// A job that only reads the caches saves none, and trims none. The results of
// its own tests are no such cache.
Problems SavingProblems(const Workflow &workflow, std::string_view job) {
  Problems problems;
  for (const WorkflowStep *step : JobSteps(workflow, job)) {
    Require(!SavesACache(*step) || KeepsTestResults(*step),
            absl::StrCat("step ", step->name, " saves a cache"), problems);
    Require(!absl::StrContains(step->script, "trim_disk_cache"),
            absl::StrCat("step ", step->name, " trims a cache it never saves"),
            problems);
  }
  return problems;
}

Problems TimeoutProblems(std::string_view block) {
  static const absl::NoDestructor<RE2> kTimeout(
      R"((?m)^    timeout-minutes: (\d+)$)");
  Problems problems;
  Require(
      FirstNumber(block, *kTimeout).value_or(kGithubMinutes) < kGithubMinutes,
      absl::StrCat("the timeout is missing or not under GitHub's ",
                   kGithubMinutes, " minutes"),
      problems);
  return problems;
}

// What is wrong with the condition of `job`, which runs on `cron` and when
// somebody starts the workflow with `input`, and at no other time.
Problems CronOrDispatchProblems(const Workflow &workflow, std::string_view job,
                                std::string_view cron, std::string_view input) {
  std::string_view condition = ConditionOf(workflow, job);
  Problems problems;
  Require(absl::StrContains(condition, OnCron(cron)),
          absl::StrCat("the job does not test for the cron ", cron), problems);
  auto admits = [condition](std::string_view text) {
    return absl::StrContains(condition, text);
  };
  Require(!admits("github.event_name == 'schedule'") && !admits("!=") &&
              !admits("push") && !admits("pull_request"),
          "the job's condition admits a run other than its cron and a dispatch",
          problems);
  if (!absl::StrContains(workflow.text,
                         absl::StrCat("\n      ", input, ":\n"))) {
    problems.push_back(
        absl::StrCat("workflow_dispatch has no ", input, " input"));
  } else {
    Require(admits(absl::StrCat("inputs.", input)),
            absl::StrCat("the job ignores the ", input, " input"), problems);
  }
  return problems;
}

// The shards of each suite that a job's matrix lists.
absl::btree_map<std::string, std::vector<int>> DealtShards(
    const WorkflowJob &job) {
  static const absl::NoDestructor<RE2> kShards(
      R"((?m)^        shard: \[([\d, ]*)\]\s*$)");
  static const absl::NoDestructor<RE2> kNumber(R"((\d+))");
  // One `{suite: S, shard: I, ...}` for each leg.
  static const absl::NoDestructor<RE2> kLeg(R"((?m)^          - \{(.*)\})");
  static const absl::NoDestructor<RE2> kSuite(R"(suite: ([\w-]+))");
  static const absl::NoDestructor<RE2> kShard(R"(shard: (\d+))");
  absl::btree_map<std::string, std::vector<int>> dealt;
  std::optional<std::string> listed = FirstGroup(job.block, *kShards);
  if (listed.has_value()) {
    std::vector<int> &shards = dealt[job.name];
    for (const std::string &number : AllGroups(*listed, *kNumber)) {
      shards.push_back(FirstNumber(number, *kNumber).value_or(0));
    }
    return dealt;
  }
  for (const std::string &leg : AllGroups(job.block, *kLeg)) {
    std::optional<std::string> suite = FirstGroup(leg, *kSuite);
    std::optional<int> shard = FirstNumber(leg, *kShard);
    if (suite.has_value() && shard.has_value()) dealt[*suite].push_back(*shard);
  }
  return dealt;
}

Problems DealtShardProblems(const WorkflowJob &job, int count) {
  Problems problems;
  Require(!absl::StrContains(job.block, "\n        exclude:"),
          absl::StrCat("job ", job.name, " excludes legs of its matrix"),
          problems);
  absl::btree_map<std::string, std::vector<int>> dealt = DealtShards(job);
  Require(!dealt.empty(),
          absl::StrCat("job ", job.name,
                       " has no shard matrix this check can read"),
          problems);
  absl::FixedArray<int> want(static_cast<size_t>(count));
  absl::c_iota(want, 0);
  for (auto &[suite, shards] : dealt) {
    absl::c_sort(shards);
    Require(absl::c_equal(shards, want),
            absl::StrCat("job ", job.name, " runs shards ",
                         absl::StrJoin(shards, ", "), " of ", suite, ", not ",
                         absl::StrJoin(want, ", ")),
            problems);
  }
  return problems;
}

Problems KernelStepProblems(const WorkflowStep &step,
                            const OtherKernel &kernel) {
  static const absl::NoDestructor<RE2> kShard(
      R"(--shard=\$\{\{ matrix\.shard \}\}/\d+)");
  std::string step_of = absl::StrCat("the step of ", kernel.tag);
  Problems problems;
  Require(absl::StrContains(step.script, "--include-manual"),
          absl::StrCat(step_of, " leaves out --include-manual"), problems);
  Require(Matches(step.script, *kShard),
          absl::StrCat(step_of, " takes no matrix shard"), problems);
  Require(absl::StrContains(step.script, "--local_test_jobs=4"),
          absl::StrCat(step_of, " does not run 4 guests at a time"), problems);
  Require(
      absl::StrContains(step.condition, absl::StrCat("matrix.kernel == '",
                                                     kernel.matrix_name, "'")),
      absl::StrCat(step_of, " does not run on its kernel's legs"), problems);
  return problems;
}

// What is wrong with the one driver step of `job`, which runs the whole of
// the push set.
Problems PushSetProblems(const Workflow &workflow, std::string_view job) {
  Problems problems;
  std::vector<const WorkflowStep *> drivers = DriverSteps(workflow, job);
  Require(drivers.size() == 1, "the job has not one driver step", problems);
  for (const WorkflowStep *driver : drivers) {
    std::vector<std::string_view> words = absl::StrSplit(
        driver->script, absl::ByAnyChar(" \n"), absl::SkipEmpty());
    for (const std::string &word : {absl::StrCat("--tag=", kPushKernelTag),
                                    std::string("--include-manual")}) {
      Require(absl::c_linear_search(words, word),
              absl::StrCat("the driver step lacks ", word), problems);
    }
    Require(!absl::StrContains(driver->script, "--shard"),
            "the driver step runs a part of the set", problems);
  }
  // The job goes on without BuildBuddy's key (build_cache.h), and after no
  // other failure.
  static const absl::NoDestructor<RE2> kJobMayFail(
      R"((?m)^    continue-on-error)");
  Require(!Matches(JobBlock(workflow, job), *kJobMayFail) &&
              absl::c_none_of(JobSteps(workflow, job),
                              [](const WorkflowStep *absl_nonnull step) {
                                return step->uses != kKeyAction &&
                                       absl::StrContains(step->body,
                                                         "continue-on-error");
                              }),
          "a red test would not fail the run", problems);
  Append(SavingProblems(workflow, job), problems);
  return problems;
}

// The one step of `job` whose script has `target`, or null with a problem.
const WorkflowStep *absl_nullable OneStepWith(const Workflow &workflow,
                                              std::string_view job,
                                              std::string_view target,
                                              Problems &problems) {
  std::vector<const WorkflowStep *> steps = JobSteps(workflow, job);
  std::erase_if(steps, [target](const WorkflowStep *absl_nonnull step) {
    return !absl::StrContains(step->script, target);
  });
  if (steps.size() == 1) return steps.front();
  problems.push_back(
      absl::StrCat("the job has not one step that runs ", target));
  return nullptr;
}

}  // namespace

std::vector<std::string> JobsAfterKernels(const Workflow &workflow) {
  std::vector<std::string> names;
  for (const WorkflowJob &job : workflow.jobs) {
    if (absl::c_linear_search(job.needs, "kernels")) names.push_back(job.name);
  }
  absl::c_sort(names);
  return names;
}

Problems JobOrderProblems(const Workflow &workflow) {
  Problems problems;
  std::vector<std::string> after = JobsAfterKernels(workflow);
  std::vector<std::string_view> expected;
  expected.reserve(kAfterKernelsJobs.size());
  for (const AfterKernels &rule : kAfterKernelsJobs) {
    expected.push_back(rule.job);
  }
  Require(absl::c_equal(after, expected),
          absl::StrCat("the jobs that need kernels are ",
                       absl::StrJoin(after, ", "), ", not ",
                       absl::StrJoin(expected, ", ")),
          problems);
  for (const AfterKernels &rule : kAfterKernelsJobs) {
    std::string_view condition = ConditionOf(workflow, rule.job);
    Require(condition == rule.condition,
            absl::StrCat("job ", rule.job, ": if is `", condition, "`, not `",
                         rule.condition, "`"),
            problems);
  }
  for (const JobRule &rule : kIndependentJobs) {
    const WorkflowJob *job = FindJob(workflow, rule.job);
    if (job == nullptr) {
      problems.push_back(absl::StrCat("no job ", rule.job));
      continue;
    }
    Require(absl::StrJoin(job->needs, ", ") == rule.needs,
            absl::StrCat("job ", rule.job, " waits for ",
                         absl::StrJoin(job->needs, ", ")),
            problems);
    Require(job->condition == rule.condition,
            absl::StrCat("job ", rule.job, ": if is `", job->condition,
                         "`, not `", rule.condition, "`"),
            problems);
  }
  return problems;
}

Problems ScheduleProblems(const Workflow &workflow) {
  static const absl::NoDestructor<RE2> kMutants(
      R"((?m)^  mutation[A-Za-z0-9_-]*:$|mutation:mutate)");
  static const absl::NoDestructor<RE2> kCrons(R"re(\n    - cron: "([^"]+)")re");
  Problems problems;
  Require(!Matches(workflow.text, *kMutants),
          "ci.yml runs mutants: mutation.yml's rotation runs every one once a "
          "week (russ, 2026-12-24)",
          problems);
  std::vector<std::string> crons = AllGroups(workflow.text, *kCrons);
  Require(crons == std::vector<std::string>{std::string(kWeeklyCron),
                                            std::string(kNightlyCron)},
          absl::StrCat("the schedule is ", absl::StrJoin(crons, "; "),
                       ", not the weekly and the nightly"),
          problems);
  for (std::string_view job : kNightlyJobs) {
    Require(absl::StrContains(ConditionOf(workflow, job), OnCron(kNightlyCron)),
            absl::StrCat("job ", job, " does not run on the nightly cron"),
            problems);
  }
  for (std::string_view job : kWeeklyJobs) {
    Require(
        absl::StrContains(ConditionOf(workflow, job), OnCron(kWeeklyCron)),
        absl::StrCat("weekly job ", job, " does not test for the weekly cron"),
        problems);
  }
  std::string not_nightly =
      absl::StrCat("github.event.schedule != '", kNightlyCron, "'");
  for (std::string_view job : kNotNightlyJobs) {
    std::string_view condition = ConditionOf(workflow, job);
    Require(absl::StrContains(condition, kNotOnASchedule) ||
                absl::StrContains(condition, not_nightly),
            absl::StrCat("job ", job, " would run on the nightly"), problems);
  }
  return problems;
}

Problems ConcurrencyProblems(const Workflow &workflow) {
  static const absl::NoDestructor<RE2> kGroup(
      R"((?m)^concurrency:\n(?:  #.*\n)*  group: (.*)$)");
  static const absl::NoDestructor<RE2> kSuffix(
      R"(github\.event\.schedule == '([^']*)' && '([^']*)')");
  std::optional<std::string> group = FirstGroup(workflow.text, *kGroup);
  if (!group.has_value()) return {"the workflow has no concurrency group"};
  Problems problems;
  Require(absl::StrContains(*group, "github.event_name"),
          "the concurrency group does not name the event, so a schedule and a "
          "push share it",
          problems);
  absl::btree_map<std::string, std::string> suffixes;
  absl::btree_set<std::string> distinct;
  std::string_view rest = *group;
  std::string cron;
  std::string suffix;
  while (RE2::FindAndConsume(&rest, *kSuffix, &cron, &suffix)) {
    suffixes[cron] = suffix;
    distinct.insert(suffix);
  }
  for (std::string_view expected : {kNightlyCron, kWeeklyCron}) {
    Require(suffixes.contains(expected),
            absl::StrCat("the concurrency group does not tell the cron '",
                         expected, "' apart"),
            problems);
  }
  Require(distinct.size() == suffixes.size(),
          "two crons share a concurrency group suffix", problems);
  return problems;
}

Problems SibylfsProblems(const Workflow &workflow) {
  constexpr std::string_view kJob = "sibylfs-weekly";
  if (FindJob(workflow, kJob) == nullptr) return {"no job sibylfs-weekly"};
  Problems problems =
      CronOrDispatchProblems(workflow, kJob, kWeeklyCron, "sibylfs");
  std::vector<const WorkflowStep *> drivers = DriverSteps(workflow, kJob);
  if (drivers.size() != 1) {
    problems.emplace_back("the job has not one driver step");
  } else {
    // The tag's tests are manual: without --include-manual the listing would
    // be empty.
    for (std::string_view word :
         {std::string_view("--tag=sibylfs_full"),
          std::string_view("--include-manual"), kShardFlag}) {
      Require(absl::StrContains(drivers.front()->script, word),
              absl::StrCat("the driver step lacks ", word), problems);
    }
  }
  Append(TimeoutProblems(JobBlock(workflow, kJob)), problems);
  Append(SavingProblems(workflow, kJob), problems);
  return problems;
}

Problems ThreadSanitizerProblems(const Workflow &workflow) {
  constexpr std::string_view kName = "sanitizers-weekly";
  std::string_view block = JobBlock(workflow, kName);
  if (block.empty()) return {"no job sanitizers-weekly"};
  Problems problems;
  for (std::string_view shard : {"0", "1", "2"}) {
    Require(
        absl::StrContains(
            block, absl::StrCat("\n          - {config: tsan, part: tsan-",
                                shard, ", run: --shard=", shard, "/3}\n")),
        absl::StrCat("the job's matrix lacks shard ", shard, "/3 under tsan"),
        problems);
  }
  for (const WorkflowStep *driver : DriverSteps(workflow, kName)) {
    Require(
        absl::StrContains(driver->script,
                          "--config=${{ matrix.config }} ${{ matrix.run }}"),
        "the driver step does not run what its matrix says", problems);
  }
  return problems;
}

Problems OtherKernelsProblems(const Workflow &workflow) {
  static const absl::NoDestructor<RE2> kKernels(
      R"((?m)^        kernel: \[(.*)\]\s*$)");
  static const absl::NoDestructor<RE2> kParallel(
      R"((?m)^      max-parallel: (\d+)$)");
  constexpr std::string_view kJob = "kernels-nightly";
  std::string_view block = JobBlock(workflow, kJob);
  if (block.empty()) return {"no job kernels-nightly"};
  Problems problems =
      CronOrDispatchProblems(workflow, kJob, kNightlyCron, "kernels");
  std::vector<const WorkflowStep *> drivers = DriverSteps(workflow, kJob);
  std::vector<std::string> names;
  for (const OtherKernel &kernel : kOtherKernels) {
    names.push_back(absl::StrCat("'", kernel.matrix_name, "'"));
    // The checks that count which tests run read a literal tag.
    std::string flag = absl::StrCat("--tag=", kernel.tag, " ");
    std::vector<const WorkflowStep *> mine = drivers;
    std::erase_if(mine, [&flag](const WorkflowStep *absl_nonnull step) {
      return !absl::StrContains(absl::StrCat(step->script, " "), flag);
    });
    if (mine.size() != 1) {
      problems.push_back(
          absl::StrCat("the job has not one driver step on ", flag));
      continue;
    }
    Append(KernelStepProblems(*mine.front(), kernel), problems);
  }
  Require(drivers.size() == kOtherKernels.size(),
          "the job has a driver step that is not a kernel's", problems);
  std::string kernels = absl::StrJoin(names, ", ");
  Require(FirstGroup(block, *kKernels) == kernels,
          absl::StrCat("the job's kernels are not ", kernels), problems);
  Require(
      FirstNumber(block, *kParallel).value_or(kGithubMinutes) <= kKernelsAtOnce,
      absl::StrCat("the job has no max-parallel of ", kKernelsAtOnce,
                   " or fewer"),
      problems);
  Append(TimeoutProblems(block), problems);
  Append(SavingProblems(workflow, kJob), problems);
  for (const WorkflowJob &job : workflow.jobs) {
    // A job of every push that named one would run 350 guests a push.
    bool names_one =
        absl::c_any_of(kOtherKernels, [&job](const OtherKernel &kernel) {
          return absl::StrContains(job.block, kernel.tag);
        });
    Require(job.name == kJob || !names_one,
            absl::StrCat("job ", job.name, " names a kernel tag"), problems);
  }
  return problems;
}

Problems PushKernelsProblems(const Workflow &workflow) {
  constexpr std::string_view kName = "kernels-push";
  const WorkflowJob *job = FindJob(workflow, kName);
  if (job == nullptr) return {"no job kernels-push"};
  Problems problems = PushSetProblems(workflow, kName);
  // JobOrderProblems holds the condition of every job that waits for the
  // kernels to the one that runs it on each push.
  Require(absl::c_linear_search(job->needs, "kernels"),
          "the job does not wait for the kernels job", problems);
  for (const WorkflowStep *driver : DriverSteps(workflow, kName)) {
    std::vector<std::string_view> words = absl::StrSplit(
        driver->script, absl::ByAnyChar(" \n"), absl::SkipEmpty());
    Require(absl::c_linear_search(words, "--local_test_jobs=4"),
            "the driver step lacks --local_test_jobs=4", problems);
  }
  return problems;
}

Problems SanitizedKernelsProblems(const Workflow &workflow) {
  constexpr std::string_view kName = "kernels-sanitizers-nightly";
  std::string_view block = JobBlock(workflow, kName);
  if (block.empty()) return {"no job kernels-sanitizers-nightly"};
  Problems problems = PushSetProblems(workflow, kName);
  Require(absl::StrContains(block, "\n        config: [asan, ubsan]\n"),
          "the job's matrix is not asan and ubsan", problems);
  for (const WorkflowStep *driver : DriverSteps(workflow, kName)) {
    Require(absl::StrContains(driver->script, "--config=${{ matrix.config }}"),
            "the driver step lacks --config=${{ matrix.config }}", problems);
  }
  return problems;
}

Problems ManualTestsProblems(const Workflow &workflow) {
  constexpr std::string_view kName = "manual-nightly";
  std::string_view block = JobBlock(workflow, kName);
  if (block.empty()) return {"no job manual-nightly"};
  Problems problems;
  Require(
      absl::StrContains(block, "\n        build: [plain, asan, ubsan, msan]\n"),
      "the job's matrix is not plain, asan, ubsan and msan", problems);
  Require(absl::StrContains(block,
                            "matrix.build != 'plain' && "
                            "format('--config={0}', matrix.build)"),
          "BUILD_CONFIG does not name the build's config", problems);
  const WorkflowStep *step =
      OneStepWith(workflow, kName, "//test/qemu:daily_manual_tests", problems);
  if (step == nullptr) return problems;
  Require(RunsTheDriver(step->script,
                        "//test/qemu:daily_manual_tests $BUILD_CONFIG "),
          "the test step is not the driver on the daily suite", problems);
  return problems;
}

Problems ModelsProblems(const Workflow &workflow) {
  static const absl::NoDestructor<RE2> kMatrix(
      R"((?m)^        models:\n((?:          - \S+\n)+))");
  static const absl::NoDestructor<RE2> kModel(R"(- (\S+))");
  static const absl::NoDestructor<RE2> kLeftOut(R"(,-//formal:([^\s,]+))");
  static const absl::NoDestructor<RE2> kOneModel(
      R"(--profile=\S+( --\S+)* //formal:\$MODELS)");
  constexpr std::string_view kName = "formal-nightly";
  std::string_view block = JobBlock(workflow, kName);
  if (block.empty()) return {"no job formal-nightly"};
  Problems problems;
  std::string matrix = FirstGroup(block, *kMatrix).value_or("");
  std::vector<std::string> models = AllGroups(matrix, *kModel);
  Require(absl::c_linear_search(models, "others"),
          "the job's matrix lacks `others`", problems);
  std::erase(models, "others");
  absl::c_sort(models);
  std::vector<const WorkflowStep *> alone = JobSteps(workflow, kName);
  std::erase_if(alone, [](const WorkflowStep *absl_nonnull step) {
    return !RE2::FullMatch(ProgramRunAlone(step->script).value_or(""),
                           *kOneModel);
  });
  Require(alone.size() == 1,
          "the job has not one step that runs a model by itself", problems);
  for (const WorkflowStep *step : alone) {
    Require(step->condition == "${{ matrix.models != 'others' }}",
            "the models left out do not run by themselves", problems);
  }
  const WorkflowStep *suite =
      OneStepWith(workflow, kName, "//formal:daily_manual_tests", problems);
  if (suite == nullptr) return problems;
  std::vector<std::string> left_out = AllGroups(suite->script, *kLeftOut);
  absl::c_sort(left_out);
  Require(left_out == models,
          "a model the suite leaves out is not in the matrix", problems);
  Require(RunsTheDriver(suite->script, "//formal:daily_manual_tests,"),
          "the test step is not the driver on the daily suite", problems);
  Require(suite->condition == "${{ matrix.models == 'others' }}",
          "the daily suite does not run for `others`", problems);
  return problems;
}

Problems ReleasedProblems(const Workflow &workflow) {
  constexpr std::string_view kName = "released-nightly";
  if (JobBlock(workflow, kName).empty()) return {"no job released-nightly"};
  Problems problems;
  const WorkflowStep *step =
      OneStepWith(workflow, kName, "//test/qemu/...", problems);
  if (step == nullptr) return problems;
  Require(absl::StripAsciiWhitespace(step->script) ==
              "tools/bazel test --keep_going --test_output=errors "
              "--//test/qemu:release_daemon //test/qemu/...",
          "the test step is not every guest test on the release's daemon",
          problems);
  Require(absl::c_any_of(JobSteps(workflow, kName),
                         [](const WorkflowStep *absl_nonnull other) {
                           return absl::StrContains(other->script,
                                                    "common --config=remote ");
                         }),
          "the tests run on the runner, not on BuildBuddy", problems);
  return problems;
}

bool IsSharded(const WorkflowJob &job) {
  return absl::StrContains(job.block, kShardFlag);
}

Problems ShardProblems(const Workflow &workflow) {
  static const absl::NoDestructor<RE2> kCount(
      R"(--shard=\$\{\{ matrix\.shard \}\}/(\d+))");
  Problems problems;
  for (const WorkflowJob &job : workflow.jobs) {
    if (!IsSharded(job)) continue;
    std::vector<std::string> found = AllGroups(job.block, *kCount);
    absl::btree_set<std::string> counts(found.begin(), found.end());
    if (counts.size() != 1) {
      problems.push_back(absl::StrCat("job ", job.name, " deals over [",
                                      absl::StrJoin(counts, ", "),
                                      "] shards, not over one number of them"));
      continue;
    }
    int count = FirstNumber(job.block, *kCount).value_or(0);
    Append(DealtShardProblems(job, count), problems);
  }
  return problems;
}

}  // namespace dcfs
