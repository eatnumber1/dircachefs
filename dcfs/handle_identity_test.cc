// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// On handles that the kernel gives, of each filesystem and each type of file.
#include "dcfs/handle_identity.h"

#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cerrno>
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
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/file_handle.h"
#include "dcfs/xfs_generation.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

constexpr mode_t kDirMode = 0700;
constexpr mode_t kFileMode = 0600;

// A disk by its LUN: the kernel's own names differ from boot to boot.
struct Disk {
  HandleFormat format = HandleFormat::kExt4;
  std::string device;
  std::string fstype;
};

class HandleIdentityTest : public testing::TestWithParam<Disk> {
 protected:
  void SetUp() override {
    mount_point_ = absl::StrCat(testing::TempDir(), "/", GetParam().fstype);
    ASSERT_THAT(BackingMkdirat(DirFd::kCwd, mount_point_, kDirMode), IsOk());
    ASSERT_THAT(BackingMount(GetParam().device.c_str(), mount_point_,
                             GetParam().fstype.c_str(), 0, ""),
                IsOk());
    mounted_ = true;
    ASSERT_OK_AND_ASSIGN(root_, BackingOpenat(DirFd::kCwd, mount_point_,
                                              O_RDONLY | O_DIRECTORY));
    ASSERT_THAT(BackingMkdirat(root_, "directory", kDirMode), IsOk());
    ASSERT_THAT(BackingSymlinkat("nowhere", root_, "symlink"), IsOk());
    ASSERT_THAT(BackingMknodat(root_, "fifo", S_IFIFO | kFileMode, 0), IsOk());
    ASSERT_THAT(
        BackingOpenat(root_, "file", O_CREAT | O_RDWR, kFileMode).status(),
        IsOk());
  }
  void TearDown() override {
    if (!mounted_) return;
    for (std::string_view name : {"symlink", "fifo", "file"}) {
      EXPECT_THAT(BackingUnlinkat(root_, name, 0), IsOk());
    }
    EXPECT_THAT(BackingUnlinkat(root_, "directory", AT_REMOVEDIR), IsOk());
    root_ = FileDescriptor();
    EXPECT_THAT(BackingUmount2(mount_point_, 0), IsOk());
    EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, mount_point_, AT_REMOVEDIR),
                IsOk());
  }

  static absl::StatusOr<uint64_t> InoOf(const FileDescriptor &fd) {
    ASSIGN_OR_RETURN(struct statx stx,
                     BackingStatx(fd, "", AT_EMPTY_PATH, STATX_INO));
    return stx.stx_ino;
  }

  std::string mount_point_;
  FileDescriptor root_;
  bool mounted_ = false;
};

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(EachFilesystem, HandleIdentityTest,
                         testing::Values(Disk{.format = HandleFormat::kExt4,
                                              .device = "/dev/dcfs-scsi/sda",
                                              .fstype = "ext4"},
                                         Disk{.format = HandleFormat::kXfs,
                                              .device = "/dev/dcfs-scsi/sdb",
                                              .fstype = "xfs"},
                                         Disk{.format = HandleFormat::kBtrfs,
                                              .device = "/dev/dcfs-scsi/sdc",
                                              .fstype = "btrfs"}),
                         [](const testing::TestParamInfo<Disk> &param) {
                           return param.param.fstype;
                         });

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(HandleIdentityTest, AHandleIsReadAndMadeAgainForEveryTypeOfFile) {
  HandleIdentity before;
  for (std::string_view name : {"file", "directory", "symlink", "fifo"}) {
    SCOPED_TRACE(name);
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         BackingOpenat(root_, name, O_PATH | O_NOFOLLOW));
    ASSERT_OK_AND_ASSIGN(FileHandle handle, FileHandle::FromFd(fd));
    ASSERT_OK_AND_ASSIGN(HandleIdentity identity,
                         ReadHandle(GetParam().format, handle));
    EXPECT_THAT(InoOf(fd), IsOkAndHolds(identity.ino));
    EXPECT_THAT(MakeHandle(GetParam().format, identity), IsOkAndHolds(handle));
    EXPECT_NE(identity, before) << "two objects of one identity";
    before = identity;
  }
}

// By the inode number alone, as it is all that a node id has: with the
// generation that bulkstat gives on xfs, and with none on the others.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(HandleIdentityTest, AnObjectIsOpenedByItsInodeNumber) {
  for (std::string_view name : {"file", "directory", "symlink", "fifo"}) {
    SCOPED_TRACE(name);
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         BackingOpenat(root_, name, O_PATH | O_NOFOLLOW));
    ASSERT_OK_AND_ASSIGN(FileHandle handle, FileHandle::FromFd(fd));
    ASSERT_OK_AND_ASSIGN(HandleIdentity identity,
                         ReadHandle(GetParam().format, handle));
    HandleIdentity by_number = identity;
    by_number.generation = 0;
    if (GetParam().format == HandleFormat::kXfs) {
      ASSERT_OK_AND_ASSIGN(by_number.generation,
                           XfsGeneration(root_, identity.ino));
    }
    ASSERT_OK_AND_ASSIGN(FileHandle made,
                         MakeHandle(GetParam().format, by_number));
    EXPECT_THAT(ReadHandle(GetParam().format, made), IsOkAndHolds(by_number));
    ASSERT_OK_AND_ASSIGN(FileDescriptor opened,
                         made.OpenOn(root_, O_PATH | O_NOFOLLOW));
    EXPECT_THAT(FileHandle::FromFd(opened), IsOkAndHolds(handle));
  }
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(HandleIdentityTest, XfsSaysWhichInodeItsRootIs) {
  if (GetParam().format != HandleFormat::kXfs) return;
  ASSERT_OK_AND_ASSIGN(uint64_t root, InoOf(root_));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor below,
      BackingOpenat(root_, "directory", O_RDONLY | O_DIRECTORY));
  EXPECT_THAT(XfsRootInode(below), IsOkAndHolds(root));
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(HandleIdentityTest, XfsHasNoGenerationOfANumberThatNoObjectHas) {
  if (GetParam().format != HandleFormat::kXfs) return;
  // More than any xfs has blocks for
  // (fs/xfs/libxfs/xfs_types.c:xfs_verify_ino).
  constexpr uint64_t kNoInode = uint64_t{1} << 62;
  EXPECT_EQ(StatusToErrno(XfsGeneration(root_, kNoInode).status()), EINVAL);
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(HandleIdentityTest, AHandleLaidOutOtherwiseIsRefused) {
  ASSERT_OK_AND_ASSIGN(FileHandle handle, FileHandle::FromFd(root_));
  FileHandle other_type = handle;
  ++other_type.handle_type;
  EXPECT_THAT(ReadHandle(GetParam().format, other_type),
              StatusIs(absl::StatusCode::kInvalidArgument));
  FileHandle longer = handle;
  longer.bytes.push_back(0);
  EXPECT_THAT(ReadHandle(GetParam().format, longer),
              StatusIs(absl::StatusCode::kInvalidArgument));
  FileHandle shorter = handle;
  shorter.bytes.pop_back();
  EXPECT_THAT(ReadHandle(GetParam().format, shorter),
              StatusIs(absl::StatusCode::kInvalidArgument));
  HandleFormat other = GetParam().format == HandleFormat::kBtrfs
                           ? HandleFormat::kExt4
                           : HandleFormat::kBtrfs;
  EXPECT_THAT(ReadHandle(other, handle),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(HandleIdentityValueTest, EachPartTellsTwoObjectsApart) {
  constexpr HandleIdentity kIdentity = {
      .ino = 131, .generation = 7, .tree_id = 5};
  EXPECT_NE(kIdentity,
            (HandleIdentity{.ino = 132, .generation = 7, .tree_id = 5}));
  EXPECT_NE(kIdentity,
            (HandleIdentity{.ino = 131, .generation = 8, .tree_id = 5}));
  EXPECT_NE(kIdentity,
            (HandleIdentity{.ino = 131, .generation = 7, .tree_id = 6}));
}

// An xfs mount with inode32 gives out ext4's layout
// (kernel_facts_xfs_bulkstat_test, AnInode32MountHasTheShortHandle).
TEST(HandleIdentityValueTest, XfsHasTheShortLayoutToo) {
  constexpr HandleIdentity kIdentity = {.ino = 131, .generation = 7};
  ASSERT_OK_AND_ASSIGN(FileHandle handle,
                       MakeHandle(HandleFormat::kExt4, kIdentity));
  EXPECT_THAT(ReadHandle(HandleFormat::kXfs, handle), IsOkAndHolds(kIdentity));
}

TEST(HandleIdentityValueTest, Ext4DoesNotHaveXfsLongLayout) {
  ASSERT_OK_AND_ASSIGN(
      FileHandle handle,
      MakeHandle(HandleFormat::kXfs, {.ino = 131, .generation = 7}));
  EXPECT_THAT(ReadHandle(HandleFormat::kExt4, handle),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(HandleIdentityValueTest, Ext4HasNoInodeNumberOfMoreThan32Bits) {
  constexpr uint64_t kTooLarge = uint64_t{1} << 32;
  EXPECT_EQ(StatusToErrno(
                MakeHandle(HandleFormat::kExt4, {.ino = kTooLarge}).status()),
            ESTALE);
  EXPECT_THAT(MakeHandle(HandleFormat::kExt4, {.ino = kTooLarge - 1}), IsOk());
}

}  // namespace
}  // namespace dcfs
