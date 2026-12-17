// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A backing read error during a cold lookup (formal/MC_probe_fail.cfg: a
// lookup's probe of the backing filesystem may fail, and the lookup then
// records nothing and replies EIO). The backing filesystem sits on a
// device-mapper device (fault_disk.h) that fails every read from a chosen
// point on. The error goes back to the caller; nothing is recorded as present
// or as absent, so when the disk is healthy again the same lookup answers what
// the backing filesystem holds (a recorded "absent" would answer ENOENT for a
// file that exists) and the daemon lives on.
//
// One target per backing filesystem; DCFS_BACKING_FSTYPE (BUILD.bazel) names
// it.

#include <sys/stat.h>

#include <algorithm>
#include <cerrno>
#include <memory>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/fault_disk.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;

// mount(2)'s filesystem type.
constexpr std::string_view kFstype = DCFS_BACKING_FSTYPE;
// A SCSI disk, as in rename_crash_test: the guest keeps the virtio slot of the
// coverage disk. sdb is TEST_TMPDIR, which holds the cache database.
constexpr std::string_view kBackingDisk = "/dev/dcfs-scsi/sdc";
constexpr std::string_view kSrc = "/src";
constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kKnown = "/d1/known";
constexpr std::string_view kKnownContents = "known\n";
// Files on each side of the one the cold lookup needs, in directories made
// before it, so that its inode lies in metadata neither the mount nor the
// listing of the served root reads: btrfs numbers inodes in creation order,
// the mount reads the leaf of the highest
// (fs/btrfs/disk-io.c:btrfs_init_root_free_objectid, Linux v6.12), and before
// Linux v6.16 drop_caches frees no btrfs metadata (3649833a58b6,
// fs/btrfs/extent_io.c:alloc_extent_buffer). chosen: 3000 on each side, the
// shell's 6000 split in two; measured on Alpine's 6.12.117 btrfs only.
constexpr int kPaddingFilesPerSide = 3000;
// On xfs (Linux v6.18) a file's inode goes near its parent's
// (fs/xfs/libxfs/xfs_ialloc.c:xfs_dialloc_ag_inobt), and reading an inode reads
// its whole cluster (fs/xfs/libxfs/xfs_ialloc.c:xfs_imap,
// fs/xfs/libxfs/xfs_inode_buf.c:xfs_imap_to_bp), so reading d1 in the root
// listing could bring in the file's inode: inferred from the source and the
// layout check below, not watched. d1 first gets as many files as a chunk holds
// (fs/xfs/libxfs/xfs_format.h:XFS_INODES_PER_CHUNK), removed again. The gap of
// one chunk is the test's bound on a cluster, at most 32 inodes unless a block
// holds more (fs/xfs/libxfs/xfs_ialloc.c:xfs_ialloc_setup_geometry); the
// guest's geometry is not read, and a block of over 64 inodes would exceed it.
constexpr int kXfsInodesPerChunk = 64;

// The backing filesystem's journal commits when asked, not by its timer, so
// that the disks' write counts do not depend on how long the test ran: ext4
// and btrfs take commit=2147483 seconds (tools/testutil.c,
// cmd_mount_long_commit, has the bounds), ext4 also mounts without its
// background reads of block bitmaps; xfs has no such option.
absl::Status MountBacking(const FaultDisk &disk) {
  Mkdir(kSrc).IgnoreError();  // the guest may have it
  if (kFstype == "xfs") {
    return backing::BackingMount(disk.Path().c_str(), kSrc,
                                 std::string(kFstype).c_str(), 0, nullptr);
  }
  if (kFstype == "ext4") {
    return backing::BackingMount(disk.Path().c_str(), kSrc,
                                 std::string(kFstype).c_str(), 0,
                                 "commit=2147483,no_prefetch_block_bitmaps");
  }
  return backing::BackingMount(disk.Path().c_str(), kSrc,
                               std::string(kFstype).c_str(), 0,
                               "commit=2147483");
}

absl::Status MakePadding(std::string_view dir, int files) {
  for (int i = 0; i < files; ++i) {
    RETURN_IF_ERROR(WriteFile(absl::StrCat(dir, "/", i)));
  }
  return absl::OkStatus();
}

// The errno of a stat of `path`, 0 if it answered.
int StatErrno(std::string_view path) {
  return StatusToErrno(backing::BackingFstatat(DirFd::Cwd(), path, 0).status());
}

class FaultLookupTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(disk_, FaultDisk::Wrap("fbacking", kBackingDisk));
    ASSERT_THAT(MountBacking(*disk_), IsOk());
    backing_mounted_ = true;
    Mkdir(kMnt).IgnoreError();  // the guest has /mnt
  }

  void TearDown() override {
    // Plain unmounts: the disk is removed after them, and a lazy unmount
    // would leave it busy.
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
    mount_.reset();
    if (backing_mounted_) EXPECT_THAT(backing::BackingUmount2(kSrc, 0), IsOk());
  }

  absl_nullable std::unique_ptr<FaultDisk> disk_;
  absl_nullable std::unique_ptr<DcfsMount> mount_;
  bool backing_mounted_ = false;
};

// Makes the layout the cold lookup needs on the mounted backing filesystem
// (the comments at kPaddingFilesPerSide and kXfsInodesPerChunk) and syncs it.
void MakeLayout() {
  std::string backing_known = absl::StrCat(kSrc, kKnown);
  for (std::string_view dir : {"/d1", "/pad", "/pad2"}) {
    ASSERT_THAT(Mkdir(absl::StrCat(kSrc, dir)), IsOk());
  }
  ASSERT_THAT(MakePadding(absl::StrCat(kSrc, "/pad"), kPaddingFilesPerSide),
              IsOk());
  std::string d1_dir = absl::StrCat(kSrc, "/d1");
  ASSERT_THAT(MakePadding(d1_dir, kXfsInodesPerChunk), IsOk());
  ASSERT_THAT(WriteFile(backing_known, kKnownContents), IsOk());
  for (int i = 0; i < kXfsInodesPerChunk; ++i) {
    ASSERT_THAT(
        backing::BackingUnlinkat(DirFd::Cwd(), absl::StrCat(d1_dir, "/", i), 0),
        IsOk());
  }
  ASSERT_THAT(MakePadding(absl::StrCat(kSrc, "/pad2"), kPaddingFilesPerSide),
              IsOk());
  syscalls::sync();
  ASSERT_OK_AND_ASSIGN(struct stat d1,
                       backing::BackingFstatat(DirFd::Cwd(), d1_dir, 0));
  ASSERT_OK_AND_ASSIGN(struct stat known,
                       backing::BackingFstatat(DirFd::Cwd(), backing_known, 0));
  ASSERT_GE(
      std::max(known.st_ino, d1.st_ino) - std::min(known.st_ino, d1.st_ino),
      static_cast<ino_t>(kXfsInodesPerChunk))
      << "the file's inode may share d1's xfs inode chunk";
}

TEST_F(FaultLookupTest, AReadErrorOfAColdLookupGoesBackAndIsNotRecorded) {
  std::string backing_known = absl::StrCat(kSrc, kKnown);
  std::string served_known = absl::StrCat(kMnt, kKnown);
  ASSERT_NO_FATAL_FAILURE(MakeLayout());
  // Mounted afresh, so that the backing filesystem's own caches hold nothing
  // of what the cold lookup below must read from the disk.
  ASSERT_THAT(backing::BackingUmount2(kSrc, 0), IsOk());
  backing_mounted_ = false;
  ASSERT_THAT(MountBacking(*disk_), IsOk());
  backing_mounted_ = true;

  ASSERT_OK_AND_ASSIGN(
      mount_, DcfsMount::Start({.source = std::string(kSrc),
                                .mountpoint = std::string(kMnt),
                                .cache_db = absl::StrCat(TestTmp(), "/dcfs.db"),
                                // No periodic sync point by the clock.
                                .flags = {"sync_interval_sec=1000000"}}));
  ASSERT_THAT(ListDirectory(kMnt), IsOk());

  ASSERT_THAT(DropCachesQuiesced(kSrc), IsOk());
  ASSERT_THAT(disk_->ErrorReads(), IsOk());
  ASSERT_THAT(DropCaches(kSrc), IsOk());
  // The same lookup on the backing filesystem first: the case needs one that
  // meets a failing read. A backing filesystem that answers it from memory
  // would have dcfs, which asks it, answer too, and rightly. A failed read
  // caches no answer, so dcfs's lookup after it meets the failure again.
  EXPECT_EQ(StatErrno(backing_known), EIO)
      << "the backing filesystem's own stat, with every read failing: one "
         "that answered holds what the lookup needs in memory, so no read "
         "fails";
  ASSERT_THAT(DropCaches(kSrc), IsOk());
  EXPECT_EQ(StatErrno(served_known), EIO)
      << "dcfs's stat, with every backing read failing";
  EXPECT_THAT(mount_->Running(), IsOk()) << "the read error killed the daemon";

  ASSERT_THAT(disk_->Heal(), IsOk());
  ASSERT_THAT(DropCaches(kSrc), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat healed,
                       backing::BackingFstatat(DirFd::Cwd(), served_known, 0));
  EXPECT_EQ(healed.st_size, static_cast<off_t>(kKnownContents.size()))
      << "the lookup after the heal: the failed lookup was recorded";
  EXPECT_THAT(ListDirectory(absl::StrCat(kMnt, "/d1")),
              IsOkAndHolds(ElementsAre("known")));
  EXPECT_THAT(mount_->Running(), IsOk()) << "the daemon died after the heal";
}

}  // namespace
}  // namespace dcfs
