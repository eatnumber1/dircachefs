// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/sbom/osv_inputs.h"

#include <bits/time.h>

#include <ctime>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/civil_time.h"
#include "absl/time/time.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/sbom/pins.h"
#include "tools/sbom/sbom.h"
#include "tools/script_test.h"
#include "tools/test_environment.h"
#include "weakens/command_runner.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr std::string_view kCommit = "1111111111111111111111111111111111111111";
constexpr std::string_view kOther = "2222222222222222222222222222222222222222";

// The problems of one ignore that holds `lines`.
absl::StatusOr<std::vector<std::string>> Problems(std::string_view lines) {
  constexpr absl::CivilDay kToday(2026, 10, 6);
  return IgnoreProblems(
      absl::StrCat("# a comment\n[[IgnoredVulns]]\nid = \"CVE-1\"\n", lines),
      kToday);
}

TEST(IgnoreProblemsTest, AnIgnoreNeedsAReasonAndADateThatHasNotPassed) {
  EXPECT_THAT(Problems("ignoreUntil = 2026-12-01\nreason = \"no fix\"\n"),
              IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(Problems("ignoreUntil = 2026-10-06\nreason = \"today\"\n"),
              IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(Problems("ignoreUntil = 2026-10-05\nreason = \"r\"\n"),
              IsOkAndHolds(ElementsAre("CVE-1: ignore expired on 2026-10-05")));
  EXPECT_THAT(Problems(""), IsOkAndHolds(ElementsAre(
                                "CVE-1: ignore has no reason",
                                "CVE-1: ignore has no ignoreUntil (expiry) "
                                "date")));
  EXPECT_THAT(Problems("ignoreUntil = 2027-01-01\nreason = \"  \"\n"),
              IsOkAndHolds(ElementsAre("CVE-1: ignore has no reason")));
}

TEST(IgnoreProblemsTest, AnIgnoreWithoutAnIdIsNamedSo) {
  EXPECT_THAT(IgnoreProblems("[[IgnoredVulns]]\nignoreUntil = 2027-01-01\n",
                             absl::CivilDay(2026, 10, 6)),
              IsOkAndHolds(ElementsAre("<no id>: ignore has no reason")));
}

TEST(IgnoreProblemsTest, WhatIsNoDateIsAnError) {
  EXPECT_THAT(Problems("ignoreUntil = \"soon\"\nreason = \"r\"\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(IgnoreProblemsTest, TheTreesConfigIsClean) {
  ASSERT_OK_AND_ASSIGN(std::string config,
                       ReadFileToString(RequiredVariable("CONFIG")));
  ASSERT_OK_AND_ASSIGN(struct timespec now,
                       syscalls::clock_gettime(CLOCK_REALTIME));
  absl::CivilDay today =
      absl::ToCivilDay(absl::TimeFromTimespec(now), absl::UTCTimeZone());
  EXPECT_THAT(IgnoreProblems(config, today), IsOkAndHolds(IsEmpty()));
}

// Gives one answer for every program, and keeps what it was asked.
class CannedRunner : public CommandRunner {
 public:
  explicit CannedRunner(absl::StatusOr<CommandResult> answer)
      : answer_(std::move(answer)) {}

  absl::StatusOr<CommandResult> Run(
      std::span<const std::string> argv) override {
    asked_.assign(argv.begin(), argv.end());
    return answer_;
  }

  const std::vector<std::string> &asked() const { return asked_; }

 private:
  absl::StatusOr<CommandResult> answer_;
  std::vector<std::string> asked_;
};

ShippedPin Pin() {
  return {.name = "mod",
          .version = "1",
          .repo = "https://r",
          .tag = "v1",
          .commit = std::string(kCommit),
          .osv = "records"};
}

absl::StatusOr<std::vector<std::string>> ProblemsOf(std::string output) {
  CannedRunner runner(
      CommandResult{.exit_code = 0, .output = std::move(output)});
  return TagProblems(runner, {{"mod", Pin()}});
}

TEST(TagProblemsTest, TheTagIsAtThePinnedCommit) {
  EXPECT_THAT(ProblemsOf(absl::StrCat(kCommit, "\trefs/tags/v1\n")),
              IsOkAndHolds(IsEmpty()));
  // An annotated tag: its own object first, then its commit.
  EXPECT_THAT(ProblemsOf(absl::StrCat("warning: something\n", kOther,
                                      "\trefs/tags/v1\n", kCommit,
                                      "\trefs/tags/v1^{}\n")),
              IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(
      ProblemsOf(absl::StrCat(kOther, "\trefs/tags/v1\n")),
      IsOkAndHolds(ElementsAre(absl::StrCat("mod: tag v1 moved: upstream ",
                                            kOther, ", pins.json ", kCommit))));
  EXPECT_THAT(ProblemsOf(absl::StrCat(kCommit, "\trefs/tags/v10\n")),
              IsOkAndHolds(ElementsAre("mod: tag v1 not found in https://r")));
}

TEST(TagProblemsTest, APinWithoutATagIsNotAskedFor) {
  CannedRunner runner(absl::NotFoundError("asked"));
  ShippedPin pin = Pin();
  pin.tag = "";
  EXPECT_THAT(TagProblems(runner, {{"mod", pin}}), IsOkAndHolds(IsEmpty()));
}

TEST(TagProblemsTest, GitIsAskedForTheTagAndItsCommit) {
  constexpr int kFatal = 128;
  CannedRunner runner(
      CommandResult{.exit_code = kFatal, .output = "no network"});
  EXPECT_THAT(
      TagProblems(runner, {{"mod", Pin()}}),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 128\nno network")));
  EXPECT_THAT(runner.asked(), ElementsAre("git", "ls-remote", "https://r",
                                          "refs/tags/v1", "refs/tags/v1^{}"));
}

TEST(TagProblemsTest, AGitThatDoesNotStartIsAnError) {
  CannedRunner runner(absl::NotFoundError("no git"));
  EXPECT_THAT(TagProblems(runner, {{"mod", Pin()}}),
              StatusIs(absl::StatusCode::kNotFound));
}

SbomComponent Component(std::string_view name, std::string_view purl,
                        std::string_view commit) {
  return {.name = std::string(name),
          .version = "1",
          .purl = std::string(purl),
          .repository = "https://r",
          .properties = {{"dcfs:commit", std::string(commit)}}};
}

TEST(WriteGitRootsTest, OneForEachComponentThatIsNoDebianPackage) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("git_roots"));
  std::string out = absl::StrCat(directory, "/roots");
  Sbom sbom{.name = "n",
            .components = {Component("a", "pkg:github/x/a@1", kCommit),
                           Component("d", "pkg:deb/debian/d@1", ""),
                           Component("b", "pkg:github/x/b@1", kOther)}};
  EXPECT_THAT(WriteGitRoots(sbom, out), IsOkAndHolds(ElementsAre("a", "b")));
  EXPECT_THAT(ListDirectory(out), IsOkAndHolds(ElementsAre("a", "b")));
  std::string git = absl::StrCat(out, "/b/.git");
  EXPECT_THAT(ListDirectory(git),
              IsOkAndHolds(ElementsAre("HEAD", "config", "objects", "refs")));
  EXPECT_THAT(ReadFileToString(absl::StrCat(git, "/HEAD")),
              IsOkAndHolds(absl::StrCat(kOther, "\n")));
  EXPECT_THAT(ReadFileToString(absl::StrCat(git, "/config")),
              IsOkAndHolds("[core]\n\trepositoryformatversion = 0\n"
                           "\tbare = false\n[remote \"origin\"]\n"
                           "\turl = https://r\n"));
}

TEST(WriteGitRootsTest, AComponentWithoutACommitOrARepositoryIsRefused) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("refused"));
  std::string out = absl::StrCat(directory, "/roots");
  Sbom sbom{.name = "n", .components = {Component("x", "p", "v1")}};
  EXPECT_THAT(WriteGitRoots(sbom, out),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("x: no dcfs:commit")));
  sbom.components = {Component("y", "p", kCommit)};
  sbom.components[0].repository = "";
  EXPECT_THAT(WriteGitRoots(sbom, absl::StrCat(directory, "/others")),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("y: no dcfs:commit and repository")));
}

// libfuse 3.2.0 is older than the fix of CVE-2018-10906, which OSV holds as a
// range of commits: the scan of the CI job must find it.
TEST(SeededFixtureTest, IsADeliberatelyOldLibfuse) {
  ASSERT_OK_AND_ASSIGN(std::string json,
                       ReadFileToString(RequiredVariable("FIXTURE")));
  ASSERT_OK_AND_ASSIGN(Sbom sbom, ParseSbom(json));
  ASSERT_EQ(sbom.components.size(), 1);
  const SbomComponent &fuse = sbom.components[0];
  EXPECT_EQ(fuse.purl,
            "pkg:github/libfuse/libfuse@"
            "cfdca8c6a0f901f409d0a66dd158bd6c8b470bb6");
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("seeded"));
  EXPECT_THAT(WriteGitRoots(sbom, absl::StrCat(directory, "/roots")),
              IsOkAndHolds(ElementsAre("libfuse")));
  EXPECT_THAT(
      ReadFileToString(absl::StrCat(directory, "/roots/libfuse/.git/HEAD")),
      IsOkAndHolds("cfdca8c6a0f901f409d0a66dd158bd6c8b470bb6\n"));
}

TEST(JoinLocksTest, SortsAndLeavesOutWhatIsTwice) {
  EXPECT_EQ(JoinLocks({"b 1\nc 2", "a 3\nb 1\n\n", ""}), "a 3\nb 1\nc 2\n");
  EXPECT_EQ(JoinLocks({""}), "");
}

}  // namespace
}  // namespace dcfs
