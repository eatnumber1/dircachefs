// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// scripts/run-qemu.sh's time limit for a test of several boots (--boots,
// --power-cut): the boots have the test's one limit between them, each taking
// what is left of it. They once had a share each, so a slow boot was killed
// while the test had most of its time left (row F1500): a verdict on a time
// bound the test never had. The limit is a hang guard, so nothing here waits
// for it: the test reads the limit each boot says it was given.
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/testonly/files.h"
#include "gtest/gtest.h"
#include "test/qemu/run_qemu_fake.h"
#include "test/qemu/spawn.h"

namespace dcfs {
namespace {

// A clock of kReadings readings, each kSecondsPerReading after the one before.
constexpr int kReadings = 20;
constexpr int kSecondsPerReading = 1000;

class RunQemuLimitTest : public RunQemuFake {
 protected:
  // The environment words of a clock that moves 1000 s at each reading (the
  // pressure probe of fake_clock.cc), the real probe being its other modes.
  std::string FakeClockEnv() {
    std::string clock = absl::StrCat(work_.string(), "/clock");
    std::string readings;
    for (int second = 0; second < kReadings; ++second) {
      absl::StrAppend(&readings, second * kSecondsPerReading, "\n");
    }
    EXPECT_TRUE(WriteStringToFile(clock, readings).ok());
    return absl::StrCat(
        "FAKE_CLOCK_FILE=", clock,
        " FAKE_CLOCK_PROBE=", Variable("DCFS_PRESSURE_PROBE"),
        " DCFS_PRESSURE_PROBE=", Absolute(Variable("FAKE_CLOCK")), " ");
  }
};

constexpr std::string_view kPassed =
    "MEM total=268435456 min_avail=200000000 peak_used=50000000 "
    "peak_shmem=1000000\nALL-TESTS-PASSED\n";

// The limits of the "run-qemu.sh: guest timeout N s" lines of `out`.
std::vector<int> Limits(std::string_view out) {
  std::vector<int> limits;
  for (std::string_view line : absl::StrSplit(out, '\n')) {
    if (!absl::ConsumePrefix(&line, "run-qemu.sh: guest timeout ")) continue;
    int seconds = 0;
    if (absl::SimpleAtoi(line.substr(0, line.find(' ')), &seconds)) {
      limits.push_back(seconds);
    }
  }
  return limits;
}

// Bazel's limit less the margin for teardown (the smaller of a minute and a
// quarter of it), as one boot has it.
constexpr int kWholeLimit = 3540;

// What a boot has under each timeout class of test/qemu/guest_limits.bzl:
// Bazel's limit and the guest's share of it.
struct ClassLimit {
  int bazel;
  int guest;
};

class RunQemuClassLimitTest : public RunQemuLimitTest,
                              public testing::WithParamInterface<ClassLimit> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(RunQemuClassLimitTest, AClassHasItsGuestShare) {
  env_ = absl::StrCat("TEST_TIMEOUT=", GetParam().bazel, " ");
  int status = -1;
  std::string out = Run("boot.sh", kPassed, &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_EQ(Limits(out), std::vector<int>{GetParam().guest}) << out;
  // The dump comes 10 s before the guest's end, and only for a boot of more
  // than 20 s, which every class has: the order is dump, guest, Bazel.
  EXPECT_GT(GetParam().guest, 20) << out;
  EXPECT_LT(GetParam().guest, GetParam().bazel) << out;
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(ShortModerateLongEternal, RunQemuClassLimitTest,
                         testing::Values(ClassLimit{60, 45},
                                         ClassLimit{300, 240},
                                         ClassLimit{900, 840},
                                         ClassLimit{3600, 3540}));

TEST_F(RunQemuLimitTest, OneBootHasTheWholeLimit) {
  env_ = "TEST_TIMEOUT=3600 ";
  int status = -1;
  std::string out = Run("boot.sh", kPassed, &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_EQ(Limits(out), std::vector<int>{kWholeLimit}) << out;
}

TEST_F(RunQemuLimitTest, EachOfTwoBootsHasWhatIsLeftNotAHalf) {
  env_ = "TEST_TIMEOUT=3600 ";
  flags_ = "--boots 2 ";
  int status = -1;
  std::string out = Run("boot.sh", kPassed, &status);
  EXPECT_EQ(status, 0) << out;
  std::vector<int> limits = Limits(out);
  ASSERT_EQ(limits.size(), 2u) << out;
  // Each boot here takes well under a second, so each has all but a little
  // of the limit; a share would be half of it, 1770 s.
  for (int limit : limits) {
    EXPECT_LE(limit, kWholeLimit) << out;
    EXPECT_GT(limit, kWholeLimit / 2) << out;
  }
}

// A power cut's boots (one killed at the cut and one for the checks, for each
// scenario) have the one limit between them too.
TEST_F(RunQemuLimitTest, APowerCutsBootsHaveWhatIsLeft) {
  env_ = "TEST_TIMEOUT=3600 FAKE_QEMU_STAYS_AT=dcfs_boot=1 ";
  flags_ = "--power-cut a,b ";
  int status = -1;
  std::string out =
      Run("boot.sh", absl::StrCat("DCFS-POWER-CUT-NOW\n", kPassed), &status);
  EXPECT_EQ(status, 0) << out;
  std::vector<int> limits = Limits(out);
  ASSERT_EQ(limits.size(), 4u) << out;
  for (int limit : limits) {
    EXPECT_LE(limit, kWholeLimit) << out;
    EXPECT_GT(limit, kWholeLimit / 2) << out;  // a share would be 885 s
  }
}

// With none of the guests' time left, no boot is started: the test is a
// suspected hang and says so itself, where a boot with no time would have been
// killed saying nothing of its own. A clock that moves 1000 s at each reading
// (the pressure probe of fake_clock.cc) has the time gone before the first
// boot of a limit of 60 s.
TEST_F(RunQemuLimitTest, NoBootIsStartedWithTheLimitUsedUp) {
  env_ = absl::StrCat("TEST_TIMEOUT=60 ", FakeClockEnv());
  flags_ = "--boots 2 ";
  int status = -1;
  std::string out = Run("boot.sh", kPassed, &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(
      out, "== RESULT: HANG-SUSPECTED (no time for boot 1 of 2) =="))
      << out;
  EXPECT_TRUE(Limits(out).empty()) << out;
  flags_ = "--power-cut a,b ";
  out = Run("boot.sh", absl::StrCat("DCFS-POWER-CUT-NOW\n", kPassed), &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "== RESULT: HANG-SUSPECTED")) << out;
  EXPECT_TRUE(Limits(out).empty()) << out;
}

// The time can run out between a power cut's two boots. A clock that moves
// 1000 s at each reading (the pressure probe of fake_clock.cc) makes it: the
// limit's 3540 s are gone by the sixth reading, the one before boot 2, after
// the cut's boot 1 ran with what was left at the third. Boot 2 is not
// started, and the test is a suspected hang, not a failure of the checks
// after the cut.
TEST_F(RunQemuLimitTest, APowerCutsSecondBootIsNotStartedWithNoTimeLeft) {
  env_ = absl::StrCat("TEST_TIMEOUT=3600 FAKE_QEMU_STAYS_AT=dcfs_boot=1 ",
                      FakeClockEnv());
  flags_ = "--power-cut a,b ";
  int status = -1;
  std::string out =
      Run("boot.sh", absl::StrCat("DCFS-POWER-CUT-NOW\n", kPassed), &status);
  EXPECT_NE(status, 0) << out;
  // Boot 1 of the first scenario alone ran, with the 1540 s left then.
  EXPECT_EQ(Limits(out), std::vector<int>{1540}) << out;
  EXPECT_TRUE(absl::StrContains(
      out,
      "power cut 'a': boot 2, the checks\n"
      "run-qemu.sh: power cut 'a': HANG-SUSPECTED (no time left)"))
      << out;
  EXPECT_TRUE(absl::StrContains(
      out, "run-qemu.sh: power cut 'b': HANG-SUSPECTED (no time left)"))
      << out;
  EXPECT_TRUE(absl::StrContains(out, "== RESULT: HANG-SUSPECTED")) << out;
  EXPECT_FALSE(absl::StrContains(out, "FAIL (the checks after the cut)"))
      << out;
}

// The commands are the declared busybox's, and the clock the pressure
// probe's: a directory first on PATH of commands that fail, and say so in a
// file each, holds a stand-in for every command run-qemu.sh runs by name and
// for date(1); none is run, and the boots have the limit as they had it.
TEST_F(RunQemuLimitTest, NoCommandIsTakenFromPath) {
  std::filesystem::path bin = work_ / "bin";
  std::filesystem::path markers = work_ / "markers";
  std::filesystem::create_directories(bin);
  std::filesystem::create_directories(markers);
  std::vector<std::string> names = HostToolNames();
  // sh starts run-qemu.sh here (the host_sh_test scripts run it, run-qemu.sh
  // does not), so a stand-in for it would be run by the test, not the script.
  std::erase(names, "sh");
  names.emplace_back("date");
  for (const std::string &name : names) {
    std::filesystem::create_symlink(
        std::filesystem::absolute(Variable("FAKE_TOOL")), bin / name);
  }
  env_ = absl::StrCat("TEST_TIMEOUT=3600 FAKE_QEMU_STAYS_AT=dcfs_boot=1 ",
                      "FAKE_TOOL_MARKERS=", markers.string(),
                      " PATH=", bin.string(), ":$PATH ");
  flags_ = "--power-cut a,b ";
  int status = -1;
  std::string out =
      Run("boot.sh", absl::StrCat("DCFS-POWER-CUT-NOW\n", kPassed), &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_EQ(Limits(out).size(), 4u) << out;
  std::vector<std::string> run;
  for (const auto &entry : std::filesystem::directory_iterator(markers)) {
    run.push_back(entry.path().filename().string());
  }
  EXPECT_EQ(run, std::vector<std::string>{}) << out;
}

// A host-tools directory made by HostToolsWith runs the tools that are
// programs of a Debian tree (sh, env, find, timeout), which take a .cfg beside
// them: a link to the bare wrapper would find none and exit 127.
TEST_F(RunQemuLimitTest, HostToolsWithKeepsTheDebianTools) {
  std::string applets = HostToolsWith({});
  std::string directory = applets.substr(0, applets.rfind('/'));
  for (std::string_view tool : {"sh", "env", "find", "timeout"}) {
    std::string path = absl::StrCat(directory, "/", tool);
    std::vector<std::string> argv = {path, "--version"};
    if (tool == "sh") argv = {path, "-c", "echo ok"};
    absl::StatusOr<SpawnResult> result = Spawn(path, argv);
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_EQ(result->wait_status, 0) << tool << ": " << result->output;
  }
}

// What ends QEMU at the guest's limit of 20 s or less (one with no dump:
// --limit-wrapper; a longer one is killed by --sysrq-at after the dump, its
// SIGTERM the status 143, tested by run_qemu_verdict_cc_test's hangs) is
// timeout(1), and run-qemu.sh knows the limit was met by its exit status: 124
// from coreutils, 143 from busybox (the declared one the scripts are to move
// to, row F1523). Either is a suspected hang; any other failure of QEMU is a
// failure.
constexpr int kCoreutilsTimeoutStatus = 124;
constexpr int kBusyboxTimeoutStatus = 143;

class RunQemuTimeoutStatusTest : public RunQemuLimitTest,
                                 public testing::WithParamInterface<int> {
 protected:
  // run-qemu.sh's output with a timeout among its host tools that exits
  // with `status`.
  std::string RunWithTimeoutExiting(int status) {
    env_ = absl::StrCat(
        "TIMEOUT=20 FAKE_TIMEOUT_STATUS=", status, " DCFS_HOST_TOOLS=",
        HostToolsWith({{"timeout", Variable("FAKE_TIMEOUT")}}), " ");
    int exit_status = -1;
    std::string out = Run("boot.sh", "", &exit_status);
    EXPECT_NE(exit_status, 0) << out;
    return out;
  }
};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(RunQemuTimeoutStatusTest, IsTheGuestsLimit) {
  std::string out = RunWithTimeoutExiting(GetParam());
  EXPECT_TRUE(absl::StrContains(out, "== RESULT: HANG-SUSPECTED (guest limit"))
      << out;
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(CoreutilsAndBusybox, RunQemuTimeoutStatusTest,
                         testing::Values(kCoreutilsTimeoutStatus,
                                         kBusyboxTimeoutStatus));

TEST_F(RunQemuTimeoutStatusTest, AnotherStatusIsAFailureNotAHang) {
  std::string out = RunWithTimeoutExiting(1);
  EXPECT_TRUE(absl::StrContains(out, "== RESULT: FAIL")) << out;
  EXPECT_FALSE(absl::StrContains(out, "HANG-SUSPECTED")) << out;
}

// A boot whose limit has run out still has a limit: timeout(1) reads 0 as
// none at all.
TEST_F(RunQemuLimitTest, ALimitIsNeverNone) {
  env_ = "TEST_TIMEOUT=3600 DCFS_RUN_DEADLINE=1 ";
  int status = -1;
  std::string out = Run("boot.sh", kPassed, &status);
  EXPECT_EQ(Limits(out), std::vector<int>{1}) << out;
}

// An explicit TIMEOUT is each boot's own, as before.
TEST_F(RunQemuLimitTest, AnExplicitTimeoutIsEachBoots) {
  env_ = "TEST_TIMEOUT=3600 TIMEOUT=77 ";
  flags_ = "--boots 2 ";
  int status = -1;
  std::string out = Run("boot.sh", kPassed, &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_EQ(Limits(out), (std::vector<int>{77, 77})) << out;
}

}  // namespace
}  // namespace dcfs
