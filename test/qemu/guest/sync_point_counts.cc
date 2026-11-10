// SPDX-License-Identifier: MIT
#include "test/qemu/guest/sync_point_counts.h"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/status.h"

namespace dcfs::testonly {
namespace {

// Expected counts: docs/plan/notes/sync-point-counts-2026-11-07.md, S1.4.
constexpr uint64_t kSectorsPerPage = 8;
constexpr uint64_t kExt4MaxPreflush = 3;
constexpr uint64_t kXfsForceEvents = 2;
constexpr uint64_t kXfsMaxPreflush = 2;
constexpr uint64_t kTransactionStates = 6;

absl::StatusOr<uint64_t> Wrote(std::string_view payload) {
  for (std::string_view word : absl::StrSplit(payload, ' ')) {
    if (!absl::ConsumePrefix(&word, "wrote=")) continue;
    uint64_t result = 0;
    if (absl::SimpleAtoi(word, &result)) return result;
  }
  return InvalidArgumentErrorBuilder() << "missing/invalid wrote: " << payload;
}

struct Event {
  std::string_view line;
  std::string_view name;
  std::string_view payload;
  uint64_t wrote = 0;
  SyncBio bio;
};

absl::StatusOr<Event> ParseEvent(std::string_view line, std::string_view bdi) {
  std::string_view separator = ": ";
  size_t header_end = line.find(separator);
  if (header_end == std::string_view::npos) {
    return InvalidArgumentErrorBuilder() << "trace header";
  }
  std::string_view rest = line.substr(header_end + separator.size());
  size_t name_end = rest.find(separator);
  if (name_end == std::string_view::npos) {
    return InvalidArgumentErrorBuilder() << "trace event";
  }
  Event event{.line = line,
              .name = rest.substr(0, name_end),
              .payload = rest.substr(name_end + separator.size())};
  if (event.name == "writeback_single_inode" &&
      event.payload.starts_with(absl::StrCat("bdi ", bdi, ":"))) {
    ASSIGN_OR_RETURN(event.wrote, Wrote(event.payload));
  }
  if (event.name == "block_bio_queue") {
    ASSIGN_OR_RETURN(event.bio, ParseSyncBio(event.payload));
  }
  return event;
}

absl::Status CheckSetup(const Event &event) {
  bool write =
      event.name == "block_bio_queue" && absl::StrContains(event.payload, 'W');
  if (write || event.wrote != 0 || event.name == "jbd2_start_commit" ||
      event.name == "btrfs_transaction_commit" ||
      event.name == "xlog_iclog_write") {
    return FailedPreconditionErrorBuilder() << "pre-sync leakage";
  }
  return absl::OkStatus();
}

absl::Status CheckWorker(const Event &event, const SyncCase &spec) {
  if (event.name != "workqueue_execute_start") return absl::OkStatus();
  for (std::string_view symbol :
       {"ext4_discard_work", "update_super_work", "xfs_log_worker",
        "xfs_reclaim_worker", "xfs_blockgc_worker", "xfs_inodegc_worker",
        "btrfs_discard_workfn", "btrfs_async_reclaim_metadata_space",
        "btrfs_async_reclaim_data_space",
        "btrfs_preempt_reclaim_metadata_space"}) {
    if (absl::StrContains(event.payload, symbol)) {
      return FailedPreconditionErrorBuilder() << "background workqueue";
    }
  }
  if (!spec.syncfs &&
      (absl::StrContains(event.payload, "ext4_end_io_rsv_work") ||
       absl::StrContains(event.payload, "xfs_end_io"))) {
    return FailedPreconditionErrorBuilder()
           << "directory fsync completion conversion";
  }
  return absl::OkStatus();
}

absl::Status CheckBackground(const Event &event) {
  if (event.name == "block_bio_queue") {
    for (std::string_view thread : {"[ext4lazyinit]", "[xfsaild/",
                                    "[btrfs-transacti]", "[btrfs-cleaner]"}) {
      if (absl::StrContains(event.payload, thread)) {
        return FailedPreconditionErrorBuilder() << "background kthread";
      }
    }
  }
  if (event.name == "xfs_blockgc_worker" ||
      event.name == "xfs_inodegc_worker") {
    return FailedPreconditionErrorBuilder() << "xfs background worker";
  }
  return absl::OkStatus();
}

absl::Status CheckWriteback(const Event &event, const SyncCase &spec,
                            std::string_view bdi) {
  if (!spec.syncfs && event.name == "btrfs_work_sched" &&
      absl::StrContains(event.payload, "finish_ordered_fn")) {
    return FailedPreconditionErrorBuilder()
           << "directory fsync ordered completion";
  }
  bool backing = event.payload.starts_with(absl::StrCat("bdi ", bdi, ":"));
  if (event.name == "writeback_start" && backing &&
      (!spec.syncfs || !absl::StrContains(event.payload, "reason=sync "))) {
    return FailedPreconditionErrorBuilder()
           << "unexpected backing writeback_start";
  }
  if (!spec.syncfs && event.wrote != 0) {
    return FailedPreconditionErrorBuilder()
           << "directory fsync client writeback";
  }
  return absl::OkStatus();
}

absl::Status CheckTransaction(const Event &event, const SyncCase &spec,
                              int pid) {
  if (spec.syncfs || event.name != "btrfs_transaction_commit") {
    return absl::OkStatus();
  }
  if (!spec.unlink_rename) {
    return FailedPreconditionErrorBuilder() << "creates-only full transaction";
  }
  size_t cpu = event.line.find(" [");
  if (cpu == std::string_view::npos ||
      !absl::StripAsciiWhitespace(event.line.substr(0, cpu))
           .ends_with(absl::StrCat("-", pid))) {
    return FailedPreconditionErrorBuilder()
           << "transaction not owned by benchmark";
  }
  return absl::OkStatus();
}

void Accumulate(const Event &event, SyncCounts &counts) {
  counts.pages += event.wrote;
  counts.bios.data_sectors += event.bio.data_sectors;
  counts.bios.meta_sectors += event.bio.meta_sectors;
  counts.bios.meta_bios += event.bio.meta_bios;
  counts.bios.preflush += event.bio.preflush;
  counts.bios.fua += event.bio.fua;
  counts.commits += static_cast<uint64_t>(event.name == "jbd2_start_commit");
  counts.tails += static_cast<uint64_t>(event.name == "jbd2_update_log_tail");
  counts.forces += static_cast<uint64_t>(event.name == "xfs_log_force");
  counts.log_syncs +=
      static_cast<uint64_t>(event.name == "btrfs_sync_log_enter");
  if (event.name == "btrfs_transaction_commit") {
    ++counts.transaction_events;
    // include/trace/events/btrfs.h:228, btrfs_transaction_commit (Linux
    // v7.3-rc7) prints the symbolic state; do not copy its enum value.
    counts.full_commits +=
        static_cast<uint64_t>(absl::StrContains(event.payload, "(COMPLETED)"));
  }
}

class Window {
 public:
  absl::Status Consume(const Event &event, const SyncCase &spec,
                       std::string_view bdi, int pid) {
    if (event.name == "tracing_mark_write") return Marker(event.payload);
    if (stage_ == Stage::kEnded) {
      return FailedPreconditionErrorBuilder() << "event after window";
    }
    if (stage_ == Stage::kSetup) return CheckSetup(event);
    RETURN_IF_ERROR(CheckBackground(event));
    RETURN_IF_ERROR(CheckWorker(event, spec));
    RETURN_IF_ERROR(CheckWriteback(event, spec, bdi));
    RETURN_IF_ERROR(CheckTransaction(event, spec, pid));
    if (first_done_ && spec.filesystem != SyncFilesystem::kBtrfs &&
        (event.name == "block_bio_queue" || event.name == "jbd2_start_commit" ||
         event.name == "xfs_log_force")) {
      return FailedPreconditionErrorBuilder()
             << "I/O after first directory fsync";
    }
    Accumulate(event, counts_);
    return absl::OkStatus();
  }

  absl::StatusOr<SyncCounts> Finish(const SyncCase &spec) {
    if (stage_ != Stage::kEnded) {
      return InvalidArgumentErrorBuilder() << "missing sync window";
    }
    if (!spec.syncfs && !first_done_) {
      return InvalidArgumentErrorBuilder()
             << "missing first directory boundary";
    }
    RETURN_IF_ERROR(CheckSyncCounts(spec, counts_));
    return counts_;
  }

 private:
  enum class Stage { kSetup, kSync, kEnded };

  absl::Status Marker(std::string_view marker) {
    if (marker == "sync_begin" && stage_ == Stage::kSetup) {
      stage_ = Stage::kSync;
      return absl::OkStatus();
    }
    if (marker == "first_done" && stage_ == Stage::kSync && !first_done_) {
      first_done_ = true;
      return absl::OkStatus();
    }
    if (marker == "sync_end" && stage_ == Stage::kSync) {
      stage_ = Stage::kEnded;
      return absl::OkStatus();
    }
    return FailedPreconditionErrorBuilder() << "invalid window marker";
  }

  Stage stage_ = Stage::kSetup;
  bool first_done_ = false;
  SyncCounts counts_;
};

absl::Status CheckExt4(const SyncCase &spec, const SyncCounts &counts) {
  if (counts.commits != 1 || counts.tails > 1) {
    return FailedPreconditionErrorBuilder()
           << "ext4 commit/tail count: " << counts.commits << "/"
           << counts.tails;
  }
  if (counts.bios.fua != 1 + counts.tails) {
    return FailedPreconditionErrorBuilder()
           << "ext4 FUA count=" << counts.bios.fua;
  }
  uint64_t max_preflush = spec.syncfs ? kExt4MaxPreflush : 1;
  if (counts.bios.preflush < 1 || counts.bios.preflush > max_preflush) {
    return FailedPreconditionErrorBuilder()
           << "ext4 preflush bound: " << counts.bios.preflush;
  }
  return absl::OkStatus();
}

absl::Status CheckXfs(const SyncCounts &counts) {
  if (counts.forces != kXfsForceEvents || counts.bios.fua != 1 ||
      counts.bios.preflush < 1 || counts.bios.preflush > kXfsMaxPreflush) {
    return FailedPreconditionErrorBuilder()
           << "xfs force/barrier counts: " << counts.forces << "/"
           << counts.bios.fua << "/" << counts.bios.preflush;
  }
  return absl::OkStatus();
}

absl::Status CheckBtrfs(const SyncCase &spec, const SyncCounts &counts) {
  if (spec.syncfs || spec.unlink_rename) {
    if (counts.full_commits != 1 ||
        counts.transaction_events != kTransactionStates ||
        counts.bios.preflush != 1 || counts.bios.fua != 1 ||
        counts.log_syncs != 0) {
      return FailedPreconditionErrorBuilder()
             << "btrfs full-commit counts: " << counts.full_commits << "/"
             << counts.transaction_events << "/" << counts.bios.preflush << "/"
             << counts.bios.fua << "/" << counts.log_syncs;
    }
    return absl::OkStatus();
  }
  if (counts.full_commits != 0 || counts.transaction_events != 0 ||
      std::cmp_not_equal(counts.log_syncs, spec.directories) ||
      counts.bios.preflush != counts.log_syncs ||
      counts.bios.fua != counts.log_syncs) {
    return FailedPreconditionErrorBuilder()
           << "btrfs tree-log counts: " << counts.log_syncs << "/"
           << counts.full_commits << "/" << counts.transaction_events << "/"
           << counts.bios.preflush << "/" << counts.bios.fua;
  }
  return absl::OkStatus();
}
}  // namespace

absl::StatusOr<SyncCounts> ParseSyncTrace(std::string_view trace,
                                          const SyncCase &spec,
                                          std::string_view bdi, int pid) {
  Window window;
  int line_number = 0;
  for (std::string_view line : absl::StrSplit(trace, '\n')) {
    ++line_number;
    if (line.empty() || line.starts_with("#")) continue;
    ASSIGN_OR_RETURN(auto event, ParseEvent(line, bdi),
                     _.SetAppend()
                         << " at trace line " << line_number << ": " << line);
    RETURN_IF_ERROR(window.Consume(event, spec, bdi, pid)).SetAppend()
        << " at trace line " << line_number << ": " << line;
  }
  return window.Finish(spec);
}

absl::StatusOr<SyncBio> ParseSyncBio(std::string_view payload) {
  // include/trace/events/block.h:450, block_bio_queue (Linux v7.3-rc7).
  constexpr size_t kFields = 6;
  constexpr size_t kSector = 2;
  constexpr size_t kPlus = 3;
  constexpr size_t kSectors = 4;
  constexpr size_t kComm = 5;
  std::vector<std::string_view> words =
      absl::StrSplit(payload, absl::ByAsciiWhitespace(), absl::SkipEmpty());
  uint64_t sector = 0;
  uint64_t sectors = 0;
  if (words.size() != kFields || words[kPlus] != "+" ||
      !absl::SimpleAtoi(words[kSector], &sector) ||
      !absl::SimpleAtoi(words[kSectors], &sectors) ||
      !words[kComm].starts_with("[") || !words[kComm].ends_with("]")) {
    return InvalidArgumentErrorBuilder() << "malformed bio: " << payload;
  }
  SyncBio result;
  size_t write = words[1].find('W');
  if (write == std::string_view::npos) return result;
  result.preflush =
      static_cast<uint64_t>(absl::StrContains(words[1].substr(0, write), 'F'));
  result.fua =
      static_cast<uint64_t>(absl::StrContains(words[1].substr(write + 1), 'F'));
  if (absl::StrContains(words[1], 'M')) {
    result.meta_bios = 1;
    result.meta_sectors = sectors;
  } else {
    result.data_sectors = sectors;
  }
  return result;
}

absl::Status CheckSyncCounts(const SyncCase &spec, const SyncCounts &counts) {
  uint64_t pages = spec.syncfs ? spec.client_pages : 0;
  if (counts.pages != pages ||
      counts.bios.data_sectors != kSectorsPerPage * pages) {
    return FailedPreconditionErrorBuilder()
           << "client writeback: pages=" << counts.pages
           << " sectors=" << counts.bios.data_sectors
           << " expected pages=" << pages;
  }
  switch (spec.filesystem) {
    case SyncFilesystem::kExt4:
      return CheckExt4(spec, counts);
    case SyncFilesystem::kXfs:
      return CheckXfs(counts);
    case SyncFilesystem::kBtrfs:
      return CheckBtrfs(spec, counts);
  }
  return InvalidArgumentErrorBuilder() << "unknown filesystem";
}

absl::Status EqualExactSyncCounts(const SyncCase &spec, const SyncCounts &a,
                                  const SyncCounts &b) {
  auto exact = [&](const SyncCounts &counts) {
    return std::make_tuple(
        counts.bios.data_sectors, counts.pages, counts.commits, counts.tails,
        counts.forces, counts.log_syncs, counts.transaction_events,
        counts.full_commits, counts.bios.fua,
        spec.syncfs && spec.filesystem == SyncFilesystem::kExt4
            ? 0
            : counts.bios.preflush);
  };
  if (exact(a) != exact(b)) {
    return FailedPreconditionErrorBuilder() << "two-run exact-count mismatch";
  }
  return absl::OkStatus();
}
}  // namespace dcfs::testonly
