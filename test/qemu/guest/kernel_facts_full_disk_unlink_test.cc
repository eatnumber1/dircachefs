// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A file can be removed from a filesystem with no space left, and its
// directory's fsync alone makes the removal durable: what dcfs rests on when
// the cache's disk is full and it has to leave a mark for the next start (row
// F3122: the mark is a file made while there was space, and its absence says
// it). Pinned on each filesystem with a power cut (dm-flakey's drop_writes).
//
// Read in Linux v7.3-rc7: ext4 takes the entry out of its block in place
// (fs/ext4/namei.c:__ext4_unlink); xfs tries again with no block reserved
// (fs/xfs/xfs_trans.c:xfs_trans_alloc_dir); btrfs, which copies the metadata
// it changes, may take from its global reserve
// (fs/btrfs/inode.c, btrfs_start_transaction_fallback_global_rsv).

#include <fcntl.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/fsync_facts.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

class FullDiskUnlinkFactsTest : public FailingDiskTest {};

constexpr mode_t kFileMode = 0600;
constexpr mode_t kDirectoryMode = 0700;
// chosen: over ext4's room in an inode, under what one block holds.
constexpr size_t kAttributeBytes = 3000;
// chosen: a page, the least that dcfs's cache writes.
constexpr size_t kBlockBytes = 4096;

// A new empty file at `path`.
absl::Status MakeFile(const std::string &path) {
  return BackingOpenat(DirFd::kCwd, path, O_WRONLY | O_CREAT | O_EXCL,
                       kFileMode)
      .status();
}

// The `i`th file that takes metadata space. Its long name fills the
// directory's blocks (ext4 has its inodes since mkfs, so only the names need
// space there).
std::string Filler(const std::string &dir, int i) {
  // chosen: a name is at most 255 bytes (NAME_MAX).
  constexpr size_t kPadding = 240;
  return absl::StrCat(dir, "/", std::string(kPadding, 'n'), i);
}

// Writes to `file` until not one byte more goes into it. Whether any did.
absl::StatusOr<bool> FillData(const FileDescriptor &file) {
  // chosen: a megabyte, halved as the space runs out.
  constexpr size_t kChunk = size_t{1} << 20;
  bool took = false;
  std::string chunk(kChunk, 'f');
  while (!chunk.empty()) {
    absl::Status wrote =
        BackingWrite(file, chunk.data(), chunk.size()).status();
    if (wrote.ok()) {
      took = true;
      continue;
    }
    if (StatusToErrno(wrote) != ENOSPC) return wrote;
    chunk.resize(chunk.size() / 2);
  }
  return took;
}

// Makes the Fillers in `dir` from the `made`th on, each with an extended
// attribute while there is space for one, until not even an empty file can be
// made. How many there are then.
absl::StatusOr<int> FillMetadata(const std::string &dir, int made) {
  std::vector<uint8_t> value(kAttributeBytes);
  while (true) {
    std::string path = Filler(dir, made);
    absl::Status file = MakeFile(path);
    if (StatusToErrno(file) == ENOSPC) return made;
    RETURN_IF_ERROR(file);
    ++made;
    absl::Status attribute = BackingSetxattr(path, "trusted.fill", value, 0);
    if (!attribute.ok() && StatusToErrno(attribute) != ENOSPC) return attribute;
  }
}

// Takes all space of the filesystem of `root`, whose path is `dir`, for this
// caller, who is root as dcfs is, so ext4's reserved blocks too: first data,
// then metadata, for which btrfs has space of its own. Each round is written
// out, which gives back what was reserved and not used, until one takes
// nothing. Returns how many files it made: that number's Filler is the one that
// found no space.
absl::StatusOr<int> Fill(const std::string &dir, const FileDescriptor &root) {
  ASSIGN_OR_RETURN(FileDescriptor big,
                   BackingOpenat(DirFd::kCwd, absl::StrCat(dir, "/big"),
                                 O_WRONLY | O_CREAT | O_EXCL, kFileMode));
  int made = 0;
  while (true) {
    ASSIGN_OR_RETURN(bool took_data, FillData(big));
    ASSIGN_OR_RETURN(int made_now, FillMetadata(dir, made));
    RETURN_IF_ERROR(BackingSyncfs(root));
    if (!took_data && made_now == made) return made;
    made = made_now;
  }
}

// Gives the space back to the tests after this one, which share the disk.
absl::Status Empty(const std::string &dir, int files) {
  RETURN_IF_ERROR(BackingUnlinkat(DirFd::kCwd, absl::StrCat(dir, "/big"), 0));
  for (int i = 0; i < files; ++i) {
    RETURN_IF_ERROR(BackingUnlinkat(DirFd::kCwd, Filler(dir, i), 0));
  }
  return absl::OkStatus();
}

TEST_F(FullDiskUnlinkFactsTest, ARemovalWorksAndOutlivesAPowerCut) {
  ASSERT_OK_AND_ASSIGN(std::string fs, VariantFilesystem());
  ASSERT_THAT(Mount(fs, MountOptions(fs)), IsOk());
  std::string dir = absl::StrCat(mount_point_, "/full");
  std::string mark = absl::StrCat(dir, "/mark");
  std::string later = absl::StrCat(dir, "/later");
  int files = 0;
  {
    ASSERT_THAT(BackingMkdirat(DirFd::kCwd, dir, kDirectoryMode), IsOk());
    ASSERT_THAT(MakeFile(mark), IsOk());
    ASSERT_THAT(MakeFile(later), IsOk());
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor held,
        BackingOpenat(DirFd::kCwd, dir, O_RDONLY | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(files, Fill(dir, held));
    // Full for root: neither a block of data nor an empty file.
    {
      ASSERT_OK_AND_ASSIGN(FileDescriptor big,
                           BackingOpenat(DirFd::kCwd, absl::StrCat(dir, "/big"),
                                         O_WRONLY | O_APPEND));
      std::string block(kBlockBytes, 'f');
      ASSERT_EQ(Result(BackingWrite(big, block.data(), block.size()).status()),
                "ENOSPC");
    }
    ASSERT_EQ(Result(MakeFile(Filler(dir, files))), "ENOSPC");

    EXPECT_EQ(Result(BackingUnlinkat(DirFd::kCwd, mark, 0)), "ok");
    EXPECT_EQ(Result(BackingFsync(held)), "ok");
    // The control: nothing made this one durable, so the cut takes it back.
    ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, later, 0), IsOk());
    ASSERT_THAT(DropWrites(), IsOk());
  }
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(Works(), IsOk());
  ASSERT_THAT(Mount(fs, MountOptions(fs)), IsOk());
  std::string of_mark = Result(BackingFstatat(DirFd::kCwd, mark, 0).status());
  std::string of_later = Result(BackingFstatat(DirFd::kCwd, later, 0).status());
  EXPECT_THAT(Empty(dir, files), IsOk());
  ASSERT_THAT(Unmount(), IsOk());
  EXPECT_EQ(of_mark, "ENOENT");
  EXPECT_EQ(of_later, "ok");
}

}  // namespace
}  // namespace dcfs
