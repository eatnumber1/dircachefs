// SPDX-License-Identifier: MIT
// Host-side test of flight_channel_check, the program run-qemu.sh calls for
// the flight recorder's channel (--qemu-args, --check): the check must fail on
// every file that is not exactly the pattern, or a test built on it would
// pass whatever the channel did.
#include <stdlib.h>
#include <sys/wait.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/subprocess.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/flight_channel_pattern.h"

namespace dcfs {
namespace {

namespace fs = std::filesystem;

using ::testing::HasSubstr;

class FlightChannelCheckTest : public testing::Test {
 protected:
  void SetUp() override {
    check_ = fs::absolute(getenv("FLIGHT_CHANNEL_CHECK"));
    std::string pattern = absl::StrCat(getenv("TEST_TMPDIR"), "/flight.XXXXXX");
    ASSERT_NE(mkdtemp(pattern.data()), nullptr);
    work_ = pattern;
  }

  void TearDown() override { fs::remove_all(work_); }

  void WriteFile(const std::string &content) {
    std::ofstream(work_ / "flight.raw", std::ios::binary) << content;
  }

  // The exit status of `--check DIR`, with its standard error in `err`.
  int Check(std::string *err) {
    const std::string err_path = work_ / "err";
    std::vector<std::string> argv = {"sh", "-c",
                                     "exec \"$0\" \"$@\" 2>\"$ERR\"", check_,
                                     "--check", work_};
    setenv("ERR", err_path.c_str(), 1);
    absl::StatusOr<ProgramRun> run =
        RunProgram("/bin/sh", argv, Capture::kStdout);
    EXPECT_THAT(run, absl_testing::IsOk());
    if (!run.ok()) {
      return -1;
    }
    std::ifstream in(err_path);
    *err = std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
    return WIFEXITED(run->wait_status) ? WEXITSTATUS(run->wait_status) : -1;
  }

  fs::path work_;
  std::string check_;
};

std::string Pattern() {
  return testonly::FlightPattern(testonly::kFlightPatternBytes);
}

TEST_F(FlightChannelCheckTest, AcceptsExactlyThePattern) {
  WriteFile(Pattern());
  std::string err;
  EXPECT_EQ(Check(&err), 0) << err;
}

TEST_F(FlightChannelCheckTest, RefusesAMissingFile) {
  std::string err;
  EXPECT_EQ(Check(&err), 1);
  EXPECT_THAT(err, HasSubstr("cannot open"));
}

TEST_F(FlightChannelCheckTest, RefusesAnEmptyFile) {
  WriteFile("");
  std::string err;
  EXPECT_EQ(Check(&err), 1);
  EXPECT_THAT(err, HasSubstr("has 0 bytes"));
}

TEST_F(FlightChannelCheckTest, RefusesAShortFile) {
  std::string pattern = Pattern();
  pattern.pop_back();
  WriteFile(pattern);
  std::string err;
  EXPECT_EQ(Check(&err), 1);
  EXPECT_THAT(err, HasSubstr("has 299999 bytes"));
}

TEST_F(FlightChannelCheckTest, RefusesALongFile) {
  WriteFile(Pattern() + "x");
  std::string err;
  EXPECT_EQ(Check(&err), 1);
  EXPECT_THAT(err, HasSubstr("has 300001 bytes"));
}

TEST_F(FlightChannelCheckTest, RefusesOneFlippedByteAndSaysWhere) {
  std::string pattern = Pattern();
  pattern[12345] = static_cast<char>(pattern[12345] ^ 0xff);
  WriteFile(pattern);
  std::string err;
  EXPECT_EQ(Check(&err), 1);
  EXPECT_THAT(err, HasSubstr("first difference at byte 12345"));
}

TEST_F(FlightChannelCheckTest, QemuArgsNameTheFileInTheDirectory) {
  absl::StatusOr<ProgramRun> run = RunProgram(
      check_, std::vector<std::string>{check_, "--qemu-args", work_.string()},
      Capture::kStdout);
  ASSERT_THAT(run, absl_testing::IsOk());
  EXPECT_THAT(run->output, HasSubstr(absl::StrCat("path=", work_.string(),
                                                  "/flight.raw")));
  EXPECT_THAT(run->output, HasSubstr("-device virtconsole,chardev=flight"));
}

TEST_F(FlightChannelCheckTest, AnotherModeIsAUsageError) {
  absl::StatusOr<ProgramRun> run = RunProgram(
      check_, std::vector<std::string>{check_, "--nothing", work_.string()},
      Capture::kStdout);
  ASSERT_THAT(run, absl_testing::IsOk());
  EXPECT_EQ(WEXITSTATUS(run->wait_status), 2);
}

}  // namespace
}  // namespace dcfs
