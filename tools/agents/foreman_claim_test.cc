// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The lane claim of formal/foreman.tla's Admit and Refuse.
#include "tools/agents/foreman_claim.h"

#include <string>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/agents/foreman.pb.h"

namespace dcfs::foreman {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;

class ClaimTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(lane_, syscalls::mkdtemp("/tmp/claim.XXXXXX"));
  }
  void TearDown() override { testonly::RemoveAll(lane_); }

  std::string lane_;
};

Holder HolderOf(const std::string &run_id) {
  Holder holder;
  holder.set_run_id(run_id);
  holder.set_run_dir("/runs/" + run_id);
  return holder;
}

TEST_F(ClaimTest, ASecondClaimOfTheLaneIsRefusedWhileTheFirstIsHeld) {
  ASSERT_OK_AND_ASSIGN(Claim first, Claim::Acquire(lane_));
  EXPECT_THAT(Claim::Acquire(lane_), StatusIs(absl::StatusCode::kUnavailable));
}

TEST_F(ClaimTest, TheLaneCanBeClaimedAgainOnceTheClaimIsReleased) {
  {
    ASSERT_OK_AND_ASSIGN(Claim first, Claim::Acquire(lane_));
  }
  EXPECT_THAT(Claim::Acquire(lane_), IsOk());
}

TEST_F(ClaimTest, TheRefusedClaimFindsTheHolderAndLeavesTheLockAsItWas) {
  ASSERT_OK_AND_ASSIGN(Claim first, Claim::Acquire(lane_));
  ASSERT_THAT(first.Publish(HolderOf("F1-1")), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::string before,
      testonly::ReadFileToString(lane_ + "/" + std::string(kLockFileName)));

  EXPECT_THAT(Claim::Acquire(lane_), StatusIs(absl::StatusCode::kUnavailable));

  ASSERT_OK_AND_ASSIGN(Holder holder, Claim::ReadHolder(lane_));
  EXPECT_EQ(holder.run_id(), "F1-1");
  EXPECT_EQ(holder.run_dir(), "/runs/F1-1");
  EXPECT_THAT(
      testonly::ReadFileToString(lane_ + "/" + std::string(kLockFileName)),
      ::absl_testing::IsOkAndHolds(before));
}

TEST_F(ClaimTest, AHolderThatHasNotPublishedIsAnEmptyHolder) {
  ASSERT_OK_AND_ASSIGN(Claim first, Claim::Acquire(lane_));
  ASSERT_OK_AND_ASSIGN(Holder holder, Claim::ReadHolder(lane_));
  EXPECT_EQ(holder.run_id(), "");
}

TEST_F(ClaimTest, AClaimThatHasNotPublishedDoesNotShowTheEarlierHolder) {
  {
    ASSERT_OK_AND_ASSIGN(Claim earlier, Claim::Acquire(lane_));
    ASSERT_THAT(earlier.Publish(HolderOf("F1-1")), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(Claim second, Claim::Acquire(lane_));
  ASSERT_OK_AND_ASSIGN(Holder holder, Claim::ReadHolder(lane_));
  EXPECT_EQ(holder.run_id(), "");
}

TEST_F(ClaimTest, APublishReplacesTheEarlierHolder) {
  ASSERT_OK_AND_ASSIGN(Claim first, Claim::Acquire(lane_));
  ASSERT_THAT(first.Publish(HolderOf("a-long-run-id-1")), IsOk());
  ASSERT_THAT(first.Publish(HolderOf("b")), IsOk());
  ASSERT_OK_AND_ASSIGN(Holder holder, Claim::ReadHolder(lane_));
  EXPECT_EQ(holder.run_id(), "b");
}

}  // namespace
}  // namespace dcfs::foreman
