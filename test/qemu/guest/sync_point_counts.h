// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Count rules: docs/plan/notes/sync-point-counts-2026-11-07.md, sections 1
// and 4.
#ifndef TEST_QEMU_GUEST_SYNC_POINT_COUNTS_H_
#define TEST_QEMU_GUEST_SYNC_POINT_COUNTS_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

struct SyncBio {
  uint64_t data_sectors = 0;
  uint64_t meta_sectors = 0;
  uint64_t meta_bios = 0;
  uint64_t preflush = 0;
  uint64_t fua = 0;
  // A read request of the disk: what an fsync by handle of an inode the
  // kernel dropped has to issue.
  uint64_t read_bios = 0;
  uint64_t read_sectors = 0;
  friend bool operator==(const SyncBio &, const SyncBio &) = default;
};

// Parses block_bio_queue's payload after the event name, not disk statistics.
absl::StatusOr<SyncBio> ParseSyncBio(std::string_view payload);

enum class SyncFilesystem { kExt4, kXfs, kBtrfs };

// The sync-point arms the matrix measures
// (docs/plan/notes/sync-point-cost-2026-11-10.md): kFsync is N x
// fsync(dir_fd), kSyncfs is syncfs(backing_fd), and kCommit is
// BTRFS_IOC_START_SYNC followed by BTRFS_IOC_WAIT_SYNC on the backing's
// running btrfs transaction (btrfs only).

// The arms of the sync timer's step 2 (file shapes). kRangeThenRoot: ext4,
// sync_file_range(WAIT_BEFORE|WRITE|WAIT_AFTER) of each written file, then one
// fsync of the root. The btrfs forms end in one more START_SYNC, with no wait
// after it in the product (a commit can fail in a way the pair does not
// report): kFsyncThenCommit is an fsync of each written file, START_SYNC,
// WAIT_SYNC, START_SYNC; kRangeCommitFsyncCommit is the ranges, START_SYNC,
// WAIT_SYNC, an fsync of each file, START_SYNC. kCommit in a file shape (a
// chmod) is START_SYNC, WAIT_SYNC, START_SYNC. The window stays open until the
// last START_SYNC's commit has ended; what it writes is SyncCounts::after.
enum class SyncArm {
  kFsync,
  kSyncfs,
  kCommit,
  kRangeThenRoot,
  kFsyncThenCommit,
  kRangeCommitFsyncCommit
};

// Whether the arm uses BTRFS_IOC_START_SYNC and BTRFS_IOC_WAIT_SYNC, so that
// its commit runs in the btrfs-transacti kthread: btrfs only.
inline bool EndsInBtrfsCommit(SyncArm arm) {
  return arm == SyncArm::kCommit || arm == SyncArm::kFsyncThenCommit ||
         arm == SyncArm::kRangeCommitFsyncCommit;
}

// The kprobe_events events the benchmark registers for the btrfs counts the
// guest kernel's static tracepoints lack (it has no btrfs_sync_log_enter and
// its btrfs_transaction_commit carries no state; Linux v6.18,
// docs/plan/notes/sync-point-cost-2026-11-10.md): one entry hit of
// kBtrfsLogProbe per log-tree sync, one kBtrfsCommitProbe return per
// btrfs_commit_transaction, whose zero returns are the completed commits.
inline constexpr std::string_view kBtrfsLogProbe = "sp_sync_log";
inline constexpr std::string_view kBtrfsCommitProbe = "sp_commit";

struct SyncCounts {
  SyncBio bios = {};
  uint64_t pages = 0;
  uint64_t commits = 0;
  uint64_t tails = 0;
  uint64_t forces = 0;
  uint64_t log_syncs = 0;
  uint64_t transaction_events = 0;
  uint64_t full_commits = 0;
  // What was queued after the sync_last_start marker: the commit the last
  // START_SYNC left running, whose end the window waits for.
  SyncBio after = {};
  uint64_t after_full_commits = 0;
};

// What the change before the sync point is (docs/plan/followups/F2014.tsv).
// kDirectories: `directories` directories with one create each, and a client
// file. kNewFiles: `files` new files of one page each in one directory.
// kChmodFiles: `files` existing files with a mode change and nothing else.
// For the file shapes arm A is an fsync of every changed file (and, after new
// files, of their directory), each file opened by its handle.
enum class SyncShape { kDirectories, kNewFiles, kChmodFiles };

// When the sync point runs. kRightAfter: with the change still in memory.
// kWrittenBack: after the kernel's own writeback and the filesystem's own
// commit, proved by the caller (sync_point_cost_test.cc:Settle).
enum class SyncState { kRightAfter, kWrittenBack };

struct SyncCase {
  SyncFilesystem filesystem = SyncFilesystem::kExt4;
  size_t directories = 0;
  uint64_t client_pages = 0;
  SyncArm arm = SyncArm::kFsync;
  bool unlink_rename = false;
  SyncShape shape = SyncShape::kDirectories;
  SyncState state = SyncState::kRightAfter;
  size_t files = 0;
  // Every inode dropped from memory before the sync point (kWrittenBack only:
  // a changed inode is dirty and cannot be dropped).
  bool drop_inodes = false;
};

// One line of a trace: the event's name and what follows it.
struct TraceLine {
  std::string_view name;
  std::string_view payload;
};
absl::StatusOr<TraceLine> ParseTraceLine(std::string_view line);

// The number after the word `key` of a payload ("tid 7": key "tid").
absl::StatusOr<uint64_t> TraceNumber(std::string_view payload,
                                     std::string_view key);

// The work queued on btrfs's workqueues and not yet ended, from the trace's
// workqueue_queue_work and workqueue_execute_end events: end_bbio_data_write
// ends a page's writeback and only queues the ordered extent's completion
// (fs/btrfs/extent_io.c), which joins its transaction when it runs, so a
// settled btrfs has none queued.
class QueuedWork {
 public:
  void Consume(const TraceLine &event);
  bool Empty() const { return pending_.empty(); }

 private:
  absl::flat_hash_set<std::string> pending_;
};

// The items in xfs's AIL (what is in the log and not yet in its place on the
// disk), from the trace's xfs_ail_insert, xfs_ail_move and xfs_ail_delete
// events: the log worker's xfs_ail_push_all only wakes the thread that writes
// them, and the last item is deleted when its write has ended
// (fs/xfs/xfs_trans_ail.c, Linux v6.12). An item that was there before the
// trace began is not known until it moves.
class AilItems {
 public:
  void Consume(const TraceLine &event);
  size_t Count() const { return items_.size(); }

 private:
  absl::flat_hash_set<std::string> items_;
};

// A drop of every inode frees at least one inode per file the case made:
// `before` and `after` are the kernel's inode counts around it.
absl::Status CheckDropFell(uint64_t before, uint64_t after, uint64_t files);

// What SYNC_SAME says of `runs` runs of `expected`: "yes" or "no" only when all
// are there, else how many.
std::string IdenticalWord(size_t runs, size_t expected, bool same);

absl::Status CheckSyncCounts(const SyncCase &spec, const SyncCounts &counts);
absl::Status EqualExactSyncCounts(const SyncCase &spec, const SyncCounts &a,
                                  const SyncCounts &b);

absl::StatusOr<SyncCounts> ParseSyncTrace(std::string_view trace,
                                          const SyncCase &spec,
                                          std::string_view bdi);

// The BDI name of the disk with major:minor, or the btrfs BDI name
// (the basename of /sys/fs/btrfs/<uuid>/bdi) for btrfs; fails closed if a
// btrfs disk has no BDI under btrfs_sysfs. For btrfs it takes the first
// filesystem there, ignoring major:minor: the guest mounts one btrfs.
absl::StatusOr<std::string> BdiName(
    SyncFilesystem filesystem, unsigned disk_major, unsigned disk_minor,
    std::string_view btrfs_sysfs = "/sys/fs/btrfs");

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_SYNC_POINT_COUNTS_H_
