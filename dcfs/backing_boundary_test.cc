// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The backing layer at a btrfs subvolume below the source: a boundary, which
// a listing or lookup records as refused, with the stub's derived identity
// (dcfs/subvolume.h). Moved from backing_test.cc, whose disks are all taken,
// when the boundaries became subvolumes only.
#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/btrfs_tree.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/log_severity.h"
#include "absl/log/globals.h"
#include "absl/log/scoped_mock_log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/subvolume.h"
#include "dcfs/testonly/backing_fixture.h"
#include "dcfs/testonly/btrfs_source_fixture.h"
#include "dcfs/testonly/list_and_probe.h"
#include "dcfs/testonly/own_request.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::_;
using ::testing::AnyNumber;
using ::testing::Contains;
using ::testing::Field;
using ::testing::HasSubstr;

// Matches a LookupResult of `kind`.
auto IsLookup(LookupResult::Kind kind) {
  return Field("kind", &LookupResult::kind, kind);
}

std::vector<std::string> ListNames(Context &ctx, InodeId dir) {
  std::vector<std::string> names;
  EXPECT_THAT(ListDir(ctx, dir, 0,
                      [&](std::string_view name, InodeId, int64_t) {
                        names.emplace_back(name);
                        return true;
                      }),
              IsOk());
  absl::c_sort(names);
  return names;
}

// The source is on vdc's btrfs, read through a clone of its mount
// (BtrfsSourceTest), with the subvolume "boundary" in it.
class BoundaryTest : public BtrfsSourceTest {
 protected:
  absl::StatusOr<int64_t> InodeRowsNumbered(uint64_t ino) {
    ASSIGN_OR_RETURN(sqlite3::Statement * count,
                     db_.Prepared("SELECT COUNT(*) FROM inodes "
                                  "WHERE backing_ino = ?"));
    RETURN_IF_ERROR(count->Bind(1, ino));
    RETURN_IF_ERROR(count->Step().status());
    int64_t rows = count->Column<int64_t>(0);
    RETURN_IF_ERROR(count->Reset());
    return rows;
  }
};

// Expects exactly `times` "boundary ... is served as an empty stub directory"
// lines at INFO (a VLOG(1) line, shown with --v=1) while it is alive, and none
// at WARNING or ERROR: a refusal is the layout asking for it, not a fault.
// Allows any other log line (backing_test.cc's OutOfBandLog, the same pattern).
class RefusalLog {
 public:
  explicit RefusalLog(int times)
      : log_(absl::MockLogDefault::kIgnoreUnexpected),
        saved_(absl::SetGlobalVLogLevel(1)) {
    EXPECT_CALL(log_, Log(_, _, _)).Times(AnyNumber());
    EXPECT_CALL(log_, Log(absl::LogSeverity::kWarning, _,
                          HasSubstr("is served as an empty stub directory")))
        .Times(0);
    EXPECT_CALL(log_, Log(absl::LogSeverity::kError, _,
                          HasSubstr("is served as an empty stub directory")))
        .Times(0);
    EXPECT_CALL(log_, Log(absl::LogSeverity::kInfo, _,
                          HasSubstr("is served as an empty stub directory")))
        .Times(times);
    log_.StartCapturingLogs();
  }
  RefusalLog(const RefusalLog &) = delete;
  RefusalLog &operator=(const RefusalLog &) = delete;
  RefusalLog(RefusalLog &&) = delete;
  RefusalLog &operator=(RefusalLog &&) = delete;
  ~RefusalLog() { absl::SetGlobalVLogLevel(saved_); }

 private:
  absl::ScopedMockLog log_;
  int saved_;
};

// The listing shows the boundary, as its stub.
TEST_F(BoundaryTest, BoundaryIsListedAsItsStub) {
  ASSERT_OK_AND_ASSIGN(Populated populated,
                       PopulateDirectory(ctx_, request_, kRootInode));
  EXPECT_TRUE(populated.cached);
  absl::StatusOr<LookupResult> resolved = [&] {
    RefusalLog log(1);
    return LookupOrPopulate(ctx_, request_, kRootInode, "boundary");
  }();
  ASSERT_OK_AND_ASSIGN(LookupResult listed, std::move(resolved));
  EXPECT_EQ(listed.kind, LookupResult::Kind::kRefused);
  EXPECT_EQ(listed.id, StubId(Boundary()));
  EXPECT_THAT(ListNames(ctx_, kRootInode), Contains("boundary"));
  EXPECT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  EXPECT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(true));
  // The stub has the boundary root's attributes, and the subvolume's
  // generation.
  ASSERT_OK_AND_ASSIGN(SubvolumeRow stub, GetSubvolume(ctx_, listed.id));
  EXPECT_EQ(stub.name, "boundary");
  EXPECT_EQ(stub.parent, kRootInode);
  ASSERT_OK_AND_ASSIGN(struct stat root,
                       BackingFstatat(DirFd::kCwd, Path("boundary")));
  EXPECT_EQ(stub.attr.st.st_mode, root.st_mode);
  EXPECT_EQ(stub.attr.st.st_ino, static_cast<uint64_t>(listed.id));
  EXPECT_EQ(stub.attr.fuse_gen, Boundary().generation);
  // Its root, an object of another subvolume, has no row in `inodes`, whose
  // inode numbers are those of the source's own subvolume (a subvolume's root
  // is number 256 in its own, so the source's root here is another).
  ASSERT_NE(StatPath(source_).stx_ino, root.st_ino);
  EXPECT_THAT(InodeRowsNumbered(root.st_ino), IsOkAndHolds(0));
}

// A boundary is its stub, with its subvolume's nodeid.
TEST_F(BoundaryTest, LookupOfABoundaryReturnsItsStubWithoutCachingNegative) {
  absl::StatusOr<LookupResult> first = [&] {
    RefusalLog log(1);
    return LookupOrPopulate(ctx_, request_, kRootInode, "boundary");
  }();
  ASSERT_THAT(first, IsOkAndHolds(IsLookup(LookupResult::Kind::kRefused)));
  EXPECT_EQ(first->id, StubId(Boundary()));
  // A second lookup answers straight from the persisted refusal: no
  // repopulation (the directory is already complete), no second log line,
  // and the same stub rather than ENOENT.
  absl::StatusOr<LookupResult> second = [&] {
    RefusalLog log(0);
    return LookupOrPopulate(ctx_, request_, kRootInode, "boundary");
  }();
  ASSERT_THAT(second, IsOkAndHolds(IsLookup(LookupResult::Kind::kRefused)));
  EXPECT_EQ(second->id, first->id);
  // Never cached negative: CachedLookup on its own (no populate) reports
  // kRefused -- the object exists, so this must never come back kNegative
  // (which would mean dcfs claims it is absent) or kUnknown (which would
  // let some other caller fall through to caching it negative).
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "boundary"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kRefused)));
}

TEST_F(BoundaryTest, BoundaryRefusalPersistsAcrossRestart) {
  {
    RefusalLog log(1);
    ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  }
  // Simulate a daemon restart: a fresh Context, carrying no in-memory state
  // of its own, over the same database and mounts. The refusal must be
  // readable from the cache alone -- never from process memory, since a
  // dentry cached negative in a complete directory would otherwise report
  // ENOENT for something that still exists on the backing filesystem.
  ASSERT_OK_AND_ASSIGN(LookupResult before,
                       CachedLookup(ctx_, kRootInode, "boundary"));
  Context restarted{.db = db_, .mounts = mounts_, .rng = bitgen_};
  OwnRequest first_request;
  absl::StatusOr<LookupResult> after =
      LookupOrPopulate(restarted, first_request, kRootInode, "boundary");
  ASSERT_THAT(after, IsOkAndHolds(IsLookup(LookupResult::Kind::kRefused)));
  EXPECT_EQ(after->id, before.id);
}

// --- The decode of a subvolume's nodeid (the plan's slice S5b) ------------
//
// FindSubvolume opens the btrfs handle of the nodeid's tree id and answers
// only a subvolume below the source with no other subvolume between
// (formal/ident.tla, Below), by one ".." through the clone.

// A subvolume below the source is found from its nodeid alone: its derived
// identity and its root's attributes; its directory is the root.
TEST_F(BoundaryTest, ASubvolumeBelowTheSourceIsFoundByItsTreeId) {
  InodeId id = StubId(Boundary());
  ASSERT_OK_AND_ASSIGN(FoundSubvolume found, Find(id));
  EXPECT_EQ(found.identity, Boundary());
  ASSERT_OK_AND_ASSIGN(struct stat root,
                       BackingFstatat(DirFd::kCwd, Path("boundary")));
  EXPECT_EQ(found.attr.attr.st.st_ino, Boundary().nodeid);
  EXPECT_EQ(found.attr.attr.st.st_mode, root.st_mode);
  EXPECT_EQ(found.attr.attr.st.st_uid, root.st_uid);
  EXPECT_EQ(found.attr.attr.fuse_gen, Boundary().generation);
  EXPECT_THAT(Parent(id), IsOkAndHolds(kRootInode));
}

// One in a directory: its ".." is that directory, recorded as a row of its
// own.
TEST_F(BoundaryTest, ASubvolumeInADirectoryHasThatDirectoryForParent) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor dir, OpenDirectory(Path("dir")));
  ASSERT_OK_AND_ASSIGN(InodeId id, MakeSubvolume(dir, "sub"));
  ASSERT_THAT(Find(id), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId parent, Parent(id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, parent));
  ASSERT_OK_AND_ASSIGN(struct stat st,
                       BackingFstatat(DirFd::kCwd, Path("dir")));
  EXPECT_EQ(attr.backing_ino, st.st_ino);
}

// A deleted subvolume's tree id opens nothing (B7): ESTALE, for ".." too.
TEST_F(BoundaryTest, ADeletedSubvolumeIsStale) {
  InodeId id = StubId(Boundary());
  struct btrfs_ioctl_vol_args args = {};
  std::string_view("boundary").copy(args.name, sizeof(args.name) - 1);
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenDirectory(source_));
  ASSERT_THAT(BackingIoctl<BTRFS_IOC_SNAP_DESTROY>(source, &args), IsOk());
  EXPECT_EQ(FindErrno(id), ESTALE);
  EXPECT_EQ(StatusToErrno(Parent(id).status()), ESTALE);
}

// A subvolume nested in another below the source is inside a stub: its ".."
// is on that subvolume's st_dev (ident_decode_crosses_subvols).
TEST_F(BoundaryTest, ASubvolumeNestedInAnotherIsStale) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor boundary,
                       OpenDirectory(Path("boundary")));
  ASSERT_OK_AND_ASSIGN(InodeId id, MakeSubvolume(boundary, "nested"));
  EXPECT_EQ(FindErrno(id), ESTALE);
}

// A subvolume beside the source is not below it: through the clone its ".."
// is ENOENT (B5), however deep the source lies (ident_decode_outside_source).
TEST_F(BoundaryTest, ASubvolumeBesideTheSourceIsStale) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor top, OpenDirectory(mount_point_));
  ASSERT_OK_AND_ASSIGN(InodeId id, MakeSubvolume(top, "beside"));
  EXPECT_EQ(FindErrno(id), ESTALE);
}

// The subvolume the source is in (here vdc's top, BTRFS_FS_TREE_OBJECTID,
// whose root is above the source) is no stub. Its root is on the source's
// st_dev, which refuses it; its ".." would be ENOENT too (it is the
// superblock's root, outside the clone). SourceIsASubvolumeTest is the
// case only the st_dev check refuses.
TEST_F(BoundaryTest, TheSourcesOwnSubvolumeIsStale) {
  EXPECT_EQ(FindErrno(static_cast<InodeId>(kSubvolumeNodeidBase +
                                           BTRFS_FS_TREE_OBJECTID)),
            ESTALE);
}

// SOURCE is itself a subvolume's root (vdc's subvolume "source"): a handle of
// that tree decodes to the clone's root, whose ".." through the clone is
// itself (fs/namei.c:follow_dotdot, in_root, Linux v6.18), on SOURCE's
// st_dev; only the refusal of SOURCE's own subvolume makes it ESTALE, not a
// second nodeid for the root (formal/known_bugs/ident_decode_own_subvolume).
class SourceIsASubvolumeTest : public BoundaryTest {
 protected:
  absl::StatusOr<std::string> MakeSource(std::string_view parent) override {
    ASSIGN_OR_RETURN(FileDescriptor at, OpenDirectory(parent));
    RETURN_IF_ERROR(MakeSubvolume(at, "source").status());
    return absl::StrCat(parent, "/source");
  }
};

TEST_F(SourceIsASubvolumeTest, ItsOwnTreeIsStale) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenDirectory(source_));
  ASSERT_OK_AND_ASSIGN(SubvolumeInfo info, GetSubvolumeInfo(source));
  ASSERT_OK_AND_ASSIGN(SubvolumeIdentity identity,
                       DeriveSubvolumeIdentity(info));
  EXPECT_EQ(FindErrno(StubId(identity)), ESTALE);
  EXPECT_THAT(Find(StubId(Boundary())), IsOk()) << "below it";
}

}  // namespace
}  // namespace dcfs
