// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a start after a power loss shows of a removal that the daemon had not
// recorded (phase 3): what the backing filesystem shows of one after the same
// power loss. Whether the removal had reached the disk (the row's object is
// gone) or not (it is there again, with its data).
//
// The power loss is dm-flakey's: both disks drop every write from the cut on.
// The boot id is a file of the test's mounted over the kernel's, as the machine
// does not start again.
#include <fcntl.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)

#include <cerrno>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/cut_removal.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/fault_disk.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAreArray;
using ::testing::HasSubstr;

constexpr std::string_view kFstype = DCFS_BACKING_FSTYPE;
constexpr std::string_view kSrc = "/src";
constexpr std::string_view kCacheDir = "/cache";
constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kBootId = "/proc/sys/kernel/random/boot_id";

absl::Status Syncfs(std::string_view dir) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, dir, O_RDONLY | O_DIRECTORY));
  return BackingSyncfs(fd);
}

class RemovalPowerLossTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(backing_,
                         FaultDisk::Wrap("fbacking", "/dev/dcfs-scsi/sdc"));
    ASSERT_OK_AND_ASSIGN(cache_,
                         FaultDisk::Wrap("fcache", "/dev/dcfs-scsi/sdd"));
    for (std::string_view dir : {kSrc, kCacheDir, kMnt}) {
      if (absl::Status made = Mkdir(dir); StatusToErrno(made) != EEXIST) {
        ASSERT_THAT(made, IsOk());
      }
    }
    ASSERT_THAT(MountDisks(), IsOk());
    ASSERT_THAT(NewBootId(), IsOk());
    ASSERT_THAT(
        BackingMount(BootIdFile().c_str(), kBootId, nullptr, MS_BIND, nullptr),
        IsOk());
  }

  void TearDown() override {
    mount_.reset();
    EXPECT_THAT(BackingUmount2(kBootId, 0), IsOk());
    EXPECT_THAT(UnmountDisks(), IsOk());
  }

  static std::string BootIdFile() { return absl::StrCat(TestTmp(), "/boot"); }
  absl::Status NewBootId() {
    return WriteFile(BootIdFile(), absl::StrCat("boot ", ++boots_, "\n"));
  }

  absl::Status MountDisks() {
    RETURN_IF_ERROR(BackingMount(backing_->Path().c_str(), kSrc,
                                 std::string(kFstype).c_str(), 0, nullptr));
    return BackingMount(cache_->Path().c_str(), kCacheDir, "ext4", 0, nullptr);
  }
  static absl::Status UnmountDisks() {
    // Not lazily: the disks' next mount must read what is on them.
    absl::Status unmounted = BackingUmount2(kSrc, 0);
    unmounted.Update(BackingUmount2(kCacheDir, 0));
    return unmounted;
  }

  // With the cache `tag`: a case makes its trees while no dcfs serves them.
  absl::Status StartDcfs(std::string_view tag) {
    ASSIGN_OR_RETURN(
        mount_,
        StartDcfsMount({.source = std::string(kSrc),
                        .mountpoint = std::string(kMnt),
                        .cache_db = absl::StrCat(kCacheDir, "/", tag)}));
    return absl::OkStatus();
  }

  // Cuts `removal` through dcfs and on the backing alone, each in a tree of its
  // own, and compares what the two show after the power loss.
  void Compare(const Removal &removal, bool on_disk) {
    std::string tag = absl::StrCat(removal.name, on_disk ? "-on" : "-off");
    std::string native = absl::StrCat(kSrc, "/native-", tag);
    std::string backing = absl::StrCat(kSrc, "/served-", tag);
    std::string served = absl::StrCat(kMnt, "/served-", tag);
    ASSERT_THAT(MakeTree(native), IsOk());
    ASSERT_THAT(MakeTree(backing), IsOk());
    ASSERT_THAT(Syncfs(kSrc), IsOk());
    ASSERT_THAT(StartDcfs(tag), IsOk());
    ASSERT_OK_AND_ASSIGN(Handles native_handles, HandlesOf(native));
    ASSERT_OK_AND_ASSIGN(Handles served_handles, HandlesOf(served));
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> before,
                         LookAt(std::string(kMnt), served, served_handles));
    ASSERT_THAT(Syncfs(kCacheDir), IsOk());

    if (!on_disk) ASSERT_THAT(backing_->DropWrites(), IsOk());
    ASSERT_THAT(removal.Run(native), IsOk());
    {
      ASSERT_OK_AND_ASSIGN(
          HeldRemoval held,
          HeldRemoval::Start(*mount_, removal, served, backing));
      if (on_disk) ASSERT_THAT(Syncfs(kSrc), IsOk());
      ASSERT_THAT(backing_->DropWrites(), IsOk());
      ASSERT_THAT(cache_->DropWrites(), IsOk());
      ASSERT_THAT(held.Crash(*mount_), IsOk());
    }
    ASSERT_THAT(UnmountDisks(), IsOk());
    ASSERT_THAT(backing_->Heal(), IsOk());
    ASSERT_THAT(cache_->Heal(), IsOk());
    ASSERT_THAT(MountDisks(), IsOk());
    ASSERT_THAT(NewBootId(), IsOk());
    ASSERT_THAT(StartDcfs(tag), IsOk());

    ASSERT_OK_AND_ASSIGN(std::string log, mount_->Log());
    EXPECT_THAT(log, HasSubstr("(the machine rebooted meanwhile"));
    EXPECT_EQ(absl::StrContains(log, "kept 1 rows whose handles answer"),
              on_disk && removal.goes)
        << log;
    for (std::string_view when : {"at once", "a new file made"}) {
      ASSERT_OK_AND_ASSIGN(std::vector<std::string> on_backing,
                           LookAt(std::string(kSrc), native, native_handles));
      ASSERT_OK_AND_ASSIGN(std::vector<std::string> through_dcfs,
                           LookAt(std::string(kMnt), served, served_handles));
      EXPECT_THAT(through_dcfs, ElementsAreArray(on_backing)) << when;
      // The removal is there or is not, as this case says.
      if (when == "at once") {
        EXPECT_EQ(through_dcfs == before, !on_disk)
            << absl::StrJoin(through_dcfs, "\n");
      }
      // It may get a gone one's number.
      ASSERT_THAT(WriteFile(absl::StrCat(native, "/again"), "another"), IsOk());
      ASSERT_THAT(WriteFile(absl::StrCat(served, "/again"), "another"), IsOk());
    }
    ASSERT_THAT(mount_->Unmount(), IsOk());
    mount_.reset();
  }

  absl_nullable std::unique_ptr<FaultDisk> backing_;
  absl_nullable std::unique_ptr<FaultDisk> cache_;
  absl_nullable std::unique_ptr<DaemonMount> mount_;
  int boots_ = 0;
};

class RemovalPowerLossDiskTest
    : public RemovalPowerLossTest,
      public testing::WithParamInterface<bedrock::NamedInput<bool>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(RemovalPowerLossDiskTest, ARemovalEndsAsOnTheDisk) {
  for (const Removal &removal : kRemovals) {
    SCOPED_TRACE(removal.what);
    ASSERT_NO_FATAL_FAILURE(Compare(removal, /*on_disk=*/GetParam().input));
  }
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, RemovalPowerLossDiskTest,
    testing::Values(bedrock::NamedInput<bool>{"ARemovalOnTheDiskIsDone", true},
                    bedrock::NamedInput<bool>{"ARemovalThatTheDiskLostIsUndone",
                                              false}),
    bedrock::CaseName());

}  // namespace
}  // namespace dcfs
