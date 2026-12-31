// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// RemovedFiles by itself: the records and the identities stay in step. What
// removals, links and FORGETs make of them is dir_cache_fs_test.cc's.
#include "dcfs/removed_files.h"

#include <cstdint>
#include <memory>
#include <optional>

#include "absl/random/random.h"
#include "bedrock/sqlite.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
#include "dcfs/testonly/seeded_bitgen.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::IsNull;

constexpr InodeId kFile = 20;
constexpr InodeId kOther = 21;
constexpr uint64_t kIno = 7;

class RemovedFilesTest : public ::testing::Test {
 protected:
  // The record of the object with inode number `ino`.
  static RemovedFile Of(uint64_t ino, uint32_t fuse_gen = 1) {
    RemovedFile removed;
    removed.row.backing_ino = ino;
    removed.row.fuse_gen = fuse_gen;
    return removed;
  }
  AnswerMark Mark(InodeId id) { return {ctx_.answers, id}; }
  // The nodeid that the identities give for `ino`; 0 for none.
  int64_t HolderOf(uint64_t ino) const {
    std::optional<RemovedIdentities::Holder> holder =
        ctx_.removed->Holding(ino);
    return holder.has_value() ? holder->id : 0;
  }

  sqlite3::Connection db_;
  MountFds mounts_;
  absl::BitGen bitgen_ = SeededBitGen();
  Context ctx_{.db = db_, .mounts = mounts_, .rng = bitgen_};
};

TEST_F(RemovedFilesTest, ARecordsObjectHasItsIdentityForAsLongAsItIsKept) {
  RemovedFiles removed(ctx_);
  removed.Keep(Mark(kFile), kFile, Of(kIno));
  EXPECT_TRUE(removed.Contains(kFile));
  EXPECT_EQ(removed.size(), 1);
  ASSERT_NE(removed.Find(kFile), removed.end());
  EXPECT_EQ(removed.Find(kFile)->second.row.backing_ino, kIno);
  EXPECT_EQ(HolderOf(kIno), kFile);

  removed.Erase(Mark(kFile), kFile);
  EXPECT_FALSE(removed.Contains(kFile));
  EXPECT_EQ(removed.Find(kFile), removed.end());
  EXPECT_EQ(HolderOf(kIno), 0);
  // One that is not there.
  removed.Erase(Mark(kFile), kFile);
  EXPECT_EQ(removed.size(), 0);
}

TEST_F(RemovedFilesTest, ARecordTakesThePlaceOfTheOneItsNodeidHad) {
  RemovedFiles removed(ctx_);
  removed.Keep(Mark(kFile), kFile, Of(kIno));
  removed.Keep(Mark(kFile), kFile, Of(kIno + 1));
  EXPECT_EQ(removed.size(), 1);
  EXPECT_EQ(HolderOf(kIno), 0);
  EXPECT_EQ(HolderOf(kIno + 1), kFile);
}

TEST_F(RemovedFilesTest, TheLaterOfTwoRecordsOfOneObjectKeepsItsIdentity) {
  RemovedFiles removed(ctx_);
  removed.Keep(Mark(kFile), kFile, Of(kIno));
  removed.Keep(Mark(kOther), kOther, Of(kIno, /*fuse_gen=*/2));
  removed.Erase(Mark(kFile), kFile);
  EXPECT_EQ(HolderOf(kIno), kOther);
  // Once that has gone, no record has it.
  removed.Keep(Mark(kFile), kFile, Of(kIno + 1));
  removed.Keep(Mark(kOther), kOther, Of(kIno + 1));
  removed.Erase(Mark(kOther), kOther);
  EXPECT_EQ(HolderOf(kIno + 1), 0);
  EXPECT_TRUE(removed.Contains(kFile));
  removed.Erase(Mark(kFile), kFile);
  EXPECT_EQ(removed.size(), 0);
}

TEST_F(RemovedFilesTest, EachIsListedAndLetGoInOrder) {
  RemovedFiles removed(ctx_);
  removed.Keep(Mark(kOther), kOther, Of(kIno + 1));
  removed.Keep(Mark(kFile), kFile, Of(kIno));
  EXPECT_THAT(removed.Ids(), ElementsAre(kFile, kOther));
  removed.EraseInOrder();
  EXPECT_THAT(removed.Ids(), IsEmpty());
  EXPECT_EQ(ctx_.removed->size(), 0);
}

TEST_F(RemovedFilesTest, TheContextPointsIntoItForAsLongAsItLives) {
  auto first = std::make_unique<RemovedFiles>(ctx_);
  EXPECT_EQ(ctx_.removed, &first->identities());
  {
    RemovedFiles second(ctx_);
    first.reset();
    EXPECT_EQ(ctx_.removed, &second.identities());
  }
  EXPECT_THAT(ctx_.removed, IsNull());
}

}  // namespace
}  // namespace dcfs
