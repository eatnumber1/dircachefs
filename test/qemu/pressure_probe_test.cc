// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Guest test of pressure_probe, the program run-qemu.sh asks for a run's
// pressure notes (--begin, --end, --verdict), and of how it reads the "some"
// total of a PSI file through them.
// include-cleaner looks for mkdtemp and the W* macros in <stdlib.h>, not
// <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <stdlib.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "dcfs/subprocess.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

namespace dcfs {
namespace {

namespace fs = std::filesystem;

class PressureProbeTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(env_, EnvironmentOfThisProcess());
    std::string srcdir = env_.Get("TEST_SRCDIR").value_or("");
    ASSERT_FALSE(srcdir.empty());
    probe_ = fs::path(srcdir) / "pressure_probe";
    std::string tmpdir = env_.Get("TEST_TMPDIR").value_or("");
    ASSERT_FALSE(tmpdir.empty());
    std::string pattern = absl::StrCat(tmpdir, "/probe.XXXXXX");
    ASSERT_NE(mkdtemp(pattern.data()), nullptr);
    work_ = pattern;
  }

  void TearDown() override { fs::remove_all(work_); }

  std::string Write(std::string_view content, std::string_view name = "psi") {
    fs::path path = work_ / name;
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
    std::string err_path = work_ / "err";
    std::vector<std::string> argv = {"sh", "-c", R"(exec "$0" "$@" 2>"$ERR")",
                                     probe_};
    argv.insert(argv.end(), args.begin(), args.end());
    std::vector<std::pair<std::string, std::string>> variables =
        env_.With("ERR", err_path).Entries();
    absl::StatusOr<ProgramRun> run =
        RunProgram("/bin/sh", argv, Capture::kStdout,
                   {.environment = variables, .replace_environment = true});
    EXPECT_THAT(run, absl_testing::IsOk());
    if (!run.ok()) {
      return {};
    }
    std::ifstream err(err_path);
    std::string err_text((std::istreambuf_iterator<char>(err)),
                         std::istreambuf_iterator<char>());
    return {.exit_code = WIFEXITED(run->wait_status)
                             ? WEXITSTATUS(run->wait_status)
                             : -1,
            .out = run->output,
            .err = err_text};
  }

  fs::path work_;
  std::string probe_;
  // What the probe runs with: this process's own, less what a test changes.
  Environment env_;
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
    env_ = env_.With("DCFS_PRESSURE_FILE", Write(Psi("100"), "cpu"));
    env_ = env_.With("DCFS_IO_PRESSURE_FILE", Write(Psi("50"), "io"));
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
  std::string cpu = Write("", "cpu");
  // A total past int64: SimpleAtoi refuses it.
  constexpr std::string_view kTotalTooBig =
      "some avg10=0.00 avg60=0.00 avg300=0.00 "
      "total=99999999999999999999\n";
  for (std::string_view bad : std::vector<std::string_view>{
           "full avg10=0.00 avg60=0.00 avg300=0.00 total=789\n",
           "some avg10=0.00 avg60=0.00 avg300=0.00\n",
           "some avg10=0.00 avg60=0.00 avg300=0.00 total=12x\n",
           "some avg10=0.00 avg60=0.00 avg300=0.00 total=\n", kTotalTooBig}) {
    Write(bad, "cpu");
    EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
    Outcome outcome = End("1000100", "2000050");
    EXPECT_THAT(outcome.out,
                testing::HasSubstr(absl::StrCat(
                    "host CPU pressure not available (", cpu, ")")))
        << bad;
  }
}

// What run-qemu.sh no longer calls: a bare file is not a mode.
TEST_F(PressureRunTest, ABareFileIsNotAMode) {
  Outcome outcome = Probe({Write(Psi("5"))});
  EXPECT_EQ(outcome.exit_code, 2);
  EXPECT_EQ(outcome.out, "");
  EXPECT_THAT(outcome.err, testing::Not(testing::IsEmpty()));
}

// 1e9 s after the epoch is September 2001: a wall clock is past it.
constexpr double kAfter2001 = 1e9;

// --now is the wall clock as seconds since the epoch with nine decimals, the
// form `date +%s.%N` had; --epoch is the whole seconds of the same clock.
TEST_F(PressureRunTest, NowIsSecondsWithNineDecimals) {
  Outcome now = Probe({"--now"});
  EXPECT_EQ(now.exit_code, 0) << now.err;
  EXPECT_THAT(now.out, testing::MatchesRegex("[0-9]+\\.[0-9]{9}\n"));
  double seconds = 0;
  ASSERT_TRUE(absl::SimpleAtod(now.out, &seconds)) << now.out;
  EXPECT_GT(seconds, kAfter2001);
}

// No reading is compared with another: the wall clock may be set back.
TEST_F(PressureRunTest, EpochIsWholeSeconds) {
  Outcome epoch = Probe({"--epoch"});
  EXPECT_EQ(epoch.exit_code, 0) << epoch.err;
  EXPECT_THAT(epoch.out, testing::MatchesRegex("[0-9]+\n"));
  double whole = 0;
  ASSERT_TRUE(absl::SimpleAtod(epoch.out, &whole)) << epoch.out;
  EXPECT_GT(whole, kAfter2001);
}

// An argument after the clock's mode makes it no mode at all.
TEST_F(PressureRunTest, AnExtraArgumentToTheClockIsNotAMode) {
  for (std::string_view mode : {"--now", "--epoch"}) {
    Outcome outcome = Probe({std::string(mode), "extra"});
    EXPECT_EQ(outcome.exit_code, 2) << mode;
    EXPECT_EQ(outcome.out, "") << mode;
    EXPECT_THAT(outcome.err, testing::Not(testing::IsEmpty())) << mode;
  }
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
  Outcome outcome = End("1000100", "2000050");
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_EQ(outcome.out,
            "LOAD_NOTE='host CPU pressure 1.0 s (10% of the wall)'\n"
            "LOAD_TAG=''\n");
}

TEST_F(PressureRunTest, ALoadStarvedRunIsTaggedAndLogged) {
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  Outcome outcome = End("4000100", "2000050");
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
  Outcome outcome = Probe({"--verdict", state_, "FAIL (timeout; see /log)"});
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_EQ(outcome.out,
            "FAIL (timeout; see /log; host CPU pressure 4.0 s (40% of the "
            "wall), IO pressure 2.0 s (20% of the wall)) [load-starved]\n");
  EXPECT_EQ(Probe({"--verdict", state_, "PASS (3s)"}).out,
            "PASS (3s) [load-starved]\n");
}

TEST_F(PressureRunTest, AHangSuspectedVerdictCarriesBothNotes) {
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  EXPECT_EQ(End("4000100", "2000050").exit_code, 0);
  EXPECT_EQ(
      Probe({"--verdict", state_, "HANG-SUSPECTED (guest limit 2 s)"}).out,
      "HANG-SUSPECTED (guest limit 2 s; host CPU pressure 4.0 s (40% of "
      "the wall), IO pressure 2.0 s (20% of the wall)) [load-starved]\n");
}

// The guest's sampler prints an ACTIVITY line a minute (guest/mem_sampler.h):
// the last one says whether a guest its limit killed was working or stopped.
TEST_F(PressureRunTest, ARunThatDidNotPassCarriesTheLastGuestActivity) {
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  Write(
      "boot\nACTIVITY up=60.01 switches=+900 forks=+7 disk_requests=+40\n"
      "\x1b[0mACTIVITY up=120.02 switches=+5 forks=+0 disk_requests=+0\r\n"
      "not ACTIVITY up=180\n",
      "log");
  EXPECT_EQ(End("100", "50").exit_code, 0);
  EXPECT_EQ(
      Probe({"--verdict", state_, "HANG-SUSPECTED (guest limit 2 s)"}).out,
      "HANG-SUSPECTED (guest limit 2 s; host CPU pressure 0.0 s (0% of the "
      "wall), IO pressure 0.0 s (0% of the wall); last guest activity "
      "up=120.02 switches=+5 forks=+0 disk_requests=+0)\n");
  EXPECT_EQ(Probe({"--verdict", state_, "PASS (3s)"}).out, "PASS (3s)\n");
}

// A kernel line can cut a guest's line short with a NUL (run_qemu_nul_test).
TEST_F(PressureRunTest, AnActivityLineIsCutAtANul) {
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  // The NUL is inside the line; the newline and the terminator are not.
  constexpr char kCutLine[] = "ACTIVITY up=60.01 swi\0tches=+9\n";
  Write(std::string_view(kCutLine, sizeof(kCutLine) - 2), "log");
  EXPECT_EQ(End("100", "50").exit_code, 0);
  EXPECT_EQ(Probe({"--verdict", state_, "FAIL (x)"}).out,
            "FAIL (x; host CPU pressure 0.0 s (0% of the wall), IO pressure "
            "0.0 s (0% of the wall); last guest activity up=60.01 swi)\n");
}

// A later run in the same state does not report an earlier run's activity.
TEST_F(PressureRunTest, ARunWithoutAnActivityLineReportsNone) {
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  Write("ACTIVITY up=60.01 switches=+900 forks=+7 disk_requests=+40\n", "log");
  EXPECT_EQ(End("100", "50").exit_code, 0);
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  Write("boot\n", "log");
  EXPECT_EQ(End("100", "50").exit_code, 0);
  EXPECT_EQ(Probe({"--verdict", state_, "FAIL (x)"}).out,
            "FAIL (x; host CPU pressure 0.0 s (0% of the wall), IO pressure "
            "0.0 s (0% of the wall))\n");
}

TEST_F(PressureRunTest, WithoutAnEndAVerdictIsTheTextAlone) {
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  EXPECT_EQ(Probe({"--verdict", state_, "FAIL (x)"}).out, "FAIL (x)\n");
}

TEST_F(PressureRunTest, AHostWithoutPressureFilesSaysNotAvailable) {
  env_ = env_.With("DCFS_PRESSURE_FILE", (work_ / "none").string());
  EXPECT_EQ(Probe({"--begin", state_}).exit_code, 0);
  Outcome outcome = Probe({"--end", state_, "1000", "1010", work_ / "log"});
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_EQ(outcome.out,
            absl::StrCat("LOAD_NOTE='host CPU pressure not available (",
                         work_.string(), "/none)'\nLOAD_TAG=''\n"));
}

// --boot-line LINE: the kernel keeps x86's COMMAND_LINE_SIZE (2048, with the
// NUL) bytes of the line (Linux v6.18 arch/x86/include/asm/setup.h) and cuts
// the rest without a word, so a line of 2048 bytes or more is refused.
constexpr size_t kCommandLineSize = 2048;

TEST_F(PressureProbeTest, ABootLineThatFitsIsPrintedAsItIs) {
  std::string line = "console=ttyS0 a=b ";
  line.resize(kCommandLineSize - 1, 'x');
  Outcome outcome = Probe({"--boot-line", line});
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_EQ(outcome.out, line);
}

TEST_F(PressureProbeTest, ABootLineOfTheWholeSizeIsRefusedAndNamesTheSource) {
  Outcome outcome = Probe({"--boot-line", std::string(kCommandLineSize, 'x')});
  EXPECT_EQ(outcome.exit_code, 1);
  EXPECT_EQ(outcome.out, "");
  EXPECT_THAT(outcome.err, testing::HasSubstr("COMMAND_LINE_SIZE"));
  EXPECT_THAT(outcome.err, testing::HasSubstr("arch/x86/include/asm/setup.h"));
}

// --taskset SYSFS LOG is what run-qemu.sh asks for the CPU pinning of QEMU
// (it used to be shell). It prints the `taskset -c LIST` prefix, or nothing,
// and appends the affinity line of the serial log to LOG. Pinning is off
// unless DCFS_PIN_NON_SMT=1, needs a taskset on PATH and a sysfs directory,
// and takes the first CPU of each thread_siblings_list, sorted numerically,
// each once.
// What the fixture's cpuinfo makes the log's first line, and the next line
// of an unpinned run.
constexpr char kHostCpu[] =
    "run-qemu.sh: host CPU: Fake 9000 64-Core (2 listed)\n";
constexpr char kUnpinned[] = "run-qemu.sh: CPU affinity: unpinned\n";

class TasksetTest : public PressureProbeTest {
 protected:
  void SetUp() override {
    PressureProbeTest::SetUp();
    fs::create_directories(work_ / "bin");
    std::ofstream(work_ / "bin" / "taskset") << "taskset";
    fs::permissions(work_ / "bin" / "taskset", fs::perms::owner_all);
    env_ = env_.With("PATH", (work_ / "bin").string());
    sysfs_ = work_ / "cpu";
    log_ = work_ / "log";
    env_ = env_.With("DCFS_PIN_NON_SMT", "1");
    std::ofstream(work_ / "cpuinfo")
        << "processor\t: 0\nmodel name\t: Fake 9000 64-Core\n\n"
        << "processor\t: 1\nmodel name\t: Fake 9000 64-Core\n";
    env_ = env_.With("DCFS_CPUINFO", (work_ / "cpuinfo").string());
  }

  void Cpu(std::string_view name, std::string_view siblings) {
    fs::create_directories(sysfs_ / name / "topology");
    std::ofstream(sysfs_ / name / "topology" / "thread_siblings_list")
        << siblings << "\n";
  }

  std::string Log() {
    std::ifstream in(log_);
    return {std::istreambuf_iterator<char>(in),
            std::istreambuf_iterator<char>()};
  }

  Outcome Taskset() { return Probe({"--taskset", sysfs_, log_}); }

  fs::path sysfs_;
  fs::path log_;
};

TEST_F(TasksetTest, PinsToTheFirstCpuOfEachSiblingGroup) {
  Cpu("cpu0", "0-1");
  Cpu("cpu1", "0-1");
  Cpu("cpu2", "2-3");
  Cpu("cpu3", "2-3");
  Outcome outcome = Taskset();
  EXPECT_EQ(outcome.exit_code, 0) << outcome.err;
  EXPECT_EQ(outcome.out, "taskset -c 0,2\n");
  EXPECT_EQ(Log(),
            absl::StrCat(
                kHostCpu,
                "run-qemu.sh: CPU affinity: pinned to non-SMT cores (0,2)\n"));
}

TEST_F(TasksetTest, SortsNumericallyAndUniquely) {
  Cpu("cpu0", "0,4");
  Cpu("cpu4", "0,4");
  Cpu("cpu2", "2-3");
  Cpu("cpu10", "10-11");
  EXPECT_EQ(Taskset().out, "taskset -c 0,2,10\n");
}

TEST_F(TasksetTest, IsOffUnlessAskedFor) {
  Cpu("cpu0", "0-1");
  for (std::string_view value : {"0", "", "yes"}) {
    env_ = env_.With("DCFS_PIN_NON_SMT", value);
    fs::remove(log_);
    EXPECT_EQ(Taskset().out, "") << value;
    EXPECT_EQ(Log(), absl::StrCat(kHostCpu, kUnpinned)) << value;
  }
  env_ = env_.Without("DCFS_PIN_NON_SMT");
  fs::remove(log_);
  EXPECT_EQ(Taskset().out, "");
  EXPECT_EQ(Log(), absl::StrCat(kHostCpu, kUnpinned));
}

TEST_F(TasksetTest, ACpuinfoThatCannotBeReadIsAnUnknownHostCpu) {
  env_ = env_.With("DCFS_CPUINFO", (work_ / "absent").string());
  env_ = env_.Without("DCFS_PIN_NON_SMT");
  EXPECT_EQ(Taskset().exit_code, 0);
  EXPECT_EQ(Log(), absl::StrCat("run-qemu.sh: host CPU: unknown (0 listed)\n",
                                kUnpinned));
}

TEST_F(TasksetTest, IsUnpinnedWithoutATasksetOrASysfsOrAnyCpu) {
  Cpu("cpu0", "0-1");
  fs::remove(work_ / "bin" / "taskset");
  EXPECT_EQ(Taskset().out, "");
  EXPECT_EQ(Log(), absl::StrCat(kHostCpu, kUnpinned));
  std::ofstream(work_ / "bin" / "taskset") << "taskset";
  fs::permissions(work_ / "bin" / "taskset", fs::perms::owner_all);
  fs::remove(log_);
  EXPECT_EQ(Probe({"--taskset", work_ / "nowhere", log_}).out, "");
  EXPECT_EQ(Log(), absl::StrCat(kHostCpu, kUnpinned));
  fs::remove_all(sysfs_);
  fs::create_directories(sysfs_);
  fs::remove(log_);
  EXPECT_EQ(Taskset().out, "");
  EXPECT_EQ(Log(), absl::StrCat(kHostCpu, kUnpinned));
}

TEST_F(TasksetTest, AppendsToTheLog) {
  std::ofstream(log_) << "earlier line\n";
  Cpu("cpu0", "0-1");
  Taskset();
  EXPECT_EQ(
      Log(),
      absl::StrCat("earlier line\n", kHostCpu,
                   "run-qemu.sh: CPU affinity: pinned to non-SMT cores (0)\n"));
}

TEST_F(TasksetTest, SkipsWhatIsNotACpuOrNotANumber) {
  Cpu("cpu0", "0-1");
  fs::create_directories(sysfs_ / "cpufreq" / "topology");
  std::ofstream(sysfs_ / "cpufreq" / "topology" / "thread_siblings_list")
      << "7\n";
  fs::create_directories(sysfs_ / "cpuidle");
  Cpu("cpu9", "x-1");
  fs::create_directories(sysfs_ / "cpu5");
  EXPECT_EQ(Taskset().out, "taskset -c 0\n");
}

TEST_F(TasksetTest, ANonExecutableTasksetIsNoTaskset) {
  Cpu("cpu0", "0-1");
  fs::permissions(work_ / "bin" / "taskset", fs::perms::owner_read);
  EXPECT_EQ(Taskset().out, "");
  EXPECT_EQ(Log(), absl::StrCat(kHostCpu, kUnpinned));
}

// run-qemu.sh's PATH is the directory of the declared busybox's applets, with
// no taskset: a person who pins names the file in DCFS_TASKSET.
TEST_F(TasksetTest, ANamedTasksetNeedsNoPath) {
  Cpu("cpu0", "0-1");
  fs::remove(work_ / "bin" / "taskset");
  fs::path named = work_ / "named-taskset";
  std::ofstream(named) << "taskset";
  fs::permissions(named, fs::perms::owner_all);
  env_ = env_.With("DCFS_TASKSET", named.string());
  EXPECT_EQ(Taskset().out, absl::StrCat(named.string(), " -c 0\n"));
}

TEST_F(TasksetTest, ANamedTasksetThatCannotRunIsNoTaskset) {
  Cpu("cpu0", "0-1");
  env_ = env_.With("DCFS_TASKSET", (work_ / "absent").string());
  EXPECT_EQ(Taskset().out, "");
  EXPECT_EQ(Log(), absl::StrCat(kHostCpu, kUnpinned));
}

TEST_F(TasksetTest, AnEmptyPathElementIsTheCurrentDirectory) {
  Cpu("cpu0", "0-1");
  fs::remove(work_ / "bin" / "taskset");
  env_ = env_.With("PATH", ":/nonexistent");
  EXPECT_EQ(Taskset().out, "");
  EXPECT_EQ(Log(), absl::StrCat(kHostCpu, kUnpinned));
}

}  // namespace
}  // namespace dcfs
