// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What is true of the objects that a sync point (dcfs/sync_point.cc) decides
// about, for its harnesses and the stubs of what it asks (sync_point_stubs.cc):
// when each dirty row was made, and whether its object has changed since the
// point's snapshot.
#ifndef TOOLS_PARSER_PROOF_SYNC_POINT_GHOST_H_
#define TOOLS_PARSER_PROOF_SYNC_POINT_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>

#include "dcfs/metadata_cache.h"

namespace dcfs {

// The object that is decided about, and another.
inline constexpr InodeId kSyncedObject = 5;
inline constexpr InodeId kAnotherObject = 7;

// A directory that holds the object, as the cache knows. While it has no
// mutation's row, all its names are durable; a row is made before the first
// change after that, and keeps its seq until it goes (dcfs/schema.sql), but for
// one case: a program's sync gives each row that it keeps a new seq
// (ClearDirty, kSqlKeepDirtyRow), so that a row as old as the point could look
// younger. The proofs rest on no directory's row being kept so: SyncBacking
// runs from BeginSync to ClearDirty in one call, with no request between, and
// keeps the rows only of what changed in it or may be written to by the kernel.
struct GhostHolder {
  bool known = false;
  bool row = false;
  bool failed = false;
  uint64_t seq = 0;
};
inline constexpr size_t kHolders = 2;

struct SyncPointGhost {
  // The point's snapshot, or its commit's: the guards' clock then.
  uint64_t fills = 0;
  // Whether a change of the object has begun or ended since, or one is in
  // flight; and whether the guards cannot say (their table was pruned).
  bool changed = false;
  bool pruned = false;
  // Of a point of one commit: the clock as its walk began, before the commit,
  // and `changed` since then.
  bool one_commit = false;
  uint64_t walk_fills = 0;
  bool changed_since_walk = false;
  // Whether the kernel may be writing to it.
  bool kept = false;
  std::array<GhostHolder, kHolders> holders;
  bool holders_refused = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern SyncPointGhost g_sync __asm__("proof_sync_point_ghost");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_SYNC_POINT_GHOST_H_
