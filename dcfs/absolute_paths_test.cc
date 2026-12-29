// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/absolute_paths.h"

#include <cstdlib>
#include <optional>
#include <string>

#include "absl/status/status_matchers.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_environment.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/mount_dcfs.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// Runs in a fresh directory of TEST_TMPDIR holding a directory `rel`.
class AbsolutePathsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::optional<std::string> tmpdir = syscalls::getenv("TEST_TMPDIR");
    if (!tmpdir.has_value()) FAIL() << "TEST_TMPDIR is not set";
    ASSERT_OK_AND_ASSIGN(dir_, syscalls::mkdtemp(*tmpdir + "/paths.XXXXXX"));
    ASSERT_THAT(BackingMkdirat(DirFd::kCwd, dir_ + "/rel", 0700), IsOk());
    ASSERT_THAT(syscalls::chdir(dir_), IsOk());
    ASSERT_OK_AND_ASSIGN(real_, syscalls::realpath(dir_));
  }
  void TearDown() override { syscalls::chdir("/").IgnoreError(); }

  std::string dir_;
  std::string real_;
};

TEST_F(AbsolutePathsTest, MountpointAndCacheDatabaseBecomeAbsolute) {
  HelperArgs args = {.source = "/srv/x", .mountpoint = "rel", .spec = ""};
  HelperOptions options;
  options.cache_db = "cache.db";
  ASSERT_THAT(MakePathsAbsolute(args, options), IsOk());
  EXPECT_EQ(args.mountpoint, real_ + "/rel");
  EXPECT_EQ(*options.cache_db, real_ + "/cache.db");
  EXPECT_EQ(args.source, "/srv/x");
}

TEST_F(AbsolutePathsTest, APathInTheRootDirectoryHasOneSlash) {
  ASSERT_THAT(syscalls::chdir("/"), IsOk());
  HelperArgs args = {.source = "/srv/x", .mountpoint = "rel", .spec = ""};
  HelperOptions options;
  options.cache_db = "cache.db";
  ASSERT_THAT(MakePathsAbsolute(args, options), IsOk());
  EXPECT_EQ(args.mountpoint, "/rel");
  EXPECT_EQ(*options.cache_db, "/cache.db");
}

TEST_F(AbsolutePathsTest, SourceIsAlwaysAPath) {
  HelperArgs args = {.source = "rel", .mountpoint = "/m", .spec = ""};
  HelperOptions options;
  ASSERT_THAT(MakePathsAbsolute(args, options), IsOk());
  EXPECT_EQ(args.source, real_ + "/rel");
}

}  // namespace
}  // namespace dcfs
