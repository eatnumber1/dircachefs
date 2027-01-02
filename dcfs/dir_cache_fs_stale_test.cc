// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What DirCacheFS answers of an object that is gone from the source, or whose
// handle or parent is stale.

#include <asm-generic/errno.h>
#include <endian.h>
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/fs.h>
#include <linux/fuse.h>
// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/base/log_severity.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/types/source_location.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/handle_identity.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/protocol_events.h"
#include "dcfs/subvolume.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/testonly/cost_counter.h"
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"
#include "dcfs/testonly/fs_faults.h"
#include "dcfs/testonly/list_and_probe.h"
#include "dcfs/testonly/observers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::Each;
using ::testing::Field;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Optional;
using ::testing::SizeIs;

// Every open by handle says ESTALE, as during an outage of the backing.
struct EveryOpenIsStale {
  void operator()() const {
    OpenByHandleFailures() = {ESTALE};
    OpenByHandleHook() = *this;
  }
};

// The parent branches, with d/f and d/e/g: the child's handle fails, then the
// parent's (the check opens it by handle too).
class EstaleParentTest : public DirCacheFSTest {
 protected:
  void SetUpTree() {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
    WriteFile(Path("d/f"));
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/e"), 0755), IsOk());
    WriteFile(Path("d/e/g"));
    Start();
    ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    ASSERT_THAT(ListAndProbe(ctx_, d_), IsOk());
    ASSERT_OK_AND_ASSIGN(f_, Id("f", d_));
    ASSERT_OK_AND_ASSIGN(e_, Id("e", d_));
    ASSERT_OK_AND_ASSIGN(g_, Id("g", e_));
    for (InodeId id : {f_, e_, g_}) {
      ASSERT_THAT(MarkAttrsUnknown(ctx_, id), IsOk());
    }
  }
  // A crash right after the phase 1 of the removal of `name`, `id`'s, in
  // `parent`: the caller does what the syscall would have.
  absl::Status CrashInRemoval(InodeId parent, std::string_view name,
                              InodeId id) {
    AssertMayWaitForDisk();
    RETURN_IF_ERROR(SetCleanShutdown(db_, false));
    ASSIGN_OR_RETURN(Mutation phase1, BeginRemove(ctx_, parent, name, id));
    phase1.End();  // In memory only: the database keeps phase 1 alone.
    return absl::OkStatus();
  }

  InodeId d_ = 0;
  InodeId f_ = 0;
  InodeId e_ = 0;
  InodeId g_ = 0;
};

// The parent's handle fails too and its own name is gone: the child is gone
// with it.
TEST_F(EstaleParentTest, ParentGoneForgetsTheChild) {
  SetUpTree();
  ASSERT_THAT(
      BackingRenameat2(DirFd::Cwd(), Path("d"), DirFd::Cwd(), Path("e"), 0),
      IsOk());
  OpenByHandleFailures() = {ESTALE, ESTALE};
  EXPECT_EQ(Getattr(f_).first.error, -ESTALE);
  EXPECT_THAT(GetAttr(ctx_, f_).status(),
              StatusIs(absl::StatusCode::kNotFound));
}

// The whole path is stale and its top name is gone: every object on it is
// gone with it.
TEST_F(EstaleParentTest, ATopNameGoneForgetsThePathBelow) {
  SetUpTree();
  ASSERT_THAT(
      BackingRenameat2(DirFd::Cwd(), Path("d"), DirFd::Cwd(), Path("other"), 0),
      IsOk());
  OpenByHandleFailures() = {ESTALE, ESTALE, ESTALE};
  EXPECT_EQ(Getattr(g_).first.error, -ESTALE);
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
  for (InodeId gone : {d_, e_, g_}) {
    EXPECT_THAT(GetAttr(ctx_, gone).status(),
                StatusIs(absl::StatusCode::kNotFound))
        << gone;
  }
}

// The object itself has no cached name (EstaleWithNoNameKeepsTheRow has a file
// of which the backing says ESTALE for a moment): a directory is as a file is,
// and a file that is gone says so each time. (Its row costs its space.)
TEST_F(EstaleParentTest, ADirectoryAndAGoneFileWithNoNameAreStale) {
  SetUpTree();
  for (InodeId id : {f_, e_}) {
    ASSERT_THAT(
        db_.Exec(absl::StrCat("DELETE FROM dentries WHERE inode = ", id)),
        IsOk());
  }
  OpenByHandleFailures() = {ESTALE};
  EXPECT_EQ(Getattr(e_).first.error, -ESTALE);
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
  EXPECT_THAT(OpenNode(ctx_, request_, e_, O_RDONLY | O_DIRECTORY), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d/f"), 0), IsOk());
  for (int i = 0; i < 2; ++i) {
    EXPECT_EQ(Getattr(f_).first.error, -ESTALE);
    EXPECT_EQ(Open(f_, O_RDONLY).first.error, -ESTALE);
    EXPECT_THAT(GetAttr(ctx_, f_), IsOk());
  }
}

// The parent has no cached name (its own directory was forgotten after a
// crash): nothing can say whether it is gone, so nothing says that the child
// is: EIO, both kept.
TEST_F(EstaleParentTest, AParentWithNoNameKeepsTheChild) {
  SetUpTree();
  ASSERT_THAT(db_.Exec("DELETE FROM dentries WHERE name = CAST('d' AS BLOB)"),
              IsOk());
  OpenByHandleFailures() = {ESTALE, ESTALE};
  EXPECT_EQ(Getattr(f_).first.error, -EIO);
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
  ExpectKeptUnknown(ctx_, f_, d_, "f");
  EXPECT_THAT(GetAttr(ctx_, d_), IsOk());
}

// The same with the child's name unknown, the only unknown one there is: that
// is no name to ask by, so the child is stale, and both are kept.
TEST_F(EstaleParentTest, AParentWithNoNameIsAskedAboutOnce) {
  SetUpTree();
  ASSERT_THAT(db_.Exec("DELETE FROM dentries WHERE name = CAST('d' AS BLOB)"),
              IsOk());
  ASSERT_THAT(db_.Exec("UPDATE dentries SET state = 'unknown', inode = NULL "
                       "WHERE name = CAST('f' AS BLOB)"),
              IsOk());
  OpenByHandleHook() = EveryOpenIsStale{};
  EXPECT_EQ(Getattr(f_).first.error, -ESTALE);
  OpenByHandleHook() = {};
  OpenByHandleFailures().clear();
  EXPECT_THAT(GetAttr(ctx_, f_), IsOk());
  EXPECT_THAT(GetAttr(ctx_, d_), IsOk());
}

// The start after a power loss that leaves a cache so: d dirty (a name of it
// changed), d/e not, d/e/g dirty. The recovery drops d's names, so e has
// none, and makes g's unknown. With every handle stale the start ends, and
// every row stays.
TEST_F(EstaleParentTest, ARecoveryUnderADirectoryWithNoNameEnds) {
  SetUpTree();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  InodeId dirty[] = {d_, g_};
  ASSERT_THAT(MarkDirty(ctx_, dirty), IsOk());
  OpenByHandleHook() = EveryOpenIsStale{};
  absl::Status restarted = Restart("another boot");
  OpenByHandleHook() = {};
  OpenByHandleFailures().clear();
  EXPECT_THAT(restarted, IsOk());
  for (InodeId id : {d_, e_, g_}) EXPECT_THAT(GetAttr(ctx_, id), IsOk()) << id;
}

// Two directories that a cache made wrong by a change behind dcfs names in
// each other: each is asked about once.
TEST_F(EstaleParentTest, DirectoriesThatNameEachOtherAreAskedAboutOnce) {
  SetUpTree();
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE dentries SET parent = ", e_,
                                    " WHERE name = CAST('d' AS BLOB)")),
              IsOk());
  OpenByHandleHook() = EveryOpenIsStale{};
  EXPECT_EQ(Getattr(e_).first.error, -EIO);
  OpenByHandleHook() = {};
  OpenByHandleFailures().clear();
  EXPECT_THAT(GetAttr(ctx_, e_), IsOk());
  EXPECT_THAT(GetAttr(ctx_, d_), IsOk());
}

// The recovery's probe of a file that says ESTALE and has another link in a
// directory dcfs never listed: its row stays, and that name leads to it.
TEST_F(EstaleParentTest, ARecoveredRowWithAnotherLinkStays) {
  WriteFile(Path("l"));
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("l"), DirFd::Cwd(), Path("m"), 0),
      IsOk());
  SetUpTree();
  ASSERT_OK_AND_ASSIGN(InodeId l, Id("l"));
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  InodeId dirty[] = {kRootInode, l};
  ASSERT_THAT(MarkDirty(ctx_, dirty), IsOk());
  OpenByHandleFailures() = {ESTALE};
  auto then = [&](Context &ctx) {
    ASSERT_OK_AND_ASSIGN(LookupResult m,
                         LookupOrPopulate(ctx, request_, kRootInode, "m"));
    EXPECT_EQ(m.kind, LookupResult::Kind::kFound);
    EXPECT_EQ(m.id, l);
  };
  ASSERT_THAT(Restart("boot", then), IsOk());
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
  EXPECT_THAT(GetAttr(ctx_, l), IsOk());
}

// The parent's handle reaches another object now: the parent is gone, and
// the child with it.
TEST_F(EstaleParentTest, AReplacedParentForgetsTheChild) {
  SetUpTree();
  ASSERT_OK_AND_ASSIGN(CachedAttr d, GetAttr(ctx_, d_));
  FakeInodeNumbers()[d.backing_ino] = d.backing_ino + 1;
  OpenByHandleFailures() = {ESTALE};
  EXPECT_EQ(Getattr(f_).first.error, -ESTALE);
  EXPECT_THAT(GetAttr(ctx_, f_).status(),
              StatusIs(absl::StatusCode::kNotFound));
}

// A cache that cannot give the names, or refuses to record what the check
// found: the request fails, and the row stays.
TEST_F(EstaleParentTest, ACacheThatFailsTheCheckKeepsTheRow) {
  SetUpTree();
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_update BEFORE UPDATE ON inodes "
                       "BEGIN SELECT RAISE(ABORT, 'no updates'); END"),
              IsOk());
  OpenByHandleFailures() = {ESTALE};
  EXPECT_NE(Getattr(f_).first.error, 0) << "unknown attributes not recorded";
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_update"), IsOk());
  ASSERT_THAT(db_.Exec("ALTER TABLE dentries RENAME TO hidden"), IsOk());
  OpenByHandleFailures() = {ESTALE};
  EXPECT_NE(Getattr(f_).first.error, 0) << "no names";
  ASSERT_THAT(db_.Exec("ALTER TABLE hidden RENAME TO dentries"), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d/f"), 0), IsOk());
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_delete BEFORE DELETE ON inodes "
                       "BEGIN SELECT RAISE(ABORT, 'no deletes'); END"),
              IsOk());
  OpenByHandleFailures() = {ESTALE};
  EXPECT_NE(Getattr(f_).first.error, 0) << "the row not deleted";
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_delete"), IsOk());
  EXPECT_THAT(GetAttr(ctx_, f_), IsOk());
}

class ParentsOpenErrorTest : public EstaleParentTest,
                             public ::testing::WithParamInterface<int> {};

// The parent's open fails with an error that says nothing about it: the child
// cannot be checked.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(ParentsOpenErrorTest, KeepsTheChild) {
  SetUpTree();
  OpenByHandleFailures() = {ESTALE, GetParam()};
  EXPECT_EQ(Getattr(f_).first.error, -EIO);
  ExpectKeptUnknown(ctx_, f_, d_, "f");
}

// ENOENT is none that open_by_handle_at gives.
// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(SaysNothingOfIt, ParentsOpenErrorTest,
                         ::testing::Values(EIO, ENOENT),
                         [](const ::testing::TestParamInfo<int> &error) {
                           return std::string(error.param == EIO ? "Eio"
                                                                 : "Enoent");
                         });

// The parent's handle fails but its name still holds it: the parent is
// unreadable, so the child cannot be checked: EIO, both kept.
TEST_F(EstaleParentTest, ParentStillThereRepliesEio) {
  SetUpTree();
  OpenByHandleFailures() = {ESTALE, ESTALE};
  EXPECT_EQ(Getattr(f_).first.error, -EIO);
  ExpectKeptUnknown(ctx_, f_, d_, "f");
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "d"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
}

// The parent's handle opens, but the statx of its identity says ESTALE while
// its name still holds it (an NFS client opens a handle from its own cache
// and asks the server first with the statx, fs/nfs/export.c:
// nfs_fh_to_dentry, Linux v6.18): the child cannot be checked: EIO, both
// kept (formal/known_bugs/ident_net_unconfirmed_estale).
TEST_F(EstaleParentTest, AParentWhoseStatxIsStaleKeepsTheChild) {
  SetUpTree();
  OpenByHandleFailures() = {ESTALE, 0};
  StatxFailure() = ESTALE;  // The parent's: the child is not opened.
  EXPECT_EQ(Getattr(f_).first.error, -EIO);
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
  EXPECT_EQ(StatxFailure(), 0) << "no statx";
  ExpectKeptUnknown(ctx_, f_, d_, "f");
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "d"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
  EXPECT_EQ(Getattr(f_).first.error, 0);  // The server answers again.
}

// What the backing answers when dcfs opens or asks an object for a request is
// the request's error.
// No proof: tried by make_tmpfile and ask_lseek (//tools/parser_proof), which
// prove it of the requests, with stand-ins for the calls below them; the tool
// cannot take the requests and the calls in one proof.
TEST_F(DirCacheFSTest, AnErrorOfTheBackingIsTheRequests) {
  constexpr uid_t kStranger = 1000;
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  // An inode of its own for the open that fails: a file that is open is asked
  // through its descriptor.
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));

  OpenByHandleFailures() = {EIO};
  EXPECT_EQ(Tmpfile(d, O_RDWR).reply.error, -EIO);
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
  // The directory is root's, and others may not write there.
  EXPECT_EQ(Tmpfile(d, O_RDWR, 0600, 0, kStranger).reply.error, -EACCES);

  OpenByHandleFailures() = {EIO};
  EXPECT_EQ(Ioctl(f, FS_IOC_GETFLAGS, "", sizeof(int)).error, -EIO);
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty());

  // The harness grants no passthrough, so dcfs answers for a writer itself.
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  StatxFailure() = EIO;
  EXPECT_EQ(Lseek(f, fh, 0, SEEK_HOLE), -EIO);
  EXPECT_EQ(StatxFailure(), 0) << "no statx";
  EXPECT_EQ(Release(f, fh).error, 0);

  // Removed objects that the kernel still holds are asked through dcfs's
  // descriptors.
  ASSERT_EQ(Lookup(kRootInode, "d").first.error, 0);
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  ASSERT_EQ(Rmdir(kRootInode, "d").error, 0);
  StatxFailure() = EIO;
  EXPECT_EQ(Opendir(d).error, -EIO);
  EXPECT_EQ(StatxFailure(), 0) << "no statx";
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  StatxFailure() = EIO;
  EXPECT_EQ(Setxattr(f, "system.posix_acl_access", "").error, -EIO);
  EXPECT_EQ(StatxFailure(), 0) << "no statx";
}

// Row F3078: the rows of objects that are gone go. One of a live object that
// the backing cannot read may go too, and is made again when the object is met.

// The database refuses every delete of a row while one of these lives.
class RefusedDeletes {
 public:
  explicit RefusedDeletes(sqlite3::Connection &db) : db_(db) {
    EXPECT_THAT(
        db_.Exec("CREATE TEMP TRIGGER no_delete BEFORE DELETE ON inodes "
                 "BEGIN SELECT RAISE(ABORT, 'no deletes'); END"),
        IsOk());
  }
  RefusedDeletes(const RefusedDeletes &) = delete;
  RefusedDeletes &operator=(const RefusedDeletes &) = delete;
  RefusedDeletes(RefusedDeletes &&) = delete;
  RefusedDeletes &operator=(RefusedDeletes &&) = delete;
  ~RefusedDeletes() { EXPECT_THAT(db_.Exec("DROP TRIGGER no_delete"), IsOk()); }

 private:
  sqlite3::Connection &db_;
};

class GoneRowsTest : public EstaleParentTest {
 protected:
  static constexpr mode_t kChangedMode = 0604;
  // The nodeid of `name`, with nothing left in the kernel: phase 3 of its
  // removal reads it by its handle.
  absl::StatusOr<InodeId> LookedUpAndForgotten(std::string_view name) {
    auto [reply, entry] = Lookup(kRootInode, name);
    if (reply.error != 0) return ErrnoToStatus(-reply.error, "lookup");
    auto id = static_cast<InodeId>(entry.nodeid);
    Forget(id, 1);
    return id;
  }
  bool HasRow(InodeId id) { return GetAttr(ctx_, id).ok(); }
  // A stat of `id`, whose file `ino` was removed, is answered as natively.
  void ExpectReached(InodeId id, ino_t ino) {
    auto [reply, attr] = Getattr(id);
    EXPECT_EQ(reply.error, 0);
    EXPECT_EQ(attr.ino, ino);
    EXPECT_EQ(attr.nlink, 0U);
  }
  // Removes `name`, open or not, and "more", with every delete refused, then
  // `other`.
  void RemoveWithRefusedDeletes(std::string_view name, std::string_view other,
                                bool opened) {
    auto [lookup, entry] = Lookup(kRootInode, name);
    ASSERT_EQ(lookup.error, 0);
    auto id = static_cast<InodeId>(entry.nodeid);
    uint64_t fh = opened ? Open(id, O_RDONLY).second : 0;
    {
      RefusedDeletes refused(db_);
      EXPECT_EQ(Unlink(kRootInode, name).error, 0);
      if (opened) EXPECT_EQ(Release(id, fh).error, 0);
      ASSERT_TRUE(HasRow(id));
      ExpectReached(id, entry.attr.ino);
      // Refused again.
      ASSERT_NO_FATAL_FAILURE(WriteFile(Path("more")));
      ASSERT_THAT(ForgetNegativeDentries(ctx_, kRootInode), IsOk());
      EXPECT_EQ(Unlink(kRootInode, "more").error, 0);
      ASSERT_TRUE(HasRow(id));
      ExpectReached(id, entry.attr.ino);
    }
    EXPECT_EQ(Unlink(kRootInode, other).error, 0);
    EXPECT_FALSE(HasRow(id));
    ExpectReached(id, entry.attr.ino);
    Forget(id, 1);
    EXPECT_EQ(Getattr(id).first.error, -ESTALE);
  }
  // An unnamed file, whose row's delete is refused at its last release and
  // made at that of a second open (through /proc/self/fd), then linked as
  // "named".
  void LinkAfterADeleteThatWorkedAtLast(InodeId &id) {
    Created unnamed = Tmpfile(kRootInode, O_RDWR);
    ASSERT_EQ(unnamed.reply.error, 0);
    id = unnamed.id;
    {
      RefusedDeletes refused(db_);
      ASSERT_EQ(Release(id, unnamed.fh).error, 0);
    }
    ASSERT_TRUE(HasRow(id));
    auto [again, fh] = Open(id, O_RDWR);
    ASSERT_EQ(again.error, 0);
    ASSERT_EQ(Release(id, fh).error, 0);
    ASSERT_FALSE(HasRow(id));
    ASSERT_TRUE(fs_->bookkeeping().IsRemoved(id));
    ASSERT_EQ(LinkEntry(id, kRootInode, "named").first.error, 0);
    ASSERT_TRUE(HasRow(id));
  }
  absl::StatusOr<uint32_t> LinksRecorded(InodeId id) {
    ASSIGN_OR_RETURN(CachedAttr attr, GetAttr(ctx_, id));
    return static_cast<uint32_t>(attr.st.st_nlink);
  }
  // A crash in a change of the mode of f, in d (SetUpTree), whose syscall the
  // backing did.
  void CrashInAChangeOfF() {
    ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
    ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
    InodeId dirty[] = {f_};
    ASSERT_THAT(MarkDirty(ctx_, dirty), IsOk());
    ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("d/f"), kChangedMode, 0),
                IsOk());
  }
  void LinkOnBacking(std::string_view from, std::string_view to) {
    ASSERT_THAT(
        BackingLinkat(DirFd::Cwd(), Path(from), DirFd::Cwd(), Path(to), 0),
        IsOk());
  }
};

// A removal that cannot read the object (EMFILE; its handle answers
// ESTALE) takes one link off the count, and with the last the row goes.
TEST_F(GoneRowsTest, ARemovalThatCannotReadTheObjectCountsItsLinkOff) {
  for (int err : {EMFILE, ESTALE}) {
    SCOPED_TRACE(err);
    std::string one = absl::StrCat("one", err);
    std::string two = absl::StrCat("two", err);
    WriteFile(Path(one));
    LinkOnBacking(one, two);
    if (err == EMFILE) Start();
    ASSERT_THAT(ForgetNegativeDentries(ctx_, kRootInode), IsOk());
    ASSERT_OK_AND_ASSIGN(InodeId id, LookedUpAndForgotten(one));
    ASSERT_THAT(LinksRecorded(id), IsOkAndHolds(2));
    OpenByHandleFailures() = {err};
    EXPECT_EQ(Unlink(kRootInode, one).error, 0);
    EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
    EXPECT_THAT(LinksRecorded(id), IsOkAndHolds(1));
    OpenByHandleFailures() = {err};
    EXPECT_EQ(Unlink(kRootInode, two).error, 0);
    EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
    EXPECT_FALSE(HasRow(id));
  }
}

// A delete the database refused is tried again at the next removal ...
TEST_F(GoneRowsTest, ARefusedDeleteIsTriedAgainAtTheNextRemoval) {
  WriteFile(Path("one"));
  WriteFile(Path("two"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId one, LookedUpAndForgotten("one"));
  {
    RefusedDeletes refused(db_);
    EXPECT_EQ(Unlink(kRootInode, "one").error, 0);
  }
  ASSERT_TRUE(HasRow(one));
  EXPECT_EQ(Unlink(kRootInode, "two").error, 0);
  EXPECT_FALSE(HasRow(one));
}

// ... unless the row of its nodeid is by then another object's, which came to
// the inode number.
TEST_F(GoneRowsTest, ARefusedDeleteIsNotTriedOnTheRowOfAnotherGeneration) {
  WriteFile(Path("one"));
  WriteFile(Path("two"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId one, LookedUpAndForgotten("one"));
  {
    RefusedDeletes refused(db_);
    EXPECT_EQ(Unlink(kRootInode, "one").error, 0);
  }
  ASSERT_THAT(
      db_.Exec(absl::StrCat(
          "UPDATE inodes SET fuse_gen = fuse_gen + 1 WHERE id = ", one)),
      IsOk());
  EXPECT_EQ(Unlink(kRootInode, "two").error, 0);
  EXPECT_TRUE(HasRow(one));
}

// ... or is gone already.
TEST_F(GoneRowsTest, ARefusedDeleteOfARowThatIsGoneIsNoFault) {
  WriteFile(Path("one"));
  WriteFile(Path("two"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId one, LookedUpAndForgotten("one"));
  {
    RefusedDeletes refused(db_);
    EXPECT_EQ(Unlink(kRootInode, "one").error, 0);
  }
  ASSERT_THAT(DeleteInode(ctx_, one), IsOk());
  AllLogCapture capture;
  EXPECT_EQ(Unlink(kRootInode, "two").error, 0);
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning, ""), 0)
      << capture.Dump();
  EXPECT_FALSE(HasRow(one));
}

// ... and at the stop, however often it was refused before.
TEST_F(GoneRowsTest, ARefusedDeleteIsTriedAgainAtTheStop) {
  WriteFile(Path("one"));
  WriteFile(Path("two"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId one, LookedUpAndForgotten("one"));
  {
    RefusedDeletes refused(db_);
    EXPECT_EQ(Unlink(kRootInode, "one").error, 0);
    AllLogCapture capture;
    EXPECT_EQ(Unlink(kRootInode, "two").error, 0);
    EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning,
                            "tried again at the next removal and at the stop"),
              1)
        << capture.Dump();
  }
  ASSERT_TRUE(HasRow(one));
  fs_->Destroy(request_);
  EXPECT_FALSE(HasRow(one));
}

// At each call on the source, whether `id` had its row or its removed record.
class HeldAtEachCall final : public ProtocolEvents {
 public:
  HeldAtEachCall(const Bookkeeping &fs, InodeId id) : fs_(fs), id_(id) {}
  void BackingCall(Context &ctx, std::string_view /*what*/,
                   absl::SourceLocation /*site*/) override {
    held.push_back(GetAttr(ctx, id_).ok() || fs_.IsRemoved(id_));
  }
  std::vector<bool> held;

 private:
  const Bookkeeping &fs_;
  InodeId id_;
};

// Once the delete of a removal has committed, the record answers for the
// nodeid that the kernel holds: it is kept before the refused deletes are
// tried again, whose calls on the source would else find neither row nor
// record.
// No proof, and none was tried: what is looked at is the order of a commit of a
// real database and of calls on a real source.
TEST_F(GoneRowsTest, ARemovedFileHasItsRecordDuringTheRetries) {
  WriteFile(Path("one"));
  WriteFile(Path("two"));
  Start();
  // Both held by the kernel: the retry reads "one" through the descriptor
  // held on it, and "two" gets a record.
  auto [first, first_entry] = Lookup(kRootInode, "one");
  ASSERT_EQ(first.error, 0);
  auto one = static_cast<InodeId>(first_entry.nodeid);
  auto [second, second_entry] = Lookup(kRootInode, "two");
  ASSERT_EQ(second.error, 0);
  auto two = static_cast<InodeId>(second_entry.nodeid);
  {
    RefusedDeletes refused(db_);
    EXPECT_EQ(Unlink(kRootInode, "one").error, 0);
  }
  HeldAtEachCall seen(fs_->bookkeeping(), two);
  observers_->Add(&seen);
  EXPECT_EQ(Unlink(kRootInode, "two").error, 0);
  observers_->Remove(&seen);
  EXPECT_FALSE(HasRow(one)) << "not tried again";
  EXPECT_FALSE(HasRow(two));
  EXPECT_TRUE(fs_->bookkeeping().IsRemoved(two));
  EXPECT_THAT(seen.held, AllOf(Not(IsEmpty()), Each(true)));
}

// So is the delete of a last release.
TEST_F(GoneRowsTest, ARefusedDeleteOfALastReleaseIsTriedAgain) {
  WriteFile(Path("one"));
  WriteFile(Path("two"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId one, Id("one"));
  auto [open, fh] = Open(one, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Unlink(kRootInode, "one").error, 0);
  {
    RefusedDeletes refused(db_);
    EXPECT_EQ(Release(one, fh).error, 0);
  }
  ASSERT_TRUE(HasRow(one));
  EXPECT_EQ(Unlink(kRootInode, "two").error, 0);
  EXPECT_FALSE(HasRow(one));
}

// So is the delete of an O_TMPFILE file's row after its create failed.
TEST_F(GoneRowsTest, ARefusedDeleteOfAFailedTmpfileIsTriedAgain) {
  WriteFile(Path("one"));
  Start();
  {
    RefusedDeletes refused(db_);
    ASSERT_THAT(
        db_.Exec("CREATE TEMP TRIGGER refuse_held BEFORE INSERT ON "
                 "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
        IsOk());
    EXPECT_NE(Tmpfile(kRootInode, O_RDWR).reply.error, 0);
    ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
  }
  ASSERT_THAT(InodeRows(db_), IsOkAndHolds(2));  // The root's and the file's.
  EXPECT_EQ(Unlink(kRootInode, "one").error, 0);
  EXPECT_THAT(InodeRows(db_), IsOkAndHolds(1));
}

// A program that holds a removed file by an O_PATH descriptor stats it as
// natively, whether the delete of its row was refused, refused again, or made
// at a retry (row F3230): the only descriptor that reaches the file is kept.
TEST_F(GoneRowsTest, ARefusedDeleteKeepsWhatReachesTheFile) {
  for (std::string_view name : {"one", "two", "three", "four"}) {
    WriteFile(Path(name));
  }
  Start();
  {
    SCOPED_TRACE("at its last release");
    RemoveWithRefusedDeletes("one", "two", /*opened=*/true);
  }
  SCOPED_TRACE("at its removal");
  RemoveWithRefusedDeletes("three", "four", /*opened=*/false);
}

// Once the kernel has forgotten it, nothing keeps the file's space, and the
// next removal still deletes the row.
TEST_F(GoneRowsTest, AForgetLetsGoOfAFileWhoseDeleteWasRefused) {
  WriteFile(Path("one"));
  WriteFile(Path("two"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "one");
  ASSERT_EQ(lookup.error, 0);
  auto one = static_cast<InodeId>(entry.nodeid);
  {
    RefusedDeletes refused(db_);
    EXPECT_EQ(Unlink(kRootInode, "one").error, 0);
    EXPECT_THAT(OpenNode(ctx_, request_, one, O_PATH | O_NOFOLLOW), IsOk());
    Forget(one, 1);
    EXPECT_THAT(OpenNode(ctx_, request_, one, O_PATH | O_NOFOLLOW).status(),
                Not(IsOk()));
    ASSERT_TRUE(HasRow(one));
  }
  EXPECT_EQ(Unlink(kRootInode, "two").error, 0);
  EXPECT_FALSE(HasRow(one));
}

// The removal of an open file's last name, which its descriptor cannot be read
// for: the count goes to 0 and the row stays, for the last release.
TEST_F(GoneRowsTest, AnOpenFileThatCannotBeReadKeepsItsRowUntilItsRelease) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  // Phase 3 reads the directory, then the file.
  struct FailTheSecondStatxAfterTheUnlink {
    std::string path;
    int left = 2;
    void operator()() {
      bool there = BackingOpenat(DirFd::Cwd(), path, O_PATH | O_CLOEXEC).ok();
      if (!there && --left == 0) {
        StatxFailure() = EIO;
        return;
      }
      StatxHook() = std::move(*this);
    }
  };
  StatxHook() = FailTheSecondStatxAfterTheUnlink{.path = Path("f")};
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  EXPECT_FALSE(StatxHook()) << "the file was not read";
  EXPECT_THAT(LinksRecorded(f), IsOkAndHolds(0));
  EXPECT_EQ(Release(f, fh).error, 0);
  EXPECT_FALSE(HasRow(f));
}

// The probe itself finds an object gone whose handle still opens it: with no
// link left (another program has it open), or another object's now.
TEST_F(GoneRowsTest, TheProbeForgetsAnUnlinkedAndAReplacedObject) {
  SetUpTree();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor held,
      BackingOpenat(DirFd::Cwd(), Path("d/f"), O_RDONLY | O_CLOEXEC));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d/f"), 0), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr g, GetAttr(ctx_, g_));
  FakeInodeNumbers()[g.backing_ino] = g.backing_ino + 1;
  InodeId dirty[] = {f_, g_};
  ASSERT_THAT(MarkDirty(ctx_, dirty), IsOk());
  AllLogCapture capture;
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_FALSE(HasRow(f_));
  EXPECT_FALSE(HasRow(g_));
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo,
                          "recovery: probed 2 recovered rows, 2 gone"),
            1)
      << capture.Dump();
}

// A crash between an unlink and its phase 3 leaves the row of the object that
// is gone: its handle says ESTALE, as one of a live file does that the disk
// cannot read, and that one's works again later. Nothing is served from it: no
// name leads to it, and a request by its handle is told ESTALE.
TEST_F(GoneRowsTest, ACutRemovalLeavesARowThatServesNothing) {
  SetUpTree();
  for (std::string_view boot : {"boot", "another boot"}) {
    SCOPED_TRACE(boot);
    ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
    if (boot == "boot") {
      ASSERT_THAT(CrashInRemoval(d_, "f", f_), IsOk());
      ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d/f"), 0), IsOk());
    }
    ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
    SyncfsHook() = [] {};
    auto then = [&](Context &ctx) {
      EXPECT_TRUE(SyncfsHook()) << "the start synced";
      SyncfsHook() = {};
      EXPECT_THAT(LookupOrPopulate(ctx, request_, d_, "f"),
                  IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));
      EXPECT_EQ(StatusToErrno(StatNode(ctx, request_, f_).status()), ESTALE);
    };
    ASSERT_THAT(Restart(boot, then), IsOk());
    ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f_));
    EXPECT_FALSE(attr.valid);
    EXPECT_THAT(HasMutationMark(ctx_, f_), IsOkAndHolds(true));
  }
}

// A live file whose handle says ESTALE for a while, as the disk cannot read it
// at the start: its row stays, with its handle and the mark of its change, and
// it is served as it is once it can be read.
TEST_F(GoneRowsTest, ALiveFileNotReadAtTheStartKeepsItsHandle) {
  SetUpTree();
  for (std::string_view boot : {"boot", "another boot"}) {
    SCOPED_TRACE(boot);
    CrashInAChangeOfF();
    OpenByHandleFailures() = {ESTALE};
    auto then = [&](Context &ctx) {
      EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
      ASSERT_THAT(RefreshAttrs(ctx, request_, f_), IsOk());
      ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx, f_));
      EXPECT_EQ(attr.st.st_mode & ALLPERMS, kChangedMode);
      EXPECT_THAT(LookupOrPopulate(ctx, request_, d_, "f"),
                  IsOkAndHolds(Field(&LookupResult::id, f_)));
    };
    ASSERT_THAT(Restart(boot, then), IsOk());
    EXPECT_THAT(HasMutationMark(ctx_, f_), IsOkAndHolds(true));
  }
}

// What a start after a crash costs: one open by handle for each dirty row whose
// object is gone, and no sync of the backing.
TEST_F(GoneRowsTest, AStartOpensEachRowOnceAndSyncsNothing) {
  constexpr int kGone = 9;
  auto name = [](int i) { return absl::StrCat("gone", i); };
  for (int i = 0; i < kGone; ++i) WriteFile(Path(name(i)));
  SetUpTree();
  std::vector<InodeId> dirty;
  for (int i = 0; i < kGone; ++i) {
    ASSERT_OK_AND_ASSIGN(InodeId id, Id(name(i)));
    dirty.push_back(id);
    ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path(name(i)), 0), IsOk());
  }
  ASSERT_THAT(MarkDirty(ctx_, dirty), IsOk());
  for (std::string_view boot : {"same", "next"}) {
    SCOPED_TRACE(boot);
    ASSERT_THAT(SetBootId(db_, "same"), IsOk());
    ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
    // Each open takes one of them, and 0 fails none.
    constexpr size_t kSpare = 5;
    OpenByHandleFailures().assign(kGone + kSpare, 0);
    SyncfsHook() = [] { ADD_FAILURE() << "a sync"; };
    ASSERT_THAT(Restart(boot), IsOk());
    SyncfsHook() = {};
    EXPECT_THAT(OpenByHandleFailures(), SizeIs(kSpare));
  }
}

// A new file with the gone one's inode number is another.
TEST_F(GoneRowsTest, ANewObjectWithTheNumberIsAnother) {
  SetUpTree();
  ASSERT_OK_AND_ASSIGN(CachedAttr gone, GetAttr(ctx_, f_));
  ASSERT_THAT(CrashInRemoval(d_, "f", f_), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d/f"), 0), IsOk());
  WriteFile(Path("d/new"));
  ASSERT_EQ(InoOf(Path("d/new")), gone.backing_ino)
      << "ext4 reuses the freed inode number";
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_THAT(CachedLookup(ctx_, d_, "new"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f_));
  EXPECT_NE(attr.fuse_gen, gone.fuse_gen);
}

// A name the start looked up and could not record stays unknown, though it was
// found absent: it counts as not read, and no request was answered.
TEST_F(GoneRowsTest, ANameTheRereadCannotRecordCountsAsNotRead) {
  WriteFile(Path("missing"));
  SetUpTree();
  ASSERT_OK_AND_ASSIGN(InodeId missing, Id("missing"));
  ASSERT_THAT(CrashInRemoval(d_, "f", f_), IsOk());
  ASSERT_THAT(MarkDirty(ctx_, {{missing}}), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("missing"), 0), IsOk());
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_absent BEFORE UPDATE ON "
                       "dentries WHEN NEW.state = 'absent' "
                       "BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  AllLogCapture log;
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_EQ(log.Count(absl::LogSeverity::kInfo, ", 1 parts could not be read"),
            1)
      << log.Dump();
  EXPECT_EQ(log.Count(absl::LogSeverity::kError, "answered with"), 0)
      << log.Dump();
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_absent"), IsOk());
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "missing"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
}

// So does a listing it read again but for a name, a subvolume that cannot be
// identified.
TEST_F(GoneRowsTest, AListingWithANameLeftUnknownCountsAsNotRead) {
  SetUpTree();
  ASSERT_THAT(List(d_, false), IsOk());
  ASSERT_THAT(CrashInRemoval(d_, "f", f_), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/mp"), 0755), IsOk());
  FakeSubvolume("d/mp");
  FsIoctl() = {.enabled = true,
               .cmd = static_cast<uint32_t>(BTRFS_IOC_GET_SUBVOL_INFO),
               .err = EIO};
  AllLogCapture log;
  absl::Status restarted = Restart("boot");
  FsIoctl() = {};
  ASSERT_THAT(restarted, IsOk());
  EXPECT_EQ(log.Count(absl::LogSeverity::kInfo, ", 1 parts could not be read"),
            1)
      << log.Dump();
  EXPECT_THAT(CachedLookup(ctx_, d_, "f"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
  EXPECT_THAT(CachedLookup(ctx_, d_, "mp"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
}

// A file that was open when it was removed: its row says no link and no name.
// The power fails, and the removal is undone. The count is of the last boot, so
// it deletes no row, whether a mark is left or not, now or at a later start.
TEST_F(GoneRowsTest, ARemovalThatAPowerLossUndidKeepsTheRow) {
  SetUpTree();
  ASSERT_THAT(SetBootId(db_, "boot0"), IsOk());
  int boot = 0;
  for (bool dirty : {true, false}) {
    SCOPED_TRACE(dirty);
    ASSERT_THAT(MarkUnknown(ctx_, d_, {{"f"}}), IsOk());
    ASSERT_THAT(
        db_.Exec(absl::StrCat("UPDATE inodes SET nlink = 0 WHERE id = ", f_)),
        IsOk());
    ASSERT_THAT(db_.Exec("DELETE FROM dirty"), IsOk());
    InodeId ids[] = {f_};
    if (dirty) ASSERT_THAT(MarkDirty(ctx_, ids), IsOk());
    std::string next = absl::StrCat("boot", ++boot);
    ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
    ASSERT_THAT(Restart(next), IsOk());
    ASSERT_TRUE(HasRow(f_));
    ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
    ASSERT_THAT(Restart(next,
                        [&](Context &ctx) {
                          EXPECT_THAT(RefreshAttrs(ctx, request_, f_), IsOk());
                        }),
                IsOk());
    EXPECT_THAT(LinksRecorded(f_), IsOkAndHolds(1));
    EXPECT_THAT(LookupOrPopulate(ctx_, request_, d_, "f"),
                IsOkAndHolds(Field(&LookupResult::id, f_)));
  }
}

// SOURCE mounted anew on the same boot: the filesystem's last writes may have
// been lost with the old mount, and the removal with them.
TEST_F(GoneRowsTest, ACountFromAnotherMountOnThisBootDeletesNoRow) {
  SetUpTree();
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetMountId(db_, mount_id_ + 1), IsOk());
  ASSERT_THAT(MarkUnknown(ctx_, d_, {{"f"}}), IsOk());
  ASSERT_THAT(
      db_.Exec(absl::StrCat("UPDATE inodes SET nlink = 0 WHERE id = ", f_)),
      IsOk());
  ASSERT_THAT(db_.Exec("DELETE FROM dirty"), IsOk());
  ASSERT_THAT(SetCleanShutdown(db_, true), IsOk());
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_TRUE(HasRow(f_));
}

// A directory that cannot be read, with a file in it that cannot be either:
// their names lead to the same rows once they can.
TEST_F(GoneRowsTest, ADirectoryNotReadKeepsItsRowAndWhatItHolds) {
  SetUpTree();
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(CrashInRemoval(e_, "g", g_), IsOk());
  OpenByHandleFailures() = {ESTALE, ESTALE};  // e's probe, then g's.
  auto then = [&](Context &ctx) {
    EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
    EXPECT_THAT(LookupOrPopulate(ctx, request_, d_, "e"),
                IsOkAndHolds(Field(&LookupResult::id, e_)));
    EXPECT_THAT(LookupOrPopulate(ctx, request_, e_, "g"),
                IsOkAndHolds(Field(&LookupResult::id, g_)));
  };
  ASSERT_THAT(Restart("another boot", then), IsOk());
}

// A probe that fails says nothing: the row stays, dirty, and the next start
// finds the object with no link left (another program has it open).
TEST_F(GoneRowsTest, ARowWhoseProbeFailedIsDecidedLater) {
  SetUpTree();
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor held,
      BackingOpenat(DirFd::Cwd(), Path("d/f"), O_RDONLY | O_CLOEXEC));
  ASSERT_THAT(CrashInRemoval(d_, "f", f_), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d/f"), 0), IsOk());
  OpenByHandleFailures() = {0, EMFILE};  // d's probe, then f's.
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
  ASSERT_TRUE(HasRow(f_));
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_FALSE(HasRow(f_));
}

// A LINK gives an unnamed O_TMPFILE file its first name, and the daemon dies
// after its phase 1. If the link never happened, the row goes at the next
// start, as before the LINK; if it did, the row stays.
TEST_F(GoneRowsTest, ACutLinkOfAnUnnamedFileLeavesNoRowOfAGoneOne) {
  AssertMayWaitForDisk();
  Start();
  Created unnamed = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(unnamed.reply.error, 0);
  Created linked = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(linked.reply.error, 0);
  for (InodeId id : {unnamed.id, linked.id}) {
    ASSERT_OK_AND_ASSIGN(Mutation phase1, BeginLink(ctx_, id, kRootInode,
                                                    absl::StrCat("n", id)));
    phase1.End();  // In memory only: the database keeps phase 1 alone.
  }
  Credentials root{.uid = 0, .gid = 0, .groups = {}, .capabilities = {}};
  ASSERT_THAT(LinkAt(ctx_, request_, BeginGuardsOnly(ctx_, {}), root, linked.id,
                     kRootInode, absl::StrCat("n", linked.id)),
              IsOk());
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  // The dead daemon's descriptors are this process's, so that the handle of
  // `unnamed` still opens it, with no link.
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_FALSE(HasRow(unnamed.id));
  EXPECT_TRUE(HasRow(linked.id));
}

// A LINK of a file whose row's delete was refused (its last release, of an
// O_TMPFILE file that something else keeps open): it has a name now, and the
// next removal must not delete the row.
TEST_F(GoneRowsTest, ALinkEndsTheRetryOfARefusedDelete) {
  WriteFile(Path("other"));
  Start();
  Created unnamed = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(unnamed.reply.error, 0);
  ASSERT_OK_AND_ASSIGN(FileDescriptor kept, OpenNode(ctx_, request_, unnamed.id,
                                                     O_RDONLY | O_CLOEXEC));
  {
    RefusedDeletes refused(db_);
    EXPECT_EQ(Release(unnamed.id, unnamed.fh).error, 0);
  }
  ASSERT_TRUE(HasRow(unnamed.id));
  ASSERT_EQ(LinkEntry(unnamed.id, kRootInode, "named").first.error, 0);
  EXPECT_EQ(Unlink(kRootInode, "other").error, 0);
  EXPECT_TRUE(HasRow(unnamed.id));
}

// Nor is a refused delete tried again that a later release made: the file may
// have been linked since, and its row is a named file's ...
TEST_F(GoneRowsTest, ADeleteThatWorkedIsNotTriedAgainAtTheNextRemoval) {
  WriteFile(Path("other"));
  Start();
  InodeId id = 0;
  ASSERT_NO_FATAL_FAILURE(LinkAfterADeleteThatWorkedAtLast(id));
  EXPECT_EQ(Unlink(kRootInode, "other").error, 0);
  EXPECT_TRUE(HasRow(id));
}

// ... nor at the stop: a mapping may store to the file through the dead mount
// (an open of the backing file stands for one), so the next start needs the
// row and its written hold.
TEST_F(GoneRowsTest, ADeleteThatWorkedIsNotTriedAgainAtTheStop) {
  Start();
  InodeId id = 0;
  ASSERT_NO_FATAL_FAILURE(LinkAfterADeleteThatWorkedAtLast(id));
  ASSERT_OK_AND_ASSIGN(FileDescriptor mapping,
                       BackingOpenat(DirFd::Cwd(), Path("named"), O_RDWR));
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_TRUE(HasRow(id));
  EXPECT_THAT(HeldWritten(id), IsOkAndHolds(Optional(true)));
}

// With every recovered object read, the start syncs nothing.
TEST_F(GoneRowsTest, AStartThatReadsEveryObjectSyncsNothing) {
  SetUpTree();
  CrashInAChangeOfF();
  SyncfsHook() = [] {};
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_TRUE(SyncfsHook()) << "the start synced";
  EXPECT_TRUE(HasRow(f_));
}

// A start after an orderly stop looks for no such row, although it carries
// dirty rows: it recovers none, and reads nothing for it.
TEST_F(GoneRowsTest, AStartThatCarriesDirtyRowsLooksForNoGoneRow) {
  SetUpTree();
  ASSERT_THAT(Restart("boot"), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d/f"), 0), IsOk());
  ASSERT_THAT(SetNegative(ctx_, d_, "f"), IsOk());
  InodeId dirty[] = {g_};
  ASSERT_THAT(MarkDirty(ctx_, dirty), IsOk());
  ASSERT_THAT(SetCleanShutdown(db_, true), IsOk());
  CostCounter counter;  // Restart took counter_ off.
  observers_->Add(&counter);
  AllLogCapture capture;
  ASSERT_THAT(Restart("boot"), IsOk());
  observers_->Remove(&counter);
  // The statement steps of such a start before row F3078, and six of row
  // F3061's (one for the failures no program was told of; two looks at the
  // oldest rows, three steps each, for one at them all), and two for the names
  // of mountpoints= that the last start had, and this one, and two for how
  // the mounts of SOURCE that the two starts found map ids, and one for whether
  // the cache had rows with no name (cache_state.unnamed_rows), and one for
  // whether it still owes a sync, so was made now (cache_state.made_on_boot). A
  // step more may read the cache's disk, which may sleep.
  constexpr int64_t kSteps = 42;
  EXPECT_EQ(counter.counts().steps, kSteps);
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo,
                          "1 dirty entries carried as they are"),
            1)
      << capture.Dump();
  EXPECT_TRUE(HasRow(f_));
}

// A refused delete is not tried again of a file that got a name behind dcfs
// since. While its link count cannot be read the delete waits.
TEST_F(GoneRowsTest, ARefusedDeleteOfAFileLinkedOutsideIsNotTriedAgain) {
  for (std::string_view name : {"one", "two"}) WriteFile(Path(name));
  Start();
  Created unnamed = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(unnamed.reply.error, 0);
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor outside,
      OpenNode(ctx_, request_, unnamed.id, O_PATH | O_NOFOLLOW));
  {
    RefusedDeletes refused(db_);
    ASSERT_EQ(Release(unnamed.id, unnamed.fh).error, 0);
  }
  ASSERT_TRUE(HasRow(unnamed.id));
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, OpenNode(ctx_, request_, kRootInode,
                                                     O_RDONLY | O_DIRECTORY));
  ASSERT_THAT(BackingLinkat(outside, "", root, "named", AT_EMPTY_PATH), IsOk());
  auto [lookup, entry] = Lookup(kRootInode, "named");
  ASSERT_EQ(lookup.error, 0);
  ASSERT_EQ(static_cast<InodeId>(entry.nodeid), unnamed.id);
  {
    AtBackingCall stat("StatFd", [](int /*n*/) { StatxFailure() = EIO; });
    observers_->Add(&stat);
    EXPECT_EQ(Unlink(kRootInode, "one").error, 0);
    observers_->Remove(&stat);
    EXPECT_TRUE(HasRow(unnamed.id));
  }
  EXPECT_EQ(Unlink(kRootInode, "two").error, 0);
  EXPECT_TRUE(HasRow(unnamed.id));
  EXPECT_THAT(HeldWritten(unnamed.id), IsOkAndHolds(Optional(true)));
}

// An NFS client's handle that a cache made before this one gave out: the LOOKUP
// of "." on a nodeid with no row. SOURCE is a directory inside its filesystem,
// as TEST_TMPDIR holds it.
class HandleOfNoRowTest : public DirCacheFSTest {
 protected:
  static InodeId IdOf(const std::string &path) {
    return static_cast<InodeId>(kDerivedNodeidBase + InoOf(path));
  }
  // Beside SOURCE.
  std::string Outside() const { return absl::StrCat(source_, "_outside"); }
  bool IsKnown(InodeId id) {
    absl::StatusOr<bool> known = KnownOutside(ctx_, id);
    EXPECT_THAT(known, IsOk());
    return known.ok() && *known;
  }
};

// The file may be one outside SOURCE, which changes with no request: until the
// cache has a name for it, what is shown is asked of the source each time.
TEST_F(HandleOfNoRowTest, AFileIsNotCachedUntilANameLeadsToIt) {
  WriteFile(Path("f"), "one");
  Start();
  InodeId f = IdOf(Path("f"));
  auto [dot, entry] = Lookup(f, ".");
  ASSERT_EQ(dot.error, 0);
  EXPECT_EQ(static_cast<InodeId>(entry.nodeid), f);
  EXPECT_EQ(entry.attr.size, 3U);
  EXPECT_EQ(entry.attr_valid, 0U);
  EXPECT_FALSE(IsKnown(f));
  EXPECT_THAT(GetUnnamedRows(db_), IsOkAndHolds(true));

  AppendToFile(Path("f"), " two");
  EXPECT_EQ(Getattr(f).second.size, 7U);
  EXPECT_EQ(Getxattr(f, "user.k").error, -ENODATA);
  constexpr std::array<uint8_t, 1> kValue = {'v'};
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.k", kValue, 0), IsOk());
  EXPECT_EQ(Getxattr(f, "user.k").error, 0);
  EXPECT_FALSE(IsKnown(f));

  auto [named, by_name] = Lookup(kRootInode, "f");
  ASSERT_EQ(named.error, 0);
  EXPECT_EQ(by_name.nodeid, entry.nodeid);
  EXPECT_EQ(by_name.generation, entry.generation);
  EXPECT_GT(by_name.attr_valid, 0U);
  EXPECT_TRUE(IsKnown(f));
  EXPECT_THAT(Dirty(), Contains(f)) << "the last change may not be durable";
  Forget(f, 2);
}

// What the next start knows of such a row.
TEST_F(HandleOfNoRowTest, TheNextStartKeepsAFileWithNoNameUnknown) {
  WriteFile(Path("f"), "one");
  Start();
  InodeId f = IdOf(Path("f"));
  ASSERT_EQ(Lookup(f, ".").first.error, 0);
  Forget(f, 1);
  auto still_unknown = [&](Context &ctx) {
    EXPECT_TRUE(ctx.unnamed_rows);
    ASSERT_THAT(RefreshAttrs(ctx, request_, f), IsOk());
    EXPECT_THAT(KnownOutside(ctx, f), IsOkAndHolds(false));
  };
  ASSERT_THAT(Restart("boot", still_unknown), IsOk());
}

// A directory's ".." tells that it is below SOURCE, so it is recorded at once.
TEST_F(HandleOfNoRowTest, ADirectoryIsCachedAtOnce) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/f"));
  Start();
  InodeId d = IdOf(Path("d"));
  auto [dot, entry] = Lookup(d, ".");
  ASSERT_EQ(dot.error, 0);
  EXPECT_GT(entry.attr_valid, 0U);
  EXPECT_TRUE(IsKnown(d));
  EXPECT_THAT(Dirty(), Contains(d));
  EXPECT_THAT(GetUnnamedRows(db_), IsOkAndHolds(false));
  EXPECT_THAT(List(d, /*plus=*/false), IsOkAndHolds(Contains("f")));
  auto [up, up_entry] = Lookup(d, "..");
  ASSERT_EQ(up.error, 0);
  EXPECT_EQ(up_entry.nodeid, static_cast<uint64_t>(kRootInode));
  Forget(d, 1);
}

// The kernel asks only of a symlink (vfs_readlink, get_link). No proof gives
// this its coverage, tried: //tools/parser_proof:request_readlink_proof_test
// proves it for any type, and the coverage build runs no proof. ELIBBAD is any
// internal error (StatusToErrno).
TEST_F(HandleOfNoRowTest, AReadlinkOfAFileIsRefused) {
  WriteFile(Path("f"), "one");
  Start();
  auto [found, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(found.error, 0);
  EXPECT_EQ(Send(FUSE_READLINK, entry.nodeid, "").error, -ELIBBAD);
}

TEST_F(HandleOfNoRowTest, ASymlinkIsRead) {
  ASSERT_THAT(BackingSymlinkat("target", DirFd::Cwd(), Path("s")), IsOk());
  Start();
  InodeId s = IdOf(Path("s"));
  ASSERT_EQ(Lookup(s, ".").first.error, 0);
  EXPECT_EQ(Send(FUSE_READLINK, static_cast<uint64_t>(s), "").payload,
            "target");
  Forget(s, 1);
}

// A file outside SOURCE is served, as an export of a directory of the disk
// itself serves it, and nothing of it is kept until a LINK gives it a name.
TEST_F(HandleOfNoRowTest, AFileOutsideSourceIsCachedOnceItIsLinkedIn) {
  WriteFile(Outside(), "one");
  Start();
  InodeId f = IdOf(Outside());
  ASSERT_EQ(Lookup(f, ".").first.error, 0);
  AppendToFile(Outside(), " two");
  EXPECT_EQ(Getattr(f).second.size, 7U);
  EXPECT_FALSE(IsKnown(f));

  auto [linked, entry] = LinkEntry(f, kRootInode, "in");
  ASSERT_EQ(linked.error, 0);
  EXPECT_EQ(static_cast<InodeId>(entry.nodeid), f);
  EXPECT_EQ(Getattr(f).second.size, 7U);
  EXPECT_TRUE(IsKnown(f));
  EXPECT_THAT(Dirty(), Contains(f));
  Forget(f, 2);
}

// Removed natively while the kernel has it: nothing says that it is there.
TEST_F(HandleOfNoRowTest, AFileOutsideSourceThatIsRemovedIsStale) {
  WriteFile(Outside(), "one");
  Start();
  InodeId f = IdOf(Outside());
  ASSERT_EQ(Lookup(f, ".").first.error, 0);
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Outside(), 0), IsOk());
  EXPECT_EQ(Getattr(f).first.error, -ESTALE);
  Forget(f, 1);
}

TEST_F(HandleOfNoRowTest, WhatNoObjectBelowSourceHasIsStale) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Outside(), 0755), IsOk());
  WriteFile(Path("gone"));
  InodeId gone = IdOf(Path("gone"));
  Start();
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("gone"), 0), IsOk());
  constexpr InodeId kOlderNodeid = 77;
  std::vector<std::pair<std::string_view, InodeId>> stale = {
      {"the root by its number", IdOf(source_)},
      {"a directory outside", IdOf(Outside())},
      {"the directory SOURCE is in", IdOf(Path(".."))},
      {"a removed file", gone},
      {"a number past ext4's", static_cast<InodeId>(kSubvolumeNodeidBase - 1)},
      {"a nodeid of an older dcfs", kOlderNodeid}};
  for (const auto &[what, id] : stale) {
    SCOPED_TRACE(what);
    EXPECT_EQ(Lookup(id, ".").first.error, -ESTALE);
    EXPECT_THAT(GetAttr(ctx_, id).status(),
                StatusIs(absl::StatusCode::kNotFound));
  }
}

// A program has it open on the backing, whose handle still opens it.
TEST_F(HandleOfNoRowTest, AFileWithNoLinkLeftIsStale) {
  WriteFile(Path("open"));
  Start();
  InodeId open = IdOf(Path("open"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       BackingOpenat(DirFd::Cwd(), Path("open"), O_RDONLY));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("open"), 0), IsOk());
  EXPECT_EQ(Lookup(open, ".").first.error, -ESTALE);
}

// A handle of a cache on ext4 whose tree was copied to tmpfs, say.
TEST_F(HandleOfNoRowTest, WhereNodeidsCountUpNoInodeIsAskedFor) {
  WriteFile(Path("f"));
  Start();
  std::optional<HandleFormat> format =
      std::exchange(ctx_.filesystem.handle_format, std::nullopt);
  EXPECT_EQ(Lookup(IdOf(Path("f")), ".").first.error, -ESTALE);
  ctx_.filesystem.handle_format = format;
}

// The root's handle says which btrfs subvolume to ask in.
TEST_F(HandleOfNoRowTest, WithARootHandleThatIsNoneItIsAnError) {
  WriteFile(Path("f"));
  Start();
  ASSERT_THAT(db_.Exec("UPDATE inodes SET handle = x'01' WHERE id = 1"),
              IsOk());
  EXPECT_EQ(Lookup(IdOf(Path("f")), ".").first.error, -EINVAL);
}

// Only that LOOKUP is compared with the handle's generation.
TEST_F(HandleOfNoRowTest, EveryOtherRequestIsStale) {
  WriteFile(Path("f"));
  Start();
  EXPECT_EQ(Getattr(IdOf(Path("f"))).first.error, -ESTALE);
  EXPECT_EQ(Open(IdOf(Path("f")), O_RDONLY).first.error, -ESTALE);
  EXPECT_EQ(Setxattr(IdOf(Path("f")), "user.k", "v").error, -ESTALE);
}

}  // namespace
}  // namespace dcfs
