// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What an ext4 says of a failed write that somebody was told of before: a
// syncfs says no more of it, and the kernel goes on showing what the disk has
// not. A cache that is made then must know (row F3151). Asked after a syncfs:
// - a setxattr with XATTR_REPLACE of a name that is not there, which changes
//   nothing and says ENODATA, but takes write access to the inode's block
//   first (fs/ext4/xattr.c:ext4_xattr_set_handle), and so finds an aborted
//   journal (Ext4AbortFactsTest has that one) or a failed write to a block's
//   final place (fs/jbd2/transaction.c:jbd2_journal_get_write_access);
// - errors_count in sysfs, which also counts what errors=continue passes over.
//   A journalled ext4 raises it in a work item, which a remount waits for
//   (fs/ext4/super.c:__ext4_remount).
// Citations are Linux v6.12, v6.18 and v7.3-rc7.
// No proof, and none tried: it is the kernel's answer.

#include <fcntl.h>
#include <linux/mount.h>
#include <sys/sysmacros.h>
#include <sys/xattr.h>  // IWYU pragma: keep (XATTR_* macros)

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/fsync_facts.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AnyOf;
using ::testing::Gt;

class ToldFailureTest : public FailingDiskTest {
 protected:
  explicit ToldFailureTest(std::string disk)
      : FailingDiskTest(std::move(disk)) {}

  std::string In(std::string_view name) const {
    return absl::StrCat(mount_point_, "/", name);
  }

  absl::StatusOr<FileDescriptor> Root() const {
    return BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY | O_DIRECTORY);
  }

  // The setxattr that changes nothing.
  std::string Ask() const {
    return Result(BackingSetxattr(mount_point_, "trusted.none", BlobOf("v"),
                                  XATTR_REPLACE));
  }

  // A file of the filesystem's directory in sysfs.
  absl::StatusOr<std::string> InSysfs(std::string_view name) const {
    ASSIGN_OR_RETURN(struct stat st, syscalls::stat(mount_point_));
    ASSIGN_OR_RETURN(
        std::string device,
        syscalls::readlink(absl::StrCat("/sys/dev/block/", major(st.st_dev),
                                        ":", minor(st.st_dev))));
    return absl::StrCat("/sys/fs/ext4/", device.substr(device.rfind('/') + 1),
                        "/", name);
  }

  absl::StatusOr<uint32_t> ErrorsCount() const {
    ASSIGN_OR_RETURN(std::string path, InSysfs("errors_count"));
    ASSIGN_OR_RETURN(std::string text, ReadFileToString(path));
    uint32_t count = 0;
    if (!absl::SimpleAtoi(text, &count)) {
      return InternalErrorBuilder() << "not a count: " << text;
    }
    return count;
  }
};

class Ext4ToldFailureTest : public ToldFailureTest {
 protected:
  Ext4ToldFailureTest() : ToldFailureTest("sdb") {}
};

class Ext4NoJournalToldFailureTest : public ToldFailureTest {
 protected:
  Ext4NoJournalToldFailureTest() : ToldFailureTest("sda") {}
};

TEST_F(Ext4ToldFailureTest, AFailedWriteToTheFinalPlaceFailsTheAsking) {
  for (std::string_view errors : {"errors=remount-ro", "errors=continue"}) {
    SCOPED_TRACE(errors);
    // No commit but the syncfs's, no thread that starts a handle.
    ASSERT_THAT(
        Mount("ext4", absl::StrCat("commit=2147483,noinit_itable,", errors)),
        IsOk());
    {
      ASSERT_OK_AND_ASSIGN(FileDescriptor root, Root());
      EXPECT_EQ(Ask(), "ENODATA");
      ASSERT_THAT(Mkdir(In(errors)), IsOk());
      // Commits it all, the asking's transaction too: only the blocks' final
      // places are left to write.
      ASSERT_THAT(BackingFsync(root), IsOk());
      ASSERT_THAT(FailWrites(), IsOk());
      EXPECT_EQ(Result(BackingSyncfs(root)), "EIO");
      ASSERT_THAT(Works(), IsOk());
      EXPECT_EQ(Ask(), "EIO");
      EXPECT_EQ(Ask(), "EROFS") << "stopped by the first";
    }
    ASSERT_THAT(Unmount(), IsOk());
  }
}

// Without the remount the count is read too early in some round of about every
// second run (21 of 40).
TEST_F(Ext4ToldFailureTest, ARemountWaitsForTheCountOfErrors) {
  constexpr uint32_t kRounds = 100;  // chosen
  ASSERT_THAT(Mount("ext4", "errors=continue"), IsOk());
  ASSERT_OK_AND_ASSIGN(uint32_t before, ErrorsCount());
  ASSERT_OK_AND_ASSIGN(std::string trigger, InSysfs("trigger_fs_error"));
  for (uint32_t i = 1; i <= kRounds; ++i) {
    ASSERT_THAT(WriteStringToFile(trigger, "a test"), IsOk());
    {
      ASSERT_OK_AND_ASSIGN(FileDescriptor context,
                           syscalls::fspick(DirFd::kCwd, mount_point_, 0));
      ASSERT_THAT(syscalls::fsconfig(context, FSCONFIG_CMD_RECONFIGURE),
                  IsOk());
    }
    ASSERT_THAT(ErrorsCount(), IsOkAndHolds(before + i));
  }
  ASSERT_THAT(Unmount(), IsOk());
}

// Without a journal nothing stops, and the setxattr says ENODATA all the same:
// the count alone tells (fs/ext4/ext4_jbd2.c:ext4_check_bdev_write_error). A
// file's data is not counted.
TEST_F(Ext4NoJournalToldFailureTest, TheCountTellsOfMetadataAlone) {
  constexpr int kFiles = 40;  // chosen: more inodes than a block of them has
  ASSERT_THAT(Mount("ext4", ""), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor root, Root());
    for (int i = 0; i < kFiles; ++i) {
      ASSERT_THAT(WriteFile(In(absl::StrCat(i)), "x"), IsOk());
    }
    std::string path = In(absl::StrCat(kFiles / 2));
    ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                         BackingOpenat(DirFd::kCwd, path, O_RDWR));
    ASSERT_THAT(BackingSyncfs(root), IsOk());
    ASSERT_OK_AND_ASSIGN(DiskRange block, BlockOf(path));

    ASSERT_THAT(FailRange(block), IsOk());
    ASSERT_THAT(BackingPwrite(file, "y", 1, 0), IsOk());
    EXPECT_EQ(Result(BackingFsync(file)), "EIO");
    ASSERT_THAT(Works(), IsOk());
    EXPECT_THAT(Result(BackingSyncfs(root)), AnyOf("ok", "EIO"));
    EXPECT_EQ(Ask(), "ENODATA");
    EXPECT_THAT(ErrorsCount(), IsOkAndHolds(0u));

    ASSERT_THAT(FailWrites(), IsOk());
    ASSERT_THAT(BackingFchmodat(DirFd::kCwd, path, 0640, 0), IsOk());
    EXPECT_EQ(Result(BackingFsync(file)), "EIO");
    ASSERT_THAT(Works(), IsOk());
    EXPECT_THAT(Result(BackingSyncfs(root)), AnyOf("ok", "EIO"));
    EXPECT_EQ(Result(BackingSyncfs(root)), "ok");
    EXPECT_EQ(Ask(), "ENODATA");
    EXPECT_THAT(ErrorsCount(), IsOkAndHolds(Gt(0u)));
  }
  ASSERT_THAT(Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
