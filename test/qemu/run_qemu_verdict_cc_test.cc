// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Guest test of run-qemu.sh's verdict of a power cut's first boot (F317):
// a boot the watchdog killed names the watchdog and the boot, and a failed
// boot says the host's CPU and IO pressure. A fake qemu prints a canned serial
// log (nothing here needs root or a kernel); the other verdict cases are in
// run_qemu_verdict_test.sh.
// WIFEXITED and WEXITSTATUS: misc-include-cleaner attributes the POSIX macros
// to this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <sys/wait.h>
// mkdtemp: misc-include-cleaner attributes the function to this C header.
// NOLINTNEXTLINE(modernize-deprecated-headers): the function is declared here.
#include <stdlib.h>

#include <cstdlib>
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
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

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
# With "plant-at", the notes the dumper makes at the limit (pressure_probe
# --sysrq-at): the limit is at the number of bytes of the log the file holds,
# whatever the clock does, so a test of the cut waits for no kill. The guest is
# noted as killed, but for one that "ended" by itself.
if [ -f "$d/plant-at" ]; then
  at=$(cat "$d/plant-at")
  ln -sf "$at" "$d/timed-out.at"
  : >"$d/timed-out"
  [ -f "$d/ended" ] || ln -sf 1 "$d/timed-out.killed"
fi
# QEMU's monitor, if the command line gives it as run-qemu.sh does (the
# socket on descriptor 3) and the "monitor" file asks: the banner and a reply
# to each of the three commands of a guest with no virtio-blk device
# (qemu_monitor.h).
case "$*" in
*"-chardev socket,id=mon,fd=3 -mon chardev=mon"*)
  if [ -f "$d/monitor" ]; then
    (
      printf 'QEMU fake monitor\r\n(qemu) ' >&3
      for n in 1 2 3; do
        read -r cmd <&3
        case "$cmd" in
        "info virtio") out="No VirtIO devices" ;;
        *) out="fake: $cmd" ;;
        esac
        printf '%s\r\n%s\r\n(qemu) ' "$cmd" "$out" >&3
      done
    ) &
  fi
  ;;
esac
if [ -f "$d/stay" ]; then
  # The host's sysrq keys (each a BREAK, as Ctrl-A b and a key) come on the
  # console's input, one after the answer to the one before is in the log
  # and, for the first, the echo of the sentinel after it;
  # the fake answers each with the file "reply-KEY" (the kernel's lines, the
  # last of them the answer) and notes "keys-received" at the first. Then a
  # guest that is not hung goes on: it prints what is in "late", and ends with
  # "finish" or stays up until killed.
  for key in 9 t; do
    keys=$(dd bs=1 count=3 2>/dev/null | tr -d '\001')
    [ "$keys" = "b$key" ] || exec sleep 60
    : >"$d/keys-received"
    cat "$d/reply-$key"
    if [ "$key" = 9 ]; then
      # The sentinel, a plain character, and its echo: the interrupt is over.
      dd bs=1 count=1 >/dev/null 2>&1
      printf '^_'
    fi
  done
  [ -f "$d/late" ] && cat "$d/late"
  [ -f "$d/finish" ] && exit 0
  exec sleep 60
fi
exit 0
)";

// What a kernel prints to the console for the host's sysrq keys (a few lines of
// a real one: Linux v6.18 kernel/sched/core.c sched_show_task and arch/x86/
// kernel/dumpstack.c), "Call Trace:" lines included.
constexpr std::string_view kReplyNine =
    "sysrq: Changing Loglevel\n"
    "sysrq: Loglevel set to 9\n";
constexpr std::string_view kReplyTasks =
    "sysrq: Show State\n"
    "task:init            state:S stack:0     pid:1     tgid:1     ppid:0\n"
    "Call Trace:\n"
    " <TASK>\n"
    " ? schedule+0x58/0x70\n"
    " </TASK>\n"
    "task:kworker/0:1     state:I stack:0     pid:11    tgid:11    ppid:2\n"
    "Workqueue: events_freezable mmc_rescan\n"
    "Call Trace:\n"
    " <TASK>\n"
    " </TASK>\n"
    "task:fake-hang       state:S stack:0     pid:42    tgid:42    ppid:1\n"
    "Call Trace:\n"
    " <TASK>\n"
    " ? __x64_sys_pause+0x2e/0x50\n"
    " </TASK>\n"
    "Showing busy workqueues and worker pools:\n";

// What the host's two keys make the fake print, in order.
std::string KernelsDump() {
  return absl::StrCat(kReplyNine, "^_", kReplyTasks);
}

constexpr std::string_view kNoPressure =
    "some avg10=0.00 avg60=0.00 avg300=0.00 total=";

// The line guest/init's memory sampler ends a guest with.
constexpr std::string_view kMemLine =
    "MEM total=268435456 min_avail=200000000 "
    "peak_used=50000000 peak_shmem=1000000\n";

class RunQemuVerdictTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(env_, EnvironmentOfThisProcess());
    std::optional<std::string> tmpdir = env_.Get("TEST_TMPDIR");
    ASSERT_TRUE(tmpdir.has_value()) << "TEST_TMPDIR is not set (Bazel sets it)";
    std::string pattern = absl::StrCat(tmpdir.value_or(""), "/verdict.XXXXXX");
    ASSERT_NE(mkdtemp(pattern.data()), nullptr);
    work_ = pattern;
    fs::create_directories(work_ / "bin");
    fs::create_directories(work_ / "out");
    Write("bin/qemu", kFakeQemu, true);
    Write("reply-9", std::string(kReplyNine), false);
    Write("reply-t", std::string(kReplyTasks), false);
    Write("bin/qemu-img", "#!/bin/sh\n: >\"$4\"\n", true);
    for (std::string_view tool : {"mke2fs", "mkfs-xfs", "mkfs-btrfs"}) {
      Write(absl::StrCat("bin/", tool), "#!/bin/sh\nexit 0\n", true);
    }
    for (std::string_view file :
         {"kernel", "initrd", "qboot.rom", "mke2fs.conf"}) {
      Write(std::string(file), "", false);
    }
    std::optional<std::string> srcdir = env_.Get("TEST_SRCDIR");
    ASSERT_TRUE(srcdir.has_value()) << "TEST_SRCDIR is not set (Bazel sets it)";
    srcdir_ = srcdir.value_or("");
    run_qemu_ = srcdir_ / "scripts/run-qemu.sh";
    env_ =
        env_.With("DCFS_PRESSURE_PROBE", (srcdir_ / "pressure_probe").string());
    // This test runs in a guest, whose busybox links its applets in /bin: the
    // directory run-qemu.sh takes its commands from here.
    env_ = env_.With("DCFS_HOST_TOOLS", "/bin/APPLETS");
    env_ = env_.Without("TEST_TIMEOUT");
    env_ = env_.Without("TIMEOUT");
    env_ = env_.Without("DCFS_FORCE_TCG");
    env_ = env_.With("TEST_TMPDIR", work_.string());
    env_ = env_.With("TEST_UNDECLARED_OUTPUTS_DIR", (work_ / "out").string());
  }

  void TearDown() override { fs::remove_all(work_); }

  // Files of the fixture's directory by name, through the syscall wrappers: a
  // fake's own files ("stay", "finish", "plant-at"), what it noted
  // ("keys-received") and the notes of the dumper (symlinks).
  void RemoveFile(std::string_view name) {
    syscalls::unlink((work_ / name).string()).IgnoreError();
  }
  bool HasFile(std::string_view name) {
    return syscalls::stat((work_ / name).string()).ok();
  }
  bool HasLink(std::string_view name) {
    return syscalls::readlink((work_ / name).string()).ok();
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
    env_ = env_.With("DCFS_PRESSURE_FILE", (work_ / "psi").string());
    env_ = env_.With("DCFS_IO_PRESSURE_FILE", (work_ / "psi-io").string());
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
    std::vector<std::pair<std::string, std::string>> variables = env_.Entries();
    absl::StatusOr<ProgramRun> run =
        RunProgram("/bin/sh", argv, Capture::kOutput,
                   {.environment = variables, .replace_environment = true});
    EXPECT_THAT(run, absl_testing::IsOk());
    if (!run.ok()) {
      return {};
    }
    return {.exit_code = WIFEXITED(run->wait_status)
                             ? WEXITSTATUS(run->wait_status)
                             : -1,
            .output = run->output};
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
  // `script` is the file (under the work directory) the cov-lcov.sh stand-in
  // is, and `more` are more run-qemu.sh options.
  Outcome CoverageRun(std::string_view extra,
                      std::string_view script = "bin/mke2fs",
                      const std::vector<std::string> &more = {}) {
    Write("canned",
          absl::StrCat("TEST first PASS\n", extra,
                       "MEM total=268435456 min_avail=200000000 "
                       "peak_used=50000000 peak_shmem=1000000\n"
                       "DCFS-TEST-EXIT=0\n"),
          false);
    Write("object", "", false);
    fs::create_directories(work_ / "coverage");
    Environment without_coverage = env_;
    env_ = env_.With("COVERAGE_DIR", (work_ / "coverage").string());
    PointPressureAtCannedFiles();
    std::string tool = work_ / "bin/mke2fs";
    std::vector<std::string> mode = {"--unit",
                                     "--cov-script",
                                     (work_ / script).string(),
                                     "--cov-llvm-profdata",
                                     tool,
                                     "--cov-llvm-cov",
                                     tool,
                                     "--cov-collect",
                                     (srcdir_ / "cov_collect").string(),
                                     "--cov-object",
                                     (work_ / "object").string()};
    mode.insert(mode.end(), more.begin(), more.end());
    Outcome outcome = RunQemu(mode, {work_ / "kernel", work_ / "initrd"});
    env_ = without_coverage;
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
      env_ = env_.With("TEST_TIMEOUT", absl::StrCat(*test_timeout));
    } else {
      env_ = env_.Without("TEST_TIMEOUT");
    }
    std::vector<std::string> tail = {work_ / "kernel", work_ / "initrd"};
    if (!unit) {
      tail.emplace_back("casefold_tune_oops.sh");
    }
    Outcome outcome = RunQemu(
        unit ? std::vector<std::string>{"--unit"} : std::vector<std::string>{},
        tail);
    env_ = env_.Without("TEST_TIMEOUT");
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
    env_ = env_.With("TIMEOUT", "2");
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
  // The directory of the test's runfiles (TEST_SRCDIR), which holds the
  // scripts and the probes a test points run-qemu.sh at.
  fs::path srcdir_;
  std::string run_qemu_;
  // What run-qemu.sh runs with: this process's own, less and plus what a test
  // changes.
  Environment env_;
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
  env_ = env_.With("DCFS_PRESSURE_FILE", (work_ / "psi").string());
  env_ = env_.With("DCFS_IO_PRESSURE_FILE", (work_ / "psi-io").string());
  // A 10 s run: the clock, the pressure probe, says 1000 s and then 1010 s.
  Write("clock", "1000\n1010\n", false);
  env_ = env_.With("FAKE_CLOCK_FILE", (work_ / "clock").string());
  env_ = env_.With("FAKE_CLOCK_PROBE", (srcdir_ / "pressure_probe").string());
  env_ = env_.With("DCFS_PRESSURE_PROBE", (srcdir_ / "fake_clock").string());
  Outcome outcome =
      KillRun("TEST held FAIL (the daemon never blocked)", true, true);
  EXPECT_NE(outcome.exit_code, 0) << outcome.output;
  std::string verdict = Verdict(outcome);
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
  env_ = env_.With("TIMEOUT", "2");
  Outcome outcome = KillRun("TEST scenario PASS", false, true);
  EXPECT_NE(outcome.exit_code, 0) << outcome.output;
  std::string verdict = Verdict(outcome);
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
  env_ = env_.With("TIMEOUT", "2");
  Outcome outcome = KillRun("TEST scenario PASS", false, true, true);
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
  env_ = env_.With("TIMEOUT", "2");
  Outcome boot = KillRun("TEST scenario FAIL (x)", false, true);
  EXPECT_TRUE(absl::StartsWith(Verdict(boot), "== RESULT: FAIL ("))
      << boot.output;
  Outcome cut = KillRun("TEST scenario FAIL (x)", false, true, true);
  EXPECT_EQ(cut.exit_code, 1) << cut.output;
  EXPECT_EQ(LastVerdict(cut), "== RESULT: FAIL ==") << cut.output;
}

// A power cut whose boot 2, the checks, outlived its limit is hang-suspected;
// one whose checks failed, or whose boot 1 ended without its marker, failed.
TEST_F(RunQemuVerdictTest, ThePowerCutDriverTellsAHangFromAFailure) {
  PointPressureAtCannedFiles();
  env_ = env_.With("TIMEOUT", "2");
  Outcome hung = KillRun(kMemLine, true, true, true);
  EXPECT_EQ(hung.exit_code, 1) << hung.output;
  EXPECT_THAT(hung.output,
              testing::HasSubstr("power cut 'crash': HANG-SUSPECTED (the "
                                 "checks after the cut)"))
      << hung.output;
  EXPECT_EQ(LastVerdict(hung), "== RESULT: HANG-SUSPECTED ==") << hung.output;

  Write("canned-boot2", absl::StrCat(kMemLine, "TEST first FAIL (x)\n"), false);
  Outcome failed = KillRun(kMemLine, true, true, true);
  fs::remove(work_ / "canned-boot2");
  EXPECT_EQ(failed.exit_code, 1) << failed.output;
  EXPECT_THAT(failed.output,
              testing::HasSubstr("power cut 'crash': FAIL (the checks after "
                                 "the cut)"))
      << failed.output;
  EXPECT_EQ(LastVerdict(failed), "== RESULT: FAIL ==") << failed.output;

  Outcome no_marker = KillRun(kMemLine, false, false, true);
  EXPECT_EQ(no_marker.exit_code, 1) << no_marker.output;
  EXPECT_EQ(LastVerdict(no_marker), "== RESULT: FAIL ==") << no_marker.output;
}

// The disks' counts of a COST line are a report, on KVM as on a noisy kernel:
// measured, they are printed, and no run fails on a count of any size or on 0
// (russ, 2026-12-14: per-request costs stay the gate and the guests' totals are
// reports); printed ? (the counters found no disk the test names), nothing was
// measured, and that fails.
TEST_F(RunQemuVerdictTest, TheDisksCountsAreReportedAndHoldNothing) {
  Write("kvm", "", false);
  env_ = env_.With("DCFS_KVM_DEVICE", (work_ / "kvm").string());
  env_ = env_.With("TEST_TARGET", "//t:io");
  env_ = env_.Without("DCFS_NOISY");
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
    return RunQemu({"--unit"}, {work_ / "kernel", work_ / "initrd"});
  };
  Outcome measured = run_with_reads("3");
  EXPECT_EQ(measured.exit_code, 0) << measured.output;
  EXPECT_THAT(measured.output,
              testing::HasSubstr("disk I/O (reported, not held) 3 reads"))
      << measured.output;
  Outcome none = run_with_reads("0");
  EXPECT_EQ(none.exit_code, 0) << none.output;
  EXPECT_FALSE(absl::StartsWith(Verdict(none), "== RESULT: FAIL"))
      << none.output;
  // Printed ?: the counters found no disk the test names. Nothing was
  // measured, which is a failure of the measurement, not a count.
  Outcome unmeasured = run_with_reads("?");
  EXPECT_NE(unmeasured.exit_code, 0) << unmeasured.output;
  EXPECT_THAT(Verdict(unmeasured),
              testing::StartsWith("== RESULT: FAIL (disk counts not measured"))
      << unmeasured.output;
}

// The run's lcov is COVERAGE_DIR/qemu-<target>[-<log name>].dat, the target
// made safe for a file name: cov_collect is given the name and the script
// writes where it is told (its fourth argument).
TEST_F(RunQemuVerdictTest, TheCoverageFileIsNamedForTheTargetAndTheLog) {
  Write("cov.sh", "echo lcov >\"$4\"\n", false);
  env_ = env_.With("TEST_TARGET", "//t:a b");
  Outcome plain = CoverageRun("", "cov.sh");
  EXPECT_EQ(plain.exit_code, 0) << plain.output;
  EXPECT_TRUE(FileSize((work_ / "coverage/qemu-__t_a_b.dat").string()).ok())
      << plain.output;
  Outcome named = CoverageRun("", "cov.sh", {"--log-name", "second.log"});
  EXPECT_EQ(named.exit_code, 0) << named.output;
  EXPECT_TRUE(
      FileSize((work_ / "coverage/qemu-__t_a_b-second.dat").string()).ok())
      << named.output;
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
  env_ = env_.With("TEST_TARGET", "//t:lo|st");
  constexpr std::string_view kLost =
      "LLVM Profile Error: Failed to write file "
      "\"/cov/16254847151741618309_0.profraw\": No space left on device";
  Outcome outcome = CoverageRun(absl::StrCat(kLost, "\n"));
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

// The guest's report of an allocation failure that is no failure
// (guest/kernel_oops.cc): KERNEL-ADVISORY: lines, with "Call Trace:" right
// after the colon, which the host's failure pattern does not take.
TEST_F(RunQemuVerdictTest, AnAdvisoryTraceDoesNotFailAPassedGuest) {
  Outcome outcome = UnitRun(
      absl::StrCat(kMemLine,
                   "KERNEL-ADVISORY:w: page allocation failure: order:1, "
                   "mode:0x40820(GFP_ATOMIC)\n"
                   "KERNEL-ADVISORY:Call Trace:\n"
                   "KERNEL-ADVISORY: ? virtqueue_add+0x29c/0xc70\n"
                   "DCFS-TEST-EXIT=0\n"));
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
  EXPECT_THAT(outcome.output, testing::HasSubstr("== RESULT: PASS"))
      << outcome.output;
}

// A guest its time limit killed before it printed a verdict of its own is
// not a failed test: the limit guards against a hang and tests no
// correctness, so the verdict is a class of its own.
TEST_F(RunQemuVerdictTest, AGuestKilledByItsLimitIsHangSuspected) {
  env_ = env_.With("TIMEOUT", "2");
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

// A limit of 20 s or less (the last boot of a --boots or --power-cut run has
// what is left of one) has no keys and no note: its verdict is the kill's, as
// it was, so a boot that ends on its own in time passes whatever the clock.
TEST_F(RunQemuVerdictTest, AShortLimitHasNoKeysAndNoNote) {
  env_ = env_.With("TIMEOUT", "2");
  Write("stay", "", false);
  Outcome outcome = UnitRun(kMemLine);
  RemoveFile("stay");
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_FALSE(HasFile("keys-received"));
  EXPECT_FALSE(HasLink("timed-out.at"));
  EXPECT_THAT(outcome.output,
              testing::HasSubstr("the guest passed its time limit, 2 s"));
  // What the limit is, and what to do with a healthy test it stops.
  EXPECT_THAT(outcome.output,
              testing::HasSubstr("this is a time limit, the test's timeout "
                                 "class, set in test/qemu/guest_limits.bzl; "
                                 "a healthy slow test is raised there, with "
                                 "its measured run time"));
}

// A guest that outlives most of its limit has the limit pass for it (10 s
// before the kill) and is asked for the kernel's list of its tasks (sysrq-t,
// sent to the console as a BREAK and a key), so that the log names what it was
// stuck in. The verdict is the limit's, and the dump is no part of the log it
// is judged by: serial.log is cut at the limit; the dump is in the output.
// The guest stays up until the kill at its limit.
TEST_F(RunQemuVerdictTest, AGuestKilledByItsLimitPrintsItsTasksFirst) {
  env_ = env_.With("TIMEOUT", "22");
  Write("stay", "", false);
  Outcome outcome = UnitRun(kMemLine);
  RemoveFile("stay");
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_TRUE(HasFile("keys-received")) << outcome.output;
  EXPECT_THAT(outcome.output, testing::HasSubstr(KernelsDump()));
  EXPECT_THAT(outcome.output,
              testing::HasSubstr("== RESULT: HANG-SUSPECTED (guest limit 22 s"))
      << outcome.output;
  std::string log_text =
      ReadFileToString((work_ / "out" / "serial.log").string())
          .value_or("(unreadable)");
  EXPECT_THAT(log_text, testing::Not(testing::HasSubstr("sysrq: Show State")));
  EXPECT_THAT(log_text, testing::HasSubstr("MEM total="));
}

// A hung guest has QEMU's state printed in a real run of run-qemu.sh: its
// command line gives the monitor on descriptor 3 (the fake serves it only so),
// the printer is forked at the limit and the state is in the output after the
// dump's end, which is the kill (--sysrq-at kills the command after the dump,
// and signals it alone).
// This covers the wiring and the printing; the printer's session is tested in
// pressure_probe_test (TheStatePrinterIsInAProcessGroupOfItsOwn) and in
// sysrq_hang_test's real run (its output has the QEMU-STATE lines).
TEST_F(RunQemuVerdictTest, AHangsQemuStateIsPrintedAfterTheDump) {
  env_ = env_.With("TIMEOUT", "22");
  Write("stay", "", false);
  Write("monitor", "", false);
  Outcome outcome = UnitRun(kMemLine);
  RemoveFile("stay");
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_THAT(outcome.output,
              testing::HasSubstr("QEMU-STATE no virtio-blk device\n"))
      << outcome.output;
  EXPECT_THAT(
      outcome.output,
      testing::HasSubstr("QEMU-STATE info blockstats: fake: info blockstats\n"))
      << outcome.output;
}

// A slow guest that is asked for its dump, finishes its test after it and ends
// by itself is no hang (tools:grows_main_test, 2026-12-25): it is judged by its
// own result, and the dump's traces are no failure of its kernel.
TEST_F(RunQemuVerdictTest, AGuestThatFinishesAfterItsDumpIsJudgedByItsResult) {
  env_ = env_.With("TIMEOUT", "22");
  Write("stay", "", false);
  Write("finish", "", false);
  Write("late", absl::StrCat(kMemLine, "DCFS-TEST-EXIT=0\n"), false);
  Outcome outcome = UnitRun("[ RUN      ] Slow.Case\n");
  RemoveFile("stay");
  RemoveFile("finish");
  RemoveFile("late");
  EXPECT_TRUE(HasFile("keys-received")) << outcome.output;
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
  EXPECT_THAT(outcome.output, testing::HasSubstr("== RESULT: PASS"))
      << outcome.output;
}

// The same with the notes planted, so with no clock: a failure of the kernel
// before the dump, inside it or after it fails the guest that ended by itself,
// whatever its exit line says; so does its own failure, or no exit line.
TEST_F(RunQemuVerdictTest, AGuestThatEndedAfterItsDumpFailsOnAnyRealFailure) {
  constexpr std::string_view kOops = "Oops: 0000 [#1] SMP\nCall Trace:\n";
  constexpr std::string_view kExit = "DCFS-TEST-EXIT=0\n";
  Write("plant-at", "0", false);
  Write("ended", "", false);
  std::string dump = KernelsDump();
  std::string inside = dump;
  inside.insert(inside.find("task:kworker"), kOops);
  Outcome clean = UnitRun(absl::StrCat(dump, kMemLine, kExit));
  EXPECT_EQ(clean.exit_code, 0) << clean.output;
  for (const std::string &log :
       {absl::StrCat(kOops, dump, kMemLine, kExit),
        absl::StrCat(inside, kMemLine, kExit),
        absl::StrCat(dump, "Call Trace:\n", kMemLine, kExit),
        absl::StrCat(dump, kMemLine, kOops, kExit)}) {
    Outcome outcome = UnitRun(log);
    EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
    EXPECT_THAT(outcome.output, testing::HasSubstr("== RESULT: FAIL (kernel"))
        << outcome.output;
  }
  for (const std::string &log :
       {absl::StrCat(dump, kMemLine, "DCFS-TEST-EXIT=1\n"),
        absl::StrCat(dump, kMemLine)}) {
    Outcome outcome = UnitRun(log);
    EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
    EXPECT_TRUE(absl::StartsWith(LastVerdict(outcome), "== RESULT: FAIL ("))
        << outcome.output;
  }
}

// The fake has the limit pass (the dumper's notes, "plant-at") at the byte of
// the log it says, whatever the clock does, so that the cut's effect is tested
// with no kill to wait for. A limit at the start, and a guest the runner
// killed: an exit line that came after the limit is not read, so the run is a
// hang, as it would have been had the kill come first.
TEST_F(RunQemuVerdictTest, AGuestKilledAfterItsLimitIsHangSuspected) {
  Write("plant-at", "0", false);
  Outcome outcome = UnitRun(absl::StrCat(kMemLine, "DCFS-TEST-EXIT=0\n"));
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_THAT(outcome.output,
              testing::HasSubstr("== RESULT: HANG-SUSPECTED (guest limit"))
      << outcome.output;
}

// Nor is a kernel failure printed after the limit of a guest that was killed.
TEST_F(RunQemuVerdictTest, AKernelFailureAfterTheLimitIsHangSuspected) {
  Write("plant-at", "0", false);
  Outcome outcome = UnitRun(absl::StrCat("Oops: 0000 [#1] SMP\n", kMemLine));
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_THAT(outcome.output,
              testing::HasSubstr("== RESULT: HANG-SUSPECTED (guest limit"))
      << outcome.output;
}

// The notes of a boot's limit are its own: boots (--boots, --power-cut) share
// the directory, and the second finished in time, with a log longer than the
// first's at its limit. Without --begin forgetting them, the second would be
// cut at the first's.
TEST_F(RunQemuVerdictTest, AnEarlierBootsLimitIsNotThisBoots) {
  Write("plant-at", "3", false);
  Outcome first = UnitRun(absl::StrCat(kMemLine, "DCFS-TEST-EXIT=0\n"));
  EXPECT_EQ(first.exit_code, 1) << first.output;
  RemoveFile("plant-at");
  Outcome second = UnitRun(absl::StrCat(kMemLine, "DCFS-TEST-EXIT=0\n"));
  EXPECT_EQ(second.exit_code, 0) << second.output;
  EXPECT_THAT(second.output, testing::HasSubstr("== RESULT: PASS"))
      << second.output;
}

// A test that hangs on purpose (DCFS_EXPECT_HANG, sysrq_hang_test) passes on
// the limit's passing, the kernel's dump of its tasks, and a log as of the
// limit with the test's own gtest line and no kernel failure.
TEST_F(RunQemuVerdictTest, AHangMeantAndDumpedPasses) {
  env_ = env_.With("TIMEOUT", "21").With("DCFS_EXPECT_HANG", "1");
  Write("stay", "", false);
  Outcome outcome = UnitRun("[ RUN      ] SysrqHangGuest.Waits\n");
  RemoveFile("stay");
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
  EXPECT_THAT(outcome.output, testing::HasSubstr("HANG-SUSPECTED"))
      << outcome.output;
}

// The dump is the kernel's header at the start of a line: a line that has the
// words in it (a task's name) is none, so a guest whose log has no header of
// the tasks is no hang as meant.
TEST_F(RunQemuVerdictTest, AShowStateInsideALineIsNoDump) {
  env_ = env_.With("TIMEOUT", "21").With("DCFS_EXPECT_HANG", "1");
  Write("reply-t",
        "task:sysrq: Show State state:S\n"
        "Showing busy workqueues and worker pools:\n",
        false);
  Write("stay", "", false);
  Outcome outcome = UnitRun("[ RUN      ] SysrqHangGuest.Waits\n");
  RemoveFile("stay");
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
}

// A kernel failure, or a guest that never ran its test, is no hang as meant.
TEST_F(RunQemuVerdictTest, AHangAfterAKernelFailureOrBeforeTheTestFails) {
  env_ = env_.With("TIMEOUT", "21").With("DCFS_EXPECT_HANG", "1");
  Write("stay", "", false);
  Outcome failure =
      UnitRun("[ RUN      ] SysrqHangGuest.Waits\nBUG: kernel NULL pointer\n");
  EXPECT_EQ(failure.exit_code, 1) << failure.output;
  Outcome stuck = UnitRun("");
  RemoveFile("stay");
  EXPECT_EQ(stuck.exit_code, 1) << stuck.output;
}

// A guest hung after its exit line (in the guest's teardown) passed when the
// limit killed it, and passes now: its log as of the limit has the exit line.
TEST_F(RunQemuVerdictTest, AGuestHungAfterItsExitLinePasses) {
  env_ = env_.With("TIMEOUT", "2");
  Write("stay", "", false);
  Outcome outcome = UnitRun(absl::StrCat(kMemLine, "DCFS-TEST-EXIT=0\n"));
  RemoveFile("stay");
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
  EXPECT_THAT(outcome.output, testing::HasSubstr("== RESULT: PASS"))
      << outcome.output;
}

// A kernel failure before the limit fails the run, as it did.
TEST_F(RunQemuVerdictTest, AKernelFailureBeforeTheLimitFails) {
  env_ = env_.With("TIMEOUT", "2");
  Write("stay", "", false);
  Outcome outcome = UnitRun(
      absl::StrCat("Oops: 0000 [#1] SMP\n", kMemLine, "DCFS-TEST-EXIT=0\n"));
  RemoveFile("stay");
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_THAT(outcome.output, testing::HasSubstr("== RESULT: FAIL (kernel"))
      << outcome.output;
}

// A guest whose test failed and which then outlived its limit failed.
TEST_F(RunQemuVerdictTest, AFailedGuestKilledByItsLimitFailed) {
  env_ = env_.With("TIMEOUT", "2");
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
  env_ = env_.With("TIMEOUT", "2");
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
  env_ = env_.With("TIMEOUT", "2");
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

// The guest gets Bazel's TEST_TIMEOUT less the smaller of 60 s and a quarter
// of it (45, 240, 840 and 3540 s for the classes short, moderate, long and
// eternal), and 3540 s when Bazel set none, the same for a unit test and an
// end-to-end one and under either accelerator. DCFS_KVM_DEVICE names the KVM
// device (default /dev/kvm), so a guest, which has none, runs both: a writable
// file stands for the device.
TEST_F(RunQemuVerdictTest, TheGuestLimitIsTheOuterLimitLessItsMargin) {
  for (bool kvm : {false, true}) {
    if (kvm) {
      Write("kvm", "", false);
      env_ = env_.With("DCFS_KVM_DEVICE", (work_ / "kvm").string());
    } else {
      env_ = env_.With("DCFS_FORCE_TCG", "1");
    }
    for (bool unit : {false, true}) {
      EXPECT_EQ(GuestTimeout(unit), 3540) << kvm << unit;
      EXPECT_EQ(GuestTimeout(unit, 3600), 3540) << kvm << unit;
      EXPECT_EQ(GuestTimeout(unit, 300), 240) << kvm << unit;
      EXPECT_EQ(GuestTimeout(unit, 900), 840) << kvm << unit;
      EXPECT_EQ(GuestTimeout(unit, 60), 45) << kvm << unit;
    }
    env_ = env_.Without("DCFS_FORCE_TCG");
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

// The whole oops block is reported, not only the lines that say "Oops" or
// "panic": its RIP, Code: and Call Trace are what say which instruction
// died (stress_short_test_ext4, 2026-12-14: "Oops: int3" at 2.6 s under
// TCG, and the lines shown could not say where). Lines before the first
// oops are not part of it.
TEST_F(RunQemuVerdictTest, AnOopsWhileBootingIsReportedWhole) {
  Outcome outcome = UnitRun(
      "[    1.0] before the oops\n"
      "[    2.6] Oops: int3: 0000 [#1] SMP NOPTI\n"
      "[    2.6] CPU: 1 UID: 0 PID: 1 Comm: init\n"
      "[    2.6] RIP: 0010:text_poke_bp_batch+0x1d/0x200\n"
      "[    2.6] Code: 90 cc 90 90\n"
      "[    2.6] Call Trace:\n"
      "[    2.6]  <IRQ>\n"
      "[    2.6]  smp_call_function_single+0x10/0x20\n"
      "[    2.6] Oops: int3: 0000 [#2] SMP NOPTI\n"
      "[    2.6] Kernel panic - not syncing: Fatal exception in interrupt\n"
      "[    2.6] ---[ end Kernel panic - not syncing ]---\n"
      "[    2.7] after the panic\n");
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  // The output also echoes the serial log; only the report is judged.
  constexpr std::string_view kReportStart = "died while booting; the lines:\n";
  size_t start = outcome.output.find(kReportStart);
  ASSERT_NE(start, std::string::npos) << outcome.output;
  std::string report = outcome.output.substr(start);
  for (std::string_view shown :
       {"RIP: 0010:text_poke_bp_batch+0x1d/0x200", "Code: 90 cc 90 90",
        "Call Trace:", "smp_call_function_single+0x10/0x20", "Kernel panic",
        "end Kernel panic"}) {
    EXPECT_THAT(report, testing::HasSubstr(shown)) << report;
  }
  EXPECT_THAT(report, testing::Not(testing::HasSubstr("before the oops")))
      << report;
  EXPECT_THAT(report, testing::Not(testing::HasSubstr("after the panic")))
      << report;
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
