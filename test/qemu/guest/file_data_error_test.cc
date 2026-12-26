// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A file whose data cannot be written
// (docs/plan/notes/sync-timer-design-2026-12-23.md, "A file whose own `fsync`
// failed"): which descriptor is told, by what found the failure
// (mm/filemap.c:filemap_fdatawait_keep_errors, lib/errseq.c:errseq_sample,
// Linux v6.18), and the size after a remount. vdc is under a device-mapper
// device whose writes fail.

#include <fcntl.h>
#include <linux/fs.h>  // SYNC_FILE_RANGE_*

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/fsync_facts.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

constexpr size_t kPage = 4096;
constexpr size_t kHalf = kPage / 2;
// chosen: enough to evict what nothing holds. A pass that meets a dentry or an
// inode used since the last one keeps it (fs/dcache.c:dentry_lru_isolate,
// fs/inode.c:inode_lru_isolate): one pass for each, and one that frees.
constexpr int kEvictingPasses = 3;
constexpr unsigned kWriteAndWait = SYNC_FILE_RANGE_WAIT_BEFORE |
                                   SYNC_FILE_RANGE_WRITE |
                                   SYNC_FILE_RANGE_WAIT_AFTER;

class FileDataErrorFactsTest : public FailingDiskTest {
 protected:
  void FailALateWrite(std::string_view fs, const std::string &path);
};

// What each step answers. A descriptor opened before is told once. Found by
// syncfs the file's error is kept, so one opened after is told too (ext4,
// btrfs); on xfs the allocation's log transaction fails at the syncfs and the
// filesystem shuts down. Found by another descriptor's sync_file_range, one
// opened after hears nothing. The new size is gone after a remount but for
// ext4's range case, which logs the size before the data.
std::vector<std::string> ExpectedSteps(std::string_view fs, bool by_syncfs) {
  if (by_syncfs && fs == "xfs") {
    return {"syncfs: EIO",
            "open after the failure: EIO",
            "fsync of the descriptor opened before: EIO",
            "fsync of it again: EIO",
            "open after someone was told: EIO",
            "size after a remount: 0"};
  }
  if (by_syncfs && fs == "ext4") {
    // Whether the files' fsyncs are told as well varies from run to run on
    // 6.12 (3 of 10 runs told none): the commit the syncfs asks for fails
    // too. Only the opens and the size are asserted.
    return {"syncfs: EIO", "open after the failure: ok",
            "open after someone was told: ok", "size after a remount: 0"};
  }
  if (by_syncfs) {
    return {"syncfs: EIO",
            "open after the failure: ok",
            "fsync of the descriptor opened before: EIO",
            "fsync of it again: ok",
            "open after someone was told: ok",
            "fsync of one opened before anyone was told: EIO",
            "fsync of one opened after someone was told: ok",
            "size after a remount: 0"};
  }
  return {
      "sync_file_range by another descriptor: EIO",
      "open after the failure: ok",
      "fsync of the descriptor opened before: EIO",
      "fsync of it again: ok",
      "open after someone was told: ok",
      "fsync of one opened before anyone was told: ok",
      "fsync of one opened after someone was told: ok",
      fs == "ext4" ? "size after a remount: 4096" : "size after a remount: 0"};
}

testing::Matcher<const std::vector<std::string> &> Expected(std::string_view fs,
                                                            bool by_syncfs) {
  return ::testing::ElementsAreArray(ExpectedSteps(fs, by_syncfs));
}

TEST_F(FileDataErrorFactsTest,
       ADescriptorIsToldOnceAndTheNewSizeIsLostExceptOnExt4) {
  for (bool by_syncfs : {true, false}) {
    ASSERT_OK_AND_ASSIGN(std::string fs, VariantFilesystem());
    std::string path =
        absl::StrCat(mount_point_, by_syncfs ? "/by_syncfs" : "/by_range");
    std::vector<std::string> steps;
    ASSERT_THAT(Mount(fs, MountOptions(fs)), IsOk());
    {
      ASSERT_OK_AND_ASSIGN(
          FileDescriptor root,
          BackingOpenat(DirFd::Cwd(), mount_point_, O_RDONLY | O_DIRECTORY));
      ASSERT_THAT(WriteFile(path, ""), IsOk());
      ASSERT_EQ(Result(BackingSyncfs(root)), "ok");
      ASSERT_OK_AND_ASSIGN(FileDescriptor before,
                           BackingOpenat(DirFd::Cwd(), path, O_WRONLY));
      ASSERT_OK_AND_ASSIGN(FileDescriptor pusher,
                           BackingOpenat(DirFd::Cwd(), path, O_WRONLY));
      std::string data(kPage, 'x');
      // The disk fails first: see data_error_fsync_test.cc.
      ASSERT_THAT(FailWrites(), IsOk());
      ASSERT_THAT(BackingPwrite(before, data.data(), data.size(), 0),
                  absl_testing::IsOkAndHolds(data.size()));
      auto step = [&](std::string_view what, const absl::Status &status) {
        steps.push_back(absl::StrCat(what, ": ", Result(status)));
      };
      if (by_syncfs) {
        step("syncfs", BackingSyncfs(root));
      } else {
        step("sync_file_range by another descriptor",
             BackingSyncFileRange(pusher, 0, 0, kWriteAndWait));
      }
      ASSERT_THAT(Works(), IsOk());
      absl::StatusOr<FileDescriptor> unseen =
          BackingOpenat(DirFd::Cwd(), path, O_WRONLY);
      step("open after the failure", unseen.status());
      step("fsync of the descriptor opened before", BackingFsync(before));
      step("fsync of it again", BackingFsync(before));
      absl::StatusOr<FileDescriptor> seen =
          BackingOpenat(DirFd::Cwd(), path, O_WRONLY);
      step("open after someone was told", seen.status());
      if (unseen.ok()) {
        step("fsync of one opened before anyone was told",
             BackingFsync(*unseen));
      }
      if (seen.ok()) {
        step("fsync of one opened after someone was told", BackingFsync(*seen));
      }
    }
    ASSERT_THAT(Unmount(), IsOk());
    ASSERT_THAT(Mount(fs, MountOptions(fs)), IsOk());
    absl::StatusOr<struct stat> st = BackingFstatat(DirFd::Cwd(), path);
    steps.push_back(absl::StrCat(
        "size after a remount: ",
        st.ok() ? absl::StrCat(st->st_size) : Result(st.status())));
    ASSERT_THAT(Unmount(), IsOk());
    if (by_syncfs && fs == "ext4") {
      std::erase_if(steps, [](const std::string &step) {
        return step.starts_with("fsync of");
      });
    }
    EXPECT_THAT(steps, Expected(fs, by_syncfs))
        << fs << (by_syncfs ? ", found by syncfs" : ", found by a range sync");
  }
}

// What a new open of `path` makes of a failed write of 'x' at `at`: an fsync of
// it, the file's size, and whether the byte is the one that was written.
absl::StatusOr<std::string> NewOpenSays(const std::string &path, off_t at) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::Cwd(), path, O_RDWR));
  std::string told = Result(BackingFsync(fd));
  ASSIGN_OR_RETURN(struct stat st, BackingFstat(fd));
  char byte = '?';
  ASSIGN_OR_RETURN(size_t read, BackingPread(fd, &byte, 1, at));
  return absl::StrCat(
      "fsync: ", told, ", size: ", st.st_size, ", ",
      read == 1 && byte == 'x' ? "the new byte" : "not the new byte");
}

// Gives a file its second half page, which fails to be written after the last
// close, with no descriptor told. A direct read waits for the write, and asks
// the mapping's flags, not wb_err (mm/filemap.c:filemap_check_errors).
void FileDataErrorFactsTest::FailALateWrite(std::string_view fs,
                                            const std::string &path) {
  std::string half(kHalf, 'o');
  ASSERT_THAT(WriteFile(path, half), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         BackingOpenat(DirFd::Cwd(), path, O_WRONLY));
    ASSERT_THAT(BackingFsync(fd), IsOk());
  }
  // The data alone fails, but on btrfs, which writes it elsewhere, and nothing
  // else within the hour of its commit interval.
  if (fs == "btrfs") {
    ASSERT_THAT(FailWrites(), IsOk());
  } else {
    ASSERT_OK_AND_ASSIGN(DiskRange block, BlockOf(path));
    ASSERT_THAT(FailRange(block), IsOk());
  }
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         BackingOpenat(DirFd::Cwd(), path, O_WRONLY));
    half.assign(kHalf, 'x');
    ASSERT_THAT(BackingPwrite(fd, half.data(), half.size(), kHalf),
                absl_testing::IsOkAndHolds(half.size()));
  }
  ASSERT_OK_AND_ASSIGN(FileDescriptor direct,
                       BackingOpenat(DirFd::Cwd(), path, O_RDONLY | O_DIRECT));
  alignas(kPage) std::array<char, kPage> page = {};
  EXPECT_EQ(Result(BackingPread(direct, page.data(), page.size(), 0).status()),
            "EIO")
      << fs;
  ASSERT_THAT(Works(), IsOk());
}

// While an O_PATH descriptor pins the inode of such a file, a new open is told
// and sees the written size. Once the inode went, a new open hears nothing and
// sees the size that is on the disk (fs/inode.c:inode_lru_isolate asks for no
// error).
TEST_F(FileDataErrorFactsTest, AnEvictedInodeTakesItsErrorAndTheNewSizeWithIt) {
  ASSERT_OK_AND_ASSIGN(std::string fs, VariantFilesystem());
  std::string pinned = absl::StrCat(mount_point_, "/pinned");
  std::string evicted = absl::StrCat(mount_point_, "/evicted");
  ASSERT_THAT(Mount(fs, MountOptions(fs)), IsOk());
  ASSERT_NO_FATAL_FAILURE(FailALateWrite(fs, pinned));
  ASSERT_NO_FATAL_FAILURE(FailALateWrite(fs, evicted));
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor pin,
                         BackingOpenat(DirFd::Cwd(), pinned, O_PATH));
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor root,
        BackingOpenat(DirFd::Cwd(), mount_point_, O_RDONLY | O_DIRECTORY));
    // The inodes are dirty until this, and stay.
    EXPECT_EQ(Result(BackingSyncfs(root)), "EIO");
    for (int pass = 0; pass < kEvictingPasses; ++pass) {
      ASSERT_THAT(DropKernelCaches(), IsOk());
    }
    EXPECT_THAT(
        NewOpenSays(pinned, kHalf),
        absl_testing::IsOkAndHolds("fsync: EIO, size: 4096, not the new byte"))
        << fs;
  }
  // ext4 logs the size before the data, as above.
  std::string on_disk = absl::StrCat(
      "fsync: ok, size: ", fs == "ext4" ? kPage : kHalf, ", not the new byte");
  EXPECT_THAT(NewOpenSays(evicted, kHalf), absl_testing::IsOkAndHolds(on_disk))
      << fs;
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(Mount(fs, MountOptions(fs)), IsOk());
  EXPECT_THAT(NewOpenSays(evicted, kHalf), absl_testing::IsOkAndHolds(on_disk))
      << fs << ", mounted again";
  ASSERT_THAT(Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
