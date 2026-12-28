// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The sync points of DirCacheFS: what each makes durable, by which calls, when
// one is due, and what stays dirty when one fails.

#include <asm-generic/errno.h>
#include <endian.h>
#include <fcntl.h>
#include <linux/fuse.h>
#include <linux/magic.h>
// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/stat.h>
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
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/log_severity.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/string_view.h"
#include "absl/time/simulated_clock.h"
#include "absl/time/time.h"
#include "absl/types/source_location.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/clock_reading.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/cache_mark.h"
#include "dcfs/context.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/disk_counters.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/protocol_events.h"
#include "dcfs/sqlite.h"
#include "dcfs/stats.h"
#include "dcfs/sync_point.h"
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
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Optional;
using ::testing::SizeIs;
using ::testing::UnorderedElementsAre;

// `dcfs stats` over a session: a clock of the test's, and disks that do I/O
// when `used_` says so.
class WatchedDisksTest : public DirCacheFSTest {
 protected:
  void Watch() {
    ASSERT_OK_AND_ASSIGN(now_, ctx_.now().ToStatusOr());
    ctx_.now = [this]() -> ClockReading { return now_; };
    fs_->spinups().WatchDisks(
        [this]() -> absl::StatusOr<DiskIos> {
          return DiskIos{.completed = used_() ? 1U : 0U};
        },
        now_);
  }
  // Of disks that spin down after 20 minutes.
  Stats::Spindown Row() {
    constexpr size_t kTwentyMinutes = 2;
    return StatsOf(fs_->spinups().ReportAt(now_), now_)
        .spindowns[kTwentyMinutes];
  }

  absl::Time now_;
  absl::AnyInvocable<bool()> used_ = [] { return false; };
};

// A program that asks while a film plays past dcfs is not told of a sleep.
TEST_F(WatchedDisksTest, TheStatsIoctlLooksAtTheDisksFirst) {
  Start();
  Watch();
  now_ += absl::Hours(2);
  used_ = [] { return true; };
  Stats stats = StatsIn(
      Ioctl(kRootInode, kDcfsIocStats, "", sizeof(Stats), FUSE_IOCTL_DIR));
  for (const Stats::Spindown &row : stats.spindowns) {
    EXPECT_EQ(row.seconds_asleep_with_dcfs, 0);
    EXPECT_EQ(row.left_out, 1);
  }
}

TEST_F(WatchedDisksTest, TheStatsIoctlWithoutAClockFails) {
  Start();
  ctx_.now = [] { return ClockReading::Failed(EINVAL); };
  EXPECT_EQ(
      Ioctl(kRootInode, kDcfsIocStats, "", sizeof(Stats), FUSE_IOCTL_DIR).error,
      -EINVAL);
}

// The daemon's own work at its timer, long after the last request: what it
// does is a use of the disks then, not at a time unknown.
TEST_F(WatchedDisksTest, TheSyncTimersIoIsAtItsTime) {
  ctx_.writeback = {.period = WritebackSettings::kKernelPeriod,
                    .expiry = WritebackSettings::kKernelExpiry};
  Start();
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  EndSyncPoint();
  Watch();
  now_ += absl::Hours(2);
  used_ = [this, before = ctx_.backing_calls] {
    return ctx_.backing_calls != before;
  };
  fs_->OnSyncTimer();
  EndSyncPoint();
  ASSERT_TRUE(used_()) << "the timer did nothing";
  EXPECT_EQ(Row().spinups_with_dcfs, 1);
  EXPECT_EQ(Row().left_out, 0);
}

// What the sync point a program asks for writes is a use at that time.
TEST_F(WatchedDisksTest, TheSyncIoctlsIoIsAtItsTime) {
  Start();
  Watch();
  now_ += absl::Hours(2);
  used_ = [this, before = ctx_.backing_calls] {
    return ctx_.backing_calls != before;
  };
  ASSERT_EQ(Ioctl(kRootInode, kDcfsIocSync, "", 0, FUSE_IOCTL_DIR).error, 0);
  EXPECT_EQ(Row().spinups_with_dcfs, 1);
  EXPECT_EQ(Row().left_out, 0);
}

// Letting go of an object may close the last descriptor of a removed file,
// which frees its blocks.
TEST_F(WatchedDisksTest, TheIoOfAForgetIsAtItsTime) {
  for (bool batch : {false, true}) {
    SCOPED_TRACE(batch);
    std::string name = batch ? "b" : "a";
    if (!batch) Start();
    ASSERT_EQ(Mkdir(kRootInode, name).first.error, 0);
    auto id = static_cast<InodeId>(Lookup(kRootInode, name).second.nodeid);
    used_ = [] { return false; };
    Watch();
    int64_t before = Row().spinups_with_dcfs;
    now_ += absl::Hours(2);
    used_ = [this, id] { return LookupsHeld(fs_->bookkeeping(), id) == 0; };
    if (batch) {
      BatchForget({{id, LookupsHeld(fs_->bookkeeping(), id)}});
    } else {
      ForgetHeld(id);
    }
    EXPECT_EQ(Row().spinups_with_dcfs, before + 1);
  }
}

// Once the kernel has let go of a directory, it would read its listing again.
TEST_F(WatchedDisksTest, AListingAfterAForgetIsReadAgain) {
  Start();
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  auto d = static_cast<InodeId>(Lookup(kRootInode, "d").second.nodeid);
  Watch();
  ASSERT_THAT(List(d, false), IsOk());
  int64_t expected = 0;
  for (bool batch : {false, true}) {
    SCOPED_TRACE(batch);
    now_ += absl::Hours(1);
    ASSERT_THAT(List(d, false), IsOk());
    EXPECT_EQ(Row().spinups_without_dcfs, expected);
    if (batch) {
      BatchForget({{d, LookupsHeld(fs_->bookkeeping(), d)}});
    } else {
      ForgetHeld(d);
    }
    ASSERT_EQ(Lookup(kRootInode, "d").first.error, 0);
    EXPECT_EQ(Row().spinups_without_dcfs, ++expected);
    now_ += absl::Hours(1);
    ASSERT_THAT(List(d, false), IsOk());
    EXPECT_EQ(Row().spinups_without_dcfs, ++expected);
  }
}

// With mountpoints= the kernel asks again for the name of a file that it has,
// which without dcfs it would not.
TEST_F(WatchedDisksTest, ANameAskedAgainForMountpointsIsNoUse) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  ASSERT_THAT(WriteStringToFile(Path("f"), "x"), IsOk());
  ctx_.mountpoints.names.insert("mp");
  Start();
  auto [reply, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(reply.error, 0);
  ASSERT_EQ(entry.entry_valid, 0U);
  Watch();
  now_ += absl::Hours(1);
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  EXPECT_EQ(Row().spinups_without_dcfs, 0);
  ForgetHeld(static_cast<InodeId>(entry.nodeid));
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  EXPECT_EQ(Row().spinups_without_dcfs, 1);
}

// Files read while the cache cannot record that they are open (row F3122;
// formal/full_cache.tla, whose known bugs these tests are). Every write to the
// database is refused, as a full disk refuses it; what is beside the database
// can be removed, as on a full disk (kernel_facts_full_disk_unlink_test).
class FullCacheTest : public DeadConnectionTest {
 protected:
  // "f" and "g" (old), looked up and so with known attributes, in a cache with
  // its mark.
  void StartWithMark() {
    for (std::string_view name : {"f", "g"}) MakeOldFileAt(Path(name));
    ASSERT_NO_FATAL_FAILURE(NewMark());
    ASSERT_THAT(ctx_.mark->Make(), IsOk());
    Start();
    // For the start after this run: the same boot and mount.
    ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
    ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
    ASSERT_THAT(SetSyncOwed(db_, false), IsOk());
    ASSERT_OK_AND_ASSIGN(f_, Id("f"));
    ASSERT_OK_AND_ASSIGN(g_, Id("g"));
  }

  void TearDown() override {
    RefuseWrites(false);
    DeadConnectionTest::TearDown();
    ctx_.mark = nullptr;
    if (mark_.has_value()) EXPECT_THAT(mark_->Remove(), IsOk());
  }

  void RefuseWrites(bool refuse) {
    if (db_.Get() == nullptr) return;
    ASSERT_THAT(db_.Exec(absl::StrCat("PRAGMA query_only = ", refuse ? 1 : 0)),
                IsOk());
  }

  // Opens, reads and releases `name`, of nodeid `id`.
  void ReadThrough(InodeId id, std::string_view name) {
    auto [open, fh] = Open(id, O_RDONLY);
    ASSERT_EQ(open.error, 0);
    ReadBacking(Path(name));
    ASSERT_EQ(Release(id, fh).error, 0);
  }

  // How long the kernel may keep what a GETATTR of `id` replies.
  absl::Duration AttrTimeout(InodeId id) {
    std::string body;
    AppendBytes(body, fuse_getattr_in{});
    Reply reply = Send(FUSE_GETATTR, static_cast<uint64_t>(id), body);
    EXPECT_EQ(reply.error, 0);
    struct fuse_attr_out out{};
    if (reply.payload.size() < sizeof(out)) return absl::InfiniteDuration();
    ReadBytes(reply.payload, out);
    return absl::Seconds(out.attr_valid) +
           absl::Nanoseconds(out.attr_valid_nsec);
  }

  // Whether `id` alone has a hold without a row; and whether none has.
  bool OnlyUnmarked(InodeId id) const {
    return ctx_.unmarked_holds->size() == 1 &&
           ctx_.unmarked_holds->contains(id);
  }
  bool NoneUnmarked() const { return ctx_.unmarked_holds->empty(); }

  bool MarkIsThere() const {
    return BackingFstatat(DirFd::Cwd(),
                          absl::StrCat(DbPath(), CacheMark::kSuffix))
        .ok();
  }

  // What the row itself says, whatever GetAttr makes of it.
  absl::StatusOr<bool> RowSaysKnown(InodeId id) {
    ASSIGN_OR_RETURN(
        sqlite3::Statement * stmt,
        db_.Prepared("SELECT attrs_valid FROM inodes WHERE id = ?"));
    RETURN_IF_ERROR(stmt->Bind(1, id));
    ASSIGN_OR_RETURN(bool found, stmt->Step());
    bool known = found && stmt->Column<int64_t>(0) != 0;
    RETURN_IF_ERROR(stmt->Reset());
    return known;
  }

  // f read with its open not recorded, and the daemon gone without a last
  // write; the next start finds `connections` alive.
  void ReadUnrecordedAndStart(std::vector<DeadConnection> connections) {
    ASSERT_NO_FATAL_FAILURE(StartWithMark());
    ASSERT_NO_FATAL_FAILURE(RefuseWrites(true));
    ASSERT_NO_FATAL_FAILURE(ReadThrough(f_, "f"));
    StopFullAndStart(std::move(connections));
  }
  void StopFullAndStart(std::vector<DeadConnection> connections) {
    between_runs_ = [this] { RefuseWrites(false); };
    StopAndStart("boot", std::move(connections));
  }

  InodeId f_ = 0;
  InodeId g_ = 0;
};

TEST_F(FullCacheTest, AnUnrecordedOpenIsAnsweredOnceTheMarkIsGone) {
  ASSERT_NO_FATAL_FAILURE(StartWithMark());
  absl::Time before = BackingAtime(Path("f"));
  ASSERT_NO_FATAL_FAILURE(RefuseWrites(true));
  ASSERT_TRUE(MarkIsThere());
  auto [open, fh] = Open(f_, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  EXPECT_FALSE(MarkIsThere());
  EXPECT_TRUE(ctx_.mark->IsGone());
  // Its row still says the old time, and is not believed: by a stat, by a
  // listing, or by one that joins the open.
  ReadBacking(Path("f"));
  absl::Time read = BackingAtime(Path("f"));
  ASSERT_GT(read, before);
  EXPECT_THAT(RowSaysKnown(f_), IsOkAndHolds(true));
  EXPECT_EQ(ServedAtime(f_), read);
  EXPECT_THAT(GetAttrAndHandle(ctx_, f_),
              IsOkAndHolds(Field(&AttrAndHandle::attr,
                                 Field(&CachedAttr::valid, false))));
  std::vector<InodeId> known;
  ASSERT_THAT(
      ListDir(
          ctx_, kRootInode, 0,
          [&](std::string_view, InodeId id, int64_t,
              const CachedAttr *absl_nullable attr) -> absl::StatusOr<bool> {
            if (attr != nullptr) known.push_back(id);
            return true;
          }),
      IsOk());
  EXPECT_THAT(known, ElementsAre(g_));
  auto [joined, joined_fh] = Open(f_, O_RDONLY);
  ASSERT_EQ(joined.error, 0);
  EXPECT_EQ(Release(f_, joined_fh).error, 0);
  // Nor after the last release, which cannot be recorded either.
  EXPECT_EQ(Release(f_, fh).error, 0);
  EXPECT_EQ(ServedAtime(f_), read);
}

// A read moves no access time then: the row stays right without a word to the
// next start.
TEST_F(FullCacheTest, WithNoatimeTheMarkStays) {
  ASSERT_NO_FATAL_FAILURE(StartWithMark());
  ctx_.atime = AtimePolicy::kNever;
  ASSERT_NO_FATAL_FAILURE(RefuseWrites(true));
  auto [open, fh] = Open(f_, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  EXPECT_TRUE(MarkIsThere());
  EXPECT_TRUE(OnlyUnmarked(f_));
  auto [joined, joined_fh] = Open(f_, O_RDONLY);
  ASSERT_EQ(joined.error, 0);
  EXPECT_EQ(Release(f_, joined_fh).error, 0);
  // Its row is written once it can be, as any other's.
  ASSERT_NO_FATAL_FAILURE(RefuseWrites(false));
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_TRUE(NoneUnmarked());
  EXPECT_THAT(HeldRow(f_), IsOkAndHolds(Not(::testing::Eq(std::nullopt))));
  EXPECT_TRUE(MarkIsThere());
  EXPECT_EQ(Release(f_, fh).error, 0);
}

// The mark cannot be removed durably: the open fails as it did, and the next
// one, when it can be, does not.
TEST_F(FullCacheTest, WithTheMarkNotDurablyGoneTheOpenFails) {
  ASSERT_NO_FATAL_FAILURE(StartWithMark());
  ASSERT_NO_FATAL_FAILURE(RefuseWrites(true));
  ASSERT_OK_AND_ASSIGN(struct stat dir,
                       BackingFstatat(DirFd::Cwd(), DbDirectory()));
  FsyncFailsFor() = dir.st_ino;
  EXPECT_NE(Open(f_, O_RDONLY).first.error, 0);
  EXPECT_FALSE(Book()->SharedFileOf(f_).has_value());
  EXPECT_TRUE(NoneUnmarked());
  FsyncFailsFor() = 0;
  auto [open, fh] = Open(f_, O_RDONLY);
  EXPECT_EQ(open.error, 0);
  EXPECT_EQ(Release(f_, fh).error, 0);
}

// An open for writing still has to be recorded first.
TEST_F(FullCacheTest, AnOpenForWritingFails) {
  ASSERT_NO_FATAL_FAILURE(StartWithMark());
  ASSERT_NO_FATAL_FAILURE(RefuseWrites(true));
  EXPECT_NE(Open(f_, O_RDWR).first.error, 0);
  EXPECT_TRUE(MarkIsThere());
}

// The first request once the cache can record: the row says that the file is
// held and that its attributes are not known, and then the mark is there again.
// No disk of the source is woken for a file that was only read.
TEST_F(FullCacheTest, ALateRecordMakesTheRowUnknownAndTheMarkAgain) {
  ASSERT_NO_FATAL_FAILURE(StartWithMark());
  ASSERT_NO_FATAL_FAILURE(RefuseWrites(true));
  auto [open, fh] = Open(f_, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_NO_FATAL_FAILURE(RefuseWrites(false));
  ctx_.dirty.any = false;
  EXPECT_EQ(Getattr(g_).first.error, 0);
  EXPECT_THAT(RowSaysKnown(f_), IsOkAndHolds(false));
  EXPECT_THAT(HeldRow(f_), IsOkAndHolds(Not(::testing::Eq(std::nullopt))));
  EXPECT_TRUE(NoneUnmarked());
  EXPECT_TRUE(MarkIsThere());
  EXPECT_FALSE(ctx_.mark->IsGone());
  EXPECT_FALSE(ctx_.dirty.any);
  // The hold is as any other: its last release records what was read.
  EXPECT_EQ(Release(f_, fh).error, 0);
  EXPECT_EQ(CachedAtime(f_), BackingAtime(Path("f")));
}

// A last release that can record, but could not read the file, does not leave
// the row as an unrecorded open left it: known.
TEST_F(FullCacheTest, ALastReleaseThatReadsNothingLeavesTheRowUnknown) {
  ASSERT_NO_FATAL_FAILURE(StartWithMark());
  ASSERT_NO_FATAL_FAILURE(RefuseWrites(true));
  auto [open, fh] = Open(f_, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_NO_FATAL_FAILURE(RefuseWrites(false));
  StatxFailure() = EIO;
  EXPECT_EQ(Release(f_, fh).error, 0);
  EXPECT_EQ(StatxFailure(), 0) << "no statx";
  EXPECT_EQ(ServedAtime(f_), BackingAtime(Path("f")));
}

// While one of two files has no row, there is no mark.
TEST_F(FullCacheTest, TheMarkWaitsForEveryRow) {
  ASSERT_NO_FATAL_FAILURE(StartWithMark());
  ASSERT_NO_FATAL_FAILURE(RefuseWrites(true));
  ASSERT_EQ(Open(f_, O_RDONLY).first.error, 0);
  ASSERT_EQ(Open(g_, O_RDONLY).first.error, 0);
  ASSERT_NO_FATAL_FAILURE(RefuseWrites(false));
  ASSERT_THAT(db_.Exec(absl::StrCat(
                  "CREATE TEMP TRIGGER refuse_f BEFORE INSERT ON held_inodes "
                  "WHEN NEW.inode = ",
                  f_, " BEGIN SELECT RAISE(FAIL, 'refused'); END")),
              IsOk());
  // One that is refused keeps no other from its row: a request's end stops at
  // it, and the next goes on behind it.
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(HeldRow(g_), IsOkAndHolds(Not(::testing::Eq(std::nullopt))));
  EXPECT_TRUE(OnlyUnmarked(f_));
  EXPECT_FALSE(MarkIsThere());
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_f"), IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_TRUE(NoneUnmarked());
  EXPECT_TRUE(MarkIsThere());
}

// The rows are on the disk before the mark is: the WAL's fsync, then the
// directory's.
TEST_F(FullCacheTest, TheRowsAreDurableBeforeTheMark) {
  ASSERT_NO_FATAL_FAILURE(StartWithMark());
  ASSERT_NO_FATAL_FAILURE(RefuseWrites(true));
  ASSERT_NO_FATAL_FAILURE(ReadThrough(f_, "f"));
  ASSERT_NO_FATAL_FAILURE(RefuseWrites(false));
  ASSERT_OK_AND_ASSIGN(struct stat dir,
                       BackingFstatat(DirFd::Cwd(), DbDirectory()));
  Syncs() = SyncCalls();
  Syncs().recording = true;
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_TRUE(MarkIsThere());
  EXPECT_THAT(Syncs().fsync, ElementsAre(WalInode(), dir.st_ino));
}

// A start without the mark believes no file's attributes, also of one that the
// lost record was not of, and syncs the source before it records any.
TEST_F(FullCacheTest, AStartWithoutTheMarkForgetsEveryFileAndSyncs) {
  ASSERT_NO_FATAL_FAILURE(StartWithMark());
  ASSERT_NO_FATAL_FAILURE(RefuseWrites(true));
  ASSERT_NO_FATAL_FAILURE(ReadThrough(f_, "f"));
  std::vector<bool> known_at_syncs;
  SyncfsHook() = [&] {
    known_at_syncs.push_back(*RowSaysKnown(f_) || *RowSaysKnown(g_));
  };
  ASSERT_NO_FATAL_FAILURE(StopFullAndStart({}));
  ASSERT_THAT(known_at_syncs, Not(::testing::IsEmpty()));
  EXPECT_FALSE(known_at_syncs.back());
  EXPECT_THAT(GetSyncOwed(db_), IsOkAndHolds(false));
  EXPECT_EQ(ServedAtime(f_), BackingAtime(Path("f")));
  EXPECT_EQ(CachedAtime(f_), BackingAtime(Path("f")));
  // The names stay.
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "g"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
  // Nothing is unrecorded any more: the next start forgets nothing.
  EXPECT_TRUE(MarkIsThere());
  ASSERT_NO_FATAL_FAILURE(StopAndStart("boot", {}));
  EXPECT_THAT(RowSaysKnown(f_), IsOkAndHolds(true));
}

// A cache of the last version without the mark, version 23, has not lost it:
// the update makes the mark, and what the cache knows of its files stays.
TEST_F(FullCacheTest, ACacheOfVersion23GetsTheMarkAndForgetsNothing) {
  constexpr int kLastWithout = 23;
  ASSERT_NO_FATAL_FAILURE(StartWithMark());
  between_runs_ = [this] {
    ASSERT_THAT(ctx_.mark->Remove(), IsOk());
    // Without what the later steps add.
    ASSERT_THAT(db_.ExecScript(absl::StrCat(
                    "DROP TABLE noted_directories; DROP TABLE taken_name; "
                    "DROP TABLE late_objects; DROP TABLE hidden_name_key; "
                    "ALTER TABLE cache_state DROP COLUMN missed_boot_id; "
                    "UPDATE cache_state SET schema_version = ",
                    kLastWithout)),
                IsOk());
    ASSERT_NO_FATAL_FAILURE(NewMark());
    ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
    ASSERT_OK_AND_ASSIGN(RootIdentity root, ProbeRoot(ctx_, source));
    ASSERT_THAT(Migrate(db_, root, StartFacts{.mark = ctx_.mark}), IsOk());
  };
  ASSERT_NO_FATAL_FAILURE(StopAndStart("boot", {}));
  EXPECT_THAT(GetSchemaVersion(db_), IsOkAndHolds(kSchemaVersion));
  EXPECT_TRUE(MarkIsThere());
  EXPECT_THAT(RowSaysKnown(f_), IsOkAndHolds(true));
  EXPECT_THAT(RowSaysKnown(g_), IsOkAndHolds(true));
}

// The files whose opens that run did record are closed as at any start on the
// same boot: what was read of them is a dirty row, which no sync that wrote
// nothing (of a source that is read-only, F3163) takes away.
TEST_F(FullCacheTest, AStartWithoutTheMarkLeavesTheRecordedReadsDirty) {
  ASSERT_NO_FATAL_FAILURE(StartWithMark());
  ASSERT_EQ(Open(g_, O_RDONLY).first.error, 0);
  ReadBacking(Path("g"));
  ASSERT_NO_FATAL_FAILURE(RefuseWrites(true));
  ASSERT_NO_FATAL_FAILURE(ReadThrough(f_, "f"));
  std::vector<std::vector<InodeId>> dirty_at_syncs;
  SyncfsHook() = [&] { dirty_at_syncs.push_back(Dirty()); };
  ASSERT_NO_FATAL_FAILURE(StopFullAndStart({}));
  ASSERT_THAT(dirty_at_syncs, Not(::testing::IsEmpty()));
  EXPECT_THAT(dirty_at_syncs.back(), Contains(g_));
  EXPECT_THAT(HeldRow(g_), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_EQ(ServedAtime(g_), BackingAtime(Path("g")));
}

// A hold that goes on since a last release that could not be recorded has its
// row: another open of the file needs no more, and the mark stays.
TEST_F(FullCacheTest, AnOpenOfAFileThatIsRecordedLeavesTheMark) {
  ASSERT_NO_FATAL_FAILURE(StartWithMark());
  auto [open, fh] = Open(f_, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_NO_FATAL_FAILURE(RefuseWrites(true));
  ASSERT_EQ(Release(f_, fh).error, 0);
  auto [again, again_fh] = Open(f_, O_RDONLY);
  EXPECT_EQ(again.error, 0);
  EXPECT_TRUE(MarkIsThere());
  EXPECT_TRUE(NoneUnmarked());
}

// A file created for reading whose hold cannot be recorded, though the create
// could (the disk filled in between).
TEST_F(FullCacheTest, ACreateForReadingIsAnsweredOnceTheMarkIsGone) {
  ASSERT_NO_FATAL_FAILURE(StartWithMark());
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_held BEFORE INSERT ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  Created made = Create(kRootInode, "n", O_RDONLY);
  EXPECT_EQ(made.reply.error, 0);
  EXPECT_FALSE(MarkIsThere());
  EXPECT_TRUE(OnlyUnmarked(made.id));
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(HeldRow(made.id), IsOkAndHolds(Not(::testing::Eq(std::nullopt))));
  EXPECT_TRUE(MarkIsThere());
}

// A program that an earlier run did not record may still read: no file's
// attributes are recorded or left to the kernel until its connection has gone,
// and then the source is synced first.
TEST_F(FullCacheTest, NoFileIsKnownWhileADeadMountMayRead) {
  ASSERT_OK_AND_ASSIGN(DeadConnection conn, MakeConnection(kConnection));
  ASSERT_NO_FATAL_FAILURE(ReadUnrecordedAndStart({conn}));
  ASSERT_TRUE(ctx_.files_unseen);
  // (A directory is known: a dead mount has no request for it.)
  ASSERT_EQ(Mkdir(kRootInode, "sub").first.error, 0);
  ASSERT_OK_AND_ASSIGN(InodeId sub, Id("sub"));
  EXPECT_THAT(RowSaysKnown(sub), IsOkAndHolds(true));
  EXPECT_EQ(AttrTimeout(f_), absl::ZeroDuration());
  // Through the dead mount.
  MakeOldFileAt(Path("f"));
  ReadBacking(Path("f"));
  EXPECT_EQ(ServedAtime(f_), BackingAtime(Path("f")));
  EXPECT_THAT(RowSaysKnown(f_), IsOkAndHolds(false));
  ASSERT_NO_FATAL_FAILURE(ReadThrough(g_, "g"));
  EXPECT_THAT(RowSaysKnown(g_), IsOkAndHolds(false));
  // A mark would vouch for that program's reads.
  EXPECT_FALSE(MarkIsThere());

  ASSERT_NO_FATAL_FAILURE(EndConnection(kConnection));
  SyncfsFailure() = EIO;
  fs_->CheckDeadConnections();
  EXPECT_TRUE(ctx_.files_unseen) << "the source is not synced";
  std::vector<bool> known_at_syncs;
  SyncfsHook() = [&] { known_at_syncs.push_back(*RowSaysKnown(f_)); };
  fs_->CheckDeadConnections();
  EXPECT_THAT(known_at_syncs, Not(::testing::IsEmpty()));
  EXPECT_FALSE(ctx_.files_unseen);
  EXPECT_EQ(ServedAtime(f_), BackingAtime(Path("f")));
  EXPECT_THAT(RowSaysKnown(f_), IsOkAndHolds(true));
  EXPECT_TRUE(MarkIsThere());
}

// The invariant check's own: a row that says otherwise is a violation.
TEST_F(FullCacheTest, AKnownFileWhileADeadMountMayReadIsAViolation) {
  ASSERT_OK_AND_ASSIGN(DeadConnection conn, MakeConnection(kConnection));
  ASSERT_NO_FATAL_FAILURE(ReadUnrecordedAndStart({conn}));
  checker_->RecordViolations(true);
  ASSERT_THAT(db_.Exec(absl::StrCat(
                  "UPDATE inodes SET attrs_valid = 1 WHERE id = ", g_)),
              IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(),
              Contains(HasSubstr("as any file may, but its attributes are "
                                 "recorded as current")));
}

// A reader that joins a hold whose row the last writer could not leave: the
// writer's dirty row tells the next start, and the mark stays. That start keeps
// the file for the reader, which outlives the daemon.
TEST_F(FullCacheTest, AReaderJoiningAWritersHoldLeavesTheMark) {
  ASSERT_NO_FATAL_FAILURE(StartWithMark());
  auto [rw, rw_fh] = Open(f_, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  auto [ro, ro_fh] = Open(f_, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  checker_->RecordViolations(true);  // That the row is missing.
  ASSERT_NO_FATAL_FAILURE(LoseTheHeldRowOf(f_));
  ASSERT_EQ(Release(f_, rw_fh).error, 0);
  auto [joined, joined_fh] = Open(f_, O_RDONLY);
  EXPECT_EQ(joined.error, 0);
  EXPECT_TRUE(MarkIsThere());
  EXPECT_THAT(HeldRow(f_), IsOkAndHolds(::testing::Eq(std::nullopt)));
  ASSERT_OK_AND_ASSIGN(DeadConnection conn, MakeConnection(kConnection));
  between_runs_ = [this] {
    ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
  };
  ASSERT_NO_FATAL_FAILURE(StopAndStart("boot", {conn}));
  EXPECT_FALSE(ctx_.files_unseen);
  EXPECT_EQ(ctx_.dead_held.size(), 1);
  EXPECT_TRUE(ctx_.dead_held.contains(f_));
}

// Whatever the cache cannot be asked at a further open of such a file, it stays
// one whose row is not believed, whether that open is answered or fails.
TEST_F(FullCacheTest, AFurtherOpenThatCannotAskTheCacheLeavesItUnmarked) {
  ASSERT_NO_FATAL_FAILURE(StartWithMark());
  ASSERT_NO_FATAL_FAILURE(RefuseWrites(true));
  ASSERT_EQ(Open(f_, O_RDONLY).first.error, 0);
  FailEachStatement(
      [&] {
        if (auto [open, fh] = Open(f_, O_RDONLY); open.error == 0) {
          EXPECT_EQ(Release(f_, fh).error, 0);
        }
      },
      [] {},
      [&] {
        EXPECT_TRUE(OnlyUnmarked(f_));
        EXPECT_FALSE(MarkIsThere());
      });
}

// A late record that fails at any statement leaves the file unmarked, or done:
// the next request does the rest.
TEST_F(FullCacheTest, ALateRecordThatFailsIsMadeAtTheNextRequest) {
  ASSERT_NO_FATAL_FAILURE(StartWithMark());
  uint64_t fh = 0;
  FailEachStatement([&] { Getattr(kRootInode); },
                    [&] {
                      ASSERT_NO_FATAL_FAILURE(RefuseWrites(true));
                      Reply open;
                      std::tie(open, fh) = Open(f_, O_RDONLY);
                      ASSERT_EQ(open.error, 0);
                      ASSERT_NO_FATAL_FAILURE(RefuseWrites(false));
                    },
                    [&] {
                      EXPECT_EQ(Getattr(kRootInode).first.error, 0);
                      EXPECT_THAT(
                          HeldRow(f_),
                          IsOkAndHolds(Not(::testing::Eq(std::nullopt))));
                      EXPECT_THAT(RowSaysKnown(f_), IsOkAndHolds(false));
                      EXPECT_TRUE(MarkIsThere());
                      EXPECT_EQ(Release(f_, fh).error, 0);
                    });
}

// A disk that does not take the rows gets no mark for them.
TEST_F(FullCacheTest, RowsThatAreNotDurableGetNoMark) {
  ASSERT_NO_FATAL_FAILURE(StartWithMark());
  ASSERT_NO_FATAL_FAILURE(RefuseWrites(true));
  ASSERT_NO_FATAL_FAILURE(ReadThrough(f_, "f"));
  ASSERT_NO_FATAL_FAILURE(RefuseWrites(false));
  FsyncFailsFor() = WalInode();
  Getattr(kRootInode);
  FsyncFailsFor() = 0;
  EXPECT_FALSE(MarkIsThere());
}

// A start that cannot look for the mark (here its directory is none) does not
// go on: it cannot tell what to believe.
TEST_F(FullCacheTest, AStartThatCannotLookForTheMarkFails) {
  ASSERT_NO_FATAL_FAILURE(StartWithMark());
  ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  CacheMark nowhere(std::move(file), "db");
  MountFds mounts;
  Context ctx{.db = db_, .mounts = mounts, .rng = bitgen_};
  ctx.mark = &nowhere;
  ASSERT_THAT(SetNoAtime(mounts), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
  EXPECT_THAT(Startup(ctx, std::move(source), "boot", kMountId),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("looking for db-recorded")));
}

// More files than one request's end records: each request does some, and the
// mark waits for the last.
TEST_F(FullCacheTest, ManyLateRecordsAreSharedOutOverRequests) {
  // chosen: more than ReconcileUnmarked's kMostInOneRequest, less than twice.
  constexpr int kFiles = 100;
  for (int i = 0; i < kFiles; ++i) MakeOldFileAt(Path(absl::StrCat("many", i)));
  ASSERT_NO_FATAL_FAILURE(StartWithMark());
  std::vector<InodeId> ids;
  for (int i = 0; i < kFiles; ++i) {
    ASSERT_OK_AND_ASSIGN(InodeId id, Id(absl::StrCat("many", i)));
    ids.push_back(id);
  }
  ASSERT_NO_FATAL_FAILURE(RefuseWrites(true));
  absl::c_sort(ids);  // The order in which they are recorded.
  // One of the last, that ends before its row is written.
  InodeId ended = ids[kFiles - 2];
  uint64_t ended_fh = 0;
  for (InodeId id : ids) {
    auto [open, fh] = Open(id, O_RDONLY);
    ASSERT_EQ(open.error, 0);
    if (id == ended) ended_fh = fh;
  }
  ASSERT_NO_FATAL_FAILURE(RefuseWrites(false));
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_TRUE(ctx_.unmarked_holds->contains(ended));
  EXPECT_FALSE(MarkIsThere());
  EXPECT_EQ(Release(ended, ended_fh).error, 0);
  EXPECT_TRUE(NoneUnmarked());
  EXPECT_TRUE(MarkIsThere());
}

// Row F3061, what a dirty row needs before a sync point may clear it
// (schema.sql's dirty.needs; formal/writeback.tla, Needs).
class DirtyNeedsTest : public DeadConnectionTest {
 protected:
  // The generic way; the other schemes' tests set theirs.
  void SetUp() override {
    DeadConnectionTest::SetUp();
    scheme_ = SyncScheme::kEachObject;
  }
  // What `id`'s row needs, or no row.
  absl::StatusOr<std::optional<DirtyNeeds>> NeedsOf(InodeId id) {
    return NeedsIn(db_, id);
  }
  static auto Needs(DirtyNeeds needs) { return IsOkAndHolds(Optional(needs)); }
  InodeId MadeDir(std::string_view name) {
    auto [reply, id] = Mkdir(kRootInode, name);
    EXPECT_EQ(reply.error, 0) << name;
    return id;
  }
};

TEST_F(DirtyNeedsTest, ANewObjectNeedsItsDirectoryAlone) {
  Start();
  InodeId d = MadeDir("d");
  EXPECT_THAT(NeedsOf(d), Needs(DirtyNeeds::kCreated));
  EXPECT_THAT(NeedsOf(kRootInode), Needs(DirtyNeeds::kChanged));
  // What is made in it changes it.
  auto [reply, inner] = Mkdir(d, "inner");
  ASSERT_EQ(reply.error, 0);
  EXPECT_THAT(NeedsOf(inner), Needs(DirtyNeeds::kCreated));
  EXPECT_THAT(NeedsOf(d), Needs(DirtyNeeds::kChanged));
}

// A change right after the create, whose phase 1 finds the row durable and
// commits with no fsync of the cache (BeginMutation's fast path), says so in
// the row all the same: its directory's fsync brings the object as it was
// made (known_bugs/writeback_rename_leaves_created).
TEST_F(DirtyNeedsTest, AChangeRightAfterTheCreateNeedsTheObjectToo) {
  Start();
  InodeId chmodded = MadeDir("chmod");
  InodeId renamed = MadeDir("rename");
  InodeId tagged = MadeDir("setxattr");
  for (InodeId id : {chmodded, renamed, tagged}) {
    ASSERT_TRUE(ctx_.dirty.durable.contains(id));
    ASSERT_THAT(NeedsOf(id), Needs(DirtyNeeds::kCreated));
  }
  EXPECT_EQ(Chmod(chmodded, 0700).error, 0);
  EXPECT_EQ(Rename(kRootInode, "rename", kRootInode, "renamed").error, 0);
  EXPECT_EQ(Setxattr(tagged, "user.a", "1").error, 0);
  for (InodeId id : {chmodded, renamed, tagged}) {
    EXPECT_THAT(NeedsOf(id), Needs(DirtyNeeds::kChanged));
  }
}

TEST_F(DirtyNeedsTest, AFileOpenForWritingMayGrow) {
  MakeOldFile();
  Start();
  Created made = Create(kRootInode, "new", O_RDWR);
  ASSERT_EQ(made.reply.error, 0);
  EXPECT_THAT(NeedsOf(made.id), Needs(DirtyNeeds::kWritten));
  ASSERT_EQ(Release(made.id, made.fh).error, 0);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Chmod(f, 0600).error, 0);
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kChanged));
  OpenAndRelease(f, O_WRONLY);
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kWritten));
  // A later change leaves it what it was.
  ASSERT_EQ(Chmod(f, 0640).error, 0);
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kWritten));
}

// Row F3118: an NFS client that has let go of a file tells its fsync nothing of
// a COMMIT that failed, only a syncfs. So on NFS a sync point makes one after
// the fsyncs, and until it has succeeded no file's row goes.
class SyncPointOnNfsTest : public DirtyNeedsTest {
 protected:
  void SetUp() override {
    DirtyNeedsTest::SetUp();
    MakeOldFile();
    MakeOldFileAt(Path("g"));
    Start();
    ctx_.filesystem.syncfs_leaves_commits = true;
    ASSERT_OK_AND_ASSIGN(f_, Id("f"));
    ASSERT_OK_AND_ASSIGN(g_, Id("g"));
    observers_->Add(&calls_);
  }
  void TearDown() override {
    observers_->Remove(&calls_);
    DirtyNeedsTest::TearDown();
  }
  InodeId f_ = 0;
  InodeId g_ = 0;
  BackingCalls calls_;
};

TEST_F(SyncPointOnNfsTest, AFilesRowWaitsForASyncfs) {
  OpenAndRelease(f_, O_WRONLY);
  SyncfsHook() = [&] {
    EXPECT_THAT(NeedsOf(f_), Needs(DirtyNeeds::kWritten)) << "already gone";
  };
  calls_.calls.clear();
  EXPECT_THAT(SyncDirty(ctx_), IsOk());
  EXPECT_THAT(calls_.calls, AllOf(Contains("fsync"), Contains("syncfs")));
  EXPECT_FALSE(SyncfsHook()) << "no syncfs";
  EXPECT_THAT(NeedsOf(f_), IsOkAndHolds(std::nullopt));
}

TEST_F(SyncPointOnNfsTest, AFailureThatOnlyTheSyncfsHearsOfMarksTheFile) {
  OpenAndRelease(f_, O_WRONLY);
  SyncfsFailure() = EIO;
  EXPECT_EQ(ErrnoOf(SyncDirty(ctx_)), EIO);
  EXPECT_THAT(NeedsOf(f_), Needs(DirtyNeeds::kFailed));
  // It is told once: the next one's success says nothing of it.
  EXPECT_THAT(SyncDirty(ctx_), IsOk());
  EXPECT_THAT(NeedsOf(f_), Needs(DirtyNeeds::kFailed));
}

// What comes between a file's fsync and the end of the syncfs is in neither, be
// it of that file or of another.
TEST_F(SyncPointOnNfsTest, AChangeUnderTheSyncfsKeepsItsRow) {
  OpenAndRelease(f_, O_WRONLY);
  SyncfsHook() = [&] {
    OpenAndRelease(f_, O_WRONLY);
    OpenAndRelease(g_, O_WRONLY);
  };
  EXPECT_THAT(SyncDirty(ctx_), IsOk());
  EXPECT_THAT(NeedsOf(f_), Needs(DirtyNeeds::kWritten));
  EXPECT_THAT(NeedsOf(g_), Needs(DirtyNeeds::kWritten));
}

// The server makes a directory's change durable before it answers.
TEST_F(SyncPointOnNfsTest, DirectoriesAloneNeedNoSyncfs) {
  InodeId d = MadeDir("d");
  calls_.calls.clear();
  EXPECT_THAT(SyncDirty(ctx_), IsOk());
  EXPECT_THAT(calls_.calls, Not(Contains("syncfs")));
  EXPECT_THAT(NeedsOf(d), IsOkAndHolds(std::nullopt));
}

// Row F3025 (known_bugs/writeback_unseen_no_bit): a mapping may store to a
// written file until its last FORGET, so a change after a sync point has
// cleared its row makes a row that a write may have grown, whatever changed.
TEST_F(DirtyNeedsTest, AnyChangeOfAFileAMappingMayStoreToMayHideAGrowth) {
  MakeOldFile();
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  OpenAndRelease(f, O_WRONLY);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_THAT(NeedsOf(f), IsOkAndHolds(std::nullopt));
  ASSERT_EQ(Chmod(f, 0600).error, 0);
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kWritten));
  // Its last FORGET ends that.
  Forget(f, 1);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  ASSERT_EQ(Chmod(f, 0640).error, 0);
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kChanged));
}

// ... and the row that FORGET itself writes for a store it found.
TEST_F(DirtyNeedsTest, AnUnseenStoresRowMayHideAGrowth) {
  MakeOldFile();
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  OpenAndRelease(f, O_WRONLY);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  AppendToFile(Path("f"), "stored");
  Forget(f, 1);
  ASSERT_THAT(DirtyReason(f), IsOkAndHolds(Optional(std::string("store"))));
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kWritten));
}

// Nor does its directory's fsync bring the access time a read gave a new
// object since.
TEST_F(DirtyNeedsTest, AReadOfANewFileNeedsTheFileToo) {
  Start();
  InodeId d = MadeDir("d");
  ASSERT_THAT(MarkAtimeDirty(ctx_, d), IsOk());
  EXPECT_THAT(NeedsOf(d), Needs(DirtyNeeds::kChanged));
  EXPECT_THAT(DirtyReason(d), IsOkAndHolds(Optional(std::string("mutation"))));
}

// A row a listing inserts under a directory with a mutation's mark: dcfs did
// not see that object made.
TEST_F(DirtyNeedsTest, ARowAListingInsertsNeedsItsObject) {
  MakeOldFile();
  Start();
  ASSERT_EQ(Chmod(kRootInode, 0755).error, 0);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kChanged));
}

// A start that recovers forgets which directory holds a new object, not that
// its directory's fsync covers it.
TEST_F(DirtyNeedsTest, ARecoveredNewObjectNeedsItsDirectoryAlone) {
  Start();
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
  InodeId d = MadeDir("d");
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  ASSERT_THAT(StartRun(ctx_, "boot", kMountId), IsOk());
  EXPECT_THAT(NeedsOf(d), Needs(DirtyNeeds::kCreated));
  ASSERT_THAT(StartRun(ctx_, "another boot", kMountId), IsOk());
  EXPECT_THAT(NeedsOf(d), Needs(DirtyNeeds::kCreated));
}

// Every file a start keeps for a dead mount, which may still write it: one with
// a mutation's row, and one with a hold alone (RecoverDirty's dead-open rows).
TEST_F(DirtyNeedsTest, EveryFileADeadConnectionKeepsMayGrow) {
  MakeOldFileAt(Path("changed"));
  MakeOldFileAt(Path("held"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId changed, Id("changed"));
  ASSERT_OK_AND_ASSIGN(InodeId held, Id("held"));
  ASSERT_EQ(Chmod(changed, 0600).error, 0);
  ASSERT_THAT(NeedsOf(changed), Needs(DirtyNeeds::kChanged));
  ASSERT_THAT(MarkHeld(ctx_, held, sqlite3::Durability::kNormal), IsOk());
  ASSERT_THAT(RecoverDirty(ctx_, /*dead_open=*/true), IsOk());
  EXPECT_THAT(NeedsOf(changed), Needs(DirtyNeeds::kWritten));
  EXPECT_THAT(NeedsOf(held), Needs(DirtyNeeds::kWritten));
  ASSERT_THAT(db_.Exec("DELETE FROM held_inodes"), IsOk());
}

// The checker finds a file open for writing whose row says less.
TEST_F(DirtyNeedsTest, TheCheckerSeesAWritersRowThatSaysLess) {
  MakeOldFile();
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_WRONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(checker_->violations(), IsEmpty());
  ASSERT_THAT(db_.Exec("UPDATE dirty SET needs = 1"), IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(),
              Contains(HasSubstr("may grow with no request")));
  ASSERT_THAT(db_.Exec("UPDATE dirty SET needs = 2"), IsOk());
  EXPECT_EQ(Release(f, fh).error, 0);
}

// Row F3061: a sync point of fsyncs, the generic way (dcfs/sync_point.h;
// formal/writeback.tla). Whole points here, the session loop's part being
// that of fusewire's session_loop_test.
class SyncPointTest : public DirtyNeedsTest {
 protected:
  // The objects synced since the last call, in order.
  class Synced : public ProtocolEvents {
   public:
    void ObjectSyncing(Context & /*ctx*/, Ino id) override {
      ids.push_back(static_cast<InodeId>(id));
    }
    void SyncfsStarting(Context & /*ctx*/) override { ids.push_back(-1); }
    std::vector<InodeId> ids;
  };
  void Watch() { observers_->Add(&synced_); }
  void TearDown() override {
    observers_->Remove(&synced_);
    FsyncFailsFor() = 0;
    DirtyNeedsTest::TearDown();
  }
  std::vector<InodeId> TakeSynced() { return std::exchange(synced_.ids, {}); }

  // A whole sync point of every row there is now.
  void SyncAll() {
    SyncPoint point = PointOfAll();
    ASSERT_THAT(EndPoint(ctx_, point), IsOk());
  }
  SyncPoint PointOfAll() const {
    return SyncPoint({.mutation = ctx_.dirty.seq, .atime = ctx_.dirty.seq});
  }
  InodeId Look(std::string_view name) {
    auto [reply, entry] = Lookup(kRootInode, name);
    EXPECT_EQ(reply.error, 0) << name;
    return static_cast<InodeId>(entry.nodeid);
  }
  static ino_t InoOf(const std::string &path) {
    absl::StatusOr<struct stat> st = BackingFstatat(DirFd::Cwd(), path);
    EXPECT_THAT(st, IsOk());
    return st.ok() ? st->st_ino : 0;
  }
  // A file whose data was written and whose fsync is to fail: the bad disk.
  InodeId WrittenFileThatFails() {
    InodeId f = Look("f");
    OpenAndRelease(f, O_WRONLY);
    FsyncFailsFor() = InoOf(Path("f"));
    return f;
  }

 private:
  Synced synced_;
};

// The directories first; a new object goes with its directory's fsync, and a
// file has its own. No syncfs, which would write other programs' files.
TEST_F(SyncPointTest, OneFsyncAnObjectTheDirectoriesFirst) {
  MakeOldFile();
  Start();
  InodeId f = Look("f");
  ASSERT_EQ(Chmod(f, 0600).error, 0);
  InodeId d = MadeDir("d");
  auto [made, inner] = Mkdir(d, "inner");
  ASSERT_EQ(made.error, 0);
  Watch();
  SyncAll();
  EXPECT_THAT(TakeSynced(), ElementsAre(kRootInode, d, f));
  EXPECT_THAT(Dirty(), IsEmpty());
}

// ... however many new ones a directory holds.
TEST_F(SyncPointTest, ADirectorysFsyncCoversItsNewObjects) {
  Start();
  constexpr int kMany = 20;
  for (int i = 0; i < kMany; ++i) MadeDir(absl::StrCat("d", i));
  Watch();
  SyncAll();
  EXPECT_THAT(TakeSynced(), ElementsAre(kRootInode));
  EXPECT_THAT(Dirty(), IsEmpty());
}

// Requests are served between two steps, and the point holds nothing of an
// object meanwhile: here the file it would sync next is removed.
TEST_F(SyncPointTest, AnObjectGoneBetweenTwoStepsEndsNothing) {
  MakeOldFile();
  Start();
  InodeId f = Look("f");
  ASSERT_EQ(Chmod(f, 0600).error, 0);
  ASSERT_EQ(Chmod(kRootInode, 0755).error, 0);
  Watch();
  SyncPoint point = PointOfAll();
  ASSERT_THAT(point.Step(ctx_), IsOkAndHolds(true));
  ASSERT_THAT(TakeSynced(), ElementsAre(kRootInode));
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  Forget(f, 1);
  EXPECT_THAT(point.Step(ctx_), IsOkAndHolds(true));
  EXPECT_THAT(point.Step(ctx_), IsOkAndHolds(false));
  EXPECT_THAT(point.Step(ctx_), IsOkAndHolds(false)) << "it has ended";
  EXPECT_THAT(TakeSynced(), IsEmpty());
  // The unlink's row is newer than the point.
  EXPECT_THAT(Dirty(), ElementsAre(kRootInode));
}

// One that the backing filesystem no longer has fails nothing: the cache
// forgets it, and the next point takes its row.
TEST_F(SyncPointTest, AnObjectTheBackingNoLongerHasFailsNothing) {
  MakeOldFile();
  Start();
  InodeId f = Look("f");
  ASSERT_EQ(Chmod(f, 0700).error, 0);
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  Watch();
  EXPECT_THAT(SyncDirty(ctx_), IsOk());
  EXPECT_THAT(TakeSynced(), IsEmpty());
  EXPECT_THAT(Dirty(), Contains(f));
  SyncAll();
  EXPECT_THAT(Dirty(), Not(Contains(f)));
}

// So with a directory whose names a start forgot and whose handle reaches
// another object now, which is asked for its parent before its fsync.
TEST_F(SyncPointTest, AReplacedDirectoryFailsNothing) {
  Start();
  InodeId d = MadeDir("d");
  SyncAll();
  ASSERT_EQ(Chmod(d, 0700).error, 0);
  ASSERT_THAT(db_.Exec("UPDATE dentries SET state = 'unknown', inode = NULL"),
              IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, d));
  FakeInodeNumbers()[attr.backing_ino] = attr.backing_ino + 1;
  Watch();
  EXPECT_THAT(SyncDirty(ctx_), IsOk());
  EXPECT_THAT(TakeSynced(), IsEmpty());
  EXPECT_THAT(GetAttr(ctx_, d), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(Dirty(), IsEmpty());
}

// A damaged cache may say that two directories each hold the other: a point
// ends all the same, and syncs neither.
TEST_F(SyncPointTest, NamesThatFormALoopEndThePoint) {
  Start();
  InodeId d = MadeDir("d");
  auto [made, inner] = Mkdir(d, "inner");
  ASSERT_EQ(made.error, 0);
  SyncAll();
  for (InodeId id : {d, inner}) ASSERT_EQ(Chmod(id, 0700).error, 0);
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE dentries SET parent = ", inner,
                                    " WHERE inode = ", d)),
              IsOk());
  Watch();
  SyncAll();
  EXPECT_THAT(TakeSynced(), IsEmpty());
  EXPECT_THAT(Dirty(), UnorderedElementsAre(d, inner));
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE dentries SET parent = ", kRootInode,
                                    " WHERE inode = ", d)),
              IsOk());
}

// fsync(2) makes no name durable, so a file whose directory is still dirty
// keeps its row (known_bugs/writeback_name_not_durable).
TEST_F(SyncPointTest, AFileWaitsForTheDirectoryThatHoldsIt) {
  MakeOldFile();
  Start();
  InodeId f = Look("f");
  ASSERT_EQ(Chmod(f, 0600).error, 0);
  SyncPoint point = PointOfAll();
  SyncPoint again = point;
  MadeDir("younger");
  Watch();
  EXPECT_THAT(point.Step(ctx_), IsOkAndHolds(false));
  EXPECT_THAT(TakeSynced(), IsEmpty());
  EXPECT_THAT(Dirty(), ::testing::IsSupersetOf({kRootInode, f}));

  // One that dcfs knows no name of waits for every directory.
  ASSERT_THAT(db_.Exec("UPDATE dentries SET state = 'unknown', inode = NULL"),
              IsOk());
  EXPECT_THAT(again.Step(ctx_), IsOkAndHolds(false));
  EXPECT_THAT(TakeSynced(), IsEmpty());
  SyncAll();
  EXPECT_THAT(TakeSynced(), ::testing::Contains(f));
  EXPECT_THAT(Dirty(), IsEmpty());
}

// ... one too whose fsync has failed, in the point, whatever directory is
// synced after it, or a program's own while the point is under way.
TEST_F(SyncPointTest, AFileWithNoKnownNameWaitsForADirectoryThatFailed) {
  MakeOldFile();
  Start();
  InodeId f = Look("f");
  InodeId first = MadeDir("first");
  InodeId second = MadeDir("second");
  auto change = [&test = *this, f, first] {
    for (InodeId id : {kRootInode, f, first}) {
      ASSERT_EQ(test.Chmod(id, 0700).error, 0);
    }
    ASSERT_THAT(
        test.db_.Exec(absl::StrCat("UPDATE dentries SET state = 'unknown', "
                                   "inode = NULL WHERE inode = ",
                                   f)),
        IsOk());
  };
  SyncAll();
  ASSERT_NO_FATAL_FAILURE(change());
  Watch();
  SyncPoint point = PointOfAll();
  ASSERT_THAT(point.Step(ctx_), IsOkAndHolds(true));
  ASSERT_THAT(TakeSynced(), ElementsAre(kRootInode));
  ASSERT_THAT(MarkSyncFailed(ctx_, second, EIO), IsOk());
  ASSERT_THAT(EndPoint(ctx_, point), IsOk());
  EXPECT_THAT(TakeSynced(), ElementsAre(first));
  EXPECT_THAT(Dirty(), UnorderedElementsAre(f, second));

  // Another boot shows what the disk has.
  ASSERT_THAT(ReviseNeeds(ctx_, LastRun::kAnotherBoot, /*same_instance=*/false),
              IsOk());
  SyncAll();
  ASSERT_THAT(Dirty(), IsEmpty());
  ASSERT_NO_FATAL_FAILURE(change());
  ASSERT_EQ(Chmod(second, 0700).error, 0);
  TakeSynced();
  FsyncFailsFor() = InoOf(Path("first"));
  EXPECT_THAT(GetErrnoFromStatus(SyncDirty(ctx_)), IsOkAndHolds(EIO));
  EXPECT_THAT(TakeSynced(), ElementsAre(kRootInode, first, second));
  EXPECT_THAT(Dirty(), UnorderedElementsAre(f, first));
}

// So does a directory, whose own fsync does not make its name durable either;
// the one above goes first, so that one point clears a chain of them. A
// directory that dcfs knows no name of, as after a crash, says which that is.
TEST_F(SyncPointTest, ADirectoryWaitsForTheDirectoryThatHoldsIt) {
  Start();
  InodeId from = MadeDir("from");
  auto [made, moved] = Mkdir(from, "moved");
  ASSERT_EQ(made.error, 0);
  InodeId to = MadeDir("to");
  auto [below_reply, below] = Mkdir(moved, "below");
  ASSERT_EQ(below_reply.error, 0);
  ASSERT_LT(moved, to);
  SyncAll();
  Watch();
  for (bool known : {true, false}) {
    SCOPED_TRACE(known);
    InodeId source = known ? from : to;
    InodeId target = known ? to : from;
    ASSERT_EQ(Rename(source, "moved", target, "moved").error, 0);
    ASSERT_EQ(Chmod(below, known ? 0700 : 0750).error, 0);
    if (!known) {
      ASSERT_THAT(
          db_.Exec("UPDATE dentries SET state = 'unknown', inode = NULL"),
          IsOk());
    }
    SyncAll();
    std::vector<InodeId> synced = TakeSynced();
    EXPECT_THAT(synced, UnorderedElementsAre(from, to, moved, below));
    auto at = [&synced](InodeId id) { return absl::c_find(synced, id); };
    EXPECT_LT(at(target), at(moved));
    EXPECT_LT(at(moved), at(below));
    EXPECT_THAT(Dirty(), IsEmpty());
  }
}

// ... and keeps its row if it cannot say.
TEST_F(SyncPointTest, ADirectoryThatCannotSayItsParentWaits) {
  Start();
  InodeId d = MadeDir("d");
  SyncAll();
  ASSERT_EQ(Chmod(d, 0700).error, 0);
  ASSERT_THAT(db_.Exec("UPDATE dentries SET state = 'unknown', inode = NULL"),
              IsOk());
  OpenatFailsOf() = "..";
  Watch();
  EXPECT_THAT(GetErrnoFromStatus(SyncDirty(ctx_)), IsOkAndHolds(EIO));
  OpenatFailsOf() = {};
  EXPECT_THAT(TakeSynced(), IsEmpty());
  EXPECT_THAT(Dirty(), ElementsAre(d));
  SyncAll();
  EXPECT_THAT(Dirty(), IsEmpty());
}

// What comes into a directory once a point has synced it makes no name that
// was there before less durable: a directory that something always comes into
// keeps no file waiting. A name that itself came after the fsync does wait
// (known_bugs/writeback_moved_in_point).
TEST_F(SyncPointTest, ABusyDirectoryKeepsNoOtherObjectWaiting) {
  MakeOldFile();
  MakeOldFileAt(Path("g"));
  Start();
  InodeId f = Look("f");
  InodeId g = Look("g");
  InodeId d = MadeDir("d");
  SyncAll();
  ASSERT_EQ(Chmod(kRootInode, 0755).error, 0);
  for (InodeId id : {f, g, d}) ASSERT_EQ(Chmod(id, 0700).error, 0);
  Watch();
  SyncPoint point = PointOfAll();
  ASSERT_THAT(point.Step(ctx_), IsOkAndHolds(true));
  ASSERT_THAT(TakeSynced(), ElementsAre(kRootInode));
  MadeDir("new");
  ASSERT_EQ(Rename(kRootInode, "g", kRootInode, "moved").error, 0);
  ASSERT_THAT(EndPoint(ctx_, point), IsOk());
  EXPECT_THAT(TakeSynced(), ElementsAre(d, f));
  EXPECT_THAT(NeedsOf(f), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(NeedsOf(d), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(NeedsOf(g), Needs(DirtyNeeds::kChanged));
}

// Nor does a directory whose access time alone has changed, a row that waits
// for hours.
TEST_F(SyncPointTest, AReadDirectoryKeepsNoObjectWaiting) {
  MakeOldFile();
  Start();
  InodeId f = Look("f");
  SyncAll();
  ASSERT_THAT(MarkAtimeDirty(ctx_, kRootInode), IsOk());
  ASSERT_EQ(Chmod(f, 0600).error, 0);
  Watch();
  SyncPoint point({.mutation = ctx_.dirty.seq, .atime = 0});
  EXPECT_THAT(point.Step(ctx_), IsOkAndHolds(true));
  EXPECT_THAT(TakeSynced(), ElementsAre(f));
}

// An object that always fails keeps its own row, and those of the objects
// whose names it holds, and is tried once a point, not once for each of them.
// It ends the point only if the whole filesystem has stopped.
TEST_F(SyncPointTest, AnObjectThatFailsIsPassed) {
  MakeOldFile();
  Start();
  InodeId f = Look("f");
  InodeId bad = MadeDir("bad");
  std::vector<InodeId> expected = {bad};
  for (std::string_view name : {"a", "b"}) {
    auto [reply, below] = Mkdir(bad, name);
    ASSERT_EQ(reply.error, 0);
    ASSERT_EQ(Chmod(below, 0700).error, 0);
    expected.push_back(below);
  }
  ASSERT_EQ(Chmod(f, 0600).error, 0);
  FsyncFailsFor() = InoOf(Path("bad"));
  Watch();
  EXPECT_THAT(GetErrnoFromStatus(SyncDirty(ctx_)), IsOkAndHolds(EIO));
  EXPECT_THAT(TakeSynced(), ElementsAre(kRootInode, bad, f));
  EXPECT_THAT(Dirty(), ::testing::UnorderedElementsAreArray(expected));

  ASSERT_EQ(Chmod(f, 0640).error, 0);
  StatvfsReadOnly() = true;
  EXPECT_THAT(PointOfAll().Step(ctx_), Not(IsOk()));
  StatvfsReadOnly() = false;
}

// A file open for writing keeps its row, and is not synced: the kernel may
// write to it with no request.
TEST_F(SyncPointTest, AFileOpenForWritingIsLeftAlone) {
  MakeOldFile();
  Start();
  InodeId f = Look("f");
  auto [open, fh] = Open(f, O_WRONLY);
  ASSERT_EQ(open.error, 0);
  Watch();
  SyncAll();
  EXPECT_THAT(TakeSynced(), IsEmpty());
  EXPECT_THAT(Dirty(), ElementsAre(f));
  ASSERT_EQ(Release(f, fh).error, 0);
  SyncAll();
  EXPECT_THAT(TakeSynced(), ElementsAre(f));
  EXPECT_THAT(Dirty(), IsEmpty());
}

// A hidden name of a removed file keeps the rows of its directory and of the
// file: a crash would leave what they say wrong. They drive no point meanwhile.
TEST_F(SyncPointTest, WhatHasAHiddenNameKeepsItsRow) {
  for (std::string_view name : {"d", "e"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(name), 0755), IsOk());
  }
  WriteFile(Path("d/f"));
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("d/f"), DirFd::Cwd(), Path("e/f"), 0),
      IsOk());
  Start();
  HideRemovedFiles();
  InodeId dir = Look("d");
  InodeId file = static_cast<InodeId>(Lookup(dir, "f").second.nodeid);
  auto [open, fh] = Open(file, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Unlink(dir, "f").error, 0);
  SyncAll();
  EXPECT_THAT(Dirty(), ElementsAre(dir, file));
  EXPECT_FALSE(ctx_.dirty.any);

  ASSERT_EQ(Release(file, fh).error, 0);
  Forget(file, LookupsHeld(fs_->bookkeeping(), file));
  SyncAll();
  EXPECT_THAT(Dirty(), ElementsAre(dir, file));
  // The hidden name goes with the next change.
  ASSERT_EQ(Mkdir(dir, "made").first.error, 0);
  SyncAll();
  EXPECT_THAT(Dirty(), IsEmpty());
}

// What cannot be fsynced: its directory's fsync covers its create, not a
// change since, whose row stays until a program's own sync
// (limitations/writeback_unsyncable_row; known_bugs/
// writeback_dir_covers_unsyncable).
TEST_F(SyncPointTest, AChangedSymlinkWaitsForAProgramsSync) {
  scheme_ = SyncScheme::kEachObjectAndAsk;
  Start();
  ASSERT_EQ(Send(FUSE_SYMLINK, static_cast<uint64_t>(kRootInode),
                 NameBody("link") + NameBody("target"))
                .error,
            0);
  InodeId link = Look("link");
  Watch();
  SyncAll();
  EXPECT_THAT(TakeSynced(), ElementsAre(kRootInode));
  ASSERT_THAT(Dirty(), IsEmpty());
  ASSERT_EQ(Rename(kRootInode, "link", kRootInode, "renamed").error, 0);
  SyncAll();
  EXPECT_THAT(TakeSynced(), ElementsAre(kRootInode));
  EXPECT_THAT(Dirty(), ElementsAre(link));
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(Dirty(), IsEmpty());
}

// A new object whose directory dcfs cannot name: a start forgot the names of
// the directory and carried the object's row. It needs its own fsync
// (known_bugs/writeback_holder_unknown), once no directory is dirty.
TEST_F(SyncPointTest, ANewObjectOfAnUnknownDirectoryIsSyncedItself) {
  Start();
  InodeId d = MadeDir("d");
  ASSERT_THAT(db_.Exec("UPDATE dentries SET state = 'unknown', inode = NULL"),
              IsOk());
  Watch();
  SyncAll();
  EXPECT_THAT(TakeSynced(), ElementsAre(kRootInode, d));
  EXPECT_THAT(Dirty(), IsEmpty());
}

// The names of such a file are found durable by asking for every directory. The
// answer holds for no file that changed its name during the point.
TEST_F(SyncPointTest, AFileMovedDuringThePointWaitsWhateverWasAskedBefore) {
  MakeOldFile();
  MakeOldFileAt(Path("g"));
  Start();
  InodeId f = Look("f");
  InodeId g = Look("g");
  // A point takes them in this order.
  InodeId unnamed = std::min(f, g);
  InodeId moved = std::max(f, g);
  std::string_view name = moved == f ? "f" : "g";
  InodeId d = MadeDir("d");
  SyncAll();
  ASSERT_EQ(Chmod(f, 0600).error, 0);
  ASSERT_EQ(Chmod(g, 0600).error, 0);
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE dentries SET state = 'unknown', "
                                    "inode = NULL WHERE inode = ",
                                    unnamed)),
              IsOk());
  Watch();
  SyncPoint point = PointOfAll();
  ASSERT_THAT(point.Step(ctx_), IsOkAndHolds(true));
  ASSERT_THAT(TakeSynced(), ElementsAre(unnamed));
  // A rename whose new name the cache cannot record.
  for (std::string_view change : {"INSERT", "UPDATE"}) {
    ASSERT_THAT(db_.Exec(absl::StrCat(
                    "CREATE TEMP TRIGGER no_name_", change, " BEFORE ", change,
                    " ON dentries WHEN NEW.state = 'present' BEGIN "
                    "SELECT RAISE(ABORT, 'refused'); END")),
                IsOk());
  }
  ASSERT_EQ(Rename(kRootInode, name, d, name).error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_name_INSERT"), IsOk());
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_name_UPDATE"), IsOk());
  ASSERT_THAT(EndPoint(ctx_, point), IsOk());
  EXPECT_THAT(TakeSynced(), IsEmpty());
  EXPECT_THAT(Dirty(), UnorderedElementsAre(kRootInode, d, moved));
}

// Requests wait for a step, so one looks at a bounded number of rows, those
// that have to wait too, and clears no more.
TEST_F(SyncPointTest, AStepLooksAtABoundedNumberOfRows) {
  Start();
  constexpr int kMany = 300;  // chosen: more than one step's share
  std::vector<InodeId> made;
  made.reserve(kMany);
  for (int i = 0; i < kMany; ++i) {
    made.push_back(MadeDir(absl::StrCat("d", i)));
  }
  Watch();
  SyncPoint point = PointOfAll();
  ASSERT_THAT(point.Step(ctx_), IsOkAndHolds(true));
  ASSERT_THAT(TakeSynced(), ElementsAre(kRootInode));
  ASSERT_THAT(point.Step(ctx_), IsOkAndHolds(true));
  EXPECT_THAT(Dirty(), Not(IsEmpty()));
  ASSERT_THAT(EndPoint(ctx_, point), IsOk());
  EXPECT_THAT(TakeSynced(), IsEmpty());
  EXPECT_THAT(Dirty(), IsEmpty());
}

// ... but one step passes many that wait: a step for each would keep the daemon
// busy after every request.
TEST_F(SyncPointTest, AStepPassesManyRowsThatWait) {
  constexpr int kMany = 20;  // Chosen: more than the looks of a step.
  for (int i = 0; i < kMany; ++i) MakeOldFileAt(Path(absl::StrCat("f", i)));
  Start();
  for (int i = 0; i < kMany; ++i) {
    ASSERT_EQ(Chmod(Look(absl::StrCat("f", i)), 0600).error, 0);
  }
  SyncPoint point = PointOfAll();
  MadeDir("younger");
  Watch();
  EXPECT_THAT(point.Step(ctx_), IsOkAndHolds(false));
  EXPECT_THAT(TakeSynced(), IsEmpty());
  EXPECT_THAT(Dirty(), SizeIs(kMany + 2));
}

// A row that outlived its inode stands for nothing.
TEST_F(SyncPointTest, ARowWithNoInodeGoesWithNoFsync) {
  Start();
  constexpr InodeId kNone = InodeId{1} << 30;
  ASSERT_THAT(MarkDirty(ctx_, std::vector<InodeId>{kNone}), IsOk());
  Watch();
  SyncAll();
  EXPECT_THAT(TakeSynced(), IsEmpty());
  EXPECT_THAT(Dirty(), IsEmpty());
}

// The kernel says once that a file's data could not be written: the row stays
// whatever a later fsync answers (known_bugs/writeback_failed_forgotten), over
// an orderly stop and start too (known_bugs/writeback_failed_in_memory), and
// drives no point. The point goes on past it. Another mount of SOURCE may show
// the same superblock (known_bugs/writeback_remount_trusted); another boot
// shows what the disk has.
TEST_F(SyncPointTest, AFileWhoseDataFailedKeepsItsRow) {
  MakeOldFile();
  MakeOldFileAt(Path("g"));
  Start();
  InodeId f = WrittenFileThatFails();
  InodeId g = Look("g");
  ASSERT_EQ(Chmod(g, 0600).error, 0);
  Watch();
  SyncPoint point = PointOfAll();
  EXPECT_THAT(point.Step(ctx_), IsOkAndHolds(true));
  EXPECT_THAT(point.Step(ctx_), IsOkAndHolds(true));
  EXPECT_THAT(point.Step(ctx_), IsOkAndHolds(false));
  EXPECT_THAT(point.object_failure(), StatusIs(absl::StatusCode::kUnknown));
  EXPECT_THAT(TakeSynced(), UnorderedElementsAre(f, g));
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kFailed));
  EXPECT_THAT(Dirty(), ElementsAre(f));

  FsyncFailsFor() = 0;
  ASSERT_EQ(Chmod(f, 0600).error, 0);
  SyncAll();
  EXPECT_THAT(TakeSynced(), IsEmpty());
  EXPECT_FALSE(ctx_.dirty.any);
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kFailed));

  Forget(f, 1);
  ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ASSERT_THAT(StartRun(ctx_, "boot", kMountId), IsOk());
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kFailed));
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ASSERT_THAT(StartRun(ctx_, "boot", kMountId + 1), IsOk());
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kFailed));
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ASSERT_THAT(StartRun(ctx_, "another boot", kMountId), IsOk());
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kChanged));
}

// So does one whose failure a program's FSYNC was told of: dcfs's own would
// be told nothing.
TEST_F(SyncPointTest, AProgramsFailedFsyncMarksTheFile) {
  MakeOldFile();
  Start();
  InodeId f = Look("f");
  auto [open, fh] = Open(f, O_WRONLY);
  ASSERT_EQ(open.error, 0);
  FsyncFailsFor() = InoOf(Path("f"));
  EXPECT_EQ(Fsync(f, fh).error, -EIO);
  FsyncFailsFor() = 0;
  EXPECT_EQ(Fsync(f, fh).error, 0) << "it was told";
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kFailed));
  ASSERT_EQ(Release(f, fh).error, 0);
  SyncAll();
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kFailed));
}

// The failure is the object's: a file that got the inode number, and with it
// the nodeid, of one whose data failed has none, while the same file, whose row
// was dropped and is read again, still has (cache::StartClean).
TEST_F(SyncPointTest, AFileWithTheNumberOfAFailedOneHasNotFailed) {
  MakeOldFile();
  MakeOldFileAt(Path("g"));
  Start();
  InodeId f = Look("f");
  InodeId g = Look("g");
  for (InodeId id : {f, g}) {
    ASSERT_THAT(MarkSyncFailed(ctx_, id, EIO), IsOk());
    Forget(id, 1);
    ASSERT_THAT(DeleteInode(ctx_, id), IsOk());
  }
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  MakeOldFile();
  ASSERT_EQ(Look("f"), f) << "ext4 reuses the freed inode number";
  ASSERT_EQ(Look("g"), g);
  EXPECT_THAT(NeedsOf(g), Needs(DirtyNeeds::kFailed));
  for (auto [id, told] : {std::pair(f, 0), std::pair(g, -EIO)}) {
    auto [open, fh] = Open(id, O_WRONLY);
    ASSERT_EQ(open.error, 0);
    EXPECT_EQ(Fsync(id, fh).error, told);
    EXPECT_EQ(Release(id, fh).error, 0);
  }
  EXPECT_THAT(NeedsOf(f), Not(Needs(DirtyNeeds::kFailed)));
}

// The opens of a file share one backing descriptor, which the kernel tells once
// of data it could not write; and dcfs's own sync may be the one told. Each
// open is told as if it had its own (WriteError): every one there was, and a
// later one if nobody has been told by then; after a stop and a start too, but
// not over another boot or another mount of the source, which have forgotten as
// well.
TEST_F(SyncPointTest, EveryOpenIsToldOnceOfDataThatWasNotWritten) {
  MakeOldFile();
  Start();
  InodeId f = Look("f");
  auto [open, one] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  auto [again, other] = Open(f, O_RDONLY);
  ASSERT_EQ(again.error, 0);
  FsyncFailsFor() = InoOf(Path("f"));
  EXPECT_EQ(Fsync(f, one).error, -EIO);
  FsyncFailsFor() = 0;
  auto [later, late] = Open(f, O_RDONLY);
  ASSERT_EQ(later.error, 0);
  EXPECT_EQ(Fsync(f, other).error, -EIO);
  for (uint64_t fh : {one, other, late}) {
    EXPECT_EQ(Fsync(f, fh).error, 0);
    EXPECT_EQ(ctx_.dirty.write_errors.size(), 1);
    EXPECT_EQ(Release(f, fh).error, 0);
  }
  EXPECT_TRUE(ctx_.dirty.write_errors.empty()) << "nobody left to tell";

  // Told to dcfs, before the open.
  ASSERT_THAT(MarkSyncFailed(ctx_, f, ENOSPC), IsOk());
  auto [reopen, after] = Open(f, O_RDONLY);
  ASSERT_EQ(reopen.error, 0);
  EXPECT_EQ(Fsync(f, after).error, -ENOSPC);
  EXPECT_EQ(Fsync(f, after).error, 0);
  EXPECT_EQ(Release(f, after).error, 0);

  auto told_after_a_start =
      [&ctx = ctx_, f](std::string_view boot,
                       uint64_t mount_id = kMountId) -> absl::StatusOr<int> {
    RETURN_IF_ERROR(FinishRun(ctx));
    RETURN_IF_ERROR(StartRun(ctx, boot, mount_id).status());
    uint64_t seen = SampleWriteError(ctx, f);
    return TellWriteError(ctx, f, seen);
  };
  Forget(f, 1);
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
  EXPECT_THAT(told_after_a_start("boot"), IsOkAndHolds(0));
  ASSERT_THAT(MarkSyncFailed(ctx_, f, ENOSPC), IsOk());
  EXPECT_THAT(told_after_a_start("boot"), IsOkAndHolds(ENOSPC));
  EXPECT_THAT(told_after_a_start("boot"), IsOkAndHolds(0));
  ASSERT_THAT(MarkSyncFailed(ctx_, f, EIO), IsOk());
  EXPECT_THAT(told_after_a_start("boot", kMountId + 1), IsOkAndHolds(0));
  ASSERT_THAT(MarkSyncFailed(ctx_, f, EIO), IsOk());
  EXPECT_THAT(told_after_a_start("another boot", kMountId + 1),
              IsOkAndHolds(0));
}

// The kernel follows a write on an O_SYNC or O_DSYNC open with an FSYNC, and a
// copy_file_range or an fallocate with none, nor says that they need one: dcfs
// syncs the file before it answers, and only then (row F3087).
TEST_F(SyncPointTest, ACopyOrAnAllocationOnASyncOpenIsSynced) {
  constexpr off_t kLength = 4096;
  MakeOldFile();
  AppendToFile(Path("f"), "copied");
  MakeOldFileAt(Path("g"));
  Start();
  InodeId f = Look("f");
  InodeId g = Look("g");
  ino_t g_ino = InoOf(Path("g"));
  struct Case {
    int in = O_RDONLY;
    int out = O_WRONLY;
    int fsyncs = 0;
    int fdatasyncs = 0;
  };
  std::vector<Case> cases = {
      {},
      {.out = O_WRONLY | O_DSYNC, .fdatasyncs = 1},
      {.out = O_WRONLY | O_SYNC, .fsyncs = 1},
      {.in = O_RDONLY | O_SYNC, .fsyncs = 1},
  };
  for (const Case &c : cases) {
    SCOPED_TRACE(absl::StrCat("open flags ", c.in, " and ", c.out));
    auto [in, in_fh] = Open(f, c.in);
    ASSERT_EQ(in.error, 0);
    auto [out, out_fh] = Open(g, c.out);
    ASSERT_EQ(out.error, 0);
    for (bool copies : {true, false}) {
      SCOPED_TRACE(copies ? "copy_file_range" : "fallocate");
      Syncs() = {};
      Syncs().recording = true;
      if (copies) {
        EXPECT_GT(CopyFileRange(f, in_fh, g, out_fh, kLength), 0);
      } else {
        EXPECT_EQ(Fallocate(g, out_fh, 0, 0, kLength).error, 0);
      }
      // (An allocation has no source.)
      bool synced = copies || c.in == O_RDONLY;
      EXPECT_EQ(absl::c_count(Syncs().fsync, g_ino), synced ? c.fsyncs : 0);
      EXPECT_EQ(absl::c_count(Syncs().fdatasync, g_ino),
                synced ? c.fdatasyncs : 0);
      Syncs() = {};
    }
    // At the source's end there is nothing to copy, and the kernel natively
    // returns before the filesystem could sync (fs/read_write.c:
    // vfs_copy_file_range): so no disk is woken for it.
    Syncs().recording = true;
    EXPECT_EQ(CopyFileRange(f, in_fh, g, out_fh, kLength, 0, 0,
                            /*off_in=*/kLength),
              0);
    EXPECT_THAT(Syncs().fsync, Not(Contains(g_ino)));
    EXPECT_THAT(Syncs().fdatasync, Not(Contains(g_ino)));
    Syncs() = {};
    ASSERT_EQ(Release(f, in_fh).error, 0);
    ASSERT_EQ(Release(g, out_fh).error, 0);
  }
}

// Neither syncs for an open that dcfs has not: no kernel names one.
TEST_F(SyncPointTest, AnFsyncOrAnAllocationOfAnUnknownOpenIsRefused) {
  constexpr uint64_t kUnknownHandle = 999;
  MakeOldFile();
  Start();
  InodeId f = Look("f");
  auto [open, fh] = Open(f, O_WRONLY | O_SYNC);
  ASSERT_EQ(open.error, 0);
  int internal = -StatusToErrno(absl::InternalError("RET_CHECK"));
  EXPECT_EQ(Fsync(f, kUnknownHandle).error, internal);
  EXPECT_EQ(Fallocate(f, kUnknownHandle, 0, 0, 1).error, internal);
  ASSERT_EQ(Release(f, fh).error, 0);
}

// If that sync fails so does the call, and its open has been told; the others
// are told by their own fsync, and the file's row stays.
TEST_F(SyncPointTest, AFailedSyncOfACopyOrAnAllocationIsTheCallsError) {
  constexpr off_t kLength = 4096;
  MakeOldFile();
  AppendToFile(Path("f"), "copied");
  for (std::string_view name : {"copy", "allocation"}) {
    MakeOldFileAt(Path(name));
  }
  Start();
  InodeId f = Look("f");
  auto [in, in_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(in.error, 0);
  for (std::string_view name : {"copy", "allocation"}) {
    SCOPED_TRACE(name);
    InodeId id = Look(name);
    auto [out, out_fh] = Open(id, O_WRONLY | O_SYNC);
    ASSERT_EQ(out.error, 0);
    auto [open, other] = Open(id, O_RDONLY);
    ASSERT_EQ(open.error, 0);
    FsyncFailsFor() = InoOf(Path(name));
    if (name == "copy") {
      EXPECT_EQ(CopyFileRange(f, in_fh, id, out_fh, kLength), -EIO);
    } else {
      EXPECT_EQ(Fallocate(id, out_fh, 0, 0, kLength).error, -EIO);
    }
    FsyncFailsFor() = 0;
    EXPECT_THAT(NeedsOf(id), Needs(DirtyNeeds::kFailed));
    EXPECT_EQ(Fsync(id, out_fh).error, 0) << "it was told";
    EXPECT_EQ(Fsync(id, other).error, -EIO);
    EXPECT_EQ(Fsync(id, other).error, 0);
    ASSERT_EQ(Release(id, out_fh).error, 0);
    ASSERT_EQ(Release(id, other).error, 0);
  }
  ASSERT_EQ(Release(f, in_fh).error, 0);
}

// A removed file has no row to mark: its opens are told all the same.
TEST_F(SyncPointTest, AFailedFsyncOfARemovedFileLeavesNoRow) {
  MakeOldFile();
  Start();
  InodeId f = Look("f");
  ino_t ino = InoOf(Path("f"));
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(f));
  auto [open, one] = Open(f, O_WRONLY);
  ASSERT_EQ(open.error, 0);
  auto [again, other] = Open(f, O_RDONLY);
  ASSERT_EQ(again.error, 0);
  FsyncFailsFor() = ino;
  EXPECT_EQ(Fsync(f, one).error, -EIO);
  FsyncFailsFor() = 0;
  EXPECT_EQ(Fsync(f, one).error, 0);
  EXPECT_EQ(Fsync(f, other).error, -EIO);
  EXPECT_THAT(NeedsOf(f), Not(Needs(DirtyNeeds::kFailed)));
  ASSERT_EQ(Release(f, one).error, 0);
  ASSERT_EQ(Release(f, other).error, 0);
}

// ... or by the next open's, if the last to close it asked for no fsync.
TEST_F(SyncPointTest, AFailureNobodyAskedAboutOutlivesTheLastClose) {
  MakeOldFile();
  Start();
  InodeId f = Look("f");
  for (int expected : {-EIO, 0}) {
    auto [open, fh] = Open(f, O_RDONLY);
    ASSERT_EQ(open.error, 0);
    if (expected != 0) {
      ASSERT_THAT(MarkSyncFailed(ctx_, f, EIO), IsOk());
      ASSERT_EQ(Release(f, fh).error, 0);
      std::tie(open, fh) = Open(f, O_RDONLY);
      ASSERT_EQ(open.error, 0);
    }
    EXPECT_EQ(Fsync(f, fh).error, expected);
    ASSERT_EQ(Release(f, fh).error, 0);
  }
}

// The last close of a file that has no name and no row any more, opened once
// more through /proc, leaves nobody to tell, and no row.
TEST_F(SyncPointTest, ARemovedFilesLastCloseKeepsNoFailure) {
  MakeOldFile();
  Start();
  InodeId f = Look("f");
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(f));
  auto [open, fh] = Open(f, O_WRONLY);
  ASSERT_EQ(open.error, 0);
  UnheardErrorAtCall() = 1;
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_EQ(UnheardErrorAtCall(), 0);
  EXPECT_TRUE(ctx_.dirty.write_errors.empty());
  SyncAll();
  EXPECT_THAT(Dirty(), Not(Contains(f))) << "a failed one would stay";
}

// The last release's own statx may be what sends the data, over NFS
// (fs/nfs/inode.c:nfs_getattr, Linux v6.18: a store through a mapping, after
// the last close(2)): a failure that it meets is heard too.
TEST_F(SyncPointTest, AFailureThatTheLastReleasesStatxMeetsIsHeard) {
  MakeOldFile();
  Start();
  InodeId f = Look("f");
  auto [open, fh] = Open(f, O_WRONLY);
  ASSERT_EQ(open.error, 0);
  StatxHook() = [] { UnheardErrorAtCall() = 1; };
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_EQ(std::exchange(UnheardErrorAtCall(), 0), 0);
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kFailed));
}

// ... by a sync point that ran before the program's fsync.
TEST_F(SyncPointTest, AFailureASyncPointHeardOfIsToldToAProgram) {
  MakeOldFile();
  Start();
  InodeId f = WrittenFileThatFails();
  EXPECT_THAT(GetErrnoFromStatus(SyncDirty(ctx_)), IsOkAndHolds(EIO));
  FsyncFailsFor() = 0;
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  EXPECT_EQ(Fsync(f, fh).error, -EIO);
  EXPECT_EQ(Fsync(f, fh).error, 0);
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kFailed));
  ASSERT_EQ(Release(f, fh).error, 0);
}

// A daemon that died may have done so between the failure and the mark
// (known_bugs/writeback_crash_forgets_failed), of a row an orderly stop had
// carried and of a file whose row the start itself makes, its hold, too. An
// orderly stop had no such failure to hide, whatever is mounted next.
TEST_F(SyncPointTest, AStartAfterADeathDoubtsEveryWrittenFile) {
  MakeOldFile();
  MakeOldFileAt(Path("g"));
  Start();
  InodeId f = Look("f");
  InodeId g = Look("g");
  OpenAndRelease(f, O_WRONLY);
  Forget(f, 1);
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ASSERT_THAT(StartRun(ctx_, "boot", kMountId + 1), IsOk());
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kWritten));
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ASSERT_THAT(StartRun(ctx_, "boot", kMountId + 1), IsOk());
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kWritten));

  ASSERT_THAT(db_.Exec(absl::StrCat("INSERT INTO held_inodes (inode, copied, "
                                    "written) VALUES (",
                                    g, ", 0, 1)")),
              IsOk());
  ASSERT_THAT(StartRun(ctx_, "boot", kMountId + 1), IsOk());
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kFailed));
  EXPECT_THAT(NeedsOf(g), Needs(DirtyNeeds::kFailed));
}

// The cache's database may refuse the mark. It is remembered
// (known_bugs/writeback_failure_unrecorded): nothing is synced and no stop is
// an orderly one until it is made.
TEST_F(SyncPointTest, AFailureTheCacheCannotRecordIsNotForgotten) {
  MakeOldFile();
  MakeOldFileAt(Path("g"));
  Start();
  InodeId f = WrittenFileThatFails();
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_mark BEFORE UPDATE ON dirty "
                       "WHEN NEW.needs = 3 BEGIN "
                       "SELECT RAISE(ABORT, 'refused'); END"),
              IsOk());
  EXPECT_THAT(SyncDirty(ctx_), Not(IsOk()));
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kWritten));
  FsyncFailsFor() = 0;
  Watch();
  EXPECT_THAT(SyncDirty(ctx_), Not(IsOk()));
  EXPECT_THAT(TakeSynced(), IsEmpty());
  EXPECT_THAT(FinishRun(ctx_), Not(IsOk()));
  // A failed syncfs's too.
  InodeId g = Look("g");
  OpenAndRelease(g, O_WRONLY);
  StatvfsReadOnly() = true;
  EXPECT_THAT(SyncBacking(ctx_), Not(IsOk()));
  StatvfsReadOnly() = false;
  TakeSynced();

  ASSERT_THAT(db_.Exec("DROP TRIGGER no_mark"), IsOk());
  SyncAll();
  EXPECT_THAT(TakeSynced(), IsEmpty());
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kFailed));
  EXPECT_THAT(NeedsOf(g), Needs(DirtyNeeds::kFailed));
}

// The kernel may drop the inode of a file it could not write, and the error
// with it. The point opens the inode the disk has, and sees its size
// (known_bugs/writeback_evicted_size).
TEST_F(SyncPointTest, APointSeesTheSizeOfAFileReadBackFromTheDisk) {
  MakeOldFile();
  Start();
  InodeId f = Look("f");
  OpenAndRelease(f, O_WRONLY);
  Forget(f, 1);
  ASSERT_EQ(Look("f"), f);
  constexpr off_t kOnDisk = 1;
  ASSERT_NE(Getattr(f).second.size, static_cast<uint64_t>(kOnDisk));
  ASSERT_THAT(BackingTruncate(Path("f"), kOnDisk), IsOk());
  SyncAll();
  EXPECT_THAT(Dirty(), IsEmpty());
  EXPECT_EQ(Getattr(f).second.size, static_cast<uint64_t>(kOnDisk));
}

// A program's sync, one syncfs, covers every row but a written file's: it may
// fail for one file and does not say whose
// (known_bugs/writeback_syncfs_clears_written). Once one has failed, no
// written file's own fsync can be trusted to tell either.
TEST_F(SyncPointTest, AProgramsSyncLeavesAWrittenFilesRow) {
  scheme_ = SyncScheme::kEachObjectAndAsk;
  MakeOldFile();
  Start();
  InodeId f = Look("f");
  OpenAndRelease(f, O_WRONLY);
  MadeDir("d");
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(Dirty(), ElementsAre(f));
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kWritten));
  StatvfsReadOnly() = true;
  EXPECT_THAT(SyncBacking(ctx_), Not(IsOk()));
  StatvfsReadOnly() = false;
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kFailed));
}

// ... nor of a file whose row had gone while a mapping may still store to it
// (known_bugs/writeback_syncfs_failure_held).
TEST_F(SyncPointTest, AFailedSyncMarksAFileAMappingMayStoreToAsWell) {
  MakeOldFile();
  Start();
  InodeId f = Look("f");
  OpenAndRelease(f, O_WRONLY);
  SyncAll();
  ASSERT_THAT(Dirty(), IsEmpty());
  StatvfsReadOnly() = true;
  EXPECT_THAT(SyncBacking(ctx_), Not(IsOk()));
  StatvfsReadOnly() = false;
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kFailed));
}

// The session ends between two fsyncs: the stop does not wait for the rest.
// The row whose fsync returned 0 has gone; the others stay, and the next
// start on the same boot carries them.
TEST_F(SyncPointTest, AStopBetweenTwoFsyncsLeavesTheOtherRows) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  InodeId f = Look("f");
  InodeId d = MadeDir("d");
  Watch();
  // Every row is old enough at once: this request's end begins the point.
  ctx_.writeback = {.period = absl::ZeroDuration(),
                    .expiry = absl::ZeroDuration()};
  ASSERT_EQ(Chmod(f, 0600).error, 0);
  EXPECT_THAT(TakeSynced(), ElementsAre(kRootInode));
  EXPECT_THAT(Dirty(), UnorderedElementsAre(d, f));
  EndSession(se_);
  EXPECT_THAT(TakeSynced(), IsEmpty()) << "a stop syncs nothing";
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ASSERT_THAT(StartRun(ctx_, "boot", kMountId), IsOk());
  EXPECT_THAT(Dirty(), UnorderedElementsAre(d, f));
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kChanged));
}

// xfs: a directory's fsync returns 0 once the filesystem is shut down, so it
// is asked after each fsync, before the row goes: it may stop between the two
// (known_bugs/writeback_signal_before).
TEST_F(SyncPointTest, XfsIsAskedWhetherItStoppedAfterEachFsync) {
  Start();
  ctx_.filesystem.sync_scheme = SyncScheme::kEachObjectAndAsk;
  MadeDir("d");
  std::vector<InodeId> before = Dirty();
  // (Or it cannot be asked.)
  for (int error : {EIO, ENOMEM}) {
    DuringSyncOf stops(kRootInode, [error] { StatxFailure() = error; });
    observers_->Add(&stops);
    EXPECT_THAT(GetErrnoFromStatus(PointOfAll().Step(ctx_).status()),
                IsOkAndHolds(error));
    observers_->Remove(&stops);
    EXPECT_EQ(Dirty(), before);
  }
  SyncAll();
  EXPECT_THAT(Dirty(), IsEmpty());
}

// Nor does a row go while dcfs cannot learn whether the filesystem has gone
// read-only.
TEST_F(SyncPointTest, NoRowGoesWhileTheFilesystemCannotBeAsked) {
  Start();
  MadeDir("d");
  std::vector<InodeId> before = Dirty();
  StatvfsFailure() = ENOMEM;
  EXPECT_THAT(GetErrnoFromStatus(SyncDirty(ctx_)), IsOkAndHolds(ENOMEM));
  EXPECT_THAT(GetErrnoFromStatus(SyncBacking(ctx_)), IsOkAndHolds(ENOMEM));
  StatvfsFailure() = 0;
  EXPECT_EQ(Dirty(), before);
}

// ... nor when dcfs has no descriptor of it.
TEST_F(SyncPointTest, NothingIsSyncedWithNoSource) {
  Start();
  MountFds source = std::exchange(ctx_.mounts, MountFds());
  EXPECT_THAT(CheckStillRunning(ctx_), Not(IsOk()));
  EXPECT_THAT(CommitAll(ctx_), Not(IsOk()));
  EXPECT_THAT(FilesystemHasNotFailed(ctx_), Not(IsOk()));
  EXPECT_THAT(SyncBacking(ctx_), Not(IsOk()));
  EXPECT_THAT(SyncfsAfterFsyncs(ctx_), Not(IsOk()));
  ctx_.mounts = std::move(source);
}

// Rows go: what drove a point does so still while a row of its kind is left.
TEST_F(SyncPointTest, AnAccessTimesRowGoesOnDrivingAPoint) {
  MakeOldFile();
  Start();
  InodeId f = Look("f");
  ASSERT_THAT(MarkAtimeDirty(ctx_, f), IsOk());
  uint64_t seq = ctx_.dirty.atime_seq;
  ASSERT_TRUE(ctx_.dirty.atime);
  ASSERT_THAT(RecountCleared(ctx_), IsOk());
  EXPECT_TRUE(ctx_.dirty.atime);
  EXPECT_EQ(ctx_.dirty.atime_seq, seq);
  ASSERT_THAT(ClearCovered(ctx_, std::vector<InodeId>{f}), IsOk());
  ASSERT_THAT(RecountCleared(ctx_), IsOk());
  EXPECT_FALSE(ctx_.dirty.atime);
}

// A clock that is set only moves when a row is synced: with each setting no
// row goes that was not, however old the clock now says it is.
TEST_F(SyncPointTest, AClockThatIsSetClearsNothingUnsynced) {
  scheme_ = SyncScheme::kEachObjectAndAsk;
  constexpr int64_t kNow = 1'800'000'000;  // chosen: any time will do
  absl::SimulatedClock clock(absl::FromUnixSeconds(kNow));
  ctx_.now = [&clock] { return clock.TimeNow(); };
  ctx_.writeback = {.period = kExpiry, .expiry = kExpiry};
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("f"), 0700), IsOk());
  Start();
  InodeId f = Look("f");
  ASSERT_EQ(Chmod(f, 0750).error, 0);
  // Never synced, so never clean.
  FsyncFailsFor() = InoOf(Path("f"));
  Watch();
  constexpr absl::Duration kSet = absl::Hours(1);
  // (Forward past where it was: until then the next point is not due.)
  for (absl::Duration set : {-kSet, 2 * kSet, kSet}) {
    SCOPED_TRACE(absl::FormatDuration(set));
    MadeDir(absl::StrCat(
        "d", absl::ToInt64Seconds(clock.TimeNow() - absl::UnixEpoch())));
    std::vector<InodeId> before = Dirty();
    clock.AdvanceTime(set);
    ASSERT_EQ(Getattr(kRootInode).first.error, 0);
    EndSyncPoint();
    std::vector<InodeId> synced = TakeSynced();
    if (set < absl::ZeroDuration()) {
      EXPECT_THAT(synced, IsEmpty());
      EXPECT_EQ(Dirty(), before);
    } else {
      EXPECT_THAT(synced, ElementsAre(kRootInode, f));
      EXPECT_THAT(Dirty(), ElementsAre(f));
    }
  }
}

// The close of an open that has been told leaves the failure for one that has
// not.
TEST_F(SyncPointTest, ADirectorysCloseLeavesItsFailureToTheOtherOpen) {
  Start();
  InodeId d = MadeDir("d");
  std::array<uint64_t, 2> opens = {};
  for (uint64_t &fh : opens) {
    Reply reply = Opendir(d);
    ASSERT_EQ(reply.error, 0);
    struct fuse_open_out opened{};
    ReadBytes(reply.payload, opened);
    fh = opened.fh;
  }
  auto [told, other] = opens;
  FsyncFailsFor() = InoOf(Path("d"));
  EXPECT_EQ(Fsyncdir(d, /*fsync_flags=*/0, told).error, -EIO);
  FsyncFailsFor() = 0;
  EXPECT_EQ(Releasedir(d, told).error, 0);
  EXPECT_EQ(Fsyncdir(d, /*fsync_flags=*/0, other).error, -EIO);
  EXPECT_EQ(Releasedir(d, other).error, 0);
}

// What one open for writing stored drives a sync point, though a second one
// came after it.
TEST_F(SyncPointTest, AStoreBeforeASecondWriterDrivesASyncPoint) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  uint64_t first = Open(f, O_RDWR).second;
  WriteFile(Path("f"), "stored through the first");
  uint64_t second = Open(f, O_RDWR).second;
  EXPECT_EQ(Release(f, first).error, 0);
  EXPECT_FALSE(ctx_.dirty.any);
  EXPECT_EQ(Release(f, second).error, 0);
  EXPECT_TRUE(ctx_.dirty.any);
}

// With no journal a directory's blocks are written like a file's data, and an
// fsync of it is told once of one that could not be: each open of it hears it,
// its row stays till another boot shows what the disk has, and no program's
// sync clears it (known_bugs/writeback_dir_failed_forgotten,
// writeback_syncfs_clears_dirs).
TEST_F(SyncPointTest, ADirectoryWhoseWriteFailedKeepsItsRow) {
  Start();
  InodeId d = MadeDir("d");
  auto open = [&test = *this, d]() -> uint64_t {
    Reply reply = test.Opendir(d);
    EXPECT_EQ(reply.error, 0);
    struct fuse_open_out opened{};
    ReadBytes(reply.payload, opened);
    return opened.fh;
  };
  uint64_t one = open();
  uint64_t other = open();
  FsyncFailsFor() = InoOf(Path("d"));
  EXPECT_EQ(Fsyncdir(d, /*fsync_flags=*/0, one).error, -EIO);
  FsyncFailsFor() = 0;
  uint64_t late = open();
  EXPECT_EQ(Fsyncdir(d, /*fsync_flags=*/0, other).error, -EIO);
  for (uint64_t fh : {one, other, late}) {
    EXPECT_EQ(Fsyncdir(d, /*fsync_flags=*/0, fh).error, 0);
  }
  EXPECT_EQ(ctx_.dirty.write_errors.size(), 1);
  for (uint64_t fh : {one, other, late}) {
    EXPECT_EQ(Releasedir(d, fh).error, 0);
  }
  EXPECT_TRUE(ctx_.dirty.write_errors.empty());
  // Nor is any name in it known to be on the disk, a new one's or a moved
  // one's: the points leave their objects' rows too, and end.
  auto [made, inner] = Mkdir(d, "inner");
  ASSERT_EQ(made.error, 0);
  InodeId moved = MadeDir("moved");
  ASSERT_EQ(Rename(kRootInode, "moved", d, "moved").error, 0);
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  SyncAll();
  EXPECT_THAT(NeedsOf(d), Needs(DirtyNeeds::kFailed));
  EXPECT_THAT(Dirty(), UnorderedElementsAre(d, inner, moved));
}

// A sync point is told of one as well. And a daemon that died may have been
// told and not have marked it: the next takes every dirty directory for one
// (known_bugs/writeback_dir_crash_forgets_failed), on this scheme alone.
TEST_F(SyncPointTest, ADirectoryIsInDoubtAfterADeath) {
  Start();
  InodeId told = MadeDir("told");
  SyncAll();
  ASSERT_EQ(Chmod(told, 0700).error, 0);
  FsyncFailsFor() = InoOf(Path("told"));
  EXPECT_THAT(GetErrnoFromStatus(SyncDirty(ctx_)), IsOkAndHolds(EIO));
  FsyncFailsFor() = 0;
  EXPECT_THAT(NeedsOf(told), Needs(DirtyNeeds::kFailed));
  InodeId d = MadeDir("d");
  ASSERT_THAT(MarkDirectoriesFailed(ctx_), IsOk());
  EXPECT_THAT(NeedsOf(d), Needs(DirtyNeeds::kFailed));
  EXPECT_TRUE(FsyncTellsOnce(ctx_, S_IFDIR));
  ctx_.filesystem.sync_scheme = SyncScheme::kEachObjectAndAsk;
  EXPECT_FALSE(FsyncTellsOnce(ctx_, S_IFDIR));
  EXPECT_TRUE(FsyncTellsOnce(ctx_, S_IFREG));
  EXPECT_FALSE(FsyncTellsOnce(ctx_, S_IFLNK));
}

// Row F3222: so the root too, whose type is a fact even where its times are no
// times at any start (UpsertRoot).
TEST_F(SyncPointTest, ARootWhoseTimesAreNoTimesIsInDoubtAfterADeath) {
  // One whose directories' failed fsync is told once.
  FakeFilesystemType() = TMPFS_MAGIC;
  NotATime().mtime = true;
  Start();
  // It changes the root; what the reply lacks is the new directory's times.
  Mkdir(kRootInode, "d");
  ASSERT_THAT(NeedsOf(kRootInode), Needs(DirtyNeeds::kChanged));
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_THAT(NeedsOf(kRootInode), Needs(DirtyNeeds::kFailed));
}

// Row F3061, the sync timer: when it is set, by a clock that the test moves. It
// begins a point like a request's end does; what one may clear is the point's.
class SyncTimerTest : public SyncPointTest {
 protected:
  // The kernel's defaults: 30 s and 5 s, and 10 s more.
  static constexpr absl::Duration kAfterAChange = absl::Seconds(45);
  // Longer than any wait.
  static constexpr absl::Duration kDays = absl::Hours(48);

  void SetUp() override {
    SyncPointTest::SetUp();
    ctx_.now = [&clock = clock_] { return clock.TimeNow(); };
    ctx_.writeback = {.period = WritebackSettings::kKernelPeriod,
                      .expiry = kExpiry};
  }
  void StartWithTimer() {
    Start();
    fs_->UseSyncTimer([&timer = timer_, &clock = clock_](absl::Duration after) {
      timer.set_for.push_back(after);
      timer.due = clock.TimeNow() + after;
    });
    Watch();
  }
  // The time passes with no request; the timer comes when it is due. Of a point
  // that it begins, `between_steps` runs after the first step, if more is left:
  // where the loop serves a request.
  void Idle(
      absl::Duration time, absl::FunctionRef<void()> between_steps = [] {}) {
    absl::Time end = clock_.TimeNow() + time;
    constexpr int kMost = 10;  // Chosen: more than any test's.
    for (int times = 0; timer_.due.has_value() && *timer_.due <= end;) {
      ASSERT_LT(++times, kMost) << "it comes again and again";
      clock_.SetTime(*timer_.due);
      timer_.due.reset();
      fs_->OnSyncTimer();
      if (!fs_->RunDueSyncPoint()) continue;
      between_steps();
      EndSyncPoint();
    }
    clock_.SetTime(end);
  }
  // How long it was set for, each time since the last call.
  std::vector<absl::Duration> TakeSet() {
    return std::exchange(timer_.set_for, {});
  }

 private:
  struct FakeTimer {
    std::vector<absl::Duration> set_for;
    std::optional<absl::Time> due = std::nullopt;
  };
  static constexpr int64_t kNow = 1'800'000'000;  // chosen: any time will do
  absl::SimulatedClock clock_{absl::FromUnixSeconds(kNow)};
  FakeTimer timer_;
};

// Set for the first change alone, to when the kernel has written it; and with
// no request the point comes then, once.
TEST_F(SyncTimerTest, ItComesOnceAfterTheKernelsWriteback) {
  StartWithTimer();
  MadeDir("d");
  EXPECT_THAT(TakeSet(), ElementsAre(kAfterAChange));
  constexpr absl::Duration kSecond = absl::Seconds(1);
  Idle(kSecond);
  MadeDir("e");
  EXPECT_THAT(TakeSet(), IsEmpty());
  Idle(kAfterAChange - 2 * kSecond);
  EXPECT_THAT(TakeSynced(), IsEmpty());
  Idle(kSecond);
  EXPECT_THAT(TakeSynced(), ElementsAre(kRootInode));
  EXPECT_THAT(Dirty(), IsEmpty());
  Idle(kDays);
  EXPECT_THAT(TakeSynced(), IsEmpty());
  EXPECT_THAT(TakeSet(), IsEmpty());
}

// A row that was too young when it came has its own time.
TEST_F(SyncTimerTest, ItIsSetAgainForAYoungerRow) {
  StartWithTimer();
  InodeId d = MadeDir("d");
  SyncAll();
  TakeSet();
  Idle(kDays);
  TakeSynced();
  MadeDir("e");
  constexpr absl::Duration kYounger = absl::Seconds(30);
  Idle(kYounger);
  ASSERT_EQ(Mkdir(d, "in").first.error, 0);
  Idle(kAfterAChange - kYounger);
  EXPECT_THAT(TakeSynced(), Contains(kRootInode));
  EXPECT_THAT(TakeSet(), ElementsAre(kAfterAChange, kYounger));
  Idle(kYounger);
  EXPECT_THAT(Dirty(), IsEmpty());
}

// A disk that sleeps is not woken by it: no reads set it, nor the rows that an
// earlier run left; and one that comes and finds nothing due (a program's sync
// was first) makes nothing durable, the cache's own commits neither.
TEST_F(SyncTimerTest, ItWakesNoSleepingDisk) {
  MakeOldFile();
  StartWithTimer();
  MadeDir("d");
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  TakeSet();
  TakeSynced();
  counter_.Reset();
  Look("f");
  Idle(kDays);
  EXPECT_EQ(counter_.counts().cache_durable_points, 0);
  EXPECT_THAT(TakeSynced(), IsEmpty());
  EXPECT_THAT(TakeSet(), IsEmpty());

  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
  ASSERT_EQ(Chmod(kRootInode, 0700).error, 0);
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ASSERT_THAT(StartRun(ctx_, "boot", kMountId), IsOk());
  ASSERT_THAT(Dirty(), ElementsAre(kRootInode));
  Idle(kAfterAChange);  // (The timer of the run before.)
  TakeSet();
  TakeSynced();
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);
  Idle(kDays);
  EXPECT_THAT(TakeSet(), IsEmpty());
  EXPECT_THAT(TakeSynced(), IsEmpty());
}

// After a failure only a change made since sets it: an object that fails for
// good is tried once a change, never for the time that has passed; and so with
// a point that fails whole.
TEST_F(SyncTimerTest, AfterAFailureOnlyAChangeSetsItAgain) {
  MakeOldFile();
  StartWithTimer();
  InodeId f = WrittenFileThatFails();
  // (Not the kernel's word on its data, after which no point tries it: it
  // cannot be opened.)
  FsyncFailsFor() = 0;
  constexpr int kChanges = 3;
  for (int i = 0; i < kChanges; ++i) {
    SCOPED_TRACE(i);
    ASSERT_EQ(Chmod(f, 0600).error, 0);
    EXPECT_THAT(TakeSet(), Contains(kAfterAChange));
    OpenByHandleFailures() = {EIO, EIO, EIO, EIO};
    Idle(kDays);
    EXPECT_THAT(OpenByHandleFailures(), SizeIs(3)) << "one try";
    OpenByHandleFailures().clear();
    EXPECT_THAT(Dirty(), ElementsAre(f));
    ASSERT_EQ(Getattr(kRootInode).first.error, 0);
    Idle(kDays);
    EXPECT_THAT(TakeSet(), IsEmpty());
    EXPECT_THAT(TakeSynced(), IsEmpty());
  }
  StatvfsReadOnly() = true;
  MadeDir("d");
  EXPECT_THAT(TakeSet(), ElementsAre(kAfterAChange));
  Idle(kDays);
  StatvfsReadOnly() = false;
  EXPECT_THAT(TakeSet(), IsEmpty());
  EXPECT_THAT(TakeSynced(), SizeIs(1));
  MadeDir("e");
  Idle(kDays);
  EXPECT_THAT(Dirty(), IsEmpty()) << "all that was left";
}

// One whose handle says ESTALE, and of which no name in the cache tells whether
// it is gone (a start may keep such a row for good), is no failure of the
// point: it is said once, and each point goes on past it. One that a name still
// holds is there and cannot be read: a failure.
TEST_F(SyncTimerTest, AnObjectThatMayBeGoneFailsNoPoint) {
  constexpr std::string_view kFailed = "periodic sync of the backing";
  constexpr std::string_view kMayBeGone = "not known to be gone";
  MakeOldFile();
  MakeOldFileAt(Path("g"));
  StartWithTimer();
  InodeId f = Look("f");
  InodeId d = MadeDir("d");
  Idle(kDays);
  AllLogCapture log;
  int said = 0;
  std::vector<InodeId> kept;
  for (InodeId id : {f, d}) {
    SCOPED_TRACE(id == f ? "a file" : "a directory");
    ASSERT_EQ(Chmod(id, 0700).error, 0);
    ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path(id == f ? "f" : "d"),
                                id == f ? 0 : AT_REMOVEDIR),
                IsOk());
    ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE dentries SET state = 'unknown', "
                                      "inode = NULL WHERE inode = ",
                                      id)),
                IsOk());
    kept.push_back(id);
    ++said;
    constexpr int kPoints = 2;
    for (int i = 0; i < kPoints; ++i) {
      // (No new object: it may get the inode number, which shows that the old
      // one is gone.)
      ASSERT_EQ(Chmod(kRootInode, 0755).error, 0);
      Idle(kDays);
      EXPECT_THAT(Dirty(), ::testing::UnorderedElementsAreArray(kept));
      EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, kFailed), 0)
          << log.Dump();
      EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, kMayBeGone), said)
          << log.Dump();
    }
  }
  InodeId g = Look("g");
  ASSERT_EQ(Chmod(g, 0600).error, 0);
  // (The directory's is tried first, and says so by itself.)
  OpenByHandleFailures() = {ESTALE, ESTALE};
  Idle(kDays);
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
  EXPECT_THAT(Dirty(), Contains(g));
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, kFailed), 1) << log.Dump();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, kMayBeGone), said)
      << log.Dump();
}

// A file held open for writing sets none, however long: no point may clear it.
// Its close does.
TEST_F(SyncTimerTest, AFileHeldOpenForWritingSetsNone) {
  MakeOldFile();
  StartWithTimer();
  InodeId f = Look("f");
  auto [open, fh] = Open(f, O_WRONLY);
  ASSERT_EQ(open.error, 0);
  constexpr int kTimes = 3;
  for (int i = 0; i < kTimes; ++i) {
    ASSERT_EQ(Getattr(kRootInode).first.error, 0);
    Idle(kDays);
  }
  EXPECT_THAT(TakeSet(), IsEmpty());
  EXPECT_THAT(TakeSynced(), IsEmpty());
  AppendToFile(Path("f"), "stored");
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_THAT(TakeSet(), ElementsAre(kAfterAChange));
  Idle(kAfterAChange);
  EXPECT_THAT(TakeSynced(), ElementsAre(f));
}

// An access time is written by the kernel like any other change, but on a
// lazytime mount, which keeps it in memory for half a day.
TEST_F(SyncTimerTest, AnAccessTimeWaitsAsTheKernelDoes) {
  MakeOldFile();
  StartWithTimer();
  InodeId f = Look("f");
  ASSERT_THAT(MarkAtimeDirty(ctx_, f), IsOk());
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(TakeSet(), ElementsAre(kAfterAChange));
  Idle(kDays);
  EXPECT_THAT(TakeSynced(), ElementsAre(f));

  ctx_.source_mount_id = 0;  // No mount has it: lazytime is assumed.
  ASSERT_TRUE(LookForHeldTimes(ctx_));
  ASSERT_THAT(MarkAtimeDirty(ctx_, f), IsOk());
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(TakeSet(), ElementsAre(WritebackSettings::kKernelAtimeExpiry +
                                     WritebackSettings::kKernelPeriod +
                                     WritebackSettings::kAfterTheKernel));
  // It is set for then already.
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(TakeSet(), IsEmpty());
  // A change is sooner.
  MadeDir("d");
  EXPECT_THAT(TakeSet(), ElementsAre(kAfterAChange));
}

// Many programs open a file for writing and only read it. If the close finds
// the size and the times of the last change as they were, there is nothing to
// write, and the disk may sleep.
TEST_F(SyncTimerTest, AnOpenForWritingThatStoresNothingSetsNone) {
  MakeOldFile();
  StartWithTimer();
  InodeId f = Look("f");
  OpenAndRelease(f, O_RDWR);
  EXPECT_THAT(TakeSet(), IsEmpty());
  Idle(kDays);
  EXPECT_THAT(TakeSynced(), IsEmpty());
  // Its row stays, for the next point.
  EXPECT_THAT(Dirty(), ElementsAre(f));
  // It is this open that counts, not what dcfs last recorded.
  AppendToFile(Path("f"), "past dcfs");
  OpenAndRelease(f, O_RDWR);
  EXPECT_THAT(TakeSet(), IsEmpty());
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  AppendToFile(Path("f"), "stored");
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_THAT(TakeSet(), ElementsAre(kAfterAChange));
  // An xattr alone moves neither the size nor the modify time.
  Idle(kAfterAChange);
  TakeSet();
  auto [open_x, fh_x] = Open(f, O_RDWR);
  ASSERT_EQ(open_x.error, 0);
  uint8_t v[] = {'v'};
  // Only the change time tells of it, and before Linux 6.13 that stays as it
  // was in the tick of the last change (coarse_clock.h).
  ASSERT_THAT(WaitOutEveryStamp(), IsOk());
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.k", v, 0), IsOk());
  ASSERT_EQ(Release(f, fh_x).error, 0);
  EXPECT_THAT(TakeSet(), ElementsAre(kAfterAChange));
}

// What a point itself records of a failure is no change, nor is a file that is
// opened and read meanwhile; a request that changes something is.
TEST_F(SyncTimerTest, OnlyAChangeMadeDuringAPointSetsItAgain) {
  MakeOldFile();
  MakeOldFileAt(Path("g"));
  StartWithTimer();
  InodeId f = Look("f");
  InodeId g = Look("g");
  FsyncFailsFor() = InoOf(Path("f"));
  for (bool changes : {false, true}) {
    SCOPED_TRACE(changes);
    ASSERT_EQ(Chmod(kRootInode, changes ? 0700 : 0755).error, 0);
    if (!changes) ASSERT_EQ(Chmod(f, 0600).error, 0);
    TakeSet();
    int served = 0;
    Idle(kAfterAChange, [&test = *this, g, changes, &served] {
      ++served;
      auto [open, fh] = test.Open(g, O_RDONLY);
      ASSERT_EQ(open.error, 0);
      if (changes) ASSERT_EQ(test.Chmod(g, 0600).error, 0);
      ASSERT_EQ(test.Release(g, fh).error, 0);
    });
    EXPECT_EQ(served, 1);
    EXPECT_THAT(TakeSet(), SizeIs(changes ? 1 : 0));
  }
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kFailed));
}

// Set, and then the kernel's periodic writeback is turned off: it comes, and
// nothing does.
TEST_F(SyncTimerTest, APeriodOfZeroCancelsIt) {
  StartWithTimer();
  MadeDir("d");
  ctx_.writeback.period = absl::ZeroDuration();
  Idle(kDays);
  EXPECT_THAT(TakeSynced(), IsEmpty());
}

// The kernel's periodic writeback off (vm.dirty_writeback_centisecs = 0): none.
TEST_F(SyncTimerTest, WithNoPeriodicWritebackThereIsNone) {
  ctx_.writeback.period = absl::ZeroDuration();
  StartWithTimer();
  MadeDir("d");
  Idle(kDays);
  EXPECT_THAT(TakeSet(), IsEmpty());
  EXPECT_THAT(TakeSynced(), IsEmpty());
}

// ... and a request begins a point at most once an expiry, though another row
// has come of age meanwhile.
TEST_F(SyncTimerTest, WithNoPeriodicWritebackAPointWaitsAnExpiry) {
  MakeOldFile();
  ctx_.writeback.period = absl::ZeroDuration();
  StartWithTimer();
  InodeId f = Look("f");
  Idle(kDays);
  MadeDir("d");
  constexpr absl::Duration kLater = absl::Seconds(20);
  Idle(kLater);
  ASSERT_EQ(Chmod(f, 0600).error, 0);
  TakeSynced();
  auto at_a_request = [&test = *this](absl::Duration after) {
    test.Idle(after);
    EXPECT_EQ(test.Getattr(kRootInode).first.error, 0);
    test.EndSyncPoint();
    return test.TakeSynced();
  };
  EXPECT_THAT(at_a_request(kExpiry - kLater), ElementsAre(kRootInode));
  EXPECT_THAT(at_a_request(kLater), IsEmpty());
  EXPECT_THAT(at_a_request(kExpiry - kLater), ElementsAre(f));
  EXPECT_THAT(Dirty(), IsEmpty());
}

// Row F3061: btrfs's sync point (SyncScheme::kOneCommit; formal/
// writeback.tla), over ext4, its two ioctls faked: which calls, in which order,
// and which rows go when. What btrfs makes durable is its own guest's.
class BtrfsSyncPointTest : public SyncPointTest {
 protected:
  // The calls that make things durable, in order.
  class SyncCalls : public ProtocolEvents {
   public:
    void BackingCall(Context & /*ctx*/, std::string_view what,
                     absl::SourceLocation /*site*/) override {
      if (what == "sync_file_range" || what == "BTRFS_IOC_START_SYNC" ||
          what == "BTRFS_IOC_WAIT_SYNC" || what == "fsync" ||
          what == "syncfs" || what == "fremovexattr") {
        names.emplace_back(what);
      }
    }
    std::vector<std::string> names;
  };
  void StartOnBtrfs() {
    Start();
    ctx_.filesystem.sync_scheme = SyncScheme::kOneCommit;
    BtrfsSync() = {.enabled = true};
    observers_->Add(&calls_);
    Watch();
  }
  void TearDown() override {
    observers_->Remove(&calls_);
    BtrfsSync() = {};
    WriteOutFails() = false;
    SyncPointTest::TearDown();
  }
  std::vector<std::string> TakeCalls() {
    return std::exchange(calls_.names, {});
  }
  // The point up to its commit, the commit included.
  void StepToTheCommit(SyncPoint &point) {
    while (!absl::c_linear_search(calls_.names, "BTRFS_IOC_WAIT_SYNC")) {
      ASSERT_THAT(point.Step(ctx_), IsOkAndHolds(true));
    }
  }
  // A file written since the last point, by the name `name`.
  InodeId Written(std::string_view name) {
    InodeId id = Look(name);
    OpenAndRelease(id, O_WRONLY);
    return id;
  }

 private:
  SyncCalls calls_;
};

// btrfs puts a time that changes alone in a transaction, lazytime or not: an
// access time waits no longer than any change.
TEST_F(BtrfsSyncPointTest, ALazytimeMountHoldsNoTimesBack) {
  StartOnBtrfs();
  ctx_.source_mount_id = 0;  // No mount has it: lazytime is assumed elsewhere.
  EXPECT_FALSE(LookForHeldTimes(ctx_));
  EXPECT_EQ(ctx_.writeback.AtimeWait(), ctx_.writeback.Wait());
}

// Whatever has changed, one commit; an fsync of a written file alone, after the
// commit, since its size may have joined no transaction before; and START_SYNC
// again. No fsync of the rest, a changed file's among them. An object that
// cannot be fsynced is covered here.
TEST_F(BtrfsSyncPointTest, OneCommitAndAnFsyncOfEachWrittenFile) {
  MakeOldFile();
  MakeOldFileAt(Path("g"));
  MakeOldFileAt(Path("open"));
  StartOnBtrfs();
  InodeId f = Written("f");
  ASSERT_EQ(Chmod(Look("g"), 0600).error, 0);
  MadeDir("d");
  ASSERT_EQ(Send(FUSE_SYMLINK, static_cast<uint64_t>(kRootInode),
                 NameBody("link") + NameBody("target"))
                .error,
            0);
  ASSERT_EQ(Rename(kRootInode, "link", kRootInode, "renamed").error, 0);
  InodeId being_written = Look("open");
  auto [open, fh] = Open(being_written, O_WRONLY);
  ASSERT_EQ(open.error, 0);
  TakeCalls();
  SyncAll();
  EXPECT_THAT(
      TakeCalls(),
      ElementsAre("sync_file_range", "BTRFS_IOC_START_SYNC",
                  "BTRFS_IOC_WAIT_SYNC", "fsync", "BTRFS_IOC_START_SYNC"));
  EXPECT_THAT(TakeSynced(), ElementsAre(f));
  EXPECT_THAT(Dirty(), ElementsAre(being_written));
  ASSERT_EQ(Release(being_written, fh).error, 0);
}

// Requests are served between the commit and the last call. What changes then
// is in no commit that has ended, and keeps its row
// (known_bugs/writeback_changed_since_commit).
TEST_F(BtrfsSyncPointTest, AChangeSinceTheCommitKeepsItsRow) {
  MakeOldFile();
  StartOnBtrfs();
  InodeId f = Written("f");
  InodeId d = MadeDir("d");
  InodeId e = MadeDir("e");
  SyncPoint point = PointOfAll();
  StepToTheCommit(point);
  ASSERT_EQ(Rename(kRootInode, "f", d, "f").error, 0);
  InodeId later = MadeDir("later");
  ASSERT_THAT(EndPoint(ctx_, point), IsOk());
  EXPECT_THAT(Dirty(), UnorderedElementsAre(kRootInode, f, d, later));
  EXPECT_THAT(NeedsOf(e), IsOkAndHolds(std::nullopt));
}

// No row goes unless the last START_SYNC answers 0, and it begins once every
// other call has: an fsync's 0 (known_bugs/writeback_fsync_trusted), and
// START_SYNC's and WAIT_SYNC's own over a commit that fails under them
// (known_bugs/writeback_one_start_sync), say nothing.
TEST_F(BtrfsSyncPointTest, NoRowGoesOverAFailedCallOfThePoint) {
  MakeOldFile();
  StartOnBtrfs();
  Written("f");
  MadeDir("d");
  std::vector<InodeId> before = Dirty();
  constexpr int kCalls = 3;
  for (int call = 1; call <= kCalls; ++call) {
    SCOPED_TRACE(call);
    BtrfsSync() = {.enabled = true, .fail_at = call};
    EXPECT_THAT(GetErrnoFromStatus(SyncDirty(ctx_)), IsOkAndHolds(EROFS));
    EXPECT_EQ(Dirty(), before);
  }
  BtrfsSync() = {.enabled = true};
  SyncAll();
  EXPECT_THAT(Dirty(), IsEmpty());
}

// sync_file_range uses up the file's error, so the fsync after it would answer
// 0 (known_bugs/writeback_range_error_dropped).
TEST_F(BtrfsSyncPointTest, AFileWhoseDataIsNotWrittenIsMarked) {
  MakeOldFile();
  StartOnBtrfs();
  InodeId f = Written("f");
  MadeDir("d");
  WriteOutFails() = true;
  EXPECT_THAT(GetErrnoFromStatus(SyncDirty(ctx_)), IsOkAndHolds(EIO));
  WriteOutFails() = false;
  EXPECT_THAT(TakeSynced(), IsEmpty());
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kFailed));
  EXPECT_THAT(Dirty(), ElementsAre(f));
}

// A written file whose own fsync fails keeps its row; the others go.
TEST_F(BtrfsSyncPointTest, AWrittenFileGoesOnlyWithItsOwnFsync) {
  StartOnBtrfs();
  MakeOldFile();
  InodeId f = WrittenFileThatFails();
  MadeDir("d");
  EXPECT_THAT(GetErrnoFromStatus(SyncDirty(ctx_)), IsOkAndHolds(EIO));
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kFailed));
  EXPECT_THAT(Dirty(), ElementsAre(f));
}

// A commit writes what every program has changed, so a point with nothing to
// sync makes none: a log held open for writing is no reason, nor is a row that
// outlived its inode, as a deleted temporary file's does, which just goes. (On
// no scheme does such a point call the backing.)
TEST_F(BtrfsSyncPointTest, NothingToSyncIsNoCallOfTheBacking) {
  MakeOldFile();
  MakeOldFileAt(Path("gone"));
  StartOnBtrfs();
  InodeId f = Look("f");
  auto [open, fh] = Open(f, O_WRONLY);
  ASSERT_EQ(open.error, 0);
  for (SyncScheme scheme :
       {SyncScheme::kEachObject, SyncScheme::kEachObjectAndAsk,
        SyncScheme::kOneCommit}) {
    ctx_.filesystem.sync_scheme = scheme;
    constexpr InodeId kNone = InodeId{1} << 30;
    ASSERT_THAT(
        MarkDirty(ctx_, std::vector<InodeId>{kNone}, DirtyNeeds::kWritten),
        IsOk());
    TakeCalls();
    counter_.Reset();
    SyncAll();
    EXPECT_EQ(counter_.counts().backing_calls, 0);
    EXPECT_THAT(TakeCalls(), IsEmpty());
    EXPECT_THAT(Dirty(), ElementsAre(f));
  }
  // With something to sync beside it, one.
  InodeId gone = Written("gone");
  ASSERT_EQ(Unlink(kRootInode, "gone").error, 0);
  Forget(gone, 1);
  SyncAll();
  EXPECT_THAT(absl::c_count(TakeCalls(), "BTRFS_IOC_WAIT_SYNC"), 1);
  EXPECT_THAT(Dirty(), ElementsAre(f));
  ASSERT_EQ(Release(f, fh).error, 0);
}

// A written file that its turn to be fsynced finds kept has had no fsync,
// though nothing keeps it any more when the rows go.
TEST_F(BtrfsSyncPointTest, AFilePassedAtItsTurnKeepsItsRow) {
  MakeOldFile();
  StartOnBtrfs();
  InodeId f = Written("f");
  MadeDir("d");
  SyncPoint point = PointOfAll();
  StepToTheCommit(point);
  TakeCalls();
  const absl::flat_hash_set<int64_t> *absl_nullable was = ctx_.unmarked_holds;
  absl::flat_hash_set<int64_t> holds = {f};
  ctx_.unmarked_holds = &holds;
  while (TakeCalls().empty()) {
    ASSERT_THAT(point.Step(ctx_), IsOkAndHolds(true));
  }
  ctx_.unmarked_holds = was;
  ASSERT_THAT(EndPoint(ctx_, point), IsOk());
  EXPECT_THAT(TakeSynced(), IsEmpty());
  EXPECT_THAT(Dirty(), ElementsAre(f));
}

// A program's own sync, one syncfs, is trusted on the same terms.
TEST_F(BtrfsSyncPointTest, AProgramsSyncEndsWithAStartSyncToo) {
  StartOnBtrfs();
  MadeDir("d");
  std::vector<InodeId> before = Dirty();
  BtrfsSync().fail_at = 1;
  EXPECT_THAT(GetErrnoFromStatus(SyncBacking(ctx_)), IsOkAndHolds(EROFS));
  EXPECT_EQ(Dirty(), before);
  EXPECT_THAT(TakeCalls(), ElementsAre("syncfs", "BTRFS_IOC_START_SYNC"));
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(Dirty(), IsEmpty());
}

// Row F3061: ext4's sync point (SyncScheme::kOneCommitProvedLater): one fsync
// of the root commits all, and its 0 is proved by a later change.
class Ext4SyncPointTest : public BtrfsSyncPointTest {
 protected:
  static constexpr uint32_t kOwnerOnly = 0600;
  void StartOnExt4() {
    StartOnBtrfs();
    ctx_.filesystem.sync_scheme = SyncScheme::kOneCommitProvedLater;
  }
  // A point of every row, up to where it waits.
  SyncPoint Committed() {
    SyncPoint point = PointOfAll();
    EXPECT_THAT(EndPoint(ctx_, point), IsOk());
    EXPECT_TRUE(point.AwaitsProof());
    EXPECT_FALSE(point.Proved(ctx_));
    return point;
  }
};

// The fsync of the root returns 0 over a journal that aborted while nothing of
// dcfs's ran, so no row goes with it (known_bugs/writeback_clears_at_fsync).
// The next change of dcfs's that needs the journal proves it, of the rows that
// nothing has changed since the commit.
TEST_F(Ext4SyncPointTest, OneFsyncForAllAndTheNextChangeProvesIt) {
  MakeOldFile();
  MakeOldFileAt(Path("g"));
  StartOnExt4();
  Written("f");
  InodeId g = Look("g");
  ASSERT_EQ(Chmod(g, kOwnerOnly).error, 0);
  ASSERT_EQ(Send(FUSE_SYMLINK, static_cast<uint64_t>(kRootInode),
                 NameBody("link") + NameBody("target"))
                .error,
            0);
  ASSERT_EQ(Rename(kRootInode, "link", kRootInode, "renamed").error, 0);
  std::vector<InodeId> before = Dirty();
  TakeCalls();
  SyncPoint point = Committed();
  EXPECT_THAT(TakeCalls(), ElementsAre("sync_file_range", "fsync"));
  EXPECT_THAT(TakeSynced(), IsEmpty());
  EXPECT_EQ(Dirty(), before);
  ASSERT_EQ(Chmod(g, kOwnerOnly).error, 0);
  InodeId d = MadeDir("d");
  ASSERT_TRUE(point.Proved(ctx_));
  ASSERT_THAT(EndPoint(ctx_, point), IsOk());
  EXPECT_THAT(TakeCalls(), IsEmpty());
  EXPECT_THAT(Dirty(), UnorderedElementsAre(kRootInode, g, d));
}

// Which changes prove it: those that must start a journal handle. A chmod need
// not (known_bugs/writeback_chmod_proves), nor any setattr; and a rename
// between two names of one inode never reaches the filesystem.
TEST_F(Ext4SyncPointTest, OnlyAChangeThatNeedsTheJournalProvesIt) {
  MakeOldFile();
  StartOnExt4();
  InodeId f = Look("f");
  InodeId d = MadeDir("d");
  ASSERT_EQ(Link(f, kRootInode, "same").error, 0);
  struct Change {
    std::string_view what;
    bool proves;
    absl::AnyInvocable<int()> make;
  };
  std::vector<Change> changes;
  changes.push_back({.what = "chmod", .proves = false, .make = [&] {
                       return Chmod(f, kOwnerOnly).error;
                     }});
  changes.push_back({.what = "open", .proves = false, .make = [&] {
                       OpenAndRelease(f, O_WRONLY);
                       return 0;
                     }});
  changes.push_back({.what = "rename to itself", .proves = false, .make = [&] {
                       return Rename(kRootInode, "f", kRootInode, "same").error;
                     }});
  changes.push_back({.what = "failed mkdir", .proves = false, .make = [&] {
                       EXPECT_NE(Mkdir(kRootInode, "d").first.error, 0);
                       return 0;
                     }});
  changes.push_back({.what = "mkdir", .proves = true, .make = [&] {
                       return Mkdir(d, "in").first.error;
                     }});
  changes.push_back({.what = "create", .proves = true, .make = [&] {
                       Created made = Create(d, "file", O_RDWR);
                       EXPECT_EQ(Release(made.id, made.fh).error, 0);
                       return made.reply.error;
                     }});
  changes.push_back({.what = "link", .proves = true, .make = [&] {
                       return Link(f, d, "l").error;
                     }});
  changes.push_back({.what = "unlink", .proves = true, .make = [&] {
                       return Unlink(d, "l").error;
                     }});
  changes.push_back({.what = "rename", .proves = true, .make = [&] {
                       return Rename(d, "in", d, "out").error;
                     }});
  changes.push_back({.what = "setxattr", .proves = true, .make = [&] {
                       return Setxattr(f, "user.a", "1").error;
                     }});
  changes.push_back({.what = "removexattr", .proves = true, .make = [&] {
                       return Removexattr(f, "user.a").error;
                     }});
  for (Change &change : changes) {
    SCOPED_TRACE(change.what);
    ASSERT_THAT(MarkDirty(ctx_, std::vector<InodeId>{kRootInode}), IsOk());
    SyncPoint point = Committed();
    EXPECT_EQ(change.make(), 0);
    EXPECT_EQ(point.Proved(ctx_), change.proves);
  }
}

// ... nor one that began before the commit had returned, whose handle may be
// older than the abort (known_bugs/writeback_old_proof).
TEST_F(Ext4SyncPointTest, AChangeBegunBeforeTheCommitReturnedProvesNothing) {
  StartOnExt4();
  MadeDir("d");
  class During : public ProtocolEvents {
   public:
    explicit During(absl::AnyInvocable<void()> hook) : hook_(std::move(hook)) {}
    void BackingCall(Context & /*ctx*/, std::string_view what,
                     absl::SourceLocation /*site*/) override {
      if (what != "fsync") return;
      if (auto hook = std::exchange(hook_, {})) hook();
    }

   private:
    absl::AnyInvocable<void()> hook_;
  };
  During during([this] { MadeDir("meanwhile"); });
  observers_->Add(&during);
  SyncPoint point = Committed();
  observers_->Remove(&during);
  EXPECT_FALSE(point.Proved(ctx_));
}

// The rows that wait drive no other commit, however old they are, till a change
// that proves them; then they go at that request's end, with no call.
TEST_F(Ext4SyncPointTest, RowsThatWaitDriveNoCommit) {
  MakeOldFile();
  StartOnExt4();
  InodeId f = Look("f");
  TakeCalls();
  // Every row is old enough at once.
  ctx_.writeback = {.period = absl::ZeroDuration(),
                    .expiry = absl::ZeroDuration()};
  ASSERT_EQ(Chmod(f, kOwnerOnly).error, 0);
  EndSyncPoint();
  EXPECT_THAT(TakeCalls(), ElementsAre("fsync"));
  constexpr int kRequests = 3;
  for (int i = 0; i < kRequests; ++i) {
    ASSERT_EQ(Getattr(kRootInode).first.error, 0);
    EndSyncPoint();
  }
  EXPECT_THAT(TakeCalls(), IsEmpty());
  EXPECT_THAT(Dirty(), ElementsAre(f));
  InodeId d = MadeDir("d");
  EndSyncPoint();
  EXPECT_THAT(Dirty(), UnorderedElementsAre(kRootInode, d));
  // The proof cost nothing; the change itself has its commit.
  EXPECT_THAT(TakeCalls(), ElementsAre("fsync"));
}

// A written file that is not old enough is not written out, so the commit does
// not cover it; its row drives the next point, which leaves the waiting ones.
TEST_F(Ext4SyncPointTest, AYoungWrittenFileHasItsOwnPoint) {
  MakeOldFile();
  StartOnExt4();
  MadeDir("d");
  uint64_t old = ctx_.dirty.seq;
  InodeId f = Written("f");
  SyncPoint first({.mutation = old, .atime = old});
  ASSERT_THAT(EndPoint(ctx_, first), IsOk());
  ASSERT_OK_AND_ASSIGN(OldestDirty left, first.Left(ctx_));
  EXPECT_GT(left.mutation, old);
  TakeCalls();
  SyncPoint idle({.mutation = old, .atime = old}, &first);
  ASSERT_THAT(EndPoint(ctx_, idle), IsOk());
  EXPECT_FALSE(idle.AwaitsProof());
  EXPECT_THAT(TakeCalls(), IsEmpty());
  SyncPoint second({.mutation = ctx_.dirty.seq, .atime = 0}, &first);
  ASSERT_THAT(EndPoint(ctx_, second), IsOk());
  EXPECT_THAT(TakeCalls(), ElementsAre("sync_file_range", "fsync"));
  MadeDir("proof");
  ASSERT_TRUE(second.Proved(ctx_));
  ASSERT_THAT(EndPoint(ctx_, second), IsOk());
  EXPECT_THAT(NeedsOf(f), IsOkAndHolds(std::nullopt));
}

// A point that finds nothing to commit, while an earlier one's rows wait, says
// which of the others is the oldest, in whatever order the walk met them.
TEST_F(Ext4SyncPointTest, AnIdlePointTellsTheOldestRowItLeaves) {
  std::vector<InodeId> files;
  for (std::string_view name : {"a", "b", "c"}) MakeOldFileAt(Path(name));
  StartOnExt4();
  for (std::string_view name : {"a", "b", "c"}) files.push_back(Look(name));
  absl::c_sort(files);
  MadeDir("d");
  uint64_t old = ctx_.dirty.seq;
  SyncPoint first({.mutation = old, .atime = old});
  ASSERT_THAT(EndPoint(ctx_, first), IsOk());
  auto mark = [&ctx = ctx_](InodeId id) {
    EXPECT_THAT(MarkDirty(ctx, std::vector<InodeId>{id}), IsOk());
    return ctx.dirty.seq;
  };
  uint64_t oldest = mark(files[1]);
  mark(files[0]);
  mark(files[2]);
  SyncPoint idle({.mutation = old, .atime = old}, &first);
  ASSERT_THAT(EndPoint(ctx_, idle), IsOk());
  EXPECT_TRUE(idle.SomeWait());
  ASSERT_OK_AND_ASSIGN(OldestDirty left, idle.Left(ctx_));
  EXPECT_EQ(left.mutation, oldest);
  // One made since is younger.
  MadeDir("since");
  ASSERT_OK_AND_ASSIGN(left, idle.Left(ctx_));
  EXPECT_EQ(left.mutation, oldest);
}

// sync_file_range may tell of an older error before it writes anything, and of
// blocks that could not be allocated: either way the size may be in no commit
// (known_bugs/writeback_range_error_dropped_ext4).
TEST_F(Ext4SyncPointTest, AFileWhoseDataIsNotWrittenIsMarked) {
  MakeOldFile();
  StartOnExt4();
  InodeId f = Written("f");
  WriteOutFails() = true;
  SyncPoint point = Committed();
  WriteOutFails() = false;
  MadeDir("d");
  ASSERT_THAT(EndPoint(ctx_, point), IsOk());
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kFailed));
}

// One that cannot be opened to be written out is in no commit either, though
// its fsync has told of nothing: a proof of the commit is none of its data.
TEST_F(Ext4SyncPointTest, AFileThatCannotBeOpenedKeepsItsRow) {
  MakeOldFile();
  StartOnExt4();
  InodeId f = Written("f");
  MadeDir("d");
  TakeCalls();
  OpenByHandleFailures() = {EMFILE};
  SyncPoint point = Committed();
  ASSERT_THAT(OpenByHandleFailures(), IsEmpty());
  EXPECT_THAT(GetErrnoFromStatus(point.object_failure()), IsOkAndHolds(EMFILE));
  EXPECT_THAT(TakeCalls(), ElementsAre("fsync")) << "its data is not written";
  MadeDir("proof");
  ASSERT_TRUE(point.Proved(ctx_));
  ASSERT_THAT(EndPoint(ctx_, point), IsOk());
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kWritten));
}

// On a mount that may keep times in memory (lazytime, or dcfs cannot read
// whether it does) no commit has a time that changed alone: every file with a
// row has its own fsync, and one that is not due keeps its row, wherever in the
// walk it comes (known_bugs/writeback_lazytime_no_fsync,
// writeback_lazytime_read).
TEST_F(Ext4SyncPointTest, WhereTimesStayInMemoryEveryFileHasItsFsync) {
  MakeOldFile();
  MakeOldFileAt(Path("g"));
  StartOnExt4();
  ctx_.source_mount_id = 0;  // No mount has it.
  InodeId f = Look("f");
  InodeId g = Look("g");
  InodeId read = std::min(f, g);
  InodeId changed = std::max(f, g);
  ASSERT_THAT(MarkAtimeDirty(ctx_, read), IsOk());
  ASSERT_EQ(Chmod(changed, kOwnerOnly).error, 0);
  TakeCalls();
  SyncPoint point({.mutation = ctx_.dirty.seq, .atime = 0});
  ASSERT_THAT(EndPoint(ctx_, point), IsOk());
  EXPECT_THAT(TakeCalls(), ElementsAre("fsync", "fsync"));
  MadeDir("d");
  ASSERT_THAT(EndPoint(ctx_, point), IsOk());
  EXPECT_THAT(NeedsOf(read), Needs(DirtyNeeds::kChanged));
  EXPECT_THAT(NeedsOf(changed), IsOkAndHolds(std::nullopt));
}

// An unseen store's row drives no point (schema.sql, dirty.reason), though a
// point met it too young for its bounds.
TEST_F(Ext4SyncPointTest, AnUnseenStoresRowThatIsLeftDrivesNoPoint) {
  MakeOldFile();
  StartOnExt4();
  InodeId f = Look("f");
  MadeDir("d");
  uint64_t old = ctx_.dirty.seq;
  ASSERT_THAT(MarkUnseenStore(ctx_, f), IsOk());
  SyncPoint point({.mutation = old, .atime = old});
  ASSERT_THAT(EndPoint(ctx_, point), IsOk());
  ASSERT_TRUE(point.AwaitsProof());
  ASSERT_OK_AND_ASSIGN(OldestDirty left, point.Left(ctx_));
  EXPECT_EQ(left.mutation, 0);
  EXPECT_EQ(left.atime, 0);
}

// What the commit covers, however young, waits for the proof and drives no
// other point, nor does a file that no point may clear.
TEST_F(Ext4SyncPointTest, WhatTheCommitCoversIsNotLeft) {
  for (std::string_view name : {"f", "g", "open"}) MakeOldFileAt(Path(name));
  StartOnExt4();
  Written("f");
  InodeId being_written = Look("open");
  auto [open, fh] = Open(being_written, O_WRONLY);
  ASSERT_EQ(open.error, 0);
  uint64_t old = ctx_.dirty.seq;
  InodeId g = Look("g");
  ASSERT_EQ(Chmod(g, kOwnerOnly).error, 0);
  SyncPoint point({.mutation = old, .atime = old});
  ASSERT_THAT(EndPoint(ctx_, point), IsOk());
  ASSERT_TRUE(point.AwaitsProof());
  ASSERT_OK_AND_ASSIGN(OldestDirty left, point.Left(ctx_));
  EXPECT_EQ(left.mutation, 0);
  EXPECT_EQ(left.atime, 0);
  ASSERT_EQ(Release(being_written, fh).error, 0);
}

// An access time that is left waits as access times do, not as a change.
TEST_F(Ext4SyncPointTest, AnAccessTimeIsLeftAsOne) {
  MakeOldFile();
  StartOnExt4();
  InodeId f = Look("f");
  MadeDir("d");
  uint64_t old = ctx_.dirty.seq;
  SyncPoint first({.mutation = old, .atime = old});
  ASSERT_THAT(EndPoint(ctx_, first), IsOk());
  ASSERT_THAT(MarkAtimeDirty(ctx_, f), IsOk());
  SyncPoint idle({.mutation = old, .atime = old}, &first);
  ASSERT_THAT(EndPoint(ctx_, idle), IsOk());
  ASSERT_OK_AND_ASSIGN(OldestDirty left, idle.Left(ctx_));
  EXPECT_EQ(left.mutation, 0);
  EXPECT_GT(left.atime, old);
}

// Row F3233: requests are served between a file's write-out and the commit.
// What is written then is in neither: the commit takes no data that has no
// blocks yet, nor its size (//test/qemu:kernel_facts_ext4_append_test), so the
// row stays (known_bugs/writeback_written_between).
TEST_F(Ext4SyncPointTest, AFileWrittenSinceItsWriteOutKeepsItsRow) {
  MakeOldFile();
  StartOnExt4();
  InodeId f = Written("f");
  SyncPoint point = PointOfAll();
  TakeCalls();
  ASSERT_THAT(point.Step(ctx_), IsOkAndHolds(true));
  ASSERT_THAT(TakeCalls(), ElementsAre("sync_file_range"));
  Written("f");
  TakeCalls();
  ASSERT_THAT(EndPoint(ctx_, point), IsOk());
  ASSERT_THAT(TakeCalls(), ElementsAre("fsync"));
  MadeDir("d");
  ASSERT_TRUE(point.Proved(ctx_));
  ASSERT_THAT(EndPoint(ctx_, point), IsOk());
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kWritten));
}

// The same of one that had only changed when the walk passed it: it was not
// written out at all, and its row is a written file's by the commit.
TEST_F(Ext4SyncPointTest, AChangedFileWrittenSinceTheWalkKeepsItsRow) {
  MakeOldFile();
  MakeOldFileAt(Path("g"));
  StartOnExt4();
  // The walk goes by number, and stops at the written one.
  bool f_first = Look("f") < Look("g");
  std::string_view passed = f_first ? "f" : "g";
  InodeId id = Look(passed);
  ASSERT_EQ(Chmod(id, kOwnerOnly).error, 0);
  ASSERT_LT(id, Written(f_first ? "g" : "f"));
  SyncPoint point = PointOfAll();
  TakeCalls();
  ASSERT_THAT(point.Step(ctx_), IsOkAndHolds(true));
  ASSERT_THAT(TakeCalls(), ElementsAre("sync_file_range"));
  ASSERT_THAT(NeedsOf(id), Needs(DirtyNeeds::kChanged));
  Written(passed);
  TakeCalls();
  ASSERT_THAT(EndPoint(ctx_, point), IsOk());
  ASSERT_THAT(TakeCalls(), ElementsAre("fsync"));
  MadeDir("d");
  ASSERT_TRUE(point.Proved(ctx_));
  ASSERT_THAT(EndPoint(ctx_, point), IsOk());
  EXPECT_THAT(NeedsOf(id), Needs(DirtyNeeds::kWritten));
}

// The same of its own fsync, where times stay in memory
// (known_bugs/writeback_written_between_lazytime).
TEST_F(Ext4SyncPointTest, AFileWrittenSinceItsFsyncKeepsItsRow) {
  MakeOldFile();
  StartOnExt4();
  ctx_.source_mount_id = 0;  // No mount has it.
  InodeId f = Written("f");
  SyncPoint point = PointOfAll();
  TakeCalls();
  ASSERT_THAT(point.Step(ctx_), IsOkAndHolds(true));
  ASSERT_THAT(TakeCalls(), ElementsAre("fsync"));
  Written("f");
  ASSERT_THAT(EndPoint(ctx_, point), IsOk());
  MadeDir("d");
  ASSERT_THAT(EndPoint(ctx_, point), IsOk());
  EXPECT_THAT(NeedsOf(f), Needs(DirtyNeeds::kWritten));
}

// A row that is made while the point runs drives the next.
TEST_F(Ext4SyncPointTest, ARowMadeMeanwhileDrivesTheNextPoint) {
  MakeOldFile();
  StartOnExt4();
  InodeId f = Look("f");
  MadeDir("d");
  SyncPoint point = Committed();
  EXPECT_FALSE(point.SomethingChanged(ctx_));
  ASSERT_OK_AND_ASSIGN(OldestDirty none, point.Left(ctx_));
  EXPECT_EQ(none.mutation, 0);
  ASSERT_THAT(MarkDirty(ctx_, std::vector<InodeId>{f}), IsOk());
  EXPECT_TRUE(point.SomethingChanged(ctx_));
  ASSERT_OK_AND_ASSIGN(OldestDirty made, point.Left(ctx_));
  EXPECT_NE(made.mutation, 0);
}

// A program's own sync has the syncfs's answer, as natively, and dcfs asks the
// filesystem for no change to prove it: one frozen would keep every request
// waiting. So its rows wait like all others.
TEST_F(Ext4SyncPointTest, AProgramsSyncLeavesTheRowsToALaterProof) {
  StartOnExt4();
  MadeDir("d");
  std::vector<InodeId> before = Dirty();
  TakeCalls();
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  std::vector<std::string> calls = {"syncfs"};
  // (A stopped one whose syncfs does not say so, on 6.12.)
  if (!ctx_.syncfs_fails_if_stopped) calls.emplace_back("fsync");
  EXPECT_EQ(TakeCalls(), calls);
  EXPECT_EQ(Dirty(), before);
}

enum class Fails { kStatement, kCommit };

struct PointFault {
  std::string_view name;
  SyncScheme scheme;
  // What fails, each one of a point in turn.
  Fails fails;
};

// Every statement of a sync point fails in turn, and every commit, as a cache
// disk's error or a full one fails them (SQLite interrupts the statement and
// rolls its transaction back). Each time: no row goes of what is not durable; a
// file whose data was not written keeps its row and its program is told, though
// the kernel told dcfs and tells once; and the next point, after a change, does
// all the rest.
class PointUnderFaultsTest : public Ext4SyncPointTest,
                             public testing::WithParamInterface<PointFault> {
 protected:
  void SetUp() override {
    Ext4SyncPointTest::SetUp();
    ctx_.now = [&clock = clock_] { return clock.TimeNow(); };
    ctx_.writeback = {.period = WritebackSettings::kKernelPeriod,
                      .expiry = kExpiry};
  }

  // The failure of a round: the `at`th of those seen while it is armed.
  struct Fault {
    Fails fails = Fails::kStatement;
    int at = 0;
    int seen = 0;
    bool Now(Fails what) { return what == fails && ++seen == at; }
  };
  // What a round changes, and what the point has to do for it.
  struct Changed {
    InodeId dir = 0;       // An old directory: something is made in it.
    InodeId made = 0;      // What is made: the directory's fsync covers it.
    InodeId moded = 0;     // An old file in it, chmodded.
    InodeId written = 0;   // An old file in it, written.
    InodeId read = 0;      // An old file in the root: its access time.
    InodeId gone = 0;      // A row that outlived its inode.
    InodeId not_kept = 0;  // A new file whose data the disk refuses.
  };
  static constexpr absl::Duration kLongEnough = absl::Hours(48);

  void MakeOldTree();
  void Change(int round, Changed &changed);
  // A due point with the fault armed.
  void PointWithFault();
  // What the calls that a point has made leave durable: all that may go.
  static std::vector<InodeId> DurableByFsyncs(
      const Changed &changed, const std::vector<InodeId> &synced);
  static std::vector<InodeId> DurableByCommit(
      const Changed &changed, const std::vector<InodeId> &synced,
      const std::vector<std::string> &calls);
  void ExpectOnlyDurableRowsGone(SyncScheme scheme, const Changed &changed);
  void ExpectTheProgramIsTold(const Changed &changed);
  void ExpectTheNextPointDoesTheRest(int round, const Changed &changed);

  absl::SimulatedClock clock_{absl::FromUnixSeconds(1'800'000'000)};
  Fault fault_;
};

void PointUnderFaultsTest::MakeOldTree() {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("dir"), 0700), IsOk());
  for (std::string_view name : {"dir/moded", "dir/written", "read"}) {
    MakeOldFileAt(Path(name));
  }
}

void PointUnderFaultsTest::Change(int round, Changed &changed) {
  changed.dir = Look("dir");
  auto in_dir = [&test = *this, dir = changed.dir](std::string_view name) {
    auto [reply, entry] = test.Lookup(dir, name);
    EXPECT_EQ(reply.error, 0) << name;
    return static_cast<InodeId>(entry.nodeid);
  };
  changed.moded = in_dir("moded");
  changed.written = in_dir("written");
  changed.read = Look("read");
  auto [reply, made] = Mkdir(changed.dir, absl::StrCat("made", round));
  ASSERT_EQ(reply.error, 0);
  changed.made = made;
  ASSERT_EQ(Chmod(changed.moded, 0600).error, 0);
  OpenAndRelease(changed.written, O_WRONLY);
  ASSERT_THAT(MarkAtimeDirty(ctx_, changed.read), IsOk());
  constexpr InodeId kPastEveryInode = InodeId{1} << 30;
  changed.gone = kPastEveryInode + round;
  ASSERT_THAT(MarkDirty(ctx_, std::vector<InodeId>{changed.gone}), IsOk());
  std::string bad = absl::StrCat("not_kept", round);
  Created created = Create(changed.dir, bad, O_WRONLY);
  ASSERT_EQ(created.reply.error, 0);
  ASSERT_EQ(Release(created.id, created.fh).error, 0);
  changed.not_kept = created.id;
  FsyncFailsFor() = InoOf(Path(absl::StrCat("dir/", bad)));
  FsyncFailsOnce() = true;
}

void PointUnderFaultsTest::PointWithFault() {
  ::sqlite3 *db = db_.Get();
  ASSERT_EQ(
      sqlite3_trace_v2(
          db, SQLITE_TRACE_STMT,
          [](unsigned /*event*/, void *absl_nonnull fault,
             void *absl_nullable /*statement*/, void *absl_nullable /*sql*/) {
            if (static_cast<Fault *>(fault)->Now(Fails::kStatement)) {
              sqlite3_interrupt(HarnessDb());
            }
            return 0;
          },
          &fault_),
      SQLITE_OK);
  sqlite3_commit_hook(
      db,
      [](void *absl_nonnull fault) {
        return static_cast<Fault *>(fault)->Now(Fails::kCommit) ? 1 : 0;
      },
      &fault_);
  EndSyncPoint();
  sqlite3_commit_hook(db, nullptr, nullptr);
  ASSERT_EQ(sqlite3_trace_v2(db, 0, nullptr, nullptr), SQLITE_OK);
}

std::vector<InodeId> PointUnderFaultsTest::DurableByFsyncs(
    const Changed &changed, const std::vector<InodeId> &synced) {
  std::vector<InodeId> durable;
  if (absl::c_linear_search(synced, changed.read)) {
    durable.push_back(changed.read);
  }
  // A directory's fsync covers what was made in it; the files it holds have
  // theirs after it.
  auto after = absl::c_find(synced, changed.dir);
  if (after == synced.end()) return durable;
  durable.insert(durable.end(), after, synced.end());
  durable.push_back(changed.made);
  return durable;
}

std::vector<InodeId> PointUnderFaultsTest::DurableByCommit(
    const Changed &changed, const std::vector<InodeId> &synced,
    const std::vector<std::string> &calls) {
  // The commit, and the last question after the files' own fsyncs.
  if (absl::c_count(calls, "BTRFS_IOC_START_SYNC") != 2 ||
      calls.back() != "BTRFS_IOC_START_SYNC") {
    return {};
  }
  std::vector<InodeId> durable = {changed.dir, changed.made, changed.moded,
                                  changed.read};
  durable.insert(durable.end(), synced.begin(), synced.end());
  return durable;
}

void PointUnderFaultsTest::ExpectOnlyDurableRowsGone(SyncScheme scheme,
                                                     const Changed &changed) {
  std::vector<InodeId> synced = TakeSynced();
  std::vector<std::string> calls = TakeCalls();
  std::vector<InodeId> durable;
  if (scheme == SyncScheme::kEachObject) {
    durable = DurableByFsyncs(changed, synced);
  } else if (scheme == SyncScheme::kOneCommit) {
    durable = DurableByCommit(changed, synced, calls);
  }
  // (ext4's commit is proved by no change yet. The file whose fsync failed was
  // synced in vain.)
  std::erase(durable, changed.not_kept);
  std::vector<InodeId> left = Dirty();
  for (InodeId id : {changed.dir, changed.made, changed.moded, changed.written,
                     changed.read, changed.not_kept}) {
    EXPECT_TRUE(absl::c_linear_search(left, id) ||
                absl::c_linear_search(durable, id))
        << "the row of " << id << " went; synced " << absl::StrJoin(synced, " ")
        << "; calls " << absl::StrJoin(calls, " ");
  }
}

void PointUnderFaultsTest::ExpectTheProgramIsTold(const Changed &changed) {
  auto [open, fh] = Open(changed.not_kept, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  EXPECT_EQ(Fsync(changed.not_kept, fh).error, -EIO);
  EXPECT_EQ(Fsync(changed.not_kept, fh).error, 0) << "once";
  ASSERT_EQ(Release(changed.not_kept, fh).error, 0);
}

void PointUnderFaultsTest::ExpectTheNextPointDoesTheRest(
    int round, const Changed &changed) {
  // The second change proves ext4's commit.
  for (std::string_view name : {"change", "proof"}) {
    MadeDir(absl::StrCat(name, round));
    clock_.AdvanceTime(name == "change" ? kLongEnough : absl::ZeroDuration());
    EndSyncPoint();
  }
  std::vector<InodeId> left = Dirty();
  for (InodeId id : {changed.dir, changed.made, changed.moded, changed.written,
                     changed.read, changed.gone}) {
    EXPECT_THAT(left, Not(Contains(id)));
  }
  EXPECT_THAT(NeedsOf(changed.not_kept), Needs(DirtyNeeds::kFailed));
  TakeSynced();
  TakeCalls();
}

// The scheme's points with each `fails` failing, one a round, until none is
// left to fail.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(PointUnderFaultsTest, LosesNothing) {
  const auto &[name, scheme, fails] = GetParam();
  ASSERT_NO_FATAL_FAILURE(MakeOldTree());
  StartOnBtrfs();
  ctx_.filesystem.sync_scheme = scheme;
  // No mount has it, so ext4 may hold times back, and fsyncs every file.
  ctx_.source_mount_id = 0;
  int round = 0;
  do {
    ++round;
    SCOPED_TRACE(absl::StrCat("round ", round));
    fault_ = {.fails = fails, .at = round};
    Changed changed;
    ASSERT_NO_FATAL_FAILURE(Change(round, changed));
    TakeSynced();
    TakeCalls();
    clock_.AdvanceTime(kLongEnough);
    ASSERT_NO_FATAL_FAILURE(PointWithFault());
    ExpectOnlyDurableRowsGone(scheme, changed);
    if (scheme == SyncScheme::kOneCommitProvedLater) {
      // The proof, and what the point does with it.
      MadeDir(absl::StrCat("proves", round));
      ASSERT_NO_FATAL_FAILURE(PointWithFault());
    }
    ASSERT_NO_FATAL_FAILURE(ExpectTheProgramIsTold(changed));
    ASSERT_NO_FATAL_FAILURE(ExpectTheNextPointDoesTheRest(round, changed));
  } while (fault_.seen >= fault_.at && !HasFailure());
  // Chosen: fewer would be a point that does nothing.
  EXPECT_GT(round, fails == Fails::kStatement ? 20 : 2);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, PointUnderFaultsTest,
    testing::Values(PointFault{"EachStatementOfAPointOfFsyncs",
                               SyncScheme::kEachObject, Fails::kStatement},
                    PointFault{"EachCommitOfAPointOfFsyncs",
                               SyncScheme::kEachObject, Fails::kCommit},
                    PointFault{"EachStatementOfAPointOfOneCommit",
                               SyncScheme::kOneCommit, Fails::kStatement},
                    PointFault{"EachCommitOfAPointOfOneCommit",
                               SyncScheme::kOneCommit, Fails::kCommit},
                    PointFault{"EachStatementOfAPointProvedLater",
                               SyncScheme::kOneCommitProvedLater,
                               Fails::kStatement},
                    PointFault{"EachCommitOfAPointProvedLater",
                               SyncScheme::kOneCommitProvedLater,
                               Fails::kCommit}),
    bedrock::CaseName());

}  // namespace
}  // namespace dcfs
