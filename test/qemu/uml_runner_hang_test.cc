// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// uml_runner's limit and the dump of a hung guest, with a fake kernel
// (fake_uml_console.cc): a guest still running at its limit is HANG-SUSPECTED
// from then on, is asked for its dump and killed, and passes only if a hang
// was expected and the dump is whole; one that ends before its limit is judged
// as it would be with no limit. The order decides: nothing is asked before
// the limit, and the runner waits for the end line, not for a time.
#include <sys/wait.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/spawn.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ContainsRegex;
using ::testing::HasSubstr;
using ::testing::Not;

// The runner's limit counts from its own start, so it is far above what the
// start (the initrd, the fake's exec and bind) can take: 10 s, and 21 s, the
// least --expect-hang takes. A start slower than that is the margin of these
// tests; the order of the events decides all else.
constexpr std::string_view kShortLimit = "10";
constexpr std::string_view kExpectHangLimit = "21";

class UmlRunnerHangTest : public testing::Test {
 protected:
  void SetUp() override {
    absl::StatusOr<std::string> work =
        MakeTempDirectory(TestEnvironmentValue("TEST_TMPDIR"), "hang");
    ASSERT_TRUE(work.ok()) << work.status();
    work_ = *work;
    for (std::string_view file : {"initramfs", "init", "wrapper", "needs",
                                  "provides", "provides_ext", "mke2fs.conf"}) {
      ASSERT_TRUE(WriteStringToFile(Path(file), "").ok()) << file;
    }
  }

  void TearDown() override { RemoveAll(work_); }

  struct Outcome {
    int exit_code = -1;
    std::string output;
  };

  static std::string Absolute(const std::string &path) {
    if (path.starts_with('/')) return path;
    absl::StatusOr<std::string> here = syscalls::getcwd();
    EXPECT_TRUE(here.ok()) << here.status();
    return absl::StrCat(here.ok() ? *here : ".", "/", path);
  }

  // Runs uml_runner with the fake kernel and `flags`; with `finishes` the
  // kernel ends as a passing guest after its dump.
  Outcome Run(
      std::vector<std::string> flags, bool finishes = false,
      std::vector<std::pair<std::string, std::string>> more_environment = {}) {
    std::string fake = Absolute(TestEnvironmentValue("FAKE_QEMU"));
    std::string kernel = Absolute(TestEnvironmentValue("FAKE_UML_CONSOLE"));
    std::string runner = Absolute(TestEnvironmentValue("UML_RUNNER"));
    std::vector<std::string> argv = {runner,
                                     "--mke2fs",
                                     fake,
                                     "--mke2fs-conf",
                                     Path("mke2fs.conf"),
                                     "--mkfs-xfs",
                                     fake,
                                     "--mkfs-btrfs",
                                     fake,
                                     "--guest-init",
                                     Path("init"),
                                     "--guest-wrapper",
                                     Path("wrapper"),
                                     "--label",
                                     "//x:y",
                                     "--needs",
                                     Path("needs"),
                                     "--provides",
                                     Path("provides")};
    // A look at a guest past its limit waits a slice, which only sets how
    // often it looks.
    argv.insert(argv.end(), {"--progress-slice-ms", "200"});
    argv.insert(argv.end(), flags.begin(), flags.end());
    argv.insert(argv.end(), {kernel, Path("initramfs")});
    // A directory of its own: the fake kernel makes `mc` in it.
    absl::StatusOr<std::string> tmp = MakeTempDirectory(work_, "run");
    if (!tmp.ok()) {
      ADD_FAILURE() << tmp.status();
      return {};
    }
    std::vector<std::pair<std::string, std::string>> environment = {
        {"TEST_TMPDIR", *tmp}};
    if (finishes) environment.emplace_back("FAKE_UML_FINISH", "1");
    environment.insert(environment.end(), more_environment.begin(),
                       more_environment.end());
    absl::StatusOr<SpawnResult> result =
        Spawn(runner, argv, {.environment = environment});
    if (!result.ok()) {
      ADD_FAILURE() << result.status();
      return {};
    }
    return {.exit_code = WIFEXITED(result->wait_status)
                             ? WEXITSTATUS(result->wait_status)
                             : -1,
            .output = result->output};
  }

  std::string Path(std::string_view name) const {
    return absl::StrCat(work_, "/", name);
  }

  std::string work_;
};

// A guest still running at its limit is asked for its dump, killed, and fails.
TEST_F(UmlRunnerHangTest, AGuestThatHangsIsDumpedAndFailsAtItsLimit) {
  Outcome outcome = Run({"--limit", std::string(kShortLimit)});
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_THAT(outcome.output,
              AllOf(HasSubstr("sysrq: Show State"), HasSubstr("Call Trace:"),
                    HasSubstr("DCFS-UML-DUMP-END"),
                    HasSubstr("== RESULT: FAIL (HANG-SUSPECTED (guest limit "
                              "10 s)")))
      << outcome.output;
  EXPECT_THAT(outcome.output, Not(HasSubstr("== RESULT: PASS")));
  // The verdict is said before the dump is asked for, so before its lines.
  std::size_t said = outcome.output.find("HANG-SUSPECTED: the guest passed");
  std::size_t dumped = outcome.output.find("sysrq: Show State");
  ASSERT_NE(said, std::string::npos) << outcome.output;
  ASSERT_NE(dumped, std::string::npos) << outcome.output;
  EXPECT_LT(said, dumped) << outcome.output;
}

// The decision is in the log with the values it rests on: the baseline, then
// the look that showed nothing new, with the three samples before and after
// (the fake kernel sleeps, so its CPU does not move, and there is no host).
TEST_F(UmlRunnerHangTest, TheHangDecisionSaysWhatItRestsOn) {
  Outcome outcome = Run({"--limit", std::string(kShortLimit)});
  EXPECT_THAT(outcome.output,
              AllOf(HasSubstr("looking for progress"),
                    ContainsRegex("HANG-SUSPECTED: no progress across a look: "
                                  "virtual_time_ns \\?->\\? messages \\?->\\? "
                                  "cpu_ticks [0-9]+->[0-9]+")))
      << outcome.output;
}

// The host's view of the guest's processes (uml_host_procs.h) is in the output
// after the dump and before the result: the fake kernel is the one process. Its
// CPU and share are not asserted: they are the host's, and the arithmetic is
// uml_host_procs_test's.
TEST_F(UmlRunnerHangTest, AHungGuestsHostProcessesAreRecordedAfterTheDump) {
  Outcome outcome = Run({"--limit", std::string(kShortLimit)});
  std::size_t said = outcome.output.find("HANG-SUSPECTED: the guest passed");
  std::size_t ended = outcome.output.find("DCFS-UML-DUMP-END");
  std::size_t recorded = outcome.output.find("UML-HOST-PROC pid=");
  std::size_t result = outcome.output.find("== RESULT:");
  ASSERT_NE(recorded, std::string::npos) << outcome.output;
  EXPECT_LT(said, recorded) << outcome.output;
  EXPECT_LT(ended, recorded) << outcome.output;
  EXPECT_LT(recorded, result) << outcome.output;
  EXPECT_THAT(outcome.output,
              AllOf(HasSubstr("comm=fake_uml_consol state=S syscall="),
                    HasSubstr(" wchan="), HasSubstr(" min_flt="),
                    HasSubstr(" maj_flt="), HasSubstr(" cpu_s="),
                    HasSubstr(" age_s="), HasSubstr(" share=")))
      << outcome.output;
}

// The time-travel host's report (its last messages and what it waits for,
// which the real host writes on SIGTERM) is in the output after the dump and
// before the result: the runner asks for it at the limit, before the guest's
// kill resets the host's socket and the state is lost. The fake host says
// one line.
TEST_F(UmlRunnerHangTest, AHungExtGuestsTimeTravelHostReportsAfterTheDump) {
  Outcome outcome = Run(
      {"--limit", std::string(kShortLimit), "--time-travel=ext",
       "--time-travel-host", Absolute(TestEnvironmentValue("FAKE_UML_HOST")),
       "--provides-ext", Path("provides")},
      /*finishes=*/false, {{"FAKE_UML_HOST_ARGS", Path("host_args")}});
  std::size_t ended = outcome.output.find("DCFS-UML-DUMP-END");
  std::size_t reported = outcome.output.find("fake_uml_host: report");
  std::size_t result = outcome.output.find("== RESULT:");
  ASSERT_NE(reported, std::string::npos) << outcome.output;
  EXPECT_LT(ended, reported) << outcome.output;
  EXPECT_LT(reported, result) << outcome.output;
}

// A host that never sees SIGTERM (stuck outside its poll) is waited for a
// bounded time only: the runner kills it, says so, still kills the guest and
// gives the hang verdict.
TEST_F(UmlRunnerHangTest, AHostThatIgnoresSigtermDoesNotHoldTheVerdict) {
  Outcome outcome = Run(
      {"--limit", std::string(kShortLimit), "--time-travel=ext",
       "--time-travel-host", Absolute(TestEnvironmentValue("FAKE_UML_HOST")),
       "--provides-ext", Path("provides")},
      /*finishes=*/false,
      {{"FAKE_UML_HOST_ARGS", Path("host_args")},
       {"FAKE_UML_HOST_IGNORE_SIGTERM", "1"}});
  EXPECT_THAT(outcome.output,
              AllOf(HasSubstr("no host report: the time-travel host did not "
                              "answer SIGTERM"),
                    HasSubstr("== RESULT: FAIL (HANG-SUSPECTED (guest limit "
                              "10 s)")))
      << outcome.output;
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
}

// A guest that ends before its limit has no record of host processes.
TEST_F(UmlRunnerHangTest, AGuestThatEndsInTimeHasNoHostProcessRecord) {
  Outcome outcome =
      Run({"--limit", std::string(kExpectHangLimit)}, /*finishes=*/true);
  EXPECT_THAT(outcome.output, Not(HasSubstr("UML-HOST-PROC")));
}

// A hang expected, as meant, passes: the dump is whole.
TEST_F(UmlRunnerHangTest, AHangExpectedAndDumpedPasses) {
  Outcome outcome =
      Run({"--limit", std::string(kExpectHangLimit), "--expect-hang"});
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
  EXPECT_THAT(outcome.output, HasSubstr("== RESULT: PASS =="));
  // A meant hang is not said to be suspected.
  EXPECT_THAT(outcome.output, AllOf(HasSubstr("reached its limit as expected"),
                                    Not(HasSubstr("HANG-SUSPECTED"))));
}

// A guest that ends before its limit is judged as ever, with no dump asked
// for: it passes, and with --expect-hang fails for not hanging.
TEST_F(UmlRunnerHangTest, AGuestThatEndsBeforeItsLimitIsJudgedAsEver) {
  Outcome passed =
      Run({"--limit", std::string(kExpectHangLimit)}, /*finishes=*/true);
  EXPECT_EQ(passed.exit_code, 0) << passed.output;
  EXPECT_THAT(passed.output, HasSubstr("== RESULT: PASS =="));
  EXPECT_THAT(passed.output, Not(HasSubstr("asking it for its tasks")));
  Outcome expected =
      Run({"--limit", std::string(kExpectHangLimit), "--expect-hang"},
          /*finishes=*/true);
  EXPECT_EQ(expected.exit_code, 1) << expected.output;
  EXPECT_THAT(expected.output, HasSubstr("ended before its limit"));
}

// The verdict is the limit's: a guest that never answers the dump is
// HANG-SUSPECTED all the same, said at once and not after the dump, and the
// run ends by itself: the dump is read for the margin of Bazel's limit (10 s
// with TEST_TIMEOUT=60, whose guest limit is 45 s).
TEST_F(UmlRunnerHangTest, AGuestThatNeverAnswersTheDumpIsStillHangSuspected) {
  Outcome outcome = Run({"--limit", std::string(kShortLimit)},
                        /*finishes=*/false,
                        {{"FAKE_UML_SILENT", "1"}, {"TEST_TIMEOUT", "60"}});
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_THAT(outcome.output,
              AllOf(HasSubstr("HANG-SUSPECTED: the guest passed its limit"),
                    HasSubstr("the dump was cut short"),
                    HasSubstr("== RESULT: FAIL (HANG-SUSPECTED (guest limit "
                              "10 s")))
      << outcome.output;
}

// A guest that keeps advancing past its limit is looked at, and when Bazel's
// limit comes (TEST_TIMEOUT=14: its hard end is 13 s, after the 10 s limit)
// it is dumped and fails with its own verdict, not as a hang.
TEST_F(UmlRunnerHangTest, AGuestStillProgressingAtBazelsLimitEndsWithItsLog) {
  Outcome outcome = Run({"--limit", std::string(kShortLimit)},
                        /*finishes=*/false,
                        {{"FAKE_UML_PROGRESS", "1"}, {"TEST_TIMEOUT", "14"}});
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_THAT(
      outcome.output,
      AllOf(HasSubstr("past the limit and still"),
            HasSubstr("PROGRESSING AT BAZEL'S LIMIT: the guest was still"),
            HasSubstr("sysrq: Show State"), HasSubstr("DCFS-UML-DUMP-END"),
            HasSubstr("== RESULT: FAIL (PROGRESSING AT BAZEL'S LIMIT (guest "
                      "limit 10 s"),
            Not(HasSubstr("HANG-SUSPECTED"))))
      << outcome.output;
}

// A hang expected whose dump never comes fails: the dump cut short is its
// verdict, bounded by Bazel's limit (TEST_TIMEOUT=60: 10 s).
TEST_F(UmlRunnerHangTest, AHangExpectedWhoseDumpIsCutShortFails) {
  Outcome outcome = Run(
      {"--limit", std::string(kExpectHangLimit), "--expect-hang"},
      /*finishes=*/false, {{"FAKE_UML_SILENT", "1"}, {"TEST_TIMEOUT", "60"}});
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_THAT(outcome.output, AllOf(HasSubstr("the dump lacks"),
                                    Not(HasSubstr("== RESULT: PASS"))));
}

// With no --limit the guest's limit is Bazel's TEST_TIMEOUT less its margin:
// a moderate test's 300 s give 240 s, which is what every healthy run has.
TEST_F(UmlRunnerHangTest, TheDefaultLimitIsTheOneOfBazelsTimeout) {
  Outcome outcome = Run({}, /*finishes=*/true, {{"TEST_TIMEOUT", "300"}});
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
  EXPECT_THAT(outcome.output, HasSubstr("guest limit 240 s"));
}

// A refusal ends the run with status 2, before any guest starts (its words are
// uml_verdict_test's): a hang expected of a limit of 20 s.
TEST_F(UmlRunnerHangTest, ARefusedOptionEndsTheRunWithStatusTwo) {
  EXPECT_EQ(Run({"--limit", "20", "--expect-hang"}).exit_code, 2);
}

}  // namespace
}  // namespace dcfs
