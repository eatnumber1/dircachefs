// SPDX-License-Identifier: MIT
// Count rules: docs/plan/notes/sync-point-counts-2026-11-07.md, sections 1
// and 4.
#ifndef TEST_QEMU_GUEST_SYNC_POINT_COUNTS_H_
#define TEST_QEMU_GUEST_SYNC_POINT_COUNTS_H_

#include <cstdint>
#include <string_view>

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
  bool syncfs;
  bool unlink_rename;
};

absl::Status CheckSyncCounts(const SyncCase &spec, const SyncCounts &counts);
absl::Status EqualExactSyncCounts(const SyncCase &spec, const SyncCounts &a,
                                  const SyncCounts &b);

absl::StatusOr<SyncCounts> ParseSyncTrace(std::string_view trace,
                                          const SyncCase &spec,
                                          std::string_view bdi,
                                          int benchmark_pid);

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_GUEST_SYNC_POINT_COUNTS_H_
