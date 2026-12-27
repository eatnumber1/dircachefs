// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the stand-ins of //tools/parser_proof say of BeginMutation
// (dcfs/metadata_cache.cc), over the real SQLite, as BeginRemove calls it: OK
// is of a phase 1 of which all is in the files, and synced, and the mutation is
// in flight on both inodes. An error is of a call that failed, and leaves
// nothing of it that a connection reads. Any one system call of SQLite's fails
// with EIO, or none. Four runs: of two inodes that are not dirty, or, with
// DIRTY_BEFORE, of two that an earlier mutation has made dirty, where nothing
// need be synced; and of each one where a late call fails, or none, and, with
// EARLY_CALLS, one where an early call does.
#include <array>
#include <cstddef>
#include <cstdint>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

#ifdef DIRTY_BEFORE
constexpr bool kDirtyBefore = true;
#else
constexpr bool kDirtyBefore = false;
#endif
constexpr WorldRow kChild = kWorldRows.back();
constexpr WorldRow kParent = kWorldRows[static_cast<size_t>(kChild.parent) - 1];
// The calls that may fail, from the first to before the end: with one past the
// end none does. One run of all takes 27 GB.
#ifdef EARLY_CALLS
constexpr int64_t kFirstCall = 0;
constexpr int64_t kEndOfCalls = 9;
#else
constexpr int64_t kFirstCall = 9;
constexpr int64_t kEndOfCalls = INT64_MAX;
#endif
constexpr std::array kBoth = {kParent, kChild};

bool NameIs(Context &ctx, LookupResult::Kind kind) {
  absl::StatusOr<LookupResult> known =
      CachedLookup(ctx, kParent.id, kChild.name);
  return known.ok() && known->kind == kind;
}

bool DirtyIs(InodeId id, bool dirty) {
  absl::StatusOr<bool> found = IsDirty(Reader(), id);
  return found.ok() && *found == dirty;
}

// What the database says, in World() and in another connection, which reads the
// files: before the phase 1, or after.
void CheckNames(bool after) {
  LookupResult::Kind kind =
      after ? LookupResult::Kind::kUnknown : LookupResult::Kind::kFound;
  Check(NameIs(World(), kind) && NameIs(Reader(), kind), "its-name");
  for (const WorldRow &row : kBoth) {
    Check(Says(World(), row, after) && Says(Reader(), row, after), "its-rows");
  }
  for (const WorldRow &row : kBoth) {
    Check(DirtyIs(row.id, after || kDirtyBefore), "its-dirty-rows");
  }
}

void CheckBegun(const Mutation &begun) {
  Check(kDirtyBefore || AllSynced(), "ok-before-the-sync");
  Check(begun.Owns(kParent.id) && begun.Owns(kChild.id), "not-in-flight");
  Check(World().dirty.any, "no-sync-point-is-due");
  CheckNames(/*after=*/true);
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_UNSYNCED
  Check(AllSynced(), "vacuity-unsynced");
#endif
}

// Both inodes have their row, so that none is said to be missing.
void CheckNothingBegun(const Context &ctx, const absl::Status &error) {
  Check(g_os.failed && !absl::IsNotFound(error), "an-error-with-no-failure");
  Check(ctx.fills.inflight.empty(), "in-flight-after-an-error");
  for (const WorldRow &row : kBoth) {
    Check(ctx.dirty.durable.contains(row.id) == kDirtyBefore,
          "durable-after-an-error");
  }
  CheckNames(/*after=*/false);
#ifdef VACUITY_REFUSE
  Check(false, "vacuity-refuse");
#endif
}

// An earlier mutation of both, which has ended, and left what is known of them.
void DirtyBoth(Context &ctx) {
  constexpr std::array<InodeId, 2> kIds = {kParent.id, kChild.id};
  absl::StatusOr<Mutation> begun =
      BeginMutation(ctx, kIds, [] { return absl::OkStatus(); });
  Check(begun.ok(), "the-earlier-mutation");
}

// Not covered: what harness_get_row.cc does not; of inodes that are dirty
// before, the one failure that os_ghost.h names (mark_kept_locked); the other
// rows and names; what a dirty row says else (its reason, its number, what it
// needs); a mutation of one inode that is dirty and one that is not, or while
// another is in flight, or across subvolumes (`crossing`); and what a crash
// leaves of the files: of a log that was synced, or of one whose sync failed,
// which may have all of the phase 1 though it said an error.
void Prove() {
  Context &ctx = World();
  if (kDirtyBefore) DirtyBoth(ctx);
  // As after a sync point, so that what sets it is seen.
  ctx.dirty.any = false;
  g_os.fail_at = CrucibleInt64("the call that fails");
  CrucibleAssume(static_cast<uint8_t>(g_os.fail_at >= kFirstCall &&
                                      g_os.fail_at < kEndOfCalls),
                 "one of the calls of this run", 0);
  g_os.armed = true;
  absl::StatusOr<Mutation> begun =
      BeginRemove(ctx, kParent.id, kChild.name, kChild.id);
  g_os.armed = false;
#if defined(DIRTY_BEFORE) && defined(EARLY_CALLS)
  // The read after the earlier mutation moves a read mark.
  CrucibleAssume(static_cast<uint8_t>(!g_os.mark_kept_locked),
                 "not that a read mark stays locked", 0);
#endif
  Check(!ctx.db.InTransaction(), "left-open");
  if (!begun.ok()) {
    CheckNothingBegun(ctx, begun.status());
    return;
  }
  CheckBegun(*begun);
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
