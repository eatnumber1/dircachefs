// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The guest's clock while a disk request is in flight under `time-travel=ext`
// (row F1540, step 7b). A thread sleeps ten seconds of guest time, so a timer
// is pending, while direct requests go to /dev/vda. The device holds the
// clock: a request takes its kind's latency (uml_runner's words on the
// command line) plus a small fixed cost, the same every time, and the timer
// fires at its own time. The target passes `--time-travel`; without a disk
// the test fails.
#include <bits/time.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_split.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/time_travel_disk.h"
#include "test/qemu/uml_start.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::IsEmpty;

// The timer thread's sleep.
constexpr std::int64_t kTimerSeconds = 10;
constexpr std::int64_t kNsPerSecond = 1'000'000'000;
constexpr std::int64_t kArmNs = 1'000'000;
// One tick: HZ is 100 in the UML kernel (arch/um/Kconfig).
constexpr std::int64_t kTickNs = 10'000'000;
// The sleeps of the coarse-clock test: a second and k steps of 250 us, 80
// of them, so wakes fall at every phase of a tick.
constexpr std::int64_t kPhaseStepNs = 250'000;
constexpr std::int64_t kPhases = 80;
// The mount point is the fifth field of a line of mountinfo (proc(5)).
constexpr std::size_t kMountPointField = 4;
// The guest time the code around a request costs, measured as 448 ns for a
// 1 ms write; a request takes its latency plus less than this.
constexpr std::int64_t kMaxFixedCostNs = 10'000;
// What waking from a sleep costs on top of it, measured as 50112 ns for a 1 ms
// sleep, the same every time.
constexpr std::int64_t kMaxWakeCostNs = 100'000;
// The same bound for the timer, which also pays for starting a thread.
constexpr std::int64_t kMaxTimerCostNs = 1'000'000;
constexpr std::uint64_t kSecondRequestAt = kRequestBytes;

// Whether the target was built for time travel (qemu_cc_test's time_travel
// passes `--time-travel`): then a guest without a disk is a failure.
bool built_for_time_travel = false;

// uml_guest sleeps to kUmlStartNs before it starts the guest's init, when the
// command line has the time-travel=ext word, and leaves where the sleep landed
// in kUmlStartLandedFile: it must lie in [kUmlStartNs, kUmlStartNs +
// kUmlStartSlackNs]. A guest that did not recognise itself never slept and
// left no file, whatever the boot cost.
TEST(TimeTravelClockTest, TheStartLandedInTheSlackAfterItsInstant) {
  if (!built_for_time_travel) GTEST_SKIP() << "not a time-travel target";
  ASSERT_OK_AND_ASSIGN(std::string text, ReadFileToString(kUmlStartLandedFile));
  std::int64_t landed = 0;
  ASSERT_TRUE(absl::SimpleAtoi(absl::StripAsciiWhitespace(text), &landed))
      << text;
  EXPECT_THAT(UmlStartLandingRefusal(landed), IsEmpty());
}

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
  // What a request costs beyond its latency is the same every boot
  // (time_travel_determinism_test holds to that); here only that it is small.
  for (std::int64_t took : {first, second, elsewhere}) {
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
// time.c, with third_party/linux/0004 and 0005): under time travel=ext a read
// of the clock does not move it once init runs, and the clock source counts
// nanoseconds exactly, so two back-to-back readings are equal and a sleep of
// a span moves the clock by it plus the wake's small fixed cost. (Plain
// `time-travel` reads host time, which is neither.)
TEST(TimeTravelClockTest, ReadsDoNotMoveTheClockAndASleepDoes) {
  if (!built_for_time_travel) GTEST_SKIP() << "not a time-travel target";
  ASSERT_OK_AND_ASSIGN(std::int64_t first, GuestNanoseconds());
  ASSERT_OK_AND_ASSIGN(std::int64_t second, GuestNanoseconds());
  EXPECT_EQ(second, first);
  ASSERT_THAT(SleepNanoseconds(kArmNs), IsOk());
  ASSERT_OK_AND_ASSIGN(std::int64_t third, GuestNanoseconds());
  EXPECT_GE(third - second, kArmNs);
  EXPECT_LE(third - second, kArmNs + kMaxWakeCostNs);
}

// The coarse clock is the fine clock rounded down to a tick at every
// instant, and the wall clock lies a whole number of ticks from the
// monotonic one, so a coarse stamp a second after a fine one is in a later
// second (generic/313). Why, and what failed: third_party/linux/
// 0005-um-ext-exact-clock.patch and test/qemu/README.md ("The clock's grid").
TEST(TimeTravelClockTest, TheCoarseClockIsTheFineClockRoundedDownToATick) {
  if (!built_for_time_travel) GTEST_SKIP() << "not a time-travel target";
  ASSERT_OK_AND_ASSIGN(struct timespec real0,
                       syscalls::clock_gettime(CLOCK_REALTIME));
  ASSERT_OK_AND_ASSIGN(struct timespec mono0,
                       syscalls::clock_gettime(CLOCK_MONOTONIC));
  std::int64_t offset = ((real0.tv_sec - mono0.tv_sec) * kNsPerSecond) +
                        (real0.tv_nsec - mono0.tv_nsec);
  EXPECT_EQ(offset % kTickNs, 0) << "the wall clock is not on the tick grid";
  // Sleeps of a second and k * 250 us wake at every phase of a tick, among
  // them the first few hundred microseconds after a boundary.
  // cannot signal: a phase of the clock, which the interval picks; the sleep is
  // what is tested, not a wait for something else.
  for (std::int64_t step = 0; step < kPhases; ++step) {
    ASSERT_THAT(
        SleepNanoseconds(kNsPerSecond + ((step * kPhaseStepNs) % kTickNs)),
        IsOk());
    ASSERT_OK_AND_ASSIGN(struct timespec real,
                         syscalls::clock_gettime(CLOCK_REALTIME));
    ASSERT_OK_AND_ASSIGN(struct timespec coarse,
                         syscalls::clock_gettime(CLOCK_REALTIME_COARSE));
    std::int64_t fine = (real.tv_sec * kNsPerSecond) + real.tv_nsec;
    std::int64_t rough = (coarse.tv_sec * kNsPerSecond) + coarse.tv_nsec;
    EXPECT_EQ(rough, fine - (fine % kTickNs)) << "after sleep " << step;
  }
}

// A UML guest has one proc mount. uml_guest's /init mounts proc to read the
// command line, and guest/init mounts it again: proc is get_tree_nodev
// (Linux v6.18 fs/proc/root.c), so the second mount stacks on the first
// instead of failing with EBUSY, and every mount-table reader sees two.
TEST(TimeTravelClockTest, TheGuestHasOneProcMount) {
  ASSERT_OK_AND_ASSIGN(std::string mounts,
                       ReadFileToString("/proc/self/mountinfo"));
  int procs = 0;
  for (std::string_view line : absl::StrSplit(mounts, '\n')) {
    // "36 35 0:3 / /proc rw,... - proc proc rw": the mount point is the 5th
    // field, the file system type the one after the " - ".
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    if (fields.size() > kMountPointField &&
        fields[kMountPointField] == "/proc" &&
        absl::StrContains(line, " - proc ")) {
      ++procs;
    }
  }
  EXPECT_EQ(procs, 1) << mounts;
}

// The sleeper of the test below: sleeps kArmNs, then sets `woke`.
void SleepThenSet(std::atomic<bool> *woke) {
  EXPECT_THAT(SleepNanoseconds(kArmNs), IsOk());
  *woke = true;
}

// Time moves only by events, so a task that loops on calls that succeed or
// fail with a non-retry errno makes no time pass: what waits on the clock
// waits for good, and no tick preempts it (README, "What ext mode
// guarantees"; measured: a clock_gettime loop starved a runnable thread of
// 20000 calls until the test's timeout, with and without the iteration count of
// third_party/linux/0006). A spinner that yields lets a sleeper's timer
// fire, as sched_yield is charged 1000 ns.
TEST(TimeTravelClockTest, AYieldingSpinnerLetsASleeperWake) {
  if (!built_for_time_travel) GTEST_SKIP() << "not a time-travel target";
  std::atomic<bool> woke = false;
  std::thread sleeper(SleepThenSet, &woke);
  while (!woke) std::this_thread::yield();
  sleeper.join();
  EXPECT_TRUE(woke);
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
