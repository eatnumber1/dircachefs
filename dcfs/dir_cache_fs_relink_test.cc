// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A LINK of an object with no name left, whose row DirCacheFS gives back or,
// when it cannot record it, remembers until a later request can.

#include <endian.h>
#include <fcntl.h>
#include <linux/fuse.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/base/log_severity.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/types/source_location.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"
#include "dcfs/testonly/fs_faults.h"
#include "dcfs/testonly/invariant_checker.h"
#include "dcfs/testonly/observers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "sqlite3.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Optional;
using ::testing::UnorderedElementsAre;

// The retired file's link whose relink statx fails replies the row's last
// attributes with no attribute timeout, as the kernel is to ask again.
TEST_F(DirCacheFSTest, ALinkWhoseRelinkStatxFailsRepliesWithNoTimeout) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  AllLogCapture log;
  auto [reply, entry] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_EQ(reply.error, 0) << "the link happened on the backing";
  EXPECT_EQ(entry.attr_valid, 0u);
  EXPECT_EQ(entry.attr_valid_nsec, 0u);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError,
                      "Link: the backing change happened, but recording it"),
            1)
      << log.Dump();
}

// Row F1632: that link leaves the file no row and its new name unknown,
// while the kernel holds the file's nodeid (through the tmpfile's
// descriptor) after it dropped the name's dentry. A LOOKUP of the name
// finds the object a removed record holds and gives the nodeid its row
// back, with its generation: one backing file, one nodeid, never a second.
TEST_F(DirCacheFSTest, ALookupAfterAnUnrecordedRelinkKeepsTheNodeid) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Closed, no name: retired.
  StatxFailure() = EIO;
  auto [link, linked] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_EQ(link.error, 0) << "the link happened on the backing";
  ASSERT_EQ(linked.nodeid, static_cast<uint64_t>(tmp.id));
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "its record failed";
  auto [lookup, entry] = Lookup(kRootInode, "t");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(entry.nodeid, static_cast<uint64_t>(tmp.id)) << "its own nodeid";
  EXPECT_EQ(entry.generation, linked.generation);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id))
      << "the row answers for it again";
  EXPECT_FALSE(fs_->IsUnnamedTmpfile(tmp.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_EQ(attr.backing_ino, InoOf(Path("t")));
  EXPECT_EQ(attr.fuse_gen, linked.generation);
  // A relinked object is a written file (formal/kcache.tla's
  // RelinkWritten): its row unknown until its last FORGET, so a store
  // through a mapping that outlived its writer (here a write behind dcfs
  // stands in for it) is what a stat serves.
  EXPECT_FALSE(attr.valid);
  EXPECT_EQ(fs_->bookkeeping().WrittenEntries(), 1u);
  AppendToFile(Path("t"), "stored");
  auto [getattr, served] = Getattr(tmp.id);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(served.size, 6u);
}

// The other roads by which a request resolves the name a failed record
// left unknown (phase 1 left it so: LookupOrPopulate goes to the backing)
// and so gives the object its row back (UpsertInode's reinstatement): a
// RENAME of the name, here while a writer reopened
// through the record's descriptor is open. The row comes back unknown and
// dirty for a mutation, the object a written file once settled, and a stat
// after more writes serves the current size.
class UnrecordedRelinkRoadTest : public DirCacheFSTest {
 protected:
  // A removed O_TMPFILE file, reopened for writing, linked as "t" with the
  // record failing; returns its id and the writer's handle.
  // The checker's findings are recorded, not fatal (main's code has one:
  // the writer of a reinstated object not in written_), and each test
  // expects none.
  std::pair<InodeId, uint64_t> RelinkUnrecorded() {
    checker_->RecordViolations(true);
    Created tmp = Tmpfile(kRootInode, O_RDWR);
    EXPECT_EQ(tmp.reply.error, 0);
    EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Retired: removed.
    auto [rw, rw_fh] = Open(tmp.id, O_RDWR);
    EXPECT_EQ(rw.error, 0);
    StatxFailure() = EIO;
    EXPECT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, 0);
    EXPECT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "its record failed";
    return {tmp.id, rw_fh};
  }
};

TEST_F(UnrecordedRelinkRoadTest, ARenameOfTheNameGivesTheRowBackWritten) {
  Start();
  auto [id, rw_fh] = RelinkUnrecorded();
  ASSERT_THAT(SyncWhole(ctx_), IsOk());  // The link's marks cleared.
  ASSERT_EQ(Rename(kRootInode, "t", kRootInode, "u").error, 0);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(id)) << "settled";
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, id));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(Dirty(), Contains(id));
  EXPECT_TRUE(fs_->bookkeeping().IsWritten(id));
  AppendToFile(Path("u"), "written");
  auto [getattr, served] = Getattr(id);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(served.size, 7u);
  EXPECT_EQ(Release(id, rw_fh).error, 0);
  EXPECT_THAT(checker_->violations(), IsEmpty());
}

// The same LOOKUP after a sync point has cleared the link's mark of the
// parent: the row it gives back is dirty for a mutation all the same (a
// relinked object's row is a created one's: ReinstateInode), since a power
// loss may keep the row and lose the link; the start then checks it.
TEST_F(DirCacheFSTest, ALookupAfterAnUnrecordedRelinkMarksTheRowDirty) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "its record failed";
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(Dirty(), IsEmpty());
  auto [lookup, entry] = Lookup(kRootInode, "t");
  ASSERT_EQ(lookup.error, 0);
  ASSERT_EQ(entry.nodeid, static_cast<uint64_t>(tmp.id));
  EXPECT_THAT(Dirty(), Contains(tmp.id));
}

// The same LOOKUP when the transaction that gave the row back is rolled
// back (here at the name's dentry, after the row's insert): the removed
// record still answers for the nodeid, and the next LOOKUP gives the row
// back.
TEST_F(DirCacheFSTest, ARolledBackRowOfAnUnrecordedRelinkKeepsItsRecord) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  for (std::string_view op : {"INSERT", "UPDATE"}) {
    ASSERT_THAT(db_.Exec(absl::StrCat(
                    "CREATE TEMP TRIGGER no_present_", op, " BEFORE ", op,
                    " ON dentries WHEN NEW.state = "
                    "'present' BEGIN SELECT RAISE(ABORT, 'cache "
                    "full'); END")),
                IsOk());
  }
  EXPECT_NE(Lookup(kRootInode, "t").first.error, 0) << "nothing recorded";
  for (std::string_view op : {"INSERT", "UPDATE"}) {
    ASSERT_THAT(db_.Exec(absl::StrCat("DROP TRIGGER no_present_", op)), IsOk());
  }
  EXPECT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id))
      << "the record answers for it";
  EXPECT_THAT(GetAttr(ctx_, tmp.id).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(Lookup(kRootInode, "t").second.nodeid,
            static_cast<uint64_t>(tmp.id));
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
}

// The same name put back by a READDIR, which replies no entry: the record
// goes at the request's end (SettleReinstated), so that the last FORGET
// finds no record to give a row and logs nothing.
TEST_F(DirCacheFSTest, AReaddirAfterAnUnrecordedRelinkLetsTheRecordGo) {
  Start();
  ASSERT_THAT(List(kRootInode, /*plus=*/false), IsOk());
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  auto [link, linked] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_EQ(link.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  // (It probes the name, whose row a mutation made unknown.)
  EXPECT_THAT(List(kRootInode, /*plus=*/false), IsOkAndHolds(Contains("t")));
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_EQ(attr.fuse_gen, linked.generation);
  uint64_t held = LookupsHeld(fs_->bookkeeping(), tmp.id);
  ASSERT_GT(held, 0u);
  AllLogCapture log;
  Forget(tmp.id, held);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError, "inode"), 0) << log.Dump();
}

// At each reopen on the source, whether both files are still to be found as
// ones that a mapping may punch: noted as reinstated, or written files.
class BothFoundAtEachReopen final : public ProtocolEvents {
 public:
  BothFoundAtEachReopen(InodeId first, InodeId second)
      : first_(first), second_(second) {}
  void BackingCall(Context &ctx, std::string_view what,
                   absl::SourceLocation /*site*/) override {
    if (what != "ReopenFd") return;
    found.push_back(MayBePunched(ctx, first_) && MayBePunched(ctx, second_));
  }
  std::vector<bool> found;

 private:
  InodeId first_;
  InodeId second_;
};

// One READDIR gives two files their rows back, and its settle asks the source
// about one before the other: at both calls both are found.
// No proof. One was tried: harness_settle.cc with a second noted id, looked at
// from the reopen stub. The settle's mark is then over both ids, and the
// stubs' tables hold one entry (small_table_stub.cc: "a-second-entry"); with
// the second note left to Either, crux itself failed an assertion.
TEST_F(DirCacheFSTest, ASettleOfTwoFindsTheSecondWhileTheFirstIsReopened) {
  Start();
  ASSERT_THAT(List(kRootInode, /*plus=*/false), IsOk());
  std::array<InodeId, 2> ids{};
  for (size_t i = 0; i < ids.size(); ++i) {
    Created tmp = Tmpfile(kRootInode, O_RDWR);
    ASSERT_EQ(tmp.reply.error, 0);
    ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);
    StatxFailure() = EIO;
    ASSERT_EQ(LinkEntry(tmp.id, kRootInode, absl::StrCat("t", i)).first.error,
              0);
    ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
    ids[i] = tmp.id;
  }
  BothFoundAtEachReopen seen(ids[0], ids[1]);
  observers_->Add(&seen);
  ASSERT_THAT(List(kRootInode, /*plus=*/false), IsOk());
  observers_->Remove(&seen);
  EXPECT_THAT(seen.found, ElementsAre(true, true));
  EXPECT_EQ(fs_->bookkeeping().WrittenEntries(), 2u);
  for (InodeId id : ids) EXPECT_FALSE(fs_->bookkeeping().IsRemoved(id));
}

// The lifetime steps of a nodeid, each with whether a removed record
// answered for it after the step.
class RecordedLifetimes : public ProtocolEvents {
 public:
  void LifetimeChanged(Context &, Ino id, LifetimeStep step, uint64_t,
                       LifetimeFn after) override {
    steps.emplace_back(id, step, after().removed);
  }
  std::vector<std::tuple<Ino, LifetimeStep, bool>> steps;
};

// The same name put back by a READDIRPLUS, whose entry hands the nodeid
// out: its lookup step already has no removed record (the reply's
// lifetime line says the row answers).
TEST_F(DirCacheFSTest, AReaddirplusAfterAnUnrecordedRelinkHandsOutTheRow) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  RecordedLifetimes recorded;
  observers_->Add(&recorded);
  EXPECT_THAT(List(kRootInode, /*plus=*/true), IsOkAndHolds(Contains("t")));
  observers_->Remove(&recorded);
  EXPECT_THAT(recorded.steps,
              Contains(std::make_tuple(Ino{tmp.id}, LifetimeStep::kLookup,
                                       /*removed=*/false)));
  EXPECT_THAT(recorded.steps,
              Not(Contains(std::make_tuple(Ino{tmp.id}, LifetimeStep::kLookup,
                                           /*removed=*/true))));
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  // A written file (formal/kcache.tla's RelinkWritten): unknown, and in
  // written_, though the listing's entry read it.
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_FALSE(attr.valid);
  EXPECT_EQ(fs_->bookkeeping().WrittenEntries(), 1u);
}

// The request-end read of the put-back row failing (a fault after the
// READDIR replied: SQLite's progress handler interrupts the next
// statement, which is that read): the error is logged and the record
// stays, as nothing is known. The last FORGET then finds the row there
// and needs none: no ERROR that the handles will get ESTALE.
TEST_F(DirCacheFSTest,
       AFailedSettleReadLeavesTheRecordAndTheForgetFindsTheRow) {
  Start();
  ASSERT_THAT(List(kRootInode, /*plus=*/false), IsOk());
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  auto [link, linked] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_EQ(link.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  static bool interrupted = false;
  interrupted = false;
  after_reply_ = [] {
    sqlite3_progress_handler(
        HarnessDb(), 1,
        [](void *) -> int { return std::exchange(interrupted, true) ? 0 : 1; },
        nullptr);
  };
  AllLogCapture log;
  EXPECT_THAT(List(kRootInode, /*plus=*/false), IsOkAndHolds(Contains("t")));
  sqlite3_progress_handler(HarnessDb(), 0, nullptr, nullptr);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError, "could not read whether"), 1)
      << log.Dump();
  EXPECT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "nothing known";
  uint64_t held = LookupsHeld(fs_->bookkeeping(), tmp.id);
  ASSERT_GT(held, 0u);
  Forget(tmp.id, held);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError, "ESTALE"), 0) << log.Dump();
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_EQ(attr.fuse_gen, linked.generation);
}

// Row F1632's other half: when no LOOKUP of the name came first, the last
// FORGET of the nodeid gives it its row back, dirty, from the record's
// descriptor, so that an NFS handle of it (nodeid and generation) still
// reaches the file, which has a name; a LOOKUP of the name then finds the
// row.
TEST_F(DirCacheFSTest, TheLastForgetOfAnUnrecordedRelinkGivesItsRowBack) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  auto [link, linked] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_EQ(link.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  uint64_t held = LookupsHeld(fs_->bookkeeping(), tmp.id);
  ASSERT_GT(held, 0u);
  Forget(tmp.id, held);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_EQ(attr.backing_ino, InoOf(Path("t")));
  EXPECT_EQ(attr.fuse_gen, linked.generation);
  EXPECT_THAT(Dirty(), Contains(tmp.id)) << "as RecordRelinked's row";
  // No written hold, unlike a relink's: the kernel sends no FORGET while a
  // mapping of the file stands (kernel_facts_mapping_test), so nothing can
  // store to it unseen any more.
  EXPECT_THAT(HeldRow(tmp.id), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_EQ(Lookup(kRootInode, "t").second.nodeid,
            static_cast<uint64_t>(tmp.id));
}

// ... and so does DESTROY, at which the kernel lets go of every nodeid
// with no FORGET: the row is there for the next run's NFS handles.
TEST_F(DirCacheFSTest, DestroyAfterAnUnrecordedRelinkGivesItsRowBack) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  auto [link, linked] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_EQ(link.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_EQ(attr.backing_ino, InoOf(Path("t")));
  EXPECT_EQ(attr.fuse_gen, linked.generation);
  // Unknown: a written file (formal/kcache.tla's RelinkKeepsUnknown), and
  // a mapping may outlive the dead mount.
  EXPECT_FALSE(attr.valid);
}

// ... with its written hold (row F3014): a mapping the kernel still holds
// may store to it through the dead mount, so the next start's late close
// decides it, as for any written file the stop keeps (formal/
// dcfs_atime.tla, DestroyReinstates' RelinkHeldMark).
TEST_F(DirCacheFSTest, DestroyAfterAnUnrecordedRelinkKeepsItsWrittenHold) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(true)));
}

// The same DESTROY with the object's probe failing: no row (its NFS handles
// get ESTALE), said at ERROR.
TEST_F(DirCacheFSTest, DestroyThatCannotProbeAnUnrecordedRelinkSaysSo) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  AllLogCapture log;
  NameToHandleFailure() = EIO;
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_EQ(NameToHandleFailure(), 0) << "no probe";
  EXPECT_THAT(GetAttr(ctx_, tmp.id).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(
      log.Count(absl::LogSeverity::kError, "could not record, and no row"), 1)
      << log.Dump();
}

// A removed object (an O_TMPFILE file whose last open went) opened for
// writing again through a descriptor that pinned it, and linked while that
// writer is open: a write after the link is what a stat by the new name
// serves (formal/known_bugs/kcache_relink_writer_untracked). The checker's
// writable-open finding on main's code is recorded, not fatal, so that the
// size is the assertion that fails there.
TEST_F(DirCacheFSTest, ARelinkWithAWriterOpenServesTheWritesAfterIt) {
  Start();
  checker_->RecordViolations(true);
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  auto [rw, rw_fh] = Open(tmp.id, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  auto [link, linked] = LinkEntry(tmp.id, kRootInode, "named");
  ASSERT_EQ(link.error, 0);
  AppendToFile(Path("named"), "written after the link");
  ASSERT_OK_AND_ASSIGN(struct stat st,
                       BackingFstatat(DirFd::Cwd(), Path("named")));
  ASSERT_EQ(st.st_size, 22);
  auto [lookup, entry] = Lookup(kRootInode, "named");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(entry.attr.size, 22u);
  EXPECT_EQ(Release(tmp.id, rw_fh).error, 0);
  EXPECT_THAT(checker_->violations(), IsEmpty());
}

// The relink, traced (lifetimes too): an O_TMPFILE file, its retirement at
// its last release, a reopen of the removed object through the descriptor
// that pinned it, and a link naming it again (formal/lifetime.tla's Relink
// step validates it).
TEST_F(DirCacheFSTest, ARelinkOfAReopenedRemovedObjectIsTraced) {
  Start();
  StartTrace();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  auto [ro, ro_fh] = Open(tmp.id, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  EXPECT_EQ(Release(tmp.id, ro_fh).error, 0);
}

// The removal of a name that a link gave but could not record, of an object
// that is still open: its row is back and its removed record gone once the
// removal is traced (formal/lifetime.tla's Settle validates it).
// No proof: that a trace is one of the model's is TLC's to say, of a real
// kernel's calls. Tried by the state machine lifetime_machine_test, which has
// the model's step and dcfs's table, but not the daemon's own records.
TEST_F(DirCacheFSTest, ARemovalOfANameThatARelinkCouldNotRecordIsTraced) {
  Start();
  StartTrace(Traced::kLifetimes);
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);
  auto [ro, ro_fh] = Open(tmp.id, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "its record failed";
  ASSERT_EQ(Unlink(kRootInode, "named").error, 0);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  EXPECT_EQ(Release(tmp.id, ro_fh).error, 0);
}

// The same link with no writer open: a store through a mapping that
// outlived the writer (a write behind dcfs stands in for it) is what a
// stat serves (formal/known_bugs/kcache_relink_mapping_untracked).
TEST_F(DirCacheFSTest, ARelinkWithNoWriterServesAStoreThroughAMapping) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  AppendToFile(Path("named"), "stored");
  auto [getattr, served] = Getattr(tmp.id);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(served.size, 6u);
}

// The relinked object's last FORGET reconciles it (it is a written file):
// the row records what the backing has then, through the descriptor the
// removed record held.
TEST_F(DirCacheFSTest, ARelinkedObjectsLastForgetRecordsIt) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  AppendToFile(Path("named"), "stored");
  ForgetHeld(tmp.id);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_TRUE(attr.valid);
  EXPECT_EQ(attr.st.st_size, 6);
}

// The relinked object holds no descriptor until its FORGET when the written
// files hold as many as they may, or when the reopen of the record's
// descriptor fails (logged at WARNING): a stat serves a store all the same
// (the row is unknown), and the last FORGET leaves the row unknown, as for
// any written file it cannot reconcile, with nothing logged at ERROR.
class RelinkHoldsNoDescriptorTest : public DirCacheFSTest {
 protected:
  // `no_room`: Options::max_held_fds is 0, so no reopen is tried; else
  // the reopen is tried and fails. Either way the next O_PATH reopen is
  // armed to fail, which tells the two apart.
  void ServesAndForgetsUnknown(bool no_room) {
    Start();
    Created tmp = Tmpfile(kRootInode, O_RDWR);
    ASSERT_EQ(tmp.reply.error, 0);
    ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);
    AllLogCapture log;
    PathReopenFailure() = EIO;
    ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
    EXPECT_EQ(PathReopenFailure(), no_room ? EIO : 0)
        << (no_room ? "a reopen was tried" : "no reopen was tried");
    PathReopenFailure() = 0;
    EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "could not hold relinked"),
              no_room ? 0 : 1)
        << log.Dump();
    AppendToFile(Path("named"), "stored");
    auto [getattr, served] = Getattr(tmp.id);
    ASSERT_EQ(getattr.error, 0);
    EXPECT_EQ(served.size, 6u);
    ForgetHeld(tmp.id);
    ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
    EXPECT_FALSE(attr.valid);
    EXPECT_EQ(log.Count(absl::LogSeverity::kError), 0) << log.Dump();
  }
};

TEST_F(RelinkHoldsNoDescriptorTest, WithNoRoomForOne) {
  options_.max_held_fds = 0;
  ServesAndForgetsUnknown(/*no_room=*/true);
}

TEST_F(RelinkHoldsNoDescriptorTest, WhenItsReopenFails) {
  ServesAndForgetsUnknown(/*no_room=*/false);
}

// The same link when the retired file's row holds no times (inserted from a
// statx whose time was no time, not filled since): there are no times to
// reply, so the link is replied as not completed (EEXIST, which drops the
// kernel's negative entry of the name), never with a stand-in time, after a
// drop of the file's and the parent's attributes, which the link changed.
// Interim: row F1358 replies the raw times, uncached.
TEST_F(DirCacheFSTest, ALinkOfARetiredFileWithNoTimesRepliesEexist) {
  Start();
  NotATime().mtime = true;
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  NotATime().mtime = false;
  WatchDrops();
  StatxFailure() = EIO;
  auto [reply, entry] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_THAT(BackingFstatat(DirFd::Cwd(), Path("t")), IsOk())
      << "the link reached the backing";
  EXPECT_EQ(reply.error, -EEXIST)
      << "replied mtime " << entry.attr.mtime << "." << entry.attr.mtimensec;
  EXPECT_THAT(TakeDropsBeforeReply(), UnorderedElementsAre(kRootInode, tmp.id));
}

// After that EEXIST the kernel's inode is still linkable (vfs_link clears
// I_LINKABLE only on success), so a program may LINK it again. To another
// name: the backing makes a second name (the first stays, as the EEXIST
// said), and the record, now with times to reply, gives the row back with
// both names counted, unknown, a written file.
TEST_F(DirCacheFSTest, ALinkRetriedToAnotherNameAfterEexistMakesASecondName) {
  Start();
  NotATime().mtime = true;
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  NotATime().mtime = false;
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, -EEXIST);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  auto [retry, entry] = LinkEntry(tmp.id, kRootInode, "t2");
  ASSERT_EQ(retry.error, 0);
  EXPECT_TRUE(BackingHas(Path("t")));
  EXPECT_TRUE(BackingHas(Path("t2")));
  EXPECT_EQ(entry.nodeid, static_cast<uint64_t>(tmp.id));
  EXPECT_EQ(entry.attr.nlink, 2u);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  EXPECT_TRUE(fs_->bookkeeping().IsWritten(tmp.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_FALSE(attr.valid);
  EXPECT_EQ(attr.st.st_nlink, 2u);
  // An unlink of one of the two names leaves it a written file (the
  // model's known_bugs/kcache_relink_unlink_drops_written forgets it): a
  // store after it is what a stat serves.
  ASSERT_EQ(Unlink(kRootInode, "t").error, 0);
  EXPECT_TRUE(fs_->bookkeeping().IsWritten(tmp.id));
  AppendToFile(Path("t2"), "stored");
  auto [getattr, served] = Getattr(tmp.id);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(served.size, 6u);
}

// The same retry to the same name: the backing refuses it (EEXIST, the
// reply), and the name's resolution after the failure gives the object its
// row back under its nodeid, unknown and dirty, a written file.
TEST_F(DirCacheFSTest, ALinkRetriedToTheSameNameAfterEexistGivesTheRowBack) {
  Start();
  NotATime().mtime = true;
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  NotATime().mtime = false;
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, -EEXIST);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  EXPECT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, -EEXIST);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  EXPECT_TRUE(fs_->bookkeeping().IsWritten(tmp.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_FALSE(attr.valid);
  EXPECT_EQ(attr.st.st_nlink, 1u);
  EXPECT_THAT(Dirty(), Contains(tmp.id));
}

}  // namespace
}  // namespace dcfs
