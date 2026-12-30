// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a sync point of one commit asks beside its calls on one object
// (sync_object_stubs.cc): the walks of the dirty table, the commit and whether
// it failed, and the end of the rows it covered. Each stub is the contract of
// the function it is linked over, answered from the ghost
// (sync_commit_ghost.h).
#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/interruption_point.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/sync_commit_ghost.h"
#include "tools/parser_proof/sync_object_ghost.h"
#include "tools/parser_proof/sync_point_ghost.h"

namespace dcfs {

SyncPointGhost g_sync;
SyncCommitGhost g_commit;

namespace {

bool StatementFails() {
  bool fails = Either("statement");
  g_commit.statement_failed = g_commit.statement_failed || fails;
  return fails;
}

// The row as it is now: what it needs only rises (dcfs/schema.sql, needs), and
// it keeps its seq.
DirtyRow Row() {
  DirtyRow row = g_commit.row;
  if (g_object.written_to && S_ISREG(row.mode)) {
    row.needs = DirtyNeeds::kWritten;
    row.reason = DirtyReason::kMutation;
  }
  return row;
}

bool IsOfKind(const DirtyRow &row, DirtyKind kind) {
  bool failed = row.needs == DirtyNeeds::kFailed || g_object.marked;
  switch (kind) {
    case DirtyKind::kChangedDirectories:
      return S_ISDIR(row.mode) && row.needs != DirtyNeeds::kCreated;
    case DirtyKind::kDirectories:
      return S_ISDIR(row.mode);
    case DirtyKind::kOthers:
      return !S_ISDIR(row.mode) && !failed;
    case DirtyKind::kWritten:
      return row.needs == DirtyNeeds::kWritten && !failed;
    case DirtyKind::kAll:
      return !failed;
  }
  return false;
}

}  // namespace

// The guards.
FillSnapshot BeginFill(const Context &) { return {.seq = g_object.clock}; }
bool NoMutationSince(const Context &, FillSnapshot snapshot, InodeId id) {
  Check(id == kSyncedObject, "guard-inode");
  return g_object.last_change <= snapshot.seq && !g_sync.pruned;
}
bool IsKept(const Context &, InodeId id) {
  Check(id == kSyncedObject, "kept-inode");
  return g_sync.kept;
}

// The table.
absl::Status RecordFailures(Context &) {
  if (StatementFails()) return AnyErrno();
  return absl::OkStatus();
}
absl::StatusOr<DirtyStretch> StretchPast(Context &, InodeId after, int most) {
  Check(most > 0, "an-empty-stretch");
  DirtyStretch stretch = {.after = after,
                          .last = std::numeric_limits<InodeId>::max(),
                          .is_the_rest = true};
  if (StatementFails()) return AnyErrno();
  if (most == 1 && g_commit.there && after < g_commit.row.id) {
    stretch.last = g_commit.row.id;
    stretch.is_the_rest = false;
  }
  return stretch;
}
absl::StatusOr<std::vector<DirtyRow>> NextDirty(Context &,
                                                const DirtyStretch &stretch,
                                                DirtyKind kind) {
  if (StatementFails()) return AnyErrno();
  std::vector<DirtyRow> rows;
  DirtyRow row = Row();
  if (g_commit.there && stretch.after < row.id && row.id <= stretch.last &&
      IsOfKind(row, kind)) {
    rows.push_back(row);
  }
  return rows;
}

bool LookForHeldTimes(Context &) { return g_commit.holds_times; }

}  // namespace dcfs

namespace bedrock {

// Written, or not: the errors are an fsync's.
absl::Status BackingWriteOut(const FileDescriptor &) {
  dcfs::Check(dcfs::g_object.asked && !dcfs::g_object.unopened,
              "written-though-not-open");
  uint64_t began = dcfs::g_object.clock;
  dcfs::TimePasses();
  dcfs::g_object.fsynced = true;
  // (No fsync: dcfs::SyncObjectGhost::synced stays false.)
  if (!dcfs::Either("write-out")) {
    dcfs::g_commit.written = true;
    dcfs::g_commit.written_at = began;
    return absl::OkStatus();
  }
  absl::Status failed = dcfs::AnyErrno();
  dcfs::g_object.error = StatusToErrno(failed);
  return failed;
}

}  // namespace bedrock

namespace dcfs {

// Its 0 may hide that it failed. What a change proves that began before it
// returned is of an earlier one.
absl::Status CommitAll(Context &ctx, Request &) {
  ++g_commit.commits;
  Check(g_commit.commits == 1, "a-second-commit");
  g_commit.verdict = false;
  // On btrfs a file's fsync counts after the commit alone (SyncWritten).
  if (g_commit.tells) g_object.synced = false;
  g_commit.committed_at = g_object.clock;
  TimePasses();
  if (Either("a-change-in-the-commit")) ctx.dirty.proved_at = g_object.clock;
  g_commit.committed = !Either("commit");
  if (!g_commit.committed) return AnyErrno();
  g_commit.failed_untold = Either("failed-untold");
  return absl::OkStatus();
}
absl::Status FilesystemHasNotFailed(Context &, Request &) {
  Check(g_commit.committed, "asked-before-the-commit");
  if (g_commit.failed_untold || Either("ask")) {
    g_commit.verdict = false;
    g_commit.statement_failed = true;
    return AnyErrno();
  }
  g_commit.verdict = true;
  return absl::OkStatus();
}

// The rows go, whatever has become of their objects: what must be true then is
// the point's to have seen to.
absl::Status ClearCovered(Context &, std::span<const InodeId> ids) {
  DirtyRow row = Row();
  Check(ids.size() == 1 && ids[0] == row.id, "cleared-inodes");
  Check(g_commit.there, "cleared-twice");
  Check(row.needs != DirtyNeeds::kFailed && !g_object.marked,
        "cleared-though-failed");
  // (One that outlived its inode stands for nothing.)
  if (row.mode != 0) {
    Check(g_commit.committed, "cleared-before-the-commit");
    Check(g_object.last_change <= g_commit.committed_at,
          "cleared-changed-since-the-commit");
    Check(g_commit.verdict, "cleared-though-it-may-have-failed");
    bool was_synced =
        g_object.synced && g_object.last_change <= g_object.synced_at;
    if (row.needs == DirtyNeeds::kWritten && !g_commit.tells) {
      bool was_written =
          g_commit.written && g_object.last_change <= g_commit.written_at;
      Check(was_written || was_synced, "cleared-though-its-data-is-not-out");
    }
    bool needs_fsync = g_commit.tells ? row.needs == DirtyNeeds::kWritten
                                      : g_commit.holds_times;
    if (S_ISREG(row.mode) && needs_fsync) {
      Check(was_synced, "cleared-without-its-fsync");
    }
  }
  if (StatementFails()) return AnyErrno();
  g_commit.there = false;
  return absl::OkStatus();
}

// What a point asks that fsyncs each object, and this one never.
absl::StatusOr<bool> HasNewObject(Context &, const DirtyStretch &) {
  Check(false, "another-scheme");
  return false;
}
absl::StatusOr<std::vector<InodeId>> ListCoveredNew(Context &,
                                                    const DirtyStretch &,
                                                    uint64_t) {
  Check(false, "another-scheme");
  return std::vector<InodeId>();
}
absl::Status ClearCoveredNew(Context &, const DirtyStretch &, uint64_t,
                             std::span<const InodeId>) {
  Check(false, "another-scheme");
  return absl::OkStatus();
}
absl::StatusOr<Holders> HoldersOf(Context &, InodeId) {
  Check(false, "another-scheme");
  return Holders{};
}
absl::StatusOr<uint64_t> DirtySince(Context &, InodeId) {
  Check(false, "another-scheme");
  return 0;
}
absl::StatusOr<std::optional<InodeId>> CachedParentOf(Context &, InodeId) {
  Check(false, "another-scheme");
  return std::nullopt;
}
absl::StatusOr<InodeId> ParentOf(Context &, Request &, InodeId,
                                 std::optional<InterruptionPoint>) {
  Check(false, "another-scheme");
  return 0;
}

// The start of a function's own static object, once.
// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names.
int GuardAcquire(const uint8_t *absl_nonnull guard) __asm__(
    "__cxa_guard_acquire");
int GuardAcquire(const uint8_t *absl_nonnull guard) {
  return *guard == 0 ? 1 : 0;
}
void GuardRelease(uint8_t *absl_nonnull guard) __asm__("__cxa_guard_release");
void GuardRelease(uint8_t *absl_nonnull guard) { *guard = 1; }
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
