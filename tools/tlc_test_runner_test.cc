// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Tests of a tlc_test (third_party/tlaplus/tlc.bzl): the program of its action
// (third_party/tlaplus/run/TlcRun.java) with a program that stands in for TLC
// (tools/testonly/fake_java_main.cc), so that the test controls what "TLC"
// does; the verdict on what TLC printed and exited with
// (tools/tlc_test_runner.h); and the program that gives it
// (tools/tlc_test_main.cc).
#include "tools/tlc_test_runner.h"

#include <fcntl.h>
#include <sched.h>
#include <sys/types.h>
#include <unistd.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::EndsWith;
using ::testing::Field;
using ::testing::HasSubstr;

constexpr std::string_view kNoError =
    "Model checking completed. No error has been found.\n";
constexpr std::string_view kClean =
    "Model checking completed. No error has been found.\n"
    "9 states generated, 3 distinct states found, 0 states left on queue.\n";
constexpr std::string_view kInvariant = "Error: Invariant Inv is violated.\n";
constexpr std::string_view kDeadlock = "Error: Deadlock reached.\n";
// TLC's last line.
constexpr std::string_view kFinished =
    "Finished in 01s at (2026-12-26 18:34:23)\n";

// The options file of a test that expects no error, and `more` lines.
std::string OptionsText(std::string_view more = "") {
  return absl::StrCat("tlc_output=t.tlc_output\n", more);
}

// Matches a run that passed, or failed, and whose last line is `line`.
auto Passes(std::string_view line) {
  return absl_testing::IsOkAndHolds(
      AllOf(Field(&TlcVerdict::passed, true),
            Field(&TlcVerdict::report,
                  EndsWith(absl::StrCat("\ntlc_test: PASS: ", line, "\n")))));
}
auto Fails(std::string_view line) {
  return absl_testing::IsOkAndHolds(
      AllOf(Field(&TlcVerdict::passed, false),
            Field(&TlcVerdict::report,
                  EndsWith(absl::StrCat("\ntlc_test: FAIL: ", line, "\n")))));
}

// The verdict of the test with the options `more` on a TLC that printed
// `output` and its last line, and exited with `status`.
absl::StatusOr<TlcVerdict> Judge(std::string_view more, int status,
                                 std::string_view output,
                                 std::string_view coverage = "") {
  ASSIGN_OR_RETURN(TlcTestOptions options,
                   ParseTlcTestOptions(OptionsText(more)));
  std::string whole = absl::StrCat(output, kFinished);
  return JudgeTlc(options, {.status = status, .output = whole}, coverage);
}

TEST(ParseTlcTestOptionsTest, RefusesWhatIsNoOption) {
  EXPECT_THAT(ParseTlcTestOptions(OptionsText("colour=red\n")),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("not an option: colour=red")));
  EXPECT_THAT(ParseTlcTestOptions(OptionsText("expect_deadlock=1\n")),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("not an option: expect_deadlock=1")));
  EXPECT_THAT(ParseTlcTestOptions(OptionsText("tlc_output=other\n")),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("repeated key: tlc_output")));
  EXPECT_THAT(ParseTlcTestOptions(OptionsText("coverage=\n")),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no value: coverage=")));
  // An empty line is in every output that ends with a newline, so the test
  // would check nothing.
  EXPECT_THAT(ParseTlcTestOptions(OptionsText("expect_output=\n")),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no value: expect_output=")));
  EXPECT_THAT(ParseTlcTestOptions(OptionsText("expect_distinct_states=0\n")),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("expect_distinct_states is not a positive "
                                 "number: 0")));
  EXPECT_THAT(ParseTlcTestOptions(OptionsText("expect_distinct_states=all\n")),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("expect_distinct_states is not a positive "
                                 "number: all")));
}

TEST(ParseTlcTestOptionsTest, NeedsWhatEveryTestHas) {
  EXPECT_THAT(ParseTlcTestOptions("expect_deadlock=true\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("missing key: tlc_output")));
}

TEST(ParseTlcRunTest, ReadsTheStatusAndTheOutputBeforeIt) {
  // A model can print the action's own line.
  constexpr std::string_view kPrinted = "one\ntlc_run: exit status 0\ntwo\n";
  std::string text = absl::StrCat(kPrinted, "\ntlc_run: exit status 12\n");
  ASSERT_OK_AND_ASSIGN(TlcRun run, ParseTlcRun(text));
  EXPECT_EQ(run.status, 12);
  EXPECT_EQ(run.output, kPrinted);
}

TEST(ParseTlcRunTest, RefusesATextThatWasCutShort) {
  for (std::string_view text : {"", "one\n", "one\n\ntlc_run: exit status 1",
                                "one\n\ntlc_run: exit status 12\nmore\n"}) {
    EXPECT_THAT(ParseTlcRun(text),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("TLC's output is cut short")))
        << text;
  }
}

// TLC says that it found no error before it is done with everything else.
TEST(JudgeTlcTest, NeedsTlcsLastLine) {
  ASSERT_OK_AND_ASSIGN(TlcTestOptions options,
                       ParseTlcTestOptions(OptionsText()));
  constexpr std::string_view kWhy =
      "TLC's output has no line \"Finished in\" at its end";
  EXPECT_THAT(JudgeTlc(options, {.status = 0, .output = kClean}, ""),
              Fails(kWhy));
  std::string more = absl::StrCat(kClean, kFinished, "more\n");
  EXPECT_THAT(JudgeTlc(options, {.status = 0, .output = more}, ""),
              Fails(kWhy));
}

TEST(JudgeTlcTest, CleanRunPasses) {
  EXPECT_THAT(Judge("", 0, kClean), Passes("no error found"));
}

TEST(JudgeTlcTest, CleanRunNeedsItsStatusAndItsMessage) {
  constexpr std::string_view kWhy = "expected TLC to find no error";
  EXPECT_THAT(Judge("", 1, kClean), Fails(kWhy));
  EXPECT_THAT(Judge("", 0, "Starting...\n"), Fails(kWhy));
}

// A model may end the run itself (TLCSet("exit", TRUE)), and TLC then says
// that it found no error.
TEST(JudgeTlcTest, CleanRunLeavesNoStateUnchecked) {
  EXPECT_THAT(
      Judge("", 0,
            absl::StrCat(kNoError,
                         "9 states generated, 3 distinct states "
                         "found, 1 states left on queue.\n")),
      Fails("TLC did not check every state: its output has no line that ends "
            "in \"0 states left on queue\""));
}

TEST(JudgeTlcTest, ExpectedViolationPassesForSafetyAndLiveness) {
  constexpr std::string_view kExpect =
      "expect_violation=Invariant Inv is violated\n";
  constexpr std::string_view kFound =
      "found the expected violation: Invariant Inv is violated";
  EXPECT_THAT(Judge(kExpect, 12, kInvariant), Passes(kFound));
  EXPECT_THAT(Judge(kExpect, 13, kInvariant), Passes(kFound));
}

TEST(JudgeTlcTest, ReportStartsWithTlcsExitStatus) {
  ASSERT_OK_AND_ASSIGN(
      TlcVerdict verdict,
      Judge("expect_violation=Invariant Inv is violated\n", 12, kInvariant));
  EXPECT_EQ(verdict.report,
            "tlc_test: TLC exited with status 12\ntlc_test: PASS: found the "
            "expected violation: Invariant Inv is violated\n");
}

// Neither an error in the specification nor a deadlock is the violation the
// test names: a model that deadlocks where an invariant should fail is a bug.
TEST(JudgeTlcTest, ExpectedViolationNeedsAViolationsStatus) {
  EXPECT_THAT(
      Judge("expect_violation=Invariant Inv is violated\n", 75, kInvariant),
      Fails("expected TLC to report a violation (exit status 12 or 13), got "
            "75"));
  EXPECT_THAT(
      Judge("expect_violation=Deadlock reached\n", 11, kDeadlock),
      Fails("expected TLC to report a violation (exit status 12 or 13), got "
            "11"));
}

TEST(JudgeTlcTest, ExpectedViolationNeedsItsText) {
  EXPECT_THAT(
      Judge("expect_violation=Invariant Other is violated\n", 12, kInvariant),
      Fails("TLC reported a violation, but not the expected one: Invariant "
            "Other is violated"));
}

TEST(JudgeTlcTest, ExpectedDeadlockPasses) {
  EXPECT_THAT(Judge("expect_deadlock=true\n", 11, kDeadlock),
              Passes("found the expected deadlock"));
}

// An invariant violation (12) that also prints the deadlock's text, as a model
// that prints it in a trace would, is not a deadlock, nor is a clean run.
TEST(JudgeTlcTest, ExpectedDeadlockNeedsStatus11) {
  constexpr std::string_view kWhy =
      "expected TLC to report a deadlock (exit status 11), got ";
  EXPECT_THAT(Judge("expect_deadlock=true\n", 12, kDeadlock),
              Fails(absl::StrCat(kWhy, "12")));
  EXPECT_THAT(Judge("expect_deadlock=true\n", 0, kClean),
              Fails(absl::StrCat(kWhy, "0")));
}

TEST(JudgeTlcTest, ExpectedDeadlockNeedsItsMessage) {
  EXPECT_THAT(Judge("expect_deadlock=true\n", 11, kInvariant),
              Fails("TLC exited with status 11, but not a deadlock: no "
                    "\"Error: Deadlock reached.\" in its output"));
}

TEST(JudgeTlcTest, ExpectedOutputPassesWhenEveryLineIsPrinted) {
  EXPECT_THAT(
      Judge("expect_output=<<\"max\", \"spins\", 2>>\nexpect_output=a=b\n", 0,
            absl::StrCat("a=b\n<<\"max\", \"spins\", 2>>\n", kClean)),
      Passes("no error found"));
}

// A line is matched whole: "2>>" does not stand for "12>>", nor a line of
// TLC's trace that holds it for the line itself.
TEST(JudgeTlcTest, ExpectedOutputFailsOnAMissingLine) {
  EXPECT_THAT(Judge("expect_output=2>>\n", 0, absl::StrCat("12>>\n", kClean)),
              Fails("TLC did not print the expected line: 2>>"));
}

TEST(JudgeTlcTest, ExpectedOutputIsCheckedWithAViolation) {
  EXPECT_THAT(Judge("expect_violation=Invariant Inv is violated\n"
                    "expect_output=<<\"violated\", \"P\">>\n",
                    12, kInvariant),
              Fails("TLC did not print the expected line: <<\"violated\", "
                    "\"P\">>"));
}

// TLC's end-of-run line.
std::string Final(std::string_view generated, std::string_view distinct) {
  return absl::StrCat(generated, " states generated, ", distinct,
                      " distinct states found, 0 states left on queue.\n",
                      kNoError);
}

// A progress line with a queue left is not the final one, and the generated
// count does not matter.
TEST(JudgeTlcTest, ExpectedDistinctStatesPass) {
  constexpr std::string_view kProgress =
      "1 states generated, 7 distinct states found, 3 states left on queue.\n";
  for (std::string_view generated : {"9000", "12345"}) {
    EXPECT_THAT(Judge("expect_distinct_states=42\n", 0,
                      absl::StrCat(kProgress, Final(generated, "42"))),
                Passes("no error found"));
  }
}

TEST(JudgeTlcTest, OtherDistinctStatesFailSayingBothNumbers) {
  EXPECT_THAT(Judge("expect_distinct_states=42\n", 0, Final("9000", "41")),
              Fails("expected 42 distinct states, TLC found 41"));
}

// TLC may print such a line before the last, and a trace may quote one.
TEST(JudgeTlcTest, DistinctStatesAreThoseOfTheLastFinalLine) {
  EXPECT_THAT(Judge("expect_distinct_states=42\n", 0,
                    absl::StrCat(Final("5", "7"), Final("9000", "42"),
                                 "/\\ x = ", Final("5", "8"))),
              Passes("no error found"));
}

TEST(JudgeTlcTest, ExpectedDistinctStatesNeedAFinalLine) {
  EXPECT_THAT(
      Judge("expect_distinct_states=42\n", 0,
            absl::StrCat("9 states generated, 42 distinct states found, "
                         "3 states left on queue.\n",
                         kNoError)),
      Fails("expected 42 distinct states, TLC found none"));
}

// Two coverage blocks, as -coverage prints them: only the last one counts.
constexpr std::string_view kCoverage =
    "The coverage statistics at 2026-12-26 01:00:00\n"
    "<Init line 5, col 1 to line 7, col 9 of module m>: 1:1\n"
    "<Gone line 9, col 1 to line 9, col 9 of module m>: 4:8\n"
    "The coverage statistics at 2026-12-26 01:01:00\n"
    "<Init line 5, col 1 to line 7, col 9 of module m>: 1:1\n"
    "<Step line 8, col 1 to line 8, col 9 of module m>: 3:12\n"
    "  line 8, col 1 to line 8, col 9 of module m: 12\n"
    "<Never line 9, col 1 to line 9, col 9 of module m>: 0:0\n";

absl::StatusOr<TlcVerdict> JudgeCoverage(std::string_view report) {
  return Judge("coverage=report.txt\n", 0, absl::StrCat(kCoverage, kClean),
               report);
}

TEST(JudgeTlcTest, CoveragePassesWhenEveryTakenActionIsTaken) {
  absl::StatusOr<TlcVerdict> verdict =
      JudgeCoverage("# Taken before.\n\nInit 1\nStep 7\nNever 0\nGone 0\n");
  ASSERT_THAT(verdict, Passes("no error found"));
  EXPECT_THAT(verdict->report,
              HasSubstr("tlc_test: coverage (action, states generated):\n"
                        "  Init 1\n  Never 0\n  Step 12\ntlc_test: PASS"));
}

TEST(JudgeTlcTest, CoverageFailsWhenATakenActionIsNotTaken) {
  EXPECT_THAT(JudgeCoverage("Init 1\nNever 2\nGone 3\n"),
              Fails("actions the committed coverage report has taken are taken "
                    "by no step now: Gone Never"));
}

TEST(JudgeTlcTest, CoverageFailsWhenTlcPrintsNone) {
  EXPECT_THAT(Judge("coverage=report.txt\n", 0, kClean, "Init 1\n"),
              Fails("actions the committed coverage report has taken are taken "
                    "by no step now: Init"));
}

TEST(JudgeTlcTest, CoverageReportThatCannotBeReadIsAnError) {
  EXPECT_THAT(JudgeCoverage("Init\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("not a line of a coverage report: Init")));
  EXPECT_THAT(JudgeCoverage("Init many\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no count of states: Init many")));
  EXPECT_THAT(Judge("coverage=report.txt\n", 0,
                    "The coverage statistics at 2026-12-26 01:00:00\n"
                    "<Init line 5, col 1 to line 7, col 9 of module m>: "
                    "1:99999999999999999999\n",
                    "Init 1\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no count of states: <Init line 5")));
  EXPECT_THAT(JudgeCoverage("Gone 5\nGone 0\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("two lines for Gone")));
}

// ---- The program that judges ------------------------------------------------

using Environment = std::vector<std::pair<std::string, std::string>>;

// Runs the program in a directory laid out as a tlc_test's runfiles are.
class TlcTestProgramTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(root_, ScriptNewDirectory("runfiles"));
    ASSERT_THAT(ScriptWriteFile(Path("t.tlc_output"),
                                absl::StrCat(kClean, kFinished,
                                             "\ntlc_run: exit status 0\n")),
                IsOk());
  }

  std::string Path(std::string_view name) const {
    return absl::StrCat(root_, "/", name);
  }

  absl::StatusOr<ScriptOutcome> Run(std::string_view options,
                                    const Environment &environment = {
                                        {"DCFS_TLC_TEST_OPTIONS",
                                         "t.options"}}) {
    RETURN_IF_ERROR(ScriptWriteFile(Path("t.options"), options));
    return RunScript(ScriptPathFromEnv("TLC_TEST_TOOL"), {},
                     {.directory = root_, .environment = environment});
  }

  std::string root_;
};

TEST_F(TlcTestProgramTest, PrintsWhatTlcPrintedAndThenTheVerdict) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Run(OptionsText()));
  EXPECT_EQ(run.exit_code, 0) << run.output;
  EXPECT_EQ(run.output, absl::StrCat(kClean, kFinished,
                                     "\ntlc_test: TLC exited with status 0\n"
                                     "tlc_test: PASS: no error found\n"));
}

TEST_F(TlcTestProgramTest, FailsWithTheReason) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run,
                       Run(OptionsText("expect_deadlock=true\n")));
  EXPECT_EQ(run.exit_code, 1) << run.output;
  EXPECT_THAT(run.output,
              EndsWith("tlc_test: FAIL: expected TLC to report a deadlock "
                       "(exit status 11), got 0\n"));
}

TEST_F(TlcTestProgramTest, ReadsTheCommittedCoverageReport) {
  ASSERT_THAT(ScriptWriteFile(Path("report.txt"), "Step 1\n"), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run,
                       Run(OptionsText("coverage=report.txt\n")));
  EXPECT_EQ(run.exit_code, 1) << run.output;
  EXPECT_THAT(run.output, EndsWith("are taken by no step now: Step\n"));
}

constexpr int kNoVerdict = 2;

TEST_F(TlcTestProgramTest, SaysWhyItHasNoRunToJudge) {
  ASSERT_THAT(ScriptWriteFile(Path("cut.tlc_output"), kClean), IsOk());
  struct Case {
    std::string options;
    Environment environment = {{"DCFS_TLC_TEST_OPTIONS", "t.options"}};
    std::string_view why;
  };
  for (const Case &broken : std::vector<Case>{
           {.options = "expect_deadlock=true\n",
            .why = "missing key: tlc_output"},
           {.options = "tlc_output=gone.tlc_output\n",
            .why = "gone.tlc_output"},
           {.options = "tlc_output=cut.tlc_output\n", .why = "is cut short"},
           {.options = OptionsText("coverage=gone.txt\n"), .why = "gone.txt"},
           {.options = OptionsText(),
            .environment = {{"DCFS_TLC_TEST_OPTIONS", ""}},
            .why = "DCFS_TLC_TEST_OPTIONS is not set"},
           {.options = OptionsText(),
            .environment = {{"DCFS_TLC_TEST_OPTIONS", "gone.options"}},
            .why = "gone.options"},
       }) {
    ASSERT_OK_AND_ASSIGN(ScriptOutcome run,
                         Run(broken.options, broken.environment));
    EXPECT_EQ(run.exit_code, kNoVerdict);
    EXPECT_THAT(run.output, HasSubstr(broken.why));
  }
}

// Becomes the program, with a standard output that takes nothing. Returns only
// on failure.
absl::Status ExecWithAFullOutput(const std::string &root) {
  std::vector<std::string> argv = {ScriptPathFromEnv("TLC_TEST_TOOL")};
  // The coverage build's name for the file of the program's record.
  std::vector<std::string> variables = {
      absl::StrCat("LLVM_PROFILE_FILE=", ScriptEnv("LLVM_PROFILE_FILE")),
      "DCFS_TLC_TEST_OPTIONS=t.options"};
  ASSIGN_OR_RETURN(FileDescriptor full, syscalls::open("/dev/full", O_WRONLY));
  RETURN_IF_ERROR(syscalls::dup2(full, STDOUT_FILENO));
  RETURN_IF_ERROR(syscalls::chdir(root));
  return syscalls::execve(argv.front(), argv, variables);
}

// A log without TLC's output is no record of a pass.
TEST_F(TlcTestProgramTest, HasNoVerdictWhenItCannotPrint) {
  ASSERT_THAT(ScriptWriteFile(Path("t.options"), OptionsText()), IsOk());
  // gtest's EXPECT_EXIT expands to an unbraced if.
  // NOLINTNEXTLINE(readability-inconsistent-ifelse-braces)
  EXPECT_EXIT(LOG(ERROR) << ExecWithAFullOutput(root_),
              testing::ExitedWithCode(kNoVerdict), "cannot print TLC's output");
}

// ---- The program of the action ----------------------------------------------

// Runs TlcRun with fake_java for the program it starts.
class TlcRunTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(root_, ScriptNewDirectory("execroot"));
    ASSERT_THAT(ScriptWriteFile(Path("m.tla"), "\n"), IsOk());
    ASSERT_THAT(ScriptWriteFile(Path("lib/x.tla"), "\n"), IsOk());
  }

  std::string Path(std::string_view name) const {
    return absl::StrCat(root_, "/", name);
  }

  // No test's TLC takes `seconds`, but the one that must be stopped.
  absl::StatusOr<ScriptOutcome> Run(const Environment &environment = {},
                                    std::string_view seconds = "3600") {
    return RunScript(
        ScriptPathFromEnv("TLC_RUN_TOOL"),
        {"--output=out", "--workers=16", absl::StrCat("--seconds=", seconds),
         "--input=m.tla", "--input=lib/x.tla", "--",
         ScriptPathFromEnv("FAKE_JAVA"), "-workers", "{workers}", "-n{workers}",
         "{root}/tla.jar", "{tmp}"},
        {.directory = root_, .environment = environment});
  }

  std::string root_;
};

TEST_F(TlcRunTest, RunsTlcOnCopiesAndRecordsItsOutputAndStatus) {
  // What an earlier run left is gone.
  ASSERT_THAT(ScriptWriteFile(Path("out.scratch/tlc/old/left.tla"), ""),
              IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run,
                       Run({{"FAKE_JAVA_OUTPUT", "printed"},
                            {"FAKE_JAVA_ERROR", "said on stderr\n"},
                            {"FAKE_JAVA_STATUS", "12"},
                            {"TMPDIR", root_}}));
  EXPECT_EQ(run.exit_code, 0) << run.output;
  // Bazel shows what a successful action prints.
  EXPECT_EQ(run.output, "");
  ASSERT_OK_AND_ASSIGN(std::string recorded, ReadFileToString(Path("out")));
  std::string scratch = Path("out.scratch");
  EXPECT_THAT(
      recorded,
      AllOf(HasSubstr(absl::StrCat(" ", root_, "/tla.jar ", scratch, "/tmp\n")),
            EndsWith(absl::StrCat("\nTMPDIR: ", scratch,
                                  "/tmp\nFILES: m.tla x.tla\nprinted\n"
                                  "said on stderr\n"
                                  "\ntlc_run: exit status 12\n"))));
  EXPECT_THAT(ReadFileToString(absl::StrCat(scratch, "/tlc/m.tla")),
              StatusIs(absl::StatusCode::kNotFound));
}

// A TLC that is killed, or that had no memory or disk (255, among other
// errors), has said nothing about the model: Bazel must not keep it for the
// next run.
TEST_F(TlcRunTest, FailsWhenTlcDidNotEndByItself) {
  struct Case {
    Environment environment;
    std::string_view status;
  };
  for (const Case &ended : std::vector<Case>{
           {.environment = {{"FAKE_JAVA_SIGNAL", "9"}}, .status = "137"},
           {.environment = {{"FAKE_JAVA_STATUS", "153"}}, .status = "153"},
           {.environment = {{"FAKE_JAVA_STATUS", "255"}}, .status = "255"},
           {.environment = {{"FAKE_JAVA_STATUS", "1"}}, .status = "1"},
       }) {
    Environment environment = ended.environment;
    environment.emplace_back("FAKE_JAVA_OUTPUT", "Progress(7)");
    ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Run(environment));
    EXPECT_EQ(run.exit_code, 1);
    EXPECT_THAT(run.output,
                AllOf(HasSubstr("Progress(7)"),
                      EndsWith(absl::StrCat("tlc_run: TLC did not end by "
                                            "itself: exit status ",
                                            ended.status, "\n"))));
    ASSERT_OK_AND_ASSIGN(std::string recorded, ReadFileToString(Path("out")));
    EXPECT_THAT(ParseTlcRun(recorded),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
}

// Bazel stops no action, so a model that has grown would hold up a build for
// good. The FIFO is never written to: TLC can end only by being stopped.
TEST_F(TlcRunTest, StopsATlcThatTakesTooLong) {
  std::string fifo = Path("never");
  // chosen: rw-------, for this user alone.
  constexpr mode_t kMode = 0600;
  // S_IFIFO: its last definition is in a header that others here include.
  // NOLINTNEXTLINE(misc-include-cleaner)
  ASSERT_THAT(BackingMknodat(DirFd::kCwd, fifo, S_IFIFO | kMode, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run,
                       Run({{"FAKE_JAVA_WAITS", fifo}}, "1"));
  EXPECT_EQ(run.exit_code, 1);
  EXPECT_THAT(run.output, EndsWith("tlc_run: TLC did not end by itself within "
                                   "1 s: exit status 137\n"));
}

// Restricts the calling thread, and what it starts, to one of its CPUs.
absl::Status KeepOneCpu() {
  // The array of 64-bit words sched_setaffinity(2) documents (CPU_SET is an
  // unsafe buffer access, which the build refuses).
  using Words = std::array<uint64_t, sizeof(cpu_set_t) / sizeof(uint64_t)>;
  ASSIGN_OR_RETURN(cpu_set_t mask, syscalls::sched_getaffinity(0));
  auto allowed = std::bit_cast<Words>(mask);
  Words one = {};
  for (size_t i = 0; i < allowed.size(); ++i) {
    if (allowed.at(i) == 0) continue;
    one.at(i) = uint64_t{1} << std::countr_zero(allowed.at(i));
    break;
  }
  return syscalls::sched_setaffinity(0, std::bit_cast<cpu_set_t>(one));
}

// A long check asks for more workers than a CI runner has CPUs.
TEST_F(TlcRunTest, HasNoMoreWorkersThanCpus) {
  // The program inherits this thread's affinity, which the other tests need
  // back.
  ASSERT_OK_AND_ASSIGN(cpu_set_t before, syscalls::sched_getaffinity(0));
  ASSERT_THAT(KeepOneCpu(), IsOk());
  absl::StatusOr<ScriptOutcome> run = Run();
  EXPECT_THAT(syscalls::sched_setaffinity(0, before), IsOk());
  ASSERT_THAT(run, IsOk());
  ASSERT_OK_AND_ASSIGN(std::string recorded, ReadFileToString(Path("out")));
  EXPECT_THAT(recorded, HasSubstr("ARGS: -workers 1 -n1 "));
}

}  // namespace
}  // namespace dcfs
