// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Failed writes of the disk under the backing filesystem and of the one under
// the cache (docs/design.md, "The write-through protocol" and "Sync points").
// The error goes back to the caller, nothing wrong is served, and once the disk
// is healthy again a restarted dcfs serves what the backing filesystem holds
// and takes changes. Failed reads are fault_lookup_test's.
//
// One target per backing filesystem; DCFS_BACKING_FSTYPE (BUILD.bazel) names
// it.
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <sys/wait.h>

#include <string>
#include <string_view>

#include "absl/log/log.h"
#include "absl/status/status_matchers.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/fault_disk.h"
#include "test/qemu/guest/faulty_disks_test.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ContainsRegex;
using ::testing::HasSubstr;
using ::testing::Ne;
using ::testing::Not;

constexpr std::string_view kKnown = "known\n";
// The daemon's exit status once a sync point has failed.
constexpr int kPoisoned = 32;

class FaultWriteTest : public FaultyDisksTest {
 protected:
  FaultWriteTest() : FaultyDisksTest(DCFS_BACKING_FSTYPE) {}

  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(FaultyDisksTest::SetUp());
    ASSERT_THAT(Mkdir(Backing("/d1")), IsOk());
    ASSERT_THAT(Mkdir(Backing("/d2")), IsOk());
    ASSERT_THAT(WriteFile(Backing("/d1/known"), kKnown), IsOk());
    ASSERT_THAT(WriteFile(Backing("/d2/other")), IsOk());
    syscalls::sync();
    ASSERT_THAT(Start(), IsOk());
    ASSERT_EQ(Names(Served("/d1")), "known");
    ASSERT_EQ(Names(Served("/d2")), "other");
  }

  // dcfs serves the backing filesystem, which lacks the file whose create
  // failed, and that create now works.
  void ExpectServedWithoutTheFailedCreate() {
    EXPECT_EQ(Names(Served("/d2")), "other");
    EXPECT_EQ(Lookup(Served("/d2/new")), "ENOENT");
    EXPECT_THAT(ReadFileToString(Served("/d1/known")), IsOkAndHolds(kKnown));
    EXPECT_THAT(WriteFile(Served("/d2/new")), IsOk());
    EXPECT_EQ(Lookup(Backing("/d2/new")), "ok");
    EXPECT_EQ(Lookup(Served("/d2/new")), "ok");
  }
};

// Phase 2 of a create fails, on a backing filesystem that has given up. Phase 1
// left the directory in the dirty set.
TEST_F(FaultWriteTest, ACreateThatTheBackingRefusesIsNotServed) {
  ASSERT_THAT(backing_disk_->ErrorWrites(), IsOk());
  CommitAJournal(kFaultySource);
  EXPECT_THAT(Outcome(WriteFile(Served("/d2/new"))), Ne("ok"));
  EXPECT_THAT(Lookup(Served("/d2/new")), Ne("ok"));
  // What a filesystem that has given up lists is its own: an error on xfs, the
  // names on ext4.
  std::string listed = Names(Served("/d2"));
  EXPECT_EQ(listed, Names(Backing("/d2")));
  EXPECT_THAT(listed, Not(HasSubstr("new")));
  EXPECT_THAT(mount_->Alive(), IsOk());

  ASSERT_THAT(mount_->Crash(), IsOk());
  ASSERT_THAT(HealAndStart(), IsOk());
  EXPECT_THAT(mount_->Log(),
              IsOkAndHolds(ContainsRegex(std::string(kRecovered))));
  ExpectServedWithoutTheFailedCreate();
}

// The durable commit of phase 1 fails, so phase 2 never runs. EIO, and not the
// EAGAIN that asks the caller to try again.
TEST_F(FaultWriteTest, ACreateThatTheCacheCannotRecordDoesNotHappen) {
  ASSERT_THAT(cache_disk_->ErrorWrites(), IsOk());
  EXPECT_EQ(Outcome(WriteFile(Served("/d2/new"))), "EIO");
  EXPECT_EQ(Lookup(Backing("/d2/new")), "ENOENT");
  EXPECT_THAT(Lookup(Served("/d2/new")), Ne("ok"));

  ASSERT_THAT(mount_->Crash(), IsOk());
  ASSERT_THAT(HealAndStart(), IsOk());
  ExpectServedWithoutTheFailedCreate();
}

// The backing filesystem is synced and the dirty set cannot be cleared, which
// ends the run (docs/rules/design/sync-points.md). The dirty set is there for
// the next one.
TEST_F(FaultWriteTest, ASyncPointThatTheCacheCannotRecordEndsTheRun) {
  ASSERT_THAT(WriteFile(Served("/d1/made")), IsOk());
  ASSERT_EQ(Lookup(Backing("/d1/made")), "ok");
  // dcfs answers this after the RELEASE of the file, which records its
  // attributes: the cache can still do that.
  ASSERT_EQ(Lookup(Served("/d1/after-release")), "ENOENT");
  ASSERT_THAT(cache_disk_->ErrorWrites(), IsOk());
  CommitAJournal(kFaultyCache);
  // The request that runs the sync point may be answered or not.
  LOG(INFO) << "sync point: "
            << RunCommand({"/test/data/testutil", "sync-point",
                           std::string(kFaultyMount), "--", "/bin/stat", "-f",
                           std::string(kFaultyMount)});
  ASSERT_THAT(syscalls::statfs(kFaultyMount).status(), Not(IsOk()))
      << "dcfs serves on";
  ASSERT_OK_AND_ASSIGN(int status, mount_->Reap());
  ASSERT_TRUE(WIFEXITED(status)) << status;
  EXPECT_EQ(WEXITSTATUS(status), kPoisoned);
  ASSERT_THAT(BackingUmount2(kFaultyMount, MNT_DETACH), IsOk());

  ASSERT_THAT(HealAndStart(), IsOk());
  EXPECT_THAT(mount_->Log(),
              IsOkAndHolds(ContainsRegex(std::string(kRecovered))));
  EXPECT_EQ(Names(Served("/d1")), "known made");
}

}  // namespace
}  // namespace dcfs
