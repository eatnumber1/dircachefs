// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a btrfs whose transaction commit failed answers to the calls a sync
// step can use as its signal
// (docs/plan/notes/fsync-without-spinups-2026-12-23.md, K9): the abort sets
// fs_error and read-only before the commit's waiters are released
// (fs/btrfs/transaction.c:cleanup_transaction,
// fs/btrfs/messages.c:__btrfs_handle_fs_error), so statvfs shows ST_RDONLY and
// BTRFS_IOC_START_SYNC fails (start_transaction refuses once BTRFS_FS_ERROR is
// set), while BTRFS_IOC_WAIT_SYNC of a transid at or below the last committed
// one returns 0 at once without looking at the error
// (fs/btrfs/transaction.c:btrfs_wait_for_commit). Citations are Linux v6.18.
//
// vdc is the test's own btrfs, under a device-mapper device (FailingDiskTest),
// mounted with a commit interval that no test outlasts, so that the commit
// that fails is the one the trigger asks for.

#include <fcntl.h>
#include <linux/btrfs.h>
#include <sys/statvfs.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/fsync_facts.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_release.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::AnyOf;
using ::testing::ElementsAre;

// The btrfs superblock's magic "_BHRfS_M", 64 bytes into the superblock,
// which starts 64 KiB in.
constexpr off_t kKibibyte = 1024;
constexpr off_t kBtrfsSuperblockOffset = 64 * kKibibyte;
constexpr off_t kBtrfsMagicOffset = kBtrfsSuperblockOffset + 64;
constexpr std::string_view kBtrfsMagic = "_BHRfS_M";
// chosen: an hour, longer than the test's timeout.
constexpr std::string_view kNoNaturalCommit = "commit=3600";

absl::StatusOr<uint64_t> Generation(const FileDescriptor &fd) {
  btrfs_ioctl_fs_info_args args = {};
  args.flags = BTRFS_FS_INFO_FLAG_GENERATION;
  RETURN_IF_ERROR(BackingIoctl<BTRFS_IOC_FS_INFO>(fd, &args).status());
  return args.generation;
}

absl::Status WaitSync(const FileDescriptor &fd, uint64_t transid) {
  return BackingIoctl<BTRFS_IOC_WAIT_SYNC>(fd, &transid).status();
}

absl::StatusOr<uint64_t> StartSync(const FileDescriptor &fd) {
  uint64_t transid = 0;
  RETURN_IF_ERROR(BackingIoctl<BTRFS_IOC_START_SYNC>(fd, &transid).status());
  return transid;
}

std::string ReadOnlyInStatvfs(const FileDescriptor &fd) {
  absl::StatusOr<struct statvfs> vfs = BackingFstatvfs(fd);
  if (!vfs.ok()) return Result(vfs.status());
  return (vfs->f_flag & ST_RDONLY) != 0 ? "yes" : "no";
}

class BtrfsAbortFactsTest : public FailingDiskTest {
 protected:
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(FailingDiskTest::SetUp());
    ASSERT_OK_AND_ASSIGN(FileDescriptor vdc,
                         BackingOpenat(DirFd::kCwd, "/dev/vdc", O_RDONLY));
    std::string magic(kBtrfsMagic.size(), '\0');
    ASSERT_OK_AND_ASSIGN(size_t n, BackingPread(vdc, magic.data(), magic.size(),
                                                kBtrfsMagicOffset));
    ASSERT_EQ(n, magic.size());
    ASSERT_EQ(magic, kBtrfsMagic);
  }
};

// A change in a transaction of its own, and the commit that fails: `trigger`
// asks for it.
enum class Trigger { kSyncfs, kStartSync, kFsyncOfTheFile };

std::string Name(Trigger trigger) {
  switch (trigger) {
    case Trigger::kSyncfs:
      return "syncfs";
    case Trigger::kStartSync:
      return "START_SYNC";
    case Trigger::kFsyncOfTheFile:
      return "fsync of the file";
  }
  return "unknown";
}

// After the commit failed, whatever asked for it: START_SYNC fails with EROFS
// and statvfs says read-only, WAIT_SYNC of the last committed transid answers
// 0 and of the failed one EINVAL (no transaction has that id any more), and
// an fsync of the idle root answers 0 (btrfs_sync_file returns before it
// starts a transaction, as kernel_facts_shutdown_test.cc found for a shutdown).
// Which later syncfs and file fsync still report it depends on the trigger: a
// syncfs that reported it is followed by a syncfs that answers 0, and an
// fsync of the file that reported it by an fsync of the file that answers 0
// (measured, not traced).
TEST_F(BtrfsAbortFactsTest, StartSyncAndStatvfsSayStoppedWaitSyncDoesNot) {
  std::vector<std::string> found;
  for (Trigger trigger :
       {Trigger::kSyncfs, Trigger::kStartSync, Trigger::kFsyncOfTheFile}) {
    std::string answers;
    ASSERT_THAT(Mount("btrfs", kNoNaturalCommit), IsOk());
    {
      ASSERT_OK_AND_ASSIGN(
          FileDescriptor root,
          BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY | O_DIRECTORY));
      std::string path = absl::StrCat(mount_point_, "/file");
      ASSERT_THAT(WriteFile(path, "x"), IsOk());
      ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                           BackingOpenat(DirFd::kCwd, path, O_RDWR));
      ASSERT_EQ(Result(BackingSyncfs(root)), "ok");
      ASSERT_OK_AND_ASSIGN(uint64_t committed, Generation(root));
      ASSERT_THAT(BackingFchmod(file, 0600), IsOk());
      ASSERT_OK_AND_ASSIGN(uint64_t failing, Generation(root));
      ASSERT_GT(failing, committed);
      ASSERT_THAT(FailWrites(), IsOk());
      switch (trigger) {
        case Trigger::kSyncfs:
          absl::StrAppend(&answers, Name(trigger), ": ",
                          Result(BackingSyncfs(root)));
          break;
        case Trigger::kStartSync: {
          absl::StatusOr<uint64_t> started = StartSync(root);
          absl::StrAppend(&answers, Name(trigger), ": ",
                          Result(started.status()));
          if (started.ok()) {
            absl::StrAppend(&answers, ", WAIT_SYNC of it: ",
                            Result(WaitSync(root, *started)));
          }
          break;
        }
        case Trigger::kFsyncOfTheFile:
          absl::StrAppend(&answers, Name(trigger), ": ",
                          Result(BackingFsync(file)));
          break;
      }
      ASSERT_THAT(Works(), IsOk());
      absl::StrAppend(&answers,
                      "; START_SYNC: ", Result(StartSync(root).status()));
      absl::StrAppend(&answers, "; WAIT_SYNC of an old transid: ",
                      Result(WaitSync(root, committed)));
      absl::StrAppend(&answers, "; WAIT_SYNC of the failed transid: ",
                      Result(WaitSync(root, failing)));
      absl::StrAppend(&answers, "; read-only: ", ReadOnlyInStatvfs(root));
      absl::StrAppend(&answers,
                      "; fsync of the root: ", Result(BackingFsync(root)));
      absl::StrAppend(&answers,
                      "; fsync of the file: ", Result(BackingFsync(file)));
      absl::StrAppend(&answers, "; syncfs: ", Result(BackingSyncfs(root)));
    }
    ASSERT_THAT(Unmount(), IsOk());
    found.push_back(answers);
  }
  // The waiter of the failed commit that START_SYNC began is told an error,
  // EIO or EINVAL: which one differs from run to run on every kernel (5 runs
  // each of 6.12, 6.18 and 7.3), as it is whether the commit's transaction is
  // still listed when the wait looks (fs/btrfs/transaction.c:
  // btrfs_wait_for_commit; measured, not traced).
  constexpr std::string_view kSettled =
      "; START_SYNC: EROFS; WAIT_SYNC of an old transid: ok; WAIT_SYNC of the "
      "failed transid: EINVAL; read-only: yes; fsync of the root: ok; ";
  EXPECT_THAT(found,
              ElementsAre(absl::StrCat("syncfs: EIO", kSettled,
                                       "fsync of the file: EROFS; syncfs: ok"),
                          AnyOf(absl::StrCat("START_SYNC: ok, WAIT_SYNC of it: "
                                             "EIO",
                                             kSettled,
                                             "fsync of the file: EROFS; "
                                             "syncfs: EIO"),
                                absl::StrCat("START_SYNC: ok, WAIT_SYNC of it: "
                                             "EINVAL",
                                             kSettled,
                                             "fsync of the file: EROFS; "
                                             "syncfs: EIO")),
                          absl::StrCat("fsync of the file: EIO", kSettled,
                                       "fsync of the file: ok; syncfs: EIO")));
}

// After FS_IOC_SHUTDOWN (btrfs has it from Linux 7.1: btrfs_force_shutdown,
// fs/btrfs/fs.h, v7.3-rc7; ENOTTY before, and then nothing stops): START_SYNC
// fails with EROFS and syncfs with EROFS, but statvfs does NOT show read-only
// (kernel_facts_shutdown_test has the same for syncfs and the root's fsync).
// An fsync of an idle file and of the root answer 0; an fsync of a file with
// a change in the running transaction fails with EROFS. So after a shutdown the
// read-only flag is no signal of a stopped btrfs, START_SYNC and syncfs are.
TEST_F(BtrfsAbortFactsTest, AShutDownBtrfsIsNotReadOnlyInStatvfs) {
  ASSERT_OK_AND_ASSIGN(bool has_shutdown, KernelIsAtLeast(7, 1));
  std::vector<std::string> found;
  for (bool change : {false, true}) {
    ASSERT_THAT(Mount("btrfs", kNoNaturalCommit), IsOk());
    {
      ASSERT_OK_AND_ASSIGN(
          FileDescriptor root,
          BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY | O_DIRECTORY));
      std::string path =
          absl::StrCat(mount_point_, "/file", change ? "_changed" : "_idle");
      ASSERT_THAT(WriteFile(path, "x"), IsOk());
      ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                           BackingOpenat(DirFd::kCwd, path, O_RDWR));
      ASSERT_EQ(Result(BackingSyncfs(root)), "ok");
      constexpr mode_t kOwnerOnly = 0600;
      if (change) ASSERT_THAT(BackingFchmod(file, kOwnerOnly), IsOk());
      uint32_t flag = kShutdownNologflush;
      std::string answers = absl::StrCat(
          "shutdown: ",
          Result(BackingIoctl<kFsIocShutdown>(root, &flag).status()));
      absl::StrAppend(&answers,
                      "; START_SYNC: ", Result(StartSync(root).status()));
      absl::StrAppend(&answers, "; read-only: ", ReadOnlyInStatvfs(root));
      absl::StrAppend(&answers, "; syncfs: ", Result(BackingSyncfs(root)));
      absl::StrAppend(&answers,
                      "; fsync of the file: ", Result(BackingFsync(file)));
      absl::StrAppend(&answers,
                      "; fsync of the root: ", Result(BackingFsync(root)));
      found.push_back(
          absl::StrCat(change ? "with a change: " : "idle: ", answers));
    }
    ASSERT_THAT(Unmount(), IsOk());
  }
  if (!has_shutdown) {
    constexpr std::string_view kNothingStops =
        "shutdown: ENOTTY; START_SYNC: ok; read-only: no; syncfs: ok; fsync of "
        "the file: ok; fsync of the root: ok";
    EXPECT_THAT(found,
                ElementsAre(absl::StrCat("idle: ", kNothingStops),
                            absl::StrCat("with a change: ", kNothingStops)));
    return;
  }
  EXPECT_THAT(
      found,
      ElementsAre(
          "idle: shutdown: ok; START_SYNC: EROFS; read-only: no; syncfs: "
          "EROFS; fsync of the file: ok; fsync of the root: ok",
          "with a change: shutdown: ok; START_SYNC: EROFS; read-only: no; "
          "syncfs: EROFS; fsync of the file: EROFS; fsync of the root: ok"));
}

// Lets every mounted btrfs hold a page dirty until something asks for it: on
// 6.12 a file system that has written nothing has no share of the writeback
// threshold, and its first dirty page wakes the flusher at once
// (docs/design.md, "Whose cgroup a write is charged to"). The bdi is
// fs/btrfs/sysfs.c:btrfs_sysfs_add_mounted's link (Linux v6.12), and its file
// Documentation/ABI/testing/sysfs-class-bdi's.
absl::Status LetPagesStayDirty() {
  constexpr std::string_view kSysfs = "/sys/fs/btrfs";
  // chosen: percent of the threshold; any share is above one page, and the
  // disks' 40 and this for two file systems stay under the 100 of all.
  constexpr std::string_view kShare = "10";
  ASSIGN_OR_RETURN(std::vector<std::string> entries,
                   ListDirectory(std::string(kSysfs)));
  for (const std::string &entry : entries) {
    if (entry == "features") continue;  // The one that is no file system.
    RETURN_IF_ERROR(
        WriteFile(absl::StrCat(kSysfs, "/", entry, "/bdi/min_ratio"), kShare));
  }
  return absl::OkStatus();
}

// A commit writes no file's data, and a size joins a transaction only after its
// data is written (fs/btrfs/inode.c:btrfs_finish_one_ordered, Linux v7.3-rc7):
// a power loss after START_SYNC and WAIT_SYNC keeps the new file's name but not
// its size, and an fsync of the file keeps that too.
TEST_F(BtrfsAbortFactsTest, ACommitLeavesOutTheSizeOfAFileNotFsynced) {
  ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
  constexpr size_t kSize = 4096;
  std::vector<off_t> sizes;
  for (bool with_fsync : {false, true}) {
    ASSERT_THAT(Mount("btrfs", kNoNaturalCommit), IsOk());
    ASSERT_THAT(LetPagesStayDirty(), IsOk());
    std::string path =
        absl::StrCat(mount_point_, with_fsync ? "/fsynced" : "/committed");
    ASSERT_THAT(WriteFile(path, std::string(kSize, 'x')), IsOk());
    {
      ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                           BackingOpenat(DirFd::kCwd, path, O_RDWR));
      ASSERT_OK_AND_ASSIGN(uint64_t transid, StartSync(file));
      ASSERT_THAT(WaitSync(file, transid), IsOk());
      if (with_fsync) ASSERT_THAT(BackingFsync(file), IsOk());
      ASSERT_THAT(DropWrites(), IsOk());
    }
    ASSERT_THAT(Unmount(), IsOk());
    ASSERT_THAT(Works(), IsOk());
    ASSERT_THAT(Mount("btrfs", kNoNaturalCommit), IsOk());
    ASSERT_OK_AND_ASSIGN(struct stat after, BackingFstatat(DirFd::kCwd, path));
    sizes.push_back(after.st_size);
    ASSERT_THAT(Unmount(), IsOk());
  }
  EXPECT_THAT(sizes, ElementsAre(0, off_t{kSize}));
}

}  // namespace
}  // namespace dcfs
