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
// The first event Arm enables; Alpine builds the NFS client as the modules nfs
// and nfsv4, whose events appear in tracefs only once loaded.
constexpr std::string_view kFirstEventDir =
    "/sys/kernel/tracing/events/nfs4/nfs4_lookup_root";

class NfsStockTraceNoClientTest : public testing::Test {
 protected:
  void TearDown() override { EXPECT_EQ(RunNfsStockTrace("disarm"), 0); }
};

// This guest loads no module, so tracefs has none of the client's events: arm
// must fail rather than leave a capture that stays empty.
TEST_F(NfsStockTraceNoClientTest, ArmFailsWhenTheClientEventsAreMissing) {
  ASSERT_THAT(backing::Fstatat(DirFd::Cwd(), kFirstEventDir),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(RunNfsStockTrace("arm"), 1);
}

TEST_F(NfsStockTraceNoClientTest, DisarmRemovesTheInstanceAFailedArmLeft) {
  ASSERT_EQ(RunNfsStockTrace("arm"), 1);
  // Arm made the instance before it met the missing event.
  ASSERT_THAT(backing::Fstatat(DirFd::Cwd(), kInstance), IsOk());
  ASSERT_EQ(RunNfsStockTrace("disarm"), 0);
  EXPECT_THAT(backing::Fstatat(DirFd::Cwd(), kInstance),
              StatusIs(absl::StatusCode::kNotFound));
}

}  // namespace
}  // namespace dcfs
