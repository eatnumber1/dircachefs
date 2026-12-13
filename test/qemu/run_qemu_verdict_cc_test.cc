// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Guest test of run-qemu.sh's verdict of a power cut's first boot (F317):
// a boot the watchdog killed names the watchdog and the boot, and a failed
// boot says the host's CPU and IO pressure. A fake qemu prints a canned serial
// log (nothing here needs root or a kernel); the other verdict cases are in
// run_qemu_verdict_test.sh.
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/types/optional_ref.h"
#include "dcfs/subprocess.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

namespace fs = std::filesystem;

constexpr std::string_view kMarker = "DCFS-POWER-CUT-NOW";

// The fake qemu: prints the canned log, moves the pressure counters as a run
// on a loaded host does, and (with a "stay" file) goes on running as a guest
// waiting for the host to cut its power does. With a "canned-boot2" file, the
// second boot of a power cut prints that instead, and ends.
constexpr std::string_view kFakeQemu = R"(#!/bin/sh
if [ "${1:-}" = --version ]; then
  echo "fake qemu 0"
  exit 0
fi
d=$(dirname "$0")/..
echo "$*" >>"$d/qemu-calls"
[ -f "$d/psi.after" ] && cp "$d/psi.after" "$d/psi"
[ -f "$d/psi-io.after" ] && cp "$d/psi-io.after" "$d/psi-io"
case "$*" in
*dcfs_boot=2*)
  if [ -f "$d/canned-boot2" ]; then
    cat "$d/canned-boot2"
    exit 0
  fi
  ;;
esac
cat "$d/canned"
[ -f "$d/stay" ] && exec sleep 60
exit 0
)";

constexpr std::string_view kNoPressure =
    "some avg10=0.00 avg60=0.00 avg300=0.00 total=";

// The line guest/init's memory sampler ends a guest with.
constexpr std::string_view kMemLine =
    "MEM total=268435456 min_avail=200000000 "
    "peak_used=50000000 peak_shmem=1000000\n";

class RunQemuVerdictTest : public testing::Test {
 protected:
  void SetUp() override {
    old_tmpdir_ = getenv("TEST_TMPDIR");
    std::string pattern = absl::StrCat(old_tmpdir_, "/verdict.XXXXXX");
    ASSERT_NE(mkdtemp(pattern.data()), nullptr);
    work_ = pattern;
    fs::create_directories(work_ / "bin");
    fs::create_directories(work_ / "out");
    Write("bin/qemu", kFakeQemu, true);
    Write("bin/qemu-img", "#!/bin/sh\n: >\"$4\"\n", true);
    for (const char *tool : {"mke2fs", "mkfs-xfs", "mkfs-btrfs"}) {
      Write(absl::StrCat("bin/", tool), "#!/bin/sh\nexit 0\n", true);
    }
    for (const char *file : {"kernel", "initrd", "qboot.rom", "mke2fs.conf"}) {
      Write(file, "", false);
    }
    run_qemu_ = fs::path(getenv("TEST_SRCDIR")) / "scripts/run-qemu.sh";
    setenv("DCFS_PRESSURE_PROBE",
           (fs::path(getenv("TEST_SRCDIR")) / "pressure_probe").c_str(), 1);
    // This test runs in a guest, whose busybox links its applets in /bin: the
    // directory run-qemu.sh takes its commands from here.
    setenv("DCFS_HOST_TOOLS", "/bin/APPLETS", 1);
    unsetenv("TEST_TIMEOUT");
    unsetenv("TIMEOUT");
    unsetenv("DCFS_FORCE_TCG");
    setenv("TEST_TMPDIR", work_.c_str(), 1);
    setenv("TEST_UNDECLARED_OUTPUTS_DIR", (work_ / "out").c_str(), 1);
    // The guest's init exports no PATH (its shell uses a built-in default).
    const char *path = getenv("PATH");
    old_path_ = path != nullptr ? path : "/bin:/sbin:/usr/bin:/usr/sbin";
  }

  void TearDown() override {
    setenv("PATH", old_path_.c_str(), 1);
    setenv("TEST_TMPDIR", old_tmpdir_.c_str(), 1);
    unsetenv("TIMEOUT");
    unsetenv("TEST_TIMEOUT");
    unsetenv("DCFS_FORCE_TCG");
    unsetenv("DCFS_KVM_DEVICE");
    unsetenv("DCFS_HOST_TOOLS");
    unsetenv("DCFS_PRESSURE_PROBE");
    unsetenv("FAKE_CLOCK_FILE");
    unsetenv("FAKE_CLOCK_PROBE");
    unsetenv("DCFS_PRESSURE_FILE");
    unsetenv("DCFS_IO_PRESSURE_FILE");
    fs::remove_all(work_);
  }

  // For RestoreEnv: what `name` held before it was set to `value`.
  static std::optional<std::string> SetEnv(std::string_view name,
                                           const std::string &value) {
    std::string key(name);
    const char *old = getenv(key.c_str());
    std::optional<std::string> was;
    if (old != nullptr) {
      was = old;
    }
    setenv(key.c_str(), value.c_str(), 1);
    return was;
  }

  static void RestoreEnv(std::string_view name,
                         absl::optional_ref<const std::string> was) {
    std::string key(name);
    if (was.has_value()) {
      setenv(key.c_str(), was->c_str(), 1);
    } else {
      unsetenv(key.c_str());
    }
  }

  void Write(const std::string &name, std::string_view content, bool exec) {
    std::ofstream(work_ / name) << content;
    if (exec) {
      fs::permissions(work_ / name, fs::perms::owner_all);
    }
  }

  // Runs run-qemu.sh in e2e mode with --kill-on over a fake guest that printed
  // `lines` and, with `stay`, goes on running; returns RC and the output.
  struct Outcome {
    int exit_code = 0;
    std::string output;
  };

  // The two pressure variables name files that do not move, so a test does not
  // read the host's /proc/pressure.
  void PointPressureAtCannedFiles() {
    Write("psi", absl::StrCat(kNoPressure, "100\n"), false);
    Write("psi-io", absl::StrCat(kNoPressure, "50\n"), false);
    setenv("DCFS_PRESSURE_FILE", (work_ / "psi").c_str(), 1);
    setenv("DCFS_IO_PRESSURE_FILE", (work_ / "psi-io").c_str(), 1);
  }

  // Runs run-qemu.sh with `mode` (the options that pick the kind of run), the
  // fake tools, and then `tail` (the kernel, the initramfs, a script).
  Outcome RunQemu(const std::vector<std::string> &mode,
                  const std::vector<std::string> &tail) {
    std::vector<std::string> argv = {"sh", run_qemu_};
    argv.insert(argv.end(), mode.begin(), mode.end());
    for (const auto &[flag, file] :
         std::vector<std::pair<std::string, std::string>>{
             {"--qemu", "bin/qemu"},
             {"--qboot", "qboot.rom"},
             {"--mke2fs", "bin/mke2fs"},
             {"--mke2fs-conf", "mke2fs.conf"},
             {"--mkfs-xfs", "bin/mkfs-xfs"},
             {"--mkfs-btrfs", "bin/mkfs-btrfs"}}) {
      argv.push_back(flag);
      argv.push_back(work_ / file);
    }
    argv.insert(argv.end(), tail.begin(), tail.end());
    absl::StatusOr<ProgramRun> run =
        RunProgram("/bin/sh", argv, Capture::kOutput);
    EXPECT_THAT(run, absl_testing::IsOk());
    if (!run.ok()) {
      return {};
    }
    return {WIFEXITED(run->wait_status) ? WEXITSTATUS(run->wait_status) : -1,
            run->output};
  }

  // With `power_cut`, runs `--power-cut crash` (the driver that runs this
  // script for each boot) instead of one `--kill-on` boot.
  Outcome KillRun(std::string_view lines, bool marker, bool stay,
                  bool power_cut = false) {
    Write("canned",
          absl::StrCat(lines, "\n", marker ? kMarker : "", marker ? "\n" : ""),
          false);
    fs::remove(work_ / "stay");
    if (stay) {
      Write("stay", "", false);
    }
    fs::remove(work_ / "out" / "serial.log");
    Outcome outcome =
        RunQemu({power_cut ? "--power-cut" : "--kill-on",
                 power_cut ? "crash" : std::string(kMarker)},
                {work_ / "kernel", work_ / "initrd", "casefold_tune_oops.sh"});
    fs::remove(work_ / "stay");
    return outcome;
  }

  // Runs run-qemu.sh --unit as `bazel coverage` does: COVERAGE_DIR and the
  // --cov-* flags, with the fake mke2fs (it exits 0) for each tool, over a
  // fake guest that passed and printed `extra` before its MEM line.
  Outcome CoverageRun(std::string_view extra) {
    Write("canned",
          absl::StrCat("TEST first PASS\n", extra,
                       "MEM total=268435456 min_avail=200000000 "
                       "peak_used=50000000 peak_shmem=1000000\n"
                       "DCFS-TEST-EXIT=0\n"),
          false);
    Write("object", "", false);
    fs::create_directories(work_ / "coverage");
    std::optional<std::string> coverage_dir =
        SetEnv("COVERAGE_DIR", (work_ / "coverage").string());
    PointPressureAtCannedFiles();
    std::string tool = work_ / "bin/mke2fs";
    Outcome outcome =
        RunQemu({"--unit", "--cov-script", tool, "--cov-llvm-profdata", tool,
                 "--cov-llvm-cov", tool, "--cov-object", work_ / "object"},
                {work_ / "kernel", work_ / "initrd"});
    RestoreEnv("COVERAGE_DIR", coverage_dir);
    return outcome;
  }

  // Runs run-qemu.sh --unit over a fake guest whose serial log is `lines`
  // (after a MEM line), the way guest/init ends one.
  Outcome UnitRun(std::string_view lines) {
    Write("canned", absl::StrCat("TEST first PASS\n", lines), false);
    fs::remove(work_ / "out" / "serial.log");
    PointPressureAtCannedFiles();
    return RunQemu({"--unit"}, {work_ / "kernel", work_ / "initrd"});
  }

  // The seconds run-qemu.sh says it gives the guest, for a unit test (--unit)
  // or an end-to-end one, over a fake guest that passed; with `test_timeout`,
  // as Bazel runs it for a target of that timeout. -1 when it says none.
  int GuestTimeout(bool unit, std::optional<int> test_timeout = std::nullopt) {
    Write("canned",
          absl::StrCat(unit ? "TEST first PASS\n" : "",
                       "MEM total=268435456 min_avail=200000000 "
                       "peak_used=50000000 peak_shmem=1000000\n",
                       unit ? "DCFS-TEST-EXIT=0\n" : "ALL-TESTS-PASSED\n"),
          false);
    fs::remove(work_ / "out" / "serial.log");
    PointPressureAtCannedFiles();
    if (test_timeout.has_value()) {
      setenv("TEST_TIMEOUT", absl::StrCat(*test_timeout).c_str(), 1);
    } else {
      unsetenv("TEST_TIMEOUT");
    }
    std::vector<std::string> tail = {work_ / "kernel", work_ / "initrd"};
    if (!unit) {
      tail.emplace_back("casefold_tune_oops.sh");
    }
    const Outcome outcome = RunQemu(
        unit ? std::vector<std::string>{"--unit"} : std::vector<std::string>{},
        tail);
    unsetenv("TEST_TIMEOUT");
    EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
    constexpr std::string_view kPrefix = "run-qemu.sh: guest timeout ";
    for (std::string_view line : absl::StrSplit(outcome.output, '\n')) {
      int seconds = -1;
      if (absl::ConsumePrefix(&line, kPrefix) &&
          absl::SimpleAtoi(line.substr(0, line.find(' ')), &seconds)) {
        return seconds;
      }
    }
    ADD_FAILURE() << "no guest timeout line: " << outcome.output;
    return -1;
  }

  // The "== RESULT:" line of the output.
  // The last verdict line: the one a reader of the log's end sees, and the
  // driver's own in a run of several boots.
  static std::string LastVerdict(const Outcome &outcome) {
    std::string last = "(no verdict) " + outcome.output;
    for (std::string_view line : absl::StrSplit(outcome.output, '\n')) {
      if (absl::StartsWith(line, "== RESULT:")) {
        last = std::string(line);
      }
    }
    return last;
  }

  // Runs run-qemu.sh in e2e mode (with `mode`, e.g. --boots 2) over a fake
  // guest that printed `lines` and stays up until its limit of 2 s.
  Outcome E2eRunToTheLimit(std::string_view lines,
                           const std::vector<std::string> &mode = {}) {
    Write("canned", absl::StrCat(kMemLine, lines), false);
    Write("stay", "", false);
    fs::remove(work_ / "out" / "serial.log");
    PointPressureAtCannedFiles();
    setenv("TIMEOUT", "2", 1);
    Outcome outcome = RunQemu(
        mode, {work_ / "kernel", work_ / "initrd", "casefold_tune_oops.sh"});
    fs::remove(work_ / "stay");
    return outcome;
  }

  static std::string Verdict(const Outcome &outcome) {
    for (std::string_view line : absl::StrSplit(outcome.output, '\n')) {
      if (absl::StartsWith(line, "== RESULT:")) {
        return std::string(line);
      }
    }
    return "(no verdict) " + outcome.output;
  }

  fs::path work_;
  std::string run_qemu_;
  std::string old_path_;
  std::string old_tmpdir_;
};

// A failed boot 1 says the host's IO pressure beside its CPU pressure (a 10 s
// run by the fake clock: 4 s of CPU pressure, 2 s of IO pressure).
TEST_F(RunQemuVerdictTest, AFailedBootHasTheCpuAndIoPressure) {
  Write("psi", absl::StrCat(kNoPressure, "100\n"), false);
  Write("psi.after", absl::StrCat(kNoPressure, "4000100\n"), false);
  Write("psi-io",
        absl::StrCat(kNoPressure,
                     "50\nfull avg10=0.00 avg60=0.00 avg300=0.00 "
                     "total=9\n"),
        false);
  Write("psi-io.after",
        absl::StrCat(kNoPressure,
                     "2000050\nfull avg10=0.00 avg60=0.00 "
                     "avg300=0.00 total=9\n"),
        false);
  setenv("DCFS_PRESSURE_FILE", (work_ / "psi").c_str(), 1);
  setenv("DCFS_IO_PRESSURE_FILE", (work_ / "psi-io").c_str(), 1);
  // A 10 s run: the clock, the pressure probe, says 1000 s and then 1010 s.
  Write("clock", "1000\n1010\n", false);
  setenv("FAKE_CLOCK_FILE", (work_ / "clock").c_str(), 1);
  setenv("FAKE_CLOCK_PROBE", getenv("DCFS_PRESSURE_PROBE"), 1);
  setenv("DCFS_PRESSURE_PROBE",
         (fs::path(getenv("TEST_SRCDIR")) / "fake_clock").c_str(), 1);
  const Outcome outcome =
      KillRun("TEST held FAIL (the daemon never blocked)", true, true);
  EXPECT_NE(outcome.exit_code, 0) << outcome.output;
  const std::string verdict = Verdict(outcome);
  EXPECT_TRUE(absl::StartsWith(verdict, "== RESULT: FAIL (")) << verdict;
  EXPECT_THAT(verdict, testing::HasSubstr("CPU pressure 4.0 s (40% of the "
                                          "wall), IO pressure 2.0 s (20% of "
                                          "the wall)"))
      << verdict;
  EXPECT_TRUE(absl::EndsWith(verdict, ") [load-starved] ==")) << verdict;
}

// A boot 1 that never printed the marker because the watchdog killed it says
// so in its verdict: the time limit and the boot, not only "no marker".
TEST_F(RunQemuVerdictTest, ATimedOutBootNamesTheWatchdog) {
  PointPressureAtCannedFiles();
  setenv("TIMEOUT", "2", 1);
  const Outcome outcome = KillRun("TEST scenario PASS", false, true);
  EXPECT_NE(outcome.exit_code, 0) << outcome.output;
  const std::string verdict = Verdict(outcome);
  EXPECT_TRUE(absl::StartsWith(
      verdict,
      "== RESULT: HANG-SUSPECTED (timed out after 2 s (watchdog), boot 1 of "
      "2; "
      "see "))
      << verdict;
}

// The power-cut driver, over a guest that stays up and never prints the marker,
// says the watchdog in its line for the scenario, not "never reached the cut".
TEST_F(RunQemuVerdictTest, ThePowerCutDriverNamesTheWatchdog) {
  PointPressureAtCannedFiles();
  setenv("TIMEOUT", "2", 1);
  const Outcome outcome = KillRun("TEST scenario PASS", false, true, true);
  EXPECT_NE(outcome.exit_code, 0) << outcome.output;
  EXPECT_THAT(outcome.output,
              testing::HasSubstr("power cut 'crash': HANG-SUSPECTED (timed "
                                 "out after 2 s (watchdog), boot 1 of 2)"))
      << outcome.output;
  EXPECT_EQ(LastVerdict(outcome), "== RESULT: HANG-SUSPECTED ==")
      << outcome.output;
  EXPECT_THAT(outcome.output, testing::Not(testing::HasSubstr("never reached")))
      << outcome.output;
}

// A boot 1 that failed a check and then outlived its limit failed, and so
// did its power cut.
TEST_F(RunQemuVerdictTest, AFailedCheckBeforeTheWatchdogFailsThePowerCut) {
  PointPressureAtCannedFiles();
  setenv("TIMEOUT", "2", 1);
  const Outcome boot = KillRun("TEST scenario FAIL (x)", false, true);
  EXPECT_TRUE(absl::StartsWith(Verdict(boot), "== RESULT: FAIL ("))
      << boot.output;
  const Outcome cut = KillRun("TEST scenario FAIL (x)", false, true, true);
  EXPECT_EQ(cut.exit_code, 1) << cut.output;
  EXPECT_EQ(LastVerdict(cut), "== RESULT: FAIL ==") << cut.output;
}

// A power cut whose boot 2, the checks, outlived its limit is hang-suspected;
// one whose checks failed, or whose boot 1 ended without its marker, failed.
TEST_F(RunQemuVerdictTest, ThePowerCutDriverTellsAHangFromAFailure) {
  PointPressureAtCannedFiles();
  setenv("TIMEOUT", "2", 1);
  const Outcome hung = KillRun(kMemLine, true, true, true);
  EXPECT_EQ(hung.exit_code, 1) << hung.output;
  EXPECT_THAT(hung.output,
              testing::HasSubstr("power cut 'crash': HANG-SUSPECTED (the "
                                 "checks after the cut)"))
      << hung.output;
  EXPECT_EQ(LastVerdict(hung), "== RESULT: HANG-SUSPECTED ==") << hung.output;

  Write("canned-boot2", absl::StrCat(kMemLine, "TEST first FAIL (x)\n"), false);
  const Outcome failed = KillRun(kMemLine, true, true, true);
  fs::remove(work_ / "canned-boot2");
  EXPECT_EQ(failed.exit_code, 1) << failed.output;
  EXPECT_THAT(failed.output,
              testing::HasSubstr("power cut 'crash': FAIL (the checks after "
                                 "the cut)"))
      << failed.output;
  EXPECT_EQ(LastVerdict(failed), "== RESULT: FAIL ==") << failed.output;

  const Outcome no_marker = KillRun(kMemLine, false, false, true);
  EXPECT_EQ(no_marker.exit_code, 1) << no_marker.output;
  EXPECT_EQ(LastVerdict(no_marker), "== RESULT: FAIL ==") << no_marker.output;
}

// A budgeted run on KVM (the fake kvm device) whose COST line has a count that
// was not measured, printed ?, fails: strace_budget_compare reads it as not a
// number (a ? read as 0 is under every budget). The same line with the count
// measured passes, so the run is held to its budgets here.
TEST_F(RunQemuVerdictTest, AHeldBudgetedCountThatWasNotMeasuredFails) {
  Write("kvm", "", false);
  Write("io_budgets.txt", "//t:io reads 50\n//t:io writes 7\n", false);
  setenv("DCFS_KVM_DEVICE", (work_ / "kvm").c_str(), 1);
  std::optional<std::string> target = SetEnv("TEST_TARGET", "//t:io");
  unsetenv("DCFS_NOISY");
  const std::string strace_lib =
      (fs::path(getenv("TEST_SRCDIR")) / "guest/strace_lib.sh").string();
  auto run_with_reads = [&](std::string_view reads) {
    Write("canned",
          absl::StrCat("TEST first PASS\nCOST cpu_us=1 reads=", reads,
                       " writes=0 sectors_read=0 sectors_written=0 flushes=0 "
                       "dcfs_reads=0 dcfs_writes=0 dcfs_read_bytes=0 "
                       "dcfs_write_bytes=0\n",
                       kMemLine, "DCFS-TEST-EXIT=0\n"),
          false);
    fs::remove(work_ / "out" / "serial.log");
    PointPressureAtCannedFiles();
    return RunQemu({"--unit", "--budget-lib", strace_lib, "--io-budgets",
                    work_ / "io_budgets.txt"},
                   {work_ / "kernel", work_ / "initrd"});
  };
  const Outcome measured = run_with_reads("3");
  EXPECT_EQ(measured.exit_code, 0) << measured.output;
  EXPECT_THAT(measured.output,
              testing::HasSubstr("within the budgets in io_budgets.txt"))
      << measured.output;
  const Outcome unmeasured = run_with_reads("?");
  RestoreEnv("TEST_TARGET", target);
  EXPECT_NE(unmeasured.exit_code, 0) << unmeasured.output;
  EXPECT_THAT(unmeasured.output,
              testing::HasSubstr("//t:io reads: no such count (not measured)"))
      << unmeasured.output;
  EXPECT_TRUE(absl::StartsWith(Verdict(unmeasured), "== RESULT: FAIL ("))
      << unmeasured.output;
}

// The same run when its budgets are not held (a noisy-kernel run:
// budget_unheld_reason)
// is not compared with them, but a budgeted target whose reads were not
// measured still fails: the counters measured nothing (run-qemu.sh's no-I/O
// check), with a text that is true for ? as it is for 0.
TEST_F(RunQemuVerdictTest, AnUnheldBudgetedCountThatWasNotMeasuredFails) {
  Write("kvm", "", false);
  Write("io_budgets.txt", "//t:io reads 50\n", false);
  setenv("DCFS_KVM_DEVICE", (work_ / "kvm").c_str(), 1);
  setenv("DCFS_FORCE_TCG", "1", 1);
  std::optional<std::string> target = SetEnv("TEST_TARGET", "//t:io");
  std::optional<std::string> noisy = SetEnv("DCFS_NOISY", "1");
  const std::string strace_lib =
      (fs::path(getenv("TEST_SRCDIR")) / "guest/strace_lib.sh").string();
  auto run_with_reads = [&](std::string_view reads) {
    Write("canned",
          absl::StrCat("TEST first PASS\nCOST cpu_us=1 reads=", reads,
                       " writes=0 sectors_read=0 sectors_written=0 flushes=0 "
                       "dcfs_reads=0 dcfs_writes=0 dcfs_read_bytes=0 "
                       "dcfs_write_bytes=0\n",
                       kMemLine, "DCFS-TEST-EXIT=0\n"),
          false);
    fs::remove(work_ / "out" / "serial.log");
    PointPressureAtCannedFiles();
    return RunQemu({"--unit", "--budget-lib", strace_lib, "--io-budgets",
                    work_ / "io_budgets.txt"},
                   {work_ / "kernel", work_ / "initrd"});
  };
  const Outcome measured = run_with_reads("3");
  EXPECT_EQ(measured.exit_code, 0) << measured.output;
  EXPECT_THAT(measured.output,
              testing::HasSubstr("not held to the budgets: noisy kernel"))
      << measured.output;
  for (std::string_view reads : {"0", "?"}) {
    const Outcome outcome = run_with_reads(reads);
    EXPECT_NE(outcome.exit_code, 0) << reads << outcome.output;
    EXPECT_TRUE(
        absl::StartsWith(Verdict(outcome), "== RESULT: FAIL (no I/O counted"))
        << reads << outcome.output;
    EXPECT_THAT(outcome.output,
                testing::HasSubstr("reads is 0 or was not measured"))
        << reads << outcome.output;
  }
  RestoreEnv("TEST_TARGET", target);
  RestoreEnv("DCFS_NOISY", noisy);
}

// A coverage run whose every profile was written passes (the fakes above are
// sound).
TEST_F(RunQemuVerdictTest, ACoverageRunWithEveryProfilePasses) {
  Outcome outcome = CoverageRun("");
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
  EXPECT_THAT(outcome.output,
              testing::Not(testing::HasSubstr("lost a coverage profile")))
      << outcome.output;
}

// A coverage run that lost a profile (the guest's tmpfs full) fails, naming
// the target and the line: less coverage than ran must not pass (CI run
// 48782633172: 29 tests lost profiles to a full tmpfs).
TEST_F(RunQemuVerdictTest, ALostCoverageProfileFailsTheRun) {
  // A label with a '|' (sed's usual delimiter) is reported like any other.
  std::optional<std::string> target = SetEnv("TEST_TARGET", "//t:lo|st");
  constexpr std::string_view kLost =
      "LLVM Profile Error: Failed to write file "
      "\"/cov/16254847151741618309_0.profraw\": No space left on device";
  Outcome outcome = CoverageRun(absl::StrCat(kLost, "\n"));
  RestoreEnv("TEST_TARGET", target);
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  // The whole line: the serial log is echoed too, so its own copy of the
  // profile error would match a part.
  EXPECT_THAT(
      outcome.output,
      testing::HasSubstr(absl::StrCat(
          "run-qemu.sh: ERROR: //t:lo|st lost a coverage profile: ", kLost)))
      << outcome.output;
}

// The verdict of a unit test is the guest's own last exit line: a test that
// prints a DCFS-TEST-EXIT= line of its own (run_qemu_verdict_cc_test echoes
// the log of an inner run-qemu.sh) does not decide it.

TEST_F(RunQemuVerdictTest, AnEarlierPassingExitLineDoesNotPassAFailedGuest) {
  Outcome outcome = UnitRun(
      absl::StrCat("DCFS-TEST-EXIT=0\n", kMemLine, "DCFS-TEST-EXIT=1\n"));
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_THAT(outcome.output, testing::HasSubstr("== RESULT: FAIL"))
      << outcome.output;
}

TEST_F(RunQemuVerdictTest, AnEarlierFailingExitLineDoesNotFailAPassedGuest) {
  Outcome outcome = UnitRun(
      absl::StrCat("DCFS-TEST-EXIT=1\n", kMemLine, "DCFS-TEST-EXIT=0\n"));
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
  EXPECT_THAT(outcome.output, testing::HasSubstr("== RESULT: PASS"))
      << outcome.output;
}

// A guest its time limit killed before it printed a verdict of its own is
// not a failed test: the limit guards against a hang and tests no
// correctness, so the verdict is a class of its own.
TEST_F(RunQemuVerdictTest, AGuestKilledByItsLimitIsHangSuspected) {
  setenv("TIMEOUT", "2", 1);
  Write("stay", "", false);
  Outcome outcome = UnitRun(kMemLine);
  fs::remove(work_ / "stay");
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_THAT(outcome.output,
              testing::HasSubstr("== RESULT: HANG-SUSPECTED (guest limit 2 s"))
      << outcome.output;
  EXPECT_THAT(outcome.output, testing::Not(testing::HasSubstr("RESULT: FAIL")))
      << outcome.output;
}

// A guest whose test failed and which then outlived its limit failed.
TEST_F(RunQemuVerdictTest, AFailedGuestKilledByItsLimitFailed) {
  setenv("TIMEOUT", "2", 1);
  Write("stay", "", false);
  Outcome outcome = UnitRun(absl::StrCat(kMemLine, "DCFS-TEST-EXIT=1\n"));
  fs::remove(work_ / "stay");
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_THAT(outcome.output, testing::HasSubstr("== RESULT: FAIL"))
      << outcome.output;
  EXPECT_THAT(outcome.output,
              testing::Not(testing::HasSubstr("HANG-SUSPECTED")))
      << outcome.output;
}

// A gtest failure line before the limit is a failure too.
TEST_F(RunQemuVerdictTest, AGtestFailureBeforeTheLimitFailed) {
  setenv("TIMEOUT", "2", 1);
  Write("stay", "", false);
  Outcome outcome =
      UnitRun(absl::StrCat(kMemLine, "[  FAILED  ] Suite.Case (3 ms)\n"));
  fs::remove(work_ / "stay");
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_TRUE(absl::StartsWith(LastVerdict(outcome), "== RESULT: FAIL ("))
      << outcome.output;
}

// The guest's gtest writes to a terminal, so its line begins with a colour
// sequence: "ESC[0;31m[  FAILED  ] ESC[mSuite.Case (3 ms)". It is a failure
// line all the same (row F1524: the pattern wanted the bracket first, so a
// guest whose case failed and which then hung was called a suspected hang).
TEST_F(RunQemuVerdictTest, AColouredGtestFailureBeforeTheLimitFailed) {
  setenv("TIMEOUT", "2", 1);
  Write("stay", "", false);
  Outcome outcome = UnitRun(absl::StrCat(
      kMemLine, "\x1b[0;31m[  FAILED  ] \x1b[mSuite.Case (3 ms)\r\n"));
  fs::remove(work_ / "stay");
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_TRUE(absl::StartsWith(LastVerdict(outcome), "== RESULT: FAIL ("))
      << outcome.output;
}

// An end-to-end guest prints each failed check as "TEST <name> FAIL"
// (guest/lib.sh) and TEST-FAILED only at its end, which a guest its limit
// killed never reaches: a failed check before the limit is a failure.
TEST_F(RunQemuVerdictTest, AnE2eGuestKilledByItsLimitIsJudgedByItsChecks) {
  Outcome hung = E2eRunToTheLimit("TEST first PASS\n");
  EXPECT_EQ(hung.exit_code, 1) << hung.output;
  EXPECT_TRUE(absl::StartsWith(LastVerdict(hung),
                               "== RESULT: HANG-SUSPECTED (guest limit 2 s"))
      << hung.output;

  Outcome failed = E2eRunToTheLimit("TEST first FAIL (no such file)\n");
  EXPECT_EQ(failed.exit_code, 1) << failed.output;
  EXPECT_TRUE(absl::StartsWith(LastVerdict(failed), "== RESULT: FAIL ("))
      << failed.output;
}

// The driver of several boots gives its own verdict last: a boot its limit
// killed makes that one HANG-SUSPECTED too, naming the boot.
TEST_F(RunQemuVerdictTest, ABootKilledByItsLimitMakesTheRunHangSuspected) {
  Outcome outcome = E2eRunToTheLimit("TEST first PASS\n", {"--boots", "2"});
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_EQ(LastVerdict(outcome), "== RESULT: HANG-SUSPECTED (boot 1 of 2) ==")
      << outcome.output;
}

// One generous limit (russ, 2026-12-11): the guest gets Bazel's TEST_TIMEOUT
// less 60 s (half of a limit of two minutes or less), and 3540 s when Bazel
// set none, the same for a unit test and an end-to-end one and under either
// accelerator. DCFS_KVM_DEVICE names the KVM device (default /dev/kvm), so a
// guest, which has none, runs both: a writable file stands for the device.
TEST_F(RunQemuVerdictTest, TheGuestLimitIsTheOuterLimitLessItsMargin) {
  for (const bool kvm : {false, true}) {
    if (kvm) {
      Write("kvm", "", false);
      setenv("DCFS_KVM_DEVICE", (work_ / "kvm").c_str(), 1);
    } else {
      setenv("DCFS_FORCE_TCG", "1", 1);
    }
    for (const bool unit : {false, true}) {
      EXPECT_EQ(GuestTimeout(unit), 3540) << kvm << unit;
      EXPECT_EQ(GuestTimeout(unit, 3600), 3540) << kvm << unit;
      EXPECT_EQ(GuestTimeout(unit, 300), 240) << kvm << unit;
      EXPECT_EQ(GuestTimeout(unit, 60), 30) << kvm << unit;
    }
    unsetenv("DCFS_FORCE_TCG");
  }
}

// A guest whose kernel oopsed while booting never prints its MEM line, and
// its panic is not the too-small-RAM one: the oops is what is reported
// (xfstests_18_test_btrfs, 2026-12-11: "Oops: int3" at 2.6 s under TCG).
TEST_F(RunQemuVerdictTest, AnOopsWhileBootingIsNotBlamedOnMemory) {
  Outcome outcome = UnitRun(
      "[    2.6] Oops: int3: 0000 [#2] SMP NOPTI\n"
      "[    2.6] Kernel panic - not syncing: Fatal exception in interrupt\n");
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_THAT(outcome.output,
              testing::HasSubstr("died while booting; the lines:\n[    2.6] "
                                 "Oops: int3"))
      << outcome.output;
  EXPECT_THAT(outcome.output, testing::Not(testing::HasSubstr("too little")))
      << outcome.output;
}

// A guest that died booting with no oops is still told about its memory.
TEST_F(RunQemuVerdictTest, APanicWhileBootingWithNoOopsNamesTheMemory) {
  Outcome outcome = UnitRun(
      "[    1.0] Kernel panic - not syncing: VFS: Unable to mount root fs\n");
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_THAT(outcome.output, testing::HasSubstr("too little"))
      << outcome.output;
}

// An initramfs that did not unpack is the guest's memory whatever oopsed
// afterwards: a truncated unpack can leave an init that runs.
TEST_F(RunQemuVerdictTest, AFailedUnpackNamesTheMemoryDespiteALaterOops) {
  Outcome outcome = UnitRun(
      absl::StrCat("[    1.0] Initramfs unpacking failed: write error\n",
                   kMemLine, "[    9.0] Oops: 0000 [#1] SMP NOPTI\n"));
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_THAT(outcome.output, testing::HasSubstr("too little"))
      << outcome.output;
}

}  // namespace
}  // namespace dcfs
