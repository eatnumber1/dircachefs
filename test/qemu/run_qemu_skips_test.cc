// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// scripts/run-qemu.sh's --expected-skips: a guest check that prints "TEST
// NAME SKIP (reason)" is a decision someone reviewed (qemu_test's
// expected_skips), so a run that would pass fails when the checks it skipped
// are not the listed ones, in either direction, over all the boots of a test.
// A fake qemu (fake_qemu.cc) prints the canned logs; nothing here needs root
// or a kernel. Environment, from BUILD.bazel: RUN_QEMU, FAKE_QEMU.
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "gtest/gtest.h"
#include "test/qemu/run_qemu_fake.h"

namespace dcfs::testonly {
namespace {

class RunQemuSkipsTest : public RunQemuFake {
 protected:
  // The run of boot.sh over `log`, with `expected` as the list.
  std::string RunWith(std::string_view expected, std::string_view log,
                      int *status) {
    flags_ = absl::StrCat("--expected-skips=", expected, " ", flags_);
    return Run("boot.sh", log, status);
  }
};

constexpr std::string_view kPassed =
    "MEM total=268435456 min_avail=200000000 peak_used=50000000 "
    "peak_shmem=1000000\nALL-TESTS-PASSED\n";

constexpr std::string_view kMismatch =
    "skipped checks differ from expected_skips";

TEST_F(RunQemuSkipsTest, NoSkipAndAnEmptyListPasses) {
  int status = -1;
  const std::string out = RunWith("", kPassed, &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "== RESULT: PASS")) << out;
}

// The check is always on: no flag is the empty list.
TEST_F(RunQemuSkipsTest, NoFlagComparesAgainstTheEmptyList) {
  int status = -1;
  const std::string out =
      Run("boot.sh", absl::StrCat("TEST a SKIP (r)\n", kPassed), &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "not in expected_skips: a (r)")) << out;
}

TEST_F(RunQemuSkipsTest, AListedSkipPasses) {
  int status = -1;
  const std::string out =
      RunWith("a-check",
              absl::StrCat("TEST a-check SKIP (no btrfs)\n", kPassed), &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "== RESULT: PASS")) << out;
}

TEST_F(RunQemuSkipsTest, AnUnlistedSkipFailsAndNamesItWithTheGuestsReason) {
  int status = -1;
  const std::string out = RunWith(
      "", absl::StrCat("TEST a-check SKIP (no btrfs)\n", kPassed), &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, kMismatch)) << out;
  EXPECT_TRUE(absl::StrContains(
      out, "skipped but not in expected_skips: a-check (no btrfs)"))
      << out;
}

TEST_F(RunQemuSkipsTest, AListedCheckThatDidNotSkipFailsAndNamesIt) {
  int status = -1;
  const std::string out = RunWith("a-check", kPassed, &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, kMismatch)) << out;
  EXPECT_TRUE(
      absl::StrContains(out, "in expected_skips but not skipped: a-check"))
      << out;
}

// A check whose branch the kernel's caches choose (fault_recover.sh's
// may_succeed: it skips when no device I/O was met) is listed with a "?":
// skipping and passing are both its outcomes, and a pass is reported.
TEST_F(RunQemuSkipsTest, AMayPassCheckThatPassedPassesAndIsReported) {
  int status = -1;
  const std::string out = RunWith("?a-check", kPassed, &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_TRUE(
      absl::StrContains(out, "listed as may pass, and did not skip: a-check"))
      << out;
}

TEST_F(RunQemuSkipsTest, AMayPassCheckThatSkippedPasses) {
  int status = -1;
  const std::string out = RunWith(
      "?a-check", absl::StrCat("TEST a-check SKIP (r)\n", kPassed), &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_FALSE(absl::StrContains(out, "a-check (r)")) << out;
  EXPECT_FALSE(absl::StrContains(out, "did not skip")) << out;
}

// The mark covers its own name only: a strict entry beside it still fails.
TEST_F(RunQemuSkipsTest, BesideAMayPassCheckAStrictOneThatPassedFails) {
  int status = -1;
  const std::string out = RunWith("?may,strict", kPassed, &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(
      absl::StrContains(out, "in expected_skips but not skipped: strict"))
      << out;
  EXPECT_FALSE(absl::StrContains(out, "not skipped: may")) << out;
  EXPECT_FALSE(absl::StrContains(out, "not skipped: ?may")) << out;
}

TEST_F(RunQemuSkipsTest, OfTwoSkipsOneListedTheOtherIsNamed) {
  int status = -1;
  const std::string out = RunWith(
      "one", absl::StrCat("TEST one SKIP (r1)\nTEST two SKIP (r2)\n", kPassed),
      &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "not in expected_skips: two (r2)")) << out;
  EXPECT_FALSE(absl::StrContains(out, "not in expected_skips: one")) << out;
}

TEST_F(RunQemuSkipsTest, TheSameNameSkippedTwiceCountsOnce) {
  int status = -1;
  const std::string out = RunWith(
      "one", absl::StrCat("TEST one SKIP (r)\nTEST one SKIP (r)\n", kPassed),
      &status);
  EXPECT_EQ(status, 0) << out;
}

TEST_F(RunQemuSkipsTest, ASkipLineIsSeenWithANulElsewhereInTheLog) {
  int status = -1;
  const std::string out =
      RunWith("",
              absl::StrCat(std::string_view("a\0b\n", 4),
                           "TEST one SKIP (r)\r\n", kPassed),
              &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "not in expected_skips: one (r)")) << out;
}

TEST_F(RunQemuSkipsTest, AFailingRunKeepsItsVerdictAndPrintsNoSkipLines) {
  int status = -1;
  const std::string out =
      RunWith("", "TEST one SKIP (r)\nTEST two FAIL (broken)\n", &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "== RESULT: FAIL (see")) << out;
  EXPECT_FALSE(absl::StrContains(out, "expected_skips")) << out;
}

TEST_F(RunQemuSkipsTest, ASkipInOneOfTwoBootsIsSeenAndListedPasses) {
  std::ofstream(work_ / "canned.1") << "TEST one SKIP (r)\n" << kPassed;
  flags_ = "--boots 2 ";
  int status = -1;
  const std::string out = RunWith("one", kPassed, &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "== RESULT: PASS")) << out;
}

TEST_F(RunQemuSkipsTest, ASkipInOneOfTwoBootsFailsWhenNotListed) {
  std::ofstream(work_ / "canned.1") << "TEST one SKIP (r)\n" << kPassed;
  flags_ = "--boots 2 ";
  int status = -1;
  const std::string out = RunWith("", kPassed, &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, kMismatch)) << out;
  EXPECT_TRUE(absl::StrContains(out, "not in expected_skips: one (r)")) << out;
}

// A real gtest line, as the guest's tty has it: coloured, with a CR.
constexpr std::string_view kGtestSkip =
    "\x1b[0;32m[  SKIPPED ] \x1b[mDeviceIdTest.GetDeviceIdZfsIsUnimplemented "
    "(4 ms)\r\n\x1b[0;32m[  SKIPPED ] \x1b[m1 test, listed below:\r\n"
    "\x1b[0;32m[  SKIPPED ] \x1b[mDeviceIdTest.GetDeviceIdZfsIsUnimplemented"
    "\r\n";
constexpr std::string_view kUnitPassed =
    "MEM total=268435456 min_avail=200000000 peak_used=50000000 "
    "peak_shmem=1000000\nDCFS-TEST-EXIT=0\n";

TEST_F(RunQemuSkipsTest, AGtestSkipNotListedFailsAUnitRun) {
  flags_ = "--expected-skips= ";
  int status = -1;
  const std::string out =
      Run("--unit", absl::StrCat(kGtestSkip, kUnitPassed), &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, kMismatch)) << out;
  EXPECT_TRUE(absl::StrContains(
      out,
      "not in expected_skips: DeviceIdTest.GetDeviceIdZfsIsUnimplemented "
      "(4 ms)"))
      << out;
}

TEST_F(RunQemuSkipsTest, AListedGtestSkipPassesAndTheSummaryNamesNoTest) {
  flags_ = "--expected-skips=DeviceIdTest.GetDeviceIdZfsIsUnimplemented ";
  int status = -1;
  const std::string out =
      Run("--unit", absl::StrCat(kGtestSkip, kUnitPassed), &status);
  EXPECT_EQ(status, 0) << out;
}

TEST_F(RunQemuSkipsTest, AListedGtestTestThatDidNotSkipFails) {
  flags_ = "--expected-skips=A.B ";
  int status = -1;
  const std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "in expected_skips but not skipped: A.B"))
      << out;
}

// The names are compared whole.
TEST_F(RunQemuSkipsTest, AListedNameThatPrefixesASkippedOneIsNotThatOne) {
  int status = -1;
  const std::string out = RunWith(
      "one", absl::StrCat("TEST one-more SKIP (r)\n", kPassed), &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "not in expected_skips: one-more (r)"))
      << out;
  EXPECT_TRUE(absl::StrContains(out, "in expected_skips but not skipped: one"))
      << out;
}

TEST_F(RunQemuSkipsTest, ASkippedNameThatPrefixesAListedOneIsNotThatOne) {
  int status = -1;
  const std::string out = RunWith(
      "one-more", absl::StrCat("TEST one SKIP (r)\n", kPassed), &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "not in expected_skips: one (r)")) << out;
  EXPECT_TRUE(
      absl::StrContains(out, "in expected_skips but not skipped: one-more"))
      << out;
}

// guest/lib.sh's skip prints "SKIP (reason)"; "SKIPPED" is another word.
TEST_F(RunQemuSkipsTest, ALineSayingSkippedIsNotASkip) {
  int status = -1;
  const std::string out =
      RunWith("", absl::StrCat("TEST x SKIPPED (r)\n", kPassed), &status);
  EXPECT_EQ(status, 0) << out;
}

// A power cut's parent compares over both boots of every scenario.
// A unit guest that ends at its kill marker (qemu_cc_test's kill_on) is one
// boot with no parent: its pass compares too.
TEST_F(RunQemuSkipsTest, ARunKilledAtItsMarkerComparesItsSkips) {
  env_ = "FAKE_QEMU_STAYS_AT=console=ttyS0 ";
  flags_ = "--kill-on KILL-NOW ";
  int status = -1;
  const std::string unlisted =
      RunWith("", "TEST one SKIP (r)\nKILL-NOW\n", &status);
  EXPECT_NE(status, 0) << unlisted;
  EXPECT_TRUE(absl::StrContains(
      unlisted, "run-qemu.sh: skipped but not in expected_skips: one (r)"))
      << unlisted;
  flags_ = "--kill-on KILL-NOW ";
  const std::string listed =
      RunWith("one", "TEST one SKIP (r)\nKILL-NOW\n", &status);
  EXPECT_EQ(status, 0) << listed;
  EXPECT_TRUE(absl::StrContains(listed, "PASS (killed at the cut)")) << listed;
}

// A control sequence that is not a colour (an erase-line) before a skip's
// line hides nothing of it.
TEST_F(RunQemuSkipsTest, ASkipAfterAnEraseLineSequenceIsSeen) {
  int status = -1;
  const std::string out = RunWith(
      "", absl::StrCat("\x1b[KTEST mount-t SKIP (r)\n", kPassed), &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(
      out, "run-qemu.sh: skipped but not in expected_skips: mount-t (r)"))
      << out;
}

TEST_F(RunQemuSkipsTest, ASkipInThePowerCutsSecondBootFailsWhenNotListed) {
  std::ofstream(work_ / "canned.2") << "TEST one SKIP (r)\n" << kPassed;
  env_ = "FAKE_QEMU_STAYS_AT=dcfs_boot=1 ";
  flags_ = "--power-cut a ";
  int status = -1;
  const std::string out =
      RunWith("", absl::StrCat("DCFS-POWER-CUT-NOW\n", kPassed), &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "not in expected_skips: one (r)")) << out;
  EXPECT_TRUE(absl::StrContains(out, "== RESULT: FAIL (skipped checks differ"))
      << out;
}

TEST_F(RunQemuSkipsTest, ASkipInThePowerCutsSecondBootPassesWhenListed) {
  std::ofstream(work_ / "canned.2") << "TEST one SKIP (r)\n" << kPassed;
  env_ = "FAKE_QEMU_STAYS_AT=dcfs_boot=1 ";
  flags_ = "--power-cut a ";
  int status = -1;
  const std::string out =
      RunWith("one", absl::StrCat("DCFS-POWER-CUT-NOW\n", kPassed), &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "== RESULT: PASS")) << out;
}

}  // namespace
}  // namespace dcfs::testonly
