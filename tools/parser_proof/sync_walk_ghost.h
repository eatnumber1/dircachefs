// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The directories a sync point (dcfs/sync_point.cc) climbs, as they are and as
// the cache's database says, for its harnesses and the stubs of what it asks
// (proof_only/sync_walk_stubs.cc).
#ifndef TOOLS_PARSER_PROOF_SYNC_WALK_GHOST_H_
#define TOOLS_PARSER_PROOF_SYNC_WALK_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>

#include "absl/base/nullability.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

struct GhostDirectory {
  InodeId id = 0;
  // The directory that holds its name, and whether the cache knows that.
  InodeId above = 0;
  bool above_cached = false;
  // Its mutation's row: made at `seq` of the table's clock, before the first
  // change of its names since they were all durable (sync_point_ghost.h,
  // GhostHolder).
  bool row = false;
  bool failed = false;
  uint64_t seq = 0;
  // Whether a change of the directory itself, a rename say, has begun or ended
  // since the point began.
  bool changed = false;
  // Whether it is in the point's set of what was tried in vain, and in the one
  // set of ids that a climb keeps besides.
  bool tried = false;
  bool climbed = false;
};
// The root, and three below it.
inline constexpr size_t kDirectories = 4;

// The calls of a climb that may fail.
enum class Asks { kNone, kCachedParent, kParent, kDirtySince };

struct SyncWalkGhost {
  std::array<GhostDirectory, kDirectories> directories;
  // The point's set of what was tried in vain (GhostDirectory::tried).
  const void *absl_nullable tried = nullptr;
  // The point's snapshot: the guards' clock and the table's.
  ObjectSnapshot began;
  bool pruned = false;
  // The one call that fails, if any: what it asks, and of which directory. The
  // harness goes through them all, and they are no symbols: what follows a
  // failure then stays apart from what follows an answer.
  Asks failing = Asks::kNone;
  InodeId failing_for = 0;
  // Whether the backing filesystem was asked for a name, and whether a
  // statement of the database failed that the point must tell of.
  bool asked_backing = false;
  bool statement_failed = false;
  // The last failure to find the directory above one: whose, whether it says
  // that the object is gone, and whether that it may be.
  InodeId unreached = 0;
  bool gone = false;
  bool may_be_gone = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern SyncWalkGhost g_walk __asm__("proof_sync_walk_ghost");

// The directory `id`, as it is now. A copy put together field by field, and a
// change is made by going through them all: a pointer that is one of several,
// by an id that is a symbol, is dear for crux.
GhostDirectory Directory(InodeId id);

// Whether the name of `directory` is durable, by the rows there are.
bool IsNameDurable(const GhostDirectory &directory);

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_SYNC_WALK_GHOST_H_
