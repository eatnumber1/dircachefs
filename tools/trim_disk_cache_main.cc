// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// trim_disk_cache DIR MAX_BYTES
// trim_disk_cache --older-than=EPOCH DIR
//
// Trims the Bazel disk cache DIR to at most MAX_BYTES on disk, keeping the
// lightest actions, or to what was used since EPOCH (seconds from the epoch;
// tools/trim_disk_cache.h). Exit status 1 is a trim that failed (the cache
// must not be saved), 2 a usage error.
#include <cstdint>
#include <string_view>

#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "tools/trim_disk_cache.h"

namespace {

constexpr int kFailed = 1;
constexpr int kUsage = 2;
// The arguments of a run, the program's own name counting.
constexpr int kArguments = 3;
constexpr std::string_view kOlderThan = "--older-than=";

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
  if (argc == kArguments && absl::StartsWith(argv[1], kOlderThan)) {
    int64_t epoch = 0;
    std::string_view number =
        std::string_view(argv[1]).substr(kOlderThan.size());
    if (argv[2][0] == '\0' || !absl::SimpleAtoi(number, &epoch) || epoch < 0) {
      absl::FPrintF(stderr, "usage: trim_disk_cache --older-than=EPOCH DIR\n");
      return kUsage;
    }
    absl::StatusOr<dcfs::TrimDiskCacheReport> report =
        dcfs::TrimDiskCacheOlderThan(argv[2], epoch);
    if (!report.ok()) {
      absl::FPrintF(stderr, "trim_disk_cache: %s\n",
                    report.status().ToString());
      return kFailed;
    }
    Print(*report, absl::StrCat("used since ", epoch));
    return 0;
  }
  int64_t max_bytes = 0;
  if (argc != kArguments || argv[1][0] == '\0' ||
      !absl::SimpleAtoi(argv[2], &max_bytes) || max_bytes < 0) {
    absl::FPrintF(stderr, "usage: trim_disk_cache DIR MAX_BYTES\n");
    return kUsage;
  }
  absl::StatusOr<dcfs::TrimDiskCacheReport> report =
      dcfs::TrimDiskCache(argv[1], max_bytes);
  if (!report.ok()) {
    absl::FPrintF(stderr, "trim_disk_cache: %s\n", report.status().ToString());
    return kFailed;
  }
  Print(*report, absl::StrCat("limit ", max_bytes));
  return 0;
}
