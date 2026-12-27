// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which disk-cache artifact a job unpacks (tools/disk_cache_artifact.h) over
// canned answers of the API: only the newest unexpired artifact of a run of
// this repository, on main, of event push, schedule or workflow_dispatch and
// of ci.yml; a fork's pull request that uploads the same name, on a branch
// that is called main too, is passed over; a lookup that fails is an error.
// A run that was cancelled or failed serves as a passed one does; the first
// requested name with a usable artifact wins. A run of a release branch takes
// an artifact of its own branch before one of main, and no other run does.
#include "tools/disk_cache_artifact.h"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "weakens/command_runner.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Optional;

constexpr size_t kPathArgument = 2;
constexpr int kUnscripted = 2;
// The ids and run ids the tests give their artifacts, and the sizes they test.
constexpr int kFirst = 1;
constexpr int kSecond = 2;
constexpr int kThird = 3;
constexpr int kFirstRun = 101;
constexpr int kSecondRun = 102;
constexpr int kThirdRun = 103;
constexpr size_t kOneNote = 1;

std::string Artifact(int id, int run, std::string_view created,
                     bool expired = false) {
  return absl::StrCat(R"({"id":)", id, R"(,"expired":)",
                      expired ? "true" : "false", R"(,"created_at":")", created,
                      R"(","workflow_run":{"id":)", run, "}}");
}

std::string Listing(const std::vector<std::string> &artifacts) {
  return absl::StrCat(R"({"artifacts":[)", absl::StrJoin(artifacts, ","), "]}");
}

struct RunFields {
  std::string repository = "o/r";
  std::string branch = "main";
  std::string event = "schedule";
  std::string path = ".github/workflows/ci.yml";
};

std::string RunObject(const RunFields &f) {
  return absl::StrCat(R"({"head_repository":{"full_name":")", f.repository,
                      R"("},"head_branch":")", f.branch, R"(","event":")",
                      f.event, R"(","path":")", f.path, R"("})");
}

class Scripted : public CommandRunner {
 public:
  std::string listing;
  absl::flat_hash_map<std::string, std::string> runs;  // by `runs/ID`
  int gh_exit = 0;
  bool cannot_start = false;  // a runner that cannot start gh
  std::vector<std::string> asked;

  absl::StatusOr<CommandResult> Run(
      std::span<const std::string> argv) override {
    asked.push_back(absl::StrJoin(argv, " "));
    if (cannot_start) {
      return absl::Status(absl::StatusCode::kUnavailable, "no gh");
    }
    if (gh_exit != 0) {
      return CommandResult{.exit_code = gh_exit, .output = "gh failed"};
    }
    const std::string &path = argv[kPathArgument];
    if (absl::StrContains(path, "/actions/artifacts?")) {
      return CommandResult{.exit_code = 0, .output = listing};
    }
    std::string key = path.substr(path.rfind('/') + 1);
    auto found = runs.find(key);
    if (found == runs.end()) {
      return CommandResult{.exit_code = kUnscripted, .output = "unscripted"};
    }
    return CommandResult{.exit_code = 0, .output = found->second};
  }
};

DiskArtifactRequest Request() {
  return {.repository = "o/r", .names = {"bazel-disk-x"}};
}

TEST(DiskArtifactTest, TheNewestTrustedArtifactIsTaken) {
  Scripted runner;
  runner.listing =
      Listing({Artifact(kFirst, kFirstRun, "2026-12-01T00:00:00Z"),
               Artifact(kSecond, kSecondRun, "2026-12-03T00:00:00Z"),
               Artifact(kThird, kThirdRun, "2026-12-02T00:00:00Z")});
  for (std::string_view run : {"101", "102", "103"}) {
    runner.runs[std::string(run)] = RunObject({});
  }
  absl::StatusOr<DiskArtifactChoice> choice =
      ChooseDiskArtifact(Request(), runner);
  ASSERT_TRUE(choice.ok());
  EXPECT_THAT(choice->taken,
              Optional(AllOf(Field(&DiskArtifact::id, "2"),
                             Field(&DiskArtifact::run_id, "102"))));
}

TEST(DiskArtifactTest, ExpiredIsNotTaken) {
  Scripted runner;
  runner.listing =
      Listing({Artifact(kFirst, kFirstRun, "2026-12-03T00:00:00Z", true)});
  absl::StatusOr<DiskArtifactChoice> choice =
      ChooseDiskArtifact(Request(), runner);
  ASSERT_TRUE(choice.ok());
  EXPECT_FALSE(choice->taken.has_value());
}

// Each field of the run that makes it untrusted, with the newest artifact
// untrusted and an older trusted one: the older is taken, the newest noted.
TEST(DiskArtifactTest, ARunThatIsNotTrustedIsPassedOver) {
  std::vector<RunFields> bad = {
      {.repository = "fork/r"},  // a pull request of a fork, branch `main`
      {.branch = "feature"},
      {.event = "pull_request"},
      {.event = "pull_request_target"},
      {.event = "workflow_run"},
      {.path = ".github/workflows/mutation.yml"},
      {.repository = ""}};
  for (const RunFields &fields : bad) {
    Scripted runner;
    runner.listing =
        Listing({Artifact(kFirst, kFirstRun, "2026-12-01T00:00:00Z"),
                 Artifact(kSecond, kSecondRun, "2026-12-03T00:00:00Z")});
    runner.runs["101"] = RunObject({.event = "push"});
    runner.runs["102"] = RunObject(fields);
    absl::StatusOr<DiskArtifactChoice> choice =
        ChooseDiskArtifact(Request(), runner);
    ASSERT_TRUE(choice.ok());
    EXPECT_THAT(choice->taken, Optional(Field(&DiskArtifact::id, "1")))
        << RunObject(fields);
    ASSERT_EQ(choice->notes.size(), kOneNote);
    EXPECT_THAT(choice->notes[0], HasSubstr("artifact 2 skipped"));
  }
}

TEST(DiskArtifactTest, EveryAllowedEventAndPathSpellingIsTaken) {
  for (std::string_view event : {"push", "schedule", "workflow_dispatch"}) {
    for (std::string_view path : {".github/workflows/ci.yml",
                                  ".github/workflows/ci.yml@refs/heads/main"}) {
      Scripted runner;
      runner.listing =
          Listing({Artifact(kFirst, kFirstRun, "2026-12-01T00:00:00Z")});
      runner.runs["101"] =
          RunObject({.event = std::string(event), .path = std::string(path)});
      absl::StatusOr<DiskArtifactChoice> choice =
          ChooseDiskArtifact(Request(), runner);
      ASSERT_TRUE(choice.ok());
      EXPECT_TRUE(choice->taken.has_value()) << event << " " << path;
    }
  }
}

// A release differs from main in files that most tests read (dcfs/version.h),
// so main's results serve few of its tests, and its own last run nearly all.
TEST(DiskArtifactTest, AReleaseBranchTakesItsOwnBeforeANewerOneOfMain) {
  Scripted runner;
  runner.listing =
      Listing({Artifact(kFirst, kFirstRun, "2026-12-01T00:00:00Z"),
               Artifact(kSecond, kSecondRun, "2026-12-03T00:00:00Z"),
               Artifact(kThird, kThirdRun, "2026-12-02T00:00:00Z")});
  runner.runs["101"] = RunObject({.branch = "release-0.5.0", .event = "push"});
  runner.runs["102"] = RunObject({.event = "push"});
  runner.runs["103"] =
      RunObject({.branch = "release-0.5.0",
                 .event = "workflow_dispatch",
                 .path = ".github/workflows/ci.yml@refs/heads/release-0.5.0"});
  DiskArtifactRequest request = Request();
  request.ref = "refs/heads/release-0.5.0";
  absl::StatusOr<DiskArtifactChoice> choice =
      ChooseDiskArtifact(request, runner);
  ASSERT_TRUE(choice.ok());
  EXPECT_THAT(choice->taken, Optional(Field(&DiskArtifact::id, "3")));
}

TEST(DiskArtifactTest, AReleaseBranchWithNoneOfItsOwnTakesMainsNewest) {
  Scripted runner;
  runner.listing =
      Listing({Artifact(kFirst, kFirstRun, "2026-12-02T00:00:00Z"),
               Artifact(kSecond, kSecondRun, "2026-12-03T00:00:00Z"),
               Artifact(kThird, kThirdRun, "2026-12-01T00:00:00Z")});
  runner.runs["101"] = RunObject({.event = "push"});
  runner.runs["102"] = RunObject({.branch = "release-0.4.0", .event = "push"});
  runner.runs["103"] = RunObject({.event = "push"});
  DiskArtifactRequest request = Request();
  request.ref = "refs/heads/release-0.5.0";
  absl::StatusOr<DiskArtifactChoice> choice =
      ChooseDiskArtifact(request, runner);
  ASSERT_TRUE(choice.ok());
  EXPECT_THAT(choice->taken, Optional(Field(&DiskArtifact::id, "1")));
}

// A fork's or another event's run is no more trusted for its branch's name.
TEST(DiskArtifactTest, AReleaseBranchsOwnRunIsHeldToTheOtherRules) {
  std::vector<RunFields> bad = {
      {.repository = "fork/r", .branch = "release-0.5.0"},
      {.branch = "release-0.5.0", .event = "pull_request"},
      {.branch = "release-0.5.0", .path = ".github/workflows/mutation.yml"},
      {.branch = "release-0.5.0",
       .path = ".github/workflows/ci.yml@refs/heads/release-0.4.0"}};
  for (const RunFields &fields : bad) {
    Scripted runner;
    runner.listing =
        Listing({Artifact(kFirst, kFirstRun, "2026-12-01T00:00:00Z")});
    runner.runs["101"] = RunObject(fields);
    DiskArtifactRequest request = Request();
    request.ref = "refs/heads/release-0.5.0";
    absl::StatusOr<DiskArtifactChoice> choice =
        ChooseDiskArtifact(request, runner);
    ASSERT_TRUE(choice.ok());
    EXPECT_FALSE(choice->taken.has_value()) << RunObject(fields);
  }
}

TEST(DiskArtifactTest, NoOtherRefTakesAnArtifactOfItsBranch) {
  for (std::string_view ref :
       {"refs/heads/main", "refs/heads/claude/x", "refs/heads/release-",
        "refs/tags/release-0.5.0", "refs/pull/52/merge", "release-0.5.0", ""}) {
    Scripted runner;
    runner.listing =
        Listing({Artifact(kFirst, kFirstRun, "2026-12-01T00:00:00Z")});
    for (std::string_view branch :
         {"release-0.5.0", "claude/x", "release-", "52/merge"}) {
      runner.runs["101"] =
          RunObject({.branch = std::string(branch), .event = "push"});
      DiskArtifactRequest request = Request();
      request.ref = ref;
      absl::StatusOr<DiskArtifactChoice> choice =
          ChooseDiskArtifact(request, runner);
      ASSERT_TRUE(choice.ok());
      EXPECT_FALSE(choice->taken.has_value()) << ref << " " << branch;
    }
  }
}

TEST(DiskArtifactTest, ANullHeadRepositoryIsNotTrusted) {
  Scripted runner;
  runner.listing =
      Listing({Artifact(kFirst, kFirstRun, "2026-12-01T00:00:00Z")});
  runner.runs["101"] =
      R"({"head_repository":null,"head_branch":"main","event":"push",)"
      R"("path":".github/workflows/ci.yml"})";
  absl::StatusOr<DiskArtifactChoice> choice =
      ChooseDiskArtifact(Request(), runner);
  ASSERT_TRUE(choice.ok());
  EXPECT_FALSE(choice->taken.has_value());
}

TEST(DiskArtifactTest, ALookupThatFailsIsAnError) {
  Scripted runner;
  runner.gh_exit = 1;
  EXPECT_THAT(ChooseDiskArtifact(Request(), runner),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("gh failed")));
  Scripted unscripted;
  unscripted.listing =
      Listing({Artifact(kFirst, kFirstRun, "2026-12-01T00:00:00Z")});
  EXPECT_THAT(ChooseDiskArtifact(Request(), unscripted),
              StatusIs(absl::StatusCode::kInternal));
  Scripted garbage;
  garbage.listing = "not json";
  EXPECT_THAT(ChooseDiskArtifact(Request(), garbage),
              StatusIs(absl::StatusCode::kInternal));
}

TEST(DiskArtifactTest, ANameThatIsNotPlainIsRefusedBeforeAnythingRuns) {
  Scripted runner;
  for (std::string_view name : {"", "a b", "a&b", "a/../b", "a?b"}) {
    DiskArtifactRequest request = {
        .repository = "o/r", .names = {"bazel-disk-x", std::string(name)}};
    EXPECT_THAT(ChooseDiskArtifact(request, runner),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
  EXPECT_THAT(runner.asked, IsEmpty());
}

TEST(DiskArtifactTest, TheRepositoryAndNameAreInTheListingRequest) {
  Scripted runner;
  runner.listing = Listing({});
  ASSERT_TRUE(ChooseDiskArtifact(Request(), runner).ok());
  EXPECT_THAT(runner.asked,
              ElementsAre("gh api "
                          "repos/o/r/actions/artifacts?name=bazel-disk-x&"
                          "per_page=30"));
}

TEST(DiskArtifactTest, AnEmptyRepositoryIsRefused) {
  Scripted runner;
  DiskArtifactRequest request = {.repository = "", .names = {"bazel-disk-x"}};
  EXPECT_THAT(ChooseDiskArtifact(request, runner),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(runner.asked, IsEmpty());
}

TEST(DiskArtifactTest, NoNameIsRefusedBeforeAnythingRuns) {
  Scripted runner;
  DiskArtifactRequest request = {.repository = "o/r", .names = {}};
  EXPECT_THAT(ChooseDiskArtifact(request, runner),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(runner.asked, IsEmpty());
}

// A run's conclusion is not asked: a cancelled or timed-out job uploads what
// it has, and the next run starts from it.
TEST(DiskArtifactTest, ACancelledOrFailedRunServes) {
  for (std::string_view conclusion :
       {"cancelled", "failure", "timed_out", "success", "null"}) {
    Scripted runner;
    runner.listing =
        Listing({Artifact(kFirst, kFirstRun, "2026-12-01T00:00:00Z")});
    std::string object = RunObject({.event = "push"});
    object.pop_back();
    absl::StrAppend(
        &object, R"(,"status":"completed","conclusion":)",
        conclusion == "null" ? "null" : absl::StrCat("\"", conclusion, "\""),
        "}");
    runner.runs["101"] = object;
    absl::StatusOr<DiskArtifactChoice> choice =
        ChooseDiskArtifact(Request(), runner);
    ASSERT_TRUE(choice.ok());
    EXPECT_THAT(choice->taken, Optional(Field(&DiskArtifact::id, "1")))
        << conclusion;
  }
}

// The names are in order of preference, not of age: the job's own artifact is
// taken though the family's is newer, and the family's when the job has none.
TEST(DiskArtifactTest, TheFirstNameWithAnArtifactWins) {
  Scripted runner;
  runner.listing =
      Listing({Artifact(kFirst, kFirstRun, "2026-12-01T00:00:00Z")});
  runner.runs["101"] = RunObject({.event = "push"});
  DiskArtifactRequest request = {.repository = "o/r",
                                 .names = {"bazel-disk-a", "bazel-disk-b"}};
  absl::StatusOr<DiskArtifactChoice> choice =
      ChooseDiskArtifact(request, runner);
  ASSERT_TRUE(choice.ok());
  EXPECT_THAT(choice->taken,
              Optional(Field(&DiskArtifact::name, "bazel-disk-a")));
  EXPECT_THAT(runner.asked,
              ElementsAre("gh api repos/o/r/actions/artifacts?name="
                          "bazel-disk-a&per_page=30",
                          "gh api repos/o/r/actions/runs/101"));
}

TEST(DiskArtifactTest, TheNextNameIsTriedWhenNoneIsUsable) {
  Scripted runner;
  runner.listing =
      Listing({Artifact(kFirst, kFirstRun, "2026-12-03T00:00:00Z", true)});
  DiskArtifactRequest request = {.repository = "o/r",
                                 .names = {"bazel-disk-a", "bazel-disk-b"}};
  absl::StatusOr<DiskArtifactChoice> choice =
      ChooseDiskArtifact(request, runner);
  ASSERT_TRUE(choice.ok());
  EXPECT_FALSE(choice->taken.has_value());
  EXPECT_THAT(runner.asked,
              ElementsAre("gh api repos/o/r/actions/artifacts?name="
                          "bazel-disk-a&per_page=30",
                          "gh api repos/o/r/actions/artifacts?name="
                          "bazel-disk-b&per_page=30"));
}

TEST(DiskArtifactTest, TheOutputLinesAreAllTheActionReads) {
  EXPECT_EQ(GithubOutput(
                DiskArtifact{.id = "7", .run_id = "9", .name = "bazel-disk-x"}),
            "artifact-id=7\nrun-id=9\nname=bazel-disk-x\n");
}

TEST(DiskArtifactTest, ARunnerThatCannotStartGhIsAnError) {
  Scripted runner;
  runner.cannot_start = true;
  EXPECT_THAT(ChooseDiskArtifact(Request(), runner),
              StatusIs(absl::StatusCode::kUnavailable));
}

TEST(DiskArtifactTest, AListingWithoutArtifactsIsAnError) {
  Scripted runner;
  runner.listing = "{}";
  EXPECT_THAT(ChooseDiskArtifact(Request(), runner),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("did not list")));
}

TEST(DiskArtifactTest, AnArtifactWithoutAFieldIsAnError) {
  for (std::string_view artifact :
       {R"({"expired":false,"created_at":"t","workflow_run":{"id":1}})",
        R"({"id":1,"created_at":"t","workflow_run":{"id":1}})",
        R"({"id":1,"expired":false,"workflow_run":{"id":1}})",
        R"({"id":1,"expired":false,"created_at":"t","workflow_run":{}})"}) {
    Scripted runner;
    runner.listing = Listing({std::string(artifact)});
    EXPECT_THAT(ChooseDiskArtifact(Request(), runner),
                StatusIs(absl::StatusCode::kInternal, HasSubstr("no expired")))
        << artifact;
  }
}

TEST(DiskArtifactTest, ARunAnswerThatIsNotJsonIsAnError) {
  Scripted runner;
  runner.listing =
      Listing({Artifact(kFirst, kFirstRun, "2026-12-01T00:00:00Z")});
  runner.runs["101"] = "not json";
  EXPECT_THAT(ChooseDiskArtifact(Request(), runner),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("runs API")));
}

TEST(DiskArtifactTest, AnUnderscoreIsPartOfAPlainName) {
  Scripted runner;
  runner.listing = Listing({});
  DiskArtifactRequest request = {.repository = "o/r",
                                 .names = {"bazel_disk_x"}};
  EXPECT_TRUE(ChooseDiskArtifact(request, runner).ok());
}

}  // namespace
}  // namespace dcfs
