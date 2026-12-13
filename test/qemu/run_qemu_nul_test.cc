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

namespace {

namespace fs = std::filesystem;

class RunQemuNulTest : public testing::Test {
 protected:
  void SetUp() override {
    work_ = fs::path(getenv("TEST_TMPDIR")) / "nul";
    fs::remove_all(work_);
    fs::create_directories(work_ / "out");
    for (const char *file : {"kernel", "initrd", "qboot.rom", "mke2fs.conf"}) {
      std::ofstream(work_ / file) << "";
    }
  }

  // Runs run-qemu.sh (with --unit, or a guest script's name) over `log` as
  // the guest's serial output; returns what it printed and sets `status`.
  std::string Run(std::string_view mode, std::string_view log, int *status) {
    std::ofstream(work_ / "canned", std::ios::binary) << log;
    // run-qemu.sh appends to the serial log: each run starts without one.
    fs::remove(work_ / "out" / "serial.log");
    const std::string w = work_.string();
    // The mkfs tools are never run here (a guest with no disks): the fake
    // stands for them, since run-qemu.sh refuses a host's path.
    const std::string fake = fs::absolute(getenv("FAKE_QEMU")).string();
    const std::string command = absl::StrCat(
        "FAKE_QEMU_SERIAL=", w, "/canned TEST_TMPDIR=", w,
        " TEST_UNDECLARED_OUTPUTS_DIR=", w, "/out sh ",
        fs::absolute(getenv("RUN_QEMU")).string(), " ",
        mode == "--unit" ? "--unit " : "", "--qemu ", fake, " --qboot ", w,
        "/qboot.rom --mke2fs ", fake, " --mke2fs-conf ", w,
        "/mke2fs.conf --mkfs-xfs ", fake, " --mkfs-btrfs ", fake, " ", w,
        "/kernel ", w, "/initrd ", mode == "--unit" ? "" : mode, " 2>&1");
    FILE *pipe = popen(command.c_str(), "r");
    if (pipe == nullptr) {
      ADD_FAILURE() << "popen failed";
      return "";
    }
    std::string output;
    char buffer[4096];
    while (size_t got = fread(buffer, 1, sizeof buffer, pipe)) {
      output.append(buffer, got);
    }
    *status = pclose(pipe);
    return output;
  }

  fs::path work_;
};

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
