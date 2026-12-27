// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a sync point asks the fill guards and the cache's database, for the
// proofs of dcfs/sync_point.cc. Each stub is the contract of the function it is
// linked over, answered from the ghost (sync_point_ghost.h). That each function
// keeps its contract is for dcfs/fill_guards_test.cc (through CanFill) and
// dcfs/metadata_cache_test.cc.
#include <cstdint>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/sync_point_ghost.h"

namespace dcfs {

SyncPointGhost g_sync;

// True only if no change of `id` began or ended since the snapshot, and none is
// in flight. It may be false with no change: the guards forget the oldest.
bool NoMutationSince(const Context &, FillSnapshot snapshot, InodeId id) {
  Check(id == kSyncedObject, "guard-inode");
  if (g_sync.one_commit && snapshot.seq == g_sync.walk_fills) {
    return !g_sync.changed_since_walk && !g_sync.pruned;
  }
  Check(snapshot.seq == g_sync.fills, "guard-snapshot");
  return !g_sync.changed && !g_sync.pruned;
}

bool IsKept(const Context &, InodeId id) {
  Check(id == kSyncedObject, "kept-inode");
  return g_sync.kept;
}

// kSqlHolders: whether a directory is known to hold it, and the least seq of
// the mutations' rows of those that are, a failed row's before any (-1); 0 if
// none has a row.
absl::StatusOr<Holders> HoldersOf(Context &, InodeId id) {
  Check(id == kSyncedObject, "holders-inode");
  if (g_sync.holders_refused) return AnyErrno();
  Holders answer;
  for (const GhostHolder &holder : g_sync.holders) {
    if (!holder.known) continue;
    answer.known = true;
    if (!holder.row || answer.dirty_since == kFailedDirectory) continue;
    if (holder.failed) {
      answer.dirty_since = kFailedDirectory;
    } else if (answer.dirty_since == 0 || holder.seq < answer.dirty_since) {
      answer.dirty_since = holder.seq;
    }
  }
  return answer;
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
