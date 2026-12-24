// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Who is told that a file's data could not be written, through dcfs and
// natively, on one disk: the same steps on a file of the source and on one of
// the mount over it (dcfs/write_error.h; lib/errseq.c, Linux v6.18). vdc is
// under a device-mapper device whose writes fail. On xfs alone: the rule is
// generic code's, and an fsync that fails for its data returns before it
// touches the log (fs/xfs/xfs_file.c:xfs_file_fsync), so the filesystem works
// on.

#include <fcntl.h>
#include <linux/fs.h>  // FIFREEZE, FITHAW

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
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/ioctl_requests.h"  // IWYU pragma: keep (FIFREEZE's)
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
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
  // and allocates nothing; and the filesystem quiet: a freeze writes back all
  // that its log holds (fs/xfs/xfs_log.c:xfs_log_quiesce). Left, that is
  // written meanwhile, and the failure of the log's own write shuts the
  // filesystem down.
  absl::Status MakeFile(const std::string &path) const {
    ASSIGN_OR_RETURN(FileDescriptor file,
                     BackingOpenat(DirFd::Cwd(), path, O_RDWR | O_CREAT, 0600));
    RETURN_IF_ERROR(Overwrite(file, 'a'));
    RETURN_IF_ERROR(BackingFsync(file));
    ASSIGN_OR_RETURN(
        FileDescriptor root,
        BackingOpenat(DirFd::Cwd(), mount_point_, O_RDONLY | O_DIRECTORY));
    RETURN_IF_ERROR(BackingIoctl<FIFREEZE>(root, 0).status());
    return BackingIoctl<FITHAW>(root, 0).status();
  }
  // Two opens, a write that fails, an fsync by each and by an open made
  // between; the first fsync alone meets the failing disk.
  absl::StatusOr<std::vector<std::string>> TwoOpens(const std::string &path,
                                                    bool datasync) {
    RETURN_IF_ERROR(MakeFile(path));
    std::vector<std::string> steps;
    auto sync = [&steps, datasync](std::string_view who,
                                   const FileDescriptor &file) {
      steps.push_back(absl::StrCat(
          who, ": ",
          Result(datasync ? BackingFdatasync(file) : BackingFsync(file))));
    };
    ASSIGN_OR_RETURN(FileDescriptor one,
                     BackingOpenat(DirFd::Cwd(), path, O_RDWR));
    ASSIGN_OR_RETURN(FileDescriptor other,
                     BackingOpenat(DirFd::Cwd(), path, O_RDWR));
    RETURN_IF_ERROR(Overwrite(one, 'b'));
    RETURN_IF_ERROR(FailWrites());
    sync("one", one);
    RETURN_IF_ERROR(Works());
    ASSIGN_OR_RETURN(FileDescriptor late,
                     BackingOpenat(DirFd::Cwd(), path, O_RDWR));
    sync("one again", one);
    sync("the other", other);
    sync("the other again", other);
    sync("one opened after", late);
    return steps;
  }
  // The same with a write that waits for the disk (O_SYNC) and is told itself.
  absl::StatusOr<std::vector<std::string>> SyncWrite(const std::string &path) {
    RETURN_IF_ERROR(MakeFile(path));
    ASSIGN_OR_RETURN(FileDescriptor other,
                     BackingOpenat(DirFd::Cwd(), path, O_RDWR));
    ASSIGN_OR_RETURN(FileDescriptor writer,
                     BackingOpenat(DirFd::Cwd(), path, O_RDWR | O_SYNC));
    RETURN_IF_ERROR(FailWrites());
    std::vector<std::string> steps;
    steps.push_back(
        absl::StrCat("the write: ", Result(Overwrite(writer, 'b'))));
    RETURN_IF_ERROR(Works());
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
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> mount,
                       DcfsMount::Start({.source = mount_point_,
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
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> told,
                       SyncWrite(native("native_sync")));
  EXPECT_THAT(told, ElementsAre("the write: EIO", "the other: EIO",
                                "the other again: ok"));
  EXPECT_THAT(SyncWrite(through("dcfs_sync")),
              IsOkAndHolds(ElementsAreArray(told)));

  // A sync point of dcfs's is told first, with no open there. A program that
  // opens the file then hears of it once, as natively where the kernel's own
  // writeback met the error (guest/file_data_error_test.cc, by_syncfs).
  std::string path = through("point");
  ASSERT_THAT(MakeFile(path), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                         BackingOpenat(DirFd::Cwd(), path, O_RDWR));
    ASSERT_THAT(Overwrite(writer, 'b'), IsOk());
  }
  ASSERT_THAT(FailWrites(), IsOk());
  ASSERT_THAT(RunCommand({std::string(kTestutil), "sync-point",
                          std::string(kMnt), "--", "/bin/true"}),
              IsOk());
  ASSERT_THAT(Works(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string log, mount->Log());
  EXPECT_THAT(log, ::testing::HasSubstr("could not be written; its row"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor first,
                       BackingOpenat(DirFd::Cwd(), path, O_RDWR));
  EXPECT_EQ(Result(BackingFsync(first)), "EIO");
  EXPECT_EQ(Result(BackingFsync(first)), "ok");
  ASSERT_OK_AND_ASSIGN(FileDescriptor second,
                       BackingOpenat(DirFd::Cwd(), path, O_RDWR));
  EXPECT_EQ(Result(BackingFsync(second)), "ok");
  first = FileDescriptor();
  second = FileDescriptor();
  ASSERT_THAT(mount->Unmount(), IsOk());
  ASSERT_THAT(Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
