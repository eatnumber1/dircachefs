// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// trim_disk_cache DIR MAX_BYTES
//
// Trims the Bazel disk cache DIR to at most MAX_BYTES on disk, keeping the
// lightest actions (tools/trim_disk_cache.h). Exit status 1 is a trim that
// failed (the cache must not be saved), 2 a usage error.
#include <cstdint>

#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "tools/trim_disk_cache.h"

namespace {

constexpr int kFailed = 1;
constexpr int kUsage = 2;
// The arguments of a run, the program's own name counting.
constexpr int kArguments = 3;

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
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
  absl::FPrintF(stderr,
                "trim_disk_cache: kept %d bytes on disk (limit %d) in %d "
                "actions; removed %d actions, %d files\n",
                report->kept_bytes, max_bytes, report->kept_actions,
                report->removed_actions, report->removed_files);
  return 0;
}
