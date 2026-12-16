// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The backing layer at a btrfs subvolume below the source: a boundary, which
// a listing or lookup records as refused, with the stub's derived identity
// (dcfs/subvolume.h). Moved from backing_test.cc, whose disks are all taken,
// when the boundaries became subvolumes only.
#include <fcntl.h>
#include <linux/btrfs.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/log_severity.h"
#include "absl/log/scoped_mock_log.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "dcfs/backing.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/context.h"
#include "dcfs/device_id.h"
#include "dcfs/fd.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
#include "dcfs/subvolume.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/backing_fixture.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::backing {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using cache::InodeId;
using cache::kRootInode;
using cache::LookupResult;
using ::testing::_;
using ::testing::AnyNumber;
using ::testing::Contains;
using ::testing::HasSubstr;
using testonly::BackingTest;

MATCHER_P(IsLookup, kind, "") { return arg.kind == kind; }

std::vector<std::string> ListNames(Context &ctx, InodeId dir) {
  std::vector<std::string> names;
  EXPECT_THAT(cache::ListDir(ctx, dir, 0,
                             [&](std::string_view name, InodeId, int64_t) {
                               names.emplace_back(name);
                               return true;
                             }),
              IsOk());
  absl::c_sort(names);
  return names;
}

// The source here is on a btrfs of its own (the test's second disk, vdc),
// and "boundary" in it is a subvolume (fs/btrfs/ioctl.c:create_subvol, Linux
// v6.18): a directory with its own st_dev, as IsBoundary sees one. A mount
// below the source is none in production (dcfs reads a clone of SOURCE's
// mount), so no test makes one here.
class BoundaryTest : public BackingTest {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(mount_point_,
                         syscalls::mkdtemp("/tmp/boundary_btrfs_XXXXXX"));
    ASSERT_THAT(Mount("/dev/vdc", mount_point_, "btrfs", 0, nullptr), IsOk());
    mounted_ = true;
    BackingTest::SetUp();
    struct btrfs_ioctl_vol_args args = {};
    std::string_view("boundary").copy(args.name, sizeof(args.name) - 1);
    ASSERT_OK_AND_ASSIGN(FileDescriptor source,
                         Openat(DirFd::Cwd(), source_, O_RDONLY | O_DIRECTORY));
    ASSERT_THAT(Ioctl(source, BTRFS_IOC_SUBVOL_CREATE, &args), IsOk());
  }

  // The source's mount fd holds the superblock: closed first, so that the
  // unmount can end it. RemoveAll removes the subvolume as an rmdir does
  // (fs/btrfs/inode.c:btrfs_rmdir; kernel_facts_btrfs_subvol_test's
  // RmdirOfAnEmptySubvolumeThroughTheCloneDeletesIt).
  void TearDown() override {
    BackingTest::TearDown();
    mounts_ = MountFds();
    if (mounted_) EXPECT_THAT(Umount2(mount_point_, 0), IsOk());
  }

  std::string SourceParent(std::string_view /*tmpdir*/) const override {
    return mount_point_;
  }

  // The identity dcfs derives for "boundary".
  SubvolumeIdentity Boundary() {
    absl::StatusOr<FileDescriptor> fd =
        Openat(DirFd::Cwd(), Path("boundary"), O_PATH);
    EXPECT_THAT(fd, IsOk());
    absl::StatusOr<SubvolumeInfo> info = GetSubvolumeInfo(*fd);
    EXPECT_THAT(info, IsOk());
    absl::StatusOr<SubvolumeIdentity> identity = DeriveSubvolumeIdentity(*info);
    EXPECT_THAT(identity, IsOk());
    return *identity;
  }

  std::string mount_point_;
  bool mounted_ = false;
};

// Expects exactly `times` "refusing to cache" ERROR log lines while it is
// alive, and allows any other log line (backing_test.cc's OutOfBandLog,
// the same pattern).
class RefusalLog {
 public:
  explicit RefusalLog(int times)
      : log_(absl::MockLogDefault::kIgnoreUnexpected) {
    EXPECT_CALL(log_, Log(_, _, _)).Times(AnyNumber());
    EXPECT_CALL(
        log_, Log(absl::LogSeverity::kError, _, HasSubstr("refusing to cache")))
        .Times(times);
    log_.StartCapturingLogs();
  }

 private:
  absl::ScopedMockLog log_;
};

// The listing shows the boundary, as its stub.
TEST_F(BoundaryTest, BoundaryIsListedAsItsStub) {
  absl::StatusOr<Populated> populated = [&] {
    RefusalLog log(1);
    return PopulateDirectory(ctx_, kRootInode);
  }();
  ASSERT_THAT(populated, IsOk());
  EXPECT_TRUE(populated->cached);
  ASSERT_TRUE(populated->entries.contains("boundary"));
  LookupResult listed = populated->entries.at("boundary");
  EXPECT_EQ(listed.kind, LookupResult::Kind::kRefused);
  EXPECT_EQ(listed.id, cache::StubId(Boundary()));
  EXPECT_THAT(ListNames(ctx_, kRootInode), Contains("boundary"));
  EXPECT_THAT(cache::IsDirComplete(ctx_, kRootInode), IsOkAndHolds(true));
  // The stub has the boundary root's attributes, and the subvolume's
  // generation.
  ASSERT_OK_AND_ASSIGN(cache::SubvolumeRow stub,
                       cache::GetSubvolume(ctx_, listed.id));
  EXPECT_EQ(stub.name, "boundary");
  EXPECT_EQ(stub.parent, kRootInode);
  ASSERT_OK_AND_ASSIGN(struct stat root,
                       Fstatat(DirFd::Cwd(), Path("boundary")));
  EXPECT_EQ(stub.attr.st.st_mode, root.st_mode);
  EXPECT_EQ(stub.attr.st.st_ino, static_cast<uint64_t>(listed.id));
  EXPECT_EQ(stub.attr.fuse_gen, Boundary().generation);
}

// A boundary is its stub, with its subvolume's nodeid.
TEST_F(BoundaryTest, LookupOfABoundaryReturnsItsStubWithoutCachingNegative) {
  absl::StatusOr<LookupResult> first = [&] {
    RefusalLog log(1);
    return LookupOrPopulate(ctx_, kRootInode, "boundary");
  }();
  ASSERT_THAT(first, IsOkAndHolds(IsLookup(LookupResult::Kind::kRefused)));
  EXPECT_EQ(first->id, cache::StubId(Boundary()));
  // A second lookup answers straight from the persisted refusal: no
  // repopulation (the directory is already complete), no second log line,
  // and the same stub rather than ENOENT.
  absl::StatusOr<LookupResult> second = [&] {
    RefusalLog log(0);
    return LookupOrPopulate(ctx_, kRootInode, "boundary");
  }();
  ASSERT_THAT(second, IsOkAndHolds(IsLookup(LookupResult::Kind::kRefused)));
  EXPECT_EQ(second->id, first->id);
  // Never cached negative: cache::Lookup on its own (no populate) reports
  // kRefused -- the object exists, so this must never come back kNegative
  // (which would mean dcfs claims it is absent) or kUnknown (which would
  // let some other caller fall through to caching it negative).
  EXPECT_THAT(cache::Lookup(ctx_, kRootInode, "boundary"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kRefused)));
}

TEST_F(BoundaryTest, BoundaryRefusalPersistsAcrossRestart) {
  {
    RefusalLog log(1);
    ASSERT_THAT(PopulateDirectory(ctx_, kRootInode), IsOk());
  }
  // Simulate a daemon restart: a fresh Context, carrying no in-memory state
  // of its own, over the same database and mounts. The refusal must be
  // readable from the cache alone -- never from process memory, since a
  // dentry cached negative in a complete directory would otherwise report
  // ENOENT for something that still exists on the backing filesystem.
  ASSERT_OK_AND_ASSIGN(LookupResult before,
                       cache::Lookup(ctx_, kRootInode, "boundary"));
  Context restarted{.db = db_, .mounts = mounts_, .rng = bitgen_};
  absl::StatusOr<LookupResult> after =
      LookupOrPopulate(restarted, kRootInode, "boundary");
  ASSERT_THAT(after, IsOkAndHolds(IsLookup(LookupResult::Kind::kRefused)));
  EXPECT_EQ(after->id, before.id);
}

TEST_F(BoundaryTest, BoundaryDoesNotRegisterAFilesystem) {
  ASSERT_THAT(PopulateDirectory(ctx_, kRootInode), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<cache::FilesystemRow> filesystems,
                       cache::ListFilesystems(ctx_));
  ASSERT_EQ(filesystems.size(), 1u);  // The source only.
  EXPECT_FALSE(filesystems[0].parent_inode.has_value());
}

}  // namespace
}  // namespace dcfs::backing
