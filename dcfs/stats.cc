// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/stats.h"

#include <fcntl.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/escape.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/dcfs_ioctl_request.h"  // IWYU pragma: keep
#include "dcfs/spinup_estimate.h"
#include "dcfs/spinup_monitor.h"

namespace dcfs {
namespace {

static_assert(Stats::kSpindowns == kSpindownTimes.size());

constexpr std::string_view kUsage =
    "usage: dcfs stats MOUNTPOINT [--format=prometheus]";

constexpr int64_t kSecondsInAMinute = 60;

// "31 h 05 min".
std::string HoursAndMinutes(int64_t seconds) {
  constexpr int64_t kMinutesInAnHour = 60;
  int64_t minutes = seconds / kSecondsInAMinute;
  return absl::StrFormat("%d h %02d min", minutes / kMinutesInAnHour,
                         minutes % kMinutesInAnHour);
}

absl::StatusOr<Stats> StatsOfMount(const std::string &mountpoint) {
  ASSIGN_OR_RETURN(FileDescriptor root,
                   syscalls::open(mountpoint, O_RDONLY | O_DIRECTORY));
  Stats stats;
  absl::Status asked = BackingIoctl<kDcfsIocStats>(root, &stats).status();
  if (asked.ok()) return stats;
  return FailedPreconditionErrorBuilder()
         << EscapeBytes(mountpoint)
         << " gives no statistics (is it on a dcfs mount, and one that this "
            "version of dcfs serves?): "
         << asked;
}

// One metric's lines: its help and type, then a line for each value.
class Metric {
 public:
  Metric(std::string &out, std::string_view mountpoint, std::string_view name,
         std::string_view type, std::string_view help)
      : out_(out), name_(name) {
    // The three characters that a label's value escapes.
    mountpoint_ = absl::StrReplaceAll(
        mountpoint, {{"\\", "\\\\"}, {"\"", "\\\""}, {"\n", "\\n"}});
    absl::StrAppend(&out_, "# HELP ", name, " ", help, "\n# TYPE ", name, " ",
                    type, "\n");
  }
  void Add(int64_t value, std::string_view labels = "") {
    absl::StrAppend(&out_, name_, "{mountpoint=\"", mountpoint_, "\"", labels,
                    "} ", value, "\n");
  }

 private:
  std::string &out_;
  std::string name_;
  std::string mountpoint_;
};

}  // namespace

Stats StatsOf(const SpinupMonitor::Report &report, absl::Time now) {
  Stats stats;
  stats.answered_unix_seconds = absl::ToUnixSeconds(now);
  stats.started_unix_seconds = absl::ToUnixSeconds(report.since);
  stats.metadata_requests = report.metadata_requests;
  stats.metadata_requests_from_cache = report.from_cache;
  if (!report.spinups.has_value()) return stats;
  stats.sees_disks = 1;
  for (size_t which = 0; which < stats.spindowns.size(); ++which) {
    const SpinupEstimate::Row &row = (*report.spinups)[which];
    stats.spindowns[which] = {
        .spindown_seconds = absl::ToInt64Seconds(row.spindown),
        .spinups_without_dcfs = row.without_dcfs.spinups,
        .spinups_with_dcfs = row.with_dcfs.spinups,
        .seconds_asleep_without_dcfs =
            absl::ToInt64Seconds(row.without_dcfs.asleep),
        .seconds_asleep_with_dcfs = absl::ToInt64Seconds(row.with_dcfs.asleep),
        .left_out = row.left_out};
  }
  return stats;
}

bool IsStatsCommand(std::string_view name, std::span<const std::string> words) {
  return name == "dcfs" && !words.empty() && words.front() == "stats";
}

absl::StatusOr<StatsArgs> ParseStatsArgs(std::span<const std::string> words) {
  StatsArgs args;
  for (const std::string &word : words) {
    std::pair<std::string_view, std::string_view> split =
        absl::StrSplit(word, absl::MaxSplits('=', 1));
    const auto &[arg, value] = split;
    if (arg == "--format" && value == "prometheus") {
      args.prometheus = true;
    } else if (word.starts_with('-') || word.empty()) {
      return InvalidArgumentErrorBuilder()
             << "unknown argument \"" << EscapeBytes(word) << "\"";
    } else if (!args.mountpoint.empty()) {
      return InvalidArgumentErrorBuilder() << "more than one MOUNTPOINT";
    } else {
      args.mountpoint = word;
    }
  }
  if (args.mountpoint.empty()) {
    return InvalidArgumentErrorBuilder() << "no MOUNTPOINT";
  }
  return args;
}

std::string StatsText(std::string_view mountpoint, const Stats &stats,
                      absl::TimeZone zone) {
  absl::Time since = absl::FromUnixSeconds(stats.started_unix_seconds);
  std::string text = absl::StrFormat(
      "%s, since %s (%s)\n\nMetadata requests answered from the cache: %d of "
      "%d\n\n",
      EscapeBytes(mountpoint),
      absl::FormatTime("%Y-%m-%d %H:%M:%S %Z", since, zone),
      HoursAndMinutes(stats.answered_unix_seconds - stats.started_unix_seconds),
      stats.metadata_requests_from_cache, stats.metadata_requests);
  if (stats.sees_disks == 0) {
    absl::StrAppend(&text,
                    "No spin-ups: dcfs cannot see the source's disks.\n");
    return text;
  }
  absl::StrAppend(&text,
                  "Estimated spin-ups of the source's disks:\n"
                  "\n"
                  "If they spin     Without       With    Avoided  Extra sleep "
                  "      Times\n"
                  "down after          dcfs       dcfs                         "
                  " left out\n");
  for (const Stats::Spindown &row : stats.spindowns) {
    absl::StrAppendFormat(&text, "%6d min    %10d %10d %10d %12s  %10d\n",
                          row.spindown_seconds / kSecondsInAMinute,
                          row.spinups_without_dcfs, row.spinups_with_dcfs,
                          row.spinups_without_dcfs - row.spinups_with_dcfs,
                          HoursAndMinutes(row.seconds_asleep_with_dcfs -
                                          row.seconds_asleep_without_dcfs),
                          row.left_out);
  }
  absl::StrAppend(&text,
                  "\nLeft out: quiet times in which the disks were used, dcfs "
                  "does not know when.\n");
  return text;
}

std::string StatsPrometheus(std::string_view mountpoint, const Stats &stats) {
  std::string text;
  Metric(text, mountpoint, "dcfs_start_time_seconds", "gauge",
         "When dcfs started, in Unix time.")
      .Add(stats.started_unix_seconds);
  Metric(text, mountpoint, "dcfs_metadata_requests_total", "counter",
         "Requests for names, attributes and listings.")
      .Add(stats.metadata_requests);
  Metric(text, mountpoint, "dcfs_metadata_requests_from_cache_total", "counter",
         "Those of them that the cache answered.")
      .Add(stats.metadata_requests_from_cache);
  if (stats.sees_disks == 0) return text;
  auto label = [](const Stats::Spindown &row) {
    return absl::StrCat(",spindown_minutes=\"",
                        row.spindown_seconds / kSecondsInAMinute, "\"");
  };
  constexpr std::string_view kWithout = ",history=\"without_dcfs\"";
  constexpr std::string_view kWith = ",history=\"with_dcfs\"";
  Metric spinups(text, mountpoint, "dcfs_estimated_disk_spinups_total",
                 "counter",
                 "Spin-ups of the source's disks, if they spin down after "
                 "spindown_minutes.");
  for (const Stats::Spindown &row : stats.spindowns) {
    spinups.Add(row.spinups_without_dcfs, absl::StrCat(label(row), kWithout));
    spinups.Add(row.spinups_with_dcfs, absl::StrCat(label(row), kWith));
  }
  Metric asleep(text, mountpoint, "dcfs_estimated_disk_sleep_seconds_total",
                "counter", "How long the source's disks slept.");
  for (const Stats::Spindown &row : stats.spindowns) {
    asleep.Add(row.seconds_asleep_without_dcfs,
               absl::StrCat(label(row), kWithout));
    asleep.Add(row.seconds_asleep_with_dcfs, absl::StrCat(label(row), kWith));
  }
  Metric left_out(text, mountpoint, "dcfs_quiet_times_left_out_total",
                  "counter",
                  "Quiet times in which the disks were used, not known when.");
  for (const Stats::Spindown &row : stats.spindowns) {
    left_out.Add(row.left_out, label(row));
  }
  return text;
}

int StatsMain(std::span<const std::string> words) {
  absl::StatusOr<StatsArgs> args = ParseStatsArgs(words);
  if (!args.ok()) {
    LOG(ERROR) << args.status() << "; " << kUsage;
    return 1;
  }
  absl::StatusOr<Stats> stats = StatsOfMount(args->mountpoint);
  if (!stats.ok()) {
    LOG(ERROR) << stats.status();
    return 1;
  }
  std::string text =
      args->prometheus
          ? StatsPrometheus(args->mountpoint, *stats)
          : StatsText(args->mountpoint, *stats, absl::LocalTimeZone());
  absl::PrintF("%s", text);
  int failed = std::fflush(stdout) | std::ferror(stdout);
  if (failed == 0) return 0;
  LOG(ERROR) << "the report could not be written to standard output";
  return 1;
}

}  // namespace dcfs
