// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// PeriodicSync by itself, over a cache with no source: when its points begin.
// What they sync, clear and log is dir_cache_fs_sync_test.cc's (SyncPointTest,
// SyncTimerTest) and dir_cache_fs_times_test.cc's (ClockTest).
#include "dcfs/periodic_sync.h"

#include "absl/random/random.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/clock_reading.h"
#include "bedrock/sqlite.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/context.h"
#include "dcfs/mount_fds.h"
#include "dcfs/testonly/seeded_bitgen.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Mock;
using ::testing::MockFunction;
using ::testing::Not;
using ::testing::StrictMock;

constexpr absl::Duration kPeriod = WritebackSettings::kKernelPeriod;
constexpr absl::Duration kMoment = absl::Milliseconds(1);
// Chosen: any time will do.
constexpr absl::Time kStarted = absl::FromUnixSeconds(1'800'000'000);

class PeriodicSyncTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        db_, sqlite3::ConnectionFactory{.path = absl::StrCat(
                                            ::testing::TempDir(), "/",
                                            ::testing::UnitTest::GetInstance()
                                                ->current_test_info()
                                                ->name())}
                 .Open());
    ASSERT_THAT(db_.Exec("CREATE TABLE t (id INTEGER PRIMARY KEY)"), IsOk());
    // No row, so that a point makes the cache durable and no more.
    ctx_.dirty.any = false;
    ctx_.dirty.atime = false;
    ctx_.now = [&now = now_]() -> ClockReading { return now; };
  }

  void EndARequestAt(absl::Duration after) {
    now_ = kStarted + after;
    while (sync_.RunDueSyncPoint(ctx_.now(), begins_.AsStdFunction())) {
    }
  }

  absl::Time now_ = kStarted;
  sqlite3::Connection db_;
  MountFds mounts_;
  absl::BitGen bitgen_ = SeededBitGen();
  Context ctx_{.db = db_, .mounts = mounts_, .rng = bitgen_};
  // Called as a point begins.
  StrictMock<MockFunction<void()>> begins_;
  PeriodicSync sync_{ctx_, kStarted};
};

// The first period counts from the start, each later one from the last point;
// the caller hears of each point once, as it begins.
TEST_F(PeriodicSyncTest, APointBeginsOnceAPeriod) {
  EndARequestAt(kPeriod - kMoment);
  EXPECT_THAT(db_.CommittedSinceDurable(), IsOkAndHolds(true));
  EXPECT_CALL(begins_, Call);
  EndARequestAt(kPeriod);
  EXPECT_THAT(db_.CommittedSinceDurable(), IsOkAndHolds(false));
  EndARequestAt(2 * kPeriod - kMoment);
  ASSERT_TRUE(Mock::VerifyAndClearExpectations(&begins_));
  EXPECT_CALL(begins_, Call);
  EndARequestAt(2 * kPeriod);
}

// The caller's part comes before the point's: what it commits is durable with
// the rest.
TEST_F(PeriodicSyncTest, WhatTheCallerCommitsAsAPointBeginsIsDurable) {
  ASSERT_THAT(MakeCacheDurable(ctx_), IsOk());
  EXPECT_CALL(begins_, Call).WillOnce([&db = db_] {
    EXPECT_THAT(db.Exec("INSERT INTO t VALUES (1)"), IsOk());
  });
  EndARequestAt(kPeriod);
  EXPECT_THAT(db_.CommittedSinceDurable(), IsOkAndHolds(false));
}

// A program's sync, here one that fails for want of a source, is no periodic
// point: the next comes when it would have.
TEST_F(PeriodicSyncTest, AProgramsSyncLeavesThePeriodAlone) {
  now_ = kStarted + kPeriod - kMoment;
  EXPECT_THAT(sync_.SyncNow(), Not(IsOk()));
  EXPECT_CALL(begins_, Call);
  EndARequestAt(kPeriod);
}

}  // namespace
}  // namespace dcfs
