// SPDX-License-Identifier: MIT
// Host-side test of pressure_probe, the program run-qemu.sh asks for a run's
// pressure notes (--begin, --end, --verdict), and of how it reads the "some"
// total of a PSI file through them.
#include <stdlib.h>
#include <sys/wait.h>

#include <filesystem>
#include <fstream>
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

namespace dcfs {
namespace {

namespace fs = std::filesystem;

class PressureProbeTest : public testing::Test {
 protected:
  void SetUp() override {
    probe_ = fs::absolute(getenv("PRESSURE_PROBE"));
    std::string pattern = absl::StrCat(getenv("TEST_TMPDIR"), "/probe.XXXXXX");
    ASSERT_NE(mkdtemp(pattern.data()), nullptr);
    work_ = pattern;
  }

  void TearDown() override {
    unsetenv("DCFS_PRESSURE_FILE");
    unsetenv("DCFS_IO_PRESSURE_FILE");
    fs::remove_all(work_);
  }

  std::string Write(std::string_view content, std::string_view name = "psi") {
    const fs::path path = work_ / name;
    std::ofstream(path) << content;
    return path;
  }

  struct Outcome {
    int exit_code = -1;
    std::string out;
    std::string err;
  };

  // Runs the probe with `args`; its standard error goes to a file because
  // RunProgram captures the standard output alone or both interleaved.
  Outcome Probe(const std::vector<std::string> &args) {
    const std::string err_path = work_ / "err";
    std::vector<std::string> argv = {"sh", "-c",
                                     "exec \"$0\" \"$@\" 2>\"$ERR\"", probe_};
    argv.insert(argv.end(), args.begin(), args.end());
    setenv("ERR", err_path.c_str(), 1);
    absl::StatusOr<ProgramRun> run =
        RunProgram("/bin/sh", argv, Capture::kStdout);
    EXPECT_THAT(run, absl_testing::IsOk());
    if (!run.ok()) {
      return {};
    }
    std::ifstream err(err_path);
    std::string err_text((std::istreambuf_iterator<char>(err)),
                         std::istreambuf_iterator<char>());
    return {WIFEXITED(run->wait_status) ? WEXITSTATUS(run->wait_status) : -1,
            run->output, err_text};
  }

  fs::path work_;
  std::string probe_;
};

std::string Psi(std::string_view total) {
  return absl::StrCat("some avg10=0.00 avg60=0.00 avg300=0.00 total=", total,
                      "\nfull avg10=0.00 avg60=0.00 avg300=0.00 total=9\n");
}

// --begin STATE, --end STATE START END LOG and --verdict STATE TEXT are what
// run-qemu.sh calls: the CPU file is $DCFS_PRESSURE_FILE and the IO file
// $DCFS_IO_PRESSURE_FILE. A 10 s run in which the CPU pressure moved 4 s and
// the IO pressure 2 s.
class PressureRunTest : public PressureProbeTest {
 protected:
  void SetUp() override {
    PressureProbeTest::SetUp();
    setenv("DCFS_PRESSURE_FILE", Write(Psi("100"), "cpu").c_str(), 1);
    setenv("DCFS_IO_PRESSURE_FILE", Write(Psi("50"), "io").c_str(), 1);
    state_ = work_ / "state";
  }

  Outcome End(std::string_view cpu_after, std::string_view io_after) {
    Write(Psi(cpu_after), "cpu");
    Write(Psi(io_after), "io");
    return Probe({"--end", state_, "1000", "1010", work_ / "log"});
  }

  std::string state_;
};

// The total at --begin is the "some" one, not the "full" one after it.
TEST_F(PressureRunTest, ReadsTheSomeTotalNotTheFullOne) {
  Write(
      "some avg10=0.00 avg60=0.10 avg300=0.20 total=100\n"
      "full avg10=0.00 avg60=0.00 avg300=0.00 total=789\n",
      "cpu");
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  EXPECT_THAT(End("1000100", "2000050").out,
              testing::HasSubstr("host CPU pressure 1.0 s (10% of the wall)"));
}

// A file that gives no total at --begin gives no note at --end.
TEST_F(PressureRunTest, AFileWithNoUsableTotalIsNotAvailable) {
  const std::string cpu = Write("", "cpu");
  for (std::string_view bad :
       {"full avg10=0.00 avg60=0.00 avg300=0.00 total=789\n",
        "some avg10=0.00 avg60=0.00 avg300=0.00\n",
        "some avg10=0.00 avg60=0.00 avg300=0.00 total=12x\n",
        "some avg10=0.00 avg60=0.00 avg300=0.00 total=\n",
        "some avg10=0.00 avg60=0.00 avg300=0.00 "
        "total=99999999999999999999\n"}) {
    Write(bad, "cpu");
    EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
    const Outcome outcome = End("1000100", "2000050");
    EXPECT_THAT(outcome.out,
                testing::HasSubstr(absl::StrCat(
                    "host CPU pressure not available (", cpu, ")")))
        << bad;
  }
}

// What run-qemu.sh no longer calls: a bare file is not a mode.
TEST_F(PressureRunTest, ABareFileIsNotAMode) {
  const Outcome outcome = Probe({Write(Psi("5"))});
  EXPECT_EQ(outcome.exit_code, 2);
  EXPECT_EQ(outcome.out, "");
  EXPECT_THAT(outcome.err, testing::Not(testing::IsEmpty()));
}

// A new run does not inherit the notes of the one before it in the same STATE.
TEST_F(PressureRunTest, BeginForgetsTheNotesOfAnEarlierRun) {
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  EXPECT_EQ(End("4000100", "2000050").exit_code, 0);
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  EXPECT_EQ(Probe({"--verdict", state_, "FAIL (x)"}).out, "FAIL (x)\n");
}

TEST_F(PressureRunTest, EndAssignsTheNotesForTheShell) {
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  const Outcome outcome = End("1000100", "2000050");
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_EQ(outcome.out,
            "LOAD_NOTE='host CPU pressure 1.0 s (10% of the wall)'\n"
            "LOAD_TAG=''\n");
}

TEST_F(PressureRunTest, ALoadStarvedRunIsTaggedAndLogged) {
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  const Outcome outcome = End("4000100", "2000050");
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_EQ(outcome.out,
            "LOAD_NOTE='host CPU pressure 4.0 s (40% of the wall)'\n"
            "LOAD_TAG=' [load-starved]'\n");
  EXPECT_THAT(outcome.err,
              testing::HasSubstr("load-starved: the host had a "
                                 "task waiting for a CPU for 20%"));
  std::ifstream log(work_ / "log");
  std::string text((std::istreambuf_iterator<char>(log)),
                   std::istreambuf_iterator<char>());
  EXPECT_THAT(text, testing::HasSubstr("load-starved: the host had a task"));
}

TEST_F(PressureRunTest, AFailedVerdictCarriesBothNotes) {
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  EXPECT_EQ(End("4000100", "2000050").exit_code, 0);
  const Outcome outcome =
      Probe({"--verdict", state_, "FAIL (timeout; see /log)"});
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_EQ(outcome.out,
            "FAIL (timeout; see /log; host CPU pressure 4.0 s (40% of the "
            "wall), IO pressure 2.0 s (20% of the wall)) [load-starved]\n");
  EXPECT_EQ(Probe({"--verdict", state_, "PASS (3s)"}).out,
            "PASS (3s) [load-starved]\n");
}

TEST_F(PressureRunTest, WithoutAnEndAVerdictIsTheTextAlone) {
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  EXPECT_EQ(Probe({"--verdict", state_, "FAIL (x)"}).out, "FAIL (x)\n");
}

TEST_F(PressureRunTest, AHostWithoutPressureFilesSaysNotAvailable) {
  setenv("DCFS_PRESSURE_FILE", (work_ / "none").c_str(), 1);
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  const Outcome outcome =
      Probe({"--end", state_, "1000", "1010", work_ / "log"});
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_EQ(outcome.out,
            absl::StrCat("LOAD_NOTE='host CPU pressure not available (",
                         work_.string(), "/none)'\nLOAD_TAG=''\n"));
}

}  // namespace
}  // namespace dcfs
