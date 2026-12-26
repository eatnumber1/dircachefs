// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a sync point asks of the directories it climbs, for the proof of its
// climb (harness_sync_top_dirty.cc). Each stub is the contract of the function
// it is linked over: any answer that it may give, failures included, from the
// ghost (sync_walk_ghost.h).
#include <asm-generic/errno.h>

#include <cstddef>
#include <cstdint>
#include <optional>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/interruption_point.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/id_set_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/sync_walk_ghost.h"

namespace dcfs {

SyncWalkGhost g_walk;

GhostDirectory Directory(InodeId id) {
  GhostDirectory all;
  bool found = false;
  for (const GhostDirectory &one : g_walk.directories) {
    bool is_it = one.id == id;
    auto mask = static_cast<uint64_t>(-static_cast<int64_t>(is_it));
    found = found || is_it;
    all.id |= static_cast<InodeId>(static_cast<uint64_t>(one.id) & mask);
    all.above |= static_cast<InodeId>(static_cast<uint64_t>(one.above) & mask);
    all.above_cached = all.above_cached || (is_it && one.above_cached);
    all.row = all.row || (is_it && one.row);
    all.failed = all.failed || (is_it && one.failed);
    all.seq |= one.seq & mask;
    all.changed = all.changed || (is_it && one.changed);
    all.tried = all.tried || (is_it && one.tried);
    all.climbed = all.climbed || (is_it && one.climbed);
  }
  Check(found, "unknown-directory");
  return all;
}

bool IsNameDurable(const GhostDirectory &directory) {
  if (directory.id == kRootInode) return true;
  GhostDirectory above = Directory(directory.above);
  if (!above.row) return true;
  // The row is younger than the point: just before it was made there was none,
  // and the name was there then unless the directory has changed since.
  return !above.failed && above.seq > g_walk.began.seq && !directory.changed;
}

namespace {

bool Fails(Asks what, InodeId id) {
  return what == g_walk.failing && id == g_walk.failing_for;
}

// A status's code as it lies in memory (absl/status/status.h).
constexpr uintptr_t Inlined(int code) {
  return (static_cast<uintptr_t>(code) << 2) + 1;
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names.

// An answer of the type absl::StatusOr<InodeId>, or of uint64_t, or of
// std::optional<InodeId>, as it lies in memory: a failure has the value here
// too, or crux would merge it with anything (io_stubs.cc, RawStat). The caller
// has the room for it, and passes its address before the arguments, of which
// the first is the Context.
struct RawAnswer {
  uintptr_t status;
  uint64_t value;
};
struct RawParent {
  uintptr_t status;
  InodeId id;
  bool known;
};
bool IsInSet(const void *absl_nonnull set, int64_t id) {
  GhostDirectory directory = Directory(id);
  return set == g_walk.tried ? directory.tried : directory.climbed;
}
void AddToSet(const void *absl_nonnull set, int64_t id) {
  bool is_tried = set == g_walk.tried;
  for (GhostDirectory &one : g_walk.directories) {
    one.tried = one.tried || (is_tried && one.id == id);
    one.climbed = one.climbed || (!is_tried && one.id == id);
  }
}

// True only if no change of `id` began or ended since the snapshot, and none is
// in flight. It may be false with no change: the guards forget the oldest.
bool NoMutationSince(const Context &, FillSnapshot snapshot, InodeId id) {
  Check(snapshot.seq == g_walk.began.fills.seq, "guard-snapshot");
  return !Directory(id).changed && !g_walk.pruned;
}

// The payload that a failure of ParentOf may have.
bool MayBeGone(const absl::Status &) { return g_walk.may_be_gone; }

// The directory whose present name it has, if the cache has one.
void CachedParent(
    RawParent *absl_nonnull answer, void *absl_nonnull,
    InodeId id) __asm__("_ZN4dcfs14CachedParentOfERNS_7ContextEl");
void CachedParent(RawParent *absl_nonnull answer, void *absl_nonnull,
                  InodeId id) {
  GhostDirectory directory = Directory(id);
  Check(id != kRootInode, "above-the-root");
  *answer = {.status = Inlined(0),
             .id = directory.above,
             .known = directory.above_cached};
  if (Fails(Asks::kCachedParent, id)) {
    g_walk.unreached = id;
    int error = static_cast<int>(Any32("statement-errno"));
    // (No row: ENOENT. No statement fails with ESTALE.)
    Assume(error > 0 && error < ESTALE);
    answer->status = Inlined(ErrnoToStatus(error, "").raw_code());
  }
}

// What the backing filesystem's ".." says. It records the row of the directory
// above if there was none, dirty if so, its names durable.
void Parent(RawAnswer *absl_nonnull answer, void *absl_nonnull, InodeId id, std::optional<InterruptionPoint> interrupted) __asm__(
    "_ZN4dcfs8ParentOfERNS_7ContextElNSt3__18optionalINS_17InterruptionPoint"
    "EEE");
void Parent(RawAnswer *absl_nonnull answer, void *absl_nonnull, InodeId id,
            std::optional<InterruptionPoint> interrupted) {
  GhostDirectory directory = Directory(id);
  Check(!interrupted.has_value(), "a-point-is-not-interrupted");
  Check(!directory.above_cached, "asked-though-cached");
  g_walk.asked_backing = true;
  *answer = {.status = Inlined(0),
             .value = static_cast<uint64_t>(directory.above)};
  if (Fails(Asks::kParent, id)) {
    g_walk.unreached = id;
    g_walk.may_be_gone = Either("may-be-gone");
    absl::Status failed = AnyErrno();
    // OpenNode has forgotten the row of one whose handle says ESTALE and that
    // is known to be gone (dcfs/backing.cc, ForgetIfGone).
    g_walk.gone = StatusToErrno(failed) == ESTALE && !g_walk.may_be_gone;
    answer->status = Inlined(failed.raw_code());
    return;
  }
  if (!Either("row-made")) return;
  uint64_t seq = Any64("seq-made");
  Assume(seq > g_walk.began.seq && seq != kFailedDirectory);
  for (GhostDirectory &one : g_walk.directories) {
    if (one.id != directory.above || one.row) continue;
    one.row = true;
    one.failed = false;
    one.seq = seq;
  }
}

// kSqlDirtySince.
void Since(RawAnswer *absl_nonnull answer, void *absl_nonnull,
           InodeId id) __asm__("_ZN4dcfs10DirtySinceERNS_7ContextEl");
void Since(RawAnswer *absl_nonnull answer, void *absl_nonnull, InodeId id) {
  GhostDirectory directory = Directory(id);
  *answer = {.status = Inlined(0), .value = 0};
  if (directory.row) {
    answer->value = directory.failed ? kFailedDirectory : directory.seq;
  }
  if (Fails(Asks::kDirtySince, id)) {
    g_walk.statement_failed = true;
    answer->status = Inlined(AnyErrno().raw_code());
  }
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
