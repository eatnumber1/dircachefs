// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// That a birth time an NFS client reads is the server's (nfs_backing_test.cc
// has the other facts), on a QEMU guest: the kernel's own NFS tracepoints
// record it (tools/base/nfs_stock_trace.h), which the UML kernel has not.
#include <fcntl.h>
#include <linux/stat.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/log/log.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/kernel_facts_nfs.h"
#include "test/qemu/guest/nfs_backing_fixture.h"
#include "tools/base/nfs_stock_trace.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::Contains;
using ::testing::HasSubstr;

// The birth time as `stat -c %W` asks for it, without forcing the client to
// ask the server.
absl::StatusOr<struct statx> BirthTime(const std::string &path) {
  return BackingStatx(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW, STATX_BTIME);
}

std::string DescribeBirthTime(const struct statx &sx) {
  return absl::StrCat("mask ", (sx.stx_mask & STATX_BTIME) != 0 ? "with" : "no",
                      " btime, ", sx.stx_btime.tv_sec, ".",
                      sx.stx_btime.tv_nsec);
}

class NfsBackingTest : public NfsBackingFixture {
 protected:
  static void SetUpTestSuite() {
    NfsBackingFixture::SetUpTestSuite();
    EXPECT_EQ(RunNfsStockTrace("arm"), 0);
  }
  static void TearDownTestSuite() {
    EXPECT_EQ(RunNfsStockTrace("disarm"), 0);
    NfsBackingFixture::TearDownTestSuite();
  }

  NfsBackingTest() : NfsBackingFixture("/dev/dcfs-scsi/sdb") {}
};

// The first test: the kernel's own NFS tracepoints record from before the
// first operation of a client to the two queries (tools/base/nfs_stock_trace.h)
// and tell, if these ever differ again, what the client was told.
TEST_F(NfsBackingTest, ABirthTimeIsTheServers) {
  absl::StatusOr<struct statx> client = BirthTime(absl::StrCat(nfs_, "/a.txt"));
  absl::StatusOr<struct statx> server = BirthTime(OnServer("/a.txt"));
  EXPECT_EQ(RunNfsStockTrace("freeze"), 0);
  ASSERT_THAT(client, IsOk());
  ASSERT_THAT(server, IsOk());
  EXPECT_EQ(DescribeBirthTime(*client), DescribeBirthTime(*server));
  EXPECT_NE(client->stx_mask & STATX_BTIME, 0u);
  EXPECT_EQ(RunNfsStockTrace("verify"), 0);
  // The timeouts of the mount's attribute cache are among its options.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> block, MountBlock(nfs_));
  EXPECT_THAT(block, Contains(HasSubstr("acregmin=")));
  if (HasFailure()) {
    EXPECT_EQ(RunNfsStockTrace("dump"), 0);
    LOG(INFO) << absl::StrJoin(block, "\n");
  }
}

}  // namespace
}  // namespace dcfs
