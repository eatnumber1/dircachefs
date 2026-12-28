// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// `dcfs stats`: the numbers that it answers with and the words that it takes
// are proved, for any; that the command fails if it cannot ask or print is
// (tools/parser_proof/proof_only/harness_stats_command.cc). The two texts have
// tests, each against one written out: what they claim is how a report looks,
// and crux-llvm runs neither the formatting of absl nor its time zones, which
// make them.
#include "dcfs/stats.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/proof/proved_test.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/spinup_estimate.h"
#include "dcfs/spinup_monitor.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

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

// Every number of the report, for each spin-down time, whatever they are.
PROVED_TEST(StatsTest, TheAnswerIsTheReport) {
  uint32_t since = Any32("since");
  uint32_t now = Any32("now");
  uint32_t spindown = Any32("spin-down time");
  uint32_t spinups_without = Any32("without's spin-ups");
  uint32_t spinups_with = Any32("with's spin-ups");
  uint32_t asleep_without = Any32("without's sleep");
  uint32_t asleep_with = Any32("with's sleep");
  uint32_t left_out = Any32("left out");
  SpinupMonitor::Report report = {
      .since = absl::FromUnixSeconds(since),
      .metadata_requests = static_cast<int64_t>(Any64("requests")),
      .from_cache = static_cast<int64_t>(Any64("from the cache")),
      .spinups = std::nullopt};
  bool sees_disks = Either("sees disks");
  SOMETIMES(sees_disks);
  SOMETIMES(!sees_disks);
  if (sees_disks) {
    SpinupEstimate::Rows &rows = report.spinups.emplace();
    // Each row has other numbers than the others.
    for (uint32_t i = 0; i < rows.size(); ++i) {
      rows[i] = {
          .spindown = absl::Seconds(int64_t{spindown} + i),
          .without_dcfs = {.spinups = int64_t{spinups_without} + i,
                           .asleep =
                               absl::Seconds(int64_t{asleep_without} + i)},
          .with_dcfs = {.spinups = int64_t{spinups_with} + i,
                        .asleep = absl::Seconds(int64_t{asleep_with} + i)},
          .left_out = int64_t{left_out} + i};
    }
  }
  Stats stats = StatsOf(report, absl::FromUnixSeconds(now));
  EXPECT_EQ(stats.started_unix_seconds, int64_t{since});
  EXPECT_EQ(stats.answered_unix_seconds, int64_t{now});
  EXPECT_EQ(stats.metadata_requests, report.metadata_requests);
  EXPECT_EQ(stats.metadata_requests_from_cache, report.from_cache);
  EXPECT_EQ(stats.sees_disks, sees_disks ? 1 : 0);
  if (!sees_disks) return;
  for (uint32_t i = 0; i < stats.spindowns.size(); ++i) {
    const Stats::Spindown &row = stats.spindowns[i];
    EXPECT_EQ(row.spindown_seconds, int64_t{spindown} + i);
    EXPECT_EQ(row.spinups_without_dcfs, int64_t{spinups_without} + i);
    EXPECT_EQ(row.spinups_with_dcfs, int64_t{spinups_with} + i);
    EXPECT_EQ(row.seconds_asleep_without_dcfs, int64_t{asleep_without} + i);
    EXPECT_EQ(row.seconds_asleep_with_dcfs, int64_t{asleep_with} + i);
    EXPECT_EQ(row.left_out, int64_t{left_out} + i);
  }
}

// `text`, with any byte in place of the one at `at`.
struct Changed {
  std::string text;
  bool same = false;
};
Changed AnyByteIn(std::string_view text, size_t at,
                  const void *absl_nonnull name) {
  constexpr uint32_t kMostByte = 0x7f;
  // The bits that differ: none in some of the native runs too.
  uint32_t other = Any32UpTo(name, kMostByte);
  auto byte = static_cast<char>(static_cast<unsigned char>(text[at]) ^ other);
  Changed changed = {.text = std::string(text), .same = other == 0};
  changed.text[at] = byte;
  return changed;
}

PROVED_TEST(StatsTest, IsACommandOfThePlainProgramAlone) {
  Changed name = AnyByteIn("dcfs", 0, "name");
  std::array<std::string, 2> words = {};
  Changed first = AnyByteIn("stats", 0, "first word");
  words[0] = first.text;
  words[1] = "stats";
  EXPECT_EQ(IsStatsCommand(name.text, words), name.same && first.same);
  SOMETIMES(IsStatsCommand(name.text, words));
  SOMETIMES(!IsStatsCommand(name.text, words));
  EXPECT_TRUE(!IsStatsCommand("mount.dcfs", words));
  EXPECT_TRUE(!IsStatsCommand(name.text, {}));
}

// A word after `dcfs stats`, and what it is there.
struct Word {
  std::string text;
  bool is_mountpoint = false;
  bool is_format = false;
};

// `words` are taken if one alone is a mount point and each other the format.
template <size_t kCount>
void AreReadAsTold(const std::array<Word, kCount> &words) {
  std::array<std::string, kCount> texts = {};
  const Word *mountpoint = nullptr;
  bool taken = true;
  bool prometheus = false;
  for (size_t i = 0; i < kCount; ++i) {
    texts[i] = words[i].text;
    if (words[i].is_mountpoint) {
      taken &= mountpoint == nullptr;
      mountpoint = &words[i];
    } else {
      taken &= words[i].is_format;
      prometheus |= words[i].is_format;
    }
  }
  taken &= mountpoint != nullptr;
  absl::StatusOr<StatsArgs> args = ParseStatsArgs(texts);
  EXPECT_EQ(args.ok(), taken);
  if (!args.ok()) {
    EXPECT_TRUE(absl::IsInvalidArgument(args.status()));
    return;
  }
  EXPECT_TRUE(mountpoint != nullptr && args->mountpoint == mountpoint->text);
  EXPECT_EQ(args->prometheus, prometheus);
  SOMETIMES(args.ok());
}

// With another letter in it the format is none. (With any letter in all the
// words below, one of which may then be the '=' that a word is split at, crux
// came to no end.)
PROVED_TEST(StatsTest, TakesNoOtherFormat) {
  constexpr std::string_view kFormat = "--format=prometheus";
  constexpr size_t kLetter = 9;  // chosen: the first after the '='
  Changed format = AnyByteIn(kFormat, kLetter, "format");
  AreReadAsTold(
      std::array<Word, 2>{Word{.text = "/m", .is_mountpoint = true},
                          Word{.text = format.text, .is_format = format.same}});
}

// None, one or two of these words.
PROVED_TEST(StatsTest, TakesOneMountPointAndTheFormatAlone) {
  auto words = std::to_array<Word>({
      {.text = "/m", .is_mountpoint = true},
      {.text = "a=prometheus", .is_mountpoint = true},
      {.text = "--format=prometheus", .is_format = true},
      {.text = "--format"},
      {.text = "--verbose=prometheus"},
      {.text = "-"},
      {.text = ""},
  });
  AreReadAsTold(std::array<Word, 0>{});
  for (const Word &first : words) {
    AreReadAsTold(std::array<Word, 1>{first});
    for (const Word &second : words) {
      AreReadAsTold(std::array<Word, 2>{first, second});
    }
  }
}

}  // namespace
}  // namespace dcfs
