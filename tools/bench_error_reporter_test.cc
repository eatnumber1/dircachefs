// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// bench/error_reporter.h notes a benchmark that skipped with an error, and
// only that one.
#include <benchmark/benchmark.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "bench/error_reporter.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

void Passes(benchmark::State &state) {
  for (auto _ : state) benchmark::DoNotOptimize(state.iterations());
}

void Fails(benchmark::State &state) {
  for (auto _ : state) {
    state.SkipWithError("the operation failed");
    return;
  }
}

void Skips(benchmark::State &state) {
  for (auto _ : state) {
    state.SkipWithMessage("not run here");
    return;
  }
}

// chosen: a resident set above none.
constexpr uint64_t kSomeBytes = 4096;

// BM_Memory's skip when the daemon has no resident set (bench/process.h).
void WithoutRss(benchmark::State &state) {
  for (auto _ : state) {
    if (BenchSkipWithoutRss(state, 0)) return;
  }
}

void WithRss(benchmark::State &state) {
  for (auto _ : state) {
    if (BenchSkipWithoutRss(state, kSomeBytes)) return;
  }
}

// The benchmark library has one registry for the process.
void RegisterAll() {
  static bool registered = [] {
    benchmark::RegisterBenchmark("Passes", Passes)->Iterations(1);
    benchmark::RegisterBenchmark("Fails", Fails)->Iterations(1);
    benchmark::RegisterBenchmark("Skips", Skips)->Iterations(1);
    benchmark::RegisterBenchmark("WithoutRss", WithoutRss)->Iterations(1);
    benchmark::RegisterBenchmark("WithRss", WithRss)->Iterations(1);
    return true;
  }();
  (void)registered;
}

std::vector<std::string> ErrorsOf(std::string_view filter) {
  RegisterAll();
  ErrorNotingReporter reporter;
  benchmark::RunSpecifiedBenchmarks(&reporter, std::string(filter));
  return reporter.errors();
}

TEST(ErrorNotingReporterTest, ABenchmarkThatPassesNotesNothing) {
  EXPECT_THAT(ErrorsOf("^Passes/"), IsEmpty());
}

TEST(ErrorNotingReporterTest, ASkipWithAMessageIsNoError) {
  EXPECT_THAT(ErrorsOf("^Skips/"), IsEmpty());
}

TEST(ErrorNotingReporterTest, ASkipWithAnErrorNamesTheBenchmarkAndMessage) {
  EXPECT_THAT(ErrorsOf("^(Passes|Fails)/"),
              ElementsAre("Fails/iterations:1: the operation failed"));
}

TEST(ErrorNotingReporterTest, NoResidentSetSkipsWithAnErrorThatSaysSo) {
  EXPECT_THAT(ErrorsOf("^WithoutRss/"),
              ElementsAre("WithoutRss/iterations:1: no resident set for the "
                          "daemon (VmRSS)"));
  EXPECT_THAT(ErrorsOf("^WithRss/"), IsEmpty());
}

// The names of the runs that `filter` matches; the library ends a name with
// "/iterations:N" when their number was set.
class NameNotingReporter : public benchmark::ConsoleReporter {
 public:
  void ReportRuns(const std::vector<Run> &runs) override {
    for (const Run &run : runs) names_.push_back(run.benchmark_name());
  }
  const std::vector<std::string> &names() const { return names_; }

 private:
  std::vector<std::string> names_;
};

TEST(SetBenchIterationsTest, ASmokeRunIsOneAFullRunIsAsSaidOrTheLibrarys) {
  // chosen: a number of iterations that is neither 1 nor the library's.
  constexpr int kFull = 3;
  // chosen: short, so that the library's own choice ends at once.
  constexpr double kMinSeconds = 0.001;
  SetBenchIterations(benchmark::RegisterBenchmark("SmokeOf3", Passes), true,
                     kFull);
  SetBenchIterations(benchmark::RegisterBenchmark("SmokeOf0", Passes), true, 0);
  SetBenchIterations(benchmark::RegisterBenchmark("FullOf3", Passes), false,
                     kFull);
  SetBenchIterations(
      benchmark::RegisterBenchmark("FullOf0", Passes)->MinTime(kMinSeconds),
      false, 0);
  NameNotingReporter reporter;
  benchmark::RunSpecifiedBenchmarks(&reporter, "^(Smoke|Full)Of");
  EXPECT_THAT(reporter.names(),
              ElementsAre("SmokeOf3/iterations:1", "SmokeOf0/iterations:1",
                          "FullOf3/iterations:3",
                          testing::Not(testing::HasSubstr("iterations"))));
}

TEST(ErrorNotingReporterTest, ARunThatMatchesNothingNotesNothing) {
  EXPECT_THAT(ErrorsOf("^NoSuchBenchmark/"), IsEmpty());
}

}  // namespace
}  // namespace dcfs
