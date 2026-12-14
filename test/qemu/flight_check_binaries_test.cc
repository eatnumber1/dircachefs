// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Guest test of the flight recorder check programs run-qemu.sh calls
// (--qemu-args, --check, both taking the path of the boot's serial log): each
// refuses a stream that is not its answer (test/qemu/flight_check_main.h;
// flight_channel_check_test.cc has the channel check's cases).
// WIFEXITED and WEXITSTATUS: misc-include-cleaner attributes the POSIX macros
// to this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <string>
#include <string_view>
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
#include "test/qemu/flight_decoder_test_helpers.h"
#include "test/qemu/flight_stream.h"
#include "test/qemu/guest/flight_recorder.h"

namespace dcfs {
namespace {

using ::dcfs::testonly::Environment;
using ::dcfs::testonly::EnvironmentOfThisProcess;

namespace fs = std::filesystem;

using ::testing::HasSubstr;
using ::testing::StartsWith;

// The exit status and the two output streams of one run.
struct Result {
  int status = -1;
  std::string out;
  std::string err;
};

class FlightRecorderCheckBinaryTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(const Environment environment,
                         EnvironmentOfThisProcess());
    srcdir_ = environment.Get("TEST_SRCDIR").value_or("");
    std::string pattern = absl::StrCat(
        environment.Get("TEST_TMPDIR").value_or(""), "/flight.XXXXXX");
    ASSERT_NE(mkdtemp(pattern.data()), nullptr);
    work_ = pattern;
  }

  void TearDown() override { fs::remove_all(work_); }

  void WriteFile(const std::string &name, std::string_view content) {
    std::ofstream(work_ / name, std::ios::binary) << content;
  }

  // `program MODE LOG` with LOG `log_name` in the work directory (no
  // arguments at all if `mode` is empty).
  Result Run(const char *program, const std::string &mode,
             const std::string &log_name) {
    const fs::path path = fs::path(srcdir_) / program;
    const std::string err_path = work_ / "err";
    // $0 is the file for standard error, "$@" the command.
    std::vector<std::string> argv = {"sh", "-c", R"(exec "$@" 2>"$0")",
                                     err_path, path};
    if (!mode.empty()) {
      argv.push_back(mode);
      argv.push_back((work_ / log_name).string());
    }
    absl::StatusOr<ProgramRun> run =
        RunProgram("/bin/sh", argv, Capture::kStdout);
    EXPECT_THAT(run, absl_testing::IsOk());
    Result result;
    if (!run.ok()) return result;
    std::ifstream in(err_path);
    result.err = std::string((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());
    result.out = run->output;
    result.status =
        WIFEXITED(run->wait_status) ? WEXITSTATUS(run->wait_status) : -1;
    return result;
  }

  fs::path work_;
  std::string srcdir_;  // TEST_SRCDIR
};

// The time stamps (in the units of the trace clock; only their order matters
// to the check) of the pages of the streams below, chosen: each CPU's first
// page, the next page's step, and a time stamp later than the previous
// page's, as a ring buffer's pages are.
constexpr uint64_t kCpu0PageTime = 10;
constexpr uint64_t kCpu1PageTime = 11;
constexpr uint64_t kPageTimeStep = 1000;

// The bytes cut from the end of a stream to cut its stats record: chosen,
// fewer than the record holds.
constexpr size_t kCutBytes = 10;

// A stream like the one a two-CPU guest sends: a setup record, one page of
// events for each CPU, and the stats record.
std::string GoodStream() {
  return testonly::EncodeFlightRecord(testonly::FlightRecordKind::kSetup,
                                      "uname=6.18.55-0-virt\ncpus=2\n")
             .value() +
         testonly::EncodeFlightFrame(
             0, testonly::Page(kCpu0PageTime,
                               testonly::PrintEvent(0, "aaaaaaaa"))) +
         testonly::EncodeFlightFrame(
             1, testonly::Page(kCpu1PageTime,
                               testonly::PrintEvent(0, "bbbbbbbb"))) +
         testonly::EncodeFlightRecord(testonly::FlightRecordKind::kStats,
                                      "cpu0 read_events=1 dropped=0 overrun=0 "
                                      "commit_overrun=0 entries=0\n"
                                      "cpu1 read_events=1 dropped=0 overrun=0 "
                                      "commit_overrun=0 entries=0\n")
             .value();
}

TEST_F(FlightRecorderCheckBinaryTest, AcceptsAStreamThatIsAnAnswer) {
  WriteFile("flight.raw", GoodStream());
  Result result = Run("flight_recorder_check", "--check", "serial.log");
  EXPECT_EQ(result.status, 0) << result.err;
  EXPECT_THAT(result.out, StartsWith("flight_recorder_check: the stream ("));
}

TEST_F(FlightRecorderCheckBinaryTest, SaysWhatIsWrongWithAStreamThatIsNot) {
  std::string stream = GoodStream();
  stream.resize(stream.size() - kCutBytes);  // cuts the stats record
  WriteFile("flight.raw", stream);
  Result result = Run("flight_recorder_check", "--check", "serial.log");
  EXPECT_EQ(result.status, 1);
  EXPECT_THAT(result.err, StartsWith("flight_recorder_check: "));
  EXPECT_THAT(result.err, HasSubstr("the stream is cut"));
}

TEST_F(FlightRecorderCheckBinaryTest, RefusesAMissingFile) {
  Result result = Run("flight_recorder_check", "--check", "serial.log");
  EXPECT_EQ(result.status, 1);
  EXPECT_THAT(result.err, HasSubstr("cannot open"));
}

TEST_F(FlightRecorderCheckBinaryTest, ArgumentsThatAreNotAModeAndALogAreUsage) {
  Result result = Run("flight_recorder_check", "", "");
  EXPECT_EQ(result.status, 2);
  EXPECT_THAT(result.err, HasSubstr("usage: flight_recorder_check"));
}

TEST_F(FlightRecorderCheckBinaryTest, QemuArgsNameTheBootsFile) {
  Result result = Run("flight_recorder_check", "--qemu-args", "boot2.log");
  EXPECT_EQ(result.status, 0);
  EXPECT_THAT(result.out, HasSubstr(absl::StrCat("path=", work_.string(),
                                                 "/flight-boot2.raw ")));
}

// The stream of a two-CPU guest that ran flight_recorder_test: `per_cpu`
// markers on each CPU, 90 to a page (a page holds 4096 bytes, a marker 40).
std::string MarkerStream(int per_cpu) {
  constexpr int kMarkersPerPage = 90;
  std::string pages;
  uint64_t time_stamp = kCpu0PageTime;
  for (int first = 0; first < per_cpu; first += kMarkersPerPage) {
    for (int cpu = 0; cpu < testonly::kFlightMarkerCpus; ++cpu) {
      std::string records;
      for (int i = first; i < per_cpu && i < first + kMarkersPerPage; ++i) {
        records += testonly::MarkerEvent(cpu, i);
      }
      pages +=
          testonly::EncodeFlightFrame(cpu, testonly::Page(time_stamp, records));
    }
    time_stamp += kPageTimeStep;
  }
  return testonly::EncodeFlightRecord(testonly::FlightRecordKind::kSetup,
                                      "uname=6.18.55-0-virt\ncpus=2\n")
             .value() +
         pages +
         testonly::EncodeFlightRecord(
             testonly::FlightRecordKind::kStats,
             absl::StrCat("cpu0 read_events=", per_cpu,
                          " dropped=0 overrun=0 commit_overrun=0 entries=0\n",
                          "cpu1 read_events=", per_cpu,
                          " dropped=0 overrun=0 commit_overrun=0 entries=0\n"))
             .value();
}

TEST_F(FlightRecorderCheckBinaryTest, TheMarkersCheckAcceptsEveryMarker) {
  WriteFile("flight.raw", MarkerStream(testonly::kFlightMarkersPerCpu));
  Result result = Run("flight_recorder_markers_check", "--check", "serial.log");
  EXPECT_EQ(result.status, 0) << result.err;
  EXPECT_THAT(result.out, StartsWith("flight_recorder_markers_check: "));
}

TEST_F(FlightRecorderCheckBinaryTest, TheMarkersCheckRefusesALostMarker) {
  WriteFile("flight.raw", MarkerStream(testonly::kFlightMarkersPerCpu - 1));
  Result result = Run("flight_recorder_markers_check", "--check", "serial.log");
  EXPECT_EQ(result.status, 1);
  EXPECT_THAT(result.err, HasSubstr("cpu0 has 299 markers, want 300"));
}

TEST_F(FlightRecorderCheckBinaryTest, TheMarkersCheckRefusesAPlainStream) {
  // The stream of flight_recorder_check's tests: well formed, no markers.
  WriteFile("flight.raw", GoodStream());
  Result result = Run("flight_recorder_markers_check", "--check", "serial.log");
  EXPECT_EQ(result.status, 1);
  EXPECT_THAT(result.err, HasSubstr("markers, want"));
}

TEST_F(FlightRecorderCheckBinaryTest, TheFailedCheckAcceptsAnEmptyFileOnly) {
  WriteFile("flight.raw", "");
  Result empty = Run("flight_recorder_failed_check", "--check", "serial.log");
  EXPECT_EQ(empty.status, 0) << empty.err;
  EXPECT_THAT(empty.out, StartsWith("flight_recorder_failed_check: "));

  WriteFile("flight.raw", GoodStream());
  Result sent = Run("flight_recorder_failed_check", "--check", "serial.log");
  EXPECT_EQ(sent.status, 1);
  EXPECT_THAT(sent.err, HasSubstr("the failed recorder sent"));
}

TEST_F(FlightRecorderCheckBinaryTest, TheKilledCheckWantsTheHungTasksEvent) {
  // A stream with no event of the hung task, whatever else it holds.
  WriteFile("flight.raw", GoodStream());
  Result result = Run("flight_recorder_killed_check", "--check", "serial.log");
  EXPECT_EQ(result.status, 1);
  EXPECT_THAT(result.err, HasSubstr("no event of dcfs-hung"));
}

}  // namespace
}  // namespace dcfs
