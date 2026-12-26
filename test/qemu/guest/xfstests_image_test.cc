// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The runner of xfstests.h on the real suite, with ext4 on two of the
// test's disks (the first is the guest's own): xfstests_test.cc says what the
// runner does with the lines and files that `check` leaves, and this test that
// `check` does leave them.
#include <fcntl.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/rootfs_image.h"
#include "test/qemu/guest/xfstests.h"
#include "test/qemu/guest/xfstests_lists.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;

constexpr std::string_view kTestDisk = "/dev/dcfs-scsi/sdb";
constexpr std::string_view kScratchDisk = "/dev/dcfs-scsi/sdc";

constexpr std::string_view kRoot = "/image";

class XfstestsImageTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_THAT(MountRootfsImage(std::string(kRoot)), IsOk());
  }
};

// Some of xfstests' tests run a program as another user, and take a shell that
// could not open /dev/null for the refusal they look for.
TEST_F(XfstestsImageTest, EveryUserMayUseTheDevices) {
  Identity user = {.uid = kAliceUid, .gid = kAliceGid, .groups = {}};
  auto open_each = []() -> absl::StatusOr<std::string> {
    for (std::string_view node : {"/dev/null", "/dev/zero", "/dev/full"}) {
      RETURN_IF_ERROR(
          BackingOpenat(DirFd::kCwd, absl::StrCat(kRoot, node), O_RDWR)
              .status());
    }
    return "opened";
  };
  EXPECT_THAT(InChild(open_each, user), IsOkAndHolds("opened"));
}

// generic/131 and others connect to 127.0.0.1.
TEST_F(XfstestsImageTest, TheLoopbackInterfaceIsUp) {
  // IFF_UP and IFF_LOOPBACK (netdevice(7)), as sysfs prints them.
  EXPECT_THAT(ReadFileToString("/sys/class/net/lo/flags"),
              IsOkAndHolds("0x9\n"));
}

TEST_F(XfstestsImageTest, SaysWhatEachTestDid) {
  std::string root(kRoot);
  // xfstests knows a disk by the name that the mount table has, not by a link.
  ASSERT_OK_AND_ASSIGN(std::string test_disk, syscalls::readlink(kTestDisk));
  ASSERT_OK_AND_ASSIGN(std::string scratch_disk,
                       syscalls::readlink(kScratchDisk));
  // The image has the two directories.
  XfstestsConfig config = {
      .type = "ext4",
      .test = {.source = test_disk, .directory = "/mnt/test"},
      .scratch = {.source = scratch_disk, .directory = "/mnt/scratch"}};
  XfstestsSuite suite = XfstestsInImage(root, config);
  ASSERT_THAT(WriteStringToFile(absl::StrCat(suite.directory, "/local.config"),
                                XfstestsLocalConfig(config)),
              IsOk());
  // A test that fails: the output it is held to is another.
  ASSERT_THAT(
      WriteStringToFile(absl::StrCat(suite.directory, "/tests/generic/002.out"),
                        "QA output created by 002\nnot what it prints\n"),
      IsOk());
  // As a `check` that was killed leaves it; mkfs refuses a mounted disk.
  ASSERT_THAT(
      BackingMount(scratch_disk.c_str(), suite.scratch, "ext4", 0, nullptr),
      IsOk());
  // generic/110 needs reflinks, which ext4 does not have.
  std::vector<std::string> ids = {"generic/001", "generic/002", "generic/110"};
  ASSERT_OK_AND_ASSIGN(
      std::vector<XfstestsResult> results, RunXfstests(suite, ids, [&] {
        return RunCommand({"/bin/chroot", root, "/sbin/mkfs.ext4", "-F", "-q",
                           config.scratch.source});
      }));

  EXPECT_THAT(
      results,
      ElementsAre(
          AllOf(Field(&XfstestsResult::id, "generic/001"),
                Field(&XfstestsResult::outcome, XfstestsOutcome::kPass)),
          AllOf(Field(&XfstestsResult::id, "generic/002"),
                Field(&XfstestsResult::outcome, XfstestsOutcome::kFail)),
          AllOf(Field(&XfstestsResult::id, "generic/110"),
                Field(&XfstestsResult::outcome, XfstestsOutcome::kNotRun),
                Field(&XfstestsResult::detail, HasSubstr("eflink")))));
}

}  // namespace
}  // namespace dcfs
