// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// That a hosted runner has room for a build. A cold build alone filled its
// disk and died before the trim and the save (run 40426289656). The runner
// image ships toolchains that no build of ours uses: .github/ci/prepare.sh
// deletes them, and `presubmit` reports the disk at each stage.
#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/ci_workflow/workflow.h"
#include "tools/ci_workflow/workflow_edits.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr auto kPreinstalled = std::to_array<std::string_view>(
    {"/usr/local/lib/android", "/usr/share/dotnet", "/opt/ghc",
     "/usr/local/.ghcup", "/opt/hostedtoolcache/CodeQL"});

// Programs that stand in for those the section of prepare.sh runs, so that
// it deletes nothing here. FREE, HOST and NEEDS are to be replaced.
constexpr std::string_view kFakes = R"re(set -euo pipefail
NEEDS
SUDO=sudo
RUNNER_ENVIRONMENT=HOST
df() {
    case "$*" in
    *--output=avail*) printf 'Avail\n%s\n' $((FREE * 1024 * 1024)) ;;
    esac
}
rm() { [ "$1" = -rf ] && shift && printf 'DELETED %s\n' "$@"; }
sudo() { "$@"; }
)re";

// What prepare.sh's first section deletes on a runner of the kind `host`
// with `free_gib` GiB free, in a job whose environment is `needs`.
absl::StatusOr<std::vector<std::string>> Deleted(std::string_view host,
                                                 int free_gib,
                                                 std::string_view needs = "") {
  std::string prepare = FileOf(kPrepare);
  size_t start = prepare.find("# --- Free the runner's disk");
  size_t end = prepare.find("# --- 0. Host tools");
  if (start == std::string::npos || end == std::string::npos) {
    ADD_FAILURE() << "prepare.sh has no section that frees the disk";
    return std::vector<std::string>{};
  }
  std::string script = absl::StrCat(
      absl::StrReplaceAll(
          kFakes,
          {{"FREE", absl::StrCat(free_gib)}, {"HOST", host}, {"NEEDS", needs}}),
      prepare.substr(start, end - start));
  ASSIGN_OR_RETURN(ScriptOutcome outcome,
                   RunScript("/bin/bash", {"-c", script}));
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
  return AllGroups(outcome.output, R"(DELETED (.*)\n)");
}

// Run 51916027541: every hosted runner had 85 GB free, and deleting 22 GB
// took 43 to 186 s of each job.
TEST(RunnerDiskTest, TheToolchainsGoOnlyFromAHostedRunnerShortOfSpace) {
  EXPECT_THAT(Deleted("github-hosted", 14),
              IsOkAndHolds(ElementsAreArray(kPreinstalled)));
  EXPECT_THAT(Deleted("github-hosted", 85), IsOkAndHolds(IsEmpty()));
  // `act` and a developer's machine are not the hosted runner.
  EXPECT_THAT(Deleted("self-hosted", 14), IsOkAndHolds(IsEmpty()));
}

// Run 52180620795: a cold build of msan (0) filled the 85 GB.
TEST(RunnerDiskTest, AJobThatNeedsMoreDiskGetsTheToolchainsPlace) {
  constexpr std::string_view kNeeds = "DCFS_DISK_NEEDED_GIB=100";
  EXPECT_THAT(Deleted("github-hosted", 85, kNeeds),
              IsOkAndHolds(ElementsAreArray(kPreinstalled)));
  EXPECT_THAT(Deleted("github-hosted", 107, kNeeds), IsOkAndHolds(IsEmpty()));
}

// Of the 85 GB asan (0) of run 52203455765 left 15 and ubsan (0) 26.
TEST(RunnerDiskTest, TheLargestBuildsAskForTheToolchainsPlace) {
  Workflow ci = WorkflowOf(kCi);
  for (std::string_view name : {"asan", "msan"}) {
    const WorkflowJob *job = FindJob(ci, name);
    ASSERT_NE(job, nullptr) << name;
    EXPECT_THAT(job->block, HasSubstr("\n      DCFS_DISK_NEEDED_GIB: 100\n"))
        << name;
  }
}

// With a repo contents cache, external/<repo> is a symlink into it, and the
// LLVM save would hold the link (354 bytes in run 50621104275). An empty
// value turns the cache off.
TEST(RunnerDiskTest, ExternalRepositoriesAreNoLinksIntoAnUnsavedCache) {
  EXPECT_THAT(
      AllGroups(FileOf(kPrepare), R"re(--repo_contents_cache=(\S*?)")re"),
      ElementsAre(""));
}

// bedrock's debian_root builds the kernels in a user namespace. Ubuntu lets a
// user make one that can do nothing, and no kernel was built (run 52303836622).
TEST(RunnerDiskTest, AUserNamespaceHasItsPrivilegesOnAHostedRunner) {
  EXPECT_THAT(FileOf(kPrepare),
              HasSubstr("$SUDO sysctl -w "
                        "kernel.apparmor_restrict_unprivileged_userns=0\n"));
}

// The classes of test/qemu/guest_limits.bzl are KVM's. What TCG takes is not
// measured, so a guest test keeps the 7200 s it had before them.
TEST(RunnerDiskTest, WithoutKvmEveryClassKeepsTheOldCeiling) {
  EXPECT_THAT(AllGroups(FileOf(kPrepare), R"re(--test_timeout=(\S+?)")re"),
              ElementsAre("7200,7200,7200,7200"));
}

// Where the first step of `names` that starts with `start` is.
std::optional<size_t> PlaceOf(const std::vector<std::string> &names,
                              std::string_view start) {
  auto at = absl::c_find_if(names, [start](std::string_view name) {
    return name.starts_with(start);
  });
  if (at == names.end()) return std::nullopt;
  return static_cast<size_t>(at - names.begin());
}

TEST(RunnerDiskTest, PresubmitReportsTheDiskAtEachStage) {
  Workflow ci = WorkflowOf(kCi);
  std::vector<std::string> names;
  for (const WorkflowStep *step : JobSteps(ci, "presubmit")) {
    names.push_back(step->name);
  }
  std::vector<size_t> places;
  for (std::string_view stage :
       {"Report disk use after the restores", "Test (",
        "Report disk use after the test", "Report disk use before the trim",
        "Save the Bazel disk cache"}) {
    std::optional<size_t> place = PlaceOf(names, stage);
    if (!place.has_value()) {
      ADD_FAILURE() << "no step " << stage;
      continue;
    }
    places.push_back(*place);
  }
  EXPECT_TRUE(absl::c_is_sorted(places));
}

TEST(RunnerDiskTest, TheReportsRunWhenTheTestFails) {
  int disk = 0;
  int caches = 0;
  for (const WorkflowStep &step : WorkflowOf(kCi).steps) {
    bool of_disk = step.name.starts_with("Report disk use ");
    bool of_caches = step.name.starts_with("Report the caches' sizes ");
    if (!of_disk && !of_caches) continue;
    (of_disk ? disk : caches) += 1;
    EXPECT_THAT(step.condition, HasSubstr("!cancelled()")) << step.job;
    EXPECT_THAT(step.script, HasSubstr(of_disk ? "df -h /" : "du -sh"))
        << step.job;
  }
  EXPECT_GE(disk, 3);
  EXPECT_EQ(caches, disk);
}

}  // namespace
}  // namespace dcfs
