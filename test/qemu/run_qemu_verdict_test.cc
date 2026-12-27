// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The verdict scripts/run-qemu.sh reads from a guest's console: a kernel that
// failed or a dcfs invariant that broke fails the run whatever the guest's own
// checks said, and what a power cut, several boots, a systemd image and the
// knobs of a noisy run do to it. The limits and hangs are
// run_qemu_verdict_cc_test's. What a line of a kernel's log must look like to
// be a failure is guest/kernel_oops.cc's (kernel_oops_test).
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/time/time.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/environment.h"
#include "test/qemu/run_qemu_calls.h"

namespace dcfs {
namespace {

using ::testing::Contains;
using ::testing::ContainsRegex;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::SizeIs;

constexpr std::string_view kFailed = "== RESULT: FAIL";
constexpr std::string_view kPassed = "== RESULT: PASS";

class RunQemuVerdictTest : public RunQemuCalls {
 protected:
  // A unit test that passed, whose guest printed `lines` too.
  Outcome Unit(std::string_view lines, std::string_view mem_line = kMemLine) {
    return Run({.unit = true,
                .console = absl::StrCat("TEST first PASS\n", lines, mem_line,
                                        "DCFS-TEST-EXIT=0\n")});
  }
  // A guest script's run.
  Outcome Script(std::string_view lines,
                 const std::vector<std::string> &options = {},
                 std::string_view verdict = "ALL-TESTS-PASSED\n") {
    return Run({.options = options,
                .console = absl::StrCat(lines, kMemLine, verdict)});
  }
};

// The line the message quotes as the first of the failure's.
std::string AfterFirstSuchLine(const std::string &output) {
  size_t at = output.find("the first such line");
  if (at == std::string::npos) return "(no such line) " + output;
  std::string rest = output.substr(output.find('\n', at) + 1);
  return rest.substr(0, rest.find('\n'));
}

TEST_F(RunQemuVerdictTest, ACleanRunPasses) {
  Outcome outcome = Unit("");
  EXPECT_TRUE(outcome.passed) << outcome.output;
  EXPECT_THAT(outcome.output, HasSubstr(kPassed));
}

// A test that depends on cached inodes or pages may be invalid after reclaim.
TEST_F(RunQemuVerdictTest, AGuestThatReclaimedMemoryIsWarnedOf) {
  constexpr std::string_view kMem =
      "MEM total=268435456 min_avail=200000000 peak_used=50000000 "
      "peak_shmem=1000000";
  for (std::string_view none : {"", " reclaim_scans=0 slabs_scanned=0"}) {
    Outcome outcome = Unit("", absl::StrCat(kMem, none, "\n"));
    EXPECT_TRUE(outcome.passed) << outcome.output;
    EXPECT_THAT(outcome.output, Not(HasSubstr("the guest reclaimed memory")));
  }
  Outcome outcome =
      Unit("", absl::StrCat(kMem, " reclaim_scans=1234 slabs_scanned=99\n"));
  EXPECT_TRUE(outcome.passed) << outcome.output;
  EXPECT_THAT(
      outcome.output,
      HasSubstr("WARNING: the guest reclaimed memory (1234 pages scanned)"));
}

// The RAM disks have a tmpfs of their own, capped at their size.
TEST_F(RunQemuVerdictTest, TmpfsNearItsCapIsWarnedOfLessTheRamDisks) {
  constexpr std::string_view kMem =
      "MEM total=1000000 min_avail=800000 peak_used=100000 peak_shmem=500000";
  constexpr std::string_view kWarning = "the guest came within 10%";
  Outcome full = Unit("", absl::StrCat(kMem, "\n"));
  EXPECT_TRUE(full.passed) << full.output;
  EXPECT_THAT(full.output, HasSubstr(kWarning));
  Outcome disks = Unit("", absl::StrCat(kMem,
                                        " peak_ramdisks=400000 "
                                        "peak_shmem_other=100000\n"));
  EXPECT_TRUE(disks.passed) << disks.output;
  EXPECT_THAT(disks.output, Not(HasSubstr(kWarning)));
}

class RunQemuKernelFailureTest
    : public RunQemuVerdictTest,
      public testing::WithParamInterface<std::string_view> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(RunQemuKernelFailureTest, FailsTheRunAndIsQuoted) {
  Outcome outcome = Unit(absl::StrCat(GetParam(), "\nBUG: a later line\n"));
  EXPECT_FALSE(outcome.passed) << outcome.output;
  EXPECT_THAT(outcome.output, HasSubstr(kFailed));
  EXPECT_EQ(AfterFirstSuchLine(outcome.output), GetParam());
}

// With the console's timestamp and without, as guest/init prints the kernel's
// log.
// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Lines, RunQemuKernelFailureTest,
    testing::Values(
        "BUG: kernel NULL pointer dereference, address: 0000000000000000",
        "[   12.345678] BUG: unable to handle page fault for address: "
        "ffffffffdeadbeef",
        "Oops: 0000 [#1] SMP NOPTI",
        "[    3.1] kernel BUG at fs/ext4/inode.c:1234!",
        "[    3.2] WARNING: CPU: 1 PID: 77 at fs/fuse/dir.c:99 "
        "fuse_lookup+0x10/0x20",
        "[    3.3] Call Trace:",
        "[    3.4] Kernel panic - not syncing: VFS: Unable to mount root fs",
        "KERNEL-OOPS: [    1.4] WARNING: possible circular locking dependency "
        "detected",
        "KERNEL-OOPS: [    1.5] general protection fault, probably for "
        "non-canonical address 0xdead: 0000 [#1] SMP"));

TEST_F(RunQemuVerdictTest, TheTestsOwnWordsAreNoKernelFailure) {
  Outcome outcome = Unit(
      "TEST bug-reports PASS\nchecking that a warning is logged\n"
      "WARNING: All log messages before absl::InitializeLog() is called are "
      "written to STDERR\n");
  EXPECT_TRUE(outcome.passed) << outcome.output;
}

TEST_F(RunQemuVerdictTest, AnInvariantViolationFailsTheRunAndIsQuoted) {
  constexpr std::string_view kViolation =
      "DCFS-INVARIANT-VIOLATION tri-state: inode 5: attributes recorded as "
      "current with nlink 0 (in request GETATTR nodeid 1)";
  Outcome outcome = Unit(absl::StrCat(
      kViolation, "\nDCFS-INVARIANT-VIOLATION dirty-set: a later one\n"));
  EXPECT_FALSE(outcome.passed) << outcome.output;
  EXPECT_THAT(outcome.output,
              HasSubstr("== RESULT: FAIL (dcfs invariant violated"));
  EXPECT_EQ(AfterFirstSuchLine(outcome.output), kViolation);
}

TEST_F(RunQemuVerdictTest, TheWordsOfAViolationInsideALineAreNone) {
  Outcome outcome = Unit(
      "TEST no-violation PASS: no DCFS-INVARIANT-VIOLATION line\n"
      "F1007 invariant_checker.cc:225] invariant violated: tri-state: ...\n");
  EXPECT_TRUE(outcome.passed) << outcome.output;
}

// --expect-kernel-failure SCRIPT: the one exception. An oops is tolerated if
// the guest script reported it itself, on a DISABLED_ check; the verdict is
// then that of the other checks.
constexpr std::string_view kOops =
    "KERNEL-OOPS: [    1.5] BUG: kernel NULL pointer dereference, address: "
    "0000000000000018\n"
    "KERNEL-OOPS: [    1.6] Oops: Oops: 0000 [#1] SMP PTI\n"
    "KERNEL-OOPS: [    1.7] Call Trace:\n";
constexpr std::string_view kOopsReported =
    "TEST DISABLED_casefold-tune-online-oops DISABLED (kernel bug)\n"
    "  would FAIL (kernel: BUG: kernel NULL pointer dereference, address: "
    "0000000000000018)\n";
// The one WARNING it tolerates: btrfs's failed read of an inode.
constexpr std::string_view kBtrfsWarning =
    "KERNEL-OOPS: [    1.8] ------------[ cut here ]------------\n"
    "KERNEL-OOPS: [    1.8] WARNING: CPU: 1 PID: 7 at fs/btrfs/inode.c:8047 "
    "btrfs_destroy_inode+0x224/0x290 [btrfs]\n"
    "KERNEL-OOPS: [    1.9] Call Trace:\n";
constexpr std::string_view kBtrfsWarningReported =
    "TEST DISABLED_BTRFS_FAILED_INODE_READ_WARNS DISABLED (btrfs)\n"
    "  would FAIL (kernel: WARNING: CPU: 1 PID: 7 at fs/btrfs/inode.c:8047 "
    "btrfs_destroy_inode+0x224/0x290 [btrfs])\n";

class RunQemuExpectedFailureTest : public RunQemuVerdictTest {
 protected:
  Outcome Expecting(std::string_view lines,
                    std::string_view verdict = "ALL-TESTS-PASSED\n") {
    return Script(lines, {"--expect-kernel-failure", "test.sh"}, verdict);
  }
};

TEST_F(RunQemuExpectedFailureTest, AReportedOopsLeavesTheVerdictToTheChecks) {
  Outcome passed = Expecting(absl::StrCat(kOopsReported, kOops));
  EXPECT_TRUE(passed.passed) << passed.output;
  EXPECT_THAT(passed.output, HasSubstr(kPassed));
  EXPECT_THAT(SerialLog(), HasSubstr("would FAIL (kernel: BUG: kernel NULL"));
  Outcome failed =
      Expecting(absl::StrCat(kOopsReported, kOops), "TEST-FAILED\n");
  EXPECT_FALSE(failed.passed) << failed.output;
}

// A test program has no script to name.
TEST_F(RunQemuExpectedFailureTest, AUnitTestSaysUnit) {
  constexpr std::string_view kExit = "DCFS-TEST-EXIT=0\n";
  std::vector<std::string> options = {"--expect-kernel-failure", "unit"};
  Outcome reported =
      Run({.options = options,
           .unit = true,
           .console = absl::StrCat(kOopsReported, kOops, kMemLine, kExit)});
  EXPECT_TRUE(reported.passed) << reported.output;
  Outcome unreported = Run({.options = options,
                            .unit = true,
                            .console = absl::StrCat(kOops, kMemLine, kExit)});
  EXPECT_FALSE(unreported.passed) << unreported.output;
}

TEST_F(RunQemuExpectedFailureTest, AnOopsTheGuestDidNotReportFails) {
  Outcome outcome = Expecting(kOops);
  EXPECT_FALSE(outcome.passed) << outcome.output;
  EXPECT_THAT(outcome.output, HasSubstr(kFailed));
}

TEST_F(RunQemuExpectedFailureTest, AnyOtherWarningFails) {
  Outcome outcome =
      Expecting(absl::StrCat(kOopsReported, kOops,
                             "[    1.8] WARNING: CPU: 1 PID: 7 at fs/x.c:1 "
                             "f+0x1/0x2\n"));
  EXPECT_FALSE(outcome.passed) << outcome.output;
}

TEST_F(RunQemuExpectedFailureTest, BtrfsesWarningIsToleratedIfReported) {
  Outcome reported =
      Expecting(absl::StrCat(kBtrfsWarningReported, kBtrfsWarning));
  EXPECT_TRUE(reported.passed) << reported.output;
  Outcome unreported = Expecting(kBtrfsWarning);
  EXPECT_FALSE(unreported.passed) << unreported.output;
}

TEST_F(RunQemuExpectedFailureTest, AFixedKernelPasses) {
  Outcome outcome = Expecting(kOopsReported);
  EXPECT_TRUE(outcome.passed) << outcome.output;
}

TEST_F(RunQemuExpectedFailureTest, WithoutTheFlagTheSameLogFails) {
  Outcome outcome = Script(absl::StrCat(kOopsReported, kOops));
  EXPECT_FALSE(outcome.passed) << outcome.output;
}

TEST_F(RunQemuExpectedFailureTest, ItNamesTheTestsOwnScript) {
  constexpr std::string_view kWhy = "must name this test's guest script";
  ExpectRefused({.options = {"--expect-kernel-failure", "other.sh"}}, kWhy);
  ExpectRefused(
      {.options = {"--expect-kernel-failure", "test.sh"}, .unit = true}, kWhy);
  ExpectRefused({.options = {"--expect-kernel-failure", "unit"}}, kWhy);
}

// --kill-on MARKER: a real power cut. The host kills QEMU when the marker is on
// the console, and that boot has no verdict of its own, so each way for it to
// have gone wrong must fail it.
class RunQemuPowerCutTest : public RunQemuVerdictTest {
 protected:
  static constexpr std::string_view kMarker = "DCFS-POWER-CUT-NOW";

  // A guest that prints `lines` and the marker, and runs on until killed.
  Outcome Cut(std::string_view lines) {
    Write("stays", "");
    return RunToMarker(absl::StrCat(lines, "\n", kMarker, "\n"));
  }
  Outcome RunToMarker(std::string console) {
    return Run({.options = {"--kill-on", std::string(kMarker)},
                .console = std::move(console)});
  }
};

TEST_F(RunQemuPowerCutTest, ACleanBootKilledAtTheMarkerPasses) {
  Outcome outcome = Cut("TEST scenario PASS");
  EXPECT_TRUE(outcome.passed) << outcome.output;
  EXPECT_THAT(outcome.output, HasSubstr("QEMU killed at"));
}

TEST_F(RunQemuPowerCutTest, ABootTheHostStarvedSaysSo) {
  constexpr absl::Duration kWaited = absl::Seconds(4);
  LoadHost(kWaited);
  Outcome outcome = Cut("TEST scenario PASS");
  EXPECT_TRUE(outcome.passed) << outcome.output;
  EXPECT_THAT(
      outcome.output,
      HasSubstr("\n== RESULT: PASS (killed at the cut) [load-starved] =="));
}

TEST_F(RunQemuPowerCutTest, TheMarkerMustBeALineOfItsOwn) {
  constexpr std::string_view kNever =
      "the guest never printed 'DCFS-POWER-CUT-NOW'";
  Outcome none = RunToMarker("TEST scenario PASS\n");
  EXPECT_FALSE(none.passed) << none.output;
  EXPECT_THAT(none.output, HasSubstr(kNever));
  Outcome words = RunToMarker(absl::StrCat(
      "TEST scenario PASS\nthe guest prints ", kMarker, " when it is ready\n"));
  EXPECT_FALSE(words.passed) << words.output;
  EXPECT_THAT(words.output, HasSubstr(kNever));
}

TEST_F(RunQemuPowerCutTest, AGuestThatEndedOnItsOwnFails) {
  Write("last-words", absl::StrCat(kMarker, "\n"));
  Outcome outcome = RunToMarker("TEST scenario PASS\n");
  EXPECT_FALSE(outcome.passed) << outcome.output;
  EXPECT_THAT(outcome.output, HasSubstr("had ended on its own"));
}

class RunQemuPowerCutFailureTest
    : public RunQemuPowerCutTest,
      public testing::WithParamInterface<std::string_view> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(RunQemuPowerCutFailureTest, BeforeTheMarkerFailsTheBoot) {
  Outcome outcome = Cut(GetParam());
  EXPECT_FALSE(outcome.passed) << outcome.output;
}

// The console shows an oops or a BUG; the guest prints the kernel log's
// warnings and the out-of-memory killer's lines itself, before the marker.
// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Lines, RunQemuPowerCutFailureTest,
    testing::Values(
        "TEST held FAIL (the daemon never blocked)",
        "KERNEL-OOPS: [    3.2] WARNING: CPU: 1 PID: 77 at fs/fuse/dir.c:99 "
        "fuse_lookup+0x10/0x20",
        "[    3.2] BUG: kernel NULL pointer dereference, address: "
        "0000000000000000",
        "MEM-OOM: Out of memory: Killed process 412 (dcfs) total-vm:9000kB",
        "DCFS-INVARIANT-VIOLATION tri-state: inode 5: attributes recorded as "
        "current with nlink 0"));

// --boots N: the guest N times over one set of images, each boot a complete run
// with a verdict of its own, up to the first that fails.
class RunQemuBootsTest : public RunQemuVerdictTest {
 protected:
  Outcome TwoBoots(std::string console) {
    return Run({.options = {"--boots", "2"},
                .disks = {"vdb:ext4:8M"},
                .console = std::move(console)});
  }
};

TEST_F(RunQemuBootsTest, EachBootKnowsWhichItIsAndKeepsTheDisks) {
  Outcome outcome = TwoBoots(absl::StrCat(kMemLine, "ALL-TESTS-PASSED\n"));
  ASSERT_TRUE(outcome.passed) << outcome.output;
  EXPECT_THAT(Boots(),
              ElementsAre(Contains(HasSubstr("dcfs_boot=1 dcfs_boots=2")),
                          Contains(HasSubstr("dcfs_boot=2 dcfs_boots=2"))));
  EXPECT_THAT(FilesOf("out"),
              testing::IsSupersetOf({"boot1.log", "boot2.log"}));
  EXPECT_THAT(outcome.output, ContainsRegex("keeping .*vdb.img"));
  EXPECT_THAT(CallsOf("mke2fs"), SizeIs(1));
}

TEST_F(RunQemuBootsTest, TheFirstThatFailsIsTheLast) {
  Outcome outcome = TwoBoots(absl::StrCat(kMemLine, "TEST-FAILED\n"));
  EXPECT_FALSE(outcome.passed) << outcome.output;
  EXPECT_THAT(Boots(), SizeIs(1));
  EXPECT_THAT(outcome.output, HasSubstr("== RESULT: FAIL (boot 1 of 2)"));
}

TEST_F(RunQemuBootsTest, EveryBootNeedsItsMemLine) {
  Outcome outcome = TwoBoots("ALL-TESTS-PASSED\n");
  EXPECT_FALSE(outcome.passed) << outcome.output;
}

TEST_F(RunQemuBootsTest, TheNumberIsPositiveAndExcludesAPowerCut) {
  for (std::string_view bad : {"0", "x", ""}) {
    ExpectRefused({.options = {"--boots", std::string(bad)}},
                  "--boots takes a number of boots");
  }
  ExpectRefused({.options = {"--boots", "2", "--power-cut", "a"}},
                "exclude each other");
}

// --systemd-image: an overlay on the image is the disk after the specs, and
// its first partition the guest's root.
class RunQemuSystemdImageTest : public RunQemuVerdictTest {
 protected:
  void SetUp() override {
    RunQemuVerdictTest::SetUp();
    Write("image.qcow2", "");
  }
  Invocation WithImage(const std::vector<std::string> &more) const {
    Invocation invocation = {
        .options = {"--systemd-image", Path("image.qcow2")},
        .disks = {"vdb:ext4:8M"}};
    invocation.options.insert(invocation.options.end(), more.begin(),
                              more.end());
    return invocation;
  }
};

TEST_F(RunQemuSystemdImageTest, AnOverlayIsTheRootDisk) {
  Outcome outcome = Run(WithImage({"--qemu-img", Path("bin/qemu-img")}));
  ASSERT_TRUE(outcome.passed) << outcome.output;
  EXPECT_THAT(CallsOf("qemu-img"),
              ElementsAre(ContainsRegex(absl::StrCat(
                  "-b ", Path("image.qcow2"), " -F qcow2 .*systemd.qcow2"))));
  std::vector<std::string> arguments = GuestArguments();
  EXPECT_THAT(arguments, Contains(HasSubstr("dcfs_systemd=/dev/vdc1")));
  EXPECT_THAT(arguments,
              Contains(ContainsRegex("file=.*systemd.qcow2,format=qcow2")));
}

TEST_F(RunQemuSystemdImageTest, ItNeedsOurQemuImgAndNoOtherRoot) {
  ExpectRefusedToBoot(WithImage({}), "needs --qemu-img");
  ExpectRefusedToBoot(WithImage({"--qemu-img", "/usr/bin/qemu-img"}),
                      "looks like a host path");
  ExpectRefusedToBoot(WithImage({"--qemu-img", Path("bin/qemu-img"), "--rootfs",
                                 Path("image.qcow2")}),
                      "excludes --rootfs");
}

// The knobs of bazel test --test_env: DCFS_NOISY=1 is a word for guest/init and
// a second vCPU, DCFS_SEED a word. A file stands for the KVM device: a TCG
// guest's -smp has another form.
class RunQemuKnobsTest : public RunQemuVerdictTest {
 protected:
  using Knobs = std::vector<std::pair<std::string_view, std::string_view>>;
  // The guest's arguments, joined by a space.
  std::string GuestWith(const Knobs &knobs, std::string_view cpus = "1") {
    Write("kvm", "");
    Environment before = environment_;
    environment_ = environment_.With("DCFS_KVM_DEVICE", Path("kvm"));
    for (const auto &[name, value] : knobs) {
      environment_ = environment_.With(name, value);
    }
    Outcome outcome = Run({.options = {"--cpus", std::string(cpus)}});
    environment_ = before;
    EXPECT_TRUE(outcome.passed) << outcome.output;
    return absl::StrJoin(GuestArguments(), " ");
  }
};

TEST_F(RunQemuKnobsTest, AQuietGuestHasOneCpuAndNoWord) {
  for (const Knobs &quiet : {Knobs{}, Knobs{{"DCFS_NOISY", "0"}}}) {
    std::string guest = GuestWith(quiet);
    EXPECT_THAT(guest, HasSubstr("-smp 1 "));
    EXPECT_THAT(guest, Not(HasSubstr("dcfs_noisy")));
  }
}

TEST_F(RunQemuKnobsTest, ANoisyGuestHasTheWordAndTwoCpus) {
  std::string guest = GuestWith({{"DCFS_NOISY", "1"}});
  EXPECT_THAT(guest, HasSubstr("-smp 2 "));
  EXPECT_THAT(guest, HasSubstr(" dcfs_noisy=1"));
  EXPECT_THAT(GuestWith({{"DCFS_NOISY", "1"}}, "2"), HasSubstr("-smp 2 "));
  EXPECT_THAT(GuestWith({{"DCFS_NOISY", "1"}, {"DCFS_FORCE_CPUS", "3"}}),
              HasSubstr("-smp 3 "));
}

TEST_F(RunQemuKnobsTest, TheSeedIsAWord) {
  EXPECT_THAT(GuestWith({{"DCFS_SEED", "42"}}), HasSubstr(" dcfs_seed=42"));
  EXPECT_THAT(GuestWith({{"DCFS_SEED", "42"}, {"DCFS_NOISY", "1"}}),
              HasSubstr(" dcfs_seed=42 dcfs_noisy=1"));
}

TEST_F(RunQemuKnobsTest, ASeedThatIsNoNumberIsRefused) {
  environment_ = environment_.With("DCFS_SEED", "4x2");
  ExpectRefusedToBoot({}, "is not a number");
}

}  // namespace
}  // namespace dcfs
