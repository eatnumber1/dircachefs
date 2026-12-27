// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The steps of tools/mutation/workflow_steps.h over canned answers of the API,
// and the program itself, $WORKFLOW_STEPS, with a plan on disk.
#include "tools/mutation/workflow_steps.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"
#include "weakens/command_runner.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr int kPerShard = 25;
constexpr int kGroup = 3;

std::string MutantArray(size_t count) {
  return absl::StrCat(
      "[", absl::StrJoin(std::vector<std::string>(count, "{\"id\":1}"), ","),
      "]");
}

TEST(PlanShardsTest, TheLastShardHoldsTheRest) {
  constexpr int kTwoFull = 2 * kPerShard;
  EXPECT_THAT(
      PlanShards(MutantArray(kTwoFull), "", kPerShard),
      IsOkAndHolds(Field(&StepResult::output, "shards=2\nshard_list=[1,2]\n")));
  EXPECT_THAT(PlanShards(MutantArray(kTwoFull + 1), "", kPerShard),
              IsOkAndHolds(Field(&StepResult::output,
                                 "shards=3\nshard_list=[1,2,3]\n")));
  EXPECT_THAT(
      PlanShards("[]", "", kPerShard),
      IsOkAndHolds(Field(&StepResult::output, "shards=0\nshard_list=[]\n")));
}

TEST(PlanShardsTest, TheSummaryCountsTheFilesLeftOut) {
  EXPECT_THAT(
      PlanShards(MutantArray(kPerShard + 1), "a.cc: x\nb.cc: y\n", kPerShard),
      IsOkAndHolds(Field(&StepResult::summary,
                         "26 drop-branch mutants in 2 shards of at most 25.\n"
                         "Files left out: 2.\n")));
}

TEST(PlanShardsTest, AMatrixHoldsNoMoreThan256Jobs) {
  constexpr int kMost = 256;
  EXPECT_THAT(PlanShards(MutantArray(kMost), "", 1), IsOk());
  EXPECT_THAT(PlanShards(MutantArray(kMost + 1), "", 1),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("257 shards: a matrix holds 256 jobs")));
}

TEST(PlanShardsTest, RefusesWhatIsNoPlan) {
  EXPECT_THAT(PlanShards("", "", kPerShard),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(PlanShards("{}", "", kPerShard),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(PlanShards("[]", "", 0),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

struct ArtifactFields {
  std::string_view run = "1";
  std::string_view created = "2026-12-01T00:00:00Z";
  std::string_view expired = "false";
  std::string_view branch = "\"main\"";
  std::string_view head_repository = "7";
};

std::string Artifact(const ArtifactFields &fields) {
  return absl::StrCat(R"({"expired":)", fields.expired, R"(,"created_at":")",
                      fields.created, R"(","workflow_run":{"id":)", fields.run,
                      R"(,"repository_id":7,"head_repository_id":)",
                      fields.head_repository, R"(,"head_branch":)",
                      fields.branch, "}}");
}

std::string Listing(const std::vector<std::string> &artifacts) {
  return absl::StrCat(R"({"artifacts":[)", absl::StrJoin(artifacts, ","), "]}");
}

// gh, which lists no artifact but those of `listings`, by the group's artifact.
class FakeGh : public CommandRunner {
 public:
  absl::btree_map<std::string, std::string> listings;
  std::string failing;   // the subcommand that fails
  bool missing = false;  // whether there is no gh to run
  std::vector<std::string> downloads;

  absl::StatusOr<CommandResult> Run(
      std::span<const std::string> argv) override {
    if (missing) return NotFoundErrorBuilder() << "no gh";
    std::string call = absl::StrJoin(argv, " ");
    if (argv[1] == failing) return CommandResult{.exit_code = 1, .output = "x"};
    if (argv[1] == "run") {
      downloads.push_back(call);
      return CommandResult{};
    }
    for (const auto &[name, listing] : listings) {
      if (call == absl::StrCat("gh api repos/o/r/actions/artifacts?name=", name,
                               "&per_page=100")) {
        return CommandResult{.output = listing};
      }
    }
    return CommandResult{.output = Listing({})};
  }
};

EarlierGroupsRequest Request() {
  return {
      .repository = "o/r", .run_id = "9", .group = kGroup, .directory = "/g"};
}

TEST(EarlierGroupsTest, TakesTheNewestRunOfEachGroup) {
  FakeGh gh;
  gh.listings = {
      {"mutation-group-1", Listing({Artifact({.run = "4"})})},
      {"mutation-group-3",
       Listing({Artifact({.run = "5", .created = "2026-12-01T00:00:00Z"}),
                Artifact({.run = "6", .created = "2026-12-08T00:00:00Z"}),
                Artifact({.run = "8", .created = "2026-12-02T00:00:00Z"})})}};
  ASSERT_OK_AND_ASSIGN(StepResult result, FetchEarlierGroups(Request(), gh));
  EXPECT_EQ(result.output, "previous_label=run 6 of 2026-12-08T00:00:00Z\n");
  EXPECT_THAT(
      gh.downloads,
      ElementsAre(
          "gh run download 4 --repo o/r --name mutation-group-1 --dir /g/1",
          "gh run download 6 --repo o/r --name mutation-group-3 --dir /g/3"));
  EXPECT_THAT(result.summary, HasSubstr("mutation-group-2: no earlier run\n"));
}

// Only main's own runs, the newest of which may be a fork's, an expired one or
// this very run's (a re-run uploaded it).
TEST(EarlierGroupsTest, PassesOverTheRunsThatDoNotServe) {
  constexpr std::string_view kLater = "2026-12-20T00:00:00Z";
  FakeGh gh;
  gh.listings = {
      {"mutation-group-3",
       Listing(
           {Artifact({.run = "2", .created = kLater, .expired = "true"}),
            Artifact({.run = "9", .created = kLater}),
            Artifact({.run = "3", .created = kLater, .branch = "\"other\""}),
            Artifact({.run = "4", .created = kLater, .head_repository = "8"}),
            Artifact({.run = "5",
                      .created = kLater,
                      .branch = "null",
                      .head_repository = "null"}),
            Artifact({.run = "7", .created = kLater, .branch = "null"}),
            Artifact({.run = "6"})})}};
  ASSERT_OK_AND_ASSIGN(StepResult result, FetchEarlierGroups(Request(), gh));
  EXPECT_EQ(result.output, "previous_label=run 6 of 2026-12-01T00:00:00Z\n");
  EXPECT_THAT(gh.downloads, ElementsAre(HasSubstr("download 6 ")));
}

TEST(EarlierGroupsTest, AFirstRunHasNoLabel) {
  FakeGh gh;
  gh.listings = {{"mutation-group-1", Listing({Artifact({.run = "4"})})}};
  EXPECT_THAT(FetchEarlierGroups(Request(), gh),
              IsOkAndHolds(Field(&StepResult::output, "previous_label=\n")));
}

// A failure is not "no earlier run".
TEST(EarlierGroupsTest, AFailureIsAnError) {
  for (std::string_view command : {"api", "run"}) {
    FakeGh gh;
    gh.listings = {{"mutation-group-1", Listing({Artifact({})})}};
    gh.failing = command;
    EXPECT_THAT(FetchEarlierGroups(Request(), gh),
                StatusIs(absl::StatusCode::kInternal, HasSubstr("exited 1: x")))
        << command;
  }
  // An artifact with each field that every artifact has taken out.
  std::string whole = Artifact({});
  std::vector<std::string> listings = {"", "{}"};
  for (std::string_view field :
       {R"("expired":false,)", R"("created_at":"2026-12-01T00:00:00Z",)",
        R"("id":1,)", R"("repository_id":7,)"}) {
    ASSERT_THAT(whole, HasSubstr(field));
    listings.push_back(Listing({absl::StrReplaceAll(whole, {{field, ""}})}));
  }
  for (const std::string &listing : listings) {
    FakeGh gh;
    gh.listings = {{"mutation-group-2", listing}};
    EXPECT_THAT(FetchEarlierGroups(Request(), gh), Not(IsOk())) << listing;
  }
  FakeGh none;
  none.missing = true;
  EXPECT_THAT(FetchEarlierGroups(Request(), none),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST(EarlierGroupsTest, RefusesARequestWithAnEmptyField) {
  FakeGh gh;
  for (std::string EarlierGroupsRequest::*field :
       {&EarlierGroupsRequest::repository, &EarlierGroupsRequest::run_id,
        &EarlierGroupsRequest::directory}) {
    EarlierGroupsRequest request = Request();
    (request.*field).clear();
    EXPECT_THAT(FetchEarlierGroups(request, gh),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
}

TEST(EarlierGroupsTest, RefusesAGroupThatIsNone) {
  constexpr int kPastTheLast = 8;
  FakeGh gh;
  EarlierGroupsRequest request = Request();
  for (int group : {0, kPastTheLast}) {
    request.group = group;
    EXPECT_THAT(FetchEarlierGroups(request, gh),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << group;
  }
}

TEST(WorkflowStepsMainTest, PlansFromTheFilesOfTheCaller) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("plan"));
  ASSERT_THAT(
      ScriptWriteFile(absl::StrCat(directory, "/mutants.json"), MutantArray(2)),
      IsOk());
  ASSERT_THAT(
      ScriptWriteFile(absl::StrCat(directory, "/problems.txt"), "a.cc: x\n"),
      IsOk());
  std::vector<std::pair<std::string, std::string>> environment = {
      {"BUILD_WORKING_DIRECTORY", directory}};
  ASSERT_OK_AND_ASSIGN(
      ScriptOutcome outcome,
      RunScript(
          ScriptPathFromEnv("WORKFLOW_STEPS"),
          {"plan-shards", "--mutants=mutants.json", "--problems=problems.txt",
           "--per_shard=1", "--summary_out=summary.md"},
          {.capture = ScriptCapture::kStdout, .environment = environment}));
  EXPECT_EQ(outcome.exit_code, 0);
  EXPECT_EQ(outcome.output, "shards=2\nshard_list=[1,2]\n");
  EXPECT_THAT(ScriptReadFile(absl::StrCat(directory, "/summary.md")),
              IsOkAndHolds(HasSubstr("Files left out: 1.\n")));
}

// With no summary file asked for, and paths of the program's own directory.
TEST(WorkflowStepsMainTest, PlansWithNoCallersDirectory) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("own"));
  for (std::string_view name : {"/mutants.json", "/problems.txt"}) {
    ASSERT_THAT(ScriptWriteFile(absl::StrCat(directory, name), "[]"), IsOk());
  }
  std::vector<std::pair<std::string, std::string>> environment = {
      {"BUILD_WORKING_DIRECTORY", ""}};
  auto plan = [&](std::string_view problems, std::string_view per_shard) {
    return RunScript(ScriptPathFromEnv("WORKFLOW_STEPS"),
                     {"plan-shards", "--mutants=mutants.json",
                      absl::StrCat("--problems=", problems),
                      absl::StrCat("--per_shard=", per_shard)},
                     {.directory = directory, .environment = environment});
  };
  ASSERT_OK_AND_ASSIGN(ScriptOutcome planned, plan("problems.txt", "1"));
  EXPECT_EQ(planned.exit_code, 0);
  EXPECT_THAT(planned.output, HasSubstr("shards=0\nshard_list=[]\n"));
  ASSERT_OK_AND_ASSIGN(ScriptOutcome unread, plan("nonesuch", "1"));
  EXPECT_EQ(unread.exit_code, 1);
  EXPECT_THAT(unread.output, HasSubstr("nonesuch"));
  ASSERT_OK_AND_ASSIGN(ScriptOutcome of_none, plan("problems.txt", "0"));
  EXPECT_EQ(of_none.exit_code, 1);
  EXPECT_THAT(of_none.output, HasSubstr("at least one mutant, not 0"));
}

// The program asks the gh of its PATH, here one that only fails.
TEST(WorkflowStepsMainTest, AsksGhForTheRepositorysArtifacts) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("path"));
  ASSERT_OK_AND_ASSIGN(ScriptOutcome linked,
                       RunScript("/bin/ln", {"-s", "/bin/false",
                                             absl::StrCat(directory, "/gh")}));
  ASSERT_EQ(linked.exit_code, 0) << linked.output;
  std::vector<std::pair<std::string, std::string>> environment = {
      {"PATH", directory},
      {"GITHUB_REPOSITORY", "o/r"},
      {"GITHUB_RUN_ID", "9"}};
  ASSERT_OK_AND_ASSIGN(
      ScriptOutcome outcome,
      RunScript(ScriptPathFromEnv("WORKFLOW_STEPS"),
                {"earlier-groups", "--group=1", "--groups_dir=groups"},
                {.environment = environment}));
  EXPECT_EQ(outcome.exit_code, 1);
  EXPECT_THAT(outcome.output,
              HasSubstr("gh api repos/o/r/actions/artifacts?name="
                        "mutation-group-1&per_page=100 exited 1"));
}

TEST(WorkflowStepsMainTest, AStepThatCannotBeDoneIsRed) {
  for (const std::vector<std::string> &arguments :
       std::vector<std::vector<std::string>>{
           {},
           {"nonesuch"},
           {"plan-shards", "--mutants=/nonesuch", "--per_shard=1"},
           {"earlier-groups", "--group=1"}}) {
    ASSERT_OK_AND_ASSIGN(
        ScriptOutcome outcome,
        RunScript(ScriptPathFromEnv("WORKFLOW_STEPS"), arguments));
    EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
    EXPECT_THAT(outcome.output, HasSubstr("workflow_steps: "));
  }
}

}  // namespace
}  // namespace dcfs
