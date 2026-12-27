// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/stats.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "dcfs/spinup_estimate.h"
#include "dcfs/spinup_monitor.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr absl::Time kStart = absl::FromUnixSeconds(1'800'000'000);

constexpr int64_t kRequests = 1000;
constexpr int64_t kFromCache = 990;
constexpr absl::Duration kUptime = absl::Hours(149);
constexpr SpinupEstimate::Disks kWithout = {.spinups = 48,
                                            .asleep = absl::Hours(50)};
constexpr SpinupEstimate::Disks kWith = {.spinups = 14,
                                         .asleep = absl::Minutes(5645)};
constexpr int64_t kLeftOut = 3;
constexpr SpinupEstimate::Disks kSleptOnce = {.spinups = 1,
                                              .asleep = absl::Minutes(25)};

SpinupMonitor::Report ReportWithDisks() {
  SpinupMonitor::Report report;
  report.since = kStart;
  report.metadata_requests = kRequests;
  report.from_cache = kFromCache;
  SpinupEstimate::Rows &rows = report.spinups.emplace();
  for (size_t which = 0; which < rows.size(); ++which) {
    rows[which].spindown = kSpindownTimes[which];
  }
  rows[2].without_dcfs = kWithout;
  rows[2].with_dcfs = kWith;
  rows[2].left_out = kLeftOut;
  // dcfs let the disks sleep where they never would have.
  rows.back().with_dcfs = kSleptOnce;
  return report;
}

SpinupMonitor::Report ReportWithoutDisks() {
  SpinupMonitor::Report report;
  report.since = kStart;
  report.metadata_requests = 2;
  return report;
}

TEST(StatsTest, TextIsATableOfSpindownTimes) {
  EXPECT_EQ(
      StatsText("/mnt/media", StatsOf(ReportWithDisks(), kStart + kUptime),
                absl::UTCTimeZone()),
      "/mnt/media, since 2027-01-15 08:00:00 UTC (149 h 00 min)\n"
      "\n"
      "Metadata requests answered from the cache: 990 of 1000\n"
      "\n"
      "Estimated spin-ups of the source's disks:\n"
      "\n"
      "If they spin     Without       With    Avoided  Extra sleep       "
      "Times\n"
      "down after          dcfs       dcfs                          left out\n"
      "     5 min             0          0          0   0 h 00 min           "
      "0\n"
      "    10 min             0          0          0   0 h 00 min           "
      "0\n"
      "    20 min            48         14         34  44 h 05 min           "
      "3\n"
      "    30 min             0          0          0   0 h 00 min           "
      "0\n"
      "    60 min             0          1         -1   0 h 25 min           "
      "0\n"
      "\n"
      "Left out: quiet times in which the disks were used, dcfs does not know "
      "when.\n");
}

TEST(StatsTest, TextWithoutDisksSaysSo) {
  std::string text =
      StatsText("/mnt/a\nb", StatsOf(ReportWithoutDisks(), kStart + kUptime),
                absl::UTCTimeZone());
  EXPECT_THAT(text, HasSubstr("/mnt/a\\nb, since"));
  EXPECT_THAT(text, HasSubstr("answered from the cache: 0 of 2\n"));
  EXPECT_THAT(text, HasSubstr("dcfs cannot see the source's disks"));
  EXPECT_THAT(text, Not(HasSubstr("Avoided")));
}

// The value of `metric` for `/mnt/"m\`, with `labels` after the mount point.
std::string Line(std::string_view metric, std::string_view labels,
                 std::string_view value) {
  return absl::StrCat("\n", metric, R"({mountpoint="/mnt/\"m\\")", labels, "} ",
                      value, "\n");
}

TEST(StatsTest, PrometheusHasEachHistory) {
  std::string text = StatsPrometheus(
      "/mnt/\"m\\", StatsOf(ReportWithDisks(), kStart + kUptime));
  constexpr std::string_view kSpinups = "dcfs_estimated_disk_spinups_total";
  for (const std::string &line : {
           Line("dcfs_start_time_seconds", "", "1800000000"),
           Line("dcfs_metadata_requests_total", "", "1000"),
           Line("dcfs_metadata_requests_from_cache_total", "", "990"),
           Line(kSpinups, R"(,spindown_minutes="20",history="without_dcfs")",
                "48"),
           Line(kSpinups, R"(,spindown_minutes="20",history="with_dcfs")",
                "14"),
           Line("dcfs_estimated_disk_sleep_seconds_total",
                R"(,spindown_minutes="60",history="with_dcfs")", "1500"),
           Line("dcfs_quiet_times_left_out_total", R"(,spindown_minutes="20")",
                "3"),
       }) {
    EXPECT_THAT(text, HasSubstr(line));
  }
  EXPECT_THAT(text, HasSubstr("# TYPE dcfs_start_time_seconds gauge\n"));
  EXPECT_THAT(text, HasSubstr(absl::StrCat("# TYPE ", kSpinups, " counter\n")));
}

TEST(StatsTest, PrometheusWithoutDisksHasTheRequestsAlone) {
  std::string text =
      StatsPrometheus("/mnt", StatsOf(ReportWithoutDisks(), kStart + kUptime));
  EXPECT_THAT(text,
              HasSubstr("dcfs_metadata_requests_total{mountpoint=\"/mnt\"} 2"));
  EXPECT_THAT(text, Not(HasSubstr("disk")));
}

TEST(StatsTest, IsACommandOfThePlainProgram) {
  std::vector<std::string> stats = {"stats", "/mnt"};
  EXPECT_TRUE(IsStatsCommand("dcfs", stats));
  EXPECT_FALSE(IsStatsCommand("mount.dcfs", stats));
  EXPECT_FALSE(IsStatsCommand("dcfs", {}));
  EXPECT_FALSE(IsStatsCommand("dcfs", std::vector<std::string>{"--help"}));
}

TEST(StatsTest, TakesOneMountPointAndAFormat) {
  absl::StatusOr<StatsArgs> args =
      ParseStatsArgs(std::vector<std::string>{"/mnt"});
  ASSERT_THAT(args, absl_testing::IsOk());
  EXPECT_EQ(args->mountpoint, "/mnt");
  EXPECT_FALSE(args->prometheus);
  args =
      ParseStatsArgs(std::vector<std::string>{"--format=prometheus", "/mnt"});
  ASSERT_THAT(args, absl_testing::IsOk());
  EXPECT_EQ(args->mountpoint, "/mnt");
  EXPECT_TRUE(args->prometheus);
}

TEST(StatsTest, RefusesAnotherUse) {
  for (const std::vector<std::string> &words :
       std::vector<std::vector<std::string>>{{},
                                             {"--format=prometheus"},
                                             {"/mnt", "/other"},
                                             {"/mnt", "--format=json"},
                                             {"/mnt", "--verbose"},
                                             {""}}) {
    EXPECT_THAT(ParseStatsArgs(words),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
}

TEST(StatsTest, TheCommandFailsWithoutItsMount) {
  // A directory that dcfs does not serve, one that is not there, and no words.
  for (const std::vector<std::string> &words :
       std::vector<std::vector<std::string>>{
           {testing::TempDir()}, {testing::TempDir() + "/none"}, {}}) {
    EXPECT_EQ(StatsMain(words), 1);
  }
}

}  // namespace
}  // namespace dcfs
