// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The badge over the line its job really printed (testdata/), over what else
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
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::FieldsAre;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::StartsWith;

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

TEST_F(BadgeProgramTest, TheFileIsWrittenAndNothingOnBadInput) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("badges"));
  std::string baseline = DataPath("coverage_baseline.txt");
  std::string out = absl::StrCat(directory, "/coverage.json");
  EXPECT_THAT(Run({"coverage", "--input", DataPath("coverage_gate.txt"),
                   "--baseline", baseline, "--out", out}),
              FieldsAre(0, ""));
  EXPECT_THAT(ScriptReadFile(out),
              IsOkAndHolds("{\"schemaVersion\":1,\"label\":\"coverage\","
                           "\"message\":\"lines 96.04% \\u00b7 branches "
                           "80.85%\",\"color\":\"green\"}\n"));
  std::string bad = absl::StrCat(directory, "/bad.json");
  EXPECT_THAT(Run({"coverage", "--input", DataPath("coverage_malformed.txt"),
                   "--baseline", baseline, "--out", bad}),
              FieldsAre(2, HasSubstr("no 'coverage_gate.sh: ")));
  EXPECT_THAT(ScriptReadFile(bad), Not(IsOk()));
}

TEST_F(BadgeProgramTest, WithoutAFileTheBadgeIsPrinted) {
  EXPECT_THAT(Run({"coverage", "--input", DataPath("coverage_gate.txt"),
                   "--baseline", DataPath("coverage_baseline.txt")}),
              FieldsAre(0, StartsWith("{\"schemaVersion\":1,")));
}

TEST_F(BadgeProgramTest, WrongArgumentsAreErrors) {
  std::string gate = DataPath("coverage_gate.txt");
  EXPECT_THAT(Run({}), FieldsAre(2, HasSubstr("usage: ")));
  EXPECT_THAT(Run({"coverage", "--input"}), FieldsAre(2, HasSubstr("usage: ")));
  EXPECT_THAT(Run({"coverage"}),
              FieldsAre(2, HasSubstr("coverage needs --input and --baseline")));
  EXPECT_THAT(Run({"coverage", "--input", gate}),
              FieldsAre(2, HasSubstr("coverage needs --input and --baseline")));
  EXPECT_THAT(Run({"coverage", "--other", gate}),
              FieldsAre(2, HasSubstr("no such flag: --other")));
  EXPECT_THAT(Run({"other", "--input", gate}),
              FieldsAre(2, HasSubstr("no such badge: other")));
  EXPECT_THAT(Run({"coverage", "--input", "/nonexistent/log"}),
              FieldsAre(2, HasSubstr("NOT_FOUND")));
}

TEST_F(BadgeProgramTest, AWriteThatFailsIsAnError) {
  std::vector<std::string> args = {"coverage", "--input",
                                   DataPath("coverage_gate.txt"), "--baseline",
                                   DataPath("coverage_baseline.txt")};
  EXPECT_THAT(Run(args, "/dev/full"),
              FieldsAre(2, HasSubstr("writing the badge failed")));
  args.insert(args.end(), {"--out", "/dev/full"});
  EXPECT_THAT(Run(args), FieldsAre(2, HasSubstr("badge_json: ")));
}

}  // namespace
}  // namespace dcfs
