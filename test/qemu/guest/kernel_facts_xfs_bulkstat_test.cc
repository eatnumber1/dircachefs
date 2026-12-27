// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What xfs's XFS_IOC_FSBULKSTAT_SINGLE answers for one inode number, which is
// how dcfs will learn the generation of an xfs inode it holds only by number
// (docs/plan/notes/node-ids-from-backing-2026-12-25.md,
// fact 4 to 4d; Linux v6.12, v6.18 and v7.3-rc7:
// fs/xfs/xfs_ioctl.c:xfs_ioc_fsbulkstat, fs/xfs/xfs_itable.c:xfs_bulkstat_one,
// xfs_bulkstat_one_int).
//
// Design step 2 (the codec) builds a handle from a node id's inode number and
// the backing's generation, and step 4 rebuilds the row of a node id the
// kernel asks for after dcfs lost it. On xfs the generation must be the exact
// one (the handle's generation is compared, fs/xfs/xfs_export.c:
// xfs_nfs_get_inode), and bulkstat is the only call that gives it for a number.
// What each odd inode answers decides the rebuilt row:
// - a live file: its generation, equal to the handle's;
// - a file unlinked but still open: the call succeeds with nlink 0 and the
//   same generation (no nlink test on the path; xfs_iget finds the inode, its
//   mode is not 0), so the rebuild of a held removed file works;
// - a freed inode (after the mount is unmounted and mounted again, which
//   finishes the removal: xfs frees an inode in a background worker that
//   syncfs does not wait for, and until then bulkstat says ENOENT because
//   the inode is waiting to be inactivated): an error, never another
//   inode's answer (SINGLE does not
//   move on to the next inode as FSBULKSTAT does): without that, a stale
//   node id would be rebuilt as another object;
// - a caller without CAP_SYS_ADMIN: EPERM (dcfs is root, a daemon without the
//   capability must refuse to start);
// - a mount idmapped: EINVAL ("bulkstat not supported inside of idmapped
//   mounts"): a SOURCE on one has no way to the generation, and dcfs must
//   say so rather than guess.
// The structs and the number are xfs's own (<xfs/xfs_fs.h> of xfslibs-dev).

#include <asm-generic/int-ll64.h>
#include <fcntl.h>
#include <linux/mount.h>
#include <linux/stat.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)
#include <sys/stat.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/exported_handle.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/xfs_bulkstat_header.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

constexpr char kDisk[] = "/dev/vdc";
constexpr uid_t kRootOutside = 1000;
constexpr uid_t kNobody = 65534;
// The generation word of an xfs handle of 12 bytes (u64 inode, u32
// generation) and of 8 (u32 inode, u32 generation).
constexpr size_t kGenerationAt64 = 8;
constexpr size_t kGenerationAt32 = 4;
constexpr size_t kWord = 4;
constexpr int kFileidIno32Gen = 1;
constexpr size_t kShortHandleBytes = 8;
constexpr int kFileidXfs64 = 0x81;
constexpr size_t kLongHandleBytes = 12;

struct Bulkstat {
  uint64_t ino = 0;
  uint32_t generation = 0;
  uint32_t nlink = 0;
};

// What XFS_IOC_FSBULKSTAT_SINGLE answers for `ino`, asked through `fd` (any
// object of the filesystem): its record, or the errno.
absl::StatusOr<Bulkstat> BulkstatOf(const FileDescriptor &fd, uint64_t ino) {
  struct xfs_bstat record = {};
  __u64 last = ino;
  __s32 count = 0;
  // Zeroed whole and then filled: naming the members here would leave the
  // hole after icount unwritten, which MemorySanitizer reports.
  struct xfs_fsop_bulkreq request = xfs_fsop_bulkreq();
  request.lastip = &last;
  request.icount = 1;
  request.ubuffer = &record;
  request.ocount = &count;
  RETURN_IF_ERROR(
      BackingIoctl(fd, XFS_IOC_FSBULKSTAT_SINGLE, &request).status());
  return Bulkstat{.ino = record.bs_ino,
                  .generation = record.bs_gen,
                  .nlink = record.bs_nlink};
}

// One mount point for each test: the name of the running test.
std::string TestName() {
  return testing::UnitTest::GetInstance()->current_test_info()->name();
}

class XfsBulkstatTest : public testing::Test {
 protected:
  void SetUp() override {
    mount_point_ = absl::StrCat(TestTmp(), "/", TestName());
    ASSERT_THAT(Mkdir(mount_point_), IsOk());
    ASSERT_THAT(BackingMount(kDisk, mount_point_, "xfs", 0, ""), IsOk());
    mounted_ = true;
    ASSERT_OK_AND_ASSIGN(root_, BackingOpenat(DirFd::kCwd, mount_point_,
                                              O_RDONLY | O_DIRECTORY));
  }

  void TearDown() override {
    root_ = FileDescriptor();
    if (mounted_) EXPECT_THAT(BackingUmount2(mount_point_, 0), IsOk());
  }

  std::string In(std::string_view name) const {
    return absl::StrCat(mount_point_, "/", name);
  }

  // The generation in the handle of `path`, and its inode number.
  struct Named {
    uint64_t ino = 0;
    uint32_t generation = 0;
  };
  static absl::StatusOr<Named> HandleOf(const std::string &path) {
    ASSIGN_OR_RETURN(ExportedHandle handle, ExportedHandle::Of(path));
    ASSIGN_OR_RETURN(struct statx stx,
                     BackingStatx(DirFd::kCwd, path, 0, STATX_INO));
    size_t at =
        handle.type() == kFileidIno32Gen ? kGenerationAt32 : kGenerationAt64;
    return Named{.ino = stx.stx_ino,
                 .generation = static_cast<uint32_t>(handle.Field(at, kWord))};
  }

  // Unmounts and mounts again, which finishes the removal of every inode
  // that nothing holds, and opens the root once more.
  void Remount(const std::string &options = "") {
    root_ = FileDescriptor();
    ASSERT_THAT(BackingUmount2(mount_point_, 0), IsOk());
    ASSERT_THAT(BackingMount(kDisk, mount_point_, "xfs", 0, options.c_str()),
                IsOk());
    ASSERT_OK_AND_ASSIGN(root_, BackingOpenat(DirFd::kCwd, mount_point_,
                                              O_RDONLY | O_DIRECTORY));
  }

  std::string mount_point_;
  FileDescriptor root_;
  bool mounted_ = false;
};

TEST_F(XfsBulkstatTest, ALiveFileAnswersTheGenerationOfItsHandle) {
  ASSERT_THAT(WriteFile(In("live"), "x"), IsOk());
  ASSERT_OK_AND_ASSIGN(Named named, HandleOf(In("live")));
  ASSERT_OK_AND_ASSIGN(Bulkstat got, BulkstatOf(root_, named.ino));
  EXPECT_EQ(got.ino, named.ino);
  EXPECT_EQ(got.generation, named.generation);
  EXPECT_EQ(got.nlink, 1u);
}

TEST_F(XfsBulkstatTest,
       AnUnlinkedButOpenFileAnswersNlinkZeroAndTheSameGeneration) {
  ASSERT_THAT(WriteFile(In("held"), "x"), IsOk());
  ASSERT_OK_AND_ASSIGN(Named named, HandleOf(In("held")));
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       BackingOpenat(DirFd::kCwd, In("held"), O_RDONLY));
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, In("held"), 0), IsOk());
  ASSERT_OK_AND_ASSIGN(Bulkstat got, BulkstatOf(root_, named.ino));
  EXPECT_EQ(got.ino, named.ino);
  EXPECT_EQ(got.generation, named.generation);
  EXPECT_EQ(got.nlink, 0u);
}

// The inode is freed once the last descriptor is closed and the removal is
// done, which a remount makes sure of (syncfs does not wait for the
// background inactivation): the inode is then read from the disk, and the
// call fails, with ENOENT (the inode is there with mode 0) or EINVAL (the
// inode is not allocated any more), and does not answer another inode. This is
// the case step 4 meets: a node id of a file that is gone.
TEST_F(XfsBulkstatTest, AFreedInodeIsAnErrorAndNotAnotherInode) {
  ASSERT_THAT(WriteFile(In("freed"), "x"), IsOk());
  ASSERT_OK_AND_ASSIGN(Named named, HandleOf(In("freed")));
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, In("freed"), 0), IsOk());
  Remount();
  absl::StatusOr<Bulkstat> got = BulkstatOf(root_, named.ino);
  ASSERT_FALSE(got.ok()) << "ino " << got->ino;
  int error = StatusToErrno(got.status());
  EXPECT_TRUE(error == ENOENT || error == EINVAL) << error;
}

// The default mount hands out the long handle (type 0x81, 12 bytes, which
// handle_bytes_test holds); the short one (FILEID_INO32_GEN, 8 bytes: u32
// inode number, u32 generation) is made only on a mount with the inode32
// option (fs/xfs/xfs_export.c:xfs_fs_encode_fh, XFS_FEAT_SMALL_INUMS), and
// has the generation bulkstat answers too. The mount opens the long one all the
// same: fs/xfs/xfs_export.c:xfs_fs_fh_to_dentry goes by the handle's own type.
TEST_F(XfsBulkstatTest, AnInode32MountHasTheShortHandle) {
  Remount("inode32");
  ASSERT_THAT(WriteFile(In("short"), "x"), IsOk());
  ASSERT_OK_AND_ASSIGN(ExportedHandle handle, ExportedHandle::Of(In("short")));
  EXPECT_EQ(handle.type(), kFileidIno32Gen);
  EXPECT_EQ(handle.bytes(), kShortHandleBytes);
  ASSERT_OK_AND_ASSIGN(Named named, HandleOf(In("short")));
  EXPECT_EQ(handle.Field(0, kWord), named.ino);
  ASSERT_OK_AND_ASSIGN(Bulkstat got, BulkstatOf(root_, named.ino));
  EXPECT_EQ(got.generation, named.generation);

  ExportedHandle long_one = handle;
  long_one.get().handle_type = kFileidXfs64;
  long_one.get().handle_bytes = kLongHandleBytes;
  long_one.SetField(0, 2 * kWord, named.ino);
  long_one.SetField(2 * kWord, kWord, named.generation);
  ASSERT_OK_AND_ASSIGN(FileDescriptor opened,
                       BackingOpenByHandleAt(root_, long_one.get()));
  ASSERT_OK_AND_ASSIGN(struct stat of_opened, BackingFstat(opened));
  EXPECT_EQ(of_opened.st_ino, named.ino);
}

// Opened by root, called by a process that gave the capability up: the check
// is at the call (capable(CAP_SYS_ADMIN), fs/xfs/xfs_ioctl.c).
TEST_F(XfsBulkstatTest, ACallerWithoutTheCapabilityIsRefused) {
  ASSERT_THAT(WriteFile(In("denied"), "x"), IsOk());
  ASSERT_OK_AND_ASSIGN(Named named, HandleOf(In("denied")));
  Identity nobody = {.uid = kNobody, .gid = kNobody, .groups = {}};
  ASSERT_OK_AND_ASSIGN(std::string errno_seen,
                       InChild(
                           [&]() -> absl::StatusOr<std::string> {
                             return absl::StrCat(StatusToErrno(
                                 BulkstatOf(root_, named.ino).status()));
                           },
                           nobody));
  EXPECT_EQ(errno_seen, absl::StrCat(EPERM));
}

// The same call through an idmapped clone of the mount.
TEST_F(XfsBulkstatTest, AnIdmappedMountRefusesIt) {
  ASSERT_THAT(WriteFile(In("mapped"), "x"), IsOk());
  ASSERT_OK_AND_ASSIGN(Named named, HandleOf(In("mapped")));
  ASSERT_OK_AND_ASSIGN(FileDescriptor userns,
                       UserNamespaceMappingRootTo(kRootOutside));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor clone,
      syscalls::open_tree(DirFd::kCwd, mount_point_, OPEN_TREE_CLONE));
  ASSERT_THAT(IdmapDetachedMount(clone, userns), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor in_clone,
                       BackingOpenat(clone, ".", O_RDONLY | O_DIRECTORY));
  EXPECT_EQ(StatusToErrno(BulkstatOf(in_clone, named.ino).status()), EINVAL);
}

// The way round it: the device mounted once more is the same superblock
// (fs/super.c:get_tree_bdev_flags, Linux v6.18) on a mount with no mapping. A
// detached copy of that mount, which no namespace shows, answers; and once it
// is closed nothing holds the filesystem.
TEST_F(XfsBulkstatTest, AnotherMountOfTheDeviceAnswersBesideAnIdmappedOne) {
  ASSERT_THAT(WriteFile(In("beside"), "x"), IsOk());
  ASSERT_OK_AND_ASSIGN(Named named, HandleOf(In("beside")));
  ASSERT_OK_AND_ASSIGN(FileDescriptor userns,
                       UserNamespaceMappingRootTo(kRootOutside));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor mapped,
      syscalls::open_tree(DirFd::kCwd, mount_point_, OPEN_TREE_CLONE));
  ASSERT_THAT(IdmapDetachedMount(mapped, userns), IsOk());
  // The mapped one alone is left, as an idmapped SOURCE is.
  root_ = FileDescriptor();
  ASSERT_THAT(BackingUmount2(mount_point_, 0), IsOk());
  mounted_ = false;

  ASSERT_THAT(BackingMount(kDisk, mount_point_, "xfs", 0, ""), IsOk());
  mounted_ = true;
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor copy,
      syscalls::open_tree(DirFd::kCwd, mount_point_, OPEN_TREE_CLONE));
  ASSERT_THAT(BackingUmount2(mount_point_, 0), IsOk());
  mounted_ = false;
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor unmapped,
                         BackingOpenat(copy, ".", O_RDONLY | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(Bulkstat got, BulkstatOf(unmapped, named.ino));
    EXPECT_EQ(got.ino, named.ino);
    EXPECT_EQ(got.generation, named.generation);
  }

  // A mounted device is EBUSY to an exclusive open.
  mapped = FileDescriptor();
  EXPECT_EQ(StatusToErrno(
                BackingOpenat(DirFd::kCwd, kDisk, O_RDONLY | O_EXCL).status()),
            EBUSY);
  copy = FileDescriptor();
  EXPECT_THAT(BackingOpenat(DirFd::kCwd, kDisk, O_RDONLY | O_EXCL).status(),
              IsOk());
}

}  // namespace
}  // namespace dcfs
