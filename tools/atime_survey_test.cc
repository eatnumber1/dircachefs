// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The survey's reader and formal/atime_results.bzl's writer. The logs are
// Bazel's --test_output=all text as a survey run prints it.
#include "tools/atime_survey.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::Pair;

testing::Matcher<AtimeRunResult> RunResultIs(const AtimeRunResult &want) {
  return testing::FieldsAre(want.violated, want.maxima, want.generated,
                            want.distinct, want.reached);
}

constexpr std::string_view kDone =
    "Model checking completed. No error has been found.\n";
// A reach line as Observe prints it.
constexpr std::string_view kReachLine = R"(<<"reached", "applied", "0">>)";
// chosen: the counts of a final states line one atime run printed.
constexpr int64_t kGenerated = 628362;
constexpr int64_t kDistinct = 116894;
// chosen: two runs' counts for FormatAtimeResults, one small and one large.
constexpr int64_t kSmallGenerated = 2000;
constexpr int64_t kSmallDistinct = 832;
constexpr int64_t kLargeGenerated = 30000;
constexpr int64_t kLargeDistinct = 7144;
// chosen: maxima above 2; 6 is the model's saturation (SatMax).
constexpr int64_t kFsyncs = 4;
constexpr int64_t kSaturated = 6;

// One test's output as Bazel prints it, around TLC's lines.
std::string Section(std::string_view label, std::string_view tlc) {
  return absl::StrCat("==================== Test output for ", label, ":\n",
                      tlc,
                      "================================================\n");
}

TEST(ParseRunsTest, ReadsWhatTheRunPrinted) {
  std::vector<std::string> logs = {absl::StrCat(
      "INFO: Found 1 test target...\n",
      Section("//formal:atime_x_test",
              absl::StrCat(
                  "<<\"violated\", \"KernelFlagsKept\">>\n",
                  "<<\"max\", \"spins\", 1>>\n",
                  "<<\"violated\", \"CrashSafe\">>\n",
                  "<<\"max\", \"spins\", 2>>\n", "<<\"max\", \"held\", 1>>\n",
                  "<<\"violated\", \"KernelFlagsKept\">>\n", kReachLine, "\n",
                  kReachLine, "\n",
                  "Progress(13) at 2026-11-16 20:24:16: 173,001 states "
                  "generated (173,001 s/min), 37,516 distinct states found "
                  "(37,516 ds/min), 8,000 states left on queue.\n",
                  kDone, kGenerated, " states generated, ", kDistinct,
                  " distinct states found, 0 states left on queue.\n")),
      "//formal:atime_x_test PASSED in 3.1s\n")};
  AtimeRunResult want = {
      .violated = {"CrashSafe", "KernelFlagsKept"},
      .maxima = {0, 2, 0, 1},
      .generated = kGenerated,
      .distinct = kDistinct,
      .reached = {std::string(kReachLine)},
  };
  EXPECT_THAT(ParseAtimeRuns(logs),
              IsOkAndHolds(ElementsAre(Pair("atime_x", RunResultIs(want)))));
}

TEST(ParseRunsTest, ReadsEveryRunOfEveryLog) {
  std::string tlc = absl::StrCat(
      kDone,
      "10 states generated, 5 distinct states found, 0 states left "
      "on queue.\n");
  std::vector<std::string> logs = {
      absl::StrCat(Section("//formal:atime_b_test", tlc),
                   Section("//formal:atime_a_test", tlc)),
      Section("//formal:atime_c_test", tlc)};
  ASSERT_OK_AND_ASSIGN(AtimeResults results, ParseAtimeRuns(logs));
  EXPECT_THAT(results, ElementsAre(Pair("atime_a", testing::_),
                                   Pair("atime_b", testing::_),
                                   Pair("atime_c", testing::_)));
}

class ParseRunsUnfinishedTest
    : public testing::TestWithParam<bedrock::NamedInput<std::string_view>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(ParseRunsUnfinishedTest, IsAnError) {
  std::vector<std::string> logs = {
      Section("//formal:atime_x_test", GetParam().input)};
  EXPECT_THAT(ParseAtimeRuns(logs), StatusIs(absl::StatusCode::kInvalidArgument,
                                             HasSubstr("atime_x_test")));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, ParseRunsUnfinishedTest,
    testing::Values(
        bedrock::NamedInput<std::string_view>{
            "ARunTlcDidNotFinishIsAnError",
            "10 states generated, 5 distinct states found, 0 states left on "
            "queue.\n"},
        bedrock::NamedInput<std::string_view>{
            "ARunWithoutItsStatesLineIsAnError", kDone}),
    bedrock::CaseName());

TEST(ParseRunsTest, MalformedFinalStatesLinesDoNotCount) {
  for (std::string_view counts :
       {"1", "many states generated, 1", "1 states generated, many"}) {
    SCOPED_TRACE(counts);
    std::vector<std::string> logs = {Section(
        "//formal:atime_x_test",
        absl::StrCat(kDone, counts,
                     " distinct states found, 0 states left on queue.\n"))};
    EXPECT_THAT(ParseAtimeRuns(logs),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("no final states line")));
  }
}

TEST(ParseRunsTest, AHeaderWithoutItsClosingColonIsNotARun) {
  std::vector<std::string> logs = {absl::StrCat(
      "==================== Test output for //formal:atime_x_test\n", kDone,
      "1 states generated, 1 distinct states found, 0 states left on "
      "queue.\n")};
  EXPECT_THAT(ParseAtimeRuns(logs),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("the logs hold no test's output")));
}

class ParseRunsUnclosedTest
    : public testing::TestWithParam<bedrock::NamedInput<std::string_view>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(ParseRunsUnclosedTest, IsNotAnObservation) {
  std::vector<std::string> logs = {Section(
      "//formal:atime_x_test",
      absl::StrCat(GetParam().input, kDone,
                   "1 states generated, 1 distinct states found, 0 states left "
                   "on queue.\n"))};
  AtimeRunResult want = {.generated = 1, .distinct = 1};
  EXPECT_THAT(ParseAtimeRuns(logs),
              IsOkAndHolds(ElementsAre(Pair("atime_x", RunResultIs(want)))));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Cases, ParseRunsUnclosedTest,
                         testing::Values(
                             bedrock::NamedInput<std::string_view>{
                                 "AnUnclosedViolationIsNotAnObservation",
                                 "<<\"violated\", \"CrashSafe\"\n"},
                             bedrock::NamedInput<std::string_view>{
                                 "AnUnclosedMaximumIsNotAnObservation",
                                 "<<\"max\", \"spins\", 2\n"}),
                         bedrock::CaseName());

TEST(ParseRunsTest, ALabelWithoutAPackageKeepsItsName) {
  std::vector<std::string> logs = {Section(
      "atime_x_test",
      absl::StrCat(kDone,
                   "1 states generated, 1 distinct states found, 0 states left "
                   "on queue.\n"))};
  AtimeRunResult want = {.generated = 1, .distinct = 1};
  EXPECT_THAT(ParseAtimeRuns(logs),
              IsOkAndHolds(ElementsAre(Pair("atime_x", RunResultIs(want)))));
}

TEST(ParseRunsTest, AnUnknownPropertyIsAnError) {
  std::vector<std::string> logs = {Section(
      "//formal:atime_x_test",
      absl::StrCat("<<\"violated\", \"NoSuchProperty\">>\n", kDone,
                   "1 states generated, 1 distinct states found, 0 states "
                   "left on queue.\n"))};
  EXPECT_THAT(ParseAtimeRuns(logs), StatusIs(absl::StatusCode::kInvalidArgument,
                                             HasSubstr("NoSuchProperty")));
}

TEST(ParseRunsTest, AnUnknownCounterIsAnError) {
  std::vector<std::string> logs = {Section(
      "//formal:atime_x_test",
      absl::StrCat("<<\"max\", \"reads\", 3>>\n", kDone,
                   "1 states generated, 1 distinct states found, 0 states "
                   "left on queue.\n"))};
  EXPECT_THAT(ParseAtimeRuns(logs),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("reads")));
}

TEST(ParseRunsTest, AMaximumThatIsNotANumberIsAnError) {
  std::vector<std::string> logs = {Section(
      "//formal:atime_x_test",
      absl::StrCat("<<\"max\", \"spins\", many>>\n", kDone,
                   "1 states generated, 1 distinct states found, 0 states "
                   "left on queue.\n"))};
  EXPECT_THAT(ParseAtimeRuns(logs),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("many")));
}

TEST(ParseRunsTest, TwoFinalStatesLinesAreAnError) {
  std::vector<std::string> logs = {Section(
      "//formal:atime_x_test",
      absl::StrCat(kDone,
                   "1 states generated, 1 distinct states found, 0 states "
                   "left on queue.\n",
                   "2 states generated, 2 distinct states found, 0 states "
                   "left on queue.\n"))};
  EXPECT_THAT(ParseAtimeRuns(logs), StatusIs(absl::StatusCode::kInvalidArgument,
                                             HasSubstr("two final states")));
}

TEST(ParseRunsTest, ARunFoundTwiceIsAnError) {
  std::string section =
      Section("//formal:atime_x_test",
              absl::StrCat(kDone,
                           "1 states generated, 1 distinct states found, 0 "
                           "states left on queue.\n"));
  std::vector<std::string> logs = {section, section};
  EXPECT_THAT(ParseAtimeRuns(logs), StatusIs(absl::StatusCode::kInvalidArgument,
                                             HasSubstr("atime_x")));
}

TEST(ParseRunsTest, LogsWithNoRunAreAnError) {
  std::vector<std::string> logs = {"INFO: Build completed successfully\n"};
  EXPECT_THAT(ParseAtimeRuns(logs),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(ParseRunsTest, ATestNameWithoutTheSuffixIsAnError) {
  std::vector<std::string> logs = {
      Section("//formal:atime_x",
              absl::StrCat(kDone,
                           "1 states generated, 1 distinct states found, 0 "
                           "states left on queue.\n"))};
  EXPECT_THAT(ParseAtimeRuns(logs), StatusIs(absl::StatusCode::kInvalidArgument,
                                             HasSubstr("//formal:atime_x")));
}

TEST(FormatResultsTest, WritesTheDocstringThenEachRunInNameOrder) {
  AtimeResults results = {
      {"atime_b",
       {.maxima = {0, 0, 0, 1},
        .generated = kSmallGenerated,
        .distinct = kSmallDistinct}},
      {"atime_a",
       {.violated = {"NoAtimeOnlySpinup", "KernelFlagsKept"},
        .maxima = {kFsyncs, 2, 2, 1},
        .generated = kLargeGenerated,
        .distinct = kLargeDistinct}},
  };
  ASSERT_OK_AND_ASSIGN(std::string text, FormatAtimeResults(results));
  EXPECT_THAT(text, testing::StartsWith("# SPDX-License-Identifier: "
                                        "PolyForm-Noncommercial-1.0.0\n"
                                        "\"\"\"What TLC printed"));
  EXPECT_THAT(text, HasSubstr("//tools:atime_results"));
  EXPECT_THAT(text,
              testing::EndsWith(
                  "\"\"\"\n"
                  "\n"
                  "ATIME_RESULTS = {\n"
                  "    \"atime_a\": (\n"
                  "        [\"NoAtimeOnlySpinup\", \"KernelFlagsKept\"],\n"
                  "        (4, 2, 2, 1),\n"
                  "        (30000, 7144),\n"
                  "        [],\n"
                  "    ),\n"
                  "    \"atime_b\": ([], (0, 0, 0, 1), (2000, 832), []),\n"
                  "}\n"));
}

TEST(FormatResultsTest, AViolatedListTooLongForItsLineTakesOneLineEach) {
  AtimeResults results = {
      {"atime_a",
       {.violated = {"CleanNotBehind", "CrashSafe", "NoAtimeOnlySpinup",
                     "NoAtimeSpinupBeforeExpiry"},
        .maxima = {kSaturated, kSaturated, 2, 1},
        .generated = 1,
        .distinct = 1,
        .reached = {std::string(kReachLine)}}},
  };
  ASSERT_OK_AND_ASSIGN(std::string text, FormatAtimeResults(results));
  EXPECT_THAT(text, testing::EndsWith(
                        "    \"atime_a\": (\n"
                        "        [\n"
                        "            \"CleanNotBehind\",\n"
                        "            \"CrashSafe\",\n"
                        "            \"NoAtimeOnlySpinup\",\n"
                        "            \"NoAtimeSpinupBeforeExpiry\",\n"
                        "        ],\n"
                        "        (6, 6, 2, 1),\n"
                        "        (1, 1),\n"
                        "        ['<<\"reached\", \"applied\", \"0\">>'],\n"
                        "    ),\n"
                        "}\n"));
}

TEST(FormatResultsTest, AReachLineWithAQuoteIsAnError) {
  AtimeResults results = {{"atime_a", {.reached = {"<<'x'>>"}}}};
  EXPECT_THAT(
      FormatAtimeResults(results),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("atime_a")));
}

TEST(FormatResultsTest, AReachLineWithABackslashIsAnError) {
  AtimeResults results = {
      {"atime_a", {.reached = {R"(<<"reached", "a\b">>)"}}}};
  EXPECT_THAT(
      FormatAtimeResults(results),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("atime_a: a reach line with a quote or a backslash")));
}

}  // namespace
}  // namespace dcfs
