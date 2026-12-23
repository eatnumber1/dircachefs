// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The console reporter of dcfs_bench, which also notes each benchmark that
// skipped itself with an error (benchmark::State::SkipWithError). The library
// reports such a run on the console and still returns normally, so without
// this nothing sees it: main returns non-zero if there was one.
#ifndef DCFS_BENCH_ERROR_REPORTER_H_
#define DCFS_BENCH_ERROR_REPORTER_H_

#include <benchmark/benchmark.h>

#include <cstdint>
#include <string>
#include <vector>

namespace dcfs {

class ErrorNotingReporter : public benchmark::ConsoleReporter {
 public:
  // Tabular, without colour: the guests' logs carry no escape codes (the
  // library's own display asks the terminal and --benchmark_color).
  ErrorNotingReporter() : benchmark::ConsoleReporter(OO_Tabular) {}

  void ReportRuns(const std::vector<Run> &runs) override;

  // "<benchmark name>: <message>" for every run that skipped with an error,
  // in the order they ran.
  const std::vector<std::string> &errors() const { return errors_; }

 private:
  std::vector<std::string> errors_;
};

// Whether `rss`, a daemon's resident set (BenchRssBytes), is no figure: then
// the benchmark `state` is skipped with an error that says so, and the caller
// returns.
bool BenchSkipWithoutRss(benchmark::State &state, uint64_t rss);

// Sets how often `b` runs: once in a smoke run, else `full` times, or as often
// as google/benchmark chooses when `full` is 0.
void SetBenchIterations(benchmark::Benchmark *b, bool smoke, int full);

// Says each of `errors` on standard error as a failed benchmark; the exit
// status of the run: 1 if there was one, else 0.
int ReportBenchErrors(const std::vector<std::string> &errors);

}  // namespace dcfs

#endif  // DCFS_BENCH_ERROR_REPORTER_H_
