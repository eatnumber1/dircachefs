// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which directory's turn it is (dcfs/sync_point.cc, TopDirty), for the proof of
// what a point then does (harness_sync_directory.cc): the contract that
// harness_sync_top_dirty.cc proves of it, any answer that keeps it.
#include <sys/stat.h>

#include <cstdint>
#include <optional>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/sync_point_ghost.h"
#include "tools/parser_proof/sync_turn_ghost.h"

namespace dcfs {

SyncTurnGhost g_turn;

namespace {

// A status's code as it lies in memory (absl/status/status.h).
constexpr uintptr_t Inlined(int code) {
  return (static_cast<uintptr_t>(code) << 2) + 1;
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names.

// The answer as it lies in memory: a failure and a nullopt have the row here
// too (sync_walk_stubs.cc, RawAnswer).
struct RawTurn {
  uintptr_t status = 0;
  DirtyRow row;
  bool any = false;
};
static_assert(sizeof(RawTurn) ==
              sizeof(absl::StatusOr<std::optional<DirtyRow>>));

// A failure is a statement's. Else the row itself, or that of a directory above
// it which is old enough too, as a changed one of a directory; no row where its
// turn has not come. The names of the one it gives are durable, and the point
// has not tried it. Left out: that it notes a directory it cannot find the name
// of (NoteFailure).
void Turn(RawTurn *absl_nonnull answer, const void *absl_nonnull, void *absl_nonnull, const DirtyRow &directory) __asm__(
    "_ZN4dcfs9SyncPoint8TopDirtyERNS_7ContextERKNS_8DirtyRowE");
void Turn(RawTurn *absl_nonnull answer, const void *absl_nonnull,
          void *absl_nonnull, const DirtyRow &directory) {
  Check(!g_turn.asked, "a-second-turn");
  Check(directory.id == g_turn.looked_at, "turn-inode");
  g_turn.asked = true;
  *answer = {.status = Inlined(0), .row = directory, .any = true};
  if (g_turn.looked_at != kSyncedObject) {
    uint64_t seq = Any64("seq-above");
    Assume(seq != 0 && seq <= g_turn.old_mutation);
    answer->row = {.id = kSyncedObject, .mode = S_IFDIR, .seq = seq};
  }
  g_turn.failed = Either("turn-fails");
  if (g_turn.failed) {
    answer->status = Inlined(AnyErrno().raw_code());
    return;
  }
  g_turn.given = Either("turn");
  answer->any = g_turn.given;
}

// The start of a function's own static object, once.
int GuardAcquire(const uint8_t *absl_nonnull guard) __asm__(
    "__cxa_guard_acquire");
int GuardAcquire(const uint8_t *absl_nonnull guard) {
  return *guard == 0 ? 1 : 0;
}
void GuardRelease(uint8_t *absl_nonnull guard) __asm__("__cxa_guard_release");
void GuardRelease(uint8_t *absl_nonnull guard) { *guard = 1; }
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
