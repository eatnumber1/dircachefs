// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// pjdfstest, about 8,800 checks of what POSIX says of file system calls, run
// on the loopback file system: the checks that fail are the ones listed in
// pjdfstest.failures, no more and no fewer.

#include "test/qemu/guest/pjdfstest.h"

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/spawn.h"

namespace loopback {
namespace {

using ::absl_testing::IsOk;
using ::dcfs::DcfsMount;
using ::dcfs::ReadFileToString;

constexpr std::string_view kData = "/test/data";

class LoopbackPjdfstestTest : public testing::TestWithParam<std::string_view> {
 protected:
  void SetUp() override {
    // The suite looks users and groups up by name; the guest has no /etc.
    ASSERT_THAT(dcfs::Mkdir("/etc"), IsOk());
    ASSERT_THAT(dcfs::WriteFile("/etc/passwd",
                                "root:x:0:0:root:/:/bin/sh\n"
                                "nobody:x:65534:65534:nobody:/:/bin/false\n"),
                IsOk());
    ASSERT_THAT(dcfs::WriteFile("/etc/group", "root:x:0:\nnobody:x:65534:\n"),
                IsOk());
    // Beside the suite's program, where its scripts look for it.
    std::vector<std::string> unzip = {"unzip", "-q", Data("pjdfstest_tests"),
                                      "-d", Data("stripped_pjdfstest")};
    ASSERT_OK_AND_ASSIGN(dcfs::SpawnResult result,
                         dcfs::Spawn("/bin/busybox", unzip));
    ASSERT_EQ(result.wait_status, 0) << result.output;
  }

  static std::string Data(std::string_view name) {
    return absl::StrCat(kData, "/", name);
  }
};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(LoopbackPjdfstestTest, OnlyTheListedChecksFail) {
  std::string source = absl::StrCat(dcfs::TestTmp(), "/source");
  std::string mount = absl::StrCat(dcfs::TestTmp(), "/mount");
  std::string tests = Data("stripped_pjdfstest/tests");
  ASSERT_THAT(dcfs::Mkdir(source), IsOk());
  ASSERT_THAT(dcfs::Mkdir(mount), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> daemon,
      DcfsMount::StartProgram(Data("loopback"), {"loopback", source, mount},
                              "fuse.loopback", mount));

  ASSERT_OK_AND_ASSIGN(std::string table,
                       ReadFileToString(Data("guest/pjdfstest.shards")));
  ASSERT_OK_AND_ASSIGN(std::string counts,
                       ReadFileToString(Data("guest/pjdfstest.checks")));
  ASSERT_OK_AND_ASSIGN(std::string list,
                       ReadFileToString(Data("pjdfstest.failures")));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> files,
                       dcfs::PjdfstestShard(tests, table, GetParam()));
  ASSERT_OK_AND_ASSIGN(size_t checks,
                       dcfs::PjdfstestChecks(counts, GetParam()));

  ASSERT_OK_AND_ASSIGN(
      dcfs::PjdfstestRun run,
      dcfs::RunPjdfstest(std::vector<std::string>{"/bin/busybox", "sh"}, tests,
                         files, mount));
  EXPECT_EQ(run.checks, checks);
  EXPECT_EQ(run.failures, dcfs::PjdfstestListed(list, files));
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
