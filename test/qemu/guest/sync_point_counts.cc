// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/sync_point_counts.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"

namespace dcfs {
namespace {

// Expected counts: docs/plan/notes/sync-point-counts-2026-11-07.md, S1.4.
constexpr uint64_t kSectorsPerPage = 8;
constexpr uint64_t kExt4MaxPreflush = 3;
constexpr uint64_t kXfsForceEvents = 2;
constexpr uint64_t kXfsMaxPreflush = 2;

absl::StatusOr<uint64_t> Ino(std::string_view payload) {
  for (std::string_view word : absl::StrSplit(payload, ' ')) {
    if (!absl::ConsumePrefix(&word, "ino=")) continue;
    uint64_t result = 0;
    if (absl::SimpleAtoi(word, &result)) return result;
  }
  return InvalidArgumentErrorBuilder() << "missing/invalid ino: " << payload;
}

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
  int64_t commit_return = 0;
  SyncBio bio;
};

absl::StatusOr<int64_t> CommitReturn(std::string_view payload) {
  for (std::string_view word : absl::StrSplit(payload, ' ')) {
    if (!absl::ConsumePrefix(&word, "ret=")) continue;
    int64_t result = 0;
    if (absl::SimpleAtoi(word, &result)) return result;
  }
  return InvalidArgumentErrorBuilder() << "missing/invalid ret: " << payload;
}

// include/uapi/linux/btrfs_tree.h:118, BTRFS_FIRST_FREE_OBJECTID (Linux v6.18).
constexpr uint64_t kBtrfsFirstFreeObjectId = 256;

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
              .payload = rest.substr(name_end + separator.size()),
              .bio = {}};
  if (event.name == "writeback_single_inode" &&
      event.payload.starts_with(absl::StrCat("bdi ", bdi, ":"))) {
    ASSIGN_OR_RETURN(uint64_t ino, Ino(event.payload));
    // On btrfs, ino 1 is BTRFS_BTREE_INODE_OBJECTID
    // (fs/btrfs/disk-io.c:1915, btrfs_init_btree_inode;
    // include/uapi/linux/btrfs_tree.h:129, BTRFS_BTREE_INODE_OBJECTID,
    // Linux v6.18): it holds metadata extent buffers, not client regular-file
    // data (section 1.3). User inodes
    // start at BTRFS_FIRST_FREE_OBJECTID (256).
    if (!bdi.starts_with("btrfs") || ino >= kBtrfsFirstFreeObjectId) {
      ASSIGN_OR_RETURN(event.wrote, Wrote(event.payload));
    }
  }
  // kernel/trace/trace_kprobe.c:1602, print_kretprobe_event (Linux v6.18): the
  // fetchargs follow the "(ret_ip <- func)" body.
  if (event.name == kBtrfsCommitProbe) {
    ASSIGN_OR_RETURN(event.commit_return, CommitReturn(event.payload));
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
      event.name == "xlog_iclog_write" || event.name == kBtrfsLogProbe ||
      event.name == kBtrfsCommitProbe) {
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
  // A file's data written by its own fsync is completed by these workers
  // (unwritten extents converted), so only a directory-only change forbids
  // them.
  if (spec.shape == SyncShape::kDirectories && spec.arm != SyncArm::kSyncfs &&
      (absl::StrContains(event.payload, "ext4_end_io_rsv_work") ||
       absl::StrContains(event.payload, "xfs_end_io"))) {
    return FailedPreconditionErrorBuilder()
           << "directory fsync completion conversion";
  }
  return absl::OkStatus();
}

// Arm C's commit runs in the btrfs-transacti kthread
// (fs/btrfs/disk-io.c:1592, transaction_kthread, Linux v6.18), so its
// metadata and barrier bios carry that comm; no other filesystem has that
// kthread and no other arm may see it. Every other kthread bio is
// background work the sync point did not issue.
absl::Status CheckKthreadBio(const Event &event, const SyncCase &spec) {
  if (absl::StrContains(event.payload, "[btrfs-transacti]")) {
    if (spec.filesystem != SyncFilesystem::kBtrfs ||
        !EndsInBtrfsCommit(spec.arm)) {
      return FailedPreconditionErrorBuilder() << "background kthread";
    }
    return absl::OkStatus();
  }
  for (std::string_view thread :
       {"[ext4lazyinit]", "[xfsaild/", "[btrfs-cleaner]"}) {
    if (absl::StrContains(event.payload, thread)) {
      return FailedPreconditionErrorBuilder() << "background kthread";
    }
  }
  return absl::OkStatus();
}

absl::Status CheckBackground(const Event &event, const SyncCase &spec) {
  if (event.name == "block_bio_queue") {
    return CheckKthreadBio(event, spec);
  }
  if (event.name == "xfs_blockgc_worker" ||
      event.name == "xfs_inodegc_worker") {
    return FailedPreconditionErrorBuilder() << "xfs background worker";
  }
  return absl::OkStatus();
}

absl::Status CheckWriteback(const Event &event, const SyncCase &spec,
                            std::string_view bdi) {
  if (spec.shape == SyncShape::kDirectories && spec.arm != SyncArm::kSyncfs &&
      event.name == "btrfs_work_sched" &&
      absl::StrContains(event.payload, "finish_ordered_fn")) {
    return FailedPreconditionErrorBuilder()
           << "directory fsync ordered completion";
  }
  bool backing = event.payload.starts_with(absl::StrCat("bdi ", bdi, ":"));
  if (event.name == "writeback_start" && backing &&
      (spec.arm != SyncArm::kSyncfs ||
       !absl::StrContains(event.payload, "reason=sync "))) {
    return FailedPreconditionErrorBuilder()
           << "unexpected backing writeback_start";
  }
  if (spec.shape == SyncShape::kDirectories && spec.arm != SyncArm::kSyncfs &&
      event.wrote != 0) {
    return FailedPreconditionErrorBuilder()
           << "directory fsync client writeback";
  }
  return absl::OkStatus();
}

// A zero return of btrfs_commit_transaction is the completed path
// (fs/btrfs/transaction.c:2571, btrfs_commit_transaction, Linux v6.18;
// TRANS_STATE_COMPLETED); aborts return errors via cleanup_transaction
// (fs/btrfs/transaction.c:2611, btrfs_commit_transaction). Joiners wait for
// an already-running commit (fs/btrfs/transaction.c:2248-2270,
// btrfs_commit_transaction). Their zero return fires this probe but not
// the static tracepoint (fs/btrfs/transaction.c:2585,
// btrfs_commit_transaction; fs/btrfs/transaction.c:2070,
// cleanup_transaction). CheckBtrfs checks tracepoint/probe agreement;
// here only a nonzero return is a violation.
absl::Status CheckDynamicCommit(const Event &event) {
  if (event.name == kBtrfsCommitProbe && event.commit_return != 0) {
    return FailedPreconditionErrorBuilder() << "commit aborted";
  }
  return absl::OkStatus();
}

// In arm A (per-directory fsync), a btrfs_transaction_commit event means a
// full transaction was committed. The protocol's unlink/rename is
// intra-directory: btrfs_record_unlink_dir sets the unlinked inode's
// last_unlink_trans (fs/btrfs/tree-log.c:7810, btrfs_record_unlink_dir,
// Linux v6.18) and returns before logging the directory unless for_rename
// (fs/btrfs/tree-log.c:7813-7814, btrfs_record_unlink_dir),
// which btrfs_rename sets only across differing parents
// (fs/btrfs/inode.c:8548-8550, btrfs_rename). The caller's own fsync therefore
// forces no full commit (fs/btrfs/tree-log.c:6931, btrfs_log_inode);
// any such event in arm A is a protocol violation, from any task.
absl::Status CheckTransaction(const Event &event, const SyncCase &spec) {
  // After a file's fsync btrfs may fall back to a full commit
  // (fs/btrfs/file.c:btrfs_sync_file): measured, not forbidden.
  if (spec.shape != SyncShape::kDirectories || spec.arm != SyncArm::kFsync ||
      event.name != "btrfs_transaction_commit") {
    return absl::OkStatus();
  }
  return FailedPreconditionErrorBuilder() << "full transaction in arm A";
}

// An event after the last START_SYNC returned: counted in `after` alone.
void AccumulateAfter(const Event &event, SyncCounts &counts) {
  counts.after.data_sectors += event.bio.data_sectors;
  counts.after.meta_sectors += event.bio.meta_sectors;
  counts.after.meta_bios += event.bio.meta_bios;
  counts.after.preflush += event.bio.preflush;
  counts.after.fua += event.bio.fua;
  counts.after.read_bios += event.bio.read_bios;
  counts.after.read_sectors += event.bio.read_sectors;
  counts.after_full_commits += static_cast<uint64_t>(
      event.name == kBtrfsCommitProbe && event.commit_return == 0);
}

void Accumulate(const Event &event, SyncCounts &counts) {
  counts.pages += event.wrote;
  counts.bios.data_sectors += event.bio.data_sectors;
  counts.bios.meta_sectors += event.bio.meta_sectors;
  counts.bios.meta_bios += event.bio.meta_bios;
  counts.bios.preflush += event.bio.preflush;
  counts.bios.fua += event.bio.fua;
  counts.bios.read_bios += event.bio.read_bios;
  counts.bios.read_sectors += event.bio.read_sectors;
  counts.commits += static_cast<uint64_t>(event.name == "jbd2_start_commit");
  counts.tails += static_cast<uint64_t>(event.name == "jbd2_update_log_tail");
  counts.forces += static_cast<uint64_t>(event.name == "xfs_log_force");
  counts.log_syncs += static_cast<uint64_t>(event.name == kBtrfsLogProbe);
  counts.full_commits += static_cast<uint64_t>(
      event.name == kBtrfsCommitProbe && event.commit_return == 0);
  if (event.name == "btrfs_transaction_commit") {
    // include/trace/events/btrfs.h:183 (Linux v6.18,
    // btrfs_transaction_commit): no state field; the event fires on the
    // completed path (fs/btrfs/transaction.c:2585, btrfs_commit_transaction)
    // and on the abort path (fs/btrfs/transaction.c:2070,
    // cleanup_transaction), so CheckBtrfs requires it to agree with the zero
    // returns of the commit probe.
    ++counts.transaction_events;
  }
}

class Window {
 public:
  absl::Status Consume(const Event &event, const SyncCase &spec,
                       std::string_view bdi) {
    if (event.name == "tracing_mark_write") return Marker(event.payload);
    // Nothing after the sync_end marker is judged or counted. Tracing is
    // stopped by a write of its own after the marker, whose delay has no
    // bound, so what lands in that gap is whatever a timer ran (KFENCE's
    // allocation gate, writeback's bandwidth estimate, a periodic worker) and
    // says nothing about the sync: its calls return only once their I/O is
    // done (fsync, syncfs, BTRFS_IOC_WAIT_SYNC).
    if (stage_ == Stage::kEnded) return absl::OkStatus();
    if (stage_ == Stage::kSetup) return CheckSetup(event);
    RETURN_IF_ERROR(CheckBackground(event, spec));
    RETURN_IF_ERROR(CheckWorker(event, spec));
    RETURN_IF_ERROR(CheckDynamicCommit(event));
    RETURN_IF_ERROR(CheckWriteback(event, spec, bdi));
    RETURN_IF_ERROR(CheckTransaction(event, spec));
    if (first_done_ && spec.shape == SyncShape::kDirectories &&
        spec.filesystem != SyncFilesystem::kBtrfs &&
        (event.name == "block_bio_queue" || event.name == "jbd2_start_commit" ||
         event.name == "xfs_log_force")) {
      return FailedPreconditionErrorBuilder()
             << "I/O after first directory fsync";
    }
    if (last_start_) {
      AccumulateAfter(event, counts_);
    } else {
      Accumulate(event, counts_);
    }
    return absl::OkStatus();
  }

  absl::StatusOr<SyncCounts> Finish(const SyncCase &spec) {
    if (stage_ != Stage::kEnded) {
      return InvalidArgumentErrorBuilder() << "missing sync window";
    }
    if (spec.shape == SyncShape::kDirectories && spec.arm == SyncArm::kFsync &&
        !first_done_) {
      return InvalidArgumentErrorBuilder()
             << "missing first directory boundary";
    }
    // The file shapes and the written-back state are judged by the caller
    // after it has reported the counts (CheckSyncCounts).
    if (spec.shape == SyncShape::kDirectories &&
        spec.state == SyncState::kRightAfter) {
      RETURN_IF_ERROR(CheckSyncCounts(spec, counts_));
    }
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
    if (marker == "sync_last_start" && stage_ == Stage::kSync && !last_start_) {
      last_start_ = true;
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
  bool last_start_ = false;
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
  uint64_t max_preflush = spec.arm == SyncArm::kSyncfs ? kExt4MaxPreflush : 1;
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

// Btrfs counts on Linux v6.18:
// - Arm A (per-dir fsync): one btrfs_sync_log per directory, with preflush and
//   FUA barrier. Intra-dir unlink/rename does not set dir->last_unlink_trans
//   (fs/btrfs/tree-log.c:7813-7814, btrfs_record_unlink_dir;
//   fs/btrfs/inode.c:8548-8550, btrfs_rename), so fsync(dir_fd) does not force
//   a commit (fs/btrfs/tree-log.c:6931, btrfs_log_inode) and uses the log-tree.
// - Arm B (syncfs + root fsync): btrfs_sync_fs (fs/btrfs/super.c:1016) executes
//   one full commit (fs/btrfs/transaction.c:2180, btrfs_commit_transaction,
//   ret=0, with preflush and FUA barrier); root fsync finds it committed and
//   logs nothing.
// - Arm C (START_SYNC + WAIT_SYNC): the running transaction is committed
//   asynchronously (fs/btrfs/ioctl.c:3090, btrfs_ioctl_start_sync;
//   fs/btrfs/transaction.c:1968, btrfs_commit_transaction_async) and the
//   commit runs in the btrfs-transacti kthread: one full commit, no log-tree
//   sync, one preflush and one FUA barrier of the superblock write
//   (fs/btrfs/transaction.c:2541, btrfs_commit_transaction;
//   fs/btrfs/disk-io.c:4002, write_all_supers).
absl::Status CheckBtrfs(const SyncCase &spec, const SyncCounts &counts) {
  if (counts.transaction_events != counts.full_commits) {
    return FailedPreconditionErrorBuilder()
           << "btrfs commit trace/probe: " << counts.transaction_events << "/"
           << counts.full_commits;
  }
  if (spec.arm == SyncArm::kSyncfs) {
    if (counts.full_commits != 1 || counts.bios.preflush != 1 ||
        counts.bios.fua != 1 || counts.log_syncs != 0) {
      return FailedPreconditionErrorBuilder()
             << "btrfs full-commit counts: " << counts.full_commits << "/"
             << counts.transaction_events << "/" << counts.bios.preflush << "/"
             << counts.bios.fua << "/" << counts.log_syncs;
    }
    return absl::OkStatus();
  }
  if (spec.arm == SyncArm::kCommit) {
    if (counts.full_commits != 1 || counts.bios.preflush != 1 ||
        counts.bios.fua != 1 || counts.log_syncs != 0) {
      return FailedPreconditionErrorBuilder()
             << "btrfs commit-arm counts: " << counts.full_commits << "/"
             << counts.bios.preflush << "/" << counts.bios.fua << "/"
             << counts.log_syncs;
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
                                          std::string_view bdi) {
  Window window;
  int line_number = 0;
  for (std::string_view line : absl::StrSplit(trace, '\n')) {
    ++line_number;
    if (line.empty() || line.starts_with("#")) continue;
    ASSIGN_OR_RETURN(auto event, ParseEvent(line, bdi),
                     _.SetAppend()
                         << " at trace line " << line_number << ": " << line);
    RETURN_IF_ERROR(window.Consume(event, spec, bdi)).SetAppend()
        << " at trace line " << line_number << ": " << line;
  }
  return window.Finish(spec);
}

// Btrfs allocates a virtual BDI (fs/super.c:1839, super_setup_bdi, Linux
// v6.18); fs/btrfs/sysfs.c:2375 (btrfs_sysfs_add_mounted) links it at
// /sys/fs/btrfs/<uuid>/bdi.
absl::StatusOr<std::string> BdiName(SyncFilesystem filesystem,
                                    unsigned disk_major, unsigned disk_minor,
                                    std::string_view btrfs_sysfs) {
  if (filesystem != SyncFilesystem::kBtrfs) {
    return absl::StrCat(disk_major, ":", disk_minor);
  }
  // Fail closed: a btrfs disk with no BDI under btrfs_sysfs would make the
  // trace's writeback lines unattributable.
  absl::StatusOr<std::vector<std::string>> entries = ListDirectory(btrfs_sysfs);
  if (!entries.ok()) {
    return FailedPreconditionErrorBuilder()
           << "no btrfs BDI under " << btrfs_sysfs;
  }
  for (const auto &entry : *entries) {
    if (entry == "features") continue;
    auto target =
        syscalls::readlink(absl::StrCat(btrfs_sysfs, "/", entry, "/bdi"));
    if (target.ok()) {
      size_t slash = target->rfind('/');
      return slash == std::string::npos ? *target : target->substr(slash + 1);
    }
  }
  return FailedPreconditionErrorBuilder()
         << "no btrfs BDI under " << btrfs_sysfs;
}

absl::StatusOr<TraceLine> ParseTraceLine(std::string_view line) {
  std::string_view separator = ": ";
  size_t header_end = line.find(separator);
  if (header_end == std::string_view::npos) {
    return InvalidArgumentErrorBuilder() << "trace header: " << line;
  }
  std::string_view rest = line.substr(header_end + separator.size());
  size_t name_end = rest.find(separator);
  if (name_end == std::string_view::npos) {
    return TraceLine{.name = rest, .payload = ""};
  }
  return TraceLine{.name = rest.substr(0, name_end),
                   .payload = rest.substr(name_end + separator.size())};
}

absl::StatusOr<uint64_t> TraceNumber(std::string_view payload,
                                     std::string_view key) {
  std::vector<std::string_view> words =
      absl::StrSplit(payload, absl::ByAsciiWhitespace(), absl::SkipEmpty());
  for (size_t i = 0; i + 1 < words.size(); ++i) {
    uint64_t result = 0;
    if (words[i] == key && absl::SimpleAtoi(words[i + 1], &result)) {
      return result;
    }
  }
  return InvalidArgumentErrorBuilder()
         << "no number after '" << key << "' in: " << payload;
}

void QueuedWork::Consume(const TraceLine &event) {
  // "work struct=PTR function=F workqueue=NAME req_cpu=.." and
  // "work struct PTR: function F".
  if (event.name == "workqueue_queue_work") {
    constexpr std::string_view kKey = "work struct=";
    size_t at = event.payload.find(kKey);
    if (at == std::string_view::npos ||
        !absl::StrContains(event.payload, "workqueue=btrfs-")) {
      return;
    }
    std::string_view rest = event.payload.substr(at + kKey.size());
    pending_.emplace(rest.substr(0, rest.find(' ')));
  } else if (event.name == "workqueue_execute_end") {
    constexpr std::string_view kKey = "work struct ";
    size_t at = event.payload.find(kKey);
    if (at == std::string_view::npos) return;
    std::string_view rest = event.payload.substr(at + kKey.size());
    pending_.erase(std::string(rest.substr(0, rest.find(':'))));
  }
}

void AilItems::Consume(const TraceLine &event) {
  // "dev 253:16 lip PTR old lsn 1/2 new lsn 1/3 type T flags F".
  if (!event.name.starts_with("xfs_ail_")) return;
  constexpr std::string_view kKey = " lip ";
  size_t at = event.payload.find(kKey);
  if (at == std::string_view::npos) return;
  std::string_view rest = event.payload.substr(at + kKey.size());
  std::string item(rest.substr(0, rest.find(' ')));
  if (event.name == "xfs_ail_delete") {
    items_.erase(item);
  } else if (event.name == "xfs_ail_insert" || event.name == "xfs_ail_move") {
    items_.insert(std::move(item));
  }
}

absl::Status CheckDropFell(uint64_t before, uint64_t after, uint64_t files) {
  if (after > before || before - after < files) {
    return FailedPreconditionErrorBuilder()
           << "the drop freed " << (after > before ? 0 : before - after)
           << " inodes (" << before << " before, " << after << " after) for "
           << files << " files";
  }
  return absl::OkStatus();
}

std::string IdenticalWord(size_t runs, size_t expected, bool same) {
  if (runs == 0) return "no-run";
  if (runs < expected) return absl::StrCat(runs, " of ", expected, " runs");
  return same ? "yes" : "no";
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
  if (write == std::string_view::npos) {
    if (absl::StrContains(words[1], 'R')) {
      result.read_bios = 1;
      result.read_sectors = sectors;
    }
    return result;
  }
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

// What the kernel's source makes certain of a file shape or of the written-back
// state, and nothing else: the rest of the counts is printed, not judged.
// - Written back: the change's data is on the disk and the state was proved
//   clean before the window, so no data page is written in it.
// - A chmod dirties no page: nothing to write whatever the state.
// - New files of one page right after: every page is written once, by the
//   file's fsync (arm A) or by syncfs's writeback (arm B), eight sectors each
//   (one 4 KiB page; no filesystem here keeps a 4 KiB file inline).
namespace {
absl::Status CheckShapeCounts(const SyncCase &spec, const SyncCounts &counts) {
  // The commit alone writes the delayed data only under flushoncommit
  // (fs/btrfs/transaction.c:btrfs_commit_transaction), which no cell mounts
  // with: how much it writes is printed, not judged.
  if (spec.arm == SyncArm::kCommit && spec.shape == SyncShape::kNewFiles) {
    return absl::OkStatus();
  }
  uint64_t pages = 0;
  if (spec.shape == SyncShape::kNewFiles &&
      spec.state == SyncState::kRightAfter) {
    pages = static_cast<uint64_t>(spec.files);
  }
  // A written-back ext4 cell runs under commit=1 and its arms make no commit
  // of their own: one jbd2 commit in the window is the timer's, not theirs.
  // (A btrfs timer commit shows as the btrfs-transacti thread's bios, which
  // CheckKthreadBio refuses in an arm that has no commit pair, and as a
  // full commit in one that has.)
  if (spec.state == SyncState::kWrittenBack &&
      spec.filesystem == SyncFilesystem::kExt4 &&
      (counts.commits != 0 || counts.tails != 0)) {
    return FailedPreconditionErrorBuilder()
           << "a jbd2 commit in a written-back window: " << counts.commits
           << " commits, " << counts.tails << " tails";
  }
  if (counts.bios.data_sectors != kSectorsPerPage * pages) {
    return FailedPreconditionErrorBuilder()
           << "data sectors " << counts.bios.data_sectors << ", expected "
           << kSectorsPerPage * pages;
  }
  // Only syncfs's writeback is a flusher pass of its own; a file's fsync
  // writes through its own call, not through writeback_single_inode.
  uint64_t wrote = (pages != 0 && spec.arm == SyncArm::kSyncfs) ? pages : 0;
  if (counts.pages != wrote) {
    return FailedPreconditionErrorBuilder()
           << "written-back pages " << counts.pages << ", expected " << wrote;
  }
  return absl::OkStatus();
}
}  // namespace

absl::Status CheckSyncCounts(const SyncCase &spec, const SyncCounts &counts) {
  // The commit arm issues the btrfs BTRFS_IOC_* pair
  // (sync_point_cost_test.cc:ArmsFor selects it for btrfs only): a kCommit
  // spec on another filesystem is a caller bug, not a count to judge.
  if (EndsInBtrfsCommit(spec.arm) &&
      spec.filesystem != SyncFilesystem::kBtrfs) {
    return FailedPreconditionErrorBuilder() << "commit arm is btrfs-only";
  }
  if (spec.shape != SyncShape::kDirectories ||
      spec.state != SyncState::kRightAfter) {
    return CheckShapeCounts(spec, counts);
  }
  uint64_t pages = spec.arm == SyncArm::kSyncfs ? spec.client_pages : 0;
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
        spec.arm == SyncArm::kSyncfs && spec.filesystem == SyncFilesystem::kExt4
            ? 0
            : counts.bios.preflush);
  };
  if (exact(a) != exact(b)) {
    return FailedPreconditionErrorBuilder() << "two-run exact-count mismatch";
  }
  return absl::OkStatus();
}
}  // namespace dcfs
