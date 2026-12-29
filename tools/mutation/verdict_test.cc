// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/verdict.h"

#include <cstddef>
#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "bedrock/testonly/case_name.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/program_host.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::EndsWith;
using ::testing::IsEmpty;
using ::testing::SizeIs;

Verdict Killed(std::string_view test) {
  return {.status = MutantStatus::kKilled, .killer = std::string(test)};
}

TEST(FailedTestsTest, ReadsBazelsLines) {
  EXPECT_THAT(
      FailedTests("FAIL: //a:x (see log)\nPASSED //a:y\nTIMEOUT: //a:z (l)\n"),
      ElementsAre("//a:x", "//a:z"));
}

TEST(JudgeCppTest, TellsAKillFromASurvivor) {
  EXPECT_EQ(JudgeCpp({.exit_code = 0}, "dcfs/a.cc"),
            Verdict{.status = MutantStatus::kSurvived});
  EXPECT_EQ(
      JudgeCpp({.exit_code = 3, .output = "FAIL: //a:x (l)\n"}, "dcfs/a.cc"),
      Killed("//a:x"));
  EXPECT_EQ(JudgeCpp({.exit_code = 3, .output = "no test"}, "dcfs/a.cc"),
            Killed(""));
}

TEST(JudgeCppTest, ABuildErrorIsInvalidOnlyInTheMutatedFile) {
  EXPECT_EQ(JudgeCpp({.exit_code = 1,
                      .output = "dcfs/a.cc:1:20: error: expected expression\n"},
                     "dcfs/a.cc")
                .status,
            MutantStatus::kInvalid);
  EXPECT_EQ(JudgeCpp({.exit_code = 1, .output = "other/b.cc:3:1: error: boom"},
                     "dcfs/a.cc")
                .status,
            MutantStatus::kError);
  EXPECT_EQ(JudgeCpp({.exit_code = 2}, "dcfs/a.cc").status,
            MutantStatus::kError);
  EXPECT_EQ(JudgeCpp({.exit_code = kOutOfTime}, "dcfs/a.cc").status,
            MutantStatus::kError);
}

// What Bazel prints of the failed test NAME of //formal, whose log has `text`.
ProgramOutcome FailedModel(std::string_view name, std::string_view text) {
  constexpr int kTestsFailed = 3;
  return {.exit_code = kTestsFailed,
          .output = absl::StrCat(
              "FAIL: //formal:", name, " (see x)\nTest output for //formal:",
              name, ":\nTLC2 Version 2.19\n", text,
              "\nTest output for //z:z:", "\nError: of another test\n")};
}

TEST(JudgeTlaTest, AllPassingSurvives) {
  EXPECT_EQ(JudgeTla({.exit_code = 0}).status, MutantStatus::kSurvived);
}

class JudgeTlaFailureTest
    : public testing::TestWithParam<bedrock::NamedInput<std::string_view>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(JudgeTlaFailureTest, Kills) {
  EXPECT_EQ(JudgeTla(FailedModel("small_test", GetParam().input)),
            Killed("//formal:small_test"));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, JudgeTlaFailureTest,
    testing::Values(
        bedrock::NamedInput<std::string_view>{
            "AViolationWhereNoneIsExpectedKills",
            "Error: Invariant TriState is violated.\n"
            "tlc_test: TLC exited with status 12\n"
            "tlc_test: FAIL: expected TLC to find no error"},
        bedrock::NamedInput<std::string_view>{
            "ADeadlockKills",
            "Error: Deadlock reached.\n"
            "tlc_test: TLC exited with status 11"}),
    bedrock::CaseName());

TEST(JudgeTlaTest, AKnownBugThatNoLongerFailsKills) {
  EXPECT_EQ(
      JudgeTla(FailedModel("known_bug_x_test",
                           "Model checking completed. No error has been found."
                           "\ntlc_test: TLC exited with status 0\n"
                           "tlc_test: FAIL: expected TLC to report one")),
      Killed("//formal:known_bug_x_test"));
}

TEST(TlcFailureTest, NamesTheStatusIfNoLineTellsWhy) {
  EXPECT_EQ(TlcFailure("FAIL: //formal:a\ntlc_test: TLC exited with status 9"),
            "TLC exited with status 9");
  EXPECT_THAT(TlcFailure("nothing ran"), IsEmpty());
  // The time was over in no action that is named.
  EXPECT_THAT(TlcFailure("tlc_run: TLC did not end by itself within 9 s"),
              IsEmpty());
}

TEST(JudgeTlaTest, AStatusOfAnErrorIsInvalid) {
  for (int status : {75, 255, 1}) {
    ProgramOutcome outcome = FailedModel(
        "small_test", absl::StrCat("Error: Evaluating something failed.\n"
                                   "tlc_test: TLC exited with status ",
                                   status));
    EXPECT_EQ(JudgeTla(outcome), Verdict{.status = MutantStatus::kInvalid})
        << status;
    EXPECT_EQ(TlcFailure(outcome.output),
              "Error: Evaluating something failed.");
  }
}

TEST(JudgeTlaTest, AParseErrorWithoutAStatusIsInvalid) {
  for (std::string_view text :
       {"Fatal errors while parsing TLA+ spec in file dcfs",
        "Parsing or semantic analysis failed.",
        "Error: Successor state is not completely specified",
        "Error: TLC threw an unexpected exception."}) {
    ProgramOutcome outcome = FailedModel("trace_x_test", text);
    EXPECT_EQ(JudgeTla(outcome), Verdict{.status = MutantStatus::kInvalid});
    EXPECT_EQ(TlcFailure(outcome.output), text);
  }
}

TEST(JudgeTlaTest, TheWordsOfAViolationAreNoError) {
  ProgramOutcome outcome =
      FailedModel("trace_x_test",
                  "Error: Invariant A is violated.\n"
                  "Error: The behavior up to this point is:\n"
                  "Error: Temporal properties were violated.\n"
                  "Error: Action property B is violated.");
  EXPECT_EQ(JudgeTla(outcome), Killed("//formal:trace_x_test"));
  EXPECT_THAT(TlcFailure(outcome.output), IsEmpty());
}

TEST(JudgeTlaTest, ATimeoutKills) {
  EXPECT_EQ(JudgeTla({.exit_code = 3,
                      .output = "TIMEOUT: //formal:large_x_test (see x)\n"}),
            Killed("//formal:large_x_test"));
}

TEST(JudgeTlaTest, AModelThatTakesTooLongKills) {
  ProgramOutcome outcome = {
      .exit_code = 1,
      .output =
          "ERROR: /r/formal/BUILD.bazel:87:9: Checking the model of "
          "//formal:small_test failed: (Exit 1): java failed\n"
          "tlc_run: TLC did not end by itself within 300 s: exit "
          "status 137\n"};
  EXPECT_EQ(JudgeTla(outcome), Killed("//formal:small_test"));
  EXPECT_TRUE(NeedsConfirming(MutantLanguage::kTla, outcome.output));
  // A TLC that something else ended tells nothing of the mutant.
  outcome.output = absl::StrReplaceAll(outcome.output, {{" within 300 s", ""}});
  EXPECT_EQ(JudgeTla(outcome).status, MutantStatus::kError);
}

// TLC ends as if it were killed when a first state lacks a variable's value, so
// the model has no result: the mutant is no model. No proof, and none was
// tried: the words are those that TLC prints.
TEST(JudgeTlaTest, AFirstStateWithoutAValueIsInvalid) {
  ProgramOutcome outcome = {
      .exit_code = 1,
      .output =
          "ERROR: /r/formal/BUILD.bazel:87:9: Checking the model of "
          "//formal:small_test failed: (Exit 1): java failed\n"
          "tlc_run: TLC did not end by itself: exit status 255\n"
          "Computing initial states...\n"
          "Error: current state is not a legal state\n"
          "While working on the initial state:\n"};
  EXPECT_EQ(JudgeTla(outcome), Verdict{.status = MutantStatus::kInvalid});
  EXPECT_EQ(TlcFailure(outcome.output),
            "Error: current state is not a legal state");
}

TEST(JudgeTlaTest, AFailedBuildIsAnError) {
  EXPECT_EQ(JudgeTla({.exit_code = 1, .output = "ERROR: no such package"}),
            Verdict{});
  EXPECT_EQ(JudgeTla({.exit_code = 2}), Verdict{});
}

TEST(NeedsConfirmingTest, OfTlaOnlyATimeLimit) {
  EXPECT_TRUE(NeedsConfirming(MutantLanguage::kTla, "TIMEOUT: //a:b (x)"));
  EXPECT_FALSE(NeedsConfirming(MutantLanguage::kTla, "FAIL: //a:b (x)"));
  EXPECT_TRUE(NeedsConfirming(MutantLanguage::kCpp, "FAIL: //a:b (x)"));
}

TEST(TailOfTest, CutsTheBeginning) {
  EXPECT_EQ(TailOf("short"), "short");
  constexpr size_t kLength = 4000;
  std::string tail = TailOf(absl::StrCat(std::string(kLength, 'x'), "end"));
  EXPECT_THAT(tail, SizeIs(1500));
  EXPECT_THAT(tail, EndsWith("xend"));
}

}  // namespace
}  // namespace dcfs
