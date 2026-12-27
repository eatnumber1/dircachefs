// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/spinup_monitor.h"

#include <cerrno>
#include <cstdint>
#include <optional>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/clock_reading.h"
#include "dcfs/disk_counters.h"
#include "dcfs/protocol_events.h"
#include "dcfs/spinup_estimate.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

constexpr absl::Time kStart = absl::FromUnixSeconds(1'800'000'000);
constexpr Ino kDirectory = 7;
constexpr Ino kOther = 8;
// Each less than the spin-down time of Row, and more together.
constexpr absl::Duration kAlmost = absl::Minutes(18);
constexpr absl::Duration kSoonAfter = absl::Minutes(4);

// A monitor and the disks it watches, on a clock of the test's.
class SpinupMonitorTest : public testing::Test {
 protected:
  SpinupMonitorTest() : monitor_(kStart) {
    monitor_.WatchDisks(
        [this]() -> absl::StatusOr<DiskIos> {
          ++looks_;
          return ios_;
        },
        now_);
  }

  void Wait(absl::Duration time) { now_ += time; }

  // Serves a request; `ios`, how many the disks do for it.
  void Serve(Op op, Ino ino, uint64_t ios = 0, bool reached_backing = false,
             int errnum = 0) {
    monitor_.Begins(now_);
    if (ios > 0) *ios_ = {.completed = ios_->completed + ios};
    monitor_.Answered({.op = op, .ino = ino}, reached_backing || ios > 0,
                      errnum, now_);
    if (reached_backing || ios > 0) ++backing_calls_;
    monitor_.Worked(backing_calls_, now_);
  }

  // The row of disks that spin down after 20 minutes.
  SpinupEstimate::Row Row() {
    std::optional<SpinupEstimate::Rows> rows = monitor_.ReportAt(now_).spinups;
    if (!rows.has_value()) {
      ADD_FAILURE() << "the disks are not watched";
      return {};
    }
    return (*rows)[2];
  }
  int64_t Without() { return Row().without_dcfs.spinups; }
  int64_t With() { return Row().with_dcfs.spinups; }

  absl::Time now_ = kStart;
  absl::StatusOr<DiskIos> ios_ = DiskIos{};
  int looks_ = 0;
  uint64_t backing_calls_ = 0;
  SpinupMonitor monitor_;
};

TEST_F(SpinupMonitorTest, ANameFromTheCacheIsASpinupAvoided) {
  Wait(absl::Hours(1));
  Serve(Op::kLookup, kDirectory);
  // One that is not there would have been looked for as well.
  Wait(absl::Hours(1));
  Serve(Op::kLookup, kDirectory, 0, false, ENOENT);
  EXPECT_EQ(Without(), 2);
  EXPECT_EQ(With(), 0);
}

// Neither an answer that dcfs asked the source for, which it had in memory, nor
// one that failed, nor a request that needs no disk natively.
TEST_F(SpinupMonitorTest, WhatNeedsNoDiskNativelyIsNoSpinup) {
  Wait(absl::Hours(1));
  Serve(Op::kLookup, kDirectory, 0, /*reached_backing=*/true);
  Serve(Op::kLookup, kDirectory, 0, false, EIO);
  for (Op op : {Op::kGetattr, Op::kOpendir, Op::kAccess, Op::kStatfs,
                Op::kFlush, Op::kRelease}) {
    Serve(op, kDirectory);
  }
  EXPECT_EQ(Without(), 0);
}

// The kernel would have a listing in memory once it read it, until it lets go
// of the directory.
TEST_F(SpinupMonitorTest, OnlyTheFirstListingSinceTheKernelForgot) {
  for (Op op : {Op::kReaddir, Op::kReaddirplus, Op::kReadlink, Op::kGetxattr,
                Op::kListxattr}) {
    SCOPED_TRACE(absl::StrCat(op));
    monitor_.Forgot(kDirectory);
    int64_t before = Without();
    Wait(absl::Hours(1));
    Serve(op, kDirectory);
    EXPECT_EQ(Without(), before + 1);
    Wait(absl::Hours(1));
    Serve(op, kDirectory);
    EXPECT_EQ(Without(), before + 1);
    Wait(absl::Hours(1));
    Serve(op, kOther);
    EXPECT_EQ(Without(), before + 2);
    monitor_.Forgot(kOther);
  }
}

// Nor has the kernel read what it was refused.
TEST_F(SpinupMonitorTest, AFailedAnswerIsNoReading) {
  Serve(Op::kGetxattr, kDirectory, 0, false, ERANGE);
  Wait(absl::Hours(1));
  Serve(Op::kGetxattr, kDirectory);
  EXPECT_EQ(Without(), 1);
}

// What the source itself read for a request, the kernel has too.
TEST_F(SpinupMonitorTest, AListingTheSourceReadIsInTheKernelsMemory) {
  Serve(Op::kReaddir, kDirectory, /*ios=*/1);
  Wait(absl::Hours(1));
  Serve(Op::kReaddir, kDirectory);
  EXPECT_EQ(Without(), 0);
}

// The first request after a long time that itself needs the disk: its I/O came
// then, not at an unknown time since the last.
TEST_F(SpinupMonitorTest, IoOfARequestIsAtTheRequest) {
  Wait(absl::Hours(2));
  Serve(Op::kOpen, kDirectory, /*ios=*/1);
  EXPECT_EQ(With(), 1);
  EXPECT_EQ(Without(), 1);
  EXPECT_EQ(Row().left_out, 0);
}

// A request's I/O a few minutes after the last look is at the request too: the
// time between may be what the disks slept in.
TEST_F(SpinupMonitorTest, IoSoonAfterALookIsAtTheRequest) {
  Wait(kAlmost);
  Serve(Op::kLookup, kDirectory);
  EXPECT_EQ(With(), 0);
  Wait(kSoonAfter);
  Serve(Op::kOpen, kDirectory, /*ios=*/1);
  EXPECT_EQ(With(), 1);
  EXPECT_EQ(Row().left_out, 0);
}

// The same without dcfs, whose disks slept since the cache's last answer.
TEST_F(SpinupMonitorTest, IoSoonAfterALookIsASpinupWithoutDcfsToo) {
  Wait(absl::Hours(1));
  Serve(Op::kLookup, kDirectory);
  Wait(kAlmost);
  Serve(Op::kGetattr, kDirectory);
  EXPECT_EQ(Without(), 1);
  Wait(kSoonAfter);
  Serve(Op::kOpen, kDirectory, /*ios=*/1);
  EXPECT_EQ(Without(), 2);
}

// I/O between two requests a long time apart, or under way at a look.
TEST_F(SpinupMonitorTest, IoBetweenRequestsIsLeftOut) {
  Wait(absl::Hours(2));
  *ios_ = {.completed = 1};
  Serve(Op::kLookup, kDirectory);
  EXPECT_EQ(Row().left_out, 1);
  EXPECT_EQ(Without(), 0);
  Wait(absl::Hours(2));
  *ios_ = {.completed = 1, .in_flight = true};
  Serve(Op::kLookup, kDirectory);
  EXPECT_EQ(Row().left_out, 2);
  EXPECT_EQ(Without(), 0);
}

// The daemon's own work after a request, or at its timer's.
TEST_F(SpinupMonitorTest, IoOfTheDaemonsWorkIsAUse) {
  Serve(Op::kLookup, kDirectory);
  Wait(absl::Minutes(1));
  *ios_ = {.completed = 1};
  monitor_.Worked(++backing_calls_, now_);
  Wait(kSpindownTimes[2]);
  Serve(Op::kLookup, kDirectory);
  EXPECT_EQ(Without(), 0);
}

// A request that the cache answers costs no look at the counters, one that
// reached the source, or let go of an object, costs one, and each one more a
// second after the last look.
TEST_F(SpinupMonitorTest, OnlyWhatMayHaveUsedTheDisksCostsALook) {
  int before = looks_;
  Serve(Op::kLookup, kDirectory);
  Serve(Op::kLookup, kDirectory);
  EXPECT_EQ(looks_, before);
  Serve(Op::kLookup, kDirectory, 0, /*reached_backing=*/true);
  EXPECT_EQ(looks_, before + 1);
  monitor_.Forgot(kDirectory);
  monitor_.Worked(backing_calls_, now_);
  EXPECT_EQ(looks_, before + 2);
  monitor_.Worked(backing_calls_, now_);
  EXPECT_EQ(looks_, before + 2);
  // One look for both.
  monitor_.Forgot(kDirectory);
  monitor_.Worked(++backing_calls_, now_);
  monitor_.Worked(backing_calls_, now_);
  EXPECT_EQ(looks_, before + 3);
  Wait(absl::Seconds(1));
  Serve(Op::kLookup, kDirectory);
  EXPECT_EQ(looks_, before + 4);
}

TEST_F(SpinupMonitorTest, CountsWhatTheCacheAnswered) {
  Serve(Op::kLookup, kDirectory);
  Serve(Op::kGetattr, kDirectory, 0, /*reached_backing=*/true);
  Serve(Op::kReaddir, kDirectory);
  Serve(Op::kOpen, kDirectory, 1);
  Serve(Op::kRelease, kDirectory);
  SpinupMonitor::Report report = monitor_.ReportAt(now_);
  EXPECT_EQ(report.since, kStart);
  EXPECT_EQ(report.metadata_requests, 2 + 1);
  EXPECT_EQ(report.from_cache, 2);
}

// A disk that went away: no estimate any more, and the requests still count.
TEST_F(SpinupMonitorTest, CountersThatCannotBeReadEndTheEstimate) {
  ios_ = absl::NotFoundError("gone");
  Wait(absl::Seconds(1));
  Serve(Op::kLookup, kDirectory);
  ios_ = DiskIos{};
  Serve(Op::kLookup, kDirectory);
  EXPECT_EQ(monitor_.ReportAt(now_).spinups, std::nullopt);
  EXPECT_EQ(monitor_.ReportAt(now_).metadata_requests, 2);
}

TEST_F(SpinupMonitorTest, AClockThatCannotBeReadCountsNoTime) {
  Wait(absl::Hours(1));
  ClockReading failed = ClockReading::Failed(EINVAL);
  monitor_.Begins(failed);
  monitor_.Answered({.op = Op::kLookup, .ino = kDirectory}, false, 0, failed);
  monitor_.Worked(1, failed);
  EXPECT_EQ(Without(), 0);
  EXPECT_EQ(monitor_.ReportAt(now_).metadata_requests, 1);
}

TEST(SpinupMonitorWithoutDisksTest, TellsOfRequestsAlone) {
  SpinupMonitor monitor(kStart);
  monitor.Begins(kStart);
  monitor.Answered({.op = Op::kLookup, .ino = kDirectory}, false, 0, kStart);
  monitor.Worked(1, kStart);
  EXPECT_EQ(monitor.ReportAt(kStart).from_cache, 1);
  EXPECT_EQ(monitor.ReportAt(kStart).spinups, std::nullopt);
}

}  // namespace
}  // namespace dcfs
