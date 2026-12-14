// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Guest test of flight_channel_check, the program run-qemu.sh calls for
// the flight recorder's channel (--qemu-args, --check, both taking the path of
// the boot's serial log, serial.log for the default boot): the check must fail
// on every file that is not exactly the pattern, or a test built on it would
// pass whatever the channel did, and each boot of a multi-boot test must get a
// file of its own, or QEMU's truncate-on-open would lose the first boot's.
// WIFEXITED and WEXITSTATUS, and mkdtemp: misc-include-cleaner attributes
// them to this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>

#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <string>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/subprocess.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"
#include "test/qemu/flight_channel_pattern.h"

namespace dcfs {
namespace {

using ::dcfs::testonly::Environment;
using ::dcfs::testonly::EnvironmentOfThisProcess;

namespace fs = std::filesystem;

using ::testing::HasSubstr;

// The byte the flipped-byte case damages: chosen, in the middle of the first
// 64 KiB and on no boundary of a 256-byte block, so the check must say the
// exact offset.
constexpr size_t kFlippedByte = 12345;

class FlightChannelCheckTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(const Environment environment,
                         EnvironmentOfThisProcess());
    check_ = fs::path(environment.Get("TEST_SRCDIR").value_or("")) /
             "flight_channel_check";
    std::string pattern = absl::StrCat(
        environment.Get("TEST_TMPDIR").value_or(""), "/flight.XXXXXX");
    ASSERT_NE(mkdtemp(pattern.data()), nullptr);
    work_ = pattern;
  }

  void TearDown() override { fs::remove_all(work_); }

  void WriteFile(const std::string &name, const std::string &content) {
    std::ofstream(work_ / name, std::ios::binary) << content;
  }

  // The exit status of `check_ MODE LOG` and its standard output, LOG being
  // `log_name` in the work directory.
  int Run(const std::string &mode, const std::string &log_name,
          std::string *out) {
    absl::StatusOr<ProgramRun> run = RunProgram(
        check_,
        std::vector<std::string>{check_, mode, (work_ / log_name).string()},
        Capture::kStdout);
    EXPECT_THAT(run, absl_testing::IsOk());
    if (!run.ok()) {
      return -1;
    }
    *out = run->output;
    return WIFEXITED(run->wait_status) ? WEXITSTATUS(run->wait_status) : -1;
  }

  // The exit status of `--check LOG`, with its standard error in `err`.
  int Check(const std::string &log_name, std::string *err) {
    std::string err_path = work_ / "err";
    // $0 is the file for standard error, "$@" the command.
    std::vector<std::string> argv = {
        "sh",   "-c",      R"(exec "$@" 2>"$0")",      err_path,
        check_, "--check", (work_ / log_name).string()};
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
  WriteFile("flight.raw", Pattern());
  std::string err;
  EXPECT_EQ(Check("serial.log", &err), 0) << err;
}

TEST_F(FlightChannelCheckTest, RefusesAMissingFile) {
  std::string err;
  EXPECT_EQ(Check("serial.log", &err), 1);
  EXPECT_THAT(err, HasSubstr("cannot open"));
}

TEST_F(FlightChannelCheckTest, RefusesAnEmptyFile) {
  WriteFile("flight.raw", "");
  std::string err;
  EXPECT_EQ(Check("serial.log", &err), 1);
  EXPECT_THAT(err, HasSubstr("has 0 bytes"));
}

TEST_F(FlightChannelCheckTest, RefusesAShortFile) {
  std::string pattern = Pattern();
  pattern.pop_back();
  WriteFile("flight.raw", pattern);
  std::string err;
  EXPECT_EQ(Check("serial.log", &err), 1);
  EXPECT_THAT(err, HasSubstr("has 299999 bytes"));
}

TEST_F(FlightChannelCheckTest, RefusesALongFile) {
  WriteFile("flight.raw", Pattern() + "x");
  std::string err;
  EXPECT_EQ(Check("serial.log", &err), 1);
  EXPECT_THAT(err, HasSubstr("has 300001 bytes"));
}

TEST_F(FlightChannelCheckTest, RefusesOneFlippedByteAndSaysWhere) {
  std::string pattern = Pattern();
  pattern[kFlippedByte] = static_cast<char>(~pattern[kFlippedByte]);
  WriteFile("flight.raw", pattern);
  std::string err;
  EXPECT_EQ(Check("serial.log", &err), 1);
  EXPECT_THAT(
      err, HasSubstr(absl::StrCat("first difference at byte ", kFlippedByte)));
}

TEST_F(FlightChannelCheckTest, QemuArgsNameTheFileInTheDirectory) {
  std::string out;
  ASSERT_EQ(Run("--qemu-args", "serial.log", &out), 0);
  EXPECT_THAT(out,
              HasSubstr(absl::StrCat("path=", work_.string(), "/flight.raw ")));
  EXPECT_THAT(out, HasSubstr("-device virtconsole,chardev=flight"));
}

TEST_F(FlightChannelCheckTest, QemuArgsNameTheBootsFile) {
  std::string out;
  ASSERT_EQ(Run("--qemu-args", "boot1.log", &out), 0);
  EXPECT_THAT(out, HasSubstr(absl::StrCat("path=", work_.string(),
                                          "/flight-boot1.raw ")));
}

TEST_F(FlightChannelCheckTest, CheckChecksTheBootsFile) {
  WriteFile("flight-boot1.raw", Pattern());
  std::string err;
  EXPECT_EQ(Check("boot1.log", &err), 0) << err;
}

TEST_F(FlightChannelCheckTest, TwoBootsInOneDirectoryAreIndependent) {
  WriteFile("flight-first.raw", Pattern());
  WriteFile("flight-second.raw", "wrong");
  std::string err1;
  EXPECT_EQ(Check("first.log", &err1), 0) << err1;
  std::string err2;
  EXPECT_EQ(Check("second.log", &err2), 1);
  EXPECT_THAT(err2, HasSubstr("first difference at byte 0"));
}

TEST_F(FlightChannelCheckTest, ALogNameWithoutTheLogSuffixKeepsItsWholeStem) {
  std::string out;
  ASSERT_EQ(Run("--qemu-args", "boot1", &out), 0);
  EXPECT_THAT(out, HasSubstr("/flight-boot1.raw "));
}

TEST_F(FlightChannelCheckTest, ACharacterOutsideTheSafeSetBecomesAnUnderscore) {
  std::string out;
  ASSERT_EQ(Run("--qemu-args", "a b:c.log", &out), 0);
  EXPECT_THAT(out, HasSubstr("/flight-a_b_c.raw "));
}

TEST_F(FlightChannelCheckTest, RefusesALogNameThatIsNotAFileName) {
  for (const std::string &bad :
       std::vector<std::string>{"", ".log", ".", "..", "..log", "...log"}) {
    for (const std::string &mode :
         std::vector<std::string>{"--check", "--qemu-args"}) {
      std::string out;
      EXPECT_EQ(Run(mode, bad, &out), 2) << mode << " " << bad;
    }
  }
}

TEST_F(FlightChannelCheckTest, TheOldDirectoryAndNameFormIsAUsageError) {
  for (const std::string &mode :
       std::vector<std::string>{"--check", "--qemu-args"}) {
    absl::StatusOr<ProgramRun> run = RunProgram(
        check_,
        std::vector<std::string>{check_, mode, work_.string(), "boot1.log"},
        Capture::kStdout);
    ASSERT_THAT(run, absl_testing::IsOk());
    EXPECT_EQ(WEXITSTATUS(run->wait_status), 2) << mode;
  }
}

TEST_F(FlightChannelCheckTest, AnotherModeIsAUsageError) {
  std::string out;
  EXPECT_EQ(Run("--nothing", "serial.log", &out), 2);
}

}  // namespace
}  // namespace dcfs
