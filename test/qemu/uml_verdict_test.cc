// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of the decisions of uml_runner.cc (uml_verdict.h) over canned
// consoles: the cases of run_qemu_verdict_test.sh and run-qemu.sh's unit-test
// verdict, and what only UML has (a second boot, how UML ended, the needs).
#include "test/qemu/uml_verdict.h"

#include <signal.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::uml {
namespace {

using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr int kExitedZero = 0;
constexpr int kExitedThree = 3 << 8;
constexpr int kKilledByTerm = SIGTERM;

constexpr std::string_view kMem =
    "MEM total=268435456 min_avail=200000000 peak_used=50000000 "
    "peak_shmem=1000000";

// The reason a console of `text` (lines, with the console's carriage returns
// where `crlf`) fails, "" when it passes, UML having ended with `status`.
std::string Reason(std::string_view text, int status = kExitedZero,
                   bool crlf = true) {
  Verdict verdict;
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

// Each line is what the kernel prints for one kind of failure (with the
// timestamp the console adds when it adds one, and without).
TEST(UmlVerdictTest, AKernelFailureLineFailsAndIsQuoted) {
  for (std::string_view line : {
           "BUG: kernel NULL pointer dereference, address: 0000000000000000",
           "[   12.345678] BUG: unable to handle page fault for address: ff",
           "Oops: 0000 [#1] SMP NOPTI",
           "[    3.1] kernel BUG at fs/ext4/inode.c:1234!",
           "[    3.2] WARNING: CPU: 1 PID: 77 at fs/fuse/dir.c:99 f+0x10/0x20",
           "[    3.3] Call Trace:",
           "[    3.4] Kernel panic - not syncing: VFS: Unable to mount root fs",
           "KERNEL-OOPS: [    1.4] WARNING: possible circular locking",
           "KERNEL-OOPS: [    1.5] general protection fault, 0xdead: 0000",
       }) {
    const std::string reason =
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

TEST(UmlVerdictTest, AnInvariantViolationFailsAndIsQuoted) {
  const std::string line =
      "DCFS-INVARIANT-VIOLATION tri-state: inode 5: attributes recorded as "
      "current with nlink 0";
  const std::string reason = Reason(Passed(absl::StrCat(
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

// run-qemu.sh's grep reads a log with a NUL byte as binary and fails the run;
// the lines of such a log are read here.
TEST(UmlVerdictTest, ANulByteInTheConsoleIsNotBinary) {
  Verdict verdict;
  verdict.Feed("UML-GUEST-INIT");
  verdict.Feed(std::string("a line with a NUL\0 in it", 24));
  verdict.Feed(kMem);
  verdict.Feed("DCFS-TEST-EXIT=0");
  EXPECT_THAT(verdict.FailureReason(kExitedZero), IsEmpty());
}

// UML restarts itself in the same process, console and disks on a reboot or a
// panic (panic=-1); QEMU's -no-reboot ends the run with no exit line.
TEST(UmlVerdictTest, ASecondBootFailsEvenWhenItPasses) {
  Verdict verdict;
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

TEST(UmlNeedsTest, AHeldBudgetsRowIsRefused) {
  // The rows of held_budgets are derived from the lines of
  // guest/io_budgets.txt, and the runner holds no budget.
  EXPECT_THAT(NeedsRefusal("//a:t", "//a:t | held_budgets | io_budgets\n",
                           "module_xfs | z\n"),
              HasSubstr("held_budgets"));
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
  const std::string refusal =
      NeedsRefusal("//a:t", "//a:t | module_xfs | x\n//a:t | scsi | y\n",
                   "module_xfs | z\n");
  EXPECT_THAT(refusal, HasSubstr("//a:t needs scsi"));
  EXPECT_THAT(refusal, ::testing::Not(HasSubstr("module_xfs")));
}

TEST(UmlNeedsTest, AnotherTestsRowsAreNotThisTests) {
  EXPECT_THAT(NeedsRefusal("//a:t", "//a:tt | scsi | y\n", ""), IsEmpty());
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
  for (const char *knob : {"DCFS_NOISY", "DCFS_SEED", "DCFS_FORCE_CPUS",
                           "DCFS_MEM", "DCFS_WALFRAMES"}) {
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
  Disk disk;
  std::string error;
  ASSERT_TRUE(ParseDisk("vdb:ext4:320M", &disk, &error)) << error;
  EXPECT_EQ(disk.letter, 'b');
  EXPECT_EQ(disk.fstype, "ext4");
  EXPECT_EQ(disk.bytes, 320ull << 20);
  EXPECT_THAT(disk.mkfs_options, IsEmpty());
  ASSERT_TRUE(
      ParseDisk("vdc:ext4:64M:-O casefold -E encoding=utf8", &disk, &error))
      << error;
  EXPECT_THAT(disk.mkfs_options,
              ::testing::ElementsAre("-O", "casefold", "-E", "encoding=utf8"));
  ASSERT_TRUE(ParseDisk("vdd:xfs:1G", &disk, &error)) << error;
  EXPECT_EQ(disk.bytes, 1ull << 30);
}

TEST(UmlDiskTest, ABadSpecIsRefusedAndSaysWhy) {
  Disk disk;
  std::string error;
  EXPECT_FALSE(ParseDisk("sda:ext4:64M", &disk, &error));
  EXPECT_THAT(error, HasSubstr("not a disk"));
  EXPECT_FALSE(ParseDisk("vdb:ext4", &disk, &error));
  EXPECT_THAT(error, HasSubstr("not a disk"));
  EXPECT_FALSE(ParseDisk("vdB:ext4:64M", &disk, &error));
  EXPECT_FALSE(ParseDisk("vdb:ext4:lots", &disk, &error));
  EXPECT_THAT(error, HasSubstr("not a size"));
  EXPECT_FALSE(ParseDisk("vdb:ext4:0", &disk, &error));
  EXPECT_FALSE(ParseDisk("vdb:xfs:64M:-m crc=0", &disk, &error));
  EXPECT_THAT(error, HasSubstr("ext4 only"));
}

TEST(UmlDiskTest, SizesAreNumbersWithAnOptionalUnit) {
  EXPECT_EQ(ParseSize("512"), 512u);
  EXPECT_EQ(ParseSize("4K"), 4096u);
  EXPECT_EQ(ParseSize("2M"), 2u << 20);
  EXPECT_EQ(ParseSize("1G"), 1u << 30);
  EXPECT_EQ(ParseSize(""), std::nullopt);
  EXPECT_EQ(ParseSize("M"), std::nullopt);
  EXPECT_EQ(ParseSize("1.5G"), std::nullopt);
}

}  // namespace
}  // namespace dcfs::uml
