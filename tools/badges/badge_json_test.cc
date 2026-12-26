// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Each badge over the line its job really printed (testdata/), over what else
// the line can say, and over an output without it.
#include "tools/badges/badge_json.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::FieldsAre;
using ::testing::HasSubstr;
using ::testing::Not;

std::string DataPath(std::string_view name) {
  return absl::StrCat(ScriptPathFromEnv("TESTDATA"), "/", name);
}

std::string Data(std::string_view name) {
  absl::StatusOr<std::string> text = ScriptReadFile(DataPath(name));
  EXPECT_THAT(text, IsOk());
  return *text;
}

testing::Matcher<absl::StatusOr<Badge>> IsError(std::string_view message) {
  return StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr(message));
}

TEST(CoverageBadgeTest, AtTheBaselineIsGreen) {
  EXPECT_THAT(
      CoverageBadge(Data("coverage_gate.txt"), Data("coverage_baseline.txt")),
      IsOkAndHolds(FieldsAre("lines 96.04% \u00b7 branches 80.85%", "green")));
}

TEST(CoverageBadgeTest, BelowTheBaselineIsRed) {
  EXPECT_THAT(
      CoverageBadge(Data("coverage_gate.txt"), "lines 96.50\nbranches 80.85\n"),
      IsOkAndHolds(FieldsAre("lines 96.04% \u00b7 branches 80.85%", "red")));
  EXPECT_THAT(
      CoverageBadge(Data("coverage_gate.txt"), "lines 96.04\nbranches 81.00\n"),
      IsOkAndHolds(FieldsAre("lines 96.04% \u00b7 branches 80.85%", "red")));
}

TEST(CoverageBadgeTest, AMissingValueIsAnError) {
  EXPECT_THAT(CoverageBadge(Data("coverage_malformed.txt"),
                            Data("coverage_baseline.txt")),
              IsError("no 'coverage_gate.sh: "));
  EXPECT_THAT(CoverageBadge(Data("coverage_gate.txt"), "branches 80.85\n"),
              IsError("no lines"));
  EXPECT_THAT(CoverageBadge(Data("coverage_gate.txt"), "lines 96.04\n"),
              IsError("no branches"));
}

TEST(ReproducibleBadgeTest, TheTwoVerdicts) {
  EXPECT_THAT(ReproducibleBadge(Data("reproducible_identical.txt")),
              IsOkAndHolds(FieldsAre("bit-identical", "green")));
  EXPECT_THAT(ReproducibleBadge(Data("reproducible_differs.txt")),
              IsOkAndHolds(FieldsAre("differs", "red")));
}

// What the script says at its end is what the badge looks for.
TEST(ReproducibleBadgeTest, TheScriptPrintsTheVerdictThatIsRead) {
  ASSERT_OK_AND_ASSIGN(std::string script,
                       ScriptReadFile(ScriptPathFromEnv("REPRODUCIBLE_BUILD")));
  std::string verdict;
  ASSERT_TRUE(RE2::PartialMatch(
      script, R"re((?m)^echo "(reproducible: .*)"$)re", &verdict));
  EXPECT_THAT(ReproducibleBadge(absl::StrCat(verdict, "\n")),
              IsOkAndHolds(FieldsAre("bit-identical", "green")));
}

TEST(ReproducibleBadgeTest, NoVerdictIsAnError) {
  EXPECT_THAT(ReproducibleBadge("make: *** [all] Error 1\n"),
              IsError("no reproducible verdict"));
}

TEST(MutationBadgeTest, TheRowOfAllGivesKilledOfTotal) {
  EXPECT_THAT(MutationBadge(Data("mutation_report.md")),
              IsOkAndHolds(FieldsAre("killed 2/4 (50%)", "blue")));
}

TEST(MutationBadgeTest, AHalfPercentIsRoundedToTheEvenNumber) {
  EXPECT_THAT(MutationBadge("| **all** | 1 | 7 | 0 | 0 | 0 | 0 | 8 |\n"),
              IsOkAndHolds(FieldsAre("killed 1/8 (12%)", "blue")));
  EXPECT_THAT(MutationBadge("| **all** | 3 | 5 | 0 | 0 | 0 | 0 | 8 |\n"),
              IsOkAndHolds(FieldsAre("killed 3/8 (38%)", "blue")));
}

TEST(MutationBadgeTest, ARotationReportSaysHowManyGroupsItRestsOn) {
  EXPECT_THAT(
      MutationBadge(absl::StrCat(Data("mutation_report.md"),
                                 "\nRests on 3 of 7 groups: 1, 2, 5.\n")),
      IsOkAndHolds(FieldsAre("killed 2/4 (50%), 3 of 7 groups", "blue")));
}

TEST(MutationBadgeTest, ARowThatIsNotSevenCountsIsAnError) {
  EXPECT_THAT(MutationBadge("| **all** | 0 | 0 | 0 | 0 | 0 | 0 | 0 |\n"),
              IsError("no mutant ran"));
  EXPECT_THAT(MutationBadge("| **all** | 1 | 2 | 3 |\n"),
              IsError("not six status counts"));
  EXPECT_THAT(MutationBadge("| **all** | 1 | - | 3 | 4 | 5 | 6 | 7 |\n"),
              IsError("no count:  - "));
  EXPECT_THAT(MutationBadge("| **all** | 1 | -2 | 3 | 4 | 5 | 6 | 7 |\n"),
              IsError("no count:  -2 "));
  EXPECT_THAT(MutationBadge("| status | 1 |\n"), IsError("row"));
}

TEST(TlcBadgeTest, ACompletedRunIsGreenWithItsDistinctStates) {
  EXPECT_THAT(
      TlcBadge(Data("tlc_completed.txt")),
      IsOkAndHolds(FieldsAre("1479307 states \u00b7 0 violations", "green")));
}

TEST(TlcBadgeTest, AViolationIsRed) {
  EXPECT_THAT(
      TlcBadge(Data("tlc_violation.txt")),
      IsOkAndHolds(FieldsAre("1479307 states \u00b7 violation", "red")));
}

TEST(TlcBadgeTest, ALogWithoutStatesOrVerdictIsAnError) {
  EXPECT_THAT(TlcBadge("Model checking completed. No error has been found.\n"),
              IsError("states generated"));
  EXPECT_THAT(TlcBadge("6 states generated, 4 distinct states found, 0 states "
                       "left on queue.\n"),
              IsError("neither"));
}

TEST(OsvBadgeTest, OnlyIgnoredFindingsIsGreen) {
  std::vector<std::string> scans = {Data("osv_clean.json")};
  EXPECT_THAT(
      OsvBadge(scans, Data("osv-scanner.toml")),
      IsOkAndHolds(FieldsAre(
          "0 vulnerabilities \u00b7 21 ignored until 2027-01-06", "green")));
}

TEST(OsvBadgeTest, AFindingThatIsNotIgnoredIsRed) {
  std::vector<std::string> scans = {Data("osv_clean.json"),
                                    Data("osv_found.json")};
  EXPECT_THAT(
      OsvBadge(scans, Data("osv-scanner.toml")),
      IsOkAndHolds(FieldsAre(
          "1 vulnerabilities \u00b7 21 ignored until 2027-01-06", "red")));
  EXPECT_THAT(
      OsvBadge(scans, ""),
      IsOkAndHolds(FieldsAre("2 vulnerabilities \u00b7 0 ignored", "red")));
}

TEST(OsvBadgeTest, TheEarliestDateIsShown) {
  std::vector<std::string> scans = {"{}"};
  EXPECT_THAT(
      OsvBadge(scans,
               "[[IgnoredVulns]]\nid = \"A\"\n"
               "ignoreUntil = 2027-03-10\n"
               "[[IgnoredVulns]]\nid = \"B\"\n"
               "ignoreUntil = 2027-02-01\n"
               "[[IgnoredVulns]]\nid = \"C\"\n"
               "ignoreUntil = 2027-03-01\n"),
      IsOkAndHolds(FieldsAre(
          "0 vulnerabilities \u00b7 3 ignored until 2027-02-01", "green")));
}

TEST(OsvBadgeTest, AScanThatIsNotTheScannersIsAnError) {
  for (const std::string &scan : {
           Data("osv_malformed.json"),
           std::string("[]"),
           std::string(R"({"results":null})"),
           std::string(R"({"results":[{"packages":3}]})"),
           std::string(
               R"({"results":[{"packages":[{"vulnerabilities":{}}]}]})"),
           std::string(
               R"({"results":[{"packages":[{"vulnerabilities":[{}]}]}]})"),
       }) {
    std::vector<std::string> scans = {scan};
    EXPECT_THAT(OsvBadge(scans, ""),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << scan;
  }
}

TEST(OsvBadgeTest, AConfigurationItCannotReadIsAnError) {
  std::vector<std::string> scans = {"{}"};
  EXPECT_THAT(OsvBadge(scans, "nonsense"), IsError("line 1"));
  EXPECT_THAT(OsvBadge(scans, "[[IgnoredVulns]]\nid = \"A\"\n"),
              IsError("needs an id and an ignoreUntil date: A"));
  EXPECT_THAT(OsvBadge(scans, "[[IgnoredVulns]]\nignoreUntil = 2027-03-01\n"),
              IsError("needs an id"));
}

TEST(EndpointJsonTest, IsTheSchemaInAscii) {
  EXPECT_EQ(EndpointJson("tlc", {.message = "1 \u00b7 2", .color = "red"}),
            R"({"schemaVersion":1,"label":"tlc","message":"1 \u00b7 2",)"
            "\"color\":\"red\"}\n");
}

class BadgeProgramTest : public testing::Test {
 protected:
  // Runs the program through a shell that sends its output to `redirect`.
  static ScriptOutcome Run(std::vector<std::string> args,
                           std::string_view redirect = "&1") {
    args.insert(args.begin(),
                {"-c", absl::StrCat(R"(exec "$0" "$@" >)", redirect),
                 ScriptPathFromEnv("BADGE_JSON")});
    absl::StatusOr<ScriptOutcome> outcome = RunScript("/bin/sh", args);
    EXPECT_THAT(outcome, IsOk());
    return *outcome;
  }
};

TEST_F(BadgeProgramTest, EveryKindIsWritten) {
  EXPECT_THAT(Run({"coverage", "--input", DataPath("coverage_gate.txt"),
                   "--baseline", DataPath("coverage_baseline.txt")}),
              FieldsAre(0, HasSubstr(R"("label":"coverage")")));
  EXPECT_THAT(Run({"mutation", "--input", DataPath("mutation_report.md")}),
              FieldsAre(0, HasSubstr(R"("label":"mutation")")));
  EXPECT_THAT(Run({"tlc", "--input", DataPath("tlc_completed.txt")}),
              FieldsAre(0, HasSubstr(R"("label":"tlc")")));
  EXPECT_THAT(Run({"osv", "--input", DataPath("osv_clean.json"), "--input",
                   DataPath("osv_found.json"), "--config",
                   DataPath("osv-scanner.toml")}),
              FieldsAre(0, HasSubstr("1 vulnerabilities \\u00b7 21 ignored")));
}

TEST_F(BadgeProgramTest, TheFileIsWrittenAndNothingOnBadInput) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("badges"));
  std::string out = absl::StrCat(directory, "/reproducible.json");
  EXPECT_THAT(Run({"reproducible", "--input",
                   DataPath("reproducible_identical.txt"), "--out", out}),
              FieldsAre(0, ""));
  EXPECT_THAT(ScriptReadFile(out),
              IsOkAndHolds("{\"schemaVersion\":1,\"label\":\"reproducible\","
                           "\"message\":\"bit-identical\","
                           "\"color\":\"green\"}\n"));
  std::string bad = absl::StrCat(directory, "/bad.json");
  EXPECT_THAT(Run({"reproducible", "--input",
                   DataPath("coverage_malformed.txt"), "--out", bad}),
              FieldsAre(2, HasSubstr("no reproducible verdict")));
  EXPECT_THAT(ScriptReadFile(bad), Not(IsOk()));
}

TEST_F(BadgeProgramTest, WrongArgumentsAreErrors) {
  std::string log = DataPath("tlc_completed.txt");
  EXPECT_THAT(Run({}), FieldsAre(2, HasSubstr("usage: ")));
  EXPECT_THAT(Run({"tlc", "--input"}), FieldsAre(2, HasSubstr("usage: ")));
  EXPECT_THAT(Run({"tlc"}), FieldsAre(2, HasSubstr("--input is needed")));
  EXPECT_THAT(Run({"tlc", "--input", log, "--input", log}),
              FieldsAre(2, HasSubstr("takes one --input")));
  EXPECT_THAT(Run({"osv", "--input", log}),
              FieldsAre(2, HasSubstr("osv needs --config")));
  EXPECT_THAT(Run({"coverage", "--input", log}),
              FieldsAre(2, HasSubstr("coverage needs --baseline")));
  EXPECT_THAT(Run({"tlc", "--other", log}),
              FieldsAre(2, HasSubstr("no such flag: --other")));
  EXPECT_THAT(Run({"other", "--input", log}),
              FieldsAre(2, HasSubstr("no such badge: other")));
  EXPECT_THAT(Run({"tlc", "--input", "/nonexistent/log"}),
              FieldsAre(2, HasSubstr("NOT_FOUND")));
}

TEST_F(BadgeProgramTest, AWriteThatFailsIsAnError) {
  std::string log = DataPath("tlc_completed.txt");
  EXPECT_THAT(Run({"tlc", "--input", log}, "/dev/full"),
              FieldsAre(2, HasSubstr("writing the badge failed")));
  EXPECT_THAT(Run({"tlc", "--input", log, "--out", "/dev/full"}),
              FieldsAre(2, HasSubstr("badge_json: ")));
}

}  // namespace
}  // namespace dcfs
