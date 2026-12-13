// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Count rules: docs/plan/notes/sync-point-counts-2026-11-07.md, sections 1
// and 4.
#ifndef TEST_QEMU_GUEST_SYNC_POINT_COUNTS_H_
#define TEST_QEMU_GUEST_SYNC_POINT_COUNTS_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs::testonly {

struct SyncBio {
  uint64_t data_sectors = 0;
  uint64_t meta_sectors = 0;
  uint64_t meta_bios = 0;
  uint64_t preflush = 0;
  uint64_t fua = 0;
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
enum class SyncArm { kFsync, kSyncfs, kCommit };

// The kprobe_events events the benchmark registers for the btrfs counts the
// guest kernel's static tracepoints lack (it has no btrfs_sync_log_enter and
// its btrfs_transaction_commit carries no state; Linux v6.18,
// docs/plan/notes/sync-point-cost-2026-11-10.md): one entry hit of
// kBtrfsLogProbe per log-tree sync, one kBtrfsCommitProbe return per
// btrfs_commit_transaction, whose zero returns are the completed commits.
inline constexpr std::string_view kBtrfsLogProbe = "sp_sync_log";
inline constexpr std::string_view kBtrfsCommitProbe = "sp_commit";

struct SyncCounts {
  SyncBio bios;
  uint64_t pages = 0;
  uint64_t commits = 0;
  uint64_t tails = 0;
  uint64_t forces = 0;
  uint64_t log_syncs = 0;
  uint64_t transaction_events = 0;
  uint64_t full_commits = 0;
};

struct SyncCase {
  SyncFilesystem filesystem;
  int directories;
  int client_pages;
  SyncArm arm;
  bool unlink_rename;
};

// The matrix cells that tripped a fail-closed check, judged against the cells
// known to trip: OK if they are the same cells (in any order), else a
// FailedPrecondition naming each cell that is not in `expected` and each that
// is in `expected` and did not trip.
absl::Status JudgeTrippedCells(const std::vector<std::string> &tripped,
                               const std::vector<std::string> &expected);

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

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_GUEST_SYNC_POINT_COUNTS_H_
