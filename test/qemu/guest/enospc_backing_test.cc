// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The backing filesystem has no space left (docs/design.md, "The write-through
// protocol", "Phase 2"): an operation through dcfs that needs some fails with
// ENOSPC, and dcfs serves nothing of it; one that needs none happens. Once
// there is space again each succeeds, and a restart of dcfs changes nothing.
#include <fcntl.h>
#include <linux/magic.h>
#include <sys/stat.h>    // IWYU pragma: keep (struct stat)
#include <sys/statfs.h>  // IWYU pragma: keep (struct statfs)

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/reclaim.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AnyOf;
using ::testing::ContainerEq;
using ::testing::Each;
using ::testing::Pair;

constexpr std::string_view kMnt = "/mnt";
// Long enough that a few dozen fill a block of an ext4 directory.
constexpr std::string_view kLong =
    "/d/entry-with-a-name-long-enough-to-fill-blocks";
constexpr size_t kWriteSize = size_t{64} << 10;
// Larger than the room in an inode.
constexpr size_t kXattrSize = 2000;
constexpr std::string_view kXattr = "user.big";

absl::Status Allocate(const std::string &path, off_t length) {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   BackingOpenat(DirFd::kCwd, path, O_CREAT | O_WRONLY));
  return BackingFallocate(file, 0, 0, length);
}

// Takes every free block of the filesystem of `directory`, root's reserve too:
// by fallocate(2), then a block at a time.
absl::Status Fill(const std::string &directory) {
  RETURN_IF_ERROR(Mkdir(directory));
  // Made first: later it could fail for want of an inode (xfs).
  std::string tail_path = absl::StrCat(directory, "/tail");
  ASSIGN_OR_RETURN(FileDescriptor tail,
                   BackingOpenat(DirFd::kCwd, tail_path, O_CREAT | O_WRONLY));
  ASSIGN_OR_RETURN(struct statfs fs, syscalls::statfs(directory));
  off_t block = fs.f_bsize;
  int files = 0;
  for (off_t length = static_cast<off_t>(fs.f_bfree) * block; length >= block;
       length /= 2) {
    absl::Status taken = absl::OkStatus();
    while (taken.ok()) {
      taken = Allocate(absl::StrCat(directory, "/f", files++), length);
    }
    if (StatusToErrno(taken) != ENOSPC) return taken;
  }
  std::string zeros(static_cast<size_t>(block), '\0');
  absl::StatusOr<size_t> written = zeros.size();
  for (off_t at = 0; written.ok() && *written == zeros.size(); at += block) {
    written = BackingPwrite(tail, zeros.data(), zeros.size(), at);
  }
  if (!written.ok() && StatusToErrno(written.status()) != ENOSPC) {
    return written.status();
  }
  return BackingSyncfs(tail);
}

// 64 KiB, past the end of the file.
absl::Status WritePastTheEnd(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_WRONLY));
  std::string zeros(kWriteSize, '\0');
  for (size_t done = 0; done < zeros.size();) {
    ASSIGN_OR_RETURN(size_t n,
                     BackingPwrite(fd, zeros.data(), zeros.size() - done,
                                   static_cast<off_t>(kWriteSize + done)));
    done += n;
  }
  return fd.Close();
}

absl::Status SetBigXattr(const std::string &path) {
  std::vector<uint8_t> value(kXattrSize, 'x');
  return BackingSetxattr(path, kXattr, value, 0);
}

// The attribute, or the errno.
std::string BigXattr(const std::string &path) {
  std::vector<char> value(kXattrSize);
  absl::StatusOr<size_t> n =
      BackingGetxattr(path, kXattr, value.data(), value.size());
  if (!n.ok()) return ErrnoToErrorName(StatusToErrno(n.status()));
  return {value.data(), *n};
}

// The type, mode and size of each entry below `root`, by its path from there.
// Not guest.h's Snapshot, which reads the files: Fill's do not fit in memory.
absl::StatusOr<std::vector<std::string>> Entries(std::string_view root) {
  ASSIGN_OR_RETURN(std::vector<std::string> paths, ListTree(root));
  std::vector<std::string> entries;
  entries.reserve(paths.size());
  for (const std::string &path : paths) {
    ASSIGN_OR_RETURN(struct stat st, syscalls::stat(path));
    entries.push_back(absl::StrCat(path.substr(root.size()), " ",
                                   absl::Hex(st.st_mode), " ", st.st_size));
  }
  return entries;
}

class EnospcBackingTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(Mkdir(source_), IsOk());
    ASSERT_THAT(Mkdir(absl::StrCat(source_, "/d")), IsOk());
    ASSERT_THAT(Mkdir(absl::StrCat(source_, "/from")), IsOk());
    ASSERT_THAT(WriteFile(absl::StrCat(source_, "/d/keep"), "keep\n"), IsOk());
    ASSERT_THAT(WriteFile(absl::StrCat(source_, "/from/r1"), "moved\n"),
                IsOk());
    ASSERT_THAT(Fill(absl::StrCat(source_, "/fill")), IsOk());
    ASSERT_THAT(Start(), IsOk());
  }

  void TearDown() override {
    EXPECT_THAT(NothingReclaimed(), IsOk());
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
  }

  absl::Status Start() {
    ASSIGN_OR_RETURN(mount_,
                     DcfsMount::Start({.source = source_,
                                       .mountpoint = std::string(kMnt),
                                       .cache_db = "/cache/enospc.db"}));
    return absl::OkStatus();
  }

  // dcfs serves what the backing filesystem has.
  void ExpectServedAsBacking() {
    ASSERT_THAT(DropCaches(source_), IsOk());
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> backing, Entries(source_));
    EXPECT_THAT(Entries(kMnt), IsOkAndHolds(ContainerEq(backing)));
    EXPECT_EQ(ReadFileToString(Served("/d/keep")),
              ReadFileToString(Backing("/d/keep")));
    EXPECT_EQ(BigXattr(Served("/d/keep")), BigXattr(Backing("/d/keep")));
  }

  static std::string Served(std::string_view path) {
    return absl::StrCat(kMnt, path);
  }
  std::string Backing(std::string_view path) const {
    return absl::StrCat(source_, path);
  }

  std::string source_ = absl::StrCat(TestTmp(), "/src");
  std::unique_ptr<DcfsMount> absl_nullable mount_;
};

TEST_F(EnospcBackingTest, WhatFailsForWantOfSpaceIsNotServed) {
  ExpectServedAsBacking();

  // Each operation's errno. The creates go on until one fails: ext4 then has
  // no room in the directory's block, and xfs no free inode in its chunks.
  constexpr int kMaxCreates = 400;
  absl::btree_map<std::string, int> errnos;
  int created = 0;
  while (created < kMaxCreates && errnos["create"] == 0) {
    errnos["create"] =
        StatusToErrno(WriteFile(absl::StrCat(kMnt, kLong, created++)));
  }
  errnos["write"] = StatusToErrno(WritePastTheEnd(Served("/d/keep")));
  errnos["mkdir"] = StatusToErrno(Mkdir(Served("/d/newdir")));
  errnos["setxattr"] = StatusToErrno(SetBigXattr(Served("/d/keep")));
  std::string renamed = absl::StrCat(kLong, "renamed");
  errnos["rename"] =
      StatusToErrno(syscalls::rename(Served("/from/r1"), Served(renamed)));

  // btrfs keeps space for metadata apart, so only the write must fail there.
  ASSERT_OK_AND_ASSIGN(struct statfs fs, syscalls::statfs(source_));
  EXPECT_EQ(errnos["write"], ENOSPC);
  if (std::cmp_equal(fs.f_type, BTRFS_SUPER_MAGIC)) {
    EXPECT_THAT(errnos, Each(Pair(::testing::_, AnyOf(0, ENOSPC))));
  } else {
    EXPECT_THAT(errnos, Each(Pair(::testing::_, ENOSPC)));
  }
  EXPECT_THAT(mount_->Alive(), IsOk());
  ExpectServedAsBacking();
  bool was_renamed = errnos["rename"] == 0;
  EXPECT_EQ(syscalls::stat(Served("/from/r1")).ok(), !was_renamed);
  EXPECT_EQ(syscalls::stat(Backing(renamed)).ok(), was_renamed);

  // With space again.
  ASSERT_THAT(RunCommand({"/bin/rm", "-r", Served("/fill")}), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor root,
                         BackingOpenat(DirFd::kCwd, source_, O_RDONLY));
    ASSERT_THAT(BackingSyncfs(root), IsOk());
  }
  EXPECT_THAT(WriteFile(absl::StrCat(kMnt, kLong, "after")), IsOk());
  EXPECT_THAT(WritePastTheEnd(Served("/d/keep")), IsOk());
  EXPECT_THAT(FileSize(Served("/d/keep")), IsOkAndHolds(2 * kWriteSize));
  EXPECT_THAT(Mkdir(Served("/d/newdir2")), IsOk());
  EXPECT_THAT(SetBigXattr(Served("/d/keep")), IsOk());
  EXPECT_EQ(BigXattr(Served("/d/keep")), std::string(kXattrSize, 'x'));
  if (!was_renamed) {
    EXPECT_THAT(syscalls::rename(Served("/from/r1"), Served(renamed)), IsOk());
  }
  ExpectServedAsBacking();

  // dcfs checks its whole database at its start.
  ASSERT_THAT(mount_->Unmount(), IsOk());
  ASSERT_THAT(Start(), IsOk());
  ExpectServedAsBacking();

  // The comparison sees a name that only the backing filesystem has.
  ASSERT_THAT(WriteFile(Backing("/d/behind-its-back")), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> backing, Entries(source_));
  EXPECT_THAT(Entries(kMnt),
              IsOkAndHolds(::testing::Not(ContainerEq(backing))));
}

}  // namespace
}  // namespace dcfs
