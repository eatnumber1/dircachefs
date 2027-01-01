// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/rotation.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "re2/re2.h"
#include "tools/ci_workflow/workflow.h"

namespace dcfs {
namespace {

constexpr std::string_view kCron = "23 3 * * *";

// The largest group, and the most that a mutant and the rest of a job took on
// average in a night, in machine-minutes (2026-12-28 to 2027-01-01).
struct LanguageCost {
  std::string_view language;
  int mutants;
  double mutant_minutes;
  int baseline_minutes;
};
constexpr auto kCosts = std::to_array<LanguageCost>({
    {.language = "cpp",
     .mutants = 550,
     .mutant_minutes = 1.5,
     .baseline_minutes = 13},
    {.language = "tla",
     .mutants = 1221,
     .mutant_minutes = 4.3,
     .baseline_minutes = 9},
});
constexpr double kShardMinutes = 240;
// The account runs 20 jobs at once: the rotation takes 5, and the night of
// the largest group, over those runners, must end before the next one.
constexpr int kParallel = 5;
constexpr double kNightHours = 22;
constexpr double kMinutesOfAnHour = 60;

// What nothing that the rotation runs may use.
constexpr auto kForbidden = std::to_array<std::string_view>(
    {"--seed", "--sample", "--max_mutants", "--per_function", "--time_budget",
     "--all", "run_number"});

struct Shard {
  int number = 0;
  int count = 0;
};
using ShardsByLanguage = absl::btree_map<std::string, std::vector<Shard>>;

// `text` with one space for each run of white space.
std::string OneLine(std::string_view text) {
  std::vector<std::string_view> words =
      absl::StrSplit(text, absl::ByAnyChar(" \n"), absl::SkipEmpty());
  return absl::StrJoin(words, " ");
}

int CountOf(std::string_view text, std::string_view needle) {
  std::vector<std::string_view> parts = absl::StrSplit(text, needle);
  return static_cast<int>(parts.size()) - 1;
}

const WorkflowStep *absl_nullable StepNamed(const Workflow &workflow,
                                            std::string_view job,
                                            std::string_view name) {
  for (const WorkflowStep *step : JobSteps(workflow, job)) {
    if (step->name == name) return step;
  }
  return nullptr;
}

// The schedule, the dispatch and the choice of the group.
Problems GroupProblems(const Workflow &rotation) {
  static const absl::NoDestructor<RE2> kCrons(R"re(\n    - cron: "([^"]+)")re");
  static const absl::NoDestructor<RE2> kInput(
      R"re((?m)^      group:\n(?:        .*\n)*?        default: weekday\n)re");
  Problems problems;
  std::vector<std::string> crons = AllGroups(rotation.text, *kCrons);
  Require(crons == std::vector<std::string>{std::string(kCron)},
          absl::StrCat("the schedule is ", absl::StrJoin(crons, "; "),
                       ", not every day at the weekly run's time of day (",
                       kCron, ")"),
          problems);
  Require(Matches(rotation.text, *kInput),
          "workflow_dispatch has no group input, the weekday's by default",
          problems);
  Require(
      absl::StrContains(
          rotation.text,
          R"(        options: [weekday, "1", "2", "3", "4", "5", "6", "7"])"),
      "the group input takes something other than weekday and 1 to 7",
      problems);
  std::string code = CodeLines(rotation.text);
  for (std::string_view needle : kForbidden) {
    Require(!absl::StrContains(code, needle),
            absl::StrCat("the rotation uses ", needle,
                         ": it chooses mutants by a seed, a sample or a clock"),
            problems);
  }
  std::string pick = CodeLines(JobBlock(rotation, "group"));
  Require(absl::StrContains(pick, ".created_at | fromdate"),
          "the group does not read the run's created_at", problems);
  Require(absl::StrContains(pick, R"(fromdate | strftime("%u"))"),
          "the group is not the weekday (strftime %u) of the run's created_at",
          problems);
  constexpr std::string_view kGroup =
      "${{ steps.weekday.outputs.group || inputs.group }}\n";
  Require(
      absl::StrContains(pick, absl::StrCat("      group: ", kGroup)) &&
          absl::StrContains(
              pick, "if: ${{ !inputs.group || inputs.group == 'weekday' }}\n"),
      "the group is not the input's, or the weekday's without one", problems);
  return problems;
}

// The shards that the matrix of `mutate` lists.
ShardsByLanguage ListedShards(std::string_view mutate) {
  static const absl::NoDestructor<RE2> kEntry(
      R"(\n          - \{lang: (\w+), shard: (\d+), shards: (\d+)\})");
  ShardsByLanguage shards;
  std::string language;
  Shard shard;
  while (RE2::FindAndConsume(&mutate, *kEntry, &language, &shard.number,
                             &shard.count)) {
    shards[language].push_back(shard);
  }
  return shards;
}

// Whether `shards` are 1 to N of one N.
bool AreWhole(const std::vector<Shard> &shards) {
  absl::btree_set<int> numbers;
  for (const Shard &shard : shards) {
    if (std::cmp_not_equal(shard.count, shards.size())) return false;
    if (shard.number < 1 || shard.number > shard.count) return false;
    numbers.insert(shard.number);
  }
  return !shards.empty() && numbers.size() == shards.size();
}

// That each shard, and a night, ends in its time.
Problems SizeProblems(std::string_view mutate) {
  static const absl::NoDestructor<RE2> kMaxParallel(
      R"((?m)^      max-parallel: (\d+)$)");
  Problems problems;
  ShardsByLanguage shards = ListedShards(mutate);
  double night = 0;
  for (const LanguageCost &cost : kCosts) {
    const std::vector<Shard> &mine = shards[std::string(cost.language)];
    double mutants = cost.mutants * cost.mutant_minutes;
    auto count = static_cast<double>(mine.size());
    night += mutants + (count * cost.baseline_minutes);
    if (!AreWhole(mine)) {
      problems.push_back(
          absl::StrCat("the ", cost.language, " shards are not 1..N of one N"));
      continue;
    }
    double minutes = (mutants / count) + cost.baseline_minutes;
    Require(minutes < kShardMinutes,
            absl::StrFormat("a %s shard of %.0f takes %.0f minutes by the "
                            "sizing, not under four hours",
                            cost.language, count, minutes),
            problems);
  }
  int parallel = FirstNumber(mutate, *kMaxParallel).value_or(1);
  Require(parallel == kParallel,
          absl::StrCat("the shards have no max-parallel of ", kParallel,
                       " over both languages together"),
          problems);
  double hours = night / parallel / kMinutesOfAnHour;
  Require(hours <= kNightHours,
          absl::StrFormat("the night of the largest group takes %.1f hours "
                          "over its runners, not within %.0f",
                          hours, kNightHours),
          problems);
  return problems;
}

Problems ShardStepProblems(const Workflow &rotation) {
  static const absl::NoDestructor<RE2> kGenerate(
      R"re((generate (?:--lang=tla )?--group="\$GROUP/7"))re");
  std::string_view block = JobBlock(rotation, "mutate");
  std::string code = CodeLines(block);
  Problems problems;
  Require(
      absl::StrContains(block, "needs: group") &&
          absl::StrContains(block, "GROUP: ${{ needs.group.outputs.group }}"),
      "the shards do not take the group from the first job", problems);
  Require(AllGroups(OneLine(code), *kGenerate).size() == kCosts.size(),
          "the shards do not generate group $GROUP/7 of both languages",
          problems);
  auto languages = static_cast<int>(kCosts.size());
  const WorkflowStep *killers = StepNamed(
      rotation, "mutate", "Fetch the killers of the group's last run");
  Require(
      killers != nullptr &&
          absl::StrContains(killers->script, "earlier-groups --group") &&
          CountOf(OneLine(code), R"(--mutants=mutants.json --group="$GROUP/7" )"
                                 "--groups_dir=groups ") == languages,
      "the shards do not run the killers of the last run first", problems);
  Require(killers == nullptr ||
              absl::StrContains(killers->body, "continue-on-error: true"),
          "a shard is lost when the last killers cannot be fetched", problems);
  Require(
      CountOf(code, R"(--trim_disk_cache="$HOME/.cache/bazel-disk-cache")") ==
          languages,
      "a shard leaves what its mutants built in the disk cache "
      "(--trim_disk_cache): about 1 GB each, of 110 free",
      problems);
  Require(CountOf(code, "--manifest_out") == languages,
          "a language's shards write no manifest", problems);
  Require(absl::StrContains(block, "\n    timeout-minutes: 350\n"),
          "the shards have no timeout-minutes of 350", problems);
  return problems;
}

// The shards run guests as the nightly's do: the kernel cache is linked in
// before the C++ mutants, no server trims the disk cache under them, and
// each presubmit shard's cache is restored.
Problems SetupProblems(const Workflow &rotation, const Workflow &ci) {
  static const absl::NoDestructor<RE2> kShards(
      R"((?m)^        shard: \[([\d, ]+)\])");
  static const absl::NoDestructor<RE2> kPlainKernels(
      R"(restore-keys: \|\n +bazel-kernels-v2-plain-\n)");
  std::string_view mutate = JobBlock(rotation, "mutate");
  Problems problems;
  std::optional<std::string> listed =
      FirstGroup(JobBlock(ci, "presubmit"), *kShards);
  Require(listed.has_value(),
          "presubmit's matrix has no `shard: [...]` line to hold the "
          "rotation's restores against",
          problems);
  Require(absl::StrContains(mutate,
                            "build --experimental_disk_cache_gc_max_size=0"),
          "the rotation's idle servers trim the disk cache the mutants use",
          problems);
  std::vector<std::string> shards = absl::StrSplit(
      listed.value_or(""), absl::ByAnyChar(", "), absl::SkipEmpty());
  for (const std::string &shard : shards) {
    Require(absl::StrContains(
                mutate, absl::StrCat("artifacts: bazel-disk-v2-presubmit-",
                                     shard, "\n")),
            absl::StrCat("the rotation does not restore the disk cache of "
                         "presubmit shard ",
                         shard),
            problems);
  }
  Require(Matches(mutate, *kPlainKernels),
          "the rotation does not restore the newest plain kernels", problems);
  for (std::string_view name : {"Restore the kernel cache",
                                "Link the kernel cache into the disk cache"}) {
    const WorkflowStep *step = StepNamed(rotation, "mutate", name);
    Require(step != nullptr &&
                absl::StrContains(step->condition, "matrix.lang == 'cpp'"),
            absl::StrCat("no step '", name, "' for the C++ shards"), problems);
  }
  Require(
      StepNamed(rotation, "mutate", "Disk left after the mutants") != nullptr,
      "the shards do not say how much disk the mutants left", problems);
  return problems;
}

// The baseline of a shard finds what the presubmit did: its builds, and for
// the model tests, which boot no guest, their results.
Problems BaselineProblems(const Workflow &rotation) {
  std::string_view mutate = JobBlock(rotation, "mutate");
  Problems problems;
  Require(absl::StrContains(mutate, "uses: ./.github/actions/buildbuddy-key") &&
              absl::StrContains(mutate, "          cache-only: true\n"),
          "the shards do not take builds from BuildBuddy", problems);
  const WorkflowStep *results =
      StepNamed(rotation, "mutate", "Take the results of the model tests too");
  bool taken = results != nullptr &&
               absl::StrContains(
                   results->script,
                   "build --modify_execution_info=TestRunner=-no-remote-cache");
  Require(taken, "all model tests run again in every shard's baseline",
          problems);
  Require(
      !taken || absl::StrContains(results->condition, "matrix.lang == 'tla'"),
      "the C++ shards take results of guests without KVM", problems);
  return problems;
}

// The fetch of the earlier results fails red when the program does, and the
// comparison names the run that it found.
Problems FetchProblems(const Workflow &rotation) {
  const WorkflowStep *fetch = StepNamed(
      rotation, "report", "Fetch the latest earlier result of each group");
  if (fetch == nullptr) {
    return {"the report has no step that fetches the earlier results"};
  }
  Problems problems;
  Require(absl::StrContains(OneLine(fetch->script),
                            "//tools/mutation:workflow_steps -- "
                            "earlier-groups --group=\"$GROUP\" "),
          "the fetch of the earlier results is not `workflow_steps "
          "earlier-groups`",
          problems);
  std::string_view block = JobBlock(rotation, "report");
  Require(!absl::StrContains(fetch->script, "||") &&
              !absl::StrContains(block, "continue-on-error"),
          "the fetch of the earlier results swallows a failure", problems);
  Require(absl::StrContains(
              block, "PREVIOUS: ${{ steps.earlier.outputs.previous_label }}") &&
              absl::StrContains(block, "--previous_label=\"$PREVIOUS\""),
          "the comparison does not name the run that it is with", problems);
  return problems;
}

Problems ReportProblems(const Workflow &rotation) {
  std::string_view block = JobBlock(rotation, "report");
  Problems problems = FetchProblems(rotation);
  Require(absl::StrContains(OneLine(CodeLines(block)),
                            "//tools/mutation:mutate -- rotation "),
          "the report does not run `mutate rotation`", problems);
  Require(absl::StrContains(block, "needs: [group, mutate]"),
          "the report does not wait for the group and the shards", problems);
  constexpr std::string_view kArtifact =
      "mutation-group-${{ needs.group.outputs.group }}";
  for (std::string_view suffix : {"", "-survivors"}) {
    std::string name = absl::StrCat("name: ", kArtifact, suffix, "\n");
    Require(absl::StrContains(block, name),
            absl::StrCat("the report uploads no artifact ", kArtifact, suffix),
            problems);
  }
  return problems;
}

}  // namespace

Problems RotationProblems(const Workflow &rotation, const Workflow &ci) {
  Problems problems;
  for (std::string_view job : {"group", "mutate", "report"}) {
    Require(FindJob(rotation, job) != nullptr, absl::StrCat("no job ", job),
            problems);
  }
  if (!problems.empty()) return problems;
  Append(GroupProblems(rotation), problems);
  Append(ShardStepProblems(rotation), problems);
  Append(SizeProblems(JobBlock(rotation, "mutate")), problems);
  Append(SetupProblems(rotation, ci), problems);
  Append(BaselineProblems(rotation), problems);
  Append(ReportProblems(rotation), problems);
  return problems;
}

}  // namespace dcfs
