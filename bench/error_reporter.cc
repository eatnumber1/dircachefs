// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bench/error_reporter.h"

#include <benchmark/benchmark.h>

#include <vector>

#include "absl/strings/str_cat.h"

namespace dcfs {

void ErrorNotingReporter::ReportRuns(const std::vector<Run> &runs) {
  for (const Run &run : runs) {
    if (run.skipped == benchmark::internal::SkippedWithError) {
      errors_.push_back(
          absl::StrCat(run.benchmark_name(), ": ", run.skip_message));
    }
  }
  benchmark::ConsoleReporter::ReportRuns(runs);
}

}  // namespace dcfs
