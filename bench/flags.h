// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The flags of dcfs_bench itself (--dcfs=, --src=, --entries=, ...), which
// main takes out of the command line (TakeBenchFlag) before google/benchmark
// sees it.
#ifndef DCFS_BENCH_FLAGS_H_
#define DCFS_BENCH_FLAGS_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"

namespace dcfs {

// chosen: the sizes of a full run (the guests' smoke runs pass smaller ones).
inline constexpr uint64_t kDefaultEntries = 100000;
inline constexpr uint64_t kDefaultSlowEntries = 2000;
inline constexpr uint64_t kDefaultBig = 10000;
inline constexpr uint64_t kDefaultDirty = 10000;

// The run's settings.
struct BenchConfig {
  std::string dcfs = "/bin/dcfs";
  std::string src = "/src";
  std::string slow_src;
  std::string mnt_dir = "/mnt";
  std::string cache_dir = "/cache";
  uint64_t entries = kDefaultEntries;
  uint64_t slow_entries = kDefaultSlowEntries;
  uint64_t big = kDefaultBig;
  uint64_t dirty = kDefaultDirty;
  bool smoke = false;
  // Extra flags for the daemons SetupBench starts (--dcfs_flags=--v=2,...).
  std::vector<std::string> dcfs_flags;
};

// The exit status of a number that is not one.
inline constexpr int kBenchUsageStatus = 2;

// Reads `text` as a decimal number into `*value`; says what `what` was and
// what it held, on standard error, when it is not one.
template <typename T>
bool ReadNumber(std::string_view what, std::string_view text, T *value) {
  if (absl::SimpleAtoi(text, value)) return true;
  absl::FPrintF(stderr, "dcfs_bench: %s is %s, not a number that fits\n", what,
                text);
  return false;
}

// What TakeBenchFlag did with one argument.
enum class BenchFlag { kNotOurs, kTaken, kBad };

// Reads `arg` into `config` if it is a flag of dcfs_bench itself (--name=value,
// or --name alone for --smoke); a number that is not one is said on standard
// error and kBad. What is not ours is for google/benchmark.
BenchFlag TakeBenchFlag(BenchConfig &config, std::string_view arg);

}  // namespace dcfs

#endif  // DCFS_BENCH_FLAGS_H_
