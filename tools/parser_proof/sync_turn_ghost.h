// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a sync point was told of whose turn it is, for the harness and the stub
// of that (proof_only/sync_turn_stubs.cc). The directory whose turn it is, if
// one's is, is always kSyncedObject: the row that is looked at is its own, or
// kAnotherObject's below it.
#ifndef TOOLS_PARSER_PROOF_SYNC_TURN_GHOST_H_
#define TOOLS_PARSER_PROOF_SYNC_TURN_GHOST_H_

#include <cstdint>

#include "dcfs/metadata_cache.h"

namespace dcfs {

struct SyncTurnGhost {
  InodeId looked_at = 0;
  // The point's bound for a change's row.
  uint64_t old_mutation = 0;
  // Whether it was asked; and then whether that failed, or gave a directory.
  bool asked = false;
  bool failed = false;
  bool given = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern SyncTurnGhost g_turn __asm__("proof_sync_turn_ghost");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_SYNC_TURN_GHOST_H_
