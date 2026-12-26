// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/remount.h"

#include <cerrno>
#include <optional>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/status.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::Not;

TEST(RemountDcfsTest, AMountpointThatIsNotThereFailsWithItsErrno) {
  absl::Status status = RemountDcfs("/no/such/mountpoint", true);
  EXPECT_THAT(status, StatusIs(absl::StatusCode::kNotFound,
                               HasSubstr("/no/such/mountpoint")));
  EXPECT_EQ(StatusToErrno(status), ENOENT);
}

// A remount of anything else would change another filesystem's flags.
TEST(RemountDcfsTest, SomethingThatIsNotADcfsMountIsRefused) {
  EXPECT_THAT(RemountDcfs("/proc", true),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("not a dcfs mount")));
}

// The ways a read-only remount whose sync failed ends, each naming the
// sync's error, the step that failed and the state the mount was left in.
TEST(RemountSyncFailedTest, SaysWhatStateTheMountIsIn) {
  absl::Status synced = absl::InternalError("syncfs: EIO");
  EXPECT_THAT(RemountSyncFailed("/data", absl::FailedPreconditionError("EROFS"),
                                std::nullopt),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       AllOf(HasSubstr("/data"), HasSubstr("EROFS"),
                             HasSubstr("left read-only"))));
  EXPECT_THAT(
      RemountSyncFailed("/data", synced, RemountRevert{}),
      StatusIs(absl::StatusCode::kInternal,
               AllOf(HasSubstr("syncfs: EIO"), HasSubstr("as it was before"),
                     Not(HasSubstr("daemon")))));
  EXPECT_THAT(
      RemountSyncFailed(
          "/data", synced,
          RemountRevert{.superblock = absl::InvalidArgumentError("fspick")}),
      StatusIs(absl::StatusCode::kInternal,
               AllOf(HasSubstr("syncfs: EIO"), HasSubstr("superblock"),
                     HasSubstr("fspick"), HasSubstr("stays read-only"))));
  EXPECT_THAT(RemountSyncFailed(
                  "/data", synced,
                  RemountRevert{.mount_flag = absl::InternalError("setattr")}),
              StatusIs(absl::StatusCode::kInternal,
                       AllOf(HasSubstr("superblock is read-write again"),
                             HasSubstr("setattr"),
                             HasSubstr("the mount stays read-only"))));
  EXPECT_THAT(
      RemountSyncFailed(
          "/data", synced,
          RemountRevert{.root = ErrnoToStatus(ENOTCONN, "open root")}),
      StatusIs(absl::StatusCode::kInternal,
               AllOf(HasSubstr("as it was before"),
                     HasSubstr("daemon has ended"), HasSubstr("unmount it"))));
  EXPECT_THAT(
      RemountSyncFailed(
          "/data", synced,
          RemountRevert{.root = ErrnoToStatus(ECONNABORTED, "statfs")}),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("daemon has ended")));
}

}  // namespace
}  // namespace dcfs
