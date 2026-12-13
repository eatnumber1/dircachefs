// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The guest's memory sampler (guest/init, "Guest memory sampler"):
//
//   mem_sampler [--announce] [--once] OUT RAMDISKS
//
// Ten times a second it samples /proc and publishes the MEM line of the
// extremes so far at OUT, until it is killed (with --once, after the first
// line); once a minute it prints an ACTIVITY line and, once after the first
// line, a CALIBRATION line (guest/mem_sampler.h). RAMDISKS is 1 where the RAM
// disks are on the tmpfs at /ramdisks. With --announce it prints "first" once
// OUT has a line (guest/systemd_run.sh).
#include <cstdint>
#include <iostream>
#include <string_view>
#include <vector>

#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "test/qemu/guest/mem_sampler.h"

namespace {
// chosen: the sampler's resolution, ten samples a second; no verdict waits on
// it (see the sleep in main).
const absl::Duration kSamplePeriod = absl::Milliseconds(100);
// chosen: an ACTIVITY line a minute (guest/mem_sampler.h): sixty lines in
// the log of an hour's guest; a report's cadence, no verdict waits on it.
constexpr double kActivityEverySeconds = 60;
// chosen: rounds of the CALIBRATION work (guest/mem_sampler.h); measured
// (2026-12-13) to cost about a quarter of a second under emulation. No verdict
// reads it.
constexpr int64_t kCalibrationIterations = 25000000;
// The exit status of a wrong command line (usage, below).
constexpr int kUsageStatus = 2;
// The exit status when the announce cannot be written out (a closed stdout).
constexpr int kAnnounceFailed = 1;
// argc without a flag; each flag adds one. The flags come before OUT, in the
// order --announce, --once, each at most once.
constexpr int kArgcPlain = 3;

// The flags before OUT: --announce, then --once, each if it is there.
struct Flags {
  bool announce = false;
  bool once = false;
  int count = 0;
};

Flags ParseFlags(const std::vector<std::string_view> &args) {
  Flags flags;
  if (args.size() > 1 && args[1] == "--announce") {
    flags.announce = true;
    ++flags.count;
  }
  if (args.size() > 1 + flags.count && args[1 + flags.count] == "--once") {
    flags.once = true;
    ++flags.count;
  }
  return flags;
}

}  // namespace

int main(int argc, char *argv[]) {
  std::vector<std::string_view> args(argv, argv + argc);
  Flags flags = ParseFlags(args);
  bool announce = flags.announce;
  bool once = flags.once;
  if (argc != kArgcPlain + flags.count) {
    absl::FPrintF(stderr,
                  "usage: mem_sampler [--announce] [--once] OUT RAMDISKS\n");
    return kUsageStatus;
  }
  std::string_view out = argv[argc - 2];
  bool ramdisks = std::string_view(argv[argc - 1]) == "1";
  dcfs::testonly::MemPeaks peaks;
  dcfs::testonly::Activity reported = dcfs::testonly::ReadActivity("/proc");
  double reported_at = 0;
  for (;;) {
    dcfs::testonly::Sample(
        "/proc", ramdisks ? dcfs::testonly::RamdisksKib("/", "/ramdisks") : 0,
        &peaks);
    dcfs::testonly::Publish(out, dcfs::testonly::MemLine(peaks));
    if (peaks.samples == 1 &&
        !dcfs::testonly::ReportFirstLine(announce, once, kCalibrationIterations,
                                         std::cout, std::cerr)) {
      return kAnnounceFailed;
    }
    if (once) return 0;
    double up = 0;
    if (absl::SimpleAtod(peaks.up, &up) &&
        up - reported_at >= kActivityEverySeconds) {
      dcfs::testonly::Activity now = dcfs::testonly::ReadActivity("/proc");
      // On standard error, the guest's console: standard output may be the
      // pipe of --announce's reader, which reads one line and goes.
      absl::FPrintF(stderr, "%s",
                    dcfs::testonly::ActivityLine(peaks.up, reported, now));
      reported = now;
      reported_at = up;
    }
    // cannot signal: the kernel raises no event when a memory figure
    // reaches a new extreme. The period is the sampler's resolution; no
    // verdict waits on it.
    absl::SleepFor(kSamplePeriod);
  }
}
