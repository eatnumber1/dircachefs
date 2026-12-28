// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// pjdfstest, about 8,800 checks of what POSIX says of file system calls, run
// on the loopback file system: the checks that fail are the ones listed in
// pjdfstest.failures, no more and no fewer.

#include "test/qemu/guest/pjdfstest.h"

#include <memory>
#include <string>
#include <string_view>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_mount.h"

namespace loopback {
namespace {

using ::absl_testing::IsOk;
using ::dcfs::DaemonMount;
using ::dcfs::ReadFileToString;

class LoopbackPjdfstestTest : public testing::TestWithParam<std::string_view> {
 protected:
  void SetUp() override { ASSERT_THAT(dcfs::InstallPjdfstest(suite_), IsOk()); }

  dcfs::PjdfstestSuite suite_ = {.data = "/test/data"};
};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(LoopbackPjdfstestTest, OnlyTheListedChecksFail) {
  std::string source = absl::StrCat(dcfs::TestTmp(), "/source");
  std::string mount = absl::StrCat(dcfs::TestTmp(), "/mount");
  ASSERT_THAT(dcfs::Mkdir(source), IsOk());
  ASSERT_THAT(dcfs::Mkdir(mount), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> daemon,
                       DaemonMount::Start({.program = suite_.data + "/loopback",
                                           .argv = {"loopback", source, mount},
                                           .type = "fuse.loopback",
                                           .mountpoint = mount}));

  ASSERT_OK_AND_ASSIGN(std::string list,
                       ReadFileToString(suite_.data + "/pjdfstest.failures"));
  ASSERT_OK_AND_ASSIGN(
      dcfs::PjdfstestFailures failures,
      dcfs::RunPjdfstestShard(suite_, GetParam(), list, mount));
  EXPECT_EQ(failures.seen, failures.listed);
  EXPECT_THAT(daemon->Unmount(), IsOk());
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Shards, LoopbackPjdfstestTest,
    testing::Values("rename", "rename2", "chown", "rest", "rest2"),
    [](const testing::TestParamInfo<std::string_view> &shard) {
      return std::string(shard.param);
    });

}  // namespace
}  // namespace loopback
