// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/file_handle.h"

#include <fcntl.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/mount_fds.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

// True if `status` reflects the backing filesystem lacking support this
// test needs, rather than a real bug: name_to_handle_at(2) can fail
// EOPNOTSUPP/ENOTSUP on filesystems that don't export file handles.
bool IsUnsupported(const absl::Status &status) {
  absl::StatusOr<int> eno = GetErrnoFromStatus(status);
  return eno.ok() && (*eno == EOPNOTSUPP || *eno == ENOTSUP);
}

// Flips every bit of a byte.
constexpr uint8_t kEveryBit = 0xFF;

FileHandle MakeArbitraryHandle() {
  constexpr int kType = 7;
  constexpr size_t kSize = 20;
  FileHandle fh;
  fh.handle_type = kType;
  fh.bytes.resize(kSize);
  absl::c_iota(fh.bytes, uint8_t{0});
  return fh;
}

TEST(FileHandleValueTest, EveryFieldCountsInEquality) {
  FileHandle a = MakeArbitraryHandle();
  const FileHandle &b = a;
  EXPECT_EQ(a, b);

  FileHandle different_byte = a;
  different_byte.bytes[0] ^= kEveryBit;
  EXPECT_NE(a, different_byte);

  FileHandle different_type = a;
  different_type.handle_type += 1;
  EXPECT_NE(a, different_type);
}

// Creates a fresh subdirectory (one per test, named after the test, since
// all tests in this binary share one $TEST_TMPDIR) containing a regular
// file, a directory and a symlink, for the FromFd/FromDirEntry/Open tests
// below.
class FileHandleTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const char *tmpdir = std::getenv("TEST_TMPDIR");
    ASSERT_NE(tmpdir, nullptr);

    const ::testing::TestInfo *info =
        ::testing::UnitTest::GetInstance()->current_test_info();
    dir_path_ = absl::StrCat(tmpdir, "/", info->name());
    ASSERT_THAT(BackingMkdirat(DirFd::kCwd, dir_path_, 0755), IsOk());

    ASSERT_OK_AND_ASSIGN(
        dir_, BackingOpenat(DirFd::kCwd, dir_path_, O_PATH | O_DIRECTORY));

    ASSERT_OK_AND_ASSIGN(
        file_, BackingOpenat(dir_, "regular_file", O_CREAT | O_RDWR, 0600));

    ASSERT_THAT(BackingMkdirat(dir_, "a_dir", 0755), IsOk());
    ASSERT_THAT(BackingSymlinkat("regular_file", dir_, "a_symlink"), IsOk());
  }

  FileDescriptor dir_;
  FileDescriptor file_;

  std::string dir_path_;
};

TEST_F(FileHandleTest, FromFdAndFromDirEntryAgreeOnRegularFile) {
  absl::StatusOr<FileHandle> from_fd = FileHandle::FromFd(file_);
  if (!from_fd.ok()) {
    ASSERT_TRUE(IsUnsupported(from_fd.status())) << from_fd.status();
    GTEST_SKIP() << from_fd.status();
  }
  EXPECT_FALSE(from_fd->bytes.empty());

  absl::StatusOr<FileHandle> from_entry =
      FileHandle::FromDirEntry(dir_, "regular_file");
  ASSERT_THAT(from_entry, IsOk());
  EXPECT_EQ(*from_fd, *from_entry);
}

TEST_F(FileHandleTest, FromFdAndFromDirEntryAgreeOnDirectory) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor subdir,
                       BackingOpenat(dir_, "a_dir", O_PATH | O_DIRECTORY));

  absl::StatusOr<FileHandle> from_fd = FileHandle::FromFd(subdir);
  if (!from_fd.ok()) {
    ASSERT_TRUE(IsUnsupported(from_fd.status())) << from_fd.status();
    GTEST_SKIP() << from_fd.status();
  }
  EXPECT_FALSE(from_fd->bytes.empty());

  absl::StatusOr<FileHandle> from_entry =
      FileHandle::FromDirEntry(dir_, "a_dir");
  ASSERT_THAT(from_entry, IsOk());
  EXPECT_EQ(*from_fd, *from_entry);
}

// The symlink's own handle, not its target's, by either way.
TEST_F(FileHandleTest, FromFdAndFromDirEntryAgreeOnSymlink) {
  absl::StatusOr<FileHandle> from_entry =
      FileHandle::FromDirEntry(dir_, "a_symlink");
  if (!from_entry.ok()) {
    ASSERT_TRUE(IsUnsupported(from_entry.status())) << from_entry.status();
    GTEST_SKIP() << from_entry.status();
  }
  ASSERT_OK_AND_ASSIGN(FileDescriptor link,
                       BackingOpenat(dir_, "a_symlink", O_PATH | O_NOFOLLOW));
  EXPECT_THAT(FileHandle::FromFd(link), IsOkAndHolds(*from_entry));
  EXPECT_THAT(FileHandle::FromFd(file_),
              IsOkAndHolds(testing::Ne(*from_entry)));
}

TEST_F(FileHandleTest, FromDirEntryMissingNameFails) {
  absl::StatusOr<FileHandle> fh =
      FileHandle::FromDirEntry(dir_, "does_not_exist");
  ASSERT_FALSE(fh.ok());
  EXPECT_THAT(GetErrnoFromStatus(fh.status()), IsOkAndHolds(ENOENT));
}

TEST_F(FileHandleTest, HardLinkYieldsEqualHandle) {
  absl::StatusOr<FileHandle> original = FileHandle::FromFd(file_);
  if (!original.ok()) {
    ASSERT_TRUE(IsUnsupported(original.status())) << original.status();
    GTEST_SKIP() << original.status();
  }

  ASSERT_THAT(BackingLinkat(dir_, "regular_file", dir_, "hard_link", 0),
              IsOk());
  absl::StatusOr<FileHandle> linked =
      FileHandle::FromDirEntry(dir_, "hard_link");
  ASSERT_THAT(linked, IsOk());
  EXPECT_EQ(*original, *linked);
}

TEST_F(FileHandleTest, DifferentFileYieldsDifferentHandle) {
  absl::StatusOr<FileHandle> original = FileHandle::FromFd(file_);
  if (!original.ok()) {
    ASSERT_TRUE(IsUnsupported(original.status())) << original.status();
    GTEST_SKIP() << original.status();
  }

  ASSERT_OK_AND_ASSIGN(
      FileDescriptor other_file,
      BackingOpenat(dir_, "other_file", O_CREAT | O_RDWR, 0600));
  absl::StatusOr<FileHandle> other = FileHandle::FromFd(other_file);
  ASSERT_THAT(other, IsOk());
  EXPECT_NE(*original, *other);
}

TEST_F(FileHandleTest, OpenReopensFileViaMountFds) {
  absl::StatusOr<FileHandle> fh = FileHandle::FromFd(file_);
  if (!fh.ok()) {
    ASSERT_TRUE(IsUnsupported(fh.status())) << fh.status();
    GTEST_SKIP() << fh.status();
  }

  // Open() requires a real (non-O_PATH) mount fd -- open_by_handle_at
  // rejects O_PATH (fs/fhandle.c get_path_from_fd() uses the non-raw fd
  // class).
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor mount_fd,
      BackingOpenat(DirFd::kCwd, dir_path_, O_RDONLY | O_DIRECTORY));
  MountFds mounts;
  mounts.Set(std::move(mount_fd));

  absl::StatusOr<FileDescriptor> opened = fh->Open(mounts, S_IFREG, O_RDONLY);
  ASSERT_THAT(opened, IsOk());

  ASSERT_OK_AND_ASSIGN(struct stat original_st, BackingFstat(file_));
  ASSERT_OK_AND_ASSIGN(struct stat opened_st, BackingFstat(*opened));
  EXPECT_EQ(original_st.st_ino, opened_st.st_ino);
}

TEST_F(FileHandleTest, OpenWithNoMountFdReturnsNotFound) {
  absl::StatusOr<FileHandle> fh = FileHandle::FromFd(file_);
  if (!fh.ok()) {
    ASSERT_TRUE(IsUnsupported(fh.status())) << fh.status();
    GTEST_SKIP() << fh.status();
  }

  MountFds empty_mounts;
  EXPECT_THAT(fh->Open(empty_mounts, S_IFREG, O_RDONLY),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(FileHandleTest, OpenWithCorruptedHandleFails) {
  absl::StatusOr<FileHandle> fh = FileHandle::FromFd(file_);
  if (!fh.ok()) {
    ASSERT_TRUE(IsUnsupported(fh.status())) << fh.status();
    GTEST_SKIP() << fh.status();
  }
  ASSERT_FALSE(fh->bytes.empty());
  fh->bytes[0] ^= kEveryBit;

  ASSERT_OK_AND_ASSIGN(
      FileDescriptor mount_fd,
      BackingOpenat(DirFd::kCwd, dir_path_, O_RDONLY | O_DIRECTORY));
  MountFds mounts;
  mounts.Set(std::move(mount_fd));

  // The corrupted handle should fail one way or another (typically ESTALE,
  // sometimes EBADF/EINVAL depending on how the bit flip lands); any
  // failure is acceptable here.
  EXPECT_FALSE(fh->Open(mounts, S_IFREG, O_RDONLY).ok());
}

}  // namespace
}  // namespace dcfs
