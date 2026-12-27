// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The runtime invariant checks are on where they should be: a small test's
// daemon is the testonly checking build (test/qemu/README.md, "Gates and their
// self-checks"), which says so in its log at startup
// (dcfs/testonly/checking_observers.cc). Were a small or medium test given the
// plain build, the checks would pass vacuously; this fails instead.
// The comments name the checks of the shell script this replaced.
#include <fcntl.h>

#include <memory>
#include <string>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::HasSubstr;

TEST(InvariantChecksOnTest, ADaemonOfASmallTestChecksItself) {
  std::string source = absl::StrCat(TestTmp(), "/src");
  ASSERT_THAT(Mkdir(source), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(source, "/f"), "x\n"), IsOk());
  // mount.
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDcfsMount({.source = source,
                                       .mountpoint = "/mnt",
                                       .cache_db = "/cache/dcfs.db"}));
  // checking-build.
  EXPECT_THAT(mount->Log(), IsOkAndHolds(HasSubstr("invariant checks: on")))
      << "the daemon of a small test is not the checking build: "
         "qemu_test.bzl's daemon_build?";
  // requests: each is checked at its end, and DESTROY's full check runs at the
  // unmount; a violation fails the run (run-qemu.sh).
  EXPECT_THAT(ReadFileToString("/mnt/f"), IsOkAndHolds("x\n"));
  EXPECT_THAT(Snapshot("/mnt"), IsOk());
  EXPECT_THAT(Mkdir("/mnt/d"), IsOk());
  EXPECT_THAT(WriteFile("/mnt/d/g", "y\n"), IsOk());
  EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, "/mnt/d/g", 0), IsOk());
  EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, "/mnt/d", AT_REMOVEDIR), IsOk());
  // clean-exit.
  EXPECT_THAT(mount->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
