// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The guest's clock while a disk request is in flight under `time-travel=ext`
// (row F1540, step 7b). A thread sleeps ten seconds of guest time, so a timer
// is pending, while direct requests go to /dev/vda. The device holds the
// clock: a request takes its kind's latency (uml_runner's words on the
// command line) plus a small fixed cost, the same every time, and the timer
// fires at its own time. The target passes `--time-travel`; without a disk
// the test fails.
#include <cstdint>
#include <memory>
#include <string_view>
#include <thread>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/time_travel_disk.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// The timer thread's sleep.
constexpr std::int64_t kTimerSeconds = 10;
constexpr std::int64_t kNsPerSecond = 1'000'000'000;
constexpr std::int64_t kArmNs = 1'000'000;
// The guest time the code around a request costs, measured as 448 ns for a
// 1 ms write; a request takes its latency plus less than this.
constexpr std::int64_t kMaxFixedCostNs = 10'000;
// The clock's granularity, and what a read in task context adds:
// TIMER_MULTIPLIER (arch/um/include/linux/time-internal.h), with which
// timer_read (arch/um/kernel/time.c) counts the clock in steps and, under
// time travel, advances it one step per read.
constexpr std::int64_t kClockStepNs = 256;
// The same bound for the timer, which also pays for starting a thread.
constexpr std::int64_t kMaxTimerCostNs = 1'000'000;
constexpr std::uint64_t kSecondRequestAt = kRequestBytes;

// Whether the target was built for time travel (qemu_cc_test's time_travel
// passes `--time-travel`): then a guest without a disk is a failure.
bool built_for_time_travel = false;

class TimeTravelDiskClockTest : public ::testing::Test {
 protected:
  void SetUp() override {
    if (!built_for_time_travel) GTEST_SKIP() << "not a time-travel target";
    ASSERT_OK_AND_ASSIGN(latencies_, ReadDiskLatencies());
    ASSERT_OK_AND_ASSIGN(disk_, DirectDisk::Open());
    ASSERT_OK_AND_ASSIGN(start_, GuestNanoseconds());
    timer_ = std::thread([this] {
      timer_status_ = SleepNanoseconds(kTimerSeconds * kNsPerSecond);
      absl::StatusOr<std::int64_t> now = GuestNanoseconds();
      timer_end_ = now.ok() ? *now : 0;
    });
    // Let the timer thread arm: a millisecond of guest time.
    ASSERT_THAT(SleepNanoseconds(kArmNs), IsOk());
  }

  void TearDown() override {
    if (timer_.joinable()) timer_.join();
  }

  void ExpectTimerFiredAtItsTime() {
    timer_.join();
    EXPECT_THAT(timer_status_, IsOk());
    EXPECT_GE(timer_end_ - start_, kTimerSeconds * kNsPerSecond);
    EXPECT_LT(timer_end_ - start_,
              (kTimerSeconds * kNsPerSecond) + kMaxTimerCostNs);
  }

  DiskLatencies latencies_;
  std::unique_ptr<DirectDisk> disk_;
  std::int64_t start_ = 0;
  std::thread timer_;
  absl::Status timer_status_;
  std::int64_t timer_end_ = 0;
};

TEST_F(TimeTravelDiskClockTest, AWriteTakesItsLatencyOfGuestTimeEveryTime) {
  ASSERT_OK_AND_ASSIGN(std::int64_t first, disk_->Write(0));
  ASSERT_OK_AND_ASSIGN(std::int64_t second, disk_->Write(0));
  ASSERT_OK_AND_ASSIGN(std::int64_t elsewhere, disk_->Write(kSecondRequestAt));
  auto latency = static_cast<std::int64_t>(latencies_.write_ns);
  // What a request costs beyond its latency is whole clock steps: the
  // latency is one (kUmlExtDiskLatencies), and each read adds steps
  // (TimeTravelClockTest). How many depends on the events that fall inside a
  // read's step, so the cost is exact only boot to boot, which
  // time_travel_determinism_test holds to.
  for (std::int64_t took : {first, second, elsewhere}) {
    EXPECT_EQ((took - latency) % kClockStepNs, 0);
    EXPECT_GE(took - latency, 0);
    EXPECT_LT(took - latency, kMaxFixedCostNs);
  }
  ExpectTimerFiredAtItsTime();
}

TEST_F(TimeTravelDiskClockTest, AReadAndAFlushTakeTheirOwnLatencies) {
  ASSERT_OK_AND_ASSIGN(std::int64_t read, disk_->Read(0));
  ASSERT_OK_AND_ASSIGN(std::int64_t flush, disk_->Flush());
  auto read_latency = static_cast<std::int64_t>(latencies_.read_ns);
  auto flush_latency = static_cast<std::int64_t>(latencies_.flush_ns);
  EXPECT_GE(read, read_latency);
  EXPECT_LT(read, read_latency + kMaxFixedCostNs);
  EXPECT_GE(flush, flush_latency);
  EXPECT_LT(flush, flush_latency + kMaxFixedCostNs);
  ExpectTimerFiredAtItsTime();
}

// The kinds differ, so a test of one kind cannot pass on another's latency.
TEST_F(TimeTravelDiskClockTest, TheKindsHaveDifferentLatencies) {
  EXPECT_NE(latencies_.read_ns, latencies_.write_ns);
  EXPECT_NE(latencies_.write_ns, latencies_.flush_ns);
  EXPECT_NE(latencies_.read_ns, latencies_.flush_ns);
  ExpectTimerFiredAtItsTime();
}

// The kernel fact the tests above rely on (Linux v6.18, arch/um/kernel/
// time.c): under time travel timer_read returns the clock in steps and calls
// time_travel_update_time_rel(TIMER_MULTIPLIER), which advances the clock
// with interrupts off and delivers any event due inside the step; when they
// come back a due tick updates timekeeping, and a ktime_get read in progress
// retries, costing a second step. So every reading is a multiple of the step,
// and two back-to-back readings are one step apart, or two when an event
// fell inside the step: not always exactly one. (Plain `time-travel` reads
// host time, which is neither.)
TEST(TimeTravelClockTest, ReadsAreStepsAndBackToBackReadsAreOneOrTwoApart) {
  if (!built_for_time_travel) GTEST_SKIP() << "not a time-travel target";
  constexpr std::int64_t kMostStepsPerRead = 2;
  ASSERT_OK_AND_ASSIGN(std::int64_t first, GuestNanoseconds());
  ASSERT_OK_AND_ASSIGN(std::int64_t second, GuestNanoseconds());
  EXPECT_EQ(first % kClockStepNs, 0);
  EXPECT_EQ(second % kClockStepNs, 0);
  EXPECT_GT(second - first, 0);
  EXPECT_LE(second - first, kMostStepsPerRead * kClockStepNs);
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
