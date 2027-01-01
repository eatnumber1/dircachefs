// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// DeadConnections by itself: when the last has gone, and which files it closes.
// What becomes of their rows is dir_cache_fs_restart_test.cc's
// (DeadConnectionTest).
#include "dcfs/dead_connections.h"

#include <fcntl.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/random/random.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "bedrock/sqlite.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
#include "dcfs/testonly/own_request.h"
#include "dcfs/testonly/seeded_bitgen.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::InSequence;
using ::testing::MockFunction;
using ::testing::Return;
using ::testing::StrictMock;

class DeadConnectionsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    path_ = absl::StrCat(
        ::testing::TempDir(), "/",
        ::testing::UnitTest::GetInstance()->current_test_info()->name());
    ASSERT_THAT(BackingMkdirat(DirFd::kCwd, path_, 0700), IsOk());
    ASSERT_OK_AND_ASSIGN(
        fusectl_, BackingOpenat(DirFd::kCwd, path_, O_RDONLY | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(db_,
                         sqlite3::ConnectionFactory{.path = ":memory:"}.Open());
    for (uint32_t number : {7U, 8U}) {  // chosen: two connection numbers
      ASSERT_THAT(BackingMkdirat(fusectl_, absl::StrCat(number), 0700), IsOk());
      std::optional<DeadConnection> seen = LookAtConnection(fusectl_, number);
      if (!seen.has_value()) FAIL() << number;
      alive_.push_back(*seen);
    }
  }

  void End(std::string_view number) {
    ASSERT_THAT(BackingUnlinkat(fusectl_, number, AT_REMOVEDIR), IsOk());
  }

  std::string path_;
  FileDescriptor fusectl_;
  std::vector<DeadConnection> alive_;
  sqlite3::Connection db_;
  MountFds mounts_;
  absl::BitGen bitgen_ = SeededBitGen();
  Context ctx_{.db = db_, .mounts = mounts_, .rng = bitgen_};
  // What a test passes to the functions that it calls itself.
  OwnRequest request_;
  DeadConnections connections_{ctx_};
};

// A file that this run holds is let go without a late close: a cache with no
// tables, as this one, could make none.
TEST_F(DeadConnectionsTest, AFileThisRunHoldsIsLetGoOnceTheLastHasGone) {
  constexpr InodeId kFile = 2;
  constexpr InodeId kOther = 3;
  ctx_.dead_held = {kOther, kFile};
  EXPECT_FALSE(connections_.TheLastHasGone());  // Nothing is tracked.
  connections_.Track(alive_, fusectl_, /*names_wait=*/false);
  EXPECT_TRUE(connections_.Events().valid());
  EXPECT_FALSE(connections_.TheLastHasGone());
  ASSERT_NO_FATAL_FAILURE(End("7"));
  EXPECT_FALSE(connections_.TheLastHasGone());
  ASSERT_NO_FATAL_FAILURE(End("8"));
  EXPECT_TRUE(connections_.TheLastHasGone());

  StrictMock<MockFunction<bool(InodeId)>> holds;
  InSequence sorted;
  EXPECT_CALL(holds, Call(kFile)).WillOnce(Return(true));
  EXPECT_CALL(holds, Call(kOther)).WillOnce(Return(true));
  connections_.LetGo(request_, holds.AsStdFunction());
  EXPECT_TRUE(ctx_.dead_held.empty());
  EXPECT_FALSE(connections_.Events().valid());
  EXPECT_FALSE(connections_.TheLastHasGone());
}

// With no file kept, they are tracked only for the names that wait for them.
TEST_F(DeadConnectionsTest, NamesThatWaitAreReasonEnoughToTrack) {
  connections_.Track(alive_, fusectl_, /*names_wait=*/true);
  ASSERT_NO_FATAL_FAILURE(End("7"));
  ASSERT_NO_FATAL_FAILURE(End("8"));
  EXPECT_TRUE(connections_.TheLastHasGone());
}

TEST_F(DeadConnectionsTest, NothingIsTrackedForNoFileAndNoName) {
  connections_.Track(alive_, fusectl_, /*names_wait=*/false);
  EXPECT_FALSE(connections_.Events().valid());
  ASSERT_NO_FATAL_FAILURE(End("7"));
  ASSERT_NO_FATAL_FAILURE(End("8"));
  EXPECT_FALSE(connections_.TheLastHasGone());
}

}  // namespace
}  // namespace dcfs
