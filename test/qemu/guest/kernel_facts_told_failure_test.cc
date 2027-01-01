// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What an ext4 says of a failed write that somebody was told of before: a
// syncfs says no more of it, and the kernel goes on showing what the disk has
// not. A cache that is made then must know (row F3151). Asked after a syncfs:
// - an open of a file with no name (O_TMPFILE), which starts a journal handle
//   and takes write access to a block, and so finds an aborted journal
//   (Ext4AbortFactsTest has that one) or a failed write to any block's final
//   place (fs/jbd2/transaction.c:jbd2_journal_get_write_access);
// - errors_count in sysfs, which also counts what errors=continue passes over.
//   A journalled ext4 raises it in a work item, which a remount that changes
//   nothing waits for (fs/ext4/super.c:__ext4_remount). Such a remount would
//   make a read-only superblock writable. The file, held open over it, keeps it
//   from that: to open one fails on a read-only superblock, an admin's remount
//   to read-only fails while it is open, and after a forced one (sysrq-u)
//   __ext4_remount refuses, as the file is an orphan.
// Citations are Linux v6.12, v6.18 and v7.3-rc7.
// No proof, and none tried: it is the kernel's answer.

#include <fcntl.h>
#include <linux/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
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
using ::testing::StartsWith;

// A remount of the superblock mounted at `path` that sets `flag`, or nothing.
absl::Status RemountAt(const std::string &path, std::string_view flag) {
  ASSIGN_OR_RETURN(FileDescriptor context,
                   syscalls::fspick(DirFd::kCwd, path, 0));
  if (!flag.empty()) {
    RETURN_IF_ERROR(syscalls::fsconfig(context, FSCONFIG_SET_FLAG, flag));
  }
  return syscalls::fsconfig(context, FSCONFIG_CMD_RECONFIGURE);
}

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

  // The file with no name.
  absl::StatusOr<FileDescriptor> Hold() const {
    return BackingOpenat(DirFd::kCwd, mount_point_, O_TMPFILE | O_RDWR,
                         S_IRUSR | S_IWUSR);
  }

  // What the open of one says.
  std::string Ask() const { return Result(Hold().status()); }

  absl::StatusOr<std::string> DeviceName() const {
    ASSIGN_OR_RETURN(struct stat st, syscalls::stat(mount_point_));
    ASSIGN_OR_RETURN(
        std::string device,
        syscalls::readlink(absl::StrCat("/sys/dev/block/", major(st.st_dev),
                                        ":", minor(st.st_dev))));
    return device.substr(device.rfind('/') + 1);
  }

  // A file of the filesystem's directory in sysfs.
  absl::StatusOr<std::string> InSysfs(std::string_view name) const {
    ASSIGN_OR_RETURN(std::string device, DeviceName());
    return absl::StrCat("/sys/fs/ext4/", device, "/", name);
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
  explicit Ext4ToldFailureTest(std::string disk)
      : ToldFailureTest(std::move(disk)) {}

  // A remount of the superblock that sets `flag`, or nothing.
  absl::Status Remount(std::string_view flag = "") const {
    return RemountAt(mount_point_, flag);
  }

  // The superblock's state: "ro" or "rw", and then each option.
  absl::StatusOr<std::string> Options() const {
    ASSIGN_OR_RETURN(std::string device, DeviceName());
    return ReadFileToString(absl::StrCat("/proc/fs/ext4/", device, "/options"));
  }
};

// The two places that ext4 keeps its orphans in: a file (sdb), or a list that
// starts in the superblock (sdc).
class Ext4HeldRemountTest : public Ext4ToldFailureTest,
                            public testing::WithParamInterface<
                                bedrock::NamedInput<std::string_view>> {
 protected:
  Ext4HeldRemountTest() : Ext4ToldFailureTest(std::string(GetParam().input)) {}
};

// Remounts every filesystem on a disk read-only as sysrq-u does, and waits for
// the end of it.
absl::Status ForceReadOnly() {
  ASSIGN_OR_RETURN(FileDescriptor log,
                   BackingOpenat(DirFd::kCwd, "/dev/kmsg", O_RDONLY));
  RETURN_IF_ERROR(BackingLseek(log, 0, SEEK_END).status());
  RETURN_IF_ERROR(WriteStringToFile("/proc/sysrq-trigger", "u"));
  constexpr size_t kMaxRecord = 8192;  // more than PRINTK_MESSAGE_MAX
  std::string record(kMaxRecord, '\0');
  while (true) {
    ASSIGN_OR_RETURN(size_t size,
                     BackingRead(log, record.data(), record.size()));
    if (absl::StrContains(std::string_view(record).substr(0, size),
                          "Emergency Remount complete")) {
      return absl::OkStatus();
    }
  }
}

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
      EXPECT_EQ(Ask(), "ok");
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
    ASSERT_THAT(Remount(), IsOk());
    ASSERT_THAT(ErrorsCount(), IsOkAndHolds(before + i));
  }
  ASSERT_THAT(Unmount(), IsOk());
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(Ext4HeldRemountTest, ARemountUnderAHeldFileLeavesItAsItWas) {
  for (std::string_view options :
       {"errors=continue",
        "errors=continue,commit=17,nodelalloc,noauto_da_alloc,resuid=7,"
        "max_batch_time=9,stripe=8,discard,noinit_itable",
        "errors=continue,data=writeback,lazytime,nobarrier,inode_"
        "readahead_blks=8",
        "errors=continue,data=journal,nombcache,journal_ioprio=5"}) {
    SCOPED_TRACE(options);
    ASSERT_THAT(Mount("ext4", options), IsOk());
    {
      ASSERT_OK_AND_ASSIGN(FileDescriptor held, Hold());
      ASSERT_OK_AND_ASSIGN(std::string before, Options());
      EXPECT_THAT(before, StartsWith("rw\n"));
      EXPECT_THAT(Remount(), IsOk());
      EXPECT_THAT(Options(), IsOkAndHolds(before));
      EXPECT_EQ(Result(Remount("ro")), "EBUSY");
      EXPECT_THAT(Options(), IsOkAndHolds(before));
    }
    ASSERT_THAT(Unmount(), IsOk());
  }
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(Ext4HeldRemountTest, NoRemountMakesItWritableAgain) {
  ASSERT_THAT(Mount("ext4", "errors=continue"), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor held, Hold());
    ASSERT_THAT(ForceReadOnly(), IsOk());
    EXPECT_THAT(Options(), IsOkAndHolds(StartsWith("ro\n")));
    EXPECT_EQ(Result(Remount()), "EINVAL");
    EXPECT_THAT(Options(), IsOkAndHolds(StartsWith("ro\n")));
    EXPECT_EQ(Ask(), "EROFS");
    // Without this the end of the held file is a change of a read-only
    // filesystem, of which the kernel warns (ext4_journal_check_start).
    ASSERT_OK_AND_ASSIGN(FileDescriptor root, Root());
    uint32_t flag = kShutdownNologflush;
    ASSERT_THAT(BackingIoctl<kFsIocShutdown>(root, &flag), IsOk());
  }
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(RemountAt(TestTmp(), "rw"), IsOk());
}

// An aborted journal: the remount changes nothing of it.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(Ext4HeldRemountTest, ARemountRevivesNoAbortedJournal) {
  ASSERT_THAT(Mount("ext4", "errors=continue,commit=2147483"), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor held, Hold());
    ASSERT_OK_AND_ASSIGN(FileDescriptor root, Root());
    ASSERT_THAT(FailWrites(), IsOk());
    EXPECT_EQ(Result(BackingFsync(root)), "EIO");
    ASSERT_THAT(Works(), IsOk());
    EXPECT_EQ(Ask(), "EROFS");
    EXPECT_THAT(Result(Remount()), AnyOf("ok", "EROFS"));
    EXPECT_EQ(Ask(), "EROFS");
  }
  EXPECT_EQ(Ask(), "EROFS");
  ASSERT_THAT(Unmount(), IsOk());
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Orphans, Ext4HeldRemountTest,
    testing::Values(bedrock::NamedInput<std::string_view>{"InAFile", "sdb"},
                    bedrock::NamedInput<std::string_view>{"InAList", "sdc"}),
    bedrock::CaseName());

// Without a journal nothing stops, and the open works all the same: the count
// alone tells (fs/ext4/ext4_jbd2.c:ext4_check_bdev_write_error). A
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
    EXPECT_EQ(Ask(), "ok");
    EXPECT_THAT(ErrorsCount(), IsOkAndHolds(0u));

    ASSERT_THAT(FailWrites(), IsOk());
    ASSERT_THAT(BackingFchmodat(DirFd::kCwd, path, 0640, 0), IsOk());
    EXPECT_EQ(Result(BackingFsync(file)), "EIO");
    ASSERT_THAT(Works(), IsOk());
    EXPECT_THAT(Result(BackingSyncfs(root)), AnyOf("ok", "EIO"));
    EXPECT_EQ(Result(BackingSyncfs(root)), "ok");
    EXPECT_EQ(Ask(), "ok");
    EXPECT_THAT(ErrorsCount(), IsOkAndHolds(Gt(0u)));
  }
  ASSERT_THAT(Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
