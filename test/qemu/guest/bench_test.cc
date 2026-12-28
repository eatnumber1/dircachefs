// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs the benchmarks (//bench:dcfs_bench) over a fast backing filesystem, on
// vdb, and a slow one, on vdc behind a device-mapper target that delays every
// read and write. The verdict is only that every benchmark ran: a guest's
// timing is too noisy to pass or fail on. --run=NAME says which (kRuns).
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/span_of.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::IsEmpty;
using ::testing::Not;

constexpr std::string_view kBench = "/test/data/dcfs_bench";
constexpr std::string_view kSlow = "/slow";
constexpr std::string_view kCache = "/cache";
// Where dcfs_bench has its daemons' output (bench/process.cc).
constexpr std::string_view kLog = "/tmp/dcfs-bench.log";
// chosen: the delay of each read and write of the slow device, in ms.
constexpr std::string_view kSlowMs = "5";

struct Run {
  std::string_view name;
  std::vector<std::string> flags;
  // Whether the daemons log their requests, to be counted by operation.
  bool counts_requests = false;
};

const std::vector<Run> &Runs() {
  static const absl::NoDestructor<std::vector<Run>> kRuns({
      // Every benchmark, for one iteration on small trees.
      {.name = "smoke",
       .flags = {"--smoke", "--entries=2000", "--slow_entries=500",
                 "--big=1000", "--dirty=200"}},
      // Large trees, and google/benchmark's own iteration counts.
      {.name = "full",
       .flags = {"--entries=100000", "--slow_entries=3000", "--big=10000",
                 "--dirty=10000"}},
      // The listing of one directory of 10000 entries, the kernel's caches
      // dropped before each.
      {.name = "readdir",
       .flags = {"--entries=10000", "--slow_entries=500", "--big=10000",
                 "--dirty=200", "--benchmark_filter=Readdir/(backing|dcfs)/"}},
      // Writes, with the daemons' request log on.
      {.name = "write",
       .flags = {"--entries=100", "--slow_entries=50", "--big=50", "--dirty=10",
                 "--dcfs_flags=--v=2,--stderrthreshold=0",
                 "--benchmark_min_time=100x",
                 "--benchmark_filter=^(Setid)?Write/(backing|dcfs)$"},
       .counts_requests = true},
  });
  return *kRuns;
}

constinit std::string_view run_name;

using CountByOperation = absl::btree_map<std::string, int64_t>;

// The requests in the daemons' log whose line has `what` after the operation
// and its arguments, as in "fuse_dispatch.cc:N] Getattr(ino=1) -> OK".
CountByOperation Requests(std::string_view log, std::string_view what) {
  CountByOperation counts;
  for (std::string_view line : absl::StrSplit(log, '\n')) {
    std::pair<std::string_view, std::string_view> logged =
        absl::StrSplit(line, absl::MaxSplits("] ", 1));
    if (!absl::StrContains(logged.first, "fuse_dispatch.cc:")) continue;
    std::pair<std::string_view, std::string_view> request =
        absl::StrSplit(logged.second, absl::MaxSplits('(', 1));
    if (absl::StrContains(request.second, what)) {
      ++counts[std::string(request.first)];
    }
  }
  return counts;
}

void Print(std::string_view title, const CountByOperation &counts) {
  absl::PrintF("--- %s ---\n", title);
  for (const auto &[operation, count] : counts) {
    absl::PrintF("%7d %s\n", count, operation);
  }
}

TEST(BenchTest, EveryBenchmarkRuns) {
  auto run = std::ranges::find(Runs(), run_name, &Run::name);
  ASSERT_NE(run, Runs().end()) << "no run is named '" << run_name << "'";
  std::string source = absl::StrCat(TestTmp(), "/src");
  ASSERT_THAT(Mkdir(source), IsOk());
  ASSERT_THAT(MakeDirectory(kSlow), IsOk());

  std::string bench(kBench);
  ASSERT_OK_AND_ASSIGN(
      ProgramRun delay,
      RunProgram(kBench,
                 std::vector<std::string>{bench, "dm-delay", "slow", "/dev/vdc",
                                          std::string(kSlowMs)},
                 Capture::kStdout));
  ASSERT_EQ(delay.wait_status, 0) << DescribeWaitStatus(delay.wait_status);
  std::string slow_device(absl::StripAsciiWhitespace(delay.output));
  ASSERT_THAT(BackingMount(slow_device.c_str(), kSlow, "ext4", 0, nullptr),
              IsOk());

  std::vector<std::string> command = {
      bench, absl::StrCat("--dcfs=", kDcfsBinary),
      absl::StrCat("--src=", source), absl::StrCat("--slow_src=", kSlow),
      absl::StrCat("--cache_dir=", kCache)};
  command.insert(command.end(), run->flags.begin(), run->flags.end());
  absl::Status ran = RunCommand(command);
  ASSERT_OK_AND_ASSIGN(std::string log, ReadFileToString(kLog));
  EXPECT_THAT(ran, IsOk()) << "the daemons' log:\n" << log;

  if (run->counts_requests) {
    CountByOperation served = Requests(log, ") -> ");
    EXPECT_THAT(served, Not(IsEmpty()));
    Print("requests served, by operation", served);
    Print("of those, requests that reached the backing filesystem",
          Requests(log, ") reached the "));
  }
  EXPECT_THAT(BackingUmount2(kSlow, 0), IsOk());
}

}  // namespace
}  // namespace dcfs

int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  ::testing::InitGoogleTest(&argc, argv);
  for (std::string_view argument :
       dcfs::SpanOf(argv, static_cast<size_t>(argc)).subspan(1)) {
    if (absl::ConsumePrefix(&argument, "--run=")) dcfs::run_name = argument;
  }
  return RUN_ALL_TESTS();
}
