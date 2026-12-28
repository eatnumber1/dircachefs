// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/trace_validate.h"

#include <sys/resource.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/synchronization/notification.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "tools/trace_lines.h"
#include "tools/trace_record.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::Pair;

constexpr int64_t kTraceLines = 7;
constexpr size_t kFiles = 5;
// The depth TLC reports for the trace explained whole (its two events, plus
// one), and the states its T_Launch coverage line counts.
constexpr int kValidDepth = 3;
constexpr int kLaunchStates = 3;
// TLC's exit status for a violated invariant of the model.
constexpr int kTlcInvariantViolated = 12;

// Wait statuses as wait(2) gives them: an exit status in the second byte, a
// signal in the low bits; and the 128 a shell adds to a signal.
constexpr int kExitedStatus = 3;
constexpr int kExitedWith3 = kExitedStatus << 8;
constexpr int kSignal = 9;
constexpr int kSigabrt = 6;
constexpr int kShellSignalBase = 128;
// A failed guest run's output has more lines than its tail shows (200).
constexpr int kOutputLines = 250;
// TLC output lines of a failure: more than the 40 its tail shows, and more
// error lines than the 20 shown after it.
constexpr int kFillerLines = 45;
constexpr int kManyErrors = 30;
// A depth past the end of the trace.
constexpr int kDepthPastTheTrace = 9;
constexpr int kFirstShownLine = 50;

// A run of two directories' traces (the second cut), a file's trace, a nodeid's
// and an identity's, with the CRs of a serial console.
constexpr std::string_view kSerial =
    "boot noise\r\n"
    R"(DCFS-TRACE t 2 {"ev":"begin","db":{"a":1}})"
    "\r"
    "\n"
    R"(DCFS-TRACE t 2 {"ev":"lookup"})"
    "\r"
    "\n"
    R"(DCFS-TRACE t 2 {"ev":"phase1","db":{"a":2}})"
    "\r"
    "\n"
    R"(DCFS-TRACE t 3 {"ev":"lookup"})"
    "\r"
    "\n"
    R"(DCFS-TRACE t 3 {"ev":"begin","db":{}})"
    "\r"
    "\n"
    R"(DCFS-TRACE t 3 {"ev":"cut","why":"step-x: detail"})"
    "\r"
    "\n"
    R"(DCFS-TRACE t 3 {"ev":"lookup"})"
    "\r"
    "\n"
    R"(DCFS-REVAL t 7 {"ev":"begin"})"
    "\r"
    "\n"
    R"(DCFS-REVAL t 7 {"ev":"open"})"
    "\r"
    "\n"
    R"(DCFS-REVAL t 7 {"ev":"cut","why":"boundary: x"})"
    "\r"
    "\n"
    R"(DCFS-REVAL t 7 {"ev":"later"})"
    "\r"
    "\n"
    R"(DCFS-LIFE t 9 {"ev":"begin"})"
    "\r"
    "\n"
    R"(DCFS-LIFE t 9 {"ev":"cut"})"
    "\r"
    "\n"
    R"(DCFS-IDENT a/b 9 {"ev":"begin"})"
    "\r"
    "\n";

TEST(SplitTracesTest, LinesWithoutAStateGetThePreviousOne) {
  TraceSplit split = SplitTraces(kSerial);
  ASSERT_GE(split.files.size(), 1);
  EXPECT_EQ(split.files[0].name, "t@2");
  EXPECT_EQ(split.files[0].module, "Trace");
  EXPECT_EQ(split.files[0].contents, R"({"ev":"begin","db":{"a":1}})"
                                     "\n"
                                     R"({"ev":"lookup","db":{"a":1}})"
                                     "\n"
                                     R"({"ev":"phase1","db":{"a":2}})"
                                     "\n");
}

TEST(SplitTracesTest, ACutEndsATraceAndLinesBeforeItsBeginAreDropped) {
  TraceSplit split = SplitTraces(kSerial);
  ASSERT_GE(split.files.size(), 2);
  EXPECT_EQ(split.files[1].name, "t@3");
  EXPECT_EQ(split.files[1].contents, R"({"ev":"begin","db":{}})"
                                     "\n");
  EXPECT_THAT(
      split.ends,
      ElementsAre(Pair("t@3", R"({"ev":"cut","why":"step-x: detail"})"),
                  Pair("reval/t@7", R"({"ev":"cut","why":"boundary: x"})")));
}

TEST(SplitTracesTest, AFilesCutEndsItsTraceAndTheCutIsNotAnEvent) {
  TraceSplit split = SplitTraces(kSerial);
  ASSERT_GE(split.files.size(), 3);
  EXPECT_EQ(split.files[2].name, "reval/t@7");
  EXPECT_EQ(split.files[2].contents, R"({"ev":"begin"})"
                                     "\n"
                                     R"({"ev":"open"})"
                                     "\n");
}

TEST(SplitTracesTest, ALaterBeginOfATraceThatHasBegunIsDropped) {
  TraceSplit split = SplitTraces(R"(DCFS-TRACE t 2 {"ev":"begin","db":{"a":1}})"
                                 "\n"
                                 R"(DCFS-TRACE t 2 {"ev":"lookup"})"
                                 "\n"
                                 R"(DCFS-TRACE t 2 {"ev":"begin","db":{"a":9}})"
                                 "\n"
                                 R"(DCFS-TRACE t 2 {"ev":"phase1"})"
                                 "\n");
  ASSERT_EQ(split.files.size(), 1);
  // One begin line, and the state after it is the first begin's.
  EXPECT_EQ(split.files[0].contents, R"({"ev":"begin","db":{"a":1}})"
                                     "\n"
                                     R"({"ev":"lookup","db":{"a":1}})"
                                     "\n"
                                     R"({"ev":"phase1","db":{"a":1}})"
                                     "\n");
  EXPECT_EQ(split.kinds["Trace"].repeats, 1);
}

TEST(SplitTracesTest, EachKindIsItsOwnModuleAndKeepsEveryLine) {
  TraceSplit split = SplitTraces(kSerial);
  ASSERT_EQ(split.files.size(), kFiles);
  EXPECT_EQ(split.files[2].name, "reval/t@7");
  EXPECT_EQ(split.files[2].module, "RevalTrace");
  EXPECT_EQ(split.files[3].name, "life/t@9");
  EXPECT_EQ(split.files[3].module, "LifetimeTrace");
  // A nodeid's trace has no cut: the line is an event of it.
  EXPECT_EQ(split.files[3].contents, R"({"ev":"begin"})"
                                     "\n"
                                     R"({"ev":"cut"})"
                                     "\n");
  // A name's unsafe characters are replaced, in the file's name.
  EXPECT_EQ(split.files[4].name, "ident/a_2fb@9");
  EXPECT_EQ(split.files[4].module, "IdentTrace");
}

TEST(SplitTracesTest, CountsTheLinesOfEachKind) {
  TraceSplit split = SplitTraces(kSerial);
  EXPECT_EQ(split.trace_line_count, kTraceLines);
  EXPECT_EQ(split.reval_line_count, 4);
  EXPECT_EQ(split.life_line_count, 2);
  EXPECT_EQ(split.ident_line_count, 1);
}

// The console has other writers: one that writes a line in pieces (stdio's
// unbuffered stderr, as testutil waitcount's fprintf calls) puts a recorder
// line, one write, after its first piece and its next piece on the line
// after (a CI run of trace_daemon_unfaulted_test lost a FORGET so). The
// recorder line is still all there, from its tag to the line's end.
TEST(SplitTracesTest, ALineAfterAnotherWritersPieceIsKept) {
  TraceSplit split = SplitTraces(
      R"(DCFS-LIFE t 2 {"ev":"begin"})"
      "\r\n"
      R"(testutil waitcount: waiting for /tmp/c:DCFS-LIFE t 2 {"ev":"forget"})"
      "\r\n"
      " lookup_nodes==0\r\n"
      R"(DCFS-LIFE t 2 {"ev":"lookup"})"
      "\r\n");
  EXPECT_EQ(split.life_line_count, 3);
  ASSERT_EQ(split.files.size(), 1);
  EXPECT_EQ(split.files[0].contents, R"({"ev":"begin"})"
                                     "\n"
                                     R"({"ev":"forget"})"
                                     "\n"
                                     R"({"ev":"lookup"})"
                                     "\n");
}

TEST(CutCategoryTest, IsTheWordBeforeTheColon) {
  EXPECT_EQ(CutCategory(R"({"ev":"cut","why":"step-x: detail"})"), "step-x");
  EXPECT_EQ(CutCategory(R"({"ev":"cut","why":"Upper: detail"})"), "");
  EXPECT_EQ(CutCategory(R"({"ev":"gone"})"), "");
}

TEST(CheckCutsTest, ACutOutsideTheAllowedCategoriesFails) {
  TraceSplit split = SplitTraces(kSerial);
  CutCheck allowed = CheckCuts(split, "boundary,step-x", "", "", "");
  EXPECT_EQ(allowed.bad_cuts, 0);
  CutCheck refused = CheckCuts(split, "boundary", "", "", "");
  EXPECT_EQ(refused.bad_cuts, 1);
  EXPECT_THAT(refused.report,
              HasSubstr("trace_validate: CUT NOT ALLOWED: t@3 ends at a cut "
                        "of category 'step-x' (allowed: boundary)"));
}

constexpr std::string_view kRootRun = R"(DCFS-TRACE t 2 {"ev":"begin","db":{}})"
                                      "\n"
                                      R"(DCFS-TRACE t 2 {"ev":"lookup"})"
                                      "\n"
                                      R"(DCFS-TRACE t 3 {"ev":"begin","db":{}})"
                                      "\n"
                                      R"(DCFS-TRACE u 5 {"ev":"begin","db":{}})"
                                      "\n"
                                      R"(DCFS-TRACE t 2 {"ev":"clean"})"
                                      "\n"
                                      R"(DCFS-TRACE t 3 {"ev":"clean"})"
                                      "\n";

std::string RootContents(const TraceSplit &split, std::string_view root) {
  for (const TraceFile &file : split.files) {
    if (file.name == RootFileName(root)) return file.contents;
  }
  return "";
}

TEST(CheckCutsTest, ARootThatReachesTheRunsFinalEventPasses) {
  TraceSplit split = SplitTraces(kRootRun);
  CutCheck check = CheckCuts(split, "", "t@2", "", RootContents(split, "t@2"));
  EXPECT_EQ(check.bad_cuts, 0);
  EXPECT_THAT(check.report,
              HasSubstr("trace_validate: t@2 reaches the end of the run"));
}

TEST(CheckCutsTest, ARootWithOnlyItsBeginLineFails) {
  TraceSplit short_run = SplitTraces(R"(DCFS-TRACE t 2 {"ev":"begin","db":{}})"
                                     "\n");
  CutCheck bare =
      CheckCuts(short_run, "", "t@2", "", RootContents(short_run, "t@2"));
  EXPECT_EQ(bare.bad_cuts, 1);
  EXPECT_THAT(bare.report, HasSubstr("ROOT WITHOUT EVENTS: t@2 has only its "
                                     "begin line"));
}

TEST(CheckCutsTest, AMissingRootFails) {
  TraceSplit split = SplitTraces(kRootRun);
  CutCheck check = CheckCuts(split, "", "t@9", "", "");
  EXPECT_EQ(check.bad_cuts, 1);
  EXPECT_THAT(check.report, HasSubstr("ROOT MISSING: no trace t@9"));
}

TEST(CheckCutsTest, ARootThatStopsBeforeTheRunsEndFails) {
  TraceSplit split = SplitTraces(R"(DCFS-TRACE t 2 {"ev":"begin","db":{}})"
                                 "\n"
                                 R"(DCFS-TRACE t 2 {"ev":"lookup"})"
                                 "\n"
                                 R"(DCFS-TRACE t 3 {"ev":"begin","db":{}})"
                                 "\n"
                                 R"(DCFS-TRACE t 3 {"ev":"lookup"})"
                                 "\n");
  CutCheck check = CheckCuts(split, "", "t@2", "", RootContents(split, "t@2"));
  EXPECT_EQ(check.bad_cuts, 1);
  EXPECT_THAT(check.report,
              HasSubstr("ROOT CUT SHORT: t@2 ends before the run's final "
                        "event (2 later lines of the run)"));
}

TEST(CheckCutsTest, ARootEndedByAGoneLineIsShortUnlessItsCategoryIsAllowed) {
  TraceSplit split = SplitTraces(R"(DCFS-TRACE t 2 {"ev":"begin","db":{}})"
                                 "\n"
                                 R"(DCFS-TRACE t 2 {"ev":"lookup"})"
                                 "\n"
                                 R"(DCFS-TRACE t 2 {"ev":"gone"})"
                                 "\n");
  CutCheck check = CheckCuts(split, "", "t@2", "", RootContents(split, "t@2"));
  EXPECT_EQ(check.bad_cuts, 1);
  EXPECT_THAT(check.report,
              HasSubstr("ROOT CUT SHORT: t@2 ends before the end of the run "
                        "(allowed: none)"));
}

TEST(CheckCutsTest, ARootEndedByAnAllowedCutPasses) {
  TraceSplit split =
      SplitTraces(R"(DCFS-TRACE t 2 {"ev":"begin","db":{}})"
                  "\n"
                  R"(DCFS-TRACE t 2 {"ev":"lookup"})"
                  "\n"
                  R"(DCFS-TRACE t 2 {"ev":"cut","why":"step-x: d"})"
                  "\n");
  CutCheck check =
      CheckCuts(split, "step-x", "t@2", "step-x", RootContents(split, "t@2"));
  EXPECT_EQ(check.bad_cuts, 0);
  EXPECT_THAT(check.report, HasSubstr("t@2 reaches a cut it may end at: "));
}

// What TLC prints for a search that ended at `depth`.
std::string TlcOutput(int depth) {
  return absl::StrCat(
      "Loading TLC\n"
      "<T_Launch line 96, col 1 to line 96, col 20 of module Trace>: 3:5\n"
      "<T_Spawn line 100, col 1 to line 111, col 12 of module Trace>: 2:2\n"
      "The depth of the complete state graph search is ",
      depth,
      ".\n"
      "Finished in 01s at (2026-12-17 00:00:00)\n");
}

const TraceFile &Trace() {
  static const absl::NoDestructor<TraceFile> kTrace(
      TraceFile{.name = "t@2",
                .module = "Trace",
                .contents = R"({"ev":"begin"})"
                            "\n"
                            R"({"ev":"a"})"
                            "\n"
                            R"({"ev":"b"})"
                            "\n"});
  return *kTrace;
}

TraceTally MakeTally(std::string_view trace, std::string_view event) {
  absl::StatusOr<TraceTally> tally =
      TraceTally::Create(std::string(trace), std::string(event));
  EXPECT_THAT(tally, IsOk());
  return *std::move(tally);
}

TEST(TraceTallyTest, ATraceTheModelExplainsWholeIsValid) {
  TraceTally tally = MakeTally("", "");
  EXPECT_EQ(tally.Add(Trace(), 0, TlcOutput(kValidDepth)),
            "trace_validate: valid: t@2 (2 events, TLC 01s)\n");
  std::string verdict;
  EXPECT_TRUE(tally.Passed(0, &verdict));
  EXPECT_EQ(verdict, "trace_validate: PASS\n");
  EXPECT_THAT(tally.Summary(), HasSubstr(absl::StrFormat(
                                   "  %-24s %d\n", "T_Launch", kLaunchStates)));
  EXPECT_THAT(tally.Summary(), HasSubstr("1 valid, 0 invalid, 0 TLC errors"));
}

TEST(TraceTallyTest, TheCoverageIsSummedOverTheTraces) {
  TraceTally tally = MakeTally("", "");
  TraceFile second = Trace();
  second.name = "t@3";
  tally.Add(Trace(), 0, TlcOutput(kValidDepth));
  tally.Add(second, 0, TlcOutput(kValidDepth));
  EXPECT_THAT(tally.Summary(),
              HasSubstr(absl::StrFormat("  %-24s %d\n", "T_Launch",
                                        2 * kLaunchStates)));
}

// The coverage says which actions valid traces took (row F182): the steps
// TLC matched in an invalid trace, or in the trace a fault build expects
// rejected, are not counted.
TEST(TraceTallyTest, OnlyValidTracesAddToTheCoverage) {
  TraceTally tally = MakeTally("t@4", R"("ev":"b")");
  TraceFile invalid = Trace();
  invalid.name = "t@3";
  TraceFile rejected = Trace();
  rejected.name = "t@4";
  tally.Add(Trace(), 0, TlcOutput(kValidDepth));
  tally.Add(invalid, 0, TlcOutput(2));
  tally.Add(rejected, 0, TlcOutput(2));
  EXPECT_THAT(tally.Summary(), HasSubstr(absl::StrFormat(
                                   "  %-24s %d\n", "T_Launch", kLaunchStates)));
}

// TLC's -coverage 60 prints a coverage block every 60 minutes and one at
// the end; each block counts from the start of the run, so a run over an
// hour prints the counts twice. Only the last block of a trace is counted.
TEST(TraceTallyTest, OnlyTheLastCoverageBlockOfATraceIsCounted) {
  TraceTally tally = MakeTally("", "");
  tally.Add(Trace(), 0,
            absl::StrCat("The coverage statistics at 2026-12-19 01:00:00\n"
                         "<T_Launch line 96, col 1 to line 96, col 20 of "
                         "module Trace>: 1:2\n"
                         "The coverage statistics at 2026-12-19 01:30:00\n",
                         TlcOutput(kValidDepth)));
  EXPECT_THAT(tally.Summary(), HasSubstr(absl::StrFormat(
                                   "  %-24s %d\n", "T_Launch", kLaunchStates)));
}

TEST(TraceTallyTest, ATraceThePrefixOfWhichIsExplainedIsInvalid) {
  TraceTally tally = MakeTally("", "");
  EXPECT_EQ(tally.Add(Trace(), 0, TlcOutput(2)),
            "trace_validate: INVALID: t@2: the model explains 1 of 2 events; "
            "the first it cannot (event 2):\n"
            R"(  {"ev":"b"})"
            "\n"
            R"(  after: {"ev":"a"})"
            "\n");
  std::string verdict;
  EXPECT_FALSE(tally.Passed(0, &verdict));
  EXPECT_EQ(verdict, "trace_validate: FAIL\n");
}

TEST(TraceTallyTest, NoInitialStateMeansTheBeginLineIsTheFirstUnexplained) {
  TraceTally tally = MakeTally("", "");
  EXPECT_EQ(tally.Add(Trace(), 0,
                      absl::StrCat("Finished computing initial states: 0 "
                                   "distinct states generated at x\n",
                                   TlcOutput(1))),
            "trace_validate: INVALID: t@2: no initial state of the model "
            R"(matches its begin line:)"
            "\n"
            R"(  {"ev":"begin"})"
            "\n");
}

TEST(TraceTallyTest, TheTraceToRejectMustBeRejectedAtAMatchingEvent) {
  TraceTally rejecting = MakeTally("t@2", R"("ev":"b")");
  EXPECT_THAT(rejecting.Add(Trace(), 0, TlcOutput(2)),
              HasSubstr("trace_validate: rejected: t@2: the model explains 1 "
                        "of 2 events"));
  std::string verdict;
  EXPECT_TRUE(rejecting.Passed(0, &verdict));
  EXPECT_EQ(verdict,
            "trace_validate: PASS: t@2 was rejected at the expected event\n");

  TraceTally elsewhere = MakeTally("t@2", R"("ev":"a")");
  elsewhere.Add(Trace(), 0, TlcOutput(2));
  verdict.clear();
  EXPECT_FALSE(elsewhere.Passed(0, &verdict));
  EXPECT_THAT(verdict, HasSubstr("FAIL: expected t@2 to be rejected at an "
                                 R"(event matching: "ev":"a")"));

  // A trace that is valid is not rejected.
  TraceTally valid = MakeTally("t@2", R"("ev":"b")");
  valid.Add(Trace(), 0, TlcOutput(kValidDepth));
  verdict.clear();
  EXPECT_FALSE(valid.Passed(0, &verdict));
}

TEST(TraceTallyTest, ATlcFailureIsAnErrorThatFailsTheRun) {
  TraceTally tally = MakeTally("", "");
  std::string out =
      tally.Add(Trace(), kTlcInvariantViolated,
                "Loading x\nError: Invariant Foo is violated.\nmore\n");
  EXPECT_THAT(out, Not(HasSubstr("Loading")));
  EXPECT_THAT(out, HasSubstr("Error: Invariant Foo is violated.\nmore\n"));
  EXPECT_THAT(out, HasSubstr("trace_validate: ERROR: TLC failed on t@2 "
                             "(exit status 12)\n"));
  std::string verdict;
  EXPECT_FALSE(tally.Passed(0, &verdict));
  // An error is no rejection either.
  TraceTally rejecting = MakeTally("t@2", "x");
  rejecting.Add(Trace(), kTlcInvariantViolated, "Error: x\n");
  EXPECT_FALSE(rejecting.Passed(0, &verdict));
}

TEST(TraceTallyTest, ATraceWithoutEventsIsCountedAndSaysNothing) {
  TraceTally tally = MakeTally("", "");
  TraceFile empty = {.name = "t@2",
                     .module = "Trace",
                     .contents = R"({"ev":"begin"})"
                                 "\n"};
  EXPECT_EQ(tally.Add(empty, 0, ""), "");
  EXPECT_THAT(tally.Summary(), HasSubstr("0 valid, 0 invalid, 0 TLC errors, "
                                         "1 without events"));
  std::string verdict;
  // No valid trace: the run fails.
  EXPECT_FALSE(tally.Passed(0, &verdict));
}

TEST(TraceTallyTest, ACutThatIsNotAllowedFailsAValidRun) {
  TraceTally tally = MakeTally("", "");
  tally.Add(Trace(), 0, TlcOutput(kValidDepth));
  std::string verdict;
  EXPECT_FALSE(tally.Passed(1, &verdict));
}

std::unique_ptr<RE2> Pattern(std::string_view text) {
  absl::StatusOr<std::unique_ptr<RE2>> pattern = CompilePattern(text);
  EXPECT_THAT(pattern, IsOk());
  return *std::move(pattern);
}

TEST(AnyLineMatchesTest, ReadsWhatGrepDashEReads) {
  std::unique_ptr<RE2> pattern =
      Pattern(R"("ev":"phase1".*"req":\{"k":"create".*\[\["a",)"
              R"("k:[0-9.]*"\]\])");
  EXPECT_TRUE(
      AnyLineMatches(R"({"ev":"phase1","x":1,"req":{"k":"create","dent":)"
                     R"([["a","k:1.5"]]})"
                     "\n",
                     *pattern));
  EXPECT_FALSE(AnyLineMatches(R"({"ev":"phase1"})"
                              "\n",
                              *pattern));
  // A match does not cross a line.
  EXPECT_FALSE(AnyLineMatches("a\nb\n", *Pattern("a.*b")));
  EXPECT_TRUE(AnyLineMatches("", *Pattern(".*")));
  EXPECT_TRUE(AnyLineMatches("anything", *Pattern("")));
}

TEST(CompilePatternTest, APatternRe2CannotReadIsAnErrorNotACrash) {
  for (std::string_view bad : {"(a", "a)", "[a", "a{2,1}", "*a"}) {
    EXPECT_THAT(CompilePattern(bad),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << bad;
  }
}

TEST(ParseOptionsTest, ARejectionPatternItCannotReadFailsTheParse) {
  constexpr std::string_view kBase =
      "java=j\nclasspath=c\nlock=false\ntrace_cfg=t\nreval_cfg=r\n"
      "life_cfg=l\nident_cfg=i\nlog=l\n";
  EXPECT_THAT(
      ParseTraceValidateOptions(absl::StrCat(kBase, "reject_event=(a\n")),
      StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(
      ParseTraceValidateOptions(absl::StrCat(kBase, "expect_failure=a)\n")),
      StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(TraceTally::Create("t@2", "(a"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(ParseOptionsTest, ReadsEveryKey) {
  absl::StatusOr<TraceValidateOptions> options = ParseTraceValidateOptions(
      "launcher=l\nrun_qemu=r\nguest_arg=--unit\nguest_arg=a=b\njava=j\n"
      "classpath=c:d\nlock=true\nstage=x/y.tla\nstage=z.tla\ntrace_cfg=t\n"
      "reval_cfg=r\nlife_cfg=l\nident_cfg=i\nallow_cuts=a,b\nroot=t@2\n"
      "root_cuts=c\nreject_trace=t@2\nreject_event=e\nexpect_failure=f\n");
  ASSERT_TRUE(options.ok()) << options.status();
  EXPECT_EQ(options->launcher, "l");
  EXPECT_THAT(options->guest_args, ElementsAre("--unit", "a=b"));
  EXPECT_THAT(options->stage, ElementsAre("x/y.tla", "z.tla"));
  EXPECT_TRUE(options->lock);
  EXPECT_EQ(options->allow_cuts, "a,b");
  EXPECT_EQ(options->expect_failure, "f");
}

TEST(ParseOptionsTest, RefusesWhatItCannotRun) {
  constexpr std::string_view kBase =
      "java=j\nclasspath=c\nlock=false\ntrace_cfg=t\nreval_cfg=r\n"
      "life_cfg=l\nident_cfg=i\n";
  EXPECT_THAT(ParseTraceValidateOptions(absl::StrCat(kBase, "log=l\n")),
              IsOkAndHolds(testing::Field(&TraceValidateOptions::log, "l")));
  // Neither a guest nor a log, or both.
  EXPECT_THAT(ParseTraceValidateOptions(kBase),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(
      ParseTraceValidateOptions(absl::StrCat(kBase, "log=l\nlauncher=x\n")),
      StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ParseTraceValidateOptions(absl::StrCat(kBase, "launcher=x\n")),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ParseTraceValidateOptions(absl::StrCat(kBase, "log=l\nfoo=1\n")),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("unknown key: foo")));
  EXPECT_THAT(
      ParseTraceValidateOptions("log=l\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("missing key")));
  EXPECT_THAT(ParseTraceValidateOptions("nonsense\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(
      ParseTraceValidateOptions(absl::StrCat(kBase, "log=l\nlock=maybe\n")),
      StatusIs(absl::StatusCode::kInvalidArgument));
}

TraceValidateOptions GuestOptions() {
  TraceValidateOptions options;
  options.launcher = "bin/launcher";
  options.run_qemu = "scripts/run-qemu.sh";
  options.guest_args = {"--unit", "k"};
  return options;
}

// A UML guest: the launcher is the runner itself (test/qemu/uml_runner.cc),
// which no script starts, and its console is the run's own output.
TEST(GuestArgvTest, ARunnerOfUmlIsTheLauncherAloneAndItsArgumentsFollow) {
  TraceValidateOptions options;
  options.uml = true;
  options.launcher = "bin/uml_runner_main";
  options.guest_args = {"--time-travel=ext", "k"};
  EXPECT_THAT(GuestArgv(options, "/w"),
              ElementsAre("/w/bin/uml_runner_main", "--time-travel=ext", "k"));
}

TEST(ParseOptionsTest, AUmlGuestNeedsNoRunQemuAndNoLog) {
  constexpr std::string_view kBase =
      "java=j\nclasspath=c\nlock=false\ntrace_cfg=t\nreval_cfg=r\n"
      "life_cfg=l\nident_cfg=i\n";
  absl::StatusOr<TraceValidateOptions> options = ParseTraceValidateOptions(
      absl::StrCat(kBase,
                   "uml=true\nlauncher=x\nguest_arg=--time-travel=ext\n"
                   "guest_arg=--seed\nguest_arg=dcf5\nexact_list=e\n"));
  ASSERT_TRUE(options.ok()) << options.status();
  EXPECT_TRUE(options->uml);
  EXPECT_THAT(
      ParseTraceValidateOptions(absl::StrCat(kBase, "uml=true\nlog=l\n")),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("uml")));
  EXPECT_THAT(
      ParseTraceValidateOptions(absl::StrCat(kBase, "uml=maybe\nlauncher=x\n")),
      StatusIs(absl::StatusCode::kInvalidArgument));
  // A guest whose events are to be exact runs under time travel with the
  // seeded disks and randomness, or it is no better than a QEMU one.
  EXPECT_THAT(ParseTraceValidateOptions(absl::StrCat(
                  kBase, "uml=true\nlauncher=x\nguest_arg=--seed\n")),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("--time-travel=ext")));
  EXPECT_THAT(
      ParseTraceValidateOptions(
          absl::StrCat(kBase,
                       "uml=true\nlauncher=x\nguest_arg=--time-travel=ext\n"
                       "guest_arg=--unseeded\n")),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("--seed")));
  // A QEMU guest still needs run_qemu.
  EXPECT_THAT(ParseTraceValidateOptions(absl::StrCat(kBase, "launcher=x\n")),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

// The recording names the guest that made it, so that what is asked of a UML
// guest's arguments is asked of a recorded one too. No proof: the options are
// maps and strings that allocate, which crux cannot run.
TEST(ParseOptionsTest, ARecordingNeedsTheGuestThatMadeIt) {
  constexpr std::string_view kBase =
      "java=j\nclasspath=c\nlock=true\ntrace_cfg=a\nreval_cfg=b\n"
      "life_cfg=c\nident_cfg=d\n";
  absl::StatusOr<TraceValidateOptions> options = ParseTraceValidateOptions(
      absl::StrCat(kBase, "launcher=x\nrun_qemu=y\nrecorded=r\n"));
  ASSERT_THAT(options, IsOk());
  EXPECT_EQ(options->recorded, "r");
  EXPECT_THAT(
      ParseTraceValidateOptions(absl::StrCat(kBase, "log=x\nrecorded=r\n")),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("recorded")));
}

TEST(GuestArgvTest, TheLauncherStartsRunQemuAndBothAreAbsolute) {
  EXPECT_THAT(
      GuestArgv(GuestOptions(), "/w"),
      ElementsAre("/w/bin/launcher", "/w/scripts/run-qemu.sh", "--unit", "k"));
}

// The wait status of `script`, run by sh.
int WaitStatusOf(const std::string &script) {
  std::vector<std::string> argv = {"sh", "-c", script};
  absl::StatusOr<ProgramRun> run =
      RunProgram("/bin/sh", argv, Capture::kNothing);
  EXPECT_THAT(run, IsOk());
  return run.ok() ? run->wait_status : -1;
}

TEST(ShellExitStatusTest, IsTheExitStatusOrOneHundredTwentyEightPlusTheSignal) {
  EXPECT_EQ(ShellExitStatus(WaitStatusOf("exit 3")), kExitedStatus);
  EXPECT_EQ(ShellExitStatus(WaitStatusOf("kill -9 $$")),
            kShellSignalBase + kSignal);
  // SIGABRT's action is a core dump, which sets a flag above the signal in the
  // status when the limit allows one; the signal is read without it.
  EXPECT_EQ(
      ShellExitStatus(WaitStatusOf("ulimit -c unlimited; kill -s ABRT $$")),
      kShellSignalBase + kSigabrt);
}

TEST(GuestFailureTest, ShowsTheLastTwoHundredLinesAndTheStatus) {
  std::string output;
  for (int i = 0; i < kOutputLines; ++i) {
    absl::StrAppend(&output, "line ", i, "\n");
  }
  std::string shown = GuestFailure(output, kExitedWith3);
  EXPECT_THAT(shown,
              Not(HasSubstr(absl::StrCat("line ", kFirstShownLine - 1, "\n"))));
  EXPECT_THAT(shown, HasSubstr(absl::StrCat("line ", kFirstShownLine, "\n")));
  EXPECT_THAT(shown, HasSubstr(absl::StrCat("line ", kOutputLines - 1, "\n")));
  EXPECT_THAT(shown, HasSubstr("trace_validate: FAIL: the guest run failed "
                               "(exit status 3)\n"));
  // The tail comes first and the failure line last.
  EXPECT_LT(shown.find(absl::StrCat("line ", kOutputLines - 1, "\n")),
            shown.find("trace_validate: FAIL"));
}

// The guest of the two tests below is a shell, which writes what a guest's
// launcher would. No proof: what they ask is what a program that runs leaves
// (its exit status, its output and its file), and crux runs no program.
std::vector<std::string> ShellGuest(const std::string &script) {
  return {"/bin/sh", "-c", script};
}

TEST(RunGuestTest, GivesTheSerialLogOfAGuestThatPassed) {
  std::string directory = absl::StrCat(testing::TempDir(), "/serial");
  ASSERT_THAT(MakeDirectory(directory), IsOk());
  absl::StatusOr<GuestRun> qemu =
      RunGuest(ShellGuest("echo said; echo $TEST_TMPDIR >"
                          "$TEST_UNDECLARED_OUTPUTS_DIR/serial.log"),
               /*uml=*/false, "/t", directory);
  ASSERT_THAT(qemu, IsOk());
  EXPECT_EQ(qemu->failure, "");
  EXPECT_EQ(qemu->serial, "/t\n");
  // A UML guest's is its runner's output, which is kept as the file.
  absl::StatusOr<GuestRun> uml =
      RunGuest(ShellGuest("echo said"), /*uml=*/true, "/t", directory);
  ASSERT_THAT(uml, IsOk());
  EXPECT_EQ(uml->failure, "");
  EXPECT_EQ(uml->serial, "said\n");
  EXPECT_THAT(ReadFileToString(absl::StrCat(directory, "/serial.log")),
              IsOkAndHolds("said\n"));
}

TEST(RunGuestTest, AGuestThatFailedOrLeftNoLogRecordedNothing) {
  std::string directory = absl::StrCat(testing::TempDir(), "/no_serial");
  ASSERT_THAT(MakeDirectory(directory), IsOk());
  absl::StatusOr<GuestRun> failed = RunGuest(
      ShellGuest("echo panic; echo x >$TEST_UNDECLARED_OUTPUTS_DIR/serial.log;"
                 " exit 3"),
      /*uml=*/false, "/t", directory);
  ASSERT_THAT(failed, IsOk());
  EXPECT_EQ(failed->serial, "");
  EXPECT_EQ(failed->failure,
            "panic\ntrace_validate: FAIL: the guest run failed (exit status "
            "3)\n");
  ASSERT_THAT(RunGuest(ShellGuest("rm $TEST_UNDECLARED_OUTPUTS_DIR/serial.log"),
                       /*uml=*/false, "/t", directory),
              StatusIs(absl::StatusCode::kNotFound));
  // A guest that cannot be started: no descriptor is left for its output.
  ASSERT_OK_AND_ASSIGN(struct rlimit limit, syscalls::getrlimit(RLIMIT_NOFILE));
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE,
                                  {.rlim_cur = 0, .rlim_max = limit.rlim_max}),
              IsOk());
  absl::StatusOr<GuestRun> unstarted =
      RunGuest(ShellGuest("exit 0"), /*uml=*/true, "/t", directory);
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, limit), IsOk());
  EXPECT_THAT(unstarted, StatusIs(absl::StatusCode::kResourceExhausted));
}

// The recorded lines of a log hold its traces, whatever else is on a line.
// That each tag is found in them where the log has it is proved for a line
// (//tools/parser_proof:trace_lines_proof_test); this is the split of the log
// into lines, which crux cannot run (std::string and StrSplit allocate for
// each).
TEST(RecordedLinesTest, HoldTheTracesOfTheLogAndNothingElse) {
  std::string serial =
      absl::StrCat("host CPU: x\r\n", kSerial, "said DCFS-TRACE late 2 {}\r\n");
  std::string recorded = RecordedLines(serial);
  EXPECT_THAT(recorded, Not(HasSubstr("host CPU")));
  EXPECT_THAT(recorded, Not(HasSubstr("said")));
  EXPECT_THAT(recorded, Not(HasSubstr("\r")));
  TraceSplit whole = SplitTraces(serial);
  TraceSplit kept = SplitTraces(recorded);
  EXPECT_EQ(kept.trace_lines, whole.trace_lines);
  EXPECT_EQ(kept.ends, whole.ends);
  EXPECT_EQ(kept.problems, whole.problems);
  ASSERT_EQ(kept.files.size(), whole.files.size());
  for (size_t i = 0; i < whole.files.size(); ++i) {
    EXPECT_EQ(kept.files[i].name, whole.files[i].name);
    EXPECT_EQ(kept.files[i].contents, whole.files[i].contents);
  }
}

TEST(EnvironmentValueTest, FindsAnEntryByItsWholeName) {
  std::string entries = absl::StrCat("A=1", std::string(1, '\0'),
                                     "TEST_TMPDIR=/t", std::string(1, '\0'));
  EXPECT_EQ(EnvironmentValue(entries, "TEST_TMPDIR"), "/t");
  EXPECT_EQ(EnvironmentValue(entries, "TEST"), "");
}

TEST(AbsoluteTest, JoinsARelativePathToTheDirectory) {
  EXPECT_EQ(Absolute("/w", "a/b"), "/w/a/b");
  EXPECT_EQ(Absolute("/w", "/a/b"), "/a/b");
}

// A trace's name with every kind of character: the safe ones stay, the
// others become `_` in the file's name.
TEST(SplitTracesTest, ANamesUnsafeCharactersAreReplacedInTheFilesName) {
  TraceSplit split =
      SplitTraces(R"(DCFS-TRACE a.b_c-d/e+f 2 {"ev":"begin","db":{}})"
                  "\n");
  ASSERT_EQ(split.files.size(), 1);
  EXPECT_EQ(split.files[0].name, "a.b_5fc-d_2fe_2bf@2");
  EXPECT_EQ(RootFileName("a.b_c-d/e+f@2"), "a.b_5fc-d_2fe_2bf@2");
}

TEST(SplitTracesTest, ALineThatLacksFieldsIsCountedAndStartsNothing) {
  TraceSplit split = SplitTraces(
      "DCFS-TRACE \n"
      "DCFS-TRACE t\n"
      "DCFS-TRACE t 2\n");
  EXPECT_EQ(split.trace_line_count, 3);
  EXPECT_TRUE(split.files.empty());
}

TEST(SplitTracesTest, ABeginLineWithoutAStateGivesItselfAsTheState) {
  TraceSplit split = SplitTraces(R"(DCFS-TRACE t 2 {"ev":"begin"})"
                                 "\n"
                                 R"(DCFS-TRACE t 2 {"ev":"x"})"
                                 "\n");
  ASSERT_EQ(split.files.size(), 1);
  EXPECT_EQ(split.files[0].contents, R"({"ev":"begin"})"
                                     "\n"
                                     R"({"ev":"x","db":{"ev":"begin"})"
                                     "\n");
}

TEST(CutCategoryTest, ReadsTheLastWhyThatACategoryAndAColonFollow) {
  EXPECT_EQ(CutCategory(R"("why":"Bad")"), "");
  EXPECT_EQ(CutCategory(R"({"why":"ok: a","why":"Bad"})"), "ok");
  EXPECT_EQ(CutCategory(R"({"why":"a-b: c"})"), "a-b");
  EXPECT_EQ(CutCategory(R"({"why":"a1: c"})"), "");
  // A character past `z` is no part of a category either.
  EXPECT_EQ(CutCategory(R"({"why":"a~: c"})"), "");
  EXPECT_EQ(CutCategory(R"({"why":"abc)"), "");
}

TEST(CheckCutsTest, ACheckpointIsAFinalEventToo) {
  TraceSplit split = SplitTraces(R"(DCFS-TRACE t 2 {"ev":"begin","db":{}})"
                                 "\n"
                                 R"(DCFS-TRACE t 2 {"ev":"lookup"})"
                                 "\n"
                                 R"(DCFS-TRACE t 2 {"ev":"checkpoint"})"
                                 "\n");
  EXPECT_EQ(
      CheckCuts(split, "", "t@2", "", RootContents(split, "t@2")).bad_cuts, 0);
}

TEST(CheckCutsTest, ARootCutOutsideTheRootCutsNamesThemInTheReport) {
  TraceSplit split =
      SplitTraces(R"(DCFS-TRACE t 2 {"ev":"begin","db":{}})"
                  "\n"
                  R"(DCFS-TRACE t 2 {"ev":"lookup"})"
                  "\n"
                  R"(DCFS-TRACE t 2 {"ev":"cut","why":"step-x: d"})"
                  "\n");
  CutCheck check =
      CheckCuts(split, "step-x", "t@2", "other", RootContents(split, "t@2"));
  EXPECT_EQ(check.bad_cuts, 1);
  EXPECT_THAT(check.report, HasSubstr("(allowed: other)"));
}

TEST(CheckCutsTest, ARootFollowedByLinesOfTheRunIsCutShortEvenAtItsFinalEvent) {
  TraceSplit split = SplitTraces(R"(DCFS-TRACE t 2 {"ev":"begin","db":{}})"
                                 "\n"
                                 R"(DCFS-TRACE t 2 {"ev":"clean"})"
                                 "\n"
                                 R"(DCFS-TRACE t 3 {"ev":"begin","db":{}})"
                                 "\n"
                                 R"(DCFS-TRACE t 3 {"ev":"lookup"})"
                                 "\n");
  CutCheck check = CheckCuts(split, "", "t@2", "", RootContents(split, "t@2"));
  EXPECT_EQ(check.bad_cuts, 1);
  EXPECT_THAT(check.report, HasSubstr("(2 later lines of the run)"));
}

// TLC's output of a valid run with `extra` lines before its depth line.
std::string TlcOutputWith(std::string_view extra, int depth) {
  return absl::StrCat(extra, TlcOutput(depth));
}

TEST(TraceTallyTest, ADepthPastTheTraceShowsNoEvent) {
  TraceTally tally = MakeTally("", "");
  EXPECT_THAT(tally.Add(Trace(), 0, TlcOutput(kDepthPastTheTrace)),
              HasSubstr("(event 9):\n  \n"));
}

TEST(TraceTallyTest, ATimeLineWithoutItsDateShowsNoTime) {
  TraceTally tally = MakeTally("", "");
  EXPECT_THAT(tally.Add(Trace(), 0,
                        "The depth of the complete state graph search is 3.\n"
                        "Finished in 05s\n"),
              HasSubstr("events, TLC )"));
}

TEST(TraceTallyTest, ADepthThatIsNotDigitsThenADotIsATlcError) {
  for (std::string_view depth : {"5", " 5.", "+5.", "-1.", "."}) {
    TraceTally tally = MakeTally("", "");
    EXPECT_THAT(
        tally.Add(Trace(), 0,
                  absl::StrCat("The depth of the complete state graph search "
                               "is ",
                               depth, "\n")),
        HasSubstr("ERROR: TLC failed on t@2"))
        << depth;
  }
}

TEST(TraceTallyTest, CoverageLinesThatAreNoActionsAreNotCounted) {
  TraceTally tally = MakeTally("", "");
  tally.Add(Trace(), 0,
            TlcOutputWith("<T_X>: 1:1\n"
                          "<T_X line 1> 1:1\n"
                          "<T_X>: 1:1 line 5\n"
                          "<T_a-b line 1>: 1:1\n"
                          "<T_X line 1>: 1\n"
                          "<T_X line 1>: x:1\n"
                          "<T_X line 1>: 1:x\n"
                          "<Init line 1>: 1:1\n",
                          kValidDepth));
  EXPECT_THAT(tally.Summary(), Not(HasSubstr("T_X")));
  EXPECT_THAT(tally.Summary(), Not(HasSubstr("T_a")));
  EXPECT_THAT(tally.Summary(), Not(HasSubstr("Init")));
}

TEST(TraceTallyTest, AFailureShowsTheTailOfTheOutputAndTheErrorsWithContext) {
  std::string output = "Loading a\nParsing b\nSemantic c\n";
  for (int i = 0; i < kFillerLines; ++i) {
    absl::StrAppend(&output, "f", i, "\n");
  }
  absl::StrAppend(&output,
                  "Error: A\na1\na2\na3\na4\na5\nError: B\nb1\nError: C\n"
                  "c1\nc2\nc3\nc4\n");
  TraceTally tally = MakeTally("", "");
  std::string shown = tally.Add(Trace(), kTlcInvariantViolated, output);
  EXPECT_THAT(shown, Not(HasSubstr("Loading")));
  EXPECT_THAT(shown, Not(HasSubstr("Parsing")));
  EXPECT_THAT(shown, Not(HasSubstr("Semantic")));
  // The tail of 40 lines leaves out the first filler lines.
  EXPECT_THAT(shown, Not(HasSubstr("f0\n")));
  EXPECT_THAT(shown, HasSubstr(absl::StrCat("f", kFillerLines - 1, "\n")));
  // The errors: apart (a separator) and close (none).
  EXPECT_THAT(shown, HasSubstr("Error: A\na1\na2\na3\n--\nError: B\nb1\n"
                               "Error: C\nc1\nc2\nc3\ntrace_validate: ERROR"));
}

TEST(TraceTallyTest, TheErrorsShownAreTheFirstTwenty) {
  std::string output;
  for (int i = 0; i < kManyErrors; ++i) {
    absl::StrAppend(&output, "Error: e", i, "\n");
  }
  TraceTally tally = MakeTally("", "");
  std::string shown = tally.Add(Trace(), kTlcInvariantViolated, output);
  // Each is in the tail once; the first twenty are shown again.
  EXPECT_EQ(
      std::vector<std::string>(absl::StrSplit(shown, "Error: e19\n")).size(),
      3);
  EXPECT_EQ(
      std::vector<std::string>(absl::StrSplit(shown, "Error: e20\n")).size(),
      2);
}

TEST(TraceTallyTest, ANonzeroTlcStatusOrNoDepthIsAnError) {
  TraceTally status = MakeTally("", "");
  EXPECT_THAT(status.Add(Trace(), 1, TlcOutput(kValidDepth)),
              HasSubstr("(exit status 1)"));
  TraceTally no_depth = MakeTally("", "");
  EXPECT_THAT(no_depth.Add(Trace(), 0, "nothing\n"),
              HasSubstr("(exit status 0)"));
}

TEST(TraceTallyTest, ARejectionAsExpectedDoesNotPassWithATlcErrorBesideIt) {
  TraceTally tally = MakeTally("t@2", R"("ev":"b")");
  tally.Add(Trace(), 0, TlcOutput(2));
  TraceFile other = Trace();
  other.name = "t@3";
  tally.Add(other, kTlcInvariantViolated, "Error: x\n");
  std::string verdict;
  EXPECT_FALSE(tally.Passed(0, &verdict));
  EXPECT_THAT(verdict, HasSubstr("FAIL: expected t@2"));
}

TEST(GuestFailureTest, AShortOutputIsShownWhole) {
  EXPECT_EQ(GuestFailure("a\nb\n", kExitedWith3),
            "a\nb\ntrace_validate: FAIL: the guest run failed (exit status "
            "3)\n");
  // A last line that a crash cut short gets its newline.
  EXPECT_EQ(GuestFailure("a\nb", kExitedWith3),
            GuestFailure("a\nb\n", kExitedWith3));
}

class SplitTracesSpacesTest
    : public testing::TestWithParam<bedrock::NamedInput<std::string_view>> {};

// The recorder's fields are separated by one space; awk takes runs of spaces
// and tabs as one separator but the JSON only after two single spaces, and
// otherwise it is the whole line.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(SplitTracesSpacesTest, TheTraceIsNamedAndTheJsonIsTheWholeLine) {
  std::string_view line = GetParam().input;
  TraceSplit split = SplitTraces(absl::StrCat(line, "\n"));
  ASSERT_EQ(split.files.size(), 1);
  EXPECT_EQ(split.files[0].name, "t@2");
  EXPECT_EQ(split.files[0].contents, absl::StrCat(line, "\n"));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, SplitTracesSpacesTest,
    testing::Values(
        bedrock::NamedInput<std::string_view>{
            "ADoubleSpaceStillNamesTheTraceButTheJsonIsTheWholeLine",
            R"(DCFS-TRACE t  2 {"ev":"begin","db":{}})"},
        bedrock::NamedInput<std::string_view>{
            "ASpaceRightAfterTheTagLeavesTheJsonTheWholeLine",
            R"(DCFS-TRACE  t 2 {"ev":"begin","db":{}})"}),
    bedrock::CaseName());

TEST(SplitTracesTest,
     ATabBetweenTheFieldsSeparatesThemButTheJsonIsTheWholeLine) {
  std::string line =
      absl::StrCat("DCFS-TRACE t\t", R"(2 {"ev":"begin","db":{}})");
  TraceSplit split = SplitTraces(absl::StrCat(line, "\n"));
  ASSERT_EQ(split.files.size(), 1);
  EXPECT_EQ(split.files[0].name, "t@2");
  EXPECT_EQ(split.files[0].contents, absl::StrCat(line, "\n"));
}

TEST(SplitTracesTest, ALineOfTwoFieldsTakesTheJsonForTheDirectory) {
  constexpr std::string_view kLine = R"(DCFS-TRACE t {"ev":"begin","db":{}})";
  TraceSplit split = SplitTraces(absl::StrCat(kLine, "\n"));
  ASSERT_EQ(split.files.size(), 1);
  EXPECT_EQ(split.files[0].name, R"(t@{"ev":"begin","db":{}})");
  EXPECT_EQ(split.files[0].contents, absl::StrCat(kLine, "\n"));
}

TEST(TraceTallyTest, ADepthLineThatIsNotADepthDoesNotHideALaterOne) {
  TraceTally tally = MakeTally("", "");
  EXPECT_THAT(tally.Add(Trace(), 0,
                        "The depth of the complete state graph search is x.\n"
                        "The depth of the complete state graph search is 3.\n"),
              HasSubstr("valid: t@2"));
}

TEST(CheckCutsTest, TheRootsLinesAreComparedAsAwkComparesThem) {
  // awk's == is numeric when both sides look like numbers: 2.0 is 2.
  TraceSplit split = SplitTraces(R"(DCFS-TRACE t 2 {"ev":"begin","db":{}})"
                                 "\n"
                                 R"(DCFS-TRACE t 2 {"ev":"clean"})"
                                 "\n"
                                 R"(DCFS-TRACE t 2.0 {"ev":"lookup"})"
                                 "\n"
                                 R"(DCFS-TRACE t 3 {"ev":"clean"})"
                                 "\n");
  CutCheck check = CheckCuts(split, "", "t@2", "", RootContents(split, "t@2"));
  EXPECT_EQ(check.bad_cuts, 0) << check.report;
}

TEST(CheckCutsTest, ANonNumberIsComparedAsAString) {
  // `t` against `t2` and `2e` (no exponent digits) against `2` differ.
  TraceSplit split = SplitTraces(R"(DCFS-TRACE t 2 {"ev":"begin","db":{}})"
                                 "\n"
                                 R"(DCFS-TRACE t 2 {"ev":"clean"})"
                                 "\n"
                                 R"(DCFS-TRACE t 2e {"ev":"lookup"})"
                                 "\n"
                                 R"(DCFS-TRACE t 2e. {"ev":"lookup"})"
                                 "\n"
                                 R"(DCFS-TRACE t +. {"ev":"lookup"})"
                                 "\n"
                                 R"(DCFS-TRACE t 2x {"ev":"lookup"})"
                                 "\n");
  CutCheck check = CheckCuts(split, "", "t@2", "", RootContents(split, "t@2"));
  EXPECT_EQ(check.bad_cuts, 1);
  EXPECT_THAT(check.report, HasSubstr("(4 later lines of the run)"));
}

// The lines after the clean of the root `t@<dir>` that are not its own: a run
// of `t` lines with these directories after it.
CutCheck RootThenLines(std::string_view dir, std::string_view later_dir) {
  TraceSplit split = SplitTraces(
      absl::StrCat(R"(DCFS-TRACE t )", dir, R"( {"ev":"begin","db":{}})", "\n",
                   R"(DCFS-TRACE t )", dir, R"( {"ev":"clean"})", "\n",
                   R"(DCFS-TRACE t )", later_dir, R"( {"ev":"lookup"})", "\n"));
  std::string root = absl::StrCat("t@", dir);
  return CheckCuts(split, "", root, "", RootContents(split, root));
}

TEST(CheckCutsTest, SignsAndExponentsOfNumbersAreReadAsAwkReadsThem) {
  EXPECT_EQ(RootThenLines("-2", "-2.0").bad_cuts, 0);
  EXPECT_EQ(RootThenLines("2", "2E0").bad_cuts, 0);
  EXPECT_EQ(RootThenLines("2", "2e+0").bad_cuts, 0);
  // Too large for a double: infinity on both sides, equal.
  EXPECT_EQ(RootThenLines("1e999", "1e998").bad_cuts, 0);
}

TEST(CheckCutsTest, ANumberAndANonNumberAreComparedAsStrings) {
  EXPECT_EQ(RootThenLines("2", "x").bad_cuts, 1);
  EXPECT_EQ(RootThenLines("x", "2").bad_cuts, 1);
  EXPECT_EQ(RootThenLines("2", "2x").bad_cuts, 1);
}

// --- Slice 0 of the pure-core study: the guests write every trace ---------

// A file's trace begins only where the model's Init holds (an open that
// finds no shared fd), and within one daemon process only once: a second
// begin of it comes from a later process, whose opens start from no shared
// fd, after a crash reval.tla has no step for. So it starts a new segment,
// a trace of its own, and so does a begin after a cut; the earlier segment
// ends where its process did.
TEST(SplitTracesTest, ABeginInALaterRunStartsANewSegment) {
  TraceSplit split =
      SplitTraces(R"(DCFS-REVAL t 7 {"run":1,"ev":"begin"})"
                  "\n"
                  R"(DCFS-REVAL t 7 {"run":1,"ev":"open","n":1})"
                  "\n"
                  R"(DCFS-REVAL t 7 {"run":2,"ev":"begin"})"
                  "\n"
                  R"(DCFS-REVAL t 7 {"run":2,"ev":"open","n":2})"
                  "\n"
                  R"(DCFS-REVAL t 7 {"run":2,"ev":"cut","why":"x: y"})"
                  "\n"
                  R"(DCFS-REVAL t 7 {"run":3,"ev":"begin"})"
                  "\n"
                  R"(DCFS-REVAL t 7 {"run":3,"ev":"open","n":3})"
                  "\n");
  // In the order of the files' names, "t@7.2.jsonl" before "t@7.jsonl".
  ASSERT_EQ(split.files.size(), 3);
  EXPECT_EQ(split.files[2].name, "reval/t@7");
  EXPECT_EQ(split.files[2].contents, R"({"run":1,"ev":"begin"})"
                                     "\n"
                                     R"({"run":1,"ev":"open","n":1})"
                                     "\n");
  EXPECT_EQ(split.files[0].name, "reval/t@7.2");
  EXPECT_EQ(split.files[0].contents, R"({"run":2,"ev":"begin"})"
                                     "\n"
                                     R"({"run":2,"ev":"open","n":2})"
                                     "\n");
  EXPECT_EQ(split.files[1].name, "reval/t@7.3");
  EXPECT_EQ(split.files[1].contents, R"({"run":3,"ev":"begin"})"
                                     "\n"
                                     R"({"run":3,"ev":"open","n":3})"
                                     "\n");
  EXPECT_THAT(
      split.ends,
      ElementsAre(Pair("reval/t@7.2", R"({"run":2,"ev":"cut","why":"x: y"})")));
  EXPECT_THAT(split.end_events, ElementsAre(1));
  EXPECT_THAT(split.problems, testing::IsEmpty());
}

// The recorder begins a trace once per daemon process (run): a second begin
// within one run, of any kind, is a broken promise of the recorder, which
// fails the run; it starts nothing.
TEST(SplitTracesTest, ASecondBeginWithinOneRunIsAProblem) {
  TraceSplit split = SplitTraces(R"(DCFS-REVAL t 7 {"run":1,"ev":"begin"})"
                                 "\n"
                                 R"(DCFS-REVAL t 7 {"run":1,"ev":"open"})"
                                 "\n"
                                 R"(DCFS-REVAL t 7 {"run":1,"ev":"begin"})"
                                 "\n"
                                 R"(DCFS-LIFE t 9 {"run":1,"ev":"begin"})"
                                 "\n"
                                 R"(DCFS-LIFE t 9 {"run":1,"ev":"begin"})"
                                 "\n");
  ASSERT_EQ(split.files.size(), 2);
  EXPECT_EQ(split.files[0].name, "reval/t@7");
  EXPECT_THAT(split.problems,
              ElementsAre(HasSubstr("reval/t@7 begins twice in run 1"),
                          HasSubstr("life/t@9 begins twice in run 1")));
}

// A test's recorder stamps no run: a later begin is dropped and counted, of
// a file's trace as of a directory's (the one recorder begins each once).
TEST(SplitTracesTest, ALaterBeginWithNoRunIsDroppedAndCounted) {
  TraceSplit split = SplitTraces(R"(DCFS-REVAL t 7 {"ev":"begin"})"
                                 "\n"
                                 R"(DCFS-REVAL t 7 {"ev":"open"})"
                                 "\n"
                                 R"(DCFS-REVAL t 7 {"ev":"begin"})"
                                 "\n"
                                 R"(DCFS-REVAL t 7 {"ev":"release"})"
                                 "\n");
  ASSERT_EQ(split.files.size(), 1);
  EXPECT_EQ(split.files[0].contents, R"({"ev":"begin"})"
                                     "\n"
                                     R"({"ev":"open"})"
                                     "\n"
                                     R"({"ev":"release"})"
                                     "\n");
  EXPECT_EQ(split.kinds["RevalTrace"].repeats, 1);
  EXPECT_THAT(split.problems, testing::IsEmpty());
}

// Where each kind's lines went: into a trace (begin lines included), to the
// line that ended one, after its end, or before any begin of their key.
TEST(SplitTracesTest, CountsWhereEachKindsLinesWent) {
  TraceSplit split = SplitTraces(kSerial);
  const KindLines &dirs = split.kinds["Trace"];
  EXPECT_EQ(dirs.lines, kTraceLines);
  EXPECT_EQ(dirs.traced, 4);
  EXPECT_EQ(dirs.begins, 2);
  EXPECT_EQ(dirs.cuts, 1);
  EXPECT_EQ(dirs.gone, 0);
  EXPECT_EQ(dirs.after_end, 1);
  EXPECT_EQ(dirs.untraced, 1);
  const KindLines &files = split.kinds["RevalTrace"];
  EXPECT_EQ(files.lines, 4);
  EXPECT_EQ(files.traced, 2);
  EXPECT_EQ(files.begins, 1);
  EXPECT_EQ(files.cuts, 1);
  EXPECT_EQ(files.after_end, 1);
  EXPECT_EQ(files.untraced, 0);
  EXPECT_EQ(split.kinds["LifetimeTrace"].traced, 2);
  EXPECT_EQ(split.kinds["IdentTrace"].begins, 1);
  // t@3 was cut at its first event; reval/t@7 after one.
  EXPECT_THAT(split.end_events, ElementsAre(0, 1));
}

TEST(SplitTracesTest, AGoneLineEndsATraceAndIsCountedApart) {
  TraceSplit split = SplitTraces(R"(DCFS-TRACE t 2 {"ev":"begin","db":{}})"
                                 "\n"
                                 R"(DCFS-TRACE t 2 {"ev":"gone"})"
                                 "\n");
  EXPECT_EQ(split.kinds["Trace"].gone, 1);
  EXPECT_EQ(split.kinds["Trace"].cuts, 0);
}

TEST(CutLinesTest, AreKeyedOnWhatTheCutIsAndWhereAndNumberedWhenAlike) {
  TraceSplit split = SplitTraces(
      R"(DCFS-TRACE t 2 {"ev":"begin","db":{}})"
      "\n"
      R"(DCFS-TRACE t 5 {"ev":"begin","db":{}})"
      "\n"
      R"(DCFS-TRACE t 6 {"ev":"begin","db":{}})"
      "\n"
      R"(DCFS-TRACE t 2 {"i":4,"c":"A","ev":"cut","why":"link: x","path":"/a"})"
      "\n"
      R"(DCFS-TRACE t 5 {"i":5,"c":"B","ev":"cut","why":"link: x","path":"/b"})"
      "\n"
      R"(DCFS-TRACE t 6 {"i":6,"c":"B","ev":"cut","why":"link: x","path":"/b"})"
      "\n"
      R"(DCFS-TRACE t 9 {"ev":"begin","db":{}})"
      "\n"
      R"(DCFS-TRACE t 9 {"ev":"gone"})"
      "\n"
      R"(DCFS-REVAL t 7 {"ev":"begin"})"
      "\n"
      R"(DCFS-REVAL t 7 {"ev":"cut","why":"failed: \"q\""})"
      "\n");
  // A gone line is no cut: the directory went, the model's step and all.
  // A cut line with no path (a test's recorder's) is at "?".
  EXPECT_THAT(
      CutLines(split, "s"),
      ElementsAre("s dir link: x at /a #1", "s dir link: x at /b #1",
                  "s dir link: x at /b #2", R"(s file failed: \"q\" at ? #1)"));
}

// The list (test/qemu/trace_cuts.txt) holds exactly the suite's cuts: one
// the run reached that is not listed fails it, and so does a listed one the
// run did not reach (the list only shrinks: the line goes).
TEST(CheckCutListTest, TheRunsCutsMustBeExactlyTheListedOnes) {
  TraceSplit split = SplitTraces(
      R"(DCFS-TRACE t 2 {"ev":"begin","db":{}})"
      "\n"
      R"(DCFS-TRACE t 2 {"ev":"lookup"})"
      "\n"
      R"(DCFS-TRACE t 2 {"i":4,"c":"A","ev":"cut","why":"link: x","path":"/d"})"
      "\n");
  constexpr std::string_view kListed =
      "# A comment.\n"
      "\n"
      "other dir link: x at /d #1\n"
      "s dir link: x at /d #1\n";
  CutCheck exact = CheckCutList(split, "s", kListed);
  EXPECT_EQ(exact.bad_cuts, 0);
  // Where it fell: its trace, the events before it, the C++ call.
  EXPECT_THAT(exact.report,
              HasSubstr("s dir link: x at /d #1: t@2 after 1 events"));
  EXPECT_THAT(exact.report, HasSubstr(R"("c":"A")"));

  CutCheck unlisted = CheckCutList(split, "s", "other dir link: x at /d #1\n");
  EXPECT_EQ(unlisted.bad_cuts, 1);
  EXPECT_THAT(unlisted.report, HasSubstr("trace_validate: CUT NOT LISTED: s "
                                         "dir link: x at /d #1"));

  // The same cut in another directory is another cut.
  CutCheck moved = CheckCutList(split, "s", "s dir link: x at /e #1\n");
  EXPECT_EQ(moved.bad_cuts, 2);

  CutCheck gone = CheckCutList(
      split, "s", "s dir link: x at /d #1\ns dir boundary: y at /d #1\n");
  EXPECT_EQ(gone.bad_cuts, 1);
  EXPECT_THAT(gone.report,
              HasSubstr("trace_validate: LISTED CUT NOT REACHED: s dir "
                        "boundary: y at /d #1"));
}

// A tally with one valid trace of each of `modules` ("Trace", ...).
TraceTally ValidOf(const std::vector<std::string> &modules) {
  TraceTally tally = MakeTally("", "");
  for (const std::string &module : modules) {
    tally.Add(TraceFile{.name = absl::StrCat(module, "/t@2"),
                        .module = module,
                        .contents = Trace().contents},
              0, TlcOutput(kValidDepth));
  }
  return tally;
}

// A run of suite `s` with one cut, after one event, and a tally with one
// valid trace of each kind (two events each): what kExactMatching pins.
TraceSplit ExactSplit() {
  return SplitTraces(
      R"(DCFS-TRACE t 2 {"run":1,"ev":"begin","db":{}})"
      "\n"
      R"(DCFS-TRACE t 2 {"run":1,"ev":"lookup"})"
      "\n"
      R"(DCFS-TRACE t 2 {"run":1,"c":"A","ev":"cut","why":"link: x","path":"/d"})"
      "\n");
}

TraceTally AllKinds() {
  return ValidOf({"Trace", "RevalTrace", "LifetimeTrace", "IdentTrace"});
}

constexpr std::string_view kExactMatching =
    "# A comment.\n"
    "\n"
    "other kind Trace valid 9 events 9\n"
    "s kind Trace valid 1 events 2\n"
    "s kind RevalTrace valid 1 events 2\n"
    "s kind LifetimeTrace valid 1 events 2\n"
    "s kind IdentTrace valid 1 events 2\n"
    "s cut dir link: x at /d #1 after 1\n";

// An exact run's valid traces and events of each kind, and the events before
// each cut, are exactly the pinned ones.
TEST(CheckExactTest, TheRunsNumbersMatchThePinnedOnes) {
  CutCheck check = CheckExact(ExactSplit(), AllKinds(), "s", kExactMatching);
  EXPECT_EQ(check.bad_cuts, 0);
  EXPECT_THAT(check.report, Not(HasSubstr("EXACT")));
}

TEST(CheckExactTest, FewerValidTracesThanPinnedFailNamingBoth) {
  std::string pinned = absl::StrReplaceAll(
      kExactMatching, {{"s kind Trace valid 1", "s kind Trace valid 2"}});
  CutCheck check = CheckExact(ExactSplit(), AllKinds(), "s", pinned);
  EXPECT_EQ(check.bad_cuts, 1);
  EXPECT_THAT(check.report,
              HasSubstr("trace_validate: EXACT MISMATCH: s kind Trace: "
                        "expected 2 valid traces, actual 1"));
}

TEST(CheckExactTest, MoreValidTracesThanPinnedFail) {
  TraceTally twice =
      ValidOf({"Trace", "Trace", "RevalTrace", "LifetimeTrace", "IdentTrace"});
  CutCheck check = CheckExact(ExactSplit(), twice, "s", kExactMatching);
  // Two valid traces and four events, where one and two are pinned.
  EXPECT_EQ(check.bad_cuts, 2);
  EXPECT_THAT(check.report, HasSubstr("s kind Trace: expected 1 valid traces, "
                                      "actual 2"));
  EXPECT_THAT(check.report, HasSubstr("s kind Trace: expected 2 events "
                                      "validated, actual 4"));
}

TEST(CheckExactTest, AnEarlierOrLaterCutFails) {
  std::string later =
      absl::StrReplaceAll(kExactMatching, {{"#1 after 1", "#1 after 3"}});
  CutCheck check = CheckExact(ExactSplit(), AllKinds(), "s", later);
  EXPECT_EQ(check.bad_cuts, 1);
  EXPECT_THAT(check.report,
              HasSubstr("trace_validate: EXACT MISMATCH: s cut dir link: x at "
                        "/d #1: expected after 3 events, actual 1"));
  std::string earlier =
      absl::StrReplaceAll(kExactMatching, {{"#1 after 1", "#1 after 0"}});
  CutCheck early = CheckExact(ExactSplit(), AllKinds(), "s", earlier);
  EXPECT_EQ(early.bad_cuts, 1);
  EXPECT_THAT(early.report, HasSubstr("expected after 0 events, actual 1"));
}

TEST(CheckExactTest, ACutWithoutAPinAndAPinWithoutACutFail) {
  std::string no_pin = absl::StrReplaceAll(
      kExactMatching, {{"s cut dir link: x at /d #1 after 1\n", ""}});
  CutCheck unpinned = CheckExact(ExactSplit(), AllKinds(), "s", no_pin);
  EXPECT_EQ(unpinned.bad_cuts, 1);
  EXPECT_THAT(unpinned.report,
              HasSubstr("trace_validate: EXACT MISMATCH: s cut dir link: x at "
                        "/d #1: no pinned position, actual after 1 events"));
  CutCheck unreached = CheckExact(
      ExactSplit(), AllKinds(), "s",
      absl::StrCat(kExactMatching, "s cut dir link: x at /e #1 after 4\n"));
  EXPECT_EQ(unreached.bad_cuts, 1);
  EXPECT_THAT(unreached.report,
              HasSubstr("trace_validate: EXACT MISMATCH: s cut dir link: x at "
                        "/e #1: pinned after 4 events, the run has no such "
                        "cut"));
}

// A suite the file has no line of cannot pass: disabling the check by
// leaving the suite out is a failure, not a pass.
TEST(CheckExactTest, ASuiteWithNoLinesFails) {
  CutCheck check = CheckExact(ExactSplit(), AllKinds(), "s",
                              "other kind Trace valid 9 events 9\n");
  EXPECT_GE(check.bad_cuts, 1);
  EXPECT_THAT(check.report,
              HasSubstr("trace_validate: EXACT MISMATCH: s: no line of "
                        "the exact list"));
  EXPECT_GE(CheckExact(ExactSplit(), AllKinds(), "s", "").bad_cuts, 1);
}

// A kind the run has but the suite does not pin cannot go unchecked.
TEST(CheckExactTest, AKindWithoutALineFails) {
  std::string missing = absl::StrReplaceAll(
      kExactMatching, {{"s kind IdentTrace valid 1 events 2\n", ""}});
  CutCheck check = CheckExact(ExactSplit(), AllKinds(), "s", missing);
  EXPECT_EQ(check.bad_cuts, 1);
  EXPECT_THAT(check.report, HasSubstr("s kind IdentTrace: no pinned count, "
                                      "actual 1 valid traces"));
}

// Zero pins nothing: a kind pinned at no valid traces or no events fails even
// where the run really has none, since a daemon's run writes every kind.
TEST(CheckExactTest, AZeroCountFails) {
  std::string zero = absl::StrReplaceAll(
      kExactMatching,
      {{"s kind Trace valid 1 events 2", "s kind Trace valid 0 events 0"}});
  CutCheck check = CheckExact(
      ExactSplit(), ValidOf({"RevalTrace", "LifetimeTrace", "IdentTrace"}), "s",
      zero);
  EXPECT_GE(check.bad_cuts, 1);
  EXPECT_THAT(check.report, HasSubstr("trace_validate: EXACT MISMATCH: s kind "
                                      "Trace: pinned at 0"));
  // Either number alone at 0 is as good as none.
  std::string no_events = absl::StrReplaceAll(
      kExactMatching,
      {{"s kind Trace valid 1 events 2", "s kind Trace valid 1 events 0"}});
  EXPECT_THAT(CheckExact(ExactSplit(), AllKinds(), "s", no_events).report,
              HasSubstr("s kind Trace: pinned at 0"));
}

// A line of the suite the check cannot read, or that pins twice, fails the
// run rather than being skipped: a typo cannot loosen the check.
TEST(CheckExactTest, ALineItCannotReadOrAThingPinnedTwiceFails) {
  auto with = [](std::string_view line) {
    return CheckExact(ExactSplit(), AllKinds(), "s",
                      absl::StrCat(kExactMatching, line, "\n"));
  };
  EXPECT_THAT(with("s cut dir link: x at /e #1").report,
              HasSubstr("s: a cut line needs `after <events>`"));
  EXPECT_THAT(with("s cut dir link: x at /e #1 after many").report,
              HasSubstr("s: a cut line needs `after <events>`"));
  EXPECT_THAT(with("s kind Trace valid 1").report,
              HasSubstr("s: a kind line is `kind <module> valid N events M`"));
  EXPECT_THAT(with("s kind Trace valid x events 2").report,
              HasSubstr("s: a kind line is `kind <module> valid N events M`"));
  EXPECT_THAT(with("s kind Trace valid 1 events x").report,
              HasSubstr("s: a kind line is `kind <module> valid N events M`"));
  EXPECT_THAT(with("s kind Trace valid 1 count 2").report,
              HasSubstr("s: a kind line is `kind <module> valid N events M`"));
  EXPECT_THAT(with("s kind Trace few 1 events 2").report,
              HasSubstr("s: a kind line is `kind <module> valid N events M`"));
  EXPECT_THAT(with("s dir link: x at /d #1 after 1").report,
              HasSubstr("s: a line is a `kind` or a `cut` line"));
  EXPECT_THAT(with("s cut dir link: x at /d #1 after 1").report,
              HasSubstr("s: the cut is pinned twice"));
  EXPECT_THAT(with("s kind Trace valid 1 events 2").report,
              HasSubstr("s: the kind is pinned twice"));
  EXPECT_EQ(with("s kind Trace valid 1 events 2").bad_cuts, 1);
  // A kind the daemon's recorder does not write is not a pin of anything.
  CutCheck unknown = with("s kind Gone valid 1 events 2");
  EXPECT_EQ(unknown.bad_cuts, 1);
  EXPECT_THAT(unknown.report,
              HasSubstr("s kind Gone: pinned, but the daemon's recorder "
                        "writes no such kind"));
}

// A UML guest (options.uml) is held to its exact list by CheckRun: its
// numbers, and the list itself.
TEST(CheckRunTest, AUmlGuestIsHeldToItsExactList) {
  TraceValidateOptions options;
  options.daemon = true;
  options.uml = true;
  options.cut_list = "cuts.txt";
  options.cut_list_suite = "s";
  options.exact_list = "exact.txt";
  constexpr std::string_view kCuts = "s dir link: x at /d #1\n";
  EXPECT_EQ(
      CheckRun(ExactSplit(), AllKinds(), options, kCuts, "", kExactMatching)
          .bad_cuts,
      0);
  CutCheck moved = CheckRun(
      ExactSplit(), AllKinds(), options, kCuts, "",
      absl::StrReplaceAll(kExactMatching, {{"#1 after 1", "#1 after 2"}}));
  EXPECT_EQ(moved.bad_cuts, 1);
  EXPECT_THAT(moved.report, HasSubstr("EXACT MISMATCH"));
  EXPECT_GE(CheckRun(ExactSplit(), AllKinds(), options, kCuts, "", "").bad_cuts,
            1);
  // A QEMU guest keeps today's rule: no exact list is read.
  TraceValidateOptions qemu = options;
  qemu.uml = false;
  qemu.exact_list.clear();
  EXPECT_EQ(CheckRun(ExactSplit(), AllKinds(), qemu, kCuts, "", "").bad_cuts,
            0);
}

TEST(ParseOptionsTest, AUmlGuestNeedsItsExactListAndNoOtherDoes) {
  constexpr std::string_view kBase =
      "java=j\nclasspath=c\nlock=false\ntrace_cfg=t\nreval_cfg=r\n"
      "life_cfg=l\nident_cfg=i\nlauncher=l\nrun_qemu=q\n"
      "cut_list=c\ncut_list_suite=s\n";
  constexpr std::string_view kUml =
      "uml=true\nguest_arg=--time-travel=ext\nguest_arg=--seed\n";
  EXPECT_THAT(
      ParseTraceValidateOptions(
          absl::StrCat(kBase, kUml, "exact_list=e.txt\n")),
      IsOkAndHolds(testing::Field(&TraceValidateOptions::exact_list, "e.txt")));
  EXPECT_THAT(ParseTraceValidateOptions(absl::StrCat(kBase, kUml)),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("a uml guest needs exact_list")));
  EXPECT_THAT(
      ParseTraceValidateOptions(absl::StrCat(kBase, "exact_list=e.txt\n")),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("exact_list is for a uml guest")));
}

// A daemon's run (its lines carry run numbers: TraceRecorder::DaemonProcess)
// must have at least one valid trace of every kind the daemon's recorder
// writes, so a guest that stops writing a kind fails; a test's own recorder
// (no run numbers) writes the kinds its scenario asks for, and is not held to
// it.
TEST(CheckRunTest, ADaemonsRunNeedsAValidTraceOfEveryKind) {
  TraceSplit daemon =
      SplitTraces(R"(DCFS-TRACE t 2 {"run":1,"ev":"begin","db":{}})"
                  "\n"
                  R"(DCFS-TRACE t 2 {"run":1,"ev":"lookup"})"
                  "\n");
  TraceValidateOptions options;
  options.daemon = true;
  CutCheck only_dirs = CheckRun(daemon, ValidOf({"Trace"}), options, "", "");
  EXPECT_EQ(only_dirs.bad_cuts, 3);
  EXPECT_THAT(only_dirs.report,
              HasSubstr("trace_validate: NO VALID TRACE: LifetimeTrace"));
  EXPECT_EQ(
      CheckRun(daemon,
               ValidOf({"Trace", "RevalTrace", "LifetimeTrace", "IdentTrace"}),
               options, "", "")
          .bad_cuts,
      0);
  // A test's own recorder (not declared a daemon's run) is not held to it.
  TraceSplit harness = SplitTraces(R"(DCFS-TRACE t 2 {"ev":"begin","db":{}})"
                                   "\n"
                                   R"(DCFS-TRACE t 2 {"ev":"lookup"})"
                                   "\n");
  TraceValidateOptions test_recorder;
  EXPECT_EQ(
      CheckRun(harness, ValidOf({"Trace"}), test_recorder, "", "").bad_cuts, 0);
}

// Whether a run is a daemon's is declared (tla_trace_test's daemon), not
// read from the log: a declared daemon's run with no line carrying a run
// number (main_recorder.cc no longer making a DaemonProcess) fails, and so
// does a missing kind, even though nothing in the log says "daemon".
TEST(CheckRunTest, ADeclaredDaemonsRunWithoutRunNumbersFails) {
  TraceSplit unstamped = SplitTraces(R"(DCFS-TRACE t 2 {"ev":"begin","db":{}})"
                                     "\n"
                                     R"(DCFS-TRACE t 2 {"ev":"lookup"})"
                                     "\n");
  TraceValidateOptions options;
  options.daemon = true;
  CutCheck check =
      CheckRun(unstamped,
               ValidOf({"Trace", "RevalTrace", "LifetimeTrace", "IdentTrace"}),
               options, "", "");
  EXPECT_EQ(check.bad_cuts, 1);
  EXPECT_THAT(check.report,
              HasSubstr("trace_validate: NO RUN NUMBER: a daemon's run"));
  EXPECT_EQ(CheckRun(unstamped, ValidOf({"Trace"}), options, "", "").bad_cuts,
            4);
}

// The other direction: a log whose lines carry run numbers (a daemon's) under
// a target that does not declare daemon would be held to nothing, so it
// fails; the declaration is checked against the log both ways.
TEST(CheckRunTest, AnUndeclaredDaemonsRunFails) {
  TraceSplit stamped =
      SplitTraces(R"(DCFS-TRACE t 2 {"run":1,"ev":"begin","db":{}})"
                  "\n"
                  R"(DCFS-TRACE t 2 {"run":1,"ev":"lookup"})"
                  "\n");
  TraceValidateOptions undeclared;
  CutCheck check = CheckRun(stamped, ValidOf({"Trace"}), undeclared, "", "");
  EXPECT_EQ(check.bad_cuts, 1);
  EXPECT_THAT(check.report,
              HasSubstr("trace_validate: UNDECLARED DAEMON: lines carry run "
                        "numbers but the target does not declare daemon"));
}

TEST(ParseOptionsTest, ReadsDaemon) {
  constexpr std::string_view kBase =
      "java=j\nclasspath=c\nlock=false\ntrace_cfg=t\nreval_cfg=r\n"
      "life_cfg=l\nident_cfg=i\nlog=l\n";
  EXPECT_THAT(
      ParseTraceValidateOptions(absl::StrCat(kBase, "daemon=true\n")),
      IsOkAndHolds(testing::Field(&TraceValidateOptions::daemon, true)));
  EXPECT_THAT(
      ParseTraceValidateOptions(kBase),
      IsOkAndHolds(testing::Field(&TraceValidateOptions::daemon, false)));
  EXPECT_THAT(
      ParseTraceValidateOptions(absl::StrCat(kBase, "daemon=false\n")),
      IsOkAndHolds(testing::Field(&TraceValidateOptions::daemon, false)));
  EXPECT_THAT(ParseTraceValidateOptions(absl::StrCat(kBase, "daemon=yes\n")),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

// The run number is the JSON's first field, as the recorder writes it
// (TraceRecorder::WriteLine): `"run":` anywhere else (a later field, or
// inside a string) is no run.
TEST(SplitTracesTest, ARunIsOnlyTheFirstField) {
  TraceSplit split = SplitTraces(
      R"(DCFS-TRACE t 2 {"ev":"begin","why":"a \"run\":5","run":5,"db":{}})"
      "\n");
  EXPECT_FALSE(split.daemon);
  TraceSplit stamped =
      SplitTraces(R"(DCFS-TRACE t 2 {"run":5,"ev":"begin","db":{}})"
                  "\n");
  EXPECT_TRUE(stamped.daemon);
}

// A database's run counter only grows: a begin of a lower run than one the
// trace's lines already carried is a problem.
TEST(SplitTracesTest, ABeginOfALowerRunIsAProblem) {
  TraceSplit split =
      SplitTraces(R"(DCFS-TRACE t 2 {"run":2,"ev":"begin","db":{}})"
                  "\n"
                  R"(DCFS-TRACE t 3 {"run":1,"ev":"begin","db":{}})"
                  "\n");
  EXPECT_THAT(split.problems,
              ElementsAre(HasSubstr("t@3 begins in run 1 after run 2")));
}

// The run's judgement besides TLC's (what trace_validate_main.cc decides
// by): a listed cut the run did not reach, a cut not listed and a problem of
// the split each fail it.
TEST(CheckRunTest, ListsAndProblemsEachFailTheRun) {
  TraceSplit split = SplitTraces(
      R"(DCFS-TRACE t 2 {"run":1,"ev":"begin","db":{}})"
      "\n"
      R"(DCFS-TRACE t 2 {"run":1,"ev":"lookup"})"
      "\n"
      R"(DCFS-TRACE t 2 {"run":1,"c":"A","ev":"cut","why":"link: x","path":"/d"})"
      "\n");
  TraceTally tally =
      ValidOf({"Trace", "RevalTrace", "LifetimeTrace", "IdentTrace"});
  TraceValidateOptions options;
  options.cut_list = "cuts.txt";
  options.cut_list_suite = "s";
  options.daemon = true;  // the lines carry run numbers
  constexpr std::string_view kCuts = "s dir link: x at /d #1\n";
  EXPECT_EQ(CheckRun(split, tally, options, kCuts, "").bad_cuts, 0);
  // A listed cut the run did not reach.
  EXPECT_EQ(CheckRun(split, tally, options,
                     absl::StrCat(kCuts, "s dir link: x at /e #1\n"), "")
                .bad_cuts,
            1);
  // A cut the list does not have (its category is allowed by no line).
  EXPECT_EQ(CheckRun(split, tally, options, "", "").bad_cuts, 2);
  // A second begin within one run.
  TraceSplit twice =
      SplitTraces(R"(DCFS-TRACE t 2 {"run":1,"ev":"begin","db":{}})"
                  "\n"
                  R"(DCFS-TRACE t 2 {"run":1,"ev":"begin","db":{}})"
                  "\n");
  CutCheck problem = CheckRun(twice, tally, options, "", "");
  EXPECT_EQ(problem.bad_cuts, 1);
  EXPECT_THAT(problem.report, HasSubstr("t@2 begins twice in run 1"));
}

// Within any run, not only the one that began the trace: begin in run 1,
// again in run 2 (a later process's first look: dropped and counted), and
// again in run 2 (a broken promise).
TEST(SplitTracesTest, ASecondBeginWithinALaterRunIsAProblemToo) {
  TraceSplit split =
      SplitTraces(R"(DCFS-TRACE t 2 {"run":1,"ev":"begin","db":{}})"
                  "\n"
                  R"(DCFS-TRACE t 2 {"run":2,"ev":"begin","db":{}})"
                  "\n"
                  R"(DCFS-TRACE t 2 {"run":2,"ev":"begin","db":{}})"
                  "\n");
  EXPECT_THAT(split.problems,
              ElementsAre(HasSubstr("t@2 begins twice in run 2")));
}

TEST(SplitTracesTest, ABeginOfALaterRunOfADirectoryIsDroppedAndCounted) {
  TraceSplit split =
      SplitTraces(R"(DCFS-TRACE t 2 {"run":1,"ev":"begin","db":{}})"
                  "\n"
                  R"(DCFS-LIFE t 9 {"run":1,"ev":"begin"})"
                  "\n"
                  R"(DCFS-TRACE t 2 {"run":2,"ev":"begin","db":{}})"
                  "\n"
                  R"(DCFS-LIFE t 9 {"run":2,"ev":"begin"})"
                  "\n");
  EXPECT_THAT(split.problems, testing::IsEmpty());
  EXPECT_EQ(split.kinds["Trace"].repeats, 1);
  EXPECT_EQ(split.kinds["LifetimeTrace"].repeats, 1);
  EXPECT_EQ(split.files.size(), 2);
}

// A trace's file name is its trace's name made safe injectively: two
// names never share a file ('_' and every unsafe byte as `_` and two hex
// digits); RootFileName names a root's file the same way.
TEST(SplitTracesTest, NamesAreMadeSafeInjectively) {
  TraceSplit split =
      SplitTraces(R"(DCFS-TRACE e2e:/a/x.db 2 {"ev":"begin","db":{}})"
                  "\n"
                  R"(DCFS-TRACE e2e:/a_x.db 2 {"ev":"begin","db":{}})"
                  "\n");
  ASSERT_EQ(split.files.size(), 2);
  EXPECT_EQ(split.files[0].name, "e2e_3a_2fa_2fx.db@2");
  EXPECT_EQ(split.files[1].name, "e2e_3a_2fa_5fx.db@2");
  EXPECT_EQ(RootFileName("e2e:/a/x.db@2"), "e2e_3a_2fa_2fx.db@2");
  // A root with no directory is its trace's name made safe.
  EXPECT_EQ(RootFileName("e2e:/a"), "e2e_3a_2fa");
}

// Two keys whose files would share a name (a file's later segment against a
// trace of that name) is a problem of the run, never one trace for both.
TEST(SplitTracesTest, TwoKeysOfOneFileNameAreAProblem) {
  TraceSplit split = SplitTraces(R"(DCFS-REVAL t 7 {"run":1,"ev":"begin"})"
                                 "\n"
                                 R"(DCFS-REVAL t 7 {"run":2,"ev":"begin"})"
                                 "\n"
                                 R"(DCFS-REVAL t 7.2 {"run":2,"ev":"begin"})"
                                 "\n");
  EXPECT_THAT(split.problems,
              ElementsAre(HasSubstr("share the file name t@7.2")));
}

// The same clash the other way round: the later segment's begin is the
// second, so it starts nothing and is counted as a repeat.
TEST(SplitTracesTest, ALaterSegmentThatClashesStartsNothing) {
  TraceSplit split = SplitTraces(R"(DCFS-REVAL t 7.2 {"run":1,"ev":"begin"})"
                                 "\n"
                                 R"(DCFS-REVAL t 7 {"run":1,"ev":"begin"})"
                                 "\n"
                                 R"(DCFS-REVAL t 7 {"run":2,"ev":"begin"})"
                                 "\n");
  EXPECT_THAT(split.problems,
              ElementsAre(HasSubstr("share the file name t@7.2")));
  EXPECT_EQ(split.kinds["RevalTrace"].begins, 2);
  EXPECT_EQ(split.kinds["RevalTrace"].repeats, 1);
  EXPECT_EQ(split.files.size(), 2);
}

// A cut line with no why is listed with an empty one; a why with no
// closing quote runs to the end of the line.
TEST(CutLinesTest, AWhyThatIsMissingOrUnterminatedIsWhatTheLineSpells) {
  TraceSplit split = SplitTraces(R"(DCFS-REVAL t 7 {"ev":"begin"})"
                                 "\n"
                                 R"(DCFS-REVAL t 7 {"ev":"cut"})"
                                 "\n"
                                 R"(DCFS-REVAL t 8 {"ev":"begin"})"
                                 "\n"
                                 R"(DCFS-REVAL t 8 {"ev":"cut","why":"a: b})"
                                 "\n");
  EXPECT_THAT(CutLines(split, "s"),
              ElementsAre("s file  at ? #1", "s file a: b} at ? #1"));
}

TEST(ListedCategoriesTest, AreTheCategoriesOfTheSuitesLines) {
  EXPECT_EQ(ListedCategories("# x: y\n"
                             "s dir link: a at /x #1\n"
                             "s dir link: a at /x #2\n"
                             "s file failed: b at /y #1\n"
                             "other dir boundary: c at /z #1\n",
                             "s"),
            "failed,link");
  EXPECT_EQ(ListedCategories("", "s"), "");
  // A line with no word after its kind, or no colon after that word, lists
  // no category.
  EXPECT_EQ(ListedCategories("s dir\ns dir link\n", "s"), "");
}

TEST(TlcOutputTest, ReadsItsSecondsAndItsStatesGenerated) {
  EXPECT_EQ(TlcSeconds("Finished in 01s at (2026-12-17 00:00:00)\n"), 1);
  EXPECT_EQ(TlcSeconds("Finished in 01min 05s at (x)\n"), 65);
  EXPECT_EQ(TlcSeconds("Finished in 02h 01min 05s at (x)\n"), 7265);
  EXPECT_EQ(TlcSeconds("nothing\n"), 0);
  // A word with no number, a time in milliseconds and a number with no
  // unit count as no seconds.
  EXPECT_EQ(TlcSeconds("Finished in x 12ms 7 03s at (x)\n"), 3);
  // A summary line with no leading number, or one too large to read,
  // leaves the states as they were; TLC groups digits with commas.
  EXPECT_EQ(TlcStates("1,234 states generated, 1 distinct\n"
                      ", states generated, 1 distinct\n"
                      "99999999999999999999 states generated, 1 distinct\n"),
            1234);
  EXPECT_EQ(TlcStates("Progress(3) at x: 9 states generated (9 s/min)\n"
                      "12 states generated, 11 distinct states found, 0 "
                      "states left on queue.\n"),
            12);
  EXPECT_EQ(TlcStates("Finished computing initial states: 1 distinct state "
                      "generated at x\n"),
            0);
}

// The table: each kind's lines, traces and events, the share checked, and
// TLC's time and states, from the split and the traces Add saw.
TEST(TraceTallyTest, TheTableCountsEachKind) {
  TraceSplit split = SplitTraces(R"(DCFS-TRACE t 2 {"ev":"begin","db":{}})"
                                 "\n"
                                 R"(DCFS-TRACE t 2 {"ev":"a"})"
                                 "\n"
                                 R"(DCFS-TRACE t 2 {"ev":"b"})"
                                 "\n"
                                 R"(DCFS-TRACE t 2 {"ev":"cut","why":"x: y"})"
                                 "\n"
                                 R"(DCFS-TRACE t 2 {"ev":"c"})"
                                 "\n");
  TraceTally tally = MakeTally("", "");
  tally.Add(Trace(), 0,
            absl::StrCat(TlcOutput(kValidDepth),
                         "Finished in 01min 05s at (x)\n"
                         "40 states generated, 30 distinct states found\n"));
  std::string table = tally.Table(split);
  // Two events checked of four: two before the cut, the cut, one after.
  EXPECT_THAT(table, HasSubstr("kind"));
  EXPECT_THAT(table, testing::ContainsRegex(
                         "Trace +5 +1 +1 +2 +2 +1 +1 +0 +50.0% +65 +40"));
}

TEST(ParseOptionsTest, ReadsTheCutListAndItsSuiteTogether) {
  constexpr std::string_view kBase =
      "java=j\nclasspath=c\nlock=false\ntrace_cfg=t\nreval_cfg=r\n"
      "life_cfg=l\nident_cfg=i\nlog=l\n";
  absl::StatusOr<TraceValidateOptions> options = ParseTraceValidateOptions(
      absl::StrCat(kBase, "cut_list=c.txt\ncut_list_suite=s\n"));
  ASSERT_TRUE(options.ok()) << options.status();
  EXPECT_EQ(options->cut_list, "c.txt");
  EXPECT_EQ(options->cut_list_suite, "s");
  EXPECT_THAT(ParseTraceValidateOptions(absl::StrCat(kBase, "cut_list=c\n")),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(
      ParseTraceValidateOptions(absl::StrCat(kBase, "cut_list_suite=s\n")),
      StatusIs(absl::StatusCode::kInvalidArgument));
}

// --- The TLC runs: started side by side, taken in order ----------------

constexpr int kMostRuns = 4;  // the most ParallelRuns may give in these tests
constexpr int kManyCpus = 16;
constexpr int kTwoCpus = 2;
constexpr int kThreeTraces = 3;
constexpr int kFourTraces = 4;
constexpr int kSixTraces = 6;
constexpr int kQuotaPeriod = 100000;
// A TLC run that ended by SIGKILL and by SIGABRT, as wait(2) has them.
constexpr int kSigkillStatus = 9;
constexpr int kSigabrtStatus = 6;
constexpr int kSigabrtShellStatus = 134;
constexpr int kSigkillShellStatus = 137;

// A trace of two events named for its place in a run.
TraceFile NamedTrace(int index) {
  TraceFile file = Trace();
  file.name = absl::StrCat("t", index, "@2");
  return file;
}

std::vector<TraceFile> NamedTraces(int count) {
  std::vector<TraceFile> files;
  files.reserve(static_cast<size_t>(count));
  for (int i = 0; i < count; ++i) files.push_back(NamedTrace(i));
  return files;
}

// The place of a trace made by NamedTrace.
int IndexOf(const TraceFile &file) { return file.name[1] - '0'; }

ProgramRun Printed(std::string output) {
  return ProgramRun{.wait_status = 0, .output = std::move(output)};
}

TEST(ParallelRunsTest, IsTheCpusTheProcessMayUseLessTheCgroupsQuota) {
  EXPECT_EQ(ParallelRuns(kManyCpus, "", kMostRuns), kMostRuns);
  EXPECT_EQ(ParallelRuns(kThreeTraces, "", kMostRuns), kThreeTraces);
  EXPECT_EQ(ParallelRuns(kManyCpus, "max 100000\n", kMostRuns), kMostRuns);
  EXPECT_EQ(ParallelRuns(kManyCpus, "200000 100000\n", kMostRuns), kTwoCpus);
  // A quota of a part of a CPU is a whole one more.
  EXPECT_EQ(ParallelRuns(kManyCpus, "150000 100000\n", kMostRuns), kTwoCpus);
  EXPECT_EQ(ParallelRuns(kManyCpus, "50000 100000\n", kMostRuns), 1);
  // A quota above the CPUs there are changes nothing.
  EXPECT_EQ(ParallelRuns(kTwoCpus, "800000 100000\n", kMostRuns), kTwoCpus);
  // Never none.
  EXPECT_EQ(ParallelRuns(0, "", kMostRuns), 1);
  EXPECT_EQ(ParallelRuns(kManyCpus, "0 100000\n", kMostRuns), 1);
  // A file that is not a quota is none.
  EXPECT_EQ(ParallelRuns(kManyCpus, "garbage", kMostRuns), kMostRuns);
  EXPECT_EQ(ParallelRuns(kManyCpus, "100 0\n", kMostRuns), kMostRuns);
  EXPECT_EQ(ParallelRuns(kManyCpus, "100000 x\n", kMostRuns), kMostRuns);
  EXPECT_EQ(
      ParallelRuns(kManyCpus, absl::StrCat("x ", kQuotaPeriod), kMostRuns),
      kMostRuns);
}

TEST(RunTlcOnAllTest, ATraceWithoutEventsIsNotRun) {
  std::vector<TraceFile> files = NamedTraces(kThreeTraces);
  files[1].contents = R"({"ev":"begin"})"
                      "\n";
  std::atomic<int> calls = 0;
  std::vector<TlcAnswer> answers =
      RunTlcOnAll(files, kTwoCpus, [&calls](const TraceFile &file) {
        calls.fetch_add(1);
        return absl::StatusOr<ProgramRun>(Printed(file.name));
      }).answers;
  ASSERT_EQ(answers.size(), files.size());
  EXPECT_EQ(calls.load(), kTwoCpus);
  EXPECT_TRUE(answers[0].ran);
  EXPECT_FALSE(answers[1].ran);
  EXPECT_TRUE(answers[2].ran);
  EXPECT_EQ(answers[2].output, "t2@2");
  // The tally counts it and says nothing of it.
  TraceTally tally = MakeTally("", "");
  EXPECT_THAT(TallyTlcAnswers(files, answers, tally), Not(HasSubstr("t1@2")));
}

// The answers are in the files' order whatever order the runs end in: the
// run of each file waits until the next file's has ended, so that they end
// last first.
TEST(RunTlcOnAllTest, TheAnswersAreInTheFilesOrderWhateverOrderTheRunsEndIn) {
  std::vector<TraceFile> files = NamedTraces(kFourTraces);
  std::vector<absl::Notification> ended(files.size());
  std::vector<TlcAnswer> answers =
      RunTlcOnAll(files, kFourTraces, [&ended](const TraceFile &file) {
        size_t index = static_cast<size_t>(IndexOf(file));
        if (index + 1 < ended.size()) ended[index + 1].WaitForNotification();
        ended[index].Notify();
        return absl::StatusOr<ProgramRun>(Printed(file.name));
      }).answers;
  ASSERT_EQ(answers.size(), files.size());
  for (size_t i = 0; i < files.size(); ++i) {
    EXPECT_EQ(answers[i].output, files[i].name) << i;
  }
}

// The runs a test's fake takes at once: how many are inside, and the most
// there have been. `wanted` runs entering are what AwaitEntered waits for.
class Overlap {
 public:
  explicit Overlap(int wanted) : wanted_(wanted) {}

  // Enters a run; returns how many have entered in all.
  int Enter() {
    int now = ++active_;
    int seen = most_;
    while (now > seen && !most_.compare_exchange_weak(seen, now)) {
    }
    int entered = ++entered_;
    if (entered == wanted_) all_in_.Notify();
    return entered;
  }
  // Waits until `wanted` runs have entered.
  void AwaitEntered() { all_in_.WaitForNotification(); }
  void Leave() { --active_; }
  int Most() const { return most_; }

 private:
  const int wanted_;
  std::atomic<int> active_ = 0;
  std::atomic<int> entered_ = 0;
  std::atomic<int> most_ = 0;
  absl::Notification all_in_;
};

// How many workers the library starts is a number a test reads, not a thing
// it can only see by scheduling: no more than the limit, none without a job.
TEST(TlcWorkersTest, AreTheLimitUnlessThereAreFewerJobsAndNeverNone) {
  EXPECT_EQ(TlcWorkers(kTwoCpus, kSixTraces), kTwoCpus);
  EXPECT_EQ(TlcWorkers(kMostRuns, kThreeTraces), kThreeTraces);
  EXPECT_EQ(TlcWorkers(kManyCpus, kTwoCpus), kTwoCpus);
  EXPECT_EQ(TlcWorkers(1, kSixTraces), 1);
  EXPECT_EQ(TlcWorkers(kMostRuns, 0), 1);
  EXPECT_EQ(TlcWorkers(0, kSixTraces), 1);
}

TEST(RunTlcOnAllTest, StartsNoMoreWorkersThanTheLimitOrTheJobs) {
  std::vector<TraceFile> files = NamedTraces(kSixTraces);
  auto fake = [](const TraceFile &file) {
    return absl::StatusOr<ProgramRun>(Printed(file.name));
  };
  EXPECT_EQ(RunTlcOnAll(files, kTwoCpus, fake).workers, kTwoCpus);
  EXPECT_EQ(RunTlcOnAll(files, 1, fake).workers, 1);
  EXPECT_EQ(RunTlcOnAll(files, kManyCpus, fake).workers, kSixTraces);
  files.resize(kThreeTraces);
  EXPECT_EQ(RunTlcOnAll(files, kMostRuns, fake).workers, kThreeTraces);
}

// With a limit of two over six jobs, two runs are in at once (each of the
// first two waits until the other is in) and no more than two are seen.
TEST(RunTlcOnAllTest, TwoRunAtOnceUnderALimitOfTwo) {
  std::vector<TraceFile> files = NamedTraces(kSixTraces);
  Overlap overlap(kTwoCpus);
  RunTlcOnAll(files, kTwoCpus, [&overlap](const TraceFile &file) {
    if (overlap.Enter() <= kTwoCpus) overlap.AwaitEntered();
    overlap.Leave();
    return absl::StatusOr<ProgramRun>(Printed(file.name));
  });
  EXPECT_EQ(overlap.Most(), kTwoCpus);
}

TEST(RunTlcOnAllTest, ALimitOfOneRunsOneAtATime) {
  std::vector<TraceFile> files = NamedTraces(kFourTraces);
  Overlap overlap(1);
  RunTlcOnAll(files, 1, [&overlap](const TraceFile &file) {
    overlap.Enter();
    overlap.Leave();
    return absl::StatusOr<ProgramRun>(Printed(file.name));
  });
  EXPECT_EQ(overlap.Most(), 1);
}

TEST(RunTlcOnAllTest, ARunThatCannotBeStartedLosesNoOtherTracesAnswer) {
  std::vector<TraceFile> files = NamedTraces(kThreeTraces);
  std::vector<TlcAnswer> answers =
      RunTlcOnAll(files, kThreeTraces, [](const TraceFile &file) {
        if (file.name == "t1@2") {
          return absl::StatusOr<ProgramRun>(
              absl::UnavailableError("no process left"));
        }
        return absl::StatusOr<ProgramRun>(Printed(TlcOutput(kValidDepth)));
      }).answers;
  ASSERT_EQ(answers.size(), files.size());
  EXPECT_EQ(answers[0].status, 0);
  EXPECT_EQ(answers[1].status, kTlcNotStarted);
  EXPECT_THAT(answers[1].output, HasSubstr("no process left"));
  EXPECT_EQ(answers[2].status, 0);
  TraceTally tally = MakeTally("", "");
  std::string said = TallyTlcAnswers(files, answers, tally);
  EXPECT_THAT(said, HasSubstr("valid: t0@2"));
  EXPECT_THAT(said, HasSubstr("valid: t2@2"));
  EXPECT_THAT(said, HasSubstr("ERROR: TLC failed on t1@2 (exit status 127)"));
  EXPECT_THAT(said, HasSubstr("no process left"));
  std::string verdict;
  EXPECT_FALSE(tally.Passed(0, &verdict));
}

// What each way a JVM can end says of its trace: an error of that trace, by
// name, never a valid one, though it printed a valid trace's verdict.
struct JvmEnd {
  std::string what;
  int wait_status;
  std::string output;
  int shell_status;
};

TEST(TallyTlcAnswersTest, ABadEndOfAJvmIsAnErrorOfItsTraceNeverAValidOne) {
  std::vector<JvmEnd> ends = {
      JvmEnd{.what = "dies by a signal",
             .wait_status = kSigkillStatus,
             .output = "",
             .shell_status = kSigkillShellStatus},
      JvmEnd{.what = "dies by a signal after a valid verdict",
             .wait_status = kSigabrtStatus,
             .output = TlcOutput(kValidDepth),
             .shell_status = kSigabrtShellStatus},
      JvmEnd{.what = "exits non-zero",
             .wait_status = kExitedWith3,
             .output = "Error: boom\n",
             .shell_status = kExitedStatus},
      JvmEnd{.what = "exits non-zero after a valid verdict",
             .wait_status = kExitedWith3,
             .output = TlcOutput(kValidDepth),
             .shell_status = kExitedStatus},
      JvmEnd{.what = "prints nothing and exits 0",
             .wait_status = 0,
             .output = "",
             .shell_status = 0},
      JvmEnd{.what = "prints only a start-up line and exits 0",
             .wait_status = 0,
             .output = "Loading TLC\n",
             .shell_status = 0},
  };
  for (const JvmEnd &end : ends) {
    std::vector<TraceFile> files = NamedTraces(kTwoCpus);
    std::vector<TlcAnswer> answers =
        RunTlcOnAll(files, kTwoCpus, [&end](const TraceFile &file) {
          return absl::StatusOr<ProgramRun>(
              file.name == "t0@2" ? ProgramRun{.wait_status = end.wait_status,
                                               .output = end.output}
                                  : Printed(TlcOutput(kValidDepth)));
        }).answers;
    TraceTally tally = MakeTally("", "");
    std::string said = TallyTlcAnswers(files, answers, tally);
    EXPECT_THAT(
        said,
        AllOf(HasSubstr(absl::StrCat("ERROR: TLC failed on t0@2 (exit status ",
                                     end.shell_status, ")")),
              Not(HasSubstr("valid: t0@2")), HasSubstr("valid: t1@2")))
        << end.what;
    std::string verdict;
    EXPECT_FALSE(tally.Passed(0, &verdict)) << end.what;
  }
}

TEST(TallyTlcAnswersTest, TheVerdictsComeInTheOrderOfTheFiles) {
  std::vector<TraceFile> files = NamedTraces(kThreeTraces);
  std::vector<TlcAnswer> answers =
      RunTlcOnAll(files, kThreeTraces, [](const TraceFile &) {
        return absl::StatusOr<ProgramRun>(Printed(TlcOutput(kValidDepth)));
      }).answers;
  TraceTally tally = MakeTally("", "");
  std::string said = TallyTlcAnswers(files, answers, tally);
  EXPECT_LT(said.find("valid: t0@2"), said.find("valid: t1@2"));
  EXPECT_LT(said.find("valid: t1@2"), said.find("valid: t2@2"));
}

}  // namespace
}  // namespace dcfs
