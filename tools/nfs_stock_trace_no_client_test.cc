// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/nfs_stock_trace.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;

constexpr std::string_view kInstance =
    "/sys/kernel/tracing/instances/dcfs_nfs_stock";
// The first event Arm enables; the client's events exist in tracefs only in a
// kernel with the NFS client (//test/env:kernel_no_nfs has none).
constexpr std::string_view kFirstEventDir =
    "/sys/kernel/tracing/events/nfs4/nfs4_lookup_root";

class NfsStockTraceNoClientTest : public testing::Test {
 protected:
  void TearDown() override { EXPECT_EQ(RunNfsStockTrace("disarm"), 0); }
};

// This guest's kernel has no NFS client, so tracefs has none of its events: arm
// must fail rather than leave a capture that stays empty.
TEST_F(NfsStockTraceNoClientTest, ArmFailsWhenTheClientEventsAreMissing) {
  ASSERT_THAT(backing::BackingFstatat(DirFd::Cwd(), kFirstEventDir),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(RunNfsStockTrace("arm"), 1);
}

TEST_F(NfsStockTraceNoClientTest, DisarmRemovesTheInstanceAFailedArmLeft) {
  ASSERT_EQ(RunNfsStockTrace("arm"), 1);
  // Arm made the instance before it met the missing event.
  ASSERT_THAT(backing::BackingFstatat(DirFd::Cwd(), kInstance), IsOk());
  ASSERT_EQ(RunNfsStockTrace("disarm"), 0);
  EXPECT_THAT(backing::BackingFstatat(DirFd::Cwd(), kInstance),
              StatusIs(absl::StatusCode::kNotFound));
}

}  // namespace
}  // namespace dcfs
