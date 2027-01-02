// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a cache keeps over the first reboot after it was made, and over the
// second. It may not know of a write that failed before it was there
// (guest/wipe_fault_test.cc), so it is read again after the first one; but only
// over a filesystem that says that a write has failed.
#include <fcntl.h>
#include <linux/fs.h>  // FS_IOC_SETFLAGS, FS_IMMUTABLE_FL
#include <linux/mount.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)
#include <sys/sysmacros.h>

#include <memory>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/syscalls.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/deployment_checks.h"
#include "test/qemu/guest/fill_filesystem.h"
#include "test/qemu/guest/forget_harness.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/wipe_world.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

constexpr std::string_view kBootId = "/proc/sys/kernel/random/boot_id";
constexpr mode_t kPermissionBits = 07777;
constexpr mode_t kFirst = 0600;
constexpr mode_t kSecond = 0640;
constexpr mode_t kThird = 0604;

struct NewCacheSource {
  std::string_view disk = "/dev/dcfs-scsi/sdb";
  std::string_view fstype = "ext4";
  // The mode of its one file that dcfs shows after the first reboot, and after
  // the second. The file has another after each.
  mode_t after_one = kFirst;
  mode_t after_two = kFirst;
  // An error that it has counted, and counts until an e2fsck.
  bool has_an_error = false;
  // Not one free block.
  bool is_full = false;
  // SOURCE's root directory is immutable, so it gives no answer.
  bool immutable = false;
  // How SOURCE is mounted.
  bool read_only = false;
  bool idmapped = false;
  // SOURCE is a subvolume, and not the one that a mount of the disk shows.
  bool in_subvolume = false;
};

class NewCacheRebootTest
    : public testing::TestWithParam<bedrock::NamedInput<NewCacheSource>> {
 protected:
  void SetUp() override {
    for (const std::string &dir : {dir_, disk_, source_, world_dir_}) {
      ASSERT_THAT(MakeDirectory(dir), IsOk());
    }
    ASSERT_THAT(WriteStringToFile(boot_id_, "boot 0\n"), IsOk());
    ASSERT_THAT(
        BackingMount(boot_id_.c_str(), kBootId, nullptr, MS_BIND, nullptr),
        IsOk());
    ASSERT_THAT(MountDisk(), IsOk());
    if (GetParam().input.in_subvolume) {
      ASSERT_THAT(MakeSubvolume(disk_, "subvolume"), IsOk());
    }
    ASSERT_THAT(WriteStringToFile(absl::StrCat(Root(), "/file"), ""), IsOk());
    ASSERT_THAT(SetMode(kFirst), IsOk());
    if (GetParam().input.has_an_error) ASSERT_THAT(CountAnError(), IsOk());
    if (GetParam().input.is_full) {
      ASSERT_THAT(FillFilesystem(absl::StrCat(disk_, "/full")), IsOk());
    }
    if (GetParam().input.immutable) {
      ASSERT_THAT(SetFlags(FS_IMMUTABLE_FL), IsOk());
    }
    ASSERT_THAT(MountSource(), IsOk());
  }

  void TearDown() override {
    world_.reset();
    if (GetParam().input.immutable) EXPECT_THAT(SetFlags(0), IsOk());
    RemoveAll(absl::StrCat(disk_, "/full"));
    EXPECT_THAT(UnmountBoth(), IsOk());
    EXPECT_THAT(BackingUmount2(kBootId, 0), IsOk());
  }

  // The mode of the file through dcfs.
  absl::StatusOr<mode_t> Shown() const {
    ASSIGN_OR_RETURN(struct stat st,
                     BackingFstatat(DirFd::kCwd, world_->Mount("file"), 0));
    return st.st_mode & kPermissionBits;
  }

  // Makes the cache, and looks at the file.
  absl::Status MakeTheCache() {
    ASSIGN_OR_RETURN(world_, WipeWorld::Create(world_dir_, source_));
    return Shown().status();
  }

  // Stops dcfs, and starts it again on another boot. The file has the mode
  // `mode` then, which dcfs cannot know of: no other program may change the
  // backing (docs/limitations.md), and so it shows
  // whether dcfs has read the file again.
  absl::Status Reboot(mode_t mode) {
    RETURN_IF_ERROR(world_->Stop(StopHow::kInOrder));
    RETURN_IF_ERROR(UnmountBoth());
    RETURN_IF_ERROR(
        WriteStringToFile(boot_id_, absl::StrCat("boot ", ++boots_, "\n")));
    RETURN_IF_ERROR(MountDisk());
    RETURN_IF_ERROR(SetMode(mode));
    RETURN_IF_ERROR(MountSource());
    return world_->StartDaemon();
  }

 private:
  // SOURCE's root on the disk.
  std::string Root() const {
    return absl::StrCat(disk_,
                        GetParam().input.in_subvolume ? "/subvolume" : "");
  }
  absl::Status MountDisk() const {
    const NewCacheSource &source = GetParam().input;
    return BackingMount(std::string(source.disk).c_str(), disk_,
                        std::string(source.fstype).c_str(), 0,
                        source.fstype == "ext4" ? "errors=continue" : "");
  }
  absl::Status SetMode(mode_t mode) const {
    return BackingFchmodat(DirFd::kCwd, absl::StrCat(Root(), "/file"), mode, 0);
  }

  // Sets the flags of the disk's root directory.
  absl::Status SetFlags(int flags) const {
    ASSIGN_OR_RETURN(FileDescriptor root,
                     BackingOpenat(DirFd::kCwd, disk_, O_RDONLY));
    return BackingIoctl<FS_IOC_SETFLAGS>(root, &flags).status();
  }

  // Mounts SOURCE.
  absl::Status MountSource() const {
    ASSIGN_OR_RETURN(FileDescriptor tree,
                     syscalls::open_tree(DirFd::kCwd, Root(), OPEN_TREE_CLONE));
    if (GetParam().input.idmapped) {
      ASSIGN_OR_RETURN(FileDescriptor userns,
                       UserNamespaceWithMap("0 100000 1000\n"));
      RETURN_IF_ERROR(IdmapDetachedMount(tree, userns));
    }
    RETURN_IF_ERROR(syscalls::move_mount(tree, "", DirFd::kCwd, source_,
                                         MOVE_MOUNT_F_EMPTY_PATH));
    if (!GetParam().input.read_only) return absl::OkStatus();
    return BackingMount("", source_, nullptr, MS_REMOUNT | MS_BIND | MS_RDONLY,
                        nullptr);
  }
  absl::Status UnmountBoth() const {
    absl::Status unmounted = BackingUmount2(source_, 0);
    unmounted.Update(BackingUmount2(disk_, 0));
    return unmounted;
  }

  absl::Status CountAnError() const {
    ASSIGN_OR_RETURN(struct stat st, syscalls::stat(disk_));
    ASSIGN_OR_RETURN(
        std::string device,
        syscalls::readlink(absl::StrCat("/sys/dev/block/", major(st.st_dev),
                                        ":", minor(st.st_dev))));
    return WriteStringToFile(
        absl::StrCat("/sys/fs/ext4/", device.substr(device.rfind('/') + 1),
                     "/trigger_fs_error"),
        "a test");
  }

  std::string dir_ = absl::StrCat(TestTmp(), "/", GetParam().name);
  std::string disk_ = absl::StrCat(dir_, "/disk");
  std::string source_ = absl::StrCat(dir_, "/source");
  std::string world_dir_ = absl::StrCat(dir_, "/world");
  std::string boot_id_ = absl::StrCat(dir_, "/boot");
  int boots_ = 0;
  absl_nullable std::unique_ptr<WipeWorld> world_;
};

// No proof: it is what the filesystems answer. Tried:
// //tools/parser_proof:owed_sync_* prove what a start does with the answer.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(NewCacheRebootTest, IsReadAgainOnceOnlyIfAWriteFailed) {
  ASSERT_THAT(MakeTheCache(), IsOk());
  ASSERT_THAT(Reboot(kSecond), IsOk());
  EXPECT_THAT(Shown(), IsOkAndHolds(GetParam().input.after_one));
  ASSERT_THAT(Reboot(kThird), IsOk());
  EXPECT_THAT(Shown(), IsOkAndHolds(GetParam().input.after_two));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Sources, NewCacheRebootTest,
    testing::Values(
        bedrock::NamedInput<NewCacheSource>{"Ext4", {}},
        bedrock::NamedInput<NewCacheSource>{"Ext4WithoutAJournal",
                                            {.disk = "/dev/dcfs-scsi/sda"}},
        bedrock::NamedInput<NewCacheSource>{"Full", {.is_full = true}},
        bedrock::NamedInput<NewCacheSource>{"Immutable", {.immutable = true}},
        bedrock::NamedInput<NewCacheSource>{"ReadOnly", {.read_only = true}},
        bedrock::NamedInput<NewCacheSource>{"Idmapped", {.idmapped = true}},
        bedrock::NamedInput<NewCacheSource>{"WithAnOldError",
                                            {.disk = "/dev/dcfs-scsi/sdc",
                                             .after_one = kSecond,
                                             .after_two = kSecond,
                                             .has_an_error = true}},
        bedrock::NamedInput<NewCacheSource>{"ReadOnlyWithAnOldError",
                                            {.disk = "/dev/dcfs-scsi/sdd",
                                             .after_one = kSecond,
                                             .after_two = kSecond,
                                             .has_an_error = true,
                                             .read_only = true}},
        bedrock::NamedInput<NewCacheSource>{
            "Xfs", {.disk = "/dev/dcfs-scsi/sde", .fstype = "xfs"}},
        bedrock::NamedInput<NewCacheSource>{
            "XfsIdmapped",
            {.disk = "/dev/dcfs-scsi/sde", .fstype = "xfs", .idmapped = true}},
        bedrock::NamedInput<NewCacheSource>{
            "Btrfs", {.disk = "/dev/dcfs-scsi/sdf", .fstype = "btrfs"}},
        bedrock::NamedInput<NewCacheSource>{"BtrfsSubvolumeIdmapped",
                                            {.disk = "/dev/dcfs-scsi/sdf",
                                             .fstype = "btrfs",
                                             .idmapped = true,
                                             .in_subvolume = true}}),
    bedrock::CaseName());

}  // namespace
}  // namespace dcfs
