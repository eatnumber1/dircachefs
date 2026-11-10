// SPDX-License-Identifier: MIT
#include "test/qemu/guest/sync_point_counts.h"

#include <string_view>
#include <tuple>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/status.h"

namespace dcfs::testonly {
namespace {
absl::StatusOr<uint64_t> Wrote(std::string_view payload) {
  for (std::string_view word : absl::StrSplit(payload, ' ')) {
    if (!word.starts_with("wrote=")) continue;
    uint64_t result = 0;
    if (absl::SimpleAtoi(word.substr(6), &result)) return result;
  }
  return InvalidArgumentErrorBuilder() << "missing/invalid wrote: " << payload;
}
}  // namespace

absl::StatusOr<SyncCounts> ParseSyncTrace(std::string_view trace,
                                        const SyncCase &spec,
                                        std::string_view bdi, int pid) {
  SyncCounts counts;
  bool begun = false;
  bool ended = false;
  bool first_done = false;
  int line_number = 0;
  for (std::string_view line : absl::StrSplit(trace, '\n')) {
    ++line_number;
    if (line.empty() || line.starts_with("#")) continue;
    auto fail = [&](std::string_view reason) -> absl::Status {
      return FailedPreconditionErrorBuilder() << reason << " at trace line "
          << line_number << ": " << line;
    };
    size_t separator = line.find(": ");
    if (separator == std::string_view::npos) {
      return InvalidArgumentErrorBuilder() << "trace header at line " << line_number;
    }
    std::string_view rest = line.substr(separator + 2);
    size_t event_end = rest.find(": ");
    if (event_end == std::string_view::npos) {
      return InvalidArgumentErrorBuilder() << "trace event at line " << line_number;
    }
    std::string_view event = rest.substr(0, event_end);
    std::string_view payload = rest.substr(event_end + 2);
    if (event == "tracing_mark_write") {
      if (payload == "sync_begin" && !begun && !ended) {
        begun = true;
      } else if (payload == "first_done" && begun && !ended && !first_done) {
        first_done = true;
      } else if (payload == "sync_end" && begun && !ended) {
        ended = true;
      } else {
        return fail("invalid window marker");
      }
      continue;
    }
    if (ended) return fail("event after window");
    bool wb = payload.starts_with(absl::StrCat("bdi ", bdi, ":"));
    bool bio = event == "block_bio_queue";
    bool commit = event == "jbd2_start_commit";
    bool transaction = event == "btrfs_transaction_commit";
    uint64_t wrote = 0;
    if (event == "writeback_single_inode" && wb) {
      ASSIGN_OR_RETURN(wrote, Wrote(payload));
    }
    SyncBio delta;
    if (bio) {
      ASSIGN_OR_RETURN(delta, ParseSyncBio(payload));
    }
    if (!begun) {
      if ((bio && absl::StrContains(payload, 'W')) || commit || transaction ||
          event == "xlog_iclog_write" || wrote != 0) return fail("pre-sync leakage");
      continue;
    }
    if (bio && (absl::StrContains(payload, "[ext4lazyinit]") ||
                absl::StrContains(payload, "[xfsaild/") ||
                absl::StrContains(payload, "[btrfs-transacti]") ||
                absl::StrContains(payload, "[btrfs-cleaner]"))) {
      return fail("background kthread");
    }
    if (event == "workqueue_execute_start") {
      for (std::string_view symbol : {
               "ext4_discard_work", "update_super_work", "xfs_log_worker",
               "xfs_reclaim_worker", "xfs_blockgc_worker", "xfs_inodegc_worker",
               "btrfs_discard_workfn", "btrfs_async_reclaim_metadata_space",
               "btrfs_async_reclaim_data_space", "btrfs_preempt_reclaim_metadata_space"}) {
        if (absl::StrContains(payload, symbol)) return fail("background workqueue");
      }
      if (!spec.syncfs && (absl::StrContains(payload, "ext4_end_io_rsv_work") ||
                           absl::StrContains(payload, "xfs_end_io"))) {
        return fail("directory fsync completion conversion");
      }
    }
    if (event == "xfs_blockgc_worker" || event == "xfs_inodegc_worker") {
      return fail("xfs background worker");
    }
    if (!spec.syncfs && event == "btrfs_work_sched" &&
        absl::StrContains(payload, "finish_ordered_fn")) {
      return fail("directory fsync ordered completion");
    }
    if (event == "writeback_start" && wb &&
        (!spec.syncfs || !absl::StrContains(payload, "reason=sync "))) {
      return fail("unexpected backing writeback_start");
    }
    if (!spec.syncfs && wrote != 0) return fail("directory fsync client writeback");
    if (first_done && spec.filesystem != SyncFilesystem::kBtrfs &&
        (bio || commit || event == "xfs_log_force")) {
      return fail("I/O after first directory fsync");
    }
    counts.pages += wrote;
    counts.bios.data_sectors += delta.data_sectors;
    counts.bios.meta_sectors += delta.meta_sectors;
    counts.bios.meta_bios += delta.meta_bios;
    counts.bios.preflush += delta.preflush;
    counts.bios.fua += delta.fua;
    counts.commits += commit;
    counts.tails += event == "jbd2_update_log_tail";
    counts.forces += event == "xfs_log_force";
    counts.log_syncs += event == "btrfs_sync_log_enter";
    if (transaction) {
      if (!spec.syncfs) {
        if (!spec.unlink_rename) return fail("creates-only full transaction");
        size_t cpu = line.find(" [");
        if (cpu == std::string_view::npos ||
            !absl::StripAsciiWhitespace(line.substr(0, cpu))
                 .ends_with(absl::StrCat("-", pid))) {
          return fail("transaction not owned by benchmark");
        }
      }
      ++counts.transaction_events;
      // include/trace/events/btrfs.h:btrfs_transaction_commit prints the
      // symbolic state (Linux v7.3-rc7); do not copy its enum's numeric value.
      counts.full_commits += absl::StrContains(payload, "(COMPLETED)");
    }
  }
  if (!begun || !ended) {
    return InvalidArgumentErrorBuilder() << "missing sync window";
  }
  RETURN_IF_ERROR(CheckSyncCounts(spec, counts));
  return counts;
}
absl::StatusOr<SyncBio> ParseSyncBio(std::string_view payload) {
  std::vector<std::string_view> words =
      absl::StrSplit(payload, absl::ByAsciiWhitespace(), absl::SkipEmpty());
  uint64_t sector = 0;
  uint64_t sectors = 0;
  if (words.size() != 6 || words[3] != "+" ||
      !absl::SimpleAtoi(words[2], &sector) ||
      !absl::SimpleAtoi(words[4], &sectors) ||
      !words[5].starts_with("[") || !words[5].ends_with("]")) {
    return InvalidArgumentErrorBuilder() << "malformed bio: " << payload;
  }
  SyncBio result;
  size_t write = words[1].find('W');
  if (write == std::string_view::npos) return result;
  result.preflush = absl::StrContains(words[1].substr(0, write), 'F');
  result.fua = absl::StrContains(words[1].substr(write + 1), 'F');
  if (absl::StrContains(words[1], 'M')) {
    result.meta_bios = 1;
    result.meta_sectors = sectors;
  } else {
    result.data_sectors = sectors;
  }
  return result;
}

absl::Status CheckSyncCounts(const SyncCase &spec, const SyncCounts &c) {
  // All expected values and the sole reported-count bound: note sections 1.4,
  // 4.2 and 4.3 (docs/plan/notes/sync-point-counts-2026-11-07.md).
  uint64_t pages = spec.syncfs ? spec.client_pages : 0;
  if (c.pages != pages || c.bios.data_sectors != 8 * pages) {
    return FailedPreconditionErrorBuilder() << "client writeback: pages="
        << c.pages << " sectors=" << c.bios.data_sectors << " expected pages="
        << pages;
  }
  switch (spec.filesystem) {
    case SyncFilesystem::kExt4:
      if (c.commits != 1 || c.tails > 1) {
        return FailedPreconditionErrorBuilder() << "ext4 commit/tail count: "
            << c.commits << "/" << c.tails;
      }
      if (c.bios.fua != 1 + c.tails) {
        return FailedPreconditionErrorBuilder() << "ext4 FUA count=" << c.bios.fua;
      }
      if (c.bios.preflush < 1 || c.bios.preflush > (spec.syncfs ? 3 : 1)) {
        return FailedPreconditionErrorBuilder() << "ext4 preflush bound: "
            << c.bios.preflush;
      }
      break;
    case SyncFilesystem::kXfs:
      if (c.forces != 2 || c.bios.fua != 1 || c.bios.preflush < 1 ||
          c.bios.preflush > 2) {
        return FailedPreconditionErrorBuilder() << "xfs force/barrier counts: "
            << c.forces << "/" << c.bios.fua << "/" << c.bios.preflush;
      }
      break;
    case SyncFilesystem::kBtrfs:
      if (spec.syncfs || spec.unlink_rename) {
        if (c.full_commits != 1 || c.transaction_events != 6 ||
            c.bios.preflush != 1 || c.bios.fua != 1 || c.log_syncs != 0) {
          return FailedPreconditionErrorBuilder() << "btrfs full-commit counts: "
              << c.full_commits << "/" << c.transaction_events << "/"
              << c.bios.preflush << "/" << c.bios.fua << "/" << c.log_syncs;
        }
      } else if (c.full_commits != 0 || c.transaction_events != 0 ||
                 c.log_syncs != static_cast<uint64_t>(spec.directories) ||
                 c.bios.preflush != c.log_syncs || c.bios.fua != c.log_syncs) {
        return FailedPreconditionErrorBuilder() << "btrfs tree-log counts: "
            << c.log_syncs << "/" << c.full_commits << "/"
            << c.transaction_events << "/" << c.bios.preflush << "/" << c.bios.fua;
      }
      break;
  }
  return absl::OkStatus();
}

absl::Status EqualExactSyncCounts(const SyncCase &spec, const SyncCounts &a,
                                 const SyncCounts &b) {
  auto exact = [&](const SyncCounts &c) {
    return std::make_tuple(c.bios.data_sectors, c.pages, c.commits, c.tails,
                          c.forces, c.log_syncs, c.transaction_events,
                          c.full_commits, c.bios.fua,
                          spec.syncfs && spec.filesystem == SyncFilesystem::kExt4
                              ? 0 : c.bios.preflush);
  };
  if (exact(a) != exact(b)) {
    return FailedPreconditionErrorBuilder() << "two-run exact-count mismatch";
  }
  return absl::OkStatus();
}
}  // namespace dcfs::testonly
