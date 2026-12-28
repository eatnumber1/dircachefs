// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What DirCacheFS leaves at its end and finds at its next start: files that a
// dead connection holds, a stop of the kernel, and a map of ids that changed.

#include <asm-generic/errno.h>
#include <endian.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/fuse.h>
#include <linux/limits.h>
#include <linux/magic.h>
// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/ioctl.h>  // IWYU pragma: keep (FS_IOC_* macros)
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
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/log_severity.h"
#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/string_view.h"
#include "absl/time/simulated_clock.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "absl/types/source_location.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/proc_status.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/mounts_below.h"
#include "dcfs/protocol_events.h"
#include "dcfs/sqlite.h"
#include "dcfs/testonly/atime_fixture.h"
#include "dcfs/testonly/cost_counter.h"
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"
#include "dcfs/testonly/fs_faults.h"
#include "dcfs/testonly/invariant_checker.h"
#include "dcfs/testonly/observers.h"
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
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Ne;
using ::testing::Not;
using ::testing::Optional;
using ::testing::SizeIs;
using ::testing::UnorderedElementsAre;

// The same start with nothing dirty: keeping the file makes its name
// unknown, and the re-read resolves it, so that the next `ls` lists nothing
// of the backing. The attributes stay unknown while the reader lives.
TEST_F(DeadConnectionTest, TheStartResolvesTheNameOfAFileKeptForAReader) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "f"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
  EXPECT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(true));
  EXPECT_THAT(GetAttr(ctx_, f), IsOkAndHolds(Field(&CachedAttr::valid, false)));
}

// A clean stop with a reader left, and a start that finds its connection
// alive: the commit that makes the file's row a mutation's stops the database
// saying clean (formal/dcfs_steps.tla, DeadOpenRow; CleanMeansNoWriterRow),
// so a start that dies before its last commit (here its boot id's update is
// refused) leaves it saying unclean, and the next one, the connection gone,
// recovers the row rather than carry it (known_bugs/dead_open_keeps_clean).
TEST_F(DeadConnectionTest, TheRowKeptForAConnectionEndsTheCleanShutdown) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  StartTrace();
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  EndSession(se_);  // DESTROY: the hold stays.
  se_ = nullptr;
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ASSERT_THAT(GetCleanShutdown(db_), IsOkAndHolds(true));
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_boot BEFORE UPDATE OF "
                       "boot_id ON cache_state BEGIN SELECT RAISE(FAIL, "
                       "'refused'); END"),
              IsOk());
  EXPECT_THAT(Restart(
                  "boot", [](Context &) {}, /*dead_connection_lives=*/true),
              Not(IsOk()));
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_boot"), IsOk());
  EXPECT_THAT(HasMutationMark(ctx_, f), IsOkAndHolds(true));
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(false));

  AttrsAtTheProbesEnd at_probe(f);
  observers_->Add(&at_probe);
  ASSERT_THAT(Restart("boot"), IsOk());
  observers_->Remove(&at_probe);
  EXPECT_THAT(at_probe.valid, Optional(false));
}

// The two are one commit: if the flag cannot be cleared, the row is not marked
// either, and the start fails.
TEST_F(DeadConnectionTest, ARowIsNotKeptWithTheDatabaseStillClean) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  EndSession(se_);  // DESTROY: the hold stays.
  se_ = nullptr;
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_unclean BEFORE UPDATE OF "
                       "clean_shutdown ON cache_state BEGIN SELECT RAISE("
                       "FAIL, 'refused'); END"),
              IsOk());
  EXPECT_THAT(Restart(
                  "boot", [](Context &) {}, /*dead_connection_lives=*/true),
              Not(IsOk()));
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_unclean"), IsOk());
  EXPECT_THAT(HasMutationMark(ctx_, f), IsOkAndHolds(false));
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(true));
}

// A connection of an earlier run lives at the start: a file held when that
// run ended may be read or written through the dead mount at any moment,
// so the start makes its row a mutation's, keeps its held_inodes row with
// no copy, forgets its xattrs, and keeps it (formal/dcfs_steps.tla,
// DeadOpenRow; known_bugs/dead_open_unmarked).
TEST_F(DeadConnectionTest, TheStartMarksAFileOpenWhenTheRunEnded) {
  MakeOldFile();
  uint8_t v[] = {'v'};
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.k", v, 0), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Getxattr(f, "user.k").error, 0);
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  ASSERT_THAT(HeldRow(f), IsHeldRow(true));
  ASSERT_OK_AND_ASSIGN(DeadConnection conn, MakeConnection(kConnection));
  StopAndStart("boot", {conn});
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EXPECT_THAT(HasMutationMark(ctx_, f), IsOkAndHolds(true));
  EXPECT_THAT(GetXattr(ctx_, f, "user.k"), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(ctx_.dead_held, ElementsAre(f));
}

// After a crash with a regular file's mutation row and no held_inodes row
// (here a chmod's; the start cannot tell it from a writer's) and a
// connection alive, the start gives the file a held_inodes row too, so a
// later clear of its row leaves the next start the same knowledge; a
// directory's mutation row gets none (only a file is opened through
// passthrough). (A writer's file has its written hold: the start makes it
// an open's, AKeptFileHoldsAnOpensRowNotAWrittenHold.)
TEST_F(DeadConnectionTest, TheStartHoldsAFileWithAMutationRow) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Chmod(f, 0600).error, 0);
  ASSERT_EQ(Mkdir(kRootInode, "n").first.error, 0);
  ASSERT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  ASSERT_THAT(Dirty(), Contains(kRootInode));
  ASSERT_THAT(Restart(
                  "boot",
                  [&](Context &ctx) {
                    EXPECT_THAT(ctx.dead_held, Contains(f));
                    EXPECT_THAT(ctx.dead_held, Not(Contains(kRootInode)));
                    // The re-read leaves it alone: the dead mount may write
                    // it after any read.
                    EXPECT_THAT(GetAttr(ctx, f),
                                IsOkAndHolds(Field(&CachedAttr::valid, false)));
                    EXPECT_THAT(GetAttr(ctx, kRootInode),
                                IsOkAndHolds(Field(&CachedAttr::valid, true)));
                  },
                  /*dead_connection_lives=*/true),
              IsOk());
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EXPECT_THAT(HeldRow(kRootInode), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// A kept file's attributes are read from the backing at each GETATTR and
// never recorded, with a zero attribute timeout, as a written file's
// (formal/dcfs.tla, DeadConnUnknown): the dead mount's reads move its
// access time with no request.
TEST_F(DeadConnectionTest, AKeptFileIsReadAndNotRecorded) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  ReadBacking(Path("f"));
  struct fuse_getattr_in in = {};
  std::string body;
  AppendBytes(body, in);
  Reply reply = Send(FUSE_GETATTR, static_cast<uint64_t>(f), body);
  ASSERT_EQ(reply.error, 0);
  struct fuse_attr_out out{};
  ASSERT_GE(reply.payload.size(), sizeof(out));
  ReadBytes(reply.payload, out);
  EXPECT_EQ(absl::FromUnixSeconds(static_cast<int64_t>(out.attr.atime)) +
                absl::Nanoseconds(out.attr.atimensec),
            BackingAtime(Path("f")));
  EXPECT_EQ(out.attr_valid, 0u);
  EXPECT_EQ(out.attr_valid_nsec, 0u);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
}

// No sync point clears a kept file's row: the dead mount may write after
// any syncfs (formal/dcfs_sync.tla, SyncKeepsWriting;
// known_bugs/sync_clears_dead_held).
TEST_F(DeadConnectionTest, ASyncPointKeepsAKeptFilesRow) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  EXPECT_THAT(Dirty(), Contains(f));
}

// Nor is this run's stop clean while it keeps one: the dead mount may write
// it after the stop, and only an unclean stop makes the next start forget it
// (dcfs_steps.tla, StopKeepsF).
TEST_F(DeadConnectionTest, AStopThatKeepsAFileIsNotClean) {
  MakeOldFile();
  ASSERT_THAT(KeepAHeldFile(), IsOk());
  EXPECT_THAT(FinishRun(ctx_), StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(false));
}

// No xattr of a kept file is recorded: a write through the dead mount
// removes security.capability on the backing alone (formal/dcfs_atime.tla,
// CapFillable).
TEST_F(DeadConnectionTest, AKeptFilesXattrIsNotRecorded) {
  MakeOldFile();
  uint8_t v[] = {'v'};
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.k", v, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  EXPECT_EQ(Getxattr(f, "user.k").error, 0);
  EXPECT_THAT(GetXattr(ctx_, f, "user.k"), IsOkAndHolds(std::nullopt));
}

// This run's last release of a kept file records it unknown and marked,
// and keeps its held_inodes row, which the connection's late close needs
// (formal/dcfs_atime.tla, HeldFillMark's LastHold;
// known_bugs/stop_clears_writer_row's shape).
TEST_F(DeadConnectionTest, AReleaseOfAKeptFileKeepsItsHeldRow) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EXPECT_THAT(HasMutationMark(ctx_, f), IsOkAndHolds(true));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
}

// While the connection lives, a check lets nothing go
// (known_bugs/late_close_before_gone).
TEST_F(DeadConnectionTest, NothingIsClosedWhileTheConnectionLives) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  fs_->CheckDeadConnections();
  EXPECT_THAT(ctx_.dead_held, ElementsAre(f));
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
}

// Once the connection's directory is gone, the next check delivers the late
// close (DeadGone), once: the row is a mutation's (DeadOpenRow), so the
// close only ends the hold, and the next sync point clears the row.
TEST_F(DeadConnectionTest, TheLateCloseComesWhenTheConnectionGoes) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  ASSERT_THAT(AddHeldMount(db_, kConnection), IsOk());
  EndConnection(kConnection);
  {
    // Once: the check after it tracks nothing.
    AllLogCapture log;
    fs_->CheckDeadConnections();
    fs_->CheckDeadConnections();
    EXPECT_EQ(log.Count(absl::LogSeverity::kInfo,
                        "every dead connection of this cache is gone"),
              1)
        << log.Dump();
  }
  EXPECT_THAT(ListHeldMounts(db_), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(ctx_.dead_held, IsEmpty());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(Dirty(), Contains(f));
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  EXPECT_THAT(Dirty(), Not(Contains(f)));
}

// A late close at the going that cannot commit (its end of the hold
// refused) keeps the file kept, unknown, and is made again at each
// wake-up, its failure logged once: no held_inodes row outlives its
// keeping.
TEST_F(DeadConnectionTest, AFailedLateCloseAtTheGoingIsMadeAgain) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  EndConnection(kConnection);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_end BEFORE DELETE ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  {
    AllLogCapture log;
    fs_->CheckDeadConnections();
    fs_->CheckDeadConnections();
    EXPECT_EQ(log.Count(absl::LogSeverity::kWarning,
                        absl::StrCat("the late close of inode ", f)),
              1)
        << log.Dump();
  }
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_end"), IsOk());
  EXPECT_THAT(ctx_.dead_held, ElementsAre(f));
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  fs_->CheckDeadConnections();
  EXPECT_THAT(ctx_.dead_held, IsEmpty());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// Which connection held which file is not recorded, so the kept files wait
// for the last connection to go: a conservative stand-in for the model's
// single file's dead opens (DeadConnectionMayLive).
TEST_F(DeadConnectionTest, NothingIsClosedUntilTheLastConnectionGoes) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  ASSERT_OK_AND_ASSIGN(DeadConnection first, MakeConnection(kConnection));
  ASSERT_OK_AND_ASSIGN(DeadConnection second, MakeConnection(kOtherConnection));
  StopAndStart("boot", {first, second});
  EndConnection(kConnection);
  fs_->CheckDeadConnections();
  EXPECT_THAT(ctx_.dead_held, ElementsAre(f));
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EndConnection(kOtherConnection);
  fs_->CheckDeadConnections();
  EXPECT_THAT(ctx_.dead_held, IsEmpty());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// A dead connection whose number this run's own mount got has gone (a
// live superblock never shares a number): the next check closes the kept
// file, and the held_mounts row of that number, this run's own now, stays.
TEST_F(DeadConnectionTest, ThisRunsOwnNumberEndsTheDeadConnection) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  ASSERT_THAT(AddHeldMount(db_, kConnection), IsOk());
  fs_->NoteOwnConnection(kConnection);
  fs_->CheckDeadConnections();
  EXPECT_THAT(ctx_.dead_held, IsEmpty());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(ListHeldMounts(db_), IsOkAndHolds(ElementsAre(kConnection)));
}

// A gone connection whose held_mounts row cannot be deleted (the delete
// refused) is said so at WARNING, and its row stays for the next start to
// look at; the kept files are closed all the same.
TEST_F(DeadConnectionTest, AGoneConnectionWhoseRowStaysStillCloses) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  ASSERT_THAT(AddHeldMount(db_, kConnection), IsOk());
  EndConnection(kConnection);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_forget BEFORE DELETE ON "
                       "held_mounts BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  AllLogCapture log;
  fs_->CheckDeadConnections();
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_forget"), IsOk());
  EXPECT_EQ(
      log.Count(absl::LogSeverity::kWarning,
                absl::StrCat("could not forget FUSE connection ", kConnection)),
      1)
      << log.Dump();
  EXPECT_THAT(ListHeldMounts(db_), IsOkAndHolds(ElementsAre(kConnection)));
  EXPECT_THAT(ctx_.dead_held, IsEmpty());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// A start that keeps no file tracks no connection: no file of the cache
// is open on a dead mount it can see, so their rows go at once, with no
// watch and no look at a later wake-up. A program's mapping alone keeps
// no held_inodes row, so this misses it (the known gap of row F3014).
TEST_F(DeadConnectionTest, AStartThatKeepsNoFileTracksNoConnection) {
  MakeOldFile();
  Start();
  ASSERT_THAT(AddHeldMount(db_, kConnection), IsOk());
  ASSERT_OK_AND_ASSIGN(DeadConnection conn, MakeConnection(kConnection));
  StopAndStart("boot", {conn});
  EXPECT_THAT(ctx_.dead_held, IsEmpty());
  EXPECT_THAT(ListHeldMounts(db_), IsOkAndHolds(IsEmpty()));
  EXPECT_FALSE(fs_->DeadConnectionEvents().valid());
  EndConnection(kConnection);
  AllLogCapture log;
  fs_->CheckDeadConnections();
  EXPECT_EQ(log.Count(absl::LogSeverity::kInfo, "is gone"), 0) << log.Dump();
}

// After a reboot no connection of an earlier boot lives: a live number is
// another mount's. The start drops every held_mounts row, keeps nothing
// and closes what the last run held as a power loss leaves it.
TEST_F(DeadConnectionTest, AStartAfterARebootTracksNoConnection) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  StopAndStart("boot", {});  // Records the boot id.
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  ASSERT_THAT(AddHeldMount(db_, kConnection), IsOk());
  ASSERT_THAT(AddHeldMount(db_, kOtherConnection), IsOk());
  ASSERT_OK_AND_ASSIGN(DeadConnection conn, MakeConnection(kConnection));
  StopAndStart("rebooted", {conn});
  EXPECT_THAT(ctx_.dead_held, IsEmpty());
  EXPECT_THAT(ListHeldMounts(db_), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_FALSE(fs_->DeadConnectionEvents().valid());
}

// The read of the watch's events that fails, here with no watch, is said:
// only EAGAIN is their end.
TEST_F(DeadConnectionTest, AFailedReadOfTheEventsIsSaid) {
  Start();
  WarningCapture capture;
  fs_->OnDeadConnectionEvents();
  EXPECT_THAT(capture.lines,
              ElementsAre(HasSubstr("the events of FUSE connections")));
}

// The events are read to their end, which is no failure.
TEST_F(DeadConnectionTest, TheEventsAreReadToTheirEnd) {
  MakeOldFile();
  ASSERT_THAT(KeepAHeldFile(), IsOk());
  ASSERT_TRUE(fs_->DeadConnectionEvents().valid());
  EndConnection(kConnection);
  WarningCapture capture;
  fs_->OnDeadConnectionEvents();
  EXPECT_THAT(capture.lines, IsEmpty());
  std::array<char, PATH_MAX> left = {};
  EXPECT_EQ(ErrnoOf(ReadInotifyEvents(fs_->DeadConnectionEvents(), left.data(),
                                      left.size())
                        .status()),
            EAGAIN);
}

// A start that cannot watch its fusectl mount (inotify_init1's EMFILE: the
// per-user instance limit) says so and looks at each wake-up all the same.
TEST_F(DeadConnectionTest, AStartThatCannotWatchStillLooks) {
  MakeOldFile();
  InotifyInitErrno() = EMFILE;
  absl::Cleanup no_failure = [] { InotifyInitErrno() = 0; };
  AllLogCapture log;
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning,
                      "cannot watch dcfs's fusectl mount"),
            1)
      << log.Dump();
  EXPECT_FALSE(fs_->DeadConnectionEvents().valid());
  EndConnection(kConnection);
  fs_->CheckDeadConnections();
  EXPECT_THAT(ctx_.dead_held, IsEmpty());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// A file this run holds when the connection goes is no longer kept, but
// its held_inodes row is now its own hold's, beside the mutation's row the
// start gave it (DeadOpenRow, which only a sync point clears): its last
// release records and ends it.
TEST_F(DeadConnectionTest, AFileThisRunHoldsAtTheGoingEndsAtItsRelease) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  EndConnection(kConnection);
  fs_->CheckDeadConnections();
  EXPECT_THAT(ctx_.dead_held, IsEmpty());
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EXPECT_THAT(HasMutationMark(ctx_, f), IsOkAndHolds(true));
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_EQ(CachedAtime(f), BackingAtime(Path("f")));
}

// A stop with a writer left keeps the file's mutation row beside its
// held_inodes row (formal/dcfs_steps.tla, StopKeepsF): the
// dead mount may still write, so the stop is not clean
// (known_bugs/stop_clears_writer_row).
TEST_F(DeadConnectionTest, TheStopKeepsAWritersRow) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  EndSession(se_);
  se_ = nullptr;
  EXPECT_THAT(FinishRun(ctx_), Not(IsOk()));
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EXPECT_THAT(HasMutationMark(ctx_, f), IsOkAndHolds(true));
}

// So does one whose writer's held_inodes row DESTROY could not make an
// open's (its update refused: the row stays the written hold, which the
// stop's clear does not keep a row for): the mutation row is then all that
// says the file may change, so the stop keeps it and is not clean.
TEST_F(DeadConnectionTest, TheStopKeepsAWritersRowWhoseHoldFailed) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_held BEFORE UPDATE ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  EndSession(se_);
  se_ = nullptr;
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
  EXPECT_THAT(FinishRun(ctx_), Not(IsOk()));
  EXPECT_THAT(HeldWritten(f), IsOkAndHolds(Optional(true)));
  EXPECT_THAT(HasMutationMark(ctx_, f), IsOkAndHolds(true));
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(false));
}

// So does a stop with a reader left whose file a mutation marked
// (StopKeepsF asks for a held_inodes row and a mutation's row, whoever
// holds the file).
TEST_F(DeadConnectionTest, TheStopKeepsAMarkedReadersRow) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  ASSERT_EQ(Chmod(f, 0600).error, 0);
  EndSession(se_);
  se_ = nullptr;
  EXPECT_THAT(FinishRun(ctx_), Not(IsOk()));
  EXPECT_THAT(HasMutationMark(ctx_, f), IsOkAndHolds(true));
}

// The stop and the start in the stop's tests below: a mkdir's rows dirty
// (beside a symlink, "link", whose row is clean), then an orderly stop.
class StopStartTest : public DirCacheFSTest {
 protected:
  void SetUp() override {
    DirCacheFSTest::SetUp();
    ASSERT_THAT(BackingSymlinkat("new", DirFd::Cwd(), Path("link")), IsOk());
    Start();
    // A running daemon, started on boot "boot" over SOURCE's mount
    // kMountId (what its StartRun recorded).
    ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
    ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
    ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
    ASSERT_THAT(PopulateDirectory(ctx_, kRootInode), IsOk());
    // The kernel looks a name up before it makes it.
    ASSERT_EQ(Lookup(kRootInode, "new").second.nodeid, 0u);
    ASSERT_EQ(Mkdir(kRootInode, "new").first.error, 0);
    ASSERT_OK_AND_ASSIGN(new_, Id("new"));
    ASSERT_THAT(Dirty(), Contains(kRootInode));
    EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  }

  // Whether the root's listing still answers "new" from the cache alone.
  bool NewIsKnown() {
    absl::StatusOr<LookupResult> found = CachedLookup(ctx_, kRootInode, "new");
    return found.ok() && found->kind == LookupResult::Kind::kFound;
  }

  // What the cache of a new process knows of the root and "new" after its
  // start: what a walk would serve without a backing read.
  struct RereadState {
    bool new_known = false;
    bool root_listed = false;
    bool root_valid = false;
    bool root_xattrs = false;
    bool new_xattrs = false;
    bool new_valid = false;
    bool new_listed = false;
  };
  RereadState Reread(Context &ctx) const {
    RereadState state;
    absl::StatusOr<LookupResult> found = CachedLookup(ctx, kRootInode, "new");
    state.new_known = found.ok() && found->kind == LookupResult::Kind::kFound &&
                      found->id == new_;
    state.root_listed = IsDirComplete(ctx, kRootInode).value_or(false);
    absl::StatusOr<CachedAttr> root = GetAttr(ctx, kRootInode);
    state.root_valid = root.ok() && root->valid;
    absl::StatusOr<CachedAttr> made = GetAttr(ctx, new_);
    state.new_valid = made.ok() && made->valid;
    state.new_listed = IsDirComplete(ctx, new_).value_or(false);
    state.root_xattrs =
        ListXattrs(ctx, kRootInode).value_or(std::nullopt).has_value();
    state.new_xattrs = ListXattrs(ctx, new_).value_or(std::nullopt).has_value();
    return state;
  }

  // The inode "new" has (SetUp).
  InodeId new_ = 0;

  // Fails the first statx after the start's probe (RecoveryDone) with EIO.
  class FailTheFirstStatxAfterTheProbe final : public ProtocolEvents {
   public:
    void RecoveryDone(Context & /*ctx*/) override {
      StatxFailure() = EIO;
      armed = true;
    }
    bool armed = false;
  };
};

// What a recovering start's own listings learn of chattr +A does not stay: the
// kernel holds none of those directories, so no FORGET would take it out.
TEST_F(StopStartTest, AStartKeepsNoDirectorysAccessTimeFlag) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor root,
      BackingOpenat(DirFd::Cwd(), Path(""), O_RDONLY | O_DIRECTORY));
  int flags = 0;
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(root, &flags), IsOk());
  flags |= FS_NOATIME_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(root, &flags), IsOk());
  EXPECT_THAT(Restart("another boot",
                      [](Context &ctx) {
                        EXPECT_THAT(IsDirComplete(ctx, kRootInode),
                                    IsOkAndHolds(true));
                        EXPECT_EQ(ctx.keeps_atime.size(), 0u);
                      }),
              IsOk());
}

// The stop makes no call that can reach the backing device (russ,
// 2026-12-22: "One thing we should optimize around here is avoiding spinups
// during shutdown"): no syncfs, no fsync, no read. It is clean, and the dirty
// rows stay as they are.
TEST_F(StopStartTest, TheStopMakesNoBackingCallAndKeepsTheDirtySet) {
  BackingCalls stop;
  ctx_.events = &stop;
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ctx_.events = &NoProtocolEvents();
  EXPECT_THAT(stop.calls, testing::IsEmpty());
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(true));
  EXPECT_THAT(Dirty(), Contains(kRootInode));
}

// A start after a clean stop on the same boot over the same instance of
// the backing filesystem is as if dcfs had never stopped: it forgets nothing,
// carries the dirty rows as they are, probes nothing and makes no backing
// call (formal/dcfs_steps.tla, StartTrusts).
TEST_F(StopStartTest, TheSameBootAndInstanceCarryTheDirtyRows) {
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  BackingCalls start;
  ctx_.events = &start;
  absl::StatusOr<RowsToRecover> recovered = StartRun(ctx_, "boot", kMountId);
  ctx_.events = &NoProtocolEvents();
  ASSERT_THAT(recovered, Recovers(IsEmpty()));
  EXPECT_THAT(start.calls, testing::IsEmpty());
  EXPECT_TRUE(NewIsKnown());
  EXPECT_THAT(Dirty(), Contains(kRootInode));
}

// After a reboot (a new boot id) the rows a clean stop carried are
// recovered as after a crash: the stop's machine may have lost what they
// stand for (known_bugs/start_trusts_after_reboot).
TEST_F(StopStartTest, ANewBootRecoversTheCarriedRows) {
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  EXPECT_THAT(StartRun(ctx_, "boot2", kMountId),
              Recovers(Contains(kRootInode)));
  EXPECT_FALSE(NewIsKnown());
  EXPECT_THAT(Dirty(), Contains(kRootInode));
}

// Over another instance of the backing filesystem (a new unique mount id:
// it was unmounted and mounted again, perhaps after it failed) the carried
// rows are recovered too (known_bugs/start_trusts_new_instance).
TEST_F(StopStartTest, AnotherInstanceRecoversTheCarriedRows) {
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  EXPECT_THAT(StartRun(ctx_, "boot", kMountId + 1),
              Recovers(Contains(kRootInode)));
  EXPECT_FALSE(NewIsKnown());
}

// A start that recovers (here: over another instance of the backing, which
// was just mounted, so its disk is up) re-reads at once what the recovery
// forgot: the dirty directory's listing, its attributes and xattrs, so that
// the first requests after it read nothing from the backing (russ's
// standing order to minimise spin-ups: a lazy later read is a spin-up).
TEST_F(StopStartTest, ARecoveringStartRereadsWhatItForgot) {
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  mount_id_ = kMountId + 1;
  ASSERT_THAT(Restart("boot"), IsOk());
  // The database the new process left, read through ctx_.
  RereadState state = Reread(ctx_);
  EXPECT_TRUE(state.new_known);
  EXPECT_TRUE(state.root_listed);
  EXPECT_TRUE(state.root_xattrs);
  EXPECT_TRUE(state.new_xattrs);
  EXPECT_TRUE(state.root_valid);
  EXPECT_TRUE(state.new_valid);
  EXPECT_TRUE(state.new_listed);
}

// A start that trusts its rows (the same boot and instance) re-reads
// nothing: no listing reaches the backing (its zero device requests are
// the spin-up ratchet's w38 to w41).
TEST_F(StopStartTest, ATrustingStartRereadsNothing) {
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  BackingCalls start;
  observers_->Add(&start);
  ASSERT_THAT(Restart("boot"), IsOk());
  observers_->Remove(&start);
  EXPECT_THAT(start.calls, Not(Contains("getdents64")));
  EXPECT_TRUE(NewIsKnown());
}

// The re-read is best effort, one row and one part at a time: a read that
// fails (here the first statx after the probe, the probe of "new" in the
// root's listing: the root's attributes are InitRoot's) is logged and
// leaves that part unknown, as the recovery left it, and the rest is read
// ("new"'s own attributes and listing); nothing is tried again.
TEST_F(StopStartTest, ARereadThatFailsLeavesThatPartUnknown) {
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  mount_id_ = kMountId + 1;
  FailTheFirstStatxAfterTheProbe fail;
  observers_->Add(&fail);
  AllLogCapture log;
  ASSERT_THAT(Restart("boot"), IsOk());
  observers_->Remove(&fail);
  StatxFailure() = 0;
  RereadState state = Reread(ctx_);
  EXPECT_TRUE(fail.armed);
  EXPECT_TRUE(state.root_valid);
  EXPECT_FALSE(state.root_listed);
  EXPECT_FALSE(state.new_known);
  EXPECT_TRUE(state.new_valid);
  EXPECT_TRUE(state.new_listed);
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "could not re-read"), 1);
}

// The re-read is the daemon's own read, which no user asked for: it lists
// each directory through a descriptor opened with O_NOATIME, so no access
// time on the backing moves (xfstests generic/003: a directory's access
// time must not move on a read-only mount; the backing's results match
// what its users did). A user's readdir through dcfs is not one of these:
// AtimeTest.
TEST_F(StopStartTest, ARecoveringStartsRereadMovesNoAccessTime) {
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  // Access times older than the modification times, which a listing moves
  // under relatime as under strictatime (fs/inode.c:relatime_need_update,
  // Linux v7.3-rc7). That a listing does here is checked on "probe" first.
  ASSERT_THAT(MakeDirectory(Path("probe")), IsOk());
  SetTimes(Path("probe"), kOldAtimeAgo, kOldMtimeAgo);
  absl::Time probe_before = BackingAtime(Path("probe"));
  ASSERT_THAT(ListDirectory(Path("probe")), IsOk());
  ASSERT_NE(BackingAtime(Path("probe")), probe_before)
      << "a listing on this backing filesystem does not move access times";
  SetTimes(Path("new"), kOldAtimeAgo, kOldMtimeAgo);
  SetTimes(Path("link"), kOldAtimeAgo, kOldMtimeAgo);
  SetTimes(Path(""), kOldAtimeAgo, kOldMtimeAgo);
  absl::Time new_before = BackingAtime(Path("new"));
  absl::Time link_before = BackingAtime(Path("link"));
  absl::Time root_before = BackingAtime(Path(""));
  mount_id_ = kMountId + 1;
  ASSERT_THAT(Restart("boot"), IsOk());
  RereadState state = Reread(ctx_);
  ASSERT_TRUE(state.root_listed);
  ASSERT_TRUE(state.new_listed);
  EXPECT_EQ(BackingAtime(Path("new")), new_before);
  EXPECT_EQ(BackingAtime(Path("")), root_before);
  EXPECT_EQ(BackingAtime(Path("link")), link_before);
  ASSERT_OK_AND_ASSIGN(InodeId link, Id("link"));
  EXPECT_THAT(CachedReadlink(ctx_, link), IsOkAndHolds("new"));
}

// What a recovering start's re-read asks of the backing: exactly what the
// recovery forgot. A directory "listed" of kFiles files and a symlink, all
// of it cached and clean; a test marks rows dirty and calls
// StartAgainOverAnotherInstance.
class RereadTest : public DirCacheFSTest {
 protected:
  static constexpr size_t kFiles = 8;

  void SetUp() override {
    DirCacheFSTest::SetUp();
    ASSERT_THAT(MakeDirectory(Path("listed")), IsOk());
    for (size_t i = 0; i < kFiles; ++i) {
      WriteFile(Path(absl::StrCat("listed/f", i)));
    }
    ASSERT_THAT(BackingSymlinkat("f0", DirFd::Cwd(), Path("listed/link")),
                IsOk());
    Start();
    // A running daemon, started on boot "boot" over SOURCE's mount
    // kMountId.
    ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
    ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
    ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
    ASSERT_THAT(PopulateDirectory(ctx_, kRootInode), IsOk());
    ASSERT_OK_AND_ASSIGN(listed_, Id("listed"));
    ASSERT_THAT(PopulateDirectory(ctx_, listed_), IsOk());
    for (size_t i = 0; i < kFiles; ++i) {
      ASSERT_OK_AND_ASSIGN(files_[i], Id(absl::StrCat("f", i), listed_));
    }
    ASSERT_OK_AND_ASSIGN(link_, Id("link", listed_));
    ASSERT_THAT(IsDirComplete(ctx_, listed_), IsOkAndHolds(true));
    ASSERT_THAT(Dirty(), IsEmpty());
  }

  void MarkMutated(InodeId id) {
    InodeId ids[] = {id};
    ASSERT_THAT(MarkDirty(ctx_, ids), IsOk());
  }

  // The daemon stopped, the backing mounted again (a new unique mount id),
  // and the daemon started, as main.cc starts it; the start's backing calls
  // are in `start_calls_`.
  void StartAgainOverAnotherInstance() {
    EndSession(se_);
    se_ = nullptr;
    ASSERT_THAT(FinishRun(ctx_), IsOk());
    fs_.reset();
    // A new process's MountFds is empty (Startup sets the source's).
    ctx_.mounts = MountFds();
    ASSERT_THAT(SetNoAtime(ctx_.mounts), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
    BackingCalls start;
    observers_->Add(&start);
    absl::Status started =
        Startup(ctx_, std::move(source), "boot", ++mount_id_);
    observers_->Remove(&start);
    ASSERT_THAT(started, IsOk());
    start_calls_ = std::move(start.calls);
    ASSERT_NO_FATAL_FAILURE(Start(/*after_startup=*/true));
  }

  int64_t StartMade(std::string_view call) const {
    return absl::c_count(start_calls_, call);
  }

  // A LOOKUP of `name` in "listed", which must find `id`, and a GETATTR of
  // it make no backing call.
  void ExpectNamedAndStattedFromTheCache(std::string_view name, InodeId id) {
    BackingCalls request;
    observers_->Add(&request);
    auto [lookup, entry] = Lookup(listed_, name);
    EXPECT_EQ(lookup.error, 0);
    EXPECT_EQ(entry.nodeid, static_cast<uint64_t>(id));
    EXPECT_EQ(Getattr(id).first.error, 0);
    observers_->Remove(&request);
    EXPECT_THAT(request.calls, IsEmpty());
  }

  InodeId listed_ = 0;
  std::array<InodeId, kFiles> files_{};
  InodeId link_ = 0;
  std::vector<std::string> start_calls_;
};

constexpr std::string_view kIdMap = "uid 0 100000 1000;gid 0 100000 1000";

constexpr std::string_view kOtherIdMap = "uid 0 200000 1000;gid 0 200000 1000";

// What a start does with the owners in its cache, by what the last start
// recorded of SOURCE's mount and what this one finds.
class IdMapRestartTest : public DirCacheFSTest {
 protected:
  void SetUp() override {
    DirCacheFSTest::SetUp();
    ASSERT_THAT(MakeDirectory(Path("d")), IsOk());
    WriteFile(Path("d/f"));
    std::array<uint8_t, 1> value = {'v'};
    ASSERT_THAT(BackingSetxattr(Path("d/f"), "user.k", value, 0), IsOk());
    Start();
    ASSERT_THAT(PopulateDirectory(ctx_, kRootInode), IsOk());
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    ASSERT_THAT(PopulateDirectory(ctx_, d_), IsOk());
    ASSERT_OK_AND_ASSIGN(f_, Id("f", d_));
    ASSERT_THAT(IsDirComplete(ctx_, d_), IsOkAndHolds(true));
  }

  // All attributes and f's xattr have been read.
  absl::Status KnowAll() {
    return db_.ExecScript(
        "UPDATE inodes SET attrs_valid = 1;"
        "UPDATE xattrs SET state = 'present', value = x'76'");
  }

  // The last start, on boot "boot", recorded `mount_id` and `id_map`; dcfs has
  // read all since, and stopped.
  void LeaveCache(uint64_t mount_id,
                  absl::optional_ref<const std::string> id_map) {
    ASSERT_THAT(KnowAll(), IsOk());
    ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
    ASSERT_THAT(SetMountId(db_, mount_id), IsOk());
    ASSERT_THAT(id_map.has_value()
                    ? SetSourceIdMap(db_, IdMapRecord(*id_map, {}))
                    : ForgetSourceIdMap(db_),
                IsOk());
    ASSERT_THAT(SetCleanShutdown(db_, true), IsOk());
  }

  // Whether f's attributes and xattrs are known: both, or neither.
  bool KnowsOwner(Context &ctx) const {
    absl::StatusOr<CachedAttr> attr = GetAttr(ctx, f_);
    EXPECT_THAT(attr, IsOk());
    auto names = ListXattrs(ctx, f_);
    EXPECT_THAT(names, IsOk());
    if (!attr.ok() || !names.ok()) return false;
    EXPECT_EQ(attr->valid, names->has_value());
    return attr->valid;
  }

  InodeId d_ = 0;
  InodeId f_ = 0;
};

TEST_F(IdMapRestartTest, OwnersAreKeptWhereTheMappingIsKnownToBeTheSame) {
  struct Case {
    std::string_view what;
    std::optional<std::string> last;
    SourceIdMap now;
    bool same_mount = false;
    std::string_view boot = "boot";
    // The settings now. The last start had the default.
    OverflowIds shown = {};
    bool kept = false;
  };
  constexpr OverflowIds kOtherUid = {.uid = 4000};  // chosen
  constexpr OverflowIds kOtherGid = {.gid = 4001};  // chosen
  std::string map(kIdMap);
  std::string other(kOtherIdMap);
  std::string hidden(kIdMapNotShown);
  std::array cases = {
      Case{.what = "plain again", .last = "", .now = "", .kept = true},
      Case{.what = "the same maps", .last = map, .now = map, .kept = true},
      Case{.what = "mapped now", .last = "", .now = map},
      Case{.what = "plain now", .last = map, .now = ""},
      Case{.what = "other maps", .last = map, .now = other},
      Case{.what = "other maps, whatever mount was recorded",
           .last = map,
           .now = other,
           .same_mount = true},
      Case{.what = "a cache of v0.3.0, on another mount",
           .last = std::nullopt,
           .now = ""},
      Case{.what = "a cache of v0.3.0, on the same mount",
           .last = std::nullopt,
           .now = "",
           .same_mount = true},
      Case{.what = "plain, other ids shown for none",
           .last = "",
           .now = "",
           .shown = kOtherUid,
           .kept = true},
      Case{.what = "the same maps, another owner shown for none",
           .last = map,
           .now = map,
           .shown = kOtherUid},
      Case{.what = "the same maps, another group shown for none",
           .last = map,
           .now = map,
           .shown = kOtherGid},
      Case{.what = "maps not shown, another owner shown for none",
           .last = hidden,
           .now = hidden,
           .same_mount = true,
           .shown = kOtherUid},
      Case{.what = "maps not shown, on another mount",
           .last = hidden,
           .now = hidden},
      Case{.what = "maps not shown, on the same mount",
           .last = hidden,
           .now = hidden,
           .same_mount = true,
           .kept = true},
      Case{.what = "maps not shown, the same mount id on another boot",
           .last = hidden,
           .now = hidden,
           .same_mount = true,
           .boot = "another"},
      Case{.what = "maps shown no more", .last = map, .now = hidden},
      Case{.what = "maps shown now", .last = hidden, .now = map}};
  for (const Case &c : cases) {
    SCOPED_TRACE(c.what);
    ASSERT_NO_FATAL_FAILURE(
        LeaveCache(c.same_mount ? mount_id_ : mount_id_ + 1, c.last));
    id_map_ = c.now;
    ctx_.overflow_ids = c.shown;
    ASSERT_THAT(Restart(c.boot,
                        [&](Context &ctx) {
                          EXPECT_EQ(KnowsOwner(ctx), c.kept);
                          EXPECT_THAT(IsDirComplete(ctx, d_),
                                      IsOkAndHolds(true));
                        }),
                IsOk());
    EXPECT_THAT(GetSourceIdMap(db_), IsOkAndHolds(IdMapRecord(c.now, c.shown)));
  }
}

// What the mapping does not change stays: that an object is outside every name
// of mountpoints=, the access time that dcfs alone has, and the marks of
// what a power loss may undo.
TEST_F(IdMapRestartTest, ForgottenOwnersTakeNothingElseAlong) {
  constexpr int64_t kStamped = 4'000'000'000;  // chosen: later than now
  InodeId ids[] = {f_};
  ASSERT_THAT(MarkDirty(ctx_, ids), IsOk());
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET atime_s = ", kStamped)),
              IsOk());
  ASSERT_NO_FATAL_FAILURE(LeaveCache(mount_id_, std::string(kIdMap)));
  id_map_ = std::string(kOtherIdMap);
  ASSERT_THAT(
      Restart("boot",
              [&](Context &ctx) {
                ASSERT_OK_AND_ASSIGN(CachedAttr d, GetAttr(ctx, d_));
                EXPECT_EQ(d.valid, false);
                ASSERT_NE(d.times, std::nullopt);
                EXPECT_EQ(absl::ToUnixSeconds(d.times->atime), kStamped);
                EXPECT_THAT(KnownOutside(ctx, d_), IsOkAndHolds(true));
                EXPECT_THAT(KnownOutside(ctx, f_), IsOkAndHolds(true));
                EXPECT_THAT(HasMutationMark(ctx, f_), IsOkAndHolds(true));
              }),
      IsOk());
}

// A start that cannot read which mapping the owners are of is refused.
TEST_F(IdMapRestartTest, AMappingThatCannotBeReadRefusesTheStart) {
  ASSERT_NO_FATAL_FAILURE(LeaveCache(mount_id_, std::string()));
  ASSERT_THAT(db_.Exec("ALTER TABLE cache_state "
                       "RENAME COLUMN source_id_map TO taken"),
              IsOk());
  EXPECT_THAT(Restart("boot"), Not(IsOk()));
  ASSERT_THAT(db_.Exec("ALTER TABLE cache_state "
                       "RENAME COLUMN taken TO source_id_map"),
              IsOk());
  EXPECT_THAT(Restart("boot"), IsOk());
}

// A start that forgot the owners and ended before it recorded its own mount may
// have read some again: over the last run's mount and mapping they are wrong.
TEST_F(IdMapRestartTest, AStartCutShortLeavesNoOwnerToTrust) {
  for (bool shown : {true, false}) {
    SCOPED_TRACE(shown);
    std::string last(kIdMapNotShown);
    std::string cut_short(kIdMapNotShown);
    if (shown) {
      last = std::string(kIdMap);
      cut_short = std::string(kOtherIdMap);
    }
    ASSERT_NO_FATAL_FAILURE(LeaveCache(mount_id_, last));
    ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_boot BEFORE UPDATE OF "
                         "boot_id ON cache_state BEGIN SELECT RAISE(FAIL, "
                         "'refused'); END"),
                IsOk());
    ++mount_id_;
    id_map_ = cut_short;
    EXPECT_THAT(Restart("boot"), Not(IsOk()));
    ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_boot"), IsOk());
    ASSERT_THAT(KnowAll(), IsOk());
    --mount_id_;
    id_map_ = last;
    ASSERT_THAT(
        Restart("boot",
                [&](Context &ctx) { EXPECT_EQ(KnowsOwner(ctx), false); }),
        IsOk());
  }
}

// A modified file in a directory whose listing the recovery kept: only the
// file's own name is unknown, so only it is probed, and the directory is not
// listed.
TEST_F(RereadTest, AModifiedFileCostsItsOwnProbe) {
  MarkMutated(files_[0]);
  StartAgainOverAnotherInstance();
  EXPECT_EQ(StartMade("ProbeChild"), 1);
  EXPECT_EQ(StartMade("getdents64"), 0);
  EXPECT_THAT(IsDirComplete(ctx_, listed_), IsOkAndHolds(true));
  ExpectNamedAndStattedFromTheCache("f0", files_[0]);
}

// A name that was unknown before the recovery is nobody's loss: an interrupted
// listing leaves tens of thousands so (F3068), and a start that probed them
// would read a disk for names that nobody asks for. The recovery's own is
// probed alone.
TEST_F(RereadTest, ANameUnknownBeforeTheRecoveryIsLeftUnknown) {
  std::vector<std::string> before = {"f1", "f2", "f3"};
  ASSERT_THAT(MarkUnknown(ctx_, listed_, before), IsOk());
  MarkMutated(files_[0]);
  StartAgainOverAnotherInstance();
  EXPECT_EQ(StartMade("ProbeChild"), 1);
  for (const std::string &name : before) {
    EXPECT_THAT(CachedLookup(ctx_, listed_, name),
                IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
  }
  ExpectNamedAndStattedFromTheCache("f0", files_[0]);
}

// The names of a directory that a recovery lost are recorded in one commit: a
// commit for each writes some ten pages to the cache's log, and a run that
// ended without a sync can have written to thousands of files.
TEST_F(RereadTest, TheLostNamesOfADirectoryTakeOneCommit) {
  auto commits_of_a_start = [&] {
    int commits = 0;
    sqlite3_commit_hook(
        HarnessDb(),
        [](void *absl_nonnull count) {
          ++*static_cast<int *>(count);
          return 0;
        },
        &commits);
    StartAgainOverAnotherInstance();
    sqlite3_commit_hook(HarnessDb(), nullptr, nullptr);
    return commits;
  };
  MarkMutated(files_[0]);
  int for_one = commits_of_a_start();
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  for (InodeId id : files_) MarkMutated(id);
  EXPECT_EQ(commits_of_a_start(), for_one);
  EXPECT_EQ(StartMade("ProbeChild"), kFiles);
  for (size_t i = 0; i < kFiles; ++i) {
    ExpectNamedAndStattedFromTheCache(absl::StrCat("f", i), files_[i]);
  }
}

// A damaged row of a directory, which does not say whether its listing is
// complete, keeps back neither the start nor the names that the recovery lost.
TEST_F(RereadTest, ADamagedDirectoryKeepsNoLostNameBack) {
  MarkMutated(files_[0]);
  ASSERT_THAT(db_.Exec(absl::StrCat(
                  "UPDATE directories SET children_complete = 2 WHERE inode = ",
                  listed_)),
              IsOk());
  checker_->RecordViolations(true);  // The damaged row is its finding.
  StartAgainOverAnotherInstance();
  EXPECT_THAT(IsDirComplete(ctx_, listed_), Not(IsOk()));
  EXPECT_THAT(CachedLookup(ctx_, listed_, "f0"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
  ASSERT_THAT(MarkDirComplete(ctx_, listed_, false), IsOk());
}

// Makes the second name that a start resolves unreadable.
class FailTheSecondNameOfAStart : public ProtocolEvents {
 public:
  void ListResolves(Context & /*ctx*/, Ino /*dir*/,
                    std::string_view name) override {
    if (++names_ != 2) return;
    StatxFailure() = EIO;
    failed = name;
  }
  void ListChecked(Context & /*ctx*/, Ino /*dir*/, bool /*complete*/) override {
    StatxFailure() = 0;
  }
  std::string failed;

 private:
  int names_ = 0;
};

// A lost name that cannot be read keeps none of the others back: it alone stays
// unknown, with one line in the log.
TEST_F(RereadTest, ALostNameThatCannotBeReadKeepsNoOtherBack) {
  for (InodeId id : files_) MarkMutated(id);
  FailTheSecondNameOfAStart fail;
  observers_->Add(&fail);
  AllLogCapture log;
  StartAgainOverAnotherInstance();
  observers_->Remove(&fail);
  ASSERT_THAT(fail.failed, Not(IsEmpty()));
  EXPECT_EQ(StartMade("ProbeChild"), kFiles);
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning,
                      absl::StrCat("could not re-read the name ", fail.failed)),
            1);
  for (size_t i = 0; i < kFiles; ++i) {
    std::string name = absl::StrCat("f", i);
    EXPECT_THAT(CachedLookup(ctx_, listed_, name),
                IsOkAndHolds(IsLookup(name == fail.failed
                                          ? LookupResult::Kind::kUnknown
                                          : LookupResult::Kind::kFound)))
        << name;
  }
}

// Nor does a directory that cannot be opened: its names stay unknown, and the
// start goes on.
TEST_F(RereadTest, LostNamesOfAnUnreadableDirectoryStayUnknown) {
  WriteFile(Path("other"));
  ASSERT_THAT(PopulateDirectory(ctx_, kRootInode), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId other, Id("other"));
  MarkMutated(files_[0]);
  MarkMutated(files_[1]);
  MarkMutated(other);
  ASSERT_THAT(BackingRenameat2(DirFd::Cwd(), Path("listed"), DirFd::Cwd(),
                               Path("moved"), 0),
              IsOk());
  for (size_t i = 0; i < kFiles; ++i) {
    ASSERT_THAT(
        BackingUnlinkat(DirFd::Cwd(), Path(absl::StrCat("moved/f", i)), 0),
        IsOk());
  }
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("moved/link"), 0), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("moved"), AT_REMOVEDIR),
              IsOk());
  AllLogCapture log;
  StartAgainOverAnotherInstance();
  EXPECT_EQ(
      log.Count(absl::LogSeverity::kWarning, "could not re-read the names"), 1);
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "other"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
}

// The kernel asks dcfs at each read of a symlink, and at each walk through one
// (SymlinkRereads::kDcfs). Where no access time is due, a target that an
// earlier run cached is answered without a call that could wake the disk.
TEST_F(RereadTest, AReadlinkWithNoTimeDueAsksTheBackingNothing) {
  auto readlink = [&] {
    Reply reply = Send(FUSE_READLINK, static_cast<uint64_t>(link_), "");
    EXPECT_EQ(reply.error, 0);
    EXPECT_EQ(reply.payload, "f0");
  };
  // Later than the symlink's change time, so that this read moves the access
  // time past it, and none is due after.
  ASSERT_THAT(WaitOutEveryStamp(), IsOk());
  readlink();
  StartAgainOverAnotherInstance();
  ASSERT_EQ(ctx_.atime, AtimePolicy::kRelative);
  BackingCalls request;
  observers_->Add(&request);
  readlink();
  readlink();
  observers_->Remove(&request);
  EXPECT_THAT(request.calls, IsEmpty());
}

// The probe of a name fills the object's attributes, xattrs and target too:
// it is not read a second time by its handle, whichever of it and its
// directory has the smaller inode id (here the object, moved into a newer
// directory). The opens are the probe of the recovered row
// (ProbeRecoveredRows) and the directory's own.
TEST_F(RereadTest, AnObjectReadByItsNameIsNotReadByItsHandleToo) {
  auto [mkdir, later] = Mkdir(kRootInode, "later");
  ASSERT_EQ(mkdir.error, 0);
  ASSERT_LT(link_, later);
  ASSERT_EQ(Rename(listed_, "link", later, "link").error, 0);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(Dirty(), IsEmpty());
  MarkMutated(link_);
  StartAgainOverAnotherInstance();
  EXPECT_EQ(StartMade("open_by_handle_at"), 2);
  EXPECT_THAT(CachedReadlink(ctx_, link_), IsOkAndHolds("f0"));
  EXPECT_THAT(ListXattrs(ctx_, link_), IsOkAndHolds(Optional(IsEmpty())));
  listed_ = later;
  ExpectNamedAndStattedFromTheCache("link", link_);
}

// A mutated directory is listed again only if its listing was complete. Of one
// that was never listed the names that the cache had are read again, each
// alone.
TEST_F(RereadTest, OnlyADirectoryThatWasListedIsListedAgain) {
  MarkMutated(listed_);
  StartAgainOverAnotherInstance();
  EXPECT_EQ(StartMade("getdents64"), 2) << "the entries, then the end";
  EXPECT_EQ(StartMade("ProbeChild"), kFiles + 2)
      << "\"listed\" in the root, and all it holds";
  ExpectNamedAndStattedFromTheCache("f0", files_[0]);

  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, listed_, false), IsOk());
  MarkMutated(listed_);
  StartAgainOverAnotherInstance();
  EXPECT_EQ(StartMade("getdents64"), 0);
  EXPECT_EQ(StartMade("ProbeChild"), kFiles + 2)
      << "\"listed\" in the root, and all that was known in it";
  ExpectNamedAndStattedFromTheCache("f0", files_[0]);
  EXPECT_THAT(IsDirComplete(ctx_, listed_), IsOkAndHolds(false));
  EXPECT_THAT(GetAttr(ctx_, listed_),
              IsOkAndHolds(Field(&CachedAttr::valid, true)));
}

// A modified file whose directory was not listed: its name is read again, which
// reads the file's own attributes too, and no other.
TEST_F(RereadTest, AFileInAnUnlistedDirectoryIsReadByItsName) {
  ASSERT_THAT(MarkDirComplete(ctx_, listed_, false), IsOk());
  MarkMutated(files_[0]);
  StartAgainOverAnotherInstance();
  EXPECT_EQ(StartMade("ProbeChild"), 1);
  EXPECT_EQ(StartMade("getdents64"), 0);
  ExpectNamedAndStattedFromTheCache("f0", files_[0]);
  EXPECT_THAT(GetAttr(ctx_, files_[0]),
              IsOkAndHolds(Field(&CachedAttr::valid, true)));
  EXPECT_THAT(ListXattrs(ctx_, files_[0]), IsOkAndHolds(Optional(IsEmpty())));
}

// A directory that the start finds gone has no name to read again.
TEST_F(RereadTest, NoNameOfADirectoryThatIsGoneIsRead) {
  ASSERT_THAT(MarkDirComplete(ctx_, listed_, false), IsOk());
  MarkMutated(listed_);
  MarkMutated(files_[0]);
  // Its handle opens it as long as another program has it open.
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       BackingOpenat(DirFd::Cwd(), Path("listed"),
                                     O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  RemoveAll(Path("listed"));
  AllLogCapture capture;
  StartAgainOverAnotherInstance();
  EXPECT_THAT(GetAttr(ctx_, listed_).status(),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning, "could not re-read"), 0)
      << capture.Dump();
}

// A user's own listing does not read a target the cache holds either.
TEST_F(RereadTest, AUsersListingLeavesAHeldTargetsAccessTime) {
  SetTimes(Path("listed/link"), kOldAtimeAgo, kOldMtimeAgo);
  absl::Time before = BackingAtime(Path("listed/link"));
  ASSERT_THAT(MarkDirComplete(ctx_, listed_, false), IsOk());
  ASSERT_THAT(List(listed_, false), IsOkAndHolds(Contains("link")));
  EXPECT_EQ(BackingAtime(Path("listed/link")), before);
}

// Rows that stand for an access time alone (a file only read): the recovery
// forgets their attributes, so the start reads those again, and nothing
// else.
TEST_F(RereadTest, AnAccessTimesRowCostsAStatx) {
  ASSERT_THAT(MarkAtimeDirty(ctx_, files_[0]), IsOk());
  ASSERT_THAT(MarkAtimeDirty(ctx_, files_[1]), IsOk());
  StartAgainOverAnotherInstance();
  EXPECT_EQ(StartMade("open_by_handle_at"), 2);
  EXPECT_EQ(StartMade("ProbeChild"), 0);
  EXPECT_EQ(StartMade("getdents64"), 0);
  EXPECT_EQ(StartMade("XattrsOf"), 0);
  ExpectNamedAndStattedFromTheCache("f0", files_[0]);
  ExpectNamedAndStattedFromTheCache("f1", files_[1]);
}

// The inodes that a start reads by handle, in its order.
class ReadsByHandle : public ProtocolEvents {
 public:
  void LifetimeChanged(Context &, Ino id, LifetimeStep step, uint64_t,
                       LifetimeFn) override {
    if (step == LifetimeStep::kProbed) probed.push_back(id);
  }
  void RefreshBegin(Context &, Ino id) override { refreshed.push_back(id); }
  std::vector<Ino> probed;
  std::vector<Ino> refreshed;
};

// A start reads what it recovers in the order of the backing's inode numbers,
// which on a disk is mostly that of the inodes: in the order of the cache's
// ids, which are given as the names are found where the numbers do not make
// them, as here, it would seek for each. The
// ids of these files go against their inode numbers. Each has a directory of
// its own, as a look-up lists the directory.
TEST_F(RereadTest, AStartReadsInTheOrderOfTheInodeNumbers) {
  ctx_.filesystem.handle_format = std::nullopt;
  constexpr size_t kOfAKind = 3;
  std::vector<std::pair<uint64_t, std::string>> made;
  for (size_t i = 0; i < 2 * kOfAKind; ++i) {
    std::string dir = absl::StrCat("dir", i);
    ASSERT_THAT(MakeDirectory(Path(dir)), IsOk());
    std::string file = absl::StrCat(dir, "/f");
    WriteFile(Path(file));
    made.emplace_back(InoOf(Path(file)), dir);
  }
  ASSERT_THAT(MarkDirComplete(ctx_, kRootInode, false), IsOk());
  absl::c_sort(made, std::greater<>());
  std::vector<InodeId> mutated;
  std::vector<InodeId> accessed;
  for (const auto &[ino, dir] : made) {
    ASSERT_OK_AND_ASSIGN(InodeId parent, Id(dir));
    ASSERT_OK_AND_ASSIGN(InodeId id, Id("f", parent));
    (mutated.size() < kOfAKind ? mutated : accessed).push_back(id);
  }
  ASSERT_TRUE(absl::c_is_sorted(mutated));
  ASSERT_TRUE(absl::c_is_sorted(accessed));
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(Dirty(), IsEmpty());
  for (InodeId id : mutated) MarkMutated(id);
  for (InodeId id : accessed) {
    ASSERT_THAT(MarkAtimeDirty(ctx_, id), IsOk());
  }
  absl::c_reverse(mutated);
  absl::c_reverse(accessed);

  ReadsByHandle reads;
  observers_->Add(&reads);
  StartAgainOverAnotherInstance();
  observers_->Remove(&reads);
  EXPECT_THAT(reads.probed, ElementsAreArray(mutated));
  // (The others were read again by their names.)
  std::erase_if(reads.refreshed, [&](Ino id) {
    return absl::c_linear_search(reads.probed, id);
  });
  EXPECT_THAT(reads.refreshed, ElementsAreArray(accessed));
}

// Rows of both kinds.
TEST_F(RereadTest, AnAccessTimesRowBesideAMutationsIsReadToo) {
  ASSERT_THAT(MarkAtimeDirty(ctx_, files_[0]), IsOk());
  MarkMutated(files_[1]);
  StartAgainOverAnotherInstance();
  EXPECT_EQ(StartMade("ProbeChild"), 1);
  EXPECT_EQ(StartMade("getdents64"), 0);
  ExpectNamedAndStattedFromTheCache("f0", files_[0]);
  ExpectNamedAndStattedFromTheCache("f1", files_[1]);
}

// A crash of the daemon alone in a run that changed nothing, over rows
// carried from an orderly stop: the start carries them again, forgets and
// probes nothing, and makes no backing call that a start does not always
// make (the ratchet's start-recovery-carried window; formal/dcfs_steps.tla,
// CarriedAcross).
TEST_F(StopStartTest, ACrashOfARunThatWroteNothingRecoversNothing) {
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ASSERT_THAT(StartRun(ctx_, "boot", kMountId), IsOk());
  std::vector<InodeId> carried = Dirty();
  ASSERT_THAT(carried, Contains(kRootInode));
  // The daemon dies (no FinishRun).
  BackingCalls start;
  observers_->Add(&start);
  ASSERT_THAT(Restart("boot"), IsOk());
  observers_->Remove(&start);
  EXPECT_THAT(start.calls, Not(Contains("getdents64")));
  EXPECT_THAT(start.calls, Not(Contains("open_by_handle_at")));
  EXPECT_TRUE(NewIsKnown());
  EXPECT_THAT(Dirty(), testing::UnorderedElementsAreArray(carried));
}

// The same crash after the run marked one of the carried objects again
// (known_bugs/carry_touched_row): that row is recovered, the others are not.
TEST_F(StopStartTest, ACrashRecoversTheCarriedRowsItsRunTouched) {
  InodeId made[] = {new_};
  ASSERT_THAT(MarkDirty(ctx_, made), IsOk());
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ASSERT_THAT(StartRun(ctx_, "boot", kMountId), IsOk());
  ASSERT_THAT(Dirty(), testing::IsSupersetOf({kRootInode, new_}));
  ASSERT_OK_AND_ASSIGN(Mutation mutation, BeginAttrChange(ctx_, new_));
  mutation.End();
  // The daemon dies.
  EXPECT_THAT(StartRun(ctx_, "boot", kMountId), Recovers(ElementsAre(new_)));
  EXPECT_THAT(GetAttr(ctx_, new_),
              IsOkAndHolds(Field(&CachedAttr::valid, false)));
  EXPECT_THAT(GetAttr(ctx_, kRootInode),
              IsOkAndHolds(Field(&CachedAttr::valid, true)));
}

// The rows of a run that crashed are not carried, however many starts
// follow it (known_bugs/crash_rows_carried): a crash during a recovery
// leaves them to the next start.
TEST_F(StopStartTest, ACrashedRunsRowsAreRecoveredByEveryStart) {
  constexpr int kCrashes = 3;
  for (int crash = 0; crash < kCrashes; ++crash) {
    EXPECT_THAT(StartRun(ctx_, "boot", kMountId),
                Recovers(Contains(kRootInode)))
        << "crash " << crash;
  }
  // An orderly stop carries them.
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  EXPECT_THAT(StartRun(ctx_, "boot", kMountId), Recovers(IsEmpty()));
  EXPECT_THAT(StartRun(ctx_, "boot", kMountId), Recovers(IsEmpty()));
}

// Where the start may trust no row, it carries none, and neither does a
// start after it: another boot (the machine lost power), another instance of
// the backing, and a dead connection of an earlier run.
TEST_F(StopStartTest, ACrashOnAnotherBootOrInstanceCarriesNothing) {
  struct Start {
    std::string_view boot;
    uint64_t mount;
    bool dead_connection;
  };
  for (Start other :
       {Start{.boot = "boot2", .mount = kMountId, .dead_connection = false},
        Start{.boot = "boot", .mount = kMountId + 1, .dead_connection = false},
        Start{.boot = "boot", .mount = kMountId, .dead_connection = true}}) {
    SCOPED_TRACE(
        absl::StrCat(other.boot, " ", other.mount, " ", other.dead_connection));
    ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
    ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
    ASSERT_THAT(FinishRun(ctx_), IsOk());
    ASSERT_THAT(StartRun(ctx_, "boot", kMountId), Recovers(IsEmpty()));
    EXPECT_THAT(StartRun(ctx_, other.boot, other.mount, other.dead_connection),
                Recovers(Contains(kRootInode)));
    EXPECT_THAT(StartRun(ctx_, other.boot, other.mount),
                Recovers(Contains(kRootInode)));
  }
}

// A dead connection of this cache alive at the start: the start recovers
// (what the dead mount may still change is not told row by row).
TEST_F(StopStartTest, ALiveDeadConnectionRecoversTheCarriedRows) {
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  EXPECT_THAT(StartRun(ctx_, "boot", kMountId,
                       /*dead_connection_lives=*/true),
              Recovers(Contains(kRootInode)));
  EXPECT_FALSE(NewIsKnown());
}

// Such a start counts the dirty rows once more, when it knows which files it
// keeps (RecountDirty); if the cache cannot be read then, it fails. The clock,
// which the first count asks as its last step, takes the table away.
TEST_F(StopStartTest, AStartThatCannotCountItsRowsAgainFails) {
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  auto now = std::exchange(ctx_.now, [&db = db_] {
    EXPECT_THAT(db.Exec("ALTER TABLE dirty RENAME TO taken"), IsOk());
    return absl::UnixEpoch();
  });
  EXPECT_THAT(StartRun(ctx_, "boot", kMountId,
                       /*dead_connection_lives=*/true),
              StatusIs(::testing::_, HasSubstr("no such table")));
  ctx_.now = std::move(now);
  ASSERT_THAT(db_.Exec("ALTER TABLE taken RENAME TO dirty"), IsOk());
}

// Stops and starts on one boot and instance carry the rows a run dirtied
// and add none: the set stays what the last run left until a sync point
// clears it.
TEST_F(StopStartTest, StopsAndStartsKeepTheDirtySetAsItWas) {
  constexpr int kCycles = 5;
  std::vector<InodeId> dirtied = Dirty();
  for (int i = 0; i < kCycles; ++i) {
    ASSERT_THAT(FinishRun(ctx_), IsOk());
    ASSERT_THAT(StartRun(ctx_, "boot", kMountId), IsOk());
    EXPECT_THAT(Dirty(), testing::UnorderedElementsAreArray(dirtied))
        << "cycle " << i;
  }
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  EXPECT_THAT(Dirty(), testing::IsEmpty());
  EXPECT_TRUE(NewIsKnown());
}

// F3121. A disk error may have made it read-only on this boot, after an earlier
// run's changes: its syncfs and fsync then write nothing and say OK, so the
// rows of those changes stay, for the start after a power loss. A program's
// sync is answered as the source answers it.
TEST_F(StopStartTest, AReadOnlySourcesSyncKeepsTheRowsOfTheRunBefore) {
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  StatvfsReadOnly() = true;
  auto sync = [this](Context &ctx) {
    ASSERT_TRUE(ctx.source_read_only_at_start);
    EXPECT_THAT(GetErrnoFromStatus(SyncDirty(ctx)), IsOkAndHolds(EROFS));
    EXPECT_THAT(Dirty(), Contains(kRootInode));
    EXPECT_THAT(SyncBacking(ctx), IsOk());
    EXPECT_THAT(Dirty(), Contains(kRootInode));
  };
  EXPECT_THAT(Restart("boot", sync), IsOk());
  StatvfsReadOnly() = false;
}

// Row F3014: a file a program reaches only through a shared writable mapping
// after its last writable release keeps a held_inodes row of the written
// kind from the writable open to the kernel's last FORGET, through every
// sync point, so a start that finds the dead connection alive keeps it
// (formal/dcfs_atime.tla, "Writable mappings"; known_bugs/
// mapping_only_unmarked). The harness's file stands for the mapped one.
TEST_F(DeadConnectionTest, AWrittenFileStaysHeldUntilItsLastForget) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_THAT(HeldWritten(f), IsOkAndHolds(Optional(true)));
  // The mapping's open of the backing file.
  ASSERT_OK_AND_ASSIGN(FileDescriptor mapping,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDWR));
  ASSERT_OK_AND_ASSIGN(DeadConnection conn, MakeConnection(kConnection));
  StopAndStart("boot", {conn});
  EXPECT_EQ(ctx_.dead_held.size(), 1u);
  EXPECT_TRUE(ctx_.dead_held.contains(f));
}

// ... and the kernel's last FORGET ends the hold, in the transaction of its
// reconciliation's record.
TEST_F(DeadConnectionTest, TheLastForgetEndsAWrittenHold) {
  MakeOldFile();
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(HeldWritten(f), IsOkAndHolds(Optional(true)));
  Forget(f, 1);
  EXPECT_THAT(HeldWritten(f), IsOkAndHolds(std::nullopt));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_TRUE(attr.valid);
}

// ... and is a guard event: a sync point or a fill that began before it
// (before a mapping's last store) may not clear or record what it read
// (formal/dcfs_atime.tla, FForget; known_bugs/forget_not_a_guard_event).
TEST_F(DeadConnectionTest, TheLastForgetOfAWrittenFileIsAGuardEvent) {
  MakeOldFile();
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  FillSnapshot before = BeginFill(ctx_);
  Forget(f, 1);
  EXPECT_FALSE(CanFill(ctx_, before, f));
}

// ... and when a sync point cleared the row since the last writable release
// and the file had a capability then, the FORGET's record comes with an
// unseen store's mark, though the file reads as that release read it: on a
// coarse clock a punch through a mapping in the same tick moves nothing the
// statx has yet removes the capability (formal/dcfs_atime.tla, FForget;
// known_bugs/forget_trusts_store_fields).
TEST_F(DeadConnectionTest, TheLastForgetOfAClearedRowMarksAnUnseenStore) {
  MakeOldFile();
  ASSERT_THAT(
      BackingSetxattr(Path("f"), "security.capability", kFileCapability, 0),
      IsOk());
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  Forget(f, 1);
  EXPECT_THAT(Dirty(), Contains(f));
  EXPECT_THAT(HasMutationMark(ctx_, f), IsOkAndHolds(false));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_TRUE(attr.valid);
}

// A file that has no capability and reads at its last FORGET as at its last
// writable release is as the sync point between them left it on the disk: no
// mark, so that no start after a reboot or a remount reads it (russ,
// 2026-12-22: "we should be optimizing on minimizing spinups"). One that a
// mapping changed since gets one, alone or in the same batch: a store, or a
// punch, which a change of the set-id bits alone shows here.
TEST_F(DeadConnectionTest, TheLastForgetOfAnUnchangedFileMarksNothing) {
  MakeOldFile();
  MakeOldFileAt(Path("stored"));
  MakeOldFileAt(Path("punched"));
  constexpr mode_t kSetuidMode = 04755;
  constexpr mode_t kPlainMode = 0755;
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("punched"), kSetuidMode, 0),
              IsOk());
  Start();
  std::vector<InodeId> ids;
  for (std::string_view name : {"f", "stored", "punched"}) {
    auto [lookup, entry] = Lookup(kRootInode, name);
    ASSERT_EQ(lookup.error, 0);
    InodeId id = static_cast<InodeId>(entry.nodeid);
    ids.push_back(id);
    OpenAndRelease(id, O_WRONLY);
  }
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(Dirty(), IsEmpty());
  AppendToFile(Path("stored"), "stored");
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("punched"), kPlainMode, 0),
              IsOk());
  WarningCapture capture;
  BatchForget({{ids[0], 1}, {ids[1], 1}, {ids[2], 1}});
  EXPECT_THAT(capture.lines, testing::IsEmpty())
      << absl::StrJoin(capture.lines, "\n");
  EXPECT_THAT(DirtyReason(ids[0]), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(DirtyReason(ids[1]),
              IsOkAndHolds(Optional(std::string("store"))));
  EXPECT_THAT(DirtyReason(ids[2]),
              IsOkAndHolds(Optional(std::string("store"))));
  for (InodeId id : ids) {
    EXPECT_THAT(GetAttr(ctx_, id),
                IsOkAndHolds(Field(&CachedAttr::valid, true)));
    EXPECT_THAT(HeldWritten(id), IsOkAndHolds(std::nullopt));
  }
}

// Nor does one that dcfs itself changed since its last close: rsync, dpkg and
// most editors write a temporary file, close it, set its mode and times and
// rename it, which moves the ctime. Each mutation's phase 3 reads the file,
// and the FORGET compares with that (formal/dcfs_atime.tla, NotedAgain). A
// store with no request after the mutation still gets a mark. A later last
// release that cannot read the file notes nothing: what was read before it
// stands.
TEST_F(DeadConnectionTest, TheLastForgetOfAFileDcfsChangedMarksNothing) {
  struct Case {
    std::string name;
    absl::FunctionRef<int(InodeId, std::string_view)> change;
    uint64_t lookups = 1;
  };
  auto rename = [&](InodeId, std::string_view name) {
    return Rename(kRootInode, name, kRootInode, absl::StrCat(name, "_to"))
        .error;
  };
  constexpr mode_t kOwnerReadsWrites = 0600;
  auto chmod = [&](InodeId id, std::string_view) {
    return Chmod(id, kOwnerReadsWrites).error;
  };
  auto setxattr = [&](InodeId id, std::string_view) {
    return Setxattr(id, "user.k", "v").error;
  };
  auto link = [&](InodeId id, std::string_view name) {
    return LinkEntry(id, kRootInode, absl::StrCat(name, "_link")).first.error;
  };
  auto reopen_unread = [&](InodeId id, std::string_view) {
    auto [open, fh] = Open(id, O_RDONLY);
    if (open.error != 0) return open.error;
    StatxFailure() = EIO;
    int error = Release(id, fh).error;
    EXPECT_EQ(StatxFailure(), 0) << "the release read nothing";
    return error;
  };
  std::array cases = {Case{.name = "renamed", .change = rename},
                      Case{.name = "chmoded", .change = chmod},
                      Case{.name = "xattred", .change = setxattr},
                      Case{.name = "linked", .change = link, .lookups = 2},
                      Case{.name = "unread", .change = reopen_unread},
                      Case{.name = "stored", .change = rename}};
  for (const Case &c : cases) MakeOldFileAt(Path(c.name));
  Start();
  std::vector<InodeId> ids;
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    auto [lookup, entry] = Lookup(kRootInode, c.name);
    ASSERT_EQ(lookup.error, 0);
    ids.push_back(static_cast<InodeId>(entry.nodeid));
    OpenAndRelease(ids.back(), O_WRONLY);
    ASSERT_EQ(c.change(ids.back(), c.name), 0);
  }
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(Dirty(), IsEmpty());
  AppendToFile(Path("stored_to"), "stored with no request");
  for (size_t i = 0; i < ids.size(); ++i) {
    SCOPED_TRACE(cases[i].name);
    Forget(ids[i], cases[i].lookups);
    EXPECT_THAT(DirtyReason(ids[i]),
                IsOkAndHolds(cases[i].name == "stored"
                                 ? std::optional<std::string>("store")
                                 : std::nullopt));
    EXPECT_THAT(GetAttr(ctx_, ids[i]),
                IsOkAndHolds(Field(&CachedAttr::valid, true)));
  }
}

// With no connection of the last run alive, the start's late close of a
// written hold reads nothing (its attributes are unknown already) and, on
// the same boot, marks the row an unseen store's: not a mutation's (no
// probe, no name forgotten), but its recovery forgets the attributes and
// security.capability (formal/dcfs_steps.tla, WrittenClose; known_bugs/
// written_close_unmarked).
TEST_F(DeadConnectionTest, AWrittenHoldsLateCloseMarksAnUnseenStore) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
  // A mapping's open of the backing file at the stop.
  ASSERT_OK_AND_ASSIGN(FileDescriptor mapping,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDWR));
  StopAndStart("boot", {});
  EXPECT_THAT(HeldWritten(f), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(Dirty(), Contains(f));
  EXPECT_THAT(HasMutationMark(ctx_, f), IsOkAndHolds(false));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
}

// A file a dead connection may hold is kept with an open's hold, never the
// crashed run's written hold: this run's written-file set is empty, so a
// stop must keep its mutation's row (formal/dcfs.tla, WrittenKindExact;
// known_bugs/dead_open_keeps_written_kind).
TEST_F(DeadConnectionTest, AKeptFileHoldsAnOpensRowNotAWrittenHold) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(HeldWritten(f), IsOkAndHolds(Optional(true)));
  ASSERT_OK_AND_ASSIGN(DeadConnection conn, MakeConnection(kConnection));
  StopAndStart("boot", {conn});
  ASSERT_EQ(ctx_.dead_held.size(), 1u);
  ASSERT_TRUE(ctx_.dead_held.contains(f));
  EXPECT_THAT(HeldWritten(f), IsOkAndHolds(Optional(false)));
}

// A kept file this run writes gets its written hold, and its last FORGET
// ends only the kind: the row stays, the dead connection's open's, for its
// late close, and nothing is recorded (formal/dcfs_atime.tla,
// FilledAtForget's `dheld`).
TEST_F(DeadConnectionTest, TheLastForgetOfAKeptWrittenFileLeavesAnOpensRow) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  ASSERT_TRUE(ctx_.dead_held.contains(f));
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  OpenAndRelease(f, O_RDWR);
  ASSERT_THAT(HeldWritten(f), IsOkAndHolds(Optional(true)));
  Forget(f, 1);
  EXPECT_THAT(HeldWritten(f), IsOkAndHolds(Optional(false)));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
}

// A kept file's last release marks its row's access time (the guard's advance
// aside, which the dead connection's late close needs: formal/dcfs_atime.tla,
// HeldFillMark's LastHold): the dirty row stands for the reads the hold
// allowed, which a sync point must not clear before the late close.
TEST_F(DeadConnectionTest, AKeptFilesLastReleaseMarksItsAccessTimeRow) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  ASSERT_TRUE(ctx_.dead_held.contains(f));
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  ASSERT_FALSE(ctx_.dirty.atime);
  OpenAndRelease(f, O_RDONLY);
  EXPECT_TRUE(ctx_.dirty.atime);
  EXPECT_THAT(Dirty(), Contains(f));
}

// What a start says of the rows it recovers after a stop that was clean:
// nothing on the same boot and instance (it trusts the rows), a WARNING that
// names the count where it cannot (another boot), and nothing again when it
// has no row to recover.
TEST_F(DeadConnectionTest, ACleanStopsRecoveredRowsAreWarnedOf) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
  {
    // Another boot, with no dirty row to recover.
    AllLogCapture log;
    StopAndStart("another boot", {});
    EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "stopped cleanly"), 0)
        << log.Dump();
    EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "could not forget"), 0)
        << log.Dump();
  }
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Chmod(f, 0600).error, 0);  // f's row is dirty.
  {
    // The same boot and instance: the rows are trusted.
    AllLogCapture log;
    StopAndStart("another boot", {});
    EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "stopped cleanly"), 0)
        << log.Dump();
  }
  {
    AllLogCapture log;
    StopAndStart("a third boot", {});
    EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "stopped cleanly, but"), 1)
        << log.Dump();
    EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "recovered 1 dirty"), 1)
        << log.Dump();
    EXPECT_EQ(log.Count(absl::LogSeverity::kWarning,
                        "the machine rebooted meanwhile; recovered"),
              1)
        << log.Dump();
  }
  {
    // The same boot over another mount of the backing filesystem.
    ASSERT_THAT(SetMountId(db_, kMountId + 1), IsOk());
    AllLogCapture log;
    StopAndStart("a third boot", {});
    EXPECT_EQ(log.Count(absl::LogSeverity::kWarning,
                        "the backing filesystem was mounted again meanwhile"),
              1)
        << log.Dump();
  }
  {
    // The same boot and instance, with a connection of the run before alive.
    ASSERT_OK_AND_ASSIGN(DeadConnection connection,
                         MakeConnection(kConnection));
    AllLogCapture log;
    StopAndStart("a third boot", {connection});
    EXPECT_EQ(log.Count(absl::LogSeverity::kWarning,
                        "a FUSE connection of an earlier run lives"),
              1)
        << log.Dump();
  }
}

// What a start re-reads once: a row whose access time a read moved while it
// was held (the accessed rows) and that is held open again at the stop is in
// both sets the start takes, and is read again once, not twice.
TEST_F(DeadConnectionTest, AStartRereadsARowItForgotOnceWhateverSetsHoldIt) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [read, read_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(read.error, 0);
  ReadBacking(Path("f"));  // The access time moves while it is held.
  ASSERT_EQ(Release(f, read_fh).error, 0);
  ASSERT_THAT(Dirty(), Contains(f));
  auto [held, held_fh] = Open(f, O_RDONLY);  // Held at the stop.
  ASSERT_EQ(held.error, 0);
  AllLogCapture log;
  StopAndStart("another boot", {});
  EXPECT_EQ(log.Count(absl::LogSeverity::kInfo,
                      "re-read what it forgot of 1 entries"),
            1)
      << log.Dump();
}

// The rows of unnamed or unlinked files a start forgets: one it cannot
// forget is a WARNING, and the start goes on.
TEST_F(DeadConnectionTest, ARowTheStartCannotForgetIsWarnedOf) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);  // Open: no release, no name.
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_delete BEFORE DELETE ON "
                       "inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  AllLogCapture log;
  StopAndStart("boot", {});
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_delete"), IsOk());
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "could not forget the rows"),
            1)
      << log.Dump();
}

// ... nor its xattrs at its last release (ReleaseRecordsXattrsTest), not
// even an absent capability: no fill records while the dead connection's
// writers may write it (CanFillXattrs; formal/dcfs_atime.tla, ReleaseCap's
// `dheld`).
TEST_F(DeadConnectionTest, AKeptFilesLastReleaseRecordsNoXattrs) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  ASSERT_TRUE(ctx_.dead_held.contains(f));
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  Calls() = XattrCalls();
  OpenAndRelease(f, O_RDWR);
  // Nor does it read them: a backing call that could record nothing.
  EXPECT_THAT(Calls().listxattr, IsEmpty());
  EXPECT_THAT(GetXattr(ctx_, f, "security.capability"),
              IsOkAndHolds(std::nullopt));
  EXPECT_THAT(ListXattrs(ctx_, f), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// A SETXATTR of a kept file records nothing of it (the dead connection's
// writers may remove it again behind dcfs: DeadMountMayWrite) and is no
// failure: nothing is logged at ERROR.
TEST_F(DeadConnectionTest, ASetxattrOfAKeptFileIsNotRecordedNorAFailure) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  ASSERT_TRUE(ctx_.dead_held.contains(f));
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  AllLogCapture log;
  EXPECT_EQ(Setxattr(f, "user.k", "v").error, 0);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError), 0) << log.Dump();
  EXPECT_THAT(GetXattr(ctx_, f, "user.k"), IsOkAndHolds(std::nullopt));
}

// The backing calls of a start up to its recovery (RunStarting to Recovered,
// which takes in the late closes).
class StartUntilRecovered final : public ProtocolEvents {
 public:
  void RunStarting(Context & /*ctx*/) override { starting_ = true; }
  void BackingCall(Context & /*ctx*/, std::string_view /*what*/,
                   absl::SourceLocation /*site*/) override {
    if (starting_) ++backing_calls;
  }
  void Recovered(Context & /*ctx*/) override { starting_ = false; }
  int backing_calls = 0;

 private:
  bool starting_ = false;
};

// After a reboot the start's late close of a written hold only ends it:
// whatever a mapping stored before the power went is on the disk or gone,
// so no unseen store's mark, and it reads nothing of the backing
// (formal/dcfs_steps.tla, WrittenCloseCode).
TEST_F(DeadConnectionTest, AWrittenHoldsLateCloseAfterARebootOnlyEndsIt) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());  // The fixture sets none.
  OpenAndRelease(f, O_RDWR);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  // A mapping's open of the backing file at the stop.
  ASSERT_OK_AND_ASSIGN(FileDescriptor mapping,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDWR));
  StartUntilRecovered start;
  observers_->Add(&start);
  StopAndStart("another boot", {});
  observers_->Remove(&start);
  EXPECT_THAT(HeldWritten(f), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(Dirty(), IsEmpty()) << "an unseen store's row";
  EXPECT_EQ(start.backing_calls, 0);
}

// The start's late close of the written holds is one transaction
// (CloseWrittenHolds): one that cannot commit (here the first file's
// unseen store's mark refused, then the second file's end of its hold)
// fails the start, undone whole: every written hold stands, no row is
// marked, and the boot id stays the last start's, so the next start
// closes them as this one would have (formal/dcfs_steps.tla,
// WrittenCloseCode).
TEST_F(DeadConnectionTest, AFailedLateCloseOfWrittenHoldsKeepsEveryOne) {
  MakeOldFile();
  MakeOldFileAt(Path("g"));
  Start();
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId g, Id("g"));
  OpenAndRelease(f, O_RDWR);
  OpenAndRelease(g, O_RDWR);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(Dirty(), IsEmpty());
  // The late closes go in inode order (ListHeld): the second's end is
  // refused after the first's mark and end.
  InodeId second = std::max(f, g);
  for (const std::string &refused :
       {std::string("BEFORE INSERT ON dirty"),
        absl::StrCat("BEFORE DELETE ON held_inodes WHEN OLD.inode = ",
                     second)}) {
    SCOPED_TRACE(refused);
    ASSERT_THAT(db_.Exec(absl::StrCat("CREATE TEMP TRIGGER refuse ", refused,
                                      " BEGIN SELECT RAISE(FAIL, 'refused'); "
                                      "END")),
                IsOk());
    EXPECT_THAT(Restart("boot"), Not(IsOk()));
    ASSERT_THAT(db_.Exec("DROP TRIGGER refuse"), IsOk());
    EXPECT_THAT(HeldWritten(f), IsOkAndHolds(Optional(true)));
    EXPECT_THAT(HeldWritten(g), IsOkAndHolds(Optional(true)));
    EXPECT_THAT(Dirty(), IsEmpty());
    EXPECT_THAT(GetBootId(db_), IsOkAndHolds(Optional(std::string("boot"))));
  }
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_THAT(HeldWritten(f), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(HeldWritten(g), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(Dirty(), UnorderedElementsAre(f, g));
}

// A start that finds a connection alive makes every hold an open's in its
// recovery's transaction (DeadOpenRow); one that cannot (here the written
// hold's update refused) fails, undone whole: the written hold stands and
// no row is marked, as the last run left them, for the next start.
TEST_F(DeadConnectionTest, AStartThatCannotMakeAWrittenHoldAnOpensFails) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  OpenAndRelease(f, O_RDWR);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(Dirty(), IsEmpty());
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_held BEFORE UPDATE ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  EXPECT_THAT(Restart(
                  "boot", [](Context &) {}, /*dead_connection_lives=*/true),
              Not(IsOk()));
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
  EXPECT_THAT(HeldWritten(f), IsOkAndHolds(Optional(true)));
  EXPECT_THAT(Dirty(), IsEmpty());
  EXPECT_THAT(GetBootId(db_), IsOkAndHolds(Optional(std::string("boot"))));
  // The next start keeps it (DeadOpenRow): an open's hold, a mutation's
  // row.
  ASSERT_THAT(Restart(
                  "boot", [](Context &) {}, /*dead_connection_lives=*/true),
              IsOk());
  EXPECT_THAT(HeldWritten(f), IsOkAndHolds(Optional(false)));
  EXPECT_THAT(HasMutationMark(ctx_, f), IsOkAndHolds(true));
}

// A file open for writing when the last run crashed, kept for its dead mount,
// whose name the recovery dropped (its directory is dirty) and whose handle
// answers ESTALE: the probe leaves its row, which says that a program may
// still write the file.
TEST_F(DeadConnectionTest, AProbeOfAKeptFileThatIsStaleKeepsItsRow) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  InodeId dirty[] = {kRootInode};
  ASSERT_THAT(MarkDirty(ctx_, dirty), IsOk());
  OpenByHandleFailures() = {ESTALE};
  ASSERT_THAT(Restart(
                  "boot", [](Context &) {}, /*dead_connection_lives=*/true),
              IsOk());
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
  EXPECT_THAT(GetAttr(ctx_, f), IsOk());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Ne(std::nullopt)));
}

// A kept file this run writes keeps its written hold when the connections
// go: no late close then (its row is this run's written hold's), and the
// kernel's last FORGET ends the hold (formal/dcfs_steps.tla, DeadGone; the
// checker's written-kind).
TEST_F(DeadConnectionTest, AKeptFileThisRunWroteKeepsItsWrittenHoldAtTheGoing) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  OpenAndRelease(f, O_RDWR);
  ASSERT_THAT(HeldWritten(f), IsOkAndHolds(Optional(true)));
  EndConnection(kConnection);
  fs_->CheckDeadConnections();
  EXPECT_TRUE(ctx_.dead_held.empty());
  EXPECT_THAT(HeldWritten(f), IsOkAndHolds(Optional(true)));
  Forget(f, 1);
  EXPECT_THAT(HeldWritten(f), IsOkAndHolds(std::nullopt));
}

// A kept file keeps its held_inodes row whatever this run's opens do
// (FileHolds::Reconcile's `wanted`; formal/dcfs_atime.tla, LastHold), a failed
// read-only CREATE of it included, which only a link put behind dcfs in the
// place of what it made reaches (an out-of-band change, unsupported but
// survived: row F3013; here the reply cannot be built, its row corrupted as the
// hold is written): the undo (GiveBackFailedOpen) ends this run's hold, and the
// row stays, an open's with no copy, which the connection's late close needs.
TEST_F(DeadConnectionTest, AFailedCreateOfAKeptFileLeavesItsRow) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  checker_->RecordViolations(true);  // The corrupt row, a finding.
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER corrupt AFTER INSERT ON "
                       "held_inodes BEGIN UPDATE inodes SET atime_ns = "
                       "2000000000 WHERE id = NEW.inode; END"),
              IsOk());
  Created c = CreateReplacedByLink("g", "f", O_RDONLY);
  ASSERT_THAT(db_.Exec("DROP TRIGGER corrupt"), IsOk());
  RepairRows();
  EXPECT_EQ(c.reply.error, -EEXIST);
  EXPECT_FALSE(fs_->HasOpenFiles(f));
  EXPECT_FALSE(ctx_.open_files->contains(f));
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EXPECT_EQ(ctx_.dead_held.size(), 1u);
  EXPECT_TRUE(ctx_.dead_held.contains(f));
  EXPECT_THAT(checker_->violations(), Not(Contains(HasSubstr("held-row"))));
}

// F3056: a file written and closed before a crash of the daemon, whose
// mutation row a sync point then cleared, is read again by the start, while
// the disk is up, for its written hold alone (AddHeld): no later request is
// the one that wakes the disk for it.
TEST_F(DeadConnectionTest, ACrashsStartRereadsAClearedWrittenFile) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  OpenAndRelease(f, O_RDWR);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  ASSERT_THAT(Restart("boot"), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_TRUE(attr.valid);
  EXPECT_THAT(HeldWritten(f), IsOkAndHolds(std::nullopt));
}

// A start that trusts the last stop distrusts a written file it left held,
// and nothing else: every other row is carried, and the start reads
// nothing (formal/dcfs_steps.tla, StopKeepsF, WrittenClose, StartTrusts).
TEST_F(DeadConnectionTest, ATrustingStartDistrustsAWrittenFileAlone) {
  MakeOldFile();
  Start();
  ASSERT_THAT(PopulateDirectory(ctx_, kRootInode), IsOk());
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
  OpenAndRelease(f, O_RDWR);
  // A mapping's open of the backing file at the stop, gone by the start (the
  // harness's DeadConnection list is empty).
  ASSERT_OK_AND_ASSIGN(FileDescriptor mapping,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDWR));
  StartUntilRecovered start;
  observers_->Add(&start);
  StopAndStart("boot", {});
  observers_->Remove(&start);
  EXPECT_EQ(start.backing_calls, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr file, GetAttr(ctx_, f));
  EXPECT_FALSE(file.valid);
  ASSERT_OK_AND_ASSIGN(CachedAttr other, GetAttr(ctx_, d));
  EXPECT_TRUE(other.valid);
  EXPECT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(true));
}

// Row F3038: a stop ends the written hold of each file that no program can
// store to any more itself, from the descriptor it holds
// (DirCacheFS::EndHoldsNothingCanStoreTo; formal/dcfs_steps.tla,
// StopEndsHold), and the next start has nothing to distrust of it. An open
// of the backing file for writing stands for a mapping through the dead
// mount, which keeps one.
class StopEndsHoldsTest : public DeadConnectionTest {
 protected:
  // A running daemon of boot "boot" over SOURCE's mount kMountId, serving
  // the files "f" and "g".
  void StartRunning() {
    MakeOldFile();
    MakeOldFileAt(Path("g"));
    ASSERT_NO_FATAL_FAILURE(Start());
    ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
    ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
    ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
    ASSERT_OK_AND_ASSIGN(f_, Id("f"));
    ASSERT_OK_AND_ASSIGN(g_, Id("g"));
  }

  // The stop's DESTROY.
  void Destroy() { ASSERT_EQ(Send(FUSE_DESTROY, 0, "").error, 0); }

  // What a mapping's store does: the backing file changes with no request.
  void StoreUnseen(std::string_view name) {
    ASSERT_THAT(WriteStringToFile(Path(name), "stored with no request"),
                IsOk());
  }

  // `id`'s row holds the backing's attributes, current.
  void ExpectKnown(InodeId id, std::string_view name) {
    ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, id));
    ASSERT_OK_AND_ASSIGN(struct stat backing,
                         BackingFstatat(DirFd::Cwd(), Path(name)));
    EXPECT_TRUE(attr.valid) << name;
    EXPECT_EQ(attr.st.st_size, backing.st_size) << name;
    EXPECT_THAT(attr.times,
                Optional(Field(&StatxTimeSet::mtime,
                               absl::TimeFromTimespec(backing.st_mtim))))
        << name;
  }

  InodeId f_ = 0;
  InodeId g_ = 0;
};

// Each file is asked about, then read by one statx, through its held
// descriptor; one transaction records them. The store that came after the
// last close is in what it records. The stop is clean, and the start after
// it reads nothing.
TEST_F(StopEndsHoldsTest, TheStopRecordsEachWrittenFile) {
  ASSERT_NO_FATAL_FAILURE(StartRunning());
  OpenAndRelease(f_, O_RDWR);
  OpenAndRelease(g_, O_RDWR);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());  // Their rows cleared.
  StoreUnseen("f");
  BackingCalls stop;
  observers_->Add(&stop);
  counter_.Reset();
  ASSERT_NO_FATAL_FAILURE(Destroy());
  EXPECT_EQ(counter_.counts().transactions, 1);
  observers_->Remove(&stop);
  EXPECT_THAT(stop.calls, ElementsAre("NoOpenFileLeft", "NoOpenFileLeft",
                                      "StatFd", "StatFd"));
  EXPECT_THAT(HeldWritten(f_), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(HeldWritten(g_), IsOkAndHolds(std::nullopt));
  // A power loss may still take the store back: an unseen store's row.
  EXPECT_THAT(DirtyReason(f_), IsOkAndHolds(Optional(std::string("store"))));

  StartUntilRecovered start;
  observers_->Add(&start);
  ASSERT_NO_FATAL_FAILURE(StopAndStart("boot", {}));
  observers_->Remove(&start);
  EXPECT_EQ(start.backing_calls, 0);
  ASSERT_NO_FATAL_FAILURE(ExpectKnown(f_, "f"));
  ASSERT_NO_FATAL_FAILURE(ExpectKnown(g_, "g"));
}

// A file something still has open for writing stays held, unread, and the
// others are recorded all the same. The stop is clean; the next start
// distrusts that file alone, once the writer has gone, and reads nothing.
TEST_F(StopEndsHoldsTest, AFileAProgramCanStillStoreToStaysHeld) {
  ASSERT_NO_FATAL_FAILURE(StartRunning());
  OpenAndRelease(f_, O_RDWR);
  OpenAndRelease(g_, O_RDWR);
  ASSERT_OK_AND_ASSIGN(FileDescriptor mapping,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDWR));
  BackingCalls stop;
  WarningCapture capture;
  observers_->Add(&stop);
  ASSERT_NO_FATAL_FAILURE(Destroy());
  observers_->Remove(&stop);
  EXPECT_THAT(stop.calls,
              ElementsAre("NoOpenFileLeft", "NoOpenFileLeft", "StatFd"));
  EXPECT_THAT(HeldWritten(f_), IsOkAndHolds(Optional(true)));
  EXPECT_THAT(capture.lines, IsEmpty());
  EXPECT_THAT(HeldWritten(g_), IsOkAndHolds(std::nullopt));
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(true));
  StoreUnseen("f");
  ASSERT_THAT(mapping.Close(), IsOk());

  StartUntilRecovered start;
  observers_->Add(&start);
  ASSERT_NO_FATAL_FAILURE(StopAndStart("boot", {}));
  observers_->Remove(&start);
  EXPECT_EQ(start.backing_calls, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f_));
  EXPECT_FALSE(attr.valid);
  ASSERT_NO_FATAL_FAILURE(ExpectKnown(g_, "g"));
}

// Files dcfs still counts as open, whose programs have closed them: a stop
// by a signal leaves a RELEASE queued and unread. The stop lets go of its own
// descriptors of each and of the kernel's registration of it, asks, and ends
// the open as its RELEASE would have, a reader's with the access time its
// reads left (formal/dcfs_steps.tla, StopEndsHold). The stop is clean, though
// one was a writer's, and the next start reads nothing
// (known_bugs/stop_keeps_closed_open).
TEST_F(StopEndsHoldsTest, AnOpenNoProgramHasEndsAtTheStop) {
  Passthrough().enabled = true;
  ASSERT_NO_FATAL_FAILURE(StartRunning());
  ASSERT_EQ(Open(f_, O_RDONLY).first.error, 0);
  ASSERT_EQ(Open(g_, O_RDWR).first.error, 0);
  ReadBacking(Path("f"));
  StoreUnseen("g");
  ASSERT_NO_FATAL_FAILURE(Destroy());
  EXPECT_THAT(Passthrough().closed, SizeIs(2));
  EXPECT_THAT(HeldRow(f_), IsOkAndHolds(testing::Eq(std::nullopt)));
  EXPECT_THAT(HeldRow(g_), IsOkAndHolds(testing::Eq(std::nullopt)));
  EXPECT_EQ(CachedAtime(f_), BackingAtime(Path("f")));
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(true));

  StartUntilRecovered start;
  observers_->Add(&start);
  ASSERT_NO_FATAL_FAILURE(StopAndStart("boot", {}));
  observers_->Remove(&start);
  EXPECT_EQ(start.backing_calls, 0);
  ASSERT_NO_FATAL_FAILURE(ExpectKnown(f_, "f"));
  ASSERT_NO_FATAL_FAILURE(ExpectKnown(g_, "g"));
}

// A writer that was told itself that its data could not be written (O_SYNC),
// and closed with its RELEASE unread. The stop is clean, so the next start
// doubts nothing by itself: the file's row must say that its fsync failed, or a
// sync point's new descriptor hears nothing and the row goes. The program may
// have written last after the stop had asked its own descriptor: the second
// call. Once the mount is gone there is no program, and one call.
TEST_F(StopEndsHoldsTest, AnUnreadReleaseHidesNoFailedWrite) {
  Passthrough().enabled = true;
  MakeOldFileAt(Path("h"));
  ASSERT_NO_FATAL_FAILURE(StartRunning());
  ASSERT_OK_AND_ASSIGN(InodeId h, Id("h"));
  for (auto [id, call, gone] :
       {std::tuple(f_, 1, false), std::tuple(g_, 2, false),
        std::tuple(h, 1, true)}) {
    SCOPED_TRACE(absl::StrCat("call ", call, gone ? ", the mount gone" : ""));
    ASSERT_EQ(Open(id, O_RDWR).first.error, 0);
    if (gone) fs_->NoteMountGone();
    UnheardErrorAtCall() = call;
    ASSERT_NO_FATAL_FAILURE(Destroy());
    EXPECT_EQ(UnheardErrorAtCall(), 0);
    ASSERT_THAT(FinishRun(ctx_), IsOk());
    EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(true));
    ASSERT_NO_FATAL_FAILURE(StopAndStart("boot", {}));
    EXPECT_THAT(NeedsIn(db_, id), IsOkAndHolds(Optional(DirtyNeeds::kFailed)));
  }
}

// One whose descriptor cannot be made an O_PATH one (EMFILE) is not asked
// about and stays held, the reader beside it none the worse.
TEST_F(StopEndsHoldsTest, AnOpenWithNoRoomToAskStaysHeld) {
  Passthrough().enabled = true;
  ASSERT_NO_FATAL_FAILURE(StartRunning());
  ASSERT_EQ(Open(f_, O_RDONLY).first.error, 0);
  ASSERT_EQ(Open(g_, O_RDONLY).first.error, 0);
  PathReopenFailure() = EMFILE;  // The first reopen's; the stop goes by id.
  auto [not_asked, asked] = std::minmax(f_, g_);
  BackingCalls stop;
  observers_->Add(&stop);
  ASSERT_NO_FATAL_FAILURE(Destroy());
  observers_->Remove(&stop);
  EXPECT_THAT(stop.calls, ElementsAre("ReopenFd", "ReopenFd", "OpenToAsk",
                                      "NoOpenFileLeft", "statx"));
  EXPECT_THAT(HeldRow(not_asked), IsHeldRow(true));
  EXPECT_THAT(HeldRow(asked), IsOkAndHolds(testing::Eq(std::nullopt)));
  EXPECT_THAT(FinishRun(ctx_), IsOk());
}

// Nor is one that cannot be opened to ask.
TEST_F(StopEndsHoldsTest, AnOpenThatCannotBeAskedAboutStaysHeld) {
  Passthrough().enabled = true;
  ASSERT_NO_FATAL_FAILURE(StartRunning());
  ASSERT_EQ(Open(f_, O_RDONLY).first.error, 0);
  ReadReopenFailure() = EMFILE;
  WarningCapture capture;
  ASSERT_NO_FATAL_FAILURE(Destroy());
  EXPECT_EQ(ReadReopenFailure(), 0);
  EXPECT_THAT(HeldRow(f_), IsHeldRow(true));
  EXPECT_THAT(capture.lines,
              Contains(AllOf(HasSubstr("could not ask at the stop who has"),
                             HasSubstr("errno='EMFILE'"))));
}

// Nor a written file, closed. That a program has one open is no failure
// (EAGAIN), and is not said.
TEST_F(StopEndsHoldsTest, AWrittenFileThatCannotBeAskedAboutStaysHeld) {
  ASSERT_NO_FATAL_FAILURE(StartRunning());
  OpenAndRelease(f_, O_RDWR);
  ReadReopenFailure() = EMFILE;
  WarningCapture capture;
  ASSERT_NO_FATAL_FAILURE(Destroy());
  EXPECT_EQ(ReadReopenFailure(), 0);
  EXPECT_THAT(HeldWritten(f_), IsOkAndHolds(Optional(true)));
  EXPECT_THAT(capture.lines,
              Contains(AllOf(HasSubstr("could not ask at the stop who has"),
                             HasSubstr("errno='EMFILE'"))));
}

// One that no program has but whose record cannot commit (its hold's delete
// is refused) stays held, for the next start's late close.
TEST_F(StopEndsHoldsTest, AnOpenNoProgramHasWhoseRecordFailsStaysHeld) {
  Passthrough().enabled = true;
  ASSERT_NO_FATAL_FAILURE(StartRunning());
  ASSERT_EQ(Open(f_, O_RDONLY).first.error, 0);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_end BEFORE DELETE ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  ASSERT_NO_FATAL_FAILURE(Destroy());
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_end"), IsOk());
  EXPECT_THAT(HeldRow(f_), IsHeldRow(true));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f_));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(FinishRun(ctx_), IsOk());
}

// One a program does have open, through the kernel's own open of the backing
// file (passthrough's), stays held, unread, whatever its kind; a writer's
// keeps the stop from being clean.
TEST_F(StopEndsHoldsTest, AnOpenAProgramHasStaysHeld) {
  Passthrough().enabled = true;
  ASSERT_NO_FATAL_FAILURE(StartRunning());
  ASSERT_EQ(Open(f_, O_RDONLY).first.error, 0);
  ASSERT_EQ(Open(g_, O_RDWR).first.error, 0);
  ASSERT_OK_AND_ASSIGN(FileDescriptor reader,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                       BackingOpenat(DirFd::Cwd(), Path("g"), O_WRONLY));
  BackingCalls stop;
  observers_->Add(&stop);
  ASSERT_NO_FATAL_FAILURE(Destroy());
  observers_->Remove(&stop);
  // The writer's own is asked for errors too, once the open file that takes the
  // lease is there (NoProgramHasOpen); the stop goes by id.
  std::vector<std::string> calls = {"ReopenFd", "OpenToAsk", "NoOpenFileLeft"};
  std::vector<std::string> writers = {"ReopenFd", "OpenToAsk",
                                      "sync_file_range", "NoOpenFileLeft"};
  calls.insert(g_ < f_ ? calls.begin() : calls.end(), writers.begin(),
               writers.end());
  EXPECT_THAT(stop.calls, testing::ElementsAreArray(calls));
  EXPECT_THAT(HeldRow(f_), IsHeldRow(true));
  EXPECT_THAT(HeldWritten(g_), IsOkAndHolds(Optional(false)));
  EXPECT_THAT(FinishRun(ctx_), Not(IsOk()));
}

// A written file still open here, a writer's and a reader's, without
// passthrough is held for its open, and never asked about: its RELEASE has
// not come, so a program may have it open on the dead mount, whose open the
// backing file does not count (a mapping keeps the FUSE file:
// kernel_facts_lease_test). The writer's keeps the stop from being clean.
TEST_F(StopEndsHoldsTest, AWrittenFileStillOpenIsNotAskedAbout) {
  ASSERT_NO_FATAL_FAILURE(StartRunning());
  ASSERT_EQ(Open(f_, O_RDWR).first.error, 0);
  OpenAndRelease(g_, O_RDWR);
  ASSERT_EQ(Open(g_, O_RDONLY).first.error, 0);
  BackingCalls stop;
  observers_->Add(&stop);
  ASSERT_NO_FATAL_FAILURE(Destroy());
  observers_->Remove(&stop);
  EXPECT_THAT(stop.calls, IsEmpty());
  EXPECT_THAT(HeldWritten(f_), IsOkAndHolds(Optional(false)));
  EXPECT_THAT(HeldWritten(g_), IsOkAndHolds(Optional(true)));
  EXPECT_THAT(FinishRun(ctx_), Not(IsOk()));
}

// A written file with no descriptor (past Options::max_held_fds) stays
// held, for the next start to distrust: reading it by its handle could need
// the disk.
TEST_F(StopEndsHoldsTest, AFileWithNoDescriptorStaysHeld) {
  options_.max_held_fds = 1;
  ASSERT_NO_FATAL_FAILURE(StartRunning());
  OpenAndRelease(f_, O_RDWR);
  OpenAndRelease(g_, O_RDWR);
  ASSERT_NO_FATAL_FAILURE(Destroy());
  EXPECT_THAT(HeldWritten(f_), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(HeldWritten(g_), IsOkAndHolds(Optional(true)));
  ASSERT_NO_FATAL_FAILURE(StopAndStart("boot", {}));
  EXPECT_THAT(HeldWritten(g_), IsOkAndHolds(std::nullopt));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, g_));
  EXPECT_FALSE(attr.valid);
  ASSERT_NO_FATAL_FAILURE(ExpectKnown(f_, "f"));
}

// A record that cannot commit leaves the hold as it was, for the next
// start's late close.
TEST_F(StopEndsHoldsTest, AFailedRecordKeepsTheHold) {
  ASSERT_NO_FATAL_FAILURE(StartRunning());
  OpenAndRelease(f_, O_RDWR);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse BEFORE DELETE ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  ASSERT_NO_FATAL_FAILURE(Destroy());
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse"), IsOk());
  EXPECT_THAT(HeldWritten(f_), IsOkAndHolds(Optional(true)));
}

// Once the mount's superblock is gone (NoteMountGone) no file is open, though
// a RELEASE never came: the stop asks about none, records each, ends every
// hold, for reading and for writing, and is clean.
TEST_F(StopEndsHoldsTest, AGoneMountHasNoOpenFile) {
  ASSERT_NO_FATAL_FAILURE(StartRunning());
  ASSERT_EQ(Open(f_, O_RDWR).first.error, 0);
  ASSERT_EQ(Open(g_, O_RDONLY).first.error, 0);
  StoreUnseen("f");
  BackingCalls stop;
  observers_->Add(&stop);
  fs_->NoteMountGone();
  ASSERT_NO_FATAL_FAILURE(Destroy());
  observers_->Remove(&stop);
  EXPECT_THAT(stop.calls, Not(Contains("NoOpenFileLeft")));
  // f's shared descriptor, a writable one, is closed before its statx (an
  // O_PATH one is left: the xfs preallocation goes with the close).
  EXPECT_THAT(stop.calls, testing::IsSupersetOf({"ReopenFd", "StatFd"}));
  EXPECT_THAT(HeldRow(f_), IsOkAndHolds(testing::Eq(std::nullopt)));
  EXPECT_THAT(HeldRow(g_), IsOkAndHolds(testing::Eq(std::nullopt)));
  ASSERT_NO_FATAL_FAILURE(ExpectKnown(f_, "f"));
  ASSERT_NO_FATAL_FAILURE(ExpectKnown(g_, "g"));
  EXPECT_THAT(FinishRun(ctx_), IsOk());
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(true));
}

// A written file's hold whose row a failed write left missing gets it back
// before the stop ends it, as at a last release (FileHolds::Reconcile), so that
// a descriptor past the cap leaves the file held, not forgotten.
TEST_F(StopEndsHoldsTest, AGoneMountsWriterWithNoRowIsNotLost) {
  options_.max_held_fds = 0;
  ASSERT_NO_FATAL_FAILURE(StartRunning());
  ASSERT_EQ(Open(f_, O_RDWR).first.error, 0);
  ASSERT_THAT(
      db_.Exec(absl::StrCat("DELETE FROM held_inodes WHERE inode = ", f_)),
      IsOk());
  fs_->NoteMountGone();
  ASSERT_NO_FATAL_FAILURE(Destroy());
  EXPECT_THAT(HeldWritten(f_), IsOkAndHolds(Optional(true)));
}

// A hold for reading whose record fails (here its row's delete) stays, for
// the next start's late close.
TEST_F(StopEndsHoldsTest, AGoneMountsReaderWhoseRecordFailsStaysHeld) {
  ASSERT_NO_FATAL_FAILURE(StartRunning());
  ASSERT_EQ(Open(g_, O_RDONLY).first.error, 0);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_end BEFORE DELETE ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  fs_->NoteMountGone();
  ASSERT_NO_FATAL_FAILURE(Destroy());
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_end"), IsOk());
  EXPECT_THAT(HeldRow(g_), IsOkAndHolds(Ne(std::nullopt)));
}

// A file kept for an earlier run's dead connection stays that one's, though
// this run had it open too: this mount's end says nothing of the other.
TEST_F(StopEndsHoldsTest, AGoneMountLeavesAnEarlierMountsFilesKept) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  fs_->NoteMountGone();
  ASSERT_NO_FATAL_FAILURE(Destroy());
  EXPECT_THAT(HeldWritten(f), IsOkAndHolds(Optional(false)));
  EXPECT_THAT(HasMutationMark(ctx_, f), IsOkAndHolds(true));
  EXPECT_THAT(FinishRun(ctx_), Not(IsOk()));
}

// The clean stop of a gone mount takes its connection out of held_mounts in
// the flag's commit (row F4045): the kernel gives the number out again. If
// that fails, neither is done.
TEST_F(StopEndsHoldsTest, ACleanStopOfAGoneMountForgetsItsConnection) {
  ASSERT_NO_FATAL_FAILURE(StartRunning());
  ASSERT_THAT(AddHeldMount(db_, kConnection), IsOk());
  ASSERT_NO_FATAL_FAILURE(Destroy());
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_forget BEFORE DELETE ON "
                       "held_mounts BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  EXPECT_THAT(FinishRun(ctx_, kConnection), Not(IsOk()));
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(false));
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_forget"), IsOk());
  EXPECT_THAT(FinishRun(ctx_, kConnection), IsOk());
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(true));
  EXPECT_THAT(ListHeldMounts(db_), IsOkAndHolds(IsEmpty()));
}

// On a filesystem whose answers may wait for a server (NFS, or any that dcfs
// does not know) the stop asks nothing and reads nothing, of a file written
// and closed and of one still counted as open, the mount gone or not: each
// stays held for the next start.
class StopOverAServerTest : public StopEndsHoldsTest {
 protected:
  void ExpectNothingIsAsked(bool mount_gone);
};

void StopOverAServerTest::ExpectNothingIsAsked(bool mount_gone) {
  Passthrough().enabled = true;
  ASSERT_NO_FATAL_FAILURE(StartRunning());
  ctx_.filesystem = BackingFilesystemFor(NFS_SUPER_MAGIC, "");
  OpenAndRelease(f_, O_RDWR);
  ASSERT_EQ(Open(g_, O_RDONLY).first.error, 0);
  BackingCalls stop;
  observers_->Add(&stop);
  if (mount_gone) fs_->NoteMountGone();
  ASSERT_NO_FATAL_FAILURE(Destroy());
  observers_->Remove(&stop);
  EXPECT_THAT(stop.calls, IsEmpty());
  EXPECT_THAT(HeldWritten(f_), IsOkAndHolds(Optional(true)));
  EXPECT_THAT(HeldWritten(g_), IsOkAndHolds(Optional(false)));
  EXPECT_THAT(FinishRun(ctx_), IsOk());
}

TEST_F(StopOverAServerTest, NothingIsAskedOrRead) {
  ExpectNothingIsAsked(/*mount_gone=*/false);
}

TEST_F(StopOverAServerTest, NothingIsReadOnceTheMountIsGone) {
  ExpectNothingIsAsked(/*mount_gone=*/true);
}

// The lease says nothing of a file on a stacking filesystem: overlayfs's
// mmap puts its own lower or upper file in the mapping, so the file dcfs has
// is not open while the mapping lives (kernel_facts_lease_test). So over one,
// or where a layer's depth is not known, no file is asked about, and each
// stays held.
class StopOverLayersTest : public StopEndsHoldsTest {
 protected:
  void ExpectNothingIsAsked(StackDepth depth) {
    options_.backing_stack_depth = depth;
    Passthrough().enabled = true;
    ASSERT_NO_FATAL_FAILURE(StartRunning());
    OpenAndRelease(f_, O_RDWR);
    ASSERT_EQ(Open(g_, O_RDONLY).first.error, 0);
    BackingCalls stop;
    observers_->Add(&stop);
    ASSERT_NO_FATAL_FAILURE(Destroy());
    observers_->Remove(&stop);
    EXPECT_THAT(stop.calls, IsEmpty());
    EXPECT_THAT(HeldWritten(f_), IsOkAndHolds(Optional(true)));
    EXPECT_THAT(HeldWritten(g_), IsOkAndHolds(Optional(false)));
  }
};

TEST_F(StopOverLayersTest, NothingIsAskedOverAStackingFilesystem) {
  ExpectNothingIsAsked({.at_least = 1, .exact = true});
}

TEST_F(StopOverLayersTest, NothingIsAskedWhereTheDepthIsNotKnown) {
  ExpectNothingIsAsked({.at_least = 0, .exact = false});
}

// A gone mount has no open file there either, so the stop is clean; but a
// mapping may outlive it (Linux 6.12: the mapping holds overlayfs's path, not
// this mount's), so the written hold stays.
TEST_F(StopOverLayersTest, AGoneMountsWrittenFileStaysHeld) {
  options_.backing_stack_depth = {.at_least = 1, .exact = true};
  ASSERT_NO_FATAL_FAILURE(StartRunning());
  ASSERT_EQ(Open(f_, O_RDWR).first.error, 0);
  fs_->NoteMountGone();
  ASSERT_NO_FATAL_FAILURE(Destroy());
  EXPECT_THAT(HeldWritten(f_), IsOkAndHolds(Optional(true)));
  EXPECT_THAT(FinishRun(ctx_), IsOk());
}

// How far the stop got when the daemon died.
enum class StopReached { kNothing, kRecord, kCheckpoint, kCleanFlag };

struct StopCrash {
  std::string_view name;
  StopReached reached;
  std::string_view boot;
};

// A crash of the daemon after each commit of a stop, and a start on the same
// boot, or on another (a power loss came with it).
class StopCrashTest : public StopEndsHoldsTest,
                      public testing::WithParamInterface<StopCrash> {};

// f was stored to after a sync point cleared its row, g too but its row is
// its mutation's still, and h is as the sync point left it. At the probe's
// end the start trusts no row that a power loss may have made wrong, and,
// once the stop recorded h, does trust h's: it was written, synced and not
// changed since, so nothing needs to read it (DirCacheFS::ReconcileWritten).
// After the start's own read each file is what the backing has.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(StopCrashTest, TheNextStartServesTheTruth) {
  const auto &[name, reached, boot] = GetParam();
  MakeOldFileAt(Path("h"));
  ASSERT_NO_FATAL_FAILURE(StartRunning());
  ASSERT_OK_AND_ASSIGN(InodeId h, Id("h"));
  OpenAndRelease(f_, O_RDWR);
  OpenAndRelease(h, O_RDWR);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  OpenAndRelease(g_, O_RDWR);
  StoreUnseen("f");
  StoreUnseen("g");
  if (reached >= StopReached::kRecord) ASSERT_NO_FATAL_FAILURE(Destroy());
  if (reached == StopReached::kCheckpoint) {
    ASSERT_THAT(db_.Checkpoint(), IsOk());
  }
  if (reached == StopReached::kCleanFlag) ASSERT_THAT(FinishRun(ctx_), IsOk());

  AttrsAtTheProbesEnd f_probed(f_);
  AttrsAtTheProbesEnd g_probed(g_);
  AttrsAtTheProbesEnd h_probed(h);
  for (AttrsAtTheProbesEnd *probed : {&f_probed, &g_probed, &h_probed}) {
    observers_->Add(probed);
  }
  ASSERT_THAT(Restart(boot), IsOk());
  for (AttrsAtTheProbesEnd *probed : {&f_probed, &g_probed, &h_probed}) {
    observers_->Remove(probed);
  }
  bool trusted = reached == StopReached::kCleanFlag && boot == "boot";
  EXPECT_THAT(f_probed.valid, Optional(trusted));
  EXPECT_THAT(g_probed.valid, Optional(trusted));
  EXPECT_THAT(h_probed.valid, Optional(reached != StopReached::kNothing));
  ASSERT_NO_FATAL_FAILURE(ExpectKnown(f_, "f"));
  ASSERT_NO_FATAL_FAILURE(ExpectKnown(g_, "g"));
  ASSERT_NO_FATAL_FAILURE(ExpectKnown(h, "h"));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, StopCrashTest,
    testing::Values(
        StopCrash{"BeforeTheStop", StopReached::kNothing, "boot"},
        StopCrash{"BeforeTheStopWithAPowerLoss", StopReached::kNothing,
                  "another boot"},
        StopCrash{"AfterTheHoldsRecord", StopReached::kRecord, "boot"},
        StopCrash{"AfterTheHoldsRecordWithAPowerLoss", StopReached::kRecord,
                  "another boot"},
        StopCrash{"AfterTheCheckpoint", StopReached::kCheckpoint, "boot"},
        StopCrash{"AfterTheCheckpointWithAPowerLoss", StopReached::kCheckpoint,
                  "another boot"},
        StopCrash{"AfterTheCleanFlag", StopReached::kCleanFlag, "boot"},
        StopCrash{"AfterTheCleanFlagWithAPowerLoss", StopReached::kCleanFlag,
                  "another boot"}),
    bedrock::CaseName());

// Row F3020: a file's row kept for a dead connection drives no sync point,
// since none clears it (ASyncPointKeepsAKeptFilesRow): a syncfs each expiry
// for as long as the connection lives would keep the disk awake for
// nothing. Once the connection has gone the row drives one, which clears it
// (formal/dcfs_sync.tla, DrivesWhileKept; known_bugs/sync_kept_row_drives).
TEST_F(DeadConnectionTest, AKeptFilesRowDrivesNoSyncPoint) {
  scheme_ = SyncScheme::kEachObject;
  constexpr int64_t kStart = 1'800'000'000;  // chosen: any time will do
  absl::SimulatedClock clock(absl::FromUnixSeconds(kStart));
  ctx_.now = [&clock] { return clock.TimeNow(); };
  ctx_.writeback = {.period = kExpiry, .expiry = kExpiry};
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  ASSERT_THAT(Dirty(), Contains(f));
  SyncCount syncs;
  observers_->Add(&syncs);
  absl::Cleanup stop = [&observers = *observers_, &syncs] {
    observers.Remove(&syncs);
  };
  auto an_expiry_later = [&] {
    clock.AdvanceTime(2 * kExpiry);
    ASSERT_EQ(Getattr(kRootInode).first.error, 0);
    EndSyncPoint();
  };
  ASSERT_NO_FATAL_FAILURE(an_expiry_later());
  EXPECT_EQ(syncs.count, 0) << "the start's rows";
  // One of this run's rows drives one, and what it leaves none.
  ASSERT_EQ(Mkdir(kRootInode, "n").first.error, 0);
  ASSERT_NO_FATAL_FAILURE(an_expiry_later());
  EXPECT_EQ(syncs.count, 1) << "a mutation's row";
  EXPECT_THAT(Dirty(), ElementsAre(f));
  ASSERT_NO_FATAL_FAILURE(an_expiry_later());
  EXPECT_EQ(syncs.count, 1) << "the kept row alone";

  EndConnection(kConnection);
  fs_->CheckDeadConnections();
  // From now on: what the dead mount last stored is as young.
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);
  ASSERT_NO_FATAL_FAILURE(an_expiry_later());
  EXPECT_EQ(syncs.count, 2) << "the connection has gone";
  EXPECT_THAT(Dirty(), IsEmpty());
}

// Nor by a whole set, which says it absent by completeness: a listxattr's,
// or a reader's last release's. A power loss brings the capability back, and
// a start that then said ENODATA would be wrong for good. (The reader's
// release records the access time of the file as it reads after the punch,
// so the FORGET finds it unchanged: known_bugs/
// reader_release_records_absent_cap.)
class PunchUndoneTest : public DeadConnectionTest {
 protected:
  // "f", with a capability, opened for writing and closed, a sync point past
  // that close.
  void WriteAndSync();
  // A punch through a mapping left of that open: it takes the capability, in
  // memory only.
  void Punch();
  // The munmap and the last FORGET; a power loss, which undoes the punch; and
  // a start after it, which must serve the capability.
  void ForgetLosePowerAndExpectTheCapability();

  InodeId f_ = 0;
};

void PunchUndoneTest::WriteAndSync() {
  MakeOldFile();
  ASSERT_THAT(
      BackingSetxattr(Path("f"), "security.capability", kFileCapability, 0),
      IsOk());
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  f_ = static_cast<InodeId>(entry.nodeid);
}

void PunchUndoneTest::Punch() {
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(Dirty(), Not(Contains(f_)));
  ASSERT_THAT(BackingRemovexattr(Path("f"), "security.capability"), IsOk());
}

void PunchUndoneTest::ForgetLosePowerAndExpectTheCapability() {
  Forget(f_, 1);
  ASSERT_THAT(
      BackingSetxattr(Path("f"), "security.capability", kFileCapability, 0),
      IsOk());
  // The clean flag a power loss leaves, and another boot.
  ASSERT_NO_FATAL_FAILURE(StopAndStart("another boot", {}));
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  EXPECT_EQ(Getxattr(f, "security.capability").error, 0);
}

TEST_F(PunchUndoneTest, AMappedFilesListingRecordsNoAbsentCapability) {
  ASSERT_NO_FATAL_FAILURE(WriteAndSync());
  auto [open, fh] = Open(f_, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f_, fh).error, 0);
  ASSERT_NO_FATAL_FAILURE(Punch());
  ASSERT_THAT(MarkXattrsUnknown(ctx_, f_), IsOk());
  EXPECT_EQ(Listxattr(f_, kRoomyXattrBuffer).error, 0);
  EXPECT_THAT(GetXattr(ctx_, f_, "security.capability"),
              IsOkAndHolds(std::nullopt));
  EXPECT_NO_FATAL_FAILURE(ForgetLosePowerAndExpectTheCapability());
}

TEST_F(PunchUndoneTest, AReadersLastReleaseRecordsNoAbsentCapability) {
  ASSERT_NO_FATAL_FAILURE(WriteAndSync());
  auto [reader, reader_fh] = Open(f_, O_RDONLY);
  ASSERT_EQ(reader.error, 0);
  auto [writer, writer_fh] = Open(f_, O_RDWR);
  ASSERT_EQ(writer.error, 0);
  ASSERT_EQ(Release(f_, writer_fh).error, 0);
  ASSERT_NO_FATAL_FAILURE(Punch());
  // The set unknown again, for the reader's release to have one to read.
  ASSERT_THAT(MarkXattrsUnknown(ctx_, f_), IsOk());
  ASSERT_EQ(Release(f_, reader_fh).error, 0);
  EXPECT_THAT(XattrsRecordedWhole(ctx_, f_), IsOkAndHolds(true));
  EXPECT_THAT(GetXattr(ctx_, f_, "security.capability"),
              IsOkAndHolds(std::nullopt));
  EXPECT_NO_FATAL_FAILURE(ForgetLosePowerAndExpectTheCapability());
}

// Context::dirty.any may be false over the rows of the files kept for a dead
// connection (row F3020), and over no more: one row beside them is seen.
TEST_F(DeadConnectionTest, ARowBesideAKeptFilesIsSeenWithTheFlagFalse) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  checker_->RecordViolations(true);
  ASSERT_THAT(Dirty(), ElementsAre(f));
  ASSERT_FALSE(ctx_.dirty.any);
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(), IsEmpty());
  ASSERT_THAT(
      db_.Exec("INSERT INTO dirty VALUES (1, 'mutation', 1, 0, 1, 0, NULL)"),
      IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(),
              Contains(HasSubstr("dirty-set: Context::dirty.any is false "
                                 "but the dirty table has rows")));
  ctx_.dirty.any = true;
}

// ... and one row in place of the kept file's too, though there are no more
// rows than kept files.
TEST_F(DeadConnectionTest, ARowInPlaceOfAKeptFilesIsSeenWithTheFlagFalse) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  checker_->RecordViolations(true);
  ASSERT_FALSE(ctx_.dirty.any);
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE dirty SET inode = ", kRootInode,
                                    " WHERE inode = ", f)),
              IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(),
              Contains(HasSubstr("dirty-set: Context::dirty.any is false "
                                 "but the dirty table has rows")));
  ctx_.dirty.any = true;
}

}  // namespace
}  // namespace dcfs
