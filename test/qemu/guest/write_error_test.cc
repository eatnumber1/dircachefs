// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Who is told that a file's data could not be written, through dcfs and
// natively, on one disk: the same steps on a file of the source and on one of
// the mount over it (dcfs/write_error.h; lib/errseq.c, Linux v6.18). vdc is
// under a device-mapper device on which the writes of the file's one block
// fail, and no other's, so that the filesystem works on whenever it writes its
// log. On xfs, and on an ext4 without a journal, which dcfs syncs the generic
// way: the kernel's rule is generic code's.

#include <fcntl.h>

#include <cstddef>
#include <memory>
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
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/fsync_facts.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;

constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kTestutil = "/test/data/testutil";

class WriteErrorTest : public FailingDiskTest {
 protected:
  // A page over the same page of `file`, not written out.
  static absl::Status Overwrite(const FileDescriptor &file, char with) {
    constexpr size_t kPage = 4096;
    std::string page(kPage, with);
    return BackingPwrite(file, page.data(), page.size(), 0).status();
  }
  // A file whose page is on the disk, so that writing it again changes no size
  // and allocates nothing: where that is. `path` is in the source, or in the
  // mount the same file.
  absl::StatusOr<DiskRange> MakeFile(const std::string &path) const {
    ASSIGN_OR_RETURN(FileDescriptor file,
                     BackingOpenat(DirFd::kCwd, path, O_RDWR | O_CREAT, 0600));
    RETURN_IF_ERROR(Overwrite(file, 'a'));
    RETURN_IF_ERROR(BackingFsync(file));
    return BlockOf(absl::StrCat(mount_point_, path.substr(path.rfind('/'))));
  }
  // Two opens, a write that fails, an fsync by each and by an open made
  // between; the first fsync alone meets the failing block.
  absl::StatusOr<std::vector<std::string>> TwoOpens(const std::string &path,
                                                    bool datasync) {
    ASSIGN_OR_RETURN(DiskRange block, MakeFile(path));
    std::vector<std::string> steps;
    auto sync = [&steps, datasync](std::string_view who,
                                   const FileDescriptor &file) {
      steps.push_back(absl::StrCat(
          who, ": ",
          Result(datasync ? BackingFdatasync(file) : BackingFsync(file))));
    };
    ASSIGN_OR_RETURN(FileDescriptor one,
                     BackingOpenat(DirFd::kCwd, path, O_RDWR));
    ASSIGN_OR_RETURN(FileDescriptor other,
                     BackingOpenat(DirFd::kCwd, path, O_RDWR));
    // First the failure: 6.12 may write the page out as the table changes.
    RETURN_IF_ERROR(FailRange(block));
    RETURN_IF_ERROR(Overwrite(one, 'b'));
    sync("one", one);
    RETURN_IF_ERROR(Works());
    ASSIGN_OR_RETURN(FileDescriptor late,
                     BackingOpenat(DirFd::kCwd, path, O_RDWR));
    sync("one again", one);
    sync("the other", other);
    sync("the other again", other);
    sync("one opened after", late);
    return steps;
  }
  // The same with a write that waits for the disk (O_SYNC) and is told itself;
  // `removed`: of a file whose last name went while an O_PATH descriptor alone
  // held it, opened again through that (DirCacheFS::Removed: it has no row),
  // and with a writer that closes before the other, a reader, asks.
  absl::StatusOr<std::vector<std::string>> SyncWrite(const std::string &path,
                                                     bool removed = false) {
    ASSIGN_OR_RETURN(DiskRange block, MakeFile(path));
    ASSIGN_OR_RETURN(FileDescriptor held,
                     BackingOpenat(DirFd::kCwd, path, O_PATH));
    if (removed) RETURN_IF_ERROR(syscalls::unlink(path));
    std::string again = ProcFdPath(held);
    ASSIGN_OR_RETURN(
        FileDescriptor other,
        BackingOpenat(DirFd::kCwd, again, removed ? O_RDONLY : O_RDWR));
    ASSIGN_OR_RETURN(FileDescriptor writer,
                     BackingOpenat(DirFd::kCwd, again, O_RDWR | O_SYNC));
    RETURN_IF_ERROR(FailRange(block));
    std::vector<std::string> steps;
    steps.push_back(
        absl::StrCat("the write: ", Result(Overwrite(writer, 'b'))));
    RETURN_IF_ERROR(Works());
    if (removed) writer = FileDescriptor();
    steps.push_back(absl::StrCat("the other: ", Result(BackingFsync(other))));
    steps.push_back(
        absl::StrCat("the other again: ", Result(BackingFsync(other))));
    return steps;
  }
};

TEST_F(WriteErrorTest, EachOpenIsToldAsNatively) {
  ASSERT_OK_AND_ASSIGN(std::string fs, VariantFilesystem());
  ASSERT_THAT(Mount(fs, MountOptions(fs)), IsOk());
  std::string cache = absl::StrCat(TestTmp(), "/cache");
  ASSERT_THAT(Mkdir(cache), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDcfsMount({.source = mount_point_,
                                       .mountpoint = std::string(kMnt),
                                       .cache_db = cache + "/dcfs.db"}));
  auto native = [&source = mount_point_](std::string_view name) {
    return absl::StrCat(source, "/", name);
  };
  auto through = [](std::string_view name) {
    return absl::StrCat(kMnt, "/", name);
  };
  for (bool datasync : {false, true}) {
    SCOPED_TRACE(datasync ? "fdatasync" : "fsync");
    ASSERT_OK_AND_ASSIGN(
        std::vector<std::string> told,
        TwoOpens(native(absl::StrCat("native", datasync)), datasync));
    EXPECT_THAT(told,
                ElementsAre("one: EIO", "one again: ok", "the other: EIO",
                            "the other again: ok", "one opened after: ok"));
    EXPECT_THAT(TwoOpens(through(absl::StrCat("dcfs", datasync)), datasync),
                IsOkAndHolds(ElementsAreArray(told)));
  }
  for (bool removed : {false, true}) {
    SCOPED_TRACE(removed ? "removed" : "named");
    ASSERT_OK_AND_ASSIGN(
        std::vector<std::string> told,
        SyncWrite(native(absl::StrCat("native_sync", removed)), removed));
    EXPECT_THAT(told, ElementsAre("the write: EIO", "the other: EIO",
                                  "the other again: ok"));
    EXPECT_THAT(SyncWrite(through(absl::StrCat("dcfs_sync", removed)), removed),
                IsOkAndHolds(ElementsAreArray(told)));
  }

  // The same write, and the program that was told closes with no fsync. dcfs
  // hears of it at the close: no sync point clears the file's row, which is all
  // that says what the disk does not have.
  {
    std::string file = through("told_past_dcfs");
    ASSERT_OK_AND_ASSIGN(DiskRange block, MakeFile(file));
    ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                         BackingOpenat(DirFd::kCwd, file, O_RDWR | O_SYNC));
    ASSERT_THAT(FailRange(block), IsOk());
    EXPECT_EQ(Result(Overwrite(writer, 'b')), "EIO");
  }
  ASSERT_THAT(Works(), IsOk());
  // (A RELEASE comes after its close: a request after it.)
  ASSERT_THAT(syscalls::statfs(kMnt), IsOk());
  EXPECT_THAT(mount->Log(),
              IsOkAndHolds(::testing::HasSubstr("was not written")));

  // A sync point of dcfs's is told first, with no open there. A program that
  // opens the file then hears of it once, as natively where the kernel's own
  // writeback met the error (guest/file_data_error_test.cc, by_syncfs).
  std::string path = through("point");
  ASSERT_OK_AND_ASSIGN(DiskRange block, MakeFile(path));
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                         BackingOpenat(DirFd::kCwd, path, O_RDWR));
    ASSERT_THAT(FailRange(block), IsOk());
    ASSERT_THAT(Overwrite(writer, 'b'), IsOk());
  }
  ASSERT_THAT(RunCommand({std::string(kTestutil), "sync-point",
                          std::string(kMnt), "--", "/bin/true"}),
              IsOk());
  ASSERT_THAT(Works(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string log, mount->Log());
  EXPECT_THAT(log, ::testing::HasSubstr("could not be written; its row"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor first,
                       BackingOpenat(DirFd::kCwd, path, O_RDWR));
  EXPECT_EQ(Result(BackingFsync(first)), "EIO");
  EXPECT_EQ(Result(BackingFsync(first)), "ok");
  ASSERT_OK_AND_ASSIGN(FileDescriptor second,
                       BackingOpenat(DirFd::kCwd, path, O_RDWR));
  EXPECT_EQ(Result(BackingFsync(second)), "ok");
  first = FileDescriptor();
  second = FileDescriptor();
  ASSERT_THAT(mount->Unmount(), IsOk());
  ASSERT_THAT(Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
