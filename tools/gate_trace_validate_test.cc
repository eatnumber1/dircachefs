// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/gate_trace_validate.h"

#include <fcntl.h>

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Pair;
using ::testing::UnorderedElementsAre;

// The states TlcOutput's coverage lines give T_Launch and T_Spawn: the first
// number after each line's colon (distinct:generated).
constexpr int64_t kLaunchStates = 3;
constexpr int64_t kSpawnStates = 2;

// The lines of kTrace, and the depth TLC reports for a trace it explains whole
// (one more).
constexpr int64_t kEvents = 2;
constexpr int64_t kValidDepth = kEvents + 1;

// chosen: a depth past the end of kTrace.
constexpr int64_t kDepthPastTheTrace = 9;

// What the tally tests say a trace's length is: only the messages show it.
constexpr int64_t kTallyEvents = 4;

// TLC's exit status for an error in the specification or its configuration
// ("75 and up", third_party/tlaplus/tlc_test_runner.sh.tpl), and for a
// violated invariant (12, the same file).
constexpr int kTlcSpecError = 75;
constexpr int kTlcInvariantStatus = 12;

// chosen: more lines than the tail of an error keeps, so the first ones are
// left out.
constexpr int kLinesOfOutput = 60;

// What TLC prints for a search that ended at `depth`, with the coverage of
// two actions (distinct:generated states each), a state of the model's own
// (not an action of the trace) and a line that says nothing.
std::string TlcOutput(int64_t depth) {
  return absl::StrCat(
      "Loading TLC\n"
      "<T_Launch line 96, col 1 to line 96, col 20 of module GateTrace>: 3:5\n"
      "<T_Spawn line 100, col 1 to line 111, col 12 of module GateTrace>: 2:2\n"
      "<Init line 64, col 1 to line 64, col 20 of module GateTrace>: 1:1\n"
      "The depth of the complete state graph search is ",
      depth, ".\n");
}

constexpr std::string_view kFirstEvent = R"({"ev":"a"})";
constexpr std::string_view kSecondEvent = R"({"ev":"b"})";
constexpr std::string_view kTrace = R"({"ev":"a"}
{"ev":"b"}
)";

absl::Status WriteFile(const std::string &path, std::string_view bytes) {
  // chosen: owner-only fixture files; the contents read do not depend on it.
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   backing::BackingOpenat(DirFd::Cwd(), path,
                                          O_WRONLY | O_CREAT | O_TRUNC, 0600));
  ASSIGN_OR_RETURN(size_t written,
                   backing::BackingWrite(fd, bytes.data(), bytes.size()));
  if (written != bytes.size()) return absl::InternalError("short write");
  return absl::OkStatus();
}

TEST(FilesTest, ReadFileAndListDirectory) {
  std::string directory = absl::StrCat(testing::TempDir(), "/traces");
  // chosen: owner-only fixture directory.
  ASSERT_THAT(syscalls::mkdir(directory, 0700), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(directory, "/b.jsonl"), "x\n"), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(directory, "/a.jsonl"), ""), IsOk());
  EXPECT_THAT(ListDirectoryNames(directory),
              IsOkAndHolds(ElementsAre("a.jsonl", "b.jsonl")));
  EXPECT_THAT(ReadTraceFile(absl::StrCat(directory, "/b.jsonl")),
              IsOkAndHolds("x\n"));
  EXPECT_THAT(ReadTraceFile(absl::StrCat(directory, "/missing")),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(ListDirectoryNames(absl::StrCat(directory, "/missing")),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST(EnvironmentValueTest, FindsAnEntryByItsWholeName) {
  // The entries end in NUL, which a literal's string_view would cut short.
  std::string entries =
      absl::StrCat("A=1", std::string(1, '\0'), "TEST_TMPDIR=/t",
                   std::string(1, '\0'), "TMP=x", std::string(1, '\0'));
  EXPECT_EQ(EnvironmentValue(entries, "TEST_TMPDIR"), "/t");
  EXPECT_EQ(EnvironmentValue(entries, "TMP"), "x");
  EXPECT_EQ(EnvironmentValue(entries, "TEST"), "");
  EXPECT_EQ(EnvironmentValue(entries, "MISSING"), "");
}

TEST(ParseOptionsTest, ReadsEveryKey) {
  EXPECT_THAT(
      ParseGateTraceOptions("test=t\ntest_filter=a\ntest_filter=b\njava=j\n"
                            "classpath=c\nspec_dir=s\nactions=m\ncfg=x\n"
                            "reject_trace=r\nreject_event=e\n"),
      IsOkAndHolds(testing::AllOf(
          testing::Field(&GateTraceOptions::test, "t"),
          testing::Field(&GateTraceOptions::test_filters,
                         ElementsAre("a", "b")),
          testing::Field(&GateTraceOptions::java, "j"),
          testing::Field(&GateTraceOptions::classpath, "c"),
          testing::Field(&GateTraceOptions::spec_dir, "s"),
          testing::Field(&GateTraceOptions::actions, "m"),
          testing::Field(&GateTraceOptions::cfg, "x"),
          testing::Field(&GateTraceOptions::reject_trace, "r"),
          testing::Field(&GateTraceOptions::reject_event, "e"))));
}

TEST(ParseOptionsTest, TheSpecModelAndTraceVariableAreTheGatesByDefault) {
  EXPECT_THAT(ParseGateTraceOptions("test=t\njava=j\nclasspath=c\nspec_dir=s\n"
                                    "actions=m\n"),
              IsOkAndHolds(testing::AllOf(
                  testing::Field(&GateTraceOptions::spec, "GateTrace"),
                  testing::Field(&GateTraceOptions::model, "gate"),
                  testing::Field(&GateTraceOptions::trace_env,
                                 "DCFS_BAZEL_GATE_TRACE_DIR"))));
}

TEST(ParseOptionsTest, ReadsTheSpecModelAndTraceVariableOfAnotherModel) {
  EXPECT_THAT(
      ParseGateTraceOptions("test=t\njava=j\nclasspath=c\nspec_dir=s\n"
                            "actions=m\nspec=MergeTrace\nmodel=mergegate\n"
                            "trace_env=DCFS_MERGE_TRACE_DIR\n"),
      IsOkAndHolds(
          testing::AllOf(testing::Field(&GateTraceOptions::spec, "MergeTrace"),
                         testing::Field(&GateTraceOptions::model, "mergegate"),
                         testing::Field(&GateTraceOptions::trace_env,
                                        "DCFS_MERGE_TRACE_DIR"))));
}

TEST(ParseOptionsTest, RefusesAMissingKeyAnUnknownKeyAndAStrayLine) {
  EXPECT_THAT(ParseGateTraceOptions("test=t\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("missing key: java")));
  EXPECT_THAT(ParseGateTraceOptions("bogus=1\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("unknown key: bogus")));
  EXPECT_THAT(ParseGateTraceOptions("no equals sign\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("not key=value: no equals sign")));
}

TEST(JudgeTest, ADepthOfEventsPlusOneIsValid) {
  TraceResult result = JudgeTrace(0, TlcOutput(kValidDepth), kTrace);
  EXPECT_EQ(result.verdict, TraceVerdict::kValid);
  EXPECT_THAT(result.taken,
              UnorderedElementsAre(Pair("T_Launch", kLaunchStates),
                                   Pair("T_Spawn", kSpawnStates)));
}

TEST(JudgeTest, ALowerDepthNamesTheFirstEventTheModelCannotExplain) {
  TraceResult result = JudgeTrace(0, TlcOutput(kEvents), kTrace);
  EXPECT_EQ(result.verdict, TraceVerdict::kUnexplained);
  EXPECT_EQ(result.depth, kEvents);
  EXPECT_EQ(result.event, kSecondEvent);
  EXPECT_EQ(result.previous, kFirstEvent);
  // The actions it did take count: the trace is invalid, not empty.
  EXPECT_THAT(result.taken, Not(IsEmpty()));
}

TEST(JudgeTest, TheFirstEventHasNoPredecessor) {
  TraceResult result = JudgeTrace(0, TlcOutput(1), kTrace);
  EXPECT_EQ(result.verdict, TraceVerdict::kUnexplained);
  EXPECT_EQ(result.event, kFirstEvent);
  EXPECT_EQ(result.previous, "");
}

TEST(JudgeTest, ADepthPastTheTraceNamesNoEvent) {
  TraceResult result = JudgeTrace(0, TlcOutput(kDepthPastTheTrace), kTrace);
  EXPECT_EQ(result.verdict, TraceVerdict::kUnexplained);
  EXPECT_EQ(result.event, "");
}

TEST(JudgeTest, AnInvariantViolationIsNamed) {
  TraceResult result = JudgeTrace(
      kTlcInvariantStatus,
      "Loading\nError: Invariant NoLeakedUnit is violated.\nState 1\n", kTrace);
  EXPECT_EQ(result.verdict, TraceVerdict::kInvariant);
  EXPECT_EQ(result.event, "Error: Invariant NoLeakedUnit is violated.");
  EXPECT_THAT(result.taken, IsEmpty());
}

TEST(JudgeTest, AnInvariantViolationWithoutTheLineNamesNothing) {
  TraceResult result =
      JudgeTrace(kTlcInvariantStatus, "something else\n", kTrace);
  EXPECT_EQ(result.verdict, TraceVerdict::kInvariant);
  EXPECT_EQ(result.event, "");
}

TEST(JudgeTest, AFailureOfTlcKeepsTheEndOfItsOutput) {
  std::string output = "Loading TLC\nParsing file m\nSemantic processing\n";
  for (int i = 0; i < kLinesOfOutput; ++i) {
    absl::StrAppend(&output, "line ", i, "\n");
  }
  TraceResult result = JudgeTrace(kTlcSpecError, output, kTrace);
  EXPECT_EQ(result.verdict, TraceVerdict::kError);
  EXPECT_EQ(result.tlc_status, kTlcSpecError);
  EXPECT_THAT(result.event,
              HasSubstr(absl::StrCat("line ", kLinesOfOutput - 1)));
  EXPECT_THAT(result.event, Not(HasSubstr("line 5\n")));
  EXPECT_THAT(result.event, Not(HasSubstr("Loading")));
}

TEST(JudgeTest, ARunWithoutADepthIsAnErrorEvenAtStatusZero) {
  EXPECT_EQ(JudgeTrace(0, "nothing\n", kTrace).verdict, TraceVerdict::kError);
}

TraceResult Result(TraceVerdict verdict) {
  TraceResult result{.verdict = verdict, .tlc_status = 0, .depth = kEvents};
  result.event = kSecondEvent;
  result.previous = kFirstEvent;
  result.taken = {{"T_Launch", kLaunchStates}};
  return result;
}

TEST(TallyTest, ValidTracesPassWhenTheMapIsComplete) {
  TraceTally tally("", "");
  EXPECT_THAT(tally.Add("one", kEvents, Result(TraceVerdict::kValid)),
              HasSubstr("valid: one (2 events)"));
  EXPECT_THAT(tally.Summary(), HasSubstr("T_Launch 3"));
  EXPECT_THAT(tally.Summary(), HasSubstr("1 valid, 0 invalid, 0 TLC errors"));
  std::string verdict;
  EXPECT_TRUE(tally.Passed({}, &verdict));
  EXPECT_THAT(verdict, HasSubstr("PASS"));
}

TEST(TallyTest, AnUnexplainedTraceFails) {
  TraceTally tally("", "");
  std::string said =
      tally.Add("one", kTallyEvents, Result(TraceVerdict::kUnexplained));
  EXPECT_THAT(said, HasSubstr("INVALID: one: the model explains 1 of 4"));
  EXPECT_THAT(said, HasSubstr(absl::StrCat("after: ", kFirstEvent)));
  std::string verdict;
  EXPECT_FALSE(tally.Passed({}, &verdict));
  EXPECT_THAT(verdict, HasSubstr("FAIL"));
}

TEST(TallyTest, AnInvariantViolationFails) {
  TraceTally tally("", "");
  TraceResult result = Result(TraceVerdict::kInvariant);
  result.event = "Error: Invariant X is violated.";
  EXPECT_THAT(tally.Add("one", kTallyEvents, result),
              HasSubstr("INVALID: one: Error: Invariant X is violated."));
  std::string verdict;
  EXPECT_FALSE(tally.Passed({}, &verdict));
}

TEST(TallyTest, ATlcErrorFails) {
  TraceTally tally("", "");
  TraceResult result = Result(TraceVerdict::kError);
  result.tlc_status = kTlcSpecError;
  EXPECT_THAT(tally.Add("one", kTallyEvents, result),
              HasSubstr("ERROR: TLC failed on one (exit status 75)"));
  std::string verdict;
  EXPECT_FALSE(tally.Passed({}, &verdict));
  EXPECT_THAT(tally.Summary(), HasSubstr("1 TLC errors"));
}

TEST(TallyTest, NoTraceFails) {
  TraceTally tally("", "");
  std::string verdict;
  EXPECT_FALSE(tally.Passed({}, &verdict));
}

TEST(TallyTest, AGapInTheMapFails) {
  TraceTally tally("", "");
  tally.Add("one", kEvents, Result(TraceVerdict::kValid));
  std::string verdict;
  EXPECT_FALSE(tally.Passed({"T_Launch is not in the map"}, &verdict));
  EXPECT_THAT(verdict, HasSubstr("FAIL: T_Launch is not in the map"));
}

TEST(TallyTest, TheRejectedTraceMustBeRejectedAtTheEventAsked) {
  TraceTally tally("one", std::string(kSecondEvent));
  EXPECT_THAT(
      tally.Add("one", kTallyEvents, Result(TraceVerdict::kUnexplained)),
      HasSubstr("rejected: one: the model explains 1 of 4"));
  std::string verdict;
  EXPECT_TRUE(tally.rejecting());
  EXPECT_TRUE(tally.Passed({}, &verdict));
  EXPECT_THAT(verdict, HasSubstr("PASS: one was rejected as expected"));
}

TEST(TallyTest, AnInvariantMayRejectTheTraceToo) {
  TraceTally tally("one", "Invariant X is violated");
  TraceResult result = Result(TraceVerdict::kInvariant);
  result.event = "Error: Invariant X is violated.";
  EXPECT_THAT(tally.Add("one", kTallyEvents, result),
              HasSubstr("rejected: one: Error: Invariant X"));
  std::string verdict;
  EXPECT_TRUE(tally.Passed({}, &verdict));
}

TEST(TallyTest, ARejectionForAnotherReasonFails) {
  TraceTally tally("one", "elsewhere");
  tally.Add("one", kTallyEvents, Result(TraceVerdict::kUnexplained));
  std::string verdict;
  EXPECT_FALSE(tally.Passed({}, &verdict));
  EXPECT_THAT(verdict,
              HasSubstr("FAIL: expected one to be rejected at: elsewhere"));
}

TEST(TallyTest, ARejectedTraceThatIsValidFails) {
  TraceTally tally("one", "x");
  EXPECT_THAT(tally.Add("one", kEvents, Result(TraceVerdict::kValid)),
              HasSubstr("FAIL: one is valid; a rejection was expected"));
  std::string verdict;
  EXPECT_FALSE(tally.Passed({}, &verdict));
}

TEST(TallyTest, ATlcErrorFailsARejectionToo) {
  TraceTally tally("one", std::string(kSecondEvent));
  tally.Add("one", kTallyEvents, Result(TraceVerdict::kUnexplained));
  tally.Add("two", kTallyEvents, Result(TraceVerdict::kError));
  std::string verdict;
  EXPECT_FALSE(tally.Passed({}, &verdict));
}

constexpr std::string_view kGate =
    R"(Init == TRUE
Step(s) ==
    \/ Install(s)
    \/ Begin(s) \/ some(s)
Outside(s) ==
    \/ Kill(s)
Next == \E s \in Sups : Step(s) \/ Outside(s)
Spec == Init
    \/ NotAnAction(s)
)";

constexpr std::string_view kTraceTla =
    R"(T_Install == Ev("install")
T_Begin == Ev("begin")
T_Kill == Ev("killed")
TraceNext == T_Install
)";

TEST(CheckActionMapTest, AcceptsACompleteMap) {
  std::map<std::string, int64_t> taken = {
      {"T_Install", 1}, {"T_Begin", 1}, {"T_Kill", 1}};
  EXPECT_THAT(CheckActionMap("map",
                             "# a comment\n"
                             "Install T_Install\n"
                             "Begin T_Begin\n"
                             "Bind T_Begin\n"
                             "Kill T_Kill\n"
                             "\n"
                             "Old - the gate before its supervisor\n",
                             kGate, kTraceTla, taken),
              IsEmpty());
}

TEST(CheckActionMapTest, NamesEveryGap) {
  std::map<std::string, int64_t> taken = {{"T_Install", 1}, {"T_Kill", 0}};
  EXPECT_THAT(CheckActionMap("map",
                             "Install T_Install\n"
                             "Kill T_Kill\n"
                             "Old -\n",
                             kGate, kTraceTla, taken),
              UnorderedElementsAre("Begin of gate.tla is not in map",
                                   "T_Begin of GateTrace.tla is not in map",
                                   "Old has no event and no reason",
                                   "no event of any trace took T_Kill (Kill)"));
}

TEST(CheckActionMapTest, NamesTheFilesOfTheModelItWasGiven) {
  std::map<std::string, int64_t> taken = {{"T_Install", 1}, {"T_Kill", 1}};
  EXPECT_THAT(
      CheckActionMap("map", "Install T_Install\nKill T_Kill\n", kGate,
                     kTraceTla, taken, "mergegate.tla", "MergeTrace.tla"),
      UnorderedElementsAre("Begin of mergegate.tla is not in map",
                           "T_Begin of MergeTrace.tla is not in map"));
}

TEST(CheckActionMapTest, RefusesAModelWhoseNextIsNotStepAndOutside) {
  // The actions are read from Step and Outside, so a Next that calls
  // anything else would leave an action unchecked.
  constexpr std::string_view kOtherNext =
      R"(Step(s) ==
    \/ Install(s)
    \/ Begin(s)
Outside(s) ==
    \/ Kill(s)
Next == \E s \in Sups : Step(s) \/ Outside(s) \/ Other(s)
)";
  std::map<std::string, int64_t> taken = {
      {"T_Install", 1}, {"T_Begin", 1}, {"T_Kill", 1}};
  EXPECT_THAT(CheckActionMap("map",
                             "Install T_Install\n"
                             "Begin T_Begin\n"
                             "Kill T_Kill\n",
                             kOtherNext, kTraceTla, taken),
              ElementsAre("gate.tla's Next is not "
                          "`\\E s \\in Sups : Step(s) \\/ Outside(s)`"));
}

}  // namespace
}  // namespace dcfs
