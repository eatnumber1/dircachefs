// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A held descriptor makes fstat and statx free of block I/O, pinned.
//
// While a process holds a descriptor on a file, fstat(2) and statx(2) on it
// read nothing from the disk, on ext4, xfs and btrfs, with the caches dropped:
// dcfs's stats of recently written files answered from a held descriptor
// rest on it. An O_PATH descriptor counts as much as an
// open one. Why, in the source (Linux v6.12; Linux v6.18 and Linux v7.3-rc7
// have the same shape in these functions):
//   - The descriptor holds a reference on the file's dentry and so on its
//     inode. fs/open.c:do_dentry_open does path_get(&f->f_path) for every
//     file, FMODE_PATH ones too (it returns right after, for those). A dentry
//     with a reference is not unused, so the dentry shrinker leaves it and its
//     parents; the inode it names keeps its i_count, and
//     fs/inode.c:evict_inodes and invalidate_inodes skip an inode with
//     i_count, so drop_caches cannot evict it, and its last iput
//     (fs/inode.c:iput) is the descriptor's close.
//   - fstat(2) is vfs_fstat, vfs_getattr on the file's own path: no lookup.
//     fs/stat.c:vfs_getattr_nosec calls the inode's getattr, which fills the
//     answer from the in-memory inode: fs/stat.c:generic_fillattr copies
//     i_mode, i_uid, i_size, the timestamps and the rest.
//     fs/ext4/inode.c:ext4_getattr adds the creation time from the in-memory
//     ext4_inode_info and calls generic_fillattr;
//     fs/xfs/xfs_iops.c:xfs_vn_getattr takes the inode's lock and does the
//     same from the in-core xfs_inode (its buftarg is only the direct I/O
//     alignment, a pointer); fs/btrfs/inode.c:btrfs_getattr copies the
//     in-memory btrfs_inode's otime and flags and calls generic_fillattr.
//     None of them reads the inode table, an inode record or a b-tree.
//
// This is a fact about the backing file system, so the case runs on the test's
// own disk with no dcfs: a mount adds nothing to what the held descriptor
// pins.
//
// On btrfs the case runs only where drop_caches evicts btrfs metadata (the
// need drop_caches_evicts_btrfs_metadata; before Linux 6.16 it frees none:
// kernel_facts_btrfs_drop_caches_test), because elsewhere nothing is dropped
// and a held descriptor would prove nothing. So btrfs is pinned on 6.18 and
// 7.3 only, not on 6.12; ext4 and xfs on all three.
//
// Each count is of read requests from the cost cgroup, the test's own tasks
// (CostCgroupReadRequests), after DropCachesQuiesced, so that the kernel's
// own readers and xfs's deferred inode work are not in the window. The
// verdict is a count of requests, never a time. The controls show that the
// counter sees a read at all, and that the same stat of a file with no held
// descriptor is not answered from memory.
//
// Not applied: memory pressure. kernel_facts_test.cc's environment fails its
// run if the kernel reclaimed any memory in it, and the same bar holds for the
// kernel facts: a case that forces reclaim is not one. The pin is the
// reference count, which reclaim honours exactly as drop_caches does: both the
// shrinker and evict_inodes skip an inode and a dentry that has a reference.

#include <fcntl.h>
#include <linux/stat.h>
// include-cleaner looks for RENAME_* in <stdio.h>, not <cstdio>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdio.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "absl/functional/function_ref.h"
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
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Not;

// The read requests the test's tasks issue to the disk (vdb, where TestTmp()
// is) while `fn` runs, after the caches are dropped.
absl::StatusOr<uint64_t> ReadsAfterDrop(absl::FunctionRef<absl::Status()> fn) {
  RETURN_IF_ERROR(DropCachesQuiesced(TestTmp()));
  ASSIGN_OR_RETURN(uint64_t before, CostCgroupReadRequests("vdb"));
  RETURN_IF_ERROR(fn());
  ASSIGN_OR_RETURN(uint64_t after, CostCgroupReadRequests("vdb"));
  return after - before;
}

// A file at `path` of `bytes` bytes, written and fsynced, then closed.
absl::Status MakeSyncedFile(std::string_view path, size_t bytes) {
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      BackingOpenat(DirFd::kCwd, path, O_CREAT | O_EXCL | O_WRONLY, 0600));
  std::string data(bytes, 'h');
  ASSIGN_OR_RETURN(size_t written, BackingWrite(fd, data.data(), data.size()));
  if (written != data.size()) {
    return absl::DataLossError(absl::StrCat("short write to ", path));
  }
  return BackingFsync(fd);
}

// `rounds` times, an fstat and a statx of `fd`, each of which must say the
// file is `bytes` long.
absl::Status StatRepeatedly(const FileDescriptor &fd, int rounds,
                            uint64_t bytes) {
  for (int i = 0; i < rounds; ++i) {
    ASSIGN_OR_RETURN(struct stat st, BackingFstat(fd));
    ASSIGN_OR_RETURN(
        struct statx sx,
        BackingStatx(fd, "", AT_EMPTY_PATH, STATX_BASIC_STATS | STATX_BTIME));
    if (std::cmp_not_equal(st.st_size, bytes) ||
        std::cmp_not_equal(sx.stx_size, bytes)) {
      return absl::InternalError("a stat gave the wrong size");
    }
  }
  return absl::OkStatus();
}

// A directory removed while a descriptor on it is held: getdents64 of it gives
// neither "." and ".." nor an end, but ENOENT (fs/readdir.c:iterate_dir).
TEST(HeldDescriptorFactsTest, AHeldDirectoryThatWasRemovedIsENOENT) {
  std::string dir = absl::StrCat(TestTmp(), "/removed");
  ASSERT_THAT(Mkdir(dir), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       BackingOpenat(DirFd::kCwd, dir, O_RDONLY | O_DIRECTORY));
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, dir, AT_REMOVEDIR), IsOk());
  // chosen: room for a record; the call fails before it writes any.
  constexpr size_t kRecordBytes = 1024;
  std::array<char, kRecordBytes> records = {};
  EXPECT_EQ(
      StatusToErrno(
          BackingGetdents64(held, records.data(), records.size()).status()),
      ENOENT);
}

// A directory's link count tells one that was removed from one that was moved,
// by a descriptor held on it: 0 after an rmdir or a rename over it, and never 0
// while it has a name, wherever that is. dcfs tells by it whether a directory
// below a name of dcfs.mountpoints is gone (row F3232).
TEST(HeldDescriptorFactsTest, OnlyARemovedDirectorysLinkCountIsZero) {
  std::string top = absl::StrCat(TestTmp(), "/link_counts");
  ASSERT_THAT(Mkdir(top), IsOk());
  auto held = [&](std::string_view name) {
    std::string dir = absl::StrCat(top, "/", name);
    EXPECT_THAT(Mkdir(dir), IsOk());
    return BackingOpenat(DirFd::kCwd, dir, O_PATH | O_DIRECTORY);
  };
  ASSERT_OK_AND_ASSIGN(FileDescriptor removed, held("removed"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor replaced, held("replaced"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor moved, held("moved"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor exchanged, held("exchanged"));
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, top + "/removed", AT_REMOVEDIR),
              IsOk());
  ASSERT_THAT(BackingRenameat2(DirFd::kCwd, top + "/exchanged", DirFd::kCwd,
                               top + "/replaced", RENAME_EXCHANGE),
              IsOk());
  ASSERT_THAT(BackingRenameat2(DirFd::kCwd, top + "/moved", DirFd::kCwd,
                               top + "/exchanged", 0),
              IsOk());
  auto links = [](const FileDescriptor &fd) -> absl::StatusOr<uint32_t> {
    ASSIGN_OR_RETURN(struct statx stx,
                     BackingStatx(fd, "", AT_EMPTY_PATH, STATX_NLINK));
    return stx.stx_nlink;
  };
  EXPECT_THAT(links(removed), IsOkAndHolds(0U));
  EXPECT_THAT(links(replaced), IsOkAndHolds(0U));
  EXPECT_THAT(links(moved), IsOkAndHolds(Not(0U)));
  EXPECT_THAT(links(exchanged), IsOkAndHolds(Not(0U)));
}

TEST(HeldDescriptorFactsTest, FstatAndStatxOfAHeldFileReadNothing) {
  std::string dir = absl::StrCat(TestTmp(), "/held_fd_stat");
  // chosen: one 4 KiB block of data per file; each held file and each control
  // in a directory of its own, so that no stat shares an inode record with
  // another on the way (an inode table block holds many).
  constexpr size_t kBytes = 4096;
  ASSERT_THAT(Mkdir(dir), IsOk());
  for (std::string_view name : {"held", "cold_stat", "cold_data"}) {
    ASSERT_THAT(Mkdir(absl::StrCat(dir, "/", name, "_dir")), IsOk());
  }
  std::string held_path = absl::StrCat(dir, "/held_dir/f");
  std::string data_path = absl::StrCat(dir, "/cold_data_dir/f");
  // chosen: names enough to fill several 16 KiB btrfs leaves (each file is an
  // inode item, an inode ref, a dir item and a dir index), so that the file
  // stat'ed last is in a leaf the mount and the earlier files did not read
  // (as in SubvolFactsTest, kernel_facts_btrfs_subvol_test.cc); ext4 and xfs
  // need only a file of their own in a directory of its own.
  constexpr int kPaddingFiles = 400;
  std::string stat_path = absl::StrCat(dir, "/cold_stat_dir/last");
  for (int i = 0; i < kPaddingFiles; ++i) {
    ASSERT_THAT(WriteFile(absl::StrCat(dir, "/cold_stat_dir/f", i)), IsOk());
  }
  for (const std::string &path : {held_path, data_path, stat_path}) {
    ASSERT_THAT(MakeSyncedFile(path, kBytes), IsOk());
  }
  // One descriptor of each kind on the same file, the others closed.
  ASSERT_OK_AND_ASSIGN(FileDescriptor path_fd,
                       BackingOpenat(DirFd::kCwd, held_path, O_PATH));
  ASSERT_OK_AND_ASSIGN(FileDescriptor read_fd,
                       BackingOpenat(DirFd::kCwd, held_path, O_RDONLY));

  // chosen: 1000 rounds, many times what a single stat could hide in.
  constexpr int kRounds = 1000;
  EXPECT_THAT(ReadsAfterDrop([&]() -> absl::Status {
                RETURN_IF_ERROR(StatRepeatedly(path_fd, kRounds, kBytes));
                return StatRepeatedly(read_fd, kRounds, kBytes);
              }),
              IsOkAndHolds(0u));

  // Control: the counter sees a read: the data of a file, its pages dropped.
  EXPECT_THAT(ReadsAfterDrop([&]() -> absl::Status {
                ASSIGN_OR_RETURN(
                    FileDescriptor fd,
                    BackingOpenat(DirFd::kCwd, data_path, O_RDONLY));
                std::string buf(kBytes, '\0');
                return BackingRead(fd, buf.data(), buf.size()).status();
              }),
              IsOkAndHolds(Not(0u)))
      << "the counter is blind";
  // Control: the same stat of a file nobody holds, after the drop, is not
  // answered from memory, so it is the descriptor that makes the difference.
  // What it reads, inferred from the layout and not watched: on ext4 and xfs
  // the directory's blocks (a lookup among 400 entries) and the inode's
  // cluster or table block, on btrfs a leaf; xfs read 4 requests on every
  // kernel. A flake here starts with xfs's buffer cache (the buftarg LRU)
  // keeping the cluster across the drops.
  EXPECT_THAT(ReadsAfterDrop([&]() -> absl::Status {
                return BackingFstatat(DirFd::kCwd, stat_path).status();
              }),
              IsOkAndHolds(Not(0u)));
}

}  // namespace
}  // namespace dcfs
