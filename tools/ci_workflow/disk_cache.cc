// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/disk_cache.h"

#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "re2/re2.h"
#include "tools/ci_workflow/workflow.h"

namespace dcfs {
namespace {

constexpr std::string_view kSaveUses = "./.github/actions/disk-cache-save";
constexpr std::string_view kRestoreUses =
    "./.github/actions/disk-cache-restore";
constexpr std::string_view kUpload = "actions/upload-artifact@";
constexpr std::string_view kDiskCache = "bazel-disk-cache";

// What the trim program's step does, in the restore action.
constexpr std::string_view kRecordEpoch =
    R"re(echo "epoch=$(date +%s)" >>"$GITHUB_OUTPUT")re";
constexpr std::string_view kBuildTrim = "//tools:trim_disk_cache";
// A job that takes builds from BuildBuddy's cache may leave them there without
// the flag. With `toplevel` the build fails: it leaves a compile's .d file
// there, which .bazelrc has Bazel read from the disk (remote_cache).
constexpr std::string_view kBringTrim =
    "bazel build --remote_download_outputs=all //tools:trim_disk_cache";
constexpr std::string_view kCopyTrim =
    R"(cp bazel-bin/tools/trim_disk_cache "$RUNNER_TEMP/trim_disk_cache")";

// The artifacts' retention is the only bound on what they add up to: GitHub
// documents no storage quota for a public repository's artifacts.
constexpr int kMaxRetentionDays = 3;

// GitHub runs the steps whose `if` is true "even when canceled" (always()),
// for 5 minutes after the cancel (docs.github.com, "Workflow cancellation"
// and "Expressions"). `!cancelled()` skips them.
bool RunsWhenCancelled(std::string_view condition) {
  return absl::StrContains(condition, "always()") &&
         !absl::StrContains(condition, "cancelled()");
}

std::vector<const WorkflowStep *> StepsUsing(const Workflow &workflow,
                                             std::string_view uses) {
  std::vector<const WorkflowStep *> steps;
  for (const WorkflowStep &step : workflow.steps) {
    if (step.uses == uses) steps.push_back(&step);
  }
  return steps;
}

std::string Where(const WorkflowStep &step) {
  return absl::StrCat("job ", step.job, ", step '",
                      step.name.empty() ? step.uses : step.name, "'");
}

bool UploadsTheDiskCache(const WorkflowStep &step) {
  return absl::StartsWith(step.uses, kUpload) &&
         absl::StrContains(step.body, kDiskCache);
}

Problems SaveConditionProblems(const WorkflowStep &save) {
  Problems problems;
  std::string where = Where(save);
  std::string_view condition = save.condition;
  Require(!condition.empty(), absl::StrCat(where, ": the save has no if:"),
          problems);
  Require(RunsWhenCancelled(condition),
          absl::StrCat(where,
                       ": the save does not run in a cancelled job: use "
                       "always(), not !cancelled()"),
          problems);
  // A job whose tests never began has nothing worth saving: its test step is
  // skipped, or has no outcome yet.
  Require(absl::StrContains(condition, "steps.test.outcome != 'skipped'") &&
              absl::StrContains(condition, "steps.test.outcome != ''"),
          absl::StrCat(where, ": the save runs though the tests never began"),
          problems);
  Require(absl::StrContains(condition, "inputs.cold != true"),
          absl::StrCat(where, ": the save runs on `cold`"), problems);
  Require(absl::StrContains(condition, "github.event_name == 'push'") ||
              absl::StrContains(condition, "github.ref == 'refs/heads/main'"),
          absl::StrCat(where, ": the save may run in a pull request"),
          problems);
  return problems;
}

// The step of `job` before `save` whose epoch `save` takes, if it is a
// restore that builds the trim program (its `save:` is not false).
const WorkflowStep *absl_nullable RestoreOf(
    const WorkflowStep &save, const std::vector<const WorkflowStep *> &job) {
  static const absl::NoDestructor<RE2> kEpoch(
      R"(epoch: \$\{\{ steps\.(\w+)\.outputs\.epoch \}\})");
  static const absl::NoDestructor<RE2> kSaves(
      R"((?m)^          save: (\S.*)$)");
  std::optional<std::string> id = FirstGroup(save.body, *kEpoch);
  if (!id.has_value()) return nullptr;
  auto restore =
      absl::c_find_if(job, [&](const WorkflowStep *absl_nonnull step) {
        if (step->id != *id || step->uses != kRestoreUses) return false;
        std::optional<std::string> saves = FirstGroup(step->body, *kSaves);
        return saves.has_value() && !absl::StartsWith(*saves, "false");
      });
  if (restore == job.end() || (*restore)->index >= save.index) return nullptr;
  return *restore;
}

// The conditions under which `restore` builds the trim program that `save`
// does not ask for: the save would then have no program, and fail the job at
// its end.
std::vector<std::string> UnaskedConditions(const WorkflowStep &restore,
                                           const WorkflowStep &save) {
  static const absl::NoDestructor<RE2> kSaves(R"((?m)^          save: (.*)$)");
  std::vector<std::string> terms = Conjuncts(restore.condition);
  absl::btree_set<std::string> needed(terms.begin(), terms.end());
  terms = Conjuncts(FirstGroup(restore.body, *kSaves).value_or(""));
  needed.insert(terms.begin(), terms.end());
  std::vector<std::string> asked = Conjuncts(save.condition);
  std::vector<std::string> missing;
  absl::c_set_difference(needed, asked, std::back_inserter(missing));
  return missing;
}

Problems TrimProgramProblems(const WorkflowStep &save,
                             const std::vector<const WorkflowStep *> &job) {
  static const absl::NoDestructor<RE2> kRunsTests(
      R"(ci_test_driver|bazel test)");
  std::string where = Where(save);
  Problems problems;
  auto test = absl::c_find_if(job, [](const WorkflowStep *absl_nonnull step) {
    return Matches(step->body, *kRunsTests);
  });
  Require(test != job.end() && (*test)->id == "test",
          absl::StrCat(where, ": the test step has no `id: test`"), problems);
  const WorkflowStep *restore = RestoreOf(save, job);
  if (restore == nullptr) {
    problems.push_back(
        absl::StrCat(where,
                     ": the save's epoch is not the output of a restore that "
                     "builds the trim program (`save:`)"));
    return problems;
  }
  if (test != job.end() && restore->index > (*test)->index) {
    problems.push_back(
        absl::StrCat(where, ": the trim program is built after the tests"));
    return problems;
  }
  std::vector<std::string> missing = UnaskedConditions(*restore, save);
  Require(missing.empty(),
          absl::StrCat(where,
                       ": the save may run where the restore built no trim "
                       "program (missing ",
                       absl::StrJoin(missing, ", "), ")"),
          problems);
  return problems;
}

Problems SaveProblems(const Workflow &workflow, const WorkflowStep &save) {
  static const absl::NoDestructor<RE2> kName(R"((?m)^          name: (\S.*)$)");
  Problems problems = SaveConditionProblems(save);
  Append(TrimProgramProblems(save, JobSteps(workflow, save.job)), problems);
  Require(
      absl::StartsWith(FirstGroup(save.body, *kName).value_or(""),
                       kDiskCachePrefix),
      absl::StrCat(Where(save), ": the artifact's name does not start with ",
                   kDiskCachePrefix),
      problems);
  return problems;
}

Problems TestResultJobProblems(const Workflow &workflow,
                               const WorkflowStep &save) {
  static const absl::NoDestructor<RE2> kOwnName(
      R"(\n          name: bazel-disk-v2-([a-z-]*[a-z]))");
  std::string_view block = JobBlock(workflow, save.job);
  std::string own = FirstGroup(save.body, *kOwnName).value_or("");
  Problems problems;
  Require(absl::StrContains(block, "\n          cache-only: true\n"),
          absl::StrCat(save.job, ": saves no builds and takes none"), problems);
  Require(absl::StrContains(block, " --remote_download_outputs=minimal"),
          absl::StrCat(save.job, ": downloads builds that it does not save"),
          problems);
  // .bazelrc has Bazel read a compile's .d file from the disk (remote_cache),
  // where `minimal` does not put it: each compile taken from BuildBuddy fails.
  Require(absl::StrContains(block, " --experimental_inmemory_dotd_files\n"),
          absl::StrCat(save.job, ": cannot take a compile from BuildBuddy"),
          problems);
  Require(absl::StrContains(
              block, "endsWith(github.run_number, '0') && 'presubmit-0' || "),
          absl::StrCat(save.job, ": never runs every test"), problems);
  Require((absl::StrContains(block, absl::StrCat("format('", own, "-{0}'")) ||
           absl::StrContains(block, absl::StrCat("|| '", own, "' }}"))),
          absl::StrCat(save.job, ": does not restore the results it saves"),
          problems);
  return problems;
}

// The one step of `steps` with the id `id`, or null.
const WorkflowStep *absl_nullable OneStep(
    const std::vector<WorkflowStep> &steps, std::string_view id) {
  auto has_id = [id](const WorkflowStep &step) { return step.id == id; };
  if (absl::c_count_if(steps, has_id) != 1) return nullptr;
  return &*absl::c_find_if(steps, has_id);
}

Problems TrimStepProblems(const WorkflowStep &trim) {
  // The epoch the restore action recorded, the directory, and the limit
  // that prepare.sh puts in the environment.
  static const absl::NoDestructor<RE2> kArguments(
      R"("\$RUNNER_TEMP/trim_disk_cache"[\s\\]+--used-since="\$EPOCH"[\s\\]+)"
      R"("\$HOME/\.cache/bazel-disk-cache"[\s\\]+)"
      R"("\$DCFS_DISK_CACHE_MAX_BYTES")");
  static const absl::NoDestructor<RE2> kTestResults(
      R"("\$RUNNER_TEMP/trim_disk_cache" --test-results --used-since="\$EPOCH")"
      R"( "\$HOME/\.cache/bazel-disk-cache" "\$\(\(TEST_RESULTS_MIB )");
  static const absl::NoDestructor<RE2> kShutdownMayFail(
      R"(bazel shutdown[^\n]*\|\| true)");
  std::string_view run = trim.script;
  Problems problems;
  Require(!absl::StrContains(run, "bazel build"),
          "the trim step builds: at the end of a job the runner is too full "
          "for the gate to run an action",
          problems);
  Require(Matches(run, *kArguments),
          "the trim step does not pass when the run began, the cache "
          "directory and $DCFS_DISK_CACHE_MAX_BYTES",
          problems);
  Require(Matches(run, *kTestResults),
          "the trim step does not keep the tests' results alone where a job "
          "asks for that",
          problems);
  if (!absl::StrContains(run, "bazel shutdown")) {
    problems.emplace_back("the trim step does not shut Bazel down");
  } else {
    Require(Matches(run, *kShutdownMayFail),
            "the trim step stops on a Bazel that was killed: shutdown must be "
            "allowed to fail",
            problems);
  }
  return problems;
}

Problems UploadStepProblems(const WorkflowStep &upload) {
  static const absl::NoDestructor<RE2> kRetention(R"(retention-days: (\d+)\n)");
  std::string_view body = upload.body;
  Problems problems;
  Require(
      absl::StrContains(upload.condition, "steps.trim.outcome == 'success'"),
      "the upload ignores the trim's outcome", problems);
  Require(absl::StrContains(body, "name: ${{ inputs.name }}"),
          "the upload does not take the caller's name", problems);
  Require(absl::StrContains(body, "overwrite: true"),
          "the upload cannot replace a re-run's artifact", problems);
  Require(absl::StrContains(body, "compression-level: "),
          "the upload has no compression-level", problems);
  int days = FirstNumber(body, *kRetention).value_or(0);
  Require(
      days >= 1 && days <= kMaxRetentionDays,
      absl::StrCat("the retention is not 1 to ", kMaxRetentionDays, " days"),
      problems);
  Require(absl::StrContains(body, "continue-on-error: true"),
          "a failed upload can fail the job", problems);
  return problems;
}

Problems SaveActionProblems(std::string_view text) {
  std::vector<WorkflowStep> steps = ParseActionSteps(text);
  auto uploads = [](const WorkflowStep &step) {
    return absl::StartsWith(step.uses, kUpload);
  };
  const WorkflowStep *trim = OneStep(steps, "trim");
  if (trim == nullptr || absl::c_count_if(steps, uploads) != 1) {
    return {"the save action has not one trim step and one upload"};
  }
  const WorkflowStep &upload = *absl::c_find_if(steps, uploads);
  Problems problems = TrimStepProblems(*trim);
  Append(UploadStepProblems(upload), problems);
  Require(trim->index < upload.index, "the save uploads before it trims",
          problems);
  Require(
      RunsWhenCancelled(trim->condition) && RunsWhenCancelled(upload.condition),
      "the trim or the upload does not run in a cancelled job: use "
      "always(), not !cancelled()",
      problems);
  std::string code = CodeLines(text);
  for (std::string_view what :
       {"success()", "steps.test", "conclusion", "job.status"}) {
    Require(!absl::StrContains(code, what),
            absl::StrCat("the save asks how the run went (", what,
                         "): a cancelled run's artifact must serve"),
            problems);
  }
  return problems;
}

Problems TrimToolProblems(const WorkflowStep *absl_nullable built) {
  if (built == nullptr) {
    return {"the restore action has not one `trimtool` step"};
  }
  Problems problems;
  std::string_view body = built->body;
  Require(absl::StrContains(body, kRecordEpoch) &&
              absl::StrContains(body, kBuildTrim) &&
              body.find(kRecordEpoch) < body.find(kBuildTrim),
          "the trim program's step does not record first when the run began",
          problems);
  Require(absl::StrContains(body, kBringTrim),
          "the trim program may stay in the remote cache", problems);
  Require(absl::StrContains(body, kCopyTrim),
          "the trim program is not copied out of bazel-bin", problems);
  Require(absl::StrContains(built->condition, "inputs.save == 'true'"),
          "the trim program is built by a run that saves nothing", problems);
  return problems;
}

Problems ChoiceProblems(const WorkflowStep *absl_nullable found) {
  static const absl::NoDestructor<WorkflowStep> kNone;
  static const absl::NoDestructor<RE2> kFilter(
      R"(grep -E '\^\(artifact-id\|run-id\|name\)=\[A-Za-z0-9_-\]\+\$')");
  Problems problems;
  const WorkflowStep &choose = found == nullptr ? *kNone : *found;
  std::string_view body = choose.body;
  std::string_view run = choose.script;
  Require(absl::StrContains(body, "disk_cache_artifact") &&
              absl::StrContains(body, "GH_TOKEN: ${{ github.token }}"),
          "the restore does not choose its artifact with the tool", problems);
  Require(Matches(run, *kFilter),
          "the tool's output is not filtered to its three lines", problems);
  Require(absl::EndsWith(absl::StripAsciiWhitespace(run), "|| true"),
          "a failed lookup can fail the job (no `|| true`)", problems);
  return problems;
}

Problems DownloadProblems(const WorkflowStep *absl_nullable download,
                          const WorkflowStep *absl_nullable install) {
  Problems problems;
  Require(install != nullptr &&
              absl::StrContains(install->body, "continue-on-error: true") &&
              absl::StrContains(install->condition,
                                "steps.download.outcome == 'success'"),
          "the install can fail the job, or runs after a failed download",
          problems);
  if (download == nullptr) {
    problems.emplace_back("the restore action has not one `download` step");
    return problems;
  }
  std::string_view body = download->body;
  Require(absl::StrContains(body, "continue-on-error: true"),
          "a failed download can fail the job", problems);
  Require(absl::StrContains(
              body, "artifact-ids: ${{ steps.choose.outputs.artifact-id }}"),
          "the download takes something but the tool's id", problems);
  Require(absl::StrContains(body, "run-id: ${{ steps.choose.outputs.run-id }}"),
          "the download takes the run of something but the tool's id",
          problems);
  return problems;
}

Problems RestoreActionProblems(std::string_view text) {
  std::vector<WorkflowStep> steps = ParseActionSteps(text);
  Problems problems = TrimToolProblems(OneStep(steps, "trimtool"));
  Append(ChoiceProblems(OneStep(steps, "choose")), problems);
  Append(
      DownloadProblems(OneStep(steps, "download"), OneStep(steps, "install")),
      problems);
  Require(!absl::c_any_of(steps, UploadsTheDiskCache),
          "the restore action uploads the disk cache untrimmed", problems);
  for (std::string_view what : {"artifacts?name", "actions/runs", "gh api"}) {
    Require(
        !absl::StrContains(text, what),
        absl::StrCat("the restore decides what to take itself (", what, ")"),
        problems);
  }
  return problems;
}

// What holds for each step of either action.
Problems StepProblems(std::string_view text) {
  static const absl::NoDestructor<RE2> kPinned(R"(@[0-9a-f]{40}( |$))");
  Problems problems;
  for (const WorkflowStep &step : ParseActionSteps(text)) {
    Require(!absl::StrContains(step.script, "${{"),
            "a `run:` holds a ${{ }}: pass the value through `env:` and quote "
            "it",
            problems);
    Require(step.uses.empty() || absl::StartsWith(step.uses, "./") ||
                Matches(step.uses, *kPinned),
            absl::StrCat(step.uses, " is not pinned to a commit"), problems);
  }
  return problems;
}

}  // namespace

std::vector<const WorkflowStep *> DiskCacheSaves(const Workflow &workflow) {
  return StepsUsing(workflow, kSaveUses);
}

std::vector<const WorkflowStep *> DiskCacheRestores(const Workflow &workflow) {
  return StepsUsing(workflow, kRestoreUses);
}

bool SavesACache(const WorkflowStep &step) {
  return absl::StartsWith(step.uses, "actions/cache/save@") ||
         absl::StartsWith(step.uses, "actions/cache@") ||
         step.uses == kSaveUses;
}

std::vector<const WorkflowStep *> DiskCachesInTheQuota(
    const Workflow &workflow) {
  std::vector<const WorkflowStep *> steps;
  for (const WorkflowStep &step : workflow.steps) {
    if (SavesACache(step) && step.uses != kSaveUses &&
        absl::StrContains(step.body, kDiskCache)) {
      steps.push_back(&step);
    }
  }
  return steps;
}

std::vector<std::string> DiskCacheNames(const Workflow &workflow) {
  static const absl::NoDestructor<RE2> kNames(
      R"((?m)^          (?:artifacts|name): (\S.*)$)");
  static const absl::NoDestructor<RE2> kExpression(R"(\$\{\{.*?\}\})");
  std::vector<std::string> names;
  for (const WorkflowStep &step : workflow.steps) {
    if (step.uses != kSaveUses && step.uses != kRestoreUses) continue;
    for (std::string &line : AllGroups(step.body, *kNames)) {
      RE2::GlobalReplace(&line, *kExpression, "X");
      std::vector<std::string> words =
          absl::StrSplit(line, ' ', absl::SkipWhitespace());
      absl::c_move(words, std::back_inserter(names));
    }
  }
  return names;
}

bool KeepsTestResults(const WorkflowStep &save) {
  return absl::StrContains(save.body, "\n          test-results-mib: ");
}

std::vector<std::string> TestResultJobs(const Workflow &workflow) {
  std::vector<std::string> jobs;
  for (const WorkflowStep *save : DiskCacheSaves(workflow)) {
    if (KeepsTestResults(*save)) jobs.push_back(save->job);
  }
  return jobs;
}

Problems TestResultProblems(const Workflow &workflow) {
  Problems problems;
  for (const WorkflowStep *save : DiskCacheSaves(workflow)) {
    if (KeepsTestResults(*save)) {
      Append(TestResultJobProblems(workflow, *save), problems);
    }
  }
  return problems;
}

Problems DiskCacheJobProblems(const Workflow &workflow) {
  Problems problems;
  for (const WorkflowStep *save : DiskCacheSaves(workflow)) {
    Append(SaveProblems(workflow, *save), problems);
  }
  for (const WorkflowStep *step : DiskCachesInTheQuota(workflow)) {
    problems.push_back(absl::StrCat(Where(*step),
                                    ": a disk cache saved as a cache: it is "
                                    "an artifact (disk-cache-save)"));
  }
  for (const WorkflowStep &step : workflow.steps) {
    Require(!UploadsTheDiskCache(step),
            absl::StrCat(Where(step),
                         ": uploads the disk cache untrimmed: only "
                         "disk-cache-save may"),
            problems);
  }
  return problems;
}

Problems DiskCacheActionProblems(std::string_view save_action,
                                 std::string_view restore_action) {
  Problems problems = SaveActionProblems(save_action);
  Append(RestoreActionProblems(restore_action), problems);
  Append(StepProblems(save_action), problems);
  Append(StepProblems(restore_action), problems);
  return problems;
}

Problems DiskCacheRightsProblems(const Workflow &workflow, bool has_cold) {
  static const absl::NoDestructor<RE2> kWrites(
      R"((?m)^\s+actions: (write|admin)\s*$)");
  static const absl::NoDestructor<RE2> kPermissions(
      R"((?m)^    permissions:\n((?:      .*\n)+))");
  Problems problems;
  Require(!Matches(workflow.text, *kWrites), "a job has `actions: write`",
          problems);
  absl::btree_set<std::string> jobs;
  for (const WorkflowStep &step : workflow.steps) {
    if (step.uses != kSaveUses && step.uses != kRestoreUses) continue;
    jobs.insert(step.job);
    Require(
        !has_cold || absl::StrContains(step.condition, "inputs.cold != true"),
        absl::StrCat(Where(step), " runs on `cold`"), problems);
    Require(!absl::StrContains(step.body, "continue-on-error"),
            absl::StrCat(Where(step), " hides a failure"), problems);
  }
  for (const std::string &job : jobs) {
    std::string held =
        FirstGroup(JobBlock(workflow, job), *kPermissions).value_or("");
    for (std::string_view right : {"contents: read", "actions: read"}) {
      Require(absl::StrContains(absl::StrCat("\n", held),
                                absl::StrCat("\n      ", right, "\n")),
              absl::StrCat("job ", job, " lacks `", right, "`"), problems);
    }
  }
  return problems;
}

}  // namespace dcfs
