// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/kernel_cache.h"

#include <array>
#include <cstddef>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "re2/re2.h"
#include "tools/ci_workflow/workflow.h"

namespace dcfs {
namespace {

constexpr std::string_view kKeyPrefix = "bazel-kernels-v2-";
constexpr std::string_view kCacheDirectory = "bazel-kernel-cache";
constexpr std::string_view kKeyTool = "ci_kernel_key";
constexpr std::string_view kCoverageConfig = "coverage_build";

// Jobs that run tests and have no kernel step.
constexpr auto kNoKernelStep = std::to_array<std::string_view>({
    // Their one test is a host binary that boots no guest, and they start
    // at once.
    "static-analyzer",
    "clang-tidy",
    // Its gate judges the commits of the range by their own trees, whose
    // kernels need not be this tree's.
    "history",
});
// Jobs whose runner boots no guest: TLC runs on it in the one, and BuildBuddy
// builds the kernels and boots them for the other.
constexpr auto kNoGuest =
    std::to_array<std::string_view>({"formal-nightly", "released-nightly"});

// The jobs that compute a key of their own, and so save the cache: the plain
// key (asan and ubsan have the same, measured; msan is assumed to) and
// coverage's. The others restore, and build the kernels they need on a hit
// only. `fast` is the name that the tests give the job that saves the plain
// key; in ci.yml that is `kernels`, which runs no tests.
constexpr auto kSavingJobs =
    std::to_array<std::string_view>({"fast", "coverage"});

// The key that the job `kernels` computed, as a job that waits for it reads
// it.
constexpr std::string_view kSharedKey =
    "${{ needs.kernels.outputs.kernel_key }}";

using StepList = std::vector<const WorkflowStep *>;

// The steps of a job that the kernel cache concerns; null if it has none.
struct KernelSteps {
  std::string where = {};
  StepList all = {};
  // Those before the first that runs tests.
  StepList before = {};
  const WorkflowStep *absl_nullable key = nullptr;
  const WorkflowStep *absl_nullable restore = nullptr;
  const WorkflowStep *absl_nullable build = nullptr;
  const WorkflowStep *absl_nullable save = nullptr;
  const WorkflowStep *absl_nullable test = nullptr;
};

bool IsKernelRestore(const WorkflowStep &step) {
  return absl::StartsWith(step.uses, "actions/cache/restore@") &&
         absl::StrContains(step.body, kKeyPrefix);
}

bool IsKernelSave(const WorkflowStep &step) {
  return (absl::StartsWith(step.uses, "actions/cache/save@") ||
          absl::StartsWith(step.uses, "actions/cache@")) &&
         absl::StrContains(step.body, kCacheDirectory);
}

bool IsKernelBuild(const WorkflowStep &step) {
  return absl::StrContains(step.script, "bazel build") &&
         absl::StrContains(step.script, kCacheDirectory);
}

// What the key hashes is the tool's (//tools:ci_kernel_key_test); the
// workflow runs the tool, and nothing else.
bool IsKeyStep(const WorkflowStep &step) {
  return absl::StrContains(step.script, kKeyTool);
}

const WorkflowStep *absl_nullable First(
    const StepList &steps,
    absl::FunctionRef<bool(const WorkflowStep &)> predicate) {
  for (const WorkflowStep *step : steps) {
    if (predicate(*step)) return step;
  }
  return nullptr;
}

// The flags the key step passes the tool, or nullopt if its command is not
// the tool's one line.
std::optional<std::string> KeyFlags(const WorkflowStep &step) {
  static const absl::NoDestructor<RE2> kCommand(
      R"(tools/bazel run\s+)"
      R"(//tools:ci_kernel_key\s+--([^>]*?)\s*>>"\$GITHUB_OUTPUT")");
  std::string flags;
  if (!RE2::FullMatch(absl::StripAsciiWhitespace(step.script), *kCommand,
                      &flags)) {
    return std::nullopt;
  }
  return flags;
}

// The sanitizer configs a step passes. `bazel coverage` and the driver's
// --coverage run with .bazelrc's coverage options, which are the config
// `coverage_build`.
absl::btree_set<std::string> Configs(const WorkflowStep &step) {
  static const absl::NoDestructor<RE2> kConfig(
      R"(--config=(asan|ubsan|msan|coverage_build|\$\{\{ matrix\.config \}\}))");
  static const absl::NoDestructor<RE2> kCoverage(
      R"(ci_test_driver -- --coverage |bazel coverage)");
  std::vector<std::string> named = AllGroups(step.script, *kConfig);
  absl::btree_set<std::string> configs(named.begin(), named.end());
  if (absl::StrContains(step.script, "$DCFS_NOISY_CONFIG")) {
    configs.insert("$DCFS_NOISY_CONFIG");
  }
  if (Matches(step.script, *kCoverage)) {
    configs.insert(std::string(kCoverageConfig));
  }
  return configs;
}

std::string Listed(const absl::btree_set<std::string> &names) {
  return absl::StrCat("[", absl::StrJoin(names, ", "), "]");
}

// Whether `condition` requires the step `id` to have passed.
bool RequiresSuccessOf(std::string_view condition, std::string_view id) {
  return !id.empty() &&
         absl::StrContains(condition,
                           absl::StrCat("steps.", id, ".outcome == 'success'"));
}

// The jobs that run tests which need a kernel, in the file's order.
std::vector<std::string> KernelJobs(const Workflow &workflow) {
  std::vector<std::string> jobs;
  for (const WorkflowStep *step : TestSteps(workflow)) {
    if (!absl::c_linear_search(jobs, step->job) &&
        !absl::c_linear_search(kNoGuest, step->job)) {
      jobs.push_back(step->job);
    }
  }
  return jobs;
}

KernelSteps KernelStepsOf(const Workflow &workflow, std::string_view job) {
  KernelSteps steps;
  steps.where = absl::StrCat("job ", job);
  steps.all = JobSteps(workflow, job);
  // `job` is one of KernelJobs, so it has a test step.
  StepList tests = TestSteps(workflow);
  steps.test =
      *absl::c_find_if(tests, [job](const WorkflowStep *absl_nonnull step) {
        return step->job == job;
      });
  absl::c_copy_if(steps.all, std::back_inserter(steps.before),
                  [&](const WorkflowStep *absl_nonnull step) {
                    return step->index < steps.test->index;
                  });
  steps.key = First(steps.all, IsKeyStep);
  steps.restore = First(steps.all, IsKernelRestore);
  steps.build = First(steps.all, IsKernelBuild);
  steps.save = First(steps.all, IsKernelSave);
  return steps;
}

// What is wrong with a config of `step`, which `what` names, that .bazelrc
// defines only for tests.
Problems TestOnlyConfigProblems(std::string_view where, std::string_view what,
                                const WorkflowStep &step,
                                const absl::btree_set<std::string> &test_only) {
  static const absl::NoDestructor<RE2> kConfig(R"(--config=(\w+))");
  Problems problems;
  for (const std::string &config : AllGroups(step.script, *kConfig)) {
    Require(!test_only.contains(config),
            absl::StrCat(where, ": the ", what, " passes --config=", config,
                         ", which .bazelrc defines only for test"),
            problems);
  }
  return problems;
}

Problems BuildProblems(const KernelSteps &steps, std::string_view targets_env,
                       const absl::btree_set<std::string> &test_only,
                       const absl::btree_set<std::string> &targets) {
  static const absl::NoDestructor<RE2> kLabel(R"(((?:@\w+)?//[\w/.-]+:\w+))");
  std::string_view where = steps.where;
  const WorkflowStep *build = First(steps.before, IsKernelBuild);
  if (build == nullptr) {
    return {absl::StrCat(
        where, ": the kernel build step is not before the Test step")};
  }
  Problems problems =
      TestOnlyConfigProblems(where, "kernel build", *build, test_only);
  absl::btree_set<std::string> built_with = Configs(*build);
  absl::btree_set<std::string> tested_with = Configs(*steps.test);
  Require(built_with == tested_with,
          absl::StrCat(where, ": the kernel build's sanitizer config ",
                       Listed(built_with), " is not the Test step's ",
                       Listed(tested_with)),
          problems);
  // The kernel step's disk cache is not the Test step's: an output left
  // remote-only is "Lost inputs no longer available remotely" there (CI run
  // 50719294952).
  Require(absl::StrContains(build->script, "--remote_download_outputs=all"),
          absl::StrCat(where,
                       ": the kernel build does not pass "
                       "--remote_download_outputs=all"),
          problems);
  std::vector<std::string> labels =
      AllGroups(absl::StrReplaceAll(build->script,
                                    {{"$DCFS_KERNEL_TARGETS", targets_env}}),
                *kLabel);
  Require(absl::btree_set<std::string>(labels.begin(), labels.end()) == targets,
          absl::StrCat(where, ": the kernel build's targets are not ",
                       absl::StrJoin(targets, " ")),
          problems);
  return problems;
}

// What is wrong with the key of a job that waits for `kernels`: it takes the
// plain key which that job computed. Computing it again took each of 17 jobs
// of run 51916027541 32 to 59 s for the same answer: the action keys of the
// kernels are equal under the sanitizers. A build whose keys differed would
// rebuild its kernels, since a hit is checked by action key.
Problems SharedKeyProblems(const Workflow &workflow, const KernelSteps &steps) {
  Problems problems;
  std::string_view where = steps.where;
  Require(First(steps.before, IsKeyStep) == nullptr,
          absl::StrCat(where, ": computes the key that `kernels` has computed"),
          problems);
  std::string key =
      absl::StrCat("key: ", kKeyPrefix, "plain-", kSharedKey, "\n");
  for (const WorkflowStep *step : steps.before) {
    Require(
        !IsKernelRestore(*step) || absl::StrContains(step->body, key),
        absl::StrCat(where, ": the kernel cache key is not that of `kernels`"),
        problems);
  }
  const WorkflowStep *source = First(JobSteps(workflow, "kernels"), IsKeyStep);
  std::optional<std::string> flags;
  if (source != nullptr) flags = KeyFlags(*source);
  if (source == nullptr ||
      !absl::StripAsciiWhitespace(flags.value_or("")).empty()) {
    problems.push_back(
        absl::StrCat(where, ": `kernels` computes no plain key to share"));
    return problems;
  }
  Require(absl::StrContains(
              JobBlock(workflow, "kernels"),
              absl::StrCat("    outputs:\n      kernel_key: ${{ steps.",
                           source->id, ".outputs.hash }}\n")),
          absl::StrCat(where, ": `kernels` does not give its key as an output"),
          problems);
  return problems;
}

// What is wrong with the key that a job computes itself.
Problems OwnKeyProblems(const KernelSteps &steps,
                        const absl::btree_set<std::string> &test_only) {
  std::string_view where = steps.where;
  const WorkflowStep *key = First(steps.before, IsKeyStep);
  if (key == nullptr) {
    return {absl::StrCat(where,
                         ": no step before the Test step computes the key "
                         "with //tools:ci_kernel_key")};
  }
  Problems problems;
  Require(KeyFlags(*key).has_value(),
          absl::StrCat(where,
                       ": the key step is not the one line `tools/bazel run "
                       "//tools:ci_kernel_key -- FLAGS >> $GITHUB_OUTPUT` "
                       "through the gate"),
          problems);
  Append(TestOnlyConfigProblems(where, "key step", *key, test_only), problems);
  const WorkflowStep *build = First(steps.before, IsKernelBuild);
  Require(build == nullptr || Configs(*key) == Configs(*build),
          absl::StrCat(where, ": the key step's config is not the build's"),
          problems);
  std::string output = absl::StrCat("steps.", key->id, ".outputs.");
  for (const WorkflowStep *step : steps.before) {
    Require(!IsKernelRestore(*step) ||
                (!key->id.empty() && absl::StrContains(step->body, output)),
            absl::StrCat(where,
                         ": the kernel cache key does not come from the key "
                         "step"),
            problems);
  }
  return problems;
}

// What the restores of a kind of build put before the hash in their keys.
using PrefixesByBuild = absl::btree_map<bool, absl::btree_set<std::string>>;

// What is wrong with the `restore-keys` of `restore`. A changed key restores
// the newest older cache of the same build, so that only the changed actions
// rebuild: Bazel's disk cache is content addressed and every hit is checked
// by action key, so an older cache is safe. The prefix is the key's own, up
// to the hash.
Problems RestoreKeyProblems(std::string_view where, const WorkflowStep &restore,
                            bool coverage, PrefixesByBuild &prefixes) {
  static const absl::NoDestructor<RE2> kKey(R"(key: (\S*?)\$\{\{)");
  static const absl::NoDestructor<RE2> kRestoreKeys(
      R"(restore-keys: \|\n((?:\s+\S.*\n?)+))");
  std::optional<std::string> keys = FirstGroup(restore.body, *kRestoreKeys);
  if (!keys.has_value()) {
    return {absl::StrCat(where,
                         ": the kernel cache restore has no "
                         "restore-keys")};
  }
  std::vector<std::string> words =
      absl::StrSplit(*keys, absl::ByAnyChar(" \n"), absl::SkipEmpty());
  std::optional<std::string> prefix = FirstGroup(restore.body, *kKey);
  if (!prefix.has_value() || words != std::vector<std::string>{*prefix}) {
    return {absl::StrCat(
        where, ": the kernel cache restore-keys is not its key's prefix")};
  }
  prefixes[coverage].insert(*prefix);
  return {};
}

// A build never restores another build's cache: coverage's options change
// every action key, so its entries would only weigh on the cache.
Problems SharedPrefixProblems(PrefixesByBuild &prefixes) {
  Problems problems;
  for (const std::string &coverage : prefixes[true]) {
    for (const std::string &plain : prefixes[false]) {
      Require(!absl::StartsWith(coverage, plain) &&
                  !absl::StartsWith(plain, coverage),
              absl::StrCat("kernel caches of different builds share a prefix: ",
                           coverage, " and ", plain),
              problems);
    }
  }
  return problems;
}

Problems AllRestoreKeyProblems(const std::vector<KernelSteps> &jobs) {
  Problems problems;
  PrefixesByBuild prefixes;
  for (const KernelSteps &steps : jobs) {
    std::optional<std::string> flags;
    if (steps.key != nullptr) flags = KeyFlags(*steps.key);
    bool coverage = absl::StrContains(flags.value_or(""), kCoverageConfig);
    for (const WorkflowStep *step : steps.all) {
      if (!IsKernelRestore(*step)) continue;
      Append(RestoreKeyProblems(steps.where, *step, coverage, prefixes),
             problems);
    }
  }
  Append(SharedPrefixProblems(prefixes), problems);
  return problems;
}

// The key, the restore, the build, the save and the tests are in that order.
Problems OrderProblems(const KernelSteps &steps) {
  std::vector<std::pair<std::string_view, const WorkflowStep *>> chain = {
      {"key step", steps.key},
      {"kernel cache restore", steps.restore},
      {"kernel build step", steps.build},
      {"kernel cache save", steps.save},
      {"first Test step", steps.test}};
  std::erase_if(chain, [](const auto &link) { return link.second == nullptr; });
  Problems problems;
  for (size_t i = 1; i < chain.size(); ++i) {
    Require(chain[i - 1].second->index < chain[i].second->index,
            absl::StrCat(steps.where, ": the ", chain[i - 1].first,
                         " is not before the ", chain[i].first),
            problems);
  }
  return problems;
}

// Which jobs save, and on what their kernel build waits.
Problems RoleProblems(std::string_view job, const KernelSteps &steps) {
  Problems problems;
  std::string_view where = steps.where;
  bool saving = absl::c_linear_search(kSavingJobs, job);
  Require(!saving || steps.save != nullptr,
          absl::StrCat(where, ": no kernel cache save"), problems);
  Require(saving || steps.save == nullptr,
          absl::StrCat(where, ": saves the kernel cache, which only ",
                       absl::StrJoin(kSavingJobs, ", "), " do"),
          problems);
  if (steps.build == nullptr || steps.restore == nullptr) return problems;
  Require(!steps.restore->id.empty(),
          absl::StrCat(where,
                       ": the kernel cache restore has no id, so no step "
                       "knows whether it was a hit"),
          problems);
  // The whole condition, so that `... || always()` is no hit-only.
  bool hit_only =
      steps.build->condition == absl::StrCat("${{ steps.", steps.restore->id,
                                             ".outputs.cache-hit == 'true' }}");
  Require(!saving || !hit_only,
          absl::StrCat(where,
                       ": the kernel build runs on a hit only, and a miss "
                       "would never save"),
          problems);
  Require(saving || hit_only,
          absl::StrCat(where, ": the kernel build does not run on a hit only"),
          problems);
  return problems;
}

// What is wrong with the record of when `build` began, which `trim` reads
// from the step `id`.
bool RecordsTheStart(const StepList &before, std::string_view id,
                     const WorkflowStep *absl_nullable build) {
  constexpr std::string_view kRecord =
      R"re(epoch=$(date +%s)" >>"$GITHUB_OUTPUT")re";
  const WorkflowStep *start =
      First(before, [id](const WorkflowStep &step) { return step.id == id; });
  return start != nullptr && build != nullptr && start->index < build->index &&
         absl::StrContains(start->script, kRecord);
}

// What is wrong with the trim of the kernel cache between its `build` and
// its `save`. The disk cache sets an entry's modification time when it reads
// or writes it (Bazel's DiskCacheClient, `refresh`), so the build did not use
// what is older than its start, and a restore of older caches would
// otherwise only grow the cache.
Problems TrimProblems(const StepList &before, const WorkflowStep &save,
                      const WorkflowStep *absl_nullable build) {
  static const absl::NoDestructor<RE2> kOlderThan(
      R"(--older-than=\$\{\{ steps\.(\w+)\.outputs\.epoch \}\})");
  std::string where = absl::StrCat("job ", save.job);
  const WorkflowStep *trim = nullptr;
  for (const WorkflowStep *step : before) {
    if (absl::StrContains(step->script, "trim_disk_cache") &&
        (build == nullptr || step->index > build->index)) {
      trim = step;
    }
  }
  if (trim == nullptr) {
    return {absl::StrCat(where,
                         ": the kernel cache save has no trim of the cache to "
                         "what the build used, between the build and the "
                         "save")};
  }
  std::optional<std::string> start = FirstGroup(trim->script, *kOlderThan);
  if (!start.has_value()) {
    return {absl::StrCat(where,
                         ": the kernel cache trim does not pass the build's "
                         "start (--older-than=${{ steps.ID.outputs.epoch }})")};
  }
  Problems problems;
  Require(
      absl::EndsWith(absl::StripAsciiWhitespace(trim->script),
                     "$HOME/.cache/bazel-kernel-cache"),
      absl::StrCat(where, ": the kernel cache trim is not of the kernel cache"),
      problems);
  Require(RecordsTheStart(before, *start, build),
          absl::StrCat(where,
                       ": the kernel build's start is not recorded before it "
                       "(epoch=$(date +%s) to $GITHUB_OUTPUT)"),
          problems);
  Require(RequiresSuccessOf(save.condition, trim->id),
          absl::StrCat(where,
                       ": the kernel cache save does not require its trim to "
                       "have succeeded"),
          problems);
  return problems;
}

Problems SaveProblems(const Workflow &workflow, const WorkflowStep &save) {
  Problems problems;
  std::string where = absl::StrCat("job ", save.job);
  Require(absl::StrContains(save.condition, "cache-hit != 'true'"),
          absl::StrCat(where,
                       ": the kernel cache save does not require a key miss"),
          problems);
  StepList before = JobSteps(workflow, save.job);
  std::erase_if(before, [&save](const WorkflowStep *absl_nonnull step) {
    return step->index >= save.index;
  });
  const WorkflowStep *build = nullptr;
  for (const WorkflowStep *step : before) {
    if (!step->id.empty() && IsKernelBuild(*step)) build = step;
  }
  Require(build != nullptr && RequiresSuccessOf(save.condition, build->id),
          absl::StrCat(where,
                       ": the kernel cache save does not require its build "
                       "step to have succeeded"),
          problems);
  Append(TrimProblems(before, save, build), problems);
  return problems;
}

}  // namespace

std::vector<const WorkflowStep *> TestSteps(const Workflow &workflow) {
  static const absl::NoDestructor<RE2> kRunsTests(
      R"(bazel (test|coverage)\b|ci_noisy|ci_test_driver)"
      R"(|mutation:mutate)");
  StepList steps;
  for (const WorkflowStep &step : workflow.steps) {
    if (!absl::c_linear_search(kNoKernelStep, step.job) &&
        Matches(step.script, *kRunsTests)) {
      steps.push_back(&step);
    }
  }
  return steps;
}

absl::btree_set<std::string> TestOnlyConfigs(std::string_view bazelrc) {
  static const absl::NoDestructor<RE2> kConfig(R"(^(\w+):(\w+)\s)");
  absl::btree_set<std::string> tests;
  absl::btree_set<std::string> others;
  for (std::string_view line : absl::StrSplit(bazelrc, '\n')) {
    std::string_view command;
    std::string config;
    if (!RE2::PartialMatch(line, *kConfig, &command, &config)) continue;
    bool of_tests = command == "test" || command == "coverage";
    (of_tests ? tests : others).insert(config);
  }
  for (const std::string &config : others) tests.erase(config);
  return tests;
}

Problems CoverageOptionProblems(std::string_view bazelrc) {
  static const absl::NoDestructor<RE2> kOption(R"(^coverage (--\S+))");
  std::vector<std::string> lines = absl::StrSplit(bazelrc, '\n');
  Problems problems;
  Require(absl::c_linear_search(lines, "coverage --config=coverage_build"),
          "coverage does not use --config=coverage_build", problems);
  Require(absl::c_linear_search(lines,
                                "build:coverage_build --collect_code_coverage"),
          "build:coverage_build does not collect code coverage", problems);
  for (const std::string &line : lines) {
    std::string option = FirstGroup(line, *kOption).value_or("");
    // The combined report is the coverage command's alone and changes no
    // action: a build cannot take it.
    Require(option.empty() || option == "--config=coverage_build" ||
                option == "--combined_report=lcov",
            absl::StrCat(option, ": a coverage option outside coverage_build"),
            problems);
  }
  return problems;
}

Problems KernelCacheProblems(const Workflow &workflow, std::string_view bazelrc,
                             const std::vector<std::string> &targets) {
  static const absl::NoDestructor<RE2> kTargets(
      R"((?m)^  DCFS_KERNEL_TARGETS: \"?(.*?)\"?$)");
  absl::btree_set<std::string> test_only = TestOnlyConfigs(bazelrc);
  absl::btree_set<std::string> expected(targets.begin(), targets.end());
  std::string targets_env = FirstGroup(workflow.text, *kTargets).value_or("");
  Problems problems;
  std::vector<KernelSteps> jobs;
  for (const std::string &job : KernelJobs(workflow)) {
    KernelSteps steps = KernelStepsOf(workflow, job);
    Require(First(steps.before, IsKernelRestore) != nullptr,
            absl::StrCat(steps.where,
                         ": no kernel cache restore before the Test step"),
            problems);
    Append(BuildProblems(steps, targets_env, test_only, expected), problems);
    bool waits =
        absl::c_linear_search(FindJob(workflow, job)->needs, "kernels");
    Append(waits ? SharedKeyProblems(workflow, steps)
                 : OwnKeyProblems(steps, test_only),
           problems);
    Append(OrderProblems(steps), problems);
    Append(RoleProblems(job, steps), problems);
    jobs.push_back(std::move(steps));
  }
  Append(AllRestoreKeyProblems(jobs), problems);
  for (const WorkflowStep &step : workflow.steps) {
    if (IsKernelSave(step)) Append(SaveProblems(workflow, step), problems);
  }
  return problems;
}

std::vector<std::string> KernelKeysWithoutTargets(const Workflow &workflow) {
  static const absl::NoDestructor<RE2> kTargets(
      R"((?m)^  DCFS_KERNEL_TARGETS: \S)");
  if (Matches(workflow.text, *kTargets)) return {};
  absl::btree_set<std::string> jobs;
  for (const WorkflowStep &step : workflow.steps) {
    if (IsKeyStep(step)) jobs.insert(step.job);
  }
  return {jobs.begin(), jobs.end()};
}

}  // namespace dcfs
