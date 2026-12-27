// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a sync point asks the dirty table about the rows it leaves, for
// harness_sync_left.cc. That the function keeps this contract is for
// dcfs/metadata_cache_test.cc.
#include <cstdint>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/sync_left_ghost.h"

namespace dcfs {

SyncLeftGhost g_left;

// The oldest rows with a seq past these, of a mutation and of an access time.
// The real one passes over those that no point may clear (IsKept).
absl::StatusOr<OldestDirty> FindOldestDirty(Context &,
                                            const DirtyBounds &past) {
  Check(past.mutation == g_left.walk_clock && past.atime == g_left.walk_clock,
        "since-another-moment");
  if (g_left.refused) return AnyErrno();
  return g_left.newer;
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
