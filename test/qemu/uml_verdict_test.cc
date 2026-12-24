// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of the decisions of uml_runner.cc (uml_verdict.h) over canned
// consoles: the cases of run_qemu_verdict_test.sh and run-qemu.sh's unit-test
// verdict, and what only UML has (a second boot, how UML ended, the needs).
#include "test/qemu/uml_verdict.h"

// include-cleaner attributes SIGKILL to this header, not <csignal>
// (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <signal.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <ios>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/cut_boot.h"
#include "test/qemu/skip_check.h"
#include "test/qemu/uml_start.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::std::literals::string_view_literals::operator""sv;

constexpr int kExitedZero = 0;
constexpr std::int64_t kDefaultLimit = 3540;
constexpr std::int64_t kLimit = 45;
constexpr std::int64_t kMinimum = 20;
constexpr std::int64_t kOverMinimum = 21;
constexpr int kExitedThree = 3 << 8;
constexpr int kKilledByTerm = SIGTERM;

constexpr std::string_view kMem =
    "MEM total=268435456 min_avail=200000000 peak_used=50000000 "
    "peak_shmem=1000000";

// The reason a console of `text` (lines, with the console's carriage returns
// where `crlf`) fails, "" when it passes, UML having ended with `status`.
std::string Reason(std::string_view text, int status = kExitedZero,
                   bool crlf = true, UmlMode mode = UmlMode::kUnit) {
  UmlVerdict verdict(mode);
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    verdict.Feed(crlf ? absl::StrCat(line, "\r") : std::string(line));
  }
  return verdict.FailureReason(status);
}

// A guest that passed, around `extra` lines.
std::string Passed(std::string_view extra = "") {
  return absl::StrCat("UML-GUEST-INIT\nTEST first PASS\n", extra, kMem,
                      "\nDCFS-TEST-EXIT=0\n");
}

TEST(UmlVerdictTest, ACleanRunPasses) {
  EXPECT_THAT(Reason(Passed()), IsEmpty());
  EXPECT_THAT(Reason(Passed(), kExitedZero, /*crlf=*/false), IsEmpty());
}

// A coverage profile the guest could not write is named, so that the runner
// fails the run instead of reporting less coverage than ran (run-qemu.sh does
// the same on its serial log).
TEST(UmlVerdictTest, ALostCoverageProfileIsNamed) {
  UmlVerdict verdict;
  verdict.Feed("TEST first PASS");
  EXPECT_THAT(verdict.LostProfile(), IsEmpty());
  constexpr std::string_view kLost =
      "LLVM Profile Error: Failed to write file \"/cov/1_0.profraw\": No "
      "space left on device";
  verdict.Feed(absl::StrCat(kLost, "\r"));
  verdict.Feed("LLVM Profile Error: another");
  EXPECT_EQ(verdict.LostProfile(), kLost);
}

// run-qemu.sh's grep matches anywhere in a line, and so does the verdict: a
// line another process's output ran into is still a lost profile.
TEST(UmlVerdictTest, ALostProfileMidLineIsNamed) {
  UmlVerdict verdict;
  constexpr std::string_view kLine =
      "dcfs: mounted LLVM Profile Error: Failed to write file";
  verdict.Feed(kLine);
  EXPECT_EQ(verdict.LostProfile(), kLine);
}

// The kernel's bound (0008) fires in a guest that spins, and a guest that
// does not spin is wrong if it does: the first line is named.
constexpr std::string_view kBoundLine =
    "tt-bound: spin pid 77: 4000000 syscalls without a step, last nr=21 "
    "ret=-2";

TEST(UmlVerdictTest, ABoundLineFailsAGuestNotDeclaredToSpin) {
  EXPECT_THAT(Reason(Passed(absl::StrCat(kBoundLine, "\n"))),
              AllOf(HasSubstr("not declared to spin"), HasSubstr(kBoundLine)));
  EXPECT_THAT(Reason(Passed()), IsEmpty());
}

TEST(UmlVerdictTest, ADeclaredSpinnerNeedsABoundLineThatMatches) {
  auto reason = [](std::string_view extra) {
    UmlVerdict verdict;
    verdict.ExpectBound("last nr=(21|269) ret=-2");
    for (std::string_view line :
         absl::StrSplit(Passed(extra), '\n', absl::SkipEmpty())) {
      verdict.Feed(line);
    }
    return verdict.FailureReason(kExitedZero);
  };
  EXPECT_THAT(reason(absl::StrCat(kBoundLine, "\n")), IsEmpty());
  EXPECT_THAT(reason(""), HasSubstr("none came"));
  EXPECT_THAT(reason("[   1.0] tt-bound: x pid 1: 9 syscalls without a "
                     "step, last nr=0 ret=0\n"),
              HasSubstr("no tt-bound line matched"));
}

// A guest that hung as meant (--expect-hang): its test started, and nothing
// failed before the limit. A shell test prints no [ RUN ] line, so the
// line is required only when it is asked for.
TEST(UmlVerdictTest, AHangAsMeantHasItsTestsRunLineAndNoFailure) {
  UmlVerdict verdict;
  verdict.Feed("UML-GUEST-INIT");
  EXPECT_THAT(verdict.HangFailureReason(true),
              HasSubstr("before its test ran"));
  EXPECT_THAT(verdict.HangFailureReason(false), IsEmpty());
  verdict.Feed("[ RUN      ] SysrqHangGuest.WaitsForASignalNobodySends");
  EXPECT_THAT(verdict.HangFailureReason(true), IsEmpty());
}

TEST(UmlVerdictTest, AHangWithAKernelFailureOrInvariantIsNoHangAsMeant) {
  for (bool require_run : {true, false}) {
    UmlVerdict verdict;
    verdict.Feed("[ RUN      ] A.B");
    verdict.Feed("Kernel panic - not syncing: boom");
    EXPECT_THAT(verdict.HangFailureReason(require_run),
                HasSubstr("kernel failure"));
    UmlVerdict violated;
    violated.Feed("[ RUN      ] A.B");
    violated.Feed("DCFS-INVARIANT-VIOLATION x");
    EXPECT_THAT(violated.HangFailureReason(require_run),
                HasSubstr("invariant"));
  }
}

TEST(UmlVerdictTest, TheLimitIsACountOfSeconds) {
  std::int64_t seconds = 0;
  EXPECT_THAT(UmlLimitRefusal("", kDefaultLimit, &seconds), IsEmpty());
  EXPECT_EQ(seconds, kDefaultLimit);
  EXPECT_THAT(UmlLimitRefusal("60", kDefaultLimit, &seconds), IsEmpty());
  EXPECT_EQ(seconds, 60);
  for (std::string_view bad : {"abc", "0", "-5", "1.5"}) {
    EXPECT_THAT(UmlLimitRefusal(bad, kDefaultLimit, &seconds),
                HasSubstr("is not a count of seconds"))
        << bad;
  }
}

TEST(UmlVerdictTest, AnExpectedHangNeedsOneBootAndADump) {
  EXPECT_THAT(UmlExpectHangRefusal(true, 1, kOverMinimum, kMinimum), IsEmpty());
  EXPECT_THAT(UmlExpectHangRefusal(false, 2, kMinimum, kMinimum), IsEmpty());
  EXPECT_THAT(UmlExpectHangRefusal(true, 2, kOverMinimum, kMinimum),
              HasSubstr("booted once"));
  EXPECT_THAT(UmlExpectHangRefusal(true, 1, kMinimum, kMinimum),
              HasSubstr("limit over 20 s"));
}

// A guest that ended before its limit passes or fails as it always did; with
// --expect-hang it fails, passing included.
TEST(UmlVerdictTest, AGuestThatEndedIsJudgedAsEverUnlessAHangWasExpected) {
  EXPECT_THAT(UmlEndedReason(false, ""), IsEmpty());
  EXPECT_EQ(UmlEndedReason(false, "no MEM line"), "no MEM line");
  EXPECT_THAT(UmlEndedReason(true, ""), HasSubstr("ended before its limit"));
  EXPECT_EQ(UmlEndedReason(true, "no MEM line"), "no MEM line");
}

// A guest still running at its limit never passes unless a hang was expected
// and the dump is whole.
TEST(UmlVerdictTest, AGuestStillProgressingAtBazelsLimitHasItsOwnVerdict) {
  UmlVerdict ran;
  ran.Feed("[ RUN      ] A.B");
  EXPECT_EQ(UmlBazelLimitReason(ran, "", "", kLimit, 0),
            "PROGRESSING AT BAZEL'S LIMIT (guest limit 45 s)");
  EXPECT_EQ(UmlBazelLimitReason(ran, "", "no stack", kLimit, 7),
            "PROGRESSING AT BAZEL'S LIMIT (guest limit 45 s; the guest "
            "waited 7 ns for a CPU; no stack)");
}

TEST(UmlVerdictTest, AGuestAtItsLimitIsHungAndPassesOnlyAsMeant) {
  UmlVerdict ran;
  ran.Feed("[ RUN      ] A.B");
  EXPECT_EQ(UmlHangReason(ran, false, "", "", kLimit),
            "HANG-SUSPECTED (guest limit 45 s)");
  EXPECT_THAT(UmlHangReason(ran, true, "", "", kLimit), IsEmpty());
  EXPECT_THAT(
      UmlHangReason(ran, true, "", "the dump lacks a call trace", kLimit),
      Eq("the dump lacks a call trace"));
  EXPECT_THAT(
      UmlHangReason(ran, false, "", "the dump lacks a call trace", kLimit),
      Eq("HANG-SUSPECTED (guest limit 45 s; the dump lacks a call "
         "trace)"));
}

TEST(UmlVerdictTest, AFailedSendIsNotHiddenAndHidesNoDumpProblem) {
  UmlVerdict ran;
  ran.Feed("[ RUN      ] A.B");
  EXPECT_EQ(
      UmlHangReason(ran, true, "no dump: gone", "the dump lacks x", kLimit),
      "no dump: gone");
  EXPECT_EQ(UmlHangReason(ran, false, "no dump: gone", "", kLimit),
            "HANG-SUSPECTED (guest limit 45 s; no dump: gone)");
}

// A kernel failure printed before the dump is not lost to the hang, and a
// shell test, which prints no [ RUN ] line, is no worse off for it.
TEST(UmlVerdictTest, AKernelFailureBeforeTheDumpIsInTheHangReason) {
  UmlVerdict failed;
  failed.Feed("Kernel panic - not syncing: boom");
  EXPECT_THAT(UmlHangReason(failed, false, "", "", kLimit),
              AllOf(HasSubstr("HANG-SUSPECTED"), HasSubstr("kernel failure")));
  UmlVerdict shell;
  EXPECT_EQ(UmlHangReason(shell, false, "", "", kLimit),
            "HANG-SUSPECTED (guest limit 45 s)");
  EXPECT_THAT(UmlHangReason(shell, true, "", "", kLimit),
              HasSubstr("before its test ran"));
}

TEST(UmlVerdictTest, OutOfMemoryFails) {
  for (std::string_view line :
       {"MEM-OOM: Out of memory: Killed process 412 (dcfs) total-vm:9000kB",
        "System is deadlocked on memory",
        "Kernel: Out of memory and no killable processes..."}) {
    EXPECT_THAT(Reason(Passed(absl::StrCat(line, "\n"))),
                HasSubstr("out of memory"))
        << line;
  }
}

// A kernel that adds the host's randomized brk gap to its memory is a guest
// whose RAM differs from boot to boot (row F1600).
TEST(UmlVerdictTest, TheKernelsExecShieldGapFails) {
  EXPECT_EQ(Reason(Passed("Adding 286347264 bytes to physical memory to "
                          "account for exec-shield gap\n")),
            "the kernel added the host's brk gap to the guest's memory "
            "('Adding 286347264 bytes to physical memory to account for "
            "exec-shield gap'); fix: build the kernel with "
            "third_party/linux/0003-um-no-exec-shield-gap.patch; see "
            "test/qemu/README.md, \"A UML guest with time travel\"");
  EXPECT_THAT(Reason(Passed("Adding the first of the guests\n")), IsEmpty());
}

TEST(UmlVerdictTest, NoMemLineFails) {
  EXPECT_THAT(Reason("UML-GUEST-INIT\nTEST first PASS\nDCFS-TEST-EXIT=0\n"),
              HasSubstr("no MEM line"));
}

TEST(UmlVerdictTest, AFailedUnpackFailsEvenWithAMemLine) {
  EXPECT_THAT(
      Reason(Passed("Initramfs unpacking failed: invalid magic at start of "
                    "compressed archive\n")),
      HasSubstr("no MEM line"));
}

// kernel/panic.c, __warn, Linux 7.3.9 (from 6.19).
constexpr std::string_view kWarningWithFile =
    "[    3.2] WARNING: fs/fuse/dir.c:99 at fuse_lookup+0x10/0x20 [fuse], "
    "CPU#1: run/77";

// Each line is what the kernel prints for one kind of failure (with the
// timestamp the console adds when it adds one, and without).
TEST(UmlVerdictTest, AKernelFailureLineFailsAndIsQuoted) {
  for (std::string_view line : std::initializer_list<std::string_view>{
           "BUG: kernel NULL pointer dereference, address: 0000000000000000",
           "[   12.345678] BUG: unable to handle page fault for address: ff",
           "Oops: 0000 [#1] SMP NOPTI",
           "[    3.1] kernel BUG at fs/ext4/inode.c:1234!",
           "[    3.2] WARNING: CPU: 1 PID: 77 at fs/fuse/dir.c:99 f+0x10/0x20",
           kWarningWithFile,
           "WARNING: at fuse_lookup+0x10/0x20, CPU#0: kworker/0:1/5",
           "[    3.3] Call Trace:",
           "[    3.4] Kernel panic - not syncing: VFS: Unable to mount root fs",
           "KERNEL-OOPS: [    1.4] WARNING: possible circular locking",
           "KERNEL-OOPS: [    1.5] general protection fault, 0xdead: 0000",
       }) {
    std::string reason =
        Reason(Passed(absl::StrCat(line, "\nBUG: a later line\n")));
    EXPECT_THAT(reason, HasSubstr("kernel failure")) << line;
    EXPECT_THAT(reason, HasSubstr(std::string(line))) << line;
    EXPECT_THAT(reason, ::testing::Not(HasSubstr("a later line"))) << line;
  }
}

TEST(UmlVerdictTest, TheSameWordsInATestsOwnOutputPass) {
  EXPECT_THAT(
      Reason(Passed("TEST bug-reports PASS\nchecking that a warning is "
                    "logged\nWARNING: All log messages before "
                    "absl::InitializeLog() is called are written to STDERR\n")),
      IsEmpty());
}

TEST(UmlVerdictTest, WarningLookalikesInATestsOwnOutputPass) {
  EXPECT_THAT(Reason(Passed("WARNING: fs/x.c:9 is skipped\nWARNING: at least "
                            "one file was skipped\nWARNING: CPU is busy\n")),
              IsEmpty());
}

TEST(UmlVerdictTest, AnInvariantViolationFailsAndIsQuoted) {
  std::string line =
      "DCFS-INVARIANT-VIOLATION tri-state: inode 5: attributes recorded as "
      "current with nlink 0";
  std::string reason = Reason(Passed(absl::StrCat(
      line, "\nDCFS-INVARIANT-VIOLATION dirty-set: a later one\n")));
  EXPECT_THAT(reason, HasSubstr("invariant"));
  EXPECT_THAT(reason, HasSubstr(line));
  EXPECT_THAT(reason, ::testing::Not(HasSubstr("a later one")));
}

TEST(UmlVerdictTest, InvariantWordsMidLinePass) {
  EXPECT_THAT(Reason(Passed("TEST no-violation PASS: no "
                            "DCFS-INVARIANT-VIOLATION line\nF1007 "
                            "invariant_checker.cc:225] invariant violated: "
                            "tri-state: ...\n")),
              IsEmpty());
}

TEST(UmlVerdictTest, AMissingExitLineFails) {
  EXPECT_THAT(Reason(absl::StrCat("UML-GUEST-INIT\n", kMem, "\n")),
              HasSubstr("no DCFS-TEST-EXIT"));
}

TEST(UmlVerdictTest, ANonzeroExitLineFails) {
  EXPECT_THAT(
      Reason(absl::StrCat("UML-GUEST-INIT\n", kMem, "\nDCFS-TEST-EXIT=1\n")),
      HasSubstr("DCFS-TEST-EXIT=1"));
}

TEST(UmlVerdictTest, TheLastExitLineWins) {
  EXPECT_THAT(Reason(absl::StrCat("UML-GUEST-INIT\n", kMem,
                                  "\nDCFS-TEST-EXIT=1\nDCFS-TEST-EXIT=0\n")),
              IsEmpty());
  EXPECT_THAT(Reason(absl::StrCat("UML-GUEST-INIT\n", kMem,
                                  "\nDCFS-TEST-EXIT=0\nDCFS-TEST-EXIT=2\n")),
              HasSubstr("DCFS-TEST-EXIT=2"));
}

// run-qemu.sh takes the last line that starts DCFS-TEST-EXIT= and passes when
// it starts DCFS-TEST-EXIT=0: so do we, whatever follows the 0; and a line
// that only contains the words is no exit line.
TEST(UmlVerdictTest, TheExitLineIsMatchedAsRunQemuMatchesIt) {
  EXPECT_THAT(Reason(absl::StrCat("UML-GUEST-INIT\n", kMem,
                                  "\nDCFS-TEST-EXIT=0 and more\n")),
              IsEmpty());
  EXPECT_THAT(
      Reason(absl::StrCat("UML-GUEST-INIT\n", kMem, "\nDCFS-TEST-EXIT=05\n")),
      IsEmpty());
  EXPECT_THAT(
      Reason(absl::StrCat("UML-GUEST-INIT\n", kMem, "\nDCFS-TEST-EXIT=\n")),
      HasSubstr("DCFS-TEST-EXIT="));
  EXPECT_THAT(Reason(absl::StrCat("UML-GUEST-INIT\n", kMem,
                                  "\nthe line DCFS-TEST-EXIT=0 is a quote\n")),
              HasSubstr("no DCFS-TEST-EXIT"));
}

// A log with a NUL byte in it is read line by line, as run-qemu.sh's greps
// read it (-a).
TEST(UmlVerdictTest, ANulByteInTheConsoleIsNotBinary) {
  UmlVerdict verdict;
  verdict.Feed("UML-GUEST-INIT");
  verdict.Feed(std::string("a line before the exit line, NUL\0 in it"sv));
  verdict.Feed(kMem);
  verdict.Feed("DCFS-TEST-EXIT=0");
  verdict.Feed(std::string("a later ordinary line\0 with a NUL"sv));
  EXPECT_THAT(verdict.FailureReason(kExitedZero), IsEmpty());
}

// UML restarts itself in the same process, console and disks on a reboot or a
// panic (panic=-1); QEMU's -no-reboot ends the run with no exit line.
TEST(UmlVerdictTest, ASecondBootFailsEvenWhenItPasses) {
  UmlVerdict verdict;
  verdict.Feed("UML-GUEST-INIT\r");
  EXPECT_FALSE(verdict.Rebooted());
  verdict.Feed("[    1.0] Kernel panic - not syncing: x");
  verdict.Feed("UML-GUEST-INIT\r");
  EXPECT_TRUE(verdict.Rebooted());
  verdict.Feed(kMem);
  verdict.Feed("DCFS-TEST-EXIT=0");
  EXPECT_THAT(verdict.FailureReason(kExitedZero), HasSubstr("rebooted"));
  EXPECT_THAT(Reason(absl::StrCat(Passed(), Passed())), HasSubstr("rebooted"));
  // Killed by the runner at the second marker: the reboot is the reason, not
  // the signal.
  EXPECT_THAT(Reason(absl::StrCat(Passed(), "UML-GUEST-INIT\n"), SIGKILL),
              HasSubstr("rebooted"));
}

TEST(UmlVerdictTest, AUmlThatDiedOfASignalFailsAPassingLog) {
  EXPECT_THAT(Reason(Passed(), kKilledByTerm), HasSubstr("signal 15"));
}

TEST(UmlVerdictTest, AUmlThatExitedNonzeroFailsAPassingLog) {
  EXPECT_THAT(Reason(Passed(), kExitedThree), HasSubstr("status 3"));
}

TEST(UmlVerdictTest, AUmlThatCouldNotBeWaitedForFails) {
  EXPECT_THAT(Reason(Passed(), -1), HasSubstr("waited for"));
}

TEST(UmlVerdictTest, ALogReasonComesBeforeHowUmlEnded) {
  EXPECT_THAT(Reason("UML-GUEST-INIT\n", kExitedThree), HasSubstr("no MEM"));
}

// run-qemu.sh reports the first of these that holds: out of memory, no MEM
// line, a kernel failure, a violated invariant, then the exit line. A console
// that triggers two of them names the earlier, so a reordered check shows.
constexpr std::string_view kOom =
    "MEM-OOM: Out of memory: Killed process 412 (dcfs) total-vm:9000kB\n";
constexpr std::string_view kKernelBug = "[    3.1] BUG: unable to handle\n";
constexpr std::string_view kViolation =
    "DCFS-INVARIANT-VIOLATION tri-state: inode 5\n";

TEST(UmlVerdictOrderTest, OutOfMemoryComesBeforeAMissingMemLine) {
  // A real OOM often has no MEM line.
  EXPECT_THAT(
      Reason(absl::StrCat("UML-GUEST-INIT\n", kOom, "DCFS-TEST-EXIT=1\n")),
      HasSubstr("out of memory"));
}

// The guest that found its own deadlock (guest/deadlock.h) ends itself before
// its MEM line and exit line: its words are the reason, whole.
TEST(UmlVerdictTest, ADeadlockTheGuestFoundIsTheReason) {
  constexpr std::string_view kDeadlock =
      "UML-GUEST-INIT\n"
      "DCFS-DEADLOCK: every task of the test waits with no timeout and "
      "nothing is in flight\n"
      "DCFS-DEADLOCK-TASK pid=72 name=sh waits=rt_sigsuspend\n"
      "DCFS-DEADLOCK-TASK pid=88 name=mount.dcfs waits=poll with timeout -1\n"
      "TEST-FAILED\n"
      "DCFS-DEADLOCK-STACK pid=88 name=mount.dcfs\n";
  EXPECT_EQ(Reason(kDeadlock),
            "deadlock: every task of the test waits with no timeout and "
            "nothing is in flight (no disk request, no FUSE request, no "
            "timer), so nothing can wake one: sh (pid 72, rt_sigsuspend), "
            "mount.dcfs (pid 88, poll with timeout -1); a test that has to "
            "wait for ever on purpose ends by an event of its own, not by "
            "being left waiting");
  EXPECT_EQ(Reason(kDeadlock, kExitedZero, true, UmlMode::kShell),
            Reason(kDeadlock));
  // A header with no task line is no verdict.
  EXPECT_THAT(Reason(absl::StrCat("UML-GUEST-INIT\n",
                                  "DCFS-DEADLOCK: every task of the test "
                                  "waits with no timeout and nothing is in "
                                  "flight\nTEST-FAILED\n")),
              HasSubstr("no MEM line"));
}

TEST(UmlVerdictOrderTest, AMissingMemLineComesBeforeAKernelFailure) {
  EXPECT_THAT(Reason(absl::StrCat("UML-GUEST-INIT\n", kKernelBug,
                                  "DCFS-TEST-EXIT=1\n")),
              HasSubstr("no MEM line"));
}

TEST(UmlVerdictOrderTest, AKernelFailureComesBeforeAnInvariantViolation) {
  EXPECT_THAT(Reason(Passed(absl::StrCat(kViolation, kKernelBug))),
              HasSubstr("kernel failure"));
}

TEST(UmlVerdictOrderTest, OutOfMemoryComesBeforeAKernelFailure) {
  // A real "Kernel panic - not syncing: System is deadlocked on memory" is
  // both.
  EXPECT_THAT(Reason(Passed("[    9.9] Kernel panic - not syncing: System is "
                            "deadlocked on memory\n")),
              HasSubstr("out of memory"));
  EXPECT_THAT(Reason(Passed(absl::StrCat(kKernelBug, kOom))),
              HasSubstr("out of memory"));
}

TEST(UmlVerdictOrderTest, AnInvariantViolationComesBeforeUmlsEnd) {
  EXPECT_THAT(Reason(Passed(kViolation), kExitedThree), HasSubstr("invariant"));
}

// run-qemu.sh fails a run whose last COST line has no disk counts (`reads=?`:
// the counters found none for a test that names a disk), after the invariant
// check and before the exit line. The daemon's own `dcfs_reads=?` is no disk
// count.
constexpr std::string_view kCostNoDisk =
    "COST cpu_us=7 reads=? writes=? sectors_read=? sectors_written=? "
    "flushes=? dcfs_reads=? dcfs_writes=?\n";
constexpr std::string_view kCostDisk =
    "COST cpu_us=7 reads=3 writes=1 sectors_read=24 sectors_written=8 "
    "flushes=0 dcfs_reads=? dcfs_writes=?\n";

TEST(UmlVerdictCostTest, ACostLineWithoutDiskCountsFails) {
  EXPECT_THAT(Reason(Passed(kCostNoDisk)),
              HasSubstr("the COST line has no disk counts (reads=?) for a "
                        "test that names a disk: the counters found none "
                        "(test/qemu/cost_report.cc)"));
}

TEST(UmlVerdictCostTest, ACostLineWithDiskCountsPasses) {
  EXPECT_THAT(Reason(Passed(kCostDisk)), IsEmpty());
}

// The last COST line is the one judged (a second cost_report run prints it
// again), and a console with none passes.
TEST(UmlVerdictCostTest, OnlyTheLastCostLineIsJudged) {
  EXPECT_THAT(Reason(Passed(absl::StrCat(kCostNoDisk, kCostDisk))), IsEmpty());
  EXPECT_THAT(Reason(Passed(absl::StrCat(kCostDisk, kCostNoDisk))),
              HasSubstr("no disk counts"));
}

TEST(UmlVerdictCostTest, AnInvariantViolationComesBeforeIt) {
  EXPECT_THAT(Reason(Passed(absl::StrCat(kViolation, kCostNoDisk))),
              HasSubstr("invariant"));
}

TEST(UmlVerdictCostTest, ItComesBeforeTheExitLine) {
  EXPECT_THAT(Reason(Passed(kCostNoDisk), kExitedThree),
              HasSubstr("no disk counts"));
}

// A shell-driven guest test (run-qemu.sh without --unit): guest/init prints
// ALL-TESTS-PASSED or TEST-FAILED, and run-qemu.sh passes a log with the
// first and without the second, after every check of the unit-test verdict.
std::string ShellReason(std::string_view text, int status = kExitedZero) {
  return Reason(text, status, /*crlf=*/true, UmlMode::kShell);
}

std::string ShellPassed(std::string_view extra = "") {
  return absl::StrCat("UML-GUEST-INIT\nTEST first PASS\n", extra, kMem,
                      "\nALL-TESTS-PASSED\n");
}

TEST(UmlShellVerdictTest, AllTestsPassedPasses) {
  EXPECT_THAT(ShellReason(ShellPassed()), IsEmpty());
}

TEST(UmlShellVerdictTest, TestFailedFails) {
  EXPECT_THAT(
      ShellReason(absl::StrCat("UML-GUEST-INIT\n", kMem, "\nTEST-FAILED\n")),
      HasSubstr("TEST-FAILED"));
}

TEST(UmlShellVerdictTest, NoVerdictWordFailsAndSaysSo) {
  EXPECT_THAT(ShellReason(absl::StrCat("UML-GUEST-INIT\n", kMem, "\n")),
              HasSubstr("no ALL-TESTS-PASSED"));
}

// run-qemu.sh: `grep -q ^ALL-TESTS-PASSED && ! grep -q ^TEST-FAILED`, so a
// TEST-FAILED line anywhere fails a log that also passed, and the words only
// pass or fail at the start of a line.
TEST(UmlShellVerdictTest, ATestFailedLineAnywhereFailsAPassingLog) {
  EXPECT_THAT(ShellReason(absl::StrCat("UML-GUEST-INIT\nTEST-FAILED\n", kMem,
                                       "\nALL-TESTS-PASSED\n")),
              HasSubstr("TEST-FAILED"));
  EXPECT_THAT(ShellReason(absl::StrCat(ShellPassed(), "TEST-FAILED\n")),
              HasSubstr("TEST-FAILED"));
}

TEST(UmlShellVerdictTest, TheWordsMidLineAreNoVerdict) {
  EXPECT_THAT(ShellReason(absl::StrCat("UML-GUEST-INIT\nthe ALL-TESTS-PASSED "
                                       "word\n",
                                       kMem, "\n")),
              HasSubstr("no ALL-TESTS-PASSED"));
  EXPECT_THAT(
      ShellReason(absl::StrCat(ShellPassed(), "a quote of TEST-FAILED\n")),
      IsEmpty());
}

// guest/kernel_oops.cc's advisory lines: no space before "Call Trace:".
TEST(UmlShellVerdictTest, AnAdvisoryTraceIsNoKernelFailure) {
  EXPECT_THAT(ShellReason(ShellPassed(
                  "KERNEL-ADVISORY:kworker/u4:8: page allocation failure: "
                  "order:1, mode:0x40820(GFP_ATOMIC|__GFP_COMP)\n"
                  "KERNEL-ADVISORY:Call Trace:\n"
                  "KERNEL-ADVISORY: ? virtqueue_add+0x29c/0xc70\n")),
              IsEmpty());
}

TEST(UmlShellVerdictTest, AnExitLineIsNotTheShellVerdict) {
  EXPECT_THAT(ShellReason(Passed()), HasSubstr("no ALL-TESTS-PASSED"));
}

// Each of these fails the unit verdict of the same log, and must fail here
// though the log says ALL-TESTS-PASSED: a test cannot pass under UML with a
// log that fails under QEMU.
TEST(UmlShellVerdictTest, EveryFailureOfTheUnitVerdictFailsAPassingLog) {
  EXPECT_THAT(ShellReason(ShellPassed("[    2.0] Kernel panic - x\n")),
              HasSubstr("kernel failure"));
  EXPECT_THAT(ShellReason(ShellPassed("[    2.0] BUG: unable to handle\n")),
              HasSubstr("kernel failure"));
  EXPECT_THAT(ShellReason(ShellPassed("[    2.0] Oops: 0002 [#1] SMP\n")),
              HasSubstr("kernel failure"));
  EXPECT_THAT(ShellReason(ShellPassed("KERNEL-OOPS: Call Trace:\n")),
              HasSubstr("kernel failure"));
  EXPECT_THAT(ShellReason(ShellPassed("WARNING: CPU: 0 PID: 1 at fs/x.c:1\n")),
              HasSubstr("kernel failure"));
  EXPECT_THAT(ShellReason(ShellPassed("kernel BUG at fs/x.c:1!\n")),
              HasSubstr("kernel failure"));
  EXPECT_THAT(ShellReason(ShellPassed("MEM-OOM: Out of memory: Killed\n")),
              HasSubstr("out of memory"));
  EXPECT_THAT(ShellReason(ShellPassed("DCFS-INVARIANT-VIOLATION tri-state\n")),
              HasSubstr("invariant"));
  EXPECT_THAT(ShellReason(absl::StrCat("UML-GUEST-INIT\nALL-TESTS-PASSED\n")),
              HasSubstr("no MEM line"));
  EXPECT_THAT(ShellReason(absl::StrCat(ShellPassed(), ShellPassed())),
              HasSubstr("rebooted"));
  EXPECT_THAT(ShellReason(ShellPassed(), kKilledByTerm),
              HasSubstr("signal 15"));
  EXPECT_THAT(ShellReason(ShellPassed(), kExitedThree), HasSubstr("status 3"));
}

TEST(UmlShellVerdictTest, TheSameWordsInATestsOwnOutputPass) {
  EXPECT_THAT(ShellReason(ShellPassed("TEST xBUG: in a name PASS\n"
                                      "a test prints xOops: here\n")),
              IsEmpty());
}

// A NUL byte is a byte of its line, as in run-qemu.sh's greps (-a): what
// follows one is not at a line start (//test/qemu:run_qemu_nul_test).
TEST(UmlShellVerdictTest, TestFailedAfterANulIsNotTheFailLine) {
  EXPECT_THAT(ShellReason(ShellPassed(std::string("x\0TEST-FAILED\n"sv))),
              IsEmpty());
}

TEST(UmlShellVerdictTest, AllTestsPassedAfterANulIsNotThePassLine) {
  EXPECT_THAT(
      ShellReason(absl::StrCat("UML-GUEST-INIT\n", kMem,
                               std::string("\nx\0ALL-TESTS-PASSED\n"sv))),
      HasSubstr("no ALL-TESTS-PASSED"));
}

TEST(UmlVerdictTest, OutOfMemoryAfterANulIsNotTheOomLine) {
  EXPECT_THAT(Reason(Passed(std::string("x\0MEM-OOM: k\n"sv))), IsEmpty());
}

TEST(UmlVerdictTest, AMemLineAfterANulIsNotAMemLine) {
  EXPECT_THAT(Reason(absl::StrCat("UML-GUEST-INIT\nx", std::string(1, '\0'),
                                  kMem, "\nDCFS-TEST-EXIT=0\n")),
              ::testing::Not(IsEmpty()));
}

std::vector<UmlDisk> Letters(std::string_view letters) {
  std::vector<UmlDisk> disks;
  for (char letter : letters) {
    disks.push_back(UmlDisk{
        .letter = letter, .fstype = "ext4", .bytes = 1, .mkfs_options = {}});
  }
  return disks;
}

TEST(UmlRootfsTest, NoDisksMakeTheRootfsVda) {
  std::string error;
  EXPECT_EQ(UmlRootfsLetter({}, &error), std::optional<char>('a'));
}

TEST(UmlRootfsTest, TheRootfsIsAfterTheHighestDisk) {
  std::string error;
  EXPECT_EQ(UmlRootfsLetter(Letters("ac"), &error), std::optional<char>('d'));
  EXPECT_EQ(UmlRootfsLetter(Letters("cb"), &error), std::optional<char>('d'));
  EXPECT_EQ(UmlRootfsLetter(Letters("ab"), &error), std::optional<char>('c'));
}

TEST(UmlRootfsTest, NoLetterPastZ) {
  std::string error;
  EXPECT_EQ(UmlRootfsLetter(Letters("y"), &error), std::optional<char>('z'));
  EXPECT_EQ(UmlRootfsLetter(Letters("z"), &error), std::nullopt);
  EXPECT_THAT(error, HasSubstr("no disk letter"));
}

TEST(UmlShellOptionsTest, RootfsAndAppendNeedAScript) {
  EXPECT_THAT(ShellOptionsRefusal(true, true, true), IsEmpty());
  EXPECT_THAT(ShellOptionsRefusal(false, false, false), IsEmpty());
  EXPECT_THAT(ShellOptionsRefusal(false, true, false), HasSubstr("--e2e"));
  EXPECT_THAT(ShellOptionsRefusal(false, false, true), HasSubstr("--e2e"));
}

// An xfs disk made without the options would be a plain xfs, which fails
// nothing; only an xfs disk needs them.
TEST(UmlXfsOptionsTest, AnXfsDiskNeedsTheOptions) {
  UmlDisk xfs = {
      .letter = 'b', .fstype = "xfs", .bytes = 1, .mkfs_options = {}};
  UmlDisk ext4 = {
      .letter = 'b', .fstype = "ext4", .bytes = 1, .mkfs_options = {}};
  EXPECT_THAT(XfsOptionsRefusal(xfs, ""), HasSubstr("--mkfs-xfs-options"));
  EXPECT_THAT(XfsOptionsRefusal(xfs, "-i,exchange=1"), IsEmpty());
  EXPECT_THAT(XfsOptionsRefusal(ext4, ""), IsEmpty());
}

TEST(UmlGuestWordsTest, TheWordsAreRunQemusInOrder) {
  EXPECT_THAT(UmlGuestWords("x.sh", 'c', "a=1  b=2 ", ""),
              ::testing::ElementsAre("dcfs_test=x.sh", "dcfs_rootfs=/dev/vdc",
                                     "a=1", "b=2"));
  EXPECT_THAT(UmlGuestWords("x.sh", '\0', "", ""),
              ::testing::ElementsAre("dcfs_test=x.sh"));
  EXPECT_THAT(UmlGuestWords("", '\0', "   ", ""), IsEmpty());
}

// F1560: the filter of `bazel test --test_filter` comes last, as it does in
// run-qemu.sh's line.
TEST(UmlGuestWordsTest, ATestFilterWordIsTheLast) {
  EXPECT_THAT(UmlGuestWords("", '\0', "a=1", "GTEST_FILTER=A.B"),
              ::testing::ElementsAre("a=1", "GTEST_FILTER=A.B"));
  EXPECT_THAT(UmlGuestWords("", '\0', "", "GTEST_FILTER=A.B"),
              ::testing::ElementsAre("GTEST_FILTER=A.B"));
}

// A time-travel=ext guest's disks, its rootfs among them, are virtio devices:
// a ubd word as well would put a second device on the same image.
TEST(UmlUbdWordTest, OnlyAGuestWithoutTimeTravelExtGetsOne) {
  EXPECT_THAT(UmlUbdWord(false, 'a', "/x/vda.img"),
              ::testing::Optional(std::string("ubd0=/x/vda.img")));
  EXPECT_THAT(UmlUbdWord(false, 'c', "/x/vdc.img"),
              ::testing::Optional(std::string("ubd2=/x/vdc.img")));
  EXPECT_EQ(UmlUbdWord(true, 'c', "/x/vdc.img"), std::nullopt);
}

TEST(UmlCopyTest, ACopyIsWritableAndEqual) {
  std::string dir = ::testing::TempDir();
  std::string from = dir + "/copy_from.img";
  std::string to = dir + "/copy_to.img";
  {
    std::ofstream(from, std::ios::binary) << "disk";
  }
  std::filesystem::permissions(from, std::filesystem::perms::owner_read);
  std::string error;
  ASSERT_TRUE(UmlCopyDiskImage(from, to, &error)) << error;
  std::ifstream in(to, std::ios::binary);
  std::string text((std::istreambuf_iterator<char>(in)), {});
  EXPECT_EQ(text, "disk");
  EXPECT_NE(std::filesystem::status(to).permissions() &
                std::filesystem::perms::owner_write,
            std::filesystem::perms::none);
}

TEST(UmlCopyTest, AMissingSourceFailsAndSays) {
  std::string error;
  EXPECT_FALSE(UmlCopyDiskImage(::testing::TempDir() + "/no_such.img",
                                ::testing::TempDir() + "/out.img", &error));
  EXPECT_THAT(error, HasSubstr("cannot copy the rootfs"));
}

TEST(UmlCopyTest, AMissingDestinationDirectoryFailsAndSays) {
  std::string from = ::testing::TempDir() + "/copy_src.img";
  {
    std::ofstream(from, std::ios::binary) << "disk";
  }
  std::string error;
  EXPECT_FALSE(
      UmlCopyDiskImage(from, ::testing::TempDir() + "/no/dir/out", &error));
  EXPECT_THAT(error, HasSubstr("cannot copy the rootfs"));
}

TEST(UmlCopyTest, AFailedWriteIsReportedWithItsCause) {
  std::string from = ::testing::TempDir() + "/copy_full_src.img";
  {
    std::ofstream(from, std::ios::binary) << "disk";
  }
  std::string error;
  EXPECT_FALSE(UmlCopyDiskImage(from, "/dev/full", &error));
  EXPECT_THAT(error, HasSubstr("cannot copy the rootfs"));
  EXPECT_THAT(error, HasSubstr("No space left"));
}

TEST(UmlCopyTest, ASourceThatCannotBeReadFails) {
  std::string error;
  EXPECT_FALSE(UmlCopyDiskImage(
      ::testing::TempDir(), ::testing::TempDir() + "/dir_copy.img", &error));
  EXPECT_THAT(error, HasSubstr("cannot copy the rootfs"));
}

TEST(UmlOptionsTest, AMissingRequiredOptionIsNamed) {
  EXPECT_THAT(UmlMissingOption({{"--label", "x"}, {"--provides", "f"}}),
              IsEmpty());
  EXPECT_THAT(UmlMissingOption({{"--label", "x"}, {"--provides", ""}}),
              HasSubstr("--provides"));
}

TEST(UmlNeedsTest, ATestWithNoRowNeedsNothing) {
  EXPECT_THAT(NeedsRefusal("//a:t", "//b:u | smp | x\n", "kernel_min_6_18 | y"),
              IsEmpty());
}

TEST(UmlNeedsTest, AProvidedNeedIsAccepted) {
  EXPECT_THAT(NeedsRefusal("//a:t", "//a:t | module_xfs | x\n",
                           "# c\nmodule_xfs | CONFIG_XFS_FS=y\n"),
              IsEmpty());
}

TEST(UmlNeedsTest, ANeedUmlLacksIsRefusedAndNamed) {
  std::string refusal =
      NeedsRefusal("//a:t", "//a:t | module_xfs | x\n//a:t | scsi | y\n",
                   "module_xfs | z\n");
  EXPECT_THAT(refusal, HasSubstr("//a:t needs scsi"));
  EXPECT_THAT(refusal, ::testing::Not(HasSubstr("module_xfs")));
}

TEST(UmlNeedsTest, AnotherTestsRowsAreNotThisTests) {
  EXPECT_THAT(NeedsRefusal("//a:t", "//a:tt | scsi | y\n", ""), IsEmpty());
}

// What only a time-travel=ext guest provides (uml_ext_provides.txt) is not
// provided to a plain or a time-travel guest, whose disks are ubdX.
TEST(UmlNeedsTest, AnExtOnlyNeedIsRefusedOffExtAndAcceptedOnExt) {
  std::string needs = "//a:t | virtio_disk_names | x\n";
  std::string general = "module_xfs | z\n";
  std::string ext = "virtio_disk_names | vdX\n";
  EXPECT_THAT(
      NeedsRefusal("//a:t", needs, UmlProvidesText(general, ext, false)),
      HasSubstr("//a:t needs virtio_disk_names, which UML does not"));
  EXPECT_THAT(NeedsRefusal("//a:t", needs, UmlProvidesText(general, ext, true)),
              IsEmpty());
}

TEST(UmlNeedsTest, AnExtGuestStillGetsTheGeneralNeeds) {
  EXPECT_THAT(NeedsRefusal("//a:t", "//a:t | module_xfs | x\n",
                           UmlProvidesText("module_xfs | z\n",
                                           "virtio_disk_names | v\n", true)),
              IsEmpty());
}

TEST(UmlTimeTravelTest, ATestThatNeedsRealTimeIsRefusedAndNamed) {
  std::string refusal = TimeTravelRefusal(
      "//a:t", "//a:t | module_xfs | x\n//a:t | real_time | y\n");
  EXPECT_THAT(refusal, HasSubstr("//a:t needs real_time"));
  EXPECT_THAT(refusal, HasSubstr("time-travel"));
}

TEST(UmlTimeTravelTest, ATestWithOtherNeedsOnlyIsAccepted) {
  EXPECT_THAT(TimeTravelRefusal("//a:t", "//a:t | module_xfs | x\n"),
              IsEmpty());
  EXPECT_THAT(TimeTravelRefusal("//a:t", ""), IsEmpty());
}

TEST(UmlTimeTravelTest, AnotherTestsRealTimeRowIsNotThisTests) {
  EXPECT_THAT(TimeTravelRefusal("//a:t", "//a:tt | real_time | y\n"),
              IsEmpty());
}

TEST(UmlTimeTravelTest, TheKernelGetsPlainTimeTravelOnlyWhenAsked) {
  // Plain `time-travel`, not `=inf-cpu` or `=ext:`: the guest's CPU time is
  // real, and nothing outside the guest schedules it.
  EXPECT_THAT(UmlKernelWords(true, false),
              ::testing::ElementsAre("time-travel"));
  EXPECT_THAT(UmlKernelWords(false, false), IsEmpty());
}

// DCFS_NOISY=1 (the weekly noisy job) is honoured as far as UML can: the
// kernel's writeback sysctls are left at its defaults by the word guest/init
// reads, as run-qemu.sh passes it. UML 6.18 has one CPU, so the second vCPU
// the QEMU run adds is not there.
TEST(UmlNoisyTest, TheNoisyKnobPutsTheWordOnTheKernelCommandLine) {
  EXPECT_THAT(UmlKernelWords(false, true),
              ::testing::ElementsAre("dcfs_noisy=1"));
  EXPECT_THAT(UmlKernelWords(true, true),
              ::testing::ElementsAre("time-travel", "dcfs_noisy=1"));
  auto get = [](std::string_view value) {
    return [value](std::string_view name) -> std::optional<std::string> {
      if (name == "DCFS_NOISY") return std::string(value);
      return std::nullopt;
    };
  };
  EXPECT_TRUE(UmlNoisyRequested(get("1")));
  EXPECT_FALSE(UmlNoisyRequested(get("0")));
  EXPECT_FALSE(UmlNoisyRequested(get("")));
  EXPECT_FALSE(
      UmlNoisyRequested([](std::string_view) { return std::nullopt; }));
  EXPECT_THAT(UnsupportedKnob(get("1")), IsEmpty());
}

std::optional<std::string> Env(
    const std::vector<std::pair<std::string, std::string>> &set,
    std::string_view name) {
  for (const auto &[key, value] : set) {
    if (key == name) return value;
  }
  return std::nullopt;
}

TEST(UmlKnobTest, ASetKnobIsRefusedAndNamed) {
  for (std::string knob :
       {"DCFS_SEED", "DCFS_FORCE_CPUS", "DCFS_MEM", "DCFS_WALFRAMES"}) {
    EXPECT_THAT(UnsupportedKnob([&](std::string_view name) {
                  return Env({{knob, "1"}}, name);
                }),
                HasSubstr(knob));
  }
}

TEST(UmlKnobTest, UnsetOrOffKnobsPass) {
  EXPECT_THAT(UnsupportedKnob([](std::string_view) { return std::nullopt; }),
              IsEmpty());
  EXPECT_THAT(
      UnsupportedKnob([](std::string_view name) {
        return Env(
            {{"DCFS_NOISY", "0"}, {"DCFS_WALFRAMES", "0"}, {"DCFS_SEED", ""}},
            name);
      }),
      IsEmpty());
}

TEST(UmlDiskTest, ASpecIsParsedAsRunQemuReadsIt) {
  UmlDisk disk;
  std::string error;
  ASSERT_TRUE(ParseUmlDisk("vdb:ext4:320M", &disk, &error)) << error;
  EXPECT_EQ(disk.letter, 'b');
  EXPECT_EQ(disk.fstype, "ext4");
  EXPECT_EQ(disk.bytes, 320ull << 20);
  EXPECT_THAT(disk.mkfs_options, IsEmpty());
  ASSERT_TRUE(
      ParseUmlDisk("vdc:ext4:64M:-O casefold -E encoding=utf8", &disk, &error))
      << error;
  EXPECT_THAT(disk.mkfs_options,
              ::testing::ElementsAre("-O", "casefold", "-E", "encoding=utf8"));
  ASSERT_TRUE(ParseUmlDisk("vdd:xfs:1G", &disk, &error)) << error;
  EXPECT_EQ(disk.bytes, 1ull << 30);
}

TEST(UmlDiskTest, ABadSpecIsRefusedAndSaysWhy) {
  UmlDisk disk;
  std::string error;
  EXPECT_FALSE(ParseUmlDisk("sda:ext4:64M", &disk, &error));
  EXPECT_THAT(error, HasSubstr("not a disk"));
  EXPECT_FALSE(ParseUmlDisk("vdb:ext4", &disk, &error));
  EXPECT_THAT(error, HasSubstr("not a disk"));
  EXPECT_FALSE(ParseUmlDisk("vdB:ext4:64M", &disk, &error));
  EXPECT_FALSE(ParseUmlDisk("vdb:ext4:lots", &disk, &error));
  EXPECT_THAT(error, HasSubstr("not a size"));
  EXPECT_FALSE(ParseUmlDisk("vdb:ext4:0", &disk, &error));
  EXPECT_FALSE(ParseUmlDisk("vdb:xfs:64M:-m crc=0", &disk, &error));
  EXPECT_THAT(error, HasSubstr("ext4 only"));
}

TEST(UmlDiskTest, SizesAreNumbersWithAnOptionalUnit) {
  EXPECT_EQ(ParseUmlSize("512"), 512u);
  EXPECT_EQ(ParseUmlSize("4K"), 4096u);
  EXPECT_EQ(ParseUmlSize("2M"), 2u << 20);
  EXPECT_EQ(ParseUmlSize("1G"), 1u << 30);
  EXPECT_EQ(ParseUmlSize(""), std::nullopt);
  EXPECT_EQ(ParseUmlSize("M"), std::nullopt);
  EXPECT_EQ(ParseUmlSize("1.5G"), std::nullopt);
}

// The guest decides it is a time-travel=ext guest by the word the runner puts
// first on the line (uml_guest.cc, StartAtFixedInstant): one constant.
TEST(UmlExtTest, TheFirstKernelWordIsTheOneTheGuestLooksFor) {
  EXPECT_THAT(UmlExtKernelWords("tt.sock", {"vu0.sock"}).front(),
              ::testing::StartsWith(kUmlTimeTravelExtWord));
}

// time-travel=ext: the words of the kernel's command line (row F1540). The
// guest's disk is the one virtio device (id 2, a block device) at the
// vhost-user socket, and the guest tests read the latencies from the line.
TEST(UmlExtTest, TheKernelWordsNameBothSocketsAndTheDiskLatencies) {
  EXPECT_THAT(UmlExtKernelWords("tt.sock", {"vu0.sock"}),
              ::testing::ElementsAre(
                  "time-travel=ext:tt.sock", "virtio_uml.device=vu0.sock:2",
                  "dcfs_disk_read_ns=1048576", "dcfs_disk_write_ns=2097152",
                  "dcfs_disk_flush_ns=4194304",
                  "sysctl.vm.dirty_background_bytes=10485760",
                  "sysctl.vm.dirty_bytes=20971520"));
}

// Each disk is a word of its own, in the order of the disks: the kernel
// registers the devices in the order of the words (vu_cmdline_set,
// arch/um/drivers/virtio_uml.c, Linux v6.18.0) and virtio_blk names them vda,
// vdb, ... in the order they are probed.
TEST(UmlExtTest, EachDiskIsAVirtioUmlDeviceWordInOrder) {
  EXPECT_THAT(UmlExtKernelWords("tt.sock", {"vu0.sock", "vu1.sock"}),
              ::testing::ElementsAre(
                  "time-travel=ext:tt.sock", "virtio_uml.device=vu0.sock:2",
                  "virtio_uml.device=vu1.sock:2", "dcfs_disk_read_ns=1048576",
                  "dcfs_disk_write_ns=2097152", "dcfs_disk_flush_ns=4194304",
                  "sysctl.vm.dirty_background_bytes=10485760",
                  "sysctl.vm.dirty_bytes=20971520"));
}

// The seed is one more word, at the end, and only when there is one.
TEST(UmlExtTest, ASeedIsTheLastKernelWord) {
  std::vector<std::string> words =
      UmlExtKernelWords("tt.sock", {"vu0.sock"}, "dcf5");
  EXPECT_EQ(words.back(), "dcfs_seed=dcf5");
  EXPECT_EQ(words.size(),
            UmlExtKernelWords("tt.sock", {"vu0.sock"}).size() + 1);
}

// The amounts of dirty memory that start and throttle writeback are fixed by
// the kernel's own command line (Linux v6.18 fs/proc/proc_sysctl.c,
// process_sysctl_arg: `sysctl.<name>=<value>`, applied before init runs), so
// that the writeback batches, and with them the disk requests, do not follow
// the guest's memory (test/qemu/README.md, "Disk request counts"). A noisy
// guest keeps the kernel's percentages.
TEST(UmlExtTest, TheDirtyAmountsAreFixedUnlessTheGuestIsNoisy) {
  EXPECT_THAT(UmlExtKernelWords("tt.sock", {"vu0.sock"}),
              ::testing::IsSupersetOf({"sysctl.vm.dirty_bytes=20971520",
                                       "sysctl.vm.dirty_background_bytes="
                                       "10485760"}));
  EXPECT_THAT(
      UmlExtKernelWords("tt.sock", {"vu0.sock"}, "", false, /*noisy=*/true),
      ::testing::Not(::testing::Contains(::testing::StartsWith("sysctl."))));
}

// A boot whose power is cut panics on a WARNING (panic_on_warn), which its
// console would hide; other boots do not.
TEST(UmlExtTest, ACutBootPanicsOnAWarning) {
  EXPECT_THAT(UmlExtKernelWords("tt.sock", {"vu0.sock"}, "dcf5",
                                /*cut_boot=*/true),
              ::testing::Contains("panic_on_warn=1"));
  EXPECT_THAT(UmlExtKernelWords("tt.sock", {"vu0.sock"}, "dcf5"),
              ::testing::Not(::testing::Contains("panic_on_warn=1")));
}

// Without a seed the guest takes the host's randomness, so its boots must
// differ; a log that is empty and boots that agree are each a problem. A
// different count of lines is a difference (the guest's I/O can split
// differently from boot to boot), so it is no problem.
TEST(UmlExtTest, UnseededBootsMustDifferInALine) {
  std::vector<std::string> log = {"TT-LOG a", "TT-LOG b"};
  EXPECT_THAT(UmlUnseededBootsProblem({log, {"TT-LOG a", "TT-LOG c"}}),
              IsEmpty());
  EXPECT_THAT(UmlUnseededBootsProblem({log, log}), HasSubstr("same bytes"));
  EXPECT_THAT(UmlUnseededBootsProblem({log, {"TT-LOG a"}}), IsEmpty());
  EXPECT_THAT(UmlUnseededBootsProblem({{}, {}}), HasSubstr("no TT-LOG"));
  EXPECT_THAT(UmlUnseededBootsProblem({log}), HasSubstr("fewer than two"));
}

// The seed options mean something only for a time-travel=ext guest, and
// --unseeded checks that boots differ, so it needs two of them.
TEST(UmlExtTest, SeedOptionsAreRefusedWhereTheyMeanNothing) {
  EXPECT_THAT(UmlSeedOptionsRefusal(true, "dcf5", false, 1), IsEmpty());
  EXPECT_THAT(UmlSeedOptionsRefusal(true, "", true, 2), IsEmpty());
  EXPECT_THAT(UmlSeedOptionsRefusal(true, "", false, 1), IsEmpty());
  EXPECT_THAT(UmlSeedOptionsRefusal(false, "", false, 1), IsEmpty());
  EXPECT_THAT(UmlSeedOptionsRefusal(false, "dcf5", false, 1),
              HasSubstr("--seed needs --time-travel=ext"));
  EXPECT_THAT(UmlSeedOptionsRefusal(false, "", true, 2),
              HasSubstr("--unseeded needs --time-travel=ext"));
  EXPECT_THAT(UmlSeedOptionsRefusal(true, "dcf5", true, 2),
              HasSubstr("excludes"));
  EXPECT_THAT(UmlSeedOptionsRefusal(true, "", true, 1),
              HasSubstr("--boots 2 or more"));
}

// A schedule is the controller's, so only a time-travel=ext guest has one.
TEST(UmlExtTest, ScheduleIsRefusedWhereThereIsNoController) {
  EXPECT_THAT(UmlScheduleOptionsRefusal(true, "order 1 before 2"), IsEmpty());
  EXPECT_THAT(UmlScheduleOptionsRefusal(true, ""), IsEmpty());
  EXPECT_THAT(UmlScheduleOptionsRefusal(false, ""), IsEmpty());
  EXPECT_THAT(UmlScheduleOptionsRefusal(false, "order 1 before 2"),
              HasSubstr("--schedule needs --time-travel=ext"));
}

// The request log is the host's, and is on or off: any other word is a typo.
TEST(UmlExtTest, TheRequestLogOptionIsOneAndNeedsTheHost) {
  EXPECT_THAT(UmlRequestLogOptionRefusal(true, "1"), IsEmpty());
  EXPECT_THAT(UmlRequestLogOptionRefusal(true, ""), IsEmpty());
  EXPECT_THAT(UmlRequestLogOptionRefusal(false, ""), IsEmpty());
  EXPECT_THAT(UmlRequestLogOptionRefusal(true, "0"), HasSubstr("'0' is not 1"));
  EXPECT_THAT(UmlRequestLogOptionRefusal(true, "yes"),
              HasSubstr("'yes' is not 1"));
  EXPECT_THAT(UmlRequestLogOptionRefusal(false, "1"),
              HasSubstr("--time-travel-request-log needs --time-travel=ext"));
}

// --expect checks the numbers of a deterministic guest: with the request log
// and two boots, and a build to name the rows.
TEST(UmlExtTest, TheExpectOptionsGoTogetherAndNeedTheLogAndTwoBoots) {
  EXPECT_THAT(UmlExpectOptionsRefusal("", "", false, 1), IsEmpty());
  EXPECT_THAT(UmlExpectOptionsRefusal("f", "plain", true, 2), IsEmpty());
  EXPECT_THAT(UmlExpectOptionsRefusal("f", "", true, 2),
              HasSubstr("--expect and --build go together"));
  EXPECT_THAT(UmlExpectOptionsRefusal("", "plain", true, 2),
              HasSubstr("--expect and --build go together"));
  EXPECT_THAT(UmlExpectOptionsRefusal("f", "plain", false, 2),
              HasSubstr("--expect needs --time-travel-request-log"));
  EXPECT_THAT(UmlExpectOptionsRefusal("f", "plain", true, 1),
              HasSubstr("--boots of 2 or more"));
}

constexpr std::uint64_t kAnEpochNs = 7;

UmlHostCommand ACommand() {
  return {.program = "/h",
          .time_travel_socket = "tt.sock",
          .vhost_user_sockets = {"a.sock", "b.sock"},
          .images = {"a.img", "b.img"},
          .epoch_ns = kAnEpochNs,
          .schedule = "",
          .request_log = false,
          .boot = 1};
}

// The host's command line is what the runner starts it with: the request log
// reaches it, with the boot's number, only when asked for.
TEST(UmlExtTest, TheHostCommandCarriesTheRequestLogAndTheBoot) {
  EXPECT_THAT(UmlTimeTravelHostArguments(ACommand()),
              ElementsAre("/h", "--tt=tt.sock", "--vu=a.sock,b.sock",
                          "--image=a.img,b.img", "--latency_read_ns=1048576",
                          "--latency_write_ns=2097152",
                          "--latency_flush_ns=4194304", "--epoch=7"));
  UmlHostCommand logged = ACommand();
  logged.request_log = true;
  logged.boot = 2;
  logged.schedule = "order 1 before 0";
  EXPECT_THAT(
      UmlTimeTravelHostArguments(logged),
      ElementsAre("/h", "--tt=tt.sock", "--vu=a.sock,b.sock",
                  "--image=a.img,b.img", "--latency_read_ns=1048576",
                  "--latency_write_ns=2097152", "--latency_flush_ns=4194304",
                  "--epoch=7", "--schedule=order 1 before 0", "--request_log",
                  "--request_log_boot=2"));
}

// The host is told the file to keep its progress in only when there is one.
TEST(UmlExtTest, TheHostCommandNamesTheProgressFile) {
  UmlHostCommand command = ACommand();
  command.progress_file = "d/progress";
  EXPECT_THAT(
      UmlTimeTravelHostArguments(command),
      ElementsAre("/h", "--tt=tt.sock", "--vu=a.sock,b.sock",
                  "--image=a.img,b.img", "--latency_read_ns=1048576",
                  "--latency_write_ns=2097152", "--latency_flush_ns=4194304",
                  "--epoch=7", "--progress=d/progress"));
}

// A tt-bound line the target did not declare is a failure of a guest that is
// ended at its limit too (HangFailureReason), and a declared one is not.
TEST(UmlVerdictTest, AnUndeclaredTtBoundLineFailsAHungGuestToo) {
  std::string line =
      "tt-bound: spin pid 7: 4000000 syscalls without a step, last nr=21 "
      "ret=-2";
  UmlVerdict undeclared;
  undeclared.Feed("[ RUN      ] A.B");
  undeclared.Feed(line);
  EXPECT_TRUE(undeclared.UndeclaredBound());
  EXPECT_THAT(undeclared.HangFailureReason(false),
              HasSubstr("not declared to spin"));
  UmlVerdict declared;
  declared.ExpectBound("spin");
  declared.Feed("[ RUN      ] A.B");
  declared.Feed(line);
  EXPECT_FALSE(declared.UndeclaredBound());
  EXPECT_EQ(declared.HangFailureReason(false), "");
}

// The coverage disk is outside the host's schedule and log: the flag says how
// many of the last disks are.
TEST(UmlExtTest, TheHostCommandNamesTheDisksOutsideTheSchedule) {
  UmlHostCommand command = ACommand();
  command.unscheduled_disks = 1;
  EXPECT_THAT(
      UmlTimeTravelHostArguments(command),
      ElementsAre("/h", "--tt=tt.sock", "--vu=a.sock,b.sock",
                  "--image=a.img,b.img", "--latency_read_ns=1048576",
                  "--latency_write_ns=2097152", "--latency_flush_ns=4194304",
                  "--epoch=7", "--unscheduled_disks=1"));
}

// The guest's clock counts in steps of 256 ns (TIMER_MULTIPLIER,
// arch/um/include/linux/time-internal.h), so a request's latency is a whole
// number of steps: then the same request takes the same time every time.
TEST(UmlExtTest, TheLatenciesAreWholeStepsOfTheGuestsClock) {
  constexpr std::uint64_t kClockStepNs = 256;
  EXPECT_EQ(kUmlExtDiskLatencies.read_ns % kClockStepNs, 0u);
  EXPECT_EQ(kUmlExtDiskLatencies.write_ns % kClockStepNs, 0u);
  EXPECT_EQ(kUmlExtDiskLatencies.flush_ns % kClockStepNs, 0u);
}

// What fails a boot: the guest's own reason first, else a time-travel host
// that did not exit 0 (wait statuses as waitpid(2) gives them).
TEST(UmlExtTest, ABootFailsWhenTheHostDoesNotExitCleanly) {
  constexpr int kExitedOk = 0;
  constexpr int kExitedOne = 1 << 8;
  constexpr int kKilledBySigkill = 9;
  EXPECT_THAT(UmlRunFailureReason("", std::nullopt), IsEmpty());
  EXPECT_THAT(UmlRunFailureReason("", kExitedOk), IsEmpty());
  EXPECT_THAT(UmlRunFailureReason("", kExitedOne),
              HasSubstr("time-travel host failed (wait status 256)"));
  EXPECT_THAT(UmlRunFailureReason("", kKilledBySigkill),
              HasSubstr("time-travel host failed"));
  EXPECT_THAT(UmlRunFailureReason("", -1), HasSubstr("time-travel host"));
  EXPECT_EQ(UmlRunFailureReason("kernel failure", kExitedOne),
            "kernel failure");
}

// --- A boot the host cut as scheduled (row F1540 b2) ---------------------

constexpr int kExitedCut = kUmlHostCutExitStatus << 8;
// UML's end after a panic (panic=-1): any status; this one is SIGABRT's.
constexpr int kKilledByAbort = 6;

// The console of a cut boot: `lines`, then the dead-link panic and its
// trace. No MEM line: init prints it at the end, which a cut boot never
// reaches.
UmlVerdict CutConsole(const std::vector<std::string> &lines,
                      UmlMode mode = UmlMode::kUnit) {
  UmlVerdict verdict(mode);
  for (const std::string &line : lines) verdict.Feed(line);
  verdict.Feed(absl::StrCat("Kernel panic - not syncing: ", kUmlDeadLinkPanic));
  verdict.Feed("Call Trace:");
  return verdict;
}

std::string CutReason(const UmlVerdict &verdict) {
  return UmlBootFailureReason(verdict, kKilledByAbort, kExitedCut);
}

TEST(UmlCutBootTest, AnArmedTestCutOnTheDeadLinkPasses) {
  EXPECT_THAT(CutReason(CutConsole({std::string(kUmlCutArmedMarker)})),
              IsEmpty());
  // A shell-mode guest that never printed ALL-TESTS-PASSED: it was cut.
  EXPECT_THAT(
      CutReason(CutConsole({std::string(kUmlCutArmedMarker)}, UmlMode::kShell)),
      IsEmpty());
}

// S1: a cut before the test reached the request it names is too early.
TEST(UmlCutBootTest, ACutBeforeTheTestArmedItFails) {
  EXPECT_THAT(CutReason(CutConsole({})),
              HasSubstr("the cut fired before the test armed it"));
  // The marker after the panic is no arming.
  UmlVerdict late = CutConsole({});
  late.Feed(std::string(kUmlCutArmedMarker));
  EXPECT_THAT(CutReason(late),
              HasSubstr("the cut fired before the test armed it"));
}

TEST(UmlCutBootTest, AFailureBeforeTheCutFailsTheCutBoot) {
  std::string armed(kUmlCutArmedMarker);
  // C2: gtest's lines, the first of two FAILED lines named.
  EXPECT_EQ(CutReason(CutConsole({armed, "[  FAILED  ] Durability.First",
                                  "[  FAILED  ] Durability.Second"})),
            "[  FAILED  ] Durability.First");
  EXPECT_EQ(CutReason(CutConsole({armed, "guest/cut_test.cc:42: Failure"})),
            "guest/cut_test.cc:42: Failure");
  // C3: the test ended before the cut, whatever its status.
  EXPECT_THAT(CutReason(CutConsole({armed, "DCFS-TEST-EXIT=0"})),
              HasSubstr("ended before the cut: DCFS-TEST-EXIT=0"));
  EXPECT_THAT(CutReason(CutConsole({armed, "TEST-FAILED"}, UmlMode::kShell)),
              HasSubstr("TEST-FAILED"));
  EXPECT_THAT(
      CutReason(CutConsole({armed, "DCFS-INVARIANT-VIOLATION dirty set"})),
      HasSubstr("dcfs invariant violated"));
}

// Only the dead-link panic is the cut's: another kernel failure first, or
// none at all, fails.
TEST(UmlCutBootTest, OnlyTheDeadLinkPanicIsForgiven) {
  std::string armed(kUmlCutArmedMarker);
  EXPECT_THAT(CutReason(CutConsole({armed, "BUG: kernel NULL pointer"})),
              HasSubstr("kernel failure in the guest: BUG: kernel NULL"));
  UmlVerdict no_panic;
  no_panic.Feed(armed);
  EXPECT_THAT(CutReason(no_panic),
              HasSubstr("did not panic on the dead time-travel link"));
}

// A boot whose host did not cut is judged as any other.
TEST(UmlCutBootTest, ABootNotCutIsJudgedAsBefore) {
  UmlVerdict verdict = CutConsole({std::string(kUmlCutArmedMarker)});
  EXPECT_THAT(UmlBootFailureReason(verdict, kKilledByAbort, 0),
              HasSubstr("no MEM line"));
  EXPECT_TRUE(UmlHostCut(kExitedCut));
  EXPECT_FALSE(UmlHostCut(0));
  EXPECT_FALSE(UmlHostCut(std::nullopt));
  EXPECT_FALSE(UmlHostCut(kUmlHostCutExitStatus));  // killed by signal 3
}

TEST(UmlCutBootTest, ACutBootMustBeFollowedByABoot) {
  EXPECT_THAT(UmlCutBootsProblem({}), IsEmpty());
  EXPECT_THAT(UmlCutBootsProblem({true, false}), IsEmpty());
  EXPECT_THAT(UmlCutBootsProblem({false, true}),
              HasSubstr("boot 2 was cut, and no boot after it"));
}

// The virtio devices are /dev/vda, vdb, ...: a test's disks must be the first
// ones in order with no gap, at most kUmlExtMaxDisks of them with the rootfs
// image, which is the next device after them.
TEST(UmlExtTest, TheDisksAreTheFirstFewVirtioDevices) {
  constexpr std::uint64_t kBytes = std::uint64_t{1} << 20;
  UmlDisk first = {.letter = 'a', .fstype = "ext4", .bytes = kBytes};
  UmlDisk second = {.letter = 'b', .fstype = "ext4", .bytes = kBytes};
  UmlDisk third = {.letter = 'c', .fstype = "ext4", .bytes = kBytes};
  UmlDisk fourth = {.letter = 'd', .fstype = "ext4", .bytes = kBytes};
  EXPECT_THAT(UmlExtDiskRefusal({first}, false), IsEmpty());
  EXPECT_THAT(UmlExtDiskRefusal({}, false), IsEmpty());
  EXPECT_THAT(UmlExtDiskRefusal({first, second}, false), IsEmpty());
  EXPECT_THAT(UmlExtDiskRefusal({second, first}, false), IsEmpty());
  EXPECT_THAT(UmlExtDiskRefusal({first, second, third}, false), IsEmpty());
  EXPECT_THAT(UmlExtDiskRefusal({first, second, third, fourth}, false),
              HasSubstr("at most 3 disks"));
  EXPECT_THAT(UmlExtDiskRefusal({second}, false), HasSubstr("vda"));
  EXPECT_THAT(UmlExtDiskRefusal({first, third}, false), HasSubstr("vdb"));
  EXPECT_THAT(UmlExtDiskRefusal({first, first}, false), HasSubstr("twice"));
  // The rootfs image is the next device after the test's disks, and counts
  // against the cap.
  EXPECT_THAT(UmlExtDiskRefusal({}, true), IsEmpty());
  EXPECT_THAT(UmlExtDiskRefusal({first}, true), IsEmpty());
  EXPECT_THAT(UmlExtDiskRefusal({first, second}, true), IsEmpty());
  EXPECT_THAT(UmlExtDiskRefusal({second, first}, true), IsEmpty());
  EXPECT_THAT(UmlExtDiskRefusal({first, second, third}, true),
              HasSubstr("at most 3 disks"));
  EXPECT_THAT(UmlExtDiskRefusal({first, second, third}, true),
              HasSubstr("rootfs"));
  EXPECT_THAT(UmlExtDiskRefusal({second}, true), HasSubstr("vda"));
}

TEST(UmlExtTest, TheVerdictKeepsTheTimeLogLinesInOrder) {
  UmlVerdict verdict;
  verdict.Feed("boot: kernel");
  verdict.Feed("TT-LOG write offset=0 done_ns=5");
  verdict.Feed("TT-LOG read offset=0 done_ns=9\r");
  verdict.Feed("not TT-LOG");
  EXPECT_THAT(verdict.TimeLog(),
              ::testing::ElementsAre("TT-LOG write offset=0 done_ns=5",
                                     "TT-LOG read offset=0 done_ns=9"));
}

// Boots are deterministic when their logs are byte for byte the same, and a
// log that is empty proves nothing.
TEST(UmlExtTest, BootsAgreeOnlyWhenTheirNonEmptyLogsAreIdentical) {
  std::vector<std::string> log = {"TT-LOG a", "TT-LOG b"};
  EXPECT_THAT(UmlBootLogsDifference({log, log, log}), IsEmpty());
  EXPECT_THAT(UmlBootLogsDifference({log}), IsEmpty());
  EXPECT_THAT(UmlBootLogsDifference({log, {"TT-LOG a", "TT-LOG c"}}),
              HasSubstr("boot 2 line 2"));
  EXPECT_THAT(UmlBootLogsDifference({log, {"TT-LOG a"}}),
              HasSubstr("boot 2 has 1 lines"));
  EXPECT_THAT(UmlBootLogsDifference({{}, {}}), HasSubstr("no TT-LOG"));
  EXPECT_THAT(UmlBootLogsDifference({}), HasSubstr("no boots"));
}

// The host's request log is its standard error: the runner compares the
// boots on the TT- lines, without the boot's own number.
TEST(UmlExtTest, RequestLinesAreTheHostsLogWithoutTheBootNumber) {
  std::string text =
      "uml_time_travel_host: a message of the host's\n"
      "TT-REQ boot=2 index=0 disk=0 kind=read k=0 sector=0 bytes=4096 "
      "submit_ns=1 complete_ns=2\n"
      "TT-CUT boot=2 index=1 disk=0 kind=flush k=0 sector=0 bytes=0 "
      "submit_ns=3\n"
      "TT-ODD without a boot field\n";
  EXPECT_THAT(UmlRequestLines(text),
              ElementsAre("TT-REQ index=0 disk=0 kind=read k=0 sector=0 "
                          "bytes=4096 submit_ns=1 complete_ns=2",
                          "TT-CUT index=1 disk=0 kind=flush k=0 sector=0 "
                          "bytes=0 submit_ns=3",
                          "TT-ODD without a boot field"));
  EXPECT_THAT(UmlRequestLines(""), IsEmpty());
}

// Two boots that submit a request in a different split, as the first
// difference of the stress workload does, are not the same boot.
TEST(UmlExtTest, BootsAgreeOnlyWhenTheirRequestLinesAreIdentical) {
  std::vector<std::string> requests = {"TT-REQ a", "TT-REQ b"};
  EXPECT_THAT(UmlBootRequestsDifference({requests, requests}), IsEmpty());
  EXPECT_EQ(UmlBootRequestsDifference({requests, {"TT-REQ a", "TT-REQ c"}}),
            "boot 2 line 2 differs: 'TT-REQ c' against 'TT-REQ b'");
  EXPECT_EQ(UmlBootRequestsDifference({requests, {"TT-REQ a"}}),
            "boot 2 has 1 lines, boot 1 has 2");
  EXPECT_EQ(UmlBootRequestsDifference({{}, {}}),
            "boot 1 printed no TT-REQ lines");
  EXPECT_EQ(UmlBootRequestsDifference({}), "no boots to compare");
}

// What the runner fails a run of boots on once each boot passed: the request
// lines, and then the TT-LOG lines, which may differ with the requests equal.
TEST(UmlBootsTest, EqualRequestsAndDifferingLogsAreAProblemNamingTheLine) {
  std::vector<std::string> requests = {"TT-REQ a", "TT-REQ b"};
  EXPECT_EQ(UmlBootsDifference(
                {requests, requests},
                {{"TT-LOG x", "TT-LOG y"}, {"TT-LOG x", "TT-LOG z"}}, true),
            "the boots differ: boot 2 line 2 differs: 'TT-LOG z' against "
            "'TT-LOG y'");
  EXPECT_EQ(UmlBootsDifference({requests, requests},
                               {{"TT-LOG x"}, {"TT-LOG x"}}, true),
            "");
}

TEST(UmlBootsTest, DifferingRequestsAreAProblemNamingTheLine) {
  EXPECT_EQ(UmlBootsDifference({{"TT-REQ a", "TT-REQ b"}, {"TT-REQ a"}},
                               {{"TT-LOG x"}, {"TT-LOG x"}}, true),
            "the boots' requests differ: boot 2 has 1 lines, boot 1 has 2");
  EXPECT_THAT(UmlBootsDifference({{}, {}}, {{}, {}}, true),
              HasSubstr("boot 1 printed no TT-REQ lines"));
}

// A shell test logs no TT-LOG lines: its equal requests are its whole log. A
// boot that logged against one that did not is not the same boot.
TEST(UmlBootsTest, NoBootLoggingIsFineButOneThatLoggedAloneIsADifference) {
  std::vector<std::string> requests = {"TT-REQ a"};
  EXPECT_EQ(UmlBootsDifference({requests, requests}, {{}, {}}, true), "");
  EXPECT_THAT(
      UmlBootsDifference({requests, requests}, {{}, {"TT-LOG x"}}, true),
      HasSubstr("boot 1 printed no TT-LOG lines"));
  EXPECT_THAT(
      UmlBootsDifference({requests, requests}, {{"TT-LOG x"}, {}}, true),
      HasSubstr("boot 2 has 0 lines, boot 1 has 1"));
}

TEST(UmlBootsTest, WithoutRequestsTheLogsMustExistAndAgree) {
  EXPECT_THAT(UmlBootsDifference({}, {{}, {}}, false),
              HasSubstr("boot 1 printed no TT-LOG lines"));
  EXPECT_EQ(UmlBootsDifference({}, {{"TT-LOG x"}, {"TT-LOG x"}}, false), "");
  EXPECT_THAT(UmlBootsDifference({}, {{"TT-LOG x"}, {"TT-LOG y"}}, false),
              HasSubstr("the boots differ: boot 2 line 1 differs"));
}

// The problem with the skips of consoles `boots` (one text per boot, joined as
// the runner joins them) against `expected`, as run-qemu.sh's list gives it.
std::string SkipsProblem(std::string_view expected,
                         const std::vector<std::string_view> &boots,
                         std::vector<std::string> *notes = nullptr) {
  SkipReport seen;
  for (std::string_view text : boots) {
    UmlVerdict verdict;
    for (std::string_view line :
         absl::StrSplit(text, '\n', absl::SkipEmpty())) {
      verdict.Feed(absl::StrCat(line, "\r"));
    }
    seen.insert(seen.end(), verdict.Skips().begin(), verdict.Skips().end());
  }
  return UmlSkipsProblem(expected, seen, notes);
}

TEST(UmlSkipsTest, NoSkipAndNothingExpectedPasses) {
  EXPECT_EQ(SkipsProblem("", {Passed()}), "");
}

TEST(UmlSkipsTest, AnUnexpectedSkipFailsWithTheGuestsReason) {
  EXPECT_THAT(SkipsProblem("", {Passed("TEST nfs_btrfs SKIP (not btrfs)\n")}),
              AllOf(HasSubstr("skipped but not in expected_skips: nfs_btrfs "
                              "(not btrfs)"),
                    HasSubstr("skipped checks differ from expected_skips")));
}

TEST(UmlSkipsTest, AnUnexpectedSkipFailsBesideAnExpectedOne) {
  EXPECT_THAT(SkipsProblem("a", {Passed("TEST a SKIP (r)\nTEST b SKIP (s)\n")}),
              HasSubstr("skipped but not in expected_skips: b (s)"));
}

TEST(UmlSkipsTest, AnExpectedSkipThatNeverAppearsFails) {
  EXPECT_THAT(SkipsProblem("a,b", {Passed("TEST a SKIP (r)\n")}),
              HasSubstr("in expected_skips but not skipped: b"));
}

TEST(UmlSkipsTest, TheExactSetPasses) {
  EXPECT_EQ(SkipsProblem("b,a", {Passed("TEST a SKIP (r)\nTEST b SKIP (s)\n")}),
            "");
}

TEST(UmlSkipsTest, ASkipPrintedTwiceIsOneSkipAndNamedOnce) {
  EXPECT_EQ(SkipsProblem("a", {Passed("TEST a SKIP (r)\nTEST a SKIP (r)\n")}),
            "");
  std::string problem =
      SkipsProblem("", {Passed("TEST a SKIP (r)\nTEST a SKIP (r)\n")});
  EXPECT_EQ(problem.find("not in expected_skips: a"),
            problem.rfind("not in expected_skips: a"));
}

TEST(UmlSkipsTest, EveryBootIsJudged) {
  EXPECT_THAT(SkipsProblem("a", {Passed("TEST a SKIP (r)\n"),
                                 Passed("TEST a SKIP (r)\nTEST c SKIP (t)\n")}),
              HasSubstr("skipped but not in expected_skips: c (t)"));
}

TEST(UmlSkipsTest, ACheckSkippedInAnyBootIsSkipped) {
  EXPECT_EQ(SkipsProblem("a", {Passed(), Passed("TEST a SKIP (r)\n")}), "");
  EXPECT_THAT(SkipsProblem("a", {Passed(), Passed()}),
              HasSubstr("in expected_skips but not skipped: a"));
}

TEST(UmlSkipsTest, AMayPassNameMaySkipOrNot) {
  std::vector<std::string> notes;
  EXPECT_EQ(SkipsProblem("?a", {Passed("TEST a SKIP (r)\n")}, &notes), "");
  EXPECT_THAT(notes, IsEmpty());
  EXPECT_EQ(SkipsProblem("?a", {Passed()}, &notes), "");
  EXPECT_THAT(notes, ElementsAre("listed as may pass, and did not skip: a"));
}

TEST(UmlSkipsTest, AGtestSkipCountsAsRunQemuShCountsIt) {
  EXPECT_THAT(
      SkipsProblem("", {Passed("[  SKIPPED ] Suite.Case (3 ms)\n"
                               "[  SKIPPED ] 1 test, listed below:\n")}),
      HasSubstr("skipped but not in expected_skips: Suite.Case (3 ms)"));
  EXPECT_EQ(SkipsProblem("Suite.Case",
                         {Passed("\x1b[0;33m[  SKIPPED ] \x1b[mSuite.Case\n")}),
            "");
}

TEST(UmlSkipsTest, ALineThatOnlyMentionsASkipIsNotOne) {
  EXPECT_EQ(SkipsProblem("", {Passed("TEST a SKIPPED-ish\nTEST a PASS\n")}),
            "");
}

// What a boot measured: its TT-LOG lines as step, unit and value rows, the
// totals of its TT-REQ lines by disk and kind, and the daemon's counts from
// its COST-DAEMON line.
TEST(UmlMeasurementsTest, LogLinesAreRowsWithTheirUnitOrCount) {
  EXPECT_THAT(UmlMeasurements({"TT-LOG cancel_inventory create 20 ms",
                               "TT-LOG cancel ls-sigint-reads 136",
                               "TT-LOG cancel find-sigkill-reads none"},
                              {}, ""),
              ElementsAre("create | ms | 20", "ls-sigint-reads | count | 136",
                          "find-sigkill-reads | count | none"));
}

TEST(UmlMeasurementsTest, RequestsAreTotalledByDiskAndKind) {
  EXPECT_THAT(UmlMeasurements(
                  {},
                  {"TT-REQ index=0 disk=1 kind=read k=0 sector=0 bytes=4096 "
                   "submit_ns=1 complete_ns=2",
                   "TT-REQ index=1 disk=1 kind=read k=1 sector=80 bytes=512 "
                   "submit_ns=1 complete_ns=2",
                   "TT-REQ index=2 disk=0 kind=flush k=0 sector=0 bytes=0 "
                   "submit_ns=1 complete_ns=2",
                   "TT-HELD index=3 disk=0 kind=write k=0 sector=0 bytes=512 "
                   "submit_ns=1"},
                  ""),
              ElementsAre("disk1-read | runs | 2", "disk1-read | bytes | 4608",
                          "disk0-flush | runs | 1", "disk0-flush | bytes | 0"));
}

// NOLINTBEGIN(cppcoreguidelines-avoid-magic-numbers): sectors, sizes and
// instants of canned request traces, the values being the test.

// A TT-REQ line of a disk's write (or read) at a virtual instant.
std::string Piece(int index, std::string_view kind, std::uint64_t sector,
                  std::uint64_t bytes, std::uint64_t submit_ns) {
  return absl::StrCat("TT-REQ boot=1 index=", index, " disk=1 kind=", kind,
                      " k=", index, " sector=", sector, " bytes=", bytes,
                      " submit_ns=", submit_ns, " complete_ns=", submit_ns + 9);
}

// The pieces of the one write of 7856 sectors from sector 45744 that CI and
// the executors cut differently (cancel_inventory_test_uml, `disk1-write`:
// 837 on the executors, 838 on two CI hosts): where the block layer cuts a
// write follows where the guest's pages happen to lie, not what was written.
std::vector<std::string> Cut(const std::vector<std::uint64_t> &sectors,
                             std::uint64_t first, std::uint64_t submit_ns) {
  std::vector<std::string> lines;
  for (std::uint64_t count : sectors) {
    lines.push_back(Piece(static_cast<int>(lines.size()), "write", first,
                          count * 512, submit_ns));
    first += count;
  }
  return lines;
}

TEST(UmlMeasurementsTest, TheCutsOfOneWriteCountOnce) {
  std::vector<std::vector<std::uint64_t>> cuts = {
      {2032, 1760, 2032, 2032},        // the executors
      {2032, 1408, 2032, 2032, 352},   // a CI host
      {456, 2032, 2032, 1568, 1536}};  // the other CI host (7624 sectors)
  for (const std::vector<std::uint64_t> &cut : cuts) {
    EXPECT_THAT(UmlMeasurements({}, Cut(cut, 45744, 100), ""),
                ElementsAre("disk1-write | runs | 1",
                            testing::StartsWith("disk1-write | bytes | ")));
  }
}

// A write submitted at two instants is two, whatever its cuts: the guest
// chose to submit it twice.
TEST(UmlMeasurementsTest, AWriteSubmittedAtTwoInstantsCountsTwice) {
  std::vector<std::string> lines = Cut({2032, 1000}, 0, 100);
  lines.push_back(Piece(9, "write", 3032, 512, 200));
  EXPECT_THAT(
      UmlMeasurements({}, lines, ""),
      ElementsAre("disk1-write | runs | 2", "disk1-write | bytes | 1552896"));
}

TEST(UmlMeasurementsTest, TwoSeparateRunsAtOneInstantCountTwice) {
  std::vector<std::string> lines = Cut({100, 100}, 0, 100);
  for (const std::string &line : Cut({100}, 500, 100)) lines.push_back(line);
  EXPECT_THAT(
      UmlMeasurements({}, lines, ""),
      ElementsAre("disk1-write | runs | 2", "disk1-write | bytes | 153600"));
}

// Writes that overlap are not one run: neither continues the other.
TEST(UmlMeasurementsTest, OverlappingWritesAreNotJoined) {
  EXPECT_THAT(
      UmlMeasurements(
          {},
          {Piece(0, "write", 0, 4096, 100), Piece(1, "write", 4, 4096, 100)},
          ""),
      ElementsAre("disk1-write | runs | 2", "disk1-write | bytes | 8192"));
}

// The count follows continuity, not the order of the log: another writer's
// lines between the pieces, or the pieces in reverse, change nothing.
TEST(UmlMeasurementsTest, TheOrderOfTheLogDoesNotChangeTheCount) {
  std::vector<std::string> run = Cut({8, 8, 8}, 0, 100);
  std::vector<std::string> other = Cut({16}, 1000, 100);
  std::vector<std::string> mixed = {run[2], other[0], run[0], run[1]};
  EXPECT_THAT(
      UmlMeasurements({}, mixed, ""),
      ElementsAre("disk1-write | runs | 2", "disk1-write | bytes | 20480"));
}

// A read, a write and a flush at one instant do not join each other, and the
// flushes of one instant stay as many as they are.
TEST(UmlMeasurementsTest, KindsAndFlushesAreNotJoined) {
  EXPECT_THAT(
      UmlMeasurements(
          {},
          {Piece(0, "read", 0, 512, 100), Piece(1, "write", 1, 512, 100),
           Piece(2, "flush", 0, 0, 100), Piece(3, "flush", 0, 0, 100)},
          ""),
      ElementsAre("disk1-read | runs | 1", "disk1-read | bytes | 512",
                  "disk1-write | runs | 1", "disk1-write | bytes | 512",
                  "disk1-flush | runs | 2", "disk1-flush | bytes | 0"));
}

// NOLINTEND(cppcoreguidelines-avoid-magic-numbers)

TEST(UmlMeasurementsTest, TheLogComesBeforeTheRequests) {
  EXPECT_THAT(UmlMeasurements({"TT-LOG t s 1 ms"},
                              {"TT-REQ index=0 disk=0 kind=write k=0 sector=0 "
                               "bytes=512 submit_ns=1 complete_ns=2"},
                              ""),
              ElementsAre("s | ms | 1", "disk0-write | runs | 1",
                          "disk0-write | bytes | 512"));
}

// A line that is not "TT-LOG <test> <step> <value>" stays a row that cannot
// match any expectation, so that it fails the comparison.
TEST(UmlMeasurementsTest, AShortLogLineIsAnUnparsedRow) {
  EXPECT_THAT(UmlMeasurements({"TT-LOG cancel ls"}, {}, ""),
              ElementsAre("unparsed | line | TT-LOG cancel ls"));
}

// A TT-REQ line with no disk, kind or bytes still counts, under "?" and 0.
TEST(UmlMeasurementsTest, ARequestLacksAFieldAndIsCountedUnderAQuestionMark) {
  EXPECT_THAT(UmlMeasurements({}, {"TT-REQ index=0 kind=read bytes=512"}, ""),
              ElementsAre("disk?-read | runs | 1", "disk?-read | bytes | 512"));
  EXPECT_THAT(UmlMeasurements({}, {"TT-REQ index=0 disk=2 bytes=512"}, ""),
              ElementsAre("disk2-? | runs | 1", "disk2-? | bytes | 512"));
  EXPECT_THAT(UmlMeasurements({}, {"TT-REQ index=0 disk=2 kind=flush"}, ""),
              ElementsAre("disk2-flush | runs | 1", "disk2-flush | bytes | 0"));
}

// Every count of the COST-DAEMON line (the sum over the test's daemon
// starts), as rows of the step "daemon", in the line's order.
TEST(UmlMeasurementsTest, TheDaemonLineGivesEveryCountOfIt) {
  EXPECT_THAT(
      UmlMeasurements(
          {}, {},
          "COST-DAEMON daemon_backing_calls=7 daemon_requests_READ=3 "
          "daemon_steps=7 daemon_transactions=56"),
      ElementsAre("daemon | backing_calls | 7", "daemon | requests_READ | 3",
                  "daemon | steps | 7", "daemon | transactions | 56"));
}

// No COST-DAEMON line (a hung run never prints one), or one without a count,
// gives no row for it: the file's row for it then differs.
TEST(UmlMeasurementsTest, AMissingLineOrCountGivesNoRow) {
  EXPECT_THAT(UmlMeasurements({}, {}, ""), IsEmpty());
  EXPECT_THAT(UmlMeasurements({}, {}, "COST-DAEMON"), IsEmpty());
  EXPECT_THAT(UmlMeasurements({}, {}, "COST-DAEMON daemon_steps=7"),
              ElementsAre("daemon | steps | 7"));
}

TEST(UmlVerdictCostDaemonTest, TheLastLineWithCountsIsKept) {
  UmlVerdict none(UmlMode::kShell);
  none.Feed("TEST a PASS");
  EXPECT_EQ(none.CostDaemon(), "");
  UmlVerdict verdict(UmlMode::kShell);
  verdict.Feed("COST-DAEMON-FILES n=1\r");
  verdict.Feed("COST-DAEMON daemon_steps=1 daemon_transactions=2\r");
  verdict.Feed("COST-DAEMON daemon_steps=3 daemon_transactions=4");
  EXPECT_EQ(verdict.CostDaemon(),
            "COST-DAEMON daemon_steps=3 daemon_transactions=4");
}

constexpr std::string_view kExpected =
    "# a comment\n"
    "\n"
    "plain | create | ms | 20\n"
    "plain | disk1-read | runs | 7\n"
    "plain | disk2-read | runs | 100\n"
    "cost | daemon | steps | 7\n"
    "cost | daemon | transactions | 56\n"
    "max | disk2-read | runs | 100\n";

// The indexes of kPlainRows' rows that tests change.
constexpr std::size_t kCreate = 0;
constexpr std::size_t kDisk2Read = 2;
constexpr std::size_t kDaemonSteps = 3;

const absl::NoDestructor<std::vector<std::string>> kPlainRows(
    std::vector<std::string>{"create | ms | 20", "disk1-read | runs | 7",
                             "disk2-read | runs | 100", "daemon | steps | 7",
                             "daemon | transactions | 56"});

TEST(UmlExpectationTest, TheBuildsRowsMatchingIsNoProblem) {
  EXPECT_EQ(
      UmlExpectationProblem("f.expected", kExpected, "plain", (*kPlainRows)),
      "");
}

TEST(UmlExpectationTest, ADifferingRowIsPrintedAsTheLineToPaste) {
  std::vector<std::string> rows = (*kPlainRows);
  rows[kCreate] = "create | ms | 25";
  std::string problem =
      UmlExpectationProblem("f.expected", kExpected, "plain", rows);
  EXPECT_THAT(problem, HasSubstr("f.expected: build plain: 1 row differs"));
  EXPECT_THAT(problem, HasSubstr("; fix: paste the + lines in place of the - "
                                 "lines of f.expected"));
  EXPECT_THAT(problem, HasSubstr("; see test/qemu/README.md"));
  EXPECT_THAT(problem, HasSubstr("\n-plain | create | ms | 20\n"
                                 "+plain | create | ms | 25"));
  EXPECT_THAT(problem, Not(HasSubstr("disk1-read")));
}

TEST(UmlExpectationTest, AMeasuredRowTheFileLacksIsAPlusLineAlone) {
  std::vector<std::string> rows = (*kPlainRows);
  rows.emplace_back("new | ms | 3");
  std::string problem =
      UmlExpectationProblem("f.expected", kExpected, "plain", rows);
  EXPECT_THAT(problem, HasSubstr("1 row differs"));
  EXPECT_THAT(problem, HasSubstr("\n+plain | new | ms | 3"));
  EXPECT_THAT(problem, Not(HasSubstr("\n-")));
}

// A noisy run boots every target noisy, expected numbers or not: the guest's
// own verdicts are judged as always, but the rows of its expectation file are
// the quiet kernel's, to the request, and a noisy kernel's writeback changes
// them (CI run 50808140897: cancel_test_uml and cancel_inventory_test_uml,
// 3 of 3 noisy runs). They are judged in quiet runs only, and a noisy run
// says so.
TEST(UmlNoisyTest, ANoisyRunStillBootsNoisyAndDoesNotJudgeTheRows) {
  auto noisy = [](std::string_view name) -> std::optional<std::string> {
    if (name == "DCFS_NOISY") return "1";
    return std::nullopt;
  };
  EXPECT_TRUE(UmlNoisyRequested(noisy));
  std::vector<std::string> rows = {"create | ms | 999"};
  EXPECT_THAT(UmlExpectationProblem("f", kExpected, "plain", rows),
              HasSubstr("differ"));
  EXPECT_EQ(UmlExpectationProblem("f", kExpected, "plain", rows, true), "");
  EXPECT_THAT(UmlRowsNotJudgedNote(true), HasSubstr("noisy"));
  EXPECT_EQ(UmlRowsNotJudgedNote(false), "");
}

TEST(UmlExpectationTest, ARowNoLongerMeasuredIsAMinusLineAlone) {
  std::string problem = UmlExpectationProblem(
      "f.expected", kExpected, "plain",
      {"create | ms | 20", "disk2-read | runs | 100", "daemon | steps | 7",
       "daemon | transactions | 56"});
  EXPECT_THAT(problem, HasSubstr("\n-plain | disk1-read | runs | 7"));
  EXPECT_THAT(problem, Not(HasSubstr("\n+")));
}

TEST(UmlExpectationTest, SeveralDifferingRowsAreCounted) {
  EXPECT_THAT(
      UmlExpectationProblem("f", kExpected, "plain",
                            {"create | ms | 1", "disk1-read | runs | 2",
                             "disk2-read | runs | 100", "daemon | steps | 7",
                             "daemon | transactions | 56"}),
      HasSubstr("f: build plain: 2 rows differ"));
}

// Two rows of one step and metric cannot both be held to the file's one
// value: the second would pass unexamined.
TEST(UmlExpectationTest, AMeasuredRowPrintedTwiceIsRefused) {
  std::vector<std::string> rows = (*kPlainRows);
  rows.emplace_back("create | ms | 99");
  std::string problem =
      UmlExpectationProblem("f.expected", kExpected, "plain", rows);
  EXPECT_THAT(problem, HasSubstr("f.expected: the boot measured 'create | ms' "
                                 "twice"));
  EXPECT_THAT(problem, HasSubstr("; fix: make the guest print each step once"));
  EXPECT_THAT(problem, HasSubstr("; see test/qemu/README.md"));
}

TEST(UmlExpectationTest, PlainWithNoRowsIsRefusedWithTheRowsToAdd) {
  std::string problem = UmlExpectationProblem(
      "f.expected", "cost | daemon | steps | 7\n", "plain",
      {"create | ms | 20", "x | ms | 1", "daemon | steps | 7"});
  EXPECT_THAT(problem, HasSubstr("f.expected has no rows for build plain"));
  EXPECT_THAT(problem, HasSubstr("; fix: add these lines to f.expected"));
  EXPECT_THAT(problem, HasSubstr("\n+plain | create | ms | 20\n"
                                 "+plain | x | ms | 1"));
  EXPECT_THAT(problem, Not(HasSubstr("+plain | daemon")));
}

TEST(UmlExpectationTest, AnEmptyFileHasNoRowsForAnyBuild) {
  EXPECT_THAT(UmlExpectationProblem("f", "# nothing\n", "plain", {}),
              HasSubstr("f has no rows for build plain"));
  EXPECT_THAT(UmlExpectationProblem("f", "# nothing\n", "plain", {}),
              HasSubstr("f has no rows for build plain"));
}

TEST(UmlExpectationTest, ABadLineOrADuplicateRowIsRefusedByItsLine) {
  EXPECT_THAT(UmlExpectationProblem("f", "plain | a | ms\n", "plain", {}),
              HasSubstr("f line 1 is not '<build> | <step> | <metric> | "
                        "<value>'"));
  EXPECT_THAT(UmlExpectationProblem(
                  "f", "plain | a | ms | 1\nplain | a | ms | 2\n", "plain", {}),
              HasSubstr("f line 2 repeats the row of line 1"));
}

// Counts and bounds are judged in the plain build only (russ, 2026-12-20):
// asan, ubsan and coverage pass with any rows, the daemon's, the disks' and
// the bounds' too, and with the file holding none.
TEST(UmlExpectationTest, AnotherBuildPassesWhateverItMeasured) {
  for (std::string_view build : {"asan", "ubsan", "coverage"}) {
    EXPECT_EQ(
        UmlExpectationProblem("f", kExpected, build,
                              {"create | ms | 999", "disk1-read | runs | 3",
                               "disk2-read | runs | 500", "daemon | steps | 8",
                               "daemon | transactions | 5"}),
        "")
        << build;
    EXPECT_EQ(UmlExpectationProblem("f", "# nothing\n", build, {}), "")
        << build;
  }
}

// A hung run never prints the line: no row to match is a failure in plain,
// never a pass.
TEST(UmlExpectationTest, NoDaemonCountsFailInPlain) {
  std::string problem = UmlExpectationProblem(
      "f", kExpected, "plain",
      {"create | ms | 20", "disk1-read | runs | 7", "disk2-read | runs | 100"});
  EXPECT_THAT(problem, HasSubstr("\n-cost | daemon | steps | 7"));
  EXPECT_THAT(problem, HasSubstr("\n-cost | daemon | transactions | 56"));
}

TEST(UmlExpectationTest, ABoundExceededFailsInPlain) {
  std::vector<std::string> rows = (*kPlainRows);
  rows[kDisk2Read] = "disk2-read | runs | 101";
  std::string problem = UmlExpectationProblem("f", kExpected, "plain", rows);
  EXPECT_THAT(problem, HasSubstr("f: build plain: "));
  EXPECT_THAT(problem, HasSubstr("\n-max | disk2-read | runs | 100\n"
                                 "+max | disk2-read | runs | 101"));
}

TEST(UmlExpectationTest, ABoundNotReachedPassesAndEqualPasses) {
  // Equal to the bound, and (the plain row agreeing) the file holds it.
  EXPECT_EQ(UmlExpectationProblem(
                "f",
                "plain | disk2-read | runs | 100\n"
                "cost | daemon | steps | 7\n"
                "max | disk2-read | runs | 100\n",
                "plain", {"disk2-read | runs | 100", "daemon | steps | 7"}),
            "");
  // Under it passes.
  EXPECT_EQ(UmlExpectationProblem(
                "f",
                "plain | disk2-read | runs | 99\ncost | daemon | steps | 7\n"
                "max | disk2-read | runs | 100\n",
                "plain", {"disk2-read | runs | 99", "daemon | steps | 7"}),
            "");
}

// The bound may only fall: a failure for another reason offers the lower
// value to paste, as the budgets do.
TEST(UmlExpectationTest, AFailureOffersTheLowerBoundToPaste) {
  std::vector<std::string> rows = (*kPlainRows);
  rows[kDisk2Read] = "disk2-read | runs | 90";
  rows[kDaemonSteps] = "daemon | steps | 8";
  std::string problem = UmlExpectationProblem("f", kExpected, "plain", rows);
  EXPECT_THAT(problem, HasSubstr("2 rows differ"));
  EXPECT_THAT(problem, HasSubstr("\n-max | disk2-read | runs | 100\n"
                                 "+max | disk2-read | runs | 90"));
}

// A kind of request the boot never made is a count of 0, under the bound.
TEST(UmlExpectationTest, ABoundedRequestNeverMadeIsZero) {
  EXPECT_THAT(UmlExpectationProblem(
                  "f",
                  "max | disk2-read | runs | 5\n"
                  "plain | disk2-write | runs | 5\n"
                  "cost | daemon | steps | 7\n",
                  "plain", {"disk2-write | runs | 5", "daemon | steps | 7"}),
              Not(HasSubstr("max |")));
}

// A disk that made no request at all (lost, or numbered differently) is no
// disk of 0 requests: the bound fails in plain.
TEST(UmlExpectationTest, ABoundedDiskWithNoRequestsAtAllFails) {
  std::string problem =
      UmlExpectationProblem("f", kExpected, "plain",
                            {"disk1-read | runs | 7", "daemon | steps | 7",
                             "daemon | transactions | 56"});
  EXPECT_THAT(problem, HasSubstr("the boot measured nothing of 'disk2-read'"));
}

TEST(UmlExpectationTest, ABoundOrAMeasurementThatIsNoNumberFails) {
  std::string bad_bound = UmlExpectationProblem(
      "f",
      "plain | disk2-read | runs | 3\nmax | disk2-read | runs | x\n"
      "cost | daemon | steps | 7\n",
      "plain", {"disk2-read | runs | 3", "daemon | steps | 7"});
  EXPECT_THAT(bad_bound, HasSubstr("the bound is not a number"));
  std::string bad_measure =
      UmlExpectationProblem("f", kExpected, "plain",
                            {"disk2-read | runs | many", "daemon | steps | 7",
                             "daemon | transactions | 56"});
  EXPECT_THAT(bad_measure, HasSubstr("the measurement is not a number: many"));
}

// A configuration that is none of the four (the host's `unlisted`) has no
// rows to hold and is refused, with the rows to add.
TEST(UmlExpectationTest, AMaxRowThatBoundsNoDiskRequestCountIsRefused) {
  for (std::string_view row :
       {"max | disk2-reed | runs | 5", "max | disk2-read | byte | 5",
        "max | disk2-read | bytes | 5", "max | create | ms | 30",
        "max | disk-read | runs | 5"}) {
    EXPECT_THAT(UmlExpectationProblem("f", absl::StrCat(row, "\n"), "asan", {}),
                HasSubstr("f line 1: a max row bounds the requests of a disk "
                          "and kind: diskN-read, diskN-write or diskN-flush"))
        << row;
  }
}

TEST(UmlExpectationTest, AnUnlistedConfigurationIsRefused) {
  std::string problem =
      UmlExpectationProblem("f", kExpected, "unlisted", {"daemon | steps | 7"});
  EXPECT_THAT(problem, HasSubstr("f has no rows for build unlisted"));
  EXPECT_THAT(problem, HasSubstr("\n+unlisted | daemon | steps | 7"));
}

TEST(UmlExpectationTest, AFileRowOfAnotherBuildIsRefused) {
  EXPECT_THAT(UmlExpectationProblem("f", "asan | a | ms | 1\n", "asan", {}),
              HasSubstr("f line 1: the build 'asan' has no rows"));
}

}  // namespace
}  // namespace dcfs
