// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The dirty rows made since a sync point's walk began, for the proof of what
// the point leaves to a later one (harness_sync_left.cc), and the stub that
// reads them (sync_left_stubs.cc).
#ifndef TOOLS_PARSER_PROOF_SYNC_LEFT_GHOST_H_
#define TOOLS_PARSER_PROOF_SYNC_LEFT_GHOST_H_

#include <cstdint>

#include "dcfs/metadata_cache.h"

namespace dcfs {

struct SyncLeftGhost {
  // The table's clock as the walk began, and the oldest made since.
  uint64_t walk_clock = 0;
  OldestDirty newer;
  bool refused = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern SyncLeftGhost g_left __asm__("proof_sync_left_ghost");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_SYNC_LEFT_GHOST_H_
