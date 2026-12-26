// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The guest's memory sampler (guest/init, "Guest memory sampler"):
//
//   mem_sampler [--announce] [--slow] OUT RAMDISKS
//
// Ten times a second (--slow: once a second, for a guest whose clock jumps
// when it idles) it samples /proc and publishes the MEM line of the extremes
// so far at OUT, until it is killed; once a minute it prints an ACTIVITY line
// and, once after the first line, a CALIBRATION line (guest/mem_sampler.h).
// RAMDISKS is 1 where the RAM disks are on the tmpfs at /ramdisks. With
// --announce it prints "first" once OUT has a line (guest/systemd_run.sh).
#include <fcntl.h>
#include <termios.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/clock.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "test/qemu/deadlock_verdict.h"
#include "test/qemu/guest/deadlock.h"
#include "test/qemu/guest/mem_sampler.h"

#ifdef __has_feature
#if __has_feature(address_sanitizer)
// The sampler allocates and frees about 85 KiB at each sample (the maps and
// strings of /proc/meminfo and of every process's status), ten times a
// second. ASan's allocator parks freed memory in a quarantine of up to
// 256 MiB, so under --config=asan the sampler's own RSS climbed by that much
// over a few minutes (measured: top=mem_sampler:429:234516 KiB at 2815
// samples in a guest of 994,088 KiB, against dcfs's 45,424) and the guest ran
// short of memory for the test it samples: memory_test_xfs failed
// no-reclaim, 832 pages scanned. The quarantine exists to catch a
// use-after-free of the program under test; nothing here keeps a pointer past
// its free. The program under test keeps the default quarantine.
extern "C" const char *__asan_default_options() {
  return "quarantine_size_mb=0:thread_local_quarantine_size_kb=0";
}
#endif
#endif

namespace {
// chosen: an ACTIVITY line a minute (guest/mem_sampler.h): sixty lines in
// the log of an hour's guest; a report's cadence, no verdict waits on it.
constexpr double kActivityEverySeconds = 60;
// chosen: rounds of the CALIBRATION work (guest/mem_sampler.h); measured
// (2026-12-13) to cost about a quarter of a second under emulation. No verdict
// reads it.
constexpr int64_t kCalibrationIterations = 25000000;
// chosen: a look at the tasks every five seconds of the guest's uptime. How
// often the sampler spends the CPU of a look (a stat and a status of each task
// of the guest); no verdict depends on it, since a deadlock does not end.
constexpr double kLookEverySeconds = 5;
// The variable that names the program that ends a UML guest (guest/init).
constexpr std::string_view kRebootVariable = "DCFS_REBOOT=";
// The sysrq keys the host's dump sends (test/qemu/sysrq_dump.h): the loglevel
// up so that the console shows the dump, every task's state, the loglevel
// back.
constexpr std::string_view kSysrqKeys[] = {"9", "t", "3"};
// The exit status of a wrong command line (usage, below).
constexpr int kUsageStatus = 2;
// The exit status when the announce cannot be written out (a closed stdout).
constexpr int kAnnounceFailed = 1;
// argc without a flag; each flag adds one. The flags come before OUT, in the
// order --announce, --slow, each at most once.
constexpr int kArgcPlain = 3;

// The programs that end the guest: the one the UML runner names in
// DCFS_REBOOT (guest/init's finish() runs it by that path), else the
// busybox's reboot, which guest/init runs by name.
std::vector<std::string> RebootPrograms() {
  std::string environment = dcfs::ReadTextFile("/proc/self/environ");
  for (std::string_view assignment : absl::StrSplit(environment, '\0')) {
    if (absl::ConsumePrefix(&assignment, kRebootVariable)) {
      return {std::string(assignment)};
    }
  }
  return {"/bin/reboot", "/sbin/reboot"};
}

// A deadlock was found: say so on the console, have the kernel dump the
// tasks, and end the guest as guest/init's finish() does (a QEMU guest's
// `reboot -f`; the UML runner names its own in DCFS_REBOOT). TEST-FAILED is
// what guest/init prints for a test that failed. Returns only if
// the guest could not be ended: the limit of the test and its dump stay behind.
void ReportDeadlock(const dcfs::Decision &decision) {
  // The verdict line before the dump: the runners cut the log after it
  // (test/qemu/deadlock_verdict.h), as they cut a hung guest's at its limit.
  absl::FPrintF(stderr, "%s%s\n", dcfs::DeadlockLines(decision),
                dcfs::kTestFailedLine);
  bool sysrq = true;
  for (std::string_view key : kSysrqKeys) {
    sysrq = dcfs::WriteTextFile("/proc/sysrq-trigger", key) && sysrq;
  }
  if (!sysrq) {
    // UML has no sysrq (MAGIC_SYSRQ depends on !UML): the stacks.
    for (const dcfs::Waiter &waiter : decision.waiters) {
      absl::FPrintF(
          stderr, "DCFS-DEADLOCK-STACK pid=%d name=%s\n%s", waiter.tid,
          waiter.name,
          dcfs::ReadTextFile(absl::StrCat("/proc/", waiter.tid, "/stack")));
    }
  }
  tcdrain(STDERR_FILENO);
  dcfs::syscalls::sync();
  for (const std::string &program : RebootPrograms()) {
    std::vector<std::string> argv = {"reboot", "-f"};
    absl::Status status = dcfs::syscalls::execv(program, argv);
    absl::FPrintF(stderr, "mem_sampler: %s: %v\n", program, status);
  }
}

// The guest's deadlock detector (guest/deadlock.h): a look at the tasks of
// the test every few seconds of uptime; DeadlockWatch decides what to do.
class Detector {
 public:
  // `fusectl`: mount it now, at the sampler's start, before any test runs, and
  // keep it for its life, as a system with fusectl mounted at boot has
  // (SamplerMountsFusectl: a guest can declare it never does).
  explicit Detector(bool fusectl) : sampler_(dcfs::syscalls::getpid()) {
    if (fusectl) MountFuseControl();
  }

  void Look() {
    std::vector<int64_t> harness = dcfs::HarnessTgids(sampler_);
    dcfs::Snapshot now = dcfs::ReadSnapshot(
        "/proc", "/sys", harness,
        fuse_control_.has_value() ? &*fuse_control_ : nullptr);
    dcfs::Decision decision = dcfs::Decide(now, harness);
    switch (watch_.Observe(std::move(now), decision, harness)) {
      case dcfs::DeadlockWatch::Action::kNothing:
        break;
      case dcfs::DeadlockWatch::Action::kReport:
        // Returns only if the guest could not be ended: said once, and the
        // limit of the test and its dump stay behind it.
        ReportDeadlock(decision);
        break;
    }
  }

 private:
  // dcfs's own kind of fusectl mount: detached, in no mount table, so that no
  // test sees it (a mount in a namespace of the sampler's own would keep the
  // test's filesystems busy for as long as the sampler lives). Without one the
  // FUSE connections stay unread (Snapshot::fuse_waiting), which is doubt.
  void MountFuseControl() {
    absl::StatusOr<dcfs::FileDescriptor> mount = dcfs::MountFusectl();
    if (mount.ok()) {
      fuse_control_ = std::move(*mount);
    } else {
      absl::FPrintF(stderr, "mem_sampler: fusectl: %v\n", mount.status());
    }
  }

  pid_t sampler_;
  dcfs::DeadlockWatch watch_;
  std::optional<dcfs::FileDescriptor> fuse_control_;
};

}  // namespace

int main(int argc, char *argv[]) {
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(argv_span.begin(), argv_span.end());
  dcfs::SamplerFlags flags = dcfs::ParseFlags(args);
  bool announce = flags.announce;
  if (args.size() != kArgcPlain + flags.count) {
    absl::FPrintF(stderr,
                  "usage: mem_sampler [--announce] [--slow] OUT RAMDISKS\n");
    return kUsageStatus;
  }
  std::string_view out = args[args.size() - 2];
  bool ramdisks = args[args.size() - 1] == "1";
  dcfs::MemPeaks peaks;
  dcfs::Activity reported = dcfs::ReadActivity("/proc");
  double reported_at = 0;
  double looked_at = 0;
  Detector watch(
      dcfs::SamplerMountsFusectl(dcfs::ReadTextFile("/proc/cmdline")));
  for (;;) {
    dcfs::Sample("/proc", ramdisks ? dcfs::RamdisksKib("/", "/ramdisks") : 0,
                 &peaks);
    dcfs::Publish(out, dcfs::MemLine(peaks));
    if (peaks.samples == 1 &&
        !dcfs::ReportFirstLine(announce, kCalibrationIterations, std::cout,
                               std::cerr)) {
      return kAnnounceFailed;
    }
    double up = 0;
    bool timed = absl::SimpleAtod(peaks.up, &up);
    // Not a time-travel guest's (--slow): the exact I/O its tests assert
    // (cancel_test, cancel_inventory_test) moved by a few requests under asan
    // with the looks of a guest that does nothing else; the controller sees
    // that guest from outside.
    if (timed && !flags.slow && up - looked_at >= kLookEverySeconds) {
      looked_at = up;
      watch.Look();
    }
    if (timed && up - reported_at >= kActivityEverySeconds) {
      dcfs::Activity now = dcfs::ReadActivity("/proc");
      // On standard error, the guest's console: standard output may be the
      // pipe of --announce's reader, which reads one line and goes.
      absl::FPrintF(stderr, "%s", dcfs::ActivityLine(peaks.up, reported, now));
      reported = now;
      reported_at = up;
    }
    // cannot signal: the kernel raises no event when a memory figure
    // reaches a new extreme. The period is the sampler's resolution; no
    // verdict waits on it.
    absl::SleepFor(flags.period);
  }
}
