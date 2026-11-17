// SPDX-License-Identifier: MIT
// The survey's reader and formal/atime_results.bzl's writer. The logs are
// Bazel's --test_output=all text as a survey run prints it.
#include "tools/atime_survey.h"

#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::atime_survey {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::Pair;

constexpr std::string_view kDone =
    "Model checking completed. No error has been found.\n";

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
                  "<<\"violated\", \"KernelFlagsKept\">>\n",
                  "<<\"reached\", \"applied\", \"0\">>\n",
                  "<<\"reached\", \"applied\", \"0\">>\n",
                  "Progress(13) at 2026-11-16 20:24:16: 173,001 states "
                  "generated (173,001 s/min), 37,516 distinct states found "
                  "(37,516 ds/min), 8,000 states left on queue.\n",
                  kDone,
                  "628362 states generated, 116894 distinct states found, "
                  "0 states left on queue.\n")),
      "//formal:atime_x_test PASSED in 3.1s\n")};
  RunResult want = {
      .violated = {"CrashSafe", "KernelFlagsKept"},
      .maxima = {0, 2, 0, 1},
      .generated = 628362,
      .distinct = 116894,
      .reached = {"<<\"reached\", \"applied\", \"0\">>"},
  };
  EXPECT_THAT(ParseRuns(logs),
              IsOkAndHolds(ElementsAre(Pair("atime_x", want))));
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
  ASSERT_OK_AND_ASSIGN(Results results, ParseRuns(logs));
  EXPECT_THAT(results, ElementsAre(Pair("atime_a", testing::_),
                                   Pair("atime_b", testing::_),
                                   Pair("atime_c", testing::_)));
}

TEST(ParseRunsTest, ARunTlcDidNotFinishIsAnError) {
  std::vector<std::string> logs = {
      Section("//formal:atime_x_test",
              "10 states generated, 5 distinct states found, 0 states left on "
              "queue.\n")};
  EXPECT_THAT(ParseRuns(logs), StatusIs(absl::StatusCode::kInvalidArgument,
                                        HasSubstr("atime_x_test")));
}

TEST(ParseRunsTest, ARunWithoutItsStatesLineIsAnError) {
  std::vector<std::string> logs = {Section("//formal:atime_x_test", kDone)};
  EXPECT_THAT(ParseRuns(logs), StatusIs(absl::StatusCode::kInvalidArgument,
                                        HasSubstr("atime_x_test")));
}

TEST(ParseRunsTest, AnUnknownPropertyIsAnError) {
  std::vector<std::string> logs = {Section(
      "//formal:atime_x_test",
      absl::StrCat("<<\"violated\", \"NoSuchProperty\">>\n", kDone,
                   "1 states generated, 1 distinct states found, 0 states "
                   "left on queue.\n"))};
  EXPECT_THAT(ParseRuns(logs), StatusIs(absl::StatusCode::kInvalidArgument,
                                        HasSubstr("NoSuchProperty")));
}

TEST(ParseRunsTest, AnUnknownCounterIsAnError) {
  std::vector<std::string> logs = {Section(
      "//formal:atime_x_test",
      absl::StrCat("<<\"max\", \"reads\", 3>>\n", kDone,
                   "1 states generated, 1 distinct states found, 0 states "
                   "left on queue.\n"))};
  EXPECT_THAT(ParseRuns(logs),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("reads")));
}

TEST(ParseRunsTest, AMaximumThatIsNotANumberIsAnError) {
  std::vector<std::string> logs = {Section(
      "//formal:atime_x_test",
      absl::StrCat("<<\"max\", \"spins\", many>>\n", kDone,
                   "1 states generated, 1 distinct states found, 0 states "
                   "left on queue.\n"))};
  EXPECT_THAT(ParseRuns(logs),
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
  EXPECT_THAT(ParseRuns(logs), StatusIs(absl::StatusCode::kInvalidArgument,
                                        HasSubstr("two final states")));
}

TEST(ParseRunsTest, ARunFoundTwiceIsAnError) {
  std::string section =
      Section("//formal:atime_x_test",
              absl::StrCat(kDone,
                           "1 states generated, 1 distinct states found, 0 "
                           "states left on queue.\n"));
  std::vector<std::string> logs = {section, section};
  EXPECT_THAT(ParseRuns(logs), StatusIs(absl::StatusCode::kInvalidArgument,
                                        HasSubstr("atime_x")));
}

TEST(ParseRunsTest, LogsWithNoRunAreAnError) {
  std::vector<std::string> logs = {"INFO: Build completed successfully\n"};
  EXPECT_THAT(ParseRuns(logs), StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(ParseRunsTest, ATestNameWithoutTheSuffixIsAnError) {
  std::vector<std::string> logs = {
      Section("//formal:atime_x",
              absl::StrCat(kDone,
                           "1 states generated, 1 distinct states found, 0 "
                           "states left on queue.\n"))};
  EXPECT_THAT(ParseRuns(logs), StatusIs(absl::StatusCode::kInvalidArgument,
                                        HasSubstr("//formal:atime_x")));
}

TEST(FormatResultsTest, WritesTheDocstringThenEachRunInNameOrder) {
  Results results = {
      {"atime_b", {.maxima = {0, 0, 0, 1}, .generated = 2000, .distinct = 832}},
      {"atime_a",
       {.violated = {"NoAtimeOnlySpinup", "KernelFlagsKept"},
        .maxima = {4, 2, 2, 1},
        .generated = 30000,
        .distinct = 7144}},
  };
  ASSERT_OK_AND_ASSIGN(std::string text, FormatResults(results));
  EXPECT_THAT(text, testing::StartsWith("# SPDX-License-Identifier: MIT\n"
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
  Results results = {
      {"atime_a",
       {.violated = {"CleanNotBehind", "CrashSafe", "NoAtimeOnlySpinup",
                     "NoAtimeSpinupBeforeExpiry"},
        .maxima = {6, 6, 2, 1},
        .generated = 1,
        .distinct = 1,
        .reached = {"<<\"reached\", \"applied\", \"0\">>"}}},
  };
  ASSERT_OK_AND_ASSIGN(std::string text, FormatResults(results));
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
  Results results = {{"atime_a", {.reached = {"<<'x'>>"}}}};
  EXPECT_THAT(
      FormatResults(results),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("atime_a")));
}

}  // namespace
}  // namespace dcfs::atime_survey
