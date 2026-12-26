// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a filesystem answers to FS_IOC_SHUTDOWN, natively, on each kernel and
// each filesystem dcfs forwards it to (row F1442; the design is
// docs/plan/notes/fs-ioc-shutdown-2026-12-19.md). dcfs passes the caller's
// flag and credentials through unchanged and passes the answer back, so
// these are the answers a caller through dcfs must get, and the state dcfs
// meets after the stop:
// - the one check is capable(CAP_SYS_ADMIN), made before the flag is read:
//   EPERM comes before a bad pointer's EFAULT (fs/ext4/ioctl.c:
//   ext4_ioctl_shutdown, fs/xfs/xfs_ioctl.c:xfs_file_ioctl's
//   XFS_IOC_GOINGDOWN, fs/btrfs/ioctl.c:btrfs_ioctl_shutdown; Linux v7.3-rc7,
//   and the same for ext4 and xfs at v6.12);
// - a flag above FS_SHUTDOWN_FLAGS_NOLOGFLUSH is EINVAL, and stops nothing
//   (ext4_force_shutdown, xfs_fs_goingdown's default case, btrfs's
//   BTRFS_SHUTDOWN_FLAGS_LAST);
// - a repeated stop answers 0 (ext4_force_shutdown and btrfs_ioctl_shutdown
//   return 0 once stopped; xfs_fs_goingdown's xfs_force_shutdown does
//   nothing the second time);
// - a stat of an inode the filesystem holds succeeds on a stopped ext4 and
//   btrfs (ext4_getattr and btrfs_getattr do not look) and fails with EIO on
//   xfs (xfs_vn_getattr checks xfs_is_shutdown), which is why dcfs, whose
//   cache answers like ext4, cannot be the backing's twin on xfs (the note's
//   2.3);
// - a stopped btrfs fails syncfs: start_transaction refuses with EROFS once
//   btrfs_force_shutdown set fs_error (fs/btrfs/transaction.c:
//   start_transaction, reached from
//   fs/btrfs/super.c:btrfs_sync_fs by btrfs_attach_transaction_barrier),
//   while an fsync of its idle root answers 0 (fs/btrfs/file.c:
//   btrfs_sync_file returns at skip_inode_logging before it starts a
//   transaction). So dcfs's sync point over a stopped btrfs fails at the
//   syncfs, not at the fsync of the root that follows it
//   (dcfs/backing.cc:SyncfsMadeDurable);
// - btrfs has the ioctl only from Linux v7.1 (6b1ac78dd0f2 added it in v6.19
//   behind CONFIG_BTRFS_EXPERIMENTAL, 41e706c07ef9 enabled it for every build
//   in v7.1-rc2); before it, ENOTTY.
// The sources cited above are Linux v7.3-rc7's unless they name another.
// ext4's and xfs's syncfs after a stop are pinned by kernel_facts_test.cc
// (StoppedExt4FactsTest, ShutDownXfsFactsTest), and what FUSE sends for the
// ioctl by its FuseShutdownFactsTest.
//
// vdc is the variant's filesystem (test/qemu/BUILD.bazel,
// kernel_facts_shutdown_test_*), mounted by each test and unmounted after it:
// the mount after a stop recovers it, as a native cycle mount does.

#include <fcntl.h>
#include <linux/capability.h>
#include <linux/magic.h>
#include <sys/statfs.h>
#include <sys/utsname.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/testonly/capabilities.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// "ok", or the errno's name.
std::string Result(const absl::Status &status) {
  if (status.ok()) return "ok";
  return ErrnoToErrorName(StatusToErrno(status));
}

// The variant's filesystem: vdb's, where TestTmp() lives, which vdc shares
// (BUILD formats both with it).
enum class Fs { kExt4, kXfs, kBtrfs };

absl::StatusOr<Fs> VariantFs() {
  ASSIGN_OR_RETURN(struct statfs fs, syscalls::statfs(TestTmp()));
  switch (static_cast<uint32_t>(fs.f_type)) {
    case EXT4_SUPER_MAGIC:
      return Fs::kExt4;
    case XFS_SUPER_MAGIC:
      return Fs::kXfs;
    case BTRFS_SUPER_MAGIC:
      return Fs::kBtrfs;
    default:
      return absl::FailedPreconditionError(
          absl::StrCat("TestTmp() is on filesystem ", fs.f_type));
  }
}

std::string_view FsName(Fs fs) {
  switch (fs) {
    case Fs::kExt4:
      return "ext4";
    case Fs::kXfs:
      return "xfs";
    case Fs::kBtrfs:
      return "btrfs";
  }
  return "unknown";
}

// Whether a kernel of release `release` (uname's) is Linux 7.1 or later,
// where btrfs has the ioctl for every build (41e706c07ef9, v7.1-rc2).
bool BtrfsHasShutdown(std::string_view release) {
  constexpr int kMajor = 7;
  constexpr int kMinor = 1;
  std::vector<std::string_view> parts =
      absl::StrSplit(release, absl::ByAnyChar(".-"));
  int major = 0;
  int minor = 0;
  return parts.size() >= 2 && absl::SimpleAtoi(parts[0], &major) &&
         absl::SimpleAtoi(parts[1], &minor) &&
         (major > kMajor || (major == kMajor && minor >= kMinor));
}

// Takes `cap` out of this thread's effective and permitted sets.
absl::Status DropMyCapability(int cap) {
  ASSIGN_OR_RETURN(syscalls::CapabilitySets sets, syscalls::capget());
  sets.effective = Without(sets.effective, cap);
  sets.permitted = Without(sets.permitted, cap);
  return syscalls::capset(sets);
}

// The variant's filesystem on vdc, mounted, and its root open.
class StoppedFilesystemFactsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(fs_, VariantFs());
    ASSERT_OK_AND_ASSIGN(struct utsname uts, syscalls::uname());
    release_ = uts.release;
    has_shutdown_ = fs_ != Fs::kBtrfs || BtrfsHasShutdown(release_);
    ASSERT_OK_AND_ASSIGN(mount_point_, syscalls::mkdtemp(absl::StrCat(
                                           TestTmp(), "/stopped_XXXXXX")));
    ASSERT_THAT(BackingMount("/dev/vdc", mount_point_,
                             std::string(FsName(fs_)).c_str(), 0, nullptr),
                IsOk());
    mounted_ = true;
    ASSERT_OK_AND_ASSIGN(root_, BackingOpenat(DirFd::kCwd, mount_point_,
                                              O_RDONLY | O_DIRECTORY));
  }

  void TearDown() override {
    root_ = FileDescriptor();  // Closed before the unmount.
    if (mounted_) EXPECT_THAT(BackingUmount2(mount_point_, 0), IsOk());
  }

  // Unmounts it and mounts it again, with no commit of its own while a test
  // runs (as forget_power_loss_test.cc's MountIt).
  absl::Status MountAgain() {
    root_ = FileDescriptor();
    RETURN_IF_ERROR(BackingUmount2(mount_point_, 0));
    mounted_ = false;
    if (fs_ == Fs::kXfs) {
      // The most it takes (Documentation/admin-guide/xfs.rst): two hours.
      RETURN_IF_ERROR(
          WriteStringToFile("/proc/sys/fs/xfs/xfssyncd_centisecs", "720000"));
    }
    RETURN_IF_ERROR(BackingMount("/dev/vdc", mount_point_,
                                 std::string(FsName(fs_)).c_str(), 0,
                                 fs_ == Fs::kXfs ? nullptr : "commit=3600"));
    mounted_ = true;
    ASSIGN_OR_RETURN(root_, BackingOpenat(DirFd::kCwd, mount_point_,
                                          O_RDONLY | O_DIRECTORY));
    return absl::OkStatus();
  }

  // The ioctl on the root with `flag`.
  std::string Stop(uint32_t flag) const {
    return Result(BackingIoctl<kFsIocShutdown>(root_, &flag).status());
  }

  // The ioctl's answer where this kernel's filesystem lacks it, or `want`.
  std::string Expected(std::string_view want) const {
    return has_shutdown_ ? std::string(want) : "ENOTTY";
  }

  // Whether a new file can be made on it: it is not stopped.
  std::string Create(std::string_view name) const {
    return Result(WriteFile(absl::StrCat(mount_point_, "/", name), "x"));
  }

  Fs fs_ = Fs::kExt4;
  std::string release_;
  bool has_shutdown_ = false;
  std::string mount_point_;
  bool mounted_ = false;
  FileDescriptor root_;
};

// EPERM for a root without CAP_SYS_ADMIN even with no flag to read, and
// EFAULT for one with it: the capability is checked first. Neither stops.
TEST_F(StoppedFilesystemFactsTest, TheCapabilityIsCheckedBeforeTheFlagIsRead) {
  absl::StatusOr<std::string> without = InChild([&] {
    absl::Status dropped = DropMyCapability(CAP_SYS_ADMIN);
    if (!dropped.ok()) return absl::StatusOr<std::string>(dropped);
    return absl::StatusOr<std::string>(
        Result(BackingIoctl<kFsIocShutdown>(root_, nullptr).status()));
  });
  ASSERT_THAT(without, IsOk());
  EXPECT_EQ(*without, Expected("EPERM")) << release_;
  EXPECT_EQ(Result(BackingIoctl<kFsIocShutdown>(root_, nullptr).status()),
            Expected("EFAULT"))
      << release_;
  EXPECT_EQ(Create("after-refusals"), "ok");
}

TEST_F(StoppedFilesystemFactsTest,
       AFlagAboveNologflushIsEinvalAndStopsNothing) {
  EXPECT_EQ(Stop(kShutdownNologflush + 1), Expected("EINVAL")) << release_;
  EXPECT_EQ(Create("after-einval"), "ok");
}

TEST_F(StoppedFilesystemFactsTest, AStopAndARepeatedStopAnswerZero) {
  EXPECT_EQ(Stop(kShutdownNologflush), Expected("ok")) << release_;
  EXPECT_EQ(Stop(kShutdownNologflush), Expected("ok")) << release_;
  if (has_shutdown_) EXPECT_NE(Create("after-stop"), "ok");
}

// The answer to a stat after a stop, of a file the filesystem holds in
// memory (open, and stat'ed before).
TEST_F(StoppedFilesystemFactsTest, AStatAfterAStopFailsOnlyOnXfs) {
  std::string path = absl::StrCat(mount_point_, "/held");
  ASSERT_THAT(WriteFile(path, "x"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  ASSERT_EQ(Result(BackingFstat(held).status()), "ok");
  ASSERT_EQ(Stop(kShutdownNologflush), Expected("ok")) << release_;
  EXPECT_EQ(Result(BackingFstat(held).status()),
            has_shutdown_ && fs_ == Fs::kXfs ? "EIO" : "ok")
      << release_;
}

// What a mount after the stop finds of a file written before it that nothing
// synced. The default freezes first, which syncs: all of it. LOGFLUSH commits
// the log alone, which has the name but not the size: that is logged when the
// writeback allocates the blocks (ext4) or has written them (xfs), and none
// ran. btrfs treats it as the default. NOLOGFLUSH writes nothing. (The ioctls
// as in the header, Linux v7.3-rc7.)
TEST_F(StoppedFilesystemFactsTest, TheFlagSaysWhatIsWrittenBeforeTheStop) {
  ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
  // As a quiet guest does at boot: else 6.12 writes the first page at once.
  ASSERT_THAT(ReserveDiskWriteback(), IsOk());
  constexpr size_t kSize = 4096;
  std::vector<std::string> found;
  for (uint32_t flag :
       {kShutdownDefault, kShutdownLogflush, kShutdownNologflush}) {
    ASSERT_THAT(MountAgain(), IsOk());
    std::string path = absl::StrCat(mount_point_, "/unsynced", flag);
    ASSERT_THAT(WriteFile(path, std::string(kSize, 'x')), IsOk());
    ASSERT_EQ(Stop(flag), Expected("ok")) << release_;
    ASSERT_THAT(MountAgain(), IsOk());
    absl::StatusOr<struct stat> after = BackingFstatat(DirFd::kCwd, path);
    found.push_back(after.ok() ? absl::StrCat("size ", after->st_size)
                               : Result(after.status()));
  }
  std::vector<std::string> want = {"size 4096", "size 0", "ENOENT"};
  if (fs_ == Fs::kBtrfs) want[1] = "size 4096";
  // Nothing stopped, so the unmount wrote it.
  if (!has_shutdown_) want[2] = "size 4096";
  EXPECT_EQ(found, want) << release_;
}

// btrfs only: ext4's and xfs's are kernel_facts_test.cc's (the header).
TEST_F(StoppedFilesystemFactsTest, AStoppedBtrfsFailsSyncfsNotTheRootsFsync) {
  if (fs_ != Fs::kBtrfs) GTEST_SKIP() << "pinned for btrfs only";
  ASSERT_EQ(Result(BackingSyncfs(root_)), "ok");
  ASSERT_EQ(Stop(kShutdownNologflush), Expected("ok")) << release_;
  if (!has_shutdown_) return;
  EXPECT_EQ(Result(BackingSyncfs(root_)), "EROFS");
  EXPECT_EQ(Result(BackingFsync(root_)), "ok");
}

}  // namespace
}  // namespace dcfs
