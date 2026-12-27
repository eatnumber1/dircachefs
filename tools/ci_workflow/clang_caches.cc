// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/clang_caches.h"

#include <array>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "re2/re2.h"
#include "tools/ci_workflow/workflow.h"

namespace dcfs {
namespace {

constexpr std::string_view kAnalyzerTag = "llvm_static_analyzer";
constexpr std::string_view kOnPush = "github.event_name == 'push'";
constexpr std::string_view kNotCold = "inputs.cold != true";

// The cold build is 42 minutes on the remote executors; times the largest
// ratio of a runner to them (4.4, formal/BUILD.bazel) that is 185 minutes.
constexpr int kColdMinutes = 185;
constexpr int kGithubMinutes = 360;

// What both keys hash. A path with no match hashes to nothing, so the keys
// name the globs.
constexpr auto kPins = std::to_array<std::string_view>(
    {"'MODULE.bazel'", "'MODULE.bazel.lock'", "'.bazelversion'",
     "'third_party/llvm/*.bazel'", "'tools/fuse_extract/*.bazel'",
     "'tools/fuse_extract/*.bzl'", "'third_party/linux/linux.bzl'",
     "'third_party/libcxx_msan/llvm_raw.BUILD'"});

// The cache of one job.
struct OwnedCache {
  std::string_view job;
  // Under ~/.cache.
  std::string_view directory;
  std::string_view key_prefix;
};
constexpr OwnedCache kAnalyzer = {.job = "static-analyzer",
                                  .directory = "bazel-analyzer-cache",
                                  .key_prefix = "bazel-analyzer-v2-"};
constexpr OwnedCache kCoverage = {.job = "coverage",
                                  .directory = "bazel-clang-cache",
                                  .key_prefix = "bazel-clang-cov-v2-"};

using StepList = std::vector<const WorkflowStep *>;

// The steps of such a cache, in the order they must have.
struct CacheSteps {
  const WorkflowStep *absl_nullable restore = nullptr;
  const WorkflowStep *absl_nullable start = nullptr;
  const WorkflowStep *absl_nullable build = nullptr;
  const WorkflowStep *absl_nullable trim = nullptr;
  const WorkflowStep *absl_nullable save = nullptr;
  const WorkflowStep *absl_nullable test = nullptr;
};

// The one step of `steps` for which `predicate` holds, or null.
template <typename Predicate>
const WorkflowStep *absl_nullable Only(const StepList &steps,
                                       Predicate predicate) {
  const WorkflowStep *only = nullptr;
  for (const WorkflowStep *step : steps) {
    if (!predicate(*step)) continue;
    if (only != nullptr) return nullptr;
    only = step;
  }
  return only;
}

// The steps of `cache` in its job, null for each that is not there exactly
// once. `test` is what the command of the step that runs the tests has.
CacheSteps FindSteps(const Workflow &ci, const OwnedCache &cache,
                     std::string_view test) {
  StepList steps = JobSteps(ci, cache.job);
  std::string path = absl::StrCat("~/.cache/", cache.directory);
  auto uses = [&path](std::string_view action) {
    return [action, &path](const WorkflowStep &step) {
      return absl::StartsWith(step.uses, action) &&
             absl::StrContains(step.body, path);
    };
  };
  auto runs = [&cache](std::string_view command) {
    return [command, &cache](const WorkflowStep &step) {
      return absl::StrContains(step.script, command) &&
             absl::StrContains(step.script, cache.directory);
    };
  };
  CacheSteps found;
  found.restore = Only(steps, uses("actions/cache/restore@"));
  found.save = Only(steps, uses("actions/cache/save@"));
  found.build = Only(steps, runs("bazel build"));
  found.trim = Only(steps, runs("trim_disk_cache"));
  // The kernels' build in the same job has a start of its own.
  found.start = Only(steps, [](const WorkflowStep &step) {
    return absl::StrContains(step.script, "date +%s") &&
           !absl::StrContains(absl::AsciiStrToLower(step.name), "kernel");
  });
  found.test = Only(steps, [test](const WorkflowStep &step) {
    return absl::StrContains(step.script, test);
  });
  return found;
}

Problems KeyProblems(const WorkflowStep &restore, const OwnedCache &cache) {
  static const absl::NoDestructor<RE2> kKey(R"(\n          key: (.*)\n)");
  Problems problems;
  std::string key = FirstGroup(restore.body, *kKey).value_or("");
  Require(
      absl::StartsWith(key, absl::StrCat(cache.key_prefix, "${{ hashFiles(")),
      absl::StrCat("the key of ", cache.directory,
                   " is not the versioned hash"),
      problems);
  for (std::string_view pin : kPins) {
    Require(
        absl::StrContains(key, pin),
        absl::StrCat("the key of ", cache.directory, " does not hash ", pin),
        problems);
  }
  Require(
      absl::StrContains(restore.body, absl::StrCat("          restore-keys: |\n"
                                                   "            ",
                                                   cache.key_prefix, "\n")),
      absl::StrCat("the restore of ", cache.directory,
                   " has no restore-keys of its own prefix: a changed key "
                   "would rebuild everything"),
      problems);
  Require(absl::StrContains(restore.condition, kNotCold),
          absl::StrCat("the restore of ", cache.directory, " ignores `cold`"),
          problems);
  return problems;
}

// What the condition of `step` lacks of a push that missed the cache, after
// the steps with the ids `needed` passed.
Problems AfterMissProblems(std::string_view what, const WorkflowStep &step,
                           const WorkflowStep &restore,
                           std::initializer_list<std::string_view> needed) {
  std::vector<std::string> terms = {
      std::string(kOnPush), std::string(kNotCold),
      absl::StrCat("steps.", restore.id, ".outputs.cache-hit != 'true'")};
  for (std::string_view id : needed) {
    terms.push_back(absl::StrCat("steps.", id, ".outcome == 'success'"));
  }
  Problems problems;
  for (const std::string &term : terms) {
    Require(absl::StrContains(step.condition, term),
            absl::StrCat("the ", what, " lacks ", term), problems);
  }
  return problems;
}

// What is wrong with the steps of `cache` whatever the job builds.
Problems OwnedCacheProblems(const OwnedCache &cache, const CacheSteps &steps) {
  if (steps.restore == nullptr) {
    return {absl::StrCat("the job ", cache.job, " has no restore of ",
                         cache.directory)};
  }
  Problems problems = KeyProblems(*steps.restore, cache);
  std::vector<const WorkflowStep *> order = {steps.restore, steps.start,
                                             steps.build,   steps.trim,
                                             steps.save,    steps.test};
  if (absl::c_linear_search(order, nullptr)) {
    problems.push_back(absl::StrCat("the job ", cache.job,
                                    " has not one start, build, trim and save "
                                    "of ",
                                    cache.directory, ", and one test step"));
    return problems;
  }
  Require(absl::c_is_sorted(order,
                            [](const WorkflowStep *absl_nonnull a,
                               const WorkflowStep *absl_nonnull b) {
                              return a->index < b->index;
                            }),
          "restore, start, build, trim, save and the tests are not in that "
          "order",
          problems);
  Require(
      absl::StrContains(steps.trim->script,
                        absl::StrCat("--older-than=${{ steps.", steps.start->id,
                                     ".outputs.epoch }}")) &&
          absl::StrContains(steps.trim->script,
                            absl::StrCat("$HOME/.cache/", cache.directory)),
      absl::StrCat("the trim does not keep what the build used of ",
                   cache.directory, " (--older-than=START)"),
      problems);
  Append(
      AfterMissProblems("trim", *steps.trim, *steps.restore, {steps.build->id}),
      problems);
  Append(AfterMissProblems("save", *steps.save, *steps.restore,
                           {steps.build->id, steps.trim->id}),
         problems);
  Require(absl::StrContains(
              steps.build->script,
              absl::StrCat("--disk_cache=$HOME/.cache/", cache.directory)),
          absl::StrCat("the build has no --disk_cache of ", cache.directory),
          problems);
  return problems;
}

// The analyzer's job beside its cache: its time, the runner, what it waits
// for.
Problems AnalyzerJobProblems(const Workflow &ci) {
  static const absl::NoDestructor<RE2> kTimeout(
      R"((?m)^    timeout-minutes: (\d+)$)");
  std::string_view block = JobBlock(ci, kAnalyzer.job);
  StepList steps = JobSteps(ci, kAnalyzer.job);
  Problems problems;
  Require(!absl::StrContains(absl::StrCat("\n", block), "\n    needs:"),
          "the job waits for another: it needs no kernel", problems);
  int minutes = FirstNumber(block, *kTimeout).value_or(0);
  Require(minutes >= kColdMinutes && minutes <= kGithubMinutes,
          absl::StrCat("the timeout is not between the cold estimate (",
                       kColdMinutes, " minutes) and GitHub's limit (",
                       kGithubMinutes, ")"),
          problems);
  Require(absl::c_any_of(steps,
                         [](const WorkflowStep *absl_nonnull step) {
                           return absl::StrContains(step->script, "prepare.sh");
                         }),
          "the job does not run prepare.sh", problems);
  for (std::string_view prefix : {"bazel-repo-", "bazel-llvm-"}) {
    std::string key = absl::StrCat("key: ", prefix);
    Require(absl::c_any_of(steps,
                           [&key](const WorkflowStep *absl_nonnull step) {
                             return absl::StartsWith(
                                        step->uses, "actions/cache/restore@") &&
                                    absl::StrContains(step->body, key);
                           }),
            absl::StrCat("the job does not restore ", prefix), problems);
  }
  return problems;
}

}  // namespace

Problems AnalyzerProblems(const Workflow &ci) {
  if (FindJob(ci, kAnalyzer.job) == nullptr) {
    return {"no job static-analyzer"};
  }
  Problems problems = AnalyzerJobProblems(ci);
  CacheSteps steps = FindSteps(ci, kAnalyzer, kAnalyzerTag);
  // The build names the tag too, so the test step is the driver's.
  steps.test = Only(JobSteps(ci, kAnalyzer.job), [](const WorkflowStep &step) {
    return absl::StrContains(step.script, "ci_test_driver");
  });
  Append(OwnedCacheProblems(kAnalyzer, steps), problems);
  if (steps.build != nullptr) {
    Require(
        absl::StrContains(steps.build->script,
                          absl::StrCat("--build_tag_filters=", kAnalyzerTag)),
        "the build does not select the analyzer's tag", problems);
    Require(absl::StrContains(steps.build->condition, "cache-hit != 'true'"),
            "the build runs on a hit", problems);
  }
  // What another step built would not be in the analyzer's cache. The step for
  // the module of test/non_root_module only analyzes it.
  for (const WorkflowStep *step : JobSteps(ci, kAnalyzer.job)) {
    Require(step == steps.build ||
                !absl::StrContains(step->script, "bazel build") ||
                absl::StrContains(step->script, "bazel build --nobuild"),
            absl::StrCat("step ", step->name, " builds outside the cache"),
            problems);
  }
  if (steps.test != nullptr) {
    Require(absl::StrContains(steps.test->script,
                              absl::StrCat("--tag=", kAnalyzerTag)) &&
                absl::StrContains(steps.test->script,
                                  absl::StrCat("--disk_cache=$HOME/.cache/",
                                               kAnalyzer.directory)),
            "the test step is not the driver on the tag with the analyzer's "
            "disk cache",
            problems);
  }
  // A job of every push that built the analyzer would compile it from source
  // on every run. coverage builds it with a cache of its own, and presubmit
  // leaves the tag out of what it builds.
  constexpr auto kMayName = std::to_array<std::string_view>(
      {"static-analyzer", "coverage", "presubmit"});
  for (const WorkflowJob &job : ci.jobs) {
    Require(
        absl::c_linear_search(kMayName, job.name) ||
            (!absl::StrContains(job.block, kAnalyzerTag) &&
             !absl::StrContains(job.block, "bazel-analyzer")),
        absl::StrCat("job ", job.name, " names the analyzer's tag or cache"),
        problems);
  }
  return problems;
}

Problems CoverageClangProblems(const Workflow &ci) {
  CacheSteps steps = FindSteps(ci, kCoverage, "ci_test_driver -- --coverage ");
  Problems problems = OwnedCacheProblems(kCoverage, steps);
  if (steps.restore != nullptr) {
    Require(absl::StrContains(steps.restore->body, "'.bazelrc'"),
            "the key of bazel-clang-cache does not hash '.bazelrc'", problems);
  }
  if (steps.build != nullptr) {
    // --build_tests_only takes the test filters; --build_tag_filters does
    // not narrow the tests, and every small and medium test is 24 GB.
    for (std::string_view flag :
         {"--config=coverage_build", "--remote_download_outputs=all",
          "--build_tests_only", "--test_tag_filters=llvm_static_analyzer",
          "--test_size_filters=small,medium"}) {
      Require(absl::StrContains(steps.build->script, flag),
              absl::StrCat("the Clang build lacks ", flag), problems);
    }
    Require(!absl::StrContains(steps.build->script, "build_tag_filters"),
            "the Clang build selects by --build_tag_filters", problems);
    // The test step does not read this cache, so the outputs must be built
    // into the output base every run.
    Require(!absl::StrContains(steps.build->condition, "cache-hit"),
            "the Clang build skips on a hit", problems);
  }
  if (steps.test != nullptr) {
    Require(absl::StrContains(steps.test->script, "coverage_build") ||
                absl::StrContains(steps.test->script,
                                  "--test_size_filters=small,medium"),
            "the coverage run's options are not the build's", problems);
  }
  for (const WorkflowJob &job : ci.jobs) {
    Require(job.name == kCoverage.job ||
                !absl::StrContains(job.block, kCoverage.directory),
            absl::StrCat("job ", job.name, " names the Clang cache"), problems);
  }
  return problems;
}

}  // namespace dcfs
