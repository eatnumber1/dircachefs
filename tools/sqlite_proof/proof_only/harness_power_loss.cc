// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a power loss at the sync SYNC leaves of two commits, over the real
// SQLite: SetNegative's, which is not synced, and then BeginMutation's, which
// is; with CHECKPOINT the log goes into the database between them. LOST is the
// first write that the disk lacks (os_ghost.h). Another connection recovers.
//
// Not covered: a disk that does not honour a flush; a sync that succeeds after
// one that failed; a file as long as if some of the lost writes were there; and
// of the first lost entry of the log another part than its first half, which
// SQLite's checksum notices.
#include <array>
#include <cstddef>

#include "absl/status/statusor.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

constexpr WorldRow kChild = kWorldRows.back();
constexpr WorldRow kParent = kWorldRows[static_cast<size_t>(kChild.parent) - 1];

// Whether the first of the two was in the database's own file, or its log
// synced, before the power went.
#if defined(CHECKPOINT) && (!defined(SYNC) || SYNC >= 2)
constexpr bool kLastedBefore = true;
#else
constexpr bool kLastedBefore = false;
#endif

// Whether the power went before the second had written anything.
#if defined(SYNC) && (SYNC == 0 || (defined(CHECKPOINT) && SYNC <= 3))
constexpr bool kBeforeTheSecond = true;
#else
constexpr bool kBeforeTheSecond = false;
#endif

bool DirtyIs(InodeId id, bool dirty) {
  absl::StatusOr<bool> found = IsDirty(Reader(), id);
  return found.ok() && *found == dirty;
}

}  // namespace

// So that the log is written from its start again, over what it had: those are
// the frames that recovery must not take for new ones.
void EndOfSetup() {
  Check(World().db.Exec("PRAGMA wal_checkpoint(RESTART)").ok(),
        "setup: a checkpoint");
}

namespace {

void Prove() {
  AssertMayWaitForDisk();
  Context &ctx = World();
  NoteWrites();
#ifdef SYNC
  g_os.cut_at_sync = SYNC;
#endif
#ifdef LOST
  g_os.lost = LOST;
#endif
#ifdef LOST_IS_ANY
  g_os.lost_is_any = true;
#endif
#ifdef FAILED_SYNC
  g_os.fail_at_sync = FAILED_SYNC;
#endif
  Check(SetNegative(ctx, kRootInode, kPresent).ok(), "the-first");
#ifdef CHECKPOINT
  Check(ctx.db.Exec("PRAGMA wal_checkpoint(PASSIVE)").ok(), "the-checkpoint");
#endif
  absl::StatusOr<Mutation> begun =
      BeginRemove(ctx, kParent.id, kChild.name, kChild.id);
#ifdef FAILED_SYNC
  Check(!begun.ok(), "ok-of-a-failed-sync");
#else
  Check(begun.ok(), "the-second");
#endif
  LosePower();

  absl::StatusOr<LookupResult> name =
      CachedLookup(Reader(), kRootInode, kPresent);
  Check(name.ok(), "a-lookup-after-it");
  bool first = name->kind == LookupResult::Kind::kNegative;
  Check(first || name->kind == LookupResult::Kind::kFound, "another-answer");
  absl::StatusOr<bool> dirty = IsDirty(Reader(), kChild.id);
  Check(dirty.ok(), "a-read-after-it");
  bool second = *dirty;
  // No planted mistake is found by this one: the second writes every page that
  // the first did, so it brings the first along.
  Check(first || !second, "the-second-without-the-first");
  if (kBeforeTheSecond) Check(!second, "the-second-before-it-began");
  if (kLastedBefore) Check(first, "lost-after-the-checkpoint");
#if !defined(SYNC) && !defined(FAILED_SYNC)
  Check(second, "lost-after-the-ok");
#endif
  Check(DirtyIs(kParent.id, second), "half-of-it");
  absl::StatusOr<LookupResult> child =
      CachedLookup(Reader(), kParent.id, kChild.name);
  Check(child.ok() && child->kind == (second ? LookupResult::Kind::kUnknown
                                             : LookupResult::Kind::kFound),
        "half-of-it");
  Check(Says(Reader(), kParent, second), "half-of-it");
  Check(Says(Reader(), kChild, second), "half-of-it");
  // So the list of cuts in BUILD.bazel is of all syncs, and of all writes
  // before each.
  Check(g_os.syncs == SYNCS, "another-number-of-syncs");
  Check(g_os.unsynced_writes == WRITES, "another-number-of-writes");
#ifdef VACUITY_NONE
  Check(first, "vacuity-none");
#endif
#ifdef VACUITY_FIRST
  Check(!first || second, "vacuity-first");
#endif
#ifdef VACUITY_BOTH
  Check(!second, "vacuity-both");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
