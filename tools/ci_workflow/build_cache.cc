// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/build_cache.h"

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/types/span.h"
#include "re2/re2.h"
#include "tools/ci_workflow/workflow.h"

namespace dcfs {
namespace {

constexpr std::string_view kKeyAction = "./.github/actions/buildbuddy-key";
constexpr std::string_view kCacheOnly = "          cache-only: true";

constexpr std::string_view kExecutors = "          executors: true";

bool TakesBuilds(const WorkflowStep &step) {
  return step.uses == kKeyAction && absl::StrContains(step.body, kCacheOnly);
}

// A line of .bazelrc, and what is lost without it.
struct Needed {
  std::string_view line;
  std::string_view loss;
};

Problems MissingLines(std::string_view bazelrc,
                      absl::Span<const Needed> needed) {
  std::vector<std::string_view> lines = absl::StrSplit(bazelrc, '\n');
  Problems problems;
  for (const auto &[line, loss] : needed) {
    Require(absl::c_linear_search(lines, line),
            absl::StrCat("no `", line, "`: ", loss), problems);
  }
  return problems;
}

}  // namespace

std::vector<std::string> JobsThatTakeBuilds(const Workflow &workflow) {
  std::vector<std::string> jobs;
  for (const WorkflowStep &step : workflow.steps) {
    if (TakesBuilds(step)) jobs.push_back(step.job);
  }
  return jobs;
}

std::vector<std::string> JobsWithExecutors(const Workflow &workflow) {
  std::vector<std::string> jobs;
  for (const WorkflowStep &step : workflow.steps) {
    if (TakesBuilds(step) && absl::StrContains(step.body, kExecutors)) {
      jobs.push_back(step.job);
    }
  }
  return jobs;
}

Problems TakeBuildsProblems(const Workflow &workflow) {
  static const absl::NoDestructor<RE2> kPrepare(R"(\.github/ci/prepare\.sh)");
  static const absl::NoDestructor<RE2> kUsesBazel(
      R"(tools/bazel|disk-cache-restore)");
  Problems problems;
  for (const WorkflowStep &step : workflow.steps) {
    if (!TakesBuilds(step)) continue;
    Require(absl::StrContains(step.condition, "inputs.cold != true"),
            absl::StrCat(step.job, ": a `cold` run takes builds"), problems);
    // No pull request that starts a job of ci.yml gets the key.
    Require(absl::StrContains(step.condition,
                              "github.event_name != 'pull_request'"),
            absl::StrCat(step.job, ": a pull request asks for the key"),
            problems);
    Require(absl::StrContains(step.body, "\n        continue-on-error: true\n"),
            absl::StrCat(step.job, ": a missing key fails the job"), problems);
    bool prepared = false;
    for (const WorkflowStep *other : JobSteps(workflow, step.job)) {
      bool before = other->index < step.index;
      prepared = prepared || (before && Matches(other->script, *kPrepare));
      Require(!before || !Matches(other->body, *kUsesBazel),
              absl::StrCat(step.job, ": Bazel runs before it can take builds"),
              problems);
    }
    // prepare.sh writes the user.bazelrc that the action adds to.
    Require(prepared, absl::StrCat(step.job, ": prepare.sh runs after the key"),
            problems);
  }
  return problems;
}

Problems SharedCacheProblems(std::string_view bazelrc) {
  static constexpr auto kNeeded = std::to_array<Needed>({
      {.line = "common --remote_default_exec_properties=container-image=docker:"
               "//gcr.io/flame-public/rbe-ubuntu24-04:latest",
       .loss = "the same action has another key here than on BuildBuddy"},
  });
  return MissingLines(bazelrc, kNeeded);
}

Problems DownloadProblems(std::string_view bazelrc) {
  // remote_cache has `minimal` from remote.
  static const absl::NoDestructor<RE2> kDownloads(
      R"((?m)^[a-z]+:remote_cache .*--(remote_download_outputs=)"
      R"(|noexperimental_inmemory_dotd_files))");
  static constexpr auto kNeeded = std::to_array<Needed>({
      {.line = "common:remote --remote_download_outputs=minimal",
       .loss = "a job downloads what nothing in it uses"},
      {.line = "build --features=no_dotd_file",
       .loss = "a build downloads a list of headers for every compile"},
      {.line = "build --host_features=no_dotd_file",
       .loss = "a build downloads a list of headers for every compile"},
  });
  Problems problems = MissingLines(bazelrc, kNeeded);
  Require(!Matches(bazelrc, *kDownloads),
          "remote_cache downloads what nothing in the job uses", problems);
  return problems;
}

Problems OutageProblems(std::string_view bazelrc) {
  static constexpr auto kNeeded = std::to_array<Needed>({
      {.line = "common:remote_cache --remote_local_fallback",
       .loss = "a build without the cache fails"},
      {.line = "common:remote_cache "
               "--incompatible_remote_local_fallback_for_remote_cache",
       .loss = "a build without the cache fails"},
      {.line = "common:remote_cache --bes_backend=",
       .loss = "a build that cannot report to BuildBuddy fails"},
  });
  return MissingLines(bazelrc, kNeeded);
}

}  // namespace dcfs
