// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// FileHolds by itself, over a cache with no source: when a hold has its row,
// and which holds are unmarked. What opens, releases and stops make of them,
// and the cache's mark, are dir_cache_fs_open_test.cc's and
// dir_cache_fs_restart_test.cc's.
#include "dcfs/file_holds.h"

#include <memory>
#include <optional>

#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/sqlite.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/sorted_keys.h"
#include "dcfs/testonly/seeded_bitgen.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::IsNull;
using ::testing::Not;

constexpr InodeId kFile = 20;
constexpr InodeId kOther = 21;

class FileHoldsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(db_,
                         sqlite3::ConnectionFactory{.path = ":memory:"}.Open());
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

  sqlite3::Connection db_;
  MountFds mounts_;
  absl::BitGen bitgen_ = SeededBitGen();
  Context ctx_{.db = db_, .mounts = mounts_, .rng = bitgen_};
  FileHolds holds_{ctx_};
};

TEST_F(FileHoldsTest, AHoldHasItsRowForAsLongAsItLasts) {
  EXPECT_TRUE(holds_.Hold(kFile));
  EXPECT_FALSE(holds_.Hold(kFile));
  EXPECT_TRUE(holds_.Holds(kFile));
  EXPECT_THAT(SortedKeys(*ctx_.open_files), ElementsAre(kFile));
  EXPECT_THAT(IsHeld(ctx_, kFile), IsOkAndHolds(false));
  ASSERT_THAT(holds_.Reconcile(kFile), IsOk());
  EXPECT_THAT(IsHeld(ctx_, kFile), IsOkAndHolds(true));
  EXPECT_THAT(IsHeld(ctx_, kOther), IsOkAndHolds(false));

  holds_.LetGo(kFile);
  EXPECT_FALSE(holds_.Holds(kFile));
  ASSERT_THAT(holds_.Reconcile(kFile), IsOk());
  EXPECT_THAT(IsHeld(ctx_, kFile), IsOkAndHolds(false));
}

TEST_F(FileHoldsTest, TheRowIsLeftAsItIsWhileTheFileIsOpenForWriting) {
  holds_.Hold(kFile);
  holds_.BeginWriting(kFile);
  EXPECT_TRUE(holds_.IsWriting(kFile));
  EXPECT_THAT(SortedKeys(*ctx_.open_for_write), ElementsAre(kFile));
  ASSERT_THAT(holds_.Reconcile(kFile), IsOk());
  EXPECT_THAT(IsHeld(ctx_, kFile), IsOkAndHolds(false));

  holds_.EndWriting(kFile);
  EXPECT_FALSE(holds_.IsWriting(kFile));
  ASSERT_THAT(holds_.Reconcile(kFile), IsOk());
  EXPECT_THAT(IsHeld(ctx_, kFile), IsOkAndHolds(true));
}

TEST_F(FileHoldsTest, AHoldIsUnmarkedUntilItsRowIsWritten) {
  ASSERT_THAT(RefuseRowOf(kFile), IsOk());
  holds_.Hold(kFile);
  EXPECT_THAT(holds_.Reconcile(kFile), Not(IsOk()));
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
    holds_.Hold(id);
    holds_.NoteUnmarked(id);
  }
  EXPECT_THAT(holds_.WriteUnmarked(), Not(IsOk()));
  EXPECT_THAT(IsHeld(ctx_, kOther), IsOkAndHolds(false));
  // The next call goes on with the other, before it tries the first again.
  EXPECT_THAT(holds_.WriteUnmarked(), Not(IsOk()));
  EXPECT_THAT(IsHeld(ctx_, kOther), IsOkAndHolds(true));
  EXPECT_THAT(SortedKeys(*ctx_.unmarked_holds), ElementsAre(kFile));
}

TEST_F(FileHoldsTest, ARecordEndsTheUnmarkedHoldOfAFileThatIsHeldNoMore) {
  holds_.Hold(kFile);
  holds_.NoteUnmarked(kFile);
  holds_.MarkRecorded(kFile);
  EXPECT_TRUE(holds_.AnyUnmarked());
  holds_.LetGo(kFile);
  holds_.MarkRecorded(kFile);
  EXPECT_FALSE(holds_.AnyUnmarked());
}

// Its hold has ended, so its row is the next start's to end; and the mutation's
// row that was kept for it is the next sync point's to clear.
TEST_F(FileHoldsTest, AHoldThatEndedIsNotUnmarkedThoughItsRowStays) {
  holds_.Hold(kFile);
  ASSERT_THAT(holds_.Reconcile(kFile), IsOk());
  ASSERT_THAT(db_.Exec(absl::StrCat("INSERT INTO dirty (inode, seq) VALUES (",
                                    kFile, ", 1)")),
              IsOk());
  holds_.NoteUnmarked(kFile);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER keep_held BEFORE DELETE ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  ctx_.dirty.any = false;
  holds_.LetGo(kFile);
  EXPECT_THAT(holds_.Reconcile(kFile), Not(IsOk()));
  EXPECT_THAT(IsHeld(ctx_, kFile), IsOkAndHolds(true));
  EXPECT_FALSE(holds_.AnyUnmarked());
  EXPECT_TRUE(ctx_.dirty.any);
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
  second.BeginWriting(kFile);
  second.Hold(kFile);
  second.NoteUnmarked(kFile);
  first.reset();
  ASSERT_EQ(ctx.open_for_write, &second.Writing());
  EXPECT_THAT(SortedKeys(*ctx.open_files), ElementsAre(kFile));
  EXPECT_THAT(SortedKeys(*ctx.unmarked_holds), ElementsAre(kFile));
}

}  // namespace
}  // namespace dcfs
