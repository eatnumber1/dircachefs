// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the handle of ext4, xfs and btrfs holds, and what each does with a
// handle whose generation is 0 or wrong
// (docs/plan/notes/node-ids-from-backing-2026-12-25.md, fact table 1 to 3;
// Linux v6.12, v6.18 and v7.3-rc7 read alike).
//
// Design step 2 (the codec) builds a handle from (inode number, generation)
// and reads one back, so the layouts must be what it assumes, and the
// generation in the handle must be the one the file reports; without that,
// the node id dcfs derives from a handle (step 3) would name another object
// or a handle it rebuilds would be answered ESTALE for a file that is there.
// Step 4 rebuilds a row from a handle with the generation the backing gives:
// that open_by_handle_at accepts generation 0 on ext4 and btrfs and refuses
// it on xfs decides whether dcfs may ever pass 0 (it may not on xfs).
//
// The layouts (not UAPI: include/linux/exportfs.h:fid_type and the structs
// below are the kernel's own, read at Linux v6.18):
// - ext4: FILEID_INO32_GEN, two 32-bit words: inode number, generation
//   (fs/ext4/super.c:ext4_encode_fh -> generic_encode_ino32_fh);
// - xfs: FILEID_INO32_GEN | XFS_FILEID_TYPE_64FLAG (0x81), 12 bytes: u64
//   inode number, u32 generation, packed (fs/xfs/xfs_export.h:xfs_fid64,
//   fs/xfs/xfs_export.c:xfs_fs_encode_fh) on a default mount; the 8 bytes of
//   FILEID_INO32_GEN (type 1) only with the inode32 mount option, which
//   kernel_facts_xfs_bulkstat_test holds;
// - btrfs: FILEID_BTRFS_WITHOUT_PARENT (0x4d), 20 bytes: u64 objectid, u64
//   root objectid, u32 generation, packed (fs/btrfs/export.h:btrfs_fid,
//   fs/btrfs/export.c:btrfs_encode_fh).
// The ESTALE of a refused handle is do_handle_to_path's (fs/fhandle.c): it
// turns every error of the filesystem's fh_to_dentry but ENOMEM into ESTALE.
// What open_by_handle_at does with the generation word: ext4
// (fs/ext4/super.c:ext4_nfs_get_inode: `generation && inode->i_generation !=
// generation` is ESTALE) and btrfs (fs/btrfs/export.c:btrfs_get_dentry:
// `generation != 0 &&`) accept 0; xfs (fs/xfs/xfs_export.c:xfs_nfs_get_inode:
// `i_generation != generation`) does not.
//
// The generation the file reports is FS_IOC_GETVERSION's (EXT4_IOC_GETVERSION,
// XFS_IOC_GETVERSION and btrfs's FS_IOC_GETVERSION are one number). One test
// binary per filesystem; DCFS_BACKING_FSTYPE (BUILD.bazel) names it.

#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/btrfs_tree.h>
#include <linux/fs.h>
#include <linux/stat.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/exported_handle.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

constexpr char kFstypeName[] = DCFS_BACKING_FSTYPE;
constexpr std::string_view kFstype = kFstypeName;
constexpr bool kAcceptsGenerationZero = kFstype != "xfs";

// include/linux/exportfs.h:fid_type, which is not UAPI.
constexpr int kFileidIno32Gen = 1;
constexpr int kFileidIno64Gen = 0x81;  // xfs: FILEID_INO32_GEN | 64FLAG
constexpr int kFileidBtrfsWithoutParent = 0x4d;
constexpr size_t kInt32Bytes = 4;
constexpr size_t kInt64Bytes = 8;
constexpr size_t kExt4Bytes = 8;
constexpr size_t kXfs64Bytes = 12;
constexpr size_t kBtrfsBytes = 20;
// Where each layout keeps its generation word.
constexpr size_t kExt4GenerationAt = 4;
constexpr size_t kXfs64GenerationAt = 8;
constexpr size_t kBtrfsGenerationAt = 16;
constexpr size_t kBtrfsRootAt = 8;
constexpr uint64_t kFirstSubvolume = 5;  // BTRFS_FS_TREE_OBJECTID

constexpr char kDisk[] = "/dev/vdc";

// The inode number and the generation a handle of the filesystem holds.
struct Decoded {
  uint64_t ino = 0;
  uint64_t generation = 0;
  size_t generation_at = 0;
};

Decoded Decode(const ExportedHandle &handle) {
  if constexpr (kFstype == "ext4") {
    EXPECT_EQ(handle.type(), kFileidIno32Gen);
    EXPECT_EQ(handle.bytes(), kExt4Bytes);
    return {.ino = handle.Field(0, kInt32Bytes),
            .generation = handle.Field(kExt4GenerationAt, kInt32Bytes),
            .generation_at = kExt4GenerationAt};
  } else if constexpr (kFstype == "xfs") {
    EXPECT_EQ(handle.type(), kFileidIno64Gen);
    EXPECT_EQ(handle.bytes(), kXfs64Bytes);
    return {.ino = handle.Field(0, kInt64Bytes),
            .generation = handle.Field(kXfs64GenerationAt, kInt32Bytes),
            .generation_at = kXfs64GenerationAt};
  } else {
    EXPECT_EQ(handle.type(), kFileidBtrfsWithoutParent);
    EXPECT_EQ(handle.bytes(), kBtrfsBytes);
    EXPECT_EQ(handle.Field(kBtrfsRootAt, kInt64Bytes), kFirstSubvolume);
    return {.ino = handle.Field(0, kInt64Bytes),
            .generation = handle.Field(kBtrfsGenerationAt, kInt32Bytes),
            .generation_at = kBtrfsGenerationAt};
  }
}

// One mount point for each test: the name of the running test.
std::string TestName() {
  return testing::UnitTest::GetInstance()->current_test_info()->name();
}

class HandleBytesTest : public testing::Test {
 protected:
  void SetUp() override {
    mount_point_ = absl::StrCat(TestTmp(), "/", TestName());
    ASSERT_THAT(Mkdir(mount_point_), IsOk());
    ASSERT_THAT(BackingMount(kDisk, mount_point_, kFstypeName, 0, ""), IsOk());
    mounted_ = true;
    ASSERT_OK_AND_ASSIGN(mount_, BackingOpenat(DirFd::kCwd, mount_point_,
                                               O_RDONLY | O_DIRECTORY));
  }

  void TearDown() override {
    mount_ = FileDescriptor();
    if (mounted_) EXPECT_THAT(BackingUmount2(mount_point_, 0), IsOk());
  }

  // A file or a directory of the filesystem, made here.
  absl::StatusOr<std::string> Make(std::string_view name, bool directory) {
    std::string path = absl::StrCat(mount_point_, "/", name);
    if (directory) {
      RETURN_IF_ERROR(Mkdir(path));
    } else {
      RETURN_IF_ERROR(WriteFile(path, "x"));
    }
    return path;
  }

  // The generation the object reports itself: FS_IOC_GETVERSION.
  static absl::StatusOr<uint32_t> Version(const std::string &path) {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     BackingOpenat(DirFd::kCwd, path, O_RDONLY));
    uint32_t generation = 0;
    RETURN_IF_ERROR(BackingIoctl<FS_IOC_GETVERSION>(fd, &generation).status());
    return generation;
  }

  static absl::StatusOr<uint64_t> Ino(const std::string &path) {
    ASSIGN_OR_RETURN(struct statx stx,
                     BackingStatx(DirFd::kCwd, path, 0, STATX_INO));
    return stx.stx_ino;
  }

  // The inode number the open object has.
  static absl::StatusOr<uint64_t> InoOf(const FileDescriptor &fd) {
    ASSIGN_OR_RETURN(struct statx stx,
                     BackingStatx(fd, "", AT_EMPTY_PATH, STATX_INO));
    return stx.stx_ino;
  }

  std::string mount_point_;
  FileDescriptor mount_;
  bool mounted_ = false;
};

// What the codec reads from a handle is the number statx reports and the
// generation the file reports itself, for a file and for a directory.
TEST_F(HandleBytesTest, TheHandleHoldsTheInodeNumberAndTheGenerationOfTheFile) {
  for (bool directory : {false, true}) {
    ASSERT_OK_AND_ASSIGN(std::string path,
                         Make(directory ? "a_directory" : "a_file", directory));
    ASSERT_OK_AND_ASSIGN(ExportedHandle handle, ExportedHandle::Of(path));
    Decoded decoded = Decode(handle);
    EXPECT_THAT(Ino(path), ::absl_testing::IsOkAndHolds(decoded.ino)) << path;
    EXPECT_THAT(Version(path), ::absl_testing::IsOkAndHolds(decoded.generation))
        << path;
  }
}

// By its number the root directory of a whole ext4 filesystem (fs/ext4/ext4.h:
// EXT4_ROOT_INO, which is not UAPI) or btrfs subvolume is known. (xfs says its
// own: HandleIdentityTest.XfsSaysWhichInodeItsRootIs.)
TEST_F(HandleBytesTest, TheRootDirectoryHasItsFilesystemsNumber) {
  constexpr uint64_t kExt4RootIno = 2;
  ASSERT_OK_AND_ASSIGN(uint64_t root, Ino(mount_point_));
  if constexpr (kFstype == "ext4") {
    EXPECT_EQ(root, kExt4RootIno);
  } else if constexpr (kFstype == "btrfs") {
    EXPECT_EQ(root, BTRFS_FIRST_FREE_OBJECTID);
  }
}

// The handle as it is opens the object; a generation of 0 opens it on ext4 and
// btrfs and is ESTALE on xfs; a wrong one is ESTALE on all three.
TEST_F(HandleBytesTest, GenerationZeroOpensOnlyWhereTheFilesystemAllowsIt) {
  for (bool directory : {false, true}) {
    ASSERT_OK_AND_ASSIGN(std::string path,
                         Make(directory ? "dir_zero" : "file_zero", directory));
    ASSERT_OK_AND_ASSIGN(ExportedHandle handle, ExportedHandle::Of(path));
    Decoded decoded = Decode(handle);
    ASSERT_OK_AND_ASSIGN(uint64_t ino, Ino(path));
    {
      ASSERT_OK_AND_ASSIGN(FileDescriptor same,
                           BackingOpenByHandleAt(mount_, handle.get()));
      EXPECT_THAT(InoOf(same), ::absl_testing::IsOkAndHolds(ino));
    }
    ExportedHandle zero = handle;
    zero.SetField(decoded.generation_at, kInt32Bytes, 0);
    absl::StatusOr<FileDescriptor> opened =
        BackingOpenByHandleAt(mount_, zero.get());
    if (kAcceptsGenerationZero) {
      ASSERT_THAT(opened, IsOk()) << path;
      EXPECT_THAT(InoOf(*opened), ::absl_testing::IsOkAndHolds(ino));
    } else {
      EXPECT_EQ(StatusToErrno(opened.status()), ESTALE) << path;
    }
  }
}

TEST_F(HandleBytesTest, AWrongGenerationIsStale) {
  for (bool directory : {false, true}) {
    ASSERT_OK_AND_ASSIGN(
        std::string path,
        Make(directory ? "dir_wrong" : "file_wrong", directory));
    ASSERT_OK_AND_ASSIGN(ExportedHandle handle, ExportedHandle::Of(path));
    Decoded decoded = Decode(handle);
    ExportedHandle wrong = handle;
    wrong.SetField(decoded.generation_at, kInt32Bytes, decoded.generation + 1);
    EXPECT_EQ(
        StatusToErrno(BackingOpenByHandleAt(mount_, wrong.get()).status()),
        ESTALE)
        << path;
  }
}

// A directory outside a mount of a directory inside the filesystem (as dcfs's
// clone of such a SOURCE is) opens by handle on that mount, and its ".." is
// ENOENT, at the first step and at any depth, the filesystem's own root
// included: fs/namei.c:follow_dotdot refuses a parent that path_connected does
// not find below the mount's root. Of a directory below it, ".." is the parent.
// So one open of ".." tells on which side of SOURCE a directory is. A file
// outside opens too, and has no such answer. All of it holds with the dentries
// dropped, when the handle's own decoding connects the directory again.
TEST_F(HandleBytesTest, ADirectoryOutsideABindMountHasNoParentOnIt) {
  for (std::string_view name : {"source", "source/in", "out", "out/deep"}) {
    ASSERT_THAT(Make(name, /*directory=*/true), IsOk());
  }
  ASSERT_THAT(Make("out/file", /*directory=*/false), IsOk());
  auto handle_of = [&](std::string_view name) {
    return ExportedHandle::Of(absl::StrCat(mount_point_, "/", name));
  };
  ASSERT_OK_AND_ASSIGN(ExportedHandle in, handle_of("source/in"));
  ASSERT_OK_AND_ASSIGN(ExportedHandle out_file, handle_of("out/file"));
  ASSERT_OK_AND_ASSIGN(uint64_t source_ino,
                       Ino(absl::StrCat(mount_point_, "/source")));

  std::string bound = absl::StrCat(mount_point_, "_bound");
  ASSERT_THAT(Mkdir(bound), IsOk());
  ASSERT_THAT(BackingMount(absl::StrCat(mount_point_, "/source").c_str(), bound,
                           nullptr, MS_BIND, nullptr),
              IsOk());
  absl::Cleanup unbind = [&] { EXPECT_THAT(BackingUmount2(bound, 0), IsOk()); };
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor mount,
      BackingOpenat(DirFd::kCwd, bound, O_RDONLY | O_DIRECTORY));

  for (bool cold : {false, true}) {
    SCOPED_TRACE(cold ? "dentries dropped" : "dentries cached");
    auto open =
        [&](const ExportedHandle &handle) -> absl::StatusOr<FileDescriptor> {
      if (cold) RETURN_IF_ERROR(DropCaches(mount_point_));
      return BackingOpenByHandleAt(mount, handle.get(), O_PATH);
    };
    {
      ASSERT_OK_AND_ASSIGN(FileDescriptor opened, open(in));
      ASSERT_OK_AND_ASSIGN(FileDescriptor parent,
                           BackingOpenat(opened, "..", O_PATH | O_DIRECTORY));
      EXPECT_THAT(InoOf(parent), ::absl_testing::IsOkAndHolds(source_ino));
    }
    for (std::string_view name : {"out", "out/deep", "."}) {
      SCOPED_TRACE(name);
      ASSERT_OK_AND_ASSIGN(ExportedHandle handle, handle_of(name));
      ASSERT_OK_AND_ASSIGN(FileDescriptor opened, open(handle));
      EXPECT_EQ(StatusToErrno(
                    BackingOpenat(opened, "..", O_PATH | O_DIRECTORY).status()),
                ENOENT);
    }
    EXPECT_THAT(open(out_file), IsOk());
  }
}

}  // namespace
}  // namespace dcfs
