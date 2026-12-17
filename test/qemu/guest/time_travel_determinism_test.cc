// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The workload of the determinism check of `time-travel=ext` (row F1540, step
// 7b): a timer pending and a run of disk requests of each kind, each logged
// with the guest's clock at its completion as a `TT-LOG` line. A guest whose
// clock is a function of its inputs logs the same lines every boot. This
// guest cannot know that: uml_runner boots the target twice
// (--boots=2) and fails it unless the TT-LOG lines of the boots are
// byte-identical. Here the log is only checked for what one boot can show:
// it is not empty, and each request took at least its latency.
#include <cstddef>
#include <cstdint>
#include <future>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/time_travel_disk.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

constexpr std::int64_t kNsPerSecond = 1'000'000'000;
constexpr std::int64_t kTimerSeconds = 10;
constexpr int kRounds = 8;
// A round is a write, a read and a flush; the log ends with the timer's line.
constexpr std::size_t kRequestsPerRound = 3;

// Whether the target was built for time travel (qemu_cc_test's time_travel
// passes `--time-travel`): then a guest without a disk is a failure.
bool built_for_time_travel = false;

// The TT-LOG lines: each request's completion on the guest clock, relative to
// `start`, and what it took.
class CompletionLog {
 public:
  explicit CompletionLog(std::int64_t start) : start_(start) {}

  void Add(std::string_view kind, std::uint64_t offset, std::int64_t took,
           std::uint64_t latency) {
    absl::StatusOr<std::int64_t> now = GuestNanoseconds();
    EXPECT_THAT(now, IsOk());
    EXPECT_GE(took, static_cast<std::int64_t>(latency)) << kind;
    lines_.push_back(
        absl::StrFormat("TT-LOG %s offset=%d done_ns=%d took_ns=%d", kind,
                        offset, now.ok() ? *now - start_ : 0, took));
  }

  void AddTimerEnd() {
    absl::StatusOr<std::int64_t> now = GuestNanoseconds();
    EXPECT_THAT(now, IsOk());
    lines_.push_back(
        absl::StrCat("TT-LOG timer_end_ns=", now.ok() ? *now - start_ : 0));
  }

  const std::vector<std::string> &lines() const { return lines_; }

 private:
  std::int64_t start_;
  std::vector<std::string> lines_;
};

TEST(TimeTravelDeterminismTest, DiskRequestsLogTheirCompletionTimes) {
  if (!built_for_time_travel) GTEST_SKIP() << "not a time-travel target";
  ASSERT_OK_AND_ASSIGN(DiskLatencies latencies, ReadDiskLatencies());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DirectDisk> disk, DirectDisk::Open());
  ASSERT_OK_AND_ASSIGN(std::int64_t start, GuestNanoseconds());
  std::future<absl::Status> timer = std::async(
      std::launch::async, SleepNanoseconds, kTimerSeconds * kNsPerSecond);

  CompletionLog log(start);
  for (int round = 0; round < kRounds; ++round) {
    std::uint64_t offset = static_cast<std::uint64_t>(round) * kRequestBytes;
    ASSERT_OK_AND_ASSIGN(std::int64_t wrote, disk->Write(offset));
    log.Add("write", offset, wrote, latencies.write_ns);
    ASSERT_OK_AND_ASSIGN(std::int64_t read, disk->Read(offset));
    log.Add("read", offset, read, latencies.read_ns);
    ASSERT_OK_AND_ASSIGN(std::int64_t flushed, disk->Flush());
    log.Add("flush", offset, flushed, latencies.flush_ns);
  }
  EXPECT_THAT(timer.get(), IsOk());
  log.AddTimerEnd();

  EXPECT_EQ(log.lines().size(),
            (static_cast<std::size_t>(kRounds) * kRequestsPerRound) + 1);
  for (const std::string &line : log.lines()) absl::PrintF("%s\n", line);
}

}  // namespace
}  // namespace dcfs

int main(int argc, char **argv) {
  ::testing::InitGoogleTest(&argc, argv);
  for (int index = 1; index < argc; ++index) {
    if (std::string_view(argv[index]) == "--time-travel") {
      dcfs::built_for_time_travel = true;
    }
  }
  return RUN_ALL_TESTS();
}
