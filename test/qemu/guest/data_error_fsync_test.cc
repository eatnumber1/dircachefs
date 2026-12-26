// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A failed write of a file's data that sync_file_range reported is not
// reported again by an fsync of the same descriptor
// (docs/plan/notes/fsync-without-spinups-2026-12-23.md: the sync step's
// sync_file_range comes before its fsync). The error is the file's errseq
// (mm/filemap.c:filemap_check_errors, file_check_and_advance_wb_err in
// fs/sync.c:vfs_fsync_range's callers), generic code, so it should not depend
// on the filesystem: a trial on ext4, xfs and btrfs gave the same answers, so
// it runs on ext4 alone. vdc is the ext4 under a device-mapper device whose
// writes fail.

#include <fcntl.h>
#include <linux/fs.h>  // SYNC_FILE_RANGE_*

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/fsync_facts.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAre;

constexpr unsigned kWriteAndWait = SYNC_FILE_RANGE_WAIT_BEFORE |
                                   SYNC_FILE_RANGE_WRITE |
                                   SYNC_FILE_RANGE_WAIT_AFTER;

// No commit of the filesystem's own: one that met the failing disk would stop
// the journal, and with it every later sync.
constexpr std::string_view kNoCommit = "commit=3600";

class DataErrorFactsTest : public FailingDiskTest {};

TEST_F(DataErrorFactsTest,
       AFailedWriteThatSyncFileRangeReportedIsNotReportedAgain) {
  ASSERT_OK_AND_ASSIGN(std::string fs, VariantFilesystem());
  ASSERT_THAT(Mount(fs, kNoCommit), IsOk());
  std::vector<std::string> steps;
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor root,
        BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY | O_DIRECTORY));
    std::string path = absl::StrCat(mount_point_, "/data");
    ASSERT_THAT(WriteFile(path, ""), IsOk());
    ASSERT_EQ(Result(BackingSyncfs(root)), "ok");
    ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                         BackingOpenat(DirFd::kCwd, path, O_WRONLY));
    constexpr size_t kPage = 4096;
    std::string data(kPage, 'x');
    // The disk fails before there is anything to write: Linux v6.12 may write
    // a page back at once (mm/page-writeback.c:wb_over_bg_thresh; the share of
    // a disk that wrote little is 0, which v6.18 bounds from below).
    ASSERT_THAT(FailWrites(), IsOk());
    ASSERT_THAT(BackingPwrite(file, data.data(), data.size(), 0),
                absl_testing::IsOkAndHolds(data.size()));
    auto step = [&](std::string_view what, const absl::Status &status) {
      steps.push_back(absl::StrCat(what, ": ", Result(status)));
    };
    step("sync_file_range", BackingSyncFileRange(file, 0, 0, kWriteAndWait));
    ASSERT_THAT(Works(), IsOk());
    step("fsync after it", BackingFsync(file));
    step("sync_file_range again",
         BackingSyncFileRange(file, 0, 0, kWriteAndWait));
    step("fsync again", BackingFsync(file));
  }
  ASSERT_THAT(Unmount(), IsOk());
  // The failed write is reported to the sync_file_range that waited for it and
  // to nothing after: the file's errseq was advanced by that call. (The same
  // on ext4, xfs and btrfs in a trial of each, so one filesystem is enough.)
  EXPECT_THAT(steps,
              ElementsAre("sync_file_range: EIO", "fsync after it: ok",
                          "sync_file_range again: ok", "fsync again: ok"));
}

// BackingUnheardError, a wait for a page past every one written: the error of a
// write-back that another descriptor's fsync ended, once, and as a look that
// leaves nothing for the descriptor's own fsync (fs/sync.c:sync_file_range,
// mm/filemap.c:file_fdatawait_range).
TEST_F(DataErrorFactsTest, ADescriptorHearsOnceOfAnErrorByWaitingForNoPage) {
  ASSERT_OK_AND_ASSIGN(std::string fs, VariantFilesystem());
  ASSERT_THAT(Mount(fs, kNoCommit), IsOk());
  std::vector<std::string> steps;
  {
    std::string path = absl::StrCat(mount_point_, "/data");
    ASSERT_THAT(WriteFile(path, ""), IsOk());
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor root,
        BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY | O_DIRECTORY));
    ASSERT_EQ(Result(BackingSyncfs(root)), "ok");
    ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                         BackingOpenat(DirFd::kCwd, path, O_WRONLY));
    ASSERT_OK_AND_ASSIGN(FileDescriptor reader,
                         BackingOpenat(DirFd::kCwd, path, O_RDONLY));
    auto step = [&](std::string_view what, const absl::Status &status) {
      steps.push_back(absl::StrCat(what, ": ", Result(status)));
    };
    step("before", BackingUnheardError(reader));
    ASSERT_THAT(FailWrites(), IsOk());
    constexpr size_t kPage = 4096;
    std::string data(kPage, 'x');
    ASSERT_THAT(BackingPwrite(writer, data.data(), data.size(), 0),
                absl_testing::IsOkAndHolds(data.size()));
    step("the writer's fsync", BackingFdatasync(writer));
    ASSERT_THAT(Works(), IsOk());
    step("the writer, which heard", BackingUnheardError(writer));
    step("the reader", BackingUnheardError(reader));
    step("the reader again", BackingUnheardError(reader));
    step("the reader's fsync", BackingFdatasync(reader));
  }
  ASSERT_THAT(Unmount(), IsOk());
  EXPECT_THAT(steps,
              ElementsAre("before: ok", "the writer's fsync: EIO",
                          "the writer, which heard: ok", "the reader: EIO",
                          "the reader again: ok", "the reader's fsync: ok"));
}

}  // namespace
}  // namespace dcfs
