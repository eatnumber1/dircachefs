// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/cache_budget.h"

#include <array>
#include <cstdint>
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
#include "absl/strings/str_format.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "re2/re2.h"
#include "tools/ci_workflow/disk_cache.h"
#include "tools/ci_workflow/workflow.h"

namespace dcfs {
namespace {

constexpr int64_t kGigabyte = int64_t{1000} * 1000 * 1000;
constexpr int64_t kMegabyte = int64_t{1000} * 1000;
constexpr int64_t kMebibyte = int64_t{1024} * 1024;
constexpr int64_t kGibibyte = int64_t{1024} * 1024 * 1024;
constexpr int64_t kQuotaBytes = 10 * kGigabyte;
// Room for the next push's first save before the oldest entries go.
constexpr int64_t kMarginBytes = kGigabyte;

// What stays in the quota, in the compressed size that actions/cache
// reports. The disk caches are artifacts, and count nothing.
struct FixedCache {
  std::string_view what;
  int64_t megabytes;
  int copies;
};
constexpr auto kFixedCaches = std::to_array<FixedCache>({
    // Not measured with every package of the tree loaded (2026-12-27): all
    // the archives of a machine that had built everything, less LLVM's, were
    // 2.4 GB. With what the kernels load it was 983811957 B.
    {.what = "the repository cache", .megabytes = 2400, .copies = 1},
    // 573855290 B.
    {.what = "the extracted LLVM", .megabytes = 580, .copies = 1},
    // 342227910 B each with nine kernels: the plain key and coverage's.
    {.what = "the kernels", .megabytes = 350, .copies = 2},
    // The outputs of the tests tagged llvm_static_analyzer under
    // --config=coverage_build: 809 MB in the entries of 2026-12-25, 408 MB
    // in the one of 2026-12-26.
    {.what = "Clang's libraries for coverage", .megabytes = 810, .copies = 1},
    // //third_party/llvm:static_analyzer_test and the extractor's targets:
    // 6889570304 B of files, 1299959958 B compressed (run 51916027541).
    {.what = "the static analyzer", .megabytes = 1300, .copies = 1},
});

// The disk caches of xfstests, asan, ubsan and msan are gone: in runs
// 50696102686, 50719294952, 50814093389 and 50861432183 their shards took as
// long with a cache of their own as with another job's. presubmit's took 22
// to 39 minutes with their own, and 76 and 106 without. What these jobs save
// since 2026-12-27 is their tests' results alone: their builds come from
// BuildBuddy.
//
// The ratio of an artifact's zip (level 1) to its files is not measured yet,
// so it is declared as one half; zstd -3 got 0.33 (full-0 of run
// 50814093389: 1409529781 B for 4 GiB).
constexpr int64_t kZipDivisor = 2;
// The most that one push may add to the artifacts, over their retention.
// GitHub documents no storage quota for a public repository's artifacts, so
// this is the declared bound, 7 GB; raising it is a decision. It was 5.5 GB
// until 2026-12-27, when eleven legs began to save their tests' results, up to
// 256 MiB each.
constexpr int64_t kPushArtifactBytes = 7 * kGigabyte;

double Gigabytes(int64_t bytes) {
  return static_cast<double>(bytes) / static_cast<double>(kGigabyte);
}

int64_t FixedBytes() {
  return absl::c_accumulate(
      kFixedCaches, int64_t{0}, [](int64_t sum, const FixedCache &cache) {
        return sum + (cache.megabytes * kMegabyte * cache.copies);
      });
}

// How many legs the matrix of a job has (1 for none).
int64_t MatrixLegs(std::string_view block) {
  static const absl::NoDestructor<RE2> kMatrix(
      R"((?m)^        \w+: \[(.*)\]\s*$)");
  std::optional<std::string> legs = FirstGroup(block, *kMatrix);
  if (!legs.has_value()) return 1;
  std::vector<std::string_view> values = absl::StrSplit(*legs, ',');
  return static_cast<int64_t>(values.size());
}

bool Restores(const WorkflowStep &step, std::string_view prefix) {
  return absl::StartsWith(step.uses, "actions/cache/restore@") &&
         absl::StrContains(step.body, absl::StrCat("key: ", prefix));
}

// The caches that a job which runs on every push restores.
struct Touched {
  std::string_view job;
  std::string_view prefix;
};
constexpr auto kTouched = std::to_array<Touched>({
    {.job = "kernels", .prefix = "bazel-repo-"},
    {.job = "kernels", .prefix = "bazel-llvm-"},
    {.job = "kernels", .prefix = "bazel-kernels-v2-"},
    {.job = "presubmit", .prefix = "bazel-repo-"},
    {.job = "presubmit", .prefix = "bazel-llvm-"},
    {.job = "presubmit", .prefix = "bazel-kernels-v2-"},
    {.job = "coverage", .prefix = "bazel-kernels-v2-"},
    {.job = "coverage", .prefix = "bazel-clang-cov-v2-"},
    // Its cache is saved on a miss only, and takes hours on a runner to
    // rebuild.
    {.job = "static-analyzer", .prefix = "bazel-repo-"},
    {.job = "static-analyzer", .prefix = "bazel-llvm-"},
    {.job = "static-analyzer", .prefix = "bazel-analyzer-v2-"},
});

// What is wrong with the drop of the LLVM archive in `drop`, the step before
// `save`.
Problems DropProblems(const WorkflowStep &drop, const WorkflowStep &save) {
  std::string where = absl::StrCat("job ", save.job);
  if (!DropsTheLlvmArchive(drop)) {
    return {absl::StrCat(where,
                         ": the step before the repository cache's save does "
                         "not drop the LLVM archive")};
  }
  Problems problems;
  std::string dropped = absl::StrReplaceAll(
      drop.condition, {{" }}", absl::StrCat(" && steps.", drop.id,
                                            ".outcome == 'success' }}")}});
  Require(!drop.id.empty() && save.condition == dropped,
          absl::StrCat(where,
                       ": the save's `if` is not the drop's and its success: "
                       "a failed drop would save the big cache under a key "
                       "that cannot be replaced"),
          problems);
  return problems;
}

// The one job that saves the repository cache.
constexpr std::string_view kRepositoryJob = "kernels";

// What is wrong with the load of the tree in `load`, the step before `drop`. A
// load that fails, as a download may, leaves no cache and fails no job: the
// next push tries again.
Problems LoadProblems(const WorkflowStep &load, const WorkflowStep &drop) {
  Problems problems;
  Require(absl::StripAsciiWhitespace(load.script) ==
              R"(tools/bazel query --output=package 'deps(//...)' >/dev/null)",
          "the step before the drop of the LLVM archive does not load every "
          "package of the tree",
          problems);
  std::string loaded = absl::StrReplaceAll(
      load.condition, {{" }}", absl::StrCat(" && steps.", load.id,
                                            ".outcome == 'success' }}")}});
  Require(!load.id.empty() && drop.condition == loaded,
          "the drop's `if` is not the load's and its success: a failed load "
          "would save a part of the cache under a key that cannot be replaced",
          problems);
  Require(absl::StrContains(load.body, "continue-on-error: true"),
          "a failed load fails the job that the test jobs wait for", problems);
  return problems;
}

// Whether the job of `load` builds the program of the drop, whenever the load
// runs, and before its tests: after them the runner may be too full for a
// build.
bool BuildsTheDropBefore(const Workflow &workflow, const WorkflowStep &load) {
  static const absl::NoDestructor<RE2> kFillsTheRunner(
      "//tools:(ci_test_driver|reproducible_build)");
  std::string condition =
      absl::StrReplaceAll(load.condition, {{"!cancelled() && ", ""}});
  for (const WorkflowStep *step : JobSteps(workflow, load.job)) {
    if (step->uses == "./.github/actions/llvm-archive-drop") {
      return step->condition == condition;
    }
    if (Matches(step->script, *kFillsTheRunner)) return false;
  }
  return false;
}

// The keys of the repository cache are of the version without the archive.
Problems RepositoryKeyProblems(std::string_view text) {
  static const absl::NoDestructor<RE2> kKey(R"(\n *key: (bazel-repo-.*))");
  static const absl::NoDestructor<RE2> kVersioned(
      R"(bazel-repo-v2-\$\{\{ hashFiles\('MODULE\.bazel', 'MODULE\.bazel\.lock'\) \}\}.*)");
  static const absl::NoDestructor<RE2> kRestoreKeys(
      R"(restore-keys: \|\n((?: +bazel-repo-.*\n)+))");
  static const absl::NoDestructor<RE2> kOnlyNew(R"( +bazel-repo-v2-.*\n)");
  Problems problems;
  for (const std::string &key : AllGroups(text, *kKey)) {
    Require(RE2::FullMatch(key, *kVersioned),
            absl::StrCat("repository cache key ", key,
                         " is not the v2 one of MODULE.bazel and its lock"),
            problems);
  }
  for (const std::string &keys : AllGroups(text, *kRestoreKeys)) {
    Require(RE2::FullMatch(keys, *kOnlyNew),
            "a restore-keys of bazel-repo- brings the old, bigger cache back",
            problems);
  }
  return problems;
}

}  // namespace

int64_t ArtifactBytes(const Workflow &ci, std::string_view prepare,
                      bool of_pushes) {
  static const absl::NoDestructor<RE2> kDefault(
      R"((?m)^DISK_CACHE_MAX_GIB=(\d+)$)");
  static const absl::NoDestructor<RE2> kLimit(
      R"(DCFS_SAVED_DISK_CACHE_GIB: (\d+))");
  static const absl::NoDestructor<RE2> kTestResults(
      R"(\n          test-results-mib: (\d+)\n)");
  int default_gib = FirstNumber(prepare, *kDefault).value_or(0);
  int64_t total = 0;
  for (const WorkflowStep *save : DiskCacheSaves(ci)) {
    if (absl::StrContains(save->condition, "github.event_name == 'push'") !=
        of_pushes) {
      continue;
    }
    std::string_view block = JobBlock(ci, save->job);
    int64_t legs = absl::StrContains(save->condition, "matrix.build == 'plain'")
                       ? 1
                       : MatrixLegs(block);
    int64_t gib = FirstNumber(block, *kLimit).value_or(default_gib);
    std::optional<int> mib = FirstNumber(save->body, *kTestResults);
    int64_t limit = mib.has_value() ? *mib * kMebibyte : gib * kGibibyte;
    total += legs * limit / kZipDivisor;
  }
  return total;
}

Problems QuotaProblems(const Workflow &ci, std::string_view prepare) {
  Problems problems;
  Require(FixedBytes() + kMarginBytes <= kQuotaBytes,
          absl::StrFormat("the declared caches can take %.2f GB of the %.0f GB "
                          "quota with a margin of %.2f GB: fewer or smaller "
                          "caches",
                          Gigabytes(FixedBytes()), Gigabytes(kQuotaBytes),
                          Gigabytes(kMarginBytes)),
          problems);
  Require(DiskCachesInTheQuota(ci).empty(),
          "a disk cache is saved as an actions/cache entry: it counts against "
          "the quota",
          problems);
  int64_t pushed = ArtifactBytes(ci, prepare, /*of_pushes=*/true);
  Require(pushed <= kPushArtifactBytes,
          absl::StrFormat(
              "a push's artifacts can take %.2f GB, over the declared %.1f GB",
              Gigabytes(pushed), Gigabytes(kPushArtifactBytes)),
          problems);
  return problems;
}

Problems UntouchedCaches(const Workflow &ci) {
  Problems problems;
  for (const Touched &touched : kTouched) {
    Require(
        absl::c_any_of(JobSteps(ci, touched.job),
                       [&touched](const WorkflowStep *absl_nonnull step) {
                         return Restores(*step, touched.prefix);
                       }),
        absl::StrCat("job ", touched.job, " does not restore ", touched.prefix),
        problems);
  }
  return problems;
}

Problems SavesOnAPullRequest(const Workflow &ci) {
  Problems problems;
  for (const WorkflowStep *save : DiskCacheSaves(ci)) {
    std::string_view condition = save->condition;
    Require(
        absl::StrContains(condition, "github.event_name == 'push'") ||
            absl::StrContains(condition, "github.ref == 'refs/heads/main'"),
        absl::StrCat("job ", save->job, ", step '", save->name,
                     "': runs on pull requests, which must restore read-only"),
        problems);
  }
  return problems;
}

Problems LlvmRestoresOfOneKey(const Workflow &workflow) {
  static const absl::NoDestructor<RE2> kRestoreKeys(
      R"(restore-keys: \|\n +bazel-llvm-\n)");
  Problems problems;
  for (const WorkflowStep &step : workflow.steps) {
    Require(!Restores(step, "bazel-llvm-") || Matches(step.body, *kRestoreKeys),
            absl::StrCat("job ", step.job, ": ", step.name), problems);
  }
  return problems;
}

bool DropsTheLlvmArchive(const WorkflowStep &step) {
  return absl::StripAsciiWhitespace(step.script) ==
         R"(exec "$RUNNER_TEMP/drop_llvm_archive" "$GITHUB_WORKSPACE")";
}

Problems RepositoryCacheProblems(const Workflow &workflow, bool saves) {
  // It builds twice in output bases of its own, and has no use for the
  // extracted toolchain.
  constexpr std::string_view kWithoutLlvm = "reproducible";
  Problems problems;
  bool found = false;
  // The two steps before.
  const WorkflowStep *load = nullptr;
  const WorkflowStep *drop = nullptr;
  for (const WorkflowStep &step : workflow.steps) {
    if (step.name == "Save the repository cache" && load != nullptr) {
      found = true;
      Require(step.job == kRepositoryJob,
              absl::StrCat("job ", step.job, " saves the repository cache: ",
                           kRepositoryJob, " alone loads all that it holds"),
              problems);
      Append(LoadProblems(*load, *drop), problems);
      Append(DropProblems(*drop, step), problems);
      Require(BuildsTheDropBefore(workflow, *load),
              absl::StrCat("job ", step.job,
                           " does not build the program of the drop before "
                           "its tests"),
              problems);
    }
    load = drop;
    drop = &step;
  }
  Require(found || !saves, "no save of the repository cache", problems);
  for (const WorkflowJob &job : workflow.jobs) {
    bool restores =
        absl::StrContains(job.block, "path: ~/.cache/bazel-repo-cache") &&
        absl::StrContains(job.block, "restore@");
    Require(!restores || absl::StrContains(job.block, "key: bazel-llvm-") ||
                job.name == kWithoutLlvm,
            absl::StrCat("job ", job.name,
                         " restores bazel-repo- and not bazel-llvm-"),
            problems);
  }
  Append(RepositoryKeyProblems(workflow.text), problems);
  return problems;
}

Problems RepositoryOptionProblems(std::string_view prepare) {
  Problems problems;
  for (std::string_view option :
       {"--repository_cache=$HOME/.cache/bazel-repo-cache",
        "--repo_contents_cache="}) {
    Require(
        absl::StrContains(prepare,
                          absl::StrCat("echo \"common ", option, "\"\n")),
        absl::StrCat("prepare.sh does not give ", option, " to every command"),
        problems);
  }
  return problems;
}

Problems DropActionProblems(std::string_view action) {
  std::vector<std::string> scripts;
  for (const WorkflowStep &step : ParseActionSteps(action)) {
    scripts.emplace_back(absl::StripAsciiWhitespace(step.script));
  }
  // Without the flag .bazelrc's `minimal` leaves the program on BuildBuddy.
  std::vector<std::string> wanted = {
      "tools/bazel build --remote_download_outputs=all "
      "//tools:drop_llvm_archive",
      "cp bazel-bin/tools/drop_llvm_archive "
      R"("$RUNNER_TEMP/drop_llvm_archive")"};
  Problems problems;
  Require(scripts == wanted,
          "the action does not build drop_llvm_archive and keep it", problems);
  return problems;
}

}  // namespace dcfs
