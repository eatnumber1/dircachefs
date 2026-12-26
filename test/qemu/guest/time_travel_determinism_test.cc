// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The workload of the determinism check of `time-travel=ext` (row F1540, step
// 7b): a timer pending and a run of disk requests of each kind on two disks
// (vdb and vdc), then one request on each at once, each logged
// with the guest's clock at its completion as a `TT-LOG` line. A guest whose
// clock is a function of its inputs logs the same lines every boot. This
// guest cannot know that: uml_runner boots the target twice
// (--boots=2) and fails it unless the TT-LOG lines of the boots are
// byte-identical. Here the log is only checked for what one boot can show:
// it is not empty, and each request took at least its latency.
#include <cstddef>
#include <cstdint>
#include <functional>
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
#include "bedrock/span_of.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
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

// One request made on its own thread: its status, what it took and the guest
// clock when it was done.
struct TogetherResult {
  absl::Status status;
  std::int64_t took = 0;
  std::int64_t done = 0;
};

// A write (or a read of offset 0) of `disk`, for a thread.
TogetherResult RunTogether(DirectDisk &disk, bool write) {
  absl::StatusOr<std::int64_t> took = write ? disk.Write(0) : disk.Read(0);
  absl::StatusOr<std::int64_t> now = GuestNanoseconds();
  TogetherResult result;
  result.status = took.ok() ? now.status() : took.status();
  result.took = took.ok() ? *took : 0;
  result.done = now.ok() ? *now : 0;
  return result;
}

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

  void AddTogether(std::string_view kind, const TogetherResult &result,
                   std::int64_t start, std::uint64_t latency) {
    EXPECT_THAT(result.status, IsOk());
    EXPECT_GE(result.took, static_cast<std::int64_t>(latency)) << kind;
    lines_.push_back(absl::StrFormat("TT-LOG together %s done_ns=%d took_ns=%d",
                                     kind, result.done - start, result.took));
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
  // vda is the test's directory, mounted by guest/init and left alone.
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DirectDisk> disk,
                       DirectDisk::Open("/dev/vdb"));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DirectDisk> second,
                       DirectDisk::Open("/dev/vdc"));
  ASSERT_OK_AND_ASSIGN(std::int64_t start, GuestNanoseconds());
  std::future<absl::Status> timer = std::async(
      std::launch::async, SleepNanoseconds, kTimerSeconds * kNsPerSecond);

  CompletionLog log(start);
  for (int round = 0; round < kRounds; ++round) {
    std::uint64_t offset = static_cast<std::uint64_t>(round) * kRequestBytes;
    ASSERT_OK_AND_ASSIGN(std::int64_t wrote, disk->Write(offset));
    log.Add("write vdb", offset, wrote, latencies.write_ns);
    ASSERT_OK_AND_ASSIGN(std::int64_t read, second->Read(offset));
    log.Add("read vdc", offset, read, latencies.read_ns);
    ASSERT_OK_AND_ASSIGN(std::int64_t flushed, disk->Flush());
    log.Add("flush vdb", offset, flushed, latencies.flush_ns);
  }
  // A request on each disk at once: their completions interleave on the one
  // calendar, and when each is done must not depend on the boot.
  std::future<TogetherResult> together_write =
      std::async(std::launch::async, RunTogether, std::ref(*disk), true);
  std::future<TogetherResult> together_read =
      std::async(std::launch::async, RunTogether, std::ref(*second), false);
  log.AddTogether("write vdb", together_write.get(), start, latencies.write_ns);
  log.AddTogether("read vdc", together_read.get(), start, latencies.read_ns);
  EXPECT_THAT(timer.get(), IsOk());
  log.AddTimerEnd();

  // The rounds, the two requests made at once, and the timer.
  EXPECT_EQ(log.lines().size(),
            (static_cast<std::size_t>(kRounds) * kRequestsPerRound) + 2 + 1);
  for (const std::string &line : log.lines()) absl::PrintF("%s\n", line);
}

}  // namespace
}  // namespace dcfs

int main(int argc, char **argv) {
  ::testing::InitGoogleTest(&argc, argv);
  for (std::string_view argument :
       dcfs::SpanOf(argv, static_cast<size_t>(argc)).subspan(1)) {
    if (argument == "--time-travel") {
      dcfs::built_for_time_travel = true;
    }
  }
  return RUN_ALL_TESTS();
}
