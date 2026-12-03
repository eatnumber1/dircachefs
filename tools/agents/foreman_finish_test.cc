// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The texts and command lines a run ends with (foreman_finish.h), against the
// shapes foreman.py wrote.
#include "tools/agents/foreman_finish.h"

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "google/protobuf/json/json.h"
#include "google/protobuf/struct.pb.h"
#include "gtest/gtest.h"
#include "tools/agents/foreman.pb.h"

namespace dcfs::foreman {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::StartsWith;

constexpr char kModel[] = "opencode-go/claude-haiku-5-5";

// The sums of testdata/opencode_run_ok.jsonl.
constexpr int64_t kInput = 6;
constexpr int64_t kOutput = 141;
constexpr int64_t kThinking = 59;
constexpr int64_t kCacheRead = 14735;
constexpr int64_t kCacheCreation = 216;
constexpr double kCost = 0.00024545;
constexpr double kDuration = 2.324;

Session Worker(const std::string &role = "single") {
  Session session;
  session.role = role;
  session.name = "worker";
  session.model = kModel;
  session.usage.set_input_tokens(kInput);
  session.usage.set_output_tokens(kOutput);
  session.usage.set_thinking_tokens(kThinking);
  session.usage.set_cache_read_tokens(kCacheRead);
  session.usage.set_cache_creation_tokens(kCacheCreation);
  session.usage.set_cost_usd(kCost);
  session.usage.set_duration_s(kDuration);
  return session;
}

// A turn whose stream lacked its figures.
Session Unknown(const std::string &model) {
  Session session;
  session.role = "review";
  session.name = "review1";
  session.model = model;
  return session;
}

google::protobuf::Struct Parse(const std::string &json) {
  google::protobuf::Struct parsed;
  EXPECT_THAT(google::protobuf::json::JsonStringToMessage(json, &parsed),
              IsOk());
  return parsed;
}

const google::protobuf::Struct &Object(const google::protobuf::Value &value) {
  return value.struct_value();
}

TEST(TokensJsonTest, ASessionRecordsItsFiguresAsForemanPyWroteThem) {
  ASSERT_OK_AND_ASSIGN(std::string json, TokensJson({Worker()}));
  google::protobuf::Struct tokens = Parse(json);

  const auto &session =
      Object(tokens.fields().at("sessions").list_value().values(0));
  EXPECT_EQ(session.fields().at("role").string_value(), "single");
  EXPECT_EQ(session.fields().at("name").string_value(), "worker");
  EXPECT_EQ(session.fields().at("model").string_value(), kModel);
  EXPECT_EQ(session.fields().at("backend").string_value(), "opencode");
  EXPECT_EQ(session.fields().at("requested_model").string_value(), kModel);
  EXPECT_EQ(session.fields().at("subagent_calls").number_value(), 0);
  EXPECT_DOUBLE_EQ(session.fields().at("duration_s").number_value(), 2.324);
  EXPECT_EQ(session.fields().at("cache_creation_tokens").number_value(), 216);
  EXPECT_DOUBLE_EQ(session.fields().at("cost_usd").number_value(), 0.00024545);
  const auto &usage = Object(session.fields().at("usage"));
  EXPECT_EQ(usage.fields().at("input_tokens").number_value(), 6);
  EXPECT_EQ(usage.fields().at("output_tokens").number_value(), 141);
  EXPECT_EQ(usage.fields().at("thinking_tokens").number_value(), 59);
  EXPECT_EQ(usage.fields().at("cache_read_tokens").number_value(), 14735);
  // Input plus output, as total_tokens is everywhere else.
  EXPECT_EQ(usage.fields().at("total_tokens").number_value(), 147);

  const auto &total = Object(tokens.fields().at("total"));
  EXPECT_EQ(total.fields().at("total_tokens").number_value(), 147);
  EXPECT_EQ(total.fields().at("cache_creation_tokens").number_value(), 216);
  EXPECT_DOUBLE_EQ(total.fields().at("cost_usd").number_value(), 0.00024545);
}

TEST(TokensJsonTest, TheTotalsAddTheSessions) {
  ASSERT_OK_AND_ASSIGN(std::string json,
                       TokensJson({Worker("worker"), Worker("review")}));
  google::protobuf::Struct tokens = Parse(json);
  const auto &total = Object(tokens.fields().at("total"));
  EXPECT_EQ(total.fields().at("input_tokens").number_value(), 12);
  EXPECT_EQ(total.fields().at("cache_creation_tokens").number_value(), 432);
}

// A figure unknown in any session is unknown in the total, never partial.
TEST(TokensJsonTest, AFigureUnknownInOneSessionIsNullInTheTotal) {
  ASSERT_OK_AND_ASSIGN(std::string json,
                       TokensJson({Worker("worker"), Unknown(kModel)}));
  google::protobuf::Struct tokens = Parse(json);
  const auto &review =
      Object(tokens.fields().at("sessions").list_value().values(1));
  EXPECT_TRUE(Object(review.fields().at("usage"))
                  .fields()
                  .at("input_tokens")
                  .has_null_value());
  EXPECT_TRUE(review.fields().at("cost_usd").has_null_value());
  const auto &total = Object(tokens.fields().at("total"));
  EXPECT_TRUE(total.fields().at("input_tokens").has_null_value());
  EXPECT_TRUE(total.fields().at("total_tokens").has_null_value());
  EXPECT_TRUE(total.fields().at("cost_usd").has_null_value());
}

TEST(TokensJsonTest, TheCallsTheCliRefusedAreListed) {
  Session session = Worker();
  session.denials = {R"(bash {"command": "cat x"})"};
  ASSERT_OK_AND_ASSIGN(std::string json, TokensJson({session}));
  google::protobuf::Struct tokens = Parse(json);
  const auto &recorded =
      Object(tokens.fields().at("sessions").list_value().values(0));
  EXPECT_EQ(recorded.fields()
                .at("permission_denials")
                .list_value()
                .values(0)
                .string_value(),
            "bash {\"command\": \"cat x\"}");
}

// A figure that JSON cannot carry is an error, not a document with a hole.
TEST(TokensJsonTest, AFigureThatIsNotFiniteIsAnError) {
  Session session = Worker();
  session.usage.set_duration_s(std::numeric_limits<double>::infinity());
  EXPECT_THAT(TokensJson({session}), Not(IsOk()));
}

SummaryInput Single() {
  SummaryInput input;
  input.step = "F1";
  input.lane = "/lanes/lane-1";
  input.branch = "topic";
  input.base = "main";
  input.mode = RUN_MODE_SINGLE;
  input.commits = "abc1234 1.1: work";
  input.uncommitted = "";
  input.sessions = {Worker()};
  return input;
}

TEST(SummaryTest, ARunNamesItsBranchItsCommitsAndWhatIsUncommitted) {
  std::string summary = SummaryMarkdown(Single());
  EXPECT_THAT(summary,
              StartsWith("# F1\n\nbranch topic in /lanes/lane-1, base main\n"));
  EXPECT_THAT(summary, HasSubstr("\n## commits\nabc1234 1.1: work\n"));
  EXPECT_THAT(summary, HasSubstr("\n## uncommitted\n"));
  EXPECT_THAT(summary, Not(HasSubstr("## error")));
  EXPECT_THAT(summary, Not(HasSubstr("## last review")));
}

TEST(SummaryTest, TheTokensAreATableWithATotalRowAndTheCost) {
  EXPECT_THAT(SummaryMarkdown(Single()),
              HasSubstr("\n## tokens\n"
                        "| role | model | input | output | thinking | cache "
                        "read | total |\n"
                        "|---|---|---|---|---|---|---|\n"
                        "| single | opencode-go/claude-haiku-5-5 | 6 | 141 | "
                        "59 | 14735 | 147 |\n"
                        "| total | | 6 | 141 | 59 | 14735 | 147 |\n"
                        "\n"
                        "cost $0.0002 (the CLI's list-price estimate)"));
}

TEST(SummaryTest, AnUnknownFigureIsShownAsUnknown) {
  SummaryInput input = Single();
  input.sessions = {Unknown(kModel)};
  std::string summary = SummaryMarkdown(input);
  EXPECT_THAT(summary, HasSubstr("| review | opencode-go/claude-haiku-5-5 | "
                                 "unknown | unknown | unknown | unknown | "
                                 "unknown |"));
  EXPECT_THAT(summary, HasSubstr("cost unknown (the CLI sent no result)"));
}

TEST(SummaryTest, AFailedRunSaysWhyRightAfterItsHeader) {
  SummaryInput input = Single();
  input.error = "the worker made no commit above main";
  EXPECT_THAT(SummaryMarkdown(input),
              HasSubstr("base main\n\n## error\nthe worker made no commit "
                        "above main\n\n## commits\n"));
}

TEST(SummaryTest, TheHistoryChecksAreASectionOfTheirOwn) {
  SummaryInput input = Single();
  input.checked_history = true;
  input.history = {"after worker: commit subjects ok; test first ok"};
  EXPECT_THAT(SummaryMarkdown(input),
              HasSubstr("\n## history check\n- after worker: commit subjects "
                        "ok; test first ok\n"));
}

TEST(SummaryTest, AnOrchestratedRunShowsTheLastLinesOfItsReview) {
  SummaryInput input = Single();
  input.mode = RUN_MODE_ORCHESTRATOR;
  input.last_review = "a finding";
  EXPECT_THAT(SummaryMarkdown(input),
              HasSubstr("\n## last review\na finding\n"));
}

// A read-only run has no branch or commits to show.
TEST(SummaryTest, AReadOnlyRunNamesItsDirectoryAndShowsNoCommits) {
  SummaryInput input = Single();
  input.mode = RUN_MODE_READ_ONLY;
  std::string summary = SummaryMarkdown(input);
  EXPECT_THAT(summary, StartsWith("# F1\n\nread-only run in /lanes/lane-1\n"));
  EXPECT_THAT(summary, Not(HasSubstr("## commits")));
  EXPECT_THAT(summary, Not(HasSubstr("## uncommitted")));
}

TEST(SummaryTest, TheCallsTheCliRefusedAreListed) {
  SummaryInput input = Single();
  input.sessions[0].denials = {R"(bash {"command": "cat x"})"};
  EXPECT_THAT(SummaryMarkdown(input),
              HasSubstr("\n## permission denials (calls the CLI refused)\n"
                        "- bash {\"command\": \"cat x\"}\n"));
}

// git's output ends with a newline; the summary shows it once.
TEST(SummaryTest, TheNewlinesAtTheEndOfGitsOutputAreTrimmed) {
  SummaryInput input = Single();
  input.commits = "abc1234 1.1: work\n";
  input.uncommitted = " M x.cc\n\n";
  EXPECT_THAT(SummaryMarkdown(input),
              HasSubstr("\n## commits\nabc1234 1.1: work\n\n## uncommitted\n"
                        " M x.cc\n\n## tokens\n"));
}

// foreman.py generate_summary keeps the last 40 lines of the last review.
constexpr int kReviewLinesKept = 40;

TEST(SummaryTest, TheReviewKeepsOnlyItsLastLines) {
  SummaryInput input = Single();
  input.mode = RUN_MODE_ORCHESTRATOR;
  for (int line = 1; line <= kReviewLinesKept + 1; ++line) {
    absl::StrAppend(&input.last_review, "finding ", line, "\n");
  }
  std::string summary = SummaryMarkdown(input);
  EXPECT_THAT(summary, Not(HasSubstr("finding 1\n")));
  EXPECT_THAT(summary, HasSubstr("\n## last review\nfinding 2\n"));
  EXPECT_THAT(summary, HasSubstr("finding 41\n\n## tokens"));
}

TEST(ReportTest, IsTheWorkersTextLessItsJobCompleteLine) {
  EXPECT_EQ(ReportMarkdown("The file contains: alpha\n\nJOB-COMPLETE\n"),
            "The file contains: alpha\n\n");
  EXPECT_EQ(ReportMarkdown("a\n  JOB-COMPLETE  \nb\n"), "a\nb\n");
  EXPECT_EQ(ReportMarkdown("not JOB-COMPLETE yet\n"), "not JOB-COMPLETE yet\n");
  // A last line with no newline is kept, or dropped, as the others are.
  EXPECT_EQ(ReportMarkdown("a\nb"), "a\nb");
  EXPECT_EQ(ReportMarkdown("a\nJOB-COMPLETE"), "a\n");
  // Matched emphasis around the marker is still the marker.
  EXPECT_EQ(ReportMarkdown("a\n**JOB-COMPLETE**\n"), "a\n");
  EXPECT_EQ(ReportMarkdown("a\n`JOB-COMPLETE`\n"), "a\n");
  EXPECT_EQ(ReportMarkdown("a\n**JOB-COMPLETE*\n"), "a\n**JOB-COMPLETE*\n");
}

LedgerInput Ledger() {
  LedgerInput input;
  input.dashboard_lanes_cmd = {"python3", "-I", "/m/dashboard_lanes.py"};
  input.step = "F1";
  input.mode = RUN_MODE_SINGLE;
  input.sessions = {Worker()};
  return input;
}

TEST(LedgerTest, OneRowIsTheCommandForemanPyRan) {
  EXPECT_THAT(LedgerCommands(Ledger()),
              ElementsAre(ElementsAre(
                  "python3", "-I", "/m/dashboard_lanes.py", "ledger", "add",
                  "step=F1", "agent=opencode", absl::StrCat("model=", kModel),
                  // total tokens, cache reads and cache creation
                  "tokens=15098", "duration_s=2", "input_tokens=6",
                  "output_tokens=141", "cache_read_tokens=14735", "rounds=0",
                  absl::StrCat("notes=foreman mode=single; worker=147; "
                               "cost_usd=0.0002; requested=",
                               kModel),
                  "cache_creation_tokens=216")));
}

// Python's round(cost, 4) rounds a tie to the even digit; 1/32 and 5/32 are
// exact in binary, so each is a tie in the scaled cost as well (312.5 and
// 1562.5), and the digit below each is even, where half-away-from-zero goes up.
constexpr double kTieAt312 = 0.03125;
constexpr double kTieAt1562 = 0.15625;

TEST(LedgerTest, ACostThatIsATieAtTheFourthPlaceRoundsToTheEvenDigit) {
  LedgerInput input = Ledger();
  input.sessions[0].usage.set_cost_usd(kTieAt312);
  EXPECT_THAT(
      LedgerCommands(input).at(0),
      testing::Contains(absl::StrCat("notes=foreman mode=single; worker=147; "
                                     "cost_usd=0.0312; requested=",
                                     kModel)));
  input.sessions[0].usage.set_cost_usd(kTieAt1562);
  EXPECT_THAT(
      LedgerCommands(input).at(0),
      testing::Contains(absl::StrCat("notes=foreman mode=single; worker=147; "
                                     "cost_usd=0.1562; requested=",
                                     kModel)));
}

// Doubles that are not on the tie their decimal spelling names: 0.00035 is a
// little below 3.5e-4 (Python's round(0.00035, 4) is 0.0003) and 0.00025 a
// little above 2.5e-4 (round(0.00025, 4) is 0.0003), yet each times 10^4 is
// exactly 3.5 and 2.5 in a double, so rounding the product to even gives
// 0.0004 and 0.0002.
constexpr double kJustBelowATie = 0.00035;
constexpr double kJustAboveATie = 0.00025;

TEST(LedgerTest, ACostNotOnATieRoundsByItsExactValueAsPythonDoes) {
  LedgerInput input = Ledger();
  input.sessions[0].usage.set_cost_usd(kJustBelowATie);
  EXPECT_THAT(
      LedgerCommands(input).at(0),
      testing::Contains(absl::StrCat("notes=foreman mode=single; worker=147; "
                                     "cost_usd=0.0003; requested=",
                                     kModel)));
  input.sessions[0].usage.set_cost_usd(kJustAboveATie);
  EXPECT_THAT(
      LedgerCommands(input).at(0),
      testing::Contains(absl::StrCat("notes=foreman mode=single; worker=147; "
                                     "cost_usd=0.0003; requested=",
                                     kModel)));
}

// Python prints the rounded cost with the digits that tell it apart, however
// many (123.4567, not the six significant digits of 123.457), and a whole
// number with ".0".
constexpr double kBigCost = 123.45671;
constexpr double kWholeCost = 2;

TEST(LedgerTest, ACostIsPrintedWithAllItsDigitsAsPythonDoes) {
  LedgerInput input = Ledger();
  input.sessions[0].usage.set_cost_usd(kBigCost);
  EXPECT_THAT(
      LedgerCommands(input).at(0),
      testing::Contains(absl::StrCat("notes=foreman mode=single; worker=147; "
                                     "cost_usd=123.4567; requested=",
                                     kModel)));
  input.sessions[0].usage.set_cost_usd(kWholeCost);
  EXPECT_THAT(
      LedgerCommands(input).at(0),
      testing::Contains(absl::StrCat("notes=foreman mode=single; worker=147; "
                                     "cost_usd=2.0; requested=",
                                     kModel)));
}

TEST(LedgerTest, AnUnknownCountIsLeftEmptyNeverWrittenAsZero) {
  LedgerInput input = Ledger();
  input.sessions = {Unknown(kModel)};
  std::vector<std::string> argv = LedgerCommands(input).at(0);
  EXPECT_THAT(argv, testing::Contains("tokens="));
  EXPECT_THAT(argv, testing::Contains("input_tokens="));
  EXPECT_THAT(argv, testing::Contains("cache_creation_tokens="));
  EXPECT_THAT(argv, testing::Contains(absl::StrCat(
                        "notes=foreman mode=single; review1=unknown; "
                        "cost_usd=unknown; requested=",
                        kModel)));
}

TEST(LedgerTest, AFailedRunAndItsParentAreInTheNotes) {
  LedgerInput input = Ledger();
  input.failed = true;
  input.parent = "F9";
  input.mode = RUN_MODE_READ_ONLY;
  EXPECT_THAT(LedgerCommands(input).at(0),
              testing::Contains(absl::StrCat(
                  "notes=foreman mode=read-only; parent=F9; worker=147; "
                  "cost_usd=0.0002; requested=",
                  kModel, "; failed")));
}

TEST(LedgerTest, SessionsOfOneModelShareARow) {
  LedgerInput input = Ledger();
  input.mode = RUN_MODE_ORCHESTRATOR;
  input.rounds = 1;
  Session review = Worker("review");
  review.name = "review1";
  input.sessions = {Worker("worker"), review};
  std::vector<std::vector<std::string>> rows = LedgerCommands(input);
  ASSERT_EQ(rows.size(), 1);
  EXPECT_THAT(rows[0], testing::Contains(absl::StrCat(
                           "notes=foreman mode=orchestrator; worker=147; "
                           "review1=147; cost_usd=0.0005; requested=",
                           kModel)));
  EXPECT_THAT(rows[0], testing::Contains("input_tokens=12"));
}

// Review spend is not charged to the worker's model, and the rounds go on the
// first row only.
TEST(LedgerTest, ASessionOfAnotherModelHasARowOfItsOwn) {
  LedgerInput input = Ledger();
  input.mode = RUN_MODE_ORCHESTRATOR;
  input.rounds = 1;
  Session review = Worker("review");
  review.name = "review1";
  review.model = "opencode-go/other";
  input.sessions = {Worker("worker"), review};
  std::vector<std::vector<std::string>> rows = LedgerCommands(input);
  ASSERT_EQ(rows.size(), 2);
  EXPECT_THAT(rows[0], testing::Contains(absl::StrCat("model=", kModel)));
  EXPECT_THAT(rows[0], testing::Contains("rounds=1"));
  EXPECT_THAT(rows[1], testing::Contains("model=opencode-go/other"));
  EXPECT_THAT(rows[1], testing::Contains("rounds=0"));
}

}  // namespace
}  // namespace dcfs::foreman
