// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A file whose data cannot be written
// (docs/plan/notes/sync-timer-design-2026-12-23.md, "A file whose own `fsync`
// failed"): which descriptor is told, by what found the failure
// (mm/filemap.c:filemap_fdatawait_keep_errors, lib/errseq.c:errseq_sample,
// Linux v6.18), and the size after a remount. vdc is under a device-mapper
// device whose writes fail.

#include <fcntl.h>
#include <linux/fs.h>  // SYNC_FILE_RANGE_*

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/syscalls_extra.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/fsync_facts.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

constexpr size_t kPage = 4096;
constexpr unsigned kWriteAndWait = SYNC_FILE_RANGE_WAIT_BEFORE |
                                   SYNC_FILE_RANGE_WRITE |
                                   SYNC_FILE_RANGE_WAIT_AFTER;

class FileDataErrorFactsTest : public FailingDiskTest {};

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
      ASSERT_THAT(BackingPwrite(before, data.data(), data.size(), 0),
                  absl_testing::IsOkAndHolds(data.size()));
      ASSERT_THAT(FailWrites(), IsOk());
      auto step = [&](std::string_view what, const absl::Status &status) {
        steps.push_back(absl::StrCat(what, ": ", Result(status)));
      };
      if (by_syncfs) {
        step("syncfs", BackingSyncfs(root));
      } else {
        step("sync_file_range by another descriptor",
             SyncFileRange(pusher, 0, 0, kWriteAndWait));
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

}  // namespace
}  // namespace dcfs
