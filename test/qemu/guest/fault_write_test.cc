// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Failed writes of the disk under the backing filesystem and of the one under
// the cache (docs/design.md, "The write-through protocol" and "Sync points").
// The error goes back to the caller, nothing wrong is served, and once the disk
// is healthy again a restarted dcfs serves what the backing filesystem holds
// and takes changes. Failed reads are fault_lookup_test's.
//
// One target per backing filesystem; DCFS_BACKING_FSTYPE (BUILD.bazel) names
// it.
#include <fcntl.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <sys/wait.h>

#include <cerrno>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/fault_disk.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/reclaim.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ContainsRegex;
using ::testing::HasSubstr;
using ::testing::Ne;
using ::testing::Not;

constexpr std::string_view kFstype = DCFS_BACKING_FSTYPE;
// sdb is TEST_TMPDIR.
constexpr std::string_view kBackingDisk = "/dev/dcfs-scsi/sdc";
constexpr std::string_view kCacheDisk = "/dev/dcfs-scsi/sdd";
constexpr std::string_view kSrc = "/src";
constexpr std::string_view kCache = "/cache";
constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kTestutil = "/test/data/testutil";
constexpr std::string_view kKnown = "known\n";
// The daemon's exit status once a sync point has failed.
constexpr int kPoisoned = 32;

// No journal commit by the clock, so a commit meets the failing disk where the
// test makes one. xfs has no such option.
std::string_view MountOptions(std::string_view fstype) {
  if (fstype == "ext4") return "commit=2147483,no_prefetch_block_bitmaps";
  if (fstype == "btrfs") return "commit=2147483";
  return "";
}

absl::Status MountDisk(const FaultDisk &disk, std::string_view fstype,
                       std::string_view at) {
  RETURN_IF_ERROR(OkIfErrno(Mkdir(at), EEXIST));
  return BackingMount(disk.Path().c_str(), at, std::string(fstype).c_str(), 0,
                      std::string(MountOptions(fstype)).c_str());
}

std::string Outcome(const absl::Status &status) {
  if (status.ok()) return "ok";
  return ErrnoToErrorName(StatusToErrno(status));
}

std::string Lookup(const std::string &path) {
  return Outcome(syscalls::stat(path).status());
}

// The names in a directory, or the errno.
std::string Names(const std::string &path) {
  absl::StatusOr<std::vector<std::string>> names = ListDirectory(path);
  if (!names.ok()) return Outcome(names.status());
  return absl::StrJoin(*names, " ");
}

// A change in the filesystem of `directory`, whose journal commits it: with
// the disk's writes failing, that is where the filesystem gives up, so both may
// fail.
void CommitAJournal(std::string_view directory) {
  absl::Status written = WriteFile(absl::StrCat(directory, "/trigger"));
  absl::StatusOr<FileDescriptor> root =
      BackingOpenat(DirFd::kCwd, directory, O_RDONLY | O_DIRECTORY);
  absl::Status synced = root.ok() ? BackingSyncfs(*root) : root.status();
  LOG(INFO) << directory << ": write " << Outcome(written) << ", syncfs "
            << Outcome(synced);
}

class FaultWriteTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
    writeback_.emplace(std::move(quiet));
    ASSERT_OK_AND_ASSIGN(backing_disk_,
                         FaultDisk::Wrap("fbacking", kBackingDisk));
    ASSERT_OK_AND_ASSIGN(cache_disk_, FaultDisk::Wrap("fcache", kCacheDisk));
    ASSERT_THAT(MountDisks(), IsOk());
    ASSERT_THAT(Mkdir(Backing("")), IsOk());
    ASSERT_THAT(Mkdir(Backing("/d1")), IsOk());
    ASSERT_THAT(Mkdir(Backing("/d2")), IsOk());
    ASSERT_THAT(WriteFile(Backing("/d1/known"), kKnown), IsOk());
    ASSERT_THAT(WriteFile(Backing("/d2/other")), IsOk());
    syscalls::sync();
    ASSERT_THAT(Start(), IsOk());
    ASSERT_EQ(Names(Served("/d1")), "known");
    ASSERT_EQ(Names(Served("/d2")), "other");
  }

  void TearDown() override {
    EXPECT_THAT(NothingReclaimed(), IsOk());
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
    if (mounted_) EXPECT_THAT(UnmountDisks(), IsOk());
  }

  absl::Status MountDisks() {
    RETURN_IF_ERROR(MountDisk(*backing_disk_, kFstype, kSrc));
    RETURN_IF_ERROR(MountDisk(*cache_disk_, "ext4", kCache));
    mounted_ = true;
    return absl::OkStatus();
  }

  absl::Status UnmountDisks() {
    mounted_ = false;
    RETURN_IF_ERROR(BackingUmount2(kSrc, 0));
    return BackingUmount2(kCache, 0);
  }

  absl::Status Start() {
    ASSIGN_OR_RETURN(
        mount_,
        DcfsMount::Start({.source = Backing(""),
                          .mountpoint = std::string(kMnt),
                          .cache_db = absl::StrCat(kCache, "/", name_)}));
    return absl::OkStatus();
  }

  // With the daemon gone: both disks healthy, both filesystems mounted afresh
  // from what the disks hold, and dcfs started again.
  absl::Status HealAndStart() {
    mount_.reset();
    RETURN_IF_ERROR(backing_disk_->Heal());
    RETURN_IF_ERROR(cache_disk_->Heal());
    RETURN_IF_ERROR(UnmountDisks());
    RETURN_IF_ERROR(MountDisks());
    return Start();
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

  static std::string Served(std::string_view path) {
    return absl::StrCat(kMnt, path);
  }
  // The disks outlive a test, so each has a source and a cache of its own.
  std::string Backing(std::string_view path) const {
    return absl::StrCat(kSrc, "/", name_, path);
  }

  std::string name_ =
      ::testing::UnitTest::GetInstance()->current_test_info()->name();
  std::optional<QuietWriteback> writeback_;
  std::unique_ptr<FaultDisk> absl_nullable backing_disk_;
  std::unique_ptr<FaultDisk> absl_nullable cache_disk_;
  bool mounted_ = false;
  std::unique_ptr<DcfsMount> absl_nullable mount_;
};

// Phase 2 of a create fails, on a backing filesystem that has given up. Phase 1
// left the directory in the dirty set.
TEST_F(FaultWriteTest, ACreateThatTheBackingRefusesIsNotServed) {
  ASSERT_THAT(backing_disk_->ErrorWrites(), IsOk());
  CommitAJournal(kSrc);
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
              IsOkAndHolds(ContainsRegex("recovered [1-9][0-9]* dirty")));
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
  CommitAJournal(kCache);
  // The request that runs the sync point may be answered or not.
  LOG(INFO) << "sync point: "
            << RunCommand({std::string(kTestutil), "sync-point",
                           std::string(kMnt), "--", "/bin/stat", "-f",
                           std::string(kMnt)});
  ASSERT_THAT(syscalls::statfs(kMnt).status(), Not(IsOk())) << "dcfs serves on";
  ASSERT_OK_AND_ASSIGN(int status, mount_->Reap());
  ASSERT_TRUE(WIFEXITED(status)) << status;
  EXPECT_EQ(WEXITSTATUS(status), kPoisoned);
  ASSERT_THAT(BackingUmount2(kMnt, MNT_DETACH), IsOk());

  ASSERT_THAT(HealAndStart(), IsOk());
  EXPECT_THAT(mount_->Log(),
              IsOkAndHolds(ContainsRegex("recovered [1-9][0-9]* dirty")));
  EXPECT_EQ(Names(Served("/d1")), "known made");
}

}  // namespace
}  // namespace dcfs
