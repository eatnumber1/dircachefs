// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// One object that a sync point (dcfs/sync_point.cc) opens, fsyncs and clears
// the row of, for its harnesses and the stubs of those calls
// (proof_only/sync_object_stubs.cc). Whose it is, and its names:
// sync_point_ghost.h.
#ifndef TOOLS_PARSER_PROOF_SYNC_OBJECT_GHOST_H_
#define TOOLS_PARSER_PROOF_SYNC_OBJECT_GHOST_H_

#include <cstdint>

namespace dcfs {

struct SyncObjectGhost {
  // The guards' clock, and what it was when a change of the object last began
  // or ended. Each call that waits for the backing filesystem may let another
  // request make one.
  uint64_t clock = 0;
  uint64_t last_change = 0;
  // Whether a change is not known to be covered by the last fsync: it did not
  // begin after it.
  bool uncovered = true;
  // How the open went: asked for, failed, and then whether the object is gone,
  // its row in `inodes` forgotten, or may be (MayBeGone).
  bool asked = false;
  bool unopened = false;
  bool gone = false;
  bool may_be_gone = false;
  // The fsync: begun, returned 0, or its errno.
  bool fsynced = false;
  bool synced = false;
  int error = 0;
  // Whether the filesystem was found running after it, or stopped.
  bool runs = false;
  bool stopped = false;
  // The row: marked as failed, or gone; and whether a statement failed.
  bool marked = false;
  bool cleared = false;
  bool statement_failed = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern SyncObjectGhost g_object __asm__("proof_sync_object_ghost");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_SYNC_OBJECT_GHOST_H_
