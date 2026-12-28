// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What an append to an ext4 file makes durable under the calls of the sync
// timer's step 2 (docs/plan/notes/sync-timer-design-2026-12-23.md): a
// sync_file_range(WAIT_BEFORE | WRITE | WAIT_AFTER) of the written file, then
// ONE fsync of the root directory, which the append did not change.
//
// The fact dcfs relies on: when that fsync returns, the file's new size and
// the blocks it holds are in a committed transaction, so a power cut right
// then keeps them, and the bytes. The source argument, for every interleaving
// (Linux v6.12, v6.18 and v7.3-rc7 read alike):
// - fs/ext4/fsync.c:ext4_sync_file reaches ext4_fsync_journal, which for a
//   file that is not regular (the directory) returns ext4_force_commit with
//   no look at the directory's own transaction: jbd2_journal_force_commit
//   (fs/jbd2/journal.c:__jbd2_journal_force_commit) commits the running
//   transaction, or waits for the committing one.
// - The blocks and i_disksize of an append that allocates are set in
//   ext4_do_writepages' handle (fs/ext4/inode.c:mpage_map_and_submit_extent,
//   update_disksize), which is stopped before the write phase returns. With
//   dioread_nolock (the default) the unwritten extents are converted in the
//   io_end's reserved handle, which fs/ext4/page-io.c:ext4_end_io_end starts
//   and stops BEFORE ext4_release_io_end ends the page's writeback
//   (ext4_finish_bio): the wait after the write is over only when the
//   conversion is in a transaction. With dioread_lock the extents are
//   written at once and the commit orders the data (ordered mode).
// The control is the same append without the fsync of the root: the cut then
// loses the size. The disk is dm-flakey (guest/fault_disk.h), which drops
// the writes made after the switch: it keeps every write that completed, so
// it models no volatile cache, and cannot show a missing flush (an append
// that only grows a file inside its last block, whose transaction committed
// before the write-back, has no transaction left for the fsync to commit).
// What the cut shows, and what it does not: the switch waits for every bio in
// flight (drivers/md/dm.c:__dm_suspend), so a kept size shows that the commit
// was asked for before the call returned, not that jbd2_end_commit had come
// when it returned. That fsync waits for the commit is the source's
// (__jbd2_journal_force_commit ends in jbd2_log_wait_commit); no test here
// reads the trace to show it.
// The scope is metadata: bytes overwritten in place need not be durable.
//
// What is written between the two calls is in neither (row F3233). With delayed
// allocation the write puts the new mtime in the transaction (ext4_write_checks
// calls file_modified, whose ext4_dirty_inode logs the inode), but its new
// blocks and the size they bring wait for a write-back that may allocate; the
// one a commit does may not (ext4_normal_submit_inode_data_buffers, `can_map`).
// So the disk has a size from before the write and a time from after it.

#include <fcntl.h>

#include <cstddef>
#include <ctime>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/fsync_facts.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

// The sizes of the appended file: one that starts empty, and one whose last
// block has room.
constexpr size_t kEmpty = 0;
constexpr size_t kPartOfABlock = 100;
// An append that needs a new block, and one that stays in the last block: its
// size joins a transaction at the write itself, and the write-back maps
// nothing (fs/ext4/inode.c:ext4_da_do_write_end).
constexpr size_t kAcrossBlocks = 5000;
constexpr size_t kInsideTheBlock = 50;
// Blocks of 4 KiB or less, all full: a write after them needs blocks of its
// own.
constexpr size_t kWholeBlocks = 8192;

enum class Journal { kDioreadNolock, kDioreadLock };

// Commits only when asked, as kernel_facts_sync_calls_test mounts it.
std::string Options(Journal journal) {
  return absl::StrCat("commit=2147483", journal == Journal::kDioreadLock
                                            ? ",nodioread_nolock"
                                            : ",dioread_nolock");
}

class AppendFactsTest : public FailingDiskTest {
 protected:
  void SetUp() override {
    // No kernel writeback of its own: only the calls under test write.
    ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
    quiet_ = std::make_unique<QuietWriteback>(std::move(quiet));
    ASSERT_NO_FATAL_FAILURE(FailingDiskTest::SetUp());
    // Pin leaves one: on 6.12 a disk with no share has its dirty pages written
    // whenever a flusher wakes, and the boot gave none to this new disk.
    ASSERT_THAT(ReserveDiskWriteback(), IsOk());
  }

  void TearDown() override {
    root_ = FileDescriptor();
    if (mounted_) EXPECT_THAT(Unmount(), IsOk());
    mounted_ = false;
    FailingDiskTest::TearDown();
  }

  // The disk keeps what it has now, and is mounted again.
  void CutThePower(Journal journal) {
    ASSERT_THAT(DropWrites(), IsOk());
    root_ = FileDescriptor();
    mounted_ = false;
    ASSERT_THAT(Unmount(), IsOk());
    ASSERT_THAT(Works(), IsOk());
    ASSERT_THAT(Mount("ext4", Options(journal)), IsOk());
    mounted_ = true;
  }

  // A file of `before` bytes, durable, and an append of `appended_bytes` to
  // it, then the root's fsync if `with_root_fsync`, then the cut. The disk must
  // hold the whole file after it with the fsync, and the file as it was
  // without.
  void Check(Journal journal, size_t before, size_t appended_bytes,
             bool with_root_fsync) {
    size_t expected_size = before + (with_root_fsync ? appended_bytes : 0);
    ASSERT_THAT(Mount("ext4", Options(journal)), IsOk());
    mounted_ = true;
    ASSERT_OK_AND_ASSIGN(root_,
                         BackingOpenat(DirFd::kCwd, mount_point_, O_DIRECTORY));
    // The disk is the guest's, formatted once: each case has a file of its own.
    std::string path = absl::StrCat(mount_point_, "/file-", ++cases_);
    {
      ASSERT_OK_AND_ASSIGN(
          FileDescriptor file,
          BackingOpenat(DirFd::kCwd, path, O_CREAT | O_WRONLY, 0600));
      std::string old(before, 'o');
      if (before != 0) {
        ASSERT_THAT(BackingPwrite(file, old.data(), old.size(), 0),
                    IsOkAndHolds(before));
      }
      // The file as it was is durable: syncfs commits it and writes its data.
      ASSERT_THAT(BackingSyncfs(root_), IsOk());
      std::string appended(appended_bytes, 'n');
      ASSERT_THAT(BackingPwrite(file, appended.data(), appended.size(),
                                static_cast<off_t>(before)),
                  IsOkAndHolds(appended_bytes));
      ASSERT_THAT(BackingWriteOut(file), IsOk());
    }
    if (with_root_fsync) ASSERT_THAT(BackingFsync(root_), IsOk());
    ASSERT_NO_FATAL_FAILURE(CutThePower(journal));
    {
      ASSERT_OK_AND_ASSIGN(FileDescriptor again,
                           BackingOpenat(DirFd::kCwd, path, O_RDONLY));
      ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(again));
      EXPECT_EQ(static_cast<size_t>(st.st_size), expected_size);
      // Every byte within the size is what was written there.
      std::string held(expected_size, '\0');
      ASSERT_THAT(BackingPread(again, held.data(), held.size(), 0),
                  IsOkAndHolds(expected_size));
      std::string want =
          std::string(before, 'o') + std::string(expected_size - before, 'n');
      EXPECT_EQ(held, want);
    }
    mounted_ = false;
    ASSERT_THAT(Unmount(), IsOk());
  }

  absl_nullable std::unique_ptr<QuietWriteback> quiet_;
  FileDescriptor root_;
  bool mounted_ = false;
  inline static int cases_ = 0;
};

// A write between the two calls: the cut takes its size, though the root's
// fsync came after it, and leaves its mtime. So no stat has ever shown what the
// disk has.
TEST_F(AppendFactsTest, AWriteAfterTheWriteOutIsNotInTheCommit) {
  for (Journal journal : {Journal::kDioreadNolock, Journal::kDioreadLock}) {
    ASSERT_THAT(Mount("ext4", Options(journal)), IsOk());
    mounted_ = true;
    ASSERT_OK_AND_ASSIGN(root_,
                         BackingOpenat(DirFd::kCwd, mount_point_, O_DIRECTORY));
    std::string path = absl::StrCat(mount_point_, "/file-", ++cases_);
    std::string blocks(kWholeBlocks, 'n');
    struct stat shown = {};
    {
      ASSERT_OK_AND_ASSIGN(
          FileDescriptor file,
          BackingOpenat(DirFd::kCwd, path, O_CREAT | O_WRONLY, 0600));
      ASSERT_THAT(BackingPwrite(file, blocks.data(), blocks.size(), 0),
                  IsOkAndHolds(blocks.size()));
      constexpr struct timespec kLongAgo[2] = {{.tv_sec = 1, .tv_nsec = 0},
                                               {.tv_sec = 1, .tv_nsec = 0}};
      ASSERT_THAT(BackingFutimens(file, kLongAgo), IsOk());
      ASSERT_THAT(BackingWriteOut(file), IsOk());
      ASSERT_THAT(BackingPwrite(file, blocks.data(), blocks.size(),
                                static_cast<off_t>(kWholeBlocks)),
                  IsOkAndHolds(blocks.size()));
      ASSERT_OK_AND_ASSIGN(shown, BackingFstat(file));
      ASSERT_EQ(static_cast<size_t>(shown.st_size), 2 * kWholeBlocks);
      ASSERT_NE(shown.st_mtim.tv_sec, kLongAgo[1].tv_sec);
    }
    ASSERT_THAT(BackingFsync(root_), IsOk());
    ASSERT_NO_FATAL_FAILURE(CutThePower(journal));
    {
      ASSERT_OK_AND_ASSIGN(FileDescriptor again,
                           BackingOpenat(DirFd::kCwd, path, O_RDONLY));
      ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(again));
      EXPECT_EQ(static_cast<size_t>(st.st_size), kWholeBlocks);
      EXPECT_EQ(st.st_mtim.tv_sec, shown.st_mtim.tv_sec);
      EXPECT_EQ(st.st_mtim.tv_nsec, shown.st_mtim.tv_nsec);
    }
    mounted_ = false;
    ASSERT_THAT(Unmount(), IsOk());
  }
}

class AppendAcrossTheRootsFsyncTest
    : public AppendFactsTest,
      public testing::WithParamInterface<bedrock::NamedInput<Journal>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(AppendAcrossTheRootsFsyncTest, IsKept) {
  ASSERT_NO_FATAL_FAILURE(Check(GetParam().input, kEmpty, kAcrossBlocks, true));
  ASSERT_NO_FATAL_FAILURE(
      Check(GetParam().input, kPartOfABlock, kAcrossBlocks, true));
  ASSERT_NO_FATAL_FAILURE(
      Check(GetParam().input, kPartOfABlock, kInsideTheBlock, true));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, AppendAcrossTheRootsFsyncTest,
    testing::Values(bedrock::NamedInput<Journal>{"WithDioreadNolock",
                                                 Journal::kDioreadNolock},
                    bedrock::NamedInput<Journal>{"WithDioreadLock",
                                                 Journal::kDioreadLock}),
    bedrock::CaseName());

// The control: the cut takes the append when nothing committed it, so the
// tests above would see a commit that is missing.
TEST_F(AppendFactsTest, WithoutTheRootsFsyncTheAppendIsLost) {
  for (Journal journal : {Journal::kDioreadNolock, Journal::kDioreadLock}) {
    ASSERT_NO_FATAL_FAILURE(Check(journal, kEmpty, kAcrossBlocks, false));
    ASSERT_NO_FATAL_FAILURE(
        Check(journal, kPartOfABlock, kAcrossBlocks, false));
    ASSERT_NO_FATAL_FAILURE(
        Check(journal, kPartOfABlock, kInsideTheBlock, false));
  }
}

}  // namespace
}  // namespace dcfs
