// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// scripts/run-qemu.sh's verdict when the serial log holds a NUL byte (a guest
// can print one: a test that dumps a file, a kernel line cut short). The
// host's grep is GNU grep, which calls such a file binary: without -a it
// prints "binary file matches" in place of the line, so a passed unit test
// had no verdict line, and it lets ^ match after the NUL, so
// "x<NUL>ALL-TESTS-PASSED" passed a guest that never printed the line. A fake
// qemu (fake_qemu.cc) prints the canned log; nothing here needs root or a
// kernel. This runs on the host because the guest's grep is busybox, which
// shows neither. Environment, from BUILD.bazel: RUN_QEMU, FAKE_QEMU.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "gtest/gtest.h"
#include "test/qemu/run_qemu_fake.h"

namespace dcfs::testonly {
namespace {

class RunQemuNulTest : public RunQemuFake {};

constexpr std::string_view kMem =
    "MEM total=268435456 min_avail=200000000 peak_used=50000000 "
    "peak_shmem=1000000\n";

// The control: the same logs with no NUL in them.
TEST_F(RunQemuNulTest, TheCannedLogsPassWithoutANul) {
  int status = -1;
  std::string out = Run(
      "--unit", absl::StrCat("TEST first PASS\n", kMem, "DCFS-TEST-EXIT=0\n"),
      &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "== RESULT: PASS")) << out;
  out = Run("boot.sh", absl::StrCat(kMem, "ALL-TESTS-PASSED\n"), &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "== RESULT: PASS")) << out;
}

// The line of a failed unit test with the passing line after a NUL in it:
// the second grep of that pipeline reads a pipe, which is as binary.
TEST_F(RunQemuNulTest, AFailedUnitTestsExitLineIsReadWhole) {
  int status = -1;
  const std::string out =
      Run("--unit",
          absl::StrCat(
              "TEST first PASS\n", kMem,
              std::string_view("DCFS-TEST-EXIT=1\0DCFS-TEST-EXIT=0\n", 34)),
          &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "== RESULT: FAIL")) << out;
}

TEST_F(RunQemuNulTest, APassedUnitTestWithANulInItsLogPasses) {
  int status = -1;
  const std::string out =
      Run("--unit",
          absl::StrCat("TEST first PASS\n", std::string_view("a\0b\n", 4), kMem,
                       "DCFS-TEST-EXIT=0\n"),
          &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "== RESULT: PASS")) << out;
}

TEST_F(RunQemuNulTest, ThePassLineAfterANulIsNotAtALineStart) {
  int status = -1;
  const std::string out =
      Run("boot.sh",
          absl::StrCat(kMem, std::string_view("x\0ALL-TESTS-PASSED\n", 19)),
          &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "== RESULT: FAIL")) << out;
}

// The same for the line that fails a guest: after a NUL it is not a
// TEST-FAILED line, and at a line start it still is one.
TEST_F(RunQemuNulTest, AFailLineIsReadInALogWithANul) {
  int status = -1;
  const std::string out = Run("boot.sh",
                              absl::StrCat(kMem, std::string_view("a\0b\n", 4),
                                           "TEST-FAILED\nALL-TESTS-PASSED\n"),
                              &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "== RESULT: FAIL")) << out;
}

}  // namespace
}  // namespace dcfs::testonly
