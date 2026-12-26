// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What an xfs whose log write failed answers to the calls a sync step can use
// as its signal (docs/plan/notes/fsync-without-spinups-2026-12-23.md, K8): the
// failed write shuts the filesystem down before the log item of a change is
// unpinned (fs/xfs/xfs_log.c:xlog_ioend_work, xlog_force_shutdown), so a
// directory's fsync, which only forces the log up to the directory's own last
// change and does not look at the shutdown flag (fs/xfs/xfs_inode.c:
// xfs_log_force_inode, fs/xfs/xfs_file.c:xfs_dir_fsync), returns 0, a file's
// fsync fails (xfs_file_fsync tests xfs_is_shutdown), and a getxattr of a
// cached inode fails with EIO before it looks the name up
// (fs/xfs/libxfs/xfs_attr.c:xfs_attr_get), as does a statx, which needs no more
// of the inode than is in memory (fs/xfs/xfs_iops.c:xfs_vn_getattr). Citations
// are Linux v6.18.
//
// vdc is the test's own xfs, under a device-mapper device (FailingDiskTest).
// The log write that fails is the one the first call after the change asks for
// (the kernel's own writeback and log worker are stopped or far off), so
// each scenario has its own first call, `trigger`.

#include <fcntl.h>
#include <linux/stat.h>

#include <cstddef>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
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

constexpr std::string_view kXfsMagic = "XFSB";
constexpr std::string_view kAbsentName = "trusted.absent";

class XfsLogFailureFactsTest : public FailingDiskTest {
 protected:
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(FailingDiskTest::SetUp());
    ASSERT_OK_AND_ASSIGN(FileDescriptor vdc,
                         BackingOpenat(DirFd::kCwd, "/dev/vdc", O_RDONLY));
    std::string magic(kXfsMagic.size(), '\0');
    ASSERT_OK_AND_ASSIGN(size_t n,
                         BackingPread(vdc, magic.data(), magic.size(), 0));
    ASSERT_EQ(n, magic.size());
    ASSERT_EQ(magic, kXfsMagic);
  }

  // The answers after one change whose log write failed at `trigger`'s call:
  // "trigger: X; fsync of the root: Y; getxattr: Z; statx: V; fsync of a file:
  // W". The change is the one `change` made (committed to the log only by the
  // trigger), on a filesystem whose earlier state is all in the log.
  std::string AnswersAfterTheFailure(
      std::string_view name,
      absl::Status (*absl_nonnull change)(const std::string &dir,
                                          const FileDescriptor &f),
      absl::Status (*absl_nonnull trigger)(const FileDescriptor &root,
                                           const FileDescriptor &f)) {
    std::string answers;
    EXPECT_THAT(Mount("xfs", ""), IsOk());
    {
      absl::StatusOr<FileDescriptor> root =
          BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY | O_DIRECTORY);
      EXPECT_THAT(root, IsOk());
      if (!root.ok()) return absl::StrCat("root: ", Result(root.status()));
      std::string path = absl::StrCat(mount_point_, "/", name);
      EXPECT_THAT(WriteFile(path, "x"), IsOk());
      absl::StatusOr<FileDescriptor> file =
          BackingOpenat(DirFd::kCwd, path, O_RDWR);
      EXPECT_THAT(file, IsOk());
      if (!file.ok()) return absl::StrCat("file: ", Result(file.status()));
      EXPECT_EQ(Result(BackingSyncfs(*root)), "ok");
      // Before the failure the signal says nothing is wrong.
      EXPECT_EQ(
          Result(BackingFgetxattr(*root, kAbsentName, nullptr, 0).status()),
          "ENODATA");
      EXPECT_EQ(
          Result(BackingStatx(*root, "", AT_EMPTY_PATH, STATX_INO).status()),
          "ok");
      EXPECT_THAT(change(mount_point_, *file), IsOk());
      EXPECT_THAT(FailWrites(), IsOk());
      absl::StrAppend(&answers, "trigger: ", Result(trigger(*root, *file)));
      EXPECT_THAT(Works(), IsOk());
      absl::StrAppend(&answers,
                      "; fsync of the root: ", Result(BackingFsync(*root)));
      absl::StrAppend(
          &answers, "; getxattr: ",
          Result(BackingFgetxattr(*root, kAbsentName, nullptr, 0).status()));
      absl::StrAppend(
          &answers, "; statx: ",
          Result(BackingStatx(*root, "", AT_EMPTY_PATH, STATX_INO).status()));
      absl::StrAppend(&answers,
                      "; fsync of a file: ", Result(BackingFsync(*file)));
    }
    EXPECT_THAT(Unmount(), IsOk());
    return answers;
  }
};

absl::Status MakeADirectory(const std::string &dir, const FileDescriptor &) {
  return Mkdir(absl::StrCat(dir, "/made"));
}

absl::Status Chmod(const std::string &, const FileDescriptor &f) {
  constexpr mode_t kOwnerOnly = 0600;
  return BackingFchmod(f, kOwnerOnly);
}

absl::Status Syncfs(const FileDescriptor &root, const FileDescriptor &) {
  return BackingSyncfs(root);
}

absl::Status FsyncOfTheRoot(const FileDescriptor &root,
                            const FileDescriptor &) {
  return BackingFsync(root);
}

absl::Status FsyncOfTheFile(const FileDescriptor &, const FileDescriptor &f) {
  return BackingFsync(f);
}

// Whichever call forced the log, and failed with EIO itself: after it, a
// directory's fsync returns 0, a getxattr of a name that does not exist on a
// cached inode returns EIO (it was ENODATA before), a statx of it too (it
// succeeded before), and a file's fsync EIO.
constexpr std::string_view kAfterTheFailure =
    "trigger: EIO; fsync of the root: ok; getxattr: EIO; statx: EIO; "
    "fsync of a file: EIO";

TEST_F(XfsLogFailureFactsTest, ADirectoryFsyncAnswersZeroAfterASyncfsFailed) {
  EXPECT_EQ(AnswersAfterTheFailure("a", MakeADirectory, Syncfs),
            kAfterTheFailure);
}

TEST_F(XfsLogFailureFactsTest,
       ADirectoryFsyncAnswersZeroAfterADirectoryFsyncFailed) {
  EXPECT_EQ(AnswersAfterTheFailure("b", MakeADirectory, FsyncOfTheRoot),
            kAfterTheFailure);
}

TEST_F(XfsLogFailureFactsTest,
       ADirectoryFsyncAnswersZeroAfterAFileFsyncFailed) {
  EXPECT_EQ(AnswersAfterTheFailure("c", Chmod, FsyncOfTheFile),
            kAfterTheFailure);
}

}  // namespace
}  // namespace dcfs
