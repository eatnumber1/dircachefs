// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A start on a kernel with a time limit on FUSE requests
// (fs.fuse.default_request_timeout or fs.fuse.max_request_timeout, Linux 6.15
// and later) logs a WARNING and serves: the kernel aborts a mount one of whose
// requests takes longer, as one that waits for a disk to spin up can. With no
// limit there is no such line.

#include <memory>
#include <string>
#include <string_view>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr std::string_view kSettings = "/proc/sys/fs/fuse";
constexpr std::string_view kDefault =
    "/proc/sys/fs/fuse/default_request_timeout";
constexpr std::string_view kMax = "/proc/sys/fs/fuse/max_request_timeout";
// What each line about the settings contains.
constexpr std::string_view kNamed = "request_timeout";
constexpr std::string_view kAborts = "aborts the dcfs mount";
// guest/init made /mnt.
constexpr std::string_view kMnt = "/mnt";

// The log of a dcfs over a fresh SOURCE, started and stopped.
absl::StatusOr<std::string> StartAndLog(std::string_view name) {
  std::string src = absl::StrCat(TestTmp(), "/", name);
  RETURN_IF_ERROR(Mkdir(src));
  ASSIGN_OR_RETURN(
      std::unique_ptr<DaemonMount> mount,
      StartDcfsMount({.source = src,
                      .mountpoint = std::string(kMnt),
                      .cache_db = absl::StrCat(TestTmp(), "/", name, ".db"),
                      .flags = {"stderrthreshold=0"}}));
  RETURN_IF_ERROR(mount->Unmount());
  return mount->Log();
}

TEST(FuseRequestTimeoutTest, NoLimitLogsNothing) {
  ASSERT_OK_AND_ASSIGN(std::string log, StartAndLog("none"));
  EXPECT_THAT(log, Not(HasSubstr(kNamed)));
}

TEST(FuseRequestTimeoutTest, ADefaultWarns) {
  ASSERT_THAT(WriteStringToFile(kDefault, "65535"), IsOk());
  absl::Cleanup reset = [] {
    EXPECT_THAT(WriteStringToFile(kDefault, "0"), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(std::string log, StartAndLog("default"));
  EXPECT_THAT(log, AllOf(HasSubstr("fs.fuse.default_request_timeout=65535"),
                         HasSubstr(kAborts)));
}

// The kernel applies the maximum to a server that asks for no limit, as dcfs,
// too (fs/fuse/inode.c:init_server_timeout, Linux v6.15).
TEST(FuseRequestTimeoutTest, AMaximumAloneWarns) {
  ASSERT_THAT(WriteStringToFile(kMax, "65534"), IsOk());
  absl::Cleanup reset = [] {
    EXPECT_THAT(WriteStringToFile(kMax, "0"), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(std::string log, StartAndLog("max"));
  EXPECT_THAT(log, AllOf(HasSubstr("fs.fuse.max_request_timeout=65534"),
                         HasSubstr(kAborts)));
}

// An empty directory in the settings' place is a kernel before 6.15.
TEST(FuseRequestTimeoutTest, AKernelWithoutTheSettingsLogsNothing) {
  ASSERT_THAT(RunCommand({"/bin/mount", "-t", "tmpfs", "tmpfs",
                          std::string(kSettings)}),
              IsOk());
  absl::Cleanup unmount = [] {
    EXPECT_THAT(RunCommand({"/bin/umount", std::string(kSettings)}), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(std::string log, StartAndLog("absent"));
  EXPECT_THAT(log, Not(HasSubstr(kNamed)));
}

// A directory in a setting's place opens and cannot be read (EISDIR).
TEST(FuseRequestTimeoutTest, AnUnreadableSettingWarnsAndTheStartGoesOn) {
  ASSERT_THAT(RunCommand({"/bin/mount", "-t", "tmpfs", "tmpfs",
                          std::string(kSettings)}),
              IsOk());
  absl::Cleanup unmount = [] {
    EXPECT_THAT(RunCommand({"/bin/umount", std::string(kSettings)}), IsOk());
  };
  ASSERT_THAT(Mkdir(kMax), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string log, StartAndLog("unreadable"));
  EXPECT_THAT(log,
              AllOf(HasSubstr("could not read fs.fuse.max_request_timeout"),
                    Not(HasSubstr(kAborts))));
}

}  // namespace
}  // namespace dcfs
