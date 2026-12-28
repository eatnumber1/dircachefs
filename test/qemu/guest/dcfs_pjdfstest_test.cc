// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// pjdfstest, about 8,800 checks of what POSIX says of file system calls, on
// dcfs. What the backing file system answers with no dcfs is listed for each
// file system (@fsgauntlet//test/qemu:guest/pjdfstest.<type>.backing_failures)
// with the number of checks (@fsgauntlet//test/qemu:guest/pjdfstest.checks): a
// guest with no dcfs shows that the list is what the kernel answers, and a
// guest with dcfs that dcfs answers the same. Each guest runs one shard, which
// its target names with --gtest_filter. docs/conformance.md says what the
// listed failures are.
#include <sys/statfs.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/pjdfstest.h"
#include "test/qemu/guest/trim_label_probes.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::HasSubstr;
using ::testing::Not;

class DcfsPjdfstestTest : public testing::TestWithParam<std::string_view> {
 protected:
  void SetUp() override {
    ASSERT_THAT(InstallPjdfstest(suite_), IsOk());
    ASSERT_THAT(Mkdir(source_), IsOk());
  }

  // Runs the shard in the empty directory `directory`, which is on the backing
  // file system or on dcfs above it.
  absl::StatusOr<PjdfstestFailures> Run(const std::string &directory) const {
    ASSIGN_OR_RETURN(struct statfs backing, syscalls::statfs(source_));
    ASSIGN_OR_RETURN(std::string listed,
                     ReadFileToString(absl::StrCat(
                         suite_.data, "/guest/pjdfstest.",
                         FilesystemType(static_cast<uint64_t>(backing.f_type)),
                         ".backing_failures")));
    return RunPjdfstestShard(suite_, GetParam(), listed, directory);
  }

  PjdfstestSuite suite_ = {.data = "/test/data"};
  std::string source_ = absl::StrCat(TestTmp(), "/source");
};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(DcfsPjdfstestTest, TheBackingFailsTheListedChecks) {
  ASSERT_OK_AND_ASSIGN(PjdfstestFailures failures, Run(source_));
  EXPECT_EQ(failures.seen, failures.listed);
}

// To pass a check that the backing fails is a difference too.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(DcfsPjdfstestTest, DcfsFailsTheChecksThatTheBackingFails) {
  std::string mount = absl::StrCat(TestTmp(), "/mount");
  ASSERT_THAT(Mkdir(mount), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> daemon,
                       StartDcfsMount({.source = source_,
                                       .mountpoint = mount,
                                       .cache_db = "/cache/dcfs.db"}));
  std::string directory = absl::StrCat(mount, "/work");
  ASSERT_THAT(Mkdir(directory), IsOk());
  absl::StatusOr<PjdfstestFailures> failures = Run(directory);
  // A daemon that died says why there.
  ASSERT_OK_AND_ASSIGN(std::string log, daemon->Log());
  ASSERT_THAT(failures.status(), IsOk()) << log;
  EXPECT_EQ(failures->seen, failures->listed) << log;
  EXPECT_THAT(daemon->Unmount(), IsOk());
  // Nothing but dcfs changed the backing file system.
  EXPECT_THAT(daemon->Log(), IsOkAndHolds(Not(HasSubstr("out-of-band"))));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Shards, DcfsPjdfstestTest,
    testing::Values("rename", "rename2", "chown", "rest", "rest2"),
    [](const testing::TestParamInfo<std::string_view> &shard) {
      return std::string(shard.param);
    });

}  // namespace
}  // namespace dcfs
