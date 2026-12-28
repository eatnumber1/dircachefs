// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The times that DirCacheFS keeps, answers and gives back: access times, a
// clock that is set or cannot be read, and the periods that they are recorded
// in.

#include <asm-generic/errno.h>
#include <endian.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/fuse.h>
#include <linux/limits.h>
#include <linux/mount.h>
#include <linux/stat.h>
// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/ioctl.h>  // IWYU pragma: keep (FS_IOC_* macros)
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)
#include <sys/types.h>

#include <algorithm>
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
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/log_severity.h"
#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/time/simulated_clock.h"
#include "absl/time/time.h"
#include "absl/types/source_location.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/clock_reading.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/proc_status.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/protocol_events.h"
#include "dcfs/sqlite.h"
#include "dcfs/testonly/atime_fixture.h"
#include "dcfs/testonly/cache_rows.h"
#include "dcfs/testonly/cost_counter.h"
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"
#include "dcfs/testonly/fs_faults.h"
#include "dcfs/testonly/invariant_checker.h"
#include "dcfs/testonly/observers.h"
#include "dcfs/testonly/trace_recorder.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "sqlite3.h"
#include "test/qemu/guest/coarse_clock.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::AnyOf;
using ::testing::Contains;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::Field;
using ::testing::Gt;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Key;
using ::testing::Ne;
using ::testing::Not;
using ::testing::Optional;
using ::testing::Pair;
using ::testing::SizeIs;
using ::testing::UnorderedElementsAre;

// An open that reads nothing (a shell's `: <file`, lsattr's private open)
// leaves the access time where the backing filesystem has it.
TEST_F(AtimeTest, OpenThatReadsNothingLeavesTheAtime) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  const absl::Time before = BackingAtime(Path("f"));
  OpenAndRelease(f, O_RDONLY);
  EXPECT_EQ(BackingAtime(Path("f")), before);
  EXPECT_EQ(ServedAtime(f), before);
}

// After a read, a stat shows exactly what the backing filesystem stamped,
// recorded at the release from the held descriptor, and the row is dirty:
// the backing filesystem writes the atime back lazily, and only the next
// sync point's syncfs makes it durable.
TEST_F(AtimeTest, ReadThenStatServesTheBackingsAtimeExactly) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  const absl::Time before = BackingAtime(Path("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  const absl::Time read = BackingAtime(Path("f"));
  ASSERT_GT(read, before);
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_EQ(CachedAtime(f), read);
  EXPECT_EQ(ServedAtime(f), read);
  EXPECT_THAT(Dirty(), Contains(f));
}

// A GETATTR while the file is open is answered from the held descriptor:
// it shows a read made since the open.
TEST_F(AtimeTest, GetattrWhileHeldServesTheRead) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  const absl::Time before = BackingAtime(Path("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  EXPECT_EQ(ServedAtime(f), before);
  ReadBacking(Path("f"));
  EXPECT_EQ(ServedAtime(f), BackingAtime(Path("f")));
  EXPECT_EQ(Release(f, fh).error, 0);
}

// Unknown on read (russ, 2026-12-19; formal/dcfs_atime.tla, OpenMarkCode):
// a cold read-only open makes the attributes unknown before the kernel can
// read, and writes the file's held_inodes row with a copy of what they were
// (they were current), in one transaction that marks nothing dirty
// (known_bugs/atime_open_keeps_attrs keeps them current).
TEST_F(AtimeTest, AColdReadOnlyOpenMakesTheAttributesUnknownAndCopiesThem) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  const absl::Time cached = CachedAtime(f);
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(Optional(AllOf(
                              Field(&HeldRowSeen::copied, true),
                              Field(&HeldRowSeen::atime_s,
                                    Optional(absl::ToUnixSeconds(cached)))))));
  EXPECT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_EQ(Release(f, fh).error, 0);
}

// A cold open of a file whose attributes are unknown writes its held_inodes
// row with no copy: nothing current to compare the last release's statx
// with (OpenMarkCode's fKnown; known_bugs/held_mark_cold_unknown_unmarked
// writes no row). Here they are unknown because the file was written and
// the kernel has not forgotten it (a mapping may still store to it), so
// the open's own read of them records nothing; an unknown row the open
// can refresh is refreshed first, which the model allows (a getattr's
// fill, then the open).
TEST_F(AtimeTest, AColdOpenOfUnknownAttributesKeepsNoCopy) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  OpenAndRelease(f, O_RDWR);
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EXPECT_EQ(Release(f, fh).error, 0);
}

// A writable open that joins a read-only hold clears the copy: the writes
// move the attributes, so the last release cannot be clean
// (formal/dcfs_atime.tla, FOpenW). The cleared copy is what is asserted:
// the reader's last release never reaches the compare here (the file is
// in written_ until its last FORGET, which no FORGET can bring while an
// open pins the inode), and a later cold open writes a copy of its own.
TEST_F(AtimeTest, AWritableOpenJoiningAHoldClearsTheCopy) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  auto [rw, rw_fh] = Open(f, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EXPECT_EQ(Release(f, rw_fh).error, 0);
  EXPECT_EQ(Release(f, ro_fh).error, 0);
}

// A writable open writes its written hold, with no copy, which a read-only
// open joining it keeps (formal/dcfs_atime.tla, FOpenW's WrittenHoldMark).
// The last writer leaving while the reader keeps the file held writes the
// row if it is missing (WriterLeavesMarkCode;
// known_bugs/held_mark_writer_leaves_unmarked): here the test deletes it,
// as in the model's configurations with no mapping the open writes none.
TEST_F(AtimeTest, AWriterLeavingWhileAReaderHoldsWritesTheHeldRow) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [rw, rw_fh] = Open(f, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_THAT(HeldWritten(f), IsOkAndHolds(Optional(true)));
  ASSERT_THAT(
      db_.Exec(absl::StrCat("DELETE FROM held_inodes WHERE inode = ", f)),
      IsOk());
  ASSERT_EQ(Release(f, rw_fh).error, 0);
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EXPECT_THAT(HeldWritten(f), IsOkAndHolds(Optional(true)));
  EXPECT_EQ(Release(f, ro_fh).error, 0);
}

// An open that joins a hold no writer keeps, and finds no held_inodes row
// (the writer's leaving could not write it again: here its insert is
// refused), writes it (formal/dcfs_atime.tla, FOpen). The missing row in
// between is the checker's held-row violation, recorded here.
TEST_F(AtimeTest, AnOpenJoiningAHoldWithNoRowWritesIt) {
  MakeOldFile();
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [rw, rw_fh] = Open(f, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_NO_FATAL_FAILURE(LoseTheHeldRowOf(f));
  ASSERT_EQ(Release(f, rw_fh).error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
  ASSERT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(checker_->violations(),
              Contains(HasSubstr(absl::StrCat(
                  "held-row: inode ", f,
                  " is held for reading but has no held_inodes row"))));
  auto [joined, joined_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(joined.error, 0);
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EXPECT_EQ(Release(f, joined_fh).error, 0);
  EXPECT_EQ(Release(f, ro_fh).error, 0);
}

// The same for a hold only readers keep: the row written is a read hold's,
// not a written file's (no writer of this run left it), and while its insert
// is refused the open fails with that error and does not join.
TEST_F(AtimeTest, AnOpenJoiningAReadersHoldWithNoRowWritesItAsAReadHold) {
  MakeOldFile();
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_THAT(
      db_.Exec(absl::StrCat("DELETE FROM held_inodes WHERE inode = ", f)),
      IsOk());
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_held BEFORE INSERT ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  auto [refused, refused_fh] = Open(f, O_RDONLY);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
  EXPECT_NE(refused.error, 0);
  EXPECT_THAT(checker_->violations(),
              Contains(HasSubstr(absl::StrCat(
                  "held-row: inode ", f,
                  " is held for reading but has no held_inodes row"))));
  EXPECT_THAT(Book()->SharedFileOf(f), SharedFileCounting(1, 0));
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  auto [joined, joined_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(joined.error, 0);
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EXPECT_THAT(HeldWritten(f), IsOkAndHolds(Optional(false)));
  EXPECT_EQ(Release(f, joined_fh).error, 0);
  EXPECT_EQ(Release(f, ro_fh).error, 0);
}

// A writable open joining such a hold writes the row in its phase 1, its one
// transaction.
TEST_F(AtimeTest, AWritableOpenJoiningAHoldWithNoRowWritesItOnce) {
  MakeOldFile();
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_THAT(
      db_.Exec(absl::StrCat("DELETE FROM held_inodes WHERE inode = ", f)),
      IsOk());
  counter_.Reset();
  auto [rw, rw_fh] = Open(f, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  EXPECT_EQ(counter_.counts().transactions, 1);
  EXPECT_THAT(HeldWritten(f), IsOkAndHolds(Optional(true)));
  EXPECT_EQ(Release(f, rw_fh).error, 0);
  EXPECT_EQ(Release(f, ro_fh).error, 0);
}

// A last release whose record fails leaves the file held, and if the hold has
// no row (the writer's leaving could not write it), it stays owed: a later
// request's end writes it.
TEST_F(AtimeTest, ALastReleaseWhoseRecordFailsStillOwesTheHeldRow) {
  MakeOldFile();
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [rw, rw_fh] = Open(f, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_NO_FATAL_FAILURE(LoseTheHeldRowOf(f));
  ASSERT_EQ(Release(f, rw_fh).error, 0);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_dirty BEFORE INSERT ON "
                       "dirty BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  ASSERT_EQ(Release(f, ro_fh).error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_dirty"), IsOk());
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
  ASSERT_TRUE(ctx_.open_files->contains(f)) << "the record did not fail";
  ASSERT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);  // Any request's end.
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
}

// The last release of a writer whose hold has no row, and cannot get it back
// (its insert is refused), leaves the file held, so that its row is written
// by the next open.
TEST_F(AtimeTest, ALastWriterWhoseRowCannotBeWrittenStaysHeld) {
  MakeOldFile();
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [rw, rw_fh] = Open(f, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  ASSERT_NO_FATAL_FAILURE(LoseTheHeldRowOf(f));
  {
    WarningCapture capture;
    ASSERT_EQ(Release(f, rw_fh).error, 0);
    EXPECT_THAT(capture.lines,
                Contains(HasSubstr("could not end the hold of inode")));
  }
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
  EXPECT_TRUE(ctx_.open_files->contains(f));
  auto [next, next_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(next.error, 0);
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EXPECT_EQ(Release(f, next_fh).error, 0);
}

// A read-only CREATE whose name becomes a hard link behind dcfs's back (an
// out-of-band change, unsupported; row F3013) joins the hold of the file's
// open as an OPEN joining it does: its held_inodes row written, or, while
// that write is refused, the create fails after its record (EEXIST, as
// CreatedButNotCompleted) and gives back its reference, leaving the
// reader's open as it was.
TEST_F(AtimeTest, AnOutOfBandLinksReadOnlyCreateJoinsTheHold) {
  MakeOldFile();
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [rw, rw_fh] = Open(f, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_NO_FATAL_FAILURE(LoseTheHeldRowOf(f));
  ASSERT_EQ(Release(f, rw_fh).error, 0);
  EXPECT_EQ(CreateReplacedByLink("g", "f", O_RDONLY | O_CREAT).reply.error,
            -EEXIST);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
  EXPECT_THAT(Book()->SharedFileOf(f), SharedFileCounting(1, 0));
  EXPECT_TRUE(ctx_.open_files->contains(f)) << "the reader's hold";

  Created joined = CreateReplacedByLink("h", "f", O_RDONLY | O_CREAT);
  ASSERT_EQ(joined.reply.error, 0);
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EXPECT_THAT(Book()->SharedFileOf(f), SharedFileCounting(2, 0));
  EXPECT_EQ(Release(f, joined.fh).error, 0);
  EXPECT_EQ(Release(f, ro_fh).error, 0);
  EXPECT_FALSE(fs_->HasOpenFiles(f));
}

// The writer leaving a reader whose held_inodes row is missing and cannot
// be written (its insert refused) does not end the protection the writer's
// mutation row gave the hold: a sync point keeps that row while the hold
// has none, and a reconcile at a later request's end writes the row, after
// which a sync point clears the mutation row as any.
TEST_F(AtimeTest, AHoldWhoseRowTheWriterCouldNotWriteKeepsItsDirtyRow) {
  MakeOldFile();
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [rw, rw_fh] = Open(f, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_NO_FATAL_FAILURE(LoseTheHeldRowOf(f));
  ASSERT_EQ(Release(f, rw_fh).error, 0);
  ASSERT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  ASSERT_THAT(Dirty(), Contains(f));
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  EXPECT_THAT(Dirty(), Contains(f)) << "the hold has no row yet";
  {
    ScopedVerbosity v(1);
    AllLogCapture log;
    EXPECT_EQ(Getattr(kRootInode).first.error, 0);
    EXPECT_GE(log.Count(absl::LogSeverity::kInfo,
                        "writing the row of a hold again failed too"),
              1)
        << log.Dump();
  }
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);  // Any request's end.
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  EXPECT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_EQ(Release(f, ro_fh).error, 0);
}

// ... and so does the reader's own close: nothing holds the file any more.
TEST_F(AtimeTest, AHoldWithNoRowEndsAtItsClose) {
  MakeOldFile();
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [rw, rw_fh] = Open(f, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_NO_FATAL_FAILURE(LoseTheHeldRowOf(f));
  ASSERT_EQ(Release(f, rw_fh).error, 0);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(Dirty(), Contains(f));
  Forget(f, 1);
  EXPECT_EQ(Release(f, ro_fh).error, 0);
  EXPECT_FALSE(ctx_.unmarked_holds->contains(f));
  EXPECT_TRUE(ctx_.dirty.any) << "its row drives a sync point again";
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  EXPECT_THAT(Dirty(), Not(Contains(f)));
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
}

// The same hold at a stop, its row still refused: the mutation's dirty row
// has no held row beside it (Context::unmarked_holds), so the shutdown is
// not recorded clean and the next start forgets the file's attributes
// (the dead mount's reader may still move its access time).
TEST_F(AtimeTest, AHoldWithNoRowKeepsItsDirtyRowThroughTheStop) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [rw, rw_fh] = Open(f, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  ASSERT_NO_FATAL_FAILURE(LoseTheHeldRowOf(f));
  ASSERT_EQ(Release(f, rw_fh).error, 0);
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  // Not clean: a hold outlives the stop (FinishRun says so).
  EXPECT_THAT(FinishRun(ctx_), Not(IsOk()));
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
  EXPECT_THAT(Dirty(), Contains(f));
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(false));
}

// A hold a failed record kept, with no open left, is read as any held file
// is, recording nothing: by handle (it has no descriptor), with no
// transaction, at every GETATTR until a later record ends it.
TEST_F(AtimeTest, AHoldAFailedRecordKeptRecordsNothingAtAGetattr) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_dirty BEFORE INSERT ON "
                       "dirty BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_dirty"), IsOk());
  ASSERT_TRUE(ctx_.open_files->contains(f));
  counter_.Reset();
  auto [getattr, served] = Getattr(f);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(counter_.counts().transactions, 0);
  EXPECT_EQ(served.atime, static_cast<uint64_t>(
                              absl::ToUnixSeconds(BackingAtime(Path("f")))));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
}

// A read-only last release of an inode with no row (invalidated meanwhile)
// records nothing and ends the hold: the held_inodes row went with the
// inode's (the foreign key's cascade).
TEST_F(AtimeTest, ALastReleaseOfAnInodeWithNoRowEndsTheHold) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(InvalidateInode(ctx_, f), IsOk());
  ASSERT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_EQ(Release(f, fh).error, 0);
  EXPECT_FALSE(ctx_.open_files->contains(f));
  EXPECT_THAT(Dirty(), Not(Contains(f)));
}

// A last release whose record fails keeps the hold with no open left (its
// record is the step that ends it), with whatever held_inodes row it had:
// here none, as a failed write of it leaves (the test deletes it). That is the
// model's last release in flight (formal/dcfs.tla's HeldMarkExact asks for
// nothing while fm.held # fm.opens), and held-row asks for no row either.
TEST_F(AtimeTest, AHoldWithNoOpenLeftAsksForNoHeldRow) {
  MakeOldFile();
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_THAT(
      db_.Exec(absl::StrCat("DELETE FROM held_inodes WHERE inode = ", f)),
      IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);  // The checker's look.
  ASSERT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  // The hold with no row: the violation AnOpenJoiningAHoldWithNoRowWritesIt
  // pins.
  ASSERT_THAT(checker_->violations(), SizeIs(1));
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_dirty BEFORE INSERT ON "
                       "dirty BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  ASSERT_EQ(Release(f, ro_fh).error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_dirty"), IsOk());
  EXPECT_THAT(checker_->CheckAll(ctx_, Book()), IsOk());
  EXPECT_THAT(checker_->violations(), SizeIs(1));
  // The next open writes the row; its last release ends the hold.
  auto [again, again_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(again.error, 0);
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(Ne(std::nullopt)));
  EXPECT_EQ(Release(f, again_fh).error, 0);
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(checker_->violations(), SizeIs(1));
}

// The kernel's last FORGET of a written file ends its written hold
// (ReconcileWritten); one whose record fails (here the end of the row is
// refused) keeps the hold, as a failed last release's record does (the test
// above): the file stays in the written-file set, so that its held_inodes
// row stands for a hold until a later last FORGET ends it, and is never a
// row no hold has (formal/dcfs.tla's HeldMarkExact).
TEST_F(AtimeTest, ALastForgetWhoseRecordFailsKeepsTheWrittenHold) {
  MakeOldFile();
  Start();
  checker_->RecordViolations(true);
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  OpenAndRelease(f, O_RDWR);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_end BEFORE DELETE ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  Forget(f, 1);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_end"), IsOk());
  EXPECT_THAT(HeldWritten(f), IsOkAndHolds(Optional(true)));
  ASSERT_OK_AND_ASSIGN(CachedAttr kept, GetAttr(ctx_, f));
  EXPECT_FALSE(kept.valid);
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);  // The checker's look.
  EXPECT_THAT(checker_->violations(), IsEmpty());
  // (Its descriptor went with the failed FORGET: this one has nothing to
  // read through, so the attributes stay unknown, as past the cap.)
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  Forget(f, 1);
  EXPECT_THAT(HeldWritten(f), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(checker_->violations(), IsEmpty());
}

// The last FORGET of a written file whose last link went behind dcfs's
// back since its last close (its held descriptor's statx says nlink 0)
// forgets the row (ForgetRemoved); one whose delete fails (here refused)
// keeps the file in the written-file set, as the FORGET's other failed
// records do, so that the written hold the failed delete left stands for
// one (formal/dcfs.tla, WrittenKindExact; the checker's written-kind)
// until a later last FORGET or the next start ends it.
TEST_F(AtimeTest, ALastForgetWhoseDeleteOfAnUnlinkedRowFailsKeepsTheHold) {
  MakeOldFile();
  Start();
  checker_->RecordViolations(true);
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  OpenAndRelease(f, O_RDWR);
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_delete BEFORE DELETE ON "
                       "inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  WarningCapture log;
  Forget(f, 1);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_delete"), IsOk());
  EXPECT_THAT(log.errors, Contains(HasSubstr("FORGET reconciliation")));
  EXPECT_TRUE(fs_->bookkeeping().IsWritten(f));
  EXPECT_THAT(HeldWritten(f), IsOkAndHolds(Optional(true)));
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);  // The checker's look.
  EXPECT_THAT(checker_->violations(), IsEmpty());
}

// The last release ends the hold: the held_inodes row goes in the
// transaction that records the attributes (formal/dcfs_atime.tla,
// EndHeld).
TEST_F(AtimeTest, TheLastReleaseEndsTheHold) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// The last release of a hold that changed nothing (no read: its statx is
// what the cold open copied) records the attributes current and the row
// clean, with no dirty mark (formal/dcfs_atime.tla, ReleaseClean;
// known_bugs/atime_release_always_clean marks every release).
TEST_F(AtimeTest, ALastReleaseThatFindsTheCopyRecordsClean) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  OpenAndRelease(f, O_RDONLY);
  EXPECT_EQ(CachedAtime(f), BackingAtime(Path("f")));
  EXPECT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// A SETATTR while the file is held moves its ctime, so the last release's
// statx is not the copy: it marks the row (here after a sync point cleared
// the SETATTR's own mark). The sync point clears a held file's dirty row like
// any other: its attributes are unknown, so the row stands for nothing the
// sync point could leave behind (formal/dcfs_sync.tla keeps a row at a sync
// point only for a file that may still be written: SyncKeepsWriting).
TEST_F(AtimeTest, ALastReleaseAfterASetattrWhileHeldIsNotClean) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Chmod(f, 0600).error, 0);
  ASSERT_THAT(Dirty(), Contains(f));
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_EQ(Release(f, fh).error, 0);
  EXPECT_THAT(Dirty(), Contains(f));
}

// A copy taken from a row that is current but dirty (an earlier release's
// access time, not yet on disk) keeps that row dirty: the clean release
// leaves the row as it was, its mark included. A crash and a power loss
// that puts the access time back then find the row dirty, so the start
// forgets it and reads the backing's.
TEST_F(AtimeTest, ACleanReleaseKeepsTheRowsOwnMark) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  absl::Time before = BackingAtime(Path("f"));
  auto [read, read_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(read.error, 0);
  ReadBacking(Path("f"));
  ASSERT_GT(BackingAtime(Path("f")), before);
  ASSERT_EQ(Release(f, read_fh).error, 0);
  ASSERT_THAT(Dirty(), Contains(f));
  ASSERT_OK_AND_ASSIGN(CachedAttr recorded, GetAttr(ctx_, f));
  ASSERT_TRUE(recorded.valid);
  OpenAndRelease(f, O_RDONLY);  // Clean: nothing changed while held.
  EXPECT_THAT(Dirty(), Contains(f));
  // The power loss: the backing's lazy write-back of the access time lost.
  struct timespec times[2] = {absl::ToTimespec(before),
                              {.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
  ASSERT_THAT(BackingUtimensat(DirFd::Cwd(), Path("f"), times, 0), IsOk());
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_EQ(CachedAtime(f), before);
}

// A cold open whose fill ran beside a mutation (its phase 1, begun and
// ended inside the open's statx) keeps no copy: the row is unknown, so
// its held_inodes row has none, though the columns stay what they were.
// The last release, nothing read, finds a statx equal to those columns
// and is not clean all the same: no copy, nothing to compare (FindsTheCopy
// asks for a valid one). A sync point clears the mutation's mark first.
TEST_F(AtimeTest, ALastReleaseOfAHoldWithNoCopyIsNotClean) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  StatxHook() = [&] {
    StatxHook() = {};
    EXPECT_THAT(BeginAttrChange(ctx_, f), IsOk());  // Ends at once.
  };
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(HeldRow(f), IsHeldRow(false));
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_EQ(Release(f, fh).error, 0);
  EXPECT_THAT(Dirty(), Contains(f));
}

// The same through a kept hold: a cold open takes a copy; its last
// release's record fails (here the hold's end is refused), so the hold
// goes on with the row unknown; the next cold open's HoldInode writes a
// row with no copy (the attributes are unknown) whose columns are the
// row's, equal to what its last release reads, nothing having been read:
// that release is not clean, for want of a copy.
TEST_F(AtimeTest, ALastReleaseAfterAKeptHoldIsNotClean) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [first, first_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(first.error, 0);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_end BEFORE DELETE ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  ASSERT_EQ(Release(f, first_fh).error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_end"), IsOk());
  ASSERT_TRUE(ctx_.open_files->contains(f)) << "the hold was kept";
  auto [second, second_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(second.error, 0);
  ASSERT_THAT(HeldRow(f), IsHeldRow(false));
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_EQ(Release(f, second_fh).error, 0);
  EXPECT_THAT(Dirty(), Contains(f));
}

// A release that leaves another open of the file only drops its count: no
// statx, no transaction, the hold and its row as they were
// (formal/dcfs_atime.tla, FReleaseFrom).
TEST_F(AtimeTest, ANonLastReleaseOnlyDropsItsCount) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [first, first_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(first.error, 0);
  auto [second, second_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(second.error, 0);
  ReadBacking(Path("f"));
  counter_.Reset();
  ASSERT_EQ(Release(f, first_fh).error, 0);
  EXPECT_EQ(counter_.counts().backing_calls, 0);
  EXPECT_EQ(counter_.counts().transactions, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(HeldRow(f), IsHeldRow(true));
  EXPECT_EQ(Release(f, second_fh).error, 0);
}

// DESTROY with a file still open for reading (a SIGTERM, a lazy unmount):
// passthrough reads go on without the daemon, so nothing is recorded, the
// attributes stay unknown and the held_inodes row stays, for the next
// start (formal/dcfs_atime.tla: the stop leaves the hold).
TEST_F(AtimeTest, DestroyKeepsTheHoldOfAFileOpenForReading) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  ReadBacking(Path("f"));
  EndSession(se_);
  se_ = nullptr;
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(HeldRow(f), IsHeldRow(true));
}

// DESTROY with a file still open for writing writes its held_inodes row,
// with no copy, as a writer leaving a hold does (WriterLeavesMarkCode).
TEST_F(AtimeTest, DestroyWritesTheHeldRowOfAFileOpenForWriting) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  EndSession(se_);
  se_ = nullptr;
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
}

// The writer's held_inodes row at DESTROY is as durable as its mutation's
// row (DestroyWriting): no WAL fsync of its own while that row is known
// durable (Context::dirty.durable) ...
TEST_F(AtimeTest, DestroyWritesAWritersHeldRowAsDurableAsItsMark) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  ASSERT_THAT(ctx_.dirty.durable, Contains(Key(f)));
  counter_.Reset();
  EndSession(se_);
  se_ = nullptr;
  EXPECT_EQ(counter_.counts().durable_transactions, 0);
}

// ... and one once a sync point has forgotten that (it empties the set).
TEST_F(AtimeTest, DestroyWritesAWritersHeldRowDurablyAfterASyncPoint) {
  scheme_ = SyncScheme::kEachObjectAndAsk;
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(ctx_.dirty.durable, Not(Contains(Key(f))));
  counter_.Reset();
  EndSession(se_);
  se_ = nullptr;
  EXPECT_EQ(counter_.counts().durable_transactions, 1);
}

// A file's own noatime flag (chattr +A): its reads leave the atime, and so
// does dcfs.
TEST_F(AtimeTest, NoatimeFlagIsRespected) {
  MakeOldFile();
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
    int flags = 0;
    ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(fd, &flags), IsOk());
    flags |= FS_NOATIME_FL;
    ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(fd, &flags), IsOk());
  }
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  const absl::Time before = BackingAtime(Path("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_EQ(BackingAtime(Path("f")), before);
  EXPECT_EQ(ServedAtime(f), before);
}

// O_NOATIME (the kernel passes the open's flags to the backing file a
// passthrough read goes through): the atime stays, and dcfs serves it.
TEST_F(AtimeTest, ONoatimeOpenServesTheUnchangedAtime) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  const absl::Time before = BackingAtime(Path("f"));
  auto [open, fh] = Open(f, O_RDONLY | O_NOATIME);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"), O_RDONLY | O_NOATIME);
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_EQ(BackingAtime(Path("f")), before);
  EXPECT_EQ(ServedAtime(f), before);
}

// The costs: one statx of the held descriptor per attribute request while
// held, recording nothing (formal/dcfs_atime.tla, HeldRead; even after a
// read moved the access time: known_bugs/atime_fill_while_held records
// it), nothing at a FLUSH, one statx per RELEASE, and nothing new for an
// attribute request served from the cache.
TEST_F(AtimeTest, OneStatxPerReleaseAndHeldGetattr) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  counter_.Reset();
  ASSERT_EQ(Getattr(f).first.error, 0);
  EXPECT_EQ(counter_.counts().backing_calls, 1) << "a GETATTR while held";
  EXPECT_EQ(counter_.counts().transactions, 0) << "a GETATTR while held";
  counter_.Reset();
  ASSERT_EQ(Flush(f, fh).error, 0);
  EXPECT_EQ(counter_.counts().backing_calls, 0) << "a FLUSH";
  EXPECT_EQ(counter_.counts().transactions, 0) << "a FLUSH";
  counter_.Reset();
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_EQ(counter_.counts().backing_calls, 1) << "a RELEASE";
  counter_.Reset();
  ASSERT_EQ(Getattr(f).first.error, 0);
  EXPECT_EQ(counter_.counts().backing_calls, 0) << "a GETATTR from the cache";
  EXPECT_EQ(counter_.counts().transactions, 0) << "a GETATTR from the cache";
  // A written file, closed: a mapping that outlived its open may still
  // store to it until its last FORGET, so each attribute
  // request reads the O_PATH descriptor dcfs keeps of it until then, and
  // records nothing.
  Created w = Create(kRootInode, "w", O_WRONLY);
  ASSERT_EQ(w.reply.error, 0);
  EXPECT_EQ(Release(w.id, w.fh).error, 0);
  ASSERT_EQ(Getattr(w.id).first.error, 0);
  counter_.Reset();
  EXPECT_EQ(Getattr(w.id).first.error, 0);
  EXPECT_EQ(counter_.counts().backing_calls, 1)
      << "a GETATTR of a written, closed file";
  EXPECT_EQ(counter_.counts().transactions, 0)
      << "a GETATTR of a written, closed file";
  // After its last FORGET (nothing stored since the release: one statx and
  // a fill), from the cache.
  Forget(w.id, 1);
  counter_.Reset();
  EXPECT_EQ(Getattr(w.id).first.error, 0);
  EXPECT_EQ(counter_.counts().backing_calls, 0)
      << "a GETATTR of a written file the kernel forgot";
  EXPECT_EQ(counter_.counts().transactions, 0)
      << "a GETATTR of a written file the kernel forgot";
}

// A read of a written file after its close, then its last FORGET with
// nothing stored since: the row stays dirty (atime only) until a sync point
// covers the access time the read gave, which the backing filesystem
// writes back lazily.
TEST_F(AtimeTest, AReadOfAWrittenFileStaysDirtyThroughItsLastForget) {
  MakeOldFile();
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  OpenAndRelease(f, O_RDWR);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  absl::Time before = BackingAtime(Path("f"));
  ReadBacking(Path("f"));
  ASSERT_GT(BackingAtime(Path("f")), before);
  ASSERT_EQ(Release(f, fh).error, 0);

  Forget(f, 1);

  EXPECT_THAT(Dirty(), Contains(f));
  EXPECT_EQ(CachedAtime(f), BackingAtime(Path("f")));
}

// No record makes a held file's attributes current, whichever path records
// them (here a refresh by handle, as a mutation's phase 3 or a
// population's probe records them): the kernel may read the file at any
// moment, which moves its access time unseen (formal/dcfs.tla,
// HeldUnknown; known_bugs/atime_fill_while_held records them).
TEST_F(AtimeTest, AFillWhileHeldRecordsNothingCurrent) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_THAT(RefreshAttrs(ctx_, f), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
  EXPECT_EQ(Release(f, fh).error, 0);
}

// A power loss after a read and its release: the cache recorded the new
// access time, the backing filesystem lost its lazy write-back of it (put
// back here by hand, as the disk would have it). The recorded row is dirty,
// so the restart forgets it, reads the backing filesystem's value again and
// serves that.
TEST_F(AtimeTest, PowerLossAfterAReadServesTheBackingsAtime) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  const absl::Time before = BackingAtime(Path("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_GT(CachedAtime(f), before);
  const struct timespec times[2] = {absl::ToTimespec(before),
                                    {.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
  ASSERT_THAT(BackingUtimensat(DirFd::Cwd(), Path("f"), times, 0), IsOk());

  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_EQ(CachedAtime(f), before);
}

// A daemon crash while a file is held and has been read: the backing has
// the read's access time in memory only. The start finds the hold's
// held_inodes row and delivers the close that never came
// (formal/dcfs_steps.tla, LateClose; known_bugs/recovery_skips_late_close):
// a statx by handle, recorded as the last release would have, current but
// dirty (atime only), since it is not what the open copied
// (known_bugs/late_close_always_clean). A power loss that then loses the
// backing's write-back finds the row dirty, so the next start forgets it and
// reads the backing's.
TEST_F(AtimeTest, AHoldACrashEndedIsClosedDirtyAfterARead) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  absl::Time before = BackingAtime(Path("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  absl::Time read = BackingAtime(Path("f"));
  ASSERT_GT(read, before);
  ASSERT_THAT(Restart("boot",
                      [&](Context &ctx) {
                        EXPECT_THAT(ListDirty(ctx), IsOkAndHolds(Contains(f)));
                        EXPECT_THAT(HeldRow(f),
                                    IsOkAndHolds(::testing::Eq(std::nullopt)));
                        EXPECT_EQ(CachedAtime(f), read);
                      }),
              IsOk());
  // The power loss: the backing's lazy write-back of the access time lost.
  struct timespec times[2] = {absl::ToTimespec(before),
                              {.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
  ASSERT_THAT(BackingUtimensat(DirFd::Cwd(), Path("f"), times, 0), IsOk());
  ASSERT_THAT(Restart("boot2"), IsOk());
  EXPECT_EQ(CachedAtime(f), before);
}

// The same crash with nothing read while the file was held: the late
// close's statx is what the cold open copied, so the record is clean, as
// the last release's would have been (formal/dcfs_atime.tla, CloseClean;
// known_bugs/late_close_always_clean).
TEST_F(AtimeTest, AHoldACrashEndedIsClosedCleanWhenNothingChanged) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(HeldRow(f), IsHeldRow(true));
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_EQ(CachedAtime(f), BackingAtime(Path("f")));
}

// After a power loss (the boot id changed) the backing's state is all on
// its disk, so nothing a hold left can be undone by a later loss: the
// late close ends the hold with the attributes unknown and no dirty mark,
// and reads nothing of the backing. The start's re-read then makes the
// attributes known, once, while the disk is up, so that the first stat of
// a file that was open at the power loss does not wake it: the row stays
// clean, and it is the start's only open by handle.
TEST_F(AtimeTest, AHoldAPowerLossEndedIsClosedCleanAndReadAgainOnce) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_THAT(Dirty(), IsEmpty());
  AttrsAtTheProbesEnd at_probe(f);
  BackingCalls start;
  observers_->Add(&at_probe);
  observers_->Add(&start);
  ASSERT_THAT(Restart("boot2"), IsOk());
  observers_->Remove(&start);
  observers_->Remove(&at_probe);
  EXPECT_THAT(at_probe.valid, Optional(false));
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(Dirty(), IsEmpty());
  EXPECT_EQ(absl::c_count(start.calls, "open_by_handle_at"), 1);
  EXPECT_EQ(CachedAtime(f), BackingAtime(Path("f")));
}

// A start whose late close fails (here its end of the hold is refused)
// fails, and keeps the boot id the last start wrote: a crash during the
// recovery must not lose that the machine rebooted, so the start after it
// still closes the hold as after a power loss (formal/MC_atime_reboot_
// crash.cfg).
TEST_F(AtimeTest, AStartWhoseLateCloseFailsKeepsTheLastBootId) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_end BEFORE DELETE ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  EXPECT_THAT(Restart("boot2"), Not(IsOk()));
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_end"), IsOk());
  EXPECT_THAT(GetBootId(db_), IsOkAndHolds(Optional(std::string("boot"))));
  ASSERT_THAT(Restart("boot2"), IsOk());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_THAT(GetBootId(db_), IsOkAndHolds(Optional(std::string("boot2"))));
}

// The same when the start cannot even read which holds the last run left
// (here the table shadowed by a view each read of which fails: SQLite's
// abs() of the least integer is an integer overflow error): the start
// fails before any late close and before its boot id, so the hold stays
// for the next start to close.
TEST_F(AtimeTest, AStartThatCannotListTheHoldsFailsAndKeepsThem) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(db_.Exec("CREATE TEMP VIEW held_inodes AS SELECT "
                       "abs(-9223372036854775807 - 1) AS inode, 0 AS written"),
              IsOk());
  EXPECT_THAT(Restart("boot2"), Not(IsOk()));
  ASSERT_THAT(db_.Exec("DROP VIEW temp.held_inodes"), IsOk());
  EXPECT_THAT(HeldRow(f), IsHeldRow(true));
  EXPECT_THAT(GetBootId(db_), IsOkAndHolds(Optional(std::string("boot"))));
  ASSERT_THAT(Restart("boot2"), IsOk());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// The late close of a file whose last link went behind dcfs since the
// crash (still pinned, so its statx by handle finds it with nlink 0):
// recorded as the last release records it, its attributes unknown (a row
// is never current with nlink 0), and the hold ends; the start goes on.
TEST_F(AtimeTest, ALateCloseOfAFileUnlinkedSinceEndsTheHold) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(Dirty(), Contains(f));
}

// The late close of a file that is really gone (its open by handle fails
// with ESTALE, and no name holds it): OpenNode forgets the row, and the
// close only ends the hold, with no mark for a row that is gone
// (LateCloseCode's ~bCur.fn).
TEST_F(AtimeTest, ALateCloseOfAFileGoneSinceMarksNothing) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  OpenByHandleFailures().push_back(ESTALE);
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty()) << "no open by handle";
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(Dirty(), Not(Contains(f)));
}

// A late close whose statx reports a time that is no time records the
// attributes unknown and marks the row: never clean (CanFill and a
// recordable time are the clean record's premises).
TEST_F(AtimeTest, ALateCloseOfATimeThatIsNoTimeIsNotClean) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  NotATime().mtime = true;
  ASSERT_THAT(Restart("boot"), IsOk());
  NotATime().mtime = false;
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(Dirty(), Contains(f));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
}

// A hold a writer joined has no copy (its writable open forgot it) and is
// a written hold from then on: once the writer has left and a sync point
// has cleared its mutation's row, the hold's late close on the same boot
// reads nothing, as a written hold's does, the reader beside it
// notwithstanding: the row is an unseen store's and the attributes stay
// unknown (formal/dcfs_steps.tla, WrittenClose).
TEST_F(AtimeTest, ALateCloseOfAWrittenHoldAReaderJoinedReadsNothing) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  auto [rw, rw_fh] = Open(f, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  ASSERT_EQ(Release(f, rw_fh).error, 0);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  ASSERT_THAT(HeldRow(f), IsHeldRow(false));
  AttrsAtTheProbesEnd at_probe(f);
  observers_->Add(&at_probe);
  ASSERT_THAT(Restart("boot"), IsOk());
  observers_->Remove(&at_probe);
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(Dirty(), Contains(f));
  EXPECT_THAT(HasMutationMark(ctx_, f), IsOkAndHolds(false));
  EXPECT_THAT(at_probe.valid, Optional(false));
}

// A clean stop with a reader left (DESTROY keeps its hold), a read through
// the dead mount, and a start on the same boot whose late close marks the
// row: that commit stops the database saying clean, so a start that then
// fails (here its boot id's update is refused) leaves it saying unclean. Its
// trace is the one of a trusting start that ends so (formal/Trace.tla,
// TraceLateClose; row F3022).
TEST_F(AtimeTest, ALateCloseThatMarksTheRowEndsTheCleanShutdown) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetMountId(db_, mount_id_), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  StartTrace();
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  EndSession(se_);  // DESTROY: the hold stays.
  se_ = nullptr;
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ASSERT_THAT(GetCleanShutdown(db_), IsOkAndHolds(true));
  ReadBacking(Path("f"));
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_boot BEFORE UPDATE OF "
                       "boot_id ON cache_state BEGIN SELECT RAISE(FAIL, "
                       "'refused'); END"),
              IsOk());
  EXPECT_THAT(Restart("boot"), Not(IsOk()));
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_boot"), IsOk());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(Dirty(), Contains(f));
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(false));
  // The trace goes on to a start that serves.
  ASSERT_THAT(Restart("boot"), IsOk());
}

// A stop with a file still open for writing leaves its held_inodes row
// (Destroy writes it, with no copy); the next start ends that hold too, so
// no row is left behind for a later start.
TEST_F(AtimeTest, TheStartEndsTheHoldsAStopLeft) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  EndSession(se_);
  se_ = nullptr;
  ASSERT_THAT(HeldRow(f), IsHeldRow(false));
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// An unlinked file held for reading at a crash: its row is swept at the
// start (ForgetUnnamedRows), so the re-read has nothing of it to read, and
// that is no failure.
TEST_F(AtimeTest, ARemovedFileHeldAtAPowerLossIsNotReadAgain) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(HeldRow(f), IsOkAndHolds(Ne(std::nullopt)));
  AllLogCapture log;
  ASSERT_THAT(Restart("boot2"), IsOk());
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "could not re-read"), 0);
}

// A CREATE for reading holds the new file as a cold read-only open does:
// its attributes unknown and its held_inodes row with a copy.
TEST_F(AtimeTest, ACreateForReadingHoldsTheFile) {
  Start();
  Created c = Create(kRootInode, "n", O_RDONLY);
  ASSERT_EQ(c.reply.error, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, c.id));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(HeldRow(c.id), IsHeldRow(true));
  EXPECT_EQ(Release(c.id, c.fh).error, 0);
}

// A CREATE for reading whose hold cannot be written (its insert refused)
// fails as a create that reached the backing does (EEXIST, so the kernel
// forgets its negative entry) and keeps no open of the file.
TEST_F(AtimeTest, ACreateForReadingWhoseHoldFailsKeepsNoOpen) {
  Start();
  Passthrough().enabled = true;
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_held BEFORE INSERT ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  Created c = Create(kRootInode, "n", O_RDONLY);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
  EXPECT_EQ(c.reply.error, -EEXIST);
  ASSERT_OK_AND_ASSIGN(InodeId n, Id("n"));
  EXPECT_FALSE(fs_->HasOpenFiles(n));
  EXPECT_THAT(Passthrough().closed, ::testing::SizeIs(1));
}

// Likewise a cold OPEN for reading whose hold cannot be written: it fails
// with the hold's error and gives its passthrough id back, keeping no open.
TEST_F(AtimeTest, AnOpenForReadingWhoseHoldFailsGivesBackItsId) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  Passthrough().enabled = true;
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_held BEFORE INSERT ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  Reply open = Open(f, O_RDONLY).first;
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
  // The refused insert: FAILED_PRECONDITION (StatusToErrno: EBUSY).
  EXPECT_EQ(open.error, -EBUSY);
  EXPECT_FALSE(fs_->HasOpenFiles(f));
  EXPECT_THAT(Passthrough().closed, ElementsAre(Passthrough().next_id - 1));
}

// A removed object (an O_TMPFILE file whose last open was released) held
// only by a read-only open (a cold open of a removed object: no row, so
// no held_inodes row) that gets a name again (a link) gets its row back
// with its attributes unknown (MayStoreUnseen covers the held file:
// formal/dcfs_base.tla, FAttrs) and its held_inodes row, with no copy, in
// the same transaction: a crash then leaves the start the hold to end, so
// a refresh after it is dirty, and the start after a power loss reads the
// backing's access time again.
TEST_F(AtimeTest, ARemovedFileHeldForReadingThatIsLinkedGetsItsHold) {
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  auto [ro, ro_fh] = Open(tmp.id, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_THAT(HeldRow(tmp.id), IsOkAndHolds(::testing::Eq(std::nullopt)));
  ASSERT_EQ(Link(tmp.id, kRootInode, "named").error, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(HeldRow(tmp.id), IsHeldRow(false));
  // Contents and old times behind dcfs, a sync point, then a read.
  AppendToFile(Path("named"), "contents");
  SetTimes(Path("named"), kOldAtimeAgo, kOldMtimeAgo);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  absl::Time before = BackingAtime(Path("named"));
  ReadBacking(Path("named"));
  ASSERT_GT(BackingAtime(Path("named")), before);
  ASSERT_THAT(Restart("boot",
                      [&](Context &ctx) {
                        EXPECT_THAT(RefreshAttrs(ctx, tmp.id), IsOk());
                      }),
              IsOk());
  struct timespec times[2] = {absl::ToTimespec(before),
                              {.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
  ASSERT_THAT(BackingUtimensat(DirFd::Cwd(), Path("named"), times, 0), IsOk());
  ASSERT_THAT(Restart("boot2"), IsOk());
  EXPECT_EQ(CachedAtime(tmp.id), before);
}

// A relinked file held for reading gets its hold's row (above): a writer
// that joins and releases last ends the hold, and the row stays, the
// written hold's, as for a file never removed: to the kernel's last FORGET
// (formal/dcfs_atime.tla, FOpenW and FForget).
TEST_F(AtimeTest, ARelinkedHeldFileKeepsItsWrittenHoldPastItsLastRelease) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  auto [ro, ro_fh] = Open(tmp.id, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_EQ(Link(tmp.id, kRootInode, "named").error, 0);
  auto [rw, rw_fh] = Open(tmp.id, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  ASSERT_EQ(Release(tmp.id, ro_fh).error, 0);
  ASSERT_EQ(Release(tmp.id, rw_fh).error, 0);
  EXPECT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(true)));
  EXPECT_FALSE(ctx_.open_files->contains(tmp.id));
}

// A relinked object is a written file whoever holds it (row F3014;
// formal/dcfs_atime.tla, RelinkHeldMark's Mapping arm: FOpenW's rule at the
// relink): a link of a removed object open for writing writes its written
// hold, as the writable open's phase 1 does for a file never removed.
TEST_F(AtimeTest, ALinkOfARemovedFileHeldByAWriterWritesItsWrittenHold) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  auto [rw, rw_fh] = Open(tmp.id, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  ASSERT_EQ(Link(tmp.id, kRootInode, "named").error, 0);
  EXPECT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(true)));
  EXPECT_EQ(Release(tmp.id, rw_fh).error, 0);
}

// The same with a reader beside the writer: the written hold stays through
// the writer's leaving, to the kernel's last FORGET.
TEST_F(AtimeTest,
       ALinkOfARemovedFileHeldByAWriterAndAReaderWritesItsWrittenHold) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  auto [rw, rw_fh] = Open(tmp.id, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  auto [ro, ro_fh] = Open(tmp.id, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_EQ(Link(tmp.id, kRootInode, "named").error, 0);
  EXPECT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(true)));
  ASSERT_EQ(Release(tmp.id, rw_fh).error, 0);
  EXPECT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(true)));
  EXPECT_EQ(Release(tmp.id, ro_fh).error, 0);
}

// A removed object nothing of dcfs's holds may still be mapped: a
// MAP_SHARED mapping made through the O_TMPFILE file's writable open holds
// the backing file past the last release (fs/backing-file.c:
// backing_file_mmap), and an O_PATH open of /proc/self/fd/N, which sends no
// OPEN, lets linkat(AT_EMPTY_PATH) name it (fs/namei.c:vfs_link's
// I_LINKABLE). So the link writes its written hold all the same; a daemon
// crash after a sync point cleared the relink's row leaves the start that
// hold, whose late close on the same boot marks the row an unseen store's
// (formal/dcfs_steps.tla, WrittenClose), where with no row the start would
// trust a row the mapping may have made wrong.
TEST_F(AtimeTest, ALinkOfARemovedFileHeldByNobodyWritesItsWrittenHold) {
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  ASSERT_EQ(Link(tmp.id, kRootInode, "named").error, 0);
  EXPECT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(true)));
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(Dirty(), Not(Contains(tmp.id)));
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_THAT(HeldRow(tmp.id), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(Dirty(), Contains(tmp.id));
  EXPECT_THAT(HasMutationMark(ctx_, tmp.id), IsOkAndHolds(false));
}

// So does the reinstatement a LOOKUP of the name makes after a link whose
// record failed (UpsertInode's holder), nothing of dcfs's holding the
// object: in the reinstatement's own transaction.
TEST_F(AtimeTest, AResolvesReinstatementOfAnUnheldObjectWritesItsWrittenHold) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "its record failed";
  ASSERT_EQ(Lookup(kRootInode, "named").first.error, 0);
  ASSERT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id)) << "settled";
  EXPECT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(true)));
}

// The same for a removed object a reader holds at the link: its row is the
// written hold, which the reader's release leaves, and its late close marks
// an unseen store.
TEST_F(AtimeTest, ALinkOfARemovedFileHeldByAReaderWritesItsWrittenHold) {
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  auto [ro, ro_fh] = Open(tmp.id, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_EQ(Link(tmp.id, kRootInode, "named").error, 0);
  EXPECT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(true)));
  ASSERT_EQ(Release(tmp.id, ro_fh).error, 0);
  EXPECT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(true)));
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  AttrsAtTheProbesEnd at_probe(tmp.id);
  observers_->Add(&at_probe);
  ASSERT_THAT(Restart("boot"), IsOk());
  observers_->Remove(&at_probe);
  EXPECT_THAT(Dirty(), Contains(tmp.id));
  EXPECT_THAT(HasMutationMark(ctx_, tmp.id), IsOkAndHolds(false));
  EXPECT_THAT(at_probe.valid, Optional(false));
}

// Trace A of the third review: a link whose record fails leaves the object
// named; a LOOKUP of the name gives the object its row back (UpsertInode's
// reinstatement) with no open, but the settle cannot read the row (here it
// is corrupted at the lookup's end), so the object stays a removed
// record. A read-only OPEN before the next settle must hold it with its
// held_inodes row: whether there is a row is the row's to say.
TEST_F(AtimeTest, AnOpenOfAnUnsettledReinstatedObjectHoldsItWithItsRow) {
  Start();
  checker_->RecordViolations(true);
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "its record failed";
  std::unique_ptr<AtLookupEnd> corrupt = CorruptRowAtLookupEnd(tmp.id);
  Lookup(kRootInode, "named");
  observers_->Remove(corrupt.get());
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "the settle failed";
  RepairRows();
  auto [ro, ro_fh] = Open(tmp.id, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id)) << "settled since";
  EXPECT_THAT(HeldRow(tmp.id), IsHeldRow(false));
  // Its written hold (formal/dcfs.tla, WrittenKindExact): it is in the
  // written-file set since its settle.
  EXPECT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(true)));
  EXPECT_EQ(Release(tmp.id, ro_fh).error, 0);
  // A relinked object is a written file (NoteRowBack): its row stays to its
  // last FORGET.
  EXPECT_THAT(HeldRow(tmp.id), IsOkAndHolds(Ne(std::nullopt)));
  // (The corrupt row is the checker's finding, recorded; no held-row one,
  // and no written-kind one while the settle is late.)
  EXPECT_THAT(checker_->violations(), Not(Contains(HasSubstr("held-row"))));
  EXPECT_THAT(checker_->violations(), Not(Contains(HasSubstr("written-kind"))));
}

// The same object's hold row is a written hold (row F3014) from the
// resolve's reinstatement on, which the open before the settle keeps: its
// late close on the same boot then reads nothing and marks the row an
// unseen store's, as any written hold's does, instead of recording what a
// mapping of the relinked object may still change (formal/dcfs_steps.tla,
// WrittenClose).
TEST_F(AtimeTest, AnUnsettledReinstatedObjectsHoldBecomesAWrittenHold) {
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  checker_->RecordViolations(true);
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  std::unique_ptr<AtLookupEnd> corrupt = CorruptRowAtLookupEnd(tmp.id);
  Lookup(kRootInode, "named");
  observers_->Remove(corrupt.get());
  RepairRows();
  auto [ro, ro_fh] = Open(tmp.id, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id)) << "settled since";
  EXPECT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(true)));
  ASSERT_EQ(Release(tmp.id, ro_fh).error, 0);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  AttrsAtTheProbesEnd at_probe(tmp.id);
  observers_->Add(&at_probe);
  ASSERT_THAT(Restart("boot"), IsOk());
  observers_->Remove(&at_probe);
  EXPECT_THAT(HeldRow(tmp.id), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(Dirty(), Contains(tmp.id));
  EXPECT_THAT(HasMutationMark(ctx_, tmp.id), IsOkAndHolds(false));
  EXPECT_THAT(at_probe.valid, Optional(false))
      << "the late close recorded the attributes";
}

// Trace B: a removed object held for reading gets its row (with a written
// hold: ReinstateInode, a relinked object is a written file) back from a
// LOOKUP's reinstatement whose settle cannot read the row, as above. Its
// last RELEASE, before the next settle, keeps that written hold
// (formal/dcfs_atime.tla, FOpenW's WrittenHoldMark: a mapping of the
// object may still store to it), and the next request's settle puts it in
// the written-file set beside its hold (formal/dcfs.tla, WrittenKindExact).
TEST_F(AtimeTest, AReadersReleaseOfAnUnsettledRelinkKeepsItsWrittenHold) {
  Start();
  checker_->RecordViolations(true);  // The corrupt row, a finding.
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  auto [ro, ro_fh] = Open(tmp.id, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "its record failed";
  std::unique_ptr<AtLookupEnd> corrupt = CorruptRowAtLookupEnd(tmp.id);
  Lookup(kRootInode, "named");
  observers_->Remove(corrupt.get());
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "the settle failed";
  RepairRows();
  ASSERT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(true)));
  ASSERT_EQ(Release(tmp.id, ro_fh).error, 0);
  EXPECT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(true)));
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);  // The next settle.
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id)) << "settled";
  EXPECT_TRUE(fs_->bookkeeping().IsWritten(tmp.id));
  EXPECT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(true)));
  EXPECT_THAT(checker_->violations(), Not(Contains(HasSubstr("written-kind"))));
  EXPECT_THAT(checker_->violations(), Not(Contains(HasSubstr("held-row"))));
}

// The same through a writable open of the removed object, whose last
// RELEASE reconciles its hold's row (FileHolds::Reconcile) instead of
// recording.
TEST_F(AtimeTest, AWritersReleaseOfAnUnsettledRelinkKeepsItsWrittenHold) {
  Start();
  checker_->RecordViolations(true);  // The corrupt row, a finding.
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  auto [rw, rw_fh] = Open(tmp.id, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "its record failed";
  std::unique_ptr<AtLookupEnd> corrupt = CorruptRowAtLookupEnd(tmp.id);
  Lookup(kRootInode, "named");
  observers_->Remove(corrupt.get());
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "the settle failed";
  RepairRows();
  ASSERT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(true)));
  ASSERT_EQ(Release(tmp.id, rw_fh).error, 0);
  EXPECT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(true)));
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);  // The next settle.
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id)) << "settled";
  EXPECT_TRUE(fs_->bookkeeping().IsWritten(tmp.id));
  EXPECT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(true)));
  EXPECT_THAT(checker_->violations(), Not(Contains(HasSubstr("written-kind"))));
  EXPECT_THAT(checker_->violations(), Not(Contains(HasSubstr("held-row"))));
}

// The same unsettled relink's last RELEASE, through a read-only open
// (`flags` O_RDONLY: the record, FillReleasedAttrs) or a writable one (the
// writer's own last release), reads and records no xattr: a relinked
// object a mapping may still punch is in no model with mappings
// (formal/dcfs_atime.tla's ASSUME), so its set is not recorded at its
// release, as RecordXattrs records none for it at a probe; the set stays
// as it was, unknown, for a request to read.
class UnsettledRelinkXattrsTest
    : public AtimeTest,
      public testing::WithParamInterface<bedrock::NamedInput<int>> {};

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, UnsettledRelinkXattrsTest,
    testing::Values(bedrock::NamedInput<int>{"AReaders", O_RDONLY},
                    bedrock::NamedInput<int>{"AWriters", O_RDWR}),
    bedrock::CaseName());

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(UnsettledRelinkXattrsTest, ItsLastReleaseReadsNoXattrs) {
  int flags = GetParam().input;
  Start();
  checker_->RecordViolations(true);  // The corrupt row, a finding.
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  auto [open, fh] = Open(tmp.id, flags);
  ASSERT_EQ(open.error, 0);
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "its record failed";
  std::unique_ptr<AtLookupEnd> corrupt = CorruptRowAtLookupEnd(tmp.id);
  Lookup(kRootInode, "named");
  observers_->Remove(corrupt.get());
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "the settle failed";
  RepairRows();
  ASSERT_THAT(ListXattrs(ctx_, tmp.id),
              IsOkAndHolds(::testing::Eq(std::nullopt)));
  Calls() = XattrCalls();
  ASSERT_EQ(Release(tmp.id, fh).error, 0);
  EXPECT_THAT(Calls().listxattr, IsEmpty());
  EXPECT_THAT(Calls().getxattr, IsEmpty());
  EXPECT_THAT(ListXattrs(ctx_, tmp.id),
              IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// A2: the same unsettled reinstatement's last FORGET, before any settle:
// its record goes (ForgetRecord), and so does the written hold the
// reinstatement wrote with the row, which no written_ entry or record
// stands for any more (formal/dcfs_atime.tla, FForget: the kernel forgot
// it, so no mapping of it is left).
TEST_F(AtimeTest, TheLastForgetOfAnUnsettledRelinkEndsItsWrittenHold) {
  Start();
  checker_->RecordViolations(true);  // The corrupt row, a finding.
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "its record failed";
  std::unique_ptr<AtLookupEnd> corrupt = CorruptRowAtLookupEnd(tmp.id);
  Lookup(kRootInode, "named");
  observers_->Remove(corrupt.get());
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "the settle failed";
  RepairRows();
  ASSERT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(true)));
  // A sync point clears the reinstatement's mutation row; a mapping of the
  // object may store after it.
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(DirtyReason(tmp.id), IsOkAndHolds(std::nullopt));
  uint64_t lookups = LookupsHeld(fs_->bookkeeping(), tmp.id);
  ASSERT_NE(lookups, 0u);
  FillSnapshot before = BeginFill(ctx_);
  Forget(tmp.id, lookups);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  EXPECT_FALSE(fs_->bookkeeping().IsWritten(tmp.id));
  EXPECT_THAT(HeldWritten(tmp.id), IsOkAndHolds(std::nullopt));
  // As any written file's last FORGET (FForget): the row an unseen store's,
  // and a guard event.
  EXPECT_THAT(DirtyReason(tmp.id),
              IsOkAndHolds(Optional(std::string("store"))));
  EXPECT_FALSE(CanFill(ctx_, before, tmp.id));
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);  // The checker's look.
  EXPECT_THAT(checker_->violations(), Not(Contains(HasSubstr("written-kind"))));
  EXPECT_THAT(checker_->violations(), Not(Contains(HasSubstr("held-row"))));
}

TEST_F(AtimeTest, TheLastForgetOfAnUnsettledOutsideLinkEndsItsWrittenHold) {
  Start();
  checker_->RecordViolations(true);  // The corrupt row, a finding.
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_OK_AND_ASSIGN(FileDescriptor outside,
                       OpenNode(ctx_, tmp.id, O_PATH | O_NOFOLLOW));
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  ASSERT_OK_AND_ASSIGN(FileDescriptor root,
                       OpenNode(ctx_, kRootInode, O_RDONLY | O_DIRECTORY));
  ASSERT_THAT(BackingLinkat(outside, "", root, "named", AT_EMPTY_PATH), IsOk());
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "its record failed";
  std::unique_ptr<AtLookupEnd> corrupt = CorruptRowAtLookupEnd(tmp.id);
  Lookup(kRootInode, "named");
  observers_->Remove(corrupt.get());
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "the settle failed";
  RepairRows();
  ASSERT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(true)));
  // A sync point clears the reinstatement's mutation row; a mapping of the
  // object may store after it.
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(DirtyReason(tmp.id), IsOkAndHolds(std::nullopt));
  uint64_t lookups = LookupsHeld(fs_->bookkeeping(), tmp.id);
  ASSERT_NE(lookups, 0u);
  FillSnapshot before = BeginFill(ctx_);
  Forget(tmp.id, lookups);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  EXPECT_FALSE(fs_->bookkeeping().IsWritten(tmp.id));
  EXPECT_THAT(HeldWritten(tmp.id), IsOkAndHolds(std::nullopt));
  // As any written file's last FORGET (FForget): the row an unseen store's,
  // and a guard event.
  EXPECT_THAT(DirtyReason(tmp.id),
              IsOkAndHolds(Optional(std::string("store"))));
  EXPECT_FALSE(CanFill(ctx_, before, tmp.id));
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);  // The checker's look.
  EXPECT_THAT(checker_->violations(), Not(Contains(HasSubstr("written-kind"))));
  EXPECT_THAT(checker_->violations(), Not(Contains(HasSubstr("held-row"))));
}

// A LINK of a removed object whose reinstatement cannot write the written
// hold (its insert refused) is undone whole (RecordRelinked's one
// transaction): no row and no hold, and the record stays, named, so the
// next resolve of the name gives the row back with its written hold.
TEST_F(AtimeTest, ALinkWhoseWrittenHoldIsRefusedKeepsItsRecord) {
  Start();
  checker_->RecordViolations(true);
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  // As does one whose object's handle cannot be read.
  NameToHandleFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "unread").first.error, 0);
  EXPECT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_held BEFORE INSERT ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
  EXPECT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  EXPECT_THAT(HeldWritten(tmp.id), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(GetAttr(ctx_, tmp.id), StatusIs(absl::StatusCode::kNotFound));
  ASSERT_EQ(Lookup(kRootInode, "named").first.error, 0);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  EXPECT_TRUE(fs_->bookkeeping().IsWritten(tmp.id));
  EXPECT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(true)));
  EXPECT_THAT(checker_->violations(), Not(Contains(HasSubstr("written-kind"))));
  EXPECT_THAT(checker_->violations(), Not(Contains(HasSubstr("held-row"))));
}

// The same FORGET whose record cannot commit (here the end of the hold
// refused): the written hold stays, the file a written one again to stand for
// it, and the failure is logged; the next start's late close ends the hold and
// marks the row (WrittenClose).
TEST_F(AtimeTest, TheLastForgetOfAnUnsettledRelinkWhoseRecordFailsKeepsIt) {
  Start();
  checker_->RecordViolations(true);  // The corrupt row, the left hold.
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  std::unique_ptr<AtLookupEnd> corrupt = CorruptRowAtLookupEnd(tmp.id);
  Lookup(kRootInode, "named");
  observers_->Remove(corrupt.get());
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "the settle failed";
  RepairRows();
  uint64_t lookups = LookupsHeld(fs_->bookkeeping(), tmp.id);
  ASSERT_NE(lookups, 0u);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_end BEFORE DELETE ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  {
    AllLogCapture log;
    Forget(tmp.id, lookups);
    EXPECT_EQ(log.Count(absl::LogSeverity::kError,
                        absl::StrCat("could not record the attributes of 1 "
                                     "written inode(s) forgotten by the "
                                     "kernel (the first ",
                                     tmp.id)),
              1)
        << log.Dump();
  }
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_end"), IsOk());
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  EXPECT_TRUE(fs_->bookkeeping().IsWritten(tmp.id));
  EXPECT_THAT(HeldWritten(tmp.id), IsOkAndHolds(Optional(true)));
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_THAT(HeldWritten(tmp.id), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(DirtyReason(tmp.id), IsOkAndHolds(Ne(std::nullopt)));
}

// ... and until then no reply records the file's attributes. A store that a
// mapping made after the last sync point has no dirty row, as the one that the
// FORGET would have written failed: recorded, its size would outlive a power
// loss that undoes the store.
TEST_F(AtimeTest, AStoreWhoseLastForgetFailedIsNotTrustedAfterAPowerLoss) {
  Start();
  checker_->RecordViolations(true);  // The corrupt row, a finding.
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_OK_AND_ASSIGN(FileDescriptor outside,
                       OpenNode(ctx_, tmp.id, O_PATH | O_NOFOLLOW));
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  ASSERT_OK_AND_ASSIGN(FileDescriptor root,
                       OpenNode(ctx_, kRootInode, O_RDONLY | O_DIRECTORY));
  ASSERT_THAT(BackingLinkat(outside, "", root, "named", AT_EMPTY_PATH), IsOk());
  std::unique_ptr<AtLookupEnd> corrupt = CorruptRowAtLookupEnd(tmp.id);
  Lookup(kRootInode, "named");
  observers_->Remove(corrupt.get());
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "the settle failed";
  RepairRows();
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(DirtyReason(tmp.id), IsOkAndHolds(std::nullopt));
  AppendToFile(Path("named"), "stored");
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_end BEFORE DELETE ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  ForgetHeld(tmp.id);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_end"), IsOk());
  // The first request after the FORGET still settles the row given back.
  EXPECT_EQ(Lookup(kRootInode, "named").second.attr.size, 6u);
  EXPECT_EQ(Getattr(tmp.id).second.size, 6u);
  EXPECT_EQ(Getattr(tmp.id).second.size, 6u);
  EXPECT_THAT(checker_->violations(), Not(Contains(HasSubstr("held-row"))));

  ASSERT_THAT(BackingTruncate(Path("named"), 0), IsOk());
  ASSERT_THAT(Restart("another boot"), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_TRUE(!attr.valid || attr.st.st_size == 0)
      << "the size of the store that the power loss undid: " << attr.st.st_size;
}

// Finding 4: DESTROY with a removed object held for reading that a link
// named but could not record: DESTROY's record of the name gives it its
// row back while the dead mount still holds it, so its attributes stay
// unknown and its hold keeps its held_inodes row for the next start.
TEST_F(AtimeTest, DestroyKeepsTheHoldOfANamedRemovedObject) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  ASSERT_EQ(Open(tmp.id, O_RDONLY).first.error, 0);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_row BEFORE INSERT ON "
                       "inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  Link(tmp.id, kRootInode, "named");
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_row"), IsOk());
  EndSession(se_);
  se_ = nullptr;
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(HeldRow(tmp.id), IsHeldRow(false));
}

// Finding 2 (main's): an object written while removed, whose writer was
// released before the link (a MAP_SHARED mapping of it may still store),
// is a written file once linked: its attributes stay unknown past its
// reader's last release, until its last FORGET reconciles them.
TEST_F(AtimeTest, AnObjectWrittenWhileRemovedStaysUnknownAfterItsLink) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  auto [ro, ro_fh] = Open(tmp.id, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  auto [rw, rw_fh] = Open(tmp.id, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  ASSERT_EQ(Release(tmp.id, rw_fh).error, 0);
  ASSERT_EQ(Link(tmp.id, kRootInode, "named").error, 0);
  ASSERT_EQ(Release(tmp.id, ro_fh).error, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_FALSE(attr.valid);
}

// A failed open does not end a hold whose last release could not record
// (the release put the file back in the hold): only a record ends it.
TEST_F(AtimeTest, AFailedOpenKeepsTheHoldOfAFailedRecord) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_dirty BEFORE INSERT ON "
                       "dirty BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  EXPECT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_dirty"), IsOk());
  // chattr +i behind dcfs: the writable open fails its open-time check
  // (EPERM), before any phase 1.
  auto set_immutable = [&](bool on) {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
    int flags = 0;
    ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(fd, &flags), IsOk());
    flags = on ? (flags | FS_IMMUTABLE_FL) : (flags & ~FS_IMMUTABLE_FL);
    ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(fd, &flags), IsOk());
  };
  set_immutable(true);
  EXPECT_EQ(Open(f, O_WRONLY).first.error, -EPERM);
  set_immutable(false);
  ASSERT_THAT(RefreshAttrs(ctx_, f), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
}

// The start ends a hold whose file has a mutation's dirty row (a chmod
// while it was held) without touching that row: it stays a mutation's,
// with its seq (the late close of a mutation's row only ends the hold).
TEST_F(AtimeTest, TheStartKeepsAHeldFilesMutationRow) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Chmod(f, 0600).error, 0);
  auto row = [&]() -> absl::StatusOr<std::pair<int64_t, int64_t>> {
    absl::StatusOr<sqlite3::Statement *> stmt =
        db_.Prepared("SELECT reason = 'atime', seq FROM dirty WHERE inode = ?");
    if (!stmt.ok()) return stmt.status();
    absl::Cleanup reset = [&stmt] { (*stmt)->Reset().IgnoreError(); };
    if (absl::Status bound = (*stmt)->Bind(1, f); !bound.ok()) return bound;
    absl::StatusOr<bool> found = (*stmt)->Step();
    if (!found.ok()) return found.status();
    if (!*found) return absl::NotFoundError("no dirty row");
    return std::pair<int64_t, int64_t>((*stmt)->Column<int64_t>(0),
                                       (*stmt)->Column<int64_t>(1));
  };
  ASSERT_OK_AND_ASSIGN(auto before, row());
  ASSERT_EQ(before.first, 0) << "a mutation's row";
  AttrsAtTheProbesEnd at_probe(f);
  observers_->Add(&at_probe);
  ASSERT_THAT(Restart("boot"), IsOk());
  observers_->Remove(&at_probe);
  EXPECT_THAT(row(), IsOkAndHolds(before));
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  // Nothing recorded by the late close: the recovery's unknown row stands
  // to the probe's end (the start's re-read reads it after).
  EXPECT_THAT(at_probe.valid, ::testing::Optional(false));
}

// After a crash, an atime-only row (a file only read) makes its attributes
// unknown and nothing else: its names, xattrs and the listing it is in
// stay, and the start does not probe it. The start's re-read then reads the
// attributes again.
TEST_F(AtimeTest, RecoveryOfAnAtimeOnlyRowForgetsOnlyItsAttributes) {
  MakeOldFile();
  const uint8_t v[] = {'v'};
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.k", v, 0), IsOk());
  Start();
  ASSERT_THAT(PopulateDirectory(ctx_, kRootInode), IsOk());
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Getxattr(f, "user.k").error, 0);
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(Dirty(), ElementsAre(f));
  AttrsAtTheProbesEnd at_probe(f);
  observers_->Add(&at_probe);
  ASSERT_THAT(Restart("boot"), IsOk());
  observers_->Remove(&at_probe);
  EXPECT_THAT(at_probe.valid, ::testing::Optional(false));
  EXPECT_THAT(GetAttr(ctx_, f), IsOkAndHolds(Field(&CachedAttr::valid, true)));
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "f"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)))
      << "its name";
  EXPECT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(true))
      << "the listing it is in";
  EXPECT_THAT(GetXattr(ctx_, f, "user.k"),
              IsOkAndHolds(::testing::Optional(::testing::Eq("v"))))
      << "its xattrs";
}

// On a noatime mount a listing stamps nothing.
TEST_F(AtimeTest, ReaddirOnANoatimeMountStampsNothing) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  RemountSource(MS_NOATIME);
  Start();
  ASSERT_EQ(ctx_.atime, AtimePolicy::kNever);
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(List(d, false), IsOk());
  const absl::Time listed = CachedAtime(d);
  ASSERT_THAT(List(d, false), IsOk());
  EXPECT_EQ(CachedAtime(d), listed);
}

// --- the injected clock ----------------------------------------------------
//
// DirCacheFS reads the time only through Context::now: the periodic sync
// point and relatime at read-open. A SimulatedClock makes both deterministic.

class ClockTest : public DirCacheFSTest {
 protected:
  // The kernel's default period, and an expiry of zero, so that every
  // dirty row drives the periodic sync point (the tests of the expiry set
  // their own).
  void SetUp() override {
    DirCacheFSTest::SetUp();
    // Clearly more than the day after which relatime stamps in any case: at
    // just a day it would depend on the second in which a file was made.
    constexpr absl::Duration kPastTheFiles = absl::Hours(48);
    ASSERT_OK_AND_ASSIGN(absl::Time now, ctx_.now().ToStatusOr());
    clock_.SetTime(absl::FromUnixSeconds(absl::ToUnixSeconds(now)) +
                   kPastTheFiles);
    ctx_.now = [this]() -> ClockReading {
      if (clock_failure_ != 0) return ClockReading::Failed(clock_failure_);
      return clock_.TimeNow();
    };
    ctx_.writeback = {.period = WritebackSettings::kKernelPeriod,
                      .expiry = absl::ZeroDuration()};
    // (A failure of a directory's fsync is no word on its data there.)
    scheme_ = SyncScheme::kEachObjectAndAsk;
  }

  // An empty request, at which the periodic sync point is considered.
  void Tick() {
    struct fuse_getattr_in in = {};
    std::string body;
    AppendBytes(body, in);
    EXPECT_EQ(Send(FUSE_GETATTR, static_cast<uint64_t>(kRootInode), body).error,
              0);
    EndSyncPoint();
  }

  // Started over a mount that keeps a time that changes alone in memory
  // (lazytime): dcfs cannot read the flags of the mount, and assumes so.
  void StartLazily() {
    Start();
    ctx_.source_mount_id = 0;  // No mount has it.
    ASSERT_TRUE(LookForHeldTimes(ctx_));
  }

  // One `after` a change, without which a point that failed is not tried again.
  void TickAfterAChange(absl::Duration after) {
    ASSERT_EQ(Setxattr(kRootInode, "user.changed", "").error, 0);
    clock_.AdvanceTime(after);
    Tick();
  }

  // The access time in `id`'s row, current or not (a recovered row keeps
  // its last one as a hint).
  absl::Time RowAtime(InodeId id) {
    absl::StatusOr<CachedAttr> attr = GetAttr(ctx_, id);
    EXPECT_THAT(attr,
                IsOkAndHolds(Field(&CachedAttr::times, Ne(std::nullopt))));
    if (!attr.ok() || !attr->times.has_value()) return absl::InfinitePast();
    return attr->times->atime;
  }

  // From the start on past every time of the source's files.
  absl::SimulatedClock clock_;
  // The errno a read of the clock fails with, if not 0.
  int clock_failure_ = 0;
};

// The periodic sync point runs once the interval has elapsed on the
// injected clock, not before, and exactly once; a descriptor held for a
// written file survives it (the FORGET after it still re-reads through the
// held descriptor).
TEST_F(ClockTest, PeriodicSyncPointFollowsTheInjectedClock) {
  WriteFile(Path("f"));
  Start();
  SyncCount syncs;
  observers_->Add(&syncs);
  absl::Cleanup stop = [&observers = *observers_, &syncs] {
    observers.Remove(&syncs);
  };
  // A LOOKUP, not Id(): the FORGET below must forget a lookup the kernel
  // was handed (the invariant checks' lookup-count).
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  AppendToFile(Path("f"), "stored");
  ASSERT_EQ(Release(f, fh).error, 0);  // written, held
  ASSERT_THAT(Dirty(), Contains(f));
  ASSERT_EQ(syncs.count, 0);

  clock_.AdvanceTime(absl::Seconds(4));
  Tick();
  EXPECT_EQ(syncs.count, 0) << "before the interval has elapsed";

  clock_.AdvanceTime(absl::Seconds(2));
  Tick();
  EXPECT_EQ(syncs.count, 1) << "once, after it";
  Tick();
  EXPECT_EQ(syncs.count, 1) << "not again until another interval has elapsed";

  // The held descriptor is unchanged across the sync point.
  AppendToFile(Path("f"), "after");
  Forget(f, 1);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_TRUE(attr.valid);
  EXPECT_EQ(attr.st.st_size, std::string_view("storedafter").size());
}

// SQLite's own work since the last call, in steps of its virtual machine, but
// for the invariant checker's: a scan of a table is one step of its statement
// (CostCounter), whatever it passes over.
int64_t TakeVirtualMachineSteps(sqlite3::Connection &db) {
  int64_t steps = 0;
  for (sqlite3_stmt *absl_nullable stmt = sqlite3_next_stmt(db.Get(), nullptr);
       stmt != nullptr; stmt = sqlite3_next_stmt(db.Get(), stmt)) {
    int64_t of_this =
        sqlite3_stmt_status(stmt, SQLITE_STMTSTATUS_VM_STEP, /*resetFlg=*/1);
    std::string_view sql = sqlite3_sql(stmt);
    if (!sql.starts_with(InvariantChecker::kSqlMarker)) steps += of_this;
  }
  return steps;
}

// A sync point holds none of the dirty set in memory (docs/rules/design/
// bounded-memory.md), and reads a bounded part of it at each step, between two
// requests, on a backing that cannot be synced too, whose dirty set grows at
// every sync point (row F150): the dearest step of a point over twice as many
// rows is as much work for SQLite. (But for the last step, which counts what is
// left.) The rows are marks alone (MarkDirty: a row may outlive its inode), and
// the line the first failure logs (with its count) comes before both, a minute
// apart.
TEST_F(ClockTest, AStepOfAFailingPointCostsTheSameWhateverTheDirtySetsSize) {
  Start();
  // Ids no inode has: past any this test's few files get.
  constexpr int64_t kFirst = int64_t{1} << 30;
  constexpr int64_t kMany = 1500;  // Chosen: more than two steps read.
  ASSERT_THAT(MarkDirty(ctx_, std::vector<InodeId>{kRootInode}), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat source,
                       BackingFstatat(DirFd::Cwd(), source_));
  FsyncFailsFor() = source.st_ino;
  clock_.AdvanceTime(WritebackSettings::kKernelPeriod);
  Tick();  // The first failure, logged.
  EndSyncPoint();
  std::vector<int64_t> dearest;
  for (int64_t rows : {kMany, 2 * kMany}) {
    std::vector<InodeId> ids(static_cast<size_t>(rows));
    absl::c_iota(ids, kFirst);
    ASSERT_THAT(MarkDirty(ctx_, ids), IsOk());
    clock_.AdvanceTime(WritebackSettings::kKernelPeriod);
    int64_t most = 0;
    TakeVirtualMachineSteps(db_);
    while (fs_->RunDueSyncPoint()) {
      most = std::max(most, TakeVirtualMachineSteps(db_));
    }
    dearest.push_back(most);
  }
  FsyncFailsFor() = 0;
  EXPECT_EQ(dearest[0], dearest[1]);
}

// A file held open for writing, a log or a database, has a row that no point
// clears, so its row drives none: the next is due once it is closed.
TEST_F(ClockTest, AFileHeldOpenForWritingDrivesNoPoint) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_WRONLY);
  ASSERT_EQ(open.error, 0);
  SyncCount syncs;
  observers_->Add(&syncs);
  absl::Cleanup stop = [&observers = *observers_, &syncs] {
    observers.Remove(&syncs);
  };
  clock_.AdvanceTime(WritebackSettings::kKernelPeriod);
  Tick();
  EXPECT_FALSE(ctx_.dirty.any);
  EXPECT_EQ(syncs.count, 0);
  AppendToFile(Path("f"), "stored");
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_TRUE(ctx_.dirty.any);
  clock_.AdvanceTime(WritebackSettings::kKernelPeriod);
  Tick();
  EXPECT_EQ(syncs.count, 1);
  EXPECT_THAT(Dirty(), ::testing::IsEmpty());
}

// The periodic sync point that a mutation's dirty row drives also makes the
// cache durable (its WAL fsynced), so the commits since the last durable
// point stop depending on SQLite's autocheckpoint to become durable.
TEST_F(ClockTest, PeriodicSyncPointMakesTheCacheDurable) {
  Start();
  // Recorded: the one scenario whose traces take Trace.tla's T_ArriveSync,
  // T_SyncClearDirty and T_CacheDurable through a request's sync point
  // (the others call SyncBacking, which has no durable point).
  StartTrace();
  auto [mkdir, d] = Mkdir(kRootInode, "d");
  ASSERT_EQ(mkdir.error, 0);
  ASSERT_THAT(Dirty(), Contains(d));
  counter_.Reset();

  clock_.AdvanceTime(absl::Seconds(5));
  Tick();
  EXPECT_THAT(Dirty(), ::testing::IsEmpty()) << "the sync point ran";
  EXPECT_EQ(counter_.counts().cache_durable_points, 1)
      << "and made the cache durable";
}

// The opcodes dcfs serves no operation for (fuse_wire's UnsupportedRequest:
// here FUSE_POLL, and an opcode this protocol does not know) are answered
// ENOSYS, as libfuse answered the ops dcfs did not fill: no request frame
// begins. A due sync point follows as after any request.
TEST_F(ClockTest, AnUnsupportedOpcodeIsAnsweredEnosysInNoFrame) {
  Start();
  auto [mkdir, d] = Mkdir(kRootInode, "d");
  ASSERT_EQ(mkdir.error, 0);
  ASSERT_THAT(Dirty(), Contains(d));
  clock_.AdvanceTime(WritebackSettings::kKernelPeriod);
  UniqueRecorder recorder;
  observers_->Add(&recorder);
  // chosen: an opcode above every one the protocol names.
  constexpr uint32_t kUnknownOpcode = 9999;
  EXPECT_EQ(Send(FUSE_POLL, static_cast<uint64_t>(kRootInode), "").error,
            -ENOSYS);
  EXPECT_EQ(Send(kUnknownOpcode, static_cast<uint64_t>(kRootInode), "").error,
            -ENOSYS);
  observers_->Remove(&recorder);
  EXPECT_THAT(recorder.checked, ::testing::IsEmpty());
  EXPECT_THAT(recorder.begun, ::testing::IsEmpty());
  EXPECT_THAT(Dirty(), IsEmpty()) << "the sync point ran";
}

// With no dirty row, commits alone (a fill) drive the durable point, once an
// interval has passed since the last sync point, and with no backing
// syscall; with no commit since the last durable point, there is none. A
// periodic sync point with nothing to do still restarts the interval.
TEST_F(ClockTest, CommitsAloneDriveThePeriodicDurablePoint) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/x"));
  WriteFile(Path("f"));
  Start();
  // A sync point now: the start's commits durable, nothing dirty.
  clock_.AdvanceTime(absl::Seconds(5));
  Tick();
  ASSERT_THAT(Dirty(), ::testing::IsEmpty());
  counter_.Reset();

  clock_.AdvanceTime(absl::Seconds(5));
  Tick();
  EXPECT_EQ(counter_.counts().cache_durable_points, 0)
      << "no commit since the last durable point";

  auto [lookup, entry] = Lookup(kRootInode, "f");  // A fill: root's listing.
  ASSERT_EQ(lookup.error, 0);
  ASSERT_THAT(Dirty(), ::testing::IsEmpty());
  clock_.AdvanceTime(absl::Seconds(4));
  Tick();
  EXPECT_EQ(counter_.counts().cache_durable_points, 0)
      << "before the interval has elapsed";
  clock_.AdvanceTime(absl::Seconds(1));
  counter_.Reset();
  Tick();
  EXPECT_EQ(counter_.counts().cache_durable_points, 1)
      << "the fill's commit, once the interval has elapsed";
  EXPECT_EQ(counter_.counts().backing_calls, 0)
      << "a durable point alone reaches no backing filesystem";

  clock_.AdvanceTime(absl::Seconds(5));
  Tick();
  EXPECT_EQ(counter_.counts().cache_durable_points, 1)
      << "not again without another commit";
  auto [dir_lookup, dir_entry] = Lookup(kRootInode, "d");
  ASSERT_EQ(dir_lookup.error, 0);
  auto [fill, fill_entry] =  // Another fill: d's listing.
      Lookup(static_cast<InodeId>(dir_entry.nodeid), "x");
  ASSERT_EQ(fill.error, 0);
  Tick();
  EXPECT_EQ(counter_.counts().cache_durable_points, 1)
      << "nor within an interval of the last sync point, which had nothing "
         "to do";
}

// Records the replies, the sync points' syncfs and the cache's durable
// points, in order.
class ReplyAndDurableOrder : public ProtocolEvents {
 public:
  void Replied(Context &, int) override { order.emplace_back("reply"); }
  void ObjectSyncing(Context &, Ino) override { order.emplace_back("fsync"); }
  void CacheMadeDurable(Context &) override { order.emplace_back("durable"); }
  std::vector<std::string> order;
};

// An FSYNC or FSYNCDIR is a sync point that runs no syncfs: it
// makes durable what the backing filesystem's fsync does and the cache,
// before its reply, with no syncfs; the dirty set stays, and the periodic
// sync point keeps its cadence (an fsync does not restart the interval).
TEST_F(ClockTest, FsyncAndFsyncdirMakeTheCacheDurableBeforeTheReply) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);  // f's row: dirty
  ASSERT_EQ(open.error, 0);
  auto [mkdir, d] = Mkdir(kRootInode, "d");  // the root's and d's rows
  ASSERT_EQ(mkdir.error, 0);
  ReplyAndDurableOrder order;
  observers_->Add(&order);
  clock_.AdvanceTime(absl::Seconds(4));

  ASSERT_EQ(Fsync(f, fh).error, 0);
  EXPECT_THAT(order.order, ElementsAre("durable", "reply")) << "FSYNC";
  ASSERT_EQ(Mkdir(d, "e").first.error, 0);
  order.order.clear();
  ASSERT_EQ(Fsyncdir(d).error, 0);
  EXPECT_THAT(order.order, ElementsAre("durable", "reply")) << "FSYNCDIR";
  EXPECT_THAT(Dirty(), ::testing::IsSupersetOf({kRootInode, f, d}))
      << "no syncfs: the dirty set stays";

  // (d's row counts from the last change, a period ago at most.)
  clock_.AdvanceTime(WritebackSettings::kKernelPeriod);
  order.order.clear();
  Tick();
  EXPECT_THAT(order.order, ElementsAre("reply", "fsync", "fsync", "durable"))
      << "the periodic sync point, an interval after the last one: the root "
         "and d, not f, which is open for writing";
  observers_->Remove(&order);
  ASSERT_EQ(Release(f, fh).error, 0);
}

// An FSYNC with nothing committed since the last durable point fsyncs no WAL:
// the durable point is skipped, not repeated.
TEST_F(ClockTest, FsyncWithNothingCommittedLeavesTheCacheAlone) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Fsync(f, fh).error, 0);
  counter_.Reset();
  ASSERT_EQ(Fsync(f, fh).error, 0);
  EXPECT_EQ(counter_.counts().cache_durable_points, 0);
  ASSERT_EQ(Fsyncdir(kRootInode).error, 0);
  EXPECT_EQ(counter_.counts().cache_durable_points, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
}

// An FSYNC or FSYNCDIR whose durable point fails (the WAL's fsync: an I/O
// error of the cache disk) replies EIO: what dcfs cached about the file may
// not survive a power loss. Nothing marked the commits durable, and no
// later durable point can (DirCacheFS::RunDueSyncPoint says why; row
// F1581): every later FSYNC and FSYNCDIR replies EIO too, though the WAL's
// fsync would return 0.
TEST_F(ClockTest, FailedDurablePointFailsTheFsync) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("gone"), 0755), IsOk());
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  auto [gone_lookup, gone_entry] = Lookup(kRootInode, "gone");
  ASSERT_EQ(gone_lookup.error, 0);
  const InodeId gone = static_cast<InodeId>(gone_entry.nodeid);
  std::string rmdir = "gone";
  rmdir.push_back('\0');
  ASSERT_EQ(Send(FUSE_RMDIR, kRootInode, rmdir).error, 0);  // removed
  ASSERT_EQ(Opendir(gone).error, 0);
  struct Case {
    std::string_view what;
    absl::AnyInvocable<Reply()> send;
  };
  Case cases[] = {
      {.what = "FSYNC", .send = [&] { return Fsync(f, fh); }},
      {.what = "FSYNCDIR", .send = [&] { return Fsyncdir(kRootInode); }},
      {.what = "FSYNCDIR of a removed directory",
       .send = [&] { return Fsyncdir(gone); }},
  };
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0) << "a commit";
  counter_.Reset();
  FsyncFailsFor() = WalInode();
  EXPECT_EQ(cases[0].send().error, -EIO) << cases[0].what;
  FsyncFailsFor() = 0;
  for (Case &c : cases) {
    ASSERT_EQ(Mkdir(kRootInode, c.what).first.error, 0) << "a commit";
    EXPECT_EQ(c.send().error, -EIO) << c.what << ", after the failure";
  }
  EXPECT_EQ(counter_.counts().cache_durable_points, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
}

// No request waits for the periodic sync point (row F3061): a GETATTR
// answered from the cache that finds a row due has its reply before the
// syncfs, which may wake a disk and wait for it. The point ends, with the
// cache's durable point, before the next request is served.
TEST_F(ClockTest, ThePeriodicSyncPointComesAfterTheReply) {
  Start();
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  ReplyAndDurableOrder order;
  observers_->Add(&order);
  clock_.AdvanceTime(absl::Seconds(5));
  Tick();
  EXPECT_THAT(order.order, ElementsAre("reply", "fsync", "durable"));
  observers_->Remove(&order);
}

// A copy that cannot be read (a corrupt held_inodes row: here a
// nanosecond count out of range) is no copy: the last release marks the
// row, ends the hold, and says so at WARNING.
TEST_F(AtimeTest, ALastReleaseWhoseCopyCannotBeReadIsNotClean) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(HeldRow(f), IsHeldRow(true));
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE held_inodes SET atime_ns = "
                                    "2000000000 WHERE inode = ",
                                    f)),
              IsOk());
  AllLogCapture log;
  EXPECT_EQ(Release(f, fh).error, 0);
  EXPECT_THAT(Dirty(), Contains(f));
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "could not read the copy"),
            1)
      << log.Dump();
}

// A periodic sync point that fails says how many dirty rows it keeps and
// how long the backing has gone without a sync point that succeeded, at
// most once a minute while sync points keep failing, each after another change
// (row F150), so that a
// backing that cannot be made durable is seen without a line every period.
// The first failure after a success is logged whatever the minute, and so
// is one whose errno differs from the last line's (fault_shutdown_test's
// read-only case reads the second cause from the log). The backing's
// read-only mark, or a failing fsync of its root, makes each sync point
// fail (SyncfsMadeDurable).
TEST_F(ClockTest, AFailingSyncPointIsWarnedOnceAMinuteWithItsDirtyRows) {
  Start();
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  std::string rows = absl::StrCat("keeping ", Dirty().size(), " dirty");
  AllLogCapture log;
  constexpr std::string_view kFailed = "periodic sync of the backing";
  ASSERT_OK_AND_ASSIGN(struct stat source,
                       BackingFstatat(DirFd::Cwd(), source_));
  FsyncFailsFor() = source.st_ino;

  clock_.AdvanceTime(WritebackSettings::kKernelPeriod);
  Tick();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, kFailed), 1) << log.Dump();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, rows), 1) << log.Dump();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning,
                      "no sync point has succeeded since the start 5s ago"),
            1)
      << log.Dump();

  // A sync point not due (the expiry raised past the rows' age, as a
  // sysctl write does) is no success: failing again within the minute
  // logs no line.
  ctx_.writeback.expiry = absl::Hours(1);
  clock_.AdvanceTime(WritebackSettings::kKernelPeriod);
  Tick();
  ctx_.writeback.expiry = absl::ZeroDuration();
  TickAfterAChange(WritebackSettings::kKernelPeriod);
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, kFailed), 1) << log.Dump();

  TickAfterAChange(absl::Minutes(1));
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, kFailed), 2) << log.Dump();

  // A failure of another errno within the minute is new: logged; the same
  // one again is not.
  FsyncErrno() = EROFS;
  TickAfterAChange(WritebackSettings::kKernelPeriod);
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, kFailed), 3) << log.Dump();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "Read-only file system"), 1)
      << log.Dump();
  TickAfterAChange(WritebackSettings::kKernelPeriod);
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, kFailed), 3) << log.Dump();
  FsyncFailsFor() = 0;
  FsyncErrno() = EIO;

  // A success, then a failure within the minute of the last line: logged,
  // with the success's age.
  TickAfterAChange(WritebackSettings::kKernelPeriod);
  ASSERT_THAT(Dirty(), IsEmpty());
  ASSERT_EQ(Mkdir(kRootInode, "e").first.error, 0);
  FsyncFailsFor() = source.st_ino;
  clock_.AdvanceTime(WritebackSettings::kKernelPeriod);
  Tick();
  FsyncFailsFor() = 0;
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, kFailed), 4) << log.Dump();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning,
                      "the last sync point that succeeded was 5s ago"),
            1)
      << log.Dump();
}

// An inode the kernel holds no lookup of is not recorded as warned about: no
// FORGET would erase the record (a reply that fails after the warning gives
// the kernel no lookup), so each of its stats warns, a minute apart by the
// injected clock so that the daemon's limit
// (NotATimeWarningsAreLimitedToOneAMinuteForTheDaemon) allows each.
TEST_F(ClockTest, ANotATimeOfAnInodeWithNoLookupIsNotRecorded) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  NotATime().mtime = true;
  AllLogCapture log;
  constexpr int kStats = 2;
  for (int i = 0; i < kStats; ++i) {
    ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
    EXPECT_EQ(Getattr(f).first.error, 0);
    clock_.AdvanceTime(absl::Minutes(1));
  }
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "no time"), kStats)
      << log.Dump();
}

// A reply dcfs makes from what it could not record is logged under the
// daemon's one limit for what it serves uncached, the limit a time that is no
// time shares (NotATimeWarningsAreLimitedToOneAMinuteForTheDaemon): one line
// a minute, so a cache that cannot record logs no line per request. Each
// SETATTR here truncates a file and then every statx of it fails, so its
// reply comes from the row (EntryAfterPhase2's fallback).
TEST_F(ClockTest, UncachedFallbackRepliesShareTheDaemonsOneMinuteLimit) {
  for (std::string_view name : {"f", "c1", "c2", "c3"}) {
    WriteFile(Path(name), "data");
  }
  Start();
  // A truncate of `name` to one byte whose every statx after it fails.
  auto truncate_unrecorded = [&](InodeId id, std::string_view name) {
    std::string path = Path(name);
    StatxHook() =
        FailEveryStatxFrom([path] { return FileSize(path).value_or(-1) == 1; });
    struct fuse_setattr_in in = {};
    in.valid = FATTR_SIZE;
    in.size = 1;
    std::string body;
    AppendBytes(body, in);
    Reply reply = Send(FUSE_SETATTR, static_cast<uint64_t>(id), body);
    StatxHook() = {};
    return reply.error;
  };
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId c1, Id("c1"));
  ASSERT_OK_AND_ASSIGN(InodeId c2, Id("c2"));
  ASSERT_OK_AND_ASSIGN(InodeId c3, Id("c3"));
  AllLogCapture log;
  constexpr std::string_view kFallback = "reply: the backing change happened";
  EXPECT_EQ(truncate_unrecorded(c1, "c1"), 0);
  EXPECT_EQ(truncate_unrecorded(c2, "c2"), 0);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError, kFallback), 1) << log.Dump();
  clock_.AdvanceTime(absl::Minutes(1));
  EXPECT_EQ(truncate_unrecorded(c3, "c3"), 0);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError, kFallback), 2) << log.Dump();
  // The same minute's limit holds back a time that is no time.
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  NotATime().mtime = true;
  EXPECT_EQ(Getattr(f).first.error, 0);
  NotATime().mtime = false;
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "no time"), 0) << log.Dump();
}

// The warning set does not outlive the inode's lookups: after the last
// FORGET the kernel has dropped the inode, and a later lookup of it is a new
// lifetime that warns again (the set stays bounded by the live inodes). A
// minute apart, by the injected clock, so the daemon's limit
// (NotATimeWarningsAreLimitedToOneAMinuteForTheDaemon) allows both.
TEST_F(ClockTest, ANotATimeIsWarnedAboutAgainAfterTheLastForget) {
  WriteFile(Path("f"));
  Start();
  AllLogCapture log;
  for (int lifetime = 0; lifetime < 2; ++lifetime) {
    auto [lookup, entry] = Lookup(kRootInode, "f");
    ASSERT_EQ(lookup.error, 0);
    InodeId f = static_cast<InodeId>(entry.nodeid);
    NotATime().mtime = true;
    ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
    EXPECT_EQ(Getattr(f).first.error, 0);
    EXPECT_EQ(Getattr(f).first.error, 0);
    NotATime().mtime = false;
    Forget(f, 1);
    clock_.AdvanceTime(absl::Minutes(1));
  }
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "no time"), 2) << log.Dump();
}

// Beyond once per inode, the warnings of what dcfs serves uncached share one
// limit for the whole daemon, one a minute (docs/rules/design/
// error-worse-than-miss.md), so that a backing full of such times does not
// flood the log: a second inode's warning within the minute is not logged,
// and not recorded as given either, so its next stat after the minute names
// it. The minute is the injected clock's; one set back (the real clock is the
// wall clock) allows a warning at once.
TEST_F(ClockTest, NotATimeWarningsAreLimitedToOneAMinuteForTheDaemon) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  WriteFile(Path("h"));
  Start();
  auto [lookup_f, entry_f] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup_f.error, 0);
  auto [lookup_g, entry_g] = Lookup(kRootInode, "g");
  ASSERT_EQ(lookup_g.error, 0);
  auto [lookup_h, entry_h] = Lookup(kRootInode, "h");
  ASSERT_EQ(lookup_h.error, 0);
  InodeId f = static_cast<InodeId>(entry_f.nodeid);
  InodeId g = static_cast<InodeId>(entry_g.nodeid);
  InodeId h = static_cast<InodeId>(entry_h.nodeid);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  ASSERT_THAT(MarkAttrsUnknown(ctx_, g), IsOk());
  ASSERT_THAT(MarkAttrsUnknown(ctx_, h), IsOk());
  NotATime().mtime = true;
  AllLogCapture log;
  std::string warned_f = absl::StrCat("inode ", f, ": the backing");
  std::string warned_g = absl::StrCat("inode ", g, ": the backing");
  EXPECT_EQ(Getattr(f).first.error, 0);
  EXPECT_EQ(Getattr(g).first.error, 0);
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, warned_f), 1) << log.Dump();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, warned_g), 0) << log.Dump();
  // Still within the minute.
  clock_.AdvanceTime(absl::Minutes(1) - absl::Seconds(1));
  EXPECT_EQ(Getattr(g).first.error, 0);
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, warned_g), 0) << log.Dump();
  clock_.AdvanceTime(absl::Seconds(1));
  EXPECT_EQ(Getattr(g).first.error, 0);
  EXPECT_EQ(Getattr(f).first.error, 0);
  clock_.AdvanceTime(-absl::Hours(1));
  EXPECT_EQ(Getattr(h).first.error, 0);
  NotATime().mtime = false;
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning,
                      absl::StrCat("inode ", h, ": the backing")),
            1)
      << "a clock set back" << log.Dump();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, warned_g), 1) << log.Dump();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, warned_f), 1)
      << "once per inode still" << log.Dump();
}

// A periodic durable point that fails (the WAL's fsync: an I/O error of the
// cache disk) is logged, and the sync point's backing half has still
// cleared the dirty set. Every later durable point fails too, though its
// fsync would return 0, and is logged again; none is recorded
// (DirCacheFS::RunDueSyncPoint says why; row F1581).
TEST_F(ClockTest, FailedPeriodicDurablePointFailsEveryLaterOne) {
  Start();
  auto [mkdir, d] = Mkdir(kRootInode, "d");
  ASSERT_EQ(mkdir.error, 0);
  counter_.Reset();
  {
    AllLogCapture capture;
    FsyncFailsFor() = WalInode();
    clock_.AdvanceTime(absl::Seconds(5));
    Tick();
    FsyncFailsFor() = 0;
    EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning,
                            "fsync of the cache's WAL failed"),
              1)
        << capture.Dump();
  }
  EXPECT_THAT(Dirty(), ::testing::IsEmpty());
  EXPECT_EQ(counter_.counts().cache_durable_points, 0);

  AllLogCapture capture;
  clock_.AdvanceTime(absl::Seconds(5));
  Tick();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning,
                          "fsync of the cache's WAL failed"),
            1)
      << capture.Dump();
  EXPECT_EQ(counter_.counts().cache_durable_points, 0)
      << "the next sync point's durable point returns the failure";
}

// A FORGET or BATCH_FORGET, which has no reply, is followed by a due sync
// point too, whole.
TEST_F(ClockTest, ForgetsAreFollowedByADueSyncPoint) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  auto [lf, ef] = Lookup(kRootInode, "f");
  ASSERT_EQ(lf.error, 0);
  auto [lg, eg] = Lookup(kRootInode, "g");
  ASSERT_EQ(lg.error, 0);
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  counter_.Reset();
  clock_.AdvanceTime(absl::Seconds(5));
  Forget(static_cast<InodeId>(ef.nodeid), 1);
  EndSyncPoint();
  EXPECT_EQ(counter_.counts().cache_durable_points, 1) << "FORGET";
  ASSERT_EQ(Mkdir(kRootInode, "e").first.error, 0);
  clock_.AdvanceTime(absl::Seconds(5));
  BatchForget({{static_cast<InodeId>(eg.nodeid), 1}});
  EndSyncPoint();
  EXPECT_EQ(counter_.counts().cache_durable_points, 2) << "BATCH_FORGET";
}

// docs/design.md "Logging": each sync point is one INFO line with the rows
// it cleared and its duration; none when nothing was dirty.
TEST_F(ClockTest, ASyncPointIsLoggedAtInfoWithItsRows) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  AppendToFile(Path("f"), "stored");
  ASSERT_EQ(Release(f, fh).error, 0);  // written: dirty
  ASSERT_THAT(Dirty(), Contains(f));
  AllLogCapture capture;
  Tick();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo, "sync point"), 0)
      << "before the interval has elapsed\n"
      << capture.Dump();
  clock_.AdvanceTime(absl::Seconds(6));
  Tick();
  ASSERT_EQ(capture.Count(absl::LogSeverity::kInfo, "sync point"), 1)
      << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo,
                          "sync point: cleared 1 dirty rows in "),
            1)
      << capture.Dump();
  Tick();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo, "sync point"), 1)
      << "nothing dirty, no sync point\n"
      << capture.Dump();
}

// The first request to reach the backing after more than 60 seconds says so
// at INFO; a shorter pause does not, and
// neither does a request answered from the cache.
TEST_F(ClockTest, TheFirstBackingAccessAfterAnIdlePeriodIsLoggedAtInfo) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  AllLogCapture capture;
  auto reach_backing = [&] {
    ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
    ASSERT_EQ(Getattr(f).first.error, 0);
  };
  reach_backing();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo, "idle"), 0)
      << "the first access of the run\n"
      << capture.Dump();
  clock_.AdvanceTime(absl::Seconds(30));
  reach_backing();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo, "idle"), 0)
      << "a short pause\n"
      << capture.Dump();
  clock_.AdvanceTime(absl::Seconds(90));
  EXPECT_EQ(Getattr(f).first.error, 0);  // from the cache: attributes valid
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo, "idle"), 0)
      << "a request that did not reach the backing\n"
      << capture.Dump();
  reach_backing();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo,
                          "first backing access after 1m30s idle"),
            1)
      << capture.Dump();
}

// A clock that cannot be read (row F3111; the kernel's own failure:
// clock_fails_test) holds the periodic sync point off, until it can be: no
// request fails over it.
TEST_F(ClockTest, WithoutAClockThePeriodicSyncPointWaits) {
  Start();
  SyncCount syncs;
  observers_->Add(&syncs);
  absl::Cleanup stop = [&observers = *observers_, &syncs] {
    observers.Remove(&syncs);
  };
  clock_.AdvanceTime(2 * WritebackSettings::kKernelPeriod);
  clock_failure_ = EPERM;
  EXPECT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  EXPECT_THAT(ListDirectory(Path("d")), IsOk()) << "made";
  Tick();
  EXPECT_EQ(syncs.count, 0);
  EXPECT_THAT(Dirty(), Contains(kRootInode));
  clock_failure_ = 0;
  Tick();
  EXPECT_EQ(syncs.count, 0) << "the change's age counts from here";
  clock_.AdvanceTime(2 * WritebackSettings::kKernelPeriod);
  Tick();
  EXPECT_EQ(syncs.count, 1);
  EXPECT_THAT(Dirty(), IsEmpty());
}

// Nor does a listing, which records no access time, or a backing access, after
// which no idle time is told.
TEST_F(ClockTest, WithoutAClockNoTimeIsRecorded) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), kDirMode), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(List(d, false), IsOk());
  absl::Time listed = clock_.TimeNow();
  ASSERT_EQ(RowAtime(d), listed);
  constexpr absl::Duration kDay = absl::Hours(24);  // makes a stamp due
  clock_.AdvanceTime(kDay);
  clock_failure_ = EPERM;
  AllLogCapture capture;
  EXPECT_THAT(List(d, false), IsOk());
  EXPECT_EQ(RowAtime(d), listed);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d), IsOk());
  EXPECT_EQ(Getattr(d).first.error, 0);
  clock_failure_ = 0;
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d), IsOk());
  EXPECT_EQ(Getattr(d).first.error, 0);
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo, " idle ("), 0)
      << capture.Dump();
}

// The times of a placeholder dcfs makes are the clock's: without it the kernel
// is answered the one it holds, whose lookup must not fail
// (EntryOfKnownDirectory), and where it holds none, the error.
TEST_F(ClockTest, WithoutAClockNoPlaceholderIsMade) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("p"), kDirMode), IsOk());
  Start();
  FakePlaceholder("p");
  auto [lookup, entry] = Lookup(kRootInode, "p");
  ASSERT_EQ(lookup.error, 0);
  InodeId p = static_cast<InodeId>(entry.nodeid);
  clock_.AdvanceTime(absl::Hours(1));
  clock_failure_ = EPERM;
  auto [again, held] = Lookup(kRootInode, "p");
  EXPECT_EQ(again.error, 0);
  EXPECT_EQ(held.attr.ctime, entry.attr.ctime);
  Forget(p, 2);
  EXPECT_EQ(Getattr(p).first.error, -EPERM);
}

// The limit on the lines about what is not cached needs the time: without it
// each is logged.
TEST_F(ClockTest, WithoutAClockANotATimeIsWarnedAbout) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId g, Id("g"));
  clock_failure_ = EPERM;
  AllLogCapture log;
  NotATime().mtime = true;
  for (InodeId id : {f, g}) {
    ASSERT_THAT(MarkAttrsUnknown(ctx_, id), IsOk());
    EXPECT_EQ(Getattr(id).first.error, 0);
  }
  NotATime().mtime = false;
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "no time"), 2) << log.Dump();
}

// A LOOKUP or a listing answered though the backing failed a read says so once
// a minute, by a line and a limit of their own: nothing changed on the backing,
// and the cache did not fail, whose line must not be held back by them.
TEST_F(ClockTest, AFailedReadIsWarnedAboutAsOne) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), kDirMode), IsOk());
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "d");
  ASSERT_EQ(lookup.error, 0);
  InodeId d = static_cast<InodeId>(entry.nodeid);
  constexpr std::string_view kLine = "could not be read again";
  ASSERT_THAT(List(d, false), IsOk());
  AllLogCapture log;
  auto fail_a_read = [&] {
    ASSERT_THAT(MarkAttrsUnknown(ctx_, d), IsOk());
    OpenByHandleFailures() = {EIO};
  };
  fail_a_read();
  EXPECT_EQ(Lookup(kRootInode, "d").first.error, 0);
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, kLine), 1) << log.Dump();
  fail_a_read();
  EXPECT_THAT(PlusEntries(d), IsOk());
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, kLine), 1) << log.Dump();
  clock_.AdvanceTime(absl::Minutes(1));
  fail_a_read();
  EXPECT_THAT(PlusEntries(d), IsOk());
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, kLine), 2) << log.Dump();
  EXPECT_EQ(log.Count(absl::LogSeverity::kError, ""), 0) << log.Dump();
  EXPECT_TRUE(MayWarnUncached(ctx_)) << "its own line can still come";
}

// ... and so does a LOOKUP answered with the placeholder the kernel holds, as
// the parent's attributes, which a new one takes its times from, cannot be
// read.
TEST_F(ClockTest, AParentThatCannotBeReadIsWarnedAboutAsOne) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("p"), kDirMode), IsOk());
  Start();
  FakePlaceholder("p");
  auto [lookup, entry] = Lookup(kRootInode, "p");
  ASSERT_EQ(lookup.error, 0);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, kRootInode), IsOk());
  StatxFailure() = EIO;
  AllLogCapture log;
  auto [again, held] = Lookup(kRootInode, "p");
  EXPECT_EQ(StatxFailure(), 0) << "the parent's";
  EXPECT_EQ(again.error, 0);
  EXPECT_EQ(held.nodeid, entry.nodeid);
  EXPECT_EQ(
      log.Count(absl::LogSeverity::kWarning, "inode 1: its attributes could"),
      1)
      << log.Dump();
  EXPECT_EQ(log.Count(absl::LogSeverity::kError, ""), 0) << log.Dump();
}

// A listing stamps the access time the backing mount's rule
// gives (relatime: if the cached one is not after the modification or
// change time, or is a day old) in the cache, from the injected clock, and
// never on the backing filesystem, whose listing was dcfs's own population.
// A later refresh from the backing filesystem keeps the later stamp, an
// explicit SETATTR replaces it, and it survives a restart.
TEST_F(ClockTest, ReaddirStampsTheAtimeInTheCacheOnly) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/f"));
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names, List(d, false));
  ASSERT_THAT(names, Contains("f"));
  const absl::Time backing = BackingAtime(Path("d"));
  // The simulated clock is months after the directory's times.
  const absl::Time first = clock_.TimeNow();
  EXPECT_EQ(RowAtime(d), first);
  // Within the day: unchanged, by either kind of listing.
  clock_.AdvanceTime(absl::Hours(2));
  ASSERT_THAT(List(d, true), IsOk());
  EXPECT_EQ(RowAtime(d), first);
  // A day later: the new time.
  clock_.AdvanceTime(absl::Hours(23));
  ASSERT_THAT(List(d, false), IsOk());
  const absl::Time second = clock_.TimeNow();
  EXPECT_EQ(RowAtime(d), second);
  EXPECT_EQ(BackingAtime(Path("d")), backing) << "written to the backing";

  // A create in d: phase 3 re-reads d's attributes from the backing
  // filesystem, whose atime is older; the stamp stays.
  Created g = Create(d, "g", O_WRONLY);
  ASSERT_EQ(g.reply.error, 0);
  ASSERT_EQ(Release(g.id, g.fh).error, 0);
  EXPECT_EQ(RowAtime(d), second);

  // An explicit access time replaces it, older or not.
  const absl::Time set = absl::FromUnixSeconds(1'000'000'000);
  ASSERT_EQ(SetAtime(d, set).error, 0);
  EXPECT_EQ(BackingAtime(Path("d")), set);
  EXPECT_EQ(RowAtime(d), set);
  // Then a listing stamps again (not after mtime).
  ASSERT_THAT(List(d, false), IsOk());
  EXPECT_EQ(RowAtime(d), second);

  // The next process finds the stamp in the row.
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_EQ(RowAtime(d), second);
}

// So does a READLINK of a symlink, whose target the cache serves.
TEST_F(ClockTest, ReadlinkStampsTheAtimeInTheCacheOnly) {
  ASSERT_THAT(BackingSymlinkat("target", DirFd::Cwd(), Path("s")), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId s, Id("s"));
  ASSERT_EQ(Send(FUSE_READLINK, static_cast<uint64_t>(s), "").error, 0);
  const absl::Time backing = BackingAtime(Path("s"));
  clock_.AdvanceTime(absl::Hours(48));
  ASSERT_EQ(Send(FUSE_READLINK, static_cast<uint64_t>(s), "").error, 0);
  EXPECT_EQ(RowAtime(s), clock_.TimeNow());
  EXPECT_EQ(BackingAtime(Path("s")), backing) << "written to the backing";
}

// F3156. What dcfs lists of a directory whose access time is due (relatime),
// and what moves that time. No listing dcfs makes moves the source's; a
// program's own moves the row's.
class ListingAtimeTest : public ClockTest {
 protected:
  // Longer than relatime leaves an access time alone.
  static constexpr absl::Duration kDue = absl::Hours(48);

  // Starts dcfs, with a cold cache, over a directory d with a file f.
  void StartOverOldDirectory() {
    for (std::string_view name : {"d", "probe"}) {
      ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(name), kDirMode), IsOk());
      WriteFile(Path(absl::StrCat(name, "/f")));
      SetTimes(Path(name), kOldAtimeAgo, kOldMtimeAgo);
    }
    old_ = BackingAtime(Path("d"));
    absl::Time probe = BackingAtime(Path("probe"));
    ASSERT_THAT(ListDirectory(Path("probe")), IsOk());
    ASSERT_GT(BackingAtime(Path("probe")), probe)
        << "a listing on this backing filesystem does not move access times";
    Start();
    d_ = static_cast<InodeId>(Lookup(kRootInode, "d").second.nodeid);
    ASSERT_NE(d_, 0);
    ASSERT_EQ(RowAtime(d_), old_);
  }

  // The access time of a stat of d.
  absl::Time Served() {
    auto [reply, attr] = Getattr(d_);
    EXPECT_EQ(reply.error, 0);
    return absl::FromUnixSeconds(static_cast<int64_t>(attr.atime)) +
           absl::Nanoseconds(attr.atimensec);
  }

  InodeId d_ = 0;
  absl::Time old_;
};

TEST_F(ListingAtimeTest, ALookupInAColdDirectoryMovesNone) {
  StartOverOldDirectory();
  ASSERT_EQ(Lookup(d_, "f").first.error, 0);
  ASSERT_THAT(IsDirComplete(ctx_, d_), IsOkAndHolds(false)) << "listed";
  EXPECT_EQ(BackingAtime(Path("d")), old_);
  EXPECT_EQ(Served(), old_);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d_), IsOk());
  EXPECT_EQ(Served(), old_) << "read again from the source";
}

TEST_F(ListingAtimeTest, ALookupAfterTheListingWasForgottenMovesNone) {
  StartOverOldDirectory();
  ASSERT_THAT(List(d_, false), IsOk());
  absl::Time listed = clock_.TimeNow();
  ASSERT_EQ(Served(), listed);
  clock_.AdvanceTime(absl::Hours(1));
  ASSERT_THAT(MarkDirComplete(ctx_, d_, false), IsOk());
  ASSERT_THAT(db_.Exec("DELETE FROM dentries WHERE name = CAST('f' AS BLOB)"),
              IsOk());
  ASSERT_EQ(Lookup(d_, "f").first.error, 0);
  EXPECT_EQ(BackingAtime(Path("d")), old_);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d_), IsOk());
  EXPECT_EQ(Served(), listed);
}

// The first listing, of both kinds, which reads the source; also of a directory
// whose attributes are unknown, so that they are read for the mount's rule.
TEST_F(ListingAtimeTest, AColdListingMovesTheRowsAlone) {
  StartOverOldDirectory();
  for (bool plus : {false, true}) {
    for (bool known : {true, false}) {
      SCOPED_TRACE(absl::StrCat("plus ", plus, ", known ", known));
      clock_.AdvanceTime(kDue);
      ASSERT_THAT(MarkDirComplete(ctx_, d_, false), IsOk());
      if (!known) ASSERT_THAT(MarkAttrsUnknown(ctx_, d_), IsOk());
      ASSERT_THAT(List(d_, plus), IsOk());
      EXPECT_EQ(Served(), clock_.TimeNow());
      EXPECT_EQ(BackingAtime(Path("d")), old_);
    }
  }
}

// One name unknown, all else known: the listing reads that name alone.
TEST_F(ListingAtimeTest, AListingWithOneUnknownNameMovesTheRowAlone) {
  StartOverOldDirectory();
  ASSERT_THAT(List(d_, false), IsOk());
  for (bool plus : {false, true}) {
    SCOPED_TRACE(plus);
    clock_.AdvanceTime(kDue);
    ASSERT_THAT(MarkUnknown(ctx_, d_, std::vector<std::string>{"f"}), IsOk());
    EXPECT_THAT(List(d_, plus), IsOkAndHolds(Contains("f")));
    EXPECT_EQ(RowAtime(d_), clock_.TimeNow());
    EXPECT_EQ(BackingAtime(Path("d")), old_);
  }
}

// The names read for a listing alone, after a failed read of an inode.
TEST_F(ListingAtimeTest, AReadingOfTheNamesMovesNone) {
  StartOverOldDirectory();
  ASSERT_OK_AND_ASSIGN(DirectoryReading reading, ReadNamesAlone(ctx_, d_, 0));
  EXPECT_THAT(reading.end, IsOk());
  EXPECT_EQ(reading.names.size(), 1u);
  EXPECT_TRUE(reading.names.contains("f"));
  EXPECT_EQ(BackingAtime(Path("d")), old_);
}

TEST_F(ListingAtimeTest, AReadingOfTheNamesSaysThatTheDirectoryIsGone) {
  StartOverOldDirectory();
  ASSERT_THAT(syscalls::unlink(Path("d/f")), IsOk());
  ASSERT_THAT(syscalls::rmdir(Path("d")), IsOk());
  EXPECT_THAT(ReadNamesAlone(ctx_, d_, 0), Not(IsOk()));
}

// A part of a listing after the first, as a program asks for it: relatime moves
// the time again only if the directory has changed meanwhile, strictatime
// always.
TEST_F(ListingAtimeTest, ALaterPartOfAListingIsStampedByTheRuleToo) {
  constexpr off_t kPastItsNames = 1 << 20;
  StartOverOldDirectory();
  ASSERT_THAT(List(d_, false), IsOk());
  absl::Time first = clock_.TimeNow();
  for (bool plus : {false, true}) {
    SCOPED_TRACE(plus);
    clock_.AdvanceTime(absl::Seconds(1));
    ASSERT_THAT(List(d_, plus, kPastItsNames), IsOkAndHolds(IsEmpty()));
    EXPECT_EQ(RowAtime(d_), first);
    ctx_.atime = AtimePolicy::kStrict;
    ASSERT_THAT(List(d_, plus, kPastItsNames), IsOkAndHolds(IsEmpty()));
    first = clock_.TimeNow();
    EXPECT_EQ(RowAtime(d_), first);
    ctx_.atime = AtimePolicy::kRelative;
  }
}

// A source that takes no access time: read-only now, or its mount has
// nodiratime, or its btrfs subvolume was read-only at the start. By what it is
// natively: listing_atime_test, in a guest.
TEST_F(ListingAtimeTest, NoneIsStampedThatTheSourceTakesNot) {
  StartOverOldDirectory();
  ctx_.source_nodiratime = true;
  ASSERT_THAT(List(d_, false), IsOk());
  EXPECT_EQ(RowAtime(d_), old_);
  ctx_.source_nodiratime = false;
  ctx_.source_subvolume_read_only = true;
  ASSERT_THAT(List(d_, false), IsOk());
  EXPECT_EQ(RowAtime(d_), old_);
  ctx_.source_subvolume_read_only = false;
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor clone,
      syscalls::open_tree(DirFd::Cwd(), source_, OPEN_TREE_CLONE));
  ASSERT_THAT(syscalls::mount_setattr(clone, "", AT_EMPTY_PATH,
                                      {.attr_set = MOUNT_ATTR_RDONLY,
                                       .attr_clr = 0,
                                       .propagation = 0,
                                       .userns_fd = 0}),
              IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor root,
                       BackingOpenat(clone, ".", O_RDONLY | O_DIRECTORY));
  ctx_.mounts.Set(std::move(root));
  ASSERT_THAT(List(d_, false), IsOk());
  EXPECT_EQ(RowAtime(d_), old_);
}

// A directory with chattr +A, set on the source before dcfs listed it, then
// taken off and set again through dcfs.
TEST_F(ListingAtimeTest, ADirectoryThatKeepsItsAccessTimeKeepsItInTheRow) {
  auto as_bytes = [](int flags) {
    return std::string(reinterpret_cast<const char *>(&flags), sizeof(flags));
  };
  StartOverOldDirectory();
  ASSERT_OK_AND_ASSIGN(FileDescriptor d, BackingOpenat(DirFd::Cwd(), Path("d"),
                                                       O_RDONLY | O_DIRECTORY));
  int plain = 0;
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(d, &plain), IsOk());
  int keeps = plain | FS_NOATIME_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(d, &keeps), IsOk());
  // The cold listing, and one from the cache after it.
  for (int i = 0; i < 2; ++i) {
    ASSERT_THAT(List(d_, false), IsOk());
    EXPECT_EQ(RowAtime(d_), old_);
  }
  for (bool set : {false, true}) {
    ASSERT_EQ(Ioctl(d_, FS_IOC_SETFLAGS, as_bytes(set ? keeps : plain), 0,
                    FUSE_IOCTL_DIR)
                  .error,
              0);
    clock_.AdvanceTime(kDue);
    absl::Time before = RowAtime(d_);
    ASSERT_THAT(List(d_, false), IsOk());
    EXPECT_EQ(RowAtime(d_), set ? before : clock_.TimeNow());
  }
}

// What is known of the flag goes with the kernel's inode, or it would grow with
// the tree: listed from the cache after that, the directory is stamped.
TEST_F(ListingAtimeTest, TheFlagIsKnownWhileTheKernelHoldsTheDirectory) {
  StartOverOldDirectory();
  ASSERT_OK_AND_ASSIGN(FileDescriptor d, BackingOpenat(DirFd::Cwd(), Path("d"),
                                                       O_RDONLY | O_DIRECTORY));
  int flags = 0;
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(d, &flags), IsOk());
  flags |= FS_NOATIME_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(d, &flags), IsOk());
  for (bool batch : {false, true}) {
    SCOPED_TRACE(batch);
    LearnAtimeFlag(ctx_, d_, d);
    EXPECT_TRUE(ctx_.keeps_atime.contains(d_));
    if (batch) {
      BatchForget({{d_, 1}});
    } else {
      Forget(d_, 1);
    }
    EXPECT_TRUE(ctx_.keeps_atime.empty());
    ASSERT_EQ(Lookup(kRootInode, "d").second.nodeid, d_);
  }
}

// One whose flags cannot be read is stamped as any other, and that is said.
TEST_F(ListingAtimeTest, ADirectoryWhoseFlagsCannotBeReadIsStamped) {
  StartOverOldDirectory();
  WarningCapture capture;
  LearnAtimeFlag(ctx_, d_, FileDescriptor());
  EXPECT_THAT(capture.lines,
              ElementsAre(HasSubstr("could not read the flags")));
  ASSERT_THAT(List(d_, false), IsOk());
  EXPECT_EQ(RowAtime(d_), clock_.TimeNow());
}

// A filesystem that has no such flags says so by one of three errnos.
TEST_F(ListingAtimeTest, AFilesystemWithoutTheFlagsIsNoFailure) {
  StartOverOldDirectory();
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
  WarningCapture capture;
  for (int err : {ENOTTY, EOPNOTSUPP, EINVAL}) {
    FsIoctl() = {.enabled = true, .cmd = FS_IOC_GETFLAGS, .err = err};
    LearnAtimeFlag(ctx_, d_, source);
    EXPECT_EQ(FsIoctl().calls, 1);
  }
  EXPECT_THAT(capture.lines, IsEmpty());
}

// A READDIRPLUS stamps once: where it lists again, as its first name was found
// gone, and where it names one that it cannot read the attributes of.
TEST_F(ListingAtimeTest, AReplyIsStampedOnce) {
  StartOverOldDirectory();
  ASSERT_THAT(List(d_, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f", d_));
  // Each reading of the clock makes a time due again, and SourceStamps is asked
  // of each that is due.
  ctx_.now = [this]() -> ClockReading {
    clock_.AdvanceTime(kDue);
    return clock_.TimeNow();
  };
  constexpr off_t kFirstName = 2;  // after "." and ".."
  auto stamps = [&]() -> int {
    AtBackingCall asked("fstatvfs", [](int /*n*/) {});
    observers_->Add(&asked);
    EXPECT_THAT(ListPart(d_, true, kFirstName, kRoomyListingBuffer), IsOk());
    observers_->Remove(&asked);
    return asked.count();
  };
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  OpenByHandleFailures() = {EIO};
  EXPECT_EQ(stamps(), 1);
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d/f"), 0), IsOk());
  EXPECT_EQ(stamps(), 1);
  EXPECT_THAT(GetAttr(ctx_, f), StatusIs(absl::StatusCode::kNotFound));
}

// Whether a time is taken is no guess where the question fails.
TEST_F(ListingAtimeTest, WhetherTheSourceStampsNeedsARowAndTheMount) {
  constexpr InodeId kNoRow = 12345;  // chosen
  StartOverOldDirectory();
  EXPECT_THAT(SourceStamps(ctx_, options_.proc_dir, kNoRow, clock_.TimeNow()),
              StatusIs(absl::StatusCode::kNotFound));
  mounts_ = MountFds();
  EXPECT_THAT(SourceStamps(ctx_, options_.proc_dir, d_, clock_.TimeNow()),
              StatusIs(absl::StatusCode::kNotFound));
}

// An idmapped source that maps the disk's root alone, to the id by which a stat
// shows an owner that has no mapping: a stat tells d of root's (mapped) from d
// of another's (not) by nothing.
class IdmappedSourceTest : public ListingAtimeTest {
 protected:
  static constexpr uid_t kOverflowId = 65534;  // The kernel's default.
  static constexpr uid_t kUnmapped = 5;        // chosen: not root
  // chosen: what the settings are not
  static constexpr uid_t kOtherOverflow = 4000;

  // SOURCE's root on a mount of its own, idmapped so, with `flags`
  // (MOUNT_ATTR_*).
  absl::StatusOr<FileDescriptor> IdmappedClone(uint64_t flags) {
    ASSIGN_OR_RETURN(FileDescriptor userns,
                     UserNamespaceMappingRootTo(kOverflowId));
    ASSIGN_OR_RETURN(
        FileDescriptor clone,
        syscalls::open_tree(DirFd::Cwd(), source_, OPEN_TREE_CLONE));
    RETURN_IF_ERROR(IdmapDetachedMount(clone, userns));
    RETURN_IF_ERROR(syscalls::mount_setattr(clone, "", AT_EMPTY_PATH,
                                            {.attr_set = flags,
                                             .attr_clr = MOUNT_ATTR__ATIME,
                                             .propagation = 0,
                                             .userns_fd = 0}));
    return BackingOpenat(clone, ".", O_RDONLY | O_DIRECTORY);
  }

  // Starts dcfs over d, `owner`'s, with its access time due and its names in
  // the cache.
  void StartOverDirectoryOf(uid_t owner) {
    StartOverOldDirectory();
    ASSERT_EQ(Lookup(d_, "f").first.error, 0);
    ASSERT_THAT(BackingFchownat(DirFd::Cwd(), Path("d"), owner, 0, 0), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor served,
                         IdmappedClone(MOUNT_ATTR_RELATIME));
    ASSERT_OK_AND_ASSIGN(FileDescriptor no_atime,
                         IdmappedClone(MOUNT_ATTR_NOATIME));
    mounts_.Set(std::move(served));
    mounts_.SetNoAtime(std::move(no_atime),
                       /*id_map=*/std::string(kIdMapNotShown));
    ASSERT_NO_FATAL_FAILURE(ReadAgain());
    ASSERT_OK_AND_ASSIGN(CachedAttr row, GetAttr(ctx_, d_));
    ASSERT_EQ(row.st.st_uid, kOverflowId);
    ASSERT_EQ(row.st.st_gid, kOverflowId);
    observers_->Add(&source_reads_);
  }

  // The record of a change of the settings fails, until refuse_map is dropped.
  absl::Status RefuseTheRecord() {
    return db_.Exec(
        "CREATE TEMP TRIGGER refuse_map BEFORE UPDATE OF source_id_map ON "
        "cache_state BEGIN SELECT RAISE(FAIL, 'refused'); END");
  }

  // The attributes' timeout in a GETATTR's reply for d, and the owner in it.
  std::pair<uint64_t, uid_t> TimeoutAndOwner() {
    std::string body;
    AppendBytes(body, fuse_getattr_in{});
    Reply reply = Send(FUSE_GETATTR, static_cast<uint64_t>(d_), body);
    EXPECT_EQ(reply.error, 0);
    struct fuse_attr_out out{};
    EXPECT_GE(reply.payload.size(), sizeof(out));
    if (reply.payload.size() >= sizeof(out)) ReadBytes(reply.payload, out);
    return {out.attr_valid, out.attr.uid};
  }

  // Takes what the test changed on the source for d's row and its names.
  void ReadAgain() {
    ASSERT_THAT(RefreshAttrs(ctx_, d_), IsOk());
    ASSERT_THAT(PopulateDirectory(ctx_, d_), IsOk());
  }

  void TearDown() override {
    observers_->Remove(&source_reads_);
    ListingAtimeTest::TearDown();
  }

  // The listings of the source.
  AtBackingCall source_reads_{"getdents64", [](int /*n*/) {}};
};

// The source stamps a mapped one, and its time is the row's. Then it is known,
// and the row is stamped as any other, until the kernel forgets the directory.
TEST_F(IdmappedSourceTest, AMappedOwnersTimeMoves) {
  StartOverDirectoryOf(0);
  WarningCapture capture;
  ASSERT_THAT(List(d_, false), IsOk());
  absl::Time moved = BackingAtime(Path("d"));
  EXPECT_GT(moved, old_);
  EXPECT_EQ(RowAtime(d_), moved);
  EXPECT_EQ(source_reads_.count(), 1);
  clock_.AdvanceTime(kDue);
  ASSERT_THAT(List(d_, false), IsOk());
  EXPECT_EQ(RowAtime(d_), clock_.TimeNow());
  EXPECT_EQ(source_reads_.count(), 1);
  for (bool batch : {false, true}) {
    SCOPED_TRACE(batch);
    ctx_.owner_is_mapped[d_] = true;
    if (batch) {
      BatchForget({{d_, 1}});
    } else {
      Forget(d_, 1);
    }
    EXPECT_TRUE(ctx_.owner_is_mapped.empty());
    ASSERT_EQ(Lookup(kRootInode, "d").second.nodeid, d_);
  }
  EXPECT_THAT(capture.lines, IsEmpty());
}

// It does not stamp an unmapped one, and is asked once; again after a chown,
// here to an owner that is mapped, and after a change of the flags.
TEST_F(IdmappedSourceTest, AnUnmappedOwnersTimeDoesNot) {
  StartOverDirectoryOf(kUnmapped);
  WarningCapture capture;
  for (int i = 0; i < 2; ++i) {
    ASSERT_THAT(List(d_, false), IsOk());
    EXPECT_EQ(RowAtime(d_), old_);
    EXPECT_EQ(BackingAtime(Path("d")), old_);
    EXPECT_EQ(source_reads_.count(), 1);
  }
  ASSERT_OK_AND_ASSIGN(FileDescriptor d, BackingOpenat(DirFd::Cwd(), Path("d"),
                                                       O_RDONLY | O_DIRECTORY));
  LearnAtimeFlag(ctx_, d_, d);
  ASSERT_THAT(List(d_, false), IsOk());
  EXPECT_EQ(source_reads_.count(), 2);
  struct fuse_setattr_in chown = {};
  chown.valid = FATTR_UID;
  chown.uid = kOverflowId;
  std::string body;
  AppendBytes(body, chown);
  ASSERT_EQ(Send(FUSE_SETATTR, static_cast<uint64_t>(d_), body).error, 0);
  ASSERT_THAT(List(d_, false), IsOk());
  EXPECT_EQ(source_reads_.count(), 3);
  EXPECT_GT(BackingAtime(Path("d")), old_);
  EXPECT_EQ(RowAtime(d_), BackingAtime(Path("d")));
  EXPECT_THAT(capture.lines, IsEmpty());
}

// An owner that may have no mapping may show otherwise with no change of the
// object, so the kernel asks for it each time; no other.
TEST_F(IdmappedSourceTest, TheKernelKeepsNoOwnerThatMayBeUnmapped) {
  StartOverDirectoryOf(0);
  EXPECT_THAT(TimeoutAndOwner(), Pair(0, kOverflowId));
  mounts_.SetNoAtime(FileDescriptor(), /*id_map=*/"");
  EXPECT_THAT(TimeoutAndOwner(), Pair(Gt(0), kOverflowId));
}

// Of an object read in the request, the settings may have changed before that,
// which only the next request finds: here the recorded ones are not d's.
TEST_F(IdmappedSourceTest, NorOneReadAsTheSettingsChanged) {
  StartOverDirectoryOf(kUnmapped);
  for (bool readable : {true, false}) {
    SCOPED_TRACE(readable);
    ASSERT_THAT(MarkAttrsUnknown(ctx_, d_), IsOk());
    AtBackingCall read("statx", [&](int n) {
      if (n > 1) return;
      ctx_.overflow_ids = {.uid = kOtherOverflow, .gid = kOtherOverflow};
      if (!readable) OpenatFailsOf() = "sys/kernel/overflowuid";
    });
    observers_->Add(&read);
    EXPECT_THAT(TimeoutAndOwner(), Pair(0, kOverflowId));
    observers_->Remove(&read);
    OpenatFailsOf() = {};
    EXPECT_GT(read.count(), 0);
  }
}

// A request that finds the settings changed forgets every owner, in memory too,
// and answers from the source; if it cannot record that, it fails, and the next
// one tries again.
TEST_F(IdmappedSourceTest, ARequestFollowsAChangeOfTheSettings) {
  StartOverDirectoryOf(0);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f", d_));
  ASSERT_THAT(RefreshAttrs(ctx_, f), IsOk());
  ctx_.overflow_ids = {.uid = kOtherOverflow, .gid = kOtherOverflow};
  ctx_.owner_is_mapped[d_] = true;
  ASSERT_THAT(RefuseTheRecord(), IsOk());
  EXPECT_NE(Getattr(d_).first.error, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr kept, GetAttr(ctx_, f));
  EXPECT_EQ(kept.valid, true) << "half of it was recorded";
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_map"), IsOk());

  AtBackingCall read("statx", [](int /*n*/) {});
  observers_->Add(&read);
  EXPECT_EQ(Getattr(d_).second.uid, kOverflowId);
  int reads = read.count();
  EXPECT_GT(reads, 0) << "answered from an old row";
  ASSERT_OK_AND_ASSIGN(CachedAttr forgotten, GetAttr(ctx_, f));
  EXPECT_EQ(forgotten.valid, false);
  EXPECT_TRUE(ctx_.owner_is_mapped.empty());
  EXPECT_EQ(ctx_.overflow_ids, OverflowIds{});
  EXPECT_THAT(GetSourceIdMap(db_),
              IsOkAndHolds(IdMapRecord(std::string(kIdMapNotShown), {})));
  EXPECT_EQ(Getattr(d_).second.uid, kOverflowId);
  EXPECT_EQ(read.count(), reads) << "forgotten twice";
  observers_->Remove(&read);
}

// The source has a time that is not due: nothing is learnt of the owner, and
// the row takes it. So with one due that is not before the clock's: it could
// not have moved in that tick.
TEST_F(IdmappedSourceTest, ATimeThatWasNotDueSaysNothingOfTheOwner) {
  StartOverDirectoryOf(kUnmapped);
  absl::Time recent = clock_.TimeNow() - absl::Hours(1);  // chosen: under a day
  std::array<timespec, 2> times = {absl::ToTimespec(recent),
                                   absl::ToTimespec(old_)};
  ASSERT_THAT(BackingUtimensat(DirFd::Cwd(), Path("d"), times.data(), 0),
              IsOk());
  ASSERT_THAT(List(d_, false), IsOk());
  EXPECT_EQ(source_reads_.count(), 1);
  EXPECT_EQ(RowAtime(d_), recent);
  EXPECT_TRUE(ctx_.owner_is_mapped.empty());
  // One second, not zero: the change time is by the kernel's coarse clock, up
  // to a tick behind the whole second that SetTimes takes, and a time after it
  // is not due.
  SetTimes(Path("d"), 1, kOldMtimeAgo);
  absl::Time later = BackingAtime(Path("d"));
  EXPECT_THAT(SourceStamps(ctx_, options_.proc_dir, d_, later),
              IsOkAndHolds(false));
  EXPECT_TRUE(ctx_.owner_is_mapped.empty());
  EXPECT_THAT(
      SourceStamps(ctx_, options_.proc_dir, d_, later + absl::Nanoseconds(1)),
      IsOkAndHolds(false));
  auto learnt = ctx_.owner_is_mapped.find(d_);
  ASSERT_NE(learnt, ctx_.owner_is_mapped.end());
  EXPECT_FALSE(learnt->second);
}

// The row was stamped while the owner was known as a mapped one, so its
// time is later than the source's, which is due: the source is asked once then
// too.
TEST_F(IdmappedSourceTest, AnUnmappedOwnerIsLearntUnderARowsLaterTime) {
  StartOverDirectoryOf(kUnmapped);
  ctx_.owner_is_mapped[d_] = true;
  ASSERT_THAT(List(d_, false), IsOk());
  absl::Time stamped = clock_.TimeNow();
  ASSERT_EQ(RowAtime(d_), stamped);
  ctx_.owner_is_mapped.clear();
  clock_.AdvanceTime(kDue);
  for (int i = 0; i < 2; ++i) {
    ASSERT_THAT(List(d_, false), IsOk());
    EXPECT_EQ(source_reads_.count(), 1);
    EXPECT_EQ(RowAtime(d_), stamped);
  }
}

// Whether the owner looks unmapped cannot be read, or a step of asking the
// source fails: the listing is answered, that is said, and the source takes the
// time all the same (StampAtime).
TEST_F(IdmappedSourceTest, AFailureLeavesTheTimeToTheSource) {
  constexpr std::string_view kUid = "sys/kernel/overflowuid";
  constexpr std::string_view kGid = "sys/kernel/overflowgid";
  StartOverDirectoryOf(0);
  auto list = [&](absl::FunctionRef<void()> arm) {
    std::array<timespec, 2> old = {absl::ToTimespec(old_),
                                   absl::ToTimespec(old_)};
    ASSERT_THAT(BackingUtimensat(DirFd::Cwd(), Path("d"), old.data(), 0),
                IsOk());
    ASSERT_NO_FATAL_FAILURE(ReadAgain());
    WarningCapture capture;
    arm();
    EXPECT_THAT(List(d_, false), IsOkAndHolds(Contains("f")));
    auto unrecorded = HasSubstr("Could not record the access time");
    EXPECT_THAT(capture.lines, Contains(unrecorded).Times(1));
    // (Said once a minute, so not in each case.)
    EXPECT_THAT(capture.lines,
                Each(AnyOf(unrecorded, HasSubstr("Could not read which ids"))));
    EXPECT_GT(BackingAtime(Path("d")), old_);
    EXPECT_EQ(RowAtime(d_), old_);
    EXPECT_TRUE(ctx_.owner_is_mapped.empty());
  };
  for (std::string_view setting : {kUid, kGid}) {
    SCOPED_TRACE(setting);
    list([&] { OpenatFailsOf() = setting; });
    OpenatFailsOf() = {};
  }
  // The statx before the read, the read, the statx after it.
  auto fail_next = [](int /*n*/) { StatxFailure() = EIO; };
  auto fail_after_next = [](int n) {
    if (n > 1) return;
    StatxHook() = [] { StatxHook() = [] { StatxFailure() = EIO; }; };
  };
  AtBackingCall before("fstatvfs", fail_next);
  AtBackingCall read("statx", fail_after_next);
  AtBackingCall after("getdents64", [&](int n) {
    if (n == 1) fail_next(n);
  });
  for (AtBackingCall *step : {&before, &read, &after}) {
    SCOPED_TRACE(step->count());
    list([&] { observers_->Add(step); });
    observers_->Remove(step);
    EXPECT_GT(step->count(), 0);
  }
  // The rule's second question of the fine clock, of the source's times.
  constexpr absl::Duration kPastTheChange = absl::Hours(10'000);  // chosen
  clock_.AdvanceTime(-kPastTheChange);
  testing::MockFunction<ClockReading()> fine;
  EXPECT_CALL(fine, Call())
      .WillOnce(testing::Return(ClockReading(old_ + kDue)))
      .WillOnce(testing::Return(ClockReading::Failed(EPERM)));
  auto real = std::exchange(ctx_.fine_now, fine.AsStdFunction());
  list([] {});
  ctx_.fine_now = std::move(real);
}

// A program's read whose stamp the cache cannot record (its disk full, here a
// trigger that refuses it) is answered, and the source takes the time instead.
class UnrecordableStampTest : public ListingAtimeTest {
 protected:
  // Starts dcfs over d and a symlink s, whose access times are due by relatime.
  void StartOverOldBoth() {
    ASSERT_THAT(BackingSymlinkat("target", DirFd::Cwd(), Path("s")), IsOk());
    SetTimes(Path("s"), kOldAtimeAgo, kOldMtimeAgo);
    old_link_ = BackingAtime(Path("s"));
    StartOverOldDirectory();
    ASSERT_OK_AND_ASSIGN(s_, Id("s"));
  }

  // A stamp is a write of the access time of a row that is known.
  void RefuseStamps(bool refuse) {
    ASSERT_THAT(
        db_.Exec(refuse ? "CREATE TEMP TRIGGER refuse_stamp BEFORE UPDATE OF "
                          "atime_s ON inodes WHEN OLD.attrs_valid BEGIN "
                          "SELECT RAISE(ABORT, 'refused'); END"
                        : "DROP TRIGGER refuse_stamp"),
        IsOk());
  }

  int Readlink() {
    return Send(FUSE_READLINK, static_cast<uint64_t>(s_), "").error;
  }

  InodeId s_ = 0;
  absl::Time old_link_;
};

// A listing from the cache, and a readlink. The source's time is
// the later one, so it shows once the attributes are read again.
TEST_F(UnrecordableStampTest, AReadFromTheCacheIsStampedOnTheSource) {
  StartOverOldBoth();
  ASSERT_THAT(PopulateDirectory(ctx_, d_), IsOk());  // It stamps nothing.
  RefuseStamps(true);
  WarningCapture capture;
  EXPECT_THAT(List(d_, false), IsOkAndHolds(Contains("f")));
  EXPECT_THAT(capture.lines,
              ElementsAre(HasSubstr("Could not record the access time")));
  EXPECT_GT(BackingAtime(Path("d")), old_);
  EXPECT_EQ(RowAtime(d_), old_);
  EXPECT_EQ(Readlink(), 0);
  EXPECT_GT(BackingAtime(Path("s")), old_link_);
  RefuseStamps(false);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d_), IsOk());
  EXPECT_EQ(Served(), BackingAtime(Path("d")));
}

// Through an open directory too, unless a read failed in it: the source is
// asked for no more then.
TEST_F(UnrecordableStampTest, AnOpenDirectorysListingIsStampedOnTheSource) {
  StartOverOldBoth();
  ASSERT_THAT(PopulateDirectory(ctx_, d_), IsOk());
  RefuseStamps(true);
  for (bool failed_before : {false, true}) {
    SCOPED_TRACE(failed_before);
    if (failed_before) {
      ASSERT_THAT(MarkUnknown(ctx_, d_, std::vector<std::string>{"f"}), IsOk());
      NameToHandleFailure() = EIO;
    }
    absl::Time before = BackingAtime(Path("d"));
    uint64_t fh = OpenDirectoryOf(d_);
    WarningCapture capture;
    ASSERT_OK_AND_ASSIGN(ListingPart part,
                         ListPart(d_, false, 0, kRoomyListingBuffer, fh));
    EXPECT_EQ(NameToHandleFailure(), 0) << "not probed";
    EXPECT_THAT(part.names, Contains("f"));
    EXPECT_THAT(capture.lines,
                Contains(HasSubstr("Could not record the access time")));
    EXPECT_EQ(BackingAtime(Path("d")) > before, !failed_before);
    EXPECT_EQ(RowAtime(d_), old_);
  }
}

// A first listing whose names could still be recorded.
TEST_F(UnrecordableStampTest, AFirstListingIsStampedOnTheSource) {
  StartOverOldBoth();
  RefuseStamps(true);
  EXPECT_THAT(List(d_, true), IsOkAndHolds(Contains("f")));
  EXPECT_THAT(IsDirComplete(ctx_, d_), IsOkAndHolds(true));
  EXPECT_GT(BackingAtime(Path("d")), old_);
  EXPECT_EQ(RowAtime(d_), old_);
}

// A readlink of a target that the cache does not have and cannot record.
TEST_F(UnrecordableStampTest, AReadlinkOfAnUnknownTargetIsStampedOnTheSource) {
  StartOverOldBoth();
  ASSERT_THAT(db_.Exec("DELETE FROM symlinks"), IsOk());
  ASSERT_THAT(db_.Exec("PRAGMA query_only = 1"), IsOk());
  EXPECT_EQ(Readlink(), 0);
  ASSERT_THAT(db_.Exec("PRAGMA query_only = 0"), IsOk());
  EXPECT_GT(BackingAtime(Path("s")), old_link_);
  EXPECT_EQ(RowAtime(s_), old_link_);
}

// Reads whose rule needs attributes that are unknown, with a cache that can
// record neither them nor the time.
TEST_F(UnrecordableStampTest, AReadWithUnknownAttributesIsStampedOnTheSource) {
  StartOverOldBoth();
  ASSERT_THAT(PopulateDirectory(ctx_, d_), IsOk());
  for (InodeId id : {d_, s_}) ASSERT_THAT(MarkAttrsUnknown(ctx_, id), IsOk());
  ASSERT_THAT(db_.Exec("PRAGMA query_only = 1"), IsOk());
  WarningCapture capture;
  EXPECT_THAT(List(d_, false), IsOkAndHolds(Contains("f")));
  EXPECT_EQ(Readlink(), 0);
  ASSERT_THAT(db_.Exec("PRAGMA query_only = 0"), IsOk());
  EXPECT_THAT(capture.lines,
              Contains(HasSubstr("Could not record the access time")).Times(2));
  EXPECT_GT(BackingAtime(Path("d")), old_);
  EXPECT_GT(BackingAtime(Path("s")), old_link_);
}

// The attributes can be recorded, and then the time cannot.
TEST_F(UnrecordableStampTest, AReadWhoseTimeAloneIsRefusedIsStampedToo) {
  StartOverOldBoth();
  ASSERT_THAT(PopulateDirectory(ctx_, d_), IsOk());
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d_), IsOk());
  RefuseStamps(true);
  EXPECT_THAT(List(d_, false), IsOkAndHolds(Contains("f")));
  EXPECT_GT(BackingAtime(Path("d")), old_);
  EXPECT_EQ(RowAtime(d_), old_);
}

// The row that the rule needs can no longer be read (its access time is no
// time): nothing says that the object is a directory either.
TEST_F(UnrecordableStampTest, AListingWhoseRowCannotBeReadIsServed) {
  StartOverOldBoth();
  ASSERT_THAT(PopulateDirectory(ctx_, d_), IsOk());
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d_), IsOk());
  checker_->RecordViolations(true);  // The corrupt row is its finding.
  // The listing reads the row before, and the stamp begins with the clock. (So
  // does a request, which has made no backing call yet.)
  ctx_.now = [this]() -> ClockReading {
    if (ctx_.request.first_backing_call.empty()) return clock_.TimeNow();
    EXPECT_THAT(db_.Exec(absl::StrCat(
                    "UPDATE inodes SET atime_ns = 2000000000 WHERE id = ", d_)),
                IsOk());
    return clock_.TimeNow();
  };
  WarningCapture capture;
  EXPECT_THAT(List(d_, false), IsOkAndHolds(Contains("f")));
  EXPECT_THAT(capture.lines,
              ElementsAre(HasSubstr("Could not record the access time"),
                          HasSubstr("could not take the access time either")));
  EXPECT_EQ(BackingAtime(Path("d")), old_);
  RepairRows();
}

// Whether a time is due is not known: the source is left to say it.
TEST_F(UnrecordableStampTest, AReadWithoutTheFineClockIsStampedOnTheSource) {
  StartOverOldBoth();
  ASSERT_THAT(PopulateDirectory(ctx_, d_), IsOk());
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d_), IsOk());
  ASSERT_THAT(db_.Exec("PRAGMA query_only = 1"), IsOk());
  constexpr absl::Duration kPastTheChange = absl::Hours(10'000);  // chosen
  clock_.AdvanceTime(-kPastTheChange);
  ctx_.fine_now = [] { return ClockReading::Failed(EPERM); };
  EXPECT_THAT(List(d_, false), IsOkAndHolds(Contains("f")));
  ASSERT_THAT(db_.Exec("PRAGMA query_only = 0"), IsOk());
  EXPECT_GT(BackingAtime(Path("d")), old_);
}

// Neither the attributes that the rule needs can be read, nor the target again;
// and an object without a row is not looked for.
TEST_F(UnrecordableStampTest, AReadlinkThatNothingCanStampIsServed) {
  constexpr InodeId kNoRow = 12345;  // chosen
  StartOverOldBoth();
  EXPECT_THAT(StampOnSource(ctx_, kNoRow),
              StatusIs(absl::StatusCode::kNotFound));
  ASSERT_THAT(MarkAttrsUnknown(ctx_, s_), IsOk());
  WarningCapture capture;
  AtBackingCall refused("StampOnSource", [](int) { StatxFailure() = EIO; });
  observers_->Add(&refused);
  StatxFailure() = EIO;
  EXPECT_EQ(Readlink(), 0);
  EXPECT_THAT(capture.lines,
              ElementsAre(HasSubstr("Could not record the access time"),
                          HasSubstr("could not take the access time either")));
  observers_->Remove(&refused);
  AtBackingCall unread("statx, readlinkat", [](int) { StatxFailure() = EIO; });
  observers_->Add(&unread);
  EXPECT_THAT(StampOnSource(ctx_, s_), Not(IsOk()));
  observers_->Remove(&unread);
  EXPECT_EQ(BackingAtime(Path("s")), old_link_);
}

// The source cannot be read either: the listing is answered, both are said.
TEST_F(UnrecordableStampTest, AListingThatNothingCanStampIsServed) {
  StartOverOldBoth();
  ASSERT_THAT(PopulateDirectory(ctx_, d_), IsOk());
  RefuseStamps(true);
  WarningCapture capture;
  StatxFailure() = EIO;
  EXPECT_THAT(List(d_, false), IsOkAndHolds(Contains("f")));
  EXPECT_THAT(capture.lines,
              ElementsAre(HasSubstr("Could not record the access time"),
                          HasSubstr("could not take the access time either")));
  EXPECT_EQ(BackingAtime(Path("d")), old_);
}

// One served from the cache whose attributes are unknown, as a readlink so.
TEST_F(ListingAtimeTest, ACachedReadWithUnknownAttributesIsStamped) {
  ASSERT_THAT(BackingSymlinkat("target", DirFd::Cwd(), Path("s")), IsOk());
  StartOverOldDirectory();
  ASSERT_THAT(List(d_, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId s, Id("s"));
  clock_.AdvanceTime(kDue);
  for (InodeId id : {d_, s}) {
    ASSERT_THAT(MarkAttrsUnknown(ctx_, id), IsOk());
  }
  ASSERT_THAT(List(d_, false), IsOk());
  ASSERT_EQ(Send(FUSE_READLINK, static_cast<uint64_t>(s), "").error, 0);
  EXPECT_EQ(RowAtime(d_), clock_.TimeNow());
  EXPECT_EQ(RowAtime(s), clock_.TimeNow());
}

// F4074. dcfs reads a symlink's target before any program asks for it, and once
// more if it was forgotten. Neither moves the source's access time, which
// natively only a program's readlink does.
TEST_F(ClockTest, ReadingATargetForTheCacheMovesNoAccessTime) {
  ASSERT_THAT(BackingSymlinkat("target", DirFd::Cwd(), Path("s")), IsOk());
  ASSERT_THAT(BackingSymlinkat("target", DirFd::Cwd(), Path("probe")), IsOk());
  SetTimes(Path("s"), kOldAtimeAgo, kOldMtimeAgo);
  SetTimes(Path("probe"), kOldAtimeAgo, kOldMtimeAgo);
  absl::Time old = BackingAtime(Path("s"));
  std::array<char, PATH_MAX> target = {};
  ASSERT_THAT(BackingReadlinkat(DirFd::Cwd(), Path("probe"), target.data(),
                                target.size()),
              IsOk());
  ASSERT_GT(BackingAtime(Path("probe")), old)
      << "a readlink on this backing filesystem does not move access times";
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId s, Id("s"));
  ASSERT_THAT(CachedReadlink(ctx_, s), IsOkAndHolds("target"));
  EXPECT_EQ(BackingAtime(Path("s")), old) << "after the lookup";
  ASSERT_THAT(db_.Exec("DELETE FROM symlinks"), IsOk());
  ASSERT_EQ(Send(FUSE_READLINK, static_cast<uint64_t>(s), "").error, 0);
  EXPECT_EQ(BackingAtime(Path("s")), old) << "after the target was read again";
}

// The program's own readlink moves it, in the row, also where dcfs has to read
// the target from the source for it.
TEST_F(ClockTest, AReadlinkOfAForgottenTargetIsStamped) {
  ASSERT_THAT(BackingSymlinkat("target", DirFd::Cwd(), Path("s")), IsOk());
  SetTimes(Path("s"), kOldAtimeAgo, kOldMtimeAgo);
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId s, Id("s"));
  ASSERT_LT(RowAtime(s), clock_.TimeNow());
  ASSERT_THAT(db_.Exec("DELETE FROM symlinks"), IsOk());
  ASSERT_EQ(Send(FUSE_READLINK, static_cast<uint64_t>(s), "").error, 0);
  EXPECT_EQ(RowAtime(s), clock_.TimeNow());
}

// A cache that cannot be read is dcfs's own failure (ELIBBAD, StatusToErrno),
// not a target to read again.
TEST_F(ClockTest, AReadlinkWhoseCacheCannotBeReadFails) {
  ASSERT_THAT(BackingSymlinkat("target", DirFd::Cwd(), Path("s")), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId s, Id("s"));
  ASSERT_THAT(db_.Exec("DROP TABLE symlinks"), IsOk());
  EXPECT_EQ(Send(FUSE_READLINK, static_cast<uint64_t>(s), "").error,
            -StatusToErrno(absl::InternalError("SQLite's")));
}

// One without a name has no row: its target is read through the descriptor that
// holds it, which moves the source's time by the mount's own rule.
TEST_F(ClockTest, AReadlinkOfARemovedLinkIsTheSources) {
  ASSERT_THAT(BackingSymlinkat("target", DirFd::Cwd(), Path("s")), IsOk());
  Start();
  InodeId s = static_cast<InodeId>(Lookup(kRootInode, "s").second.nodeid);
  ASSERT_NE(s, 0);
  absl::Time set = absl::UnixEpoch() + absl::Seconds(1);
  ASSERT_EQ(SetAtime(s, set).error, 0);
  ASSERT_EQ(Unlink(kRootInode, "s").error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(s));
  auto atime = [&]() -> absl::Time {
    auto [reply, attr] = Getattr(s);
    EXPECT_EQ(reply.error, 0);
    return absl::FromUnixSeconds(static_cast<int64_t>(attr.atime));
  };
  ASSERT_EQ(atime(), set);
  ASSERT_EQ(Send(FUSE_READLINK, static_cast<uint64_t>(s), "").error, 0);
  EXPECT_GT(atime(), set);
}

// F4074. The access time dcfs replies for a directory it listed and a symlink
// it read, where the row had to be read again from the source, which has an
// older one: natively nothing but the listing, or the readlink, moves it.
class KeptAtimeTest : public ClockTest {
 protected:
  // Not the one the directory is made with.
  static constexpr mode_t kOtherMode = 0700;

  // Starts dcfs over a directory d and a symlink s, listed and read.
  void StartWithBothRead() {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
    ASSERT_THAT(BackingSymlinkat("target", DirFd::Cwd(), Path("s")), IsOk());
    Start();
    d_ = static_cast<InodeId>(Lookup(kRootInode, "d").second.nodeid);
    s_ = static_cast<InodeId>(Lookup(kRootInode, "s").second.nodeid);
    ASSERT_NE(d_, 0);
    ASSERT_NE(s_, 0);
    ASSERT_THAT(List(d_, false), IsOk());
    ASSERT_EQ(Send(FUSE_READLINK, static_cast<uint64_t>(s_), "").error, 0);
    read_at_ = clock_.TimeNow();
    ASSERT_LT(BackingAtime(Path("d")), read_at_);
    ASSERT_LT(BackingAtime(Path("s")), read_at_);
  }

  // Removes both, which stay held: the kernel has looked them up.
  void RemoveBoth() {
    ASSERT_EQ(Send(FUSE_RMDIR, static_cast<uint64_t>(kRootInode), NameBody("d"))
                  .error,
              0);
    ASSERT_EQ(Unlink(kRootInode, "s").error, 0);
    ASSERT_TRUE(fs_->bookkeeping().IsRemoved(d_));
    ASSERT_TRUE(fs_->bookkeeping().IsRemoved(s_));
  }

  // The access time of a GETATTR's reply.
  absl::Time Served(InodeId id) {
    auto [reply, attr] = Getattr(id);
    EXPECT_EQ(reply.error, 0);
    return TimeOf(attr);
  }

  static absl::Time TimeOf(const struct fuse_attr &attr) {
    return absl::FromUnixSeconds(static_cast<int64_t>(attr.atime)) +
           absl::Nanoseconds(attr.atimensec);
  }

  // The source's access time of the object `held` is open on.
  static absl::StatusOr<absl::Time> HeldAtime(const FileDescriptor &held) {
    ASSIGN_OR_RETURN(struct statx stx,
                     BackingStatx(held, "", AT_EMPTY_PATH, STATX_ATIME));
    return absl::FromUnixSeconds(stx.stx_atime.tv_sec) +
           absl::Nanoseconds(stx.stx_atime.tv_nsec);
  }

  InodeId d_ = 0;
  InodeId s_ = 0;
  absl::Time read_at_;
};

// What the rest compares with: the source's own time of a directory that was
// listed and a symlink that was read stays through the same changes, and is the
// one a program sets, before the removal and after it.
TEST_F(KeptAtimeTest, NativelyAChangeOrARemovalMovesNone) {
  constexpr absl::Time kSet = absl::FromUnixSeconds(1'000'000'000);
  std::array times = {
      timespec{.tv_sec = absl::ToUnixSeconds(kSet), .tv_nsec = 0},
      timespec{.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingSymlinkat("target", DirFd::Cwd(), Path("s")), IsOk());
  ASSERT_THAT(ListDirectory(Path("d")), IsOk());
  std::array<char, PATH_MAX> target = {};
  ASSERT_THAT(
      BackingReadlinkat(DirFd::Cwd(), Path("s"), target.data(), target.size()),
      IsOk());
  absl::Time listed = BackingAtime(Path("d"));
  absl::Time read = BackingAtime(Path("s"));
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("d"), kOtherMode, 0), IsOk());
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("s"), DirFd::Cwd(), Path("s2"), 0),
      IsOk());
  EXPECT_EQ(BackingAtime(Path("d")), listed);
  EXPECT_EQ(BackingAtime(Path("s")), read);
  ASSERT_OK_AND_ASSIGN(FileDescriptor d, BackingOpenat(DirFd::Cwd(), Path("d"),
                                                       O_PATH | O_NOFOLLOW));
  ASSERT_OK_AND_ASSIGN(FileDescriptor s, BackingOpenat(DirFd::Cwd(), Path("s"),
                                                       O_PATH | O_NOFOLLOW));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d"), AT_REMOVEDIR), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("s"), 0), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("s2"), 0), IsOk());
  EXPECT_THAT(HeldAtime(d), IsOkAndHolds(listed));
  EXPECT_THAT(HeldAtime(s), IsOkAndHolds(read));
  for (const FileDescriptor *held : {&d, &s}) {
    ASSERT_THAT(BackingUtimensat(*held, "", times.data(), AT_EMPTY_PATH),
                IsOk());
    EXPECT_THAT(HeldAtime(*held), IsOkAndHolds(kSet));
  }
}

// As a recovery leaves them, and each change's phase 1.
TEST_F(KeptAtimeTest, AfterTheAttributesBecameUnknown) {
  StartWithBothRead();
  for (InodeId id : {d_, s_}) {
    EXPECT_EQ(Served(id), read_at_);
    ASSERT_THAT(MarkAttrsUnknown(ctx_, id), IsOk());
    EXPECT_EQ(Served(id), read_at_) << "the reply that read the source";
    EXPECT_EQ(Served(id), read_at_);
  }
}

// The replies that carry a change's own read: a chmod's, and a link's.
TEST_F(KeptAtimeTest, InTheReplyOfAChange) {
  StartWithBothRead();
  Reply chmod = Chmod(d_, kOtherMode);
  ASSERT_EQ(chmod.error, 0);
  struct fuse_attr_out changed = {};
  ReadBytes(chmod.payload, changed);
  EXPECT_EQ(TimeOf(changed.attr), read_at_);
  Reply link = Link(s_, kRootInode, "s2");
  ASSERT_EQ(link.error, 0);
  struct fuse_entry_out linked = {};
  ReadBytes(link.payload, linked);
  EXPECT_EQ(TimeOf(linked.attr), read_at_);
}

TEST_F(KeptAtimeTest, AfterTheRemovalOfOneThatIsHeld) {
  StartWithBothRead();
  RemoveBoth();
  EXPECT_EQ(Served(d_), read_at_);
  EXPECT_EQ(Served(s_), read_at_);
}

// An access time a program sets is the time, earlier than the last read or not,
// whether the attributes were known or not.
TEST_F(KeptAtimeTest, ButNotOverOneThatAProgramSet) {
  StartWithBothRead();
  constexpr absl::Time kSet = absl::FromUnixSeconds(1'000'000'000);
  for (InodeId id : {d_, s_}) {
    ASSERT_THAT(MarkAttrsUnknown(ctx_, id), IsOk());
    ASSERT_EQ(SetAtime(id, kSet).error, 0);
    EXPECT_EQ(Served(id), kSet);
    ASSERT_THAT(MarkAttrsUnknown(ctx_, id), IsOk());
    EXPECT_EQ(Served(id), kSet);
  }
}

// Nor through a descriptor of an object that is gone.
TEST_F(KeptAtimeTest, ButNotOverOneSetAfterTheRemoval) {
  StartWithBothRead();
  RemoveBoth();
  constexpr absl::Time kSet = absl::FromUnixSeconds(1'000'000'000);
  for (InodeId id : {d_, s_}) {
    ASSERT_EQ(SetAtime(id, kSet).error, 0);
    EXPECT_EQ(Served(id), kSet);
  }
}

// A set that fails leaves it, unless the backing took the time all the same.
TEST_F(KeptAtimeTest, AfterAFailedSetOfARemovedOneThatChangedNothing) {
  static constexpr int64_t kSetSeconds = 1'000'000'000;
  struct TakesTheTime : ProtocolEvents {
    explicit TakesTheTime(FileDescriptor dir) : fd(std::move(dir)) {}
    void BackingCall(Context & /*ctx*/, std::string_view what,
                     absl::SourceLocation /*site*/) override {
      if (what != "SetAttrFd") return;
      // Else Linux 6.12 may stamp the change with the removal's ctime.
      EXPECT_THAT(WaitOutEveryStamp(), IsOk());
      struct timespec times[] = {{.tv_sec = kSetSeconds, .tv_nsec = 0},
                                 {.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
      EXPECT_THAT(BackingFutimens(fd, times), IsOk());
    }
    FileDescriptor fd;
  };
  constexpr uid_t kStranger = 1000;  // chosen: not the owner, root
  auto set_as_stranger = [&] {
    struct fuse_setattr_in in = {};
    in.valid = FATTR_ATIME;
    in.atime = kSetSeconds;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_SETATTR, static_cast<uint64_t>(d_), body, kStranger).error;
  };
  StartWithBothRead();
  ASSERT_OK_AND_ASSIGN(FileDescriptor dir,
                       BackingOpenat(DirFd::Cwd(), Path("d"), O_RDONLY));
  RemoveBoth();
  EXPECT_EQ(set_as_stranger(), -EPERM);
  EXPECT_EQ(Served(d_), read_at_);
  TakesTheTime takes(std::move(dir));
  observers_->Add(&takes);
  EXPECT_EQ(set_as_stranger(), -EPERM);
  observers_->Remove(&takes);
  EXPECT_EQ(Served(d_), absl::FromUnixSeconds(kSetSeconds));
}

// The atime-only dirty rows (a last release's after a read) do
// not drive the periodic sync point (its syncfs would force the backing
// filesystem's lazy atime write-back, which lazytime defers by a day); one
// that runs for a mutation clears them. A file held across it has no row
// to keep (its attributes are unknown); its release records the truth.
TEST_F(ClockTest, AtimeOnlyDirtyRowsDoNotDriveSyncPoints) {
  MakeOldFileAt(Path("f"));
  WriteFile(Path("g"));
  MakeOldFileAt(Path("h"));
  StartLazily();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId g, Id("g"));
  ASSERT_OK_AND_ASSIGN(InodeId h, Id("h"));
  // A first sync point settles Context::dirty.any (conservatively true
  // until one has run).
  clock_.AdvanceTime(absl::Seconds(6));
  Tick();
  ASSERT_THAT(Dirty(), ::testing::IsEmpty());
  SyncCount syncs;
  observers_->Add(&syncs);
  absl::Cleanup stop = [&observers = *observers_, &syncs] {
    observers.Remove(&syncs);
  };
  // A read and the last release mark the row dirty, atime only.
  {
    auto [open, fh] = Open(f, O_RDONLY);
    ASSERT_EQ(open.error, 0);
    ReadBacking(Path("f"));
    ASSERT_EQ(Release(f, fh).error, 0);
  }
  EXPECT_THAT(Dirty(), Contains(f));
  clock_.AdvanceTime(absl::Seconds(6));
  Tick();
  EXPECT_EQ(syncs.count, 0) << "a sync point for atime-only rows";
  EXPECT_THAT(Dirty(), Contains(f));

  // h held across a sync point that a mutation (g's chmod) drives.
  auto [open, fh] = Open(h, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("h"));
  ASSERT_EQ(Chmod(g, 0600).error, 0);
  clock_.AdvanceTime(absl::Seconds(6));
  Tick();
  EXPECT_EQ(syncs.count, 1);
  EXPECT_THAT(Dirty(), Contains(f)) << "no sooner than its own expiry";
  EXPECT_THAT(Dirty(), Not(Contains(g)));
  EXPECT_EQ(Release(h, fh).error, 0);
  EXPECT_THAT(Dirty(), Contains(h)) << "recorded at the release";
}

// Atime-only rows do drive a sync point once they are
// older than the kernel's dirtytime expiry (by then it writes the access
// times back anyway).
TEST_F(ClockTest, AtimeOnlyRowsDriveASyncPointAfterTheDirtytimeExpiry) {
  ctx_.writeback.atime_expiry = absl::Seconds(30);
  MakeOldFileAt(Path("f"));
  StartLazily();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  clock_.AdvanceTime(absl::Seconds(6));
  Tick();
  ASSERT_THAT(Dirty(), ::testing::IsEmpty());
  {
    auto [open, fh] = Open(f, O_RDONLY);
    ASSERT_EQ(open.error, 0);
    ReadBacking(Path("f"));  // A read: the release's row is atime-only.
    ASSERT_EQ(Release(f, fh).error, 0);
  }
  ASSERT_THAT(Dirty(), Contains(f));
  SyncCount syncs;
  observers_->Add(&syncs);
  absl::Cleanup stop = [&observers = *observers_, &syncs] {
    observers.Remove(&syncs);
  };
  clock_.AdvanceTime(absl::Seconds(6));
  Tick();
  EXPECT_EQ(syncs.count, 0) << "within the expiry";
  clock_.AdvanceTime(absl::Seconds(30));
  Tick();
  EXPECT_EQ(syncs.count, 1) << "past it";
  EXPECT_THAT(Dirty(), ::testing::IsEmpty());
}

// The rows a clean stop leaves, carried by the next start on the same boot and
// instance, drive no sync point however old they get: a start and reads alone
// wake no disk. The point that the next change drives clears them too.
TEST_F(ClockTest, CarriedRowsWaitForTheNextChange) {
  ctx_.writeback.expiry = WritebackSettings::kKernelExpiry;
  Start();
  ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  auto [made, d] = Mkdir(kRootInode, "d");
  ASSERT_EQ(made.error, 0);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  SyncCount syncs;
  observers_->Add(&syncs);
  absl::Cleanup stop = [&observers = *observers_, &syncs] {
    observers.Remove(&syncs);
  };
  ASSERT_EQ(Mkdir(d, "carried").first.error, 0);
  std::vector<InodeId> carried = Dirty();
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ASSERT_THAT(StartRun(ctx_, "boot", kMountId), IsOk());
  ASSERT_EQ(Dirty(), carried);
  clock_.AdvanceTime(kNoPeriodInATest);
  Tick();
  EXPECT_EQ(syncs.count, 0);
  ASSERT_EQ(Chmod(kRootInode, 0700).error, 0);
  clock_.AdvanceTime(ctx_.writeback.Wait());
  Tick();
  EXPECT_THAT(Dirty(), ::testing::IsEmpty());
}

constexpr int64_t kChangedPeriodSeconds = 60;

constexpr absl::Duration kChangedPeriod = absl::Seconds(kChangedPeriodSeconds);

// docs/rules/design/dirty-row-no-sooner.md: a mutation's dirty row drives
// no syncfs before the kernel's own writeback would write its state back
// (vm.dirty_expire_centisecs); the periodic sync point runs every period
// meanwhile, with its durable point and no syncfs (formal/durability.tla's
// NoEarlySyncfs).
TEST_F(ClockTest, AMutationsRowDrivesNoSyncfsBeforeTheKernelsExpiry) {
  ctx_.writeback.expiry = kExpiry;
  absl::Duration period = ctx_.writeback.period;
  Start();
  SyncCount syncs;
  observers_->Add(&syncs);
  absl::Cleanup stop = [&observers = *observers_, &syncs] {
    observers.Remove(&syncs);
  };
  auto [mkdir, d] = Mkdir(kRootInode, "d");
  ASSERT_EQ(mkdir.error, 0);
  counter_.Reset();
  clock_.AdvanceTime(period);
  Tick();
  EXPECT_EQ(syncs.count, 0) << "a period, within the expiry";
  EXPECT_EQ(counter_.counts().cache_durable_points, 1)
      << "the periodic sync point ran, its durable point too";
  clock_.AdvanceTime(kExpiry - absl::Seconds(1));
  Tick();
  EXPECT_EQ(syncs.count, 0) << "a second within the expiry and a period";
  EXPECT_THAT(Dirty(), Contains(d));
  clock_.AdvanceTime(period);
  Tick();
  EXPECT_EQ(syncs.count, 1) << "past it";
  EXPECT_THAT(Dirty(), ::testing::IsEmpty());
}

// With the kernel's periodic writeback off (vm.dirty_writeback_centisecs =
// 0), dcfs runs no periodic sync point either (russ, 2026-12-18: "No
// periodic sync"): no durable point for commits alone, however long; a
// mutation's row still drives a sync point once past the expiry
// (formal/durability.tla's NoPeriodicPointAtZero).
TEST_F(ClockTest, APeriodOfZeroRunsNoPeriodicSyncPoint) {
  ctx_.writeback = {.period = absl::ZeroDuration(), .expiry = kExpiry};
  WriteFile(Path("f"));
  Start();
  SyncCount syncs;
  observers_->Add(&syncs);
  absl::Cleanup stop = [&observers = *observers_, &syncs] {
    observers.Remove(&syncs);
  };
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);  // A fill.
  counter_.Reset();
  clock_.AdvanceTime(absl::Hours(1));
  Tick();
  EXPECT_EQ(counter_.counts().cache_durable_points, 0)
      << "no periodic durable point";

  auto [mkdir, d] = Mkdir(kRootInode, "d");
  ASSERT_EQ(mkdir.error, 0);
  clock_.AdvanceTime(kExpiry - absl::Seconds(1));
  Tick();
  EXPECT_EQ(syncs.count, 0) << "within the expiry";
  clock_.AdvanceTime(absl::Seconds(1));
  counter_.Reset();
  Tick();
  EXPECT_EQ(syncs.count, 1) << "at the expiry";
  EXPECT_EQ(counter_.counts().cache_durable_points, 1)
      << "the row's sync point makes the cache durable too";
  EXPECT_THAT(Dirty(), ::testing::IsEmpty());
}

// A sync point whose clear fails (here a trigger, as a full cache disk
// would) is a failed sync point like one whose syncfs fails: with no period
// and an expiry of zero, the next request runs none until a row is added
// (Context::dirty.seq), so it does not run a syncfs at every request. The
// failed clear must leave the table's clock where it was.
TEST_F(ClockTest, AFailedClearDoesNotRepeatTheSyncAtEveryRequest) {
  ctx_.writeback = {.period = absl::ZeroDuration(),
                    .expiry = absl::ZeroDuration()};
  Start();
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_clear BEFORE DELETE ON dirty "
                       "BEGIN SELECT RAISE(ABORT, 'cache full'); END"),
              IsOk());
  SyncCount syncs;
  observers_->Add(&syncs);
  absl::Cleanup stop = [&observers = *observers_, &syncs] {
    observers.Remove(&syncs);
  };
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  ASSERT_EQ(syncs.count, 1);
  ASSERT_THAT(Dirty(), Contains(kRootInode)) << "the clear failed";
  Tick();
  EXPECT_EQ(syncs.count, 1) << "not again before a row is added";
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_clear"), IsOk());
}

// The expiry counts from the oldest row (Context::dirty.any_since): a row
// added later does not hold back an older one's syncfs.
TEST_F(ClockTest, TheOldestRowsAgeDrivesTheSyncfs) {
  ctx_.writeback.expiry = kExpiry;
  absl::Duration period = ctx_.writeback.period;
  Start();
  SyncCount syncs;
  observers_->Add(&syncs);
  absl::Cleanup stop = [&observers = *observers_, &syncs] {
    observers.Remove(&syncs);
  };
  ASSERT_EQ(Mkdir(kRootInode, "a").first.error, 0);
  clock_.AdvanceTime(kExpiry - period);
  Tick();
  ASSERT_EQ(Mkdir(kRootInode, "b").first.error, 0);
  clock_.AdvanceTime(period);
  Tick();
  EXPECT_EQ(syncs.count, 0) << "the older row within the expiry";
  clock_.AdvanceTime(period);
  Tick();
  EXPECT_EQ(syncs.count, 1) << "the older row at the wait, the younger not";
  // The root's row is the older; its fsync covers both new directories.
  EXPECT_THAT(Dirty(), ::testing::IsEmpty());
}

// A sync point that failed is not tried again, with a period or without one,
// till something has changed: then its rows are due as ever.
TEST_F(ClockTest, AFailedSyncPointWaitsForAChange) {
  Start();
  SyncCount syncs;
  observers_->Add(&syncs);
  absl::Cleanup stop = [&observers = *observers_, &syncs] {
    observers.Remove(&syncs);
  };
  ASSERT_OK_AND_ASSIGN(struct stat source,
                       BackingFstatat(DirFd::Cwd(), source_));
  int want = 0;
  for (absl::Duration period :
       {absl::ZeroDuration(), WritebackSettings::kKernelPeriod}) {
    SCOPED_TRACE(absl::FormatDuration(period));
    ctx_.writeback = {.period = period, .expiry = kExpiry};
    ASSERT_EQ(Mkdir(kRootInode, absl::StrCat("d", want)).first.error, 0);
    FsyncFailsFor() = source.st_ino;
    clock_.AdvanceTime(ctx_.writeback.Wait());
    Tick();
    EXPECT_EQ(syncs.count, ++want);
    EXPECT_THAT(Dirty(), Contains(kRootInode)) << "the sync point failed";
    FsyncFailsFor() = 0;
    clock_.AdvanceTime(kNoPeriodInATest);
    Tick();
    EXPECT_EQ(syncs.count, want) << "nothing has changed";
    ASSERT_EQ(Mkdir(kRootInode, absl::StrCat("d", want)).first.error, 0);
    clock_.AdvanceTime(ctx_.writeback.Wait());
    Tick();
    EXPECT_EQ(syncs.count, ++want);
    EXPECT_THAT(Dirty(), ::testing::IsEmpty());
  }
}

// With no period and an expiry of zero, a sync point whose syncfs failed is
// not run again at every request, where the expiry no longer spaces them:
// the next waits for a new dirty row.
TEST_F(ClockTest, AFailedSyncfsWithNoPeriodAndNoExpiryWaitsForANewRow) {
  ctx_.writeback = {.period = absl::ZeroDuration(),
                    .expiry = absl::ZeroDuration()};
  Start();
  SyncCount syncs;
  observers_->Add(&syncs);
  absl::Cleanup stop = [&observers = *observers_, &syncs] {
    observers.Remove(&syncs);
  };
  ASSERT_OK_AND_ASSIGN(struct stat source,
                       BackingFstatat(DirFd::Cwd(), source_));
  FsyncFailsFor() = source.st_ino;
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  ASSERT_EQ(syncs.count, 1);
  ASSERT_THAT(Dirty(), Contains(kRootInode)) << "the sync point failed";
  Tick();
  Tick();
  EXPECT_EQ(syncs.count, 1) << "not again without a new row";
  FsyncFailsFor() = 0;
  ASSERT_EQ(Mkdir(kRootInode, "e").first.error, 0);
  EndSyncPoint();
  EXPECT_EQ(syncs.count, 2) << "again after one";
  EXPECT_THAT(Dirty(), ::testing::IsEmpty());
}

// A row added while a failed syncfs ran (what a last release's mark does,
// atime only, under coroutines: here without a request, which would run a
// sync point of its own) is a new row: with no period and no expiry, the
// next request tries again.
TEST_F(ClockTest, ARowAddedDuringAFailedSyncfsCountsAsNew) {
  ctx_.writeback = {.period = absl::ZeroDuration(),
                    .expiry = absl::ZeroDuration()};
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  SyncCount syncs;
  observers_->Add(&syncs);
  absl::Cleanup stop = [&observers = *observers_, &syncs] {
    observers.Remove(&syncs);
  };
  ctx_.syncfs_fails_if_stopped = false;  // The source's fsync follows.
  ASSERT_OK_AND_ASSIGN(struct stat source,
                       BackingFstatat(DirFd::Cwd(), source_));
  FsyncFailsFor() = source.st_ino;
  DuringSyncOf hook(kRootInode, [&ctx = ctx_, f] {
    EXPECT_THAT(MarkAtimeDirty(ctx, f), IsOk());
  });
  observers_->Add(&hook);
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  ASSERT_EQ(syncs.count, 1);
  ASSERT_THAT(Dirty(), Contains(kRootInode)) << "the sync point failed";
  observers_->Remove(&hook);
  FsyncFailsFor() = 0;
  Tick();
  EXPECT_EQ(syncs.count, 3) << "the row is new: the root and the file";
}

// The period is the one ctx_.writeback holds when the request ends: a
// change (WritebackWatch, on the kernel's IN_MODIFY) moves the next
// periodic sync point.
TEST_F(ClockTest, ThePeriodicSyncPointFollowsAChangedPeriod) {
  WriteFile(Path("f"));
  Start();
  absl::Duration period = ctx_.writeback.period;
  clock_.AdvanceTime(period);
  Tick();  // A sync point now: the start's commits durable.
  ctx_.writeback.period = kChangedPeriod;
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);  // A fill.
  counter_.Reset();
  clock_.AdvanceTime(period);
  Tick();
  EXPECT_EQ(counter_.counts().cache_durable_points, 0)
      << "the old period has passed, the new one has not";
  clock_.AdvanceTime(kChangedPeriod - period);
  Tick();
  EXPECT_EQ(counter_.counts().cache_durable_points, 1) << "the new one has";
}

// A last release between two steps of a sync point, after a
// read, adds an atime-only row, which the point must not clear: it is younger
// than the point.
TEST_F(ClockTest, ASyncPointKeepsARowAddedBetweenItsSteps) {
  MakeOldFileAt(Path("f"));
  WriteFile(Path("g"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId g, Id("g"));
  clock_.AdvanceTime(absl::Seconds(6));
  Tick();
  ASSERT_THAT(Dirty(), ::testing::IsEmpty());
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  EXPECT_EQ(Chmod(g, 0600).error, 0);  // What drives the sync point.
  clock_.AdvanceTime(absl::Seconds(6));
  SyncCount syncs;
  observers_->Add(&syncs);
  counter_.Reset();
  // This request's end begins the point and takes its first step.
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);
  observers_->Remove(&syncs);
  ASSERT_EQ(syncs.count, 1) << "the fsync of g";
  ASSERT_EQ(counter_.counts().cache_durable_points, 0) << "it has not ended";
  EXPECT_EQ(Release(f, fh).error, 0);
  EndSyncPoint();
  EXPECT_EQ(counter_.counts().cache_durable_points, 1) << "it has ended";
  EXPECT_THAT(Dirty(), ElementsAre(f));
}

// The backing takes the access time and fails all the same, as btrfs and xfs
// may (fs/btrfs/inode.c:btrfs_setattr, Linux v6.18): then it is the backing's
// time that a stat shows, not the later stamp.
TEST_F(ClockTest, AFailedAtimeSetThatTheBackingTookDropsTheStamp) {
  constexpr int64_t kSetSeconds = 1'000'000'000;
  struct TakesTheTime : ProtocolEvents {
    explicit TakesTheTime(std::string dir) : path(std::move(dir)) {}
    void MutationSyscallStarting(Context & /*ctx*/) override {
      // Else Linux 6.12 may stamp the change with the mkdir's ctime.
      EXPECT_THAT(WaitOutEveryStamp(), IsOk());
      struct timespec times[] = {{.tv_sec = kSetSeconds, .tv_nsec = 0},
                                 {.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
      EXPECT_THAT(BackingUtimensat(DirFd::Cwd(), path, times, 0), IsOk());
      EXPECT_THAT(SetImmutable(path, true), IsOk());
    }
    std::string path;
  };
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(List(d, false), IsOk());
  ASSERT_EQ(RowAtime(d), clock_.TimeNow());
  TakesTheTime takes(Path("d"));
  observers_->Add(&takes);
  EXPECT_EQ(SetAtime(d, absl::FromUnixSeconds(kSetSeconds)).error, -EPERM);
  observers_->Remove(&takes);
  ASSERT_THAT(SetImmutable(Path("d"), false), IsOk());
  EXPECT_EQ(RowAtime(d), absl::FromUnixSeconds(kSetSeconds));
}

// Row F1513 (review D1): an explicit access time drops the cached stamp
// even when another mutation of the directory overlaps the setattr's phase 3
// (Mutation::Owns false: its attributes are not recorded). A kept stamp would
// win over the backing's earlier time at the next fill (kAttrAssignments'
// kKeepStamp, dcfs/sql_statements.h), serving an access time the backing
// does not have. The overlap begins and ends at the setattr's phase-3 statx,
// the first statx after the backing took the new time.
TEST_F(ClockTest, AnOverlappedAtimeSetStillDropsTheStamp) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(List(d, false), IsOk());
  ASSERT_EQ(RowAtime(d), clock_.TimeNow());
  constexpr int64_t kSetSeconds = 1'000'000'000;
  absl::Time set = absl::FromUnixSeconds(kSetSeconds);
  auto overlapped = std::make_shared<bool>(false);
  auto overlap = std::make_shared<absl::AnyInvocable<void()>>();
  *overlap = [&, overlap, overlapped] {
    if (BackingAtime(Path("d")) != set) {  // Before the setattr's syscall.
      StatxHook() = [overlap] { (*overlap)(); };
      return;
    }
    absl::StatusOr<Mutation> other = BeginAttrChange(ctx_, d);
    ASSERT_THAT(other, IsOk());
    other->End();
    *overlapped = true;
  };
  StatxHook() = [overlap] { (*overlap)(); };
  ASSERT_EQ(SetAtime(d, set).error, 0);
  StatxHook() = {};
  ASSERT_TRUE(*overlapped) << "the hook did not run after the syscall";
  auto [getattr, attr] = Getattr(d);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(attr.atime, static_cast<uint64_t>(kSetSeconds));
  EXPECT_EQ(RowAtime(d), set);
}

// An open by handle of a directory holds the first open's descriptor, and so
// the name that it found, until the second has it: with memory short the kernel
// could drop the name between them, and list the parent again.
TEST_F(ListingAtimeTest, TheQuietOpenIsHeldUntilTheServingOne) {
  StartOverOldDirectory();
  int before = OpenFdCount();
  OpenByHandleHook() = [before] {
    OpenByHandleHook() = [before] { EXPECT_EQ(OpenFdCount(), before + 1); };
  };
  EXPECT_EQ(Mkdir(d_, "new").first.error, 0);
  EXPECT_FALSE(OpenByHandleHook()) << "one open alone";
}

// The kernel sends a release once and ignores its error, and a flush's is the
// program's close(2)'s: each is served though a change of the settings cannot
// be recorded, and the open's descriptors are closed.
TEST_F(IdmappedSourceTest, AnOpenEndsThoughTheSettingsCannotBeFollowed) {
  StartOverDirectoryOf(0);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f", d_));
  ASSERT_THAT(RefuseTheRecord(), IsOk());
  int before = OpenFdCount();
  auto [opened, fh] = Open(f, O_RDWR);
  ASSERT_EQ(opened.error, 0);
  ASSERT_GT(OpenFdCount(), before);
  ASSERT_EQ(Opendir(d_).error, 0);
  ctx_.overflow_ids = {.uid = kOtherOverflow, .gid = kOtherOverflow};
  ASSERT_NE(Getattr(d_).first.error, 0);

  EXPECT_EQ(Flush(f, fh).error, 0);
  EXPECT_EQ(Release(f, fh).error, 0);
  EXPECT_EQ(Releasedir(d_).error, 0);
  EXPECT_EQ(OpenFdCount(), before + 1)
      << "not only the O_PATH one of a written file, until its last FORGET";
  EXPECT_NE(Getattr(d_).first.error, 0) << "taken as followed";
}

// A stub whose row went after the kernel forgot its nodeid (a relisting, or
// the cascade of its parent's inode row) is named by no request any more:
// the next sync point's sweep checks its pin live and lets go of a deleted
// subvolume's, so that its space is freed and the descriptors do not grow
// (formal/subvol_pins.tla, Sweep; DeadUnlistedPinDropped). A live
// subvolume's pin stays: its row, made again, has the same nodeid.
TEST_F(ClockTest, ASweepDropsTheUnlistedPinOfADeletedSubvolume) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/mp"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeSubvolume("d/mp");
  int base = OpenFdCount();
  auto [lookup, entry] = Lookup(d, "mp");
  ASSERT_EQ(lookup.error, 0);
  InodeId stub = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(OpenFdCount(), base + 1);
  Forget(stub, 1);
  ASSERT_THAT(DeleteInode(ctx_, d), IsOk());
  ASSERT_TRUE(absl::IsNotFound(GetSubvolume(ctx_, stub).status()))
      << "its row went with its parent's";

  clock_.AdvanceTime(ctx_.writeback.period);
  Tick();
  EXPECT_EQ(OpenFdCount(), base + 1) << "a live subvolume's pin stays";

  OpenByHandleFailures() = {ESTALE};
  clock_.AdvanceTime(ctx_.writeback.period);
  Tick();
  EXPECT_EQ(OpenFdCount(), base) << "a deleted one's goes";
}

// The sweep's other cases, over the same stub whose row went with its
// parent's.
class SweepTest : public ClockTest {
 protected:
  // A pinned stub the kernel forgot, whose row went; `base_` is the fd count
  // without its pin.
  void PinAStubAndLoseItsRow(bool count_the_drop = true) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/mp"), 0755), IsOk());
    Start();
    ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
    FakeSubvolume("d/mp");
    base_ = OpenFdCount();
    auto [lookup, entry] = Lookup(d, "mp");
    ASSERT_EQ(lookup.error, 0);
    stub_ = static_cast<InodeId>(entry.nodeid);
    Forget(stub_, 1);
    if (!count_the_drop) {
      ASSERT_THAT(db_.Exec("DROP TRIGGER subvolumes_dropped"), IsOk());
    }
    ASSERT_THAT(DeleteInode(ctx_, d), IsOk());
  }

  int base_ = 0;
  InodeId stub_ = 0;
};

// The sweep looks at the pins only once a row was dropped since the last
// sweep (cache_state.subvolume_rows_dropped, a trigger's count). Here the
// trigger is dropped, so that a row goes with the count unmoved: the sweep
// makes no per-pin lookup, so the pin of the row-less stub is not reopened
// (a failing reopen stays unused) and stays.
TEST_F(SweepTest, ASweepWithNoRowDroppedLooksAtNoPin) {
  ASSERT_NO_FATAL_FAILURE(PinAStubAndLoseItsRow(/*count_the_drop=*/false));
  ASSERT_TRUE(absl::IsNotFound(GetSubvolume(ctx_, stub_).status()));
  OpenByHandleFailures() = {EIO};
  AllLogCapture log;
  clock_.AdvanceTime(ctx_.writeback.period);
  Tick();
  EXPECT_EQ(OpenFdCount(), base_ + 1);
  EXPECT_THAT(OpenByHandleFailures(), ::testing::SizeIs(1))
      << "no pin was reopened";
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "could not check the pin"),
            0)
      << log.Dump();
  OpenByHandleFailures().clear();
}

// A sweep that settled every pin records the counter it saw: a row that goes
// afterwards without moving it (the trigger is dropped here) is not looked
// for, so the pin of the second stub is not reopened and stays.
TEST_F(SweepTest, ASettledSweepRecordsTheCounter) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d2"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d2/mp2"), 0755), IsOk());
  FakeSubvolume("d2/mp2");
  ASSERT_NO_FATAL_FAILURE(PinAStubAndLoseItsRow());
  ASSERT_OK_AND_ASSIGN(InodeId d2, Id("d2"));
  auto [lookup, entry] = Lookup(d2, "mp2");
  ASSERT_EQ(lookup.error, 0);
  Forget(static_cast<InodeId>(entry.nodeid), 1);
  ASSERT_EQ(OpenFdCount(), base_ + 2);

  // The first sweep: the first stub's row is gone and it is deleted.
  OpenByHandleFailures() = {ESTALE};
  clock_.AdvanceTime(ctx_.writeback.period);
  Tick();
  ASSERT_EQ(OpenFdCount(), base_ + 1) << "the deleted subvolume's pin went";
  ASSERT_THAT(OpenByHandleFailures(), ::testing::IsEmpty());

  // The second stub's row goes, uncounted: the next sweep does not look.
  ASSERT_THAT(db_.Exec("DROP TRIGGER subvolumes_dropped"), IsOk());
  ASSERT_THAT(DeleteInode(ctx_, d2), IsOk());
  OpenByHandleFailures() = {EIO};
  clock_.AdvanceTime(ctx_.writeback.period);
  Tick();
  EXPECT_EQ(OpenFdCount(), base_ + 1);
  EXPECT_THAT(OpenByHandleFailures(), ::testing::SizeIs(1))
      << "no pin was reopened";
  OpenByHandleFailures().clear();
}

// A row dropped for another subvolume makes the sweep look at the pins: the
// one whose row is gone is checked (deleted: dropped), the one whose row is
// listed stays unchecked and held.
TEST_F(SweepTest, ADroppedRowOfAnotherSubvolumeMakesTheSweepLook) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("live"), 0755), IsOk());
  FakeSubvolume("live");
  ASSERT_NO_FATAL_FAILURE(PinAStubAndLoseItsRow());
  // The pin of "live", whose row stays.
  ASSERT_EQ(Lookup(kRootInode, "live").first.error, 0);
  ASSERT_EQ(OpenFdCount(), base_ + 2);
  OpenByHandleFailures() = {ESTALE};
  clock_.AdvanceTime(ctx_.writeback.period);
  Tick();
  EXPECT_EQ(OpenFdCount(), base_ + 1)
      << "the deleted subvolume's pin went, the listed one's stayed";
  EXPECT_THAT(OpenByHandleFailures(), ::testing::IsEmpty())
      << "one pin was reopened: the one with no row";
}

// The sweep checks the pins one inode after the other, not in a hash
// table's order (which an absl hash seeds with an address): each check is a
// row read and a reopen of the pin's handle, here failing with EIO so that
// the log names each pin as it is checked. Twelve stubs, a hash order equal
// to the inode order by chance is one in 12!.
TEST_F(SweepTest, ASweepChecksThePinsInInodeOrder) {
  constexpr int kStubs = 12;
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  for (int i = 0; i < kStubs; ++i) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(),
                               Path(absl::StrFormat("d/mp%02d", i)), 0755),
                IsOk());
  }
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  for (int i = 0; i < kStubs; ++i) {
    FakeSubvolume(absl::StrFormat("d/mp%02d", i));  // Before d's listing.
  }
  std::vector<InodeId> stubs;
  for (int i = 0; i < kStubs; ++i) {
    auto [lookup, entry] = Lookup(d, absl::StrFormat("mp%02d", i));
    ASSERT_EQ(lookup.error, 0);
    stubs.push_back(static_cast<InodeId>(entry.nodeid));
  }
  absl::c_sort(stubs);
  for (InodeId stub : stubs) Forget(stub, 1);
  ASSERT_THAT(DeleteInode(ctx_, d), IsOk());
  OpenByHandleFailures().assign(kStubs, EIO);
  AllLogCapture log;
  clock_.AdvanceTime(ctx_.writeback.period);
  Tick();
  std::vector<InodeId> in_log_order;
  for (const auto &[severity, line] : log.lines) {
    for (InodeId stub : stubs) {
      if (absl::StrContains(
              line, absl::StrCat("could not check the pin of subvolume "
                                 "nodeid ",
                                 static_cast<uint64_t>(stub), " with"))) {
        in_log_order.push_back(stub);
      }
    }
  }
  EXPECT_THAT(in_log_order, ElementsAreArray(stubs)) << log.Dump();
  OpenByHandleFailures().clear();
}

// DESTROY lets go of the pins in inode order (the descriptors of the
// subvolumes' roots; the last close of a deleted subvolume's frees it).
TEST_F(SweepTest, DestroyClosesThePinsInInodeOrder) {
  constexpr int kStubs = 12;  // As ASweepChecksThePinsInInodeOrder.
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  for (int i = 0; i < kStubs; ++i) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(),
                               Path(absl::StrFormat("d/mp%02d", i)), 0755),
                IsOk());
  }
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  for (int i = 0; i < kStubs; ++i) {
    FakeSubvolume(absl::StrFormat("d/mp%02d", i));  // Before d's listing.
  }
  std::vector<std::pair<InodeId, ino_t>> stubs;
  for (int i = 0; i < kStubs; ++i) {
    std::string name = absl::StrFormat("mp%02d", i);
    auto [lookup, entry] = Lookup(d, name);
    ASSERT_EQ(lookup.error, 0);
    absl::StatusOr<struct stat> st =
        BackingFstatat(DirFd::Cwd(), Path("d/" + name));
    ASSERT_THAT(st, IsOk());
    stubs.emplace_back(static_cast<InodeId>(entry.nodeid), st->st_ino);
  }
  absl::c_sort(stubs);
  std::vector<ino_t> expected;
  expected.reserve(stubs.size());
  for (const auto &[id, ino] : stubs) expected.push_back(ino);
  CloseRecorder recorder;
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_THAT(recorder.Among(expected), ElementsAreArray(expected));
}

// A pin whose reopen fails other than with ESTALE says nothing of its
// subvolume: it stays, and the failure is logged.
TEST_F(SweepTest, ASweepKeepsAPinItCannotCheck) {
  ASSERT_NO_FATAL_FAILURE(PinAStubAndLoseItsRow());
  ASSERT_TRUE(absl::IsNotFound(GetSubvolume(ctx_, stub_).status()));
  OpenByHandleFailures() = {EIO};
  AllLogCapture log;
  clock_.AdvanceTime(ctx_.writeback.period);
  Tick();
  EXPECT_EQ(OpenFdCount(), base_ + 1) << "the pin stays";
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "could not check the pin"),
            1)
      << log.Dump();
}

// An FSYNC replies with the failure the connection holds though nothing
// committed since its last durable point: a kNormal COMMIT that failed and
// rolled back leaves the data version where the durable point found it.
// Here the first COMMIT after a TRUNCATE checkpoint, which restarts the WAL
// and fsyncs its header (walFrames, SQLite 3.53.4), as a request's fill or
// phase 3 would be.
TEST_F(ClockTest, FsyncAfterAFailedNormalCommitRepliesTheHeldFailure) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Fsync(f, fh).error, 0) << "a durable point";
  ASSERT_THAT(db_.Checkpoint(), IsOk());
  FsyncFailsFor() = WalInode();
  ASSERT_THAT(db_.Transaction([&] {
    return db_.Exec("UPDATE cache_state SET boot_id = 'x'");
  }),
              Not(IsOk()));
  FsyncFailsFor() = 0;
  ASSERT_THAT(db_.StorageFailure(), Not(IsOk()));

  EXPECT_EQ(Fsync(f, fh).error, -EIO);
  ASSERT_EQ(Release(f, fh).error, 0);
}

// Row F1513 (review F3): an explicit access time on a directory whose
// phase-3 COMMIT fails leaves no stamp behind: the attributes stay unknown,
// and the next fill records the backing's (earlier) access time, not the
// stamp a listing left (kKeepStamp would prefer it). The drop is phase 1's,
// which committed before the syscall.
TEST_F(ClockTest, AnAtimeSetWhosePhase3CommitFailsLeavesNoStamp) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(List(d, false), IsOk());
  ASSERT_EQ(RowAtime(d), clock_.TimeNow());
  constexpr int64_t kSetSeconds = 1'000'000'000;
  absl::Time set = absl::FromUnixSeconds(kSetSeconds);
  FailCommitsFromTheNextStatx();
  AllLogCapture capture;
  EXPECT_EQ(SetAtime(d, set).error, 0);
  sqlite3_commit_hook(HarnessDb(), nullptr, nullptr);
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          "recording it in the cache failed"),
            1)
      << capture.Dump();
  ASSERT_EQ(Getattr(d).first.error, 0);
  EXPECT_EQ(RowAtime(d), set);
}

// At most one line a minute, whatever fails.
TEST_F(ClockTest, WhatCannotBeComparedLaterIsSaidOnceAMinute) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  AtBackingCall stat("StatFd", [](int /*n*/) { StatxFailure() = EIO; });
  observers_->Add(&stat);
  WarningCapture capture;
  for (std::string_view name : {"f", "g"}) {
    ASSERT_OK_AND_ASSIGN(InodeId id, Id(name));
    ASSERT_EQ(Open(id, O_RDWR).first.error, 0);
  }
  observers_->Remove(&stat);
  EXPECT_THAT(capture.lines, SizeIs(1));
}

// What dcfs read of the backing answers a request though the cache cannot
// record it (F3104): the cache's disk full, here a connection that refuses
// every write.
class UnrecordableReadTest : public DirCacheFSTest {
 protected:
  // f and s (a symlink) and the directory d with d/a, all listed.
  void MakeListed() {
    WriteFile(Path("f"));
    uint8_t value[] = {'v', 'a'};
    ASSERT_THAT(BackingSetxattr(Path("f"), "user.a", value, 0), IsOk());
    ASSERT_THAT(BackingSymlinkat("target", DirFd::Cwd(), Path("s")), IsOk());
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
    WriteFile(Path("d/a"));
    Start();
    ASSERT_THAT(PopulateDirectory(ctx_, kRootInode), IsOk());
    ASSERT_OK_AND_ASSIGN(f_, Id("f"));
    ASSERT_OK_AND_ASSIGN(s_, Id("s"));
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    ASSERT_THAT(Id("a", d_), IsOk());
    // So that no later listing moves d's access time (relatime).
    ASSERT_THAT(List(d_, false), IsOk());
  }

  // Makes unknown all that the cache can read again without a listing.
  void ForgetAll() {
    for (std::string_view sql :
         {"UPDATE inodes SET attrs_valid = 0, xattrs_complete = 0",
          "DELETE FROM symlinks", "DELETE FROM xattrs"}) {
      ASSERT_THAT(db_.Exec(sql), IsOk()) << sql;
    }
    ASSERT_THAT(
        MarkUnknown(ctx_, kRootInode, std::vector<std::string>{"missing"}),
        IsOk());
  }

  void RefuseWrites(bool refuse) {
    ASSERT_THAT(db_.Exec(absl::StrCat("PRAGMA query_only = ", refuse ? 1 : 0)),
                IsOk());
  }

  // A READDIRPLUS of d_, its reply as the kernel gets it.
  Reply Readdirplus() {
    struct fuse_read_in in = {};
    in.size = kRoomyListing;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_READDIRPLUS, static_cast<uint64_t>(d_), body);
  }

  Reply RawGetattr(InodeId id) {
    std::string body;
    AppendBytes(body, fuse_getattr_in{});
    return Send(FUSE_GETATTR, static_cast<uint64_t>(id), body);
  }

  // chosen: more than the three entries of d take.
  static constexpr uint32_t kRoomyListing = 4096;

  InodeId f_ = 0;
  InodeId s_ = 0;
  InodeId d_ = 0;
};

// Each request's reply is byte for byte the one it gets when the cache can
// record: the backing's answer, with the same timeouts. Nothing is recorded,
// and once the cache can record again, the next request does.
TEST_F(UnrecordableReadTest, EachReadIsAnsweredAsIfItWereRecorded) {
  MakeListed();
  struct Case {
    std::string_view name;
    absl::AnyInvocable<Reply()> send;
    int error = 0;
  };
  std::vector<Case> cases;
  cases.push_back({.name = "getattr", .send = [&] { return RawGetattr(f_); }});
  cases.push_back({.name = "lookup",
                   .send = [&] { return Lookup(kRootInode, "f").first; }});
  cases.push_back({.name = "no name", .send = [&] {
                     return Lookup(kRootInode, "missing").first;
                   }});
  cases.push_back(
      {.name = "readdirplus", .send = [&] { return Readdirplus(); }});
  cases.push_back({.name = "readlink", .send = [&] {
                     return Send(FUSE_READLINK, static_cast<uint64_t>(s_), "");
                   }});
  cases.push_back({.name = "getxattr", .send = [&] {
                     return Getxattr(f_, "user.a", kRoomyXattrBuffer);
                   }});
  cases.push_back({.name = "getxattr of none",
                   .send = [&] { return Getxattr(f_, "user.none"); },
                   .error = -ENODATA});
  cases.push_back({.name = "listxattr",
                   .send = [&] { return Listxattr(f_, kRoomyXattrBuffer); }});
  for (Case &c : cases) {
    SCOPED_TRACE(c.name);
    ForgetAll();
    Reply recorded = c.send();
    ASSERT_EQ(recorded.error, c.error);

    ForgetAll();
    RefuseWrites(true);
    Reply unrecorded = c.send();
    RefuseWrites(false);
    EXPECT_EQ(unrecorded.error, c.error);
    EXPECT_EQ(unrecorded.payload, recorded.payload);
    // The answer came from the backing and left the cache as it was: the
    // same request asks again, and is recorded.
    counter_.Reset();
    EXPECT_EQ(c.send().payload, recorded.payload);
    EXPECT_GT(counter_.counts().backing_calls, 0);
    counter_.Reset();
    EXPECT_EQ(c.send().payload, recorded.payload);
    EXPECT_EQ(counter_.counts().backing_calls, 0);
  }
}

// The attributes of an unrecorded answer, and how long the kernel may keep
// them.
struct fuse_attr_out AttrOutOf(const Reply &reply) {
  struct fuse_attr_out out{};
  EXPECT_EQ(reply.error, 0);
  EXPECT_GE(reply.payload.size(), sizeof(out));
  if (reply.payload.size() >= sizeof(out)) ReadBytes(reply.payload, out);
  return out;
}

// Why an unrecorded answer may keep the usual timeout, first: what the kernel
// may write with no request is known from the daemon's memory, not from the
// row, so a file open for writing has none, though nothing can be recorded.
TEST_F(UnrecordableReadTest, AFileOpenForWritingHasNoTimeout) {
  MakeListed();
  ForgetAll();
  RefuseWrites(true);
  EXPECT_NE(AttrOutOf(RawGetattr(f_)).attr_valid, 0u) << "nobody writes it";
  RefuseWrites(false);
  auto [open, fh] = Open(f_, O_RDWR);
  ASSERT_EQ(open.error, 0);
  RefuseWrites(true);
  struct fuse_attr_out out = AttrOutOf(RawGetattr(f_));
  RefuseWrites(false);
  EXPECT_EQ(out.attr_valid, 0u);
  EXPECT_EQ(out.attr_valid_nsec, 0u);
  EXPECT_EQ(Release(f_, fh).error, 0);
}

// And second: a change dcfs makes drops the kernel's copy once it is made,
// though neither the answer before it nor the change's own new attributes
// could be recorded, so the next stat sees it. (The drop's own GETATTR is the
// one a stat sends then: SeenDrop.)
TEST_F(UnrecordableReadTest, AChangeAfterwardsIsSeenByTheNextStat) {
  WriteFile(Path("f"));
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("f"), DirFd::Cwd(), Path("g"), 0),
      IsOk());
  MakeListed();
  ForgetAll();
  // Phase 1, which makes the attributes unknown, goes through.
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_attrs BEFORE UPDATE ON "
                       "inodes WHEN NEW.attrs_valid = 1 "
                       "BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  EXPECT_EQ(AttrOutOf(RawGetattr(f_)).attr.nlink, 2u);
  WatchDrops();
  EXPECT_EQ(Unlink(kRootInode, "g").error, 0);
  auto drop = absl::c_find_if(drop_watch_->drops,
                              [&](const SeenDrop &d) { return d.id == f_; });
  ASSERT_NE(drop, drop_watch_->drops.end());
  EXPECT_FALSE(drop->after_reply);
  EXPECT_EQ(AttrOutOf(drop->getattr).attr.nlink, 1u);
  EXPECT_EQ(AttrOutOf(RawGetattr(f_)).attr.nlink, 1u);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_attrs"), IsOk());
}

// The cache's disk full, for real: SQLite undoes the whole transaction by
// itself, and the next record, once there is room, goes through. The target
// is as long as one row of a page, and another such row is on the page, so its
// row needs a page more than the database may have.
TEST_F(UnrecordableReadTest, IsAnsweredWithTheDatabaseFull) {
  // chosen: over half a page of 4096 bytes.
  constexpr size_t kTargetBytes = 3000;
  std::string target(kTargetBytes, 't');
  for (std::string_view name : {"long1", "long2"}) {
    ASSERT_THAT(BackingSymlinkat(target, DirFd::Cwd(), Path(name)), IsOk());
  }
  MakeListed();
  ASSERT_OK_AND_ASSIGN(InodeId link, Id("long1"));
  ASSERT_THAT(
      db_.Exec(absl::StrCat("DELETE FROM symlinks WHERE inode = ", link)),
      IsOk());
  // As many pages as it has, and none of them free.
  ASSERT_THAT(db_.Exec("CREATE TABLE filler (b BLOB)"), IsOk());
  ASSERT_THAT(db_.Exec("PRAGMA max_page_count = 1"), IsOk());
  absl::Status filled = absl::OkStatus();
  while (filled.ok()) {
    filled = db_.Exec("INSERT INTO filler VALUES (zeroblob(3000))");
  }
  ASSERT_EQ(StatusToErrno(filled), ENOSPC) << filled;

  AllLogCapture log;
  Reply full = Send(FUSE_READLINK, static_cast<uint64_t>(link), "");
  EXPECT_EQ(full.error, 0);
  EXPECT_EQ(full.payload, target);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError, "answered with"), 1)
      << log.Dump();
  EXPECT_FALSE(db_.InTransaction());
  EXPECT_THAT(fs_->CacheFailure(), IsOk()) << "a full disk does not end dcfs";

  // chosen: room for more than the one row.
  ASSERT_THAT(db_.Exec("PRAGMA max_page_count = 100000"), IsOk());
  for (bool recorded : {false, true}) {
    counter_.Reset();
    EXPECT_EQ(Send(FUSE_READLINK, static_cast<uint64_t>(link), "").payload,
              target);
    EXPECT_EQ(counter_.counts().backing_calls == 0, recorded);
  }
}

// A record that fails on the cache's storage: the answer goes out, right, and
// the run ends before the next request (the loop's end check in main.cc reads
// CacheFailure after each: SessionLoopEndCheckTest). The COMMIT is the first
// after a TRUNCATE checkpoint, which fsyncs the WAL's header.
TEST_F(UnrecordableReadTest, IsAnsweredBeforeAFailedStorageEndsTheRun) {
  MakeListed();
  ForgetAll();
  Reply recorded = RawGetattr(f_);
  ForgetAll();
  ASSERT_THAT(db_.Checkpoint(), IsOk());
  ASSERT_THAT(fs_->CacheFailure(), IsOk());
  FsyncFailsFor() = WalInode();
  Reply unrecorded = RawGetattr(f_);
  FsyncFailsFor() = 0;
  EXPECT_EQ(unrecorded.error, 0);
  EXPECT_EQ(unrecorded.payload, recorded.payload);
  EXPECT_EQ(StatusToErrno(fs_->CacheFailure()), EIO);
}

// An opendir only looks at the type.
TEST_F(UnrecordableReadTest, AnOpendirIsAnswered) {
  MakeListed();
  ForgetAll();
  RefuseWrites(true);
  EXPECT_EQ(Opendir(d_).error, 0);
  RefuseWrites(false);
}

// A reply that carries a node id, or a listing's offsets, needs the row the
// cache cannot write; and an open its hold's.
TEST_F(UnrecordableReadTest, AReplyThatNeedsANewRowFails) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("cold"), 0755), IsOk());
  WriteFile(Path("cold/a"));
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  MakeListed();
  ASSERT_OK_AND_ASSIGN(InodeId cold, Id("cold"));
  FakeSubvolume("mp");
  std::vector<std::string> names = {"f", "mp", "missing"};
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, names), IsOk());
  // The write of a name, inside the transaction that has begun.
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_names BEFORE UPDATE ON "
                       "dentries BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  EXPECT_NE(Lookup(kRootInode, "f").first.error, 0);
  EXPECT_NE(Lookup(kRootInode, "mp").first.error, 0);
  EXPECT_EQ(Lookup(kRootInode, "missing").first.error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_names"), IsOk());
  RefuseWrites(true);
  EXPECT_NE(Lookup(kRootInode, "f").first.error, 0);
  EXPECT_NE(Open(f_, O_RDONLY).first.error, 0);
  EXPECT_THAT(List(cold, false), Not(IsOk()));
  EXPECT_THAT(List(cold, true), Not(IsOk()));
  RefuseWrites(false);
  EXPECT_EQ(Lookup(kRootInode, "f").first.error, 0);
  EXPECT_THAT(List(cold, false),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "a")));
}

// The failing cache is logged at ERROR, once a minute for the whole daemon.
TEST_F(UnrecordableReadTest, IsLoggedUnderTheDaemonsLimit) {
  MakeListed();
  ForgetAll();
  AllLogCapture log;
  RefuseWrites(true);
  EXPECT_EQ(Getattr(f_).first.error, 0);
  EXPECT_EQ(Getattr(d_).first.error, 0);
  EXPECT_EQ(Getxattr(f_, "user.a").error, 0);
  RefuseWrites(false);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError,
                      absl::StrCat("inode ", f_,
                                   ": answered with the attributes the "
                                   "backing gave")),
            1)
      << log.Dump();
  EXPECT_EQ(log.Count(absl::LogSeverity::kError), 1) << log.Dump();
}

// The model has no record that fails: the directory's trace ends with a
// "failed" cut, with no reply line that T_Reply would reject.
TEST_F(UnrecordableReadTest, EndsTheDirectorysTraceFailed) {
  MakeListed();
  struct Case {
    std::string_view name;
    absl::AnyInvocable<Reply()> send;
  };
  std::vector<Case> cases;
  cases.push_back(
      {.name = "getattr", .send = [&] { return RawGetattr(kRootInode); }});
  cases.push_back({.name = "no-name", .send = [&] {
                     return Lookup(kRootInode, "missing").first;
                   }});
  for (Case &c : cases) {
    SCOPED_TRACE(c.name);
    ForgetAll();
    std::string path =
        absl::StrCat(::testing::TempDir(), "/", c.name, ".trace");
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor fd,
        BackingOpenat(DirFd::Cwd(), path, O_WRONLY | O_CREAT | O_TRUNC, 0600));
    {
      TraceRecorder recorder(fd, "selfcheck", /*files=*/false,
                             /*lifetimes=*/false, /*identities=*/false,
                             /*directories=*/true);
      observers_->Add(&recorder);
      absl::Cleanup remove = [&] { observers_->Remove(&recorder); };
      recorder.BeginAll(ctx_);
      RefuseWrites(true);
      EXPECT_EQ(c.send().error, 0);
      RefuseWrites(false);
    }
    std::vector<std::string> root;
    for (std::string_view line :
         absl::StrSplit(ReadWholeFile(path), '\n', absl::SkipEmpty())) {
      if (line.starts_with(
              absl::StrCat("DCFS-TRACE selfcheck ", kRootInode, " "))) {
        root.emplace_back(line);
      }
    }
    ASSERT_FALSE(root.empty());
    EXPECT_THAT(root.back(),
                AllOf(HasSubstr("\"ev\":\"cut\""),
                      HasSubstr("failed: a record of what a request read")));
    EXPECT_THAT(root, Not(Contains(HasSubstr("\"ev\":\"reply\""))));
    EXPECT_THAT(root, Not(Contains(HasSubstr("\"ev\":\"unexplained\""))));
  }
}

}  // namespace
}  // namespace dcfs
