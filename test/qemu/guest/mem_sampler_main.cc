// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The guest's memory sampler (guest/init, "Guest memory sampler"):
//
//   mem_sampler [--announce] OUT RAMDISKS
//
// Ten times a second it samples /proc and publishes the MEM line of the
// extremes so far at OUT (guest/mem_sampler.h), until it is killed. RAMDISKS
// is 1 for a guest whose RAM disks are on the tmpfs at /ramdisks. With
// --announce it prints "first" once OUT has a line, for a reader that waits
// for one (guest/systemd_run.sh reads it from a fifo).
#include <cstdio>
#include <string_view>

#include "absl/strings/str_format.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "test/qemu/guest/mem_sampler.h"

namespace {
// chosen: the sampler's resolution, ten samples a second; no verdict waits on
// it (see the sleep in main).
const absl::Duration kSamplePeriod = absl::Milliseconds(100);
// The exit status of a wrong command line (usage, below).
constexpr int kUsageStatus = 2;
// The exit status when the announce cannot be written out (a closed stdout).
constexpr int kAnnounceFailed = 1;
// argc with --announce, and without it.
constexpr int kArgcAnnounce = 4;
constexpr int kArgcPlain = 3;
}  // namespace

int main(int argc, char *argv[]) {
  bool announce = argc >= 2 && std::string_view(argv[1]) == "--announce";
  if (argc != (announce ? kArgcAnnounce : kArgcPlain)) {
    absl::FPrintF(stderr, "usage: mem_sampler [--announce] OUT RAMDISKS\n");
    return kUsageStatus;
  }
  std::string_view out = argv[argc - 2];
  bool ramdisks = std::string_view(argv[argc - 1]) == "1";
  dcfs::testonly::MemPeaks peaks;
  for (;;) {
    dcfs::testonly::Sample(
        "/proc", ramdisks ? dcfs::testonly::RamdisksKib("/", "/ramdisks") : 0,
        &peaks);
    dcfs::testonly::Publish(out, dcfs::testonly::MemLine(peaks));
    if (announce && peaks.samples == 1) {
      absl::FPrintF(stdout, "first\n");
      if (std::fflush(stdout) == EOF) return kAnnounceFailed;
    }
    // cannot signal: the kernel raises no event when a memory figure
    // reaches a new extreme. The period is the sampler's resolution; no
    // verdict waits on it.
    absl::SleepFor(kSamplePeriod);
  }
}
