// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bench/error_reporter.h"

#include <benchmark/benchmark.h>

#include <cstdint>
#include <string>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"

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

bool BenchSkipWithoutRss(benchmark::State &state, uint64_t rss) {
  if (rss != 0) return false;
  state.SkipWithError("no resident set for the daemon (VmRSS)");
  return true;
}

void SetBenchIterations(benchmark::Benchmark *b, bool smoke, int full) {
  if (smoke) {
    b->Iterations(1);
  } else if (full != 0) {
    b->Iterations(full);
  }
}

int ReportBenchErrors(const std::vector<std::string> &errors) {
  for (const std::string &error : errors) {
    absl::FPrintF(stderr, "dcfs_bench: benchmark failed: %s\n", error);
  }
  return errors.empty() ? 0 : 1;
}

}  // namespace dcfs
