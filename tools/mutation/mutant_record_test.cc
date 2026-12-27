// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/mutant_record.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/test_mutants.h"

// NOLINTBEGIN(cppcoreguidelines-avoid-magic-numbers): a value for each
// field.
namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Optional;
using ::testing::SizeIs;

TEST(MutantsJsonTest, ReadsBackWhatItWrote) {
  PlannedMutant cpp = TestDropBranch(3);
  cpp.id = 7;
  cpp.reason = "a \"reason\"\n";
  PlannedMutant tla = TestMutant({.file = "formal/a.tla", .nth = 2});
  tla.language = MutantLanguage::kTla;
  std::vector<PlannedMutant> mutants = {cpp, tla};
  ASSERT_OK_AND_ASSIGN(std::vector<PlannedMutant> read,
                       ParseMutants(MutantsJson(mutants)));
  ASSERT_THAT(read, SizeIs(2));
  EXPECT_EQ(read[0].id, 7);
  EXPECT_EQ(read[0].target, "//dcfs:a");
  EXPECT_EQ(read[0].reason, cpp.reason);
  EXPECT_EQ(read[0].language, MutantLanguage::kCpp);
  EXPECT_EQ(read[0].mutant.key, cpp.mutant.key);
  EXPECT_EQ(read[0].mutant.line, 3);
  EXPECT_EQ(read[0].mutant.start, cpp.mutant.start);
  EXPECT_EQ(read[0].mutant.end, cpp.mutant.end);
  EXPECT_EQ(read[0].mutant.replacement, cpp.mutant.replacement);
  EXPECT_EQ(IdentityOf(read[1]), IdentityOf(tla));
  EXPECT_EQ(IdentityOf(read[1]).language, MutantLanguage::kTla);
}

TEST(ResultsJsonTest, ReadsBackWhoNoticed) {
  std::vector<MutantResult> results = {
      {.planned = TestDropBranch(1),
       .status = MutantStatus::kKilled,
       .seconds = 2.5,
       .killer = "//t:a",
       .killer_kind = TestKind::kInside,
       .killers = std::vector<std::string>{"//t:a", "//t:b"},
       .outside_ran = true,
       .outside_unknown = true,
       .outside_confirmed_in = 4,
       .tests_run = TestsRun{.inside = 1,
                             .outside = 2,
                             .outside_small = 3,
                             .medium = 4,
                             .large = 5,
                             .enormous = 6}},
      {.planned = TestMutant({}),
       .status = MutantStatus::kError,
       .tail = "cut \xc3"}};
  ASSERT_OK_AND_ASSIGN(std::vector<MutantResult> read,
                       ParseResults(ResultsJson(results)));
  ASSERT_THAT(read, SizeIs(2));
  EXPECT_EQ(read[0].status, MutantStatus::kKilled);
  EXPECT_EQ(read[0].seconds, 2.5);
  EXPECT_EQ(read[0].killer, "//t:a");
  EXPECT_EQ(read[0].killer_kind, TestKind::kInside);
  EXPECT_THAT(read[0].killers, Optional(ElementsAre("//t:a", "//t:b")));
  EXPECT_TRUE(read[0].outside_ran);
  EXPECT_TRUE(read[0].outside_unknown);
  EXPECT_EQ(read[0].outside_confirmed_in, 4);
  EXPECT_EQ(read[0].tests_run, results[0].tests_run);
  // The byte is the first half of a character.
  EXPECT_EQ(read[1].tail, "cut ?");
  EXPECT_EQ(read[1].killers, std::nullopt);
}

// The artifacts of runs before the C++ tester stay for months, and the
// rotation compares with them.
TEST(ResultsJsonTest, ReadsTheNullsOfOlderRuns) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<MutantResult> read,
      ParseResults(R"js([{"id": 1, "file": "a.cc", "function": "f", "line": 2,
                          "op": "negate-if", "start": 1, "end": 2,
                          "replacement": "y", "before": "x", "key": "k",
                          "status": "survived", "seconds": 3, "killer": null,
                          "killers": null}])js"));
  ASSERT_THAT(read, SizeIs(1));
  EXPECT_EQ(read[0].status, MutantStatus::kSurvived);
  EXPECT_EQ(read[0].seconds, 3);
  EXPECT_THAT(read[0].killer, IsEmpty());
  // A result of them may have no operator, only what it did.
  EXPECT_EQ(read[0].planned.mutant.operator_name, "negate-if");
  EXPECT_EQ(IdentityOf(read[0].planned).nth, 1);
}

TEST(ResultsJsonTest, LeavesOutWhatIsNotOfItsKind) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<MutantResult> read,
      ParseResults(R"js([{"file": "a.cc", "function": "f", "op": "o",
                          "replacement": "y", "before": "x", "key": "k",
                          "status": "killed", "killers": [1, "//t:a"],
                          "tests_run": {"inside": 1}}])js"));
  ASSERT_THAT(read, SizeIs(1));
  EXPECT_THAT(read[0].killers, Optional(ElementsAre("//t:a")));
  EXPECT_EQ(read[0].tests_run, std::nullopt);
}

TEST(ResultsJsonTest, RefusesWhatIsNoResult) {
  EXPECT_THAT(ParseResults("{"), StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ParseResults("[3]"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ParseResults(R"js([{"file": "a.cc", "status": "lost"}])js"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  constexpr std::string_view kMutant =
      R"js("file": "a.cc", "function": "f", "op": "o", "replacement": "y",
           "before": "x", "key": "k")js";
  EXPECT_THAT(
      ParseResults(absl::StrCat("[{", kMutant, R"js(, "lang": "c"}])js")),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("no such language: c")));
  EXPECT_THAT(
      ParseResults(absl::StrCat("[{", kMutant, R"js(, "status": "lost"}])js")),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("`lost`")));
  EXPECT_THAT(ResultsJson({}), HasSubstr("[]"));
}

}  // namespace
}  // namespace dcfs
// NOLINTEND(cppcoreguidelines-avoid-magic-numbers)
