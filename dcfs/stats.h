// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_STATS_H_
#define DCFS_STATS_H_

// `dcfs stats MOUNTPOINT [--format=prometheus]`: asks the daemon of a mount
// for its counts (DCFS_IOC_STATS, dcfs/dcfs_ioctl.h) and prints them, for a
// person or for Prometheus. dcfs(8), "Statistics", says what they mean. It asks
// nothing of the source's disks.

#include <span>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/spinup_monitor.h"

namespace dcfs {

// The daemon's `report`, made at `now`, as the ioctl's answer.
Stats StatsOf(const SpinupMonitor::Report &report, absl::Time now);

// Whether a program run as `name` (argv[0] without its directory) with `words`
// after it is `dcfs stats`.
bool IsStatsCommand(std::string_view name, std::span<const std::string> words);

struct StatsArgs {
  std::string mountpoint;
  bool prometheus = false;
};

// The words after `stats`. InvalidArgument (a usage error) for another flag or
// format, or not one mount point.
absl::StatusOr<StatsArgs> ParseStatsArgs(std::span<const std::string> words);

// The report for a person, its dates in `zone`.
std::string StatsText(std::string_view mountpoint, const Stats &stats,
                      absl::TimeZone zone);

// The same as Prometheus reads it (its text exposition format 0.0.4).
std::string StatsPrometheus(std::string_view mountpoint, const Stats &stats);

// The command, as a process: `words` are those after `stats`. Returns the exit
// status: 0, or 1 with the reason on standard error.
int StatsMain(std::span<const std::string> words);

}  // namespace dcfs

#endif  // DCFS_STATS_H_
