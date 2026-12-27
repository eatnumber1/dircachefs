// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A sync point of one commit (dcfs/sync_point.cc, SyncScheme::kOneCommit and
// kOneCommitProvedLater) over a dirty table of one row, for its harness and the
// stubs of what it asks (proof_only/sync_commit_stubs.cc). The object of the
// row: sync_object_ghost.h.
#ifndef TOOLS_PARSER_PROOF_SYNC_COMMIT_GHOST_H_
#define TOOLS_PARSER_PROOF_SYNC_COMMIT_GHOST_H_

#include <cstdint>

#include "dcfs/metadata_cache.h"

namespace dcfs {

struct SyncCommitGhost {
  // The one row, while it is there (SyncObjectGhost::marked: as failed).
  DirtyRow row;
  bool there = true;
  // Whether files' times may be in memory alone, so that a regular file needs
  // its own fsync.
  bool holds_times = false;
  // Whether the filesystem tells of a failed commit when asked (kOneCommit), or
  // only a later change does.
  bool tells = false;
  // The file's data: written out, by a call that began at this time of the
  // guards' clock.
  bool written = false;
  uint64_t written_at = 0;
  // The commit: how many there were, whether the last returned 0, when it
  // began, and whether it failed all the same.
  int commits = 0;
  bool committed = false;
  uint64_t committed_at = 0;
  bool failed_untold = false;
  // Whether it is known since then that it did not.
  bool verdict = false;
  bool statement_failed = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern SyncCommitGhost g_commit __asm__("proof_sync_commit_ghost");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_SYNC_COMMIT_GHOST_H_
