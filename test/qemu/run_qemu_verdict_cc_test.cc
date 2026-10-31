// SPDX-License-Identifier: MIT
// Host-side test of run-qemu.sh's verdict of a power cut's first boot (F317):
// a boot the watchdog killed names the watchdog and the boot, and a failed
// boot says the host's CPU and IO pressure. A fake qemu prints a canned serial
// log (nothing here needs root or a kernel); the other verdict cases are in
// run_qemu_verdict_test.sh.
#include <stdlib.h>
#include <sys/wait.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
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
// waiting for the host to cut its power does.
constexpr std::string_view kFakeQemu = R"(#!/bin/sh
if [ "${1:-}" = --version ]; then
  echo "fake qemu 0"
  exit 0
fi
d=$(dirname "$0")/..
echo "$*" >>"$d/qemu-calls"
[ -f "$d/psi.after" ] && cp "$d/psi.after" "$d/psi"
[ -f "$d/psi-io.after" ] && cp "$d/psi-io.after" "$d/psi-io"
cat "$d/canned"
[ -f "$d/stay" ] && exec sleep 60
exit 0
)";

// A date that says 1000 s the first time and 1010 s ever after: a 10 s run.
constexpr std::string_view kFakeDate = R"(#!/bin/sh
d=$(dirname "$0")
n=$(cat "$d/n" 2>/dev/null || echo 0)
echo $((n + 1)) >"$d/n"
if [ "$n" = 0 ]; then echo 1000.000000000; else echo 1010.000000000; fi
)";

constexpr std::string_view kNoPressure =
    "some avg10=0.00 avg60=0.00 avg300=0.00 total=";

class RunQemuVerdictTest : public testing::Test {
 protected:
  void SetUp() override {
    old_tmpdir_ = getenv("TEST_TMPDIR");
    std::string pattern = absl::StrCat(old_tmpdir_, "/verdict.XXXXXX");
    ASSERT_NE(mkdtemp(pattern.data()), nullptr);
    work_ = pattern;
    fs::create_directories(work_ / "bin");
    fs::create_directories(work_ / "out");
    fs::create_directories(work_ / "clock");
    Write("bin/qemu", kFakeQemu, true);
    Write("bin/qemu-img", "#!/bin/sh\n: >\"$4\"\n", true);
    for (const char *tool : {"mke2fs", "mkfs-xfs", "mkfs-btrfs"}) {
      Write(absl::StrCat("bin/", tool), "#!/bin/sh\nexit 0\n", true);
    }
    Write("clock/date", kFakeDate, true);
    for (const char *file : {"kernel", "initrd", "qboot.rom", "mke2fs.conf"}) {
      Write(file, "", false);
    }
    run_qemu_ = fs::absolute(getenv("RUN_QEMU"));
    setenv("DCFS_PRESSURE_PROBE",
           fs::absolute(getenv("PRESSURE_PROBE")).c_str(), 1);
    unsetenv("TEST_TIMEOUT");
    unsetenv("TIMEOUT");
    setenv("TEST_TMPDIR", work_.c_str(), 1);
    setenv("TEST_UNDECLARED_OUTPUTS_DIR", (work_ / "out").c_str(), 1);
    old_path_ = getenv("PATH");
  }

  void TearDown() override {
    setenv("PATH", old_path_.c_str(), 1);
    setenv("TEST_TMPDIR", old_tmpdir_.c_str(), 1);
    unsetenv("TIMEOUT");
    unsetenv("DCFS_PRESSURE_PROBE");
    unsetenv("DCFS_PRESSURE_FILE");
    unsetenv("DCFS_IO_PRESSURE_FILE");
    fs::remove_all(work_);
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
    const std::vector<std::string> argv = {"sh",
                                           run_qemu_,
                                           power_cut ? "--power-cut"
                                                     : "--kill-on",
                                           power_cut ? "crash"
                                                     : std::string(kMarker),
                                           "--qemu",
                                           work_ / "bin/qemu",
                                           "--qboot",
                                           work_ / "qboot.rom",
                                           "--mke2fs",
                                           work_ / "bin/mke2fs",
                                           "--mke2fs-conf",
                                           work_ / "mke2fs.conf",
                                           "--mkfs-xfs",
                                           work_ / "bin/mkfs-xfs",
                                           "--mkfs-btrfs",
                                           work_ / "bin/mkfs-btrfs",
                                           work_ / "kernel",
                                           work_ / "initrd",
                                           "casefold_tune_oops.sh"};
    absl::StatusOr<ProgramRun> run =
        RunProgram("/bin/sh", argv, Capture::kOutput);
    EXPECT_THAT(run, absl_testing::IsOk());
    fs::remove(work_ / "stay");
    if (!run.ok()) {
      return {};
    }
    return {WIFEXITED(run->wait_status) ? WEXITSTATUS(run->wait_status) : -1,
            run->output};
  }

  // The "== RESULT:" line of the output.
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
// run by the fake date: 4 s of CPU pressure, 2 s of IO pressure).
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
  setenv("PATH",
         absl::StrCat((work_ / "clock").string(), ":", old_path_).c_str(), 1);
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
      "== RESULT: FAIL (timed out after 2 s (watchdog), boot 1 of 2; "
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
              testing::HasSubstr("power cut 'crash': FAIL (timed out after "
                                 "2 s (watchdog), boot 1 of 2)"))
      << outcome.output;
  EXPECT_THAT(outcome.output, testing::Not(testing::HasSubstr("never reached")))
      << outcome.output;
}

}  // namespace
}  // namespace dcfs
