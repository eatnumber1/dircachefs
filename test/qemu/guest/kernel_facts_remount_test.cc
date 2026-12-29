// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a read-only remount makes durable, natively (row F1643): the
// contract dcfs's read-only remount keeps (formal/app_sync.tla,
// RemountKept; guest/remount_ro_durable_test.cc). A file's data and a new
// directory, written with no fsync, survive a power cut made right after
// `mount -o remount,ro` of the filesystem itself: the remount syncs it.
// - ext4: __ext4_remount calls sync_filesystem before it sets SB_RDONLY,
//   and fails the remount if that fails (fs/ext4/super.c);
// - xfs: xfs_remount_ro calls sync_filesystem first and returns its error
//   (fs/xfs/xfs_super.c);
// - btrfs: btrfs_reconfigure calls sync_filesystem and ignores its result
//   (fs/btrfs/super.c), then btrfs_remount_ro; dcfs fails its remount on a
//   failed sync over btrfs too (dcfs(8), "Remounting").
// All three run inside reconfigure_super after sb_prepare_remount_readonly
// has refused any writer and blocked new ones (fs/super.c, fs/namespace.c).
// Linux v7.3-rc7 and v6.12 alike.
//
// The control: without the remount, the same cut loses the data, so the
// cut is one (dm-flakey's drop_writes, guest/fault_disk.h). The backing
// filesystem commits only when asked (commit=2147483 for ext4 and btrfs,
// as fault_lookup_test mounts it) and the kernel's writeback is off
// (QuietWriteback), so nothing else writes the data meanwhile.
//
// sync(2) does the same (ASyncMakesItDurable), the model's premise for it.
// What a failed remount's revert relies on (dcfs/remount.cc): a
// reconfigure by fspick(2) and FSCONFIG_CMD_RECONFIGURE changes the
// superblock alone, not a mount's own read-only flag (vfs_cmd_reconfigure
// runs reconfigure_super, fs/fsopen.c), and mount_setattr(2) clears that
// flag alone (mount_setattr_prepare, fs/namespace.c); both since Linux 5.12
// (Linux v7.3-rc7 cited).
//
// One target per filesystem; DCFS_BACKING_FSTYPE (BUILD.bazel) names it.

#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/mount.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)
#include <sys/stat.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/file_handle.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/fault_disk.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AnyOf;
using ::testing::StartsWith;

constexpr std::string_view kFstype = DCFS_BACKING_FSTYPE;
// A SCSI disk, as in fault_lookup_test.
constexpr std::string_view kDisk = "/dev/dcfs-scsi/sdc";
constexpr std::string_view kSrc = "/src";
constexpr std::string_view kData = "written with no fsync\n";

constexpr std::string_view kMountOptions =
    kFstype == "xfs" ? "" : "commit=2147483";

absl::Status MountFs(const FaultDisk &disk) {
  std::string options(kMountOptions);
  return BackingMount(disk.Path().c_str(), kSrc, std::string(kFstype).c_str(),
                      0, options.empty() ? nullptr : options.c_str());
}

absl::Status RemountReadOnly(const FaultDisk &disk) {
  std::string options(kMountOptions);
  return BackingMount(disk.Path().c_str(), kSrc, std::string(kFstype).c_str(),
                      MS_REMOUNT | MS_RDONLY,
                      options.empty() ? nullptr : options.c_str());
}

// The file's contents, or the error of its open.
absl::StatusOr<std::string> Contents(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::Cwd(), path, O_RDONLY));
  return ReadAllFromBacking(fd);
}

class RemountFactsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(disk_, FaultDisk::Wrap("fremount", kDisk));
    // The guest or an earlier case may already have kSrc.
    ASSERT_THAT(Mkdir(kSrc),
                AnyOf(IsOk(), StatusIs(absl::StatusCode::kAlreadyExists)));
    ASSERT_THAT(MountFs(*disk_), IsOk());
    mounted_ = true;
    ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
    quiet_ = std::make_unique<QuietWriteback>(std::move(quiet));
    // Durable before the case: only the case's own writes are at stake.
    syscalls::sync();
  }

  void TearDown() override {
    if (mounted_) EXPECT_THAT(BackingUmount2(kSrc, 0), IsOk());
    disk_.reset();
  }

  // A directory and a file's data, with no fsync. The disk outlives a case
  // (one guest runs them all), so each writes under a name of its own.
  static void Write() {
    ASSERT_THAT(Mkdir(Path("")), IsOk());
    ASSERT_THAT(WriteFile(Path("/f"), kData), IsOk());
  }

  // `leaf` of the case's directory.
  static std::string Path(std::string_view leaf) {
    return absl::StrCat(
        kSrc, "/",
        ::testing::UnitTest::GetInstance()->current_test_info()->name(), leaf);
  }

  // The power cut, then the filesystem as its disk holds it.
  void CutAndMountAgain() {
    ASSERT_THAT(disk_->DropWrites(), IsOk());
    // A plain unmount: nothing else holds the filesystem, so the mount
    // below reads the disk, not this one's memory.
    ASSERT_THAT(BackingUmount2(kSrc, 0), IsOk());
    mounted_ = false;
    ASSERT_THAT(disk_->Heal(), IsOk());
    ASSERT_THAT(MountFs(*disk_), IsOk());
    mounted_ = true;
  }

  absl_nullable std::unique_ptr<FaultDisk> disk_;
  absl_nullable std::unique_ptr<QuietWriteback> quiet_;
  bool mounted_ = false;
};

TEST_F(RemountFactsTest, ACutLosesWhatNothingSynced) {
  ASSERT_NO_FATAL_FAILURE(Write());
  ASSERT_NO_FATAL_FAILURE(CutAndMountAgain());
  absl::StatusOr<std::string> after = Contents(Path("/f"));
  EXPECT_TRUE(!after.ok() || *after != kData)
      << "the cut kept data nothing synced: it cuts nothing";
}

TEST_F(RemountFactsTest, AReadOnlyRemountMakesItDurable) {
  ASSERT_NO_FATAL_FAILURE(Write());
  ASSERT_THAT(RemountReadOnly(*disk_), IsOk());
  ASSERT_NO_FATAL_FAILURE(CutAndMountAgain());
  ASSERT_OK_AND_ASSIGN(struct stat d, BackingFstatat(DirFd::Cwd(), Path(""),
                                                     AT_SYMLINK_NOFOLLOW));
  EXPECT_TRUE(S_ISDIR(d.st_mode));
  EXPECT_THAT(Contents(Path("/f")), IsOkAndHolds(std::string(kData)));
}

// sync(2) makes the same durable: ksys_sync syncs every superblock
// (iterate_supers, fs/sync.c, Linux v7.3-rc7), so a backing dcfs serves
// (formal/app_sync.tla's Sync, a premise).
TEST_F(RemountFactsTest, ASyncMakesItDurable) {
  ASSERT_NO_FATAL_FAILURE(Write());
  syscalls::sync();
  ASSERT_NO_FATAL_FAILURE(CutAndMountAgain());
  ASSERT_OK_AND_ASSIGN(struct stat d, BackingFstatat(DirFd::Cwd(), Path(""),
                                                     AT_SYMLINK_NOFOLLOW));
  EXPECT_TRUE(S_ISDIR(d.st_mode));
  EXPECT_THAT(Contents(Path("/f")), IsOkAndHolds(std::string(kData)));
}

// The options of the mount at kSrc: per-mount (the sixth field of its
// mountinfo line) and the superblock's (the last).
absl::StatusOr<std::pair<std::string, std::string>> SrcOptions() {
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      BackingOpenat(DirFd::Cwd(), "/proc/self/mountinfo", O_RDONLY));
  ASSIGN_OR_RETURN(std::string mountinfo, ReadAllFromBacking(fd));
  constexpr size_t kMountPoint = 4;
  constexpr size_t kOptions = 5;
  std::optional<std::pair<std::string, std::string>> found;
  for (std::string_view line : absl::StrSplit(mountinfo, '\n')) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    if (fields.size() > kOptions && fields[kMountPoint] == kSrc) {
      found = {std::string(fields[kOptions]), std::string(fields.back())};
    }
  }
  if (!found.has_value()) return absl::NotFoundError(kSrc);
  return *found;
}

TEST_F(RemountFactsTest, AReconfigureLeavesTheMountsFlagAndSetattrClearsIt) {
  ASSERT_THAT(RemountReadOnly(*disk_), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor context,
                       syscalls::fspick(DirFd::Cwd(), kSrc, 0));
  ASSERT_THAT(syscalls::fsconfig(context, FSCONFIG_SET_FLAG, "rw"), IsOk());
  ASSERT_THAT(syscalls::fsconfig(context, FSCONFIG_CMD_RECONFIGURE), IsOk());
  auto options = SrcOptions();
  ASSERT_THAT(options.status(), IsOk());
  EXPECT_THAT(options->first, StartsWith("ro")) << "the mount's own flag";
  EXPECT_THAT(options->second, StartsWith("rw")) << "the superblock";
  ASSERT_THAT(syscalls::mount_setattr(DirFd::Cwd(), kSrc, 0,
                                      {.attr_set = 0,
                                       .attr_clr = MOUNT_ATTR_RDONLY,
                                       .propagation = 0,
                                       .userns_fd = 0}),
              IsOk());
  options = SrcOptions();
  ASSERT_THAT(options.status(), IsOk());
  EXPECT_THAT(options->first, StartsWith("rw"));
}

// An open by handle of a live file whose inode cannot be read says ESTALE, as
// one of a removed file does (fs/exportfs/expfs.c:exportfs_decode_fh_raw, Linux
// v6.18): dcfs's start cannot tell the two apart by it (dcfs/backing.cc,
// ProbeRecoveredRow).
TEST_F(RemountFactsTest, AnUnreadableFilesHandleSaysEstale) {
  ASSERT_THAT(Mkdir(Path("")), IsOk());
  // The file's inode is far from all that a mount reads, on either side
  // (fault_lookup_test.cc, kPaddingFilesPerSide).
  constexpr int kPaddingFilesPerSide = 3000;
  FileHandle handle;
  for (std::string_view side : {"/before", "/after"}) {
    ASSERT_THAT(Mkdir(Path(side)), IsOk());
    for (int i = 0; i < kPaddingFilesPerSide; ++i) {
      ASSERT_THAT(WriteFile(absl::StrCat(Path(side), "/", i)), IsOk());
    }
    if (side == "/after") break;
    ASSERT_THAT(WriteFile(Path("/f"), kData), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                         BackingOpenat(DirFd::Cwd(), Path("/f"), O_PATH));
    ASSERT_OK_AND_ASSIGN(handle, FileHandle::FromFd(file));
  }
  ASSERT_THAT(BackingUmount2(kSrc, 0), IsOk());
  mounted_ = false;
  ASSERT_THAT(DropKernelCaches(), IsOk());
  ASSERT_THAT(MountFs(*disk_), IsOk());
  mounted_ = true;
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor mount,
                         BackingOpenat(DirFd::Cwd(), kSrc, O_RDONLY));
    ASSERT_THAT(disk_->ErrorReads(), IsOk());
    EXPECT_EQ(StatusToErrno(handle.OpenOn(mount, O_RDONLY).status()), ESTALE);
    ASSERT_THAT(disk_->Heal(), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor file, handle.OpenOn(mount, O_RDONLY));
    EXPECT_THAT(ReadAllFromBacking(file), IsOkAndHolds(std::string(kData)));
  }
}

}  // namespace
}  // namespace dcfs
