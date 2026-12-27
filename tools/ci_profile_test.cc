// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The fixture (ci_profile_testdata/fast_profile.json) is a trimmed profile of
// a real test run, scrubbed of paths outside the repository; its @dcfs_llvm
// events come from a forced fetch of that repository in the same checkout, as
// if one invocation had fetched LLVM and then built. The table expected of it
// was added up from its events by another program. The other tests use small
// profiles whose numbers are easy to add up.
#include "tools/ci_profile.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::FieldsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::StartsWith;

// A complete event; `more` is further JSON members, a comma before each.
std::string Event(std::string_view category, std::string_view name,
                  int64_t start, int64_t duration, std::string_view more = "") {
  return absl::StrCat(R"({"cat":")", category, R"(","name":")", name,
                      R"(","ph":"X","ts":)", start, R"(,"dur":)", duration,
                      more, "}");
}

std::string Action(int64_t start, int64_t duration, std::string_view target,
                   std::string_view mnemonic = "CppCompile") {
  return Event("action processing", "a", start, duration,
               absl::StrCat(R"(,"args":{"mnemonic":")", mnemonic,
                            R"(","target":")", target, R"("})"));
}

std::string Fetch(std::string_view repository, int64_t start,
                  int64_t duration) {
  return Event("Fetching repository", absl::StrCat("@@", repository), start,
               duration);
}

std::string Profile(const std::vector<std::string> &events) {
  return absl::StrCat(R"({"otherData":{},"traceEvents":[)",
                      absl::StrJoin(events, ","), "]}");
}

// The one row that counts `event`, none if no row does.
std::optional<ProfilePart> PartOf(const std::string &event) {
  absl::StatusOr<ProfileSummary> summary = SummarizeProfile(Profile({event}));
  EXPECT_THAT(summary, IsOk());
  std::optional<ProfilePart> part;
  for (size_t i = 0; i < kProfileParts; ++i) {
    if (summary->rows.at(i).events == 0) continue;
    EXPECT_EQ(part, std::nullopt);
    part = static_cast<ProfilePart>(i);
  }
  return part;
}

TEST(CiProfileTest, ATestIsATestWhateverItsPackage) {
  EXPECT_EQ(PartOf(Action(0, 1, "//dcfs:x_test", "TestRunner")),
            ProfilePart::kTest);
  EXPECT_EQ(PartOf(Action(0, 1, "//third_party/debian:t", "TestRunner")),
            ProfilePart::kTest);
}

TEST(CiProfileTest, AnActionGoesByItsTarget) {
  EXPECT_EQ(PartOf(Action(0, 1, "@@gawk+//:gawk")), ProfilePart::kThirdParty);
  EXPECT_EQ(PartOf(Action(0, 1, "//third_party/debian:rootfs")),
            ProfilePart::kThirdParty);
  for (std::string_view target :
       {"//dcfs:main", "//tools/base:testutil", "//bench:b", "//test/qemu:t",
        "//dcfs/testonly:f", "//bedrock:fd", "//examples/loopback:loopback"}) {
    EXPECT_EQ(PartOf(Action(0, 1, target)), ProfilePart::kOurs) << target;
  }
  // A prefix of a package's name is not the package.
  for (std::string_view target :
       {"//formal:model", "//:MODULE", "//third_party_not:x"}) {
    EXPECT_EQ(PartOf(Action(0, 1, target)), ProfilePart::kOther) << target;
  }
}

TEST(CiProfileTest, AnActionWithoutATargetGoesByItsOutput) {
  constexpr std::string_view kAction = "action processing";
  EXPECT_EQ(
      PartOf(Event(kAction, "a", 0, 1,
                   R"(,"out":"bazel-out/k8-opt/bin/external/gawk+/m.o")")),
      ProfilePart::kThirdParty);
  EXPECT_EQ(PartOf(Event(kAction, "a", 0, 1, R"(,"out":"external/a/b")")),
            ProfilePart::kThirdParty);
  EXPECT_EQ(PartOf(Event(kAction, "a", 0, 1,
                         R"(,"out":"bazel-out/k8-fastbuild/bin/dcfs/main.o")")),
            ProfilePart::kOther);
  EXPECT_EQ(PartOf(Event(kAction, "a", 0, 1)), ProfilePart::kOther);
}

TEST(CiProfileTest, LlvmIsFoundByTheRepositorysName) {
  EXPECT_EQ(PartOf(Fetch("bedrock++toolchain+llvm_release", 0, 1)),
            ProfilePart::kLlvm);
  EXPECT_EQ(PartOf(Fetch("llvm_release", 0, 1)), ProfilePart::kLlvm);
  EXPECT_EQ(PartOf(Event("Fetching repository", "llvm_release", 0, 1)),
            ProfilePart::kLlvm);
  EXPECT_EQ(PartOf(Fetch("toolchains_llvm+", 0, 1)), ProfilePart::kFetch);
  EXPECT_EQ(PartOf(Fetch("+x+llvm_release_extra", 0, 1)), ProfilePart::kFetch);
}

TEST(CiProfileTest, OtherEventsCountNowhere) {
  EXPECT_EQ(PartOf(Event("general information", "x", 0, 1)), std::nullopt);
}

TEST(CiProfileTest, WallIsTheUnionOfTheIntervals) {
  // 0 to 15 and 20 to 25.
  ASSERT_OK_AND_ASSIGN(
      ProfileSummary overlap,
      SummarizeProfile(
          Profile({Fetch("c", 20, 5), Fetch("a", 0, 10), Fetch("b", 5, 10)})));
  EXPECT_THAT(overlap.Row(ProfilePart::kFetch), FieldsAre(20, 25, 3));
  ASSERT_OK_AND_ASSIGN(
      ProfileSummary inside,
      SummarizeProfile(Profile({Fetch("a", 0, 100), Fetch("b", 10, 10)})));
  EXPECT_THAT(inside.Row(ProfilePart::kFetch), FieldsAre(100, 110, 2));
}

TEST(CiProfileTest, EveryRowOfOneProfile) {
  constexpr int64_t kSecond = 1'000'000;
  ASSERT_OK_AND_ASSIGN(
      ProfileSummary summary,
      SummarizeProfile(Profile({
          Event("build phase marker", "Launch Blaze", -1 * kSecond, kSecond),
          // An instant.
          absl::StrCat(
              R"({"cat":"build phase marker","name":"Complete build",)",
              R"("ph":"i","ts":100000000})"),
          Fetch("a+", 0, 10 * kSecond),
          Fetch("b+", 5 * kSecond, 10 * kSecond),
          Fetch("bedrock++toolchain+llvm_release", 0, 40 * kSecond),
          Action(50 * kSecond, 2 * kSecond, "@@gawk+//:gawk"),
          Action(50 * kSecond, 3 * kSecond, "//dcfs:main"),
          Action(52 * kSecond, 1 * kSecond, "//tools:t"),
          Action(60 * kSecond, 30 * kSecond, "//dcfs:x_test", "TestRunner"),
          Event("critical path component", "Compiling x", 50 * kSecond,
                3 * kSecond),
          Event("critical path component", "Testing y", 60 * kSecond,
                30 * kSecond),
      })));
  EXPECT_EQ(summary.total, 101 * kSecond);
  EXPECT_THAT(
      summary.rows,
      ElementsAre(FieldsAre(15 * kSecond, 20 * kSecond, 2),
                  FieldsAre(40 * kSecond, 40 * kSecond, 1),
                  FieldsAre(2 * kSecond, 2 * kSecond, 1),
                  FieldsAre(3 * kSecond, 4 * kSecond, 2), FieldsAre(0, 0, 0),
                  FieldsAre(30 * kSecond, 30 * kSecond, 1),
                  FieldsAre(33 * kSecond, 33 * kSecond, 2)));
  EXPECT_THAT(summary.longest,
              ElementsAre(FieldsAre(30 * kSecond, "Testing y"),
                          FieldsAre(3 * kSecond, "Compiling x")));
}

TEST(CiProfileTest, ThreeComponentsAreNamedAndTheirTimesAdded) {
  constexpr std::string_view kComponent = "critical path component";
  // Two at the same time: the components count one after the other.
  ASSERT_OK_AND_ASSIGN(
      ProfileSummary summary,
      SummarizeProfile(Profile(
          {Event(kComponent, "a", 0, 1), Event(kComponent, "b", 0, 4),
           Event(kComponent, "c", 4, 2), Event(kComponent, "d", 6, 2)})));
  EXPECT_THAT(summary.Row(ProfilePart::kCriticalPath), FieldsAre(9, 9, 4));
  EXPECT_THAT(summary.longest, ElementsAre(FieldsAre(4, "b"), FieldsAre(2, "c"),
                                           FieldsAre(2, "d")));
}

TEST(CiProfileTest, WithoutMarkersTheSpanOfTheEventsIsTheTotal) {
  ASSERT_OK_AND_ASSIGN(ProfileSummary summary,
                       SummarizeProfile(Profile(
                           {Event("x", "b", 9, 2), Event("x", "a", 5, 1)})));
  EXPECT_EQ(summary.total, 6);
  ASSERT_OK_AND_ASSIGN(ProfileSummary empty, SummarizeProfile(Profile({})));
  EXPECT_EQ(empty.total, 0);
  EXPECT_THAT(empty.longest, IsEmpty());
}

TEST(CiProfileTest, AnEventWithoutADurationTookNoTime) {
  ASSERT_OK_AND_ASSIGN(
      ProfileSummary summary,
      SummarizeProfile(Profile(
          {R"({"cat":"Fetching repository","name":"@@a","ph":"X","ts":3})"})));
  EXPECT_THAT(summary.Row(ProfilePart::kFetch), FieldsAre(0, 0, 1));
}

TEST(CiProfileTest, WhatIsNoProfileIsAnError) {
  for (std::string_view text :
       {"", "{truncated", "[]", "{}", R"({"traceEvents":3})"}) {
    EXPECT_THAT(SummarizeProfile(text),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("not a Bazel profile")))
        << text;
  }
  EXPECT_THAT(SummarizeProfile(Profile({R"({"name":"a","ph":"X"})"})),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("an event has no time: a")));
  EXPECT_THAT(SummarizeProfile(Profile(
                  {R"({"cat":"build phase marker","name":"b","ph":"i"})"})),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("an event has no time: b")));
  EXPECT_THAT(
      SummarizeProfile(Profile({R"({"name":"c","ph":"X","ts":1,"dur":1.5})"})),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("a duration that is no whole number: c")));
}

TEST(CiProfileTest, TheTableOfAProfileWithoutACriticalPath) {
  ASSERT_OK_AND_ASSIGN(ProfileSummary summary,
                       SummarizeProfile(Profile({Fetch("a+", 0, 1'500'000)})));
  EXPECT_THAT(
      ProfileTable("job", summary),
      AllOf(StartsWith("#### job\n"), HasSubstr("| Total wall | 1.5 | | |\n"),
            HasSubstr(
                "| Repository fetches (not @dcfs_llvm) | 1.5 | 1.5 | 1 |\n"),
            Not(HasSubstr("Longest critical path"))));
}

class CiProfileProgramTest : public testing::Test {
 protected:
  // Runs `script` in a shell whose $0 is the program and $1... are `args`.
  static ScriptOutcome Run(std::string_view script,
                           std::vector<std::string> args) {
    args.insert(args.begin(),
                {"-c", std::string(script), ScriptPathFromEnv("CI_PROFILE")});
    absl::StatusOr<ScriptOutcome> outcome = RunScript("/bin/sh", args);
    EXPECT_THAT(outcome, IsOk());
    return *outcome;
  }
};

TEST_F(CiProfileProgramTest, TheTableOfARealProfile) {
  ASSERT_OK_AND_ASSIGN(std::string expected,
                       ScriptReadFile(ScriptPathFromEnv("EXPECTED")));
  EXPECT_THAT(Run(R"("$0" "$1")", {ScriptPathFromEnv("FIXTURE")}),
              FieldsAre(0, expected));
}

TEST_F(CiProfileProgramTest, FilesGzippedOrNotAndSeveral) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("several"));
  std::string zipped = absl::StrCat(directory, "/full-0.json");
  std::string plain = absl::StrCat(directory, "/other.json");
  ASSERT_THAT(ScriptWriteFile(zipped, Profile({Fetch("a+", 0, 2'000'000)})),
              IsOk());
  ASSERT_THAT(ScriptWriteFile(plain, Profile({Fetch("b+", 0, 3'000'000)})),
              IsOk());
  EXPECT_THAT(Run(R"(gzip "$1" && "$0" "$1.gz" "$2")", {zipped, plain}),
              FieldsAre(0, AllOf(StartsWith("#### full-0\n"),
                                 HasSubstr(" | 2.0 | 2.0 | 1 |\n"),
                                 HasSubstr("durations.\n\n#### other\n"),
                                 HasSubstr(" | 3.0 | 3.0 | 1 |\n"))));
}

TEST_F(CiProfileProgramTest, AProfileItCannotReadIsNamedAndTheOthersPrinted) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("damaged"));
  std::string good = absl::StrCat(directory, "/good.json");
  std::string bad = absl::StrCat(directory, "/bad.json");
  std::string cut = absl::StrCat(directory, "/cut.json.gz");
  ASSERT_THAT(ScriptWriteFile(good, Profile({Fetch("a+", 0, 1'000'000)})),
              IsOk());
  ASSERT_THAT(ScriptWriteFile(bad, "{truncated"), IsOk());
  ASSERT_THAT(ScriptWriteFile(cut, "\x1f\x8b"), IsOk());
  std::string missing = absl::StrCat(directory, "/missing.json");
  EXPECT_THAT(
      Run(R"("$0" "$@")", {bad, good, cut, missing}),
      FieldsAre(2, AllOf(HasSubstr("#### good\n"),
                         HasSubstr(absl::StrCat("ci_profile: ", bad, ": ")),
                         HasSubstr(absl::StrCat("ci_profile: ", cut, ": ")),
                         HasSubstr(absl::StrCat("ci_profile: ", missing, ": ")),
                         Not(HasSubstr("#### bad")))));
}

TEST_F(CiProfileProgramTest, UsageAndAWriteThatFails) {
  EXPECT_THAT(Run(R"("$0")", {}), FieldsAre(2, HasSubstr("usage: ")));
  EXPECT_THAT(Run(R"("$0" "$1" >/dev/full)", {ScriptPathFromEnv("FIXTURE")}),
              FieldsAre(2, HasSubstr("writing the tables failed")));
  // More than the buffer of the output holds.
  constexpr size_t kMany = 100;
  EXPECT_THAT(
      Run(R"("$0" "$@" >/dev/full)",
          std::vector<std::string>(kMany, ScriptPathFromEnv("FIXTURE"))),
      FieldsAre(2, HasSubstr("writing the tables failed")));
}

}  // namespace
}  // namespace dcfs
