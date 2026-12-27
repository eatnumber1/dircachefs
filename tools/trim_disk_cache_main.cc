// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// trim_disk_cache [--test-results] [--used-since=EPOCH] DIR MAX_BYTES
// trim_disk_cache --older-than=EPOCH DIR
//
// Trims the Bazel disk cache DIR to at most MAX_BYTES on disk, keeping what was
// used since EPOCH (seconds from the epoch) before the rest and the lightest
// actions of each (with --test-results, the results of tests and nothing
// else), or to what was used since EPOCH alone
// (tools/trim_disk_cache.h). Exit status 1 is a trim that failed (the cache
// must not be saved), 2 a usage error.
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/strip.h"
#include "bedrock/span_of.h"
#include "tools/trim_disk_cache.h"

namespace {

constexpr int kFailed = 1;
constexpr int kUsage = 2;
// The arguments of a run, the program's own name counting.
constexpr int kArguments = 3;
constexpr std::string_view kOlderThan = "--older-than=";
constexpr std::string_view kUsedSince = "--used-since=";
constexpr std::string_view kTestResults = "--test-results";

// The seconds from the epoch that `argument` gives for `flag`, if it does.
bool ParseEpoch(std::string_view argument, std::string_view flag,
                int64_t &epoch) {
  return absl::ConsumePrefix(&argument, flag) &&
         absl::SimpleAtoi(argument, &epoch) && epoch >= 0;
}

void Print(const dcfs::TrimDiskCacheReport &report, std::string_view limit) {
  absl::FPrintF(stderr,
                "trim_disk_cache: kept %d bytes on disk (%s) in %d "
                "actions; removed %d actions, %d files\n",
                report.kept_bytes, limit, report.kept_actions,
                report.removed_actions, report.removed_files);
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> arguments(argv_span.begin(), argv_span.end());
  if (argc == kArguments && absl::StartsWith(arguments[1], kOlderThan)) {
    int64_t epoch = 0;
    if (arguments[2].empty() || !ParseEpoch(arguments[1], kOlderThan, epoch)) {
      absl::FPrintF(stderr, "usage: trim_disk_cache --older-than=EPOCH DIR\n");
      return kUsage;
    }
    absl::StatusOr<dcfs::TrimDiskCacheReport> report =
        dcfs::TrimDiskCacheOlderThan(arguments[2], epoch);
    if (!report.ok()) {
      absl::FPrintF(stderr, "trim_disk_cache: %s\n",
                    report.status().ToString());
      return kFailed;
    }
    Print(*report, absl::StrCat("used since ", epoch));
    return 0;
  }
  dcfs::TrimDiskCacheKeeps keeps = dcfs::TrimDiskCacheKeeps::kAll;
  if (arguments.size() > 1 && arguments[1] == kTestResults) {
    keeps = dcfs::TrimDiskCacheKeeps::kTestResults;
    arguments.erase(arguments.begin());
  }
  int64_t used_since = 0;
  bool usable = true;
  if (arguments.size() == kArguments + 1) {
    usable = ParseEpoch(arguments[1], kUsedSince, used_since);
    arguments.erase(arguments.begin());
  }
  int64_t max_bytes = 0;
  if (!usable || arguments.size() != kArguments || arguments[1].empty() ||
      !absl::SimpleAtoi(arguments[2], &max_bytes) || max_bytes < 0) {
    absl::FPrintF(
        stderr,
        "usage: trim_disk_cache [--test-results] [--used-since=EPOCH] DIR "
        "MAX_BYTES\n");
    return kUsage;
  }
  absl::StatusOr<dcfs::TrimDiskCacheReport> report =
      dcfs::TrimDiskCache(arguments[1], max_bytes, used_since, keeps);
  if (!report.ok()) {
    absl::FPrintF(stderr, "trim_disk_cache: %s\n", report.status().ToString());
    return kFailed;
  }
  Print(*report, absl::StrCat("limit ", max_bytes));
  return 0;
}
