// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The repository's guest harness mounts and tests another module's file system.

#include <memory>
#include <string>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_mount.h"

namespace other_project {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::dcfs::DaemonMount;

TEST(GuestTest, AFileWrittenThroughTheMountIsInTheSource) {
  std::string source = absl::StrCat(dcfs::TestTmp(), "/source");
  std::string mount = absl::StrCat(dcfs::TestTmp(), "/mount");
  ASSERT_THAT(dcfs::Mkdir(source), IsOk());
  ASSERT_THAT(dcfs::Mkdir(mount), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> daemon,
      DaemonMount::Start({.program = "/test/data/own_loopback",
                          .argv = {"own_loopback", source, mount},
                          .type = "fuse.loopback",
                          .mountpoint = mount}));
  EXPECT_THAT(dcfs::WriteFile(absl::StrCat(mount, "/file"), "written"), IsOk());
  EXPECT_THAT(bedrock::ReadFileToString(absl::StrCat(source, "/file")),
              IsOkAndHolds("written"));
  EXPECT_THAT(daemon->Unmount(), IsOk());
}

}  // namespace
}  // namespace other_project
