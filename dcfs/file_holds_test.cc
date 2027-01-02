// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// FileHolds by itself, over a cache with no source: when a hold has its row,
// and which holds are unmarked; and the log line of a change whose mark names
// another file. What opens, releases and stops make of them,
// and the cache's mark, are dir_cache_fs_open_test.cc's and
// dir_cache_fs_restart_test.cc's.
#include "dcfs/file_holds.h"

#include <fcntl.h>
#include <sys/types.h>

#include <array>
#include <cstdarg>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "absl/base/log_severity.h"
#include "absl/functional/any_invocable.h"
#include "absl/log/scoped_mock_log.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/cache_mark.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/sorted_keys.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/testonly/seeded_bitgen.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "ringwork/co.h"
#include "ringwork/testonly/fake_io.h"

namespace dcfs {
namespace {

// What another request does amid the next making, or the next removal, of the
// mark: before the file is there, and once it is gone.
struct Amid {
  absl::AnyInvocable<void() &&> making;
  absl::AnyInvocable<void() &&> removal;
};

Amid &GetAmid() {
  static Amid *amid = new Amid();
  return *amid;
}

// Runs `other` if there is one, once. Whether there was.
bool RunOnce(absl::AnyInvocable<void() &&> &other) {
  if (other == nullptr) return false;
  std::exchange(other, nullptr)();
  return true;
}

}  // namespace
}  // namespace dcfs

extern "C" {

int __real_openat64(int dirfd, const char *path, int flags, ...);
int __real_unlinkat(int dirfd, const char *path, int flags);
// The prototype of each function the linker's --wrap calls instead.
decltype(__real_openat64) __wrap_openat64;
decltype(__real_unlinkat) __wrap_unlinkat;

int __wrap_openat64(int dirfd, const char *path, int flags, ...) {
  va_list ap;
  va_start(ap, flags);
  mode_t mode = (flags & O_CREAT) != 0 ? va_arg(ap, mode_t) : 0;
  va_end(ap);
  if ((flags & O_CREAT) != 0 && dcfs::RunOnce(dcfs::GetAmid().making)) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "openat64"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
  }
  return __real_openat64(dirfd, path, flags, mode);
}

int __wrap_unlinkat(int dirfd, const char *path, int flags) {
  int rc = __real_unlinkat(dirfd, path, flags);
  if (rc == 0 && dcfs::RunOnce(dcfs::GetAmid().removal)) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "unlinkat"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
  }
  return rc;
}

}  // extern "C"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::_;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsNull;
using ::testing::Not;
using ::testing::Optional;

constexpr InodeId kFile = 20;
constexpr InodeId kOther = 21;

class FileHoldsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(db_,
                         sqlite3::ConnectionFactory{.path = db_path_}.Open());
    ASSERT_THAT(Migrate(db_, RootIdentity{.backing_ino = 1,
                                          .backing_gen = 0,
                                          .btime = std::nullopt}),
                IsOk());
    for (InodeId id : {kFile, kOther}) {
      ASSERT_THAT(db_.Exec(absl::StrCat("INSERT INTO inodes (id, backing_ino, "
                                        "backing_gen, fuse_gen) VALUES (",
                                        id, ", ", id, ", 0, 1)")),
                  IsOk());
    }
  }

  // From now on `id`'s held_inodes row cannot be written.
  absl::Status RefuseRowOf(InodeId id) {
    return db_.Exec(
        absl::StrCat("CREATE TEMP TRIGGER refuse_held BEFORE INSERT ON "
                     "held_inodes WHEN NEW.inode = ",
                     id, " BEGIN SELECT RAISE(FAIL, 'refused'); END"));
  }
  absl::Status RefuseNoRow() { return db_.Exec("DROP TRIGGER refuse_held"); }

  std::string db_path_ = ":memory:";
  sqlite3::Connection db_;
  MountFds mounts_;
  absl::BitGen bitgen_ = SeededBitGen();
  Context ctx_{.db = db_, .mounts = mounts_, .rng = bitgen_};
  FileHolds holds_{ctx_};
  AnswerMark mark_{ctx_.answers, std::to_array({kFile, kOther})};
};

TEST_F(FileHoldsTest, AHoldHasItsRowForAsLongAsItLasts) {
  EXPECT_TRUE(holds_.Hold(mark_, kFile));
  EXPECT_FALSE(holds_.Hold(mark_, kFile));
  EXPECT_TRUE(holds_.Holds(kFile));
  EXPECT_THAT(SortedKeys(*ctx_.open_files), ElementsAre(kFile));
  EXPECT_THAT(IsHeld(ctx_, kFile), IsOkAndHolds(false));
  ASSERT_THAT(holds_.Reconcile(mark_, kFile), IsOk());
  EXPECT_THAT(IsHeld(ctx_, kFile), IsOkAndHolds(true));
  EXPECT_THAT(IsHeld(ctx_, kOther), IsOkAndHolds(false));

  holds_.LetGo(mark_, kFile);
  EXPECT_FALSE(holds_.Holds(kFile));
  ASSERT_THAT(holds_.Reconcile(mark_, kFile), IsOk());
  EXPECT_THAT(IsHeld(ctx_, kFile), IsOkAndHolds(false));
}

TEST_F(FileHoldsTest, TheRowIsLeftAsItIsWhileTheFileIsOpenForWriting) {
  holds_.Hold(mark_, kFile);
  holds_.BeginWriting(mark_, kFile);
  EXPECT_TRUE(holds_.IsWriting(kFile));
  EXPECT_THAT(SortedKeys(*ctx_.open_for_write), ElementsAre(kFile));
  ASSERT_THAT(holds_.Reconcile(mark_, kFile), IsOk());
  EXPECT_THAT(IsHeld(ctx_, kFile), IsOkAndHolds(false));

  holds_.EndWriting(mark_, kFile);
  EXPECT_FALSE(holds_.IsWriting(kFile));
  ASSERT_THAT(holds_.Reconcile(mark_, kFile), IsOk());
  EXPECT_THAT(IsHeld(ctx_, kFile), IsOkAndHolds(true));
}

TEST_F(FileHoldsTest, AHoldIsUnmarkedUntilItsRowIsWritten) {
  ASSERT_THAT(RefuseRowOf(kFile), IsOk());
  holds_.Hold(mark_, kFile);
  EXPECT_THAT(holds_.Reconcile(mark_, kFile), Not(IsOk()));
  EXPECT_TRUE(holds_.AnyUnmarked());
  EXPECT_THAT(SortedKeys(*ctx_.unmarked_holds), ElementsAre(kFile));
  EXPECT_THAT(holds_.WriteUnmarked(), Not(IsOk()));
  EXPECT_TRUE(holds_.AnyUnmarked());

  ASSERT_THAT(RefuseNoRow(), IsOk());
  EXPECT_THAT(holds_.WriteUnmarked(), IsOk());
  EXPECT_FALSE(holds_.AnyUnmarked());
  EXPECT_THAT(IsHeld(ctx_, kFile), IsOkAndHolds(true));
}

TEST_F(FileHoldsTest, OneRowThatCannotBeWrittenKeepsNoOtherWaiting) {
  ASSERT_THAT(RefuseRowOf(kFile), IsOk());
  for (InodeId id : {kFile, kOther}) {
    holds_.Hold(mark_, id);
    holds_.NoteUnmarked(mark_, id);
  }
  EXPECT_THAT(holds_.WriteUnmarked(), Not(IsOk()));
  EXPECT_THAT(IsHeld(ctx_, kOther), IsOkAndHolds(false));
  // The next call goes on with the other, before it tries the first again.
  EXPECT_THAT(holds_.WriteUnmarked(), Not(IsOk()));
  EXPECT_THAT(IsHeld(ctx_, kOther), IsOkAndHolds(true));
  EXPECT_THAT(SortedKeys(*ctx_.unmarked_holds), ElementsAre(kFile));
}

TEST_F(FileHoldsTest, ARecordEndsTheUnmarkedHoldOfAFileThatIsHeldNoMore) {
  holds_.Hold(mark_, kFile);
  holds_.NoteUnmarked(mark_, kFile);
  holds_.MarkRecorded(mark_, kFile);
  EXPECT_TRUE(holds_.AnyUnmarked());
  holds_.LetGo(mark_, kFile);
  holds_.MarkRecorded(mark_, kFile);
  EXPECT_FALSE(holds_.AnyUnmarked());
}

// Its hold has ended, so its row is the next start's to end; and the mutation's
// row that was kept for it is the next sync point's to clear.
TEST_F(FileHoldsTest, AHoldThatEndedIsNotUnmarkedThoughItsRowStays) {
  holds_.Hold(mark_, kFile);
  ASSERT_THAT(holds_.Reconcile(mark_, kFile), IsOk());
  ASSERT_THAT(db_.Exec(absl::StrCat("INSERT INTO dirty (inode, seq) VALUES (",
                                    kFile, ", 1)")),
              IsOk());
  holds_.NoteUnmarked(mark_, kFile);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER keep_held BEFORE DELETE ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  ctx_.dirty.any = false;
  holds_.LetGo(mark_, kFile);
  EXPECT_THAT(holds_.Reconcile(mark_, kFile), Not(IsOk()));
  EXPECT_THAT(IsHeld(ctx_, kFile), IsOkAndHolds(true));
  EXPECT_FALSE(holds_.AnyUnmarked());
  EXPECT_TRUE(ctx_.dirty.any);
}

// Such a change is a broken invariant of dcfs: made all the same, and logged.
// No proof, and none was tried: what is looked at is a line of the log.
TEST_F(FileHoldsTest, AChangeThatItsMarkDoesNotNameIsLogged) {
  AnswerMark other(ctx_.answers, kOther);
  absl::ScopedMockLog log(absl::MockLogDefault::kDisallowUnexpected);
  EXPECT_CALL(log, Log(absl::LogSeverity::kError, _,
                       HasSubstr("inode 20 changes with no mark of it")));
  log.StartCapturingLogs();
  holds_.Hold(mark_, kFile);
  holds_.LetGo(other, kFile);
  EXPECT_FALSE(holds_.Holds(kFile));
}

// Two requests at once that change the cache's mark, an open of kFile that
// cannot be recorded and the making of the mark: one comes in between a system
// call of the other (formal/full_cache_two.tla). dcfs answers one request at a
// time still, so this is the one place that runs them so.
// No proof: crux has no second request that comes amid a system call of the
// first.
class MarkOrderTest : public FileHoldsTest {
 protected:
  void SetUp() override {
    // A cache in memory has no row to make durable, and refuses.
    db_path_ = absl::StrCat(
        ::testing::TempDir(), "/",
        ::testing::UnitTest::GetInstance()->current_test_info()->name(), ".db");
    ASSERT_NO_FATAL_FAILURE(FileHoldsTest::SetUp());
    ASSERT_OK_AND_ASSIGN(FileDescriptor dir,
                         BackingOpenat(DirFd::Cwd(), ::testing::TempDir(),
                                       O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    cache_mark_.emplace(std::move(dir), "db");
    ctx_.mark = &*cache_mark_;
    holds_.Hold(mark_, kFile);
  }
  void TearDown() override {
    GetAmid() = {};
    if (cache_mark_.has_value()) EXPECT_THAT(cache_mark_->Remove(), IsOk());
  }

  // Each request has an Io of its own, as if on a thread of its own.
  co::FakeIo open_io_;
  co::FakeIo maker_io_;
  std::optional<CacheMark> cache_mark_;
};

TEST_F(MarkOrderTest, AnOpenThatComesAsTheMarkIsMadeTakesItAway) {
  AssertMayWaitForDisk();
  co::Request<absl::StatusOr<bool>> open(open_io_, holds_.OpenUnmarked(kFile));
  co::Request<absl::StatusOr<bool>> maker(maker_io_, holds_.MakeMark());
  GetAmid().making = [&] { open.Start(); };
  maker.Start();
  EXPECT_THAT(maker.result(), Optional(IsOkAndHolds(true)));
  open_io_.inbox().FinishAnswered();
  ASSERT_THAT(open.result(), Optional(IsOkAndHolds(true)));
  EXPECT_TRUE(holds_.AnyUnmarked());
  EXPECT_TRUE(cache_mark_->IsMissing());
  EXPECT_THAT(cache_mark_->IsThere(), IsOkAndHolds(false));
}

TEST_F(MarkOrderTest, TheMarkIsNotMadeAsAnOpenTakesItAway) {
  AssertMayWaitForDisk();
  ASSERT_THAT(cache_mark_->Make(), IsOk());
  co::Request<absl::StatusOr<bool>> open(open_io_, holds_.OpenUnmarked(kFile));
  co::Request<absl::StatusOr<bool>> maker(maker_io_, holds_.MakeMark());
  GetAmid().removal = [&] { maker.Start(); };
  open.Start();
  EXPECT_THAT(open.result(), Optional(IsOkAndHolds(true)));
  maker_io_.inbox().FinishAnswered();
  ASSERT_THAT(maker.result(), Optional(IsOkAndHolds(false)));
  EXPECT_TRUE(holds_.AnyUnmarked());
  EXPECT_TRUE(cache_mark_->IsMissing());
  EXPECT_THAT(cache_mark_->IsThere(), IsOkAndHolds(false));
}

// Who is cancelled as it waits for the other has changed nothing.
TEST_F(MarkOrderTest, WhoIsCancelledAsItWaitsChangesNothing) {
  AssertMayWaitForDisk();
  {
    co::Request<absl::StatusOr<bool>> open(open_io_,
                                           holds_.OpenUnmarked(kFile));
    co::Request<absl::StatusOr<bool>> maker(maker_io_, holds_.MakeMark());
    GetAmid().making = [&] {
      open.Start();
      open.Cancel();
    };
    maker.Start();
    open_io_.inbox().FinishAnswered();
    EXPECT_THAT(maker.result(), Optional(IsOkAndHolds(true)));
    ASSERT_THAT(open.result(), Optional(Not(IsOk())));
    EXPECT_FALSE(holds_.AnyUnmarked());
    EXPECT_THAT(cache_mark_->IsThere(), IsOkAndHolds(true));
  }
  co::Request<absl::StatusOr<bool>> open(open_io_, holds_.OpenUnmarked(kFile));
  co::Request<absl::StatusOr<bool>> maker(maker_io_, holds_.MakeMark());
  GetAmid().removal = [&] {
    maker.Start();
    maker.Cancel();
  };
  open.Start();
  maker_io_.inbox().FinishAnswered();
  EXPECT_THAT(open.result(), Optional(IsOkAndHolds(true)));
  ASSERT_THAT(maker.result(), Optional(Not(IsOk())));
  EXPECT_THAT(cache_mark_->IsThere(), IsOkAndHolds(false));
}

TEST(FileHoldsContextTest, TheContextPointsIntoItForAsLongAsItLives) {
  sqlite3::Connection db;
  MountFds mounts;
  absl::BitGen bitgen = SeededBitGen();
  Context ctx{.db = db, .mounts = mounts, .rng = bitgen};
  {
    FileHolds holds(ctx);
    EXPECT_EQ(ctx.open_for_write, &holds.Writing());
  }
  EXPECT_THAT(ctx.open_for_write, IsNull());
  EXPECT_THAT(ctx.open_files, IsNull());
  EXPECT_THAT(ctx.unmarked_holds, IsNull());
}

TEST(FileHoldsContextTest, ItsEndLeavesTheContextToOneThatCameAfterIt) {
  sqlite3::Connection db;
  MountFds mounts;
  absl::BitGen bitgen = SeededBitGen();
  Context ctx{.db = db, .mounts = mounts, .rng = bitgen};
  auto first = std::make_unique<FileHolds>(ctx);
  FileHolds second(ctx);
  AnswerMark mark(ctx.answers, kFile);
  second.BeginWriting(mark, kFile);
  second.Hold(mark, kFile);
  second.NoteUnmarked(mark, kFile);
  first.reset();
  ASSERT_EQ(ctx.open_for_write, &second.Writing());
  EXPECT_THAT(SortedKeys(*ctx.open_files), ElementsAre(kFile));
  EXPECT_THAT(SortedKeys(*ctx.unmarked_holds), ElementsAre(kFile));
}

}  // namespace
}  // namespace dcfs
