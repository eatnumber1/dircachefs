// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A program's sync (dcfs/backing.cc:SyncBacking, as it is, with
// SyncOrMarkWritten, SyncEveryBacking, SyncfsMadeDurable and NotGoneReadOnly),
// for crux-llvm, over the stubs of the calls that make changes durable
// (durable_stubs.cc).
//
// Proved, for each way dcfs syncs a filesystem, whatever fails, and though the
// filesystem may stop, go read-only or be remounted before any call:
// - a dirty row goes only if what it stands for is on the disk: by a sync that
//   began after the rows were looked at, not by a 0 that says nothing. The row
//   of an inode that is open for writing, held with no row of its own, or held
//   by a dead mount stays;
// - success is told only if every call that dcfs made returned 0 and all is on
//   the disk, but for the three cases below, and never while a file's data is
//   known to the kernel for lost and dcfs has not been told; an error is the
//   first failed call's, and leaves the rows;
// - a syncfs that failed marks every written file, or has that remembered; a
//   sync that succeeded marks none;
// - the protocol's frame ends with the answer.
//
// Success where not all is on the disk, and then no row goes: a source that has
// been read-only since the start (as natively); one that failed with no call
// saying so (an ext4 whose journal aborted while idle, or a type that dcfs
// knows nothing of), as docs/design.md says ("A crashed backing filesystem");
// and on the generic scheme one with a block that could not be written, of
// which an earlier syncfs was told (formal/known_bugs/
// writeback_syncfs_clears_dirs).
//
// Not covered: a change by another request while a sync runs (there is one
// thread; BeginSync and ClearDirty keep those rows); which rows the two pick
// (SQL), and there that a written file's row stays, and a failed one's
// (kSqlClearSyncedDirty: needs < 2): "on the disk" is said of no file's data;
// a mark's own transaction; that
// Context::dirty.durable is emptied (for memory's sake); an NFS server that
// restarts between the two syncfs (formal/limitations/nfs_sync_restart).

#include <cstdint>
#include <memory>
#include <type_traits>

#include "absl/container/flat_hash_set.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/time/time.h"
#include "bedrock/clock_reading.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/durable_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {
namespace {

// A T that is never constructed, or never destroyed (harness_refresh_attrs.cc).
template <typename T>
union Storage {
  Storage() : none() {}
  Storage(const Storage &) = delete;
  Storage &operator=(const Storage &) = delete;
  Storage(Storage &&) = delete;
  Storage &operator=(Storage &&) = delete;
  ~Storage() {}
  char none;
  T value;
};

class Events : public ProtocolEvents {
 public:
  void SyncEnd(Context &, const absl::Status &status) override {
    told = Inlined(status);
  }
  uintptr_t told = Inlined(0);
};

ClockReading AnyClock() {
  if (Either("no-clock")) return ClockReading::Failed(1);
  return absl::UnixEpoch();
}

void Prove() {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  DurableGhost &g = g_durable;
  FileDescriptor root;
  AnySource(root);

  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Events events;
  for (InodeId &id : g.kept) id = static_cast<InodeId>(Any64("kept"));
  Storage<absl::flat_hash_set<int64_t>> writable;
  Storage<absl::flat_hash_set<int64_t>> unmarked;
  std::construct_at(&writable.value);
  std::construct_at(&unmarked.value);
  writable.value.insert(g.kept[0]);
  unmarked.value.insert(g.kept[1]);
  Storage<Context> ctx;
  new (&ctx.value) Context{.db = db.value,
                           .mounts = mounts.value,
                           .rng = numbers.value,
                           .now = AnyClock};
  ctx.value.open_for_write = &writable.value;
  ctx.value.unmarked_holds = &unmarked.value;
  ctx.value.dead_held.insert(g.kept[2]);
  ctx.value.events = &events;
  ctx.value.filesystem.sync_scheme = g.scheme;
  ctx.value.filesystem.syncfs_leaves_commits = g.syncfs_leaves_commits;
  ctx.value.syncfs_fails_if_stopped = g.syncfs_says_stopped;
  bool data_error = g.data_error;
  bool read_only_at_start = Either("read-only-at-start");
  ctx.value.source_read_only_at_start = read_only_at_start;
  SyncPointLog log =
      Either("log") ? SyncPointLog::kInfo : SyncPointLog::kVerbose;

  absl::Status answer = SyncBacking(ctx.value, state, log);

  bool clears = g.scheme == SyncScheme::kOneCommit ||
                g.scheme == SyncScheme::kEachObjectAndAsk;
  if (clears) Check(events.told == Inlined(answer), "frame-answer");
  if (g.syncfs_failed) Check(g.marked, "failed-syncfs-not-marked");
  if (answer.ok()) {
    Check(!g.refused, "answer-though-refused");
    Check(!g.marked, "marked-though-synced");
    bool as_at_start = ctx.value.source_read_only_at_start;
    Check(!as_at_start || read_only_at_start, "read-only-since-when");
    Check(g.durable || as_at_start || g.silent || g.told_before,
          "answer-not-durable");
    Check(!data_error, "data-error-unheard");
    Check(g.cleared == (clears && !as_at_start), "answer-rows");
  } else {
    Check(!g.cleared, "error-but-cleared");
    if (g.refused) Check(CarriedErrno(answer) == g.refusal, "answer-errno");
  }
#ifdef VACUITY_ACCEPT
  // The rarest OK: the rows went, of a source that was read-only at the start.
  if (answer.ok() && g.cleared && read_only_at_start) {
    Check(false, "vacuity-accept");
  }
#endif
#ifdef VACUITY_REFUSE
  // Every call returned 0, and dcfs saw that it means nothing.
  if (!answer.ok() && !g.refused) Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
