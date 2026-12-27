// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/xfstests_mount_options.h"

#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)

#include <cerrno>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/status.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Field;
using ::testing::HasSubstr;

TEST(IsRemountTest, FindsRemountInEveryPositionOfAnOptionsArgument) {
  for (std::string_view options :
       {"remount", "remount,ro", "ro,remount", "ro,remount,noatime"}) {
    std::vector<std::string> args = {"mount.fuse.dcfs", "/backing/test/fs",
                                     "/mnt/test", "-o", std::string(options)};
    EXPECT_TRUE(IsRemount(args)) << options;
  }
}

TEST(IsRemountTest, FindsRemountInALaterOptionsArgument) {
  std::vector<std::string> args = {
      "mount.fuse.dcfs", "/backing/test/fs", "/mnt/test", "-o", "rw", "-o",
      "remount"};
  EXPECT_TRUE(IsRemount(args));
}

TEST(IsRemountTest, AMountIsNotARemount) {
  std::vector<std::string> args = {"mount.fuse.dcfs", "/backing/test/fs",
                                   "/mnt/test", "-o",
                                   "rw,cache_db=/cache/remount.db,remounted"};
  EXPECT_FALSE(IsRemount(args));
  // "remount" as a path, not after -o.
  EXPECT_FALSE(IsRemount(
      std::vector<std::string>{"mount.fuse.dcfs", "remount", "/mnt/test"}));
  // A trailing -o with nothing after it.
  EXPECT_FALSE(IsRemount(std::vector<std::string>{
      "mount.fuse.dcfs", "/backing/test/fs", "/mnt/test", "-o"}));
}

TEST(TimeFlagsTest, EachWordIsItsFlag) {
  EXPECT_THAT(TimeFlags("noatime"), IsOkAndHolds(uint64_t{MS_NOATIME}));
  EXPECT_THAT(TimeFlags("relatime"), IsOkAndHolds(uint64_t{MS_RELATIME}));
  EXPECT_THAT(TimeFlags("strictatime"), IsOkAndHolds(uint64_t{MS_STRICTATIME}));
  EXPECT_THAT(TimeFlags("nodiratime"), IsOkAndHolds(uint64_t{MS_NODIRATIME}));
  EXPECT_THAT(TimeFlags("lazytime"), IsOkAndHolds(uint64_t{MS_LAZYTIME}));
  EXPECT_THAT(TimeFlags("diratime"), IsOkAndHolds(uint64_t{0}));
  EXPECT_THAT(TimeFlags(""), IsOkAndHolds(uint64_t{0}));
}

// A test that mounts dcfs with nosuid gets it through the backing, which dcfs
// mirrors (russ, 2026-12-21: "yes we should mirror the backing's no-suid
// no-dev and no-exec").
TEST(TimeFlagsTest, NosuidIsTheBackingsFlag) {
  EXPECT_THAT(TimeFlags("nosuid"), IsOkAndHolds(uint64_t{MS_NOSUID}));
  EXPECT_THAT(TimeFlags("relatime,diratime,nosuid"),
              IsOkAndHolds(uint64_t{MS_RELATIME | MS_NOSUID}));
}

TEST(TimeFlagsTest, WordsCombine) {
  EXPECT_THAT(TimeFlags("noatime,nodiratime,lazytime"),
              IsOkAndHolds(uint64_t{MS_NOATIME | MS_NODIRATIME | MS_LAZYTIME}));
  EXPECT_THAT(TimeFlags("relatime,diratime"),
              IsOkAndHolds(uint64_t{MS_RELATIME}));
}

TEST(TimeFlagsTest, AnUnknownWordIsRefused) {
  EXPECT_THAT(TimeFlags("relatime,sync"),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("sync")));
}

TEST(BackingOfTest, TheSourcesParentDirectoryNamesItsDevice) {
  constexpr char kBackings[] =
      "/backing/test=/dev/vdb,/backing/scratch=/dev/vdc";
  EXPECT_THAT(BackingOf(kBackings, "/backing/scratch/fs"),
              IsOkAndHolds(Field(&Backing::device, "/dev/vdc")));
  EXPECT_THAT(BackingOf(kBackings, "/backing/test/fs"),
              IsOkAndHolds(Field(&Backing::dir, "/backing/test")));
}

TEST(BackingOfTest, ASourceOutsideTheBackingsIsRefusedByName) {
  EXPECT_THAT(BackingOf("/backing/test=/dev/vdb", "/backing/test/fs/sub"),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("/backing/test/fs/sub")));
  EXPECT_THAT(BackingOf("", "/backing/test/fs"),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("/backing/test/fs")));
}

// Lines of /proc/self/mountinfo (proc_pid_mountinfo(5)).
constexpr char kMountinfo[] =
    "21 1 254:0 / / rw,relatime - ext4 /dev/vda rw\n"
    "40 21 254:16 / /backing/test rw,relatime - xfs /dev/vdb rw,attr2\n"
    "41 21 254:32 / /backing/scratch rw,relatime - btrfs /dev/vdc rw\n"
    "52 21 0:55 / /mnt/test rw,nosuid shared:7 - fuse.dcfs /backing/test/fs "
    "rw,user_id=0\n"
    "53 21 0:56 / /mnt/sp\\040ace rw - fuse.dcfs /backing/a\\040b\\043c rw\n";

TEST(MountedTypeTest, TheTypeOfTheMountAtTheDirectory) {
  EXPECT_THAT(MountedType(kMountinfo, "/backing/test"), IsOkAndHolds("xfs"));
  EXPECT_THAT(MountedType(kMountinfo, "/backing/scratch"),
              IsOkAndHolds("btrfs"));
}

TEST(MountedTypeTest, ADirectoryThatIsNotAMountPointIsRefused) {
  EXPECT_THAT(MountedType(kMountinfo, "/backing/other"),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("/backing/other is not a mount point")));
}

TEST(DcfsMountListedTest, AFuseDcfsMountOfTheSource) {
  EXPECT_TRUE(DcfsMountListed(kMountinfo, "/backing/test/fs"));
  // mountinfo's escapes of a space and a '#'.
  EXPECT_TRUE(DcfsMountListed(kMountinfo, "/backing/a b#c"));
}

TEST(DcfsMountListedTest, NoFuseDcfsMountOfTheSource) {
  EXPECT_FALSE(DcfsMountListed(kMountinfo, "/backing/scratch/fs"));
  // A native mount whose source is the path is not a dcfs mount.
  EXPECT_FALSE(DcfsMountListed(kMountinfo, "/dev/vdb"));
  EXPECT_FALSE(DcfsMountListed("", "/backing/test/fs"));
}

TEST(CgroupProcsPathTest, TheCgroupsProcsFile) {
  EXPECT_THAT(CgroupProcsPath("/sys/fs/cgroup/cost"),
              IsOkAndHolds("/sys/fs/cgroup/cost/cgroup.procs"));
}

TEST(CgroupProcsPathTest, AnEmptyCostCgroupIsRefused) {
  EXPECT_THAT(CgroupProcsPath(""),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("COST_CGROUP is not set")));
}

Backing Scratch() { return {.dir = "/backing/scratch", .device = "/dev/vdc"}; }

TEST(UnmountVerdictTest, AnUnmountedBackingIsMountedAgain) {
  for (bool listed : {false, true}) {
    EXPECT_THAT(UnmountVerdict(absl::OkStatus(), listed, Scratch()),
                IsOkAndHolds(true))
        << listed;
  }
}

TEST(UnmountVerdictTest, ABusyBackingUnderAListedDcfsMountIsLeftAlone) {
  EXPECT_THAT(UnmountVerdict(ErrnoToStatus(EBUSY, "umount2"), true, Scratch()),
              IsOkAndHolds(false));
}

TEST(UnmountVerdictTest, ABusyBackingWithNoListedDcfsMountIsRefused) {
  EXPECT_THAT(UnmountVerdict(ErrnoToStatus(EBUSY, "umount2"), false, Scratch()),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("/backing/scratch is busy")));
}

TEST(UnmountVerdictTest, AnotherErrorIsTheUnmounts) {
  for (bool listed : {false, true}) {
    EXPECT_THAT(
        UnmountVerdict(ErrnoToStatus(EINVAL, "umount2"), listed, Scratch()),
        StatusIs(absl::StatusCode::kInvalidArgument,
                 HasSubstr("/backing/scratch")))
        << listed;
  }
}

absl::Status MountFailed() { return ErrnoToStatus(EROFS, "mount"); }

TEST(RemountVerdictTest, ADeviceNoSuperblockHoldsIsMountedAnew) {
  EXPECT_THAT(RemountVerdict(absl::OkStatus(), absl::OkStatus(), Scratch()),
              IsOk());
}

TEST(RemountVerdictTest, AFailedMountAloneIsTheMounts) {
  EXPECT_THAT(RemountVerdict(absl::OkStatus(), MountFailed(), Scratch()),
              StatusIs(absl::StatusCode::kPermissionDenied,
                       HasSubstr("mounting /dev/vdc at /backing/scratch")));
}

TEST(RemountVerdictTest, ASuperblockLeftIsRefusedAndTheBackingRestored) {
  EXPECT_THAT(
      RemountVerdict(ErrnoToStatus(EBUSY, "open"), absl::OkStatus(), Scratch()),
      StatusIs(absl::StatusCode::kFailedPrecondition,
               AllOf(HasSubstr("still holds /dev/vdc"),
                     HasSubstr("/backing/scratch is mounted on it again, "
                               "and this mount fails"))));
}

TEST(RemountVerdictTest, ASuperblockLeftAndAFailedMountAreBothSaid) {
  EXPECT_THAT(
      RemountVerdict(ErrnoToStatus(EBUSY, "open"), MountFailed(), Scratch()),
      StatusIs(
          absl::StatusCode::kFailedPrecondition,
          AllOf(HasSubstr("still holds /dev/vdc"), HasSubstr("again failed"),
                HasSubstr("Read-only file system"),
                HasSubstr("/backing/scratch is left "
                          "unmounted"))));
}

TEST(RemountVerdictTest, AnotherErrorOfTheClaimIsTheOpens) {
  EXPECT_THAT(
      RemountVerdict(ErrnoToStatus(ENOENT, "open"), absl::OkStatus(),
                     Scratch()),
      StatusIs(absl::StatusCode::kNotFound,
               AllOf(HasSubstr("/dev/vdc"), HasSubstr("mounted on it again"))));
  EXPECT_THAT(
      RemountVerdict(ErrnoToStatus(ENOENT, "open"), MountFailed(), Scratch()),
      StatusIs(absl::StatusCode::kNotFound,
               HasSubstr("/backing/scratch is left unmounted")));
}

}  // namespace
}  // namespace dcfs
