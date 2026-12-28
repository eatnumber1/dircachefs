// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The last judged commit (tools/last_judged.h) over canned answers of the
// artifacts API and of git: a cancelled run between two green ones is inside
// the next range, a red one stays in it until a green one, the pages of the
// API are followed, a head the checkout has not is skipped, and a lookup that
// fails is an error, never a shorter range.
#include "tools/last_judged.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "weakens/command_runner.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

constexpr char kHead[] = "headhead";
// What a run that cannot answer exits with, and the width of `page=`.
constexpr int kUnscripted = 2;
constexpr size_t kPageKeyLength = 5;
// git merge-base --is-ancestor's answers, the API's page size, and an exit
// code git does not use for it.
constexpr int kYes = 0;
constexpr int kNo = 1;
constexpr int kSurprise = 3;
constexpr int kPageSize = 100;
// Where the API path and the ancestor's id sit in the two commands' argv.
constexpr size_t kPathArgument = 2;
constexpr size_t kAncestorArgument = 5;

// One artifact of the API's answer.
std::string Artifact(std::string_view sha, std::string_view branch = "main",
                     bool expired = false) {
  return absl::StrCat(R"({"expired":)", expired ? "true" : "false",
                      R"(,"workflow_run":{"head_branch":")", branch,
                      R"(","head_sha":")", sha, R"("}})");
}

std::string PageOf(const std::vector<std::string> &artifacts) {
  return absl::StrCat(R"({"total_count":)", artifacts.size(),
                      R"(,"artifacts":[)", absl::StrJoin(artifacts, ","), "]}");
}

// One move of the branch, as the activity API gives it.
struct Submit {
  std::string before;
  std::string after;
};

// Answers `gh api` by page number and `git merge-base --is-ancestor SHA HEAD`
// by a table of exit codes (0 an ancestor, 1 not, 128 unknown to the checkout).
class Scripted : public CommandRunner {
 public:
  std::vector<std::string> pages;
  std::string moves;  // the activity API's answer
  absl::flat_hash_map<std::string, int> git_exit;
  int gh_exit = 0;
  std::string gh_output;  // what a failing gh prints
  std::vector<std::string> asked;
  std::string missing;  // a program that is not there

  absl::StatusOr<CommandResult> Run(
      std::span<const std::string> argv) override {
    asked.push_back(absl::StrJoin(argv, " "));
    if (argv[0] == missing) {
      return absl::NotFoundError(absl::StrCat("no program ", missing));
    }
    if (argv[0] == "gh") return Gh(argv[kPathArgument]);
    auto found = git_exit.find(argv[kAncestorArgument]);
    if (found == git_exit.end()) {
      return CommandResult{.exit_code = kUnscripted, .output = "unscripted"};
    }
    return CommandResult{.exit_code = found->second, .output = ""};
  }

 private:
  CommandResult Gh(const std::string &path) {
    if (gh_exit != 0) {
      return CommandResult{.exit_code = gh_exit, .output = gh_output};
    }
    if (absl::StrContains(path, "/activity?")) {
      return CommandResult{.exit_code = 0, .output = moves};
    }
    size_t at = path.rfind("page=");
    size_t page = 0;
    if (!absl::SimpleAtoi(std::string_view(path).substr(at + kPageKeyLength),
                          &page)) {
      return CommandResult{.exit_code = kUnscripted, .output = "no page"};
    }
    if (page > pages.size()) {
      return CommandResult{.exit_code = 0, .output = PageOf({})};
    }
    return CommandResult{.exit_code = 0, .output = pages[page - 1]};
  }
};

LastJudgedRequest Request() {
  return {.repository = "o/r",
          .branch = "main",
          .marker = "judged",
          .head = kHead,
          .fallback = "",
          .workspace = "/w"};
}

TEST(LastJudged, TheNewestRunThatPassedIsTheBase) {
  Scripted runner;
  runner.pages = {PageOf({Artifact("g3"), Artifact("g1")})};
  runner.git_exit = {{"g3", kYes}, {"g1", kYes}};
  absl::StatusOr<LastJudged> found = FindLastJudged(Request(), runner);
  ASSERT_TRUE(found.ok()) << found.status();
  EXPECT_EQ(found->base, "g3");
  EXPECT_THAT(found->how, HasSubstr("newest run of main that passed judged"));
}

// green g1, cancelled c2, green g3, red r4, head: no marker for c2 or r4, so
// the range of the head starts at g3 and holds r4; the range of g3's own run
// (head g3) started at g1 and held c2.
TEST(LastJudged, ACancelledRunBetweenTwoGreenOnesIsInsideTheNextRange) {
  Scripted runner;
  runner.pages = {PageOf({Artifact("g1")})};
  runner.git_exit = {{"g1", kYes}};
  absl::StatusOr<LastJudged> found = FindLastJudged(Request(), runner);
  ASSERT_TRUE(found.ok()) << found.status();
  EXPECT_EQ(found->base, "g1");
}

TEST(LastJudged, ARedRunStaysInTheRangeUntilAGreenOneJudgesPastIt) {
  Scripted before;  // the red r2 left no marker: its range is still open
  before.pages = {PageOf({Artifact("g1")})};
  before.git_exit = {{"g1", kYes}};
  EXPECT_EQ(FindLastJudged(Request(), before)->base, "g1");
  Scripted after;  // g3 passed, and judged r2 with it
  after.pages = {PageOf({Artifact("g3"), Artifact("g1")})};
  after.git_exit = {{"g3", kYes}, {"g1", kYes}};
  EXPECT_EQ(FindLastJudged(Request(), after)->base, "g3");
}

TEST(LastJudged, OtherBranchesAndExpiredMarkersDoNotCount) {
  Scripted runner;
  runner.pages = {PageOf({Artifact("pr", "feature"),
                          Artifact("old", "main", true), Artifact("g1")})};
  runner.git_exit = {{"pr", kYes}, {"old", kYes}, {"g1", kYes}};
  EXPECT_EQ(FindLastJudged(Request(), runner)->base, "g1");
  for (const std::string &line : runner.asked) {
    EXPECT_THAT(line, Not(HasSubstr("merge-base --is-ancestor pr")));
    EXPECT_THAT(line, Not(HasSubstr("merge-base --is-ancestor old")));
  }
}

TEST(LastJudged, ARebasedOrUnknownHeadIsSkippedForTheNextOlderRun) {
  Scripted runner;
  runner.pages = {
      PageOf({Artifact("gone"), Artifact("rebased"), Artifact("g1")})};
  runner.git_exit = {{"gone", kGitFatal}, {"rebased", kNo}, {"g1", kYes}};
  EXPECT_EQ(FindLastJudged(Request(), runner)->base, "g1");
}

TEST(LastJudged, ThePagesAreFollowedUntilOneIsShort) {
  std::vector<std::string> full;
  full.reserve(kPageSize);
  for (int i = 0; i < kPageSize; ++i) {
    full.push_back(Artifact(absl::StrCat("x", i)));
  }
  Scripted runner;
  runner.pages = {PageOf(full), PageOf({Artifact("g1")})};
  for (int i = 0; i < kPageSize; ++i) {
    runner.git_exit[absl::StrCat("x", i)] = kNo;
  }
  runner.git_exit["g1"] = kYes;
  absl::StatusOr<LastJudged> found = FindLastJudged(Request(), runner);
  ASSERT_TRUE(found.ok()) << found.status();
  EXPECT_EQ(found->base, "g1");
  EXPECT_THAT(runner.asked.back(), HasSubstr("merge-base"));
}

TEST(LastJudged, NoRunAtAllIsTheFallbackAndNeverTheLastPush) {
  Scripted runner;
  runner.pages = {PageOf({})};
  runner.git_exit = {{"start", kYes}};
  LastJudgedRequest request = Request();
  request.fallback = "start";
  absl::StatusOr<LastJudged> found = FindLastJudged(request, runner);
  ASSERT_TRUE(found.ok()) << found.status();
  EXPECT_EQ(found->base, "start");
  EXPECT_THAT(found->how, HasSubstr("oldest unjudged point"));
}

TEST(LastJudged, NoRunAndNoUsableFallbackIsAnError) {
  Scripted runner;
  runner.pages = {PageOf({})};
  EXPECT_THAT(FindLastJudged(Request(), runner),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr("no fallback")));
  runner.git_exit = {{"start", kNo}};
  LastJudgedRequest request = Request();
  request.fallback = "start";
  EXPECT_THAT(
      FindLastJudged(request, runner),
      StatusIs(absl::StatusCode::kNotFound, HasSubstr("not an ancestor")));
}

TEST(LastJudged, ALookupThatFailsIsAnErrorNotAShorterRange) {
  Scripted gh;
  gh.gh_exit = 1;
  gh.gh_output = "HTTP 403";
  EXPECT_THAT(FindLastJudged(Request(), gh),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("HTTP 403")));
  Scripted bad_json;
  bad_json.pages = {"<html>"};
  EXPECT_THAT(FindLastJudged(Request(), bad_json),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("JSON")));
  Scripted no_list;
  no_list.pages = {"{}"};
  EXPECT_THAT(
      FindLastJudged(Request(), no_list),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("no `artifacts`")));
  Scripted git;
  git.pages = {PageOf({Artifact("g1")})};
  git.git_exit = {{"g1", kSurprise}};
  EXPECT_THAT(FindLastJudged(Request(), git),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exited 3")));
}

// An answer whose artifact lacks what the lookup reads is no answer: skipping
// the artifact would give an older base, or the fallback, for a changed API.
TEST(LastJudged, AnArtifactWithoutItsRunIsAnError) {
  for (std::string_view artifact :
       {R"({"workflow_run":{"head_branch":"main","head_sha":"g1"}})",
        R"({"expired":false,"workflow_run":{"head_sha":"g1"}})",
        R"({"expired":false,"workflow_run":{"head_branch":"main"}})"}) {
    Scripted runner;
    runner.pages = {PageOf({std::string(artifact)})};
    runner.git_exit = {{"g1", kYes}};
    EXPECT_THAT(FindLastJudged(Request(), runner),
                StatusIs(absl::StatusCode::kInternal, HasSubstr("head_sha")))
        << artifact;
  }
}

TEST(LastJudged, AProgramThatDoesNotStartIsAnError) {
  Scripted runner;
  runner.pages = {PageOf({Artifact("g1")})};
  runner.git_exit = {{"g1", kYes}};
  for (std::string_view program : {"gh", "git"}) {
    runner.missing = program;
    EXPECT_THAT(FindLastJudged(Request(), runner),
                StatusIs(absl::StatusCode::kNotFound, HasSubstr(program)));
  }
}

TEST(LastJudged, AFallbackGitCannotJudgeIsAnError) {
  Scripted runner;
  runner.git_exit = {{"start", kSurprise}};
  LastJudgedRequest request = Request();
  request.fallback = "start";
  EXPECT_THAT(FindLastJudged(request, runner),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exited 3")));
}

std::string MovesOf(const std::vector<Submit> &moves) {
  return absl::StrCat(
      "[",
      absl::StrJoin(moves, ",",
                    [](std::string *absl_nonnull out, const Submit &move) {
                      absl::StrAppend(out, R"({"before":")", move.before,
                                      R"(","after":")", move.after, R"("})");
                    }),
      "]");
}

TEST(SubmitsTest, AreTheMovesOfTheBranchAndNotItsCommits) {
  Scripted runner;
  runner.moves = MovesOf({{.before = "headhead", .after = "later"},
                          {.before = "b", .after = kHead},
                          {.before = "a", .after = "b"},
                          {.before = "base", .after = "a"},
                          {.before = "old", .after = "base"}});
  Submits submits = SubmitsSince(Request(), "base", runner);
  EXPECT_THAT(submits.tips, ElementsAre("a", "b", kHead));
  EXPECT_THAT(runner.asked,
              ElementsAre("gh api repos/o/r/activity?ref=refs/heads/main"
                          "&per_page=100"));
}

TEST(SubmitsTest, ARecordThatDoesNotReachTheBaseIsOneRange) {
  for (const std::string &moves : {
           MovesOf({}),
           // The head's own move is not there yet.
           MovesOf({{.before = "base", .after = "a"}}),
           // The move from a to b is missing.
           MovesOf({{.before = "b", .after = kHead},
                    {.before = "base", .after = "a"}}),
           // The base is further back than the record goes.
           MovesOf({{.before = "b", .after = kHead},
                    {.before = "a", .after = "b"}}),
       }) {
    Scripted runner;
    runner.moves = moves;
    Submits submits = SubmitsSince(Request(), "base", runner);
    EXPECT_THAT(submits.tips, ElementsAre(kHead)) << moves;
    EXPECT_THAT(submits.how, HasSubstr("has a gap")) << moves;
  }
}

TEST(SubmitsTest, ARecordThatCannotBeReadIsOneRange) {
  for (std::string_view moves : {"<html>", "{}", R"([{"after":"headhead"}])",
                                 R"([{"before":"base"}])"}) {
    Scripted runner;
    runner.moves = moves;
    Submits submits = SubmitsSince(Request(), "base", runner);
    EXPECT_THAT(submits.tips, ElementsAre(kHead)) << moves;
    EXPECT_THAT(submits.how, HasSubstr("are not known")) << moves;
  }
  Scripted refused;
  refused.gh_exit = 1;
  refused.gh_output = "HTTP 403";
  EXPECT_THAT(SubmitsSince(Request(), "base", refused).how,
              HasSubstr("HTTP 403"));
  Scripted gone;
  gone.missing = "gh";
  EXPECT_THAT(SubmitsSince(Request(), "base", gone).tips, ElementsAre(kHead));
}

TEST(LastJudged, ARequestMissingAPartIsRefused) {
  for (std::string LastJudgedRequest::*part :
       {&LastJudgedRequest::repository, &LastJudgedRequest::branch,
        &LastJudgedRequest::marker, &LastJudgedRequest::head}) {
    Scripted runner;
    LastJudgedRequest request = Request();
    (request.*part).clear();
    EXPECT_THAT(FindLastJudged(request, runner),
                StatusIs(absl::StatusCode::kInvalidArgument));
    EXPECT_THAT(runner.asked, IsEmpty());
  }
}

}  // namespace
}  // namespace dcfs
