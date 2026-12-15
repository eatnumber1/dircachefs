// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The totals of the crash states sqlite_durability.sh judges in several
// workers at once (judge_summary.h): the totals of the states divided among
// workers' results files are the totals of the same states in one file, in
// whatever way they are divided and in whatever order.
#include "test/qemu/judge_summary.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::testonly {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;

// A results line, tab-separated, as the guest writes it. The fingerprint, the
// entries and the detail are fixed text.
std::string Line(int64_t sequence, const std::string &name,
                 const std::string &outcome, const std::string &best,
                 const std::string &first, int64_t bound, int64_t acked,
                 int64_t upper, int in_script, const std::string &info = "-") {
  return absl::StrCat(sequence, "\t", name, "\t", outcome, "\t", best, "\t",
                      first, "\t", bound, "\t", acked, "\t", upper, "\t",
                      in_script, "\tfp1\t", info, "\t94 97:0-8\twhy it failed");
}

std::string Wal(int64_t beyond, int64_t gap) {
  return absl::StrCat("frames=9 commits=2 beyond=", beyond, " aftergap=", gap);
}

StateResult Parsed(const std::string &line) {
  absl::StatusOr<StateResult> result = ParseStateResult(line);
  EXPECT_TRUE(result.ok()) << result.status() << " for " << line;
  return result.ok() ? *result : StateResult();
}

std::vector<StateResult> Canned() {
  return {
      Parsed(Line(100000, "prefix-93", "ok", "0", "0", 0, 0, 32, 1)),
      Parsed(Line(100001, "state-93-fua-1", "ok", "17", "17", 0, 17, 32, 1,
                  Wal(3, 0))),
      Parsed(Line(100002, "state-93-tear-2", "ok", "7", "5", 0, 17, 32, 1,
                  Wal(2, 2))),
      Parsed(Line(200001, "state-102-subset-1", "ok", "31", "31", 17, 31, 40, 1,
                  Wal(1, 1))),
      Parsed(
          Line(200002, "state-102-subset-2", "ok", "20", "20", 17, 31, 40, 1)),
      Parsed(Line(300001, "state-110-lose1-1", "ok", "40", "40", 31, 33, 60, 0,
                  Wal(4, 1))),
      Parsed(
          Line(300002, "state-110-lose1-2", "none", "-", "-", 31, 33, 60, 0)),
      Parsed(
          Line(300003, "state-110-lose1-3", "lost", "20", "20", 31, 33, 60, 0)),
      Parsed(Line(300004, "state-110-lose1-4", "nomount", "-", "-", 31, 33, 60,
                  0)),
      // Its WAL (it opens as no database, so the reach counts leave it out).
      Parsed(Line(300005, "state-110-lose1-5", "noopen", "-", "-", 31, 33, 60,
                  1, Wal(1, 1))),
      // Past the crash point: its first commit, 50, is above the upper, 45.
      Parsed(
          Line(300006, "state-110-lose1-6", "ok", "50", "50", 31, 33, 45, 0)),
      Parsed(
          Line(300007, "state-110-lose1-7", "error", "-", "-", 31, 33, 60, 0)),
      // Not past the crash point: its first commit, 40, is below the upper,
      // 45, though its last, 50, is above it.
      Parsed(
          Line(300008, "state-110-lose1-8", "ok", "50", "40", 31, 33, 45, 0)),
      Parsed(Line(99999999, "full-log", "ok", "150", "150", 107, 107, 150, 0)),
  };
}

// The totals of states that the replay took as many of as it has.
JudgeSummary Totals(const std::vector<StateResult> &states) {
  return Summarize(states, static_cast<int64_t>(states.size()), 0);
}

// The same states in `workers` files: state i in file i % workers, each file
// in the order its worker wrote it, then the files in the given order.
std::vector<StateResult> Divided(const std::vector<StateResult> &states,
                                 int workers, bool reversed) {
  std::vector<std::vector<StateResult>> files(workers);
  for (size_t i = 0; i < states.size(); ++i) {
    files[i % workers].push_back(states[i]);
  }
  if (reversed) std::reverse(files.begin(), files.end());
  std::vector<StateResult> all;
  for (const std::vector<StateResult> &file : files) {
    all.insert(all.end(), file.begin(), file.end());
  }
  return all;
}

TEST(JudgeSummaryTest, CountsWhatTheGuestsOneWorkerCountedByHand) {
  JudgeSummary summary = Totals(Canned());
  EXPECT_EQ(summary.states, 14);
  // none, lost, nomount, noopen, and a state past the crash point.
  EXPECT_EQ(summary.violations, 5);
  // Recovered below the last commit of a completed operation: state-93-tear-2
  // (7 < 17) and state-102-subset-2 (20 < 31).
  EXPECT_EQ(summary.lost_acked, 2);
  EXPECT_EQ(summary.min_margin, "0");
  EXPECT_EQ(summary.reach_beyond, 4);
  EXPECT_EQ(summary.reach_gap, 3);
  EXPECT_EQ(summary.reach_gap_script, 2);
  EXPECT_EQ(summary.full_log, "150");
}

TEST(JudgeSummaryTest, TheExampleIsTheFirstInScriptStateWithAGapBySequence) {
  EXPECT_EQ(Totals(Canned()).reach_example,
            "state-93-tear-2: recovered commit 7 (frames=9 commits=2 beyond=2 "
            "aftergap=2); entries: 94 97:0-8");
}

TEST(JudgeSummaryTest, EachViolationIsAFailLineInSequenceOrder) {
  std::vector<StateResult> states = Canned();
  std::reverse(states.begin(), states.end());
  EXPECT_THAT(
      FailureLines(states),
      ElementsAre(
          "TEST state-110-lose1-2 FAIL (the recovered database (fp1; -) is "
          "the state after no commit: a commit survived an earlier lost one; "
          "entries: 94 97:0-8)",
          "TEST state-110-lose1-3 FAIL (an acknowledged synced commit was "
          "lost: recovered the state after commit 20, the bound is 31; "
          "entries: 94 97:0-8)",
          "TEST state-110-lose1-4 FAIL (the crash state does not mount: why "
          "it failed; entries: 94 97:0-8)",
          "TEST state-110-lose1-5 FAIL (the database does not open as a "
          "database: why it failed; entries: 94 97:0-8)",
          "TEST state-110-lose1-6 FAIL (recovered the state after commit 50 "
          "(or a later one alike), past the last the crash point allows "
          "(45): a replay bug; entries: 94 97:0-8)"));
}

TEST(JudgeSummaryTest, TheTotalsAreTheSameInAnyDivisionOfTheStates) {
  const std::vector<StateResult> one = Canned();
  const JudgeSummary expected = Totals(one);
  for (int workers : {1, 2, 3, 5, 13}) {
    for (bool reversed : {false, true}) {
      SCOPED_TRACE(absl::StrCat(workers, " workers, reversed: ", reversed));
      JudgeSummary divided = Totals(Divided(one, workers, reversed));
      EXPECT_EQ(ShellAssignments(divided), ShellAssignments(expected));
      EXPECT_EQ(SummaryLines(divided), SummaryLines(expected));
    }
  }
}

TEST(JudgeSummaryTest, TheHistogramCountsStatesPerRecoveredCommit) {
  EXPECT_THAT(
      SummaryLines(Totals(Canned())),
      ElementsAre(
          "SQLITE-DURABILITY recovered (commit: states): none:1 0:1 7:1 "
          "17:1 20:2 31:1 40:1 50:2 150:1",
          HasSubstr("SQLITE-DURABILITY reach: 4 states with this "
                    "generation's frames past the recovered ones, 3 with one "
                    "after a frame that did not land, 2 of them in the "
                    "script's epochs"),
          HasSubstr("SQLITE-DURABILITY reach example: state-93-tear-2: "
                    "recovered commit 7")));
}

// The old shell merged "no state" with commit 0 in the distinct count.
TEST(JudgeSummaryTest, NoStateAndCommitZeroAreTwoRecoveredStates) {
  EXPECT_EQ(Totals(Canned()).recovered.size(), 9);
  EXPECT_THAT(ShellAssignments(Totals(Canned())), HasSubstr("DISTINCT=9\n"));
}

TEST(JudgeSummaryTest, AFullLogThatWasNotJudgedHasNoRecoveredCommit) {
  for (const char *outcome : {"nomount", "noopen", "error"}) {
    SCOPED_TRACE(outcome);
    EXPECT_EQ(
        Totals({Parsed(Line(1, "full-log", outcome, "-", "-", 0, 0, 0, 0))})
            .full_log,
        "");
  }
  EXPECT_EQ(Totals({Parsed(Line(1, "full-log", "none", "-", "-", 0, 0, 0, 0))})
                .full_log,
            "none");
}

TEST(JudgeSummaryTest, ACountOfStatesThatIsNotTheReplaysIsAViolation) {
  const std::vector<StateResult> states = Canned();
  EXPECT_EQ(Summarize(states, 14, 0).violations, 5);
  EXPECT_EQ(Summarize(states, 15, 0).violations, 6);
  EXPECT_EQ(Summarize(states, 13, 0).violations, 6);
}

TEST(JudgeSummaryTest, ALineThatDidNotParseIsAViolation) {
  EXPECT_EQ(Summarize(Canned(), 14, 2).violations, 7);
}

TEST(JudgeSummaryTest, ShellAssignmentsQuoteTheTextAValueHolds) {
  std::vector<StateResult> states = {
      Parsed(Line(1, "it's", "none", "-", "-", 0, 0, 5, 1, Wal(1, 1))),
  };
  EXPECT_EQ(ShellAssignments(Summarize(states, 1, 0)),
            "STATES=1\nVIOLATIONS=1\nLOST_ACKED=0\nDISTINCT=1\nMIN_MARGIN=''\n"
            "REACH_BEYOND=1\nREACH_GAP=1\nREACH_GAP_SCRIPT=1\n"
            "REACH_EXAMPLE='it'\\''s: recovered commit none (frames=9 "
            "commits=2 beyond=1 aftergap=1); entries: 94 97:0-8'\n"
            "FULL=''\n");
}

TEST(JudgeSummaryTest, NoStatesHasNoFullLogAndNoMargin) {
  JudgeSummary summary = Totals({});
  EXPECT_EQ(summary.states, 0);
  EXPECT_EQ(summary.full_log, "");
  EXPECT_EQ(summary.min_margin, "");
}

TEST(JudgeSummaryTest, ALineThatIsNotAResultIsRefused) {
  EXPECT_THAT(ParseStateResult("1\tname\tok").status().message(),
              HasSubstr("13 fields"));
  EXPECT_THAT(ParseStateResult(Line(1, "n", "maybe", "-", "-", 0, 0, 0, 0))
                  .status()
                  .message(),
              HasSubstr("unknown outcome 'maybe'"));
  EXPECT_THAT(ParseStateResult(Line(1, "n", "ok", "x", "-", 0, 0, 0, 0))
                  .status()
                  .message(),
              HasSubstr("best is not a number"));
}

// The program, on files.
class RunTest : public ::testing::Test {
 protected:
  std::string File(const std::string &name,
                   const std::vector<std::string> &lines) {
    std::string path = absl::StrCat(::testing::TempDir(), "/", name);
    EXPECT_THAT(testonly::WriteStringToFile(
                    path, absl::StrCat(absl::StrJoin(lines, "\n"),
                                       lines.empty() ? "" : "\n")),
                ::absl_testing::IsOk());
    return path;
  }
  int Run(const std::vector<std::string> &args) {
    out_.str("");
    err_.str("");
    return RunJudgeSummary(args, out_, err_);
  }
  std::ostringstream out_;
  std::ostringstream err_;
};

TEST_F(RunTest, FailuresPrintsTheViolationsBeforeAndAfterABadLine) {
  std::string results = File(
      "failures.results",
      {Line(2, "state-1", "lost", "20", "20", 31, 33, 60, 0), "not a result",
       Line(3, "state-2", "nomount", "-", "-", 31, 33, 60, 0)});
  EXPECT_EQ(Run({"failures", results}), 0) << err_.str();
  EXPECT_THAT(out_.str(),
              AllOf(HasSubstr("TEST state-1 FAIL (an acknowledged synced"),
                    HasSubstr("TEST state-2 FAIL (the crash state does not "
                              "mount"),
                    HasSubstr("TEST judge-results FAIL (")));
}

// A worker writes one line per state: an empty line is a damaged file,
// counted like any line that does not parse.
TEST_F(RunTest, AnEmptyLineIsABadLine) {
  std::string results =
      File("empty.results", {Line(1, "state-1", "ok", "5", "5", 0, 0, 9, 0), "",
                             Line(2, "state-2", "ok", "6", "6", 0, 0, 9, 0)});
  EXPECT_EQ(Run({"failures", results}), 0) << err_.str();
  EXPECT_THAT(out_.str(), HasSubstr("TEST judge-results FAIL"));
}

// A file of one empty line is damaged too; only an empty file has no states.
TEST_F(RunTest, AFileOfOneEmptyLineIsABadLine) {
  EXPECT_EQ(Run({"failures", File("newline.results", {""})}), 0) << err_.str();
  EXPECT_THAT(out_.str(), HasSubstr("TEST judge-results FAIL"));
  out_.str("");
  EXPECT_EQ(Run({"failures", File("nothing.results", {})}), 0) << err_.str();
  EXPECT_THAT(out_.str(), testing::Not(HasSubstr("FAIL")));
}

TEST_F(RunTest, TotalsWritesTheVariablesAndPrintsTheCountMismatch) {
  std::string results =
      File("totals.results", {Line(1, "state-1", "ok", "5", "5", 0, 0, 9, 0),
                              Line(2, "state-2", "ok", "6", "6", 0, 0, 9, 0)});
  std::string variables = absl::StrCat(::testing::TempDir(), "/totals.vars");
  EXPECT_EQ(Run({"totals", variables, "3", results}), 0) << err_.str();
  EXPECT_THAT(out_.str(), HasSubstr("TEST judge-states FAIL (judged 2 states, "
                                    "the replay took 3)"));
  EXPECT_THAT(testonly::ReadFileToString(variables),
              ::absl_testing::IsOkAndHolds(
                  AllOf(HasSubstr("STATES=2\n"), HasSubstr("VIOLATIONS=1\n"))));
}

TEST_F(RunTest, TotalsPrintsTheFailOfTheModelCheckWhenAStateViolatesIt) {
  std::string variables = absl::StrCat(::testing::TempDir(), "/model.vars");
  std::string bad =
      File("model_bad.results",
           {Line(1, "state-1", "lost", "20", "20", 31, 33, 60, 0)});
  EXPECT_EQ(Run({"totals", variables, "1", bad}), 0) << err_.str();
  EXPECT_THAT(out_.str(),
              HasSubstr("TEST crash-states-allowed-by-the-model FAIL (1 "
                        "violations, listed above)"));
  std::string good = File("model_good.results",
                          {Line(1, "state-1", "ok", "5", "5", 0, 0, 9, 0)});
  EXPECT_EQ(Run({"totals", variables, "1", good}), 0) << err_.str();
  EXPECT_THAT(out_.str(), testing::Not(HasSubstr("FAIL")));
}

TEST_F(RunTest, AFileThatCannotBeReadIsRefused) {
  EXPECT_EQ(Run({"failures", absl::StrCat(::testing::TempDir(), "/nope")}), 1);
  EXPECT_THAT(err_.str(), HasSubstr("cannot read"));
  EXPECT_EQ(Run({"totals", absl::StrCat(::testing::TempDir(), "/v"), "0",
                 absl::StrCat(::testing::TempDir(), "/nope")}),
            1);
  EXPECT_THAT(err_.str(), HasSubstr("cannot read"));
}

TEST_F(RunTest, VariablesThatCannotBeWrittenAreRefused) {
  std::string results = File("write.results", {});
  EXPECT_EQ(Run({"totals", absl::StrCat(::testing::TempDir(), "/no/dir/v"), "0",
                 results}),
            1);
  EXPECT_THAT(err_.str(), HasSubstr("cannot write"));
}

TEST_F(RunTest, ArgumentsThatAreNoCommandAreRefused) {
  EXPECT_EQ(Run({}), 1);
  EXPECT_EQ(Run({"totals", "v", "x", "r"}), 1);
  EXPECT_EQ(Run({"totals", "v", "1"}), 1);
  EXPECT_THAT(err_.str(), HasSubstr("usage"));
}

}  // namespace
}  // namespace dcfs::testonly
